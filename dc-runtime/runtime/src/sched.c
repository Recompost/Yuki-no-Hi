/* Scheduler, SH-4 interrupt controller (INTC) and interrupt delivery.
 *
 * Guest time is c->cycles, cycles of the SH-4 core clock (sh4rt_cpu_hz,
 * 199.49 MHz as measured on hardware, see sh4rt.h; 1 per instruction, or
 * $ILLBLEED_CPI: see sh4rt_timing_init).
 * Devices schedule callbacks at absolute cycle counts; sh4_poll (called by
 * generated code once c->cycles >= c->next_event) runs the due callbacks and
 * then delivers the highest-priority pending interrupt, if SR.BL == 0 and its
 * level is above SR.IMASK, by entering the guest handler at VBR+0x600 the way
 * the CPU does: SSR = SR, SPC = (unknown here, 0), SGR = R15, INTEVT = code,
 * SR.MD = SR.RB = SR.BL = 1.  The handler's RTE (sh4_rte) restores SR and
 * returns to us, and we return to the interrupted code.
 *
 * Interrupt sources (sh4rt_irq_set) carry a level and an INTEVT code:
 *   IRL (Holly, see holly.c): level 15 - IRL[3:0], INTEVT 0x200 + 0x20 * IRL
 *   TMU0/1/2 underflow: level = IPRA[15:12]/[11:8]/[7:4], INTEVT 0x400/0x420/0x440
 *
 * After the handler returns only R0 is put back (see deliver_one), and a
 * handler that changes R15/SPC (a context switch) is reported.
 */
#include "sh4.h"
#include "sh4rt.h"
#include "framepace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SR_BL    0x10000000u
#define SR_MD_RB_BL 0x70000000u
#define SR_IMASK_SHIFT 4
#define INTEVT_ADDR 0xFF000028u

/* when an interrupt is pending but masked by SR, re-check this often so an
 * LDC ...,SR that unmasks it gets it delivered promptly */
#define MASKED_RECHECK_CYCLES 512u
#define MAX_NEST 8

/* ------------------------------------------------------------------------
 * Event queue: a small fixed set of named timers (devices allocate one each).
 * ---------------------------------------------------------------------- */
#define MAX_EVENTS 32
static struct {
    sh4rt_event_fn fn;
    void *user;
    const char *name;
    uint64_t when;
    int active;
} g_ev[MAX_EVENTS];
static int g_nev;
static uint64_t g_ev_min = UINT64_MAX;   /* earliest active event */
static int g_in_events;

static void recompute_min(void) {
    uint64_t m = UINT64_MAX;
    for (int i = 0; i < g_nev; i++)
        if (g_ev[i].active && g_ev[i].when < m) m = g_ev[i].when;
    g_ev_min = m;
}

/* ------------------------------------------------------------------------
 * Interrupt sources
 * ---------------------------------------------------------------------- */
static struct { int level; uint32_t intevt; } g_irq[SH4_IRQ_COUNT];
static uint64_t g_irq_delivered[SH4_IRQ_COUNT];
static int g_nest;
static int g_trace;   /* ILLBLEED_IRQ_TRACE=n logs the first n deliveries */

static int irq_highest(int *src_out) {
    int best = 0, bsrc = -1;
    for (int i = 0; i < SH4_IRQ_COUNT; i++)
        if (g_irq[i].level > best) { best = g_irq[i].level; bsrc = i; }
    if (src_out) *src_out = bsrc;
    return best;
}

static int irq_deliverable(sh4_ctx *c) {
    int lvl = irq_highest(NULL);
    if (!lvl) return 0;
    uint32_t sr = c->sr_rest;
    if (sr & SR_BL) return 0;
    return lvl > (int)((sr >> SR_IMASK_SHIFT) & 15u);
}

/* shadow.c (ILLBLEED_SHADOW): 1 = every poll site calls sh4_poll (so every
 * function entry reaches sh4_poll_entry); 2 = no events or interrupts while a
 * checked function runs (sh4_poll returns at once) */
int sh4rt_poll_mode;

static void update_next_event(sh4_ctx *c) {
    uint64_t n = g_ev_min;
    if (sh4rt_poll_mode == 1) { c->next_event = 0; return; }
    if (irq_highest(NULL)) {
        if (irq_deliverable(c) && g_nest < MAX_NEST) n = 0;
        else if (c->cycles + MASKED_RECHECK_CYCLES < n) n = c->cycles + MASKED_RECHECK_CYCLES;
    }
    c->next_event = n;
}

int sh4rt_event_new(sh4rt_event_fn fn, void *user, const char *name) {
    if (g_nev >= MAX_EVENTS) { fprintf(stderr, "[sched] too many events\n"); abort(); }
    g_ev[g_nev].fn = fn;
    g_ev[g_nev].user = user;
    g_ev[g_nev].name = name;
    g_ev[g_nev].active = 0;
    return g_nev++;
}

void sh4rt_event_schedule(sh4_ctx *c, int id, uint64_t when) {
    g_ev[id].when = when;
    g_ev[id].active = 1;
    if (when < g_ev_min) g_ev_min = when;
    if (when < c->next_event) c->next_event = when;
}

void sh4rt_event_cancel(sh4_ctx *c, int id) {
    (void)c;
    if (!g_ev[id].active) return;
    g_ev[id].active = 0;
    if (g_ev[id].when == g_ev_min) recompute_min();
}

uint64_t sh4rt_event_next(void) { return g_ev_min; }

void sh4rt_irq_set(sh4_ctx *c, int src, int level, uint32_t intevt) {
    if (level < 0) level = 0;
    if (level > 15) level = 15;
    g_irq[src].level = level;
    g_irq[src].intevt = intevt;
    if (level && irq_deliverable(c)) c->next_event = 0;
}

/* ------------------------------------------------------------------------
 * INTC registers: ICR 0xFFD00000, IPRA/B/C 0xFFD00004/08/0C (16-bit).
 * IPRA: [15:12] TMU0, [11:8] TMU1, [7:4] TMU2, [3:0] RTC.
 * ---------------------------------------------------------------------- */
static uint16_t g_icr, g_ipr[3];
static void (*g_ipr_listener)(sh4_ctx *c);

int sh4rt_intc_tmu_level(int ch) {
    return (g_ipr[0] >> (12 - 4 * ch)) & 15;
}

void sh4rt_intc_set_listener(void (*fn)(sh4_ctx *c)) { g_ipr_listener = fn; }

static int intc_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    switch (a) {
    case 0xFFD00000u: *v = g_icr; return 1;
    case 0xFFD00004u: *v = g_ipr[0]; return 1;
    case 0xFFD00008u: *v = g_ipr[1]; return 1;
    case 0xFFD0000Cu: *v = g_ipr[2]; return 1;
    }
    return 0;
}

static int intc_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    switch (a) {
    case 0xFFD00000u: g_icr = (uint16_t)v; return 1;
    case 0xFFD00004u: g_ipr[0] = (uint16_t)v; break;
    case 0xFFD00008u: g_ipr[1] = (uint16_t)v; break;
    case 0xFFD0000Cu: g_ipr[2] = (uint16_t)v; break;
    default: return 0;
    }
    if (g_ipr_listener) g_ipr_listener(c);
    return 1;
}

/* ------------------------------------------------------------------------
 * Delivery
 * ---------------------------------------------------------------------- */
typedef struct { uint32_t r[16], sr; } saved_regs;

static void save_regs(sh4_ctx *c, saved_regs *s) {
    memcpy(s->r, c->r, sizeof s->r);
    s->sr = sh4_get_sr(c);
}

static int deliver_one(sh4_ctx *c) {
    int src;
    int lvl = irq_highest(&src);
    if (!lvl || !irq_deliverable(c) || g_nest >= MAX_NEST) return 0;

    uint32_t handler = c->vbr + 0x600u;
    sh4_func f = sh4_lookup(handler);
    if (!f) {
        static unsigned warned;
        if (warned++ < 4)
            fprintf(stderr, "[irq] no translated handler at VBR+0x600 = 0x%08X (INTEVT 0x%03X); "
                            "interrupt dropped\n", handler, g_irq[src].intevt);
        return 0;
    }

    saved_regs s;
    save_regs(c, &s);
    uint32_t sr = s.sr;
    c->ssr = sr;
    c->spc = 0;
    c->sgr = c->r[15];
    sh4rt_reg_set(INTEVT_ADDR, g_irq[src].intevt);
    sh4_set_sr(c, sr | SR_MD_RB_BL);
    g_irq_delivered[src]++;
    if (g_trace > 0) {
        g_trace--;
        fprintf(stderr, "[irq] deliver INTEVT 0x%03X level %d (SR=0x%08X) ISTNRM=0x%08X "
                        "ISTEXT=0x%08X ISTERR=0x%08X IML6/4/2NRM=%08X/%08X/%08X cyc=%llu\n",
                g_irq[src].intevt, lvl, sr, holly_status(0), holly_status(1), holly_status(2),
                sh4_mmio_read(c, 0xA05F6930u, 4), sh4_mmio_read(c, 0xA05F6920u, 4),
                sh4_mmio_read(c, 0xA05F6910u, 4), (unsigned long long)c->cycles);
    }

    g_nest++;
    f(c);
    g_nest--;
    sh4rt_fiber_irq_exit(c);   /* a fiber switch the handler asked for (syFbrDelayedSwitchToFiber) */

    /* The handler's RTE restored SR from SSR; everything else is the
     * handler's own business, as on hardware.  A handler that leaves with a
     * different R15 or SPC meant to switch context (fibers/threads), which
     * nested C calls cannot do: say so.  (R0 needs no help: the translator
     * no longer constant-folds pool words that MOVA makes writable.) */
    if (c->r[15] != s.r[15] || c->spc != 0) {
        static unsigned warned;
        if (warned++ < 16)
            fprintf(stderr, "[irq] CONTEXT SWITCH? handler for INTEVT 0x%03X returned with "
                            "R15=0x%08X SPC=0x%08X (delivered with R15=0x%08X SPC=0): host "
                            "fibers would be needed\n",
                    g_irq[src].intevt, c->r[15], c->spc, s.r[15]);
    }
    if (sh4_get_sr(c) != s.sr) {
        static unsigned warned;
        if (warned++ < 8)
            fprintf(stderr, "[irq] handler returned with SR=0x%08X (delivered at 0x%08X)\n",
                    sh4_get_sr(c), s.sr);
    }
    return 1;
}

static void run_events(sh4_ctx *c) {
    if (g_in_events) return;
    g_in_events = 1;
    while (g_ev_min <= c->cycles) {
        int idx = -1;
        for (int i = 0; i < g_nev; i++)
            if (g_ev[i].active && g_ev[i].when <= c->cycles &&
                (idx < 0 || g_ev[i].when < g_ev[idx].when))
                idx = i;
        if (idx < 0) { recompute_min(); break; }
        g_ev[idx].active = 0;
        recompute_min();
        g_ev[idx].fn(c, g_ev[idx].user);
    }
    g_in_events = 0;
}

int sh4rt_poll_n;   /* delivery round of the running sh4_poll (savestate.c via fiber.c) */

/* The events are where host code runs (the display, the overlay, audio,
 * Vulkan and the C library): the guest FP mode is checked after each run of
 * them, before an interrupt handler or the interrupted guest code runs on,
 * not only at the next poll (round-1 review: restored one poll late). */
static void run_events_fp(sh4_ctx *c) {
    run_events(c);
    sh4rt_fp_check(c);
}

void sh4_poll(sh4_ctx *c) {
    if (sh4rt_poll_mode == 2) { c->next_event = UINT64_MAX; return; }
    sh4rt_fp_check(c);   /* restore the guest FP mode if host code changed it */
    run_events_fp(c);
    for (int n = 0; n < 4 && (sh4rt_poll_n = n, deliver_one(c)); n++)
        run_events_fp(c);
    update_next_event(c);
}

/* the rest of an sh4_poll whose delivery round n switched fibers (a fiber
 * rebuilt by a save-state load, resumed where it was preempted) */
void sh4rt_poll_finish(sh4_ctx *c, int n) {
    run_events_fp(c);
    for (n++; n < 4 && (sh4rt_poll_n = n, deliver_one(c)); n++)
        run_events_fp(c);
    update_next_event(c);
}

/* SLEEP: wait for an interrupt.  Fast-forward guest time to the next event
 * until an interrupt is delivered. */
void sh4_sleep(sh4_ctx *c, uint32_t pc) {
    static uint64_t count;
    if (count++ < 4) fprintf(stderr, "[sleep] at 0x%08X\n", pc);
    for (int iter = 0; iter < 100000; iter++) {
        if (irq_deliverable(c)) { sh4_poll(c); return; }
        if (g_ev_min == UINT64_MAX) return;   /* nothing will ever wake us */
        if (g_ev_min > c->cycles) c->cycles = g_ev_min;
        run_events_fp(c);
        update_next_event(c);
    }
}

int sh4rt_irq_nest(void) { return g_nest; }

void sh4rt_irq_stats(uint64_t out[SH4_IRQ_COUNT]) {
    memcpy(out, g_irq_delivered, sizeof g_irq_delivered);
}

/* ------------------------------------------------------------------------
 * Benchmark exit: ILLBLEED_EXIT_AFTER=<guest seconds> prints host wall and
 * CPU time at that guest time and exits (a fixed guest workload, so runs
 * compare by host time even on a busy machine).
 * ---------------------------------------------------------------------- */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static LARGE_INTEGER g_bench_t0;
static double ft_s(FILETIME f) { return (double)(((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7; }
#endif
static void bench_exit(sh4_ctx *c, void *user) {
    (void)user;
#ifdef _WIN32
    LARGE_INTEGER now, fq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&fq);
    FILETIME cr, ex, k, u, tk, tu;
    GetProcessTimes(GetCurrentProcess(), &cr, &ex, &k, &u);
    GetThreadTimes(GetCurrentThread(), &cr, &ex, &tk, &tu);
    fprintf(stderr, "[perf] guest %.2f s: host wall %.2f s, process cpu %.2f s, sh4 thread cpu %.2f s\n",
            (double)c->cycles / (double)sh4rt_cpu_hz, (double)(now.QuadPart - g_bench_t0.QuadPart) / (double)fq.QuadPart,
            ft_s(k) + ft_s(u), ft_s(tk) + ft_s(tu));
#else
    fprintf(stderr, "[perf] guest %.2f s\n", (double)c->cycles / (double)sh4rt_cpu_hz);
#endif
    {   /* guest state fingerprint (FNV-1a over RAM and R0-R15).  Runs are not
         * bit-deterministic today (RTC, host-timed paths), so a mismatch alone
         * proves nothing; equal hashes do mean equal guest state. */
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < 0x01000000u; i += 8) {
            uint64_t w;
            memcpy(&w, c->ram + i, 8);
            h = (h ^ w) * 1099511628211ull;
        }
        for (int i = 0; i < 16; i++) h = (h ^ c->r[i]) * 1099511628211ull;
        fprintf(stderr, "[perf] guest RAM+regs hash %016llX, PR=0x%08X\n", (unsigned long long)h, c->pr);
    }
    fflush(stderr);
    exit(0);
}

/* ------------------------------------------------------------------------
 * SH-4 performance counters: PMCR1/2 at 0xFF000084/88 (16-bit), PMCTR1H/L
 * at 0xFF100004/08 and PMCTR2H/L at 0xFF10000C/10 (48-bit count, high 16
 * bits first).  PMCR: 0x8000 PMEN, 0x4000 PMST (count), 0x2000 PMCLR (clear;
 * not stored), 0x0100 count the bus-clock ratio instead of CPU cycles,
 * [5:0] event.  Only event 0x23 (elapsed time) in CPU cycles is modelled:
 * it counts c->cycles, i.e. sh4rt_cpu_hz per second.  Other events and the
 * ratio mode hold their count.  Probe disc 3 uses counter 1 to measure the
 * clock; Illbleed does not touch them ([pmc] is logged once if a guest
 * does), so they are not in save states.
 * ---------------------------------------------------------------------- */
static struct { uint16_t cr; uint64_t held, base; } g_pmc[2];

static int pmc_running(int i) {
    uint16_t cr = g_pmc[i].cr;
    return (cr & 0xC000u) == 0xC000u && !(cr & 0x0100u) && (cr & 0x3Fu) == 0x23u;
}
static uint64_t pmc_count(sh4_ctx *c, int i) {
    uint64_t n = g_pmc[i].held + (pmc_running(i) ? c->cycles - g_pmc[i].base : 0);
    return n & 0xFFFFFFFFFFFFull;
}
static void pmc_note(uint32_t a) {
    static int noted;
    if (!noted++) fprintf(stderr, "[pmc] guest accesses the performance counters (0x%08X)\n", a);
}
static int pmcr_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    if (a != 0xFF000084u && a != 0xFF000088u) return 0;
    pmc_note(a);
    *v = g_pmc[(a - 0xFF000084u) / 4].cr;
    return 1;
}
static int pmcr_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    if (a != 0xFF000084u && a != 0xFF000088u) return 0;
    pmc_note(a);
    int i = (int)((a - 0xFF000084u) / 4);
    uint64_t n = (v & 0x2000u) ? 0 : pmc_count(c, i);
    g_pmc[i].cr = (uint16_t)(v & ~0x2000u);
    g_pmc[i].held = n;
    g_pmc[i].base = c->cycles;
    return 1;
}
static int pmctr_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)size;
    if (a < 0xFF100004u || a > 0xFF100010u || (a & 3u)) return 0;
    pmc_note(a);
    int i = (int)((a - 0xFF100004u) / 8), lo = (int)(((a - 0xFF100004u) / 4) & 1u);
    uint64_t n = pmc_count(c, i);
    *v = lo ? (uint32_t)n : (uint32_t)(n >> 32);
    return 1;
}

/* ------------------------------------------------------------------------ */
uint64_t sh4rt_cpu_hz = SH4RT_CPU_HZ_DEFAULT;

void sh4rt_timing_init(sh4_ctx *c) {
    /* ILLBLEED_CPU_HZ: the SH-4 clock (sh4rt.h); 200000000 = the old model */
    const char *hz = getenv("ILLBLEED_CPU_HZ");
    if (hz && *hz) {
        double x = atof(hz);
        if (x >= 100e6 && x <= 400e6) {
            sh4rt_cpu_hz = (uint64_t)(x + 0.5);
            fprintf(stderr, "[sched] ILLBLEED_CPU_HZ=%llu (default %u)\n", (unsigned long long)sh4rt_cpu_hz,
                    SH4RT_CPU_HZ_DEFAULT);
        } else {
            fprintf(stderr, "[sched] ILLBLEED_CPU_HZ=%s ignored (100e6..400e6)\n", hz);
        }
    }
    /* ILLBLEED_CPI = SH-4 cycles charged per guest instruction (default 1).
     * Device time (TMU, SPG/vblank, AICA, GD-ROM) runs on c->cycles at the
     * real clock (sh4rt_cpu_hz), so this sets how much guest work fits in a
     * frame.  1 is
     * our model of the hardware (dual issue roughly offsets cache and bus
     * stalls).  It is NOT what the Flycast oracle runs: Flycast's release
     * interpreter underclocks the SH-4 on purpose (CPU_RATIO 8 x the
     * pipeline's issue cycles, ~4 cycles per instruction measured on this
     * game's boot: 1007 ms vs our 252 ms for Kamui's 2M-call VRAM clear),
     * so ILLBLEED_CPI=4 lines our guest timing up with an oracle capture
     * (Flycast's GDB server always runs the interpreter; see "Guest timing"
     * in tools/oracle/flycast_capture.py). */
    const char *cpi = getenv("ILLBLEED_CPI");
    if (cpi && atof(cpi) > 1.0) {
        double x = (atof(cpi) - 1.0) * 65536.0 + 0.5;
        c->cpi_x = x > 4.0e9 ? 4000000000u : (uint32_t)x;
        fprintf(stderr, "[sched] ILLBLEED_CPI=%.4f cycles per instruction\n", 1.0 + c->cpi_x / 65536.0);
    }
    c->cpi_d = c->cpi_x;   /* the cost SH4_TICK charges (framepace.c lowers it for an overrunning frame) */
    const char *ea = getenv("ILLBLEED_EXIT_AFTER");
    if (ea && atof(ea) > 0) {
#ifdef _WIN32
        QueryPerformanceCounter(&g_bench_t0);
#endif
        sh4rt_event_schedule(c, sh4rt_event_new(bench_exit, NULL, "bench_exit"),
                             c->cycles + (uint64_t)(atof(ea) * (double)sh4rt_cpu_hz));
    }
    /* boot entry state (VBR = 0x8C00F400 etc.) is set in main.c.  Shinobi's
     * syIntInit copies its exception/interrupt stubs to VBR+0x000/0x100/0x600;
     * see the copied-code lookup in dispatch.c. */
    const char *tr = getenv("ILLBLEED_IRQ_TRACE");
    g_trace = tr ? atoi(tr) : 0;
    sh4rt_dispatch_init(c);
    sh4rt_mmio_register(0xFFD00000u, 0x10u, intc_read, intc_write, NULL);
    memset(g_pmc, 0, sizeof g_pmc);
    sh4rt_mmio_register(0xFF000084u, 0x8u, pmcr_read, pmcr_write, NULL);
    sh4rt_mmio_register(0xFF100004u, 0x10u, pmctr_read, NULL, NULL);
    holly_init(c);
    tmu_init(c);
    spg_init(c);
    dma_init(c);
    framepace_init(c);
    update_next_event(c);
}

/* ---- save states (savestate.c).  Events are matched by name and occurrence
 * (ids depend on which devices registered, e.g. bench_exit); bench_exit keeps
 * this run's time.  framepace's event is not in the list either: its time is
 * in framepace's own record at the end of this section (written only while
 * "Smooth out the original's slowdowns" is on), so a state saved with the
 * option off is the same bytes as before the option existed.  Interrupt
 * delivery must not be in progress. ---- */
#include "savestate.h"
int sh4rt_in_events(void) { return g_in_events; }
static int ev_unsaved(const char *name) { return !strcmp(name, "bench_exit") || !strcmp(name, FRAMEPACE_EVENT); }

void sh4rt_sched_state_io(sh4_ctx *c, ss_io *io) {
    int32_t n = 0;
    for (int i = 0; i < g_nev; i++) n += !ev_unsaved(g_ev[i].name);
    int32_t nsaved = n;
    SS_VAR(io, nsaved);
    if (ss_loading(io) && nsaved != n) {
        /* nothing more is read: a count from the file (0x7FFFFFFF) would
         * otherwise loop for minutes (review round 2 N3) */
        ss_fail(io, "the state has a different set of device events");
        return;
    }
    for (int k = 0, i = 0; k < nsaved; k++, i++) {
        struct { char name[24]; int32_t occ, active; uint64_t when; } e;
        memset(&e, 0, sizeof e);
        if (!ss_loading(io)) {
            while (ev_unsaved(g_ev[i].name)) i++;
            strncpy(e.name, g_ev[i].name, sizeof e.name - 1);
            for (int j = 0; j < i; j++) e.occ += !strcmp(g_ev[j].name, g_ev[i].name);
            e.active = g_ev[i].active;
            e.when = g_ev[i].when;
        }
        SS_VAR(io, e);
        if (!ss_loading(io)) continue;
        int found = -1;
        for (int j = 0, occ = 0; j < g_nev && found < 0; j++)
            if (!strncmp(g_ev[j].name, e.name, sizeof e.name) && occ++ == e.occ) found = j;
        if (found < 0) { ss_fail(io, "the state has an event this build does not"); continue; }
        g_ev[found].active = e.active;
        g_ev[found].when = e.when;
    }
    SS_VAR(io, g_irq);
    SS_VAR(io, g_irq_delivered);
    SS_VAR(io, g_icr);
    SS_VAR(io, g_ipr);
    framepace_state_io(c, io);   /* its optional tail (framepace.h) */
    if (ss_loading(io)) {
        g_nest = 0;
        g_in_events = 0;
        recompute_min();
        update_next_event(c);
    }
}
