/* The pad's Back shortcuts (padcombo.h): Back pressed alone opens Settings
 * on the press, another button while it is held makes it a chord (the overlay
 * closes the screen again; Back + L is a chord like any other), and L
 * is withheld from the game while Back is held (padc_l_blocked and
 * hostpad.c's hostopt_map_buttons).  Also the input script's BACK. */
#include "padcombo.h"
#include "hostopt.h"
#include "game.h"
#include "../src/input_script.h"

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

enum { BACK = 0x0020, START = 0x0010, A = 0x1000, B = 0x2000, LB = 0x0100, RB = 0x0200, UP = 0x0001 };

/* a run of identical readings, 1/60 s apart; returns the actions seen (bit per PADC_*) */
static int hold(padc_state *s, uint16_t xi, uint8_t lt, uint8_t rt, int frames) {
    int seen = 0;
    for (int i = 0; i < frames; i++) {
        int r = padc_step(s, xi, lt, rt);
        if (r) seen |= 1 << r;
    }
    return seen;
}
#define OPENS (1 << PADC_SETTINGS)
#define CHORD (1 << PADC_CHORD)

static void state_machine(void) {
    padc_state s;
    memset(&s, 0, sizeof s);

    /* v0.7.15: a clean press opens on the PRESS (the release felt laggy);
     * holding it and letting go does nothing more */
    CHECK_EQ(hold(&s, 0, 0, 0, 5), 0);
    CHECK_EQ(hold(&s, BACK, 0, 0, 1), OPENS);
    CHECK_EQ(hold(&s, BACK, 0, 0, 30), 0);   /* held: once, never again */
    CHECK_EQ(hold(&s, 0, 0, 0, 10), 0);      /* the release: nothing */
    /* the next press: again (the overlay closes the open screen with it) */
    CHECK_EQ(hold(&s, BACK, 0, 0, 3), OPENS);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);

    /* Back, then another button while Back is held: a chord, once */
    CHECK_EQ(hold(&s, BACK, 0, 0, 3), OPENS);
    CHECK_EQ(hold(&s, BACK | A, 0, 0, 3), CHORD);
    CHECK_EQ(hold(&s, BACK, 0, 0, 3), 0);
    CHECK_EQ(hold(&s, BACK | B, 0, 0, 3), 0);   /* a second button: still the same chord */
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    /* Back+Start (a Windows combo): a chord */
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), OPENS);
    CHECK_EQ(hold(&s, BACK | START, 0, 0, 2), CHORD);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    /* a button already held when Back goes down: nothing at all */
    hold(&s, B, 0, 0, 2);
    CHECK_EQ(hold(&s, B | BACK, 0, 0, 2), 0);
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), 0);
    CHECK_EQ(hold(&s, BACK | A, 0, 0, 2), 0);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    /* a trigger past the threshold, the D-pad: other buttons as well */
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), OPENS);
    CHECK_EQ(hold(&s, BACK, 0, 200, 2), CHORD);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), OPENS);
    CHECK_EQ(hold(&s, BACK | UP, 0, 0, 2), CHORD);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    hold(&s, 0, 0, 255, 2);   /* a trigger already pulled */
    CHECK_EQ(hold(&s, BACK, 0, 255, 2), 0);
    CHECK_EQ(hold(&s, 0, 0, 0, 2), 0);
    /* a resting trigger (drift below the threshold) does not */
    CHECK_EQ(hold(&s, BACK, 12, 20, 5), OPENS);
    CHECK_EQ(hold(&s, 0, 0, 0, 1), 0);
    /* after a chord, a clean press works again */
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), OPENS);
    CHECK_EQ(hold(&s, 0, 0, 0, 1), 0);

    /* Back + L, however often (the developer-mode count is gone): a chord
     * only, nothing else */
    CHECK_EQ(hold(&s, BACK, 0, 0, 2), OPENS);
    int seen = 0;
    for (int i = 0; i < 10; i++) {
        seen |= hold(&s, BACK | LB, 0, 0, 2);
        seen |= hold(&s, BACK, 0, 0, 3);
    }
    CHECK_EQ(seen, CHORD);
    hold(&s, 0, 0, 0, 2);
    hold(&s, BACK, 0, 0, 2);
    seen = 0;
    for (int i = 0; i < 6; i++) { seen |= hold(&s, BACK, 255, 0, 2); seen |= hold(&s, BACK, 0, 0, 2); }
    CHECK_EQ(seen, CHORD);
    hold(&s, 0, 0, 0, 2);
    /* L presses without Back: nothing */
    for (int i = 0; i < 6; i++) { CHECK_EQ(hold(&s, LB, 0, 0, 2), 0); hold(&s, 0, 0, 0, 2); }
    hold(&s, 0, 0, 0, 2);
}

static void l_filter(void) {
    int st = 0;
    CHECK(!padc_l_blocked(&st, LB, 255));          /* no Back: L passes */
    CHECK(padc_l_blocked(&st, BACK, 0));           /* Back held */
    CHECK(padc_l_blocked(&st, BACK | LB, 255));    /* L with Back: withheld */
    CHECK(padc_l_blocked(&st, LB, 255));           /* Back let go first: still withheld ... */
    CHECK(padc_l_blocked(&st, 0, 200));
    CHECK(!padc_l_blocked(&st, 0, 0));             /* ... until L is released */
    CHECK(!padc_l_blocked(&st, LB, 0));
    CHECK(padc_l_blocked(&st, BACK, 0));
    CHECK(!padc_l_blocked(&st, 0, 10));            /* a resting trigger is "released" */

    /* the game's side (hostpad.c): LT and LB (mapped to L) give no L while Back is held */
    int lt, rt;
    lt = 255; rt = 0;
    uint32_t dc = hostopt_map_buttons(LB, &lt, &rt);
    CHECK_EQ(lt, 255);                             /* without Back: L as before */
    (void)dc;
    lt = 0; rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    for (int i = 0; i < 5; i++) {
        lt = 0; rt = 0;
        hostopt_map_buttons(BACK | LB, &lt, &rt);
        CHECK_EQ(lt, 0);
        lt = 255; rt = 0;
        hostopt_map_buttons(BACK, &lt, &rt);
        CHECK_EQ(lt, 0);
        lt = 0; rt = 0;
        hostopt_map_buttons(BACK, &lt, &rt);
    }
    lt = 0; rt = 0;
    dc = hostopt_map_buttons(BACK | A, &lt, &rt);   /* other buttons still reach the game */
    CHECK(dc & (1u << 2));
    lt = 0; rt = 0;
    hostopt_map_buttons(LB, &lt, &rt);              /* Back let go, LB still held: withheld */
    CHECK_EQ(lt, 0);
    lt = 0; rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    lt = 0; rt = 0;
    hostopt_map_buttons(LB, &lt, &rt);              /* a new press: L again */
    CHECK_EQ(lt, 255);
    lt = 0; rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    /* RB (here mapped to Y, D2's Enhanced) never reaches the game while Back
     * is held, nor after it until RB is let go: Back + RB is the quick save
     * chord only.  RT is not withheld */
    {
        int keep = g_hostopt.map[XB_RB];
        g_hostopt.map[XB_RB] = DCB_Y;
        lt = rt = 0;
        CHECK_EQ(hostopt_map_buttons(RB, &lt, &rt), 1u << 9);   /* without Back: Y */
        hostopt_map_buttons(0, &lt, &rt);
        lt = rt = 0;
        hostopt_map_buttons(BACK, &lt, &rt);
        CHECK_EQ(hostopt_map_buttons(BACK | RB, &lt, &rt), 0);
        CHECK_EQ(hostopt_map_buttons(RB, &lt, &rt), 0);      /* Back let go first: still withheld */
        rt = 255;
        hostopt_map_buttons(BACK, &lt, &rt);
        CHECK_EQ(rt, 255);                                  /* the trigger is not */
        lt = rt = 0;
        hostopt_map_buttons(0, &lt, &rt);
        CHECK_EQ(hostopt_map_buttons(RB, &lt, &rt), 1u << 9);   /* a new press: Y again */
        hostopt_map_buttons(0, &lt, &rt);
        /* the input script's RB through the same filter and remapping */
        lt = rt = 0;
        CHECK_EQ(hostopt_map_script_shoulders(RB, &lt, &rt), 1u << 9);
        CHECK_EQ(hostopt_map_script_shoulders(BACK | RB, &lt, &rt), 0);
        CHECK_EQ(hostopt_map_script_shoulders(0, &lt, &rt), 0);
        g_hostopt.map[XB_RB] = keep;
    }
    /* LB as the game's own button (gamedesc.h pad_lb_game; D2's lb_map):
     * not its remapping, held for the game; withheld with Back as L is */
    {
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        g_hostopt.lb_map = 1;
        lt = rt = 0;
        CHECK_EQ(hostopt_map_buttons(LB, &lt, &rt), 0);
        CHECK_EQ(lt, 0);
        CHECK(hostopt_lb_game_held());
        hostopt_map_buttons(0, &lt, &rt);
        CHECK(!hostopt_lb_game_held());
        hostopt_map_buttons(BACK, &lt, &rt);
        hostopt_map_buttons(BACK | LB, &lt, &rt);
        CHECK(!hostopt_lb_game_held());                    /* Back + LB: the quick load only */
        hostopt_map_buttons(LB, &lt, &rt);
        CHECK(!hostopt_lb_game_held());
        hostopt_map_buttons(0, &lt, &rt);
        lt = rt = 0;
        hostopt_map_script_shoulders(LB, &lt, &rt);
        CHECK(hostopt_lb_game_held());
        CHECK_EQ(lt, 0);
        hostopt_map_script_shoulders(0, &lt, &rt);
        g_hostopt.lb_map = 0;
        lt = rt = 0;
        hostopt_map_buttons(LB, &lt, &rt);                 /* off: L again */
        CHECK_EQ(lt, 255);
        CHECK(!hostopt_lb_game_held());
        hostopt_map_buttons(0, &lt, &rt);
        g_sh4rt_game = game;
    }
    /* Start with Back is no longer withheld (the Back+Start chord is gone) */
    lt = 0; rt = 0;
    dc = hostopt_map_buttons(BACK | START, &lt, &rt);
    CHECK(dc & (1u << 3));
    hostopt_map_buttons(0, &lt, &rt);

    /* a button held as a menu closes reaches the game only after release */
    g_hostopt_capture = 1;
    lt = rt = 0;
    hostopt_map_buttons(B, &lt, &rt);
    g_hostopt_capture = 0;
    lt = rt = 0;
    CHECK(!(hostopt_map_buttons(B, &lt, &rt) & (1u << 1)));
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    lt = rt = 0;
    CHECK(hostopt_map_buttons(B, &lt, &rt) & (1u << 1));
    hostopt_map_buttons(0, &lt, &rt);

    /* review H2: the Settings screen pauses the emulation, so the game does
     * not poll at all between the menu opening and closing.  What is held as
     * it closes (B, A on Close, the D-pad, a trigger) is latched at the close
     * (hostopt_menu_closed) and reaches the game only after release. */
    enum { DC_B_ = 1u << 1, DC_A_ = 1u << 2, DC_UP_ = 1u << 4 };
    lt = rt = 0;
    CHECK_EQ(hostopt_map_buttons(UP, &lt, &rt), DC_UP_);   /* no menu: the D-pad as before */
    hostopt_map_buttons(0, &lt, &rt);
    g_hostopt_capture = 1;                                 /* opened; no poll while open */
    g_hostopt_capture = 0;                                 /* closed with B, A, Up and LT, RT held */
    hostopt_menu_closed(B | A | UP, 255, 200);
    lt = 255; rt = 200;
    CHECK_EQ(hostopt_map_buttons(B | A | UP, &lt, &rt), 0);
    CHECK_EQ(lt, 0);
    CHECK_EQ(rt, 0);
    lt = 255; rt = 0;                                      /* RT let go, the rest still held */
    CHECK_EQ(hostopt_map_buttons(B | A | UP, &lt, &rt), 0);
    CHECK_EQ(lt, 0);
    lt = 0; rt = 255;                                      /* LT let go, RT pressed again: a new press */
    CHECK_EQ(hostopt_map_buttons(A, &lt, &rt), 0);        /* B and Up let go; A still held */
    CHECK_EQ(rt, 255);
    lt = rt = 0;
    CHECK_EQ(hostopt_map_buttons(B | UP, &lt, &rt), DC_B_ | DC_UP_);   /* pressed again: they reach the game */
    lt = 255; rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    CHECK_EQ(lt, 255);                                     /* LT after its release: passes */
    lt = rt = 0;
    CHECK_EQ(hostopt_map_buttons(A, &lt, &rt), DC_A_);
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    /* a resting trigger (below the threshold) at the close is not latched */
    g_hostopt_capture = 1;
    g_hostopt_capture = 0;
    hostopt_menu_closed(0, 12, 0);
    lt = 12; rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    CHECK_EQ(lt, 12);
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
}

/* a pad that goes away while Back is held: back again with Back still held,
 * that Back is not a fresh press (nothing until it is let go) */
static void disconnect(void) {
    padc_state s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(hold(&s, BACK, 0, 0, 5), OPENS);
    padc_disconnected(&s);                  /* unplugged with Back down */
    CHECK_EQ(hold(&s, BACK, 0, 0, 3), 0);   /* back again, Back still held: nothing */
    CHECK_EQ(hold(&s, BACK | A, 0, 0, 3), 0);
    CHECK_EQ(hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(hold(&s, BACK, 0, 0, 3), OPENS);   /* and the next clean press works */
    CHECK_EQ(hold(&s, 0, 0, 0, 1), 0);
    padc_disconnected(&s);                  /* unplugged with nothing held */
    CHECK_EQ(hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(hold(&s, BACK, 0, 0, 1), OPENS);
    hold(&s, 0, 0, 0, 1);
}

/* R3 (the right stick clicked in) re-centres: a clean click fires once, on
 * the release; Back at any moment of it (a chord), the stick pushed (RS +
 * stick: the free camera's nearer / farther), a menu or a mapping spoil it */
enum { RS = 0x0080 };
static int r3_hold(padc_r3_state *s, uint16_t xi, int moved, int blocked, int frames) {
    int n = 0;
    for (int i = 0; i < frames; i++) n += padc_r3_step(s, xi, moved, blocked);
    return n;
}

static void r3_click(void) {
    padc_r3_state s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 5), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 6), 0);       /* held: nothing yet */
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 1), 1);        /* the release: one re-centre */
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 10), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 120), 0);     /* a long hold: still a click on release */
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 2), 1);
    /* other buttons held meanwhile do not matter (A + R3) */
    CHECK_EQ(r3_hold(&s, RS | A, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, A, 0, 0, 2), 1);
    r3_hold(&s, 0, 0, 0, 2);
    /* Back + R3: a chord, in either order, also when Back goes first */
    CHECK_EQ(r3_hold(&s, BACK, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, BACK | RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, BACK, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS | BACK, 0, 0, 1), 0);   /* Back pressed during the click */
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, BACK, 0, 0, 3), 0);         /* let go together with Back down */
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    /* the stick pushed while held: RS + stick (zoom), not a click */
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 1, 0, 10), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    /* the stick pushed before or after the click is fine */
    CHECK_EQ(r3_hold(&s, 0, 1, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 1, 0, 1), 1);
    /* a menu open (or R3 mapped to a Dreamcast button) at any moment: nothing */
    CHECK_EQ(r3_hold(&s, RS, 0, 1, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 1, 3), 0);           /* released as a menu opens */
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 1), 1);           /* and a clean one after it works */
    /* the pad gone with R3 held: back with R3 still held is no click */
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    padc_r3_disconnected(&s);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    padc_r3_disconnected(&s);                       /* gone with nothing held */
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 3), 0);
    CHECK_EQ(r3_hold(&s, RS, 0, 0, 2), 0);
    CHECK_EQ(r3_hold(&s, 0, 0, 0, 1), 1);

    /* Back + R3 x5 is a chord only */
    padc_state b;
    memset(&b, 0, sizeof b);
    CHECK_EQ(hold(&b, BACK, 0, 0, 2), OPENS);
    int seen = 0;
    for (int i = 0; i < 5; i++) {
        seen |= hold(&b, BACK | RS, 0, 0, 3);
        seen |= hold(&b, BACK, 0, 0, 3);
    }
    CHECK_EQ(seen, CHORD);
    hold(&b, 0, 0, 0, 2);
}

/* the game's side of R3 (hostpad.c): unmapped R3 gives the game nothing by
 * itself; the re-centre's L is a short L press through the same filter as
 * the pad's own L */
static void r3_game_side(void) {
    int lt, rt;
    CHECK_EQ(g_hostopt.map[XB_RTHUMB], DCB_NONE);   /* unmapped by default */
    lt = rt = 0;
    CHECK_EQ(hostopt_map_buttons(RS, &lt, &rt), 0);  /* pad data unchanged by R3 itself */
    CHECK_EQ(lt, 0);
    CHECK_EQ(rt, 0);
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    /* no pulse started: never an L */
    for (uint64_t v = 100; v < 120; v++) CHECK(!hostopt_recentre_inject(v));
    /* a pulse: L for exactly n vblanks, then nothing */
    hostopt_recentre_pulse(200, 6);
    int n = 0;
    for (uint64_t v = 200; v < 220; v++) n += hostopt_recentre_inject(v);
    CHECK_EQ(n, 6);
    CHECK(!hostopt_recentre_inject(203));            /* over: it does not come back */
    /* Back held (L withheld from the game): the pulse is dropped for good */
    hostopt_recentre_pulse(300, 6);
    CHECK(hostopt_recentre_inject(300));
    lt = rt = 0;
    hostopt_map_buttons(BACK, &lt, &rt);
    CHECK(!hostopt_recentre_inject(301));
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    CHECK(!hostopt_recentre_inject(302));
    /* a menu open: dropped as well */
    hostopt_recentre_pulse(400, 6);
    g_hostopt_capture = 1;
    CHECK(!hostopt_recentre_inject(400));
    g_hostopt_capture = 0;
    CHECK(!hostopt_recentre_inject(401));
    /* the clock going back (a state load) ends it; n = 0 cancels */
    hostopt_recentre_pulse(500, 6);
    CHECK(!hostopt_recentre_inject(450));
    CHECK(!hostopt_recentre_inject(501));
    hostopt_recentre_pulse(600, 6);
    hostopt_recentre_pulse(0, 0);
    CHECK(!hostopt_recentre_inject(600));
    /* mapped to a Dreamcast button, R3 is that button */
    g_hostopt.map[XB_RTHUMB] = DCB_Y;
    lt = rt = 0;
    CHECK_EQ(hostopt_map_buttons(RS, &lt, &rt), 1u << 9);
    lt = rt = 0;
    hostopt_map_buttons(0, &lt, &rt);
    g_hostopt.map[XB_RTHUMB] = DCB_NONE;
}

static void script_back(void) {
    ins_script s;
    memset(&s, 0, sizeof s);
    s.log = NULL;
    char err[200] = "";
    char text[] = "0 BACK 10\n20 BACK+L 4\n";
    CHECK_EQ(ins_parse(&s, text, err, sizeof err), 0);
    ins_pad p;
    CHECK(ins_step(&s, 2, NULL, NULL, &p));
    CHECK(p.buttons & INS_BACK);
    CHECK_EQ(p.lt, 0);
    CHECK(ins_step(&s, 21, NULL, NULL, &p));
    CHECK(p.buttons & INS_BACK);
    CHECK_EQ(p.lt, 255);
    char line[200];
    ins_format(line, sizeof line, 0, 4, &p);
    CHECK(strstr(line, "BACK") != NULL);
    ins_free(&s);
    /* RS: the host pad's R3, kept apart from the Dreamcast bits */
    memset(&s, 0, sizeof s);
    char text2[] = "0 RS 6\n10 RS+BACK 4\n";
    CHECK_EQ(ins_parse(&s, text2, err, sizeof err), 0);
    CHECK(ins_step(&s, 2, NULL, NULL, &p));
    CHECK_EQ(p.buttons, INS_RS);
    CHECK_EQ(p.buttons & 0xFFFFu, 0);   /* nothing the game reads */
    CHECK(ins_step(&s, 11, NULL, NULL, &p));
    CHECK_EQ(p.buttons, INS_RS | INS_BACK);
    ins_free(&s);
    /* LB / RB: the host pad's shoulders (the quick save chord), not the game's L / R */
    memset(&s, 0, sizeof s);
    char text3[] = "0 BACK+RB 4\n10 BACK+LB 4\n";
    CHECK_EQ(ins_parse(&s, text3, err, sizeof err), 0);
    CHECK(ins_step(&s, 2, NULL, NULL, &p));
    CHECK_EQ(p.buttons, INS_BACK | INS_RB);
    CHECK_EQ(p.rt, 0);
    CHECK(ins_step(&s, 11, NULL, NULL, &p));
    CHECK_EQ(p.buttons, INS_BACK | INS_LB);
    CHECK_EQ(p.lt, 0);
    ins_free(&s);
}

/* the quick save / load chord (padc_quick_chord): Back + RB alone saves,
 * Back + LB alone loads, at the reading where padc_step says PADC_CHORD;
 * anything else held as well is an ordinary chord */
static void quick_chord(void) {
    CHECK_EQ(padc_quick_chord(BACK | RB, 0, 0), PADC_QSAVE);
    CHECK_EQ(padc_quick_chord(BACK | LB, 0, 0), PADC_QLOAD);
    CHECK_EQ(padc_quick_chord(BACK | LB | RB, 0, 0), PADC_NONE);
    CHECK_EQ(padc_quick_chord(BACK | RB | A, 0, 0), PADC_NONE);
    CHECK_EQ(padc_quick_chord(BACK | RB, 200, 0), PADC_NONE);   /* a trigger too */
    CHECK_EQ(padc_quick_chord(BACK | LB, 0, 200), PADC_NONE);
    CHECK_EQ(padc_quick_chord(BACK | RB, PADC_TRIG_OTHER, 0), PADC_QSAVE);   /* a resting trigger is not pressed */
    CHECK_EQ(padc_quick_chord(RB, 0, 0), PADC_NONE);            /* no Back: the game's R */
    CHECK_EQ(padc_quick_chord(BACK, 0, 0), PADC_NONE);
    /* in sequence: Back opens (the quick menu), RB joins: the chord, saved once */
    padc_state s;
    memset(&s, 0, sizeof s);
    int saves = 0;
    uint16_t seq[] = {BACK, BACK, BACK | RB, BACK | RB, BACK, 0, BACK, BACK | LB, 0};
    int kinds[3] = {0, 0, 0};
    for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
        int r = padc_step(&s, seq[i], 0, 0);
        if (r == PADC_CHORD) {
            int q = padc_quick_chord(seq[i], 0, 0);
            kinds[q]++;
            saves += q == PADC_QSAVE;
        }
    }
    CHECK_EQ(saves, 1);
    CHECK_EQ(kinds[PADC_QSAVE], 1);
    CHECK_EQ(kinds[PADC_QLOAD], 1);
    /* RB already held when Back goes down: no menu, no chord, no save */
    memset(&s, 0, sizeof s);
    CHECK_EQ(hold(&s, RB, 0, 0, 3), 0);
    CHECK_EQ(hold(&s, RB | BACK, 0, 0, 3), 0);
}

int main(void) {
    state_machine();
    quick_chord();
    l_filter();
    disconnect();
    r3_click();
    r3_game_side();
    script_back();
    printf("test_padcombo: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
