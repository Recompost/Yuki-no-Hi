/* Guest memory: main RAM, the slow path for everything that is not main
 * RAM (SH4_IS_RAM), and the store queues.
 *
 * Slow-path regions handled here:
 *   area 1  0x04000000-0x07FFFFFF  texture memory, 8 MiB (64-bit and 32-bit paths)
 *   area 0  0x00800000-0x00FFFFFF  AICA sound RAM, 2 MiB (mirrored)
 *           0x7C000000-0x7FFFFFFF  operand cache used as RAM (CCR.ORA)
 *           0xE0000000-0xE3FFFFFF  store queues SQ0/SQ1
 *   anything else: a sparse "register file" that remembers the last value
 *   written to each address (so polled registers read back what was
 *   written), with logging of the first few unique accesses.
 */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE   0x01000000u
#define VRAM_SIZE  0x00800000u
#define ARAM_SIZE  0x00200000u
#define OCRAM_SIZE 0x00004000u

#ifndef SH4RT_MMIO_LOG_LIMIT
#define SH4RT_MMIO_LOG_LIMIT 200
#endif

static uint8_t *g_vram;          /* stored in 64-bit-path (linear) order */
static uint8_t *g_aram;
static uint8_t g_ocram[OCRAM_SIZE];
/* SQ0, SQ1: shared with the generated code's inline 32-bit store (sh4.h) */
uint8_t sh4_sq_mem[2][32];
#define g_sq sh4_sq_mem

/* ------------------------------------------------------------------------
 * Sparse register file: open-addressed hash of aligned 32-bit words.
 * ---------------------------------------------------------------------- */
#define REG_CAP 65536u          /* power of two */
static uint32_t g_reg_key[REG_CAP];
static uint32_t g_reg_val[REG_CAP];
static uint8_t g_reg_used[REG_CAP];
static uint32_t g_reg_count;

static uint32_t hash32(uint32_t x) {
    x ^= x >> 16; x *= 0x7FEB352Du;
    x ^= x >> 15; x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

/* returns slot index, or -1 if absent and !create (or table full) */
static int reg_slot(uint32_t key, int create) {
    uint32_t h = hash32(key) & (REG_CAP - 1);
    for (uint32_t i = 0; i < REG_CAP; i++) {
        uint32_t s = (h + i) & (REG_CAP - 1);
        if (!g_reg_used[s]) {
            if (!create) return -1;
            if (g_reg_count >= REG_CAP - 1) {
                static int warned;
                if (!warned) { fprintf(stderr, "[mem] register file full\n"); warned = 1; }
                return -1;
            }
            g_reg_used[s] = 1;
            g_reg_key[s] = key;
            g_reg_val[s] = 0;
            g_reg_count++;
            return (int)s;
        }
        if (g_reg_key[s] == key) return (int)s;
    }
    return -1;
}

/* Canonical key for an address: P4 / area 7 control registers keep their
 * 0xFFxxxxxx form; everything else is reduced to the 29-bit physical address. */
static uint32_t reg_canon(uint32_t addr) {
    if (addr >= 0xE0000000u) return addr;
    uint32_t phys = addr & 0x1FFFFFFFu;
    if (phys >= 0x1C000000u) return phys | 0xE0000000u;
    return phys;
}

uint32_t sh4rt_reg_get(uint32_t addr) {
    int s = reg_slot(reg_canon(addr) & ~3u, 0);
    return s < 0 ? 0 : g_reg_val[s];
}

void sh4rt_reg_set(uint32_t addr, uint32_t v) {
    int s = reg_slot(reg_canon(addr) & ~3u, 1);
    if (s >= 0) g_reg_val[s] = v;
}

void sh4rt_reg_foreach(void (*fn)(void *u, uint32_t key, uint32_t val), void *u) {
    for (uint32_t s = 0; s < REG_CAP; s++)
        if (g_reg_used[s]) fn(u, g_reg_key[s], g_reg_val[s]);
}

static uint32_t size_mask(int size) {
    return size >= 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u);
}

static uint32_t regfile_read(uint32_t addr, int size) {
    uint32_t key = reg_canon(addr);
    int s = reg_slot(key & ~3u, 0);
    if (s < 0) return 0;
    return (g_reg_val[s] >> ((key & 3u) * 8)) & size_mask(size);
}

static void regfile_write(uint32_t addr, uint32_t val, int size) {
    uint32_t key = reg_canon(addr);
    int s = reg_slot(key & ~3u, 1);
    if (s < 0) return;
    uint32_t sh = (key & 3u) * 8, mask = size_mask(size) << sh;
    g_reg_val[s] = (g_reg_val[s] & ~mask) | ((val << sh) & mask);
}

/* ------------------------------------------------------------------------
 * Access logging: the first SH4RT_MMIO_LOG_LIMIT unique (addr,size,dir).
 * ---------------------------------------------------------------------- */
#define LOG_CAP 8192u
static uint32_t g_log_addr[LOG_CAP];
static uint8_t g_log_tag[LOG_CAP];   /* 0 = empty, else size | dir<<4 */
static unsigned g_log_unique;
static uint64_t g_mmio_total;

static void mmio_log(const sh4_ctx *c, uint32_t addr, int size, int is_write, uint32_t val) {
    g_mmio_total++;
    if (g_log_unique >= SH4RT_MMIO_LOG_LIMIT) return;
    uint8_t tag = (uint8_t)(size | (is_write ? 0x10 : 0x20));
    uint32_t h = hash32(addr ^ ((uint32_t)tag << 24)) & (LOG_CAP - 1);
    for (uint32_t i = 0; i < LOG_CAP; i++) {
        uint32_t s = (h + i) & (LOG_CAP - 1);
        if (g_log_tag[s] == 0) {
            g_log_tag[s] = tag;
            g_log_addr[s] = addr;
            g_log_unique++;
            fprintf(stderr, "[mmio %3u] %c%-2d 0x%08X %s 0x%08X  (pr=0x%08X)%s\n", g_log_unique,
                    is_write ? 'W' : 'R', size * 8, addr, is_write ? "<-" : "->", val, c ? c->pr : 0u,
                    g_log_unique == SH4RT_MMIO_LOG_LIMIT ? "  (log limit reached)" : "");
            return;
        }
        if (g_log_tag[s] == tag && g_log_addr[s] == addr) return;
    }
}

/* ------------------------------------------------------------------------
 * Texture memory.  The 64-bit path (0x04xxxxxx) is linear in g_vram; the
 * 32-bit path (0x05xxxxxx) interleaves the two 4 MiB banks per 32-bit word:
 * 32-bit offset a -> 64-bit offset ((a & 0x3FFFFC) << 1) | (a & 0x400000 ? 4 : 0) | (a & 3)
 * ---------------------------------------------------------------------- */
static uint32_t vram_off(uint32_t phys) {
    uint32_t a = phys & (VRAM_SIZE - 1);
    if (phys & 0x01000000u)  /* 32-bit path */
        return ((a & 0x3FFFFCu) << 1) | ((a & 0x400000u) ? 4u : 0u) | (a & 3u);
    return a;
}

static uint32_t bytes_read(uint32_t phys, int size, uint8_t *(*map)(uint32_t)) {
    uint32_t v = 0;
    for (int i = 0; i < size; i++) v |= (uint32_t)*map(phys + (uint32_t)i) << (i * 8);
    return v;
}

static void bytes_write(uint32_t phys, uint32_t val, int size, uint8_t *(*map)(uint32_t)) {
    for (int i = 0; i < size; i++) *map(phys + (uint32_t)i) = (uint8_t)(val >> (i * 8));
}

static uint8_t *map_vram(uint32_t phys) { return g_vram + vram_off(phys); }

/* VRAM write generations (sh4rt.h): a stamp per 4 KiB page of the 64-bit
 * path, from one 64-bit counter (no wrap in practice) */
#define VRAM_PAGES (VRAM_SIZE >> SH4RT_VRAM_PAGE_SHIFT)
static uint64_t g_vram_page_seq[VRAM_PAGES];
static uint64_t g_vram_seq;

void sh4rt_vram_touch(uint32_t off, uint32_t len) {
    if (!len) return;
    uint64_t s = ++g_vram_seq;
    if (len >= VRAM_SIZE) { for (uint32_t p = 0; p < VRAM_PAGES; p++) g_vram_page_seq[p] = s; return; }
    uint32_t p0 = (off & (VRAM_SIZE - 1)) >> SH4RT_VRAM_PAGE_SHIFT;
    uint32_t n = (((off & ((1u << SH4RT_VRAM_PAGE_SHIFT) - 1)) + len - 1) >> SH4RT_VRAM_PAGE_SHIFT) + 1;
    for (uint32_t i = 0; i < n && i < VRAM_PAGES; i++) g_vram_page_seq[(p0 + i) & (VRAM_PAGES - 1)] = s;
}
/* a 32-bit-path page of 2 KiB per bank lands in one 64-bit-path page */
void sh4rt_vram_touch32(uint32_t a32, uint32_t len) {
    if (!len) return;
    if (len >= VRAM_SIZE) { sh4rt_vram_touch_all(); return; }
    uint32_t end = a32 + len - 1;
    for (uint32_t a = a32;; a += 2048) {
        if ((int32_t)(a - end) > 0) a = end;
        sh4rt_vram_touch(vram_off(0x05000000u | (a & (VRAM_SIZE - 1))), 1);
        if (a == end) break;
    }
}
void sh4rt_vram_touch_all(void) { sh4rt_vram_touch(0, VRAM_SIZE); }
uint64_t sh4rt_vram_seq(void) { return g_vram_seq; }
uint64_t sh4rt_vram_range_seq(uint32_t first, uint32_t last) {
    if (last <= first) return 0;
    if (last > VRAM_SIZE) last = VRAM_SIZE;
    uint64_t m = 0;
    for (uint32_t p = first >> SH4RT_VRAM_PAGE_SHIFT; p <= (last - 1) >> SH4RT_VRAM_PAGE_SHIFT; p++)
        if (g_vram_page_seq[p] > m) m = g_vram_page_seq[p];
    return m;
}
/* a CPU / DMA / store-queue store of size bytes at phys (area 1) */
static void vram_store_touch(uint32_t phys, int size) {
    uint32_t o0 = vram_off(phys), o1 = vram_off(phys + (uint32_t)size - 1);
    uint64_t s = ++g_vram_seq;
    g_vram_page_seq[o0 >> SH4RT_VRAM_PAGE_SHIFT] = s;
    g_vram_page_seq[o1 >> SH4RT_VRAM_PAGE_SHIFT] = s;
}
/* deferred renders (pvr_display.c) write their pictures before any access to
 * their target ranges is made: [lo, hi) covers them all; inside it each
 * render's own range (and bank) is checked */
static inline void vram_pending_check(uint32_t phys, int size) {
    if (!pvr_render_pending) return;
    uint32_t o0 = vram_off(phys), o1 = vram_off(phys + (uint32_t)size - 1);
    if (o1 < pvr_render_pending_lo || o0 >= pvr_render_pending_hi) return;
    pvr_render_pending_access(phys, o0, o1);
}
static uint8_t *map_aram(uint32_t phys) { return g_aram + (phys & (ARAM_SIZE - 1)); }
uint8_t *sh4rt_aram(void) { return g_aram; }
static uint8_t *map_ocram(uint32_t addr) { return g_ocram + (addr & (OCRAM_SIZE - 1)); }
static uint8_t *map_sq(uint32_t addr) { return &g_sq[(addr >> 5) & 1u][addr & 31u]; }

enum { RGN_OTHER, RGN_VRAM, RGN_ARAM, RGN_OCRAM, RGN_SQ, RGN_RAM };

static int classify(uint32_t addr) {
    if ((addr & 0xFC000000u) == 0xE0000000u) return RGN_SQ;
    if ((addr & 0xFC000000u) == 0x7C000000u) return RGN_OCRAM;
    if (addr >= 0xE0000000u) return RGN_OTHER;
    uint32_t phys = addr & 0x1FFFFFFFu;
    if ((phys >> 26) == 1u) return RGN_VRAM;
    if (phys >= 0x00800000u && phys < 0x01000000u) return RGN_ARAM;
    if ((phys >> 26) == 3u) return RGN_RAM;  /* not reachable via SH4_IS_RAM fast path users */
    return RGN_OTHER;
}

/* ---- device registration (see sh4rt.h) ---- */
#define MAX_DEVICES 32
static struct { uint32_t base, end; sh4rt_dev_read rd; sh4rt_dev_write wr; void *user; } g_dev[MAX_DEVICES];
static int g_ndev;

static uint32_t dev_norm(uint32_t addr) {
    return addr >= 0xE0000000u ? addr : (addr & 0x1FFFFFFFu);
}

int sh4rt_mmio_register(uint32_t base, uint32_t size, sh4rt_dev_read rd, sh4rt_dev_write wr,
                        void *user) {
    if (g_ndev >= MAX_DEVICES) return -1;
    g_dev[g_ndev].base = dev_norm(base);
    g_dev[g_ndev].end = dev_norm(base) + size;
    g_dev[g_ndev].rd = rd;
    g_dev[g_ndev].wr = wr;
    g_dev[g_ndev].user = user;
    g_ndev++;
    return 0;
}

static int dev_read(sh4_ctx *c, uint32_t addr, int size, uint32_t *val) {
    uint32_t a = dev_norm(addr);
    for (int i = 0; i < g_ndev; i++)
        if (a >= g_dev[i].base && a < g_dev[i].end && g_dev[i].rd)
            if (g_dev[i].rd(g_dev[i].user, c, a, size, val)) return 1;
    return 0;
}

static int dev_write(sh4_ctx *c, uint32_t addr, uint32_t val, int size) {
    uint32_t a = dev_norm(addr);
    for (int i = 0; i < g_ndev; i++)
        if (a >= g_dev[i].base && a < g_dev[i].end && g_dev[i].wr)
            if (g_dev[i].wr(g_dev[i].user, c, a, val, size)) return 1;
    return 0;
}

/* the G2 area the ILLBLEED_G2_COST=hw model charges (dma.c): AICA registers,
 * RTC, sound RAM */
static int g2_area(uint32_t addr) {
    uint32_t phys = addr & 0x1FFFFFFFu;
    return addr < 0xE0000000u && phys >= 0x00700000u && phys < 0x01000000u;
}

uint32_t sh4_mmio_read(sh4_ctx *c, uint32_t addr, int size) {
    /* SH-4 cache address/data arrays (0xF0000000-0xF7FFFFFF): no cache to model */
    if ((addr & 0xF8000000u) == 0xF0000000u) return 0;
    if (SH4_UNLIKELY(sh4rt_g2_cost_hw) && g2_area(addr)) dma_g2_cpu_access(c, size, 0);
    switch (classify(addr)) {
    case RGN_VRAM:
        vram_pending_check(addr & 0x1FFFFFFFu, size);
        if (size == 4 && !(addr & 3u)) { uint32_t v; memcpy(&v, g_vram + vram_off(addr & 0x1FFFFFFFu), 4); return v; }
        return bytes_read(addr & 0x1FFFFFFFu, size, map_vram);
    case RGN_ARAM:  return bytes_read(addr & 0x1FFFFFFFu, size, map_aram);
    case RGN_OCRAM: return bytes_read(addr, size, map_ocram);
    case RGN_SQ:    return bytes_read(addr, size, map_sq);
    case RGN_RAM: {
        uint32_t v = 0;
        for (int i = 0; i < size; i++)
            v |= (uint32_t)c->ram[SH4_RAM_OFF(addr + (uint32_t)i)] << (i * 8);
        return v;
    }
    default: {
        uint32_t v;
        if (dev_read(c, addr, size, &v)) return v;
        v = regfile_read(addr, size);
        mmio_log(c, addr, size, 0, v);
        return v;
    }
    }
}

void sh4_mmio_write(sh4_ctx *c, uint32_t addr, uint32_t val, int size) {
    /* store queues: the Ninja library fills them with every vertex it sends */
    if ((addr & 0xFC000000u) == 0xE0000000u && (addr & 31u) + (uint32_t)size <= 32u) {
        uint8_t *d = &g_sq[(addr >> 5) & 1u][addr & 31u];   /* little-endian host */
        if (size == 4) memcpy(d, &val, 4);   /* constant sizes: no CRT memcpy call */
        else if (size == 2) memcpy(d, &val, 2);
        else memcpy(d, &val, (size_t)size);
        return;
    }
    if ((addr & 0xF8000000u) == 0xF0000000u) return;  /* cache arrays */
    if (SH4_UNLIKELY(sh4rt_g2_cost_hw) && g2_area(addr)) dma_g2_cpu_access(c, size, 1);
    switch (classify(addr)) {
    case RGN_VRAM:
        vram_pending_check(addr & 0x1FFFFFFFu, size);
        if (size == 4 && !(addr & 3u)) memcpy(g_vram + vram_off(addr & 0x1FFFFFFFu), &val, 4);   /* one word in either path */
        else bytes_write(addr & 0x1FFFFFFFu, val, size, map_vram);
        vram_store_touch(addr & 0x1FFFFFFFu, size);
        return;
    case RGN_ARAM:  bytes_write(addr & 0x1FFFFFFFu, val, size, map_aram); return;
    case RGN_OCRAM: bytes_write(addr, val, size, map_ocram); return;
    case RGN_SQ:    bytes_write(addr, val, size, map_sq); return;
    case RGN_RAM:
        for (int i = 0; i < size; i++)
            c->ram[SH4_RAM_OFF(addr + (uint32_t)i)] = (uint8_t)(val >> (i * 8));
        return;
    default:
        if (dev_write(c, addr, val, size)) return;
        mmio_log(c, addr, size, 1, val);
        regfile_write(addr, val, size);
        return;
    }
}

/* ------------------------------------------------------------------------
 * Store queues.  PREF @Rn with Rn in 0xE0000000-0xE3FFFFFF bursts SQ0
 * (Rn bit 5 = 0) or SQ1 (bit 5 = 1) to external memory.  With the MMU off:
 *   target = (QACRn[4:2] << 26) | (Rn & 0x03FFFFE0)   (sh4rt_sq_target)
 * QACR0 = 0xFF000038, QACR1 = 0xFF00003C.
 * ---------------------------------------------------------------------- */
static uint64_t g_sq_ta_count, g_sq_other_count;
int (*sh4rt_sq_tap)(uint32_t target, const uint8_t *data);   /* shadow.c, see sh4rt.h */

void sh4_sq_flush(sh4_ctx *c, uint32_t addr) {
    int sq = (int)((addr >> 5) & 1u);
    uint32_t qacr = sh4rt_reg_get(sq ? SH4RT_QACR1 : SH4RT_QACR0);
    uint32_t target = sh4rt_sq_target(addr, qacr);
    const uint8_t *buf = g_sq[sq];

    if (SH4_IS_RAM(target)) {
        memcpy(c->ram + SH4_RAM_OFF(target), buf, 32);
        return;
    }
    if (SH4_UNLIKELY(sh4rt_sq_tap != NULL) && sh4rt_sq_tap(target, buf)) return;
    int rgn = classify(target);
    if (rgn == RGN_VRAM) {
        /* a 32-byte burst: one range check and one generation stamp; the
         * 64-bit path is linear, the 32-bit path one word per 8 bytes */
        uint32_t ph = target & 0x1FFFFFFFu;
        vram_pending_check(ph, 32);
        if (!(ph & 0x01000000u)) memcpy(g_vram + vram_off(ph), buf, 32);
        else
            for (uint32_t i = 0; i < 32; i += 4) memcpy(g_vram + vram_off(ph + i), buf + i, 4);
        vram_store_touch(ph, 32);
        return;
    }
    if (rgn == RGN_ARAM) {
        for (uint32_t i = 0; i < 32; i += 4) {
            uint32_t w;
            memcpy(&w, buf + i, 4);
            sh4_mmio_write(c, target + i, w, 4);
        }
        return;
    }
    if ((target & 0x1C000000u) == 0x10000000u) {
        /* TA FIFO: polygon data goes to the TA scanner (dma.c), which only
         * tracks end-of-list interrupts; the direct texture path (0x11/0x13)
         * lands in texture memory (64/32-bit path per SB_LMMODE0/1);
         * YUV is not emulated */
        uint32_t ph = target & 0x1FFFFFFFu;
        if (ph < 0x10800000u) ta_fifo_input(c, buf, 32);
        else if (ph < 0x11000000u) pvr_yuv_input(c, buf, 32);   /* YUV converter (pvr_ta.c) */
        else if ((ph & 0x1D000000u) == 0x11000000u) {
            int lm = sh4rt_reg_get((ph & 0x02000000u) ? 0x005F6888u : 0x005F6884u) & 1;
            uint32_t base = (lm ? 0x05000000u : 0x04000000u) | (ph & 0x00FFFFE0u);
            for (uint32_t i = 0; i < 32; i += 4) {
                uint32_t w;
                memcpy(&w, buf + i, 4);
                sh4_mmio_write(c, base + i, w, 4);
            }
        }
        if (g_sq_ta_count++ < 8)
            fprintf(stderr, "[sq] flush SQ%d -> TA 0x%08X (first word 0x%08X)\n", sq, target,
                    (unsigned)(buf[0] | buf[1] << 8 | buf[2] << 16 | (uint32_t)buf[3] << 24));
        return;
    }
    if (g_sq_other_count++ < 32)
        fprintf(stderr, "[sq] flush SQ%d -> unhandled target 0x%08X (QACR=0x%08X)\n", sq, target,
                qacr);
}

/* ------------------------------------------------------------------------ */
/* texture memory in 64-bit-path order (for the PVR renderer) */
uint8_t *sh4rt_vram(void) { return g_vram; }

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
static int g_ram_watched;   /* RAM allocated with MEM_WRITE_WATCH (ILLBLEED_SHADOW, shadow.c) */

int sh4_mem_init(sh4_ctx *c) {
    c->ram = NULL;
#ifdef _WIN32
    /* the shadow checker finds the pages translated code wrote with
     * GetWriteWatch; zeroed like calloc */
    const char *sh = getenv("ILLBLEED_SHADOW");
    if (sh && *sh && strcmp(sh, "0")) {
        c->ram = (uint8_t *)VirtualAlloc(NULL, RAM_SIZE, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
        g_ram_watched = c->ram != NULL;
    }
#endif
    if (!c->ram) c->ram = (uint8_t *)calloc(1, RAM_SIZE);
    g_vram = (uint8_t *)calloc(1, VRAM_SIZE);
    sh4rt_vram_touch_all();
    g_aram = (uint8_t *)calloc(1, ARAM_SIZE);
    if (!c->ram || !g_vram || !g_aram) {
        fprintf(stderr, "[mem] out of memory\n");
        return -1;
    }
    return 0;
}

void sh4_mem_shutdown(sh4_ctx *c) {
    fprintf(stderr, "[mem] %llu slow-path accesses, %u unique logged, %u registers, "
                    "%llu SQ->TA flushes\n",
            (unsigned long long)g_mmio_total, g_log_unique, g_reg_count,
            (unsigned long long)g_sq_ta_count);
#ifdef _WIN32
    if (g_ram_watched) VirtualFree(c->ram, 0, MEM_RELEASE);
    else
#endif
    free(c->ram);
    c->ram = NULL;
    free(g_vram); g_vram = NULL;
    free(g_aram); g_aram = NULL;
}

/* ---- save states (savestate.c): RAM itself is saved from sh4_ctx ---- */
#include "savestate.h"
void mem_state_io(ss_io *io) {
    pvr_render_sync();   /* a deferred render's picture belongs to the state before this one */
    ss_bytes(io, g_vram, VRAM_SIZE);
    if (ss_loading(io)) sh4rt_vram_touch_all();   /* every texture may have changed */
    ss_bytes(io, g_aram, ARAM_SIZE);
    SS_VAR(io, g_ocram);
    SS_VAR(io, g_sq);
    /* the register file as it is, so lookups and walks see the same layout */
    SS_VAR(io, g_reg_key);
    SS_VAR(io, g_reg_val);
    SS_VAR(io, g_reg_used);
    SS_VAR(io, g_reg_count);
}
