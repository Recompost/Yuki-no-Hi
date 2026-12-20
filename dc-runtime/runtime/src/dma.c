/* System-bus DMA paths that end in a Holly interrupt, and a minimal Tile
 * Accelerator input scanner.
 *
 * CH2 DMA (SH-4 DMAC channel 2 -> TA/texture path):
 *   SB_C2DSTAT 0x005F6800 destination, SB_C2DLEN 0x005F6804 length,
 *   SB_C2DST 0x005F6808 write 1 to start.  Source is the DMAC's SAR2
 *   (0xFFA00020).  On completion: SAR2 += len, DMATCR2 = 0, CHCR2.TE = 1,
 *   SB_C2DST = 0, ISTNRM bit 19.  Destination 0x10000000-0x107FFFFF is the
 *   TA polygon FIFO (fed to the TA decoder, pvr_ta.c), 0x10800000-0x10FFFFFF
 *   the YUV converter (pvr_ta.c), 0x11000000-0x11FFFFFF the direct texture path (copied into
 *   texture memory, 64- or 32-bit path per SB_LMMODE0, SB_C2DSTAT advances).
 *
 * G2 DMA (system RAM <-> AICA/expansion), 4 channels at 0x005F7800 + 0x20*n:
 *   STAG +0 (G2 side), STAR +4 (system side), LEN +8, DIR +0xC (0 = to G2),
 *   TSEL +0x10, EN +0x14, ST +0x18, SUSP +0x1C.  Writing ST = 1 copies the
 *   block at once; ST drops back to 0 and ISTNRM bit 15 + n is raised when
 *   the transfer would end on the 16-bit 25 MHz G2 bus (4 cycles a byte).
 *
 * TA input: each 32-byte unit goes to the TA decoder (pvr_ta.c), which
 * builds the display list and returns the end-of-list ISTNRM bits (7 opaque,
 * 8 opaque modifier, 9 translucent, 10 translucent modifier, 21
 * punch-through) raised here.
 */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SB_C2DSTAT 0x005F6800u
#define SB_C2DLEN  0x005F6804u
#define SB_C2DST   0x005F6808u
#define SB_LMMODE0 0x005F6884u
#define SB_LMMODE1 0x005F6888u
#define DMAC_SAR2    0xFFA00020u
#define DMAC_DMATCR2 0xFFA00028u
#define DMAC_CHCR2   0xFFA0002Cu
#define G2_BASE    0x005F7800u
#define G2_DMA_SETUP       0u      /* no measured setup time (Flycast's oracle uses none either) */
/* Iphi / (G2 25 MHz x 2 bytes).  Kept in CPU cycles when the clock was
 * corrected to 199.49 MHz (sh4rt.h): Holly's system bus runs on the SH-4's
 * bus clock (CKIO = Iphi / 2 = 100 MHz nominal) and G2's 25 MHz is that
 * clock divided by 4, so G2 is slow by the same 0.25% and a byte stays 4
 * CPU cycles.  Evidence that the bus side is in the CPU's clock domain
 * (not the AICA's or the video crystal): probe discs 1 and 2 measured bus
 * accesses at whole CPU-cycle costs, reproducible to 0.01 cycle across
 * boots (VRAM store loop 24.00, 8 TMU reads 160.00).  G2 transfer time
 * itself was not measured on hardware. */
#define G2_CYCLES_PER_BYTE 4u
/* ILLBLEED_G2_COST=hw (sh4rt.h): measured on hardware.  G2 DMA 64 KB to
 * sound RAM 26.52 cycles a byte, from it 39.69 (disc 4); a 2 MB clear by
 * DMA 105.9 cycles per 4 bytes (disc 5).  CPU: back-to-back 32-bit writes
 * 104 each (disc 4), 105.8 in a 3-instruction loop (disc 5 W32 NW); 16-bit
 * writes 162.4 per store with a FIFO wait every 8th (disc 5 W16 W8); reads
 * 253-254 / 182 (16-bit) in all; FIFO status 18 in all (disc 4).  With these
 * the probe harness gives disc 5's page 2 within 3.5% on every row (SDK
 * loop 300.3 ms vs 303.1, DMA 278.6 vs 278.3, FIFO wait per store 325.9 vs
 * 325.9). */
#define G2_HW_DMA_TO_X10   265u    /* cycles per byte x 10, system RAM -> G2 */
#define G2_HW_DMA_FROM_X10 397u    /* G2 -> system RAM */
#define G2_HW_WRITE32      104u
#define G2_HW_WRITE16      160u
#define G2_HW_READ32       253u
#define G2_HW_READ16       181u
#define G2_HW_FIFO_READ     17u
#define G2_FIFO_STATUS     0x005F688Cu

int sh4rt_g2_cost_hw;
static uint64_t g_g2_free;   /* CPU cycle at which the last posted G2 write is done */
static int g_g2_in_dma;      /* G2 DMA copying (its words are not CPU accesses) */

static uint32_t g_c2[3];
static int g_ev_ch2, g_ev_g2[4];
static uint32_t g_g2[4][8];
static uint64_t g_ch2_count, g_g2_count, g_ta_lists;

/* ------------------------------------------------------------------------
 * TA scanner
 * ---------------------------------------------------------------------- */
/* the decoder (pvr_ta.c) builds the display list and returns end-of-list bits */
static void ta_unit(sh4_ctx *c, const uint8_t *p) {
    uint32_t w[8];
    memcpy(w, p, 32);
    uint32_t bits = pvr_ta_write(w);
    for (int b = 0; bits; b++, bits >>= 1)
        if (bits & 1u) { holly_raise(c, 0, b); g_ta_lists++; }
}

void ta_fifo_input(sh4_ctx *c, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i + 32 <= len; i += 32) ta_unit(c, data + i);
}

void ta_list_reset(void) { pvr_ta_reset(); }

/* ------------------------------------------------------------------------
 * CH2
 * ---------------------------------------------------------------------- */
static void ch2_done(sh4_ctx *c, void *u) {
    (void)u;
    holly_raise(c, 0, 19);
}

static void ch2_start(sh4_ctx *c) {
    uint32_t src = sh4rt_reg_get(DMAC_SAR2), dst = g_c2[0], len = g_c2[1];
    g_ch2_count++;
    uint32_t pdst = dst & 0x1FFFFFFFu;
    if (pdst >= 0x10000000u && pdst < 0x10800000u) {
        uint8_t buf[32];
        for (uint32_t i = 0; i + 32 <= len; i += 32) {
            for (int k = 0; k < 32; k += 4) {
                uint32_t w = sh4_read32(c, src + i + (uint32_t)k);
                memcpy(buf + k, &w, 4);
            }
            ta_unit(c, buf);
        }
    } else if ((pdst & 0x1F000000u) == 0x11000000u || (pdst & 0x1F000000u) == 0x13000000u) {
        int lm = (sh4rt_reg_get((pdst & 0x02000000u) ? SB_LMMODE1 : SB_LMMODE0) & 1);
        uint32_t base = (lm ? 0x05000000u : 0x04000000u) | (pdst & 0x00FFFFFFu);
        for (uint32_t i = 0; i < len; i += 4)
            sh4_mmio_write(c, base + i, sh4_read32(c, src + i), 4);
        g_c2[0] = dst + len;
    }
    else if (pdst >= 0x10800000u && pdst < 0x11000000u) {   /* YUV converter (pvr_ta.c) */
        uint8_t buf[32];
        for (uint32_t i = 0; i + 32 <= len; i += 32) {
            for (int k = 0; k < 32; k += 4) {
                uint32_t w = sh4_read32(c, src + i + (uint32_t)k);
                memcpy(buf + k, &w, 4);
            }
            pvr_yuv_input(c, buf, 32);
        }
    }
    sh4rt_reg_set(DMAC_SAR2, src + len);
    sh4rt_reg_set(DMAC_DMATCR2, 0);
    sh4rt_reg_set(DMAC_CHCR2, sh4rt_reg_get(DMAC_CHCR2) | 2u);
    g_c2[1] = 0;
    g_c2[2] = 0;
    sh4rt_event_schedule(c, g_ev_ch2, c->cycles + 2000u + len / 8u);
}

static int ch2_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    if (a < SB_C2DSTAT || a > SB_C2DST || (a & 3u)) return 0;
    *v = g_c2[(a - SB_C2DSTAT) >> 2];
    return 1;
}

static int ch2_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    if (a < SB_C2DSTAT || a > SB_C2DST || (a & 3u)) return 0;
    g_c2[(a - SB_C2DSTAT) >> 2] = v;
    if (a == SB_C2DST && (v & 1u)) ch2_start(c);
    return 1;
}

/* ------------------------------------------------------------------------
 * G2
 * ---------------------------------------------------------------------- */
static void g2_done(sh4_ctx *c, void *u) {
    int ch = (int)(intptr_t)u;
    uint32_t *r = g_g2[ch];
    r[6] = 0;                            /* ST */
    if (r[2] & 0x80000000u) r[5] = 0;    /* DMA end mode: disable on completion */
    holly_raise(c, 0, 15 + ch);
}

static void g2_start(sh4_ctx *c, int ch) {
    uint32_t *r = g_g2[ch];
    uint32_t g2 = r[0], sys = r[1], len = r[2] & 0x7FFFFFE0u, dir = r[3] & 1u;
    g_g2_count++;
    g_g2_in_dma = 1;
    for (uint32_t i = 0; i < len; i += 4) {
        if (!dir) sh4_mmio_write(c, g2 + i, sh4_read32(c, sys + i), 4);
        else sh4_write32(c, sys + i, sh4_mmio_read(c, g2 + i, 4));
    }
    g_g2_in_dma = 0;
    r[0] = g2 + len;
    r[1] = sys + len;
    /* the G2 bus moves 16 bits per 25 MHz clock (50 MB/s): 4 SH-4 cycles a
     * byte.  ST reads 1 until then (the data is copied at once).  With
     * ILLBLEED_G2_COST=hw the measured rate instead (sound RAM, not the bus,
     * sets it). */
    uint64_t t = (uint64_t)len * G2_CYCLES_PER_BYTE;
    if (sh4rt_g2_cost_hw) t = ((uint64_t)len * (dir ? G2_HW_DMA_FROM_X10 : G2_HW_DMA_TO_X10) + 5u) / 10u;
    sh4rt_event_schedule(c, g_ev_g2[ch], c->cycles + G2_DMA_SETUP + t);
}

/* ILLBLEED_G2_COST=hw: one SH-4 access to the G2 area (memory.c) */
void dma_g2_cpu_access(sh4_ctx *c, int size, int write) {
    if (g_g2_in_dma) return;
    if (c->cycles < g_g2_free) c->cycles = g_g2_free;   /* wait for the previous write */
    if (write) g_g2_free = c->cycles + (size == 4 ? G2_HW_WRITE32 : G2_HW_WRITE16);
    else c->cycles += size == 4 ? G2_HW_READ32 : G2_HW_READ16;
}

/* the G2 FIFO status: bit 0 (AICA side) and bit 4 (G2 bus) read 1 while a
 * posted write is pending */
static int g2_fifo_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)size;
    if (a != G2_FIFO_STATUS) return 0;
    c->cycles += G2_HW_FIFO_READ;
    *v = c->cycles < g_g2_free ? 0x11u : 0u;
    return 1;
}

static int g2_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    uint32_t off = a - G2_BASE;
    if (off >= 0x80u || (off & 3u)) return 0;
    *v = g_g2[off >> 5][(off & 0x1Fu) >> 2];
    return 1;
}

static int g2_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)size;
    uint32_t off = a - G2_BASE;
    if (off >= 0x80u || (off & 3u)) return 0;
    int ch = (int)(off >> 5), reg = (int)((off & 0x1Fu) >> 2);
    g_g2[ch][reg] = v;
    if (reg == 6 && (v & 1u) && (g_g2[ch][5] & 1u)) g2_start(c, ch);
    return 1;
}

void dma_stats(uint64_t *ch2, uint64_t *g2, uint64_t *ta_lists) {
    *ch2 = g_ch2_count; *g2 = g_g2_count; *ta_lists = g_ta_lists;
}

void dma_init(sh4_ctx *c) {
    (void)c;
    g_ev_ch2 = sh4rt_event_new(ch2_done, NULL, "ch2");
    for (int i = 0; i < 4; i++) g_ev_g2[i] = sh4rt_event_new(g2_done, (void *)(intptr_t)i, "g2");
    sh4rt_mmio_register(SB_C2DSTAT, 0x0Cu, ch2_read, ch2_write, NULL);
    sh4rt_mmio_register(G2_BASE, 0x80u, g2_read, g2_write, NULL);
    const char *m = getenv("ILLBLEED_G2_COST");
    sh4rt_g2_cost_hw = m && !strcmp(m, "hw");
    if (m && *m && !sh4rt_g2_cost_hw && strcmp(m, "current"))
        fprintf(stderr, "[dma] ILLBLEED_G2_COST=%s not understood (current, hw)\n", m);
    g_g2_free = 0;
    if (sh4rt_g2_cost_hw) {
        sh4rt_mmio_register(G2_FIFO_STATUS, 4u, g2_fifo_read, NULL, NULL);
        fprintf(stderr, "[dma] G2 cost model: hardware (DMA 26.5/39.7 cycles a byte; CPU writes posted, "
                        "104/160 a write; reads 253/181)\n");
    }
}

/* ---- save states (savestate.c) ---- */
#include "savestate.h"
void dma_state_io(ss_io *io) {
    SS_VAR(io, g_c2);
    SS_VAR(io, g_g2);
    SS_VAR(io, g_ch2_count);
    SS_VAR(io, g_g2_count);
    SS_VAR(io, g_ta_lists);
    /* ILLBLEED_G2_COST=hw: not saved (the layout stays the same with the
     * model off); a loaded state starts with the G2 bus free, never with a
     * busy-until time from another point of the timeline.  Freed on a save
     * too, so the run that goes on after the save and a load of that state
     * see the same bus (review round 5) */
    g_g2_free = 0;
}
