/* Light / dark, DPI fonts, hand-drawn check boxes, window PNGs (theme.h). */
#define COBJMACROS
#include "theme.h"

#include <dwmapi.h>
#include <objbase.h>
#include <uxtheme.h>
#include <wincodec.h>

#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

int ui_system_dark(void) {
    DWORD v = 1, cb = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS)
        return 0;
    return v == 0;
}

static HFONT make_font(int pt, int weight, int dpi) {
    LOGFONTW lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -MulDiv(pt, dpi, 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcscpy(lf.lfFaceName, L"Segoe UI");
    return CreateFontIndirectW(&lf);
}

void ui_theme_make(ui_theme *t, int dark, int dpi) {
    memset(t, 0, sizeof *t);
    t->dark = dark;
    t->dpi = dpi;
    if (dark) {
        t->bg = RGB(32, 32, 32);
        t->footer = RGB(43, 43, 43);
        t->line = RGB(60, 60, 60);
        t->text = RGB(242, 242, 242);
        t->sub = RGB(176, 176, 176);
        t->head = RGB(255, 255, 255);
        t->edit_bg = RGB(25, 25, 25);
        t->edit_text = RGB(235, 235, 235);
        t->accent = RGB(96, 205, 255);
        t->on_accent = RGB(0, 0, 0);
        t->err = RGB(255, 153, 164);
        t->box_border = RGB(200, 200, 200);
        t->box_fill = RGB(45, 45, 45);
        t->disabled = RGB(120, 120, 120);
    } else {
        t->bg = RGB(255, 255, 255);
        t->footer = RGB(243, 243, 243);
        t->line = RGB(223, 223, 223);
        t->text = RGB(26, 26, 26);
        t->sub = RGB(96, 96, 96);
        t->head = RGB(0, 51, 153);
        t->edit_bg = RGB(255, 255, 255);
        t->edit_text = RGB(26, 26, 26);
        t->accent = RGB(0, 95, 184);
        t->on_accent = RGB(255, 255, 255);
        t->err = RGB(196, 43, 28);
        t->box_border = RGB(118, 118, 118);
        t->box_fill = RGB(255, 255, 255);
        t->disabled = RGB(160, 160, 160);
    }
    t->br_bg = CreateSolidBrush(t->bg);
    t->br_footer = CreateSolidBrush(t->footer);
    t->br_edit = CreateSolidBrush(t->edit_bg);
    t->font = make_font(9, FW_NORMAL, dpi);
    t->bold_font = make_font(9, FW_SEMIBOLD, dpi);
    t->head_font = make_font(12, FW_NORMAL, dpi);
}

void ui_theme_free(ui_theme *t) {
    HGDIOBJ o[] = {t->br_bg, t->br_footer, t->br_edit, t->font, t->bold_font, t->head_font};
    for (size_t i = 0; i < sizeof o / sizeof o[0]; i++)
        if (o[i]) DeleteObject(o[i]);
    memset(t, 0, sizeof *t);
}

/* uxtheme's unnamed exports (by ordinal; Windows 10 1903 and later) */
typedef int(WINAPI *set_app_mode_fn)(int);
typedef BOOL(WINAPI *allow_dark_fn)(HWND, BOOL);
typedef void(WINAPI *refresh_fn)(void);

static int win_build(void) {
    typedef LONG(WINAPI * rtl_fn)(OSVERSIONINFOW *);
    static int b = -1;
    if (b < 0) {
        OSVERSIONINFOW v;
        memset(&v, 0, sizeof v);
        v.dwOSVersionInfoSize = sizeof v;
        rtl_fn f = (rtl_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        b = f && f(&v) == 0 ? (int)v.dwBuildNumber : 0;
    }
    return b;
}

static HMODULE uxtheme(void) {
    static HMODULE h;
    if (!h) h = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return h;
}

void ui_app_dark(int dark) {
    if (win_build() < 18362 || !uxtheme()) return;
    set_app_mode_fn f = (set_app_mode_fn)(void *)GetProcAddress(uxtheme(), MAKEINTRESOURCEA(135));
    refresh_fn r = (refresh_fn)(void *)GetProcAddress(uxtheme(), MAKEINTRESOURCEA(104));
    if (f) f(dark ? 2 : 3);   /* ForceDark / ForceLight: the window follows our choice, not a guess */
    if (r) r();
}

static void allow_dark(HWND w, int dark) {
    if (win_build() < 17763 || !uxtheme()) return;
    allow_dark_fn f = (allow_dark_fn)(void *)GetProcAddress(uxtheme(), MAKEINTRESOURCEA(133));
    if (f) f(w, dark ? TRUE : FALSE);
}

void ui_window_dark(HWND w, int dark) {
    BOOL v = dark ? TRUE : FALSE;
    allow_dark(w, dark);
    if (FAILED(DwmSetWindowAttribute(w, DWMWA_USE_IMMERSIVE_DARK_MODE, &v, sizeof v)))
        DwmSetWindowAttribute(w, 19, &v, sizeof v);   /* before Windows 10 20H1 */
}

void ui_control_theme(HWND c, int dark, int kind) {
    allow_dark(c, dark);
    switch (kind) {
    case UI_EDIT:
        SetWindowTheme(c, dark ? L"DarkMode_CFD" : NULL, NULL);
        break;
    case UI_MULTIEDIT:
    case UI_BUTTON:
        SetWindowTheme(c, dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        break;
    default:
        break;
    }
    SendMessageW(c, WM_THEMECHANGED, 0, 0);
}

int ui_dpi_for(HWND w) {
    typedef UINT(WINAPI * fn)(HWND);
    static fn f;
    static int tried;
    if (!tried) {
        f = (fn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
        tried = 1;
    }
    UINT d = f && w ? f(w) : 0;
    if (!d) {
        HDC dc = GetDC(NULL);
        d = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(NULL, dc);
    }
    return (int)d;
}

/* ------------------------------------------------------------ drawing */

static COLORREF mix(COLORREF a, COLORREF b, int pct_b) {
    return RGB((GetRValue(a) * (100 - pct_b) + GetRValue(b) * pct_b) / 100,
               (GetGValue(a) * (100 - pct_b) + GetGValue(b) * pct_b) / 100,
               (GetBValue(a) * (100 - pct_b) + GetBValue(b) * pct_b) / 100);
}

/* the box or circle, drawn 4x and scaled down with HALFTONE (smooth edges
 * without GDI+) */
static void draw_glyph(HDC dc, int x, int y, int s, const ui_theme *t, int checked, int radio, int enabled, COLORREF bg) {
    const int k = 4, S = s * k;
    HDC m = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, S, S);
    HGDIOBJ obm = SelectObject(m, bm);
    RECT all = {0, 0, S, S};
    HBRUSH bb = CreateSolidBrush(bg);
    FillRect(m, &all, bb);
    DeleteObject(bb);
    COLORREF border = enabled ? t->box_border : t->disabled;
    COLORREF acc = enabled ? t->accent : t->disabled;
    int pw = k * (t->dpi >= 144 ? 2 : 1);
    if (pw < k) pw = k;
    int r = radio ? S : S / 4;
    if (checked) {
        HBRUSH fb = CreateSolidBrush(acc);
        HPEN pn = CreatePen(PS_SOLID, 1, acc);
        HGDIOBJ ob = SelectObject(m, fb), op = SelectObject(m, pn);
        if (radio) Ellipse(m, 0, 0, S, S);
        else RoundRect(m, 0, 0, S, S, r, r);
        SelectObject(m, ob);
        SelectObject(m, op);
        DeleteObject(fb);
        DeleteObject(pn);
        if (radio) {
            HBRUSH db = CreateSolidBrush(t->on_accent);
            HPEN dp = CreatePen(PS_SOLID, 1, t->on_accent);
            ob = SelectObject(m, db);
            op = SelectObject(m, dp);
            int d = S * 3 / 10;
            Ellipse(m, d, d, S - d, S - d);
            SelectObject(m, ob);
            SelectObject(m, op);
            DeleteObject(db);
            DeleteObject(dp);
        } else {
            HPEN cp = CreatePen(PS_SOLID, S / 9 > 1 ? S / 9 : 2, t->on_accent);
            op = SelectObject(m, cp);
            POINT pt[3] = {{S * 24 / 100, S * 52 / 100}, {S * 42 / 100, S * 70 / 100}, {S * 77 / 100, S * 32 / 100}};
            Polyline(m, pt, 3);
            SelectObject(m, op);
            DeleteObject(cp);
        }
    } else {
        HBRUSH fb = CreateSolidBrush(enabled ? t->box_fill : bg);
        HPEN pn = CreatePen(PS_INSIDEFRAME, pw, border);
        HGDIOBJ ob = SelectObject(m, fb), op = SelectObject(m, pn);
        if (radio) Ellipse(m, 0, 0, S, S);
        else RoundRect(m, 0, 0, S, S, r, r);
        SelectObject(m, ob);
        SelectObject(m, op);
        DeleteObject(fb);
        DeleteObject(pn);
    }
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchBlt(dc, x, y, s, s, m, 0, 0, S, S, SRCCOPY);
    SelectObject(m, obm);
    DeleteObject(bm);
    DeleteDC(m);
}

void ui_draw_check(const DRAWITEMSTRUCT *d, const ui_theme *t, int checked, int radio) {
    HDC dc = d->hDC;
    RECT rc = d->rcItem;
    int enabled = !(d->itemState & ODS_DISABLED);
    /* the parent's background behind the control */
    HWND parent = GetParent(d->hwndItem);
    HBRUSH bgb = (HBRUSH)SendMessageW(parent, WM_CTLCOLORBTN, (WPARAM)dc, (LPARAM)d->hwndItem);
    COLORREF bg = t->bg;
    if (!bgb) bgb = t->br_bg;
    FillRect(dc, &rc, bgb);
    int s = MulDiv(16, t->dpi, 96), gap = MulDiv(8, t->dpi, 96);
    wchar_t text[1024];
    GetWindowTextW(d->hwndItem, text, 1024);
    HFONT f = (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0);
    HGDIOBJ of = SelectObject(dc, f ? f : t->font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    RECT tr = {rc.left + s + gap, rc.top, rc.right, rc.bottom};
    RECT calc = tr;
    DrawTextW(dc, text, -1, &calc, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    int th = calc.bottom - calc.top;
    int h = rc.bottom - rc.top;
    if (th < h) tr.top += (h - th) / 2;
    tr.bottom = tr.top + th;
    int line = tm.tmHeight;
    int gy = tr.top + (line - s) / 2;
    draw_glyph(dc, rc.left, gy, s, t, checked, radio, enabled, bg);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, enabled ? t->text : t->disabled);
    DrawTextW(dc, text, -1, &tr, DT_WORDBREAK | DT_NOPREFIX);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) {
        RECT fr = {tr.left - 2, tr.top, tr.left + (calc.right - calc.left) + 2, tr.bottom};
        SetTextColor(dc, t->text);
        SetBkColor(dc, bg);
        DrawFocusRect(dc, &fr);
    }
    SelectObject(dc, of);
}

void ui_draw_button(const DRAWITEMSTRUCT *d, const ui_theme *t, int is_default) {
    HDC dc = d->hDC;
    RECT rc = d->rcItem;
    int enabled = !(d->itemState & ODS_DISABLED), pressed = (d->itemState & ODS_SELECTED) != 0;
    HBRUSH pb = (HBRUSH)SendMessageW(GetParent(d->hwndItem), WM_CTLCOLORBTN, (WPARAM)dc, (LPARAM)d->hwndItem);
    FillRect(dc, &rc, pb ? pb : t->br_footer);
    COLORREF fill, border, text;
    if (is_default && enabled) {
        fill = pressed ? mix(t->accent, t->bg, 20) : t->accent;
        border = fill;
        text = t->on_accent;
    } else {
        fill = t->dark ? (pressed ? RGB(40, 40, 40) : RGB(55, 55, 55)) : (pressed ? RGB(235, 235, 235) : RGB(253, 253, 253));
        border = t->dark ? RGB(75, 75, 75) : RGB(208, 208, 208);
        text = enabled ? t->text : t->disabled;
    }
    int r = MulDiv(8, t->dpi, 96);
    HBRUSH fb = CreateSolidBrush(fill);
    HPEN pn = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, fb), op = SelectObject(dc, pn);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, r, r);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(fb);
    DeleteObject(pn);
    wchar_t s[256];
    GetWindowTextW(d->hwndItem, s, 256);
    HFONT f = (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0);
    HGDIOBJ of = SelectObject(dc, f ? f : t->font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);
    DrawTextW(dc, s, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) {
        RECT fr = rc;
        InflateRect(&fr, -MulDiv(3, t->dpi, 96), -MulDiv(3, t->dpi, 96));
        SetTextColor(dc, text);
        SetBkColor(dc, fill);
        DrawFocusRect(dc, &fr);
    }
    SelectObject(dc, of);
}

/* ------------------------------------------------------------ PNG */

static const GUID k_clsid_wic = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID k_iid_wic = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID k_png = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
static const GUID k_bgra32 = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f}};

int ui_save_png(HWND w, const wchar_t *path) {
    RECT wr;
    GetWindowRect(w, &wr);
    int W = wr.right - wr.left, H = wr.bottom - wr.top;
    HDC sdc = GetDC(NULL), m = CreateCompatibleDC(sdc);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ ob = SelectObject(m, bm);
    BOOL ok = PrintWindow(w, m, PW_RENDERFULLCONTENT);
    GdiFlush();
    if (bits)   /* opaque (GDI leaves the alpha byte 0) */
        for (int i = 0; i < W * H; i++) ((BYTE *)bits)[i * 4 + 3] = 255;
    int rc = -1;
    HRESULT ci = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IWICImagingFactory *f = NULL;
    IWICStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    if (ok && bits && SUCCEEDED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wic, (void **)&f))) {
        if (SUCCEEDED(IWICImagingFactory_CreateStream(f, &st)) &&
            SUCCEEDED(IWICStream_InitializeFromFilename(st, path, GENERIC_WRITE)) &&
            SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &k_png, NULL, &enc)) &&
            SUCCEEDED(IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Initialize(fr, NULL)) &&
            SUCCEEDED(IWICBitmapFrameEncode_SetSize(fr, (UINT)W, (UINT)H))) {
            WICPixelFormatGUID pf = k_bgra32;
            if (SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(fr, &pf)) && !memcmp(&pf, &k_bgra32, sizeof pf) &&
                SUCCEEDED(IWICBitmapFrameEncode_WritePixels(fr, (UINT)H, (UINT)W * 4, (UINT)(W * 4 * H), (BYTE *)bits)) &&
                SUCCEEDED(IWICBitmapFrameEncode_Commit(fr)) && SUCCEEDED(IWICBitmapEncoder_Commit(enc)))
                rc = 0;
        }
    }
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IWICStream_Release(st);
    if (f) IWICImagingFactory_Release(f);
    if (SUCCEEDED(ci)) CoUninitialize();
    SelectObject(m, ob);
    DeleteObject(bm);
    DeleteDC(m);
    ReleaseDC(NULL, sdc);
    return rc;
}
