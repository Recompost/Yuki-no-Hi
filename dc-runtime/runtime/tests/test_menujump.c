/* The Items list's heading jump (menujump.h): L / R pressed in the list
 * press the game's Left / Right one at a time until the heading changes,
 * wait out the heading slide, stop for the player, never act outside the
 * list, and do nothing at all with the option off.
 *
 * A small model of the game's list (as measured on the real game, findings
 * skill illbleed.md "The Items list") answers each pad reading one vblank
 * later: a Left / Right press moves the column, and off the end of the row
 * changes the heading (wrapping) and starts a slide of SLIDE vblanks during
 * which directions are ignored; a direction held over two frames is one
 * press. */
#include "menujump.h"
#include "hostopt.h"

#include <stdio.h>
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

#define SLIDE 25

/* the game's list: items per heading (0 = empty), the cursor, its pad copy */
typedef struct {
    int items[3];
    int heading, col, row;
    int slide;
    int list;          /* 0: another screen */
    uint32_t on;       /* the pad the game copied last frame */
    int moves, changes;
} game;

static int row_len(const game *g, int h, int row) {
    int n = g->items[h] - row * 3;
    return n < 0 ? 0 : n > 3 ? 3 : n;
}

/* one game frame with the pad p */
static void frame(game *g, const mj_pad *p) {
    uint32_t prev = g->on;
    g->on = p->buttons;
    if (g->slide) { g->slide--; return; }
    if (!g->list) return;
    uint32_t press = g->on & ~prev;
    if (press & MJ_DC_RIGHT) {
        if (g->col + 1 < row_len(g, g->heading, g->row)) { g->col++; g->moves++; }
        else {
            g->heading = (g->heading + 1) % 3;
            g->col = 0;
            if (g->row && row_len(g, g->heading, g->row) == 0) g->row = 0;
            g->slide = SLIDE;
            g->changes++;
        }
    } else if (press & MJ_DC_LEFT) {
        if (g->col > 0) { g->col--; g->moves++; }
        else {
            g->heading = (g->heading + 2) % 3;
            if (g->row && row_len(g, g->heading, g->row) == 0) g->row = 0;
            int n = row_len(g, g->heading, g->row);
            g->col = n ? n - 1 : 0;
            g->slide = SLIDE;
            g->changes++;
        }
    }
}

static mj_view view(const game *g) {
    mj_view v;
    v.list = g->list;
    v.sliding = g->slide != 0;
    v.heading = g->heading;
    v.cursor = (uint32_t)g->col | (uint32_t)g->row << 16;
    v.dir_held = (g->on & (MJ_DC_LEFT | MJ_DC_RIGHT)) != 0;
    return v;
}

/* n vblanks of one held pad reading; returns the jumps finished.  The
 * game sees each reading (after the step) in the frame that follows. */
static int run(menujump *m, game *g, uint32_t buttons, uint8_t lt, uint8_t rt, int n, mj_pad *last) {
    int done = 0;
    for (int i = 0; i < n; i++) {
        mj_view v = view(g);
        mj_pad p = {buttons, lt, rt, 0x80, 0x80};
        done += menujump_step(m, &v, &p);
        if (last) *last = p;
        frame(g, &p);
    }
    return done;
}

static void fresh(menujump *m, game *g, int a, int b, int c) {
    memset(m, 0, sizeof *m);
    memset(g, 0, sizeof *g);
    g->items[0] = a;
    g->items[1] = b;
    g->items[2] = c;
    g->list = 1;
}

static void jumps(void) {
    menujump m;
    game g;
    mj_pad p;

    /* R from an empty RECOVERY: one press, THE OTHERS, column 0; R withheld */
    fresh(&m, &g, 0, 6, 3);
    CHECK_EQ(run(&m, &g, 0, 0, 255, 1, &p), 0);
    CHECK_EQ(p.rt, 0);
    CHECK(p.buttons & MJ_DC_RIGHT);
    CHECK_EQ(run(&m, &g, 0, 0, 255, 3, &p), 1);
    CHECK_EQ(g.heading, 1);
    CHECK_EQ(g.col, 0);
    CHECK_EQ(g.moves, 0);
    CHECK_EQ(p.rt, 0);                       /* still held: still withheld */
    CHECK_EQ(p.buttons, 0);                  /* and no more presses */
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);
    CHECK_EQ(g.changes, 1);
    CHECK_EQ(m.done, 1);

    /* R from column 0 of a full row: two moves along the row, then DOCUMENTS (6 vblanks or so) */
    int n = 0;
    run(&m, &g, 0, 0, 255, 1, NULL);
    for (n = 1; n < 20 && g.heading == 1; n++) run(&m, &g, 0, 0, 255, 1, NULL);
    CHECK_EQ(g.heading, 2);
    CHECK_EQ(g.moves, 2);
    CHECK(n <= 7);
    CHECK_EQ(g.col, 0);
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);

    /* L from DOCUMENTS column 0: back to THE OTHERS, on the row's last item */
    CHECK_EQ(run(&m, &g, 0, 255, 0, 4, NULL), 1);
    CHECK_EQ(g.heading, 1);
    CHECK_EQ(g.col, 2);
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);

    /* L from the middle of the row: one move, then RECOVERY (empty) */
    g.col = 1;
    g.moves = 0;
    run(&m, &g, 0, 255, 0, 8, NULL);
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);
    CHECK_EQ(g.heading, 0);
    CHECK_EQ(g.moves, 1);

    /* wrap: L from RECOVERY goes to DOCUMENTS, R from DOCUMENTS to RECOVERY (the game's own wrap) */
    run(&m, &g, 0, 255, 0, 4, NULL);
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);
    CHECK_EQ(g.heading, 2);
    g.col = 2;   /* the last item: one press */
    run(&m, &g, 0, 0, 255, 4, NULL);
    run(&m, &g, 0, 0, 0, SLIDE + 2, NULL);
    CHECK_EQ(g.heading, 0);
    CHECK_EQ(m.gave_up, 0);
}

static void queueing(void) {
    menujump m;
    game g;
    /* R twice quickly: the second waits for the slide, then goes on */
    fresh(&m, &g, 3, 3, 3);
    run(&m, &g, 0, 0, 255, 2, NULL);
    run(&m, &g, 0, 0, 0, 2, NULL);
    run(&m, &g, 0, 0, 255, 2, NULL);   /* during the slide */
    run(&m, &g, 0, 0, 0, 60, NULL);
    CHECK_EQ(g.heading, 2);
    CHECK_EQ(m.done, 2);
    /* five quick R presses: the first runs, two more are kept (MJ_QUEUE_MAX), the rest dropped */
    fresh(&m, &g, 1, 1, 1);
    for (int i = 0; i < 5; i++) {
        run(&m, &g, 0, 0, 255, 1, NULL);
        run(&m, &g, 0, 0, 0, 1, NULL);
    }
    run(&m, &g, 0, 0, 0, 120, NULL);
    CHECK_EQ(m.done, 3);
    CHECK_EQ(g.heading, 0);   /* 0 -> 1 -> 2 -> 0 */
    /* R then L during the slide: the L replaces the queued R */
    fresh(&m, &g, 1, 1, 1);
    run(&m, &g, 0, 0, 255, 2, NULL);
    run(&m, &g, 0, 0, 0, 2, NULL);
    run(&m, &g, 0, 0, 255, 2, NULL);
    run(&m, &g, 0, 0, 0, 2, NULL);
    run(&m, &g, 0, 255, 0, 2, NULL);
    run(&m, &g, 0, 0, 0, 60, NULL);
    CHECK_EQ(m.done, 2);
    CHECK_EQ(g.heading, 0);   /* 0 -> 1, then back to 0 */
}

static void guards(void) {
    menujump m;
    game g;
    mj_pad p;
    /* outside the list: L / R reach the game untouched, nothing pressed */
    fresh(&m, &g, 3, 3, 3);
    g.list = 0;
    run(&m, &g, 0, 0, 255, 3, &p);
    CHECK_EQ(p.rt, 255);
    CHECK_EQ(p.buttons, 0);
    run(&m, &g, 0, 255, 0, 3, &p);
    CHECK_EQ(p.lt, 255);
    run(&m, &g, 0, 0, 0, 1, NULL);
    /* a trigger already held as the list opens is no press */
    run(&m, &g, 0, 0, 255, 2, NULL);
    g.list = 1;
    run(&m, &g, 0, 0, 255, 5, &p);
    CHECK_EQ(p.rt, 255);
    CHECK_EQ(g.heading, 0);
    run(&m, &g, 0, 0, 0, 1, NULL);
    /* a press that starts in the list stays withheld if the list closes while held */
    run(&m, &g, 0, 0, 255, 1, &p);
    g.list = 0;
    run(&m, &g, 0, 0, 255, 3, &p);
    CHECK_EQ(p.rt, 0);
    CHECK_EQ(p.buttons, 0);   /* the jump is dropped */
    CHECK_EQ(m.gave_up, 1);
    run(&m, &g, 0, 0, 0, 1, &p);
    run(&m, &g, 0, 0, 255, 1, &p);   /* a new press outside: the game's */
    CHECK_EQ(p.rt, 255);
    run(&m, &g, 0, 0, 0, 1, NULL);

    /* the player presses a button (or the D-pad) during a jump: it stops at once */
    fresh(&m, &g, 3, 3, 3);
    run(&m, &g, 0, 0, 255, 1, NULL);
    run(&m, &g, 1u << 2, 0, 255, 1, &p);   /* A */
    CHECK_EQ(p.buttons, 1u << 2);
    run(&m, &g, 0, 0, 0, 10, &p);
    CHECK_EQ(p.buttons, 0);
    CHECK_EQ(g.heading, 0);
    CHECK_EQ(m.gave_up, 1);
    /* the stick pushed: likewise; a resting stick does not */
    run(&m, &g, 0, 0, 255, 1, NULL);
    mj_view v = view(&g);
    p = (mj_pad){0, 0, 255, 0x80 + 60, 0x80};
    menujump_step(&m, &v, &p);
    CHECK_EQ(p.buttons, 0);
    CHECK_EQ(m.gave_up, 2);
    run(&m, &g, 0, 0, 0, 2, NULL);
    v = view(&g);
    p = (mj_pad){0, 0, 255, 0x80 + 20, 0x80 - 20};
    menujump_step(&m, &v, &p);
    CHECK(p.buttons & MJ_DC_RIGHT);
    frame(&g, &p);
    run(&m, &g, 0, 0, 0, 40, NULL);
    CHECK_EQ(g.heading, 1);

    /* the game never moves the cursor (a stuck screen): given up after MJ_TIMEOUT */
    fresh(&m, &g, 3, 3, 3);
    run(&m, &g, 0, 0, 255, 1, NULL);
    game frozen = g;
    for (int i = 0; i < MJ_TIMEOUT + 3; i++) {
        mj_view fv = view(&frozen);
        mj_pad fp = {0, 0, 255, 0x80, 0x80};
        menujump_step(&m, &fv, &fp);
    }
    CHECK_EQ(m.phase, MJ_IDLE);
    CHECK_EQ(m.gave_up, 1);

    /* the hysteresis: a trigger between 64 and 128 after a press is still that press */
    fresh(&m, &g, 1, 1, 1);
    run(&m, &g, 0, 0, 200, 2, NULL);
    run(&m, &g, 0, 0, 100, 2, &p);
    CHECK_EQ(p.rt, 0);
    run(&m, &g, 0, 0, 200, 2, NULL);
    run(&m, &g, 0, 0, 0, 60, NULL);
    CHECK_EQ(m.done, 1);
    /* a resting trigger (below 128) is never a press */
    run(&m, &g, 0, 0, 100, 5, &p);
    CHECK_EQ(p.rt, 100);
    CHECK_EQ(m.done, 1);

    /* a state load: the jump goes, a trigger held stays a held trigger */
    fresh(&m, &g, 3, 3, 3);
    run(&m, &g, 0, 0, 255, 1, NULL);
    menujump_reset(&m);
    CHECK_EQ(m.phase, MJ_IDLE);
    CHECK_EQ(m.pending, 0);
    run(&m, &g, 0, 0, 255, 3, &p);
    CHECK_EQ(p.buttons, 0);
}

/* the guest side: off reads nothing and changes nothing (a NULL context
 * would crash on any read); on but with Settings open, likewise */
static void poll_off(void) {
    g_hostopt.menu_heading_jump = 0;
    uint16_t b = 0xFFFF & (uint16_t)~(1u << 2);
    uint8_t lt = 255, rt = 255;
    menujump_poll(NULL, &b, &lt, &rt, 0x80, 0x80, 100);
    CHECK_EQ(b, 0xFFFF & (uint16_t)~(1u << 2));
    CHECK_EQ(lt, 255);
    CHECK_EQ(rt, 255);
    sh4_ctx c;
    memset(&c, 0, sizeof c);   /* no RAM: must not be touched */
    menujump_poll(&c, &b, &lt, &rt, 0x80, 0x80, 101);
    CHECK_EQ(rt, 255);
    g_hostopt.menu_heading_jump = 1;
    g_hostopt_capture = 1;
    menujump_poll(&c, &b, &lt, &rt, 0x80, 0x80, 102);
    CHECK_EQ(rt, 255);
    g_hostopt_capture = 0;
    g_hostopt.menu_heading_jump = 0;
    /* the preset: on in Enhanced, off in Original, a guest-changing option */
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "menu_heading_jump"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "menu_heading_jump"), 0);
    CHECK(!hostopt_guest_modified());
    g_hostopt.menu_heading_jump = 1;
    CHECK(hostopt_guest_modified());
    g_hostopt.menu_heading_jump = 0;
}

int main(void) {
    jumps();
    queueing();
    guards();
    poll_off();
    printf("test_menujump: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
