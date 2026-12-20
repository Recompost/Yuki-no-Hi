/* The shadow checker (shadow.c) on store-queue code: small guest functions in
 * RAM (SH-4 machine code, run by the shadow interpreter) with hand-written
 * "translated" twins (C on the sh4.h macros, as the translator emits them).
 * Each twin can be told to make one mistake; the checker must report every
 * mistake as a mismatch and every faithful twin as a match:
 *   - SQ bursts to the TA FIFO, to main RAM and to the direct texture path,
 *   - QACR written inside the call (also through the area-7 mirror),
 *   - byte / word / long stores into both queues,
 *   - an MMIO store (abandoned, never compared),
 *   - the positive control ILLBLEED_SHADOW_FAULT=sq,
 *   - --shadow-replay of a recorded store-queue mismatch.
 * argv[1]: a folder for the report and case files. */
#include "sh4.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

/* which mistake the translated twins make (0 = none) */
enum { BUG_NONE, BUG_DATA, BUG_QACR, BUG_SQ_STATE };
static int g_bug;

#define F1 0x8C010000u   /* 8 long stores into a queue at r4 (r5, r5+1, ...), PREF @r4 */
#define F2 0x8C010100u   /* QACR at r6 = r7; byte store r5 at r4; PREF @r4 */
#define F3 0x8C010200u   /* byte at r4, word at r4+2, long at r4+32 (the other queue); PREF there */
#define F4 0x8C010300u   /* long store r5 at r4 (MMIO here: abandoned) */

static void f1(sh4_ctx *c);
static void f2(sh4_ctx *c);
static void f3(sh4_ctx *c);
static void f4(sh4_ctx *c);

static void f1(sh4_ctx *c) {
    SH4_POLL_ENTRY(c, F1, f1);
    for (uint32_t i = 0; i < 8; i++) {
        if (i) c->r[5] += 1;
        WR32(c->r[4] + 4 * i, c->r[5] ^ (g_bug == BUG_DATA && i == 3 ? 0x100u : 0u));
    }
    sh4_pref(c, c->r[4]);
}
static void f2(sh4_ctx *c) {
    SH4_POLL_ENTRY(c, F2, f2);
    WR32(c->r[6], c->r[7] ^ (g_bug == BUG_QACR ? 4u : 0u));
    WR8(c->r[4], c->r[5]);
    sh4_pref(c, c->r[4]);
}
static void f3(sh4_ctx *c) {
    SH4_POLL_ENTRY(c, F3, f3);
    if (g_bug != BUG_SQ_STATE) WR8(c->r[4], c->r[5]);
    c->r[4] += 2;
    WR16(c->r[4], c->r[5]);
    c->r[4] += 30;
    WR32(c->r[4], c->r[5]);
    sh4_pref(c, c->r[4]);
}
static void f4(sh4_ctx *c) {
    SH4_POLL_ENTRY(c, F4, f4);
    WR32(c->r[4], c->r[5]);
}

/* the generated tables (dispatch.c) for these four */
const uint32_t sh4_func_addrs[] = {F1, F2, F3, F4};
const sh4_func sh4_func_ptrs[] = {f1, f2, f3, f4};
const uint32_t sh4_func_count = 4;
const uint32_t sh4_hle_addrs[1] = {0};
const uint32_t sh4_hle_count = 0;
const uint32_t sh4rt_addr_sygFbrCurrent = 0;

static void put_code(sh4_ctx *c, uint32_t addr, const uint16_t *op, int n) {
    memcpy(c->ram + SH4_RAM_OFF(addr), op, (size_t)n * 2);
}

static sh4_shadow_totals g_t0;
static void mark(void) { sh4_shadow_get_totals(&g_t0); }
/* totals since mark() */
static sh4_shadow_totals since(void) {
    sh4_shadow_totals t;
    sh4_shadow_get_totals(&t);
    t.checks -= g_t0.checks; t.matched -= g_t0.matched; t.mismatched -= g_t0.mismatched;
    t.abandoned -= g_t0.abandoned; t.sq_checks -= g_t0.sq_checks; t.sq_dev_bursts -= g_t0.sq_dev_bursts;
    t.sq_ram_bursts -= g_t0.sq_ram_bursts; t.sq_mismatched -= g_t0.sq_mismatched;
    return t;
}

static void call(sh4_ctx *c, sh4_func f, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r7) {
    c->r[4] = r4; c->r[5] = r5; c->r[6] = r6; c->r[7] = r7;
    c->next_event = 0;   /* the entry poll runs (the checker keeps it at 0 itself) */
    f(c);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    MKDIR(dir);
    static char rep[1100], env[1200];
    snprintf(rep, sizeof rep, "%s/shadow_test_report.txt", dir);
    snprintf(env, sizeof env, "ILLBLEED_SHADOW_OUT=%s", rep);
    _putenv("ILLBLEED_SHADOW=all");
    _putenv(env);
    _putenv("ILLBLEED_SHADOW_FAULT=sq");

    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;
    c->sr_rest = 0x700000F0u;   /* MD RB BL, interrupts masked */
    static const uint16_t c1[] = {0x2452, 0x7501, 0x1451, 0x7501, 0x1452, 0x7501, 0x1453, 0x7501, 0x1454, 0x7501,
                                  0x1455, 0x7501, 0x1456, 0x7501, 0x1457, 0x0483, 0x000B, 0x0009};
    static const uint16_t c2[] = {0x2672, 0x2450, 0x0483, 0x000B, 0x0009};
    static const uint16_t c3[] = {0x2450, 0x7402, 0x2451, 0x741E, 0x2452, 0x0483, 0x000B, 0x0009};
    static const uint16_t c4[] = {0x2452, 0x000B, 0x0009};
    put_code(c, F1, c1, (int)(sizeof c1 / 2));
    put_code(c, F2, c2, (int)(sizeof c2 / 2));
    put_code(c, F3, c3, (int)(sizeof c3 / 2));
    put_code(c, F4, c4, (int)(sizeof c4 / 2));
    sh4_shadow_totals t;

    /* 1. positive control: the first burst the interpreter records has one bit flipped */
    sh4rt_reg_set(SH4RT_QACR0, 4u << 2);   /* SQ0 -> area 4: TA FIFO */
    mark();
    call(c, f1, 0xE0000000u, 0x00000000u, 0, 0);
    t = since();
    CHECK(t.checks == 1 && t.mismatched == 1 && t.sq_mismatched == 1 && t.sq_dev_bursts == 1);
    CHECK(c->r[5] == 7);   /* the translated code ran */

    /* 2. a burst to the TA, faithful: matched */
    mark();
    call(c, f1, 0xE0000000u, 0x00000000u, 0, 0);
    t = since();
    CHECK(t.checks == 1 && t.matched == 1 && t.sq_checks == 1 && t.sq_dev_bursts == 1 && t.sq_mismatched == 0);

    /* 3. one wrong word in the burst: mismatch (recorded as a case, replayed below) */
    g_bug = BUG_DATA;
    mark();
    call(c, f1, 0xE0000000u, 0x00000000u, 0, 0);
    t = since();
    CHECK(t.mismatched == 1 && t.sq_mismatched == 1);
    g_bug = BUG_NONE;

    /* 4. a burst to main RAM: compared as RAM */
    sh4rt_reg_set(SH4RT_QACR0, 3u << 2);
    mark();
    call(c, f1, 0xE0123440u, 0xA0A00000u, 0, 0);
    t = since();
    CHECK(t.matched == 1 && t.sq_ram_bursts == 1 && t.sq_dev_bursts == 0);
    CHECK(sh4_read32(c, 0x8C123440u) == 0xA0A00000u && sh4_read32(c, 0x8C12345Cu) == 0xA0A00007u);
    g_bug = BUG_DATA;
    mark();
    call(c, f1, 0xE0123440u, 0xB0B00000u, 0, 0);
    t = since();
    CHECK(t.mismatched == 1 && t.sq_ram_bursts == 1 && t.sq_dev_bursts == 0);   /* RAM (and SQ0) differ */
    g_bug = BUG_NONE;

    /* 5. the direct texture path (target 0x11000040 -> texture memory, 64-bit path) */
    sh4rt_reg_set(SH4RT_QACR0, 4u << 2);
    mark();
    call(c, f1, 0xE1000040u, 0xC0C00000u, 0, 0);
    t = since();
    CHECK(t.matched == 1 && t.sq_dev_bursts == 1);
    CHECK(sh4_read32(c, 0xA4000040u) == 0xC0C00000u && sh4_read32(c, 0xA400005Cu) == 0xC0C00007u);

    /* 6. QACR1 set inside the call, SQ1 burst: in P4 and through the area-7 mirror */
    sh4rt_reg_set(SH4RT_QACR1, 3u << 2);
    mark();
    call(c, f2, 0xE0000020u, 0x5A, SH4RT_QACR1, 4u << 2);
    call(c, f2, 0xE0000020u, 0x5B, 0x1F00003Cu, 4u << 2);
    t = since();
    CHECK(t.checks == 2 && t.matched == 2 && t.sq_dev_bursts == 2);
    CHECK(sh4rt_reg_get(SH4RT_QACR1) == (4u << 2));
    g_bug = BUG_QACR;   /* wrong area: a different QACR and burst target */
    mark();
    call(c, f2, 0xE0000020u, 0x5C, SH4RT_QACR1, 4u << 2);
    t = since();
    CHECK(t.mismatched == 1 && t.sq_mismatched == 1);
    g_bug = BUG_NONE;

    /* 7. byte, word and long stores in both queues (the queues' state is compared) */
    sh4rt_reg_set(SH4RT_QACR1, 4u << 2);
    mark();
    call(c, f3, 0xE0000000u, 0x12345678u, 0, 0);
    t = since();
    CHECK(t.matched == 1 && t.sq_dev_bursts == 1);
    CHECK(sh4_sq_mem[0][0] == 0x78 && sh4_sq_mem[0][2] == 0x78 && sh4_sq_mem[0][3] == 0x56);
    memset(sh4_sq_mem, 0, sizeof sh4_sq_mem);
    g_bug = BUG_SQ_STATE;   /* the byte store left out: only SQ0's state differs */
    mark();
    call(c, f3, 0xE0000000u, 0x12345678u, 0, 0);
    t = since();
    CHECK(t.mismatched == 1 && t.sq_mismatched == 1);
    g_bug = BUG_NONE;

    /* 8. an MMIO store: abandoned, the translated code runs normally */
    mark();
    call(c, f4, 0xA05F6900u, 0x11u, 0, 0);
    t = since();
    CHECK(t.checks == 1 && t.abandoned == 1 && t.matched == 0 && t.mismatched == 0);

    /* 9. replay: the wrong-word case reproduces, the positive-control case does not */
    {
        char cs[1200];
        g_bug = BUG_DATA;
        snprintf(cs, sizeof cs, "%s/shadow_%08X_2.case", dir, F1);
        CHECK(sh4_shadow_replay(cs) == 1);
        g_bug = BUG_NONE;
        snprintf(cs, sizeof cs, "%s/shadow_%08X_0.case", dir, F1);
        CHECK(sh4_shadow_replay(cs) == 0);
    }

    printf("test_shadow: %d passed, %d failed (report %s)\n", g_pass, g_fail, rep);
    return g_fail ? 1 : 0;
}
