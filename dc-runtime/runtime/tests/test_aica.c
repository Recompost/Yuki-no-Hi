/* AICA integration test (runtime/src/aica.c, aica_voice.c, arm7.c):
 *   1. MANATEE.DRV boots on the ARM7 the way sdDrvInit expects: after the
 *      upload and the ARMRST release, the driver's execute counter leaves
 *      the 'DMPD' fill, passes 10, and its stat word reads 'EXEC'
 *      (SKIPs without extracted/files/AMAZON/MANATEE.DRV);
 *   2. register semantics: KYONEX not stored, MIDI status, timer A
 *      overflow -> SCIPD/MCIPD bit 6, byte writes to MCIRE, ISTEXT bit 1;
 *   3. voices: PCM16, PCM8 and ADPCM notes are audible, a non-looping note
 *      ends, key-off releases;
 *   3b. a D2 one-shot that ends clears KYONB (no restart on a later KYONEX);
 *   4. mixer levels for known TL/DISDL/DIPAN/MVOL values;
 *   5. the output limiter (bit-exact below full scale, no clipping above).
 * args: [path to MANATEE.DRV] */
#include "sh4.h"
#include "sh4rt.h"
#include "aica.h"
#include "../src/aica_voice.h"
#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
    fprintf(stderr, "\n"); } } while (0)

static sh4_ctx *c;

#define AREG(o) (0xA0700000u + (o))
#define ARAM(o) (0xA0800000u + (o))

static void run_seconds(double s) {
    uint64_t end = c->cycles + (uint64_t)(s * (double)sh4rt_cpu_hz);
    while (c->cycles < end) {
        c->cycles += 20000;
        if (c->cycles >= c->next_event) sh4_poll(c);
    }
}

static uint32_t aram32(uint32_t o) { return sh4_read32(c, ARAM(o)); }

static int g_skipped;   /* an input was missing: exit 77 (ctest: skipped) if nothing failed */
static void test_manatee(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("test_aica: SKIP MANATEE boot (%s not found)\n", path); g_skipped = 1; return; }
    static uint8_t drv[0x40000];
    size_t n = fread(drv, 1, sizeof drv, f);
    fclose(f);
    CHECK(n > 0x20 && memcmp(drv, "SDRV", 4) == 0, "MANATEE.DRV header");
    sh4_write32(c, AREG(0x2C00), 1);                    /* sdArm7ResetKeep */
    for (uint32_t o = 0; o < 0x200000u; o += 4) sh4_write32(c, ARAM(o), 0x44504D44u);  /* 'DMPD' */
    for (uint32_t o = 0; o + 0x20 < n; o += 4) {        /* the driver lands at 0, header dropped */
        uint32_t w;
        memcpy(&w, drv + 0x20 + o, 4);
        sh4_write32(c, ARAM(o), w);
    }
    uint32_t info = 0x20, stat_adr = aram32(info + 0xA8);
    printf("test_aica: MANATEE v%u.%u.%u, stat_adr=0x%X host_cmd_adr=0x%X\n", sh4_read8(c, ARAM(info)),
           sh4_read8(c, ARAM(info + 1)), sh4_read8(c, ARAM(info + 2)), stat_adr, aram32(info + 0xB0));
    CHECK(stat_adr > 0 && stat_adr < 0x200000, "stat_adr 0x%X", stat_adr);
    sh4_write32(c, AREG(0x2C00), 0);                    /* sdArm7ResetRel */
    uint32_t counter = 0, stat = 0;
    double t = 0;
    for (; t < 2.0; t += 0.01) {
        run_seconds(0.01);
        counter = aram32(stat_adr + 0x18);
        stat = aram32(info + 0xD8);
        if (counter != 0x44504D44u && counter >= 10 && stat == 0x43455845u) break;   /* 'EXEC' */
    }
    aica_stats s;
    aica_get_stats(&s);
    printf("test_aica: after %.2f s guest: counter=%u stat=0x%08X ARM7 %llu instructions\n", t, counter, stat,
           (unsigned long long)s.arm_instructions);
    CHECK(counter != 0x44504D44u && counter >= 10, "execute counter 0x%08X", counter);
    CHECK(stat == 0x43455845u, "driver stat 0x%08X, expected 'EXEC'", stat);
    CHECK(s.arm_running, "ARM7 running");
    /* the counter keeps moving */
    run_seconds(0.1);
    uint32_t later = aram32(stat_adr + 0x18);
    CHECK(later > counter, "counter %u -> %u", counter, later);
    sh4_write32(c, AREG(0x2C00), 1);                    /* hold the ARM7 again */
}

static void test_registers(void) {
    sh4_write32(c, AREG(0x1F80), 0xC000);               /* ch63: KYONEX|KYONB */
    CHECK((sh4_read32(c, AREG(0x1F80)) & 0xC000) == 0x4000, "KYONEX not stored, KYONB kept");
    sh4_write32(c, AREG(0x1F80), 0x8000);               /* key off again */
    CHECK((sh4_read32(c, AREG(0x2808)) & 0x0900) == 0x0900, "MIDI FIFOs empty");
    sh4_write32(c, AREG(0x28BC), 0x7FF);                /* MCIRE: clear all */
    CHECK((sh4_read32(c, AREG(0x28B8)) & 0x40) == 0, "MCIPD timer A clear");
    sh4_write32(c, AREG(0x2890), 0x00FE);               /* timer A: prescale 1, count 0xFE */
    run_seconds(0.001);
    CHECK(sh4_read32(c, AREG(0x28B8)) & 0x40, "timer A overflow -> MCIPD bit 6");
    CHECK(sh4_read32(c, AREG(0x28A0)) & 0x40, "timer A overflow -> SCIPD bit 6");
    CHECK(sh4_read32(c, AREG(0x28B8)) & 0x400, "sample bit");
    /* byte write to MCIRE carries only the written byte: clearing bit 6 via
     * the low byte must not clear bit 10 */
    sh4_write8(c, AREG(0x28BC), 0x40);
    uint32_t mci = sh4_read32(c, AREG(0x28B8));
    CHECK((mci & 0x40) == 0 && (mci & 0x400), "byte MCIRE: MCIPD 0x%04X", mci);
    /* main interrupt -> SB_ISTEXT bit 1 */
    sh4_write32(c, AREG(0x28B4), 0x40);                 /* MCIEB timer A */
    sh4_write32(c, AREG(0x2890), 0x00FF);
    run_seconds(0.005);   /* several AICA batches: don't depend on where the last one fell */
    CHECK(holly_status(1) & 2, "ISTEXT bit 1 set (0x%08X)", holly_status(1));
    sh4_write32(c, AREG(0x28B4), 0);
    CHECK(!(holly_status(1) & 2), "ISTEXT bit 1 clear");
    /* RTC: seconds since 1950 */
    uint32_t rtc = (sh4_read32(c, 0xA0710000u) << 16) | (sh4_read32(c, 0xA0710004u) & 0xFFFF);
    CHECK(rtc > 2366841600u, "RTC 0x%08X after 2025", rtc);   /* 2025-01-01 = 2366841600 since 1950 */
}

/* program channel ch to play `samples` samples of format fmt at SA */
static void voice(int ch, uint32_t sa, int fmt, uint32_t lea, int loop) {
    uint32_t b = (uint32_t)ch * 0x80u;
    sh4_write32(c, AREG(b + 0x04), sa & 0xFFFF);
    sh4_write32(c, AREG(b + 0x08), 0);                  /* LSA */
    sh4_write32(c, AREG(b + 0x0C), lea);                /* LEA */
    sh4_write32(c, AREG(b + 0x10), 31);                 /* AR = 31, D1R = D2R = 0 */
    sh4_write32(c, AREG(b + 0x14), 0x001F);             /* RR = 31 (~4 ms), DL = 0, KRS = 0 */
    sh4_write32(c, AREG(b + 0x18), 0);                  /* OCT 0, FNS 0: 44.1 kHz */
    sh4_write32(c, AREG(b + 0x24), 0x0F00);             /* DISDL 15, DIPAN centre */
    sh4_write32(c, AREG(b + 0x28), 0x0020);             /* TL 0, LPOFF */
    sh4_write32(c, AREG(b + 0x00), 0x4000 | (loop ? 0x200u : 0) | (uint32_t)fmt << 7 | ((sa >> 16) & 0x7F));
    sh4_write32(c, AREG(b + 0x00), 0xC000 | (loop ? 0x200u : 0) | (uint32_t)fmt << 7 | ((sa >> 16) & 0x7F));
}

static void key_off(int ch) {
    uint32_t b = (uint32_t)ch * 0x80u;
    uint32_t v = sh4_read32(c, AREG(b)) & ~0x4000u;
    sh4_write32(c, AREG(b), v | 0x8000);
}

static void test_voices(void) {
    aica_stats s;
    sh4_write32(c, AREG(0x2800), 0x000F);               /* MVOL 15 */
    /* PCM16: 100-sample sine period, 4410 samples, looping */
    for (uint32_t i = 0; i < 4410; i++) {
        int16_t v = (int16_t)(12000.0 * sin(2 * 3.14159265358979 * i / 100.0));
        sh4_write16(c, ARAM(0x100000 + 2 * i), (uint16_t)v);
    }
    aica_get_stats(&s);
    uint64_t k0 = s.keyons;
    voice(0, 0x100000, 0, 4400, 1);
    run_seconds(0.2);
    aica_get_stats(&s);
    printf("test_aica: PCM16 loop: peak %d, key-ons +%llu\n", s.peak, (unsigned long long)(s.keyons - k0));
    CHECK(s.keyons == k0 + 1, "PCM16 key-on");
    CHECK(s.peak > 8000 && s.peak <= 12100, "PCM16 peak %d", s.peak);
    key_off(0);
    run_seconds(0.3);
    aica_get_stats(&s);
    run_seconds(0.05);
    aica_get_stats(&s);
    CHECK(s.peak == 0, "released voice silent (peak %d)", s.peak);

    /* PCM8 square wave, non-looping: ends by itself */
    for (uint32_t i = 0; i < 2000; i++) sh4_write8(c, ARAM(0x120000 + i), (i / 50) & 1 ? 0x40 : 0xC0);
    voice(1, 0x120000, 1, 2000, 0);
    run_seconds(0.02);
    aica_get_stats(&s);
    printf("test_aica: PCM8: peak %d\n", s.peak);
    CHECK(s.peak > 12000, "PCM8 peak %d", s.peak);
    run_seconds(0.1);
    aica_get_stats(&s);
    run_seconds(0.02);
    aica_get_stats(&s);
    CHECK(s.peak == 0, "PCM8 one-shot ended (peak %d)", s.peak);

    /* ADPCM: codes alternating +7 / -7 magnitudes build a large waveform */
    for (uint32_t i = 0; i < 4000; i++) sh4_write8(c, ARAM(0x130000 + i), (i / 8) & 1 ? 0xFF : 0x77);
    voice(2, 0x130000, 2, 8000, 1);
    run_seconds(0.05);
    aica_get_stats(&s);
    printf("test_aica: ADPCM: peak %d\n", s.peak);
    CHECK(s.peak > 1000, "ADPCM peak %d", s.peak);
    /* channel monitor (MSLC = 2): KYONEX takes effect at the next sample, so
     * a read right after the key-off write still shows the old phase (real
     * hardware, probe disc 2 page 7); a moment later it reads release */
    sh4_write32(c, AREG(0x280C), 2u << 8);
    key_off(2);
    uint32_t mon = sh4_read32(c, AREG(0x2810));
    CHECK(((mon >> 13) & 3) != 3, "monitor right after KYONEX: old phase (0x%04X)", mon);
    /* until the AICA's next batch has run (a fixed time is a phase lottery:
     * batches are ~0.7-1.5 ms apart) */
    for (uint64_t ev = sh4rt_event_next(); sh4rt_event_next() == ev;) run_seconds(0.0001);
    mon = sh4_read32(c, AREG(0x2810));
    CHECK(((mon >> 13) & 3) == 3, "monitor phase release (0x%04X)", mon);
}

/* D2 (DOLPHIN.DRV) keys a one-shot on and never keys it off: when the sample
 * reaches LEA the slot stops, the monitor shows LP and release, and KYONB is
 * cleared, so a later KYONEX for another channel does not restart it (each
 * menu sound repeated at its own length for ever before).  D2 only for now
 * (g_sh4rt_game), so Illbleed's goldens are unchanged. */
static void oneshot_case(const char *what, int ch, uint32_t sa, int fmt, uint32_t lea) {
    aica_stats s;
    voice(ch, sa, fmt, lea, 0);                         /* one-shot: LPCTL 0 */
    run_seconds(0.2);                                   /* every case ends within ~0.1 s */
    sh4_write32(c, AREG(0x280C), (uint32_t)ch << 8);    /* MSLC */
    uint32_t mon = sh4_read32(c, AREG(0x2810)) & 0xFFFFu;
    uint32_t ca = sh4_read32(c, AREG(0x2814)) & 0xFFFFu;
    uint32_t r0 = sh4_read32(c, AREG((uint32_t)ch * 0x80u)) & 0xFFFFu;
    CHECK(mon & 0x8000u, "%s end: monitor LP set (0x%04X)", what, mon);
    CHECK(((mon >> 13) & 3) == 3, "%s end: monitor phase release (0x%04X)", what, mon);
    CHECK((mon & 0x1FFFu) == 0x1FFFu, "%s end: envelope off (0x%04X)", what, mon);
    CHECK(!(r0 & 0x4000u), "%s end: KYONB cleared (reg 0x%04X)", what, r0);
    aica_get_stats(&s);
    uint64_t k0 = s.keyons;
    voice(ch + 1, 0x140000, 1, 2000, 1);                /* another channel keyed on: KYONEX */
    run_seconds(0.2);
    aica_get_stats(&s);
    printf("test_aica: %s one-shot end: monitor 0x%04X CA %u, reg0 0x%04X, key-ons +%llu on a later KYONEX\n",
           what, mon, ca, r0, (unsigned long long)(s.keyons - k0));
    CHECK(s.keyons == k0 + 1, "%s: a later KYONEX keys on only the new channel (+%llu)", what,
          (unsigned long long)(s.keyons - k0));
    key_off(ch + 1);
    run_seconds(0.05);
}

static void test_oneshot_end(void) {
    sh4rt_game_id was = g_sh4rt_game;
    g_sh4rt_game = SH4RT_GAME_D2;   /* without the gate KYONB stays set: +3..+5 key-ons here */
    sh4_write32(c, AREG(0x2800), 0x000F);               /* MVOL 15 */
    for (uint32_t i = 0; i < 2000; i++) {
        sh4_write8(c, ARAM(0x140000 + i), (i / 50) & 1 ? 0x40 : 0xC0);
        sh4_write16(c, ARAM(0x150000 + 2 * i), (i / 50) & 1 ? 0x4000 : 0xC000);
        sh4_write8(c, ARAM(0x160000 + i), (i / 8) & 1 ? 0xFF : 0x77);
    }
    oneshot_case("PCM16", 10, 0x150000, 0, 2000);
    oneshot_case("PCM8", 12, 0x140000, 1, 2000);
    oneshot_case("ADPCM", 14, 0x160000, 2, 4000);
    g_sh4rt_game = was;
}

/* A small ARM7 program: timer A's FIQ counts into sound RAM 0x80 (the
 * handler clears SCIPD bit 6 through SCIRE and acknowledges M), the main
 * loop spins.  Run for `s` seconds with timer A at `level` (SCILV0..2) and
 * return the FIQ count; *scipd = SCIPD at the end. */
static uint32_t fiq_count_at_level(unsigned level, double s, uint32_t *scipd) {
    static const uint32_t prog[] = {
        0xEA00003Eu,                                         /* 0x00: b 0x100 */
        0, 0, 0, 0, 0, 0,                                    /* 0x04-0x18 */
        0xE2888001u,                                         /* 0x1C: add r8, r8, #1 */
        0xE5898000u,                                         /*       str r8, [r9]         (count) */
        0xE3A0A040u,                                         /*       mov r10, #0x40 */
        0xE50BA460u,                                         /*       str r10, [r11, #-0x460] (SCIRE) */
        0xE3A0A001u,                                         /*       mov r10, #1 */
        0xE58BA000u,                                         /*       str r10, [r11]       (M) */
        0xE25EF004u,                                         /*       subs pc, lr, #4 */
    };
    static const uint32_t main_[] = {
        0xE3A000D1u, 0xE121F000u,                            /* 0x100: FIQ mode (its bank) */
        0xE3A08000u, 0xE3A09080u,                            /* r8 = 0, r9 = 0x80 */
        0xE3A0B880u, 0xE28BBC2Du, 0xE28BB004u,               /* r11 = 0x802D04 (M) */
        0xE3A00013u, 0xE121F000u,                            /* SVC, I = F = 0 */
        0xEAFFFFFEu,                                         /* b . */
    };
    sh4_write32(c, AREG(0x2C00), 1);                         /* hold the ARM7 */
    for (uint32_t i = 0; i < sizeof prog / 4; i++) sh4_write32(c, ARAM(4 * i), prog[i]);
    for (uint32_t i = 0; i < sizeof main_ / 4; i++) sh4_write32(c, ARAM(0x100 + 4 * i), main_[i]);
    sh4_write32(c, ARAM(0x80), 0);
    sh4_write32(c, AREG(0x289C), 0);                         /* SCIEB off */
    sh4_write32(c, AREG(0x28A8), (level & 1) ? 0x40 : 0);    /* SCILV0..2: timer A's level */
    sh4_write32(c, AREG(0x28AC), (level & 2) ? 0x40 : 0);
    sh4_write32(c, AREG(0x28B0), (level & 4) ? 0x40 : 0);
    sh4_write32(c, AREG(0x28A4), 0x7FF);                     /* SCIRE: nothing pending */
    sh4_write32(c, AREG(0x2890), 0x0000);                    /* timer A: prescale 0, count 0 */
    sh4_write32(c, AREG(0x2C00), 0);                         /* release: the latch is cleared */
    sh4_write32(c, AREG(0x289C), 0x40);                      /* SCIEB: timer A */
    run_seconds(s);
    uint32_t n = aram32(0x80);
    *scipd = sh4_read32(c, AREG(0x28A0)) & 0xFFFF;
    sh4_write32(c, AREG(0x289C), 0);
    sh4_write32(c, AREG(0x2C00), 1);
    return n;
}

/* The console raises no FIQ at interrupt level 0; the bit stays pending in
 * SCIPD (probe disc 10 FQ_TIMA_L0 / FQ_SAMPLE_L0).  STILLBLEED's released
 * model (Illbleed) raised one at any level, and keeps doing so. */
static void test_fiq_level0(void) {
    sh4rt_game_id was = g_sh4rt_game;
    uint32_t sci;
    /* 0.1 s = 4410 samples: 17 overflows of timer A at prescale 0 */
    g_sh4rt_game = SH4RT_GAME_D2;
    uint32_t l2 = fiq_count_at_level(2, 0.1, &sci);
    CHECK(l2 >= 16 && l2 <= 18, "console model, level 2: %u FIQs (want 17)", l2);
    uint32_t l0 = fiq_count_at_level(0, 0.1, &sci);
    CHECK(l0 == 0, "console model, level 0: %u FIQs (want 0)", l0);
    CHECK(sci & 0x40, "console model, level 0: timer A stays pending in SCIPD (0x%04X)", sci);
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    uint32_t r0 = fiq_count_at_level(0, 0.1, &sci);
    CHECK(r0 >= 16 && r0 <= 18, "released model, level 0: %u FIQs (want 17, as released)", r0);
    printf("test_aica: timer A FIQs in 0.1 s: console level 2 %u, level 0 %u; released level 0 %u\n", l2, l0, r0);
    g_sh4rt_game = was;
}

/* The console's timer registers read 0 from the SH-4 (probe disc 10
 * TIMERS: count and prescale), while the count runs (it still overflows);
 * the released model reads the count back. */
static void test_timer_reads(void) {
    sh4rt_game_id was = g_sh4rt_game;
    sh4_write32(c, AREG(0x2C00), 1);
    sh4_write32(c, AREG(0x28A4), 0x7FF);                     /* SCIRE */
    g_sh4rt_game = SH4RT_GAME_D2;
    sh4_write32(c, AREG(0x2894), 0x0310);                    /* timer B: prescale 3, count 0x10 */
    run_seconds(0.001);
    uint32_t con = sh4_read32(c, AREG(0x2894)) & 0xFFFF;
    CHECK(con == 0, "console model: timer B reads 0x%04X (want 0)", con);
    run_seconds(0.05);                                       /* 2205 samples: (0x100-0x10)*8 = 1920 to overflow */
    CHECK(sh4_read32(c, AREG(0x28A0)) & 0x80, "console model: timer B still overflows (SCIPD 0x%04X)",
          sh4_read32(c, AREG(0x28A0)));
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    sh4_write32(c, AREG(0x28A4), 0x7FF);
    sh4_write32(c, AREG(0x2894), 0x0310);
    run_seconds(0.001);
    uint32_t rel = sh4_read32(c, AREG(0x2894)) & 0xFFFF;
    CHECK((rel & 0x700) == 0x300 && (rel & 0xFF) >= 0x10, "released model: timer B reads 0x%04X (the count)", rel);
    g_sh4rt_game = was;
}

/* The console model brings the AICA up to the SH-4's time on each register
 * access, so a timer the SH-4 sets to overflow at the next sample shows in
 * SCIPD 1.5 samples later with no scheduler event in between (probe disc 10
 * TPHASE: within a sample; whole 32-sample batches gave 10-63).  The
 * released model moves only at its batch event. */
static int timer_seen_after(sh4rt_game_id game, double samples) {
    sh4rt_game_id was = g_sh4rt_game;
    g_sh4rt_game = game;
    (void)sh4_read32(c, AREG(0x28A0));                       /* up to time */
    sh4_write32(c, AREG(0x28A4), 0x40);                      /* SCIRE: timer A */
    sh4_write32(c, AREG(0x2890), 0x00FF);                    /* overflows at the next sample */
    c->cycles += (uint64_t)(samples * (double)sh4rt_cpu_hz / 44100.0);   /* no sh4_poll */
    int seen = (sh4_read32(c, AREG(0x28A0)) & 0x40) != 0;
    run_seconds(0.002);                                      /* events again */
    g_sh4rt_game = was;
    return seen;
}

static void test_catch_up(void) {
    sh4_write32(c, AREG(0x2C00), 1);
    sh4_write32(c, AREG(0x289C), 0);
    int con = timer_seen_after(SH4RT_GAME_D2, 1.5);
    CHECK(con, "console model: timer A overflow visible 1.5 samples after the write");
    /* the released model: visible only once its batch event has run */
    int rel = timer_seen_after(SH4RT_GAME_ILLBLEED, 1.5);
    printf("test_aica: timer A overflow seen 1.5 samples after the write: console %d, released %d\n", con, rel);
    CHECK(!rel, "released model: the overflow waits for the batch event");
}

/* mixer levels for known register values (aica_voice.c), against the AICA's
 * documented attenuations (exactly 2^(-1/16) per TL step, 8 TL steps per DISDL/DIPAN step,
 * i.e. ~0.376 / ~3.01 dB; DISDL 0 = off, DIPAN level 15 = the other side off), unity at TL 0 /
 * DISDL 15 / DIPAN 0, MVOL 3 dB/step with 15 = 0 dB */
static uint8_t g_vram[AICA_RAM_SIZE];

static void vreg(uint8_t *b, unsigned off, uint16_t v) { b[off] = (uint8_t)v; b[off + 1] = (uint8_t)(v >> 8); }

static void level_case(const char *what, unsigned tl, unsigned disdl, unsigned dipan, double want_l, double want_r) {
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    vreg(b, 0x00, 0x4000 | 0x200);           /* KYONB, PCM16, loop, SA high 0 */
    vreg(b, 0x0C, 1000);                     /* LEA */
    vreg(b, 0x10, 31);                       /* AR 31 */
    vreg(b, 0x14, 31);                       /* RR 31 */
    vreg(b, 0x24, (uint16_t)(disdl << 8 | dipan));
    vreg(b, 0x28, (uint16_t)(tl << 8 | 0x20));   /* LPOFF */
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    aica_voice_key_on(&v, &r, g_vram);
    int32_t l = 0, rr = 0, dsp = 0;
    for (int i = 0; i < 8; i++) aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, (uint32_t)i);
    int ok = fabs(l - want_l) <= 1.0 + want_l * 0.002 && fabs(rr - want_r) <= 1.0 + want_r * 0.002;
    printf("test_aica: level %-28s L=%6d R=%6d (want %.0f / %.0f)\n", what, l, rr, want_l, want_r);
    CHECK(ok, "level %s: L=%d R=%d, want %.0f/%.0f", what, l, rr, want_l, want_r);
}

static void test_levels(void) {
    for (uint32_t i = 0; i < 2000; i++) { g_vram[2 * i] = 0x00; g_vram[2 * i + 1] = 0x40; }   /* PCM16 16384 */
    const double fs = 16384.0;
    level_case("TL 0 DISDL 15 centre", 0, 15, 0x00, fs, fs);
    level_case("TL 16 (-6.02 dB)", 16, 15, 0x00, fs * pow(2, -1.0), fs * pow(2, -1.0));
    level_case("TL 10 (-3.75 dB)", 10, 15, 0x00, fs * pow(2, -10 / 16.0), fs * pow(2, -10 / 16.0));
    level_case("TL 255 (-95.6 dB)", 255, 15, 0x00, 0, 0);
    level_case("DISDL 13 (-6 dB)", 0, 13, 0x00, fs * pow(2, -1.0), fs * pow(2, -1.0));
    level_case("DISDL 0 (off)", 0, 0, 0x00, 0, 0);
    level_case("DIPAN 0x02 (L -6 dB)", 0, 15, 0x02, fs * pow(2, -1.0), fs);
    level_case("DIPAN 0x12 (R -6 dB)", 0, 15, 0x12, fs, fs * pow(2, -1.0));
    level_case("DIPAN 0x0F (L off)", 0, 15, 0x0F, 0, fs);
    level_case("DIPAN 0x1F (R off)", 0, 15, 0x1F, fs, 0);
    CHECK(aica_master_gain_q15(15) == 32768, "MVOL 15 = 0 dB (%d)", aica_master_gain_q15(15));
    CHECK(aica_master_gain_q15(13) == 16384, "MVOL 13 = -6 dB (%d)", aica_master_gain_q15(13));
    CHECK(aica_master_gain_q15(0) == 0, "MVOL 0 = off (%d)", aica_master_gain_q15(0));
}

/* output limiter: frames that fit pass bit-exactly with the fixed delay;
 * a burst past full scale comes out turned down, never clipped */
static void test_limiter(void) {
    static aica_limiter lm;
    aica_limiter_init(&lm);
    const int d = AICA_LIMIT_LOOKAHEAD - 1, n = 40000;
    static int32_t in[40000];
    for (int i = 0; i < n; i++) {
        double s = sin(2 * 3.14159265358979 * i / 37.0);
        in[i] = (int32_t)lround((i >= 2000 && i < 2400 ? 60000.0 : 20000.0) * s);
    }
    int exact_before = 1, over = 0, max_out = 0, exact_after = 1;
    double min_g = 1.0;
    for (int i = 0; i < n + d; i++) {
        int16_t ol, orr;
        double g = aica_limiter_run(&lm, i < n ? in[i] : 0, i < n ? -in[i] : 0, &ol, &orr);
        int s = i - d;   /* the input frame now leaving */
        if (s < 0) { CHECK(ol == 0 && orr == 0, "limiter fills with silence"); continue; }
        if (g < min_g) min_g = g;
        if (abs(ol) > max_out) max_out = abs(ol);
        if (ol != (int16_t)lround(in[s] * g) || orr != (int16_t)lround(-in[s] * g)) over++;   /* the clamp was hit */
        if (s < 2000 - AICA_LIMIT_LOOKAHEAD && (ol != in[s] || orr != -in[s])) exact_before = 0;
        if (s > 30000 && (ol != in[s] || orr != -in[s])) exact_after = 0;
    }
    printf("test_aica: limiter: min gain %.3f, max |out| %d, clipped frames %d\n", min_g, max_out, over);
    CHECK(exact_before, "limiter passes frames that fit bit-exactly (before the burst)");
    CHECK(exact_after, "limiter recovers to bit-exact output after the release");
    CHECK(over == 0 && max_out <= 32767, "limiter: no clipped frame (%d), max %d", over, max_out);
    CHECK(min_g < 0.56 && min_g > 0.5, "limiter gain %.3f for a burst at 60000", min_g);
}

/* ------------------------------------------------------------------------
 * Effect DSP microcode (aica_dsp.c).  Each case is a hardware test vector:
 * MPRO words (64-bit, bit layout of the AICA manual), COEF/MADRS, RBP/RBL,
 * the inputs per sample (MIXS sums or MEMS pokes) and the expected EFREG
 * values / ring-buffer words.  test_aica --dsp-vectors prints them.
 * ---------------------------------------------------------------------- */
#include "../src/aica_dsp.h"

typedef struct {
    unsigned tra, twt, twa, xsel, ysel, ira, iwt, iwa, table, mwt, mrd, ewt, ewa, adrl, frcl, shift, yrl, negb, zero,
        bsel, nofl, masa, adreb, nxadr;
} mi;

static uint64_t enc(mi f) {
    return (uint64_t)f.tra << 57 | (uint64_t)f.twt << 56 | (uint64_t)f.twa << 49 | (uint64_t)f.xsel << 47 |
           (uint64_t)f.ysel << 45 | (uint64_t)f.ira << 39 | (uint64_t)f.iwt << 38 | (uint64_t)f.iwa << 33 |
           (uint64_t)f.table << 31 | (uint64_t)f.mwt << 30 | (uint64_t)f.mrd << 29 | (uint64_t)f.ewt << 28 |
           (uint64_t)f.ewa << 24 | (uint64_t)f.adrl << 23 | (uint64_t)f.frcl << 22 | (uint64_t)f.shift << 20 |
           (uint64_t)f.yrl << 19 | (uint64_t)f.negb << 18 | (uint64_t)f.zero << 17 | (uint64_t)f.bsel << 16 |
           (uint64_t)f.nofl << 15 | (uint64_t)f.masa << 9 | (uint64_t)f.adreb << 8 | (uint64_t)f.nxadr << 7;
}

static uint8_t g_dregs[0x8000];
static uint8_t g_dram[AICA_RAM_SIZE];
static aica_dsp g_d;
static int g_print_vectors;

static void dreg(uint32_t o, uint16_t v) { g_dregs[o] = (uint8_t)v; g_dregs[o + 1] = (uint8_t)(v >> 8); }

/* program: (step, word) pairs; coef: (index, 13-bit value) pairs */
static void dsp_case(const char *name, const uint64_t *prog, int nprog, const int *coef, int ncoef,
                     const uint16_t *madrs, int nmadrs, uint16_t ring) {
    memset(g_dregs, 0, sizeof g_dregs);
    memset(g_dram, 0, sizeof g_dram);
    for (int i = 0; i < nprog; i++) {
        uint32_t a = 0x3400 + 16 * (uint32_t)i;
        dreg(a, (uint16_t)(prog[i] >> 48));
        dreg(a + 4, (uint16_t)(prog[i] >> 32));
        dreg(a + 8, (uint16_t)(prog[i] >> 16));
        dreg(a + 12, (uint16_t)prog[i]);
    }
    for (int i = 0; i < ncoef; i += 2) dreg(0x3000 + 4 * (uint32_t)coef[i], (uint16_t)((unsigned)coef[i + 1] << 3));
    for (int i = 0; i < nmadrs; i++) dreg(0x3200 + 4 * (uint32_t)i, madrs[i]);
    aica_dsp_init(&g_d);
    aica_dsp_load_program(&g_d, g_dregs);
    aica_dsp_set_ring(&g_d, ring);
    if (g_print_vectors) {
        printf("vector %s: RBP/RBL reg 0x2804=0x%04X, MDEC_CT starts at 0\n", name, ring);
        for (int i = 0; i < nprog; i++)
            if (prog[i]) printf("  MPRO[%3d] = %016llX\n", i, (unsigned long long)prog[i]);
        for (int i = 0; i < ncoef; i += 2) printf("  COEF[%3d] = %d (reg 0x%04X)\n", coef[i], coef[i + 1], ((unsigned)coef[i + 1] << 3) & 0xFFFF);
        for (int i = 0; i < nmadrs; i++) if (madrs[i]) printf("  MADRS[%2d] = 0x%04X\n", i, madrs[i]);
    }
}

static int32_t sx24(int32_t v) { return (int32_t)((uint32_t)v << 8) >> 8; }

static void test_dsp_float(void) {
    CHECK(aica_dsp_pack(0) == 0x6000, "pack(0) = 0x%04X", aica_dsp_pack(0));
    CHECK(aica_dsp_pack(0x400000) == 0x0000, "pack(0x400000) = 0x%04X", aica_dsp_pack(0x400000));
    CHECK(aica_dsp_pack(-1) == 0xE7FF, "pack(-1) = 0x%04X", aica_dsp_pack(-1));
    CHECK(aica_dsp_pack(0x7FFFFF) == 0x07FF, "pack(max) = 0x%04X", aica_dsp_pack(0x7FFFFF));
    CHECK(aica_dsp_pack(-0x800000) == 0x8000, "pack(min) = 0x%04X", aica_dsp_pack(-0x800000));
    CHECK(aica_dsp_unpack(0x07FF) == 0x7FF800, "unpack(0x07FF) = 0x%X", aica_dsp_unpack(0x07FF));
    /* every 24-bit value: the float keeps 12 significant bits below the
     * sign run and truncates toward -infinity */
    int bad = 0;
    for (int32_t v = -0x800000; v <= 0x7FFFFF && bad < 5; v++) {
        uint16_t f = aica_dsp_pack(v);
        int32_t u = aica_dsp_unpack(f);
        unsigned e = (f >> 11) & 15;
        int32_t step = e >= 11 ? 1 : 1 << (11 - e);
        if (u > v || v - u >= step || aica_dsp_pack(u) != f) {
            if (!bad) fprintf(stderr, "float round trip: v=0x%06X f=0x%04X u=0x%06X\n", v & 0xFFFFFF, f, u & 0xFFFFFF);
            bad++;
        }
    }
    CHECK(!bad, "float pack/unpack round trip (%d bad)", bad);
}

static void test_dsp_programs(void) {
    const uint32_t mask = AICA_RAM_MASK;
    /* 1. pass-through: MIXS0 * COEF -> EFREG0; the DSP sees MIXS one sample late */
    {
        uint64_t p[] = {enc((mi){.xsel = 1, .ira = 0x20, .ysel = 1, .zero = 1}), enc((mi){.ewt = 1, .ewa = 0})};
        int coef[] = {0, 4095};
        dsp_case("pass-through", p, 2, coef, 2, NULL, 0, 0);
        int32_t in[4] = {0x12345, -0x40000, 0x7FFFF, 0};
        int ok = 1;
        for (int n = 0; n < 4; n++) {
            aica_dsp_send(&g_d, 3, 999);           /* another bus: ignored */
            aica_dsp_send(&g_d, 0, in[n]);
            aica_dsp_step(&g_d, g_dram, mask);
            aica_dsp_latch_mixs(&g_d);
            int32_t want = n == 0 ? 0 : (int32_t)(((int64_t)(in[n - 1] * 16) * 4095) >> 12) >> 8;
            if (g_print_vectors) printf("  sample %d: MIXS0 sum %d -> EFREG0 %d\n", n, in[n], want);
            if (g_d.efreg[0] != want) { ok = 0; fprintf(stderr, "pass-through n=%d: %d want %d\n", n, g_d.efreg[0], want); }
        }
        CHECK(ok, "DSP pass-through MIXS0 -> EFREG0");
    }
    /* 2. delay line through the ring buffer (linear, NOFL): write the input
     * at MADRS[0] + MDEC_CT, read it back at MADRS[1] = 5 + MDEC_CT: EFREG1
     * repeats the input 5 samples later; IWT two steps after MRD */
    for (int nofl = 1; nofl >= 0; nofl--) {
        uint64_t p[8] = {
            enc((mi){.xsel = 1, .ira = 0x00, .ysel = 1, .zero = 1}),            /* 0: ACC = MEMS0 * 4095 */
            enc((mi){.mwt = 1, .masa = 0, .nofl = (unsigned)nofl}),             /* 1: ring[MDEC] = SHIFTED */
            0,
            enc((mi){.mrd = 1, .masa = 1, .nofl = (unsigned)nofl}),             /* 3: read ring[5 + MDEC] */
            0,
            enc((mi){.iwt = 1, .iwa = 1}),                                      /* 5: MEMS1 = read of step 3 */
            enc((mi){.xsel = 1, .ira = 0x01, .ysel = 1, .zero = 1}),            /* 6: ACC = MEMS1 * 4095 */
            enc((mi){.ewt = 1, .ewa = 1}),                                      /* 7: EFREG1 */
        };
        int coef[] = {0, 4095, 6, 4095};
        uint16_t madrs[] = {0, 5};
        dsp_case(nofl ? "delay-5 linear (NOFL)" : "delay-5 float", p, 8, coef, 4, madrs, 2, 0x0010 /* RBP 0x8000, 8K */);
        int32_t x[40];
        int ok = 1, ram_ok = 1;
        for (int n = 0; n < 40; n++) {
            x[n] = (n * 0x13579 + 0x2468) % 0x7FFFFF - 0x400000;
            g_d.mems[0] = sx24(x[n]);
            aica_dsp_step(&g_d, g_dram, mask);
            /* ring word written this sample: at RBP + 2 * (MDEC_CT & 0x1FFF), MDEC_CT = -n */
            int32_t acc = (int32_t)(((int64_t)x[n] * 4095) >> 12);
            uint32_t a = 0x8000 + 2 * ((0u - (uint32_t)n) & 0x1FFF);
            uint16_t w = (uint16_t)(g_dram[a] | g_dram[a + 1] << 8);
            uint16_t ww = nofl ? (uint16_t)(acc >> 8) : aica_dsp_pack(acc);
            if (w != ww) { ram_ok = 0; if (n < 3) fprintf(stderr, "ring n=%d: %04X want %04X\n", n, w, ww); }
            /* before the delay fills: empty RAM (a zero word is 0x400000 as a float) */
            int32_t want = nofl ? 0 : (int32_t)(((int64_t)aica_dsp_unpack(0) * 4095) >> 12) >> 8;
            if (n >= 5) {
                int32_t back = nofl ? (int32_t)(((int64_t)x[n - 5] * 4095) >> 12 >> 8) * 256
                                    : aica_dsp_unpack(aica_dsp_pack((int32_t)(((int64_t)x[n - 5] * 4095) >> 12)));
                want = (int32_t)(((int64_t)back * 4095) >> 12) >> 8;
            }
            if (g_print_vectors && n < 8)
                printf("  sample %d: MEMS0=0x%06X -> ring[0x%05X]=0x%04X EFREG1=%d\n", n, x[n] & 0xFFFFFF, a, ww, want);
            if (g_d.efreg[1] != want) { ok = 0; if (n < 8) fprintf(stderr, "delay n=%d: %d want %d\n", n, g_d.efreg[1], want); }
        }
        CHECK(ram_ok, "DSP ring-buffer write (%s)", nofl ? "NOFL" : "float");
        CHECK(ok, "DSP delay line via the ring buffer (%s)", nofl ? "NOFL" : "float");
    }
    /* 3. coefficient multiply, accumulate (BSEL) and the shifter modes */
    {
        uint64_t p[] = {
            enc((mi){.xsel = 1, .ira = 0, .ysel = 1, .zero = 1}),                       /* 0: ACC = a * c0 */
            enc((mi){.xsel = 1, .ira = 1, .ysel = 1, .bsel = 1}),                       /* 1: ACC = b * c1 + ACC */
            enc((mi){.ewt = 1, .ewa = 0, .shift = 0, .xsel = 1, .ira = 2, .ysel = 1, .zero = 1}), /* 2: out0 = a*c0+b*c1; ACC = c * 4095 */
            enc((mi){.ewt = 1, .ewa = 1, .shift = 1, .xsel = 1, .ira = 2, .ysel = 1, .zero = 1}), /* 3: out1 = sat(2 * c) */
            enc((mi){.ewt = 1, .ewa = 2, .shift = 2, .xsel = 1, .ira = 2, .ysel = 1, .zero = 1}), /* 4: out2 = wrap(2 * c) */
            enc((mi){.ewt = 1, .ewa = 3, .shift = 0, .xsel = 1, .ira = 3, .ysel = 1, .negb = 1, .bsel = 0, .tra = 0}), /* 5: out3 = c; ACC = d*c5 - TEMP */
            enc((mi){.ewt = 1, .ewa = 4, .shift = 0}),                                  /* 6: out4 = d*c5 - TEMP[MDEC] */
        };
        int coef[] = {0, 2048, 1, -2048, 2, 4095, 3, 4095, 4, 4095, 5, -4096};
        dsp_case("multiply/accumulate/shift", p, 7, coef, 12, NULL, 0, 0);
        int32_t a = 0x300000, b = 0x100000, cc = 0x600000, d = -0x123456;
        g_d.mems[0] = a; g_d.mems[1] = b; g_d.mems[2] = cc; g_d.mems[3] = sx24(d);
        g_d.temp[0] = 0x010000;
        aica_dsp_step(&g_d, g_dram, mask);
        int32_t c2 = (int32_t)(((int64_t)cc * 4095) >> 12);
        int32_t want[5] = {
            ((int32_t)(((int64_t)a * 2048) >> 12) + (int32_t)(((int64_t)b * -2048) >> 12)) >> 8,
            0x7FFF,                                          /* 2 * 0x5FFA00 saturates */
            (int16_t)(sx24(c2 * 2) >> 8),                    /* wraps */
            c2 >> 8,
            ((int32_t)(((int64_t)d * -4096) >> 12) - 0x010000) >> 8};
        for (int i = 0; i < 5; i++) {
            if (g_print_vectors) printf("  EFREG%d = %d\n", i, want[i]);
            CHECK(g_d.efreg[i] == want[i], "DSP arithmetic EFREG%d = %d, want %d", i, g_d.efreg[i], want[i]);
        }
        CHECK(want[2] < 0, "SHFT 2 wraps to negative (%d)", want[2]);
    }
    /* 4. TEMP is a ring indexed by TWA/TRA + MDEC_CT: written with TWA 0,
     * read back with TRA 1 one sample later */
    {
        uint64_t p[] = {enc((mi){.xsel = 1, .ira = 0, .ysel = 1, .zero = 1}),
                        enc((mi){.twt = 1, .twa = 0, .tra = 1, .xsel = 0, .ysel = 1, .zero = 1}),   /* TEMP[MDEC] = in; ACC = TEMP[1+MDEC] */
                        enc((mi){.ewt = 1, .ewa = 2})};
        int coef[] = {0, 4095, 1, 4095};
        dsp_case("TEMP ring", p, 3, coef, 4, NULL, 0, 0);
        int ok = 1;
        int32_t prev = 0;
        for (int n = 0; n < 6; n++) {
            int32_t x = 0x100000 * (n + 1);
            g_d.mems[0] = x;
            aica_dsp_step(&g_d, g_dram, mask);
            int32_t want = n ? (int32_t)(((int64_t)prev * 4095) >> 12) >> 8 : 0;
            if (g_d.efreg[2] != want) { ok = 0; fprintf(stderr, "TEMP ring n=%d: %d want %d\n", n, g_d.efreg[2], want); }
            prev = (int32_t)(((int64_t)x * 4095) >> 12);
        }
        CHECK(ok, "DSP TEMP ring (1-sample delay through TWA 0 / TRA 1)");
    }
    /* 5. table read with ADRS_REG (ADRL from INPUTS[23:16], ADREB) and
     * NXADR; and the IWT timing (IWT one step after MRD gets the old value) */
    {
        uint64_t p[] = {
            enc((mi){.ira = 0, .adrl = 1}),                                     /* 0: ADRS = MEMS0 >> 16 = 5 */
            enc((mi){.mrd = 1, .table = 1, .masa = 2, .adreb = 1, .nofl = 1}), /* 1: read word MADRS[2] + 5 */
            enc((mi){.iwt = 1, .iwa = 4}),                                      /* 2: too early: MEMS4 = stale latch */
            enc((mi){.iwt = 1, .iwa = 5, .mrd = 1, .table = 1, .masa = 2, .adreb = 1, .nxadr = 1, .nofl = 1}), /* 3: MEMS5 = step 1's read; read +1 */
            0,
            enc((mi){.iwt = 1, .iwa = 6}),                                      /* 5: MEMS6 = step 3's read */
        };
        uint16_t madrs[] = {0, 0, 0x100};
        dsp_case("table/ADRS/NXADR", p, 6, NULL, 0, madrs, 3, 0x0002 /* RBP 0x1000 */);
        g_dram[0x1000 + 2 * 0x105] = 0x34; g_dram[0x1000 + 2 * 0x105 + 1] = 0x12;
        g_dram[0x1000 + 2 * 0x106] = 0xCD; g_dram[0x1000 + 2 * 0x106 + 1] = 0xAB;
        g_d.mems[0] = 0x050000;
        g_d.mems[4] = 0x777777;
        aica_dsp_step(&g_d, g_dram, mask);
        CHECK(g_d.adrs == 5, "ADRS_REG %u", g_d.adrs);
        CHECK(g_d.mems[5] == 0x123400, "MEMS5 = table[0x105] << 8 (0x%06X)", g_d.mems[5] & 0xFFFFFF);
        CHECK(g_d.mems[6] == sx24(0xABCD00), "MEMS6 = table[0x106] << 8 (0x%06X)", g_d.mems[6] & 0xFFFFFF);
        CHECK(g_d.mems[4] == 0, "IWT one step after MRD: stale latch (0x%06X)", g_d.mems[4] & 0xFFFFFF);
        if (g_print_vectors) printf("  table word 0x105=0x1234, 0x106=0xABCD, MEMS0=0x050000 -> MEMS5=0x123400 MEMS6=0xABCD00 MEMS4=0\n");
    }
    /* 6. the register-file view: TEMP/MEMS split in 8 + 16 bits */
    {
        aica_dsp_init(&g_d);
        aica_dsp_reg_write(&g_d, 0x4400 + 8 * 3, 0x56);
        aica_dsp_reg_write(&g_d, 0x4404 + 8 * 3, 0x9ABC);
        uint16_t lo = 0, hi = 0;
        aica_dsp_reg_read(&g_d, 0x4400 + 8 * 3, &lo);
        aica_dsp_reg_read(&g_d, 0x4404 + 8 * 3, &hi);
        CHECK(g_d.mems[3] == sx24(0x9ABC56) && lo == 0x56 && hi == 0x9ABC, "MEMS3 register view 0x%06X", g_d.mems[3]);
    }
}

/* the channel -> MIXS -> DSP -> EFREG -> EFSDL path through aica.c: a
 * PCM16 voice at DISDL 0 / IMXL 15 into MIXS 0, a one-step program copying
 * MIXS0 to EFREG0, EFSDL 15 centred: the output carries the voice */
static void test_dsp_integration(void) {
    aica_stats s;
    for (uint32_t i = 0; i < 4410; i++) {
        int16_t v = (int16_t)(12000.0 * sin(2 * 3.14159265358979 * i / 100.0));
        sh4_write16(c, ARAM(0x140000 + 2 * i), (uint16_t)v);
    }
    uint64_t p0 = enc((mi){.xsel = 1, .ira = 0x20, .ysel = 1, .zero = 1}), p1 = enc((mi){.ewt = 1, .ewa = 0});
    uint64_t w[2] = {p0, p1};
    for (int s2 = 0; s2 < 2; s2++)
        for (int k = 0; k < 4; k++) sh4_write32(c, AREG(0x3400 + 16 * s2 + 4 * k), (uint16_t)(w[s2] >> (48 - 16 * k)));
    sh4_write32(c, AREG(0x3000), 4095 << 3);
    sh4_write32(c, AREG(0x2000), 0x0F00);              /* EFSDL0 15, centre */
    voice(4, 0x140000, 0, 4400, 1);
    sh4_write32(c, AREG(4 * 0x80 + 0x24), 0x0000);     /* DISDL 0 */
    sh4_write32(c, AREG(4 * 0x80 + 0x20), 0x00F0);     /* IMXL 15, ISEL 0 */
    run_seconds(0.1);
    aica_get_stats(&s);
    run_seconds(0.1);
    aica_get_stats(&s);
    printf("test_aica: DSP return of a send-only voice: peak %d\n", s.peak);
    CHECK(s.peak > 11000 && s.peak <= 12100, "DSP-returned voice peak %d", s.peak);
    key_off(4);
    sh4_write32(c, AREG(0x2000), 0);
    run_seconds(0.1);
}

/* samples for a D1R 10 decay (DL 31) to fall 0x100 envelope units, at a KRS
 * and OCT */
static int decay_samples(unsigned krs, unsigned oct4) {
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    vreg(b, 0x00, 0x4000 | 0x200);
    vreg(b, 0x0C, 1000);
    vreg(b, 0x10, 31 | 10 << 6);                        /* AR 31, D1R 10 */
    vreg(b, 0x14, (uint16_t)(31 << 5 | krs << 10));     /* DL 31, KRS */
    vreg(b, 0x18, (uint16_t)(oct4 << 11));              /* OCT, FNS 0 */
    vreg(b, 0x24, 0x0F00);
    vreg(b, 0x28, 0x20);
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    aica_voice_key_on(&v, &r, g_vram);
    int32_t l, rr, dsp;
    int n = 0;
    while (n < 44100 * 60 && (v.phase == EG_ATTACK || aica_voice_envelope(&v) < 0x100)) {
        aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, (uint32_t)n);
        n++;
    }
    return n;
}

/* KRS (real hardware, probe disc 2 page 7): KRS 15 is off, and a negative
 * KRS + OCT adds nothing, so KRS 0 at OCT -3 decays exactly like KRS 15;
 * a positive KRS + OCT adds (KRS + OCT) * 2 (the manual; not measured) */
static void test_krs(void) {
    int t_off = decay_samples(15, 13), t_neg = decay_samples(0, 13), t_pos = decay_samples(2, 0);
    printf("test_aica: KRS: decay of 0x100 units %d samples (KRS 15), %d (KRS 0 OCT -3), %d (KRS 2 OCT 0)\n", t_off,
           t_neg, t_pos);
    CHECK(t_neg == t_off, "KRS 0 at OCT -3 adds nothing (%d vs %d samples)", t_neg, t_off);
    /* rate 20 + 4 = 24: the step period halves (256 -> 128 samples) */
    CHECK(abs(2 * t_pos - t_off) <= 256, "KRS 2 at OCT 0 doubles the rate (%d vs %d samples)", t_pos, t_off);
}

/* Probe disc 2 page 7 on real hardware: AR 10, D1R 14, DL 8, D2R 10, RR 15,
 * no key scaling; the monitor read every 80 ms of TMU0, which is 3537.03
 * AICA samples (page 8); key off right after the row-13 read, taking effect
 * at the next sample.  Row 0 is read before the key on is processed
 * (0x7FFF: LP 0, release, EG 0x1FFF).  The step machine reproduces every
 * row when the global sample clock is at 77..80 (mod 256) at key on; the
 * console's phase is unknown, so the test uses 78. */
static void test_envelope_hw(void) {
    static const int want_eg[22] = {0x1FFF, 254, 98, 35, 10, 16, 71, 126, 181, 237, 265,
                                    279, 293, 307, 389, 472, 555, 638, 721, 804, 887, 0x1FFF};
    static const char want_ph[] = "RAAAA111112222RRRRRRRR";
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    for (uint32_t i = 0; i < 0x200; i++) g_vram[0x10000 + i] = 0;
    vreg(b, 0x00, 0x4000 | 0x200 | 0x01);               /* KYONB, PCM16, loop, SA 0x10000 */
    vreg(b, 0x0C, 0x100);                               /* LEA */
    vreg(b, 0x10, (uint16_t)(10 | 14 << 6 | 10 << 11)); /* AR 10, D1R 14, D2R 10 */
    vreg(b, 0x14, (uint16_t)(15 | 8 << 5 | 15 << 10));  /* RR 15, DL 8, KRS 15 */
    vreg(b, 0x24, 0x0F00);
    vreg(b, 0x28, 0x20);
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    const uint32_t phase0 = 78;
    int32_t l, rr, dsp;
    uint32_t t = 0;
    int ok_all = 1;
    for (int j = 0; j < 22; j++) {
        uint32_t tj = (uint32_t)(j * 3537.03);
        for (; t < tj; t++) {
            if (t == 0) aica_voice_key_on(&v, &r, g_vram);   /* KYONEX before row 0, processed at sample 0 */
            aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, phase0 + t);
        }
        int eg = v.active ? (int)aica_voice_envelope(&v) : 0x1FFF;
        char ph = "A12R"[v.phase];
        int ok = eg == want_eg[j] && ph == want_ph[j];
        ok_all &= ok;
        printf("test_aica: env row %2d (%4u ms): EG %4d %c  hardware %4d %c%s\n", j, (unsigned)(j * 80), eg, ph,
               want_eg[j], want_ph[j], ok ? "" : "  MISMATCH");
        if (j == 13) aica_voice_key_off(&v);   /* KYONEX after the read: effective from the next sample */
    }
    CHECK(ok_all, "envelope matches probe disc 2 page 7 at every row");

    /* the attack from 0x280: L -= (L >> 4) + 1 per step, 66 steps to 0; at
     * rate 20 a step every 256 samples, 380 ms (the manual's attack time) */
    aica_voice_init(&v);
    vreg(b, 0x10, (uint16_t)(10 | 0 << 6));             /* AR 10, D1R 0 */
    aica_vregs_decode(&r, b);
    aica_voice_key_on(&v, &r, g_vram);
    CHECK(aica_voice_envelope(&v) == 0x280, "key on starts the attack at 0x280 (%u)", aica_voice_envelope(&v));
    uint32_t n = 0;
    while (v.phase == EG_ATTACK && n < 44100) aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, n++);
    CHECK(n > 66 * 256 - 256 && n <= 66 * 256, "attack at rate 20: %u samples, want 66 steps of 256", n);

    /* release at rate 30 ends at 0x3C0: 960 steps, six per 256 samples, so
     * 40,960 samples from 0 less the clock phase at key off (< 256); the
     * voice stops */
    aica_voice_key_off(&v);
    uint32_t n0 = n;
    while (v.active && n < n0 + 44100 * 2) aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, n++);
    CHECK(!v.active && n - n0 > 40960 - 256 && n - n0 <= 40960, "release from 0 to 0x3C0 at rate 30: %u samples", n - n0);
}

/* MIXS send gain 127/128 (real hardware, probe disc 2 rows 41/42; IMXL 13 /
 * TL 16 rows 29/30): a 0x4000 sample at TL 0 / IMXL 15 sends 0x3F800, a
 * 0x7FFF one 0x7EFF0, IMXL 13 and TL 16 halve it; the direct path is unity */
static void send_case(int16_t s, unsigned tl, unsigned imxl, int32_t want) {
    for (uint32_t i = 0; i < 64; i++) { g_vram[0x20000 + 2 * i] = (uint8_t)s; g_vram[0x20000 + 2 * i + 1] = (uint8_t)((uint16_t)s >> 8); }
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    vreg(b, 0x00, 0x4000 | 0x200 | 0x02);               /* SA 0x20000 */
    vreg(b, 0x0C, 32);
    vreg(b, 0x10, 31);
    vreg(b, 0x14, 31 | 15 << 10);
    vreg(b, 0x20, (uint16_t)(imxl << 4));
    vreg(b, 0x24, 0x0F00);
    vreg(b, 0x28, (uint16_t)(tl << 8 | 0x20));
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    aica_voice_key_on(&v, &r, g_vram);
    int32_t l = 0, rr = 0, dsp = 0;
    for (uint32_t i = 0; i < 8; i++) aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, i);
    printf("test_aica: MIXS send of 0x%04X at TL %u IMXL %u: 0x%05X (want 0x%05X), direct %d\n", (uint16_t)s, tl,
           imxl, dsp, want, l);
    CHECK(dsp == want, "MIXS send 0x%04X TL %u IMXL %u: 0x%05X, want 0x%05X", (uint16_t)s, tl, imxl, dsp, want);
    if (tl == 0) CHECK(l == s, "direct output unity (%d vs %d)", l, s);
}

static void test_send_gain(void) {
    send_case(0x4000, 0, 15, 0x3F800);
    send_case(0x7FFF, 0, 15, 0x7EFF0);
    send_case(0x4000, 0, 13, 0x1FC00);
    send_case(0x4000, 16, 15, 0x1FC00);
}

/* pitch: OCT -3, FNS 0x155 advances (1024 + 341) / 1024 / 8 samples per
 * output sample exactly (no FNS bits lost at negative octaves) */
static void test_pitch(void) {
    for (uint32_t i = 0; i < 0x8000; i++) { g_vram[2 * i] = (uint8_t)i; g_vram[2 * i + 1] = (uint8_t)(i >> 8); }   /* ramp */
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    vreg(b, 0x00, 0x4000);
    vreg(b, 0x0C, 0x7000);
    vreg(b, 0x10, 31);
    vreg(b, 0x14, 31 | 15 << 10);
    vreg(b, 0x18, (uint16_t)(13u << 11 | 0x155));
    vreg(b, 0x24, 0x0F00);
    vreg(b, 0x28, 0x20);
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    aica_voice_key_on(&v, &r, g_vram);
    int32_t l, rr, dsp;
    const int n = 44100;
    for (int i = 0; i < n; i++) aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, (uint32_t)i);
    double pos = v.ca + v.frac / (double)(1u << AICA_PHASE_BITS), want = n * (1365.0 / 1024.0) / 8.0;
    printf("test_aica: pitch OCT -3 FNS 0x155: position %.4f after 1 s, want %.4f\n", pos, want);
    CHECK(fabs(pos - want) < 0.01, "pitch at OCT -3 exact (%.4f vs %.4f)", pos, want);
}

/* low-pass: FLV 0x1FF8 / Q 4 is "through" (bit-exact); FLV 0x1900 (~630 Hz
 * on the manual's graph) passes 100 Hz and cuts 5 kHz by > 20 dB */
static double filter_gain(uint16_t flv, unsigned q, double hz, int *exact) {
    const int n = 8192;
    for (int i = 0; i < n + 8; i++) {
        int16_t s = (int16_t)lround(16000.0 * sin(2 * 3.14159265358979 * hz * i / 44100.0));
        g_vram[2 * i] = (uint8_t)s; g_vram[2 * i + 1] = (uint8_t)((uint16_t)s >> 8);
    }
    uint8_t b[0x80];
    memset(b, 0, sizeof b);
    vreg(b, 0x00, 0x4000);
    vreg(b, 0x0C, (uint16_t)(n + 4));
    vreg(b, 0x10, 31);
    vreg(b, 0x14, 31 | 15 << 10);
    vreg(b, 0x24, 0x0F00);
    vreg(b, 0x28, (uint16_t)q);                              /* TL 0, filter on */
    for (int i = 0; i < 5; i++) vreg(b, 0x2C + 4 * i, flv);
    aica_vregs r;
    aica_vregs_decode(&r, b);
    aica_voice v;
    aica_voice_init(&v);
    aica_voice_key_on(&v, &r, g_vram);
    double pk = 0;
    *exact = 1;
    for (int i = 0; i < n; i++) {
        int32_t l, rr, dsp;
        int32_t raw;
        aica_voice_step(&v, &r, g_vram, &l, &rr, &dsp, 0, (uint32_t)i);
        raw = v.dbg_raw;
        if (l != raw) *exact = 0;
        if (i > n / 2 && fabs((double)l) > pk) pk = fabs((double)l);
    }
    return 20 * log10(pk / 16000.0);
}

static void test_filter(void) {
    int ex;
    double g = filter_gain(0x1FF8, 4, 1000, &ex);
    CHECK(ex, "FLV 0x1FF8 Q 4 is through (gain %.2f dB)", g);
    double lo = filter_gain(0x1900, 4, 100, &ex), hi = filter_gain(0x1900, 4, 5000, &ex);
    printf("test_aica: filter FLV 0x1900 Q4: 100 Hz %.2f dB, 5 kHz %.2f dB\n", lo, hi);
    CHECK(fabs(lo) < 0.5, "filter passes 100 Hz (%.2f dB)", lo);
    CHECK(hi < -25, "filter cuts 5 kHz (%.2f dB)", hi);
}

/* aica_tables.inc (review M5) against the C library computation it replaced,
 * written as aica_voice.c had it, compiled with the same options, in both
 * rounding modes.  With the UCRT (clang-cl / MSVC) every entry must match:
 * that is what keeps the clang-cl build's guest state unchanged.  With
 * another C runtime the count of differing entries is printed: those are the
 * differences the table removes. */
#include "../src/aica_tables.inc"
static const float k_flv_hz_ref[31] = {
    0.17f, 0.23f, 0.32f, 0.45f, 0.61f, 0.85f, 1.2f, 1.74f, 2.39f, 3.23f, 4.14f, 5.47f, 7.22f, 9.54f, 13.8f, 21.2f,
    30.2f, 41.8f, 62.3f, 84.9f, 112.1f, 152.6f, 214.2f, 291.7f, 412.6f, 629.2f, 1024.2f, 1729.6f, 2579.1f, 3964.2f,
    7307.8f};
static double flv_cutoff_ref(uint32_t flv) {
    if (flv >= 0x1E8Au) return 0;
    unsigned k = flv >> 8;
    double lo = k_flv_hz_ref[k], hi = k < 30 ? k_flv_hz_ref[k + 1] : 19500.0;
    double span = k < 30 ? 256.0 : (double)(0x1E8Au - 0x1E00);
    return lo * pow(hi / lo, (double)(flv & 0xFF) / span);
}
static uint64_t dbits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
/* distance in units in the last place between a computed double and a table entry */
static uint64_t ulps(double a, uint64_t tb) {
    uint64_t ua = dbits(a);
    int64_t oa = (ua >> 63) ? -(int64_t)(ua & 0x7FFFFFFFFFFFFFFFull) : (int64_t)ua;
    int64_t ob = (tb >> 63) ? -(int64_t)(tb & 0x7FFFFFFFFFFFFFFFull) : (int64_t)tb;
    return oa > ob ? (uint64_t)(oa - ob) : (uint64_t)(ob - oa);
}

/* The checked-in table is what the game uses; this test only checks that it
 * holds the right function.  It is compared with this C runtime's sin, cos
 * and pow within 2 ulp (and the integer gain tables within 1), not bit for
 * bit: a math library is allowed last-bit differences, and a Windows update
 * of ucrtbase.dll (or a static-UCRT or llvm-mingw build) could otherwise fail
 * the test with nothing wrong (review round 2 N13; a static-UCRT build
 * already differed in 10 sin() entries when the table was made).  The exact
 * difference count is printed for information. */
static void test_filter_tables(void) {
    int exact = 0, far = 0;
    unsigned csr0 = _mm_getcsr();
    for (int rz = 0; rz < 2; rz++) {
        _mm_setcsr((csr0 & ~0x6000u) | (rz ? 0x6000u : 0));
        for (unsigned v = 0; v < AICA_FILTER_N; v++) {
            const double rate = 44100.0, pi = 3.14159265358979323846;
            double fc = flv_cutoff_ref(v);
            double w = 2.0 * pi * (fc > 0.1 ? fc : 0.1) / rate;
            exact += (dbits(sin(w)) != k_filter_sin[rz][v]) + (dbits(cos(w)) != k_filter_cos[rz][v]);
            /* the bypass test is a comparison: only a cutoff right at 0.45 x the rate could flip it */
            int bypass = fc <= 0 || fc > 0.45 * rate;
            int d = ulps(sin(w), k_filter_sin[rz][v]) > 2 || ulps(cos(w), k_filter_cos[rz][v]) > 2 ||
                    (bypass != k_filter_bypass[rz][v] && fabs(fc - 0.45 * rate) > 1e-6 * rate);
            if (d && far < 6)
                printf("test_aica: filter table %s FLV 0x%04X: sin %016llX/%016llX cos %016llX/%016llX bypass %d/%d\n",
                       rz ? "RZ" : "RN", v, (unsigned long long)dbits(sin(w)), (unsigned long long)k_filter_sin[rz][v],
                       (unsigned long long)dbits(cos(w)), (unsigned long long)k_filter_cos[rz][v], bypass,
                       k_filter_bypass[rz][v]);
            far += d;
        }
        for (unsigned q = 0; q < 32; q++) {
            double p = pow(10.0, (0.75 * (double)q - 3.0) / 20.0);
            exact += dbits(p) != k_filter_q[rz][q];
            int d = ulps(p, k_filter_q[rz][q]) > 2;
            if (d && far < 6) printf("test_aica: filter table %s Q %u differs\n", rz ? "RZ" : "RN", q);
            far += d;
        }
        for (int i = 0; i < 255; i++) {
            int32_t g = (int32_t)lround(32768.0 * pow(2.0, -(double)i / 16.0));
            exact += g != k_gain_table[i];
            far += g - k_gain_table[i] > 1 || k_gain_table[i] - g > 1;
        }
        for (int i = 1; i < 16; i++) {
            int32_t g = (int32_t)lround(32768.0 * pow(2.0, -(double)(15 - i) / 2.0));
            exact += g != k_master_table[i];
            far += g - k_master_table[i] > 1 || k_master_table[i] - g > 1;
        }
    }
    _mm_setcsr(csr0);
    CHECK(far == 0, "aica_tables.inc holds the filter, Q and gain functions in both rounding modes "
                    "(%d entries more than 2 ulp / 1 step from this C runtime)", far);
    printf("test_aica: this C runtime's pow/sin/cos differ from aica_tables.inc in the last bit in %d entries "
           "(the table keeps the game independent of them)\n", exact);
}

/* ILLBLEED_G2_COST=hw (dma.c): SH-4 accesses to sound RAM / AICA registers
 * cost what probe discs 4 and 5 measured; off, they cost nothing.  Runs last
 * (it switches the model on for the whole runtime) and switches it off. */
static void test_g2_cost(void) {
    uint64_t t0 = c->cycles;
    for (int i = 0; i < 8; i++) sh4_mmio_write(c, 0xA0800000u + 4u * (uint32_t)i, 0, 4);
    (void)sh4_mmio_read(c, 0xA0800000u, 4);
    CHECK(c->cycles == t0, "G2 cost off: sound RAM accesses cost nothing (%llu cycles)",
          (unsigned long long)(c->cycles - t0));
#ifdef _WIN32
    _putenv("ILLBLEED_G2_COST=hw");
#else
    setenv("ILLBLEED_G2_COST", "hw", 1);
#endif
    dma_init(c);
    CHECK(sh4rt_g2_cost_hw, "ILLBLEED_G2_COST=hw switches the model on");
    t0 = c->cycles;
    for (int i = 0; i < 8; i++) sh4_mmio_write(c, 0xA0800000u + 4u * (uint32_t)i, 0, 4);
    CHECK(c->cycles - t0 == 7u * 104u, "8 back-to-back 32-bit G2 writes: 7 waits of 104 (got %llu)",
          (unsigned long long)(c->cycles - t0));
    uint32_t st = sh4_mmio_read(c, 0xA05F688Cu, 4);
    CHECK((st & 0x11u) == 0x11u && c->cycles - t0 == 7u * 104u + 17u,
          "G2 FIFO status busy while a write is pending (0x%X), 17 cycles", st);
    t0 = c->cycles;
    (void)sh4_mmio_read(c, 0xA0800000u, 4);
    CHECK(c->cycles - t0 == 104u - 17u + 253u, "a sound RAM read waits for the write, then 253 (got %llu)",
          (unsigned long long)(c->cycles - t0));
    st = sh4_mmio_read(c, 0xA05F688Cu, 4);
    CHECK((st & 0x11u) == 0, "G2 FIFO status empty once the write is done (0x%X)", st);
    t0 = c->cycles;
    sh4_mmio_write(c, 0xA0700000u, 0, 2);
    sh4_mmio_write(c, 0xA0700002u, 0, 2);
    CHECK(c->cycles - t0 == 160u, "a 16-bit AICA register write paces the next by 160 (got %llu)",
          (unsigned long long)(c->cycles - t0));
    c->cycles += 1000;   /* let the last write finish */
#ifdef _WIN32
    _putenv("ILLBLEED_G2_COST=");
#else
    unsetenv("ILLBLEED_G2_COST");
#endif
    sh4rt_g2_cost_hw = 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--dsp-vectors")) {
            g_print_vectors = 1;
            test_dsp_programs();
            return g_fail ? 1 : 0;
        }
#ifdef _WIN32
    _putenv("ILLBLEED_AUDIO=0");
#else
    setenv("ILLBLEED_AUDIO", "0", 1);
#endif
    c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;
    c->next_event = 0;
    aica_init(c);
    test_manatee(argc > 1 ? argv[1] : "extracted/files/AMAZON/MANATEE.DRV");
    test_registers();
    test_voices();
    test_oneshot_end();
    test_fiq_level0();
    test_timer_reads();
    test_catch_up();
    test_levels();
    test_limiter();
    test_dsp_float();
    test_dsp_programs();
    test_dsp_integration();
    test_krs();
    test_envelope_hw();
    test_send_gain();
    test_pitch();
    test_filter();
    test_filter_tables();
    test_g2_cost();
    printf("test_aica: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : g_skipped ? 77 : 0;
}
