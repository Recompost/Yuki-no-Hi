/* D2's own menu sounds (ui_sound_d2.c): the COMMON.OSB parser on a synthetic
 * one-shot bank (all six installed, the lengths at 44.1 kHz, a descriptor not
 * as on the disc stays built-in, not a bank: nothing), then, given the game's
 * boot file (argv[1], extracted/files/1ST_READ.BIN: its disc image is found as
 * the game finds it), the loader on the player's own disc: all six are D2's.
 * Without a disc image the disc part reports SKIP and the test exits 77.
 * Nothing from the game is in this file.
 *
 * UI_SOUND_SAMPLES=<dir> writes the disc's six sounds as WAV files there (for
 * listening; outside the repository). */
#include "ui_sound.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif


static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_EQ(a, b) do { \
    long long a_ = (long long)(a), b_ = (long long)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

static const char *const k_names[UI_SND_COUNT] = {"move", "select", "back", "tick", "saved", "deny"};
#define MAXF (UI_SND_RATE * 4)

typedef struct { const uint8_t *p; uint32_t n; } mem;
static int mem_read(void *ctx, uint32_t off, uint32_t len, uint8_t *dst) {
    const mem *m = (const mem *)ctx;
    if (off > m->n || len > m->n - off) return -1;
    memcpy(dst, m->p + off, len);
    return 0;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* a bank shaped like COMMON.OSB: 172 requests, the five used with their
 * lengths at OCT -1 FNS 0, random ADPCM data */
static uint8_t *make_osb(uint32_t *size, int break_req64) {
    static const struct { int req, lea; } k[5] = {{64, 15999}, {68, 12000}, {69, 5792}, {70, 19455}, {84, 4223}};
    const uint32_t nreq = 172, desc = 0x10 + nreq * 4, data = desc + nreq * 0x20;
    uint32_t total = data;
    for (int i = 0; i < 5; i++) total += (uint32_t)(k[i].lea + 1) / 2 + 4;
    uint8_t *s = (uint8_t *)calloc(1, total);
    memcpy(s, "SOSB", 4);
    put32(s + 4, 1);
    put32(s + 12, nreq);
    uint32_t at = data, seed = 7;
    for (uint32_t r = 0; r < nreq; r++) {
        uint8_t *d = s + desc + r * 0x20;
        put32(s + 0x10 + 4 * r, desc + r * 0x20);
        memcpy(d, "SOSP", 4);
        d[5] = 1;
        put16(d + 10, 100);
        put32(d + 16, 15u << 11);   /* OCT -1 */
        for (int i = 0; i < 5; i++) {
            if (k[i].req != (int)r) continue;
            d[4] = (uint8_t)(at >> 16);
            put16(d + 6, at & 0xFFFF);
            put16(d + 10, (uint32_t)(k[i].lea - (break_req64 && r == 64)));
            for (int j = 0; j < (k[i].lea + 1) / 2; j++) {
                seed = seed * 1103515245u + 12345u;
                s[at + j] = (uint8_t)(seed >> 16);
            }
            at += (uint32_t)(k[i].lea + 1) / 2 + 4;
        }
    }
    *size = total;
    return s;
}

static void test_parser(void) {
    uint32_t n;
    char why[200];
    uint8_t *b = make_osb(&n, 0);
    mem m = {b, n};
    CHECK_EQ(ui_sound_d2_load(mem_read, &m, n, why, sizeof why), 6);
    for (int id = 0; id < UI_SND_COUNT; id++) CHECK(!strcmp(ui_sound_source(id), "game"));
    static int16_t pcm[MAXF];
    /* OCT -1 FNS 0 is 22,050 Hz: n samples are 2n - 1 frames at 44.1 kHz */
    CHECK_EQ(ui_sound_render(UI_SND_MOVE, pcm, MAXF), 2 * 5792 - 1);
    CHECK_EQ(ui_sound_render(UI_SND_SELECT, pcm, MAXF), 2 * 19455 - 1);
    CHECK_EQ(ui_sound_render(UI_SND_BACK, pcm, MAXF), 2 * 12000 - 1);
    CHECK_EQ(ui_sound_render(UI_SND_TICK, pcm, MAXF), 3087);   /* 70 ms of the move */
    CHECK_EQ(ui_sound_render(UI_SND_SAVED, pcm, MAXF), 2 * 15999 - 1);
    CHECK_EQ(ui_sound_render(UI_SND_DENY, pcm, MAXF), 2 * 4223 - 1);
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    free(b);
    /* one descriptor not as on the disc: that sound stays built-in */
    b = make_osb(&n, 1);
    m.p = b;
    m.n = n;
    CHECK_EQ(ui_sound_d2_load(mem_read, &m, n, why, sizeof why), 5);
    CHECK(strstr(why, "64") != NULL);
    CHECK(!strcmp(ui_sound_source(UI_SND_SAVED), "built-in"));
    CHECK(!strcmp(ui_sound_source(UI_SND_MOVE), "game"));
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    /* not a bank: nothing */
    memcpy(b, "SMLT", 4);
    CHECK_EQ(ui_sound_d2_load(mem_read, &m, n, why, sizeof why), 0);
    for (int id = 0; id < UI_SND_COUNT; id++) CHECK(!strcmp(ui_sound_source(id), "built-in"));
    /* a truncated bank: nothing read past its end */
    CHECK_EQ(ui_sound_d2_load(mem_read, &m, 64, why, sizeof why), 0);
    free(b);
}

static void write_wav(const char *dir, const char *name, const int16_t *pcm, uint32_t n) {
    char path[600];
    snprintf(path, sizeof path, "%s/d2_%s.wav", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); return; }
    uint32_t data = n * 2, v;
    uint16_t s;
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); s = 1; fwrite(&s, 2, 1, f);
    v = UI_SND_RATE; fwrite(&v, 4, 1, f); v = UI_SND_RATE * 2; fwrite(&v, 4, 1, f);
    s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f); fwrite(pcm, 2, n, f);
    fclose(f);
}

/* the player's disc: the loader's own thread reads COMMON.OSB; all six are D2's */
static int test_disc(const char *boot) {
    char img[1024];
    if (!boot || !*boot || hle_find_disc(boot, img, sizeof img) != 0 || gdrom_open(img) != 0) return 0;
    ui_sound_d2_start();
    int game = 0;
    for (int t = 0; t < 1000 && game < UI_SND_COUNT; t++) {   /* up to 10 s */
        game = 0;
        for (int id = 0; id < UI_SND_COUNT; id++) game += !strcmp(ui_sound_source(id), "game");
        if (game < UI_SND_COUNT) {
#ifdef _WIN32
            Sleep(10);
#endif
        }
    }
    CHECK_EQ(game, UI_SND_COUNT);
    static const uint32_t frames[UI_SND_COUNT] = {2 * 5792 - 1, 2 * 19455 - 1, 2 * 12000 - 1, 3087, 2 * 15999 - 1,
                                                  2 * 4223 - 1};
    static int16_t pcm[MAXF];
    const char *dir = getenv("UI_SOUND_SAMPLES");
    for (int id = 0; id < UI_SND_COUNT; id++) {
        uint32_t k = ui_sound_render(id, pcm, MAXF);
        int peak = 0;
        for (uint32_t i = 0; i < k; i++) peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
        CHECK_EQ(k, frames[id]);
        CHECK(peak > 1000 && peak < 32768 * 3 / 4);   /* audible, and about 10 dB below full scale at most */
        printf("  %-6s %6u frames, peak %5d\n", k_names[id], k, peak);
        if (dir && *dir) write_wav(dir, k_names[id], pcm, k);
    }
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    gdrom_close();
    return 1;
}

int main(int argc, char **argv) {
    test_parser();
    int disc = test_disc(argc > 1 ? argv[1] : NULL);
    printf("test_ui_sound_d2: %d passed, %d failed%s\n", g_pass, g_fail, disc ? "" : " (SKIP: no D2 disc image)");
    if (g_fail) return 1;
    return disc ? 0 : 77;
}
