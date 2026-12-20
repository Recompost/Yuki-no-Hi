/* In-game overlay menu (hostopt.h) with Dear ImGui (third_party/imgui, MIT).
 *
 * Threads: the emulation thread owns the window and pumps its messages at
 * vblank (pvr_display.c), so the ImGui context lives there: overlay_wndproc
 * feeds it, overlay_vblank builds a frame when anything is visible and
 * publishes a deep copy of its draw data; the Vulkan presenter thread draws
 * the newest copy over the picture (overlay_vk.cpp), or GDI painting
 * rasterises it in software (overlay_soft.cpp).  Nothing is built or drawn
 * while the menu is closed and no message or readout is up.
 *
 * The quick menu (1.1.0; overlay_quickmenu.cpp draws it): the pad's Back
 * pressed alone (on the press; padcombo.h: Back+<anything> closes it again
 * at once, so Steam Input and Windows chords keep working) or Esc opens it
 * over the game, paused as for Settings: Resume, Quick save / load,
 * brightness, volume, camera toggles, All settings, Bug report, Controls,
 * Title screen, Quit game.  The pad's X quick saves and Y opens the Quick
 * load column from anywhere in it (button caps beside the two rows while the
 * pad is in use).  Back, B or Esc closes it (B / Esc first shut an
 * open column).  All settings and Controls open Settings; B or Esc there
 * comes back to it.
 *
 * Settings (players): F1 (over the start screen also Back); F1, Esc, Back
 * or B closes it.  At the top the mode:
 * Original / Enhanced / Custom (settings.c presets); sections Display,
 * Controls, Audio, Gameplay, Assists, Saves, Help, each option a row with
 * its description in a panel beside (or below) the list, technical options
 * behind "Show advanced options" (show_advanced).  Without an
 * illbleed.ini (first launch) it asks Original or Enhanced once.  Closing
 * Settings after an assist was switched on asks once whether to keep it
 * (the gameplay notice).  The start screen (start_screen, default on): with
 * a window, and only in a run whose guest state may depend on the player
 * (start_screen_wanted), the emulation is held at its first vblank behind
 * a title menu (Start, Settings, Controls, Quit), through the same pause as
 * the Settings screen, so the guest runs exactly as without it.  The
 * developer menu: performance readout and frame graph, renderer/audio
 * internals, save states, game state, camera internals; only in developer
 * mode (hostopt_developer: illbleed.ini developer_menu, ILLBLEED_DEVELOPER_MENU,
 * --dev, or Settings > Help > advanced > Developer mode), as the Developer tab in
 * Settings and on its own with Shift+F1.  The sections are tabs across the\r\n * top: LB/RB (Tab / Shift+Tab, a click) switch them; the D-pad /
 * left stick and A / B navigate.  While a menu is open the game sees an idle
 * pad and keyboard, and in a window the Settings screen pauses the emulation
 * (overlay_pauses, pvr_display.c; the Shift+F1 menu does not: its readouts
 * are live).  Settings are saved to illbleed.ini when the menu closes after a
 * change.
 *
 * ILLBLEED_OVERLAY_TEST=<page|all|prompt> (headless, with
 * ILLBLEED_DUMP_FRAMES): at each frame dump the menu is drawn open over the
 * picture and written as frame_N_menu_vk.bmp (Vulkan backend, offscreen) and
 * frame_N_menu_soft.bmp (software rasteriser); pages: display controls audio
 * gameplay access saves help (Settings), perf states game camera (developer), prompt
 * (the first-launch question); `all` cycles through them; calibrate (the
 * brightness calibration), start (the start screen), notice (the
 * gameplay notice, over the Assists page), quit and title (Settings' Quit
 * game and Title screen questions), quick, quickload, quickcam and
 * quickassist (the quick menu, its Quick load, Camera / movement and Assists
 * columns; the focus a row label, save=<k> / <n> a column row, saved=icon /
 * saved=text the Quick save row just after a save, note / note=<n> the
 * Assists column's note), not in `all`.  The picture under
 * the menu is as presented (the display gamma applied).
 * ILLBLEED_OVERLAY_TEST_HOVER=<label> puts the mouse over that row, so its
 * description is in the screenshot; ILLBLEED_OVERLAY_TEST_FOCUS=<label>
 * selects it as the pad would; ILLBLEED_OVERLAY_TEST_ADVANCED=1 shows the
 * advanced options; ILLBLEED_OVERLAY_TEST_PAD=1 draws the pad's hints (LB /
 * RB at the tab row's ends, A, B ...), =0 the keyboard's.
 *
 * ILLBLEED_OVERLAY_CLICKS=<vblank>:<action>;... (headless): opens a menu
 * (open=<page>), shows the first-launch question (prompt), clicks widgets
 * with the mouse and closes it at those vblanks (close; close-saved waits
 * from that vblank until the player's quick save is done: see clicks_vblank), so
 * tests take the same paths as a player; aspect=<n> picks an aspect as the
 * Display page's row does (its confirm-or-revert question included).  The
 * quick menu: quick (opens it, as Back), qm=<row label> (that row
 * activated, as A), qmload=<k> (a save in the Quick load column), qmassist=<k>
 * (an assist in the Assists column switched, as A), qmx / qmy (the pad's
 * X: quick save, Y: the Quick load column), qmright, qmback (B),
 * qmslide=<Brightness|Volume>:<0..1> (the mouse on that slider's bar),
 * qmfocus=<row label> (that row focused), key=<Enter|Space|Up|Down|Left|
 * Right|A> (a key pressed and let go over an open menu; A: the pad's),
 * keyhold=<key>,<frames> (held that long, key repeat included), close,
 * esc (Esc over the game, as the window procedure takes it), f1 / shiftf1
 * (F1 / Shift+F1, likewise).  With the quick menu up each step also logs its
 * open column (qm_test_col) and its focused rows (qm_test_row).
 */
#include "overlay_internal.h"
#include "imgui_internal.h"   /* item flags (disabled rows), the current window's clip rect */

extern "C" {
#include "hostopt.h"
#include "titlereset.h"   /* Settings' Title screen: the game's own soft reset */
#include "game.h"
#include "pvr.h"
#include "saveicon.h"
#include "sh4rt.h"
#include "display.h"
#include "bugreport.h"
}
#include "savestate.h"   /* sh4rt_ss_request, SS_QUICK_BACKUPS (its own extern "C") */
#include "padcombo.h"    /* the pad's Back shortcuts */
#include "gamedesc.h"    /* game_esc_for_game: Esc in the game's scenes */
#include "vmucards.h"    /* vmucards_session_count: the cards plugged in this run */
#include "rendersel.h"   /* the Renderer row: RENDERER_*, the reason texts */
#include "ui_sound.h"    /* menu sounds: ui_sound(UI_SND_*) */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "backends/imgui_impl_win32.h"

#include <atomic>
#include <ctype.h>
#include <float.h>
#include <math.h>
#include <mutex>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#if defined(__has_include)
#if __has_include("display.h")
#define HAVE_DISPLAY_MODES 1
extern "C" {
#include "display.h"
}
#endif
#endif

/* two menus: the player's Settings screen (F1, the pad's Back) and the
 * developer menu (developer mode only: Shift+F1, and the Developer tab in
 * Settings) */
enum { MENU_SETTINGS, MENU_DEV, MENU_COUNT };
enum { S_DISPLAY, S_CONTROLS, S_AUDIO, S_GAMEPLAY, S_ACCESS, S_SAVES, S_HELP, S_DEV, S_COUNT };
enum { D_PERF, D_STATES, D_GAME, D_CAMERA, D_COUNT };
static const char *const k_spages[S_COUNT] = {"DISPLAY", "CONTROLS", "AUDIO", "GAMEPLAY", "ASSISTS", "SAVES", "HELP", "DEVELOPER"};
static const char *const k_skeys[S_COUNT] = {"display", "controls", "audio", "gameplay", "access", "saves", "help", "developer"};
/* what a section holds: the description panel before a row is selected */
static const char *const k_sdesc[S_COUNT] = {
    "Window or fullscreen, the picture's shape and sharpness, and its brightness.",
    "The camera, movement, rumble, the pad's buttons, and the keyboard and mouse.",
    "The volume of the game's sound, and the menus' own sounds.",
    "Spot hints and loading times.",
    "Options that make the game easier. Presets never switch an assist on.",
    "The memory cards (how many, their saves, backups) and quick saves anywhere (F5 / F9).",
    "Report a problem, and the keys and buttons that work everywhere.",
    "Developer tools (developer mode)."};
/* the game's own Gameplay line (gamedesc.h game_text: D2's has no spot hints) */
static const char *sdesc(int page) {
    if (page == S_GAMEPLAY && game_text_get()->gameplay_desc) return game_text_get()->gameplay_desc;
    return k_sdesc[page];
}
static const char *const k_dpages[D_COUNT] = {"PERFORMANCE", "SAVE STATES", "GAME STATE", "CAMERA"};
static const char *const k_dkeys[D_COUNT] = {"perf", "states", "game", "camera"};
/* pages of a menu now: the Developer tab (last) only in developer mode */
static int npages(int menu) {
    if (menu == MENU_DEV) return D_COUNT;
    return hostopt_developer() ? S_COUNT : S_COUNT - 1;
}
static const char *const k_dev_how = "Developer mode is off. Turn it on in Settings > Help: Show advanced options, "
                                     "then Developer mode.";

/* a page key (tests: ILLBLEED_OVERLAY_TEST, open=<key>): menu and page; 0 if unknown */
static bool page_by_key(const char *k, int *menu, int *page) {
    for (int i = 0; i < S_COUNT; i++)
        if (!strcmp(k, k_skeys[i])) { *menu = MENU_SETTINGS; *page = i; return true; }
    for (int i = 0; i < D_COUNT; i++)
        if (!strcmp(k, k_dkeys[i])) { *menu = MENU_DEV; *page = i; return true; }
    return false;
}

static std::atomic<bool> g_ctx;    /* context + font atlas (+ Win32 backend) built */
static bool g_win32;               /* Win32 backend initialised */
static HWND g_hwnd;
static bool g_open;
static int g_menu = MENU_SETTINGS; /* which menu is open */
static bool g_prompt;              /* the first-launch question is up */
static int g_page, g_page_set = -1;
static bool g_dirty;
static sh4_ctx *g_sh4;
static int g_mode = -1;            /* 1 Vulkan presenter, 2 Direct3D 11, 0 GDI, -1 unknown */
static unsigned char *g_atlas;
static int g_atlas_w, g_atlas_h;
static uint16_t g_prev_buttons;
static char g_msg[480];   /* draw_toast wraps it; the start-up memory-card message can name several cards */
static double g_msg_until;
static double g_msg_t0;            /* when the message came (the toast's fade in) */
static bool g_test;                /* ILLBLEED_OVERLAY_TEST */
static bool g_close_req;           /* the menu's Close button was pressed this frame */
static bool g_close_back;          /* ... the footer's Close: back to the quick menu when it came from there */
static float g_scale = 1.f;        /* the window height / 960 (the calibration screen, the frame graph) */
static float g_u = 1.f;            /* the layout unit: the window height / 720 (sizes below are 720p pixels) */
static bool g_start;               /* the start screen is up (the emulation held at its first vblank) */
static bool g_confirm;             /* the gameplay notice is up (Settings closing after an assist went on) */
static bool g_quit_ask;            /* Settings' "Quit STILLBLEED?" dialog is up */
static int g_quit_sel = 1;         /* its cursor: 0 Quit, 1 Cancel (the default) */
static bool g_quit_focus;          /* the dialog takes the keyboard focus on its first frame */
static bool g_quit_headless;       /* Quit picked in a headless test: exit after this click step */
static bool g_title_ask;           /* Settings' "Return to the title screen?" dialog is up */
static int g_title_sel = 1;        /* its cursor: 0 Return, 1 Cancel (the default) */
static bool g_title_focus;         /* the dialog takes the keyboard focus on its first frame */
static bool g_qm;                  /* the quick menu is up (overlay_quickmenu.cpp; Back alone, Esc) */
static bool g_qm_return;           /* Settings was opened from it: B / Esc there go back to it */
static void qm_open();
/* the quick save / load indicator: the game's VMU save icon (saveicon.h) in
 * the font atlas, 4x nearest-neighbour with a transparent texel round it */
static int g_icon_rect = -1;
static ImVec2 g_icon_uv0, g_icon_uv1;
static int g_ind_kind;             /* 1 saved, 2 loaded, 0 none */
static double g_ind_t0;            /* when it came */
static const double k_ind_secs = 1.5;   /* fade in, hold, fade out */
/* D2's skip indicators (draw_skip): the game's ">" glyph in the font atlas */
extern "C" const uint8_t *d2_chevron_rgba(int *w, int *h);   /* d2_glyph.c */
static int g_chev_rect = -1;
static ImVec2 g_chev_uv0, g_chev_uv1;
static float g_chev_aspect = 1.2f;
enum { SKIP_NONE, SKIP_HOLD, SKIP_FORWARD, SKIP_COVER };   /* d2_game.c's OVL_SKIP_* */
static int g_skip_kind;            /* the last state d2_game.c gave */
static float g_skip_fill;          /* SKIP_HOLD: how far (0..1) */
static double g_skip_t;            /* when it was given (a state not refreshed for a while is dropped) */
static double g_skip_t0;           /* when this kind began (the fade-in) */
static double g_skip_build_t;      /* the overlay frame last built while fast-forwarding */
static int g_skip_logged;          /* draw_skip logged this kind (tests) */

/* ---- the look ----
 * Near-black panels, off-white text, one accent (k_accent: the game's, from
 * its descriptor (gamedesc.h accent; D2's pale ice blue), else orange, after
 * the Dreamcast logo's swirl), red only for what changes the game.  Faces:
 * Segoe UI for text, Bahnschrift (both ship with Windows 10 and 11; read from
 * the Windows font folder, nothing vendored) for the wordmark and headings,
 * Segoe UI Bold where a heavier one is missing. */
#define RGB_(r, g, b) IM_COL32(r, g, b, 255)
static const ImU32 C_BG = RGB_(0x0B, 0x0C, 0x0F), C_PANEL = RGB_(0x12, 0x14, 0x18), C_DESC = RGB_(0x0F, 0x11, 0x14),
                   C_LINE = RGB_(0x23, 0x26, 0x2D), C_BORDER = RGB_(0x26, 0x2A, 0x31), C_RAISED = RGB_(0x1A, 0x1D, 0x22),
                   C_HOVER = RGB_(0x17, 0x19, 0x1E), C_TEXT = RGB_(0xEC, 0xEA, 0xE6),
                   C_TEXT2 = RGB_(0xD4, 0xD6, 0xDA), C_MUTED = RGB_(0x9A, 0xA0, 0xAA), C_DIM = RGB_(0x6E, 0x74, 0x7E),
                   C_RAIL = RGB_(0xA9, 0xAE, 0xB6), C_RED = RGB_(0xFF, 0x7A, 0x7A),
                   C_OK = RGB_(0x6F, 0xCF, 0x97),
                   C_WARN = RGB_(0xFF, 0xB0, 0x5C), C_CAP = RGB_(0x2A, 0x2E, 0x37), C_WHITE = RGB_(0xFF, 0xFF, 0xFF);
/* the accent and the tones made from it (accent_init): the accent's lighter
 * tone (a held slider, a hovered filled button), its pressed tone (a filled
 * button held down), its deep tone (a slider's fill off the selected row),
 * the selected row's tint, the text on an accent fill.  These defaults are
 * the orange set, as it always was.  The quick save indicator's "saved"
 * frame stays orange in every game (k_saved_frame: its descriptions say so). */
static ImU32 k_accent = RGB_(0xF2, 0x65, 0x22), k_accent_hi = RGB_(0xFF, 0x8A, 0x4C),
             k_accent_hover = RGB_(0xFF, 0x7E, 0x3D), k_accent_press = RGB_(0xD9, 0x55, 0x16),
             k_accent_deep = RGB_(0x7A, 0x50, 0x3A),
             C_FOCUS = RGB_(0x1F, 0x1A, 0x17), C_ONACC = RGB_(0x14, 0x0A, 0x04);
static const ImU32 k_saved_frame = RGB_(0xF2, 0x65, 0x22);
static ImU32 rgb_mix(uint32_t a, ImU32 b, float t) {   /* a (0xRRGGBB) over b by t */
    float ar = (float)(a >> 16 & 255), ag = (float)(a >> 8 & 255), ab = (float)(a & 255);
    float br = (float)(b >> IM_COL32_R_SHIFT & 255), bg = (float)(b >> IM_COL32_G_SHIFT & 255),
          bb = (float)(b >> IM_COL32_B_SHIFT & 255);
    return RGB_((int)(br + (ar - br) * t + 0.5f), (int)(bg + (ag - bg) * t + 0.5f), (int)(bb + (ab - bb) * t + 0.5f));
}
/* the game's accent (gamedesc.h), the same as the quick menu's; none, or
 * ILLBLEED_OVERLAY_TEST_ACCENT=settings (screenshots): the orange set */
static void accent_init() {
    const game_desc *gd = game_desc_get();
    const char *e = getenv("ILLBLEED_OVERLAY_TEST_ACCENT");
    if (!gd->accent || (e && !strcmp(e, "settings"))) {
        fprintf(stderr, "[overlay] accent: orange (Settings' own)\n");
        return;
    }
    fprintf(stderr, "[overlay] accent: the game's (%06X)\n", (unsigned)gd->accent);
    uint32_t a = gd->accent, hi = gd->accent_hi ? gd->accent_hi : gd->accent;
    k_accent = rgb_mix(a, 0, 1.f);
    k_accent_hi = rgb_mix(hi, 0, 1.f);
    k_accent_hover = rgb_mix(hi, k_accent, 0.5f);
    k_accent_press = rgb_mix(a, RGB_(0, 0, 0), 0.89f);
    k_accent_deep = rgb_mix(a, C_PANEL, 0.45f);
    C_FOCUS = rgb_mix(a, C_PANEL, 0.08f);
    C_ONACC = rgb_mix(a, RGB_(0, 0, 0), 0.08f);
}
static ImVec4 v4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
/* the faces, baked once for g_fk times their 720p size (the monitor's height,
 * or the test size) and drawn at g_u / g_fk of that */
static ImFont *g_f_body, *g_f_small, *g_f_bold, *g_f_head, *g_f_title, *g_f_word;
static ImFont *g_f_item, *g_f_qsmall;   /* the quick menu's rows and values (Segoe UI, 24 and 17.75 at 720p) */
static float g_fk = 1.f;
static ImFont *g_font_title;   /* the calibration screen's title (g_f_title) */

/* snapshot hand-over */
static std::mutex g_snap_mx;
static std::shared_ptr<OverlaySnap> g_snap;

std::shared_ptr<OverlaySnap> overlay_snap_make(const ImDrawData *src) {
    auto s = std::make_shared<OverlaySnap>();
    s->dd = *src;
    s->dd.CmdLists.resize(0);
    s->dd.OwnerViewport = nullptr;
    for (int i = 0; i < src->CmdListsCount; i++) {
        ImDrawList *l = src->CmdLists[i]->CloneOutput();
        s->lists.push_back(l);
        s->dd.CmdLists.push_back(l);
    }
    s->dd.CmdListsCount = (int)s->lists.size();
    return s;
}
std::shared_ptr<OverlaySnap> overlay_snap_latest() {
    std::lock_guard<std::mutex> lk(g_snap_mx);
    return g_snap;
}
/* every vblank on the emulation thread: never waits for the presenter
 * (which takes the lock for a pointer copy).  If it holds it just now this
 * vblank's snapshot is dropped; the next vblank publishes a newer one.  The
 * old snapshot is freed outside the lock. */
static void publish(std::shared_ptr<OverlaySnap> s) {
    std::unique_lock<std::mutex> lk(g_snap_mx, std::try_to_lock);
    if (!lk.owns_lock()) return;   /* s is freed here, after the lock was not taken */
    g_snap.swap(s);
    lk.unlock();
}   /* s (the previous snapshot) is released here, outside the lock */
bool overlay_ctx_ready() { return g_ctx.load(); }

/* ---- performance ---- */
static LARGE_INTEGER g_qpf, g_last_vb, g_win_t0;
static double g_frame_ms_max, g_render_ms_sum;
static uint64_t g_vb_n, g_render_n;
static double g_fps, g_rps, g_ms_avg, g_ms_max, g_render_avg;

extern "C" void overlay_note_render(double ms) {
    g_render_ms_sum += ms;
    g_render_n++;
}

static double now_s() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)g_qpf.QuadPart;
}

static void perf_vblank() {
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (g_last_vb.QuadPart) {
        double ms = (double)(t.QuadPart - g_last_vb.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
        if (ms > g_frame_ms_max) g_frame_ms_max = ms;
    } else {
        g_win_t0 = t;
    }
    g_last_vb = t;
    g_vb_n++;
    double el = (double)(t.QuadPart - g_win_t0.QuadPart) / (double)g_qpf.QuadPart;
    if (el >= 1.0) {
        g_fps = (double)g_vb_n / el;
        g_rps = (double)g_render_n / el;
        g_ms_avg = el * 1000.0 / (double)(g_vb_n ? g_vb_n : 1);
        g_ms_max = g_frame_ms_max;
        g_render_avg = g_render_n ? g_render_ms_sum / (double)g_render_n : 0.0;
        g_vb_n = g_render_n = 0;
        g_render_ms_sum = 0;
        g_frame_ms_max = 0;
        g_win_t0 = t;
    }
}

/* ---- context ---- */
/* everything the Vulkan backend may run against on the presenter thread is
 * done before g_ctx is set (the presenter initialises it after that) */
/* a face from the Windows font folder at px pixels (nullptr if missing) */
static ImFont *add_font(const char *file, float px, const ImWchar *ranges, int oversample) {
    char path[MAX_PATH];
    UINT n = GetWindowsDirectoryA(path, MAX_PATH);
    if (!n || n >= MAX_PATH - 32) return nullptr;
    snprintf(path + n, MAX_PATH - n, "\\Fonts\\%s", file);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
    ImFontConfig fc;
    fc.OversampleH = oversample;
    fc.OversampleV = 1;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path, floorf(px + 0.5f), &fc, ranges);
}
/* the height the faces are baked for: the window's monitor, or the
 * headless test's size (ILLBLEED_OVERLAY_TEST_SIZE), else 960 */
static float bake_height(HWND hwnd) {
    float h = 960.f;
    if (hwnd) {
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        if (GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) && mi.rcMonitor.bottom > mi.rcMonitor.top)
            h = (float)(mi.rcMonitor.bottom - mi.rcMonitor.top);
    } else if (const char *ts = getenv("ILLBLEED_OVERLAY_TEST_SIZE")) {
        unsigned tw = 0, th = 0;
        if (sscanf(ts, "%ux%u", &tw, &th) == 2 && th >= 64 && th <= 8192) h = (float)th;
    }
    return h;
}
/* the style at 720p (sizes scaled per frame by style_for) */
static ImGuiStyle g_style0;
static void theme_init() {
    accent_init();   /* the game is known by now (main.c load_file identifies it before any frame) */
    ImGui::StyleColorsDark();
    ImGuiStyle &st = ImGui::GetStyle();
    st.WindowPadding = ImVec2(12.f, 12.f);
    st.FramePadding = ImVec2(10.f, 6.f);
    st.ItemSpacing = ImVec2(10.f, 8.f);
    st.ItemInnerSpacing = ImVec2(8.f, 6.f);
    st.CellPadding = ImVec2(6.f, 4.f);
    st.ScrollbarSize = 10.f;
    st.GrabMinSize = 12.f;
    st.WindowRounding = 10.f;
    st.ChildRounding = 6.f;
    st.FrameRounding = 6.f;
    st.PopupRounding = 8.f;
    st.GrabRounding = 4.f;
    st.ScrollbarRounding = 6.f;
    st.TabRounding = 6.f;
    st.WindowBorderSize = 1.f;
    st.PopupBorderSize = 1.f;
    st.FrameBorderSize = 0.f;
    ImVec4 *c = st.Colors;
    ImVec4 acc = v4(k_accent);
    auto a = [](ImVec4 v, float w) { v.w = w; return v; };
    c[ImGuiCol_Text] = v4(C_TEXT);
    c[ImGuiCol_TextDisabled] = v4(C_MUTED);
    c[ImGuiCol_WindowBg] = v4(C_PANEL);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = v4(RGB_(0x16, 0x18, 0x1D));
    c[ImGuiCol_Border] = v4(C_BORDER);
    c[ImGuiCol_FrameBg] = v4(C_RAISED);
    c[ImGuiCol_FrameBgHovered] = v4(RGB_(0x23, 0x26, 0x2D));
    c[ImGuiCol_FrameBgActive] = v4(C_CAP);
    c[ImGuiCol_TitleBg] = v4(C_BG);
    c[ImGuiCol_TitleBgActive] = v4(C_RAISED);
    c[ImGuiCol_Button] = v4(C_RAISED);
    c[ImGuiCol_ButtonHovered] = v4(C_CAP);
    c[ImGuiCol_ButtonActive] = a(acc, 0.8f);
    c[ImGuiCol_CheckMark] = acc;
    c[ImGuiCol_SliderGrab] = acc;
    c[ImGuiCol_SliderGrabActive] = v4(k_accent_hi);
    c[ImGuiCol_Header] = a(acc, 0.25f);
    c[ImGuiCol_HeaderHovered] = a(acc, 0.35f);
    c[ImGuiCol_HeaderActive] = a(acc, 0.5f);
    c[ImGuiCol_Separator] = v4(C_LINE);
    c[ImGuiCol_Tab] = v4(C_RAISED);
    c[ImGuiCol_TabHovered] = v4(C_CAP);
    c[ImGuiCol_TabSelected] = a(acc, 0.85f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = v4(C_CAP);
    c[ImGuiCol_ScrollbarGrabHovered] = v4(RGB_(0x35, 0x3A, 0x44));
    c[ImGuiCol_ScrollbarGrabActive] = acc;
    c[ImGuiCol_NavCursor] = acc;
    c[ImGuiCol_TableHeaderBg] = v4(C_RAISED);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.f, 1.f, 1.f, 0.03f);
    c[ImGuiCol_PlotHistogram] = acc;
    c[ImGuiCol_TextSelectedBg] = a(acc, 0.35f);
    g_style0 = st;
}
/* the style for this frame's unit (only when it changed) */
static void style_for(float u) {
    static float cur = -1.f;
    if (u == cur) return;
    cur = u;
    ImGuiStyle st = g_style0;
    st.ScaleAllSizes(u);
    ImGui::GetStyle() = st;
}

static void ctx_init(HWND hwnd) {
    if (g_ctx.load()) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    /* baked for the monitor: crisp in fullscreen, scaled down in a smaller window */
    float bh = bake_height(hwnd);
    g_fk = bh / 720.f;
    g_fk = g_fk < 0.67f ? 0.67f : g_fk > 3.f ? 3.f : g_fk;
    static const ImWchar text[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2039, 0x203A, 0};
    static const ImWchar word[] = {0x0020, 0x005F, 0};   /* the wordmark: capitals, digits */
    int os = g_fk < 1.4f ? 2 : 1;
    float k = g_fk;
    g_f_body = add_font("segoeui.ttf", 16.f * k, text, os);
    if (g_f_body) {
        g_f_small = add_font("segoeui.ttf", 13.5f * k, text, os);
        g_f_item = add_font("segoeui.ttf", 24.f * k, text, os);
        g_f_qsmall = add_font("segoeui.ttf", 17.75f * k, text, os);
        g_f_bold = add_font("segoeuib.ttf", 13.5f * k, text, os);
        g_f_head = add_font("bahnschrift.ttf", 17.f * k, text, os);
        if (!g_f_head) g_f_head = add_font("segoeuib.ttf", 17.f * k, text, os);
        g_f_title = add_font("bahnschrift.ttf", 28.f * k, text, 1);
        if (!g_f_title) g_f_title = add_font("segoeuib.ttf", 28.f * k, text, 1);
        g_f_word = add_font("bahnschrift.ttf", fminf(84.f * k, 192.f), word, 1);
        if (!g_f_word) g_f_word = add_font("segoeuib.ttf", fminf(84.f * k, 192.f), word, 1);
    } else {
        ImFontConfig d;
        d.SizePixels = floorf(16.f * k);
        g_f_body = io.Fonts->AddFontDefault(&d);
    }
    if (!g_f_small) g_f_small = g_f_body;
    if (!g_f_item) g_f_item = g_f_body;
    if (!g_f_qsmall) g_f_qsmall = g_f_small;
    if (!g_f_bold) g_f_bold = g_f_small;
    if (!g_f_head) g_f_head = g_f_body;
    if (!g_f_title) g_f_title = g_f_head;
    if (!g_f_word) g_f_word = g_f_title;
    g_font_title = g_f_title;
    const uint8_t *icon = saveicon_rgba();
    if (icon) g_icon_rect = io.Fonts->AddCustomRectRegular(130, 130);
    int chw = 0, chh = 0;
    const uint8_t *chev = d2_chevron_rgba(&chw, &chh);   /* D2's ">" (d2_glyph.c), read from the disc */
    if (chev) g_chev_rect = io.Fonts->AddCustomRectRegular(chw + 2, chh + 2);
    io.Fonts->GetTexDataAsRGBA32(&g_atlas, &g_atlas_w, &g_atlas_h);   /* builds the atlas */
    io.Fonts->SetTexID((ImTextureID)(intptr_t)1);   /* software path; the Vulkan backend sets its own */
    if (g_icon_rect >= 0) {   /* the save icon into its place, before either backend uploads the atlas */
        const ImFontAtlasCustomRect *r = io.Fonts->GetCustomRectByIndex(g_icon_rect);
        for (int y = 0; y < 130; y++)
            for (int x = 0; x < 130; x++) {
                unsigned char *d = g_atlas + ((size_t)(r->Y + y) * (size_t)g_atlas_w + (size_t)(r->X + x)) * 4;
                if (x == 0 || y == 0 || x == 129 || y == 129) memset(d, 0, 4);
                else memcpy(d, icon + ((size_t)((y - 1) / 4) * 32 + (size_t)((x - 1) / 4)) * 4, 4);
            }
        io.Fonts->CalcCustomRectUV(r, &g_icon_uv0, &g_icon_uv1);
        float tu = 1.f / (float)g_atlas_w, tv = 1.f / (float)g_atlas_h;
        g_icon_uv0 = ImVec2(g_icon_uv0.x + tu, g_icon_uv0.y + tv);
        g_icon_uv1 = ImVec2(g_icon_uv1.x - tu, g_icon_uv1.y - tv);
    }
    if (g_chev_rect >= 0) {   /* the glyph with a transparent texel round it (bilinear edges) */
        const ImFontAtlasCustomRect *r = io.Fonts->GetCustomRectByIndex(g_chev_rect);
        for (int y = 0; y < chh + 2; y++)
            for (int x = 0; x < chw + 2; x++) {
                unsigned char *d = g_atlas + ((size_t)(r->Y + y) * (size_t)g_atlas_w + (size_t)(r->X + x)) * 4;
                if (x == 0 || y == 0 || x == chw + 1 || y == chh + 1) memset(d, 0, 4);
                else memcpy(d, chev + ((size_t)(y - 1) * (size_t)chw + (size_t)(x - 1)) * 4, 4);
            }
        io.Fonts->CalcCustomRectUV(r, &g_chev_uv0, &g_chev_uv1);
        float tu = 1.f / (float)g_atlas_w, tv = 1.f / (float)g_atlas_h;
        g_chev_uv0 = ImVec2(g_chev_uv0.x + tu, g_chev_uv0.y + tv);
        g_chev_uv1 = ImVec2(g_chev_uv1.x - tu, g_chev_uv1.y - tv);
        g_chev_aspect = (float)chw / (float)chh;
    }
    fprintf(stderr, "[overlay] faces baked for %.0f px high (atlas %dx%d)\n", bh, g_atlas_w, g_atlas_h);
    theme_init();
    if (hwnd) {
        ImGui_ImplWin32_Init(hwnd);
        g_win32 = true;
        g_hwnd = hwnd;
    }
    g_ctx.store(true);
}

/* ---- options ---- */
/* every option change: saved about a second later (autosave_tick), when the
 * menu closes, and at any exit; the mode label follows (Original / Enhanced
 * while their values all hold, else Custom) */
static void changed() {
    g_dirty = true;
    hostopt_preset_touch();
    hostopt_session_note();   /* set this session, even if back at the variable's value later (N7) */
}

/* hostopt_save; a failure (logged there with its reason) is said in the
 * window and leaves the changes unsaved, so a later change, the close or the
 * exit tries again.  1 = saved. */
static void note(const char *fmt, ...);
static double g_save_failed_t = -1e9;
static bool save_settings() {
    if (hostopt_save() == 0) return true;
    if (!hostopt_ini_path()[0]) return false;   /* ILLBLEED_INI=none: nothing to write */
    g_dirty = true;
    g_save_failed_t = now_s();
    note("Settings could not be saved to %s (see the log)", hostopt_ini_path());
    return false;
}

static const ImVec4 k_warn(1.f, 0.69f, 0.36f, 1.f);
static void restart_tag() {
    ImGui::SameLine();
    ImGui::TextDisabled("(applies on restart)");
}

static void note(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_msg_t0 = now_s();
    g_msg_until = g_msg_t0 + 4.0;
}

/* a message from the runtime (savestate.c: a state that cannot be loaded),
 * shown for a while even with the menu closed */
static bool g_toast;
/* A toast that came before the overlay could draw (the start-up memory-card
 * result, from maple_init: before audio, Vulkan, the window and a display
 * mode switch) has its clock started at the first frame the overlay can
 * present (window_frame), so a slow start does not use up its time unseen
 * (review round 5 F-5). */
static bool g_presented;   /* window_frame has had a presenter ready */
static bool g_msg_early;   /* the toast came before that */
static bool toast_live() { return g_toast && g_msg[0] && g_qpf.QuadPart && now_s() < g_msg_until; }
extern "C" void overlay_message(const char *msg) {
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    note("%s", msg);
    g_msg_until = now_s() + 8.0;
    g_toast = true;
    g_msg_early = !g_presented;
}
/* a confirmation ("Quick saved 17:06:22", "Quick save loaded"): the same
 * toast, kept short */
extern "C" void overlay_message_short(const char *msg) {
    overlay_message(msg);
    g_msg_until = now_s() + 2.5;
}
/* a successful quick save (loaded 0) or load (1), msg its text: as
 * save_indicator says, the game's save icon above the Horror Monitor
 * (draw_save_icon), the short text toast, or nothing.  The text when the
 * icon was not found, or with Settings open (its footer shows it). */
static bool icon_live() { return g_ind_kind && g_qpf.QuadPart && now_s() < g_ind_t0 + k_ind_secs; }
extern "C" void overlay_save_indicator(int loaded, const char *msg) {
    if (g_qm && !loaded) {   /* the quick menu's Quick save row says it ("Saved hh:mm") */
        qm_saved(msg, sh4rt_headless() != 0);
        return;
    }
    int mode = g_hostopt.save_indicator;
    if (mode == SAVEIND_OFF) return;
    if (mode == SAVEIND_ICON && saveicon_rgba() && !g_open) {
        if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
        g_ind_kind = loaded ? 2 : 1;
        g_ind_t0 = now_s();
        g_toast = false;   /* an earlier text toast gives way */
        fprintf(stderr, "[overlay] save indicator: icon (%s)\n", loaded ? "loaded" : "saved");
        return;
    }
    overlay_message_short(msg);
}

static void env_hint(const char *key) {
    if (hostopt_env_set(key)) {
        ImGui::SameLine();
        ImGui::TextDisabled("(environment)");
    }
}

/* headless click test (ILLBLEED_OVERLAY_CLICKS): where the named widget was
 * drawn in the last frame; scrolled into view when it is the click target */
static struct { char label[96]; ImVec2 min, max; bool seen; } g_click;
static void click_note(const char *label) {
    if (!g_click.label[0] || strcmp(label, g_click.label)) return;
    g_click.min = ImGui::GetItemRectMin();
    g_click.max = ImGui::GetItemRectMax();
    g_click.seen = ImGui::IsItemVisible();
    if (!g_click.seen) ImGui::SetScrollHereY(0.5f);
}

static bool check(const char *label, int *v, const char *key) {
    bool b = *v != 0;
    bool r = ImGui::Checkbox(label, &b);
    click_note(label);
    if (r) { *v = b; changed(); }
    env_hint(key);
    return r;
}

static bool slider(const char *label, int *v, int lo, int hi, const char *fmt, const char *key) {
    bool r = ImGui::SliderInt(label, v, lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp);
    click_note(label);
    if (r) changed();
    env_hint(key);
    return r;
}

/* ================= drawing helpers ================= */
/* a face at its 720p size px, in this frame's pixels */
static float fpx(float px) { return floorf(px * g_u + 0.5f); }
/* text with extra letter spacing (the wordmark, headings), bold > 0 draws it
 * again that many pixels to the right (a heavier stroke); returns the width */
static float text_tracked(ImDrawList *dl, ImFont *f, float size, ImVec2 p, ImU32 col, const char *t, float track,
                          float bold = 0.f) {
    float x = p.x;
    for (const char *c = t; *c; c++) {
        char s[2] = {*c, 0};
        if (dl) {
            dl->AddText(f, size, ImVec2(floorf(x), floorf(p.y)), col, s);
            for (float b = 0.5f; b <= bold; b += 0.5f) dl->AddText(f, size, ImVec2(floorf(x) + b, floorf(p.y)), col, s);
        }
        x += f->CalcTextSizeA(size, FLT_MAX, 0.f, s).x + track + bold;
    }
    return *t ? x - p.x - track : 0.f;
}
static ImVec2 text_size(ImFont *f, float size, const char *t, float wrap = 0.f) {
    return f->CalcTextSizeA(size, FLT_MAX, wrap, t);
}
/* a chevron (< or >) centred at c, s half its height */
static void chevron(ImDrawList *dl, ImVec2 c, float s, bool right, ImU32 col) {
    float d = right ? 1.f : -1.f;
    ImVec2 pts[3] = {ImVec2(c.x - d * s * 0.5f, c.y - s), ImVec2(c.x + d * s * 0.5f, c.y), ImVec2(c.x - d * s * 0.5f, c.y + s)};
    dl->AddPolyline(pts, 3, col, 0, fmaxf(1.5f, 2.f * g_u));
}
/* a tick, s its height */
static void tick(ImDrawList *dl, ImVec2 p, float s, ImU32 col) {
    ImVec2 pts[3] = {ImVec2(p.x, p.y + s * 0.55f), ImVec2(p.x + s * 0.35f, p.y + s * 0.9f), ImVec2(p.x + s, p.y + s * 0.1f)};
    dl->AddPolyline(pts, 3, col, 0, fmaxf(1.5f, 2.f * g_u));
}
/* a button cap (A, LB, Enter, ...): "<>" is the left / right pair, "^v" up /
 * down; returns its width */
static float keycap(ImDrawList *dl, ImVec2 p, const char *k) {
    float h = fpx(22.f), pad = fpx(7.f), fs = fpx(13.5f);
    bool lr = !strcmp(k, "<>"), ud = !strcmp(k, "^v");
    float w = lr || ud ? fpx(40.f) : fmaxf(h, text_size(g_f_bold, fs, k).x + 2.f * pad);
    if (!dl) return w;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), C_CAP, h * 0.5f);
    ImVec2 c(p.x + w * 0.5f, p.y + h * 0.5f);
    float s = fpx(4.5f);
    if (lr) {
        dl->AddTriangleFilled(ImVec2(c.x - fpx(11.f), c.y), ImVec2(c.x - fpx(4.f), c.y - s), ImVec2(c.x - fpx(4.f), c.y + s), C_WHITE);
        dl->AddTriangleFilled(ImVec2(c.x + fpx(11.f), c.y), ImVec2(c.x + fpx(4.f), c.y - s), ImVec2(c.x + fpx(4.f), c.y + s), C_WHITE);
    } else if (ud) {
        dl->AddTriangleFilled(ImVec2(c.x - fpx(7.f), c.y + s * 0.6f), ImVec2(c.x - fpx(7.f) - s, c.y - s * 0.6f), ImVec2(c.x - fpx(7.f) + s, c.y - s * 0.6f), C_WHITE);
        dl->AddTriangleFilled(ImVec2(c.x + fpx(7.f), c.y - s * 0.6f), ImVec2(c.x + fpx(7.f) - s, c.y + s * 0.6f), ImVec2(c.x + fpx(7.f) + s, c.y + s * 0.6f), C_WHITE);
    } else {
        ImVec2 ts = text_size(g_f_bold, fs, k);
        dl->AddText(g_f_bold, fs, ImVec2(floorf(c.x - ts.x * 0.5f), floorf(c.y - ts.y * 0.5f)), C_WHITE, k);
    }
    return w;
}
/* the shown part of a label ("Keep##x" -> "Keep") */
static const char *shown(const char *label, char *buf, size_t cap) {
    const char *h = strstr(label, "##");
    size_t n = h ? (size_t)(h - label) : strlen(label);
    if (n >= cap) n = cap - 1;
    memcpy(buf, label, n);
    buf[n] = 0;
    return buf;
}

/* ================= Settings rows (controller first) =================
 * Every option is a full-width row: its name on the left, its value on the
 * right between < >.  The pad and the keyboard move a selection of our own
 * (ImGui's navigation is off in the Settings window, so a row's Left / Right
 * always changes its value): Up / Down pick a row (Up from the first one: the
 * mode buttons in the header), Left / Right change the value, A / Enter /
 * Space toggles or acts, X / Backspace / Delete clears a key slot.  The
 * mouse: hovering a row selects it, a click acts on it (on an arrow: one step
 * that way; on a slider's bar: that value).  The selected row's description
 * is in the panel beside (or below) the list: no tooltips. */
enum { DF_GAMEPLAY = 1, DF_RESTART = 2 };
enum { RK_NONE, RK_TOGGLE, RK_CHOICE, RK_SLIDER, RK_BUTTON, RK_KEYS, RK_HEADER };
static struct {
    int sel;                 /* the selected row of this page (-1: the header's mode buttons) */
    int hsel;                /* the mode button selected while sel == -1 */
    int count, prev_count;   /* rows this frame, last frame */
    bool up, down, left, right, act, alt;
    bool scroll;             /* the selection moved by a key: bring it into view */
    bool mouse_moved;
    int kind;                /* the selected row's kind (the footer's hints) */
    int slot;                /* a key row: the slot under the cursor */
    int page_sel[S_COUNT];
    const char *focus_label; /* tests: select this row (ILLBLEED_OVERLAY_TEST_FOCUS) */
} g_nav;
static struct {
    char title[96], body[1024], note[700];
    int flags;
    bool env, set;
} g_desc;
static bool g_pad_last;   /* the last input came from the pad: the hints show its buttons */
static void pointer_update(HWND h);   /* hidden while the pad is in use (overlay_wndproc) */
static ImGuiID g_drag;    /* the slider row being dragged with the mouse */

static void desc_set(const char *label, const char *body, const char *note, int flags, const char *env_key) {
    char b[96];
    snprintf(g_desc.title, sizeof g_desc.title, "%s", shown(label, b, sizeof b));
    for (char *p = g_desc.title; *p; p++) *p = (char)toupper((unsigned char)*p);
    snprintf(g_desc.body, sizeof g_desc.body, "%s", body ? body : "");
    snprintf(g_desc.note, sizeof g_desc.note, "%s", note ? note : "");
    g_desc.flags = flags;
    g_desc.env = env_key && hostopt_env_set(env_key);
    g_desc.set = true;
}

/* tests (overlay_settings_rows): every row drawn, with its description */
static struct {
    void (*cb)(void *u, const char *page, const char *label, const char *desc);
    void *u;
    const char *page;
    bool all;   /* the rows that depend on the machine drawn too (Vulkan, exclusive fullscreen) */
} g_rows;

struct row_info {
    ImRect r;
    bool sel, hov, clicked, rclicked, disabled, keys;
    ImVec2 mouse;
};
/* a row: hit area, selection, background; ri.keys: this frame's Left /
 * Right / A belong to it */
static void row_begin(const char *label, row_info &ri, int kind, const char *desc, const char *note, int flags,
                      const char *env_key, float hmul = 1.f) {
    ImGuiContext &g = *GImGui;
    ri.disabled = (g.CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    int idx = g_nav.count++;
    if (g_rows.cb) g_rows.cb(g_rows.u, g_rows.page, label, desc);
    float h = floorf(34.5f * g_u * hmul);   /* 46 until v0.7.26 (spacing 25% tighter after the owner's pick) */
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    if (g_nav.focus_label && !strcmp(g_nav.focus_label, label)) g_nav.sel = idx;
    ImGui::InvisibleButton(label, ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    click_note(label);
    ri.r = ImRect(p, ImVec2(p.x + w, p.y + h));
    ri.hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ri.clicked = !ri.disabled && ImGui::IsItemClicked(ImGuiMouseButton_Left);
    ri.rclicked = !ri.disabled && ImGui::IsItemClicked(ImGuiMouseButton_Right);
    ri.mouse = ImGui::GetIO().MousePos;
    if ((ri.hov && g_nav.mouse_moved) || ri.clicked || ri.rclicked) g_nav.sel = idx;
    ri.sel = g_nav.sel == idx;
    ri.keys = ri.sel && !ri.disabled;
    if (ri.disabled && ((ri.sel && (g_nav.act || g_nav.left || g_nav.right)) || (ri.hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left))))
        ui_sound(UI_SND_DENY);   /* a greyed row refuses */
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float rr = fpx(6.f);
    if (ri.sel) {
        g_nav.kind = kind;
        desc_set(label, desc, note, flags, env_key);
        if (g_nav.scroll) {   /* into view, the section heading above the first row too */
            g_nav.scroll = false;
            ImGuiWindow *win = ImGui::GetCurrentWindow();
            float top = win->InnerClipRect.Min.y, bot = win->InnerClipRect.Max.y, m = fpx(8.f);
            if (idx == 0) ImGui::SetScrollY(0.f);
            else if (ri.r.Min.y < top + m) ImGui::SetScrollY(ImGui::GetScrollY() - (top + m - ri.r.Min.y));
            else if (ri.r.Max.y > bot - m) ImGui::SetScrollY(ImGui::GetScrollY() + (ri.r.Max.y - (bot - m)));
        }
        dl->AddRectFilled(ri.r.Min, ri.r.Max, C_FOCUS, rr);
        float t = fmaxf(2.f, floorf(2.f * g_u));
        dl->AddRect(ImVec2(ri.r.Min.x + t * 0.5f, ri.r.Min.y + t * 0.5f), ImVec2(ri.r.Max.x - t * 0.5f, ri.r.Max.y - t * 0.5f),
                    k_accent, rr, 0, t);
    } else if (ri.hov) {
        dl->AddRectFilled(ri.r.Min, ri.r.Max, C_HOVER, rr);
    }
}
/* the row's name, x pixels in from its left edge; returns where it ends */
static float row_label(const row_info &ri, const char *label, float x) {
    char b[160];
    shown(label, b, sizeof b);
    float fs = fpx(16.f);
    ImU32 col = ri.disabled ? C_DIM : ri.sel ? C_WHITE : C_TEXT2;
    ImVec2 ts = text_size(g_f_body, fs, b);
    float y = floorf((ri.r.Min.y + ri.r.Max.y - ts.y) * 0.5f);
    ImGui::GetWindowDrawList()->AddText(g_f_body, fs, ImVec2(ri.r.Min.x + x, y), col, b);
    return ri.r.Min.x + x + ts.x;
}
/* a small tag after the name (an option fixed by a variable) */
static void row_tag(const row_info &ri, float x, const char *t, ImU32 col) {
    float fs = fpx(11.5f);
    ImVec2 ts = text_size(g_f_bold, fs, t);
    ImGui::GetWindowDrawList()->AddText(g_f_bold, fs, ImVec2(x, floorf((ri.r.Min.y + ri.r.Max.y - ts.y) * 0.5f)), col, t);
}
static void row_env(const row_info &ri, float label_end, const char *key) {
    if (key && hostopt_env_set(key)) row_tag(ri, label_end + fpx(10.f), "ENV", C_DIM);
}
/* "< value >" at the row's right; the arrows' hit areas (row height, 28 px
 * wide) to la / ra; right_edge: where it ends (0: the row's end) */
static float row_value(const row_info &ri, const char *v, bool can_l, bool can_r, ImRect *la, ImRect *ra) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float fs = fpx(15.f), pad = fpx(16.f), cw = fpx(12.f), gap = fpx(10.f);
    ImVec2 ts = text_size(g_f_body, fs, v);
    float cy = (ri.r.Min.y + ri.r.Max.y) * 0.5f;
    float xr = ri.r.Max.x - pad;
    ImU32 vc = ri.disabled ? C_DIM : ri.sel ? k_accent : C_MUTED;
    ImU32 on = ri.disabled ? C_DIM : ri.sel ? k_accent : C_MUTED, off = C_LINE;
    chevron(dl, ImVec2(xr - cw * 0.5f, cy), fpx(5.f), true, can_r ? on : off);
    float tx = xr - cw - gap - ts.x;
    dl->AddText(g_f_body, fs, ImVec2(floorf(tx), floorf(cy - ts.y * 0.5f)), vc, v);
    float lx = tx - gap - cw * 0.5f;
    chevron(dl, ImVec2(lx, cy), fpx(5.f), false, can_l ? on : off);
    float hw = fpx(14.f);
    if (la) *la = ImRect(ImVec2(lx - hw, ri.r.Min.y), ImVec2(lx + hw, ri.r.Max.y));
    if (ra) *ra = ImRect(ImVec2(xr - cw * 0.5f - hw, ri.r.Min.y), ImVec2(ri.r.Max.x, ri.r.Max.y));
    return lx - cw * 0.5f;
}

/* an on/off option: "< On >"; check_style (the assists): a box before the name */
/* returns true when the player flips it (the caller applies it) */
static bool opt_toggle_raw(const char *label, bool v, const char *key, const char *desc, const char *note = nullptr,
                           int flags = 0, bool check_style = false) {
    row_info ri;
    row_begin(label, ri, RK_TOGGLE, desc, note, flags, key);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float end;
    if (check_style) {
        float b = fpx(20.f), x = ri.r.Min.x + fpx(16.f), y = floorf((ri.r.Min.y + ri.r.Max.y - b) * 0.5f);
        ImU32 bc = ri.disabled ? C_LINE : v ? k_accent : RGB_(0x4A, 0x4F, 0x58);
        if (v) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + b, y + b), bc, fpx(4.f));
        else dl->AddRect(ImVec2(x, y), ImVec2(x + b, y + b), bc, fpx(4.f), 0, fmaxf(1.5f, 2.f * g_u));
        if (v) tick(dl, ImVec2(x + b * 0.2f, y + b * 0.2f), b * 0.6f, C_ONACC);
        end = row_label(ri, label, fpx(16.f) + b + fpx(14.f));
        const char *st = v ? "On" : "Off";
        float fs = fpx(14.f);
        ImVec2 ts = text_size(g_f_body, fs, st);
        dl->AddText(g_f_body, fs, ImVec2(ri.r.Max.x - fpx(16.f) - ts.x, floorf((ri.r.Min.y + ri.r.Max.y - ts.y) * 0.5f)),
                    ri.disabled ? C_DIM : v ? k_accent : C_MUTED, st);
    } else {
        end = row_label(ri, label, fpx(16.f));
        row_value(ri, v ? "On" : "Off", v, !v, nullptr, nullptr);
    }
    row_env(ri, end, key);
    bool flip = ri.clicked || (ri.keys && (g_nav.act || (g_nav.left && v) || (g_nav.right && !v)));
    if (flip) ui_sound(UI_SND_SELECT);
    return flip;
}
static bool opt_toggle(const char *label, int *v, const char *key, const char *desc, const char *note = nullptr,
                       int flags = 0, bool check_style = false) {
    if (!opt_toggle_raw(label, *v != 0, key, desc, note, flags, check_style)) return false;
    *v = !*v;
    changed();
    return true;
}
/* one of n values: Left / Right step (no wrap), A / a click on the row the
 * next (wrapping), a click on an arrow that way.  The caller applies it. */
static bool opt_choice(const char *label, int *idx, const char *const *names, int n, const char *key, const char *desc,
                       const char *note = nullptr, int flags = 0) {
    row_info ri;
    row_begin(label, ri, RK_CHOICE, desc, note, flags, key);
    float end = row_label(ri, label, fpx(16.f));
    row_env(ri, end, key);
    int cur = *idx < 0 ? 0 : *idx >= n ? n - 1 : *idx;
    ImRect la, ra;
    row_value(ri, names[cur], cur > 0, cur < n - 1, &la, &ra);
    int nv = cur;
    if (ri.keys && g_nav.left && cur > 0) nv = cur - 1;
    if (ri.keys && g_nav.right && cur < n - 1) nv = cur + 1;
    if (ri.keys && g_nav.act) nv = (cur + 1) % n;
    if (ri.clicked) {
        if (la.Contains(ri.mouse)) nv = cur > 0 ? cur - 1 : cur;
        else if (ra.Contains(ri.mouse)) nv = cur < n - 1 ? cur + 1 : cur;
        else nv = (cur + 1) % n;
    }
    if (ri.rclicked) nv = cur > 0 ? cur - 1 : n - 1;
    if (nv == *idx) return false;
    *idx = nv;
    ui_sound(ri.keys && (g_nav.left || g_nav.right) ? UI_SND_TICK : UI_SND_SELECT);   /* a step, or A / a click */
    return true;
}
/* a number: a bar and "< value >"; Left / Right by step, the mouse on the bar
 * sets it.  div: shown as v / div with fmt; zero: the text for 0 (or null) */
static bool opt_slider(const char *label, int *v, int lo, int hi, int step, int div, const char *fmt, const char *zero,
                       const char *key, const char *desc, const char *note = nullptr, int flags = 0) {
    row_info ri;
    row_begin(label, ri, RK_SLIDER, desc, note, flags, key);
    float end = row_label(ri, label, fpx(16.f));
    row_env(ri, end, key);
    char t[48];
    if (zero && *v == 0) snprintf(t, sizeof t, "%s", zero);
    else snprintf(t, sizeof t, fmt, (double)*v / (double)div);
    ImRect la, ra;
    float vx = row_value(ri, t, *v > lo, *v < hi, &la, &ra);
    /* the bar: a fixed width before the value's widest text, so it does not move */
    ImDrawList *dl = ImGui::GetWindowDrawList();
    char wt[48];
    snprintf(wt, sizeof wt, fmt, (double)hi / (double)div);
    float vw = text_size(g_f_body, fpx(15.f), wt).x + fpx(12.f) + fpx(20.f);
    float bx1 = fminf(vx - fpx(8.f), ri.r.Max.x - fpx(16.f) - vw - fpx(16.f)), bw = fpx(150.f), bx0 = bx1 - bw;
    float cy = (ri.r.Min.y + ri.r.Max.y) * 0.5f, bh = fmaxf(2.f, fpx(4.f));
    bool bar_ok = bx0 > end + fpx(24.f);
    if (bar_ok) {
        float f = hi > lo ? (float)(*v - lo) / (float)(hi - lo) : 0.f;
        dl->AddRectFilled(ImVec2(bx0, cy - bh * 0.5f), ImVec2(bx1, cy + bh * 0.5f), C_LINE, bh);
        ImU32 fc = ri.disabled ? C_DIM : ri.sel ? k_accent : k_accent_deep;
        if (f > 0.f) dl->AddRectFilled(ImVec2(bx0, cy - bh * 0.5f), ImVec2(bx0 + bw * f, cy + bh * 0.5f), fc, bh);
        if (ri.sel && !ri.disabled) dl->AddCircleFilled(ImVec2(bx0 + bw * f, cy), fpx(6.f), k_accent);
    }
    ImGuiID id = ImGui::GetItemID();
    int nv = *v;
    if (ri.keys && g_nav.left) nv = *v - step;
    if (ri.keys && g_nav.right) nv = *v + step;
    ImRect bar(ImVec2(bx0 - fpx(8.f), ri.r.Min.y), ImVec2(bx1 + fpx(8.f), ri.r.Max.y));
    if (ri.clicked) {
        if (la.Contains(ri.mouse)) nv = *v - step;
        else if (ra.Contains(ri.mouse)) nv = *v + step;
        else if (bar_ok && bar.Contains(ri.mouse)) g_drag = id;
    }
    if (g_drag == id) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || ri.disabled) g_drag = 0;
        else {
            float f = (ImGui::GetIO().MousePos.x - bx0) / bw;
            f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
            nv = lo + (int)floorf(f * (float)(hi - lo) / (float)step + 0.5f) * step;
        }
    }
    nv = nv < lo ? lo : nv > hi ? hi : nv;
    if (nv == *v) return false;
    *v = nv;
    changed();
    ui_sound(UI_SND_TICK);
    return true;
}
/* an action: its name, a value text (may be empty) and a > */
static bool opt_button(const char *label, const char *value, const char *desc, const char *note = nullptr, int flags = 0) {
    row_info ri;
    row_begin(label, ri, RK_BUTTON, desc, note, flags, nullptr);
    row_label(ri, label, fpx(16.f));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float cy = (ri.r.Min.y + ri.r.Max.y) * 0.5f, xr = ri.r.Max.x - fpx(16.f);
    ImU32 c = ri.disabled ? C_DIM : ri.sel ? k_accent : C_MUTED;
    chevron(dl, ImVec2(xr - fpx(6.f), cy), fpx(5.f), true, c);
    if (value && *value) {
        float fs = fpx(15.f);
        ImVec2 ts = text_size(g_f_body, fs, value);
        dl->AddText(g_f_body, fs, ImVec2(floorf(xr - fpx(22.f) - ts.x), floorf(cy - ts.y * 0.5f)), c, value);
    }
    bool hit = ri.clicked || (ri.keys && g_nav.act);
    if (hit) ui_sound(UI_SND_SELECT);
    return hit;
}
/* a fact (no action): its name and a value text at the right; selectable,
 * so its description shows in the panel */
static void opt_text(const char *label, const char *value, const char *desc, const char *note = nullptr) {
    row_info ri;
    row_begin(label, ri, RK_NONE, desc, note, 0, nullptr);
    row_label(ri, label, fpx(16.f));
    if (value && *value) {
        float fs = fpx(15.f), cy = (ri.r.Min.y + ri.r.Max.y) * 0.5f;
        ImVec2 ts = text_size(g_f_body, fs, value);
        ImGui::GetWindowDrawList()->AddText(g_f_body, fs, ImVec2(floorf(ri.r.Max.x - fpx(16.f) - ts.x), floorf(cy - ts.y * 0.5f)),
                                            ri.sel ? k_accent : C_MUTED, value);
    }
}
/* text in the list (not selectable): a status, a warning */
static void opt_info(const char *text, ImU32 col = 0, float size = 14.f) {
    if (!col) col = C_MUTED;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float fs = fpx(size), x = fpx(16.f), w = ImGui::GetContentRegionAvail().x - 2.f * x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 ts = text_size(g_f_body, fs, text, w);
    dl->AddText(g_f_body, fs, ImVec2(p.x + x, p.y + fpx(2.25f)), col, text, nullptr, w);
    ImGui::Dummy(ImVec2(w, ts.y + fpx(6.f)));
}
static void opt_infof(ImU32 col, const char *fmt, ...) {
    char b[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    opt_info(b, col);
}
/* a heading in the list: small capitals */
static void section(const char *name) {
    ImGui::Dummy(ImVec2(1.f, fpx(g_nav.count ? 10.5f : 1.5f)));
    ImVec2 p = ImGui::GetCursorScreenPos();
    float fs = fpx(13.f);
    text_tracked(ImGui::GetWindowDrawList(), g_f_head, fs, ImVec2(p.x + fpx(16.f), p.y), C_MUTED, name, fpx(1.2f));
    ImGui::Dummy(ImVec2(1.f, fs + fpx(4.5f)));
}
/* the end of a page: the advanced options' switch; true: draw them below */
static bool advanced(const char *what) {
    ImGui::Dummy(ImVec2(1.f, fpx(7.5f)));
    char t[200];
    bool on = g_hostopt.show_advanced != 0;
    snprintf(t, sizeof t, on ? "Hide advanced options##adv" : "Show advanced options##adv");
    if (opt_button(t, on ? "" : what,
                   "Technical options most players never need. Shown on every page, also next time, until you hide them again.",
                   nullptr)) {
        g_hostopt.show_advanced = !on;
        changed();
    }
    if (g_hostopt.show_advanced) section("ADVANCED");
    return g_hostopt.show_advanced != 0;
}

/* ---- brightness calibration (Settings > Display; offered once after the
 * first-launch question) ----
 * Illbleed is very dark and was made for CRT televisions.  The standard
 * dark-symbol test: on a black screen three symbols just above black, at the
 * game's levels 32, 12 and 4 of 255; the player turns the display gamma
 * (g_hostopt.gamma, applied by the presenter to the picture only) until the
 * middle one is barely visible and the right one cannot be seen.  The
 * overlay is drawn after the presenter's curve, so the symbols are drawn in
 * the curve's values for those levels (hostopt_gamma_lut): exactly what the
 * game's own pixels of those levels look like at this gamma.  Left / Right
 * (D-pad, left stick, arrow keys, or the buttons) change it by 0.05 and it
 * applies at once; A / Enter keeps it, B / Esc puts the old value back (so
 * does closing Settings), X / Backspace goes to 1.00. */
static struct { bool on, close_after, focus; int val; } g_cal;
static const int k_cal_levels[3] = {32, 12, 4};
static const int k_cal_step = 5;

static void set_open(bool open);
/* close_after: opened on its own (first launch): Settings closes with it */
static void cal_open(bool close_after) {
    g_cal.on = true;
    g_cal.focus = true;
    g_cal.close_after = close_after;
    g_cal.val = g_hostopt.gamma;
    g_present_gamma = g_cal.val;
    fprintf(stderr, "[overlay] brightness calibration open (gamma %.2f)%s\n", g_cal.val / 100.0,
            close_after ? ": first launch" : "");
    if (!g_open) {
        g_menu = MENU_SETTINGS;
        g_page_set = S_DISPLAY;
        set_open(true);
    }
}
/* keep or put back; Settings closes after the frame (g_close_req) when it was
 * opened for this */
static void cal_end(bool keep) {
    if (!g_cal.on) return;
    g_cal.on = false;
    ui_sound(keep ? UI_SND_SELECT : UI_SND_BACK);
    if (keep && g_cal.val != g_hostopt.gamma) {
        g_hostopt.gamma = g_cal.val;
        changed();
    }
    g_present_gamma = g_hostopt.gamma;
    note(keep ? "Brightness: gamma %.2f" : "Brightness unchanged (gamma %.2f)", g_hostopt.gamma / 100.0);
    fprintf(stderr, "[overlay] brightness calibration %s: gamma %.2f\n", keep ? "kept" : "cancelled", g_hostopt.gamma / 100.0);
    if (g_cal.close_after) {
        g_cal.close_after = false;
        g_close_req = true;
    }
}
static void cal_adjust(int d) {
    int v = g_cal.val + d;
    v = v < GAMMA_MIN ? GAMMA_MIN : v > GAMMA_MAX ? GAMMA_MAX : v;
    if (v != g_cal.val) ui_sound(UI_SND_TICK);
    g_cal.val = v;
    g_present_gamma = g_cal.val;
}

/* a drop of blood, the symbol */
static void cal_symbol(ImDrawList *dl, ImVec2 c, float r, ImU32 col) {
    dl->AddCircleFilled(ImVec2(c.x, c.y + 0.35f * r), r, col, 48);
    dl->AddTriangleFilled(ImVec2(c.x, c.y - 1.55f * r), ImVec2(c.x - 0.86f * r, c.y - 0.15f * r),
                          ImVec2(c.x + 0.86f * r, c.y - 0.15f * r), col);
}

/* text centered on the screen, word-wrapped to wrap_w, from y down; returns
 * the y below it.  dl null: only measures. */
static float cal_text(ImDrawList *dl, ImFont *font, float size, const char *t, float y, float wrap_w, ImU32 col) {
    const char *end = t + strlen(t);
    float cx = ImGui::GetIO().DisplaySize.x * 0.5f, step = size + ImGui::GetStyle().ItemSpacing.y;
    while (t < end) {
        const char *pe = (const char *)memchr(t, '\n', (size_t)(end - t));   /* '\n' starts a new line */
        if (!pe) pe = end;
        const char *e = font->CalcWordWrapPositionA(size / font->FontSize, t, pe, wrap_w);
        if (e == t) e = t + 1;   /* a word wider than the line: never stall */
        const char *le = e;
        while (le > t && le[-1] == ' ') le--;
        ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, t, le);
        if (dl) dl->AddText(font, size, ImVec2(floorf(cx - ts.x * 0.5f), floorf(y)), col, t, le);
        y += step;
        t = e;
        while (t < end && (*t == ' ' || *t == '\n')) t++;
    }
    return y;
}

static void draw_calib(const ImGuiIO &io, bool focus) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    if (focus || g_cal.focus) ImGui::SetNextWindowFocus();   /* opened from the Display page: the keys come here */
    g_cal.focus = false;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.f, 0.f, 0.f, 1.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);   /* opaque black to the corners: no game picture shows */
    ImGui::Begin("##calibrate", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    /* keys and the pad (feed_pad); B and Esc are pad_shortcuts' / overlay_wndproc's */
    bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (focused) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft))
            cal_adjust(-k_cal_step);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight))
            cal_adjust(k_cal_step);
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false))
            cal_adjust(GAMMA_DEFAULT - g_cal.val);
    }
    bool done = focused && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                            ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false));
    bool cancel = false;
    uint8_t lut[256];
    hostopt_gamma_lut(g_cal.val, lut);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    /* The layout (v0.7.23 play-test: the text ran off the left edge and
     * nothing lined up), every part centered on the screen, top to bottom:
     * the title and the explanation (wrapped), the three symbols with their
     * labels in the space left over, then the gamma value, its bar and the
     * buttons as one block, the key help at the bottom.  Sizes follow
     * g_scale (the window height); widths are capped by the window's, so
     * nothing is clipped at any size. */
    ImFont *font = ImGui::GetFont();
    float fs = ImGui::GetFontSize(), lh = ImGui::GetTextLineHeightWithSpacing();
    ImFont *tfont = g_font_title ? g_font_title : font;
    float tfs = fs * tfont->FontSize / font->FontSize;   /* the heading face, at its size against the text's */
    float m = ds.y * 0.05f, cx0 = ds.x * 0.5f;
    float y = ds.y * 0.06f;
    y = cal_text(dl, tfont, tfs, "BRIGHTNESS", y, ds.x * 0.9f, k_accent);
    y += 0.5f * fs;
    const char *cal_line = game_text_get()->calibrate_screen;   /* gamedesc.h; NULL: STILLBLEED's */
    y = cal_text(dl, font, fs,
                 cal_line ? cal_line
                          : "Illbleed is a very dark game made for CRT televisions.\nAdjust until the middle symbol is barely "
                            "visible and the right one cannot be seen.",
                 y, fminf(ds.x * 0.85f, 760.f * g_scale), C_TEXT2);
    /* the bottom up: the key help, then the controls block above it */
    const char *help1 = "Left / Right: adjust   A / Enter: done   B / Esc: cancel   X / Backspace: default";
    const char *help2 = "Only the picture on your screen changes; Settings > Display has the same setting.";
    float hw = ds.x * 0.92f;
    float help_h = (cal_text(nullptr, font, fs, help1, 0.f, hw, 0) + cal_text(nullptr, font, fs, help2, 0.f, hw, 0));
    float help_y = ds.y - m - help_h;
    const ImGuiStyle &st = ImGui::GetStyle();
    float sp = st.ItemSpacing.x, gap = 32.f * g_scale;
    float bw = fminf(150.f * g_scale, (ds.x * 0.92f - 3.f * sp - gap) / 5.f);
    float row_w = 5.f * bw + 3.f * sp + gap;
    float bh = fs + 2.f * st.FramePadding.y, bar_h = 6.f * g_scale;
    float ctl_h = lh + bar_h + st.ItemSpacing.y + bh;
    float ctl_y = help_y - ds.y * 0.06f - ctl_h;
    /* the symbols: centered between the text above and the controls below */
    static const char *const labels[3] = {"clearly visible", "barely visible", "not visible"};
    float lab_w = 0.f;
    for (int i = 0; i < 3; i++) lab_w = fmaxf(lab_w, ImGui::CalcTextSize(labels[i]).x);
    float top = y + m, avail = ctl_y - m - top;
    float r = fmaxf(4.f, fminf(ds.y * 0.075f, (avail - lh) / 3.15f));   /* 1.55 r above the centre, label at 1.6 r */
    float cy = top + 0.5f * (avail - (3.15f * r + lh)) + 1.55f * r;
    float dx = fminf(fmaxf(fminf(ds.x * 0.25f, r * 5.5f), lab_w + 2.f * fs), ds.x * 0.5f - 0.5f * lab_w);
    for (int i = 0; i < 3; i++) {
        float cx = cx0 + dx * (float)(i - 1);
        int v = lut[k_cal_levels[i]];
        cal_symbol(dl, ImVec2(cx, cy), r, IM_COL32(v, v, v, 255));
        const char *t = labels[i];
        ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(floorf(cx - ts.x * 0.5f), floorf(cy + 1.6f * r)), C_DIM, t);
    }
    /* the gamma value, its bar and the buttons, one block as wide as the buttons */
    char gt[96];
    snprintf(gt, sizeof gt, "Gamma %.2f%s", g_cal.val / 100.0,
             g_cal.val == GAMMA_DEFAULT ? "  (default: the game's picture unchanged)" : "");
    cal_text(dl, font, fs, gt, ctl_y, ds.x * 0.92f, C_TEXT);
    float x0 = floorf(cx0 - 0.5f * row_w);
    ImGui::SetCursorPos(ImVec2(x0, ctl_y + lh));
    ImGui::ProgressBar((float)(g_cal.val - GAMMA_MIN) / (float)(GAMMA_MAX - GAMMA_MIN), ImVec2(row_w, bar_h), "");
    ImGui::SetCursorPos(ImVec2(x0, ctl_y + lh + bar_h + st.ItemSpacing.y));
    if (ImGui::Button("Darker", ImVec2(bw, 0.f))) cal_adjust(-k_cal_step);
    click_note("Darker");
    ImGui::SameLine();
    if (ImGui::Button("Brighter", ImVec2(bw, 0.f))) cal_adjust(k_cal_step);
    click_note("Brighter");
    ImGui::SameLine();
    if (ImGui::Button("Default##cal", ImVec2(bw, 0.f))) cal_adjust(GAMMA_DEFAULT - g_cal.val);
    click_note("Default##cal");
    ImGui::SameLine(0.f, gap);
    ImGui::PushStyleColor(ImGuiCol_Button, v4(k_accent));   /* the default answer, filled */
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(k_accent_hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(k_accent_press));
    ImGui::PushStyleColor(ImGuiCol_Text, v4(C_ONACC));
    if (ImGui::Button("Done##cal", ImVec2(bw, 0.f))) done = true;
    ImGui::PopStyleColor(4);
    click_note("Done##cal");
    ImGui::SameLine();
    if (ImGui::Button("Cancel##cal", ImVec2(bw, 0.f))) cancel = true;
    click_note("Cancel##cal");
    float hy = cal_text(dl, font, fs, help1, help_y, hw, IM_COL32(140, 140, 140, 255));
    cal_text(dl, font, fs, help2, hy, hw, IM_COL32(140, 140, 140, 255));
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (done) cal_end(true);
    else if (cancel) cal_end(false);
}

/* display changes that can leave a bad picture are kept only when confirmed
 * within 15 s (the confirm-or-revert model of BlueStingerRecomp's menu).  The
 * timer runs only while its question is on screen, i.e. while Settings is
 * open (draw_menu shows it above every page): closing Settings keeps the
 * change (v0.7.14 play-test: exclusive fullscreen switched back to borderless
 * ~5 s after Settings had been closed without Keep, a jerky surprise).  A
 * mode that shows nothing still comes back by itself if Settings stays open;
 * Revert reverts at once. */
static struct { int pending, aspect, scale, mode, fstype, res, refresh; double until; int set[7], label; } g_revert;
static char g_revert_note[160];   /* shown on the Display page after a revert */
/* The options a revert puts back, and their "set this session" flags
 * (settings.c): a reverted option must not be saved as the player's choice
 * over illbleed.ini when a variable fixed it (review round 3 R3-6).  Taken
 * as the pending change starts, before changed() notes it. */
static int *const k_revert_fields[7] = {&g_hostopt.aspect, &g_hostopt.scale, &g_hostopt.display_mode,
                                        &g_hostopt.fullscreen_mode, &g_hostopt.fullscreen_res,
                                        &g_hostopt.fullscreen_refresh, &g_hostopt.preset};
static void revert_flags_take(int *set) {
    for (int i = 0; i < 7; i++) set[i] = hostopt_session_flag(k_revert_fields[i]);
}
/* after the values k_revert_fields[first..last] went back; the label's flag
 * (index 6) too when every display value went back and the label with them
 * (a preset option changed meanwhile keeps it the player's) */
static void revert_flags_restore(int first, int last) {
    for (int i = first; i <= last && i < 6; i++) hostopt_session_restore(k_revert_fields[i], g_revert.set[i]);
    if (first == 0 && last == 6 && g_hostopt.preset == g_revert.label)
        hostopt_session_restore(&g_hostopt.preset, g_revert.set[6]);
}
static void display_apply(int aspect, int scale) {
    g_hostopt.aspect = aspect;
    g_hostopt.scale = scale;
    hostopt_apply_aspect(aspect);
    pvr_vk_set_scale((unsigned)scale);
    hostopt_preset_touch();
}
static void display_changed(int old_aspect, int old_scale) {
    if (!g_revert.pending) {
        g_revert.aspect = old_aspect;
        g_revert.scale = old_scale;
        g_revert.mode = g_hostopt.display_mode;
        g_revert.fstype = g_hostopt.fullscreen_mode;
        g_revert.res = g_hostopt.fullscreen_res;
        g_revert.refresh = g_hostopt.fullscreen_refresh;
        revert_flags_take(g_revert.set);
        g_revert.label = g_hostopt.preset;
    }
    g_revert.pending = 1;
    g_revert.until = now_s() + 15.0;
    g_revert_note[0] = 0;
    changed();
}
/* display mode / fullscreen type / resolution / refresh: confirm-or-revert
 * as well (a mode the monitor cannot show leaves a black screen: it comes
 * back by itself) */
static void display_mode_changed(int old_mode, int old_fstype, int old_res, int old_refresh) {
    if (!g_revert.pending) {
        g_revert.aspect = g_hostopt.aspect;
        g_revert.scale = g_hostopt.scale;
        g_revert.mode = old_mode;
        g_revert.fstype = old_fstype;
        g_revert.res = old_res;
        g_revert.refresh = old_refresh;
        revert_flags_take(g_revert.set);
        g_revert.label = g_hostopt.preset;
    }
    g_revert.pending = 1;
    g_revert.until = now_s() + 15.0;
    g_revert_note[0] = 0;
    display_request_apply();
    changed();
}
static void revert_check() {
    if (g_revert.pending && now_s() > g_revert.until) {
        display_apply(g_revert.aspect, g_revert.scale);
        if (g_hostopt.display_mode != g_revert.mode || g_hostopt.fullscreen_res != g_revert.res ||
            g_hostopt.fullscreen_refresh != g_revert.refresh) {
            g_hostopt.display_mode = g_revert.mode;
            g_hostopt.fullscreen_res = g_revert.res;
            g_hostopt.fullscreen_refresh = g_revert.refresh;
            display_request_apply();
        }
        g_hostopt.fullscreen_mode = g_revert.fstype;   /* the type too: Settings showed "exclusive" over a borderless screen */
        hostopt_preset_touch();
        revert_flags_restore(0, 6);
        g_revert.pending = 0;
        snprintf(g_revert_note, sizeof g_revert_note, "The last display change was reverted (not kept within 15 s).");
        note("Display change reverted (not kept)");
        fprintf(stderr, "[overlay] display change reverted (not kept)\n");
        if (!g_open) hostopt_save();
        else changed();
    }
}
/* Settings closing: a display change still waiting for Keep is kept (the
 * question is no longer on screen); Revert pressed just before is done first */
static void revert_on_close() {
    if (!g_revert.pending) return;
    if (now_s() > g_revert.until) { revert_check(); return; }
    g_revert.pending = 0;
    fprintf(stderr, "[overlay] display change kept (Settings closed)\n");
}
/* Alt+Enter (pvr_display.c) while a display change waits for Keep: the
 * player has chosen a mode, so the timer must not switch it back 15 s later
 * (it restored the old display mode over the Alt+Enter).  The unconfirmed
 * fullscreen resolution and refresh, the part that can leave a black screen,
 * go back to what they were; the picture options (aspect, internal
 * resolution) are kept.  The toggle then runs from the current mode and
 * saves the ini. */
extern "C" void overlay_display_toggling(void) {
    g_revert_note[0] = 0;
    if (!g_revert.pending) return;
    g_revert.pending = 0;
    if (g_hostopt.fullscreen_res == g_revert.res && g_hostopt.fullscreen_refresh == g_revert.refresh) return;
    g_hostopt.fullscreen_res = g_revert.res;
    g_hostopt.fullscreen_refresh = g_revert.refresh;
    hostopt_preset_touch();
    revert_flags_restore(4, 5);
    if (g_open) changed();
    note("Fullscreen toggled: the unconfirmed fullscreen resolution was not kept");
}

/* The refresh-rate hint.  The game shows 59.94 frames a second; a display
 * whose refresh is not a whole multiple of that (75, 144, 165 Hz desktops,
 * windowed or borderless) repeats frames unevenly, so moving edges judder
 * and can look doubled or trailing (the v0.7.15 play-test's "hair trail":
 * 60 fps on a 75 Hz desktop, gone in exclusive fullscreen at 60 Hz).  The
 * refresh is the monitor's real current one (display_refresh), read at most
 * once a second.  Variable refresh (G-SYNC / FreeSync) cannot be detected
 * through Windows' public interfaces, so the advice names it instead of the
 * hint hiding itself. */
static double refresh_now() {
    static double hz, at = -10.0;
    double t = now_s();
    if (t - at >= 1.0) {
        hz = display_refresh();
        at = t;
    }
    return hz;
}
/* once, with the window: the refresh and the display mode only.  Whether the
 * game is paced evenly to it is the sync to display's to say (spg.c's
 * "[spg] sync to display: ..." line, display_clock.c's "[display] clock:"),
 * which also knows the game's field rate and the clock source; this line
 * used to claim even pacing on its own and could contradict them. */
static void refresh_log() {
    double hz = display_refresh();
    int w = 0, h = 0;
    int cur = display_current(&w, &h, nullptr);
    if (hz <= 0.0) return;
    fprintf(stderr, "[display] refresh %.3f Hz (%s); the pacing to it: the [spg] sync to display line\n", hz,
            cur >= 0 && cur < 3 ? dm_mode_names[cur] : "?");
}

/* ================= Settings screen (players) ================= */

/* the mode (preset) buttons in the header */
static const char *const k_mode_names[3] = {"Original", "Enhanced", "Custom"};
/* Custom's line is the shared one; Original's and Enhanced's are the game's (gamedesc.h game_text) */
static const char *const k_mode_custom =
    "Your own mix. Pick Original or Enhanced to set every option of the presets to that preset's value. Volume, rumble, buttons, keys and assists are never changed by a preset.";
static const char *mode_line(int p) {
    const char *l = game_text_get()->mode_lines[p];
    return l ? l : k_mode_custom;
}
static void preset_pick(int p) {
    hostopt_preset_choose(p);
    ui_sound(UI_SND_SELECT);   /* after the choice: picking Original plays none */
    hostopt_apply_all();
#ifdef HAVE_DISPLAY_MODES
    display_request_apply();
#endif
    if (!g_hostopt.freecam) freecam_reset();
    g_dirty = true;
    g_revert.pending = 0;
    note("%s settings applied", k_mode_names[p]);
}

/* the confirm-or-revert question, at the top of every page while a display
 * change waits (closing Settings keeps it: revert_on_close) */
static void revert_prompt() {
    if (!g_revert.pending) return;
    double left = g_revert.until - now_s();
    opt_infof(C_WARN, "Keep this display setting? It goes back by itself in %.0f s (closing Settings keeps it).",
              left > 0 ? left : 0.0);
    if (opt_button("Keep", "", "Keep the new display setting.")) {
        g_revert.pending = 0;
        fprintf(stderr, "[overlay] display change kept (Keep)\n");
    }
    if (opt_button("Revert", "", "Go back to the previous display setting now.")) {   /* at once */
        g_revert.until = 0;
        revert_check();
    }
}

static const char *desc_env() {
    static char b[160];
    snprintf(b, sizeof b, "Set by an ILLBLEED_* environment variable at start-up: that value wins over %s.", game_ini_name());
    return b;
}
#define k_desc_env desc_env()

static void page_s_display() {
    hostopt *o = &g_hostopt;
    int old_aspect = o->aspect, old_scale = o->scale;
    bool vk = g_rows.all || (pvr_renderer_is_vulkan() && pvr_vk_scale() > 0);
#ifdef HAVE_DISPLAY_MODES
    int old_mode = o->display_mode, old_fs = o->fullscreen_mode, old_res = o->fullscreen_res,
        old_refresh = o->fullscreen_refresh;
    section("SCREEN");
    {   /* what is on screen now (the options below are the saved choice) */
        int ow = 0, oh = 0, ohz = 0;
        int cur = display_current(&ow, &oh, &ohz);
        static const char *const nice[] = {"Window", "Borderless fullscreen", "Exclusive fullscreen"};
        if (ow > 0) {
            opt_infof(C_MUTED, "Now: %s, %dx%d at %d Hz%s", cur >= 0 && cur < 3 ? nice[cur] : "?", ow, oh, ohz,
                      g_revert.pending ? " (waiting for Keep)" : "");
            if (!g_revert.pending && cur != o->display_mode)
                opt_infof(C_WARN, "Not the chosen mode (%s): it was refused or could not be set; the log has why.",
                          o->display_mode >= 0 && o->display_mode < 3 ? nice[o->display_mode] : "?");
        }
        if (g_revert_note[0]) opt_info(g_revert_note, C_WARN);
        if (ow > 0) {   /* the refresh-rate hint */
            double hz = refresh_now();
            if (hz > 0.0 && !dm_refresh_even(hz))
                opt_infof(C_WARN, "Your display runs at %.0f Hz; the game runs at about 60 Hz, so motion judders (each "
                                  "picture is shown for an uneven number of refreshes). For the smoothest motion set your "
                                  "display to 59.94 or 60 Hz (the game then locks to it), use exclusive fullscreen at 60 Hz, "
                                  "or enable G-Sync/FreeSync.", hz);
        }
    }
    {
        int fs = o->display_mode != DM_WINDOWED;
        if (opt_toggle_raw("Fullscreen", fs != 0, "display_mode",
                           "Play in a window or fullscreen. Alt+Enter switches at any time.", nullptr)) {
            int old = o->display_mode;
            /* as Alt+Enter: a display change waiting for Keep is ended first (its
             * unconfirmed resolution and refresh go back), or its timer would
             * revert over this toggle 15 s later (review round 2 N11) */
            overlay_display_toggling();
            int set[7], label = o->preset;
            revert_flags_take(set);        /* before the save below notes the toggle (R3-6) */
            display_toggle_fullscreen();   /* saves the ini */
            hostopt_preset_touch();
            if (o->display_mode == DM_EXCLUSIVE) {
                display_mode_changed(old, o->fullscreen_mode, o->fullscreen_res, o->fullscreen_refresh);
                memcpy(g_revert.set, set, sizeof set);
                g_revert.label = label;
            }
        }
    }
    static const char *const kinds[] = {"Borderless", "Exclusive"};
    int kind = o->fullscreen_mode == DM_EXCLUSIVE ? 1 : 0;
    if (opt_choice("Fullscreen type", &kind, kinds, 2, "fullscreen_mode",
                   "Borderless uses your desktop's resolution and refresh rate and switches at once. Exclusive gives the "
                   "game the screen at a resolution and refresh rate of its own (a resolution above your desktop's uses "
                   "DSR / VSR).")) {
        o->fullscreen_mode = kind ? DM_EXCLUSIVE : DM_BORDERLESS;
        if (o->display_mode != DM_WINDOWED) {
            o->display_mode = o->fullscreen_mode;
            display_mode_changed(old_mode, old_fs, old_res, old_refresh);
        } else changed();
    }
    if (o->fullscreen_mode == DM_EXCLUSIVE) {
        static dm_mode modes[1024];
        dm_mode desk = {0, 0, 0};
        int n = display_list_modes(modes, 1024, &desk);
        /* resolutions (unique w x h, largest first), desktop first */
        static int res[256];
        static char labels[256][48];
        static const char *ptrs[256];
        int nr = 0, sel = 0;
        res[nr] = 0;
        snprintf(labels[nr], sizeof labels[nr], "Desktop (%dx%d)", desk.w, desk.h);
        ptrs[nr] = labels[nr];
        nr++;
        for (int i = 0; i < n && nr < 256; i++) {
            int v = modes[i].w << 16 | modes[i].h;
            if (res[nr - 1] == v) continue;
            res[nr] = v;
            snprintf(labels[nr], sizeof labels[nr], "%dx%d%s", modes[i].w, modes[i].h,
                     modes[i].w > desk.w || modes[i].h > desk.h ? " (DSR/VSR)" : "");
            ptrs[nr] = labels[nr];
            if (v == o->fullscreen_res) sel = nr;
            nr++;
        }
        if (opt_choice("Resolution", &sel, ptrs, nr, "fullscreen_resolution",
                       "The screen resolution in exclusive fullscreen. Above your desktop's (DSR / VSR) the picture is "
                       "rendered larger and scaled down: smoother edges.",
                       "A change you do not keep within 15 s goes back by itself.")) {
            o->fullscreen_res = res[sel];
            if (o->display_mode == DM_EXCLUSIVE) display_mode_changed(old_mode, old_fs, old_res, old_refresh);
            else changed();
        }
        int rw = o->fullscreen_res ? o->fullscreen_res >> 16 : desk.w, rh = o->fullscreen_res ? o->fullscreen_res & 0xFFFF : desk.h;
        static int hz[64];
        static char hl[64][32];
        static const char *hp[64];
        int nh = 0, hsel = 0;
        hz[nh] = 0;
        snprintf(hl[nh], sizeof hl[nh], "Auto (%d Hz)", dm_pick_refresh(modes, n, rw, rh, 0, desk.hz));
        hp[nh] = hl[nh];
        nh++;
        for (int i = 0; i < n && nh < 64; i++)
            if (modes[i].w == rw && modes[i].h == rh) {
                hz[nh] = modes[i].hz;
                snprintf(hl[nh], sizeof hl[nh], "%d Hz", modes[i].hz);
                hp[nh] = hl[nh];
                if (modes[i].hz == o->fullscreen_refresh) hsel = nh;
                nh++;
            }
        if (opt_choice("Refresh rate", &hsel, hp, nh, "fullscreen_refresh",
                       "The display's refresh rate in exclusive fullscreen. 59/60 Hz or 120 Hz pace the game's 59.94 frames "
                       "a second evenly; 144 Hz judders.",
                       "A change you do not keep within 15 s goes back by itself.")) {
            o->fullscreen_refresh = hz[hsel];
            if (o->display_mode == DM_EXCLUSIVE) display_mode_changed(old_mode, old_fs, old_res, old_refresh);
            else changed();
        }
    }
#else
    section("SCREEN");
    opt_info("Display modes, fullscreen and anti-aliasing arrive with the display update.");
#endif
    section("PICTURE");
    {   /* shown narrowest first, Auto on top; illbleed.ini and aspect=<n> keep the indices */
        static const int order[] = {ASPECT_AUTO, ASPECT_4_3, ASPECT_16_10, ASPECT_16_9, ASPECT_21_9, ASPECT_32_9};
        static const char *const fixed[] = {"4:3", "16:9", "16:10", "21:9", "32:9", "Auto"};
        static char auto_label[48];
        const int n = (int)(sizeof order / sizeof order[0]);
        const char *names[n];
        int pos = 0;
        for (int i = 0; i < n; i++) {
            names[i] = fixed[order[i]];
            if (order[i] == o->aspect) pos = i;
        }
        if (o->aspect == ASPECT_AUTO) {   /* what Auto gives on this display now */
            float wide = pvr_wide_factor(), a = 4.f / 3.f * wide;
            const char *same = nullptr;
            for (int i = 0; i < ASPECT_AUTO; i++)
                if (hostopt_aspect_wide(i) == wide) same = fixed[i];
            if (same) snprintf(auto_label, sizeof auto_label, "Auto (%s)", same);
            else snprintf(auto_label, sizeof auto_label, "Auto (%.2f:1)", a);
            names[0] = auto_label;
        }
        if (opt_choice("Aspect ratio", &pos, names, n, "aspect",
                       "Auto matches your screen, or the window's shape in a window, from 4:3 up to 32:9. Wider than 4:3 "
                       "shows more of the game's 3D world at the sides; menus, the HUD and the videos keep their 4:3 size "
                       "in the centre. On a very wide screen, 21:9 shows less stretching at the edges.",
                       "Original: 4:3, as on the Dreamcast. A change you do not keep within 15 s goes back by itself.")) {
            o->aspect = order[pos];
            hostopt_apply_aspect(o->aspect);
            display_changed(old_aspect, old_scale);
        }
    }
    if (ov_game_rows_get()->display_after_aspect) ov_game_rows_get()->display_after_aspect();   /* D2: the cutscene zoom */
    if (vk) {
#ifdef HAVE_DISPLAY_MODES
        static const char *const scales[9] = {"Auto", "1x (640x480)", "2x", "3x", "4x", "5x", "6x", "7x", "8x"};
        char now[64];
        snprintf(now, sizeof now, "Auto fits the screen: now %ux.", pvr_vk_scale());
        if (opt_choice("Internal resolution", &o->scale, scales, 9, "scale",
                       "How sharp the 3D picture is: the Dreamcast's 640x480 times this. Higher is sharper and needs a "
                       "faster graphics card.",
                       o->scale == 0 ? now : nullptr)) {
            pvr_vk_set_scale((unsigned)o->scale);
            display_changed(old_aspect, old_scale);
        }
        static const char *const aas[] = {"Off", "MSAA 2x", "MSAA 4x", "MSAA 8x", "SSAA 2x"};
        if (opt_choice("Anti-aliasing", &o->aa, aas, AA_COUNT, "aa",
                       "Smooths jagged edges. MSAA 2x-8x is light on the graphics card; SSAA 2x renders at twice the scale "
                       "(sharpest, slowest).",
                       pvr_vk_aa_status())) {
            pvr_vk_set_aa(o->aa);
            changed();
        }
#else
        if (opt_slider("Internal resolution", &o->scale, 1, 8, 1, 1, "%.0fx", nullptr, "scale",
                       "How sharp the 3D picture is: the Dreamcast's 640x480 times this.")) {
            pvr_vk_set_scale((unsigned)o->scale);
            display_changed(old_aspect, old_scale);
        }
#endif
        static const char *const hudf[] = {"Smooth", "Sharp"};
        if (opt_choice("HUD and text", &o->hud_filter, hudf, 2, "hud_filter",
                       "Filtering of the HUD, text and menus (the 2D drawn about 1:1). Sharp keeps their pixels crisp above "
                       "1x and stops tiles bleeding into each other; Smooth is the game's own bilinear look.",
                       "The 3D picture is not touched. No effect at 1x."))
            changed();
        if (ov_game_rows_get()->display_after_hud) ov_game_rows_get()->display_after_hud();   /* D2: integer scaling */
        if (!ov_game_rows_get()->no_dither)   /* pvr.h pvr_present_dither (not in STILLBLEED's Settings) */
            opt_toggle("Console dither", &o->dither, "dither",
                       "Shows the picture as the Dreamcast's 16-bit output does: fewer colours, with its fine 4 x 4 "
                       "dither pattern on gradients, fog and dark areas.",
                       "Off: the full-colour picture.");
        opt_toggle("Smooth distant textures", &o->smooth_tex, "smooth_textures",
                   "Textures the game draws without mipmaps get them generated, sampled trilinear and anisotropic in 3D: "
                   "no shimmer or crawling on floors and stairs seen at a distance or at a slant.",
                   "The HUD and menus are not touched.");
    } else {
        opt_infof(C_MUTED, "Internal resolution, anti-aliasing, widescreen and texture filtering need the Vulkan renderer. "
                           "Now: %s. Renderer: advanced options below.", rsel_why_text(pvr_renderer_why()));
    }
    section("BRIGHTNESS");
    const char *k_cal_desc = game_text_get()->calibrate_desc;   /* gamedesc.h game_text */
    static const char *const k_cal_note = "Only what you see changes: not the game, its screenshots or bug reports.";
    if (opt_slider("Brightness (gamma)", &o->gamma, GAMMA_MIN, GAMMA_MAX, 5, 100, "%.2f", nullptr, "gamma", k_cal_desc,
                   k_cal_note))
        g_present_gamma = o->gamma;
    if (opt_button("Calibrate brightness", "",
                   "Opens the calibration screen: three symbols just above black. Adjust until the middle one is barely "
                   "visible and the right one cannot be seen.",
                   k_cal_note))
        cal_open(false);
    if (advanced("filtering, VSync, sorting, readouts")) {
        if (vk) {
            static const char *const filters[] = {"Game's choice", "Nearest", "Anisotropic 16x"};
            if (opt_choice("Texture filtering", &o->tex_filter, filters, 3, "texture_filter",
                           "How the game's textures are sampled. Game's choice: bilinear where the game asks (the original "
                           "look). Nearest: sharp texels. Anisotropic 16x: bilinear draws stay sharp at a slant.")) {
                pvr_vk_set_tex_filter(o->tex_filter);
                changed();
            }
        }
#ifdef HAVE_DISPLAY_MODES
        if (opt_toggle("VSync", &o->vsync, "vsync",
                       "Presents in step with the display's refresh (FIFO): no tearing. Best with G-SYNC / FreeSync."))
            pvr_vk_set_vsync(o->vsync);
#endif
        if (opt_toggle("Per-pixel translucency sorting", &o->oit, "oit",
                       "Sorts see-through surfaces per pixel where the game asks the PowerVR for it, as the Dreamcast does. "
                       "Off sorts whole triangles: faster, with the odd wrong overlap."))
            pvr_set_oit(o->oit);
        if (opt_toggle("Modifier volumes (shadows)", &o->modvol, "modvol",
                       "The Dreamcast's modifier volumes: the characters' shadows. Off leaves them out."))
            pvr_set_modvol(o->modvol);
        opt_toggle("Performance readout", &o->perf, "perf",
                   "Frames per second and frame times in the top-left corner, and in the window title.");
        opt_toggle("Frame-time graph", &o->frame_graph, "frame_graph",
                   "Host time per vblank: SH-4, render, AICA, other, and the pacing wait, against the 16.7 ms field "
                   "budget; audio underruns since start. Does not change the game.");
        static const char *const prios[2] = {"Normal", "High"};
        if (opt_choice("Process priority", &o->priority, prios, 2, "priority",
                       "High runs the game's threads above other programs: steadier frame pacing on a busy PC.", nullptr,
                       DF_RESTART)) {
            changed();
            overlay_restart_option("Process priority");
        }
        /* the renderer (rendersel.h): what is in use now, the choice for the next start */
        static const char *const rnames[3] = {"Auto", "Vulkan", "Software"};
        char inuse[400];
        if (pvr_renderer_is_vulkan())
            snprintf(inuse, sizeof inuse, "In use: Vulkan (%s), shown with %s.", pvr_vk_device_name(), pvr_presenter_text());
        else
            snprintf(inuse, sizeof inuse, "In use: %s, 640x480, shown with %s.", rsel_why_text(pvr_renderer_why()),
                     pvr_presenter_text());
        if (opt_choice("Renderer", &o->renderer, rnames, 3, "renderer",
                       "Vulkan draws the game at a high resolution with anti-aliasing and widescreen; the software renderer "
                       "draws the Dreamcast's 640x480 at 4:3 on the processor, for PCs without Vulkan 1.3. Auto uses "
                       "Vulkan unless it is missing or crashed at an earlier start.",
                       inuse, DF_RESTART)) {
            if (o->renderer != RENDERER_SOFTWARE) o->vulkan_crashed = 0;   /* Vulkan is to be tried again */
            changed();
            overlay_restart_option("Renderer");
        }
        if (o->vulkan_crashed && o->renderer == RENDERER_AUTO) {
            opt_info("Vulkan crashed or hung at an earlier start, so Auto uses the software renderer. Try Vulkan again "
                     "below (it applies at the next start; if it fails again, the game goes back to software by itself).",
                     C_WARN);
            if (opt_button("Try Vulkan again", "", "Uses Vulkan again from the next start.", nullptr, DF_RESTART)) {
                o->vulkan_crashed = 0;
                changed();
                overlay_restart_option("Renderer");
            }
        }
    }
}

/* Keyboard and mouse (kbm.h): sensitivity, invert, the bindings with
 * click-to-rebind.  Rebinding: click a slot, then press a key or a mouse
 * button (Esc cancels; right-click a slot to clear it).  A key taken for one
 * action is removed from any other.  F1, F5, F9 and F12 stay reserved. */
static struct { int action = -1, slot = 0; bool armed = false; } g_listen;
/* set by listen_poll: draw_menu ends a rebind whose page was not drawn this
 * frame (another section, the other menu), so the swallow in overlay_wndproc
 * can never outlive the Controls page */
static bool g_listen_polled;

static void listen_cancel() {
    g_listen.action = -1;
    g_listen.armed = false;
}

static int any_input_down() {
    for (int vk = 1; vk < 255; vk++)
        if (GetAsyncKeyState(vk) & 0x8000) return vk;
    return 0;
}

static void listen_poll() {
    g_listen_polled = true;
    if (g_listen.action < 0) return;
    /* GetAsyncKeyState sees keys typed in other programs too: only listen
     * while the game window is in front, and after switching back wait for
     * every key to be up again */
    if (g_hwnd && GetForegroundWindow() != g_hwnd) {
        g_listen.armed = false;
        return;
    }
    int vk = any_input_down();
    if (!g_listen.armed) {   /* the click that started it, or Enter / A: wait for everything up */
        if (!vk) g_listen.armed = true;
        return;
    }
    if (!vk) return;
    /* modifier keys report the generic code first; prefer the left/right one */
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
        static const int lr[3][2] = {{VK_LSHIFT, VK_RSHIFT}, {VK_LCONTROL, VK_RCONTROL}, {VK_LMENU, VK_RMENU}};
        int g = vk == VK_SHIFT ? 0 : vk == VK_CONTROL ? 1 : 2;
        vk = (GetAsyncKeyState(lr[g][1]) & 0x8000) ? lr[g][1] : lr[g][0];
    }
    hostopt *o = &g_hostopt;
    char nb[24];
    /* Esc cancels, except for an action whose default has Esc (Start): there
     * it binds, so a cleared Esc can be put back (F1 or another page cancels) */
    if (vk == VK_ESCAPE && !kbm_bind_has(game_kbm_defaults()[g_listen.action], VK_ESCAPE)) {
        listen_cancel();
        note("Binding unchanged");
        return;
    }
    if (kbm_key_reserved(vk)) {
        note("%s is reserved (F1 Settings, F5/F9 save states, F12 bug report)", kbm_key_name(vk, nb, sizeof nb));
        g_listen.armed = false;
        return;
    }
    int a = g_listen.action;
    for (int i = 0; i < KA_COUNT; i++)
        if (i != a && kbm_bind_has(o->kb[i], vk)) {
            o->kb[i] = kbm_bind_remove(o->kb[i], vk);
            note("%s moved here from \"%s\"", kbm_key_name(vk, nb, sizeof nb), game_kbm_label(i));
        }
    int packed = kbm_bind_remove(o->kb[a], vk), n = 0;
    while (n < KBM_SLOTS && kbm_bind_get(packed, n)) n++;
    int slot = g_listen.slot < n ? g_listen.slot : n;
    if (slot >= KBM_SLOTS) slot = KBM_SLOTS - 1;
    o->kb[a] = kbm_bind_set(packed, slot, vk);
    listen_cancel();
    changed();
}

/* a key binding row: the action, then its three slots.  The cursor (Left /
 * Right) picks a slot, A / Enter listens for a key there, X / Delete clears
 * it; the mouse: click a slot to listen, right-click to clear */
static void key_row(int a) {
    hostopt *o = &g_hostopt;
    char id[96];   /* the longest label and its ##key suffix (48 cut the context label's suffix) */
    snprintf(id, sizeof id, "%s##key%d", game_kbm_label(a), a);
    row_info ri;
    row_begin(id, ri, RK_KEYS,
              "Pick a slot, then press a key or a mouse button for this action. Esc cancels (for Start it binds Esc). "
              "X on the pad, Delete or a right-click clears a slot.",
              "A key taken for one action is removed from any other. F1, F5, F9 and F12 are reserved.", 0, nullptr);
    row_label(ri, id, fpx(16.f));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float sw = fpx(118.f), sh = fminf(fpx(30.f), ri.r.GetHeight() - fpx(6.f)), gap = fpx(8.f), xr = ri.r.Max.x - fpx(16.f);
    float y0 = floorf((ri.r.Min.y + ri.r.Max.y - sh) * 0.5f);
    int hit = -1;
    for (int s = 0; s < KBM_SLOTS; s++) {
        float x0 = xr - (float)(KBM_SLOTS - s) * sw - (float)(KBM_SLOTS - 1 - s) * gap;
        ImRect r(ImVec2(x0, y0), ImVec2(x0 + sw, y0 + sh));
        if (r.Contains(ri.mouse) && (ri.hov || ri.clicked || ri.rclicked)) {
            hit = s;
            if (g_nav.mouse_moved || ri.clicked || ri.rclicked) g_nav.slot = s;
        }
        int vk = kbm_bind_get(o->kb[a], s);
        bool listening = g_listen.action == a && g_listen.slot == s;
        bool cur = ri.sel && g_nav.slot == s;
        char nb[24];
        const char *t = listening ? "press a key..." : vk ? kbm_key_name(vk, nb, sizeof nb) : "-";
        dl->AddRectFilled(r.Min, r.Max, listening ? k_accent : C_RAISED, fpx(5.f));
        if (cur && !listening) dl->AddRect(r.Min, r.Max, k_accent, fpx(5.f), 0, fmaxf(1.5f, 2.f * g_u));
        float fs = fpx(14.f);
        ImVec2 ts = text_size(g_f_body, fs, t);
        dl->PushClipRect(r.Min, r.Max, true);
        dl->AddText(g_f_body, fs, ImVec2(floorf(r.Min.x + (sw - ts.x) * 0.5f), floorf(r.Min.y + (sh - ts.y) * 0.5f)),
                    listening ? C_ONACC : vk ? C_TEXT : C_DIM, t);
        dl->PopClipRect();
    }
    if (g_nav.slot < 0 || g_nav.slot >= KBM_SLOTS) g_nav.slot = 0;
    int slot = g_nav.slot;
    bool listen = false, clear = false;
    if (ri.keys) {
        if (g_nav.left && g_nav.slot > 0) g_nav.slot--;
        if (g_nav.right && g_nav.slot < KBM_SLOTS - 1) g_nav.slot++;
        listen = g_nav.act;
        clear = g_nav.alt;
        slot = g_nav.slot;
    }
    if (ri.clicked) {
        listen = true;
        slot = hit >= 0 ? hit : g_nav.slot;
    }
    if (ri.rclicked && hit >= 0) {
        clear = true;
        slot = hit;
    }
    if (listen) {
        g_listen.action = a;
        g_listen.slot = slot;
        g_listen.armed = false;
    } else if (clear) {
        int vk = kbm_bind_get(o->kb[a], slot);
        if (vk) {
            o->kb[a] = kbm_bind_remove(o->kb[a], vk);
            changed();
        }
    }
}

static void keyboard_mouse_section() {
    hostopt *o = &g_hostopt;
    section("KEYBOARD AND MOUSE");
    kbm_status ks;
    kbm_get_status(&ks);
    opt_infof(C_MUTED, "Mouse: %s. In fullscreen the mouse is captured (hidden, kept in the window) as soon as you play "
                       "with the keys or move the mouse; in a window, click in the game. Esc (windowed), the menu or "
                       "switching windows lets it go.",
              ks.captured ? "captured" : ks.engaged ? "captured (paused)" : "free");
    opt_slider("Mouse sensitivity", &o->mouse_sens, 1, 200, 5, 1, "%.0f", nullptr, "mouse_sensitivity",
               "How far the camera turns for a mouse movement. Mouse look turns the right-stick camera and, in first "
               "person, the free look: both need their option on (Enhanced has them).",
               "40 is 0.088 degrees a count.");
    opt_toggle("Invert mouse up / down", &o->mouse_invert_y, "mouse_invert_y", "Moving the mouse up looks down.");
    listen_poll();
    for (int a = 0; a < KA_COUNT; a++) key_row(a);
    if (opt_button("Default keys", "",
                   hostopt_opt_unused("run_full_tilt")   /* a game without "Always run on full tilt" (D2) */
                       ? "Puts every key binding back to the default. WASD run at full tilt; hold Walk to walk. The pad "
                         "and the keyboard work together."
                       : "Puts every key binding back to the default. WASD run at full tilt; hold Walk to walk (stays a walk "
                         "with \"Always run on full tilt\"). The pad and the keyboard work together.")) {
        memcpy(o->kb, game_kbm_defaults(), sizeof o->kb);
        listen_cancel();
        changed();
    }
}

static void page_s_controls() {
    hostopt *o = &g_hostopt;
    /* the game's own camera, movement and menu rows (overlay_<game>.cpp) */
    if (ov_game_rows_get()->controls) ov_game_rows_get()->controls();
    section("RUMBLE");
    opt_slider("Rumble strength", &o->rumble, 0, 100, 5, 1, "%.0f%%", "off", "rumble",
               "How strongly the pad rumbles where the game uses the Jump Pack.");
    if (ov_game_rows_get()->rumble) ov_game_rows_get()->rumble();
    section("PAD BUTTONS");
    opt_infof(C_MUTED, "Pad: %s. The D-pad, the left stick and the triggers stay as they are.",
              g_host_pad.connected ? "connected" : "none");
    for (int i = 0; i < XB_COUNT; i++) {
        char id[48];
        snprintf(id, sizeof id, "Pad %s##map%d", hostopt_xb_names[i], i);
        /* the game's own LB at times (D2: the map on foot, lb_map; riding the
         * snowmobile LB is this mapping again, so the row stays open) */
        bool part = i == XB_LB && o->lb_map && game_ops()->pad_lb_game;
        if (opt_choice(id, &o->map[i], hostopt_dcb_names, DCB_COUNT, nullptr,
                       part ? "Where LB opens the map (Controls: LB: map) it is the game's own button; elsewhere "
                              "(riding the snowmobile) it presses this."
                            : "The Dreamcast button this pad button presses (none: nothing).",
                       "Back (View) is not a game button: it opens the quick menu."))
            changed();
    }
    if (opt_button("Default buttons", "", "Puts the pad's buttons back to the default: A, B, X, Y as on the Dreamcast, LB / RB "
                                          "as L / R, Start as Start.")) {
        static const int def[XB_COUNT] = {DCB_A, DCB_B, DCB_X, DCB_Y, DCB_LTRIG, DCB_RTRIG, DCB_START, DCB_NONE, DCB_NONE};
        memcpy(o->map, def, sizeof def);
        changed();
    }
    opt_toggle("Quick save / load: Back + RB / LB", &o->pad_quick_chord, "pad_quick_chord",
               "Hold Back and press RB to quick save, LB to quick load, as F5 / F9 do. Back first, then the shoulder "
               "button; the game never sees it.",
               "Off: Back + RB / LB are free for Steam Input and other tools. Needs quick saves on (Saves).");
    keyboard_mouse_section();
    if (!ov_game_rows_get()->own_freecam_mode && advanced("camera follow")) {
        static const char *const modes[] = {"Ease back", "Hold the offset"};
        if (opt_choice("When the follow resumes", &o->freecam_mode, modes, 2, "freecam_mode",
                       "When the game's camera takes over again: ease back behind the player, or keep the angle you set."))
            changed();
    }
}

static void page_s_audio() {
    hostopt *o = &g_hostopt;
    section("VOLUME");
    if (opt_slider("Master volume", &o->volume, 0, 100, 5, 1, "%.0f%%", nullptr, "volume",
                   "The volume of everything the game plays.",
                   "Music and sound effects share one mix in this build (no separate volumes yet)."))
        g_audio_volume_q15 = o->volume * 32768 / 100;
    if (opt_toggle("Menu sounds", &o->menu_sounds, "menu_sounds",
                   "Soft sounds when you move, choose and go back in these menus, taken from the game's own when its "
                   "files on the disc have them. They follow the master volume, a little below the game.",
                   "Menus only: never during play. Original: off."))
        ui_sound(UI_SND_SELECT);   /* switched on: heard at once (the row's own came before it was on) */
    if (game_ops()->cutscene_ff) {   /* a game that fast-forwards its cutscenes (gamedesc.h) */
        static const char *const k_ffa[2] = {"Muted", "On"};
        if (opt_choice("Sound while fast-forwarding", &o->ff_audio, k_ffa, 2, "ff_audio",
                       "While a cutscene is fast-forwarded, its sound is faded out, and faded back in when it ends. "
                       "On: you hear it as it runs, sped up and choppy.",
                       "The game itself is not changed: only what comes out of the speakers."))
            changed();
    }
    if (advanced("reverb, limiter")) {
        if (opt_toggle("Effect DSP (reverb)", &o->dsp, "dsp",
                       "The sound chip's effect processor runs the game's own reverb program, as on the Dreamcast. Off: "
                       "dry sound."))
            g_dsp_on = o->dsp;
        if (opt_toggle("Look-ahead limiter", &o->limiter, "audio_limiter",
                       game_text_get()->limiter_desc,
                       "Bit-exact whenever nothing is over full scale."))
            aica_set_limiter(o->limiter);
    }
}

static void page_s_gameplay() {
    hostopt *o = &g_hostopt;
    /* the game's own rows (overlay_<game>.cpp: D2's movies and items, Illbleed's spot hints) */
    if (ov_game_rows_get()->gameplay) ov_game_rows_get()->gameplay();
    section("LOADING");
    opt_toggle("Fast loading", &o->fast_loading, "fast_loading",
               "Disc reads finish at once. Off: the GD-ROM drive's own speed, as on the Dreamcast.");
}

static void page_s_access() {
    hostopt *o = &g_hostopt;
    opt_info("Assists change how the game plays. Presets never switch them on.", C_MUTED);
    static const char *const k_assist =
        "Changes how the game plays. The Original and Enhanced presets never switch it on, and bug reports record it; "
        "nothing is shown on the game screen.";
    const game_assist *ga;
    if (int na = game_assists(&ga)) {   /* the game's table (gamedesc.h; the quick menu's Assists column draws it too) */
        for (int i = 0; i < na; i++)
            if (opt_toggle_raw(ga[i].label, (*ga[i].value != 0) != (ga[i].shown_inverted != 0), ga[i].key, ga[i].desc,
                               k_assist, DF_GAMEPLAY)) {
                *ga[i].value = !*ga[i].value;
                changed();
            }
        return;
    }
    opt_toggle("Invincibility", &o->cheat_invincible, "cheat_invincible", "Your life stays at its maximum.", k_assist,
               DF_GAMEPLAY, true);
    opt_toggle("No bleeding", &o->cheat_no_bleed, "cheat_no_bleed",
               "Injuries never start the bleeding that drains your life until it is treated.", k_assist, DF_GAMEPLAY, true);
    opt_toggle("One-hit kills", &o->cheat_one_hit_kill, "cheat_one_hit_kill",
               "Any hit that does damage defeats an enemy. Bosses made of several parts need each part hit once. Hits the "
               "game blocks (armour, stagger) still don't count. Damage to you is unchanged.",
               k_assist, DF_GAMEPLAY, true);
    ImGui::BeginDisabled(!g_cheats_adrenaline_known);
    opt_toggle("Infinite adrenaline", &o->cheat_adrenaline, "cheat_adrenaline", "The adrenaline gauge stays full.", k_assist,
               DF_GAMEPLAY, true);
    ImGui::EndDisabled();
    opt_toggle("Pulse limit", &o->cheat_pulse, "cheat_pulse",
               "Your pulse never rises above the limit set below, so a racing heart cannot kill you.", k_assist,
               DF_GAMEPLAY, true);
    ImGui::BeginDisabled(!o->cheat_pulse);
    opt_slider("Pulse never above", &o->cheat_pulse_cap, 40, 200, 5, 1, "%.0f", nullptr, "cheat_pulse_cap",
               "The highest pulse the Pulse limit allows.", k_assist, DF_GAMEPLAY);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!g_cheats_monitor_known);
    opt_toggle("Free Horror Monitor use", &o->cheat_monitor, "cheat_monitor",
               "You carry the Horror Monitor in every stage, also before the graveyard and after an attraction takes it "
               "away: R then A opens its view. Its pick-ups still work. Turning it off keeps a monitor you found "
               "yourself.",
               k_assist, DF_GAMEPLAY, true);
    ImGui::EndDisabled();
    opt_toggle("Max money", &o->cheat_money, "cheat_money",
               "Your money stays at $99,999,999, the most the game allows: buy anything in the shops. It is kept topped up "
               "while on; switching it off leaves what you have.",
               k_assist, DF_GAMEPLAY, true);
}

static void page_s_saves() {
    hostopt *o = &g_hostopt;
    draw_memory_cards_section();   /* overlay_saves.cpp */
    section("QUICK SAVES");
    opt_toggle("Quick saves (F5 / F9)", &o->quick_saves, "quick_saves",
               "Save anywhere with F5 and load with F9. Shift+F9 loads the older quick saves (each F5 keeps the previous "
               "five, listed below).",
               "Off in Original, where you save only where the game lets you, as on the Dreamcast. The game's own saves "
               "(the memory card) work either way.");
    ImGui::BeginDisabled(!o->quick_saves);
    static const char *const k_ind[3] = {"Icon", "Text", "Off"};
    if (opt_choice("Quick save / load indicator", &o->save_indicator, k_ind, 3, "save_indicator",
                   game_text_get()->indicator_desc,
                   "A save or load that fails always says so in text. The icon is read from your copy of the game; "
                   "if it cannot be found, the text shows instead."))
        changed();
    ImGui::EndDisabled();
    section("QUICK-SAVE BACKUPS");
    int shown_n = 0;
    char dir[1100] = "";
    ImGui::BeginDisabled(!o->quick_saves);
    for (int k = 1; k <= SS_QUICK_BACKUPS; k++) {
        char path[1100];
        sh4rt_ss_quick_backup_path(k, path, sizeof path);
        if (k == 1) {
            snprintf(dir, sizeof dir, "%s", path);
            char *s = strrchr(dir, '\\'), *s2 = strrchr(dir, '/');
            if (s2 > s) s = s2;
            if (s) *s = 0;
        }
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) continue;
        SYSTEMTIME st;
        FILETIME lt;
        FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt);
        FileTimeToSystemTime(&lt, &st);
        char id[48], when[48];
        snprintf(id, sizeof id, "Backup %d##bk%d", k, k);
        snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                 st.wSecond);
        shown_n++;
        if (opt_button(id, when,
                       "Loads this older quick save (1 is the one before the latest F5). Settings closes and the game goes "
                       "on from there.",
                       "Shift+F9 steps through them in play.") &&
            sh4rt_ss_quick_allowed()) {
            sh4rt_ss_request(1, path, 0);
            note("Loading quick-save backup %d", k);
            g_close_req = true;
        }
    }
    ImGui::EndDisabled();
    if (!shown_n) opt_info("None yet: each F5 keeps the previous quick save here.");
    else if (!o->quick_saves) opt_info("Quick saves are off: switch them on above to load these.", C_WARN);
    section("FILES");
    draw_saves_folder_button();   /* overlay_saves.cpp */
    const char *ini = hostopt_ini_path();
    opt_infof(C_MUTED, "Settings: %s", ini[0] ? ini : "not saved (ILLBLEED_INI=none)");
    if (dir[0]) opt_infof(C_MUTED, "Quick saves: %s", dir);
}

/* a line of the key list: the keys, then what they do */
static void help_key(const char *keys, const char *what) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float fs = fpx(14.5f), x = fpx(16.f), kw = fpx(190.f), w = ImGui::GetContentRegionAvail().x - x - kw - fpx(16.f);
    dl->AddText(g_f_bold, fpx(13.5f), ImVec2(p.x + x, p.y + fpx(1.f)), C_TEXT, keys);
    ImVec2 ts = text_size(g_f_body, fs, what, w);
    dl->AddText(g_f_body, fs, ImVec2(p.x + x + kw, p.y), C_TEXT2, what, nullptr, w);
    ImGui::Dummy(ImVec2(1.f, ts.y + fpx(7.f)));
}

static void page_s_help() {
    section("REPORT A PROBLEM");
    opt_info("Something wrong? A bug report collects what is needed to look into it: a screenshot, the last two seconds "
             "of pictures shown (small), a save state of this moment, the log, your system (Windows, CPU, GPU and driver, "
             "displays, controllers), your settings and your controller input since a recent save state (one you saved or loaded, or one the game "
             "keeps in memory every minute; up to 10 minutes, with a copy of that state, so the moments before the problem can be played again). Nothing is "
             "uploaded by the game, and your user name is removed from paths.",
             C_TEXT2, 15.f);
    opt_toggle("Keep the last 2 seconds of pictures", &g_hostopt.bugreport_strip, "bugreport_strip",
               "A flash or a wrong picture that lasts one frame is gone by the time you press F12; with this on the "
               "report shows the last 2 seconds as they reached the screen (small pictures, in strip.png).",
               "Uses about 37 MB of memory while on.");
    opt_toggle("Include a save state in the zip", &g_hostopt.bugreport_state, "bugreport_savestate",
               "A save state of the moment lets the problem be looked at exactly as you saw it. It is always kept in the "
               "report's folder, with the save state where the replay starts; this puts them in the "
               "zip as well (both together are about 35 MB; if the zip would pass 25 MB, only the first). Also for F12.",
               "Send such a zip privately: it contains game memory. Never attach it to a public issue.");
    bool busy = bugreport_busy() != 0;
    char dir[1024];
    bugreport_dir(dir, sizeof dir);
    char where[1100];
    snprintf(where, sizeof where, "Reports go to %s", dir);
    ImGui::BeginDisabled(busy);
    if (opt_button("Create bug report (F12)", busy ? "writing..." : "",
                   game_text_get()->issue_repo
                       ? "Writes a report: a folder and a zip of it. Answer the three questions (in report.txt or on the issue "
                         "form) and send the zip."
                       : "Writes a report: a folder and a zip of it. Answer the three questions in report.txt and send the zip.",
                   where))
        bugreport_request("Settings");
    ImGui::EndDisabled();
    static char zip[1100], url[BUGREP_URL_MAX + 64];
    if (!busy && bugreport_last(zip, sizeof zip, url, sizeof url)) {
        opt_infof(C_MUTED, "Last report: %s", zip);
        if (url[0]) {
            /* opens the browser only on this action */
            if (opt_button("Open a bug report on GitHub", "",
                           "Opens the issue form in your browser, prefilled with your version and system: attach the zip "
                           "there.")) {
                if (bugreport_open_issue()) note("Opened the issue form in your browser: attach %s there", zip);
                else note("Could not open the browser: send %s as README.md describes", zip);
            }
        } else {
            opt_info("Send this zip to whoever gave you this build (README.md: Reporting bugs).");
        }
    }
    draw_updates_section();   /* overlay_updates.cpp */
    section("KEYS AND BUTTONS");
    help_key("Back (View)  /  Esc", "The quick menu: resume, quick save / load, brightness, volume, camera, assists, all settings. "
                                    "In it, X quick saves and Y opens Quick load. "
                                    "The game is paused while it is open; Back, B or Esc closes it. In a cutscene or a "
                                    "movie Esc fast-forwards or skips it instead (when those options are on).");
    help_key("F1", "Settings. The game is paused while it is open; F1, Back or B closes it.");
    help_key("LB / RB  (Shift+Tab / Tab)", "In Settings: the tab on the left / right.");
    help_key("F5  /  F9", "Quick save / quick load (Settings > Saves).");
    help_key("Shift+F9", "Load the older quick saves.");
    help_key("F12", "Create a bug report.");
    help_key("Alt+Enter", "Window / fullscreen.");
    help_key("L  or  R3", "Re-centre the camera (R3: click the right stick in); in the first-person free look R3 re-centres "
                          "the look.");
    if (ov_game_rows_get()->help_keys) ov_game_rows_get()->help_keys();   /* the game's own (D2: the quick turn) */
    help_key("A+B+X+Y, then Start", "Back to the title screen. During the opening movies and on PRESS START BUTTON it "
                                     "closes the game instead, as the Dreamcast went back to its own menu there.");
    help_key("Start  /  T", "In Settings: Title screen, back to the title screen (asks first; progress since your last "
                            "save is lost).");
    help_key("Y  /  Q", "In Settings: Quit game (asks first).");
    help_key("Enter  /  left click", "On the title screen: Start (PRESS START BUTTON), as P is.");
    help_key("Back + another button", "A shortcut chord (Steam Input, Windows): the menu closes again at once. Back + RB / LB: quick save / "
                                       "load, with that option on (Settings > Controls).");
    section("FILES");
    const char *ini = hostopt_ini_path();
    opt_infof(C_MUTED, "Settings: %s", ini[0] ? ini : "not saved (ILLBLEED_INI=none)");
    /* the plain notice (gamedesc.h game_text; STILLBLEED's: the same words as
     * setup's first screen, tools/setup/util.h STILLBLEED_NOTICE, the README and DISCLAIMER.md) */
    const char *notice = game_text_get()->notice;
    static const char k_licence[] = "Licence: MIT. See LICENSE and THIRD_PARTY_NOTICES.md in the install folder.";
    section("ABOUT");
    opt_text(game_text_get()->product, stillbleed_version[0] ? stillbleed_version : "unknown version",
             notice, k_licence);
    opt_info(notice, C_TEXT2);
    opt_info(k_licence, C_MUTED);
    /* developer mode: a plain switch under the advanced options (owner,
     * v0.7.28: the Back + L x5 pad combo was clunky; it is gone) */
    if (advanced("developer mode")) {
        bool dv = hostopt_developer();
        if (opt_toggle_raw("Developer mode", dv, "developer_menu",
                           "Adds a Developer section at the end of this list and opens the developer menu with Shift+F1: "
                           "performance readout, save states, game state, free camera internals.",
                           "For testing and bug hunting; nothing in it is needed to play.")) {
            /* saved at once, except while a display change waits for Keep: then
             * with the rest when Settings closes (the kept or reverted display
             * values with it), or at exit (overlay_save_if_dirty: the old ones) */
            bool on;
            if (g_revert.pending) {
                on = hostopt_developer_set_unsaved(!dv) != 0;
                g_dirty = true;
            } else {
                on = hostopt_developer_set(!dv) != 0;
            }
            note(on ? "Developer mode on: the Developer section is at the end of the list" : "Developer mode off");
        }
    }
}

/* Settings > Developer (developer mode): the developer menu's pages */
static void draw_page(int menu, int page);
static void page_s_dev() {
    ImGui::TextDisabled("Developer tools (Shift+F1 opens them on their own, without pausing the game).");
    if (ImGui::BeginTabBar("devsub")) {
        for (int i = 0; i < D_COUNT; i++) {
            if (ImGui::BeginTabItem(k_dpages[i])) {
                draw_page(MENU_DEV, i);
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
}

/* ================= developer menu (Shift+F1, the Developer tab) ================= */

static void page_d_perf() {
    hostopt *o = &g_hostopt;
    bool vk = pvr_renderer_is_vulkan() && pvr_vk_scale() > 0;
    ImGui::SeparatorText("Readout");
    check("Show performance readout", &o->perf, "perf");
    check("Show frame-time graph", &o->frame_graph, "frame_graph");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Host time per vblank: SH-4, render, AICA, other, and the pacing wait,\n"
                          "against the 16.7 ms field budget; audio underruns since start.\n"
                          "Does not change the game.");
    ImGui::Text("Renderer: %s", vk ? "Vulkan" : "software");
    if (vk) { ImGui::SameLine(); ImGui::TextDisabled("(%s)", pvr_vk_device_name()); }
    ImGui::Text("%.1f vblank/s, %.1f renders/s, render %.2f ms, host %.1f ms per vblank (max %.1f)", g_fps, g_rps,
                g_render_avg, g_ms_avg, g_ms_max);
    ImGui::SeparatorText("Renderer internals");
    if (check("Per-pixel translucency sorting (OIT)", &o->oit, "oit")) pvr_set_oit(o->oit);
    if (check("Modifier volumes (character shadows)", &o->modvol, "modvol")) pvr_set_modvol(o->modvol);
    ImGui::SeparatorText("Audio internals");
    if (check("Look-ahead limiter (instead of hard clipping)", &o->limiter, "audio_limiter")) aica_set_limiter(o->limiter);
    if (check("Effect DSP (reverb)", &o->dsp, "dsp")) g_dsp_on = o->dsp;
    ImGui::SeparatorText("Scheduling");
    slider("Pacing spin (ms)", &o->pace_spin, 0, 16, "%d ms", "pace_spin");
    static const char *const prios[2] = {"Normal", "High"};
    if (ImGui::Combo("Priority", &o->priority, prios, 2)) changed();
    restart_tag();
}

static void slot_dir(char *d, size_t cap) {
    const char *dir = getenv("ILLBLEED_SAVESTATE_DIR");
    if (dir && *dir) { snprintf(d, cap, "%s", dir); return; }
    const char *vmu = getenv("ILLBLEED_VMU");
    char t[1024];
    if (vmu && *vmu) snprintf(t, sizeof t, "%s", vmu);
    else {
        GetModuleFileNameA(NULL, t, (DWORD)sizeof t);
        char *s = strrchr(t, '\\');
        size_t at = s ? (size_t)(s + 1 - t) : 0;
        snprintf(t + at, sizeof t - at, "saves\\x");
    }
    char *s = strrchr(t, '\\'), *s2 = strrchr(t, '/');
    if (s2 > s) s = s2;
    if (s) *s = 0;
    else snprintf(t, sizeof t, ".");
    snprintf(d, cap, "%s", t);
}

static void page_states() {
    char dir[1024];
    slot_dir(dir, sizeof dir);
    sh4rt_ss_old_names(dir);
    ImGui::SeparatorText("Slots");
    for (int i = 1; i <= 4; i++) {
        char path[1100];
        snprintf(path, sizeof path, "%s\\slot%d%s", dir, i, game_state_ext());
        ImGui::PushID(i);
        ImGui::Text("Slot %d", i);
        ImGui::SameLine(90.f * g_scale);
        if (ImGui::Button("Save") && sh4rt_ss_quick_allowed()) {
            CreateDirectoryA(dir, NULL);
            sh4rt_ss_request(0, path, 0);
            note("Saving slot %d at the next safe point", i);
        }
        ImGui::SameLine();
        WIN32_FILE_ATTRIBUTE_DATA fa;
        bool have = GetFileAttributesExA(path, GetFileExInfoStandard, &fa) != 0;
        ImGui::BeginDisabled(!have);
        if (ImGui::Button("Load") && sh4rt_ss_quick_allowed()) {
            sh4rt_ss_request(1, path, 0);
            note("Loading slot %d", i);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (have) {
            SYSTEMTIME st;
            FILETIME lt;
            FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt);
            FileTimeToSystemTime(&lt, &st);
            ImGui::TextDisabled("%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        } else {
            ImGui::TextDisabled("empty");
        }
        ImGui::PopID();
    }
    ImGui::SeparatorText("Quick-save backups (each F5 keeps the previous quick save; Shift+F9 loads the next older)");
    for (int k = 1; k <= SS_QUICK_BACKUPS; k++) {
        char path[1100];
        sh4rt_ss_quick_backup_path(k, path, sizeof path);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) continue;
        ImGui::PushID(100 + k);
        ImGui::Text("Backup %d", k);
        ImGui::SameLine(90.f * g_scale);
        if (ImGui::Button("Load") && sh4rt_ss_quick_allowed()) {
            sh4rt_ss_request(1, path, 0);
            note("Loading quick-save backup %d", k);
        }
        ImGui::SameLine();
        SYSTEMTIME st;
        FILETIME lt;
        FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt);
        FileTimeToSystemTime(&lt, &st);
        ImGui::TextDisabled("%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        ImGui::PopID();
    }
    ImGui::Spacing();
    if (!g_hostopt.quick_saves) ImGui::TextColored(k_warn, "Quick saves are off (Settings > Saves): these buttons only say so.");
    ImGui::TextDisabled("F5 / F9 save / load the quick slot. States hold game RAM; they also load into later builds");
    ImGui::TextDisabled("unless the hardware-state layout changed (the build then says so and the game continues).");
    ImGui::TextDisabled("Folder: %s", dir);
}

static const char *cam_mode_name(int m) {
    static const char *const n[] = {"auto follow 1", "auto follow 2", "semi-auto follow 1", "semi-auto follow 2"};
    return m >= 0 && m < 4 ? n[m] : m == 4 ? "first-person look" : "forced by the game";
}

static void page_stats() {
    hostopt *o = &g_hostopt;
    game_stats s;
    cheats_read(g_sh4, &s);
    ImGui::SeparatorText("Game");
    ImGui::Text("Area %s  stage id 0x%08X  camera %d (%s)", cheats_area_name(g_sh4), s.stage_id, s.cam_mode,
                cam_mode_name(s.cam_mode));
    ImGui::Text("Character %d  scene %d  music %d  player free %d  position (%.1f, %.1f, %.1f)", s.character, s.in_scene,
                s.control, cheats_player_free(g_sh4), s.px, s.py, s.pz);
    if (s.monitor >= 0) ImGui::Text("Horror Monitor: %s", s.monitor ? "owned in this stage" : "not picked up");
    if (ImGui::BeginTable("chars", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("Life");
        ImGui::TableSetupColumn("Adrenaline");
        ImGui::TableSetupColumn("Pulse");
        ImGui::TableSetupColumn("Flags");
        ImGui::TableHeadersRow();
        for (int i = 0; i < GAME_NCHARS; i++) {
            const char_stats &c = s.ch[i];
            ImGui::TableNextRow();
            if (i == s.character) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(70, 60, 20, 160));
            ImGui::TableNextColumn(); ImGui::Text("%d", i);
            ImGui::TableNextColumn(); ImGui::Text("%.0f / %.0f", c.life, c.life_max);
            ImGui::TableNextColumn(); ImGui::Text("%.0f / %.0f", c.gauge, c.gauge_max);
            ImGui::TableNextColumn(); ImGui::Text("%.1f", c.pulse);
            ImGui::TableNextColumn(); ImGui::Text("%08X", c.flags);
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Assists (cheats) are in Settings > Assists.");
    traprumble_status ts;
    traprumble_get_status(&ts);
    ImGui::Text("Spot hint: %3.0f%%  motors %d/%d", ts.intensity * 100.f, ts.left, ts.right);
    ImGui::SameLine();
    if (ts.dist >= 0.f) ImGui::TextDisabled("(nearest monitor spot %.1f units, %d in range; %s)", ts.dist, ts.spots, ts.source ? ts.source : "");
    else ImGui::TextDisabled("(%s)", ts.source ? ts.source : "nothing near");
    (void)o;
}

static void page_camera() {
    hostopt *o = &g_hostopt;
    ImGui::SeparatorText("Right-stick camera internals (player options: Settings > Controls)");
    static const char *const modes[] = {"Ease back to the game's camera", "Hold the offset"};
    if (ImGui::Combo("When the follow resumes", &o->freecam_mode, modes, 2)) changed();
    freecam_status fs;
    freecam_get_status(&fs);
    ImGui::Text("Offset: yaw %+.0f deg, pitch %+.0f deg, distance x%.2f", fs.yaw * 57.29578f, fs.pitch * 57.29578f, fs.dist);
    ImGui::Text("State: %s", fs.active ? "moving the camera" : fs.why_off ? fs.why_off : "at the game's camera");
    if (ImGui::Button("Reset offset")) freecam_reset();
    ImGui::TextDisabled("Right stick: turn / tilt; hold the right stick in (RS) and push up/down: nearer/farther;\n"
                        "LT or an R3 click (right stick pressed and let go, not pushed) recentres. Inactive in the game's\n"
                        "forced camera modes and events.");
    game_stats s;
    cheats_read(g_sh4, &s);
    ImGui::Text("Game camera mode: %d (%s); D-pad up/down changes it in play.", s.cam_mode, cam_mode_name(s.cam_mode));
    ImGui::TextDisabled("First-person invert flips the stick the game reads only while its first-person view\n"
                        "is on (camera mode 4) and the player is in control.");
}

/* frame-time graph (frame_graph option): the last 240 vblanks' host records
 * (spg.c), one stacked bar each, with the field budget as a line */
static void draw_frame_graph(const ImGuiIO &io) {
    static hostprof_frame h[240];
    int n = hostprof_history(h, 240);
    float s = g_scale > 0.f ? g_scale : 1.f;
    float gw = 480.f * s, gh = 150.f * s, bw = gw / 240.f;
    ImGui::SetNextWindowPos(ImVec2(8.f, io.DisplaySize.y - 8.f), ImGuiCond_Always, ImVec2(0.f, 1.f));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##framegraph", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    double field = hostprof_field_ms();
    const float top_ms = (float)(field * 2.0);
    const ImU32 c_sh4 = IM_COL32(90, 150, 240, 255), c_ren = IM_COL32(240, 160, 60, 255), c_aica = IM_COL32(110, 200, 110, 255),
                c_oth = IM_COL32(180, 120, 220, 255), c_wait = IM_COL32(120, 120, 120, 110), c_line = IM_COL32(240, 70, 60, 255);
    float avg_work = 0.f, max_work = 0.f;
    for (int i = 0; i < n; i++) { avg_work += h[i].work; if (h[i].work > max_work) max_work = h[i].work; }
    if (n) avg_work /= (float)n;
    uint32_t ur = n ? h[n - 1].underruns : 0;
    ImGui::Text("%.1f vblank/s  %.1f renders/s  work %.1f ms (max %.1f)  underruns %u", g_fps, g_rps, avg_work, max_work, ur);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float k = gh / top_ms;
    float x = p.x + gw - bw * (float)n;
    for (int i = 0; i < n; i++, x += bw) {
        const hostprof_frame &f = h[i];
        float other = f.work - f.sh4 - f.render - f.aica;
        float seg[5] = {f.sh4, f.render, f.aica, other > 0.f ? other : 0.f, f.wait};
        const ImU32 col[5] = {c_sh4, c_ren, c_aica, c_oth, c_wait};
        float y = p.y + gh;
        for (int j = 0; j < 5; j++) {
            float y1 = y - seg[j] * k;
            if (y1 < p.y) y1 = p.y;
            if (y1 < y) dl->AddRectFilled(ImVec2(x, y1), ImVec2(x + bw, y), col[j]);
            y = y1;
        }
    }
    float yb = p.y + gh - (float)field * k;
    dl->AddLine(ImVec2(p.x, yb), ImVec2(p.x + gw, yb), c_line, 1.5f * s);
    dl->AddRect(p, ImVec2(p.x + gw, p.y + gh), IM_COL32(255, 255, 255, 60));
    ImGui::Dummy(ImVec2(gw, gh));
    ImGui::TextColored(ImColor(c_sh4), "SH-4");
    ImGui::SameLine(); ImGui::TextColored(ImColor(c_ren), "render");
    ImGui::SameLine(); ImGui::TextColored(ImColor(c_aica), "AICA");
    ImGui::SameLine(); ImGui::TextColored(ImColor(c_oth), "other");
    ImGui::SameLine(); ImGui::TextColored(ImColor(IM_COL32(170, 170, 170, 255)), "wait");
    ImGui::SameLine(); ImGui::TextColored(ImColor(c_line), "%.1f ms field", field);
    ImGui::End();
}

/* Where the toast goes: in the strip above the Horror Monitor, the game's
 * top HUD panel (SIGHT / HEARING / SMELL / SIXTH SENSE), whose outline starts
 * 37 lines down the 640x480 screen and spans x 31-610.  Nothing else of the
 * game is drawn up there (the life, pulse and adrenaline gauges, subtitles
 * and dialogue boxes are at the bottom; the map is its own screen).  The HUD
 * keeps its 4:3 size in the middle of the picture at every aspect ratio
 * (pvr_set_screen_frame), and the picture is fitted into the window as the
 * presenter does (pvr_vk.c: letterboxed to 4:3 x the widescreen factor), so
 * the game's 640x480 maps to the window here.  out: the strip's top, the
 * monitor's top, its centre x and its width, in window pixels. */
static void toast_strip(ImVec2 ds, float *top, float *bottom, float *cx, float *w) {
    float aspect = 4.f / 3.f * fmaxf(1.f, pvr_wide_factor());
    float dh = fminf(ds.x / aspect, ds.y);   /* the picture's height in the window */
    if (g_hostopt.integer_scale && ov_game_rows_get()->integer_scale) {   /* D2's integer scaling (pvr_vk.c) */
        int x, y, w, h;
        dm_present_rect((int)ds.x, (int)ds.y, aspect, 1, &x, &y, &w, &h);
        dh = (float)h;
    }
    float dy = (ds.y - dh) * 0.5f, k = dh / 480.f;   /* game pixels -> window pixels (the 4:3 HUD is dh high) */
    *top = dy;
    *bottom = dy + 37.f * k;
    *cx = ds.x * 0.5f;   /* the monitor is centred on the screen (x 31-610 of 640) */
    *w = (610.f - 31.f) * k;
}

/* A toast (note / overlay_message with Settings closed): a small dark rounded
 * box in the strip above the Horror Monitor (toast_strip), centred on it, the
 * first part ("Quick saved 17:06:22", up to the first ". " or ": ") in
 * orange, the rest below it in the text colour; red for a failure.  Fades in
 * and out; the text is the message's own (the checks match on it). */
static void draw_toast(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    double now = now_s();
    float a = (float)fmin(1.0, fmin((now - g_msg_t0) / 0.15, (g_msg_until - now) / 0.35));
    if (a <= 0.f) return;
    char main[512], rest[512] = "";
    snprintf(main, sizeof main, "%s", g_msg);
    char *c1 = strstr(main, ". "), *c2 = strstr(main, ": ");
    char *cut = c1 && c2 ? (c1 < c2 ? c1 : c2) : c1 ? c1 : c2;
    if (cut && cut[2]) {
        snprintf(rest, sizeof rest, "%s", cut + 2);
        cut[*cut == '.' ? 1 : 0] = 0;   /* "Enhanced settings." keeps its full stop, "...browser:" loses the colon */
    }
    char low[512];
    snprintf(low, sizeof low, "%s", g_msg);
    for (char *p = low; *p; p++) *p = (char)tolower((unsigned char)*p);
    bool bad = strstr(low, "cannot") || strstr(low, "could not") || strstr(low, "failed") || strstr(low, "error") ||
               strstr(low, "not loaded") ||
               strstr(low, "left as it was");   /* a memory card's staged change that failed (vmucards.c), whatever the reason */
    auto A = [a](ImU32 c, float k = 1.f) { return (c & 0x00FFFFFFu) | ((ImU32)((float)(c >> 24) * a * k + 0.5f) << 24); };
    /* about 80% of the v0.7.26 toast (17 / 14.5 px text, 20 x 12 padding) */
    float fs = fpx(13.5f), fs2 = fpx(11.5f), px = fpx(12.f), py = fpx(5.f), gap = fpx(1.f);
    float st, sb, scx, sw;
    toast_strip(ds, &st, &sb, &scx, &sw);
    float maxw = floorf(fminf(sw - 2.f * px, fpx(600.f)));
    ImVec2 s1 = text_size(g_f_head, fs, main, maxw), s2 = rest[0] ? text_size(g_f_body, fs2, rest, maxw) : ImVec2(0, 0);
    float w = fmaxf(s1.x, s2.x) + 2.f * px, h = s1.y + (rest[0] ? gap + s2.y : 0.f) + 2.f * py;
    /* the box ends a little above the monitor's top line; never above the picture */
    float y = fmaxf(st + fpx(3.f), sb - fpx(5.f) - h);
    ImVec2 p(floorf(scx - w * 0.5f), floorf(y));
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float r = fpx(7.f);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), A(C_PANEL, 0.85f), r);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), A(RGB_(0x26, 0x2A, 0x31)), r, 0, fmaxf(1.f, floorf(g_u)));
    if (bad) dl->AddRectFilled(ImVec2(p.x, p.y + r), ImVec2(p.x + fpx(2.f), p.y + h - r), A(C_RED));
    dl->AddText(g_f_head, fs, ImVec2(p.x + px, p.y + py), A(bad ? C_RED : k_accent), main, nullptr, maxw);
    if (rest[0])
        dl->AddText(g_f_body, fs2, ImVec2(p.x + px, p.y + py + s1.y + gap), A(C_TEXT), rest, nullptr, maxw);
}

/* The game stopped responding (pvr_display.c stopped_loop, watchdog.h): a
 * panel in the middle of the window over the last picture, until the window
 * closes.  The first part ("The game stopped responding") in red, the rest
 * below it. */
static char g_stopped_msg[1400];
extern "C" void overlay_stopped(const char *msg) {
    snprintf(g_stopped_msg, sizeof g_stopped_msg, "%s", msg ? msg : "");
    g_open = false;   /* Settings closed: nothing to change any more */
}
static void draw_stopped(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    char head[160], rest[1400] = "";
    snprintf(head, sizeof head, "%s", g_stopped_msg);
    char *cut = strstr(head, " - ");
    if (cut) {
        snprintf(rest, sizeof rest, "%s", g_stopped_msg + (cut - head) + 3);
        if (rest[0] >= 'a' && rest[0] <= 'z') rest[0] = (char)(rest[0] - 'a' + 'A');
        *cut = 0;
    }
    float fs = fpx(20.f), fs2 = fpx(14.f), px = fpx(22.f), py = fpx(16.f), gap = fpx(8.f);
    float maxw = floorf(fminf(ds.x * 0.8f, fpx(640.f)));
    ImVec2 s1 = text_size(g_f_head, fs, head, maxw), s2 = rest[0] ? text_size(g_f_body, fs2, rest, maxw) : ImVec2(0, 0);
    float w = fmaxf(fmaxf(s1.x, s2.x), maxw * 0.6f) + 2.f * px, h = s1.y + (rest[0] ? gap + s2.y : 0.f) + 2.f * py;
    ImVec2 p(floorf((ds.x - w) * 0.5f), floorf((ds.y - h) * 0.5f));
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float r = fpx(8.f);
    dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, 110));
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), (C_PANEL & 0x00FFFFFFu) | 0xF0000000u, r);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), C_RED, r, 0, fmaxf(1.f, floorf(g_u * 1.5f)));
    dl->AddText(g_f_head, fs, ImVec2(p.x + px, p.y + py), C_RED, head, nullptr, maxw);
    if (rest[0]) dl->AddText(g_f_body, fs2, ImVec2(p.x + px, p.y + py + s1.y + gap), C_TEXT, rest, nullptr, maxw);
}
/* The quick save / load indicator: the game's VMU save icon in a small dark
 * box with an orange (saved) or purple (loaded) frame, centred in the strip
 * above the Horror Monitor (toast_strip), fading in and out over
 * k_ind_secs; the frame beats once as it appears. */
static const float k_ind_box = 44.f;   /* the box, 720p px; the icon inside is 8 px less */
static void draw_save_icon(const ImGuiIO &io) {
    if (g_icon_rect < 0) return;
    double t = now_s() - g_ind_t0;
    float a = (float)fmax(0.0, fmin(1.0, fmin(t / 0.15, (k_ind_secs - t) / 0.4)));
    if (a <= 0.f) return;
    auto A = [a](ImU32 c, float k = 1.f) { return (c & 0x00FFFFFFu) | ((ImU32)((float)(c >> 24) * a * k + 0.5f) << 24); };
    float st, sb, scx, sw;
    toast_strip(io.DisplaySize, &st, &sb, &scx, &sw);
    float B = fpx(k_ind_box);
    float y = fmaxf(st + fpx(3.f), sb - fpx(5.f) - B);
    ImVec2 p(floorf(scx - B * 0.5f), floorf(y)), q(p.x + B, p.y + B);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImU32 frame = g_ind_kind == 2 ? RGB_(0x9C, 0x5C, 0xF0) : k_saved_frame;   /* purple loaded, orange saved */
    float r = fpx(6.f), bw = fmaxf(2.f, floorf(2.f * g_u));
    /* the beat: the frame thicker and a soft glow, once, over the first 0.5 s */
    float beat = t < 0.5 ? (float)sin(3.14159265 * t / 0.5) : 0.f;
    if (beat > 0.f)
        dl->AddRect(ImVec2(p.x - bw * 1.5f, p.y - bw * 1.5f), ImVec2(q.x + bw * 1.5f, q.y + bw * 1.5f), A(frame, 0.45f * beat),
                    r + bw * 1.5f, 0, bw * 2.f);
    dl->AddRectFilled(p, q, A(C_PANEL, 0.85f), r);
    float pad = fpx(4.f);
    dl->AddImage(io.Fonts->TexID, ImVec2(p.x + pad, p.y + pad), ImVec2(q.x - pad, q.y - pad), g_icon_uv0, g_icon_uv1,
                 A(IM_COL32(255, 255, 255, 255)));
    dl->AddRect(ImVec2(p.x + bw * 0.5f, p.y + bw * 0.5f), ImVec2(q.x - bw * 0.5f, q.y - bw * 0.5f), A(frame), r, 0,
                bw * (1.f + 0.5f * beat));
}

/* D2's skip indicators (d2_game.c, every pad poll): kind SKIP_HOLD while
 * Start is held for the cutscene fast-forward or the movie skip (fill: the
 * hold so far), SKIP_FORWARD while a scene is fast-forwarded, SKIP_COVER while
 * a screen the player is not to see runs unpaced (D2's change-disc screen
 * with the automatic swap): the window black, the ">>" on it. */
extern "C" void overlay_skip_indicator(int kind, float fill) {
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    double now = now_s();
    if (kind != g_skip_kind) {
        if (g_skip_kind == SKIP_NONE || now - g_skip_t >= 0.25) g_skip_t0 = now;   /* hold -> fast-forward: no new fade */
        g_skip_logged = 0;
    }
    g_skip_kind = kind;
    g_skip_fill = fill < 0.f ? 0.f : fill > 1.f ? 1.f : fill;
    g_skip_t = now;
}
/* the hold ring and ">>" not over our own pause (Settings, the quick menu, the
 * start screen: the game stands still there); the cover stays */
extern "C" int overlay_pauses(void);
static bool skip_live() {
    return g_skip_kind != SKIP_NONE && g_qpf.QuadPart && now_s() - g_skip_t < 0.25 &&
           (g_skip_kind == SKIP_COVER || !overlay_pauses());
}

/* A ">>" in the top-right corner of the game's picture (in a scene's top
 * letterbox bar), white with a dark outline as the game's own text: two of
 * D2's ">" glyphs (d2_glyph.c), else two drawn chevrons.  While Start is
 * held, a ring round it fills (the hold's progress) and the ">>" brightens;
 * fast-forwarding, the ring is gone and the ">>" pulses gently. */
static void draw_skip(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    float aspect = 4.f / 3.f * fmaxf(1.f, pvr_wide_factor());
    float dh = fminf(ds.x / aspect, ds.y), dw = dh * aspect;
    float k = dh / 480.f;   /* game pixels -> window pixels */
    double t = now_s() - g_skip_t0;
    bool hold = g_skip_kind == SKIP_HOLD;
    float a = (float)fmin(1.0, t / 0.12);
    float gh = 22.f * k, gw = gh * g_chev_aspect;   /* one glyph, 22 game lines high */
    float R = 26.f * k;                             /* the ring's radius */
    ImVec2 c(floorf((ds.x + dw) * 0.5f - 44.f * k), floorf((ds.y - dh) * 0.5f + 32.f * k));
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    if (g_skip_kind == SKIP_COVER) dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, 255));   /* under the ">>" */
    auto A = [](ImU32 col, float m) { return (col & 0x00FFFFFFu) | ((ImU32)((float)(col >> 24) * m + 0.5f) << 24); };
    const ImU32 white = IM_COL32(255, 255, 255, 255), dark = IM_COL32(0, 0, 0, 200);
    float glow = hold ? 0.45f + 0.55f * g_skip_fill : 0.8f + 0.2f * (float)(0.5 + 0.5 * cos(t * 2.0 * 3.14159265));
    if (hold) {   /* the ring: a dark track, the filled part white */
        float th = fmaxf(2.f, 4.f * k);
        dl->AddCircle(c, R, A(dark, a * 0.7f), 48, th + 2.f * fmaxf(1.f, k));
        if (g_skip_fill > 0.f) {
            float a0 = -1.5707963f, a1 = a0 + 6.2831853f * g_skip_fill;
            dl->PathArcTo(c, R, a0, a1, 4 + (int)(44.f * g_skip_fill));
            dl->PathStroke(A(white, a), 0, th);
        }
    }
    float ol = fmaxf(1.f, floorf(1.5f * k));   /* the outline's width */
    float step = gw * 0.62f;                    /* the second chevron overlaps the first */
    float x0 = c.x - (gw + step) * 0.5f, y0 = c.y - gh * 0.5f;
    for (int i = 0; i < 2; i++) {
        ImVec2 p(x0 + step * (float)i, y0), q(p.x + gw, p.y + gh);
        if (g_chev_rect >= 0) {
            static const float off[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
            for (int j = 0; j < 8; j++)
                dl->AddImage(io.Fonts->TexID, ImVec2(p.x + off[j][0] * ol, p.y + off[j][1] * ol),
                             ImVec2(q.x + off[j][0] * ol, q.y + off[j][1] * ol), g_chev_uv0, g_chev_uv1, A(dark, a * 0.8f));
            dl->AddImage(io.Fonts->TexID, p, q, g_chev_uv0, g_chev_uv1, A(white, a * glow));
        } else {   /* no glyph: a chevron of two strokes */
            ImVec2 pts[3] = {ImVec2(p.x + gw * 0.18f, p.y + gh * 0.08f), ImVec2(q.x - gw * 0.12f, p.y + gh * 0.5f),
                             ImVec2(p.x + gw * 0.18f, q.y - gh * 0.08f)};
            float th = fmaxf(2.f, 4.f * k);
            dl->AddPolyline(pts, 3, A(dark, a * 0.8f), 0, th + 2.f * ol);
            dl->AddPolyline(pts, 3, A(white, a * glow), 0, th);
        }
    }
    if (!g_skip_logged) {   /* once per kind (tests: by the frame, ILLBLEED_OVERLAY_TEST=badges) */
        g_skip_logged = 1;
        fprintf(stderr, "[overlay] skip indicator drawn: %s (%s)\n", hold ? "hold" : g_skip_kind == SKIP_COVER ? "cover" : "fast-forward",
                g_chev_rect >= 0 ? "the game's glyph" : "drawn chevrons");
    }
}

static void draw_badges(const ImGuiIO &io) {
    if (g_hostopt.frame_graph) draw_frame_graph(io);
    if (!g_open && toast_live()) draw_toast(io);
    if (!g_open && icon_live()) draw_save_icon(io);
    if (!g_open && skip_live()) draw_skip(io);
    /* No ASSISTS badge (removed after v0.7.15): assists are accessibility
     * options and never mark the game screen or its screenshots.  Settings
     * says "ASSISTS ON" (the header) and bug reports record them. */
    if (g_hostopt.perf) {
        ImGui::SetNextWindowPos(ImVec2(8.f, 8.f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.55f);
        ImGui::Begin("##perf", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::Text("%.1f fps (vblank)  %.1f renders/s", g_fps, g_rps);
        ImGui::Text("frame %.1f ms (max %.1f)  render %.2f ms", g_ms_avg, g_ms_max, g_render_avg);
        ImGui::End();
    }
}

static void draw_page(int menu, int page) {
    if (menu == MENU_SETTINGS) {
        switch (page) {
        case S_DISPLAY: page_s_display(); break;
        case S_CONTROLS: page_s_controls(); break;
        case S_AUDIO: page_s_audio(); break;
        case S_GAMEPLAY: page_s_gameplay(); break;
        case S_SAVES: page_s_saves(); break;
        case S_ACCESS: page_s_access(); break;
        case S_HELP: page_s_help(); break;
        case S_DEV: page_s_dev(); break;
        }
    } else {
        switch (page) {
        case D_PERF: page_d_perf(); break;
        case D_STATES: page_states(); break;
        case D_GAME: page_stats(); break;
        case D_CAMERA: page_camera(); break;
        }
    }
}

/* the top of a line of text in face f at size so that its capitals are
 * centred on cy */
static float ytop(ImFont *f, float size, float cy) {
    return floorf(cy + size * 0.36f - f->Ascent * size / f->FontSize);
}
/* word-wrapped text with a line height of lh times the size; returns its
 * height (dl null: only measures) */
static float text_wrapped(ImDrawList *dl, ImFont *f, float size, ImVec2 p, ImU32 col, const char *t, float wrap,
                          float lh = 1.4f) {
    const char *end = t + strlen(t);
    float y = p.y, step = floorf(size * lh);
    if (!*t) return 0.f;
    while (t < end) {
        const char *pe = (const char *)memchr(t, '\n', (size_t)(end - t));   /* '\n' starts a new line */
        if (!pe) pe = end;
        const char *e = f->CalcWordWrapPositionA(size / f->FontSize, t, pe, wrap);
        if (e == t) e = t + 1;
        if (dl) dl->AddText(f, size, ImVec2(floorf(p.x), floorf(y)), col, t, e);
        y += step;
        t = e;
        while (t < end && *t == ' ') t++;
        if (t < end && *t == '\n') t++;
    }
    return y - p.y;
}

/* everything a gameplay-changing option (an assist) is, for the notice: the
 * options as Settings opened, and their "set this session" flags */
static int *const k_assists[] = {&g_hostopt.cheat_invincible, &g_hostopt.cheat_no_bleed, &g_hostopt.cheat_one_hit_kill,
                                 &g_hostopt.cheat_adrenaline, &g_hostopt.cheat_pulse,    &g_hostopt.cheat_monitor,
                                 &g_hostopt.cheat_money,      &g_hostopt.cheat_no_encounters,
                                 &g_hostopt.cheat_infinite_ammo};
static const char *const k_assist_names[] = {"Invincibility", "No bleeding", "One-hit kills", "Infinite adrenaline",
                                             "Pulse limit", "Free Horror Monitor use", "Max money",
                                             "No random encounters", "Infinite ammo"};
enum { N_ASSISTS = (int)(sizeof k_assists / sizeof k_assists[0]) };
static hostopt g_open_snap;
static int g_open_flags[N_ASSISTS];
static bool g_open_dirty, g_notice_ok, g_notice_focus;
static int g_notice_sel;
static int snap_of(int i) { return *(int *)((char *)&g_open_snap + ((char *)k_assists[i] - (char *)&g_hostopt)); }
static void notice_snapshot() {
    memcpy(&g_open_snap, &g_hostopt, sizeof g_hostopt);   /* bytes, padding too: notice_answer compares them */
    g_open_dirty = g_dirty;
    for (int i = 0; i < N_ASSISTS; i++) g_open_flags[i] = hostopt_session_flag(k_assists[i]);
}
/* assists switched on since Settings opened */
static int assists_newly_on() {
    int n = 0;
    for (int i = 0; i < N_ASSISTS; i++) n += !snap_of(i) && *k_assists[i];
    return n;
}
static void set_open(bool open);
/* the notice answered: keep, or put back what was newly switched on (and
 * nothing new is saved when that was all), then Settings closes */
static void notice_answer(bool keep) {
    if (!g_confirm) return;
    g_confirm = false;
    ui_sound(keep ? UI_SND_SELECT : UI_SND_BACK);
    if (!keep) {
        for (int i = 0; i < N_ASSISTS; i++)
            if (!snap_of(i) && *k_assists[i]) {
                *k_assists[i] = 0;
                hostopt_session_restore(k_assists[i], g_open_flags[i]);
            }
        if (!memcmp(&g_open_snap, &g_hostopt, sizeof g_hostopt)) g_dirty = g_open_dirty;
        note("Assists undone");
    }
    fprintf(stderr, "[overlay] gameplay notice: %s\n", keep ? "kept" : "undone");
    bool back = g_qm_return;   /* Settings came from the quick menu and B / Esc closed it */
    g_notice_ok = true;
    set_open(false);
    g_notice_ok = false;
    if (back && !g_open) qm_open();
}

/* this frame's keys for the rows (allowed: the Settings rows own them) */
static void nav_input(bool allowed) {
    ImGuiIO &io = ImGui::GetIO();
    g_nav.up = g_nav.down = g_nav.left = g_nav.right = g_nav.act = g_nav.alt = false;
    ImVec2 mp = io.MousePos;
    g_nav.mouse_moved = (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f) ||
                        (ImGui::IsMousePosValid(&mp) && !ImGui::IsMousePosValid(&io.MousePosPrev));
    if (!allowed) return;
    auto P = [](ImGuiKey k, bool rep) { return ImGui::IsKeyPressed(k, rep); };
    g_nav.up = P(ImGuiKey_UpArrow, true) || P(ImGuiKey_GamepadDpadUp, true) || P(ImGuiKey_GamepadLStickUp, true);
    g_nav.down = P(ImGuiKey_DownArrow, true) || P(ImGuiKey_GamepadDpadDown, true) || P(ImGuiKey_GamepadLStickDown, true);
    g_nav.left = P(ImGuiKey_LeftArrow, true) || P(ImGuiKey_GamepadDpadLeft, true) || P(ImGuiKey_GamepadLStickLeft, true);
    g_nav.right = P(ImGuiKey_RightArrow, true) || P(ImGuiKey_GamepadDpadRight, true) || P(ImGuiKey_GamepadLStickRight, true);
    g_nav.act = P(ImGuiKey_Enter, false) || P(ImGuiKey_KeypadEnter, false) || P(ImGuiKey_Space, false) ||
                P(ImGuiKey_GamepadFaceDown, false);
    g_nav.alt = P(ImGuiKey_Backspace, false) || P(ImGuiKey_Delete, false) || P(ImGuiKey_GamepadFaceLeft, false);
}

/* the description panel: the selected row's name, what it does, a note */
static void draw_desc(ImDrawList *dl, ImRect r, bool side) {
    dl->AddRectFilled(r.Min, r.Max, C_DESC);
    if (side) dl->AddLine(r.Min, ImVec2(r.Min.x, r.Max.y), C_LINE);
    else dl->AddLine(r.Min, ImVec2(r.Max.x, r.Min.y), C_LINE);
    dl->PushClipRect(r.Min, r.Max, true);
    float p = fpx(side ? 21.f : 17.5f), w = r.GetWidth() - 2.f * p, ls = 1.4f;
    float x = r.Min.x + p, y = r.Min.y + p, w1 = side ? w : floorf(w * 0.56f);
    y += text_wrapped(dl, g_f_head, fpx(18.f), ImVec2(x, y), k_accent, g_desc.title, w1, 1.25f) + fpx(6.f);
    y += text_wrapped(dl, g_f_body, fpx(15.f), ImVec2(x, y), C_TEXT2, g_desc.body, w1, ls);
    /* the notes: under the text beside, or in a second column below */
    float x2 = side ? x : x + w1 + p, w2 = side ? w : w - w1 - p, y2 = side ? y + fpx(7.5f) : r.Min.y + p;
    if (g_desc.note[0]) y2 += text_wrapped(dl, g_f_body, fpx(14.f), ImVec2(x2, y2), C_MUTED, g_desc.note, w2, ls) + fpx(6.f);
    if (g_desc.flags & DF_RESTART)
        y2 += text_wrapped(dl, g_f_body, fpx(14.f), ImVec2(x2, y2), C_WARN, "Applies the next time the game starts.", w2) + fpx(6.f);
    if (g_desc.env) y2 += text_wrapped(dl, g_f_body, fpx(13.5f), ImVec2(x2, y2), C_DIM, k_desc_env, w2) + fpx(6.f);
    /* DF_GAMEPLAY rows (the assists) carry no extra box: the note above
     * says so, and closing Settings asks (the gameplay notice) */
    (void)y2;
    dl->PopClipRect();
}

/* the footer's button hints: caps ("LB|RB": two) and what they do; returns
 * the x after it */
static float hint(ImDrawList *dl, float x, float cy, const char *caps, const char *what, ImU32 col) {
    char b[32];
    snprintf(b, sizeof b, "%s", caps);
    float ch = fpx(22.f);
    for (char *c = strtok(b, "|"); c; c = strtok(nullptr, "|")) x += keycap(dl, ImVec2(x, floorf(cy - ch * 0.5f)), c) + fpx(4.f);
    float fs = fpx(14.f);
    x += fpx(4.f);
    if (dl) dl->AddText(g_f_body, fs, ImVec2(x, ytop(g_f_body, fs, cy)), col, what);
    return x + text_size(g_f_body, fs, what).x;
}

static const char *const k_close_id = "Close (F1 / Back)";   /* the footer's close hint (the click tests' name for it) */
static const char *const k_quit_id = "Quit game";            /* the footer's Quit hint (the click tests' name for it) */
static const char *const k_title_id = "Title screen";        /* the footer's Title screen hint (the click tests' name) */

/* Settings' Quit game: the question first (Cancel selected), then the same
 * exit as the start screen's Quit and the window's close (WM_CLOSE: the
 * settings saved, the exit handlers write the memory cards and the log) */
static void quit_open() {
    if (g_quit_ask || g_confirm || g_title_ask) return;
    g_quit_ask = true;
    g_quit_sel = 1;
    g_quit_focus = true;
    ui_sound(UI_SND_SELECT);
    listen_cancel();
    fprintf(stderr, "[overlay] quit: asking\n");
}
static void quit_answer(bool quit) {
    if (!g_quit_ask) return;
    g_quit_ask = false;
    ui_sound(quit ? UI_SND_SELECT : UI_SND_BACK);
    fprintf(stderr, "[overlay] quit: %s\n", quit ? "quitting" : "cancelled");
    if (!quit) return;
    if (g_hwnd) PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
    else g_quit_headless = true;   /* tests: clicks_vblank exits as the window's close does */
}

/* Settings' Title screen (Start on the pad, T on the keyboard, a click):
 * the question first (Cancel selected), then Settings closes and the game's
 * own soft reset is pressed for the player (titlereset.h).  Not offered
 * over the start screen (no game yet); greyed during the boot sequence and
 * on the title screens (there the reset would quit the game, as the
 * Dreamcast's went back to its menu) and while one is running. */
static bool title_shown() {
    return (g_menu == MENU_SETTINGS || g_qm) && !g_start && !g_prompt && game_ops()->title_reset;
}
static void qm_close(bool quiet);
static int title_why() { return titlereset_unavailable(g_sh4); }
static void title_open() {
    if (g_quit_ask || g_confirm || g_title_ask || !title_shown()) return;
    int why = title_why();
    if (why != TR_OK) {
        ui_sound(UI_SND_DENY);
        note(why == TR_BUSY ? "Already going back to the title screen"
                            : "Title screen: not during the opening or on the title screens");
        fprintf(stderr, "[overlay] return to title: not available (%s)\n",
                why == TR_BUSY ? "already running" : "the boot sequence or the title");
        return;
    }
    g_title_ask = true;
    g_title_sel = 1;
    g_title_focus = true;
    ui_sound(UI_SND_SELECT);
    listen_cancel();
    fprintf(stderr, "[overlay] return to title: asking\n");
}
static void title_answer(bool go) {
    if (!g_title_ask) return;
    g_title_ask = false;
    ui_sound(go ? UI_SND_SELECT : UI_SND_BACK);
    fprintf(stderr, "[overlay] return to title: %s\n", go ? "confirmed" : "cancelled");
    if (!go) return;
    /* Settings closes first (its changes saved; an assist switched on in
     * this visit is kept without the gameplay notice, as Quit does), then
     * the game runs on and gets the reset combination */
    g_notice_ok = true;
    g_qm_return = false;
    set_open(false);
    g_notice_ok = false;
    if (g_qm) qm_close(false);   /* the quick menu's Title screen */
    titlereset_request(g_sh4);
}

static bool g_snd_fresh;   /* Settings has just opened (set_open): its first section plays no MOVE */
/* a dialog's or screen's cursor moved by a key: the MOVE sound */
static void sel_to(int *sel, int v) {
    if (*sel == v) return;
    *sel = v;
    ui_sound(UI_SND_MOVE);
}
static void draw_menu(const ImGuiIO &io, bool focus) {
    ImVec2 ds = io.DisplaySize;
    hostopt *o = &g_hostopt;
    bool dev = g_menu == MENU_DEV;
    int np = npages(g_menu);
    /* the section: LB / RB, Tab / Shift+Tab, a click on a tab, tests (g_page_set) */
    bool page_changed = false;
    if (g_page_set >= 0) {
        int want = g_page_set < np ? g_page_set : 0;
        g_page_set = -1;
        if (want != g_page) {
            if (!dev && g_page >= 0 && g_page < S_COUNT) g_nav.page_sel[g_page] = g_nav.sel;
            g_page = want;
            g_nav.sel = dev ? 0 : g_nav.page_sel[g_page];
            page_changed = true;
        }
    }
    if (g_page < 0 || g_page >= np) g_page = 0;
    bool legacy = dev || g_page == S_DEV;   /* the developer pages: ImGui's own widgets */
    bool allowed = !legacy && !g_confirm && !g_quit_ask && !g_title_ask && g_listen.action < 0 &&
                   !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    nav_input(allowed);
    if (allowed && !io.KeyCtrl && !io.KeyAlt) {   /* the keyboard's sections */
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) g_page_set = (g_page + (io.KeyShift ? np - 1 : 1)) % np;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown, false)) g_page_set = (g_page + 1) % np;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp, false)) g_page_set = (g_page + np - 1) % np;
    }
    if (page_changed && !g_snd_fresh) ui_sound(UI_SND_MOVE);   /* another section (not the one it opened on) */
    g_snd_fresh = false;
    if (!dev) {
        if (!page_changed && g_nav.prev_count > 0 && g_nav.sel >= g_nav.prev_count) g_nav.sel = g_nav.prev_count - 1;
        int sel0 = g_nav.sel;
        if (g_nav.up) {
            if (g_nav.sel > 0) g_nav.sel--;
            else if (g_nav.sel == 0) {
                g_nav.sel = -1;
                g_nav.hsel = o->preset == PRESET_ENHANCED ? 1 : 0;
            }
            g_nav.scroll = true;
        }
        if (g_nav.down) {
            if (g_nav.sel < 0) g_nav.sel = 0;
            else if (g_nav.sel < g_nav.prev_count - 1) g_nav.sel++;
            g_nav.scroll = true;
        }
        if (page_changed) g_nav.scroll = true;
        if (g_nav.sel != sel0 && !page_changed) ui_sound(UI_SND_MOVE);   /* Up / Down to another row */
    }
    /* the game behind, dimmed (the Shift+F1 menu less: its readouts are live) */
    if (!g_start) ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ds, dev ? IM_COL32(6, 7, 9, 130) : IM_COL32(8, 8, 10, 224));
    float aspect = ds.x / fmaxf(ds.y, 1.f);
    float pw = floorf(aspect > 1.5f ? fminf(ds.x * 0.9125f, ds.y * 1.78f) : ds.x * 0.94f);
    float ph = floorf(aspect > 1.5f ? ds.y * 0.925f : ds.y * 0.9f);   /* taller than before the tab row (0.889) */
    /* the description beside the list when the list keeps at least 600 px
     * (720p units) beside it, else below it (the sections are tabs across the
     * top, so the list has the panel's whole width but the description) */
    bool side = pw / g_u - 360.f >= 600.f;
    if (ov_game_rows_get()->help_at_bottom) side = false;   /* D2: the help for the selected row at the bottom, always */
    ImVec2 wp(floorf((ds.x - pw) * 0.5f), floorf((ds.y - ph) * 0.5f));
    ImGui::SetNextWindowPos(wp, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(pw, ph), ImGuiCond_Always);
    if (focus) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, fpx(10.f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, fpx(3.f)));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, v4(C_PANEL));
    ImGui::PushStyleColor(ImGuiCol_Border, v4(C_BORDER));
    ImGui::Begin(dev ? "##devmenu" : "##settings", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     (legacy ? 0 : ImGuiWindowFlags_NoNavInputs));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float hh = fpx(72.f), fh = fpx(50.f), tabh = fpx(40.f), descw = fpx(360.f), pad = fpx(28.f);
    float hcy = wp.y + hh * 0.5f;
    /* header: the wordmark, SETTINGS, the mode buttons */
    {
        float tf = fpx(26.f), ty = ytop(g_f_title, tf, hcy);
        float x = wp.x + pad;
        /* the game's wordmark (gamedesc.h: STILLBLEED for Illbleed, as before) */
        const game_desc *gd = game_desc_get();
        auto wcol = [](uint32_t c) { return (ImU32)IM_COL32(c >> 16 & 255, c >> 8 & 255, c & 255, 255); };
        x += text_tracked(dl, g_f_title, tf, ImVec2(x, ty), wcol(gd->col_a), gd->word_a, fpx(3.f), fpx(0.7f)) + fpx(3.f);
        x += text_tracked(dl, g_f_title, tf, ImVec2(x, ty), wcol(gd->col_b), gd->word_b, fpx(3.f), fpx(0.7f));
        float sf = fpx(18.f);
        text_tracked(dl, g_f_head, sf, ImVec2(x + fpx(16.f), ytop(g_f_head, sf, hcy)), C_MUTED, dev ? "DEVELOPER" : "SETTINGS",
                     fpx(2.f));
    }
    if (!dev) {
        float bh = fpx(36.f), bp = fpx(4.f), fs = fpx(14.f), bw[3], total = bp;
        for (int p = 0; p < 3; p++) {
            bw[p] = floorf(text_size(g_f_bold, fs, k_mode_names[p]).x + fpx(36.f));
            total += bw[p] + bp;
        }
        float x0 = wp.x + pw - pad - total, y0 = floorf(hcy - bh * 0.5f - bp);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + total, y0 + bh + 2.f * bp), C_RAISED, fpx(8.f));
        float bx = x0 + bp;
        for (int p = 0; p < 3; p++) {
            char id[32];
            snprintf(id, sizeof id, "%s##mode", k_mode_names[p]);
            ImGui::SetCursorScreenPos(ImVec2(bx, y0 + bp));
            bool hit = ImGui::InvisibleButton(id, ImVec2(bw[p], bh));
            click_note(id);
            bool hov = ImGui::IsItemHovered(), active = o->preset == p;
            if (hov && g_nav.mouse_moved) {
                g_nav.sel = -1;
                g_nav.hsel = p;
            }
            bool foc = g_nav.sel == -1 && g_nav.hsel == p;
            ImRect r(ImVec2(bx, y0 + bp), ImVec2(bx + bw[p], y0 + bp + bh));
            if (active) dl->AddRectFilled(r.Min, r.Max, k_accent, fpx(6.f));
            else if (hov) dl->AddRectFilled(r.Min, r.Max, C_CAP, fpx(6.f));
            if (foc) dl->AddRect(ImVec2(r.Min.x - 1.f, r.Min.y - 1.f), ImVec2(r.Max.x + 1.f, r.Max.y + 1.f),
                                 active ? C_WHITE : k_accent, fpx(6.f), 0, fmaxf(2.f, floorf(2.f * g_u)));
            ImVec2 ts = text_size(g_f_bold, fs, k_mode_names[p]);
            dl->AddText(g_f_bold, fs, ImVec2(floorf(r.Min.x + (bw[p] - ts.x) * 0.5f), ytop(g_f_bold, fs, hcy)),
                        active ? C_ONACC : RGB_(0xB4, 0xB8, 0xBF), k_mode_names[p]);
            if (hit && p != PRESET_CUSTOM) preset_pick(p);
            bx += bw[p] + bp;
        }
        if (g_nav.sel == -1) {   /* the pad and keys on the mode buttons */
            if (g_nav.left && g_nav.hsel > 0) g_nav.hsel--, ui_sound(UI_SND_MOVE);
            if (g_nav.right && g_nav.hsel < 2) g_nav.hsel++, ui_sound(UI_SND_MOVE);
            if (g_nav.act && g_nav.hsel != PRESET_CUSTOM) preset_pick(g_nav.hsel);
        }
        if (hostopt_assists_on()) {
            float fs2 = fpx(12.f);
            const char *t = "ASSISTS ON";
            float tw = text_tracked(nullptr, g_f_bold, fs2, ImVec2(0, 0), 0, t, fpx(1.f));
            text_tracked(dl, g_f_bold, fs2, ImVec2(x0 - fpx(18.f) - tw, ytop(g_f_bold, fs2, hcy)), C_RED, t, fpx(1.f));
        }
    } else {
        const char *t = "Player options are in Settings (F1).";
        float fs = fpx(14.f);
        dl->AddText(g_f_body, fs, ImVec2(wp.x + pw - pad - text_size(g_f_body, fs, t).x, ytop(g_f_body, fs, hcy)), C_MUTED, t);
    }
    dl->AddLine(ImVec2(wp.x, wp.y + hh), ImVec2(wp.x + pw, wp.y + hh), C_LINE);
    /* the section tabs: one row across the top under the header, the current
     * one raised with the accent under it; LB / RB on the pad (Shift+Tab / Tab
     * on the keyboard, a click on a tab or on a cap) switch, wrapping around.
     * The caps sit at the row's ends; the tabs are centred and never move when
     * the input changes.  A row too wide for the panel (all eight with the
     * Developer tab, a narrow window) loses spacing first, then type size:
     * never clipped, never wrapped. */
    {
        const char *const *names = dev ? k_dpages : k_spages;
        float ty0 = wp.y + hh + 1.f, ty1 = wp.y + hh + tabh, tcy = floorf((ty0 + ty1) * 0.5f);
        bool key_caps = !g_pad_last && !legacy;   /* on the developer pages Tab is ImGui's own */
        const char *lcap = g_pad_last ? "LB" : key_caps ? "Shift+Tab" : nullptr;
        const char *rcap = g_pad_last ? "RB" : key_caps ? "Tab" : nullptr;
        float capw = fmaxf(keycap(nullptr, ImVec2(0, 0), "Shift+Tab"), keycap(nullptr, ImVec2(0, 0), "LB"));
        float avail = pw - 2.f * pad - 2.f * (capw + fpx(16.f));
        float fs = fpx(16.f), track = fpx(1.f), bold = fpx(0.5f), tp = fpx(18.f), tgap = fpx(2.f);
        float tw[S_COUNT > D_COUNT ? S_COUNT : D_COUNT], textw = 0.f;
        auto measure = [&]() {
            textw = 0.f;
            for (int i = 0; i < np; i++) textw += tw[i] = text_tracked(nullptr, g_f_head, fs, ImVec2(0, 0), 0, names[i], track, bold);
        };
        measure();
        auto total = [&]() { return textw + 2.f * tp * (float)np + tgap * (float)(np - 1); };
        if (total() > avail) tp = fmaxf(fpx(10.f), floorf((avail - textw - tgap * (float)(np - 1)) / (2.f * (float)np)));
        for (int k = 0; k < 4 && total() > avail; k++) {   /* the type smaller, to fit (rounding: a few passes) */
            float room = avail - 2.f * tp * (float)np - tgap * (float)(np - 1);
            float f = fmaxf(0.3f, room / textw * (k ? 0.97f : 1.f));
            fs = floorf(fs * f);
            track *= f;
            bold = 0.f;
            measure();
        }
        float x = floorf(wp.x + (pw - total()) * 0.5f);
        for (int i = 0; i < np; i++) {
            float w = tw[i] + 2.f * tp;
            ImRect r(ImVec2(x, ty0), ImVec2(x + w, ty1));
            char id[16];
            snprintf(id, sizeof id, "##tab%d", i);
            ImGui::SetCursorScreenPos(r.Min);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            bool hit = ImGui::InvisibleButton(id, r.GetSize());
            ImGui::PopItemFlag();
            bool hov = ImGui::IsItemHovered(), cur = i == g_page;
            if (cur) dl->AddRectFilled(r.Min, r.Max, C_RAISED);
            else if (hov) dl->AddRectFilled(r.Min, r.Max, C_HOVER);
            float b = cur ? bold : 0.f, nw = text_tracked(nullptr, g_f_head, fs, ImVec2(0, 0), 0, names[i], track, b);
            text_tracked(dl, g_f_head, fs, ImVec2(floorf(r.Min.x + (w - nw) * 0.5f), ytop(g_f_head, fs, tcy)),
                         cur ? C_WHITE : hov ? C_TEXT : C_RAIL, names[i], track, b);
            if (hit) {
                g_page_set = i;
                listen_cancel();
            }
            x += w + tgap;
        }
        /* the caps: also mouse targets (the previous / next section) */
        float ch = fpx(22.f);
        for (int s = 0; s < 2; s++) {
            const char *c = s ? rcap : lcap;
            if (!c) continue;
            float w = keycap(nullptr, ImVec2(0, 0), c);
            ImVec2 p(s ? wp.x + pw - pad - w : wp.x + pad, floorf(tcy - ch * 0.5f));
            ImGui::SetCursorScreenPos(ImVec2(p.x - fpx(4.f), ty0));
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            bool hit = ImGui::InvisibleButton(s ? "##tabnext" : "##tabprev", ImVec2(w + fpx(8.f), ty1 - ty0));
            ImGui::PopItemFlag();
            if (ImGui::IsItemHovered()) dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), C_HOVER, fpx(6.f));
            keycap(dl, p, c);
            if (hit) {
                g_page_set = (g_page + (s ? 1 : np - 1)) % np;
                listen_cancel();
            }
        }
        dl->AddLine(ImVec2(wp.x, ty1), ImVec2(wp.x + pw, ty1), C_LINE);
        /* the current tab's accent, over the line */
        {
            float ax = floorf(wp.x + (pw - total()) * 0.5f);
            for (int i = 0; i < g_page && i < np; i++) ax += tw[i] + 2.f * tp + tgap;
            if (g_page < np)
                dl->AddRectFilled(ImVec2(ax, ty1 - fpx(3.f)), ImVec2(ax + tw[g_page] + 2.f * tp, ty1 + 1.f), k_accent);
        }
    }
    float by0 = wp.y + hh + tabh, by1 = wp.y + ph - fh;
    /* the list */
    float cx0 = wp.x + 1.f, cx1 = !dev && side ? wp.x + pw - descw : wp.x + pw - 1.f;
    float desc_h = dev || side ? 0.f : floorf(fminf(fpx(140.f), (by1 - by0) * 0.3f));
    float cy1 = by1 - desc_h;
    ImGui::SetCursorScreenPos(ImVec2(cx0, by0 + 1.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fpx(24.f), fpx(13.5f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, fpx(8.f));
    ImGui::BeginChild("##rows", ImVec2(cx1 - cx0, cy1 - by0 - 1.f), ImGuiChildFlags_AlwaysUseWindowPadding,
                      legacy ? 0 : ImGuiWindowFlags_NoNavInputs);
    if (page_changed) ImGui::SetScrollY(0.f);
    g_nav.count = 0;
    g_nav.kind = RK_NONE;
    g_desc.set = false;
    g_listen_polled = false;
    if (legacy) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(fpx(10.f), fpx(8.f)));
        draw_page(g_menu, g_page);
        ImGui::PopStyleVar();
    } else {
        revert_prompt();
        draw_page(g_menu, g_page);
        ImGui::Dummy(ImVec2(1.f, fpx(12.f)));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    if (!legacy) g_nav.prev_count = g_nav.count;
    /* the description */
    if (!dev) {
        if (!g_desc.set) {
            if (g_nav.sel == -1) {
                char t[64];
                snprintf(t, sizeof t, "Mode: %s", k_mode_names[g_nav.hsel]);
                desc_set(t, mode_line(g_nav.hsel),
                         g_nav.hsel == PRESET_CUSTOM ? "Shown when any option differs from both presets." : nullptr, 0, nullptr);
                g_nav.kind = RK_HEADER;
            } else {
                desc_set(k_spages[g_page], sdesc(g_page), nullptr, 0, nullptr);
            }
        }
        ImRect dr = side ? ImRect(ImVec2(cx1, by0 + 1.f), ImVec2(wp.x + pw - 1.f, by1))
                         : ImRect(ImVec2(cx0, cy1), ImVec2(wp.x + pw - 1.f, by1));
        draw_desc(dl, dr, side);
    }
    /* the footer: button hints, then Saved / a message */
    dl->AddLine(ImVec2(wp.x, by1), ImVec2(wp.x + pw, by1), C_LINE);
    {
        float cy = by1 + fh * 0.5f, x = wp.x + pad, gap = fpx(24.f);
        bool pad_hints = g_pad_last;
        ImU32 hc = RGB_(0xB4, 0xB8, 0xBF);
        const char *ok = pad_hints ? "A" : "Enter";
        if (!legacy) {   /* the sections' LB / RB (Tab) are at the ends of the tab row */
            switch (g_nav.kind) {
            case RK_TOGGLE: x = hint(dl, x, cy, ok, "Toggle", hc) + gap; break;
            case RK_CHOICE: x = hint(dl, x, cy, "<>", "Change", hc) + gap; break;
            case RK_SLIDER: x = hint(dl, x, cy, "<>", "Adjust", hc) + gap; break;
            case RK_BUTTON: x = hint(dl, x, cy, ok, "Select", hc) + gap; break;
            case RK_HEADER: x = hint(dl, x, cy, "<>", "Mode", hc) + gap; x = hint(dl, x, cy, ok, "Apply", hc) + gap; break;
            case RK_KEYS:
                x = hint(dl, x, cy, "<>", "Slot", hc) + gap;
                x = hint(dl, x, cy, ok, "Rebind", hc) + gap;
                x = hint(dl, x, cy, pad_hints ? "X" : "Del", "Clear", hc) + gap;
                break;
            }
        }
        /* Close: also a mouse target (and the click tests' "Close (F1 / Back)") */
        const char *close_id = dev ? "Close (Shift+F1)" : k_close_id;
        float x_close = x;
        float x_end = hint(nullptr, x, cy, dev ? "Shift+F1" : pad_hints ? "B" : "Esc", "Close", hc);
        ImGui::SetCursorScreenPos(ImVec2(x_close - fpx(6.f), cy - fpx(15.f)));
        if (ImGui::InvisibleButton(close_id, ImVec2(x_end - x_close + fpx(12.f), fpx(30.f)))) g_close_req = g_close_back = true;
        click_note(close_id);
        bool hov = ImGui::IsItemHovered();
        if (hov) dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), C_HOVER, fpx(6.f));
        x = hint(dl, x, cy, dev ? "Shift+F1" : pad_hints ? "B" : "Esc", "Close", hov ? C_WHITE : hc) + gap;
        /* Quit game (Settings only): Y on the pad, Q on the keyboard, or a click
         * opens the question (the click tests' "Quit game") */
        if (!dev) {
            const char *qc = pad_hints ? "Y" : "Q";
            float xq = x, xq_end = hint(nullptr, x, cy, qc, "Quit game", hc);
            ImGui::SetCursorScreenPos(ImVec2(xq - fpx(6.f), cy - fpx(15.f)));
            bool qhit = ImGui::InvisibleButton(k_quit_id, ImVec2(xq_end - xq + fpx(12.f), fpx(30.f)));
            click_note(k_quit_id);
            bool qhov = ImGui::IsItemHovered();
            if (qhov || g_quit_ask) dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), C_HOVER, fpx(6.f));
            x = hint(dl, x, cy, qc, "Quit game", qhov ? C_WHITE : hc) + gap;
            if (qhit && !g_confirm) quit_open();
        }
        /* Title screen (Settings over a game only): Start on the pad, T on
         * the keyboard, or a click opens its question; greyed where the
         * game's reset cannot be used (title_why) */
        if (!dev && title_shown()) {
            const char *tc = pad_hints ? "Start" : "T";
            bool can = title_why() == TR_OK;
            float xt = x, xt_end = hint(nullptr, x, cy, tc, "Title screen", hc);
            ImGui::SetCursorScreenPos(ImVec2(xt - fpx(6.f), cy - fpx(15.f)));
            bool thit = ImGui::InvisibleButton(k_title_id, ImVec2(xt_end - xt + fpx(12.f), fpx(30.f)));
            click_note(k_title_id);
            bool thov = ImGui::IsItemHovered();
            if ((thov && can) || g_title_ask)
                dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), C_HOVER, fpx(6.f));
            x = hint(dl, x, cy, tc, "Title screen", !can ? C_DIM : thov ? C_WHITE : hc) + gap;
            if (thit && !g_confirm) title_open();
        }
        /* the right end: a message, or whether the settings are saved */
        float fs = fpx(14.f), xr = wp.x + pw - pad;
        const char *ini = hostopt_ini_path();
        dl->PushClipRect(ImVec2(x, by1), ImVec2(xr, wp.y + ph), true);
        if (g_msg[0] && now_s() < g_msg_until) {
            float tw = text_size(g_f_body, fs, g_msg).x;
            dl->AddText(g_f_body, fs, ImVec2(fmaxf(x, xr - tw), ytop(g_f_body, fs, cy)), C_TEXT, g_msg);
        } else if (!dev) {
            const char *t = !ini[0] ? "Not saved (ILLBLEED_INI=none)" : g_dirty ? "Saved when you close" : "Saved";
            float tw = text_size(g_f_body, fs, t).x;
            ImU32 c = !ini[0] ? C_DIM : g_dirty ? C_MUTED : C_OK;
            dl->AddText(g_f_body, fs, ImVec2(xr - tw, ytop(g_f_body, fs, cy)), c, t);
            if (ini[0] && !g_dirty) tick(dl, ImVec2(xr - tw - fpx(20.f), cy - fpx(6.f)), fpx(12.f), C_OK);
        }
        dl->PopClipRect();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (!g_listen_polled && g_listen.action >= 0) listen_cancel();   /* the Controls page is gone */
}

/* a centred dialog panel: returns its rectangle; draws the dim behind it and
 * the panel (the caller's window is full screen) */
static ImRect dialog_panel(ImDrawList *dl, const ImVec2 &ds, float w, float h) {
    dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(4, 4, 6, 170));
    ImVec2 p(floorf((ds.x - w) * 0.5f), floorf((ds.y - h) * 0.5f));
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), C_PANEL, fpx(10.f));
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), C_BORDER, fpx(10.f));
    return ImRect(p, ImVec2(p.x + w, p.y + h));
}
/* a dialog button: filled (the default) or plain, sel: the pad's cursor */
static bool dialog_button(ImDrawList *dl, const char *id, ImRect r, bool filled, bool sel) {
    ImGui::SetCursorScreenPos(r.Min);
    bool hit = ImGui::InvisibleButton(id, r.GetSize());
    click_note(id);
    bool hov = ImGui::IsItemHovered();
    float rr = fpx(6.f);
    if (filled) dl->AddRectFilled(r.Min, r.Max, hov ? k_accent_hover : k_accent, rr);
    else dl->AddRectFilled(r.Min, r.Max, hov ? C_CAP : C_RAISED, rr);
    if (sel) dl->AddRect(ImVec2(r.Min.x - fpx(3.f), r.Min.y - fpx(3.f)), ImVec2(r.Max.x + fpx(3.f), r.Max.y + fpx(3.f)),
                         filled ? C_WHITE : k_accent, rr + fpx(2.f), 0, fmaxf(2.f, floorf(2.f * g_u)));
    char b[64];
    shown(id, b, sizeof b);
    float fs = fpx(15.f);
    ImVec2 ts = text_size(g_f_bold, fs, b);
    dl->AddText(g_f_bold, fs, ImVec2(floorf((r.Min.x + r.Max.x - ts.x) * 0.5f), ytop(g_f_bold, fs, (r.Min.y + r.Max.y) * 0.5f)),
                filled ? C_ONACC : C_TEXT, b);
    return hit;
}

/* the gameplay notice: Settings closing after an assist was switched on */
static void draw_notice(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    if (g_notice_focus) ImGui::SetNextWindowFocus();
    g_notice_focus = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##notice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    char list[256] = "";
    for (int i = 0; i < N_ASSISTS; i++)
        if (!snap_of(i) && *k_assists[i])
            snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", list[0] ? ", " : "", k_assist_names[i]);
    char body[400];
    const char *lead = game_text_get()->assists_notice;   /* gamedesc.h; NULL: STILLBLEED's */
    snprintf(body, sizeof body, "%s Switched on now: %s.",
             lead ? lead : "These options alter Illbleed's original gameplay and balance.", list);
    float w = fminf(fpx(560.f), ds.x * 0.9f), p = fpx(28.f), tw = w - 2.f * p;
    float th = text_wrapped(nullptr, g_f_body, fpx(15.f), ImVec2(0, 0), 0, body, tw, 1.5f);
    float h = p + fpx(26.f) + fpx(14.f) + th + fpx(24.f) + fpx(44.f) + fpx(16.f) + fpx(18.f) + p;
    ImRect r = dialog_panel(dl, ds, w, h);
    float y = r.Min.y + p;
    text_tracked(dl, g_f_head, fpx(22.f), ImVec2(r.Min.x + p, y), C_TEXT, "Assists change the game", 0.f, fpx(0.3f));
    y += fpx(26.f) + fpx(14.f);
    y += text_wrapped(dl, g_f_body, fpx(15.f), ImVec2(r.Min.x + p, y), C_TEXT2, body, tw, 1.5f) + fpx(24.f);
    float bw = floorf((tw - fpx(12.f)) * 0.5f), bh = fpx(44.f);
    /* keys: Left / Right pick, A / Enter / Space answer the picked one (Keep
     * first), B / Esc undo (pad_shortcuts, overlay_wndproc) */
    auto P = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (P(ImGuiKey_LeftArrow) || P(ImGuiKey_GamepadDpadLeft) || P(ImGuiKey_GamepadLStickLeft)) sel_to(&g_notice_sel, 0);
    if (P(ImGuiKey_RightArrow) || P(ImGuiKey_GamepadDpadRight) || P(ImGuiKey_GamepadLStickRight)) sel_to(&g_notice_sel, 1);
    bool act = P(ImGuiKey_Enter) || P(ImGuiKey_KeypadEnter) || P(ImGuiKey_Space) || P(ImGuiKey_GamepadFaceDown);
    int pick = -1;
    if (dialog_button(dl, "Keep changes##confirm", ImRect(ImVec2(r.Min.x + p, y), ImVec2(r.Min.x + p + bw, y + bh)), true,
                      g_notice_sel == 0))
        pick = 0;
    if (dialog_button(dl, "Undo them##confirm",
                      ImRect(ImVec2(r.Max.x - p - bw, y), ImVec2(r.Max.x - p, y + bh)), false, g_notice_sel == 1))
        pick = 1;
    if (act && pick < 0) pick = g_notice_sel;
    y += bh + fpx(16.f);
    float hx = r.Min.x + p, hcy = y + fpx(9.f);
    ImU32 hc = C_MUTED;
    hx = hint(dl, hx, hcy, g_pad_last ? "A" : "Enter", "Keep", hc) + fpx(22.f);
    hint(dl, hx, hcy, g_pad_last ? "B" : "Esc", "Undo", hc);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (pick >= 0) notice_answer(pick == 0);
}

/* "Quit STILLBLEED?" (Settings > Quit game), in the gameplay notice's style:
 * Left / Right pick (Cancel first), A / Enter / Space answer the picked one,
 * B / Back / Esc cancel (pad_shortcuts, overlay_wndproc) */
static void draw_quit(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    /* its first frame: the key that opened it (A / Enter / Space on the quick
     * menu's row, read again here) is no answer (it cancelled at once) */
    const bool first = g_quit_focus;
    if (g_quit_focus) ImGui::SetNextWindowFocus();
    g_quit_focus = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##quit", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const char *body = "Progress since your last save is lost.";
    float w = fminf(fpx(480.f), ds.x * 0.9f), p = fpx(28.f), tw = w - 2.f * p;
    float th = text_wrapped(nullptr, g_f_body, fpx(15.f), ImVec2(0, 0), 0, body, tw, 1.5f);
    float h = p + fpx(26.f) + fpx(14.f) + th + fpx(24.f) + fpx(44.f) + fpx(16.f) + fpx(18.f) + p;
    ImRect r = dialog_panel(dl, ds, w, h);
    float y = r.Min.y + p;
    text_tracked(dl, g_f_head, fpx(22.f), ImVec2(r.Min.x + p, y), C_TEXT, game_text_get()->quit_question, 0.f, fpx(0.3f));
    y += fpx(26.f) + fpx(14.f);
    y += text_wrapped(dl, g_f_body, fpx(15.f), ImVec2(r.Min.x + p, y), C_TEXT2, body, tw, 1.5f) + fpx(24.f);
    float bw = floorf((tw - fpx(12.f)) * 0.5f), bh = fpx(44.f);
    auto P = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (P(ImGuiKey_LeftArrow) || P(ImGuiKey_GamepadDpadLeft) || P(ImGuiKey_GamepadLStickLeft)) sel_to(&g_quit_sel, 0);
    if (P(ImGuiKey_RightArrow) || P(ImGuiKey_GamepadDpadRight) || P(ImGuiKey_GamepadLStickRight)) sel_to(&g_quit_sel, 1);
    bool act = !first && (P(ImGuiKey_Enter) || P(ImGuiKey_KeypadEnter) || P(ImGuiKey_Space) || P(ImGuiKey_GamepadFaceDown));
    int pick = -1;
    if (dialog_button(dl, "Quit##quit", ImRect(ImVec2(r.Min.x + p, y), ImVec2(r.Min.x + p + bw, y + bh)), false,
                      g_quit_sel == 0))
        pick = 0;
    if (dialog_button(dl, "Cancel##quit", ImRect(ImVec2(r.Max.x - p - bw, y), ImVec2(r.Max.x - p, y + bh)), true,
                      g_quit_sel == 1))
        pick = 1;
    if (act && pick < 0) pick = g_quit_sel;
    y += bh + fpx(16.f);
    float hx = r.Min.x + p, hcy = y + fpx(9.f);
    hx = hint(dl, hx, hcy, g_pad_last ? "A" : "Enter", "Select", C_MUTED) + fpx(22.f);
    hint(dl, hx, hcy, g_pad_last ? "B" : "Esc", "Cancel", C_MUTED);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (pick >= 0) quit_answer(pick == 0);
}

/* "Return to the title screen?" (Settings > Title screen), as the quit
 * question: Left / Right pick (Cancel first), A / Enter / Space answer the
 * picked one, B / Back / Esc cancel (pad_shortcuts, overlay_wndproc) */
static void draw_title(const ImGuiIO &io) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    const bool first = g_title_focus;   /* as the quit question: the opening key is no answer */
    if (g_title_focus) ImGui::SetNextWindowFocus();
    g_title_focus = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##title", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const char *body = "Progress since your last save is lost.";
    float w = fminf(fpx(480.f), ds.x * 0.9f), p = fpx(28.f), tw = w - 2.f * p;
    float th = text_wrapped(nullptr, g_f_body, fpx(15.f), ImVec2(0, 0), 0, body, tw, 1.5f);
    float h = p + fpx(26.f) + fpx(14.f) + th + fpx(24.f) + fpx(44.f) + fpx(16.f) + fpx(18.f) + p;
    ImRect r = dialog_panel(dl, ds, w, h);
    float y = r.Min.y + p;
    text_tracked(dl, g_f_head, fpx(22.f), ImVec2(r.Min.x + p, y), C_TEXT, "Return to the title screen?", 0.f, fpx(0.3f));
    y += fpx(26.f) + fpx(14.f);
    y += text_wrapped(dl, g_f_body, fpx(15.f), ImVec2(r.Min.x + p, y), C_TEXT2, body, tw, 1.5f) + fpx(24.f);
    float bw = floorf((tw - fpx(12.f)) * 0.5f), bh = fpx(44.f);
    auto P = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (P(ImGuiKey_LeftArrow) || P(ImGuiKey_GamepadDpadLeft) || P(ImGuiKey_GamepadLStickLeft)) sel_to(&g_title_sel, 0);
    if (P(ImGuiKey_RightArrow) || P(ImGuiKey_GamepadDpadRight) || P(ImGuiKey_GamepadLStickRight)) sel_to(&g_title_sel, 1);
    bool act = !first && (P(ImGuiKey_Enter) || P(ImGuiKey_KeypadEnter) || P(ImGuiKey_Space) || P(ImGuiKey_GamepadFaceDown));
    int pick = -1;
    if (dialog_button(dl, "Return##title", ImRect(ImVec2(r.Min.x + p, y), ImVec2(r.Min.x + p + bw, y + bh)), false,
                      g_title_sel == 0))
        pick = 0;
    if (dialog_button(dl, "Cancel##title", ImRect(ImVec2(r.Max.x - p - bw, y), ImVec2(r.Max.x - p, y + bh)), true,
                      g_title_sel == 1))
        pick = 1;
    if (act && pick < 0) pick = g_title_sel;
    y += bh + fpx(16.f);
    float hx = r.Min.x + p, hcy = y + fpx(9.f);
    hx = hint(dl, hx, hcy, g_pad_last ? "A" : "Enter", "Select", C_MUTED) + fpx(22.f);
    hint(dl, hx, hcy, g_pad_last ? "B" : "Esc", "Cancel", C_MUTED);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (pick >= 0) title_answer(pick == 0);
}

/* The game sees an idle pad and keyboard while a menu or the first-launch
 * question is up (g_hostopt_capture).  As it goes away, whatever is held then
 * (the B or A that closed it, Space or Enter on Close, a D-pad direction, a
 * trigger) reaches the game only after release.  That is latched here, at
 * the transition: the Settings screen pauses the emulation, so the game may
 * not have polled the pad once while it was open, and it can poll again
 * before the next vblank's kbm_vblank (hostpad.c, kbm.c). */
static bool g_windowed;   /* overlay_vblank has seen the game window (not headless) */
static bool g_close_quiet;   /* a Back chord closes the screen it opened: nothing is latched */
static bool menu_up() { return g_open || g_prompt || g_start || g_qm; }
static void set_capture(bool on) {
    bool was = g_hostopt_capture != 0;
    g_hostopt_capture = on ? 1 : 0;
    if (!was || on) return;
    host_pad p;
    memset(&p, 0, sizeof p);
    if (g_windowed && !g_close_quiet) maple_input_xinput(&p);   /* headless: a script's pad never goes through the latch */
    hostopt_menu_closed(p.buttons, p.lt, p.rt);
    kbm_menu_closed();
}

/* ---- first launch: the updater's slot ----
 * The welcome screen offers "Automatically check for updates" (default off)
 * when setup has not already decided it.  The updater (branch `updater`)
 * provides, in C, and defines STILLBLEED_UPDATER for this file:
 *   int  updater_first_launch_open(void);       1: the choice is still open (draw the row)
 *   void updater_first_launch_choose(int on);   the player's answer, called once from
 *                                               prompt_choose before the ini is saved
 * Without it the row is not drawn (ILLBLEED_OVERLAY_TEST_UPDATE_SLOT=1 draws
 * it in the overlay test, for the mockups). */
#ifdef STILLBLEED_UPDATER
extern "C" int updater_first_launch_open(void);
extern "C" void updater_first_launch_choose(int on);
static bool update_slot_open() { return updater_first_launch_open() != 0; }
static void update_slot_choose(bool on) { updater_first_launch_choose(on ? 1 : 0); }
#else
static bool update_slot_open() {
    const char *e = getenv("ILLBLEED_OVERLAY_TEST_UPDATE_SLOT");
    return g_test && e && *e == '1';
}
static void update_slot_choose(bool) {}
#endif
static bool g_prompt_update;   /* the welcome screen's update checkbox (off until ticked) */

/* first launch (no illbleed.ini): Original or Enhanced, once */
static void prompt_choose(int p) {
    if (update_slot_open()) update_slot_choose(g_prompt_update);
    hostopt_preset_choose(p);
    ui_sound(UI_SND_SELECT);   /* after the choice: Original plays none */
    hostopt_apply_all();
#ifdef HAVE_DISPLAY_MODES
    display_request_apply();
#endif
    if (!g_hostopt.freecam) freecam_reset();
    hostopt_first_launch_done();
    g_dirty = false;
    save_settings();
    g_prompt = false;
    set_capture(menu_up());
    note("%s settings. F1, or Back on the pad, changes them any time.", p == PRESET_ENHANCED ? "Enhanced" : "Original");
    g_toast = true;
    g_msg_until = now_s() + 8.0;
    fprintf(stderr, "[overlay] first launch: %s chosen\n", hostopt_preset_names[p]);
    /* then the brightness, once (a dark game made for CRTs): Done or Cancel
     * closes Settings again; later it is under Settings > Display */
    cal_open(true);
}

/* the first-launch welcome: full screen over the dimmed game (or the start
 * screen), the wordmark, two large cards (Original, Enhanced); Left / Right
 * pick a card, Down the update row (when offered), A / Enter / Space choose
 * or tick, the mouse hovers and clicks */
static int g_prompt_sel = 1;   /* 0 Original, 1 Enhanced, 2 the update row */
static void draw_prompt(const ImGuiIO &io, bool focus) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    if (focus) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##welcome", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ds, g_start ? IM_COL32(8, 8, 10, 120) : IM_COL32(8, 8, 10, 228));
    static const char *const ids[2] = {"Original##prompt", "Enhanced##prompt"};
    static const char *const titles[2] = {"ORIGINAL", "ENHANCED"};
    const char *const *lines = game_text_get()->prompt_lines;   /* gamedesc.h game_text */
    const char *later = "You can change this, or any single option, later in Settings (F1, or Back on the pad).";
    bool upd = update_slot_open();
    if (!upd && g_prompt_sel == 2) g_prompt_sel = 1;
    float cw = floorf(fminf(fpx(900.f), ds.x * 0.88f)), gap = fpx(20.f), cp = fpx(26.f);
    float cardw = floorf((cw - gap) * 0.5f), textw = cardw - 2.f * cp;
    float lh = 0.f;
    for (int i = 0; i < 2; i++)
        lh = fmaxf(lh, text_wrapped(nullptr, g_f_body, fpx(18.f), ImVec2(0, 0), 0, lines[i], textw, 1.45f));
    float cardh = cp + fpx(30.f) + fpx(12.f) + lh + cp;
    /* the whole block, centred: the question, cards, the later line, [the
     * update row], the hints.  No wordmark or WELCOME: the start screen's
     * STILLBLEED title already shows behind this (owner, v0.7.26 walk-through) */
    float rowh = fpx(46.f);
    float total = fpx(30.f) + fpx(30.f) + cardh + fpx(24.f) + fpx(24.f) + (upd ? fpx(18.f) + rowh : 0.f) + fpx(34.f) +
                  fpx(22.f);
    float x0 = floorf((ds.x - cw) * 0.5f), y = floorf(fmaxf(fpx(24.f), (ds.y - total) * 0.5f));
    {
        const char *q = "How would you like to play?";
        float qf = fpx(30.f);
        float qw = text_tracked(nullptr, g_f_head, qf, ImVec2(0, 0), 0, q, fpx(0.5f));
        text_tracked(dl, g_f_head, qf, ImVec2(floorf((ds.x - qw) * 0.5f), y), C_WHITE, q, fpx(0.5f), fpx(0.4f));
        y += fpx(30.f) + fpx(30.f);
    }
    /* keys */
    auto P = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (P(ImGuiKey_LeftArrow) || P(ImGuiKey_GamepadDpadLeft) || P(ImGuiKey_GamepadLStickLeft)) sel_to(&g_prompt_sel, 0);
    if (P(ImGuiKey_RightArrow) || P(ImGuiKey_GamepadDpadRight) || P(ImGuiKey_GamepadLStickRight)) sel_to(&g_prompt_sel, 1);
    static int last_card = 1;
    if (g_prompt_sel < 2) last_card = g_prompt_sel;
    if (upd && (P(ImGuiKey_DownArrow) || P(ImGuiKey_GamepadDpadDown) || P(ImGuiKey_GamepadLStickDown))) g_prompt_sel = 2;
    if (P(ImGuiKey_UpArrow) || P(ImGuiKey_GamepadDpadUp) || P(ImGuiKey_GamepadLStickUp)) g_prompt_sel = last_card;
    bool act = P(ImGuiKey_Enter) || P(ImGuiKey_KeypadEnter) || P(ImGuiKey_Space) || P(ImGuiKey_GamepadFaceDown);
    bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
    int pick = act && g_prompt_sel < 2 ? g_prompt_sel : -1;
    if (act && g_prompt_sel == 2) g_prompt_update = !g_prompt_update;
    /* the cards */
    for (int i = 0; i < 2; i++) {
        float cx = x0 + i * (cardw + gap);
        ImRect c(ImVec2(cx, y), ImVec2(cx + cardw, y + cardh));
        ImGui::SetCursorScreenPos(c.Min);
        if (ImGui::InvisibleButton(ids[i], c.GetSize())) pick = i;
        click_note(ids[i]);
        bool hov = ImGui::IsItemHovered();
        if (hov && moved) g_prompt_sel = i;
        bool sel = g_prompt_sel == i;
        float rr = fpx(10.f);
        dl->AddRectFilled(c.Min, c.Max, sel ? C_FOCUS : hov ? C_HOVER : C_PANEL, rr);
        if (sel) dl->AddRect(c.Min, c.Max, k_accent, rr, 0, fmaxf(2.f, floorf(2.f * g_u)));
        else dl->AddRect(c.Min, c.Max, C_BORDER, rr);
        float tf = fpx(24.f);
        text_tracked(dl, g_f_head, tf, ImVec2(c.Min.x + cp, c.Min.y + cp), sel ? k_accent : C_TEXT, titles[i], fpx(2.f),
                     fpx(0.5f));
        text_wrapped(dl, g_f_body, fpx(18.f), ImVec2(c.Min.x + cp, c.Min.y + cp + fpx(30.f) + fpx(12.f)),
                     sel ? C_TEXT2 : C_MUTED, lines[i], textw, 1.45f);
    }
    y += cardh + fpx(24.f);
    {
        float fs = fpx(16.5f), tw = text_size(g_f_body, fs, later).x;
        dl->AddText(g_f_body, fs, ImVec2(floorf((ds.x - tw) * 0.5f), y), C_MUTED, later);
        y += fpx(24.f);
    }
    /* the updater's slot (see update_slot_open) */
    if (upd) {
        y += fpx(18.f);
        const char *id = "Automatically check for updates##prompt";
        ImRect r(ImVec2(x0, y), ImVec2(x0 + cw, y + rowh));
        ImGui::SetCursorScreenPos(r.Min);
        if (ImGui::InvisibleButton(id, r.GetSize())) g_prompt_update = !g_prompt_update, g_prompt_sel = 2;
        click_note(id);
        bool hov = ImGui::IsItemHovered();
        if (hov && moved) g_prompt_sel = 2;
        bool sel = g_prompt_sel == 2;
        float rr = fpx(6.f);
        if (sel) {
            dl->AddRectFilled(r.Min, r.Max, C_FOCUS, rr);
            dl->AddRect(r.Min, r.Max, k_accent, rr, 0, fmaxf(2.f, floorf(2.f * g_u)));
        } else if (hov) {
            dl->AddRectFilled(r.Min, r.Max, C_HOVER, rr);
        }
        float b = fpx(20.f), bx = r.Min.x + fpx(16.f), by = floorf((r.Min.y + r.Max.y - b) * 0.5f);
        if (g_prompt_update) {
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + b, by + b), k_accent, fpx(4.f));
            tick(dl, ImVec2(bx + b * 0.2f, by + b * 0.2f), b * 0.6f, C_ONACC);
        } else {
            dl->AddRect(ImVec2(bx, by), ImVec2(bx + b, by + b), RGB_(0x4A, 0x4F, 0x58), fpx(4.f), 0, fmaxf(1.5f, 2.f * g_u));
        }
        float fs = fpx(16.f), cy = (r.Min.y + r.Max.y) * 0.5f, tx = bx + b + fpx(14.f);
        const char *t = "Automatically check for updates";
        dl->AddText(g_f_body, fs, ImVec2(tx, ytop(g_f_body, fs, cy)), sel ? C_WHITE : C_TEXT2, t);
        const char *n = "Off unless you tick it. Settings can change it later.";
        float nf = fpx(13.5f);
        dl->AddText(g_f_body, nf, ImVec2(r.Max.x - fpx(16.f) - text_size(g_f_body, nf, n).x, ytop(g_f_body, nf, cy)), C_DIM, n);
        y += rowh;
    }
    {   /* the hints */
        y += fpx(34.f);
        ImU32 hc = RGB_(0xB4, 0xB8, 0xBF);
        const char *ok = g_pad_last ? "A" : "Enter";
        float w = hint(nullptr, 0.f, 0.f, "<>", "Choose", hc) + fpx(26.f) + hint(nullptr, 0.f, 0.f, ok, "Select", hc);
        if (upd) w += fpx(26.f) + hint(nullptr, 0.f, 0.f, "^v", "Move", hc);
        float hx = floorf((ds.x - w) * 0.5f), cy = y + fpx(11.f);
        hx = hint(dl, hx, cy, "<>", "Choose", hc) + fpx(26.f);
        if (upd) hx = hint(dl, hx, cy, "^v", "Move", hc) + fpx(26.f);
        hint(dl, hx, cy, ok, "Select", hc);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (pick >= 0) prompt_choose(pick == 0 ? PRESET_ORIGINAL : PRESET_ENHANCED);
}

/* ---- the start screen ----
 * Held at the first vblank with a window (start_screen_wanted): the guest has
 * run exactly one field, and the pause (overlay_pauses, pvr_display.c: no
 * guest code, no guest time) holds it there until Start, so a run with it is
 * the same run as without it, only later.  Overlaying the running boot
 * instead would let the time spent here change when the game's first input
 * polls and disc reads land.  Not in runs that must not depend on the player
 * (the same list as the disc thread's: scripts, recordings, hashes, the
 * oracle, shadow checks) nor ones that load a state or exit by themselves at
 * start; start_screen = 0 (ILLBLEED_START_SCREEN=0) turns it off. */
static int g_start_sel;
static int g_start_pick = -1;   /* chosen this frame, done after it (draw_start) */
static bool g_start_pick_log;   /* overlay test (ILLBLEED_OVERLAY_TEST_PRESS): the pick logged, not done */
static const char *const k_start_what[4] = {"Start", "Settings", "Controls", "Quit"};
static bool start_screen_wanted() {
    if (!g_hostopt.start_screen) {
        fprintf(stderr, "[overlay] start screen: off (start_screen = 0)\n");
        return false;
    }
    static const char *const skip[] = {"ILLBLEED_INPUT_SCRIPT", "ILLBLEED_INPUT_RECORD", "ILLBLEED_HASH_AT",
                                       "ILLBLEED_HASH_OUT",     "ILLBLEED_HASH_DUMP",    "ILLBLEED_ORACLE",
                                       "ILLBLEED_SHADOW",       "ILLBLEED_LOADSTATE",    "ILLBLEED_EXIT_AFTER",
                                       "ILLBLEED_EXIT_AFTER_VBLANKS", "ILLBLEED_TEST_PAUSE", "ILLBLEED_OVERLAY_CLICKS"};
    for (const char *k : skip) {
        const char *v = getenv(k);
        if (v && *v) {
            fprintf(stderr, "[overlay] start screen: skipped (%s)\n", k);
            return false;
        }
    }
    return true;
}
static void start_pick(int i) {
    fprintf(stderr, "[overlay] start screen: %s\n", k_start_what[i]);
    ui_sound(UI_SND_SELECT);
    if (i == 0) {
        g_start = false;
        set_capture(menu_up());
    } else if (i == 1 || i == 2) {
        g_menu = MENU_SETTINGS;
        g_page_set = i == 1 ? S_DISPLAY : S_CONTROLS;
        set_open(true);
    } else if (g_hwnd) {
        PostMessageA(g_hwnd, WM_CLOSE, 0, 0);   /* the window's own close: settings saved, the game exits */
    }
}
static void draw_start(const ImGuiIO &io, bool focus) {
    ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ds, ImGuiCond_Always);
    if (focus) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, v4(C_BG));
    ImGui::Begin("##start", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    bool live = !g_open && !g_prompt;   /* the menus above it have the keys */
    float lx = floorf(fmaxf(fpx(96.f), ds.x * 0.075f));
    /* the wordmark (text, no logo art) */
    float wf = fpx(84.f), wy = floorf(ds.y * 0.145f);
    /* the game's wordmark (gamedesc.h: STILLBLEED for Illbleed, as before) */
    const game_desc *gd = game_desc_get();
    auto wcol = [](uint32_t c) { return (ImU32)IM_COL32(c >> 16 & 255, c >> 8 & 255, c & 255, 255); };
    float x = lx + text_tracked(dl, g_f_word, wf, ImVec2(lx, wy), wcol(gd->col_a), gd->word_a, fpx(6.f), fpx(1.5f)) + fpx(6.f);
    text_tracked(dl, g_f_word, wf, ImVec2(x, wy), wcol(gd->col_b), gd->word_b, fpx(6.f), fpx(1.5f));
    float sy = wy + floorf(wf * 1.08f);
    dl->AddText(g_f_body, fpx(15.f), ImVec2(lx + fpx(4.f), sy), C_MUTED,
                game_text_get()->about);
    /* the menu */
    static const char *const ids[4] = {"Start##start", "Settings##start", "Controls##start", "Quit##start"};
    static const char *const names[4] = {"START", "SETTINGS", "CONTROLS", "QUIT"};
    char closes[64];
    snprintf(closes, sizeof closes, "Closes %s.", game_text_get()->product);
    const char *const lines[4] = {
        "Starts the game. F1, or Back on the pad, opens Settings at any time; the game pauses while it is open.",
        "Display, controls, audio, gameplay, assists and saves.", "The camera, the pad's buttons, the keyboard and mouse.",
        closes};
    if (live) {
        auto P = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
        if (P(ImGuiKey_UpArrow) || P(ImGuiKey_GamepadDpadUp) || P(ImGuiKey_GamepadLStickUp)) sel_to(&g_start_sel, (g_start_sel + 3) % 4);
        if (P(ImGuiKey_DownArrow) || P(ImGuiKey_GamepadDpadDown) || P(ImGuiKey_GamepadLStickDown)) sel_to(&g_start_sel, (g_start_sel + 1) % 4);
    }
    int pick = -1;
    if (live && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                 ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false)))
        pick = g_start_sel;
    /* the pad's Start starts the game, whichever item is selected (as Start
     * does on a console's title).  The press stays held back from the game
     * until it is let go: closing the screen latches what is held
     * (set_capture -> hostopt_menu_closed), Start included */
    if (live && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) pick = 0;
    float my = floorf(ds.y * 0.417f), iw = fpx(360.f);
    for (int i = 0; i < 4; i++) {
        bool sel = g_start_sel == i;
        float ih = fpx(sel ? 56.f : 52.f);
        ImRect r(ImVec2(lx, my), ImVec2(lx + iw, my + ih));
        ImGui::SetCursorScreenPos(r.Min);
        if (ImGui::InvisibleButton(ids[i], r.GetSize()) && live) pick = i;
        click_note(ids[i]);
        if (live && ImGui::IsItemHovered() && (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f)) g_start_sel = i;
        if (sel) {
            dl->AddRectFilled(r.Min, r.Max, RGB_(0x1A, 0x1C, 0x22));
            dl->AddRectFilled(r.Min, ImVec2(r.Min.x + fpx(4.f), r.Max.y), k_accent);
        }
        float fs = fpx(sel ? 22.f : 20.f);
        text_tracked(dl, g_f_head, fs, ImVec2(r.Min.x + fpx(sel ? 20.f : 24.f), ytop(g_f_head, fs, (r.Min.y + r.Max.y) * 0.5f)),
                     sel ? C_WHITE : RGB_(0xC9, 0xCC, 0xD2), names[i], fpx(2.f), sel ? fpx(0.6f) : 0.f);
        my += ih + fpx(6.f);
    }
    /* the selected item's line, the hints and the version */
    float by = ds.y - fpx(44.f);
    dl->AddText(g_f_body, fpx(13.5f), ImVec2(lx, ytop(g_f_body, fpx(13.5f), by)), RGB_(0x8A, 0x90, 0x9A), lines[g_start_sel]);
    {
        float fs = fpx(13.5f), xr = ds.x - fpx(64.f);
        char v[96];
        snprintf(v, sizeof v, "%s", stillbleed_version[0] ? stillbleed_version : "");
        float vw = text_size(g_f_body, fs, v).x;
        dl->AddText(g_f_body, fs, ImVec2(xr - vw, ytop(g_f_body, fs, by)), C_DIM, v);
        ImU32 hc = RGB_(0xB4, 0xB8, 0xBF);
        float w1 = hint(nullptr, 0.f, by, g_pad_last ? "A" : "Enter", "Select", hc) + fpx(26.f);
        float w2 = hint(nullptr, 0.f, by, "^v", "Move", hc) + fpx(26.f);
        float hx = xr - vw - fpx(28.f) - w1 - w2;
        hx = hint(dl, hx, by, "^v", "Move", hc) + fpx(26.f);
        hint(dl, hx, by, g_pad_last ? "A" : "Enter", "Select", hc);
    }
    if (!live) dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(8, 8, 10, 200));   /* under Settings or the question */
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    /* done after this frame's menu (build_frame): opened now, Settings would
     * be drawn this frame and its first row (Display > Fullscreen) would take
     * the same Enter / A press, switching the screen mode and saving it */
    if (pick >= 0) g_start_pick = pick;
}

/* ---- the quick menu (overlay_quickmenu.cpp draws it) ----
 * Back pressed alone on the pad, or Esc, over the game (not over the start
 * screen or the first-launch question: there Back opens Settings as before).
 * It pauses the game as Settings does (overlay_pauses), the game sees an idle
 * pad and keyboard (set_capture), and what is held as it closes is latched.
 * B / Esc close it (a column first), Back closes it from anywhere, F1 goes
 * to Settings; All settings / Controls open Settings, where B / Esc / Close
 * come back to it (g_qm_return).  Logged as "[overlay] quick menu open" /
 * "closed". */
static void toggle_menu(int menu);
static void qm_open() {
    if (g_qm || g_open || g_prompt || g_start) return;
    qm_reset(g_test || sh4rt_headless());
    g_qm = true;
    set_capture(true);
    fprintf(stderr, "[overlay] quick menu open\n");
}
/* Esc over the game: the quick menu, unless the game has Esc now (gamedesc.h
 * game_esc_for_game; D2: a scene's fast-forward or a movie's skip takes it,
 * and Back still opens the menu there).  log: say so (a fresh press) */
static bool esc_quick(bool log) {
    if (!game_esc_for_game()) return true;
    if (log) fprintf(stderr, "[overlay] Esc: left to the game (its scene or movie)\n");
    return false;
}
static void qm_close(bool quiet) {
    if (!g_qm) return;
    g_qm = false;
    g_quit_ask = g_title_ask = false;
    qm_shut();
    bool was = g_close_quiet;
    g_close_quiet = was || quiet;   /* a Back chord: nothing latched (the chord reaches the game) */
    set_capture(menu_up());
    g_close_quiet = was;
    if (g_dirty) {   /* its sliders and options, saved as Settings saves them */
        g_dirty = false;
        hostopt_save();
    }
    fprintf(stderr, "[overlay] quick menu closed\n");
}
/* All settings (page -1: where it was) or Controls: Settings opens, and B /
 * Esc there come back here */
static void qm_to_settings(int page) {
    toggle_menu(MENU_SETTINGS);   /* the quick menu goes (toggle_menu) */
    if (!g_open) return;
    g_qm_return = true;
    if (page >= 0) g_page_set = page;
    fprintf(stderr, "[overlay] quick menu: %s\n", page == S_CONTROLS ? "Controls" : "All settings");
}
/* B, Esc or Close in Settings: back to the quick menu when it came from there */
static void settings_back() {
    bool r = g_qm_return;
    set_open(false);
    if (r && !g_open) qm_open();
    else if (r) g_qm_return = true;   /* the gameplay notice is up: back after it */
}
static qm_ctx qm_context(bool focus) {
    qm_ctx cx;
    cx.u = g_u;
    cx.focus = focus;
    cx.input = !g_quit_ask && !g_title_ask;
    cx.test = g_test || sh4rt_headless();
    cx.pad_hints = g_pad_last;
    cx.title_ok = title_why() == TR_OK;
    cx.focused = !g_win32 || GetForegroundWindow() == g_hwnd;
    cx.icon = g_icon_rect >= 0;
    cx.icon_uv0 = g_icon_uv0;
    cx.icon_uv1 = g_icon_uv1;
    return cx;
}
static void qm_do(int a) {
    switch (a) {
    case QM_DO_CLOSE: qm_close(false); break;
    case QM_DO_LOADED: qm_close(false); break;   /* the load at the next safe point; the A held is latched */
    case QM_DO_SETTINGS: qm_to_settings(-1); break;
    case QM_DO_CONTROLS: qm_to_settings(S_CONTROLS); break;
    case QM_DO_TITLE: title_open(); break;
    case QM_DO_QUIT: quit_open(); break;
    }
}
static void draw_quick(const ImGuiIO &io, bool focus) {
    (void)io;
    qm_look lk = {g_f_item, g_f_qsmall, g_f_head, g_f_title, k_accent, C_PANEL, C_BORDER, C_LINE,
                  C_FOCUS,  C_RAISED,  C_CAP,    C_TEXT,    C_TEXT2,  C_MUTED, C_DIM};
    qm_do(qm_draw(lk, qm_context(focus)));
}

static void restart_capture();
/* one ImGui frame: the start screen, a menu (if open), messages and readouts */
static void build_frame(bool focus) {
    ImGuiIO &io = ImGui::GetIO();
    g_scale = io.DisplaySize.y > 0.f ? io.DisplaySize.y / 960.f : 1.f;
    if (g_scale < 0.75f) g_scale = 0.75f;
    if (g_scale > 2.5f) g_scale = 2.5f;
    g_u = io.DisplaySize.y > 0.f ? io.DisplaySize.y / 720.f : 1.f;
    if (g_u < 0.6f) g_u = 0.6f;
    if (g_u > 3.2f) g_u = 3.2f;
    io.FontGlobalScale = g_u / g_fk;
    style_for(g_u);
    ImGui::NewFrame();
    restart_capture();
    if (g_start) draw_start(io, focus && !g_open && !g_prompt);
    if (g_prompt) draw_prompt(io, focus);
    else if (g_open && g_cal.on) draw_calib(io, focus);
    else if (g_open) {
        draw_menu(io, focus && !g_confirm && !g_quit_ask && !g_title_ask);
        if (g_confirm) draw_notice(io);
        else if (g_quit_ask) draw_quit(io);
        else if (g_title_ask) draw_title(io);
    } else if (g_qm) {
        draw_quick(io, focus && !g_quit_ask && !g_title_ask);
        if (g_quit_ask) draw_quit(io);
        else if (g_title_ask) draw_title(io);
    }
    if (!(g_open && g_cal.on)) draw_badges(io);   /* the calibration screen is black edge to edge, readouts too */
    if (g_stopped_msg[0]) draw_stopped(io);
    ImGui::Render();
    if (g_start_pick >= 0) {   /* the start screen's choice: Settings is first drawn next frame */
        int p = g_start_pick;
        g_start_pick = -1;
        if (g_start_pick_log) fprintf(stderr, "[overlay] test: the start screen picks %s\n", k_start_what[p]);
        else start_pick(p);
    }
}

/* The game exits with Settings open (the window closed, Alt+F4, the console
 * closed): what was changed is saved, as closing Settings would have.  A
 * display change still waiting for Keep is not: the values it replaced are
 * written, so a mode the monitor cannot show is never the next start's
 * (review round 2 N5).  Headless runs never write here. */
extern "C" void overlay_save_if_dirty(void) {
    /* headless too (Yuki no Hi 0.4.0): the click tests exit with Settings open the
     * same ways a player does; ILLBLEED_INI=none (the other tests) writes nothing */
    if (!g_dirty) return;
    g_dirty = false;
    if (g_revert.pending) {
        g_revert.pending = 0;
        g_hostopt.aspect = g_revert.aspect;
        g_hostopt.scale = g_revert.scale;
        g_hostopt.display_mode = g_revert.mode;
        g_hostopt.fullscreen_mode = g_revert.fstype;
        g_hostopt.fullscreen_res = g_revert.res;
        g_hostopt.fullscreen_refresh = g_revert.refresh;
        hostopt_preset_touch();
        revert_flags_restore(0, 6);
        fprintf(stderr, "[overlay] exit: the display change waiting for Keep is not saved\n");
    }
    if (save_settings()) fprintf(stderr, "[overlay] exit with unsaved changes: settings saved\n");
}
/* every exit() (the window's close, Settings' Quit, the console closed, a
 * script's end, a fatal error): what was changed and not yet saved is.
 * Registered at the first overlay vblank; overlay_save_if_dirty is a no-op
 * once the window's close path has saved. */
static void save_at_exit() { overlay_save_if_dirty(); }

/* Changes are written about a second after the first one (a slider dragged
 * is one write, not one per step), with Settings still open, so a crash, an
 * ended process or a shutdown that skips every exit path loses at most that
 * second (Yuki no Hi 0.4.0: the owner's settings came back as the first launch).
 * Not while something is still to be confirmed: a display change waiting for
 * Keep, the brightness test, an assist switched on whose notice comes at the
 * close; those are saved when answered, or at the close / exit as before.
 * After a failed write, retried every 10 s.  Each overlay vblank, paused
 * frames included; also registers the exit save. */
#define AUTOSAVE_S 1.0
#define AUTOSAVE_RETRY_S 10.0
static void autosave_tick() {
    static bool registered;
    if (!registered) {
        registered = true;
        atexit(save_at_exit);
    }
    static double since = -1.0;
    if (!g_dirty) { since = -1.0; return; }
    double t = now_s();
    if (since < 0.0) since = t;
    if (t - since < AUTOSAVE_S || t - g_save_failed_t < AUTOSAVE_RETRY_S) return;
    if (g_revert.pending || g_cal.on || g_confirm || g_prompt) return;
    if (g_open && g_menu == MENU_SETTINGS && assists_newly_on()) return;
    double age = t - since;
    g_dirty = false;
    since = -1.0;
    if (save_settings()) fprintf(stderr, "[overlay] settings saved (first change %.1f s ago)\n", age);
}

/* Options that apply only at the next start (process priority, the memory
 * cards, the daily update check): the values in effect, taken at the first
 * overlay frame (before the first-launch question can change any) */
static int g_start_prio = -1, g_start_upd = -1;
static void restart_capture() {
    if (g_start_prio >= 0) return;
    g_start_prio = g_hostopt.priority;
    g_start_upd = g_hostopt.update_check;
}
/* the labels of the changed ones, ", " between; 0 when there are none */
static int restart_pending(char *out, size_t cap) {
    const char *w[3];
    int n = 0;
    if (g_hostopt.vmu_cards != vmucards_session_count()) w[n++] = "Memory cards";
    if (g_start_prio >= 0 && g_hostopt.priority != g_start_prio) w[n++] = "Process priority";
    if (g_start_upd == 0 && g_hostopt.update_check) w[n++] = "Check for updates automatically";
    out[0] = 0;
    for (int i = 0; i < n; i++)
        snprintf(out + strlen(out), cap - strlen(out), "%s%s", i ? (i == n - 1 ? " and " : ", ") : "", w[i]);
    return n;
}
void overlay_restart_option(const char *label) {
    char t[200];
    if (restart_pending(t, sizeof t))
        note("%s applies the next time %s starts.", label, game_text_get()->product);
    else
        note("%s: back to what is in use now.", label);
}

static void set_open(bool open) {
    if (open == g_open) return;
    if (!open) g_quit_ask = false;   /* F1 with the quit question up: Settings closes, nothing quits */
    if (!open) g_title_ask = false;  /* likewise the title question: nothing is pressed */
    if (!open && g_cal.on) {   /* closing Settings (F1, Back) during the calibration: the old gamma back */
        g_cal.close_after = false;
        cal_end(false);
    }
    /* an assist switched on during this visit: ask once (the gameplay notice)
     * before closing; closing again while it is up keeps it (F1, Back) */
    if (!open && g_menu == MENU_SETTINGS && !g_notice_ok && !g_close_quiet && assists_newly_on()) {
        if (g_confirm) {
            notice_answer(true);
            return;
        }
        g_confirm = true;
        g_notice_focus = true;
        g_notice_sel = 0;
        listen_cancel();
        fprintf(stderr, "[overlay] gameplay notice: %d assist(s) switched on\n", assists_newly_on());
        return;
    }
    g_confirm = false;
    if (!open && g_menu == MENU_SETTINGS) revert_on_close();   /* a display change waiting for Keep is kept */
    if (open) notice_snapshot();
    g_open = open;
    g_snd_fresh = open;   /* the section it opens on: no MOVE (draw_menu) */
    if (!open && !g_close_quiet) ui_sound(UI_SND_BACK);
    if (!open) g_qm_return = false;   /* settings_back opens the quick menu again when it should */
    set_capture(menu_up());
    listen_cancel();   /* a rebind in progress ends with the menu */
    if (!open && g_dirty) {
        g_dirty = false;
        save_settings();
    }
    if (!open && g_menu == MENU_SETTINGS) {   /* a pop-up once Settings is closed: what needs a restart */
        char t[200];
        if (restart_pending(t, sizeof t)) {
            char m[300];
            snprintf(m, sizeof m, "Restart %s to apply: %s.", game_text_get()->product, t);
            overlay_message(m);
            fprintf(stderr, "[overlay] %s\n", m);
        }
    }
    fprintf(stderr, "[overlay] %s %s\n", g_menu == MENU_DEV ? "developer menu" : "settings", open ? "open" : "closed");
}

/* F1 (settings), Shift+F1 (developer menu, developer mode only): open that
 * menu, or close it when it is the one open */
static void toggle_menu(int menu) {
    if (g_prompt) return;
    /* hidden for players: say how to turn it on.  Before the quick menu goes:
     * Shift+F1 over it closed it without set_capture, and the game ran on
     * with an idle pad and keyboard (code review S-2); now it stays open */
    if (menu == MENU_DEV && !hostopt_developer() && !(g_open && g_menu == menu)) {
        overlay_message(k_dev_how);
        fprintf(stderr, "[overlay] developer menu: developer mode is off\n");
        return;
    }
    if (g_qm) {   /* F1 (or a row of it) over the quick menu: Settings in its place */
        g_qm = false;
        g_quit_ask = g_title_ask = false;
        qm_shut();
        fprintf(stderr, "[overlay] quick menu closed (Settings)\n");
    }
    if (g_open && g_menu == menu) {   /* F1 closes for good, as the pad's Back (the gameplay notice, if up, then
                                         returned to the quick menu: code review nit) */
        g_qm_return = false;
        set_open(false);
        return;
    }
    if (g_menu != menu) g_page_set = 0;
    if (g_cal.on) {   /* to the developer menu: the calibration is not kept */
        g_cal.close_after = false;
        cal_end(false);
    }
    if (g_open && g_menu == MENU_SETTINGS && menu != MENU_SETTINGS) revert_on_close();   /* its question goes away too */
    listen_cancel();   /* and with a switch to the other menu */
    g_menu = menu;
    set_open(true);
}

/* overlay_internal.h, for overlay_updates.cpp */
/* overlay_internal.h: the row helpers for overlay_updates.cpp (same look as every page) */
void ov_section(const char *name) { section(name); }
bool ov_button(const char *label, const char *value, const char *desc) { return opt_button(label, value, desc); }
bool ov_toggle(const char *label, bool v, const char *key, const char *desc) {
    return opt_toggle_raw(label, v, key, desc);
}
void ov_info(const char *text, int tone) {
    opt_info(text, tone == OV_GOOD ? C_OK : tone == OV_WARN ? C_WARN : tone == OV_TEXT ? C_TEXT2 : C_MUTED);
}
bool ov_button_note(const char *label, const char *value, const char *desc, const char *note) {
    return opt_button(label, value, desc, note);
}
bool ov_choice(const char *label, int *idx, const char *const *names, int n, const char *key, const char *desc,
               const char *note) {
    return opt_choice(label, idx, names, n, key, desc, note);
}
/* overlay_internal.h: for a game's own rows (overlay_illbleed.cpp, overlay_d2.cpp) */
bool ov_opt_toggle(const char *label, int *v, const char *key, const char *desc, const char *note) {
    return opt_toggle(label, v, key, desc, note);
}
bool ov_opt_toggle_raw(const char *label, bool v, const char *key, const char *desc, const char *note) {
    return opt_toggle_raw(label, v, key, desc, note);
}
bool ov_opt_choice(const char *label, int *idx, const char *const *names, int n, const char *key, const char *desc,
                   const char *note) {
    return opt_choice(label, idx, names, n, key, desc, note);
}
bool ov_opt_slider(const char *label, int *v, int lo, int hi, int step, int div, const char *fmt, const char *zero,
                   const char *key, const char *desc, const char *note) {
    return opt_slider(label, v, lo, hi, step, div, fmt, zero, key, desc, note);
}
void ov_help_key(const char *keys, const char *what) { help_key(keys, what); }
void ov_changed() { changed(); }
void ov_progress(float f, const char *text) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float x = fpx(16.f), w = ImGui::GetContentRegionAvail().x - 2.f * x, bh = fmaxf(3.f, fpx(6.f)), fs = fpx(14.f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
    dl->AddText(g_f_body, fs, ImVec2(p.x + x, p.y + fpx(3.f)), C_TEXT2, text);
    float y = p.y + fpx(3.f) + fs + fpx(8.f);
    dl->AddRectFilled(ImVec2(p.x + x, y), ImVec2(p.x + x + w, y + bh), C_LINE, bh);
    if (f > 0.f) dl->AddRectFilled(ImVec2(p.x + x, y), ImVec2(p.x + x + w * f, y + bh), k_accent, bh);
    ImGui::Dummy(ImVec2(w, fs + bh + fpx(18.f)));
}void overlay_option_changed() { changed(); }
void overlay_close_game() {
    set_open(false);   /* saves what was changed */
    if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);   /* the window's close: pvr_display.c exits cleanly */
}

static void close_requested() {
    if (!g_close_req) return;
    g_close_req = false;
    if (g_close_back) settings_back();
    else set_open(false);
    g_close_back = false;
}

/* ---- headless click test ----
 * ILLBLEED_OVERLAY_CLICKS=<vblank>:<action>;... with ILLBLEED_WINDOW=0 drives
 * the menu as a player would, with the mouse, so pre-release checks go
 * through the same close and save paths: open[=<page key>] (like F1),
 * click=<widget label> (a checkbox or button), close (like F1 / Back).
 * The game sees the idle pad while the menu is open, as in play. */
struct click_step { uint64_t v; char act[112]; };
static click_step g_steps[16];
static int g_nsteps, g_step;

static void clicks_init() {
    static bool init;
    if (init) return;
    init = true;
    const char *e = getenv("ILLBLEED_OVERLAY_CLICKS");
    if (!e || !*e) return;
    if (!sh4rt_headless()) {
        fprintf(stderr, "[overlay] ILLBLEED_OVERLAY_CLICKS needs ILLBLEED_WINDOW=0\n");
        return;
    }
    while (*e && g_nsteps < 16) {
        const char *end = strchr(e, ';');
        size_t n = end ? (size_t)(end - e) : strlen(e);
        const char *colon = (const char *)memchr(e, ':', n);
        if (colon) {
            click_step &s = g_steps[g_nsteps++];
            s.v = strtoull(e, nullptr, 10);
            size_t an = n - (size_t)(colon + 1 - e);
            if (an >= sizeof s.act) an = sizeof s.act - 1;
            memcpy(s.act, colon + 1, an);
            s.act[an] = 0;
        }
        e += n;
        if (*e == ';') e++;
    }
    fprintf(stderr, "[overlay] click test: %d step(s)\n", g_nsteps);
}

static void headless_frame() {
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.f, 960.f);
    io.DeltaTime = 1.f / 60.f;
    build_frame(false);
    close_requested();
}

static void clicks_vblank(uint64_t v) {
    clicks_init();
    while (g_step < g_nsteps && g_steps[g_step].v <= v) {
        /* close-saved: close once the player's save is done (written on the
         * writer thread and its message shown: sh4rt_ss_player_busy), so a
         * test of the menu's own save sees its result with the menu open
         * whatever the host's speed; at most 1800 vblanks later */
        if (!strcmp(g_steps[g_step].act, "close-saved") && sh4rt_ss_player_busy() && v < g_steps[g_step].v + 1800)
            break;
        const char *a = g_steps[g_step++].act;
        ctx_init(NULL);
        ImGuiIO &io = ImGui::GetIO();
        if (!strncmp(a, "open", 4)) {
            int menu = MENU_SETTINGS, page = -1;
            if (a[4] == '=' && !page_by_key(a + 5, &menu, &page))
                fprintf(stderr, "[overlay] click test: no page \"%s\"\n", a + 5);
            if ((menu == MENU_DEV || (menu == MENU_SETTINGS && page == S_DEV)) && !hostopt_developer()) {
                /* as for a player: hidden until developer mode is on (ILLBLEED_DEVELOPER_MENU=1, --dev) */
                fprintf(stderr, "[overlay] click test: %s needs developer mode (ILLBLEED_DEVELOPER_MENU=1 or --dev)\n", a);
                continue;
            }
            if (g_open && g_menu != menu) set_open(false);
            g_menu = menu;
            set_open(true);
            g_page_set = page;
            headless_frame();
            g_page_set = -1;
            headless_frame();
        } else if (!strcmp(a, "prompt")) {   /* the first-launch question, as without illbleed.ini */
            g_prompt = true;
            set_capture(true);
            headless_frame();
        } else if (!strcmp(a, "close") || !strcmp(a, "close-saved")) {
            if (a[5] && sh4rt_ss_player_busy())
                fprintf(stderr, "[overlay] click test: v%llu close-saved: the save is still not done; closing anyway\n",
                        (unsigned long long)v);
            if (g_qm) qm_close(false);
            else set_open(false);
        } else if (!strcmp(a, "f1") || !strcmp(a, "shiftf1")) {   /* F1 / Shift+F1, as the window procedure takes them */
            toggle_menu(a[0] == 's' ? MENU_DEV : MENU_SETTINGS);
            if (menu_up()) headless_frame();
        } else if ((!strncmp(a, "key=", 4) || !strncmp(a, "keyhold=", 8)) && menu_up()) {
            /* key=<k>: a key pressed and let go over the menu (Enter, Space, Up ...);
             * keyhold=<k>,<frames>: held down for that many frames (ImGui's key
             * repeat starts after 0.275 s), then let go */
            static const struct { const char *n; ImGuiKey k; } keys[] = {
                {"Enter", ImGuiKey_Enter}, {"Space", ImGuiKey_Space}, {"Up", ImGuiKey_UpArrow}, {"Down", ImGuiKey_DownArrow},
                {"Left", ImGuiKey_LeftArrow}, {"Right", ImGuiKey_RightArrow}, {"A", ImGuiKey_GamepadFaceDown}};
            const bool hold = a[3] == 'h';
            const char *kn = a + (hold ? 8 : 4);
            const char *comma = hold ? strchr(kn, ',') : nullptr;
            size_t kl = comma ? (size_t)(comma - kn) : strlen(kn);
            int frames = comma ? atoi(comma + 1) : 1;
            if (frames < 1) frames = 1;
            if (frames > 600) frames = 600;
            ImGuiKey k = ImGuiKey_None;
            for (auto &e : keys)
                if (strlen(e.n) == kl && !strncmp(kn, e.n, kl)) k = e.k;
            if (k == ImGuiKey_None || (hold && !comma)) {
                fprintf(stderr, "[overlay] click test: no key \"%s\"\n", kn);
            } else {
                io.AddKeyEvent(k, true);
                for (int i = 0; i < frames; i++) headless_frame();
                io.AddKeyEvent(k, false);
                if (menu_up()) headless_frame();
            }
        } else if (!strcmp(a, "esc")) {   /* Esc over the game, as the window procedure takes it */
            if (!menu_up() && esc_quick(true)) {
                qm_open();
                headless_frame();
            }
        } else if (!strcmp(a, "quick")) {   /* the quick menu, as Back alone opens it */
            if (g_open) set_open(false);
            qm_open();
            headless_frame();
        } else if (!strncmp(a, "qm", 2) && g_qm) {   /* qm=<row>, qmload=<k>, qmassist=<k>, qmx, qmy, qmright, qmback (overlay_quickmenu.cpp) */
            qm_do(qm_test(a, qm_context(false)));
            if (g_qm) headless_frame();
        } else if (!strncmp(a, "aspect=", 7) && g_open) {   /* the Display page's aspect combo, as a pick */
            int old_aspect = g_hostopt.aspect, old_scale = g_hostopt.scale, v2 = atoi(a + 7);
            if (v2 >= 0 && v2 < hostopt_naspects && v2 != old_aspect) {
                g_hostopt.aspect = v2;
                hostopt_apply_aspect(v2);
                display_changed(old_aspect, old_scale);
            }
        } else if (!strncmp(a, "click=", 6) && (g_open || g_prompt)) {
            snprintf(g_click.label, sizeof g_click.label, "%s", a + 6);
            g_click.seen = false;
            headless_frame();
            if (!g_click.seen) headless_frame();   /* scrolled into view */
            if (!g_click.seen) {
                fprintf(stderr, "[overlay] click test: \"%s\" not on the page\n", g_click.label);
            } else {
                ImVec2 c((g_click.min.x + g_click.max.x) * 0.5f, (g_click.min.y + g_click.max.y) * 0.5f);
                if (strncmp(a + 6, "Close", 5)) c.x = g_click.min.x + 8.f;   /* a checkbox's box */
                io.AddMousePosEvent(c.x, c.y);
                headless_frame();
                io.AddMouseButtonEvent(0, true);
                headless_frame();
                io.AddMouseButtonEvent(0, false);
                headless_frame();
                fprintf(stderr, "[overlay] click test: clicked \"%s\" at vblank %llu (menu %s)\n", g_click.label,
                        (unsigned long long)v, g_open ? "open" : "closed");
            }
            g_click.label[0] = 0;
        }
        fprintf(stderr, "[overlay] click test: v%llu %s -> menu %s, game pad %s, preset %s, aspect %d%s%s%s%s\n",
                (unsigned long long)v, a, g_open ? "open" : g_prompt ? "prompt" : g_qm ? "quick" : "closed",
                g_hostopt_capture ? "held idle" : "live", hostopt_preset_names[g_hostopt.preset], g_hostopt.aspect,
                g_revert.pending ? " (waiting for Keep)" : "", g_confirm ? " (gameplay notice)" : "",
                g_quit_ask ? " (quit question)" : "", g_title_ask ? " (title question)" : "");
        if (g_qm) {
            int csel = 0;
            const char *row = qm_test_row(&csel);
            fprintf(stderr, "[overlay] click test: v%llu quick menu column %d\n", (unsigned long long)v, qm_test_col());
            fprintf(stderr, "[overlay] click test: v%llu quick menu row \"%s\", column row %d\n", (unsigned long long)v, row,
                    csel);
        }
        if (g_cal.on || g_hostopt.gamma != GAMMA_DEFAULT || g_present_gamma != GAMMA_DEFAULT)
            fprintf(stderr, "[overlay] click test: v%llu gamma %.2f, presented %.2f%s\n", (unsigned long long)v,
                    g_hostopt.gamma / 100.0, g_present_gamma / 100.0, g_cal.on ? " (calibrating)" : "");
        if (g_quit_headless) {   /* Settings' Quit in a test: the window's close path (WM_DESTROY) without a window */
            fprintf(stderr, "[overlay] click test: v%llu quit: exiting\n", (unsigned long long)v);
            overlay_save_if_dirty();
            fflush(NULL);
            exit(0);
        }
    }
}

/* pad -> ImGui gamepad navigation */
static void feed_pad(ImGuiIO &io, const host_pad &p) {
    struct { uint16_t bit; ImGuiKey key; } map[] = {
        {0x0001, ImGuiKey_GamepadDpadUp}, {0x0002, ImGuiKey_GamepadDpadDown}, {0x0004, ImGuiKey_GamepadDpadLeft},
        {0x0008, ImGuiKey_GamepadDpadRight}, {0x1000, ImGuiKey_GamepadFaceDown}, {0x2000, ImGuiKey_GamepadFaceRight},
        {0x4000, ImGuiKey_GamepadFaceLeft}, {0x8000, ImGuiKey_GamepadFaceUp}, {0x0010, ImGuiKey_GamepadStart},
    };
    for (auto &m : map) io.AddKeyEvent(m.key, (p.buttons & m.bit) != 0);
    const float dz = 7849.f;
    auto an = [&](ImGuiKey k, float v) {
        float a = (v - dz) / (32767.f - dz);
        a = a < 0.f ? 0.f : a > 1.f ? 1.f : a;
        io.AddKeyAnalogEvent(k, a > 0.1f, a);
    };
    an(ImGuiKey_GamepadLStickLeft, -(float)p.lx);
    an(ImGuiKey_GamepadLStickRight, (float)p.lx);
    an(ImGuiKey_GamepadLStickUp, (float)p.ly);
    an(ImGuiKey_GamepadLStickDown, -(float)p.ly);
}

/* Back + RB / LB fired (pad_quick_chord): the menu that Back opened closes
 * with nothing latched, then Back and that shoulder alone are latched (they
 * reach the game only after release); anything else held keeps reaching it */
static void quick_chord_close(int quick) {
    if (g_open) {
        g_close_quiet = true;
        set_open(false);
        g_close_quiet = false;
    }
    if (g_qm) qm_close(true);
    hostopt_menu_closed((uint16_t)(PADC_XI_BACK | (quick == PADC_QSAVE ? PADC_XI_RB : PADC_XI_LB)), 0, 0);
}

/* The pad's shortcuts, once per vblank (the real pad, or in headless tests
 * the input script's BACK): Back pressed alone opens Settings or closes the
 * open menu (on the press; another button while that Back is held makes it a
 * chord and closes the screen it opened again, quietly; padcombo.h); with a
 * menu open B closes it (when nothing in it is being edited) and LB / RB
 * switch sections.  now_ms: real time with a window, else 60 vblanks a
 * second (deterministic for scripts).
 *
 * The pad keeps driving the game while another program has the focus (as a
 * console does; XInput has no focus), but Back does not open Settings then:
 * a player using the pad in another window would pause the game behind it.
 * A pad that goes away (unplugged, flat battery) with Back held comes back
 * with that Back as a held chord, not a fresh press. */
static void pad_shortcuts(const host_pad &p, uint32_t now_ms, bool focused) {
    static padc_state pc;
    static padc_r3_state r3;
    (void)now_ms;   /* no timed shortcut any more (the developer-mode L count is gone) */
    if (!p.connected) {
        padc_disconnected(&pc);
        padc_r3_disconnected(&r3);
        g_prev_buttons = 0;
        return;
    }
    uint16_t b = p.buttons, prev = g_prev_buttons, edge = (uint16_t)(b & ~prev);
    g_prev_buttons = b;
    if (focused && (edge || p.ly > 16000 || p.ly < -16000 || p.lx > 16000 || p.lx < -16000))
        g_pad_last = true;   /* the hints show the pad's buttons */
    {   /* R3 clicked: re-centre the camera (padcombo.h, freecam.c).  The
         * right stick past the free camera's dead zone while R3 is held is
         * RS + stick (nearer / farther), not a click; R3 mapped to a
         * Dreamcast button is that button only.  Back held at any moment of
         * the click makes it a chord (padc_step sees R3 as another button). */
        const float dz = 8689.f, rx = (float)p.rx, ry = (float)p.ry;
        int moved = rx * rx + ry * ry > dz * dz;
        int blocked = menu_up() || g_hostopt.map[XB_RTHUMB] != DCB_NONE;
        if (padc_r3_step(&r3, b, moved, blocked)) freecam_recentre_request();
    }
    static bool back_opened;   /* this hold of Back opened the Settings screen */
    int act = padc_step(&pc, b, p.lt, p.rt);
    /* a menu open in a window that has lost the focus ignores the pad: it is
     * used in the other program (review round 2 N11); the combo state above
     * still follows the buttons, so nothing fires on the way back */
    bool menu_unfocused = !focused && menu_up();
    if (menu_unfocused) act = PADC_NONE;
    {   /* Back + RB / LB (pad_quick_chord): when both are down, in either order
         * or together, whatever else is held (padc_step's chord wants Back
         * first and alone, and missed a press that was not just so).  The
         * quick menu that Back opened closes; Back and the shoulder are
         * latched (they reach the game only after release), nothing else: a
         * direction or run button held through the chord keeps reaching the
         * game.  Once per press: it fires again only after Back or both
         * shoulders are let go (LB, then RB added and LB let go, was a load
         * and then a save that replaced the load still pending). */
        static bool qc_held;
        int qc = PADC_NONE;
        if (g_hostopt.pad_quick_chord && (b & PADC_XI_BACK)) {
            int rb = (b & PADC_XI_RB) != 0, lb = (b & PADC_XI_LB) != 0;
            qc = rb && !lb ? PADC_QSAVE : lb && !rb ? PADC_QLOAD : PADC_NONE;
        }
        if (!(b & PADC_XI_BACK) || !(b & (PADC_XI_RB | PADC_XI_LB))) qc_held = false;
        bool over_game = !g_prompt && !g_start && (!(g_open || g_qm) || back_opened);
        if (qc && !qc_held) {
            qc_held = true;
            if (focused && !menu_unfocused && over_game) {
                fprintf(stderr, "[overlay] Back + %s: quick %s\n", qc == PADC_QSAVE ? "RB" : "LB",
                        qc == PADC_QSAVE ? "save" : "load");
                quick_chord_close(qc);
                back_opened = false;
                act = PADC_NONE;
                if (sh4rt_ss_quick_allowed()) sh4rt_ss_request(qc == PADC_QLOAD, NULL, 0);
            }
        }
    }
    if (act == PADC_SETTINGS && !g_prompt) {   /* on the press (padcombo.h) */
        back_opened = false;
        if ((g_open || g_qm) && g_quit_ask) quit_answer(false);   /* Back: the quit question cancelled, the menu stays */
        else if ((g_open || g_qm) && g_title_ask) title_answer(false);   /* likewise the title question */
        else if (g_open) {   /* Back closes Settings for good (B / Esc go back to the quick menu) */
            g_qm_return = false;
            set_open(false);
        } else if (g_qm) {
            ui_sound(UI_SND_BACK);
            qm_close(false);
        } else if (focused) {
            /* the quick menu over the game; Settings over the start screen */
            if (g_start) toggle_menu(MENU_SETTINGS);
            else qm_open();
            back_opened = g_open || g_qm;
        }
    } else if (act == PADC_CHORD && back_opened) {
        /* the press was a chord (Back + L, Steam Input, Windows): the screen
         * it opened goes away at once, and what is held now reaches the game
         * as before (not latched until released).  Back + RB / LB with the
         * quick save chord on (pad_quick_chord): a quick save / load, as F5 /
         * F9, and the shoulder is latched (it never reaches the game) */
        back_opened = false;
        int quick = g_hostopt.pad_quick_chord ? padc_quick_chord(b, p.lt, p.rt) : PADC_NONE;
        if (g_qm && quick) {
            quick_chord_close(quick);
            fprintf(stderr, "[overlay] Back + %s: quick %s\n", quick == PADC_QSAVE ? "RB" : "LB", quick == PADC_QSAVE ? "save" : "load");
            if (sh4rt_ss_quick_allowed()) sh4rt_ss_request(quick == PADC_QLOAD, NULL, 0);
        } else if (g_qm) {
            qm_close(true);
            fprintf(stderr, "[overlay] quick menu closed again: Back was a chord\n");
        } else if (g_open && g_menu == MENU_SETTINGS) {
            g_close_quiet = true;
            set_open(false);
            g_close_quiet = false;
            fprintf(stderr, "[overlay] settings closed again: Back was a chord\n");
        }
    }
    if (!(b & PADC_XI_BACK)) back_opened = false;
    if (g_qm && !g_open && !(b & PADC_XI_BACK) && !menu_unfocused) {   /* the quick menu: B (its questions: B cancels) */
        if (edge & 0x2000) {
            if (g_quit_ask) quit_answer(false);
            else if (g_title_ask) title_answer(false);
            else if (!qm_back()) qm_close(false);
        }
        return;
    }
    if (!g_open || (b & PADC_XI_BACK) || menu_unfocused) return;   /* Back held: LB is part of a chord (Back + L), not a section switch */
    if (g_cal.on) {   /* the calibration screen: B cancels it; LB / RB do nothing (A, X, the D-pad: draw_calib) */
        if (edge & 0x2000) cal_end(false);
        return;
    }
    if (g_confirm) {   /* the gameplay notice: B undoes (A / the D-pad: draw_notice) */
        if (edge & 0x2000) notice_answer(false);
        return;
    }
    if (g_quit_ask) {   /* the quit question: B cancels (A / the D-pad: draw_quit) */
        if (edge & 0x2000) quit_answer(false);
        return;
    }
    if (g_title_ask) {   /* the title question: B cancels (A / the D-pad: draw_title) */
        if (edge & 0x2000) title_answer(false);
        return;
    }
    if ((edge & 0x8000) && g_menu == MENU_SETTINGS && g_listen.action < 0) {   /* Y: Quit game */
        quit_open();
        return;
    }
    if ((edge & 0x0010) && g_menu == MENU_SETTINGS && g_listen.action < 0) {   /* Start: Title screen */
        title_open();
        return;
    }
    if ((edge & 0x2000) && g_listen.action >= 0) {   /* B: a rebind waiting for a key ends */
        listen_cancel();
        note("Binding unchanged");
        return;
    }
    /* B: close, as Esc does (no ImGui context yet: headless, nothing drawn, nothing being edited) */
    if ((edge & 0x2000) && g_listen.action < 0 &&
        (!g_ctx.load() || (!ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)))) {
        settings_back();   /* back to the quick menu when Settings came from it */
        return;
    }
    int np = npages(g_menu);
    if (edge & 0x0300) listen_cancel();   /* LB / RB: another section */
    if (edge & 0x0100) g_page_set = (g_page + np - 1) % np;
    if (edge & 0x0200) g_page_set = (g_page + 1) % np;
}

static bool app_focused();
/* the ImGui frame with a window: built and handed to the presenter */
static void window_frame(void *hwnd, int vk_present) {
    ctx_init((HWND)hwnd);
    g_mode = vk_present;
    if (!g_presented && g_mode >= 0 && (g_mode != 1 || overlay_vk_ready())) {
        g_presented = true;
        if (g_msg_early && g_toast) {   /* its full time from now (F-5) */
            double len = g_msg_until - g_msg_t0;
            g_msg_t0 = now_s();
            g_msg_until = g_msg_t0 + len;
        }
        g_msg_early = false;
    }
    bool menu = menu_up();
    bool visible = menu || g_hostopt.perf || g_hostopt.frame_graph || toast_live() || icon_live() || skip_live();
    if (!visible || g_mode < 0 || (g_mode == 1 && !overlay_vk_ready())) {
        publish(nullptr);
        return;
    }
    /* fast-forwarding (D2's cutscenes) runs many vblanks a frame of the
     * screen and presents a few pictures a second (pvr_display.c): the
     * overlay is built at most every 15 ms then, the last one stays up */
    if (!menu && spg_fast_forward()) {
        double now = now_s();
        if (now - g_skip_build_t < 0.015) return;
        g_skip_build_t = now;
    }
    ImGuiIO &io = ImGui::GetIO();
    if (menu) {   /* unfocused: the pad is the other program's (all released here) */
        static const host_pad none = {};
        feed_pad(io, app_focused() ? g_host_pad : none);
    }
    if (menu) io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    static bool was_menu;
    static int was_which = -1;
    int which = g_prompt ? 2 : g_open ? g_menu : g_qm ? 4 : 3;
    ImGui_ImplWin32_NewFrame();
    build_frame(menu && (!was_menu || which != was_which));
    close_requested();
    was_menu = menu_up();
    was_which = which;
    publish(overlay_snap_make(ImGui::GetDrawData()));
}

/* a window of this process is the foreground window */
static bool app_focused() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return fg && pid == GetCurrentProcessId();
}

/* ILLBLEED_OVERLAY_TEST_SKIP=<dir> (headless tests): while a skip indicator
 * is up, the overlay's frame is built every vblank (draw_skip logs each
 * kind once), and one frame of each kind (the hold's once half filled) is
 * drawn by the software rasteriser over a dark 1280x960 picture into
 * <dir>/skip_<kind>.bmp */
static void skip_test_vblank() {
    static int init;
    static const char *dir;
    if (!init) {
        init = 1;
        const char *e = getenv("ILLBLEED_OVERLAY_TEST_SKIP");
        dir = e && *e ? e : nullptr;
        if (dir) {
            CreateDirectoryA(dir, NULL);
            fprintf(stderr, "[overlay] test: skip indicators drawn headless into %s\n", dir);
        }
    }
    if (!dir || !skip_live()) return;
    ctx_init(NULL);
    ImGuiIO &io = ImGui::GetIO();
    const int W = 1280, H = 960;
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DeltaTime = 1.f / 60.f;
    static int written[3];
    build_frame(false);
    int k = g_skip_kind;
    if (written[k] || (k == SKIP_HOLD && g_skip_fill < 0.5f)) return;
    written[k] = 1;
    std::vector<uint32_t> argb((size_t)W * H, 0xFF202830u);
    overlay_soft_draw(ImGui::GetDrawData(), argb.data(), W, H, g_atlas, g_atlas_w, g_atlas_h);
    char path[1024];
    snprintf(path, sizeof path, "%s/skip_%s.bmp", dir, g_skip_kind == SKIP_HOLD ? "hold" : "forward");
    pvr_write_bmp(path, argb.data(), W, H);
}

extern "C" void overlay_vblank(sh4_ctx *c, void *hwnd, int vk_present) {
    g_sh4 = c;
    ui_sound_menu(menu_up() && (!hwnd || app_focused()));   /* menu sounds: only with a menu open and focused (ui_sound.h) */
    perf_vblank();
    if (hwnd) {
        static bool refresh_logged;
        if (!refresh_logged) {   /* the window exists and its start-up display mode is in effect */
            refresh_logged = true;
            refresh_log();
        }
        g_windowed = true;
        maple_input_xinput(&g_host_pad);
        static bool start_decided;   /* the first vblank with the window: the start screen or not */
        if (!start_decided) {
            start_decided = true;
            if (start_screen_wanted()) {
                g_start = true;
                set_capture(true);
                fprintf(stderr, "[overlay] start screen: the game is held at vblank %llu until Start\n",
                        (unsigned long long)holly_raise_count(0, 3));
            }
        }
        pad_shortcuts(g_host_pad, (uint32_t)GetTickCount64(), app_focused());
        if (hostopt_first_launch() && !g_prompt) {   /* no illbleed.ini yet: ask once */
            g_prompt = true;
            set_capture(true);
            fprintf(stderr, "[overlay] first launch: asking Original or Enhanced\n");
        }
        updates_vblank(g_prompt || (g_open && g_cal.on));   /* the updater: start-up work, its notices */
        /* the key layout changed for an older illbleed.ini (kbm_migrate_space):
         * said once in play (not under the start screen, a question or
         * Settings), and the ini saved with key_layout so no later start says it */
        if (!g_prompt && !g_start && !g_open) {
            if (const char *k = hostopt_take_keys_notice()) {
                overlay_message(k);
                hostopt_save();
            }
        }
    } else {
        host_pad sp;   /* headless: an input script's BACK (tests) */
        if (maple_input_script_hostpad(&sp)) pad_shortcuts(sp, (uint32_t)(holly_raise_count(0, 3) * 50 / 3), true);
    }
    kbm_vblank(c, hwnd);   /* before the free camera: this vblank's mouse movement, the capture */
    if (hwnd) pointer_update((HWND)hwnd);   /* in play too, not only paused (v0.7.31 play-test) */
    if (game_ops()->overlay_vblank) game_ops()->overlay_vblank(c);   /* Illbleed: the free camera, spot hints, title reset */
    if (g_qpf.QuadPart) revert_check();
    if (!hwnd) clicks_vblank(holly_raise_count(0, 3));
    if (!g_test) autosave_tick();
    if (!hwnd) skip_test_vblank();
    if (!hwnd || g_test) return;
    window_frame(hwnd, vk_present);
}

/* Pause (pvr_display.c): the Settings screen (not the Shift+F1 developer
 * menu, whose readouts are live) open in a window, and nothing waiting for
 * the game to run on: a save state (F5 / F9, a slot) or a bug report needs
 * safe points, so the emulation runs until they are taken. */
/* not while a save / load / report waits for its safe point: it needs the game
 * to run.  That wait is bounded (savestate.c SS_GIVE_UP, 2.5 s); in D2 build 2
 * it was not, and a quick save that never found a safe point kept Settings
 * from pausing the game for the rest of the session */
extern "C" int overlay_pauses(void) {
    return (g_start || g_qm || (g_open && g_menu == MENU_SETTINGS)) && g_win32 && !g_test && !sh4rt_ss_pending() &&
           !bugreport_busy();
}

/* about once a field while paused: the pad, the menu, the mouse capture;
 * the game's per-vblank hooks (free camera, spot hints, clicks) wait */
extern "C" void overlay_paused_frame(sh4_ctx *c, void *hwnd, int vk_present) {
    g_sh4 = c;
    if (!hwnd) return;
    ui_sound_menu(menu_up() && (!hwnd || app_focused()));   /* menu sounds: only with a menu open and focused (ui_sound.h) */
    sh4rt_ss_show_posted();   /* "Quick saved" for an F5 taken while paused */
    maple_input_xinput(&g_host_pad);
    pad_shortcuts(g_host_pad, (uint32_t)GetTickCount64(), app_focused());
    kbm_vblank(c, hwnd);
    pointer_update((HWND)hwnd);
    if (g_qpf.QuadPart) revert_check();
    updates_vblank(g_prompt || g_cal.on);
    autosave_tick();
    window_frame(hwnd, vk_present);
}

/* The mouse pointer is hidden over the window while the pad is in use (the
 * last input came from it and STILLBLEED has the focus), and back as soon as
 * the mouse really moves or a key or button is pressed.  Windows also sends
 * WM_MOUSEMOVE with no movement (a window shown or resized under a still
 * pointer): only a new position counts. */
static bool g_cursor_hidden;
static bool pointer_moved(intptr_t lp) {
    static intptr_t last = -1;
    bool moved = last != -1 && lp != last;
    last = lp;
    return moved;
}
static void pointer_update(HWND h) {
    bool want = g_pad_last && app_focused();
    if (want == g_cursor_hidden) return;
    g_cursor_hidden = want;
    POINT pt;
    if (GetCursorPos(&pt) && WindowFromPoint(pt) == h)   /* the pointer's shape now, as the next move would set it */
        SendMessageA(h, WM_SETCURSOR, (WPARAM)h, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
}

extern "C" int overlay_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp) {
    /* F1 and Esc act on the press, not on key auto-repeat (a held F1 toggled
     * the menu about 30 times a second) */
    bool repeat = (lp & (1 << 30)) != 0;
    /* the host's function keys (F5 / F9 quick saves, F12 bug report, F1 ...)
     * are not playing with the keyboard: a pad player who presses one keeps
     * the hidden pointer (it came back and stayed after F5 / F9) */
    const bool fkey = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp >= VK_F1 && wp <= VK_F24;
    if (((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !fkey) || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
        (msg == WM_MOUSEMOVE && pointer_moved(lp)))
        g_pad_last = false;   /* the hints show the keyboard's keys */
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && g_cursor_hidden) {   /* playing with the pad */
        SetCursor(NULL);
        return 1;
    }
    if (msg == WM_KEYDOWN && wp == VK_F1) {   /* F1: Settings; Shift+F1: the developer menu */
        if (!repeat) toggle_menu((GetKeyState(VK_SHIFT) & 0x8000) ? MENU_DEV : MENU_SETTINGS);
        return 1;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_open && g_listen.action >= 0) return 1;   /* cancels a rebind (listen_poll) */
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_open) {
        if (!repeat) {
            if (g_confirm) notice_answer(false);   /* the gameplay notice: undo */
            else if (g_quit_ask) quit_answer(false);   /* the quit question: cancel (Settings stays) */
            else if (g_title_ask) title_answer(false);   /* the title question: cancel (Settings stays) */
            else if (g_cal.on) cal_end(false);   /* the calibration: cancel (Settings stays, unless opened for it) */
            else settings_back();   /* back to the quick menu when Settings came from it */
        }
        return 1;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_start) return 1;   /* the start screen: nothing to close */
    /* Esc: the quick menu (opens it over the game; closes a column, then it) */
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && g_qm) {
        if (!repeat) {
            if (g_quit_ask) quit_answer(false);
            else if (g_title_ask) title_answer(false);
            else if (!qm_back()) qm_close(false);
        }
        return 1;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && !menu_up() && g_win32 && !g_test) {
        if (!esc_quick(!repeat)) return 0;   /* the game's Esc now (D2: a scene's fast-forward, a movie's skip) */
        if (!repeat) {
            kbm_esc_release();   /* in a window Esc also lets the mouse go (kbm.c never sees this key) */
            qm_open();
        }
        return 1;
    }
    /* Q: Settings' Quit game (not while a key is being rebound, the calibration or another question is up) */
    if (msg == WM_KEYDOWN && wp == 'Q' && g_open && g_menu == MENU_SETTINGS && !g_confirm && !g_quit_ask && !g_title_ask &&
        !g_cal.on && g_listen.action < 0 && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
        if (!repeat) quit_open();
        return 1;
    }
    /* T: Settings' Title screen (the same guards; over a game only, title_shown) */
    if (msg == WM_KEYDOWN && wp == 'T' && g_open && g_menu == MENU_SETTINGS && !g_confirm && !g_quit_ask && !g_title_ask &&
        !g_cal.on && g_listen.action < 0 && title_shown() && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
        if (!repeat) title_open();
        return 1;
    }
    if (!g_win32 || !menu_up()) return 0;
    /* Alt+F4 closes the game with a menu open too (DefWindowProc makes it SC_CLOSE) */
    if ((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F4) return 0;
    /* quick save / load and the bug report still work, except while a key is
     * being rebound: there F5 / F9 / F12 are the key tried (listen_poll says
     * they are reserved), never a save or a load */
    if (msg == WM_KEYDOWN && (wp == VK_F5 || wp == VK_F9 || wp == VK_F12) && g_listen.action < 0 && !g_start) return 0;
    if (g_listen.action >= 0 && g_listen.armed) {   /* rebinding: the next key or button is for listen_poll only */
        switch (msg) {
        case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_CHAR: case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: case WM_XBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        case WM_XBUTTONUP:
            return 1;
        }
    }
    ImGui_ImplWin32_WndProcHandler((HWND)hwnd, msg, (WPARAM)wp, (LPARAM)lp);
    switch (msg) {
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_CHAR:
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_SETCURSOR:
        return 1;
    }
    return 0;
}

/* GDI window: rasterise over what was just painted */
extern "C" void overlay_gdi_paint(void *dcp, int cw, int ch) {
    if (g_mode != 0 || !g_atlas) return;
    std::shared_ptr<OverlaySnap> s = overlay_snap_latest();
    if (!s || s->dd.CmdListsCount == 0) return;
    HDC dc = (HDC)dcp;
    static HDC mem;
    static HBITMAP bmp;
    static uint32_t *bits;
    static int bw, bh;
    if (!mem) mem = CreateCompatibleDC(dc);
    if (!bmp || bw != cw || bh != ch) {
        if (bmp) DeleteObject(bmp);
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = cw;
        bi.bmiHeader.biHeight = -ch;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void *p = nullptr;
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &p, NULL, 0);
        bits = (uint32_t *)p;
        bw = cw;
        bh = ch;
        if (!bmp) return;
        SelectObject(mem, bmp);
    }
    BitBlt(mem, 0, 0, cw, ch, dc, 0, 0, SRCCOPY);
    GdiFlush();
    overlay_soft_draw(&s->dd, bits, cw, ch, g_atlas, g_atlas_w, g_atlas_h);
    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
}

/* Direct3D 11 window: the overlay rasterised in software into a premultiplied
 * layer (hostopt.h).  Only the part the draw data's clip rectangles cover is
 * cleared and drawn, and that part together with the last frame's is
 * reported as changed, so a toast costs a small upload, not a full-screen one. */
extern "C" int overlay_layer(int w, int h, const uint32_t **px, int dirty[4]) {
    static std::vector<uint32_t> layer;
    static int lw, lh;
    static int last[4];                    /* the part drawn last time (x0 y0 x1 y1) */
    static const OverlaySnap *last_snap;
    dirty[0] = dirty[1] = dirty[2] = dirty[3] = 0;
    if (g_mode != 2 || !g_atlas || w <= 0 || h <= 0) return 0;
    std::shared_ptr<OverlaySnap> s = overlay_snap_latest();
    bool any = s && s->dd.CmdListsCount > 0;
    if (lw != w || lh != h) {
        layer.assign((size_t)w * h, 0u);
        lw = w;
        lh = h;
        last[0] = last[1] = last[2] = last[3] = 0;
        last_snap = nullptr;
        dirty[2] = w;
        dirty[3] = h;
    }
    if (s.get() == last_snap && !(dirty[2] > 0)) {   /* the same frame: nothing new */
        *px = layer.data();
        return any || last[2] > last[0];
    }
    last_snap = s.get();
    int nb[4] = {w, h, 0, 0};               /* the new frame's part */
    if (any) {
        const ImDrawData *dd = &s->dd;
        for (int n = 0; n < dd->CmdListsCount; n++) {
            const ImDrawList *cl = dd->CmdLists[n];
            for (int i = 0; i < cl->CmdBuffer.Size; i++) {
                const ImDrawCmd *c = &cl->CmdBuffer[i];
                int x0 = (int)((c->ClipRect.x - dd->DisplayPos.x) * dd->FramebufferScale.x);
                int y0 = (int)((c->ClipRect.y - dd->DisplayPos.y) * dd->FramebufferScale.y);
                int x1 = (int)ceilf((c->ClipRect.z - dd->DisplayPos.x) * dd->FramebufferScale.x);
                int y1 = (int)ceilf((c->ClipRect.w - dd->DisplayPos.y) * dd->FramebufferScale.y);
                nb[0] = ImMin(nb[0], ImMax(x0, 0));
                nb[1] = ImMin(nb[1], ImMax(y0, 0));
                nb[2] = ImMax(nb[2], ImMin(x1, w));
                nb[3] = ImMax(nb[3], ImMin(y1, h));
            }
        }
    }
    if (nb[2] <= nb[0] || nb[3] <= nb[1]) nb[0] = nb[1] = nb[2] = nb[3] = 0;
    /* the changed part: last time's and this time's */
    int u[4] = {w, h, 0, 0};
    const int *parts[2] = {last, nb};
    for (int k = 0; k < 2; k++) {
        const int *b = parts[k];
        if (b[2] <= b[0] || b[3] <= b[1]) continue;
        u[0] = ImMin(u[0], b[0]);
        u[1] = ImMin(u[1], b[1]);
        u[2] = ImMax(u[2], b[2]);
        u[3] = ImMax(u[3], b[3]);
    }
    if (u[2] > u[0] && u[3] > u[1]) {
        for (int y = u[1]; y < u[3]; y++) memset(&layer[(size_t)y * w + u[0]], 0, (size_t)(u[2] - u[0]) * 4);
        if (any) overlay_soft_draw_premul(&s->dd, layer.data(), w, h, g_atlas, g_atlas_w, g_atlas_h);
        if (!(dirty[2] > 0)) memcpy(dirty, u, sizeof u);
    }
    memcpy(last, nb, sizeof nb);
    *px = layer.data();
    return any || dirty[2] > dirty[0];
}

/* ---- tests: the rows of every Settings page (test_settings_help) ----
 * Builds each player page (not Developer) off screen for `game` with the
 * advanced options shown and the machine-dependent rows drawn (the Vulkan
 * rows, exclusive fullscreen's resolution and refresh, Try Vulkan again);
 * cb gets every row's page, label and description.  The options, the game
 * and the menu state are put back afterwards.  Returns the row count. */
extern "C" int overlay_settings_rows(int game, void (*cb)(void *u, const char *page, const char *label, const char *desc),
                                     void *u) {
    ctx_init(NULL);
    sh4rt_game_id was_game = g_sh4rt_game;
    hostopt was_opts = g_hostopt;
    bool was_open = g_open, was_prompt = g_prompt, was_start = g_start;
    int was_menu = g_menu;
    g_sh4rt_game = (sh4rt_game_id)game;
    g_hostopt.show_advanced = 1;
    g_hostopt.fullscreen_mode = DM_EXCLUSIVE;
    g_hostopt.vulkan_crashed = 1;
    g_hostopt.renderer = RENDERER_AUTO;
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.f, 720.f);
    io.DeltaTime = 1.f / 60.f;
    g_open = true;
    g_prompt = g_start = false;
    g_menu = MENU_SETTINGS;
    int n = 0;
    for (int p = 0; p < S_DEV; p++) {
        g_page_set = p;
        g_rows.all = true;
        build_frame(false);   /* the tab bar selects the page */
        g_page_set = -1;
        g_rows = {cb, u, k_skeys[p], true};
        build_frame(false);
        n += g_nav.count;
        g_rows = {};
    }
    g_sh4rt_game = was_game;
    g_hostopt = was_opts;
    g_open = was_open;
    g_prompt = was_prompt;
    g_start = was_start;
    g_menu = was_menu;
    return n;
}

/* ---- headless screenshot test ---- */
extern "C" void overlay_dump(const char *dir, uint64_t vblank, int slot, const uint32_t *scan, int sw, int sh) {
    static int init, page = -1, all, count;
    if (!init) {
        init = 1;
        const char *e = getenv("ILLBLEED_OVERLAY_TEST");
        if (e && *e && sh4rt_headless()) {
            g_test = true;
            all = !strcmp(e, "all");
            int m = 0, pg = 0;
            if (!strcmp(e, "prompt")) page = S_COUNT + D_COUNT;
            else if (!strcmp(e, "calibrate")) page = S_COUNT + D_COUNT + 1;   /* the brightness calibration (not in `all`) */
            else if (!strcmp(e, "start")) page = S_COUNT + D_COUNT + 2;       /* the start screen (not in `all`) */
            else if (!strcmp(e, "notice")) page = S_COUNT + D_COUNT + 3;      /* the gameplay notice (not in `all`) */
            else if (!strcmp(e, "toast")) page = S_COUNT + D_COUNT + 4;       /* a toast over the game (not in `all`) */
            else if (!strcmp(e, "quit")) page = S_COUNT + D_COUNT + 5;        /* Settings' quit question (not in `all`) */
            else if (!strcmp(e, "title")) page = S_COUNT + D_COUNT + 6;       /* Settings' title question (not in `all`) */
            else if (!strcmp(e, "quick")) page = S_COUNT + D_COUNT + 7;       /* the quick menu (not in `all`) */
            else if (!strcmp(e, "quickload")) page = S_COUNT + D_COUNT + 8;   /* ... its Quick load column */
            else if (!strcmp(e, "quickcam")) page = S_COUNT + D_COUNT + 9;    /* ... its Camera / movement column */
            else if (!strcmp(e, "quickassist")) page = S_COUNT + D_COUNT + 10;   /* ... its Assists column */
            else if (page_by_key(e, &m, &pg)) page = m == MENU_DEV ? S_COUNT + pg : pg;
            if (page < 0) page = S_DISPLAY;
            fprintf(stderr, "[overlay] test: menu screenshots at each frame dump (%s)\n", all ? "all pages" : e);
        } else if (e && *e) {
            fprintf(stderr, "[overlay] ILLBLEED_OVERLAY_TEST needs ILLBLEED_WINDOW=0\n");
        }
    }
    if (!g_test || !scan || sw <= 0 || sh <= 0) return;
    ctx_init(NULL);
    /* the base picture: the GPU's high-resolution slot, else the scan-out at 2x */
    static uint32_t *hi;
    uint32_t W = 0, H = 0;
    std::vector<uint32_t> rgba;
    if (slot >= 0 && pvr_vk_read_slot(slot, &hi, &W, &H) && W && H) {
        rgba.assign(hi, hi + (size_t)W * H);
    } else {
        W = (uint32_t)sw * 2;
        H = (uint32_t)sh * 2;
        rgba.resize((size_t)W * H);
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                uint32_t p = scan[(size_t)(y / 2) * sw + x / 2];   /* ARGB -> RGBA8 */
                rgba[(size_t)y * W + x] = 0xFF000000u | (p & 0xFF00u) | (p >> 16 & 255) | (p & 255) << 16;
            }
    }
    /* ILLBLEED_OVERLAY_TEST_SIZE=WxH: the menu at that window size, over the
     * picture stretched to it (nearest), to check layouts at any size */
    if (const char *ts = getenv("ILLBLEED_OVERLAY_TEST_SIZE")) {
        unsigned tw = 0, th = 0;
        if (sscanf(ts, "%ux%u", &tw, &th) == 2 && tw >= 64 && th >= 64 && tw <= 8192 && th <= 8192 && (tw != W || th != H)) {
            std::vector<uint32_t> big((size_t)tw * th);
            for (uint32_t y = 0; y < th; y++)
                for (uint32_t x = 0; x < tw; x++) big[(size_t)y * tw + x] = rgba[(size_t)(y * H / th) * W + x * W / tw];
            rgba.swap(big);
            W = tw;
            H = th;
        }
    }
    if (g_present_gamma != GAMMA_DEFAULT) {   /* as presented: the display gamma under the menu (hostopt_gamma_lut) */
        uint8_t lut[256];
        hostopt_gamma_lut(g_present_gamma, lut);
        for (uint32_t &p : rgba)
            p = (p & 0xFF000000u) | (uint32_t)lut[p >> 16 & 255] << 16 | (uint32_t)lut[p >> 8 & 255] << 8 | lut[p & 255];
    }
    bool vk = pvr_renderer_is_vulkan();
    if (vk) {
        /* the backend must own the font texture before the frame is built */
        std::vector<uint32_t> tmp(4);
        ImDrawData empty;
        overlay_vk_offscreen(&empty, tmp.data(), 1, 1, tmp.data());
    }
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H);
    io.DeltaTime = 1.f / 60.f;
    bool was_open = g_open, was_prompt = g_prompt;   /* a click test (ILLBLEED_OVERLAY_CLICKS) may have it open */
    int was_menu = g_menu;
    bool was_start = g_start, was_confirm = g_confirm, was_quit = g_quit_ask, was_title = g_title_ask;
    hostopt was_opts = g_hostopt;
    hostopt was_snap = g_open_snap;
    /* targets: the Settings pages, the developer pages, the first-launch
     * question; `all` skips the developer ones without developer mode */
    int t = all ? count % (S_COUNT + D_COUNT + 1) : page;
    count++;
    while (all && !hostopt_developer() && (t == S_DEV || (t >= S_COUNT && t < S_COUNT + D_COUNT)))
        t = count++ % (S_COUNT + D_COUNT + 1);
    bool start = t == S_COUNT + D_COUNT + 2, notice = t == S_COUNT + D_COUNT + 3, toast = t == S_COUNT + D_COUNT + 4;
    bool quit = t == S_COUNT + D_COUNT + 5, title = t == S_COUNT + D_COUNT + 6;
    int quick = t >= S_COUNT + D_COUNT + 7 && t <= S_COUNT + D_COUNT + 10 ? t - (S_COUNT + D_COUNT + 7) + 1 : 0;
    bool was_qm = g_qm;
    char was_msg[sizeof g_msg];
    memcpy(was_msg, g_msg, sizeof g_msg);
    bool was_toast = g_toast;
    double was_until = g_msg_until, was_t0 = g_msg_t0;
    int was_ind = g_ind_kind;
    double was_ind_t0 = g_ind_t0;
    if (toast) {   /* ILLBLEED_OVERLAY_TEST_TOAST=<text>, else an F5 confirmation, fully faded in */
        const char *tt = getenv("ILLBLEED_OVERLAY_TEST_TOAST");
        const char *ti = getenv("ILLBLEED_OVERLAY_TEST_ICON");   /* save / load: the quick save / load indicator */
        if (ti && (!strcmp(ti, "save") || !strcmp(ti, "load"))) {
            bool ld = !strcmp(ti, "load");
            overlay_save_indicator(ld, ld ? "Quick save loaded" : "Quick saved 17:06:22");
            const char *ts = getenv("ILLBLEED_OVERLAY_TEST_ICON_T");   /* seconds into it (default 0.8: steady) */
            g_ind_t0 -= ts && *ts ? atof(ts) : 0.8;
            g_msg_t0 -= 1.0;   /* the text, when that is what shows */
        } else {
            overlay_message(tt && *tt ? tt : "Quick saved 17:06:22");
            g_msg_t0 -= 1.0;
        }
    }
    g_open = !start && !toast && !quick;
    g_start = start;
    g_qm = quick != 0;
    g_prompt = t == S_COUNT + D_COUNT;
    if (notice) {   /* as after switching One-hit kills on in this visit */
        t = S_ACCESS;
        g_open_snap = g_hostopt;
        g_open_snap.cheat_one_hit_kill = 0;
        g_hostopt.cheat_one_hit_kill = 1;
        g_confirm = true;
        g_notice_sel = 0;
    }
    if (quit) {   /* Settings > Quit game picked: the question, Cancel selected */
        t = S_DISPLAY;
        g_quit_ask = true;
        g_quit_sel = 1;
    }
    if (title) {   /* Settings > Title screen picked: the question, Cancel selected */
        t = S_DISPLAY;
        g_title_ask = true;
        g_title_sel = 1;
    }
    /* ILLBLEED_OVERLAY_TEST_ADVANCED=1: the advanced options shown;
     * ILLBLEED_OVERLAY_TEST_FOCUS=<row label>: that row selected */
    if (const char *adv = getenv("ILLBLEED_OVERLAY_TEST_ADVANCED")) g_hostopt.show_advanced = atoi(adv) != 0;
    /* ILLBLEED_OVERLAY_TEST_PAD=1: the hints as after pad input (LB / RB,
     * A, B ...), =0 as after the keyboard; unset: as the run left them */
    bool was_pad = g_pad_last;
    if (const char *tp = getenv("ILLBLEED_OVERLAY_TEST_PAD")) {
        if (*tp) g_pad_last = atoi(tp) != 0;
    }
    const char *tfocus = getenv("ILLBLEED_OVERLAY_TEST_FOCUS");
    g_nav.focus_label = tfocus && *tfocus ? tfocus : nullptr;
    if (!g_nav.focus_label) g_nav.sel = 0;
    bool cal = t == S_COUNT + D_COUNT + 1, was_cal = g_cal.on;
    int was_val = g_cal.val;
    if (cal && !was_cal) g_cal.val = g_hostopt.gamma;   /* the screen as it opens (ILLBLEED_GAMMA: that gamma's symbols) */
    g_cal.on = cal || was_cal;
    g_menu = t >= S_COUNT && !cal && !start && !toast && !quick ? MENU_DEV : MENU_SETTINGS;
    g_page_set = cal ? S_DISPLAY : quick ? -1 : t >= S_COUNT ? t - S_COUNT : t;
    if (quick) {   /* ILLBLEED_OVERLAY_TEST_FOCUS: a row ("Volume"), or in a column "save=<k>" / its row number */
        qm_reset(true);
        qm_test_view(quick - 1, tfocus);
    }
    /* the start screen: ILLBLEED_OVERLAY_TEST_PRESS=start|a|enter pressed on
     * its first frame with item ILLBLEED_OVERLAY_TEST_START_SEL (0..3)
     * selected; what it picks is logged ("the start screen picks ..."), not done */
    ImGuiKey press = ImGuiKey_None;
    int was_sel = g_start_sel;
    if (start) {
        const char *tp = getenv("ILLBLEED_OVERLAY_TEST_PRESS");
        if (tp && !strcmp(tp, "start")) press = ImGuiKey_GamepadStart;
        else if (tp && !strcmp(tp, "a")) press = ImGuiKey_GamepadFaceDown;
        else if (tp && !strcmp(tp, "enter")) press = ImGuiKey_Enter;
        const char *ts = getenv("ILLBLEED_OVERLAY_TEST_START_SEL");
        if (ts && *ts) g_start_sel = atoi(ts) & 3;
        if (press != ImGuiKey_None) {
            g_start_pick_log = true;
            io.AddKeyEvent(press, true);
        }
    }
    build_frame(false);   /* the tab bar selects the page on this frame */
    if (press != ImGuiKey_None) io.AddKeyEvent(press, false);
    g_page_set = -1;
    build_frame(false);
    g_start_pick_log = false;
    g_start_sel = was_sel;
    /* ILLBLEED_OVERLAY_TEST_HOVER=<widget label>: the mouse over that widget
     * (a checkbox's box, as the click test clicks it), so its tooltip is in
     * the screenshot; the mouse leaves again after the dump */
    const char *hover = getenv("ILLBLEED_OVERLAY_TEST_HOVER");
    bool hovered = false;
    if (hover && *hover) {
        snprintf(g_click.label, sizeof g_click.label, "%s", hover);
        g_click.seen = false;
        build_frame(false);
        if (!g_click.seen) build_frame(false);   /* scrolled into view */
        if (g_click.seen) {
            io.AddMousePosEvent(g_click.min.x + 8.f, (g_click.min.y + g_click.max.y) * 0.5f);
            build_frame(false);
            build_frame(false);
            hovered = true;
        } else {
            fprintf(stderr, "[overlay] test: hover \"%s\" not on the page\n", hover);
        }
        g_click.label[0] = 0;
    }
    g_cal.on = was_cal;
    g_cal.val = was_cal ? g_cal.val : was_val;
    ImDrawData *dd = ImGui::GetDrawData();
    char path[1024];
    std::vector<uint32_t> argb((size_t)W * H);
    for (size_t i = 0; i < argb.size(); i++) {
        uint32_t p = rgba[i];
        argb[i] = 0xFF000000u | (p & 0xFF00u) | (p >> 16 & 255) | (p & 255) << 16;
    }
    overlay_soft_draw(dd, argb.data(), (int)W, (int)H, g_atlas, g_atlas_w, g_atlas_h);
    snprintf(path, sizeof path, "%s/frame_%06llu_menu_soft.bmp", dir, (unsigned long long)vblank);
    pvr_write_bmp(path, argb.data(), (int)W, (int)H);
    if (vk) {
        std::vector<uint32_t> out((size_t)W * H);
        if (overlay_vk_offscreen(dd, rgba.data(), (int)W, (int)H, out.data())) {
            for (size_t i = 0; i < out.size(); i++) {
                uint32_t p = out[i];
                out[i] = 0xFF000000u | (p & 0xFF00u) | (p >> 16 & 255) | (p & 255) << 16;
            }
            snprintf(path, sizeof path, "%s/frame_%06llu_menu_vk.bmp", dir, (unsigned long long)vblank);
            pvr_write_bmp(path, out.data(), (int)W, (int)H);
        }
    }
    g_open = was_open;
    g_qm = was_qm;
    g_prompt = was_prompt;
    g_menu = was_menu;
    g_start = was_start;
    g_confirm = was_confirm;
    g_quit_ask = was_quit;
    g_title_ask = was_title;
    g_hostopt = was_opts;
    g_open_snap = was_snap;
    memcpy(g_msg, was_msg, sizeof g_msg);
    g_toast = was_toast;
    g_ind_kind = was_ind;
    g_ind_t0 = was_ind_t0;
    g_msg_until = was_until;
    g_msg_t0 = was_t0;
    g_nav.focus_label = nullptr;
    g_pad_last = was_pad;
    g_close_req = false;
    if (hovered) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
}
