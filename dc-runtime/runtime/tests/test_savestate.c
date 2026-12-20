/* Save states (savestate.c): the quick-save backup rotation on the writer
 * thread.  Each F5 renames quicksave.ilbstate to quicksave.1.ilbstate, .1 to
 * .2, ... (SS_QUICK_BACKUPS kept).  A rename that fails (here: a backup held
 * open without sharing) must stop the rotation with the quick save still in
 * place, so the caller does not replace it and no generation is lost. */
#include "../src/savestate.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static char g_dir[MAX_PATH], g_quick[MAX_PATH + 32];

static void name(int k, char *out, size_t cap) {
    if (k == 0) snprintf(out, cap, "%s", g_quick);
    else snprintf(out, cap, "%s\\quicksave.%d.ilbstate", g_dir, k);
}

static void put(int k, const char *text) {
    char p[MAX_PATH + 32];
    name(k, p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", p); exit(2); }
    fputs(text, f);
    fclose(f);
}

/* the file's text, "" if missing */
static const char *get(int k) {
    static char buf[8][64];
    static int n;
    char *b = buf[n++ & 7], p[MAX_PATH + 32];
    name(k, p, sizeof p);
    b[0] = 0;
    FILE *f = fopen(p, "rb");
    if (f) {
        size_t r = fread(b, 1, 63, f);
        b[r] = 0;
        fclose(f);
    }
    return b;
}

static void clear(void) {
    for (int k = 0; k <= SS_QUICK_BACKUPS + 1; k++) {
        char p[MAX_PATH + 32];
        name(k, p, sizeof p);
        DeleteFileA(p);
    }
}

/* ---- crafted state files (review H1): the load-time checks ---- */

/* savestate.c's format-2 FIBERS records, as written (a well-formed set must
 * read back exactly, which checks this copy of the layout) */
typedef struct { uint32_t entry, entry_sp, ret, call_sp, site; } t_frame;
typedef struct {
    uint32_t r[16], rbank[8], t, s, q, m, sr_rest, gbr, vbr, ssr, spc, sgr, dbr, mach, macl, pr, fpscr, fpul;
    uint32_t fr[16], xf[16];
    uint64_t cycles, next_event;
    uint32_t cpi_x, cpi_acc;
} t_cpu;
typedef struct {
    int32_t idx, kind, lvl, n;
    int32_t live, fresh_sy, preempt, poll_n;
    uint32_t entry, stack_top, syrec, sytoken;
    uint32_t slot_buf, slot_sp, slot_ret, pad;
    t_cpu regs;
} t_rec;

static uint8_t g_pay[1 << 16];
static size_t g_pay_n, g_sec_at;

static void pay(const void *p, size_t n) {
    memcpy(g_pay + g_pay_n, p, n);
    g_pay_n += n;
}
static void fib_begin(int32_t nfib) {
    g_pay_n = 0;
    pay("CPU\0\0\0\0\0", 8);   /* another section first: skipped by the peek */
    uint64_t four = 4;
    uint32_t junk = 0x12345678u;
    pay(&four, 8);
    pay(&junk, 4);
    pay("FIBERS\0\0", 8);
    g_sec_at = g_pay_n;
    uint64_t zero = 0;
    pay(&zero, 8);
    uint32_t hdr[6] = {0x100, 0x8C100000u, 1, 0x8D000000u, 0x8C010000u, 0x8C020000u};
    pay(hdr, sizeof hdr);
    pay(&nfib, 4);
}
static void fib_rec(int32_t idx, int32_t kind, int32_t lvl, int32_t n, int32_t poll_n, int32_t frames) {
    t_rec r;
    memset(&r, 0, sizeof r);
    r.idx = idx; r.kind = kind; r.lvl = lvl; r.n = n; r.poll_n = poll_n;
    r.live = 1;
    pay(&r, sizeof r);
    for (int32_t i = 0; i < frames; i++) {
        t_frame f = {0x8C010000u + 0x100u * (uint32_t)i, 0x8D000000u - 0x40u * (uint32_t)i, 0, 0, 0};
        pay(&f, sizeof f);
    }
}
static int fib_end(void) {
    uint64_t len = g_pay_n - g_sec_at - 8;
    memcpy(g_pay + g_sec_at, &len, 8);
    char why[256] = "";
    int ok = sh4rt_ss_check_fibers(g_pay, g_pay_n, why, sizeof why);
    if (!ok) printf("  refused: %s\n", why);
    return ok;
}

static void test_crafted(void) {
    /* header sizes */
    CHECK(sh4rt_ss_sizes_ok(1, 35u << 20, 9u << 20));
    CHECK(sh4rt_ss_sizes_ok(0, 4096, 4096));
    CHECK(!sh4rt_ss_sizes_ok(0, 1ull << 30, 4096));    /* raw 1 GiB from a 4 KiB block */
    CHECK(!sh4rt_ss_sizes_ok(0, 4096, 8192));
    CHECK(!sh4rt_ss_sizes_ok(1, 1ull << 30, 4096));
    CHECK(!sh4rt_ss_sizes_ok(1, 4096, 1ull << 40));
    CHECK(!sh4rt_ss_sizes_ok(1, 0, 16));
    CHECK(!sh4rt_ss_sizes_ok(0, 0, 0));
    CHECK(!sh4rt_ss_sizes_ok(2, 4096, 4096));            /* unknown flag */

    /* a well-formed set: main + a Shinobi fiber */
    fib_begin(2); fib_rec(0, 0, 0, 1, 0, 1); fib_rec(1, 1, 0, 2, 3, 2);
    CHECK(fib_end());
    fib_begin(3); fib_rec(0, 0, 0, 1, 0, 1); fib_rec(32, 2, 8, 64, 0, 64); fib_rec(5, 1, 0, 1, 0, 1);
    CHECK(fib_end());
    /* the review's case: a non-main record at index 0 (spawned as g_fibers[-1]) */
    fib_begin(2); fib_rec(0, 0, 0, 1, 0, 1); fib_rec(0, 1, 0, 1, 0, 1);
    CHECK(!fib_end());
    fib_begin(1); fib_rec(0, 1, 0, 1, 0, 1);
    CHECK(!fib_end());
    /* main somewhere else; no main; two records for one fiber */
    fib_begin(2); fib_rec(3, 0, 0, 1, 0, 1); fib_rec(1, 1, 0, 1, 0, 1);
    CHECK(!fib_end());
    fib_begin(1); fib_rec(1, 1, 0, 1, 0, 1);
    CHECK(!fib_end());
    fib_begin(3); fib_rec(0, 0, 0, 1, 0, 1); fib_rec(2, 1, 0, 1, 0, 1); fib_rec(2, 2, 0, 1, 0, 1);
    CHECK(!fib_end());
    /* values out of range: kind, idx, lvl, frame count, poll round */
    static const int32_t bad[][5] = {
        {1, 3, 0, 1, 0}, {1, -1, 0, 1, 0}, {33, 1, 0, 1, 0}, {-1, 1, 0, 1, 0}, {1, 1, 9, 1, 0},
        {1, 1, -1, 1, 0}, {1, 1, 0, 0, 0}, {1, 1, 0, 65, 0}, {1, 1, 0, -5, 0}, {1, 1, 0, 1, 4},
        {1, 1, 0, 1, -1}, {0x7FFFFFFF, 1, 0x7FFFFFFF, 1, 0},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fib_begin(2);
        fib_rec(0, 0, 0, 1, 0, 1);
        int32_t n = bad[i][3];
        fib_rec(bad[i][0], bad[i][1], bad[i][2], n, bad[i][4], n > 0 && n <= 64 ? n : 1);
        CHECK(!fib_end());
    }
    /* fiber counts; frames missing from the section */
    fib_begin(0);
    CHECK(!fib_end());
    fib_begin(34);
    for (int i = 0; i < 34; i++) fib_rec(i, i ? 1 : 0, 0, 1, 0, 1);
    CHECK(!fib_end());
    fib_begin(2); fib_rec(0, 0, 0, 1, 0, 1); fib_rec(1, 1, 0, 10, 0, 3);
    CHECK(!fib_end());
    /* no FIBERS section at all; a section length past the payload */
    g_pay_n = 0;
    pay("CPU\0\0\0\0\0", 8);
    uint64_t z = 0;
    pay(&z, 8);
    char why[256];
    CHECK(!sh4rt_ss_check_fibers(g_pay, g_pay_n, why, sizeof why));
    fib_begin(1); fib_rec(0, 0, 0, 1, 0, 1);
    uint64_t huge = ~0ull;
    memcpy(g_pay + g_sec_at, &huge, 8);
    CHECK(!sh4rt_ss_check_fibers(g_pay, g_pay_n, why, sizeof why));
}

/* ---- crafted headers and module sections (review round 2 N3) ---- */

/* savestate.c's file header, as written */
typedef struct {
    char magic[8];
    uint32_t version, flags, gen_id, layout;
    uint64_t bin_hash, raw_size, stored_size, payload_hash, vblank, cycles;
} t_header;
#define T_SS_LAYOUT 3u   /* = SS_LAYOUT in savestate.c */

static int header_ok(uint32_t version, uint32_t layout, uint32_t flags, uint64_t raw, uint64_t stored, char *why) {
    t_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, "ILBSTATE", 8);
    h.version = version;
    h.layout = layout;
    h.flags = flags;
    h.raw_size = raw;
    h.stored_size = stored;
    return sh4rt_ss_header_ok(&h, sizeof h, why, 256);
}

void aica_state_io(ss_io *io);
void pvr_ta_state_io(ss_io *io);
void sh4rt_sched_state_io(sh4_ctx *c, ss_io *io);
uint32_t pvr_ta_write(const uint32_t unit[8]);
void pvr_ta_reset(void);

/* the layouts the patches below rely on (each module's state_io order) */
#define T_AICA_REGS 0x8000u   /* AICA_SIZE in aica.c */
#include "arm7.h"
#include "../src/aica_voice.h"
#include "pvr.h"
static size_t aica_steps_at(void) { return T_AICA_REGS + sizeof(arm7) + 4 + 4; }   /* g_regs, ARM7, running, budget */
static size_t aica_voice_at(int i) { return aica_steps_at() + 12 + (size_t)i * sizeof(aica_voice); }

static int g_patch_voice, g_patch_value;
static size_t p_none(uint8_t *b, size_t n) { (void)b; return n; }
static size_t p_filter_phase(uint8_t *b, size_t n) {
    int32_t v = g_patch_value;
    memcpy(b + aica_voice_at(g_patch_voice) + offsetof(aica_voice, filter_phase), &v, 4);
    return n;
}
static size_t p_env_phase(uint8_t *b, size_t n) {
    int32_t v = g_patch_value;
    memcpy(b + aica_voice_at(g_patch_voice) + offsetof(aica_voice, phase), &v, 4);
    return n;
}
static size_t p_timer_step(uint8_t *b, size_t n) {
    uint32_t v = (uint32_t)g_patch_value;
    memcpy(b + aica_steps_at() + 4, &v, 4);   /* timer B */
    return n;
}
/* pvr_ta: g_yfill is followed by seven 32-bit converter variables at the end */
static size_t p_yfill(uint8_t *b, size_t n) {
    uint32_t v = (uint32_t)g_patch_value;
    memcpy(b + n - 32, &v, 4);
    return n;
}
/* a list of one open strip (one vertex) made empty: counts 0, the strip and
 * its vertex taken out; g_strip_open stays set */
static size_t p_empty_open_strip(uint8_t *b, size_t n) {
    uint32_t zero = 0;
    memcpy(b, &zero, 4);       /* nstrips */
    memcpy(b + 4, &zero, 4);   /* nverts */
    size_t cut = sizeof(pvr_strip) + sizeof(pvr_vertex);
    memmove(b + 16, b + 16 + cut, n - 16 - cut);
    return n - cut;
}
/* the TA section's list: counts and has2 (16 bytes), strips, vertices, the
 * second vertex set when has2, volume triangles */
static uint32_t ta_u32(const uint8_t *b, size_t at) { uint32_t v; memcpy(&v, b + at, 4); return v; }
static size_t ta_verts2_at(const uint8_t *b) { return 16 + ta_u32(b, 0) * sizeof(pvr_strip) + ta_u32(b, 4) * sizeof(pvr_vertex); }
static size_t ta_mv_at(const uint8_t *b) { return ta_verts2_at(b) + (ta_u32(b, 12) ? ta_u32(b, 4) * sizeof(pvr_vertex) : 0); }
/* a list with a two-parameter strip saved without its second set (has2 0) */
static size_t p_drop_verts2(uint8_t *b, size_t n) {
    size_t at = ta_verts2_at(b), cut = ta_u32(b, 4) * sizeof(pvr_vertex);
    uint32_t zero = 0;
    memcpy(b + 12, &zero, 4);
    memmove(b + at, b + at + cut, n - at - cut);
    return n - cut;
}
static size_t p_strip_clip(uint8_t *b, size_t n) {   /* strip 0's user clip */
    uint16_t v = (uint16_t)g_patch_value;
    memcpy(b + 16 + offsetof(pvr_strip, clip) + 2 * (size_t)g_patch_voice, &v, 2);
    return n;
}
static size_t p_mv_cull(uint8_t *b, size_t n) {   /* volume triangle 0's cull mode */
    b[ta_mv_at(b) + offsetof(pvr_mvtri, cull)] = (uint8_t)g_patch_value;
    return n;
}
/* the TA's own user clip (g_uclip): before g_objlist_sets, g_yblk and the YUV words */
static size_t p_uclip(uint8_t *b, size_t n) {
    uint16_t v = (uint16_t)g_patch_value;
    memcpy(b + n - 32 - 384 - 8 - 8 + 2 * (size_t)g_patch_voice, &v, 2);
    return n;
}
/* a user tile clip, then a one-vertex strip that clips inside it */
static void ta_clip_list(void) {
    static const uint32_t clip[8] = {0x20000000u, 0, 0, 0, 2, 3, 40, 20};
    static const uint32_t poly[8] = {0x80020000u, 0, 0, 0, 0, 0, 0, 0};   /* polygon, opaque, clip inside */
    static const uint32_t vert[8] = {0xF0000000u, 0, 0, 0, 0, 0, 0xFFFFFFFFu, 0};
    pvr_ta_reset();
    pvr_ta_write(clip);
    pvr_ta_write(poly);
    pvr_ta_write(vert);
}
static size_t p_sched_count(uint8_t *b, size_t n) {
    int32_t v = 0x7FFFFFFF;
    memcpy(b, &v, 4);
    return n;
}
static void sched_io(ss_io *io) { sh4rt_sched_state_io(NULL, io); }

static void test_crafted_sections(void) {
    char why[256];
    /* headers: format 1 refused with its reason, other formats, layout, sizes */
    CHECK(header_ok(2, T_SS_LAYOUT, 1, 35u << 20, 9u << 20, why));
    CHECK(!header_ok(1, 0, 0, 4096, 4096, why) && strstr(why, "format 1"));
    CHECK(!header_ok(3, T_SS_LAYOUT, 0, 4096, 4096, why) && strstr(why, "format 3"));
    CHECK(!header_ok(2, T_SS_LAYOUT + 1, 0, 4096, 4096, why) && strstr(why, "layout"));
    CHECK(!header_ok(2, T_SS_LAYOUT, 1, 1ull << 30, 4096, why) && strstr(why, "payload sizes"));
    CHECK(!header_ok(2, T_SS_LAYOUT, 0, 4096, 8192, why));
    t_header bad;
    memset(&bad, 0, sizeof bad);
    memcpy(bad.magic, "NOTSTATE", 8);
    CHECK(!sh4rt_ss_header_ok(&bad, sizeof bad, why, sizeof why));
    CHECK(!sh4rt_ss_header_ok(&bad, 8, why, sizeof why));

    /* AICA: as saved it loads; a filter or amplitude envelope phase outside
     * 0..3, or a timer step of 0 or over 128, is refused */
    CHECK(sh4rt_ss_section_test(aica_state_io, p_none, why, sizeof why));
    static const int phases[] = {-1, 4, 0x7FFFFFFF};
    for (size_t i = 0; i < sizeof phases / sizeof phases[0]; i++) {
        g_patch_voice = (int)i * 31;
        g_patch_value = phases[i];
        CHECK(!sh4rt_ss_section_test(aica_state_io, p_filter_phase, why, sizeof why) && strstr(why, "AICA voice"));
        CHECK(!sh4rt_ss_section_test(aica_state_io, p_env_phase, why, sizeof why) && strstr(why, "AICA voice"));
    }
    g_patch_voice = 63;
    g_patch_value = 3;
    CHECK(sh4rt_ss_section_test(aica_state_io, p_filter_phase, why, sizeof why));   /* release: fine */
    g_patch_value = 0;
    CHECK(!sh4rt_ss_section_test(aica_state_io, p_timer_step, why, sizeof why) && strstr(why, "timer step"));
    g_patch_value = 256;
    CHECK(!sh4rt_ss_section_test(aica_state_io, p_timer_step, why, sizeof why));
    g_patch_value = 128;
    CHECK(sh4rt_ss_section_test(aica_state_io, p_timer_step, why, sizeof why));

    /* TA: the YUV fill index indexes a 384-byte block */
    pvr_ta_reset();
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_none, why, sizeof why));
    g_patch_value = 383;
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_yfill, why, sizeof why));
    static const int fills[] = {384, 0x1000, -1};
    for (size_t i = 0; i < sizeof fills / sizeof fills[0]; i++) {
        g_patch_value = fills[i];
        CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_yfill, why, sizeof why) && strstr(why, "YUV"));
    }
    /* an open strip: fine with its strip in the list, refused with none */
    pvr_ta_reset();
    uint32_t global[8] = {0x80000000u, 0, 0, 0, 0, 0, 0, 0};   /* polygon, opaque list, packed colour */
    uint32_t vert[8] = {0xE0000000u, 0, 0, 0, 0, 0, 0xFFFFFFFFu, 0};   /* no end of strip */
    pvr_ta_write(global);
    pvr_ta_write(vert);
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_none, why, sizeof why));
    CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_empty_open_strip, why, sizeof why) && strstr(why, "strip open"));
    pvr_ta_reset();

    /* the per-strip fields (review round 3, not reached by it): the TA's own
     * values load; a strip's user clip out of its tile range, the TA's own
     * clip out of range, and a two-parameter strip without its second set
     * are refused */
    uint32_t v_end[8] = {0xF0000000u, 0, 0, 0, 0, 0, 0xFFFFFFFFu, 0};   /* end of strip */
    ta_clip_list();
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_none, why, sizeof why));
    /* (a refused section is left loaded here, without the real loader's
     * undo: the list is built again before each case) */
    static const int clips[][2] = {{0, 64}, {2, 64}, {1, 32}, {3, 32}, {2, 0xFFFF}};
    for (size_t i = 0; i < sizeof clips / sizeof clips[0]; i++) {
        g_patch_voice = clips[i][0];
        g_patch_value = clips[i][1];
        ta_clip_list();
        CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_strip_clip, why, sizeof why) && strstr(why, "strip user clip"));
        ta_clip_list();
        CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_uclip, why, sizeof why) && strstr(why, "TA user clip"));
    }
    g_patch_voice = 2;
    g_patch_value = 63;
    ta_clip_list();
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_strip_clip, why, sizeof why));
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_uclip, why, sizeof why));
    pvr_ta_reset();
    uint32_t g_two[8] = {0x80000040u, 0, 0, 0, 0, 0, 0, 0};   /* polygon, two volumes, packed colour */
    pvr_ta_write(g_two);
    pvr_ta_write(v_end);
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_none, why, sizeof why));
    CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_drop_verts2, why, sizeof why) && strstr(why, "second vertex set"));
    /* a modifier volume triangle's cull mode (0..3) */
    pvr_ta_reset();
    uint32_t mvh[8] = {0x81000000u, 3u << 27, 0, 0, 0, 0, 0, 0};   /* opaque modifier volume, cull 3 */
    uint32_t mvv[8] = {0xE0000000u, 0, 0, 0, 0, 0, 0, 0};
    pvr_ta_write(mvh);
    pvr_ta_write(mvv);
    pvr_ta_write(mvv);   /* the triangle's second half (64-byte vertex) */
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_none, why, sizeof why));
    g_patch_value = 3;
    CHECK(sh4rt_ss_section_test(pvr_ta_state_io, p_mv_cull, why, sizeof why));
    g_patch_value = 4;
    CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_mv_cull, why, sizeof why) && strstr(why, "cull mode"));
    g_patch_value = 255;
    CHECK(!sh4rt_ss_section_test(pvr_ta_state_io, p_mv_cull, why, sizeof why) && strstr(why, "cull mode"));
    pvr_ta_reset();

    /* scheduler: a huge event count fails at once instead of looping */
    DWORD t0 = GetTickCount();
    CHECK(!sh4rt_ss_section_test(sched_io, p_sched_count, why, sizeof why) && strstr(why, "device events"));
    CHECK(GetTickCount() - t0 < 1000);
}

/* ---- a load after a save that was not written (review round 2 N9, round 3 R3-7) ---- */
static void test_load_after_failed_save(void) {
    /* F5, then F9 half a second later while the writer is still busy: the
     * load follows that save, and is cancelled if it failed */
    sh4rt_ss_test_writer(1, 0);
    sh4rt_ss_request(1, NULL, 0);
    sh4rt_ss_test_writer(0, 1);            /* the write then failed */
    CHECK(sh4rt_ss_test_load_check() == 1);
    sh4rt_ss_test_writer(1, 0);
    sh4rt_ss_request(1, NULL, 0);
    sh4rt_ss_test_writer(0, 0);            /* written: the load goes ahead */
    CHECK(sh4rt_ss_test_load_check() == 0);
    sh4rt_ss_test_writer(1, 0);            /* Shift+F9 the same */
    sh4rt_ss_load_backup(0);
    sh4rt_ss_test_writer(0, 1);
    CHECK(sh4rt_ss_test_load_check() == 1);
    sh4rt_ss_test_writer(1, 0);            /* a slot's Load button (a path) the same */
    sh4rt_ss_request(1, "slot1.ilbstate", 0);
    sh4rt_ss_test_writer(0, 1);
    CHECK(sh4rt_ss_test_load_check() == 1);
    /* no save being written: an older failure (already shown) does not
     * cancel a later load */
    sh4rt_ss_test_writer(0, 1);
    sh4rt_ss_request(1, NULL, 0);
    CHECK(sh4rt_ss_test_load_check() == 0);
    /* a save is never cancelled */
    sh4rt_ss_test_writer(1, 0);
    sh4rt_ss_request(0, NULL, 0);
    sh4rt_ss_test_writer(0, 1);
    CHECK(sh4rt_ss_test_load_check() == 0);
    sh4rt_ss_test_writer(0, 0);
    /* a save never replaces a load still waiting for its safe point (Back +
     * LB, then RB; F9 then F5): the save would move the state about to be
     * loaded to backup 1 */
    sh4rt_ss_request(1, NULL, 0);
    sh4rt_ss_request(0, NULL, 0);
    CHECK(sh4rt_ss_test_req() == 1);
    sh4rt_ss_test_load_check();
    /* a load after a save still queues behind it, as before (req_slot) */
    sh4rt_ss_request(0, NULL, 0);
    sh4rt_ss_request(1, NULL, 0);
    CHECK(sh4rt_ss_test_req() == 2 && sh4rt_ss_pending());
    sh4rt_ss_test_load_check();
}

/* ---- the call-chain records under deep recursion (Yuki no Hi 0.5.5) ----
 * D2 after the plane's boss fight: 0x8C05EFB4 recursed deeper than the 64
 * records a host fiber keeps, on the main fiber, and the records dropped the
 * OUTERMOST frame to make room: the boot entry, C start-up and main loop,
 * never entered again, so every later save failed ("no tracked caller")
 * until a restart.  Here: boot -> start-up -> main loop -> a recursion
 * `depth` deep, which returns; then the main loop calls the safe point. */
#define B_SP   0x8C00F400u
#define B_PR   0x8C000120u
#define F_BOOT 0x8C010000u
#define F_INIT 0x8C076600u
#define F_LOOP 0x8C010EE4u
#define F_REC  0x8C05EFB4u
#define F_REC_SITE 0x8C05F000u
#define LOOP_CALL_SP 0x8C00F3F0u

static void chain_prologue(sh4_ctx *c) {
    c->r[15] = B_SP; c->pr = B_PR;       sh4rt_ss_enter(c, F_BOOT);
    c->pr = 0x8C010010u;                 sh4rt_ss_call(c, F_BOOT);
    sh4rt_ss_enter(c, F_INIT);
    c->r[15] = 0x8C00F3FCu; c->pr = 0x8C076610u;
    sh4rt_ss_call(c, F_INIT);
    sh4rt_ss_enter(c, F_LOOP);
}

/* the recursion: returns 1 if a check made at its deepest point refused */
static int chain_recurse(sh4_ctx *c, int depth, char *why, size_t wn) {
    c->r[15] = LOOP_CALL_SP; c->pr = 0x8C010F00u;
    sh4rt_ss_call(c, F_LOOP);
    for (int d = 0; d < depth; d++) {
        sh4rt_ss_enter(c, F_REC);        /* entry SP = the caller's call SP */
        c->r[15] -= 8u;
        c->pr = F_REC_SITE;
        sh4rt_ss_call(c, F_REC);
    }
    /* at the deepest point: never a safe chain (not at the safe point, and
     * with the recursion past the limit, not even recorded whole) */
    return !sh4rt_ss_test_collect(c, B_SP, B_PR, 0, why, wn);
}

static int chain_case(int depth, char *why, size_t wn, int *deep_refused) {
    static sh4_ctx c;
    memset(&c, 0, sizeof c);
    sh4rt_ss_test_collect(&c, 0, 0, 1, why, wn);
    chain_prologue(&c);
    *deep_refused = chain_recurse(&c, depth, why, wn);
    if (depth > 64) printf("  at depth %d: %s\n", depth, why);
    /* every recursion frame returned; the main loop's next calls */
    c.r[15] = LOOP_CALL_SP; c.pr = 0x8C010F0Cu;
    sh4rt_ss_call(&c, F_LOOP);           /* njWaitVSync */
    c.r[15] = LOOP_CALL_SP; c.pr = 0x8C010F00u;
    sh4rt_ss_call(&c, F_LOOP);           /* the per-frame function: the safe point */
    return sh4rt_ss_test_collect(&c, B_SP, B_PR, 0, why, wn);
}

static void test_deep_chain(void) {
    char why[512];
    int deep;
    int ok = chain_case(10, why, sizeof why, &deep);
    if (!ok) printf("  depth 10: %s\n", why);
    CHECK(ok);
    static const int depths[] = {63, 64, 65, 100, 1000};
    for (size_t i = 0; i < sizeof depths / sizeof depths[0]; i++) {
        ok = chain_case(depths[i], why, sizeof why, &deep);
        if (!ok) printf("  depth %d, back at the safe point: %s\n", depths[i], why);
        CHECK(ok);                       /* the old records: "no tracked caller" from 64 on */
        CHECK(deep);                     /* never safe in the middle of it */
    }
    /* deep again after a safe point: still fine afterwards */
    static sh4_ctx c;
    memset(&c, 0, sizeof c);
    sh4rt_ss_test_collect(&c, 0, 0, 1, why, sizeof why);
    chain_prologue(&c);
    for (int round = 0; round < 3; round++) {
        CHECK(chain_recurse(&c, 300, why, sizeof why));
        c.r[15] = LOOP_CALL_SP; c.pr = 0x8C010F00u;
        sh4rt_ss_call(&c, F_LOOP);
        ok = sh4rt_ss_test_collect(&c, B_SP, B_PR, 0, why, sizeof why);
        if (!ok) printf("  round %d: %s\n", round, why);
        CHECK(ok);
    }
    sh4rt_ss_test_collect(&c, 0, 0, 1, why, sizeof why);
}

/* ILLBLEED_CPI across a load: the running rate is kept (a state saved without
 * the variable no longer turns an oracle-timing run back to 1); the same
 * rate keeps the file's fraction */
static void test_cpi(void) {
    uint32_t x = 0, acc = 0;
    const uint32_t cpi4 = 3u * 65536u;   /* ILLBLEED_CPI=4 */
    CHECK(sh4rt_ss_test_cpi(0, cpi4, &x, &acc));
    CHECK(x == cpi4 && acc == 0);
    CHECK(sh4rt_ss_test_cpi(cpi4, 0, &x, &acc));
    CHECK(x == 0 && acc == 0);
    CHECK(sh4rt_ss_test_cpi(cpi4, cpi4, &x, &acc));
    CHECK(x == cpi4 && acc == 123);
    CHECK(sh4rt_ss_test_cpi(0, 0, &x, &acc));
    CHECK(x == 0 && acc == 123);
}

int main(void) {
    test_cpi();
    test_deep_chain();
    test_crafted();
    test_crafted_sections();
    char tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(g_dir, sizeof g_dir, "%sstillbleed_test_savestate_%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(g_dir, NULL);
    _putenv_s("ILLBLEED_SAVESTATE_DIR", g_dir);   /* the quick slot's folder: nothing beside the test */
    test_load_after_failed_save();
    snprintf(g_quick, sizeof g_quick, "%s\\quicksave.ilbstate", g_dir);
    clear();

    /* nothing to rotate */
    CHECK(sh4rt_ss_rotate_backups(g_quick) == 0);
    CHECK(!strcmp(get(1), ""));

    /* the first rotation: quick -> 1 */
    put(0, "A");
    CHECK(sh4rt_ss_rotate_backups(g_quick) == 1);
    CHECK(!strcmp(get(0), "") && !strcmp(get(1), "A"));
    put(0, "B");
    CHECK(sh4rt_ss_rotate_backups(g_quick) == 1);
    CHECK(!strcmp(get(1), "B") && !strcmp(get(2), "A"));

    /* full: the oldest goes, nothing beyond SS_QUICK_BACKUPS */
    clear();
    put(0, "Q");
    put(1, "1");
    put(2, "2");
    put(3, "3");
    put(4, "4");
    put(5, "5");
    CHECK(sh4rt_ss_rotate_backups(g_quick) == 1);
    CHECK(!strcmp(get(1), "Q") && !strcmp(get(2), "1") && !strcmp(get(3), "2") && !strcmp(get(4), "3") &&
          !strcmp(get(5), "4"));
    CHECK(!strcmp(get(6), ""));

    /* a gap (backup 2 missing): skipped, nothing lost */
    clear();
    put(0, "Q");
    put(1, "1");
    put(3, "3");
    CHECK(sh4rt_ss_rotate_backups(g_quick) == 1);
    CHECK(!strcmp(get(1), "Q") && !strcmp(get(2), "1") && !strcmp(get(4), "3"));

    /* a rename fails (backup 2 open without sharing): -1, the quick save and
     * backup 1 untouched, every backup still somewhere */
    clear();
    put(0, "Q");
    put(1, "1");
    put(2, "2");
    put(3, "3");
    char p2[MAX_PATH + 32];
    name(2, p2, sizeof p2);
    HANDLE h = CreateFileA(p2, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(sh4rt_ss_rotate_backups(g_quick) == -1);
    CloseHandle(h);
    CHECK(!strcmp(get(0), "Q"));
    CHECK(!strcmp(get(1), "1"));
    CHECK(!strcmp(get(2), "2"));
    CHECK(!strcmp(get(4), "3"));   /* 3 -> 4 had gone through before 2 -> 3 failed */

    /* the quick save itself cannot be moved */
    clear();
    put(0, "Q");
    put(1, "1");
    h = CreateFileA(g_quick, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(sh4rt_ss_rotate_backups(g_quick) == -1);
    CloseHandle(h);
    CHECK(!strcmp(get(0), "Q") && !strcmp(get(2), "1"));

    clear();
    RemoveDirectoryA(g_dir);
    printf("test_savestate: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
