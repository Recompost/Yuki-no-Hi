/* High-level emulation of the Dreamcast BIOS syscalls.
 *
 * The game reaches the BIOS through vectors in low RAM: it loads a handler
 * address from 0x8C0000B0-0x8C0000E0 and jumps to it (`mov.l @vec,r0;
 * jmp @r0`, a tail call, so the BIOS returns straight to the game's caller
 * with rts).  main.c makes each vector hold its own address, so sh4_call
 * lands here with target = the vector.  Arguments are in R4-R7 (SH C ABI),
 * the result in R0.  Function selectors, per vector (sources: KallistiOS
 * kernel/arch/dreamcast/hardware/syscalls.c and syscall_font.s, the Katana
 * SDK stubs gdc_lib.src / sybtfl.src / kcfg.src / sg_sybt.c in the SA2
 * decomp):
 *
 *   0x8C0000B0 SYSINFO  R7: 0 init, 2 get icon(R4 n, R5 dest), 3 get ID
 *   0x8C0000B4 ROMFONT  R1 (not R7!): 0 address, 1 lock, 2 unlock
 *   0x8C0000B8 FLASHROM R7: 0 info(R4 part, R5 out[2]), 1 read(R4 ofs,
 *                       R5 dst, R6 n), 2 write(R4 ofs, R5 src, R6 n),
 *                       3 delete(R4 ofs)
 *   0x8C0000BC GDROM    R6 = 0 ("gdGdc" set), R7:
 *                         0 ReqCmd(R4 cmd, R5 param*) -> request id (0 = refused)
 *                         1 GetCmdStat(R4 id, R5 stat[4]) -> state
 *                         2 ExecServer   3 InitSystem
 *                         4 GetDrvStat(R4 info[2]) -> 0 ok / 1 can't
 *                         5 G1DmaEnd(R4 func, R5 arg)
 *                         6 ReqDmaTrans(R4 id, R5 {buf, size}) -> 0 / -1
 *                         7 CheckDmaTrans(R4 id, R5 size*) -> 0 done / 1 busy
 *                         8 ReadAbort(R4 id)   9 Reset
 *                         10 ChangeDataType(R4 param[4])
 *                         11-13 the PIO equivalents of 5-7 (KOS names)
 *                       R6 = -1 ("gdBtGdc"/MISC set), R7: 0 ReInitEntry
 *                       (misc init), 1 AddDesc / set vector
 *   0x8C0000C0 GDROM2   unused by Illbleed (logged, returns 0)
 *   0x8C0000E0 SYSTEM   R4: 0 init (G1 GD DMA start = 0x0C010000 + boot file
 *                       sectors * 2048, IML2NRM = 0, border 0x00C0BEBC),
 *                       -1 reset, 1 exit to BIOS menu (syBtExit), 2 check
 *                       disc (syBtCheckDisc: IP.BIN sectors 0-6 reloaded to
 *                       0x8C008100), 3 CD menu
 *
 * GD-ROM: Illbleed links Shinobi gdFs Ver 1.12 (Build Sep 06 2000), the same
 * build as Sonic Adventure 2; reference/sonic-adventure-2/sdk/shinobi/
 * gdfs.c, gdfshn.c and gdctl.c give the exact calls.  gdFs issues commands
 * INIT (24), GET_VERS (40), GETTOC2 (19, HD area), DMAREAD (17) for 32-byte
 * aligned buffers in its default DMA mode, PIOREAD (16) otherwise or in CPU
 * mode, DMAREAD_STREAM (28) + ReqDmaTrans for gdFsReqGdRd/gdFsTrans32,
 * SEEK (27), PLAY (20) / PLAY2 (21) / PAUSE (22) / RELEASE (23), GETSCD (34)
 * and REQ_STAT (36, "get position").  Parameter blocks are arrays of 32-bit
 * words (see each command below); read FADs are frame addresses
 * (ISO sector + 150).  Commands run in ExecServer (gdFs calls it right
 * after each ReqCmd, from its waits, and from its vblank handler).  All but
 * DMAREAD complete there; DMAREAD data arrives over guest time through a
 * scheduler event (5-sector groups, see gd_read_delay; ILLBLEED_GD_INSTANT=1
 * makes it immediate), one DMA read at a time.  GetCmdStat reports a final
 * state once, then forgets the id.  A finished DMA read, like the real G1
 * DMA, raises SB_ISTNRM bit 14 (GD-ROM DMA end); Shinobi's CDDMAE
 * chain handler answers with G1DmaEnd(trendcb, arg), which calls the
 * callback.  The ATA interrupt (SB_ISTEXT bit 0) is never raised: the BIOS
 * consumes it internally and gdFs never hooks it.
 *
 * CD-DA (PLAY/PAUSE/...) is accepted and tracked for status reports but not
 * audible.  gdFs refuses tracks below 3 anyway, and Illbleed's only audio
 * track is the track-2 warning. */
#include "sh4.h"
#include "sh4rt.h"
#include "hostopt.h"
#include "discimg.h"
#include "discdata.h"
#include "discset.h"
#include "gdasync.h"
#include "gamedesc.h"
#include "watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#endif

/* ------------------------------------------------------------------------ */
/* holly_raise comes from the interrupt module.  Until that is linked in,
 * fall back to a no-op so the runtime and its tests still link. */
void hle_holly_raise_fallback(sh4_ctx *c, int reg, int bit);
void hle_holly_raise_fallback(sh4_ctx *c, int reg, int bit) { (void)c; (void)reg; (void)bit; }
#if defined(_MSC_VER)
#pragma comment(linker, "/alternatename:holly_raise=hle_holly_raise_fallback")
#define HLE_HOLLY_RAISE(c, r, b) holly_raise((c), (r), (b))
#else
extern void holly_raise(sh4_ctx *c, int reg, int bit) __attribute__((weak));
#define HLE_HOLLY_RAISE(c, r, b) do { if (holly_raise) holly_raise((c), (r), (b)); } while (0)
#endif

#define ISTNRM 0
#define ISTNRM_GDROM_DMA_END 14

/* ------------------------------------------------------------------------ */
/* logging: ILLBLEED_HLE_LOG=0 silences, =2 logs every call */
static int g_log_level = 1;
static unsigned g_log_count;
#define HLE_LOG_LIMIT 200

static int hle_should_log(void) {
    if (g_log_level <= 0) return 0;
    if (g_log_level >= 2) return 1;
    return g_log_count++ < HLE_LOG_LIMIT;
}
#define HLOG(...) do { if (hle_should_log()) fprintf(stderr, __VA_ARGS__); } while (0)

/* ------------------------------------------------------------------------ */
/* guest memory helpers (buffers may be P0/P1/P2 or physical addresses) */
static void guest_write(sh4_ctx *c, uint32_t addr, const void *src, uint32_t n) {
    const uint8_t *s = (const uint8_t *)src;
    if (SH4_IS_RAM(addr) && SH4_RAM_OFF(addr) + (uint64_t)n <= 0x01000000u) {
        memcpy(c->ram + SH4_RAM_OFF(addr), s, n);
        return;
    }
    for (uint32_t i = 0; i < n; i++) sh4_write8(c, addr + i, s[i]);
}

static void guest_read(sh4_ctx *c, uint32_t addr, void *dst, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    if (SH4_IS_RAM(addr) && SH4_RAM_OFF(addr) + (uint64_t)n <= 0x01000000u) {
        memcpy(d, c->ram + SH4_RAM_OFF(addr), n);
        return;
    }
    for (uint32_t i = 0; i < n; i++) d[i] = (uint8_t)sh4_read8(c, addr + i);
}

/* call a guest function func(arg) from inside a syscall */
static void call_guest(sh4_ctx *c, uint32_t func, uint32_t arg0, uint32_t arg1) {
    uint32_t pr = c->pr;
    c->r[4] = arg0;
    c->r[5] = arg1;
    sh4_call(c, func);
    c->pr = pr;
}

/* ======================================================================== */
/* GD-ROM drive                                                              */
/* ======================================================================== */

/* commands (gdGdcReqCmd's cmd; KOS cd_cmd_code_t) */
enum {
    GDC_CHECK_LICENSE = 2, GDC_REQ_SPI_CMD = 4, GDC_PIOREAD = 16, GDC_DMAREAD = 17,
    GDC_GETTOC = 18, GDC_GETTOC2 = 19, GDC_PLAY = 20, GDC_PLAY2 = 21, GDC_PAUSE = 22,
    GDC_RELEASE = 23, GDC_INIT = 24, GDC_DMA_ABORT = 25, GDC_OPEN_TRAY = 26, GDC_SEEK = 27,
    GDC_DMAREAD_STREAM = 28, GDC_NOP = 29, GDC_REQ_MODE = 30, GDC_SET_MODE = 31,
    GDC_SCAN_CD = 32, GDC_STOP = 33, GDC_GETSCD = 34, GDC_GETSES = 35, GDC_REQ_STAT = 36,
    GDC_PIOREAD_STREAM = 37, GDC_DMAREAD_STREAM_EX = 38, GDC_PIOREAD_STREAM_EX = 39,
    GDC_GET_VERS = 40,
};

/* GetCmdStat results */
#define REQ_FAILED   (-1)
#define REQ_NONE      0
#define REQ_RUNNING   1
#define REQ_DONE      2
#define REQ_STREAMING 3
#define REQ_ABORTED   4

/* drive states (GetDrvStat info[0], KOS cd_stat_t) */
#define DRV_BUSY 0
#define DRV_PAUSED 1
#define DRV_STANDBY 2
#define DRV_PLAYING 3
#define DRV_SEEKING 4
#define DRV_OPEN 6
#define DRV_NODISC 7
#define DISC_GDROM 0x80

/* sense keys reported in a failed request's err1 */
#define SENSE_NOT_READY 2
#define SENSE_ILLEGAL_REQUEST 5
#define SENSE_UNIT_ATTENTION 6

#define MAX_REQS 16

typedef struct {
    int32_t id;              /* 0 = free slot */
    int32_t cmd;
    uint32_t param[4];       /* copied at ReqCmd */
    int state;               /* REQ_RUNNING until ExecServer finishes it */
    int32_t err1, err2;
    uint32_t trnsed;         /* bytes moved */
    /* DMAREAD_STREAM / PIOREAD_STREAM */
    uint32_t st_fad;         /* next sector of the stream */
    uint32_t st_left;        /* bytes still to hand out */
    uint32_t st_ofs;         /* bytes of the current sector already moved */
    uint32_t st_last;        /* bytes moved by the last transfer */
    int st_pending;          /* a transfer request has been taken */
    /* timed DMAREAD in flight */
    int started;
    uint32_t rd_fad, rd_left, rd_dst;
} gd_req;

static struct {
    gd_req req[MAX_REQS];
    int32_t next_id;
    int drive;               /* DRV_ state */
    uint32_t sector_part;    /* 0x2000 data area, 0x1000 whole sector */
    uint32_t track_type;
    uint32_t sector_size;
    uint32_t head_fad;       /* last position (for REQ_STAT / GETSCD) */
    int audio_status;        /* GETSCD byte 1 */
    uint32_t cb_func, cb_arg;            /* DMA end callback (G1DmaEnd func 5/11) */
    uint32_t mode[4];                    /* REQ_MODE / SET_MODE words */
    uint8_t secbuf[2352];
} gd;

/* The disc in the drive and the tray (hle_disc_change), saved in states so
 * that a load puts the same disc back: number = n of the IP.BIN's
 * "GD-ROMn/m" (0: unknown, a one-disc game or no disc), tray_open = 1 while
 * the lid is open (the drive reports DRV_OPEN and has no disc). */
static struct {
    int32_t number;
    int32_t tray_open;
    int32_t attention;   /* the tray closed on a disc: the next command gets "unit attention" */
} g_disc;

/* DMA read timing.  The drive moves DMAREAD data in groups of 5 sectors;
 * a group of a long read takes 1,000,000 SH-4 cycles (5 ms, ~2 MB/s, close
 * to the real 12x drive), the tail of a read (<= 5 sectors) 4096 cycles per
 * sector.  Numbers from IllbleedRecomp's Flycast-validated firmware HLE
 * (facts only).  ILLBLEED_GD_INSTANT=1 completes reads inside ExecServer. */
#define DMA_GROUP 5u
static int g_gd_instant;
static int g_gd_event = -1;
static sh4_ctx *g_gd_ctx;

/* Fast loading (hostopt.h fast_loading, read at every request): the drive
 * delivers a DMA read in one piece, 20000 + 200 cycles a sector after the
 * request (0.1 ms + ~1 GB/s; a 2 MB read lands within a tenth of a field)
 * instead of 5 sectors per 5 ms (~2 MB/s).  Everything else is the same: a
 * read still completes through the scheduler event, after ExecServer has
 * returned, with the same GD DMA end interrupt and the same callback, in the
 * same order; only the guest time between request and completion shrinks.
 * Stream reads, seeks and status commands already complete at once.
 * A rate cap of ~1 MB per field (to spread the host's file reads) was tried
 * and dropped: the attraction-1 loading screen then started (it streams its
 * animation in 3-sector reads 8 fields apart) and the load took 66 fields
 * instead of 7; a whole 2 MB read costs the host at most ~15 ms (measured,
 * real time, 0 underruns). */
#define g_fast_loading (g_hostopt.fast_loading)

static uint64_t gd_read_delay(uint32_t sectors) {
    if (g_fast_loading) return 20000u + 200ull * sectors;
    return sectors > DMA_GROUP ? 1000000u : 2ull * 2048u * sectors;
}
static uint32_t gd_read_group(void) { return g_fast_loading ? 0xFFFFFFFFu : DMA_GROUP; }

/* Asynchronous delivery (gdasync.h): with g_gd_async the host reads of a
 * timed DMAREAD happen on the disc thread.  gd_do_read submits the whole
 * read as the drive starts it; gd_dma_event, at the time the drive model
 * gives (unchanged), delivers the group if the thread has read it, else
 * keeps the drive busy and looks again GD_WAIT_CYCLES later.  So the guest
 * gets the same bytes, failures, interrupts and order; a late thread only
 * moves the completion later in guest time, and the emulation thread never
 * waits for the host's file I/O.  The job is host state only: a state load
 * (or anything else that leaves the request without a matching job)
 * submits the rest of the read again at the next event, so a save state
 * never holds a half-delivered read.  Off (synchronous, as before) in
 * deterministic runs: gdasync_policy. */
#define GD_WAIT_CYCLES 20000u   /* 0.1 ms of guest time between looks */
static int g_gd_async;
static gdjob *g_job;
static uint64_t g_job_wait_from;   /* guest cycle the current group started waiting, 0 none */
static uint64_t g_job_waited;      /* guest cycles this read waited for the thread */
static double g_disc_slow_ms = 20.0;   /* ILLBLEED_DISC_SLOW_MS: a read held up this long gets a [disc] line */

/* ILLBLEED_LOAD_LOG=1: one [load] line per disc read (guest vblank from the
 * cycle count), for measuring load times */
static int g_load_log;
static double gd_vblank_of(const sh4_ctx *c) {
    return (double)c->cycles * 59.94 / (double)sh4rt_cpu_hz;
}

static void gd_job_drop(void) {
    gdasync_release(g_job);
    g_job = NULL;
    g_job_wait_from = 0;
}

static void gd_reset_state(void) {
    if (g_gd_event >= 0 && g_gd_ctx) sh4rt_event_cancel(g_gd_ctx, g_gd_event);
    gd_job_drop();
    memset(gd.req, 0, sizeof gd.req);
    gd.next_id = 1;
    gd.drive = g_disc.tray_open ? DRV_OPEN : gdrom_is_open() ? DRV_PAUSED : DRV_NODISC;
    gd.sector_part = 0x2000;
    gd.track_type = 8;
    gd.sector_size = 2048;
    gd.head_fad = GDROM_HD_START_FAD;
    gd.audio_status = 0x15;   /* no status */
}

static gd_req *gd_find(int32_t id) {
    if (id == 0) return NULL;
    for (int i = 0; i < MAX_REQS; i++)
        if (gd.req[i].id == id) return &gd.req[i];
    return NULL;
}

static void gd_fail(gd_req *r, int32_t sense, int32_t asc) {
    r->state = REQ_FAILED;
    r->err1 = sense;
    r->err2 = asc;
}

static int hle_bcd(int v) { return ((v / 10) << 4) | (v % 10); }

static void fad_to_msf(uint32_t fad, uint8_t *m, uint8_t *s, uint8_t *f) {
    *m = (uint8_t)hle_bcd((int)(fad / 4500u));
    *s = (uint8_t)hle_bcd((int)((fad / 75u) % 60u));
    *f = (uint8_t)hle_bcd((int)(fad % 75u));
}

/* inverted CRC-16/CCITT (seed 0) as the Q channel stores it */
static uint16_t q_crc(const uint8_t *d, int n) {
    uint16_t crc = 0;
    for (int i = 0; i < n; i++) {
        crc ^= (uint16_t)(d[i] << 8);
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return (uint16_t)~crc;
}

/* the 12 Q-channel bytes for the head position */
static void build_q(uint8_t q[12]) {
    uint32_t fad = gd.head_fad;
    int tno = gdrom_track_of(fad);
    gdrom_track t = {0};
    int is_data = 1;
    uint32_t tstart = fad;
    for (int i = 0; i < gdrom_track_count(); i++)
        if (gdrom_track_info(i, &t) == 0 && t.num == tno) { is_data = t.is_data; tstart = t.fad; }
    q[0] = (uint8_t)(((is_data ? 4 : 0) << 4) | 1);
    q[1] = (uint8_t)hle_bcd(tno ? tno : 1);
    q[2] = 1;
    fad_to_msf(fad - tstart, &q[3], &q[4], &q[5]);
    q[6] = 0;
    fad_to_msf(fad, &q[7], &q[8], &q[9]);
    uint16_t crc = q_crc(q, 10);
    q[10] = (uint8_t)(crc >> 8);
    q[11] = (uint8_t)crc;
}

/* The player-facing text for a disc read that failed (review 4 A-1): the
 * installed game data damaged, the image damaged, or an I/O error, which is
 * worded apart from damage (nothing is wrong with the bytes; the next read
 * tries again).  why: DISCIMG_ERR_*; kind: discimg_kind ("data" = the
 * installed game data).  Empty for a read outside the image (the game's own
 * business, as on the console). */
static const char *hle_product(void);   /* the product name (below) */
void hle_disc_read_message(int why, const char *kind, char *out, size_t cap) {
    int data = kind && !strcmp(kind, "data");
    if (!cap) return;
    out[0] = 0;
    if (why == DISCIMG_ERR_DAMAGED) {
        if (data)
            snprintf(out, cap,
                     "The installed game data is damaged (a checksum failed), so this part of the game cannot load. "
                     "Quit, then run setup again with your disc image (%s.exe --setup) to repair it.", hle_product());
        else
            snprintf(out, cap,
                     "The disc image is damaged here (it does not decompress), so this part of the game cannot load. "
                     "Make a new image of your disc, then run setup again (%s.exe --setup).", hle_product());
    } else if (why == DISCIMG_ERR_IO) {
        snprintf(out, cap,
                 "The %s could not be read just now (a read error, not damage): check that its drive is still "
                 "connected. If this keeps happening, the drive may be failing.",
                 data ? "installed game data" : "disc image");
    }
}

/* A read the drive could not serve: the log line names the reason, and a
 * damaged or unreadable image is also shown in the window (overlay.cpp; we
 * are on the emulation thread), at most once every 30 s per reason. */
void overlay_message(const char *msg);   /* overlay.cpp */
static char g_disc_msg[400];             /* the last one shown, for tests */
const char *hle_disc_last_message(void) { return g_disc_msg; }
static void gd_read_failed_why(uint32_t fad, int log_range, int why) {
    int shown = why == DISCIMG_ERR_DAMAGED || why == DISCIMG_ERR_IO;
    const char *what = why == DISCIMG_ERR_DAMAGED ? "the data there is damaged"
                     : why == DISCIMG_ERR_IO      ? "an I/O error reading the image"
                                                  : "outside the image";
    if (shown || log_range) fprintf(stderr, "[gdrom] read of FAD %u failed (%s)\n", fad, what);
    if (!shown) return;
    static time_t last[4];
    time_t now = time(NULL);
    if (last[why] && now - last[why] < 30) return;
    last[why] = now;
    hle_disc_read_message(why, gdrom_image_kind(), g_disc_msg, sizeof g_disc_msg);
    fprintf(stderr, "[gdrom] message: %s\n", g_disc_msg);
    overlay_message(g_disc_msg);
}
/* why: the image's last error (a read on this thread just failed) */
static void gd_read_failed(uint32_t fad, int log_range) { gd_read_failed_why(fad, log_range, gdrom_read_error()); }

/* the disc thread's read that holds the rest of r (same sectors, same
 * mode), else NULL.  The bytes are those of the sectors, so any job with
 * the right range serves, whichever request submitted it. */
static gdjob *gd_job_for(const gd_req *r) {
    if (!g_job || gdasync_raw(g_job) != (gd.sector_part == 0x1000) || r->rd_fad < gdasync_fad(g_job)) return NULL;
    return r->rd_fad - gdasync_fad(g_job) + r->rd_left == gdasync_count(g_job) ? g_job : NULL;
}

/* the next count sectors of r from the disc thread's read, which has
 * settled them (gdasync_settled): the same guest writes, gd.secbuf and
 * failure as the synchronous path below */
static int gd_copy_from_job(sh4_ctx *c, gd_req *r, gdjob *j, uint32_t count) {
    uint32_t ssz = gdasync_raw(j) ? 2352u : 2048u;
    uint32_t idx = r->rd_fad - gdasync_fad(j);
    uint32_t n = count < r->rd_left ? count : r->rd_left;
    int32_t failed;
    gdasync_settled(j, idx + n, &failed);
    const uint8_t *last = NULL;
    for (uint32_t i = 0; i < n; i++, idx++) {
        if (failed >= 0 && idx == (uint32_t)failed) {
            if (last) memcpy(gd.secbuf, last, ssz);
            gd_read_failed_why(r->rd_fad, 1, gdasync_fail_why(j));
            gd_fail(r, SENSE_ILLEGAL_REQUEST, 0x21);   /* LBA out of range (as before, whatever the reason) */
            r->rd_left = 0;
            return -1;
        }
        last = gdasync_sector(j, idx);
        guest_write(c, r->rd_dst, last, ssz);
        r->rd_dst += ssz;
        r->rd_fad++;
        r->rd_left--;
        r->trnsed += ssz;
    }
    if (last) memcpy(gd.secbuf, last, ssz);
    gd.head_fad = r->rd_fad;
    return 0;
}

/* move up to count sectors of a read to guest memory; 0 ok, -1 failed */
static int gd_copy_sectors(sh4_ctx *c, gd_req *r, uint32_t count) {
    int raw = gd.sector_part == 0x1000;
    uint32_t ssz = raw ? 2352u : 2048u;
    if (g_gd_async) {
        gdjob *j = gd_job_for(r);
        int32_t f;
        uint32_t n = count < r->rd_left ? count : r->rd_left;
        if (j && gdasync_settled(j, r->rd_fad - gdasync_fad(j) + n, &f)) return gd_copy_from_job(c, r, j, count);
    }
    /* the host reads runs of up to GD_RUN sectors at once (one file read
     * each, instead of one per sector: a fast-loading read of 2 MB was ~1000
     * small reads); a run that fails is retried sector by sector, so the
     * guest sees exactly what it did before, failing sector included */
    enum { GD_RUN = 64 };
    static uint8_t run[GD_RUN * 2352];
    while (count && r->rd_left) {
        uint32_t n = count < r->rd_left ? count : r->rd_left;
        if (n > GD_RUN) n = GD_RUN;
        if (n == 1 || gdrom_read_sectors(r->rd_fad, n, run, raw) != 0) n = 1;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *src = run + (size_t)i * ssz;
            if (n == 1) {
                if (gdrom_read_sectors(r->rd_fad, 1, gd.secbuf, raw) != 0) {
                    gd_read_failed(r->rd_fad, 1);
                    gd_fail(r, SENSE_ILLEGAL_REQUEST, 0x21);   /* LBA out of range (as before, whatever the reason) */
                    r->rd_left = 0;
                    return -1;
                }
                src = gd.secbuf;
            }
            guest_write(c, r->rd_dst, src, ssz);
            r->rd_dst += ssz;
            r->rd_fad++;
            r->rd_left--;
            r->trnsed += ssz;
        }
        /* gd.secbuf (saved in states) ends holding the last sector, as before */
        if (n > 1) memcpy(gd.secbuf, run + (size_t)(n - 1) * ssz, ssz);
        count -= n;
    }
    gd.head_fad = r->rd_fad;
    return 0;
}

static gd_req *gd_active_dma(void) {
    for (int i = 0; i < MAX_REQS; i++)
        if (gd.req[i].id && gd.req[i].started && gd.req[i].state == REQ_RUNNING) return &gd.req[i];
    return NULL;
}

static void gd_dma_finish(sh4_ctx *c, gd_req *r) {
    if (g_load_log)
        fprintf(stderr, "[load] v %.1f read done id %d (%u bytes)\n", gd_vblank_of(c), (int)r->id, r->trnsed);
    if (g_job) {
        double waited = (double)g_job_waited * 1000.0 / (double)sh4rt_cpu_hz;
        if (g_disc_slow_ms >= 0 && waited > 0 && waited >= g_disc_slow_ms)
            fprintf(stderr, "[disc] vblank %.0f: read FAD %u + %u waited %.1f ms for the disc thread (its reads took "
                            "%.1f ms); the drive stayed busy, the game ran on\n",
                    gd_vblank_of(c), gdasync_fad(g_job), gdasync_count(g_job), waited, gdasync_host_ms(g_job));
        gd_job_drop();
        g_job_waited = 0;
    }
    r->started = 0;
    if (r->state == REQ_RUNNING) r->state = REQ_DONE;
    gd.drive = DRV_PAUSED;
    HLE_HOLLY_RAISE(c, ISTNRM, ISTNRM_GDROM_DMA_END);
}

/* scheduler event: the next group of the in-flight DMAREAD has arrived */
static void gd_dma_event(sh4_ctx *c, void *user) {
    (void)user;
    gd_req *r = gd_active_dma();
    if (!r) return;
    if (g_gd_async) {
        gdjob *j = gd_job_for(r);
        if (!j && r->rd_left) {
            /* none for this read (a state load, a mode change): the rest of it */
            gd_job_drop();
            j = g_job = gdasync_submit(r->rd_fad, r->rd_left, gd.sector_part == 0x1000);
        }
        int32_t f;
        uint32_t n = gd_read_group() < r->rd_left ? gd_read_group() : r->rd_left;
        if (j && !gdasync_settled(j, r->rd_fad - gdasync_fad(j) + n, &f)) {
            /* the thread is late: the drive stays busy, the guest runs on */
            if (!g_job_wait_from) g_job_wait_from = c->cycles;
            sh4rt_event_schedule(c, g_gd_event, c->cycles + GD_WAIT_CYCLES);
            return;
        }
        if (g_job_wait_from) {
            g_job_waited += c->cycles - g_job_wait_from;
            g_job_wait_from = 0;
        }
    }
    if (gd_copy_sectors(c, r, gd_read_group()) != 0 || r->rd_left == 0) {
        gd_dma_finish(c, r);
        return;
    }
    sh4rt_event_schedule(c, g_gd_event, c->cycles + gd_read_delay(r->rd_left));
}

/* PIOREAD completes at once; DMAREAD over time (see gd_read_delay) */
static void gd_do_read(sh4_ctx *c, gd_req *r) {
    if (!gdrom_is_open()) { gd_fail(r, SENSE_NOT_READY, 0x3A); return; }
    r->rd_fad = r->param[0] & 0x00FFFFFFu;
    r->rd_left = r->param[1];
    r->rd_dst = r->param[2];
    r->trnsed = 0;
    gd.drive = DRV_PAUSED;
    if (g_load_log)
        fprintf(stderr, "[load] v %.1f read id %d %s FAD %u x %u\n", gd_vblank_of(c), (int)r->id,
                r->cmd == GDC_DMAREAD ? "dma" : "pio", r->rd_fad, r->rd_left);
    if (r->cmd == GDC_DMAREAD && r->rd_left && !g_gd_instant && g_gd_event >= 0) {
        r->started = 1;   /* stays REQ_RUNNING until gd_dma_event drains it */
        if (g_gd_async) {
            /* the host reads start now, on the disc thread */
            gd_job_drop();
            g_job_waited = 0;
            g_job = gdasync_submit(r->rd_fad, r->rd_left, gd.sector_part == 0x1000);
        }
        sh4rt_event_schedule(c, g_gd_event, c->cycles + gd_read_delay(r->rd_left));
        return;
    }
    if (gd_copy_sectors(c, r, r->rd_left) != 0) return;
    r->state = REQ_DONE;
    if (r->cmd == GDC_DMAREAD) HLE_HOLLY_RAISE(c, ISTNRM, ISTNRM_GDROM_DMA_END);
}

/* hand out bytes of a stream request to buf; returns bytes moved */
static uint32_t gd_stream_out(sh4_ctx *c, gd_req *r, uint32_t buf, uint32_t nbytes) {
    uint32_t moved = 0;
    while (moved < nbytes && r->st_left > 0) {
        if (gdrom_read_sectors(r->st_fad, 1, gd.secbuf, 0) != 0) {
            gd_read_failed(r->st_fad, 0);   /* a stream past the end stops quietly, as before */
            break;
        }
        uint32_t take = 2048u - r->st_ofs;
        if (take > nbytes - moved) take = nbytes - moved;
        if (take > r->st_left) take = r->st_left;
        guest_write(c, buf + moved, gd.secbuf + r->st_ofs, take);
        moved += take;
        r->st_left -= take;
        r->st_ofs += take;
        if (r->st_ofs == 2048u) { r->st_ofs = 0; r->st_fad++; }
    }
    r->trnsed += moved;
    r->st_last = moved;
    gd.head_fad = r->st_fad;
    return moved;
}

/* run one queued command to completion */
static void gd_exec(sh4_ctx *c, gd_req *r) {
    uint32_t *p = r->param;
    if (g_disc.attention) {
        /* the first command after the tray closed on a disc: "unit
         * attention, medium may have changed", once, as a real drive
         * reports it.  gdFs turns it into its "disc changed" error (D2's
         * error callback then checks the disc and looks for the new one) */
        g_disc.attention = 0;
        HLOG("[gdrom] command %d: unit attention (medium changed)\n", r->cmd);
        gd_fail(r, SENSE_UNIT_ATTENTION, 0x28);
        return;
    }
    switch (r->cmd) {
    case GDC_PIOREAD:
    case GDC_DMAREAD:
        /* {fad, nsct, buf, is_test}: DMA buffers come as physical addresses
         * (buf & 0x1FFFFFFF), PIO buffers as P2 addresses */
        gd_do_read(c, r);
        break;
    case GDC_DMAREAD_STREAM:
    case GDC_PIOREAD_STREAM:
    case GDC_DMAREAD_STREAM_EX:
    case GDC_PIOREAD_STREAM_EX:
        /* {fad, nsct}: data leaves via ReqDmaTrans / PIO transfer calls */
        if (!gdrom_is_open()) { gd_fail(r, SENSE_NOT_READY, 0x3A); break; }
        r->st_fad = p[0];
        r->st_left = p[1] * 2048u;
        r->st_ofs = 0;
        r->trnsed = 0;
        r->state = r->st_left ? REQ_STREAMING : REQ_DONE;
        gd.drive = DRV_PAUSED;
        if (g_load_log)
            fprintf(stderr, "[load] v %.1f stream id %d FAD %u x %u\n", gd_vblank_of(c), (int)r->id, p[0], p[1]);
        break;
    case GDC_GETTOC:
    case GDC_GETTOC2: {
        /* {area (0 single density, 1 high density), buf} -> 102 words */
        uint32_t toc[GDROM_TOC_WORDS];
        if (!gdrom_is_open()) { gd_fail(r, SENSE_NOT_READY, 0x3A); break; }
        if (gdrom_build_toc((int)p[0], toc) != 0) { gd_fail(r, SENSE_ILLEGAL_REQUEST, 0x24); break; }
        guest_write(c, p[1], toc, sizeof toc);
        r->trnsed = sizeof toc;
        r->state = REQ_DONE;
        break;
    }
    case GDC_INIT:
        /* no params: spin up and check the disc */
        if (!gdrom_is_open()) {
            gd.drive = g_disc.tray_open ? DRV_OPEN : DRV_NODISC;
            gd_fail(r, SENSE_NOT_READY, 0x3A);
            break;
        }
        gd.drive = DRV_PAUSED;
        r->state = REQ_DONE;
        break;
    case GDC_GET_VERS: {
        /* {buf}: gdFs reads the digits at offsets 12, 14, 15 */
        /* fixed-length text followed by a revision byte (2), no NUL */
        static const char ver[] = "GDC Version 1.10 1999-03-31\x02";
        guest_write(c, p[0], ver, sizeof ver - 1);
        r->trnsed = sizeof ver - 1;
        r->state = REQ_DONE;
        break;
    }
    case GDC_PLAY:
    case GDC_PLAY2: {
        /* PLAY {first track, last track, repeat}; PLAY2 {first fad, last fad, repeat} */
        uint32_t start = p[0];
        if (r->cmd == GDC_PLAY) {
            gdrom_track t;
            start = 0;
            for (int i = 0; i < gdrom_track_count(); i++)
                if (gdrom_track_info(i, &t) == 0 && (uint32_t)t.num == p[0]) start = t.fad;
            if (!start) { gd_fail(r, SENSE_ILLEGAL_REQUEST, 0x24); break; }
        }
        HLOG("[gdrom] CD-DA play %s %u-%u repeat %u (not audible)\n",
             r->cmd == GDC_PLAY ? "tracks" : "FADs", p[0], p[1], p[2]);
        gd.head_fad = start;
        gd.drive = DRV_PLAYING;
        gd.audio_status = 0x11;
        r->state = REQ_DONE;
        break;
    }
    case GDC_PAUSE:
        gd.drive = DRV_PAUSED;
        if (gd.audio_status == 0x11) gd.audio_status = 0x12;
        r->state = REQ_DONE;
        break;
    case GDC_RELEASE:
        if (gd.audio_status == 0x12) { gd.audio_status = 0x11; gd.drive = DRV_PLAYING; }
        r->state = REQ_DONE;
        break;
    case GDC_STOP:
        gd.drive = DRV_STANDBY;
        gd.audio_status = 0x15;
        r->state = REQ_DONE;
        break;
    case GDC_SEEK:
        /* {fad, 0} */
        gd.head_fad = p[0];
        gd.drive = DRV_PAUSED;
        r->state = REQ_DONE;
        break;
    case GDC_GETSCD: {
        /* {type (0 all 96 symbols, 1 Q channel), size, buf} */
        uint8_t out[100];
        uint8_t q[12];
        memset(out, 0, sizeof out);
        build_q(q);
        out[1] = (uint8_t)gd.audio_status;
        uint32_t len;
        if (p[0] == 0) {
            len = 100;
            for (int i = 0; i < 96; i++)
                if (q[i / 8] & (0x80 >> (i % 8))) out[4 + i] = 0x40;   /* Q is bit 6 */
        } else if (p[0] == 1) {
            len = 14;
            memcpy(out + 4, q, 10);
        } else {
            len = 24;   /* media catalogue / ISRC: none */
        }
        out[2] = (uint8_t)(len >> 8);
        out[3] = (uint8_t)len;
        if (p[1] < len) len = p[1];
        guest_write(c, p[2], out, len);
        r->trnsed = len;
        r->state = REQ_DONE;
        break;
    }
    case GDC_REQ_STAT: {
        /* gdFs's "get position": {stat*, track*, fad*, index*} */
        uint32_t v[4] = {(uint32_t)gd.drive, (uint32_t)gdrom_track_of(gd.head_fad), gd.head_fad, 1};
        for (int i = 0; i < 4; i++)
            if (p[i]) sh4_write32(c, p[i], v[i]);
        r->trnsed = 0xA;
        r->state = REQ_DONE;
        break;
    }
    case GDC_REQ_MODE:
        /* {buf}: four mode words (speed, standby, read flags, retry) */
        for (int i = 0; i < 4; i++) sh4_write32(c, p[0] + 4u * i, gd.mode[i]);
        r->trnsed = 0xA;
        r->state = REQ_DONE;
        break;
    case GDC_SET_MODE:
        memcpy(gd.mode, p, sizeof gd.mode);
        r->trnsed = 0xA;
        r->state = REQ_DONE;
        break;
    case GDC_GETSES: {
        /* {session, buf}: status, 0, number of sessions / track, FAD (BE) */
        uint8_t out[6] = {(uint8_t)gd.drive, 0, 0, 0, 0, 0};
        gdrom_track t;
        uint32_t fad = 0;
        int n = gdrom_track_count();
        if (p[0] == 0) {
            out[2] = 2;   /* single- and high-density areas */
            if (n > 0 && gdrom_track_info(n - 1, &t) == 0) fad = t.fad + t.nsect;
        } else if (p[0] == 1) {
            out[2] = 1;
            fad = 150;
        } else {
            out[2] = 3;
            fad = GDROM_HD_START_FAD;
        }
        out[3] = (uint8_t)(fad >> 16); out[4] = (uint8_t)(fad >> 8); out[5] = (uint8_t)fad;
        guest_write(c, p[1], out, sizeof out);
        r->state = REQ_DONE;
        break;
    }
    case GDC_CHECK_LICENSE:
    case GDC_NOP:
    case GDC_SCAN_CD:
    case GDC_DMA_ABORT:
    case GDC_REQ_SPI_CMD:
        HLOG("[gdrom] command %d accepted as a no-op\n", r->cmd);
        r->state = REQ_DONE;
        break;
    case GDC_OPEN_TRAY:
    default:
        fprintf(stderr, "[gdrom] unsupported command %d\n", r->cmd);
        gd_fail(r, SENSE_ILLEGAL_REQUEST, 0x20);
        break;
    }
}

/* One command at a time (g_gd_one_cmd): until the last command's final
 * state has been reported by GetCmdStat, ReqCmd refuses a new one with id
 * 0, as the BIOS does (KallistiOS retries a 0 handle; Flycast's reios HLE
 * BIOS, as described by BlueStingerRecomp's MIT gdrom.cpp, keeps one
 * request and accepts the next only after the result was read).  D2's gdFs
 * 1.08 asks for the drive status (GETSCD, gdFsReqDrvStat) every frame, and
 * its server polls only the request of its one "current handle" (system
 * struct +28), which an accepted GETSCD replaces: accepted while a DMA read
 * ran or before its completion was polled, the read was never polled again
 * and the ADX stream on it stalled (the WARP logo's music stopped after 98
 * of 592 sectors, the title music never started).  Default: on for every
 * game except Illbleed, whose verified golden runs used the queue (until
 * they are re-recorded with it on); ILLBLEED_GD_ONE_CMD=0/1 overrides. */
static int g_gd_one_cmd = -1;
static int gd_busy(void) {
    for (int i = 0; i < MAX_REQS; i++)
        if (gd.req[i].id) return 1;   /* running, streaming, or final but not yet reported */
    return 0;
}

static int32_t gd_req_cmd(sh4_ctx *c, int32_t cmd, uint32_t param) {
    gd_req *slot = NULL;
    if (g_gd_one_cmd < 0) {
        const char *e = getenv("ILLBLEED_GD_ONE_CMD");
        g_gd_one_cmd = e && *e ? (*e != '0') : !game_ops()->hw.released_model;
        fprintf(stderr, "[gdrom] %s\n", g_gd_one_cmd ? "one command at a time (ReqCmd returns 0 while busy)"
                                                      : "commands queued (up to 16)");
    }
    if (g_gd_one_cmd && gd_busy()) return 0;
    /* reuse a free slot, else the oldest finished one */
    for (int i = 0; i < MAX_REQS && !slot; i++)
        if (gd.req[i].id == 0) slot = &gd.req[i];
    if (!slot) {
        int32_t oldest = 0x7FFFFFFF;
        for (int i = 0; i < MAX_REQS; i++)
            if (gd.req[i].state != REQ_RUNNING && gd.req[i].state != REQ_STREAMING &&
                gd.req[i].id < oldest) { oldest = gd.req[i].id; slot = &gd.req[i]; }
    }
    if (!slot) return 0;   /* queue full */
    memset(slot, 0, sizeof *slot);
    slot->id = gd.next_id++;
    if (gd.next_id <= 0) gd.next_id = 1;
    slot->cmd = cmd;
    slot->state = REQ_RUNNING;
    if (param)
        for (int i = 0; i < 4; i++) slot->param[i] = sh4_read32(c, param + 4u * i);
    return slot->id;
}

static void gd_exec_server(sh4_ctx *c) {
    /* oldest request first; the drive runs one DMA read at a time */
    g_gd_ctx = c;
    for (;;) {
        if (gd_active_dma()) break;
        gd_req *next = NULL;
        for (int i = 0; i < MAX_REQS; i++)
            if (gd.req[i].id && gd.req[i].state == REQ_RUNNING && !gd.req[i].started &&
                (!next || gd.req[i].id < next->id)) next = &gd.req[i];
        if (!next) break;
        gd_exec(c, next);
    }
}

static void gd_syscall(sh4_ctx *c) {
    uint32_t fn = c->r[7], a = c->r[4], b = c->r[5];
    switch (fn) {
    case 0: {   /* ReqCmd(cmd, param) */
        int32_t id = gd_req_cmd(c, (int32_t)a, b);
        if (g_log_level >= 1) {
            gd_req *r = gd_find(id);
            uint32_t *p = r ? r->param : NULL;
            if (g_log_level >= 3)
                fprintf(stderr, "[gdrom] ReqCmd %u {%08X %08X %08X %08X} -> id %d (pr=0x%08X)\n", a, p ? p[0] : 0,
                        p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0, id, c->pr);
            else
                HLOG("[gdrom] ReqCmd %u {%08X %08X %08X %08X} -> id %d\n", a, p ? p[0] : 0,
                     p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0, id);
        }
        c->r[0] = (uint32_t)id;
        break;
    }
    case 1: {   /* GetCmdStat(id, stat{err1, err2, trnsed, ata}) */
        gd_req *r = gd_find((int32_t)a);
        int32_t st = REQ_NONE;
        uint32_t s[4] = {0, 0, 0, 0};
        if (r) {
            st = r->state;
            s[0] = (uint32_t)r->err1;
            s[1] = (uint32_t)r->err2;
            s[2] = r->cmd == GDC_DMAREAD_STREAM || r->cmd == GDC_PIOREAD_STREAM ||
                           r->cmd == GDC_DMAREAD_STREAM_EX || r->cmd == GDC_PIOREAD_STREAM_EX
                       ? r->st_last   /* gdFs compares this with its last trans size */
                       : r->trnsed;
            s[3] = st == REQ_RUNNING ? 1u : 0u;   /* "wait" / ATA state */
        }
        if (b) for (int i = 0; i < 4; i++) sh4_write32(c, b + 4u * i, s[i]);
        if (g_log_level >= 4 || (g_log_level >= 3 && (!r || r->cmd != GDC_GETSCD)))   /* ILLBLEED_HLE_LOG=3: every status poll but the SCD ones; 4: all */
            fprintf(stderr, "[gdrom] GetCmdStat %d -> %d trnsed %u (pr=0x%08X)\n", (int)a, (int)st, s[2], c->pr);
        /* a final state is reported once; the id is then forgotten */
        if (r && (st == REQ_DONE || st == REQ_FAILED || st == REQ_ABORTED)) r->id = 0;
        c->r[0] = (uint32_t)st;
        break;
    }
    case 2:     /* ExecServer */
        gd_exec_server(c);
        c->r[0] = 0;
        break;
    case 3:     /* InitSystem */
        HLOG("[gdrom] InitSystem\n");
        gd_reset_state();
        c->r[0] = 0;
        break;
    case 4: {   /* GetDrvStat(info{state, disc type}) -> 0, or 1 when unknown */
        uint32_t st = g_disc.tray_open ? DRV_OPEN : gdrom_is_open() ? (uint32_t)gd.drive : DRV_NODISC;
        uint32_t disc = gdrom_is_open() ? DISC_GDROM : 0;
        if (a) { sh4_write32(c, a, st); sh4_write32(c, a + 4, disc); }
        c->r[0] = 0;
        break;
    }
    case 5:     /* G1DmaEnd(func, arg): acknowledge a DMA end, call func(arg) */
    case 11:    /* PIO equivalent */
        /* the BIOS acknowledges the GD DMA end (SB_ISTNRM bit 14, write 1
         * to clear); nothing else in the game does, so without this the
         * level-4 interrupt re-fires forever */
        if (fn == 5) sh4_mmio_write(c, 0xA05F6900u, 1u << ISTNRM_GDROM_DMA_END, 4);
        if (g_log_level >= 3) fprintf(stderr, "[gdrom] G1DmaEnd(%u) func 0x%08X arg 0x%08X\n", fn, a, b);
        if (a) call_guest(c, a, b, 0);
        c->r[0] = 0;
        break;
    case 6:     /* ReqDmaTrans(id, {buf, nbytes}) -> 0 taken, -1 too big, else refused */
    case 12: {
        gd_req *r = gd_find((int32_t)a);
        uint32_t buf = sh4_read32(c, b), n = sh4_read32(c, b + 4);
        if (!r || r->state != REQ_STREAMING) { c->r[0] = 1; break; }
        if (n > r->st_left) { c->r[0] = (uint32_t)-1; break; }
        gd_stream_out(c, r, buf, n);
        if (r->st_left == 0) r->state = REQ_DONE;
        c->r[0] = 0;
        if (fn == 6) HLE_HOLLY_RAISE(c, ISTNRM, ISTNRM_GDROM_DMA_END);
        break;
    }
    case 7:     /* CheckDmaTrans(id, size*) -> 0 ended (size = bytes left in the stream) */
    case 13: {
        gd_req *r = gd_find((int32_t)a);
        if (b) sh4_write32(c, b, r ? r->st_left : 0);
        c->r[0] = 0;
        break;
    }
    case 8: {   /* ReadAbort(id) */
        gd_req *r = gd_find((int32_t)a);
        HLOG("[gdrom] ReadAbort %d\n", (int)a);
        if (r && (r->state == REQ_RUNNING || r->state == REQ_STREAMING)) {
            if (r->started) {
                sh4rt_event_cancel(c, g_gd_event);
                r->started = 0;
                gd_job_drop();
                g_job_waited = 0;
            }
            r->state = REQ_DONE;
            r->st_left = 0;
            r->rd_left = 0;
        }
        c->r[0] = 0;
        break;
    }
    case 9:     /* Reset */
        HLOG("[gdrom] Reset\n");
        gd_reset_state();
        c->r[0] = 0;
        break;
    case 10: {  /* ChangeDataType({rw: 0 set / 1 get, sector part, track type, size}) */
        uint32_t p[4];
        for (int i = 0; i < 4; i++) p[i] = sh4_read32(c, a + 4u * i);
        if (p[0] == 0) {
            gd.sector_part = p[1];
            gd.track_type = p[2];
            gd.sector_size = p[3];
            HLOG("[gdrom] ChangeDataType part %X type %u size %u\n", p[1], p[2], p[3]);
        } else {
            sh4_write32(c, a + 4, gd.sector_part);
            sh4_write32(c, a + 8, gd.track_type);
            sh4_write32(c, a + 12, gd.sector_size);
        }
        c->r[0] = 0;
        break;
    }
    default:
        fprintf(stderr, "[gdrom] unknown GD function %u (r4=%08X r5=%08X)\n", fn, a, b);
        c->r[0] = (uint32_t)-1;
        break;
    }
}

/* ======================================================================== */
/* flash ROM (128 KiB at 0x00200000)                                         */
/* ======================================================================== */

#define FLASH_SIZE 0x20000u
static uint8_t g_flash[FLASH_SIZE];

/* partitions: {offset, size} (KOS flashrom.h FLASHROM_PT_*) */
static const uint32_t flash_parts[5][2] = {
    {0x1A000, 0x2000},   /* 0 factory: region / ID (read-only) */
    {0x18000, 0x2000},   /* 1 reserved */
    {0x1C000, 0x4000},   /* 2 block-allocated: system config (block 5) */
    {0x10000, 0x8000},   /* 3 block-allocated: game settings */
    {0x00000, 0x10000},  /* 4 block-allocated */
};

/* the Shinobi fm/KOS CRC of a 64-byte block's first 62 bytes */
static uint16_t flash_crc(const uint8_t *d, int n) {
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < n; i++) {
        crc ^= (uint16_t)(d[i] << 8);
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return (uint16_t)~crc;
}

/* individual ID bytes (Shinobi's 6-byte individual ID), arbitrary but fixed */
static const uint8_t g_console_id[6] = {0x49, 0x4C, 0x42, 0x4C, 0x44, 0x01};

static void flash_build(void) {
    memset(g_flash, 0xFF, sizeof g_flash);
    memset(g_flash + 0x18000, 0x00, 0x2000);   /* partition 1 reads as zeros */

    /* partition 0: factory data.  "00110" = USA (country '1', default
     * language '1' English, broadcast '0' NTSC); then the console ID with
     * its check bytes at 0x1A056 (record[0] = ~sum, record[1] = sum). */
    uint8_t *f0 = g_flash + 0x1A000;
    memcpy(f0, "00110", 5);
    memcpy(f0 + 5, "Dreamcast  ", 11);
    uint8_t sum = 0;
    for (int i = 0; i < 6; i++) sum = (uint8_t)(sum + g_console_id[i]);
    f0[0x56] = (uint8_t)~sum;
    f0[0x57] = sum;
    memcpy(f0 + 0x58, g_console_id, 6);

    /* partition 2: a formatted Shinobi fm log bank ("KATANA_FLASH____",
     * bank 2, type 0 = log) holding one packet for offset 5, the system
     * config: time (seconds since 1950, LE), 0, language 1 (English),
     * sound 0 (stereo), autostart 0, rest 0xFF.  The allocation map (last
     * 64 bytes) marks one packet used. */
    uint8_t *f2 = g_flash + 0x1C000;
    memcpy(f2, "KATANA_FLASH____", 16);
    f2[16] = 2;
    f2[17] = 0;
    uint8_t *pk = f2 + 64;
    pk[0] = 5; pk[1] = 0;
    const char *rtc = getenv("ILLBLEED_RTC");   /* fixed clock (aica.c rtc_now) */
    uint32_t t = (uint32_t)(rtc && *rtc ? strtoll(rtc, NULL, 0) : (long long)sh4rt_host_clock()) + 631152000u;   /* 1970 -> 1950 epoch; unset: local time */
    pk[2] = (uint8_t)t; pk[3] = (uint8_t)(t >> 8); pk[4] = (uint8_t)(t >> 16); pk[5] = (uint8_t)(t >> 24);
    pk[6] = 0;      /* (unknown; "GM") */
    pk[7] = 1;      /* language: English */
    pk[8] = 0;      /* stereo */
    pk[9] = 0;      /* autostart on */
    uint16_t crc = flash_crc(pk, 62);
    pk[62] = (uint8_t)crc; pk[63] = (uint8_t)(crc >> 8);
    f2[0x4000 - 64] = 0x7F;   /* first log packet used */
}

static int flash_part_of(uint32_t ofs) {
    for (int i = 0; i < 5; i++)
        if (ofs >= flash_parts[i][0] && ofs < flash_parts[i][0] + flash_parts[i][1]) return i;
    return -1;
}

static void flash_syscall(sh4_ctx *c) {
    uint32_t fn = c->r[7], a = c->r[4], b = c->r[5], n = c->r[6];
    switch (fn) {
    case 0:   /* info(part, {offset, size}) */
        if (a >= 5) { c->r[0] = (uint32_t)-1; break; }
        sh4_write32(c, b, flash_parts[a][0]);
        sh4_write32(c, b + 4, flash_parts[a][1]);
        c->r[0] = 0;
        break;
    case 1:   /* read(offset, dst, n) -> 0 (fm.c only tests for -1) */
        a &= FLASH_SIZE - 1;
        if (a + n > FLASH_SIZE) { c->r[0] = (uint32_t)-1; break; }
        guest_write(c, b, g_flash + a, n);
        c->r[0] = 0;
        break;
    case 2: { /* write(offset, src, n) -> n; flash can only clear bits */
        uint8_t tmp[256];
        a &= FLASH_SIZE - 1;
        if (a + n > FLASH_SIZE || flash_part_of(a) == 0) { c->r[0] = (uint32_t)-1; break; }
        HLOG("[flash] write %X+%u\n", a, n);
        for (uint32_t done = 0; done < n;) {
            uint32_t k = n - done > sizeof tmp ? (uint32_t)sizeof tmp : n - done;
            guest_read(c, b + done, tmp, k);
            for (uint32_t i = 0; i < k; i++) g_flash[a + done + i] &= tmp[i];
            done += k;
        }
        c->r[0] = n;
        break;
    }
    case 3: { /* delete(offset): erase the partition holding it */
        int pi = flash_part_of(a & (FLASH_SIZE - 1));
        if (pi <= 0) { c->r[0] = (uint32_t)-1; break; }
        HLOG("[flash] erase partition %d\n", pi);
        memset(g_flash + flash_parts[pi][0], 0xFF, flash_parts[pi][1]);
        c->r[0] = 0;
        break;
    }
    default:
        fprintf(stderr, "[flash] unknown function %u\n", fn);
        c->r[0] = (uint32_t)-1;
        break;
    }
}

/* ======================================================================== */
/* sysinfo, ROM font, system                                                 */
/* ======================================================================== */

/* The record kbCfgGetId returns (24 bytes at 0x8C000068, filled by init):
 *   0 ~checksum, 1 checksum, 2-7 individual ID      (flash 0x1A056)
 *   8-12 "00110": country '1' (USA), language '1', broadcast '0' (NTSC)
 *   13-15 zero
 *   16-23 the system config packet's data (time, ?, language, sound,
 *         autostart); syBtCfgSet re-reads it from flash bank 2 */
#define SYSINFO_REC 0x8C000068u

static void sysinfo_init(sh4_ctx *c) {
    uint8_t rec[24];
    memset(rec, 0, sizeof rec);
    memcpy(rec, g_flash + 0x1A056, 8);
    memcpy(rec + 8, g_flash + 0x1A000, 5);
    memcpy(rec + 16, g_flash + 0x1C000 + 64 + 2, 8);
    guest_write(c, SYSINFO_REC, rec, sizeof rec);
}

static void sysinfo_syscall(sh4_ctx *c) {
    switch (c->r[7]) {
    case 0:   /* init (kbCfgIni) */
        sysinfo_init(c);
        c->r[0] = 0;
        break;
    case 2:   /* icon(n, dest): 704 bytes for icons 0-9 (blank here) */
        if (c->r[4] > 9) { c->r[0] = (uint32_t)-1; break; }
        if (c->r[5]) {
            uint8_t z[704];
            memset(z, 0, sizeof z);
            guest_write(c, c->r[5], z, sizeof z);
        }
        c->r[0] = 704;
        break;
    case 3:   /* ID: address of the record */
        c->r[0] = SYSINFO_REC;
        break;
    default:
        fprintf(stderr, "[sysinfo] unknown function %u\n", c->r[7]);
        c->r[0] = (uint32_t)-1;
        break;
    }
}

/* ROM font: the real one is ~520 KB in the boot ROM (288 12x24 narrow
 * glyphs, then 7078 24x24 wide glyphs, then 129 32x32 VMU icons).  Illbleed
 * never calls this vector; we hand out a blank buffer covering the narrow
 * glyphs (288 * 36 bytes) at 0x8C002000, in low RAM the BIOS owns.  Reads
 * of wide glyphs past it see whatever lies above. */
#define ROMFONT_ADDR 0x8C002000u
#define ROMFONT_SIZE (288u * 36u)

static void romfont_syscall(sh4_ctx *c) {
    switch (c->r[1]) {
    case 0: c->r[0] = ROMFONT_ADDR; break;   /* address */
    case 1: c->r[0] = 0; break;              /* lock: always succeeds */
    case 2: c->r[0] = 0; break;              /* unlock */
    default: c->r[0] = (uint32_t)-1; break;
    }
}

static uint32_t g_boot_sectors;   /* whole 2048-byte sectors of the boot file */

static void system_syscall(sh4_ctx *c) {
    int32_t fn = (int32_t)c->r[4];
    switch (fn) {
    case 0:   /* normal init: GD-ROM DMA start address after the boot file,
               * IML2NRM cleared, border colour (also returned) */
        sh4_write32(c, 0xA05F7404u, 0x0C010000u + g_boot_sectors * 2048u);
        sh4_write32(c, 0xA05F6910u, 0);
        c->r[0] = 0x00C0BEBCu;
        sh4_write32(c, 0xA05F8040u, c->r[0]);
        break;
    case 2:   /* check disc (syBtCheckDisc): reload 7 sectors of IP.BIN to 0x8C008100 */
        if (gdrom_is_open())
            for (uint32_t i = 0; i < 7; i++)
                if (gdrom_read_sectors(GDROM_HD_START_FAD + i, 1, gd.secbuf, 0) == 0)
                    guest_write(c, 0x8C008100u + i * 2048u, gd.secbuf, 2048);
        c->r[0] = 0;
        break;
    case -1:  /* reset */
    case 1:   /* exit to the BIOS menu (syBtExit) */
    case 3:   /* CD player menu / app-root exit */
        fprintf(stderr, "[hle] game requested %s (system call %d): exiting\n",
                fn == -1 ? "reset" : "BIOS menu", fn);
        fflush(stderr);
        exit(0);
    default:
        fprintf(stderr, "[hle] system call %d ignored\n", fn);
        c->r[0] = 0;
        break;
    }
}

/* ======================================================================== */

static int g_hle_ready;

static uint32_t rd_le32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* size in bytes of the boot file IP.BIN names (offset 0x60), found in the
 * ISO 9660 root directory; 0 if not found */
static uint32_t boot_file_size(const uint8_t *ipbin) {
    char name[17];
    int n = 0;
    while (n < 16 && ipbin[0x60 + n] > ' ') { name[n] = (char)ipbin[0x60 + n]; n++; }
    name[n] = 0;
    uint8_t pvd[2048], dir[2048];
    if (!n || gdrom_read_sectors(GDROM_HD_START_FAD + 16, 1, pvd, 0) != 0) return 0;
    uint32_t root = rd_le32(pvd + 156 + 2), rsize = rd_le32(pvd + 156 + 10);
    /* only the root directory is read (no recursion); a damaged size field
     * must not turn this into millions of sector reads */
    uint32_t nsec = rsize / 2048u + (rsize % 2048u != 0);
    if (nsec > 1024u) nsec = 1024u;
    for (uint32_t s = 0; s < nsec; s++) {
        if (gdrom_read_sectors(root + 150 + s, 1, dir, 0) != 0) return 0;
        for (uint32_t o = 0; o + 33 < 2048 && dir[o]; o += dir[o]) {
            uint8_t fl = dir[o + 32];
            const char *id = (const char *)dir + o + 33;
            /* the name must lie inside its record and the sector */
            if (dir[o] < 34u || 33u + fl > dir[o] || o + dir[o] > 2048u) break;
            if (fl >= n && memcmp(id, name, (size_t)n) == 0 && (fl == n || id[n] == ';'))
                return rd_le32(dir + o + 10);
        }
    }
    return 0;
}

/* ======================================================================== */
/* modem slot ID (G2, 0x00600000)                                            */
/* ======================================================================== */
/* Shinobi's syExtChkInit reads two ID bytes: 0x00600004 type (0x10 = modem)
 * and 0x00600000 info (bits 7-6 speed: 0x00 33.6k, 0x40 56k; bits 3-0
 * country: 0 USA, 2 Europe).  $ILLBLEED_MODEM = 56k (default: the North
 * American console's built-in modem, 56k USA), 33k (33.6k USA), 33k-eu
 * (33.6k Europe: what the Flycast oracle reports, info byte 0x02) or none
 * (no expansion: both bytes read 0).  Only the ID is modelled; the modem's
 * registers (0x00600400 up) read 0, which no game path here touches. */
static uint8_t g_modem_type, g_modem_info;

static int modem_read(void *u, sh4_ctx *c, uint32_t a, int size, uint32_t *v) {
    (void)u; (void)c; (void)size;
    uint32_t off = a & 0x7FFu;
    *v = off < 0x400u ? ((off & 4u) ? g_modem_type : g_modem_info) : 0u;
    return 1;
}

static int modem_write(void *u, sh4_ctx *c, uint32_t a, uint32_t v, int size) {
    (void)u; (void)c; (void)a; (void)v; (void)size;
    return 1;
}

static void modem_init(void) {
    static int registered;
    const char *m = getenv("ILLBLEED_MODEM");
    if (m && !strcmp(m, "none")) g_modem_type = g_modem_info = 0;
    else if (m && !strcmp(m, "33k")) { g_modem_type = 0x10; g_modem_info = 0x00; }
    else if (m && !strcmp(m, "33k-eu")) { g_modem_type = 0x10; g_modem_info = 0x02; }
    else { g_modem_type = 0x10; g_modem_info = 0x40; }
    if (!registered++) sh4rt_mmio_register(0x00600000u, 0x800u, modem_read, modem_write, NULL);
}

/* The parent directory of p, in place ("a/b" -> "a", "b" -> ".", "" -> "..",
 * "C:\x" -> "C:\", "/x" -> "/"; a root stays itself). */
static void path_up(char *p, size_t cap) {
    char *s = strrchr(p, '\\'), *s2 = strrchr(p, '/');
    if (s2 > s) s = s2;
    if (s) {
        if (s == p || (s == p + 2 && p[1] == ':')) s[1] = 0;   /* keep the root's separator */
        else *s = 0;
    } else if (!*p || !strcmp(p, ".")) {
        snprintf(p, cap, "..");
    } else {
        snprintf(p, cap, ".");
    }
}

static int hle_file_exists(const char *p) {
    FILE *f = discimg_fopen(p, "rb");   /* UTF-8 paths (disc_image.txt) */
    if (f) fclose(f);
    return f != NULL;
}

/* The disc this game's 1ST_READ.BIN comes from, by its IP.BIN (the first
 * sector of the high-density area, FAD 45150): hardware id at 0, product
 * number at 0x40, version at 0x4A (as tools/setup checks it). */
/* per game (game.h): Illbleed T46001N V1.002, D2 MK-51036 V1.000 (disc 1
 * sorts first by name, and the disc set finds the others); an unknown game
 * takes any Dreamcast disc */
#define HLE_DISC_PRODUCT (game_text_get()->disc_product)   /* the game's IP.BIN (gamedesc.h) */
#define HLE_DISC_VERSION (game_text_get()->disc_version)
#ifdef _WIN32
static int find_disc_ip(const char *path, char *why, size_t cap) {
    char err[160] = "";
    discimg *d = discimg_open(path, err, sizeof err);
    if (!d) { snprintf(why, cap, "cannot be read (%.70s)", err); return 0; }
    uint8_t s[2048];
    int ok = discimg_read(d, DISCIMG_HD_START_LBA + 150u, 1, s, 0) == 0;
    discimg_close(d);
    if (!ok || memcmp(s, "SEGA SEGAKATANA", 15)) { snprintf(why, cap, "not a Dreamcast GD-ROM (no IP.BIN)"); return 0; }
    char prod[11], ver[7];
    memcpy(prod, s + 0x40, 10);
    prod[10] = 0;
    memcpy(ver, s + 0x4A, 6);
    ver[6] = 0;
    for (int i = 9; i >= 0 && prod[i] == ' '; i--) prod[i] = 0;
    snprintf(why, cap, "%s %s", prod, ver);
    if (!*HLE_DISC_PRODUCT) return 1;
    return !strcmp(prod, HLE_DISC_PRODUCT) && !strcmp(ver, HLE_DISC_VERSION);
}
#endif

/* ---- multi-disc sets ----
 * A game on several GD-ROMs (D2: four, one identical 1ST_READ.BIN on each)
 * gets its discs from the folder of the first image: every .gdi/.chd/.cue
 * there, and in the folders next to it (one folder per disc, as Redump sets
 * are often unpacked), whose IP.BIN has the same product number and version
 * as the first image's is disc n of the set by its device field
 * ("GD-ROMn/m", IP.BIN 0x25).  ILLBLEED_DISC=<n> starts with disc n.  The
 * game asks for another disc in its own way (D2: a "change disc" screen that
 * waits for the tray to open and close and then looks for D2DISC<n>.ID);
 * hle_disc_change opens the tray and closes it with another disc. */
#define DISCSET_MAX 8
static char g_discset[DISCSET_MAX + 1][1024];   /* [n]: image of disc n, "" unknown */
static int g_discset_total;                     /* m of GD-ROMn/m (first image) */
/* code review D2-3 #1: the images the player chose for discs 2..m, from
 * disc_image.txt's "disc<n>=" lines (setup, a set read in place), and the
 * first image hle_find_disc returned with them: they are taken before the
 * folder scan only for a set started from that image */
static char g_discpref[DISCSET_MAX + 1][1024];
static char g_discpref_first[1200];

/* IP.BIN of an image: product (0x40, 10 chars, trailing spaces cut),
 * version (0x4A, 6) and disc n / m from "GD-ROMn/m" at 0x25.  0 if it is
 * not a readable Dreamcast disc. */
static int disc_ip_ident(const char *path, char prod[11], char ver[7], int *n, int *m) {
    char err[160] = "";
    discimg *d = discimg_open(path, err, sizeof err);
    if (!d) return 0;
    uint8_t s[2048];
    int ok = discimg_read(d, DISCIMG_HD_START_LBA + 150u, 1, s, 0) == 0;
    discimg_close(d);
    if (!ok || memcmp(s, "SEGA SEGAKATANA", 15)) return 0;
    memcpy(prod, s + 0x40, 10);
    prod[10] = 0;
    for (int i = 9; i >= 0 && prod[i] == ' '; i--) prod[i] = 0;
    memcpy(ver, s + 0x4A, 6);
    ver[6] = 0;
    *n = *m = 0;
    if (!memcmp(s + 0x25, "GD-ROM", 6) && s[0x2B] >= '1' && s[0x2B] <= '9' && s[0x2C] == '/' &&
        s[0x2D] >= '1' && s[0x2D] <= '9') {
        *n = s[0x2B] - '0';
        *m = s[0x2D] - '0';
    }
    return 1;
}

#ifdef _WIN32
/* every image in dir that belongs to the set */
static void discset_scan_dir(const char *dir, const char *prod, const char *ver) {
    /* sbd: the installed game data of each disc (setup writes them side by side) */
    static const char *const kinds[] = {"gdi", "chd", "cue", "sbd"};
    char pat[1200], p[1200];
    for (int k = 0; k < 4; k++) {
        snprintf(pat, sizeof pat, "%s/*.%s", dir, kinds[k]);
        struct _finddata_t fd;
        intptr_t h = _findfirst(pat, &fd);
        if (h == -1) continue;
        do {
            if (fd.attrib & _A_SUBDIR) continue;
            snprintf(p, sizeof p, "%s/%s", dir, fd.name);
            char pr[11], vr[7];
            int n, m;
            if (!disc_ip_ident(p, pr, vr, &n, &m) || strcmp(pr, prod) || strcmp(vr, ver)) continue;
            if (n >= 1 && n <= DISCSET_MAX && !g_discset[n][0] && strlen(p) < sizeof g_discset[n])
                snprintf(g_discset[n], sizeof g_discset[n], "%s", p);
        } while (_findnext(h, &fd) == 0);
        _findclose(h);
    }
}
#endif

static void discset_build(const char *first) {
    memset(g_discset, 0, sizeof g_discset);
    g_discset_total = 0;
    g_disc.number = 0;
    char prod[11], ver[7];
    int n, m;
    if (!first || !disc_ip_ident(first, prod, ver, &n, &m) || n < 1 || n > DISCSET_MAX) return;
    g_disc.number = n;
    g_discset_total = m;
    snprintf(g_discset[n], sizeof g_discset[n], "%s", first);
    if (m <= 1) return;
    if (g_discpref_first[0] && !strcmp(g_discpref_first, first)) {
        /* the player's own image of a disc (disc_image.txt), when it is that
         * disc of this set; else the folder scan below decides */
        for (int i = 1; i <= m && i <= DISCSET_MAX; i++) {
            if (i == n || !g_discpref[i][0]) continue;
            char pr[11], vr[7];
            int pn = 0, pm = 0;
            if (disc_ip_ident(g_discpref[i], pr, vr, &pn, &pm) && !strcmp(pr, prod) && !strcmp(vr, ver) && pn == i) {
                snprintf(g_discset[i], sizeof g_discset[i], "%s", g_discpref[i]);
                fprintf(stderr, "[gdrom] disc %d: %s (disc_image.txt)\n", i, g_discpref[i]);
            } else {
                fprintf(stderr, "[gdrom] disc_image.txt names %s for disc %d, which is not disc %d of this set "
                                "(or does not open): the folder scan decides\n", g_discpref[i], i, i);
            }
        }
    }
#ifdef _WIN32
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", first);
    path_up(dir, sizeof dir);
    discset_scan_dir(dir, prod, ver);
    int missing = 0;
    for (int i = 1; i <= m && i <= DISCSET_MAX; i++) missing |= !g_discset[i][0];
    if (missing) {   /* one folder per disc: the folders next to this one */
        char parent[1024], pat[1200], sub[1200];
        snprintf(parent, sizeof parent, "%s", dir);
        path_up(parent, sizeof parent);
        snprintf(pat, sizeof pat, "%s/*", parent);
        struct _finddata_t fd;
        intptr_t h = _findfirst(pat, &fd);
        if (h != -1) {
            do {
                if (!(fd.attrib & _A_SUBDIR) || !discset_dir_scanned(fd.name)) continue;   /* discset.h */
                snprintf(sub, sizeof sub, "%s/%s", parent, fd.name);
                discset_scan_dir(sub, prod, ver);
            } while (_findnext(h, &fd) == 0);
            _findclose(h);
        }
    }
#endif
    fprintf(stderr, "[gdrom] %s: disc %d of %d; the set:", prod, n, m);
    for (int i = 1; i <= m && i <= DISCSET_MAX; i++)
        fprintf(stderr, " %d=%s", i, g_discset[i][0] ? "found" : "MISSING");
    fprintf(stderr, "\n");
}

int hle_disc_number(void) { return g_disc.tray_open ? 0 : g_disc.number; }
int hle_disc_count(void) { return g_discset_total; }
const char *hle_disc_set_image(int n) { return n >= 1 && n <= DISCSET_MAX ? g_discset[n] : ""; }

/* Put disc n in (closing the tray), or open the tray (n = 0).  Commands in
 * flight end with "not ready, medium not present" as on a real drive when
 * the lid opens. */
int hle_disc_change(int n) {
    if (n == 0) {
        if (g_disc.tray_open) return 0;
        if (g_gd_event >= 0 && g_gd_ctx) sh4rt_event_cancel(g_gd_ctx, g_gd_event);
        gd_job_drop();
        for (int i = 0; i < MAX_REQS; i++)
            if (gd.req[i].id && (gd.req[i].state == REQ_RUNNING || gd.req[i].state == REQ_STREAMING))
                gd_fail(&gd.req[i], SENSE_NOT_READY, 0x3A);
        gdrom_close();
        g_disc.tray_open = 1;
        gd.drive = DRV_OPEN;
        fprintf(stderr, "[gdrom] tray open (disc %d out)\n", g_disc.number);
        return 0;
    }
    if (n < 1 || n > DISCSET_MAX || !g_discset[n][0]) {
        fprintf(stderr, "[gdrom] disc %d: not in the set (%d discs found)\n", n, g_discset_total);
        return -1;
    }
    if (!g_disc.tray_open) hle_disc_change(0);
    int ok = gdrom_open(g_discset[n]) == 0;
    g_disc.tray_open = 0;
    g_disc.number = ok ? n : 0;
    g_disc.attention = ok;
    gd.drive = ok ? DRV_PAUSED : DRV_NODISC;
    gd.head_fad = GDROM_HD_START_FAD;
    fprintf(stderr, "[gdrom] tray closed with disc %d%s\n", n, ok ? "" : " (the image did not open: no disc)");
    return ok ? 0 : -1;
}

/* what the last hle_find_disc saw, for hle_disc_missing_message */
static char g_named_missing[1200];   /* the path disc_image.txt named, which cannot be opened */
static char g_disc_dir[1024];        /* the data folder looked in */

/* the installed game data's name ends in .sbd (discdata.h) */
static int ends_sbd(const char *p) {
    size_t n = p ? strlen(p) : 0;
    if (n < 4) return 0;
    const char *e = p + n - 4;
    return e[0] == '.' && (e[1] | 32) == 's' && (e[2] | 32) == 'b' && (e[3] | 32) == 'd';
}

/* the message box's title, by the same cases as the message below (the nit
 * of review 4: it said "disc image not found" for damaged game data too) */
/* the product's name in these messages (its stub is <name>.exe: STILLBLEED.exe) */
static const char *hle_product(void) {
    const char *p = game_text_get()->product;
    return p && *p ? p : "STILLBLEED";
}

const char *hle_disc_missing_title(const char *tried) {
    static char t[160];
    const char *what = ends_sbd(tried)             ? "the installed game data cannot be used"
                       : ends_sbd(g_named_missing) ? "the installed game data is missing"
                       : tried && *tried           ? "the disc image cannot be opened"
                                                   : "disc image not found";
    snprintf(t, sizeof t, "%s: %s", hle_product(), what);
    return t;
}

/* The plain message for a run without a disc image (main.c prints it and,
 * with a window, shows it in a message box).  tried: the image given on the
 * command line or in ILLBLEED_GDI that did not open, else NULL. */
void hle_disc_missing_message(const char *tried, char *out, size_t cap) {
    const char *dir = g_disc_dir[0] ? g_disc_dir : "data";
#ifdef _WIN32
    const char *sep = "\\";
#else
    const char *sep = "/";
#endif
    const char *fix_head = "To fix it, either:\n";
    const char *gname = game_text_get()->game_name, *pn = hle_product();
    char fix[1600];
    snprintf(fix, sizeof fix,
             "%s"
             "  - run setup again: start %s.exe --setup (in the %s folder) and choose the image "
             "where it is now, or\n"
             "  - edit %s%sdisc_image.txt so that its first line is the image's full path (the .gdi, .cue or .chd).",
             fix_head, pn, pn, dir, sep);
    int tried_data = ends_sbd(tried), named_data = ends_sbd(g_named_missing);
    const char *why = gdrom_last_error();
    char rerun[400];
    snprintf(rerun, sizeof rerun,
             "Run setup again to install it again: start %s.exe --setup (in the %s folder) "
             "and choose your disc image (setup checks it and writes the game data anew).", pn, pn);
    if (tried_data) {
        snprintf(out, cap,
                 "%s's installed game data cannot be used:\n  %s\n%s%s\n\n%s",
                 pn, tried, why && *why ? "  " : "", why && *why ? why : "", rerun);
    } else if (named_data) {
        snprintf(out, cap,
                 "%s's installed game data is missing:\n  %s\n(it may have been deleted or moved).\n\n%s",
                 pn, g_named_missing, rerun);
    } else if (tried && *tried) {
        snprintf(out, cap,
                 "%s cannot open the %s disc image\n  %s\n"
                 "The file is missing, unreadable or not a disc image: it may have been moved, renamed or deleted, "
                 "or its drive is not connected.\n\n"
                 "Give the image's current path instead, or run setup again (start %s.exe --setup).",
                 pn, gname, tried, pn);
    } else if (g_named_missing[0]) {
        snprintf(out, cap,
                 "%s cannot find the %s disc image.\n\n"
                 "It was set up to read\n  %s\n"
                 "but that file is not there any more: the image was probably moved or renamed (or deleted), or "
                 "the drive it is on is not connected.\n\n%s",
                 pn, gname, g_named_missing, fix);
    } else {
        snprintf(out, cap,
                 "%s cannot find the %s disc image: %s%sdisc_image.txt is missing and there is no "
                 ".gdi, .cue or .chd in %s.\n\n%s",
                 pn, gname, dir, sep, dir, fix);
    }
}

int hle_find_disc(const char *boot_bin, char *out, size_t cap) {
    g_named_missing[0] = 0;
    g_disc_dir[0] = 0;
    memset(g_discpref, 0, sizeof g_discpref);
    g_discpref_first[0] = 0;
    if (!boot_bin || !*boot_bin || !out || cap == 0) return -1;
    char dir[1024];
    if (strlen(boot_bin) >= sizeof dir) return -1;
    snprintf(dir, sizeof dir, "%s", boot_bin);
    path_up(dir, sizeof dir);   /* .../data/files */
    path_up(dir, sizeof dir);   /* .../data */
    snprintf(g_disc_dir, sizeof g_disc_dir, "%s", dir);
    /* 1. disc_image.txt: the image's path on its first line (relative to dir) */
    char p[1200], line[1024];
    snprintf(p, sizeof p, "%s/disc_image.txt", dir);
    FILE *f = fopen(p, "r");
    if (f) {
        char *l = fgets(line, sizeof line, f);
        /* later lines: "disc<n>=<path>", the player's image of disc n of a
         * set read in place (setup; code review D2-3 #1) */
        char more[1200];
        while (l && fgets(more, sizeof more, f)) {
            size_t k = strlen(more);
            while (k && (more[k - 1] == '\n' || more[k - 1] == '\r' || more[k - 1] == ' ' || more[k - 1] == '\t'))
                more[--k] = 0;
            if (strncmp(more, "disc", 4) || more[4] < '1' || more[4] > '9' || more[5] != '=' || !more[6]) continue;
            const int dn = more[4] - '0';
            const char *v = more + 6;
            const int abs_v = v[0] == '/' || v[0] == '\\' || (v[0] && v[1] == ':');
            if (dn > DISCSET_MAX) continue;
            if (abs_v) snprintf(g_discpref[dn], sizeof g_discpref[dn], "%s", v);
            else snprintf(g_discpref[dn], sizeof g_discpref[dn], "%.500s/%.500s", dir, v);
        }
        fclose(f);
        if (l) {
            if (!memcmp(l, "\xEF\xBB\xBF", 3)) l += 3;   /* UTF-8 (setup, gdi_extract), a BOM from an editor */
            size_t n = strlen(l);
            while (n && (l[n - 1] == '\n' || l[n - 1] == '\r' || l[n - 1] == ' ' || l[n - 1] == '\t')) l[--n] = 0;
            while (*l == ' ' || *l == '\t') l++;
            int absolute = l[0] == '/' || l[0] == '\\' || (l[0] && l[1] == ':');
            if (*l) {
                if (absolute) snprintf(p, sizeof p, "%s", l);
                else snprintf(p, sizeof p, "%s/%s", dir, l);
                if (hle_file_exists(p) && strlen(p) < cap) {
                    snprintf(out, cap, "%s", p);
                    snprintf(g_discpref_first, sizeof g_discpref_first, "%s", p);
                    return 0;
                }
                fprintf(stderr, "[hle] %s/disc_image.txt names %s, which cannot be opened\n", dir, p);
                snprintf(g_named_missing, sizeof g_named_missing, "%s", p);
            }
        }
    }
    /* 2. the installed game data (setup: data\illbleed.sbd, discdata.h; a
     *    game's own name, gamedesc.h game_data_name: D2 d2-disc1.sbd), when
     *    disc_image.txt does not name something that opens */
    snprintf(p, sizeof p, "%s/%s", dir, game_data_name());
    if (hle_file_exists(p) && strlen(p) < cap) { snprintf(out, cap, "%s", p); return 0; }
    /* 3. the images in dir: .gdi, then .chd, then .cue, each by name
     *    (discimg.c reads all three).  One: that one.  Several: the first
     *    whose IP.BIN is this game's disc (find_disc_ip); none of them is:
     *    refused, with the list */
#ifdef _WIN32
    static const char *const kinds[] = {"gdi", "chd", "cue"};
    enum { MAXC = 16 };
    char cand[MAXC][260];
    int nc = 0, more = 0;
    for (int k = 0; k < 3; k++) {
        int k0 = nc;
        snprintf(p, sizeof p, "%s/*.%s", dir, kinds[k]);
        struct _finddata_t fd;
        intptr_t h = _findfirst(p, &fd);
        if (h != -1) {
            do {
                if (fd.attrib & _A_SUBDIR) continue;
                if (nc == MAXC) { more = 1; break; }
                int at = nc++;   /* sorted by name within the kind */
                while (at > k0 && _stricmp(fd.name, cand[at - 1]) < 0) {
                    memcpy(cand[at], cand[at - 1], sizeof cand[0]);
                    at--;
                }
                snprintf(cand[at], sizeof cand[0], "%s", fd.name);
            } while (_findnext(h, &fd) == 0);
            _findclose(h);
        }
    }
    if (nc == 1) {
        snprintf(p, sizeof p, "%s/%s", dir, cand[0]);
        if (strlen(p) < cap) { snprintf(out, cap, "%s", p); return 0; }
        return -1;
    }
    if (nc > 1) {
        char why[MAXC][96];
        for (int i = 0; i < nc; i++) {
            snprintf(p, sizeof p, "%s/%s", dir, cand[i]);
            if (find_disc_ip(p, why[i], sizeof why[i]) && strlen(p) < cap) {
                fprintf(stderr, "[hle] %d disc images in %s: %s is %s\n", nc, dir, cand[i], why[i]);
                snprintf(out, cap, "%s", p);
                return 0;
            }
        }
        fprintf(stderr, "[hle] %d%s disc images in %s and none is %s %s: name the right one in %s/disc_image.txt "
                        "(or ILLBLEED_GDI)\n", nc, more ? "+" : "", dir, HLE_DISC_PRODUCT, HLE_DISC_VERSION, dir);
        for (int i = 0; i < nc; i++) fprintf(stderr, "[hle]   %s: %s\n", cand[i], why[i]);
    }
#else
    snprintf(p, sizeof p, "%s/disc.gdi", dir);
    if (hle_file_exists(p) && strlen(p) < cap) { snprintf(out, cap, "%s", p); return 0; }
#endif
    return -1;
}

void hle_init(sh4_ctx *c, const char *gdi_path) {
    modem_init();
    const char *lv = getenv("ILLBLEED_HLE_LOG");
    if (lv) g_log_level = atoi(lv);
    const char *inst = getenv("ILLBLEED_GD_INSTANT");
    g_gd_instant = inst && atoi(inst) != 0;
    const char *ll = getenv("ILLBLEED_LOAD_LOG");
    g_load_log = ll && atoi(ll) != 0;
    if (g_gd_event < 0) g_gd_event = sh4rt_event_new(gd_dma_event, NULL, "gdrom-dma");
    g_gd_ctx = c;
    {   /* DMA reads on the disc thread, except where guest state must not depend on host timing */
        static const char *const det[] = {"ILLBLEED_INPUT_SCRIPT", "ILLBLEED_INPUT_RECORD", "ILLBLEED_HASH_AT",
                                          "ILLBLEED_HASH_OUT", "ILLBLEED_HASH_DUMP", "ILLBLEED_ORACLE",
                                          "ILLBLEED_SHADOW"};
        int deterministic = 0;
        for (size_t i = 0; i < sizeof det / sizeof det[0]; i++) {
            const char *v = getenv(det[i]);
            if (v && *v) deterministic = 1;
        }
        int was = g_gd_async;
        g_gd_async = gdasync_policy(getenv("ILLBLEED_DISC_ASYNC"), sh4rt_headless(), deterministic);
        if (g_gd_async != was || !g_hle_ready)
            fprintf(stderr, "[gdrom] DMA reads %s\n",
                    g_gd_async ? "on the disc thread (ILLBLEED_DISC_ASYNC=0: synchronous)"
                               : "synchronous (headless or a deterministic run; ILLBLEED_DISC_ASYNC=1: on a thread)");
        const char *ds = getenv("ILLBLEED_DISC_SLOW_MS");
        if (ds && *ds) g_disc_slow_ms = atof(ds);
    }
    if (!gdi_path || !*gdi_path) gdi_path = getenv("ILLBLEED_GDI");
    if (!gdi_path || !*gdi_path) {
        gdrom_close();
        fprintf(stderr, "[hle] no disc image (none given, none found next to the game files): "
                        "the drive reports no disc\n");
    } else if (gdrom_open(gdi_path) == 0) {
        fprintf(stderr, "[hle] disc image %s\n", gdi_path);
        g_disc.tray_open = 0;
        discset_build(gdi_path);
        const char *dn = getenv("ILLBLEED_DISC");   /* start with disc n of the set */
        int want = dn && *dn ? atoi(dn) : 0;
        if (want > 0 && want != g_disc.number) {
            if (want <= DISCSET_MAX && g_discset[want][0] && gdrom_open(g_discset[want]) == 0) {
                g_disc.number = want;
                fprintf(stderr, "[hle] ILLBLEED_DISC=%d: disc image %s\n", want, g_discset[want]);
            } else {
                fprintf(stderr, "[hle] ILLBLEED_DISC=%d: no such disc in the set; disc %d stays in\n", want,
                        g_disc.number);
                gdrom_open(gdi_path);
            }
        }
    } else {
        fprintf(stderr, "[hle] no disc image (%s): the drive reports no disc\n", gdi_path);
    }
    gd_reset_state();
    flash_build();
    if (c) {
        uint8_t z[ROMFONT_SIZE];
        memset(z, 0, sizeof z);
        guest_write(c, ROMFONT_ADDR, z, sizeof z);
        sysinfo_init(c);
        /* The boot ROM leaves IP.BIN (the first 16 sectors of the HD data
         * track) at 0x8C008000; gdFs reads its app-root record at
         * 0x8C0080F0. */
        if (gdrom_is_open()) {
            uint8_t sec[2048];
            uint8_t ip0[2048] = {0};
            for (uint32_t i = 0; i < 16; i++)
                if (gdrom_read_sectors(GDROM_HD_START_FAD + i, 1, sec, 0) == 0) {
                    guest_write(c, 0x8C008000u + i * 2048u, sec, 2048);
                    if (i == 0) memcpy(ip0, sec, sizeof ip0);
                }
            g_boot_sectors = boot_file_size(ip0) / 2048u;
        }
    }
    g_hle_ready = 1;
}

static const char *syscall_name(uint32_t t) {
    switch (t) {
    case SH4_SYSCALL_SYSINFO:  return "SYSINFO";
    case SH4_SYSCALL_ROMFONT:  return "ROMFONT";
    case SH4_SYSCALL_FLASHROM: return "FLASHROM";
    case SH4_SYSCALL_GDROM:    return "GDROM";
    case SH4_SYSCALL_GDROM2:   return "GDROM2";
    case SH4_SYSCALL_MISC:     return "MISC";
    default:                   return "?";
    }
}

void sh4_hle_syscall(sh4_ctx *c, uint32_t target) {
    uint32_t vec = SH4_IS_RAM(target) ? (0x8C000000u | SH4_RAM_OFF(target)) : target;
    if (!g_hle_ready) hle_init(c, NULL);
    if (vec != SH4_SYSCALL_GDROM && hle_should_log())
        fprintf(stderr, "[hle] %s r1=%08X r4=%08X r5=%08X r6=%08X r7=%08X pr=%08X\n",
                syscall_name(vec), c->r[1], c->r[4], c->r[5], c->r[6], c->r[7], c->pr);
    switch (vec) {
    case SH4_SYSCALL_SYSINFO:  sysinfo_syscall(c); break;
    case SH4_SYSCALL_ROMFONT:  romfont_syscall(c); break;
    case SH4_SYSCALL_FLASHROM: flash_syscall(c); break;
    case SH4_SYSCALL_GDROM:
        if (c->r[6] == 0) {
            gd_syscall(c);
        } else if (c->r[6] == 0xFFFFFFFFu) {
            /* MISC super-function: 0 init (gdBtGdcReInitEntry), 1 set
             * vector / add descriptor (gdBtGdcAddDesc) */
            HLOG("[hle] MISC function %u (r4=%08X r5=%08X)\n", c->r[7], c->r[4], c->r[5]);
            c->r[0] = 0;
        } else {
            fprintf(stderr, "[hle] GDROM vector with super-function %08X ignored\n", c->r[6]);
            c->r[0] = (uint32_t)-1;
        }
        break;
    case SH4_SYSCALL_MISC:     system_syscall(c); break;
    case SH4_SYSCALL_GDROM2:   c->r[0] = 0; break;   /* not used by Illbleed */
    default: {   /* the first few, then a count a minute: a game looping on a bad
                  * call wrote 595 MB of these (D2 build 2) */
        static uint64_t n, since;
        static time_t last;
        time_t now = time(NULL);
        watchdog_unknown_syscall(target, c->pr);   /* a storm of them: the game has stopped (watchdog.h) */
        if (++n <= 8) {
            fprintf(stderr, "[hle] unknown syscall target 0x%08X (pr=0x%08X)%s\n", target, c->pr,
                    n == 8 ? " (more are counted, once a minute)" : "");
            last = now;
        } else {
            since++;
            if (now - last >= 60) {
                fprintf(stderr, "[hle] %llu more unknown syscalls in the last minute (now 0x%08X, pr=0x%08X; %llu in all)\n",
                        (unsigned long long)since, target, c->pr, (unsigned long long)n);
                since = 0;
                last = now;
            }
        }
        c->r[0] = 0;
        break;
    }
    }
}

/* ---- save states (savestate.c): GD-ROM drive and requests in flight, flash.
 * The read-delay event is the scheduler's (saved there by name). ---- */
#include "savestate.h"
void hle_state_io(ss_io *io) {
    int32_t had = g_disc.tray_open ? -1 : g_disc.number;   /* the disc in the drive before a load */
    SS_VAR(io, gd);
    SS_VAR(io, g_flash);
    SS_VAR(io, g_disc);   /* which disc is in, and the tray (savestate.c SS_LAYOUT 2) */
    game_disc_swap_state_io(io); /* an automatic disc swap in progress (gamedesc.c; SS_LAYOUT 3) */
    if (ss_loading(io)) {   /* the state's disc goes back into the drive */
        int32_t want = g_disc.tray_open ? -1 : g_disc.number;
        if (want != had) {
            if (want < 0) {
                gdrom_close();
            } else if (want > 0 && want <= DISCSET_MAX && g_discset[want][0]) {
                if (gdrom_open(g_discset[want]) != 0) ss_fail(io, "the state's disc image does not open");
            } else if (want > 0) {
                ss_fail(io, "the state was saved with a disc that is not in this set");
            }
            fprintf(stderr, "[gdrom] state load: %s\n", want < 0 ? "tray open" : "disc changed to the state's");
        }
    }
    {   /* a DMA read in flight is saved as the drive has it (what is left of
         * it); the disc thread's job is host state: after a load the next
         * event submits the rest again (gd_dma_event) */
        gd_req *r = ss_loading(io) ? gd_active_dma() : NULL;
        if (r)
            fprintf(stderr, "[gdrom] the state has a DMA read in flight: FAD %u, %u sectors left%s\n", r->rd_fad,
                    r->rd_left, g_gd_async ? " (the disc thread reads them again)" : "");
        if (ss_loading(io)) gd_job_drop();
    }
    /* a stream's offset into its sector indexes gd.secbuf at the next
     * transfer (gd_stream_out): the drive never leaves it at 2048 or more */
    if (ss_loading(io))
        for (int i = 0; i < MAX_REQS; i++)
            if (gd.req[i].st_ofs >= 2048u) { ss_fail(io, "bad GD-ROM stream offset"); break; }
}
