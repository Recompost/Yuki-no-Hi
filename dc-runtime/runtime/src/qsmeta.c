/* Quick-save pictures and labels (qsmeta.h). */
#include "qsmeta.h"
#include "gamedesc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static const char k_magic[8] = {'S', 'B', 'Q', 'T', 'H', 'M', 'B', '1'};
#define HDR_BYTES (8 + 4 + 4 + 8 + 8 + 8 + 64)

/* taken by qs_meta_capture, waiting for the save (emulation thread only) */
static qs_meta *g_pending;

void qs_meta_capture(sh4_ctx *c) {
    qs_meta *m = g_pending ? g_pending : (qs_meta *)malloc(sizeof *m);
    if (!m) return;
    g_pending = NULL;
    memset(m, 0, offsetof(qs_meta, px));
    m->time = (int64_t)time(NULL);
    if (c) game_area_name(c, m->area, sizeof m->area);
    if (pvr_thumb_grab(m->px, QS_THUMB_W, QS_THUMB_H)) {
        m->w = QS_THUMB_W;
        m->h = QS_THUMB_H;
    }
    g_pending = m;
    fprintf(stderr, "[qsmeta] quick save picture %s, area \"%s\"\n", m->w ? "taken" : "not available", m->area);
}

qs_meta *qs_meta_take(uint64_t vblank, uint64_t cycles) {
    qs_meta *m = g_pending;
    g_pending = NULL;
    if (m) {
        m->vblank = vblank;
        m->cycles = cycles;
    }
    return m;
}

void qs_meta_path(const char *state_path, char *out, size_t cap) { snprintf(out, cap, "%s.thumb", state_path); }

static void qs_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void qs_put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t qs_get32(const uint8_t *p) { uint32_t v = 0; for (int i = 3; i >= 0; i--) v = v << 8 | p[i]; return v; }
static uint64_t qs_get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

static int replace_file(const char *from, const char *to) {
#ifdef _WIN32
    for (int attempt = 0; attempt < 5; attempt++) {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return 1;
        Sleep(40);   /* a virus scanner or a preview holding it for a moment */
    }
    return 0;
#else
    return rename(from, to) == 0;
#endif
}

int qs_meta_write(const char *state_path, const qs_meta *m) {
    char path[1100], tmp[1110];
    qs_meta_path(state_path, path, sizeof path);
    if (!m) {
        remove(path);
        return 0;
    }
    uint32_t w = m->w == QS_THUMB_W && m->h == QS_THUMB_H ? m->w : 0, h = w ? m->h : 0;
    size_t n = HDR_BYTES + (size_t)w * h * 3;
    uint8_t *b = (uint8_t *)malloc(n);
    if (!b) return 0;
    memcpy(b, k_magic, 8);
    qs_put32(b + 8, w);
    qs_put32(b + 12, h);
    qs_put64(b + 16, m->vblank);
    qs_put64(b + 24, m->cycles);
    qs_put64(b + 32, (uint64_t)m->time);
    memset(b + 40, 0, 64);
    memcpy(b + 40, m->area, strnlen(m->area, 63));
    uint8_t *d = b + HDR_BYTES;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint32_t p = m->px[i];
        *d++ = (uint8_t)(p >> 16);
        *d++ = (uint8_t)(p >> 8);
        *d++ = (uint8_t)p;
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(b, 1, n, f) == n;
    if (f && fclose(f) != 0) ok = 0;
    free(b);
    if (ok) ok = replace_file(tmp, path);
    if (!ok) {
        remove(tmp);
        remove(path);   /* never an older save's picture beside this state */
        fprintf(stderr, "[qsmeta] cannot write %s\n", path);
    }
    return ok;
}

int qs_meta_read(const char *state_path, qs_meta *m) {
    uint64_t sv, sc;
    if (!sh4rt_ss_peek(state_path, &sv, &sc)) return 0;
    char path[1100];
    qs_meta_path(state_path, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t h[HDR_BYTES];
    int ok = fread(h, 1, sizeof h, f) == sizeof h && !memcmp(h, k_magic, 8);
    uint32_t w = ok ? qs_get32(h + 8) : 0, hh = ok ? qs_get32(h + 12) : 0;
    if (ok && !((w == QS_THUMB_W && hh == QS_THUMB_H) || (w == 0 && hh == 0))) ok = 0;
    if (ok && (qs_get64(h + 16) != sv || qs_get64(h + 24) != sc)) ok = 0;   /* another save's sidecar */
    if (ok) {
        memset(m, 0, offsetof(qs_meta, px));
        m->vblank = sv;
        m->cycles = sc;
        m->time = (int64_t)qs_get64(h + 32);
        memcpy(m->area, h + 40, 63);
        m->area[63] = 0;
        m->w = w;
        m->h = hh;
        size_t n = (size_t)w * hh * 3;
        uint8_t *b = n ? (uint8_t *)malloc(n) : NULL;
        if (n && (!b || fread(b, 1, n, f) != n)) ok = 0;
        for (size_t i = 0; ok && i < (size_t)w * hh; i++)
            m->px[i] = 0xFF000000u | (uint32_t)b[3 * i] << 16 | (uint32_t)b[3 * i + 1] << 8 | b[3 * i + 2];
        free(b);
    }
    fclose(f);
    return ok;
}
