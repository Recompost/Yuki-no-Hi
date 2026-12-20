/* oldnames.c: settings and quick saves with the runtime's first names, for a
 * game with names of its own: copied once, the old files unchanged, nothing
 * written over; the game that has the first names does nothing. */
#include "game.h"
#include "gamedesc.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static char D[MAX_PATH + 40];
static void put(const char *n, const char *s) {
    char p[MAX_PATH * 2];
    snprintf(p, sizeof p, "%s\\%s", D, n);
    FILE *f = fopen(p, "wb");
    if (f) { fputs(s, f); fclose(f); }
}
static int is(const char *n, const char *want) {   /* want NULL: not there */
    char p[MAX_PATH * 2], b[64] = "";
    snprintf(p, sizeof p, "%s\\%s", D, n);
    FILE *f = fopen(p, "rb");
    if (!f) return want == NULL;
    size_t k = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[k] = 0;
    return want && !strcmp(b, want);
}
static void del(const char *n) {
    char p[MAX_PATH * 2];
    snprintf(p, sizeof p, "%s\\%s", D, n);
    DeleteFileA(p);
}

int main(void) {
    char t[MAX_PATH], nw[8][96];
    GetTempPathA(sizeof t, t);
    snprintf(D, sizeof D, "%sdc-oldnames-%lu", t, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(D, NULL);
    static const char *const old[] = {"quicksave.ilbstate", "quicksave.1.ilbstate", "quicksave.ilbstate.thumb", "slot2.ilbstate"};
    for (int i = 0; i < 4; i++) put(old[i], old[i]);
    put("quicksave.ilbstate.tmp", "half");

    g_sh4rt_game = SH4RT_GAME_ILLBLEED;   /* the first names are its own */
    CHECK(oldname_states(D) == 0);
    CHECK(is("old-quick-saves.txt", NULL));

    g_sh4rt_game = SH4RT_GAME_D2;
    const char *x = game_state_ext();
    CHECK(strcmp(x, GAME_FIRST_STATE_EXT) != 0);
    snprintf(nw[0], sizeof nw[0], "quicksave%s", x);
    snprintf(nw[1], sizeof nw[1], "quicksave.1%s", x);
    snprintf(nw[2], sizeof nw[2], "quicksave%s.thumb", x);
    snprintf(nw[3], sizeof nw[3], "slot2%s", x);
    snprintf(nw[4], sizeof nw[4], "quicksave%s.tmp", x);
    put(nw[1], "mine");   /* already there: kept */
    CHECK(oldname_states(D) == 3);
    for (int i = 0; i < 4; i++) {
        CHECK(is(old[i], old[i]));   /* the old ones stay as they were */
        CHECK(is(nw[i], i == 1 ? "mine" : old[i]));
    }
    CHECK(is(nw[4], NULL));
    CHECK(!is("old-quick-saves.txt", NULL));
    /* once: a new name that went later does not bring the old save back */
    del(nw[0]);
    CHECK(oldname_states(D) == 0 && is(nw[0], NULL));

    /* one file */
    char a[MAX_PATH * 2], b[MAX_PATH * 2];
    snprintf(a, sizeof a, "%s\\new.ini", D);
    snprintf(b, sizeof b, "%s\\" GAME_FIRST_INI, D);
    CHECK(oldname_copy(a, b) == 0 && is("new.ini", NULL));   /* none to copy */
    put(GAME_FIRST_INI, "volume = 40");
    CHECK(oldname_copy(a, b) == 1 && is("new.ini", "volume = 40") && is(GAME_FIRST_INI, "volume = 40"));
    put(GAME_FIRST_INI, "volume = 50");
    CHECK(oldname_copy(a, b) == 0 && is("new.ini", "volume = 40"));   /* never over a file */
    CHECK(is("new.ini.copying", NULL));

    for (int i = 0; i < 4; i++) { del(old[i]); del(nw[i]); }
    del("quicksave.ilbstate.tmp"); del("old-quick-saves.txt"); del("new.ini"); del(GAME_FIRST_INI);
    RemoveDirectoryA(D);
    printf("test_oldnames: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
