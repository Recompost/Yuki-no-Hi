/* test_stallwatch: the stall watch names where the emulation thread waits
 * (stallwatch.c).
 *
 *   1. a thread with a shallow stack (fewer than 8 KiB in use: v0.7.21's
 *      fixed 8-KiB stack read failed there and named nothing past ntdll)
 *      blocks 150 ms in WaitForSingleObject inside a function of this exe;
 *      the report must have the thread Waiting, unwound frames (not the
 *      stack scan), the wait's ntdll export, KERNELBASE's WaitForSingleObject
 *      and a frame in this exe (with the llvm-mingw build, by name)
 *   2. the try-locks: report and hard-fault count work with no sample
 *   3. if this process has a console host of its own (a console it was
 *      started with), GetConsoleWindow with the host suspended: the report
 *      names the console round trip (the v0.7.21 HM10A stall).  Started
 *      without one (ctest's usual case) the part is skipped, not failed.
 *
 * ILLBLEED_STALLWATCH_MS=20 is set before stallwatch_init. */
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <malloc.h>

static int g_fail, g_pass;
#define CHECK(c, ...)                                                            \
    do {                                                                         \
        if (c) g_pass++;                                                         \
        else { g_fail++; printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)

static HANDLE g_ev;
static char g_report[8192];
static double g_work_ms;
static int g_mode;   /* 0: WaitForSingleObject, 1: GetConsoleWindow */

#if defined(_MSC_VER)
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif

static volatile int g_sink;
NOINLINE int sw_test_blocking_wait(void) {
    /* the result is used after the call: no tail call, so this frame is on the stack */
    int r = g_mode == 1 ? GetConsoleWindow() != NULL : (int)WaitForSingleObject(g_ev, 150);
    g_sink = r;
    return g_sink + 1;
}

/* 4: the unwind of a function with a frame register (alloca makes one) whose
 * register holds 0 in the sampled context: the walk must stop, not read
 * 0 + offset (the watcher crashed the game so in bugreport_strip, Yuki no Hi
 * 0.5.5 work: RtlVirtualUnwind reading 0xd8) */
int stallwatch_test_unwind(const void *ctx, uintptr_t lo, size_t len, uintptr_t *out, int max);
uint64_t sampler_test_caller(const void *ctx);   /* sampler.c (ILLBLEED_SAMPLE_PROF): the same frame-register check */
static int g_fr_n_ok, g_fr_n_bad, g_fr_has;
static uint64_t g_sp_ok, g_sp_bad, g_sp_want;
NOINLINE int sw_test_frame_reg(int n) {
    volatile char *p = (volatile char *)_alloca((size_t)n);   /* a frame register (rbp) for this function */
    p[0] = 1;
    static CONTEXT c;
    memset(&c, 0, sizeof c);
    RtlCaptureContext(&c);
    DWORD64 base = 0;
    PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, NULL);
    g_fr_has = fe && (((const uint8_t *)(uintptr_t)(base + fe->UnwindData))[3] & 15u) != 0;
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    size_t len = (size_t)(hi - c.Rsp);
    uintptr_t fr[32];
    g_fr_n_ok = stallwatch_test_unwind(&c, (uintptr_t)c.Rsp, len, fr, 32);
    g_sp_want = g_fr_n_ok >= 2 ? (uint64_t)fr[1] : 0;
    CONTEXT bad = c;
    bad.Rbp = 0;   /* and every other register the frame could use */
    bad.Rbx = bad.Rsi = bad.Rdi = bad.R12 = bad.R13 = bad.R14 = bad.R15 = 0;
    g_fr_n_bad = stallwatch_test_unwind(&bad, (uintptr_t)c.Rsp, len, fr, 32);
    /* 5: the sampler (ILLBLEED_SAMPLE_PROF) unwinds the live stack one frame:
     * the same caller with the real registers, none (and no crash) with 0 */
    g_sp_ok = sampler_test_caller(&c);
    g_sp_bad = sampler_test_caller(&bad);
    return p[0] + g_fr_n_ok;
}

static int64_t qpc(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

/* one interval of work that blocks */
static void interval(void) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    int64_t t0 = qpc();
    stallwatch_work_begin(t0);
    volatile int r = sw_test_blocking_wait();
    (void)r;
    stallwatch_work_end();
    g_work_ms = (double)(qpc() - t0) * 1000.0 / (double)f.QuadPart;
    g_report[0] = 0;
    stallwatch_report(g_report, sizeof g_report, g_work_ms);
}

/* the "emulation thread" (the watch follows the thread of the first
 * stallwatch_work_begin): part 1, then part 3 when main says so.  Default
 * stack size: a 1-MiB reservation with only the used top committed */
static HANDLE g_done1, g_go3;
static volatile LONG g_do3;
static DWORD WINAPI emu(LPVOID arg) {
    (void)arg;
    g_mode = 0;
    /* a short interval first, then 20 ms: the next work start takes the
     * core-speed probe's baseline (~15 ms after the watch started) */
    stallwatch_work_begin(qpc());
    stallwatch_note_fixed(1.0, 2.0);
    stallwatch_work_end();
    Sleep(20);
    interval();
    SetEvent(g_done1);
    WaitForSingleObject(g_go3, 10000);
    if (g_do3) {
        g_mode = 1;
        interval();
    }
    return 0;
}

typedef LONG(NTAPI *proc_fn)(HANDLE);

static DWORD console_host(void) {
    DWORD self = GetCurrentProcessId(), host = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32First(snap, &pe); ok; ok = Process32Next(snap, &pe))
        if (pe.th32ParentProcessID == self &&
            (!_stricmp(pe.szExeFile, "conhost.exe") || !_stricmp(pe.szExeFile, "OpenConsole.exe")))
            host = pe.th32ProcessID;
    CloseHandle(snap);
    return host;
}

int main(void) {
    _putenv("ILLBLEED_STALLWATCH_MS=20");
    stallwatch_init();
    g_ev = CreateEventW(NULL, TRUE, FALSE, NULL);

    /* 1 */
    g_done1 = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_go3 = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE et = CreateThread(NULL, 0, emu, NULL, 0, NULL);
    WaitForSingleObject(g_done1, 10000);
    printf("  %.1f ms: %s\n", g_work_ms, g_report);
    CHECK(g_work_ms >= 140.0, "the wait took %.1f ms", g_work_ms);
    CHECK(strstr(g_report, "Waiting/") != NULL, "the thread is reported Waiting");
    CHECK(strstr(g_report, "(stack scan)") == NULL, "frames from the unwind, not the stack scan");
    CHECK(strstr(g_report, "ntdll!NtWaitForSingleObject+") != NULL, "the wait's ntdll export named");
    CHECK(strstr(g_report, "KERNELBASE!WaitForSingleObject") != NULL || strstr(g_report, "KERNELBASE!WaitForSingleObjectEx") != NULL,
          "KERNELBASE's WaitForSingleObject named");
    CHECK(strstr(g_report, "test_stallwatch") != NULL, "a frame in this exe (the unwind got past the system DLLs)");
    {
        /* the llvm-mingw build keeps a COFF symbol table: the function by name */
        const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)GetModuleHandleW(NULL);
        const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)((const uint8_t *)dos + dos->e_lfanew);
        if (nt->FileHeader.PointerToSymbolTable)
            CHECK(strstr(g_report, "!sw_test_blocking_wait+") != NULL, "this exe's frame named from its symbols");
        else
            printf("  (no COFF symbol table in this build: frames in it are module + offset)\n");
    }

    /* the core-speed line: the probe against its baseline, and the reading */
    CHECK(strstr(g_report, "core speed: probe ") != NULL && strstr(g_report, " us at start (x") != NULL,
          "the report has the core-speed probe against its baseline");
    {
        char t[256];
        double p = stallwatch_core_probe_us(3);
        CHECK(p > 0.5 && p < 5000.0, "the probe takes %.1f us (a tiny fixed workload)", p);
        stallwatch_core_text(t, sizeof t, 80.0, 40.0, 2.0, 1.0);
        CHECK(strstr(t, "x2.00") && strstr(t, "host core is slow"), "probe x2: a slow host core (%s)", t);
        stallwatch_core_text(t, sizeof t, 41.0, 40.0, 1.0, 1.0);
        CHECK(strstr(t, "core speed normal"), "probe and fixed parts x1: the game's work (%s)", t);
        stallwatch_core_text(t, sizeof t, 55.0, 40.0, 2.2, 1.0);
        CHECK(strstr(t, "fixed parts (aica + vblank) 2.20 ms vs typical 1.00 (x2.20)") &&
              strstr(t, "slower than at start"), "fixed parts x2.2 and probe x1.4: slower than at start (%s)", t);
        stallwatch_core_text(t, sizeof t, 40.0, 0.0, 1.0, 1.0);
        CHECK(strstr(t, "no baseline yet"), "no baseline: said so (%s)", t);
    }

    /* 2: under the threshold nothing; hard faults never block */
    char small[64];
    CHECK(stallwatch_report(small, sizeof small, 5.0) == 0, "no report under the threshold");
    uint32_t hard = 0;
    stallwatch_hard_faults(&hard);
    g_pass++;

    /* 3 */
    DWORD host = console_host();
    if (!host) {
        printf("  part 3 skipped: no console host of this process (started without a console)\n");
    } else {
        HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, host);
        proc_fn sus = (proc_fn)(void (*)(void))GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSuspendProcess");
        proc_fn res = (proc_fn)(void (*)(void))GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtResumeProcess");
        if (h && sus && res) {
            sus(h);
            InterlockedExchange(&g_do3, 1);
            SetEvent(g_go3);
            Sleep(150);
            res(h);
            WaitForSingleObject(et, 10000);
            CloseHandle(h);
            printf("  console host %lu suspended 150 ms: %.1f ms: %s\n", (unsigned long)host, g_work_ms, g_report);
            CHECK(g_work_ms >= 100.0, "GetConsoleWindow waited for the suspended console host (%.1f ms)", g_work_ms);
            CHECK(strstr(g_report, "Waiting/Executive") != NULL, "a synchronous I/O wait (Executive)");
            CHECK(strstr(g_report, "ntdll!NtDeviceIoControlFile+") != NULL, "the console round trip: NtDeviceIoControlFile");
            CHECK(strstr(g_report, "GetConsoleWindow") != NULL, "named GetConsoleWindow");
        } else {
            printf("  part 3 skipped: cannot suspend the console host\n");
        }
    }

    /* 4 */
    {
        volatile int sz = 64;
        sw_test_frame_reg(sz);
        if (!g_fr_has) {
            printf("  part 4 skipped: this compiler gave the alloca function no frame register\n");
        } else {
            CHECK(g_fr_n_ok >= 3, "a frame-register function unwinds with its real registers (%d frames)", g_fr_n_ok);
            CHECK(g_fr_n_bad == 1, "its frame register 0: the walk stops at the first frame, no crash (%d frames)", g_fr_n_bad);
            CHECK(g_sp_ok != 0 && g_sp_ok == g_sp_want, "the sampler finds the same caller with the real registers (%llx, the walk's %llx)",
                  (unsigned long long)g_sp_ok, (unsigned long long)g_sp_want);
            CHECK(g_sp_bad == 0, "the sampler: its frame register 0 gives no caller, no crash (%llx)", (unsigned long long)g_sp_bad);
        }
    }

    SetEvent(g_go3);   /* part 3 skipped: the thread ends */
    WaitForSingleObject(et, 10000);
    CloseHandle(et);
    printf("test_stallwatch: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
#else
int main(void) {
    printf("test_stallwatch: x64 Windows only\n");
    return 0;
}
#endif
