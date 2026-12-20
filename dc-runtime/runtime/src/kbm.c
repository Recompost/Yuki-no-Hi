/* Keyboard and mouse on the host (kbm.h): key polling for the pad, Raw
 * Input mouse movement and buttons, and the cursor capture.
 *
 * Capture.  A click (any mouse button) in the game window's client area,
 * with no menu open, captures the mouse: the cursor is hidden and clipped to
 * the client area, Raw Input movement turns the camera and the mouse buttons
 * act as bindings.  The click that captures is not passed to the game.  The
 * capture ends when the window loses the focus (a click captures again), on
 * Esc in windowed mode, and it is suspended (cursor shown and free) while the
 * Settings screen or the developer menu is open; it resumes by itself
 * afterwards.  The game's own pause screens (event lock 0x8C1A41E8 == 3:
 * VISITOR STATUS and the map) keep the capture: the cursor stays hidden and
 * clipped and the wheel zooms the map; the movement never turns the view
 * there (not saved up for the return to play; kbm_capture_mode): on the map
 * it pans the map (kbm_map_pan_take, mapzoom.c), elsewhere it is dropped.
 * The mouse buttons there are the PC's: right = Back (B), the others nothing
 * (kbm_pause_mouse in kbm.h).  Up to v0.7.23 they released the cursor.  The
 * log has one "[kbm] mouse captured" line when the cursor is really taken
 * and one "[kbm] mouse released" line,
 * with the reason, when it is really freed.
 *
 * In fullscreen (borderless or exclusive; v0.7.32) no click is needed: a
 * press of a key bound to a game action (WM_KEYDOWN, not F1/F5/F9/F12, Alt or
 * Win) or a real mouse movement over the window (WM_MOUSEMOVE at a new
 * position, kbm_pointer_moved) engages the capture at the next vblank, as a
 * click does (kbm_auto_engage: the focus, no menu of ours, no start screen
 * or first-launch question, not on a pause screen).  After a release (focus
 * lost, Esc in a window) the next such input engages it again; the click
 * that brings the focus back still captures and is still kept from the game
 * (K.suppress, as before).  The log line names the reason ("fullscreen auto:
 * key" / "mouse moved").  Windowed: a click, as before.  A pad-only player
 * never clicks, presses a key or moves the mouse, so the cursor is never
 * captured (overlay.cpp pointer_update hides it while the pad is used).  The cursor is never clipped while another
 * window has the focus: the clip is re-applied every vblank only while the
 * game window is the foreground window, so Alt+Enter, a display-mode change
 * or a move of the window simply clips to the new client area.
 *
 * Keys are read with GetAsyncKeyState while a window of this process (or its
 * console) has the focus, as before; mouse buttons come from Raw Input and
 * count only while captured.  Keys that are down when a menu closes (Esc,
 * Enter) are ignored until released, so they do not reach the game.
 *
 * Tests: an input script's `keys=` and `mouse=` options (input_script.h) feed
 * virtual keys and mouse counts through the same mapping; scripted mouse
 * counts act without a capture (headless has no window).
 */
#include "kbm.h"
#include "replay.h"
#include "hostopt.h"
#include "sh4rt.h"
#include "display.h"
#include "mapzoom.h"
#include "titlereset.h"   /* the title screen (kbm_title_start) */
#include "gamedesc.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void maple_input_script_kbm(const uint8_t **keys, int *nkeys, float *mx, float *my);   /* maple_input.c */
float maple_input_script_wheel(void);   /* maple_input.c: the running script's wheel= at this vblank */

static struct {
    int engaged;          /* the player clicked: capture wanted */
    int active;           /* captured now (cursor hidden and clipped) */
    int hold;             /* captured, but the movement is dropped (the map / VISITOR STATUS) */
    int click_pending;    /* engaged by a click, not yet captured (the log line's reason) */
    int clipped;          /* we called ClipCursor */
    int used;             /* the mouse turned the view at least once */
    float rx, ry;         /* raw counts since the last vblank */
    float dx, dy;         /* this vblank's movement (counts) */
    float last_dx, last_dy;
    uint8_t mbtn[8];      /* raw mouse buttons down (vk 1..6) */
    uint8_t suppress[256];/* down when a menu closed / the click that captured: ignored until released */
    int was_menu;
    int refocus;          /* the first poll since the focus came back (kbm_key_gate) */
    int recentre;
    int abs_have;         /* an absolute-mode mouse's last position is known */
    long abs_x, abs_y;
    const uint8_t *ram;   /* guest RAM (kbm_vblank): the context binding's fight test */
    int wheel_raw;        /* WM_MOUSEWHEEL delta since the last vblank (120 a notch) */
    float wheel;          /* notches not taken yet (kbm_wheel_take) */
    float pan_x, pan_y;   /* movement on the map not taken yet (kbm_map_pan_take) */
    int auto_input;       /* KBM_IN_* seen since the last vblank (the fullscreen auto-capture) */
    int auto_pending;     /* engaged by the auto-capture, not yet captured (the log line's reason) */
    kbm_ptr ptr;          /* the pointer's last client position (kbm_pointer_moved) */
} K;
static int g_ctx_latch = -1, g_vctx_latch = -1;   /* the context binding: real keys, script keys */
static kbm_pause_mouse g_pm, g_vpm;               /* the mouse buttons on pause screens: real, script */


/* the game's event lock (KBM_LOCK_PAUSE: a pause screen) and title screen
 * through its descriptor (gamedesc.h kbm_event_lock / kbm_title): they were
 * read at Illbleed's addresses for every game (code review D-5) */
static uint32_t event_lock(const uint8_t *ram) {
    return ram && game_ops()->kbm_event_lock ? game_ops()->kbm_event_lock(ram) : 0;
}
static int on_pause_screen(void) { return event_lock(K.ram) == KBM_LOCK_PAUSE; }
/* the game's title screen now (titlereset.h TITLE_*) */
static int title_now(void) {
    return K.ram && game_ops()->kbm_title ? game_ops()->kbm_title(K.ram) : TITLE_NONE;
}
/* the title screen's Start (kbm_title_apply) on this poll's buttons, with a
 * log line as it goes down */
static void title_start(int *latch, kbm_down_fn down, void *user, const char *who, kbm_pad *out) {
    int was = *latch;
    if (kbm_title_apply(g_hostopt.kb, down, user, title_now(), latch, &out->buttons)) {
        out->any = 1;
        if (!was) fprintf(stderr, "[kbm] title screen: %s pressed Start\n", who);
    }
}
static int g_title_latch, g_vtitle_latch;   /* real keys, script keys */
/* the game's map is on screen (gamedesc.h kbm_on_map; Illbleed's) */
static int on_map(void) { return K.ram && game_ops()->kbm_on_map && game_ops()->kbm_on_map(K.ram); }

/* this vblank's movement (rx, ry: the captured counts; sx, sy: a script's
 * mouse=): on the map it pans the map, elsewhere it turns the view (the
 * captured part not while held: the other pause screens drop it) */
static void route_movement(float rx, float ry, float sx, float sy, int hold, int menu) {
    if (!menu && on_map()) {
        K.pan_x += rx + sx;
        K.pan_y += ry + sy;
        K.dx = K.dy = 0.f;
        return;
    }
    K.pan_x = K.pan_y = 0.f;   /* off the map: nothing saved up for the next time it opens */
    K.dx = menu ? 0.f : (hold ? 0.f : rx) + sx;
    K.dy = menu ? 0.f : (hold ? 0.f : ry) + sy;
}

/* the context binding (KA_CONTEXT) gives X in a fight, A otherwise, chosen
 * as it goes down (kbm_combat_from: the game mode word and the event lock) */
static int context_combat(int *latch, const int bind[KA_COUNT], kbm_down_fn down, void *user) {
    int held = kbm_action_held(bind, KA_CONTEXT, down, user);
    int was = *latch;
    int combat_now = 0;
    if (held && was < 0 && K.ram && game_ops()->kbm_combat)   /* the game's fight (Illbleed's words); others: A */
        combat_now = game_ops()->kbm_combat(K.ram);
    int combat = kbm_context_latch(latch, held, combat_now);
    if (held && was < 0) fprintf(stderr, "[kbm] context: %s\n", combat ? "attack (X, in a fight)" : "action (A)");
    return combat;
}

/* the keys as the game's pad: STILLBLEED's mapping, or the game's own layout
 * now (kbm.h kbm_game: D2's fight, menus and snowmobile) */
static kbm_layout_state g_lay, g_vlay;   /* real keys, script keys */
static void map_keys(int *latch, kbm_layout_state *st, kbm_down_fn down, void *user, kbm_pad *out) {
    const kbm_game *g = game_ops()->kbm;
    if (!g) {
        int combat = context_combat(latch, g_hostopt.kb, down, user);
        kbm_map(g_hostopt.kb, down, user, combat, out);
        return;
    }
    const kbm_layout *lay = K.ram && g->layout ? g->layout(K.ram) : NULL;
    float notches = K.wheel;   /* the wheel is the layout's: dropped where it has no part */
    if (lay && lay->wheel_game) notches = 0.f;   /* the game's code takes them */
    else K.wheel = 0.f;
    int ready = !lay || !g->wheel_ready || g->wheel_ready(K.ram, lay);
    if (kbm_map_layout(g_hostopt.kb, lay, st, down, user, notches, ready, holly_raise_count(0, 3), out))
        fprintf(stderr, "[kbm] vblank %llu: keys: %s\n", (unsigned long long)holly_raise_count(0, 3), lay ? lay->name : "plain");
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static HWND g_hwnd;
static int g_raw_registered;

/* The console's window, asked once.  GetConsoleWindow is a round trip to the
 * console host (conhost / OpenConsole, another process): a synchronous
 * NtDeviceIoControlFile that waits until that process answers.  It was asked
 * at every pad poll, on the emulation thread: with the console host off the
 * CPU (other processes busy) the game waited for it (owner's v0.7.21 session,
 * HM10A: 69.4 ms, "Waiting/Executive at ntdll+0x1664c7" = the ioctl's
 * return; with the console host suspended a call waits as long as the
 * suspension, timing.md).  The window does not change while the process
 * runs (main.c calls FreeConsole first thing, before this), so it is asked once,
 * at start-up (kbm_console_window_init) or else at the first poll. */
static HWND g_con_hwnd;
static int g_con_hwnd_known;
void kbm_console_window_init(void) {
    if (g_con_hwnd_known) return;
    g_con_hwnd = GetConsoleWindow();
    g_con_hwnd_known = 1;
}

static int window_focus(void) {
    if (!maple_input_host_enabled()) return 0;   /* headless: the console's focus is the user's, not ours */
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    if (!g_con_hwnd_known) kbm_console_window_init();
    if (g_con_hwnd && fg == g_con_hwnd) return 1;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static int phys_down(int vk) {
    if (kbm_is_mouse_button(vk)) return K.active && K.mbtn[vk & 7];
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

/* frees the cursor; the log line only when it was really taken (hidden or
 * clipped), so a release of an engaged-but-not-yet-captured mouse is silent */
static void release(const char *why) {
    int was = K.active || K.clipped;
    if (K.clipped) {
        ClipCursor(NULL);
        K.clipped = 0;
    }
    if (K.active) {
        K.active = 0;
        SetCursor(LoadCursor(NULL, IDC_ARROW));
    }
    if (was) fprintf(stderr, "[kbm] mouse released (%s)\n", why);
    K.hold = 0;
    K.click_pending = 0;
    K.auto_pending = 0;
    K.auto_input = 0;
    K.ptr.have = 0;   /* the next move after a release only sets the baseline */
    K.rx = K.ry = 0.f;
    K.abs_have = 0;
}

static void clip_now(void) {
    RECT rc;
    if (!g_hwnd || !GetClientRect(g_hwnd, &rc)) return;
    POINT a = {rc.left, rc.top}, b = {rc.right, rc.bottom};
    ClientToScreen(g_hwnd, &a);
    ClientToScreen(g_hwnd, &b);
    RECT s = {a.x, a.y, b.x, b.y};
    if (s.right <= s.left || s.bottom <= s.top) return;
    ClipCursor(&s);
    K.clipped = 1;
}

static void register_raw(HWND h) {
    if (g_raw_registered) return;
    RAWINPUTDEVICE d;
    d.usUsagePage = 0x01;   /* generic desktop */
    d.usUsage = 0x02;       /* mouse */
    d.dwFlags = 0;          /* only while the window is in the foreground */
    d.hwndTarget = h;
    g_raw_registered = RegisterRawInputDevices(&d, 1, sizeof d) ? 1 : -1;
    if (g_raw_registered < 0) fprintf(stderr, "[kbm] raw mouse input not available (%lu)\n", (unsigned long)GetLastError());
}

/* Esc pressed in a window: the mouse is let go (the README's rule).  Also
 * called by the overlay when its Esc opens the quick menu: it takes that key
 * before kbm_wndproc sees it, and the menu's Resume captured the mouse again
 * (only Alt+Tab freed it: code review S-4) */
void kbm_esc_release(void) {
    int w, h;
    if (K.engaged && display_current(&w, &h, NULL) == DM_WINDOWED) {
        K.engaged = 0;
        release("Esc");
    }
}

int kbm_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp) {
    (void)hwnd;
    switch (msg) {
    case WM_INPUT: {
        RAWINPUT ri;
        UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) return 0;
        if (ri.header.dwType != RIM_TYPEMOUSE) return 0;
        const RAWMOUSE *m = &ri.data.mouse;
        if (K.active && !(m->usFlags & MOUSE_MOVE_ABSOLUTE)) {   /* relative counts: no acceleration */
            K.rx += (float)m->lLastX;
            K.ry += (float)m->lLastY;
        } else if (K.active) {
            /* absolute positions (remote desktop, some tablets and virtual
             * machines): 0..65535 across the (virtual) screen.  The difference
             * between two reports, in pixels, stands in for counts.  Such a
             * pointer is not held by the cursor clip, so the turn ends where
             * the pointer meets the edge of the client's screen; a jump of more
             * than a quarter screen (pen back in range, a warp) is skipped. */
            int virt = (m->usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
            float w = (float)GetSystemMetrics(virt ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
            float h = (float)GetSystemMetrics(virt ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
            if (K.abs_have) {
                float dx = (float)(m->lLastX - K.abs_x) * w / 65535.f, dy = (float)(m->lLastY - K.abs_y) * h / 65535.f;
                if (fabsf(dx) < w * 0.25f && fabsf(dy) < h * 0.25f) {
                    K.rx += dx;
                    K.ry += dy;
                }
            }
            K.abs_x = m->lLastX;
            K.abs_y = m->lLastY;
            K.abs_have = 1;
        }
        USHORT f = m->usButtonFlags;
        static const struct { USHORT dn, up; int vk; } b[] = {
            {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, KBM_VK_LBUTTON},
            {RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP, KBM_VK_RBUTTON},
            {RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, KBM_VK_MBUTTON},
            {RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, KBM_VK_XBUTTON1},
            {RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, KBM_VK_XBUTTON2}};
        for (size_t i = 0; i < sizeof b / sizeof b[0]; i++) {
            if (f & b[i].dn) K.mbtn[b[i].vk] = 1;
            if (f & b[i].up) {
                K.mbtn[b[i].vk] = 0;
                K.suppress[b[i].vk] = 0;
            }
        }
        return 0;   /* DefWindowProc cleans up */
    }
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        if (!K.active && !g_hostopt_capture && window_focus()) {
            int vk = msg == WM_LBUTTONDOWN ? KBM_VK_LBUTTON : msg == WM_RBUTTONDOWN ? KBM_VK_RBUTTON
                     : msg == WM_MBUTTONDOWN ? KBM_VK_MBUTTON : (HIWORD(wp) == 2 ? KBM_VK_XBUTTON2 : KBM_VK_XBUTTON1);
            /* the capturing click is not an attack; on PRESS START BUTTON it
             * is Start (kbm_title_start), so it is not kept from the game */
            if (title_now() != TITLE_PRESS_START) K.suppress[vk] = 1;
            /* logged by kbm_vblank when the cursor is really taken: up to
             * v0.7.23 every click here logged "captured", also the clicks on
             * the map, which never captured (owner's v0.7.23 report: three
             * "captured" lines, no "released" line) */
            if (!K.engaged) K.click_pending = 1;
            K.engaged = 1;
            return 1;
        }
        return K.active;
    case WM_MOUSEWHEEL:
        if (!g_hostopt_capture && window_focus()) K.wheel_raw += GET_WHEEL_DELTA_WPARAM(wp);
        return 0;
    case WM_SETCURSOR:
        if (K.active && LOWORD(lp) == HTCLIENT) {
            SetCursor(NULL);
            return 1;
        }
        return 0;
    case WM_MOUSEMOVE:   /* the fullscreen auto-capture: a real move only (kbm_pointer_moved) */
        if (kbm_pointer_moved(&K.ptr, (long)(short)LOWORD(lp), (long)(short)HIWORD(lp))) K.auto_input |= KBM_IN_MOUSE_MOVE;
        return 0;
    case WM_KEYDOWN:
        if (!(lp & (1 << 30))) {   /* the fullscreen auto-capture: a game key's press */
            int vk = (int)wp;
            if (vk == VK_SHIFT) vk = (int)MapVirtualKeyW((UINT)((lp >> 16) & 0xFF), MAPVK_VSC_TO_VK_EX);
            else if (vk == VK_CONTROL) vk = (lp & (1 << 24)) ? VK_RCONTROL : VK_LCONTROL;
            int win = (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
            if (kbm_key_is_game_input(g_hostopt.kb, vk, win)) K.auto_input |= KBM_IN_KEY;
        }
        if (wp == VK_ESCAPE && !(lp & (1 << 30))) kbm_esc_release();
        return 0;   /* Esc is also a key the game may use (Start) */
    case WM_KILLFOCUS:
        if (K.engaged || K.active) {
            K.engaged = 0;
            release("focus lost");
        }
        return 0;
    }
    return 0;
}

void kbm_vblank(void *sh4ctx, void *hwnd) {
    sh4_ctx *c = (sh4_ctx *)sh4ctx;
    if (c && c->ram) K.ram = c->ram;
    int menu = g_hostopt_capture != 0;
    if (hwnd) {
        g_hwnd = (HWND)hwnd;
        register_raw(g_hwnd);
        int fg = GetForegroundWindow() == g_hwnd;
        if (!fg && K.engaged) {   /* never keep the cursor while another window has the focus */
            K.engaged = 0;
            release("not the foreground window");
        }
        uint32_t lock = c ? event_lock(c->ram) : 0;
        /* fullscreen: a game key or a real mouse move since the last vblank
         * engages the capture (kbm_auto_engage); input while a menu or a
         * pause screen is up, or without the focus, is dropped, not saved up */
        if (menu || !fg) K.ptr.have = 0;   /* our menu moves the pointer: a new baseline after it */
        if (!K.engaged && K.auto_input) {
            int dw, dh;
            int full = display_current(&dw, &dh, NULL) != DM_WINDOWED;
            if (kbm_auto_engage(full, fg, menu, lock, K.auto_input)) {
                K.engaged = 1;
                K.auto_pending = K.auto_input;
            }
        }
        K.auto_input = 0;
        int mode = kbm_capture_mode(K.engaged, fg, menu, lock);
        if (mode != KBM_CAP_OFF) {
            if (!K.active) {
                K.active = 1;
                K.rx = K.ry = 0.f;
                K.abs_have = 0;
                /* raw buttons are not seen without the focus: resync (no stuck button) */
                static const int mb[5] = {KBM_VK_LBUTTON, KBM_VK_RBUTTON, KBM_VK_MBUTTON, KBM_VK_XBUTTON1, KBM_VK_XBUTTON2};
                for (int i = 0; i < 5; i++) K.mbtn[mb[i]] = (GetAsyncKeyState(mb[i]) & 0x8000) != 0;
                SetCursor(NULL);
                fprintf(stderr, "[kbm] mouse captured (%s)\n",
                        K.click_pending                         ? "click"
                        : K.auto_pending & KBM_IN_KEY           ? "fullscreen auto: key"
                        : K.auto_pending & KBM_IN_MOUSE_MOVE    ? "fullscreen auto: mouse moved"
                                                                : "menu closed");
                K.click_pending = 0;
                K.auto_pending = 0;
            }
            clip_now();
        } else if (K.active || K.clipped) {
            release(menu ? "menu open" : "released");
        }
        /* the map / VISITOR STATUS: the movement is dropped below, every
         * vblank, so none is saved up for the return to play */
        K.hold = mode == KBM_CAP_HOLD;
    }
    /* keys held as a menu closes are ignored until released */
    if (K.was_menu && !menu) kbm_menu_closed();
    K.was_menu = menu;
    const uint8_t *keys;
    int nk;
    float mx, my;
    maple_input_script_kbm(&keys, &nk, &mx, &my);
    /* the view's, the map's pan's, or dropped (the other pause screens) */
    route_movement(K.active ? K.rx : 0.f, K.active ? K.ry : 0.f, mx, my, K.hold, menu);
    K.rx = K.ry = 0.f;   /* taken or dropped: never carried to a later vblank */
    K.wheel += (float)K.wheel_raw / 120.f + maple_input_script_wheel();
    K.wheel_raw = 0;
    if (menu) K.wheel = 0.f;
    if (K.dx != 0.f || K.dy != 0.f) {
        K.used = 1;
        K.last_dx = K.dx;
        K.last_dy = K.dy;
    }
}

void kbm_suppress_key(int vk) { K.suppress[vk & 0xFF] = 1; }

/* the overlay calls this where the menu closes: the Settings screen pauses
 * the emulation and closes from inside the pause (Space or Enter on Close),
 * so the game could poll the keys before the next kbm_vblank sees the change */
void kbm_menu_closed(void) {
    for (int vk = 0x07; vk < 256; vk++)
        if (GetAsyncKeyState(vk) & 0x8000) K.suppress[vk] = 1;
    /* the mouse buttons too: the click on Close (or one held as F1 closed)
     * must not reach the game as its binding, Action by default (review
     * round 2 N12).  Their state is the raw-input one (down_real), resynced
     * here as when the mouse is captured, so the suppression ends on release */
    static const int mb[5] = {KBM_VK_LBUTTON, KBM_VK_RBUTTON, KBM_VK_MBUTTON, KBM_VK_XBUTTON1, KBM_VK_XBUTTON2};
    for (int i = 0; i < 5; i++) {
        int down = (GetAsyncKeyState(mb[i]) & 0x8000) != 0;
        K.mbtn[mb[i]] = down;
        if (down) K.suppress[mb[i]] = 1;
    }
}

static int down_real(void *u, int vk) {
    (void)u;
    /* Alt+Enter is the fullscreen switch (pvr_display.c), never Enter's
     * binding (Action by default): Enter with Alt held is not down, and
     * kbm_suppress_key keeps it up until released */
    if (vk == VK_RETURN && phys_down(VK_MENU)) return 0;
    /* Windows' own chords are not game keys either: Alt+Tab / Win+Tab (Tab
     * is Map by default) and Ctrl+Esc / Alt+Esc (Esc is Start) reached the
     * game for the vblanks before the focus moved (round-1 review).  Kept
     * up until released, as after Alt+Enter. */
    int alt = phys_down(VK_MENU), win = phys_down(VK_LWIN) || phys_down(VK_RWIN);
    if ((vk == VK_TAB && (alt || win)) || (vk == VK_ESCAPE && (alt || win || phys_down(VK_CONTROL)))) {
        if (phys_down(vk)) K.suppress[vk] = 1;
        return 0;
    }
    /* mouse buttons: the raw-input state (resynced when captured), never
     * held over a focus change (WM_KILLFOCUS releases the capture) */
    if (kbm_is_mouse_button(vk)) return kbm_key_gate(K.suppress, vk, K.mbtn[vk & 7], 0) && K.active;
    return kbm_key_gate(K.suppress, vk, phys_down(vk), K.refocus);
}

/* the title screen's Start: a mouse button counts while the window has the
 * focus, captured or not (the click on PRESS START BUTTON is the one that
 * captures in a window); keys as for their bindings */
static int down_title(void *u, int vk) {
    if (kbm_is_mouse_button(vk)) return kbm_key_gate(K.suppress, vk, K.mbtn[vk & 7], 0);
    return down_real(u, vk);
}

void kbm_poll(kbm_pad *out) {
    static int had_focus;
    memset(out, 0, sizeof *out);
    if (!window_focus()) {
        K.recentre = 0;
        g_ctx_latch = -1;
        memset(&g_lay, 0, sizeof g_lay);
        had_focus = 0;
        return;
    }
    /* Focus just came back (Alt+Tab, a click, the task switcher): keys
     * already down were pressed for another window or for Windows' own
     * chords, so they are ignored until released.  The Alt+Tab rule in
     * down_real only sees Tab while Alt is still held; releasing Alt before
     * Tab returned the focus with Tab (Map by default) down, which opened
     * the map, and the next switch closed it (owner's v0.7.24 session).
     * Each key is checked as this poll asks for it (kbm_key_gate): v0.7.25
     * swept all 249 keys here with GetAsyncKeyState, on the emulation thread,
     * in the vblanks right after a focus change, when every call can wait on
     * the window manager's lock ("Waiting/WrResource" stalls of 40-50 ms in
     * the owner's v0.7.25-v0.7.30 sessions).  A key bound only in the other
     * context is not checked; it was not before v0.7.25 either. */
    K.refocus = !had_focus;
    had_focus = 1;
    /* the map / VISITOR STATUS: the right button is Back, the others nothing */
    uint32_t back = kbm_pause_mouse_step(&g_pm, on_pause_screen(), down_real, NULL);
    kbm_pause_wrap w = {&g_pm, down_real, NULL};
    map_keys(&g_ctx_latch, &g_lay, kbm_pause_down, &w, out);
    out->buttons |= back;
    out->any |= back != 0;
    title_start(&g_title_latch, down_title, NULL, "a confirm key or click", out);   /* PRESS START BUTTON only */
    K.recentre = out->lt != 0;
    K.refocus = 0;
}

/* an input script's keys= (kbm_key_held; tests) */
static int script_key_held(int vk) {
    const uint8_t *keys;
    int nk;
    float mx, my;
    maple_input_script_kbm(&keys, &nk, &mx, &my);
    for (int i = 0; i < nk; i++)
        if (keys[i] == vk) return 1;
    return 0;
}

/* one key as it is now, only while a window of ours has the focus, or held
 * by an input script (D2's movie skip: Esc / Enter, whatever they are bound
 * to).  A key held as a menu closed (kbm_menu_closed) or as the focus came
 * back stays up until released, as for the bindings: the Esc or Enter that
 * closed the quick menu skipped D2's movie (code review D-1) */
int kbm_key_held(int vk) {   /* through the replay tape (replay.h): D2's movie skip and fast-forward */
    if (replay_playing()) return (int)replay_tape(RP_KEY, 0);
    return (int)replay_tape(RP_KEY, script_key_held(vk) || (window_focus() && kbm_key_gate(K.suppress, vk, phys_down(vk), 0)));
}

#else /* !_WIN32 */
int kbm_key_held(int vk) {   /* an input script's keys= only */
    const uint8_t *keys;
    int nk, held = 0;
    float mx, my;
    maple_input_script_kbm(&keys, &nk, &mx, &my);
    for (int i = 0; i < nk; i++)
        if (keys[i] == vk) held = 1;
    return (int)replay_tape(RP_KEY, (uint64_t)held);
}

int kbm_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp) { (void)hwnd; (void)msg; (void)wp; (void)lp; return 0; }
void kbm_vblank(void *sh4ctx, void *hwnd) {
    sh4_ctx *c = (sh4_ctx *)sh4ctx;
    if (c && c->ram) K.ram = c->ram;
    (void)hwnd;
    const uint8_t *keys;
    int nk;
    float mx, my;
    maple_input_script_kbm(&keys, &nk, &mx, &my);
    route_movement(0.f, 0.f, mx, my, 0, 0);
    K.wheel += maple_input_script_wheel();
}
void kbm_poll(kbm_pad *out) { memset(out, 0, sizeof *out); }
void kbm_console_window_init(void) {}
void kbm_esc_release(void) {}
void kbm_menu_closed(void) {}

#endif

typedef struct { const uint8_t *k; int n; } vkeys;
static int down_virtual(void *u, int vk) {
    const vkeys *v = (const vkeys *)u;
    for (int i = 0; i < v->n; i++)
        if (v->k[i] == vk) return 1;
    return 0;
}

void kbm_map_virtual(const uint8_t *keys, int nkeys, kbm_pad *out) {
    vkeys v = {keys, nkeys};
    uint32_t back = kbm_pause_mouse_step(&g_vpm, on_pause_screen(), down_virtual, &v);
    kbm_pause_wrap w = {&g_vpm, down_virtual, &v};
    map_keys(&g_vctx_latch, &g_vlay, kbm_pause_down, &w, out);
    out->buttons |= back;
    out->any |= back != 0;
    title_start(&g_vtitle_latch, down_virtual, &v, "a scripted confirm key or click", out);   /* PRESS START BUTTON only */
    K.recentre = out->lt != 0;   /* no keys: released (a scripted R ends) */
}

/* the reads below change the guest (the games' cameras, look and map):
 * through the bug report's replay tape (replay.h) */
void kbm_mouse_delta(float *dx, float *dy) {
    *dx = K.dx;
    *dy = K.dy;
    replay_tape_f2(RP_MOUSE, dx, dy);
}

void kbm_map_pan_take(float *dx, float *dy) {
    *dx = K.pan_x;
    *dy = K.pan_y;
    K.pan_x = K.pan_y = 0.f;
    replay_tape_f2(RP_PAN, dx, dy);
}

int kbm_back_click(void) { return g_pm.back || g_vpm.back; }

int kbm_recentre_held(void) { return (int)replay_tape(RP_RECENTRE_KEY, (uint64_t)(K.recentre != 0)); }

float kbm_wheel_take(void) {
    float w = K.wheel, z = 0.f;
    K.wheel = 0.f;
    replay_tape_f2(RP_WHEEL, &w, &z);
    return w;
}

void kbm_get_status(kbm_status *s) {
    s->captured = K.active;
    s->engaged = K.engaged;
    s->used = K.used;
    s->last_dx = K.last_dx;
    s->last_dy = K.last_dy;
}
