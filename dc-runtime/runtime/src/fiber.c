/* Guest setjmp/longjmp across stacks, on host fibers.
 *
 * The SDK's fiber libraries switch guest stacks with setjmp/longjmp (backup
 * library, rfiber.c) or with a saved frame and RTE (Shinobi, sg_syf2.src).
 * Recompiled code keeps guest call frames on the host stack, so a guest stack
 * switch has to become a host stack switch: every guest stack in use runs on
 * a host fiber of its own.
 *
 *  - A call to the guest setjmp (SH4_SETJMP in sh4.h) runs it, then takes a
 *    host setjmp in the caller's frame, recorded in a slot keyed by the guest
 *    jmp_buf with the guest SP and return address and the current fiber.
 *  - sh4rt_longjmp replaces the guest longjmp.  It restores the registers the
 *    way longjmp.src does, then resumes at the saved return address:
 *      a slot on this fiber        -> host longjmp to it;
 *      a slot on another fiber     -> switch to that fiber, which does the
 *                                     host longjmp itself;
 *      no slot, PC = a function    -> a new fiber (a fresh guest stack) that
 *                                     runs it; on hardware the RTS lands on
 *                                     the entry with PR = the entry, so a
 *                                     return runs it again.
 *
 * Guest jmp_buf layout (SHC setjmp.src): +0 R15, +4 R14, +8 PR, +12..+48
 * R13..R4, +52..+64 R3..R0, +68 MACH, +72 MACL, +76 GBR, +80..+140 FR0..FR15,
 * +144 FPUL, +148 FPSCR.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh4.h"
#include "sh4rt.h"

#define MAX_SLOTS 64
#define MAX_FIBERS 32
#define FIBER_STACK (4u << 20)   /* reserve; recompiled frames are larger than the guest's */

/* ---- host fibers: create, switch, delete --------------------------------
 * Windows: real fibers.  They must stay: longjmp unwinds there, and the
 * unwinder checks the stack limits that only SwitchToFiber keeps current.
 * Elsewhere (AArch64, docs/PORTABILITY.md): a stack and a saved stack
 * pointer, switched by hf_swap below (the AAPCS64 callee-saved registers).
 * The host FP mode (FPCR) is per thread there, not per fiber; switch_to
 * re-applies the guest's after every switch either way. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define HF_CALL WINAPI
static void *hf_convert_thread(void) { return ConvertThreadToFiber(NULL); }
static void *hf_create(void (HF_CALL *fn)(void *), void *arg) { return CreateFiberEx(64u << 10, FIBER_STACK, 0, fn, arg); }
static void hf_switch(void *h) { SwitchToFiber(h); }
static void hf_delete(void *h) { DeleteFiber(h); }
static unsigned long hf_error(void) { return GetLastError(); }
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
#include <errno.h>
#define HF_CALL
typedef struct hf {
    void *sp;          /* saved stack pointer while switched away */
    void *stack;       /* NULL for the thread's own stack */
} hf;
static hf *g_hf_cur;
/* hf_swap(&save_sp, new_sp): push x19-x30 and d8-d15 (160 bytes), save sp,
 * load the other sp, pop its registers, return into it.  A new fiber's frame
 * holds x19 = fn, x20 = arg, x30 = hf_entry, which calls fn(arg). */
void sh4rt_hf_swap(void **save_sp, void *new_sp);
void sh4rt_hf_entry(void);
__asm__(
    ".text\n"
    ".balign 16\n"
    ".global sh4rt_hf_swap\n"
    ".hidden sh4rt_hf_swap\n"
    ".type sh4rt_hf_swap, %function\n"
    "sh4rt_hf_swap:\n"
    "    sub  sp, sp, #160\n"
    "    stp  x19, x20, [sp, #0]\n"
    "    stp  x21, x22, [sp, #16]\n"
    "    stp  x23, x24, [sp, #32]\n"
    "    stp  x25, x26, [sp, #48]\n"
    "    stp  x27, x28, [sp, #64]\n"
    "    stp  x29, x30, [sp, #80]\n"
    "    stp  d8,  d9,  [sp, #96]\n"
    "    stp  d10, d11, [sp, #112]\n"
    "    stp  d12, d13, [sp, #128]\n"
    "    stp  d14, d15, [sp, #144]\n"
    "    mov  x2, sp\n"
    "    str  x2, [x0]\n"
    "    mov  sp, x1\n"
    "    ldp  x19, x20, [sp, #0]\n"
    "    ldp  x21, x22, [sp, #16]\n"
    "    ldp  x23, x24, [sp, #32]\n"
    "    ldp  x25, x26, [sp, #48]\n"
    "    ldp  x27, x28, [sp, #64]\n"
    "    ldp  x29, x30, [sp, #80]\n"
    "    ldp  d8,  d9,  [sp, #96]\n"
    "    ldp  d10, d11, [sp, #112]\n"
    "    ldp  d12, d13, [sp, #128]\n"
    "    ldp  d14, d15, [sp, #144]\n"
    "    add  sp, sp, #160\n"
    "    ret\n"
    ".size sh4rt_hf_swap, .-sh4rt_hf_swap\n"
    ".balign 16\n"
    ".global sh4rt_hf_entry\n"
    ".hidden sh4rt_hf_entry\n"
    ".type sh4rt_hf_entry, %function\n"
    "sh4rt_hf_entry:\n"
    "    mov  x0, x20\n"
    "    blr  x19\n"
    "    brk  #0\n"            /* a fiber function never returns */
    ".size sh4rt_hf_entry, .-sh4rt_hf_entry\n");
static void *hf_convert_thread(void) {
    hf *h = (hf *)calloc(1, sizeof *h);
    g_hf_cur = h;
    return h;
}
static void *hf_create(void (*fn)(void *), void *arg) {
    hf *h = (hf *)calloc(1, sizeof *h);
    if (!h) return NULL;
    h->stack = malloc(FIBER_STACK);
    if (!h->stack) { free(h); return NULL; }
    uintptr_t top = ((uintptr_t)h->stack + FIBER_STACK) & ~(uintptr_t)15;
    uint64_t *frame = (uint64_t *)(top - 160);
    memset(frame, 0, 160);
    frame[0] = (uint64_t)(uintptr_t)fn;                    /* x19 */
    frame[1] = (uint64_t)(uintptr_t)arg;                   /* x20 */
    frame[11] = (uint64_t)(uintptr_t)&sh4rt_hf_entry;      /* x30 */
    h->sp = frame;
    return h;
}
static void hf_switch(void *to) {
    hf *from = g_hf_cur;
    g_hf_cur = (hf *)to;
    sh4rt_hf_swap(&from->sp, ((hf *)to)->sp);
}
static void hf_delete(void *p) {   /* never the current fiber */
    hf *h = (hf *)p;
    if (!h) return;
    free(h->stack);
    free(h);
}
static unsigned long hf_error(void) { return (unsigned long)errno; }
#else
#error "fiber.c: no host fiber implementation for this platform (docs/PORTABILITY.md)"
#endif

typedef struct host_fiber {
    void *handle;
    uint32_t stack_top;   /* guest SP it was started with */
    uint32_t entry;
    int live;
    /* Shinobi fibers: the guest record (SYS_FBR_INFO) this host fiber runs,
     * the token written to record->sp when it switched away, and the guest
     * registers it had then */
    uint32_t syrec, sytoken;
    sh4_ctx regs;
    int fresh_sy;         /* started by sy_switch: set registers from the frame */
    int ss_resume;        /* rebuilt by a save-state load (savestate.c) */
    int ss_preempt, ss_poll_n;   /* switched away by an interrupt's delayed switch, in sh4_poll round n */
} host_fiber;

typedef struct jslot {
    uint32_t buf, sp, ret;
    host_fiber *owner;
    jmp_buf jb;
    int used;
} jslot;

static jslot g_slots[MAX_SLOTS];
static host_fiber g_fibers[MAX_FIBERS];
static host_fiber g_main;
static host_fiber *g_cur;
static jslot *g_pending;       /* slot the fiber being switched to must resume */
static sh4_ctx *g_ctx;
static uint64_t g_switches, g_starts;
int sh4rt_fiber_idx;   /* current host fiber: 0 main, 1 + index in g_fibers (savestate.c) */

static void ensure_main(void) {
    if (g_cur) return;
    g_main.handle = hf_convert_thread();
    if (!g_main.handle) {
        fprintf(stderr, "[fiber] could not start the main fiber (%lu)\n", hf_error());
        exit(1);
    }
    g_main.live = 1;
    g_cur = &g_main;
    sh4rt_fiber_idx = 0;
}

jmp_buf *sh4_setjmp_slot(sh4_ctx *c, uint32_t buf) {
    ensure_main();
    jslot *s = NULL, *free_s = NULL;
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (g_slots[i].used && g_slots[i].buf == buf) { s = &g_slots[i]; break; }
        if (!g_slots[i].used && !free_s) free_s = &g_slots[i];
    }
    if (!s) s = free_s;
    if (!s) {
        fprintf(stderr, "[fiber] out of setjmp slots (buf 0x%08X)\n", buf);
        exit(1);
    }
    s->used = 1;
    s->buf = buf;
    s->sp = c->r[15];
    s->ret = c->pr;
    s->owner = g_cur;
    return &s->jb;
}

/* Resume a slot on the fiber that owns it (the current one). */
static void resume_here(jslot *s) {
    longjmp(s->jb, 1);
}

static void (*g_main_call)(void);   /* sh4rt_fiber_call_on_main: run on the main fiber when it resumes */

static void switch_to(host_fiber *f) {
    g_switches++;
    g_cur = f;
    sh4rt_fiber_idx = f == &g_main ? 0 : (int)(f - g_fibers) + 1;
    hf_switch(f->handle);
    sh4rt_fiber_idx = g_cur == &g_main ? 0 : (int)(g_cur - g_fibers) + 1;
    /* back on this fiber.  Each fiber has its own host FP mode: re-apply the
     * guest's, which another fiber may have changed meanwhile. */
    sh4rt_fp_resync(g_ctx);
    if (g_main_call && g_cur == &g_main) {   /* asked from another fiber: never returns */
        void (*fn)(void) = g_main_call;
        g_main_call = NULL;
        fn();
    }
    /* someone switched to us to resume one of our slots? */
    if (g_pending) {
        jslot *s = g_pending;
        g_pending = NULL;
        resume_here(s);
    }
}

static void sy_fresh_start(sh4_ctx *c, host_fiber *f);
static void sy_returned(host_fiber *f);
void sh4rt_ss_fiber_main(sh4_ctx *c, int idx);   /* savestate.c */
void sh4rt_ss_fiber_reset(int idx);

static void HF_CALL fiber_main(void *param) {
    host_fiber *f = (host_fiber *)param;
    sh4rt_fp_resync(g_ctx);   /* a new fiber starts in the host default FP mode */
    sh4rt_log_stack_guarantee();   /* per fiber: the crash report's stack after an overflow (logfile.c) */
    if (f->ss_resume) {       /* save-state load: rebuild the call chain it was parked in */
        f->ss_resume = 0;
        sh4rt_ss_fiber_main(g_ctx, (int)(f - g_fibers) + 1);   /* returns when its entry returns */
        if (f->fresh_sy) sy_returned(f);
    } else if (f->fresh_sy) {
        sy_fresh_start(g_ctx, f);
        return;   /* not reached */
    }
    for (;;) {
        sh4_ctx *c = g_ctx;
        c->pr = f->entry;
        sh4_call(c, f->entry);
        /* RTS to PR = entry: the entry runs again (see header) */
    }
}

static host_fiber *new_fiber(uint32_t entry, uint32_t sp) {
    host_fiber *f = NULL;
    /* a guest stack reused for a new fiber: the old host fiber is dead */
    for (int i = 0; i < MAX_FIBERS; i++)
        if (g_fibers[i].live && g_fibers[i].stack_top == sp && &g_fibers[i] != g_cur) {
            f = &g_fibers[i];
            hf_delete(f->handle);
            f->live = 0;
            for (int k = 0; k < MAX_SLOTS; k++)
                if (g_slots[k].used && g_slots[k].owner == f) g_slots[k].used = 0;
            break;
        }
    for (int i = 0; !f && i < MAX_FIBERS; i++)
        if (!g_fibers[i].live) f = &g_fibers[i];
    if (!f) {
        fprintf(stderr, "[fiber] out of host fibers\n");
        exit(1);
    }
    f->entry = entry;
    f->stack_top = sp;
    f->syrec = f->sytoken = 0;
    f->fresh_sy = 0;
    f->ss_resume = 0;
    sh4rt_ss_fiber_reset((int)(f - g_fibers) + 1);
    f->handle = hf_create(fiber_main, f);
    if (!f->handle) {
        fprintf(stderr, "[fiber] could not create a fiber (%lu)\n", hf_error());
        exit(1);
    }
    f->live = 1;
    g_starts++;
    return f;
}

void sh4rt_longjmp(sh4_ctx *c) {
    ensure_main();
    g_ctx = c;
    const uint32_t b = c->r[4];
    uint32_t val = c->r[5];
    /* registers, as longjmp.src restores them */
    for (int i = 0; i < 16; i++) c->fr[i].u = RD32(b + 80 + 4 * i);
    c->fpul = RD32(b + 144);
    sh4_set_fpscr(c, RD32(b + 148));
    c->gbr = RD32(b + 76);
    c->macl = RD32(b + 72);
    c->mach = RD32(b + 68);
    c->r[1] = RD32(b + 60);
    c->r[2] = RD32(b + 56);
    c->r[3] = RD32(b + 52);
    for (int r = 5; r <= 13; r++) c->r[r] = RD32(b + 4 * (16 - r));   /* R5 @44 ... R13 @12 */
    c->r[14] = RD32(b + 4);
    c->r[4] = RD32(b + 48);
    c->r[15] = RD32(b + 0);
    c->pr = RD32(b + 8);
    c->r[0] = val ? val : 1;

    jslot *s = NULL;
    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used && g_slots[i].buf == b) { s = &g_slots[i]; break; }
    if (s && s->sp == c->r[15] && s->ret == c->pr) {
        if (s->owner == g_cur) resume_here(s);
        g_pending = s;
        switch_to(s->owner);
        fprintf(stderr, "[fiber] internal: switch returned without resuming\n");
        exit(1);
    }
    if (sh4_lookup(c->pr)) {
        host_fiber *f = new_fiber(c->pr, c->r[15]);
        g_pending = NULL;
        switch_to(f);
        fprintf(stderr, "[fiber] internal: switch returned without resuming\n");
        exit(1);
    }
    fprintf(stderr, "[fiber] longjmp(0x%08X) to PC 0x%08X SP 0x%08X: no live setjmp "
                    "there and not a function entry\n", b, c->pr, c->r[15]);
    exit(1);
}

void sh4rt_fiber_stats(uint64_t *switches, uint64_t *starts) {
    *switches = g_switches;
    *starts = g_starts;
}


/* ------------------------------------------------------------------------
 * Shinobi fibers (sg_syfb.c / sg_syf2.src)
 *
 * syFbrSwitchToFiber[2](next) saves every register in a frame on the current
 * stack, stores that SP in the current record, makes `next` current and
 * restores the frame at next->sp with RTE.  Here the switch is a host fiber
 * switch: the current host fiber keeps its registers in host memory and
 * writes a token into the record's sp (only "non-null" matters to the
 * guest); a record whose sp is not a token of ours holds a frame
 * syFbrCreateFiberMain built, so it gets a new host fiber started from it.
 *
 * syFbrDelayedSwitchToFiber[2](next), called by an interrupt handler,
 * patches the interrupted context so the interrupt returns into the switch.
 * Here it records `next`, and the scheduler calls sh4rt_fiber_irq_exit()
 * after the handler's RTE, which switches then.
 *
 * Frame from syFbrCreateFiberMain (top = stack + size): FPUL top-4,
 * FPSCR -8, PR -12, MACL -16, MACH -20, GBR -24, SPC (entry) -28, SSR -32,
 * R14 -36/-40, Rn (n <= 13) at -(40 + 4*(14-n)): R4 (arg) -80.
 * ---------------------------------------------------------------------- */
extern const uint32_t sh4rt_addr_sygFbrCurrent;   /* config/hle.txt binding */
#define SY_NO_FIBER 0xFFFFFFFFu

static uint32_t g_sy_delayed;     /* requested by a delayed switch, 0 = none */
static uint64_t g_sy_switches, g_sy_starts;
static uint32_t g_sy_token = 0x8CFF0000u;   /* last token written to a record (guest-visible) */

static void sy_fresh_start(sh4_ctx *c, host_fiber *f) {
    const uint32_t top = f->stack_top;
    uint32_t sr = RD32(top - 32);
    for (int n = 0; n <= 13; n++) c->r[n] = RD32(top - (40 + 4 * (14 - n)));
    c->r[14] = RD32(top - 36);
    c->r[15] = top;
    c->gbr = RD32(top - 24);
    c->mach = RD32(top - 20);
    c->macl = RD32(top - 16);
    c->pr = RD32(top - 12);
    c->fpul = RD32(top - 4);
    sh4_set_sr(c, sr);
    sh4_set_fpscr(c, RD32(top - 8));
    sh4rt_fp_resync(c);
    for (int i = 0; i < 16; i++) c->fr[i].u = c->xf[i].u = 0;
    sh4_call(c, f->entry);
    sy_returned(f);
}

static void sy_returned(host_fiber *f) {
    fprintf(stderr, "[fiber] Shinobi fiber 0x%08X (entry 0x%08X) returned; parking it\n",
            f->syrec, f->entry);
    for (;;) {   /* on hardware it would RTS to PR = 0; never resume */
        f->sytoken = 0;
        switch_to(&g_main);
    }
}

static void copy_regs(sh4_ctx *dst, const sh4_ctx *src) {
    uint8_t *ram = dst->ram;
    uint64_t cycles = dst->cycles, next = dst->next_event;
    int64_t cpi_d = dst->cpi_d;   /* the running cost (framepace.c), not the fiber's last */
    *dst = *src;
    dst->ram = ram;
    dst->cycles = cycles;
    dst->next_event = next;
    dst->cpi_d = cpi_d;
}

static void sy_switch(sh4_ctx *c, uint32_t next) {
    ensure_main();
    g_ctx = c;
    const uint32_t cur_addr = sh4rt_addr_sygFbrCurrent;
    const uint32_t cur = RD32(cur_addr);
    if (next == cur) return;
    g_sy_switches++;
    if (getenv("ILLBLEED_FIBER_TRACE") && g_sy_switches < 40)
        fprintf(stderr, "[fiber] sy switch #%llu cur=0x%08X (sp 0x%08X) -> next=0x%08X (sp 0x%08X) data=0x%08X pr=0x%08X irq=%d\n",
                (unsigned long long)g_sy_switches, cur, cur != SY_NO_FIBER ? RD32(cur) : 0, next, RD32(next), RD32(next + 4), c->pr, sh4rt_irq_nest());

    /* save this fiber's registers and mark its record in use */
    host_fiber *me = g_cur;
    copy_regs(&me->regs, c);
    if (cur != SY_NO_FIBER) {
        me->syrec = cur;
        me->sytoken = (g_sy_token += 0x10);
        WR32(cur, me->sytoken);
    }
    WR32(cur_addr, next);

    const uint32_t sp = RD32(next);
    host_fiber *to = NULL;
    for (int i = 0; i < MAX_FIBERS && !to; i++)
        if (g_fibers[i].live && g_fibers[i].syrec == next && g_fibers[i].sytoken == sp)
            to = &g_fibers[i];
    if (!to && g_main.syrec == next && g_main.sytoken == sp) to = &g_main;

    if (to) {
        to->sytoken = 0;
        switch_to(to);
    } else {
        /* a frame from syFbrCreateFiberMain: SP = top - 65 words */
        const uint32_t top = sp + 65 * 4;
        const uint32_t entry = RD32(top - 28);
        if (!sh4_lookup(entry)) {
            fprintf(stderr, "[fiber] switch to Shinobi fiber 0x%08X: sp 0x%08X is neither a "
                            "suspended fiber nor a new frame (entry 0x%08X)\n", next, sp, entry);
            exit(1);
        }
        host_fiber *f = new_fiber(entry, top);
        f->fresh_sy = 1;
        f->syrec = next;
        f->sytoken = 0;
        g_sy_starts++;
        switch_to(f);
    }
    /* resumed: our registers come back (R15, SR, FPSCR, everything) */
    copy_regs(c, &me->regs);
    sh4_set_fpscr(c, me->regs.fpscr);   /* resync the host rounding mode */
}

void sh4rt_syfbr_switch(sh4_ctx *c) {   /* syFbrSwitchToFiber[2] */
    sy_switch(c, c->r[4]);
}

void sh4rt_syfbr_delayed_switch(sh4_ctx *c) {   /* syFbrDelayedSwitchToFiber[2] */
    if (sh4rt_irq_nest() > 0) {
        g_sy_delayed = c->r[4];
        return;
    }
    static unsigned warned;
    if (warned++ < 4)
        fprintf(stderr, "[fiber] delayed switch to 0x%08X outside an interrupt: switching now\n",
                c->r[4]);
    sy_switch(c, c->r[4]);
}

void sh4rt_fiber_irq_exit(sh4_ctx *c) {
    if (!g_sy_delayed || sh4rt_irq_nest() > 0) return;
    uint32_t next = g_sy_delayed;
    g_sy_delayed = 0;
    extern int sh4rt_poll_n;   /* sched.c */
    ensure_main();
    host_fiber *me = g_cur;
    me->ss_preempt = 1;        /* parked inside sh4_poll (savestate.c) */
    me->ss_poll_n = sh4rt_poll_n;
    sy_switch(c, next);
    me->ss_preempt = 0;
}

void sh4rt_fiber_sy_stats(uint64_t *switches, uint64_t *starts) {
    *switches = g_sy_switches;
    *starts = g_sy_starts;
}

/* ------------------------------------------------------------------------
 * Save states (savestate.c).  At a safe point the main fiber runs and every
 * other host fiber is parked: in sy_switch (a Shinobi fiber: syrec/sytoken
 * set) or in a longjmp away, to be resumed through one of its setjmp slots.
 * A load deletes them all and rebuilds each parked one on a new host fiber
 * that re-enters its guest call chain natively and parks again the same way.
 * ---------------------------------------------------------------------- */
#include "savestate.h"

int sh4rt_fiber_ss_get(int idx, sh4rt_fiber_desc *d) {
    if (idx < 0 || idx > MAX_FIBERS) return 0;
    const host_fiber *f = idx ? &g_fibers[idx - 1] : &g_main;
    d->live = f->live || idx == 0;
    d->entry = f->entry;
    d->stack_top = f->stack_top;
    d->syrec = f->syrec;
    d->sytoken = f->sytoken;
    d->fresh_sy = f->fresh_sy;
    d->preempt = f->ss_preempt;
    d->poll_n = f->ss_poll_n;
    d->regs = f->regs;
    d->regs.ram = NULL;
    return 1;
}

int sh4rt_fiber_ss_slot(int i, uint32_t *buf, uint32_t *sp, uint32_t *ret, int *owner) {
    if (i < 0 || i >= MAX_SLOTS) return -1;
    const jslot *s = &g_slots[i];
    if (!s->used) return 0;
    *buf = s->buf;
    *sp = s->sp;
    *ret = s->ret;
    *owner = s->owner == &g_main ? 0 : s->owner ? (int)(s->owner - g_fibers) + 1 : -1;
    return 1;
}

uint32_t *sh4rt_fiber_ss_token(void) { return &g_sy_token; }

const char *sh4rt_fiber_ss_busy(void) {
    if (g_cur && g_cur != &g_main) return "not on the main fiber";
    if (g_pending) return "a longjmp is in flight";
    if (g_sy_delayed) return "a delayed fiber switch is pending";
    return NULL;
}

void sh4rt_fiber_ss_reset(sh4_ctx *c) {
    ensure_main();
    g_ctx = c;
    for (int i = 0; i < MAX_FIBERS; i++)
        if (g_fibers[i].live) {
            hf_delete(g_fibers[i].handle);
            memset(&g_fibers[i], 0, sizeof g_fibers[i]);
        }
    memset(g_slots, 0, sizeof g_slots);
    g_pending = NULL;
    g_sy_delayed = 0;
    g_cur = &g_main;
    sh4rt_fiber_idx = 0;
}

/* savestate.c sh4rt_ss_recover: the restart point's frame is on the main
 * fiber's stack, and a longjmp must not cross stacks (Windows unwinds the
 * frames between, and only on the stack it runs on).  From another fiber the
 * main one is switched to; it is parked in switch_to, which runs fn.  The
 * fiber left behind is never resumed: the load deletes every other fiber. */
void sh4rt_fiber_call_on_main(void (*fn)(void)) {
    ensure_main();
    if (g_cur == &g_main) {
        fn();
    } else {
        fprintf(stderr, "[fiber] to the main fiber from host fiber %d\n", sh4rt_fiber_idx);
        g_main_call = fn;
        g_pending = NULL;
        switch_to(&g_main);
    }
    fprintf(stderr, "[fiber] internal: the call on the main fiber returned\n");
    exit(1);
}

void sh4rt_fiber_ss_set_main(uint32_t syrec, uint32_t sytoken) {
    g_main.syrec = syrec;
    g_main.sytoken = sytoken;
}

void sh4rt_fiber_ss_spawn(sh4_ctx *c, int idx, const sh4rt_fiber_desc *d) {
    if (idx < 1 || idx > MAX_FIBERS) {   /* savestate.c checks the records; never the main fiber */
        fprintf(stderr, "[fiber] internal: no host fiber %d to rebuild\n", idx);
        exit(1);
    }
    host_fiber *f = &g_fibers[idx - 1];
    g_ctx = c;
    f->entry = d->entry;
    f->stack_top = d->stack_top;
    f->syrec = d->syrec;
    f->sytoken = d->sytoken;
    f->fresh_sy = d->fresh_sy;
    f->ss_preempt = d->preempt;
    f->ss_poll_n = d->poll_n;
    f->regs = d->regs;
    f->ss_resume = 1;
    f->handle = hf_create(fiber_main, f);
    if (!f->handle) {
        fprintf(stderr, "[fiber] could not create a fiber (%lu)\n", hf_error());
        exit(1);
    }
    f->live = 1;
    switch_to(f);   /* it runs down its chain and parks: back here */
}

jmp_buf *sh4rt_fiber_ss_rearm(sh4_ctx *c, uint32_t buf, uint32_t sp, uint32_t ret) {
    uint32_t r4 = c->r[4], r15 = c->r[15], pr = c->pr;
    c->r[4] = buf;
    c->r[15] = sp;
    c->pr = ret;
    jmp_buf *jb = sh4_setjmp_slot(c, buf);
    c->r[4] = r4;
    c->r[15] = r15;
    c->pr = pr;
    return jb;
}

void sh4rt_fiber_ss_park_jmp(void) {
    switch_to(&g_main);   /* resumed only by a longjmp to the slot (switch_to does it) */
    fprintf(stderr, "[fiber] internal: rebuilt fiber resumed without a longjmp\n");
    exit(1);
}

void sh4rt_fiber_ss_park_sy(sh4_ctx *c) {
    host_fiber *me = g_cur;
    switch_to(&g_main);   /* until sy_switch picks this record again, as in sy_switch */
    me->ss_preempt = 0;
    copy_regs(c, &me->regs);
    sh4_set_fpscr(c, me->regs.fpscr);
}

/* which host fibers and setjmp slots exist (ILLBLEED_SS_PROBE) */
void sh4rt_fiber_describe(FILE *f) {
    fprintf(f, "[fiber] current=%s delayed=0x%08X main: syrec=0x%08X tok=0x%08X\n",
            g_cur == &g_main ? "main" : g_cur ? "other" : "none", g_sy_delayed, g_main.syrec, g_main.sytoken);
    for (int i = 0; i < MAX_FIBERS; i++)
        if (g_fibers[i].live)
            fprintf(f, "[fiber]  #%d%s entry=0x%08X top=0x%08X syrec=0x%08X tok=0x%08X fresh=%d pr=0x%08X sp=0x%08X\n",
                    i, &g_fibers[i] == g_cur ? " (current)" : "", g_fibers[i].entry, g_fibers[i].stack_top,
                    g_fibers[i].syrec, g_fibers[i].sytoken, g_fibers[i].fresh_sy, g_fibers[i].regs.pr,
                    g_fibers[i].regs.r[15]);
    for (int i = 0; i < MAX_SLOTS; i++)
        if (g_slots[i].used)
            fprintf(f, "[fiber]  slot %d buf=0x%08X sp=0x%08X ret=0x%08X owner=%s\n", i, g_slots[i].buf,
                    g_slots[i].sp, g_slots[i].ret,
                    g_slots[i].owner == &g_main ? "main" : g_slots[i].owner ? "fiber" : "-");
}