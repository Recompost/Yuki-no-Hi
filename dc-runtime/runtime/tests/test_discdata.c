/* test_discdata: the installed game data (discdata.h) reads byte for byte
 * what the source image reads.
 *
 *   test_discdata <work dir> [image]
 *
 * 1. A synthetic .gdi (2352-byte data, audio, 2048- and 2336-byte data
 *    tracks): written as game data, every sector read raw and cooked through
 *    both, compared.
 * 2. The player's disc (the image argument, else the first line of
 *    extracted/disc_image.txt; skipped (77) without one): the same for every
 *    sector of every track, from the .gdi and from a .cue beside it.  Reads
 *    outside the tracks fail in both.
 * 3. Damage: a flipped data byte fails that read and the verify, a flipped
 *    header byte and a truncated file fail the open, each with a reason. */
#include "discdata.h"
#include "discimg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <io.h>
#define fseek64 _fseeki64
#else
#define fseek64 fseeko
#endif

static int g_fail, g_pass;
#define CHECK(c, ...)                                         \
    do {                                                      \
        if (c) g_pass++;                                      \
        else { g_fail++; printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)

#define RUNS 128u

/* every sector of a and b compared, raw and (data tracks) cooked; 0 if identical */
static int compare_all(discimg *a, discimg *b, const char *label) {
    int bad = 0;
    CHECK(discimg_track_count(a) == discimg_track_count(b), "%s: track count %d vs %d", label, discimg_track_count(a),
          discimg_track_count(b));
    uint8_t *ba = (uint8_t *)malloc((size_t)RUNS * 2352), *bb = (uint8_t *)malloc((size_t)RUNS * 2352);
    uint64_t sectors = 0;
    for (int i = 0; i < discimg_track_count(a) && i < discimg_track_count(b); i++) {
        const discimg_track *ta = discimg_track_at(a, i), *tb = discimg_track_at(b, i);
        CHECK(ta->num == tb->num && ta->fad == tb->fad && ta->nsect == tb->nsect && ta->is_data == tb->is_data &&
                  ta->sector_size == tb->sector_size,
              "%s: track %d differs (fad %u/%u, nsect %u/%u)", label, i, ta->fad, tb->fad, ta->nsect, tb->nsect);
        for (int raw = 1; raw >= 0; raw--) {
            if (!raw && !ta->is_data) {
                /* a cooked read of audio fails in both */
                CHECK(discimg_read(a, ta->fad, 1, ba, 0) != 0 && discimg_read(b, tb->fad, 1, bb, 0) != 0,
                      "%s: cooked audio read fails in both", label);
                continue;
            }
            size_t ss = raw ? 2352 : 2048;
            for (uint32_t s = 0; s < ta->nsect;) {
                uint32_t n = ta->nsect - s < RUNS ? ta->nsect - s : RUNS;
                int ra = discimg_read(a, ta->fad + s, n, ba, raw), rb = discimg_read(b, ta->fad + s, n, bb, raw);
                if (ra != 0 || rb != 0 || memcmp(ba, bb, n * ss)) {
                    if (bad++ < 5)
                        printf("FAIL  %s: track %d FAD %u+%u (%s): read %d/%d, %s\n", label, ta->num, ta->fad + s, n,
                               raw ? "raw" : "cooked", ra, rb, ra || rb ? "a read failed" : "bytes differ");
                }
                if (raw) sectors += n;
                s += n;
            }
        }
    }
    /* outside the tracks: before the first, between tracks, after the last */
    const discimg_track *last = discimg_track_at(a, discimg_track_count(a) - 1);
    uint32_t probes[3] = {0, last->fad + last->nsect, last->fad + last->nsect + 1000};
    for (int k = 0; k < 3; k++)
        CHECK((discimg_read(a, probes[k], 1, ba, 1) != 0) == (discimg_read(b, probes[k], 1, bb, 1) != 0),
              "%s: a read outside the tracks (FAD %u) behaves the same", label, probes[k]);
    if (discimg_track_count(a) > 1) {
        const discimg_track *t0 = discimg_track_at(a, 0), *t1 = discimg_track_at(a, 1);
        if (t1->fad > t0->fad + t0->nsect)
            CHECK((discimg_read(a, t0->fad + t0->nsect, 1, ba, 1) != 0) ==
                      (discimg_read(b, t0->fad + t0->nsect, 1, bb, 1) != 0),
                  "%s: a read in the gap after track 1 behaves the same", label);
        /* a read that runs over the end of a track into the next one */
        CHECK((discimg_read(a, t0->fad + t0->nsect - 2, 4, ba, 1) != 0) ==
                  (discimg_read(b, t0->fad + t0->nsect - 2, 4, bb, 1) != 0),
              "%s: a read across the end of track 1 behaves the same", label);
    }
    CHECK(bad == 0, "%s: %d run(s) differ", label, bad);
    printf("%s: %llu sectors compared raw (and cooked for data), %s\n", label, (unsigned long long)sectors,
           bad ? "DIFFERENT" : "identical");
    free(ba);
    free(bb);
    return bad;
}

static int write_data(discimg *src, const char *out, char sha[65]) {
    char err[600] = "";
    clock_t t = clock();
    int r = discdata_write(src, out, NULL, NULL, sha, err, sizeof err);
    if (r) printf("discdata_write: %s\n", err);
    printf("wrote %s in %.1f s (sha256 %.16s...)\n", out, (double)(clock() - t) / CLOCKS_PER_SEC, sha);
    return r;
}

static void flip(const char *path, uint64_t off) {
    FILE *f = discimg_fopen(path, "r+b");
    if (!f) return;
    fseek64(f, (int64_t)off, SEEK_SET);
    int c = fgetc(f);
    fseek64(f, (int64_t)off, SEEK_SET);
    fputc(c ^ 0x5A, f);
    fclose(f);
}

static void put_sector(FILE *f, int mode, uint32_t lba, int size) {
    uint8_t s[2352];
    memset(s, 0, sizeof s);
    if (size == 2352 && mode) {
        memset(s + 1, 0xFF, 10);   /* sync */
        s[12] = (uint8_t)lba; s[13] = (uint8_t)(lba >> 8); s[14] = (uint8_t)(lba >> 16);
        s[15] = (uint8_t)mode;
    }
    for (int i = (size == 2352 && mode) ? 16 : 0; i < size; i++) s[i] = (uint8_t)(lba * 7 + i * 13 + mode);
    fwrite(s, 1, (size_t)size, f);
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

/* a copy of src at dst whose header is changed by fn, the header CRC and
 * the CRC table's CRC made consistent again (a crafted file, not damage) */
static void crafted(const char *src, const char *dst, void (*fn)(uint8_t *hdr)) {
    FILE *f = discimg_fopen(src, "rb");
    fseek64(f, 0, SEEK_END);
#ifdef _WIN32
    size_t n = (size_t)_ftelli64(f);
#else
    size_t n = (size_t)ftello(f);
#endif
    fseek64(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc(n);
    size_t got = fread(b, 1, n, f);
    fclose(f);
    if (got != n) { free(b); return; }
    fn(b);
    uint32_t nch = rd32(b + 56);
    wr32(b + 60, discdata_crc32(0, b + 4096, (size_t)nch * 4u));   /* the table's CRC */
    wr32(b + 104, 0);
    wr32(b + 104, discdata_crc32(0, b, 4096));                        /* the header's */
    f = discimg_fopen(dst, "wb");
    fwrite(b, 1, n, f);
    fclose(f);
    free(b);
}
/* review 4 A-4: a chunk size of 1024 with nchunks to match (the table 64
 * times too small for sector / 16 indexing) */
static void big_chunk(uint8_t *h) {
    uint64_t total = (uint64_t)rd32(h + 40) | (uint64_t)rd32(h + 44) << 32;
    wr32(h + 20, 1024);
    wr32(h + 56, (uint32_t)((total + 1023) / 1024));
}
static void no_change(uint8_t *h) { (void)h; }
/* the last track's fad + nsect past 2^32 */
static void wrap_fad(uint8_t *h) {
    uint32_t nt = rd32(h + 16);
    uint8_t *t = h + 128 + (nt - 1) * 32;
    wr32(t + 4, 0xFFFFFFF0u);
}

/* review 4 A-1: why a read failed (discimg_last_error), and A-4's crafted headers */
static void errors_and_header(const char *sbd, const char *work) {
    char err[600] = "", tmp[1100];
    discdata_header h;
    CHECK(discdata_read_header(sbd, &h, NULL, err, sizeof err) == 0, "header: %s", err);
    const discdata_track *t = &h.tracks[0];
    uint8_t buf[2352 * 4];
    discimg *d = discimg_open(sbd, err, sizeof err);
    CHECK(d != NULL, "opens: %s", err);
    if (!d) return;
    CHECK(discimg_read(d, t->fad, 1, buf, 1) == 0 && discimg_last_error(d) == DISCIMG_ERR_NONE, "a good read: no error");
    CHECK(discimg_read(d, 2000000, 1, buf, 1) != 0 && discimg_last_error(d) == DISCIMG_ERR_RANGE,
          "outside the image: RANGE (%d)", discimg_last_error(d));
    discimg_close(d);

    /* damage: a flipped byte in chunk 1 of track 1 */
    uint64_t off = h.data_offset + (t->first + 20) * DISCDATA_SECTOR + 300;
    flip(sbd, off);
    d = discimg_open(sbd, err, sizeof err);
    CHECK(d && discimg_read(d, t->fad + 20, 1, buf, 1) != 0 && discimg_last_error(d) == DISCIMG_ERR_DAMAGED,
          "a damaged chunk: DAMAGED (%d)", d ? discimg_last_error(d) : -1);
    CHECK(d && discimg_read(d, t->fad, 1, buf, 1) == 0, "the chunk before it still reads");
    discimg_close(d);
    flip(sbd, off);

    /* an I/O error: the file is gone after the open (its drive disconnected);
     * worded apart from damage, and the next read tries again */
    d = discimg_open(sbd, err, sizeof err);
    snprintf(tmp, sizeof tmp, "%s/moved-away.sbd", work);
    remove(tmp);
    CHECK(d && rename(sbd, tmp) == 0, "the data file moved away after the open");
    CHECK(d && discimg_read(d, t->fad, 1, buf, 1) != 0 && discimg_last_error(d) == DISCIMG_ERR_IO,
          "an unreadable file: IO, not DAMAGED (%d)", d ? discimg_last_error(d) : -1);
    CHECK(rename(tmp, sbd) == 0, "moved back");
    CHECK(d && discimg_read(d, t->fad, 1, buf, 1) == 0 && discimg_last_error(d) == DISCIMG_ERR_NONE,
          "after an I/O error the next read tries again and succeeds");
    discimg_close(d);

    /* A-4: a crafted header with chunk = 1024 and consistent checksums */
    snprintf(tmp, sizeof tmp, "%s/crafted-chunk.sbd", work);
    crafted(sbd, tmp, big_chunk);
    d = discimg_open(tmp, err, sizeof err);
    CHECK(d == NULL && strstr(err, "does not add up"), "chunk 1024 is refused at the open: %s", err);
    discimg_close(d);
    CHECK(discdata_verify(tmp, NULL, NULL, NULL, err, sizeof err) != 0, "chunk 1024 is refused by the verify: %s", err);
    remove(tmp);
    snprintf(tmp, sizeof tmp, "%s/crafted-wrap.sbd", work);
    crafted(sbd, tmp, wrap_fad);
    d = discimg_open(tmp, err, sizeof err);
    CHECK(d == NULL && strstr(err, "track table"), "a track whose fad + nsect wraps is refused: %s", err);
    discimg_close(d);
    remove(tmp);
    /* control: an unchanged header through the same rewrite still opens */
    snprintf(tmp, sizeof tmp, "%s/crafted-none.sbd", work);
    crafted(sbd, tmp, no_change);
    d = discimg_open(tmp, err, sizeof err);
    CHECK(d != NULL, "control: the rewritten, unchanged header opens: %s", err);
    discimg_close(d);
    remove(tmp);
}

static void synthetic(const char *work) {
    char gdi[1100], t[4][1100], out[1100];
    snprintf(gdi, sizeof gdi, "%s/synthetic.gdi", work);
    const char *names[4] = {"s1.bin", "s2.raw", "s3.iso", "s4.bin"};
    int sizes[4] = {2352, 2352, 2048, 2336}, modes[4] = {1, 0, 1, 2}, counts[4] = {40, 30, 50, 33};
    uint32_t lbas[4] = {0, 300, 45000, 45100};
    FILE *g = fopen(gdi, "wb");
    fprintf(g, "4\n");
    for (int i = 0; i < 4; i++) {
        snprintf(t[i], sizeof t[i], "%s/%s", work, names[i]);
        FILE *f = fopen(t[i], "wb");
        for (int k = 0; k < counts[i]; k++) put_sector(f, modes[i], lbas[i] + (uint32_t)k, sizes[i]);
        if (i == 1) fwrite("xy", 1, 2, f);   /* a partial trailing sector is not a sector */
        fclose(f);
        fprintf(g, "%d %u %d %d %s 0\n", i + 1, lbas[i], modes[i] ? 4 : 0, sizes[i], names[i]);
    }
    fclose(g);
    char err[600] = "";
    discimg *src = discimg_open(gdi, err, sizeof err);
    CHECK(src != NULL, "synthetic gdi opens: %s", err);
    if (!src) return;
    snprintf(out, sizeof out, "%s/synthetic.sbd", work);
    char sha[65];
    CHECK(write_data(src, out, sha) == 0, "synthetic: written");
    {
        FILE *f = discimg_fopen(out, "rb");
        fseek64(f, 0, SEEK_END);
#ifdef _WIN32
        uint64_t got = (uint64_t)_ftelli64(f);
#else
        uint64_t got = (uint64_t)ftello(f);
#endif
        fclose(f);
        CHECK(got == discdata_size_for(src), "synthetic: size %llu == discdata_size_for", (unsigned long long)got);
    }
    discimg *dat = discimg_open(out, err, sizeof err);
    CHECK(dat != NULL && !strcmp(discimg_kind(dat), "data"), "synthetic data opens as kind data: %s", err);
    if (dat) {
        compare_all(src, dat, "synthetic");
        discimg_close(dat);
    }
    CHECK(discdata_verify(out, NULL, NULL, NULL, err, sizeof err) == 0, "synthetic: verifies: %s", err);
    errors_and_header(out, work);
    discimg_close(src);
    remove(out);
    remove(gdi);
    for (int i = 0; i < 4; i++) remove(t[i]);
}

static void real_disc(const char *image, const char *work, int damage) {
    char err[1200] = "";
    discimg *src = discimg_open(image, err, sizeof err);
    CHECK(src != NULL, "%s opens: %s", image, err);
    if (!src) return;
    char out[1100], sha[65], sha2[65];
    snprintf(out, sizeof out, "%s/disc-%s.sbd", work, discimg_kind(src));
    uint64_t want = discdata_size_for(src);
    if (write_data(src, out, sha) != 0) { CHECK(0, "write %s", out); discimg_close(src); return; }
    FILE *f = discimg_fopen(out, "rb");
    fseek64(f, 0, SEEK_END);
#ifdef _WIN32
    uint64_t got = (uint64_t)_ftelli64(f);
#else
    uint64_t got = (uint64_t)ftello(f);
#endif
    fclose(f);
    CHECK(got == want, "size %llu == discdata_size_for %llu", (unsigned long long)got, (unsigned long long)want);
    printf("game data file: %llu bytes\n", (unsigned long long)got);
    clock_t t = clock();
    CHECK(discdata_verify(out, NULL, NULL, sha2, err, sizeof err) == 0 && !strcmp(sha, sha2), "verify: %s", err);
    printf("verify: %.1f s\n", (double)(clock() - t) / CLOCKS_PER_SEC);
    discimg *dat = discimg_open(out, err, sizeof err);
    CHECK(dat != NULL, "data opens: %s", err);
    if (dat) {
        char label[64];
        snprintf(label, sizeof label, "%s vs data", discimg_kind(src));
        compare_all(src, dat, label);
        discimg_close(dat);
    }
    discimg_close(src);
    if (damage) {
        discdata_header h;
        CHECK(discdata_read_header(out, &h, NULL, err, sizeof err) == 0, "header: %s", err);
        /* a byte in the middle of track 3's data */
        uint64_t sector = h.tracks[h.ntracks - 1].first + 1000;
        flip(out, h.data_offset + sector * DISCDATA_SECTOR + 100);
        dat = discimg_open(out, err, sizeof err);
        CHECK(dat != NULL, "a damaged data byte still opens (found when read)");
        if (dat) {
            uint8_t buf[2352 * 4];
            uint32_t fad = h.tracks[h.ntracks - 1].fad + 1000;
            CHECK(discimg_read(dat, fad, 1, buf, 0) != 0, "the damaged sector's read fails");
            CHECK(discimg_read(dat, fad - 200, 1, buf, 0) == 0, "an undamaged chunk still reads");
            discimg_close(dat);
        }
        CHECK(discdata_verify(out, NULL, NULL, NULL, err, sizeof err) != 0 && strstr(err, "damaged"),
              "verify finds the damaged byte: %s", err);
        printf("damaged data: %s\n", err);
        flip(out, h.data_offset + sector * DISCDATA_SECTOR + 100);   /* back */
        flip(out, 200);   /* the track table */
        dat = discimg_open(out, err, sizeof err);
        CHECK(dat == NULL && strstr(err, "damaged"), "a damaged header fails the open: %s", err);
        printf("damaged header: %s\n", err);
        discimg_close(dat);
        flip(out, 200);
        /* truncated (an interrupted copy) */
#ifdef _WIN32
        FILE *tf = discimg_fopen(out, "r+b");
        _chsize_s(_fileno(tf), (long long)(h.data_offset + 1000 * DISCDATA_SECTOR));
        fclose(tf);
        dat = discimg_open(out, err, sizeof err);
        CHECK(dat == NULL && strstr(err, "incomplete"), "a truncated file fails the open: %s", err);
        printf("truncated: %s\n", err);
        discimg_close(dat);
#endif
    }
    remove(out);
}

/* discdata_crc32 (slicing-by-8) against the check value and a byte-at-a-time
 * reference, at every length and alignment up to 64 and in pieces */
static uint32_t crc_ref(uint32_t crc, const uint8_t *b, size_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return ~crc;
}
static void crc_vectors(void) {
    CHECK(discdata_crc32(0, "123456789", 9) == 0xCBF43926u, "CRC-32 check value");
    static uint8_t buf[4096 + 8];
    uint32_t x = 12345;
    for (size_t i = 0; i < sizeof buf; i++) { x = x * 1103515245u + 12345u; buf[i] = (uint8_t)(x >> 16); }
    int bad = 0;
    for (size_t off = 0; off < 8; off++)
        for (size_t n = 0; n <= 64; n++)
            if (discdata_crc32(0, buf + off, n) != crc_ref(0, buf + off, n)) bad++;
    uint32_t pieces = discdata_crc32(discdata_crc32(0, buf + 1, 1000), buf + 1001, 3095);
    CHECK(bad == 0 && pieces == crc_ref(0, buf + 1, 4095) && discdata_crc32(0, buf, 4096) == crc_ref(0, buf, 4096),
          "CRC-32 equals the bytewise reference (%d mismatches)", bad);
}

int main(int argc, char **argv) {
    const char *work = argc > 1 ? argv[1] : ".";
    crc_vectors();
    synthetic(work);
    char image[1100] = "";
    if (argc > 2) snprintf(image, sizeof image, "%s", argv[2]);
    else {
        FILE *f = fopen("extracted/disc_image.txt", "rb");
        if (!f) f = fopen("../extracted/disc_image.txt", "rb");
        if (f) {
            if (fgets(image, sizeof image, f)) {
                char *s = image;
                if (!memcmp(s, "\xEF\xBB\xBF", 3)) memmove(s, s + 3, strlen(s + 3) + 1);
                size_t n = strlen(image);
                while (n && (image[n - 1] == '\n' || image[n - 1] == '\r' || image[n - 1] == ' ')) image[--n] = 0;
            }
            fclose(f);
        }
    }
    FILE *probe = image[0] ? discimg_fopen(image, "rb") : NULL;
    if (!probe) {
        printf("%s: %d passed, %d failed; SKIP the disc comparison: no image (argument or extracted/disc_image.txt)\n",
               g_fail ? "FAIL" : "OK", g_pass, g_fail);
        return g_fail ? 1 : 77;
    }
    fclose(probe);
    real_disc(image, work, 1);
    /* the same disc as .cue/.bin beside the .gdi, if there is one */
    size_t n = strlen(image);
    if (n > 4 && !strcmp(image + n - 4, ".gdi")) {
        char cue[1100];
        snprintf(cue, sizeof cue, "%.*s.cue", (int)(n - 4), image);
        FILE *c = discimg_fopen(cue, "rb");
        if (c) {
            fclose(c);
            real_disc(cue, work, 0);
        } else {
            printf("no .cue beside the .gdi: the .cue path is covered by the synthetic and gdrom tests only\n");
        }
    }
    printf("%s: %d passed, %d failed\n", g_fail ? "FAIL" : "OK", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
