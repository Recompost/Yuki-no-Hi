/* Disc images read in place: .gdi, .cue/.bin, .chd (runtime/include/discimg.h).
 *
 * Layouts (our own reading of the formats; nothing is copied or converted):
 *
 * .gdi   first line: the track count; then one line per track:
 *        <num> <LBA> <type 4 = data, 0 = audio> <sector size> <file> <offset>.
 *        Each track is its own file, starting at its LBA.
 *
 * .cue   FILE "<name>" BINARY, then TRACK nn <MODE1/2352 | MODE1/2048 |
 *        MODE2/2352 | MODE2/2336 | AUDIO> and INDEX nn mm:ss:ff lines (frames
 *        from the start of that file).  Files follow one another on the disc;
 *        a track's address is its INDEX 01 (INDEX 00 starts its pregap, which
 *        is stored in the file).  PREGAP/POSTGAP add unstored frames.  Redump's
 *        Dreamcast sheets mark the GD-ROM areas with
 *        "REM SINGLE-DENSITY AREA" and "REM HIGH-DENSITY AREA": the first file
 *        after the latter starts at LBA 45000.
 *
 * .chd   one track metadata entry per track (GD-ROM 'CHGD', CD 'CHT2' or the
 *        older 'CHTR': TRACK TYPE SUBTYPE FRAMES [PAD] PREGAP PGTYPE PGSUB
 *        POSTGAP).  Every frame is 2448 bytes in the CHD (sector + 96 subcode
 *        bytes) and each track's frames are padded to a multiple of 4.  A
 *        pregap is stored in the track's frames when PGTYPE starts with 'V'.
 *        Audio is big-endian in a CHD and swapped back here.  On a GD-ROM
 *        track 3 starts the high-density area at LBA 45000.  Decompression is
 *        libchdr's (third_party/libchdr, BSD-3).
 */
#include "discimg.h"
#include "discdata.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <libchdr/chd.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define di_fseek64 _fseeki64
#define di_ftell64 _ftelli64
#else
#define di_fseek64 fseeko
#define di_ftell64 ftello
#endif

/* discimg_times (discimg.h): host time of the reads' parts */
static discimg_times g_times;
static int64_t di_ticks(void) {
#ifdef _WIN32
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
#else
    return 0;
#endif
}
void discimg_times_take(discimg_times *out) {
    if (out) *out = g_times;
    memset(&g_times, 0, sizeof g_times);
}

#define CD_FRAME 2448          /* a CHD frame: 2352 sector bytes + 96 subcode */
#define MAX_FILES DISCIMG_MAX_TRACKS

typedef struct {
    discimg_track pub;
    int file;               /* gdi/cue/data: index into files[] */
    uint64_t offset;        /* gdi/cue/data: byte offset of the sector at pub.fad */
    uint32_t stride;        /* gdi/cue/data: bytes from one stored sector to the next (data: 2352) */
    uint64_t first;         /* data: index of the sector at pub.fad in the data region */
    uint32_t chd_frame;     /* chd: CHD frame index of the sector at pub.fad */
    int chd_swap;           /* chd: audio stored big-endian */
} di_track;

typedef struct {
    char *path;
    FILE *f;
    uint64_t pos;           /* current position (skip seeks for sequential reads) */
    int pos_valid;
} di_file;

struct discimg {
    const char *kind;
    di_track tracks[DISCIMG_MAX_TRACKS];
    int ntracks;
    di_file files[MAX_FILES];
    int nfiles;
    /* chd */
    char *chd_path;
    FILE *chd_fp;
    chd_file *chd;
    uint32_t hunkbytes, frames_per_hunk;
    uint8_t *hunk;
    uint32_t hunk_cached;   /* hunk number in hunk[], UINT32_MAX if none */
    /* read staging for file-backed images */
    uint8_t *stage;
    size_t stage_cap;
    /* data (installed game data, discdata.h): per-chunk CRC-32, checked on first read */
    uint32_t *dd_crc;
    uint8_t *dd_ok;
    uint32_t dd_nchunks;
    uint64_t dd_offset, dd_sectors;
    uint8_t *dd_buf;
    int dd_damaged, dd_io_errors;
    int last_error;         /* DISCIMG_ERR_* of the last discimg_read */
};

static void seterr(char *err, size_t cap, const char *fmt, ...) {
    if (!err || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

FILE *discimg_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    int ascii = 1;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p >= 0x80) { ascii = 0; break; }
    if (!ascii) {
        wchar_t wp[1024], wm[8];
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wp, 1024);
        int m = MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8);
        if (n > 0 && m > 0) return _wfopen(wp, wm);
        /* not UTF-8: the ANSI code page (argv on Windows) */
    }
#endif
    return fopen(path, mode);
}

static int64_t file_size(const char *path) {
    FILE *f = discimg_fopen(path, "rb");
    if (!f) return -1;
    di_fseek64(f, 0, SEEK_END);
    int64_t n = di_ftell64(f);
    fclose(f);
    return n;
}

/* dir of path (with a trailing separator), or "" */
static void dir_of(const char *path, char *dir, size_t cap) {
    snprintf(dir, cap, "%s", path);
    char *slash = NULL;
    for (char *q = dir; *q; q++)
        if (*q == '/' || *q == '\\') slash = q;
    if (slash) slash[1] = 0;
    else dir[0] = 0;
}

static int add_file(discimg *d, const char *dir, const char *name) {
    for (int i = 0; i < d->nfiles; i++) {
        const char *p = d->files[i].path;
        size_t dl = strlen(dir);
        if (!strncmp(p, dir, dl) && !strcmp(p + dl, name)) return i;
    }
    if (d->nfiles >= MAX_FILES) return -1;
    size_t n = strlen(dir) + strlen(name) + 1;
    char *p = (char *)malloc(n);
    if (!p) return -1;
    snprintf(p, n, "%s%s", dir, name);
    d->files[d->nfiles].path = p;
    return d->nfiles++;
}

void discimg_close(discimg *d) {
    if (!d) return;
    for (int i = 0; i < d->nfiles; i++) {
        if (d->files[i].f) fclose(d->files[i].f);
        free(d->files[i].path);
    }
    if (d->chd) chd_close(d->chd);
    if (d->chd_fp) fclose(d->chd_fp);
    free(d->chd_path);
    free(d->hunk);
    free(d->stage);
    free(d->dd_crc);
    free(d->dd_ok);
    free(d->dd_buf);
    free(d);
}

const char *discimg_kind(const discimg *d) { return d ? d->kind : ""; }
int discimg_track_count(const discimg *d) { return d ? d->ntracks : 0; }
const discimg_track *discimg_track_at(const discimg *d, int idx) {
    return d && idx >= 0 && idx < d->ntracks ? &d->tracks[idx].pub : NULL;
}

int discimg_file_count(const discimg *d) { return !d ? 0 : d->chd_path ? 1 : d->nfiles; }
const char *discimg_file_path(const discimg *d, int i) {
    if (!d || i < 0 || i >= discimg_file_count(d)) return NULL;
    return d->chd_path ? d->chd_path : d->files[i].path;
}

int discimg_track_index(const discimg *d, uint32_t fad) {
    int best = -1;
    for (int i = 0; i < d->ntracks; i++) {
        const discimg_track *t = &d->tracks[i].pub;
        if (t->fad <= fad && fad < t->fad + t->nsect) best = i;
    }
    return best;
}

/* ---------------------------------------------------------------- .gdi */

static int gdi_line(discimg *d, const char *line, const char *dir, char *err, size_t cap) {
    long num, lba, type, ssize, off = 0;
    char name[1024];
    const char *p = line;
    char *end;
    num = strtol(p, &end, 10); if (end == p) return -1; p = end;
    lba = strtol(p, &end, 10); if (end == p) return -1; p = end;
    type = strtol(p, &end, 10); if (end == p) return -1; p = end;
    ssize = strtol(p, &end, 10); if (end == p) return -1; p = end;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && n + 1 < sizeof name) name[n++] = *p++;
        if (*p != '"') return -1;
        p++;
    } else {
        while (*p && !isspace((unsigned char)*p) && n + 1 < sizeof name) name[n++] = *p++;
    }
    name[n] = 0;
    if (n == 0) return -1;
    off = strtol(p, &end, 10);
    if (end == p) off = 0;
    if (ssize != 2352 && ssize != 2336 && ssize != 2048) return -1;
    if (num < 1 || num > 99 || lba < 0) return -1;

    int fi = add_file(d, dir, name);
    if (fi < 0) return -1;
    int64_t len = file_size(d->files[fi].path);
    if (len < 0) {
        seterr(err, cap, "cannot open track %ld file %s", num, d->files[fi].path);
        return -2;
    }
    di_track *t = &d->tracks[d->ntracks];
    t->pub.num = (int)num;
    t->pub.fad = (uint32_t)lba + 150u;
    t->pub.is_data = type == 4;
    t->pub.sector_size = (int)ssize;
    t->pub.nsect = len > off ? (uint32_t)((uint64_t)(len - off) / (uint64_t)ssize) : 0;
    t->file = fi;
    t->offset = (uint64_t)off;
    t->stride = (uint32_t)ssize;
    return 0;
}

static int open_gdi(discimg *d, const char *path, char *err, size_t cap) {
    FILE *f = discimg_fopen(path, "rb");
    if (!f) { seterr(err, cap, "cannot open %s", path); return -1; }
    char dir[1024];
    dir_of(path, dir, sizeof dir);
    char line[1200];
    int expected = -1;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        size_t l = strlen(s);
        while (l && isspace((unsigned char)s[l - 1])) s[--l] = 0;
        if (!*s) continue;
        if (expected < 0) { expected = atoi(s); continue; }
        if (d->ntracks >= DISCIMG_MAX_TRACKS || d->ntracks >= expected) break;
        int r = gdi_line(d, s, dir, err, cap);
        if (r != 0) {
            if (r == -1) seterr(err, cap, "bad track line in %s: %s", path, s);
            fclose(f);
            return -1;
        }
        d->ntracks++;
    }
    fclose(f);
    if (expected <= 0 || d->ntracks != expected) {
        seterr(err, cap, "%s: expected %d tracks, found %d", path, expected, d->ntracks);
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- .cue */

static int parse_msf(const char *s, uint32_t *frames) {
    unsigned m, sec, fr;
    if (sscanf(s, "%u:%u:%u", &m, &sec, &fr) != 3 || sec >= 60 || fr >= 75) return -1;
    *frames = (m * 60u + sec) * 75u + fr;
    return 0;
}

/* next token (quoted or not) of s into out; returns the rest or NULL */
static const char *cue_token(const char *s, char *out, size_t cap) {
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return NULL;
    size_t n = 0;
    if (*s == '"') {
        s++;
        while (*s && *s != '"') { if (n + 1 < cap) out[n++] = *s; s++; }
        if (*s == '"') s++;
    } else {
        while (*s && *s != ' ' && *s != '\t') { if (n + 1 < cap) out[n++] = *s; s++; }
    }
    out[n] = 0;
    return s;
}

typedef struct {
    int num, is_data, ssize, skip_user;
    int file;
    uint32_t idx0, idx1;    /* frames from the file's start; idx0 = UINT32_MAX if absent */
    uint32_t pregap, postgap;   /* unstored frames */
    int hd;                 /* first track after REM HIGH-DENSITY AREA */
} cue_trk;

static int open_cue(discimg *d, const char *path, char *err, size_t cap) {
    FILE *f = discimg_fopen(path, "rb");
    if (!f) { seterr(err, cap, "cannot open %s", path); return -1; }
    char dir[1024];
    dir_of(path, dir, sizeof dir);
    cue_trk tr[DISCIMG_MAX_TRACKS];
    int nt = 0, cur_file = -1, hd_pending = 0, lineno = 0;
    char line[1200], tok[1024], arg[1024];
    while (fgets(line, sizeof line, f)) {
        lineno++;
        const char *s = line;
        if (lineno == 1 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        s = cue_token(s, tok, sizeof tok);
        if (!s) continue;
        for (char *q = tok; *q; q++) *q = (char)toupper((unsigned char)*q);
        if (!strcmp(tok, "REM")) {
            if (strstr(s, "HIGH-DENSITY AREA")) hd_pending = 1;
        } else if (!strcmp(tok, "FILE")) {
            s = cue_token(s, arg, sizeof arg);
            if (!s) goto bad;
            cur_file = add_file(d, dir, arg);
            if (cur_file < 0) goto bad;
            char ftype[32] = "";
            cue_token(s, ftype, sizeof ftype);
            for (char *q = ftype; *q; q++) *q = (char)toupper((unsigned char)*q);
            if (ftype[0] && strcmp(ftype, "BINARY") && strcmp(ftype, "MOTOROLA")) {
                seterr(err, cap, "%s: unsupported file type %s (BINARY only)", path, ftype);
                fclose(f);
                return -1;
            }
        } else if (!strcmp(tok, "TRACK")) {
            if (cur_file < 0 || nt >= DISCIMG_MAX_TRACKS) goto bad;
            s = cue_token(s, arg, sizeof arg);
            if (!s) goto bad;
            int num = atoi(arg);
            char mode[32] = "";
            cue_token(s, mode, sizeof mode);
            for (char *q = mode; *q; q++) *q = (char)toupper((unsigned char)*q);
            cue_trk *t = &tr[nt];
            memset(t, 0, sizeof *t);
            t->num = num;
            t->file = cur_file;
            t->idx0 = UINT32_MAX;
            t->idx1 = UINT32_MAX;
            t->hd = hd_pending;
            hd_pending = 0;
            if (!strcmp(mode, "AUDIO")) { t->ssize = 2352; t->is_data = 0; }
            else if (!strcmp(mode, "MODE1/2352")) { t->ssize = 2352; t->is_data = 1; }
            else if (!strcmp(mode, "MODE1/2048")) { t->ssize = 2048; t->is_data = 1; }
            else if (!strcmp(mode, "MODE2/2336")) { t->ssize = 2336; t->is_data = 1; }
            else if (!strcmp(mode, "MODE2/2352")) { t->ssize = 2352; t->is_data = 1; }
            else {
                seterr(err, cap, "%s: unsupported track mode %s", path, mode);
                fclose(f);
                return -1;
            }
            if (num < 1 || num > 99) goto bad;
            nt++;
        } else if (!strcmp(tok, "INDEX")) {
            if (!nt) goto bad;
            s = cue_token(s, arg, sizeof arg);
            if (!s) goto bad;
            int idx = atoi(arg);
            uint32_t fr;
            if (!cue_token(s, arg, sizeof arg) || parse_msf(arg, &fr)) goto bad;
            if (idx == 0) tr[nt - 1].idx0 = fr;
            else if (idx == 1) tr[nt - 1].idx1 = fr;
        } else if (!strcmp(tok, "PREGAP") || !strcmp(tok, "POSTGAP")) {
            if (!nt) goto bad;
            uint32_t fr;
            if (!cue_token(s, arg, sizeof arg) || parse_msf(arg, &fr)) goto bad;
            if (tok[1] == 'R') tr[nt - 1].pregap = fr;
            else tr[nt - 1].postgap = fr;
        }
        /* CATALOG, FLAGS, ISRC, PERFORMER, TITLE, SONGWRITER, CDTEXTFILE: ignored */
    }
    fclose(f);
    if (!nt) { seterr(err, cap, "%s: no tracks", path); return -1; }

    /* lay the files out on the disc */
    uint32_t lba = 0;       /* disc position of the current file's first frame */
    uint32_t shift = 0;     /* unstored frames (PREGAP/POSTGAP) so far */
    for (int i = 0; i < nt; i++) {
        cue_trk *t = &tr[i];
        if (t->idx1 == UINT32_MAX) {
            seterr(err, cap, "%s: track %d has no INDEX 01", path, t->num);
            return -1;
        }
        int first_in_file = i == 0 || tr[i - 1].file != t->file;
        if (first_in_file) {
            if (i > 0) {
                /* the previous file's length decides where this one starts */
                int64_t len = file_size(d->files[tr[i - 1].file].path);
                lba += (uint32_t)((uint64_t)len / (uint64_t)tr[i - 1].ssize);
            }
            shift = 0;
            if (t->hd) {
                if (lba > DISCIMG_HD_START_LBA) {
                    seterr(err, cap, "%s: the single-density area runs past LBA 45000", path);
                    return -1;
                }
                lba = DISCIMG_HD_START_LBA;
            }
        }
        if (file_size(d->files[t->file].path) < 0) {
            seterr(err, cap, "cannot open track %d file %s", t->num, d->files[t->file].path);
            return -1;
        }
        shift += t->pregap;
        /* sectors of this track: up to the next track's start in the same file,
         * else the end of the file */
        uint64_t flen = (uint64_t)file_size(d->files[t->file].path);
        uint32_t file_frames = (uint32_t)(flen / (uint64_t)t->ssize);
        uint32_t end = file_frames;
        if (i + 1 < nt && tr[i + 1].file == t->file) {
            end = tr[i + 1].idx0 != UINT32_MAX ? tr[i + 1].idx0 : tr[i + 1].idx1;
            if (tr[i + 1].ssize != t->ssize) {
                seterr(err, cap, "%s: tracks %d and %d share a file with different sector sizes", path,
                       t->num, tr[i + 1].num);
                return -1;
            }
        }
        di_track *o = &d->tracks[d->ntracks++];
        o->pub.num = t->num;
        o->pub.fad = lba + shift + t->idx1 + 150u;
        o->pub.nsect = end > t->idx1 ? end - t->idx1 : 0;
        o->pub.is_data = t->is_data;
        o->pub.sector_size = t->ssize;
        o->file = t->file;
        o->offset = (uint64_t)t->idx1 * (uint64_t)t->ssize;
        o->stride = (uint32_t)t->ssize;
        shift += t->postgap;
        /* unstored gaps move every later file too */
        if (i + 1 < nt && tr[i + 1].file != t->file) lba += shift;
    }
    return 0;
bad:
    fclose(f);
    seterr(err, cap, "%s: cannot read line %d: %s", path, lineno, line);
    return -1;
}

/* ---------------------------------------------------------------- .chd */

static int open_chd(discimg *d, const char *path, char *err, size_t cap) {
    d->chd_path = dup_str(path);
    d->chd_fp = discimg_fopen(path, "rb");
    if (!d->chd_fp) { seterr(err, cap, "cannot open %s", path); return -1; }
    chd_error e = chd_open_file(d->chd_fp, CHD_OPEN_READ, NULL, &d->chd);
    if (e != CHDERR_NONE) {
        d->chd = NULL;
        seterr(err, cap, "%s: not a readable CHD (%s)", path, chd_error_string(e));
        return -1;
    }
    const chd_header *h = chd_get_header(d->chd);
    d->hunkbytes = h->hunkbytes;
    if (h->hunkbytes == 0 || h->hunkbytes % CD_FRAME) {
        seterr(err, cap, "%s: not a CD/GD-ROM CHD (hunk size %u)", path, h->hunkbytes);
        return -1;
    }
    d->frames_per_hunk = h->hunkbytes / CD_FRAME;
    d->hunk = (uint8_t *)malloc(h->hunkbytes);
    if (!d->hunk) return -1;
    d->hunk_cached = UINT32_MAX;

    static const uint32_t tags[3] = {GDROM_TRACK_METADATA_TAG, CDROM_TRACK_METADATA2_TAG, CDROM_TRACK_METADATA_TAG};
    int gd = 0;
    for (int ti = 0; ti < 3 && d->ntracks == 0; ti++) {
        uint32_t chdofs = 0, lba = 0;
        for (uint32_t idx = 0; idx < DISCIMG_MAX_TRACKS; idx++) {
            char meta[256];
            uint32_t rlen = 0, rtag = 0;
            uint8_t rflags = 0;
            if (chd_get_metadata(d->chd, tags[ti], idx, meta, sizeof meta - 1, &rlen, &rtag, &rflags) != CHDERR_NONE)
                break;
            meta[rlen < sizeof meta ? rlen : sizeof meta - 1] = 0;
            int num = 0, frames = 0, pad = 0, pregap = 0, postgap = 0;
            char type[32] = "", sub[32] = "", pgtype[32] = "", pgsub[32] = "";
            int ok;
            /* libchdr's *_METADATA_FORMAT macros (chd.h) use bare %s; the metadata
             * comes from the file, so the same layouts are spelled out here with
             * widths that fit the buffers above (review B2). */
            if (ti == 0)
                ok = sscanf(meta,
                            "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PAD:%d PREGAP:%d PGTYPE:%31s "
                            "PGSUB:%31s POSTGAP:%d",
                            &num, type, sub, &frames, &pad, &pregap, pgtype, pgsub, &postgap) == 9;
            else if (ti == 1)
                ok = sscanf(meta,
                            "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s "
                            "POSTGAP:%d",
                            &num, type, sub, &frames, &pregap, pgtype, pgsub, &postgap) == 8;
            else
                ok = sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d", &num, type, sub, &frames) == 4;
            /* a whole GD-ROM is under 550000 frames; anything past this cap (or
             * negative) is a damaged or hostile file and would wrap the LBA sums */
            const int cap_frames = 1000000;
            if (!ok || num < 1 || num > 99 || frames < 0 || frames > cap_frames || pad < 0 || pad > cap_frames ||
                pregap < 0 || pregap > cap_frames || postgap < 0 || postgap > cap_frames ||
                lba > (uint32_t)(4 * cap_frames)) {
                seterr(err, cap, "%s: bad track metadata: %s", path, meta);
                d->ntracks = 0;
                return -1;
            }
            if (ti == 0) gd = 1;
            int ssize, is_data = 1, swap = 0;
            if (!strcmp(type, "AUDIO")) { ssize = 2352; is_data = 0; swap = 1; }
            else if (!strcmp(type, "MODE1_RAW") || !strcmp(type, "MODE2_RAW")) ssize = 2352;
            else if (!strcmp(type, "MODE1") || !strcmp(type, "MODE2_FORM1")) ssize = 2048;
            else if (!strcmp(type, "MODE2") || !strcmp(type, "MODE2_FORM_MIX")) ssize = 2336;
            else {
                seterr(err, cap, "%s: unsupported track type %s", path, type);
                d->ntracks = 0;
                return -1;
            }
            /* a GD-ROM's high-density area starts with track 3 at LBA 45000 */
            if (gd && num == 3 && lba < DISCIMG_HD_START_LBA) lba = DISCIMG_HD_START_LBA;
            int pg_stored = pgtype[0] == 'V';
            uint32_t stored_pregap = pg_stored ? (uint32_t)pregap : 0;
            if (!pg_stored) lba += (uint32_t)pregap;
            di_track *o = &d->tracks[d->ntracks++];
            o->pub.num = num;
            o->pub.fad = lba + stored_pregap + 150u;
            o->pub.nsect = (uint32_t)frames > stored_pregap ? (uint32_t)frames - stored_pregap : 0;
            o->pub.is_data = is_data;
            o->pub.sector_size = ssize;
            o->chd_frame = chdofs + stored_pregap;
            o->chd_swap = swap;
            lba += (uint32_t)frames + (uint32_t)postgap;
            chdofs += ((uint32_t)frames + 3u) & ~3u;   /* CD_TRACK_PADDING */
        }
    }
    if (!d->ntracks) {
        seterr(err, cap, "%s: a CHD without CD or GD-ROM tracks", path);
        return -1;
    }
    return 0;
}

/* 0, else DISCIMG_ERR_IO (the file could not be read) or _DAMAGED (a hunk
 * that does not decompress or fails its checksum) */
static int chd_frame(discimg *d, uint32_t frame, const uint8_t **out) {
    uint32_t hunk = frame / d->frames_per_hunk;
    if (hunk != d->hunk_cached) {
        chd_error e = chd_read(d->chd, hunk, d->hunk);
        if (e != CHDERR_NONE) {
            d->hunk_cached = UINT32_MAX;
            return e == CHDERR_READ_ERROR || e == CHDERR_FILE_NOT_FOUND || e == CHDERR_OUT_OF_MEMORY ||
                           e == CHDERR_INVALID_FILE
                       ? DISCIMG_ERR_IO
                       : DISCIMG_ERR_DAMAGED;
        }
        d->hunk_cached = hunk;
    }
    *out = d->hunk + (size_t)(frame % d->frames_per_hunk) * CD_FRAME;
    return 0;
}

/* ---------------------------------------------------------------- data */

/* the installed game data (discdata.h): one file, every sector stored as 2352 bytes */
static int open_data(discimg *d, const char *path, char *err, size_t cap) {
    discdata_header h;
    if (discdata_read_header(path, &h, &d->dd_crc, err, cap)) return -1;
    int fi = add_file(d, "", path);
    if (fi < 0) return -1;
    d->dd_nchunks = h.nchunks;
    d->dd_offset = h.data_offset;
    d->dd_sectors = h.total_sectors;
    d->dd_ok = (uint8_t *)calloc(h.nchunks ? h.nchunks : 1, 1);
    d->dd_buf = (uint8_t *)malloc((size_t)DISCDATA_CHUNK * DISCDATA_SECTOR);
    if (!d->dd_ok || !d->dd_buf) return -1;
    for (uint32_t i = 0; i < h.ntracks; i++) {
        di_track *o = &d->tracks[d->ntracks++];
        const discdata_track *t = &h.tracks[i];
        o->pub.num = t->num;
        o->pub.fad = t->fad;
        o->pub.nsect = t->nsect;
        o->pub.is_data = t->is_data;
        o->pub.sector_size = t->sector_size;
        o->file = fi;
        o->stride = DISCDATA_SECTOR;
        o->first = t->first;
        o->offset = h.data_offset + t->first * DISCDATA_SECTOR;
    }
    return 0;
}

/* every chunk of sectors [g, g + n) of the data region checked against its
 * CRC-32 once.  0 ok, else DISCIMG_ERR_RANGE, _IO (the file could not be
 * read: busy, disconnected, a failing drive; nothing is known about the
 * bytes) or _DAMAGED (read, and they fail their checksum) */
static int data_check(discimg *d, uint64_t g, uint32_t n) {
    di_file *f = &d->files[0];
    for (uint64_t c = g / DISCDATA_CHUNK; c <= (g + n - 1) / DISCDATA_CHUNK; c++) {
        if (c >= d->dd_nchunks) return DISCIMG_ERR_RANGE;
        if (d->dd_ok[c]) continue;
        if (!f->f) {
            f->f = discimg_fopen(f->path, "rb");
            if (!f->f) {
                if (!d->dd_io_errors++)
                    fprintf(stderr, "[disc] %s cannot be opened for reading (it may have been moved, or its drive is "
                                    "not connected)\n", f->path);
                return DISCIMG_ERR_IO;
            }
        }
        uint64_t first = c * DISCDATA_CHUNK;
        uint64_t m = d->dd_sectors - first < DISCDATA_CHUNK ? d->dd_sectors - first : DISCDATA_CHUNK;
        size_t bytes = (size_t)m * DISCDATA_SECTOR;
        f->pos_valid = 0;
        int64_t t0 = di_ticks();
        int io_ok = di_fseek64(f->f, (int64_t)(d->dd_offset + first * DISCDATA_SECTOR), SEEK_SET) == 0 &&
                    fread(d->dd_buf, 1, bytes, f->f) == bytes;
        int64_t t1 = di_ticks();
        int crc_ok = io_ok && discdata_crc32(0, d->dd_buf, bytes) == d->dd_crc[c];
        g_times.check_io += t1 - t0;
        g_times.check_crc += di_ticks() - t1;
        g_times.chunks++;
        if (!io_ok) {
            /* a read error is not damage: the next read tries again */
            if (!d->dd_io_errors++)
                fprintf(stderr,
                        "[disc] %s could not be read at sectors %llu-%llu (a read error, not a checksum: the drive "
                        "may be busy, disconnected or failing)\n",
                        f->path, (unsigned long long)first, (unsigned long long)(first + m - 1));
            f->pos_valid = 0;
            clearerr(f->f);
            return DISCIMG_ERR_IO;
        }
        if (!crc_ok) {
            if (!d->dd_damaged++)
                fprintf(stderr,
                        "[disc] %s is damaged: sectors %llu-%llu fail their checksum. Run the game's setup again "
                        "with your disc image (its --setup) to repair the game data.\n",
                        f->path, (unsigned long long)first, (unsigned long long)(first + m - 1));
            return DISCIMG_ERR_DAMAGED;
        }
        d->dd_ok[c] = 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- common */

static int ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    if (a < b) return 0;
    for (size_t i = 0; i < b; i++)
        if (tolower((unsigned char)s[a - b + i]) != suf[i]) return 0;
    return 1;
}

discimg *discimg_open(const char *path, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    if (!path || !*path) { seterr(err, errcap, "no disc image given"); return NULL; }
    discimg *d = (discimg *)calloc(1, sizeof *d);
    if (!d) return NULL;
    int is_chd = ends_with(path, ".chd"), is_data = 0;
    if (!is_chd) {
        FILE *f = discimg_fopen(path, "rb");
        if (!f) { seterr(err, errcap, "cannot open %s", path); free(d); return NULL; }
        char magic[8] = {0};
        size_t got = fread(magic, 1, 8, f);
        is_chd = got == 8 && !memcmp(magic, "MComprHD", 8);
        is_data = got == 8 && !memcmp(magic, DISCDATA_MAGIC, 8);
        fclose(f);
    }
    int r;
    if (is_data || ends_with(path, ".sbd")) { d->kind = "data"; r = open_data(d, path, err, errcap); }
    else if (is_chd) { d->kind = "chd"; r = open_chd(d, path, err, errcap); }
    else if (ends_with(path, ".cue")) { d->kind = "cue"; r = open_cue(d, path, err, errcap); }
    else if (ends_with(path, ".gdi")) { d->kind = "gdi"; r = open_gdi(d, path, err, errcap); }
    else {
        seterr(err, errcap, "%s: not a .gdi, .cue or .chd disc image", path);
        r = -1;
    }
    if (r != 0) { discimg_close(d); return NULL; }
    return d;
}

/* user data offset inside a stored sector (cooked reads) */
static size_t user_skip(const di_track *t, const uint8_t *sec) {
    if (t->pub.sector_size == 2048) return 0;
    if (t->pub.sector_size == 2336) return 8;
    /* 2352: mode byte after the sync + address: 2 = MODE2 (8-byte subheader) */
    return sec[15] == 2 ? 24 : 16;
}

static int read_file_run_(discimg *d, di_track *t, uint32_t first, uint32_t n, uint8_t *buf);
static int read_file_run(discimg *d, di_track *t, uint32_t first, uint32_t n, uint8_t *buf) {
    int64_t t0 = di_ticks();
    int r = read_file_run_(d, t, first, n, buf);
    g_times.read_io += di_ticks() - t0;
    g_times.runs++;
    return r;
}
static int read_file_run_(discimg *d, di_track *t, uint32_t first, uint32_t n, uint8_t *buf) {
    di_file *f = &d->files[t->file];
    if (!f->f) {
        f->f = discimg_fopen(f->path, "rb");
        if (!f->f) return -1;
        f->pos_valid = 0;
    }
    uint64_t pos = t->offset + (uint64_t)first * (uint64_t)t->stride;
    if (!f->pos_valid || f->pos != pos) {
        if (di_fseek64(f->f, (int64_t)pos, SEEK_SET) != 0) { f->pos_valid = 0; return -1; }
    }
    size_t want = (size_t)n * (size_t)t->stride;
    if (fread(buf, 1, want, f->f) != want) { f->pos_valid = 0; return -1; }
    f->pos = pos + want;
    f->pos_valid = 1;
    return 0;
}

static int read_(discimg *d, uint32_t fad, uint32_t count, uint8_t *dst, int raw);
int discimg_read(discimg *d, uint32_t fad, uint32_t count, uint8_t *dst, int raw) {
    if (!d) return -1;
    d->last_error = read_(d, fad, count, dst, raw);
    return d->last_error ? -1 : 0;
}

int discimg_last_error(const discimg *d) { return d ? d->last_error : DISCIMG_ERR_RANGE; }

/* 0, or the DISCIMG_ERR_* of the failure */
static int read_(discimg *d, uint32_t fad, uint32_t count, uint8_t *dst, int raw) {
    while (count) {
        int ti = discimg_track_index(d, fad);
        if (ti < 0) return DISCIMG_ERR_RANGE;
        di_track *t = &d->tracks[ti];
        if (!raw && !t->pub.is_data) return DISCIMG_ERR_RANGE;   /* cooked read of an audio track */
        uint32_t rel = fad - t->pub.fad;
        uint32_t n = t->pub.nsect - rel;
        if (n > count) n = count;
        if (n > 64) n = 64;
        size_t ss = (size_t)t->pub.sector_size;
        if (d->chd) {
            int64_t t0 = di_ticks();   /* hunk decodes and copies: all counted as reads */
            g_times.runs++;
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t *sec;
                int ce = chd_frame(d, t->chd_frame + rel + i, &sec);
                if (ce) return ce;
                if (raw) {
                    if (t->chd_swap) {
                        for (size_t b = 0; b < 2352; b += 2) { dst[b] = sec[b + 1]; dst[b + 1] = sec[b]; }
                    } else {
                        memcpy(dst, sec, ss);
                        if (ss < 2352) memset(dst + ss, 0, 2352 - ss);
                    }
                    dst += 2352;
                } else {
                    memcpy(dst, sec + user_skip(t, sec), 2048);
                    dst += 2048;
                }
            }
            g_times.read_io += di_ticks() - t0;
        } else {
            size_t stride = (size_t)t->stride;
            size_t need = (size_t)n * stride;
            if (need > d->stage_cap) {
                uint8_t *nb = (uint8_t *)realloc(d->stage, need);
                if (!nb) return DISCIMG_ERR_IO;
                d->stage = nb;
                d->stage_cap = need;
            }
            if (d->dd_crc) {
                int ce = data_check(d, t->first + rel, n);
                if (ce) return ce;
            }
            if (read_file_run(d, t, rel, n, d->stage) != 0) return DISCIMG_ERR_IO;
            int64_t t0 = di_ticks();
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t *sec = d->stage + (size_t)i * stride;
                if (raw) {
                    memcpy(dst, sec, ss);
                    if (ss < 2352) memset(dst + ss, 0, 2352 - ss);
                    dst += 2352;
                } else {
                    memcpy(dst, sec + user_skip(t, sec), 2048);
                    dst += 2048;
                }
            }
            g_times.copy += di_ticks() - t0;
        }
        fad += n;
        count -= n;
    }
    return 0;
}
