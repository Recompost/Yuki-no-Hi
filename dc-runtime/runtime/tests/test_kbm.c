/* Keyboard and mouse (kbm.h, kbm_core.c, settings.c, input_script.c): key
 * names, binding parse / format and the ini round trip, the pad the keys
 * give (diagonals normalised, the walk key below the game's run threshold),
 * the mouse-count -> angle maths and the input script's keys= / mouse=. */
#include "hostopt.h"
#include "../src/input_script.h"
#include "kbm.h"
#include "titlereset.h"
#include "game.h"       /* g_sh4rt_game */
#include "gamedesc.h"   /* a game's own layout (kbm_game) */
#include "sh4.h"        /* SH4_RAM_OFF */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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
#define CHECK_NEAR(a, b, eps) do { \
    double a_ = (double)(a), b_ = (double)(b); \
    if (fabs(a_ - b_) <= (eps)) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %g, expected %g\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

static void env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

/* a fake keyboard */
static uint8_t g_down[256];
static int down(void *u, int vk) { (void)u; return g_down[vk & 0xFF]; }
static void press(const char *names) {
    memset(g_down, 0, sizeof g_down);
    char buf[128];
    snprintf(buf, sizeof buf, "%s", names);
    for (char *t = strtok(buf, "+"); t; t = strtok(NULL, "+")) {
        int vk = kbm_key_parse(t);
        if (vk > 0) g_down[vk] = 1;
    }
}
static kbm_pad map_c(const char *names, int combat) {
    kbm_pad p;
    press(names);
    kbm_map(kbm_default_bind, down, NULL, combat, &p);
    return p;
}
static kbm_pad map(const char *names) { return map_c(names, 0); }
/* the stick byte the game reads (maple_input.c axis) and the magnitude it computes */
static int axis_byte(float v) { double a = 128.0 + v * 127.5; return (int)lround(a < 0 ? 0 : a > 255 ? 255 : a); }
static double game_mag(const kbm_pad *p) {
    double x = axis_byte(p->sx) - 128, y = axis_byte(p->sy) - 128;
    if (fabs(x) < 20) x = 0;   /* the game's per-axis dead zone */
    if (fabs(y) < 20) y = 0;
    return sqrt(x * x + y * y);
}

static void test_names(void) {
    char nb[24];
    CHECK_EQ(kbm_key_parse("W"), 'W');
    CHECK_EQ(kbm_key_parse("w"), 'W');
    CHECK_EQ(kbm_key_parse("7"), '7');
    CHECK_EQ(kbm_key_parse("Space"), 0x20);
    CHECK_EQ(kbm_key_parse("lshift"), 0xA0);
    CHECK_EQ(kbm_key_parse("Shift"), 0xA0);
    CHECK_EQ(kbm_key_parse("Mouse1"), 1);
    CHECK_EQ(kbm_key_parse("RMB"), 2);
    CHECK_EQ(kbm_key_parse("Esc"), 0x1B);
    CHECK_EQ(kbm_key_parse("Escape"), 0x1B);
    CHECK_EQ(kbm_key_parse("F11"), 0x7A);
    CHECK_EQ(kbm_key_parse("VK_C1"), 0xC1);
    CHECK_EQ(kbm_key_parse("none"), 0);
    CHECK_EQ(kbm_key_parse("Nope"), -1);
    CHECK_EQ(kbm_key_parse("F25"), -1);
    CHECK(!strcmp(kbm_key_name(0x20, nb, sizeof nb), "Space"));
    CHECK(!strcmp(kbm_key_name(0xA0, nb, sizeof nb), "LShift"));
    CHECK(!strcmp(kbm_key_name(0x7A, nb, sizeof nb), "F11"));
    CHECK(!strcmp(kbm_key_name(0xC1, nb, sizeof nb), "VK_C1"));
    /* every name reads back as itself */
    for (int vk = 1; vk < 255; vk++) {
        kbm_key_name(vk, nb, sizeof nb);
        CHECK_EQ(kbm_key_parse(nb), vk);
    }
    CHECK(kbm_key_reserved(0x70) && kbm_key_reserved(0x74) && kbm_key_reserved(0x78) && kbm_key_reserved(0x7B));
    CHECK(!kbm_key_reserved('W'));
    /* the defaults never use a reserved key */
    for (int a = 0; a < KA_COUNT; a++)
        for (int s = 0; s < KBM_SLOTS; s++) CHECK(!kbm_key_reserved(kbm_bind_get(kbm_default_bind[a], s)));
}

static void test_bindings(void) {
    int p = 0;
    char buf[64];
    CHECK(kbm_bind_parse("E, Space, Enter", &p));
    CHECK_EQ(kbm_bind_get(p, 0), 'E');
    CHECK_EQ(kbm_bind_get(p, 1), 0x20);
    CHECK_EQ(kbm_bind_get(p, 2), 0x0D);
    kbm_bind_format(p, buf, sizeof buf);
    CHECK(!strcmp(buf, "E, Space, Enter"));
    CHECK(kbm_bind_parse("none", &p) && p == 0);
    kbm_bind_format(0, buf, sizeof buf);
    CHECK(!strcmp(buf, "none"));
    CHECK(kbm_bind_parse("Mouse2,V", &p) && kbm_bind_get(p, 0) == 2 && kbm_bind_get(p, 1) == 'V');
    CHECK(kbm_bind_parse("W, W", &p) && p == 'W');   /* a duplicate counts once */
    CHECK(!kbm_bind_parse("A, B, C, D", &p));          /* at most three */
    CHECK(!kbm_bind_parse("A, Bogus", &p));
    p = KBM_V0731_ACTION_DEFAULT;
    p = kbm_bind_remove(p, 0x20);                       /* compacts */
    CHECK_EQ(kbm_bind_get(p, 0), 'E');
    CHECK_EQ(kbm_bind_get(p, 1), 0x0D);
    CHECK_EQ(kbm_bind_get(p, 2), 0);
    CHECK(kbm_bind_has(p, 0x0D) && !kbm_bind_has(p, 0x20));
    CHECK_EQ(p, kbm_default_bind[KA_ACTION]);           /* v0.7.32: the action is E, Enter */
    /* F is bound to nothing (v0.7.32: it was attack, which jumps while exploring) */
    for (int a = 0; a < KA_COUNT; a++) CHECK(!kbm_bind_has(kbm_default_bind[a], 'F'));
    /* no key bound twice in the defaults */
    for (int a = 0; a < KA_COUNT; a++)
        for (int s = 0; s < KBM_SLOTS; s++) {
            int vk = kbm_bind_get(kbm_default_bind[a], s);
            for (int b = 0; vk && b < KA_COUNT; b++)
                if (b != a) CHECK(!kbm_bind_has(kbm_default_bind[b], vk));
        }
}

static void test_ini(void) {
    const char *ini = "test_kbm.ini";
    FILE *f = fopen(ini, "w");
    fputs("preset = custom\nkey_attack = Mouse1, J\nkey_walk = LCtrl\nmouse_sensitivity = 75\nmouse_invert_y = 1\n"
          "key_map = Bogus\n", f);
    fclose(f);
    env("ILLBLEED_INI", ini);
    hostopt_reload();
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 1 | 'J' << 8);
    CHECK_EQ(g_hostopt.kb[KA_WALK], 0xA2);
    CHECK_EQ(g_hostopt.kb[KA_MAP], kbm_default_bind[KA_MAP]);   /* bad value: the default */
    CHECK_EQ(g_hostopt.kb[KA_FORWARD], 'W');
    CHECK_EQ(g_hostopt.mouse_sens, 75);
    CHECK_EQ(g_hostopt.mouse_invert_y, 1);
    g_hostopt.kb[KA_FIRST] = kbm_bind_set(0, 0, 'G');
    CHECK_EQ(hostopt_save(), 0);
    f = fopen(ini, "r");
    char text[8192] = "";
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f) fclose(f);
    text[n] = 0;
    CHECK(strstr(text, "key_attack = Mouse1, J\n") != NULL);
    CHECK(strstr(text, "key_first_person = G\n") != NULL);
    /* an ini without key_layout: its missing key_action meant v0.7.31's
     * default, and with the player's own attack it is kept (kbm_migrate_space) */
    CHECK(strstr(text, "key_action = E, Space, Enter\n") != NULL);
    CHECK(strstr(text, "key_layout = 2\n") != NULL);
    CHECK(strstr(text, "cam1p_freelook = 0\n") != NULL);
    hostopt_reload();
    CHECK_EQ(g_hostopt.kb[KA_FIRST], 'G');
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 1 | 'J' << 8);
    /* environment: ILLBLEED_KEY_<ACTION> */
    env("ILLBLEED_KEY_ATTACK", "K");
    hostopt_reload();
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 'K');
    env("ILLBLEED_KEY_ATTACK", NULL);
    /* presets: Enhanced turns the free look on, Original off; bindings are never a preset's */
    hostopt_preset_apply(PRESET_ENHANCED);
    CHECK_EQ(g_hostopt.cam1p_freelook, 1);
    CHECK_EQ(g_hostopt.kb[KA_FIRST], 'G');
    hostopt_preset_apply(PRESET_ORIGINAL);
    CHECK_EQ(g_hostopt.cam1p_freelook, 0);
    /* no ini: the defaults */
    env("ILLBLEED_INI", "none");
    hostopt_reload();
    for (int a = 0; a < KA_COUNT; a++) CHECK_EQ(g_hostopt.kb[a], kbm_default_bind[a]);
    CHECK_EQ(g_hostopt.mouse_sens, 40);
    CHECK_EQ(g_hostopt.cam1p_freelook, 0);
    remove(ini);
}

static void test_map(void) {
    kbm_pad p = map("W");
    CHECK(p.stick);
    CHECK_NEAR(p.sx, 0.0, 1e-6);
    CHECK_NEAR(p.sy, -1.0, 1e-6);
    CHECK(game_mag(&p) > 125.0);                      /* full tilt: the game runs */
    p = map("W+D");                                    /* diagonal: the same length */
    CHECK_NEAR(sqrt(p.sx * p.sx + p.sy * p.sy), 1.0, 1e-5);
    CHECK_NEAR(p.sx, 0.70710678, 1e-5);
    CHECK_NEAR(p.sy, -0.70710678, 1e-5);
    CHECK(game_mag(&p) > 125.0);
    p = map("A+S");
    CHECK_NEAR(p.sx, -0.70710678, 1e-5);
    CHECK_NEAR(p.sy, 0.70710678, 1e-5);
    p = map("W+S");                                    /* opposite keys cancel */
    CHECK(!p.stick);
    p = map("W+LShift");                               /* walk */
    CHECK_NEAR(sqrt(p.sx * p.sx + p.sy * p.sy), KBM_WALK_TILT, 1e-5);
    CHECK(game_mag(&p) < 110.0 && game_mag(&p) > 40.0);
    p = map("W+A+LShift");                             /* diagonal walk: both axes out of the dead zone, under 125 */
    CHECK(game_mag(&p) < 110.0 && game_mag(&p) > 40.0);
    CHECK(abs(axis_byte(p.sx) - 128) >= 20 && abs(axis_byte(p.sy) - 128) >= 20);
    p = map("LShift");                                 /* walk alone moves nothing */
    CHECK(!p.stick && !p.any);
    /* buttons */
    p = map("E");
    CHECK_EQ(p.buttons, 1u << 2);                      /* A */
    p = map("Enter");
    CHECK_EQ(p.buttons, 1u << 2);
    p = map("Space");
    CHECK_EQ(p.buttons, 1u << 10);                     /* X: jump exploring, attack in a fight */
    p = map_c("Space", 1);
    CHECK_EQ(p.buttons, 1u << 10);                     /* X wherever */
    p = map("F");
    CHECK(!p.any);                                     /* unbound */
    p = map("Mouse1");
    CHECK_EQ(p.buttons, 1u << 2);                      /* context exploring: A */
    p = map_c("Mouse1", 1);
    CHECK_EQ(p.buttons, 1u << 10);                     /* context in a fight: X */
    p = map_c("E", 1);
    CHECK_EQ(p.buttons, 1u << 2);                      /* action stays A in a fight */
    p = map("Q");
    CHECK_EQ(p.buttons, 1u << 1);                      /* B */
    p = map("Tab");
    CHECK_EQ(p.buttons, 1u << 9);                      /* Y: map */
    p = map("Esc");
    CHECK_EQ(p.buttons, 1u << 3);                      /* Start */
    p = map("Up+Left");
    CHECK_EQ(p.buttons, (1u << 4) | (1u << 6));
    p = map("Mouse2");
    CHECK_EQ(p.rt, 255);
    CHECK_EQ(p.lt, 0);
    p = map("R");
    CHECK_EQ(p.lt, 255);
    CHECK(p.any);
}

/* the context binding: the fight test and the latch */
static void test_context(void) {
    CHECK(kbm_combat_from(5, 0));                      /* a fight */
    CHECK(!kbm_combat_from(0, 0));                     /* exploring */
    CHECK(!kbm_combat_from(12, 0));                    /* an encounter about to start / just over */
    CHECK(!kbm_combat_from(13, 1));                    /* its first frame */
    CHECK(!kbm_combat_from(6, 0));                     /* the fight won */
    CHECK(!kbm_combat_from(14, 0));                    /* dying */
    CHECK(!kbm_combat_from(5, 3));                     /* VISITOR STATUS over a fight */
    CHECK(!kbm_combat_from(5, 1));                     /* an event scene */
    CHECK(!kbm_combat_from(0xFFFFFFFFu, 0));
    int latch = -1;
    CHECK_EQ(kbm_context_latch(&latch, 0, 1), 0);      /* not held: nothing */
    CHECK_EQ(latch, -1);
    CHECK_EQ(kbm_context_latch(&latch, 1, 0), 0);      /* pressed exploring: A ... */
    CHECK_EQ(kbm_context_latch(&latch, 1, 1), 0);      /* ... while held, even when a fight starts */
    CHECK_EQ(kbm_context_latch(&latch, 0, 1), 0);      /* released */
    CHECK_EQ(kbm_context_latch(&latch, 1, 1), 1);      /* pressed in a fight: X ... */
    CHECK_EQ(kbm_context_latch(&latch, 1, 0), 1);      /* ... while held, also once it ends */
    CHECK_EQ(kbm_context_latch(&latch, 0, 0), 0);
    CHECK_EQ(kbm_context_latch(&latch, 1, 0), 0);
    /* the defaults: attack Space only, context Mouse1 */
    CHECK_EQ(kbm_default_bind[KA_ATTACK], 0x20);
    CHECK_EQ(kbm_default_bind[KA_CONTEXT], KBM_VK_LBUTTON);
    CHECK(!strcmp(kbm_action_keys[KA_CONTEXT], "context"));
    CHECK(!strcmp(kbm_action_keys[KA_MAP], "map"));
    /* migration of an older ini (no key_context line) */
    int kb[KA_COUNT];
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_ATTACK] = KBM_OLD_ATTACK_DEFAULT;            /* the old default attack: Mouse1 moves */
    CHECK_EQ(kbm_migrate_context(kb, 0), 1);
    CHECK_EQ(kb[KA_ATTACK], 'F');
    CHECK_EQ(kb[KA_CONTEXT], KBM_VK_LBUTTON);
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_ATTACK] = KBM_OLD_ATTACK_DEFAULT;            /* a key_context line: nothing changes */
    CHECK_EQ(kbm_migrate_context(kb, 1), 0);
    CHECK_EQ(kb[KA_ATTACK], KBM_OLD_ATTACK_DEFAULT);
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_ATTACK] = KBM_PACK2(KBM_VK_LBUTTON, 'J');    /* the player's own attack with Mouse1: kept, context gives way */
    CHECK_EQ(kbm_migrate_context(kb, 0), 1);
    CHECK_EQ(kb[KA_ATTACK], KBM_PACK2(KBM_VK_LBUTTON, 'J'));
    CHECK_EQ(kb[KA_CONTEXT], 0);
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_ATTACK] = 'K';                               /* attack without Mouse1: context keeps it */
    CHECK_EQ(kbm_migrate_context(kb, 0), 0);
    CHECK_EQ(kb[KA_ATTACK], 'K');
    CHECK_EQ(kb[KA_CONTEXT], KBM_VK_LBUTTON);
}

/* the cursor capture: the game's pause screens (lock 3: the map, VISITOR
 * STATUS) keep it and only drop the movement; our own menus free it */
static void test_capture(void) {
    CHECK_EQ(kbm_capture_mode(1, 1, 0, 0), KBM_CAP_LOOK);              /* in play */
    CHECK_EQ(kbm_capture_mode(1, 1, 0, 1), KBM_CAP_LOOK);              /* an event scene: as before */
    CHECK_EQ(kbm_capture_mode(1, 1, 0, KBM_LOCK_PAUSE), KBM_CAP_HOLD); /* the map: still captured, no movement */
    CHECK_EQ(kbm_capture_mode(1, 1, 1, KBM_LOCK_PAUSE), KBM_CAP_OFF);  /* Settings over the map: free */
    CHECK_EQ(kbm_capture_mode(1, 1, 1, 0), KBM_CAP_OFF);               /* Settings in play: free */
    CHECK_EQ(kbm_capture_mode(1, 0, 0, 0), KBM_CAP_OFF);               /* another window has the focus */
    CHECK_EQ(kbm_capture_mode(1, 0, 0, KBM_LOCK_PAUSE), KBM_CAP_OFF);
    CHECK_EQ(kbm_capture_mode(0, 1, 0, 0), KBM_CAP_OFF);               /* never clicked (a pad player) */
    CHECK_EQ(kbm_capture_mode(0, 1, 0, KBM_LOCK_PAUSE), KBM_CAP_OFF);
    CHECK_EQ(KBM_LOCK_PAUSE, 3);
}

/* keys held when the focus comes back (kbm_key_gate): kept up until released,
 * checked as each key is asked in the first poll (no sweep of all keys) */
static void test_key_gate(void) {
    uint8_t s[256];
    memset(s, 0, sizeof s);
    /* Alt+Tab back with Tab (Map) still down: up for the game in the first poll */
    CHECK_EQ(kbm_key_gate(s, '\t', 1, 1), 0);
    CHECK_EQ(kbm_key_gate(s, '\t', 1, 0), 0);   /* later polls: still held, still up */
    CHECK_EQ(kbm_key_gate(s, '\t', 0, 0), 0);   /* released */
    CHECK_EQ(kbm_key_gate(s, '\t', 1, 0), 1);   /* a new press is the game's */
    /* a key up at the first poll is not touched: pressed after, it is down */
    CHECK_EQ(kbm_key_gate(s, 'W', 0, 1), 0);
    CHECK_EQ(kbm_key_gate(s, 'W', 1, 0), 1);
    /* the first poll does not cut a key whose release the gate already saw */
    memset(s, 0, sizeof s);
    s['E'] = 1;                                   /* kept up since a menu closed */
    CHECK_EQ(kbm_key_gate(s, 'E', 0, 1), 0);
    CHECK_EQ(s['E'], 0);
    CHECK_EQ(kbm_key_gate(s, 'E', 1, 0), 1);
    /* only the key asked is marked */
    memset(s, 0, sizeof s);
    kbm_key_gate(s, 'A', 1, 1);
    int marked = 0;
    for (int i = 0; i < 256; i++) marked += s[i] != 0;
    CHECK_EQ(marked, 1);
    CHECK_EQ(kbm_key_gate(s, 0x1A0 /* vk & 0xFF = 0xA0 */, 0, 0), 0);
}

/* the mouse buttons on the pause screens: right = Back (B), the others
 * nothing; a click there stays off for its binding until released */
static kbm_pad pause_map(kbm_pause_mouse *m, int pause, const char *names, uint32_t *back) {
    kbm_pad p;
    press(names);
    *back = kbm_pause_mouse_step(m, pause, down, NULL);
    kbm_pause_wrap w = {m, down, NULL};
    kbm_map(kbm_default_bind, kbm_pause_down, &w, 0, &p);
    p.buttons |= *back;
    return p;
}
static void test_pause_mouse(void) {
    const uint32_t B = 1u << 1, A = 1u << 2, Y = 1u << 9;
    kbm_pause_mouse m;
    memset(&m, 0, sizeof m);
    uint32_t back;
    /* in play: the bindings (Mouse1 context = A, Mouse2 first person = R) */
    kbm_pad p = pause_map(&m, 0, "Mouse1", &back);
    CHECK_EQ(p.buttons, A);
    CHECK_EQ(back, 0);
    p = pause_map(&m, 0, "", &back);
    p = pause_map(&m, 0, "Mouse2", &back);
    CHECK_EQ(p.rt, 255);
    CHECK_EQ(back, 0);
    /* the map opens with Mouse2 still held: not Back, not R any more */
    p = pause_map(&m, 1, "Mouse2", &back);
    CHECK_EQ(back, 0);
    CHECK_EQ(p.rt, 0);
    p = pause_map(&m, 1, "", &back);
    /* on the map: left, middle, side buttons do nothing */
    p = pause_map(&m, 1, "Mouse1+Mouse3+Mouse4+Mouse5", &back);
    CHECK_EQ(p.buttons, 0);
    CHECK_EQ(p.lt, 0);
    CHECK_EQ(back, 0);
    p = pause_map(&m, 1, "", &back);
    /* right: B while held, also with the keys */
    p = pause_map(&m, 1, "Mouse2", &back);
    CHECK_EQ(back, B);
    CHECK_EQ(p.buttons, B);
    CHECK_EQ(p.rt, 0);
    p = pause_map(&m, 1, "Mouse2+Tab", &back);
    CHECK_EQ(p.buttons, B | Y);   /* the keys unchanged on the map */
    /* the map closes with it held: no B in play, no first person until released */
    p = pause_map(&m, 0, "Mouse2", &back);
    CHECK_EQ(back, 0);
    CHECK_EQ(p.buttons, 0);
    CHECK_EQ(p.rt, 0);
    /* a pause screen again while still held: no new Back */
    p = pause_map(&m, 1, "Mouse2", &back);
    CHECK_EQ(back, 0);
    p = pause_map(&m, 0, "Mouse2", &back);
    CHECK_EQ(p.rt, 0);
    /* released: its binding again */
    p = pause_map(&m, 0, "", &back);
    p = pause_map(&m, 0, "Mouse2", &back);
    CHECK_EQ(p.rt, 255);
    /* a left click on the map held into play: no A */
    p = pause_map(&m, 0, "", &back);
    p = pause_map(&m, 1, "Mouse1", &back);
    CHECK_EQ(p.buttons, 0);
    p = pause_map(&m, 0, "Mouse1", &back);
    CHECK_EQ(p.buttons, 0);
    p = pause_map(&m, 0, "", &back);
    p = pause_map(&m, 0, "Mouse1", &back);
    CHECK_EQ(p.buttons, A);
    /* the keys on a pause screen: as their bindings */
    p = pause_map(&m, 1, "Q+E", &back);
    CHECK_EQ(p.buttons, A | B);
}

static void test_mouse(void) {
    float r, u;
    kbm_mouse_angles(100, 0, 40, 0, &r, &u);           /* 100 counts at 40: 8.8 degrees right */
    CHECK_NEAR(r * 57.2957795, 8.8, 1e-3);
    CHECK_NEAR(u, 0.0, 1e-9);
    kbm_mouse_angles(0, -50, 40, 0, &r, &u);           /* mouse up (screen y down) = look up */
    CHECK_NEAR(u * 57.2957795, 4.4, 1e-3);
    kbm_mouse_angles(0, -50, 40, 1, &r, &u);           /* inverted */
    CHECK_NEAR(u * 57.2957795, -4.4, 1e-3);
    kbm_mouse_angles(-10, 0, 200, 0, &r, &u);          /* linear in counts and sensitivity: no acceleration */
    float r2, u2;
    kbm_mouse_angles(-1, 0, 200, 0, &r2, &u2);
    CHECK_NEAR(r, 10.0 * r2, 1e-7);
    CHECK_NEAR(r * 57.2957795, -4.4, 1e-3);
}

static void test_script(void) {
    ins_script s;
    char err[256];
    memset(&s, 0, sizeof s);
    s.log = NULL;
    CHECK_EQ(ins_parse(&s, "0 - 10 keys=W+LShift mouse=12.5,-3\n+0 A 2 keys=Mouse1\n", err, sizeof err), 0);
    ins_pad p;
    CHECK(ins_step(&s, 0, NULL, NULL, &p));
    CHECK_EQ(s.kb_nkeys, 2);
    CHECK_EQ(s.kb_keys[0], 'W');
    CHECK_EQ(s.kb_keys[1], 0xA0);
    CHECK_NEAR(s.kb_mx, 12.5, 1e-6);
    CHECK_NEAR(s.kb_my, -3.0, 1e-6);
    CHECK(ins_step(&s, 9, NULL, NULL, &p));
    CHECK_EQ(s.kb_nkeys, 2);
    CHECK(ins_step(&s, 10, NULL, NULL, &p));          /* the second press: Mouse1 and A */
    CHECK_EQ(s.kb_nkeys, 1);
    CHECK_EQ(s.kb_keys[0], 1);
    CHECK_NEAR(s.kb_mx, 0.0, 1e-6);
    CHECK_EQ(p.buttons, 1u << 2);
    ins_step(&s, 12, NULL, NULL, &p);
    CHECK_EQ(s.kb_nkeys, 0);
    ins_free(&s);
    memset(&s, 0, sizeof s);
    CHECK(ins_parse(&s, "0 - 10 keys=W+Bogus\n", err, sizeof err) != 0);
    ins_free(&s);
    memset(&s, 0, sizeof s);
    CHECK(ins_parse(&s, "0 - 10 mouse=3\n", err, sizeof err) != 0);
    ins_free(&s);
}

/* v0.7.32: Space is X (jump / attack), F unbound (kbm_migrate_space) */
static void old_layout(int kb[KA_COUNT]) {
    memcpy(kb, kbm_default_bind, sizeof(int) * KA_COUNT);
    kb[KA_ACTION] = KBM_V0731_ACTION_DEFAULT;
    kb[KA_ATTACK] = KBM_V0731_ATTACK_DEFAULT;
}
static void load_text(const char *ini, const char *text) {
    FILE *f = fopen(ini, "w");
    fputs(text, f);
    fclose(f);
    env("ILLBLEED_INI", ini);
    hostopt_reload();
}
static void test_migrate_space(void) {
    int kb[KA_COUNT];
    /* the old defaults: E, Enter and Space; F unbound */
    old_layout(kb);
    CHECK_EQ(kbm_migrate_space(kb), KBM_MIGRATED_SWAP);
    for (int a = 0; a < KA_COUNT; a++) CHECK_EQ(kb[a], kbm_default_bind[a]);
    CHECK_EQ(kbm_migrate_space(kb), 0);                /* the new layout: nothing to do */
    /* the player's own attack, old action: both kept (Space stays action) */
    old_layout(kb);
    kb[KA_ATTACK] = 'J';
    CHECK_EQ(kbm_migrate_space(kb), 0);
    CHECK_EQ(kb[KA_ACTION], KBM_V0731_ACTION_DEFAULT);
    CHECK_EQ(kb[KA_ATTACK], 'J');
    /* old attack, the player's own action without Space: Space added, F kept */
    old_layout(kb);
    kb[KA_ACTION] = KBM_PACK2('E', 'G');
    CHECK_EQ(kbm_migrate_space(kb), KBM_MIGRATED_ADDED);
    CHECK_EQ(kb[KA_ACTION], KBM_PACK2('E', 'G'));
    CHECK_EQ(kb[KA_ATTACK], KBM_PACK2(0x20, 'F'));
    /* old attack, the player's own action with Space: unchanged (no double binding) */
    old_layout(kb);
    kb[KA_ACTION] = KBM_PACK2(0x20, 'G');
    CHECK_EQ(kbm_migrate_space(kb), 0);
    CHECK_EQ(kb[KA_ACTION], KBM_PACK2(0x20, 'G'));
    CHECK_EQ(kb[KA_ATTACK], 'F');
    /* old defaults, but Space also bound to another action: unchanged */
    old_layout(kb);
    kb[KA_MAP] = KBM_PACK2(0x09, 0x20);
    CHECK_EQ(kbm_migrate_space(kb), 0);
    CHECK_EQ(kb[KA_ATTACK], 'F');
    /* old defaults, F also bound elsewhere: the swap only frees F from attack */
    old_layout(kb);
    kb[KA_MAP] = KBM_PACK2(0x09, 'F');
    CHECK_EQ(kbm_migrate_space(kb), KBM_MIGRATED_SWAP);
    CHECK_EQ(kb[KA_ATTACK], 0x20);
    CHECK_EQ(kb[KA_MAP], KBM_PACK2(0x09, 'F'));

    /* through illbleed.ini (settings.c) */
    const char *ini = "test_kbm_space.ini";
    CHECK(hostopt_take_keys_notice() == NULL);
    /* a v0.7.31 ini (every key written, no key_layout): migrated, said once */
    load_text(ini, "preset = custom\nkey_action = E, Space, Enter\nkey_attack = F\nkey_context = Mouse1\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_PACK2('E', 0x0D));
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 0x20);
    CHECK_EQ(g_hostopt.kb[KA_CONTEXT], KBM_VK_LBUTTON);
    CHECK_EQ(g_hostopt.key_layout, KBM_LAYOUT_SPACE);
    const char *n = hostopt_take_keys_notice();
    CHECK(n && !strcmp(n, "Space now jumps (and attacks in a fight); E examines"));
    CHECK(hostopt_take_keys_notice() == NULL);
    CHECK_EQ(hostopt_save(), 0);                       /* saved: key_layout = 2, never migrated again */
    hostopt_reload();
    CHECK(hostopt_take_keys_notice() == NULL);
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 0x20);
    /* the old layout bound back on purpose (key_layout = 2): kept */
    load_text(ini, "preset = custom\nkey_layout = 2\nkey_action = E, Space, Enter\nkey_attack = F\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_V0731_ACTION_DEFAULT);
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 'F');
    CHECK(hostopt_take_keys_notice() == NULL);
    /* the older Mouse1, F (no key_context line): Mouse1 to context, then the swap */
    load_text(ini, "preset = custom\nkey_action = E, Space, Enter\nkey_attack = Mouse1, F\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_PACK2('E', 0x0D));
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 0x20);
    CHECK_EQ(g_hostopt.kb[KA_CONTEXT], KBM_VK_LBUTTON);
    CHECK(hostopt_take_keys_notice() != NULL);
    /* the player's own attack with the old action: both kept */
    load_text(ini, "preset = custom\nkey_action = E, Space, Enter\nkey_attack = J\nkey_context = Mouse1\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_V0731_ACTION_DEFAULT);
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 'J');
    CHECK(hostopt_take_keys_notice() == NULL);
    /* the old attack with the player's own action: Space added, F kept */
    load_text(ini, "preset = custom\nkey_action = E, G\nkey_attack = F\nkey_context = Mouse1\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_PACK2('E', 'G'));
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], KBM_PACK2(0x20, 'F'));
    n = hostopt_take_keys_notice();
    CHECK(n && !strcmp(n, "Space now also jumps (and attacks in a fight)"));
    /* an old ini without the key lines: read as the old defaults, then swapped */
    load_text(ini, "preset = custom\nmouse_sensitivity = 50\n");
    CHECK_EQ(g_hostopt.kb[KA_ACTION], KBM_PACK2('E', 0x0D));
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 0x20);
    CHECK(hostopt_take_keys_notice() != NULL);
    /* no ini: the new defaults, nothing said */
    env("ILLBLEED_INI", "none");
    hostopt_reload();
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 0x20);
    CHECK(hostopt_take_keys_notice() == NULL);
    remove(ini);
}

/* the fullscreen auto-capture (v0.7.32): kbm_auto_engage and its filters */
static void test_auto_capture(void) {
    const int K_ = KBM_IN_KEY, M_ = KBM_IN_MOUSE_MOVE;
    CHECK_EQ(kbm_auto_engage(1, 1, 0, 0, K_), 1);                  /* fullscreen, in play: a key */
    CHECK_EQ(kbm_auto_engage(1, 1, 0, 0, M_), 1);                  /* ... a real mouse move */
    CHECK_EQ(kbm_auto_engage(1, 1, 0, 1, K_), 1);                  /* an event scene (lock 1): as play */
    CHECK_EQ(kbm_auto_engage(1, 1, 0, 0, 0), 0);                   /* no keyboard / mouse input (the pad) */
    CHECK_EQ(kbm_auto_engage(0, 1, 0, 0, K_ | M_), 0);             /* windowed: a click only */
    CHECK_EQ(kbm_auto_engage(1, 0, 0, 0, K_ | M_), 0);             /* another window has the focus */
    CHECK_EQ(kbm_auto_engage(1, 1, 1, 0, K_ | M_), 0);             /* Settings / developer menu / start screen / question */
    CHECK_EQ(kbm_auto_engage(1, 1, 0, KBM_LOCK_PAUSE, K_ | M_), 0);/* VISITOR STATUS, the map */
    /* game keys: the bindings, not the reserved keys, Alt or Win */
    CHECK(kbm_key_is_game_input(kbm_default_bind, 'W', 0));
    CHECK(kbm_key_is_game_input(kbm_default_bind, 0x20, 0));       /* Space: X */
    CHECK(kbm_key_is_game_input(kbm_default_bind, 0xA0, 0));       /* LShift: walk */
    CHECK(kbm_key_is_game_input(kbm_default_bind, 0x1B, 0));       /* Esc: Start */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 'F', 0));       /* unbound */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x70, 0));      /* F1 */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x74, 0));      /* F5 */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x78, 0));      /* F9 */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x7B, 0));      /* F12 */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x12, 0));      /* Alt */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0xA4, 0));
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x5B, 0));      /* Win */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, 0x09, 1));      /* Win+Tab */
    CHECK(!kbm_key_is_game_input(kbm_default_bind, KBM_VK_LBUTTON, 0));   /* a click is the click path */
    int kb[KA_COUNT];
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_START] = KBM_PACK2(0x12, 'P');                           /* Alt bound by the player: still not counted */
    CHECK(!kbm_key_is_game_input(kb, 0x12, 0));
    kb[KA_MAP] = 'F';
    CHECK(kbm_key_is_game_input(kb, 'F', 0));                      /* the player's own binding counts */
    /* the pointer: only a change of position is a move */
    kbm_ptr p = {0, 0, 0};
    CHECK_EQ(kbm_pointer_moved(&p, 100, 200), 0);                  /* the baseline */
    CHECK_EQ(kbm_pointer_moved(&p, 100, 200), 0);                  /* the same position (a clip, a cursor change) */
    CHECK_EQ(kbm_pointer_moved(&p, 101, 200), 1);
    CHECK_EQ(kbm_pointer_moved(&p, 101, 199), 1);
    CHECK_EQ(kbm_pointer_moved(&p, 101, 199), 0);
    p.have = 0;                                                    /* after a menu / a release: a new baseline */
    CHECK_EQ(kbm_pointer_moved(&p, 5, 5), 0);
    CHECK_EQ(kbm_pointer_moved(&p, 6, 5), 1);
}

/* the title screen's Start (kbm_title_start): only on PRESS START BUTTON,
 * from the keys that give A (Action and the context binding) */
static void test_title_start(void) {
    const uint32_t START = 1u << 3, A = 1u << 2;
    /* the title state from the game's words (mode s16, phase u32) */
    CHECK_EQ(title_screen_from(0, 3), TITLE_PRESS_START);
    CHECK_EQ(title_screen_from(0, 4), TITLE_MENU);
    CHECK_EQ(title_screen_from(0xFFFF0000u, 3), TITLE_PRESS_START);   /* the s16 read wider */
    for (uint32_t ph = 0; ph < 9; ph++)
        if (ph != 3 && ph != 4) CHECK_EQ(title_screen_from(0, ph), TITLE_NONE);   /* card, logo, NEW GAME, past it */
    CHECK_EQ(title_screen_from(2, 3), TITLE_NONE);   /* play with a stale phase */
    CHECK_EQ(title_screen_from(2, 7), TITLE_NONE);   /* play as in every save state */
    CHECK_EQ(title_screen_from(3, 4), TITLE_NONE);   /* the intro story */
    CHECK_EQ(title_screen_from(4, 7), TITLE_NONE);   /* LOAD GAME / OPTIONS */
    CHECK_EQ(title_screen_from(7, 7), TITLE_NONE);   /* the minigame */
    /* default bindings: Enter, E and Mouse1 press Start at PRESS START */
    const char *yes[] = {"Enter", "E", "Mouse1", "Enter+W"};
    for (size_t i = 0; i < sizeof yes / sizeof yes[0]; i++) {
        press(yes[i]);
        CHECK_EQ(kbm_title_start(kbm_default_bind, down, NULL, TITLE_PRESS_START), START);
    }
    /* other keys do not (Esc / P are Start through their own binding) */
    const char *no[] = {"Space", "Q", "Tab", "Mouse2", "W", "Esc", ""};
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        press(no[i]);
        CHECK_EQ(kbm_title_start(kbm_default_bind, down, NULL, TITLE_PRESS_START), 0);
    }
    /* nowhere else: the title menu (A works there), play, nothing */
    press("Enter");
    CHECK_EQ(kbm_title_start(kbm_default_bind, down, NULL, TITLE_MENU), 0);
    CHECK_EQ(kbm_title_start(kbm_default_bind, down, NULL, TITLE_NONE), 0);
    press("Mouse1");
    CHECK_EQ(kbm_title_start(kbm_default_bind, down, NULL, TITLE_NONE), 0);
    /* in play Enter is A only (kbm_map), no Start */
    kbm_pad p = map("Enter");
    CHECK_EQ(p.buttons, A);
    /* rebound: the rule follows Action and the context binding */
    int kb[KA_COUNT];
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_ACTION] = 'J';                       /* Enter no longer confirms */
    kb[KA_CONTEXT] = 0;                        /* Mouse1 unbound from context ... */
    kb[KA_CANCEL] = KBM_PACK2('Q', 0x01);      /* ... and made Cancel */
    press("J");
    CHECK_EQ(kbm_title_start(kb, down, NULL, TITLE_PRESS_START), START);
    press("Enter");
    CHECK_EQ(kbm_title_start(kb, down, NULL, TITLE_PRESS_START), 0);
    press("Mouse1");
    CHECK_EQ(kbm_title_start(kb, down, NULL, TITLE_PRESS_START), 0);
    kb[KA_CONTEXT] = 'K';
    press("K");
    CHECK_EQ(kbm_title_start(kb, down, NULL, TITLE_PRESS_START), START);

    /* the latch (kbm_title_apply): Enter held from PRESS START into the menu
     * is Start, then nothing (never A) until it is let go */
    int latch = 0;
    uint32_t b;
    press("Enter");
    b = map("Enter").buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_PRESS_START, &latch, &b), 1);
    CHECK_EQ(b, START);                                  /* Start, the A taken out */
    b = map("Enter").buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_MENU, &latch, &b), 1);
    CHECK_EQ(b, 0);                                      /* the menu is up, Enter still held: no A, no Start */
    press("");
    b = map("").buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_MENU, &latch, &b), 0);
    CHECK_EQ(latch, 0);                                  /* let go */
    b = map("Enter").buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_MENU, &latch, &b), 0);
    CHECK_EQ(b, A);                                      /* a new press in the menu: A, as before */
    /* Mouse1 likewise; Mouse1 + W keeps the stick */
    latch = 0;
    kbm_pad mp = map("Mouse1+W");
    b = mp.buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_PRESS_START, &latch, &b), 1);
    CHECK_EQ(b, START);
    CHECK(mp.stick);
    /* in play nothing changes, whatever is held */
    latch = 0;
    const char *play[] = {"Enter", "E", "Mouse1", "Esc", "Space+Enter"};
    for (size_t i = 0; i < sizeof play / sizeof play[0]; i++) {
        kbm_pad pp = map(play[i]);
        b = pp.buttons;
        CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_NONE, &latch, &b), 0);
        CHECK_EQ(b, pp.buttons);
        CHECK_EQ(latch, 0);
    }
    /* Esc at PRESS START: Start through its own binding, no latch */
    b = map("Esc").buttons;
    CHECK_EQ(kbm_title_apply(kbm_default_bind, down, NULL, TITLE_PRESS_START, &latch, &b), 0);
    CHECK_EQ(b, START);
}

/* a game's own layout (kbm.h kbm_layout): rules, the choice kept while a key
 * is held, the wheel's presses */
static kbm_layout_state g_ls;
static uint64_t g_now;
static kbm_pad lmap_b(const int *bind, const kbm_layout *lay, const char *names, float wheel, int ready) {
    kbm_pad p;
    press(names);
    kbm_map_layout(bind, lay, &g_ls, down, NULL, wheel, ready, ++g_now, &p);
    return p;
}
static kbm_pad lmap(const kbm_layout *lay, const char *names) { return lmap_b(kbm_default_bind, lay, names, 0.f, 1); }
enum { T_A = 1 << 2, T_B = 1 << 1, T_X = 1 << 10, T_START = 1 << 3, T_LEFT = 1 << 6, T_RIGHT = 1 << 7 };

static void test_layout(void) {
    static const kbm_rule rules[] = {
        {KA_FORWARD, 0, KO_RT, 1}, {KA_CONTEXT, 0, KO_RT, 0}, {KA_FIRST, KBM_VK_RBUTTON, KO_B, 0}};
    static const kbm_layout ride = {"ride", rules, 3, KO_NONE, KO_NONE};
    static const kbm_layout fight = {"fight", NULL, 0, KO_X, KO_B};
    static const kbm_layout menu = {"menu", NULL, 0, KO_DLEFT, KO_DRIGHT};
    memset(&g_ls, 0, sizeof g_ls);
    /* no layout: the plain meaning, as kbm_map outside a fight */
    static const char *const keys[] = {"W", "W+D", "S+LShift", "A+D", "E", "Mouse1", "Mouse2", "R", "Space", "Q+Enter", "Up+Left", "P", "M"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        kbm_pad a = map(keys[i]), b;
        lmap(NULL, "");
        b = lmap(NULL, keys[i]);
        CHECK_EQ(a.buttons, b.buttons);
        CHECK_EQ(a.lt, b.lt);
        CHECK_EQ(a.rt, b.rt);
        CHECK_NEAR(a.sx, b.sx, 1e-6);
        CHECK_NEAR(a.sy, b.sy, 1e-6);
        CHECK_EQ(a.stick, b.stick);
        CHECK_EQ(a.any, b.any);
    }
    /* rules: an action's, and one key's of an action */
    lmap(&ride, "");
    kbm_pad p = lmap(&ride, "W+D");
    CHECK_EQ(p.rt, 255);
    CHECK_NEAR(p.sx, 1.f, 1e-6);   /* W is no part of the stick */
    CHECK_NEAR(p.sy, 0.f, 1e-6);
    CHECK_EQ(lmap(&ride, "Mouse2").buttons, T_B);
    CHECK_EQ(lmap(&ride, "V").rt, 255);
    CHECK_EQ(lmap(&ride, "V").buttons, 0);
    /* the choice is kept: a key whose meaning changes under it goes quiet
     * until released; a live rule takes it at once */
    lmap(NULL, "");
    CHECK_EQ(lmap(NULL, "Mouse1+W").buttons, T_A);
    p = lmap(&ride, "Mouse1+W");
    CHECK_EQ(p.buttons, 0);
    CHECK_EQ(p.rt, 255);           /* W's: live */
    CHECK_EQ(p.stick, 0);
    p = lmap(&ride, "Mouse1");
    CHECK_EQ(p.rt, 0);             /* the click's A does not become the throttle */
    lmap(&ride, "");
    CHECK_EQ(lmap(&ride, "Mouse1").rt, 255);
    p = lmap(NULL, "Mouse1+W");    /* back: the click quiet, W pressed now: the stick */
    CHECK_EQ(p.any, 1);
    CHECK_EQ(p.buttons, 0);
    CHECK_NEAR(p.sy, -1.f, 1e-6);
    lmap(&ride, "W");
    p = lmap(NULL, "W");           /* the throttle held as the ride ends: not the stick */
    CHECK_EQ(p.any, 0);
    p = lmap(NULL, "W");
    CHECK_EQ(p.any, 0);
    CHECK_EQ(lmap(NULL, "Q").buttons, T_B);
    /* a player's bindings: the rules go by action */
    int kb[KA_COUNT];
    memcpy(kb, kbm_default_bind, sizeof kb);
    kb[KA_FORWARD] = 'T';
    kb[KA_FIRST] = 'V';
    kb[KA_MAP] = KBM_VK_RBUTTON;   /* moved: its own action's, not the rule's */
    lmap_b(kb, &ride, "", 0.f, 1);
    CHECK_EQ(lmap_b(kb, &ride, "T", 0.f, 1).rt, 255);
    CHECK_EQ(lmap_b(kb, &ride, "Mouse2", 0.f, 1).buttons, 1 << 9);
    /* the wheel: one press and release a notch */
    lmap(&fight, "");
    int down_n = 0, edges = 0, was = 0;
    for (int i = 0; i < 40; i++) {
        p = lmap_b(kbm_default_bind, &fight, "", i ? 0.f : 2.f, 1);
        CHECK(p.buttons == 0 || p.buttons == T_X);
        down_n += p.buttons != 0;
        edges += p.buttons && !was;
        was = p.buttons != 0;
    }
    CHECK_EQ(edges, 2);
    CHECK_EQ(down_n, 2 * (int)KBM_WHEEL_PRESS);
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", -1.f, 1).buttons, T_B);
    for (int i = 0; i < 10; i++) lmap(&fight, "");
    /* part notches add up; turned back they are dropped */
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", 0.5f, 1).buttons, 0);
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", -0.75f, 1).buttons, 0);
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", -0.25f, 1).buttons, T_B);
    for (int i = 0; i < 10; i++) lmap(&fight, "");
    /* a spin: at most KBM_WHEEL_QUEUE wait; turned back, none of them */
    edges = was = 0;
    for (int i = 0; i < 200; i++) {
        p = lmap_b(kbm_default_bind, &fight, "", i ? 0.f : 20.f, 1);
        edges += p.buttons && !was;
        was = p.buttons != 0;
    }
    CHECK_EQ(edges, KBM_WHEEL_QUEUE);
    /* a notch waits for the game (wheel_ready), then goes; the mode changed:
     * dropped, not carried into the other layout */
    lmap(&menu, "");
    CHECK_EQ(lmap_b(kbm_default_bind, &menu, "", -1.f, 0).buttons, 0);
    CHECK_EQ(lmap_b(kbm_default_bind, &menu, "", 0.f, 0).buttons, 0);
    CHECK_EQ(lmap_b(kbm_default_bind, &menu, "", 0.f, 1).buttons, T_RIGHT);
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", 0.f, 1).buttons, 0);
    for (int i = 0; i < 10; i++) lmap(&menu, "");
    CHECK_EQ(lmap_b(kbm_default_bind, &menu, "", 1.f, 0).buttons, 0);
    CHECK_EQ(lmap(&fight, "").buttons, 0);
    CHECK_EQ(lmap(&menu, "").buttons, 0);
    /* no part for the wheel: nothing, nor saved up */
    CHECK_EQ(lmap_b(kbm_default_bind, &ride, "", 3.f, 1).any, 0);
    CHECK_EQ(lmap(&fight, "").any, 0);
    /* a state load puts the vblank count back: the wheel still answers */
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", 1.f, 1).buttons, T_X);
    for (int i = 0; i < 4; i++) lmap(&fight, "");
    g_now = 10;
    g_ls.wheel_next = 100000;
    g_ls.wheel_off = 99990;
    CHECK_EQ(lmap_b(kbm_default_bind, &fight, "", 1.f, 1).buttons, T_X);
}

/* kbm_migrate_defaults and D2's table (the game repository d2_keys.c) */
static void w32(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + SH4_RAM_OFF(a), &v, 4); }
static void test_d2_keys(void) {
    int game = g_sh4rt_game;
    CHECK(game_ops_illbleed.kbm == NULL);   /* STILLBLEED: the shared defaults, labels and mapping */
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    CHECK(game_kbm_defaults() == kbm_default_bind);
    for (int a = 0; a < KA_COUNT; a++) CHECK(game_kbm_label(a) == kbm_action_labels[a]);
    CHECK_EQ(game_kbm_layout_version(), KBM_LAYOUT_SPACE);
    g_sh4rt_game = SH4RT_GAME_D2;
    const kbm_game *g = game_ops()->kbm;
    const int *kd = game_kbm_defaults();
    CHECK(g && kd == g->defaults);
    /* every action named; no key on two actions; the old defaults the shared ones */
    for (int a = 0; a < KA_COUNT; a++) {
        CHECK(game_kbm_label(a) && *game_kbm_label(a));
        CHECK_EQ(g->old_defaults[a], kbm_default_bind[a]);
        for (int s = 0; s < KBM_SLOTS; s++)
            for (int b = a + 1; b < KA_COUNT; b++) CHECK(!kbm_bind_has(kd[b], kbm_bind_get(kd[a], s)));
    }
    CHECK_EQ(kd[KA_RECENTRE], KBM_PACK2('F', KBM_VK_MBUTTON));
    CHECK_EQ(kd[KA_FIRST], KBM_PACK3('R', KBM_VK_RBUTTON, 'V'));

    /* the layouts, from guest RAM */
    uint8_t *ram = (uint8_t *)calloc(1, 16 << 20);
    const uint32_t mode = 0x8C688E40u;
    w32(ram, 0x8C2D1244u, mode);
    memset(&g_ls, 0, sizeof g_ls);
#define AT(m, q) (w32(ram, mode, m), w32(ram, 0x8C3C80C4u, q), g->layout(ram))
#define P(lay, names, wheel) (lmap_b(kd, lay, "", 0.f, 1), lmap_b(kd, lay, names, wheel, 1))
    const kbm_layout *foot = AT(2, 0), *fight = AT(3, 3), *items = AT(0x103, 2), *weapons = AT(0x103, 4), *ride = AT(0x0A, 7);
    CHECK(foot == NULL);
    CHECK(fight && items && ride && items == weapons && fight != ride);
    CHECK(AT(0x0B, 3) == fight);       /* a fight on the snowmobile */
    CHECK(AT(0x10B, 2) == items);
    CHECK(AT(0x102, 2) == items);      /* on foot */
    CHECK(AT(0x140, 4) == items);      /* the cabin */
    CHECK(AT(0x200A, 7) == ride);
    CHECK(AT(0x2002, 7) == NULL);      /* getting off */
    CHECK(AT(0x80200A, 7) == NULL);    /* the experience screen: the left button is A */
    CHECK(AT(0x21, 3) == NULL);        /* a scene */
    CHECK(AT(0x40, 0) == NULL);
    static const char *const a_keys[] = {"E", "Enter", "Mouse1"};
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(P(foot, a_keys[i], 0.f).buttons, T_A);
        CHECK_EQ(P(fight, a_keys[i], 0.f).buttons, T_A);
        CHECK_EQ(P(items, a_keys[i], 0.f).buttons, T_A);
    }
    CHECK_EQ(P(fight, "Space", 0.f).buttons, T_X);
    CHECK_EQ(P(fight, "Q", 0.f).buttons, T_B);
    CHECK_EQ(P(fight, "", 1.f).buttons, T_X);
    for (int i = 0; i < 8; i++) P(fight, "", 0.f);
    CHECK_EQ(P(fight, "", -1.f).buttons, T_B);
    CHECK_EQ(P(fight, "F", 0.f).lt, 255);
    CHECK_EQ(P(fight, "Mouse3", 0.f).lt, 255);
    CHECK_EQ(P(fight, "R", 0.f).rt, 255);
    CHECK_EQ(P(fight, "Mouse2", 0.f).rt, 255);
    /* A / D the next target left / right, W / S nothing, the arrow keys the stick */
    CHECK_EQ(P(fight, "A", 0.f).buttons, T_X);
    CHECK_EQ(P(fight, "D", 0.f).buttons, T_B);
    CHECK_EQ(P(fight, "A", 0.f).stick, 0);
    CHECK_EQ(P(fight, "W", 0.f).any, 0);
    CHECK_EQ(P(fight, "S", 0.f).any, 0);
    CHECK_NEAR(P(fight, "Up", 0.f).sy, -1.f, 1e-6);
    CHECK_NEAR(P(fight, "Right", 0.f).sx, 1.f, 1e-6);
    CHECK_EQ(P(fight, "Right", 0.f).buttons, 0);
    /* walking left as a fight starts: no turn until A is pressed again */
    lmap_b(kd, foot, "", 0.f, 1);
    CHECK_NEAR(lmap_b(kd, foot, "A", 0.f, 1).sx, -1.f, 1e-6);
    CHECK_EQ(lmap_b(kd, fight, "A", 0.f, 1).any, 0);
    CHECK_EQ(P(fight, "A", 0.f).buttons, T_X);
    /* the right button opens the weapon menu, closes it, and held on opens nothing */
    lmap_b(kd, fight, "", 0.f, 1);
    CHECK_EQ(lmap_b(kd, fight, "Mouse2", 0.f, 1).rt, 255);
    CHECK_EQ(lmap_b(kd, weapons, "Mouse2", 0.f, 1).any, 0);
    CHECK_EQ(P(weapons, "Mouse2", 0.f).buttons, T_B);
    CHECK_EQ(lmap_b(kd, fight, "Mouse2", 0.f, 1).any, 0);
    CHECK_EQ(P(items, "Q", 0.f).buttons, T_B);
    CHECK_EQ(P(items, "F", 0.f).lt, 255);
    CHECK_EQ(P(items, "R", 0.f).rt, 255);
    CHECK_NEAR(P(items, "A", 0.f).sx, -1.f, 1e-6);
    CHECK_NEAR(P(items, "D", 0.f).sx, 1.f, 1e-6);
    for (int i = 0; i < 8; i++) P(items, "", 0.f);
    CHECK_EQ(P(items, "", 1.f).buttons, T_LEFT);
    for (int i = 0; i < 8; i++) P(items, "", 0.f);
    CHECK_EQ(P(items, "", -1.f).buttons, T_RIGHT);
    CHECK_EQ(g->wheel_ready(ram, items), 1);
    w32(ram, 0x8C3C81B0u, 5);          /* the list slides */
    CHECK_EQ(g->wheel_ready(ram, items), 0);
    CHECK_EQ(g->wheel_ready(ram, fight), 1);
    /* the snowmobile */
    static const char *const gas[] = {"W", "Mouse1", "R"}, *const brake[] = {"S", "Mouse2", "F", "Mouse3"};
    for (int i = 0; i < 3; i++) {
        kbm_pad p = P(ride, gas[i], 0.f);
        CHECK(p.rt == 255 && !p.lt && !p.stick && !p.buttons);
    }
    for (int i = 0; i < 4; i++) {
        kbm_pad p = P(ride, brake[i], 0.f);
        CHECK(p.lt == 255 && !p.rt && !p.stick && !p.buttons);
    }
    CHECK_NEAR(P(ride, "A+W", 0.f).sx, -1.f, 1e-6);
    CHECK_EQ(P(ride, "E", 0.f).buttons, T_A);
    CHECK_EQ(P(ride, "Esc", 0.f).buttons, T_START);
#undef AT
#undef P
    free(ram);

    /* the ini: the old defaults move, the player's own stay */
    const char *ini = "test_kbm_d2.ini";
    const char *old = "preset = custom\nkey_layout = 2\nkey_context = Mouse1\n";
    char t[512];
    load_text(ini, "");                                                    /* none: the new defaults */
    for (int a = 0; a < KA_COUNT; a++) CHECK_EQ(g_hostopt.kb[a], kd[a]);
    snprintf(t, sizeof t, "%skey_recentre = R, Mouse3\nkey_first_person = Mouse2, V\n", old);
    load_text(ini, t);
    for (int a = 0; a < KA_COUNT; a++) CHECK_EQ(g_hostopt.kb[a], kd[a]);
    CHECK_EQ(g_hostopt.key_layout, 3);
    CHECK(hostopt_take_keys_notice() == NULL);                             /* nothing on screen */
    load_text(ini, old);                                                   /* lines missing: the old defaults */
    CHECK_EQ(g_hostopt.kb[KA_FIRST], kd[KA_FIRST]);
    snprintf(t, sizeof t, "%skey_attack = J\nkey_recentre = R, Mouse3\nkey_first_person = Mouse2, V\n", old);
    load_text(ini, t);                                                     /* another action of the player's own */
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 'J');
    CHECK_EQ(g_hostopt.kb[KA_RECENTRE], kd[KA_RECENTRE]);
    snprintf(t, sizeof t, "%skey_attack = F\nkey_recentre = R, Mouse3\nkey_first_person = Mouse2, V\n", old);
    load_text(ini, t);                                                     /* F is the player's X: it stays there */
    CHECK_EQ(g_hostopt.kb[KA_ATTACK], 'F');
    CHECK_EQ(g_hostopt.kb[KA_RECENTRE], KBM_VK_MBUTTON);
    CHECK_EQ(g_hostopt.kb[KA_FIRST], kd[KA_FIRST]);
    snprintf(t, sizeof t, "%skey_recentre = C\nkey_first_person = Mouse2, V\n", old);
    load_text(ini, t);                                                     /* L changed: both as they were */
    CHECK_EQ(g_hostopt.kb[KA_RECENTRE], 'C');
    CHECK_EQ(g_hostopt.kb[KA_FIRST], KBM_PACK2(KBM_VK_RBUTTON, 'V'));
    CHECK_EQ(hostopt_save(), 0);                                           /* saved with the new number */
    hostopt_reload();
    CHECK_EQ(g_hostopt.kb[KA_RECENTRE], 'C');
    /* the old layout bound back on purpose: kept */
    load_text(ini, "preset = custom\nkey_layout = 3\nkey_context = Mouse1\nkey_recentre = R, Mouse3\nkey_first_person = Mouse2, V\n");
    CHECK_EQ(g_hostopt.kb[KA_RECENTRE], KBM_PACK2('R', KBM_VK_MBUTTON));
    CHECK_EQ(g_hostopt.kb[KA_FIRST], KBM_PACK2(KBM_VK_RBUTTON, 'V'));
    /* STILLBLEED: the same file keeps its bindings and number */
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    snprintf(t, sizeof t, "%skey_recentre = R, Mouse3\nkey_first_person = Mouse2, V\n", old);
    load_text(ini, t);
    for (int a = 0; a < KA_COUNT; a++) CHECK_EQ(g_hostopt.kb[a], kbm_default_bind[a]);
    CHECK_EQ(g_hostopt.key_layout, KBM_LAYOUT_SPACE);
    remove(ini);
    g_sh4rt_game = game;
    env("ILLBLEED_INI", "none");
    hostopt_reload();
}

int main(void) {
    test_title_start();
    test_names();
    test_auto_capture();
    test_bindings();
    test_ini();
    test_map();
    test_context();
    test_migrate_space();
    test_layout();
    test_d2_keys();
    test_capture();
    test_key_gate();
    test_pause_mouse();
    test_mouse();
    test_script();
    printf("test_kbm: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
