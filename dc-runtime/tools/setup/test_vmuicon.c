/* test_setup_vmuicon: the VMU-icon-to-ICO converter and the icon locator
 * (tools/setup/vmuicon.c) on a made-up 32x32 icon and a synthetic boot file.
 * No game data: the palette, the picture and the "boot file" are invented
 * here. */
#include "vmuicon.h"

#include "miniz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...)                                   \
    do {                                                \
        if (c) printf("ok    ");                        \
        else { printf("FAIL  "); fails++; }             \
        printf(__VA_ARGS__);                            \
        printf("\n");                                   \
    } while (0)

static unsigned rd16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* the made-up icon: entry 0 transparent, 1 opaque red, 2 half-transparent
 * green, 3 opaque white; a white frame, a red diagonal, green elsewhere and
 * a transparent top-left 4x4 corner */
static uint8_t ICON[VMUICON_BYTES];
static int pix_index(int x, int y) {
    if (x < 4 && y < 4) return 0;
    if (x == y) return 1;
    if (x == 0 || y == 0 || x == 31 || y == 31) return 3;
    return 2;
}
static void make_icon(void) {
    const unsigned pal[4] = {0x0000, 0xFF00, 0x80F0, 0xFFFF};   /* ARGB4444 */
    memset(ICON, 0, sizeof ICON);
    for (int i = 0; i < 4; i++) { ICON[i * 2] = (uint8_t)pal[i]; ICON[i * 2 + 1] = (uint8_t)(pal[i] >> 8); }
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int i = y * 32 + x, v = pix_index(x, y);
            ICON[VMUICON_PAL_BYTES + i / 2] |= (uint8_t)((i & 1) ? v : v << 4);
        }
}
/* RGBA the converter must give for index v */
static void want_rgba(int v, uint8_t o[4]) {
    static const uint8_t t[4][4] = {{0, 0, 0, 0}, {255, 0, 0, 255}, {0, 255, 0, 136}, {255, 255, 255, 255}};
    memcpy(o, t[v], 4);
}

static void test_rgba_and_scale(void) {
    uint8_t rgba[32 * 32 * 4];
    vmuicon_to_rgba(ICON, ICON + VMUICON_PAL_BYTES, rgba);
    int bad = 0;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            uint8_t w[4];
            want_rgba(pix_index(x, y), w);
            bad += memcmp(rgba + (y * 32 + x) * 4, w, 4) != 0;
        }
    CHECK(!bad, "to_rgba: every pixel (high nibble left, ARGB4444, alpha 0..15 -> 0..255): %d wrong", bad);

    for (int k = 0; k < VMUICON_NSIZES; k++) {
        int s = vmuicon_sizes[k];
        uint8_t *o = (uint8_t *)malloc((size_t)s * (size_t)s * 4);
        vmuicon_scale(rgba, s, o);
        bad = 0;
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++)
                bad += memcmp(o + ((size_t)y * (size_t)s + (size_t)x) * 4, rgba + ((y * 32 / s) * 32 + x * 32 / s) * 4, 4) != 0;
        /* nearest neighbour keeps hard edges: no colour that is not in the icon */
        int foreign = 0;
        for (int i = 0; i < s * s; i++) {
            int in = 0;
            for (int v = 0; v < 4 && !in; v++) {
                uint8_t w[4];
                want_rgba(v, w);
                in = !memcmp(o + i * 4, w, 4);
            }
            foreign += !in;
        }
        CHECK(!bad && !foreign, "scale %d: nearest neighbour (%d wrong, %d blended)", s, bad, foreign);
        free(o);
    }
}

/* the PNG's pixels (8-bit RGBA, filter 0 rows as miniz writes them) */
static uint8_t *png_pixels(const uint8_t *p, size_t n, int *w, int *h) {
    if (n < 8 || memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return NULL;
    uint8_t *z = NULL;
    size_t zn = 0;
    *w = *h = 0;
    for (size_t at = 8; at + 12 <= n;) {
        uint32_t len = be32(p + at);
        const uint8_t *type = p + at + 4, *d = p + at + 8;
        if (at + 12 + len > n) break;
        if (!memcmp(type, "IHDR", 4)) {
            *w = (int)be32(d);
            *h = (int)be32(d + 4);
            if (d[8] != 8 || d[9] != 6) return NULL;
        } else if (!memcmp(type, "IDAT", 4)) {
            z = (uint8_t *)realloc(z, zn + len);
            memcpy(z + zn, d, len);
            zn += len;
        }
        at += 12 + len;
    }
    if (!*w || !z) { free(z); return NULL; }
    mz_ulong rawn = (mz_ulong)((size_t)*h * ((size_t)*w * 4 + 1));
    uint8_t *raw = (uint8_t *)malloc(rawn), *px = (uint8_t *)malloc((size_t)*w * (size_t)*h * 4);
    int ok = mz_uncompress(raw, &rawn, z, (mz_ulong)zn) == MZ_OK;
    for (int y = 0; ok && y < *h; y++) {
        const uint8_t *row = raw + (size_t)y * ((size_t)*w * 4 + 1);
        ok = row[0] == 0;
        memcpy(px + (size_t)y * (size_t)*w * 4, row + 1, (size_t)*w * 4);
    }
    free(z);
    free(raw);
    if (!ok) { free(px); return NULL; }
    return px;
}

static void test_ico(void) {
    size_t n = 0;
    uint8_t *ico = vmuicon_make_ico(ICON, 1, &n);
    CHECK(ico && n > 6 + 16 * VMUICON_NSIZES, "make_ico: a file (%zu bytes)", n);
    if (!ico) return;
    CHECK(rd16(ico) == 0 && rd16(ico + 2) == 1 && rd16(ico + 4) == VMUICON_NSIZES, "ICONDIR: reserved 0, type 1, %d images",
          VMUICON_NSIZES);
    uint8_t rgba[32 * 32 * 4];
    vmuicon_to_rgba(ICON, ICON + VMUICON_PAL_BYTES, rgba);
    size_t prev_end = 6 + 16 * VMUICON_NSIZES;
    for (int k = 0; k < VMUICON_NSIZES; k++) {
        const uint8_t *e = ico + 6 + 16 * k;
        int s = vmuicon_sizes[k];
        uint32_t len = rd32(e + 8), off = rd32(e + 12);
        CHECK(e[0] == (s & 255) && e[1] == (s & 255) && rd16(e + 4) == 1 && rd16(e + 6) == 32,
              "entry %d: %dx%d, 1 plane, 32 bpp", k, s, s);
        CHECK(off == prev_end && (size_t)off + len <= n, "entry %d: data at %u, %u bytes, inside the file", k, off, len);
        prev_end = (size_t)off + len;
        if ((size_t)off + len > n) continue;
        uint8_t *want = (uint8_t *)malloc((size_t)s * (size_t)s * 4);
        vmuicon_scale(rgba, s, want);
        const uint8_t *d = ico + off;
        if (s >= 128) {
            int w, h;
            uint8_t *px = png_pixels(d, len, &w, &h);
            CHECK(px && w == s && h == s && !memcmp(px, want, (size_t)s * (size_t)s * 4),
                  "entry %d: a %dx%d RGBA PNG with the scaled icon", k, s, s);
            free(px);
        } else {
            int bad = 0, maskbad = 0;
            size_t mrow = (size_t)((s + 31) / 32) * 4;
            const uint8_t *px = d + 40, *mask = px + (size_t)s * (size_t)s * 4;
            CHECK(rd32(d) == 40 && rd32(d + 4) == (uint32_t)s && rd32(d + 8) == (uint32_t)s * 2 && rd16(d + 14) == 32 &&
                      len == 40 + (size_t)s * (size_t)s * 4 + mrow * (size_t)s,
                  "entry %d: BITMAPINFOHEADER %dx%d (height doubled), 32 bpp, with its AND mask", k, s, s * 2);
            for (int y = 0; y < s; y++)
                for (int x = 0; x < s; x++) {
                    const uint8_t *q = px + ((size_t)(s - 1 - y) * (size_t)s + (size_t)x) * 4;   /* bottom-up BGRA */
                    const uint8_t *w = want + ((size_t)y * (size_t)s + (size_t)x) * 4;
                    bad += q[0] != w[2] || q[1] != w[1] || q[2] != w[0] || q[3] != w[3];
                    int m = mask[(size_t)(s - 1 - y) * mrow + (size_t)(x >> 3)] >> (7 - (x & 7)) & 1;
                    maskbad += m != (w[3] == 0);
                }
            CHECK(!bad && !maskbad, "entry %d: pixels bottom-up BGRA (%d wrong), AND mask = transparency (%d wrong)", k,
                  bad, maskbad);
        }
        free(want);
    }
    CHECK(prev_end == n, "the images fill the file exactly");
    /* frame 0 of an animated icon: more frames change nothing */
    uint8_t two[VMUICON_BYTES + VMUICON_FRAME_BYTES];
    memcpy(two, ICON, VMUICON_BYTES);
    memset(two + VMUICON_BYTES, 0x11, VMUICON_FRAME_BYTES);
    size_t n2 = 0;
    uint8_t *ico2 = vmuicon_make_ico(two, 2, &n2);
    CHECK(ico2 && n2 == n && !memcmp(ico, ico2, n), "two frames: frame 0 is used");
    CHECK(vmuicon_make_ico(ICON, 0, &n2) == NULL, "no frames: no icon");
    free(ico2);
    free(ico);
}

static void put32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void test_locate(void) {
    const uint32_t load = VMUICON_LOAD_ADDR;
    const size_t n = 0x4000, at = 0x2004, pool = 0x1000;
    uint8_t *bin = (uint8_t *)malloc(n);
    for (size_t i = 0; i < n; i++) bin[i] = (uint8_t)(i * 7 + 3);
    /* decoy copies of the name with no icon in front */
    memcpy(bin + 0x300, "ILLBLEED.SAV", 13);
    memcpy(bin + 0x3000, "ILLBLEED.SAV", 13);
    memcpy(bin + at, ICON, VMUICON_BYTES);
    memcpy(bin + at + VMUICON_BYTES, "ILLBLEED.SAV", 13);
    put32le(bin + pool, load + (uint32_t)at);
    put32le(bin + pool + 4, load + (uint32_t)at + VMUICON_PAL_BYTES);
    size_t off = 0;
    char why[300] = "";
    int r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r == 0 && off == at, "locate: the one copy of the name with the icon and its literal pool (0x%zX) %s", off, why);

    put32le(bin + pool + 4, 0);
    r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r != 0 && strstr(why, "literal pool"), "locate: without the literal pool, no icon (%s)", why);
    put32le(bin + pool + 4, load + (uint32_t)at + VMUICON_PAL_BYTES);

    uint8_t pal0[VMUICON_PAL_BYTES];
    memcpy(pal0, bin + at, sizeof pal0);
    memset(bin + at, 0, VMUICON_PAL_BYTES);
    r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r != 0, "locate: an all-zero palette is no icon (%s)", why);
    memcpy(bin + at, pal0, sizeof pal0);

    /* a second icon the same way: ambiguous */
    const size_t at2 = 0x3800;
    memcpy(bin + at2, ICON, VMUICON_BYTES);
    memcpy(bin + at2 + VMUICON_BYTES, "ILLBLEED.SAV", 13);
    put32le(bin + pool + 8, load + (uint32_t)at2);
    put32le(bin + pool + 12, load + (uint32_t)at2 + VMUICON_PAL_BYTES);
    r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r != 0 && strstr(why, "2 copies"), "locate: two candidates are refused (%s)", why);

    memset(bin, 0, n);
    r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r != 0 && strstr(why, "not in the boot file"), "locate: no name, no icon (%s)", why);
    r = vmuicon_locate(bin, 5, load, &off, why, sizeof why);
    CHECK(r != 0, "locate: a tiny file (%s)", why);
    free(bin);
}

/* another game's save file name (product.h PRODUCT_SAVE_NAME): the same
 * search, and vmuicon_locate (Illbleed's name) does not find it */
static void test_locate_name(void) {
    const uint32_t load = VMUICON_LOAD_ADDR;
    const size_t n = 0x4000, at = 0x2004, pool = 0x1000;
    uint8_t *bin = (uint8_t *)malloc(n);
    for (size_t i = 0; i < n; i++) bin[i] = (uint8_t)(i * 7 + 3);
    memcpy(bin + 0x300, "D2SYSTEM____", 13);   /* a decoy */
    memcpy(bin + at, ICON, VMUICON_BYTES);
    memcpy(bin + at + VMUICON_BYTES, "D2SYSTEM____", 13);
    put32le(bin + pool, load + (uint32_t)at);
    put32le(bin + pool + 4, load + (uint32_t)at + VMUICON_PAL_BYTES);
    size_t off = 0;
    char why[300] = "";
    int r = vmuicon_locate_name(bin, n, load, "D2SYSTEM____", &off, why, sizeof why);
    CHECK(r == 0 && off == at, "locate_name: another save name, the copy with the icon (0x%zX) %s", off, why);
    r = vmuicon_locate(bin, n, load, &off, why, sizeof why);
    CHECK(r != 0 && strstr(why, "ILLBLEED.SAV is not in the boot file"), "locate: Illbleed's name is not there (%s)", why);
    r = vmuicon_locate_name(bin, n, load, "", &off, why, sizeof why);
    CHECK(r != 0, "locate_name: no name, no icon (%s)", why);
    free(bin);
}

/* a VMS header description: palette pointer, bitmap pointer, count, speed, eyecatch */
static void put_vms(uint8_t *p, uint32_t pal, uint32_t bmp, unsigned cnt, unsigned speed, unsigned eye) {
    put32le(p, pal);
    put32le(p + 4, bmp);
    p[8] = (uint8_t)cnt; p[9] = 0; p[10] = (uint8_t)speed; p[11] = 0; p[12] = (uint8_t)eye; p[13] = 0;
}

/* D2's layout (product.h PRODUCT_ICON_VMS): the palette and the picture apart,
 * found through the VMS descriptions the save files share */
static void test_locate_vms(void) {
    const uint32_t load = VMUICON_LOAD_ADDR;
    const size_t n = 0x4000, pal = 0x1A04, bmp = 0x1A64;   /* 96 bytes apart, as D2's */
    uint8_t *bin = (uint8_t *)calloc(1, n);
    memcpy(bin + pal, ICON, VMUICON_PAL_BYTES);
    memcpy(bin + bmp, ICON + VMUICON_PAL_BYTES, VMUICON_FRAME_BYTES);
    size_t po = 0, bo = 0;
    char why[300] = "";
    put_vms(bin + 0x2800, load + (uint32_t)pal, load + (uint32_t)bmp, 1, 10, 0);
    int r = vmuicon_locate_vms(bin, n, load, &po, &bo, why, sizeof why);
    CHECK(r != 0 && strstr(why, "two or more"), "locate_vms: one description is not enough (%s)", why);
    put_vms(bin + 0x2860, load + (uint32_t)pal, load + (uint32_t)bmp, 1, 10, 0);
    put_vms(bin + 0x28C0, load + (uint32_t)pal, load + (uint32_t)bmp, 1, 10, 0);
    r = vmuicon_locate_vms(bin, n, load, &po, &bo, why, sizeof why);
    CHECK(r == 0 && po == pal && bo == bmp, "locate_vms: the description three save files share (0x%zX, 0x%zX) %s", po,
          bo, why);
    /* the .ico from them is the same as from the icon side by side */
    uint8_t icon[VMUICON_BYTES];
    memcpy(icon, bin + po, VMUICON_PAL_BYTES);
    memcpy(icon + VMUICON_PAL_BYTES, bin + bo, VMUICON_FRAME_BYTES);
    size_t n1 = 0, n2 = 0;
    uint8_t *a = vmuicon_make_ico(icon, 1, &n1), *b = vmuicon_make_ico(ICON, 1, &n2);
    CHECK(a && b && n1 == n2 && !memcmp(a, b, n1), "locate_vms: the same .ico as the adjacent icon");
    free(a);
    free(b);
    vmuicon_locate(bin, n, load, &po, why, sizeof why);
    CHECK(strstr(why, "not in the boot file") != NULL, "locate (the name): nothing to find in D2's layout (%s)", why);
    /* a description that is no icon (one colour) and bad fields are passed over */
    put_vms(bin + 0x2900, load + 0x3000u, load + 0x3100u, 1, 10, 0);
    put_vms(bin + 0x2960, load + 0x3000u, load + 0x3100u, 1, 10, 0);
    put_vms(bin + 0x29C0, load + (uint32_t)pal, load + (uint32_t)bmp, 4, 10, 0);   /* count 4 */
    put_vms(bin + 0x2A20, load + (uint32_t)pal, load + (uint32_t)bmp, 1, 0, 0);    /* speed 0 */
    r = vmuicon_locate_vms(bin, n, load, &po, &bo, why, sizeof why);
    CHECK(r == 0 && po == pal && bo == bmp, "locate_vms: blank pictures and bad fields are no candidates (%s)", why);
    /* a second icon as often used: a tie, refused */
    const size_t pal2 = 0x0400, bmp2 = 0x0420;
    memcpy(bin + pal2, ICON, VMUICON_BYTES);
    for (int i = 0; i < 3; i++) put_vms(bin + 0x3400 + 0x60 * i, load + (uint32_t)pal2, load + (uint32_t)bmp2, 1, 5, 1);
    r = vmuicon_locate_vms(bin, n, load, &po, &bo, why, sizeof why);
    CHECK(r != 0, "locate_vms: two icons as often used are refused (%s)", why);
    free(bin);
}

/* test_setup_vmuicon <1ST_READ.BIN> vms|<save name>: the player's own boot
 * file (never in the repository) gives an icon the way setup looks for it;
 * 77 (skipped) without the file */
static int check_boot(const char *path, const char *how) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("SKIP: no boot file %s\n", path);
        return 77;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *bin = (uint8_t *)malloc((size_t)n);
    size_t got = fread(bin, 1, (size_t)n, f);
    fclose(f);
    CHECK(got == (size_t)n && n > 0, "boot file read (%ld bytes)", n);
    uint8_t icon[VMUICON_BYTES];
    char why[300] = "";
    size_t po = 0, bo = 0;
    int r;
    if (!strcmp(how, "vms")) {
        r = vmuicon_locate_vms(bin, (size_t)n, VMUICON_LOAD_ADDR, &po, &bo, why, sizeof why);
        CHECK(r == 0, "the VMS locator finds the icon (palette +0x%zX, picture +0x%zX) %s", po, bo, why);
        size_t o2 = 0;
        char w2[300] = "";
        int r2 = vmuicon_locate(bin, (size_t)n, VMUICON_LOAD_ADDR, &o2, w2, sizeof w2);
        printf("note  Illbleed's locator on it: %s\n", r2 ? w2 : "found");
    } else {
        r = vmuicon_locate_name(bin, (size_t)n, VMUICON_LOAD_ADDR, how, &po, why, sizeof why);
        bo = po + VMUICON_PAL_BYTES;
        CHECK(r == 0, "the icon in front of %s (+0x%zX) %s", how, po, why);
    }
    if (r == 0) {
        memcpy(icon, bin + po, VMUICON_PAL_BYTES);
        memcpy(icon + VMUICON_PAL_BYTES, bin + bo, VMUICON_FRAME_BYTES);
        int used = 0, seen[16] = {0};
        for (int i = 0; i < VMUICON_FRAME_BYTES; i++) {
            used += !seen[icon[VMUICON_PAL_BYTES + i] >> 4]++;
            used += !seen[icon[VMUICON_PAL_BYTES + i] & 15]++;
        }
        size_t len = 0;
        uint8_t *ico = vmuicon_make_ico(icon, 1, &len);
        CHECK(ico && len > 6 + 16 * VMUICON_NSIZES && used >= 4, "an .ico of it (%zu bytes, %d colours used)", len, used);
        free(ico);
    }
    free(bin);
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
    make_icon();
    if (argc == 3) return check_boot(argv[1], argv[2]);
    test_rgba_and_scale();
    test_ico();
    test_locate();
    test_locate_name();
    test_locate_vms();
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
