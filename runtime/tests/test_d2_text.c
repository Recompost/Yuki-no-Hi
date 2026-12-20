/* D2's texts on the shared screens (game_d2.c k_d2_text, gamedesc.h
 * game_text): the brightness calibration screen and Settings' brightness line
 * in plain modern wording (no CRT televisions, no game name), and STILLBLEED's
 * built-in texts left to Illbleed (its fields NULL). */
#include "gamedesc.h"
#include "game.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void) {
    g_sh4rt_game = SH4RT_GAME_D2;
    const game_text *t = game_text_get();
    CHECK(t->calibrate_screen && strstr(t->calibrate_screen, "barely visible"));
    CHECK(t->calibrate_screen && !strstr(t->calibrate_screen, "CRT") && !strstr(t->calibrate_screen, "D2") &&
          !strstr(t->calibrate_screen, "Illbleed"));
    CHECK(t->calibrate_desc && !strstr(t->calibrate_desc, "CRT"));
    CHECK(t->assists_notice && !strcmp(t->assists_notice, "These options alter the game's original gameplay and balance."));
    CHECK(!strcmp(game_zip_prefix(), t->zip_prefix) && !strcmp(game_zip_dir(), t->zip_dir));
    CHECK(strcmp(game_zip_prefix(), "STILLBLEED") && strcmp(game_zip_dir(), "STILLBLEED"));
    /* its own file names, and the first ones for the game that had them */
    CHECK(strcmp(game_ini_name(), GAME_FIRST_INI) && strcmp(game_pipelines_name(), GAME_FIRST_PIPELINES));
    CHECK(game_state_ext()[0] == '.' && strcmp(game_state_ext(), GAME_FIRST_STATE_EXT));
    CHECK(strcmp(game_local_dir(), GAME_FIRST_LOCAL_DIR));
    CHECK(!strcmp(game_update_repo(), t->issue_repo));
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    CHECK(!strcmp(game_ini_name(), "illbleed.ini") && !strcmp(game_pipelines_name(), "illbleed_pipelines.bin"));
    CHECK(!strcmp(game_state_ext(), ".ilbstate") && !strcmp(game_local_dir(), "illbleed-recomp"));
    CHECK(!strcmp(game_zip_prefix(), "STILLBLEED") && !strcmp(game_zip_dir(), "STILLBLEED"));
    CHECK(game_text_get()->calibrate_screen == NULL);
    CHECK(game_text_get()->assists_notice == NULL);
    printf("test_d2_text: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
