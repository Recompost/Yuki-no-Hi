/* GPU (Vulkan) backend vs the software backend (the reference) on saved
 * render lists: test_ta's hand-built scenes (ctest) or game frames captured
 * with ILLBLEED_RLIST_DUMP=dir.
 *
 *   test_gpu [--check] [--scale N] [--tol T] [--out dir] [--cost] [--no-volumes] [--hw MASK] [--synthetic] [--present] <dir or .rlist>...
 *
 * --hw MASK sets loaded lists' frame.hw (the console's pixel rules, pvr.h
 * PVR_HW_*): 0 the released arithmetic, 0x3F all rules, for timing and
 * comparing them on the same captured frames.
 *
 * --present checks the presenter's display gamma (run_present).
 *
 * --oit-grow [--grow-mib M] grows the per-pixel lists with deferred renders in
 * flight (run_oit_grow).
 *
 * --synthetic adds generated scenes (perspective mipmapped floor, random
 * triangles with random state, intersecting translucency checked against a
 * per-pixel oracle, widescreen; see below), saved as .rlist into --out.
 * --cost times lists with per-pixel translucency against the same draws in
 * submission order, and lists with modifier volumes against the same without
 * them; --no-volumes drops loaded lists' modifier volumes (before / after).
 *
 * For every list: both backends at scale 1 (native) and, with --scale N > 1,
 * at N x (both the high-res pictures and their box reductions).  Reports per
 * channel max / mean absolute difference and the share of pixels with any
 * channel off by more than T (default 8), plus render times.  --check fails
 * when a native comparison has more than 1% of pixels beyond T (see the
 * report for why exact equality is not expected).  --out writes soft / gpu /
 * diff BMPs.  Without a Vulkan device it prints SKIP and exits 77 (ctest: skipped). */
#include "pvr.h"
#include "hostopt.h"   /* hostopt_gamma_lut, g_present_gamma (--present) */
#include "game.h"      /* g_sh4rt_game (--present: D2's uncapped sharp prescale) */
#include "picstrip.h"  /* --present: the bug report's picture strip */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static double now_ms(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
#else
#include <dirent.h>
#include <time.h>
static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
#endif

static int g_tol = 8;
static double g_check_pct = 1.0;   /* --check limit: % of pixels beyond the tolerance */
static const char *g_out;

typedef struct { int maxd; double mean; double pct; uint64_t n; } diffstat;

static diffstat compare(const uint32_t *a, const uint32_t *b, size_t n, uint32_t *diffimg) {
    diffstat s = {0, 0, 0, n};
    uint64_t sum = 0, over = 0;
    for (size_t i = 0; i < n; i++) {
        int pm = 0;
        for (int k = 0; k < 32; k += 8) {
            int d = abs((int)((a[i] >> k) & 255) - (int)((b[i] >> k) & 255));
            sum += (uint64_t)d;
            if (d > pm) pm = d;
        }
        if (pm > s.maxd) s.maxd = pm;
        if (pm > g_tol) over++;
        if (diffimg) {
            uint32_t v = (uint32_t)(pm * 4 > 255 ? 255 : pm * 4);
            diffimg[i] = 0xFF000000u | (pm > g_tol ? 0xFF0000u : 0) | v << 8 | (pm ? 0x40u : 0);
        }
    }
    s.mean = n ? (double)sum / (double)(n * 4) : 0;
    s.pct = n ? 100.0 * (double)over / (double)n : 0;
    return s;
}

static void write_rgba_bmp(const char *path, const uint32_t *rgba, uint32_t w, uint32_t h) {
    uint32_t *t = (uint32_t *)malloc((size_t)w * h * 4);
    if (!t) return;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint32_t c = rgba[i];
        t[i] = 0xFF000000u | (c & 255) << 16 | (c & 0xFF00u) | ((c >> 16) & 255);
    }
    pvr_write_bmp(path, t, (int)w, (int)h);
    free(t);
}

static const char *base_name(const char *p) {
    const char *b = p;
    for (const char *q = p; *q; q++)
        if (*q == '/' || *q == '\\') b = q + 1;
    return b;
}

static int g_fail, g_files;
static int g_cost;         /* --cost: time per-pixel translucency against submission order */
static int g_check_high;   /* --check also the N x comparison (synthetic widescreen / translucency scenes) */
static int g_novol;        /* --no-volumes: drop the modifier volumes of loaded lists (before / after) */
static long g_hw = -1;     /* --hw MASK: frame.hw of loaded lists (pvr.h PVR_HW_*; e.g. 0 against the console's rules) */
static unsigned g_scale = 1;
static double g_soft_ms, g_gpu_ms;
static double g_worst_pct;

/* --soft-only [--reps R]: the software backend alone, no Vulkan device needed:
 * per list the FNV-1a hash of the native picture (and with --scale N of the
 * N x picture, widescreen columns included) and the fastest of R renders, for
 * checking that a renderer change leaves every pixel as it was and timing it */
static int g_soft_only, g_reps = 1;
static uint64_t g_soft_hash = 14695981039346656037ull;
static uint64_t fnv_px(uint64_t h, const uint32_t *px, size_t n) {
    const uint8_t *b = (const uint8_t *)px;
    for (size_t i = 0; i < n * 4; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static void run_file_soft(const char *path) {
    pvr_rlist rl;
    if (!pvr_rlist_load(&rl, path)) { printf("%-28s cannot load\n", base_name(path)); g_fail++; return; }
    g_files++;
    if (g_novol) rl.nmvtris = 0;
    if (g_hw >= 0) rl.frame.hw = (uint32_t)g_hw;
    const uint32_t w = rl.frame.width, h = rl.frame.height;
    const uint32_t WH = w * g_scale + 2 * pvr_wide_pad(w, rl.frame.wide, g_scale);
    const size_t n = (size_t)w * h, N = (size_t)WH * h * g_scale;
    uint32_t *a = (uint32_t *)malloc(n * 4), *ah = g_scale > 1 ? (uint32_t *)malloc(N * 4) : NULL;
    if (!a || (g_scale > 1 && !ah)) abort();
    pvr_backend *soft = pvr_soft_backend();
    double best = 1e30;
    for (int r = 0; r < g_reps; r++) {
        double t0 = now_ms();
        if (g_scale > 1) soft->render_high(soft, &rl, g_scale, a, ah);
        else soft->render(soft, &rl, a);
        double t = now_ms() - t0;
        if (t < best) best = t;
    }
    uint64_t hn = fnv_px(14695981039346656037ull, a, n), hh = ah ? fnv_px(14695981039346656037ull, ah, N) : 0;
    g_soft_hash = fnv_px(g_soft_hash, a, n);
    if (ah) g_soft_hash = fnv_px(g_soft_hash, ah, N);
    g_soft_ms += best;
    printf("%-28s %4ux%-4u tris %6u draws %5u | native %016llx", base_name(path), w, h, rl.nverts / 3, rl.ndraws,
           (unsigned long long)hn);
    if (ah) printf(" %ux %016llx", g_scale, (unsigned long long)hh);
    printf(" | soft %7.2f ms\n", best);
    free(a);
    free(ah);
    pvr_rlist_free_loaded(&rl);
}

static void run_file(const char *path, pvr_backend *gpu, int check) {
    if (g_soft_only) { run_file_soft(path); return; }
    pvr_rlist rl;
    if (!pvr_rlist_load(&rl, path)) { printf("%-28s cannot load\n", base_name(path)); g_fail++; return; }
    g_files++;
    if (g_novol) rl.nmvtris = 0;
    if (g_hw >= 0) rl.frame.hw = (uint32_t)g_hw;
    uint32_t w = rl.frame.width, h = rl.frame.height;
    size_t n = (size_t)w * h;
    uint32_t *a = (uint32_t *)malloc(n * 4), *b = (uint32_t *)malloc(n * 4), *d = (uint32_t *)malloc(n * 4);
    if (!a || !b || !d) abort();
    pvr_backend *soft = pvr_soft_backend();
    double t0 = now_ms();
    soft->render(soft, &rl, a);
    double t1 = now_ms();
    pvr_vk_select_slot(PVR_VK_SCRATCH);
    int ok = gpu->render_high(gpu, &rl, 1, b, NULL);
    double t2 = now_ms();
    g_soft_ms += t1 - t0;
    g_gpu_ms += t2 - t1;
    if (!ok) { printf("%-28s GPU render failed\n", base_name(path)); g_fail++; goto done; }
    diffstat s = compare(a, b, n, g_out ? d : NULL);
    printf("%-28s %4ux%-4u tris %6u draws %5u tex %4u | 1x: max %3d mean %6.3f >%d %6.3f%% | soft %7.2f ms gpu %6.2f ms\n",
           base_name(path), w, h, rl.nverts / 3, rl.ndraws, rl.ntex, s.maxd, s.mean, g_tol, s.pct, t1 - t0, t2 - t1);
    if (s.pct > g_worst_pct) g_worst_pct = s.pct;
    if (check && s.pct > g_check_pct) {
        printf("  FAIL: more than %.1f%% of pixels differ by more than %d\n", g_check_pct, g_tol);
        g_fail++;
    }
    if (g_out) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s_soft.bmp", g_out, base_name(path));
        write_rgba_bmp(p, a, w, h);
        snprintf(p, sizeof p, "%s/%s_gpu.bmp", g_out, base_name(path));
        write_rgba_bmp(p, b, w, h);
        snprintf(p, sizeof p, "%s/%s_diff.bmp", g_out, base_name(path));
        pvr_write_bmp(p, d, (int)w, (int)h);
    }
    if (g_scale > 1) {
        const uint32_t WH = w * g_scale + 2 * pvr_wide_pad(w, rl.frame.wide, g_scale);   /* widescreen: wider */
        size_t N = (size_t)WH * h * g_scale;
        uint32_t *ah = (uint32_t *)malloc(N * 4), *bh = (uint32_t *)malloc(N * 4);
        if (!ah || !bh) abort();
        double u0 = now_ms();
        soft->render_high(soft, &rl, g_scale, a, ah);
        double u1 = now_ms();
        gpu->render_high(gpu, &rl, g_scale, b, bh);
        double u2 = now_ms();
        diffstat sn = compare(a, b, n, NULL), sh = compare(ah, bh, N, NULL);
        printf("  %ux: high max %3d mean %6.3f >%d %6.3f%% | reduced max %3d mean %6.3f >%d %6.3f%% | soft %7.2f ms gpu %6.2f ms\n",
               g_scale, sh.maxd, sh.mean, g_tol, sh.pct, sn.maxd, sn.mean, g_tol, sn.pct, u1 - u0, u2 - u1);
        if (check && g_check_high && (sh.pct > g_check_pct || sn.pct > g_check_pct)) {
            printf("  FAIL: %ux: more than %.1f%% of pixels differ by more than %d\n", g_scale, g_check_pct, g_tol);
            g_fail++;
        }
        if (g_out) {
            char p[1024];
            snprintf(p, sizeof p, "%s/%s_soft_%ux.bmp", g_out, base_name(path), g_scale);
            write_rgba_bmp(p, ah, WH, h * g_scale);
            snprintf(p, sizeof p, "%s/%s_gpu_%ux.bmp", g_out, base_name(path), g_scale);
            write_rgba_bmp(p, bh, WH, h * g_scale);
        }
        free(ah);
        free(bh);
    }
    if (g_cost && rl.frame.autosort) {   /* per-pixel lists against submission order, same draws */
        const uint32_t WH = w * g_scale + 2 * pvr_wide_pad(w, rl.frame.wide, g_scale);
        uint32_t *bh = (uint32_t *)malloc((size_t)WH * h * g_scale * 4);
        if (!bh) abort();
        double ms[2];
        for (int k = 0; k < 2; k++) {
            rl.frame.autosort = !k;
            gpu->render_high(gpu, &rl, g_scale, b, bh);   /* warm */
            double c0 = now_ms();
            for (int r = 0; r < 10; r++) gpu->render_high(gpu, &rl, g_scale, b, bh);
            ms[k] = (now_ms() - c0) / 10;
        }
        rl.frame.autosort = 1;
        printf("  cost %ux: per-pixel %.3f ms, without %.3f ms per render (+%.3f)\n", g_scale, ms[0], ms[1], ms[0] - ms[1]);
        free(bh);
    }
    if (g_cost && rl.nmvtris) {   /* modifier volumes against none, same draws: GPU and soft */
        const uint32_t WH = w * g_scale + 2 * pvr_wide_pad(w, rl.frame.wide, g_scale);
        uint32_t *bh = (uint32_t *)malloc((size_t)WH * h * g_scale * 4);
        if (!bh) abort();
        const uint32_t nmv = rl.nmvtris;
        double ms[2], ss[2];
        for (int k = 0; k < 2; k++) {
            rl.nmvtris = k ? 0 : nmv;
            gpu->render_high(gpu, &rl, g_scale, b, bh);   /* warm */
            double c0 = now_ms();
            for (int r = 0; r < 10; r++) gpu->render_high(gpu, &rl, g_scale, b, bh);
            ms[k] = (now_ms() - c0) / 10;
            c0 = now_ms();
            for (int r = 0; r < 3; r++) soft->render_high(soft, &rl, g_scale, a, bh);
            ss[k] = (now_ms() - c0) / 3;
        }
        rl.nmvtris = nmv;
        printf("  volume cost %ux (%u triangles): gpu %.3f ms, without %.3f (+%.3f); soft %.2f ms, without %.2f (+%.2f)\n",
               g_scale, nmv, ms[0], ms[1], ms[0] - ms[1], ss[0], ss[1], ss[0] - ss[1]);
        free(bh);
    }
done:
    free(a);
    free(b);
    free(d);
    pvr_rlist_free_loaded(&rl);
}

/* ------------------------------------------------------------------------
 * Synthetic scenes (--synthetic): render lists built directly, covering
 * what the game's first screens do not: perspective-correct mipmapped
 * texturing (point / trilinear, wrap / mirror / clamp), all depth modes,
 * blend factors, shading instructions, offset colour, table / vertex fog,
 * punch-through, user clip, bump maps, sub-pixel vertex positions.
 * ---------------------------------------------------------------------- */
static uint32_t rng_state = 12345;
static uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5; return rng_state; }
static float frnd(float a, float b) { return a + (b - a) * (float)(rnd() & 0xFFFFFF) / 16777216.f; }

static pvr_texture *make_tex(uint32_t size, int kind, uint64_t key) {
    pvr_texture *t = (pvr_texture *)calloc(1, sizeof *t);
    t->width = t->height = size;
    t->levels = 1;
    while ((size >> t->levels) && t->levels < 11) t->levels++;
    uint32_t total = 0;
    for (uint32_t l = 0; l < t->levels; l++) {
        uint32_t s = size >> l;
        t->level_off[l] = total;
        total += s * s;
    }
    t->level_off[t->levels] = total;
    t->texels = (uint32_t *)malloc((size_t)total * 4);
    t->key = key;
    for (uint32_t l = 0; l < t->levels; l++) {
        uint32_t s = size >> l;
        for (uint32_t y = 0; y < s; y++)
            for (uint32_t x = 0; x < s; x++) {
                uint32_t c;
                if (kind == 0) c = (((x * 8 / s) ^ (y * 8 / s)) & 1) ? 0xFFF0E0C0u : 0xFF203040u;  /* checker */
                else if (kind == 1) c = rnd() | 0x20000000u;                                       /* noise, alpha */
                else c = 0xFF000000u | (x * 255 / (s > 1 ? s - 1 : 1)) << 16 | (y * 255 / (s > 1 ? s - 1 : 1)) << 8;  /* ramp / bump */
                if (kind == 0) c = (c & 0xFFFFFFu) | (0xFFu - l * 20) << 24;   /* each level distinguishable by alpha */
                t->texels[t->level_off[l] + y * s + x] = c;
            }
    }
    return t;
}

static void add_tri(pvr_rlist *rl, const pvr_draw_state *st, const pvr_vertex v[3]) {
    float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (area == 0) return;
    pvr_vertex o[3] = {v[0], v[1], v[2]};
    if (area < 0) { pvr_vertex t = o[1]; o[1] = o[2]; o[2] = t; }
    if (rl->nverts + 3 > rl->cap_verts) {
        rl->cap_verts = rl->cap_verts ? rl->cap_verts * 2 : 1024;
        rl->verts = (pvr_vertex *)realloc(rl->verts, rl->cap_verts * sizeof *rl->verts);
    }
    memcpy(rl->verts + rl->nverts, o, sizeof o);
    if (rl->ndraws && !memcmp(&rl->draws[rl->ndraws - 1].st, st, sizeof *st) &&
        rl->draws[rl->ndraws - 1].first + rl->draws[rl->ndraws - 1].count == rl->nverts) {
        rl->draws[rl->ndraws - 1].count += 3;
    } else {
        if (rl->ndraws + 1 > rl->cap_draws) {
            rl->cap_draws = rl->cap_draws ? rl->cap_draws * 2 : 256;
            rl->draws = (pvr_draw *)realloc(rl->draws, rl->cap_draws * sizeof *rl->draws);
        }
        pvr_draw *d = &rl->draws[rl->ndraws++];
        memset(d, 0, sizeof *d);   /* no modifier volume effect */
        d->st = *st;
        d->first = rl->nverts;
        d->count = 3;
    }
    rl->nverts += 3;
    rl->triangles++;
}

static void frame_defaults(pvr_rlist *rl, uint32_t w, uint32_t h) {
    memset(rl, 0, sizeof *rl);
    rl->frame.width = w;
    rl->frame.height = h;
    rl->frame.alpha_ref = 100;
    rl->frame.fog_col_table = 0xFF8090A0u;
    rl->frame.fog_col_vertex = 0xFFA04020u;
    rl->frame.fog_density = 8.f;
    for (int i = 0; i < 128; i++) {   /* fog grows with distance (smaller 1/w = larger index? no: index ~ log(density / w)) */
        uint32_t a = (uint32_t)(i * 2), b = (uint32_t)(i * 2 + 2 > 255 ? 255 : i * 2 + 2);
        rl->frame.fog_table[i] = (uint16_t)(a << 8 | b);
    }
}

static void add_textures(pvr_rlist *rl, pvr_texture **t, int n) {
    rl->textures = (const pvr_texture **)calloc((size_t)n, sizeof *rl->textures);
    for (int i = 0; i < n; i++) rl->textures[i] = t[i];
    rl->ntex = (uint32_t)n;
}

/* background quad covering the frame, depth = far */
static void background(pvr_rlist *rl, uint32_t col) {
    pvr_draw_state st;
    memset(&st, 0, sizeof st);
    st.depth_mode = 7;
    st.depth_write = 1;
    st.fog = 2;
    st.texture = -1;
    float W = (float)rl->frame.width, H = (float)rl->frame.height;
    pvr_vertex v[4];
    memset(v, 0, sizeof v);
    v[1].x = W; v[2].y = H; v[3].x = W; v[3].y = H;
    for (int i = 0; i < 4; i++) { v[i].z = 1e-5f; v[i].base = col; }
    pvr_vertex a[3] = {v[0], v[1], v[2]}, b[3] = {v[1], v[3], v[2]};
    add_tri(rl, &st, a);
    add_tri(rl, &st, b);
}

/* a floor plane in perspective: rows of quads receding to the horizon */
static void floor_scene(pvr_rlist *rl, int linear, int fog) {
    frame_defaults(rl, 640, 480);
    static pvr_texture *tex;
    if (!tex) tex = make_tex(64, 0, 0x1001);
    add_textures(rl, &tex, 1);
    background(rl, 0xFF101830u);
    pvr_draw_state st;
    memset(&st, 0, sizeof st);
    st.depth_mode = 6; st.depth_write = 1; st.textured = 1; st.texture = 0; st.shading = 1; st.linear = (uint8_t)linear;
    st.fog = (uint8_t)fog; st.use_alpha = 0;
    /* world plane y = -1, camera at origin looking down +z, f = 320 */
    const int N = 24;
    for (int iz = 0; iz < N; iz++)
        for (int ix = -6; ix < 6; ix++) {
            pvr_vertex q[4];
            for (int k = 0; k < 4; k++) {
                float wx = (float)(ix + (k & 1)) * 1.3f + 0.37f, wz = 1.5f + (float)(iz + (k >> 1)) * 1.1f;
                float invw = 1.f / wz;
                q[k].x = 320.f + wx * 320.f * invw;
                q[k].y = 240.f + 1.f * 320.f * invw - 60.f;
                q[k].z = invw;
                q[k].u = (float)(ix + (k & 1)) * 0.5f;
                q[k].v = (float)(iz + (k >> 1)) * 0.5f;
                q[k].base = 0xFFFFFFFFu;
                q[k].offset = 0;
            }
            pvr_vertex a[3] = {q[0], q[1], q[2]}, b[3] = {q[1], q[3], q[2]};
            add_tri(rl, &st, a);
            add_tri(rl, &st, b);
        }
}

static void random_scene(pvr_rlist *rl, uint32_t seed, int ntris) {
    rng_state = seed;
    frame_defaults(rl, 640, 480);
    static pvr_texture *tex[4];
    if (!tex[0]) {
        tex[0] = make_tex(64, 0, 0x2001);
        tex[1] = make_tex(32, 1, 0x2002);
        tex[2] = make_tex(16, 2, 0x2003);
        tex[3] = make_tex(128, 1, 0x2004);
    }
    add_textures(rl, tex, 4);
    background(rl, 0xFF000000u | (rnd() & 0x3F3F3Fu));
    for (int pass = 0; pass < 3; pass++) {
        int list = pass == 0 ? 0 : pass == 1 ? 4 : 2;
        int n = pass == 2 ? ntris / 2 : ntris / 4;
        for (int i = 0; i < n; i++) {
            pvr_draw_state st;
            memset(&st, 0, sizeof st);
            st.list = (uint8_t)list;
            static const uint8_t modes[6] = {1, 3, 4, 6, 6, 7};
            st.depth_mode = modes[rnd() % 6];
            st.depth_write = list != 2;
            st.blend = list == 2;
            st.src_factor = (uint8_t)(rnd() & 7);
            st.dst_factor = (uint8_t)(rnd() & 7);
            if (list == 2 && (rnd() & 1)) { st.src_factor = 4; st.dst_factor = 5; }
            st.textured = (rnd() % 4) != 0;
            st.texture = st.textured ? (int32_t)(rnd() % 4) : -1;
            st.offset = rnd() & 1;
            st.use_alpha = (rnd() % 3) != 0;
            st.ignore_tex_alpha = (rnd() % 4) == 0;
            st.shading = (uint8_t)(rnd() & 3);
            st.fog = (uint8_t)(rnd() & 3);
            st.linear = rnd() & 1;
            st.clamp_u = (rnd() % 3) == 0; st.clamp_v = (rnd() % 3) == 0;
            st.flip_u = rnd() & 1; st.flip_v = rnd() & 1;
            st.bumpmap = st.textured && st.texture == 2 && (rnd() % 3) == 0;
            int clip = rnd() % 8;
            if (clip >= 6) {
                st.clip_mode = (uint8_t)(clip == 6 ? 2 : 3);
                uint16_t x0 = (uint16_t)((rnd() % 10) * 32), y0 = (uint16_t)((rnd() % 7) * 32);
                st.clip[0] = x0; st.clip[1] = y0;
                st.clip[2] = (uint16_t)(x0 + 32 * (1 + rnd() % 8)); st.clip[3] = (uint16_t)(y0 + 32 * (1 + rnd() % 6));
            }
            const char *f = getenv("TG_FEATURES");   /* debugging: restrict the random state */
            if (f) {
                if (strchr(f, 'T')) { st.textured = 0; st.texture = -1; st.bumpmap = 0; }
                if (strchr(f, 'C')) st.clip_mode = 0;
                if (strchr(f, 'F')) st.fog = 2;
                if (strchr(f, 'O')) st.offset = 0;
                if (strchr(f, 'B')) st.bumpmap = 0;
                if (strchr(f, 'D')) st.depth_mode = 7;
                if (strchr(f, 'L')) st.linear = 0;
                if (strchr(f, 'M')) { st.blend = 0; st.list = 0; st.depth_write = 1; }
            }
            pvr_vertex v[3];
            float cx = frnd(-40, 680), cy = frnd(-40, 520), r = frnd(8, 160);
            for (int k = 0; k < 3; k++) {
                v[k].x = cx + frnd(-r, r);
                v[k].y = cy + frnd(-r, r);
                v[k].z = frnd(0.05f, 4.f);
                v[k].u = frnd(-1.5f, 2.5f);
                v[k].v = frnd(-1.5f, 2.5f);
                v[k].base = rnd();
                v[k].offset = rnd() & 0xFF7F7F7Fu;
            }
            if ((rnd() & 3) == 0) v[1].base = v[2].base = v[0].base;   /* some flat */
            add_tri(rl, &st, v);
        }
    }
}

/* ------------------------------------------------------------------------
 * Per-pixel translucency sorting (frame.autosort; ISP_FEED_CFG bit 0 = 0):
 * axis-aligned rectangles on tilted planes (z = 1/w = a + b x + c y), so
 * translucent surfaces intersect and overlap cyclically and no triangle
 * order is right everywhere.  Checked three ways: the GPU against the
 * software backend (run_file, also at 2x); both against an independent
 * per-pixel oracle (flat colours; pixels within a pixel of an edge, or
 * where two depths are close, are skipped); and the per-triangle order
 * (ILLBLEED_OIT=0: sorted by nearest vertex, pvr_rlist.c) against the
 * oracle, to show what per-pixel sorting fixes.
 * ---------------------------------------------------------------------- */
typedef struct { float x0, y0, x1, y1, a, b, c; uint32_t col; int list; uint8_t sf, df; } orect;
#define OIT_MAX 48
typedef struct { uint32_t w, h, bg; int n, flat; orect r[OIT_MAX]; } oscene;

static double oz(const orect *r, double x, double y) { return r->a + r->b * x + r->c * y; }

static void oit_build(oscene *s, int variant) {
    memset(s, 0, sizeof *s);
    s->w = 256;
    s->h = 256;
    s->bg = 0xFF203040u;
    if (variant == 0) {   /* hand-made: two crossing planes, additive, modulate, an opaque block */
        static const orect r[] = {
            {96, 32, 224, 224, 0.5f, 0, 0, 0xFF808080u, 0, 1, 0},
            {16, 16, 200, 140, 0.2f, 0.6f / 256, 0, 0x80FF2010u, 2, 4, 5},
            {40, 60, 240, 200, 0.8f, -0.6f / 256, 0, 0x9910E040u, 2, 4, 5},
            {8, 100, 248, 180, 0.2f - 100 * 0.0075f, 0, 0.0075f, 0x662060FFu, 2, 4, 1},
            {60, 8, 180, 248, 0.4f, 0.25f / 512, 0.25f / 512, 0xFFC0B0A0u, 2, 2, 0},
            {120, 120, 250, 250, 0.3f, 0.002f, -0.001f, 0x4D605040u, 2, 1, 1},
        };
        s->n = (int)(sizeof r / sizeof r[0]);
        memcpy(s->r, r, sizeof r);
        return;
    }
    rng_state = 0x51ED270Bu * (uint32_t)variant;
    static const uint8_t modes[6][2] = {{4, 5}, {4, 5}, {4, 1}, {1, 1}, {2, 0}, {1, 5}};
    /* variant 4: flat layers (one 1/w each, as 2D screens), four depths
     * shared by many layers (ties: submission order), two opaque depths
     * between them; drawn in order without lists (pvr_vk.c tr_order) */
    static const float flat_tr[4] = {0.25f, 0.4f, 0.55f, 0.7f}, flat_op[2] = {0.33f, 0.62f};
    s->flat = variant == 4;
    int nop = 2, ntr = variant == 1 ? 12 : OIT_MAX - 2;
    while (s->n < nop + ntr) {
        orect *r = &s->r[s->n];
        float cx = frnd(0, 256), cy = frnd(0, 256), hw = frnd(15, 90), hh = frnd(15, 90);
        r->x0 = cx - hw; r->x1 = cx + hw; r->y0 = cy - hh; r->y1 = cy + hh;
        r->b = s->flat ? 0.f : frnd(-0.004f, 0.004f);
        r->c = s->flat ? 0.f : frnd(-0.004f, 0.004f);
        r->a = s->flat ? (s->n < nop ? flat_op[s->n] : flat_tr[rnd() % 4]) : frnd(0.15f, 0.9f) - r->b * cx - r->c * cy;
        if (oz(r, r->x0, r->y0) < 0.02 || oz(r, r->x1, r->y0) < 0.02 || oz(r, r->x0, r->y1) < 0.02 || oz(r, r->x1, r->y1) < 0.02)
            continue;
        if (s->n < nop) {
            r->list = 0;
            r->col = 0xFF000000u | (rnd() & 0x7F7F7Fu);
        } else {
            int m = (int)(rnd() % 6);
            r->list = 2;
            r->sf = modes[m][0];
            r->df = modes[m][1];
            r->col = (0x20u + rnd() % 0xC0u) << 24 | (rnd() & 0xFFFFFFu);
        }
        s->n++;
    }
}

typedef struct { const orect *r; float key; uint32_t seq; } otri_ref;
static int cmp_otri(const void *pa, const void *pb) {
    const otri_ref *a = (const otri_ref *)pa, *b = (const otri_ref *)pb;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

/* the render list: opaque rectangles, then the translucent ones in scene
 * order with autosort, or per triangle sorted as pvr_rlist.c does */
static void oit_rlist(pvr_rlist *rl, const oscene *s, int per_triangle) {
    frame_defaults(rl, s->w, s->h);
    rl->frame.autosort = !per_triangle;
    background(rl, s->bg);
    otri_ref tr[OIT_MAX * 2];
    pvr_vertex tv[OIT_MAX * 2][3];
    int nt = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s->n; i++) {
            const orect *r = &s->r[i];
            if ((r->list == 2) != pass) continue;
            pvr_vertex q[4];
            memset(q, 0, sizeof q);
            for (int k = 0; k < 4; k++) {
                q[k].x = k & 1 ? r->x1 : r->x0;
                q[k].y = k & 2 ? r->y1 : r->y0;
                q[k].z = (float)oz(r, q[k].x, q[k].y);
                q[k].base = r->col;
            }
            pvr_vertex t[2][3] = {{q[0], q[1], q[2]}, {q[1], q[3], q[2]}};
            if (!pass) {
                pvr_draw_state st;
                memset(&st, 0, sizeof st);
                st.depth_mode = 6; st.depth_write = 1; st.fog = 2; st.texture = -1;
                add_tri(rl, &st, t[0]);
                add_tri(rl, &st, t[1]);
                continue;
            }
            for (int k = 0; k < 2; k++) {
                memcpy(tv[nt], t[k], sizeof t[k]);
                tr[nt].r = r;
                tr[nt].key = fmaxf(t[k][0].z, fmaxf(t[k][1].z, t[k][2].z));
                tr[nt].seq = (uint32_t)nt;
                nt++;
            }
        }
    if (per_triangle) qsort(tr, (size_t)nt, sizeof *tr, cmp_otri);
    for (int i = 0; i < nt; i++) {
        pvr_draw_state st;
        memset(&st, 0, sizeof st);
        st.list = 2; st.depth_mode = 6; st.blend = 1; st.use_alpha = 1; st.fog = 2; st.texture = -1;
        st.src_factor = tr[i].r->sf;
        st.dst_factor = tr[i].r->df;
        add_tri(rl, &st, tv[tr[i].seq]);
    }
}

/* independent per-pixel model: depth >= against the opaque, every
 * translucent fragment farthest first, each blend quantised to 8 bits */
static double q8d(double v) { v = v < 0 ? 0 : v > 1 ? 1 : v; return floor(v * 255.0 + 0.5) / 255.0; }
static void oit_oracle(const oscene *s, uint32_t *out, uint8_t *valid) {
    for (uint32_t y = 0; y < s->h; y++)
        for (uint32_t x = 0; x < s->w; x++) {
            double px = x + 0.5, py = y + 0.5, c[4], zb = 1e-5;
            int ok = 1;
            for (int k = 0; k < 4; k++) c[k] = ((s->bg >> (k == 3 ? 24 : 16 - 8 * k)) & 255) / 255.0;
            struct { double z; int i; } f[OIT_MAX];
            int nf = 0;
            for (int pass = 0; pass < 2; pass++)
                for (int i = 0; i < s->n; i++) {
                    const orect *r = &s->r[i];
                    if ((r->list == 2) != pass) continue;
                    if (px < r->x0 - 1 || px > r->x1 + 1 || py < r->y0 - 1 || py > r->y1 + 1) continue;
                    if (px < r->x0 + 1 || px > r->x1 - 1 || py < r->y0 + 1 || py > r->y1 - 1) { ok = 0; continue; }
                    double z = oz(r, px, py);
                    if (fabs(z - zb) < 1e-3) ok = 0;
                    if (z < zb) continue;
                    if (!pass) {
                        zb = z;
                        for (int k = 0; k < 3; k++) c[k] = ((r->col >> (16 - 8 * k)) & 255) / 255.0;
                        c[3] = 1;
                    } else { f[nf].z = z; f[nf].i = i; nf++; }
                }
            for (int a = 1; a < nf; a++)   /* by depth, then scene order */
                for (int b = a; b > 0 && (f[b].z < f[b - 1].z || (f[b].z == f[b - 1].z && f[b].i < f[b - 1].i)); b--) {
                    double tz = f[b].z; int ti = f[b].i;
                    f[b] = f[b - 1];
                    f[b - 1].z = tz; f[b - 1].i = ti;
                }
            for (int a = 0; a < nf; a++) {
                /* flat layers: an exact tie is well defined (scene order) */
                if (fabs(f[a].z - zb) < 1e-3 || (a && f[a].z - f[a - 1].z < 1e-3 && !(s->flat && f[a].z == f[a - 1].z)))
                    ok = 0;
                const orect *r = &s->r[f[a].i];
                double src[4];
                for (int k = 0; k < 3; k++) src[k] = ((r->col >> (16 - 8 * k)) & 255) / 255.0;
                src[3] = (r->col >> 24) / 255.0;
                double sf[4], df[4];
                for (int side = 0; side < 2; side++) {
                    double *o = side ? df : sf;
                    const double *other = side ? src : c;   /* "other colour": the destination's for the source factor */
                    for (int k = 0; k < 4; k++) {
                        switch (side ? r->df : r->sf) {
                        case 0: o[k] = 0; break;
                        case 1: o[k] = 1; break;
                        case 2: o[k] = other[k]; break;
                        case 3: o[k] = 1 - other[k]; break;
                        case 4: o[k] = src[3]; break;
                        case 5: o[k] = 1 - src[3]; break;
                        case 6: o[k] = c[3]; break;
                        default: o[k] = 1 - c[3]; break;
                        }
                    }
                }
                double n[4];
                for (int k = 0; k < 4; k++) n[k] = q8d(fmin(1.0, src[k] * sf[k] + c[k] * df[k]));
                memcpy(c, n, sizeof n);
            }
            size_t p = (size_t)y * s->w + x;
            out[p] = 0;
            for (int k = 0; k < 4; k++) out[p] |= (uint32_t)(q8d(c[k]) * 255.0 + 0.5) << (8 * k);
            valid[p] = (uint8_t)ok;
        }
}

/* largest channel difference over the checked pixels, and how many exceed tol */
static int oracle_diff(const uint32_t *a, const uint32_t *o, const uint8_t *valid, size_t n, int tol, size_t *over) {
    int mx = 0;
    *over = 0;
    for (size_t i = 0; i < n; i++) {
        if (!valid[i]) continue;
        int pm = 0;
        for (int k = 0; k < 32; k += 8) {
            int d = abs((int)((a[i] >> k) & 255) - (int)((o[i] >> k) & 255));
            if (d > pm) pm = d;
        }
        if (pm > mx) mx = pm;
        if (pm > tol) (*over)++;
    }
    return mx;
}

static void run_oit(pvr_backend *gpu, int check) {
    pvr_backend *soft = pvr_soft_backend();
    for (int v = 0; v < 5; v++) {
        oscene s;
        oit_build(&s, v);
        pvr_rlist rl, rt;
        oit_rlist(&rl, &s, 0);
        oit_rlist(&rt, &s, 1);
        char path[512];
        snprintf(path, sizeof path, "%s/synthetic_oit_%d.rlist", g_out ? g_out : ".", v);
        if (!pvr_rlist_save(&rl, path)) { printf("cannot write %s\n", path); g_fail++; }
        unsigned sc = g_scale;   /* GPU vs soft, at 1x and 2x */
        if (g_scale < 2) g_scale = 2;
        g_check_high = 1;
        run_file(path, gpu, check);
        g_check_high = 0;
        g_scale = sc;
        size_t n = (size_t)s.w * s.h, checked = 0;
        uint32_t *o = (uint32_t *)malloc(n * 4), *a = (uint32_t *)malloc(n * 4), *b = (uint32_t *)malloc(n * 4);
        uint32_t *t = (uint32_t *)malloc(n * 4), *tg = (uint32_t *)malloc(n * 4);
        uint8_t *valid = (uint8_t *)malloc(n);
        if (!o || !a || !b || !t || !tg || !valid) abort();
        oit_oracle(&s, o, valid);
        for (size_t i = 0; i < n; i++) checked += valid[i];
        soft->render(soft, &rl, a);
        soft->render(soft, &rt, t);
        pvr_vk_select_slot(PVR_VK_SCRATCH);
        int ok = gpu->render_high(gpu, &rl, 1, b, NULL) && gpu->render_high(gpu, &rt, 1, tg, NULL);
        size_t oa, ob, ot, otg;
        int ma = oracle_diff(a, o, valid, n, 2, &oa), mb = oracle_diff(b, o, valid, n, 2, &ob);
        int mt = oracle_diff(t, o, valid, n, g_tol, &ot), mtg = oracle_diff(tg, o, valid, n, g_tol, &otg);
        printf("  oracle (%zu of %zu pixels checked): per pixel soft max %d, %zu > 2; gpu max %d, %zu > 2 | "
               "per triangle soft max %d, %.2f%% > %d; gpu max %d, %.2f%% > %d\n",
               checked, n, ma, oa, mb, ob, mt, 100.0 * (double)ot / (double)(checked ? checked : 1), g_tol, mtg,
               100.0 * (double)otg / (double)(checked ? checked : 1), g_tol);
        if (check && (!ok || oa || ob)) {
            printf("  FAIL: per-pixel translucency differs from the oracle\n");
            g_fail++;
        }
        if (check && v > 0 && !s.flat && !ot) {   /* the scenes are made to defeat triangle order */
            printf("  FAIL: per-triangle order matches the oracle: the scene does not test sorting\n");
            g_fail++;
        }
        if (s.flat) {   /* drawn in order without lists: the same picture as the lists, at 1x and 3x */
            for (unsigned sc = 1; sc <= 3; sc += 2) {
                size_t nh = n * sc * sc;
                uint32_t *ha = (uint32_t *)malloc(nh * 4), *hb = (uint32_t *)malloc(nh * 4);
                if (!ha || !hb) abort();
                pvr_vk_set_tr_order(1);
                uint64_t f0 = pvr_vk_tr_order_frames();
                int r1 = gpu->render_high(gpu, &rl, sc, sc > 1 ? NULL : ha, sc > 1 ? ha : NULL);
                uint64_t f1 = pvr_vk_tr_order_frames();
                pvr_vk_set_tr_order(0);
                int r2 = gpu->render_high(gpu, &rl, sc, sc > 1 ? NULL : hb, sc > 1 ? hb : NULL);
                pvr_vk_set_tr_order(1);
                if (pvr_vk_tr_order_frames() != f1 || f1 != f0 + 1) {
                    printf("  FAIL: flat layers: drawn in order %llu time(s) with it on, %llu with it off (want 1, 0)\n",
                           (unsigned long long)(f1 - f0), (unsigned long long)(pvr_vk_tr_order_frames() - f1));
                    g_fail++;
                }
                int md = 0;
                size_t nd = 0;
                for (size_t i = 0; i < nh; i++) {
                    int pm = 0;
                    for (int k = 0; k < 32; k += 8) {
                        int dd = abs((int)((ha[i] >> k) & 255) - (int)((hb[i] >> k) & 255));
                        if (dd > pm) pm = dd;
                    }
                    if (pm > md) md = pm;
                    nd += pm != 0;
                }
                printf("  flat layers %ux: in order vs per-pixel lists max %d, %zu of %zu pixels differ\n", sc, md, nd, nh);
                if (check && (!r1 || !r2 || md)) {
                    printf("  FAIL: flat translucent layers drawn in order differ from the per-pixel lists\n");
                    g_fail++;
                }
                free(ha);
                free(hb);
            }
        }
        if (g_out) {
            char p[1024];
            snprintf(p, sizeof p, "%s/synthetic_oit_%d_oracle.bmp", g_out, v);
            write_rgba_bmp(p, o, s.w, s.h);
            snprintf(p, sizeof p, "%s/synthetic_oit_%d_per_triangle.bmp", g_out, v);
            write_rgba_bmp(p, t, s.w, s.h);
        }
        free(o); free(a); free(b); free(t); free(tg); free(valid);
        free(rl.verts); free(rl.draws); free(rt.verts); free(rt.draws);
    }
}

/* The console's 8-bit blending (PVR_HW_BLEND): 16-byte list fragments.  The
 * picture must be the one the 32-byte fragments give, to the bit, with and
 * without MSAA, for short lists and for lists over the resolve's 64 entries;
 * the 1x picture must match the software reference; and fragments that
 * change nothing (alpha 0 under SRC_ALPHA, black added) must not be stored. */
static void run_oit_packed(pvr_backend *gpu, int check) {
    pvr_backend *soft = pvr_soft_backend();
    for (int v = 1; v <= 3; v++)
        for (int aa = 0; aa <= 2; aa += 2) {   /* off, msaa4 */
            oscene s;
            oit_build(&s, v);
            pvr_rlist rl;
            oit_rlist(&rl, &s, 0);
            rl.frame.hw = PVR_HW_FOG | PVR_HW_SHADE | PVR_HW_BLEND;
            if (v == 3) {   /* lists over 64: the translucent triangles six times more, each a little nearer */
                const uint32_t n0 = rl.ndraws;
                for (int k = 1; k <= 6; k++)
                    for (uint32_t i = 0; i < n0; i++) {
                        const pvr_draw_state st = rl.draws[i].st;
                        const uint32_t first = rl.draws[i].first, count = rl.draws[i].count;
                        if (st.list != 2) continue;
                        for (uint32_t j = 0; j + 2 < count; j += 3) {
                            pvr_vertex t[3];
                            memcpy(t, &rl.verts[first + j], sizeof t);
                            for (int c = 0; c < 3; c++) t[c].z += 0.01f * (float)k;
                            add_tri(&rl, &st, t);
                        }
                    }
            }
            const unsigned sc = 2;
            const size_t n = (size_t)s.w * s.h, nh = n * sc * sc;
            uint32_t *a = (uint32_t *)malloc(n * 4), *b = (uint32_t *)malloc(n * 4), *p = (uint32_t *)malloc(nh * 4),
                     *q = (uint32_t *)malloc(nh * 4), *r = (uint32_t *)malloc(nh * 4);
            if (!a || !b || !p || !q || !r) abort();
            uint32_t fp = 0, fq = 0, fr = 0, lp = 0, lq = 0;
            pvr_vk_set_aa(aa);
            pvr_vk_select_slot(PVR_VK_SCRATCH);
            int ok = gpu->render_high(gpu, &rl, sc, b, p) != 0;
            pvr_vk_last_lists(&fp, &lp);
            pvr_vk_test_oit_full(1);
            ok &= gpu->render_high(gpu, &rl, sc, b, q) != 0;
            pvr_vk_last_lists(&fq, &lq);
            pvr_vk_test_oit_full(0);
            size_t over = 0;
            uint8_t *all = (uint8_t *)malloc(n);
            if (!all) abort();
            memset(all, 1, n);
            int md = 0;
            if (!aa) {
                ok &= gpu->render_high(gpu, &rl, 1, b, NULL) != 0;
                soft->render(soft, &rl, a);
                md = oracle_diff(b, a, all, n, g_tol, &over);
            }
            /* a full-screen rectangle of each kind that changes nothing, in front */
            pvr_draw_state st;
            memset(&st, 0, sizeof st);
            st.list = 2; st.depth_mode = 6; st.blend = 1; st.use_alpha = 1; st.fog = 2; st.texture = -1;
            static const struct { uint8_t sf, df; uint32_t col; } none[4] = {
                {4, 5, 0x00FF80C0u}, {4, 1, 0x00FFFFFFu}, {1, 1, 0x00000000u}, {0, 2, 0xFFFFFFFFu}};
            for (int k = 0; k < 4; k++) {
                st.src_factor = none[k].sf;
                st.dst_factor = none[k].df;
                pvr_vertex t[3];
                memset(t, 0, sizeof t);
                t[1].x = (float)s.w * 2.f;
                t[2].y = (float)s.h * 2.f;
                for (int c = 0; c < 3; c++) { t[c].z = 1.5f; t[c].base = none[k].col; }
                add_tri(&rl, &st, t);
            }
            ok &= gpu->render_high(gpu, &rl, sc, b, r) != 0;
            pvr_vk_last_lists(&fr, NULL);
            const int same = !memcmp(p, q, nh * 4), kept = !memcmp(p, r, nh * 4);
            printf("  8-bit blending, scene %d%s: %u list fragments, longest list %u; 16- and 32-byte fragments: %s; with four "
                   "layers that change nothing: %u fragments, picture %s", v, aa ? " msaa4" : "", fp, lp,
                   same ? "the same picture" : "DIFFERENT pictures", fr, kept ? "the same" : "DIFFERENT");
            if (!aa) printf("; 1x against soft: max %d, %zu pixels > %d", md, over, g_tol);
            printf("\n");
            if (check && (!ok || !same || !kept || fq != fp || lq != lp || fr != fp || (v == 3 && lp <= 64) ||
                          100.0 * (double)over / (double)n > g_check_pct)) {
                printf("  FAIL: 16-byte list fragments\n");
                g_fail++;
            }
            free(a); free(b); free(p); free(q); free(r); free(all);
            free(rl.verts); free(rl.draws);
        }
    pvr_vk_set_aa(0);
}

/* Widescreen (frame.wide): the random scenes with some draws marked 2D, at
 * 16:9; GPU vs soft at 1x (the native centre) and 2x (the wide picture). */
static void run_wide(pvr_backend *gpu, int check) {
    for (int v = 1; v <= 2; v++) {
        pvr_rlist rl;
        random_scene(&rl, 0x2545F491u * (uint32_t)v, 1500);
        rl.frame.wide = v == 1 ? 4.f / 3.f : 1.75f;   /* 16:9; 21:9 */
        rl.frame.autosort = v == 2;
        for (uint32_t i = 1; i < rl.ndraws; i++) rl.draws[i].st.screen2d = (rnd() % 3) == 0;
        char path[512];
        snprintf(path, sizeof path, "%s/synthetic_wide_%d.rlist", g_out ? g_out : ".", v);
        if (!pvr_rlist_save(&rl, path)) { printf("cannot write %s\n", path); g_fail++; }
        free(rl.verts);
        free(rl.draws);
        free((void *)rl.textures);
        unsigned sc = g_scale;
        if (g_scale < 2) g_scale = 2;
        g_check_pct = 8.0;   /* random scenes: see run_synthetic */
        g_check_high = 1;
        run_file(path, gpu, check);
        g_check_high = 0;
        g_check_pct = 1.0;
        g_scale = sc;
    }
}

/* ------------------------------------------------------------------------
 * Modifier volumes (pvr.h "Modifier volumes"): a perspective room (a
 * checkered floor, a back wall, pillars) with camera-space boxes as volumes,
 * checked three ways: GPU against soft at 1x and 2x, at 4:3 and widescreen
 * (run_file); both against an independent per-pixel model at 1x that casts
 * the pixel's ray, finds the visible surface and tests the 3D point against
 * the boxes (pixels whose 3x3 neighbourhood sees a different surface, tile or
 * inside state are skipped); and against the same scene without volumes
 * (the volumes must change something).
 *   0 one inclusion (inside-last) box, cheap shadow: floor, wall, an
 *     affected pillar shadowed, an unaffected pillar unchanged
 *   1 two intersecting inclusion boxes: the union
 *   2 an inclusion box then an exclusion (outside-last) box: A and not B
 *   3 two parameters: affected surfaces take their second colour inside
 *   4 affected translucent quads crossing translucent volumes, blended in
 *     submission order (and opaque volumes under them)
 *   5 as 4 with per-pixel sorting, a two-parameter translucent quad with its
 *     own blend factors inside
 * ---------------------------------------------------------------------- */
typedef struct { float x0, x1, y0, y1, z0, z1; uint8_t list, mode; } mbox;
typedef struct { float x0, x1, y0, y1, z; uint32_t col, col2; uint8_t list, mod, sf, df, sf2, df2; } mquad;
typedef struct {
    int nb, nq;
    mbox b[4];
    mquad q[6];
    uint8_t floor_mod, wall_mod;
    uint32_t shadow;   /* FPU_SHAD_SCALE */
    int autosort;
} mscene;
#define MV_F 160.f
#define MV_N 256
static const uint32_t mv_floor_col[2] = {0xFF8C7A5Au, 0xFF4A6E3Cu}, mv_floor_col2[2] = {0xFF2020A0u, 0xFF6060E0u};
static const uint32_t mv_wall_col = 0xFFB0B0C8u, mv_wall_col2 = 0xFF305030u, mv_bg = 0xFF102030u;

static void mv_build(mscene *s, int v) {
    memset(s, 0, sizeof *s);
    s->shadow = v == 3 || v == 5 ? 100 : 0x100 | 100;   /* [8] = 0: two parameters */
    s->floor_mod = s->wall_mod = v == 3 ? PVR_MOD_TWO : PVR_MOD_SHADOW;
    if (v == 5) s->floor_mod = s->wall_mod = PVR_MOD_TWO;
    s->autosort = v == 5;
    const uint8_t om = s->floor_mod;
    s->b[s->nb++] = (mbox){-1.f, 1.f, -2.f, 0.5f, 4.f, 6.f, 1, 1};
    if (v == 1) s->b[s->nb++] = (mbox){0.4f, 3.f, -1.5f, 1.5f, 3.f, 5.5f, 1, 1};
    if (v == 2) s->b[s->nb++] = (mbox){0.4f, 3.f, -1.5f, 1.5f, 3.f, 5.5f, 1, 2};
    if (v >= 4) {   /* translucent volumes: the same box and one crossing the quads */
        s->b[s->nb++] = (mbox){-1.f, 1.f, -2.f, 0.5f, 4.f, 6.f, 3, 1};
        s->b[s->nb++] = (mbox){-2.5f, -0.2f, -0.2f, 2.5f, 3.f, 7.f, 3, 1};
    }
    s->q[s->nq++] = (mquad){0.5f, 1.5f, -1.f, 1.f, 5.f, 0xFFE0C040u, 0xFFE0C040u, 0, PVR_MOD_NONE, 0, 0, 0, 0};
    s->q[s->nq++] = (mquad){-1.6f, -0.4f, -1.f, 0.f, 4.5f, 0xFF40C0E0u, 0xFFC04040u, 0, om, 0, 0, 0, 0};
    if (v >= 4) {
        s->q[s->nq++] = (mquad){-2.f, 0.5f, -1.f, 1.5f, 5.f, 0x80FF4020u, 0x80FF4020u, 2, PVR_MOD_SHADOW, 4, 5, 4, 5};
        s->q[s->nq++] = (mquad){-1.2f, 1.6f, -0.6f, 0.9f, 3.5f, 0x6020A0FFu, 0x6020A0FFu, 2, PVR_MOD_SHADOW, 4, 5, 4, 5};
        if (v == 5) {
            s->q[2].mod = PVR_MOD_TWO; s->q[2].col2 = 0x9040FF40u; s->q[2].sf2 = 4; s->q[2].df2 = 1;   /* additive inside */
            s->q[3].mod = PVR_MOD_TWO; s->q[3].col2 = 0x50FFFFFFu;
        }
    }
}

static void mv_proj(float X, float Y, float Z, pvr_vertex *o) {
    memset(o, 0, sizeof *o);
    o->x = MV_N / 2 + MV_F * X / Z;
    o->y = MV_N / 2 - MV_F * Y / Z;
    o->z = 1.f / Z;
}

/* a triangle with its draw: a new draw unless the previous one matches */
static void mv_add(pvr_rlist *rl, const pvr_draw_state *st, uint8_t mod, const pvr_draw_state *st2, const pvr_vertex v[3],
                   const pvr_vertex v2[3]) {
    float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (area == 0) return;
    pvr_vertex o[3] = {v[0], v[1], v[2]}, o2[3] = {v2[0], v2[1], v2[2]};
    if (area < 0) { pvr_vertex t = o[1]; o[1] = o[2]; o[2] = t; t = o2[1]; o2[1] = o2[2]; o2[2] = t; }
    if (rl->nverts + 3 > rl->cap_verts) {
        rl->cap_verts = rl->cap_verts ? rl->cap_verts * 2 : 1024;
        rl->verts = (pvr_vertex *)realloc(rl->verts, rl->cap_verts * sizeof *rl->verts);
        rl->verts2 = (pvr_vertex *)realloc(rl->verts2, rl->cap_verts * sizeof *rl->verts2);
    }
    memcpy(rl->verts + rl->nverts, o, sizeof o);
    memcpy(rl->verts2 + rl->nverts, o2, sizeof o2);
    pvr_draw *p = rl->ndraws ? &rl->draws[rl->ndraws - 1] : NULL;
    if (p && !memcmp(&p->st, st, sizeof *st) && p->mod == mod && !memcmp(&p->st2, st2, sizeof *st2) &&
        p->first + p->count == rl->nverts) {
        p->count += 3;
    } else {
        if (rl->ndraws + 1 > rl->cap_draws) {
            rl->cap_draws = rl->cap_draws ? rl->cap_draws * 2 : 256;
            rl->draws = (pvr_draw *)realloc(rl->draws, rl->cap_draws * sizeof *rl->draws);
        }
        pvr_draw *d = &rl->draws[rl->ndraws++];
        memset(d, 0, sizeof *d);
        d->st = *st;
        d->mod = mod;
        d->st2 = *st2;
        d->first = rl->nverts;
        d->count = 3;
    }
    rl->nverts += 3;
    rl->triangles++;
}

/* a planar quad from four camera-space corners (0-1-2, 1-3-2), flat colours */
static void mv_quad(pvr_rlist *rl, const pvr_draw_state *st, uint8_t mod, const float c[4][3], uint32_t col, uint32_t col2) {
    pvr_draw_state st2 = *st;
    if (mod != PVR_MOD_TWO) memset(&st2, 0, sizeof st2);
    pvr_vertex q[4], q2[4];
    for (int k = 0; k < 4; k++) {
        mv_proj(c[k][0], c[k][1], c[k][2], &q[k]);
        q2[k] = q[k];
        q[k].base = col;
        q2[k].base = mod == PVR_MOD_TWO ? col2 : col;
    }
    pvr_vertex a[3] = {q[0], q[1], q[2]}, b[3] = {q[1], q[3], q[2]};
    pvr_vertex a2[3] = {q2[0], q2[1], q2[2]}, b2[3] = {q2[1], q2[3], q2[2]};
    mv_add(rl, st, mod, &st2, a, a2);
    mv_add(rl, st, mod, &st2, b, b2);
}

static void mv_rlist(pvr_rlist *rl, const mscene *s, int volumes) {
    frame_defaults(rl, MV_N, MV_N);
    rl->frame.autosort = (uint32_t)s->autosort;
    rl->frame.shadow_scale = s->shadow;
    pvr_draw_state st;
    memset(&st, 0, sizeof st);
    st.depth_mode = 7; st.depth_write = 1; st.fog = 2; st.texture = -1;
    {   /* background, unaffected */
        float c[4][3] = {{-1e6f, 1e6f, 1e5f}, {1e6f, 1e6f, 1e5f}, {-1e6f, -1e6f, 1e5f}, {1e6f, -1e6f, 1e5f}};
        mv_quad(rl, &st, PVR_MOD_NONE, c, mv_bg, mv_bg);
    }
    st.depth_mode = 6;
    for (int tz = 0; tz < 8; tz++)   /* floor Y = -1: X -4..4, Z 2..10 */
        for (int tx = 0; tx < 8; tx++) {
            float x0 = (float)tx - 4.f, z0 = (float)tz + 2.f;
            float c[4][3] = {{x0, -1, z0 + 1}, {x0 + 1, -1, z0 + 1}, {x0, -1, z0}, {x0 + 1, -1, z0}};
            int k = (tx + tz) & 1;
            mv_quad(rl, &st, s->floor_mod, c, mv_floor_col[k], mv_floor_col2[k]);
        }
    {   /* wall Z = 10: X -4..4, Y -1..5 */
        float c[4][3] = {{-4, 5, 10}, {4, 5, 10}, {-4, -1, 10}, {4, -1, 10}};
        mv_quad(rl, &st, s->wall_mod, c, mv_wall_col, mv_wall_col2);
    }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s->nq; i++) {
            const mquad *q = &s->q[i];
            if ((q->list == 2) != pass) continue;
            pvr_draw_state qs = st;
            if (pass) {
                qs.list = 2; qs.blend = 1; qs.use_alpha = 1; qs.depth_write = 0;
                qs.src_factor = q->sf; qs.dst_factor = q->df;
            }
            float c[4][3] = {{q->x0, q->y1, q->z}, {q->x1, q->y1, q->z}, {q->x0, q->y0, q->z}, {q->x1, q->y0, q->z}};
            pvr_draw_state st2 = qs;
            st2.src_factor = q->sf2; st2.dst_factor = q->df2;
            pvr_vertex v[4], v2[4];
            for (int k = 0; k < 4; k++) {
                mv_proj(c[k][0], c[k][1], c[k][2], &v[k]);
                v2[k] = v[k];
                v[k].base = q->col;
                v2[k].base = q->col2;
            }
            if (q->mod != PVR_MOD_TWO) memset(&st2, 0, sizeof st2);
            pvr_vertex a[3] = {v[0], v[1], v[2]}, b[3] = {v[1], v[3], v[2]};
            pvr_vertex a2[3] = {v2[0], v2[1], v2[2]}, b2[3] = {v2[1], v2[3], v2[2]};
            mv_add(rl, &qs, q->mod, &st2, a, a2);
            mv_add(rl, &qs, q->mod, &st2, b, b2);
        }
    if (!volumes) return;
    /* each box: 12 triangles, the last closes the volume with its mode */
    static const int faces[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 4, 5}, {2, 3, 6, 7}, {0, 2, 4, 6}, {1, 3, 5, 7}};
    for (int pass = 0; pass < 2; pass++)   /* opaque volume list, then translucent */
        for (int i = 0; i < s->nb; i++) {
            const mbox *b = &s->b[i];
            if ((b->list == 3) != pass) continue;
            pvr_vertex cv[8];
            for (int k = 0; k < 8; k++)
                mv_proj(k & 1 ? b->x1 : b->x0, k & 2 ? b->y1 : b->y0, k & 4 ? b->z1 : b->z0, &cv[k]);
            for (int f = 0; f < 6; f++)
                for (int t = 0; t < 2; t++) {
                    if (rl->nmvtris + 1 > rl->cap_mvtris) {
                        rl->cap_mvtris = rl->cap_mvtris ? rl->cap_mvtris * 2 : 64;
                        rl->mvtris = (pvr_mvtri *)realloc(rl->mvtris, rl->cap_mvtris * sizeof *rl->mvtris);
                    }
                    pvr_mvtri *m = &rl->mvtris[rl->nmvtris++];
                    memset(m, 0, sizeof *m);
                    const int idx[2][3] = {{faces[f][0], faces[f][1], faces[f][2]}, {faces[f][1], faces[f][3], faces[f][2]}};
                    for (int j = 0; j < 3; j++) {
                        m->x[j] = cv[idx[t][j]].x;
                        m->y[j] = cv[idx[t][j]].y;
                        m->z[j] = cv[idx[t][j]].z;
                    }
                    m->list = b->list;
                    m->mode = f == 5 && t == 1 ? b->mode : 0;
                }
        }
}

static int mv_in_box(const mbox *b, double X, double Y, double Z) {
    return X > b->x0 && X < b->x1 && Y > b->y0 && Y < b->y1 && Z > b->z0 && Z < b->z1;
}
static int mv_inside(const mscene *s, int list, double X, double Y, double Z) {
    int in = 0;
    for (int i = 0; i < s->nb; i++) {
        if (s->b[i].list != list) continue;
        int p = mv_in_box(&s->b[i], X, Y, Z);
        in = s->b[i].mode == 1 ? (in | p) : (in & !p);
    }
    return in;
}
static void mv_unpack(uint32_t argb, double c[4]) {
    c[0] = ((argb >> 16) & 255) / 255.0;
    c[1] = ((argb >> 8) & 255) / 255.0;
    c[2] = (argb & 255) / 255.0;
    c[3] = (argb >> 24) / 255.0;
}
static void mv_blend(double c[4], const double src[4], int sfm, int dfm) {
    double sf[4], df[4];
    for (int side = 0; side < 2; side++) {
        double *o = side ? df : sf;
        const double *other = side ? src : c;
        for (int k = 0; k < 4; k++) {
            switch (side ? dfm : sfm) {
            case 0: o[k] = 0; break;
            case 1: o[k] = 1; break;
            case 2: o[k] = other[k]; break;
            case 3: o[k] = 1 - other[k]; break;
            case 4: o[k] = src[3]; break;
            case 5: o[k] = 1 - src[3]; break;
            case 6: o[k] = c[3]; break;
            default: o[k] = 1 - c[3]; break;
            }
        }
    }
    double n[4];
    for (int k = 0; k < 4; k++) n[k] = q8d(fmin(1.0, src[k] * sf[k] + c[k] * df[k]));
    memcpy(c, n, sizeof n);
}

/* the model at pixel centre (px, py): colour (RGBA, R low byte) and a
 * signature of what decides it */
static uint64_t mv_model(const mscene *s, double px, double py, int volumes, uint32_t *out) {
    double dx = (px - MV_N / 2) / MV_F, dy = (MV_N / 2 - py) / MV_F;
    double Z = 1e5;
    int id = 0;   /* 0 background, 1 + tile floor, 100 wall, 101 + quad */
    uint8_t mod = PVR_MOD_NONE;
    uint32_t col = mv_bg, col2 = mv_bg;
    if (dy < 0) {
        double z = -1.0 / dy, x = dx * z;
        if (z > 2 && z < 10 && x > -4 && x < 4 && z < Z) {
            int tx = (int)floor(x + 4), tz = (int)floor(z - 2), k = (tx + tz) & 1;
            Z = z; id = 1 + tz * 8 + tx; mod = s->floor_mod; col = mv_floor_col[k]; col2 = mv_floor_col2[k];
        }
    }
    {
        double x = dx * 10, y = dy * 10;
        if (x > -4 && x < 4 && y > -1 && y < 5 && 10 < Z) { Z = 10; id = 100; mod = s->wall_mod; col = mv_wall_col; col2 = mv_wall_col2; }
    }
    for (int i = 0; i < s->nq; i++) {
        const mquad *q = &s->q[i];
        double x = dx * q->z, y = dy * q->z;
        if (q->list || !(x > q->x0 && x < q->x1 && y > q->y0 && y < q->y1) || q->z >= Z) continue;
        Z = q->z; id = 101 + i; mod = q->mod; col = q->col; col2 = q->col2;
    }
    int in = volumes && mod != PVR_MOD_NONE && mv_inside(s, 1, dx * Z, dy * Z, Z);
    uint64_t sig = (uint64_t)id | (uint64_t)in << 8;
    double c[4];
    if (in && mod == PVR_MOD_TWO) col = col2;
    mv_unpack(col, c);
    c[3] = 1;
    if (in && mod == PVR_MOD_SHADOW)
        for (int k = 0; k < 3; k++) c[k] = (double)(((uint32_t)(c[k] * 255.0 + 0.5) * (s->shadow & 255)) >> 8) / 255.0;
    /* translucent quads in front: submission order, or farthest first */
    int order[6], n = 0;
    for (int i = 0; i < s->nq; i++) {
        const mquad *q = &s->q[i];
        double x = dx * q->z, y = dy * q->z;
        int cov = q->list == 2 && x > q->x0 && x < q->x1 && y > q->y0 && y < q->y1 && q->z <= Z;
        int tin = cov && volumes && mv_inside(s, 3, x, y, q->z);
        sig |= (uint64_t)(cov | tin << 1) << (10 + 2 * i);
        if (cov) order[n++] = i;
    }
    if (s->autosort)
        for (int a = 1; a < n; a++)
            for (int b = a; b > 0 && s->q[order[b]].z > s->q[order[b - 1]].z; b--) {
                int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t;
            }
    for (int a = 0; a < n; a++) {
        const mquad *q = &s->q[order[a]];
        int tin = (sig >> (11 + 2 * order[a])) & 1;
        double src[4];
        int sf = q->sf, df = q->df;
        if (tin && q->mod == PVR_MOD_TWO) { mv_unpack(q->col2, src); sf = q->sf2; df = q->df2; }
        else {
            mv_unpack(q->col, src);
            if (tin) for (int k = 0; k < 3; k++) src[k] *= (double)(s->shadow & 255) / 256.0;
        }
        mv_blend(c, src, sf, df);
    }
    *out = 0;
    for (int k = 0; k < 4; k++) *out |= (uint32_t)(q8d(c[k]) * 255.0 + 0.5) << (8 * k);
    return sig;
}

static void mv_oracle(const mscene *s, int volumes, uint32_t *out, uint8_t *valid) {
    for (uint32_t y = 0; y < MV_N; y++)
        for (uint32_t x = 0; x < MV_N; x++) {
            uint32_t c, t;
            uint64_t sg = mv_model(s, x + 0.5, y + 0.5, volumes, &c);
            int ok = 1;
            for (int j = -1; j <= 1 && ok; j++)
                for (int i = -1; i <= 1 && ok; i++)
                    if ((i || j) && mv_model(s, x + 0.5 + 0.9 * i, y + 0.5 + 0.9 * j, volumes, &t) != sg) ok = 0;
            out[(size_t)y * MV_N + x] = c;
            valid[(size_t)y * MV_N + x] = (uint8_t)ok;
        }
}

static void run_mv(pvr_backend *gpu, int check) {
    pvr_backend *soft = pvr_soft_backend();
    for (int v = 0; v < 6; v++) {
        mscene s;
        mv_build(&s, v);
        pvr_rlist rl, r0;
        mv_rlist(&rl, &s, 1);
        mv_rlist(&r0, &s, 0);
        for (int wide = 0; wide < 2; wide++) {   /* GPU vs soft at 1x and 2x; 4:3 and 16:9 */
            char path[512];
            rl.frame.wide = wide ? 4.f / 3.f : 1.f;
            snprintf(path, sizeof path, "%s/synthetic_mv_%d%s.rlist", g_out ? g_out : ".", v, wide ? "_wide" : "");
            if (!pvr_rlist_save(&rl, path)) { printf("cannot write %s\n", path); g_fail++; }
            unsigned sc = g_scale;
            if (g_scale < 2) g_scale = 2;
            g_check_high = 1;
            run_file(path, gpu, check);
            g_check_high = 0;
            g_scale = sc;
        }
        rl.frame.wide = 1.f;
        size_t n = (size_t)MV_N * MV_N, checked = 0, changed = 0;
        uint32_t *o = (uint32_t *)malloc(n * 4), *a = (uint32_t *)malloc(n * 4), *b = (uint32_t *)malloc(n * 4);
        uint32_t *o0 = (uint32_t *)malloc(n * 4), *a0 = (uint32_t *)malloc(n * 4);
        uint8_t *valid = (uint8_t *)malloc(n), *valid0 = (uint8_t *)malloc(n);
        if (!o || !a || !b || !o0 || !a0 || !valid || !valid0) abort();
        mv_oracle(&s, 1, o, valid);
        mv_oracle(&s, 0, o0, valid0);
        for (size_t i = 0; i < n; i++) {
            checked += valid[i];
            changed += valid[i] && o[i] != o0[i];
        }
        soft->render(soft, &rl, a);
        soft->render(soft, &r0, a0);
        pvr_vk_select_slot(PVR_VK_SCRATCH);
        int ok = gpu->render_high(gpu, &rl, 1, b, NULL);
        size_t oa, ob, oa0;
        int ma = oracle_diff(a, o, valid, n, 2, &oa), mb = oracle_diff(b, o, valid, n, 2, &ob);
        int ma0 = oracle_diff(a0, o0, valid0, n, 2, &oa0);
        printf("  oracle (%zu of %zu pixels checked, %zu changed by volumes): soft max %d, %zu > 2; gpu max %d, %zu > 2; "
               "without volumes soft max %d, %zu > 2\n",
               checked, n, changed, ma, oa, mb, ob, ma0, oa0);
        if (check && (!ok || oa || ob || oa0)) {
            printf("  FAIL: modifier volumes differ from the oracle\n");
            g_fail++;
        }
        if (check && changed < 500) {
            printf("  FAIL: the volumes change too little of the scene to test anything\n");
            g_fail++;
        }
        if (g_out) {
            char p[1024];
            snprintf(p, sizeof p, "%s/synthetic_mv_%d_oracle.bmp", g_out, v);
            write_rgba_bmp(p, o, MV_N, MV_N);
            snprintf(p, sizeof p, "%s/synthetic_mv_%d_novolumes.bmp", g_out, v);
            write_rgba_bmp(p, a0, MV_N, MV_N);
        }
        free(o); free(a); free(b); free(o0); free(a0); free(valid); free(valid0);
        pvr_rlist *ls[2] = {&rl, &r0};
        for (int k = 0; k < 2; k++) { free(ls[k]->verts); free(ls[k]->verts2); free(ls[k]->draws); free(ls[k]->mvtris); }
    }
}

static int run_synthetic(pvr_backend *gpu, int check) {
    struct { const char *name; int kind, arg; } sc[] = {
        {"synthetic_floor_point", 0, 0}, {"synthetic_floor_trilinear", 0, 1}, {"synthetic_floor_fog", 0, 2},
        {"synthetic_random_1", 1, 1}, {"synthetic_random_2", 1, 2}, {"synthetic_random_3", 1, 3},
    };
    for (size_t i = 0; i < sizeof sc / sizeof sc[0]; i++) {
        pvr_rlist rl;
        if (sc[i].kind == 0) floor_scene(&rl, sc[i].arg == 1 || sc[i].arg == 2, sc[i].arg == 2 ? 0 : 2);
        else random_scene(&rl, 0x9E3779B9u * (uint32_t)sc[i].arg, 3000);
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rlist", g_out ? g_out : ".", sc[i].name);
        if (!pvr_rlist_save(&rl, path)) { printf("cannot write %s\n", path); g_fail++; }
        free(rl.verts);
        free(rl.draws);
        free((void *)rl.textures);
        /* the random scenes are deliberately hostile (slivers with huge UV
         * gradients, so mip-level choice differs often): looser limit */
        g_check_pct = sc[i].kind == 1 ? 8.0 : 1.0;
        run_file(path, gpu, check);
        g_check_pct = 1.0;
    }
    run_oit(gpu, check);
    run_oit_packed(gpu, check);
    run_wide(gpu, check);
    run_mv(gpu, check);
    return 0;
}

/* --present: the display gamma on the presentation path (hostopt.h
 * hostopt_gamma_lut, pvr_present_gamma.comp).  The shader against the table
 * on every 8-bit value in every channel (forced at 1.00 too: the identity);
 * then a rendered frame (the synthetic floor at 3x, 1920x1440) read as the
 * presenter shows it at 1280x960: at 1.00 bit-identical to the present path
 * without gamma (the area filter alone, pvr_vk_read_slot_scaled), and at
 * 0.60 / 0.70 / 1.50 / 1.80 exactly that picture through the table (alpha
 * kept).  --out writes the pictures. */
static void run_present(pvr_backend *gpu) {
    static const int gs[] = {100, 60, 70, 125, 150, 180};
    for (size_t i = 0; i < sizeof gs / sizeof gs[0]; i++) {
        int bad = pvr_vk_gamma_selftest(gs[i]);
        printf("present gamma %.2f: shader vs table, 256 values x 3 rows x RGBA: %d wrong%s\n", gs[i] / 100.0, bad,
               bad < 0 ? " (could not run)" : "");
        if (bad != 0) g_fail++;
    }
    /* the dither option: the shader against pvr_present_dither, every pack mode
     * at 1x and at 3x with widescreen columns */
    for (int mode = 0; mode < 4; mode++)
        for (int k = 0; k < 2; k++) {
            unsigned sc = k ? 3 : 1;
            uint32_t pad = k ? 37 : 0;
            int bad = pvr_vk_dither_selftest(mode, sc, pad);
            printf("present dither mode %d scale %u pad %u: shader vs CPU, 256 x 16: %d wrong%s\n", mode, sc, pad, bad,
                   bad < 0 ? " (could not run)" : "");
            if (bad != 0) g_fail++;
        }
    /* the bug report's picture strip (picstrip.h): the presenter's reduction of
     * a B8G8R8A8 window picture and its readback into the ring, 16:9 and 4:3 */
    {
        static const uint32_t sz[3][2] = {{2560, 1440}, {1024, 768}, {640, 480}};
        for (int i = 0; i < 3; i++) {
            picstrip_test_reset(8, 1);
            int bad = pvr_vk_strip_selftest(sz[i][0], sz[i][1]);
            printf("present strip %ux%u: reduced and read back, four quarters: %d wrong%s\n", sz[i][0], sz[i][1], bad,
                   bad < 0 ? " (could not run)" : "");
            if (bad != 0) g_fail++;
        }
        picstrip_test_reset(0, -1);
    }
    pvr_rlist rl;
    floor_scene(&rl, 1, 2);
    uint32_t w = rl.frame.width, h = rl.frame.height, S = 3;
    uint32_t W = w * S + 2 * pvr_wide_pad(w, rl.frame.wide, S), H = h * S;
    uint32_t *nat = (uint32_t *)malloc((size_t)w * h * 4), *hi = (uint32_t *)malloc((size_t)W * H * 4);
    if (!nat || !hi) abort();
    pvr_vk_select_slot(PVR_VK_SCRATCH);
    if (!gpu->render_high(gpu, &rl, S, nat, hi)) { printf("present: GPU render failed\n"); g_fail++; goto done; }
    {
        const uint32_t dw = W * 2 / 3, dh = H * 2 / 3;   /* a reduction: the area filter, as at 1280x960 output */
        uint32_t *raw = NULL, *pres = NULL;
        if (!pvr_vk_read_slot_scaled(PVR_VK_SCRATCH, &raw, dw, dh)) { printf("present: readback failed\n"); g_fail++; goto done; }
        size_t n = (size_t)dw * dh;
        int same = pvr_vk_read_slot_presented(PVR_VK_SCRATCH, &pres, dw, dh, 100) && !memcmp(raw, pres, n * 4);
        printf("present gamma 1.00: %ux%u frame bit-identical to the path without gamma: %s\n", dw, dh, same ? "yes" : "NO");
        if (!same) g_fail++;
        same = g_present_gamma == 100 && pvr_vk_read_slot_presented(PVR_VK_SCRATCH, &pres, dw, dh, -1) && !memcmp(raw, pres, n * 4);
        printf("present gamma in effect (default 1.00): bit-identical: %s\n", same ? "yes" : "NO");
        if (!same) g_fail++;
        if (g_out) {
            char p[1024];
            snprintf(p, sizeof p, "%s/present_gamma_1.00.bmp", g_out);
            write_rgba_bmp(p, raw, dw, dh);
        }
        static const int gp[] = {60, 70, 150, 180};
        for (size_t i = 0; i < sizeof gp / sizeof gp[0]; i++) {
            uint8_t lut[256];
            hostopt_gamma_lut(gp[i], lut);
            size_t wrong = 0, changed = 0;
            if (!pvr_vk_read_slot_presented(PVR_VK_SCRATCH, &pres, dw, dh, gp[i])) { g_fail++; continue; }
            for (size_t k = 0; k < n; k++) {
                uint32_t a = raw[k], b = pres[k];
                uint32_t want = (a & 0xFF000000u) | (uint32_t)lut[a >> 16 & 255] << 16 | (uint32_t)lut[a >> 8 & 255] << 8 | lut[a & 255];
                wrong += b != want;
                changed += b != a;
            }
            printf("present gamma %.2f: %ux%u frame = the path without gamma through the table: %zu wrong pixels, %zu changed\n",
                   gp[i] / 100.0, dw, dh, wrong, changed);
            if (wrong || !changed) g_fail++;
            if (g_out) {
                char p[1024];
                snprintf(p, sizeof p, "%s/present_gamma_%.2f.bmp", g_out, gp[i] / 100.0);
                write_rgba_bmp(p, pres, dw, dh);
            }
        }
        free(raw);
        free(pres);
    }
done:
    free(nat);
    free(hi);
    free(rl.verts);
    free(rl.draws);
    free((void *)rl.textures);
}

/* --present, 2D: a HUD drawn 1:1 (hud_filter = sharp) as a player sees it on
 * 1080, 1440 and 2160-line screens (4:3 picture, internal scale chosen as
 * scale=auto does, dm_auto_scale), read through the presenter's path
 * (pvr_vk_read_slot_scaled: the area filter when it shrinks).  The pattern is
 * pixel art's worst case: a 1-texel checker, 1-texel lines and dots (glyph
 * strokes).  The reference is the exact one: each native pixel a square of
 * (output / 480) pixels, its coverage averaged.  Fails on a mean error over
 * PRES2D_MEAN levels or a worst pixel over PRES2D_WORST (a blend of a texel's
 * neighbour: a soft or uneven edge).  A linear blit of the same internal
 * picture is printed for comparison.  MSAA off and 4x.  For D2 (flag 14, the prescale
 * uncapped) at every output; for STILLBLEED (released: k <= 4) at 1080 and
 * 1440 only, its 4K figure printed (each texel edge keeps 10% of the next at
 * 5x: mean error about 3, worst about 40). */
#define PRES2D_MEAN 1.0
#define PRES2D_WORST 8.0
int dm_auto_scale(int out_w, int out_h, float wide, int max_scale);   /* display_modes.c */
int dm_integer_scale(int out_w, int out_h, float wide, int max_scale);
void dm_present_rect(int cw, int ch, float aspect, int integer, int *dx, int *dy, int *dw, int *dh);
static uint32_t pres2d_texel(uint32_t x, uint32_t y) {
    if (y < 64) return ((x ^ y) & 1) ? 0xFFF0E0C0u : 0xFF202830u;                   /* 1-texel checker */
    if (y < 128) return ((x % 7) == 3 || (y % 9) == 4) ? 0xFFF0E0C0u : 0xFF202830u;   /* 1-texel strokes */
    if (y < 192) return ((x % 5) == 1 && (y % 3) == 1) ? 0xFFFFFFFFu : 0xFF102040u;    /* dots */
    uint32_t g = (x / 3 + y / 5) % 11;   /* glyph-like blocks with 1-texel gaps */
    return g < 2 ? 0xFF000000u : g < 9 ? 0xFFE8D8B0u : 0xFF603020u;
}
static void pres2d_scene(pvr_rlist *rl, pvr_texture **texp) {
    frame_defaults(rl, 640, 480);
    if (!*texp) {
        pvr_texture *t = (pvr_texture *)calloc(1, sizeof *t);
        t->width = t->height = 256;
        t->levels = 1;
        t->level_off[1] = 256 * 256;
        t->texels = (uint32_t *)malloc(256 * 256 * 4);
        t->key = 0x2D2D2D;
        for (uint32_t y = 0; y < 256; y++)
            for (uint32_t x = 0; x < 256; x++) t->texels[y * 256 + x] = pres2d_texel(x, y);
        *texp = t;
    }
    add_textures(rl, texp, 1);
    background(rl, 0xFF000000u);
    pvr_draw_state st;
    memset(&st, 0, sizeof st);
    st.depth_mode = 7; st.depth_write = 1; st.textured = 1; st.texture = 0; st.shading = 0; st.linear = 1;
    st.fog = 2; st.screen2d = 1;
    pvr_vertex q[4];
    memset(q, 0, sizeof q);
    for (int k = 0; k < 4; k++) {
        q[k].x = 192.f + (float)(k & 1) * 256.f;
        q[k].y = 112.f + (float)(k >> 1) * 256.f;
        q[k].z = 0.5f;
        q[k].u = (float)(k & 1);
        q[k].v = (float)(k >> 1);
        q[k].base = 0xFFFFFFFFu;
    }
    pvr_vertex a[3] = {q[0], q[1], q[2]}, b[3] = {q[1], q[3], q[2]};
    add_tri(rl, &st, a);
    add_tri(rl, &st, b);
}
/* one channel of the native picture (the quad over black) */
static double pres2d_native(int x, int y, int c) {
    if (x < 192 || x >= 448 || y < 112 || y >= 368) return 0.0;
    return (double)(pres2d_texel((uint32_t)(x - 192), (uint32_t)(y - 112)) >> (16 - 8 * c) & 255);
}
/* exact coverage of native pixels at f output pixels each, at output (ox, oy) */
static double pres2d_ideal(int ox, int oy, double f, int c) {
    double ax = ox / f, bx = (ox + 1) / f, ay = oy / f, by = (oy + 1) / f, s = 0.0, ws = 0.0;
    for (int y = (int)floor(ay); y < (int)ceil(by); y++) {
        double wy = fmin(by, y + 1.0) - fmax(ay, (double)y);
        if (wy <= 0) continue;
        for (int x = (int)floor(ax); x < (int)ceil(bx); x++) {
            double wx = fmin(bx, x + 1.0) - fmax(ax, (double)x);
            if (wx <= 0) continue;
            s += pres2d_native(x, y, c) * wx * wy;
            ws += wx * wy;
        }
    }
    return s / ws;
}
/* the control: a linear blit (VK_FILTER_LINEAR, pixel centres) of hi (W x H, RGBA R low) at output (ox, oy) */
static double pres2d_linear(const uint32_t *hi, uint32_t W, uint32_t H, uint32_t dw, uint32_t dh, int ox, int oy, int c) {
    double px = (ox + 0.5) * W / dw - 0.5, py = (oy + 0.5) * H / dh - 0.5;
    int x0 = (int)floor(px), y0 = (int)floor(py);
    double fx = px - x0, fy = py - y0, s = 0.0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int x = x0 + i < 0 ? 0 : x0 + i >= (int)W ? (int)W - 1 : x0 + i;
            int y = y0 + j < 0 ? 0 : y0 + j >= (int)H ? (int)H - 1 : y0 + j;
            s += (double)(hi[(size_t)y * W + x] >> (8 * c) & 255) * (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
        }
    return s;
}
static void run_present_2d(pvr_backend *gpu) {
    static pvr_texture *tex;
    int saved_hud = g_hostopt.hud_filter;
    g_hostopt.hud_filter = HUDF_SHARP;
    /* -1080: D2's integer scaling on a 1920x1080 screen (display.h dm_present_rect: 1280x960 at 2x) */
    static const int outs[] = {1080, 1440, 2160, -1080}, aas[] = {0, 2};
    sh4rt_game_id saved_game = g_sh4rt_game;
    for (int gi = 0; gi < 2; gi++)
    for (size_t ai = 0; ai < 2; ai++)
        for (size_t oi = 0; oi < 4; oi++) {
            const int whole = outs[oi] < 0;
            if (whole && gi) continue;   /* D2 only */
            g_sh4rt_game = gi ? SH4RT_GAME_ILLBLEED : SH4RT_GAME_D2;
            pvr_vk_set_aa(aas[ai]);
            pvr_rlist rl;
            pres2d_scene(&rl, &tex);
            uint32_t dh = (uint32_t)(whole ? -outs[oi] : outs[oi]), dw = dh * 4 / 3;
            unsigned S = (unsigned)dm_auto_scale((int)dw, (int)dh, 1.f, 8);
            if (whole) {   /* the screen is 16:9; the picture 480n high in it */
                int sw = (int)dh * 16 / 9, sh = (int)dh, rx, ry, rw, rh;
                dm_present_rect(sw, sh, 4.f / 3.f, 1, &rx, &ry, &rw, &rh);
                dw = (uint32_t)rw;
                dh = (uint32_t)rh;
                S = (unsigned)dm_integer_scale(sw, sh, 1.f, 8);
                if (dw != 640 * S || dh != 480 * S) { printf("present 2D integer: rect %ux%u at %ux\n", dw, dh, S); g_fail++; }
            }
            uint32_t W = 640 * S, H = 480 * S;
            uint32_t *nat = (uint32_t *)malloc((size_t)640 * 480 * 4), *hi = (uint32_t *)malloc((size_t)W * H * 4);
            uint32_t *pres = NULL, pw = 0, ph = 0;
            if (!nat || !hi) abort();
            pvr_vk_select_slot(PVR_VK_SCRATCH);
            int ok = gpu->render_high(gpu, &rl, S, nat, hi) &&
                     (dw == W ? pvr_vk_read_slot(PVR_VK_SCRATCH, &pres, &pw, &ph)
                              : pvr_vk_read_slot_scaled(PVR_VK_SCRATCH, &pres, dw, dh));
            if (!ok) { printf("present 2D %u lines: render or readback failed\n", dh); g_fail++; }
            else {
                /* the quad and a 4-pixel margin; pres is RGBA (R low) as hi */
                double f = (double)dh / 480.0, err = 0.0, lin = 0.0, worst = 0.0;
                int x0 = (int)(188 * f), x1 = (int)(452 * f), y0 = (int)(108 * f), y1 = (int)(372 * f);
                size_t n = 0;
                for (int y = y0; y < y1; y++)
                    for (int x = x0; x < x1; x++)
                        for (int c = 0; c < 3; c++) {
                            double want = pres2d_ideal(x, y, f, c);
                            double got = (double)(pres[(size_t)y * dw + x] >> (8 * c) & 255);
                            double e = fabs(got - want);
                            err += e;
                            if (e > worst) worst = e;
                            lin += fabs(pres2d_linear(hi, W, H, dw, dh, x, y, c) - want);
                            n++;
                        }
                err /= (double)n;
                lin /= (double)n;
                /* the internal frame against the native picture scaled S x by whole pixels */
                double ierr = 0.0, iworst = 0.0;
                size_t in = 0;
                for (uint32_t y = 112 * S; y < 368 * S; y++)
                    for (uint32_t x = 192 * S; x < 448 * S; x++)
                        for (int c = 0; c < 3; c++) {
                            double e = fabs((double)(hi[(size_t)y * W + x] >> (8 * c) & 255) -
                                            pres2d_native((int)(x / S), (int)(y / S), c));
                            ierr += e;
                            if (e > iworst) iworst = e;
                            in++;
                        }
                printf("  internal %ux frame vs whole-pixel scaling: mean %.2f, worst %.0f\n", S, ierr / (double)in, iworst);
                int reduce = W > dw;
                int pass = err <= PRES2D_MEAN && worst <= PRES2D_WORST;
                int judged = !gi || dh <= 1440;   /* STILLBLEED: its released 4K behaviour is reported */
                printf("present 2D %s%s %s, %ux%u output (internal %ux, %ux%u%s): mean error %.2f, worst %.0f; "
                       "a linear blit: %.2f: %s\n",
                       gi ? "STILLBLEED" : "D2", whole ? " integer" : "", aas[ai] ? "msaa4" : "no AA", dw, dh, S, W, H, reduce ? ", area filter" : ", 1:1", err, worst, lin,
                       !judged ? "reported" : pass ? "ok" : "FAIL");
                if (judged && !pass) g_fail++;
                if (g_out) {
                    char p[1024];
                    snprintf(p, sizeof p, "%s/present_2d_%s%s_%u_%s.bmp", g_out, gi ? "ill" : "d2", whole ? "_int" : "", dh, aas[ai] ? "msaa4" : "noaa");
                    write_rgba_bmp(p, pres, dw, dh);
                }
            }
            free(pres);
            free(nat);
            free(hi);
            free(rl.verts);
            free(rl.draws);
            free((void *)rl.textures);
        }
    pvr_vk_set_aa(0);
    g_sh4rt_game = saved_game;
    g_hostopt.hud_filter = saved_hud;
}

static int has_suffix(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* ------------------------------------------------------------------------
 * Per-pixel list growth with renders in flight (--oit-grow [--grow-mib M]):
 * a translucency scene (run_oit's variant 1) at --scale (default 2) drawn as
 * deferred renders, as the game draws; each of 3 rounds puts 4 renders in
 * flight, makes the next one grow the fragment buffer (as the 3/4-full
 * grow-ahead does: pvr_vk_test_oit_grow), then one more, and completes them.
 * Checks: every picture equals the synchronous one drawn before any growth
 * (bit for bit), the buffer grew each round, and the old buffers were
 * retired and freed on the worker (pvr_vk.c retire_buffer; with
 * ILLBLEED_VK_RETIRE=0, the wait-and-free path: none retired).  Prints the
 * render thread's time of each growing render_async call (the emulation
 * thread's stall) for before / after measurements, and the longest
 * render_async and fence wait of deferred renders for 80 ms after each round
 * (while the worker frees the old buffer) against the same before any
 * growth; --grow-mib M grows in three equal steps to M MiB (default: 1.5 x
 * each round). */
static unsigned g_grow_mib;
static void run_oit_grow(pvr_backend *gpu, int check) {
    printf("oit-grow:\n");
    if (!gpu->render_async) { printf("  no deferred renders: skipped\n"); return; }
    const char *re = getenv("ILLBLEED_VK_RETIRE");
    const int retire = !(re && *re == '0');
    oscene s;
    oit_build(&s, 1);
    pvr_rlist rl;
    oit_rlist(&rl, &s, 0);
    const unsigned scale = g_scale > 1 ? g_scale : 2;
    pvr_vk_set_scale(scale);
    pvr_vk_set_tr_order(0);   /* always the lists */
    pvr_vk_select_slot(PVR_VK_SCRATCH);
    const size_t n = (size_t)s.w * s.h;
    enum { INFL = 4, NPIC = INFL + 2, ROUNDS = 3 };
    uint32_t *ref = (uint32_t *)malloc(n * 4), *tmp = (uint32_t *)malloc(n * 4), *pic[NPIC];
    if (!ref || !tmp) abort();
    for (int i = 0; i < NPIC; i++)
        if (!(pic[i] = (uint32_t *)malloc(n * 4))) abort();
    if (!gpu->render(gpu, &rl, ref)) { printf("  FAIL: the reference render failed\n"); g_fail++; goto done; }
    {   /* code review D2-2 N3: a growth with no render in flight (the first
         * translucent frame of a session replacing the pre-size buffer) is
         * not held until a pause: to the worker at once */
        while (pvr_vk_pending()) pvr_vk_finish();
        pvr_vk_retire_stats a, b;
        pvr_vk_get_retire_stats(&a);
        const uint32_t c = pvr_vk_oit_capacity();
        pvr_vk_test_oit_grow(c + c / 2);
        int ok = gpu->render_async(gpu, &rl, tmp) == 2;
        while (pvr_vk_pending()) ok &= pvr_vk_finish();
        pvr_vk_get_retire_stats(&b);
        const unsigned ret = b.retired - a.retired, unheld = b.unheld - a.unheld, fb = b.fallbacks - a.fallbacks;
        printf("  growth with no render in flight: %.1f -> %.1f MiB, %u retired (%u not held), %u fallback(s); "
               "held now %u (%.1f MiB)\n", c * 32.0 / 1048576.0, pvr_vk_oit_capacity() * 32.0 / 1048576.0, ret, unheld,
               fb, b.held_now, b.held_now_mib);
        if (check && (!ok || memcmp(tmp, ref, n * 4) || (retire && !fb && (ret != 1 || unheld != 1 || b.held_now)))) {
            printf("  FAIL: %s\n", !ok ? "a render failed" : memcmp(tmp, ref, n * 4) ? "the picture differs"
                                                       : "the buffer replaced with no render in flight was held");
            g_fail++;
        }
        pvr_vk_retire_flush();   /* the worker done with it: the rounds below count from here */
    }
    pvr_vk_retire_stats st0;
    pvr_vk_get_retire_stats(&st0);
    const uint32_t cap0 = pvr_vk_oit_capacity();
    double worst = 0, base_max = 0, base_wait = 0;
    for (double b0 = now_ms(); now_ms() - b0 < 80.0;) {   /* the same, nothing being freed */
        const double a = now_ms();
        if (gpu->render_async(gpu, &rl, tmp) != 2) break;
        if (now_ms() - a > base_max) base_max = now_ms() - a;
        if (pvr_vk_pending() >= 2) {
            const double w0 = now_ms();
            pvr_vk_finish();
            if (now_ms() - w0 > base_wait) base_wait = now_ms() - w0;
        }
    }
    while (pvr_vk_pending()) pvr_vk_finish();
    for (int r = 0; r < ROUNDS; r++) {
        const uint32_t cap = pvr_vk_oit_capacity();
        uint64_t want = (uint64_t)cap + cap / 2;
        if (g_grow_mib) want = cap0 + ((uint64_t)g_grow_mib * 1048576 / 32 - cap0) * (uint64_t)(r + 1) / ROUNDS;
        if (want > (1u << 26)) want = 1u << 26;
        int ok = 1;
        for (int i = 0; i < INFL; i++) ok &= gpu->render_async(gpu, &rl, pic[i]) == 2;
        const int in_flight = pvr_vk_pending();
        pvr_vk_test_oit_grow((uint32_t)want);
        const double t0 = now_ms();
        ok &= gpu->render_async(gpu, &rl, pic[INFL]) == 2;   /* grows the buffer before recording */
        const double dt = now_ms() - t0;
        const uint32_t grown = pvr_vk_oit_capacity();
        ok &= gpu->render_async(gpu, &rl, pic[INFL + 1]) == 2;
        while (pvr_vk_pending()) ok &= pvr_vk_finish();
        /* the old buffer is now being freed on the worker: renders meanwhile
         * (does the free hold up the render thread inside the driver?) */
        double after_max = 0, after_wait = 0, after_t0 = now_ms();
        int after_n = 0;
        while (now_ms() - after_t0 < 80.0) {   /* as the game: deferred, two in flight */
            const double a = now_ms();
            ok &= gpu->render_async(gpu, &rl, tmp) == 2;
            const double d = now_ms() - a;
            if (d > after_max) after_max = d;
            after_n++;
            if (pvr_vk_pending() >= 2) {
                const double w0 = now_ms();
                ok &= pvr_vk_finish();
                if (now_ms() - w0 > after_wait) after_wait = now_ms() - w0;
            }
        }
        while (pvr_vk_pending()) ok &= pvr_vk_finish();
        int same = 0;
        for (int i = 0; i < NPIC; i++) same += !memcmp(pic[i], ref, n * 4);
        pvr_vk_retire_stats st;
        pvr_vk_get_retire_stats(&st);
        printf("  round %d: %.1f -> %.1f MiB with %d render(s) in flight: the growing render_async took %.2f ms "
               "(the growth %.2f ms); %d of %d pictures equal the reference; then %d deferred renders in 80 ms: "
               "longest render_async %.2f ms, longest fence wait %.2f ms (before the growths %.2f, %.2f)\n",
               r + 1, cap * 32.0 / 1048576.0, grown * 32.0 / 1048576.0, in_flight, dt, st.last_switch_ms, same, NPIC,
               after_n, after_max, after_wait, base_max, base_wait);
        if (dt > worst) worst = dt;
        if (check && (!ok || same != NPIC || grown < want)) {
            printf("  FAIL: round %d: %s\n", r + 1, !ok ? "a render failed" : same != NPIC ? "pictures differ" : "the buffer did not grow");
            g_fail++;
        }
    }
    {   /* held until a quiet moment (pvr_vk.c retire_poll): none freed during the
         * rounds, unless ILLBLEED_VK_RETIRE_HOLD=0 or a growth fell back */
        const char *he = getenv("ILLBLEED_VK_RETIRE_HOLD");
        const int hold = retire && !(he && *he == '0');
        pvr_vk_retire_stats st;
        pvr_vk_get_retire_stats(&st);
        const unsigned ret = st.retired - st0.retired, freed = st.freed - st0.freed;
        const unsigned af = st.alloc_flushes - st0.alloc_flushes;
        printf("  before the quiet moment: %u retired, %u freed, at most %u held at once (%s), %u freed early for a "
               "failed allocation\n", ret, freed, st.held_max, hold ? "held" : "not held", af);
        if (check && hold && ret && ((freed != 0 && !af) || st.held_max == 0)) {
            printf("  FAIL: a retired buffer was freed while the game ran (want it held until a pause)\n");
            g_fail++;
        }
        pvr_vk_retire_quiet();   /* as a pause does: to the worker */
    }
    pvr_vk_retire_flush();
    {
        pvr_vk_retire_stats st;
        pvr_vk_get_retire_stats(&st);
        const unsigned ret = st.retired - st0.retired, freed = st.freed - st0.freed, fb = st.fallbacks - st0.fallbacks;
        printf("  %s: retired %u, freed on the worker %u (longest free %.2f ms), wait-and-free fallbacks %u; "
               "longest growing render_async %.2f ms\n",
               retire ? "retire" : "ILLBLEED_VK_RETIRE=0", ret, freed, st.max_free_ms, fb, worst);
        /* a growth whose old + new did not fit (ILLBLEED_VK_TEST_OIT_GROW_FAIL=1)
         * takes the wait-and-free path instead of retiring */
        if (check && (retire ? (ret + fb != ROUNDS || freed != ret) : (ret != 0 || fb != 0))) {
            printf("  FAIL: %u buffers retired, %u freed, %u fallbacks (want %u retired + fallbacks, all retired freed)\n", ret,
                   freed, fb, retire ? ROUNDS : 0);
            g_fail++;
        }
    }
done:
    pvr_vk_set_tr_order(1);
    pvr_vk_set_scale(0);
    for (int i = 0; i < NPIC; i++) free(pic[i]);
    free(ref);
    free(tmp);
    free(rl.verts);
    free(rl.draws);
}

/* ------------------------------------------------------------------------
 * Overflow redraws with renders in flight (--oit-redo; code review D2-1 M1).
 * Deferred renders alternate between slots 0 and 1, as two framebuffers do;
 * the first (A, slot 0) is treated as overflowed (pvr_vk_test_oit_overflow).
 * Its redraw must go into the scratch slot, as later renders in flight (C, E)
 * draw into slot 0, and nothing else may be drawn again: one redraw, not one
 * for every later render of the slot.  A, C and E are different scenes, so a
 * stale picture shows: every readback must equal its own scene's, and slot
 * 0 must hold E's high-resolution picture, slot 1 the last one's.  Then two
 * renders (slots 0, 1) with the first overflowed: no later render draws into
 * slot 0, so the redraw goes there (and slot 0 holds it). */
static void run_oit_redo(pvr_backend *gpu, int check) {
    printf("oit-redo:\n");
    if (!gpu->render_async) { printf("  no deferred renders: skipped\n"); return; }
    oscene s[3];
    pvr_rlist rl[3];
    for (int v = 0; v < 3; v++) {
        oit_build(&s[v], v + 1);
        oit_rlist(&rl[v], &s[v], 0);
    }
    const unsigned scale = g_scale > 1 ? g_scale : 2;
    pvr_vk_set_scale(scale);
    pvr_vk_set_tr_order(0);   /* always the lists */
    const size_t n = (size_t)s[0].w * s[0].h, nh = n * scale * scale;
    enum { NR = 6 };
    uint32_t *ref[3], *refh[3], *pic[NR], *rd = NULL;
    for (int v = 0; v < 3; v++)
        if (!(ref[v] = (uint32_t *)malloc(n * 4)) || !(refh[v] = (uint32_t *)malloc(nh * 4))) abort();
    for (int i = 0; i < NR; i++)
        if (!(pic[i] = (uint32_t *)malloc(n * 4))) abort();
    int ok = 1;
    pvr_vk_select_slot(PVR_VK_SCRATCH);
    for (int v = 0; v < 3; v++) ok &= gpu->render_high(gpu, &rl[v], scale, ref[v], refh[v]) != 0;
    if (!ok) { printf("  FAIL: a reference render failed\n"); g_fail++; goto done; }
    for (int round = 0; round < 2; round++) {
        static const int slot1[NR] = {0, 1, 0, 1, 0, 1}, list1[NR] = {0, 0, 1, 0, 2, 0};
        static const int slot2[2] = {0, 1}, list2[2] = {1, 0};
        const int nr = round ? 2 : NR;
        const int *slot = round ? slot2 : slot1, *list = round ? list2 : list1;
        unsigned r0, s0, r1, s1;
        pvr_vk_test_redo_stats(&r0, &s0);
        pvr_vk_test_oit_overflow(1);
        for (int i = 0; i < nr; i++) {
            pvr_vk_select_slot(slot[i]);
            ok &= gpu->render_async(gpu, &rl[list[i]], pic[i]) == 2;
        }
        while (pvr_vk_pending()) ok &= pvr_vk_finish();
        pvr_vk_test_oit_overflow(0);
        pvr_vk_test_redo_stats(&r1, &s1);
        int same = 0;
        for (int i = 0; i < nr; i++) same += !memcmp(pic[i], ref[list[i]], n * 4);
        /* the newest render of each slot is what the slot holds */
        int slots_ok = 1;
        for (int sl = 0; sl < 2; sl++) {
            int last = -1;
            for (int i = 0; i < nr; i++)
                if (slot[i] == sl) last = i;
            uint32_t w = 0, h = 0;
            if (last < 0) continue;
            if (!pvr_vk_read_slot(sl, &rd, &w, &h) || (size_t)w * h != nh || memcmp(rd, refh[list[last]], nh * 4))
                slots_ok = 0;
        }
        const unsigned redos = r1 - r0, scratch = s1 - s0, want_scratch = round ? 0 : 1;
        printf("  round %d: %d renders in flight over slots 0 / 1, the first overflowed: %u redraw(s), %u into the scratch "
               "slot; %d of %d readbacks equal their scene; slots hold their newest picture: %s\n",
               round + 1, nr, redos, scratch, same, nr, slots_ok ? "yes" : "NO");
        if (check && (!ok || redos != 1 || scratch != want_scratch || same != nr || !slots_ok)) {
            printf("  FAIL: round %d: %s\n", round + 1,
                   !ok ? "a render failed" : redos != 1 ? "not exactly one redraw" : scratch != want_scratch ? "the redraw went to the wrong slot"
                   : same != nr ? "a readback differs" : "a slot holds an older picture");
            g_fail++;
        }
    }
done:
    pvr_vk_set_tr_order(1);
    pvr_vk_set_scale(0);
    pvr_vk_select_slot(PVR_VK_SCRATCH);
    free(rd);
    for (int i = 0; i < NR; i++) free(pic[i]);
    for (int v = 0; v < 3; v++) {
        free(ref[v]);
        free(refh[v]);
        free(rl[v].verts);
        free(rl[v].draws);
    }
}

static void run_path(const char *path, pvr_backend *gpu, int check) {
    if (has_suffix(path, ".rlist")) { run_file(path, gpu, check); return; }
    char **names = NULL;
    size_t n = 0, cap = 0;
#ifdef _WIN32
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\*.rlist", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { printf("%s: no .rlist files\n", path); g_fail++; return; }
    do {
        if (n == cap) { cap = cap ? cap * 2 : 64; names = (char **)realloc(names, cap * sizeof *names); }
        names[n] = (char *)malloc(strlen(path) + strlen(fd.cFileName) + 2);
        sprintf(names[n++], "%s/%s", path, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *dir = opendir(path);
    if (!dir) { printf("%s: cannot open\n", path); g_fail++; return; }
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (!has_suffix(e->d_name, ".rlist")) continue;
        if (n == cap) { cap = cap ? cap * 2 : 64; names = (char **)realloc(names, cap * sizeof *names); }
        names[n] = (char *)malloc(strlen(path) + strlen(e->d_name) + 2);
        sprintf(names[n++], "%s/%s", path, e->d_name);
    }
    closedir(dir);
#endif
    qsort(names, n, sizeof *names, cmp_str);
    for (size_t i = 0; i < n; i++) { run_file(names[i], gpu, check); free(names[i]); }
    free(names);
}

int main(int argc, char **argv) {
    int check = 0;
    pvr_soft_set_threads(0);
    pvr_backend *gpu = NULL;
    int paths = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--check")) check = 1;
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) g_scale = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tol") && i + 1 < argc) g_tol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cost")) g_cost = 1;
        else if (!strcmp(argv[i], "--no-volumes")) g_novol = 1;
        else if (!strcmp(argv[i], "--soft-only")) g_soft_only = 1;
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) g_reps = atoi(argv[++i]) > 0 ? atoi(argv[i]) : 1;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) pvr_soft_set_threads(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--hw") && i + 1 < argc) g_hw = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--aa") && i + 1 < argc) {   /* off msaa2 msaa4 msaa8 ssaa2 (display.h) */
            const char *a = argv[++i];
            static const char *const names[] = {"off", "msaa2", "msaa4", "msaa8", "ssaa2"};
            int k = 0;
            for (int j = 0; j < 5; j++)
                if (!strcmp(a, names[j])) k = j;
            pvr_vk_set_aa(k);
        }
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            g_out = argv[++i];
#ifdef _WIN32
            CreateDirectoryA(g_out, NULL);
#endif
        }
        else if (!strcmp(argv[i], "--present")) {
            if (!paths++) {
                gpu = pvr_vk_backend();
                if (!gpu) { printf("test_gpu: SKIP (no Vulkan 1.3 device)\n"); return 77; }
                printf("GPU: %s\n", pvr_vk_device_name());
            }
            run_present(gpu);
            run_present_2d(gpu);
        }
        else if (!strcmp(argv[i], "--grow-mib") && i + 1 < argc) g_grow_mib = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--oit-grow")) {
            if (!paths++) {
                gpu = pvr_vk_backend();
                if (!gpu) { printf("test_gpu: SKIP (no Vulkan 1.3 device)\n"); return 77; }
                printf("GPU: %s\n", pvr_vk_device_name());
            }
            run_oit_grow(gpu, check);
        }
        else if (!strcmp(argv[i], "--oit-redo")) {
            if (!paths++) {
                gpu = pvr_vk_backend();
                if (!gpu) { printf("test_gpu: SKIP (no Vulkan 1.3 device)\n"); return 77; }
                printf("GPU: %s\n", pvr_vk_device_name());
            }
            run_oit_redo(gpu, check);
        }
        else if (!strcmp(argv[i], "--synthetic")) {
            if (!paths++) {
                gpu = pvr_vk_backend();
                if (!gpu) { printf("test_gpu: SKIP (no Vulkan 1.3 device)\n"); return 77; }
                printf("GPU: %s; tolerance %d per channel\n", pvr_vk_device_name(), g_tol);
            }
            run_synthetic(gpu, check);
        } else if (g_soft_only) {
            paths++;
            run_path(argv[i], NULL, 0);
        } else {
            if (!paths++) {
                gpu = pvr_vk_backend();
                if (!gpu) { printf("test_gpu: SKIP (no Vulkan 1.3 device)\n"); return 77; }
                printf("GPU: %s; tolerance %d per channel\n", pvr_vk_device_name(), g_tol);
            }
            run_path(argv[i], gpu, check);
        }
    }
    if (!paths) { printf("usage: test_gpu [--check] [--scale N] [--tol T] [--out dir] <dir|file.rlist>...\n"); return 2; }
    if (g_soft_only) {
        printf("test_gpu --soft-only: %d lists, all pictures %016llx, soft %.1f ms in all (fastest of %d each); %d failures\n",
               g_files, (unsigned long long)g_soft_hash, g_soft_ms, g_reps, g_fail);
        return g_fail ? 1 : 0;
    }
    printf("test_gpu: %d lists, worst %.3f%% pixels > %d; total soft %.1f ms, gpu %.1f ms (1x); %d failures\n", g_files,
           g_worst_pct, g_tol, g_soft_ms, g_gpu_ms, g_fail);
    return g_fail ? 1 : 0;
}
