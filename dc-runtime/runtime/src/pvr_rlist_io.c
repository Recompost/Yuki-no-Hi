/* Render list files: a frame's complete backend input (frame parameters,
 * vertices, draws with resolved state, modifier volumes, decoded textures
 * with mips), so a captured game frame can be replayed through any backend
 * offline (runtime/tests/test_gpu.c).  Written by pvr_display.c when
 * ILLBLEED_RLIST_DUMP is set.
 *
 * Format (little endian, host struct layouts; the header records their
 * sizes and a mismatch is refused):
 *   "PVRL" u32 version, u32 sizeof(pvr_frame_params), sizeof(pvr_vertex),
 *   sizeof(pvr_draw); pvr_frame_params; u32 nverts, ndraws, ntex;
 *   u32 triangles, culled, unsupported, translucent_sorted;
 *   version 3: u32 nmvtris, has_verts2, sizeof(pvr_mvtri);
 *   vertices; version 3 with has_verts2: verts2 (nverts); draws;
 *   version 3: modifier volume triangles; per texture: u32 width, height,
 *   levels, level_off[12], u64 key, texels (level_off[levels] words).
 * Version 2 files (no modifier volumes: pvr_frame_params up to wide, pvr_draw
 * up to count) and version 3 files (pvr_frame_params up to shadow_scale)
 * still load, with the new fields zero.
 */
#include "pvr.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RL_VERSION 4u   /* 2: frame.autosort / frame.wide, draw screen2d; 3: modifier volumes; 4: frame.hw, half_offset */
#define V2_FRAME_BYTES ((uint32_t)offsetof(pvr_frame_params, shadow_scale))
#define V3_FRAME_BYTES ((uint32_t)offsetof(pvr_frame_params, hw))
#define V2_DRAW_BYTES ((uint32_t)offsetof(pvr_draw, mod))

static int w32(FILE *f, uint32_t v) { return fwrite(&v, 4, 1, f) == 1; }
static int r32(FILE *f, uint32_t *v) { return fread(v, 4, 1, f) == 1; }

int pvr_rlist_save(const pvr_rlist *rl, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    uint32_t has2 = rl->verts2 != NULL;
    int ok = fwrite("PVRL", 1, 4, f) == 4 && w32(f, RL_VERSION) && w32(f, (uint32_t)sizeof(pvr_frame_params)) &&
             w32(f, (uint32_t)sizeof(pvr_vertex)) && w32(f, (uint32_t)sizeof(pvr_draw)) &&
             fwrite(&rl->frame, sizeof rl->frame, 1, f) == 1 && w32(f, rl->nverts) && w32(f, rl->ndraws) &&
             w32(f, rl->ntex) && w32(f, rl->triangles) && w32(f, rl->culled) && w32(f, rl->unsupported) &&
             w32(f, rl->translucent_sorted) && w32(f, rl->nmvtris) && w32(f, has2) &&
             w32(f, (uint32_t)sizeof(pvr_mvtri));
    if (ok && rl->nverts) ok = fwrite(rl->verts, sizeof(pvr_vertex), rl->nverts, f) == rl->nverts;
    if (ok && rl->nverts && has2) ok = fwrite(rl->verts2, sizeof(pvr_vertex), rl->nverts, f) == rl->nverts;
    if (ok && rl->ndraws) ok = fwrite(rl->draws, sizeof(pvr_draw), rl->ndraws, f) == rl->ndraws;
    if (ok && rl->nmvtris) ok = fwrite(rl->mvtris, sizeof(pvr_mvtri), rl->nmvtris, f) == rl->nmvtris;
    for (uint32_t i = 0; ok && i < rl->ntex; i++) {
        const pvr_texture *t = rl->textures[i];
        ok = w32(f, t->width) && w32(f, t->height) && w32(f, t->levels) &&
             fwrite(t->level_off, sizeof t->level_off, 1, f) == 1 && fwrite(&t->key, 8, 1, f) == 1 &&
             fwrite(t->texels, 4, t->level_off[t->levels], f) == t->level_off[t->levels];
    }
    if (fclose(f) != 0) ok = 0;
    return ok;
}

void pvr_rlist_free_loaded(pvr_rlist *rl) {
    for (uint32_t i = 0; i < rl->ntex; i++) {
        pvr_texture *t = (pvr_texture *)rl->textures[i];
        if (t) { free(t->texels); free(t); }
    }
    pvr_rlist_free(rl);
}

int pvr_rlist_load(pvr_rlist *rl, const char *path) {
    memset(rl, 0, sizeof *rl);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char magic[4];
    uint32_t ver = 0, sf = 0, sv = 0, sd = 0, has2 = 0, smv = (uint32_t)sizeof(pvr_mvtri);
    int ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "PVRL", 4) && r32(f, &ver) && (ver >= 2 && ver <= RL_VERSION) &&
             r32(f, &sf) && r32(f, &sv) && sv == sizeof(pvr_vertex) && r32(f, &sd);
    if (ok) {   /* versions 2 and 3: the older, shorter frame parameters (and draws) */
        uint32_t want_f = ver == 2 ? V2_FRAME_BYTES : ver == 3 ? V3_FRAME_BYTES : (uint32_t)sizeof(pvr_frame_params);
        uint32_t want_d = ver == 2 ? V2_DRAW_BYTES : (uint32_t)sizeof(pvr_draw);
        ok = sf == want_f && sd == want_d && fread(&rl->frame, sf, 1, f) == 1;
        if (ver < 4) rl->frame.half_offset = 7;   /* the console's boot value, which both games keep */
    }
    ok = ok && r32(f, &rl->nverts) && r32(f, &rl->ndraws) && r32(f, &rl->ntex) && r32(f, &rl->triangles) &&
         r32(f, &rl->culled) && r32(f, &rl->unsupported) && r32(f, &rl->translucent_sorted);
    if (ok && ver >= 3) ok = r32(f, &rl->nmvtris) && r32(f, &has2) && r32(f, &smv) && smv == sizeof(pvr_mvtri);
    if (ok && (rl->nverts > (1u << 26) || rl->ndraws > (1u << 24) || rl->ntex > (1u << 20) || rl->nmvtris > (1u << 24)))
        ok = 0;
    if (ok) {
        rl->verts = (pvr_vertex *)malloc((size_t)(rl->nverts ? rl->nverts : 1) * sizeof(pvr_vertex));
        rl->draws = (pvr_draw *)calloc(rl->ndraws ? rl->ndraws : 1, sizeof(pvr_draw));
        rl->textures = (const pvr_texture **)calloc(rl->ntex ? rl->ntex : 1, sizeof *rl->textures);
        rl->cap_verts = rl->nverts;
        rl->cap_draws = rl->ndraws;
        rl->cap_tex = rl->ntex;
        ok = rl->verts && rl->draws && rl->textures;
        if (ok && has2) {
            rl->verts2 = (pvr_vertex *)malloc((size_t)(rl->nverts ? rl->nverts : 1) * sizeof(pvr_vertex));
            rl->cap_verts2 = rl->nverts;
            ok = rl->verts2 != NULL;
        }
        if (ok && rl->nmvtris) {
            rl->mvtris = (pvr_mvtri *)malloc((size_t)rl->nmvtris * sizeof(pvr_mvtri));
            rl->cap_mvtris = rl->nmvtris;
            ok = rl->mvtris != NULL;
        }
    }
    if (ok && rl->nverts) ok = fread(rl->verts, sizeof(pvr_vertex), rl->nverts, f) == rl->nverts;
    if (ok && rl->nverts && has2) ok = fread(rl->verts2, sizeof(pvr_vertex), rl->nverts, f) == rl->nverts;
    for (uint32_t i = 0; ok && i < rl->ndraws; i++) ok = fread(&rl->draws[i], sd, 1, f) == 1;
    if (ok && rl->nmvtris) ok = fread(rl->mvtris, sizeof(pvr_mvtri), rl->nmvtris, f) == rl->nmvtris;
    uint32_t loaded = 0;
    for (uint32_t i = 0; ok && i < rl->ntex; i++) {
        pvr_texture *t = (pvr_texture *)calloc(1, sizeof *t);
        if (!t) { ok = 0; break; }
        rl->textures[i] = t;
        loaded = i + 1;
        ok = r32(f, &t->width) && r32(f, &t->height) && r32(f, &t->levels) && t->levels >= 1 && t->levels <= 11 &&
             fread(t->level_off, sizeof t->level_off, 1, f) == 1 && fread(&t->key, 8, 1, f) == 1 &&
             t->level_off[t->levels] <= (1u << 24);
        if (ok) {
            t->texels = (uint32_t *)malloc((size_t)t->level_off[t->levels] * 4 + 4);
            ok = t->texels && fread(t->texels, 4, t->level_off[t->levels], f) == t->level_off[t->levels];
        }
    }
    for (uint32_t i = 0; ok && i < rl->ndraws; i++) {
        const pvr_draw *d = &rl->draws[i];
        if ((uint64_t)d->first + d->count > rl->nverts || (d->st.texture >= 0 && (uint32_t)d->st.texture >= rl->ntex) ||
            d->mod > PVR_MOD_TWO ||
            (d->mod == PVR_MOD_TWO && (!rl->verts2 || (d->st2.texture >= 0 && (uint32_t)d->st2.texture >= rl->ntex))))
            ok = 0;
    }
    fclose(f);
    if (!ok) {
        rl->ntex = loaded;
        pvr_rlist_free_loaded(rl);
        return 0;
    }
    return 1;
}
