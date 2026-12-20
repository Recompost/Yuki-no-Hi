/* The Visual Memory filesystem (vmufs.h): read, check, delete. */
#include "vmufs.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    unsigned fat, fat_n, dir, dir_n, user;
} geo;

static unsigned vmufs_rd16(const uint8_t *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static unsigned fat_at(const uint8_t *img, const geo *g, unsigned b) {
    return vmufs_rd16(img + g->fat * VMUFS_BLOCK + b * 2u);
}

static void say(char *why, size_t cap, const char *t, unsigned a, unsigned b) {
    if (why && cap) snprintf(why, cap, t, a, b);
}

static int geometry(const uint8_t *img, geo *g, char *why, size_t cap) {
    const uint8_t *s = img + 255u * VMUFS_BLOCK;
    for (int i = 0; i < 16; i++)
        if (s[i] != 0x55) { say(why, cap, "no filesystem mark in the system block", 0, 0); return -1; }
    g->fat = vmufs_rd16(s + 0x46);
    g->fat_n = vmufs_rd16(s + 0x48);
    g->dir = vmufs_rd16(s + 0x4A);
    g->dir_n = vmufs_rd16(s + 0x4C);
    g->user = vmufs_rd16(s + 0x50);
    if (g->fat >= VMUFS_BLOCKS || g->fat_n != 1 || g->dir >= VMUFS_BLOCKS || g->dir_n == 0 || g->dir_n > g->dir + 1 ||
        g->user == 0 || g->user > g->dir + 1 - g->dir_n || g->fat == g->dir || g->fat == 255 || g->dir == 255) {
        say(why, cap, "the system block's layout is out of range (FAT %u, directory %u)", g->fat, g->dir);
        return -1;
    }
    return 0;
}

static int vmufs_bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }

static void vmufs_trim(char *dst, const uint8_t *src, size_t n) {
    memcpy(dst, src, n);
    dst[n] = 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)dst[i] < 0x20 || (unsigned char)dst[i] > 0x7E) dst[i] = dst[i] ? '?' : 0;
    size_t k = strlen(dst);
    while (k && dst[k - 1] == ' ') dst[--k] = 0;
}

/* entry e of the directory (blocks dir, dir - 1, ...) */
static uint8_t *dir_entry(const uint8_t *img, const geo *g, int e) {
    unsigned blk = g->dir - (unsigned)e / 16u;
    return (uint8_t *)img + blk * VMUFS_BLOCK + (unsigned)(e % 16) * 32u;
}

static void decode_entry(const uint8_t *img, const uint8_t *d, int idx, vmufs_file *f) {
    memset(f, 0, sizeof *f);
    f->dir_index = idx;
    f->type = d[0];
    f->copy_protect = d[1];
    f->first_block = (int)vmufs_rd16(d + 2);
    vmufs_trim(f->name, d + 4, 12);
    if (d[0x10] | d[0x11]) {
        f->year = vmufs_bcd(d[0x10]) * 100 + vmufs_bcd(d[0x11]);
        f->month = vmufs_bcd(d[0x12]);
        f->day = vmufs_bcd(d[0x13]);
        f->hour = vmufs_bcd(d[0x14]);
        f->minute = vmufs_bcd(d[0x15]);
        f->second = vmufs_bcd(d[0x16]);
    }
    f->blocks = (int)vmufs_rd16(d + 0x18);
    f->header_off = (int)vmufs_rd16(d + 0x1A);
    (void)img;
}

int vmufs_check(const uint8_t *img, char *why, size_t cap) {
    geo g;
    if (geometry(img, &g, why, cap)) return -1;
    if (fat_at(img, &g, 255) != VMUFS_LAST || fat_at(img, &g, g.fat) != VMUFS_LAST) {
        say(why, cap, "the FAT does not mark the system and FAT blocks", 0, 0);
        return -1;
    }
    uint8_t owner[VMUFS_BLOCKS];
    memset(owner, 0, sizeof owner);
    owner[255] = owner[g.fat] = 1;
    /* the directory: a chain down from dir, dir_n blocks */
    for (unsigned i = 0; i < g.dir_n; i++) {
        unsigned b = g.dir - i, nx = fat_at(img, &g, b);
        unsigned want = i + 1 == g.dir_n ? VMUFS_LAST : b - 1;
        if (nx != want || owner[b]) {
            say(why, cap, "the directory's chain is broken at block %u (FAT 0x%04X)", b, nx);
            return -1;
        }
        owner[b] = 1;
    }
    unsigned lowest_fs = g.dir + 1 - g.dir_n;
    int entries = (int)g.dir_n * 16;
    for (int e = 0; e < entries; e++) {
        const uint8_t *d = dir_entry(img, &g, e);
        if (d[0] == 0) continue;
        vmufs_file f;
        decode_entry(img, d, e, &f);
        unsigned b = (unsigned)f.first_block;
        int n = 0;
        while (1) {
            if (b >= lowest_fs || owner[b]) {
                say(why, cap, "file %u's chain reaches block %u (out of range or in use twice)", (unsigned)e, b);
                return -1;
            }
            owner[b] = 2;
            n++;
            unsigned nx = fat_at(img, &g, b);
            if (nx == VMUFS_LAST) break;
            if (nx == VMUFS_FREE || n > (int)VMUFS_BLOCKS) {
                say(why, cap, "file %u's chain is broken at block %u", (unsigned)e, b);
                return -1;
            }
            b = nx;
        }
        if (n != f.blocks) {
            say(why, cap, "file %u has %u blocks in its chain", (unsigned)e, (unsigned)n);
            return -1;
        }
    }
    return 0;
}

int vmufs_list(const uint8_t *img, vmufs_file *out, int max) {
    geo g;
    if (geometry(img, &g, NULL, 0)) return -1;
    int n = 0, entries = (int)g.dir_n * 16;
    for (int e = 0; e < entries && n < max; e++) {
        const uint8_t *d = dir_entry(img, &g, e);
        if (d[0] == 0) continue;
        vmufs_file *f = &out[n++];
        decode_entry(img, d, e, f);
        /* the VMS header's descriptions */
        unsigned hb = (unsigned)f->first_block;
        int ok = 1;
        for (int k = 0; k < f->header_off && ok; k++) {
            unsigned nx = hb < VMUFS_BLOCKS ? fat_at(img, &g, hb) : VMUFS_LAST;
            if (nx >= VMUFS_BLOCKS) ok = 0;
            else hb = nx;
        }
        if (ok && hb < VMUFS_BLOCKS && f->blocks > f->header_off) {
            const uint8_t *h = img + hb * VMUFS_BLOCK;
            vmufs_trim(f->desc_vm, h, 16);
            vmufs_trim(f->desc_dc, h + 16, 32);
        }
    }
    return n;
}

int vmufs_user_blocks(const uint8_t *img) {
    geo g;
    return geometry(img, &g, NULL, 0) ? -1 : (int)g.user;
}

int vmufs_free_blocks(const uint8_t *img) {
    geo g;
    if (geometry(img, &g, NULL, 0)) return -1;
    int n = 0;
    for (unsigned b = 0; b < g.user; b++)
        if (fat_at(img, &g, b) == VMUFS_FREE) n++;
    return n;
}

long vmufs_read_file(const uint8_t *img, const vmufs_file *f, uint8_t *out, size_t cap) {
    geo g;
    if (geometry(img, &g, NULL, 0)) return -1;
    unsigned b = (unsigned)f->first_block;
    size_t got = 0;
    for (int i = 0; i < f->blocks; i++) {
        if (b >= VMUFS_BLOCKS) return -1;
        size_t n = cap - got < VMUFS_BLOCK ? cap - got : VMUFS_BLOCK;
        memcpy(out + got, img + b * VMUFS_BLOCK, n);
        got += n;
        unsigned nx = fat_at(img, &g, b);
        if (i + 1 < f->blocks && (nx == VMUFS_LAST || nx == VMUFS_FREE)) return -1;
        b = nx;
    }
    return (long)got;
}

int vmufs_delete(uint8_t *img, const char *name, char *why, size_t cap) {
    geo g;
    if (geometry(img, &g, why, cap)) return -1;
    if (vmufs_check(img, why, cap)) return -1;   /* never write into a broken one */
    int entries = (int)g.dir_n * 16;
    for (int e = 0; e < entries; e++) {
        uint8_t *d = dir_entry(img, &g, e);
        if (d[0] == 0) continue;
        vmufs_file f;
        decode_entry(img, d, e, &f);
        if (strcmp(f.name, name)) continue;
        static uint8_t keep[VMUFS_IMAGE];
        memcpy(keep, img, VMUFS_IMAGE);
        unsigned b = (unsigned)f.first_block;
        for (int i = 0; i < f.blocks && b < VMUFS_BLOCKS; i++) {
            unsigned nx = fat_at(img, &g, b);
            wr16(img + g.fat * VMUFS_BLOCK + b * 2u, VMUFS_FREE);
            b = nx;
        }
        memset(d, 0, 32);
        if (vmufs_check(img, why, cap)) {
            memcpy(img, keep, VMUFS_IMAGE);
            return -1;
        }
        return 0;
    }
    if (why && cap) snprintf(why, cap, "%s is not on the card", name);
    return -1;
}

/* ---- Illbleed ---- */
int vmufs_illbleed_slots(const uint8_t *img, const vmufs_file *f, vmufs_ib_slot out[VMUFS_IB_SLOTS]) {
    memset(out, 0, sizeof(vmufs_ib_slot) * VMUFS_IB_SLOTS);
    if (strcmp(f->name, "ILLBLEED.SAV") || f->blocks < 2 || f->blocks > 16) return 0;
    uint8_t buf[16 * VMUFS_BLOCK];
    long n = vmufs_read_file(img, f, buf, sizeof buf);
    size_t h = (size_t)f->header_off * VMUFS_BLOCK;
    if (n < 0 || (size_t)n < h + 0x80) return 0;
    const uint8_t *hd = buf + h;
    unsigned icons = vmufs_rd16(hd + 0x40), eyecatch = vmufs_rd16(hd + 0x44);
    static const unsigned k_eye[4] = {0, 72 * 56 * 2, 512 + 72 * 56, 32 + 72 * 56 / 2};
    size_t off = h + 0x80 + (size_t)icons * 512u + (eyecatch < 4 ? k_eye[eyecatch] : 0);
    if (icons > 3 || (size_t)n < off + 0x70 || memcmp(buf + off, "ILLBLEED", 8)) return 0;
    const uint8_t *s = buf + off;
    for (int k = 0; k < VMUFS_IB_SLOTS; k++) {
        out[k].used = s[8 + k] != 0;
        out[k].character = s[0x0C + k];
        out[k].stage = (uint32_t)vmufs_rd16(s + 0x10 + 4 * k) | ((uint32_t)vmufs_rd16(s + 0x12 + 4 * k) << 16);
        out[k].money = (int32_t)((uint32_t)vmufs_rd16(s + 0x28 + 4 * k) | ((uint32_t)vmufs_rd16(s + 0x2A + 4 * k) << 16));
    }
    return 1;
}

const char *vmufs_illbleed_area(uint32_t stage, char *buf, size_t cap) {
    unsigned world = stage >> 16, group = (stage >> 8) & 0xFF, index = stage & 0xFF;
    static const char *const k_park[8] = {"the park",          "the souvenir-photo studio", "the drug store",
                                          "the Visitor Bank",  "the Cinema Zone",           "Michael's Museum",
                                          "the Emergency Room", "the cemetery"};
    static const char *const k_groups[7] = {"HB", "HC", "HS", "HT", "HK", "HM", "HH"};
    if (world == 1 && group == 0 && index < 8) snprintf(buf, cap, "%s", k_park[index]);
    else if (world == 0 && group < 7) {
        /* the HC group's table is in the order HC00A HC01A HC02A HC04A HC03A */
        unsigned area = group == 1 && index == 3 ? 4 : group == 1 && index == 4 ? 3 : index;
        if (group == 0) snprintf(buf, cap, "The Homerun of Death (area HB%02uA)", area);
        else snprintf(buf, cap, "an attraction (area %s%02uA)", k_groups[group], area);
    } else
        snprintf(buf, cap, "area 0x%08X", (unsigned)stage);
    return buf;
}
