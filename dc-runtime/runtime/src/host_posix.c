/* host_posix.c -- host.h on POSIX hosts: Linux and the Switch (libnx
 * implements pthreads; time and sleep use the system tick and
 * svcSleepThread there).  docs/PORTABILITY.md, step 2.
 *
 * Thread priorities are not applied on Linux (they need privileges).  On the
 * Switch the host threads get their own cores and priorities (below). */
#ifndef _WIN32
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

#include "host.h"

/* ---- time ---- */
int64_t host_ticks(void) {
#ifdef __SWITCH__
    return (int64_t)armGetSystemTick();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
#endif
}

int64_t host_tick_freq(void) {
#ifdef __SWITCH__
    return (int64_t)armGetSystemTickFreq();
#else
    return 1000000000;
#endif
}

double host_ticks_to_ms(int64_t ticks) { return (double)ticks * 1000.0 / (double)host_tick_freq(); }

void host_sleep_ms(uint32_t ms) {
#ifdef __SWITCH__
    svcSleepThread(ms ? (int64_t)ms * 1000000 : 0);   /* 0 yields */
#else
    if (!ms) { sched_yield(); return; }
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
#endif
}

/* ---- threads ---- */
struct host_thread {
    pthread_t th;
    void (*fn)(void *);
    void *arg;
    int prio;            /* HOST_PRIO_*, the latest asked for */
    uint32_t handle;     /* Switch: the kernel thread's handle, once it runs */
};

#ifdef __SWITCH__
/* The Switch: libnx starts every thread on the process's default core (core
 * 0, where the emulation runs) at the main thread's priority (44; lower
 * numbers run first).  The host threads move to core 1 (audio, disc, pad:
 * normal and above) or core 2 (the log: below normal), so none of them takes
 * time from the emulation's core, and get kernel priorities around 44. */
static int sw_prio(int prio) {
    switch (prio) {
    case HOST_PRIO_LOWEST: return 46;
    case HOST_PRIO_BELOW_NORMAL: return 45;
    case HOST_PRIO_ABOVE_NORMAL: return 43;
    case HOST_PRIO_HIGHEST: return 42;
    case HOST_PRIO_TIME_CRITICAL: return 40;
    default: return 44;
    }
}

static void sw_apply_prio(uint32_t handle, int prio) {
    static int warned;
    Result rc = svcSetThreadPriority(handle, (u32)sw_prio(prio));
    if (R_FAILED(rc) && !warned) {
        warned = 1;
        fprintf(stderr, "[host] svcSetThreadPriority(%d) failed: 0x%X\n", sw_prio(prio), (unsigned)rc);
    }
}
#endif

static void *hostp_thread_main(void *p) {
    host_thread *t = (host_thread *)p;
#ifdef __SWITCH__
    int prio = __atomic_load_n(&t->prio, __ATOMIC_SEQ_CST);
    int core = prio < HOST_PRIO_NORMAL ? 2 : 1;
    Result rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
    if (R_FAILED(rc)) fprintf(stderr, "[host] svcSetThreadCoreMask(core %d) failed: 0x%X\n", core, (unsigned)rc);
    /* the handle first, then the priority: a host_thread_set_priority racing
     * with this start applies its own value if it sees the handle, and this
     * reads it otherwise */
    __atomic_store_n(&t->handle, (uint32_t)threadGetCurHandle(), __ATOMIC_SEQ_CST);
    sw_apply_prio(CUR_THREAD_HANDLE, __atomic_load_n(&t->prio, __ATOMIC_SEQ_CST));
#endif
    t->fn(t->arg);
    return NULL;
}

host_thread *host_thread_start(void (*fn)(void *), void *arg, int prio) {
    host_thread *t = (host_thread *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    t->prio = prio;
    if (pthread_create(&t->th, NULL, hostp_thread_main, t) != 0) { free(t); return NULL; }
    pthread_detach(t->th);
    return t;
}

int host_thread_is_current(const host_thread *t) { return t && pthread_equal(pthread_self(), t->th); }

void host_thread_set_priority(host_thread *t, int prio) {
    if (!t) return;
    __atomic_store_n(&t->prio, prio, __ATOMIC_SEQ_CST);
#ifdef __SWITCH__
    uint32_t h = __atomic_load_n(&t->handle, __ATOMIC_SEQ_CST);
    if (h) sw_apply_prio(h, prio);
#endif
}

int host_cpu_count(void) {
#ifdef __SWITCH__
    return 3;   /* cores 0-2 (core 3 is the system's) */
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

void host_thread_set_core_self(int core) {
#ifdef __SWITCH__
    Result rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
    if (R_FAILED(rc)) fprintf(stderr, "[host] svcSetThreadCoreMask(core %d) failed: 0x%X\n", core, (unsigned)rc);
#else
    (void)core;
#endif
}

void host_thread_set_priority_self(int prio) {
#ifdef __SWITCH__
    sw_apply_prio(CUR_THREAD_HANDLE, prio);
#else
    (void)prio;
#endif
}

/* ---- locks ---- */
void host_lock_acquire(host_lock *l) { pthread_mutex_lock(&l->m); }
int host_lock_try(host_lock *l) { return pthread_mutex_trylock(&l->m) == 0; }
void host_lock_release(host_lock *l) { pthread_mutex_unlock(&l->m); }

/* ---- events: a flag under a mutex, with a condition variable ---- */
struct host_event {
    pthread_mutex_t m;
    pthread_cond_t cv;
    int manual, set;
};

host_event *host_event_create(int manual_reset) {
    host_event *e = (host_event *)calloc(1, sizeof *e);
    if (!e) return NULL;
    pthread_mutex_init(&e->m, NULL);
    pthread_cond_init(&e->cv, NULL);
    e->manual = manual_reset;
    return e;
}

void host_event_set(host_event *e) {
    pthread_mutex_lock(&e->m);
    e->set = 1;
    if (e->manual) pthread_cond_broadcast(&e->cv);
    else pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->m);
}

void host_event_reset(host_event *e) {
    pthread_mutex_lock(&e->m);
    e->set = 0;
    pthread_mutex_unlock(&e->m);
}

int host_event_wait(host_event *e, uint32_t ms) {
    int ok = 1;
    pthread_mutex_lock(&e->m);
    if (ms == HOST_WAIT_FOREVER) {
        while (!e->set) pthread_cond_wait(&e->cv, &e->m);
    } else {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);   /* pthread_cond_timedwait's clock */
        until.tv_sec += ms / 1000;
        until.tv_nsec += (long)(ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        while (!e->set)
            if (pthread_cond_timedwait(&e->cv, &e->m, &until) == ETIMEDOUT) break;
        ok = e->set;
    }
    if (ok && !e->manual) e->set = 0;   /* auto-reset: this waiter takes it */
    pthread_mutex_unlock(&e->m);
    return ok;
}

void host_event_destroy(host_event *e) {
    if (!e) return;
    pthread_cond_destroy(&e->cv);
    pthread_mutex_destroy(&e->m);
    free(e);
}

/* ---- files ---- */
int host_mkdir(const char *path) {
    return mkdir(path, 0777) == 0 || errno == EEXIST ? 0 : -1;
}
int host_replace_file(const char *from, const char *to) {
    if (rename(from, to) == 0) return 0;
    /* the Switch's file system (and some others) will not rename onto an
     * existing file: remove it, then try once more */
    remove(to);
    return rename(from, to) == 0 ? 0 : -1;
}

/* ---- one-time init ---- */
void host_call_once(host_once *o, void (*fn)(void)) { pthread_once(&o->o, fn); }
#endif /* !_WIN32 */
