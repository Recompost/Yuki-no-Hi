/* Drive the game's own translated gdFs (Shinobi gdFs 1.12) against the BIOS
 * GD-ROM HLE and compare what it reads with the extracted files.
 *
 * usage: test_gdfs <1ST_READ.BIN> [disc.gdi] [extracted/files dir]
 * Links the generated code (target test_gdfs, not built by default).
 * Addresses are Illbleed's (names from a local tools/sigmatch.py run). */
#include "sh4.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A_syChainInit      0x8C0DF380u
#define A_gdFsInit         0x8C0D2B28u
#define A_gdFsOpen         0x8C0D41CAu
#define A_gdFsClose        0x8C0D38E8u
#define A_gdFsRead         0x8C0D3A12u
#define A_gdFsGetFileSize  0x8C0D3920u
#define A_gdFsChangeDir    0x8C0D38D0u
#define A_gdFsSetTmode     0x8C0D39F8u
#define A_gdFsReqGdRd      0x8C0D3C62u
#define A_gdFsTrans32      0x8C0D3D40u
#define A_gdFsExecServer   0x8C0D423Cu
#define A_gdFsGetTransStat 0x8C0D3DECu
#define A_gdFsGetStat      0x8C0D3E98u
#define A_gdFsGetDrvStat   0x8C0D4280u
#define A_gdFsGetErrStat   0x8C0D3FF4u

#define WORK    0x8CE00000u   /* gdFs work area (32-byte aligned) */
#define DIRBUF  0x8CE40000u
#define STRBUF  0x8CEF0000u
#define SCRATCH 0x8CEF1000u
#define READBUF 0x8C800000u   /* up to 4 MiB */
#define STACK   0x8CFF0000u

static int g_fail, g_pass;
#define CHECK(cond, ...) do { \
    if (cond) { g_pass++; } else { g_fail++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint32_t call(sh4_ctx *c, uint32_t addr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    sh4_func f = sh4_lookup(addr);
    if (!f) { fprintf(stderr, "no translated function at %08X\n", addr); exit(1); }
    c->r[4] = a0; c->r[5] = a1; c->r[6] = a2; c->r[7] = a3;
    c->r[15] = STACK;
    c->pr = 0xFFFFFFF0u;
    f(c);
    return c->r[0];
}

static uint32_t gstr(sh4_ctx *c, const char *s) {
    memcpy(c->ram + SH4_RAM_OFF(STRBUF), s, strlen(s) + 1);
    return STRBUF;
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
    *len = (size_t)n;
    return d;
}

/* open name in the current directory, read it whole with gdFsRead into buf
 * and compare with the host copy */
static void read_and_compare(sh4_ctx *c, const char *files, const char *rel, const char *name,
                             uint32_t buf, int cpu_mode) {
    uint32_t h = call(c, A_gdFsOpen, gstr(c, name), 0, 0, 0);
    CHECK(h != 0, "gdFsOpen(%s)", name);
    if (!h) return;
    if (cpu_mode) call(c, A_gdFsSetTmode, h, 0, 0, 0);   /* GDD_FS_TMODE_CPU -> PIOREAD */
    call(c, A_gdFsGetFileSize, h, SCRATCH, 0, 0);
    uint32_t fsize = sh4_read32(c, SCRATCH);
    uint32_t nsct = (fsize + 2047) / 2048;
    memset(c->ram + SH4_RAM_OFF(buf), 0xCC, (size_t)nsct * 2048);
    int32_t r = (int32_t)call(c, A_gdFsRead, h, nsct, buf, 0);
    CHECK(r == 0, "gdFsRead(%s) = %d (err %d)", name, r, (int32_t)call(c, A_gdFsGetErrStat, h, 0, 0, 0));
    char path[1024];
    snprintf(path, sizeof path, "%s/%s%s", files, rel, name);
    size_t hl = 0;
    uint8_t *host = load_host_file(path, &hl);
    if (host) {
        int same = hl == fsize && memcmp(c->ram + SH4_RAM_OFF(buf), host, fsize) == 0;
        CHECK(same, "%s: %u bytes via gdFs vs %zu on host", name, fsize, hl);
        printf("%-14s %8u bytes, %4u sectors (%s): %s\n", name, fsize, nsct,
               cpu_mode ? "PIO" : (buf & 31) ? "PIO, unaligned" : "DMA", same ? "identical" : "DIFFERENT");
        free(host);
    } else {
        printf("%s: %u bytes read (no host copy at %s)\n", name, fsize, path);
    }
    call(c, A_gdFsClose, h, 0, 0, 0);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <1ST_READ.BIN> [disc.gdi] [files dir]\n", argv[0]); return 2; }
    const char *gdi = argc > 2 && argv[2][0] ? argv[2] : NULL;
    const char *files = argc > 3 ? argv[3] : "extracted/files";

    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;
    c->sr_rest = 0x700000F0u;      /* privileged, interrupts blocked */
    sh4_set_fpscr(c, 0x00040001u);
    c->vbr = 0x8C000000u;
    sh4rt_timing_init(c);          /* scheduler: timed GD-ROM DMA (interrupts stay blocked) */
    static const uint32_t vecs[] = {SH4_SYSCALL_SYSINFO, SH4_SYSCALL_ROMFONT, SH4_SYSCALL_FLASHROM,
                                    SH4_SYSCALL_GDROM, SH4_SYSCALL_GDROM2, SH4_SYSCALL_MISC};
    for (size_t i = 0; i < sizeof vecs / sizeof vecs[0]; i++) sh4_write32(c, vecs[i], vecs[i]);
    size_t blen = 0;
    uint8_t *bin = load_host_file(argv[1], &blen);
    if (!bin) { printf("SKIP: cannot read %s\n", argv[1]); return 77; }
    memcpy(c->ram + 0x10000, bin, blen);

    char found[1024];
    if (!gdi && !getenv("ILLBLEED_GDI") && hle_find_disc(argv[1], found, sizeof found) == 0) gdi = found;
    hle_init(c, gdi);
    if (!gdrom_is_open()) { printf("SKIP: no disc image\n"); return 77; }

    call(c, A_syChainInit, 0, 0, 0, 0);
    int32_t r = (int32_t)call(c, A_gdFsInit, 8, WORK, 4096, DIRBUF);   /* AMAZON/ has 2360 entries */
    CHECK(r == 0, "gdFsInit = %d", r);
    printf("gdFsInit -> %d, drive state %d\n", r, (int32_t)call(c, A_gdFsGetDrvStat, 0, 0, 0, 0));

    read_and_compare(c, files, "", "1ST_READ.BIN", READBUF, 0);
    read_and_compare(c, files, "", "0GDTEX.PVR", READBUF, 1);
    read_and_compare(c, files, "", "COPYRIGH.TXT", READBUF + 4, 0);   /* unaligned -> CPU path */

    r = (int32_t)call(c, A_gdFsChangeDir, gstr(c, "AMAZON"), 0, 0, 0);
    CHECK(r == 0, "gdFsChangeDir(AMAZON) = %d", r);
    read_and_compare(c, files, "AMAZON/", "BGM04.BGM", READBUF, 0);
    read_and_compare(c, files, "AMAZON/", "ALIGNOBJ.KND", READBUF, 0);

    /* stream read: gdFsReqGdRd + gdFsTrans32 (DMAREAD_STREAM + ReqDmaTrans) */
    {
        uint32_t h = call(c, A_gdFsOpen, gstr(c, "BGM04.BGM"), 0, 0, 0);
        CHECK(h != 0, "open for stream");
        int32_t n = (int32_t)call(c, A_gdFsReqGdRd, h, 8, 0, 0);
        CHECK(n == 8, "gdFsReqGdRd = %d", n);
        memset(c->ram + SH4_RAM_OFF(READBUF), 0, 16384);
        for (int part = 0; part < 2; part++) {
            int32_t t = (int32_t)call(c, A_gdFsTrans32, h, 8192, READBUF + part * 8192u, 0);
            CHECK(t == 0, "gdFsTrans32 part %d = %d", part, t);
            for (int i = 0; i < 4; i++) call(c, A_gdFsExecServer, 0, 0, 0, 0);
        }
        int32_t st = (int32_t)call(c, A_gdFsGetStat, h, 0, 0, 0);
        int32_t ts = (int32_t)call(c, A_gdFsGetTransStat, h, 0, 0, 0);
        CHECK(st == 1, "stream request complete (stat %d, trans %d)", st, ts);
        char path[1024];
        snprintf(path, sizeof path, "%s/AMAZON/BGM04.BGM", files);
        size_t hl;
        uint8_t *host = load_host_file(path, &hl);
        if (host) {
            CHECK(memcmp(c->ram + SH4_RAM_OFF(READBUF), host, 16384) == 0, "stream data matches");
            printf("stream read BGM04.BGM 16384 bytes: stat %d trans %d, %s\n", st, ts,
                   memcmp(c->ram + SH4_RAM_OFF(READBUF), host, 16384) == 0 ? "identical" : "DIFFERENT");
            free(host);
        }
        call(c, A_gdFsClose, h, 0, 0, 0);
    }

    /* console settings through Shinobi's syCfg / syBtCfgSet -> fm.c -> flash and sysinfo HLE */
    {
        call(c, 0x8C0D58ECu /* syCfgGetCountryCode */, SCRATCH, 0, 0, 0);
        uint32_t country = sh4_read32(c, SCRATCH);
        call(c, 0x8C0D597Au /* syCfgGetDefaultLanguage */, SCRATCH, 0, 0, 0);
        uint32_t deflang = sh4_read32(c, SCRATCH);
        call(c, 0x8C0D59A4u /* syCfgGetBroadcastType */, SCRATCH, 0, 0, 0);
        uint32_t bcast = sh4_read32(c, SCRATCH);
        int32_t iid = (int32_t)call(c, 0x8C0D59CEu /* syCfgGetIndividualID */, SCRATCH, 0, 0, 0);
        sh4_write8(c, 0x8C00007Du, 0xEE);
        int32_t bt = (int32_t)call(c, 0x8C0E1EE0u /* syBtCfgSet */, 0 /* SYD_BT_CFGINI */, READBUF, 0, 0);
        uint32_t lang = sh4_read8(c, 0x8C00007Du), sound = sh4_read8(c, 0x8C00007Eu);
        printf("syCfg: country '%c' default language '%c' broadcast '%c' IID %d; syBtCfgSet %d -> "
               "language %u sound %u\n", country, deflang, bcast, iid, bt, lang, sound);
        CHECK(country == '1' && deflang == '1' && bcast == '0', "syCfg country/language/broadcast");
        CHECK(iid == 1, "syCfgGetIndividualID check bytes (%d)", iid);
        CHECK(bt == 0 && lang == 1 && sound == 0, "syBtCfgSet read English/stereo from flash");
    }

    printf("%s: %d passed, %d failed\n", g_fail ? "FAIL" : "OK", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
