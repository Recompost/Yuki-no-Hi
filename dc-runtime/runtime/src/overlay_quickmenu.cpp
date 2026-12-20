/* The quick menu: what Back pressed alone on the pad (Esc on the keyboard)
 * opens over the game; F1 still opens the full Settings screen.  overlay.cpp
 * owns opening, closing, the pause and the dialogs; this file draws the menu
 * and acts on its rows (qm_draw), with the Settings screen's colours and
 * faces (qm_look).  Shared code: the wordmark, the version, the area names of
 * quick saves and the camera / movement options come from the game's
 * descriptor (gamedesc.h); nothing here names a game.
 *
 * Look (approved mock-up, 1080p units, everything scaled with the window's
 * height so 16:10 and 4:3 keep the proportions): a panel at the left whose
 * right edge curves inward (a circle of radius 991.25: 400 px wide at
 * mid-height, 560 at the top and bottom), 2 px border along the curve, the
 * game dimmed behind it.  The focused row's band follows the curve, with the
 * accent rail at the left; a two-tone triangle (the Dreamcast light) sits on
 * the curve at the focused row, tip in at the text, and slides along it.
 * Quick load (and Camera / movement) open a second column with its own
 * inward curve (980 px at mid-height), behind the panel, sliding out.  All
 * shapes are vector geometry: the panels as strips under an anti-aliased
 * border, the triangle and the slider knob anti-aliased fills.
 *
 * Quick saves' pictures (qsmeta.h) are drawn as a grid of vertex-coloured
 * quads (96 x 54, the colours interpolated across each quad): no texture,
 * so every overlay backend (Vulkan, the software rasteriser behind GDI,
 * Direct3D 11 and the screenshot test) draws them unchanged.  The list is
 * read off the emulation thread (a worker), never on a frame.
 */
#include "overlay_internal.h"

extern "C" {
#include "hostopt.h"
#include "bugreport.h"
#include "gamedesc.h"
#include "qsmeta.h"
}
#include "savestate.h"   /* sh4rt_ss_request, sh4rt_ss_quick_allowed, SS_QUICK_BACKUPS (its own extern "C") */
#include "ui_sound.h"

#include <atomic>
#include <float.h>
#include <math.h>
#include <memory>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <vector>

/* ---- the rows ---- */
enum { R_RESUME, R_QSAVE, R_QLOAD, R_BRIGHT, R_VOLUME, R_CAMERA, R_ASSISTS, R_SETTINGS, R_BUG, R_CONTROLS, R_TITLE, R_QUIT,
       R_COUNT };
static const char *const k_rows[R_COUNT] = {"Resume",       "Quick save", "Quick load", "Brightness",
                                            "Volume",       "Camera / movement", "Assists", "All settings", "Bug report",
                                            "Controls",     "Title screen", "Quit game"};
static const bool k_rule_before[R_COUNT] = {false, false, false, true, false, false, false, true, false, false, true, false};
enum { COL_NONE, COL_LOAD, COL_CAMERA, COL_ASSISTS };
/* the Assists row is there when the game has assists in its table, Title
 * screen when the game has the soft reset (gamedesc.h) */
static bool row_shown(int i) {
    const game_assist *a;
    if (i == R_TITLE) return game_ops()->title_reset != 0;
    return i != R_ASSISTS || game_assists(&a) > 0;
}
/* a rule above the row (Title's goes to Quit when Title is not there) */
static bool rule_before(int i) { return k_rule_before[i] || (i == R_QUIT && !row_shown(R_TITLE)); }
/* the next shown row from sel, one step up (dir -1) or down (+1); past the
 * first or last shown row it goes round to the other end when wrap (a fresh
 * press, not key repeat), else it stays */
static int row_step(int sel, int dir, bool wrap) {
    int r = sel;
    for (int n = 0; n < R_COUNT; n++) {
        r += dir;
        if (r < 0 || r >= R_COUNT) {
            if (!wrap) return sel;
            r = dir > 0 ? 0 : R_COUNT - 1;
        }
        if (row_shown(r)) return r;
    }
    return sel;
}
/* the Assists column: a row is its label and switch, then its one-line description */
static const float k_assist_step = 96.f;

/* 1080p layout units (the mock-up's) */
static const float k_R = 991.25f, k_narrow1 = 400.f, k_narrow2 = 980.f, k_x0 = 56.f, k_lx = 540.f;
static const float k_row0 = 158.f, k_row_step = 54.f, k_rule_step = 20.f;
static const float k_tw = 176.f, k_th = 99.f, k_thumb_y0 = 246.f, k_thumb_gap = 26.f;
static const float k_segoe_em = 1.331f;   /* Segoe UI: line height / em (Bahnschrift: 1.0) */
enum { GW = 96, GH = 54 };   /* a picture's grid (QS_THUMB_W x QS_THUMB_H averaged 4 x 4) */

static struct {
    bool open;
    int sel = R_RESUME;
    int col;                /* the column open (COL_*) */
    int col_shown;          /* the column drawn (also while it slides back in) */
    int csel;               /* the column's focused row */
    float slide;            /* 0 shut .. 1 out */
    float tri_y = -1.f, ctri_y = -1.f;   /* the triangles' rows (animated), -1: jump */
    double confirm_until;   /* Quick load pressed once: again before this loads */
    double deny_until;      /* "No quick saves" shown until */
    int saving;             /* 1 a quick save asked for from the menu, 2 done this visit */
    char saved[16];         /* its time, "hh:mm" */
    double saved_t;         /* when the row showed it (the save icon first, then "Saved hh:mm"); -1: next frame */
    int saved_hold;         /* the screenshot test: 1 the icon, 2 the text, held */
    bool bug_asked;         /* a bug report asked for this visit */
    bool note;              /* the Assists column shows its note (the first assist switched on here) */
    bool focused;           /* the window had the focus at the last frame */
    bool test;              /* a headless test (the sounds are logged) */
} g_qm;

/* The menu's sounds: only while the menu is open in a focused window.  A
 * quick save / load made outside it (F5, F9, the pad chords) or finishing
 * after it closed (a load: the menu closes first) makes none. */
static void qm_snd(int id) {
    if (!g_qm.open || !g_qm.focused) return;
    ui_sound(id);
    if (g_qm.test) {   /* the headless tests check which sounds a step made */
        static const char *const k_names[] = {"move", "select", "back", "tick", "saved", "deny"};
        fprintf(stderr, "[overlay] quick menu sound: %s\n", id >= 0 && id < 6 ? k_names[id] : "?");
    }
}
static const double k_saved_icon_s = 1.0, k_saved_fade_s = 0.25;

/* ---- the quick saves: read by a worker ---- */
struct qm_save {
    int k;                  /* 0 the quick save, 1.. its backups */
    char path[1100];
    int64_t time;           /* Unix seconds */
    char area[64];
    bool pic;
    uint32_t grid[GW * GH]; /* 0xFFRRGGBB */
};
struct qm_list {
    std::vector<qm_save> s;
};
static std::mutex g_list_mx;
static std::shared_ptr<const qm_list> g_list;
static std::atomic<int> g_list_busy;
static std::atomic<bool> g_list_again;

static std::shared_ptr<const qm_list> list_now() {
    std::lock_guard<std::mutex> lk(g_list_mx);
    return g_list;
}

static void list_read(std::vector<std::string> paths) {
    auto out = std::make_shared<qm_list>();
    qs_meta *m = (qs_meta *)malloc(sizeof *m);
    for (size_t k = 0; k < paths.size(); k++) {
        struct _stat64 st;
        if (_stat64(paths[k].c_str(), &st) != 0) continue;
        qm_save s;
        memset(&s, 0, sizeof s);
        s.k = (int)k;
        snprintf(s.path, sizeof s.path, "%s", paths[k].c_str());
        s.time = (int64_t)st.st_mtime;
        if (m && qs_meta_read(s.path, m)) {
            s.time = m->time;
            snprintf(s.area, sizeof s.area, "%s", m->area);
            if (m->w == QS_THUMB_W && m->h == QS_THUMB_H) {
                s.pic = true;
                const int bx = QS_THUMB_W / GW, by = QS_THUMB_H / GH;
                for (int y = 0; y < GH; y++)
                    for (int x = 0; x < GW; x++) {
                        uint32_t r = 0, g = 0, b = 0;
                        for (int yy = 0; yy < by; yy++)
                            for (int xx = 0; xx < bx; xx++) {
                                uint32_t p = m->px[(size_t)(y * by + yy) * QS_THUMB_W + (size_t)(x * bx + xx)];
                                r += p >> 16 & 255;
                                g += p >> 8 & 255;
                                b += p & 255;
                            }
                        uint32_t n = (uint32_t)(bx * by);
                        s.grid[y * GW + x] = 0xFF000000u | (r / n) << 16 | (g / n) << 8 | (b / n);
                    }
            }
        }
        out->s.push_back(s);
    }
    free(m);
    std::lock_guard<std::mutex> lk(g_list_mx);
    g_list = out;
}

/* the list again (opening, after a quick save): on a worker, so the frame
 * never waits for the disk; sync (tests) reads it at once */
static void list_refresh(bool sync) {
    std::vector<std::string> paths;
    for (int k = 0; k <= SS_QUICK_BACKUPS; k++) {
        char p[1100];
        sh4rt_ss_quick_backup_path(k, p, sizeof p);
        paths.push_back(p);
    }
    if (sync) {
        list_read(paths);
        return;
    }
    if (g_list_busy.exchange(1)) {   /* one at a time: the running one reads again when done */
        g_list_again = true;
        return;
    }
    std::thread([paths]() {
        for (;;) {
            do {
                g_list_again = false;
                list_read(paths);
            } while (g_list_again.exchange(false));
            g_list_busy = 0;
            /* a request between the last check and the line above saw busy
             * and left it to this thread: read again (it was dropped, the
             * list stale after a save: code review nit) */
            if (!g_list_again.load() || g_list_busy.exchange(1)) break;
        }
    }).detach();
}

/* ---- drawing helpers ---- */
struct qm_geo {
    float q, W, H, cy0, R;
    float u(float v) const { return v * q; }
    /* the right edge of a panel narrow (1080p units) wide at mid-height, at y */
    float edge(float narrow, float y) const {
        float d = y - cy0, s = R * R - d * d;
        return narrow * q + R - sqrtf(s > 0.f ? s : 0.f);
    }
};

/* a strip filled between left(y) and right(y), y0..y1, n slices; no
 * anti-aliased fringe (the slices meet edge to edge; the border covers the
 * curve) */
template <class L, class Rt>
static void strip(ImDrawList *dl, L left, Rt right, float y0, float y1, int n, ImU32 col) {
    if (n < 1 || y1 <= y0) return;
    ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve(n * 6, (n + 1) * 2);
    unsigned base = dl->_VtxCurrentIdx;
    for (int i = 0; i <= n; i++) {
        float y = y0 + (y1 - y0) * (float)i / (float)n;
        dl->PrimWriteVtx(ImVec2(left(y), y), uv, col);
        dl->PrimWriteVtx(ImVec2(right(y), y), uv, col);
    }
    for (int i = 0; i < n; i++) {
        ImDrawIdx a = (ImDrawIdx)(base + 2u * (unsigned)i);
        dl->PrimWriteIdx(a);
        dl->PrimWriteIdx((ImDrawIdx)(a + 1));
        dl->PrimWriteIdx((ImDrawIdx)(a + 3));
        dl->PrimWriteIdx(a);
        dl->PrimWriteIdx((ImDrawIdx)(a + 3));
        dl->PrimWriteIdx((ImDrawIdx)(a + 2));
    }
}

/* the curve's border from y0 to y1 */
static void arc_line(ImDrawList *dl, const qm_geo &g, float narrow, float y0, float y1, ImU32 col) {
    int n = (int)fmaxf(8.f, (y1 - y0) / fmaxf(2.f, g.u(4.f)));
    if (n > 400) n = 400;
    ImVec2 pts[401];
    for (int i = 0; i <= n; i++) {
        float y = y0 + (y1 - y0) * (float)i / (float)n;
        pts[i] = ImVec2(g.edge(narrow, y), y);
    }
    dl->AddPolyline(pts, n + 1, col, 0, fmaxf(1.f, g.u(2.f)));
}

static ImU32 rgb(uint32_t c) { return IM_COL32(c >> 16 & 255, c >> 8 & 255, c & 255, 255); }
static ImU32 with_alpha(ImU32 c, float a) {
    int al = (int)((float)((c >> IM_COL32_A_SHIFT) & 255) * (a < 0.f ? 0.f : a > 1.f ? 1.f : a) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | ((ImU32)al << IM_COL32_A_SHIFT);
}

/* the accent's lighter tone: the triangle's upper half (the game's descriptor's, or 0xFF8A4C
 * beside Settings' orange); set by qm_draw */
static ImU32 g_acc_hi = IM_COL32(0xFF, 0x8A, 0x4C, 255);

/* the Dreamcast light on the curve at row cy: the tip in at the text */
static void triangle(ImDrawList *dl, const qm_geo &g, float narrow, float cy, ImU32 acc, float alpha) {
    float xe = g.edge(narrow, cy), d = cy - g.cy0, s = sqrtf(fmaxf(g.R * g.R - d * d, 0.f));
    float nx = s / g.R, ny = -d / g.R, tx = -ny, ty = nx;
    auto P = [&](float u, float v) { return ImVec2(xe + (nx * u + tx * v) * g.q, cy + (ny * u + ty * v) * g.q); };
    /* the glow: the mock-up's blurred triangle, as rings of falling alpha */
    {
        ImVec2 t[3] = {P(26.f, -26.f), P(26.f, 26.f), P(-20.f, 0.f)};
        ImVec2 c((t[0].x + t[1].x + t[2].x) / 3.f, (t[0].y + t[1].y + t[2].y) / 3.f);
        static const float k_sc[4] = {0.f, 0.55f, 1.05f, 1.75f};
        static const float k_al[4] = {0.62f, 0.5f, 0.24f, 0.f};
        ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        dl->PrimReserve(3 * 3 + 2 * 3 * 6, 1 + 3 * 3);   /* exactly what is written: the centre fan, two rings */
        unsigned base = dl->_VtxCurrentIdx;
        dl->PrimWriteVtx(c, uv, with_alpha(acc, k_al[0] * alpha));
        for (int r = 1; r < 4; r++)
            for (int i = 0; i < 3; i++)
                dl->PrimWriteVtx(ImVec2(c.x + (t[i].x - c.x) * k_sc[r], c.y + (t[i].y - c.y) * k_sc[r]), uv,
                                 with_alpha(acc, k_al[r] * alpha));
        auto V = [&](int r, int i) { return (ImDrawIdx)(base + (r == 0 ? 0u : 1u + 3u * (unsigned)(r - 1) + (unsigned)(i % 3))); };
        for (int i = 0; i < 3; i++) {
            dl->PrimWriteIdx(V(0, 0));
            dl->PrimWriteIdx(V(1, i));
            dl->PrimWriteIdx(V(1, i + 1));
        }
        for (int r = 1; r < 3; r++)
            for (int i = 0; i < 3; i++) {
                dl->PrimWriteIdx(V(r, i));
                dl->PrimWriteIdx(V(r + 1, i));
                dl->PrimWriteIdx(V(r + 1, i + 1));
                dl->PrimWriteIdx(V(r, i));
                dl->PrimWriteIdx(V(r + 1, i + 1));
                dl->PrimWriteIdx(V(r, i + 1));
            }
    }
    dl->AddTriangleFilled(P(22.f, -20.f), P(22.f, 20.f), P(-16.f, 0.f), with_alpha(acc, alpha));
    dl->AddTriangleFilled(P(22.f, -20.f), P(22.f, 0.f), P(-16.f, 0.f), with_alpha(g_acc_hi, alpha));
}

/* text with extra letter spacing; bold > 0 draws it again shifted (the
 * Settings screen's wordmark and headings) */
static float qm_tracked(ImDrawList *dl, ImFont *f, float size, ImVec2 p, ImU32 col, const char *t, float track, float bold) {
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
/* the top of a line whose capitals are centred on cy (as Settings' ytop) */
static float qm_ytop(ImFont *f, float size, float cy) { return floorf(cy + size * 0.36f - f->Ascent * size / f->FontSize); }
static float qm_textw(ImFont *f, float size, const char *t) { return f->CalcTextSizeA(size, FLT_MAX, 0.f, t).x; }
/* t cut to w with an ellipsis */
static void qm_fit(ImFont *f, float size, const char *t, float w, char *out, size_t cap) {
    snprintf(out, cap, "%s", t);
    if (qm_textw(f, size, out) <= w) return;
    size_t n = strlen(out);
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;   /* a whole UTF-8 character */
        char b[256];
        snprintf(b, sizeof b, "%.*s\xE2\x80\xA6", (int)n, out);
        while (n > 0 && b[n - 1] == ' ') {   /* no space before the ellipsis */
            n--;
            snprintf(b, sizeof b, "%.*s\xE2\x80\xA6", (int)n, out);
        }
        if (qm_textw(f, size, b) <= w || n == 0) {
            snprintf(out, cap, "%s", b);
            return;
        }
    }
}

static void hhmm(int64_t t, char *out, size_t cap) {
    time_t tt = (time_t)t;
    struct tm lt;
    if (localtime_s(&lt, &tt) != 0) { snprintf(out, cap, "--:--"); return; }
    snprintf(out, cap, "%02d:%02d", lt.tm_hour, lt.tm_min);
}
/* "Today  14:32", "Yesterday  22:18", "12 Dec  21:50" */
static void day_time(int64_t t, char *out, size_t cap) {
    static const char *const mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t tt = (time_t)t, now = time(NULL);
    struct tm a, b;
    char hm[16];
    hhmm(t, hm, sizeof hm);
    if (localtime_s(&a, &tt) != 0 || localtime_s(&b, &now) != 0) { snprintf(out, cap, "%s", hm); return; }
    time_t y = now - 86400;
    struct tm c;
    bool yest = localtime_s(&c, &y) == 0 && c.tm_year == a.tm_year && c.tm_yday == a.tm_yday;
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) snprintf(out, cap, "Today  %s", hm);
    else if (yest) snprintf(out, cap, "Yesterday  %s", hm);
    else snprintf(out, cap, "%d %s  %s", a.tm_mday, mon[a.tm_mon], hm);
}
/* "<area>  ·  <n> min ago" (either may be missing), fitted to w: the time-ago
 * is never cut; the area name is shortened first ("Attrac…") and dropped
 * when even a short one does not fit beside it */
static void save_line(const qm_save &s, ImFont *f, float size, float w, char *out, size_t cap) {
    int64_t ago = (int64_t)time(NULL) - s.time;
    char a[32] = "";
    time_t tt = (time_t)s.time, now = time(NULL);
    struct tm x, y;
    bool today = localtime_s(&x, &tt) == 0 && localtime_s(&y, &now) == 0 && x.tm_year == y.tm_year && x.tm_yday == y.tm_yday;
    if (ago >= 0 && ago < 60) snprintf(a, sizeof a, "just now");
    else if (ago >= 0 && ago < 3600) snprintf(a, sizeof a, "%d min ago", (int)(ago / 60));
    else if (ago >= 0 && today) snprintf(a, sizeof a, "%d h ago", (int)(ago / 3600));
    if (!s.area[0] || !a[0]) {
        qm_fit(f, size, s.area[0] ? s.area : a, w, out, cap);
        return;
    }
    static const char k_sep[] = "  \xC2\xB7  ";
    snprintf(out, cap, "%s%s%s", s.area, k_sep, a);
    if (qm_textw(f, size, out) <= w) return;
    char tail[64], area[96];
    snprintf(tail, sizeof tail, "%s%s", k_sep, a);
    float aw = w - qm_textw(f, size, tail);
    qm_fit(f, size, s.area, aw, area, sizeof area);
    /* worth keeping: at least three characters of the name before the ellipsis */
    size_t chars = 0;
    for (const char *p = area; *p; p++)
        if (((unsigned char)*p & 0xC0) != 0x80) chars++;
    if (aw > 0.f && chars >= 4 && qm_textw(f, size, area) <= aw) snprintf(out, cap, "%s%s", area, tail);
    else snprintf(out, cap, "%s", a);
}

/* ---- state ---- */
void qm_reset(bool sync) {
    g_qm.open = true;
    g_qm.sel = R_RESUME;
    g_qm.col = g_qm.col_shown = COL_NONE;
    g_qm.csel = 0;
    g_qm.slide = 0.f;
    g_qm.tri_y = g_qm.ctri_y = -1.f;
    g_qm.confirm_until = g_qm.deny_until = 0.0;
    g_qm.saving = 0;
    g_qm.saved[0] = 0;
    g_qm.saved_t = -1.0;
    g_qm.saved_hold = 0;
    g_qm.bug_asked = false;
    g_qm.note = false;
    list_refresh(sync);
}
void qm_shut() { g_qm.open = false; }

bool qm_back() {
    if (g_qm.col != COL_NONE) {
        g_qm.col = COL_NONE;
        qm_snd(UI_SND_BACK);
        return true;
    }
    qm_snd(UI_SND_BACK);
    return false;
}

void qm_saved(const char *msg, bool sync) {
    /* "Quick saved hh:mm:ss" */
    const char *t = strrchr(msg, ' ');
    if (t && strlen(t + 1) >= 5) snprintf(g_qm.saved, sizeof g_qm.saved, "%.5s", t + 1);
    else hhmm((int64_t)time(NULL), g_qm.saved, sizeof g_qm.saved);
    if (g_qm.saving == 1) qm_snd(UI_SND_SAVED);   /* with the save icon on the row */
    g_qm.saving = 2;
    g_qm.saved_t = -1.0;
    list_refresh(sync);
}

/* ---- actions ---- */
static const game_toggle *toggles(int *n) {
    const game_toggle *t = nullptr;
    *n = game_quick_toggles(&t);
    return t;
}
static int ncol_rows(int col) {
    if (col == COL_LOAD) {
        auto l = list_now();
        return l ? (int)l->s.size() : 0;
    }
    if (col == COL_ASSISTS) {
        const game_assist *a;
        return game_assists(&a);
    }
    int n = 0;
    toggles(&n);
    return n;
}

static void quick_save() {
    if (!sh4rt_ss_quick_allowed()) {   /* it says why (a toast) */
        qm_snd(UI_SND_DENY);
        return;
    }
    qm_snd(UI_SND_SELECT);
    g_qm.saving = 1;
    sh4rt_ss_request(0, NULL, 0);
    fprintf(stderr, "[overlay] quick menu: quick save asked for\n");
}

/* load save k of the list: 1 asked for (the menu closes) */
static bool quick_load(int k, double now) {
    auto l = list_now();
    if (!sh4rt_ss_quick_allowed()) {
        qm_snd(UI_SND_DENY);
        return false;
    }
    if (!l || l->s.empty() || k < 0 || k >= (int)l->s.size()) {
        qm_snd(UI_SND_DENY);
        g_qm.deny_until = now + 2.5;
        return false;
    }
    const qm_save &s = l->s[(size_t)k];
    qm_snd(UI_SND_SELECT);
    fprintf(stderr, "[overlay] quick menu: loading %s\n", s.path);
    if (s.k == 0) sh4rt_ss_request(1, NULL, 0);
    else sh4rt_ss_request(1, s.path, 0);
    return true;
}

static void toggle_flip(int i) {
    int n = 0;
    const game_toggle *t = toggles(&n);
    if (i < 0 || i >= n) return;
    if (t[i].choices && t[i].nchoices > 1) *t[i].value = (*t[i].value + 1) % t[i].nchoices;   /* the next, wrapping */
    else *t[i].value = !*t[i].value;
    if (t[i].changed) t[i].changed();
    overlay_option_changed();
    qm_snd(UI_SND_SELECT);
}

/* an assist switched at once (A, Right on, Left off, a click; no question): the same
 * option Settings' Assists page switches.  The first assist switched on from
 * the quick menu in a run shows the column's note (Settings keeps its own: the
 * notice as it closes) */
static bool g_note_done;
/* the main row's label: "Assists", or "Assists · On" while any is on (that
 * assists are on, not how many: the column lists which) */
static const char *assists_label() { return game_assists_on() ? "Assists \xC2\xB7 On" : "Assists"; }
static void assist_flip(int i) {
    const game_assist *a;
    int n = game_assists(&a);
    if (i < 0 || i >= n) return;
    *a[i].value = !*a[i].value;
    overlay_option_changed();
    qm_snd(UI_SND_SELECT);
    fprintf(stderr, "[overlay] quick menu: assist \"%s\" %s (%s = %d), row \"%s\"\n", a[i].label, *a[i].value ? "on" : "off",
            a[i].key, *a[i].value, assists_label());
    if (*a[i].value && !g_note_done) {
        g_note_done = true;
        g_qm.note = true;
    }
}

/* the slider's value set to nv (clamped) and applied once */
static void slider_put(int row, int nv) {
    int *v = row == R_BRIGHT ? &g_hostopt.gamma : &g_hostopt.volume;
    int lo = row == R_BRIGHT ? GAMMA_MIN : 0, hi = row == R_BRIGHT ? GAMMA_MAX : 100;
    nv = nv < lo ? lo : nv > hi ? hi : nv;
    if (nv == *v) return;
    *v = nv;
    if (row == R_BRIGHT) g_present_gamma = nv;
    else g_audio_volume_q15 = nv * 32768 / 100;
    overlay_option_changed();
    qm_snd(UI_SND_TICK);
}
static void slider_step(int row, int dir) {
    const int *v = row == R_BRIGHT ? &g_hostopt.gamma : &g_hostopt.volume;
    slider_put(row, *v + dir * 5);
}
/* the mouse on the bar: straight to the 5-grid value there (a value off the
 * grid from the ini or ILLBLEED_VOLUME / ILLBLEED_GAMMA, volume = 33, once
 * stepped past the target and back for ever: the game froze) */
static void slider_set(int row, float f) {
    int lo = row == R_BRIGHT ? GAMMA_MIN : 0, hi = row == R_BRIGHT ? GAMMA_MAX : 100;
    f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
    slider_put(row, lo + (int)floorf((float)(hi - lo) * f / 5.f + 0.5f) * 5);
}

/* activate row r (A, Enter, a click); returns a QM_DO_* for overlay.cpp */
static int qm_activate(int r, const qm_ctx &cx, double now) {
    switch (r) {
    case R_RESUME: qm_snd(UI_SND_SELECT); return QM_DO_CLOSE;
    case R_QSAVE: quick_save(); return QM_DO_NONE;
    case R_QLOAD:
        if (now < g_qm.confirm_until) {
            g_qm.confirm_until = 0.0;
            return quick_load(0, now) ? QM_DO_LOADED : QM_DO_NONE;
        }
        {
            auto l = list_now();
            if (!l || l->s.empty()) {
                qm_snd(UI_SND_DENY);
                g_qm.deny_until = now + 2.5;
                return QM_DO_NONE;
            }
        }
        qm_snd(UI_SND_SELECT);
        g_qm.confirm_until = now + 3.0;   /* the short confirm: A again */
        return QM_DO_NONE;
    case R_BRIGHT: case R_VOLUME: return QM_DO_NONE;
    case R_CAMERA:
        qm_snd(UI_SND_SELECT);
        g_qm.col = g_qm.col_shown = COL_CAMERA;
        g_qm.csel = 0;
        g_qm.ctri_y = -1.f;
        return QM_DO_NONE;
    case R_ASSISTS:
        if (!row_shown(R_ASSISTS)) return QM_DO_NONE;
        qm_snd(UI_SND_SELECT);
        g_qm.col = g_qm.col_shown = COL_ASSISTS;
        g_qm.csel = 0;
        g_qm.ctri_y = -1.f;
        return QM_DO_NONE;
    case R_SETTINGS: qm_snd(UI_SND_SELECT); return QM_DO_SETTINGS;
    case R_CONTROLS: qm_snd(UI_SND_SELECT); return QM_DO_CONTROLS;
    case R_BUG:
        if (bugreport_busy()) { qm_snd(UI_SND_DENY); return QM_DO_NONE; }
        qm_snd(UI_SND_SELECT);
        g_qm.bug_asked = true;
        bugreport_request("quick menu");
        return QM_DO_NONE;
    case R_TITLE:
        if (!cx.title_ok) { qm_snd(UI_SND_DENY); return QM_DO_NONE; }
        qm_snd(UI_SND_SELECT);
        return QM_DO_TITLE;
    case R_QUIT: qm_snd(UI_SND_SELECT); return QM_DO_QUIT;
    }
    return QM_DO_NONE;
}

static void open_load_column() {
    g_qm.col = g_qm.col_shown = COL_LOAD;
    g_qm.csel = 0;
    g_qm.ctri_y = -1.f;
    g_qm.confirm_until = 0.0;
}

/* the pad's X and Y anywhere in the menu (keys have no such shortcut): X is
 * the Quick save row's A, Y opens the Quick load column, each with its row
 * focused and any other column shut */
static void pad_x_save() {
    fprintf(stderr, "[overlay] quick menu: X: Quick save\n");
    g_qm.col = COL_NONE;
    g_qm.sel = R_QSAVE;
    g_qm.confirm_until = 0.0;
    quick_save();
}
static void pad_y_load(int nsaves, double now) {
    fprintf(stderr, "[overlay] quick menu: Y: Quick load (%d quick save%s)\n", nsaves, nsaves == 1 ? "" : "s");
    g_qm.sel = R_QLOAD;
    if (nsaves) {
        qm_snd(UI_SND_SELECT);
        open_load_column();
    } else {
        g_qm.col = COL_NONE;
        qm_snd(UI_SND_DENY);
        g_qm.deny_until = now + 2.5;
    }
}
/* ---- headless tests (overlay.cpp's click test and screenshot test) ---- */
static int row_by_label(const char *label) {
    for (int i = 0; i < R_COUNT; i++)
        if (!strcmp(label, k_rows[i])) return i;
    return -1;
}
int qm_test(const char *act, const qm_ctx &cx) {
    g_qm.focused = cx.focused;
    g_qm.test = cx.test;
    double now = ImGui::GetTime();
    if (!strncmp(act, "qm=", 3)) {   /* that row focused and activated, as A would */
        int r = row_by_label(act + 3);
        if (r < 0 || !row_shown(r)) { fprintf(stderr, "[overlay] click test: no quick menu row \"%s\"\n", act + 3); return QM_DO_NONE; }
        g_qm.sel = r;
        g_qm.col = COL_NONE;
        return qm_activate(r, cx, now);
    }
    if (!strncmp(act, "qmload=", 7)) {   /* the Quick load column's save k */
        open_load_column();
        int k = atoi(act + 7);
        return quick_load(k, now) ? QM_DO_LOADED : QM_DO_NONE;
    }
    if (!strncmp(act, "qmassist=", 9)) {   /* the Assists column's row k switched, as A */
        const game_assist *asst = nullptr;
        int k = atoi(act + 9);
        if (k < 0 || k >= game_assists(&asst)) {   /* the cursor would be drawn off the list */
            fprintf(stderr, "[overlay] click test: no Assists row %d\n", k);
            return QM_DO_NONE;
        }
        if (g_qm.col != COL_ASSISTS) qm_activate(R_ASSISTS, cx, now);
        g_qm.sel = R_ASSISTS;
        g_qm.csel = k;
        assist_flip(g_qm.csel);
        return QM_DO_NONE;
    }
    if (!strcmp(act, "qmright")) {
        if (g_qm.sel == R_QLOAD) open_load_column();
        else if (g_qm.sel == R_CAMERA || g_qm.sel == R_ASSISTS) qm_activate(g_qm.sel, cx, now);
        return QM_DO_NONE;
    }
    if (!strcmp(act, "qmx")) {   /* the pad's X: quick save */
        pad_x_save();
        return QM_DO_NONE;
    }
    if (!strcmp(act, "qmy")) {   /* the pad's Y: the Quick load column */
        auto l = list_now();
        pad_y_load(l ? (int)l->s.size() : 0, now);
        return QM_DO_NONE;
    }
    if (!strcmp(act, "qmback")) return qm_back() ? QM_DO_NONE : QM_DO_CLOSE;
    if (!strncmp(act, "qmslide=", 8)) {   /* qmslide=<Brightness|Volume>:<0..1>: the mouse on that slider's bar */
        char row[32];
        snprintf(row, sizeof row, "%s", act + 8);
        char *colon = strchr(row, ':');
        int r = colon ? (*colon = 0, row_by_label(row)) : -1;
        if (r != R_BRIGHT && r != R_VOLUME) { fprintf(stderr, "[overlay] click test: no slider \"%s\"\n", act + 8); return QM_DO_NONE; }
        int was = r == R_BRIGHT ? g_hostopt.gamma : g_hostopt.volume;
        g_qm.sel = r;
        g_qm.col = COL_NONE;
        slider_set(r, (float)atof(colon + 1));
        fprintf(stderr, "[overlay] click test: %s %d -> %d\n", k_rows[r], was, r == R_BRIGHT ? g_hostopt.gamma : g_hostopt.volume);
        return QM_DO_NONE;
    }
    if (!strncmp(act, "qmfocus=", 8)) {   /* that row focused (a key then acts on it: key=Enter) */
        int r = row_by_label(act + 8);
        if (r < 0 || !row_shown(r)) { fprintf(stderr, "[overlay] click test: no quick menu row \"%s\"\n", act + 8); return QM_DO_NONE; }
        g_qm.sel = r;
        g_qm.col = COL_NONE;
        return QM_DO_NONE;
    }
    return QM_DO_NONE;
}
int qm_test_col(void) { return g_qm.col; }
const char *qm_test_row(int *csel) {
    *csel = g_qm.csel;
    return k_rows[g_qm.sel];
}
/* the screenshot test: col (COL_*), focus a main row label or "save=<k>" / "<n>" in a column */
void qm_test_view(int col, const char *focus) {
    g_qm.col = g_qm.col_shown = col;
    g_qm.slide = col ? 1.f : 0.f;
    g_qm.sel = col == COL_LOAD ? R_QLOAD : col == COL_CAMERA ? R_CAMERA : col == COL_ASSISTS ? R_ASSISTS : R_RESUME;
    g_qm.csel = col == COL_LOAD ? 1 : 0;
    g_qm.note = false;
    if (focus && !strncmp(focus, "note", 4)) {   /* the Assists column with its note: "note" / "note=<row>" */
        g_qm.note = true;
        focus = focus[4] == '=' ? focus + 5 : "";
    }
    if (focus && !strncmp(focus, "saved=", 6)) {   /* the Quick save row just after a save: "saved=icon" / "saved=text" */
        g_qm.sel = R_QSAVE;
        g_qm.saving = 2;
        hhmm((int64_t)time(NULL), g_qm.saved, sizeof g_qm.saved);
        g_qm.saved_hold = !strcmp(focus + 6, "icon") ? 1 : 2;
    } else if (focus && *focus) {
        int r = row_by_label(focus);
        if (r >= 0 && !col) g_qm.sel = r;
        else if (!strncmp(focus, "save=", 5)) g_qm.csel = atoi(focus + 5);
        else if (col) g_qm.csel = atoi(focus);
    }
    int n = ncol_rows(col);
    if (g_qm.csel >= n) g_qm.csel = n > 0 ? n - 1 : 0;
    g_qm.tri_y = g_qm.ctri_y = -1.f;
}

/* ---- the frame ---- */
static float ease(float x) { return x * x * (3.f - 2.f * x); }

/* ILLBLEED_OVERLAY_TEST_ACCENT=settings (screenshots): Settings' orange in
 * place of the descriptor's accent, for a side-by-side look */
static bool accent_test_settings() {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("ILLBLEED_OVERLAY_TEST_ACCENT");
        v = e && !strcmp(e, "settings");
    }
    return v != 0;
}

int qm_draw(const qm_look &lk0, const qm_ctx &cx) {
    g_qm.focused = cx.focused;
    g_qm.test = cx.test;
    /* the game's accent (gamedesc.h), else Settings' orange and its light tone */
    qm_look lk = lk0;
    const game_desc *gd = game_desc_get();
    if (gd->accent && !accent_test_settings()) {
        lk.accent = rgb(gd->accent);
        g_acc_hi = gd->accent_hi ? rgb(gd->accent_hi) : lk.accent;
    } else {
        g_acc_hi = IM_COL32(0xFF, 0x8A, 0x4C, 255);
    }
    ImGuiIO &io = ImGui::GetIO();
    qm_geo g;
    g.q = cx.u / 1.5f;
    g.W = io.DisplaySize.x;
    g.H = io.DisplaySize.y;
    g.cy0 = g.H * 0.5f;
    g.R = k_R * g.q;
    double now = ImGui::GetTime();
    float dt = io.DeltaTime > 0.f && io.DeltaTime < 0.25f ? io.DeltaTime : 1.f / 60.f;
    float k_anim = cx.test ? 1.f : 1.f - expf(-dt / 0.04f);   /* ~120 ms to settle */
    int act = QM_DO_NONE;
    auto list = list_now();
    int nsaves = list ? (int)list->s.size() : 0;
    int ntog = 0;
    const game_toggle *tog = toggles(&ntog);

    /* the rows' places */
    float row_y[R_COUNT], rule_y[R_COUNT];
    {
        float y = k_row0;
        for (int i = 0; i < R_COUNT; i++) {
            rule_y[i] = -1.f;
            row_y[i] = -1.f;
            if (!row_shown(i)) continue;
            if (rule_before(i)) {
                rule_y[i] = g.u(y + 9.f);
                y += k_rule_step;
            }
            row_y[i] = g.u(y);
            y += k_row_step;
        }
    }
    auto row_cy = [&](int i) { return row_y[i] + g.u(19.f); };
    const game_assist *asst = nullptr;
    int nasst = game_assists(&asst);
    auto col_rows = [&](int col) { return col == COL_LOAD ? nsaves : col == COL_ASSISTS ? nasst : ntog; };
    /* a column row's band (top, bottom) */
    auto crow = [&](int col, int i, float *rt, float *rb) {
        if (col == COL_LOAD) {
            float yy = g.u(k_thumb_y0 + (float)i * (k_th + k_thumb_gap));
            *rt = yy - g.u(10.f);
            *rb = yy + g.u(k_th + 10.f);
        } else if (col == COL_ASSISTS) {
            float ry = g.u(k_thumb_y0 + (float)i * k_assist_step);
            *rt = ry - g.u(6.f);
            *rb = ry + g.u(82.f);
        } else {
            float ry = g.u(k_thumb_y0 + (float)i * k_row_step);
            *rt = ry - g.u(6.f);
            *rb = ry + g.u(44.f);
        }
    };

    /* ---- input: keys and the pad's D-pad / stick (B, Back, Esc: overlay.cpp) ---- */
    bool in_col = g_qm.col != COL_NONE;
    if (cx.input) {
        auto P = [](ImGuiKey k, bool rep) { return ImGui::IsKeyPressed(k, rep); };
        bool up = P(ImGuiKey_UpArrow, true) || P(ImGuiKey_GamepadDpadUp, true) || P(ImGuiKey_GamepadLStickUp, true);
        bool down = P(ImGuiKey_DownArrow, true) || P(ImGuiKey_GamepadDpadDown, true) || P(ImGuiKey_GamepadLStickDown, true);
        bool left = P(ImGuiKey_LeftArrow, true) || P(ImGuiKey_GamepadDpadLeft, true) || P(ImGuiKey_GamepadLStickLeft, true);
        bool right = P(ImGuiKey_RightArrow, true) || P(ImGuiKey_GamepadDpadRight, true) || P(ImGuiKey_GamepadLStickRight, true);
        bool ok = P(ImGuiKey_Enter, false) || P(ImGuiKey_KeypadEnter, false) || P(ImGuiKey_Space, false) ||
                  P(ImGuiKey_GamepadFaceDown, false);
        if (P(ImGuiKey_GamepadFaceLeft, false)) {   /* X: quick save */
            pad_x_save();
            up = down = left = right = ok = false;
        } else if (P(ImGuiKey_GamepadFaceUp, false)) {   /* Y: the Quick load column */
            pad_y_load(nsaves, now);
            up = down = left = right = ok = false;
        }
        /* Up / Down go round from the first row to the last and back only on
         * a fresh press: key / stick repeat stops at the end, so a held
         * direction does not spin round the list */
        bool up1 = up && (P(ImGuiKey_UpArrow, false) || P(ImGuiKey_GamepadDpadUp, false) ||
                          P(ImGuiKey_GamepadLStickUp, false));
        bool down1 = down && (P(ImGuiKey_DownArrow, false) || P(ImGuiKey_GamepadDpadDown, false) ||
                              P(ImGuiKey_GamepadLStickDown, false));
        in_col = g_qm.col != COL_NONE;
        if (in_col) {
            int n = col_rows(g_qm.col);
            if (up && g_qm.csel > 0) { g_qm.csel--; qm_snd(UI_SND_MOVE); }
            else if (up1 && n > 1 && g_qm.csel == 0) { g_qm.csel = n - 1; qm_snd(UI_SND_MOVE); }
            if (down && g_qm.csel < n - 1) { g_qm.csel++; qm_snd(UI_SND_MOVE); }
            else if (down1 && n > 1 && g_qm.csel == n - 1) { g_qm.csel = 0; qm_snd(UI_SND_MOVE); }
            if (g_qm.col == COL_ASSISTS) {
                /* as Settings' switch: A flips, Right switches on, Left switches
                 * off; Left on an assist that is off goes back as in the other
                 * columns.  Left / Right without key repeat, so a held key or
                 * stick switches once */
                bool left1 = P(ImGuiKey_LeftArrow, false) || P(ImGuiKey_GamepadDpadLeft, false) ||
                             P(ImGuiKey_GamepadLStickLeft, false);
                bool right1 = P(ImGuiKey_RightArrow, false) || P(ImGuiKey_GamepadDpadRight, false) ||
                              P(ImGuiKey_GamepadLStickRight, false);
                if (!left && !right) left1 = right1 = false;   /* X / Y took this frame */
                bool on = g_qm.csel < n && asst && *asst[g_qm.csel].value;
                if (g_qm.csel < n && (ok || (right1 && !on) || (left1 && on))) assist_flip(g_qm.csel);
                else if (left1 && !ok) { g_qm.col = COL_NONE; qm_snd(UI_SND_BACK); }
            } else if (left) { g_qm.col = COL_NONE; qm_snd(UI_SND_BACK); }
            else if (right && g_qm.col == COL_CAMERA && g_qm.csel < n && tog[g_qm.csel].choices) toggle_flip(g_qm.csel);
            else if (ok) {
                if (g_qm.col == COL_LOAD) { if (quick_load(g_qm.csel, now)) act = QM_DO_LOADED; }
                else toggle_flip(g_qm.csel);
            }
        } else {
            int old = g_qm.sel;
            if (up) g_qm.sel = row_step(g_qm.sel, -1, up1);
            if (down) g_qm.sel = row_step(g_qm.sel, +1, down1);
            if (g_qm.sel != old) {
                qm_snd(UI_SND_MOVE);
                g_qm.confirm_until = 0.0;
            }
            int s = g_qm.sel;
            if ((s == R_BRIGHT || s == R_VOLUME) && (left || right)) slider_step(s, right ? 1 : -1);
            else if (right && s == R_QLOAD) {
                if (nsaves) { qm_snd(UI_SND_SELECT); open_load_column(); }
                else { qm_snd(UI_SND_DENY); g_qm.deny_until = now + 2.5; }
            } else if (right && (s == R_CAMERA || s == R_ASSISTS || s == R_SETTINGS)) act = qm_activate(s, cx, now);
            else if (ok) act = qm_activate(s, cx, now);
        }
    }
    in_col = g_qm.col != COL_NONE;
    if (g_qm.col == COL_LOAD && g_qm.csel >= nsaves) g_qm.csel = nsaves > 0 ? nsaves - 1 : 0;

    /* the column slides */
    float want = in_col ? 1.f : 0.f;
    g_qm.slide += (want - g_qm.slide) * k_anim;
    if (fabsf(want - g_qm.slide) < 0.002f) g_qm.slide = want;
    if (!in_col && g_qm.slide <= 0.f) g_qm.col_shown = COL_NONE;
    int colv = g_qm.col_shown;
    float sl = ease(g_qm.slide);
    float narrow2 = k_narrow1 + (k_narrow2 - k_narrow1) * sl;

    /* ---- window A: the dim, the panels, the main list, every mouse target ---- */
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 115));   /* 45 % */
    ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    if (cx.focus) ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##quickmenu", nullptr, wf);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    auto e1 = [&](float y) { return g.edge(k_narrow1, y); };
    auto e2 = [&](float y) { return g.edge(narrow2, y); };
    int nslab = (int)fminf(240.f, fmaxf(60.f, g.H / 4.f));
    if (colv) {   /* the column, behind the panel, one step up (C_RAISED); opaque: the panel
                   * (244/255) lies over this layer, so the column alone at 246/255 let the
                   * game's bright HUD text read through where the panel does not cover it */
        strip(dl, [](float) { return 0.f; }, e2, 0.f, g.H, nslab, lk.raised | IM_COL32_A_MASK);
        arc_line(dl, g, narrow2, 0.f, g.H, lk.border);
    }
    strip(dl, [](float) { return 0.f; }, e1, 0.f, g.H, nslab, with_alpha(lk.panel, 244.f / 255.f));

    /* the wordmark, as Settings draws it, and the version line */
    {
        float tf = floorf(cx.u * 26.f + 0.5f), x = g.u(k_x0), cyw = g.u(64.f);
        float ty = qm_ytop(lk.title, tf, cyw), tr = floorf(cx.u * 3.f + 0.5f), bo = floorf(cx.u * 0.7f + 0.5f);
        x += qm_tracked(dl, lk.title, tf, ImVec2(x, ty), rgb(gd->col_a), gd->word_a, tr, bo) + tr;
        qm_tracked(dl, lk.title, tf, ImVec2(x, ty), rgb(gd->col_b), gd->word_b, tr, bo);
        char v[96], hm[16];
        if (nsaves) {
            hhmm(list->s[0].time, hm, sizeof hm);
            snprintf(v, sizeof v, "%s%slast save %s", gd->version, gd->version[0] ? "  \xC2\xB7  " : "", hm);
        } else {
            snprintf(v, sizeof v, "%s", gd->version);
        }
        float fs = g.u(20.f * k_segoe_em);
        dl->AddText(lk.small, fs, ImVec2(g.u(k_x0), qm_ytop(lk.small, fs, g.u(113.f))), lk.muted, v);
    }
    /* the rules between the groups */
    for (int i = 0; i < R_COUNT; i++)
        if (rule_y[i] >= 0.f)
            dl->AddLine(ImVec2(g.u(k_x0), rule_y[i]), ImVec2(e1(rule_y[i]) - g.u(40.f), rule_y[i]), lk.line, fmaxf(1.f, g.u(2.f)));

    /* the rows */
    bool mouse_moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
    /* the mock-up's sizes are em sizes (27, 20 px at 1080p); ImGui sizes a face by its line height,
     * Segoe UI's being 1.331 em (hhea ascender + descender), so these are 35.9 and 26.6 */
    float fi = g.u(27.f * k_segoe_em), fsm = g.u(20.f * k_segoe_em);
    for (int i = 0; i < R_COUNT; i++) {
        if (!row_shown(i)) continue;
        float ry = row_y[i], cy = row_cy(i), xr = e1(cy) - g.u(44.f);
        bool sel = i == g_qm.sel;
        /* the mouse: hover focuses (when it moves), a click activates; the sliders drag */
        ImGui::SetCursorScreenPos(ImVec2(0.f, ry - g.u(6.f)));
        char id[32];
        snprintf(id, sizeof id, "##qmrow%d", i);
        bool hit = ImGui::InvisibleButton(id, ImVec2(fmaxf(1.f, e1(cy) - 1.f), g.u(50.f)));
        if (ImGui::IsItemHovered() && mouse_moved && !in_col && g_qm.sel != i) {
            g_qm.sel = i;
            g_qm.confirm_until = 0.0;
            qm_snd(UI_SND_MOVE);
        }
        if (i == R_BRIGHT || i == R_VOLUME) {
            float sx0 = xr - g.u(130.f), sx1 = xr;
            if (ImGui::IsItemActive() && io.MousePos.x >= sx0 - g.u(16.f)) {
                if (in_col) g_qm.col = COL_NONE;
                g_qm.sel = i;
                slider_set(i, (io.MousePos.x - sx0) / (sx1 - sx0));
            }
        } else if (hit) {
            if (in_col) g_qm.col = COL_NONE;
            g_qm.sel = i;
            if (i == R_QLOAD) {   /* a click opens the column (A on the row asks to load the latest) */
                if (nsaves) { qm_snd(UI_SND_SELECT); open_load_column(); }
                else { qm_snd(UI_SND_DENY); g_qm.deny_until = now + 2.5; }
            } else {
                int a = qm_activate(i, cx, now);
                if (a) act = a;
            }
        }
        sel = i == g_qm.sel;
        if (sel) {
            strip(dl, [](float) { return 0.f; }, [&](float y) { return e1(y) - 1.f; }, ry - g.u(6.f), ry + g.u(44.f), 12, lk.focus);
            dl->AddRectFilled(ImVec2(0.f, ry - g.u(6.f)), ImVec2(g.u(5.f), ry + g.u(44.f)), lk.accent);
        }
        bool dim = i == R_TITLE && !cx.title_ok;
        const char *label = i == R_ASSISTS ? assists_label() : k_rows[i];
        dl->AddText(lk.item, fi, ImVec2(g.u(k_x0), qm_ytop(lk.item, fi, ry + g.u(20.5f))),
                    dim ? lk.dim : sel ? lk.text : lk.text2, label);
        /* the pad's shortcut beside Quick save (X) and Quick load (Y), as a
         * button cap in Settings' style; only while the pad is in use */
        if (cx.pad_hints && (i == R_QSAVE || i == R_QLOAD)) {
            const char *b = i == R_QSAVE ? "X" : "Y";
            float h = g.u(28.f), fb = g.u(19.f), x = g.u(k_x0) + qm_textw(lk.item, fi, label) + g.u(16.f);
            float tw = qm_textw(lk.head, fb, b), w = fmaxf(h, tw + g.u(16.f)), y = cy + g.u(1.f) - h * 0.5f;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), lk.cap, h * 0.5f);
            dl->AddText(lk.head, fb, ImVec2(floorf(x + (w - tw) * 0.5f), qm_ytop(lk.head, fb, y + h * 0.5f + g.u(2.5f))),
                        sel ? lk.text : lk.text2, b);
        }
        /* the right side: a value, a slider, a chevron */
        const char *val = nullptr;
        char vb[64];
        ImU32 vc = lk.muted;
        if (i == R_QSAVE) {
            /* the save failed or was refused (a message says why): only a
             * success (qm_saved) ended "Saving..." (code review S-7) */
            if (g_qm.saving == 1 && !sh4rt_ss_player_busy()) {
                g_qm.saving = 0;
                fprintf(stderr, "[overlay] quick menu: quick save ended without saving\n");
            }
            if (g_qm.saving == 1) val = "Saving\xE2\x80\xA6";
            else if (g_qm.saving == 2) {
                /* saved: the game's VMU save icon in place of the time (as F5's
                 * indicator, which the menu's save does not show), then it fades
                 * to "Saved hh:mm" */
                if (g_qm.saved_t < 0.0) g_qm.saved_t = now;
                double t = g_qm.saved_hold == 1 ? 0.0 : g_qm.saved_hold == 2 ? 1e9 : now - g_qm.saved_t;
                float ia = !cx.icon ? 0.f : t < k_saved_icon_s ? 1.f
                         : (float)fmax(0.0, 1.0 - (t - k_saved_icon_s) / k_saved_fade_s);
                if (ia > 0.f) {
                    float s = g.u(40.f), ix = xr - s, iy = cy + g.u(1.f) - s * 0.5f;
                    dl->AddImage(io.Fonts->TexID, ImVec2(ix, iy), ImVec2(ix + s, iy + s), cx.icon_uv0, cx.icon_uv1,
                                 with_alpha(IM_COL32_WHITE, ia));
                }
                if (ia < 1.f) {
                    snprintf(vb, sizeof vb, "Saved %s", g_qm.saved);
                    val = vb;
                    vc = with_alpha(lk.text2, 1.f - ia);
                }
            } else if (nsaves) { hhmm(list->s[0].time, vb, sizeof vb); val = vb; }
        } else if (i == R_QLOAD && now < g_qm.deny_until) {
            val = "No quick saves";
        } else if (i == R_QLOAD && now < g_qm.confirm_until && !in_col) {
            snprintf(vb, sizeof vb, "%s again to load", cx.pad_hints ? "A" : "Enter");
            val = vb;
            vc = lk.text;
        } else if (i == R_BUG && g_qm.bug_asked) {
            val = bugreport_busy() ? "Writing\xE2\x80\xA6" : "Written";
        }
        if (i == R_BRIGHT || i == R_VOLUME) {
            float sx0 = xr - g.u(130.f), sx1 = xr, ty = cy + g.u(2.f), h = g.u(2.5f);
            int lo = i == R_BRIGHT ? GAMMA_MIN : 0, hi = i == R_BRIGHT ? GAMMA_MAX : 100;
            int v = i == R_BRIGHT ? g_hostopt.gamma : g_hostopt.volume;
            float k = sx0 + (sx1 - sx0) * (float)(v - lo) / (float)(hi - lo);
            dl->AddRectFilled(ImVec2(sx0, ty - h), ImVec2(sx1, ty + h), lk.cap, h);
            if (k > sx0) dl->AddRectFilled(ImVec2(sx0, ty - h), ImVec2(k, ty + h), lk.accent, h);
            dl->AddCircleFilled(ImVec2(k, ty), g.u(8.f), lk.accent, 32);
        } else if (i == R_QLOAD || i == R_CAMERA || i == R_ASSISTS || i == R_SETTINGS) {
            ImU32 c = ((i == R_QLOAD && colv == COL_LOAD) || (i == R_CAMERA && colv == COL_CAMERA) ||
                       (i == R_ASSISTS && colv == COL_ASSISTS)) && in_col ? lk.text : lk.muted;
            float vx = xr;
            if (val) vx = xr - g.u(22.f);
            dl->AddTriangleFilled(ImVec2(xr - g.u(10.f), cy - g.u(8.f)), ImVec2(xr, cy + g.u(2.f)),
                                  ImVec2(xr - g.u(10.f), cy + g.u(12.f)), c);
            if (val) {
                float tw = qm_textw(lk.small, fsm, val);
                dl->AddText(lk.small, fsm, ImVec2(vx - tw, qm_ytop(lk.small, fsm, ry + g.u(20.f))), vc, val);
            }
        } else if (val) {
            float tw = qm_textw(lk.small, fsm, val);
            dl->AddText(lk.small, fsm, ImVec2(xr - tw, qm_ytop(lk.small, fsm, ry + g.u(20.f))), vc, val);
        }
    }
    arc_line(dl, g, k_narrow1, 0.f, g.H, lk.border);
    /* the main triangle (the column has its own while it is out) */
    {
        float target = row_cy(g_qm.sel);
        if (g_qm.tri_y < 0.f) g_qm.tri_y = target;
        g_qm.tri_y += (target - g_qm.tri_y) * k_anim;
        if (fabsf(target - g_qm.tri_y) < 0.25f) g_qm.tri_y = target;
        float a = 1.f - sl;
        if (a > 0.01f) triangle(dl, g, k_narrow1, g_qm.tri_y, lk.accent, a);
    }
    /* the column's mouse targets (its picture is drawn in window B, over) */
    if (colv && in_col) {
        int n = col_rows(colv);
        for (int i = 0; i < n; i++) {
            float rt, rb;
            crow(colv, i, &rt, &rb);
            float cyc = (rt + rb) * 0.5f, x0 = e1(cyc) + 1.f;
            ImGui::SetCursorScreenPos(ImVec2(x0, rt));
            char id[32];
            snprintf(id, sizeof id, "##qmcol%d", i);
            bool hit = ImGui::InvisibleButton(id, ImVec2(fmaxf(1.f, e2(cyc) - x0), rb - rt));
            if (ImGui::IsItemHovered() && mouse_moved && g_qm.csel != i) {
                g_qm.csel = i;
                qm_snd(UI_SND_MOVE);
            }
            if (hit) {
                g_qm.csel = i;
                if (colv == COL_LOAD) { if (quick_load(i, now)) act = QM_DO_LOADED; }
                else if (colv == COL_ASSISTS) assist_flip(i);
                else toggle_flip(i);
            }
        }
    }
    /* a click on the dimmed game (right of the panels) closes the menu */
    if (ImGui::IsMouseClicked(0) && !ImGui::IsAnyItemHovered() && ImGui::IsWindowHovered()) {
        ImVec2 m = io.MousePos;
        float right = in_col ? e2(m.y) : e1(m.y);
        if (m.x > right) {
            qm_snd(UI_SND_BACK);
            act = QM_DO_CLOSE;
        }
    }
    ImGui::End();

    /* ---- window B (no input): the column's contents over the panels ---- */
    if (colv) {
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
        /* over window A: created after it and never focused (no input); without
         * NoBringToFrontOnFocus, which would put it at the back when created */
        ImGui::Begin("##quickmenu_col", nullptr, (wf & ~ImGuiWindowFlags_NoBringToFrontOnFocus) | ImGuiWindowFlags_NoInputs);
        ImDrawList *d2 = ImGui::GetWindowDrawList();
        float al = sl * sl;
        int n = col_rows(colv);
        float lx = g.u(k_lx);
        const char *head = colv == COL_LOAD ? "QUICK LOAD" : colv == COL_ASSISTS ? "ASSISTS" : "CAMERA / MOVEMENT";
        float hf = g.u(22.f);
        qm_tracked(d2, lk.head, hf, ImVec2(lx, qm_ytop(lk.head, hf, g.u(170.f))), with_alpha(lk.muted, al), head, g.u(2.f), 0.f);
        char hint[96];
        snprintf(hint, sizeof hint, "%s %s   \xC2\xB7   %s back", cx.pad_hints ? "A" : "Enter",
                 colv == COL_LOAD ? "load" : colv == COL_ASSISTS ? "switch" : "change", cx.pad_hints ? "B" : "Esc");
        d2->AddText(lk.small, fsm, ImVec2(lx, qm_ytop(lk.small, fsm, g.u(207.f))), with_alpha(lk.muted, al), hint);
        uint8_t lut[256];
        hostopt_gamma_lut(g_present_gamma, lut);   /* the pictures as the game is shown */
        for (int i = 0; i < n; i++) {
            float rt, rb;
            crow(colv, i, &rt, &rb);
            bool sel = i == g_qm.csel && in_col;
            if (sel) {
                strip(d2, e1, [&](float y) { return e2(y) - 1.f; }, rt, rb, 16, lk.focus);
                arc_line(d2, g, k_narrow1, rt - g.u(3.f), rb + g.u(3.f), lk.border);   /* the panel's edge over the band */
            }
            if (colv == COL_LOAD) {
                const qm_save &s = list->s[(size_t)i];
                float yy = rt + g.u(10.f), tw = g.u(k_tw), th = g.u(k_th);
                if (s.pic) {   /* the picture: a grid of coloured points, colours blended across each quad */
                    ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
                    d2->PrimReserve((GW - 1) * (GH - 1) * 6, GW * GH);
                    unsigned base = d2->_VtxCurrentIdx;
                    int a8 = (int)(255.f * al);
                    for (int y = 0; y < GH; y++)
                        for (int x = 0; x < GW; x++) {
                            uint32_t p = s.grid[y * GW + x];
                            ImU32 c = IM_COL32(lut[p >> 16 & 255], lut[p >> 8 & 255], lut[p & 255], a8);
                            d2->PrimWriteVtx(ImVec2(lx + tw * (float)x / (GW - 1), yy + th * (float)y / (GH - 1)), uv, c);
                        }
                    for (int y = 0; y + 1 < GH; y++)
                        for (int x = 0; x + 1 < GW; x++) {
                            ImDrawIdx i0 = (ImDrawIdx)(base + (unsigned)(y * GW + x));
                            d2->PrimWriteIdx(i0);
                            d2->PrimWriteIdx((ImDrawIdx)(i0 + 1));
                            d2->PrimWriteIdx((ImDrawIdx)(i0 + GW + 1));
                            d2->PrimWriteIdx(i0);
                            d2->PrimWriteIdx((ImDrawIdx)(i0 + GW + 1));
                            d2->PrimWriteIdx((ImDrawIdx)(i0 + GW));
                        }
                } else {
                    d2->AddRectFilled(ImVec2(lx, yy), ImVec2(lx + tw, yy + th), with_alpha(lk.cap, al));
                }
                float bw = fmaxf(1.f, g.u(2.f));
                d2->AddRect(ImVec2(lx + bw * 0.5f, yy + bw * 0.5f), ImVec2(lx + tw - bw * 0.5f, yy + th - bw * 0.5f),
                            with_alpha(sel ? lk.accent : lk.border, al), 0.f, 0, bw);
                float tx = lx + tw + g.u(20.f), avail = e2((rt + rb) * 0.5f) - g.u(44.f) - tx;
                char a[96], b[160], fit[192];
                day_time(s.time, a, sizeof a);
                save_line(s, lk.small, fsm, avail, b, sizeof b);   /* fitted: the time-ago always whole */
                qm_fit(lk.item, fi, a, avail, fit, sizeof fit);
                d2->AddText(lk.item, fi, ImVec2(tx, qm_ytop(lk.item, fi, yy + g.u(28.5f))), with_alpha(sel ? lk.text : lk.text2, al), fit);
                d2->AddText(lk.small, fsm, ImVec2(tx, qm_ytop(lk.small, fsm, yy + g.u(65.f))), with_alpha(lk.muted, al), b);
            } else if (colv == COL_ASSISTS) {
                /* the label and its switch (Settings' look: on, the accent with the knob at
                 * the right), then the one-line description */
                float ry = rt + g.u(6.f), cyr = ry + g.u(19.f), xr = e2(cyr) - g.u(60.f);   /* clear of the triangle */
                bool on = (*asst[i].value != 0) != (asst[i].shown_inverted != 0);
                float sw = g.u(52.f), sh = g.u(28.f), sx = xr - sw, sy = cyr + g.u(1.f) - sh * 0.5f, kr = sh * 0.5f - g.u(4.f);
                if (on) {
                    d2->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + sw, sy + sh), with_alpha(lk.accent, al), sh * 0.5f);
                    d2->AddCircleFilled(ImVec2(sx + sw - sh * 0.5f, sy + sh * 0.5f), kr, with_alpha(lk.panel, al), 32);
                } else {
                    d2->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + sw, sy + sh), with_alpha(lk.cap, al), sh * 0.5f);
                    d2->AddRect(ImVec2(sx, sy), ImVec2(sx + sw, sy + sh), with_alpha(lk.border, al), sh * 0.5f, 0,
                                fmaxf(1.f, g.u(1.5f)));
                    d2->AddCircleFilled(ImVec2(sx + sh * 0.5f, sy + sh * 0.5f), kr, with_alpha(lk.muted, al), 32);
                }
                char fit[160];
                qm_fit(lk.item, fi, asst[i].label, sx - g.u(24.f) - lx, fit, sizeof fit);
                d2->AddText(lk.item, fi, ImVec2(lx, qm_ytop(lk.item, fi, ry + g.u(20.5f))), with_alpha(sel ? lk.text : lk.text2, al), fit);
                qm_fit(lk.small, fsm, asst[i].line, xr - lx, fit, sizeof fit);
                d2->AddText(lk.small, fsm, ImVec2(lx, qm_ytop(lk.small, fsm, ry + g.u(57.f))), with_alpha(lk.muted, al), fit);
            } else {
                float ry = rt + g.u(6.f), cyr = ry + g.u(19.f), xr = e2(cyr) - g.u(44.f);
                bool on = (*tog[i].value != 0) != (tog[i].shown_inverted != 0);
                const char *v = on ? "On" : "Off";
                bool choice = false;
                if (tog[i].choices && tog[i].nchoices > 0) {   /* a choice: its value's name, as Settings shows it */
                    int k = *tog[i].value;
                    v = k >= 0 && k < tog[i].nchoices ? tog[i].choices[k] : "?";
                    choice = true;
                }
                float vw = qm_textw(lk.small, fsm, v);
                char fit[128];
                qm_fit(lk.item, fi, tog[i].label, xr - vw - g.u(24.f) - lx, fit, sizeof fit);
                d2->AddText(lk.item, fi, ImVec2(lx, qm_ytop(lk.item, fi, ry + g.u(20.5f))), with_alpha(sel ? lk.text : lk.text2, al), fit);
                d2->AddText(lk.small, fsm, ImVec2(xr - vw, qm_ytop(lk.small, fsm, ry + g.u(20.f))),
                            with_alpha(choice ? lk.text2 : on ? lk.accent : lk.muted, al), v);
            }
        }
        if (colv == COL_ASSISTS && g_qm.note && n > 0) {
            /* the note, once: the first assist switched on from this menu in a run */
            float rt, rb;
            crow(colv, n - 1, &rt, &rb);
            float ny = rb + g.u(26.f), tx = lx + g.u(16.f), lh = g.u(30.f);
            const char *note = "Assists change how the game plays. Bug reports list them.";
            /* wrapped at the column's edge: two lines at most */
            const char *p = note, *end = note + strlen(note);
            int lines = 0;
            while (p < end && lines < 2) {
                float w = e2(ny + lh * (float)lines + g.u(14.f)) - g.u(60.f) - tx;
                const char *e = lk.small->CalcWordWrapPositionA(fsm / lk.small->FontSize, p, end, w);
                if (e == p) e = end;
                d2->AddText(lk.small, fsm, ImVec2(tx, qm_ytop(lk.small, fsm, ny + lh * (float)lines + g.u(14.f))),
                            with_alpha(lk.text2, al), p, e);
                p = e;
                while (p < end && *p == ' ') p++;
                lines++;
            }
            d2->AddRectFilled(ImVec2(lx, ny - g.u(2.f)), ImVec2(lx + g.u(4.f), ny + lh * (float)lines), with_alpha(lk.accent, al));
        }
        if (n > 0 && in_col) {
            float rt, rb;
            crow(colv, g_qm.csel, &rt, &rb);
            float target = (rt + rb) * 0.5f;
            if (g_qm.ctri_y < 0.f) g_qm.ctri_y = target;
            g_qm.ctri_y += (target - g_qm.ctri_y) * k_anim;
            if (fabsf(target - g_qm.ctri_y) < 0.25f) g_qm.ctri_y = target;
            arc_line(d2, g, narrow2, 0.f, g.H, with_alpha(lk.border, 1.f));
            triangle(d2, g, narrow2, g_qm.ctri_y, lk.accent, sl);
        }
        ImGui::End();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    return act;
}
