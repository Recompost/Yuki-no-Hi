/* AICA channel synthesis: one of the 64 sample voices.
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/aica/aica_voice.{hpp,cpp}; see THIRD_PARTY_NOTICES.md.
 *
 * A voice reads PCM16, PCM8 or Yamaha 4-bit ADPCM (also the "stream" ADPCM
 * format 3) from sound RAM, steps through it at the OCT/FNS pitch (18-bit
 * phase fraction, so FNS keeps full precision at negative octaves) with
 * linear interpolation, loops LSA..LEA, applies the amplitude envelope
 * (a step machine on the global sample clock, fitted to real hardware:
 * attack, two decays, release, ending at 0x3C0; KRS 15 off and a negative
 * KRS + OCT adding nothing; LPSLNK), the pitch and amplitude LFOs (LFOF,
 * PLFOWS/PLFOS, ALFOWS/ALFOS, LFORE), the resonant low-pass with its
 * FLV0..FLV4 envelope, and TL/DISDL/DIPAN attenuation in 0.375 dB steps.
 * It also produces the effect send (IMXL, before pan) for MIXS[ISEL].
 */
#ifndef AICA_VOICE_H
#define AICA_VOICE_H

#include <stdint.h>

#define AICA_RAM_SIZE 0x00200000u
#define AICA_RAM_MASK (AICA_RAM_SIZE - 1u)
#define AICA_ENV_FRAC 16
#define AICA_PHASE_BITS 18          /* sample phase fraction */

enum { EG_ATTACK = 0, EG_DECAY1 = 1, EG_DECAY2 = 2, EG_RELEASE = 3 };
/* VEV_SAMPLE_END: a sample without a loop reached LEA and the voice stopped
 * (VEV_ENDED: the envelope ended) */
enum { VEV_NONE, VEV_KEYON, VEV_KEYOFF, VEV_LOOPED, VEV_ENDED, VEV_SAMPLE_END };

typedef struct aica_vregs {
    uint32_t start;              /* SA, byte address */
    unsigned format;             /* PCMS: 0 PCM16, 1 PCM8, 2 ADPCM, 3 ADPCM stream */
    int loop, noise;             /* LPCTL, SSCTL */
    uint32_t loop_start, loop_end;
    unsigned ar, d1r, d2r, rr, dl, krs;
    int link_loop;               /* LPSLNK */
    unsigned fns;
    int oct;                     /* -8..7 */
    unsigned disdl, dipan, tl, imxl, isel;
    unsigned lfore, lfof, plfows, plfos, alfows, alfos;
    int voff, filter;
    unsigned q;
    uint16_t flv[5];
    unsigned f_attack, f_decay1, f_decay2, f_release;
} aica_vregs;

typedef struct aica_voice {
    int active, looped;
    int phase;
    uint32_t env;                /* attenuation << AICA_ENV_FRAC, 0 = full, 0x3ff = silent */
    uint32_t ca, frac;           /* frac: 1/2^AICA_PHASE_BITS sample */
    uint32_t lfo_phase, lfo_rng;
    int32_t cur, next;
    int32_t predicted, quant;
    uint32_t decoded;
    int have_loop_state;
    int32_t loop_value, loop_quant;
    uint32_t noise;
    int filter_phase;
    uint32_t cutoff;
    double x1, x2, y1, y2, b0, b1, a1, a2;
    uint32_t filter_value;
    int bypass;                  /* FLV past the cutoff graph: through */
    unsigned filter_q;
    int32_t dbg_raw;             /* last interpolated sample before the filter (ILLBLEED_AICA_CLIPLOG) */
} aica_voice;

void aica_vregs_decode(aica_vregs *r, const uint8_t *block);
void aica_voice_init(aica_voice *v);
void aica_voice_key_on(aica_voice *v, const aica_vregs *r, const uint8_t *ram);
void aica_voice_key_off(aica_voice *v);
/* one output sample on the two direct outputs (16-bit scale, before MVOL)
 * and the effect send (*dsp, 20-bit MIXS scale; 0 when IMXL = 0).
 * dry_fallback: no effect DSP, so play DSP-only channels dry at -24 dB.
 * clock: the global sample counter that times the envelope steps (the same
 * value for every channel in one sample, +1 per sample). */
int aica_voice_step(aica_voice *v, const aica_vregs *r, const uint8_t *ram, int32_t *l, int32_t *rt,
                    int32_t *dsp, int dry_fallback, uint32_t clock);
/* attenuation (0.375 dB units) of a 4-bit send level (DISDL/IMXL/EFSDL) and
 * of the far side of a 5-bit pan (DIPAN/EFPAN), and the gain of an attenuation */
void aica_send_gains_q15(unsigned level, unsigned pan, int32_t *gl, int32_t *gr);
static inline uint32_t aica_voice_envelope(const aica_voice *v) { return v->env >> AICA_ENV_FRAC; }
int32_t aica_master_gain_q15(unsigned mvol);

/* Output peak limiter (host side, not hardware; opt-in, ILLBLEED_AUDIO_LIMITER=1).
 *
 * The AICA adds every channel's direct output at unity (a full-scale sample
 * at TL 0, DISDL 15, DIPAN 0 gives full scale on both sides), applies MVOL
 * (15 = 0 dB) and saturates the sum to 16 bits (DAC18B = 0); there is no
 * voice-count or headroom scaling.  Illbleed's in-game mix (MIDI ports at
 * volume 0x80, one-shots at the driver's TL curve, everything centred at
 * DISDL 15) goes past full scale for a few ms at a time, so the console
 * output saturates there.  The limiter replaces that hard clipping by a
 * short gain dip: a frame's gain is the box average over the look-ahead of
 * the trailing minimum of the gain each frame needs to fit in 16 bits
 * (with a release), which never exceeds what any frame needs, so nothing
 * clips.  Frames that fit, with no reduction pending, pass bit-exactly.
 * Latency: AICA_LIMIT_LOOKAHEAD - 1 frames. */
#define AICA_LIMIT_LOOKAHEAD 64
typedef struct aica_limiter {
    int32_t xl[AICA_LIMIT_LOOKAHEAD], xr[AICA_LIMIT_LOOKAHEAD];   /* delay line */
    double need[AICA_LIMIT_LOOKAHEAD];   /* gain each frame needs (1 = fits) */
    double rel[AICA_LIMIT_LOOKAHEAD];    /* held minimum after release */
    double last;                         /* last rel value */
    unsigned pos, reducing;              /* ring index; rel entries < 1 */
} aica_limiter;
void aica_limiter_init(aica_limiter *lm);
/* in: one mixed frame (any range); out: the frame AICA_LIMIT_LOOKAHEAD - 1
 * calls earlier, in s16 range.  Returns the gain applied to it. */
double aica_limiter_run(aica_limiter *lm, int32_t l, int32_t r, int16_t *ol, int16_t *or_);

/* every voice steps this many times as fast (1: the hardware; only then is
 * the step left exactly as it was).  A host speed-up set on the emulation
 * thread, where the voices are stepped: D2's faster scene fast-forward
 * (d2_game.c ff_rate) raises it while a scene is fast-forwarded.  Not saved
 * in a state (a load puts it back to 1). */
extern int aica_rate_mul;

#endif
