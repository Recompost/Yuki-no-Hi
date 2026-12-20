/* Shadow checking of translated functions against the interpreter during real
 * play.  ILLBLEED_SHADOW (off by default):
 *   ILLBLEED_SHADOW=all|1          check every call of every function
 *   ILLBLEED_SHADOW=<N>            check calls 0, N, 2N, ... of each function
 *   ILLBLEED_SHADOW=0x8C0xxxxx,... check every call of the listed functions only
 *   ILLBLEED_SHADOW_OUT=<file>     report (default shadow_report.txt); a
 *                                  per-function coverage table goes to <file>.cov
 *   ILLBLEED_SHADOW_CASES=<dir>    replay cases of mismatches (default: the
 *                                  report's directory), at most 2 per function
 *   ILLBLEED_SHADOW_BUDGET=<n>     interpreter instructions per check (default 2000000)
 *   ILLBLEED_SHADOW_FAULT=sq       positive control: flips one bit of the first
 *                                  store-queue burst the interpreter records, so
 *                                  that check must be reported as a mismatch
 *
 * Cost when off: none on the fast path.  Generated code polls at function
 * entry with SH4_POLL_ENTRY (sh4.h), which only reaches sh4_poll_entry once
 * c->cycles >= c->next_event, exactly where SH4_POLL called sh4_poll; with
 * the checker off sh4_poll_entry is sh4_poll plus one test.  With it on,
 * sched.c keeps next_event at 0 (sh4rt_poll_mode = 1) so every entry comes
 * here.
 *
 * A check of a call to function F at pc, with context C (after the normal
 * poll, so pending interrupts have been delivered):
 *   1. The interpreter (interp.c compiled a second time below, with hooked
 *      memory and control flow) runs F on a copy of C.  Main-RAM writes go to
 *      RAM directly and are logged as (offset, old value); pages read and
 *      written are recorded.  Callees are interpreted too, so the check
 *      covers F's whole call tree (each translated callee is compared as
 *      part of F's result, not on its own).  The store queues and QACR0/1
 *      are emulated on copies (see "Store queues in the interpreter run"):
 *      a PREF burst to RAM is a logged RAM write, a burst to the TA, the YUV
 *      converter, the direct texture path or texture memory is recorded, not
 *      delivered.  The run is ABANDONED (and nothing is compared) when it
 *      would touch anything else that is not main RAM: an MMIO/VRAM/ARAM
 *      access (so a CH2 DMA start), a call or jump to an HLE function
 *      (config/hle.txt: longjmp and the fiber switches, so fibers and
 *      longjmp are never checked), a call outside RAM (BIOS syscalls, copied
 *      VBR stubs), TRAPA/SLEEP/RTE, an illegal instruction or bad jump,
 *      more than the instruction budget (busy-waits on a variable an
 *      interrupt sets end here: interrupts never run during the interpreter
 *      run), a call depth above 200, or more than 1M non-RAM bursts.
 *   2. The log is undone in reverse order, so RAM is exactly as before; the
 *      host FP mode is restored.
 *   3. F runs for real (the translated code), with events and interrupts
 *      blocked (sh4rt_poll_mode = 2) and no nested checks.  On Windows, RAM
 *      is allocated with MEM_WRITE_WATCH (memory.c) and the pages it writes
 *      are collected with GetWriteWatch.  Its non-RAM store-queue bursts are
 *      delivered as usual and recorded on the way (sh4rt_sq_tap, memory.c).
 *   4. Compared: every context field except the cycle count and the event
 *      deadline (r0-r15, the other bank, T S Q M and the rest of SR, GBR VBR
 *      SSR SPC SGR DBR, MACH MACL PR, FPSCR FPUL, FR and XF, bit for bit),
 *      every page the interpreter wrote (against the page as the interpreter
 *      left it), and on Windows every page the translated code wrote that
 *      the interpreter did not (a store the interpreter never made); the
 *      sequence of non-RAM bursts (target and 32 bytes each, in order), and
 *      SQ0/SQ1 and QACR0/QACR1 as each run left them.
 * Interrupts and events delayed by a check run at the next poll site, so
 * guest timing with the checker on differs a little from a normal run.
 * Calls made while a check is running are not counted on their own, so with
 * ILLBLEED_SHADOW=all the per-function table lists only outermost calls.  A
 * function whose first 16 checks were all abandoned is then sampled only once
 * in 4096 calls.
 *
 * Replay: a mismatch writes shadow_<pc>_<n>.case (context, the pages the
 * interpreter read or wrote as they were before the call, both results);
 * `illbleed.exe --shadow-replay <file>` re-runs that one check outside the
 * game (no devices: the interpreter never touched any, and the translated
 * code's store-queue bursts to devices are recorded but go nowhere; the case
 * holds SQ0/SQ1 and QACR0/1) and prints the differences again.
 */
#include "sh4.h"
#include "sh4rt.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define RAM_SIZE 0x01000000u
#define PAGE_SHIFT 12
#define PAGE 4096u
#define NPAGES (RAM_SIZE >> PAGE_SHIFT)

extern const uint32_t sh4_func_addrs[];
extern const sh4_func sh4_func_ptrs[];
extern const uint32_t sh4_func_count;
extern const uint32_t sh4_hle_addrs[];   /* generated dispatch.c */
extern const uint32_t sh4_hle_count;
extern int sh4rt_poll_mode;              /* sched.c */

/* ------------------------------------------------------------------------
 * Abort reasons
 * ---------------------------------------------------------------------- */
enum { AB_MMIO_READ, AB_MMIO_WRITE, AB_SQ_FULL, AB_HLE, AB_CALL_OUTSIDE, AB_TRAPA, AB_SLEEP, AB_RTE,
       AB_ILLEGAL, AB_BAD_JUMP, AB_BUDGET, AB_LOG_FULL, AB_DEPTH, AB_COUNT };
static const char *const k_abort_name[AB_COUNT] = {
    "mmio-read", "mmio-write", "sq-bursts-full", "hle-call", "call-outside-ram", "trapa", "sleep",
    "rte", "illegal", "bad-jump", "budget", "write-log-full", "depth"};

static jmp_buf g_jb;
static int g_ab_why;
static uint32_t g_ab_addr;
static int64_t g_budget;
static int g_depth;

static void shd_abort(int why, uint32_t a) {
    g_ab_why = why;
    g_ab_addr = a;
    longjmp(g_jb, 1);
}

/* ------------------------------------------------------------------------
 * Write log and page sets
 * ---------------------------------------------------------------------- */
typedef struct { uint32_t off, old; uint8_t size; } wlog;
static wlog *g_wlog;
static size_t g_nlog, g_caplog;
#define LOG_MAX (16u << 20)

static uint8_t g_pread[NPAGES], g_pwrite[NPAGES];
static uint32_t g_touched[NPAGES];   /* pages read or written, first-touch order */
static uint32_t g_ntouched;
static uint32_t g_written[NPAGES];
static uint32_t g_nwritten;

static inline void touch_read(uint32_t off) {
    uint32_t p = off >> PAGE_SHIFT;
    if (!g_pread[p]) {
        g_pread[p] = 1;
        if (!g_pwrite[p]) g_touched[g_ntouched++] = p;
    }
}
static inline void touch_write(uint32_t off) {
    uint32_t p = off >> PAGE_SHIFT;
    if (!g_pwrite[p]) {
        g_pwrite[p] = 1;
        g_written[g_nwritten++] = p;
        if (!g_pread[p]) g_touched[g_ntouched++] = p;
    }
}

static void log_write(sh4_ctx *c, uint32_t off, int size) {
    if (g_nlog == g_caplog) {
        size_t nc = g_caplog ? g_caplog * 2 : 65536;
        if (nc > LOG_MAX) shd_abort(AB_LOG_FULL, off);
        wlog *n = (wlog *)realloc(g_wlog, nc * sizeof *n);
        if (!n) shd_abort(AB_LOG_FULL, off);
        g_wlog = n;
        g_caplog = nc;
    }
    wlog *e = &g_wlog[g_nlog++];
    e->off = off;
    e->size = (uint8_t)size;
    e->old = 0;
    memcpy(&e->old, c->ram + off, (size_t)size);
    touch_write(off);
    touch_write(off + (uint32_t)size - 1);
}

static void undo_log(uint8_t *ram) {
    while (g_nlog) {
        const wlog *e = &g_wlog[--g_nlog];
        memcpy(ram + e->off, &e->old, e->size);
    }
}

static void clear_pages(void) {
    for (uint32_t i = 0; i < g_ntouched; i++) g_pread[g_touched[i]] = g_pwrite[g_touched[i]] = 0;
    g_ntouched = g_nwritten = 0;
}

/* ------------------------------------------------------------------------
 * Store queues in the interpreter run
 *
 * The interpreter gets its own copy of SQ0/SQ1 and QACR0/QACR1 (taken from
 * the real ones before the call): its stores there go to the copies, a PREF
 * burst to main RAM becomes eight logged RAM writes, and a burst anywhere
 * else (TA FIFO, YUV converter, direct texture path, texture memory, ...) is
 * recorded as (target, 32 bytes) instead of being delivered.  The real run
 * records its own non-RAM bursts through sh4rt_sq_tap (memory.c) while it
 * delivers them.  Compared afterwards: the two burst sequences, SQ0/SQ1 and
 * QACR0/QACR1 as each run left them (RAM bursts are compared as RAM).
 * ---------------------------------------------------------------------- */
#define BURST_BYTES 36u              /* target, then the 32 bytes */
#define BURST_MAX (1u << 20)         /* per run (36 MiB) */
typedef struct { uint8_t *b; uint32_t n, cap; uint32_t total; } burst_log;
static burst_log g_ib, g_rb;         /* interpreter run, real run */
static uint8_t g_isq[2][32];         /* the interpreter's SQ0, SQ1 */
static uint32_t g_iqacr[2];          /* and QACR0, QACR1 */
static uint32_t g_iram_bursts;       /* the interpreter's bursts to RAM */
static int g_isq_used;               /* the interpreter touched SQ or QACR */
static int g_tap_consume;            /* replay: the real run's bursts go nowhere */

/* 0 = full */
static int burst_push(burst_log *l, uint32_t target, const uint8_t *data) {
    l->total++;
    if (l->n >= BURST_MAX) return 0;
    if (l->n == l->cap) {
        uint32_t nc = l->cap ? l->cap * 2 : 4096;
        uint8_t *nb = (uint8_t *)realloc(l->b, (size_t)nc * BURST_BYTES);
        if (!nb) return 0;
        l->b = nb;
        l->cap = nc;
    }
    uint8_t *e = l->b + (size_t)l->n++ * BURST_BYTES;
    memcpy(e, &target, 4);
    memcpy(e + 4, data, 32);
    return 1;
}
static int real_tap(uint32_t target, const uint8_t *data) {
    burst_push(&g_rb, target, data);
    return g_tap_consume;
}

/* QACR0/QACR1 (also through the area-7 mirror, as the register file keys
 * them): the word index, or -1 */
static int qacr_index(uint32_t a) {
    uint32_t k = a;
    if (a < 0xE0000000u) {
        uint32_t ph = a & 0x1FFFFFFFu;
        if (ph < 0x1C000000u) return -1;
        k = ph | 0xE0000000u;
    }
    return (k & ~7u) == SH4RT_QACR0 ? (int)((k >> 2) & 1u) : -1;
}
#define IS_SQ_AREA(a) (((a) & 0xFC000000u) == 0xE0000000u)
/* a load or store that is not main RAM: SQ and QACR are served from the
 * copies (byte by byte, as memory.c's map_sq and register file do: an
 * access that runs past a queue's 32 bytes continues in the other one),
 * anything else abandons the run */
static uint32_t shd_io_read(uint32_t a, int size) {
    uint32_t v = 0;
    int q = qacr_index(a);
    if (IS_SQ_AREA(a)) {
        for (int i = 0; i < size; i++) {
            uint32_t b = a + (uint32_t)i;
            v |= (uint32_t)g_isq[(b >> 5) & 1u][b & 31u] << (i * 8);
        }
    } else if (q >= 0) {
        uint32_t sh = (a & 3u) * 8;
        v = (g_iqacr[q] >> sh) & (size >= 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u));
    } else shd_abort(AB_MMIO_READ, a);
    g_isq_used = 1;
    return v;
}
static void shd_io_write(uint32_t a, uint32_t v, int size) {
    int q = qacr_index(a);
    if (IS_SQ_AREA(a)) {
        for (int i = 0; i < size; i++) {
            uint32_t b = a + (uint32_t)i;
            g_isq[(b >> 5) & 1u][b & 31u] = (uint8_t)(v >> (i * 8));
        }
    } else if (q >= 0) {
        uint32_t sh = (a & 3u) * 8, m = (size >= 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u)) << sh;
        g_iqacr[q] = (g_iqacr[q] & ~m) | ((v << sh) & m);
    } else shd_abort(AB_MMIO_WRITE, a);
    g_isq_used = 1;
}

/* ------------------------------------------------------------------------
 * Hooked memory and control flow for the shadow interpreter
 * ---------------------------------------------------------------------- */
static inline uint32_t ram_off(uint32_t a, int size, int wr) {
    uint32_t off = SH4_RAM_OFF(a);
    if (off + (uint32_t)size > RAM_SIZE) shd_abort(wr ? AB_MMIO_WRITE : AB_MMIO_READ, a);   /* wraps */
    return off;
}
static uint32_t shd_read8(sh4_ctx *c, uint32_t a) {
    if (!SH4_IS_RAM(a)) return shd_io_read(a, 1);
    uint32_t o = ram_off(a, 1, 0);
    touch_read(o);
    return c->ram[o];
}
static uint32_t shd_read16(sh4_ctx *c, uint32_t a) {
    if (!SH4_IS_RAM(a)) return shd_io_read(a, 2);
    uint32_t o = ram_off(a, 2, 0);
    uint16_t v;
    touch_read(o); touch_read(o + 1);
    memcpy(&v, c->ram + o, 2);
    return v;
}
static uint32_t shd_read32(sh4_ctx *c, uint32_t a) {
    if (!SH4_IS_RAM(a)) return shd_io_read(a, 4);
    uint32_t o = ram_off(a, 4, 0);
    uint32_t v;
    touch_read(o); touch_read(o + 3);
    memcpy(&v, c->ram + o, 4);
    return v;
}
static void shd_write8(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (!SH4_IS_RAM(a)) { shd_io_write(a, v & 0xFFu, 1); return; }
    uint32_t o = ram_off(a, 1, 1);
    log_write(c, o, 1);
    c->ram[o] = (uint8_t)v;
}
static void shd_write16(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (!SH4_IS_RAM(a)) { shd_io_write(a, v & 0xFFFFu, 2); return; }
    uint32_t o = ram_off(a, 2, 1);
    uint16_t x = (uint16_t)v;
    log_write(c, o, 2);
    memcpy(c->ram + o, &x, 2);
}
static void shd_write32(sh4_ctx *c, uint32_t a, uint32_t v) {
    if (!SH4_IS_RAM(a)) { shd_io_write(a, v, 4); return; }
    uint32_t o = ram_off(a, 4, 1);
    log_write(c, o, 4);
    memcpy(c->ram + o, &v, 4);
}
/* PREF: as sh4_sq_flush, on the interpreter's copies */
static void shd_pref(sh4_ctx *c, uint32_t a) {
    if (!IS_SQ_AREA(a)) return;
    int sq = (int)((a >> 5) & 1u);
    uint32_t target = sh4rt_sq_target(a, g_iqacr[sq]);
    g_isq_used = 1;
    if (SH4_IS_RAM(target)) {
        uint8_t buf[32];
        memcpy(buf, g_isq[sq], 32);
        for (uint32_t i = 0; i < 32; i += 4) {
            uint32_t w;
            memcpy(&w, buf + i, 4);
            shd_write32(c, target + i, w);
        }
        g_iram_bursts++;
        return;
    }
    if (!burst_push(&g_ib, target, g_isq[sq])) shd_abort(AB_SQ_FULL, a);
}
/* MAC.L/MAC.W read memory inside helpers.c: run them only on RAM operands
 * (marked as read) */
static void shd_mac_l(sh4_ctx *c, int n, int m) {
    shd_read32(c, c->r[n]);
    shd_read32(c, c->r[m] + (n == m ? 4u : 0u));
    sh4_mac_l(c, n, m);
}
static void shd_mac_w(sh4_ctx *c, int n, int m) {
    shd_read16(c, c->r[n]);
    shd_read16(c, c->r[m] + (n == m ? 2u : 0u));
    sh4_mac_w(c, n, m);
}
static inline void shd_tick(uint32_t n) {
    g_budget -= (int64_t)n;
    if (g_budget < 0) shd_abort(AB_BUDGET, 0);
}

static int is_hle(uint32_t a) {
    for (uint32_t i = 0; i < sh4_hle_count; i++)
        if (sh4_hle_addrs[i] == a) return 1;
    return 0;
}

void shd_interp_run(sh4_ctx *c, uint32_t pc);
int shd_interp_can_run(uint32_t target);

/* the interpreter asks sh4_lookup before every call and JMP/BRAF: never a
 * translated function here (everything is interpreted), and an HLE entry
 * abandons the run (a JMP to it would otherwise interpret the guest code the
 * HLE replaces, e.g. mwMngDelayedSwitchToMain's tail jump to
 * syFbrDelayedSwitchToFiber) */
static sh4_func shd_lookup(uint32_t t) {
    uint32_t canon = SH4_IS_RAM(t) ? (0x8C000000u | SH4_RAM_OFF(t)) : t;
    if (is_hle(canon)) shd_abort(AB_HLE, t);
    return NULL;
}

/* every call target is interpreted */
static void shd_call(sh4_ctx *c, uint32_t t) {
    uint32_t canon = SH4_IS_RAM(t) ? (0x8C000000u | SH4_RAM_OFF(t)) : t;
    if (is_hle(canon)) shd_abort(AB_HLE, t);
    if (!shd_interp_can_run(t)) shd_abort(AB_CALL_OUTSIDE, t);
    if (g_depth >= 200) shd_abort(AB_DEPTH, t);
    g_depth++;
    shd_interp_run(c, t);
    g_depth--;
}

/* interp.c, second copy: the same instruction semantics, with the hooks */
#undef SH4_POLL
#undef SH4_TICK
#define SH4_POLL(c) ((void)0)
#define SH4_TICK(c, n) shd_tick((uint32_t)(n))
#define sh4_read8(c, a) shd_read8((c), (a))
#define sh4_read16(c, a) shd_read16((c), (a))
#define sh4_read32(c, a) shd_read32((c), (a))
#define sh4_write8(c, a, v) shd_write8((c), (a), (v))
#define sh4_write16(c, a, v) shd_write16((c), (a), (v))
#define sh4_write32(c, a, v) shd_write32((c), (a), (v))
#define sh4_pref(c, a) shd_pref((c), (a))
#define sh4_mac_l(c, n, m) shd_mac_l((c), (n), (m))
#define sh4_mac_w(c, n, m) shd_mac_w((c), (n), (m))
#define sh4_trapa(c, i, pc) shd_abort(AB_TRAPA, (pc))
#define sh4_sleep(c, pc) shd_abort(AB_SLEEP, (pc))
#define sh4_rte(c, pc) shd_abort(AB_RTE, (pc))
#define sh4_illegal(c, pc) shd_abort(AB_ILLEGAL, (pc))
#define sh4_bad_jump(c, pc, t) shd_abort(AB_BAD_JUMP, (t))
#define sh4_lookup(a) shd_lookup(a)
#define sh4_call(c, t) shd_call((c), (t))
#define sh4_interp_run shd_interp_run
#define sh4_interp_enabled shd_interp_enabled
#define sh4_interp_can_run shd_interp_can_run
#define sh4_interp_fallback shd_interp_fallback
#define sh4_interp_stats shd_interp_stats
#define sh4_interp_decode shd_interp_decode
#define sh4_interp_init shd_interp_init
#define sh4_interp_log_path shd_interp_log_path
#define summary_at_exit shd_summary_at_exit
/* and its static functions: no two functions of the linked game may share a
 * name (ld.lld 23's call-graph sort keys its order by symbol name, so twins
 * land wherever a heap address decides: a different exe on every link) */
#define field shd_field
#define build_decoder shd_build_decoder
#define exec_op shd_exec_op
#define exec_slot shd_exec_slot
#define do_call shd_do_call
#define seen_insert shd_seen_insert
#define open_log shd_open_log
#define note_entry shd_note_entry
#include "interp.c"
#undef field
#undef build_decoder
#undef exec_op
#undef exec_slot
#undef do_call
#undef seen_insert
#undef open_log
#undef note_entry
#undef sh4_read8
#undef sh4_read16
#undef sh4_read32
#undef sh4_write8
#undef sh4_write16
#undef sh4_write32
#undef sh4_mac_l
#undef sh4_mac_w
#undef sh4_lookup
#undef sh4_call
#undef sh4_rte
#undef sh4_illegal

/* ------------------------------------------------------------------------
 * Configuration and statistics
 * ---------------------------------------------------------------------- */
static int g_state;            /* 0 = not initialised, 1 = on, -1 = off */
static int g_busy;             /* a check is running */
static uint32_t g_every = 1;   /* rate mode */
static uint32_t *g_list;       /* list mode */
static int g_nlist;
static int64_t g_budget_max = 2000000;
static FILE *g_rep;
static char g_rep_path[1024], g_case_dir[1024];
static uint8_t *g_exp;         /* expected pages (as the interpreter left them) */
static uint8_t *g_pre;         /* pages the interpreter wrote, before the call */
static uint32_t g_exp_cap;
static int g_watch;            /* RAM is write-watched */

static int g_fault_sq;         /* ILLBLEED_SHADOW_FAULT=sq: positive control, pending */

typedef struct { uint32_t calls, checked, ok, mismatched, aborted, cases, last_ab_addr; uint32_t ab[AB_COUNT]; } fstat;
static fstat *g_fs;
static uint64_t g_checks, g_ok, g_mism, g_ab[AB_COUNT];
/* store queues, over compared checks */
enum { BT_TA, BT_YUV, BT_TEX, BT_VRAM, BT_OTHER, BT_COUNT };
static const char *const k_burst_name[BT_COUNT] = {"TA", "YUV", "direct texture", "texture memory", "other"};
static uint64_t g_sq_checks, g_sq_mism, g_sq_ram, g_sq_dev[BT_COUNT];

static int burst_type(uint32_t target) {
    uint32_t ph = target & 0x1FFFFFFFu;
    if (ph >= 0x10000000u && ph < 0x10800000u) return BT_TA;
    if (ph >= 0x10800000u && ph < 0x11000000u) return BT_YUV;
    if ((ph & 0x1D000000u) == 0x11000000u) return BT_TEX;
    if ((ph >> 26) == 1u) return BT_VRAM;
    return BT_OTHER;
}

static int func_index(uint32_t pc) {
    uint32_t lo = 0, hi = sh4_func_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (sh4_func_addrs[mid] == pc) return (int)mid;
        if (sh4_func_addrs[mid] < pc) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

static void shd_summary(void);

static void shd_init(sh4_ctx *c) {
    const char *e = getenv("ILLBLEED_SHADOW");
    if (!e || !*e || !strcmp(e, "0")) { g_state = -1; return; }
    if (!strcmp(e, "all")) g_every = 1;
    else if (strchr(e, 'x') || strchr(e, 'X') || strchr(e, ',')) {
        g_list = (uint32_t *)calloc(strlen(e) + 1, sizeof *g_list);
        for (const char *s = e; *s;) {
            char *end;
            unsigned long v = strtoul(s, &end, 16);
            if (end == s) break;
            g_list[g_nlist++] = (uint32_t)v;
            s = *end == ',' ? end + 1 : end;
        }
    } else g_every = (uint32_t)(atoi(e) > 0 ? atoi(e) : 1);
    const char *b = getenv("ILLBLEED_SHADOW_BUDGET");
    if (b && atoll(b) > 0) g_budget_max = atoll(b);
    const char *fl = getenv("ILLBLEED_SHADOW_FAULT");
    g_fault_sq = fl && !strcmp(fl, "sq");
    const char *o = getenv("ILLBLEED_SHADOW_OUT");
    snprintf(g_rep_path, sizeof g_rep_path, "%s", o && *o ? o : "shadow_report.txt");
    const char *cd = getenv("ILLBLEED_SHADOW_CASES");
    if (cd && *cd) snprintf(g_case_dir, sizeof g_case_dir, "%s", cd);
    else {
        snprintf(g_case_dir, sizeof g_case_dir, "%s", g_rep_path);
        char *sl = strrchr(g_case_dir, '/'), *bs = strrchr(g_case_dir, '\\');
        if (bs && (!sl || bs > sl)) sl = bs;
        if (sl) *sl = 0;
        else strcpy(g_case_dir, ".");
    }
    g_rep = fopen(g_rep_path, "w");
    g_fs = (fstat *)calloc(sh4_func_count ? sh4_func_count : 1, sizeof *g_fs);
    g_exp_cap = 256;
    g_exp = (uint8_t *)malloc((size_t)g_exp_cap * PAGE);
    g_pre = (uint8_t *)malloc((size_t)g_exp_cap * PAGE);
    if (!g_rep || !g_fs || !g_exp || !g_pre) {
        fprintf(stderr, "[shadow] cannot write %s; off\n", g_rep_path);
        g_state = -1;
        return;
    }
#ifdef _WIN32
    {
        ULONG_PTR n = 1;
        DWORD gran;
        void *addr[1];
        g_watch = GetWriteWatch(0, c->ram, RAM_SIZE, addr, &n, &gran) == 0;
    }
#endif
    fprintf(g_rep, "# ILLBLEED_SHADOW=%s budget=%lld write-watch=%s%s\n", e, (long long)g_budget_max,
            g_watch ? "on" : "off (stores outside the interpreter's write set are not detected)",
            g_fault_sq ? " fault=sq (positive control: one bit of the first store-queue burst is flipped)" : "");
    fflush(g_rep);
    fprintf(stderr, "[shadow] checking translated functions against the interpreter (%s), report %s, "
                    "write watch %s\n", e, g_rep_path, g_watch ? "on" : "off");
    g_state = 1;
    sh4rt_poll_mode = 1;
    c->next_event = 0;
    atexit(shd_summary);
}

static int want(int idx, uint32_t pc) {
    fstat *f = &g_fs[idx];
    uint32_t k = f->calls++;
    if (g_nlist) {
        for (int i = 0; i < g_nlist; i++)
            if (g_list[i] == pc) return 1;
        return 0;
    }
    /* functions whose checks are always abandoned: back off to 1 call in 4096 */
    if (f->aborted >= 16 && !f->ok) return k % 4096u == 0;
    return k % g_every == 0;
}

/* ------------------------------------------------------------------------
 * The check
 * ---------------------------------------------------------------------- */
#define NREG 77
static const char *reg_name(int i, char *buf) {
    static const char *const sys[] = {"t", "s", "q", "m", "sr_rest", "gbr", "vbr", "ssr", "spc", "sgr", "dbr",
                                      "mach", "macl", "pr", "fpscr", "fpul"};
    if (i < 16) sprintf(buf, "r%d", i);
    else if (i < 24) sprintf(buf, "rb%d", i - 16);
    else if (i < 40) return sys[i - 24];
    else if (i < 56) sprintf(buf, "fr%d", i - 40);
    else if (i < 72) sprintf(buf, "xf%d", i - 56);
    else return "?";
    return buf;
}
static int ctx_get(const sh4_ctx *c, uint32_t *w) {
    int k = 0;
    for (int i = 0; i < 16; i++) w[k++] = c->r[i];
    for (int i = 0; i < 8; i++) w[k++] = c->rbank[i];
    w[k++] = c->t; w[k++] = c->s; w[k++] = c->q; w[k++] = c->m; w[k++] = c->sr_rest;
    w[k++] = c->gbr; w[k++] = c->vbr; w[k++] = c->ssr; w[k++] = c->spc; w[k++] = c->sgr; w[k++] = c->dbr;
    w[k++] = c->mach; w[k++] = c->macl; w[k++] = c->pr; w[k++] = c->fpscr; w[k++] = c->fpul;
    for (int i = 0; i < 16; i++) w[k++] = c->fr[i].u;
    for (int i = 0; i < 16; i++) w[k++] = c->xf[i].u;
    return k;   /* 72 */
}
static void ctx_set(sh4_ctx *c, const uint32_t *w) {
    int k = 0;
    for (int i = 0; i < 16; i++) c->r[i] = w[k++];
    for (int i = 0; i < 8; i++) c->rbank[i] = w[k++];
    c->t = w[k++]; c->s = w[k++]; c->q = w[k++]; c->m = w[k++]; c->sr_rest = w[k++];
    c->gbr = w[k++]; c->vbr = w[k++]; c->ssr = w[k++]; c->spc = w[k++]; c->sgr = w[k++]; c->dbr = w[k++];
    c->mach = w[k++]; c->macl = w[k++]; c->pr = w[k++]; c->fpscr = w[k++]; c->fpul = w[k++];
    for (int i = 0; i < 16; i++) c->fr[i].u = w[k++];
    for (int i = 0; i < 16; i++) c->xf[i].u = w[k++];
}

typedef struct {
    int aborted, why;
    uint32_t why_addr;
    uint32_t in[72], interp[72], real[72];
    int nreg_diff;
    uint32_t mem_diff_bytes, extra_pages;
    uint64_t insns;
    /* store queues: SQ0/SQ1 bytes and QACR0/QACR1 before the call, as the
     * interpreter left them and as the translated code left them */
    uint8_t sq_in[64], sq_interp[64], sq_real[64];
    uint32_t qacr_in[2], qacr_interp[2], qacr_real[2];
    int sq_used;                    /* the interpreter used SQ/QACR, or either run burst */
    int nsq_diff;                   /* SQ words and QACRs that differ */
    uint32_t bursts_i, bursts_r;    /* non-RAM bursts, interpreter / translated */
    uint32_t ram_bursts;            /* the interpreter's bursts to RAM */
    int64_t burst_diff;             /* first differing non-RAM burst, -1 = none */
    int fault;                      /* the positive control was injected here */
} check_result;

/* the bursts both runs made are in g_ib / g_rb until the next check */
static void describe_bursts(FILE *out, const check_result *r) {
    if (r->fault) fprintf(out, "  (positive control ILLBLEED_SHADOW_FAULT=sq: one bit of the interpreter's first burst was flipped)\n");
    for (int i = 0; i < 16; i++) {
        uint32_t a, b, in;
        memcpy(&a, r->sq_interp + i * 4, 4); memcpy(&b, r->sq_real + i * 4, 4); memcpy(&in, r->sq_in + i * 4, 4);
        if (a != b) fprintf(out, "  sq%d[+0x%02X] interp %08X  translated %08X  (input %08X)\n", i / 8, (i % 8) * 4, a, b, in);
    }
    for (int i = 0; i < 2; i++)
        if (r->qacr_interp[i] != r->qacr_real[i])
            fprintf(out, "  qacr%d    interp %08X  translated %08X  (input %08X)\n", i, r->qacr_interp[i], r->qacr_real[i],
                    r->qacr_in[i]);
    if (r->burst_diff < 0) return;
    fprintf(out, "  store-queue bursts to devices: interp %u, translated %u; first difference at burst %lld\n", r->bursts_i,
            r->bursts_r, (long long)r->burst_diff);
    const burst_log *logs[2] = {&g_ib, &g_rb};
    for (int k = 0; k < 2; k++) {
        const burst_log *l = logs[k];
        fprintf(out, "    %-10s ", k ? "translated" : "interp");
        if ((uint64_t)r->burst_diff >= l->n) { fprintf(out, "(none)\n"); continue; }
        const uint8_t *e = l->b + (size_t)r->burst_diff * BURST_BYTES;
        uint32_t w[9];
        memcpy(w, e, BURST_BYTES);
        fprintf(out, "-> %08X (%s):", w[0], k_burst_name[burst_type(w[0])]);
        for (int i = 1; i < 9; i++) fprintf(out, " %08X", w[i]);
        fprintf(out, "\n");
    }
}

static void grow_pages(uint32_t n) {
    if (n <= g_exp_cap) return;
    while (g_exp_cap < n) g_exp_cap *= 2;
    g_exp = (uint8_t *)realloc(g_exp, (size_t)g_exp_cap * PAGE);
    g_pre = (uint8_t *)realloc(g_pre, (size_t)g_exp_cap * PAGE);
    if (!g_exp || !g_pre) { fprintf(stderr, "[shadow] out of memory\n"); abort(); }
}

/* report text for a mismatch (out may be NULL) */
static void sh_describe(FILE *out, sh4_ctx *c, uint32_t pc, const check_result *r, const uint32_t *extra, uint32_t nextra) {
    char nb[16];
    fprintf(out, "MISMATCH sub_%08X: %d register(s), %u byte(s) of memory, %u page(s) written only by the "
                 "translated code, %d store-queue/QACR word(s), store-queue bursts %s\n", pc, r->nreg_diff,
            r->mem_diff_bytes, r->extra_pages, r->nsq_diff, r->burst_diff >= 0 ? "DIFFERENT" : "equal");
    fprintf(out, "  input:");
    for (int i = 0; i < 72; i++) {
        if (i == 24 || i == 40 || i == 56) fprintf(out, "\n        ");
        fprintf(out, " %s=%08X", reg_name(i, nb), r->in[i]);
    }
    fprintf(out, "\n");
    for (int i = 0; i < 72; i++)
        if (r->interp[i] != r->real[i])
            fprintf(out, "  reg %-7s interp %08X  translated %08X  (input %08X)\n", reg_name(i, nb), r->interp[i],
                    r->real[i], r->in[i]);
    unsigned shown = 0;
    for (uint32_t k = 0; k < g_nwritten && shown < 32; k++) {
        uint32_t p = g_written[k];
        const uint8_t *e = g_exp + (size_t)k * PAGE, *a = c->ram + ((size_t)p << PAGE_SHIFT);
        const uint8_t *pre = g_pre + (size_t)k * PAGE;
        for (uint32_t i = 0; i < PAGE && shown < 32; i++) {
            if (e[i] == a[i]) continue;
            uint32_t j = i;
            while (j < PAGE && j < i + 16 && e[j] != a[j]) j++;
            fprintf(out, "  mem 0x%08X+%u: interp", 0x8C000000u | (p << PAGE_SHIFT) | i, j - i);
            for (uint32_t q = i; q < j; q++) fprintf(out, " %02X", e[q]);
            fprintf(out, "  translated");
            for (uint32_t q = i; q < j; q++) fprintf(out, " %02X", a[q]);
            fprintf(out, "  before");
            for (uint32_t q = i; q < j; q++) fprintf(out, " %02X", pre[q]);
            fprintf(out, "\n");
            shown++;
            i = j - 1;
        }
    }
    for (uint32_t k = 0; k < nextra && k < 16; k++)
        fprintf(out, "  page 0x%08X written by the translated code only\n", 0x8C000000u | (extra[k] << PAGE_SHIFT));
    describe_bursts(out, r);
}

static void write_case(sh4_ctx *c, uint32_t pc, uint32_t n, const check_result *r, const uint32_t *extra, uint32_t nextra) {
    char path[1200];
    snprintf(path, sizeof path, "%s/shadow_%08X_%u.case", g_case_dir, pc, n);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(g_rep, "  (cannot write %s)\n", path); return; }
    /* "SHDC" v2, pc, 72 words in/interp/real, SQ0/SQ1 (64 bytes) and QACR0/1
     * before the call, npages, (page, 4096 bytes before the call); v1 has no
     * store queues */
    uint32_t hdr[3] = {0x43444853u, 2, pc};
    fwrite(hdr, 4, 3, f);
    fwrite(r->in, 4, 72, f);
    fwrite(r->interp, 4, 72, f);
    fwrite(r->real, 4, 72, f);
    fwrite(r->sq_in, 1, 64, f);
    fwrite(r->qacr_in, 4, 2, f);
    uint32_t np = 0;
    long at = ftell(f);
    fwrite(&np, 4, 1, f);
    for (uint32_t k = 0; k < g_ntouched; k++) {
        uint32_t p = g_touched[k];
        const uint8_t *src = NULL;
        for (uint32_t w = 0; w < g_nwritten; w++)
            if (g_written[w] == p) { src = g_pre + (size_t)w * PAGE; break; }
        if (!src) {   /* read only: unchanged unless the translated code wrote it */
            int lost = 0;
            for (uint32_t x = 0; x < nextra; x++) lost |= extra[x] == p;
            if (lost) continue;
            src = c->ram + ((size_t)p << PAGE_SHIFT);
        }
        fwrite(&p, 4, 1, f);
        fwrite(src, 1, PAGE, f);
        np++;
    }
    fseek(f, at, SEEK_SET);
    fwrite(&np, 4, 1, f);
    fclose(f);
    fprintf(g_rep, "  case: %s (replay: illbleed.exe --shadow-replay <file>)\n", path);
}

/* Runs the check of f at pc on c (which is left as the translated code left
 * it).  Returns 1 if f ran (checked: matched or not), 0 if the interpreter
 * run was abandoned (c and RAM are unchanged; the caller runs f normally). */
static int sh_check(sh4_ctx *c, uint32_t pc, sh4_func f, check_result *r) {
    memset(r, 0, sizeof *r);
    r->burst_diff = -1;
    ctx_get(c, r->in);
    memcpy(r->sq_in, sh4_sq_mem, 64);
    r->qacr_in[0] = sh4rt_reg_get(SH4RT_QACR0);
    r->qacr_in[1] = sh4rt_reg_get(SH4RT_QACR1);
    memcpy(g_isq, r->sq_in, 64);
    memcpy(g_iqacr, r->qacr_in, sizeof g_iqacr);
    g_ib.n = g_ib.total = g_rb.n = g_rb.total = 0;
    g_iram_bursts = 0;
    g_isq_used = 0;
    clear_pages();
    g_nlog = 0;
    g_depth = 0;
    g_budget = g_budget_max;
    sh4_ctx s = *c;
    if (setjmp(g_jb)) {
        undo_log(c->ram);
        sh4rt_fp_resync(c);
        r->aborted = 1;
        r->why = g_ab_why;
        r->why_addr = g_ab_addr;
        return 0;
    }
    shd_interp_run(&s, pc);
    r->insns = (uint64_t)(g_budget_max - g_budget);
    ctx_get(&s, r->interp);
    memcpy(r->sq_interp, g_isq, 64);
    memcpy(r->qacr_interp, g_iqacr, sizeof g_iqacr);
    r->ram_bursts = g_iram_bursts;
    if (g_fault_sq && g_ib.n) {   /* positive control: data byte 0 of the first burst */
        g_ib.b[4] ^= 1u;
        g_fault_sq = 0;
        r->fault = 1;
    }
    /* expected pages = as the interpreter left them; then undo */
    grow_pages(g_nwritten);
    for (uint32_t k = 0; k < g_nwritten; k++)
        memcpy(g_exp + (size_t)k * PAGE, c->ram + ((size_t)g_written[k] << PAGE_SHIFT), PAGE);
    undo_log(c->ram);
    for (uint32_t k = 0; k < g_nwritten; k++)
        memcpy(g_pre + (size_t)k * PAGE, c->ram + ((size_t)g_written[k] << PAGE_SHIFT), PAGE);
    sh4rt_fp_resync(c);
#ifdef _WIN32
    if (g_watch) ResetWriteWatch(c->ram, RAM_SIZE);
#endif
    /* the real run: no events, interrupts or nested checks */
    int mode = sh4rt_poll_mode;
    sh4rt_poll_mode = 2;
    c->next_event = UINT64_MAX;
    sh4rt_sq_tap = real_tap;
    f(c);
    sh4rt_sq_tap = NULL;
    sh4rt_poll_mode = mode;
    c->next_event = 0;
    ctx_get(c, r->real);
    for (int i = 0; i < 72; i++) r->nreg_diff += r->interp[i] != r->real[i];
    /* store queues */
    memcpy(r->sq_real, sh4_sq_mem, 64);
    r->qacr_real[0] = sh4rt_reg_get(SH4RT_QACR0);
    r->qacr_real[1] = sh4rt_reg_get(SH4RT_QACR1);
    for (int i = 0; i < 64; i += 4) r->nsq_diff += memcmp(r->sq_interp + i, r->sq_real + i, 4) != 0;
    for (int i = 0; i < 2; i++) r->nsq_diff += r->qacr_interp[i] != r->qacr_real[i];
    r->bursts_i = g_ib.total;
    r->bursts_r = g_rb.total;
    uint32_t nb = g_ib.n < g_rb.n ? g_ib.n : g_rb.n;
    for (uint32_t i = 0; i < nb; i++)
        if (memcmp(g_ib.b + (size_t)i * BURST_BYTES, g_rb.b + (size_t)i * BURST_BYTES, BURST_BYTES)) {
            r->burst_diff = i;
            break;
        }
    if (r->burst_diff < 0 && g_ib.total != g_rb.total) r->burst_diff = nb;
    r->sq_used = g_isq_used || g_ib.total || g_rb.total || r->nsq_diff;
    for (uint32_t k = 0; k < g_nwritten; k++) {
        const uint8_t *e = g_exp + (size_t)k * PAGE, *a = c->ram + ((size_t)g_written[k] << PAGE_SHIFT);
        if (memcmp(e, a, PAGE))
            for (uint32_t i = 0; i < PAGE; i++) r->mem_diff_bytes += e[i] != a[i];
    }
    return 1;
}

/* pages the translated code wrote that the interpreter did not */
static uint32_t extra_pages(sh4_ctx *c, uint32_t *out, uint32_t cap) {
#ifdef _WIN32
    if (!g_watch) return 0;
    static void *addr[NPAGES];
    ULONG_PTR n = NPAGES;
    DWORD gran;
    if (GetWriteWatch(0, c->ram, RAM_SIZE, addr, &n, &gran) != 0) return 0;
    uint32_t m = 0;
    for (ULONG_PTR i = 0; i < n; i++) {
        uint32_t p = (uint32_t)(((uint8_t *)addr[i] - c->ram) >> PAGE_SHIFT);
        if (p < NPAGES && !g_pwrite[p] && m < cap) out[m++] = p;
    }
    return m;
#else
    (void)c; (void)out; (void)cap;
    return 0;
#endif
}

int sh4_poll_entry(sh4_ctx *c, uint32_t pc, sh4_func self) {
    sh4_poll(c);
    if (g_state <= 0) {
        if (g_state < 0) return 0;
        shd_init(c);
        if (g_state < 0) return 0;
    }
    if (g_busy) return 0;
    int idx = func_index(pc);
    if (idx < 0 || !want(idx, pc)) return 0;
    fstat *fs = &g_fs[idx];
    g_busy = 1;
    static check_result r;
    static uint32_t extra[NPAGES];
    int ran = sh_check(c, pc, self, &r);
    g_checks++;
    fs->checked++;
    if (!ran) {
        fs->aborted++;
        fs->ab[r.why]++;
        fs->last_ab_addr = r.why_addr;
        g_ab[r.why]++;
        clear_pages();
        g_busy = 0;
        return 0;
    }
    uint32_t nextra = extra_pages(c, extra, NPAGES);
    r.extra_pages = nextra;
    int sq_bad = r.nsq_diff || r.burst_diff >= 0;
    if (r.sq_used) {
        g_sq_checks++;
        g_sq_mism += sq_bad;
        g_sq_ram += r.ram_bursts;
        for (uint32_t i = 0; i < g_ib.n; i++) {
            uint32_t t;
            memcpy(&t, g_ib.b + (size_t)i * BURST_BYTES, 4);
            g_sq_dev[burst_type(t)]++;
        }
    }
    if (r.nreg_diff || r.mem_diff_bytes || nextra || sq_bad) {
        fs->mismatched++;
        g_mism++;
        if (fs->mismatched <= 3) {
            fprintf(g_rep, "\n[call %u of sub_%08X, check %llu, cycle %llu, %llu interpreted instructions]\n",
                    fs->calls - 1, pc, (unsigned long long)g_checks, (unsigned long long)c->cycles,
                    (unsigned long long)r.insns);
            sh_describe(g_rep, c, pc, &r, extra, nextra);
            if (fs->cases < 2) write_case(c, pc, fs->calls - 1, &r, extra, nextra);
            fs->cases++;
            fflush(g_rep);
        }
        if (fs->mismatched == 1)
            fprintf(stderr, "[shadow] MISMATCH in sub_%08X (%d regs, %u bytes, %u extra pages, %d SQ/QACR words, "
                            "bursts %s): see %s\n", pc, r.nreg_diff, r.mem_diff_bytes, nextra, r.nsq_diff,
                    r.burst_diff >= 0 ? "different" : "equal", g_rep_path);
    } else {
        fs->ok++;
        g_ok++;
    }
    clear_pages();
    g_busy = 0;
    return 1;
}

static void shd_summary(void) {
    if (g_state <= 0) return;
    uint32_t nf_checked = 0, nf_cmp = 0, nf_mism = 0, nf_called = 0;
    for (uint32_t i = 0; i < sh4_func_count; i++) {
        nf_called += g_fs[i].calls > 0;
        nf_checked += g_fs[i].checked > 0;
        nf_cmp += g_fs[i].ok > 0 || g_fs[i].mismatched > 0;
        nf_mism += g_fs[i].mismatched > 0;
    }
    uint64_t ab = 0;
    for (int i = 0; i < AB_COUNT; i++) ab += g_ab[i];
    char line[512];
    snprintf(line, sizeof line,
             "[shadow] summary: %llu checks: %llu compared (%llu matched, %llu mismatched), %llu abandoned; "
             "functions: %u called, %u checked, %u compared at least once, %u with mismatches\n",
             (unsigned long long)g_checks, (unsigned long long)(g_ok + g_mism), (unsigned long long)g_ok,
             (unsigned long long)g_mism, (unsigned long long)ab, nf_called, nf_checked, nf_cmp, nf_mism);
    fputs(line, stderr);
    fprintf(g_rep, "\n%s", line);
    uint64_t dev = 0;
    for (int i = 0; i < BT_COUNT; i++) dev += g_sq_dev[i];
    snprintf(line, sizeof line,
             "[shadow] store queues: %llu compared checks used them, %llu with differences; %llu bursts to devices "
             "compared (TA %llu, YUV %llu, direct texture %llu, texture memory %llu, other %llu), %llu to RAM\n",
             (unsigned long long)g_sq_checks, (unsigned long long)g_sq_mism, (unsigned long long)dev,
             (unsigned long long)g_sq_dev[BT_TA], (unsigned long long)g_sq_dev[BT_YUV],
             (unsigned long long)g_sq_dev[BT_TEX], (unsigned long long)g_sq_dev[BT_VRAM],
             (unsigned long long)g_sq_dev[BT_OTHER], (unsigned long long)g_sq_ram);
    fputs(line, stderr);
    fputs(line, g_rep);
    fprintf(g_rep, "abandoned by reason:");
    for (int i = 0; i < AB_COUNT; i++)
        if (g_ab[i]) fprintf(g_rep, " %s=%llu", k_abort_name[i], (unsigned long long)g_ab[i]);
    fprintf(g_rep, "\n");
    fclose(g_rep);
    char path[1100];
    snprintf(path, sizeof path, "%s.cov", g_rep_path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# addr calls checked matched mismatched abandoned top-abandon-reason last-abandon-address\n");
    for (uint32_t i = 0; i < sh4_func_count; i++) {
        const fstat *s = &g_fs[i];
        if (!s->calls) continue;
        int top = -1;
        for (int k = 0; k < AB_COUNT; k++)
            if (s->ab[k] && (top < 0 || s->ab[k] > s->ab[top])) top = k;
        fprintf(f, "%08X %u %u %u %u %u %s %08X\n", sh4_func_addrs[i], s->calls, s->checked, s->ok, s->mismatched,
                s->aborted, top >= 0 ? k_abort_name[top] : "-", s->last_ab_addr);
    }
    fclose(f);
}

void sh4_shadow_get_totals(sh4_shadow_totals *t) {
    memset(t, 0, sizeof *t);
    t->checks = g_checks;
    t->matched = g_ok;
    t->mismatched = g_mism;
    for (int i = 0; i < AB_COUNT; i++) t->abandoned += g_ab[i];
    t->sq_checks = g_sq_checks;
    for (int i = 0; i < BT_COUNT; i++) t->sq_dev_bursts += g_sq_dev[i];
    t->sq_ram_bursts = g_sq_ram;
    t->sq_mismatched = g_sq_mism;
}

/* ------------------------------------------------------------------------
 * Replay of a case file
 * ---------------------------------------------------------------------- */
int sh4_shadow_replay(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 2; }
    uint32_t hdr[3], in[72], interp[72], real[72], np, qacr[2] = {0, 0};
    uint8_t sq[64] = {0};
    if (fread(hdr, 4, 3, f) != 3 || hdr[0] != 0x43444853u || (hdr[1] != 1 && hdr[1] != 2) ||
        fread(in, 4, 72, f) != 72 || fread(interp, 4, 72, f) != 72 || fread(real, 4, 72, f) != 72 ||
        (hdr[1] >= 2 && (fread(sq, 1, 64, f) != 64 || fread(qacr, 4, 2, f) != 2)) || fread(&np, 4, 1, f) != 1) {
        fprintf(stderr, "%s: not a shadow case\n", path);
        fclose(f);
        return 2;
    }
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    c->ram = (uint8_t *)calloc(1, RAM_SIZE);
    for (uint32_t i = 0; i < np; i++) {
        uint32_t p;
        if (fread(&p, 4, 1, f) != 1 || p >= NPAGES || fread(c->ram + ((size_t)p << PAGE_SHIFT), 1, PAGE, f) != PAGE) {
            fprintf(stderr, "%s: truncated\n", path);
            fclose(f);
            return 2;
        }
    }
    fclose(f);
    uint32_t pc = hdr[2];
    int idx = func_index(pc);
    if (idx < 0) { fprintf(stderr, "sub_%08X is not a translated function in this build\n", pc); return 2; }
    ctx_set(c, in);
    sh4rt_fp_resync(c);
    sh4rt_dispatch_init(c);
    /* the store queues as they were; the translated code's bursts to devices
     * are recorded and compared but go nowhere (no devices here) */
    memcpy(sh4_sq_mem, sq, 64);
    sh4rt_reg_set(SH4RT_QACR0, qacr[0]);
    sh4rt_reg_set(SH4RT_QACR1, qacr[1]);
    g_tap_consume = 1;
    printf("replaying sub_%08X from %s (%u pages)\n", pc, path, np);
    g_budget_max = 50000000;
    g_exp_cap = 256;
    g_exp = (uint8_t *)malloc((size_t)g_exp_cap * PAGE);
    g_pre = (uint8_t *)malloc((size_t)g_exp_cap * PAGE);
    check_result r;
    if (!sh_check(c, pc, sh4_func_ptrs[idx], &r)) {
        printf("interpreter run abandoned: %s at 0x%08X\n", k_abort_name[r.why], r.why_addr);
        return 1;
    }
    int same_interp = !memcmp(r.interp, interp, sizeof interp), same_real = !memcmp(r.real, real, sizeof real);
    printf("registers vs the recorded run: interpreter %s, translated %s\n", same_interp ? "same" : "DIFFERENT",
           same_real ? "same" : "DIFFERENT");
    if (!r.nreg_diff && !r.mem_diff_bytes && !r.nsq_diff && r.burst_diff < 0) {
        printf("no mismatch reproduced\n");
        return 0;
    }
    sh_describe(stdout, c, pc, &r, NULL, 0);
    return 1;
}
