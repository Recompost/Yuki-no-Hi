/* Visual Memory Unit: storage (0x002), LCD (0x004) and clock (0x008).
 *
 * Storage is a 128 KiB image (256 blocks of 512 bytes) kept in memory and
 * written through to the image file on every block write; up to VMU_UNITS
 * cards (units), one per controller port (maple.c, vmucards.h).  A missing file is
 * created with an empty filesystem in the standard layout the BIOS and the
 * Katana 'bu' library write (all words little-endian):
 *   block 255      system block: 16 x 0x55, volume colour, BCD timestamp at
 *                  0x30, then from 0x40: last block 255, partition 0, system
 *                  block 255, FAT 254 (1 block), directory 253 (13 blocks),
 *                  icon 0, sort 0, user blocks 200, extra blocks 31 (200-230),
 *                  exec block 0, exec blocks 128
 *   block 254      FAT: one entry per block; 0xFFFC free, 0xFFFA end of chain
 *   blocks 253-241 directory, chained 253 -> 252 -> ... -> 241 (all empty)
 *   blocks 0-199   user area (200 blocks); 200-240 unused
 *
 * Commands: GETMINFO, BREAD (one 512-byte phase), BWRITE (four 128-byte
 * phases), GETLERR (block sync, reports success), LCD BWRITE (48x32 1 bpp,
 * kept in memory), clock BREAD/BWRITE (host local time plus an offset),
 * GETCOND/SETCOND on the clock function (buttons none pressed, beeps ignored).
 */
#include "maple_internal.h"
#include "replay.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SYS_BLOCK   255u
#define FAT_BLOCK   254u
#define DIR_BLOCK   253u
#define DIR_BLOCKS  13u
#define USER_BLOCKS 200u
#define EXTRA_BLOCKS 31u
#define EXEC_BLOCKS 128u

#define FAT_FREE 0xFFFCu
#define FAT_LAST 0xFFFAu

#define READ_PHASES  1u
#define WRITE_PHASES 4u

/* one card per unit (vmucards.h: unit k is in controller port k, socket 1).
 * Unit 0's image, LCD and clock are what save states carry. */
typedef struct {
    uint8_t img[VMU_IMAGE_SIZE];
    FILE *file;
    int open;                       /* answering (persisted or in memory only) */
    int persisted;                  /* its file is the card (else a blank card in memory only) */
    uint8_t lcd[192];
    long long clock_offset;         /* seconds added to the host clock */
    long long writes;               /* block writes so far, and the vblank of the last one */
    long long last_write_vbl;
} vmu_unit;
static vmu_unit g_unit[VMU_UNITS];
#define g_img (g_unit[0].img)
#define g_lcd (g_unit[0].lcd)
#define g_clock_offset (g_unit[0].clock_offset)

/* another thread reads the images (vmucards.c: backups, the Settings list)
 * while the game writes them: a block write and a snapshot never overlap
 * (both are memory copies; no file I/O under the lock) */
#include "host.h"
static host_lock g_img_lock = HOST_LOCK_INIT;
static void img_lock(void) { host_lock_acquire(&g_img_lock); }
static void img_unlock(void) { host_lock_release(&g_img_lock); }

/* the host's local time (sh4rt_host_clock), or ILLBLEED_RTC (Unix seconds)
 * advanced by guest vblanks, as in aica.c */
static time_t vmu_time_live(void) {
    const char *e = getenv("ILLBLEED_RTC");
    if (e && *e) return (time_t)(strtoll(e, NULL, 0) + (long long)(holly_raise_count(0, 3) * 1001 / 60000));
    return (time_t)sh4rt_host_clock();
}
/* through the bug report's replay tape (replay.h) */
static time_t vmu_time(void) { return (time_t)(int64_t)replay_tape(RP_VMU_TIME, (uint64_t)(int64_t)vmu_time_live()); }

/* The card's calendar converts the clock's seconds without a time zone, as
 * the console's own clock does (hle.c's RTC and aica.c's count the same
 * seconds), so the two clocks agree and a pinned clock (ILLBLEED_RTC) gives
 * the same guest state in every time zone.  1.0.0 converted with the host's
 * zone here: a fresh card's format date then differed by time zone, the game
 * reads it at boot, and setup's boot check failed for players in other time
 * zones.  Unpinned, the seconds are the host's local time (sh4rt_host_clock,
 * 0.5.8), as a console's clock set by its owner would be. */
static int vmu_tm(time_t t, struct tm *out) {
#ifdef _WIN32
    return gmtime_s(out, &t) == 0;
#else
    return gmtime_r(&t, out) != NULL;
#endif
}
static time_t vmu_mktime(struct tm *t) {
    t->tm_isdst = 0;
#ifdef _WIN32
    return _mkgmtime(t);
#else
    return timegm(t);
#endif
}
static void vmu_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static uint8_t vmu_bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

void vmu_format(uint8_t *img) {
    memset(img, 0, VMU_IMAGE_SIZE);

    uint8_t *sys = img + SYS_BLOCK * VMU_BLOCK_SIZE;
    memset(sys, 0x55, 16);
    time_t now = vmu_time_live();   /* a new card: host side, not the tape */
    struct tm tmv;
    struct tm *t = vmu_tm(now, &tmv) ? &tmv : NULL;
    if (t) {
        int year = t->tm_year + 1900;
        sys[0x30] = vmu_bcd(year / 100);
        sys[0x31] = vmu_bcd(year % 100);
        sys[0x32] = vmu_bcd(t->tm_mon + 1);
        sys[0x33] = vmu_bcd(t->tm_mday);
        sys[0x34] = vmu_bcd(t->tm_hour);
        sys[0x35] = vmu_bcd(t->tm_min);
        sys[0x36] = vmu_bcd(t->tm_sec);
        sys[0x37] = (uint8_t)((t->tm_wday + 6) % 7);   /* 0 = Monday */
    }
    vmu_put16(sys + 0x40, SYS_BLOCK);          /* last block */
    vmu_put16(sys + 0x42, 0);                  /* partition */
    vmu_put16(sys + 0x44, SYS_BLOCK);          /* system block */
    vmu_put16(sys + 0x46, FAT_BLOCK);
    vmu_put16(sys + 0x48, 1);
    vmu_put16(sys + 0x4A, DIR_BLOCK);
    vmu_put16(sys + 0x4C, DIR_BLOCKS);
    sys[0x4E] = 0;                         /* volume icon */
    sys[0x4F] = 0;                         /* sort */
    vmu_put16(sys + 0x50, USER_BLOCKS);        /* extra area starts after the user blocks */
    vmu_put16(sys + 0x52, EXTRA_BLOCKS);
    vmu_put16(sys + 0x54, 0);                  /* exec area block */
    vmu_put16(sys + 0x56, EXEC_BLOCKS);

    uint8_t *fat = img + FAT_BLOCK * VMU_BLOCK_SIZE;
    for (unsigned b = 0; b < VMU_BLOCKS; b++) vmu_put16(fat + b * 2, FAT_FREE);
    vmu_put16(fat + SYS_BLOCK * 2, FAT_LAST);
    vmu_put16(fat + FAT_BLOCK * 2, FAT_LAST);
    for (unsigned b = DIR_BLOCK; b > DIR_BLOCK - DIR_BLOCKS + 1; b--) vmu_put16(fat + b * 2, (uint16_t)(b - 1));
    vmu_put16(fat + (DIR_BLOCK - DIR_BLOCKS + 1) * 2, FAT_LAST);
}

static void unit_close(vmu_unit *v) {
    if (v->file) {
        fflush(v->file);
        fclose(v->file);
        v->file = NULL;
    }
    v->open = 0;
    v->persisted = 0;
}

int vmu_open_unit(int u, const char *path) {
    if (u < 0 || u >= VMU_UNITS) return 1;
    vmu_unit *v = &g_unit[u];
    unit_close(v);
    /* the file is read (or made) into a buffer of its own first: no file I/O
     * under img_lock (the Settings worker snapshots the images under it).
     * Only maple_init's thread opens cards, so one static buffer will do. */
    static uint8_t buf[VMU_IMAGE_SIZE];
    FILE *keep = NULL;
    int r = 0;
    FILE *f = fopen(path, "r+b");
    int err = f ? 0 : errno;
    int missing = err == ENOENT;   /* the same fopen on the same path: only a file that is not there is made */
    if (f) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size == (long)VMU_IMAGE_SIZE && fread(buf, 1, VMU_IMAGE_SIZE, f) == VMU_IMAGE_SIZE) {
            keep = f;
        } else {
            fclose(f);
            if (size == (long)VMU_IMAGE_SIZE)   /* the right size, but the read failed (review round 6 N-6) */
                fprintf(stderr, "[vmu] %s cannot be read; using a blank card that will not be saved "
                                "(the file is left alone)\n", path);
            else
                fprintf(stderr, "[vmu] %s is not a %u-byte VMU image; using a blank card that will "
                                "not be saved (the file is left alone)\n", path, VMU_IMAGE_SIZE);
            vmu_format(buf);
            r = 1;
        }
    } else if (!missing) {
        /* there but not openable (held by another program without write
         * sharing, no permission): never "w+b", which would empty the real
         * card (review round 5 F-1); a blank in memory this run */
        fprintf(stderr, "[vmu] %s exists but cannot be opened (errno %d); using a blank card that will not be "
                        "saved (the file is left alone)\n", path, err);
        vmu_format(buf);
        r = 1;
    } else {
        vmu_format(buf);
        /* exclusive: a file that appeared since the open above (a sync tool
         * restoring it) is never emptied (review round 6 N-1) */
        f = fopen(path, "w+bx");
        if (!f || fwrite(buf, 1, VMU_IMAGE_SIZE, f) != VMU_IMAGE_SIZE || fflush(f) != 0) {
            if (!f && errno == EEXIST)
                fprintf(stderr, "[vmu] %s appeared while it was being made; using a blank card that will not be "
                                "saved (the file is left alone)\n", path);
            else
                fprintf(stderr, "[vmu] cannot create %s; saves will not persist\n", path);
            if (f) fclose(f);
            r = 1;
        } else {
            fprintf(stderr, "[vmu] created formatted image %s\n", path);
            keep = f;
        }
    }
    img_lock();
    memcpy(v->img, buf, VMU_IMAGE_SIZE);
    memset(v->lcd, 0, sizeof v->lcd);
    v->clock_offset = 0;
    v->writes = v->last_write_vbl = 0;
    v->file = keep;
    v->persisted = keep != NULL;
    v->open = 1;
    img_unlock();
    return r;
}

int vmu_open(const char *path) {
    vmu_close();
    return vmu_open_unit(0, path);
}

void vmu_close(void) {
    for (int u = 0; u < VMU_UNITS; u++) unit_close(&g_unit[u]);
}

int vmu_unit_open(int u) { return u >= 0 && u < VMU_UNITS && g_unit[u].open; }
int vmu_unit_persisted(int u) { return vmu_unit_open(u) && g_unit[u].persisted; }
/* vblanks since the unit's last block write (-1: none this session, or no unit) */
long long vmu_unit_idle_vbl(int u) {
    if (!vmu_unit_open(u) || !g_unit[u].writes) return -1;
    return (long long)holly_raise_count(0, 3) - g_unit[u].last_write_vbl;
}

/* the game is saving to a card, in any port: a quick save waits (savestate.c) */
int vmu_cards_busy(void) {
    for (int u = 0; u < VMU_UNITS; u++) {
        long long idle = vmu_unit_idle_vbl(u);
        if (idle >= 0 && idle < (long long)VMU_QUIET_VBL) return 1;
    }
    return 0;
}

int vmu_unit_snapshot(int u, uint8_t *out, long long *writes, long long *idle_vbl) {
    if (!vmu_unit_open(u)) return -1;
    vmu_unit *v = &g_unit[u];
    img_lock();
    memcpy(out, v->img, VMU_IMAGE_SIZE);
    if (writes) *writes = v->writes;
    if (idle_vbl) *idle_vbl = v->writes ? (long long)holly_raise_count(0, 3) - v->last_write_vbl : -1;
    img_unlock();
    return 0;
}

static void persist(vmu_unit *v, uint32_t off, uint32_t n) {
    if (!v->file) return;
    if (fseek(v->file, (long)off, SEEK_SET) != 0 || fwrite(v->img + off, 1, n, v->file) != n ||
        fflush(v->file) != 0) {
        static int warned;
        if (!warned++) fprintf(stderr, "[vmu] write to the image file failed\n");
    }
}

/* location word: partition, phase, block (big-endian) */
static void location(const maple_req *rq, unsigned *pt, unsigned *phase, unsigned *block) {
    const uint8_t *l = rq->data + 4;
    *pt = l[0];
    *phase = l[1];
    *block = ((unsigned)l[2] << 8) | l[3];
}

static void clock_now(const vmu_unit *v, struct tm *out) {
    time_t now = vmu_time() + (time_t)v->clock_offset;
    if (!vmu_tm(now, out)) memset(out, 0, sizeof *out);
}

static void storage(vmu_unit *v, const maple_req *rq, maple_resp *rs) {
    unsigned pt, phase, block;
    switch (rq->cmd) {
    case MAPLE_CMD_GETMINFO: {
        const uint8_t *sys = v->img + SYS_BLOCK * VMU_BLOCK_SIZE;
        uint8_t m[24];
        memset(m, 0, sizeof m);
        vmu_put16(m + 0, SYS_BLOCK);
        vmu_put16(m + 2, 0);
        vmu_put16(m + 4, SYS_BLOCK);
        vmu_put16(m + 6, FAT_BLOCK);
        vmu_put16(m + 8, 1);
        vmu_put16(m + 10, DIR_BLOCK);
        vmu_put16(m + 12, DIR_BLOCKS);
        m[14] = sys[0x4E];   /* volume icon */
        m[15] = 0;
        vmu_put16(m + 16, USER_BLOCKS);
        vmu_put16(m + 18, EXTRA_BLOCKS);
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_STORAGE);
        maple_resp_bytes(rs, m, sizeof m);
        return;
    }
    case MAPLE_CMD_BREAD:
        if (rq->nwords < 2) { rs->code = MAPLE_RES_BADCMD; return; }
        location(rq, &pt, &phase, &block);
        if (pt != 0 || block >= VMU_BLOCKS || phase >= READ_PHASES) {
            rs->code = MAPLE_RES_FILEERR;
            maple_resp_func(rs, MAPLE_FN_STORAGE);
            maple_resp_bytes(rs, NULL, 4);
            return;
        }
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_STORAGE);
        maple_resp_bytes(rs, rq->data + 4, 4);   /* echo the location */
        maple_resp_bytes(rs, v->img + block * VMU_BLOCK_SIZE, VMU_BLOCK_SIZE);
        return;
    case MAPLE_CMD_BWRITE: {
        if (rq->nwords < 2) { rs->code = MAPLE_RES_BADCMD; return; }
        location(rq, &pt, &phase, &block);
        uint32_t n = (uint32_t)(rq->nwords - 2) * 4;
        uint32_t chunk = VMU_BLOCK_SIZE / WRITE_PHASES;
        if (pt != 0 || block >= VMU_BLOCKS || phase >= WRITE_PHASES || n > chunk) {
            rs->code = MAPLE_RES_FILEERR;
            maple_resp_func(rs, MAPLE_FN_STORAGE);
            maple_resp_bytes(rs, NULL, 4);
            return;
        }
        uint32_t off = block * VMU_BLOCK_SIZE + phase * chunk;
        img_lock();
        memcpy(v->img + off, rq->data + 8, n);
        v->writes++;
        v->last_write_vbl = (long long)holly_raise_count(0, 3);
        img_unlock();
        persist(v, off, n);
        rs->code = MAPLE_RES_OK;
        return;
    }
    case MAPLE_CMD_GETLERR:
        if (v->file) fflush(v->file);
        rs->code = MAPLE_RES_OK;
        return;
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
}

static void lcd(vmu_unit *v, const maple_req *rq, maple_resp *rs) {
    switch (rq->cmd) {
    case MAPLE_CMD_GETMINFO: {
        /* 48 x 32 pixels, 1 bpp, monochrome */
        uint8_t m[4] = {48 - 1, 32 - 1, 0x10, 0x02};
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_LCD);
        maple_resp_bytes(rs, m, 4);
        return;
    }
    case MAPLE_CMD_BWRITE: {
        uint32_t n = rq->nwords >= 2 ? (uint32_t)(rq->nwords - 2) * 4 : 0;
        if (n > sizeof v->lcd) n = sizeof v->lcd;
        memcpy(v->lcd, rq->data + 8, n);
        rs->code = MAPLE_RES_OK;
        return;
    }
    case MAPLE_CMD_GETLERR:
        rs->code = MAPLE_RES_OK;
        return;
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
}

/* the clock's time block: year (LE u16), month, day, hour, minute, second,
 * day of week (0 = Monday) */
static void clock_fn(vmu_unit *v, const maple_req *rq, maple_resp *rs) {
    switch (rq->cmd) {
    case MAPLE_CMD_BREAD: {
        struct tm t;
        clock_now(v, &t);
        uint8_t b[8];
        vmu_put16(b, (uint16_t)(t.tm_year + 1900));
        b[2] = (uint8_t)(t.tm_mon + 1);
        b[3] = (uint8_t)t.tm_mday;
        b[4] = (uint8_t)t.tm_hour;
        b[5] = (uint8_t)t.tm_min;
        b[6] = (uint8_t)t.tm_sec;
        b[7] = (uint8_t)((t.tm_wday + 6) % 7);
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_CLOCK);
        maple_resp_bytes(rs, b, 8);
        return;
    }
    case MAPLE_CMD_BWRITE: {
        if (rq->nwords >= 4) {
            /* data: function, location, 8-byte time */
            const uint8_t *b = rq->data + 8;
            struct tm t;
            memset(&t, 0, sizeof t);
            t.tm_year = (b[0] | (b[1] << 8)) - 1900;
            t.tm_mon = b[2] - 1;
            t.tm_mday = b[3];
            t.tm_hour = b[4];
            t.tm_min = b[5];
            t.tm_sec = b[6];
            time_t set = vmu_mktime(&t);
            if (set != (time_t)-1) v->clock_offset = (long long)(set - vmu_time());
        }
        rs->code = MAPLE_RES_OK;
        return;
    }
    case MAPLE_CMD_GETCOND: {
        uint8_t b[4] = {0xFF, 0x00, 0x00, 0x00};   /* VMU buttons: none pressed */
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_CLOCK);
        maple_resp_bytes(rs, b, 4);
        return;
    }
    case MAPLE_CMD_SETCOND:   /* beeper */
        rs->code = MAPLE_RES_OK;
        return;
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
}

void vmu_handle_unit(int u, const maple_req *rq, maple_resp *rs) {
    vmu_unit *v = &g_unit[u < 0 || u >= VMU_UNITS ? 0 : u];
    switch (rq->cmd) {
    case MAPLE_CMD_DEVINFO:
    case MAPLE_CMD_ALLINFO: {
        /* function definitions in function-bit order, highest first:
         * clock, LCD (1 partition, 192-byte block, 1 write phase),
         * storage (1 partition, 512-byte block, 4 write phases, 1 read phase) */
        static const uint8_t fd[12] = {0x7E, 0x7E, 0x3F, 0x40,
                                       0x00, 0x05, 0x10, 0x00,
                                       0x00, 0x0F, 0x41, 0x00};
        int all = rq->cmd == MAPLE_CMD_ALLINFO;
        rs->code = all ? MAPLE_RES_ALLINFO : MAPLE_RES_DEVINFO;
        maple_resp_func(rs, MAPLE_FN_STORAGE | MAPLE_FN_LCD | MAPLE_FN_CLOCK);
        maple_resp_bytes(rs, fd, 12);
        maple_resp_u8(rs, 0xFF);
        maple_resp_u8(rs, 0x00);
        maple_resp_padded(rs, "Visual Memory", 30);
        maple_resp_padded(rs, "Produced By or Under License From SEGA ENTERPRISES,LTD.", 60);
        maple_resp_u16(rs, 0x007C);
        maple_resp_u16(rs, 0x0082);
        if (all)
            maple_resp_padded(rs, "Version 1.005,1999/04/15,315-6208-03,SEGA Visual Memory System BIOS", 80);
        return;
    }
    case MAPLE_CMD_RESET:
    case MAPLE_CMD_KILL:
        rs->code = MAPLE_RES_OK;
        return;
    case MAPLE_CMD_GETCOND:
    case MAPLE_CMD_GETMINFO:
    case MAPLE_CMD_BREAD:
    case MAPLE_CMD_BWRITE:
    case MAPLE_CMD_GETLERR:
    case MAPLE_CMD_SETCOND:
        break;
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
    uint32_t fn = maple_req_func(rq);
    if (fn == MAPLE_FN_STORAGE) storage(v, rq, rs);
    else if (fn == MAPLE_FN_LCD) lcd(v, rq, rs);
    else if (fn == MAPLE_FN_CLOCK) clock_fn(v, rq, rs);
    else rs->code = MAPLE_RES_BADFUNC;
}

void vmu_handle(const maple_req *rq, maple_resp *rs) { vmu_handle_unit(0, rq, rs); }

/* ---- save states (savestate.c).  The VMU images stay the files': a state
 * carries a copy of port A's.  Every load pulls the cards of all ports out for
 * MAPLE_CARD_OUT DMAs (maple.c g_card_out), so that the game reads the file's
 * card instead of going on with the directory it had in RAM.  Also when the
 * copy equals the file: a state saved after an earlier load, before the game
 * read the card again, has an old directory and the newest card.
 * ILLBLEED_LOADSTATE_VMU=1 writes port A's copy to the file instead.
 * The count is not in a state: a state saved while a card is out has it out
 * anew when loaded.
 * A bug report's replay plays with cards of its own, not the recording's:
 * never pulled out for being different, only as the recording's was (replay.c
 * card_out). ---- */
#include "savestate.h"

void vmu_state_io(ss_io *io) {
    SS_VAR(io, g_lcd);
    SS_VAR(io, g_clock_offset);
    if (!ss_loading(io)) {
        SS_VAR(io, g_img);
        return;
    }
    uint8_t *img = (uint8_t *)malloc(VMU_IMAGE_SIZE);
    if (!img) { ss_fail(io, "out of memory"); return; }
    ss_bytes(io, img, VMU_IMAGE_SIZE);
    uint32_t out[VMU_UNITS] = {0};
    const int replay = replay_loading();
    const char *e = getenv("ILLBLEED_LOADSTATE_VMU");
    const int restore = e && e[0] == '1';
    if (memcmp(img, g_img, VMU_IMAGE_SIZE) != 0) {
        if (restore) {
            img_lock();
            memcpy(g_img, img, VMU_IMAGE_SIZE);
            img_unlock();
            persist(&g_unit[0], 0, VMU_IMAGE_SIZE);
            fprintf(stderr, "[savestate] VMU image restored from the state (ILLBLEED_LOADSTATE_VMU=1)\n");
        } else {
            fprintf(stderr, "[savestate] note: the VMU file differs from the VMU at save time; kept the "
                            "file (ILLBLEED_LOADSTATE_VMU=1 restores the state's copy)%s\n",
                    replay ? "" : "; the game sees it pulled out and put in again");
        }
    }
    free(img);
    for (int u = restore ? 1 : 0; u < VMU_UNITS; u++)
        if (!replay && vmu_unit_open(u)) out[u] = MAPLE_CARD_OUT;
    for (int u = 0; u < VMU_UNITS; u++) {
        maple_card_out(u, out[u]);   /* always set: a count left from before the load is gone */
        g_unit[u].last_write_vbl = -(1ll << 40);   /* the vblank count is another now: long ago (vmu_cards_busy) */
    }
}
