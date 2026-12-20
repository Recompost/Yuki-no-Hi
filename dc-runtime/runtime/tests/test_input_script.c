/* Input script parser / scheduler / recorder (runtime/src/input_script.c). */
#include "../src/input_script.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)

static uint32_t g_mem[16];
static uint32_t rd(void *u, uint32_t addr, int size) {
    (void)u;
    uint32_t v = g_mem[(addr >> 2) & 15];
    return size == 1 ? (v & 0xFF) : size == 2 ? (v & 0xFFFF) : v;
}

static char g_dumped[64];
static void dump_cb(void *u, const char *path) { (void)u; snprintf(g_dumped, sizeof g_dumped, "%s", path); }
static void hash_cb(void *u, const char *label, uint64_t v) {
    (void)u;
    snprintf(g_dumped, sizeof g_dumped, "%s@%llu", label, (unsigned long long)v);
}

static int g_disc_calls, g_disc_last = -1;
static void disc_cb(void *u, int n) {
    (void)u;
    g_disc_calls++;
    g_disc_last = n;
}

/* buttons at vblank v (one step per call) */
static uint32_t at(ins_script *s, uint64_t v, ins_pad *p) {
    ins_pad tmp;
    if (!p) p = &tmp;
    int r = ins_step(s, v, rd, NULL, p);
    return r ? p->buttons : 0xFFFFFFFFu;
}

static void test_parse_errors(void) {
    static const char *const bad[] = {
        "10 FOO\n", "10\n", "x A\n", "10 A 0\n", "10 A x=2\n", "10 A lt=300\n", "10 A q=1\n",
        "wait\n", "wait-mem 0x10 == \n", "wait-mem 0x10 ~ 1\n", "wait-mem12 0x10 == 1\n",
        "exit 1 2\n", "-5 A\n", "walk-to 1\n", "walk-to 1 2 3 4 speed=2\n", "walk-to x 2\n", "walk-to 1 2 3 4 5\n", "walk-to @zz 3\n", "walk-to @0\n",
        "poke 0x10 1\n", "poke32 0x10\n", "poke32 0x10 1 2\n", "pokef 0x10 x\n", "poke8 zz 1\n",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        ins_script s;
        char err[128];
        int r = ins_parse(&s, bad[i], err, sizeof err);
        if (r == 0) fprintf(stderr, "accepted: %s", bad[i]);
        CHECK(r != 0);
        CHECK(strncmp(err, "line 1:", 7) == 0);
    }
    ins_script s;
    char err[128];
    CHECK(ins_parse(&s, "# only comments\n\n   \r\n# x\n", err, sizeof err) == 0);
    CHECK(s.n == 0);
    ins_free(&s);
}

static void test_presses(void) {
    ins_script s;
    char err[128];
    const char *txt =
        "# boot\n"
        "10 START          # default 4 frames\n"
        "20 a+B 2\n"
        "+3 up x=-1 y=1.0 lt=7\n"     /* starts at 22 + 3 = 25, 4 frames */
        "26 R 1 x=0.5\n"              /* overlaps: buttons ORed, x replaced */
        "log reached the end  \n";
    CHECK(ins_parse(&s, txt, err, sizeof err) == 0);
    s.log = NULL;
    CHECK(s.n == 5);
    ins_pad p;
    CHECK(at(&s, 0, NULL) == 0);
    CHECK(at(&s, 9, NULL) == 0);
    CHECK(at(&s, 10, NULL) == INS_START);
    CHECK(at(&s, 13, NULL) == INS_START);
    CHECK(at(&s, 14, NULL) == 0);
    CHECK(at(&s, 20, NULL) == (INS_A | INS_B));
    CHECK(at(&s, 21, NULL) == (INS_A | INS_B));
    CHECK(at(&s, 22, NULL) == 0);
    CHECK(at(&s, 24, NULL) == 0);
    CHECK(at(&s, 25, &p) == INS_UP);
    CHECK(p.x == 0 && p.y == 255 && p.lt == 7 && p.rt == 0);
    CHECK(at(&s, 26, &p) == INS_UP);
    CHECK(p.x == 192 && p.y == 255 && p.rt == 255 && p.lt == 7);
    CHECK(at(&s, 27, &p) == INS_UP);
    CHECK(p.x == 0 && p.rt == 0);
    CHECK(at(&s, 28, NULL) == INS_UP);
    CHECK(at(&s, 29, &p) == 0);         /* last vblank of the script */
    CHECK(p.x == 0x80 && p.y == 0x80);
    CHECK(s.done);
    CHECK(ins_step(&s, 30, rd, NULL, &p) == 0);
    ins_free(&s);

    /* a sparse clock (the game polls every other vblank) still sees each press */
    CHECK(ins_parse(&s, "11 A 2\n15 B 1\n", err, sizeof err) == 0);
    s.log = NULL;
    CHECK(at(&s, 10, NULL) == 0);
    CHECK(at(&s, 12, NULL) == INS_A);
    CHECK(at(&s, 14, NULL) == 0);
    CHECK(at(&s, 16, NULL) == 0);       /* B (15 only) is missed: frames too short */
    ins_free(&s);
}

static void test_waits(void) {
    ins_script s;
    char err[128];
    const char *txt =
        "5 A\n"
        "wait-mem16 0x8 == 0x1234 100\n"
        "3 START 2\n"                   /* base + 3 */
        "wait 10\n"                     /* base = end of START + 10 */
        "0 B 1\n"
        "+2 X 1\n"
        "exit 7\n";
    CHECK(ins_parse(&s, txt, err, sizeof err) == 0);
    s.log = NULL;
    memset(g_mem, 0, sizeof g_mem);
    CHECK(at(&s, 5, NULL) == INS_A);
    for (uint64_t v = 9; v < 50; v++) CHECK(at(&s, v, NULL) == 0);
    g_mem[2] = 0xFFFF1234u;             /* 16-bit compare ignores the top half */
    CHECK(at(&s, 50, NULL) == 0);       /* satisfied: base = 50 */
    CHECK(at(&s, 52, NULL) == 0);
    CHECK(at(&s, 53, NULL) == INS_START);
    CHECK(at(&s, 54, NULL) == INS_START);
    CHECK(at(&s, 55, NULL) == 0);
    CHECK(at(&s, 64, NULL) == 0);
    CHECK(!s.exit_requested);
    CHECK(at(&s, 65, NULL) == INS_B);   /* 55 + 10 */
    CHECK(at(&s, 67, NULL) == 0);
    CHECK(at(&s, 68, NULL) == INS_X);   /* 66 + 2 */
    CHECK(s.exit_requested && s.exit_code == 7);
    ins_free(&s);

    /* a wait holds up the items after it, not only presses */
    CHECK(ins_parse(&s, "5 A 1\nwait 10\nexit 3\n", err, sizeof err) == 0);
    s.log = NULL;
    CHECK(at(&s, 5, NULL) == INS_A);
    CHECK(at(&s, 15, NULL) == 0);
    CHECK(!s.exit_requested);           /* base = 6 + 10 */
    CHECK(at(&s, 16, NULL) == 0);
    CHECK(s.exit_requested && s.exit_code == 3);
    ins_free(&s);

    /* walk-to: reached at once (the player at the point; memory all 0),
     * a timeout stops the script, `push` goes on */
    memset(g_mem, 0, sizeof g_mem);
    CHECK(ins_parse(&s, "walk-to 0 0 3 10\nexit 2\n", err, sizeof err) == 0);
    s.log = NULL;
    at(&s, 1, NULL);
    CHECK(s.exit_requested && s.exit_code == 2);
    ins_free(&s);
    CHECK(ins_parse(&s, "walk-to 100 0 3 5\nexit 2\n", err, sizeof err) == 0);
    s.log = NULL;
    for (uint64_t v = 1; v <= 10; v++) at(&s, v, NULL);
    CHECK(s.failed && !s.exit_requested);
    ins_free(&s);
    CHECK(ins_parse(&s, "walk-to 100 0 3 5 push\nexit 4\n", err, sizeof err) == 0);
    s.log = NULL;
    for (uint64_t v = 1; v <= 3; v++) at(&s, v, NULL);
    CHECK(!s.exit_requested);
    for (uint64_t v = 4; v <= 10; v++) at(&s, v, NULL);
    CHECK(!s.failed && s.exit_requested && s.exit_code == 4);
    ins_free(&s);

    /* walk-to @addr: the target is read from guest memory every vblank (an
     * enemy object's x at +0, z at +8; here words 12 and 14): far away, then
     * moved onto the player (at 0, 0), the walk ends */
    memset(g_mem, 0, sizeof g_mem);
    g_mem[12] = 0x42C80000u;            /* x = 100.0f */
    CHECK(ins_parse(&s, "walk-to @0x30 3 50\nexit 5\n", err, sizeof err) == 0);
    s.log = NULL;
    for (uint64_t v = 1; v <= 10; v++) at(&s, v, NULL);
    CHECK(!s.exit_requested && !s.failed);
    g_mem[12] = 0;                      /* the target walked up to the player */
    at(&s, 11, NULL);
    at(&s, 12, NULL);
    CHECK(!s.failed && s.exit_requested && s.exit_code == 5);
    ins_free(&s);
    /* `walk-to @addr` alone: the default radius (review round 2 N13: it was a usage error) */
    CHECK(ins_parse(&s, "walk-to @0x30\nexit 5\n", err, sizeof err) == 0);
    ins_free(&s);

    /* timeout stops the script */
    CHECK(ins_parse(&s, "wait-mem8 0x0 & 0x80 10\n1 A\n", err, sizeof err) == 0);
    s.log = NULL;
    memset(g_mem, 0, sizeof g_mem);
    CHECK(at(&s, 100, NULL) == 0);
    CHECK(at(&s, 105, NULL) == 0);
    CHECK(ins_step(&s, 110, rd, NULL, &(ins_pad){0}) == 0);
    CHECK(s.failed && s.done);
    ins_free(&s);

    /* press while waiting: START for 2 every 10 from the wait's start, until mem[3] == 1 */
    CHECK(ins_parse(&s, "100 A 1\nwait-mem32 0xC == 1 500 press=START every=10 frames=2\n+5 B 1\n", err, sizeof err) == 0);
    s.log = NULL;
    memset(g_mem, 0, sizeof g_mem);
    CHECK(at(&s, 100, NULL) == (INS_A | INS_START));   /* the wait starts at 100 and presses at once */
    CHECK(at(&s, 101, NULL) == INS_START);
    CHECK(at(&s, 102, NULL) == 0);
    CHECK(at(&s, 109, NULL) == 0);
    CHECK(at(&s, 110, NULL) == INS_START);
    CHECK(at(&s, 111, NULL) == INS_START);
    CHECK(at(&s, 112, NULL) == 0);
    g_mem[3] = 1;
    CHECK(at(&s, 115, NULL) == 0);      /* satisfied at 115: no more START */
    CHECK(at(&s, 119, NULL) == 0);
    CHECK(at(&s, 120, NULL) == INS_B);  /* +5 counts from the satisfaction */
    CHECK(at(&s, 121, NULL) == 0);
    ins_free(&s);
    CHECK(ins_parse(&s, "wait-mem 0 == 1 press=A\n", err, sizeof err) != 0);   /* press needs every */
    CHECK(ins_parse(&s, "wait-mem 0 == 1 every=3\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "wait-mem 0 == 1 press=A every=0\n", err, sizeof err) != 0);

    /* dump-ram calls the handler */
    CHECK(ins_parse(&s, "5 -\ndump-ram some/file.bin\n", err, sizeof err) == 0);
    s.log = NULL;
    s.dump_ram = dump_cb;
    g_dumped[0] = 0;
    CHECK(at(&s, 4, NULL) == 0 && !g_dumped[0]);
    CHECK(at(&s, 5, NULL) == 0);
    CHECK(strcmp(g_dumped, "some/file.bin") == 0);
    ins_free(&s);

    /* hash calls its handler with the label and the vblank */
    CHECK(ins_parse(&s, "hash a b\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "7 -\nhash title\n", err, sizeof err) == 0);
    s.log = NULL;
    s.hash = hash_cb;
    g_dumped[0] = 0;
    CHECK(at(&s, 6, NULL) == 0 && !g_dumped[0]);
    CHECK(at(&s, 7, NULL) == 0);
    CHECK(strcmp(g_dumped, "title@7") == 0);
    ins_free(&s);

    /* tray-open / disc <n> call the disc handler with 0 / n */
    CHECK(ins_parse(&s, "tray-open 1\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "disc\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "disc 0\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "3 -\ntray-open\nwait 2\ndisc 2\n", err, sizeof err) == 0);
    s.log = NULL;
    s.disc = disc_cb;
    g_disc_calls = 0;
    CHECK(at(&s, 2, NULL) == 0 && g_disc_calls == 0);
    CHECK(at(&s, 3, NULL) == 0 && g_disc_calls == 1 && g_disc_last == 0);
    CHECK(at(&s, 8, NULL) == 0 && g_disc_calls == 1);   /* wait 2 counts from the press's end (3 + 4 frames) */
    CHECK(at(&s, 9, NULL) == 0 && g_disc_calls == 2 && g_disc_last == 2);
    ins_free(&s);

    /* the ops */
    static const struct { const char *op; uint32_t mem, val; int ok; } cases[] = {
        {"!=", 1, 1, 0}, {"!=", 2, 1, 1}, {"<", 1, 2, 1}, {"<=", 2, 2, 1}, {">", 2, 2, 0},
        {">=", 3, 2, 1}, {"&", 6, 1, 0}, {"&", 6, 2, 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char txt2[64];
        snprintf(txt2, sizeof txt2, "wait-mem 0x4 %s %u\n0 A\n", cases[i].op, cases[i].val);
        CHECK(ins_parse(&s, txt2, err, sizeof err) == 0);
        s.log = NULL;
        g_mem[1] = cases[i].mem;
        CHECK(at(&s, 1, NULL) == (cases[i].ok ? INS_A : 0));
        ins_free(&s);
    }

    /* wait-memf: float compare (negative values order as floats), stick while waiting */
    CHECK(ins_parse(&s, "wait-memf 0x8 < -870.5 100 press=- every=1 frames=1 y=-1\n+2 A 1\n", err, sizeof err) == 0);
    s.log = NULL;
    float f = -800.0f;
    memcpy(&g_mem[2], &f, 4);
    ins_pad p;
    CHECK(at(&s, 10, &p) == 0 && p.y == 0 && p.x == 0x80);   /* stick up while waiting */
    f = -871.0f;
    memcpy(&g_mem[2], &f, 4);
    CHECK(at(&s, 20, &p) == 0 && p.y == 0x80);              /* satisfied: stick released */
    CHECK(at(&s, 22, NULL) == INS_A);
    ins_free(&s);
    CHECK(ins_parse(&s, "wait-memf 0 & 1\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "wait-memf 0 < 1.5x\n", err, sizeof err) != 0);
    CHECK(ins_parse(&s, "wait-mem 0 == 1 x=1\n", err, sizeof err) != 0);    /* stick needs press= */
}

static void test_recorder_roundtrip(void) {
    /* record a pad sequence, then replay the recording and compare */
    static ins_pad seq[200];
    for (int v = 0; v < 200; v++) {
        ins_pad_idle(&seq[v]);
        if (v >= 10 && v < 14) seq[v].buttons = INS_START;
        if (v >= 30 && v < 60) seq[v].buttons = INS_A | INS_RIGHT;
        if (v >= 40 && v < 80) { seq[v].x = (uint8_t)(v * 3); seq[v].y = 0; }
        if (v >= 90 && v < 91) seq[v].rt = 200;
        if (v >= 150) seq[v].buttons = INS_Y;   /* held at the end */
    }
    char path[] = "test_input_script_rec.txt";
    FILE *f = fopen(path, "w+");
    CHECK(f != NULL);
    if (!f) return;
    ins_recorder r;
    ins_rec_open(&r, f);
    for (int v = 0; v < 200; v++) {
        if (v == 40) { ins_pad junk; ins_pad_idle(&junk); junk.buttons = INS_B; ins_rec_feed(&r, (uint64_t)v, &junk); }
        ins_rec_feed(&r, (uint64_t)v, &seq[v]);   /* two polls at 40: the last one counts */
    }
    ins_rec_close(&r, 200);
    fclose(f);

    ins_script s;
    char err[128];
    CHECK(ins_load(&s, path, err, sizeof err) == 0);
    s.log = NULL;
    for (int v = 0; v < 200; v++) {
        ins_pad p;
        int on = ins_step(&s, (uint64_t)v, rd, NULL, &p);
        if (!on) ins_pad_idle(&p);
        int same = p.buttons == seq[v].buttons && p.x == seq[v].x && p.y == seq[v].y &&
                   p.lt == seq[v].lt && p.rt == seq[v].rt;
        if (!same) fprintf(stderr, "vblank %d: replay %X x%u y%u rt%u, recorded %X x%u y%u rt%u\n", v,
                           p.buttons, p.x, p.y, p.rt, seq[v].buttons, seq[v].x, seq[v].y, seq[v].rt);
        CHECK(same);
    }
    ins_free(&s);
    remove(path);

    char line[128];
    ins_pad p;
    ins_pad_idle(&p);
    p.buttons = INS_A | INS_START;
    p.lt = 255;
    ins_format(line, sizeof line, 1380, 6, &p);
    CHECK(strcmp(line, "1380 A+START 6 lt=255") == 0);
}

static void test_include(void) {
    FILE *f = fopen("test_input_script_inc.txt", "w");
    CHECK(f != NULL);
    if (!f) return;
    fprintf(f, "5 A 1\nwait 10\n");   /* base = 6 + 10 */
    fclose(f);
    f = fopen("test_input_script_main.txt", "w");
    CHECK(f != NULL);
    if (!f) return;
    fprintf(f, "# main\n  include test_input_script_inc.txt   # boot\n1 B 1");   /* no final newline */
    fclose(f);
    ins_script s;
    char err[256];
    CHECK(ins_load(&s, "test_input_script_main.txt", err, sizeof err) == 0);
    s.log = NULL;
    CHECK(s.n == 3);
    CHECK(at(&s, 5, NULL) == INS_A);
    CHECK(at(&s, 16, NULL) == 0);
    CHECK(at(&s, 17, NULL) == INS_B);
    ins_free(&s);
    remove("test_input_script_inc.txt");
    CHECK(ins_load(&s, "test_input_script_main.txt", err, sizeof err) != 0);   /* missing include */
    CHECK(strstr(err, "test_input_script_inc.txt") != NULL);
    remove("test_input_script_main.txt");
}

/* poke: written in order with the item's size and value, held up by a wait */
static uint32_t g_poke_addr, g_poke_val, g_npoke;
static int g_poke_size;
static void poke_cb(void *u, uint32_t addr, int size, uint32_t value) {
    (void)u;
    g_poke_addr = addr; g_poke_size = size; g_poke_val = value; g_npoke++;
}

static void test_poke(void) {
    ins_script s;
    char err[128];
    CHECK(ins_parse(&s, "poke8 0x8C000010 0x7F\nwait 5\npokef 0x8C1A39B0 100\n", err, sizeof err) == 0);
    s.log = NULL;
    s.poke = poke_cb;
    ins_pad p;
    ins_step(&s, 0, rd, NULL, &p);
    CHECK(g_npoke == 1 && g_poke_addr == 0x8C000010u && g_poke_size == 1 && g_poke_val == 0x7F);
    ins_step(&s, 4, rd, NULL, &p);
    CHECK(g_npoke == 1);
    ins_step(&s, 5, rd, NULL, &p);
    CHECK(g_npoke == 2 && g_poke_addr == 0x8C1A39B0u && g_poke_size == 4 && g_poke_val == 0x42C80000u);
    ins_free(&s);
}

int main(void) {
    test_include();
    test_parse_errors();
    test_presses();
    test_waits();
    test_recorder_roundtrip();
    test_poke();
    if (g_fail) { fprintf(stderr, "test_input_script: %d failures\n", g_fail); return 1; }
    printf("test_input_script: all passed\n");
    return 0;
}
