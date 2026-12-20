/* The session log: the game's error output (every [module] line) also goes to
 * a file, so players and launchers have a log without redirecting anything.
 *
 *   ILLBLEED_LOG unset    <saves dir>\log.txt: the directory of
 *                         $ILLBLEED_SAVESTATE_DIR, else of $ILLBLEED_VMU, else
 *                         <exe dir>\saves (where the game's saves are)
 *   ILLBLEED_LOG=<file>   that file
 *   ILLBLEED_LOG=0/none   no log file
 *
 * The previous session's log is kept as log.prev.txt (<name>.prev<ext>).  If
 * the error output already goes to the log file itself (tools/play.ps1:
 * build\play\log.txt beside its ILLBLEED_VMU), that file is the log.  With a
 * console, a pipe (a launcher reading the output) or another file (a
 * launcher capturing it into its own file) the output is teed: the log file
 * first, then, through a bounded queue
 * and a thread of its own, the original output (a stalled console drops
 * lines from the console, never from the file).  In every case fd 2 writes
 * into a 1 MiB pipe and a thread copies it to the file, so no write of the
 * game waits for the disk: written directly, the flush thread's fflush held
 * the stream lock across the file write, and with play.ps1's write-through
 * file every fprintf(stderr) of the game waited for the disk meanwhile (review
 * 4 B-2; 0.1-0.3 s freezes in a v0.7.19 session, two of them right after a
 * statistics line).  atexit, the unhandled-exception filter, SIGABRT and the
 * console handler drain the pipe first.  If the pipe cannot be set up, fd 2
 * goes to the file directly as before.  bugreport.c copies sh4rt_log_path().
 *
 * stderr is fully buffered in every case, written out by a thread every
 * 100 ms (and at exit, on a crash, abort or Ctrl+C).  An unbuffered stream
 * costs one WriteFile per character in the UCRT: the 5-second [spg]/[aica]
 * statistics lines took 40-60 ms of the emulation thread's field with
 * llvm-mingw, whose start-up code makes stderr unbuffered (the installed
 * player build hitched every 5 s; clang-cl left stderr alone when it was a
 * file).  Measured: 2.5 ms per statistics line unbuffered, 0.08 buffered. */
#include "sh4rt.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_log_path[1024];

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <dbghelp.h>   /* the types only: dbghelp.dll is loaded on a crash */

static HANDLE g_file = INVALID_HANDLE_VALUE, g_orig = INVALID_HANDLE_VALUE, g_rd = NULL, g_thread = NULL;
static HANDLE g_path_h = INVALID_HANDLE_VALUE;   /* the open log file (not owned): its name now */

/* The log's path as it is now, from the open handle: a second instance
 * started later renames this one's log.txt to log.prev.txt (the file stays
 * open: FILE_SHARE_DELETE), and its bug report must copy this session's log,
 * not the other instance's new log.txt.  Falls back to the name opened. */
const char *sh4rt_log_path(void) {
    if (!g_log_path[0]) return NULL;
    static char live[1024];
    WCHAR w[1024];
    DWORD n = g_path_h != INVALID_HANDLE_VALUE ? GetFinalPathNameByHandleW(g_path_h, w, 1024, FILE_NAME_NORMALIZED) : 0;
    if (n && n < 1024) {
        const WCHAR *p = w;
        if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) { w[6] = L'\\'; p = w + 6; }   /* \\?\UNC\srv -> \\srv */
        else if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
        if (WideCharToMultiByte(CP_ACP, 0, p, -1, live, (int)sizeof live, NULL, NULL) > 0) return live;
    }
    return g_log_path;
}
static volatile LONG g_drained;
static LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter;

/* The original output (a console, a launcher's pipe) has its own thread and
 * a bounded queue: a console blocked by a text selection or a launcher that
 * stops reading never holds up the file, and through it every fprintf(stderr)
 * of the game (review M7).  What does not fit in the queue is dropped from
 * the console only; the file has everything. */
#define CON_QUEUE (256u << 10)
static char *g_con_q;
static size_t g_con_head, g_con_len, g_con_dropped;
static CRITICAL_SECTION g_con_lock;
static HANDLE g_con_event, g_con_thread;
static volatile LONG g_con_busy;      /* the console thread is inside a write */
static DWORD g_con_mode_orig;         /* console input mode before quick edit was turned off */
static int g_con_mode_changed;

static void con_push(const char *p, DWORD n) {
    EnterCriticalSection(&g_con_lock);
    if (g_con_len + n > CON_QUEUE) {
        g_con_dropped += n;
    } else {
        for (DWORD i = 0; i < n;) {
            size_t at = (g_con_head + g_con_len) % CON_QUEUE, run = CON_QUEUE - at;
            if (run > n - i) run = n - i;
            memcpy(g_con_q + at, p + i, run);
            g_con_len += run;
            i += (DWORD)run;
        }
    }
    LeaveCriticalSection(&g_con_lock);
    SetEvent(g_con_event);
}

static DWORD WINAPI con_thread(LPVOID arg) {
    (void)arg;
    char buf[8192];
    for (;;) {
        WaitForSingleObject(g_con_event, INFINITE);
        for (;;) {
            size_t dropped = 0, n = 0;
            EnterCriticalSection(&g_con_lock);
            if (g_con_dropped && g_con_len == 0) { dropped = g_con_dropped; g_con_dropped = 0; }
            n = g_con_len < sizeof buf ? g_con_len : sizeof buf;
            size_t run = CON_QUEUE - g_con_head;
            if (run > n) run = n;
            memcpy(buf, g_con_q + g_con_head, run);
            memcpy(buf + run, g_con_q, n - run);
            g_con_head = (g_con_head + n) % CON_QUEUE;
            g_con_len -= n;
            if (n || dropped) InterlockedExchange(&g_con_busy, 1);
            LeaveCriticalSection(&g_con_lock);
            if (!n && !dropped) break;
            DWORD w;
            if (n) WriteFile(g_orig, buf, (DWORD)n, &w, NULL);
            if (dropped) {
                char m[160];
                int k = snprintf(m, sizeof m, "[log] %llu bytes of output not shown here (the console was not "
                                 "reading); all of it is in the log file\n", (unsigned long long)dropped);
                if (k > 0) WriteFile(g_orig, m, (DWORD)(k < (int)sizeof m ? k : (int)sizeof m - 1), &w, NULL);
            }
            InterlockedExchange(&g_con_busy, 0);
        }
    }
}

/* ---- The log file's size cap and repeated-line limit (the file only: the
 * console or a launcher's pipe gets every line).  D2 build 2 wrote a 595 MB
 * log, one line repeated for an hour.
 *   - Lines of the same shape (digits, and hex digits after "0x", count as
 *     one), more than LOG_SHAPE_MAX of them in a minute: the rest of that
 *     minute is counted, then one "[log] N more lines like this one ..." line
 *     with the last of them.
 *   - The file keeps its first LOG_HEAD bytes; after them, a note, then the
 *     latest part: when that grows past LOG_TAIL it is cut back to its last
 *     LOG_KEEP bytes (from a line start) with a note of what was left out, so
 *     the file stays under LOG_HEAD + LOG_TAIL (50 MB) with the start and the
 *     end of the session.  If the file cannot be cut (an output file given by
 *     the caller, `2> log.txt`), the rest is left out, with a note at the end.
 * ILLBLEED_LOG_MAX_KB=<n> sets the total (tests), ILLBLEED_LOG_LIMIT=0 turns
 * both off.  Only the tee thread (and the drain after it ended) uses this. */
#define LOG_SHAPE_MAX 50
#define LOG_SHAPES 1024
static uint64_t g_cap_head = 40ull << 20, g_cap_tail = 10ull << 20, g_cap_keep = 2ull << 20;
static int g_limit_on = 1, g_can_trim;
static uint64_t g_pos, g_tail_start, g_left_out;   /* bytes of this session in the file; where the latest part starts */
static int g_in_tail;
typedef struct { uint32_t h; ULONGLONG t0; uint32_t n, dropped; char last[240]; } log_shape;
static log_shape g_shapes[LOG_SHAPES];
static ULONGLONG g_sweep_t;
static char g_part[8192];
static size_t g_part_n;

static void cap_config(void) {
    const char *e = getenv("ILLBLEED_LOG_LIMIT");
    if (e && e[0] == '0') g_limit_on = 0;
    const char *m = getenv("ILLBLEED_LOG_MAX_KB");
    if (m && atoi(m) > 0) {
        uint64_t total = (uint64_t)atoi(m) << 10;
        g_cap_head = total * 4 / 5;
        g_cap_tail = total - g_cap_head;
        g_cap_keep = g_cap_tail / 5;
    }
}

static void file_write(const char *p, DWORD n) {
    DWORD w;
    if (WriteFile(g_file, p, n, &w, NULL)) g_pos += w;
}

static void cap_note(const char *fmt, unsigned long long a) {
    char m[300];
    int k = snprintf(m, sizeof m, fmt, a);
    if (k > 0) file_write(m, (DWORD)(k < (int)sizeof m ? k : (int)sizeof m - 1));
}

/* the latest part cut back to its last g_cap_keep bytes */
static void cap_trim(void) {
    uint64_t from = g_pos - g_cap_keep;
    char *keep = (char *)malloc((size_t)g_cap_keep);
    LARGE_INTEGER li;
    DWORD got = 0;
    li.QuadPart = (LONGLONG)from;
    if (!keep || !SetFilePointerEx(g_file, li, NULL, FILE_BEGIN) || !ReadFile(g_file, keep, (DWORD)g_cap_keep, &got, NULL)) {
        free(keep);
        li.QuadPart = (LONGLONG)g_pos;
        SetFilePointerEx(g_file, li, NULL, FILE_BEGIN);
        g_can_trim = 0;   /* cannot: the rest is left out */
        return;
    }
    const char *nl = memchr(keep, '\n', got);   /* from a line start */
    size_t skip = nl ? (size_t)(nl - keep) + 1 : 0;
    g_left_out += (from + skip) - g_tail_start;

    li.QuadPart = (LONGLONG)g_tail_start;
    SetFilePointerEx(g_file, li, NULL, FILE_BEGIN);
    g_pos = g_tail_start;
    char m[200];
    int k = snprintf(m, sizeof m, "[log] ... %.1f MB of the log left out here so far (the log keeps its start and its "
                     "latest part) ...\n", g_left_out / 1048576.0);
    if (k > 0) file_write(m, (DWORD)k);
    file_write(keep + skip, (DWORD)(got - skip));
    SetEndOfFile(g_file);
    free(keep);
}

/* a whole line (or a piece of one) for the file, under the size cap */
static void cap_write(const char *p, DWORD n) {
    if (!g_limit_on) { file_write(p, n); return; }
    if (!g_in_tail && g_pos + n > g_cap_head) {
        g_in_tail = 1;
        cap_note("[log] the log has reached %llu MB: from here it keeps only its latest part (the first part above, "
                 "the rest of the session below) ...\n", (unsigned long long)(g_cap_head >> 20));
        g_tail_start = g_pos;
    }
    if (g_in_tail && g_pos + n - g_tail_start > g_cap_tail) {
        if (g_can_trim) cap_trim();
        if (!g_can_trim) { g_left_out += n; return; }
    }
    file_write(p, n);
}

static uint32_t shape_of(const char *p, size_t n) {
    uint32_t h = 2166136261u;
    int hex = 0, prev_num = 0;
    for (size_t i = 0; i < n && i < 72; i++) {
        unsigned char ch = (unsigned char)p[i];
        if (i > 0 && p[i - 1] == '0' && (ch == 'x' || ch == 'X')) hex = 1;
        else if (!(ch >= '0' && ch <= '9') && !(hex && ((ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')))) hex = 0;
        if ((ch >= '0' && ch <= '9') || (hex && ch != 'x' && ch != 'X')) {
            if (prev_num) continue;   /* a number of any length is one '#' */
            ch = '#';
            prev_num = 1;
        } else {
            prev_num = 0;
        }
        h = (h ^ ch) * 16777619u;
    }
    return h | 1u;
}

static void shape_note(log_shape *s) {
    char m[400];
    int k = snprintf(m, sizeof m, "[log] %u more lines like this one in that minute were not written to the log: %s%s",
                     s->dropped, s->last, s->last[0] && s->last[strlen(s->last) - 1] == '\n' ? "" : "\n");
    if (k > 0) cap_write(m, (DWORD)(k < (int)sizeof m ? k : (int)sizeof m - 1));
    s->dropped = 0;
}

static void shapes_sweep(ULONGLONG now, int all) {
    for (int i = 0; i < LOG_SHAPES; i++) {
        log_shape *s = &g_shapes[i];
        if (s->h && s->dropped && (all || now - s->t0 >= 60000)) shape_note(s);
    }
    g_sweep_t = now;
}

static void line_out(const char *p, size_t n) {
    if (g_limit_on && n > 5 && strncmp(p, "[log]", 5)) {
        ULONGLONG now = GetTickCount64();
        uint32_t h = shape_of(p, n);
        log_shape *s = NULL;
        for (uint32_t k = 0; k < 16; k++) {
            log_shape *e = &g_shapes[(h + k) & (LOG_SHAPES - 1)];
            if (e->h == h || !e->h) { s = e; break; }
        }
        if (!s && !g_shapes[h & (LOG_SHAPES - 1)].dropped) {   /* full: the first slot is reused (no count is lost) */
            s = &g_shapes[h & (LOG_SHAPES - 1)];
            s->h = 0;
        }
        if (s) {
            if (!s->h || now - s->t0 >= 60000) {   /* a new minute for this shape */
                if (s->dropped) shape_note(s);
                s->h = h;
                s->t0 = now;
                s->n = 0;
            }
            if (++s->n > LOG_SHAPE_MAX) {
                s->dropped++;
                size_t c = n < sizeof s->last - 1 ? n : sizeof s->last - 2;
                memcpy(s->last, p, c);
                if (c < n && c > 0) s->last[c++] = '\n';
                s->last[c] = 0;
                return;
            }
        }
        if (now - g_sweep_t >= 60000) shapes_sweep(now, 0);
    }
    cap_write(p, (DWORD)n);
}

/* bytes for the file, split into lines (a line split across reads waits for its end) */
static void file_feed(const char *p, DWORD n) {
    if (!g_limit_on) { file_write(p, n); return; }
    while (n) {
        const char *nl = memchr(p, '\n', n);
        size_t take = nl ? (size_t)(nl - p) + 1 : n;
        if (g_part_n + take > sizeof g_part) {   /* a very long line: out as it is */
            if (g_part_n) cap_write(g_part, (DWORD)g_part_n);
            g_part_n = 0;
            cap_write(p, (DWORD)take);
        } else {
            memcpy(g_part + g_part_n, p, take);
            g_part_n += take;
            if (nl) {
                line_out(g_part, g_part_n);
                g_part_n = 0;
            }
        }
        p += take;
        n -= (DWORD)take;
    }
}

/* the end of the session: a partial last line, the counts still open */
static void file_feed_end(void) {
    if (!g_limit_on) return;
    if (g_part_n) { cap_write(g_part, (DWORD)g_part_n); g_part_n = 0; }
    shapes_sweep(GetTickCount64(), 1);
    if (!g_can_trim && g_left_out)
        cap_note("[log] %llu bytes of the latest part were left out (the log file is capped)\n",
                 (unsigned long long)g_left_out);
}

static DWORD WINAPI tee_thread(LPVOID arg) {
    (void)arg;
    static char buf[64 << 10];   /* one thread uses it; a flush-thread write-out is at most 64 KiB */
    DWORD n, w;
    while (ReadFile(g_rd, buf, sizeof buf, &n, NULL) && n) {
        file_feed(buf, n);   /* the file first, never behind the console */
        if (g_con_thread) con_push(buf, n);
        else if (g_orig != INVALID_HANDLE_VALUE) WriteFile(g_orig, buf, n, &w, NULL);   /* no queue (out of memory) */
    }
    file_feed_end();
    return 0;
}

/* close the pipe's write end (fd 2 and the std handle) and let the thread
 * copy what is left; stderr then writes to the file directly */
void sh4rt_log_flush(void) {
    fflush(stderr);
    if (!g_thread || InterlockedExchange(&g_drained, 1)) return;
    HANDLE dup = INVALID_HANDLE_VALUE;
    int fd = -1;
    if (DuplicateHandle(GetCurrentProcess(), g_file, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS))
        fd = _open_osfhandle((intptr_t)dup, _O_WRONLY | _O_APPEND | _O_BINARY);
    if (fd >= 0) {
        _dup2(fd, 2);   /* closes the pipe's write end: the thread reads the rest, then EOF */
        _close(fd);
        SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
    }
    if (WaitForSingleObject(g_thread, 2000) == WAIT_TIMEOUT) {
        /* the copy thread is stuck (in a file write): whatever is still in
         * the pipe goes to the file from here, without blocking on an empty
         * pipe (other writers may still hold its write end) */
        /* static, not on the stack: this also runs from the crash filter,
         * where a stack overflow leaves only a few KB (review round 2 N9);
         * g_drained lets only one caller in */
        static char buf[8192];
        DWORD avail = 0, n, w;
        while (PeekNamedPipe(g_rd, NULL, 0, NULL, &avail, NULL) && avail &&
               ReadFile(g_rd, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &n, NULL) && n)
            WriteFile(g_file, buf, n, &w, NULL);
    }
    if (g_con_thread) {   /* the console's last lines, if it is reading at all (at most 0.5 s) */
        for (int i = 0; i < 50; i++) {
            EnterCriticalSection(&g_con_lock);
            int idle = g_con_len == 0 && !g_con_busy;
            LeaveCriticalSection(&g_con_lock);
            if (idle) break;
            Sleep(10);
        }
    }
    if (g_con_mode_changed) {   /* the console's own setting back (a terminal the player keeps using) */
        HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_EXISTING, 0, NULL);
        if (in != INVALID_HANDLE_VALUE) {
            SetConsoleMode(in, g_con_mode_orig);
            CloseHandle(in);
        }
        g_con_mode_changed = 0;
    }
}

/* a console window: quick edit off, so a click in it does not start a text
 * selection that stops the console's writers (restored at exit) */
static void console_no_quick_edit(void) {
    HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, 0, NULL);
    if (in == INVALID_HANDLE_VALUE) return;
    DWORD mode;
    if (GetConsoleMode(in, &mode) && (mode & ENABLE_QUICK_EDIT_MODE)) {
        if (SetConsoleMode(in, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS)) {
            g_con_mode_orig = mode | ENABLE_EXTENDED_FLAGS;
            g_con_mode_changed = 1;
        }
    }
    CloseHandle(in);
}

/* "module+0xoffset" of a code address (symbolise with the build's .pdb) */
static void crash_where(char *b, size_t n, DWORD64 a) {
    HMODULE m = NULL;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)a, &m) && m) {
        char full[MAX_PATH];
        DWORD k = GetModuleFileNameA(m, full, sizeof full);
        if (k && k < sizeof full) {
            const char *s = strrchr(full, '\\');
            snprintf(name, sizeof name, "%s", s ? s + 1 : full);
        }
        snprintf(b, n, "%s+0x%llx", name, (unsigned long long)(a - (DWORD64)(uintptr_t)m));
    } else
        snprintf(b, n, "0x%llx", (unsigned long long)a);
}

/* An unhandled exception: its code, where, the address an access violation
 * touched and the call stack unwound from the faulting context (Yuki no Hi 0.4.0:
 * a rare crash after a state load left nothing but the exit code).
 *
 * The first line is written and the log flushed before anything that can
 * fail: on a stack overflow the filter has only a few KB, an unwind from a
 * corrupt stack pointer faults, and a minidump written in-process can wait
 * for ever on a lock a suspended thread holds (code review B-1).  The stack
 * walk and the minidump then run on a thread of their own (its own stack,
 * SEH-guarded walk) that the filter waits for at most CRASH_HELPER_MS; the
 * minidump itself is written by a helper process (crash_dump). */
#define CRASH_HELPER_MS 10000
static struct {
    EXCEPTION_POINTERS *e;
    DWORD thread;
    CONTEXT ctx;   /* a copy: the walk changes it */
    char where[300], line[2400], dmp[1100];
} g_crash;

static void crash_stack(void) {
#if defined(_M_X64) || defined(__x86_64__)
    if (!g_crash.e->ContextRecord) return;
    char *line = g_crash.line;
    int n = snprintf(line, sizeof g_crash.line, "[crash] stack");
    g_crash.ctx = *g_crash.e->ContextRecord;
    CONTEXT *ctx = &g_crash.ctx;
#ifdef _MSC_VER
    __try {
#else
    {
#endif
        for (int i = 0; i < 24 && ctx->Rip && n > 0 && n < (int)sizeof g_crash.line - 80; i++) {
            crash_where(g_crash.where, sizeof g_crash.where, ctx->Rip);
            n += snprintf(line + n, sizeof g_crash.line - n, " %s", g_crash.where);
            DWORD64 base = 0;
            PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx->Rip, &base, NULL);
            if (!f) {   /* a leaf function: the return address is at [rsp] */
                if (!ctx->Rsp || IsBadReadPtr((const void *)(uintptr_t)ctx->Rsp, 8)) break;
                ctx->Rip = *(const DWORD64 *)(uintptr_t)ctx->Rsp;
                ctx->Rsp += 8;
                continue;
            }
            void *hd = NULL;
            DWORD64 est = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx->Rip, f, ctx, &hd, &est, NULL);
        }
#ifdef _MSC_VER
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (n > 0 && n < (int)sizeof g_crash.line - 32) n += snprintf(line + n, sizeof g_crash.line - n, " (unwind faulted)");
    }
#else
    }
#endif
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
#endif
}

/* A minidump beside the log (<log>.crash.dmp; ILLBLEED_CRASH_DUMP=0: none):
 * the threads' stacks and registers, for a debugger with the .pdb.
 * Written in-process, MiniDumpWriteDump suspends every other thread, the
 * filter waiting for this one included, and can wait for ever on a lock a
 * suspended thread holds (the heap's): the filter's time limit could not end
 * that.  So the game's exe writes it from a helper process of its own
 * (--crash-dump, main.c: sh4rt_crash_dump_main), which reads this process
 * from outside and holds none of its locks; on the filter's time-out the
 * helper is ended.  Programs that cannot be started that way (the tests)
 * write it in-process as before. */
typedef BOOL(WINAPI *mdw_fn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                             PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
#define DUMP_TYPE ((MINIDUMP_TYPE)(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory))
static char g_self[MAX_PATH];        /* this exe, when it takes --crash-dump (sh4rt_log_crash_helper) */
static volatile HANDLE g_dump_helper;   /* the helper process while it runs */
void sh4rt_log_crash_helper(void) {
    DWORD n = GetModuleFileNameA(NULL, g_self, (DWORD)sizeof g_self);
    if (!n || n >= sizeof g_self) g_self[0] = 0;
}
int sh4rt_crash_dump_main(int argc, char **argv) {
    /* <exe> --crash-dump <pid> <tid> <exception pointers, hex> <file> */
    if (argc < 6) return 2;
    DWORD pid = strtoul(argv[2], NULL, 10), tid = strtoul(argv[3], NULL, 10);
    unsigned long long ep = _strtoui64(argv[4], NULL, 16);
    HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, FALSE, pid);
    HMODULE dh = LoadLibraryA("dbghelp.dll");
    mdw_fn mdw = dh ? (mdw_fn)(void *)GetProcAddress(dh, "MiniDumpWriteDump") : NULL;
    if (!p || !mdw) return 3;
    HANDLE f = CreateFileA(argv[5], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 4;
    MINIDUMP_EXCEPTION_INFORMATION mei;   /* 4-byte packed (dbghelp.h) */
    mei.ThreadId = tid;
    mei.ExceptionPointers = (PEXCEPTION_POINTERS)(uintptr_t)ep;
    mei.ClientPointers = TRUE;   /* the address is in the crashed process */
    BOOL ok = mdw(p, pid, f, DUMP_TYPE, &mei, NULL, NULL);
    CloseHandle(f);
    CloseHandle(p);
    return ok ? 0 : 5;
}
static void crash_dump(void) {
    const char *off = getenv("ILLBLEED_CRASH_DUMP");
    const char *lp = sh4rt_log_path();
    if ((off && off[0] == '0') || !lp) return;
    snprintf(g_crash.dmp, sizeof g_crash.dmp, "%s.crash.dmp", lp);
    BOOL ok = FALSE;
    if (g_self[0]) {   /* the helper process */
        static char cmd[MAX_PATH + 1300];
        snprintf(cmd, sizeof cmd, "\"%s\" --crash-dump %lu %lu %llx \"%s\"", g_self, (unsigned long)GetCurrentProcessId(),
                 (unsigned long)g_crash.thread, (unsigned long long)(uintptr_t)g_crash.e, g_crash.dmp);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        if (CreateProcessA(g_self, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread);
            g_dump_helper = pi.hProcess;   /* crash_report ends it on its time-out and closes it */
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            ok = GetExitCodeProcess(pi.hProcess, &code) && code == 0;
        }
    } else {
        HMODULE dh = LoadLibraryA("dbghelp.dll");
        mdw_fn mdw = dh ? (mdw_fn)(void *)GetProcAddress(dh, "MiniDumpWriteDump") : NULL;
        HANDLE f = mdw ? CreateFileA(g_crash.dmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                       : INVALID_HANDLE_VALUE;
        if (f == INVALID_HANDLE_VALUE) return;
        MINIDUMP_EXCEPTION_INFORMATION mei;   /* 4-byte packed (dbghelp.h) */
        mei.ThreadId = g_crash.thread;        /* the faulting thread, not this helper */
        mei.ExceptionPointers = g_crash.e;
        mei.ClientPointers = FALSE;
        ok = mdw(GetCurrentProcess(), GetCurrentProcessId(), f, DUMP_TYPE, &mei, NULL, NULL);
        CloseHandle(f);
    }
    fprintf(stderr, "[crash] %s %s\n", ok ? "minidump written to" : "could not write the minidump", g_crash.dmp);
    fflush(stderr);
}

static void crash_wait_helper(void);
static DWORD WINAPI crash_helper(LPVOID arg) {
    (void)arg;
    if (g_crash.e->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        /* the fixed line is out (crash_overflow_line): where it was, with this thread's stack */
        crash_where(g_crash.where, sizeof g_crash.where, (DWORD64)(uintptr_t)g_crash.e->ExceptionRecord->ExceptionAddress);
        fprintf(stderr, "[crash] stack overflow at %s\n", g_crash.where);
        fflush(stderr);
    }
    crash_stack();
    crash_dump();
    return 0;
}

/* A stack overflow's first line: the faulting thread or fiber has only the
 * stack guarantee left (sh4rt_log_stack_guarantee: 64 KiB on the emulation
 * thread and the game's fibers; about a page elsewhere), so no formatting
 * library, no module lookup, no locals of any size: a fixed text and the raw
 * address, written straight to the log file (it can come a few lines before
 * the buffered ones the flush adds) */
static void crash_overflow_line(const void *addr) {
    static char b[96];
    static const char head[] = "[crash] exception 0xC00000FD (stack overflow) at 0x";
    int n = 0;
    for (const char *s = head; *s; s++) b[n++] = *s;
    unsigned long long a = (unsigned long long)(uintptr_t)addr;
    for (int sh = 60; sh >= 0; sh -= 4) b[n++] = "0123456789ABCDEF"[(a >> sh) & 15];
    b[n++] = '\n';
    HANDLE h = g_file != INVALID_HANDLE_VALUE ? g_file : GetStdHandle(STD_ERROR_HANDLE);
    DWORD w;
    if (h && h != INVALID_HANDLE_VALUE && WriteFile(h, b, (DWORD)n, &w, NULL) && h == g_file) g_pos += w;
}
void sh4rt_log_stack_guarantee(void) {
    ULONG guarantee = 64u << 10;
    SetThreadStackGuarantee(&guarantee);
}

static void crash_report(EXCEPTION_POINTERS *e) {
    static volatile LONG once;
    if (!e || !e->ExceptionRecord || InterlockedExchange(&once, 1)) return;
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    g_crash.e = e;
    g_crash.thread = GetCurrentThreadId();
    if (r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        crash_overflow_line(r->ExceptionAddress);   /* before anything that needs stack */
        sh4rt_log_flush();                          /* then the rest of the log */
        crash_wait_helper();                        /* where it was, the walk and the dump: on the helper's stack */
        return;
    }
    char *line = g_crash.line;
    crash_where(g_crash.where, sizeof g_crash.where, (DWORD64)(uintptr_t)r->ExceptionAddress);
    int n = snprintf(line, sizeof g_crash.line, "[crash] exception 0x%08lX at %s", (unsigned long)r->ExceptionCode, g_crash.where);
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && n > 0 && n < (int)sizeof g_crash.line)
        snprintf(line + n, sizeof g_crash.line - n, " (%s 0x%llx)",
                 r->ExceptionInformation[0] == 0 ? "reading" : r->ExceptionInformation[0] == 8 ? "executing" : "writing",
                 (unsigned long long)r->ExceptionInformation[1]);
    fputs(line, stderr);
    fputs("\n", stderr);
    sh4rt_log_flush();   /* the log so far is in the file; stderr now writes to it directly */
    crash_wait_helper();
}

/* the stack walk and the minidump on a thread of their own, waited for at most CRASH_HELPER_MS */
static void crash_wait_helper(void) {
    g_dump_helper = NULL;
    HANDLE h = CreateThread(NULL, 1u << 20, crash_helper, NULL, 0, NULL);
    if (!h) return;
    const DWORD w = WaitForSingleObject(h, CRASH_HELPER_MS);
    HANDLE helper = g_dump_helper;
    if (w == WAIT_TIMEOUT && helper) TerminateProcess(helper, 1);   /* our own helper, by its handle */
    if (w == WAIT_TIMEOUT) {
        fputs("[crash] the stack walk / minidump did not finish (10 s): left\n", stderr);
        fflush(stderr);
    }
    CloseHandle(h);
    if (w != WAIT_TIMEOUT && helper) CloseHandle(helper);   /* on a time-out crash_dump may still use it: left open */
}

/* One crash is reported.  A second thread that faults meanwhile (the
 * report's own helper thread included) waits for that report (at most 30 s)
 * instead of ending the process under it; the reporting thread faulting
 * again inside its own report goes straight on. */
static volatile LONG g_crash_tid, g_crash_done;
static LONG WINAPI log_crash_filter(EXCEPTION_POINTERS *e) {
    const LONG me = (LONG)GetCurrentThreadId();
    const LONG first = InterlockedCompareExchange(&g_crash_tid, me, 0);
    if (first == 0) {
        crash_report(e);     /* it flushes the log after its first line */
        sh4rt_log_flush();   /* (already done: a second call returns at once) */
        InterlockedExchange(&g_crash_done, 1);
    } else if (first != me) {
        for (int i = 0; i < 600 && !g_crash_done; i++) Sleep(50);
    }
    return g_prev_filter ? g_prev_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
static void log_abort(int sig) {
    (void)sig;
    sh4rt_log_flush();
    signal(SIGABRT, SIG_DFL);
    abort();
}

static int default_dir(char *d, size_t cap) {
    const char *dir = getenv("ILLBLEED_SAVESTATE_DIR");
    if (dir && *dir) { snprintf(d, cap, "%s", dir); return 0; }
    const char *vmu = getenv("ILLBLEED_VMU");
    if (vmu && *vmu) {
        snprintf(d, cap, "%s", vmu);
        char *s = strrchr(d, '\\'), *s2 = strrchr(d, '/');
        if (s2 > s) s = s2;
        if (s) *s = 0;
        else snprintf(d, cap, ".");
        return 0;
    }
    char exe[1024];
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof exe);
    if (n == 0 || n >= sizeof exe) return -1;
    char *s = strrchr(exe, '\\');
    if (s) s[1] = 0;
    else exe[0] = 0;
    snprintf(d, cap, "%ssaves", exe);
    CreateDirectoryA(d, NULL);
    return 0;
}

/* stderr buffered (see the top of the file): a thread writes it out every
 * 100 ms, so the log stays live (a play-test watcher, a hang) */
static volatile LONG64 g_flush_max_us;   /* the longest fflush(stderr) of the flush thread since the last take */
static volatile LONG g_flush_slow;       /* how many of them took 20 ms or more */
static DWORD WINAPI flush_thread(LPVOID arg) {
    (void)arg;
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    for (;;) {
        Sleep(100);
        /* fflush holds the stream lock while it writes: every fprintf(stderr) of
         * the game waits that long (into the pipe: microseconds; into a disk file
         * opened write-through, as play.ps1 does: up to the disk's latency) */
        QueryPerformanceCounter(&a);
        fflush(stderr);
        QueryPerformanceCounter(&b);
        LONG64 us = (LONG64)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart);
        if (us >= 20000) InterlockedIncrement(&g_flush_slow);
        for (LONG64 m = g_flush_max_us; us > m; m = g_flush_max_us)
            if (InterlockedCompareExchange64(&g_flush_max_us, us, m) == m) break;
    }
}
double sh4rt_log_flush_take(unsigned *slow) {
    if (slow) *slow = (unsigned)InterlockedExchange(&g_flush_slow, 0);
    return (double)InterlockedExchange64(&g_flush_max_us, 0) / 1000.0;
}
static void (*volatile g_quit_hook)(void);
void sh4rt_log_set_quit_hook(void (*hook)(void)) { g_quit_hook = hook; }
/* Ctrl+C / Ctrl+Break / the console closed: the default handler's
 * ExitProcess runs no exit handler (the settings, the display mode, the
 * pipe's last lines, the console's quick edit mode).  The emulation thread
 * is asked to exit() instead (it does at its next picture, ending this
 * thread with the process); if it does not within 3 s (CTRL_CLOSE allows 5),
 * the log is flushed (which also puts quick edit back) and the default
 * handler ends the process.  Review round 2 N9 and round 1.
 * The request is posted before anything that takes the stderr lock, and the
 * fallback's flush runs on a thread of its own, waited for at most 1.5 s:
 * with the emulation thread blocked in fprintf holding that lock, flushing
 * first blocked the handler before the request and the fallback alike
 * (review round 3 R3-8).  3 + 1.5 s stays inside CTRL_CLOSE's 5 s. */
static DWORD WINAPI ctrl_flush_main(LPVOID arg) {
    (void)arg;
    sh4rt_log_flush();
    return 0;
}
static BOOL WINAPI log_ctrl_handler(DWORD type) {
    void (*hook)(void) = g_quit_hook;
    if (hook && (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT ||
                 type == CTRL_SHUTDOWN_EVENT)) {
        hook();   /* lock-free (an interlocked flag) */
        Sleep(3000);
    }
    HANDLE t = CreateThread(NULL, 0, ctrl_flush_main, NULL, 0, NULL);
    if (t) {
        WaitForSingleObject(t, 1500);
        CloseHandle(t);
    } else {
        sh4rt_log_flush();
    }
    return FALSE;
}
static void log_init_target(void);
static int log_pipe(HANDLE orig, int console);
void sh4rt_log_init(void) {
    /* the emulation thread (this one) keeps 64 KiB of stack for its crash
     * report after a stack overflow (else about a page: the report's first
     * line could end the process before it is out); the game's host fibers
     * set their own (fiber.c fiber_main: the guarantee is per fiber) */
    sh4rt_log_stack_guarantee();
    cap_config();
    log_init_target();
    if (setvbuf(stderr, NULL, _IOFBF, 1 << 16) == 0) {
        HANDLE t = CreateThread(NULL, 0, flush_thread, NULL, 0, NULL);
        /* above the emulation thread: it holds the stream lock across each
         * write-out into the pipe (microseconds), and preempted in there by
         * other processes' threads it would hold up every fprintf(stderr)
         * of the game meanwhile; it sleeps 100 ms between write-outs */
        if (t) SetThreadPriority(t, THREAD_PRIORITY_HIGHEST);
        if (t) CloseHandle(t);
        else setvbuf(stderr, NULL, _IONBF, 0);   /* nobody to write it out: as before */
    }
    if (!g_prev_filter) {
        g_prev_filter = SetUnhandledExceptionFilter(log_crash_filter);
        signal(SIGABRT, log_abort);
    }
    SetConsoleCtrlHandler(log_ctrl_handler, TRUE);
}

/* h is the file at path (both name the same file on disk) */
static int same_file(HANDLE h, const char *path) {
    HANDLE p = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (p == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION a, b;
    int same = GetFileInformationByHandle(h, &a) && GetFileInformationByHandle(p, &b) &&
               a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
               a.nFileIndexLow == b.nFileIndexLow;
    CloseHandle(p);
    return same;
}

static void log_init_target(void) {
    const char *e = getenv("ILLBLEED_LOG");
    if (e && (!strcmp(e, "0") || !_stricmp(e, "none") || !_stricmp(e, "off"))) return;
    HANDLE eh = GetStdHandle(STD_ERROR_HANDLE);
    DWORD type = eh && eh != INVALID_HANDLE_VALUE ? GetFileType(eh) : FILE_TYPE_UNKNOWN;
    /* The error output already goes to a file.  When that file is the log
     * itself (tools/play.ps1: build\play\log.txt beside its ILLBLEED_VMU) it
     * stays the only log, as before.  Any other file (a launcher capturing
     * the output into its own file, `2> out.txt`) is teed like a pipe or a
     * console: saves\log.txt is still written, so a player's log is where
     * the README and the bug report look for it (1.0.x: RecompLauncher). */
    char want[1024];
    want[0] = 0;
    if (type == FILE_TYPE_DISK && !(e && *e)) {
        char d[900];
        if (default_dir(d, sizeof d) == 0) snprintf(want, sizeof want, "%s\\log.txt", d);
        if (want[0] && same_file(eh, want)) want[0] = 0;
    }
    int stderr_is_log = type == FILE_TYPE_DISK && !(e && *e) && !want[0];
stderr_file:
    if (stderr_is_log) {      /* already the log file */
        WCHAR w[1024];
        DWORD n = GetFinalPathNameByHandleW(eh, w, 1024, FILE_NAME_NORMALIZED);
        if (n && n < 1024) {
            const WCHAR *p = w;
            if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
            WideCharToMultiByte(CP_ACP, 0, p, -1, g_log_path, (int)sizeof g_log_path, NULL, NULL);
        }
        g_path_h = eh;
        /* written through a pipe all the same (the top of the file); on any
         * failure stderr keeps writing to the file itself */
        HANDLE dup = INVALID_HANDLE_VALUE;
        const char *direct = getenv("ILLBLEED_LOG_DIRECT");   /* =1: the old direct writes, for A/B tests */
        if (!(direct && direct[0] == '1') && DuplicateHandle(GetCurrentProcess(), eh, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            fflush(stderr);
            g_file = dup;
            if (log_pipe(INVALID_HANDLE_VALUE, 0) == 0) {
                g_path_h = dup;   /* eh was fd 2's handle: _dup2 closed it */
            } else {
                CloseHandle(dup);
                g_file = INVALID_HANDLE_VALUE;
            }
        }
        return;
    }
    if (e && *e) {
        snprintf(g_log_path, sizeof g_log_path, "%s", e);
    } else if (want[0]) {
        snprintf(g_log_path, sizeof g_log_path, "%s", want);
    } else {
        char d[900];
        if (default_dir(d, sizeof d) != 0) return;
        snprintf(g_log_path, sizeof g_log_path, "%s\\log.txt", d);
    }
    /* keep the previous session: log.txt -> log.prev.txt */
    char prev[1100];
    const char *dot = strrchr(g_log_path, '.');
    const char *sep = strrchr(g_log_path, '\\'), *sep2 = strrchr(g_log_path, '/');
    if (sep2 > sep) sep = sep2;
    if (dot && (!sep || dot > sep))
        snprintf(prev, sizeof prev, "%.*s.prev%s", (int)(dot - g_log_path), g_log_path, dot);
    else
        snprintf(prev, sizeof prev, "%s.prev", g_log_path);
    MoveFileExA(g_log_path, prev, MOVEFILE_REPLACE_EXISTING);
    /* read and write (not append-only): the size cap cuts the latest part back (cap_trim) */
    g_file = CreateFileA(g_log_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_file == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "[log] cannot write %s (error %lu): no log file\n", g_log_path, (unsigned long)GetLastError());
        g_log_path[0] = 0;
        if (want[0]) {   /* the file the output already goes to stays the log, as before */
            want[0] = 0;
            stderr_is_log = 1;
            goto stderr_file;
        }
        return;
    }
    fflush(stderr);
    int has_output = type == FILE_TYPE_CHAR || type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
    g_can_trim = 1;
    if (log_pipe(has_output ? eh : INVALID_HANDLE_VALUE, type == FILE_TYPE_CHAR) == 0) {
        g_path_h = g_file;   /* never closed */
        return;
    }
    /* no pipe: straight to the file (freopen also works when the process
     * started without a valid fd 2) */
    CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    if (!freopen(g_log_path, "ab", stderr)) { g_log_path[0] = 0; return; }
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
    g_path_h = (HANDLE)_get_osfhandle(_fileno(stderr));
}

/* fd 2 into a pipe that tee_thread copies to g_file and, if orig is a valid
 * handle (a console or a launcher's pipe), to orig through the console queue.
 * 0 on success; on failure nothing is changed but g_rd */
static int log_pipe(HANDLE orig, int console) {
    HANDLE wr = NULL, keep = INVALID_HANDLE_VALUE;
    /* copied before _dup2, which closes fd 2's handle (orig) */
    if (orig != INVALID_HANDLE_VALUE &&
        !DuplicateHandle(GetCurrentProcess(), orig, GetCurrentProcess(), &keep, 0, FALSE, DUPLICATE_SAME_ACCESS))
        keep = INVALID_HANDLE_VALUE;
    /* 1 MiB: the copy thread stuck in a slow file write holds up the game's
     * writes only once that much is waiting */
    int fd = -1;
    if (CreatePipe(&g_rd, &wr, NULL, 1u << 20)) {
        fd = _open_osfhandle((intptr_t)wr, _O_WRONLY | _O_BINARY);
        if (fd < 0) CloseHandle(wr);
    } else {
        g_rd = NULL;
    }
    if (fd < 0 || _dup2(fd, 2) != 0) {
        if (fd >= 0) _close(fd);
        if (g_rd) CloseHandle(g_rd);
        g_rd = NULL;
        if (keep != INVALID_HANDLE_VALUE) CloseHandle(keep);
        return -1;
    }
    _close(fd);
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
    /* a file (a launcher capturing the output into its own file) is written
     * by the copy thread itself, after the log file: a disk never stops
     * reading as a console or a pipe can, and through the queue a burst
     * bigger than it would be dropped from that file */
    if (keep != INVALID_HANDLE_VALUE && GetFileType(keep) == FILE_TYPE_DISK) {
        g_orig = keep;
    } else if (keep != INVALID_HANDLE_VALUE) {
        g_orig = keep;
        InitializeCriticalSection(&g_con_lock);
        g_con_q = (char *)malloc(CON_QUEUE);
        g_con_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        if (g_con_q && g_con_event) g_con_thread = CreateThread(NULL, 0, con_thread, NULL, 0, NULL);
        if (console) console_no_quick_edit();
    }
    g_thread = CreateThread(NULL, 0, tee_thread, NULL, 0, NULL);
    atexit(sh4rt_log_flush);
    return 0;
}
#else
/* Other hosts (docs/PORTABILITY.md): the log is the error output itself.
 * stderr is reopened onto the log file (the previous one kept as
 * <name>.prev<ext>), fully buffered, written out by a host.h thread every
 * 100 ms and at exit.  No tee to a console: on the Switch there is none, and
 * nxlink's stdout is separate. */
#include <errno.h>
#include <sys/stat.h>
#include "host.h"

static volatile int32_t g_px_flush_ms_x100;   /* the longest write-out this period, 1/100 ms */
static volatile int32_t g_px_flush_slow;

const char *sh4rt_log_path(void) { return g_log_path[0] ? g_log_path : NULL; }

double sh4rt_log_flush_take(unsigned *slow) {
    if (slow) *slow = (unsigned)host_atomic_xchg32(&g_px_flush_slow, 0);
    return host_atomic_xchg32(&g_px_flush_ms_x100, 0) / 100.0;
}

void sh4rt_log_flush(void) {
    int64_t t0 = host_ticks();
    fflush(stderr);
    double ms = host_ticks_to_ms(host_ticks() - t0);
    int32_t x = (int32_t)(ms * 100.0);
    if (x > host_atomic_load32(&g_px_flush_ms_x100)) host_atomic_store32(&g_px_flush_ms_x100, x);
    if (ms >= 20.0) host_atomic_inc32(&g_px_flush_slow);
}

void sh4rt_log_set_quit_hook(void (*hook)(void)) { (void)hook; }
void sh4rt_log_crash_helper(void) {}
int sh4rt_crash_dump_main(int argc, char **argv) { (void)argc; (void)argv; return 2; }
void sh4rt_log_stack_guarantee(void) {}

static void logpx_flush_thread(void *arg) {
    (void)arg;
    for (;;) {
        host_sleep_ms(100);
        sh4rt_log_flush();
    }
}

/* the directory of a path (without the separator), or "." */
static void logpx_dir_of(const char *p, char *out, size_t cap) {
    snprintf(out, cap, "%s", p);
    char *s = strrchr(out, '/');
    if (s) *s = 0;
    else snprintf(out, cap, ".");
}

void sh4rt_log_init(void) {
    const char *e = getenv("ILLBLEED_LOG");
    if (e && (!strcmp(e, "0") || !strcmp(e, "none") || !strcmp(e, "off"))) return;
    if (e && *e) {
        snprintf(g_log_path, sizeof g_log_path, "%s", e);
    } else {
        /* where the saves are: $ILLBLEED_SAVESTATE_DIR, else the folder of
         * $ILLBLEED_VMU, else saves/ (the current folder is the game's own:
         * on the Switch, the .nro's) */
        const char *ss = getenv("ILLBLEED_SAVESTATE_DIR"), *vmu = getenv("ILLBLEED_VMU");
        char dir[1024];
        if (ss && *ss) snprintf(dir, sizeof dir, "%s", ss);
        else if (vmu && *vmu) logpx_dir_of(vmu, dir, sizeof dir);
        else snprintf(dir, sizeof dir, "saves");
        mkdir(dir, 0777);
        snprintf(g_log_path, sizeof g_log_path, "%s/log.txt", dir);
    }
    /* keep the previous session's log as <name>.prev<ext> */
    char prev[1100];
    const char *dot = strrchr(g_log_path, '.'), *sl = strrchr(g_log_path, '/');
    if (dot && (!sl || dot > sl))
        snprintf(prev, sizeof prev, "%.*s.prev%s", (int)(dot - g_log_path), g_log_path, dot);
    else
        snprintf(prev, sizeof prev, "%s.prev", g_log_path);
    remove(prev);
    rename(g_log_path, prev);
    /* opened once first: a failed freopen would leave no stderr at all */
    FILE *probe = fopen(g_log_path, "w");
    if (!probe) {
        g_log_path[0] = 0;
        return;
    }
    fclose(probe);
    if (!freopen(g_log_path, "w", stderr)) {
        g_log_path[0] = 0;
        return;
    }
    setvbuf(stderr, NULL, _IOFBF, 64 * 1024);
    host_thread_start(logpx_flush_thread, NULL, HOST_PRIO_BELOW_NORMAL);
    atexit(sh4rt_log_flush);
}
#endif
