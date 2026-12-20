/* Which game is running: see game.h. */
#include "game.h"
#include "gamedesc.h"   /* game_text_get: the build's name in the log line */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

sh4rt_game_id g_sh4rt_game = SH4RT_GAME_ILLBLEED;

/* "sd Ver 1.00.08 for D2": D2's own sound library's version string */
static int has_bytes(const uint8_t *p, size_t n, const char *s) {
    size_t k = strlen(s);
    for (size_t i = 0; i + k <= n; i++)
        if (p[i] == (uint8_t)s[0] && !memcmp(p + i, s, k)) return 1;
    return 0;
}

void sh4rt_game_identify(const uint8_t *boot, size_t size) {
    const char *env = getenv("ILLBLEED_GAME");
    if (env && *env) {
        if (!strcmp(env, "illbleed")) g_sh4rt_game = SH4RT_GAME_ILLBLEED;
        else if (!strcmp(env, "d2")) g_sh4rt_game = SH4RT_GAME_D2;
        else g_sh4rt_game = SH4RT_GAME_OTHER;
    } else if (size == 1390308u) {
        g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    } else if (size == 2887012u && boot && has_bytes(boot, size, "for D2")) {
        g_sh4rt_game = SH4RT_GAME_D2;
    } else {
        g_sh4rt_game = SH4RT_GAME_OTHER;
    }
    /* with the build's version (a play-test log names the exact build) */
    extern const char stillbleed_build_info[];
    extern const char *const sh4rt_build_flavor;
    fprintf(stderr, "[game] %s - %s %s (build: %s)\n", sh4rt_game_name(), game_text_get()->product, stillbleed_build_info,
            sh4rt_build_flavor);
}

const char *sh4rt_game_name(void) {
    switch (g_sh4rt_game) {
    case SH4RT_GAME_ILLBLEED: return "Illbleed";
    case SH4RT_GAME_D2: return "D2";
    default: return "unknown game (no game-specific features)";
    }
}
