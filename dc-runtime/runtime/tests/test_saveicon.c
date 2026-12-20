/* saveicon_locate_vms (saveicon.c): the VMS icon description of a game other
 * than Illbleed, on a synthetic boot file (no game data): the description
 * two save files share wins over a lone look-alike, and a boot file without
 * a shared one gives no icon.  saveicon_make_ico / saveicon_write_ico: a
 * valid .ico (16, 32, 48, 256 px) from a made-up 32x32 icon. */
#include "saveicon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK(x) do { if (x) g_pass++; else { g_fail++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

#define BASE 0x8C010000u
static void put32(uint8_t *b, size_t o, uint32_t v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); b[o + 2] = (uint8_t)(v >> 16); b[o + 3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *b, size_t o, unsigned v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
/* a palette and a 32x32 4-bit bitmap of 16 colours at pal / bmp */
static void icon(uint8_t *b, size_t pal, size_t bmp, int seed) {
    for (int i = 0; i < 16; i++) put16(b, pal + 2 * i, 0xF000u | (unsigned)(i * 0x111 + seed));
    for (int i = 0; i < 512; i++) b[bmp + i] = (uint8_t)((i * 7 + seed) & 0xFF);
}
static void desc(uint8_t *b, size_t at, size_t pal, size_t bmp, unsigned cnt, unsigned speed) {
    put32(b, at, BASE + (uint32_t)pal);
    put32(b, at + 4, BASE + (uint32_t)bmp);
    put16(b, at + 8, cnt);
    put16(b, at + 10, speed);
    put16(b, at + 12, 0);
}

static unsigned rd16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16; }

/* an .ico of the 32x32 RGBA picture src: ICONDIR, four 32-bpp BMP images
 * (16, 32, 48, 256) in order, filling the file, each the nearest-neighbour
 * scale bottom-up BGRA with an AND mask that is the transparency */
static void check_ico(const uint8_t *ico, size_t n, const uint8_t *src) {
    static const int sizes[4] = {16, 32, 48, 256};
    CHECK(ico && n > 6 + 16 * 4);
    if (!ico || n <= 6 + 16 * 4) return;
    CHECK(rd16(ico) == 0 && rd16(ico + 2) == 1 && rd16(ico + 4) == 4);
    size_t end = 6 + 16 * 4;
    for (int k = 0; k < 4; k++) {
        const uint8_t *e = ico + 6 + 16 * k;
        int s = sizes[k];
        uint32_t len = rd32(e + 8), off = rd32(e + 12);
        size_t mrow = (size_t)((s + 31) / 32) * 4;
        CHECK(e[0] == (s & 255) && e[1] == (s & 255) && rd16(e + 4) == 1 && rd16(e + 6) == 32);
        CHECK(off == end && (size_t)off + len <= n);
        if (off != end || (size_t)off + len > n) return;
        end = (size_t)off + len;
        const uint8_t *d = ico + off, *px = d + 40, *mask = px + (size_t)s * (size_t)s * 4;
        CHECK(rd32(d) == 40 && rd32(d + 4) == (uint32_t)s && rd32(d + 8) == (uint32_t)s * 2 && rd16(d + 14) == 32 &&
              len == 40 + (size_t)s * (size_t)s * 4 + mrow * (size_t)s);
        int bad = 0;
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++) {
                const uint8_t *q = px + ((size_t)(s - 1 - y) * (size_t)s + (size_t)x) * 4;
                const uint8_t *w = src + ((y * 32 / s) * 32 + x * 32 / s) * 4;
                int m = mask[(size_t)(s - 1 - y) * mrow + (size_t)(x >> 3)] >> (7 - (x & 7)) & 1;
                bad += q[0] != w[2] || q[1] != w[1] || q[2] != w[0] || q[3] != w[3] || m != (w[3] == 0);
            }
        CHECK(bad == 0);
    }
    CHECK(end == n);
}

static void test_ico(void) {
    /* a made-up picture: transparent top-left corner, a red diagonal,
     * half-transparent green elsewhere */
    uint8_t rgba[32 * 32 * 4];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            uint8_t *p = rgba + (y * 32 + x) * 4;
            if (x < 4 && y < 4) { p[0] = p[1] = p[2] = p[3] = 0; }
            else if (x == y) { p[0] = 255; p[1] = 0; p[2] = 0; p[3] = 255; }
            else { p[0] = 0; p[1] = (uint8_t)(x * 8); p[2] = (uint8_t)(y * 8); p[3] = 136; }
        }
    size_t n = 0;
    uint8_t *ico = saveicon_make_ico(rgba, &n);
    check_ico(ico, n, rgba);
    free(ico);
}

int main(void) {
    const size_t n = 0x4000;
    uint8_t *b = (uint8_t *)calloc(1, n);
    size_t p = 0, q = 0;
    char why[256];
    /* no description at all */
    CHECK(saveicon_locate_vms(b, n, &p, &q, why, sizeof why) == -1);
    /* the real one: palette, 64 bytes of something else, frame 0 (D2's layout), used by three files */
    icon(b, 0x1000, 0x1060, 3);
    desc(b, 0x2000, 0x1000, 0x1060, 1, 1);
    desc(b, 0x2040, 0x1000, 0x1060, 1, 1);
    desc(b, 0x2080, 0x1000, 0x1060, 1, 1);
    /* a look-alike used once */
    icon(b, 0x3000, 0x3020, 9);
    desc(b, 0x2100, 0x3000, 0x3020, 1, 8);
    CHECK(saveicon_locate_vms(b, n, &p, &q, why, sizeof why) == 0);
    CHECK(p == 0x1000 && q == 0x1060);
    /* --write-icon on this boot file: its icon, as an .ico */
    {
        const char *bootp = "test_saveicon_boot.bin", *icop = "test_saveicon_out.ico";
        FILE *f = fopen(bootp, "wb");
        CHECK(f && fwrite(b, 1, n, f) == n);
        if (f) fclose(f);
        CHECK(saveicon_write_ico(bootp, icop) == 0);
        CHECK(saveicon_rgba() != NULL);
        f = fopen(icop, "rb");
        uint8_t *ico = (uint8_t *)malloc(1 << 20);
        size_t in = f && ico ? fread(ico, 1, 1 << 20, f) : 0;
        if (f) fclose(f);
        if (saveicon_rgba()) check_ico(ico, in, saveicon_rgba());
        free(ico);
        remove(bootp);
        remove(icop);
        CHECK(saveicon_write_ico("test_saveicon_missing.bin", icop) != 0);   /* no boot file: no icon */
    }
    /* a description with an impossible count or speed does not count */
    memset(b + 0x2000, 0, 0x100);
    desc(b, 0x2000, 0x1000, 0x1060, 7, 1);
    desc(b, 0x2040, 0x1000, 0x1060, 1, 0);
    desc(b, 0x2080, 0x1000, 0x1060, 1, 1);
    CHECK(saveicon_locate_vms(b, n, &p, &q, why, sizeof why) == -1);   /* one valid copy only */
    /* a one-colour bitmap is no icon */
    desc(b, 0x2000, 0x1000, 0x1060, 1, 1);
    desc(b, 0x2040, 0x1000, 0x1060, 1, 1);
    memset(b + 0x1060, 0x11, 512);
    CHECK(saveicon_locate_vms(b, n, &p, &q, why, sizeof why) == -1);
    free(b);
    test_ico();
    printf("test_saveicon: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
