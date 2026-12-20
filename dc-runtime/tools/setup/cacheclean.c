/* Clearing the installer's build cache: see cacheclean.h. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "cacheclean.h"
#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* what setup writes into <cache>\work (setup.c: verify_files, translate,
 * run_logged, compile_and_link, boot_check; the game writes its Vulkan
 * pipeline cache beside the exe during the boot check) */
static const char *const CC_WORK_FILES[] = {
    "1ST_READ.BIN", "MANATEE.DRV", "1ST_READ.BIN.part", "MANATEE.DRV.part", "gen.stamp", "gen.stamp.tmp",
    "link.rsp", PRODUCT_GAME_EXE, PRODUCT_PIPELINES, PRODUCT_PIPELINES ".tmp", PRODUCT_PIPELINES ".probe",
    PRODUCT_FIRST_PIPELINES, PRODUCT_FIRST_PIPELINES ".tmp", "illbleed_pipelines.probe",
    PRODUCT_OLD_GAME_EXE,   /* "": none */
    "child-output.tmp", NULL};
static const char *const CC_WORK_DIRS[] = {"gen", "gen.new", "arm7x", "rt", "bootcheck", "icon", NULL};
#define CC_MARK ".stillbleed-toolchain"
#define CC_WORK_MARK ".stillbleed-work"   /* in <cache>\work when setup created it (review 4 A-7) */

int cc_work_prepare(const char *cache) {
    char *w = path_join(cache, "work");
    int existed = path_exists(w);
    int r = mkdir_p(w);
    if (!r) {
        char *m = path_join(w, CC_WORK_MARK);
        char *stamp = path_join(w, "gen.stamp"), *boot = path_join(w, "1ST_READ.BIN"),
             *drv = path_join(w, "MANATEE.DRV");
        /* a work\ that existed before: setup's own only if a setup before
         * the marker left its build inputs or translation stamp there */
        int legacy = path_exists(stamp) || (path_exists(boot) && path_exists(drv));
        if (!path_exists(m) && (!existed || legacy)) {
            static const char text[] = PRODUCT_NAME " setup created this folder: clearing the cache removes setup's own "
                                       "entries here, by name.\r\n";
            if (write_atomic(m, text, sizeof text - 1)) r = -1;
        }
        free(m);
        free(stamp);
        free(boot);
        free(drv);
    }
    free(w);
    return r;
}

/* ------------------------------------------------------------ paths */

/* full path, no trailing separator (except a drive root's), or NULL */
static wchar_t *norm_w(const wchar_t *w) {
    if (!w || !*w) return NULL;
    wchar_t *buf = (wchar_t *)malloc(sizeof(wchar_t) * 32768);
    if (!buf) abort();
    DWORD n = GetFullPathNameW(w, 32768, buf, NULL);
    if (!n || n >= 32768) { free(buf); return NULL; }
    /* \\?\C:\x -> C:\x, \\?\UNC\s\x -> \\s\x */
    if (!wcsncmp(buf, L"\\\\?\\UNC\\", 8)) memmove(buf + 2, buf + 8, (wcslen(buf + 8) + 1) * sizeof(wchar_t));
    else if (!wcsncmp(buf, L"\\\\?\\", 4)) memmove(buf, buf + 4, (wcslen(buf + 4) + 1) * sizeof(wchar_t));
    size_t len = wcslen(buf);
    while (len > 3 && (buf[len - 1] == L'\\' || buf[len - 1] == L'/')) buf[--len] = 0;
    for (wchar_t *q = buf; *q; q++)
        if (*q == L'/') *q = L'\\';
    return buf;
}

static wchar_t *norm_u(const char *p) {
    if (!p || !*p) return NULL;
    wchar_t *w = u2w(p);
    wchar_t *r = norm_w(w);
    free(w);
    return r;
}

/* the final path behind junctions and links, normalised; NULL if it cannot be opened */
static wchar_t *final_w(const wchar_t *w) {
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    wchar_t *buf = (wchar_t *)malloc(sizeof(wchar_t) * 32768);
    if (!buf) abort();
    DWORD n = GetFinalPathNameByHandleW(h, buf, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    wchar_t *r = (n && n < 32768) ? norm_w(buf) : NULL;
    free(buf);
    return r;
}

static int is_full(const wchar_t *w) {
    return (iswalpha(w[0]) && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/')) || (w[0] == L'\\' && w[1] == L'\\');
}

/* C:\, C: or \\server\share */
static int is_root(const wchar_t *w) {
    if (iswalpha(w[0]) && w[1] == L':' && (!w[2] || (w[2] == L'\\' && !w[3]))) return 1;
    if (w[0] == L'\\' && w[1] == L'\\') {
        int parts = 0;
        const wchar_t *q = w + 2;
        while (*q) {
            while (*q == L'\\') q++;
            if (!*q) break;
            parts++;
            while (*q && *q != L'\\') q++;
        }
        return parts <= 2;
    }
    return 0;
}

/* a == b, or a is a folder above b */
static int same_or_above(const wchar_t *a, const wchar_t *b) {
    size_t la = wcslen(a);
    if (_wcsnicmp(a, b, la)) return 0;
    if (!b[la]) return 1;
    return b[la] == L'\\' || (la && a[la - 1] == L'\\');
}

static const char *refusal_w(const wchar_t *c, const wchar_t *const *prot, int n) {
    if (!is_full(c)) return "it is not a full path";
    if (is_root(c)) return "it is a drive or network share root";
    for (int i = 0; i < n; i++)
        if (prot[i] && *prot[i] && same_or_above(c, prot[i]))
            return "it is (or contains) the user profile, LOCALAPPDATA, a system folder or the game folder";
    return NULL;
}

const char *cc_refusal(const char *cache, const char *const *protect, int n) {
    if (!cache || !*cache) return "no cache folder is set";
    for (const char *q = cache; *q; q++)
        if (*q != ' ' && *q != '\t') goto nonblank;
    return "no cache folder is set";
nonblank:;
    {
        wchar_t *raw = u2w(cache);
        int full = is_full(raw);
        free(raw);
        if (!full) return "it is not a full path";
    }
    wchar_t *c = norm_u(cache);
    if (!c) return "the path cannot be resolved";
    /* every protected folder as given and behind its links */
    wchar_t **pw = (wchar_t **)calloc((size_t)(2 * n + 1), sizeof(wchar_t *));
    int k = 0;
    for (int i = 0; i < n; i++) {
        wchar_t *p = norm_u(protect[i]);
        if (!p) continue;
        pw[k++] = p;
        wchar_t *f = final_w(p);
        if (f) pw[k++] = f;
    }
    const char *why = refusal_w(c, (const wchar_t *const *)pw, k);
    if (!why) {
        wchar_t *f = final_w(c);
        if (f) why = refusal_w(f, (const wchar_t *const *)pw, k);
        free(f);
    }
    for (int i = 0; i < k; i++) free(pw[i]);
    free(pw);
    free(c);
    return why;
}

static char *env_u8(const char *name) {
    wchar_t *wn = u2w(name);
    const wchar_t *v = _wgetenv(wn);
    free(wn);
    return v && *v ? w2u(v) : NULL;
}

const char *cc_refusal_env(const char *cache, const char *const *extra, int n) {
    static const char *const vars[] = {"USERPROFILE", "LOCALAPPDATA", "APPDATA", "SystemRoot", "ProgramFiles",
                                       "ProgramFiles(x86)", "ProgramData", "PUBLIC", NULL};
    const char *prot[32];
    char *own[16];
    int k = 0, o = 0;
    for (int i = 0; vars[i]; i++) {
        char *v = env_u8(vars[i]);
        if (v) { own[o++] = v; prot[k++] = v; }
    }
    for (int i = 0; i < n && k < 32; i++) prot[k++] = extra[i];
    const char *r = cc_refusal(cache, prot, k);
    for (int i = 0; i < o; i++) free(own[i]);
    return r;
}

int cc_root_is_ours(const char *cache, const char *localappdata, const char *launcher_data, int launcher) {
    if (launcher || !cache || !localappdata || !*localappdata) return 0;
    wchar_t *c = norm_u(cache);
    if (!c) return 0;
    int ours = 0;
    if (launcher_data && *launcher_data) {
        wchar_t *l = norm_u(launcher_data);
        int same = l && !_wcsicmp(l, c);
        free(l);
        if (same) { free(c); return 0; }
    }
    char *def = xprintf("%s" "\\" PRODUCT_DIR, localappdata);
    wchar_t *d = norm_u(def);
    ours = d && !_wcsicmp(d, c);
    free(d);
    free(def);
    free(c);
    return ours;
}

/* ------------------------------------------------------------ names */

int cc_is_obj_name(const char *nm) {
    for (int i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)nm[i])) return 0;
    const char *p = nm + 64;
    if (strncmp(p, ".o", 2)) return 0;
    p += 2;
    if (!*p) return 1;
    if (*p++ != '.' || !isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) p++;
    return !strcmp(p, ".tmp");
}

static int in_list(const char *nm, const char *const *list) {
    for (int i = 0; list[i]; i++)
        if (!_stricmp(nm, list[i])) return 1;
    return 0;
}

/* compile-<N>.log (the compiler's raw output) or illbleed.exe.tmp* (the linker's temporary output) */
static int is_work_pattern(const char *nm) {
    if (!_strnicmp(nm, "compile-", 8)) {
        const char *p = nm + 8;
        if (!isdigit((unsigned char)*p)) return 0;
        while (isdigit((unsigned char)*p)) p++;
        return !_stricmp(p, ".log");
    }
    return !_strnicmp(nm, PRODUCT_GAME_EXE ".tmp", sizeof PRODUCT_GAME_EXE ".tmp" - 1);
}

void cc_format_size(int64_t b, char *out, int cap) {
    if (b >= 1000000000) snprintf(out, (size_t)cap, "%.2f GB", (double)b / 1e9);
    else if (b >= 10000000) snprintf(out, (size_t)cap, "%.0f MB", (double)b / 1e6);
    else snprintf(out, (size_t)cap, "%.1f MB", (double)b / 1e6);
}

/* ------------------------------------------------------------ walking, deleting */

typedef struct {
    cc_log_fn log;
    void *user;
    cc_result *r;
    int dry;         /* size only */
    int reported;    /* failures logged (capped) */
} walk;

static void say(walk *w, const char *line) {
    if (w->log) w->log(w->user, line);
}

static DWORD attrs_of(const wchar_t *p) { return GetFileAttributesW(p); }

static int retry_err(void) {
    DWORD e = GetLastError();
    return e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED || e == ERROR_LOCK_VIOLATION ||
           e == ERROR_DIR_NOT_EMPTY;
}

static void fail_line(walk *w, const wchar_t *p, const char *what) {
    w->r->failed++;
    if (w->reported++ < 20) {
        char *u = w2u(p);
        char *l = xprintf("could not remove %s (%s, error %lu)", u, what, (unsigned long)GetLastError());
        say(w, l);
        free(l);
        free(u);
    }
}

/* removes p (attributes a, size sz for a file) without following reparse points */
static void del_any(walk *w, const wchar_t *p, DWORD a, int64_t sz) {
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        /* a junction or link: only the link goes */
        if (w->dry) return;
        BOOL ok = FALSE;
        for (int i = 0; i < 4 && !ok; i++) {
            ok = (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(p) : DeleteFileW(p);
            if (!ok && !retry_err()) break;
            if (!ok) Sleep(150);
        }
        if (ok) w->r->removed++;
        else fail_line(w, p, "a link");
        return;
    }
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        size_t lp = wcslen(p);
        wchar_t *pat = (wchar_t *)malloc(sizeof(wchar_t) * (lp + 3));
        if (!pat) abort();
        memcpy(pat, p, sizeof(wchar_t) * lp);
        wcscpy(pat + lp, L"\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
        free(pat);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                size_t lc = wcslen(fd.cFileName);
                wchar_t *c = (wchar_t *)malloc(sizeof(wchar_t) * (lp + lc + 2));
                if (!c) abort();
                memcpy(c, p, sizeof(wchar_t) * lp);
                c[lp] = L'\\';
                memcpy(c + lp + 1, fd.cFileName, sizeof(wchar_t) * (lc + 1));
                del_any(w, c, fd.dwFileAttributes, ((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
                free(c);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (w->dry) return;
        BOOL ok = FALSE;
        for (int i = 0; i < 6 && !ok; i++) {   /* files deleted while open elsewhere vanish a moment later */
            ok = RemoveDirectoryW(p);
            if (!ok && !retry_err()) break;
            if (!ok) Sleep(200);
        }
        if (ok) w->r->removed++;
        else fail_line(w, p, "a folder");
        return;
    }
    if (w->dry) { w->r->bytes_freed += sz; return; }
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
    BOOL ok = FALSE;
    for (int i = 0; i < 4 && !ok; i++) {
        ok = DeleteFileW(p);
        if (!ok && !retry_err()) break;
        if (!ok) Sleep(250);
    }
    if (ok) {
        w->r->removed++;
        w->r->bytes_freed += sz;
    } else {
        w->r->bytes_left += sz;
        fail_line(w, p, "in use or read-only");
    }
}

/* one entry of setup's, by name under dir; logged with its size */
static void del_named(walk *w, const char *dir, const char *rel_shown, const wchar_t *name, DWORD a, int64_t sz) {
    wchar_t *wd = u2w(dir);
    size_t ld = wcslen(wd), ln = wcslen(name);
    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (ld + ln + 2));
    if (!p) abort();
    memcpy(p, wd, sizeof(wchar_t) * ld);
    p[ld] = L'\\';
    memcpy(p + ld + 1, name, sizeof(wchar_t) * (ln + 1));
    int64_t before = w->r->bytes_freed;
    int fb = w->r->failed;
    del_any(w, p, a, sz);
    if (!w->dry) {
        char *nu = w2u(name), sz_s[32];
        cc_format_size(w->r->bytes_freed - before, sz_s, sizeof sz_s);
        char *l = xprintf("removed %s\\%s%s (%s)%s", rel_shown, nu,
                          (a & FILE_ATTRIBUTE_REPARSE_POINT) ? " (a link: only the link)" :
                          (a & FILE_ATTRIBUTE_DIRECTORY) ? "\\" : "",
                          sz_s, w->r->failed > fb ? " - partly" : "");
        say(w, l);
        free(l);
        free(nu);
    }
    free(p);
    free(wd);
}

static void foreign(walk *w, const char *rel_shown, const wchar_t *name, DWORD a, int64_t sz) {
    w->r->foreign++;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) w->r->bytes_left += sz;
    if (w->dry) return;
    char *nu = w2u(name);
    char *l = xprintf("left %s\\%s in place (not created by setup)", rel_shown, nu);
    say(w, l);
    free(l);
    free(nu);
}

/* 1 when <dir>\<name> is a real folder holding setup's toolchain marker */
static int has_marker(const char *dir, const wchar_t *name, DWORD a) {
    if ((a & FILE_ATTRIBUTE_REPARSE_POINT) || !(a & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    char *nu = w2u(name);
    char *m = xprintf("%s\\%s\\" CC_MARK, dir, nu);
    int ok = path_exists(m);
    free(m);
    free(nu);
    return ok;
}

enum { K_TOOLCHAIN, K_WORK, K_OBJ };

static int ours(int kind, const char *dir, const wchar_t *wname, DWORD a, const char *tc) {
    char *nm = w2u(wname);
    int r = 0;
    int isdir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (kind == K_OBJ) {
        r = !isdir && cc_is_obj_name(nm);
    } else if (kind == K_WORK) {
        r = isdir ? in_list(nm, CC_WORK_DIRS) : (in_list(nm, CC_WORK_FILES) || is_work_pattern(nm));
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) r = in_list(nm, CC_WORK_DIRS) || in_list(nm, CC_WORK_FILES);
    } else {
        char *t1 = xprintf("%s.tmp", tc), *z = xprintf("%s.zip", tc), *zp = xprintf("%s.zip.part", tc);
        if (isdir) r = !_stricmp(nm, tc) || !_stricmp(nm, t1) || has_marker(dir, wname, a);
        else r = !_stricmp(nm, z) || !_stricmp(nm, zp);
        free(t1);
        free(z);
        free(zp);
    }
    free(nm);
    return r;
}

static void clear_folder(walk *w, const char *cache, const char *sub, int kind, const char *tc) {
    char *dir = path_join(cache, sub);
    wchar_t *wd = u2w(dir);
    DWORD a = attrs_of(wd);
    if (a == INVALID_FILE_ATTRIBUTES) goto out;
    if ((a & FILE_ATTRIBUTE_REPARSE_POINT) || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        /* <cache>\work as a junction (or a file): never look behind it */
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
            wchar_t *nm = u2w(sub);
            del_named(w, cache, ".", nm, a, 0);
            free(nm);
        } else {
            wchar_t *nm = u2w(sub);
            foreign(w, ".", nm, a, file_size_u(dir));
            free(nm);
        }
        goto out;
    }
    if (kind == K_WORK) {
        /* review 4 A-7: work\ is a generic name; only one setup created
         * (its marker) is cleared, anything else is left whole */
        char *m = path_join(dir, CC_WORK_MARK);
        wchar_t *wm = u2w(m);
        DWORD ma = attrs_of(wm);
        int marked = ma != INVALID_FILE_ATTRIBUTES && !(ma & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
        free(wm);
        free(m);
        if (!marked) {
            w->r->foreign++;
            if (!w->dry) say(w, "left work\\ in place (setup did not create it: no " CC_WORK_MARK " in it)");
            goto out;
        }
    }
    {
        char *pat = path_join(dir, "*");
        wchar_t *wp = u2w(pat);
        free(pat);
        /* names first: deleting while enumerating is not reliable */
        typedef struct { wchar_t *name; DWORD a; int64_t sz; } ent;
        ent *v = NULL;
        int n = 0, cap = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(wp, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
        free(wp);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                if (n == cap) { cap = cap ? cap * 2 : 64; v = (ent *)realloc(v, sizeof(ent) * (size_t)cap); }
                v[n].name = _wcsdup(fd.cFileName);
                v[n].a = fd.dwFileAttributes;
                v[n].sz = ((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                n++;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        int64_t before = w->r->bytes_freed;
        int nobj = 0, fail0 = w->r->failed, foreign0 = w->r->foreign;
        for (int i = 0; i < n; i++) {
            if (kind == K_WORK && !_wcsicmp(v[i].name, L"" CC_WORK_MARK) && !(v[i].a & FILE_ATTRIBUTE_DIRECTORY)) {
                free(v[i].name);   /* the marker goes last (below) */
                continue;
            }
            if (ours(kind, dir, v[i].name, v[i].a, tc)) {
                if (kind == K_OBJ) {   /* hundreds of objects: one line for all of them */
                    size_t ld = wcslen(wd), ln = wcslen(v[i].name);
                    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (ld + ln + 2));
                    if (!p) abort();
                    memcpy(p, wd, sizeof(wchar_t) * ld);
                    p[ld] = L'\\';
                    memcpy(p + ld + 1, v[i].name, sizeof(wchar_t) * (ln + 1));
                    del_any(w, p, v[i].a, v[i].sz);
                    free(p);
                    nobj++;
                } else {
                    del_named(w, dir, sub, v[i].name, v[i].a, v[i].sz);
                }
            } else {
                foreign(w, sub, v[i].name, v[i].a, v[i].sz);
            }
            free(v[i].name);
        }
        free(v);
        if (kind == K_OBJ && nobj && !w->dry) {
            char s[32];
            cc_format_size(w->r->bytes_freed - before, s, sizeof s);
            char *l = xprintf("removed %d object file(s) from obj\\ (%s)", nobj, s);
            say(w, l);
            free(l);
        }
        if (kind == K_WORK && !w->dry && w->r->failed == fail0 && w->r->foreign == foreign0) {
            /* everything of setup's went and nothing else is there: the
             * marker too (else it stays, and the next clear still owns work\) */
            char *m = path_join(dir, CC_WORK_MARK);
            wchar_t *wm = u2w(m);
            DWORD ma = attrs_of(wm);
            if (ma != INVALID_FILE_ATTRIBUTES && !(ma & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
                del_any(w, wm, ma, 0);
            free(wm);
            free(m);
        }
        if (!w->dry) {
            /* the folder itself, if nothing else is in it */
            BOOL ok = FALSE;
            for (int i = 0; i < 6 && !ok; i++) {
                ok = RemoveDirectoryW(wd);
                if (!ok && GetLastError() != ERROR_DIR_NOT_EMPTY && !retry_err()) break;
                if (!ok) Sleep(150);
            }
            if (ok) w->r->removed++;
            else {
                char *l = xprintf("kept the folder %s\\ (not empty)", sub);
                say(w, l);
                free(l);
            }
        }
    }
out:
    free(wd);
    free(dir);
}

static void run(walk *w, const char *cache, const char *tc) {
    clear_folder(w, cache, "toolchain", K_TOOLCHAIN, tc);
    clear_folder(w, cache, "work", K_WORK, tc);
    clear_folder(w, cache, "obj", K_OBJ, tc);
}

int64_t cc_size(const char *cache, const char *toolchain_id) {
    if (cc_refusal_env(cache, NULL, 0)) return 0;
    cc_result r;
    memset(&r, 0, sizeof r);
    walk w = {NULL, NULL, &r, 1, 0};
    run(&w, cache, toolchain_id);
    return r.bytes_freed;
}

int cc_clear(const char *cache, const char *toolchain_id, int remove_root, cc_log_fn log, void *user,
             cc_result *res) {
    cc_result r;
    memset(&r, 0, sizeof r);
    walk w = {log, user, &r, 0, 0};
    const char *why = cc_refusal_env(cache, NULL, 0);
    if (why) {
        char *l = xprintf("not clearing %s: %s", cache ? cache : "(none)", why);
        say(&w, l);
        free(l);
        r.failed = 1;
        if (res) *res = r;
        return -1;
    }
    run(&w, cache, toolchain_id);
    if (remove_root) {
        wchar_t *wc = u2w(cache);
        DWORD a = attrs_of(wc);
        /* a junction the user made stays (it is theirs); an empty folder of ours goes */
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
            if (RemoveDirectoryW(wc)) {
                r.removed++;
                say(&w, "removed the empty cache folder");
            } else {
                say(&w, "kept the cache folder (not empty)");
            }
        }
        free(wc);
    }
    if (res) *res = r;
    return r.failed ? 1 : 0;
}
