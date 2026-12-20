/* STILLBLEED.exe: the release's entry point.
 *
 * If game\build.json matches this release (setup\expected.json's version)
 * and game\illbleed.exe is the exe that build recorded (and, when
 * expected.json has a reference for its toolchain, that one too), it starts
 * game\illbleed.exe (without a console window) and exits.  Otherwise it
 * shows the setup window, one flow of pages:
 *   1. the disclaimer (DISCLAIMER.md), once: only before the first install,
 *      never again after it was accepted (game\.disclaimer-accepted)
 *   2. the disc image (.gdi, .cue or .chd), the game data choice, the
 *      install folder (default %LOCALAPPDATA%\Programs\STILLBLEED, per user,
 *      no administrator rights; the folder STILLBLEED.exe runs from installs
 *      in place, the portable way), "Portable install" (no shortcuts and no
 *      Installed apps entry; ticking it makes the install folder the one
 *      STILLBLEED.exe runs from, still changeable), Start menu / desktop
 *      shortcuts and the updater's question.  When Installed apps already
 *      has STILLBLEED in another folder, "Update the installed copy" is the
 *      default: the new
 *      release is put in <install>\update\staging and installed there the
 *      way the in-game updater does it (--apply-update: saves and settings
 *      kept, rolled back on failure)
 *   3. progress: the package copied into the install folder, then
 *      setup\stillbleed-setup.exe builds the game (its "progress" lines
 *      drive the bar; its output fills the log)
 *   4. finish: Launch STILLBLEED (ticked), free the build cache (unticked,
 *      CLEAR_CACHE_DEFAULT), and when installed elsewhere, that the
 *      downloaded folder can now be deleted
 * After an install the folder has an Installed apps entry (HKCU, install.h)
 * and the shortcuts asked for (a portable install has neither).  Saves,
 * settings and logs stay inside the install folder.  Run by RecompLauncher
 * (RECOMPLAUNCHER_DATA, or a build.json with "launcher": true) it installs
 * in place with no folder page, no shortcuts and no Installed apps entry,
 * and shows no disclaimer of its own.
 * The windows follow Windows' light / dark app setting and the monitor's DPI
 * (theme.c).
 *
 * Without a window (tests, scripts):
 *   STILLBLEED.exe --check                      exit 0 ready, 10 needs setup
 *   STILLBLEED.exe --headless --disc <image> [--toolchain <dir|zip>] [--fast]
 *                  [--jobs N] [--no-launch] [--cache <dir>] [--clear-cache]
 *                  [--update-check on|off]
 *                                               setup without a window, in
 *                                               place (the folder this exe is in)
 *                  [--install-dir <dir> [--shortcuts start,desktop|none]
 *                   [--no-register] [--portable]]
 *                                               install into <dir> as the window
 *                                               does (copy, build there,
 *                                               Installed apps entry, shortcuts:
 *                                               default start); a <dir> with an
 *                                               install is updated.  --portable:
 *                                               the window's "Portable install"
 *                                               (= --no-register --shortcuts
 *                                               none; the manifest is written)
 *   STILLBLEED.exe --uninstall [--root <install>] [--headless [--delete-saves]
 *                  [--keep-cache]]             Installed apps' uninstall: removes
 *                                               the game files, the shortcuts and
 *                                               the entry; asks whether to keep
 *                                               the saves and settings (default:
 *                                               keep) and the build cache
 *   STILLBLEED.exe --apply-update --root <install> [--wait-pid N] [--headless]
 *                  [--no-launch] [--cache <dir>] [--jobs N]
 *                                               the game's updater: this is the
 *                                               new release, unpacked in
 *                                               <install>\update\staging; see
 *                                               apply_update() below
 *   STILLBLEED.exe --ui-shot <dir> [--ui-dpi N] every page in light and dark,
 *                                               as PNGs (a test of the window;
 *                                               nothing is installed)
 * Plain Win32, no other dependencies. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <commdlg.h>

#include "bugreport.h"   /* bugrep_redact_names (runtime/src/bugreport_fmt.c) */
#include "cacheclean.h"
#include "install.h"
#include "theme.h"
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ID_DISC = 100, ID_BROWSE, ID_NEXT, ID_CANCEL, ID_BACK, ID_PROG, ID_STATUS, ID_LOG, ID_INTRO, ID_CLEAR,
       ID_DATA, ID_INPLACE, ID_UPDCHK, ID_HEAD, ID_DTEXT, ID_AGREE, ID_LDISC, ID_LDIR, ID_DIR, ID_CHANGE,
       ID_DIRNOTE, ID_START, ID_DESK, ID_RUPD, ID_UPDPATH, ID_RNEW, ID_FIN, ID_LAUNCH, ID_UNSAVES, ID_UNCACHE,
       ID_PORTABLE };
#define WM_APP_LINE (WM_APP + 1)
#define WM_APP_DONE (WM_APP + 2)
#define WM_APP_CLEARED (WM_APP + 3)

/* The finish screen's "Free ... of setup files?" box starts unticked (keep
 * the build cache: an update then needs no download).  Set to 1 to start
 * it ticked. */
#define CLEAR_CACHE_DEFAULT 0

/* the setup window's client height (96-dpi units): the options page of an
 * update with "Install a separate copy" is the tallest */
#define SETUP_CLIENT_H 500

enum { MODE_FRESH, MODE_UPDATE, MODE_INPLACE };
enum { JOB_INPLACE, JOB_COPY, JOB_UPDATE };
enum { P_DISCLAIMER, P_OPTIONS, P_PROGRESS, P_FINISH, P_UNINSTALL, P_UNDONE };

static struct {
    char *root, *setup_exe, *game, *cache, *toolchain, *version;
    char *pkg_root;            /* the folder this STILLBLEED.exe runs from */
    char *dest;                /* the install folder (pkg_root: in place) */
    int reg_old;               /* reg_loc is from the product's earlier name (product.h PRODUCT_OLD_*) */
    int cache_given;           /* --cache */
    char *reg_loc, *reg_ver;   /* Installed apps' STILLBLEED, when it is another folder with a build */
    int mode, job, launcher, accepted, had_disclaimer, register_entry;
    int portable;              /* a portable install: no Installed apps entry, no shortcuts */
    int force_setup;           /* started with --setup: setup repairs (--repair, a game on several discs) */
    struct { char *disc; int fast, jobs, in_place, upd, start_sc, desk_sc; } opt;
    /* what "Portable install" replaced, put back when it is unticked */
    struct { char *dir; int start_sc, desk_sc; } pre_portable;
    volatile long cancel;
    volatile long no_stop;     /* the updater is installing: Cancel and close wait (review 8 F-4) */
    /* the window */
    ui_theme th;
    int dark, force_dark, dpi, force_dpi, page, client_h, shot, failed;
    HWND wnd, head, intro, disc, browse, data, inplace, updchk, prog, status, log, clear, next, cancelb, back,
        dtext, agree, ldisc, ldir, dir, change, dirnote, start_sc, desk_sc, rupd, updpath, rnew, fin, launch,
        unsaves, uncache, portable_cb;
    int dirnote_err;
    child setup;
    int running;
    int finished;              /* the finish screen */
    int after_clear;           /* 1: start the game once the cache is cleared, 2: close the window */
    int64_t cache_bytes;       /* what clearing would free */
    char last_error[1024];
    char last_disc[2048];
    /* the uninstall */
    char *un_root;
    int un_done;
} S;

/* ------------------------------------------------------------ ready? */

static char *json_file_str(const char *path, const char *key) {
    char *t = (char *)read_all(path, NULL);
    if (!t) return NULL;
    jval *j = json_parse(t, NULL, 0);
    free(t);
    const char *v = json_str(j, key);
    char *r = v ? xstrdup(v) : NULL;
    json_free(j);
    return r;
}

/* 1 when the install there chose to read the image in place (an update
 * offers the same choice again); a v0.7.17 build.json has no game_data */
static int prev_in_place(void) {
    char *bp = path_join(S.game, "build.json");
    char *bt = (char *)read_all(bp, NULL);
    jval *b = bt ? json_parse(bt, NULL, 0) : NULL;
    const char *gd = json_str(b, "game_data");
    int r = gd && !*gd;
    json_free(b);
    free(bt);
    free(bp);
    return r;
}

/* 1 when RecompLauncher installed this folder (setup --launcher) */
static int build_is_launchers(const char *game) {
    char *bp = path_join(game, "build.json");
    char *bt = (char *)read_all(bp, NULL);
    jval *b = bt ? json_parse(bt, NULL, 0) : NULL;
    const jval *l = json_get(b, "launcher");
    int r = l && l->t == J_BOOL && l->b;
    json_free(b);
    free(bt);
    free(bp);
    return r;
}

/* 1 when <game>\build.json is one setup wrote (it records the exe it built) */
static int build_json_is_ours(const char *game) {
    char *bp = path_join(game, "build.json");
    char *bt = (char *)read_all(bp, NULL);
    jval *b = bt ? json_parse(bt, NULL, 0) : NULL;
    const char *sha = json_str(b, "exe_sha256");
    int r = sha && strlen(sha) == 64;
    json_free(b);
    free(bt);
    free(bp);
    return r;
}

/* update_check in game\illbleed.ini: 1, 0, or -1 when it is not there */
static int ini_update_check(void) {
    char *ip = path_join(S.game, PRODUCT_INI);
    if (!path_exists(ip)) {
        free(ip);
        ip = path_join(S.game, PRODUCT_FIRST_INI);
    }
    char *t = (char *)read_all(ip, NULL);
    int r = -1;
    for (char *p = t; p && *p;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!_strnicmp(p, "update_check", 12)) {
            char *q = p + 12;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '=') {
                q++;
                while (*q == ' ' || *q == '\t') q++;
                r = *q == '1';
            }
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    free(t);
    free(ip);
    return r;
}

/* 1 when <root>\game\illbleed.exe is <root>'s release's finished build */
static int build_ready_at(const char *root, char *last_disc, size_t cap) {
    char *game = path_join(root, "game");
    char *bp = path_join(game, "build.json"), *ep = path_join(root, "setup\\expected.json");
    char *bt = (char *)read_all(bp, NULL), *et = (char *)read_all(ep, NULL);
    jval *b = bt ? json_parse(bt, NULL, 0) : NULL, *e = et ? json_parse(et, NULL, 0) : NULL;
    int ok = 0;
    const char *bv = json_str(b, "version"), *ev = json_str(e, "version"), *bsha = json_str(b, "exe_sha256");
    if (bv && ev && !strcmp(bv, ev) && bsha) {
        char *exe = path_join(game, PRODUCT_GAME_EXE), hx[65];
        /* the exe is the one setup built, checked and recorded (optimised links
         * are not bit-identical to the reference build, so not compared to it;
         * setup's boot check compared the guest state instead) */
        if (sha256_file(exe, hx) == 0 && !_stricmp(hx, bsha)) {
            const char *bc = json_str(b, "boot_check"), *want = json_str(json_get(e, "boot_check"), "hash");
            ok = !want || (bc && !strcmp(bc, want));
        }
        free(exe);
        /* the installed game data must still be there (else setup writes it again) */
        const char *gd = json_str(b, "game_data");
        if (ok && gd && *gd) {
            char *dp = xprintf("%s\\data\\%s", game, gd);
            ok = file_size_u(dp) == (int64_t)json_num(b, "game_data_size", -2);
            free(dp);
        }
    }
    const char *disc = json_str(b, "disc");
    if (disc && last_disc) snprintf(last_disc, cap, "%s", disc);
    json_free(b);
    json_free(e);
    free(bt);
    free(et);
    free(bp);
    free(ep);
    free(game);
    return ok;
}

static int build_ready(void) { return build_ready_at(S.root, S.last_disc, sizeof S.last_disc); }

/* the folder the setup builds in and the game runs from */
static void set_target(const char *root) {
    char *r = xstrdup(root);
    S.root = r;
    S.setup_exe = path_join(r, "setup\\" PRODUCT_SETUP_EXE);
    S.game = path_join(r, "game");
}

/* the game, without a console window: illbleed.exe is a console program, so
 * started plainly from this (windowed) exe it would get a console of its
 * own, whose close button ends the game.  Its log still goes to
 * saves\log.txt (logfile.c: with no output handle the file replaces stderr). */
static int launch_game(void) {
    char *exe = path_join(S.game, PRODUCT_GAME_EXE);
    sbuf cmd = {0};
    arg_add(&cmd, exe);
    wchar_t *wc = u2w(cmd.s), *wd = u2w(S.game);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    BOOL ok = CreateProcessW(NULL, wc, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, wd, &si, &pi);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    free(wc);
    free(wd);
    free(exe);
    sb_free(&cmd);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------ the setup child */

/* --headless: the images of a set's other discs given with more --disc
 * (setup also finds them next to the first) */
static char *g_more_discs[8];
static int g_nmore;

/* The disc box (code review D2-2 N11): one image's path, or, for a game on
 * several discs, several images each in double quotes ('"' cannot be in a
 * Windows file name): the player's own choice for any disc, which setup takes
 * over the one it would find beside disc 1's (a later choice for the same
 * disc over an earlier one).  Fills out (malloc'd) and returns the count. */
static int disc_list(const char *text, char **out, int max) {
    int n = 0;
    const char *p = text ? text : "";
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') {
        if (text && *text && max > 0) out[n++] = xstrdup(text);   /* one path, as typed */
        return n;
    }
    while (*p == '"' && n < max) {
        const char *s = p + 1, *e = strchr(s, '"');
        if (!e) e = s + strlen(s);
        if (e > s) {
            char *v = (char *)malloc((size_t)(e - s) + 1);
            memcpy(v, s, (size_t)(e - s));
            v[e - s] = 0;
            out[n++] = v;
        }
        p = *e ? e + 1 : e;
        while (*p == ' ' || *p == '\t') p++;
    }
    return n;
}

static int start_setup(const char *disc, int fast, int jobs, int in_place, int upd_check) {
    sbuf cmd = {0};
    arg_add(&cmd, S.setup_exe);
    char *box[8];
    const int nbox = disc_list(disc, box, 8);
    for (int i = 0; i < nbox; i++) {
        arg_add(&cmd, "--disc");
        arg_add(&cmd, box[i]);
        free(box[i]);
    }
    if (!nbox) {
        arg_add(&cmd, "--disc");
        arg_add(&cmd, disc ? disc : "");
    }
    for (int i = 0; i < g_nmore; i++) {
        arg_add(&cmd, "--disc");
        arg_add(&cmd, g_more_discs[i]);
    }
#if PRODUCT_DISCS > 1
    /* started as <stub>.exe --setup (what the game says when its data is
     * damaged or its image is gone): every disc's installed data is hashed in
     * full, not only quick-checked (N11) */
    if (S.force_setup) arg_add(&cmd, "--repair");
#endif
    arg_add(&cmd, in_place ? "--disc-in-place" : "--install-data");
    arg_add(&cmd, "--out");
    arg_add(&cmd, S.game);
    arg_add(&cmd, "--cache");
    arg_add(&cmd, S.cache);
    if (S.toolchain) { arg_add(&cmd, "--toolchain"); arg_add(&cmd, S.toolchain); }
    if (fast) arg_add(&cmd, "--fast");
    if (jobs > 0) { char n[16]; snprintf(n, sizeof n, "%d", jobs); arg_add(&cmd, "--jobs"); arg_add(&cmd, n); }
    if (upd_check >= 0) { arg_add(&cmd, "--update-check"); arg_add(&cmd, upd_check ? "on" : "off"); }
    int r = child_start(&S.setup, cmd.s, S.root, NULL, NULL, 0, NULL, 1);
    sb_free(&cmd);
    return r;
}

static char *toolchain_id_at(const char *root) {
    char *ep = path_join(root, "setup\\expected.json");
    char *et = (char *)read_all(ep, NULL);
    jval *e = et ? json_parse(et, NULL, 0) : NULL;
    const char *id = json_str(json_get(e, "toolchain"), "id");
    char *r = xstrdup(id ? id : "llvm-mingw-unknown");
    json_free(e);
    free(et);
    free(ep);
    return r;
}

/* the build cache after a finished install: what clearing it would free
 * (cacheclean.c counts setup's own entries only) */
static int64_t cache_size_now(void) {
    char *id = toolchain_id_at(S.root);
    int64_t n = cc_size(S.cache, id);
    free(id);
    return n;
}

/* the finish screen's line about the disc: the installed game data (its
 * size from build.json) or the image read in place; malloc'd */
static char *finish_summary(void) {
    char *bp = path_join(S.game, "build.json");
    char *bt = (char *)read_all(bp, NULL);
    jval *b = bt ? json_parse(bt, NULL, 0) : NULL;
    const char *gd = json_str(b, "game_data"), *disc = json_str(b, "disc");
    char *r;
    if (gd && *gd) {
        char s[32];
        cc_format_size((int64_t)json_num(b, "game_data_size", 0), s, sizeof s);
        r = xprintf("The game data is installed (%s in game\\data): your disc image is no longer needed.", s);
    } else {
        r = xprintf("The game reads your disc image where it is: %s (keep it there).", disc ? disc : "?");
    }
    json_free(b);
    free(bt);
    free(bp);
    return r;
}

/* stillbleed-setup --clear-cache-only: the same rules and the same
 * setup.log as a console install's --clear-cache */
static int start_clear(void) {
    sbuf cmd = {0};
    arg_add(&cmd, S.setup_exe);
    arg_add(&cmd, "--clear-cache-only");
    arg_add(&cmd, "--out");
    arg_add(&cmd, S.game);
    arg_add(&cmd, "--cache");
    arg_add(&cmd, S.cache);
    int r = child_start(&S.setup, cmd.s, S.root, NULL, NULL, 0, NULL, 1);
    sb_free(&cmd);
    return r;
}

/* one line of the setup's output: "progress <f> <label>", "wrong-input disc
 * <reason>", "error: ...", or text for the log.  Returns the progress
 * fraction (or -1) and the text to show. */
static double parse_line(const char *line, const char **text) {
    *text = line;
    if (!strncmp(line, "progress ", 9)) {
        char *end;
        double f = strtod(line + 9, &end);
        while (*end == ' ') end++;
        *text = end;
        return f;
    }
    if (!strncmp(line, "wrong-input disc ", 17)) {
        snprintf(S.last_error, sizeof S.last_error, "%s", line + 17);
        *text = line + 17;
    } else if (!strncmp(line, "error: ", 7)) {
        snprintf(S.last_error, sizeof S.last_error, "%s", line + 7);
    }
    return -1;
}

typedef void (*line_fn)(const char *line);

/* reads the child's output line by line until the child has ended and what
 * it wrote is read.  Not until the pipe closes: the child's own children
 * inherit its end of the pipe (child_start passes inheritable handles), and
 * one still running after the child ended (a process left by the build or
 * the game) kept the pipe open, so the stub waited for it with the job
 * finished (test_install_flow: linger). */
static void pump(child *c, line_fn fn) {
    HANDLE rd = (HANDLE)c->out_read;
    char buf[4096];
    sbuf acc = {0};
    DWORD n;
    int ended = 0;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;   /* closed: everything is read */
        if (!avail) {
            if (ended) break;   /* the child ended before this look: its output is all here */
            ended = WaitForSingleObject((HANDLE)c->proc, 20) == WAIT_OBJECT_0;
            continue;
        }
        if (!ReadFile(rd, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &n, NULL) || !n) break;
        sb_addn(&acc, buf, n);
        char *s = acc.s, *nl;
        while ((nl = strchr(s, '\n'))) {
            *nl = 0;
            if (nl > s && nl[-1] == '\r') nl[-1] = 0;
            fn(s);
            s = nl + 1;
        }
        size_t rest = strlen(s);
        memmove(acc.s, s, rest + 1);
        acc.len = rest;
    }
    if (acc.len) fn(acc.s);
    sb_free(&acc);
}

/* ------------------------------------------------------------ the install job
 *
 * One function for the window (on a thread) and --headless: the lines it
 * gives are setup's ("progress <f> <text>", "error: ...", text), with the
 * progress mapped onto the whole job (the copy first, then the build). */

static struct {
    line_fn out;
    double base, span;
} J;

static void job_line(const char *line) {
    double f = -1;
    const char *text = NULL;
    int pct;
    if (!strncmp(line, "progress ", 9)) {
        char *end;
        f = strtod(line + 9, &end);
        while (*end == ' ') end++;
        text = end;
    } else if (line[0] == '[' && sscanf(line, "[%d%%]", &pct) == 1 && strchr(line, ']')) {
        /* --apply-update --headless: "[ nn%] text" */
        f = pct / 100.0;
        text = strchr(line, ']') + 1;
        while (*text == ' ') text++;
    }
    if (f >= 0) {
        char *t = xprintf("progress %.3f %s", J.base + J.span * f, text);
        J.out(t);
        free(t);
    } else {
        J.out(line);
    }
}

static void job_say(const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    job_line(s);
}

static void inst_out(void *user, const char *line) {
    (void)user;
    job_line(line);
}

static void write_disclaimer_mark(const char *game) {
    char *mark = path_join(game, ".disclaimer-accepted");
    mkdir_p(game);
    if (!path_exists(mark)) write_all(mark, "accepted\n", 9);
    free(mark);
}

/* an install with the product's earlier names, now built with the new ones */
static void adopt_old(const char *root) {
    char *d = inst_old_adopt(root, S.version, inst_out, NULL);
    set_target(d);
    free(d);
}

/* that install's build cache (the compiler, the objects) under the new name,
 * so it is not downloaded again: only the default folder, only when the new
 * one is not there, and only a folder setup's own entries are in */
static void adopt_old_cache(void) {
    if (!PRODUCT_OLD_DIR[0] || S.cache_given || S.launcher || path_exists(S.cache) || !inst_old_present(S.dest)) return;
    const wchar_t *wla = _wgetenv(L"LOCALAPPDATA");
    char *la = wla && *wla ? w2u(wla) : NULL;
    if (!la) return;
    char *old = path_join(la, PRODUCT_OLD_DIR), *tc = path_join(old, "toolchain"), *wk = path_join(old, "work");
    if (path_exists(tc) || path_exists(wk)) {
        wchar_t *a = u2w(old), *b = u2w(S.cache);
        if (MoveFileExW(a, b, 0)) job_say("setup's files in %s are now in %s", old, S.cache);
        free(a);
        free(b);
    }
    free(old);
    free(tc);
    free(wk);
    free(la);
}

/* the in-game updater's install, from the setup window: this release into
 * <dest>\update\staging, then its STILLBLEED.exe --apply-update */
static int run_update_job(void) {
    char *st = path_join(S.dest, "update\\staging");
    adopt_old_cache();
    J.base = 0;
    J.span = 1;
    job_say("progress 0.01 Copying the new version next to the installed one");
    rm_rf(st);
    if (path_exists(st)) {
        job_say("error: the folder update\\staging in %s cannot be cleared (is a file in it open?)", S.dest);
        free(st);
        return 1;
    }
    int rc = inst_copy_package(S.pkg_root, st, &S.cancel, inst_out, NULL);
    if (rc) {
        job_say(rc == -2 ? "error: cancelled" : "error: the new version could not be copied to %s", st);
        rm_rf(st);
        free(st);
        return 1;
    }
    {
        char *mk = path_join(st, ".stillbleed-update");
        char *t = xprintf("%s\n", S.version ? S.version : "0");
        write_all(mk, t, strlen(t));
        free(t);
        free(mk);
    }
    sbuf cmd = {0};
    char *exe = path_join(st, PRODUCT_STUB_EXE);
    arg_add(&cmd, exe);
    arg_add(&cmd, "--apply-update");
    arg_add(&cmd, "--root");
    arg_add(&cmd, S.dest);
    arg_add(&cmd, "--headless");
    arg_add(&cmd, "--no-launch");
    arg_add(&cmd, "--cache");
    arg_add(&cmd, S.cache);
    if (S.toolchain) { arg_add(&cmd, "--toolchain"); arg_add(&cmd, S.toolchain); }
    if (S.opt.jobs > 0) { char n[16]; snprintf(n, sizeof n, "%d", S.opt.jobs); arg_add(&cmd, "--jobs"); arg_add(&cmd, n); }
    J.base = 0.03;
    J.span = 0.97;
    unsigned long code = 1;
    /* review 8 F-4: from here the updater swaps the install's files and rolls
     * back on failure.  It must not be stopped halfway: Cancel and close wait
     * for it (S.no_stop), and it is not in the kill-on-close job, so it
     * finishes (or rolls back) even if this window's process dies. */
    InterlockedExchange(&S.no_stop, 1);
    if (child_start_nojob(&S.setup, cmd.s, st)) {
        job_say("error: the new version's installer could not be started");
    } else {
        pump(&S.setup, job_line);
        child_wait(&S.setup, INFINITE, &code);
        child_close(&S.setup);
    }
    sb_free(&cmd);
    free(exe);
    free(st);
    if (code == 0) adopt_old(S.dest);   /* (still not to be stopped) */
    InterlockedExchange(&S.no_stop, 0);
    return (int)code;
}

static int run_job(void) {
    S.last_error[0] = 0;
    S.cancel = 0;
    J.base = 0;
    J.span = 1;
    if (S.job == JOB_UPDATE) return run_update_job();
    set_target(S.job == JOB_COPY ? S.pkg_root : S.dest);   /* (a retry after Back starts from here again) */
    if (S.job == JOB_COPY) {
        job_say("progress 0.01 Copying " PRODUCT_NAME " to %s", S.dest);
        /* the manifest first (review 8 F-3): a copy that is cancelled or
         * fails still leaves a folder that is STILLBLEED's, so Install again
         * may use it (and --uninstall may clear it) */
        if (mkdir_p(S.dest) == 0) inst_write_manifest(S.dest, S.pkg_root);
        int rc = inst_copy_package(S.pkg_root, S.dest, &S.cancel, inst_out, NULL);
        if (rc) {
            if (rc == -2) job_say("error: cancelled");
            else if (!S.last_error[0]) job_say("error: " PRODUCT_NAME "'s files could not be copied to %s", S.dest);
            return 1;
        }
        inst_write_manifest(S.dest, S.pkg_root);
        set_target(S.dest);
        J.base = 0.03;
        J.span = 0.97;
    } else if (S.register_entry || S.portable) {
        inst_write_manifest(S.root, S.root);   /* an install in place: the package is this folder */
    }
    if (S.accepted) write_disclaimer_mark(S.game);
    if (start_setup(S.opt.disc, S.opt.fast, S.opt.jobs, S.opt.in_place, S.opt.upd)) {
        job_say("error: the setup program could not be started (%s)", S.setup_exe);
        return 1;
    }
    pump(&S.setup, job_line);
    unsigned long code = 1;
    child_wait(&S.setup, INFINITE, &code);
    child_close(&S.setup);
    if (code == 0 && !S.launcher && inst_old_present(S.root)) adopt_old(S.root);
    return (int)code;
}

/* after a finished job: the Installed apps entry and the shortcuts (none
 * for a portable install) */
static void post_install(void) {
    if (S.launcher) return;
    if (S.register_entry && !S.portable) {
        if (inst_reg_write(S.root, S.version, inst_dir_size(S.root)))
            job_say("warning: " PRODUCT_NAME " could not be added to Installed apps");
        else job_say("Added " PRODUCT_NAME " to Installed apps (Settings > Apps > Installed apps)");
        inst_shortcuts_make(S.root, S.opt.start_sc, S.opt.desk_sc, inst_out, NULL);
    } else {
        inst_reg_refresh(S.root, S.version);
    }
}

/* the job for an install folder: in place, a copy, or an update of the
 * install there; NULL, or why the folder cannot be used */
static const char *choose_job(const char *dir) {
    inst_env e;
    inst_env_from_process(&e, S.cache, S.pkg_root);
    const char *why = inst_refusal(dir, &e);
    if (why) return why;
    free(S.dest);
    S.dest = inst_path_norm(dir);
    if (inst_path_eq(S.dest, S.pkg_root)) {
        S.job = JOB_INPLACE;
        return NULL;
    }
    {   /* review 8 F-6: a RecompLauncher install is the launcher's to update */
        char *g = path_join(S.dest, "game");
        int l = build_is_launchers(g);
        free(g);
        if (l) return "RecompLauncher manages the " PRODUCT_NAME " in that folder: update it in the launcher, or choose "
                      "another folder.";
    }
    switch (inst_dir_state(S.dest)) {
    case INST_DIR_BUILT:
        S.job = JOB_UPDATE;
        return NULL;
    case INST_DIR_FOREIGN:
        return "That folder already has other files in it. Choose an empty folder or a new one.";
    case INST_DIR_NOT_DIR:
        return "That is a file, not a folder.";
    default:
        S.job = JOB_COPY;
        return NULL;
    }
}

/* ------------------------------------------------------------ headless */

/* --headless output, redacted like setup's own (review 4 nit): the user
 * profile folder becomes %USERPROFILE%, the user name %USERNAME%, so a
 * launcher's or a tester's copy of it can go into a bug report */
static void hprintf(const char *fmt, ...) {
    static bugrep_names nm;
    static int have;
    if (!have) {
        bugrep_names_from_env(&nm);
        have = 1;
    }
    char s[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    size_t cap = strlen(s) * 6 + 256;
    char *o = (char *)malloc(cap);
    if (!o) abort();
    bugrep_redact_names(s, &nm, o, cap);
    fputs(o, stdout);
    fflush(stdout);
    free(o);
}

static void print_line(const char *line) {
    const char *text;
    double f = parse_line(line, &text);
    if (f >= 0) hprintf("[%3d%%] %s\n", (int)(f * 100 + 0.5), text);
    else hprintf("%s\n", line);
}

static int run_headless(const char *disc, int no_launch, int clear, const char *install_dir, int no_register,
                        int portable) {
    if (!disc) disc = S.last_disc[0] ? S.last_disc : NULL;
    J.out = print_line;
    S.job = JOB_INPLACE;
    S.register_entry = 0;
    S.portable = 0;   /* without --install-dir: in place, as before (nothing registered, no manifest) */
    if (install_dir) {
        S.portable = portable && !S.launcher;
        char *d = path_abs(install_dir);
        const char *why = choose_job(d);
        free(d);
        if (why) {
            hprintf("--install-dir: %s\n", why);
            return 2;
        }
        S.register_entry = !no_register && !S.portable && !S.launcher;
        hprintf("install folder %s (%s%s)\n", S.dest,
                S.job == JOB_INPLACE ? "in place" : S.job == JOB_COPY ? "a new install" : "an update of the install there",
                S.portable ? ", portable" : "");
    }
    if (S.job != JOB_UPDATE && !disc) { hprintf("--headless needs --disc <image>\n"); return 2; }
    S.opt.disc = disc ? xstrdup(disc) : NULL;
    unsigned long code = (unsigned long)run_job();
    hprintf("setup exit code %lu\n", code);
    if (code) {
        if (S.last_error[0]) hprintf("setup stopped: %s\n", S.last_error);
        return (int)code;
    }
    if (!build_ready()) { hprintf("setup finished but the build is not ready\n"); return 1; }
    if (install_dir) post_install();
    hprintf("ready\n");
    {
        char *t = finish_summary();
        hprintf("finish: %s\n", t);
        free(t);
    }
    /* the finish screen's choice, without the window (--clear-cache: ticked) */
    {
        char s[32];
        int64_t n = cache_size_now();
        cc_format_size(n, s, sizeof s);
        hprintf("finish: setup files %s (%lld bytes) in %s; %s\n", s, (long long)n, S.cache,
                clear && n > 0 ? "clearing" : "kept");
        if (clear && n > 0) {
            if (start_clear()) { hprintf("cannot start %s\n", S.setup_exe); return 1; }
            pump(&S.setup, print_line);
            child_wait(&S.setup, INFINITE, &code);
            child_close(&S.setup);
            hprintf("clear exit code %lu; ready %s\n", code, build_ready() ? "yes" : "NO");
            if (!build_ready()) return 1;
        }
    }
    if (no_launch) return 0;
    return launch_game() ? 1 : 0;
}

/* ------------------------------------------------------------ the window: controls */

static int dpx(int v) { return MulDiv(v, S.dpi, 96); }

/* owner-drawn check boxes and radio buttons keep their state here */
static int chk_get(HWND h) { return (int)(GetWindowLongPtrW(h, GWLP_USERDATA) & 1); }
static void chk_set(HWND h, int on) {
    LONG_PTR v = GetWindowLongPtrW(h, GWLP_USERDATA);
    SetWindowLongPtrW(h, GWLP_USERDATA, on ? (v | 1) : (v & ~(LONG_PTR)1));
    InvalidateRect(h, NULL, TRUE);
}
static int chk_is_radio(HWND h) { return (int)((GetWindowLongPtrW(h, GWLP_USERDATA) >> 1) & 0xFF); }

static HWND mkc(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int id) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | style, 0, 0, 10, 10, S.wnd, (HMENU)(INT_PTR)id, NULL, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)S.th.font, FALSE);
    return c;
}
/* a check box (group 0) or a radio button of group g */
static HWND mkcheck(const wchar_t *text, int id, int group, int tabstop) {
    HWND c = mkc(L"BUTTON", text, BS_OWNERDRAW | (tabstop ? WS_TABSTOP : 0), 0, id);
    SetWindowLongPtrW(c, GWLP_USERDATA, (LONG_PTR)group << 1);
    return c;
}

static void set_text(HWND h, const char *u) {
    wchar_t *w = u2w(u);
    SetWindowTextW(h, w);
    free(w);
}

/* push buttons: themed in light mode, drawn by hand in dark mode (the
 * themed dark push button is not dependable on every Windows 10 / 11) */
static void style_button(HWND b) {
    LONG_PTR st = GetWindowLongPtrW(b, GWL_STYLE) & ~(LONG_PTR)0xF;
    st |= S.dark ? BS_OWNERDRAW : (b == S.next ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON);
    SendMessageW(b, BM_SETSTYLE, (WPARAM)(st & 0xFFFF), TRUE);
    ui_control_theme(b, S.dark, UI_BUTTON);
}

static HWND *all_controls(int *n) {
    static HWND a[40];
    HWND list[] = {S.head, S.intro, S.disc, S.browse, S.data, S.inplace, S.updchk, S.prog, S.status, S.log, S.clear,
                   S.next, S.cancelb, S.back, S.dtext, S.agree, S.ldisc, S.ldir, S.dir, S.change, S.dirnote,
                   S.start_sc, S.desk_sc, S.rupd, S.updpath, S.rnew, S.fin, S.launch, S.unsaves, S.uncache,
                   S.portable_cb};
    *n = (int)(sizeof list / sizeof list[0]);
    memcpy(a, list, sizeof list);
    return a;
}

static void apply_theme_all(void) {
    ui_window_dark(S.wnd, S.dark);
    int n;
    HWND *a = all_controls(&n);
    for (int i = 0; i < n; i++) {
        if (!a[i]) continue;
        SendMessageW(a[i], WM_SETFONT, (WPARAM)(a[i] == S.head ? S.th.head_font : S.th.font), FALSE);
    }
    HWND btn[] = {S.browse, S.change, S.next, S.cancelb, S.back};
    for (size_t i = 0; i < sizeof btn / sizeof btn[0]; i++)
        if (btn[i]) style_button(btn[i]);
    HWND ed[] = {S.disc, S.dir};
    for (size_t i = 0; i < sizeof ed / sizeof ed[0]; i++)
        if (ed[i]) ui_control_theme(ed[i], S.dark, UI_EDIT);
    HWND me[] = {S.dtext, S.log, S.fin};
    for (size_t i = 0; i < sizeof me / sizeof me[0]; i++)
        if (me[i]) ui_control_theme(me[i], S.dark, UI_MULTIEDIT);
    if (S.prog) ui_control_theme(S.prog, S.dark, UI_PROGRESS);
    RedrawWindow(S.wnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

static void make_theme(void) {
    ui_theme_free(&S.th);
    ui_theme_make(&S.th, S.dark, S.dpi);
}

/* DISCLAIMER.md as plain text for the box: no markdown marks, paragraphs
 * joined, list items on their own lines, links as their text (and the
 * address when it is a web address) */
static char *md_to_text(const char *md) {
    sbuf o = {0};
    sb_add(&o, "");
    int para_open = 0;
    const char *p = md;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char *line = (char *)malloc(n + 1);
        memcpy(line, p, n);
        line[n] = 0;
        if (n && line[n - 1] == '\r') line[--n] = 0;
        char *s = line;
        while (*s == ' ') s++;
        if (!*s) {
            if (para_open) sb_add(&o, "\r\n\r\n");
            para_open = 0;
        } else {
            int bullet = (s[0] == '-' || s[0] == '*') && s[1] == ' ';
            int head = s[0] == '#';
            if (head) {
                while (*s == '#') s++;
                while (*s == ' ') s++;
            }
            if (bullet) {
                if (para_open) sb_add(&o, "\r\n");
                sb_add(&o, "\xE2\x80\xA2 ");
                s += 2;
            } else if (para_open) {
                sb_add(&o, " ");
            }
            for (char *q = s; *q; q++) {
                if (*q == '*' || *q == '`') continue;
                if (*q == '[') {
                    char *rb = strchr(q, ']');
                    if (rb && rb[1] == '(') {
                        char *rp = strchr(rb, ')');
                        if (rp) {
                            sb_addn(&o, q + 1, (size_t)(rb - q - 1));
                            if (!strncmp(rb + 2, "http", 4)) {
                                sb_add(&o, " (");
                                sb_addn(&o, rb + 2, (size_t)(rp - rb - 2));
                                sb_add(&o, ")");
                            }
                            q = rp;
                            continue;
                        }
                    }
                }
                sb_addn(&o, q, 1);
            }
            if (head) {
                sb_add(&o, "\r\n\r\n");
                para_open = 0;
            } else {
                para_open = 1;
            }
        }
        free(line);
        if (!e) break;
        p = e + 1;
    }
    return o.s;
}

/* ------------------------------------------------------------ the window: pages */

static void show(HWND h, int on) {
    if (h) ShowWindow(h, on ? SW_SHOWNA : SW_HIDE);
}

static void place(HWND h, int x, int y, int w, int hh) {
    if (h) SetWindowPos(h, NULL, dpx(x), dpx(y), dpx(w), dpx(hh), SWP_NOZORDER | SWP_NOACTIVATE);
}

static int client_w(void) { return 600; }

/* every control's place on the current page (96-dpi units, scaled) */
static void layout(void) {
    int W = client_w(), H = S.client_h, F = H - 52;
    place(S.head, 20, 14, W - 40, 30);
    /* footer: Back, Next, Cancel on the right */
    int bw = 92, bh = 28, by = F + 12;
    /* Next takes Cancel's place when there is none.  Cancel's own WS_VISIBLE
     * style, not IsWindowVisible: before the window is first shown every
     * child counts as invisible, which put Next under Cancel on the uninstall
     * page (laid out before ShowWindow). */
    int slot = (GetWindowLongW(S.cancelb, GWL_STYLE) & WS_VISIBLE) ? 1 : 0;
    place(S.cancelb, W - 20 - bw, by, bw, bh);
    place(S.next, W - 20 - (slot + 1) * bw - slot * 8, by, bw, bh);
    place(S.back, W - 20 - (slot + 2) * bw - (slot + 1) * 8, by, bw, bh);
    {
        int m = dpx(6);
        if (S.dtext) SendMessageW(S.dtext, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(m, m));
        if (S.log) SendMessageW(S.log, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(m, m));
    }
    switch (S.page) {
    case P_DISCLAIMER:
        place(S.intro, 20, 48, W - 40, 20);
        place(S.dtext, 20, 76, W - 40, F - 76 - 44);
        place(S.agree, 20, F - 36, W - 40, 26);
        break;
    case P_OPTIONS: {
        int y;
        if (S.mode == MODE_UPDATE) {
            place(S.intro, 20, 48, W - 40, 20);
            place(S.rupd, 20, 76, W - 40, 24);
            place(S.updpath, 46, 100, W - 66, 18);
            place(S.rnew, 20, 122, W - 40, 24);
            y = 154;
        } else {
            place(S.intro, 20, 48, W - 40, 40);
            y = 96;
        }
        place(S.ldisc, 20, y, W - 40, 18);
        place(S.disc, 20, y + 20, W - 40 - 108, 25);
        place(S.browse, W - 20 - 100, y + 19, 100, 27);
        place(S.data, 20, y + 52, W - 40, 24);
        place(S.inplace, 20, y + 76, W - 40, 24);
        int y2 = y + 110;
        if (S.mode != MODE_INPLACE) {
            place(S.ldir, 20, y2, W - 40, 18);
            place(S.dir, 20, y2 + 20, W - 40 - 108, 25);
            place(S.change, W - 20 - 100, y2 + 19, 100, 27);
            place(S.dirnote, 20, y2 + 49, W - 40, 34);
            place(S.portable_cb, 20, y2 + 84, W - 40, 24);
            place(S.start_sc, 20, y2 + 110, (W - 40) / 2, 24);
            place(S.desk_sc, 20 + (W - 40) / 2, y2 + 110, (W - 40) / 2, 24);
            y2 += 142;
        }
        place(S.updchk, 20, y2, W - 40, 24);
        break;
    }
    case P_PROGRESS:
        place(S.status, 20, 50, W - 40, 20);
        place(S.prog, 20, 76, W - 40, 14);
        place(S.log, 20, 100, W - 40, F - 100 - 14);
        break;
    case P_FINISH:
        place(S.fin, 20, 52, W - 40, 176);   /* room for a long download path and the portable line */
        place(S.clear, 20, 236, W - 40, 40);
        place(S.launch, 20, 282, W - 40, 24);
        break;
    case P_UNINSTALL:
        place(S.fin, 20, 52, W - 40, 72);
        place(S.unsaves, 20, 128, W - 40, 40);
        place(S.uncache, 20, 172, W - 40, 40);
        break;
    case P_UNDONE:
        place(S.fin, 20, 52, W - 40, F - 52 - 10);
        break;
    }
}

static void update_option_state(void) {
    int busy = S.running;
    int newcopy = S.mode != MODE_UPDATE || chk_get(S.rnew);
    EnableWindow(S.disc, !busy && newcopy);
    EnableWindow(S.browse, !busy && newcopy);
    /* (the labels stay enabled: a disabled static is drawn embossed, unreadable
     * in dark mode; WM_CTLCOLORSTATIC greys them with their edit box) */
    InvalidateRect(S.ldisc, NULL, TRUE);
    InvalidateRect(S.ldir, NULL, TRUE);
    EnableWindow(S.data, !busy && newcopy);
    EnableWindow(S.inplace, !busy && newcopy);
    EnableWindow(S.dir, !busy && newcopy);
    EnableWindow(S.change, !busy && newcopy);
    EnableWindow(S.portable_cb, !busy && newcopy);
    /* a portable install makes no shortcuts: greyed out (and unticked) */
    EnableWindow(S.start_sc, !busy && newcopy && !chk_get(S.portable_cb));
    EnableWindow(S.desk_sc, !busy && newcopy && !chk_get(S.portable_cb));
    EnableWindow(S.updchk, !busy && newcopy);
    if (S.page == P_OPTIONS) SetWindowTextW(S.next, S.mode == MODE_UPDATE && !newcopy ? L"Update" : L"Install");
    if (S.page == P_DISCLAIMER) EnableWindow(S.next, chk_get(S.agree));
}

static void set_dirnote(const char *msg, int err) {
    S.dirnote_err = err;
    set_text(S.dirnote, msg);
    InvalidateRect(S.dirnote, NULL, TRUE);
}

static void default_dirnote(void) {
    set_dirnote("Saves, settings and logs are kept in this folder. Program Files is not used: it needs administrator "
                "rights.", 0);
}

static void show_page(int p) {
    S.page = p;
    HWND pages[6][24] = {
        {S.intro, S.dtext, S.agree},
        {S.intro, S.ldisc, S.disc, S.browse, S.data, S.inplace, S.updchk, S.ldir, S.dir, S.change, S.dirnote,
         S.start_sc, S.desk_sc, S.rupd, S.updpath, S.rnew, S.portable_cb},
        {S.status, S.prog, S.log},
        {S.fin, S.clear, S.launch},
        {S.fin, S.unsaves, S.uncache},
        {S.fin},
    };
    int n;
    HWND *a = all_controls(&n);
    for (int i = 0; i < n; i++) {
        HWND h = a[i];
        if (!h || h == S.head || h == S.next || h == S.cancelb || h == S.back) continue;
        int on = 0;
        for (int k = 0; k < 24 && pages[p][k]; k++)
            if (pages[p][k] == h) on = 1;
        if (p == P_OPTIONS) {
            if (S.mode == MODE_INPLACE &&
                (h == S.ldir || h == S.dir || h == S.change || h == S.dirnote || h == S.start_sc || h == S.desk_sc ||
                 h == S.portable_cb))
                on = 0;
            if (S.mode != MODE_UPDATE && (h == S.rupd || h == S.updpath || h == S.rnew)) on = 0;
            if (!PRODUCT_UPDATES && h == S.updchk) on = 0;   /* a game not updated from inside: no box */
        }
        if (p == P_FINISH && h == S.clear) on = S.cache_bytes > 0;
        if (p == P_UNINSTALL && h == S.uncache) on = S.cache_bytes > 0;
        show(h, on);
    }
    show(S.back, 0);
    show(S.next, 1);
    show(S.cancelb, 1);
    EnableWindow(S.next, TRUE);
    EnableWindow(S.cancelb, TRUE);
    switch (p) {
    case P_DISCLAIMER:
        SetWindowTextW(S.head, L"Before you install");
        SetWindowTextW(S.intro, L"Please read this. It is shown once, before the first install.");
        SetWindowTextW(S.next, L"Next");
        SetWindowTextW(S.cancelb, L"Cancel");
        break;
    case P_OPTIONS: {
        char *h = xprintf("Install " PRODUCT_NAME " %s", S.version ? S.version : "");
        set_text(S.head, h);
        free(h);
        if (S.mode == MODE_UPDATE) {
            char *t = S.reg_old ? xprintf(PRODUCT_OLD_NAME " %s, the earlier name of " PRODUCT_NAME ", is installed on this computer.",
                                          S.reg_ver ? S.reg_ver : "")
                                : xprintf(PRODUCT_NAME " %s is installed on this computer.", S.reg_ver ? S.reg_ver : "");
            set_text(S.intro, t);
            free(t);
        } else {
            SetWindowTextW(S.intro, L"" PRODUCT_NAME " builds the game on this computer from your own " PRODUCT_GAME " disc image "
                                    L"(" PRODUCT_DISC_DESC "). Nothing from the disc leaves your computer; it takes a "
                                    L"few minutes."
#if PRODUCT_DISCS > 1
                                    L" Choose the image of disc 1; setup finds the other discs in the same folder "
                                    L"(or in folders side by side) and installs them all."
#endif
                                    );
        }
        show(S.back, S.had_disclaimer);
        SetWindowTextW(S.back, L"< Back");
        SetWindowTextW(S.cancelb, L"Cancel");
        break;
    }
    case P_PROGRESS:
        SetWindowTextW(S.head, S.job == JOB_UPDATE ? L"Updating " PRODUCT_NAME : L"Installing " PRODUCT_NAME);
        show(S.next, 0);
        SetWindowTextW(S.cancelb, L"Cancel");
        SetWindowTextW(S.back, L"< Back");
        break;
    case P_FINISH:
        SetWindowTextW(S.head, S.job == JOB_UPDATE ? L"" PRODUCT_NAME " is updated" : L"" PRODUCT_NAME " is installed");
        SetWindowTextW(S.next, L"Finish");
        show(S.cancelb, 0);
        break;
    case P_UNINSTALL:
        SetWindowTextW(S.head, L"Uninstall " PRODUCT_NAME);
        SetWindowTextW(S.next, L"Uninstall");
        SetWindowTextW(S.cancelb, L"Cancel");
        break;
    case P_UNDONE:
        SetWindowTextW(S.head, L"" PRODUCT_NAME " is uninstalled");
        SetWindowTextW(S.next, L"Close");
        show(S.cancelb, 0);
        break;
    }
    update_option_state();
    layout();
    RedrawWindow(S.wnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void log_append(const char *u) {
    wchar_t *w = u2w(u);
    int len = GetWindowTextLengthW(S.log);
    if (len > 200000) { SetWindowTextW(S.log, L""); len = 0; }
    SendMessageW(S.log, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageW(S.log, EM_REPLACESEL, FALSE, (LPARAM)w);
    SendMessageW(S.log, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
    free(w);
}

static void set_status(const char *u) { set_text(S.status, u); }

/* the finish page's text (malloc'd): sum is finish_summary()'s line, root
 * the install folder, pkg_root the downloaded one */
static char *finish_text(const char *sum, const char *root, const char *pkg_root, int launcher, int registered,
                         int portable) {
    sbuf t = {0};
    sb_printf(&t, "%s\r\n\r\nInstalled in: %s\r\n", sum, root);
    if (!launcher && !inst_path_eq(root, pkg_root))
        sb_printf(&t, "\r\nYou can delete the folder you downloaded now (and its zip): %s\r\n", pkg_root);
    if (!launcher && portable)
        sb_add(&t, "\r\nPortable: to remove " PRODUCT_NAME ", delete this folder (copy game\\saves and game\\" PRODUCT_INI " "
                   "first to keep your saves).");
    else if (!launcher && registered)
        sb_add(&t, "\r\nTo remove " PRODUCT_NAME " later, use Settings > Apps > Installed apps.");
    return t.s;
}

/* the finish page: the summary, the cache question, Launch */
static void show_finish(void) {
    S.finished = 1;
    S.cache_bytes = cache_size_now();
    SendMessageW(S.prog, PBM_SETPOS, 1000, 0);
    char *sum = finish_summary();
    char *t = finish_text(sum, S.root, S.pkg_root, S.launcher, S.register_entry, S.portable);
    free(sum);
    set_text(S.fin, t);
    log_append(PRODUCT_NAME " is installed.");
    free(t);
    if (S.cache_bytes > 0) {
        char s[32];
        cc_format_size(S.cache_bytes, s, sizeof s);
        char *q = xprintf("Free %s of setup files (the game doesn't need them; a future update would download the "
                          "compiler again)", s);
        set_text(S.clear, q);
        free(q);
        chk_set(S.clear, CLEAR_CACHE_DEFAULT);
    }
    chk_set(S.launch, 1);
    show_page(P_FINISH);
    SetFocus(S.next);
}

static void post_line(const char *line) { PostMessageW(S.wnd, WM_APP_LINE, 0, (LPARAM)xstrdup(line)); }

static DWORD WINAPI job_thread(LPVOID p) {
    (void)p;
    J.out = post_line;
    int code = run_job();
    PostMessageW(S.wnd, WM_APP_DONE, (WPARAM)code, 0);
    return 0;
}

static DWORD WINAPI clear_thread(LPVOID p) {
    (void)p;
    pump(&S.setup, post_line);
    unsigned long code = 1;
    child_wait(&S.setup, INFINITE, &code);
    PostMessageW(S.wnd, WM_APP_CLEARED, (WPARAM)code, 0);
    return 0;
}

/* Finish: frees the setup files first when the box is ticked.  1 if it is
 * clearing (the window waits for WM_APP_CLEARED), 0 to go on at once. */
static int finish_clear(int what) {
    if (!S.finished || S.cache_bytes <= 0 || !IsWindowVisible(S.clear) || !chk_get(S.clear)) return 0;
    if (start_clear()) {
        log_append("The setup files could not be removed (" PRODUCT_SETUP_CMD " did not start); they were kept.");
        return 0;
    }
    S.after_clear = what;
    S.running = 1;
    EnableWindow(S.next, FALSE);
    SetWindowTextW(S.head, L"Freeing the setup files...");
    CloseHandle(CreateThread(NULL, 0, clear_thread, NULL, 0, NULL));
    return 1;
}

static void finish_and_close(void) {
    int launch = chk_get(S.launch);
    if (finish_clear(launch ? 1 : 2)) return;
    if (launch && launch_game()) {
        MessageBoxW(S.wnd, L"The game could not be started.", L"" PRODUCT_NAME, MB_OK | MB_ICONWARNING);
        return;
    }
    DestroyWindow(S.wnd);
}

static wchar_t *get_text(HWND h) {
    int n = GetWindowTextLengthW(h);
    wchar_t *w = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
    GetWindowTextW(h, w, n + 1);
    return w;
}

/* Install / Update on the options page */
static void on_install(void) {
    wchar_t *wd = get_text(S.disc);
    char *disc = w2u(wd);
    free(wd);
    int newcopy = S.mode != MODE_UPDATE || chk_get(S.rnew);
    S.portable = 0;
    if (S.mode == MODE_INPLACE) {
        free(S.dest);
        S.dest = xstrdup(S.pkg_root);
        S.job = JOB_INPLACE;
        S.register_entry = 0;
    } else if (!newcopy) {
        free(S.dest);
        S.dest = xstrdup(S.reg_loc);
        S.job = JOB_UPDATE;
        S.register_entry = 1;
    } else {
        wchar_t *wdir = get_text(S.dir);
        char *dir = w2u(wdir);
        free(wdir);
        const char *why = choose_job(dir);
        free(dir);
        if (why) {
            set_dirnote(why, 1);
            SetFocus(S.dir);
            free(disc);
            return;
        }
        default_dirnote();
        S.portable = chk_get(S.portable_cb);
        S.register_entry = !S.portable;
    }
    if (S.job != JOB_UPDATE && !*disc) {
        MessageBoxW(S.wnd, L"Choose the disc image of your " PRODUCT_GAME " disc first (.gdi, .cue or .chd).", L"" PRODUCT_NAME,
                    MB_OK | MB_ICONINFORMATION);
        free(disc);
        return;
    }
    free(S.opt.disc);
    S.opt.disc = disc;
    S.opt.in_place = chk_get(S.inplace);
    S.opt.upd = PRODUCT_UPDATES ? chk_get(S.updchk) : -1;   /* -1: no --update-check */
    S.opt.start_sc = newcopy && S.mode != MODE_INPLACE && !S.portable && chk_get(S.start_sc);
    S.opt.desk_sc = newcopy && S.mode != MODE_INPLACE && !S.portable && chk_get(S.desk_sc);
    if (S.job == JOB_UPDATE && !newcopy) S.opt.start_sc = S.opt.desk_sc = 0;
    S.last_error[0] = 0;
    S.failed = 0;
    SetWindowTextW(S.log, L"");
    SendMessageW(S.prog, PBM_SETPOS, 0, 0);
    set_status("Starting");
    show_page(P_PROGRESS);
    S.running = 1;
    CloseHandle(CreateThread(NULL, 0, job_thread, NULL, 0, NULL));
}

static void on_browse(void) {
    wchar_t file[2048] = L"";
    OPENFILENAMEW of;
    memset(&of, 0, sizeof of);
    of.lStructSize = sizeof of;
    of.hwndOwner = S.wnd;
    of.lpstrFilter = L"Disc images (*.gdi, *.cue, *.chd)\0*.gdi;*.cue;*.chd\0All files\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = 2048;
#if PRODUCT_DISCS > 1
    of.lpstrTitle = L"Your " PRODUCT_GAME " disc 1 image (the other discs are found beside it; another disc's image "
                    L"chosen here is used for that disc)";
#else
    of.lpstrTitle = L"Your " PRODUCT_GAME " disc image";
#endif
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
#if PRODUCT_DISCS > 1
    /* N11: several images at once, and a choice adds to the box's images (a
     * disc the folder scan would take otherwise is replaced by the player's;
     * empty the box to start again) */
    of.Flags |= OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    if (!GetOpenFileNameW(&of)) return;
    char *list[16];
    int n = 0;
    {
        wchar_t *cur = get_text(S.disc);
        char *cu = w2u(cur);
        free(cur);
        n = disc_list(cu, list, 8);
        free(cu);
    }
    /* one file: its full path; several: the folder, then each name, NUL-separated */
    const wchar_t *first = file, *next = file + wcslen(file) + 1;
    char *dir = w2u(first);
    if (!*next) {
        list[n++] = dir;
        dir = NULL;
    }
    for (; *next && n < 16; next += wcslen(next) + 1) {
        char *nm = w2u(next);
        list[n++] = path_join(dir, nm);
        free(nm);
    }
    free(dir);
    sbuf b = {0};
    sb_add(&b, "");
    int kept = 0;
    for (int i = 0; i < n; i++) {
        int dup = 0;
        for (int k = i + 1; k < n && !dup; k++) dup = !_stricmp(list[i], list[k]);   /* the later one stays */
        if (!dup) {
            if (n > 1) sb_printf(&b, "%s\"%s\"", kept++ ? " " : "", list[i]);
            else sb_add(&b, list[i]);
        }
        free(list[i]);
    }
    set_text(S.disc, b.s);
    sb_free(&b);
#else
    if (GetOpenFileNameW(&of)) SetWindowTextW(S.disc, file);
#endif
}

static const GUID k_clsid_fod = {0xDC1C5A9C, 0xE88A, 0x4dde, {0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7}};
static const GUID k_iid_fod = {0xd57c7288, 0xd4ad, 0x4768, {0xbe, 0x02, 0x9d, 0x96, 0x95, 0x32, 0xd9, 0x60}};
static const GUID k_iid_si = {0x43826d1e, 0xe718, 0x42ee, {0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe}};

/* Change...: a folder picker; the folder gets \STILLBLEED added (Inno Setup's
 * way) unless it is named so already or is the downloaded folder */
static void on_change_dir(void) {
    IFileOpenDialog *d = NULL;
    if (FAILED(CoCreateInstance(&k_clsid_fod, NULL, CLSCTX_INPROC_SERVER, &k_iid_fod, (void **)&d))) return;
    FILEOPENDIALOGOPTIONS o = 0;
    IFileOpenDialog_GetOptions(d, &o);
    IFileOpenDialog_SetOptions(d, o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(d, L"Choose where to install " PRODUCT_NAME);
    {
        /* start in the nearest folder of the current text that exists */
        wchar_t *cur = get_text(S.dir);
        char *u = w2u(cur);
        free(cur);
        while (*u && !path_is_dir(u)) {
            char *pd = path_dir(u);
            free(u);
            u = pd;
        }
        if (*u) {
            wchar_t *wu = u2w(u);
            IShellItem *si = NULL;
            if (SUCCEEDED(SHCreateItemFromParsingName(wu, NULL, &k_iid_si, (void **)&si)) && si) {
                IFileOpenDialog_SetFolder(d, si);
                IShellItem_Release(si);
            }
            free(wu);
        }
        free(u);
    }
    if (SUCCEEDED(IFileOpenDialog_Show(d, S.wnd))) {
        IShellItem *r = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(d, &r)) && r) {
            PWSTR p = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(r, SIGDN_FILESYSPATH, &p)) && p) {
                char *u = w2u(p), *dir = inst_pick_to_dir(u, S.pkg_root);
                set_text(S.dir, dir);
                inst_env e;
                inst_env_from_process(&e, S.cache, S.pkg_root);
                const char *why = inst_refusal(dir, &e);
                if (why) set_dirnote(why, 1);
                else default_dirnote();
                free(u);
                free(dir);
                CoTaskMemFree(p);
            }
            IShellItem_Release(r);
        }
    }
    IFileOpenDialog_Release(d);
}

/* "Portable install" ticked: the shortcuts unticked (and greyed out by
 * update_option_state), the install folder the one this exe runs from (the
 * unzipped package: an install in place; Change... still picks another).
 * Unticked: the folder and the shortcut boxes as they were before, unless
 * the folder was changed meanwhile. */
static void set_portable(int on) {
    chk_set(S.portable_cb, on);
    if (on) {
        S.pre_portable.start_sc = chk_get(S.start_sc);
        S.pre_portable.desk_sc = chk_get(S.desk_sc);
        wchar_t *w = get_text(S.dir);
        free(S.pre_portable.dir);
        S.pre_portable.dir = w2u(w);
        free(w);
        chk_set(S.start_sc, 0);
        chk_set(S.desk_sc, 0);
        set_text(S.dir, S.pkg_root);
    } else {
        chk_set(S.start_sc, S.pre_portable.start_sc);
        chk_set(S.desk_sc, S.pre_portable.desk_sc);
        wchar_t *w = get_text(S.dir);
        char *cur = w2u(w);
        free(w);
        if (S.pre_portable.dir && inst_path_eq(cur, S.pkg_root)) set_text(S.dir, S.pre_portable.dir);
        free(cur);
    }
    default_dirnote();
    update_option_state();
}

static void on_click_check(HWND h) {
    int g = chk_is_radio(h);
    if (h == S.portable_cb) {
        set_portable(!chk_get(h));
        return;
    }
    if (!g) {
        chk_set(h, !chk_get(h));
    } else {
        HWND grp[2][2] = {{S.data, S.inplace}, {S.rupd, S.rnew}};
        for (int i = 0; i < 2; i++)
            if (grp[i][0] == h || grp[i][1] == h) {
                chk_set(grp[i][0], grp[i][0] == h);
                chk_set(grp[i][1], grp[i][1] == h);
            }
    }
    update_option_state();
}

/* ------------------------------------------------------------ the uninstall */

static struct {
    char *root, *tcid;
    int keep_user, clear_cache, headless;
    inst_un_result res;
    cc_result cres;
    int cache_rc, reg, links;
    sbuf log;
} UN;

static void un_log(void *user, const char *line) {
    (void)user;
    if (UN.headless) hprintf("%s\n", line);
    sb_add(&UN.log, line);
    sb_add(&UN.log, "\r\n");
}

static void do_uninstall(void) {
    sb_add(&UN.log, "");
    /* the files first; the shortcuts and the Installed apps entry only when
     * they all went, so a failed uninstall can be run again from there
     * (review 8 F-2; inst_remove_files then keeps STILLBLEED.exe too) */
    inst_remove_files(UN.root, UN.keep_user, un_log, NULL, &UN.res);
    if (!UN.res.failed) {
        UN.links = inst_shortcuts_remove(UN.root, un_log, NULL);
        UN.reg = inst_reg_delete_if(UN.root);
        if (UN.reg == 1) un_log(NULL, "removed " PRODUCT_NAME " from Installed apps");
    } else {
        un_log(NULL, "kept the shortcuts and the Installed apps entry (some files could not be removed)");
    }
    UN.cache_rc = 0;
    if (UN.clear_cache && path_is_dir(S.cache)) {
        char *extra[1] = {UN.root};
        const char *why = cc_refusal_env(S.cache, (const char *const *)extra, 1);
        if (why) {
            un_log(NULL, why);
            UN.cache_rc = -1;
        } else {
            const wchar_t *wla = _wgetenv(L"LOCALAPPDATA");
            char *la = wla && *wla ? w2u(wla) : NULL;
            int ours = cc_root_is_ours(S.cache, la, NULL, 0);
            free(la);
            UN.cache_rc = cc_clear(S.cache, UN.tcid, ours, un_log, NULL, &UN.cres);
        }
    }
}

/* the result for the last page / --headless: malloc'd */
static char *un_summary(void) {
    sbuf t = {0};
    if (UN.res.failed) {
        sb_printf(&t, "Some files could not be removed (%d): is " PRODUCT_NAME " still running? Close it and uninstall "
                      "again, or delete the folder yourself:\r\n%s\r\n",
                  UN.res.failed, UN.root);
    } else if (UN.res.root_removed) {
        sb_printf(&t, PRODUCT_NAME " was removed from this computer (%s).\r\n", UN.root);
    } else if (UN.keep_user && UN.res.kept) {
        sb_printf(&t, PRODUCT_NAME " was removed. Your saves and settings are kept in:\r\n%s\\game\r\n"
                      "(" PRODUCT_INI ", saves\\ with the memory cards and quick saves, and bugreports\\). Install "
                      PRODUCT_NAME " into the same folder to use them again, or delete the folder.\r\n",
                  UN.root);
    } else {
        sb_printf(&t, PRODUCT_NAME " was removed. Files that are not " PRODUCT_NAME "'s were left in %s.\r\n", UN.root);
    }
    if (UN.clear_cache) {
        char s[32];
        cc_format_size(UN.cres.bytes_freed, s, sizeof s);
        sb_printf(&t, "\r\nThe build cache: %s freed%s.", s, UN.cache_rc ? " (some files were left)" : "");
    }
    return t.s;
}

/* a copy of this exe in %TEMP% runs the uninstall (an exe cannot delete
 * itself); it removes itself at the end */
static int un_relaunch(const char *root, int argc, wchar_t **wargv) {
    wchar_t tmp[MAX_PATH + 1], self[32768], dir[MAX_PATH + 64], exe[MAX_PATH + 96];
    if (!GetTempPathW(MAX_PATH + 1, tmp)) return -1;
    GetModuleFileNameW(NULL, self, 32768);
    swprintf(dir, MAX_PATH + 64, L"%ls" PRODUCT_DIR "-uninstall-" "%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryW(dir, NULL);
    swprintf(exe, MAX_PATH + 96, L"%ls\\" PRODUCT_STUB_EXE, dir);
    if (!CopyFileW(self, exe, FALSE)) return -1;
    sbuf cmd = {0};
    char *ue = w2u(exe);
    arg_add(&cmd, ue);
    free(ue);
    arg_add(&cmd, "--uninstall");
    arg_add(&cmd, "--root");
    arg_add(&cmd, root);
    {
        char n[32];
        snprintf(n, sizeof n, "%lu", (unsigned long)GetCurrentProcessId());
        arg_add(&cmd, "--wait-pid");
        arg_add(&cmd, n);
    }
    for (int i = 1; i < argc; i++) {   /* the rest as given (but --root / --wait-pid) */
        char *a = w2u(wargv[i]);
        if (!strcmp(a, "--root") || !strcmp(a, "--wait-pid")) {
            i++;
        } else if (strcmp(a, "--uninstall")) {
            arg_add(&cmd, a);
        }
        free(a);
    }
    wchar_t *wc = u2w(cmd.s);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    BOOL ok = CreateProcessW(exe, wc, NULL, NULL, FALSE, 0, NULL, tmp, &si, &pi);
    free(wc);
    sb_free(&cmd);
    if (!ok) return -1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)pi.dwProcessId;
}

/* the copy in %TEMP%\STILLBLEED-uninstall-<pid>: deleted by a hidden cmd once
 * this process has exited */
static void un_remove_self(void) {
    wchar_t self[32768];
    GetModuleFileNameW(NULL, self, 32768);
    char *u = w2u(self), *d = path_dir(u);
    const char *base = strrchr(d, '\\');
    if (base && !_strnicmp(base + 1, PRODUCT_DIR "-uninstall-", sizeof PRODUCT_DIR "-uninstall-" - 1)) {
        wchar_t sys[MAX_PATH], cmdexe[MAX_PATH + 16];
        GetSystemDirectoryW(sys, MAX_PATH);
        swprintf(cmdexe, MAX_PATH + 16, L"%ls\\cmd.exe", sys);
        char *uc = w2u(cmdexe);
        char *c = xprintf("\"%s\" /d /c ping -n 3 127.0.0.1 >nul & del /f /q \"%s\" & rmdir \"%s\"", uc, u, d);
        free(uc);
        wchar_t *wc = u2w(c);
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        wchar_t tmp[MAX_PATH + 1];
        GetTempPathW(MAX_PATH + 1, tmp);
        if (CreateProcessW(cmdexe, wc, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, tmp, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        free(wc);
        free(c);
    }
    free(u);
    free(d);
}

/* game\illbleed.exe in use (the game running): its file cannot be opened
 * without sharing */
static int game_running(const char *root) {
    char *exe = path_join(root, "game\\" PRODUCT_GAME_EXE);
    wchar_t *w = u2w(exe);
    HANDLE h = CreateFileW(w, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    int r = h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(w);
    free(exe);
    return r;
}

/* ------------------------------------------------------------ the window: messages */

static int run_window_loop(void);

/* Cancel or close while the updater swaps the installed copy's files */
static void no_stop_note(HWND h) {
    MessageBoxW(h, L"The installed copy is being updated now. This cannot be stopped halfway; if anything fails, "
                   L"the previous version stays installed. Please wait until it has finished.",
                L"" PRODUCT_NAME, MB_OK | MB_ICONINFORMATION);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wp;
        RECT r;
        GetClientRect(h, &r);
        int F = dpx(S.client_h - 52);
        RECT top = {0, 0, r.right, F}, foot = {0, F, r.right, r.bottom}, ln = {0, F, r.right, F + 1};
        FillRect(dc, &top, S.th.br_bg);
        FillRect(dc, &foot, S.th.br_footer);
        HBRUSH lb = CreateSolidBrush(S.th.line);
        FillRect(dc, &ln, lb);
        DeleteObject(lb);
        return 1;
    }
    case WM_PAINT: {
        /* a 1-px frame round the text boxes, in the theme's colour (the
         * themed client edge is bright white in dark mode) */
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HWND boxes[] = {S.dtext, S.log};
        HBRUSH fb = CreateSolidBrush(S.dark ? RGB(80, 80, 80) : RGB(190, 190, 190));
        for (size_t i = 0; i < sizeof boxes / sizeof boxes[0]; i++) {
            if (!boxes[i] || !IsWindowVisible(boxes[i])) continue;
            RECT r;
            GetWindowRect(boxes[i], &r);
            MapWindowPoints(NULL, h, (POINT *)&r, 2);
            InflateRect(&r, 1, 1);
            FrameRect(dc, &r, fb);
        }
        DeleteObject(fb);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        HWND c = (HWND)lp;
        SetBkMode(dc, OPAQUE);
        if (c == S.dtext || c == S.log) {
            SetTextColor(dc, S.th.edit_text);
            SetBkColor(dc, S.th.edit_bg);
            return (LRESULT)S.th.br_edit;
        }
        COLORREF fg = S.th.text;
        if (c == S.head) fg = S.th.head;
        else if (c == S.dirnote) fg = S.dirnote_err ? S.th.err : S.th.sub;
        else if (c == S.updpath) fg = S.th.sub;
        if (!IsWindowEnabled(c) || (c == S.ldisc && !IsWindowEnabled(S.disc)) || (c == S.ldir && !IsWindowEnabled(S.dir)))
            fg = S.th.disabled;
        SetTextColor(dc, fg);
        SetBkColor(dc, S.th.bg);
        return (LRESULT)S.th.br_bg;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, S.th.edit_text);
        SetBkColor(dc, S.th.edit_bg);
        return (LRESULT)S.th.br_edit;
    }
    case WM_CTLCOLORBTN: {
        HWND c = (HWND)lp;
        HDC dc = (HDC)wp;
        int foot = c == S.next || c == S.cancelb || c == S.back;
        SetBkColor(dc, foot ? S.th.footer : S.th.bg);
        return (LRESULT)(foot ? S.th.br_footer : S.th.br_bg);
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d = (const DRAWITEMSTRUCT *)lp;
        HWND c = d->hwndItem;
        if (c == S.next || c == S.cancelb || c == S.back || c == S.browse || c == S.change) {
            ui_draw_button(d, &S.th, c == S.next);
        } else {
            ui_draw_check(d, &S.th, chk_get(c), chk_is_radio(c) != 0);
        }
        return TRUE;
    }
    case DM_GETDEFID:
        /* Enter on the uninstall page (focus on a check box) is Cancel, not
         * Uninstall: that takes a click or Enter on the button itself */
        return MAKELRESULT(S.page == P_UNINSTALL ? ID_CANCEL : ID_NEXT, DC_HASDEFID);
    case WM_GETMINMAXINFO:
        if (S.shot) {   /* --ui-shot: the whole window even on a screen smaller than it */
            MINMAXINFO *mm = (MINMAXINFO *)lp;
            mm->ptMaxTrackSize.x = mm->ptMaxSize.x = 4000;
            mm->ptMaxTrackSize.y = mm->ptMaxSize.y = 4000;
            return 0;
        }
        break;
    case WM_DPICHANGED: {
        if (S.force_dpi) return 0;
        S.dpi = HIWORD(wp);
        make_theme();
        apply_theme_all();
        const RECT *r = (const RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && !S.force_dark && !wcscmp((const wchar_t *)lp, L"ImmersiveColorSet")) {
            int d = ui_system_dark();
            if (d != S.dark) {
                S.dark = d;
                ui_app_dark(d);
                make_theme();
                apply_theme_all();
                layout();
            }
        }
        break;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        HWND c = (HWND)lp;
        if (c && (code == BN_CLICKED || code == BN_DOUBLECLICKED) && (GetWindowLongPtrW(c, GWL_STYLE) & 0xF) == BS_OWNERDRAW &&
            c != S.next && c != S.cancelb && c != S.back && c != S.browse && c != S.change) {
            on_click_check(c);
            return 0;
        }
        if (code != BN_CLICKED && id != ID_NEXT) break;
        switch (id) {
        case ID_BROWSE: on_browse(); return 0;
        case ID_CHANGE: on_change_dir(); return 0;
        case ID_BACK:
            if (S.page == P_OPTIONS && S.had_disclaimer) show_page(P_DISCLAIMER);
            else if (S.page == P_PROGRESS && !S.running) show_page(P_OPTIONS);
            return 0;
        case ID_NEXT:
            if (!IsWindowVisible(S.next) || !IsWindowEnabled(S.next)) return 0;
            if (S.page == P_DISCLAIMER) {
                S.accepted = 1;
                show_page(P_OPTIONS);
            } else if (S.page == P_OPTIONS) {
                on_install();
            } else if (S.page == P_FINISH) {
                finish_and_close();
            } else if (S.page == P_UNINSTALL) {
                if (game_running(UN.root)) {
                    MessageBoxW(h, L"" PRODUCT_NAME " is running. Close the game first, then press Uninstall again.",
                                L"" PRODUCT_NAME, MB_OK | MB_ICONINFORMATION);
                    return 0;
                }
                UN.keep_user = !chk_get(S.unsaves);
                UN.clear_cache = S.cache_bytes > 0 && chk_get(S.uncache);
                HCURSOR oc = SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_WAIT));
                do_uninstall();
                SetCursor(oc);
                char *t = un_summary();
                set_text(S.fin, t);
                free(t);
                S.un_done = 1;
                show_page(P_UNDONE);
            } else if (S.page == P_UNDONE) {
                DestroyWindow(h);
            }
            return 0;
        case ID_CANCEL:
            if (S.running) {
                if (S.after_clear) return 0;
                if (S.no_stop) {
                    no_stop_note(h);
                    return 0;
                }
                if (MessageBoxW(h, L"Stop the setup?", L"" PRODUCT_NAME, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    if (S.no_stop) {   /* the updater started meanwhile */
                        no_stop_note(h);
                        return 0;
                    }
                    S.cancel = 1;
                    job_kill_all();
                    set_status("Cancelled.");
                }
            } else {
                DestroyWindow(h);
            }
            return 0;
        }
        break;
    }
    case WM_APP_CLEARED: {
        child_close(&S.setup);
        S.running = 0;
        S.cache_bytes = 0;
        if (S.after_clear == 1 && launch_game()) {
            MessageBoxW(h, L"The game could not be started.", L"" PRODUCT_NAME, MB_OK | MB_ICONWARNING);
        }
        DestroyWindow(h);
        return 0;
    }
    case WM_APP_LINE: {
        char *line = (char *)lp;
        const char *text;
        double f = parse_line(line, &text);
        if (f >= 0) {
            SendMessageW(S.prog, PBM_SETPOS, (WPARAM)(int)(f * 1000), 0);
            set_status(text);
        }
        log_append(line);
        free(line);
        return 0;
    }
    case WM_APP_DONE: {
        S.running = 0;
        if (wp == 0 && build_ready()) {
            J.out = log_append;
            post_install();
            show_finish();
        } else {
            S.failed = 1;
            char msg[1300];
            snprintf(msg, sizeof msg, "Setup stopped: %s", S.last_error[0] ? S.last_error : "see the log below.");
            set_status(msg);
            SetWindowTextW(S.head, L"Setup stopped");
            SetWindowTextW(S.cancelb, L"Close");
            show(S.back, 1);
            wchar_t *w = u2w(msg);
            MessageBoxW(h, w, L"" PRODUCT_NAME, MB_OK | MB_ICONWARNING);
            free(w);
        }
        return 0;
    }
    case WM_CLOSE:
        if (S.running) {
            if (S.after_clear) return 0;   /* freeing the setup files: the window closes when that is done */
            if (S.no_stop) {
                no_stop_note(h);
                return 0;
            }
            if (MessageBoxW(h, L"Stop the setup and close?", L"" PRODUCT_NAME, MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
            if (S.no_stop || !S.running) {   /* the updater started (or the job ended) meanwhile */
                if (S.no_stop) no_stop_note(h);
                else DestroyWindow(h);
                return 0;
            }
            S.cancel = 1;
            job_kill_all();
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* the window and every control, hidden; show_page() shows a page */
static void create_window(const wchar_t *title, int client_h) {
    static int registered;
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    HINSTANCE hi = GetModuleHandleW(NULL);
    if (!registered) {
        WNDCLASSW wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = wndproc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = NULL;
        wc.lpszClassName = L"" PRODUCT_WCLASS "Setup";
        wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
        RegisterClassW(&wc);
        registered = 1;
    }
    S.client_h = client_h;
    ui_app_dark(S.dark);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    S.wnd = CreateWindowExW(0, L"" PRODUCT_WCLASS "Setup", title, style, CW_USEDEFAULT, CW_USEDEFAULT, 600, 400, NULL, NULL, hi,
                            NULL);
    S.dpi = S.force_dpi ? S.force_dpi : ui_dpi_for(S.wnd);
    make_theme();
    /* the size for this DPI, centred on the window's monitor */
    {
        typedef BOOL(WINAPI * adj_fn)(LPRECT, DWORD, BOOL, DWORD, UINT);
        adj_fn adj = (adj_fn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
        RECT r = {0, 0, dpx(client_w()), dpx(client_h)};
        int sys = ui_dpi_for(S.wnd);
        if (adj) adj(&r, style, FALSE, 0, (UINT)sys);
        else AdjustWindowRectEx(&r, style, FALSE, 0);
        MONITORINFO mi;
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromWindow(S.wnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        int w = r.right - r.left, hh = r.bottom - r.top;
        int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2;
        int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - hh) / 2;
        SetWindowPos(S.wnd, NULL, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    S.head = mkc(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, ID_HEAD);
    S.intro = mkc(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, ID_INTRO);
    S.dtext = mkc(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 0, ID_DTEXT);
    S.agree = mkcheck(L"I have read this, and I own a copy of " PRODUCT_GAME " for the Dreamcast", ID_AGREE, 0, 1);
    S.ldisc = mkc(L"STATIC", L"Your disc image (.gdi, .cue or .chd):", SS_LEFT | SS_NOPREFIX, 0, ID_LDISC);
    S.disc = mkc(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_DISC);
    S.browse = mkc(L"BUTTON", L"Browse...", BS_PUSHBUTTON | WS_TABSTOP, 0, ID_BROWSE);
    S.data = mkcheck(L"Install the game data (1.2 GB, recommended): the disc image is no longer needed", ID_DATA, 1, 1);
    S.inplace = mkcheck(L"Keep using my disc image where it is", ID_INPLACE, 1, 0);
    S.rupd = mkcheck(L"Update the installed copy (your saves and settings are kept)", ID_RUPD, 2, 1);
    S.updpath = mkc(L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 0, ID_UPDPATH);
    S.rnew = mkcheck(L"Install a separate copy:", ID_RNEW, 2, 0);
    S.ldir = mkc(L"STATIC", L"Install folder:", SS_LEFT | SS_NOPREFIX, 0, ID_LDIR);
    S.dir = mkc(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_DIR);
    S.change = mkc(L"BUTTON", L"Change...", BS_PUSHBUTTON | WS_TABSTOP, 0, ID_CHANGE);
    S.dirnote = mkc(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 0, ID_DIRNOTE);
    S.portable_cb = mkcheck(L"Portable install (no shortcuts or Installed apps entry; everything stays in this folder)",
                            ID_PORTABLE, 0, 1);
    S.start_sc = mkcheck(L"Create a Start menu shortcut", ID_START, 0, 1);
    S.desk_sc = mkcheck(L"Create a desktop shortcut", ID_DESK, 0, 1);
    S.updchk = mkcheck(L"Automatically check for updates (the game asks GitHub once a day)", ID_UPDCHK, 0, 1);
    S.status = mkc(L"STATIC", L"", SS_LEFTNOWORDWRAP | SS_NOPREFIX, 0, ID_STATUS);
    S.prog = mkc(PROGRESS_CLASSW, L"", 0, 0, ID_PROG);
    SendMessageW(S.prog, PBM_SETRANGE32, 0, 1000);
    S.log = mkc(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL, 0, ID_LOG);
    S.fin = mkc(L"EDIT", L"", ES_MULTILINE | ES_READONLY, 0, ID_FIN);
    S.clear = mkcheck(L"", ID_CLEAR, 0, 1);
    S.launch = mkcheck(L"Launch " PRODUCT_NAME, ID_LAUNCH, 0, 1);
    S.unsaves = mkcheck(L"Also delete my saves and settings (memory cards, quick saves, " PRODUCT_INI " and bug "
                        L"reports). Unticked, they stay in the folder.",
                        ID_UNSAVES, 0, 1);
    S.uncache = mkcheck(L"", ID_UNCACHE, 0, 1);
    S.back = mkc(L"BUTTON", L"< Back", BS_PUSHBUTTON | WS_TABSTOP, 0, ID_BACK);
    S.next = mkc(L"BUTTON", L"Next", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, ID_NEXT);
    S.cancelb = mkc(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 0, ID_CANCEL);
    show(S.head, 1);
    apply_theme_all();
}

static void destroy_window_state(void) {
    if (S.wnd) DestroyWindow(S.wnd);
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) continue;
        DispatchMessageW(&msg);
    }
    S.wnd = NULL;
}

static int run_window_loop(void) {
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(S.wnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}

/* the options page's starting values */
static void fill_options(void) {
    if (S.last_disc[0]) set_text(S.disc, S.last_disc);
    chk_set(prev_in_place() ? S.inplace : S.data, 1);
    if (ini_update_check() == 1) chk_set(S.updchk, 1);
    const wchar_t *wla = _wgetenv(L"LOCALAPPDATA");
    char *la = wla && *wla ? w2u(wla) : NULL;
    char *dd = inst_default_dir(la);
    set_text(S.dir, dd);
    free(dd);
    free(la);
    default_dirnote();
    chk_set(S.portable_cb, 0);
    chk_set(S.start_sc, 1);
    chk_set(S.desk_sc, 0);
    if (S.mode == MODE_UPDATE) {
        char *t = xprintf("%s", S.reg_loc);
        set_text(S.updpath, t);
        free(t);
        chk_set(S.rupd, 1);
        chk_set(S.rnew, 0);
        if (S.reg_ver && S.version && !strcmp(S.reg_ver, S.version))
            SetWindowTextW(S.rupd, L"Reinstall the installed copy (same version; your saves and settings are kept)");
    }
}

/* the disclaimer once: before the first install (not after it was accepted
 * here or in the install this would update) */
static int disclaimer_needed(void) {
    if (S.launcher) return 0;
    char *m1 = path_join(S.game, ".disclaimer-accepted");
    int seen = path_exists(m1);
    free(m1);
    if (!seen && S.reg_loc) {
        char *m2 = path_join(S.reg_loc, "game\\.disclaimer-accepted");
        seen = path_exists(m2);
        free(m2);
    }
    return !seen;
}

static void load_disclaimer(void) {
    char *dp = path_join(S.pkg_root, "DISCLAIMER.md");
    char *t = (char *)read_all(dp, NULL);
    char *txt = md_to_text(t ? t : STILLBLEED_NOTICE " No game data is included or downloaded.");
    set_text(S.dtext, txt);
    free(txt);
    free(t);
    free(dp);
}

static int run_window(void) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    wchar_t title[128];
    wchar_t *wv = u2w(S.version ? S.version : "");
    swprintf(title, 128, L"" PRODUCT_NAME " %ls setup", wv);
    free(wv);
    create_window(title, SETUP_CLIENT_H);
    fill_options();
    load_disclaimer();
    S.had_disclaimer = disclaimer_needed();
    if (S.mode == MODE_INPLACE && S.last_disc[0])
        SetWindowTextW(S.intro, L"This release needs a new build: press Install (your saves and settings are kept).");
    show_page(S.had_disclaimer ? P_DISCLAIMER : P_OPTIONS);
    if (S.mode == MODE_INPLACE && S.last_disc[0] && S.page == P_OPTIONS)
        SetWindowTextW(S.intro, L"This release needs a new build: press Install (your saves and settings are kept).");
    ShowWindow(S.wnd, SW_SHOW);
    SetFocus(S.page == P_DISCLAIMER ? S.agree : S.next);
    run_window_loop();
    ui_theme_free(&S.th);
    return 0;
}

/* --uninstall */
static int run_uninstall(const char *root_arg, unsigned long wait_pid, int headless, int del_saves, int keep_cache,
                         int argc, wchar_t **wargv) {
    char *root = inst_path_norm(root_arg ? root_arg : S.pkg_root);
    /* review 8 F-5 / F-6: refused before anything else (no copy in %TEMP%):
     * a folder is STILLBLEED's only with its manifest, the Installed apps
     * entry naming it, or a build.json setup wrote (a STILLBLEED.exe alone
     * is not enough); a launcher's copy is removed in the launcher */
    {
        char *game = path_join(root, "game"), *mf = path_join(root, INST_MANIFEST);
        int ours = !inst_path_is_root(root) && (path_exists(mf) || inst_reg_points_to(root) || build_json_is_ours(game));
        const wchar_t *rl = _wgetenv(L"RECOMPLAUNCHER_DATA");
        int launcher = (rl && *rl) || build_is_launchers(game);
        free(game);
        free(mf);
        if (!ours || launcher) {
            if (!ours) {
                if (headless) hprintf("uninstall: %s is not a " PRODUCT_NAME " folder\n", root);
                else MessageBoxW(NULL, L"This folder does not hold " PRODUCT_NAME "; nothing was removed.", L"" PRODUCT_NAME,
                                 MB_OK | MB_ICONINFORMATION);
            } else {
                if (headless) hprintf("uninstall: this copy is managed by a launcher; remove it there\n");
                else MessageBoxW(NULL, L"A launcher (RecompLauncher) installed this copy: remove it in the launcher.",
                                 L"" PRODUCT_NAME, MB_OK | MB_ICONINFORMATION);
            }
            free(root);
            un_remove_self();
            return 2;
        }
    }
    /* running from inside the install: a copy in %TEMP% takes over */
    if (inst_path_under(S.pkg_root, root)) {
        int pid = un_relaunch(root, argc, wargv);
        if (pid < 0) {
            if (headless) hprintf("uninstall: cannot copy " PRODUCT_STUB_EXE " to the temporary folder\n");
            else MessageBoxW(NULL, L"The uninstall could not start (the temporary folder is not writable).",
                             L"" PRODUCT_NAME, MB_OK | MB_ICONERROR);
            return 1;
        }
        if (headless) hprintf("uninstall continues in pid %d\n", pid);
        return 0;
    }
    if (wait_pid) {
        HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)wait_pid);
        if (p) {
            WaitForSingleObject(p, 30000);
            CloseHandle(p);
        }
    }
    int rc = 0;
    {
        memset(&UN, 0, sizeof UN);
        UN.root = root;
        UN.tcid = toolchain_id_at(root);
        UN.headless = headless;
        S.cache_bytes = cc_size(S.cache, UN.tcid);
        if (headless) {
            if (game_running(root)) {
                hprintf("uninstall: " PRODUCT_NAME " is running; close it first\n");
                rc = 3;
            } else {
                UN.keep_user = !del_saves;
                UN.clear_cache = !keep_cache && S.cache_bytes > 0;
                do_uninstall();
                char *t = un_summary();
                hprintf("%s\n", t);
                hprintf("uninstall: removed %d, kept %d, left %d, failed %d; folder %s; Installed apps entry %s; "
                        "shortcuts removed %d\n",
                        UN.res.removed, UN.res.kept, UN.res.foreign, UN.res.failed,
                        UN.res.root_removed ? "removed" : "kept", UN.reg == 1 ? "removed" : "none", UN.links);
                free(t);
                rc = UN.res.failed ? 1 : 0;
            }
        } else {
            CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            create_window(L"Uninstall " PRODUCT_NAME, 300);
            char *t = xprintf("This removes " PRODUCT_NAME " from this computer: the game in the folder below, its "
                              "shortcuts and its entry in Installed apps.\r\n\r\n%s",
                              root);
            set_text(S.fin, t);
            free(t);
            if (S.cache_bytes > 0) {
                char s[32];
                cc_format_size(S.cache_bytes, s, sizeof s);
                char *q = xprintf("Also delete the build cache (%s in %s: the compiler and build files setup "
                                  "downloaded and made)", s, S.cache);
                set_text(S.uncache, q);
                free(q);
                chk_set(S.uncache, 1);
            }
            chk_set(S.unsaves, 0);
            show_page(P_UNINSTALL);
            ShowWindow(S.wnd, SW_SHOW);
            SetFocus(S.cancelb);
            run_window_loop();
            ui_theme_free(&S.th);
        }
        sb_free(&UN.log);
        free(UN.tcid);
    }
    un_remove_self();
    return rc;
}

/* ------------------------------------------------------------ --ui-shot */

static void shot_pump(void) {
    MSG msg;
    for (int i = 0; i < 40; i++) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

static void shot_save(const char *dir, const char *name) {
    UpdateWindow(S.wnd);
    shot_pump();
    char *p = xprintf("%s\\%s-%s-%d.png", dir, name, S.dark ? "dark" : "light", S.dpi);
    wchar_t *w = u2w(p);
    int r = ui_save_png(S.wnd, w);
    printf("%s %s\n", r ? "FAILED" : "wrote", p);
    fflush(stdout);
    free(w);
    free(p);
}

/* "Portable install" clicked, with a made-up downloaded folder in the box */
static void shot_portable(int on) {
    char *real = S.pkg_root;
    S.pkg_root = (char *)"C:\\Users\\Player\\Downloads" "\\" PRODUCT_DIR;
    set_portable(on);
    S.pkg_root = real;
}

/* every page in light and dark with made-up content; nothing is installed */
static int run_ui_shot(const char *dir, const char *only) {
    mkdir_p(dir);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    S.shot = 1;
    S.force_dark = 1;
    if (!S.version) S.version = xstrdup("1.0.0");
    for (int dark = 0; dark < 2; dark++) {
        if (only && ((dark && !strcmp(only, "light")) || (!dark && !strcmp(only, "dark")))) continue;
        S.dark = dark;
        const wchar_t *title = L"" PRODUCT_NAME " 1.0.0 setup";
        /* fresh */
        S.mode = MODE_FRESH;
        S.had_disclaimer = 1;
        create_window(title, SETUP_CLIENT_H);
        fill_options();
        load_disclaimer();
        ShowWindow(S.wnd, SW_SHOWNOACTIVATE);
        show_page(P_DISCLAIMER);
        shot_save(dir, "1-disclaimer");
        chk_set(S.agree, 1);
        update_option_state();
        SetFocus(S.next);
        shot_save(dir, "1b-disclaimer-agreed");
        show_page(P_OPTIONS);
        set_text(S.disc, "D:\\Dreamcast\\" PRODUCT_GAME " (USA)\\" PRODUCT_GAME " (USA).gdi");
        shot_save(dir, "2-options-fresh");
        set_text(S.dir, "C:\\Program Files" "\\" PRODUCT_DIR);
        {
            inst_env e;
            inst_env_from_process(&e, S.cache, S.pkg_root);
            const char *why = inst_refusal("C:\\Program Files" "\\" PRODUCT_DIR, &e);
            set_dirnote(why ? why : "?", 1);
        }
        shot_save(dir, "2b-options-refused");
        /* Portable install ticked, then unticked (the folder and shortcuts back) */
        fill_options();
        set_text(S.disc, "D:\\Dreamcast\\" PRODUCT_GAME " (USA)\\" PRODUCT_GAME " (USA).gdi");
        shot_portable(1);
        shot_save(dir, "2f-options-portable");
        shot_portable(0);
        shot_save(dir, "2g-options-portable-unticked");
        S.job = JOB_COPY;
        show_page(P_PROGRESS);
        SendMessageW(S.prog, PBM_SETPOS, 420, 0);
        set_status("Compiling the game (1,214 of 2,861 files)");
        const char *lines[] = {"copied " PRODUCT_STUB_EXE, "copied setup", "progress 0.05 Checking the disc image",
                               "The disc is " PRODUCT_GAME " (" PRODUCT_DISC_DESC ")", "progress 0.30 Translating the game",
                               "progress 0.42 Compiling the game (1,214 of 2,861 files)"};
        for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) log_append(lines[i]);
        shot_save(dir, "3-progress");
        S.failed = 1;
        set_status("Setup stopped: the disc image is not the supported USA disc (IP.BIN: T-9999N)");
        SetWindowTextW(S.head, L"Setup stopped");
        SetWindowTextW(S.cancelb, L"Close");
        show(S.back, 1);
        shot_save(dir, "3b-failed");
        S.cache_bytes = 456123456;
        set_text(S.fin, "The game data is installed (1.19 GB in game\\data): your disc image is no longer needed."
                        "\r\n\r\nInstalled in: C:\\Users\\Player\\AppData\\Local\\Programs" "\\" PRODUCT_DIR "\r\n\r\nYou can "
                        "delete the folder you downloaded now (and its zip): C:\\Users\\Player\\Downloads" "\\" PRODUCT_DIR
                        "\r\n\r\nTo remove " PRODUCT_NAME " later, use Settings > Apps > Installed apps.");
        set_text(S.clear, "Free 435 MB of setup files (the game doesn't need them; a future update would download "
                          "the compiler again)");
        chk_set(S.launch, 1);
        S.job = JOB_COPY;
        show_page(P_FINISH);
        SetFocus(S.next);
        shot_save(dir, "4-finish");
        {
            char *t = finish_text("The game data is installed (1.19 GB in game\\data): your disc image is no longer "
                                  "needed.",
                                  "D:\\Games" "\\" PRODUCT_DIR, "C:\\Users\\Player\\Downloads" "\\" PRODUCT_DIR, 0, 0, 1);
            set_text(S.fin, t);
            free(t);
            show_page(P_FINISH);
            SetFocus(S.next);
            shot_save(dir, "4b-finish-portable");
        }
        destroy_window_state();
        /* update */
        S.mode = MODE_UPDATE;
        S.reg_loc = xstrdup("C:\\Users\\Player\\AppData\\Local\\Programs" "\\" PRODUCT_DIR);
        S.reg_ver = xstrdup("0.7.32");
        S.had_disclaimer = 0;
        create_window(title, SETUP_CLIENT_H);
        fill_options();
        ShowWindow(S.wnd, SW_SHOWNOACTIVATE);
        show_page(P_OPTIONS);
        shot_save(dir, "2c-options-update");
        chk_set(S.rupd, 0);
        chk_set(S.rnew, 1);
        update_option_state();
        shot_save(dir, "2d-options-update-newcopy");
        shot_portable(1);
        shot_save(dir, "2h-options-update-newcopy-portable");
        destroy_window_state();
        /* rebuild in place */
        S.mode = MODE_INPLACE;
        create_window(title, SETUP_CLIENT_H);
        fill_options();
        set_text(S.disc, "D:\\Dreamcast\\" PRODUCT_GAME " (USA)\\" PRODUCT_GAME " (USA).gdi");
        ShowWindow(S.wnd, SW_SHOWNOACTIVATE);
        show_page(P_OPTIONS);
        SetWindowTextW(S.intro, L"This release needs a new build: press Install (your saves and settings are kept).");
        shot_save(dir, "2e-options-rebuild");
        destroy_window_state();
        /* uninstall */
        create_window(L"Uninstall " PRODUCT_NAME, 300);
        set_text(S.fin, "This removes " PRODUCT_NAME " from this computer: the game in the folder below, its shortcuts and "
                        "its entry in Installed apps.\r\n\r\nC:\\Users\\Player\\AppData\\Local\\Programs" "\\" PRODUCT_DIR);
        S.cache_bytes = 456123456;
        set_text(S.uncache, "Also delete the build cache (435 MB in C:\\Users\\Player\\AppData\\Local" "\\" PRODUCT_DIR ": the "
                            "compiler and build files setup downloaded and made)");
        chk_set(S.uncache, 1);
        ShowWindow(S.wnd, SW_SHOWNOACTIVATE);
        show_page(P_UNINSTALL);
        SetFocus(S.cancelb);
        shot_save(dir, "5-uninstall");
        set_text(S.fin, PRODUCT_NAME " was removed. Your saves and settings are kept in:\r\nC:\\Users\\Player\\AppData\\"
                        "Local\\Programs" "\\" PRODUCT_DIR "\\game\r\n(" PRODUCT_INI ", saves\\ with the memory cards and quick "
                        "saves, and bugreports\\). Install " PRODUCT_NAME " into the same folder to use them again, or "
                        "delete the folder.\r\n\r\nThe build cache: 435 MB freed.");
        show_page(P_UNDONE);
        shot_save(dir, "6-uninstalled");
        destroy_window_state();
        ui_theme_free(&S.th);
        S.cache_bytes = 0;
        free(S.reg_loc);
        free(S.reg_ver);
        S.reg_loc = S.reg_ver = NULL;
    }
    return 0;
}

/* ------------------------------------------------------------ --apply-update */

/* The game's updater (runtime/src/updater.c) downloaded a release, checked
 * its zip against the release's SHA256SUMS.txt and unpacked it into
 * <install>\update\staging; then it started this exe (the NEW release's
 * STILLBLEED.exe, in staging) and closed the game.  (The setup window's
 * "Update the installed copy" puts the release there and starts it too.)
 * Here:
 *   1. wait for the game to exit (--wait-pid)
 *   2. back up the game's build (illbleed.exe, build.json, data\files\
 *      1ST_READ.BIN, data\disc_image.txt) into <install>\update\backup\game
 *   3. the new setup (staging\setup) rebuilds the game: stillbleed-setup
 *      --update --out <install>\game (the installed game data and the build
 *      cache are reused; the new exe is installed only after its boot check)
 *   4. the release's own files (STILLBLEED.exe, setup\, the documents) are
 *      swapped in; the old ones go to <install>\update\backup\root
 *   5. <install>\STILLBLEED.exe --check must say ready
 *   6. <install>\update\result.txt says how it went (the game shows it), the
 *      Installed apps entry (when it is this install's) gets the new version,
 *      and the game starts again
 * Any failure puts back what was moved and copied, so the old version stays
 * installed and playable.  illbleed.ini, the saves, quick saves and bug
 * reports are never touched.  The backup goes when the new version starts
 * (updater.c), so it is there until the new one has run.  Logged, redacted,
 * to game\logs\update.log. */

#define WM_APP_APPLY_DONE (WM_APP + 10)

static struct {
    char *root, *game, *staging, *backup;
    FILE *log;
    int headless;
    HWND wnd, status, prog, intro;
    char error[1200];
    unsigned long wait_pid;
    int jobs;            /* --jobs for setup (0: all cores) */
    int swapped_n;
    char *swapped[64];   /* top-level names moved into the install (rollback) */
    double base, span;   /* setup's 0..1 progress on the bar */
} U;

static char *redact_u(const char *s) {
    static bugrep_names nm;
    static int have;
    if (!have) {
        bugrep_names_from_env(&nm);
        have = 1;
    }
    size_t cap = strlen(s) * 6 + 256;
    char *o = (char *)malloc(cap);
    if (!o) abort();
    bugrep_redact_names(s, &nm, o, cap);
    return o;
}

static void apply_progress(double f, const char *text) {
    if (U.headless) {
        hprintf("[%3d%%] %s\n", (int)(f * 100 + 0.5), text);
        return;
    }
    char *t = xprintf("progress %.3f %s", f, text);
    PostMessageW(U.wnd, WM_APP_LINE, 0, (LPARAM)t);
}

static void ulog(const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    char *r = redact_u(s);
    if (U.log) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(U.log, "%02d:%02d:%02d %s\n", st.wHour, st.wMinute, st.wSecond, r);
        fflush(U.log);
    }
    if (U.headless) hprintf("%s\n", s);
    free(r);
}

static int ufail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.error, sizeof U.error, fmt, ap);
    va_end(ap);
    ulog("error: %s", U.error);
    return -1;
}

/* the setup child's lines: into the log, its progress onto the bar */
static void apply_line(const char *line) {
    const char *text;
    double f = parse_line(line, &text);
    char *r = redact_u(line);
    if (U.log) {
        fprintf(U.log, "  setup: %s\n", r);
        fflush(U.log);
    }
    free(r);
    if (f >= 0) apply_progress(U.base + U.span * f, text);
    else if (U.headless) hprintf("%s\n", line);
}

static const char *const k_game_files[] = {PRODUCT_GAME_EXE, "build.json", "data\\disc_image.txt",
                                           "data\\files\\1ST_READ.BIN"};
#define N_GAME_FILES (sizeof k_game_files / sizeof k_game_files[0])

static int backup_game(void) {
    char *bg = path_join(U.backup, "game");
    int rc = 0;
    for (size_t i = 0; i < N_GAME_FILES && !rc; i++) {
        char *from = path_join(U.game, k_game_files[i]), *to = path_join(bg, k_game_files[i]);
        if (path_exists(from)) {
            char *d = path_dir(to);
            if (mkdir_p(d) || copy_file_u(from, to)) rc = ufail("cannot back up game\\%s", k_game_files[i]);
            free(d);
        }
        free(from);
        free(to);
    }
    free(bg);
    return rc;
}

/* the backed-up build back into game\ (the files setup may have replaced) */
static void restore_game(void) {
    char *bg = path_join(U.backup, "game");
    for (size_t i = 0; i < N_GAME_FILES; i++) {
        char *from = path_join(bg, k_game_files[i]), *to = path_join(U.game, k_game_files[i]);
        char h1[65], h2[65];
        /* an upgrade from the earlier names: that exe is still there, and the
         * new one, which had no backup, goes */
        if (i == 0 && !path_exists(from) && inst_old_present(U.root) && path_exists(to)) {
            wchar_t *w = u2w(to);
            if (DeleteFileW(w)) ulog("took out game\\%s", k_game_files[i]);
            free(w);
        }
        if (path_exists(from) && !(sha256_file(from, h1) == 0 && sha256_file(to, h2) == 0 && !strcmp(h1, h2))) {
            char *tmp = xprintf("%s.restore", to);
            if (copy_file_u(from, tmp) || move_replace(tmp, to, 40)) ulog("warning: could not restore game\\%s", k_game_files[i]);
            else ulog("restored game\\%s", k_game_files[i]);
            free(tmp);
        }
        free(from);
        free(to);
    }
    free(bg);
}

/* the swapped release files back: the new ones to staging, the old ones in place */
static void unswap_root(void) {
    char *br = path_join(U.backup, "root");
    for (int i = U.swapped_n - 1; i >= 0; i--) {
        const char *n = U.swapped[i];
        char *cur = path_join(U.root, n), *st = path_join(U.staging, n), *old = path_join(br, n);
        wchar_t *wc = u2w(cur), *ws = u2w(st), *wo = u2w(old);
        if (path_exists(cur)) {
            if (path_exists(st)) rm_rf(cur);   /* STILLBLEED.exe: a copy */
            else if (!MoveFileExW(wc, ws, 0)) rm_rf(cur);
        }
        if (!path_exists(old)) ulog("took out %s (new in that release)", n);
        else if (!MoveFileExW(wo, wc, 0)) ulog("warning: could not put back %s", n);
        else ulog("put back %s", n);
        free(wc);
        free(ws);
        free(wo);
        free(cur);
        free(st);
        free(old);
        free(U.swapped[i]);
    }
    U.swapped_n = 0;
    free(br);
}

/* step 4: each top-level entry of staging (but game\, update\ and the
 * download marker) replaces the install's */
static int swap_root(void) {
    char *br = path_join(U.backup, "root");
    if (mkdir_p(br)) {
        free(br);
        return ufail("cannot create the backup folder");
    }
    char *pat = path_join(U.staging, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    int rc = 0;
    /* the release's own names only (review 8 F-1): never game\, update\, the
     * manifest, or anything else that found its way into staging */
    if (h == INVALID_HANDLE_VALUE) rc = ufail("the unpacked release is empty");
    while (!rc && h != INVALID_HANDLE_VALUE) {
        char *n = w2u(fd.cFileName);
        if (strcmp(n, ".") && strcmp(n, "..") && inst_is_release_name(U.staging, n)) {
            if (U.swapped_n >= 64) {
                rc = ufail("the release has too many top-level entries");
            } else {
                char *cur = path_join(U.root, n), *st = path_join(U.staging, n), *old = path_join(br, n);
                wchar_t *wc = u2w(cur), *ws = u2w(st), *wo = u2w(old);
                if (path_exists(cur) && !MoveFileExW(wc, wo, 0)) {
                    rc = ufail("cannot move %s aside (is a file of it open?)", n);
                } else {
                    U.swapped[U.swapped_n++] = xstrdup(n);
                    /* this exe runs from staging: a copy of it, the rest moved */
                    int is_self = !_stricmp(n, PRODUCT_STUB_EXE);
                    BOOL ok = is_self ? CopyFileW(ws, wc, TRUE) : MoveFileExW(ws, wc, 0);
                    if (!ok) rc = ufail("cannot put the new %s in place (error %lu)", n, (unsigned long)GetLastError());
                }
                free(wc);
                free(ws);
                free(wo);
                free(cur);
                free(st);
                free(old);
            }
        }
        free(n);
        if (!rc && !FindNextFileW(h, &fd)) break;
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    free(br);
    if (!rc) ulog("release files swapped in (%d entries; the old ones in update\\backup\\root)", U.swapped_n);
    return rc;
}

/* <install>\STILLBLEED.exe --check: 0 ready */
static int check_installed(void) {
    sbuf cmd = {0};
    char *stub = path_join(U.root, PRODUCT_STUB_EXE);
    arg_add(&cmd, stub);
    arg_add(&cmd, "--check");
    child c;
    unsigned long code = 1;
    int r = child_start(&c, cmd.s, U.root, NULL, NULL, 0, NULL, 1);
    if (!r) {
        pump(&c, apply_line);
        child_wait(&c, 120000, &code);
        child_close(&c);
    }
    sb_free(&cmd);
    free(stub);
    return r ? -1 : (int)code;
}

static int apply_steps(void) {
    /* 1. the game closes */
    if (U.wait_pid) {
        apply_progress(0.01, "Waiting for the game to close");
        HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)U.wait_pid);
        if (p) {
            DWORD w = WaitForSingleObject(p, 120000);
            CloseHandle(p);
            if (w != WAIT_OBJECT_0) return ufail("the game did not close; close it and try again");
        }
        ulog("the game (pid %lu) has closed", U.wait_pid);
    }
    /* 2. backup */
    apply_progress(0.03, "Backing up the installed version");
    rm_rf(U.backup);
    if (path_exists(U.backup)) return ufail("cannot clear the old backup in update\\backup");
    if (backup_game()) return -1;
    /* 3. rebuild with the new setup */
    sbuf cmd = {0};
    arg_add(&cmd, S.setup_exe);
    arg_add(&cmd, "--update");
    arg_add(&cmd, "--out");
    arg_add(&cmd, U.game);
    arg_add(&cmd, "--cache");
    arg_add(&cmd, S.cache);
    if (S.toolchain) { arg_add(&cmd, "--toolchain"); arg_add(&cmd, S.toolchain); }
    if (U.jobs > 0) { char n[16]; snprintf(n, sizeof n, "%d", U.jobs); arg_add(&cmd, "--jobs"); arg_add(&cmd, n); }
    ulog("running the new release's setup (--update)");
    U.base = 0.05;
    U.span = 0.85;
    S.last_error[0] = 0;
    if (child_start(&S.setup, cmd.s, S.root, NULL, NULL, 0, NULL, 1)) {
        sb_free(&cmd);
        return ufail("the new release's setup could not be started");
    }
    sb_free(&cmd);
    pump(&S.setup, apply_line);
    unsigned long code = 1;
    child_wait(&S.setup, INFINITE, &code);
    child_close(&S.setup);
    ulog("setup exit code %lu", code);
    if (code) {
        restore_game();
        return ufail("the new version could not be built: %s", S.last_error[0] ? S.last_error : "see game\\logs\\setup.log");
    }
    /* 4. the release's files */
    apply_progress(0.92, "Installing the new release's files");
    if (swap_root()) {
        unswap_root();
        restore_game();
        return -1;
    }
    /* 5. installed and ready? */
    apply_progress(0.96, "Checking the installed version");
    int c = check_installed();
    if (c != 0) {
        ufail("the installed version does not start (" PRODUCT_STUB_EXE " --check: %d)", c);
        unswap_root();
        restore_game();
        return -1;
    }
    /* the uninstall's list of the package's names and the Installed apps
     * entry follow the new release (no-ops for a folder without them) */
    for (int i = 0; i < U.swapped_n; i++) inst_manifest_add(U.root, U.swapped[i]);
    if (inst_reg_refresh(U.root, S.version) == 1) ulog("Installed apps: " PRODUCT_NAME " %s", S.version);
    return 0;
}

static void apply_result(int ok) {
    char *rp = path_join(U.root, "update\\result.txt");
    char *t = ok ? xprintf("ok %s\n", S.version) : xprintf("failed %s\n%s\n", S.version, U.error);
    char *r = redact_u(t);
    write_atomic(rp, r, strlen(r));
    free(r);
    free(t);
    free(rp);
}

static DWORD WINAPI apply_thread(LPVOID p) {
    (void)p;
    int rc = apply_steps();
    PostMessageW(U.wnd, WM_APP_APPLY_DONE, (WPARAM)(rc == 0), 0);
    return 0;
}

static LRESULT CALLBACK apply_wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        FillRect((HDC)wp, &r, S.th.br_bg);
        return 1;
    }
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, S.th.text);
        SetBkColor((HDC)wp, S.th.bg);
        return (LRESULT)S.th.br_bg;
    case WM_APP_LINE: {
        char *line = (char *)lp;
        const char *text;
        double f = parse_line(line, &text);
        if (f >= 0) {
            SendMessageW(U.prog, PBM_SETPOS, (WPARAM)(int)(f * 1000), 0);
            wchar_t *w = u2w(text);
            SetWindowTextW(U.status, w);
            free(w);
        }
        free(line);
        return 0;
    }
    case WM_DPICHANGED: {
        S.dpi = HIWORD(wp);
        make_theme();
        const RECT *r = (const RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        HWND c[] = {U.intro, U.status, U.prog};
        int y[] = {12, 38, 64}, hh[] = {20, 20, 16};
        for (int i = 0; i < 3; i++) {
            SendMessageW(c[i], WM_SETFONT, (WPARAM)S.th.font, TRUE);
            SetWindowPos(c[i], NULL, dpx(16), dpx(y[i]), dpx(468), dpx(hh[i]), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_APP_APPLY_DONE:
        PostQuitMessage(wp ? 0 : 1);
        return 0;
    case WM_CLOSE:
        return 0;   /* stopping half-way is what the rollback is for: not offered */
    }
    return DefWindowProcW(h, m, wp, lp);
}

static int apply_update(const char *root, unsigned long wait_pid, int headless, int no_launch, int jobs) {
    memset(&U, 0, sizeof U);
    U.jobs = jobs;
    U.headless = headless;
    U.wait_pid = wait_pid;
    if (!root) {
        if (headless) hprintf("--apply-update needs --root <install folder>\n");
        return 2;
    }
    U.root = xstrdup(root);
    U.game = path_join(root, "game");
    U.backup = path_join(root, "update\\backup");
    U.staging = xstrdup(S.root);
    /* only ever from <install>\update\staging, over an install */
    char *want = path_join(root, "update\\staging");
    char *bj = path_join(U.game, "build.json");
    int where_ok = !_stricmp(want, U.staging) && path_exists(bj) && path_exists(S.setup_exe) && S.version;
    free(want);
    free(bj);
    if (!where_ok) {
        if (headless) hprintf("--apply-update: this is not an unpacked release in <install>\\update\\staging\n");
        else MessageBoxW(NULL, L"This update cannot be applied from here.", L"" PRODUCT_NAME, MB_OK | MB_ICONERROR);
        return 2;
    }
    /* the compiler: this release's, or the install's, when one is shipped */
    if (!S.toolchain) {
        char *tz = path_join(root, "setup\\toolchain.zip");
        if (path_exists(tz)) S.toolchain = tz;
        else free(tz);
    }
    char *logs = path_join(U.game, "logs");
    mkdir_p(logs);
    char *lp = path_join(logs, "update.log");
    U.log = ufopen(lp, "ab");
    free(lp);
    free(logs);
    ulog(PRODUCT_STUB_EXE " --apply-update: installing " PRODUCT_NAME " %s", S.version);
    int rc;
    if (headless) {
        rc = apply_steps();
    } else {
        INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        S.dark = ui_system_dark();
        ui_app_dark(S.dark);
        WNDCLASSW wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = apply_wndproc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = NULL;
        wc.lpszClassName = L"" PRODUCT_WCLASS "Update";
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        RegisterClassW(&wc);
        wchar_t title[128];
        wchar_t *wv = u2w(S.version);
        swprintf(title, 128, L"Updating " PRODUCT_NAME " to %ls", wv);
        free(wv);
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_MINIMIZEBOX;
        U.wnd = S.wnd = CreateWindowExW(0, wc.lpszClassName, title, style, CW_USEDEFAULT, CW_USEDEFAULT, 500, 140, NULL,
                                        NULL, wc.hInstance, NULL);
        S.dpi = ui_dpi_for(U.wnd);
        make_theme();
        ui_window_dark(U.wnd, S.dark);
        {
            RECT r = {0, 0, dpx(500), dpx(96)};
            AdjustWindowRectEx(&r, style, FALSE, 0);
            SetWindowPos(U.wnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        U.intro = CreateWindowExW(0, L"STATIC", L"Your saves and settings are kept. If anything fails, this version "
                                               L"stays installed.",
                                  WS_CHILD | WS_VISIBLE, dpx(16), dpx(12), dpx(468), dpx(20), U.wnd, NULL, NULL, NULL);
        U.status = CreateWindowExW(0, L"STATIC", L"Starting", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, dpx(16), dpx(38),
                                   dpx(468), dpx(20), U.wnd, NULL, NULL, NULL);
        U.prog = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE, dpx(16), dpx(64), dpx(468), dpx(16), U.wnd,
                                 NULL, NULL, NULL);
        SendMessageW(U.intro, WM_SETFONT, (WPARAM)S.th.font, FALSE);
        SendMessageW(U.status, WM_SETFONT, (WPARAM)S.th.font, FALSE);
        SendMessageW(U.prog, PBM_SETRANGE32, 0, 1000);
        ShowWindow(U.wnd, SW_SHOW);
        CloseHandle(CreateThread(NULL, 0, apply_thread, NULL, 0, NULL));
        MSG msg;
        rc = 1;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        rc = (int)msg.wParam ? -1 : 0;
        DestroyWindow(U.wnd);
    }
    apply_result(rc == 0);
    ulog(rc == 0 ? "updated to " PRODUCT_NAME " %s" : "the update did not install (%s); the previous version stays",
         rc == 0 ? S.version : U.error);
    if (rc && !headless) {
        char *t = xprintf("The update to " PRODUCT_NAME " %s did not install:\n\n%s\n\nThe previous version is still "
                          "installed and starts now (game\\logs\\update.log has the details).",
                          S.version, U.error);
        wchar_t *w = u2w(t);
        MessageBoxW(NULL, w, L"" PRODUCT_NAME, MB_OK | MB_ICONWARNING);
        free(w);
        free(t);
    }
    if (U.log) fclose(U.log);
    /* the game again: the new version, or the old one after a failure */
    S.game = U.game;
    if (!no_launch && launch_game()) {
        if (headless) hprintf("the game could not be started\n");
        return 1;
    }
    if (headless) hprintf(rc == 0 ? "update ok %s\n" : "update failed: %s\n", rc == 0 ? S.version : U.error);
    return rc == 0 ? 0 : 1;
}

/* ------------------------------------------------------------ main */

/* which setup this is: a rebuild in place, an update of the install in
 * Installed apps, or a new install */
static void pick_mode(void) {
    char *bj = path_join(S.game, "build.json");
    int here_built = path_exists(bj);
    free(bj);
    const wchar_t *rl = _wgetenv(L"RECOMPLAUNCHER_DATA");
    S.launcher = (rl && *rl) || build_is_launchers(S.game);
    if (S.launcher || here_built) {
        S.mode = MODE_INPLACE;
        return;
    }
    for (int old = 0; old < 2; old++) {   /* this name's entry, then the earlier name's */
        char *loc = old ? inst_old_reg_get("InstallLocation") : inst_reg_get("InstallLocation");
        char *lg = loc ? path_join(loc, "game") : NULL;
        int loc_launcher = lg && build_is_launchers(lg);
        free(lg);
        if (loc && !loc_launcher && !inst_path_eq(loc, S.pkg_root) && inst_dir_state(loc) == INST_DIR_BUILT) {
            S.mode = MODE_UPDATE;
            S.reg_loc = loc;
            S.reg_old = old;
            char *gj = path_join(loc, "game\\build.json");
            S.reg_ver = json_file_str(gj, "version");
            free(gj);
            if (!S.reg_ver) S.reg_ver = old ? inst_old_reg_get("DisplayVersion") : inst_reg_get("DisplayVersion");
            return;
        }
        free(loc);
    }
    S.mode = MODE_FRESH;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, LPWSTR cl, int show) {
    (void)hi; (void)hp; (void)cl; (void)show;
    int argc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    S.root = exe_dir();
    S.pkg_root = xstrdup(S.root);
    S.dest = xstrdup(S.root);
    S.setup_exe = path_join(S.root, "setup\\" PRODUCT_SETUP_EXE);
    S.game = path_join(S.root, "game");
    /* wide: a profile folder outside the ANSI code page must not be mangled */
    const wchar_t *wla = _wgetenv(L"LOCALAPPDATA");
    char *la = wla && *wla ? w2u(wla) : NULL;
    S.cache = la ? xprintf("%s" "\\" PRODUCT_DIR, la) : path_join(S.root, "cache");
    free(la);
    char *ep = path_join(S.root, "setup\\expected.json");
    S.version = json_file_str(ep, "version");
    free(ep);
    const char *tcenv = getenv("STILLBLEED_TOOLCHAIN");
    if (tcenv && *tcenv) S.toolchain = xstrdup(tcenv);
    char *tzip = path_join(S.root, "setup\\toolchain.zip");
    if (!S.toolchain && path_exists(tzip)) S.toolchain = tzip;
    job_init();

    int check = 0, headless = 0, no_launch = 0, force = 0, clear = 0, apply = 0, uninstall = 0;
    int del_saves = 0, keep_cache = 0, no_register = 0, portable = 0, ui_dpi = 0;
    unsigned long wait_pid = 0;
    char *disc = NULL, *apply_root = NULL, *install_dir = NULL, *shortcuts = NULL, *ui_shot = NULL, *ui_only = NULL;
    S.opt.upd = -1;
    for (int i = 1; i < argc; i++) {
        char *a = w2u(wargv[i]);
        char *v = i + 1 < argc ? w2u(wargv[i + 1]) : NULL;
        if (!strcmp(a, "--check")) check = 1;
        else if (!strcmp(a, "--headless")) headless = 1;
        else if (!strcmp(a, "--fast")) S.opt.fast = 1;   /* a command-line switch only (no box in the window) */
        else if (!strcmp(a, "--no-launch")) no_launch = 1;
        else if (!strcmp(a, "--clear-cache")) clear = 1;   /* --headless: the finish screen's box ticked */
        else if (!strcmp(a, "--disc-in-place")) S.opt.in_place = 1;   /* --headless: the second choice picked */
        else if (!strcmp(a, "--setup")) force = S.force_setup = 1;
        else if (!strcmp(a, "--uninstall")) uninstall = 1;
        else if (!strcmp(a, "--delete-saves")) del_saves = 1;
        else if (!strcmp(a, "--keep-cache")) keep_cache = 1;
        else if (!strcmp(a, "--no-register")) no_register = 1;
        else if (!strcmp(a, "--portable")) portable = 1;   /* --headless: no entry, no shortcuts */
        else if (!strcmp(a, "--disc") && v) {
            if (!disc) disc = v;
            else if (g_nmore < 8) g_more_discs[g_nmore++] = v;
            v = NULL;
            i++;
        }
        else if (!strcmp(a, "--install-dir") && v) { install_dir = v; v = NULL; i++; }
        else if (!strcmp(a, "--shortcuts") && v) { shortcuts = v; v = NULL; i++; }
        else if (!strcmp(a, "--toolchain") && v) { S.toolchain = v; v = NULL; i++; }
        else if (!strcmp(a, "--cache") && v) { S.cache = path_abs(v); S.cache_given = 1; i++; }
        else if (!strcmp(a, "--jobs") && v) { S.opt.jobs = atoi(v); i++; }
        else if (!strcmp(a, "--update-check") && v && (!strcmp(v, "on") || !strcmp(v, "off"))) {
            S.opt.upd = !strcmp(v, "on");
            i++;
        }
        else if (!strcmp(a, "--apply-update")) apply = 1;
        else if (!strcmp(a, "--root") && v) { apply_root = path_abs(v); i++; }
        else if (!strcmp(a, "--wait-pid") && v) { wait_pid = strtoul(v, NULL, 10); i++; }
        else if (!strcmp(a, "--ui-shot") && v) { ui_shot = path_abs(v); i++; }
        else if (!strcmp(a, "--ui-dpi") && v) { ui_dpi = atoi(v); i++; }
        else if (!strcmp(a, "--ui-theme") && v) { ui_only = v; v = NULL; i++; }
        free(a);
        free(v);
    }
    if (ui_shot) {
        S.force_dpi = ui_dpi >= 72 && ui_dpi <= 480 ? ui_dpi : 0;
        return run_ui_shot(ui_shot, ui_only);
    }
    if (apply) return apply_update(apply_root, wait_pid, headless, no_launch, S.opt.jobs);
    if (uninstall) {
        S.dark = ui_system_dark();
        return run_uninstall(apply_root, wait_pid, headless, del_saves, keep_cache, argc, wargv);
    }
    int ready = build_ready();
    if (check) {
        printf("%s\n", ready ? "ready" : "needs-setup");
        fflush(stdout);
        return ready ? 0 : 10;
    }
    {
        const wchar_t *rl = _wgetenv(L"RECOMPLAUNCHER_DATA");
        S.launcher = (rl && *rl) || build_is_launchers(S.game);
    }
    if (headless) {
        S.opt.start_sc = 1;   /* --install-dir: the window's defaults */
        S.opt.desk_sc = 0;
        if (shortcuts) {
            S.opt.start_sc = strstr(shortcuts, "start") != NULL;
            S.opt.desk_sc = strstr(shortcuts, "desktop") != NULL;
        }
        if (portable) {
            no_register = 1;
            S.opt.start_sc = S.opt.desk_sc = 0;
        }
        return run_headless(disc, no_launch, clear, install_dir, no_register, portable);
    }
    if (ready && !force) return launch_game() ? 1 : 0;
    if (!path_exists(S.setup_exe)) {
        MessageBoxW(NULL, L"setup\\" PRODUCT_SETUP_EXE " is missing: unpack the whole release again.", L"" PRODUCT_NAME,
                    MB_OK | MB_ICONERROR);
        return 1;
    }
    pick_mode();
    S.dark = ui_system_dark();
    return run_window();
}
