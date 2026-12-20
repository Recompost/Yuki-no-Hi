/* Disc image reader (discimg.c) against malformed .gdi, .cue and .chd files:
 * every one must be refused cleanly (NULL and a reason), never crash.  The
 * CHD cases include review B2: track metadata with TYPE: followed by 200
 * non-space bytes, which overflowed a 32-byte stack buffer through libchdr's
 * bare-%s format macros.  A well-formed file of each kind is opened too, so a
 * refusal is known to come from the damage.
 *
 * All files are small and synthetic (no game data), written to
 * test_discimg_files\ in the working directory (ctest: the build dir).  The
 * CHD is MAME's v5 format, uncompressed (no codecs, 4-byte map entries), one
 * hunk of 8 frames, laid out as libchdr reads it (cf. tests/discimg/
 * make_test_chd.py for the compressed form). */
#include "discimg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir_(p) _mkdir(p)
#else
#include <sys/stat.h>
#define mkdir_(p) mkdir(p, 0755)
#endif

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define DIR_ "test_discimg_files"

static void put_bytes(const char *name, const void *data, size_t n) {
    char p[512];
    snprintf(p, sizeof p, DIR_ "/%s", name);
    FILE *f = fopen(p, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", p); exit(2); }
    if (n) fwrite(data, 1, n, f);
    fclose(f);
}

static void put_text(const char *name, const char *text) { put_bytes(name, text, strlen(text)); }

/* opens name; 1 if it opened (and is closed again), 0 if refused with a reason */
static int opens(const char *name, int *ntracks) {
    char p[512], err[512];
    snprintf(p, sizeof p, DIR_ "/%s", name);
    memset(err, 'x', sizeof err);
    discimg *d = discimg_open(p, err, sizeof err);
    if (!d) {
        if (!err[0] || !memchr(err, 0, sizeof err)) {
            fprintf(stderr, "  %s: refused without a reason\n", name);
            return -1;
        }
        printf("  refused %-24s %.120s\n", name, err);
        return 0;
    }
    if (ntracks) *ntracks = discimg_track_count(d);
    discimg_close(d);
    return 1;
}

/* ---------------------------------------------------------------- CHD */

#define FRAME 2448u
#define FPH 8u
#define HUNK (FRAME * FPH)

static void be32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}
static void be64(unsigned char *p, uint64_t v) {
    be32(p, (uint32_t)(v >> 32));
    be32(p + 4, (uint32_t)v);
}

/* a v5 CHD: header, the map (one entry), one metadata entry per text in
 * metas (tag each), padding, then the hunk at file offset HUNK */
static void put_chd(const char *name, const char *tag, const char *const *metas, int nmeta) {
    size_t cap = 2 * HUNK;
    unsigned char *b = (unsigned char *)calloc(1, cap);
    if (!b) exit(2);
    memcpy(b, "MComprHD", 8);
    be32(b + 8, 124);
    be32(b + 12, 5);
    /* compression[0..3] = 0: uncompressed */
    be64(b + 32, HUNK);          /* logical bytes: one hunk */
    be64(b + 40, 124);           /* map offset */
    uint64_t meta_off = 128;
    be64(b + 48, nmeta ? meta_off : 0);
    be32(b + 56, HUNK);
    be32(b + 60, FRAME);
    be32(b + 124, 1);            /* map: hunk 0 at 1 * HUNK */
    size_t o = (size_t)meta_off;
    for (int i = 0; i < nmeta; i++) {
        size_t len = strlen(metas[i]) + 1;
        size_t next = i + 1 < nmeta ? o + 16 + len : 0;
        memcpy(b + o, tag, 4);
        be32(b + o + 4, (0x01u << 24) | (uint32_t)len);
        be64(b + o + 8, next);
        memcpy(b + o + 16, metas[i], len);
        o += 16 + len;
    }
    if (o > HUNK) { fprintf(stderr, "metadata too long\n"); exit(2); }
    /* the hunk: 8 MODE1 sectors (sync + header + user bytes), no subcode */
    for (uint32_t fr = 0; fr < FPH; fr++) {
        unsigned char *s = b + HUNK + fr * FRAME;
        memset(s + 1, 0xFF, 10);
        s[15] = 1;
        memset(s + 16, (int)(0x40 + fr), 2048);
    }
    put_bytes(name, b, cap);
    free(b);
}

static void put_chd1(const char *name, const char *tag, const char *meta) {
    const char *m[1] = {meta};
    put_chd(name, tag, m, 1);
}

static char *long_run(char *buf, size_t cap, const char *prefix, int n, const char *suffix) {
    size_t l = (size_t)snprintf(buf, cap, "%s", prefix);
    for (int i = 0; i < n && l + 1 < cap; i++) buf[l++] = 'A';
    buf[l] = 0;
    snprintf(buf + l, cap - l, "%s", suffix);
    return buf;
}

static void test_chd(void) {
    int nt = 0;
    char big[400];
    const char *good = "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0";
    put_chd1("good.chd", "CHGD", good);
    CHECK(opens("good.chd", &nt) == 1 && nt == 1);
    {   /* and its sectors read back */
        discimg *d = discimg_open(DIR_ "/good.chd", NULL, 0);
        unsigned char sec[2048];
        CHECK(d && discimg_read(d, 150 + 3, 1, sec, 0) == 0 && sec[0] == 0x43 && sec[2047] == 0x43);
        discimg_close(d);
    }
    put_chd1("good_cht2.chd", "CHT2", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0");
    CHECK(opens("good_cht2.chd", &nt) == 1 && nt == 1);
    put_chd1("good_chtr.chd", "CHTR", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8");
    CHECK(opens("good_chtr.chd", &nt) == 1 && nt == 1);

    /* B2: an over-long TYPE in each metadata variant, and the other strings */
    put_chd1("b2_type_chgd.chd", "CHGD", long_run(big, sizeof big, "TRACK:1 TYPE:", 200,
             " SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"));
    CHECK(opens("b2_type_chgd.chd", NULL) == 0);
    put_chd1("b2_type_only.chd", "CHGD", long_run(big, sizeof big, "TRACK:1 TYPE:", 200, ""));
    CHECK(opens("b2_type_only.chd", NULL) == 0);
    put_chd1("b2_type_cht2.chd", "CHT2", long_run(big, sizeof big, "TRACK:1 TYPE:", 200,
             " SUBTYPE:NONE FRAMES:8 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"));
    CHECK(opens("b2_type_cht2.chd", NULL) == 0);
    put_chd1("b2_type_chtr.chd", "CHTR", long_run(big, sizeof big, "TRACK:1 TYPE:", 200, " SUBTYPE:NONE FRAMES:8"));
    CHECK(opens("b2_type_chtr.chd", NULL) == 0);
    put_chd1("b2_subtype.chd", "CHGD", long_run(big, sizeof big, "TRACK:1 TYPE:MODE1_RAW SUBTYPE:", 200,
             " FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"));
    CHECK(opens("b2_subtype.chd", NULL) == 0);
    put_chd1("b2_pgtype.chd", "CHGD", long_run(big, sizeof big,
             "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:", 200, " PGSUB:RW POSTGAP:0"));
    CHECK(opens("b2_pgtype.chd", NULL) == 0);
    put_chd1("b2_pgsub.chd", "CHGD", long_run(big, sizeof big,
             "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:", 200, ""));
    CHECK(opens("b2_pgsub.chd", NULL) == 0);
    /* a 32-character type: one more than the buffer holds */
    put_chd1("type32.chd", "CHGD",
             "TRACK:1 TYPE:MODE1_RAWMODE1_RAWMODE1_RAWMODE1 SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0");
    CHECK(opens("type32.chd", NULL) == 0);

    /* nonsense numbers */
    static const char *const bad[][2] = {
        {"neg_pad.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:-4 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"neg_postgap.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:-150"},
        {"neg_pregap.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:-1 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"neg_frames.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:-8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"huge_frames.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:2000000000 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"huge_postgap.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:2000000000"},
        {"track0.chd", "TRACK:0 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"track100.chd", "TRACK:100 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"bad_type.chd", "TRACK:1 TYPE:MODE9 SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0"},
        {"truncated.chd", "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0"},
        {"empty_meta.chd", ""},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        put_chd1(bad[i][0], "CHGD", bad[i][1]);
        int r = opens(bad[i][0], NULL);
        if (r != 0) fprintf(stderr, "  %s: %d\n", bad[i][0], r);
        CHECK(r == 0);
    }
    /* many tracks whose postgaps add up past any disc */
    {
        const char *m[3] = {
            "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:8 PAD:0 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:999999",
            "TRACK:2 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:999999 PAD:0 PREGAP:999999 PGTYPE:MODE1 PGSUB:RW POSTGAP:999999",
            "TRACK:4 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:999999 PAD:0 PREGAP:999999 PGTYPE:MODE1 PGSUB:RW POSTGAP:999999",
        };
        put_chd("sum_overflow.chd", "CHGD", m, 3);
        CHECK(opens("sum_overflow.chd", NULL) == 0);
    }
    /* no track metadata at all, and a file that is only a header */
    put_chd("no_meta.chd", "CHGD", NULL, 0);
    CHECK(opens("no_meta.chd", NULL) == 0);
    {
        unsigned char h[124] = {0};
        memcpy(h, "MComprHD", 8);
        be32(h + 8, 124);
        be32(h + 12, 5);
        put_bytes("header_only.chd", h, sizeof h);
        CHECK(opens("header_only.chd", NULL) == 0);
        put_bytes("signature_only.chd", "MComprHD", 8);
        CHECK(opens("signature_only.chd", NULL) == 0);
        put_bytes("empty.chd", "", 0);
        CHECK(opens("empty.chd", NULL) == 0);
    }
}

/* ---------------------------------------------------------------- GDI / CUE */

static void put_track(const char *name, unsigned sectors, unsigned ssize) {
    size_t n = (size_t)sectors * ssize;
    unsigned char *b = (unsigned char *)calloc(1, n ? n : 1);
    if (!b) exit(2);
    put_bytes(name, b, n);
    free(b);
}

static void test_gdi(void) {
    int nt = 0;
    put_track("t1.bin", 4, 2352);
    put_track("t2.raw", 4, 2352);
    put_text("good.gdi", "2\n1 0 4 2352 t1.bin 0\n2 600 0 2352 \"t2.raw\" 0\n");
    CHECK(opens("good.gdi", &nt) == 1 && nt == 2);

    static const char *const bad[][2] = {
        {"empty.gdi", ""},
        {"zero.gdi", "0\n"},
        {"neg_count.gdi", "-3\n1 0 4 2352 t1.bin 0\n"},
        {"short.gdi", "3\n1 0 4 2352 t1.bin 0\n2 600 0 2352 t2.raw 0\n"},
        {"ssize.gdi", "1\n1 0 4 2000 t1.bin 0\n"},
        {"track0.gdi", "1\n0 0 4 2352 t1.bin 0\n"},
        {"track100.gdi", "1\n100 0 4 2352 t1.bin 0\n"},
        {"neg_lba.gdi", "1\n1 -5 4 2352 t1.bin 0\n"},
        {"missing.gdi", "1\n1 0 4 2352 nothere.bin 0\n"},
        {"noname.gdi", "1\n1 0 4 2352\n"},
        {"unterminated.gdi", "1\n1 0 4 2352 \"t1.bin 0\n"},
        {"garbage.gdi", "1\nhello world\n"},
        {"binary.gdi", "\x01\x02\x03\xff\xfe\n\x80\x81\n"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        put_text(bad[i][0], bad[i][1]);
        int r = opens(bad[i][0], NULL);
        if (r != 0) fprintf(stderr, "  %s: %d\n", bad[i][0], r);
        CHECK(r == 0);
    }
    /* an over-long line and a name longer than every buffer */
    {
        static char t[6000];
        int l = snprintf(t, sizeof t, "1\n1 0 4 2352 ");
        memset(t + l, 'N', 5000);
        snprintf(t + l + 5000, sizeof t - (size_t)l - 5000, " 0\n");
        put_text("longname.gdi", t);
        CHECK(opens("longname.gdi", NULL) == 0);
    }
    /* 120 track lines claimed and given */
    {
        static char t[8000];
        int l = snprintf(t, sizeof t, "120\n");
        for (int i = 1; i <= 120; i++) l += snprintf(t + l, sizeof t - (size_t)l, "%d 0 4 2352 t1.bin 0\n", i);
        put_text("many.gdi", t);
        CHECK(opens("many.gdi", NULL) == 0);
    }
}

static void test_cue(void) {
    int nt = 0;
    put_text("good.cue", "FILE \"t1.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
                         "FILE \"t2.raw\" BINARY\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:00:02\n");
    CHECK(opens("good.cue", &nt) == 1 && nt == 2);

    static const char *const bad[][2] = {
        {"empty.cue", ""},
        {"no_tracks.cue", "FILE \"t1.bin\" BINARY\n"},
        {"track_first.cue", "TRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"index_first.cue", "INDEX 01 00:00:00\nFILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\n"},
        {"no_index1.cue", "FILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 00 00:00:00\n"},
        {"bad_mode.cue", "FILE \"t1.bin\" BINARY\nTRACK 01 MODE7/1234\nINDEX 01 00:00:00\n"},
        {"bad_ftype.cue", "FILE \"t1.bin\" WAVE\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"bad_msf.cue", "FILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:99:00\n"},
        {"bad_msf2.cue", "FILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 junk\n"},
        {"track0.cue", "FILE \"t1.bin\" BINARY\nTRACK 00 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"track100.cue", "FILE \"t1.bin\" BINARY\nTRACK 100 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"missing.cue", "FILE \"nothere.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"pregap_first.cue", "PREGAP 00:02:00\nFILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"sd_past_hd.cue", "FILE \"t1.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\nPOSTGAP 15:00:00\n"
                           "REM HIGH-DENSITY AREA\nFILE \"t2.raw\" BINARY\nTRACK 03 MODE1/2352\nINDEX 01 00:00:00\n"},
        {"binary.cue", "\x01\x02\x03\xff\xfe\n\x80\x81\n"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        put_text(bad[i][0], bad[i][1]);
        int r = opens(bad[i][0], NULL);
        if (r != 0) fprintf(stderr, "  %s: %d\n", bad[i][0], r);
        /* sd_past_hd: an unstored POSTGAP only shifts later tracks inside the
         * same file run; whichever way the reader treats it, it must not crash */
        if (strcmp(bad[i][0], "sd_past_hd.cue")) CHECK(r == 0);
        else CHECK(r == 0 || r == 1);
    }
    /* 120 tracks in one file, and a quoted name longer than every buffer */
    {
        static char t[12000];
        int l = snprintf(t, sizeof t, "FILE \"t1.bin\" BINARY\n");
        for (int i = 1; i <= 120; i++)
            l += snprintf(t + l, sizeof t - (size_t)l, "TRACK %02d MODE1/2352\nINDEX 01 00:00:00\n", i);
        put_text("many.cue", t);
        CHECK(opens("many.cue", NULL) == 0);
        l = snprintf(t, sizeof t, "FILE \"");
        memset(t + l, 'N', 5000);
        snprintf(t + l + 5000, sizeof t - (size_t)l - 5000, "\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n");
        put_text("longname.cue", t);
        CHECK(opens("longname.cue", NULL) == 0);
    }
    /* not a disc image at all */
    put_text("notes.txt", "hello\n");
    CHECK(opens("notes.txt", NULL) == 0);
    CHECK(opens("does_not_exist.gdi", NULL) == 0);
}

int main(void) {
    mkdir_(DIR_);
    test_chd();
    test_gdi();
    test_cue();
    printf("test_discimg: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
