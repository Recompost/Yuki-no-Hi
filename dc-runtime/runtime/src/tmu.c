/* SH-4 timer unit (TMU), channels 0-2.
 *
 *   TOCR 0xFFD80000 (8)   TSTR 0xFFD80004 (8, bit n starts channel n)
 *   channel n at 0xFFD80008 + 12n: TCOR (32), TCNT (32), TCR (16)
 *   TCPR2 0xFFD8002C (input capture, unused)
 *
 * TCNT counts down at Pphi / prescale (Pphi = 50 MHz = CPU clock / 4;
 * TCR.TPSC 0-4 = /4 /16 /64 /256 /1024).  After it passes 0 it reloads from
 * TCOR and sets TCR.UNF; with TCR.UNIE the TUNIn interrupt (INTEVT
 * 0x400/0x420/0x440) is requested at the IPRA priority while UNF stays set.
 * TCNT is computed from c->cycles on every read, so polled timing works.
 */
#include "sh4.h"
#include "sh4rt.h"

#include <stdio.h>

#define TMU_BASE 0xFFD80000u
#define TCR_UNF  0x0100u
#define TCR_UNIE 0x0020u

typedef struct {
    uint32_t tcor, tcr;
    uint32_t base_count;    /* TCNT at base_cycles */
    uint64_t base_cycles;
    int running;
    int ev;
} tmu_chan;

static tmu_chan g_ch[3];
static uint8_t g_tocr, g_tstr;
static uint64_t g_underflows[3];

static uint64_t tick_cycles(const tmu_chan *t) {
    static const uint32_t div[8] = {4, 16, 64, 256, 1024, 1024, 1024, 1024};
    return 4ull * div[t->tcr & 7u];   /* CPU cycles per count */
}

/* bring base_count/base_cycles up to date with c->cycles, setting UNF on underflow */
static void tmu_sync(sh4_ctx *c, int n) {
    tmu_chan *t = &g_ch[n];
    if (!t->running) { t->base_cycles = c->cycles; return; }
    uint64_t per = tick_cycles(t);
    if (c->cycles <= t->base_cycles) return;
    uint64_t ticks = (c->cycles - t->base_cycles) / per;
    if (!ticks) return;
    t->base_cycles += ticks * per;
    if (ticks <= t->base_count) {
        t->base_count -= (uint32_t)ticks;
        return;
    }
    /* underflowed at least once: first after base_count + 1 ticks, then every tcor + 1 */
    uint64_t rest = ticks - (uint64_t)t->base_count - 1;
    uint64_t period = (uint64_t)t->tcor + 1;
    g_underflows[n] += 1 + rest / period;
    t->base_count = t->tcor - (uint32_t)(rest % period);
    t->tcr |= TCR_UNF;
}

static void tmu_irq_update(sh4_ctx *c, int n) {
    tmu_chan *t = &g_ch[n];
    int lvl = ((t->tcr & TCR_UNF) && (t->tcr & TCR_UNIE)) ? sh4rt_intc_tmu_level(n) : 0;
    sh4rt_irq_set(c, SH4_IRQ_TMU0 + n, lvl, 0x400u + 0x20u * (uint32_t)n);
}

static void tmu_reschedule(sh4_ctx *c, int n) {
    tmu_chan *t = &g_ch[n];
    sh4rt_event_cancel(c, t->ev);
    /* the interrupt line only matters with UNIE; UNF alone is computed lazily */
    if (!t->running || !(t->tcr & TCR_UNIE)) return;
    uint64_t when = t->base_cycles + ((uint64_t)t->base_count + 1) * tick_cycles(t);
    sh4rt_event_schedule(c, t->ev, when);
}

static void tmu_event(sh4_ctx *c, void *user) {
    int n = (int)(intptr_t)user;
    tmu_sync(c, n);
    tmu_irq_update(c, n);
    tmu_reschedule(c, n);
}

static void tmu_ipr_changed(sh4_ctx *c) {
    for (int n = 0; n < 3; n++) tmu_irq_update(c, n);
}

static int tmu_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)size;
    uint32_t off = a - TMU_BASE;
    if (off == 0x00) { *v = g_tocr; return 1; }
    if (off == 0x04) { *v = g_tstr; return 1; }
    if (off >= 0x08 && off < 0x2C) {
        int n = (int)((off - 0x08) / 12);
        uint32_t r = (off - 0x08) % 12;
        tmu_sync(c, n);
        if (r == 0) *v = g_ch[n].tcor;
        else if (r == 4) *v = g_ch[n].base_count;
        else if (r == 8) *v = g_ch[n].tcr & 0xFFFFu;
        else return 0;
        return 1;
    }
    if (off == 0x2C) { *v = 0; return 1; }
    return 0;
}

static int tmu_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    uint32_t off = a - TMU_BASE;
    if (off == 0x00) { g_tocr = (uint8_t)v; return 1; }
    if (off == 0x04) {
        for (int n = 0; n < 3; n++) {
            int run = (v >> n) & 1;
            tmu_sync(c, n);
            if (run != g_ch[n].running) {
                g_ch[n].running = run;
                g_ch[n].base_cycles = c->cycles;
            }
            tmu_reschedule(c, n);
        }
        g_tstr = (uint8_t)(v & 7u);
        return 1;
    }
    if (off >= 0x08 && off < 0x2C) {
        int n = (int)((off - 0x08) / 12);
        uint32_t r = (off - 0x08) % 12;
        tmu_chan *t = &g_ch[n];
        tmu_sync(c, n);
        if (r == 0) t->tcor = v;
        else if (r == 4) { t->base_count = v; t->base_cycles = c->cycles; }
        else if (r == 8) {
            uint32_t unf = t->tcr & TCR_UNF & v;   /* UNF: write 0 clears, 1 keeps */
            t->tcr = (v & ~(uint32_t)(TCR_UNF | 0x0200u)) | unf;
        } else return 0;
        tmu_irq_update(c, n);
        tmu_reschedule(c, n);
        return 1;
    }
    if (off == 0x2C) return 1;
    return 0;
}

uint64_t tmu_underflow_count(int n) { return g_underflows[n]; }

void tmu_init(sh4_ctx *c) {
    for (int n = 0; n < 3; n++) {
        g_ch[n].tcor = g_ch[n].base_count = 0xFFFFFFFFu;
        g_ch[n].base_cycles = c->cycles;
        g_ch[n].ev = sh4rt_event_new(tmu_event, (void *)(intptr_t)n, "tmu");
    }
    sh4rt_intc_set_listener(tmu_ipr_changed);
    sh4rt_mmio_register(TMU_BASE, 0x30u, tmu_read, tmu_write, NULL);
}

/* ---- save states (savestate.c) ---- */
#include "savestate.h"
void tmu_state_io(ss_io *io) {
    for (int i = 0; i < 3; i++) {
        int ev = g_ch[i].ev;   /* event ids are this run's */
        SS_VAR(io, g_ch[i]);
        g_ch[i].ev = ev;
    }
    SS_VAR(io, g_tocr);
    SS_VAR(io, g_tstr);
    SS_VAR(io, g_underflows);
}
