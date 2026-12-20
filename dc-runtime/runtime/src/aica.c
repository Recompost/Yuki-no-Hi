/* AICA: register file, sample timers, interrupt controllers, ARM7 sound CPU,
 * 64-voice mixer and the RTC.
 *
 * Register model, interrupt latching, timers and mixer ported from
 * IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed Recompiled),
 * legacy/aica/aica.cpp; see THIRD_PARTY_NOTICES.md.  Facts that project
 * validated against Flycast for this game:
 *   - byte writes to SCIPD/SCIRE/MCIPD/MCIRE carry only that byte's bits;
 *   - KYONEX (0x8000 of each channel's first register) is a trigger, not stored;
 *   - 0x2808 reads with the MIDI FIFOs empty (0x0900);
 *   - 0x2810/0x2814 monitor the channel selected by MSLC (0x280C bits 13:8);
 *   - timers A/B/C (0x2890/94/98) set SCIPD/MCIPD bit 0x40<<i on overflow,
 *     bit 0x400 is set every sample;
 *   - the main-CPU interrupt (MCIEB & MCIPD) drives Holly SB_ISTEXT bit 1.
 *
 * Address maps:
 *   SH-4: registers 0x00700000-0x00707FFF (16-bit registers on 32-bit
 *         strides), RTC 0x00710000 (seconds since 1950 [31:16]),
 *         0x00710004 ([15:0]), 0x00710008 (bit 0: write enable);
 *         sound RAM 0x00800000-0x009FFFFF lives in memory.c (sh4rt_aram).
 *   ARM7: sound RAM 0x000000-0x7FFFFF (2 MiB mirrored), registers at
 *         0x800000-0x807FFF; 0x802D00 = interrupt level of the latched FIQ
 *         (REG_L), 0x802D04 bit 0 = FIQ acknowledge (REG_M).
 *
 * Timing: one scheduler event per AICA_BATCH samples.  For each 44.1 kHz
 * sample the ARM7 gets 512 cycles (22.5792 MHz), then the voices are mixed
 * and the timers/interrupts stepped.  Sample n falls at SH-4 cycle
 * t0 + n * sh4rt_cpu_hz / 44100, exact in integers (no drift).  The AICA
 * has its own crystal: on hardware the SH-4 clock is 199.49 MHz by the AICA
 * RTC, so the guest sees 282.7 TMU ticks a sample, not 283.4 (sh4rt.h).
 *
 * Effect DSP (aica_dsp.c): each channel's effect send (IMXL, before pan)
 * adds into MIXS[ISEL]; per sample the 128-step program runs on the
 * previous sample's MIXS (the chip double-buffers it), reads/writes its
 * ring buffer in sound RAM (RBP/RBL at 0x2804: guest-visible), and EFREG
 * 0..15 return through EFSDL/EFPAN (0x2000 + 4n) like direct outputs.
 * COEF/MADRS/MPRO writes (0x3000-0x3BFF) re-decode the program;
 * TEMP/MEMS/MIXS/EFREG/EXTS (0x4000-0x45C7) read and write the DSP state.
 * Illbleed loads a 108-step float-format reverb (RBL 64K words at
 * 0x1CE000) and returns it on EFREG 0/1 panned hard left/right.
 *
 * Not modelled: the AICA internal DMA (0x288C completes at once), CD-DA
 * input (EXTS reads 0), MIDI.
 *
 * Output level: as on the hardware (and Flycast, Neill Corlett's yam), the
 * channels' direct outputs and the effect returns add at unity, MVOL scales
 * the sum (15 = 0 dB) and the result saturates to 16 bits; nothing scales by
 * the voice count.  Illbleed's in-game mix exceeds full scale on its own:
 * MANATEE writes TL 10 for one-shots (descriptor base TL 30 through the
 * driver's level curve at 0x4F70, at the game's volume 0x80), the MIDI
 * ports run at volume 0x80 and every voice is centred at DISDL 15, so a few
 * loud voices sum past 0 dBFS and the console clips there.  The default is
 * that hardware saturation; ILLBLEED_AUDIO_LIMITER=1 swaps in a look-ahead
 * limiter (aica_voice.h, host-side, not hardware behaviour).
 *
 * Env: ILLBLEED_AUDIO=0 (no host output; emulation still runs), =null (a
 *      silent virtual device; audio_out.c), ILLBLEED_AUDIO_OUT_WAV=<path>
 *      records the host device feed, ILLBLEED_AUDIO_LOAD_FADE=0 splices
 *      save-state loads without the fade (A/B tests),
 *      ILLBLEED_AUDIO_WAV=<path> records the output (stereo s16
 *      44.1 kHz) from the first non-silent frame for ILLBLEED_AUDIO_WAV_SECONDS
 *      (default 20), ILLBLEED_AICA_LOG=1 logs key-ons and register traffic (=keyon: the key-ons only),
 *      ILLBLEED_AUDIO_LIMITER=1 limits instead of saturating,
 *      ILLBLEED_AICA_MODEL=released / console runs the AICA and ARM7 as
 *      STILLBLEED released them or as the console does, against the game's
 *      default (gamedesc.h aica_released_model; A/B runs and listening),
 *      ILLBLEED_ARM_COST=current / hw picks the ARM7 cost model alone,
 *      ILLBLEED_AICA_DSP=0 turns the effect DSP off (channels sent only to
 *      it then play dry 24 dB below the send level, the old approximation),
 *      ILLBLEED_AICA_USAGE=1 prints which channel features the key-ons use
 *      and a summary of the effect program at exit,
 *      ILLBLEED_AICA_CLIPLOG=1 logs every sounding channel at the first
 *      over-full-scale frame of each second.
 */
#include "sh4.h"
#include "replay.h"
#include "sh4rt.h"
#include "aica.h"
#include "arm7.h"
#include "arm7x.h"
#include "aica_voice.h"
#include "aica_dsp.h"
#include "gamedesc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#define ARM_TSC() __rdtsc()
#else
#define ARM_TSC() 0ull
#endif

#define AICA_BASE   0x00700000u
#define AICA_SIZE   0x00008000u
#define RTC_BASE    0x00710000u

#define SCIEB  0x289Cu
#define SCIPD  0x28A0u
#define SCIRE  0x28A4u
#define SCILV0 0x28A8u
#define MCIEB  0x28B4u
#define MCIPD  0x28B8u
#define MCIRE  0x28BCu
#define TIMER_A 0x2890u
#define ARMRST 0x2C00u
#define REG_L  0x2D00u
#define REG_M  0x2D04u

#define ARM_CYCLES_PER_SAMPLE 512
#define AICA_BATCH 32                     /* samples per scheduler event */
#define OUT_BLOCK 128                     /* frames per push to the host (2.9 ms) */

static sh4_ctx *g_c;
static uint8_t *g_ram;
static uint8_t g_regs[AICA_SIZE];
static arm7 g_arm;
static int g_running;
static int g_arm_budget;
static unsigned g_timer_step[3] = {1, 1, 1};
static aica_voice g_voice[64];
static int g_kyonex;   /* KYONEX written: key the channels at the next sample */
static int g_latched;
static uint32_t g_latched_level;
static int g_ev;
static uint64_t g_t0, g_samples;
static int g_mci_out;                     /* current ISTEXT bit 1 state */

/* output */
static int16_t g_out[OUT_BLOCK * 2];
static uint32_t g_out_n;
static int g_host_audio;
static FILE *g_wav;
static uint64_t g_wav_frames, g_wav_limit;
static const char *g_wav_path;

/* stats */
static int g_log;
static uint64_t g_keyons, g_keyoffs, g_ends, g_audible, g_arm_resets, g_idle_yields;
static int32_t g_peak, g_get_peak;
static int64_t g_pre_peak;                /* largest |mix| before saturation/limiting */
static uint64_t g_over_frames;            /* frames whose mix exceeded 16 bits */
static uint64_t g_limited_frames;         /* frames the limiter turned down */
static int g_cliplog;                     /* ILLBLEED_AICA_CLIPLOG */
static int g_limit = 0;                   /* ILLBLEED_AUDIO_LIMITER=1 (default off: hardware saturation) */
static aica_limiter g_limiter;
void aica_set_limiter(int on) { g_limit = on != 0; }   /* hostopt.h: overlay menu */
static unsigned g_max_voices;

/* effect DSP */ aica_dsp g_dsp; int g_dsp_on = 1;                  /* ILLBLEED_AICA_DSP=0: off (DSP-only channels dry at -24 dB) */ int g_dsp_dirty = 1;               /* COEF/MADRS/MPRO written since the last decode */ int32_t g_efreg_peak; int g_usage;                       /* ILLBLEED_AICA_USAGE=1: feature-use summary at exit */ static void usage_keyon(const aica_vregs *r);
static uint64_t g_total_ticks;
/* host time in the ARM7 alone (TSC ticks; calibrated against QPC since init) */
static uint64_t g_arm7_tsc, g_arm7_tsc_stat0, g_tsc_init;
#ifdef _WIN32
static LARGE_INTEGER g_qpf, g_stat_t0, g_qpc_init;
static uint64_t g_arm_ticks, g_stat_samples0, g_stat_instr0, g_stat_cyc0;
static int32_t g_stat_peak;
static uint64_t g_stat_audible0;
#endif
static double tsc_per_second(void) {
#ifdef _WIN32
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t t = ARM_TSC();
    double s = (double)(now.QuadPart - g_qpc_init.QuadPart) / (double)g_qpf.QuadPart;
    return s > 0.01 ? (double)(t - g_tsc_init) / s : 0.0;
#else
    return 0.0;
#endif
}

/* RTC */
static int64_t g_rtc_offset;
static int g_rtc_we;

static inline uint16_t reg16(uint32_t o) {
    o &= 0x7FFEu;
    return (uint16_t)(g_regs[o] | g_regs[o + 1] << 8);
}
static inline void set_reg16(uint32_t o, uint16_t v) {
    o &= 0x7FFEu;
    g_regs[o] = (uint8_t)v;
    g_regs[o + 1] = (uint8_t)(v >> 8);
}

/* ------------------------------------------------------------------------
 * interrupts
 * ---------------------------------------------------------------------- */
static void update_main(void) {
    int on = (reg16(MCIEB) & reg16(MCIPD)) != 0;
    if (on == g_mci_out || !g_c) return;
    g_mci_out = on;
    if (on) holly_raise(g_c, 1, 1);
    else holly_clear(g_c, 1, 1);
}

/* the console's AICA and sound CPU, or STILLBLEED's released model
 * (gamedesc.h aica_released_model; ILLBLEED_AICA_MODEL overrides) */
static int g_aica_model = -1;   /* ILLBLEED_AICA_MODEL: 1 released, 0 console, -1 the game's */
static int console_aica(void) {
    return g_aica_model >= 0 ? !g_aica_model : !game_ops()->hw.aica_released_model;
}

static void update_arm(void) {
    uint32_t pending = reg16(SCIEB) & reg16(SCIPD);
    if (!g_latched && pending) {
        unsigned bit = 0;
        while (!(pending & (1u << bit))) bit++;
        uint32_t mask = 1u << (bit > 7 ? 7 : bit);
        g_latched_level = ((reg16(SCILV0) & mask) ? 1u : 0u) | ((reg16(SCILV0 + 4) & mask) ? 2u : 0u) |
                          ((reg16(SCILV0 + 8) & mask) ? 4u : 0u);
        g_latched = 1;
    }
    /* The console raises no FIQ for an interrupt latched at level 0 (probe
     * disc 10: timer A and the sample interrupt at level 0 give 0 FIQs, the
     * bit stays pending in SCIPD and L reads 0).  The latch is kept, as the
     * console's L shows; M releases it as any other. */
    arm7_set_fiq(&g_arm, g_latched && (g_latched_level || !console_aica()));
}

/* ------------------------------------------------------------------------
 * voices
 * ---------------------------------------------------------------------- */
static void key_channels(void) {
    for (unsigned ch = 0; ch < 64; ch++) {
        aica_voice *v = &g_voice[ch];
        int on = (reg16(ch * 0x80u) & 0x4000) != 0;
        if (on && v->phase == EG_RELEASE) {
            aica_vregs r;
            aica_vregs_decode(&r, &g_regs[ch * 0x80u]);
            aica_voice_key_on(v, &r, g_ram);
            g_keyons++;
            if (g_usage) usage_keyon(&r);
            if (g_log)
                fprintf(stderr, "[aica] key on ch%u SA=0x%06X fmt=%u LSA=%u LEA=%u loop=%d oct=%d "
                                "fns=%u tl=%u disdl=%u pan=%u (sample %llu, vblank %llu)\n",
                        ch, r.start, r.format, r.loop_start, r.loop_end, r.loop, r.oct, r.fns, r.tl,
                        r.disdl, r.dipan, (unsigned long long)g_samples,
                        (unsigned long long)holly_raise_count(0, 3));
        } else if (!on && v->phase != EG_RELEASE) {
            aica_voice_key_off(v);
            g_keyoffs++;
        }
    }
}

static void wav_header(FILE *f, uint32_t frames) {
    uint32_t data = frames * 4u;
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    uint32_t v = 36 + data; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2);       /* PCM */
    s = 2; memcpy(h + 22, &s, 2);                /* channels */
    v = 44100; memcpy(h + 24, &v, 4);
    v = 44100 * 4; memcpy(h + 28, &v, 4);
    s = 4; memcpy(h + 32, &s, 2);
    s = 16; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, 44, f);
}

static void wav_frame(int16_t l, int16_t r) {
    if (!g_wav_path || g_wav_frames >= g_wav_limit) return;
    if (!g_wav) {
        if (!l && !r) return;                    /* start at the first sound */
        g_wav = fopen(g_wav_path, "wb");
        if (!g_wav) { fprintf(stderr, "[aica] cannot write %s\n", g_wav_path); g_wav_path = NULL; return; }
        wav_header(g_wav, 0);
        fprintf(stderr, "[aica] recording mixer output to %s from sample %llu\n", g_wav_path,
                (unsigned long long)g_samples);
    }
    int16_t fr[2] = {l, r};
    fwrite(fr, 2, 2, g_wav);
    if (++g_wav_frames == g_wav_limit) {
        wav_header(g_wav, (uint32_t)g_wav_frames);
        fclose(g_wav);
        g_wav = NULL;
        g_wav_path = NULL;
        fprintf(stderr, "[aica] WAV capture finished (%llu frames)\n", (unsigned long long)g_wav_frames);
    }
}

/* ILLBLEED_AICA_CLIPLOG=1: at the first frame per second whose mix goes past
 * 16 bits, log every sounding channel (registers, envelope, output) */
static void clip_log(int64_t left, int64_t right, unsigned playing, const int32_t *out_l, const int32_t *out_r,
                     const uint32_t *env, const int *phase) {
    static uint64_t next;
    if (g_samples < next) return;
    next = g_samples + 44100;
    uint16_t common = reg16(0x2800);
    fprintf(stderr, "[aica-clip] sample %llu (%.2f s) sum L=%lld R=%lld voices=%u MVOL=%u common=0x%04X\n",
            (unsigned long long)g_samples, g_samples / 44100.0, (long long)left, (long long)right, playing,
            common & 15, common);
    for (unsigned ch = 0; ch < 64; ch++) {
        if (!g_voice[ch].active && !out_l[ch] && !out_r[ch]) continue;
        aica_vregs r;
        aica_vregs_decode(&r, &g_regs[ch * 0x80u]);
        fprintf(stderr, "  ch%02u fmt=%u SA=%06X tl=%3u disdl=%2u dipan=%02X imxl=%2u isel=%2u env=%4u ph=%d "
                        "ar=%u d1r=%u d2r=%u dl=%u rr=%u krs=%u flt=%d q=%u flv0=%04X oct=%d fns=%u raw=%6d "
                        "out L=%6d R=%6d\n",
                ch, r.format, r.start, r.tl, r.disdl, r.dipan, r.imxl, g_regs[ch * 0x80u + 0x20] & 15, env[ch],
                phase[ch], r.ar, r.d1r, r.d2r, r.dl, r.rr, r.krs, r.filter, r.q, r.flv[0], r.oct, r.fns,
                g_voice[ch].dbg_raw, out_l[ch], out_r[ch]);
    }
    fprintf(stderr, "  EFSDL/EFPAN:");
    for (unsigned i = 0; i < 18; i++) {
        uint16_t e = reg16(0x2000 + 4 * i);
        fprintf(stderr, " %u/%02X", (e >> 8) & 15, e & 31);
    }
    fprintf(stderr, "\n");
}

static void mix(void) {
    int64_t left = 0, right = 0;
    unsigned playing = 0;
    int32_t out_l[64], out_r[64];
    uint32_t env[64];
    int phase[64];
    /* KYONEX takes effect at the next sample (real hardware, probe disc 2
     * page 7: the monitor read right after KYONEX still shows the old state,
     * for key on and key off alike) */
    if (g_kyonex) { g_kyonex = 0; key_channels(); }
    for (unsigned ch = 0; ch < 64; ch++) {
        aica_voice *v = &g_voice[ch];
        out_l[ch] = out_r[ch] = 0;
        if (!v->active) continue;
        playing++;
        aica_vregs r;
        aica_vregs_decode(&r, &g_regs[ch * 0x80u]);
        env[ch] = aica_voice_envelope(v);
        phase[ch] = v->phase;
        int32_t send;
        int e = aica_voice_step(v, &r, g_ram, &out_l[ch], &out_r[ch], &send, !g_dsp_on, (uint32_t)g_samples);
        left += out_l[ch];
        right += out_r[ch];
        if (send) aica_dsp_send(&g_dsp, r.isel, send);
        if (e == VEV_ENDED || e == VEV_SAMPLE_END) g_ends++;
        /* a sample without a loop that reaches its end stops the slot and
         * clears its KYONB, as a key-off does: a later KYONEX (for any
         * channel) must not start it again.  D2's sound driver (DOLPHIN.DRV)
         * leaves KYONB set on its one-shots, and every menu sound repeated at
         * its own length, stacking up (MAME's AICA clears it the same way).
         * Gated by the game (gamedesc.h game_hw, D2) until hardware
         * confirms it: Illbleed's golden stays as it was. */
        if (e == VEV_SAMPLE_END && game_ops()->hw.aica_oneshot_clears_kyonb) set_reg16(ch * 0x80u, (uint16_t)(reg16(ch * 0x80u) & ~0x4000u));
    }
    if (g_dsp_on) {
        /* effect DSP: runs on the previous sample's MIXS, then this
         * sample's sums are latched; EFREG 0..15 return through EFSDL/EFPAN
         * (slots 16/17, the CD-DA inputs, carry nothing here) */
        if (g_dsp_dirty) { aica_dsp_load_program(&g_dsp, g_regs); g_dsp_dirty = 0; }
        aica_dsp_set_ring(&g_dsp, reg16(0x2804));
        aica_dsp_step(&g_dsp, g_ram, AICA_RAM_MASK);
        aica_dsp_latch_mixs(&g_dsp);
        for (unsigned i = 0; i < 16; i++) {
            uint16_t ef = reg16(0x2000 + 4 * i);
            int32_t x = g_dsp.efreg[i];
            if (!((ef >> 8) & 15) || !x) continue;
            int32_t gl, gr;
            aica_send_gains_q15((ef >> 8) & 15, ef & 31, &gl, &gr);
            left += ((int64_t)x * gl) >> 15;
            right += ((int64_t)x * gr) >> 15;
            if (abs(x) > g_efreg_peak) g_efreg_peak = abs(x);
        }
    }
    if (g_cliplog && (left > 32767 || left < -32768 || right > 32767 || right < -32768))
        clip_log(left, right, playing, out_l, out_r, env, phase);
    if (playing > g_max_voices) g_max_voices = playing;
    /* hardware: unity sum of the direct outputs, MVOL, 16-bit saturation
     * (DAC18B: 18-bit output, i.e. 2 more bits of headroom) */
    uint16_t common = reg16(0x2800);
    if (common & 0x8000) left = right = (left + right) / 2;   /* MN: mono */
    int64_t master = aica_master_gain_q15(common & 15);
    left = (left * master) >> 15;
    right = (right * master) >> 15;
    if (common & 0x100) { left >>= 2; right >>= 2; }        /* DAC18B */
    int64_t over = left > right ? left : right, under = left < right ? left : right;
    int64_t mag = over > -under ? over : -under;
    if (mag > g_pre_peak) g_pre_peak = mag;
    if (mag > 32767) g_over_frames++;
    int32_t cl = (int32_t)(left < INT32_MIN ? INT32_MIN : left > INT32_MAX ? INT32_MAX : left);
    int32_t cr = (int32_t)(right < INT32_MIN ? INT32_MIN : right > INT32_MAX ? INT32_MAX : right);
    int16_t ol, orr;
    if (g_limit) {
        if (aica_limiter_run(&g_limiter, cl, cr, &ol, &orr) < 1.0) g_limited_frames++;
    } else {
        ol = (int16_t)(cl < -32768 ? -32768 : cl > 32767 ? 32767 : cl);
        orr = (int16_t)(cr < -32768 ? -32768 : cr > 32767 ? 32767 : cr);
    }
    if (ol || orr) g_audible++;
    int32_t pk = abs(ol) > abs(orr) ? abs(ol) : abs(orr);
    if (pk > g_peak) g_peak = pk;
    if (pk > g_get_peak) g_get_peak = pk;
#ifdef _WIN32
    if (pk > g_stat_peak) g_stat_peak = pk;
#endif
    wav_frame(ol, orr);
    if (g_host_audio) {
        g_out[g_out_n * 2] = ol;
        g_out[g_out_n * 2 + 1] = orr;
        if (++g_out_n == OUT_BLOCK) { audio_out_push(g_out, g_out_n); g_out_n = 0; }
    }
}

static void sample(void) {
    mix();
    g_samples++;
    uint16_t sci = reg16(SCIPD), mci = reg16(MCIPD);
    for (unsigned i = 0; i < 3; i++) {
        if (--g_timer_step[i] != 0) continue;
        uint16_t t = reg16(TIMER_A + 4 * i);
        g_timer_step[i] = 1u << ((t >> 8) & 7);
        uint16_t count = (uint16_t)((t + 1) & 0xFF);
        set_reg16(TIMER_A + 4 * i, (uint16_t)((t & 0xFF00) | count));
        if (count == 0) { sci |= (uint16_t)(0x40 << i); mci |= (uint16_t)(0x40 << i); }
    }
    sci |= 0x400;
    mci |= 0x400;
    set_reg16(SCIPD, sci);
    set_reg16(MCIPD, mci);
    update_arm();
}

/* ------------------------------------------------------------------------
 * registers
 * ---------------------------------------------------------------------- */
static void idle_check_driver(void);

static void arm_reset(void) {
    arm7_reset(&g_arm);
    idle_check_driver();
    arm7x_on_reset();
    g_running = 1;
    g_arm_budget = 0;
    g_latched = 0;
    g_arm_resets++;
    fprintf(stderr, "[aica] ARM7 released from reset (vector 0 = 0x%08X)\n",
            (unsigned)(g_ram[0] | g_ram[1] << 8 | g_ram[2] << 16 | (uint32_t)g_ram[3] << 24));
}

static uint32_t read_reg(uint32_t o, int width, int arm) {
    o &= 0x7FFFu;
    uint32_t w = o & ~1u;
    if (arm && w == REG_L) return g_latched_level;
    if (arm && w == REG_M) return 0;
    /* the console's timer registers read back 0 (count and prescale, from
     * the SH-4 and the ARM7: probe disc 10); the count runs inside */
    if ((w == TIMER_A || w == TIMER_A + 4 || w == TIMER_A + 8) && console_aica()) return 0;
    if (w == 0x2808) set_reg16(0x2808, (uint16_t)((reg16(0x2808) & 0xFF) | 0x0900));
    if (w == 0x2810) {
        /* channel monitor: loop flag, envelope phase and level of MSLC */
        aica_voice *v = &g_voice[(reg16(0x280C) >> 8) & 63];
        uint32_t eg = v->active ? aica_voice_envelope(v) : 0x1FFFu;
        set_reg16(0x2810, (uint16_t)((v->looped ? 0x8000 : 0) | (unsigned)v->phase << 13 | eg));
        if (width != 1 || (o & 1)) v->looped = 0;
    }
    if (w == 0x2814) set_reg16(0x2814, (uint16_t)g_voice[(reg16(0x280C) >> 8) & 63].ca);
    if (w >= 0x4000 && w < 0x45C8) {   /* TEMP/MEMS/MIXS/EFREG/EXTS live in the DSP */
        uint16_t dv;
        if (aica_dsp_reg_read(&g_dsp, w, &dv)) set_reg16(w, dv);
    }
    if (width == 1) return g_regs[o];
    return reg16(o);
}

static void write16(uint32_t o, uint16_t v, int arm) {
    if (o < 0x2000) {
        set_reg16(o, (o & 0x7F) == 0 ? (uint16_t)(v & 0x7FFF) : v);   /* KYONEX is not stored */
        if ((o & 0x7F) == 0 && (v & 0x8000)) g_kyonex = 1;   /* processed by the next sample (mix) */
        return;
    }
    switch (o) {
    case SCIEB: set_reg16(o, v & 0x7FF); update_arm(); return;
    case SCIPD: if (v & 0x20) set_reg16(SCIPD, reg16(SCIPD) | 0x20); update_arm(); return;
    case SCIRE: set_reg16(SCIPD, reg16(SCIPD) & ~v); update_arm(); return;
    case MCIEB: set_reg16(o, v & 0x7FF); update_main(); return;
    case MCIPD: if (v & 0x20) set_reg16(MCIPD, reg16(MCIPD) | 0x20); update_main(); return;
    case MCIRE: set_reg16(MCIPD, reg16(MCIPD) & ~v); update_main(); return;
    case TIMER_A: case TIMER_A + 4: case TIMER_A + 8: {
        unsigned i = (o - TIMER_A) / 4;
        unsigned step = 1u << ((v >> 8) & 7);
        if (step != (1u << ((reg16(o) >> 8) & 7))) g_timer_step[i] = step;
        set_reg16(o, v);
        return;
    }
    case REG_L: return;
    case REG_M:
        if (arm && (v & 1)) { g_latched = 0; update_arm(); }
        return;
    case ARMRST: {
        int held = reg16(ARMRST) & 1;
        set_reg16(o, v);
        if (held && !(v & 1)) arm_reset();
        if (v & 1) g_running = 0;
        return;
    }
    case 0x288C:
        set_reg16(o, v);
        if (v & 1) {   /* internal DMA: not modelled, completes at once */
            set_reg16(o, (uint16_t)(v & ~1u));
            set_reg16(SCIPD, reg16(SCIPD) | 0x10);
            set_reg16(MCIPD, reg16(MCIPD) | 0x10);
            update_arm();
            update_main();
        }
        return;
    default:
        set_reg16(o, v);
        if (o >= 0x3000 && o < 0x3C00) g_dsp_dirty = 1;          /* COEF, MADRS, MPRO */
        else if (o >= 0x4000 && o < 0x45C8) aica_dsp_reg_write(&g_dsp, o, v);
        return;
    }
}

static void write_reg(uint32_t o, int width, uint32_t v, int arm) {
    o &= 0x7FFFu;
    if (g_log == 1 && o >= 0x2000 && o != REG_M && o != SCIRE)
        fprintf(stderr, "[aica] %s W%d 0x%04X <- 0x%04X\n", arm ? "arm" : "sh4", width * 8, o, v & 0xFFFF);
    if (width == 1) {
        uint16_t old = reg16(o);
        uint16_t merged = (o & 1) ? (uint16_t)((old & 0x00FF) | (v & 0xFF) << 8) : (uint16_t)((old & 0xFF00) | (v & 0xFF));
        /* byte writes to the interrupt registers only carry the written byte's bits */
        uint16_t only = (o & 1) ? (uint16_t)((v & 0xFF) << 8) : (uint16_t)(v & 0xFF);
        uint32_t w = o & ~1u;
        if (w == SCIPD || w == SCIRE || w == MCIPD || w == MCIRE || w == REG_M) write16(w, only, arm);
        else write16(w, merged, arm);
        return;
    }
    write16(o & ~1u, (uint16_t)v, arm);
}

/* ---- ARM7 bus (non-RAM part; RAM below 0x800000 is the arm7.c fast path) ---- */
static uint32_t arm_read32(void *u, uint32_t a) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) return read_reg(a, 4, 1);
    return 0;
}
static uint16_t arm_read16(void *u, uint32_t a) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) return (uint16_t)read_reg(a, 2, 1);
    return 0;
}
static uint8_t arm_read8(void *u, uint32_t a) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) return (uint8_t)read_reg(a, 1, 1);
    return 0;
}
static void arm_write32(void *u, uint32_t a, uint32_t v) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) write_reg(a, 4, v, 1);
}
static void arm_write16(void *u, uint32_t a, uint16_t v) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) write_reg(a, 2, v, 1);
}
static void arm_write8(void *u, uint32_t a, uint8_t v) {
    (void)u;
    if ((a & 0xFF8000u) == 0x800000u) write_reg(a, 1, v, 1);
}

/* ---- SH-4 side ----
 * The console's AICA is brought up to the SH-4's time first (catch_up). */
static void catch_up(sh4_ctx *c);
static int g_peek;   /* aica_peek: an observer's reads (statehash) do not catch up */
void aica_peek(int on) { g_peek = on; }
static int sh4_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u;
    if (c && !g_peek && console_aica()) catch_up(c);
    *v = read_reg(a - AICA_BASE, size, 0);
    return 1;
}
static int sh4_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u;
    if (c && console_aica()) catch_up(c);
    write_reg(a - AICA_BASE, size, v, 0);
    return 1;
}

/* sh4rt.h: the host's local UTC offset at t (DST included), from the C
 * runtime's zone (TZ when set, else the system's) */
int64_t sh4rt_local_offset(int64_t t) {
    time_t tt = (time_t)t;
    struct tm lt;
#ifdef _WIN32
    if (localtime_s(&lt, &tt) != 0) return 0;
    lt.tm_isdst = 0;
    time_t back = _mkgmtime(&lt);
#else
    if (!localtime_r(&tt, &lt)) return 0;
    lt.tm_isdst = 0;
    time_t back = timegm(&lt);
#endif
    if (back == (time_t)-1) return 0;
    int64_t off = (int64_t)back - t;
    return off >= -16 * 3600 && off <= 16 * 3600 ? off : 0;
}
int64_t sh4rt_host_clock(void) {
    static int logged;
    if (!logged) {
        logged = 1;
        fprintf(stderr, "[rtc] the console's clock: the host's local time (ILLBLEED_RTC unset)\n");
    }
    int64_t t = (int64_t)time(NULL);
    return t + sh4rt_local_offset(t);
}

static uint32_t rtc_now(void) {
    /* ILLBLEED_RTC=<Unix seconds>: the clock starts there and runs on guest
     * time, so runs (and input-script replays) are reproducible; unset, the
     * host's local time (a Dreamcast's clock is set to local time) */
    static int init;
    static int64_t fixed = -1;
    if (!init) {
        const char *e = getenv("ILLBLEED_RTC");
        init = 1;
        if (e && *e) fixed = strtoll(e, NULL, 0);
    }
    int64_t unix_now = fixed >= 0 ? fixed + (int64_t)((g_c ? g_c->cycles : 0) / sh4rt_cpu_hz) : sh4rt_host_clock();
    /* 1950-01-01 to 1970-01-01: 7305 days */
    /* the host clock reaches the guest here: through the bug report's replay tape (replay.h) */
    return (uint32_t)replay_tape(RP_RTC, (uint32_t)(unix_now + 631152000 + g_rtc_offset));
}
static int rtc_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    switch (a & ~3u) {
    case RTC_BASE: *v = rtc_now() >> 16; return 1;
    case RTC_BASE + 4: *v = rtc_now() & 0xFFFF; return 1;
    case RTC_BASE + 8: *v = (uint32_t)g_rtc_we; return 1;
    }
    *v = 0;
    return 1;
}
static int rtc_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)c; (void)size;
    uint32_t now = rtc_now();
    switch (a & ~3u) {
    case RTC_BASE:
        if (g_rtc_we) g_rtc_offset += (int64_t)(((v & 0xFFFFu) << 16) | (now & 0xFFFFu)) - now;
        break;
    case RTC_BASE + 4:
        if (g_rtc_we) {
            g_rtc_offset += (int64_t)((now & 0xFFFF0000u) | (v & 0xFFFFu)) - now;
            g_rtc_we = 0;   /* writing the low half completes the update */
        }
        break;
    case RTC_BASE + 8: g_rtc_we = v & 1; break;
    }
    return 1;
}

/* ------------------------------------------------------------------------
 * scheduling
 * ---------------------------------------------------------------------- */
static uint64_t sample_cycle(uint64_t n) { return sh4rt_cycles_at(g_t0, n, SH4RT_AICA_HZ); }

static void stats(sh4_ctx *c) {
#ifdef _WIN32
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double el = (double)(now.QuadPart - g_stat_t0.QuadPart) / (double)g_qpf.QuadPart;
    if (el < 5.0) return;
    double guest_s = (double)(c->cycles - g_stat_cyc0) / (double)sh4rt_cpu_hz;
    double arm_s = (double)g_arm_ticks / (double)g_qpf.QuadPart;
    double frames = guest_s * 59.94;
    uint64_t ur = 0, dr = 0;
    uint32_t fill = 0;
    if (g_host_audio) audio_out_stats(&ur, &dr, &fill);
    double tps = tsc_per_second();
    double arm7_s = tps > 0 ? (double)(g_arm7_tsc - g_arm7_tsc_stat0) / tps : 0.0;
    fprintf(stderr, "[aica] %.0f samples/s, ARM7 %s %.2f MIPS, %.3f ms host/frame (%.1f%% of a core; ARM7 alone "
                    "%.3f ms, %s) | "
                    "keyon=%llu keyoff=%llu voices<=%u peak(5s)=%d audible=%.1f%% | out fill=%u "
                    "underruns=%llu dropped=%llu\n",
            (double)(g_samples - g_stat_samples0) / el, g_running ? "run" : "reset",
            (double)(g_arm.instructions - g_stat_instr0) / el / 1e6,
            frames > 0 ? arm_s * 1000.0 / frames : 0.0, arm_s * 100.0 / el,
            frames > 0 ? arm7_s * 1000.0 / frames : 0.0,
            arm7x_mode() == ARM7X_INTERP ? "interpreted" : arm7x_mode() == ARM7X_LOCKSTEP ? "lockstep" : "translated",
            (unsigned long long)g_keyons, (unsigned long long)g_keyoffs, g_max_voices, g_stat_peak,
            g_samples > g_stat_samples0 ? 100.0 * (double)(g_audible - g_stat_audible0) /
                                              (double)(g_samples - g_stat_samples0) : 0.0,
            fill, (unsigned long long)ur, (unsigned long long)dr);
    g_stat_t0 = now;
    g_stat_samples0 = g_samples;
    g_stat_instr0 = g_arm.instructions;
    g_stat_cyc0 = c->cycles;
    g_stat_audible0 = g_audible;
    g_stat_peak = 0;
    g_arm_ticks = 0;
    g_arm7_tsc_stat0 = g_arm7_tsc;
#else
    (void)c;
#endif
}

void aica_get_stats(aica_stats *s) {
    s->samples = g_samples;
    s->arm_instructions = g_arm.instructions;
    s->keyons = g_keyons;
    s->audible = g_audible;
    s->peak = g_get_peak;
    g_get_peak = 0;
    s->arm_running = g_running;
    s->arm_host_seconds = (double)g_total_ticks / (double)host_tick_freq();
}

/* ILLBLEED_AICA_USAGE=1: which channel features the game's key-ons use, and
 * the effect program it loaded (printed at exit) */
static struct {
    uint64_t n, fmt[4], loop, lpslnk, filter, voff, noise, krs, krs_rate0, krs_neg, plfo, alfo, lfore, adpcm_oct2;
    uint64_t send, send_only, filter_q[32];
    int krs_lo, krs_hi;
    uint16_t flv_lo[5], flv_hi[5];
    uint64_t oct[16], imxl[16], isel[16];
    uint32_t lfof_seen;
    int shown;
} U = {.krs_lo = 99, .krs_hi = -99, .flv_lo = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}};

static void usage_keyon(const aica_vregs *r) {
    U.n++;
    U.fmt[r->format & 3]++;
    U.loop += r->loop;
    U.lpslnk += r->link_loop;
    U.voff += r->voff;
    U.noise += r->noise;
    if (r->filter) { U.filter++; U.filter_q[r->q & 31]++; }
    U.oct[r->oct & 15]++;
    if (r->krs != 15) {
        int k = 2 * ((int)r->krs + r->oct) + (int)((r->fns >> 9) & 1);
        U.krs++;
        if (k < 0) U.krs_neg++;
        if (k < U.krs_lo) U.krs_lo = k;
        if (k > U.krs_hi) U.krs_hi = k;
        if (!r->ar || !r->d1r || !r->d2r || !r->rr) U.krs_rate0++;
    }
    if (r->plfos) U.plfo++;
    if (r->alfos) U.alfo++;
    if (r->plfos || r->alfos) U.lfof_seen |= 1u << r->lfof;
    U.lfore += r->lfore;
    if (r->format >= 2 && r->oct >= 2) U.adpcm_oct2++;
    if (r->imxl) { U.send++; U.imxl[r->imxl]++; U.isel[r->isel]++; if (!r->disdl) U.send_only++; }
    if ((r->plfos || r->alfos || (r->krs != 15 && U.shown < 4)) && U.shown < 12) {
        U.shown++;
        fprintf(stderr, "[aica-usage] key-on fmt=%u oct=%d fns=%u krs=%u ar=%u d1r=%u d2r=%u rr=%u dl=%u lfo: re=%u "
                        "f=%u pws=%u ps=%u aws=%u as=%u imxl=%u isel=%u disdl=%u lpf=%d q=%u flv=%04X/%04X/%04X/%04X/%04X "
                        "frates=%u/%u/%u/%u\n",
                r->format, r->oct, r->fns, r->krs, r->ar, r->d1r, r->d2r, r->rr, r->dl, r->lfore, r->lfof, r->plfows,
                r->plfos, r->alfows, r->alfos, r->imxl, r->isel, r->disdl, r->filter, r->q, r->flv[0], r->flv[1], r->flv[2],
                r->flv[3], r->flv[4], r->f_attack, r->f_decay1, r->f_decay2, r->f_release);
    }
    if (r->filter) {
        for (int i = 0; i < 5; i++) { if (r->flv[i] < U.flv_lo[i]) U.flv_lo[i] = r->flv[i]; if (r->flv[i] > U.flv_hi[i]) U.flv_hi[i] = r->flv[i]; }
    }
}

static void usage_summary(void) {
    fprintf(stderr, "[aica-usage] %llu key-ons: PCM16 %llu PCM8 %llu ADPCM %llu ADPCM-stream %llu; loop %llu, LPSLNK %llu, "
                    "noise %llu, VOFF %llu, filter on %llu, ADPCM with OCT>=2 %llu\n",
            (unsigned long long)U.n, (unsigned long long)U.fmt[0], (unsigned long long)U.fmt[1],
            (unsigned long long)U.fmt[2], (unsigned long long)U.fmt[3], (unsigned long long)U.loop,
            (unsigned long long)U.lpslnk, (unsigned long long)U.noise, (unsigned long long)U.voff,
            (unsigned long long)U.filter, (unsigned long long)U.adpcm_oct2);
    fprintf(stderr, "[aica-usage] KRS on %llu (2*(KRS+OCT)+FNS9 %d..%d, negative %llu, with a zero rate %llu); "
                    "PLFO %llu, ALFO %llu, LFORE %llu, LFOF mask 0x%08X\n",
            (unsigned long long)U.krs, U.krs_lo, U.krs_hi, (unsigned long long)U.krs_neg,
            (unsigned long long)U.krs_rate0, (unsigned long long)U.plfo, (unsigned long long)U.alfo,
            (unsigned long long)U.lfore, U.lfof_seen);
    fprintf(stderr, "[aica-usage] OCT:");
    for (int i = 0; i < 16; i++) if (U.oct[i]) fprintf(stderr, " %d:%llu", i >= 8 ? i - 16 : i, (unsigned long long)U.oct[i]);
    fprintf(stderr, "\n[aica-usage] effect send %llu (send only %llu); IMXL:", (unsigned long long)U.send,
            (unsigned long long)U.send_only);
    for (int i = 0; i < 16; i++) if (U.imxl[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)U.imxl[i]);
    fprintf(stderr, " ISEL:");
    for (int i = 0; i < 16; i++) if (U.isel[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)U.isel[i]);
    fprintf(stderr, " filter Q:");
    for (int i = 0; i < 32; i++) if (U.filter_q[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)U.filter_q[i]);
    fprintf(stderr, " FLV range:");
    for (int i = 0; i < 5; i++) fprintf(stderr, " %04X..%04X", U.flv_lo[i], U.flv_hi[i]);
    fprintf(stderr, "\n");
    /* the effect program as it stands now */
    aica_dsp_load_program(&g_dsp, g_regs);
    int used = 0, mem = 0, even = 0, nofl = 0, table = 0, adreb = 0, coefs = 0, madrs = 0;
    for (int i = 0; i < 128; i++) {
        const aica_dsp_insn *n = &g_dsp.insn[i];
        if (n->nop) continue;
        used++;
        if (n->mrd || n->mwt) { mem++; if (!(i & 1)) even++; nofl += n->nofl; table += n->table; adreb += n->adreb; }
        if (n->ysel == 1 && g_dsp.coef[i]) coefs++;
    }
    for (int i = 0; i < 64; i++) madrs += g_dsp.madrs[i] != 0;
    uint16_t rb = reg16(0x2804);
    fprintf(stderr, "[aica-usage] DSP program: %d steps used (last %d), %d memory accesses (%d on even steps, NOFL %d, "
                    "TABLE %d, ADREB %d), %d COEF in use, %d MADRS set; RBP=0x%06X RBL=%u (%u words); "
                    "MIXS wraps %llu, EFREG peak %d\n",
            used, g_dsp.last, mem, even, nofl, table, adreb, coefs, madrs, (rb & 0xFFF) << 11, (rb >> 13) & 3,
            0x2000u << ((rb >> 13) & 3), (unsigned long long)g_dsp.mixs_wraps, g_efreg_peak);
    fprintf(stderr, "[aica-usage] EFSDL/EFPAN:");
    for (unsigned i = 0; i < 18; i++) {
        uint16_t e = reg16(0x2000 + 4 * i);
        if ((e >> 8) & 15) fprintf(stderr, " out%u=%u/%02X", i, (e >> 8) & 15, e & 31);
    }
    fprintf(stderr, "\n");
}

static void aica_summary(void) {
    if (g_usage) usage_summary();
    aica_stats s;
    aica_get_stats(&s);
    double guest_s = (double)s.samples / 44100.0;
    fprintf(stderr, "[aica] summary: %.2f s guest audio, ARM7 %llu instructions (%.2f MIPS guest, %llu idle yields), "
                    "host %.3f s in ARM7+mixer = %.3f ms per 59.94 Hz frame; key-ons %llu, "
                    "audible frames %llu, peak %d\n",
            guest_s, (unsigned long long)s.arm_instructions,
            guest_s > 0 ? (double)s.arm_instructions / guest_s / 1e6 : 0.0, (unsigned long long)g_idle_yields,
            s.arm_host_seconds,
            guest_s > 0 ? s.arm_host_seconds * 1000.0 / (guest_s * 59.94) : 0.0,
            (unsigned long long)s.keyons, (unsigned long long)s.audible, g_peak);
    {
        double tps = tsc_per_second();
        double arm7_s = tps > 0 ? (double)g_arm7_tsc / tps : 0.0;
        fprintf(stderr, "[aica] ARM7 alone: host %.3f s = %.3f ms per 59.94 Hz frame\n", arm7_s,
                guest_s > 0 ? arm7_s * 1000.0 / (guest_s * 59.94) : 0.0);
    }
    arm7x_summary();
    fprintf(stderr, "[aica] mix before the 16-bit stage: peak %lld (%+.2f dBFS), %llu frames over full scale; %s"
                    " (%llu frames turned down)\n", (long long)g_pre_peak,
            g_pre_peak > 0 ? 20.0 * log10((double)g_pre_peak / 32768.0) : -999.0, (unsigned long long)g_over_frames,
            g_limit ? "limiter on (ILLBLEED_AUDIO_LIMITER=1)" : "hard saturation like the hardware",
            (unsigned long long)g_limited_frames);
    fprintf(stderr, "[aica] effect DSP %s: %d program steps, EFREG peak %d, MIXS wraps %llu\n",
            g_dsp_on ? "on" : "off (ILLBLEED_AICA_DSP=0)", g_dsp.last, g_efreg_peak,
            (unsigned long long)g_dsp.mixs_wraps);
    if (g_host_audio) {
        uint64_t ur, dr;
        uint32_t fill;
        audio_out_stats(&ur, &dr, &fill);
        audio_out_detail od;
        audio_out_info(&od);
        fprintf(stderr, "[aica] host output: %u frames buffered, %llu underruns, %llu frames dropped (ring full), "
                        "%llu frames skipped (late after a stall), target %.0f ms, rate %+.2f%%",
                fill, (unsigned long long)ur, (unsigned long long)dr, (unsigned long long)od.skipped, od.target_ms,
                (double)od.rate_adj_ppm / 1e4);
        if (od.null_device) fprintf(stderr, ", null device starved %llu frames", (unsigned long long)od.starved);
        fprintf(stderr, "\n");
    }
    if (g_wav) { wav_header(g_wav, (uint32_t)g_wav_frames); fclose(g_wav); g_wav = NULL; }
}

/* ------------------------------------------------------------------------
 * ARM7 idle yield (MANATEE.DRV main loop).
 *
 * The driver's main loop (loop head 0x194) moves host commands from the
 * SH-4 queue (0x2110), pops and runs up to four queued commands
 * (0x1CFC/0xD60), polls one channel through the channel monitor (0x93C,
 * channel = a counter bumped by 0xAC0) and checks two flags the FIQ handler
 * sets (0x22A, 0x228).  With both queues empty and both flags clear an
 * iteration only polls the next channel, so once the loop has made one
 * pass in a sample, arriving at the head again idle ends the ARM's work for
 * that sample (the rest of the sample's cycles are dropped, as if it
 * waited for the next sample).  The FIQ handler, command processing and
 * every flag-driven path run exactly as before; only the number of idle
 * polling passes per sample goes down (from about 3 to 1).
 * Off by default (exact ARM timing, which the Flycast oracle relies on);
 * ILLBLEED_ARM_IDLE=1 turns it on; ILLBLEED_ARM_IDLE=n (n > 1) also lets an
 * idle ARM also sleep through the next n-1 samples unless its FIQ is
 * pending (one idle pass per n samples: each channel is then re-polled
 * every 64 * n samples).  Enabled only when the loaded code matches the
 * expected driver (checked at every ARM reset).
 * ---------------------------------------------------------------------- */
#define IDLE_PC 0x194u
static int g_idle_ok;                /* set at each ARM reset */
static int g_idle_every = 1;         /* samples per idle pass (ILLBLEED_ARM_IDLE=n) */
static int g_idle_sleep;             /* samples left to sleep */

static uint32_t aram32(uint32_t a) {
    uint32_t v;
    memcpy(&v, g_ram + (a & (AICA_RAM_MASK & ~3u)), 4);
    return v;
}

static void idle_check_driver(void) {
    static const struct { uint32_t addr; uint32_t w[20]; int n; } sig[] = {
        {0x194, {0xEB000249, 0xEB0007DC, 0xEB0006D6, 0xEB0002EE, 0xEB0006D4, 0xEB0002EC, 0xEB0006D2,
                 0xEB0002EA, 0xEB0006D0, 0xEB0002E8, 0xEB0001DE, 0xE5DF9062, 0xE31900FF, 0x0A000002,
                 0x13A09000, 0xE5CF9052, 0xEAFFFFEE, 0xE5DF9048, 0xE31900FF, 0x0AFFFFEB}, 20},
        {0x2110, {0xE3A00A15, 0xE59F1058, 0xE5911000, 0xE59F3054, 0xE5932000, 0xE1510002, 0x0A00000B}, 7},
        {0x1CFC, {0xE3A00A0B, 0xE3A03A12, 0xE5931000, 0xE51F30C4, 0xE5932000, 0xE1510002, 0x03A01000,
                  0x0A000005}, 8},
        {0x0D60, {0xE1B01001, 0x01A0F00E}, 2},
    };
    const char *e = getenv("ILLBLEED_ARM_IDLE");
    int want = e && atoi(e) > 0;   /* opt-in: it changes ARM timing */
    if (e && atoi(e) > 1) g_idle_every = atoi(e) > 64 ? 64 : atoi(e);
    g_idle_sleep = 0;
    int match = 1;
    for (size_t i = 0; i < sizeof sig / sizeof sig[0]; i++)
        for (int k = 0; k < sig[i].n; k++)
            if (aram32(sig[i].addr + 4u * (uint32_t)k) != sig[i].w[k]) match = 0;
    g_idle_ok = want && match;
    fprintf(stderr, "[aica] ARM7 idle yield %s (one idle pass per %d sample%s)\n",
            !want ? "off (exact; ILLBLEED_ARM_IDLE=1 to enable)" : match ? "on (MANATEE main loop found)" : "off (driver not recognised)",
            g_idle_every, g_idle_every > 1 ? "s" : "");
}

/* at the loop head: would the coming pass only poll a channel? */
static int manatee_idle(void) {
    return aram32(aram32(0x2174)) == aram32(aram32(0x2178)) &&   /* SH-4 -> ARM queue empty */
           aram32(0x12000) == aram32(aram32(0x1C4C)) &&           /* command queue empty */
           g_ram[0x228] == 0 && g_ram[0x22A] == 0;                /* no FIQ-raised work */
}

static void run_arm_idle_aware(void) {
    if (g_idle_sleep > 0) {
        if (!(g_arm.fiq_line && !(g_arm.cpsr & ARM7_F))) {   /* nothing to wake it */
            g_idle_sleep--;
            g_arm_budget = 0;
            return;
        }
        g_idle_sleep = 0;
    }
    /* arriving at the head completes a full pass if we started at the head
     * or have arrived once already in this sample */
    int full = g_arm.r[15] == IDLE_PC;
    while (g_arm_budget > 0) {
        int hit;
        g_arm_budget -= arm7_run_to(&g_arm, g_arm_budget, IDLE_PC, &hit);
        if (!hit) break;
        if (full && manatee_idle()) {
            g_arm_budget = 0;
            g_idle_yields++;
            g_idle_sleep = g_idle_every - 1;
            break;
        }
        full = 1;
    }
}

/* one sample: the ARM7's 512 cycles, then the voices, timers and interrupts */
static void one_sample(void) {
    if (g_running) {
        uint64_t a0 = ARM_TSC();
        g_arm_budget += ARM_CYCLES_PER_SAMPLE * ARM7_COST_ONE;
        if (g_idle_ok) run_arm_idle_aware();
        else if (g_arm_budget > 0) g_arm_budget -= arm7x_run(&g_arm, g_arm_budget);
        g_arm7_tsc += ARM_TSC() - a0;
    }
    sample();
}

static void host_time(int64_t t0) {
    int64_t dt = host_ticks() - t0;   /* QueryPerformanceCounter on Windows, as before */
#ifdef _WIN32
    g_arm_ticks += (uint64_t)dt;
#endif
    g_total_ticks += (uint64_t)dt;
    hostprof_add(HOSTPROF_AICA, dt);
}

/* The console's AICA (console_aica): every sample whose time has come by
 * the SH-4's clock now, one at a time.  Called by the batch event and before
 * each SH-4 access to the AICA's registers, so the SH-4 sees CA and the
 * timers move sample by sample and a timer it writes overflows within a
 * sample (probe disc 10: CA steps by 1 between reads 1.8 us apart; TPHASE P0
 * 0.2-1.0 samples, where whole batches gave 10-63).  The ARM7 itself always
 * ran sample by sample.  The translated driver's check against sound RAM
 * stays once a batch. */
static uint64_t g_verify_at;   /* the sample from which arm7x_verify is due again */
static void catch_up(sh4_ctx *c) {
    if (sample_cycle(g_samples + 1) > c->cycles) return;
    int64_t t0 = host_ticks();
    if (g_running && g_samples >= g_verify_at) {
        arm7x_verify();   /* translated chunks: still the words in sound RAM? */
        g_verify_at = g_samples + AICA_BATCH;
    }
    do one_sample();
    while (sample_cycle(g_samples + 1) <= c->cycles);
    host_time(t0);
    update_main();
}

static void aica_event(sh4_ctx *c, void *u) {
    (void)u;
    if (console_aica()) {
        catch_up(c);
        stats(c);
        sh4rt_event_schedule(c, g_ev, sample_cycle(g_samples + AICA_BATCH));
        return;
    }
    /* STILLBLEED as released: catch up to the current guest time in
     * AICA_BATCH chunks (the SH-4 sees the AICA move a batch at a time) */
    uint64_t target = g_samples + AICA_BATCH;
    while (sample_cycle(target) <= c->cycles) target += AICA_BATCH;
    int64_t t0 = host_ticks();
    if (g_running) arm7x_verify();   /* translated chunks: still the words in sound RAM? */
    while (g_samples < target) one_sample();
    host_time(t0);
    update_main();
    stats(c);
    sh4rt_event_schedule(c, g_ev, sample_cycle(g_samples + AICA_BATCH));
}

void aica_init(sh4_ctx *c) {
    g_c = c;
    g_ram = sh4rt_aram();
    arm7_bus bus = {NULL, arm_read32, arm_read16, arm_read8, arm_write32, arm_write16, arm_write8};
    {   /* ILLBLEED_AICA_MODEL=released / console: the game's AICA model
         * (gamedesc.h aica_released_model) the other way, for A/B runs */
        const char *e = getenv("ILLBLEED_AICA_MODEL");
        g_aica_model = e && !strcmp(e, "released") ? 1 : e && !strcmp(e, "console") ? 0 : -1;
        if (e && *e && g_aica_model < 0)
            fprintf(stderr, "[aica] ILLBLEED_AICA_MODEL=%s not understood (released, console)\n", e);
        if (g_aica_model >= 0) fprintf(stderr, "[aica] AICA model: %s (ILLBLEED_AICA_MODEL)\n", e);
    }
    {   /* the ARM7 cost model: the console's (hw: probe discs 4 and 10, about
         * 8x slower than "current") unless the game keeps STILLBLEED's
         * released AICA (gamedesc.h aica_released_model: Illbleed);
         * ILLBLEED_ARM_COST=current / hw overrides */
        const char *m = getenv("ILLBLEED_ARM_COST");
        int hw = console_aica();
        if (m && *m) {
            if (!strcmp(m, "hw")) hw = 1;
            else if (!strcmp(m, "current")) hw = 0;
            else fprintf(stderr, "[aica] ILLBLEED_ARM_COST=%s not understood (current, hw)\n", m);
        }
        arm7_set_cost_model(hw ? ARM7_COST_HW : ARM7_COST_CURRENT);
        if (hw) fprintf(stderr, "[aica] ARM7 cost model: hardware (65/8 per access, 32/8 per internal cycle; "
                                "probe disc 10)\n");
    }
    arm7_init(&g_arm, g_ram, AICA_RAM_MASK, 0x00800000u, &bus);
    arm7x_init(&g_arm, &arm7x_builtin_image);
    for (int i = 0; i < 64; i++) aica_voice_init(&g_voice[i]);
    set_reg16(ARMRST, 0x0300);    /* as IllbleedRecomp: ARM not running until released */
    g_running = 0;

    const char *e = getenv("ILLBLEED_AICA_LOG");
    g_log = !e || !e[0] || e[0] == '0' ? 0 : !strcmp(e, "keyon") ? 2 : 1;   /* 2: key-ons only */
    e = getenv("ILLBLEED_AICA_CLIPLOG");
    g_cliplog = e && e[0] && e[0] != '0';
    e = getenv("ILLBLEED_AUDIO_LIMITER");
    g_limit = e && e[0] && e[0] != '0';
    e = getenv("ILLBLEED_AICA_DSP");
    g_dsp_on = !(e && e[0] == '0');
    e = getenv("ILLBLEED_AICA_USAGE");
    g_usage = e && e[0] && e[0] != '0';
    aica_dsp_init(&g_dsp);
    g_dsp_dirty = 1;
    aica_limiter_init(&g_limiter);
    g_wav_path = getenv("ILLBLEED_AUDIO_WAV");
    if (g_wav_path && !g_wav_path[0]) g_wav_path = NULL;
    e = getenv("ILLBLEED_AUDIO_WAV_SECONDS");
    g_wav_limit = (uint64_t)((e ? atof(e) : 20.0) * 44100.0);
    g_host_audio = audio_out_init() == 0;

    sh4rt_mmio_register(AICA_BASE, AICA_SIZE, sh4_read, sh4_write, NULL);
    sh4rt_mmio_register(RTC_BASE, 0x10u, rtc_read, rtc_write, NULL);
    g_ev = sh4rt_event_new(aica_event, NULL, "aica");
    g_t0 = c->cycles;
    g_samples = 0;
#ifdef _WIN32
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_stat_t0);
    g_qpc_init = g_stat_t0;
    g_tsc_init = ARM_TSC();
    g_stat_cyc0 = c->cycles;
#endif
    sh4rt_event_schedule(c, g_ev, sample_cycle(AICA_BATCH));
    atexit(aica_summary);
    fprintf(stderr, "[aica] init: host audio %s%s%s\n", g_host_audio ? "on" : "off",
            g_wav_path ? ", WAV capture -> " : "", g_wav_path ? g_wav_path : "");
}

/* ---- save states (savestate.c): everything the guest can observe, for the
 * SH-4 and the ARM7 (sound RAM is memory.c's).  New guest-visible AICA state
 * (DSP and others) goes here too: a state is only loaded by the build that
 * wrote it, so the layout may change freely.  Host output (ring, WAV, stats)
 * is not saved. ---- */
#include "savestate.h"
void aica_state_io(ss_io *io) {
    SS_VAR(io, g_regs);
    {   /* the ARM7 minus its host pointers (RAM, bus) */
        arm7 a = g_arm;
        SS_VAR(io, a);
        if (ss_loading(io)) {
            a.ram = g_arm.ram;
            a.ram_mask = g_arm.ram_mask;
            a.ram_limit = g_arm.ram_limit;
            a.bus = g_arm.bus;
            g_arm = a;
        }
    }
    SS_VAR(io, g_running);
    {   /* saved in whole ARM cycles, as before eighths: exact under the
         * default cost model (all its costs are whole cycles); under
         * ILLBLEED_ARM_COST=hw a save drops the budget's fraction (< 1 cycle) */
        int budget = g_arm_budget / ARM7_COST_ONE;
        SS_VAR(io, budget);
        if (ss_loading(io)) g_arm_budget = budget * ARM7_COST_ONE;
    }
    SS_VAR(io, g_timer_step);
    SS_VAR(io, g_voice);
    SS_VAR(io, g_kyonex);
    SS_VAR(io, g_latched);
    SS_VAR(io, g_latched_level);
    SS_VAR(io, g_t0);
    SS_VAR(io, g_samples);
    SS_VAR(io, g_mci_out);
    SS_VAR(io, g_rtc_offset);
    SS_VAR(io, g_rtc_we);
    SS_VAR(io, g_dsp);
    SS_VAR(io, g_dsp_dirty);
    SS_VAR(io, g_limiter);
    SS_VAR(io, g_idle_ok);
    SS_VAR(io, g_idle_sleep);
    /* indexes kept in the raw structures: the DSP's decoded program and the
     * limiter's ring position */
    if (ss_loading(io) && (!aica_dsp_state_ok(&g_dsp) || g_limiter.pos >= AICA_LIMIT_LOOKAHEAD)) {
        ss_fail(io, "bad AICA DSP or limiter state");
        return;
    }
    /* and in the voices and timers (review round 2 N3): the filter
     * envelope's phase indexes FLV[phase + 1] and its rate table (0..3); a
     * timer step is 1..128 (a 0 would wrap to 2^32 samples) */
    if (ss_loading(io)) {
        int bad = 0;
        for (int i = 0; i < 64; i++)
            bad |= g_voice[i].filter_phase < EG_ATTACK || g_voice[i].filter_phase > EG_RELEASE ||
                   g_voice[i].phase < EG_ATTACK || g_voice[i].phase > EG_RELEASE;
        for (int i = 0; i < 3; i++) bad |= g_timer_step[i] == 0 || g_timer_step[i] > 128;
        if (bad) {
            ss_fail(io, "bad AICA voice envelope phase or timer step");
            for (int i = 0; i < 64; i++) aica_voice_init(&g_voice[i]);
            for (int i = 0; i < 3; i++) g_timer_step[i] = 1;
            return;
        }
    }
    if (ss_loading(io) && g_c) {
        /* A state written on this clock has its sample timeline within a
         * batch of c->cycles: sample_cycle(g_samples - BATCH) <= cycles <
         * sample_cycle(g_samples + BATCH).  One from a build with another
         * SH-4 clock (v0.6.0 and older ran 200 MHz; ILLBLEED_CPU_HZ) is off
         * by ~0.25% of its guest time: the AICA would then race through
         * seconds of samples or stall.  Re-anchor it so the next sample is
         * due now (2 batches of slack: a due event not yet run is fine). */
        uint64_t now = g_c->cycles;
        if ((g_samples >= 2 * AICA_BATCH && sample_cycle(g_samples - 2 * AICA_BATCH) > now) ||
            sample_cycle(g_samples + 2 * AICA_BATCH) <= now) {
            fprintf(stderr, "[aica] state from another SH-4 clock: sample %llu re-anchored at cycle %llu\n",
                    (unsigned long long)g_samples, (unsigned long long)now);
            g_t0 = now + 1 - sh4rt_cycles_at(0, g_samples, SH4RT_AICA_HZ);
            sh4rt_event_schedule(g_c, g_ev, sample_cycle(g_samples + AICA_BATCH));
        }
    }
    if (ss_loading(io)) {   /* host output: the queued frames belong to the old timeline */
        const char *e = getenv("ILLBLEED_AUDIO_LOAD_FADE");   /* 0: the old hard cut (for A/B tests) */
        g_out_n = 0;
#ifdef _WIN32
        /* the 5 s statistics restart on the loaded timeline (the sample
         * and instruction counters went back) */
        QueryPerformanceCounter(&g_stat_t0);
        g_stat_samples0 = g_samples;
        g_stat_instr0 = g_arm.instructions;
        g_stat_cyc0 = g_c ? g_c->cycles : 0;
        g_stat_audible0 = g_audible;
        g_arm_ticks = 0;
#endif
        if (g_host_audio) audio_out_discontinuity(!(e && e[0] == '0'));
    }
}
