/* host_win32.c -- host.h on Windows: the calls the runtime made directly
 * before the host layer (docs/PORTABILITY.md, step 2). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>

#include "host.h"

_Static_assert(sizeof(host_lock) == sizeof(SRWLOCK), "host_lock holds an SRWLOCK");
_Static_assert(sizeof(host_once) == sizeof(INIT_ONCE), "host_once holds an INIT_ONCE");

/* ---- time ---- */
static int64_t g_freq;

int64_t host_ticks(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

int64_t host_tick_freq(void) {
    if (!g_freq) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_freq = f.QuadPart;
    }
    return g_freq;
}

double host_ticks_to_ms(int64_t ticks) { return (double)ticks * 1000.0 / (double)host_tick_freq(); }

void host_sleep_ms(uint32_t ms) { Sleep(ms); }

/* ---- threads ---- */
struct host_thread {
    HANDLE h;
    DWORD id;
    void (*fn)(void *);
    void *arg;
};

static int win_prio(int prio) {
    switch (prio) {
    case HOST_PRIO_LOWEST: return THREAD_PRIORITY_LOWEST;
    case HOST_PRIO_BELOW_NORMAL: return THREAD_PRIORITY_BELOW_NORMAL;
    case HOST_PRIO_ABOVE_NORMAL: return THREAD_PRIORITY_ABOVE_NORMAL;
    case HOST_PRIO_HIGHEST: return THREAD_PRIORITY_HIGHEST;
    case HOST_PRIO_TIME_CRITICAL: return THREAD_PRIORITY_TIME_CRITICAL;
    default: return THREAD_PRIORITY_NORMAL;
    }
}

static DWORD WINAPI hostw_thread_main(LPVOID p) {
    host_thread *t = (host_thread *)p;
    t->fn(t->arg);
    return 0;
}

host_thread *host_thread_start(void (*fn)(void *), void *arg, int prio) {
    host_thread *t = (host_thread *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    t->h = CreateThread(NULL, 0, hostw_thread_main, t, 0, &t->id);
    if (!t->h) { free(t); return NULL; }
    if (prio != HOST_PRIO_NORMAL) SetThreadPriority(t->h, win_prio(prio));
    return t;
}

int host_thread_is_current(const host_thread *t) { return t && GetCurrentThreadId() == t->id; }
void host_thread_set_priority(host_thread *t, int prio) { if (t) SetThreadPriority(t->h, win_prio(prio)); }
void host_thread_set_priority_self(int prio) { SetThreadPriority(GetCurrentThread(), win_prio(prio)); }
int host_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (int)si.dwNumberOfProcessors : 1;
}
void host_thread_set_core_self(int core) { (void)core; }   /* the scheduler places threads */

/* ---- locks ---- */
void host_lock_acquire(host_lock *l) { AcquireSRWLockExclusive((PSRWLOCK)l); }
int host_lock_try(host_lock *l) { return TryAcquireSRWLockExclusive((PSRWLOCK)l) != 0; }
void host_lock_release(host_lock *l) { ReleaseSRWLockExclusive((PSRWLOCK)l); }

/* ---- events: the handle itself ---- */
host_event *host_event_create(int manual_reset) { return (host_event *)CreateEventW(NULL, manual_reset ? TRUE : FALSE, FALSE, NULL); }
void host_event_set(host_event *e) { SetEvent((HANDLE)e); }
void host_event_reset(host_event *e) { ResetEvent((HANDLE)e); }
int host_event_wait(host_event *e, uint32_t ms) {
    return WaitForSingleObject((HANDLE)e, ms == HOST_WAIT_FOREVER ? INFINITE : (DWORD)ms) == WAIT_OBJECT_0;
}
void host_event_destroy(host_event *e) { if (e) CloseHandle((HANDLE)e); }

/* ---- files ---- */
int host_mkdir(const char *path) {
    return CreateDirectoryA(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS ? 0 : -1;
}
int host_replace_file(const char *from, const char *to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

/* ---- one-time init ---- */
static BOOL CALLBACK once_main(PINIT_ONCE o, PVOID fn, PVOID *ctx) {
    (void)o; (void)ctx;
    ((void (*)(void))fn)();
    return TRUE;
}
void host_call_once(host_once *o, void (*fn)(void)) {
    InitOnceExecuteOnce((PINIT_ONCE)o, once_main, (PVOID)fn, NULL);
}
#endif /* _WIN32 */
