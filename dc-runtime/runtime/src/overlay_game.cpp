/* The running game's own Settings rows (overlay_internal.h ov_game_rows),
 * found by the descriptor's id (gamedesc.h game_text.id).  Adding a game:
 * an overlay_<game>.cpp with its rows and one line here (docs/
 * RUNTIME_SPLIT.md). */
#include "overlay_internal.h"
#include "gamedesc.h"

#include <string.h>

static const ov_game_rows *const k_game_rows[] = {&ov_rows_illbleed, &ov_rows_d2};
static const ov_game_rows k_no_rows = {"", nullptr, nullptr, nullptr, nullptr, nullptr, false, false, false};

const ov_game_rows *ov_game_rows_get() {
    const char *id = game_text_get()->id;
    for (const ov_game_rows *r : k_game_rows)
        if (!strcmp(r->id, id)) return r;
    return &k_no_rows;
}
