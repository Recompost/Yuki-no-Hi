/* GD-ROM image reader and BIOS syscall HLE tests (no generated code needed).
 *
 * usage: test_gdrom [disc.gdi] [extracted/files dir]
 * The image defaults to $ILLBLEED_GDI, then the one that goes with the files
 * dir (hle_find_disc: disc_image.txt or a .gdi in the parent of the files dir).
 * Without an image the test reports SKIP and exits 77 (ctest: skipped). */
#include "sh4.h"
#include "sh4rt.h"
#include "discimg.h"
#include "discdata.h"
#include "hostopt.h"
#include "gdasync.h"
#include "game.h"        /* g_sh4rt_game: the names of each game */
#include "gamedesc.h"
#include "bugreport.h"   /* STILLBLEED_GITHUB_REPO */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK(cond, ...) do { \
    if (cond) { g_pass++; } else { g_fail++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

/* call a BIOS vector the way the game's stubs do */
static uint32_t bios(sh4_ctx *c, uint32_t vec, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r7) {
    c->r[4] = r4; c->r[5] = r5; c->r[6] = r6; c->r[7] = r7;
    c->r[0] = 0xDEADBEEFu;
    sh4_hle_syscall(c, vec);
    return c->r[0];
}
#define GD(c, fn, a, b) bios((c), SH4_SYSCALL_GDROM, (a), (b), 0, (fn))

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static void test_sleep_ms(int ms) { Sleep((DWORD)ms); }
static double test_now_ms(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
#define test_setenv(kv) _putenv(kv)
#else
static void test_sleep_ms(int ms) { (void)ms; }
static double test_now_ms(void) { return 0; }
#define test_setenv(kv) putenv(kv)
#endif
static int g_yield;   /* gd_run gives the disc thread real time while a read is busy */

/* queue a command with a 4-word param block at 0x8C200000 and run it */
static int32_t gd_run(sh4_ctx *c, uint32_t cmd, uint32_t p0, uint32_t p1, uint32_t p2, uint32_t p3,
                      uint32_t stat[4]) {
    const uint32_t pb = 0x8C200000u, sb = 0x8C200020u;
    WR32(pb, p0); WR32(pb + 4, p1); WR32(pb + 8, p2); WR32(pb + 12, p3);
    int32_t id = (int32_t)GD(c, 0, cmd, pb);
    if (id == 0) return -100;
    GD(c, 2, 0, 0);
    int32_t st;
    /* DMA reads complete over guest time: advance the clock and run events
     * (and, with the disc thread, give it real time) */
    for (int spin = 0;; spin++) {
        st = (int32_t)GD(c, 1, (uint32_t)id, sb);
        if (st != 1 || spin > 100000) break;
        c->cycles += 250000;
        sh4_poll(c);
        GD(c, 2, 0, 0);
        if (g_yield) test_sleep_ms(1);
    }
    for (int i = 0; i < 4; i++) stat[i] = RD32(sb + 4u * i);
    return st;
}

static uint8_t *load_host_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)n + 1);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (len) *len = (size_t)n;
    return d;
}

/* find name in the ISO root directory (raw API); returns extent sector and size */
static int iso_find_root(const char *name, uint32_t *extent, uint32_t *size) {
    uint8_t pvd[2048], dir[2048];
    if (gdrom_read_sectors(GDROM_HD_START_FAD + 16, 1, pvd, 0) != 0) return -1;
    uint32_t root = le32(pvd + 156 + 2), rsize = le32(pvd + 156 + 10);
    size_t nl = strlen(name);
    for (uint32_t s = 0; s < (rsize + 2047) / 2048; s++) {
        if (gdrom_read_sectors(root + 150 + s, 1, dir, 0) != 0) return -1;
        for (uint32_t o = 0; o < 2048 && dir[o];) {
            uint8_t len = dir[o], fl = dir[o + 32];
            const char *id = (const char *)dir + o + 33;
            if (fl >= nl && memcmp(id, name, nl) == 0 && (fl == nl || id[nl] == ';')) {
                *extent = le32(dir + o + 2);
                *size = le32(dir + o + 10);
                return 0;
            }
            o += len;
        }
    }
    return -1;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static void put_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}
/* hle_find_disc without a real image: one candidate, several that are not
 * the game's disc (refused), and disc_image.txt as UTF-8 (with a BOM) naming
 * a path outside the ANSI code page */
static void test_find_disc(void) {
    char tmp[MAX_PATH], d[MAX_PATH + 64], files[MAX_PATH + 80], boot[MAX_PATH + 100], p[MAX_PATH + 100], out[1024];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(d, sizeof d, "%sstillbleed_find_disc_%lu", tmp, (unsigned long)GetCurrentProcessId());
    snprintf(files, sizeof files, "%s\\files", d);
    snprintf(boot, sizeof boot, "%s\\1ST_READ.BIN", files);
    CreateDirectoryA(d, NULL);
    CreateDirectoryA(files, NULL);
    CHECK(hle_find_disc(boot, out, sizeof out) != 0, "no image: none found");
    {
        char msg[4096];
        hle_disc_missing_message(NULL, msg, sizeof msg);
        CHECK(strstr(msg, "disc_image.txt is missing") && strstr(msg, "--setup") && strstr(msg, d),
              "no image: the message names disc_image.txt, the data folder and setup");
        /* an installed game whose image was moved: disc_image.txt names a path that is gone */
        char t[MAX_PATH + 100], l[MAX_PATH + 200];
        snprintf(t, sizeof t, "%s\\disc_image.txt", d);
        snprintf(l, sizeof l, "D:\\Old place\\Illbleed (USA).gdi\n");
        put_file(t, l);
        CHECK(hle_find_disc(boot, out, sizeof out) != 0, "moved image: not found");
        hle_disc_missing_message(NULL, msg, sizeof msg);
        CHECK(strstr(msg, "D:\\Old place\\Illbleed (USA).gdi") && strstr(msg, "moved or renamed") &&
                  strstr(msg, "STILLBLEED.exe --setup") && strstr(msg, "disc_image.txt so that its first line"),
              "moved image: the message names the old path, says moved or renamed, and both fixes");
        hle_disc_missing_message("E:\\gone.chd", msg, sizeof msg);
        CHECK(strstr(msg, "cannot open") && strstr(msg, "E:\\gone.chd"), "a given image that does not open is named");
        /* review 4 nit: the box's title follows the case (not "not found" for damaged data) */
        CHECK(strstr(hle_disc_missing_title("D:\\game\\data\\illbleed.sbd"), "game data cannot be used") != NULL,
              "title for unusable game data: %s", hle_disc_missing_title("D:\\game\\data\\illbleed.sbd"));
        CHECK(strstr(hle_disc_missing_title("E:\\gone.chd"), "cannot be opened") != NULL, "title for a given image");
        CHECK(strstr(hle_disc_missing_title(NULL), "not found") != NULL, "title for a moved image");
        printf("--- message shown for a moved image ---\n");
        hle_find_disc(boot, out, sizeof out);
        hle_disc_missing_message(NULL, msg, sizeof msg);
        printf("%s\n---\n", msg);
        remove(t);
    }
    {
        /* code review D2-2 N12: the installed game data's name is the running
         * game's (gamedesc.h game_data_name; a descriptor without names keeps
         * STILLBLEED's), found without disc_image.txt.  The D2 names
         * themselves: the game repository's ctest d2_package_names. */
        const sh4rt_game_id was = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        char s1[MAX_PATH + 100], s2[MAX_PATH + 100], n2[128];
        snprintf(n2, sizeof n2, "%s", game_data_name());
        const game_text *t2 = game_text_get();
        CHECK(!strcmp(n2, t2->data_name ? t2->data_name : "illbleed.sbd") && game_stub_exe()[0] && game_setup_exe()[0],
              "D2: the descriptor's names (%s, %s, %s)", n2, game_stub_exe(), game_setup_exe());
        snprintf(s1, sizeof s1, "%s\\illbleed.sbd", d);
        snprintf(s2, sizeof s2, "%s\\%s", d, n2);
        g_sh4rt_game = SH4RT_GAME_ILLBLEED;
        CHECK(!strcmp(game_data_name(), "illbleed.sbd") && !strcmp(game_stub_exe(), "STILLBLEED.exe") &&
                  !strcmp(game_setup_exe(), "stillbleed-setup.exe") && !strcmp(game_update_repo(), STILLBLEED_GITHUB_REPO),
              "Illbleed: STILLBLEED's names (%s, %s, %s)", game_data_name(), game_stub_exe(), game_setup_exe());
        /* STILLBLEED's shared screens keep their own texts (NULL: the built-in ones) */
        CHECK(game_text_get()->calibrate_screen == NULL, "Illbleed: the calibration screen's own line");
        CHECK(game_text_get()->assists_notice == NULL, "Illbleed: the assists notice's own line");
        put_file(s1, "x");
        CHECK(hle_find_disc(boot, out, sizeof out) == 0 && strstr(out, "illbleed.sbd"), "Illbleed: illbleed.sbd (%s)", out);
        remove(s1);
        if (strcmp(n2, "illbleed.sbd")) {
            put_file(s2, "x");
            CHECK(hle_find_disc(boot, out, sizeof out) != 0, "Illbleed: %s is not its game data", n2);
            g_sh4rt_game = SH4RT_GAME_D2;
            CHECK(hle_find_disc(boot, out, sizeof out) == 0 && strstr(out, n2), "D2: %s (%s)", n2, out);
            remove(s2);
        }
        g_sh4rt_game = was;
    }
    snprintf(p, sizeof p, "%s\\b.gdi", d);
    put_file(p, "not a gdi\n");
    CHECK(hle_find_disc(boot, out, sizeof out) == 0 && strstr(out, "b.gdi"), "one image: that one (%s)", out);
    char p2[MAX_PATH + 100];
    snprintf(p2, sizeof p2, "%s\\a.gdi", d);
    put_file(p2, "not a gdi either\n");
    CHECK(hle_find_disc(boot, out, sizeof out) != 0, "two images, neither the game's disc: refused, not the first by name");
    /* disc_image.txt wins, read as UTF-8 (BOM skipped) */
    wchar_t wd[MAX_PATH + 64], wsub[MAX_PATH + 80];
    MultiByteToWideChar(CP_ACP, 0, d, -1, wd, MAX_PATH + 64);
    swprintf(wsub, MAX_PATH + 80, L"%ls\\disc \x0416\x00E9", wd);   /* Cyrillic: outside cp1252 */
    CreateDirectoryW(wsub, NULL);
    char usub[1024];
    WideCharToMultiByte(CP_UTF8, 0, wsub, -1, usub, sizeof usub, NULL, NULL);
    char img[1100], txt[1200], line[1200];
    snprintf(img, sizeof img, "%s\\game.gdi", usub);
    wchar_t wimg[1100];
    MultiByteToWideChar(CP_UTF8, 0, img, -1, wimg, 1100);
    FILE *f = _wfopen(wimg, L"wb");
    if (f) { fputs("x\n", f); fclose(f); }
    snprintf(txt, sizeof txt, "%s\\disc_image.txt", d);
    snprintf(line, sizeof line, "\xEF\xBB\xBF%s\r\n", img);
    put_file(txt, line);
    CHECK(hle_find_disc(boot, out, sizeof out) == 0 && !strcmp(out, img), "disc_image.txt (UTF-8, BOM): %s", out);
    _wremove(wimg);
    RemoveDirectoryW(wsub);
    remove(txt);
    remove(p);
    remove(p2);
    RemoveDirectoryA(files);
    RemoveDirectoryA(d);
}

/* a synthetic one-track image whose IP.BIN says disc n of m of product
 * T99999X (the track file shared by every sheet in its folder) */
static void make_set_image(const char *dir, const char *gdi_name, int n, int m) {
    char p[1200];
    snprintf(p, sizeof p, "%s\\ds_track03.bin", dir);
    FILE *f = fopen(p, "wb");
    uint8_t s[2352];
    for (int k = 0; k < 64 && f; k++) {
        memset(s, 0, sizeof s);
        memset(s + 1, 0xFF, 10);
        s[15] = 1;
        if (k == 0) {
            memcpy(s + 16, "SEGA SEGAKATANA ", 16);
            char dev[17];
            snprintf(dev, sizeof dev, "GD-ROM%d/%d", n, m);
            memcpy(s + 16 + 0x25, dev, strlen(dev));
            memcpy(s + 16 + 0x40, "T99999X   ", 10);
            memcpy(s + 16 + 0x4A, "V1.000", 6);
        }
        fwrite(s, 1, sizeof s, f);
    }
    if (f) fclose(f);
    snprintf(p, sizeof p, "%s\\%s", dir, gdi_name);
    put_file(p, "1\n3 45000 4 2352 ds_track03.bin 0\n");
}

/* code review D2-3 #1: disc_image.txt's "disc<n>=" line (setup, a set read
 * in place) is the image the game opens for disc n, before the folder scan;
 * a line naming no disc n of the set is passed over */
static void test_discset_pref(void) {
    char tmp[MAX_PATH], d[MAX_PATH + 64], files[MAX_PATH + 80], boot[MAX_PATH + 100], d1[MAX_PATH + 100],
        d2[MAX_PATH + 100], txt[MAX_PATH + 100], out[1024], line[3000], g1[1200], a2[1200], z2[1200];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(d, sizeof d, "%sdcrt_discset_pref_%lu", tmp, (unsigned long)GetCurrentProcessId());
    snprintf(files, sizeof files, "%s\\files", d);
    snprintf(boot, sizeof boot, "%s\\1ST_READ.BIN", files);
    snprintf(d1, sizeof d1, "%s\\Disc 1", d);
    snprintf(d2, sizeof d2, "%s\\Disc 2", d);
    snprintf(txt, sizeof txt, "%s\\disc_image.txt", d);
    CreateDirectoryA(d, NULL);
    CreateDirectoryA(files, NULL);
    CreateDirectoryA(d1, NULL);
    CreateDirectoryA(d2, NULL);
    make_set_image(d1, "d1.gdi", 1, 2);
    make_set_image(d2, "a scan pick.gdi", 2, 2);
    make_set_image(d2, "z chosen.gdi", 2, 2);
    snprintf(g1, sizeof g1, "%s\\d1.gdi", d1);
    snprintf(a2, sizeof a2, "%s/Disc 2/a scan pick.gdi", d);   /* as discset_build's scan spells it */
    snprintf(z2, sizeof z2, "%s\\z chosen.gdi", d2);
    /* without the line: the scan's first image */
    snprintf(line, sizeof line, "%s\n", g1);
    put_file(txt, line);
    CHECK(hle_find_disc(boot, out, sizeof out) == 0 && !strcmp(out, g1), "set: disc 1 from disc_image.txt (%s)", out);
    hle_init(NULL, out);
    CHECK(hle_disc_count() == 2 && !strcmp(hle_disc_set_image(2), a2), "no disc2= line: the scan's image (%s)",
          hle_disc_set_image(2));
    /* with it: the chosen one */
    snprintf(line, sizeof line, "%s\ndisc2=%s\n", g1, z2);
    put_file(txt, line);
    CHECK(hle_find_disc(boot, out, sizeof out) == 0 && !strcmp(out, g1), "set with disc2=: disc 1 (%s)", out);
    hle_init(NULL, out);
    CHECK(!strcmp(hle_disc_set_image(2), z2), "disc2= line: the chosen image (%s)", hle_disc_set_image(2));
    /* the line applies only to a set started from the image disc_image.txt named */
    {
        char g1fwd[1200];
        snprintf(g1fwd, sizeof g1fwd, "%s/d1.gdi", d1);
        hle_init(NULL, g1fwd);
        CHECK(!strcmp(hle_disc_set_image(2), a2), "another first image: the scan decides (%s)", hle_disc_set_image(2));
    }
    /* a line naming disc 1's image as disc 2: passed over */
    snprintf(line, sizeof line, "%s\ndisc2=%s\n", g1, g1);
    put_file(txt, line);
    hle_find_disc(boot, out, sizeof out);
    hle_init(NULL, out);
    CHECK(!strcmp(hle_disc_set_image(2), a2), "disc2= naming disc 1: the scan's image (%s)", hle_disc_set_image(2));
    gdrom_close();
    char p[1200];
    const char *rm[] = {"Disc 1\\d1.gdi", "Disc 1\\ds_track03.bin", "Disc 2\\a scan pick.gdi", "Disc 2\\z chosen.gdi",
                        "Disc 2\\ds_track03.bin", "disc_image.txt"};
    for (size_t i = 0; i < sizeof rm / sizeof rm[0]; i++) {
        snprintf(p, sizeof p, "%s\\%s", d, rm[i]);
        remove(p);
    }
    RemoveDirectoryA(d1);
    RemoveDirectoryA(d2);
    RemoveDirectoryA(files);
    RemoveDirectoryA(d);
}
#endif

/* review 4 A-1: the window message for a failed read, damage and I/O worded apart */
static void test_read_messages(void) {
    char m[400];
    hle_disc_read_message(DISCIMG_ERR_DAMAGED, "data", m, sizeof m);
    CHECK(strstr(m, "installed game data is damaged") && strstr(m, "--setup") && strstr(m, "disc image"),
          "damaged game data: names setup and the disc image: %s", m);
    hle_disc_read_message(DISCIMG_ERR_DAMAGED, "chd", m, sizeof m);
    CHECK(strstr(m, "disc image is damaged"), "a damaged image: %s", m);
    hle_disc_read_message(DISCIMG_ERR_IO, "data", m, sizeof m);
    CHECK(strstr(m, "could not be read") && strstr(m, "not damage") && !strstr(m, "damaged"),
          "an I/O error is not called damage: %s", m);
    hle_disc_read_message(DISCIMG_ERR_RANGE, "data", m, sizeof m);
    CHECK(m[0] == 0, "a read outside the image shows nothing");
}

/* review 4 A-1 end to end: a DMAREAD of a damaged chunk of installed game
 * data (a synthetic disc, no game data) fails with the damage message in the
 * window; one of a file that went away fails with the I/O message */
static void test_damaged_read(sh4_ctx *c, const char *work) {
    char gdi[1100], trk[1100], sbd[1100], away[1100], err[600] = "";
    snprintf(gdi, sizeof gdi, "%s/r4_synthetic.gdi", work);
    snprintf(trk, sizeof trk, "%s/r4_track03.bin", work);
    snprintf(sbd, sizeof sbd, "%s/r4_synthetic.sbd", work);
    snprintf(away, sizeof away, "%s/r4_synthetic_away.sbd", work);
    FILE *f = fopen(trk, "wb");
    uint8_t s[2352];
    for (uint32_t k = 0; k < 64; k++) {
        memset(s, 0, sizeof s);
        memset(s + 1, 0xFF, 10);
        s[15] = 1;
        for (int i = 16; i < 2352; i++) s[i] = (uint8_t)(k * 3 + i);
        fwrite(s, 1, sizeof s, f);
    }
    fclose(f);
    f = fopen(gdi, "wb");
    fprintf(f, "1\n3 45000 4 2352 r4_track03.bin 0\n");
    fclose(f);
    discimg *src = discimg_open(gdi, err, sizeof err);
    CHECK(src && discdata_write(src, sbd, NULL, NULL, NULL, err, sizeof err) == 0, "synthetic game data: %s", err);
    discimg_close(src);
    discdata_header h;
    CHECK(discdata_read_header(sbd, &h, NULL, err, sizeof err) == 0, "synthetic header: %s", err);
    FILE *d = fopen(sbd, "r+b");
    if (d) {   /* a byte of sector 40 (chunk 2) */
        fseek(d, (long)(h.data_offset + 40u * DISCDATA_SECTOR + 500u), SEEK_SET);
        int ch = fgetc(d);
        fseek(d, (long)(h.data_offset + 40u * DISCDATA_SECTOR + 500u), SEEK_SET);
        fputc(ch ^ 0x33, d);
        fclose(d);
    }
    uint32_t st[4];
    CHECK(gdrom_open(sbd) == 0, "the synthetic game data opens");
    CHECK(gd_run(c, 17, 45150 + 40, 1, 0x0C300000u, 0, st) == -1, "a DMAREAD of the damaged chunk fails");
    CHECK(gdrom_read_error() == DISCIMG_ERR_DAMAGED && strstr(hle_disc_last_message(), "damaged") &&
              strstr(hle_disc_last_message(), "--setup"),
          "the window says the game data is damaged: %s", hle_disc_last_message());
    CHECK(gd_run(c, 17, 45150 + 2, 1, 0x0C300000u, 0, st) == 2, "an undamaged chunk still reads");
    /* a read across the damaged chunk, synchronous and on the disc thread
     * (both drive timings): the same sectors before it, then the same failure */
    {
        uint8_t ram0[20 * 2048];
        uint32_t tr0 = 0;
        for (int mode = 0; mode < 4; mode++) {
            int async = mode >= 2;
            test_setenv(async ? "ILLBLEED_DISC_ASYNC=1" : "ILLBLEED_DISC_ASYNC=0");
            g_hostopt.fast_loading = mode & 1;
            hle_init(c, sbd);
            GD(c, 3, 0, 0);
            g_yield = async;
            memset(c->ram + 0x300000, 0xEE, sizeof ram0);
            int32_t r = gd_run(c, 17, 45150 + 28, 20, 0x0C300000u, 0, st);
            if (mode == 0) { memcpy(ram0, c->ram + 0x300000, sizeof ram0); tr0 = st[2]; }
            CHECK(r == -1 && st[0] == 5 && st[2] == 4 * 2048 && st[2] == tr0 &&
                      memcmp(ram0, c->ram + 0x300000, sizeof ram0) == 0,
                  "%s, fast loading %d: a read across the damaged chunk stops at it (state %d, %u bytes)",
                  async ? "disc thread" : "synchronous", mode & 1, r, st[2]);
        }
        g_yield = 0;
        g_hostopt.fast_loading = 0;
        test_setenv("ILLBLEED_DISC_ASYNC=0");
        hle_init(c, sbd);
    }
    /* an I/O error: the file is gone after the open */
    CHECK(gdrom_open(sbd) == 0, "opened again");
    remove(away);
    CHECK(rename(sbd, away) == 0, "the data file went away");
    CHECK(gd_run(c, 17, 45150 + 2, 1, 0x0C300000u, 0, st) == -1 && gdrom_read_error() == DISCIMG_ERR_IO,
          "a read of a file that went away fails as an I/O error");
    CHECK(strstr(hle_disc_last_message(), "could not be read") && !strstr(hle_disc_last_message(), "damaged"),
          "the window says read error, not damage: %s", hle_disc_last_message());
    gdrom_close();
    remove(away);
    remove(sbd);
    remove(gdi);
    remove(trk);
}

/* DMA reads on the disc thread (gdasync.h): the same bytes and failures as
 * the synchronous reads; a slow thread keeps the drive busy (the read
 * completes later in guest time) and never holds up the caller; ReadAbort
 * of a read the thread is still on. */
static void test_async(sh4_ctx *c, const char *gdi, uint32_t ext, uint32_t nsct, const uint8_t *sync_data) {
    uint32_t st[4];
    const uint32_t dst = 0x0C600000u;
    test_setenv("ILLBLEED_DISC_ASYNC=1");
    hle_init(c, gdi);
    GD(c, 3, 0, 0);
    g_yield = 1;
    for (int fast = 0; fast < 2; fast++) {
        g_hostopt.fast_loading = fast;
        memset(c->ram + 0x600000, 0, (size_t)nsct * 2048);
        int32_t r = gd_run(c, 17, ext + 150, nsct, dst, 0, st);
        size_t diff = 0;
        while (diff < (size_t)nsct * 2048 && c->ram[0x600000 + diff] == sync_data[diff]) diff++;
        CHECK(r == 2 && st[2] == nsct * 2048 && diff == (size_t)nsct * 2048,
              "disc thread (fast loading %d): DMAREAD 1ST_READ.BIN = the synchronous read (state %d, %u bytes, "
              "first difference at %zu)", fast, r, st[2], diff);
        CHECK(gd_run(c, 17, 2000000, 1, dst, 0, st) == -1 && st[0] == 5,
              "disc thread (fast loading %d): bad FAD fails the same way (err %u)", fast, st[0]);
    }
    /* a disc thread 300 ms late: the read stays busy past its modelled time
     * while the guest runs, then completes with the right data */
    g_hostopt.fast_loading = 1;
    test_setenv("ILLBLEED_DISC_DELAY_MS=300");
    memset(c->ram + 0x600000, 0, 20 * 2048);
    WR32(0x8C200000u, ext + 150); WR32(0x8C200004u, 20); WR32(0x8C200008u, dst); WR32(0x8C20000Cu, 0);
    double t0 = test_now_ms();
    int32_t id = (int32_t)GD(c, 0, 17, 0x8C200000u);
    GD(c, 2, 0, 0);
    int32_t s = 1;
    double longest = 0;
    for (int i = 0; i < 200 && s == 1; i++) {   /* 50 M cycles: far past fast loading's 24,000 */
        double a = test_now_ms();
        c->cycles += 250000;
        sh4_poll(c);
        GD(c, 2, 0, 0);
        s = (int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u);
        if (test_now_ms() - a > longest) longest = test_now_ms() - a;
    }
    double t_busy = test_now_ms() - t0;
    CHECK(s == 1, "a late disc thread keeps the read busy (state %d after %.1f ms)", s, t_busy);
    CHECK(longest < 20, "the caller never waits for the late thread (longest step %.2f ms)", longest);
    while (s == 1 && test_now_ms() - t0 < 5000) {
        test_sleep_ms(1);
        c->cycles += 250000;
        sh4_poll(c);
        s = (int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u);
    }
    printf("disc thread 300 ms late: busy for %.0f ms of host time, then state %d\n", test_now_ms() - t0, s);
    CHECK(s == 2 && RD32(0x8C200028u) == 20 * 2048 && memcmp(c->ram + 0x600000, sync_data, 20 * 2048) == 0,
          "the late read completes with the right data (state %d)", s);
    /* ReadAbort while the thread still sleeps; the next read is served */
    WR32(0x8C200000u, ext + 150); WR32(0x8C200004u, 4);
    id = (int32_t)GD(c, 0, 17, 0x8C200000u);
    GD(c, 2, 0, 0);
    CHECK(GD(c, 8, (uint32_t)id, 0) == 0 && (int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u) == 2, "ReadAbort of a pending read");
    test_setenv("ILLBLEED_DISC_DELAY_MS=0");
    memset(c->ram + 0x600000, 0, 8 * 2048);
    CHECK(gd_run(c, 17, ext + 150 + 1, 8, dst, 0, st) == 2 && memcmp(c->ram + 0x600000, sync_data + 2048, 8 * 2048) == 0,
          "a read after an abort gets its own sectors");
    g_yield = 0;
    g_hostopt.fast_loading = 0;
    test_setenv("ILLBLEED_DISC_ASYNC=0");
    hle_init(c, gdi);
    GD(c, 3, 0, 0);
}

int main(int argc, char **argv) {
    /* the synchronous path first (as in every deterministic run) */
    test_setenv("ILLBLEED_DISC_ASYNC=0");
    CHECK(gdasync_policy(NULL, 0, 0) == 1 && gdasync_policy(NULL, 1, 0) == 0 && gdasync_policy(NULL, 0, 1) == 0 &&
              gdasync_policy("", 0, 1) == 0 && gdasync_policy("1", 1, 1) == 1 && gdasync_policy("0", 0, 0) == 0,
          "disc thread policy: on with a window, off headless or deterministic, the variable wins");
    test_read_messages();
#ifdef _WIN32
    test_find_disc();
    test_discset_pref();
#endif
    const char *gdi = argc > 1 && argv[1][0] ? argv[1] : getenv("ILLBLEED_GDI");
    const char *files = argc > 2 ? argv[2] : "extracted/files";
    char found[1024], boot[1100];
    snprintf(boot, sizeof boot, "%s/1ST_READ.BIN", files);
    if ((!gdi || !*gdi) && hle_find_disc(boot, found, sizeof found) == 0) gdi = found;
    if (!gdi || !*gdi) { printf("SKIP: no disc image (argument, $ILLBLEED_GDI or next to %s)\n", files); return g_fail ? 1 : 77; }
    FILE *probe = fopen(gdi, "rb");
    if (!probe) { printf("SKIP: no disc image at %s\n", gdi); return g_fail ? 1 : 77; }
    fclose(probe);

    /* ---- 1. image reader ---- */
    CHECK(gdrom_open(gdi) == 0, "gdrom_open(%s)", gdi);
    CHECK(gdrom_track_count() == 3, "track count %d", gdrom_track_count());
    gdrom_track t;
    if (gdrom_track_info(2, &t) == 0) {
        CHECK(t.num == 3 && t.fad == 45150 && t.is_data, "track 3: num %d fad %u data %d", t.num, t.fad, t.is_data);
        printf("track 3: FAD %u, %u sectors\n", t.fad, t.nsect);
    }
    /* track 2: LBA 300 in a .gdi that counts its stored pregap (FAD 450), its
     * INDEX 01 (FAD 600) from the Redump .cue or a .chd made from it */
    uint32_t t2 = 0;
    if (gdrom_track_info(1, &t) == 0) {
        t2 = t.fad;
        CHECK(t.num == 2 && (t.fad == 450 || t.fad == 600) && !t.is_data, "track 2: num %d fad %u", t.num, t.fad);
    }

    uint8_t sec[2352];
    CHECK(gdrom_read_sectors(45150, 1, sec, 0) == 0 && memcmp(sec, "SEGA SEGAKATANA", 15) == 0,
          "IP.BIN header at FAD 45150");
    printf("IP.BIN: %.16s | %.10s | %.16s\n", sec, sec + 0x40, sec + 0x60);
    CHECK(gdrom_read_sectors(45166, 1, sec, 0) == 0 && sec[0] == 1 && memcmp(sec + 1, "CD001", 5) == 0,
          "ISO 9660 PVD at FAD 45166 (LBA 45016)");
    printf("PVD: volume id '%.32s'\n", sec + 40);
    CHECK(gdrom_read_sectors(45166, 1, sec, 1) == 0 && sec[0] == 0 && sec[1] == 0xFF &&
              memcmp(sec + 16 + 1, "CD001", 5) == 0 && sec[15] == 1,
          "raw read: sync + MODE1 header + data");
    CHECK(gdrom_read_sectors(45150 + 504150, 1, sec, 0) != 0, "read past the image fails");
    CHECK(gdrom_read_sectors(t2, 1, sec, 0) != 0, "cooked read of the audio track fails");
    CHECK(gdrom_read_sectors(150, 1, sec, 0) == 0, "track 1 readable");

    uint32_t toc[GDROM_TOC_WORDS];
    CHECK(gdrom_build_toc(1, toc) == 0 && toc[2] == (0x41000000u | 45150) && toc[0] == 0xFFFFFFFFu &&
              toc[99] == 0x41030000u && toc[100] == 0x41030000u,
          "HD TOC: %08X %08X %08X", toc[2], toc[99], toc[100]);
    CHECK(gdrom_build_toc(0, toc) == 0 && toc[0] == (0x41000000u | 150) && toc[1] == (0x01000000u | t2),
          "SD TOC: %08X %08X", toc[0], toc[1]);

    /* ---- 2. BIOS syscalls ---- */
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) { fprintf(stderr, "no memory\n"); return 1; }
    hle_init(c, gdi);
    CHECK(memcmp(c->ram + 0x8000, "SEGA SEGAKATANA", 15) == 0, "IP.BIN loaded at 0x8C008000");

    uint32_t st[4];
    GD(c, 3, 0, 0);                                              /* InitSystem */
    CHECK(gd_run(c, 24, 0, 0, 0, 0, st) == 2, "INIT completes");
    CHECK(GD(c, 4, 0x8C200040u, 0) == 0 && RD32(0x8C200044u) == 0x80 && RD32(0x8C200040u) != 6,
          "GetDrvStat: state %u disc %02X", RD32(0x8C200040u), RD32(0x8C200044u));
    CHECK(gd_run(c, 40, 0x8C200100u, 0, 0, 0, st) == 2 && c->ram[0x200100 + 12] == '1' &&
              c->ram[0x200100 + 14] == '1', "GET_VERS");
    CHECK(gd_run(c, 19, 1, 0x8C201000u, 0, 0, st) == 2 && (RD32(0x8C201000u + 8) & 0xFFFFFF) == 45150,
          "GETTOC2 HD: track 3 word %08X", RD32(0x8C201000u + 8));

    /* DMAREAD of the PVD to a physical address, as gdc_read passes it */
    memset(c->ram + 0x300000, 0, 4096);
    CHECK(gd_run(c, 17, 45166, 1, 0x0C300000u, 0, st) == 2 && st[2] == 2048 &&
              memcmp(c->ram + 0x300001, "CD001", 5) == 0,
          "DMAREAD PVD (trnsed %u)", st[2]);
    /* PIOREAD to a P2 address */
    memset(c->ram + 0x300000, 0, 4096);
    CHECK(gd_run(c, 16, 45150, 2, 0xAC300000u, 0, st) == 2 && st[2] == 4096 &&
              memcmp(c->ram + 0x300000, "SEGA SEGAKATANA", 15) == 0,
          "PIOREAD IP.BIN");
    /* a long DMA read is still busy right after ExecServer, then progresses */
    {
        WR32(0x8C200000u, 45150); WR32(0x8C200004u, 20); WR32(0x8C200008u, 0x0C300000u); WR32(0x8C20000Cu, 0);
        int32_t id = (int32_t)GD(c, 0, 17, 0x8C200000u);
        GD(c, 2, 0, 0);
        int32_t s0 = (int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u);
        uint64_t t0 = c->cycles;
        int32_t s1 = s0;
        while (s1 == 1 && c->cycles - t0 < 100000000u) { c->cycles += 50000; sh4_poll(c); s1 = (int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u); }
        printf("20-sector DMAREAD: busy right after ExecServer (%d), done after %llu cycles\n", s0,
               (unsigned long long)(c->cycles - t0));
        CHECK(s0 == 1 && s1 == 2 && RD32(0x8C200028u) == 20 * 2048, "timed DMAREAD (%d -> %d)", s0, s1);
        CHECK((int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u) == 0, "final state reported once");
    }
    CHECK(c->ram[0x200100 + 27] == 2, "GET_VERS revision byte");
    CHECK(bios(c, SH4_SYSCALL_MISC, 0, 0, 0, 0) == 0x00C0BEBCu, "system init returns the border colour");
    /* out of range read fails with ILLEGAL REQUEST */
    CHECK(gd_run(c, 17, 2000000, 1, 0x0C300000u, 0, st) == -1 && st[0] == 5, "bad FAD fails (err %u)", st[0]);

    /* read 1ST_READ.BIN through DMAREAD and through the stream path */
    uint32_t ext = 0, fsize = 0;
    CHECK(iso_find_root("1ST_READ.BIN", &ext, &fsize) == 0, "1ST_READ.BIN in the root directory");
    printf("1ST_READ.BIN: LBA %u (FAD %u), %u bytes\n", ext, ext + 150, fsize);
    uint32_t nsct = (fsize + 2047) / 2048;
    const uint32_t dst = 0x0C400000u;
    CHECK(gd_run(c, 17, ext + 150, nsct, dst, 0, st) == 2 && st[2] == nsct * 2048, "DMAREAD 1ST_READ.BIN");
    uint8_t *sync_data = (uint8_t *)malloc((size_t)nsct * 2048);   /* for the disc thread's test below */
    if (sync_data) memcpy(sync_data, c->ram + 0x400000, (size_t)nsct * 2048);
    char path[1024];
    snprintf(path, sizeof path, "%s/1ST_READ.BIN", files);
    size_t hlen = 0;
    uint8_t *host = load_host_file(path, &hlen);
    if (host) {
        CHECK(hlen == fsize && memcmp(c->ram + 0x400000, host, fsize) == 0,
              "DMAREAD data matches %s", path);
    } else {
        printf("note: %s not found, skipping byte comparison\n", path);
    }

    /* DMAREAD_STREAM + ReqDmaTrans in two pieces */
    {
        const uint32_t pb = 0x8C200000u;
        WR32(pb, ext + 150); WR32(pb + 4, 4);
        int32_t id = (int32_t)GD(c, 0, 28, pb);
        GD(c, 2, 0, 0);
        CHECK((int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u) == 3, "stream request is streaming");
        memset(c->ram + 0x500000, 0, 8192);
        WR32(0x8C200040u, 0x0C500000u); WR32(0x8C200044u, 4096);
        CHECK(GD(c, 6, (uint32_t)id, 0x8C200040u) == 0, "ReqDmaTrans 4096");
        CHECK(GD(c, 7, (uint32_t)id, 0x8C200048u) == 0 && RD32(0x8C200048u) == 4096, "CheckDmaTrans: 4096 left");
        WR32(0x8C200040u, 0x0C501000u); WR32(0x8C200044u, 8192);
        CHECK(GD(c, 6, (uint32_t)id, 0x8C200040u) == 0xFFFFFFFFu, "oversized ReqDmaTrans refused");
        WR32(0x8C200044u, 4096);
        CHECK(GD(c, 6, (uint32_t)id, 0x8C200040u) == 0, "ReqDmaTrans second 4096");
        CHECK((int32_t)GD(c, 1, (uint32_t)id, 0x8C200020u) == 2 && RD32(0x8C200028u) == 4096,
              "stream complete");
        if (host) CHECK(memcmp(c->ram + 0x500000, host, 8192) == 0, "stream data matches");
    }
    free(host);
    if (sync_data) test_async(c, gdi, ext, nsct, sync_data);   /* the disc thread against the synchronous read */
    free(sync_data);

    /* sector mode get/set */
    WR32(0x8C200000u, 1);
    GD(c, 10, 0x8C200000u, 0);
    CHECK(RD32(0x8C200004u) == 0x2000 && RD32(0x8C20000Cu) == 2048, "ChangeDataType get");

    /* GETSCD Q channel, REQ_STAT */
    CHECK(gd_run(c, 34, 1, 14, 0x8C200200u, 0, st) == 2 && c->ram[0x200203] == 14 &&
              c->ram[0x200204] == 0x41, "GETSCD Q");
    CHECK(gd_run(c, 36, 0x8C200300u, 0x8C200304u, 0x8C200308u, 0x8C20030Cu, st) == 2 &&
              RD32(0x8C200304u) == 3, "REQ_STAT track %u fad %u", RD32(0x8C200304u), RD32(0x8C200308u));

    /* ---- 3. sysinfo / flash / font ---- */
    CHECK(bios(c, SH4_SYSCALL_SYSINFO, 0, 0, 0, 0) == 0, "kbCfgIni");
    uint32_t rec = bios(c, SH4_SYSCALL_SYSINFO, 0, 0, 0, 3);
    CHECK(rec == 0x8C000068u, "kbCfgGetId -> %08X", rec);
    {
        const uint8_t *r = c->ram + 0x68;
        uint8_t sum = 0;
        for (int i = 2; i < 8; i++) sum = (uint8_t)(sum + r[i]);
        CHECK(r[1] == sum && r[0] == (uint8_t)~sum, "ID check bytes");
        CHECK(r[10] == '1' && r[11] == '1' && r[12] == '0', "USA / English / NTSC digits");
        CHECK(r[21] == 1 && r[22] == 0, "language English, stereo (0x8C00007D/7E)");
    }
    CHECK(bios(c, SH4_SYSCALL_FLASHROM, 2, 0x8C200400u, 0, 0) == 0 && RD32(0x8C200400u) == 0x1C000 &&
              RD32(0x8C200404u) == 0x4000, "flash info part 2");
    CHECK(bios(c, SH4_SYSCALL_FLASHROM, 0x1C000, 0x8C200500u, 64, 1) == 0 &&
              memcmp(c->ram + 0x200500, "KATANA_FLASH____", 16) == 0 && c->ram[0x200510] == 2,
          "flash bank 2 header");
    CHECK(bios(c, SH4_SYSCALL_FLASHROM, 0x1C040, 0x8C200500u, 64, 1) == 0 && c->ram[0x200500] == 5 &&
              c->ram[0x200507] == 1, "flash system config packet");
    CHECK(bios(c, SH4_SYSCALL_FLASHROM, 0x10000, 0x8C200500u, 16, 2) == 16, "flash write");
    CHECK(bios(c, SH4_SYSCALL_FLASHROM, 0x10000, 0, 0, 3) == 0, "flash delete");
    c->r[1] = 0;
    CHECK(bios(c, SH4_SYSCALL_ROMFONT, 0, 0, 0, 0) == 0x8C002000u, "ROM font address");

    test_damaged_read(c, ".");

    printf("%s: %d passed, %d failed\n", g_fail ? "FAIL" : "OK", g_pass, g_fail);
    sh4_mem_shutdown(c);
    free(c);
    gdrom_close();
    return g_fail ? 1 : 0;
}
