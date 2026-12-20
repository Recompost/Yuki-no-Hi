/* The running game's descriptor (gamedesc.h): D2's for D2, Illbleed's for
 * Illbleed, and a neutral one for an unknown boot file (the hardware probe
 * discs).  This file and game.c are the only shared files that compare game
 * ids (docs/RUNTIME_SPLIT.md; tools/check_game_split.py). */
#include "gamedesc.h"
#include "bugreport.h"   /* STILLBLEED_GITHUB_REPO */
#include "discdata.h"    /* DISCDATA_NAME */
#include "game.h"
#include "savestate.h"

const game_desc_ops *game_ops(void) {
    switch (g_sh4rt_game) {
    case SH4RT_GAME_D2: return &game_ops_d2;
    case SH4RT_GAME_ILLBLEED: return &game_ops_illbleed;
    default: return &game_ops_other;
    }
}
/* the menus' wordmark, toggles and assists: an unknown game keeps Illbleed's,
 * as before the split (the unit tests run as Illbleed; no screen of the probe
 * harness shows them) */
static const game_desc_ops *menu_ops(void) { return g_sh4rt_game == SH4RT_GAME_D2 ? &game_ops_d2 : &game_ops_illbleed; }

const game_desc *game_desc_get(void) { return menu_ops()->desc; }
const game_text *game_text_get(void) { return game_ops()->text; }
/* the release's names: a game's own, else STILLBLEED's as released (N12) */
static const char *name_or(const char *v, const char *def) { return v && *v ? v : def; }
const char *game_stub_exe(void) { return name_or(game_text_get()->stub_exe, "STILLBLEED.exe"); }
const char *game_setup_exe(void) { return name_or(game_text_get()->setup_exe, "stillbleed-setup.exe"); }
const char *game_data_name(void) { return name_or(game_text_get()->data_name, DISCDATA_NAME); }
const char *game_product(void) { return name_or(game_text_get()->product, "STILLBLEED"); }
const char *game_zip_prefix(void) { return name_or(game_text_get()->zip_prefix, "STILLBLEED"); }
const char *game_zip_dir(void) { return name_or(game_text_get()->zip_dir, "STILLBLEED"); }
const char *game_ini_name(void) { return name_or(game_text_get()->ini_name, GAME_FIRST_INI); }
const char *game_pipelines_name(void) { return name_or(game_text_get()->pipelines_name, GAME_FIRST_PIPELINES); }
const char *game_state_ext(void) { return name_or(game_text_get()->state_ext, GAME_FIRST_STATE_EXT); }
const char *game_local_dir(void) { return name_or(game_text_get()->local_dir, GAME_FIRST_LOCAL_DIR); }
const char *game_update_repo(void) {
    const char *r = game_text_get()->update_repo;
    return r ? r : STILLBLEED_GITHUB_REPO;
}
const int *game_kbm_defaults(void) { return game_ops()->kbm ? game_ops()->kbm->defaults : kbm_default_bind; }
const char *game_kbm_label(int action) { return (game_ops()->kbm ? game_ops()->kbm->labels : kbm_action_labels)[action]; }
int game_kbm_layout_version(void) { return game_ops()->kbm ? game_ops()->kbm->layout_version : KBM_LAYOUT_SPACE; }
void game_area_name(sh4_ctx *c, char *out, size_t cap) { menu_ops()->area_name(c, out, cap); }
int game_quick_toggles(const game_toggle **out) { return menu_ops()->quick_toggles(out); }
int game_esc_for_game(void) { return menu_ops()->esc_for_game ? menu_ops()->esc_for_game() : 0; }
int game_pad_lb_game(void) { return game_ops()->pad_lb_game ? game_ops()->pad_lb_game() : 0; }
int game_pad_shoulder(int xb) { return game_ops()->pad_shoulder ? game_ops()->pad_shoulder(xb) : -1; }
int game_assists(const game_assist **out) {
    *out = NULL;
    return menu_ops()->assists ? menu_ops()->assists(out) : 0;
}
int game_assists_on(void) {
    const game_assist *a;
    int n = game_assists(&a), on = 0;
    for (int i = 0; i < n; i++) on += *a[i].value != 0;
    return on;
}

/* the swap's fields are in every game's GDROM section (SS_LAYOUT 3), so the
 * state layout does not depend on the game */
void d2_swap_state_io(ss_io *io);   /* d2_game.c */
void game_disc_swap_state_io(struct ss_io *io) { d2_swap_state_io(io); }

/* ---- an unknown game: the console's hardware model, no game features ---- */
static const game_text k_other_text = {
    "other",
    "dc-runtime",   /* the build's name for a boot file it does not know (reports, the window) */
    NULL,
    "game's",
    "Quit?",
    "A PC recompilation of a Dreamcast game",
    "An unofficial fan project, provided as is, without warranty of any kind. Use it at your own risk.",
    {"As on the Dreamcast.", "Widescreen, sharp HUD, fast loading, save states (F5 / F9).", NULL},
    {"As on the Dreamcast.", "Widescreen fullscreen, sharp HUD, fast loading, save states (F5 / F9)."},
    "Calibrate once for your screen. Above 1.00 brightens the dark parts of the picture, below darkens them; white "
    "and black stay as they are. 1.00 shows the game's picture unchanged.",
    "Where the game's mix goes over full scale, the Dreamcast clips it hard. The limiter turns those peaks down "
    "smoothly instead (1.4 ms ahead).",
    "How a quick save or load says it worked. Icon: the game's own memory card save icon shows for a moment at the "
    "top of the picture, with an orange frame when saved and a purple frame when loaded. Text: a short message "
    "there instead (Quick saved 17:06:22). Off: nothing.",
    NULL,
    "",
    "",
    NULL,
    1,
    1,
    .update_repo = "",   /* never updated from inside */
};
static void other_area_name(sh4_ctx *c, char *out, size_t cap) {
    (void)c;
    if (cap) out[0] = 0;
}
static int other_toggles(const game_toggle **out) {
    *out = NULL;
    return 0;
}
extern const char stillbleed_version[];
static const game_desc k_other_desc = {"", "", 0xECEAE6u, 0xECEAE6u, stillbleed_version, 0u, 0u};
/* the console's model (probe discs 2-9), the TA independent of the aspect,
 * KYONB as the registers say; no hooks */
const game_desc_ops game_ops_other = {
    .desc = &k_other_desc,
    .area_name = other_area_name,
    .quick_toggles = other_toggles,
    .text = &k_other_text,
    .hw = {.released_model = 0, .ta_follows_aspect = 0, .aica_oneshot_clears_kyonb = 0, .aica_released_model = 0},
};
