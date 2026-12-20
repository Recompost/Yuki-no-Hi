/* The disc thread (gdasync.h): GD-ROM DMA reads off the emulation thread.
 *
 * One read at a time, as the drive has: hle.c submits a read when the drive
 * starts it, and releases it when it has delivered it (or aborted it, or a
 * state load replaced it).  A job holds its own staging buffer and two
 * references (the emulation thread's, the disc thread's); the last one to
 * let go frees it, so neither thread ever waits for the other.  The disc
 * thread reads in runs of up to RUN sectors through gdrom_read_sectors
 * (which serialises the image with any synchronous read: PIO and stream
 * reads, the boot's IP.BIN) and publishes the count of sectors ready from
 * the start after each run.  A run that fails is retried sector by sector,
 * so the read stops at exactly the sector a synchronous read would have
 * failed on, with the reason taken with that read.
 *
 * No read-ahead: replayed against the device (FILE_FLAG_NO_BUFFERING, the
 * attraction-1 route's 158 reads) a 64-1024-sector read-ahead cut the
 * reads' waited time by 4-21% in total, left the slowest read where it was
 * (~12 ms) and read up to 4x as much again from the drive: see timing.md.
 *
 * Threads, events and atomics come from the host layer (host.h), so the
 * disc thread runs on every host, not only Windows. */
#include "gdasync.h"
#include "sh4rt.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

int gdasync_policy(const char *async, int headless, int deterministic) {
    if (async && *async) return atoi(async) != 0;
    return !headless && !deterministic;
}

enum { RUN = 64 };

struct gdjob {
    volatile int32_t refs;
    uint32_t fad, count;
    int raw;
    uint32_t ssz;
    uint8_t *buf;
    volatile int32_t ready;       /* sectors [0, ready) are in buf */
    volatile int32_t failed_at;   /* the sector that failed, -1 none */
    volatile int32_t fail_why;    /* its DISCIMG_ERR_* */
    volatile int32_t cancel;      /* the emulation thread let go */
    int64_t t_submit;
    volatile int64_t t_done;
};

/* The hand-off is lock-free: the emulation thread swaps the new job into
 * g_next and sets an auto-reset event; the disc thread swaps it out.  (It was
 * a critical section the disc thread also took: a disc thread preempted
 * while holding it would have held up the emulation thread's submit.) */
static gdjob *volatile g_next; /* submitted, not yet taken by the thread */
static host_event *g_wake;
static host_thread *g_thread;
static host_once g_once = HOST_ONCE_INIT;

static void job_unref(gdjob *j) {
    if (host_atomic_dec32(&j->refs) == 0) {
        free(j->buf);
        free(j);
    }
}

static void gd_run_job(gdjob *j) {
    /* tests: a slow drive (ILLBLEED_DISC_DELAY_MS before each read) */
    const char *dl = getenv("ILLBLEED_DISC_DELAY_MS");
    if (dl && atoi(dl) > 0) host_sleep_ms((uint32_t)atoi(dl));
    uint32_t i = 0;
    while (i < j->count && !j->cancel) {
        uint32_t n = j->count - i < RUN ? j->count - i : RUN;
        uint8_t *dst = j->buf + (size_t)i * j->ssz;
        if (n == 1 || gdrom_read_sectors(j->fad + i, n, dst, j->raw) != 0) {
            /* sector by sector: the read stops at the one that fails */
            uint32_t k = 0;
            int why = 0;
            for (; k < n; k++) {
                if (gdrom_read_sectors_why(j->fad + i + k, 1, dst + (size_t)k * j->ssz, j->raw, &why) != 0) break;
                host_atomic_store32(&j->ready, (int32_t)(i + k + 1));
            }
            if (k < n) {
                host_atomic_store32(&j->fail_why, (int32_t)why);
                host_atomic_store32(&j->failed_at, (int32_t)(i + k));
                break;
            }
        }
        i += n;
        host_atomic_store32(&j->ready, (int32_t)i);
    }
    host_atomic_store64(&j->t_done, host_ticks());
}

static void disc_thread(void *arg) {
    (void)arg;
    for (;;) {
        gdjob *j;
        while (!(j = (gdjob *)host_atomic_xchg_ptr((void *volatile *)&g_next, NULL)))
            host_event_wait(g_wake, HOST_WAIT_FOREVER);
        if (!j->cancel) gd_run_job(j);
        job_unref(j);
    }
}

static void start_thread(void) {
    g_wake = host_event_create(0);
    /* mostly waiting on the drive; when it has work the game is waiting for it */
    if (g_wake) g_thread = host_thread_start(disc_thread, NULL, HOST_PRIO_ABOVE_NORMAL);
}

gdjob *gdasync_submit(uint32_t fad, uint32_t count, int raw) {
    host_call_once(&g_once, start_thread);
    if (!g_thread || !count) return NULL;
    gdjob *j = (gdjob *)calloc(1, sizeof *j);
    if (!j) return NULL;
    j->ssz = raw ? 2352u : 2048u;
    j->buf = (uint8_t *)malloc((size_t)count * j->ssz);
    if (!j->buf) { free(j); return NULL; }
    j->fad = fad;
    j->count = count;
    j->raw = raw;
    j->failed_at = -1;
    j->refs = 2;
    j->t_submit = host_ticks();
    /* an older job not yet taken: one read at a time, so it was released */
    gdjob *old = (gdjob *)host_atomic_xchg_ptr((void *volatile *)&g_next, j);
    if (old) job_unref(old);
    host_event_set(g_wake);
    return j;
}

uint32_t gdasync_fad(const gdjob *j) { return j->fad; }
uint32_t gdasync_count(const gdjob *j) { return j->count; }
int gdasync_raw(const gdjob *j) { return j->raw; }

int gdasync_settled(gdjob *j, uint32_t n, int32_t *failed_at) {
    /* failed_at is published after ready, so a failure seen here comes with
     * every sector before it */
    int32_t f = host_atomic_load32(&j->failed_at);
    int32_t r = host_atomic_load32(&j->ready);
    *failed_at = f;
    if (f >= 0 && (uint32_t)f < n) return (uint32_t)r >= (uint32_t)f;
    return (uint32_t)r >= n;
}

const uint8_t *gdasync_sector(const gdjob *j, uint32_t i) { return j->buf + (size_t)i * j->ssz; }
int gdasync_fail_why(gdjob *j) { return (int)host_atomic_load32(&j->fail_why); }

double gdasync_host_ms(const gdjob *j) {
    int64_t t = host_atomic_load64((volatile int64_t *)&j->t_done);
    return t ? host_ticks_to_ms(t - j->t_submit) : 0.0;
}

void gdasync_release(gdjob *j) {
    if (!j) return;
    host_atomic_store32(&j->cancel, 1);
    job_unref(j);
}

int gdasync_on_thread(void) { return host_thread_is_current(g_thread); }
