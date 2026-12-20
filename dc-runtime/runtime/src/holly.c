/* Holly (system bus) interrupt controller.
 *
 *   SB_ISTNRM 0x005F6900  normal status. Bits 0-29 are event sources, write 1
 *                         to clear. Bit 30 reads as (ISTEXT != 0), bit 31 as
 *                         (ISTERR != 0).
 *   SB_ISTEXT 0x005F6904  external status (GD-ROM, AICA, modem, expansion):
 *                         level-sensitive, read-only; the device clears it.
 *   SB_ISTERR 0x005F6908  error status, write 1 to clear.
 *   SB_IML2NRM/EXT/ERR 0x005F6910/14/18, SB_IML4* 0x005F6920/24/28,
 *   SB_IML6* 0x005F6930/34/38: per-level enable masks.
 *
 * Holly drives the SH-4's IRL[3:0] pins in encoded mode (ICR.IRLM = 0).
 * An encoded IRL value n requests priority level 15 - n with INTEVT
 * 0x200 + 0x20 * n. Holly encodes its three outputs as:
 *   IML6 -> IRL 9  (0b1001) -> level 6 -> INTEVT 0x320
 *   IML4 -> IRL 11 (0b1011) -> level 4 -> INTEVT 0x360
 *   IML2 -> IRL 13 (0b1101) -> level 2 -> INTEVT 0x3A0
 * (matching the Katana SDK's syInt codes and the KallistiOS/flycast tables).
 * When several levels are active the highest is presented.
 */
#include "sh4.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>

#define SB_ISTNRM 0x005F6900u
#define SB_ISTEXT 0x005F6904u
#define SB_ISTERR 0x005F6908u
#define SB_IML2NRM 0x005F6910u
#define SB_IML4NRM 0x005F6920u
#define SB_IML6NRM 0x005F6930u

static uint32_t g_ist[3];        /* NRM (bits 0-29), EXT, ERR */
static uint32_t g_iml[3][3];     /* [level index 0=2,1=4,2=6][NRM/EXT/ERR] */
static uint64_t g_raise_count[3][32];

static void holly_update(sh4_ctx *c) {
    static const int level[3] = {2, 4, 6};
    int best = -1;
    for (int i = 2; i >= 0; i--) {
        if ((g_ist[0] & g_iml[i][0]) || (g_ist[1] & g_iml[i][1]) || (g_ist[2] & g_iml[i][2])) {
            best = i;
            break;
        }
    }
    if (best < 0) { sh4rt_irq_set(c, SH4_IRQ_IRL, 0, 0); return; }
    int lvl = level[best];
    uint32_t irl = 15u - (uint32_t)lvl;
    sh4rt_irq_set(c, SH4_IRQ_IRL, lvl, 0x200u + 0x20u * irl);
}

void holly_raise(sh4_ctx *c, int reg, int bit) {
    if (reg < 0 || reg > 2 || bit < 0 || bit > 31) return;
    if (reg == 0 && bit >= 30) return;
    g_ist[reg] |= 1u << bit;
    g_raise_count[reg][bit]++;
    holly_update(c);
}

void holly_clear(sh4_ctx *c, int reg, int bit) {
    if (reg < 0 || reg > 2 || bit < 0 || bit > 31) return;
    g_ist[reg] &= ~(1u << bit);
    holly_update(c);
}

uint32_t holly_status(int reg) {
    if (reg == 0) {
        uint32_t v = g_ist[0] & 0x3FFFFFFFu;
        if (g_ist[1]) v |= 0x40000000u;
        if (g_ist[2]) v |= 0x80000000u;
        return v;
    }
    return (reg >= 0 && reg <= 2) ? g_ist[reg] : 0;
}

uint64_t holly_raise_count(int reg, int bit) { return g_raise_count[reg & 3][bit & 31]; }

static int holly_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c;
    uint32_t base = a & ~3u, val;
    if (base == SB_ISTNRM) val = holly_status(0);
    else if (base == SB_ISTEXT) val = g_ist[1];
    else if (base == SB_ISTERR) val = g_ist[2];
    else if (base >= SB_IML2NRM && base < SB_IML6NRM + 12 && ((base & 0xF) < 12)) {
        int li = (int)((base - SB_IML2NRM) >> 4), ri = (int)((base & 0xF) >> 2);
        val = g_iml[li][ri];
    } else return 0;
    val >>= (a & 3u) * 8;
    if (size < 4) val &= (1u << (size * 8)) - 1u;
    *v = val;
    return 1;
}

static int holly_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    uint32_t base = a & ~3u;
    if (base == SB_ISTNRM) {
        static int trace = -1;
        if (trace < 0) { const char *e = getenv("ILLBLEED_IRQ_TRACE"); trace = e ? atoi(e) : 0; }
        if (trace > 0) {
            trace--;
            fprintf(stderr, "[holly] ISTNRM write 0x%08X (status 0x%08X, pr=0x%08X)\n", v,
                    holly_status(0), c->pr);
        }
        g_ist[0] &= ~(v & 0x3FFFFFFFu);
    }
    else if (base == SB_ISTEXT) { /* read-only */ }
    else if (base == SB_ISTERR) g_ist[2] &= ~v;
    else if (base >= SB_IML2NRM && base < SB_IML6NRM + 12 && ((base & 0xF) < 12)) {
        int li = (int)((base - SB_IML2NRM) >> 4), ri = (int)((base & 0xF) >> 2);
        g_iml[li][ri] = v;
    } else return 0;
    holly_update(c);
    return 1;
}

void holly_init(sh4_ctx *c) {
    (void)c;
    sh4rt_mmio_register(SB_ISTNRM, 0x40u, holly_read, holly_write, NULL);
}

/* ---- save states (savestate.c) ---- */
#include "savestate.h"
void holly_state_io(ss_io *io) {
    SS_VAR(io, g_ist);
    SS_VAR(io, g_iml);
    SS_VAR(io, g_raise_count);   /* the vblank count is the clock of input scripts and hashes */
}
