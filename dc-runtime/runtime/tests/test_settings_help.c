/* Settings help text (overlay.cpp): every row of D2's Settings screen has a
 * description, the panel the screen shows for the selected row, saying what
 * the option does (and any side effect).  The rows are listed by
 * overlay_settings_rows, which builds each Settings page off screen with the
 * advanced options shown and every conditional row drawn (Vulkan rows,
 * exclusive fullscreen's resolution and refresh rate).  Also: Illbleed-only
 * rows are not on D2's screen, D2's assist is not on Illbleed's, and Illbleed's
 * row list is the one it had (its screen is unchanged by D2's rows). */
#include "game.h"
#include "hostopt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int overlay_settings_rows(int game, void (*cb)(void *u, const char *page, const char *label, const char *desc),
                          void *u);

static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_EQ_PRESET(p, key, want) do { \
    int got_ = hostopt_preset_value(p, key); \
    if (got_ != (want)) fprintf(stderr, "  preset %d: %s = %d, want %d\n", (int)(p), key, got_, (int)(want)); \
    CHECK(got_ == (want)); \
} while (0)

#define MAXROWS 256
typedef struct {
    int n;
    char page[MAXROWS][16];
    char label[MAXROWS][96];
    char desc[MAXROWS][1024];
} rows;

static void collect(void *u, const char *page, const char *label, const char *desc) {
    rows *r = (rows *)u;
    if (r->n >= MAXROWS) return;
    snprintf(r->page[r->n], sizeof r->page[0], "%s", page);
    snprintf(r->label[r->n], sizeof r->label[0], "%s", label);
    char *h = strstr(r->label[r->n], "##");   /* ImGui's id suffix */
    if (h) *h = 0;
    snprintf(r->desc[r->n], sizeof r->desc[0], "%s", desc ? desc : "");
    r->n++;
}

static int find(const rows *r, const char *label) {
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->label[i], label)) return i;
    return -1;
}

static int has_word(const char *s, const char *w) { return strstr(s, w) != NULL; }

int main(void) {
    static rows d2, ill;
    hostopt_init();
    int n = overlay_settings_rows(SH4RT_GAME_D2, collect, &d2);
    CHECK(n == d2.n);
    CHECK(d2.n >= 40);
    for (int i = 0; i < d2.n; i++) {
        size_t len = strlen(d2.desc[i]);
        /* a sentence that says something: at least ten characters, ends in a full stop */
        int ok = len >= 10 && (d2.desc[i][len - 1] == '.' || d2.desc[i][len - 1] == ')');
        if (!ok) fprintf(stderr, "  D2 %s: \"%s\" has no description (\"%s\")\n", d2.page[i], d2.label[i], d2.desc[i]);
        CHECK(ok);
        /* nothing about the other game */
        int other = has_word(d2.desc[i], "Illbleed") || has_word(d2.desc[i], "Horror Monitor");
        if (other) fprintf(stderr, "  D2 %s: \"%s\" describes Illbleed: %s\n", d2.page[i], d2.label[i], d2.desc[i]);
        CHECK(!other);
    }
    /* the option the owner switched on without knowing: its side effect is said */
    int is = find(&d2, "Integer scaling");
    CHECK(is >= 0);
    if (is >= 0) CHECK(has_word(d2.desc[is], "black border"));
    /* D2's assist, its movement and map-item rows, and no Illbleed-only row */
    CHECK(find(&d2, "No random encounters") >= 0);
    static const char *const d2_only[] = {"No random encounters", "Movement", "Modern dead zone",
                                          "Map item opens the map",
                                          "Sound while fast-forwarding"};   /* game_desc_ops cutscene_ff */
    for (size_t k = 0; k < sizeof d2_only / sizeof d2_only[0]; k++) {
        int at = find(&d2, d2_only[k]);
        if (at < 0) fprintf(stderr, "  D2 has no \"%s\" row\n", d2_only[k]);
        CHECK(at >= 0);
    }
    int mv = find(&d2, "Movement");
    if (mv >= 0) CHECK(has_word(d2.desc[mv], "Modern") && has_word(d2.desc[mv], "Tank"));
    /* the two right-stick options: named for their view, each saying which it
     * is not, both off in Original and on in Enhanced */
    int fl = find(&d2, "First-person look (right stick)"), fc = find(&d2, "Right-stick camera (third person)");
    if (fl < 0 || fc < 0) fprintf(stderr, "  D2's right-stick rows are not \"First-person look (right stick)\" and "
                                          "\"Right-stick camera (third person)\"\n");
    CHECK(fl >= 0 && fc >= 0);
    CHECK(find(&d2, "Right stick looks") < 0 && find(&d2, "Right-stick camera") < 0);
    if (fl >= 0) CHECK(has_word(d2.desc[fl], "first-person view") && has_word(d2.desc[fl], "third-person camera"));
    if (fc >= 0) CHECK(has_word(d2.desc[fc], "first-person view") && has_word(d2.desc[fc], "half a second"));
    CHECK_EQ_PRESET(PRESET_ORIGINAL, "freecam", 0);
    CHECK_EQ_PRESET(PRESET_ORIGINAL, "cam1p_freelook", 0);
    CHECK_EQ_PRESET(PRESET_ENHANCED, "freecam", 1);
    CHECK_EQ_PRESET(PRESET_ENHANCED, "cam1p_freelook", 1);
    int md = find(&d2, "Modern dead zone");
    /* Modern turning (Normal, Fast, Quick) is gone since 0.6.1: she turns at the game's own speed */
    CHECK(find(&d2, "Modern turning") < 0);
    /* the right-stick camera's "let go" choice once: D2's own row, not also the
     * shared advanced "When the follow resumes" (shown here: advanced options on);
     * STILLBLEED keeps that one */
    CHECK(find(&d2, "When you let go") >= 0);
    CHECK(find(&d2, "When the follow resumes") < 0);
    {   /* D2-only preset values: read while the game is D2 */
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        CHECK_EQ_PRESET(PRESET_ENHANCED, "movement", 1);
        CHECK_EQ_PRESET(PRESET_ORIGINAL, "movement", 0);   /* Original: the console's tank controls */
        g_sh4rt_game = game;
    }
    if (md >= 0) CHECK(has_word(d2.desc[md], "left stick"));
    int mi = find(&d2, "Map item opens the map");
    if (mi >= 0) CHECK(has_word(d2.desc[mi], "MAP"));
    /* D2's own Invincibility and One-hit kills (its assists table, game_d2.c):
     * the same ini keys as Illbleed's, with D2's words (Laura, creatures) */
    int dinv = find(&d2, "Invincibility"), dohk = find(&d2, "One-hit kills");
    CHECK(dinv >= 0 && dohk >= 0);
    if (dinv >= 0) CHECK(has_word(d2.desc[dinv], "Laura"));
    if (dohk >= 0) CHECK(has_word(d2.desc[dohk], "creature"));
    static const char *const ill_only[] = {"No bleeding", "Infinite adrenaline",
                                           "Pulse limit", "Pulse never above", "Free Horror Monitor use", "Max money",
                                           "Spot hints", "Hint strength"};
    for (size_t k = 0; k < sizeof ill_only / sizeof ill_only[0]; k++) {
        int at = find(&d2, ill_only[k]);
        if (at >= 0) fprintf(stderr, "  D2 shows Illbleed's \"%s\"\n", ill_only[k]);
        CHECK(at < 0);
    }
    /* Illbleed: its rows as before, without D2's */
    overlay_settings_rows(SH4RT_GAME_ILLBLEED, collect, &ill);
    CHECK(ill.n >= 40);
    for (size_t k = 0; k < sizeof ill_only / sizeof ill_only[0]; k++) CHECK(find(&ill, ill_only[k]) >= 0);
    for (size_t k = 0; k < sizeof d2_only / sizeof d2_only[0]; k++) CHECK(find(&ill, d2_only[k]) < 0);
    CHECK(find(&ill, "Integer scaling") < 0);
    CHECK(find(&ill, "When the follow resumes") >= 0);   /* the shared advanced row: STILLBLEED has no row of its own */
    for (int i = 0; i < ill.n; i++) CHECK(ill.desc[i][0] != 0);
    printf("D2: %d rows, Illbleed: %d rows\n", d2.n, ill.n);
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
