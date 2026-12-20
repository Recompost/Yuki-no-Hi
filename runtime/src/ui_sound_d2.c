/* D2's own menu sounds for ui_sound.h, read from the player's disc at
 * start-up (nothing from the game is shipped or committed).
 *
 * Where they are: COMMON.OSB in the disc's root directory (the same file,
 * byte for byte, on all four discs).  It is a bare Katana one-shot bank
 * ("SOSB": +12 request count (172), then a u32 offset per request to a
 * "SOSP" descriptor: +4 start address bits 23-16, +5 flags (bit 0 ADPCM),
 * +6 start bits 15-0, relative to the bank; +8 loop start, +10 loop end =
 * length in samples; +16 pitch: OCT bits 14-11 signed, FNS bits 9-0).  The
 * same layout as Illbleed's SAMPLE.MLT bank 0 (ui_sound_game.c) and Blue
 * Stinger's (BlueStingerRecomp sosb.cpp, MIT).  FIELD.MLT and BOSS.MLT only
 * name the banks (file offsets -1): the game loads COMMON.OSB itself as
 * one-shot bank 0 at sound RAM 0x18000, so a key-on's start address minus
 * 0x18000 is the request's start, and the game's sound id 0x100000nn is
 * bank 0 request nn (0x10000053 closes the quick item list: request 83).
 *
 * Which ones the game's menus play (headless runs from a card save with
 * ILLBLEED_AICA_LOG=keyon, each key-on matched to the press before it;
 * findings skill, d2.md "D2's menu sounds"):
 *   request 69  cursor move (title Load Game, the status screen's shelves,
 *               the save screen's Yes / No), TL 0
 *   request 70  confirm (title Load Game, Save, the memory card, the file), TL 0
 *   request 68  back (B in the status screen's Save/Load pages), TL 0
 *   request 84  refused: A on an item that cannot be used (the buzz), TL 8
 *   request 64  done: the card save (and the load) finished, 2 vblanks after
 *               the last block write, TL 0
 *   (request 85 the quick item list's cursor and opening and 83 its close,
 *   TL 6; 87 the Yes that starts a save or load; 28 a page opening: not used)
 * All are ADPCM at OCT -1 FNS 0 (22,050 Hz).  Mapping: MOVE 69, SELECT 70,
 * BACK 68, TICK the first 70 ms of 69 a little higher (FNS 43, the same step
 * as STILLBLEED's) and 6 dB down, SAVED 64, DENY 84.  Each descriptor must
 * hold exactly the length and pitch seen in the game, or that sound stays the
 * built-in one (another disc or version).
 *
 * ADPCM: the AICA's (aica_voice.c av_fetch: predictor 0, step 127 at the
 * start); played at 44.1 kHz x 2^OCT x (1 + FNS / 1024) with linear
 * interpolation, as the AICA does. */
#include "ui_sound.h"
#include "sh4rt.h"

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
    uint16_t lea;            /* the descriptor's length, as on D2's disc */
    int desc_oct, desc_fns;  /* the descriptor's pitch, likewise */
    int oct, fns;            /* played at */
    int tl;                  /* the game's TL for it */
    uint32_t max_frames;     /* 0: whole */
    int extra_q15;           /* on top of the TL */
} uisd2_map;
static const uisd2_map k_uisd2_map[] = {
    {UI_SND_MOVE, 69, 5792, -1, 0, -1, 0, 0, 0, 32768},
    {UI_SND_SELECT, 70, 19455, -1, 0, -1, 0, 0, 0, 32768},
    {UI_SND_BACK, 68, 12000, -1, 0, -1, 0, 0, 0, 32768},
    {UI_SND_TICK, 69, 5792, -1, 0, -1, 43, 0, 3087 /* 70 ms */, 16384},
    {UI_SND_SAVED, 64, 15999, -1, 0, -1, 0, 0, 0, 32768},
    {UI_SND_DENY, 84, 4223, -1, 0, -1, 0, 8, 0, 32768},
};
#define UISD2_N ((int)(sizeof k_uisd2_map / sizeof k_uisd2_map[0]))
#define UISD2_MAXREQ 1024u   /* COMMON.OSB has 172 */

static uint32_t uisd2_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t uisd2_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* the AICA's 4-bit ADPCM (aica_voice.c), low nibble first */
static void uisd2_adpcm(const uint8_t *src, uint32_t n, int16_t *out) {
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
static int16_t *uisd2_resample(const int16_t *in, uint32_t n, int oct, int fns, uint32_t max, uint32_t *out_n) {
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

int ui_sound_d2_load(int (*rd)(void *ctx, uint32_t off, uint32_t len, uint8_t *dst), void *ctx, uint32_t size, char *why,
                     size_t cap) {
    uint8_t h[16];
    if (why && cap) why[0] = 0;
#define FAIL(...) do { if (why && cap) snprintf(why, cap, __VA_ARGS__); return 0; } while (0)
    if (size < sizeof h || rd(ctx, 0, sizeof h, h) || memcmp(h, "SOSB", 4)) FAIL("not a one-shot bank (SOSB)");
    uint32_t nreq = uisd2_le32(h + 12);
    if (nreq == 0 || nreq > UISD2_MAXREQ || 16u + 4u * nreq > size) FAIL("one-shot bank: %u requests", nreq);
    int installed = 0;
    char miss[96] = "";
    for (int k = 0; k < UISD2_N; k++) {
        const uisd2_map *m = &k_uisd2_map[k];
        uint8_t d[0x20], o4[4];
        uint32_t doff = 0xFFFFFFFFu;
        if ((uint32_t)m->req < nreq && !rd(ctx, 16u + 4u * (uint32_t)m->req, 4, o4)) doff = uisd2_le32(o4);
        int ok = size >= sizeof d && doff <= size - sizeof d && !rd(ctx, doff, sizeof d, d) && !memcmp(d, "SOSP", 4) &&
                 (d[5] & 1);
        uint32_t sa = 0, lea = 0;
        if (ok) {
            sa = (uint32_t)d[4] << 16 | uisd2_le16(d + 6);
            lea = uisd2_le16(d + 10);
            uint32_t pitch = uisd2_le32(d + 16);
            int oct = (int)(pitch >> 11 & 15);
            oct = oct >= 8 ? oct - 16 : oct;
            ok = lea == m->lea && oct == m->desc_oct && (int)(pitch & 0x3FF) == m->desc_fns && sa <= size &&
                 (lea + 1) / 2 <= size - sa;
        }
        uint8_t *raw = ok ? (uint8_t *)malloc((lea + 1) / 2) : NULL;
        int16_t *pcm = raw ? (int16_t *)malloc(lea * sizeof *pcm) : NULL;
        if (pcm && !rd(ctx, sa, (lea + 1) / 2, raw)) {
            uisd2_adpcm(raw, lea, pcm);
            uint32_t on = 0;
            int16_t *o = uisd2_resample(pcm, lea, m->oct, m->fns, m->max_frames, &on);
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
    if (installed < UISD2_N && why && cap) snprintf(why, cap, "request(s)%s not as on D2's disc", miss);
    return installed;
#undef FAIL
}

/* ---- the disc: ISO 9660 in the high-density area (as hle.c's boot_file_size) ---- */
static int uisd2_dir_find(uint32_t lba, uint32_t size, const char *name, uint32_t *out_lba, uint32_t *out_size) {
    uint8_t s[2048];
    size_t nl = strlen(name);
    uint32_t nsec = size / 2048u + (size % 2048u != 0);
    if (nsec > 256u) nsec = 256u;   /* a damaged size must not mean a million reads */
    for (uint32_t k = 0; k < nsec; k++) {
        if (gdrom_read_sectors(lba + 150 + k, 1, s, 0) != 0) return -1;
        for (uint32_t o = 0; o + 33 < 2048 && s[o]; o += s[o]) {
            uint8_t fl = s[o + 32];
            if (s[o] < 34u || 33u + fl > s[o] || o + s[o] > 2048u) break;
            const char *id = (const char *)s + o + 33;
            if (fl >= nl && !memcmp(id, name, nl) && (fl == nl || id[nl] == ';')) {
                *out_lba = uisd2_le32(s + o + 2);
                *out_size = uisd2_le32(s + o + 10);
                return 0;
            }
        }
    }
    return -1;
}

typedef struct { uint32_t lba, size; } uisd2_file;
static int uisd2_disc_read(void *ctx, uint32_t off, uint32_t len, uint8_t *dst) {
    const uisd2_file *f = (const uisd2_file *)ctx;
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

static void uisd2_run(void) {
    const char *e = getenv("ILLBLEED_MENU_SOUND_SOURCE");   /* builtin: never read the disc (tests, A/B) */
    if (e && !strcmp(e, "builtin")) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (ILLBLEED_MENU_SOUND_SOURCE=builtin)\n");
        return;
    }
    uint8_t pvd[2048];
    uisd2_file f;
    char why[160];
    if (!gdrom_is_open() || gdrom_read_sectors(GDROM_HD_START_FAD + 16, 1, pvd, 0) != 0 || pvd[0] != 1 ||
        memcmp(pvd + 1, "CD001", 5)) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (no game disc to read them from)\n");
        return;
    }
    if (uisd2_dir_find(uisd2_le32(pvd + 156 + 2), uisd2_le32(pvd + 156 + 10), "COMMON.OSB", &f.lba, &f.size)) {
        fprintf(stderr, "[ui_sound] menu sounds: built-in (COMMON.OSB not on the disc)\n");
        return;
    }
    int n = ui_sound_d2_load(uisd2_disc_read, &f, f.size, why, sizeof why);
    if (n == UISD2_N) fprintf(stderr, "[ui_sound] menu sounds: the game's own (COMMON.OSB one-shot bank)\n");
    else if (n) fprintf(stderr, "[ui_sound] menu sounds: the game's own, %d of %d built-in (%s)\n", UISD2_N - n, UISD2_N, why);
    else fprintf(stderr, "[ui_sound] menu sounds: built-in (%s)\n", why);
}

#ifdef _WIN32
static DWORD WINAPI uisd2_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    uisd2_run();
    return 0;
}
#endif

void ui_sound_d2_start(void) {
    static int started;
    if (started) return;
    started = 1;
#ifdef _WIN32
    HANDLE t = CreateThread(NULL, 0, uisd2_thread, NULL, 0, NULL);
    if (t) { CloseHandle(t); return; }
#endif
    uisd2_run();
}
