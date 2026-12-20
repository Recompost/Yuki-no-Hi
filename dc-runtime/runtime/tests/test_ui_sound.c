/* Menu sounds (ui_sound.h): the built-in set, mixing into the device feed
 * (on top of the game's frames, saturating), the master volume, the off
 * setting (silence, the game's frames untouched), the frames added while the
 * game's queue is dry, one sound per burst of requests, the SAMPLE.MLT
 * parser on a synthetic file and, given the player's file (argv[1],
 * extracted/files/AMAZON/SAMPLE.MLT), on Illbleed's own.  Nothing here goes
 * near the AICA: the menu sounds never reach the guest.
 *
 * UI_SOUND_SAMPLES=<dir> also writes each sound as a WAV file there (the
 * built-in set, and the game's with argv[1]) for listening. */
#include "ui_sound.h"
#include "aica.h"
#include "hostopt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define AVAIL 1764u   /* a 40 ms device buffer */
#define MAXF (UI_SND_RATE * 4)

static int16_t L(uint32_t f) { return (int16_t)(f & 0xFFFFu); }
static int16_t R(uint32_t f) { return (int16_t)(f >> 16); }
static uint32_t pack(int l, int r) { return (uint16_t)(int16_t)l | (uint32_t)(uint16_t)(int16_t)r << 16; }

/* plays the device: each period (441 frames drained) asks ui_sound_output for
 * a dry queue; collects up to cap frames of what it handed the device */
static uint32_t drain_dry(uint32_t *out, uint32_t cap) {
    uint32_t got = 0, pad = 0, buf[AVAIL];
    for (int it = 0; it < 4000 && got < cap; it++) {
        uint32_t n = ui_sound_output(buf, 0, AVAIL - pad, pad, 1);
        for (uint32_t i = 0; i < n && got < cap; i++) out[got++] = buf[i];
        pad += n;
        pad = pad > 441 ? pad - 441 : 0;
        if (!n && !ui_sound_busy()) break;
    }
    return got;
}

static void write_wav(const char *dir, const char *prefix, const char *name, const int16_t *pcm, uint32_t n) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s_%s.wav", dir, prefix, name);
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

static void samples(const char *prefix) {
    const char *dir = getenv("UI_SOUND_SAMPLES");
    if (!dir || !*dir) return;
    static int16_t pcm[MAXF];
    for (int id = 0; id < UI_SND_COUNT; id++) write_wav(dir, prefix, k_names[id], pcm, ui_sound_render(id, pcm, MAXF));
    fprintf(stderr, "wrote the %s sounds to %s\n", prefix, dir);
}

static void test_builtin(void) {
    static int16_t pcm[MAXF];
    for (int id = 0; id < UI_SND_COUNT; id++) {
        ui_sound_set_builtin(id);
        CHECK(!strcmp(ui_sound_source(id), "built-in"));
        uint32_t n = ui_sound_render(id, pcm, MAXF);
        int peak = 0;
        for (uint32_t i = 0; i < n; i++) peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
        /* short, and soft: at most -12 dBFS at full volume */
        CHECK(n > UI_SND_RATE / 100 && n < UI_SND_RATE);
        CHECK(peak > 2000 && peak <= 8300);
        CHECK(abs(pcm[n - 1]) < 200);   /* ends near zero: no click */
    }
    CHECK_EQ(ui_sound_render(UI_SND_COUNT, pcm, MAXF), 0);
}

static void test_off(void) {
    g_hostopt.menu_sounds = 0;
    ui_sound_reset();
    ui_sound(UI_SND_SELECT);
    CHECK(!ui_sound_busy());
    uint32_t buf[AVAIL];
    for (uint32_t i = 0; i < AVAIL; i++) buf[i] = pack(1000 + (int)i, -1000 - (int)i);
    CHECK_EQ(ui_sound_output(buf, 300, AVAIL, 0, 1), 300);   /* nothing added while dry */
    for (uint32_t i = 0; i < AVAIL; i++) CHECK(buf[i] == pack(1000 + (int)i, -1000 - (int)i));
    /* switched off while one plays: it stops at once */
    g_hostopt.menu_sounds = 1;
    ui_sound(UI_SND_SELECT);
    CHECK_EQ(ui_sound_output(buf, 0, AVAIL, 0, 1), UI_SND_LEAD);
    g_hostopt.menu_sounds = 0;
    memset(buf, 0, sizeof buf);
    CHECK_EQ(ui_sound_output(buf, 0, AVAIL, 0, 1), 0);
    CHECK(!ui_sound_busy());
    g_hostopt.menu_sounds = 1;
}

static void test_dry_and_volume(void) {
    static uint32_t out[MAXF];
    static int16_t ref[MAXF];
    ui_sound_reset();
    g_audio_volume_q15 = 32768;
    for (int id = 0; id < UI_SND_COUNT; id++) {
        uint32_t rn = ui_sound_render(id, ref, MAXF);
        ui_sound(id);
        CHECK(ui_sound_busy());
        uint32_t n = drain_dry(out, MAXF);
        CHECK(n >= rn && n < rn + UI_SND_LEAD);   /* the whole sound, then it stops adding frames */
        int same = 1;
        for (uint32_t i = 0; i < rn; i++) same &= L(out[i]) == ref[i] && R(out[i]) == ref[i];
        for (uint32_t i = rn; i < n; i++) same &= out[i] == 0;
        CHECK(same);
        CHECK(!ui_sound_busy());
    }
    /* the master volume scales it */
    uint32_t rn = ui_sound_render(UI_SND_SELECT, ref, MAXF);
    g_audio_volume_q15 = 16384;
    ui_sound(UI_SND_SELECT);
    uint32_t n = drain_dry(out, MAXF);
    CHECK(n >= rn);
    int err = 0;
    for (uint32_t i = 0; i < rn; i++) {
        int d = abs(L(out[i]) - ref[i] / 2);
        err = d > err ? d : err;
    }
    CHECK(err <= 1);
    g_audio_volume_q15 = 0;   /* volume 0: silence */
    ui_sound(UI_SND_SELECT);
    n = drain_dry(out, MAXF);
    int nz = 0;
    for (uint32_t i = 0; i < n; i++) nz |= out[i] != 0;
    CHECK(!nz);
    g_audio_volume_q15 = 32768;
}

static void test_mix(void) {
    static int16_t ref[MAXF];
    uint32_t buf[AVAIL];
    ui_sound_reset();
    /* idle: the game's frames go through untouched */
    for (uint32_t i = 0; i < AVAIL; i++) buf[i] = pack(5000 - (int)i, (int)i - 5000);
    CHECK_EQ(ui_sound_output(buf, AVAIL, AVAIL, 0, 0), AVAIL);
    int same = 1;
    for (uint32_t i = 0; i < AVAIL; i++) same &= buf[i] == pack(5000 - (int)i, (int)i - 5000);
    CHECK(same);
    /* playing: added on top of the game's frames, both sides */
    ui_sound_render(UI_SND_DENY, ref, MAXF);
    ui_sound(UI_SND_DENY);
    for (uint32_t i = 0; i < AVAIL; i++) buf[i] = pack(1000, -1000);
    CHECK_EQ(ui_sound_output(buf, AVAIL, AVAIL, 0, 0), AVAIL);
    same = 1;
    for (uint32_t i = 0; i < AVAIL; i++) same &= L(buf[i]) == 1000 + ref[i] && R(buf[i]) == -1000 + ref[i];
    CHECK(same);
    /* not dry and the game short of frames: nothing added (the game's own
     * fade-out comes first) */
    CHECK_EQ(ui_sound_output(buf, 100, AVAIL, 0, 0), 100);
    /* saturates at 16 bits */
    ui_sound_reset();
    ui_sound(UI_SND_DENY);
    for (uint32_t i = 0; i < AVAIL; i++) buf[i] = pack(32767, -32768);
    ui_sound_output(buf, AVAIL, AVAIL, 0, 0);
    int ok = 1;
    for (uint32_t i = 0; i < AVAIL; i++)
        ok &= (ref[i] >= 0 ? L(buf[i]) == 32767 : L(buf[i]) == 32767 + ref[i]) &&
              (ref[i] <= 0 ? R(buf[i]) == -32768 : R(buf[i]) == -32768 + ref[i]);
    CHECK(ok);
    /* a queue already at the lead: nothing added */
    ui_sound_reset();
    ui_sound(UI_SND_MOVE);
    CHECK_EQ(ui_sound_output(buf, 0, AVAIL, UI_SND_LEAD, 1), 0);
    CHECK(ui_sound_busy());
    ui_sound_reset();
}

static void test_one_per_burst(void) {
    static uint32_t out[MAXF];
    static int16_t ref[MAXF];
    ui_sound_reset();
    uint32_t rn = ui_sound_render(UI_SND_BACK, ref, MAXF);
    ui_sound(UI_SND_MOVE);
    ui_sound(UI_SND_BACK);
    ui_sound(UI_SND_TICK);
    uint32_t n = drain_dry(out, MAXF);
    CHECK(n >= rn && n < rn + UI_SND_LEAD);
    int same = 1;
    for (uint32_t i = 0; i < rn; i++) same &= L(out[i]) == ref[i];
    CHECK(same);
    /* a MOVE repeated while the last one plays: the last one fades out in 3 ms */
    ui_sound(UI_SND_MOVE);
    uint32_t buf[AVAIL];
    memset(buf, 0, sizeof buf);
    ui_sound_output(buf, 0, AVAIL, 0, 1);
    ui_sound(UI_SND_MOVE);
    CHECK(drain_dry(out, MAXF) > 0);
    CHECK(!ui_sound_busy());
}

/* ---- the SAMPLE.MLT parser ---- */
typedef struct { const uint8_t *p; uint32_t n; } mem;
static int mem_read(void *ctx, uint32_t off, uint32_t len, uint8_t *dst) {
    const mem *m = (const mem *)ctx;
    if (off > m->n || len > m->n - off) return -1;
    memcpy(dst, m->p + off, len);
    return 0;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* a file like Illbleed's: SOSB bank 0 at 0x160 with the four requests used */
static uint8_t *make_mlt(uint32_t *size, int break_req94) {
    static const struct { int req, lea, oct, fns; } k[4] = {{30, 8683, -1, 461}, {32, 10766, -2, 0}, {42, 24336, 0, 0}, {94, 4398, -2, 613}};
    uint32_t bank = 0x160, desc = 0x10 + 128 * 4, data = desc + 128 * 0x40, total = data;
    for (int i = 0; i < 4; i++) total += (k[i].lea + 1) / 2 + 4;
    uint32_t n = bank + total;
    uint8_t *b = (uint8_t *)calloc(1, n);
    memcpy(b, "SMLT", 4);
    put32(b + 8, 1);
    memcpy(b + 0x20, "SOSB", 4);
    put32(b + 0x20 + 4, 0);
    put32(b + 0x20 + 16, bank);
    put32(b + 0x20 + 20, total);
    uint8_t *s = b + bank;
    memcpy(s, "SOSB", 4);
    put32(s + 12, 128);
    uint32_t at = data;
    uint32_t seed = 99;
    for (int r = 0; r < 128; r++) {
        uint8_t *d = s + desc + r * 0x40;
        put32(s + 0x10 + 4 * r, desc + r * 0x40);
        memcpy(d, "SOSP", 4);
        d[5] = 1;
        put16(d + 10, 100);
        for (int i = 0; i < 4; i++) {
            if (k[i].req != r) continue;
            d[4] = (uint8_t)(at >> 16);
            put16(d + 6, at & 0xFFFF);
            put16(d + 10, (uint32_t)(k[i].lea - (break_req94 && r == 94)));
            put32(d + 16, (uint32_t)(k[i].oct & 15) << 11 | (uint32_t)k[i].fns);
            for (int j = 0; j < (k[i].lea + 1) / 2; j++) {
                seed = seed * 1103515245u + 12345u;
                s[at + j] = (uint8_t)(seed >> 16);
            }
            at += (k[i].lea + 1) / 2 + 4;
        }
    }
    *size = n;
    return b;
}

static void test_parser(void) {
    uint32_t n;
    char why[200];
    uint8_t *b = make_mlt(&n, 0);
    mem m = {b, n};
    CHECK_EQ(ui_sound_game_load(mem_read, &m, n, why, sizeof why), 6);
    for (int id = 0; id < UI_SND_COUNT; id++) CHECK(!strcmp(ui_sound_source(id), "game"));
    static int16_t pcm[MAXF];
    /* request 30 at OCT -1 FNS 461: 8683 samples at 31,977 Hz = 11,974 frames at 44.1 kHz */
    CHECK_EQ(ui_sound_render(UI_SND_MOVE, pcm, MAXF), 11974);
    CHECK_EQ(ui_sound_render(UI_SND_TICK, pcm, MAXF), 3087);   /* 70 ms of it */
    CHECK_EQ(ui_sound_render(UI_SND_DENY, pcm, MAXF), 24336);  /* OCT 0: as stored */
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    free(b);
    /* one descriptor not as on the disc: that sound stays built-in */
    b = make_mlt(&n, 1);
    m.p = b;
    m.n = n;
    CHECK_EQ(ui_sound_game_load(mem_read, &m, n, why, sizeof why), 5);
    CHECK(strstr(why, "94") != NULL);
    CHECK(!strcmp(ui_sound_source(UI_SND_SAVED), "built-in"));
    CHECK(!strcmp(ui_sound_source(UI_SND_MOVE), "game"));
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    /* not a sound file: nothing */
    memcpy(b, "XMLT", 4);
    CHECK_EQ(ui_sound_game_load(mem_read, &m, n, why, sizeof why), 0);
    free(b);
}

/* the player's SAMPLE.MLT: all six are Illbleed's own */
static int test_game_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 0; }
    fclose(f);
    mem m = {b, (uint32_t)n};
    char why[200];
    CHECK_EQ(ui_sound_game_load(mem_read, &m, (uint32_t)n, why, sizeof why), 6);
    static int16_t pcm[MAXF];
    for (int id = 0; id < UI_SND_COUNT; id++) {
        uint32_t k = ui_sound_render(id, pcm, MAXF);
        int peak = 0;
        for (uint32_t i = 0; i < k; i++) peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
        CHECK(k > 1000 && peak > 1000 && peak < 32768 * 3 / 4);   /* about 10 dB below full scale at most */
    }
    samples("game");
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound_set_builtin(id);
    free(b);
    return 1;
}

/* menus only: with no menu open and focused, ui_sound() is ignored (an
 * in-game F5, a toast); a sound already playing when the menu closes (its
 * BACK) still plays to its end */
static void test_menu_gate(void) {
    static uint32_t out[MAXF];
    static int16_t ref[MAXF];
    ui_sound_reset();
    ui_sound_menu(0);
    CHECK(!ui_sound_menu_open());
    for (int id = 0; id < UI_SND_COUNT; id++) ui_sound(id);
    CHECK(!ui_sound_busy());
    uint32_t buf[AVAIL];
    for (uint32_t i = 0; i < AVAIL; i++) buf[i] = pack(700, -700);
    CHECK_EQ(ui_sound_output(buf, 0, AVAIL, 0, 1), 0);
    CHECK_EQ(ui_sound_output(buf, AVAIL, AVAIL, 0, 0), AVAIL);
    int same = 1;
    for (uint32_t i = 0; i < AVAIL; i++) same &= buf[i] == pack(700, -700);
    CHECK(same);
    /* the close: BACK asked while the menu is still up, then the menu goes */
    ui_sound_menu(1);
    CHECK(ui_sound_menu_open());
    uint32_t rn = ui_sound_render(UI_SND_BACK, ref, MAXF);
    ui_sound(UI_SND_BACK);
    ui_sound_menu(0);
    uint32_t n = drain_dry(out, MAXF);
    CHECK(n >= rn);
    same = 1;
    for (uint32_t i = 0; i < rn; i++) same &= L(out[i]) == ref[i];
    CHECK(same);
    ui_sound(UI_SND_SAVED);   /* in play again: nothing */
    CHECK(!ui_sound_busy());
    ui_sound_menu(1);
}

/* Sound while fast-forwarding (aica.h audio_out_ff_step, hostopt ff_audio):
 * the host output's gain falls to 0 within AUDIO_FF_FADE frames (~20 ms),
 * one step a frame, never back up while muted, and rises to unity as fast
 * after; at unity and not muted it stays (the frames are left alone) */
static void test_ff_fade(void) {
    int32_t g = 32768, prev = g;
    uint32_t n = 0;
    int mono = 1;
    while (g > 0 && n < 10 * AUDIO_FF_FADE) {
        g = audio_out_ff_step(g, 1);
        mono &= g < prev;
        prev = g;
        n++;
    }
    CHECK(mono);
    CHECK_EQ(g, 0);
    CHECK(n <= AUDIO_FF_FADE && n >= AUDIO_FF_FADE * 9 / 10);
    CHECK_EQ(audio_out_ff_step(0, 1), 0);
    n = 0;
    mono = 1;
    while (g < 32768 && n < 10 * AUDIO_FF_FADE) {
        g = audio_out_ff_step(g, 0);
        mono &= g > prev;
        prev = g;
        n++;
    }
    CHECK(mono);
    CHECK_EQ(g, 32768);
    CHECK(n <= AUDIO_FF_FADE && n >= AUDIO_FF_FADE * 9 / 10);
    CHECK_EQ(audio_out_ff_step(32768, 0), 32768);
    CHECK_EQ(g_hostopt.ff_audio, FFAUDIO_MUTED);   /* the default */
}

int main(int argc, char **argv) {
    test_ff_fade();
    g_hostopt.menu_sounds = 1;
    ui_sound_menu(1);   /* as with Settings open and focused */
    test_builtin();
    samples("builtin");
    test_off();
    test_dry_and_volume();
    test_mix();
    test_one_per_burst();
    test_parser();
    test_menu_gate();
    int game = argc > 1 && test_game_file(argv[1]);
    printf("test_ui_sound: %d passed, %d failed%s\n", g_pass, g_fail, game ? "" : " (no SAMPLE.MLT: the game's own not checked)");
    return g_fail ? 1 : 0;
}
