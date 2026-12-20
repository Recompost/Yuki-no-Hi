/* host.h -- the runtime's host layer (docs/PORTABILITY.md, step 2): time,
 * sleep, threads, locks, events, one-time init and atomics.
 *
 * Windows: runtime/src/host_win32.c, the same calls the runtime made before
 * (QueryPerformanceCounter, Sleep, CreateThread + SetThreadPriority, SRWLOCK,
 * auto/manual-reset events, InitOnce), so behaviour is unchanged.
 * Elsewhere: runtime/src/host_posix.c (pthreads; libnx provides them on the
 * Switch, with the system tick and svcSleepThread for time and sleep).
 *
 * The atomics are inline: compiler builtins (clang, clang-cl, GCC) or the
 * Interlocked intrinsics (MSVC cl), sequentially consistent throughout, as
 * the Interlocked calls they replace. */
#ifndef HOST_H
#define HOST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- time ---- */
int64_t host_ticks(void);          /* monotonic counter (QueryPerformanceCounter on Windows) */
int64_t host_tick_freq(void);      /* its ticks per second */
double host_ticks_to_ms(int64_t ticks);
void host_sleep_ms(uint32_t ms);   /* Sleep(ms); 0 yields */

/* ---- threads ---- */
enum {
    HOST_PRIO_LOWEST = -2,
    HOST_PRIO_BELOW_NORMAL = -1,
    HOST_PRIO_NORMAL = 0,
    HOST_PRIO_ABOVE_NORMAL = 1,
    HOST_PRIO_HIGHEST = 2,
    HOST_PRIO_TIME_CRITICAL = 15
};
typedef struct host_thread host_thread;
/* starts fn(arg) on a new thread at the given priority; NULL on failure.
 * The thread is never joined: the runtime's threads run until exit. */
host_thread *host_thread_start(void (*fn)(void *), void *arg, int prio);
int host_thread_is_current(const host_thread *t);
void host_thread_set_priority(host_thread *t, int prio);
void host_thread_set_priority_self(int prio);
int host_cpu_count(void);                   /* the cores this process may use (the Switch: 3) */
void host_thread_set_core_self(int core);   /* the Switch: moves the calling thread there; elsewhere nothing */

/* ---- worker pool (host_pool.c; the software renderer and texture decoding
 * off Windows, which keeps its own threads) ----
 * Runs fn(ctx, i) for i = 0 .. n-1 and returns when every call has returned:
 * i = 0 on the calling thread, the others on persistent workers (made on
 * first use; on the Switch, worker k runs on core 1 + (k - 1) % 2, the
 * emulation keeping core 0).  An index no worker can take runs on the caller.
 * Calls are serialised; fn must not call host_pool_run. */
#define HOST_POOL_MAX 15                    /* workers at most (n <= 16) */
void host_pool_run(int n, void (*fn)(void *ctx, int i), void *ctx);

/* ---- locks (non-recursive; statically initialisable) ---- */
#ifdef _WIN32
typedef struct { void *opaque; } host_lock;          /* an SRWLOCK */
#define HOST_LOCK_INIT { 0 }
#else
#include <pthread.h>
typedef struct { pthread_mutex_t m; } host_lock;
#define HOST_LOCK_INIT { PTHREAD_MUTEX_INITIALIZER }
#endif
void host_lock_acquire(host_lock *l);
int host_lock_try(host_lock *l);       /* 1: acquired */
void host_lock_release(host_lock *l);

/* ---- events (Win32 semantics: auto-reset wakes one waiter and clears) ---- */
#define HOST_WAIT_FOREVER 0xFFFFFFFFu
typedef struct host_event host_event;
host_event *host_event_create(int manual_reset);
void host_event_set(host_event *e);
void host_event_reset(host_event *e);
int host_event_wait(host_event *e, uint32_t ms);   /* 1 signalled, 0 timed out */
void host_event_destroy(host_event *e);

/* ---- one-time init ---- */
#ifdef _WIN32
typedef struct { void *opaque; } host_once;          /* an INIT_ONCE */
#define HOST_ONCE_INIT { 0 }
#else
typedef struct { pthread_once_t o; } host_once;
#define HOST_ONCE_INIT { PTHREAD_ONCE_INIT }
#endif
void host_call_once(host_once *o, void (*fn)(void));

/* ---- files ---- */
#ifdef _WIN32
#define HOST_SEP "\\"
#else
#define HOST_SEP "/"
#endif
int host_mkdir(const char *path);                        /* 0: made or already there */
/* rename `from` over `to`, replacing it (MoveFileEx REPLACE_EXISTING on
 * Windows; the Switch's file system refuses to rename onto a file, so the
 * old one is removed first there).  0 on success. */
int host_replace_file(const char *from, const char *to);

/* ---- atomics (sequentially consistent) ---- */
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static __forceinline int32_t host_atomic_load32(volatile int32_t *p) { return (int32_t)_InterlockedCompareExchange((volatile long *)p, 0, 0); }
static __forceinline int32_t host_atomic_xchg32(volatile int32_t *p, int32_t v) { return (int32_t)_InterlockedExchange((volatile long *)p, (long)v); }
static __forceinline int32_t host_atomic_add32(volatile int32_t *p, int32_t v) { return (int32_t)_InterlockedExchangeAdd((volatile long *)p, (long)v) + v; }
static __forceinline int32_t host_atomic_cas32(volatile int32_t *p, int32_t expect, int32_t v) { return (int32_t)_InterlockedCompareExchange((volatile long *)p, (long)v, (long)expect); }
static __forceinline int64_t host_atomic_load64(volatile int64_t *p) { return _InterlockedCompareExchange64((volatile __int64 *)p, 0, 0); }
static __forceinline int64_t host_atomic_xchg64(volatile int64_t *p, int64_t v) { return _InterlockedExchange64((volatile __int64 *)p, v); }
static __forceinline int64_t host_atomic_add64(volatile int64_t *p, int64_t v) { return _InterlockedExchangeAdd64((volatile __int64 *)p, v) + v; }
static __forceinline void *host_atomic_xchg_ptr(void *volatile *p, void *v) { return _InterlockedExchangePointer(p, v); }
static __forceinline void *host_atomic_load_ptr(void *volatile *p) { return _InterlockedCompareExchangePointer(p, 0, 0); }
#else
static inline int32_t host_atomic_load32(volatile int32_t *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline int32_t host_atomic_xchg32(volatile int32_t *p, int32_t v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline int32_t host_atomic_add32(volatile int32_t *p, int32_t v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static inline int32_t host_atomic_cas32(volatile int32_t *p, int32_t expect, int32_t v) {
    __atomic_compare_exchange_n(p, &expect, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expect;   /* the value before, as InterlockedCompareExchange */
}
static inline int64_t host_atomic_load64(volatile int64_t *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline int64_t host_atomic_xchg64(volatile int64_t *p, int64_t v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline int64_t host_atomic_add64(volatile int64_t *p, int64_t v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static inline void *host_atomic_xchg_ptr(void *volatile *p, void *v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline void *host_atomic_load_ptr(void *volatile *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
#endif
#define host_atomic_store32(p, v) ((void)host_atomic_xchg32((p), (v)))
#define host_atomic_store64(p, v) ((void)host_atomic_xchg64((p), (v)))
#define host_atomic_inc32(p) host_atomic_add32((p), 1)
#define host_atomic_dec32(p) host_atomic_add32((p), -1)
#define host_atomic_inc64(p) host_atomic_add64((p), 1)

#ifdef __cplusplus
}
#endif
#endif /* HOST_H */
