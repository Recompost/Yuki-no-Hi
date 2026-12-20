/* host_pool.c -- host.h's worker pool, on the host layer's threads and
 * events (every host; Windows' renderer and decoder keep their own threads).
 * Each worker waits on its own auto-reset event; the last one to finish a
 * run sets the shared done event, and the caller waits until the count of
 * calls left is 0 (a stale done signal from an earlier run only costs it one
 * more wait). */
#include "host.h"

#include <stdint.h>

static host_lock g_lock = HOST_LOCK_INIT;
static host_event *g_go[HOST_POOL_MAX];
static host_event *g_done;
static int g_nw;   /* workers started */
static void (*g_fn)(void *ctx, int i);
static void *g_ctx;
static volatile int32_t g_left;

static void hostpool_worker(void *p) {
    int i = (int)(intptr_t)p;   /* 1 .. HOST_POOL_MAX */
    host_thread_set_core_self(1 + (i - 1) % 2);
    for (;;) {
        host_event_wait(g_go[i - 1], HOST_WAIT_FOREVER);
        g_fn(g_ctx, i);   /* written before the event was set */
        if (host_atomic_dec32(&g_left) == 0) host_event_set(g_done);
    }
}

void host_pool_run(int n, void (*fn)(void *ctx, int i), void *ctx) {
    if (n > HOST_POOL_MAX + 1) n = HOST_POOL_MAX + 1;
    if (n <= 1) {
        fn(ctx, 0);
        return;
    }
    host_lock_acquire(&g_lock);
    if (!g_done) g_done = host_event_create(0);
    while (g_done && g_nw < n - 1) {
        host_event *go = host_event_create(0);
        if (!go) break;
        g_go[g_nw] = go;
        if (!host_thread_start(hostpool_worker, (void *)(intptr_t)(g_nw + 1), HOST_PRIO_NORMAL)) {
            host_event_destroy(go);
            g_go[g_nw] = NULL;
            break;
        }
        g_nw++;
    }
    int m = n - 1 < g_nw ? n - 1 : g_nw;
    g_fn = fn;
    g_ctx = ctx;
    host_atomic_store32(&g_left, m);
    for (int k = 0; k < m; k++) host_event_set(g_go[k]);
    fn(ctx, 0);
    for (int i = m + 1; i < n; i++) fn(ctx, i);   /* no worker for these */
    while (m && host_atomic_load32(&g_left)) host_event_wait(g_done, HOST_WAIT_FOREVER);
    host_lock_release(&g_lock);
}
