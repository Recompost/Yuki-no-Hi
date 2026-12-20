/* The install folder, shortcuts, the Installed apps entry and the
 * uninstall's file selection (install.h). */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

#include "install.h"
#include "util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ paths */

char *inst_path_norm(const char *p) {
    char *r = xstrdup(p ? p : "");
    for (char *q = r; *q; q++)
        if (*q == '/') *q = '\\';
    size_t n = strlen(r);
    while (n > 1 && r[n - 1] == '\\' && !(n == 3 && r[1] == ':')) r[--n] = 0;
    if (n == 2 && r[1] == ':') {   /* "C:" means the drive root here */
        char *t = xprintf("%s\\", r);
        free(r);
        r = t;
    }
    return r;
}

static int eq_ci_n(const char *a, const char *b, int n) {
    wchar_t *wa, *wb;
    char *ta = xstrdup(a), *tb = xstrdup(b);
    if (n >= 0) {
        if ((int)strlen(ta) < n || (int)strlen(tb) < n) { free(ta); free(tb); return 0; }
        ta[n] = tb[n] = 0;
    }
    wa = u2w(ta);
    wb = u2w(tb);
    int r = CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
    free(wa);
    free(wb);
    free(ta);
    free(tb);
    return r;
}

int inst_path_eq(const char *a, const char *b) {
    if (!a || !b || !*a || !*b) return 0;
    char *x = inst_path_norm(a), *y = inst_path_norm(b);
    int r = eq_ci_n(x, y, -1);
    free(x);
    free(y);
    return r;
}

int inst_path_under(const char *p, const char *root) {
    if (!p || !root || !*p || !*root) return 0;
    char *x = inst_path_norm(p), *y = inst_path_norm(root);
    size_t ly = strlen(y);
    int r = 0;
    if (eq_ci_n(x, y, -1)) r = 1;
    else if (strlen(x) > ly && eq_ci_n(x, y, (int)ly))
        r = y[ly - 1] == '\\' || x[ly] == '\\';
    free(x);
    free(y);
    return r;
}

int inst_path_is_abs(const char *p) {
    if (!p) return 0;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && (p[2] == '\\' || p[2] == '/'))
        return 1;
    if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/') && p[2] && p[2] != '?' && p[2] != '.') return 1;
    return 0;
}

int inst_path_is_root(const char *p) {
    char *n = inst_path_norm(p);
    int r = 0;
    if (strlen(n) == 3 && n[1] == ':') r = 1;
    else if (n[0] == '\\' && n[1] == '\\') {
        /* \\server\share: two parts after the slashes */
        int parts = 0;
        const char *q = n + 2;
        while (*q) {
            parts++;
            while (*q && *q != '\\') q++;
            while (*q == '\\') q++;
        }
        r = parts <= 2;
    }
    free(n);
    return r;
}

/* a path Windows cannot create: <>"|?* or control characters (after the
 * drive), a name ending in a dot or a space, or a device name */
static int bad_name(const char *p) {
    const char *s = p + (p[1] == ':' ? 2 : 0);
    for (const char *q = s; *q; q++)
        if (strchr("<>\"|?*:", *q) || (unsigned char)*q < 32) return 1;
    const char *seg = s;
    for (const char *q = s;; q++) {
        if (*q == '\\' || *q == '/' || !*q) {
            size_t n = (size_t)(q - seg);
            if (n) {
                if (seg[n - 1] == '.' || seg[n - 1] == ' ') {
                    if (!(n == 1 && seg[0] == '.') && !(n == 2 && seg[0] == '.' && seg[1] == '.')) return 1;
                }
                static const char *dev[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
                                            "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4",
                                            "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
                char nm[8];
                size_t k = 0;
                while (k < n && k < 7 && seg[k] != '.') { nm[k] = seg[k]; k++; }
                nm[k] = 0;
                if (k < 7 || (k == n)) {
                    for (size_t d = 0; d < sizeof dev / sizeof dev[0]; d++)
                        if (!_stricmp(nm, dev[d])) return 1;
                }
                if (n == 2 && seg[0] == '.' && seg[1] == '.') return 1;   /* no ".." */
            }
            if (!*q) break;
            seg = q + 1;
        }
    }
    return 0;
}

const char *inst_refusal(const char *dir, const inst_env *e) {
    if (!dir || !*dir) return "Choose a folder to install " PRODUCT_NAME " in.";
    if (!inst_path_is_abs(dir)) return "Choose a full folder path, such as C:\\Games" "\\" PRODUCT_DIR ".";
    if (inst_path_is_root(dir)) return "Choose a folder, not a whole drive.";
    if (bad_name(dir)) return "Windows cannot use that folder name.";
    if (e->pkg_root && inst_path_eq(dir, e->pkg_root)) return NULL;   /* in place */
    if (e->windir && inst_path_under(dir, e->windir)) return "The Windows folder cannot hold games. Choose another folder.";
    for (int i = 0; i < 3; i++)
        if (e->pf[i] && *e->pf[i] && inst_path_under(dir, e->pf[i]))
            return "Program Files needs administrator rights, and " PRODUCT_NAME " keeps its saves and settings in its "
                   "own folder. Choose a folder of your own, such as the one suggested.";
    if (e->cache && *e->cache && (inst_path_under(dir, e->cache) || inst_path_under(e->cache, dir)))
        return "That folder is (or holds) " PRODUCT_NAME "'s build cache. Choose another folder.";
    if ((e->userprofile && inst_path_eq(dir, e->userprofile)) || (e->localappdata && inst_path_eq(dir, e->localappdata)))
        return "Choose a folder of its own for " PRODUCT_NAME " (for example add " "\\" PRODUCT_DIR ").";
    if (e->localappdata && *e->localappdata) {
        char *pr = path_join(e->localappdata, "Programs");
        int same = inst_path_eq(dir, pr);
        free(pr);
        if (same) return "Choose a folder of its own for " PRODUCT_NAME " (for example add " "\\" PRODUCT_DIR ").";
    }
    if (e->pkg_root && inst_path_under(dir, e->pkg_root))
        return "That folder is inside the downloaded " PRODUCT_NAME " folder. Choose another folder.";
    if (e->pkg_root && inst_path_under(e->pkg_root, dir))
        return "That folder holds the downloaded " PRODUCT_NAME " folder. Choose a folder of its own.";
    return NULL;
}

static char *env_dup(const wchar_t *name) {
    const wchar_t *v = _wgetenv(name);
    return v && *v ? w2u(v) : NULL;
}

void inst_env_from_process(inst_env *e, const char *cache, const char *pkg_root) {
    static char *s[8];
    static int have;
    if (!have) {
        s[0] = env_dup(L"SystemRoot");
        s[1] = env_dup(L"ProgramFiles");
        s[2] = env_dup(L"ProgramFiles(x86)");
        s[3] = env_dup(L"ProgramW6432");
        s[4] = env_dup(L"LOCALAPPDATA");
        s[5] = env_dup(L"USERPROFILE");
        if (!s[0]) s[0] = xstrdup("C:\\Windows");
        have = 1;
    }
    memset(e, 0, sizeof *e);
    e->windir = s[0];
    e->pf[0] = s[1];
    e->pf[1] = s[2];
    e->pf[2] = s[3];
    e->localappdata = s[4];
    e->userprofile = s[5];
    e->cache = cache;
    e->pkg_root = pkg_root;
}

char *inst_default_dir(const char *localappdata) {
    if (!localappdata || !*localappdata) return xstrdup("C:\\Games" "\\" PRODUCT_DIR);
    return xprintf("%s\\Programs\\" INST_APP_NAME, localappdata);
}

char *inst_pick_to_dir(const char *picked, const char *pkg_root) {
    char *n = inst_path_norm(picked);
    if (pkg_root && inst_path_eq(n, pkg_root)) return n;
    const char *last = strrchr(n, '\\');
    last = last ? last + 1 : n;
    if (!_stricmp(last, INST_APP_NAME)) return n;
    char *r = path_join(n, INST_APP_NAME);
    free(n);
    return r;
}

int inst_is_user_data(const char *rel) {
    char *n = inst_path_norm(rel);
    static const char *const keep[] = {"game\\" PRODUCT_INI, "game\\" PRODUCT_FIRST_INI, "game\\saves",
                                       "game\\bugreports"};
    int r = 0;
    for (size_t i = 0; i < sizeof keep / sizeof keep[0] && !r; i++) {
        size_t k = strlen(keep[i]);
        if (!_strnicmp(n, keep[i], k) && (n[k] == 0 || n[k] == '\\')) r = !(i <= 1 && n[k]);   /* the settings are files */
    }
    free(n);
    return r;
}

static const char *const k_pkg_names[] = {PRODUCT_STUB_EXE, "setup", "game", "update", "cache", "README.md",
                                          "CHANGELOG.md", "DISCLAIMER.md", "THIRD_PARTY_NOTICES.md", "LICENSE",
                                          "recomplauncher.json", INST_MANIFEST};

int inst_is_package_name(const char *name) {
    for (size_t i = 0; i < sizeof k_pkg_names / sizeof k_pkg_names[0]; i++)
        if (!_stricmp(name, k_pkg_names[i])) return 1;
    /* what an upgrade from the earlier names could not remove */
    return PRODUCT_OLD_DIR[0] && (!_stricmp(name, PRODUCT_OLD_STUB_EXE) || !_stricmp(name, PRODUCT_OLD_INSTALL_MANIFEST));
}

/* the names setup makes in an install folder (never copied from a package,
 * never listed in the manifest) */
static int setup_made(const char *n) {
    return !_stricmp(n, "game") || !_stricmp(n, "update") || !_stricmp(n, "cache") || !_stricmp(n, INST_MANIFEST);
}

/* a name a list may hold: one top-level entry (no path, no "." / "..") */
static int plain_name(const char *n) {
    return *n && !strchr(n, '\\') && !strchr(n, '/') && !strchr(n, ':') && strcmp(n, ".") && strcmp(n, "..");
}

static int names_has(const char *list, const char *name);

/* "name\n" lines of a text file (comments, blanks and paths dropped) */
static void names_read(const char *path, sbuf *b) {
    char *t = (char *)read_all(path, NULL);
    if (!t) return;
    for (char *p = t; *p;) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        size_t n = strlen(p);
        if (n && p[n - 1] == '\r') p[--n] = 0;
        if (n && p[0] != '#' && plain_name(p) && !names_has(b->s, p)) {
            sb_add(b, p);
            sb_add(b, "\n");
        }
        if (!e) break;
        p = e + 1;
    }
    free(t);
}

char *inst_release_names(const char *pkg_root) {
    sbuf b = {0};
    sb_add(&b, "");
    if (pkg_root) {
        char *lp = path_join(pkg_root, INST_PKG_LIST);
        names_read(lp, &b);
        free(lp);
    }
    for (size_t i = 0; i < sizeof k_pkg_names / sizeof k_pkg_names[0]; i++)
        if (!setup_made(k_pkg_names[i]) && !names_has(b.s, k_pkg_names[i])) {
            sb_add(&b, k_pkg_names[i]);
            sb_add(&b, "\n");
        }
    /* setup's own names are never the package's, whatever a list says */
    sbuf o = {0};
    sb_add(&o, "");
    for (char *p = b.s; *p;) {
        char *e = strchr(p, '\n');
        *e = 0;
        if (!setup_made(p)) {
            sb_add(&o, p);
            sb_add(&o, "\n");
        }
        p = e + 1;
    }
    sb_free(&b);
    return o.s;
}

int inst_is_release_name(const char *pkg_root, const char *name) {
    char *l = inst_release_names(pkg_root);
    int r = names_has(l, name);
    free(l);
    return r;
}

static void rv_sz(inst_regval *v, int *n, int cap, const char *name, char *s) {
    if (*n >= cap) { free(s); return; }
    v[*n].name = name;
    v[*n].dword = 0;
    v[*n].s = s;
    v[*n].d = 0;
    (*n)++;
}
static void rv_dw(inst_regval *v, int *n, int cap, const char *name, uint32_t d) {
    if (*n >= cap) return;
    v[*n].name = name;
    v[*n].dword = 1;
    v[*n].s = NULL;
    v[*n].d = d;
    (*n)++;
}

int inst_uninstall_values(const char *dir, const char *version, uint64_t size_bytes, const char *date,
                          inst_regval *out, int cap) {
    int n = 0;
    char *d = inst_path_norm(dir);
    rv_sz(out, &n, cap, "DisplayName", xstrdup(INST_APP_NAME));
    rv_sz(out, &n, cap, "DisplayVersion", xstrdup(version && *version ? version : "0"));
    rv_sz(out, &n, cap, "Publisher", xstrdup(INST_PUBLISHER));
    rv_sz(out, &n, cap, "InstallLocation", xstrdup(d));
    rv_sz(out, &n, cap, "DisplayIcon", xprintf("%s\\game\\" PRODUCT_GAME_EXE ",0", d));   /* the game's icon, from the disc */
    rv_sz(out, &n, cap, "UninstallString", xprintf("\"%s\\" PRODUCT_STUB_EXE "\" --uninstall", d));
    if (INST_URL[0]) rv_sz(out, &n, cap, "URLInfoAbout", xstrdup(INST_URL));   /* "": no public page */
    if (date && *date) rv_sz(out, &n, cap, "InstallDate", xstrdup(date));
    rv_dw(out, &n, cap, "NoModify", 1);
    rv_dw(out, &n, cap, "NoRepair", 1);
    uint64_t kb = (size_bytes + 1023) / 1024;
    rv_dw(out, &n, cap, "EstimatedSize", kb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)kb);
    free(d);
    return n;
}

void inst_regvals_free(inst_regval *v, int n) {
    for (int i = 0; i < n; i++) {
        free(v[i].s);
        v[i].s = NULL;
    }
}

/* ------------------------------------------------------------ the folder */

/* 1 when everything under dir\rel (a folder) is the player's own data that an
 * uninstall keeps (inst_is_user_data), or empty folders on the way to it */
static int only_user_data(const char *dir, const char *rel) {
    char *base = rel[0] ? path_join(dir, rel) : xstrdup(dir);
    char *pat = path_join(base, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    free(base);
    int ok = 1;
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char *nm = w2u(fd.cFileName);
        char *r = rel[0] ? path_join(rel, nm) : xstrdup(nm);
        if (inst_is_user_data(r)) ok = 1;
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok = only_user_data(dir, r);
        else ok = 0;
        free(r);
        free(nm);
    } while (ok && FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

/* dir\\name is there, or dir\\old (a product's earlier name for it, "" none) */
static int either_exists(const char *dir, const char *name, const char *old) {
    char *a = path_join(dir, name), *b = old[0] ? path_join(dir, old) : NULL;
    int r = path_exists(a) || (b && path_exists(b));
    free(a);
    free(b);
    return r;
}

int inst_dir_state(const char *dir) {
    wchar_t *w = u2w(dir);
    DWORD a = GetFileAttributesW(w);
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) return INST_DIR_EMPTY;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return INST_DIR_NOT_DIR;
    char *bj = path_join(dir, "game\\build.json");
    int exe = either_exists(dir, PRODUCT_STUB_EXE, PRODUCT_OLD_STUB_EXE), mf = either_exists(dir, INST_MANIFEST, PRODUCT_OLD_INSTALL_MANIFEST);
    int se = either_exists(dir, "setup\\" PRODUCT_SETUP_EXE, PRODUCT_OLD_DIR[0] ? "setup\\" PRODUCT_OLD_SETUP_EXE : "");
    int st = INST_DIR_EMPTY;
    /* the stub's name alone is not enough (code review D2-2 N5): Yuki no Hi's stub
     * and game exe share a name, and so did every earlier play-test folder.
     * The package's own layout must be there too: its setup beside the stub,
     * or the built game's record */
    if (exe && (se || path_exists(bj))) st = path_exists(bj) ? INST_DIR_BUILT : INST_DIR_OURS;
    /* the manifest is written before the copy's first file: a copy that
     * stopped early is still STILLBLEED's, and a retry may go there */
    else if (mf) st = INST_DIR_OURS;
    free(bj);
    if (st != INST_DIR_EMPTY) return st;
    char *pat = path_join(dir, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return INST_DIR_EMPTY;
    do {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
            st = INST_DIR_FOREIGN;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    /* what an uninstall that kept the saves leaves (game\illbleed.ini,
     * game\saves\, game\bugreports\): install there again and use them */
    if (st == INST_DIR_FOREIGN && only_user_data(dir, "")) st = INST_DIR_KEPT;
    return st;
}

static void logf_(inst_log_fn log, void *user, const char *fmt, ...) {
    if (!log) return;
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    log(user, s);
}

static int copy_tree(const char *from, const char *to, volatile long *cancel, inst_log_fn log, void *user) {
    if (mkdir_p(to)) {
        logf_(log, user, "error: cannot create %s", to);
        return -1;
    }
    char *pat = path_join(from, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int rc = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (cancel && *cancel) { rc = -2; break; }
        char *n = w2u(fd.cFileName), *a = path_join(from, n), *b = path_join(to, n);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rc = copy_tree(a, b, cancel, log, user);
        else if (copy_file_u(a, b)) {
            logf_(log, user, "error: cannot copy %s (error %lu)", n, (unsigned long)GetLastError());
            rc = -1;
        }
        free(n);
        free(a);
        free(b);
    } while (!rc && FindNextFileW(h, &fd));
    FindClose(h);
    return rc;
}

int inst_copy_package(const char *from_root, const char *to_root, volatile long *cancel, inst_log_fn log,
                      void *user) {
    if (mkdir_p(to_root)) {
        logf_(log, user, "error: cannot create the folder %s", to_root);
        return -1;
    }
    char *names = inst_release_names(from_root);
    char *pat = path_join(from_root, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        free(names);
        return -1;
    }
    int rc = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char *n = w2u(fd.cFileName);
        /* the release's own names only: a disc image or anything else kept
         * beside the downloaded STILLBLEED.exe is not copied */
        if (names_has(names, n)) {
            char *a = path_join(from_root, n), *b = path_join(to_root, n);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                rm_rf(b);   /* no files of an older version left inside (setup\) */
                rc = copy_tree(a, b, cancel, log, user);
            } else if (copy_file_u(a, b)) {
                logf_(log, user, "error: cannot copy %s (error %lu; is it open?)", n, (unsigned long)GetLastError());
                rc = -1;
            }
            if (!rc) logf_(log, user, "copied %s", n);
            free(a);
            free(b);
        }
        free(n);
        if (cancel && *cancel) rc = -2;
    } while (!rc && FindNextFileW(h, &fd));
    FindClose(h);
    free(names);
    return rc;
}

/* the manifest's names, one per line (sbuf of "name\n") */
static void manifest_read(const char *root, sbuf *b) {
    char *mp = path_join(root, INST_MANIFEST);
    names_read(mp, b);
    free(mp);
}

static int names_has(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; p && *p;) {
        const char *e = strchr(p, '\n');
        size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k == n && !_strnicmp(p, name, n)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int inst_write_manifest(const char *root, const char *names_from) {
    char *rel = inst_release_names(names_from), *rel_here = inst_release_names(root);
    sbuf b = {0};
    sb_add(&b, "");
    {   /* the names listed already, but only the release's own (an older
         * manifest may list a player's files: those are dropped) */
        sbuf old = {0};
        sb_add(&old, "");
        manifest_read(root, &old);
        for (char *p = old.s; *p;) {
            char *e = strchr(p, '\n');
            *e = 0;
            if (names_has(rel, p) || names_has(rel_here, p)) {
                sb_add(&b, p);
                sb_add(&b, "\n");
            }
            p = e + 1;
        }
        sb_free(&old);
    }
    /* the release's names that names_from holds (never anything else in it) */
    for (char *p = rel; *p;) {
        char *e = strchr(p, '\n');
        *e = 0;
        char *f = path_join(names_from, p);
        if (path_exists(f) && !names_has(b.s, p)) {
            sb_add(&b, p);
            sb_add(&b, "\n");
        }
        free(f);
        *e = '\n';
        p = e + 1;
    }
    free(rel);
    free(rel_here);
    sbuf o = {0};
    sb_add(&o, "# " PRODUCT_NAME ": the package's top-level files in this folder (the uninstall removes these)\n");
    sb_add(&o, b.s);
    char *mp = path_join(root, INST_MANIFEST);
    int r = write_atomic(mp, o.s, o.len);
    free(mp);
    sb_free(&b);
    sb_free(&o);
    return r;
}

void inst_manifest_add(const char *root, const char *name) {
    if (!inst_is_release_name(root, name)) return;
    char *mp = path_join(root, INST_MANIFEST);
    if (path_exists(mp)) {
        sbuf b = {0};
        sb_add(&b, "");
        manifest_read(root, &b);
        if (!names_has(b.s, name)) {
            FILE *f = ufopen(mp, "ab");
            if (f) {
                fprintf(f, "%s\n", name);
                fclose(f);
            }
        }
        sb_free(&b);
    }
    free(mp);
}

uint64_t inst_dir_size(const char *dir) {
    char *pat = path_join(dir, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    uint64_t n = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char *nm = w2u(fd.cFileName), *c = path_join(dir, nm);
            n += inst_dir_size(c);
            free(nm);
            free(c);
        } else {
            n += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

/* removes rel's subtree under root, keeping the player's files; 1 when
 * the folder itself is gone */
static void remove_sel(const char *root, const char *rel, int keep_user, inst_log_fn log, void *user,
                       inst_un_result *r) {
    char *full = path_join(root, rel);
    if (keep_user && inst_is_user_data(rel)) {
        r->kept++;
        free(full);
        return;
    }
    wchar_t *w = u2w(full);
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        free(w);
        free(full);
        return;
    }
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {   /* the link only */
        BOOL ok = (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(w) : DeleteFileW(w);
        if (ok) r->removed++;
        else { r->failed++; logf_(log, user, "could not remove %s", rel); }
    } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL);
        BOOL ok = DeleteFileW(w);
        for (int i = 0; !ok && i < 8; i++) {   /* a scanner holding it for a moment */
            Sleep(250);
            ok = DeleteFileW(w);
        }
        if (ok) r->removed++;
        else { r->failed++; logf_(log, user, "could not remove %s (error %lu; is it open?)", rel, (unsigned long)GetLastError()); }
    } else {
        char *pat = path_join(full, "*");
        wchar_t *wp = u2w(pat);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wp, &fd);
        free(wp);
        free(pat);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                char *n = w2u(fd.cFileName), *c = path_join(rel, n);
                remove_sel(root, c, keep_user, log, user, r);
                free(n);
                free(c);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (RemoveDirectoryW(w)) r->removed++;
        else if (GetLastError() != ERROR_DIR_NOT_EMPTY) { r->failed++; logf_(log, user, "could not remove the folder %s", rel); }
    }
    free(w);
    free(full);
}

int inst_remove_files(const char *root, int keep_user, inst_log_fn log, void *user, inst_un_result *r) {
    memset(r, 0, sizeof *r);
    sbuf names = {0};
    sb_add(&names, "");
    manifest_read(root, &names);
    char *rel = inst_release_names(root);
    char *pat = path_join(root, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    /* the names first (removing while listing is not reliable) */
    sbuf todo = {0};
    sb_add(&todo, "");
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            char *n = w2u(fd.cFileName);
            /* the fixed names, and a manifest's name only when it is also
             * one of the release's own (never a player's file a manifest of
             * an earlier version listed) */
            if (inst_is_package_name(n) || (names_has(names.s, n) && names_has(rel, n))) {
                sb_add(&todo, n);
                sb_add(&todo, "\n");
            } else {
                r->foreign++;
                logf_(log, user, "left %s (not " PRODUCT_NAME "'s)", n);
            }
            free(n);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    /* setup\ (its list of the release's names), STILLBLEED.exe and the
     * manifest last, and only when everything else went: a failed uninstall
     * can then run again (review 8 F-2) */
    int has_manifest = 0, has_exe = 0, has_setup = 0;
    for (char *p = todo.s; *p;) {
        char *e = strchr(p, '\n');
        *e = 0;
        if (!_stricmp(p, INST_MANIFEST)) has_manifest = 1;
        else if (!_stricmp(p, PRODUCT_STUB_EXE)) has_exe = 1;
        else if (!_stricmp(p, "setup")) has_setup = 1;
        else remove_sel(root, p, keep_user, log, user, r);
        p = e + 1;
    }
    if (has_setup && !r->failed) remove_sel(root, "setup", keep_user, log, user, r);
    if (has_exe && !r->failed) remove_sel(root, PRODUCT_STUB_EXE, 0, log, user, r);
    if (has_manifest && !r->failed) remove_sel(root, INST_MANIFEST, 0, log, user, r);
    if (r->failed && has_exe) logf_(log, user, "kept " PRODUCT_STUB_EXE ", so the uninstall can run again");
    sb_free(&todo);
    sb_free(&names);
    free(rel);
    wchar_t *w = u2w(root);
    r->root_removed = RemoveDirectoryW(w) != 0;
    free(w);
    return r->failed ? -1 : 0;
}

/* ------------------------------------------------------------ registry */

const char *inst_reg_key(void) {
    static char *k;
    if (!k) {
#ifdef SETUP_TEST_HOOKS
        /* test hook (tests/setup/test_install_flow.py): only in the test copy
         * of the stub, never in a release (ctest setup_no_test_hook) */
        const wchar_t *t = _wgetenv(L"STILLBLEED_TEST_UNINSTALL_KEY");
        k = t && *t ? w2u(t) : xstrdup(INST_UNINSTALL_KEY);
#else
        k = xstrdup(INST_UNINSTALL_KEY);
#endif
    }
    return k;
}

int inst_reg_write(const char *dir, const char *version, uint64_t size_bytes) {
    inst_regval v[INST_REGVALS_MAX];
    SYSTEMTIME st;
    GetLocalTime(&st);
    char date[16];
    snprintf(date, sizeof date, "%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    int n = inst_uninstall_values(dir, version, size_bytes, date, v, INST_REGVALS_MAX);
    wchar_t *wk = u2w(inst_reg_key());
    HKEY k;
    LONG e = RegCreateKeyExW(HKEY_CURRENT_USER, wk, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    free(wk);
    int opened = e == ERROR_SUCCESS;
    int rc = opened ? 0 : -1;
    for (int i = 0; i < n && !rc; i++) {
        wchar_t *wn = u2w(v[i].name);
        if (v[i].dword) {
            DWORD d = v[i].d;
            e = RegSetValueExW(k, wn, 0, REG_DWORD, (const BYTE *)&d, sizeof d);
        } else {
            wchar_t *ws = u2w(v[i].s);
            e = RegSetValueExW(k, wn, 0, REG_SZ, (const BYTE *)ws, (DWORD)((wcslen(ws) + 1) * sizeof(wchar_t)));
            free(ws);
        }
        free(wn);
        if (e != ERROR_SUCCESS) rc = -1;
    }
    /* no public page: an older install's placeholder link goes (Yuki no Hi up to
     * 0.6.0 wrote https://github.com/OWNER/Yuki no Hi) */
    if (opened && !rc && !INST_URL[0]) RegDeleteValueW(k, L"URLInfoAbout");
    if (opened) RegCloseKey(k);
    inst_regvals_free(v, n);
    return rc;
}

static char *reg_get_at(const char *key, const char *value) {
    wchar_t *wk = u2w(key), *wn = u2w(value);
    wchar_t buf[4096];
    DWORD cb = sizeof buf - sizeof(wchar_t), type = 0;
    LONG e = RegGetValueW(HKEY_CURRENT_USER, wk, wn, RRF_RT_REG_SZ, &type, buf, &cb);
    free(wk);
    free(wn);
    if (e != ERROR_SUCCESS) return NULL;
    buf[4095] = 0;
    return buf[0] ? w2u(buf) : NULL;
}

char *inst_reg_get(const char *value) { return reg_get_at(inst_reg_key(), value); }

/* the key of the product's earlier name, or NULL */
static const char *old_reg_key(void) {
    static char *k;
#ifdef SETUP_TEST_HOOKS
    /* the test copy of the stub: never the real old entry once a test key is
     * given (inst_reg_key) */
    const wchar_t *t = _wgetenv(L"STILLBLEED_TEST_OLD_UNINSTALL_KEY"), *n = _wgetenv(L"STILLBLEED_TEST_UNINSTALL_KEY");
    if (!PRODUCT_OLD_DIR[0]) return NULL;
    if ((t && *t) || (n && *n)) {
        if (!k && t && *t) k = w2u(t);
        return k;
    }
#endif
    if (!PRODUCT_OLD_DIR[0]) return NULL;
    if (!k) k = xstrdup("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" PRODUCT_OLD_DIR);
    return k;
}

char *inst_old_reg_get(const char *value) { return old_reg_key() ? reg_get_at(old_reg_key(), value) : NULL; }

int inst_reg_points_to(const char *dir) {
    char *loc = inst_reg_get("InstallLocation");
    int r = loc && inst_path_eq(loc, dir);
    free(loc);
    return r;
}

int inst_reg_refresh(const char *dir, const char *version) {
    if (!inst_reg_points_to(dir)) return 0;
    wchar_t *wk = u2w(inst_reg_key());
    HKEY k;
    LONG e = RegOpenKeyExW(HKEY_CURRENT_USER, wk, 0, KEY_SET_VALUE, &k);
    free(wk);
    if (e != ERROR_SUCCESS) return -1;
    if (version && *version) {
        wchar_t *wv = u2w(version);
        RegSetValueExW(k, L"DisplayVersion", 0, REG_SZ, (const BYTE *)wv, (DWORD)((wcslen(wv) + 1) * sizeof(wchar_t)));
        free(wv);
    }
    uint64_t kb = (inst_dir_size(dir) + 1023) / 1024;
    DWORD d = kb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (DWORD)kb;
    RegSetValueExW(k, L"EstimatedSize", 0, REG_DWORD, (const BYTE *)&d, sizeof d);
    RegCloseKey(k);
    return 1;
}

int inst_reg_delete_if(const char *dir) {
    if (!inst_reg_points_to(dir)) return 0;
    wchar_t *wk = u2w(inst_reg_key());
    LONG e = RegDeleteTreeW(HKEY_CURRENT_USER, wk);
    free(wk);
    return e == ERROR_SUCCESS ? 1 : -1;
}

/* ------------------------------------------------------------ shortcuts */

/* the GUIDs, here rather than from uuid.lib / libuuid.a (both toolchains link the same) */
static const GUID k_clsid_shelllink = {0x00021401, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID k_iid_shelllinkw = {0x000214F9, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID k_iid_persistfile = {0x0000010b, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID k_folder_programs = {0xA77F5D77, 0x2E2B, 0x44C3, {0xA6, 0xA2, 0xAB, 0xA6, 0x01, 0x05, 0x4A, 0x51}};
static const GUID k_folder_desktop = {0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}};

static char *known_folder(const GUID *id) {
    PWSTR p = NULL;
    char *r = NULL;
    if (SHGetKnownFolderPath(id, 0, NULL, &p) == S_OK && p) r = w2u(p);
    if (p) CoTaskMemFree(p);
    return r;
}

int inst_shortcut_dirs(char **programs, char **desktop) {
#ifdef SETUP_TEST_HOOKS
    /* test hook (tests/setup/test_install_flow.py), as inst_reg_key's */
    const wchar_t *t = _wgetenv(L"STILLBLEED_TEST_SHORTCUTS");
#else
    const wchar_t *t = NULL;
#endif
    if (t && *t) {
        char *b = w2u(t);
        *programs = path_join(b, "Programs");
        *desktop = path_join(b, "Desktop");
        free(b);
    } else {
        *programs = known_folder(&k_folder_programs);
        *desktop = known_folder(&k_folder_desktop);
    }
    return *programs && *desktop ? 0 : -1;
}

int inst_shortcut_create(const char *lnk, const char *target, const char *workdir, const char *desc) {
    HRESULT ci = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    int rc = -1;
    if (SUCCEEDED(CoCreateInstance(&k_clsid_shelllink, NULL, CLSCTX_INPROC_SERVER, &k_iid_shelllinkw, (void **)&sl))) {
        wchar_t *wt = u2w(target), *wd = u2w(workdir), *wdesc = u2w(desc), *wl = u2w(lnk);
        IShellLinkW_SetPath(sl, wt);
        IShellLinkW_SetWorkingDirectory(sl, wd);
        /* the icon is the built game's (illbleed.exe carries the icon setup made
         * from the player's own disc); the launcher's own icon if it is missing */
        {
            char *gexe = path_join(workdir, "game\\" PRODUCT_GAME_EXE);
            wchar_t *wi = u2w(file_size_u(gexe) > 0 ? gexe : target);
            IShellLinkW_SetIconLocation(sl, wi, 0);
            free(wi);
            free(gexe);
        }
        IShellLinkW_SetDescription(sl, wdesc);
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &k_iid_persistfile, (void **)&pf))) {
            if (SUCCEEDED(IPersistFile_Save(pf, wl, TRUE))) rc = 0;
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
        free(wt);
        free(wd);
        free(wdesc);
        free(wl);
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return rc;
}

char *inst_shortcut_target(const char *lnk) {
    HRESULT ci = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    char *r = NULL;
    if (SUCCEEDED(CoCreateInstance(&k_clsid_shelllink, NULL, CLSCTX_INPROC_SERVER, &k_iid_shelllinkw, (void **)&sl))) {
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &k_iid_persistfile, (void **)&pf))) {
            wchar_t *wl = u2w(lnk);
            if (SUCCEEDED(IPersistFile_Load(pf, wl, STGM_READ))) {
                wchar_t buf[MAX_PATH * 4];
                if (SUCCEEDED(IShellLinkW_GetPath(sl, buf, MAX_PATH * 4, NULL, SLGP_RAWPATH)) && buf[0]) r = w2u(buf);
            }
            free(wl);
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return r;
}

int inst_shortcuts_make(const char *dir, int start_menu, int desktop, inst_log_fn log, void *user) {
    char *pr = NULL, *dk = NULL;
    int rc = 0;
    if (!start_menu && !desktop) return 0;
    if (inst_shortcut_dirs(&pr, &dk)) {
        logf_(log, user, "warning: the Start menu or desktop folder was not found; no shortcuts");
        free(pr);
        free(dk);
        return -1;
    }
    char *target = path_join(dir, PRODUCT_STUB_EXE);
    const char *where[2] = {start_menu ? pr : NULL, desktop ? dk : NULL};
    for (int i = 0; i < 2; i++) {
        if (!where[i]) continue;
        mkdir_p(where[i]);
        char *l = path_join(where[i], PRODUCT_NAME ".lnk");
        if (inst_shortcut_create(l, target, dir, "Play " PRODUCT_NAME)) {
            logf_(log, user, "warning: could not create the shortcut %s", l);
            rc = -1;
        } else {
            logf_(log, user, "shortcut: %s", l);
        }
        free(l);
    }
    free(target);
    free(pr);
    free(dk);
    return rc;
}

int inst_shortcuts_remove(const char *dir, inst_log_fn log, void *user) {
    char *pr = NULL, *dk = NULL;
    int n = 0;
    if (inst_shortcut_dirs(&pr, &dk) == 0) {
        const char *where[2] = {pr, dk};
        for (int i = 0; i < 2; i++) {
            char *l = path_join(where[i], PRODUCT_NAME ".lnk");
            if (path_exists(l)) {
                char *t = inst_shortcut_target(l);
                if (t && inst_path_under(t, dir)) {
                    wchar_t *wl = u2w(l);
                    if (DeleteFileW(wl)) {
                        n++;
                        logf_(log, user, "removed the shortcut %s", l);
                    } else {
                        logf_(log, user, "could not remove the shortcut %s", l);
                    }
                    free(wl);
                } else {
                    logf_(log, user, "left the shortcut %s (it starts another copy)", l);
                }
                free(t);
            }
            free(l);
        }
    }
    free(pr);
    free(dk);
    return n;
}

/* ------------------------------------------------------------ the earlier names */

int inst_old_present(const char *dir) {
    if (!PRODUCT_OLD_DIR[0]) return 0;
    return either_exists(dir, PRODUCT_OLD_STUB_EXE, PRODUCT_OLD_INSTALL_MANIFEST) ||
           either_exists(dir, "setup\\" PRODUCT_OLD_SETUP_EXE, "game\\" PRODUCT_OLD_GAME_EXE);
}

/* dir\rel goes, once dir\repl (its replacement, NULL: none needed) is there */
static void old_file_gone(const char *dir, const char *rel, const char *repl, inst_log_fn log, void *user) {
    char *f = path_join(dir, rel), *r = repl ? path_join(dir, repl) : NULL;
    if (path_exists(f) && (!r || path_exists(r))) {
        wchar_t *w = u2w(f);
        BOOL ok = DeleteFileW(w);
        for (int i = 0; !ok && i < 8; i++) {
            Sleep(250);
            ok = DeleteFileW(w);
        }
        logf_(log, user, ok ? "removed %s (its new name is in place)" : "could not remove %s", rel);
        free(w);
    }
    free(f);
    free(r);
}

char *inst_old_adopt(const char *dir, const char *version, inst_log_fn log, void *user) {
    char *d = inst_path_norm(dir);
    if (!PRODUCT_OLD_DIR[0]) return d;
    char *loc = inst_old_reg_get("InstallLocation");
    int reg = loc && inst_path_eq(loc, d);
    free(loc);
    if (!reg && !inst_old_present(d)) return d;
    /* the old program files; the list names what is there now */
    if (either_exists(d, INST_MANIFEST, PRODUCT_OLD_INSTALL_MANIFEST)) inst_write_manifest(d, d);
    old_file_gone(d, PRODUCT_OLD_STUB_EXE, PRODUCT_STUB_EXE, log, user);
    old_file_gone(d, "setup\\" PRODUCT_OLD_SETUP_EXE, "setup\\" PRODUCT_SETUP_EXE, log, user);
    old_file_gone(d, "game\\" PRODUCT_OLD_GAME_EXE, "game\\" PRODUCT_GAME_EXE, log, user);
    old_file_gone(d, PRODUCT_OLD_INSTALL_MANIFEST, INST_MANIFEST, log, user);
    if (strcmp(PRODUCT_PIPELINES, PRODUCT_FIRST_PIPELINES))
        old_file_gone(d, "game\\" PRODUCT_FIRST_PIPELINES, "game\\" PRODUCT_PIPELINES, log, user);   /* a cache */
    /* the old shortcuts that start this copy (looked at before the folder moves) */
    char *where[2] = {NULL, NULL}, *oldl[2] = {NULL, NULL};
    if (inst_shortcut_dirs(&where[0], &where[1]) == 0)
        for (int i = 0; i < 2; i++) {
            char *l = path_join(where[i], PRODUCT_OLD_NAME ".lnk");
            char *t = path_exists(l) ? inst_shortcut_target(l) : NULL;
            if (t && inst_path_under(t, d)) oldl[i] = l;
            else free(l);
            free(t);
        }
    /* the folder's name */
    char *last = strrchr(d, '\\');
    if (last && !_stricmp(last + 1, PRODUCT_OLD_DIR)) {
        wchar_t self[4096];
        DWORD sn = GetModuleFileNameW(NULL, self, 4096);
        char *me = sn && sn < 4096 ? w2u(self) : NULL;
        char *nd = xprintf("%.*s\\" PRODUCT_DIR, (int)(last - d), d);
        if (me && !inst_path_under(me, d) && !path_exists(nd)) {
            wchar_t *wa = u2w(d), *wb = u2w(nd);
            BOOL ok = MoveFileExW(wa, wb, 0);
            for (int i = 0; !ok && i < 12; i++) {   /* a scanner, or a process that is closing */
                Sleep(250);
                ok = MoveFileExW(wa, wb, 0);
            }
            free(wa);
            free(wb);
            if (ok) {
                logf_(log, user, "the install folder is now %s", nd);
                free(d);
                d = nd;
                nd = NULL;
            } else {
                logf_(log, user, "the install folder keeps its name (%s; it is in use)", d);
            }
        }
        free(nd);
        free(me);
    }
    if (reg) {
        if (inst_reg_write(d, version, inst_dir_size(d)) == 0) {
            wchar_t *wk = u2w(old_reg_key());
            if (RegDeleteTreeW(HKEY_CURRENT_USER, wk) == ERROR_SUCCESS)
                logf_(log, user, "Installed apps: " PRODUCT_NAME " in place of " PRODUCT_OLD_NAME);
            free(wk);
        } else {
            logf_(log, user, "warning: " PRODUCT_NAME " could not be added to Installed apps (" PRODUCT_OLD_NAME " stays there)");
        }
    }
    for (int i = 0; i < 2; i++) {
        if (oldl[i] && inst_shortcuts_make(d, i == 0, i == 1, log, user) == 0) {
            wchar_t *wl = u2w(oldl[i]);
            if (DeleteFileW(wl)) logf_(log, user, "removed the shortcut %s", oldl[i]);
            free(wl);
        }
        free(oldl[i]);
        free(where[i]);
    }
    return d;
}
