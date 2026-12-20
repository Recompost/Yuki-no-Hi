/* GD-ROM disc image access: the drive's view of the player's image.
 *
 * Addressing: everything here takes FADs (frame addresses), the unit the
 * GD-ROM drive and the BIOS syscalls use (FAD = LBA + 150, the 2-second
 * pregap of the CD time base).  Illbleed's image: track 1 (data, FAD 150),
 * track 2 (audio), track 3 (data, LBA 45000 -> FAD 45150, the start of the
 * high-density area).  gdFs sends FADs: the PVD read is FAD 45166
 * (GD_START_FAD 45150 + ISO sector 16), and ISO 9660 sector numbers on the
 * disc are absolute, so a file's FAD is its directory-record extent + 150.
 *
 * The image itself (.gdi, .cue/.bin or .chd, read in place) is discimg.c.
 * Reads return the 2048 user bytes, or the whole sector in raw mode.
 *
 * This file knows nothing about the guest; hle.c drives it. */
#include "sh4rt.h"
#include "discimg.h"
#include "gdasync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>   /* PROCESS_MEMORY_COUNTERS (K32GetProcessMemoryInfo, found at run time) */
#endif

#include "host.h"

static discimg *g_disc;
static char g_open_err[1200];

/* The image is read from two threads: the disc thread (gdasync.c, DMA
 * reads) and the emulation thread (PIO and stream reads, the boot's IP.BIN).
 * One read at a time: a discimg has one file position, one staging buffer
 * and one CRC-checked map. */
static host_lock g_lock = HOST_LOCK_INIT;
#define GD_LOCK() host_lock_acquire(&g_lock)
#define GD_TRYLOCK() host_lock_try(&g_lock)
#define GD_UNLOCK() host_lock_release(&g_lock)

const char *gdrom_last_error(void) { return g_open_err; }

void gdrom_close(void) {
    GD_LOCK();
    discimg_close(g_disc);
    g_disc = NULL;
    GD_UNLOCK();
}

int gdrom_is_open(void) { return g_disc != NULL && discimg_track_count(g_disc) > 0; }

int gdrom_open(const char *path) {
    gdrom_close();
    char err[1200];
    discimg *d = discimg_open(path, err, sizeof err);
    GD_LOCK();
    g_disc = d;
    GD_UNLOCK();
    if (!g_disc) {
        fprintf(stderr, "[gdrom] %s\n", err);
        snprintf(g_open_err, sizeof g_open_err, "%s", err);
        return -1;
    }
    g_open_err[0] = 0;
    for (int i = 0; i < discimg_track_count(g_disc); i++) {
        const discimg_track *t = discimg_track_at(g_disc, i);
        fprintf(stderr, "[gdrom] track %d: %s FAD %u-%u (%u sectors of %d)\n", t->num,
                t->is_data ? "data " : "audio", t->fad, t->fad + t->nsect - 1, t->nsect, t->sector_size);
    }
    if (!strcmp(discimg_kind(g_disc), "data"))
        fprintf(stderr, "[gdrom] the installed game data (no disc image needed)\n");
    else if (strcmp(discimg_kind(g_disc), "gdi"))
        fprintf(stderr, "[gdrom] %s image, read in place\n", discimg_kind(g_disc));
    return 0;
}

int gdrom_track_count(void) { return discimg_track_count(g_disc); }

int gdrom_track_info(int idx, gdrom_track *out) {
    const discimg_track *t = discimg_track_at(g_disc, idx);
    if (!t) return -1;
    out->num = t->num;
    out->fad = t->fad;
    out->nsect = t->nsect;
    out->is_data = t->is_data;
    return 0;
}

int gdrom_track_of(uint32_t fad) {
    if (!g_disc) return 0;
    const discimg_track *t = discimg_track_at(g_disc, discimg_track_index(g_disc, fad));
    return t ? t->num : 0;
}

int gdrom_read_error(void) { return g_disc ? discimg_last_error(g_disc) : DISCIMG_ERR_RANGE; }
const char *gdrom_image_kind(void) { return g_disc ? discimg_kind(g_disc) : ""; }

/* The reads' host cost since the last gdrom_times_take (sh4rt.h; spg.c's
 * [disc] line for an interval with slow reads).  The emulation thread's
 * kernel and user time (GetThreadTimes: clock-tick granularity, so a sum
 * over many short reads is an estimate) and the process's page-fault count
 * (soft and hard), so a slow read says whether it ran in our code, in the
 * kernel (file system, filter drivers, the memory manager) or not at all
 * (waiting on the disk, descheduled).  A v0.7.18 real-play stall spent 230
 * ms of one field in the disc reads with the thread on the CPU throughout,
 * and nothing finer was measured.
 *
 * Those are four system calls, so they are taken only when the [disc] line
 * can use them (review 4 B-6; they ran around every read, the line on or
 * off): ILLBLEED_DISC_SLOW_MS < 0 never; 0 (every interval gets the line)
 * around every read; above 0 (default 20) once at the interval's first read,
 * and after each read once the interval's reads have reached the line's
 * threshold, the totals then running from that first read to the last one.
 * An interval whose reads stay fast costs two calls, not four per read. */
static struct {
    int64_t ticks, max_ticks;
    uint64_t kern, user;   /* 100 ns */
    uint32_t reads, sectors, faults, max_fad, max_count;
    uint32_t async_reads;   /* of reads: on the disc thread */
    /* the snapshot at the interval's first read (threshold mode) */
    int have0;
    uint64_t k0, u0;
    uint32_t pf0;
} g_gt;
static int g_sample_mode = -1;   /* -1 not read yet; 0 off, 1 every read, 2 per interval */
static int64_t g_slow_ticks;     /* the line's threshold in QPC ticks (mode 2) */

static void sample_mode_init(void) {
    double ms = 20.0;   /* = spg.c's default */
    const char *e = getenv("ILLBLEED_DISC_SLOW_MS");
    if (e && *e) ms = atof(e);
    g_sample_mode = ms < 0 ? 0 : ms == 0 ? 1 : 2;
    g_slow_ticks = (int64_t)(ms * (double)host_tick_freq() / 1000.0);
}

#ifdef _WIN32
typedef BOOL(WINAPI *gpmi_fn)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
static uint32_t page_faults(void) {
    static gpmi_fn fn;
    static int tried;
    if (!tried) {
        tried = 1;
        fn = (gpmi_fn)(void (*)(void))GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    }
    PROCESS_MEMORY_COUNTERS pm;
    return fn && fn(GetCurrentProcess(), &pm, sizeof pm) ? (uint32_t)pm.PageFaultCount : 0;
}
static void thread_ku(uint64_t *k, uint64_t *u) {
    FILETIME c, e, kk, uu;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &kk, &uu)) { *k = *u = 0; return; }
    *k = (uint64_t)kk.dwHighDateTime << 32 | kk.dwLowDateTime;
    *u = (uint64_t)uu.dwHighDateTime << 32 | uu.dwLowDateTime;
}
#endif

int gdrom_read_sectors(uint32_t fad, uint32_t count, uint8_t *dst, int raw) {
    return gdrom_read_sectors_why(fad, count, dst, raw, NULL);
}

int gdrom_read_sectors_why(uint32_t fad, uint32_t count, uint8_t *dst, int raw, int *why) {
    GD_LOCK();
    if (g_sample_mode < 0) sample_mode_init();
    /* the disc thread's reads are not the emulation thread's work: they go
     * to the [disc] line (gdrom_times), not to its profile; their thread
     * times are sampled per read (mode 1) only, since mode 2's interval
     * snapshot is of one thread */
    int async = gdasync_on_thread();
    int mode = async && g_sample_mode == 2 ? 0 : g_sample_mode;
    (void)mode;   /* the thread-time sampling below is Windows-only */
#ifdef _WIN32
    uint64_t k0 = 0, u0 = 0, k1, u1;
    uint32_t pf0 = 0;
    if (mode == 1) {
        thread_ku(&k0, &u0);
        pf0 = page_faults();
    } else if (mode == 2 && !g_gt.have0) {
        thread_ku(&g_gt.k0, &g_gt.u0);
        g_gt.pf0 = page_faults();
        g_gt.have0 = 1;
    }
#endif
    int64_t t0 = hostprof_ticks();
    int r = g_disc ? discimg_read(g_disc, fad, count, dst, raw) : -1;
    if (why) *why = r == 0 ? DISCIMG_ERR_NONE : g_disc ? discimg_last_error(g_disc) : DISCIMG_ERR_RANGE;
    int64_t dt = hostprof_ticks() - t0;
    if (!async) hostprof_add(HOSTPROF_GD, dt);
    else g_gt.async_reads++;
#ifdef _WIN32
    if (mode == 1) {
        thread_ku(&k1, &u1);
        g_gt.kern += k1 - k0;
        g_gt.user += u1 - u0;
        g_gt.faults += page_faults() - pf0;
    } else if (mode == 2 && g_gt.ticks + dt >= g_slow_ticks) {
        /* the interval gets the line: from its first read to the end of this one */
        thread_ku(&k1, &u1);
        g_gt.kern = k1 - g_gt.k0;
        g_gt.user = u1 - g_gt.u0;
        g_gt.faults = page_faults() - g_gt.pf0;
    }
#endif
    g_gt.ticks += dt;
    g_gt.reads++;
    g_gt.sectors += count;
    if (dt > g_gt.max_ticks) {
        g_gt.max_ticks = dt;
        g_gt.max_fad = fad;
        g_gt.max_count = count;
    }
    GD_UNLOCK();
    return r;
}

/* Each vblank on the emulation thread (spg.c).  It never waits: while the
 * disc thread is inside a read (it holds the lock for the whole read, up to
 * a slow drive's 0.3 s) nothing is taken and the totals stay for a later
 * vblank's take. */
void gdrom_times_take(gdrom_times *out) {
    discimg_times dt;
    if (out) memset(out, 0, sizeof *out);
    if (!GD_TRYLOCK()) return;
    discimg_times_take(&dt);
    if (out) {
        memset(out, 0, sizeof *out);
        double ms = 1000.0 / (double)host_tick_freq();
        out->ms = (double)g_gt.ticks * ms;
        out->max_ms = (double)g_gt.max_ticks * ms;
        out->check_io_ms = (double)dt.check_io * ms;
        out->check_crc_ms = (double)dt.check_crc * ms;
        out->read_io_ms = (double)dt.read_io * ms;
        out->copy_ms = (double)dt.copy * ms;
#ifdef _WIN32
        out->kernel_ms = (double)g_gt.kern / 10000.0;   /* GetThreadTimes: Windows only */
        out->user_ms = (double)g_gt.user / 10000.0;
#endif
        out->reads = g_gt.reads;
        out->sectors = g_gt.sectors;
        out->chunks = dt.chunks;
        out->runs = dt.runs;
        out->faults = g_gt.faults;
        out->max_fad = g_gt.max_fad;
        out->max_count = g_gt.max_count;
        out->async_reads = g_gt.async_reads;
    }
    memset(&g_gt, 0, sizeof g_gt);
    GD_UNLOCK();
}

/* TOC words as the BIOS GETTOC2 command returns them: entry[n] for track
 * n+1 = (ctrl << 28) | (adr << 24) | FAD, 0xFFFFFFFF when absent; then
 * first = (ctrl/adr << 24) | (track << 16), last likewise, and the
 * lead-out = (ctrl/adr << 24) | FAD.  area 0 = single-density (tracks
 * before FAD 45150), 1 = high-density area. */
int gdrom_build_toc(int area, uint32_t toc[GDROM_TOC_WORDS]) {
    for (int i = 0; i < GDROM_TOC_WORDS; i++) toc[i] = 0xFFFFFFFFu;
    int first = 0, last = 0;
    uint32_t leadout = 0, last_ctrl = 0, first_ctrl = 0;
    for (int i = 0; i < discimg_track_count(g_disc); i++) {
        const discimg_track *t = discimg_track_at(g_disc, i);
        int hd = t->fad >= GDROM_HD_START_FAD;
        if (hd != (area != 0) || t->num < 1 || t->num > 99) continue;
        uint32_t ca = ((t->is_data ? 4u : 0u) << 4) | 1u;
        toc[t->num - 1] = (ca << 24) | (t->fad & 0x00FFFFFFu);
        if (!first) { first = t->num; first_ctrl = ca; }
        last = t->num;
        last_ctrl = ca;
        leadout = t->fad + t->nsect;
    }
    if (!first) return -1;
    toc[99] = (first_ctrl << 24) | ((uint32_t)first << 16);
    toc[100] = (last_ctrl << 24) | ((uint32_t)last << 16);
    toc[101] = (last_ctrl << 24) | (leadout & 0x00FFFFFFu);
    return 0;
}
