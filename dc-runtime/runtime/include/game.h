/* Which game the runtime is running (game.c).
 *
 * The runtime was written for Illbleed, and some of it reads or changes
 * Illbleed's own variables at fixed addresses: the assists (free camera,
 * cheats, trap rumble, the map zoom, the Items heading jump, the minigame
 * D-pad, Settings' Title screen), widescreen's Ninja screen patch and the
 * stage cull, the rumble resume after a state load.  In any other game
 * those addresses hold something else, so each of those features asks
 * sh4rt_game_is_illbleed() first and does nothing otherwise.
 *
 * main.c identifies the boot file once, after loading it.  Unit tests never
 * call main.c and keep the default, Illbleed. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SH4RT_GAME_OTHER = 0,      /* unknown boot file: no game-specific feature */
    SH4RT_GAME_ILLBLEED = 1,   /* Illbleed (USA), 1,390,308-byte 1ST_READ.BIN */
    SH4RT_GAME_D2 = 2,         /* D2 (USA), 2,887,012-byte 1ST_READ.BIN */
} sh4rt_game_id;

#ifdef __cplusplus
extern "C" {
#endif

extern sh4rt_game_id g_sh4rt_game;

/* identify the game from the loaded boot file (its bytes at 0x8C010000);
 * $ILLBLEED_GAME=illbleed|d2|other overrides */
void sh4rt_game_identify(const uint8_t *boot, size_t size);
const char *sh4rt_game_name(void);
static inline int sh4rt_game_is_illbleed(void) { return g_sh4rt_game == SH4RT_GAME_ILLBLEED; }

#ifdef __cplusplus
}
#endif
