/* STILLBLEED.exe's windows: Windows' light / dark app setting, per-monitor
 * DPI fonts, check boxes and radio buttons drawn by hand (their text must
 * stay readable in dark mode, where the themed ones ignore the text colour),
 * and a PNG of a window for the UI screenshot test (--ui-shot).  Win32 only:
 * uxtheme, dwmapi and WIC, all part of Windows. */
#ifndef STILLBLEED_SETUP_THEME_H
#define STILLBLEED_SETUP_THEME_H

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
    int dark, dpi;
    COLORREF bg, footer, line, text, sub, head, edit_bg, edit_text, accent, on_accent, err, box_border, box_fill, disabled;
    HBRUSH br_bg, br_footer, br_edit;
    HFONT font, head_font, bold_font;
} ui_theme;

/* 1 when Windows' "app mode" is dark (HKCU ... Themes\Personalize
 * AppsUseLightTheme = 0) */
int ui_system_dark(void);

/* colours, brushes and Segoe UI 9 pt (heading 12 pt) at dpi */
void ui_theme_make(ui_theme *t, int dark, int dpi);
void ui_theme_free(ui_theme *t);

/* the process's menus / common controls follow dark (uxtheme's preferred app
 * mode; a no-op before Windows 10 1903) */
void ui_app_dark(int dark);
/* the title bar (DWMWA_USE_IMMERSIVE_DARK_MODE) and the window's themed parts */
void ui_window_dark(HWND w, int dark);

enum { UI_BUTTON, UI_EDIT, UI_MULTIEDIT, UI_PROGRESS };
void ui_control_theme(HWND c, int dark, int kind);

/* owner-drawn check box / radio button (BS_OWNERDRAW): the box, the mark
 * and the label in the theme's colours */
void ui_draw_check(const DRAWITEMSTRUCT *d, const ui_theme *t, int checked, int radio);

/* a push button drawn by hand in dark mode (BS_OWNERDRAW; is_default: the
 * accent colour) */
void ui_draw_button(const DRAWITEMSTRUCT *d, const ui_theme *t, int is_default);

/* the window's DPI (GetDpiForWindow, else the system's) */
int ui_dpi_for(HWND w);

/* the window as it is on screen (PrintWindow, PW_RENDERFULLCONTENT) into a
 * PNG (WIC); 0 ok */
int ui_save_png(HWND w, const wchar_t *path);

#endif
