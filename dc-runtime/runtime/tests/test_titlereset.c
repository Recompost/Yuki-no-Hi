/* Settings' Title screen (titlereset.h): the soft reset pressed for the
 * player.  A small model of the game answers each vblank: in a mode where it
 * resets, A+B+X+Y held with Start pressed (seen on a frame it reads the pad)
 * turns the mode to 0, and the title (mode 0, phase 3) comes some vblanks
 * later.  Checked: the press order and timing, letting go as soon as the
 * reset begins, the outcome events, the timeout where the game never
 * resets, never pressing during the boot sequence or on the title (there the
 * combination quits the game), and the cancel on a state load. */
#include "titlereset.h"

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

typedef struct {
    uint32_t mode, phase;
    int resets;          /* the game takes the combination here */
    int reads_pad;       /* the game reads the pad on this frame (0: a loading pause) */
    int deaf_until;      /* frames left without pad reads */
    uint32_t prev;       /* the pad last frame */
    int countdown;       /* frames until the title after a reset */
    int quit;            /* the combination reached the title / boot: the game would have quit */
} game;

static void frame(game *g, uint32_t pad) {
    if (g->countdown > 0 && --g->countdown == 0) g->phase = 3;
    if (g->deaf_until > 0) { g->deaf_until--; return; }
    if (!g->reads_pad) return;
    uint32_t press = pad & ~g->prev;
    g->prev = pad;
    int combo = (pad & TR_DC_ABXY) == TR_DC_ABXY && (press & TR_DC_START);
    if (!combo) return;
    if (g->mode == 0) { g->quit = 1; return; }
    if (g->resets) {
        g->mode = 0;
        g->countdown = 60;
    }
}

/* runs from vblank v0 until the machine is idle again or `limit` vblanks:
 * returns the last event; *first_v the vblank of TR_EV_BEGUN */
static int run(titlereset *t, game *g, uint64_t v0, int limit, uint64_t *begun_v, int *pressed_after_begin) {
    int last = TR_EV_NONE;
    *pressed_after_begin = 0;
    for (uint64_t v = v0; v < v0 + (uint64_t)limit; v++) {
        uint32_t b = 0;
        int over = tr_pad(t, v, &b);
        if (t->state == TR_RESETTING && b) *pressed_after_begin = 1;
        frame(g, over ? b : 0);
        int ev = tr_vblank(t, v, g->mode, g->phase);
        if (ev == TR_EV_BEGUN && begun_v) *begun_v = v;
        if (ev != TR_EV_NONE) last = ev;
        if (t->state == TR_IDLE) break;
    }
    return last;
}

static void test_title_from(void) {
    CHECK_EQ(title_screen_from(0, 3), TITLE_PRESS_START);
    CHECK_EQ(title_screen_from(0, 4), TITLE_MENU);
    CHECK_EQ(title_screen_from(0, 0), TITLE_NONE);
    CHECK_EQ(title_screen_from(0, 2), TITLE_NONE);
    CHECK_EQ(title_screen_from(0, 7), TITLE_NONE);
    CHECK_EQ(title_screen_from(2, 3), TITLE_NONE);
}

static void test_available(void) {
    titlereset t;
    memset(&t, 0, sizeof t);
    CHECK_EQ(tr_unavailable(&t, 2), TR_OK);    /* play, pause screens, map */
    CHECK_EQ(tr_unavailable(&t, 3), TR_OK);    /* the intro story */
    CHECK_EQ(tr_unavailable(&t, 4), TR_OK);    /* LOAD GAME / OPTIONS */
    CHECK_EQ(tr_unavailable(&t, 7), TR_OK);    /* the minigame */
    CHECK_EQ(tr_unavailable(&t, 0), TR_AT_TITLE);   /* boot, movies, title: the combination quits there */
    CHECK_EQ(tr_unavailable(&t, 1), TR_AT_TITLE);   /* the boot movies */
    CHECK_EQ(tr_unavailable(&t, 5), TR_AT_TITLE);   /* never seen: not guessed */
    CHECK_EQ(tr_unavailable(&t, 0xFFFF0002u), TR_OK);   /* the s16 read sign-extended */
    tr_begin(&t, 100);
    CHECK_EQ(tr_unavailable(&t, 2), TR_BUSY);
}

static void test_pattern(void) {
    titlereset t;
    tr_begin(&t, 1000);
    uint32_t b;
    CHECK_EQ(tr_pad(&t, 1000, &b), 1);
    CHECK_EQ(b, TR_DC_ABXY);                               /* first the four */
    CHECK_EQ(tr_pad(&t, 1000 + TR_HOLD - 1, &b), 1);
    CHECK_EQ(b, TR_DC_ABXY);
    CHECK_EQ(tr_pad(&t, 1000 + TR_HOLD, &b), 1);
    CHECK_EQ(b, TR_DC_ABXY | TR_DC_START);                 /* then Start with them */
    CHECK_EQ(tr_pad(&t, 1000 + 2 * TR_HOLD - 1, &b), 1);
    CHECK_EQ(b, TR_DC_ABXY | TR_DC_START);
    CHECK_EQ(tr_pad(&t, 1000 + 2 * TR_HOLD, &b), 1);
    CHECK_EQ(b, 0);                                         /* then all let go (the game's pad idle) */
    CHECK_EQ(tr_pad(&t, 1000 + 2 * TR_HOLD + TR_GAP, &b), 1);
    CHECK_EQ(b, TR_DC_ABXY);                               /* and again */
    CHECK_EQ(tr_pad(&t, 999, &b), 1);
    CHECK_EQ(b, 0);                                         /* before its start: idle */
    titlereset idle;
    memset(&idle, 0, sizeof idle);
    CHECK_EQ(tr_pad(&idle, 1000, &b), 0);                  /* no request: the player's pad */
    CHECK_EQ(b, 0);
}

static void test_reset_in_play(void) {
    titlereset t;
    game g = {2, 7, 1, 1, 0, 0, 0, 0};
    tr_begin(&t, 500);
    uint64_t begun = 0;
    int after;
    /* tr_vblank first reports BEGUN, then DONE at the title */
    int ev = run(&t, &g, 500, 2000, &begun, &after);
    CHECK_EQ(ev, TR_EV_DONE);
    CHECK_EQ(begun, 500 + TR_HOLD);                         /* the first Start press did it */
    CHECK_EQ(t.state, TR_IDLE);
    CHECK_EQ(g.quit, 0);                                    /* nothing pressed into the title */
    CHECK_EQ(after, 0);                                     /* let go at once */
    CHECK_EQ(g.mode, 0);
    CHECK_EQ(g.phase, 3);
}

static void test_reset_after_a_pause(void) {
    /* the game does not read the pad for a while (a load): later tries work */
    titlereset t;
    game g = {4, 7, 1, 1, 100, 0, 0, 0};
    tr_begin(&t, 0);
    uint64_t begun = 0;
    int after;
    CHECK_EQ(run(&t, &g, 0, 2000, &begun, &after), TR_EV_DONE);
    CHECK(begun >= 100 && begun < TR_TIMEOUT);   /* at the first frame it reads the pad with Start down */
    CHECK_EQ(g.quit, 0);
    CHECK_EQ(after, 0);
}

static void test_never_resets(void) {
    titlereset t;
    game g = {2, 7, 0, 1, 0, 0, 0, 0};   /* a screen that ignores the combination */
    tr_begin(&t, 0);
    uint64_t begun = 0;
    int after;
    CHECK_EQ(run(&t, &g, 0, 2000, &begun, &after), TR_EV_FAILED);
    CHECK_EQ(t.state, TR_IDLE);
    CHECK_EQ(g.mode, 2);
    uint32_t b;
    CHECK_EQ(tr_pad(&t, 5000, &b), 0);   /* given up: the pad is the player's again */
    /* the failure comes at the timeout, not before */
    titlereset u;
    tr_begin(&u, 0);
    for (uint64_t v = 0; v < TR_TIMEOUT; v++) CHECK_EQ(tr_vblank(&u, v, 2, 7), TR_EV_NONE);
    CHECK_EQ(tr_vblank(&u, TR_TIMEOUT, 2, 7), TR_EV_FAILED);
}

static void test_late_title(void) {
    titlereset t;
    tr_begin(&t, 0);
    CHECK_EQ(tr_vblank(&t, 10, 0, 7), TR_EV_BEGUN);
    CHECK_EQ(tr_vblank(&t, 10 + TR_SETTLE - 1, 0, 0), TR_EV_NONE);
    CHECK_EQ(tr_vblank(&t, 10 + TR_SETTLE, 0, 0), TR_EV_LATE);
    CHECK_EQ(t.state, TR_IDLE);
    /* the title menu also counts as the title */
    tr_begin(&t, 0);
    CHECK_EQ(tr_vblank(&t, 1, 0, 7), TR_EV_BEGUN);
    CHECK_EQ(tr_vblank(&t, 2, 0, 4), TR_EV_DONE);
}

static void test_cancel(void) {
    titlereset t;
    tr_begin(&t, 0);
    tr_cancel(&t);
    uint32_t b;
    CHECK_EQ(tr_pad(&t, 3, &b), 0);
    CHECK_EQ(tr_vblank(&t, 3, 0, 3), TR_EV_NONE);
    CHECK_EQ(tr_unavailable(&t, 2), TR_OK);
}

int main(void) {
    test_title_from();
    test_available();
    test_pattern();
    test_reset_in_play();
    test_reset_after_a_pause();
    test_never_resets();
    test_late_title();
    test_cancel();
    printf("test_titlereset: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
