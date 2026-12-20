/* AICA sound chip (registers, timers, interrupts, ARM7, 64 voices, RTC) and
 * the host audio output.  See runtime/src/aica.c and audio_out.c. */
#ifndef AICA_H
#define AICA_H

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* aica.c: registers 0x00700000-0x00707FFF, RTC 0x00710000-0x0071000B, sound
 * RAM (shared with memory.c's 0x00800000 mapping), the ARM7 and the mixer,
 * driven by a scheduler event at 44.1 kHz guest time. */
void aica_init(sh4_ctx *c);
/* on = 1 around an observer's register reads (statehash): the console
 * model's catch-up to the SH-4's time is skipped, so hashing does not
 * change when the sound chip runs or raises its interrupt */
void aica_peek(int on);

typedef struct aica_stats {
    uint64_t samples;            /* 44.1 kHz frames mixed since init */
    uint64_t arm_instructions;
    uint64_t keyons, audible;    /* key-ons; frames with a non-zero output */
    int32_t peak;                /* max |sample| since the previous aica_get_stats */
    int arm_running;
    double arm_host_seconds;     /* host time spent in the ARM7 + mixer */
} aica_stats;
void aica_get_stats(aica_stats *s);

/* audio_out.c: host output (WASAPI shared mode, 44.1 kHz stereo s16) with an
 * adaptive target latency and rate matching (see audio_out.c).
 * ILLBLEED_AUDIO=0 disables it, ILLBLEED_AUDIO=null plays into a silent
 * virtual device, ILLBLEED_AUDIO_OUT_WAV=<path> records the device feed.
 * Never blocks: frames past the ring's emergency limit are dropped. */
int audio_out_init(void);                                  /* 0 if output is running */
void audio_out_push(const int16_t *frames, uint32_t n);    /* n interleaved L/R frames */
void audio_out_discontinuity(int fade);                    /* save state loaded: new timeline */
/* the guest runs `ratio` x real time (spg.c sync to display, e.g. 60 / 59.826):
 * the consumer reads the ring that much faster, so the drift controller keeps
 * its whole range for device-clock drift (1.0 = normal) */
void audio_out_set_speed(double ratio);
/* Sound while fast-forwarding (hostopt ff_audio): while spg_fast_forward()
 * is on with ff_audio = muted, audio_out_push turns the host's output down to
 * silence over AUDIO_FF_FADE frames (~20 ms) and back up when it ends.  Host
 * output only: the AICA, the guest and what it computes are untouched.
 * audio_out_ff_step: one frame's gain (Q15, 32768 = unity) after g. */
#define AUDIO_FF_FADE 882u
int32_t audio_out_ff_step(int32_t g, int muted);
void audio_out_hold(int on);                              /* around a known host stall (display mode change) */
int audio_out_hold_get(void);                              /* 1 while a hold is on (keep a caller's hold) */
void audio_out_stats(uint64_t *underruns, uint64_t *dropped, uint32_t *fill);
typedef struct audio_out_detail {
    uint64_t skipped;        /* frames skipped to win back latency (late after a stall) */
    uint64_t starved;        /* null device: frames it played as silence because nothing was queued */
    double target_ms;        /* current target latency */
    int32_t rate_adj_ppm;    /* current resampler adjustment */
    int null_device;
} audio_out_detail;
void audio_out_info(audio_out_detail *d);
void audio_out_shutdown(void);

#ifdef __cplusplus
}
#endif
#endif
