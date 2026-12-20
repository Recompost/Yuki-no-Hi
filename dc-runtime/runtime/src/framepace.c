/* "Smooth out the original's slowdowns": see framepace.h.
 *
 * The frame (guest time throughout):
 *   B        the frame's work starts (the vsync wait returned);
 *   N        the game's frame interval in fields (interval_now: the smallest
 *            of the last 16 intervals between two frame starts whose wait
 *            spanned a vblank; 0 until one is seen: nothing is lightened);
 *   D        the deadline: the vblank-in at or before B, plus N fields;
 *   T        the target, D less a 32nd of a field (the wait's own code
 *            before the game's flag is checked);
 *   on       T less a sixth of a field: if the work is still running then,
 *            the rest of it costs 1 / FRAMEPACE_MAX_DIV per instruction
 *            (sh4.h cpi_d), until the wait's entry or D plus a field, when
 *            the frame has missed anyway and the console's cost returns.
 * A frame that reaches its wait before `on` runs exactly as on the console.
 * Only SH-4 instruction cost changes: the clocks (TMU, SPG, the AICA and its
 * ARM7, GD-ROM, DMA) all run on guest cycles as before, so they stay in step
 * with each other; the frame just gets more instructions done per field.
 *
 * ILLBLEED_FRAMEPACE_LOG=<file>: one CSV line a frame (developer use). */
#include "framepace.h"
#include "gamedesc.h"
#include "hostopt.h"
#include "savestate.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING 16

typedef struct {
    uint32_t magic;                    /* FP_MAGIC: the tail's layout */
    int32_t on, open, boosting, ended, have_prev;
    uint32_t n_fields;                 /* N of the open frame */
    uint32_t pad;                      /* (no hidden padding in the saved bytes) */
    uint64_t begin, deadline, t_on, t_off, boost_t0, end;
    uint64_t begin_vb, end_vb;
    uint8_t ring[RING];                /* waited intervals (fields), newest at ring_at - 1 */
    int32_t ring_n, ring_at;
} fp_state;
#define FP_MAGIC 0x31435046u   /* "FPC1" */

static fp_state F;
static int g_ev = -1;
static uint64_t g_boosted, g_missed, g_boost_cycles;
static FILE *g_log;

static uint64_t fp_vb_now(void) { return holly_raise_count(0, 3); }

int64_t framepace_test_cpi_d(uint32_t cpi_x) { return (65536 + (int64_t)cpi_x) / FRAMEPACE_MAX_DIV - 65536; }

static uint32_t ring_min(const uint8_t *r, int n) {
    uint32_t m = 0;
    for (int i = 0; i < n; i++)
        if (r[i] && (!m || r[i] < m)) m = r[i];
    return m;
}
uint32_t framepace_test_interval(const uint32_t *iv, int n) {
    uint8_t r[RING] = {0};
    int k = 0, at = 0;
    for (int i = 0; i < n; i++) {
        if (iv[i] < 1 || iv[i] > 8) continue;
        r[at] = (uint8_t)iv[i];
        at = (at + 1) % RING;
        if (k < RING) k++;
    }
    return ring_min(r, k);
}

uint64_t framepace_boosted_frames(void) { return g_boosted; }
uint64_t framepace_missed_frames(void) { return g_missed; }

static void boost_stop(sh4_ctx *c) {
    if (!F.boosting) return;
    F.boosting = 0;
    c->cpi_d = c->cpi_x;
    g_boost_cycles += c->cycles - F.boost_t0;
}

static void fp_event(sh4_ctx *c, void *user) {
    (void)user;
    if (!F.open || !F.on) return;
    if (!F.boosting) {
        if (c->cycles >= F.t_off) return;
        F.boosting = 1;
        F.boost_t0 = c->cycles;
        c->cpi_d = framepace_test_cpi_d(c->cpi_x);
        if (!g_boosted++)
            fprintf(stderr, "[framepace] vblank %llu: a frame running late lightened (the first; smooth_slowdowns)\n",
                    (unsigned long long)fp_vb_now());
        sh4rt_event_schedule(c, g_ev, F.t_off);
        return;
    }
    boost_stop(c);   /* D plus a field: the frame missed anyway */
}

static void log_frame(sh4_ctx *c, uint64_t next_vb) {
    if (!g_log || !F.ended) return;
    const double fc = (double)spg_field_cycles();
    char area[64] = "";
    game_area_name(c, area, sizeof area);
    for (char *p = area; *p; p++)
        if (*p == ',') *p = ';';
    fprintf(g_log, "%llu,%u,%llu,%.3f,%d,%.3f,%s\n", (unsigned long long)F.begin_vb, F.n_fields,
            (unsigned long long)(next_vb - F.begin_vb), fc > 0 ? (double)(F.end - F.begin) / fc : 0.0,
            F.on && F.boost_t0 > F.begin && F.boost_t0 < F.end, fc > 0 && F.deadline ? ((double)F.end - (double)F.deadline) / fc : 0.0,
            area);
}

void framepace_wait_enter(sh4_ctx *c) {
    if (!F.open) return;
    F.open = 0;
    F.ended = 1;
    F.end = c->cycles;
    F.end_vb = fp_vb_now();
    if (F.boosting) boost_stop(c);
    if (g_ev >= 0) sh4rt_event_cancel(c, g_ev);
    if (F.on && F.boost_t0 > F.begin && F.end > F.deadline) g_missed++;
}

void framepace_wait_leave(sh4_ctx *c) {
    const uint64_t now = c->cycles, v = fp_vb_now();
    if (F.open) {   /* a wait left without its entry (a load in between): the frame ends here */
        boost_stop(c);
        F.open = 0;
        F.ended = 0;
    }
    /* the last frame's interval, if its wait spanned a vblank (it waited for
     * the game's count, not for a late frame's next vblank only) */
    if (F.have_prev && F.ended && v > F.end_vb && v - F.begin_vb >= 1 && v - F.begin_vb <= 8) {
        F.ring[F.ring_at] = (uint8_t)(v - F.begin_vb);
        F.ring_at = (F.ring_at + 1) % RING;
        if (F.ring_n < RING) F.ring_n++;
    }
    if (F.have_prev) log_frame(c, v);
    F.have_prev = 1;
    F.ended = 0;
    F.boost_t0 = 0;
    F.begin = now;
    F.begin_vb = v;
    F.n_fields = ring_min(F.ring, F.ring_n);
    F.on = g_hostopt.smooth_slowdowns && F.n_fields && spg_field_cycles();
    F.open = 1;
    F.deadline = F.t_on = F.t_off = 0;
    if (g_ev >= 0) sh4rt_event_cancel(c, g_ev);
    if (!F.on) return;
    const uint64_t fc = spg_field_cycles();
    F.deadline = spg_vblank_in_before(now) + (uint64_t)F.n_fields * fc;
    const uint64_t target = F.deadline - fc / FRAMEPACE_MARGIN_DIV, run = fc / FRAMEPACE_RUN_DIV;
    F.t_on = target > now + run ? target - run : now;   /* (already late at its start: all of it) */
    F.t_off = F.deadline + fc;
    sh4rt_event_schedule(c, g_ev, F.t_on);
}

static void log_close(void) {
    if (g_log) fclose(g_log);
    g_log = NULL;
    if (g_boosted)
        fprintf(stderr, "[framepace] %llu frame(s) lightened, %llu of them still late; %.2f s of guest time lightened\n",
                (unsigned long long)g_boosted, (unsigned long long)g_missed,
                (double)g_boost_cycles / (double)sh4rt_cpu_hz);
}

void framepace_init(sh4_ctx *c) {
    (void)c;
    memset(&F, 0, sizeof F);
    F.magic = FP_MAGIC;
    g_ev = sh4rt_event_new(fp_event, NULL, FRAMEPACE_EVENT);
    const char *lg = getenv("ILLBLEED_FRAMEPACE_LOG");
    if (lg && *lg && !g_log) {
        g_log = fopen(lg, "w");
        if (g_log) {
            fprintf(g_log, "begin_vblank,fields,interval,work_fields,lightened,end_vs_deadline_fields,area\n");
            atexit(log_close);
        }
    } else if (!g_log) {
        static int reg;
        if (!reg++) atexit(log_close);
    }
}

/* The SCHED section's tail: written while the option is on (so a state saved
 * with it off is the bytes of a build without it); read when the state has it. */
void framepace_state_io(sh4_ctx *c, struct ss_io *io) {
    if (!ss_loading(io)) {
        if (!g_hostopt.smooth_slowdowns && !F.on) return;
        fp_state s = F;
        s.magic = FP_MAGIC;
        SS_VAR(io, s);
        return;
    }
    fp_state s;
    memset(&s, 0, sizeof s);
    if (ss_left(io) >= sizeof s) {
        SS_VAR(io, s);
        if (s.magic != FP_MAGIC || s.ring_n < 0 || s.ring_n > RING || s.ring_at < 0 || s.ring_at >= RING) {
            ss_fail(io, "framepace record of another layout");
            return;
        }
    } else {
        s.magic = FP_MAGIC;   /* no record: no frame open */
    }
    F = s;
    c->cpi_d = F.boosting ? framepace_test_cpi_d(c->cpi_x) : c->cpi_x;
    if (g_ev >= 0) {
        sh4rt_event_cancel(c, g_ev);
        if (F.open && F.on) sh4rt_event_schedule(c, g_ev, F.boosting ? F.t_off : F.t_on);
    }
}
