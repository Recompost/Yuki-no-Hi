/* Illbleed's own menu sounds for ui_sound.h, read from the player's disc at
 * start-up (nothing from the game is shipped or committed).
 *
 * Where they are: AMAZON/SAMPLE.MLT, a Katana sound "multi-unit" file
 * ("SMLT": +8 unit count; 0x20-byte unit entries from +0x20: type, bank,
 * sound-RAM address, size, file offset, file size).  Its first unit is
 * one-shot bank 0 ("SOSB": +12 request count, then a u32 offset per request
 * to a "SOSP" descriptor; +4 start address bits 23-16, +5 flags (bit 0
 * ADPCM), +6 start bits 15-0, relative to the bank; +8 loop start, +10 loop
 * end = length in samples; +16 pitch: OCT bits 14-11 signed, FNS bits 9-0).
 * Read the same way as BlueStingerRecomp's sosb.cpp (MIT) reads Blue
 * Stinger's; checked here against Illbleed's key-ons.  The driver keys a
 * request with the descriptor's registers and TL = curve[255 - base TL + 2 *
 * volume] (TL 10 for these).
 *
 * Which ones the game's menus play (headless runs with ILLBLEED_AICA_LOG=1,
 * each key-on matched to the press before it; findings skill, audio.md):
 *   request 30  cursor move (title Load Game ports, VISITOR STATUS, the
 *               save screen; pitch FNS 461, and 382 when B goes back a level)
 *   request 32  confirm (PRESS START, a memory-card port picked)
 *   request 42  a message box ("No game data found on Memory Card.", the
 *               save slot's question): used here for a refused action
 *   request 94  the save finished (on the card), about 0.9 s after the last A
 * The title and OPTIONS menus play nothing on cursor moves or on cancel.
 * Mapping: MOVE 30, SELECT 32, BACK 30 at the game's back pitch, TICK the
 * first 70 ms of 30 a little higher and 6 dB down, SAVED 94, DENY 42.  Each
 * descriptor must hold exactly the length and pitch seen in the game, or
 * that sound stays the built-in one (another disc or version).
 *
 * ADPCM: the AICA's (aica_voice.c av_fetch: predictor 0, step 127 at the
 * start); played at 44.1 kHz x 2^OCT x (1 + FNS / 1024) with linear
 * interpolation, as the AICA does. */
#include "ui_sound.h"
#include "sh4rt.h"
#include "gamedesc.h" /* a game with a source of its own (D2: its bank, ui_sound_d2.c) */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

typedef struct {
    int id, req;
    uint16_t lea;            /* the descriptor's length, as on Illbleed's disc */
    int desc_oct, desc_fns;  /* the descriptor's pitch, likewise */
    int oct, fns;            /* played at */
    int tl;                  /* the driver's TL for it */
    uint32_t max_frames;     /* 0: whole */
    int extra_q15;           /* on top of the TL */
} uisg_map;
static const uisg_map k_uisg_map[] = {
    {UI_SND_MOVE, 30, 8683, -1, 461, -1, 461, 10, 0, 32768},
    {UI_SND_SELECT, 32, 10766, -2, 0, -2, 0, 10, 0, 32768},
    {UI_SND_BACK, 30, 8683, -1, 461, -1, 382, 10, 0, 32768},
    {UI_SND_TICK, 30, 8683, -1, 461, -1, 523, 10, 3087 /* 70 ms */, 16384},
    {UI_SND_SAVED, 94, 4398, -2, 613, -2, 614, 11, 0, 32768},
    {UI_SND_DENY, 42, 24336, 0, 0, 0, 0, 10, 0, 32768},
};
#define UISG_N ((int)(sizeof k_uisg_map / sizeof k_uisg_map[0]))

static uint32_t uisg_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t uisg_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* the AICA's 4-bit ADPCM (aica_voice.c), low nibble first */
static void uisg_adpcm(const uint8_t *src, uint32_t n, int16_t *out) {
    static const int32_t step[8] = {230, 230, 230, 230, 307, 409, 512, 614};
    int32_t pred = 0, q = 127;
    for (uint32_t i = 0; i < n; i++) {
        unsigned code = (i & 1) ? src[i >> 1] >> 4 : src[i >> 1] & 15, mag = code & 7;
        int32_t d = (q * (int32_t)(2 * mag + 1)) >> 3;
        if (d > 0x7FFF) d = 0x7FFF;
        pred = (code & 8) ? pred - d : pred + d;
        pred = pred < -32768 ? -32768 : pred > 32767 ? 32767 : pred;
        q = (q * step[mag]) >> 8;
        q = q < 127 ? 127 : q > 24576 ? 24576 : q;
        out[i] = (int16_t)pred;
    }
}

/* decoded n samples at the AICA pitch (oct, fns) to 44.1 kHz; *out_n frames */
static int16_t *uisg_resample(const int16_t *in, uint32_t n, int oct, int fns, uint32_t max, uint32_t *out_n) {
    double step = ldexp(1.0 + fns / 1024.0, oct);
    uint32_t m = n > 1 ? (uint32_t)((double)(n - 1) / step) + 1 : n;
    if (max && m > max) m = max;
    int16_t *o = (int16_t *)malloc(m * sizeof *o);
    if (!o) return NULL;
    for (uint32_t i = 0; i < m; i++) {
        double p = i * step;
        uint32_t k = (uint32_t)p;
        double f = p - k;
        double a = in[k], b = k + 1 < n ? in[k + 1] : 0.0;
        o[i] = (int16_t)lrint(a + (b - a) * f);
    }
    /* the end faded: 20 ms when cut short, else 3 ms (no click if the
     * sample stops off zero) */
    uint32_t fade = max && m == max ? UI_SND_RATE / 50 : UI_SND_RATE * 3 / 1000;
    if (fade > m) fade = m;
    for (uint32_t i = 0; i < fade; i++) o[m - 1 - i] = (int16_t)((int32_t)o[m - 1 - i] * (int32_t)i / (int32_t)fade);
    *out_n = m;
    return o;
}

int ui_sound_game_load(int (*rd)(void *ctx, uint32_t off, uint32_t len, uint8_t *dst), void *ctx, uint32_t size, char *why,
                       size_t cap) {
    uint8_t h[0x20 + 16 * 0x20];
    if (why && cap) why[0] = 0;
#define FAIL(...) do { if (why && cap) snprintf(why, cap, __VA_ARGS__); return 0; } while (0)
    if (size < sizeof h || rd(ctx, 0, sizeof h, h) || memcmp(h, "SMLT", 4)) FAIL("not a sound multi-unit file (SMLT)");
    uint32_t units = uisg_le32(h + 8), bank = 0, bsize = 0;
    int found = 0;
    for (uint32_t u = 0; u < units && u < 16 && !found; u++) {
        const uint8_t *e = h + 0x20 + u * 0x20;
        if (memcmp(e, "SOSB", 4) || uisg_le32(e + 4) != 0) continue;
        bank = uisg_le32(e + 16);
        bsize = uisg_le32(e + 20);
        found = 1;
    }
    if (!found || bank > size || bsize > size - bank || bsize < 0x10 + 128 * 4) FAIL("no one-shot bank 0 (SOSB)");
    uint8_t bh[0x10 + 128 * 4];
    if (rd(ctx, bank, sizeof bh, bh) || memcmp(bh, "SOSB", 4)) FAIL("one-shot bank 0 unreadable");
    uint32_t nreq = uisg_le32(bh + 12);
    int installed = 0;
    char miss[96] = "";
    for (int k = 0; k < UISG_N; k++) {
        const uisg_map *m = &k_uisg_map[k];
        uint8_t d[0x20];
        uint32_t doff = (uint32_t)m->req < nreq && m->req < 128 ? uisg_le32(bh + 0x10 + 4 * m->req) : 0xFFFFFFFFu;
        int ok = doff <= bsize - sizeof d && !rd(ctx, bank + doff, sizeof d, d) && !memcmp(d, "SOSP", 4) && (d[5] & 1);
        uint32_t sa = 0, lea = 0;
        if (ok) {
            sa = (uint32_t)d[4] << 16 | uisg_le16(d + 6);
            lea = uisg_le16(d + 10);
            uint32_t pitch = uisg_le32(d + 16);
            int oct = (int)(pitch >> 11 & 15);
            oct = oct >= 8 ? oct - 16 : oct;
            ok = lea == m->lea && oct == m->desc_oct && (int)(pitch & 0x3FF) == m->desc_fns && sa <= bsize &&
                 (lea + 1) / 2 <= bsize - sa;
        }
        uint8_t *raw = ok ? (uint8_t *)malloc((lea + 1) / 2) : NULL;
        int16_t *pcm = raw ? (int16_t *)malloc(lea * sizeof *pcm) : NULL;
        if (pcm && !rd(ctx, bank + sa, (lea + 1) / 2, raw)) {
            uisg_adpcm(raw, lea, pcm);
            uint32_t on = 0;
            int16_t *o = uisg_resample(pcm, lea, m->oct, m->fns, m->max_frames, &on);
            int gain = (int)lrint(32768.0 * pow(2.0, -m->tl / 16.0) * m->extra_q15 / 32768.0);
            if (o && ui_sound_set(m->id, o, on, gain) == 0) installed++;
            else ok = 0;
            free(o);
        } else {
            ok = 0;
        }
        free(raw);
        free(pcm);
        if (!ok) snprintf(miss + strlen(miss), sizeof miss - strlen(miss), " %d", m->req);
    }
    if (installed < UISG_N && why && cap) snprintf(why, cap, "request(s)%s not as on Illbleed's disc", miss);
    return installed;
#undef FAIL
}

/* ---- the disc: ISO 9660 in the high-density area (as hle.c's boot_file_size) ---- */
static int uisg_dir_find(uint32_t lba, uint32_t size, const char *name, uint32_t *out_lba, uint32_t *out_size) {
    uint8_t s[2048];
    size_t nl = strlen(name);
    uint32_t nsec = size / 2048u + (size % 2048u != 0);
    if (nsec > 256u) nsec = 256u;   /* a damaged size must not mean a million reads (AMAZON/ is 55) */
    for (uint32_t k = 0; k < nsec; k++) {
        if (gdrom_read_sectors(lba + 150 + k, 1, s, 0) != 0) return -1;
        for (uint32_t o = 0; o + 33 < 2048 && s[o]; o += s[o]) {
            uint8_t fl = s[o + 32];
            if (s[o] < 34u || 33u + fl > s[o] || o + s[o] > 2048u) break;
            const char *id = (const char *)s + o + 33;
            if (fl >= nl && !memcmp(id, name, nl) && (fl == nl || id[nl] == ';')) {
                *out_lba = uisg_le32(s + o + 2);
                *out_size = uisg_le32(s + o + 10);
                return 0;
            }
        }
    }
    return -1;
}

typedef struct { uint32_t lba, size; } uisg_file;
static int uisg_disc_read(void *ctx, uint32_t off, uint32_t len, uint8_t *dst) {
    const uisg_file *f = (const uisg_file *)ctx;
    if (off > f->size || len > f->size - off) return -1;
    uint8_t s[2048];
    while (len) {
        uint32_t sec = off / 2048u, in = off % 2048u, k = 2048u - in < len ? 2048u - in : len;
        if (gdrom_read_sectors(f->lba + 150 + sec, 1, s, 0) != 0) return -1;
        memcpy(dst, s + in, k);
        dst += k;
        off += k;
        len -= k;
    }
    return 0;
}

static void uisg_run(void) {
    const char *e = getenv("ILLBLEED_MENU_SOUND_SOURCE");   /* builtin: never read the disc (tests, A/B) */
    if (e && !strcmp(e, "builtin")) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (ILLBLEED_MENU_SOUND_SOURCE=builtin)\n");
        return;
    }
    uint8_t pvd[2048];
    uint32_t lba, size;
    uisg_file f;
    char why[160];
    if (!gdrom_is_open() || gdrom_read_sectors(GDROM_HD_START_FAD + 16, 1, pvd, 0) != 0 || pvd[0] != 1 ||
        memcmp(pvd + 1, "CD001", 5)) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (no game disc to read them from)\n");
        return;
    }
    if (uisg_dir_find(uisg_le32(pvd + 156 + 2), uisg_le32(pvd + 156 + 10), "AMAZON", &lba, &size) ||
        uisg_dir_find(lba, size, "SAMPLE.MLT", &f.lba, &f.size)) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (AMAZON/SAMPLE.MLT not on the disc)\n");
        return;
    }
    int n = ui_sound_game_load(uisg_disc_read, &f, f.size, why, sizeof why);
    if (n == UISG_N) fprintf(stderr, "[ui_sound] menu sounds: the game's own (SAMPLE.MLT one-shot bank 0)\n");
    else if (n) fprintf(stderr, "[ui_sound] menu sounds: the game's own, %d of %d built-in (%s)\n", UISG_N - n, UISG_N, why);
    else fprintf(stderr, "[ui_sound] menu sounds: built-in (%s)\n", why);
}

#ifdef _WIN32
static DWORD WINAPI uisg_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    uisg_run();
    return 0;
}
#endif

void ui_sound_game_start(void) {
    static int started;
    if (started) return;
    started = 1;
    if (game_ops()->ui_sound_start) {   /* the game's own source (D2: its bank, ui_sound_d2.c) */
        game_ops()->ui_sound_start();
        return;
    }
#ifdef _WIN32
    HANDLE t = CreateThread(NULL, 0, uisg_thread, NULL, 0, NULL);
    if (t) { CloseHandle(t); return; }
#endif
    uisg_run();
}
