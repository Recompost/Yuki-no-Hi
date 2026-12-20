/* Tests for the SH-4 interpreter fallback (runtime/src/interp.c):
 * delay slots and loops, calls into translated functions, nested
 * interpretation through sh4_call, RTS/JMP/RTE, FPU double / pair modes and
 * the entry-point log.  Provides its own tiny "translated function" table
 * (instead of stub_funcs.c). */
#include "sh4.h"
#include "sh4rt.h"
#include "sh4interp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* ---- "translated" functions ---- */
static int g_native_a, g_native_tail;
static uint32_t g_native_a_pr;

static void native_a(sh4_ctx *c) {          /* 0x8C020000 */
    g_native_a++;
    g_native_a_pr = c->pr;
    c->r[5] = c->r[1] + 100;
}
static void native_tail(sh4_ctx *c) {       /* 0x8C020100 */
    g_native_tail++;
    c->r[2] = 0x1234;
}

const uint32_t sh4_func_count = 2;
const uint32_t sh4_func_addrs[2] = {0x8C020000u, 0x8C020100u};
const sh4_func sh4_func_ptrs[2] = {native_a, native_tail};
const uint32_t sh4rt_addr_sygFbrCurrent = 0;

/* ---- helpers ---- */
static sh4_ctx g_c;

static void w16(uint32_t a, uint32_t v) { sh4_write16(&g_c, a, v); }
static void w32(uint32_t a, uint32_t v) { sh4_write32(&g_c, a, v); }
static void prog(uint32_t a, const uint16_t *ops, int n) {
    for (int i = 0; i < n; i++) w16(a + 2u * (uint32_t)i, ops[i]);
}
static void reset_regs(sh4_ctx *c) {
    memset(c->r, 0, sizeof c->r);
    c->r[15] = 0x8C0F0000u;
    c->pr = 0xDEAD0000u;
    c->t = 0;
    c->next_event = UINT64_MAX;
}
static int file_count(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    char line[256];
    int n = 0;
    if (!f) return -1;
    while (fgets(line, sizeof line, f))
        if (strstr(line, needle)) n++;
    fclose(f);
    return n;
}

#define LOG_PATH "test_interp_entries.txt"

int main(void) {
    sh4_ctx *c = &g_c;
    remove(LOG_PATH);
#ifdef _WIN32
    _putenv("ILLBLEED_INTERP_LOG=" LOG_PATH);
    _putenv("ILLBLEED_INTERP=1");
#else
    setenv("ILLBLEED_INTERP_LOG", LOG_PATH, 1);
    setenv("ILLBLEED_INTERP", "1", 1);
#endif
    if (sh4_mem_init(c) != 0) return 2;
    sh4_set_sr(c, 0x700000F0u);
    sh4_set_fpscr(c, 0);
    c->next_event = UINT64_MAX;

    /* the decoder is built by sh4_interp_init (main.c, at start-up: review 4
     * B-7), once; later calls and the lazy paths find it ready */
    {
        double ms = sh4_interp_init();
        printf("decoder built in %.1f ms\n", ms);
        CHECK(sh4_interp_init() == 0.0);
    }
    /* decoder spot checks */
    CHECK(strcmp(sh4_interp_decode(0x000B, NULL, NULL, NULL), "rts") == 0);
    CHECK(sh4_interp_decode(0x0000, NULL, NULL, NULL) == NULL);
    {
        int n, m, imm;
        CHECK(strcmp(sh4_interp_decode(0xF6FD, &n, &m, &imm), "fsca") == 0);  /* fsca fpul,dr6 */
        CHECK_EQ(n, 3);
        CHECK(strcmp(sh4_interp_decode(0x80A5, &n, &m, &imm), "movb_s_disp") == 0);
        CHECK_EQ(n, 10); CHECK_EQ(imm, 5);
    }
    /* which targets are interpretable */
    CHECK(sh4_interp_can_run(0x8C040000u));
    CHECK(sh4_interp_can_run(0x0C040000u));
    CHECK(sh4_interp_can_run(0xAC040000u));
    CHECK(!sh4_interp_can_run(0x8C00F000u));   /* below the executable: BIOS / vectors */
    CHECK(!sh4_interp_can_run(0x00000000u));
    CHECK(!sh4_interp_can_run(0xFFFFFFFFu));
    CHECK(!sh4_interp_can_run(0x3FC00000u));
    CHECK(!sh4_interp_can_run(0xCC040000u));   /* P3: not an alias we accept */
    CHECK(!sh4_interp_fallback(c, 0x3FC00000u));
    CHECK(!sh4_interp_fallback(c, 0x8C0E0000u)); /* zero-filled RAM: illegal opcode, not run */

    /* 1. loop with bf/s (delay slot runs on both paths) and rts slot; cycles */
    {
        static const uint16_t p[] = {
            0xE105,   /* 00 mov #5,r1 */
            0xE200,   /* 02 mov #0,r2 */
            0x321C,   /* 04 loop: add r1,r2 */
            0x4110,   /* 06 dt r1 */
            0x8FFC,   /* 08 bf/s loop */
            0x7301,   /* 0A  add #1,r3 (slot) */
            0x000B,   /* 0C rts */
            0xE407,   /* 0E  mov #7,r4 (slot) */
        };
        prog(0x8C030000u, p, 8);
        reset_regs(c);
        c->cycles = 0;
        sh4_interp_run(c, 0x8C030000u);
        CHECK_EQ(c->r[1], 0);
        CHECK_EQ(c->r[2], 15);
        CHECK_EQ(c->r[3], 5);
        CHECK_EQ(c->r[4], 7);
        CHECK_EQ(c->pr, 0xDEAD0000u);
        CHECK_EQ(c->cycles, 2 + 5 * 4 + 2);
    }
    /* 1b. bt (no slot) taken forward / not taken */
    {
        static const uint16_t p[] = {
            0x8800,   /* 00 cmp/eq #0,r0 */
            0x8901,   /* 02 bt 0x08 */
            0xE601,   /* 04 mov #1,r6 (skipped) */
            0x0009,   /* 06 nop */
            0x8801,   /* 08 cmp/eq #1,r0 */
            0x8900,   /* 0A bt 0x0E (not taken) */
            0xE702,   /* 0C mov #2,r7 */
            0x000B,   /* 0E rts */
            0x0009,
        };
        prog(0x8C030100u, p, 9);
        reset_regs(c);
        sh4_interp_run(c, 0x8C030100u);
        CHECK_EQ(c->r[6], 0);
        CHECK_EQ(c->r[7], 2);
    }

    /* 2. jsr to a translated function: called natively with PR = return */
    {
        static const uint16_t p[] = {
            0x4F22,   /* 00 sts.l pr,@-r15 */
            0xD003,   /* 02 mov.l @(0x10),r0 */
            0x400B,   /* 04 jsr @r0 */
            0xE103,   /* 06  mov #3,r1 (slot, before the call) */
            0x4F26,   /* 08 lds.l @r15+,pr */
            0x000B,   /* 0A rts */
            0x0009,   /* 0C */
            0x0009,   /* 0E */
        };
        prog(0x8C031000u, p, 8);
        w32(0x8C031010u, 0x8C020000u);
        reset_regs(c);
        g_native_a = 0;
        sh4_interp_run(c, 0x8C031000u);
        CHECK_EQ(g_native_a, 1);
        CHECK_EQ(g_native_a_pr, 0x8C031008u);
        CHECK_EQ(c->r[5], 103);
        CHECK_EQ(c->pr, 0xDEAD0000u);
        CHECK_EQ(c->r[15], 0x8C0F0000u);
    }

    /* 3. nested interpretation: A (entered through sh4_call) bsr's twice to
     *    the untranslated B; each entry point is logged once */
    {
        static const uint16_t a[] = {
            0x4F22,   /* 00 sts.l pr,@-r15 */
            0xB07D,   /* 02 bsr B (0x100) */
            0xE601,   /* 04  mov #1,r6 */
            0xB07B,   /* 06 bsr B */
            0x0009,   /* 08  nop */
            0x4F26,   /* 0A lds.l @r15+,pr */
            0x000B,   /* 0C rts */
            0x0009,   /* 0E */
        };
        static const uint16_t b[] = {
            0x7601,   /* add #1,r6 */
            0x4F2A,   /* lds r15,pr  (clobber PR: RTS must still return to A) */
            0x000B,   /* rts */
            0x0009,
        };
        uint64_t calls0, calls1, ent;
        prog(0x8C032000u, a, 8);
        prog(0x8C032100u, b, 4);
        reset_regs(c);
        sh4_interp_stats(NULL, &calls0, NULL);
        sh4_call(c, 0xAC032000u);     /* P2 alias of A */
        sh4_interp_stats(&ent, &calls1, NULL);
        CHECK_EQ(c->r[6], 3);
        CHECK_EQ(c->pr, 0xDEAD0000u);
        CHECK_EQ(calls1 - calls0, 3);   /* A + 2 x B */
        CHECK_EQ(ent, 2);
        sh4_call(c, 0x8C032000u);       /* again: no new log lines */
        CHECK_EQ(c->r[6], 3);
        CHECK_EQ(file_count(LOG_PATH, "0x8C032000"), 1);
        CHECK_EQ(file_count(LOG_PATH, "0x8C032100"), 1);
    }

    /* 4a. jmp to a translated function: tail call, then return */
    {
        static const uint16_t p[] = {
            0xD102,   /* 00 mov.l @(0x0C),r1 */
            0x412B,   /* 02 jmp @r1 */
            0xE709,   /* 04  mov #9,r7 */
            0xE801,   /* 06 mov #1,r8 (not reached) */
            0x000B,   /* 08 rts */
            0x0009,   /* 0A */
        };
        prog(0x8C033000u, p, 6);
        w32(0x8C03300Cu, 0x8C020100u);
        reset_regs(c);
        g_native_tail = 0;
        sh4_interp_run(c, 0x8C033000u);
        CHECK_EQ(g_native_tail, 1);
        CHECK_EQ(c->r[2], 0x1234);
        CHECK_EQ(c->r[7], 9);
        CHECK_EQ(c->r[8], 0);
    }
    /* 4b. jmp / braf to untranslated code: interpretation continues there */
    {
        static const uint16_t p[] = {
            0xD102,   /* 00 mov.l @(0x0C),r1 */
            0x412B,   /* 02 jmp @r1  (-> 0x20) */
            0x0009,   /* 04 */
            0xE801,   /* 06 mov #1,r8 (not reached) */
            0x000B,   /* 08 rts */
            0x0009,   /* 0A */
        };
        static const uint16_t q[] = {
            0xE802,   /* 20 mov #2,r8 */
            0xE006,   /* 22 mov #6,r0 */
            0x0023,   /* 24 braf r0 (-> 0x24+4+6 = 0x2E) */
            0x7801,   /* 26  add #1,r8 (slot) */
            0xE863,   /* 28 mov #0x63,r8 (not reached) */
            0x000B,   /* 2A */
            0x0009,   /* 2C */
            0x7810,   /* 2E add #16,r8 */
            0x000B,   /* 30 rts */
            0x0009,
        };
        prog(0x8C034000u, p, 6);
        w32(0x8C03400Cu, 0x8C034020u);
        prog(0x8C034020u, q, 10);
        reset_regs(c);
        sh4_interp_run(c, 0x8C034000u);
        CHECK_EQ(c->r[8], 2 + 1 + 16);
    }

    /* 5. FPU double precision (PR=1 set at run time) and 64-bit fmov (SZ=1) */
    {
        static const uint16_t p[] = {
            0xD104,   /* 00 mov.l @(0x14),r1   (0x00080000: PR) */
            0x416A,   /* 02 lds r1,fpscr */
            0xF020,   /* 04 fadd dr2,dr0 */
            0xF042,   /* 06 fmul dr4,dr0 */
            0xF62D,   /* 08 float fpul,dr6 */
            0xF0BD,   /* 0A fcnvds dr0,fpul */
            0x025A,   /* 0C sts fpul,r2 */
            0x000B,   /* 0E rts */
            0x436A,   /* 10  lds r3,fpscr (slot) */
            0x0009,   /* 12 */
        };
        static const uint16_t q[] = {
            0xD103,   /* 00 mov.l @(0x10),r1   (0x00100000: SZ) */
            0x416A,   /* 02 lds r1,fpscr */
            0xF40A,   /* 04 fmov dr0,@r4 */
            0xF348,   /* 06 fmov @r4,xd2 */
            0x0009,   /* 08 nop */
            0x000B,   /* 0A rts */
            0x436A,   /* 0C  lds r3,fpscr */
            0x0009,   /* 0E */
        };
        prog(0x8C035000u, p, 10);
        w32(0x8C035014u, 0x00080000u);
        reset_regs(c);
        sh4_set_dr(c, 0, 1.5);
        sh4_set_dr(c, 2, 2.25);
        sh4_set_dr(c, 4, 3.0);
        c->fpul = 7;
        sh4_interp_run(c, 0x8C035000u);
        CHECK(sh4_get_dr(c, 0) == 11.25);
        CHECK(sh4_get_dr(c, 6) == 7.0);
        CHECK_EQ(c->fpul, 0x41340000u);   /* 11.25f */
        CHECK_EQ(c->r[2], 0x41340000u);
        CHECK_EQ(c->fpscr, 0);

        prog(0x8C036000u, q, 8);
        w32(0x8C036010u, 0x00100000u);
        reset_regs(c);
        c->r[4] = 0x8C037000u;
        sh4_interp_run(c, 0x8C036000u);
        CHECK_EQ(sh4_read32(c, 0x8C037000u), c->fr[0].u);
        CHECK_EQ(sh4_read32(c, 0x8C037004u), c->fr[1].u);
        CHECK_EQ(c->xf[2].u, c->fr[0].u);
        CHECK_EQ(c->xf[3].u, c->fr[1].u);
        CHECK_EQ(c->fpscr, 0);
    }

    /* 6. rte: SR = SSR, then return */
    {
        static const uint16_t p[] = {
            0xE105,   /* mov #5,r1 */
            0x002B,   /* rte */
            0x7101,   /*  add #1,r1 (slot) */
        };
        prog(0x8C038000u, p, 3);
        reset_regs(c);
        c->ssr = 0x700000F1u;   /* T=1 */
        sh4_interp_run(c, 0x8C038000u);
        CHECK_EQ(c->r[1], 6);
        CHECK_EQ(c->t, 1);
    }

    /* 7. self-modifying code: the opcode is re-read on every execution */
    {
        static const uint16_t p[] = { 0xE111, 0x000B, 0x0009 };   /* mov #0x11,r1 */
        prog(0x8C039000u, p, 3);
        reset_regs(c);
        sh4_interp_run(c, 0x8C039000u);
        CHECK_EQ(c->r[1], 0x11);
        w16(0x8C039000u, 0xE122);                                /* mov #0x22,r1 */
        sh4_interp_run(c, 0x8C039000u);
        CHECK_EQ(c->r[1], 0x22);
    }

    /* 8. FIPR / FTRV / FMAC / FSRRA / FSCA give the hardware's bits (probe disc 2
     * rows, RN, DN=1; same rows in test_helpers via the inline helpers that
     * translated code calls) */
    {
        static const uint16_t p[] = {
            0xFDED,   /* fipr fv4,fv12  -> fr15 */
            0xF9FD,   /* ftrv xmtrx,fv8 */
            0xF21E,   /* fmac fr0,fr1,fr2 */
            0xF37D,   /* fsrra fr3 */
            0xF6FD,   /* fsca fpul,dr6 */
            0x000B,   /* rts */
            0x0009,
        };
        static const uint32_t fv4[4] = {0x3F83FFFC, 0x41004000, 0x3E000000, 0xBF800000};
        static const uint32_t fv12[4] = {0x3E007DFC, 0x41000000, 0xC0080080, 0x427FFF40};
        static const uint32_t mtx[16] = {
            0x3F800000, 0x4B800000, 0x3F800000, 0xC2000000, 0x33800000, 0x3F800000, 0x33800000, 0xBCFFFFFF,
            0x33800000, 0xCB800000, 0x33800000, 0x41FFEF01, 0x00000000, 0x00000000, 0x33800000, 0x3D800000,
        };
        static const uint32_t v[4] = {0x3F800800, 0x3F801000, 0x3F800000, 0x3F800000};
        static const uint32_t ftrv_hw[4] = {0x3F800801, 0x45800800, 0x3F800802, 0x3C77CA00};
        prog(0x8C03A000u, p, 7);
        reset_regs(c);
        sh4_set_fpscr(c, 0x00040000u);
        for (int k = 0; k < 4; k++) {
            c->fr[4 + k].u = fv4[k]; c->fr[12 + k].u = fv12[k]; c->fr[8 + k].u = v[k];
        }
        for (int k = 0; k < 16; k++) c->xf[k].u = mtx[k];
        c->fr[0].u = 0x40400000u; c->fr[1].u = 0x3F800003u; c->fr[2].u = 0xC0400000u;
        c->fr[3].u = 0x3FC00000u;
        c->fpul = 1;
        sh4_interp_run(c, 0x8C03A000u);
        CHECK_EQ(c->fr[15].u, 0xBC2BF400u);
        for (int k = 0; k < 4; k++) CHECK_EQ(c->fr[8 + k].u, ftrv_hw[k]);
        CHECK_EQ(c->fr[2].u, 0x35900000u);
        CHECK_EQ(c->fr[3].u, 0x3F5105ECu);
        CHECK_EQ(c->fr[6].u, 0x38C91000u);            /* hardware sin(1): +37 ulp from sin */
        CHECK_EQ(c->fr[7].u, 0x3F800000u);
        sh4_set_fpscr(c, 0);
    }

    {
        uint64_t ent, calls, insns;
        sh4_interp_stats(&ent, &calls, &insns);
        printf("interp stats: %llu entry points, %llu calls, %llu instructions\n",
               (unsigned long long)ent, (unsigned long long)calls, (unsigned long long)insns);
    }
    printf("test_interp: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
