/* The memory-card filesystem helpers (vmufs.h) and the card management's
 * file side (vmucards.h): synthetic card images built here, plus a
 * read-only look at testdata/vmu_after_clear.bin (argv[1], a real save of
 * the game; SKIPped parts when it is missing).  Scratch files go to the
 * working directory (test_vmufs_scratch). */
#include "hostopt.h"
#include "vmucards.h"
#include "vmufs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

void vmu_format(uint8_t *image);   /* maple_vmu.c: the blank card the game gets */
int vmu_open_unit(int unit, const char *path);   /* maple_internal.h */
void vmu_close(void);
int vmu_unit_open(int unit);        /* maple_internal.h */
int vmu_unit_persisted(int unit);

static int g_fail, g_pass;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); if (a_ == b_) g_pass++; else { \
    g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static uint8_t g_img[VMUFS_IMAGE];

static void w16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static unsigned r16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint8_t *fat(uint8_t *img) { return img + 254 * 512; }

/* a data file the way the BIOS lays one out: blocks from the top of the user
 * area down, a free directory entry; bytes (may be NULL) copied in */
static int add_file(uint8_t *img, const char *name, int blocks, const uint8_t *bytes, size_t n) {
    int chain[200], k = 0;
    for (int b = 199; b >= 0 && k < blocks; b--)
        if (r16(fat(img) + b * 2) == VMUFS_FREE) chain[k++] = b;
    if (k < blocks) return -1;
    for (int i = 0; i < blocks; i++) {
        w16(fat(img) + chain[i] * 2, i + 1 < blocks ? (unsigned)chain[i + 1] : VMUFS_LAST);
        memset(img + chain[i] * 512, 0, 512);
        if (bytes && (size_t)i * 512 < n) {
            size_t m = n - (size_t)i * 512;
            memcpy(img + chain[i] * 512, bytes + i * 512, m > 512 ? 512 : m);
        }
    }
    for (int blk = 253; blk >= 241; blk--)
        for (int e = 0; e < 16; e++) {
            uint8_t *d = img + blk * 512 + e * 32;
            if (d[0]) continue;
            memset(d, 0, 32);
            d[0] = VMUFS_T_DATA;
            w16(d + 2, (unsigned)chain[0]);
            memset(d + 4, ' ', 12);
            memcpy(d + 4, name, strlen(name));
            static const uint8_t when[8] = {0x20, 0x26, 0x12, 0x10, 0x20, 0x20, 0x00, 0x03};
            memcpy(d + 0x10, when, 8);
            w16(d + 0x18, (unsigned)blocks);
            return 0;
        }
    return -1;
}

/* Illbleed's save: a VMS header with one icon, then the summary */
static size_t make_ib_save(uint8_t *buf) {
    memset(buf, 0, 7 * 512);
    memcpy(buf, "illbleed save   ", 16);
    memcpy(buf + 16, "ILLBLEED                        ", 32);
    w16(buf + 0x40, 1);
    w16(buf + 0x42, 8);
    uint8_t *s = buf + 0x80 + 512;
    memcpy(s, "ILLBLEED", 8);
    s[8] = 1; s[9] = 0; s[10] = 1;
    s[0x0C] = 1; s[0x0E] = 3;
    uint32_t st[3] = {0x00010001u, 0, 0x00000501u};
    int32_t money[3] = {1733320, 0, -5};
    memcpy(s + 0x10, st, 12);
    memcpy(s + 0x28, money, 12);
    return 7 * 512;
}

static void write_file(const char *path, const void *p, size_t n) {
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(p, 1, n, f);
        fclose(f);
    }
}
static long read_file(const char *path, void *p, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    long n = (long)fread(p, 1, cap, f);
    fclose(f);
    return n;
}
static int count_files(const char *pattern) {
    int n = 0;
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n++; while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    (void)pattern;
#endif
    return n;
}

static int has_file(const uint8_t *img, const char *name) {
    vmufs_file fl[32];
    int n = vmufs_list(img, fl, 32);
    for (int i = 0; i < n; i++)
        if (!strcmp(fl[i].name, name)) return 1;
    return 0;
}

static void test_blank_and_delete(void) {
    char why[160];
    vmu_format(g_img);
    CHECK_EQ(vmufs_check(g_img, why, sizeof why), 0);
    vmufs_file fl[8];
    CHECK_EQ(vmufs_list(g_img, fl, 8), 0);
    CHECK_EQ(vmufs_free_blocks(g_img), 200);
    CHECK_EQ(vmufs_user_blocks(g_img), 200);

    uint8_t a[3 * 512];
    for (int i = 0; i < (int)sizeof a; i++) a[i] = (uint8_t)i;
    CHECK_EQ(add_file(g_img, "FIRST.DAT", 3, a, sizeof a), 0);
    CHECK_EQ(add_file(g_img, "SECOND.DAT", 2, NULL, 0), 0);
    CHECK_EQ(vmufs_check(g_img, why, sizeof why), 0);
    int n = vmufs_list(g_img, fl, 8);
    CHECK_EQ(n, 2);
    CHECK(!strcmp(fl[0].name, "FIRST.DAT") && fl[0].blocks == 3 && fl[0].type == VMUFS_T_DATA);
    CHECK(fl[0].year == 2026 && fl[0].month == 12 && fl[0].day == 10 && fl[0].hour == 20 && fl[0].minute == 20);
    CHECK_EQ(fl[1].first_block, 196);
    CHECK_EQ(vmufs_free_blocks(g_img), 195);
    uint8_t back[3 * 512];
    CHECK_EQ(vmufs_read_file(g_img, &fl[0], back, sizeof back), (long)sizeof back);
    CHECK(!memcmp(back, a, sizeof a));

    CHECK_EQ(vmufs_delete(g_img, "FIRST.DAT", why, sizeof why), 0);
    CHECK_EQ(vmufs_check(g_img, why, sizeof why), 0);   /* re-read: still sound */
    CHECK_EQ(vmufs_free_blocks(g_img), 198);
    CHECK(!has_file(g_img, "FIRST.DAT") && has_file(g_img, "SECOND.DAT"));
    for (int b = 197; b <= 199; b++) CHECK_EQ(r16(fat(g_img) + b * 2), VMUFS_FREE);
    CHECK_EQ(vmufs_delete(g_img, "FIRST.DAT", why, sizeof why), -1);   /* not there any more */
    CHECK(strstr(why, "not on the card") != NULL);
    /* the freed blocks are used again: a new file fits where the old was */
    CHECK_EQ(add_file(g_img, "THIRD.DAT", 4, NULL, 0), 0);
    CHECK_EQ(vmufs_check(g_img, why, sizeof why), 0);
    CHECK_EQ(vmufs_free_blocks(g_img), 194);
}

static void test_broken(void) {
    static uint8_t img[VMUFS_IMAGE], keep[VMUFS_IMAGE];
    char why[160];
    vmu_format(img);
    add_file(img, "A.DAT", 3, NULL, 0);   /* blocks 199, 198, 197 */
    memcpy(keep, img, sizeof img);

    img[255 * 512] = 0;   /* no mark */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);
    CHECK_EQ(vmufs_list(img, NULL, 0), -1);
    CHECK_EQ(vmufs_free_blocks(img), -1);

    memcpy(img, keep, sizeof img);
    w16(fat(img) + 197 * 2, 199);   /* a loop */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);
    static uint8_t before[VMUFS_IMAGE];
    memcpy(before, img, sizeof before);
    CHECK_EQ(vmufs_delete(img, "A.DAT", why, sizeof why), -1);   /* never writes into a broken card */
    CHECK(!memcmp(before, img, sizeof before));

    memcpy(img, keep, sizeof img);
    w16(img + 253 * 512 + 0x18, 2);   /* the size says 2 */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);

    memcpy(img, keep, sizeof img);
    add_file(img, "B.DAT", 1, NULL, 0);   /* block 196 */
    w16(img + 253 * 512 + 32 + 2, 198);   /* B starts inside A's chain: shared */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);

    memcpy(img, keep, sizeof img);
    w16(fat(img) + 250 * 2, VMUFS_FREE);   /* the directory chain broken */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);

    memcpy(img, keep, sizeof img);
    w16(img + 255 * 512 + 0x4A, 300);   /* the directory off the card */
    CHECK_EQ(vmufs_check(img, why, sizeof why), -1);
}

static void test_illbleed_synthetic(void) {
    static uint8_t img[VMUFS_IMAGE];
    uint8_t save[7 * 512];
    vmu_format(img);
    size_t n = make_ib_save(save);
    CHECK_EQ(add_file(img, "ILLBLEED.SAV", 7, save, n), 0);
    add_file(img, "OTHER.SAV", 1, NULL, 0);
    vmufs_file fl[4];
    CHECK_EQ(vmufs_list(img, fl, 4), 2);
    CHECK(!strcmp(fl[0].desc_vm, "illbleed save") && !strcmp(fl[0].desc_dc, "ILLBLEED"));
    vmufs_ib_slot s[3];
    CHECK_EQ(vmufs_illbleed_slots(img, &fl[0], s), 1);
    CHECK(s[0].used && !s[1].used && s[2].used);
    CHECK_EQ(s[0].character, 1);
    CHECK_EQ(s[2].character, 3);
    CHECK_EQ(s[0].stage, 0x00010001u);
    CHECK_EQ(s[0].money, 1733320);
    CHECK_EQ(s[2].money, -5);
    CHECK_EQ(vmufs_illbleed_slots(img, &fl[1], s), 0);   /* another name */
    char b[80];
    CHECK(!strcmp(vmufs_illbleed_area(0x00010001u, b, sizeof b), "the souvenir-photo studio"));
    CHECK(!strcmp(vmufs_illbleed_area(0x00000501u, b, sizeof b), "an attraction (area HM01A)"));
    CHECK(!strcmp(vmufs_illbleed_area(0x00000103u, b, sizeof b), "an attraction (area HC04A)"));
    CHECK(!strcmp(vmufs_illbleed_area(0x00000002u, b, sizeof b), "The Homerun of Death (area HB02A)"));
    /* a broken mark: not decoded (the chain is 199..193; the summary starts
     * after the 0x80-byte header and one 512-byte icon: block 198, 0x80) */
    img[198 * 512 + 0x80] = 'X';
    CHECK_EQ(vmufs_illbleed_slots(img, &fl[0], s), 0);
}

static void test_real_card(const char *path) {
    static uint8_t img[VMUFS_IMAGE], orig[VMUFS_IMAGE];
    long n = path ? read_file(path, img, sizeof img) : -1;
    if (n != (long)VMUFS_IMAGE) {
        printf("test_vmufs: SKIP the real card (%s not found)\n", path ? path : "no path");
        return;
    }
    memcpy(orig, img, sizeof img);
    char why[160];
    CHECK_EQ(vmufs_check(img, why, sizeof why), 0);
    vmufs_file fl[8];
    CHECK_EQ(vmufs_list(img, fl, 8), 1);
    CHECK(!strcmp(fl[0].name, "ILLBLEED.SAV"));
    CHECK_EQ(fl[0].blocks, 7);
    CHECK_EQ(fl[0].type, VMUFS_T_DATA);
    CHECK_EQ(vmufs_free_blocks(img), 193);
    vmufs_ib_slot s[3];
    CHECK_EQ(vmufs_illbleed_slots(img, &fl[0], s), 1);
    CHECK(s[0].used && s[1].used && s[2].used);
    CHECK(s[0].character == 1 && s[1].character == 1 && s[2].character == 1);
    CHECK_EQ(s[0].money, 1733320);
    CHECK_EQ(s[1].money, 391320);
    CHECK_EQ(s[2].money, 3000);   /* a fresh game's money */
    CHECK_EQ(s[0].stage, 0x00010001u);
    CHECK_EQ(s[2].stage, 0x00010000u);
    /* delete on the copy in memory: all blocks free, still sound */
    CHECK_EQ(vmufs_delete(img, "ILLBLEED.SAV", why, sizeof why), 0);
    CHECK_EQ(vmufs_check(img, why, sizeof why), 0);
    CHECK_EQ(vmufs_free_blocks(img), 200);
    CHECK_EQ(vmufs_list(img, fl, 8), 0);
    /* the file itself never changes */
    static uint8_t again[VMUFS_IMAGE];
    CHECK_EQ(read_file(path, again, sizeof again), (long)VMUFS_IMAGE);
    CHECK(!memcmp(again, orig, sizeof orig));
}

static void test_paths(const char *dir) {
    char env[1200], p[1200], want[1200];
    snprintf(env, sizeof env, "ILLBLEED_VMU=%s\\vmu_a1.bin", dir);
    _putenv(env);
    vmucards_card_path(0, p, sizeof p);
    snprintf(want, sizeof want, "%s\\vmu_a1.bin", dir);
    CHECK(!strcmp(p, want));
    vmucards_card_path(1, p, sizeof p);
    snprintf(want, sizeof want, "%s\\vmu_b1.bin", dir);
    CHECK(!strcmp(p, want));
    vmucards_card_path(3, p, sizeof p);
    snprintf(want, sizeof want, "%s\\vmu_d1.bin", dir);
    CHECK(!strcmp(p, want));
    CHECK(!strcmp(vmucards_card_name(2), "C1"));
    _putenv("ILLBLEED_VMU=x\\play\\card.img");
    vmucards_card_path(1, p, sizeof p);
    CHECK(!strcmp(p, "x\\play\\card_b1.img"));
    snprintf(env, sizeof env, "ILLBLEED_VMU=%s\\vmu_a1.bin", dir);
    _putenv(env);
    g_hostopt.vmu_cards = 4;
    CHECK_EQ(vmucards_session_begin(), 4);
    g_hostopt.vmu_cards = 9;   /* clamped */
    CHECK_EQ(vmucards_session_begin(), 4);
    g_hostopt.vmu_cards = 1;
    CHECK_EQ(vmucards_session_begin(), 1);
    CHECK_EQ(vmucards_session_count(), 1);
}

/* the worker: wait until it has nothing left (5 s at most) */
static void settle(void) {
    vmuc_status st;
    for (int i = 0; i < 500; i++) {
#ifdef _WIN32
        Sleep(10);
#endif
        vmucards_status(&st);
        if (!st.working) return;
    }
    fprintf(stderr, "FAIL: the worker did not finish\n");
    g_fail++;
}

static void test_manage(const char *dir) {
    static uint8_t img[VMUFS_IMAGE], back[VMUFS_IMAGE];
    char a1[1200], pat[1200], p[1200];
    snprintf(a1, sizeof a1, "%s\\vmu_a1.bin", dir);
    vmu_format(img);
    uint8_t save[7 * 512];
    add_file(img, "ILLBLEED.SAV", 7, save, make_ib_save(save));
    add_file(img, "KEEP.DAT", 2, NULL, 0);
    write_file(a1, img, sizeof img);

    /* the list (card A1 not plugged in: read from its file) */
    vmucards_scan();
    settle();
    vmuc_status st;
    vmucards_status(&st);
    CHECK(st.scans >= 1);
    CHECK(st.card[0].known && st.card[0].exists && st.card[0].valid && !st.card[0].in_use);
    CHECK_EQ(st.card[0].nfiles, 2);
    CHECK_EQ(st.card[0].free_blocks, 191);
    CHECK(st.card[0].files[0].ib_ok && st.card[0].files[0].ib[0].money == 1733320);
    CHECK(st.card[1].known && !st.card[1].exists);

    /* back up */
    vmucards_backup(0);
    settle();
    snprintf(pat, sizeof pat, "%s\\backups\\A1-*.bin", dir);
    CHECK_EQ(count_files(pat), 1);
    vmucards_status(&st);
    CHECK_EQ(st.card[0].nbackups, 1);
    char msg[320];
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "backed up as A1-"));
    CHECK(!vmucards_take_message(msg, sizeof msg));   /* once */
    char first_backup[64];
    snprintf(first_backup, sizeof first_backup, "%s", st.card[0].backups[0]);

    /* delete: staged, the card untouched until the next start */
    vmucards_stage_delete(0, "ILLBLEED.SAV");
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[0].pending, VMUC_PEND_DELETE);
    CHECK(!strcmp(st.card[0].pending_what, "ILLBLEED.SAV"));
    CHECK_EQ(read_file(a1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    vmucards_stage_delete(0, "NOPE.DAT");   /* not on the card: refused */
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "cannot be deleted"));
    /* cancel, stage again, then "the next start" */
    vmucards_cancel(0);
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[0].pending, VMUC_PEND_NONE);
    CHECK_EQ(vmucards_apply_pending(0, a1), 0);   /* nothing staged: nothing done */
    CHECK_EQ(read_file(a1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    vmucards_stage_delete(0, "ILLBLEED.SAV");
    settle();
    CHECK_EQ(vmucards_apply_pending(0, a1), 0);
    CHECK_EQ(read_file(a1, back, sizeof back), (long)VMUFS_IMAGE);
    char why[160];
    CHECK_EQ(vmufs_check(back, why, sizeof why), 0);
    CHECK(!has_file(back, "ILLBLEED.SAV") && has_file(back, "KEEP.DAT"));
    CHECK_EQ(vmufs_free_blocks(back), 198);
    snprintf(pat, sizeof pat, "%s\\backups\\A1-*-before-delete.bin", dir);
    CHECK_EQ(count_files(pat), 1);
    snprintf(p, sizeof p, "%s\\pending\\A1.delete", dir);
    CHECK(read_file(p, back, 16) < 0);   /* done: no longer staged */

    /* restore the first backup at "the next start" */
    vmucards_stage_restore(0, first_backup);
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[0].pending, VMUC_PEND_RESTORE);
    vmucards_stage_delete(0, "KEEP.DAT");   /* refused while a restore is staged */
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "cancel it first"));
    CHECK_EQ(vmucards_apply_pending(0, a1), 0);
    CHECK_EQ(read_file(a1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    snprintf(pat, sizeof pat, "%s\\backups\\A1-*-before-restore.bin", dir);
    CHECK_EQ(count_files(pat), 1);

    /* a staged restore that is not a card: the card is left as it was */
    static uint8_t junk[VMUFS_IMAGE];
    memset(junk, 0xAB, sizeof junk);
    snprintf(p, sizeof p, "%s\\pending\\A1.restore", dir);
    write_file(p, junk, sizeof junk);
    CHECK_EQ(vmucards_apply_pending(0, a1), -1);
    CHECK_EQ(read_file(a1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    CHECK(read_file(p, back, 16) < 0);   /* dropped, not tried again */
    /* a backup that is not a card is refused when staged */
    snprintf(p, sizeof p, "%s\\backups\\A1-20000101-000000.bin", dir);
    write_file(p, junk, sizeof junk);
    vmucards_stage_restore(0, "A1-20000101-000000.bin");
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "cannot be restored"));
    vmucards_stage_restore(0, "..\\vmu_a1.bin");   /* names only, never a path */
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "is not a memory card image"));
    vmucards_status(&st);
    CHECK_EQ(st.card[0].pending, VMUC_PEND_NONE);
}

/* the first file matching pattern (in dir\sub), its path to out; 0 if none */
static int find_one(const char *dir, const char *sub, const char *pattern, char *out, size_t cap) {
#ifdef _WIN32
    char pat[1200];
    snprintf(pat, sizeof pat, "%s\\%s\\%s", dir, sub, pattern);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    snprintf(out, cap, "%s\\%s\\%s", dir, sub, fd.cFileName);
    FindClose(h);
    return 1;
#else
    (void)dir; (void)sub; (void)pattern; (void)out; (void)cap;
    return 0;
#endif
}

/* review fixes after v0.7.27: changes staged for cards not plugged in this
 * run are done at the next start too; a file that is not a card image is
 * kept, byte for byte, before a restore replaces it, and backed up as it is;
 * several results at start-up make one message, failures first; a card the
 * game has in memory only says so */
static void test_manage_more(const char *dir) {
    static uint8_t img[VMUFS_IMAGE], back[VMUFS_IMAGE], big[VMUFS_IMAGE + 64];
    char b1[1200], c1[1200], d1[1200], p[1200], msg[1300], bk[1200];
    vmucards_card_path(1, b1, sizeof b1);
    vmucards_card_path(2, c1, sizeof c1);
    vmucards_card_path(3, d1, sizeof d1);
    CHECK_EQ(vmucards_session_count(), 1);   /* only A1 plugged in this run */

    /* B1 (not plugged in): a deletion staged from the page */
    vmu_format(img);
    add_file(img, "GONE.DAT", 3, NULL, 0);
    add_file(img, "STAY.DAT", 1, NULL, 0);
    write_file(b1, img, sizeof img);
    vmucards_stage_delete(1, "GONE.DAT");
    settle();
    vmuc_status st;
    vmucards_status(&st);
    CHECK_EQ(st.card[1].pending, VMUC_PEND_DELETE);

    /* C1: a file that is not a card image (1000 bytes) */
    static uint8_t odd[1000];
    for (int i = 0; i < (int)sizeof odd; i++) odd[i] = (uint8_t)(i * 7 + 1);
    write_file(c1, odd, sizeof odd);
    vmucards_scan();
    settle();
    vmucards_status(&st);
    CHECK(st.card[2].exists && !st.card[2].valid && strstr(st.card[2].why, "1000 bytes"));
    CHECK(!st.card[2].mem_only);
    vmucards_backup(2);   /* backed up as it is */
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "backed up as it is"));
    CHECK(find_one(dir, "backups", "C1-*.bin", bk, sizeof bk));
    CHECK_EQ(read_file(bk, big, sizeof big), 1000);
    CHECK(!memcmp(big, odd, sizeof odd));
    remove(bk);
    /* a restore staged over it: the old file is kept first */
    vmu_format(img);
    add_file(img, "BACK.DAT", 2, NULL, 0);
    snprintf(p, sizeof p, "%s\\backups\\C1-20010101-000000.bin", dir);
    write_file(p, img, sizeof img);
    vmucards_stage_restore(2, "C1-20010101-000000.bin");
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[2].pending, VMUC_PEND_RESTORE);

    /* D1: a staged restore that is not a card (fails) */
    vmu_format(img);
    write_file(d1, img, sizeof img);
    static uint8_t junk[VMUFS_IMAGE];
    memset(junk, 0xCD, sizeof junk);
    snprintf(p, sizeof p, "%s\\pending\\D1.restore", dir);
    write_file(p, junk, sizeof junk);

    /* "the next start": all of it, one message, the failure first */
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), -1);
    CHECK(!strncmp(msg, "Memory card D1 was left as it was", 33));
    CHECK(strstr(msg, "Memory card B1: GONE.DAT deleted.") != NULL);
    CHECK(strstr(msg, "Memory card C1 restored from C1-20010101-000000.bin.") != NULL);
    CHECK(strstr(msg, "The cards as they were are in test_vmufs_scratch\\backups.") != NULL);   /* ILLBLEED_VMU's folder */
    CHECK(strstr(msg, "D1") < strstr(msg, "B1:") && strstr(msg, "B1:") < strstr(msg, "C1 restored"));
    CHECK_EQ(read_file(b1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!has_file(back, "GONE.DAT") && has_file(back, "STAY.DAT"));
    snprintf(p, sizeof p, "%s\\backups\\B1-*-before-delete.bin", dir);
    CHECK_EQ(count_files(p), 1);
    CHECK_EQ(read_file(c1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(has_file(back, "BACK.DAT"));
    CHECK(find_one(dir, "backups", "C1-*-before-restore.bin", bk, sizeof bk));
    CHECK_EQ(read_file(bk, big, sizeof big), 1000);   /* the old file, byte for byte */
    CHECK(!memcmp(big, odd, sizeof odd));
    CHECK_EQ(read_file(d1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    CHECK(!find_one(dir, "pending", "B1.*", p, sizeof p));   /* done or dropped: none staged */
    CHECK(!find_one(dir, "pending", "C1.*", p, sizeof p));
    CHECK(!find_one(dir, "pending", "D1.*", p, sizeof p));
    /* nothing staged now: no message */
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), 0);
    CHECK(!msg[0]);
    /* one result alone: its full toast (with the backup's name) */
    vmu_format(img);
    add_file(img, "ONE.DAT", 1, NULL, 0);
    write_file(b1, img, sizeof img);
    vmucards_stage_delete(1, "ONE.DAT");
    settle();
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), 0);
    CHECK(strstr(msg, "Memory card B1: ONE.DAT deleted; the card before it is in backups as B1-") == msg);

    /* a card the game has in memory only: its file the wrong size */
    write_file(c1, odd, sizeof odd);
    g_hostopt.vmu_cards = 4;
    vmucards_session_begin();
    CHECK_EQ(vmu_open_unit(2, c1), 1);   /* "NOT persisted" */
    vmucards_scan();
    settle();
    vmucards_status(&st);
    CHECK(st.card[2].in_use && st.card[2].mem_only);
    CHECK(st.card[2].exists && !st.card[2].valid && strstr(st.card[2].why, "1000 bytes"));   /* the file, not the blank */
    vmucards_backup(2);
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "backed up as it is"));
    CHECK_EQ(read_file(c1, big, sizeof big), 1000);   /* left alone */
    vmu_close();
    g_hostopt.vmu_cards = 1;
    vmucards_session_begin();
}

#ifdef _WIN32
/* the file held open by "another program" with no sharing at all: every
 * fopen of it fails (a sharing violation, not "no such file") */
static HANDLE hold_file(const char *path) {
    return CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}
#endif

/* review round 5: F-4, a staged deletion whose name ends another staged
 * name is still staged; F-1, a card file that is there but cannot be opened
 * is never taken for a missing one (not formatted over at start-up, not
 * replaced by a staged change) */
static void test_review5(const char *dir) {
    static uint8_t img[VMUFS_IMAGE], back[VMUFS_IMAGE];
    char b1[1200], c1[1200], p[1200], msg[1300];
    vmucards_card_path(1, b1, sizeof b1);
    vmucards_card_path(2, c1, sizeof c1);
    vmuc_status st;

    /* F-4: AA.DAT, then A.DAT: both staged, both deleted */
    vmu_format(img);
    add_file(img, "AA.DAT", 1, NULL, 0);
    add_file(img, "A.DAT", 1, NULL, 0);
    add_file(img, "KEEP.DAT", 1, NULL, 0);
    write_file(b1, img, sizeof img);
    vmucards_stage_delete(1, "AA.DAT");
    settle();
    vmucards_stage_delete(1, "A.DAT");
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "A.DAT will be deleted") == msg);
    vmucards_stage_delete(1, "A.DAT");   /* staged twice: one line */
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[1].pending, VMUC_PEND_DELETE);
    CHECK(!strcmp(st.card[1].pending_what, "AA.DAT,A.DAT"));
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), 0);
    CHECK(strstr(msg, "AA.DAT, A.DAT deleted") != NULL);
    CHECK_EQ(read_file(b1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!has_file(back, "AA.DAT") && !has_file(back, "A.DAT") && has_file(back, "KEEP.DAT"));

#ifdef _WIN32
    /* F-1 (start-up): C1 held open, no sharing; the game gets a blank in
     * memory, the file is not touched */
    static uint8_t mine[VMUFS_IMAGE];
    vmu_format(mine);
    add_file(mine, "MINE.DAT", 3, NULL, 0);
    write_file(c1, mine, sizeof mine);
    HANDLE h = hold_file(c1);
    CHECK(h != INVALID_HANDLE_VALUE);
    g_hostopt.vmu_cards = 4;
    vmucards_session_begin();
    CHECK_EQ(vmu_open_unit(2, c1), 1);
    CHECK(vmu_unit_open(2) && !vmu_unit_persisted(2));
    /* review round 6 N-2: Settings says the file cannot be read, not "no
     * file"; Back up refuses and says why */
    vmucards_scan();
    settle();
    vmucards_status(&st);
    CHECK(st.card[2].known && st.card[2].locked && !st.card[2].exists);
    vmucards_backup(2);
    settle();
    CHECK(vmucards_take_message(msg, sizeof msg) && strstr(msg, "cannot be read right now") != NULL);
    CloseHandle(h);
    vmucards_scan();
    settle();
    vmucards_status(&st);
    CHECK(!st.card[2].locked && st.card[2].exists);
    CHECK_EQ(read_file(c1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, mine, sizeof mine));   /* not formatted over */
    vmu_close();
    /* opened normally once nothing holds it; a file that is really not
     * there is still made, formatted */
    CHECK_EQ(vmu_open_unit(2, c1), 0);
    CHECK(vmu_unit_persisted(2));
    vmu_close();
    remove(c1);
    CHECK_EQ(vmu_open_unit(2, c1), 0);
    CHECK(vmu_unit_persisted(2));
    vmu_close();
    CHECK_EQ(read_file(c1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK_EQ(vmufs_check(back, msg, sizeof msg), 0);
    vmufs_file none[4];
    CHECK_EQ(vmufs_list(back, none, 4), 0);
    g_hostopt.vmu_cards = 1;
    vmucards_session_begin();

    /* F-1 (staged changes): B1's file held while a restore and then a
     * deletion are done: both fail, say why, and write nothing */
    vmu_format(img);
    add_file(img, "OLD.DAT", 2, NULL, 0);
    write_file(b1, img, sizeof img);
    static uint8_t other[VMUFS_IMAGE];
    vmu_format(other);
    add_file(other, "NEW.DAT", 2, NULL, 0);
    snprintf(p, sizeof p, "%s\\backups\\B1-20020202-000000.bin", dir);
    write_file(p, other, sizeof other);
    vmucards_stage_restore(1, "B1-20020202-000000.bin");
    settle();
    vmucards_status(&st);
    CHECK_EQ(st.card[1].pending, VMUC_PEND_RESTORE);
    snprintf(p, sizeof p, "%s\\backups\\B1-*-before-*.bin", dir);
    int before = count_files(p);
    h = hold_file(b1);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), -1);
    CloseHandle(h);
    CHECK(strstr(msg, "Memory card B1 was left as it was: the card's file cannot be read.") == msg);
    CHECK_EQ(count_files(p), before);   /* no backup of a card it could not read */
    CHECK_EQ(read_file(b1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
    CHECK(!find_one(dir, "pending", "B1.*", p, sizeof p));   /* dropped, as every failure */
    vmucards_stage_delete(1, "OLD.DAT");
    settle();
    h = hold_file(b1);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK_EQ(vmucards_apply_all_pending(msg, sizeof msg), -1);
    CloseHandle(h);
    CHECK(strstr(msg, "the card's file cannot be read") != NULL);
    CHECK_EQ(read_file(b1, back, sizeof back), (long)VMUFS_IMAGE);
    CHECK(!memcmp(back, img, sizeof img));
#else
    (void)dir; (void)c1; (void)p;
#endif
}

int main(int argc, char **argv) {
    const char *dir = "test_vmufs_scratch";
#ifdef _WIN32
    char cmd[256];
    snprintf(cmd, sizeof cmd, "if exist %s rmdir /s /q %s", dir, dir);
    system(cmd);
    _mkdir(dir);
#endif
    test_blank_and_delete();
    test_broken();
    test_illbleed_synthetic();
    test_real_card(argc > 1 ? argv[1] : NULL);
    test_paths(dir);
    test_manage(dir);
    test_manage_more(dir);
    test_review5(dir);
    printf("test_vmufs: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
