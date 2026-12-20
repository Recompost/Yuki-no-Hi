/* Shared helpers for stillbleed-setup.exe and STILLBLEED.exe (util.h). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ strings */

static void sb_grow(sbuf *b, size_t add) {
    if (b->len + add + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 256;
    while (nc < b->len + add + 1) nc *= 2;
    char *n = (char *)realloc(b->s, nc);
    if (!n) abort();
    b->s = n;
    b->cap = nc;
}
void sb_addn(sbuf *b, const char *s, size_t n) {
    sb_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
void sb_add(sbuf *b, const char *s) { sb_addn(b, s, strlen(s)); }
void sb_printf(sbuf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    sb_grow(b, (size_t)n);
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}
void sb_free(sbuf *b) { free(b->s); b->s = NULL; b->len = b->cap = 0; }
char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (!d) abort();
    memcpy(d, s, n);
    return d;
}
char *xprintf(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = (char *)malloc((size_t)(n < 0 ? 0 : n) + 1);
    if (!s) abort();
    vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return s;
}

/* ------------------------------------------------------------ paths */

wchar_t *u2w(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)(n > 0 ? n : 1));
    if (!w) abort();
    if (n <= 0) { w[0] = 0; return w; }
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
char *w2u(const wchar_t *s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    char *u = (char *)malloc((size_t)(n > 0 ? n : 1));
    if (!u) abort();
    if (n <= 0) { u[0] = 0; return u; }
    WideCharToMultiByte(CP_UTF8, 0, s, -1, u, n, NULL, NULL);
    return u;
}
char *path_join(const char *a, const char *b) {
    if (!a || !*a) return xstrdup(b);
    size_t la = strlen(a);
    int sep = a[la - 1] == '\\' || a[la - 1] == '/';
    return xprintf("%s%s%s", a, sep ? "" : "\\", b);
}
char *path_dir(const char *p) {
    char *d = xstrdup(p);
    char *s = NULL;
    for (char *q = d; *q; q++)
        if (*q == '\\' || *q == '/') s = q;
    if (s) *s = 0;
    else d[0] = 0;
    return d;
}
char *path_abs(const char *p) {
    wchar_t *w = u2w(p), buf[32768];
    DWORD n = GetFullPathNameW(w, 32768, buf, NULL);
    free(w);
    if (!n || n >= 32768) return xstrdup(p);
    return w2u(buf);
}
char *exe_dir(void) {
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(NULL, buf, 32768);
    if (!n || n >= 32768) return xstrdup(".");
    char *u = w2u(buf), *d = path_dir(u);
    free(u);
    return d;
}
int path_exists(const char *p) {
    wchar_t *w = u2w(p);
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}
int path_is_dir(const char *p) {
    wchar_t *w = u2w(p);
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
int mkdir_p(const char *p) {
    if (!*p || path_is_dir(p)) return 0;
    char *parent = path_dir(p);
    if (*parent && strcmp(parent, p) && !(strlen(parent) == 2 && parent[1] == ':')) mkdir_p(parent);
    free(parent);
    wchar_t *w = u2w(p);
    BOOL ok = CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    free(w);
    return ok ? 0 : -1;
}
int rm_rf(const char *p) {
    {
        /* p itself a junction or symbolic link: only the link goes, its
         * target is never entered (review 4 nit; the entries below were
         * already handled so) */
        wchar_t *w = u2w(p);
        DWORD a = GetFileAttributesW(w);
        int r = 0;
        if (a == INVALID_FILE_ATTRIBUTES) {
            free(w);
            return 0;
        }
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
            BOOL ok = (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(w) : DeleteFileW(w);
            r = ok ? 0 : -1;
        }
        free(w);
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return r;
    }
    if (!path_is_dir(p)) {
        wchar_t *w = u2w(p);
        SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL);
        BOOL ok = DeleteFileW(w);
        free(w);
        return ok ? 0 : -1;
    }
    char *pat = path_join(p, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    int r = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            char *n = w2u(fd.cFileName), *c = path_join(p, n);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                wchar_t *wc = u2w(c);   /* a junction: remove the link, not its target */
                if (!RemoveDirectoryW(wc) && !DeleteFileW(wc)) r = -1;
                free(wc);
            } else if (rm_rf(c)) r = -1;
            free(n);
            free(c);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    wchar_t *w = u2w(p);
    if (!RemoveDirectoryW(w)) r = -1;
    free(w);
    return r;
}
FILE *ufopen(const char *p, const char *mode) {
    wchar_t *w = u2w(p), *m = u2w(mode);
    FILE *f = _wfopen(w, m);
    free(w);
    free(m);
    return f;
}
int64_t file_size_u(const char *p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    wchar_t *w = u2w(p);
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    if (!ok) return -1;
    return ((int64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}
int64_t file_mtime_u(const char *p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    wchar_t *w = u2w(p);
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    if (!ok) return -1;
    return ((int64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}
uint8_t *read_all(const char *p, size_t *len) {
    FILE *f = ufopen(p, "rb");
    if (!f) return NULL;
    _fseeki64(f, 0, SEEK_END);
    int64_t n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)n + 1);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (d) { d[n] = 0; if (len) *len = (size_t)n; }
    return d;
}
int write_all(const char *p, const void *d, size_t n) {
    FILE *f = ufopen(p, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, n, f) == n;
    ok &= fflush(f) == 0;
    ok &= fclose(f) == 0;
    return ok ? 0 : -1;
}
int move_replace(const char *from, const char *to, int retries) {
    wchar_t *a = u2w(from), *b = u2w(to);
    int r = -1;
    for (int i = 0; i <= retries; i++) {
        if (MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { r = 0; break; }
        DWORD e = GetLastError();
        /* an antivirus scanner or the indexer may hold the file for a moment */
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION) break;
        Sleep(250 + 250 * (DWORD)(i < 8 ? i : 8));
    }
    free(a);
    free(b);
    return r;
}
int write_atomic(const char *p, const void *d, size_t n) {
    char *tmp = xprintf("%s.tmp", p);
    int r = write_all(tmp, d, n);
    if (r == 0) r = move_replace(tmp, p, 20);
    if (r) { wchar_t *w = u2w(tmp); DeleteFileW(w); free(w); }
    free(tmp);
    return r;
}
int copy_file_u(const char *from, const char *to) {
    wchar_t *a = u2w(from), *b = u2w(to);
    BOOL ok = FALSE;
    for (int i = 0; i < 20 && !ok; i++) {
        ok = CopyFileW(a, b, FALSE);
        if (!ok) {
            DWORD e = GetLastError();
            if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
            Sleep(250);
        }
    }
    free(a);
    free(b);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------ SHA-256 */

int sha256_init(sha256_ctx *c) {
    BCRYPT_ALG_HANDLE alg;
    BCRYPT_HASH_HANDLE h;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return -1;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) != 0) { BCryptCloseAlgorithmProvider(alg, 0); return -1; }
    c->alg = alg;
    c->hash = h;
    return 0;
}
void sha256_update(sha256_ctx *c, const void *d, size_t n) {
    const uint8_t *p = (const uint8_t *)d;
    while (n) {
        ULONG k = n > 0x40000000u ? 0x40000000u : (ULONG)n;
        BCryptHashData((BCRYPT_HASH_HANDLE)c->hash, (PUCHAR)p, k, 0);
        p += k;
        n -= k;
    }
}
void sha256_final(sha256_ctx *c, char hex[65]) {
    uint8_t out[32];
    BCryptFinishHash((BCRYPT_HASH_HANDLE)c->hash, out, 32, 0);
    BCryptDestroyHash((BCRYPT_HASH_HANDLE)c->hash);
    BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)c->alg, 0);
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", out[i]);
    hex[64] = 0;
}
int sha256_file(const char *p, char hex[65]) {
    FILE *f = ufopen(p, "rb");
    if (!f) return -1;
    sha256_ctx c;
    if (sha256_init(&c)) { fclose(f); return -1; }
    static uint8_t buf[1 << 20];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&c, buf, n);
    fclose(f);
    sha256_final(&c, hex);
    return 0;
}
void sha256_mem(const void *d, size_t n, char hex[65]) {
    sha256_ctx c;
    if (sha256_init(&c)) { hex[0] = 0; return; }
    sha256_update(&c, d, n);
    sha256_final(&c, hex);
}

/* ------------------------------------------------------------ JSON */

typedef struct { const char *p; char *err; size_t cap; } jparser;

static void jws(jparser *j) { while (*j->p && isspace((unsigned char)*j->p)) j->p++; }

static int jstring(jparser *j, char **out) {
    if (*j->p != '"') return -1;
    j->p++;
    sbuf b = {0};
    sb_add(&b, "");
    while (*j->p && *j->p != '"') {
        if (*j->p == '\\') {
            j->p++;
            if (!*j->p) break;   /* a trailing backslash: never read past the terminator */
            char c = *j->p++;
            switch (c) {
            case 'n': sb_add(&b, "\n"); break;
            case 't': sb_add(&b, "\t"); break;
            case 'r': sb_add(&b, "\r"); break;
            case 'b': sb_add(&b, "\b"); break;
            case 'f': sb_add(&b, "\f"); break;
            case 'u': {
                unsigned cp = 0;
                for (int i = 0; i < 4; i++) {
                    char h = *j->p;
                    if (!isxdigit((unsigned char)h)) { sb_free(&b); return -1; }
                    j->p++;
                    cp = cp * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                }
                if (cp >= 0xD800 && cp < 0xDC00 && j->p[0] == '\\' && j->p[1] == 'u') {
                    unsigned lo = 0;
                    j->p += 2;
                    for (int i = 0; i < 4; i++) {
                        char h = *j->p;
                        if (!isxdigit((unsigned char)h)) { sb_free(&b); return -1; }
                        j->p++;
                        lo = lo * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                    }
                    if (lo < 0xDC00 || lo > 0xDFFF) { sb_free(&b); return -1; }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                char u[5] = {0};
                if (cp < 0x80) u[0] = (char)cp;
                else if (cp < 0x800) { u[0] = (char)(0xC0 | (cp >> 6)); u[1] = (char)(0x80 | (cp & 63)); }
                else if (cp < 0x10000) { u[0] = (char)(0xE0 | (cp >> 12)); u[1] = (char)(0x80 | ((cp >> 6) & 63)); u[2] = (char)(0x80 | (cp & 63)); }
                else { u[0] = (char)(0xF0 | (cp >> 18)); u[1] = (char)(0x80 | ((cp >> 12) & 63)); u[2] = (char)(0x80 | ((cp >> 6) & 63)); u[3] = (char)(0x80 | (cp & 63)); }
                sb_add(&b, u);
                break;
            }
            default: sb_addn(&b, &c, 1); break;
            }
        } else {
            sb_addn(&b, j->p, 1);
            j->p++;
        }
    }
    if (*j->p != '"') { sb_free(&b); return -1; }
    j->p++;
    *out = b.s;
    return 0;
}

static int jvalue(jparser *j, jval *v, int depth) {
    memset(v, 0, sizeof *v);
    if (depth > 64) return -1;
    jws(j);
    char c = *j->p;
    if (c == '{' || c == '[') {
        int obj = c == '{';
        v->t = obj ? J_OBJ : J_ARR;
        j->p++;
        int cap = 0;
        jws(j);
        if (*j->p == (obj ? '}' : ']')) { j->p++; return 0; }
        for (;;) {
            if (v->n == cap) {
                cap = cap ? cap * 2 : 8;
                jval *nk = (jval *)realloc(v->kids, sizeof(jval) * (size_t)cap);
                if (!nk) return -1;
                v->kids = nk;
            }
            jval *k = &v->kids[v->n];
            char *key = NULL;
            if (obj) {
                jws(j);
                if (jstring(j, &key)) return -1;
                jws(j);
                if (*j->p != ':') { free(key); return -1; }
                j->p++;
            }
            if (jvalue(j, k, depth + 1)) { free(key); v->n++; return -1; }
            k->key = key;
            v->n++;
            jws(j);
            if (*j->p == ',') { j->p++; continue; }
            if (*j->p == (obj ? '}' : ']')) { j->p++; return 0; }
            return -1;
        }
    }
    if (c == '"') { v->t = J_STR; return jstring(j, &v->str); }
    if (!strncmp(j->p, "true", 4)) { v->t = J_BOOL; v->b = 1; j->p += 4; return 0; }
    if (!strncmp(j->p, "false", 5)) { v->t = J_BOOL; j->p += 5; return 0; }
    if (!strncmp(j->p, "null", 4)) { v->t = J_NULL; j->p += 4; return 0; }
    char *end;
    v->num = strtod(j->p, &end);
    if (end == j->p) return -1;
    v->t = J_NUM;
    j->p = end;
    return 0;
}

static void jfree_kids(jval *v) {
    for (int i = 0; i < v->n; i++) {
        jfree_kids(&v->kids[i]);
        free(v->kids[i].key);
        free(v->kids[i].str);
    }
    free(v->kids);
}

jval *json_parse(const char *text, char *err, size_t errcap) {
    jparser j = {text, err, errcap};
    jval *v = (jval *)calloc(1, sizeof *v);
    if (!v) return NULL;
    if (jvalue(&j, v, 0)) {
        if (err) snprintf(err, errcap, "JSON error near offset %d", (int)(j.p - text));
        json_free(v);
        return NULL;
    }
    return v;
}
void json_free(jval *v) {
    if (!v) return;
    jfree_kids(v);
    free(v->str);
    free(v);
}
const jval *json_get(const jval *o, const char *key) {
    if (!o || o->t != J_OBJ) return NULL;
    for (int i = 0; i < o->n; i++)
        if (o->kids[i].key && !strcmp(o->kids[i].key, key)) return &o->kids[i];
    return NULL;
}
const char *json_str(const jval *o, const char *key) {
    const jval *v = json_get(o, key);
    return v && v->t == J_STR ? v->str : NULL;
}
double json_num(const jval *o, const char *key, double dflt) {
    const jval *v = json_get(o, key);
    return v && v->t == J_NUM ? v->num : dflt;
}
void json_esc(sbuf *b, const char *s) {
    sb_add(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { char e[3] = {'\\', (char)c, 0}; sb_add(b, e); }
        else if (c == '\n') sb_add(b, "\\n");
        else if (c == '\r') sb_add(b, "\\r");
        else if (c == '\t') sb_add(b, "\\t");
        else if (c < 0x20) sb_printf(b, "\\u%04x", c);
        else sb_addn(b, (const char *)&c, 1);
    }
    sb_add(b, "\"");
}

/* ------------------------------------------------------------ processes */

static HANDLE g_job;

void job_init(void) {
    g_job = CreateJobObjectW(NULL, NULL);
    if (!g_job) return;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    memset(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &li, sizeof li);
}

void job_kill_all(void) {
    if (g_job) TerminateJobObject(g_job, 1);
}

void arg_add(sbuf *cmd, const char *a) {
    if (cmd->len) sb_add(cmd, " ");
    if (*a && !strpbrk(a, " \t\"")) { sb_add(cmd, a); return; }
    sb_add(cmd, "\"");
    size_t bs = 0;
    for (const char *p = a;; p++) {
        if (*p == '\\') { bs++; continue; }
        if (!*p) {
            for (size_t i = 0; i < bs * 2; i++) sb_add(cmd, "\\");
            break;
        }
        if (*p == '"') {
            for (size_t i = 0; i < bs * 2 + 1; i++) sb_add(cmd, "\\");
        } else {
            for (size_t i = 0; i < bs; i++) sb_add(cmd, "\\");
        }
        bs = 0;
        sb_addn(cmd, p, 1);
    }
    sb_add(cmd, "\"");
}

static int env_name_eq(const wchar_t *e, const wchar_t *name) {
    size_t n = wcslen(name);
    return !_wcsnicmp(e, name, n) && e[n] == L'=';
}

/* environment block: ours, less the developer variables when clean, with
 * PATH prefixed and the extra K=V pairs */
static wchar_t *make_env(const char *env_extra, const char *path_prepend, int clean) {
    static const wchar_t *const drop[] = {L"INCLUDE", L"LIB", L"LIBPATH", L"VCINSTALLDIR", L"WindowsSdkDir",
                                          L"CC", L"CXX", L"CFLAGS", L"CXXFLAGS", L"CPPFLAGS", L"LDFLAGS", L"CPATH",
                                          L"C_INCLUDE_PATH", L"CPLUS_INCLUDE_PATH", L"LIBRARY_PATH",
                                          L"CCC_OVERRIDE_OPTIONS", L"CLANG_CONFIG_FILE_USER_DIR", L"PYTHONPATH",
                                          L"PYTHONHOME", L"CLANG_CONFIG_FILE_SYSTEM_DIR", NULL};
    wchar_t *base = GetEnvironmentStringsW();
    size_t cap = 1 << 16, len = 0;
    wchar_t *out = (wchar_t *)malloc(cap * sizeof(wchar_t));
    if (!out) abort();
#define PUT(s) do { size_t l_ = wcslen(s) + 1; while (len + l_ + 2 > cap) { cap *= 2; out = (wchar_t *)realloc(out, cap * sizeof(wchar_t)); if (!out) abort(); } memcpy(out + len, s, l_ * sizeof(wchar_t)); len += l_; } while (0)
    /* extra names replace ours */
    wchar_t *extra = NULL;
    size_t extra_n = 0;
    if (env_extra) {
        const char *p = env_extra;
        while (*p) p += strlen(p) + 1;
        size_t bytes = (size_t)(p - env_extra) + 1;
        extra = (wchar_t *)malloc(bytes * sizeof(wchar_t) * 2);
        int n = MultiByteToWideChar(CP_UTF8, 0, env_extra, (int)bytes, extra, (int)(bytes * 2));
        extra_n = n > 0 ? (size_t)n : 0;
    }
    for (wchar_t *e = base; *e; e += wcslen(e) + 1) {
        int skip = clean == 2 && !_wcsnicmp(e, L"ILLBLEED_", 9);   /* a game run: only our settings */
        if (clean)
            for (int i = 0; drop[i]; i++)
                if (env_name_eq(e, drop[i])) skip = 1;
        for (wchar_t *x = extra; x && *x; x += wcslen(x) + 1) {
            wchar_t *eq = wcschr(x, L'=');
            if (eq && !_wcsnicmp(e, x, (size_t)(eq - x) + 1)) skip = 1;
        }
        if (path_prepend && env_name_eq(e, L"PATH")) {
            wchar_t *pp = u2w(path_prepend);
            size_t l = wcslen(pp) + wcslen(e) + 8;
            wchar_t *np = (wchar_t *)malloc(l * sizeof(wchar_t));
            if (clean) {
                /* only the toolchain and Windows itself */
                wchar_t sys[MAX_PATH];
                GetSystemDirectoryW(sys, MAX_PATH);
                l = wcslen(pp) + wcslen(sys) + 16;
                free(np);
                np = (wchar_t *)malloc(l * sizeof(wchar_t));
                swprintf(np, l, L"PATH=%ls;%ls", pp, sys);
            } else {
                swprintf(np, l, L"PATH=%ls;%ls", pp, e + 5);
            }
            PUT(np);
            free(np);
            free(pp);
            continue;
        }
        if (!skip) PUT(e);
    }
    for (wchar_t *x = extra; x && *x; x += wcslen(x) + 1) PUT(x);
    out[len++] = 0;
#undef PUT
    (void)extra_n;
    free(extra);
    FreeEnvironmentStringsW(base);
    return out;
}

static int g_no_job;   /* child_start_nojob */

int child_start_nojob(child *c, const char *cmdline, const char *cwd) {
    g_no_job = 1;
    int r = child_start(c, cmdline, cwd, NULL, NULL, 0, NULL, 1);
    g_no_job = 0;
    return r;
}

int child_start(child *c, const char *cmdline, const char *cwd, const char *env_extra,
                const char *path_prepend, int clean, const char *out_file, int pipe) {
    memset(c, 0, sizeof *c);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE out = NULL, rd = NULL;
    if (out_file) {
        wchar_t *w = u2w(out_file);
        out = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
        free(w);
        if (out == INVALID_HANDLE_VALUE) return -1;
    } else if (pipe) {
        if (!CreatePipe(&rd, &out, &sa, 0)) return -1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    }
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    HANDLE nul = INVALID_HANDLE_VALUE;
    if (out) {
        nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = nul;
        si.hStdOutput = out;
        si.hStdError = out;
    }
    PROCESS_INFORMATION pi;
    wchar_t *cmd = u2w(cmdline), *wd = cwd ? u2w(cwd) : NULL;
    wchar_t *env = (env_extra || path_prepend || clean) ? make_env(env_extra, path_prepend, clean) : NULL;
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, out != NULL, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                             CREATE_SUSPENDED, env, wd, &si, &pi);
    free(cmd);
    free(wd);
    free(env);
    if (out) CloseHandle(out);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        if (rd) CloseHandle(rd);
        return -1;
    }
    if (g_job && !g_no_job) AssignProcessToJobObject(g_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    c->proc = pi.hProcess;
    c->out_read = rd;
    return 0;
}

int child_wait(child *c, unsigned timeout_ms, unsigned long *code) {
    DWORD r = WaitForSingleObject((HANDLE)c->proc, timeout_ms);
    if (r == WAIT_TIMEOUT) return 1;
    DWORD ec = 1;
    GetExitCodeProcess((HANDLE)c->proc, &ec);
    if (code) *code = ec;
    return 0;
}
void child_kill(child *c) {
    if (c->proc) TerminateProcess((HANDLE)c->proc, 1);
}
void child_close(child *c) {
    if (c->proc) CloseHandle((HANDLE)c->proc);
    if (c->out_read) CloseHandle((HANDLE)c->out_read);
    c->proc = c->out_read = NULL;
}
