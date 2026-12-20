/* The disc thread: GD-ROM DMA reads done off the emulation thread (gdasync.c).
 *
 * The emulation thread never waits for the host's file I/O on a DMA read.
 * hle.c submits the whole read when the drive starts it; this thread reads
 * the image (file read, the installed data's CRC check, the copy out of the
 * image's sector layout) into a staging buffer and publishes how many
 * sectors from the start are ready.  hle.c's scheduler event then copies
 * them into guest RAM at the time the drive model says, or, when the thread
 * is late, keeps the drive busy and looks again a little later (the guest
 * keeps running, as it does while a real drive seeks).
 *
 * The guest sees the same bytes, the same failures and the same completion
 * order as with synchronous reads.  Only the guest time of a completion can
 * move, and only when the thread is late.  It is late often enough to
 * matter for bit-exact runs: the drive model completes a short read 4096
 * cycles (20 us) a sector after the request, and fast loading any read
 * within ~0.1 ms, less than a thread wake-up plus a file read.  So
 * deterministic runs (headless, scripted, hashed) read synchronously: see
 * gdasync_policy.
 *
 * ILLBLEED_DISC_ASYNC=0/1 overrides the policy.  ILLBLEED_DISC_DELAY_MS=<ms>
 * (tests) makes the thread wait that long before each read. */
#ifndef GDASYNC_H
#define GDASYNC_H

#include <stdint.h>

/* whether DMA reads go to the disc thread.  async: ILLBLEED_DISC_ASYNC (NULL
 * or "" = unset); headless: ILLBLEED_WINDOW=0; deterministic: a run whose
 * guest state must not depend on host timing (an input script or a
 * recording, guest-state hashes, the oracle, shadow checks).  Unset, it is
 * on only with a window and not deterministic. */
int gdasync_policy(const char *async, int headless, int deterministic);

typedef struct gdjob gdjob;

/* the read of count sectors from fad (2352-byte raw sectors when raw, else
 * 2048 user bytes) queued for the disc thread; NULL if it cannot be (no
 * memory, no thread): the caller reads synchronously */
gdjob *gdasync_submit(uint32_t fad, uint32_t count, int raw);
uint32_t gdasync_fad(const gdjob *j);    /* the first sector of the read */
uint32_t gdasync_count(const gdjob *j);
int gdasync_raw(const gdjob *j);
/* whether sectors [0, n) of the read are settled: read, or the read stopped
 * at a sector that failed (*failed_at = its index, else -1) */
int gdasync_settled(gdjob *j, uint32_t n, int32_t *failed_at);
/* why the failed sector failed: DISCIMG_ERR_* (discimg.h) */
int gdasync_fail_why(gdjob *j);
/* sector i (< the settled count before any failure) */
const uint8_t *gdasync_sector(const gdjob *j, uint32_t i);
/* the host time from submit to the thread's finish (ms), 0 while running */
double gdasync_host_ms(const gdjob *j);
/* the emulation thread is done with the read (finished, aborted or a state
 * load): the thread stops it at the next run and frees it */
void gdasync_release(gdjob *j);
/* the calling thread is the disc thread (gdrom.c leaves its reads out of
 * the emulation thread's profile) */
int gdasync_on_thread(void);

#endif
