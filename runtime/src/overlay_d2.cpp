/* D2's own Settings rows (overlay_internal.h ov_game_rows; docs/
 * RUNTIME_SPLIT.md): the movement, first-person and camera rows d2_game.c
 * acts on, the movies and items rows, the cutscene zoom (d2_wide.c) and the
 * integer scaling (pvr_vk.c).  Moved from overlay.cpp unchanged. */
#include "overlay_internal.h"
#include "hostopt.h"

/* the camera and first-person rows (d2_game.c) */
static void d2ov_controls() {
    hostopt *o = &g_hostopt;
    ov_section("MOVEMENT");
    static const char *const mv_modes[] = {"Tank", "Modern"};
    if (ov_opt_choice("Movement", &o->d2_movement, mv_modes, 2, "movement",
                  "Modern: on foot outdoors, Laura walks the way you push the left stick, seen from the camera (push up to "
                  "walk away from the camera); a light push walks, full tilt runs. Tank: the game's controls (left / right "
                  "turn, up walks forward, down steps back).",
                  "Fights, first person, cutscenes and rooms with fixed views keep the game's controls. The D-pad stays tank. "
                  "Modern: the stick held straight back from her and B is the game's quick turn round."))
        ov_changed();   /* the ini written, the preset header updated (code review D-2: none of these five did) */
    ImGui::BeginDisabled(!o->d2_movement);
    ov_opt_slider("Modern dead zone", &o->d2_move_deadzone, 0, 40, 1, 1, "%.0f%%", "none", "movement_deadzone",
                  "How far the left stick must move (measured round the centre) before Laura walks with Modern movement. "
                  "Just past it she walks; full tilt runs.",
                  "Raise it if she creeps when the stick is let go.");
    ImGui::EndDisabled();
    /* two right-stick options, one per view: the third-person camera
     * (freecam) and the first-person look (cam1p_freelook); the stick's
     * speed, dead zone and curve are shared and have a section of their own */
    ov_section("FIRST PERSON");
    static const char *const fp_modes[] = {"Hold", "Toggle"};
    if (ov_opt_choice("First-person view", &o->first_person_toggle, fp_modes, 2, "first_person_toggle",
                  "Hold: hold Y (or RB) to look around, as on the Dreamcast. Toggle: press it once to look, again to stop. "
                  "In the cabin and outdoors alike.",
                  "The look ends by itself in a cutscene, a fight, a menu or a conversation."))
        ov_changed();
    ov_opt_toggle("First-person look (right stick)", &o->cam1p_freelook, "cam1p_freelook",
                  "In the first-person view (Y) and the camera's viewfinder (taking photos), the right stick looks around, "
                  "smoothly and as far as the game allows (30 degrees each way; the viewfinder sometimes less); the game's "
                  "own look only knows full tilt. Clicking it in (R3) looks straight ahead again. The left stick and the "
                  "buttons work as before. In the cabin the mouse looks around by itself, without Y, and the view stays "
                  "where you leave it until you examine something, move on or press Y. Only these views: the third-person "
                  "camera is the right-stick camera, below.",
                  "Original: off, the game's look with Y and the left stick or D-pad.");
    ImGui::BeginDisabled(!o->cam1p_freelook);
    ov_opt_toggle("Invert first-person up / down", &o->look_invert_y, "look_invert_y",
                  "The first-person look and the camera's viewfinder (right stick): pushing up looks down.");
    ImGui::EndDisabled();
    ov_section("FIGHTS");
    static const char *const ca_modes[] = {"Original", "Modern"};
    if (ov_opt_choice("Combat aiming (pad)", &o->combat_aim, ca_modes, 2, "combat_aiming",
                  "Modern: in a fight the left stick moves the sight, slowly for a light push and faster the further you "
                  "push, and the sight stays where you leave it. After a turn to another target (X / B) it starts from "
                  "the centre. The handgun aims by itself, as in the game, until you push the stick; X or B lets it aim "
                  "again, at the next target.",
                  "Original: the game's aim as on the Dreamcast, the sight drawn to where the stick points and back to "
                  "the centre when you let go. The D-pad and the mouse are the same in both."))
        ov_changed();
    ImGui::BeginDisabled(!o->combat_aim);
    ov_opt_slider("Combat stick sensitivity", &o->combat_stick_sens, 25, 300, 5, 100, "%.2fx", nullptr, "combat_stick_sensitivity",
                  "How fast the left stick moves the sight with Modern combat aiming. 1.00: across the screen in about a "
                  "second at full tilt.");
    ImGui::EndDisabled();
    ov_opt_slider("Combat mouse sensitivity", &o->combat_mouse_sens, 1, 200, 5, 1, "%.0f", nullptr, "combat_mouse_sensitivity",
                  "How far the sight moves for a mouse movement in a fight. The sight goes where the mouse goes and stays "
                  "where you leave it. The camera and the first-person look keep their own Mouse sensitivity (Keyboard and "
                  "mouse, below).");
    ov_opt_toggle("Turn at the screen's edge", &o->combat_edge_turn, "combat_edge_turn",
                  "In a fight, pushing the mouse on past the left or right edge turns to the next target on that side, as "
                  "X and B do, and the sight goes back to the centre. Aiming near the edge does not turn, and nothing "
                  "happens without a target there.",
                  "The mouse only: the pad is unchanged.");
    ov_section("SHOULDER BUTTONS");
    ov_opt_toggle("LB: map", &o->lb_map, "lb_map",
                  "On foot, LB opens the map: the status screen with its map shown, as Start and the MAP shelf would. "
                  "B (or LB again) closes it and play goes on. Where the game would not open its status screen (a "
                  "cutscene, a conversation), it opens no map. Riding the snowmobile, LB is the Pad buttons' "
                  "LB (L, the brake), as on the Dreamcast. Enhanced also has RB as Y, the first-person look (Pad "
                  "buttons, below). Back + LB is still the quick load only.",
                  "Off (Original): LB is the Pad buttons' LB (L, as on the Dreamcast).");
    ov_opt_toggle("LB / RB: targets and menus", &o->bumper_steps, "bumper_steps",
                  "In a fight, LB turns to the next target on the left and RB to the next on the right, as X and B do. With "
                  "the items or weapons open, they go to the previous and the next one, as the D-pad does. Everywhere "
                  "else they are what they were. A button held as this changes does nothing until you let go.",
                  "Off (Original): the Pad buttons' LB and RB everywhere, as on the Dreamcast.");
    ov_section("THIRD-PERSON CAMERA");
    ov_opt_toggle("Right-stick camera (third person)", &o->freecam, "freecam",
                  "On foot, outdoors and in rooms you walk freely (the crashed plane), the right stick swings the camera "
                  "round Laura and up and down; with the stick clicked in, up / down moves it nearer / farther. Clicking the "
                  "stick in (R3) gives the game its camera back; holding it in for half a second turns this camera off or "
                  "on until you do it again. Rooms with fixed views, cutscenes and the first-person view keep the game's "
                  "camera.",
                  "Original: off, the game's own camera as on the Dreamcast.");
    ImGui::BeginDisabled(!o->freecam);
    static const char *const modes[] = {"Ease back", "Keep the angle"};
    if (ov_opt_choice("When you let go", &o->freecam_mode, modes, 2, "freecam_mode",
                  "Ease back behind the player when the stick is let go, or keep the angle you set until R3."))
        ov_changed();
    static const char *const outdoor[] = {"Game's angles", "Follow"};
    if (ov_opt_choice("Outdoor camera", &o->outdoor_camera, outdoor, 2, "outdoor_camera",
                  "Follow: on foot outdoors the camera stays behind Laura and the right stick keeps working, where the "
                  "game would cut to a set view of the area (round the crashed plane, for one). Cutscenes, events "
                  "and rooms with fixed views (inside the plane, the cabin) keep the game's own camera, and so does "
                  "the right-stick camera turned off (R3 held).",
                  "Game's angles: the set views as on the Dreamcast (the Original preset)."))
        ov_changed();
    ov_opt_toggle("Invert camera left / right", &o->cam3p_invert_x, "cam3p_invert_x",
                  "The right-stick camera: pushing right swings it the other way.");
    ov_opt_toggle("Invert camera up / down", &o->cam3p_invert_y, "cam3p_invert_y",
                  "The right-stick camera: pushing up looks down.");
    ImGui::EndDisabled();
    ov_section("RIGHT STICK");
    ImGui::BeginDisabled(!o->freecam && !o->cam1p_freelook);
    ov_opt_slider("Right-stick speed", &o->stick_cam_sens, 25, 300, 5, 100, "%.2fx", nullptr, "stick_camera_sensitivity",
                  "How fast the right stick turns the right-stick camera and the first-person look (1.00: the game's own "
                  "top speed in first person).");
    ov_opt_slider("Dead zone", &o->look_deadzone, 0, 50, 1, 1, "%.0f%%", "none", "look_deadzone",
                  "How far the right stick must move before the view turns (measured round the centre), for both.");
    ov_opt_slider("Response curve", &o->look_curve, 100, 300, 10, 100, "%.2f", nullptr, "look_curve",
                  "1.00: the turn grows evenly with the stick. Higher: finer near the centre, full speed only at full tilt.");
    ImGui::EndDisabled();
}

/* the movies, cutscenes and items (d2_game.c) */
static void d2ov_gameplay() {
    hostopt *o = &g_hostopt;
    ov_section("MOVIES");
    ov_opt_toggle("Skip movies", &o->movie_skip, "movie_skip",
                  "During a movie, hold Start for a second (or press Esc or Enter) to skip it. A short Start press "
                  "still pauses the movie.",
                  "Off (Original): Start only pauses, as on the Dreamcast.");
    ov_opt_toggle("Fast-forward cutscenes", &o->cutscene_ff, "cutscene_fast_forward",
                  "During a cutscene played by the game itself or a sound flashback, hold Start briefly or press R3 "
                  "(the right stick; or Esc or Enter): it runs at top speed, silent, until you have control again or "
                  "press Start. Its sound, and the scene's timing that follows the sound, run twice as fast, so it "
                  "is over sooner. The game still plays every moment of it, in order, so nothing is missed and the "
                  "story is the same when you have control again. A short Start press still pauses.",
                  "Off (Original): Start only pauses, as on the Dreamcast.");
    ov_section("FRAME RATE");
    ov_opt_toggle("Smooth out the original's slowdowns", &o->smooth_slowdowns, "smooth_slowdowns",
                  "In a few busy places the Dreamcast itself could not finish a frame in time and the game dropped "
                  "from 30 to about 20 frames a second. Here a frame that is about to be late gets the rest of its "
                  "work done faster, so it keeps 30. Everything else runs at the Dreamcast's own speed.",
                  "Original: off, the slowdowns as on the Dreamcast.");
    ov_section("ITEMS");
    ov_opt_toggle("Map item opens the map", &o->map_item_opens_map, "map_item_opens_map",
                  "Using the MAP from the quick item list (L) opens the status screen with its map shown, as Start "
                  "and the MAP shelf would. B closes the map, B again goes back to play.",
                  "Original: off, the MAP cannot be used from the list (a buzz), as on the Dreamcast.");
}

/* d2_wide.c: the cutscene zoom */
static void d2ov_display_after_aspect() {
    hostopt *o = &g_hostopt;
    static const char *const cz[] = {"As rendered", "Zoom to fill"};
    if (ov_opt_choice("Cutscenes", &o->cutscene_zoom, cz, 2, "cutscene_zoom",
                      "The game draws its cutscenes with black bars above and below. In widescreen, Zoom to fill "
                      "enlarges the original framing to fill the screen's height (a sliver of each side is cut at 16:9); As "
                      "rendered shows them as in play, wider at the sides, with the bars.",
                      "No effect at 4:3. The videos always keep their own shape."))
        ov_changed();
}

/* pvr_vk.c integer_on */
static void d2ov_display_after_hud() {
    hostopt *o = &g_hostopt;
    ov_opt_toggle("Integer scaling", &o->integer_scale, "integer_scale",
                  "Adds a black border all round the picture: it is shown at a whole multiple of 640x480 (on a "
                  "1080p screen 1280x960), so every Dreamcast pixel is an exact square, the crispest 2D, but the "
                  "picture no longer fills the screen's height.",
                  "Off: the picture fills the screen's height. Internal resolution Auto renders at that multiple.");
}

static void d2ov_help_keys() {
    ov_help_key("A / D", "In a fight: turn to the next target on the left or right (the X and B prompts). The arrow keys aim.");
    ov_help_key("Mouse wheel", "In a fight: up turns to the next target on the left, down to the next on the right. With the "
                               "items or weapons open: the previous or next one.");
    ov_help_key("Right click", "Opens the weapons, and closes the items or weapons when they are open. On the snowmobile: "
                               "the brake (left click: the throttle).");
    ov_help_key("Left stick back + B", "With Modern movement, on foot outdoors: the stick held straight back from Laura and "
                                       "B is the game's own quick turn round. The stick alone always steers.");
}

/* the snow footsteps (d2_game.c step_sound), under Rumble strength */
static void d2ov_rumble() {
    hostopt *o = &g_hostopt;
    ImGui::BeginDisabled(o->rumble <= 0);
    ov_opt_toggle("Footsteps in the snow", &o->d2_snow_steps, "snow_steps",
                  "A light pulse on the pad for each of Laura's footsteps in the snow, keyed to the game's own snow "
                  "footstep sound: a soft, longer one walking, a firmer, shorter one running. No pulse on other ground "
                  "(inside the plane, the cabin), and the game's own rumble always comes first.",
                  "On by default; Original: off. Rumble strength scales it too.");
    ImGui::EndDisabled();
}

const ov_game_rows ov_rows_d2 = {
    "d2", d2ov_display_after_aspect, d2ov_display_after_hud, d2ov_controls, d2ov_gameplay, d2ov_help_keys,
    true,   /* the help for the selected row at the bottom, always */
    true,    /* integer scaling (pvr_vk.c) */
    false,   /* Console dither */
    d2ov_rumble,
    true,    /* its own freecam_mode row ("When you let go"): not the shared advanced one */
};
