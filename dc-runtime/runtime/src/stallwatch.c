/* Stall watch: what the emulation thread is doing while one vblank
 * interval's work runs long (spg.c prints it as a [stallwatch] line).
 *
 * The [spg] / [stall] lines say how long an interval took, which bucket
 * (render, disc, ...) and how much of it the thread ran ("ran", its cycle
 * time against the TSC).  A stall at "ran 2%" means the thread was not on a
 * CPU, but not why: waiting on a page fault (paging), on a lock (the CRT's
 * stderr lock, a heap lock), on I/O or the GPU, or ready but not scheduled.
 * Real-play stalls of 90-310 ms at "ran 2-15%" (owner's v0.7.19 session)
 * could not be told apart after the fact.
 *
 * A watcher thread polls every ~8 ms.  When the current interval's work has
 * run ILLBLEED_STALLWATCH_MS (or ILLBLEED_STALL_WATCH_MS; default 50, 0 or
 * less turns the watch off) it samples the emulation thread, then again at
 * growing gaps (up to SW_SAMPLES samples per interval):
 *   - its scheduler state and wait reason, context switches and the
 *     process's hard and total page faults (NtQuerySystemInformation,
 *     SystemProcessInformation: per-process HardFaultCount needs no admin
 *     rights and no ETW);
 *   - where it is: SuspendThread / GetThreadContext / a copy of its stack /
 *     ResumeThread (nothing that takes a user-mode lock runs between suspend
 *     and resume, so a lock the thread holds cannot deadlock the watcher),
 *     then the copy is unwound with the modules' unwind tables (sw_unwind)
 *     and each frame named: "ntdll!NtDeviceIoControlFile+0x14" from the
 *     module's exports, the exe's own functions from its COFF symbol table
 *     (the llvm-mingw player build has one; the clang-cl build gets
 *     module + offset).  If the unwind stops early the old scan of the stack
 *     for return addresses is used ("(stack scan)": a heuristic, a stale
 *     value can show up as a frame).  How long GetThreadContext took is
 *     kept: a thread inside a page-in has kernel APCs off, so the context
 *     waits for the fault to finish.
 *     (v0.7.21 printed only "at ntdll+0x1664c7": its fixed 8-KiB stack read
 *     fails as a whole when fewer than 8 KiB of the stack are in use, so
 *     the scan had nothing.)
 * Every ~1 s, while no stall is in progress, the watcher also refreshes the
 * process's hard-fault count; spg.c prints hard faults and the working set on
 * each [spg] line, and a stall's hard faults since that baseline.
 *
 * Host-only: nothing here reads or writes guest state.  Costs: one
 * NtQuerySystemInformation a second on the watcher thread (about 1 ms of a
 * spare core), nothing on the emulation thread but two stores per vblank,
 * plus the report after an interval over the threshold, which only
 * try-locks (the emulation thread never waits for the watcher). */
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>

/* x64 layouts of the documented-by-use NtQuerySystemInformation records */
typedef struct {
    LARGE_INTEGER KernelTime, UserTime, CreateTime;
    ULONG WaitTime;
    PVOID StartAddress;
    HANDLE UniqueProcess, UniqueThread;
    LONG Priority, BasePriority;
    ULONG ContextSwitches, ThreadState, WaitReason;
} sw_thread_info;
typedef struct {
    ULONG NextEntryOffset, NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount, NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime, UserTime, KernelTime;
    USHORT NameLength, NameMax;
    PWSTR NameBuffer;
    LONG BasePriority;
    HANDLE UniqueProcessId, InheritedFromUniqueProcessId;
    ULONG HandleCount, SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize, VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
        QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivatePageCount;
    LARGE_INTEGER ReadOperationCount, WriteOperationCount, OtherOperationCount, ReadTransferCount,
        WriteTransferCount, OtherTransferCount;
} sw_process_info;
#if defined(_M_X64) || defined(__x86_64__)
_Static_assert(sizeof(sw_thread_info) == 80, "SYSTEM_THREAD_INFORMATION is 80 bytes on x64");
_Static_assert(sizeof(sw_process_info) == 256, "SYSTEM_PROCESS_INFORMATION is 256 bytes on x64");
_Static_assert(offsetof(sw_process_info, HardFaultCount) == 16, "HardFaultCount at 16");
_Static_assert(offsetof(sw_process_info, UniqueProcessId) == 80, "UniqueProcessId at 80");
_Static_assert(offsetof(sw_process_info, PageFaultCount) == 128, "PageFaultCount at 128");
#define SW_SUPPORTED 1
#else
#define SW_SUPPORTED 0
#endif

typedef LONG(WINAPI *sw_nqsi_fn)(ULONG, PVOID, ULONG, PULONG);
static sw_nqsi_fn g_nqsi;

typedef struct {
    int ok;
    ULONG hard, faults;     /* the process's (cumulative) */
    ULONG cswitch, state, reason;
    uint64_t kern, user;    /* the thread's (100 ns) */
    SIZE_T ws;
} sw_proc;

/* one SystemProcessInformation snapshot of this process and thread tid;
 * *buf / *cap: the caller's buffer, grown as needed (never shared) */
static void sw_query(void **buf, ULONG *cap, DWORD tid, sw_proc *out, ULONG *len) {
    memset(out, 0, sizeof *out);
    if (len) *len = 0;
    if (!g_nqsi) return;
    for (int tries = 0; tries < 4; tries++) {
        if (!*buf) {
            if (!*cap) *cap = 1u << 20;
            *buf = malloc(*cap);
            if (!*buf) return;
        }
        ULONG got = 0;
        LONG st = g_nqsi(5 /* SystemProcessInformation */, *buf, *cap, &got);
        if (st == (LONG)0xC0000004L /* STATUS_INFO_LENGTH_MISMATCH */) {
            free(*buf);
            *buf = NULL;
            *cap = (got > *cap ? got : *cap) + (256u << 10);
            continue;
        }
        if (st < 0) return;
        if (len) *len = got;
        DWORD pid = GetCurrentProcessId();
        const uint8_t *p = (const uint8_t *)*buf;
        for (;;) {
            const sw_process_info *pi = (const sw_process_info *)p;
            if ((DWORD)(uintptr_t)pi->UniqueProcessId == pid) {
                out->ok = 1;
                out->hard = pi->HardFaultCount;
                out->faults = pi->PageFaultCount;
                out->ws = pi->WorkingSetSize;
                const sw_thread_info *ti = (const sw_thread_info *)(pi + 1);
                for (ULONG i = 0; i < pi->NumberOfThreads; i++)
                    if ((DWORD)(uintptr_t)ti[i].UniqueThread == tid) {
                        out->cswitch = ti[i].ContextSwitches;
                        out->state = ti[i].ThreadState;
                        out->reason = ti[i].WaitReason;
                        out->kern = (uint64_t)ti[i].KernelTime.QuadPart;
                        out->user = (uint64_t)ti[i].UserTime.QuadPart;
                    }
                return;
            }
            if (!pi->NextEntryOffset) return;
            p += pi->NextEntryOffset;
        }
    }
}

/* CPU the other processes used between two snapshots (wall in 100 ns): the
 * total in cores and the three busiest, into dst ("" if not known) */
static void sw_others(const void *cur, ULONG cur_len, const void *base, ULONG base_len, double wall,
                      char *dst, size_t cap) {
    dst[0] = 0;
    if (!cur || !base || !cur_len || !base_len || wall <= 0) return;
    DWORD self = GetCurrentProcessId();
    struct { double cores; const sw_process_info *pi; } top[3] = {{0, NULL}, {0, NULL}, {0, NULL}};
    double total = 0;
    const uint8_t *p = (const uint8_t *)cur;
    for (;;) {
        const sw_process_info *pi = (const sw_process_info *)p;
        DWORD pid = (DWORD)(uintptr_t)pi->UniqueProcessId;
        if (pid && pid != self) {
            uint64_t now = (uint64_t)pi->KernelTime.QuadPart + (uint64_t)pi->UserTime.QuadPart, was = 0;
            int found = 0;
            const uint8_t *q = (const uint8_t *)base;
            for (;;) {
                const sw_process_info *bi = (const sw_process_info *)q;
                if ((DWORD)(uintptr_t)bi->UniqueProcessId == pid &&
                    bi->CreateTime.QuadPart == pi->CreateTime.QuadPart) {
                    was = (uint64_t)bi->KernelTime.QuadPart + (uint64_t)bi->UserTime.QuadPart;
                    found = 1;
                    break;
                }
                if (!bi->NextEntryOffset || (ULONG)(q - (const uint8_t *)base) + bi->NextEntryOffset >= base_len) break;
                q += bi->NextEntryOffset;
            }
            /* a process started since the baseline: all its time is in the window */
            double c = (double)(now - (found && now >= was ? was : 0)) / wall;
            total += c;
            for (int i = 0; i < 3; i++)
                if (c > top[i].cores) {
                    for (int j = 2; j > i; j--) top[j] = top[j - 1];
                    top[i].cores = c;
                    top[i].pi = pi;
                    break;
                }
        }
        if (!pi->NextEntryOffset || (ULONG)(p - (const uint8_t *)cur) + pi->NextEntryOffset >= cur_len) break;
        p += pi->NextEntryOffset;
    }
    size_t k = (size_t)snprintf(dst, cap, "other processes %.1f cores", total);
    for (int i = 0; i < 3 && top[i].pi && k < cap; i++) {
        char nm[32];
        int n = top[i].pi->NameLength / 2, m = 0;
        for (int j = 0; j < n && m < (int)sizeof nm - 1; j++) {
            WCHAR ch = top[i].pi->NameBuffer[j];
            nm[m++] = ch < 128 && ch >= 32 ? (char)ch : '?';
        }
        nm[m] = 0;
        if (m > 4 && !_stricmp(nm + m - 4, ".exe")) nm[m - 4] = 0;
        k += (size_t)snprintf(dst + k, cap - k, "%s %s %.2f", i ? "," : ":", nm, top[i].cores);
    }
}

static const char *sw_state_name(ULONG s) {
    static const char *n[] = {"Initialized", "Ready", "Running", "Standby", "Terminated", "Waiting",
                              "Transition", "DeferredReady", "GateWait", "WaitingForProcessInSwap"};
    return s < sizeof n / sizeof n[0] ? n[s] : "?";
}
static const char *sw_reason_name(ULONG r) {
    static const char *n[] = {"Executive", "FreePage", "PageIn", "PoolAllocation", "DelayExecution", "Suspended",
                              "UserRequest", "WrExecutive", "WrFreePage", "WrPageIn", "WrPoolAllocation",
                              "WrDelayExecution", "WrSuspended", "WrUserRequest", "WrSpare0", "WrQueue",
                              "WrLpcReceive", "WrLpcReply", "WrVirtualMemory", "WrPageOut", "WrRendezvous",
                              "WrKeyedEvent", "WrTerminated", "WrProcessInSwap", "WrCpuRateControl",
                              "WrCalloutStack", "WrKernel", "WrResource", "WrPushLock", "WrMutex",
                              "WrQuantumEnd", "WrDispatchInt", "WrPreempted", "WrYieldExecution", "WrFastMutex",
                              "WrGuardedMutex", "WrRundown", "WrAlertByThreadId", "WrDeferredPreempt",
                              "WrPhysicalFault", "WrIoRing", "WrMdlCache", "WrRcu"};
    return r < sizeof n / sizeof n[0] ? n[r] : "?";
}

/* ---- loaded modules, for naming addresses ---- */
typedef BOOL(WINAPI *sw_enum_fn)(HANDLE, HMODULE *, DWORD, LPDWORD);
typedef DWORD(WINAPI *sw_name_fn)(HANDLE, HMODULE, LPSTR, DWORD);
typedef struct { LPVOID base; DWORD size; LPVOID entry; } sw_modinfo;
typedef BOOL(WINAPI *sw_info_fn)(HANDLE, HMODULE, sw_modinfo *, DWORD);
static sw_enum_fn g_enum;
static sw_name_fn g_name;
static sw_info_fn g_info;
#define SW_MODS 256
static struct { uintptr_t base, end; char name[40]; } g_mods[SW_MODS];
static int g_nmods;
static void sw_mods_refresh(void) {
    HMODULE h[SW_MODS];
    DWORD need = 0;
    g_nmods = 0;
    if (!g_enum || !g_name || !g_info || !g_enum(GetCurrentProcess(), h, sizeof h, &need)) return;
    int n = (int)(need / sizeof(HMODULE));
    if (n > SW_MODS) n = SW_MODS;
    for (int i = 0; i < n; i++) {
        sw_modinfo mi;
        if (!g_info(GetCurrentProcess(), h[i], &mi, sizeof mi)) continue;
        g_mods[g_nmods].base = (uintptr_t)mi.base;
        g_mods[g_nmods].end = (uintptr_t)mi.base + mi.size;
        if (!g_name(GetCurrentProcess(), h[i], g_mods[g_nmods].name, sizeof g_mods[g_nmods].name))
            strcpy(g_mods[g_nmods].name, "?");
        char *dot = strrchr(g_mods[g_nmods].name, '.');
        if (dot && (!_stricmp(dot, ".dll") || !_stricmp(dot, ".exe"))) *dot = 0;
        g_nmods++;
    }
}
static int sw_mod_of(uintptr_t a) {
    for (int i = 0; i < g_nmods; i++)
        if (a >= g_mods[i].base && a < g_mods[i].end) return i;
    return -1;
}
/* ---- names: each module's exports, and the exe's own COFF symbol table ----
 * The player build (llvm-mingw) keeps a COFF symbol table in the file (not
 * mapped: read once from the exe on the watcher thread); the clang-cl build
 * has none and gets module + offset (llvm-symbolizer with its PDB, offline).
 * Other modules are named by their nearest export at or below the address
 * ("ntdll!NtDeviceIoControlFile+0x14"), read from the mapped image. */
typedef struct { uint32_t rva, name; } sw_sym;   /* name: offset into g_symstr */
static sw_sym *g_syms;
static size_t g_nsyms;
static char *g_symstr;
static uintptr_t g_exe_base;
static int g_syms_tried;

static int sw_sym_cmp(const void *a, const void *b) {
    uint32_t x = ((const sw_sym *)a)->rva, y = ((const sw_sym *)b)->rva;
    return x < y ? -1 : x > y;
}

static int sw_read_at(HANDLE f, DWORD off, void *dst, DWORD n) {
    LARGE_INTEGER p;
    p.QuadPart = off;
    DWORD got = 0;
    return SetFilePointerEx(f, p, NULL, FILE_BEGIN) && ReadFile(f, dst, n, &got, NULL) && got == n;
}

static void sw_syms_load(void) {
    g_syms_tried = 1;
    HMODULE exe = GetModuleHandleW(NULL);
    g_exe_base = (uintptr_t)exe;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)exe;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)((const uint8_t *)exe + dos->e_lfanew);
    DWORD symoff = nt->FileHeader.PointerToSymbolTable, nsym = nt->FileHeader.NumberOfSymbols;
    if (!symoff || !nsym || nsym > (4u << 20)) return;
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int nsec = nt->FileHeader.NumberOfSections;
    WCHAR path[1024];
    DWORD pl = GetModuleFileNameW(NULL, path, 1024);
    if (!pl || pl >= 1024) return;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    uint8_t *raw = (uint8_t *)malloc((size_t)nsym * 18);
    uint32_t strsz = 0;
    char *str = NULL;
    if (raw && sw_read_at(f, symoff, raw, nsym * 18) && sw_read_at(f, symoff + nsym * 18, &strsz, 4) &&
        strsz >= 4 && strsz < (64u << 20)) {
        str = (char *)malloc((size_t)strsz + (size_t)nsym * 9 + 1);
        if (str && !sw_read_at(f, symoff + nsym * 18, str, strsz)) { free(str); str = NULL; }
    }
    CloseHandle(f);
    sw_sym *syms = str ? (sw_sym *)malloc((size_t)nsym * sizeof *syms) : NULL;
    size_t n = 0, k = strsz;
    for (DWORD i = 0; syms && i < nsym; i++) {
        const uint8_t *r = raw + (size_t)i * 18;
        int16_t sn;
        uint16_t type;
        uint32_t value, w0, w1;
        memcpy(&sn, r + 12, 2);
        memcpy(&type, r + 14, 2);
        memcpy(&value, r + 8, 4);
        memcpy(&w0, r, 4);
        memcpy(&w1, r + 4, 4);
        uint8_t cls = r[16], naux = r[17];
        if (sn > 0 && sn <= nsec && (cls == 2 || cls == 3) && (sec[sn - 1].Characteristics & IMAGE_SCN_CNT_CODE) &&
            (type == 0x20 || cls == 2)) {
            uint32_t name;
            if (w0 == 0) name = w1 < strsz ? w1 : 0;
            else { name = (uint32_t)k; memcpy(str + k, r, 8); str[k + 8] = 0; k += 9; }
            if (name) { syms[n].rva = sec[sn - 1].VirtualAddress + value; syms[n].name = name; n++; }
        }
        i += naux;
    }
    free(raw);
    if (!n) { free(syms); free(str); return; }
    qsort(syms, n, sizeof *syms, sw_sym_cmp);
    g_syms = syms;
    g_nsyms = n;
    g_symstr = str;
}

/* nearest export of the module at base at or below rva (name, its rva) */
static const char *sw_export_near(uintptr_t base, uint32_t rva, uint32_t *at) {
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(base + (uint32_t)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
        return NULL;
    const IMAGE_DATA_DIRECTORY *d = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!d->VirtualAddress || !d->Size) return NULL;
    const IMAGE_EXPORT_DIRECTORY *ed = (const IMAGE_EXPORT_DIRECTORY *)(base + d->VirtualAddress);
    const uint32_t *fn = (const uint32_t *)(base + ed->AddressOfFunctions);
    const uint32_t *nm = (const uint32_t *)(base + ed->AddressOfNames);
    const uint16_t *ord = (const uint16_t *)(base + ed->AddressOfNameOrdinals);
    const char *best = NULL;
    uint32_t brva = 0;
    for (DWORD i = 0; i < ed->NumberOfNames; i++) {
        if (ord[i] >= ed->NumberOfFunctions) continue;
        uint32_t f = fn[ord[i]];
        if (f >= d->VirtualAddress && f < d->VirtualAddress + d->Size) continue;   /* a forwarder */
        if (f <= rva && (!best || f > brva)) { best = (const char *)(base + nm[i]); brva = f; }
    }
    *at = brva;
    return best;
}

/* "module!symbol+0xoff", else "module+0xoff", else the address */
static void sw_name_addr(char *b, size_t n, uintptr_t a) {
    int m = sw_mod_of(a);
    if (m < 0) { snprintf(b, n, "%p", (void *)a); return; }
    uint32_t rva = (uint32_t)(a - g_mods[m].base), at = 0;
    const char *sym = NULL;
    if (g_mods[m].base == g_exe_base && g_nsyms) {
        size_t lo = 0, hi = g_nsyms;
        while (hi - lo > 1) {
            size_t mid = (lo + hi) / 2;
            if (g_syms[mid].rva <= rva) lo = mid; else hi = mid;
        }
        if (g_syms[lo].rva <= rva) { sym = g_symstr + g_syms[lo].name; at = g_syms[lo].rva; }
    } else {
        sym = sw_export_near(g_mods[m].base, rva, &at);
    }
    if (sym && rva - at < (1u << 20)) snprintf(b, n, "%s!%s+0x%x", g_mods[m].name, sym, rva - at);
    else snprintf(b, n, "%s+0x%x", g_mods[m].name, rva);
}

/* a plausible return address: inside a module and right after a call */
static int sw_after_call(uintptr_t a) {
    uint8_t b[8];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(a - 7), b, sizeof b - 1, &got) || got != 7) return 0;
    /* b[7 - k] is the byte k before a */
    if (b[2] == 0xE8) return 1;                                  /* call rel32 */
    if (b[1] == 0xFF && (b[2] & 0x38) == 0x10) return 1;         /* call [rip+disp32] / [reg+disp32] */
    if (b[5] == 0xFF && (b[6] & 0x38) == 0x10) return 1;         /* call reg / [reg] */
    if (b[4] == 0xFF && (b[5] & 0x38) == 0x10) return 1;         /* call [reg+disp8] */
    if (b[3] == 0xFF && (b[4] & 0x38) == 0x10) return 1;         /* call [reg+idx*s+disp8] */
    return 0;
}

/* ---- shared state ---- */
#define SW_SAMPLES 10
#define SW_FRAMES 12
typedef struct {
    LONG seq;                 /* the interval it belongs to */
    float at_ms, ctx_ms;      /* when (ms into the work), how long GetThreadContext took */
    ULONG state, reason, cswitch, hard, faults;
    uint64_t kern, user;
    uintptr_t rip;
    int nframes;              /* frame[0] is rip */
    int scanned;              /* the frames are a stack scan's guesses, not an unwind */
    char frame[SW_FRAMES][80];   /* named on the watcher thread */
    char others[160];         /* the first sample: other processes' CPU since the baseline */
} sw_sample;

/* ---- the stack walk ----
 * While the thread is suspended: its full context and a copy of its stack
 * from rsp to the end of that committed region (at most SW_STACK bytes; a
 * fiber's stack is a region of its own as well).  After ResumeThread the copy
 * is unwound with the modules' unwind tables (RtlLookupFunctionEntry +
 * RtlVirtualUnwind), so no loader or heap lock the thread may hold is touched
 * while it is suspended.  Registers that point into the original stack range
 * are moved into the copy after every step (frame pointers, rsp); reads past
 * the copied part land in zeroed padding (a return address of 0 ends the
 * walk). */
#define SW_STACK (256u << 10)
#define SW_PAD (1u << 20)
static uint8_t *g_stk;             /* SW_STACK + SW_PAD, the watcher's own */
static size_t g_stk_dirty;

static int sw_unwind(const CONTEXT *ctx, uintptr_t lo, size_t len, uintptr_t *out, int max) {
    int n = 0;
    out[n++] = (uintptr_t)ctx->Rip;
    if (!g_stk || !len) return n;
    uintptr_t clo = (uintptr_t)g_stk, chi = clo + len;
    intptr_t delta = (intptr_t)(clo - lo);
    CONTEXT uc = *ctx;
#define SW_MOVE(r) do { if ((uintptr_t)(r) >= lo && (uintptr_t)(r) < lo + len) (r) = (DWORD64)((intptr_t)(r) + delta); } while (0)
#define SW_MOVE_ALL() do { SW_MOVE(uc.Rsp); SW_MOVE(uc.Rbp); SW_MOVE(uc.Rbx); SW_MOVE(uc.Rsi); SW_MOVE(uc.Rdi); \
                           SW_MOVE(uc.R12); SW_MOVE(uc.R13); SW_MOVE(uc.R14); SW_MOVE(uc.R15); } while (0)
    SW_MOVE_ALL();
    uintptr_t pc = (uintptr_t)uc.Rip;
    for (int depth = 0; n < max && depth < 64; depth++) {
        if ((uintptr_t)uc.Rsp < clo || (uintptr_t)uc.Rsp + 8 > chi) break;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry((DWORD64)pc, &base, NULL);
        uintptr_t sp0 = (uintptr_t)uc.Rsp;
        if (!fe) {   /* a leaf: the return address is at rsp */
            memcpy(&pc, (const void *)uc.Rsp, 8);
            uc.Rsp += 8;
        } else {
            /* a function with a frame register (alloca, big or aligned frames:
             * UNWIND_INFO's FrameRegister) is unwound from that register's
             * value: unless it lies in the copy (moved above) the walk ends
             * here.  The suspended thread's value can be anything (0 after a
             * fiber switch or in generated code: RtlVirtualUnwind then read
             * 0xd8 and the watcher crashed the game, the software renderer
             * under load in ctest bugreport_strip, Yuki no Hi 0.5.5 work) */
            const uint8_t *ui = (const uint8_t *)(uintptr_t)(base + fe->UnwindData);
            unsigned freg = ui[3] & 15u;
            if (freg) {
                uintptr_t fv = (uintptr_t)(&uc.Rax)[freg];
                if (fv < clo || fv >= chi) break;
            }
            PVOID hd = NULL;
            DWORD64 est = 0;
            uc.Rip = (DWORD64)pc;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, (DWORD64)pc, fe, &uc, &hd, &est, NULL);
            pc = (uintptr_t)uc.Rip;
        }
        SW_MOVE_ALL();
        if (pc < 0x10000 || (uintptr_t)uc.Rsp <= sp0) break;   /* the end, or no progress */
        out[n++] = pc;
    }
#undef SW_MOVE_ALL
#undef SW_MOVE
    return n;
}

/* test_stallwatch: sw_unwind on a context and stack range of the caller's
 * choosing (the range copied as a sample copies it) */
int stallwatch_test_unwind(const void *ctx, uintptr_t lo, size_t len, uintptr_t *out, int max) {
    if (!g_stk) g_stk = (uint8_t *)calloc(1, SW_STACK + SW_PAD);
    if (!g_stk) return 0;
    if (len > SW_STACK) len = SW_STACK;
    memset(g_stk, 0, SW_STACK);
    memcpy(g_stk, (const void *)lo, len);
    return sw_unwind((const CONTEXT *)ctx, lo, len, out, max);
}

static volatile double g_thresh = 50.0;
static int g_thresh_env;                  /* the threshold came from the environment */

/* ---- the core-speed probe ----
 * A slow interval is either more work (the game) or the same work on a slower
 * core (a power plan parking or down-clocking it, VBS / HVCI, thermal limits,
 * another VM).  Two measures tell them apart without ETW:
 *   - a fixed tiny CPU workload (sw_probe: a dependent integer and FP chain,
 *     ~10 us), timed on the emulation thread: its baseline (the fastest
 *     of 5) about 15 ms after the watch starts, and again (fastest of 3) when
 *     an interval is reported.  Only ever run then: nothing per vblank.
 *   - the "fixed parts" of every interval, the work that is about the same
 *     each vblank whatever the game does (the AICA's field of samples and the
 *     vblank handling: spg.c passes them in stallwatch_note_fixed), against
 *     their typical value (an average over intervals under the threshold).
 * Both near x1: the game's own work grew.  Both up: the host core is slow. */
#define SW_PROBE_ITERS 4000
static volatile uint64_t g_probe_sink;
static uint64_t sw_probe_once(void) {
    uint64_t x = 0x9E3779B97F4A7C15ull ^ g_probe_sink;
    double f = 1.0;
    for (int i = 0; i < SW_PROBE_ITERS; i++) {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        f = f * 1.0000001 + (double)(x >> 60);
    }
    return x ^ (uint64_t)f;
}
static double g_probe_base_us;            /* 0 until taken */
static int64_t g_start_qpc;               /* the first stallwatch_work_begin */
static double g_fixed_now, g_fixed_typ;   /* this interval's fixed parts, their typical (ms) */
static int g_fixed_n;

/* the fastest of `reps` probe runs, in us (0 if no timer) */
double stallwatch_core_probe_us(int reps) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    double best = 0;
    for (int r = 0; r < reps; r++) {
        QueryPerformanceCounter(&a);
        g_probe_sink ^= sw_probe_once();
        QueryPerformanceCounter(&b);
        double us = (double)(b.QuadPart - a.QuadPart) * 1e6 / (double)f.QuadPart;
        if (!r || us < best) best = us;
    }
    return best;
}

/* "core speed: ..." for a report: the probe now vs its baseline and the
 * fixed parts vs their typical, each as a factor, and the reading */
int stallwatch_core_text(char *out, size_t cap, double probe_us, double base_us, double fixed_ms, double fixed_typ_ms) {
    if (!cap) return 0;
    out[0] = 0;
    if (probe_us <= 0 || base_us <= 0) return snprintf(out, cap, "core speed: no baseline yet");
    double pf = probe_us / base_us;
    double ff = fixed_typ_ms > 0.05 ? fixed_ms / fixed_typ_ms : 0;
    const char *verdict = pf >= 1.5 ? "the host core is slow (power plan, throttling, VBS?)"
                          : ff >= 1.8 && pf >= 1.25 ? "the host core is slower than at start"
                          : "core speed normal: the time is the game's work or a wait";
    int n = snprintf(out, cap, "core speed: probe %.1f us vs %.1f us at start (x%.2f)", probe_us, base_us, pf);
    if (n < 0 || (size_t)n >= cap) return (int)strlen(out);
    if (ff > 0)
        n += snprintf(out + n, cap - (size_t)n, "; fixed parts (aica + vblank) %.2f ms vs typical %.2f (x%.2f)",
                      fixed_ms, fixed_typ_ms, ff);
    if (n < 0 || (size_t)n >= cap) return (int)strlen(out);
    n += snprintf(out + n, cap - (size_t)n, ": %s", verdict);
    return (int)strlen(out);
}

/* every interval (spg.c): its fixed parts; the typical value follows the
 * intervals under the threshold only (a stall is not "typical") */
void stallwatch_note_fixed(double fixed_ms, double work_ms) {
    g_fixed_now = fixed_ms;
    if (g_thresh > 0 && work_ms >= g_thresh) return;
    if (!g_fixed_n++) g_fixed_typ = fixed_ms;
    else g_fixed_typ += (fixed_ms - g_fixed_typ) / 32.0;
}
static volatile LONG g_seq;               /* interval number, bumped at each work start */
static volatile LONG64 g_t0;              /* QPC of the work start, 0 between intervals */
static HANDLE g_emu;                      /* the emulation thread (suspend / context / query) */
static DWORD g_emu_tid;
static LARGE_INTEGER g_qpf;
static CRITICAL_SECTION g_cs;             /* g_samp / g_base: never held while the thread is suspended */
static sw_sample g_samp[SW_SAMPLES];
static int g_nsamp;
static LONG g_samp_seq;
static sw_proc g_base;                    /* the last ~1 s baseline */
static int64_t g_base_qpc;
static int g_started;
static void *g_bsnap;                     /* the watcher's copy of the baseline snapshot (all processes) */
static ULONG g_bsnap_len, g_bsnap_cap;

static void sw_sample_now(LONG seq, double at_ms, void **buf, ULONG *cap, int first, int64_t base_qpc) {
    sw_sample s;
    memset(&s, 0, sizeof s);
    s.seq = seq;
    s.at_ms = (float)at_ms;
    sw_proc q;
    ULONG len = 0;
    LARGE_INTEGER qt;
    sw_query(buf, cap, g_emu_tid, &q, &len);   /* before suspending: suspension changes the state */
    QueryPerformanceCounter(&qt);
    if (first && base_qpc)
        sw_others(*buf, len, g_bsnap, g_bsnap_len, (double)(qt.QuadPart - base_qpc) * 1e7 / (double)g_qpf.QuadPart,
                  s.others, sizeof s.others);
    s.state = q.ok ? q.state : 99;
    s.reason = q.reason;
    s.cswitch = q.cswitch;
    s.hard = q.hard;
    s.faults = q.faults;
    s.kern = q.kern;
    s.user = q.user;
    static CONTEXT ctx;   /* the watcher's own (CONTEXT is 1.2 KB) */
    memset(&ctx, 0, sizeof ctx);
    ctx.ContextFlags = CONTEXT_FULL;
    if (!g_stk) g_stk = (uint8_t *)calloc(1, SW_STACK + SW_PAD);
    if (g_stk && g_stk_dirty) { memset(g_stk, 0, g_stk_dirty); g_stk_dirty = 0; }
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    int have = 0;
    uintptr_t sp = 0;
    size_t slen = 0;
    if (SuspendThread(g_emu) != (DWORD)-1) {
        /* nothing that takes a user-mode lock until ResumeThread: the context
         * (which waits until the thread is really suspended), then the stack
         * copy (VirtualQuery and ReadProcessMemory take none) */
        have = GetThreadContext(g_emu, &ctx) != 0;
        sp = have ? (uintptr_t)ctx.Rsp : 0;
        MEMORY_BASIC_INFORMATION mbi;
        if (sp && g_stk && VirtualQuery((LPCVOID)sp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
            uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            slen = end - sp < SW_STACK ? end - sp : SW_STACK;
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)sp, g_stk, slen, &got)) slen = 0;
            else slen = got;
            g_stk_dirty = slen;
        }
        ResumeThread(g_emu);
    }
    QueryPerformanceCounter(&b);
    s.ctx_ms = (float)((double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)g_qpf.QuadPart);
    if (have) {
        s.rip = (uintptr_t)ctx.Rip;
        if (!g_syms_tried) sw_syms_load();
        if (sw_mod_of(s.rip) < 0) {   /* a module loaded since */
            EnterCriticalSection(&g_cs);
            sw_mods_refresh();
            LeaveCriticalSection(&g_cs);
        }
        uintptr_t fr[SW_FRAMES];
        int nf = sw_unwind(&ctx, sp, slen, fr, SW_FRAMES);
        if (nf < 3 && slen) {   /* the unwind gave up: return addresses found on the stack (heuristic) */
            nf = 1;
            s.scanned = 1;
            for (size_t i = 0; i + 8 <= slen && nf < SW_FRAMES; i += 8) {
                uintptr_t v;
                memcpy(&v, g_stk + i, 8);
                if (v < 0x10000 || sw_mod_of(v) < 0 || !sw_after_call(v)) continue;
                fr[nf++] = v;
            }
        }
        s.nframes = nf;
        for (int i = 0; i < nf; i++) sw_name_addr(s.frame[i], sizeof s.frame[i], fr[i]);
    }
    EnterCriticalSection(&g_cs);
    if (g_samp_seq != seq) { g_samp_seq = seq; g_nsamp = 0; }
    if (g_nsamp < SW_SAMPLES) g_samp[g_nsamp++] = s;
    LeaveCriticalSection(&g_cs);
}

static DWORD WINAPI sw_main(LPVOID arg) {
    (void)arg;
    void *buf = NULL;
    ULONG cap = 0;
    LONG last_seq = -1;
    int n = 0;
    double next_ms = 0;
    for (;;) {
        /* a low threshold (the play session's 25 ms) polls every 4 ms, so the
         * first sample lands inside a 30-50 ms stall; then every 10 ms for a
         * few samples.  The poll only reads the QPC and two variables. */
        const double th = g_thresh;
        Sleep(th < 40.0 ? 4 : 8);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONG seq = g_seq;
        int64_t t0 = g_t0;
        if (seq != last_seq) { last_seq = seq; n = 0; next_ms = th; }
        double el = t0 ? (double)(now.QuadPart - t0) * 1000.0 / (double)g_qpf.QuadPart : 0.0;
        if (t0 && el >= next_ms && n < SW_SAMPLES) {
            sw_sample_now(seq, el, &buf, &cap, n == 0, g_base_qpc);
            n++;
            next_ms = el + (n < 4 ? (th < 40.0 ? 10.0 : 25.0) : n < 7 ? 50.0 : 100.0);
            continue;
        }
        /* the hard-fault baseline, never in the middle of a long interval */
        if (el < th / 2 && (double)(now.QuadPart - g_base_qpc) >= (double)g_qpf.QuadPart) {
            sw_proc q;
            ULONG len = 0;
            sw_query(&buf, &cap, g_emu_tid, &q, &len);
            if (len > g_bsnap_cap) {
                free(g_bsnap);
                g_bsnap_cap = len + (128u << 10);
                g_bsnap = malloc(g_bsnap_cap);
                if (!g_bsnap) g_bsnap_cap = 0;
            }
            g_bsnap_len = 0;
            if (g_bsnap && len) { memcpy(g_bsnap, buf, len); g_bsnap_len = len; }
            EnterCriticalSection(&g_cs);
            if (q.ok) g_base = q;
            g_base_qpc = now.QuadPart;
            LeaveCriticalSection(&g_cs);
        }
    }
}
#endif /* _WIN32 */
#ifndef _WIN32
double stallwatch_core_probe_us(int reps) { (void)reps; return 0; }
int stallwatch_core_text(char *out, size_t cap, double probe_us, double base_us, double fixed_ms, double fixed_typ_ms) {
    (void)probe_us; (void)base_us; (void)fixed_ms; (void)fixed_typ_ms;
    if (cap) out[0] = 0;
    return 0;
}
void stallwatch_note_fixed(double fixed_ms, double work_ms) { (void)fixed_ms; (void)work_ms; }
#endif

/* ILLBLEED_STALLWATCH_MS (or the older ILLBLEED_STALL_WATCH_MS): the
 * threshold in ms, default 50 (a play session with a window: 25, see
 * stallwatch_play_session), 0 or less off; tests use 20 */
void stallwatch_init(void) {
#ifdef _WIN32
    const char *e = getenv("ILLBLEED_STALLWATCH_MS");
    if (!e || !*e) e = getenv("ILLBLEED_STALL_WATCH_MS");
    if (e && *e) { g_thresh = atof(e); g_thresh_env = 1; }
#endif
}

/* The game window was created (pvr_display.c): a play session samples from
 * 25 ms unless the environment set a threshold.  At 50 ms the watcher's first
 * sample came after most of the 50-60 ms render stalls of the owner's
 * v0.7.23 session had ended ("no sample (the watcher did not run in time)"),
 * and the 25-45 ms ones were never sampled.  Cheap: intervals over 25 ms are
 * rare in play (the work's p99 is about 15 ms), a sample costs the watcher
 * thread about 1 ms and the emulation thread only the microseconds it is
 * suspended, and the 4-ms poll reads a counter and two variables.
 * Headless runs keep 50 (their loads and scripted runs have many long
 * intervals that nobody plays). */
#define SW_PLAY_MS 25.0
void stallwatch_play_session(void) {
#ifdef _WIN32
    if (g_thresh_env || g_thresh <= 0) return;
    g_thresh = SW_PLAY_MS;
    fprintf(stderr, "[stallwatch] play session: intervals over %.0f ms are sampled (ILLBLEED_STALLWATCH_MS)\n", SW_PLAY_MS);
#endif
}

void stallwatch_work_begin(int64_t qpc) {
#if defined(_WIN32) && SW_SUPPORTED
    if (g_thresh <= 0) return;
    if (!g_started) {
        g_started = 1;
        QueryPerformanceFrequency(&g_qpf);
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        g_nqsi = nt ? (sw_nqsi_fn)(void (*)(void))GetProcAddress(nt, "NtQuerySystemInformation") : NULL;
        if (k32) {
            g_enum = (sw_enum_fn)(void (*)(void))GetProcAddress(k32, "K32EnumProcessModules");
            g_name = (sw_name_fn)(void (*)(void))GetProcAddress(k32, "K32GetModuleBaseNameA");
            g_info = (sw_info_fn)(void (*)(void))GetProcAddress(k32, "K32GetModuleInformation");
        }
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_emu,
                             THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
            g_thresh = 0;
            return;
        }
        g_emu_tid = GetCurrentThreadId();
        InitializeCriticalSection(&g_cs);
        sw_mods_refresh();
        HANDLE t = CreateThread(NULL, 64 << 10, sw_main, NULL, 0, NULL);
        if (!t) { g_thresh = 0; return; }
        SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);   /* it must run while the machine is busy */
        CloseHandle(t);
        g_start_qpc = qpc;
    }
    /* the core-speed probe's baseline, once, ~15 ms in (the clocks up from idle) */
    if (!g_probe_base_us && (double)(qpc - g_start_qpc) * 1000.0 / (double)g_qpf.QuadPart >= 15.0)
        g_probe_base_us = stallwatch_core_probe_us(5);
    InterlockedIncrement(&g_seq);
    InterlockedExchange64(&g_t0, qpc);
#else
    (void)qpc;
#endif
}

void stallwatch_work_end(void) {
#if defined(_WIN32) && SW_SUPPORTED
    if (g_started) InterlockedExchange64(&g_t0, 0);
#endif
}

/* On the emulation thread: never waits for the watcher (try-lock; a watcher
 * holding the lock just then costs this interval its samples). */
int stallwatch_report(char *out, size_t cap, double work_ms) {
#if defined(_WIN32) && SW_SUPPORTED
    if (!g_started || g_thresh <= 0 || work_ms < g_thresh || !cap) return 0;
    static sw_sample s[SW_SAMPLES];   /* the emulation thread's own (~10 KB: not on its stack) */
    int ns = 0;
    sw_proc base;
    int64_t base_qpc;
    if (!TryEnterCriticalSection(&g_cs)) {
        snprintf(out, cap, "no sample (the watcher was busy)");
        return (int)strlen(out);
    }
    if (g_samp_seq == g_seq) { ns = g_nsamp; memcpy(s, g_samp, (size_t)ns * sizeof s[0]); }
    base = g_base;
    base_qpc = g_base_qpc;
    LeaveCriticalSection(&g_cs);
    static void *buf;   /* the emulation thread's own */
    static ULONG bcap;
    sw_proc now;
    sw_query(&buf, &bcap, GetCurrentThreadId(), &now, NULL);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    size_t k = 0;
#define SW_PUT(...) do { int w_ = snprintf(out + k, cap - k, __VA_ARGS__); if (w_ > 0) k += (size_t)w_ < cap - k ? (size_t)w_ : cap - k - 1; } while (0)
    if (now.ok && base.ok)
        SW_PUT("process hard faults +%lu, all faults +%lu since %.0f ms before (working set %.0f MB)",
               (unsigned long)(now.hard - base.hard), (unsigned long)(now.faults - base.faults),
               (double)(q.QuadPart - base_qpc) * 1000.0 / (double)g_qpf.QuadPart, (double)now.ws / 1048576.0);
    else
        SW_PUT("no process counters");
    {   /* the probe on this thread now (~0.1 ms, only for a reported interval) */
        char ct[256];
        stallwatch_core_text(ct, sizeof ct, stallwatch_core_probe_us(3), g_probe_base_us, g_fixed_now, g_fixed_typ);
        SW_PUT(" | %s", ct);
    }
    if (!ns) {
        SW_PUT(" | no sample (the watcher did not run in time)");
        return (int)k;
    }
    for (int i = 0; i < ns; i++) {
        /* consecutive samples with the same state, wait reason and instruction: one entry */
        int j = i;
        while (j + 1 < ns && s[j + 1].state == s[i].state && s[j + 1].reason == s[i].reason &&
               s[j + 1].rip == s[i].rip)
            j++;
        SW_PUT(" | %.0f", s[i].at_ms);
        if (j > i) SW_PUT("-%.0f ms (%d samples)", s[j].at_ms, j - i + 1);
        else SW_PUT(" ms");
        SW_PUT(": %s", sw_state_name(s[i].state));
        if (s[i].state == 5) SW_PUT("/%s", sw_reason_name(s[i].reason));
        /* hard faults since the previous sample (the first: since the baseline);
         * context switches and CPU time since the previous sample (none for the first) */
        SW_PUT(", hard +%lu", (unsigned long)(s[j].hard - (i ? s[i - 1].hard : base.hard)));
        if (i || j > i)
            SW_PUT(", cswitch +%lu, kernel %.0f user %.0f ms",
                   (unsigned long)(s[j].cswitch - (i ? s[i - 1].cswitch : s[i].cswitch)),
                   (double)(s[j].kern - (i ? s[i - 1].kern : s[i].kern)) / 1e4,
                   (double)(s[j].user - (i ? s[i - 1].user : s[i].user)) / 1e4);
        if (s[i].others[0]) SW_PUT(", %s", s[i].others);
        if (s[i].ctx_ms >= 1.0f) SW_PUT(", context after %.0f ms", s[i].ctx_ms);
        if (s[i].nframes) {
            SW_PUT(" at %s", s[i].frame[0]);
            for (int r = 1; r < s[i].nframes; r++) SW_PUT(" < %s", s[i].frame[r]);
            if (s[i].scanned) SW_PUT(" (stack scan)");
        }
        i = j;
    }
#undef SW_PUT
    return (int)k;
#else
    (void)out; (void)cap; (void)work_ms;
    return 0;
#endif
}

/* the process's hard-fault count at the last baseline (0 if unknown) and its
 * age; for the [spg] line */
int stallwatch_hard_faults(uint32_t *hard) {
#if defined(_WIN32) && SW_SUPPORTED
    if (!g_started || !TryEnterCriticalSection(&g_cs)) return 0;   /* the emulation thread never waits */
    int ok = g_base.ok;
    *hard = g_base.hard;
    LeaveCriticalSection(&g_cs);
    return ok;
#else
    (void)hard;
    return 0;
#endif
}
