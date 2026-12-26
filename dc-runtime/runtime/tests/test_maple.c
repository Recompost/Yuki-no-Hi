/* Self-test for the Maple bus (maple.c, maple_vmu.c): builds Maple DMA
 * command tables in guest RAM the way the Katana SDK's mpdrv does, starts
 * the DMA through the registers and checks the response frames byte by byte.
 * Uses a scratch VMU image (test_maple_vmu.bin in the working directory). */
#include "sh4.h"
#include "sh4rt.h"
#include "hostopt.h"
#include "../src/maple_internal.h"
#include "../src/savestate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int vmu_unit_snapshot(int unit, uint8_t *out, long long *writes, long long *idle_vbl);   /* maple_internal.h */
void vmu_format(uint8_t *image);                                                         /* maple_internal.h */
int sh4rt_ss_test_card_holds(uint64_t v);                                               /* savestate.c */
#define VMU_TEST_IMAGE_SIZE (256 * 512)
#include <time.h>   /* _tzset */

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ(a, b) do { \
    uint64_t a_ = (uint64_t)(a), b_ = (uint64_t)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == 0x%llX, expected 0x%llX\n", \
                             __FILE__, __LINE__, #a, (unsigned long long)a_, \
                             (unsigned long long)b_); } \
} while (0)

static void check_bytes(const char *what, const uint8_t *got, const uint8_t *exp, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (got[i] != exp[i]) {
            g_fail++;
            fprintf(stderr, "FAIL %s: byte %zu is 0x%02X, expected 0x%02X\n", what, i, got[i], exp[i]);
            return;
        }
    }
    g_pass++;
}

#define REG_MDSTAR 0xA05F6C04u
#define REG_MDTSEL 0xA05F6C10u
#define REG_MDEN   0xA05F6C14u
#define REG_MDST   0xA05F6C18u
#define REG_MSYS   0xA05F6C80u
#define REG_MDAPRO 0xA05F6C8Cu

#define TABLE  0x0C200000u      /* physical, as the DMA takes it */
#define RXBASE 0x0C210000u
#define RX(i)  (RXBASE + (uint32_t)(i) * 0x400u)
#define FN_CONTROLLER 0x001u
#define FN_STORAGE    0x002u
#define FN_LCD        0x004u
#define FN_CLOCK      0x008u
#define FN_VIB        0x100u

static sh4_ctx *C;
static uint32_t g_tp, g_last_hdr;

static uint8_t *ram(uint32_t phys) { return C->ram + SH4_RAM_OFF(phys); }

static void tbl_begin(void) { g_tp = TABLE; g_last_hdr = 0; }
static void tbl_word(uint32_t w) { sh4_write32(C, 0x80000000u | g_tp, w); g_tp += 4; }

/* a word whose bytes in memory are v's bytes most significant first, as the
 * SDK stores function codes and location words (mpdrv's SWAP_WORD) */
static uint32_t be(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

/* a frame: header, receive address, command word, data words */
static void tbl_frame(int port, uint8_t cmd, uint8_t dest, uint32_t rx, const uint32_t *data, int n) {
    g_last_hdr = g_tp;
    tbl_word(((uint32_t)port << 16) | (uint32_t)n);
    tbl_word(rx);
    tbl_word((uint32_t)cmd | ((uint32_t)dest << 8) | ((uint32_t)(port << 6) << 16) | ((uint32_t)n << 24));
    for (int i = 0; i < n; i++) tbl_word(data[i]);
    memset(ram(rx), 0xCC, 0x400);   /* poison the receive buffer */
}

static void tbl_pattern(int port, int pattern) {
    g_last_hdr = g_tp;
    tbl_word(((uint32_t)port << 16) | ((uint32_t)pattern << 8));
}

static void tbl_end(void) {
    sh4_write32(C, 0x80000000u | g_last_hdr, sh4_read32(C, 0x80000000u | g_last_hdr) | 0x80000000u);
}

static void run_dma(void) {
    uint64_t before = holly_raise_count(0, 12);
    sh4_write32(C, REG_MDSTAR, TABLE);
    sh4_write32(C, REG_MDST, 1);
    CHECK_EQ(sh4_read32(C, REG_MDST), 0);
    CHECK_EQ(holly_raise_count(0, 12), before + 1);
    CHECK(holly_status(0) & (1u << 12));
}

static uint32_t rx_word(uint32_t rx, int i) { uint32_t w; memcpy(&w, ram(rx) + i * 4, 4); return w; }

/* the expected 112-byte DEVINFO payload */
static void devinfo_expect(uint8_t out[112], uint32_t fn, const uint8_t fd[12], const char *name,
                           uint16_t standby, uint16_t maxpow) {
    memset(out, ' ', 112);
    out[0] = (uint8_t)(fn >> 24); out[1] = (uint8_t)(fn >> 16); out[2] = (uint8_t)(fn >> 8); out[3] = (uint8_t)fn;
    memcpy(out + 4, fd, 12);
    out[16] = 0xFF;
    out[17] = 0x00;
    memcpy(out + 18, name, strlen(name));
    static const char lic[] = "Produced By or Under License From SEGA ENTERPRISES,LTD.";
    memcpy(out + 48, lic, sizeof lic - 1);
    out[108] = (uint8_t)standby; out[109] = (uint8_t)(standby >> 8);
    out[110] = (uint8_t)maxpow;  out[111] = (uint8_t)(maxpow >> 8);
}

/* the memory card's section of a save state (maple_vmu.c vmu_state_io), changed on the way */
static size_t g_sec_len;
static size_t note_len(uint8_t *b, size_t n) { (void)b; g_sec_len = n; return n; }
static size_t patch_card(uint8_t *b, size_t n) { b[n - 1] ^= 1; return n; }   /* the card's last byte */

/* one DMA: does A1 answer?  The controller must say the same about its socket */
static int card_answers_at(int port) {
    tbl_begin();
    tbl_frame(port, 0x01, (uint8_t)(port << 6 | 0x20), RX(0), NULL, 0);
    tbl_frame(port, 0x01, (uint8_t)(port << 6 | 0x01), RX(1), NULL, 0);
    tbl_end();
    run_dma();
    int there = rx_word(RX(1), 0) != 0xFFFFFFFFu;
    CHECK_EQ((rx_word(RX(0), 0) >> 16) & 1u, (uint32_t)there);
    CHECK_EQ((rx_word(RX(0), 0) >> 16) & 0x22u, port ? 0x20u : 0x22u);   /* the pad and the Jump Pack stay */
    return there;
}
static int card_answers(void) { return card_answers_at(0); }

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

int main(void) {
    const char *vmu_path = "test_maple_vmu.bin";
    remove(vmu_path);
    char env[512];
    snprintf(env, sizeof env, "ILLBLEED_VMU=%s", vmu_path);
    _putenv(env);
    _putenv("ILLBLEED_JUMPPACK=1");
    _putenv("ILLBLEED_WINDOW=0");   /* headless: host input off (checked at the end) */
    _putenv("ILLBLEED_HOST_INPUT=");

    C = (sh4_ctx *)calloc(1, sizeof *C);
    if (!C || sh4_mem_init(C) != 0) return 1;
    maple_init(C);

    /* ---- 0: a fresh card's date is UTC in every host time zone ----
     * The game reads the format date at boot, so a time-zone-dependent date
     * makes guest RAM differ between players: 1.0.0's setup boot check failed
     * outside the zone its reference was recorded in.  1000000000 is
     * 2001-09-09 01:46:40 UTC, a Sunday (10:46 in JST, Saturday 18:46 in PDT). */
    {
        static const uint8_t want[8] = {0x20, 0x01, 0x09, 0x09, 0x01, 0x46, 0x40, 6};
        static const char *zones[] = {"TZ=JST-9", "TZ=PST8PDT", "TZ=NST3:30NDT", "TZ=UTC0"};
        static uint8_t img[VMU_TEST_IMAGE_SIZE];
        _putenv("ILLBLEED_RTC=1000000000");
        for (size_t z = 0; z < sizeof zones / sizeof zones[0]; z++) {
            _putenv(zones[z]);
            _tzset();
            vmu_format(img);
            char what[64];
            snprintf(what, sizeof what, "format date, %s", zones[z]);
            check_bytes(what, img + 255 * 512 + 0x30, want, 8);
        }
        _putenv("ILLBLEED_RTC=");
        /* unpinned (0.5.8): the clocks count the host's local time, DST
         * included (aica.c sh4rt_local_offset / sh4rt_host_clock) */
        static const long long off_sep[] = {9 * 3600, -7 * 3600, -(2 * 3600 + 1800), 0};   /* 2001-09-09: summer time */
        static const long long off_jan[] = {9 * 3600, -8 * 3600, -(3 * 3600 + 1800), 0};   /* 2001-01-09 */
        for (size_t z = 0; z < sizeof zones / sizeof zones[0]; z++) {
            _putenv(zones[z]);
            _tzset();
            long long a = (long long)sh4rt_local_offset(1000000000), b = (long long)sh4rt_local_offset(979000000);
            if (a != off_sep[z] || b != off_jan[z])
                fprintf(stderr, "FAIL local offset, %s: %lld / %lld, want %lld / %lld\n", zones[z], a, b, off_sep[z], off_jan[z]);
            CHECK(a == off_sep[z] && b == off_jan[z]);
            long long t0 = (long long)time(NULL), h = (long long)sh4rt_host_clock(), t1 = (long long)time(NULL);
            CHECK(h >= t0 + sh4rt_local_offset(t0) && h <= t1 + sh4rt_local_offset(t1));
        }
        _putenv("TZ=");
        _tzset();
    }

    maple_cond pad ={0xFFFF & ~((1u << 2) | (1u << 3) | (1u << 6)),  /* A, Start, Left */
                      0x40, 0xC0, 0x10, 0xF0, 0x80, 0x80};
    maple_set_pad_override(0, &pad);

    /* driver setup as mpdrv_init does it */
    sh4_write32(C, REG_MDAPRO, 0x615540FFu);
    sh4_write32(C, REG_MDTSEL, 0);
    sh4_write32(C, REG_MSYS, 50000u << 16);
    sh4_write32(C, REG_MDEN, 1);
    CHECK_EQ(sh4_read32(C, REG_MDEN), 1);

    /* ---- 1: DEVINFO on all ports, NOPs, GETCOND on port A, sockets ---- */
    {
        uint32_t fn_ctrl = be(FN_CONTROLLER);
        tbl_begin();
        tbl_frame(0, 0x01, 0x20, RX(0), NULL, 0);
        tbl_pattern(0, 7);   /* NOPs, as mpdrv_insertnop writes them */
        tbl_pattern(0, 7);
        tbl_frame(1, 0x01, 0x60, RX(1), NULL, 0);
        tbl_frame(2, 0x01, 0xA0, RX(2), NULL, 0);
        tbl_frame(3, 0x01, 0xE0, RX(3), NULL, 0);
        tbl_frame(0, 0x09, 0x20, RX(4), &fn_ctrl, 1);
        tbl_frame(0, 0x01, 0x01, RX(5), NULL, 0);   /* VMU, socket 1 */
        tbl_frame(0, 0x01, 0x02, RX(6), NULL, 0);   /* Jump Pack, socket 2 */
        tbl_frame(0, 0x01, 0x04, RX(7), NULL, 0);   /* socket 3: empty */
        tbl_frame(0, 0x02, 0x01, RX(8), NULL, 0);   /* ALLINFO to the VMU */
        tbl_end();
        tbl_frame(0, 0x01, 0x20, RX(9), NULL, 0);   /* after the last entry: not sent */
        run_dma();

        /* controller DEVINFO: code 05, to the host (00), from 0x23 (root +
         * sockets 1 and 2 occupied), 28 words */
        CHECK_EQ(rx_word(RX(0), 0), 0x1C230005u);
        uint8_t exp[112];
        static const uint8_t fd_ctrl[12] = {0x00, 0x0F, 0x06, 0xFE};
        devinfo_expect(exp, FN_CONTROLLER, fd_ctrl, "Dreamcast Controller", 0x01AE, 0x01F4);
        check_bytes("controller DEVINFO", ram(RX(0)) + 4, exp, 112);

        CHECK_EQ(rx_word(RX(1), 0), 0xFFFFFFFFu);
        CHECK_EQ(rx_word(RX(2), 0), 0xFFFFFFFFu);
        CHECK_EQ(rx_word(RX(3), 0), 0xFFFFFFFFu);

        /* GETCOND: code 08, 3 words: function, buttons (LE), R, L, X, Y, X2, Y2 */
        CHECK_EQ(rx_word(RX(4), 0), 0x03230008u);
        static const uint8_t cond[12] = {0x00, 0x00, 0x00, 0x01, 0xB3, 0xFF, 0x40, 0xC0,
                                         0x10, 0xF0, 0x80, 0x80};
        check_bytes("GETCOND", ram(RX(4)) + 4, cond, 12);

        CHECK_EQ(rx_word(RX(5), 0), 0x1C010005u);
        static const uint8_t fd_vmu[12] = {0x7E, 0x7E, 0x3F, 0x40, 0x00, 0x05, 0x10, 0x00,
                                           0x00, 0x0F, 0x41, 0x00};
        devinfo_expect(exp, FN_STORAGE | FN_LCD | FN_CLOCK, fd_vmu, "Visual Memory", 0x007C, 0x0082);
        check_bytes("VMU DEVINFO", ram(RX(5)) + 4, exp, 112);

        CHECK_EQ(rx_word(RX(6), 0), 0x1C020005u);
        static const uint8_t fd_vib[12] = {0x01, 0x01, 0x00, 0x00};
        devinfo_expect(exp, FN_VIB, fd_vib, "Puru Puru Pack", 0x00C8, 0x0640);
        check_bytes("Jump Pack DEVINFO", ram(RX(6)) + 4, exp, 112);

        CHECK_EQ(rx_word(RX(7), 0), 0xFFFFFFFFu);

        CHECK_EQ(rx_word(RX(8), 0), 0x30010006u);   /* ALLINFO: 48 words */
        devinfo_expect(exp, FN_STORAGE | FN_LCD | FN_CLOCK, fd_vmu, "Visual Memory", 0x007C, 0x0082);
        check_bytes("VMU ALLINFO head", ram(RX(8)) + 4, exp, 112);

        CHECK_EQ(rx_word(RX(9), 0), 0xCCCCCCCCu);   /* untouched */
    }

    /* ---- 2: VMU media info and the formatted system block / FAT ---- */
    {
        uint32_t minfo[2] = {be(FN_STORAGE), 0};
        uint32_t rd255[2] = {be(FN_STORAGE), be(255)};
        uint32_t rd254[2] = {be(FN_STORAGE), be(254)};
        uint32_t rd253[2] = {be(FN_STORAGE), be(253)};
        tbl_begin();
        tbl_frame(0, 0x0A, 0x01, RX(0), minfo, 2);
        tbl_frame(0, 0x0B, 0x01, RX(1), rd255, 2);
        tbl_frame(0, 0x0B, 0x01, RX(2), rd254, 2);
        tbl_frame(0, 0x0B, 0x01, RX(3), rd253, 2);
        tbl_end();
        run_dma();

        CHECK_EQ(rx_word(RX(0), 0), 0x07010008u);
        static const uint8_t mi[28] = {0x00, 0x00, 0x00, 0x02,
                                       0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xFE, 0x00,
                                       0x01, 0x00, 0xFD, 0x00, 0x0D, 0x00, 0x00, 0x00,
                                       0xC8, 0x00, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00};
        check_bytes("GETMINFO", ram(RX(0)) + 4, mi, 28);

        /* BREAD: code 08, 130 words: function, location, 512 bytes */
        CHECK_EQ(rx_word(RX(1), 0), 0x82010008u);
        static const uint8_t loc255[8] = {0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0xFF};
        check_bytes("BREAD 255 head", ram(RX(1)) + 4, loc255, 8);
        const uint8_t *sys = ram(RX(1)) + 12;
        uint8_t magic[16];
        memset(magic, 0x55, 16);
        check_bytes("system block magic", sys, magic, 16);
        static const uint8_t geo[24] = {0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xFE, 0x00,
                                        0x01, 0x00, 0xFD, 0x00, 0x0D, 0x00, 0x00, 0x00,
                                        0xC8, 0x00, 0x1F, 0x00, 0x00, 0x00, 0x80, 0x00};
        check_bytes("system block layout", sys + 0x40, geo, 24);
        CHECK(sys[0x30] == 0x20);            /* BCD century */
        CHECK(sys[0x32] >= 0x01 && sys[0x32] <= 0x12);

        CHECK_EQ(rx_word(RX(2), 0), 0x82010008u);
        const uint8_t *fat = ram(RX(2)) + 12;
        int fat_ok = 1;
        for (unsigned b = 0; b < 256; b++) {
            uint16_t e = le16(fat + b * 2), want;
            if (b == 255 || b == 254 || b == 241) want = 0xFFFA;
            else if (b >= 242 && b <= 253) want = (uint16_t)(b - 1);
            else want = 0xFFFC;
            if (e != want) {
                fprintf(stderr, "FAIL FAT[%u] = 0x%04X, expected 0x%04X\n", b, e, want);
                fat_ok = 0;
                break;
            }
        }
        CHECK(fat_ok);

        uint8_t zero[512];
        memset(zero, 0, sizeof zero);
        check_bytes("empty directory block", ram(RX(3)) + 12, zero, 512);
    }

    /* ---- 3: BWRITE (4 phases) + GETLERR + BREAD round trip on block 10 ---- */
    uint8_t pattern[512];
    for (int i = 0; i < 512; i++) pattern[i] = (uint8_t)(i * 7 + 3);
    {
        tbl_begin();
        for (int ph = 0; ph < 4; ph++) {
            uint32_t d[2 + 32];
            d[0] = be(FN_STORAGE);
            d[1] = be(((uint32_t)ph << 16) | 10u);
            memcpy(&d[2], pattern + ph * 128, 128);
            tbl_frame(0, 0x0C, 0x01, RX(ph), d, 34);
        }
        uint32_t lerr[2] = {be(FN_STORAGE), be((4u << 16) | 10u)};
        tbl_frame(0, 0x0D, 0x01, RX(4), lerr, 2);
        uint32_t rd[2] = {be(FN_STORAGE), be(10)};
        tbl_frame(0, 0x0B, 0x01, RX(5), rd, 2);
        uint32_t bad[2] = {be(FN_STORAGE), be(300)};   /* past the card */
        tbl_frame(0, 0x0B, 0x01, RX(6), bad, 2);
        uint32_t lcd[2 + 48];
        lcd[0] = be(FN_LCD);
        lcd[1] = 0;
        memset(&lcd[2], 0xA5, 192);
        tbl_frame(0, 0x0C, 0x01, RX(7), lcd, 50);
        uint32_t clk[2] = {be(FN_CLOCK), 0};
        tbl_frame(0, 0x0B, 0x01, RX(8), clk, 2);
        tbl_frame(0, 0x20, 0x01, RX(9), NULL, 0);      /* unknown command */
        uint32_t vib[2] = {be(FN_VIB), 0};
        ((uint8_t *)&vib[1])[0] = 0x11;   /* unit 1, continuous */
        ((uint8_t *)&vib[1])[1] = 0x30;   /* power +3 */
        ((uint8_t *)&vib[1])[2] = 0x1A;
        tbl_frame(0, 0x0E, 0x02, RX(10), vib, 2);
        uint32_t stop[2] = {be(FN_VIB), 0};
        tbl_frame(0, 0x0E, 0x02, RX(11), stop, 2);
        uint32_t ctrl_on_vmu = be(FN_CONTROLLER);
        tbl_frame(0, 0x09, 0x01, RX(12), &ctrl_on_vmu, 1);   /* wrong function */
        tbl_pattern(0, 3);    /* reset pattern: no response */
        tbl_end();
        run_dma();

        for (int ph = 0; ph < 4; ph++) CHECK_EQ(rx_word(RX(ph), 0), 0x00010007u);
        CHECK_EQ(rx_word(RX(4), 0), 0x00010007u);
        CHECK_EQ(rx_word(RX(5), 0), 0x82010008u);
        static const uint8_t loc10[8] = {0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0A};
        check_bytes("BREAD 10 head", ram(RX(5)) + 4, loc10, 8);
        check_bytes("BREAD 10 data", ram(RX(5)) + 12, pattern, 512);
        CHECK_EQ(rx_word(RX(6), 0) & 0x00FFFFFFu, 0x000100FBu);   /* file error */
        CHECK_EQ(rx_word(RX(7), 0), 0x00010007u);
        CHECK_EQ(rx_word(RX(8), 0), 0x03010008u);           /* clock: function + 8 bytes */
        CHECK(le16(ram(RX(8)) + 8) >= 2024);
        CHECK_EQ(rx_word(RX(9), 0), 0x000100FDu);
        CHECK_EQ(rx_word(RX(10), 0), 0x00020007u);
        CHECK_EQ(rx_word(RX(11), 0), 0x00020007u);
        CHECK_EQ(rx_word(RX(12), 0), 0x000100FEu);
    }

    /* the image file holds the write, and survives a restart */
    {
        FILE *f = fopen(vmu_path, "rb");
        CHECK(f != NULL);
        if (f) {
            static uint8_t img[131072];
            size_t n = fread(img, 1, sizeof img, f);
            fclose(f);
            CHECK_EQ(n, 131072);
            check_bytes("image file block 10", img + 10 * 512, pattern, 512);
            uint8_t magic[16];
            memset(magic, 0x55, 16);
            check_bytes("image file system block", img + 255 * 512, magic, 16);
        }
        maple_shutdown();
        maple_init(C);
        sh4_write32(C, REG_MDEN, 1);
        uint32_t rd[2] = {be(FN_STORAGE), be(10)};
        tbl_begin();
        tbl_frame(0, 0x0B, 0x01, RX(0), rd, 2);
        tbl_end();
        run_dma();
        check_bytes("BREAD 10 after reopen", ram(RX(0)) + 12, pattern, 512);
    }

    /* DMA disabled: SB_MDST=1 does nothing */
    {
        sh4_write32(C, REG_MDEN, 0);
        tbl_begin();
        tbl_frame(0, 0x01, 0x20, RX(0), NULL, 0);
        tbl_end();
        sh4_write32(C, REG_MDSTAR, TABLE);
        sh4_write32(C, REG_MDST, 1);
        CHECK_EQ(rx_word(RX(0), 0), 0xCCCCCCCCu);
        CHECK_EQ(sh4_read32(C, REG_MDST), 0);
    }

    /* two memory cards (vmucards.h): port B gets a controller nobody presses
     * and card B1 in its socket 1, its own file beside A1's; A1 untouched */
    {
        const char *b1_path = "test_maple_vmu_b1.bin";   /* ILLBLEED_VMU's name + _b1 */
        remove(b1_path);
        g_hostopt.vmu_cards = 2;
        maple_shutdown();
        maple_init(C);
        sh4_write32(C, REG_MDEN, 1);
        uint32_t fn_ctrl = be(FN_CONTROLLER);
        tbl_begin();
        tbl_frame(1, 0x01, 0x60, RX(0), NULL, 0);           /* port B root */
        tbl_frame(1, 0x01, 0x41, RX(1), NULL, 0);           /* B1 */
        tbl_frame(1, 0x01, 0x42, RX(2), NULL, 0);           /* B2: empty */
        tbl_frame(2, 0x01, 0x80 | 0x20, RX(3), NULL, 0);    /* port C: nothing */
        tbl_frame(1, 0x09, 0x60, RX(4), &fn_ctrl, 1);       /* port B's pad: idle */
        for (int ph = 0; ph < 4; ph++) {
            uint32_t d[2 + 32];
            d[0] = be(FN_STORAGE);
            d[1] = be(((uint32_t)ph << 16) | 12u);
            memset(&d[2], 0x5A, 128);
            tbl_frame(1, 0x0C, 0x41, RX(5 + ph), d, 34);
        }
        tbl_end();
        run_dma();
        CHECK_EQ(rx_word(RX(0), 0), 0x1C614005u);   /* controller, socket 1 occupied (to the host at 0x40) */
        CHECK_EQ(rx_word(RX(1), 0), 0x1C414005u);   /* a VMU */
        CHECK_EQ(rx_word(RX(2), 0), 0xFFFFFFFFu);
        CHECK_EQ(rx_word(RX(3), 0), 0xFFFFFFFFu);
        static const uint8_t idle[12] = {0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0x00, 0x00, 0x80, 0x80, 0x80, 0x80};
        CHECK_EQ(rx_word(RX(4), 0), 0x03614008u);
        check_bytes("port B idle GETCOND", ram(RX(4)) + 4, idle, 12);
        for (int ph = 0; ph < 4; ph++) CHECK_EQ(rx_word(RX(5 + ph), 0), 0x00414007u);
        static uint8_t img[131072];
        FILE *f = fopen(b1_path, "rb");
        CHECK(f != NULL);
        if (f) {
            CHECK_EQ(fread(img, 1, sizeof img, f), 131072);
            fclose(f);
            uint8_t five[512];
            memset(five, 0x5A, sizeof five);
            check_bytes("B1 file block 12", img + 12 * 512, five, 512);
        }
        f = fopen(vmu_path, "rb");   /* A1 still has block 10's pattern, nothing at 12 */
        if (f) {
            fread(img, 1, sizeof img, f);
            fclose(f);
            check_bytes("A1 block 10 kept", img + 10 * 512, pattern, 512);
            CHECK_EQ(img[12 * 512], 0);
        }
        /* the write activity Settings > Saves checks before a backup */
        long long writes = 0, idle_vbl = -1;
        CHECK_EQ(vmu_unit_snapshot(1, img, &writes, &idle_vbl), 0);
        CHECK_EQ(writes, 4);
        CHECK(idle_vbl >= 0 && idle_vbl < 120);   /* just now: busy */
        {   /* a loaded state (vmu_state_io): both cards out and in, and neither counts as being written */
            char why[160];
            CHECK_EQ(vmu_cards_busy(), 1);   /* card B1's write alone */
            CHECK_EQ(sh4rt_ss_test_card_holds(1000), 1);      /* a quick save waits */
            CHECK_EQ(sh4rt_ss_test_card_holds(1000 + 1799), 1);
            CHECK_EQ(sh4rt_ss_test_card_holds(1000 + 1800), 0);   /* but not for ever */
            CHECK_EQ(sh4rt_ss_test_card_holds(500), 1);       /* a wait of another timeline: anew */
            CHECK(sh4rt_ss_section_test(vmu_state_io, NULL, why, sizeof why));
            CHECK_EQ(vmu_cards_busy(), 0);
            CHECK_EQ(sh4rt_ss_test_card_holds(501), 0);
            CHECK_EQ(card_answers_at(1), 0);
            CHECK_EQ(card_answers_at(0), 0);
            CHECK_EQ(maple_card_out_left(1), 58);
            maple_card_out(1, 0);
            CHECK_EQ(card_answers_at(1), 1);
            CHECK_EQ(card_answers_at(0), 0);
            maple_card_out(0, 0);
        }
        CHECK_EQ(img[12 * 512 + 7], 0x5A);
        CHECK_EQ(vmu_unit_snapshot(2, img, &writes, &idle_vbl), -1);   /* no card C1 */
        g_hostopt.vmu_cards = 1;
        maple_shutdown();
        remove(b1_path);
        maple_init(C);
        sh4_write32(C, REG_MDEN, 1);
        tbl_begin();
        tbl_frame(1, 0x01, 0x60, RX(0), NULL, 0);
        tbl_end();
        run_dma();
        CHECK_EQ(rx_word(RX(0), 0), 0xFFFFFFFFu);   /* one card again: port B empty */
        f = fopen(b1_path, "rb");
        CHECK(f == NULL);   /* and no B1 file made */
        if (f) fclose(f);
    }

    {   /* a load: the card pulled out and put in again (vmu_state_io), so the game reads it anew instead of
         * writing its old directory over newer saves; a card like the state's too (its directory can be older) */
        char why[160];
        CHECK_EQ(card_answers(), 1);
        for (int k = 0; k < 2; k++) {   /* the file's card, another card */
            CHECK(sh4rt_ss_section_test(vmu_state_io, k ? patch_card : NULL, why, sizeof why));
            int out = 0;
            while (out < 200 && !card_answers()) out++;
            CHECK_EQ(out, 60);
            CHECK_EQ(card_answers(), 1);
        }
        _putenv("ILLBLEED_LOADSTATE_VMU=1");   /* the state's card written to the file: it is the game's own */
        CHECK(sh4rt_ss_section_test(vmu_state_io, patch_card, why, sizeof why));
        CHECK_EQ(card_answers(), 1);
        CHECK(sh4rt_ss_section_test(vmu_state_io, patch_card, why, sizeof why));   /* and back */
        _putenv("ILLBLEED_LOADSTATE_VMU=");
        /* a load ends a count of the timeline before; the section is the bytes it was, count or not */
        g_sec_len = 0;
        CHECK(sh4rt_ss_section_test(vmu_state_io, note_len, why, sizeof why));
        size_t plain = g_sec_len;
        maple_card_out(0, 30);
        CHECK(sh4rt_ss_section_test(vmu_state_io, note_len, why, sizeof why));
        CHECK_EQ(g_sec_len, plain);
        CHECK_EQ(maple_card_out_left(0), 60);   /* the load's own, not 90 */
        maple_card_out(0, 0);
        CHECK_EQ(card_answers(), 1);
    }

    {   /* host input in headless runs (maple_input.c): a test's guest never
         * sees the real pad or keyboard of the person at the machine */
        CHECK_EQ(maple_host_input_policy(NULL, NULL), 1);    /* a window: the player's pad */
        CHECK_EQ(maple_host_input_policy("1", NULL), 1);
        CHECK_EQ(maple_host_input_policy("0", NULL), 0);     /* headless */
        CHECK_EQ(maple_host_input_policy("0", ""), 0);
        CHECK_EQ(maple_host_input_policy("0", "1"), 1);      /* ILLBLEED_HOST_INPUT=1 overrides */
        CHECK_EQ(maple_host_input_policy(NULL, "0"), 0);     /* ... and =0 */
        CHECK_EQ(maple_host_input_policy("1", "0"), 0);
        /* one definition of headless, spaces ignored (review round 2 N13) */
        CHECK_EQ(sh4rt_headless_value("0"), 1);
        CHECK_EQ(sh4rt_headless_value("0 "), 1);             /* cmd.exe: set ILLBLEED_WINDOW=0 && ... */
        CHECK_EQ(sh4rt_headless_value(" 0\t"), 1);
        CHECK_EQ(sh4rt_headless_value(NULL), 0);
        CHECK_EQ(sh4rt_headless_value(""), 0);
        CHECK_EQ(sh4rt_headless_value("1"), 0);
        CHECK_EQ(sh4rt_headless_value("01"), 0);
        CHECK_EQ(maple_host_input_policy("0 ", NULL), 0);
        CHECK_EQ(sh4rt_headless(), 1);                       /* this test runs with ILLBLEED_WINDOW=0 */
        CHECK_EQ(maple_input_host_enabled(), 0);             /* this test runs with ILLBLEED_WINDOW=0 */
        host_pad hp;
        memset(&hp, 0xAB, sizeof hp);
        CHECK_EQ(maple_input_xinput(&hp), 0);                /* even with a pad plugged in */
        CHECK_EQ(hp.connected, 0);
        CHECK_EQ(hp.buttons, 0);
    }

    maple_shutdown();
    remove(vmu_path);
    sh4_mem_shutdown(C);
    free(C);
    printf("test_maple: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
