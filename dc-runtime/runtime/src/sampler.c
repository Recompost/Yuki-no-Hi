/* Built-in sampling profiler for the emulation thread (host-side only, off by
 * default).  ILLBLEED_SAMPLE_PROF=<file> starts a thread that, every
 * ILLBLEED_SAMPLE_US microseconds (default 500), suspends the emulation
 * thread, takes its context and a copy of the top of its stack, resumes it,
 * and records its instruction pointer and the return address one frame up
 * (RtlVirtualUnwind on the copy).  At exit the samples are symbolised
 * with dbghelp (build with /Z7 and link /DEBUG for names) and written as two
 * tables, by function and by (function <- caller), most samples first.
 * Needs no admin rights and no external profiler; the cost is ~2-5 us per
 * sample on the sampled thread. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#pragma comment(lib, "dbghelp.lib")

#define NSLOT (1u << 20)
typedef struct { uint64_t ip, ret; } sample_t;
static sample_t *g_s;
static volatile LONG g_n;
static HANDLE g_target;
static volatile int g_stop;
static const char *g_out;
static DWORD g_period_us = 500;

/* The caller of the sampled frame, as stallwatch.c walks: while the thread is
 * suspended only its context and a copy of its stack from rsp are taken
 * (VirtualQuery and ReadProcessMemory take no user-mode lock); the copy is
 * unwound after ResumeThread.  RtlLookupFunctionEntry takes the loader's
 * function-table lock, so calling it with the thread suspended could wait
 * forever on a lock the thread held (code review D2-1 L10).
 *
 * A function with a frame register (alloca, big or aligned frames:
 * UNWIND_INFO's FrameRegister) is unwound from that register's value, and the
 * suspended thread's value can be anything (0 after a fiber switch or in
 * generated code): RtlVirtualUnwind then read 0 + offset and crashed the game
 * (the stall watch's walk did so in Yuki no Hi 0.5.5 work, commit a115d19).  Such a
 * frame, an rsp outside committed memory or a register outside the copy gives
 * 0 (no caller).  Registers that point into the copied range are moved into
 * the copy; reads past the copied part land in zeroed padding. */
#define SP_COPY (32u << 10)
#define SP_PAD (1u << 20)
static uint8_t *g_stk;      /* SP_COPY + SP_PAD, the sampler thread's own */
static size_t g_stk_dirty;

/* while suspended: the stack from ctx->Rsp (at most SP_COPY bytes of its
 * committed region) into g_stk; the bytes copied */
static size_t sampler_copy_stack(const CONTEXT *ctx) {
    if (!g_stk) return 0;
    if (g_stk_dirty) { memset(g_stk, 0, g_stk_dirty); g_stk_dirty = 0; }
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t sp = (uintptr_t)ctx->Rsp;
    if (!sp || !VirtualQuery((LPCVOID)sp, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return 0;
    uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    size_t len = end - sp < SP_COPY ? end - sp : SP_COPY;
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)sp, g_stk, len, &got)) return 0;
    g_stk_dirty = got;
    return got;
}

/* after resume: the caller from the copy (len bytes of the stack at ctx->Rsp) */
static uint64_t sampler_caller(const CONTEXT *ctx, size_t len) {
    if (!g_stk || len < 8) return 0;
    const uintptr_t lo = (uintptr_t)ctx->Rsp, clo = (uintptr_t)g_stk, chi = clo + len;
    const intptr_t delta = (intptr_t)(clo - lo);
    CONTEXT uc = *ctx;
#define SP_MOVE(r) do { if ((uintptr_t)(r) >= lo && (uintptr_t)(r) < lo + len) (r) = (DWORD64)((intptr_t)(r) + delta); } while (0)
    SP_MOVE(uc.Rsp); SP_MOVE(uc.Rbp); SP_MOVE(uc.Rbx); SP_MOVE(uc.Rsi); SP_MOVE(uc.Rdi);
    SP_MOVE(uc.R12); SP_MOVE(uc.R13); SP_MOVE(uc.R14); SP_MOVE(uc.R15);
#undef SP_MOVE
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(ctx->Rip, &base, NULL);
    if (!rf) {   /* leaf function: the return address is at RSP */
        DWORD64 r;
        memcpy(&r, g_stk, 8);
        return r;
    }
    const uint8_t *ui = (const uint8_t *)(uintptr_t)(base + rf->UnwindData);
    unsigned freg = ui[3] & 15u;
    if (freg) {
        uintptr_t fv = (uintptr_t)(&uc.Rax)[freg];
        if (fv < clo || fv >= chi) return 0;
    }
    PVOID hd;
    DWORD64 ef;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx->Rip, rf, &uc, &hd, &ef, NULL);
    return uc.Rip;
}

/* test_stallwatch: the sampler's caller of a context of the test's choosing
 * (its stack copied as a sample copies it) */
uint64_t sampler_test_caller(const void *ctx) {
    if (!g_stk) g_stk = (uint8_t *)calloc(1, SP_COPY + SP_PAD);
    const CONTEXT *c = (const CONTEXT *)ctx;
    return sampler_caller(c, sampler_copy_stack(c));
}

static DWORD WINAPI sampler_thread(LPVOID arg) {
    (void)arg;
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!g_stop && (uint32_t)g_n < NSLOT) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)g_period_us * 10;
        if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
        else Sleep(1);
        if (SuspendThread(g_target) == (DWORD)-1) break;
        CONTEXT ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        /* nothing that takes a user-mode lock until ResumeThread */
        const int have = GetThreadContext(g_target, &ctx) != 0;
        const size_t len = have ? sampler_copy_stack(&ctx) : 0;
        ResumeThread(g_target);
        if (have) {
            sample_t s = {ctx.Rip, 0};
            /* the caller: an unwind caught mid fiber switch (or in code
             * without matching unwind data) can read a bad stack address,
             * which must not end the game; the sample then has no caller
             * (SEH: clang-cl / MSVC; other compilers unwind unguarded) */
#ifdef _MSC_VER
            __try {
#else
            {
#endif
                s.ret = sampler_caller(&ctx, len);
#ifdef _MSC_VER
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                s.ret = 0;
            }
#else
            }
#endif
            g_s[g_n] = s;
            InterlockedIncrement(&g_n);
        }
    }
    return 0;
}

typedef struct { char name[96]; uint64_t n; } agg_t;
static int cmp_agg(const void *a, const void *b) {
    uint64_t x = ((const agg_t *)a)->n, y = ((const agg_t *)b)->n;
    return x < y ? 1 : x > y ? -1 : 0;
}
static void symname(HANDLE p, uint64_t a, char *out, size_t n) {
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *si = (SYMBOL_INFO *)buf;
    memset(buf, 0, sizeof buf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 255;
    DWORD64 d = 0;
    if (SymFromAddr(p, a, &d, si)) snprintf(out, n, "%s", si->Name);
    else snprintf(out, n, "0x%llx", (unsigned long long)a);
}
static int add(agg_t **t, int *nt, int *cap, const char *name) {
    for (int i = 0; i < *nt; i++)
        if (!strcmp((*t)[i].name, name)) { (*t)[i].n++; return i; }
    if (*nt == *cap) {
        int nc = *cap ? *cap * 2 : 4096;
        agg_t *nt2 = (agg_t *)realloc(*t, (size_t)nc * sizeof(agg_t));
        if (!nt2) return -1;   /* out of memory: this name not counted (the table as it is) */
        *t = nt2;
        *cap = nc;
    }
    snprintf((*t)[*nt].name, sizeof (*t)[*nt].name, "%s", name);
    (*t)[*nt].n = 1;
    return (*nt)++;
}
static void sampler_report(void) {
    if (!g_s) return;
    g_stop = 1;
    Sleep(5);
    LONG n = g_n;
    HANDLE p = GetCurrentProcess();
    /* ILLBLEED_SAMPLE_RAW=<file>: every sample's address as an RVA in the exe
     * (0 = elsewhere), one hex number per line, for line-level attribution
     * (llvm-symbolizer --obj=illbleed.exe at 0x140000000 + RVA) */
    const char *raw = getenv("ILLBLEED_SAMPLE_RAW");
    if (raw && raw[0]) {
        FILE *r = fopen(raw, "w");
        if (r) {
            uint64_t base = (uint64_t)(uintptr_t)GetModuleHandleW(NULL);
            IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(uintptr_t)(base + (uint64_t)((IMAGE_DOS_HEADER *)(uintptr_t)base)->e_lfanew);
            uint64_t size = nt->OptionalHeader.SizeOfImage;
            for (LONG i = 0; i < n; i++) {
                uint64_t ip = g_s[i].ip;
                fprintf(r, "%llx\n", (unsigned long long)(ip >= base && ip < base + size ? ip - base : 0));
            }
            fclose(r);
        }
    }
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(p, NULL, TRUE);
    agg_t *f = NULL, *fc = NULL;
    int nf = 0, cf = 0, nfc = 0, cfc = 0;
    for (LONG i = 0; i < n; i++) {
        char a[96], b[96], ab[200];
        symname(p, g_s[i].ip, a, sizeof a);
        add(&f, &nf, &cf, a);
        symname(p, g_s[i].ret, b, sizeof b);
        snprintf(ab, sizeof ab, "%.60s <- %.60s", a, b);
        add(&fc, &nfc, &cfc, ab);
    }
    qsort(f, (size_t)nf, sizeof *f, cmp_agg);
    qsort(fc, (size_t)nfc, sizeof *fc, cmp_agg);
    FILE *o = fopen(g_out, "w");
    if (o) {
        fprintf(o, "# %ld samples every %lu us of the emulation thread\n# by function\n", (long)n, (unsigned long)g_period_us);
        for (int i = 0; i < nf && i < 4000; i++)
            fprintf(o, "%8llu %6.2f%%  %s\n", (unsigned long long)f[i].n, 100.0 * (double)f[i].n / (double)n, f[i].name);
        fprintf(o, "# by function <- caller\n");
        for (int i = 0; i < nfc && i < 1000; i++)
            fprintf(o, "%8llu %6.2f%%  %s\n", (unsigned long long)fc[i].n, 100.0 * (double)fc[i].n / (double)n, fc[i].name);
        fclose(o);
        fprintf(stderr, "[sampler] %ld samples -> %s\n", (long)n, g_out);
    }
    SymCleanup(p);
}

/* called on the emulation thread */
void sampler_start(void) {
    g_out = getenv("ILLBLEED_SAMPLE_PROF");
    if (!g_out || !g_out[0]) return;
    const char *e = getenv("ILLBLEED_SAMPLE_US");
    if (e && atoi(e) >= 50) g_period_us = (DWORD)atoi(e);
    g_s = (sample_t *)malloc(NSLOT * sizeof *g_s);
    if (!g_s) return;
    g_stk = (uint8_t *)calloc(1, SP_COPY + SP_PAD);   /* none: samples without callers */
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_target,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    CreateThread(NULL, 0, sampler_thread, NULL, 0, NULL);
    atexit(sampler_report);
    fprintf(stderr, "[sampler] sampling the emulation thread every %lu us -> %s\n", (unsigned long)g_period_us, g_out);
}
/* drop what was sampled so far (e.g. the boot) */
void sampler_reset(void) { if (g_s) InterlockedExchange(&g_n, 0); }
#else
void sampler_start(void) {}
void sampler_reset(void) {}
#endif
