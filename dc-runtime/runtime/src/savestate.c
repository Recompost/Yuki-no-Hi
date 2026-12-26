/* Save states.
 *
 * Guest code runs as native C on the host stack, so a state cannot simply be
 * "the registers and memory": the host call chain that was running (and the
 * host fibers parked in guest fibers) must be rebuilt too.  This works with
 * the translator (config/savestate.txt, recomp/emit.py):
 *
 *  - Safe point: the entry of the per-frame function (`point`), on the main
 *    host fiber, outside interrupts and scheduler events, called directly by
 *    a known chain of `resume` functions down to the boot entry.
 *  - Every `resume` function records, per host fiber and interrupt level,
 *    its frame (entry SP, return address) and the call it is making (SP,
 *    return address) -- sh4rt_ss_enter / sh4rt_ss_call.  The chain at the
 *    safe point is checked against these records.
 *  - A `resume` function can be re-entered just after any of its calls: its
 *    prologue, while sh4rt_ss_resuming is set, asks sh4rt_ss_resume for the
 *    return address of the frame being rebuilt, which first makes the inner
 *    call itself (the next function of the chain, natively), then jumps to
 *    the label after that call.  Guest registers live in sh4_ctx, never in C
 *    locals across a call, so nothing else of the frame is needed.
 *  - Fibers parked at the safe point (fiber.c) are rebuilt the same way, on
 *    new host fibers: their innermost frame parks again as it was (in
 *    syFbrSwitchToFiber, or in a setjmp re-armed in that frame).
 *
 * A load (ILLBLEED_LOADSTATE at start-up, F9, `loadstate`) reads the file,
 * unwinds the main host stack to sh4rt_ss_run, restores every module, rebuilds
 * the parked fibers, then the main chain, and the per-frame function starts
 * again with exactly the saved registers: execution continues bit for bit as
 * after the save (tools/savestate_roundtrip.py checks this with statehash).
 *
 * Everything a state holds is guest or hardware state: the chain records are
 * guest addresses (function entries, guest SPs, return addresses, poll sites),
 * and every resume label the translator emits is keyed by a guest address.
 * So a state does not depend on the generated code, only on (a) the same
 * 1ST_READ.BIN, (b) a build whose resumable functions have a resume site for
 * every frame of the state (the generated table sh4rt_ss_sites, checked
 * before anything is applied) and (c) the same layout of the runtime's
 * module sections (SS_LAYOUT, plus each section's length).  A state written
 * by one build therefore loads into another build with different generated
 * code (translator or FPU changes); it continues as that build runs.
 *
 * File: header (magic, format version, layout version, generated-code id of
 * the writer (informational), 1ST_READ.BIN hash, payload size and hash), then
 * the payload (optionally run-length coded): sections of 8-byte tag + 64-bit
 * length, one per module.  Format 1 (raw sh4_ctx and fiber records, v0.5.4
 * and older, loadable only into the build that wrote it) is no longer read.
 *
 * A state file is untrusted input.  Checked on load (a state that fails is
 * refused, or undone if the game was running): the header, sizes and section
 * lengths, the fiber and call-chain records, and every restored value the
 * runtime uses unmasked as an index or a loop count: the TA list counts and
 * strip ranges and an open strip (pvr_ta.c), the YUV converter's fill index,
 * the GD-ROM stream offsets (hle.c), the AICA DSP program, limiter position,
 * voice envelope phases and timer steps (aica.c), and the scheduler's event
 * count (sched.c).  The rest of the module sections (registers, counters,
 * DMA and timer state, the register file) is restored as raw device state
 * that the runtime only uses masked, through bounded loops or through the
 * guest memory accessors (audited for review round 2 N3).  So a crafted
 * state can still put the emulated machine in any state its hardware could
 * be in; load states from trusted sources only.  A new *_state_io that
 * restores an index must check it here too (test_savestate feeds crafted
 * files).
 */
#include "sh4.h"
#include "replay.h"
#include "sh4rt.h"
#include "savestate.h"
#include "maple_internal.h"   /* vmu_cards_busy */
#include "hostopt.h"   /* quick_saves */
#include "gamedesc.h"
#include "host.h"
#include "qsmeta.h"    /* quick saves' pictures and labels */
#include "coverage.h"  /* the stack-drift check at the safe points */
#include "pvr.h"       /* pvr_vk_warmup_wait */

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define SS_MAGIC "ILBSTATE"
/* format 2: CPU and fiber records field by field (independent of sh4_ctx's
 * layout), any build of the same game binary may load it */
#define SS_VERSION 2u
/* Layout of the module sections (the *_state_io functions write their
 * variables raw).  Bump it whenever one of them changes what it writes or the
 * layout of a variable it writes; a state of another layout is refused with a
 * message.  (A forgotten bump that changes a section's length is still caught:
 * the load is undone and the game continues.) */
#define SS_LAYOUT 3u   /* 2: the GDROM section ends with the disc in the drive and the tray (multi-disc games); 3: then the automatic disc swap in progress (d2_game.c) */
#define SS_FLAG_RLE 1u
#define RAM_BYTES 0x01000000u

#define MAX_FIB 33          /* host fibers: main + fiber.c's 32 */
#define MAX_LVL 9           /* interrupt nesting levels tracked separately (0..8) */
#define MAX_FRAMES 64

/* generated dispatch.c: id of the generated code (absent in runtime tests) */
const uint32_t sh4rt_gen_id_none = 0;
#if defined(_MSC_VER)
#pragma comment(linker, "/alternatename:sh4rt_gen_id=sh4rt_gen_id_none")
extern const uint32_t sh4rt_gen_id;
#define GEN_ID() sh4rt_gen_id
#else
extern const uint32_t sh4rt_gen_id __attribute__((weak));
#define GEN_ID() (&sh4rt_gen_id ? sh4rt_gen_id : 0u)
#endif

/* generated dispatch.c: every (function, resume site) pair, sorted (absent in
 * runtime tests: no sites) */
const uint32_t sh4rt_ss_site_count_none = 0;
const uint32_t sh4rt_ss_sites_none[2] = {0, 0};
#if defined(_MSC_VER)
#pragma comment(linker, "/alternatename:sh4rt_ss_site_count=sh4rt_ss_site_count_none")
#pragma comment(linker, "/alternatename:sh4rt_ss_sites=sh4rt_ss_sites_none")
extern const uint32_t sh4rt_ss_site_count;
extern const uint32_t sh4rt_ss_sites[];
#define SITE_COUNT() sh4rt_ss_site_count
#define SITES() sh4rt_ss_sites
#else
extern const uint32_t sh4rt_ss_site_count __attribute__((weak));
extern const uint32_t sh4rt_ss_sites[] __attribute__((weak));
#define SITE_COUNT() (&sh4rt_ss_site_count ? sh4rt_ss_site_count : 0u)
#define SITES() sh4rt_ss_sites
#endif

extern const uint32_t sh4_func_count;
extern const uint32_t sh4_func_addrs[];

/* ------------------------------------------------------------------------
 * Call-chain records
 * ---------------------------------------------------------------------- */
typedef struct { uint32_t entry, entry_sp, ret, call_sp, site; } ss_frame;
/* deep: frames were entered past MAX_FRAMES and not recorded; deep_sp the
 * highest entry SP among them (they are all gone once SP is above it) */
typedef struct { ss_frame f[MAX_FRAMES]; int n; int deep; uint32_t deep_sp; } ss_stack;
#define DEEP_CHECK(s, sp) do { if ((s)->deep && (sp) > (s)->deep_sp) (s)->deep = 0; } while (0)
static ss_stack g_stk[MAX_FIB][MAX_LVL];
static int g_deep_logged;   /* the "deeper than MAX_FRAMES" line, once a run */

int sh4rt_ss_resuming;
/* per host fiber: inside the sh4_poll of a tracked poll site (savestate_poll.c);
 * a fiber an interrupt preempts elsewhere (an untracked function's poll) cannot
 * be rebuilt */
int sh4rt_ss_in_poll[MAX_FIB];

static ss_stack *cur_stack(void) {
    int lvl = sh4rt_irq_nest();
    return &g_stk[sh4rt_fiber_idx][lvl < MAX_LVL ? lvl : MAX_LVL - 1];
}

static void fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[savestate] FATAL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    fflush(NULL);
    exit(1);
}

void sh4rt_ss_fiber_reset(int idx) {
    if (idx >= 0 && idx < MAX_FIB)
        for (int l = 0; l < MAX_LVL; l++) g_stk[idx][l].n = g_stk[idx][l].deep = 0;
}

/* a record that cannot be a caller of code running at SP with PR: deeper
 * than SP, or at SP but not making the call that returns to PR (a function
 * that saves nothing on the stack calls with SP = its entry SP) */
#define TAIL_SITE(s) ((s) && !((s) & 0x80000001u))   /* sh4rt_ss_tail: branch PC without bit 31 */
static int dead(const ss_frame *f, uint32_t sp, uint32_t pr) {
    return f->entry_sp < sp ||
           (f->entry_sp == sp && !(f->call_sp == sp && (f->site == pr || TAIL_SITE(f->site))));
}

void sh4rt_ss_enter(sh4_ctx *c, uint32_t entry) {
    if (sh4rt_ss_resuming)
        fatal("0x%08X has no resume point for the state's call (generated code without it?)", entry);
    ss_stack *s = cur_stack();
    uint32_t sp = c->r[15];
    DEEP_CHECK(s, sp);
    /* returned frames; also an earlier invocation of this same function at the
     * same SP for the same return address: it has returned (a stub that ends in
     * a tail jump looks alive to dead() whatever PR is, so a caller that calls
     * it in a loop - D2's fiber 0x8C112314 calling 0x8C1B2852 - would pile up
     * one record per call until the chain overflows) */
    while (s->n > 0) {
        const ss_frame *t = &s->f[s->n - 1];
        if (dead(t, sp, c->pr)) { s->n--; continue; }
        int again = -1;
        for (int k = s->n - 1; k >= 0 && s->f[k].entry_sp <= sp; k--)
            if (s->f[k].entry == entry && s->f[k].entry_sp == sp && s->f[k].ret == c->pr) { again = k; break; }
        if (again >= 0) s->n = again;
        break;
    }
    /* Deep recursion: the new frame is not recorded; the outermost records
     * stay.  (Until Yuki no Hi 0.5.4 the outermost record was dropped instead: a
     * chain that only grows at its top (the main fiber's boot entry, C
     * start-up and main loop, entered once and never again) then lost its
     * bottom for good, and every later save failed with "no tracked caller"
     * until the game was restarted: after the plane's boss fight, D2 ran an
     * untracked routine on the main fiber that went deeper and deeper on the
     * stack calling the tracked division routine 0x8C05EFB4 on the way, and
     * every such call left a record (a returned frame's record goes only when
     * a tracked function runs above it again).)  The frames above the
     * limit run untracked (a call they make may even update the record of an
     * outer invocation of the same function), so the stack is marked deep
     * until SP is above the highest of them again: collect() refuses a chain
     * of a deep stack, and on the main fiber they are all gone by the next
     * safe point. */
    if (s->n >= MAX_FRAMES) {
        if (!s->deep || sp > s->deep_sp) s->deep_sp = sp;
        s->deep = 1;
        if (!g_deep_logged) {
            g_deep_logged = 1;
            fprintf(stderr, "[savestate] a call chain deeper than %d frames (fiber %d, entering 0x%08X): the frames "
                            "above it are not tracked until they return\n", MAX_FRAMES, sh4rt_fiber_idx, entry);
        }
        return;
    }
    ss_frame *f = &s->f[s->n++];
    f->entry = entry;
    f->entry_sp = sp;
    f->ret = c->pr;
    f->call_sp = f->site = 0;
}

void sh4rt_ss_call(sh4_ctx *c, uint32_t entry) {
    ss_stack *s = cur_stack();
    uint32_t sp = c->r[15];
    DEEP_CHECK(s, sp);
    /* the running invocation: the newest record of this function whose frame
     * is still above SP (newer ones of it have returned) */
    for (int k = s->n - 1; k >= 0; k--)
        if (s->f[k].entry == entry && s->f[k].entry_sp >= sp) {
            s->n = k + 1;
            s->f[k].call_sp = sp;
            s->f[k].site = c->pr;
            return;
        }
}

/* a tail call (or a branch into another function's code) at site: the callee
 * returns through this frame's C call, so the frame stays its caller; the
 * callee's PR is whatever it was (not this site) */
void sh4rt_ss_tail(sh4_ctx *c, uint32_t entry, uint32_t site) {
    ss_stack *s = cur_stack();
    uint32_t sp = c->r[15];
    DEEP_CHECK(s, sp);
    for (int k = s->n - 1; k >= 0; k--)
        if (s->f[k].entry == entry && s->f[k].entry_sp >= sp) {
            s->n = k + 1;
            s->f[k].call_sp = sp;
            s->f[k].site = site;
            return;
        }
}

/* poll sites of resumable functions (site = loop head | 1, 1 = entry, or a
 * SLEEP): a fiber an interrupt switches away from is parked inside the poll */
void sh4rt_ss_at_poll(sh4_ctx *c, uint32_t entry, uint32_t site) {
    ss_stack *s = cur_stack();
    uint32_t sp = c->r[15];
    DEEP_CHECK(s, sp);
    int k = s->n - 1;
    while (k >= 0 && !(s->f[k].entry == entry && s->f[k].entry_sp > sp)) k--;
    if (k < 0)   /* a leaf at its own SP */
        for (k = s->n - 1; k >= 0 && !(s->f[k].entry == entry && s->f[k].entry_sp == sp); k--) {}
    if (k < 0) return;
    s->n = k + 1;
    s->f[k].call_sp = sp;
    s->f[k].site = site;
}

/* (the poll wrappers the generated code calls are in savestate_poll.c) */


/* ------------------------------------------------------------------------
 * What a state records of the host side: per host fiber to rebuild, its
 * kind, chain and parking point.
 * ---------------------------------------------------------------------- */
enum { FIB_MAIN = 0, FIB_SY = 1, FIB_JMP = 2 };
typedef struct {
    int32_t idx, kind, lvl, n;
    sh4rt_fiber_desc d;
    uint32_t slot_buf, slot_sp, slot_ret, pad;
    ss_frame fr[MAX_FRAMES];
} ss_fib;

static ss_fib g_fibs[MAX_FIB];     /* collected at a save, or read by a load */
static int g_nfibs;
static uint32_t g_boot_sp, g_boot_pr;
static uint32_t g_point;           /* safe-point function of the state */
static uint64_t g_bin_hash;
static sh4_ctx *g_c;

static const ss_fib *g_desc;       /* the chain being rebuilt */
static int g_desc_k;
static int g_skip_point;

static uint32_t func_of(uint32_t a) {
    uint32_t lo = 0, hi = sh4_func_count;
    if (!hi || a < sh4_func_addrs[0]) return 0;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (sh4_func_addrs[mid] <= a) lo = mid;
        else hi = mid;
    }
    return sh4_func_addrs[lo];
}

/* frame f made the setjmp call whose slot has SP sp and return address ret:
 * it is making that call now (its site), or the call came from its code: a
 * resume site of f's own (the generated table), else the function func_of
 * names.  func_of alone is not enough: a function's code can lie below its
 * entry (D2's 0x8C1E00BC calls setjmp from 0x8C1E00A4, reached by a branch
 * back, and then longjmps away from 0x8C1E00B4), where func_of names the
 * function before it */
static int has_site(uint32_t entry, uint32_t site);
static int made_slot(const ss_frame *f, uint32_t sp, uint32_t ret) {
    return f->call_sp == sp && (f->site == ret || has_site(f->entry, ret) || f->entry == func_of(ret));
}
static int chain_ok(const ss_fib *o, char *why, size_t n) {
    for (int k = 0; k + 1 < o->n; k++)
        if (o->fr[k].call_sp != o->fr[k + 1].entry_sp ||
            (o->fr[k].site != o->fr[k + 1].ret && !TAIL_SITE(o->fr[k].site))) {
            snprintf(why, n, "fiber %d: 0x%08X does not call 0x%08X directly (an untracked function "
                     "between them: add it to config/savestate.txt)", o->idx, o->fr[k].entry, o->fr[k + 1].entry);
            return 0;
        }
    return 1;
}

/* the chain of fiber idx at level lvl; pop: drop records that cannot be
 * callers of code at pop_sp with PR pop_pr */
static void take_chain(ss_fib *o, int idx, int lvl, uint32_t pop_sp, uint32_t pop_pr, int pop) {
    const ss_stack *s = &g_stk[idx][lvl];
    int n = s->n;
    if (pop) while (n > 0 && dead(&s->f[n - 1], pop_sp, pop_pr)) n--;
    o->idx = idx;
    o->lvl = lvl;
    o->n = n;
    memcpy(o->fr, s->f, sizeof s->f[0] * (size_t)n);
}

static int collect(sh4_ctx *c, char *why, size_t wn) {
    const char *busy = sh4rt_fiber_ss_busy();
    if (busy) { snprintf(why, wn, "%s", busy); return 0; }
    if (sh4rt_irq_nest() || sh4rt_in_events()) { snprintf(why, wn, "inside an interrupt or event"); return 0; }
    g_nfibs = 0;

    /* the main fiber: boot entry ... caller of the safe point */
    ss_fib *m = &g_fibs[g_nfibs++];
    memset(m, 0, sizeof *m);
    DEEP_CHECK(&g_stk[0][0], c->r[15]);
    if (g_stk[0][0].deep) { snprintf(why, wn, "the call chain is deeper than %d frames", MAX_FRAMES); return 0; }
    take_chain(m, 0, 0, c->r[15], c->pr, 1);
    m->kind = FIB_MAIN;
    sh4rt_fiber_ss_get(0, &m->d);
    if (!m->n) { snprintf(why, wn, "no tracked caller"); return 0; }
    const ss_frame *top = &m->fr[m->n - 1];
    if (top->call_sp != c->r[15] || top->site != c->pr) {
        snprintf(why, wn, "the safe point is not called by 0x%08X directly", top->entry);
        return 0;
    }
    if (m->fr[0].entry_sp != g_boot_sp || m->fr[0].ret != g_boot_pr) {
        snprintf(why, wn, "the chain does not reach the boot entry (0x%08X sp 0x%08X)", m->fr[0].entry, m->fr[0].entry_sp);
        return 0;
    }
    if (!chain_ok(m, why, wn)) return 0;

    /* other host fibers: parked in a Shinobi switch or a longjmp away */
    for (int idx = 1; idx < MAX_FIB; idx++) {
        sh4rt_fiber_desc d;
        if (!sh4rt_fiber_ss_get(idx, &d) || !d.live) continue;
        ss_fib *o = &g_fibs[g_nfibs];
        memset(o, 0, sizeof *o);
        o->d = d;
        if (d.sytoken) {
            o->kind = FIB_SY;
        } else {
            /* one of its setjmp slots, made in the frame at the top of its chain */
            int have = 0, slots = 0;
            uint32_t buf, sp, ret, last_ret = 0;
            int owner, r;
            for (int i = 0; (r = sh4rt_fiber_ss_slot(i, &buf, &sp, &ret, &owner)) >= 0; i++) {
                if (r != 1 || owner != idx) continue;
                slots++;
                last_ret = ret;
                for (int lvl = 0; lvl < MAX_LVL && !have; lvl++) {
                    const ss_stack *s = &g_stk[idx][lvl];
                    if (s->n && made_slot(&s->f[s->n - 1], sp, ret)) {
                        have = 1;
                        o->slot_buf = buf;
                        o->slot_sp = sp;
                        o->slot_ret = ret;
                        o->lvl = lvl;
                    }
                }
            }
            if (!have && slots) {
                /* the game can still longjmp into it: a state without it
                 * would fail at that longjmp after a load (D2, before the
                 * made_slot fix) */
                int lv = 0;
                while (lv < MAX_LVL - 1 && !g_stk[idx][lv].n) lv++;
                const ss_stack *s = &g_stk[idx][lv];
                char recs[400] = "";
                size_t rl = 0;
                for (int k = 0; k < s->n && rl + 40 < sizeof recs; k++)
                    rl += (size_t)snprintf(recs + rl, sizeof recs - rl, " %08X@%08X/sp%08X", s->f[k].entry,
                                           s->f[k].site, s->f[k].call_sp);
                snprintf(why, wn, "fiber %d (entry 0x%08X) waits in a setjmp (return 0x%08X) that no "
                         "tracked frame made: add its caller to config/savestate.txt (tracked:%s)", idx, d.entry,
                         last_ret, rl ? recs : " none");
                return 0;
            }
            if (!have) continue;   /* no setjmp of its own: nothing can resume it, dead, not rebuilt */
            o->kind = FIB_JMP;
        }
        /* the level whose chain starts at the fiber's entry */
        int found = 0;
        for (int lvl = 0; lvl < MAX_LVL && !found; lvl++) {
            if (o->kind == FIB_JMP && lvl != o->lvl) continue;
            const ss_stack *s = &g_stk[idx][lvl];
            if (s->n && s->f[0].entry == d.entry && s->f[0].entry_sp == d.stack_top) {
                take_chain(o, idx, lvl, 0, 0, 0);
                found = 1;
            }
        }
        if (!found || !o->n) {
            int lvl = 0;
            while (lvl < MAX_LVL - 1 && !g_stk[idx][lvl].n) lvl++;
            const ss_stack *s = &g_stk[idx][lvl];
            char recs[700] = "";
            size_t rl = 0;
            for (int k = 0; k < s->n && rl + 40 < sizeof recs; k++)
                rl += (size_t)snprintf(recs + rl, sizeof recs - rl, " %08X/sp%08X@%08X", s->f[k].entry,
                                       s->f[k].entry_sp, s->f[k].site);
            snprintf(why, wn, "fiber %d (entry 0x%08X, stack 0x%08X) is parked in an untracked call chain "
                     "(level %d: %d records from 0x%08X sp 0x%08X:%s)", idx, d.entry, d.stack_top, lvl, s->n,
                     s->n ? s->f[0].entry : 0, s->n ? s->f[0].entry_sp : 0, recs);
            return 0;
        }
        DEEP_CHECK(&g_stk[idx][o->lvl], o->kind == FIB_JMP ? o->slot_sp : d.regs.r[15]);
        if (g_stk[idx][o->lvl].deep) {   /* parked inside frames past MAX_FRAMES: not all recorded */
            snprintf(why, wn, "fiber %d's call chain is deeper than %d frames", idx, MAX_FRAMES);
            return 0;
        }
        const ss_frame *t = &o->fr[o->n - 1];
        /* parked by its own syFbrSwitchToFiber call, or preempted in a poll */
        if (o->kind == FIB_SY && (t->call_sp != d.regs.r[15] ||
                                  (d.preempt ? !(t->site & 1u) || !sh4rt_ss_in_poll[idx] : t->site != d.regs.pr))) {
            snprintf(why, wn, "Shinobi fiber %d is %s an untracked function (in 0x%08X, pr 0x%08X)", idx,
                     d.preempt ? "preempted in" : "parked in", t->entry, d.regs.pr);
            return 0;
        }
        if (!chain_ok(o, why, wn)) return 0;
        g_nfibs++;
    }

    /* every other setjmp slot must be dead (its frame gone) */
    uint32_t buf, sp, ret;
    int owner, r;
    for (int i = 0; (r = sh4rt_fiber_ss_slot(i, &buf, &sp, &ret, &owner)) >= 0; i++) {
        if (r != 1) continue;
        for (int k = 0; k < g_nfibs; k++) {
            const ss_fib *o = &g_fibs[k];
            if (o->idx != owner) continue;
            if (o->kind == FIB_JMP && buf == o->slot_buf && sp == o->slot_sp && ret == o->slot_ret) continue;
            for (int j = 0; j < o->n; j++)
                if (made_slot(&o->fr[j], sp, ret)) {
                    snprintf(why, wn, "a live setjmp (buf 0x%08X, in 0x%08X) on fiber %d", buf, o->fr[j].entry, owner);
                    return 0;
                }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------
 * Rebuilding (the translator's resume prologues call these)
 * ---------------------------------------------------------------------- */
static uint32_t g_rejmp_buf, g_rejmp_sp, g_rejmp_ret;

uint32_t sh4rt_ss_resume(sh4_ctx *c, uint32_t entry) {
    const ss_fib *d = g_desc;
    int k = g_desc_k;
    if (!d || k >= d->n || d->fr[k].entry != entry)
        fatal("resume: expected 0x%08X, entered 0x%08X", d && k < d->n ? d->fr[k].entry : 0, entry);
    const ss_frame fr = d->fr[k];
    ss_stack *s = &g_stk[sh4rt_fiber_idx][d->lvl];
    if (s->n < MAX_FRAMES) s->f[s->n++] = fr;
    if (k + 1 < d->n) {   /* the next frame of the chain, then return after its call */
        g_desc_k = k + 1;
        sh4_func f = sh4_lookup(d->fr[k + 1].entry);
        if (!f) fatal("resume: no function at 0x%08X", d->fr[k + 1].entry);
        f(c);
        return fr.site;
    }
    sh4rt_ss_resuming = 0;
    g_desc = NULL;
    switch (d->kind) {
    case FIB_MAIN: {   /* the safe point itself, with the saved registers */
        sh4_func f = sh4_lookup(g_point);
        if (!f) fatal("resume: no safe-point function at 0x%08X", g_point);
        g_skip_point = 1;
        f(c);
        return fr.site;
    }
    case FIB_SY: {
        int preempt = d->d.preempt, n = d->d.poll_n;
        sh4rt_fiber_ss_park_sy(c);   /* until it is switched to again */
        if (preempt) sh4rt_poll_finish(c, n);   /* the rest of the poll it was preempted in */
        return fr.site;
    }
    default:   /* FIB_JMP: the prologue re-arms the setjmp (sh4rt_ss_rejmp) */
        g_rejmp_buf = d->slot_buf;
        g_rejmp_sp = d->slot_sp;
        g_rejmp_ret = d->slot_ret;
        return d->slot_ret;
    }
}

jmp_buf *sh4rt_ss_rejmp(sh4_ctx *c) {
    return sh4rt_fiber_ss_rearm(c, g_rejmp_buf, g_rejmp_sp, g_rejmp_ret);
}

void sh4rt_ss_park(sh4_ctx *c) {
    (void)c;
    sh4rt_fiber_ss_park_jmp();
}

/* fiber.c: a rebuilt fiber starts here */
void sh4rt_ss_fiber_main(sh4_ctx *c, int idx) {
    const ss_fib *o = NULL;
    for (int k = 0; k < g_nfibs; k++)
        if (g_fibs[k].idx == idx) o = &g_fibs[k];
    if (!o) fatal("no state for fiber %d", idx);
    g_desc = o;
    g_desc_k = 0;
    sh4rt_ss_resuming = 1;
    sh4_func f = sh4_lookup(o->fr[0].entry);
    if (!f) fatal("no function at 0x%08X", o->fr[0].entry);
    f(c);
}

/* ------------------------------------------------------------------------
 * Stream
 * ---------------------------------------------------------------------- */
struct ss_io {
    int loading, failed;
    int soft;           /* writing an optional copy (a replay snapshot): out of memory fails it, not the game */
    uint32_t version;   /* format being read or written */
    uint8_t *buf;
    size_t len, cap, pos, sec_end;
    sh4_ctx *c;
    char err[160];
};

int ss_loading(const ss_io *io) { return io->loading; }
sh4_ctx *ss_ctx(ss_io *io) { return io->c; }

void ss_fail(ss_io *io, const char *msg) {
    if (!io->failed) snprintf(io->err, sizeof io->err, "%s", msg);
    io->failed = 1;
}

/* ILLBLEED_TEST_SNAPSHOT_OOM=1 (test_snapshot_oom): the replay snapshots'
 * buffers are made at 1 MiB and every growth of one fails, as without memory */
static int ss_test_snapshot_oom(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("ILLBLEED_TEST_SNAPSHOT_OOM");
        v = e && *e == '1';
    }
    return v;
}
static void ss_put(ss_io *io, const void *p, size_t n) {
    if (io->soft && io->failed) return;
    if (io->len + n > io->cap) {
        size_t nc = io->cap ? io->cap : (48u << 20);
        while (nc < io->len + n) nc *= 2;
        uint8_t *b = io->soft && ss_test_snapshot_oom() ? NULL : (uint8_t *)realloc(io->buf, nc);
        if (!b && io->soft) {   /* the old buffer stays (realloc failed) */
            ss_fail(io, "out of memory");
            return;
        }
        if (!b) fatal("out of memory");
        io->buf = b;
        io->cap = nc;
    }
    if (n) memcpy(io->buf + io->len, p, n);
    io->len += n;
}

void ss_bytes(ss_io *io, void *p, size_t n) {
    if (!n) return;
    if (!io->loading) { ss_put(io, p, n); return; }
    if (io->failed || io->pos + n > io->sec_end) {
        ss_fail(io, "section shorter than this build reads");
        memset(p, 0, n);
        return;
    }
    memcpy(p, io->buf + io->pos, n);
    io->pos += n;
}

void ss_skip(ss_io *io, size_t n) {
    if (!io->loading) return;
    if (io->pos + n > io->sec_end) { ss_fail(io, "section too short"); return; }
    io->pos += n;
}

size_t ss_left(const ss_io *io) { return io->loading && !io->failed && io->sec_end > io->pos ? io->sec_end - io->pos : 0; }

static size_t sec_begin(ss_io *io, const char *tag) {
    char t[8] = {0};
    strncpy(t, tag, 8);
    uint64_t len = 0;
    if (!io->loading) {
        ss_put(io, t, 8);
        size_t at = io->len;
        ss_put(io, &len, 8);
        return at;
    }
    if (io->failed) return 0;
    if (io->pos + 16 > io->len || memcmp(io->buf + io->pos, t, 8)) {
        char m[64];
        snprintf(m, sizeof m, "missing section %.8s", tag);
        ss_fail(io, m);
        return 0;
    }
    memcpy(&len, io->buf + io->pos + 8, 8);
    io->pos += 16;
    if (len > io->len - io->pos) { ss_fail(io, "truncated section"); return 0; }
    io->sec_end = io->pos + (size_t)len;
    return 0;
}

static void sec_end(ss_io *io, size_t at, const char *tag) {
    if (!io->loading) {
        uint64_t len = io->len - at - 8;
        memcpy(io->buf + at, &len, 8);
        return;
    }
    if (!io->failed && io->pos != io->sec_end) {
        char m[96];
        snprintf(m, sizeof m, "section %.8s has %llu bytes this build does not read", tag,
                 (unsigned long long)(io->sec_end - io->pos));
        ss_fail(io, m);
    }
    io->sec_end = io->len;
}

#define SECTION(io, tag, body) do { size_t at_ = sec_begin((io), (tag)); body; sec_end((io), at_, (tag)); } while (0)

static uint64_t g_saved_next_event;   /* sched recomputes it; the saved one is kept */

/* format 2: the guest CPU field by field, so host-side additions to sh4_ctx
 * (caches, flags) do not change the file */
typedef struct {
    uint32_t r[16], rbank[8], t, s, q, m, sr_rest, gbr, vbr, ssr, spc, sgr, dbr, mach, macl, pr, fpscr, fpul;
    uint32_t fr[16], xf[16];
    uint64_t cycles, next_event;
    uint32_t cpi_x, cpi_acc;
} ss_cpu;

static void cpu_to(ss_cpu *o, const sh4_ctx *c) {
    memset(o, 0, sizeof *o);
    memcpy(o->r, c->r, sizeof o->r);
    memcpy(o->rbank, c->rbank, sizeof o->rbank);
    o->t = c->t; o->s = c->s; o->q = c->q; o->m = c->m; o->sr_rest = c->sr_rest;
    o->gbr = c->gbr; o->vbr = c->vbr; o->ssr = c->ssr; o->spc = c->spc; o->sgr = c->sgr; o->dbr = c->dbr;
    o->mach = c->mach; o->macl = c->macl; o->pr = c->pr; o->fpscr = c->fpscr; o->fpul = c->fpul;
    for (int i = 0; i < 16; i++) { o->fr[i] = c->fr[i].u; o->xf[i] = c->xf[i].u; }
    o->cycles = c->cycles; o->next_event = c->next_event;
    o->cpi_x = c->cpi_x; o->cpi_acc = c->cpi_acc;
}

/* (fields of sh4_ctx the file does not hold are zero, ram NULL) */
static void cpu_from(sh4_ctx *c, const ss_cpu *o) {
    memset(c, 0, sizeof *c);
    memcpy(c->r, o->r, sizeof o->r);
    memcpy(c->rbank, o->rbank, sizeof o->rbank);
    c->t = o->t; c->s = o->s; c->q = o->q; c->m = o->m; c->sr_rest = o->sr_rest;
    c->gbr = o->gbr; c->vbr = o->vbr; c->ssr = o->ssr; c->spc = o->spc; c->sgr = o->sgr; c->dbr = o->dbr;
    c->mach = o->mach; c->macl = o->macl; c->pr = o->pr; c->fpscr = o->fpscr; c->fpul = o->fpul;
    for (int i = 0; i < 16; i++) { c->fr[i].u = o->fr[i]; c->xf[i].u = o->xf[i]; }
    c->cycles = o->cycles; c->next_event = o->next_event;
    c->cpi_x = o->cpi_x; c->cpi_acc = o->cpi_acc;
}

static void cpu_io(ss_io *io, sh4_ctx *c) {
    sh4_ctx t = *c;
    ss_cpu o;
    cpu_to(&o, c);
    SS_VAR(io, o);
    if (io->loading) cpu_from(&t, &o);
    if (io->loading && !io->failed) {
        t.ram = c->ram;
        /* ILLBLEED_CPI is the run's (sched.c, from the environment at start):
         * a load keeps it.  The file's value replaced it before 0.5.8, so a
         * state saved without the variable turned an oracle-timing run back to
         * 1 cycle per instruction.  The fraction carried over only when the
         * file ran at the same rate. */
        if (t.cpi_x != c->cpi_x) {
            fprintf(stderr, "[savestate] the state ran at %.4f cycles per instruction; kept at %.4f (ILLBLEED_CPI)\n",
                    1.0 + t.cpi_x / 65536.0, 1.0 + c->cpi_x / 65536.0);
            t.cpi_x = c->cpi_x;
            t.cpi_acc = 0;
        }
        t.cpi_d = t.cpi_x;   /* the console's cost; the SCHED section's framepace record may lower it */
        *c = t;
        g_saved_next_event = t.next_event;
    }
}

/* the FIBERS section: the host-side description of a state (guest values only) */
typedef struct {
    uint32_t token, syrec, sytoken, boot_sp, boot_pr, point;
    int32_t n;
    ss_fib f[MAX_FIB];
} ss_fibset;

/* format 2: one fiber, field by field, then its n frames */
typedef struct {
    int32_t idx, kind, lvl, n;
    int32_t live, fresh_sy, preempt, poll_n;
    uint32_t entry, stack_top, syrec, sytoken;
    uint32_t slot_buf, slot_sp, slot_ret, pad;
    ss_cpu regs;
} ss_fib_rec;

static void fibset_io(ss_io *io, ss_fibset *s) {
    SS_VAR(io, s->token);
    SS_VAR(io, s->syrec);
    SS_VAR(io, s->sytoken);
    SS_VAR(io, s->boot_sp);
    SS_VAR(io, s->boot_pr);
    SS_VAR(io, s->point);
    SS_VAR(io, s->n);
    if (io->loading && (s->n < 1 || s->n > MAX_FIB)) { ss_fail(io, "bad fiber count"); s->n = 0; return; }
    for (int k = 0; k < s->n && !io->failed; k++) {
        ss_fib *o = &s->f[k];
        ss_fib_rec r;
        memset(&r, 0, sizeof r);
        r.idx = o->idx; r.kind = o->kind; r.lvl = o->lvl; r.n = o->n;
        r.live = o->d.live; r.fresh_sy = o->d.fresh_sy; r.preempt = o->d.preempt; r.poll_n = o->d.poll_n;
        r.entry = o->d.entry; r.stack_top = o->d.stack_top; r.syrec = o->d.syrec; r.sytoken = o->d.sytoken;
        r.slot_buf = o->slot_buf; r.slot_sp = o->slot_sp; r.slot_ret = o->slot_ret;
        cpu_to(&r.regs, &o->d.regs);
        SS_VAR(io, r);
        if (io->loading) {
            /* every value used later as an index or a count: in range, the
             * main fiber (and only it) at index 0, a Shinobi poll round as
             * sh4_poll counts them (review H1) */
            if (r.n < 1 || r.n > MAX_FRAMES || r.idx < 0 || r.idx >= MAX_FIB || r.lvl < 0 || r.lvl >= MAX_LVL ||
                r.kind < FIB_MAIN || r.kind > FIB_JMP || (r.kind == FIB_MAIN) != (r.idx == 0) || r.poll_n < 0 ||
                r.poll_n > 3) {
                ss_fail(io, "bad fiber record");
                return;
            }
            for (int j = 0; j < k; j++)
                if (s->f[j].idx == r.idx) {
                    ss_fail(io, "two fiber records for one fiber");
                    return;
                }
            memset(o, 0, sizeof *o);
            o->idx = r.idx; o->kind = r.kind; o->lvl = r.lvl; o->n = r.n;
            o->d.live = r.live; o->d.fresh_sy = r.fresh_sy; o->d.preempt = r.preempt; o->d.poll_n = r.poll_n;
            o->d.entry = r.entry; o->d.stack_top = r.stack_top; o->d.syrec = r.syrec; o->d.sytoken = r.sytoken;
            o->slot_buf = r.slot_buf; o->slot_sp = r.slot_sp; o->slot_ret = r.slot_ret;
            cpu_from(&o->d.regs, &r.regs);
        }
        ss_bytes(io, o->fr, sizeof o->fr[0] * (size_t)o->n);
    }
    if (io->loading && !io->failed) {   /* unique indexes: at most one main; and at least one */
        int mains = 0;
        for (int k = 0; k < s->n; k++) mains += s->f[k].kind == FIB_MAIN;
        if (mains != 1) ss_fail(io, "no main fiber record");
    }
}

static ss_fibset g_set;   /* scratch: a save's, a load's or a check's */

static void fibers_io(ss_io *io) {
    ss_fibset *s = &g_set;
    if (!io->loading) {
        sh4rt_fiber_desc m;
        sh4rt_fiber_ss_get(0, &m);
        s->token = *sh4rt_fiber_ss_token();
        s->syrec = m.syrec;
        s->sytoken = m.sytoken;
        s->boot_sp = g_boot_sp;
        s->boot_pr = g_boot_pr;
        s->point = g_point;
        s->n = g_nfibs;
        memcpy(s->f, g_fibs, sizeof g_fibs[0] * (size_t)g_nfibs);
    }
    fibset_io(io, s);
    if (!io->loading || io->failed) return;
    if (s->boot_sp != g_boot_sp || s->boot_pr != g_boot_pr) { ss_fail(io, "different boot registers"); return; }
    *sh4rt_fiber_ss_token() = s->token;
    sh4rt_fiber_ss_set_main(s->syrec, s->sytoken);
    g_point = s->point;
    g_nfibs = s->n;
    memcpy(g_fibs, s->f, sizeof g_fibs[0] * (size_t)s->n);
}

/* ------------------------------------------------------------------------
 * Will this build rebuild the state's call chains?  Every frame needs a
 * resumable function with a resume site at the frame's site (and a setjmp
 * fiber one at its slot's return), the safe point a function.
 * ---------------------------------------------------------------------- */
static int has_site(uint32_t entry, uint32_t site) {
    const uint32_t *t = SITES();
    uint32_t lo = 0, hi = SITE_COUNT();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint32_t e = t[2 * mid], s = t[2 * mid + 1];
        if (e < entry || (e == entry && s < site)) lo = mid + 1;
        else hi = mid;
    }
    return lo < SITE_COUNT() && t[2 * lo] == entry && t[2 * lo + 1] == site;
}

static int is_func(uint32_t a) { return a && func_of(a) == a; }

static int chains_fit(const ss_fibset *s, char *why, size_t wn) {
    if (!SITE_COUNT()) { snprintf(why, wn, "this build has no save-state resume sites"); return 0; }
    if (!is_func(s->point) || !sh4_lookup(s->point)) {
        snprintf(why, wn, "its safe point 0x%08X is not a function of this build", s->point);
        return 0;
    }
    for (int k = 0; k < s->n; k++) {
        const ss_fib *o = &s->f[k];
        for (int j = 0; j < o->n; j++) {
            const ss_frame *f = &o->fr[j];
            if (!is_func(f->entry) || !has_site(f->entry, f->site)) {
                snprintf(why, wn, "fiber %d frame %d: function 0x%08X has no resume point at 0x%08X in this build "
                         "(config/savestate.txt or function discovery changed)", o->idx, j, f->entry, f->site);
                return 0;
            }
        }
        if (o->kind == FIB_JMP && o->n && !has_site(o->fr[o->n - 1].entry, o->slot_ret)) {
            snprintf(why, wn, "fiber %d: no setjmp resume point at 0x%08X in this build", o->idx, o->slot_ret);
            return 0;
        }
    }
    return 1;
}

/* read only the FIBERS section of a payload (no effect on the running game) */
static int peek_fibers(const uint8_t *buf, size_t len, uint32_t version, ss_fibset *out, char *why, size_t wn) {
    size_t pos = 0;
    while (pos + 16 <= len) {
        uint64_t n;
        memcpy(&n, buf + pos + 8, 8);
        if (n > len - pos - 16) break;
        if (!memcmp(buf + pos, "FIBERS\0\0", 8)) {
            ss_io io;
            memset(&io, 0, sizeof io);
            io.loading = 1;
            io.version = version;
            io.buf = (uint8_t *)buf;
            io.pos = pos + 16;
            io.len = io.sec_end = pos + 16 + (size_t)n;
            fibset_io(&io, out);
            if (!io.failed && io.pos != io.sec_end) ss_fail(&io, "unexpected length");
            if (io.failed) { snprintf(why, wn, "its fiber section does not read: %s", io.err); return 0; }
            return 1;
        }
        pos += 16 + (size_t)n;
    }
    snprintf(why, wn, "no fiber section");
    return 0;
}

int sh4rt_ss_check_fibers(const uint8_t *payload, size_t len, char *why, size_t wn) {
    static ss_fibset s;
    return peek_fibers(payload, len, SS_VERSION, &s, why, wn);
}

/* every module, in one order for both directions */
static void all_io(ss_io *io, sh4_ctx *c, int script_load) {
    SECTION(io, "CPU", cpu_io(io, c));
    SECTION(io, "RAM", ss_bytes(io, c->ram, RAM_BYTES));
    SECTION(io, "MEM", mem_state_io(io));
    SECTION(io, "SCHED", sh4rt_sched_state_io(c, io));
    SECTION(io, "HOLLY", holly_state_io(io));
    SECTION(io, "TMU", tmu_state_io(io));
    SECTION(io, "SPG", spg_state_io(c, io));
    SECTION(io, "DMA", dma_state_io(io));
    SECTION(io, "GDROM", hle_state_io(io));
    SECTION(io, "MAPLE", maple_state_io(io));
    SECTION(io, "VMU", vmu_state_io(io));
    SECTION(io, "INPUT", maple_input_state_io(io, script_load));
    SECTION(io, "AICA", aica_state_io(io));
    SECTION(io, "PVRTA", pvr_ta_state_io(io));
    SECTION(io, "PVRREN", pvr_render_state_io(io));
    SECTION(io, "PVRDISP", pvr_display_state_io(io));
    SECTION(io, "FIBERS", fibers_io(io));
}

/* ------------------------------------------------------------------------
 * File: header + payload (run-length coded unless ILLBLEED_SAVESTATE_RAW=1)
 * ---------------------------------------------------------------------- */
typedef struct {
    char magic[8];
    uint32_t version, flags;
    uint32_t gen_id, layout;   /* layout: SS_LAYOUT (format 2; 0 in format 1) */
    uint64_t bin_hash;
    uint64_t raw_size, stored_size, payload_hash;
    uint64_t vblank, cycles;
} ss_header;

static uint64_t hash64(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/* runs of >= 16 equal bytes: u32 (0x80000000 | n) + byte; literals: u32 n + bytes */
static void rle_encode(const uint8_t *s, size_t n, ss_io *out) {
    size_t i = 0, lit = 0;
    while (i < n) {
        size_t j = i + 1;
        while (j < n && s[j] == s[i] && j - i < 0x7FFFFFFFu) j++;
        if (j - i >= 16) {
            while (lit < i) {
                uint32_t m = (uint32_t)(i - lit > 0x7FFFFFFFu ? 0x7FFFFFFFu : i - lit);
                ss_put(out, &m, 4);
                ss_put(out, s + lit, m);
                lit += m;
            }
            uint32_t r = 0x80000000u | (uint32_t)(j - i);
            ss_put(out, &r, 4);
            ss_put(out, s + i, 1);
            lit = j;
        }
        i = j;
    }
    while (lit < n) {
        uint32_t m = (uint32_t)(n - lit > 0x7FFFFFFFu ? 0x7FFFFFFFu : n - lit);
        ss_put(out, &m, 4);
        ss_put(out, s + lit, m);
        lit += m;
    }
}

/* a payload's sizes from a file header, before anything is allocated: both
 * non-zero and under SS_MAX_PAYLOAD (a state is ~35 MiB), the stored size the
 * raw size unless run-length coded, no unknown flag (review H1) */
#define SS_MAX_PAYLOAD (256ull << 20)
int sh4rt_ss_sizes_ok(uint32_t flags, uint64_t raw_size, uint64_t stored_size) {
    if (flags & ~SS_FLAG_RLE) return 0;
    if (!raw_size || !stored_size || raw_size > SS_MAX_PAYLOAD || stored_size > SS_MAX_PAYLOAD) return 0;
    if (!(flags & SS_FLAG_RLE) && stored_size != raw_size) return 0;
    return 1;
}

/* a file header, before the 1ST_READ.BIN hash: the magic, the format (1 is
 * refused with its own reason), the module layout and the payload sizes;
 * 1 = loadable, else why says what is wrong (exported for test_savestate) */
int sh4rt_ss_header_ok(const void *hdr, size_t n, char *why, size_t wn) {
    ss_header h;
    if (n < sizeof h) { snprintf(why, wn, "not a save state"); return 0; }
    memcpy(&h, hdr, sizeof h);
    if (memcmp(h.magic, SS_MAGIC, 8)) { snprintf(why, wn, "not a save state"); return 0; }
    if (h.version == 1) {
        /* format 1 (v0.5.4 and older) held the raw host structures (sh4_ctx,
         * fiber records) of the build that wrote it and loaded only into that
         * same build, which no current build is; not read any more (review H1) */
        snprintf(why, wn, "an old-format state (format 1, v0.5.4 or older) loads only into the build that wrote it");
        return 0;
    }
    if (h.version != SS_VERSION) {
        snprintf(why, wn, "save-state format %u; this build reads format %u (a newer build wrote it?)", h.version,
                 SS_VERSION);
        return 0;
    }
    if (h.layout != SS_LAYOUT) {
        snprintf(why, wn, "its hardware-state layout is version %u; this build reads version %u", h.layout, SS_LAYOUT);
        return 0;
    }
    if (!sh4rt_ss_sizes_ok(h.flags, h.raw_size, h.stored_size)) {
        snprintf(why, wn, "the file is damaged (payload sizes %llu / %llu)", (unsigned long long)h.raw_size,
                 (unsigned long long)h.stored_size);
        return 0;
    }
    return 1;
}

/* one module section saved with io_fn, changed by patch, then loaded with
 * io_fn again as a state load reads it: 1 = accepted, else why has the
 * module's reason (exported for test_savestate's crafted sections) */
/* test_savestate: the CPU section saved from a context running at saved_cpi_x
 * (cpi_acc 123) and loaded into one running at run_cpi_x; the loaded
 * context's cpi_x and cpi_acc */
int sh4rt_ss_test_cpi(uint32_t saved_cpi_x, uint32_t run_cpi_x, uint32_t *cpi_x, uint32_t *cpi_acc) {
    static sh4_ctx a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.cpi_x = saved_cpi_x;
    a.cpi_acc = 123;
    a.r[4] = 0x1234;
    b.cpi_x = run_cpi_x;
    ss_io s;
    memset(&s, 0, sizeof s);
    s.version = SS_VERSION;
    cpu_io(&s, &a);
    ss_io l;
    memset(&l, 0, sizeof l);
    l.loading = 1;
    l.version = SS_VERSION;
    l.buf = s.buf;
    l.len = l.sec_end = s.len;
    cpu_io(&l, &b);
    int ok = !l.failed && b.r[4] == 0x1234;
    *cpi_x = b.cpi_x;
    *cpi_acc = b.cpi_acc;
    free(s.buf);
    return ok;
}

int sh4rt_ss_section_test(void (*io_fn)(ss_io *io), size_t (*patch)(uint8_t *buf, size_t len), char *why, size_t wn) {
    ss_io s;
    memset(&s, 0, sizeof s);
    s.version = SS_VERSION;
    io_fn(&s);
    if (patch) s.len = patch(s.buf, s.len);   /* may shorten it */
    ss_io l;
    memset(&l, 0, sizeof l);
    l.loading = 1;
    l.version = SS_VERSION;
    l.buf = s.buf;
    l.len = l.sec_end = s.len;
    io_fn(&l);
    if (!l.failed && l.pos != l.len) ss_fail(&l, "section longer than this build reads");
    snprintf(why, wn, "%s", l.failed ? l.err : "");
    free(s.buf);
    return !l.failed;
}

static int rle_decode(const uint8_t *s, size_t n, uint8_t *d, size_t dn) {
    size_t i = 0, o = 0;
    while (i < n) {
        if (i + 4 > n) return -1;
        uint32_t ctl;
        memcpy(&ctl, s + i, 4);
        i += 4;
        size_t m = ctl & 0x7FFFFFFFu;
        if (o + m > dn) return -1;
        if (ctl & 0x80000000u) {
            if (i + 1 > n) return -1;
            memset(d + o, s[i], m);
            i += 1;
        } else {
            if (i + m > n) return -1;
            memcpy(d + o, s + i, m);
            i += m;
        }
        o += m;
    }
    return o == dn ? 0 : -1;
}

static double ss_now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    return 0;
#endif
}

/* one line per fiber of the state (ILLBLEED_SS_LOG=1) */
static void log_fibers(const char *what) {
    const char *e = getenv("ILLBLEED_SS_LOG");
    if (!e || e[0] != '1') return;
    for (int k = 0; k < g_nfibs; k++) {
        const ss_fib *o = &g_fibs[k];
        const ss_frame *t = &o->fr[o->n - 1];
        fprintf(stderr, "[savestate] %s fiber %d: %s, %d frames, top 0x%08X at 0x%08X%s (pr 0x%08X sp 0x%08X)\n",
                what, o->idx, o->kind == FIB_MAIN ? "main" : o->kind == FIB_SY ? "Shinobi" : "setjmp", o->n,
                t->entry, t->site, o->d.preempt ? ", preempted" : "", o->d.regs.pr, o->d.regs.r[15]);
        fprintf(stderr, "[savestate]   regs:");
        for (int j = 0; j < 16; j++) fprintf(stderr, " %08X", o->d.regs.r[j]);
        if (g_c && o->d.regs.r[15]) { fprintf(stderr, "\n[savestate]   stack:");
            for (int j = 0; j < 12; j++) fprintf(stderr, " %08X", sh4_read32(g_c, o->d.regs.r[15] + 4 * j)); }
        fprintf(stderr, "\n[savestate]   chain:");
        for (int j = 0; j < o->n; j++)
            fprintf(stderr, " %08X(sp %08X ret %08X call %08X@%08X)", o->fr[j].entry, o->fr[j].entry_sp,
                    o->fr[j].ret, o->fr[j].site, o->fr[j].call_sp);
        fprintf(stderr, "\n");
        if (o->kind == FIB_SY && g_c)
            fprintf(stderr, "[savestate]   record 0x%08X holds 0x%08X, fiber token 0x%08X, last token 0x%08X\n",
                    o->d.syrec, sh4_read32(g_c, o->d.syrec), o->d.sytoken, *sh4rt_fiber_ss_token());
    }
}

/* The file is coded and written by a writer thread, so a save (F5) holds the
 * emulation only for the snapshot: coding and writing 35 MiB took 65-75 ms
 * on the emulation thread, longer than the host audio's target latency (an
 * underrun at every F5).  Loads, the next save and exit wait for it. */
typedef struct ss_job {
    ss_header h;
    ss_io io;
    char path[1024];
    double t0, t_snap;
    int rotate;            /* a quick save: keep the old file as backup 1 (sh4rt_ss_quick_backup_path) */
    int notify;            /* a player's save (F5, a slot): a failure is shown in the window */
    qs_meta *meta;         /* a quick save's picture and label (qsmeta.h), written beside it after the state */
} ss_job;

/* The writer's result for the window (review M8): posted on the writer
 * thread, shown on the emulation thread at the next safe point (overlay
 * messages are single-threaded).  A save starts only after the previous
 * writer is joined, and the message is taken before that, so one buffer. */
static char g_post_msg[320];
static int g_post_short;   /* a success ("Quick saved"): a short toast */
/* the last player save's result (F5, a slot; read after writer_join).  A save
 * of its own (bug report, ILLBLEED_SAVESTATE) does not change it: the load
 * after a player's save must not be judged by another save's result. */
static volatile int g_write_failed;
/* a player save is being written (set at its safe point, cleared by the
 * writer when done): a load asked for meanwhile follows that save (review
 * round 3 R3-7).  Read from any thread. */
static volatile long g_player_writing;
#ifdef _WIN32
static volatile LONG g_post_ready;
static void post_result(const char *msg, int short_toast) {
    snprintf(g_post_msg, sizeof g_post_msg, "%s", msg);
    g_post_short = short_toast;
    InterlockedExchange(&g_post_ready, 1);
}
void overlay_message(const char *msg);         /* overlay.cpp: shown in the window for a few seconds */
void overlay_save_indicator(int loaded, const char *msg);   /* a successful quick save / load: the icon, short text or nothing */
static void show_posted(void) {
    if (!g_post_ready) return;
    char m[sizeof g_post_msg];
    memcpy(m, g_post_msg, sizeof m);
    int s = g_post_short;
    InterlockedExchange(&g_post_ready, 0);
    if (s) overlay_save_indicator(0, m);
    else overlay_message(m);
}
#else
static const int g_post_ready = 0;
static void post_result(const char *msg, int short_toast) { (void)msg; (void)short_toast; }
static void show_posted(void) {}
#endif
/* the overlay's paused frame (Settings open): a save taken while paused
 * shows its result there instead of at the next safe point */
void sh4rt_ss_show_posted(void) { show_posted(); }

/* "dir\quicksave.ilbstate", k -> "dir\quicksave.<k>.ilbstate" */
static void backup_name(const char *path, int k, char *out, size_t cap) {
    const char *dot = strrchr(path, '.'), *s1 = strrchr(path, '\\'), *s2 = strrchr(path, '/');
    const char *sl = s1 > s2 ? s1 : s2;
    if (dot && (!sl || dot > sl)) snprintf(out, cap, "%.*s.%d%s", (int)(dot - path), path, k, dot);
    else snprintf(out, cap, "%s.%d", path, k);
}
static unsigned long ss_last_error(void) {
#ifdef _WIN32
    return (unsigned long)GetLastError();
#else
    return (unsigned long)errno;
#endif
}
/* a rename; on Windows retried for a moment while another program (a virus
 * scanner, a file manager's preview, a backup tool) briefly holds a file
 * open (review M8).  Runs on the writer thread. */
static int move_over(const char *from, const char *to) {
#ifdef _WIN32
    for (int attempt = 0;; attempt++) {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return 1;
        DWORD e = GetLastError();
        if (attempt >= 4 || (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_LOCK_VIOLATION))
            return 0;
        Sleep(40);
    }
#else
    return host_replace_file(from, to) == 0;
#endif
}
static int path_exists(const char *p) {
#ifdef _WIN32
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
#else
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
#endif
}
/* the quick slot's old file becomes backup 1, 1 -> 2, ...; the oldest is
 * replaced.  Renames only (a 19 MiB state is never copied), on the writer
 * thread; a missing file is skipped.  Returns 1 rotated, 0 nothing to rotate
 * (no quick save yet), -1 a rename failed: it stops there, so no backup is
 * replaced by a move whose target could not be moved on first, and the quick
 * save itself is still in place (the caller must not replace it) */
/* a state moved from -> to: its picture sidecar (qsmeta.h) follows, or the
 * one at `to` (another save's) goes; best effort (qs_meta_read checks a
 * sidecar against its state, so a failed rename only loses the picture) */
static void move_sidecar(const char *from, const char *to) {
    char a[1110], b[1110];
    qs_meta_path(from, a, sizeof a);
    qs_meta_path(to, b, sizeof b);
    if (path_exists(a)) move_over(a, b);
    else remove(b);
}
int sh4rt_ss_rotate_backups(const char *path) {
    if (!path_exists(path)) return 0;
    char a[1100], b[1100];
    for (int k = SS_QUICK_BACKUPS - 1; k >= 1; k--) {
        backup_name(path, k, a, sizeof a);
        if (!path_exists(a)) continue;
        backup_name(path, k + 1, b, sizeof b);
        if (!move_over(a, b)) {
            fprintf(stderr, "[savestate] QUICK SAVE NOT WRITTEN: cannot rename %s to %s (error %lu); "
                            "the quick save and its backups are kept as they were\n", a, b, ss_last_error());
            return -1;
        }
        move_sidecar(a, b);
    }
    backup_name(path, 1, a, sizeof a);
    if (!move_over(path, a)) {
        fprintf(stderr, "[savestate] QUICK SAVE NOT WRITTEN: cannot rename %s to %s (error %lu); "
                        "the old quick save is kept\n", path, a, ss_last_error());
        return -1;
    }
    move_sidecar(path, a);
    return 1;
}
static int write_job(ss_job *j);
#ifdef _WIN32
static HANDLE g_writer;
static DWORD g_writer_tid;
static void writer_join(void) {
    if (!g_writer) return;
    /* fatal() on the writer thread itself (out of memory): exit runs this
     * handler there, and waiting on the own thread never returns */
    if (GetCurrentThreadId() == g_writer_tid) return;
    WaitForSingleObject(g_writer, INFINITE);
    CloseHandle(g_writer);
    g_writer = NULL;
}
static DWORD WINAPI writer_main(LPVOID p) {
    /* tests: a slow writer, as on a loaded host (quickmenu_equiv's close-saved) */
    const char *dl = getenv("ILLBLEED_TEST_SAVE_DELAY_MS");
    if (dl && *dl) Sleep((DWORD)atoi(dl));
    write_job((ss_job *)p);
    return 0;
}
static int writer_busy(void) { return g_writer && WaitForSingleObject(g_writer, 0) == WAIT_TIMEOUT; }
#else
static void writer_join(void) {}
static int writer_busy(void) { return 0; }
#endif

static int save_file(sh4_ctx *c, const char *path, int rotate, int notify) {
    writer_join();
    log_fibers("save");
    ss_job *j = (ss_job *)calloc(1, sizeof *j);
    if (!j) fatal("out of memory");
    j->t0 = ss_now_ms();
    ss_io *iop = &j->io;
    memset(iop, 0, sizeof *iop);
    iop->c = c;
    iop->version = SS_VERSION;
    all_io(iop, c, 0);
    ss_header *hp = &j->h;
    memcpy(hp->magic, SS_MAGIC, 8);
    hp->version = SS_VERSION;
    hp->layout = SS_LAYOUT;
    hp->gen_id = GEN_ID();
    hp->bin_hash = g_bin_hash;
    hp->raw_size = iop->len;
    hp->vblank = holly_raise_count(0, 3);
    hp->cycles = c->cycles;
    snprintf(j->path, sizeof j->path, "%s", path);
    replay_base_saved(path, hp->vblank, hp->cycles);   /* the replay tape's base (replay.h) */
    j->rotate = rotate;
    j->notify = notify;
    if (rotate) j->meta = qs_meta_take(hp->vblank, hp->cycles);   /* the picture taken at the request */
    j->t_snap = ss_now_ms();
    if (notify) g_player_writing = 1;
#ifdef _WIN32
    static int registered;
    if (!registered) { registered = 1; atexit(writer_join); }
    g_writer = CreateThread(NULL, 0, writer_main, j, 0, &g_writer_tid);
    if (g_writer) return 1;
#endif
    return write_job(j);
}

static int write_job(ss_job *j) {
    ss_header h = j->h;
    ss_io io = j->io;
    const char *path = j->path;
    h.payload_hash = hash64(io.buf, io.len);
    const char *raw = getenv("ILLBLEED_SAVESTATE_RAW");
    ss_io z;
    memset(&z, 0, sizeof z);
    const uint8_t *body = io.buf;
    size_t body_n = io.len;
    if (!(raw && raw[0] == '1')) {
        z.cap = io.len / 4 + 4096;
        z.buf = (uint8_t *)malloc(z.cap);
    }
    if (z.buf) {   /* no memory for the coded copy: the state is written raw (still loadable) */
        rle_encode(io.buf, io.len, &z);
        h.flags |= SS_FLAG_RLE;
        body = z.buf;
        body_n = z.len;
    }
    h.stored_size = body_n;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(&h, sizeof h, 1, f) == 1 && fwrite(body, 1, body_n, f) == body_n;
    if (f && fclose(f) != 0) ok = 0;
    const char *why = ok ? "" : "the file cannot be written (disk full, or no access to the saves folder?)";
    int rotated = 0;
    if (ok && j->rotate) {
        rotated = sh4rt_ss_rotate_backups(path);
        if (rotated < 0) {   /* the old quick save is still there: do not replace it */
            ok = 0;
            why = "another program holds a quick-save backup open; the previous quick save is kept";
        }
    }
    if (ok) {
        ok = move_over(tmp, path);
        if (!ok) {
            unsigned long err = ss_last_error();
            char b1[1100];
            backup_name(path, 1, b1, sizeof b1);
            /* the previous quick save went to backup 1: put it back */
            int back = rotated > 0 && move_over(b1, path);
            fprintf(stderr, "[savestate] SAVE NOT WRITTEN: cannot move %s to %s (error %lu)%s\n", tmp, path, err,
                    rotated > 0 ? (back ? "; the previous quick save is back in place"
                                        : "; the previous quick save is backup 1 (Shift+F9)") : "");
            why = rotated > 0 && !back ? "another program holds the file open; the previous quick save is backup 1 "
                                         "(Shift+F9)"
                                       : "another program holds the file open; the previous save is kept";
            if (back) {
                move_sidecar(b1, path);   /* its picture back beside it (it showed the next older save's: code review S-6) */
                rotated = 0;
            }
        }
    }
    /* the quick save's picture beside it (or an older one removed) */
    if (ok && j->rotate) qs_meta_write(path, j->meta);
    if (!ok && j->notify) {
        const char *base = strrchr(path, '\\');
        base = base ? base + 1 : path;
        char m[320];
        snprintf(m, sizeof m, "SAVE NOT WRITTEN (%s): %s", base, why);
        post_result(m, 0);
    } else if (ok && j->notify && j->rotate) {   /* F5: a short confirmation with the time */
        char m[64] = "Quick saved";
#ifdef _WIN32
        SYSTEMTIME st;
        GetLocalTime(&st);
        snprintf(m, sizeof m, "Quick saved %02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
#endif
        fprintf(stderr, "[savestate] message: %s\n", m);
        post_result(m, 1);
    }
    if (!ok) remove(tmp);
    if (j->notify) {
        g_write_failed = !ok;
        g_player_writing = 0;   /* after the result: a load that saw it set reads that result */
    }
    double t1 = ss_now_ms();
    if (rotated > 0) {
        char b1[1100];
        backup_name(path, 1, b1, sizeof b1);
        fprintf(stderr, "[savestate] the previous quick save is now %s (backups 1-%d, Shift+F9 loads them)\n", b1,
                SS_QUICK_BACKUPS);
    }
    if (ok)
        fprintf(stderr, "[savestate] saved %s at vblank %llu (cycle %llu): %.1f MiB state, %.1f MiB file, "
                        "%.0f ms (%.0f ms of it holding the emulation)\n",
                path, (unsigned long long)h.vblank, (unsigned long long)h.cycles, io.len / 1048576.0,
                (sizeof h + body_n) / 1048576.0, t1 - j->t0, j->t_snap - j->t0);
    else
        fprintf(stderr, "[savestate] cannot write %s\n", path);
    free(io.buf);
    free(z.buf);
    free(j->meta);
    free(j);
    return ok;
}

/* a state read and checked, waiting to be applied */
static uint8_t *g_load_buf;
static size_t g_load_len;
static uint32_t g_load_version;
static int g_load_script;
static int g_load_quick;   /* F9 (or `loadstate quick`): "Quick save loaded" once it is in */
static char g_load_path[1024];

#ifdef _WIN32
void overlay_message(const char *msg);   /* overlay.cpp: shown in the window for a few seconds */
#endif

/* a load refused: why, on stderr and in the window */
static void refuse(const char *path, const char *fmt, ...) {
    char m[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    const char *base = path ? strrchr(path, '\\') : NULL;
    base = base ? base + 1 : path;
    fprintf(stderr, "[savestate] cannot load %s: %s\n", path ? path : "the state", m);
#ifdef _WIN32
    char w[640];
    snprintf(w, sizeof w, "Cannot load %s: %s", base ? base : "the state", m);
    overlay_message(w);
#endif
}

static int read_file(const char *path) {
    writer_join();   /* a save still being written */
    double t0 = ss_now_ms();
    snprintf(g_load_path, sizeof g_load_path, "%s", path);
    FILE *f = fopen(path, "rb");
    if (!f) { refuse(path, "cannot open the file"); return 0; }
    ss_header h;
    char hwhy[256];
    if (fread(&h, sizeof h, 1, f) != 1) {
        fclose(f);
        refuse(path, "not a save state");
        return 0;
    }
    if (!sh4rt_ss_header_ok(&h, sizeof h, hwhy, sizeof hwhy)) {
        fclose(f);
        refuse(path, "%s", hwhy);
        return 0;
    }
    if (h.bin_hash != g_bin_hash) {
        fclose(f);
        refuse(path, "it was saved with a different 1ST_READ.BIN (%016llX; this one is %016llX)",
               (unsigned long long)h.bin_hash, (unsigned long long)g_bin_hash);
        return 0;
    }
    uint8_t *body = (uint8_t *)malloc((size_t)h.stored_size);
    uint8_t *raw = (h.flags & SS_FLAG_RLE) ? (uint8_t *)malloc((size_t)h.raw_size) : body;
    int ok = body && raw && fread(body, 1, (size_t)h.stored_size, f) == h.stored_size;
    fclose(f);
    if (ok && (h.flags & SS_FLAG_RLE)) ok = rle_decode(body, h.stored_size, raw, h.raw_size) == 0;
    if (ok && hash64(raw, h.raw_size) != h.payload_hash) ok = 0;
    if (raw != body) free(body);
    if (!ok) {
        free(raw);
        refuse(path, "the file is damaged (payload check failed)");
        return 0;
    }
    /* the call chains must be rebuildable by this build's generated code */
    char why[1024];
    if (!peek_fibers(raw, h.raw_size, h.version, &g_set, why, sizeof why) || !chains_fit(&g_set, why, sizeof why)) {
        free(raw);
        refuse(path, "%s", why);
        return 0;
    }
    free(g_load_buf);
    g_load_buf = raw;
    g_load_len = h.raw_size;
    g_load_version = h.version;
    fprintf(stderr, "[savestate] read %s (format %u, vblank %llu, %.1f MiB) in %.0f ms%s\n", path, h.version,
            (unsigned long long)h.vblank, h.raw_size / 1048576.0, ss_now_ms() - t0,
            h.gen_id != GEN_ID() ? "; written by a build with other generated code: its call chains are "
                                   "rebuilt from guest state" : "");
    return 1;
}

/* apply the state read by read_file and continue from it (does not return
 * unless the game's main function does) */
/* the running game's state, taken at the safe point just before a load: if
 * the loaded state does not fit after all (a section of another length), the
 * game continues from here instead of stopping */
static ss_io g_undo;

static int apply(sh4_ctx *c, uint8_t *buf, size_t len, uint32_t version, int script, char *err, size_t en) {
    sh4rt_fiber_ss_reset(c);
    memset(g_stk, 0, sizeof g_stk);
    memset(sh4rt_ss_in_poll, 0, sizeof sh4rt_ss_in_poll);
    sh4rt_ss_resuming = 0;
    g_skip_point = 0;
    ss_io io;
    memset(&io, 0, sizeof io);
    io.loading = 1;
    io.version = version;
    io.buf = buf;
    io.len = io.sec_end = len;
    io.c = c;
    all_io(&io, c, script);
    if (!io.failed && io.pos != io.len) ss_fail(&io, "trailing data");
    if (io.failed) snprintf(err, en, "%s", io.err);
    return !io.failed;
}

void cheats_state_loaded(void);            /* hostopt.h */
void traprumble_state_loaded(void);
void maple_input_state_loaded(sh4_ctx *c);

static void roll_drop_all(void);
static void apply_and_run(sh4_ctx *c) {
    double t0 = ss_now_ms();
    char err[160];
    int ok = apply(c, g_load_buf, g_load_len, g_load_version, g_load_script, err, sizeof err);
    free(g_load_buf);
    g_load_buf = NULL;
    g_load_script = 0;
    int quick = g_load_quick;
    g_load_quick = 0;
    if (ok && quick) {
        fprintf(stderr, "[savestate] message: Quick save loaded\n");
#ifdef _WIN32
        overlay_save_indicator(1, "Quick save loaded");
#endif
    }
    if (!ok) {
        if (!g_undo.buf) fatal("the state does not fit this build: %s", err);
        refuse(g_load_path, "it does not fit this build (%s; SS_LAYOUT not bumped?): the game continues", err);
        if (!apply(c, g_undo.buf, g_undo.len, SS_VERSION, 0, err, sizeof err))
            fatal("cannot return to the game after a failed load: %s", err);
    }
    free(g_undo.buf);
    memset(&g_undo, 0, sizeof g_undo);

    log_fibers("load");
    /* when the next poll comes matters (a masked interrupt is re-checked
     * then): exactly as saved */
    c->next_event = g_saved_next_event;

    /* rebuild the parked fibers; they run nothing of the guest's */
    sh4_ctx regs = *c;
    for (int k = 0; k < g_nfibs; k++)
        if (g_fibs[k].kind != FIB_MAIN) sh4rt_fiber_ss_spawn(c, g_fibs[k].idx, &g_fibs[k].d);
    regs.ram = c->ram;
    *c = regs;
    sh4rt_fp_resync(c);

    const ss_fib *m = NULL;
    for (int k = 0; k < g_nfibs; k++)
        if (g_fibs[k].kind == FIB_MAIN) m = &g_fibs[k];
    if (!m || !m->n) fatal("the state has no main chain");
    sh4_func bottom = sh4_lookup(m->fr[0].entry);
    if (!bottom) fatal("no function at 0x%08X", m->fr[0].entry);
    fprintf(stderr, "[savestate] loaded: vblank %llu, cycle %llu, %d parked fiber%s rebuilt, %.0f ms\n",
            (unsigned long long)holly_raise_count(0, 3), (unsigned long long)c->cycles, g_nfibs - 1,
            g_nfibs == 2 ? "" : "s", ss_now_ms() - t0);
    /* host-side state of the old timeline: the player-free tracking, the
     * spot-hint heartbeat, the host motors (resynced with the loaded game's
     * rumble player) */
    cheats_state_loaded();
    traprumble_state_loaded();
    maple_input_state_loaded(c);
    roll_drop_all();   /* the replay snapshots in memory are of the old timeline */
    if (ok) replay_base_loaded(g_load_path, holly_raise_count(0, 3), c->cycles);   /* the replay tape's base (replay.h) */
    /* a load in the first seconds of a session (a quick load, a load at
     * start): the pipeline warm-up finishes first (at most ~2 s; the sound is
     * faded for the load anyway, and the pacing restarts at the next vblank) */
    if (ok) pvr_vk_warmup_wait();
    g_desc = m;
    g_desc_k = 0;
    sh4rt_ss_resuming = 1;
    bottom(c);
}

/* ------------------------------------------------------------------------
 * Requests and the safe point
 * ---------------------------------------------------------------------- */
#define MAX_ENV_SAVES 16
#define SS_GIVE_UP 150u   /* vblanks (2.5 s) a player's save / load or a bug report's save waits for a safe point */
#define SS_CARD_WAIT 1800u   /* vblanks (30 s) a save waits at most for the game's memory card save to end */
static struct { char path[1024]; uint64_t v, expire; } g_env_saves[MAX_ENV_SAVES];   /* expire: 0 never */
static int g_nenv;
/* after_save: queued behind a save (g_req_next moved up), or asked for while
 * a player save was being written: a load is cancelled if that save was not
 * written (review round 2 N9, round 3 R3-7) */
typedef struct { int pending, load, from_script, quick, backup, after_save; char path[1024]; } ss_req;
/* the request for the next safe point; a load asked for while a save waits
 * is queued behind it in g_req_next instead of replacing it (review M8: F5
 * then F9 before a safe point lost the save and loaded the older state) */
static ss_req g_req, g_req_next;
static int g_probe;
static uint64_t g_points, g_waits;
static jmp_buf g_restart;
static int g_restart_armed;

/* quick saves from before the game had its name (oldnames.c), once a run */
void sh4rt_ss_old_names(const char *dir) {
    static char done[1024];
    if (!strcmp(done, dir)) return;
    snprintf(done, sizeof done, "%s", dir);
    oldname_states(dir);
}

static void quick_path(char *out, size_t cap) {
    const char *dir = getenv("ILLBLEED_SAVESTATE_DIR");
    char d[1024];
    if (dir && *dir) {
        snprintf(d, sizeof d, "%s", dir);
    } else {
        const char *vmu = getenv("ILLBLEED_VMU");
        if (vmu && *vmu) {
            snprintf(d, sizeof d, "%s", vmu);
        } else {
#ifdef _WIN32
            GetModuleFileNameA(NULL, d, (DWORD)sizeof d);
            char *s = strrchr(d, '\\');
            size_t at = s ? (size_t)(s + 1 - d) : 0;
            snprintf(d + at, sizeof d - at, "saves\\x");
#else
            snprintf(d, sizeof d, "saves/x");
#endif
        }
        char *s = strrchr(d, '\\'), *s2 = strrchr(d, '/');
        if (s2 > s) s = s2;
        if (s) *s = 0;
        else snprintf(d, sizeof d, ".");
    }
#ifdef _WIN32
    CreateDirectoryA(d, NULL);
#else
    host_mkdir(d);
#endif
    sh4rt_ss_old_names(d);
    snprintf(out, cap, "%s" HOST_SEP "quicksave%s", d, game_state_ext());
}

static int g_ss_interactive;   /* a window: player requests wait for a busy writer */
void sh4rt_ss_set_interactive(int on) { g_ss_interactive = on; }

static int g_backup_k;   /* the quick-save backup loaded last (Shift+F9), 0 none */

/* where a new request goes: behind a waiting save (a load must not drop it;
 * anything asked for after that replaces what was queued behind it), else
 * the request slot itself (the newer request wins, as always) */
static ss_req *req_slot(int load) {
    int save_waits = g_req.pending && !g_req.load;
    if (save_waits && (load || g_req_next.pending)) {
        fprintf(stderr, "[savestate] queued behind the waiting save\n");
        return &g_req_next;
    }
    return &g_req;
}

/* a player's request while a save still waits for its safe point: said, not
 * queued (it gives up after SS_GIVE_UP vblanks; F9 presses queued behind a
 * save that never came, D2 build 2) */
static int player_waits_for_save(int from_script) {
    if (from_script || !(g_req.pending && !g_req.load)) return 0;
    const char *m = "The quick save is still waiting for a moment to save - try again";
    fprintf(stderr, "[savestate] message: %s\n", m);
#ifdef _WIN32
    overlay_message(m);
#endif
    return 1;
}

static int g_ss_stopped;   /* the game stopped responding (sh4rt_ss_stopped): saves refused, loads recover */

void sh4rt_ss_request(int load, const char *path, int from_script) {
    /* a save never replaces a load still waiting for its safe point: the
     * save would move the state about to be loaded to backup 1 (Back + LB,
     * then RB; F9 then F5) */
    if (!load && ((g_req.pending && g_req.load) || (g_req_next.pending && g_req_next.load))) {
        fprintf(stderr, "[savestate] save of %s not taken: a load is waiting for the next safe point\n",
                path ? path : "the quick save");
        return;
    }
    if (g_ss_stopped && !load) {   /* F5 (or the pad's) while stopped: no safe point will come */
        const char *m = "Can't quick save: the game stopped responding (F9 loads your quick save)";
        fprintf(stderr, "[savestate] message: %s\n", m);
#ifdef _WIN32
        overlay_message(m);
#endif
        return;
    }
    if (player_waits_for_save(from_script)) return;
    ss_req *r = req_slot(load);
    r->pending = 1;
    r->load = load;
    r->from_script = from_script;
    r->quick = !path;
    r->backup = 0;
    r->after_save = load && g_player_writing;   /* F5, then F9 while it is written (R3-7) */
    if (path) snprintf(r->path, sizeof r->path, "%s", path);
    else { quick_path(r->path, sizeof r->path); g_backup_k = 0; }
    fprintf(stderr, "[savestate] %s %s at the next safe point\n", load ? "load" : "save", r->path);
    if (!load && !path) qs_meta_capture(g_c);   /* a quick save: the picture now (qsmeta.h) */
}

int sh4rt_ss_peek(const char *path, uint64_t *vblank, uint64_t *cycles) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    ss_header h;
    int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, SS_MAGIC, 8);
    fclose(f);
    if (ok) {
        *vblank = h.vblank;
        *cycles = h.cycles;
    }
    return ok;
}

int sh4rt_ss_pending(void) { return g_req.pending || g_req_next.pending; }
/* the writer posts its result before it clears g_player_writing */
int sh4rt_ss_player_busy(void) { return g_req.pending || g_req_next.pending || g_player_writing || g_post_ready; }

/* Quick saves off (hostopt quick_saves; Original): the player's save-anywhere
 * keys and buttons, and the input script's `quick` items that stand for them,
 * only say so.  Asked by each caller before sh4rt_ss_request /
 * sh4rt_ss_load_backup, so the developer tools (ILLBLEED_SAVESTATE /
 * LOADSTATE, script items with a file) and bug reports
 * (sh4rt_ss_save_queued) are never affected. */
#define QUICK_OFF_MSG "Quick saves are off (Settings > Saves)"
#define QUICK_NONE_MSG "Quick saves aren't available in this game yet"
/* this build has safe points (the generated code's resume sites): without
 * them a save or load request would wait for ever (D2 before
 * config/d2/savestate.txt: F9 waited, and the bug reporter waited 60 s) */
int sh4rt_ss_available(void) { return SITE_COUNT() != 0; }
int sh4rt_ss_quick_allowed(void) {
    if (!sh4rt_ss_available()) {
        fprintf(stderr, "[savestate] message: " QUICK_NONE_MSG "\n");
#ifdef _WIN32
        overlay_message(QUICK_NONE_MSG);
#endif
        return 0;
    }
    if (g_hostopt.quick_saves) return 1;
    fprintf(stderr, "[savestate] message: " QUICK_OFF_MSG "\n");
#ifdef _WIN32
    overlay_message(QUICK_OFF_MSG);
#endif
    return 0;
}

/* a save of its own (bug reports): queued with the ILLBLEED_SAVESTATE saves,
 * taken at the first safe point, so a later F5 / F9 / script request (the
 * single g_req) cannot replace it */
int sh4rt_ss_save_queued(const char *path) {
    if (!sh4rt_ss_available()) {
        fprintf(stderr, "[savestate] no save state of %s: this game has no safe points yet\n", path);
        return 0;
    }
    if (g_nenv >= MAX_ENV_SAVES) {
        fprintf(stderr, "[savestate] cannot queue a save of %s: %d saves already wait\n", path, g_nenv);
        return 0;
    }
    snprintf(g_env_saves[g_nenv].path, sizeof g_env_saves[0].path, "%s", path);
    g_env_saves[g_nenv].v = 0;
    g_env_saves[g_nenv].expire = holly_raise_count(0, 3) + SS_GIVE_UP;   /* the report waits as long */
    g_nenv++;
    fprintf(stderr, "[savestate] save %s at the next safe point\n", path);
    return 1;
}

void sh4rt_ss_quick_backup_path(int k, char *out, size_t cap) {
    char q[1024];
    quick_path(q, sizeof q);
    if (k <= 0) snprintf(out, cap, "%s", q);
    else backup_name(q, k, out, cap);
}

/* Shift+F9 / `loadstate quick-backup`: only queued here.  Which backup it is
 * (and its time) is decided at the safe point after the save writer has
 * finished (resolve_backup), since a quick save still being written rotates
 * every backup one place on; resolved at the key press, the message named
 * the backup that moved away. */
int sh4rt_ss_load_backup(int from_script) {
    if (player_waits_for_save(from_script)) return 0;
    ss_req *r = req_slot(1);
    r->pending = 1;
    r->load = 1;
    r->from_script = from_script;
    r->quick = 0;
    r->backup = 1;
    r->after_save = g_player_writing != 0;
    r->path[0] = 0;
    fprintf(stderr, "[savestate] load the next quick-save backup at the next safe point\n");
    return 1;
}

/* the safe point, writer joined: the next older backup after the one loaded
 * last into g_req.path; 0 if there is none */
static int resolve_backup(void) {
    for (int i = 1; i <= SS_QUICK_BACKUPS; i++) {
        int k = (g_backup_k + i - 1) % SS_QUICK_BACKUPS + 1;
        char p[1100];
        sh4rt_ss_quick_backup_path(k, p, sizeof p);
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        fclose(f);
        snprintf(g_req.path, sizeof g_req.path, "%s", p);
        g_backup_k = k;
        fprintf(stderr, "[savestate] quick-save backup %d: %s\n", k, p);
#ifdef _WIN32
        char m[160], when[32] = "";
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(p, GetFileExInfoStandard, &fa)) {
            FILETIME lt;
            SYSTEMTIME st;
            FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt);
            FileTimeToSystemTime(&lt, &st);
            snprintf(when, sizeof when, ", saved %02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
        }
        snprintf(m, sizeof m, "Loading quick-save backup %d%s (Shift+F9 again: older)", k, when);
        overlay_message(m);
#endif
        return k;
    }
    fprintf(stderr, "[savestate] no quick-save backups yet (each F5 keeps the previous quick save)\n");
#ifdef _WIN32
    overlay_message("No quick-save backups yet: each F5 keeps the previous quick save");
#endif
    return 0;
}

static void probe_print(sh4_ctx *c, int ok, const char *why) {
    fprintf(stderr, "[ss] point #%llu v=%llu sp=0x%08X: %s\n", (unsigned long long)g_points,
            (unsigned long long)holly_raise_count(0, 3), c->r[15], ok ? "safe" : why);
    for (int k = 0; ok && k < g_nfibs; k++) {
        const ss_fib *o = &g_fibs[k];
        fprintf(stderr, "[ss]   fiber %d %s lvl %d:", o->idx,
                o->kind == FIB_MAIN ? "main" : o->kind == FIB_SY ? "shinobi" : "setjmp", o->lvl);
        for (int j = 0; j < o->n; j++) fprintf(stderr, " %08X@%08X", o->fr[j].entry, o->fr[j].site);
        if (o->kind == FIB_JMP) fprintf(stderr, " [slot buf %08X ret %08X]", o->slot_buf, o->slot_ret);
        fprintf(stderr, "\n");
    }
    sh4rt_fiber_describe(stderr);
}

/* the safe point, g_req a load: F5 then F9 (or Shift+F9) before the save was
 * taken or while it was written.  If that save was not written, the load
 * would bring back an older state than the player just saved: it is
 * cancelled (1), and said so. */
static int load_after_failed_save(void) {
    if (!(g_req.load && g_req.after_save)) return 0;
    g_req.after_save = 0;
    writer_join();
    if (!g_write_failed) return 0;
    fprintf(stderr, "[savestate] load cancelled: the save before it was not written\n");
    char m[sizeof g_post_msg];
    if (g_post_ready)   /* the save's own "SAVE NOT WRITTEN (...): why", not yet shown */
        snprintf(m, sizeof m, "%.*s. The load after it was cancelled.", (int)sizeof m - 40, g_post_msg);
    else
        snprintf(m, sizeof m, "The load was cancelled: the save before it was not written");
    post_result(m, 0);
    show_posted();
    return 1;
}

/* unit tests (test_savestate): the request rules without a game.  writing /
 * failed stand for the writer thread's state; the check takes the pending
 * request as the safe point would (1 = the load was cancelled) and clears it. */
void sh4rt_ss_test_writer(int writing, int failed) {
    g_player_writing = writing;
    g_write_failed = failed;
}
int sh4rt_ss_test_req(void) { return g_req.pending ? (g_req.load ? 1 : 2) : 0; }
/* the safe-point check on the call-chain records as they are now (c at the
 * safe point's entry), with the boot frame at boot_sp / boot_pr; the
 * records of every fiber are cleared first when reset */
int sh4rt_ss_test_collect(sh4_ctx *c, uint32_t boot_sp, uint32_t boot_pr, int reset, char *why, size_t wn) {
    if (reset) {
        memset(g_stk, 0, sizeof g_stk);
        return 1;
    }
    g_boot_sp = boot_sp;
    g_boot_pr = boot_pr;
    why[0] = 0;
    return collect(c, why, wn);
}
int sh4rt_ss_test_load_check(void) {
    int r = g_req.pending && load_after_failed_save();
    memset(&g_req, 0, sizeof g_req);
    memset(&g_req_next, 0, sizeof g_req_next);
    return r;
}

void cheats_safe_point(sh4_ctx *c);   /* cheats.c (hostopt.h): RAM writes at the per-frame safe point */
static void ss_point(sh4_ctx *c, uint32_t entry);
/* the per-frame safe point runs host code (the assists, the writer thread,
 * file I/O, the overlay's messages) inside guest code: the guest FP mode is
 * checked after it, as after an entry hook (oracle.c sh4rt_hook; review
 * round 3 R3-8).  A load does not come back here: it resyncs the mode. */
void sh4rt_ss_point(sh4_ctx *c, uint32_t entry) {
    sh4rt_stack_drift_point(c, entry);   /* coverage.h: R15 at the safe point (a log line only) */
    ss_point(c, entry);
    sh4rt_fp_check(c);
}
/* ---- the rolling replay snapshots (savestate.h sh4rt_ss_roll_*) ----
 * Every ILLBLEED_REPLAY_SNAPSHOT_SECONDS (60; 0 = off) of game time, at a
 * safe point with no request waiting, the state is serialised into one of
 * two buffers kept in memory (no file, no coding: the copy only) and marked
 * as a replay base (replay.h), so a bug report long after the last save or
 * load still has a replay.  The buffers are kept between snapshots (their
 * pages stay committed: no page faults on the next one).  A report lends the
 * one its tape starts from to its worker thread, which codes and writes it
 * (sh4rt_ss_roll_write); a lent buffer is not overwritten.  A load drops
 * them (another timeline); a replay never takes them. */
#define SS_ROLLS 2
#define SS_ROLL_QUIET 180u   /* vblanks of input at rest before a snapshot (3 s) */
typedef struct {
    ss_io io;
    ss_header h;
    int valid;
    int stale;             /* lent across a load: of the old timeline, dropped once returned (roll_point) */
    volatile long lent;    /* the report's worker has it */
} ss_roll;
static ss_roll g_roll[SS_ROLLS];
static uint64_t g_roll_v;  /* vblank of the last snapshot (or of the run's start / a load) */
static int g_roll_period = -1;   /* vblanks; 0 = off */
static double g_roll_ms_max;
#define SS_ROLL_CAP (48u << 20)   /* each buffer (ss_put's first size; a state is ~35 MiB) */
static volatile long g_roll_ready;   /* the buffers are allocated and their pages touched */

/* off the emulation thread: the buffers' pages committed before the first
 * snapshot (touching 2 x 48 MiB on the emulation thread added ~9,000 page
 * faults, 26 ms instead of 12-20, to each of the first two) */
#ifdef _WIN32
static DWORD WINAPI roll_prefault(LPVOID arg) {
    (void)arg;
#else
static void roll_prefault_run(void) {
#endif
    const size_t cap = ss_test_snapshot_oom() ? (size_t)1 << 20 : SS_ROLL_CAP;
    for (int i = 0; i < SS_ROLLS; i++) {
        uint8_t *b = (uint8_t *)malloc(cap);
        if (!b) break;
        for (size_t k = 0; k < cap; k += 4096) ((volatile uint8_t *)b)[k] = 1;   /* not memset 0: malloc + memset 0 can become calloc, which touches nothing */
        g_roll[i].io.buf = b;
        g_roll[i].io.cap = cap;
    }
#ifdef _WIN32
    InterlockedExchange(&g_roll_ready, 1);
    return 0;
#else
    g_roll_ready = 1;
#endif
}

#ifdef _WIN32
#define ROLL_LENT_GET(r) InterlockedCompareExchange(&(r)->lent, 0, 0)
#define ROLL_LENT_SET(r, x) InterlockedExchange(&(r)->lent, (x))
#else
#define ROLL_LENT_GET(r) __atomic_load_n(&(r)->lent, __ATOMIC_SEQ_CST)
#define ROLL_LENT_SET(r, x) __atomic_store_n(&(r)->lent, (x), __ATOMIC_SEQ_CST)
#endif

/* a load: every snapshot is of the old timeline.  One lent to a report's
 * worker stays as it is until returned, marked stale: it is never lent or
 * matched again, and roll_point drops it once returned (code review D2-1
 * L3: it stayed valid with the old timeline's vblank, so the "older one"
 * rule kept rotating only the other slot until the new timeline passed it) */
static void roll_drop_all(void) {
    for (int i = 0; i < SS_ROLLS; i++) {
        if (!ROLL_LENT_GET(&g_roll[i])) g_roll[i].valid = 0;
        else g_roll[i].stale = 1;
    }
    g_roll_v = holly_raise_count(0, 3);
}
static int roll_live(const ss_roll *r) { return r->valid && !r->stale; }

static void roll_point(sh4_ctx *c, uint32_t entry) {
    if (g_roll_period < 0) {
        const char *e = getenv("ILLBLEED_REPLAY_SNAPSHOT_SECONDS");
        int s = e && *e ? atoi(e) : 60;
        g_roll_period = s > 0 ? s * 60 : 0;
        g_roll_v = holly_raise_count(0, 3);
        if (g_roll_period) {
#ifdef _WIN32
            HANDLE th = CreateThread(NULL, 64 * 1024, roll_prefault, NULL, 0, NULL);
            if (th) {
                SetThreadPriority(th, THREAD_PRIORITY_LOWEST);
                CloseHandle(th);
            } else roll_prefault(NULL);
#else
            roll_prefault_run();
#endif
        }
    }
    if (!g_roll_ready) return;
    if (!g_roll_period || replay_playing()) return;
    uint64_t v = holly_raise_count(0, 3);
    if (v < g_roll_v) g_roll_v = v;   /* another timeline (a load) */
    if (v - g_roll_v < (uint64_t)g_roll_period) return;
    /* only with the player's input at rest for a while and the game's assists
     * at rest: their host-side state (a camera offset, a turn under way) is not
     * in a state, and a replay starts them as a load leaves them */
    if (!replay_input_quiet(SS_ROLL_QUIET)) return;
    if (game_ops()->host_at_rest && !game_ops()->host_at_rest(c)) return;
    /* the slot: an empty one, else the older one not lent (none without a
     * buffer: the prefault's allocation failed, and ss_put would allocate
     * 48 MiB here on the emulation thread) */
    ss_roll *r = NULL;
    for (int i = 0; i < SS_ROLLS; i++) {
        ss_roll *s = &g_roll[i];
        if (ROLL_LENT_GET(s) || !s->io.buf) continue;
        if (s->stale) s->valid = s->stale = 0;   /* returned since the load that made it stale */
        if (!r || !s->valid || (r->valid && s->h.vblank < r->h.vblank)) r = s;
        if (!s->valid) break;
    }
    if (!r) return;   /* both with reports' workers (or no memory): next time */
    double t0 = ss_now_ms();
    char why[256];
    if (!collect(c, why, sizeof why)) return;   /* not a safe point for a state: the next one */
    g_point = entry;   /* where a load resumes (as for F5; the state records it) */
    r->valid = 0;
    ss_io *io = &r->io;
    uint8_t *buf = io->buf;
    size_t cap = io->cap;
    memset(io, 0, sizeof *io);
    io->buf = buf;
    io->cap = cap;
    io->c = c;
    io->version = SS_VERSION;
    io->soft = 1;
    all_io(io, c, 0);
    if (io->failed) {   /* out of memory: no snapshot this time; the game goes on (code review D2-1 L7) */
        static int logged;
        if (logged++ < 3)
            fprintf(stderr, "[savestate] replay snapshot at vblank %llu skipped: %s\n", (unsigned long long)v, io->err);
        g_roll_v = v;
        return;
    }
    ss_header *hp = &r->h;
    memset(hp, 0, sizeof *hp);
    memcpy(hp->magic, SS_MAGIC, 8);
    hp->version = SS_VERSION;
    hp->layout = SS_LAYOUT;
    hp->gen_id = GEN_ID();
    hp->bin_hash = g_bin_hash;
    hp->raw_size = io->len;
    hp->vblank = v;
    hp->cycles = c->cycles;
    r->valid = 1;
    g_roll_v = v;
    replay_base_snapshot(hp->vblank, hp->cycles);
    double ms = ss_now_ms() - t0;
    int first = g_roll_ms_max == 0.0;
    if (ms > g_roll_ms_max) g_roll_ms_max = ms;
    if (first || ms >= 10.0 || getenv("ILLBLEED_REPLAY_SNAPSHOT_LOG"))
        fprintf(stderr, "[savestate] replay snapshot in memory at vblank %llu: %.1f MiB, %.2f ms holding the emulation "
                        "(at most %.2f so far)\n", (unsigned long long)v, io->len / 1048576.0, ms, g_roll_ms_max);
}

void *sh4rt_ss_roll_lend(uint64_t vblank, uint64_t cycles) {
    for (int i = 0; i < SS_ROLLS; i++) {
        ss_roll *r = &g_roll[i];
        if (roll_live(r) && !ROLL_LENT_GET(r) && r->h.vblank == vblank && r->h.cycles == cycles) {
            ROLL_LENT_SET(r, 1);
            return r;
        }
    }
    return NULL;
}

int sh4rt_ss_roll_has(uint64_t vblank, uint64_t cycles) {
    for (int i = 0; i < SS_ROLLS; i++) {
        ss_roll *r = &g_roll[i];
        if (roll_live(r) && !ROLL_LENT_GET(r) && r->h.vblank == vblank && r->h.cycles == cycles) return 1;
    }
    return 0;
}

/* the report's worker: the lent snapshot as a state file (coded as F5's) */
int sh4rt_ss_roll_write(void *lent, const char *path) {
    ss_roll *r = (ss_roll *)lent;
    if (!r) return 0;
    ss_header h = r->h;
    const uint8_t *body = r->io.buf;
    size_t body_n = r->io.len;
    h.payload_hash = hash64(body, body_n);
    ss_io z;
    memset(&z, 0, sizeof z);
    z.cap = body_n / 4 + 4096;
    z.buf = (uint8_t *)malloc(z.cap);
    if (z.buf) {
        rle_encode(body, body_n, &z);
        h.flags |= SS_FLAG_RLE;
        body = z.buf;
        body_n = z.len;
    }
    h.stored_size = body_n;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(&h, sizeof h, 1, f) == 1 && fwrite(body, 1, body_n, f) == body_n;
    if (f && fclose(f) != 0) ok = 0;
    if (ok) ok = move_over(tmp, path);
    if (!ok) remove(tmp);
    free(z.buf);
    return ok;
}

void sh4rt_ss_roll_return(void *lent) {
    if (lent) ROLL_LENT_SET((ss_roll *)lent, 0);
}

/* the safe point, a quick save waiting (a bug report's state and ILLBLEED_SAVESTATE's are taken at once): hold it back while the game writes to a memory card (1).  Loaded later, a state
 * from the middle of a card save would go on with the write, but its card is out then (maple_vmu.c): the write is
 * cut off.  A card that never rests: after SS_CARD_WAIT the save is taken all the same. */
static uint64_t g_card_since;   /* vblank the wait began + 1 (0: none) */
static int card_holds(uint64_t v) {
    if (!vmu_cards_busy()) { g_card_since = 0; return 0; }
    if (!g_card_since || v + 1 < g_card_since) {
        g_card_since = v + 1;
        fprintf(stderr, "[savestate] vblank %llu: the game is saving to a memory card: the save waits\n",
                (unsigned long long)v);
    }
    return v + 1 - g_card_since < SS_CARD_WAIT;
}
int sh4rt_ss_test_card_holds(uint64_t v) { return card_holds(v); }

static uint64_t g_wait_since;   /* vblank a player's request began to wait (0: none) */
static void ss_point(sh4_ctx *c, uint32_t entry) {
    if (game_ops()->safe_point) game_ops()->safe_point(c);   /* the game's own (gamedesc.h; Illbleed: its assists) */
    show_posted();   /* the save writer's failure, in the window (host only) */
    if (g_skip_point) { g_skip_point = 0; return; }
    if (!g_req.pending && !g_nenv) roll_point(c, entry);
    if (!g_req.pending && !g_nenv && !g_probe) return;
    uint64_t v = holly_raise_count(0, 3);
    int env = -1;
    for (int i = 0; i < g_nenv; i++)
        if (v >= g_env_saves[i].v && (env < 0 || g_env_saves[i].v < g_env_saves[env].v)) env = i;
    g_points++;
    int probe_now = g_probe && g_points % (uint64_t)g_probe == 0;
    if (!g_req.pending && env < 0 && !probe_now) return;
    char why[1024] = "";
    int ok = collect(c, why, sizeof why);
    if (probe_now) probe_print(c, ok, why);
    if (!g_req.pending && env < 0) return;
    if (!ok) {
        if (g_waits++ % 600 == 0)
            fprintf(stderr, "[savestate] vblank %llu: not a safe point yet: %s\n", (unsigned long long)v, why);
        /* give up rather than wait for ever (D2 build 2: F5 waited, and each F9
         * queued behind it): a player's request after SS_GIVE_UP vblanks
         * (scripts and ILLBLEED_SAVESTATE keep waiting: tests want the state),
         * a bug report's save at its expiry */
        if (g_req.pending && !g_req.from_script) {
            if (!g_wait_since) g_wait_since = v;
            if (v - g_wait_since >= SS_GIVE_UP) {
                const char *m = g_req.load ? "Can't quick load here - try again in a moment"
                                           : "Can't quick save here - try again in a moment";
                fprintf(stderr, "[savestate] vblank %llu: gave up: %s (%s)\n", (unsigned long long)v, m, why);
#ifdef _WIN32
                overlay_message(m);
#endif
                g_req.pending = g_req_next.pending = 0;
                g_wait_since = 0;
            }
        } else g_wait_since = 0;
        for (int i = 0; i < g_nenv;)
            if (g_env_saves[i].expire && v >= g_env_saves[i].expire) {
                fprintf(stderr, "[savestate] vblank %llu: gave up on the save of %s: no safe point\n",
                        (unsigned long long)v, g_env_saves[i].path);
                g_env_saves[i] = g_env_saves[--g_nenv];
            } else i++;
        return;
    }
    g_waits = 0;
    g_wait_since = 0;
    g_point = entry;
    if (env >= 0) {
        save_file(c, g_env_saves[env].path, 0, 0);
        g_env_saves[env] = g_env_saves[--g_nenv];
    }
    /* a player's save or load (F5 / F9) while the last save is still being
     * written: wait for the writer at a later safe point instead of here
     * (joining it held the emulation for the rest of the write, ~65 ms: an
     * audio underrun).  Only with a window: headless runs (scripts, tests)
     * keep their exact safe point. */
    if (g_req.pending && g_ss_interactive && !g_req.from_script && writer_busy()) return;
    if (g_req.pending && !g_req.load && card_holds(v)) return;
    if (g_req.pending) {
        g_req.pending = 0;
        if (load_after_failed_save()) return;
        if (g_req.backup) {   /* Shift+F9: which backup, now that no save is rotating them */
            g_req.backup = 0;
            writer_join();
            if (!resolve_backup()) return;
        }
        if (!g_req.load) {
            save_file(c, g_req.path, g_req.quick, 1);
            if (g_req_next.pending) {   /* the request that waited behind it: at the next safe point */
                g_req = g_req_next;
                g_req_next.pending = 0;
                g_req.after_save = 1;
            }
        } else if (read_file(g_req.path)) {
            g_load_script = g_req.from_script;
            g_load_quick = g_req.quick;
            if (!g_restart_armed) fatal("no restart point");
            /* the game as it is now, to continue from if the state does not fit */
            free(g_undo.buf);
            memset(&g_undo, 0, sizeof g_undo);
            g_undo.c = c;
            g_undo.version = SS_VERSION;
            all_io(&g_undo, c, 0);
            longjmp(g_restart, 1);   /* unwind the main host stack to sh4rt_ss_run */
        }
    }
}

/* ---- a load after the game stopped responding (savestate.h) ----
 * The stop (pvr_display.c stopped_loop) runs inside a vblank event, maybe on
 * a parked fiber's stack and inside an interrupt handler, and no safe point
 * comes again.  A load replaces everything a safe point would have kept:
 * apply() resets the fibers, the per-frame records, the scheduler's
 * in-events and interrupt nesting (sh4rt_sched_state_io) and every module's
 * state; the host side of the stop is put back by host_reset.  The longjmp
 * to the restart point runs on the main fiber (sh4rt_fiber_call_on_main), as
 * every load's does: there it unwinds the same kind of frames (translated
 * code, the scheduler, the display's vblank), none holding a lock. */
int sh4rt_ss_load_waiting(void) {
    return (g_req.pending && g_req.load) || (g_req_next.pending && g_req_next.load);
}

static void restart_jump(void) { longjmp(g_restart, 1); }

void sh4rt_ss_stopped(void) {
    g_ss_stopped = 1;
    if (g_req.pending && !g_req.load) {   /* F5 (then F9): the stuck game is not saved, a load queued behind goes on */
        fprintf(stderr, "[savestate] the save of %s is dropped: the game stopped responding\n", g_req.path);
        g_req.pending = 0;
        if (g_req_next.pending) {
            g_req = g_req_next;
            g_req_next.pending = 0;
            g_req.after_save = 0;
        }
    }
    g_wait_since = 0;
}

int sh4rt_ss_recover(sh4_ctx *c, void (*host_reset)(void)) {
    (void)c;
    sh4rt_ss_stopped();   /* an F5 pressed while stopped */
    if (!g_req.pending || !g_req.load) return 0;
    g_req.pending = 0;
    g_wait_since = 0;
    writer_join();
    if (load_after_failed_save()) return 0;
    if (g_req.backup) {
        g_req.backup = 0;
        if (!resolve_backup()) return 0;
    }
    if (!read_file(g_req.path)) return 0;
    if (!g_restart_armed) fatal("no restart point");
    /* the stop's bug report has its own save queued (taken at the next safe
     * point): that point would now be in the loaded game */
    for (int i = 0; i < g_nenv;)
        if (g_env_saves[i].expire) {
            fprintf(stderr, "[savestate] the report's save of %s is dropped (the game stopped)\n", g_env_saves[i].path);
            g_env_saves[i] = g_env_saves[--g_nenv];
        } else {
            i++;
        }
    g_load_script = g_req.from_script;
    g_load_quick = g_req.quick;
    /* no state to go back to if it does not fit: the stuck game's fibers are
     * not a resumable chain (apply_and_run then ends the run, as at start) */
    free(g_undo.buf);
    memset(&g_undo, 0, sizeof g_undo);
    fprintf(stderr, "[savestate] the game stopped responding: loading %s (stopped on host fiber %d)\n", g_req.path,
            sh4rt_fiber_idx);
    g_ss_stopped = 0;
    if (host_reset) host_reset();
    sh4rt_fiber_call_on_main(restart_jump);
    return 0;   /* not reached */
}

static uint64_t hash_file(const char *path) {
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    uint64_t h = 1469598103934665603ull;
    static uint8_t b[65536];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) h = (h ^ hash64(b, n)) * 1099511628211ull;
    fclose(f);
    return h;
}

void sh4rt_ss_run(sh4_ctx *c, const char *binary_path, void (*boot)(sh4_ctx *c)) {
    g_c = c;
    g_boot_sp = c->r[15];
    g_boot_pr = c->pr;
    g_bin_hash = hash_file(binary_path);
    const char *e = getenv("ILLBLEED_SS_PROBE");
    g_probe = e ? atoi(e) : 0;
    e = getenv("ILLBLEED_SAVESTATE");   /* file@vblank[;file@vblank...] */
    while (e && *e && g_nenv < MAX_ENV_SAVES) {
        const char *semi = strchr(e, ';');
        size_t n = semi ? (size_t)(semi - e) : strlen(e);
        char item[1100];
        snprintf(item, sizeof item, "%.*s", (int)(n < sizeof item ? n : sizeof item - 1), e);
        char *at = strrchr(item, '@');
        if (at && at != item) {
            *at = 0;
            snprintf(g_env_saves[g_nenv].path, sizeof g_env_saves[0].path, "%s", item);
            g_env_saves[g_nenv].v = strtoull(at + 1, NULL, 0);
            fprintf(stderr, "[savestate] will save %s at the first safe point from vblank %llu\n",
                    g_env_saves[g_nenv].path, (unsigned long long)g_env_saves[g_nenv].v);
            g_nenv++;
        } else {
            fprintf(stderr, "[savestate] ILLBLEED_SAVESTATE item '%s' is not <file>@<vblank>\n", item);
        }
        e = semi ? semi + 1 : NULL;
    }
    g_restart_armed = 1;
    if (setjmp(g_restart)) {   /* a load at a safe point (state already read) */
        apply_and_run(g_c);
        return;
    }
    const char *ls = getenv("ILLBLEED_LOADSTATE");
    if (ls && *ls) {
        if (!read_file(ls)) fatal("cannot load %s", ls);
        apply_and_run(c);
        return;
    }
    boot(c);
}
