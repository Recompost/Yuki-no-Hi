/* AICA channel synthesis (see aica_voice.h).
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/aica/aica_voice.cpp; see THIRD_PARTY_NOTICES.md.
 */
#include "aica_voice.h"

#include <math.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#else
#include <fenv.h>
#endif

#define ENV_MAX (0x3FFu << AICA_ENV_FRAC)
/* key-on: the attack starts at attenuation 0x280 (~-60 dB), not 0x3FF
 * (Neill Corlett's AICA notes; real hardware, probe disc 2 page 7) */
#define ENV_KEYON (0x280u << AICA_ENV_FRAC)
/* a level of 0x3C0 or more ends the envelope (real hardware: the monitor
 * then reads 0x1FFF) */
#define ENV_END (0x3C0u << AICA_ENV_FRAC)

/* The amplitude envelope is a step machine on a global sample clock, like
 * the Yamaha OPN envelope generator (real hardware, probe disc 2 page 7: all
 * 22 levels of an AR 10 / D1R 14 / DL 8 / D2R 10 / RR 15 envelope).  For an
 * effective rate 4k + m (k < 12) a step can happen on samples whose clock is
 * a multiple of 2^(12 - k); pattern m of eight says which of them step, so
 * the step period is 2^(13 - k) x 4 / (4 + m) samples (rate 20: 256, 28: 64,
 * 30: 42.7).  From k = 12 on every sample steps, by k_eg_hi times.  An attack
 * step does L -= (L >> 4) + 1 from 0x280 (66 steps to 0, the manual's attack
 * times); decay and release steps add 1 (960 steps to 0x3C0, the manual's
 * decay times). */
static const uint8_t k_eg_pat[4][8] = {
    {0, 1, 0, 1, 0, 1, 0, 1}, {0, 1, 0, 1, 1, 1, 0, 1}, {0, 1, 1, 1, 0, 1, 1, 1}, {0, 1, 1, 1, 1, 1, 1, 1}};
static const uint8_t k_eg_hi[4][8] = {
    {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 2, 1, 1, 1, 2}, {1, 2, 1, 2, 1, 2, 1, 2}, {1, 2, 2, 2, 1, 2, 2, 2}};

/* envelope steps for an effective rate on the sample with global clock n;
 * rates 0 and 1 do not move */
static unsigned eg_steps(unsigned rate, uint32_t n) {
    if (rate < 2) return 0;
    unsigned k = rate >> 2, m = rate & 3;
    if (k < 12) {
        unsigned s = 12 - k;
        if (n & ((1u << s) - 1)) return 0;
        return k_eg_pat[m][(n >> s) & 7];
    }
    if (k == 12) return k_eg_pat[m][n & 7];
    return (unsigned)k_eg_hi[m][n & 7] << (k - 13);
}

/* decay times per rate index in ms (Yamaha AICA documentation), used by the
 * filter envelope only (its hardware timing is unmeasured); negative: the
 * envelope does not move; zero: immediate */
static const double k_decay_ms[64] = {
    -1, -1, 118200, 101300, 88600, 70900, 59100, 50700, 44300, 35500, 29600, 25300, 22200, 17700, 14800, 12700,
    11100, 8900, 7400, 6300, 5500, 4400, 3700, 3200, 2800, 2200, 1800, 1600, 1400, 1100, 920, 790,
    690, 550, 460, 390, 340, 270, 230, 200, 170, 140, 110, 98, 85, 68, 57, 49,
    43, 34, 28, 25, 22, 18, 14, 12, 11, 8.5, 7.1, 6.1, 5.4, 4.3, 3.6, 3.1};

/* LFO period in samples per LFOF (the manual's frequency table is
 * 44100 / period: 0.17 Hz .. 172.3 Hz) */
static const uint32_t k_lfo_period[32] = {
    0x3FC00, 0x37C00, 0x2FC00, 0x27C00, 0x1FC00, 0x1BC00, 0x17C00, 0x13C00,
    0x0FC00, 0x0BC00, 0x0DC00, 0x09C00, 0x07C00, 0x06C00, 0x05C00, 0x04C00,
    0x03C00, 0x03400, 0x02C00, 0x02400, 0x01C00, 0x01800, 0x01400, 0x01000,
    0x00C00, 0x00A00, 0x00800, 0x00600, 0x00400, 0x00300, 0x00200, 0x00100};

static struct {
    int ready;
    uint32_t linear[64];
    int32_t gain[256];
    int32_t master[16];
    uint32_t lfo_inc[32];
} T;

/* The tables that used pow/sin/cos (review M5): guest-visible values must not
 * depend on the C runtime's maths library (the clang-cl build links the UCRT's,
 * the installer's llvm-mingw build may link mingw-w64's).  Generated with the
 * UCRT by tools/gen_aica_tables.c, so the clang-cl build is unchanged. */
#include "aica_tables.inc"

/* lround without the C library: round half away from zero.  Every step is
 * exact (|x| < 2^31), so the rounding mode does not matter. */
static int32_t round_half_away(double x) {
    double t = (double)(int64_t)x;   /* truncation, exact */
    double f = x - t;                /* exact */
    if (f >= 0.5) t += 1.0;
    else if (f <= -0.5) t -= 1.0;
    return (int32_t)t;
}

static void tables_init(void) {
    if (T.ready) return;
    for (int i = 0; i < 64; i++) {
        double nd = 44.1 * k_decay_ms[i];
        if (k_decay_ms[i] == 0) T.linear[i] = ENV_MAX;
        else if (nd > 0) T.linear[i] = (uint32_t)round_half_away((double)(ENV_MAX | 0xFFFFu) / nd);
    }
    /* = lround(32768 * 2^(-i/16)), lround(32768 * 2^(-(15-i)/2)) */
    memcpy(T.gain, k_gain_table, sizeof T.gain);
    for (int i = 0; i < 32; i++) T.lfo_inc[i] = (uint32_t)(0x100000000ull / k_lfo_period[i]);
    memcpy(T.master, k_master_table, sizeof T.master);
    T.ready = 1;
}

static inline uint16_t av_field(const uint8_t *b, unsigned i) {
    return (uint16_t)(b[i * 4] | b[i * 4 + 1] << 8);
}

static const int32_t k_adpcm_step[8] = {230, 230, 230, 230, 307, 409, 512, 614};

static inline int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline unsigned umin(unsigned a, unsigned b) { return a < b ? a : b; }

void aica_vregs_decode(aica_vregs *r, const uint8_t *b) {
    uint16_t w0 = av_field(b, 0);
    r->start = (((uint32_t)(w0 & 0x7F) << 16) | av_field(b, 1)) & AICA_RAM_MASK;
    r->format = (w0 >> 7) & 3;
    r->loop = (w0 & 0x200) != 0;
    r->noise = (w0 & 0x400) != 0;
    r->loop_start = av_field(b, 2);
    r->loop_end = av_field(b, 3);
    uint16_t eg1 = av_field(b, 4), eg2 = av_field(b, 5);
    r->ar = eg1 & 31;
    r->d1r = (eg1 >> 6) & 31;
    r->d2r = (eg1 >> 11) & 31;
    r->rr = eg2 & 31;
    r->dl = (eg2 >> 5) & 31;
    r->krs = (eg2 >> 10) & 15;
    r->link_loop = (eg2 & 0x4000) != 0;
    uint16_t pitch = av_field(b, 6);
    r->fns = pitch & 0x3FF;
    r->oct = (pitch >> 11) & 15;
    if (r->oct >= 8) r->oct -= 16;
    uint16_t lfo = av_field(b, 7);
    r->lfore = (lfo >> 15) & 1;
    r->lfof = (lfo >> 10) & 31;
    r->plfows = (lfo >> 8) & 3;
    r->plfos = (lfo >> 5) & 7;
    r->alfows = (lfo >> 3) & 3;
    r->alfos = lfo & 7;
    r->imxl = (av_field(b, 8) >> 4) & 15;
    r->isel = av_field(b, 8) & 15;
    uint16_t pan = av_field(b, 9);
    r->dipan = pan & 31;
    r->disdl = (pan >> 8) & 15;
    uint16_t level = av_field(b, 10);
    r->voff = (level & 0x40) != 0;
    r->filter = !(level & 0x20);
    r->q = level & 31;
    for (int i = 0; i < 5; i++) r->flv[i] = (uint16_t)(av_field(b, 11 + i) & 0x1FFF);
    uint16_t fr1 = av_field(b, 16), fr2 = av_field(b, 17);
    r->f_decay1 = fr1 & 31;
    r->f_attack = (fr1 >> 8) & 31;
    r->f_release = fr2 & 31;
    r->f_decay2 = (fr2 >> 8) & 31;
    r->tl = level >> 8;
    if (r->format == 0) r->start &= ~1u;
}

/* aica_voice.h: every voice's step times this (1: the hardware's) */
int aica_rate_mul = 1;

/* phase increment per output sample in 1/2^AICA_PHASE_BITS samples:
 * (1024 + FNS) / 1024 * 2^OCT, exact for every OCT (no FNS bits dropped
 * at negative octaves) */
static uint32_t pitch_step(const aica_vregs *r) {
    return (1024u | r->fns) << (r->oct + 8);
}

/* effective EG rate: rate * 2 plus the key-rate scaling (KRS + OCT) * 2 +
 * FNS[9], clipped to 0..63 (rates 0 and 1 do not move).  KRS 15 is scaling
 * off, and a negative KRS + OCT adds nothing (real hardware, probe disc 2
 * page 7: KRS 15 at OCT 0 and KRS 0 at OCT -2 give identical envelopes;
 * Flycast's rule).  No special case for a zero rate register (yam, MAME and
 * Flycast agree). */
static unsigned effective_rate(const aica_vregs *r, unsigned rate) {
    int eff = (int)rate * 2;
    int ks = (int)r->krs + r->oct;
    if (r->krs != 15 && ks >= 0) eff += 2 * ks + (int)((r->fns >> 9) & 1);
    return (unsigned)(eff > 63 ? 63 : eff);
}

static inline uint32_t lfo_noise(aica_voice *v) {
    v->lfo_rng = v->lfo_rng * 1103515245u + 12345u;
    return v->lfo_rng >> 16;
}

/* amplitude LFO: extra attenuation in envelope units (0.09375 dB), up to
 * 255 >> (7 - ALFOS) (ALFOS 7: ~24 dB, the manual's table) */
static unsigned alfo_att(aica_voice *v, const aica_vregs *r) {
    if (!r->alfos) return 0;
    uint32_t p = v->lfo_phase, w;
    switch (r->alfows) {
    case 0: w = p >> 24; break;                                   /* sawtooth */
    case 1: w = (p & 0x80000000u) ? 0xFF : 0; break;              /* square */
    case 2: w = (p >> 23) & 0xFF; if (p & 0x80000000u) w ^= 0xFF; break;   /* triangle */
    default: w = lfo_noise(v) & 0xFF; break;                     /* noise */
    }
    return w >> (7 - r->alfos);
}

/* pitch LFO: the phase increment swings by +-inc >> (10 - PLFOS)
 * (PLFOS 7: -231..+202 cents, the manual's table) */
static uint32_t plfo_step(aica_voice *v, const aica_vregs *r, uint32_t inc) {
    if (!r->plfos) return inc;
    uint32_t p = v->lfo_phase, w;
    switch (r->plfows) {
    case 0: w = p ^ 0x80000000u; break;                           /* sawtooth */
    case 1: w = (p & 0x80000000u) ? 0 : 0xFFFFFFFFu; break;       /* square */
    case 2: w = (p << 1) + 0x80000000u; if (p >= 0x40000000u && p < 0xC0000000u) w = ~w; break;
    default: w = lfo_noise(v) << 16; break;
    }
    uint32_t vary = inc >> (10 - r->plfos);
    return inc - vary + (uint32_t)(((uint64_t)vary * 2 * w) >> 32);
}

static inline int32_t gain_q15(unsigned att) { return T.gain[umin(att, 255u)]; }
static inline unsigned send_att(unsigned level) { return level == 0 ? 255u : (15u - (level & 15)) * 8u; }
int32_t aica_master_gain_q15(unsigned mvol) { tables_init(); return T.master[mvol & 15]; }

/* EFSDL/EFPAN work like DISDL/DIPAN (the manual's mixer table) */
void aica_send_gains_q15(unsigned level, unsigned pan, int32_t *gl, int32_t *gr) {
    tables_init();
    unsigned base = send_att(level), side = send_att(15 - (pan & 15));
    *gl = gain_q15(base + ((pan & 0x10) ? 0u : side));
    *gr = gain_q15(base + ((pan & 0x10) ? side : 0u));
}

static int32_t av_fetch(aica_voice *v, const aica_vregs *r, const uint8_t *ram, uint32_t index) {
    if (r->noise) {
        v->noise = v->noise * 1103515245u + 12345u;
        return (int16_t)(v->noise >> 16);
    }
    switch (r->format) {
    case 0: {
        uint32_t a = (r->start + index * 2) & AICA_RAM_MASK;
        return (int16_t)(ram[a] | ram[(a + 1) & AICA_RAM_MASK] << 8);
    }
    case 1: return (int32_t)(int8_t)ram[(r->start + index) & AICA_RAM_MASK] * 256;
    default: {
        uint8_t byte = ram[(r->start + index / 2) & AICA_RAM_MASK];
        unsigned code = (index & 1) ? byte >> 4 : byte & 15;
        unsigned mag = code & 7;
        int32_t delta = (v->quant * (int32_t)(2 * mag + 1)) >> 3;
        if (delta > 0x7FFF) delta = 0x7FFF;
        v->predicted = clampi((code & 8) ? v->predicted - delta : v->predicted + delta, -32768, 32767);
        v->quant = clampi((v->quant * k_adpcm_step[mag]) >> 8, 127, 24576);
        v->decoded = index + 1;
        if (r->format == 2 && index == r->loop_start && !v->have_loop_state) {
            v->have_loop_state = 1;
            v->loop_value = v->predicted;
            v->loop_quant = v->quant;
        }
        return v->predicted;
    }
    }
}

void aica_voice_init(aica_voice *v) {
    tables_init();
    memset(v, 0, sizeof *v);
    v->phase = EG_RELEASE;
    v->env = ENV_MAX;
    v->quant = 127;
    v->loop_quant = 127;
    v->noise = 1;
    v->filter_phase = EG_RELEASE;
    v->b0 = 1;
    v->filter_value = 0xFFFFFFFFu;
}

void aica_voice_key_on(aica_voice *v, const aica_vregs *r, const uint8_t *ram) {
    v->active = 1;
    v->phase = EG_ATTACK;
    v->env = ENV_KEYON;
    v->ca = v->frac = 0;
    v->looped = 0;
    v->predicted = 0;
    v->quant = 127;
    v->decoded = 0;
    v->have_loop_state = 0;
    v->cur = av_fetch(v, r, ram, 0);
    v->next = av_fetch(v, r, ram, 1);
    v->filter_phase = EG_ATTACK;
    v->cutoff = (uint32_t)r->flv[0] << AICA_ENV_FRAC;
    v->x1 = v->x2 = v->y1 = v->y2 = 0;
    v->filter_value = 0xFFFFFFFFu;
    if (r->lfore) v->lfo_phase = 0;
}

void aica_voice_key_off(aica_voice *v) {
    v->phase = EG_RELEASE;
    v->filter_phase = EG_RELEASE;
}

/* the cutoff moves linearly toward each phase's target (FLV1 attack, FLV2
 * decay 1, FLV3 decay 2, FLV4 release); attack and decay 1 advance on
 * reaching their target, decay 2 holds */
static void step_filter_envelope(aica_voice *v, const aica_vregs *r) {
    unsigned rates[4] = {r->f_attack, r->f_decay1, r->f_decay2, r->f_release};
    int ph = v->filter_phase;
    uint32_t target = (uint32_t)r->flv[ph + 1] << AICA_ENV_FRAC;
    uint32_t step = T.linear[effective_rate(r, rates[ph])];
    if (v->cutoff < target) v->cutoff += step < target - v->cutoff ? step : target - v->cutoff;
    else if (v->cutoff > target) v->cutoff -= step < v->cutoff - target ? step : v->cutoff - target;
    else if (ph == EG_ATTACK || ph == EG_DECAY1) v->filter_phase = ph + 1;
}

/* Cutoff per FLV, read off the AICA manual's "correspondence between filter
 * cutoff frequencies and registers" graph (digitised; Hz at FLV = 0x100 * k).
 * The curve ends at FLV 0x1E8A, ~19.5 kHz; above that the filter is
 * "through" (the manual: FLV 0x1FFF with Q 4).  The graph's slope is not
 * constant (~550 FLV units per octave below 0x1800, ~390 above). */
#define FLV_THROUGH 0x1E8Au

/* The cutoff in Hz was lo * pow(hi / lo, (flv & 0xFF) / span) between the
 * graph's points (k_flv_hz in tools/gen_aica_tables.c, 19.5 kHz past the last).  The filter now
 * reads sin and cos of 2 pi fc / 44100 (fc at least 0.1 Hz) and the "through"
 * test from aica_tables.inc, computed that way by tools/gen_aica_tables.c, in
 * the rounding mode the guest has selected. */
static double from_bits(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

/* 1: the host rounds toward zero (the guest's FPSCR.RM = 1, mirrored into
 * MXCSR by helpers.c), 0: to nearest */
static int host_rz(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return (_mm_getcsr() & 0x6000u) == 0x6000u;
#else
    return fegetround() == FE_TOWARDZERO;
#endif
}

/* resonant low-pass: biquad, unity gain at DC, cutoff from the manual's
 * FLV graph, resonance as the manual: Q [dB] = 0.75 * Q - 3 (Q 4 = 0 dB,
 * the gain at the cutoff).  FLV past the graph's end passes the signal. */
static int32_t low_pass(aica_voice *v, const aica_vregs *r, int32_t sample) {
    uint32_t value = v->cutoff >> AICA_ENV_FRAC;
    if (value != v->filter_value || r->q != v->filter_q) {
        v->filter_value = value;
        v->filter_q = r->q;
        int m = host_rz();
        unsigned i = value < FLV_THROUGH ? value : FLV_THROUGH;
        v->bypass = k_filter_bypass[m][i];   /* through */
        double q = from_bits(k_filter_q[m][r->q & 31]);   /* 10^((0.75 Q - 3) / 20) */
        double alpha = from_bits(k_filter_sin[m][i]) / (2.0 * q), cw = from_bits(k_filter_cos[m][i]);
        double a0 = 1.0 + alpha;
        v->b0 = (1.0 - cw) / 2.0 / a0;
        v->b1 = (1.0 - cw) / a0;
        v->a1 = -2.0 * cw / a0;
        v->a2 = (1.0 - alpha) / a0;
    }
    double y = v->bypass ? (double)sample : v->b0 * (sample + v->x2) + v->b1 * v->x1 - v->a1 * v->y1 - v->a2 * v->y2;
    if (y < -32768.0) y = -32768.0;
    if (y > 32767.0) y = 32767.0;
    v->x2 = v->x1;
    v->x1 = sample;
    v->y2 = v->y1;
    v->y1 = y;
    return round_half_away(y);
}

/* one sample of the amplitude envelope (see eg_steps); the level is kept in
 * whole steps (env >> AICA_ENV_FRAC) */
static void step_envelope(aica_voice *v, const aica_vregs *r, uint32_t clock) {
    uint32_t level = v->env >> AICA_ENV_FRAC;
    switch (v->phase) {
    case EG_ATTACK: {
        unsigned rate = effective_rate(r, r->ar);
        unsigned n = rate >= 62 ? 66u : eg_steps(rate, clock);   /* 62, 63: instant (the manual) */
        for (; n && level; n--) level -= (level >> 4) + 1;
        if (!level && !r->link_loop) v->phase = EG_DECAY1;
        break;
    }
    case EG_DECAY1:
        level += eg_steps(effective_rate(r, r->d1r), clock);
        if (level >= (r->dl << 5)) v->phase = EG_DECAY2;
        break;
    case EG_DECAY2: level += eg_steps(effective_rate(r, r->d2r), clock); break;
    default: level += eg_steps(effective_rate(r, r->rr), clock); break;
    }
    v->env = (level < 0x3FFu ? level : 0x3FFu) << AICA_ENV_FRAC;
}

static int advance(aica_voice *v, const aica_vregs *r, const uint8_t *ram) {
    uint32_t index = v->ca + 1;
    if (r->link_loop && v->phase == EG_ATTACK && index >= r->loop_start) v->phase = EG_DECAY1;
    uint32_t compared = r->format == 3 ? index & ~3u : index;   /* stream ADPCM: 4-sample units */
    if (compared < r->loop_end) {
        v->ca = index;
        v->cur = v->next;
        v->next = av_fetch(v, r, ram, v->ca + 1);
        return VEV_NONE;
    }
    v->looped = 1;
    if (!r->loop) {
        v->active = 0;
        v->phase = EG_RELEASE;
        v->env = ENV_MAX;
        v->ca = 0;
        v->cur = v->next = 0;
        return VEV_SAMPLE_END;
    }
    v->ca = r->loop_start;
    if (r->lfore) v->lfo_phase = 0;   /* LFORE: the LFO restarts with each loop (yam) */
    if (r->format == 2 && v->have_loop_state) {
        /* ADPCM loops restart the predictor from its loop-start state */
        v->predicted = v->loop_value;
        v->quant = v->loop_quant;
        v->decoded = r->loop_start + 1;
        v->cur = v->loop_value;
    } else v->cur = av_fetch(v, r, ram, v->ca);
    v->next = av_fetch(v, r, ram, v->ca + 1);
    return VEV_LOOPED;
}

int aica_voice_step(aica_voice *v, const aica_vregs *r, const uint8_t *ram, int32_t *left, int32_t *right,
                    int32_t *dsp, int dry_fallback, uint32_t clock) {
    *left = *right = *dsp = 0;
    if (!v->active) return VEV_NONE;
    /* linear interpolation between the current and next sample, 14-bit weight */
    int32_t f = (int32_t)(v->frac >> (AICA_PHASE_BITS - 14));
    int32_t sample = v->cur + (((v->next - v->cur) * f) >> 14);
    v->dbg_raw = sample;
    if (r->filter) sample = low_pass(v, r, sample);
    /* TL (0.375 dB steps) + AEG and ALFO (0.09375 dB steps) */
    unsigned base = r->voff ? 0u : r->tl + ((aica_voice_envelope(v) + alfo_att(v, r)) >> 2);
    unsigned direct = send_att(r->disdl);
    /* ILLBLEED_AICA_DSP=0 only: without the effect DSP a channel heard only
     * through the effect send plays dry, 24 dB below the send level */
    if (dry_fallback && r->disdl == 0 && r->imxl != 0) direct = send_att(r->imxl) + 64;
    unsigned pan = send_att(15 - (r->dipan & 15));
    unsigned att_l = base + direct + ((r->dipan & 0x10) ? 0u : pan);
    unsigned att_r = base + direct + ((r->dipan & 0x10) ? pan : 0u);
    *left = (int32_t)(((int64_t)sample * gain_q15(att_l)) >> 15);
    *right = (int32_t)(((int64_t)sample * gain_q15(att_r)) >> 15);
    /* effect send to MIXS[ISEL] (no pan), 20-bit scale with a gain of
     * 127/128 (real hardware, probe disc 2 rows 41/42: a 0x4000 sample gives
     * 0x3F800, two 0x7FFF samples 0xFDFE0; IMXL 13 and TL 16 halve it) */
    if (r->imxl) {
        int64_t s = ((int64_t)sample * gain_q15(base + send_att(r->imxl))) >> 15;
        *dsp = (int32_t)(((s << 4) * 127) >> 7);
    }

    step_envelope(v, r, clock);
    if (r->filter) step_filter_envelope(v, r);
    if (v->env >= ENV_END) {   /* any phase: the envelope has ended */
        v->active = 0;
        v->phase = EG_RELEASE;
        v->ca = 0;
        return VEV_ENDED;
    }
    int ev = VEV_NONE;
    uint32_t inc = plfo_step(v, r, pitch_step(r));
    if (aica_rate_mul > 1) inc *= (uint32_t)aica_rate_mul;   /* a host speed-up only (1: the hardware, unchanged) */
    v->frac += inc;
    v->lfo_phase += T.lfo_inc[r->lfof];
    while (v->frac >= (1u << AICA_PHASE_BITS) && v->active) {
        v->frac -= 1u << AICA_PHASE_BITS;
        int e = advance(v, r, ram);
        if (e != VEV_NONE) ev = e;
    }
    return ev;
}

/* ---- output limiter (see aica_voice.h) ---- */
#define LIMIT_FULL 32767.0
#define LIMIT_RELEASE 0.000378   /* 1 - exp(-1 / (60 ms * 44.1 kHz)) */

void aica_limiter_init(aica_limiter *lm) {
    memset(lm, 0, sizeof *lm);
    for (unsigned i = 0; i < AICA_LIMIT_LOOKAHEAD; i++) lm->need[i] = lm->rel[i] = 1.0;
    lm->last = 1.0;
}

double aica_limiter_run(aica_limiter *lm, int32_t l, int32_t r, int16_t *ol, int16_t *or_) {
    const unsigned n = AICA_LIMIT_LOOKAHEAD;
    unsigned p = lm->pos;
    /* the frame leaving the delay line (n - 1 frames old) */
    unsigned out = (p + 1) % n;
    int64_t al = l < 0 ? -(int64_t)l : l, ar = r < 0 ? -(int64_t)r : r;
    int64_t pk = al > ar ? al : ar;
    lm->xl[p] = l;
    lm->xr[p] = r;
    lm->need[p] = pk > (int64_t)LIMIT_FULL ? LIMIT_FULL / (double)pk : 1.0;
    /* trailing minimum of the need over the look-ahead, then release */
    double m = 1.0;
    for (unsigned i = 0; i < n; i++)
        if (lm->need[i] < m) m = lm->need[i];
    double rel = lm->last + (1.0 - lm->last) * LIMIT_RELEASE;
    if (rel > 0.9999) rel = 1.0;   /* last 0.001 dB: snap back to bit-exact */
    if (m < rel) rel = m;
    if (lm->rel[p] < 1.0) lm->reducing--;
    if (rel < 1.0) lm->reducing++;
    lm->rel[p] = rel;
    lm->last = rel;
    lm->pos = out;
    /* box average of the released minimum over the look-ahead: every term
     * is <= the need of the outgoing frame, so the product fits */
    double g = 1.0;
    if (lm->reducing) {
        double s = 0;
        for (unsigned i = 0; i < n; i++) s += lm->rel[i];
        g = s / n;
    }
    int32_t xl = lm->xl[out], xr = lm->xr[out];
    double yl = g < 1.0 ? (double)xl * g : (double)xl, yr = g < 1.0 ? (double)xr * g : (double)xr;
    yl = yl < -32768.0 ? -32768.0 : yl > 32767.0 ? 32767.0 : yl;
    yr = yr < -32768.0 ? -32768.0 : yr > 32767.0 ? 32767.0 : yr;
    *ol = (int16_t)(g < 1.0 ? lround(yl) : (long)yl);
    *or_ = (int16_t)(g < 1.0 ? lround(yr) : (long)yr);
    return g;
}
