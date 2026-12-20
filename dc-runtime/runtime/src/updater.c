/* The in-game updater (updater.h): the release check, the download and its
 * verification, the unpacking, and the hand-over to the new release's
 * STILLBLEED.exe --apply-update.  Everything that touches the network or
 * the disk runs on a worker thread of its own; the emulation thread only
 * reads the status (a copy under a lock) and asks for the next step. */
#include "updater.h"
#include "bugreport.h"   /* bugrep_repo_set, stillbleed_version */
#include "gamedesc.h"    /* the release's names and repository (game_stub_exe, game_update_repo) */
#include "hostopt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

/* the runtime's own miniz (third_party/libchdr): compiled with these options
 * (libchdr.cmake LIBCHDR_DEFINES), so its structures are declared the same */
#ifndef MINIZ_NO_STDIO
#define MINIZ_NO_STDIO
#endif
#ifndef MINIZ_NO_TIME
#define MINIZ_NO_TIME
#endif
#ifndef MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_DEFLATE_APIS
#endif
#include "miniz.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef WINHTTP_DISABLE_AUTHENTICATION
#define WINHTTP_DISABLE_AUTHENTICATION 0x00000004
#endif

#define UPD_API "https://api.github.com"
#define UPD_DAY (24 * 60 * 60)

/* ------------------------------------------------------------ state */

static CRITICAL_SECTION g_lk;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static upd_status g_st;
static upd_release g_rel;          /* the release found (valid from UPD_AVAILABLE) */
static HANDLE g_worker;
static char g_notice[256];
static int g_have_notice;
static wchar_t g_root_w[1024];     /* the release folder, "" when not installed */
#ifdef STILLBLEED_UPDATER_TEST
/* test builds only (CMake: the updater's test targets, or -DSTILLBLEED_UPDATER_TEST=ON
 * for a whole test build): STILLBLEED_UPDATE_TEST_API, a local origin.  The
 * game and the release are built without it: no variable or argument can
 * point them anywhere but GitHub over HTTPS (ctest updater_no_test_hook). */
static char g_test_base[64];
#else
static const char g_test_base[1] = "";
#endif
static char g_repo[128];

static void upd_logf(const char *fmt, ...) {
    char s[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[update] %s\n", s);
}

static char *upd_w2u(const wchar_t *w, char *out, size_t cap) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
    return out;
}
static wchar_t *upd_u2w(const char *s, wchar_t *out, size_t cap) {
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap)) out[0] = 0;
    return out;
}

static int upd_exists_w(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* a whole file (at most max bytes), NUL-terminated; NULL if missing */
static char *upd_read_w(const wchar_t *p, size_t max, size_t *n_out) {
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    char *b = NULL;
    DWORD got = 0;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && (uint64_t)sz.QuadPart <= max) {
        b = (char *)malloc((size_t)sz.QuadPart + 1);
        if (b && (!ReadFile(h, b, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart)) {
            free(b);
            b = NULL;
        }
        if (b) b[got] = 0;
    }
    CloseHandle(h);
    if (b && n_out) *n_out = got;
    return b;
}

static int upd_write_w(const wchar_t *p, const char *s) {
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD w = 0, n = (DWORD)strlen(s);
    BOOL ok = WriteFile(h, s, n, &w, NULL) && w == n;
    CloseHandle(h);
    return ok ? 0 : -1;
}

/* Removes a file or a folder tree.  A link (junction, symbolic link) is
 * removed as the link: never followed into what it points to. */
static int upd_rm_tree(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p, a & ~FILE_ATTRIBUTE_READONLY);
    if (a & FILE_ATTRIBUTE_REPARSE_POINT)
        return ((a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(p) : DeleteFileW(p)) ? 0 : -1;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(p) ? 0 : -1;
    wchar_t pat[1100];
    _snwprintf(pat, 1100, L"%ls\\*", p);
    pat[1099] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    int rc = 0;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t c[1100];
            _snwprintf(c, 1100, L"%ls\\%ls", p, fd.cFileName);
            c[1099] = 0;
            if (upd_rm_tree(c)) rc = -1;
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    if (!RemoveDirectoryW(p)) rc = -1;
    return rc;
}

/* ------------------------------------------------------------ SHA-256 (BCrypt) */

typedef struct { BCRYPT_ALG_HANDLE alg; BCRYPT_HASH_HANDLE h; } upd_sha;
static int upd_sha_init(upd_sha *s) {
    memset(s, 0, sizeof *s);
    if (BCryptOpenAlgorithmProvider(&s->alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return -1;
    if (BCryptCreateHash(s->alg, &s->h, NULL, 0, NULL, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(s->alg, 0);
        return -1;
    }
    return 0;
}
static void upd_sha_add(upd_sha *s, const void *d, size_t n) { BCryptHashData(s->h, (PUCHAR)d, (ULONG)n, 0); }
static void upd_sha_end(upd_sha *s, char hex[65]) {
    unsigned char d[32];
    BCryptFinishHash(s->h, d, 32, 0);
    BCryptDestroyHash(s->h);
    BCryptCloseAlgorithmProvider(s->alg, 0);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
}

/* ------------------------------------------------------------ HTTPS (WinHTTP) */

typedef int (*upd_sink)(void *u, const void *d, size_t n);   /* 0 to go on */

static void upd_neterr(DWORD e, char *err, size_t cap) {
    if (e == ERROR_WINHTTP_SECURE_FAILURE || e == ERROR_WINHTTP_SECURE_CERT_DATE_INVALID ||
        e == ERROR_WINHTTP_SECURE_CERT_CN_INVALID || e == ERROR_WINHTTP_SECURE_INVALID_CA ||
        e == ERROR_WINHTTP_SECURE_CERT_REV_FAILED || e == ERROR_WINHTTP_SECURE_CHANNEL_ERROR ||
        e == ERROR_WINHTTP_SECURE_INVALID_CERT || e == ERROR_WINHTTP_SECURE_CERT_REVOKED ||
        e == ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE)
        snprintf(err, cap, "a secure connection could not be made (TLS error %lu): nothing was downloaded",
                 (unsigned long)e);
    else if (e == ERROR_WINHTTP_TIMEOUT)
        snprintf(err, cap, "the server did not answer in time (check the internet connection)");
    else if (e == ERROR_WINHTTP_NAME_NOT_RESOLVED || e == ERROR_WINHTTP_CANNOT_CONNECT)
        snprintf(err, cap, "could not reach the server (check the internet connection; error %lu)", (unsigned long)e);
    else
        snprintf(err, cap, "the connection failed (error %lu)", (unsigned long)e);
}

/* GET url into sink: at most max bytes, and exactly want bytes when want >
 * 0.  Redirects are followed by hand, each only to an allowed URL
 * (upd_url_allowed), at most 5. */
static int upd_http_get(const char *url, const char *accept, int64_t max, int64_t want, upd_sink sink, void *u,
                        volatile int64_t *progress, char *err, size_t cap) {
    wchar_t ua[128];
    {
        char a[128];
        snprintf(a, sizeof a, "%s-updater/%s", game_zip_prefix(), stillbleed_version);
        upd_u2w(a, ua, 128);
    }
    const char *test = g_test_base[0] ? g_test_base : NULL;
    HINTERNET ses = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) {
        upd_neterr(GetLastError(), err, cap);
        return -1;
    }
    DWORD prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof prot)) {
        prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;   /* Windows 10 before TLS 1.3 */
        WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof prot);
    }
    WinHttpSetTimeouts(ses, 15000, 15000, 15000, 30000);
    char cur[2048];
    snprintf(cur, sizeof cur, "%s", url);
    int rc = -1;
    for (int hop = 0; hop < 6; hop++) {
        if (!upd_url_allowed(cur, test)) {
            snprintf(err, cap, "%s the address %.200s, which is not GitHub's: nothing was downloaded",
                     hop ? "the server redirected to" : "refused", cur);
            break;
        }
        wchar_t wurl[2048], host[256], path[2048];
        upd_u2w(cur, wurl, 2048);
        URL_COMPONENTS uc;
        memset(&uc, 0, sizeof uc);
        uc.dwStructSize = sizeof uc;
        uc.lpszHostName = host;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 2048;
        wchar_t extra[1024];
        uc.lpszExtraInfo = extra;
        uc.dwExtraInfoLength = 1024;
        if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) {
            snprintf(err, cap, "a bad address: %.200s", cur);
            break;
        }
        wchar_t full[3072];
        _snwprintf(full, 3072, L"%ls%ls", path, extra);
        full[3071] = 0;
        int https = uc.nScheme == INTERNET_SCHEME_HTTPS;
        HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
        HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", full, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                 https ? WINHTTP_FLAG_SECURE : 0)
                            : NULL;
        if (!req) {
            upd_neterr(GetLastError(), err, cap);
            if (con) WinHttpCloseHandle(con);
            break;
        }
        DWORD feat = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &feat, sizeof feat);
        DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;   /* never the Windows credentials */
        WinHttpSetOption(req, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof logon);
        wchar_t hdr[256];
        _snwprintf(hdr, 256, L"Accept: %hs\r\nX-GitHub-Api-Version: 2022-11-28\r\n", accept);
        hdr[255] = 0;
        int next = 0;
        if (!WinHttpSendRequest(req, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(req, NULL)) {
            upd_neterr(GetLastError(), err, cap);
        } else {
            DWORD status = 0, sl = sizeof status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &sl, WINHTTP_NO_HEADER_INDEX);
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                wchar_t loc[2048];
                DWORD ll = sizeof loc;
                if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc, &ll,
                                        WINHTTP_NO_HEADER_INDEX)) {
                    char l8[2048];
                    upd_w2u(loc, l8, sizeof l8);
                    if (l8[0] == '/' && l8[1] != '/') {   /* same origin */
                        char origin[600];
                        size_t on = strcspn(cur + (https ? 8 : 7), "/");
                        snprintf(origin, sizeof origin, "%.*s", (int)((https ? 8 : 7) + on), cur);
                        snprintf(cur, sizeof cur, "%s%s", origin, l8);
                    } else {
                        snprintf(cur, sizeof cur, "%s", l8);
                    }
                    next = 1;
                } else {
                    snprintf(err, cap, "the server redirected without an address");
                }
            } else if (status != 200) {
                if (status == 403 || status == 429)
                    snprintf(err, cap, "GitHub refused the request for now (HTTP %lu: too many requests from this "
                                       "network?); try again later", (unsigned long)status);
                else if (status == 404)
                    snprintf(err, cap, "not found on GitHub (HTTP 404): no published release yet?");
                else
                    snprintf(err, cap, "the server answered HTTP %lu", (unsigned long)status);
            } else {
                wchar_t clen[32];
                DWORD cl = sizeof clen;
                int64_t length = -1;
                if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, clen, &cl,
                                        WINHTTP_NO_HEADER_INDEX))
                    length = _wcstoi64(clen, NULL, 10);
                if (length > max || (want > 0 && length >= 0 && length != want)) {
                    snprintf(err, cap, "the file is not the size the release lists (%lld bytes, expected %lld)",
                             (long long)length, (long long)(want > 0 ? want : max));
                } else {
                    static char buf[64 * 1024];   /* one worker at a time */
                    int64_t total = 0;
                    int bad = 0;
                    for (;;) {
                        DWORD got = 0;
                        if (!WinHttpReadData(req, buf, sizeof buf, &got)) {
                            upd_neterr(GetLastError(), err, cap);
                            bad = 1;
                            break;
                        }
                        if (!got) break;
                        total += got;
                        if (total > max || (want > 0 && total > want)) {
                            snprintf(err, cap, "the download is larger than the release lists: stopped");
                            bad = 1;
                            break;
                        }
                        if (sink(u, buf, got)) {
                            snprintf(err, cap, "the download could not be written to disk (full?)");
                            bad = 1;
                            break;
                        }
                        if (progress) InterlockedExchange64((volatile LONG64 *)progress, total);
                    }
                    if (!bad && want > 0 && total != want)
                        snprintf(err, cap, "the download ended early (%lld of %lld bytes)", (long long)total,
                                 (long long)want);
                    else if (!bad)
                        rc = 0;
                }
            }
        }
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(con);
        if (!next) break;
        if (hop == 5) snprintf(err, cap, "too many redirects");
    }
    WinHttpCloseHandle(ses);
    return rc;
}

typedef struct { char *p; size_t n, cap, max; } upd_mem;
static int upd_mem_sink(void *u, const void *d, size_t n) {
    upd_mem *m = (upd_mem *)u;
    if (m->n + n > m->max) return -1;
    if (m->n + n + 1 > m->cap) {
        size_t nc = (m->n + n + 1) * 2;
        if (nc > m->max + 1) nc = m->max + 1;
        char *g = (char *)realloc(m->p, nc);
        if (!g) return -1;
        m->p = g;
        m->cap = nc;
    }
    memcpy(m->p + m->n, d, n);
    m->n += n;
    m->p[m->n] = 0;
    return 0;
}

typedef struct { HANDLE h; upd_sha sha; } upd_file;
static int upd_file_sink(void *u, const void *d, size_t n) {
    upd_file *f = (upd_file *)u;
    DWORD w = 0;
    if (!WriteFile(f->h, d, (DWORD)n, &w, NULL) || w != n) return -1;
    upd_sha_add(&f->sha, d, n);
    return 0;
}

/* ------------------------------------------------------------ the check */

static int upd_check_with(const char *api_base, const char *repo, upd_release *rel, char *err, size_t cap) {
    char url[512], base_dl[512];
    snprintf(url, sizeof url, "%s/repos/%s/releases/latest", api_base, repo);
    if (g_test_base[0]) snprintf(base_dl, sizeof base_dl, "%s/%s/releases/download/", g_test_base, repo);
    else snprintf(base_dl, sizeof base_dl, "https://github.com/%s/releases/download/", repo);
    upd_mem m = {NULL, 0, 0, UPD_JSON_MAX};
    if (upd_http_get(url, "application/vnd.github+json", UPD_JSON_MAX, 0, upd_mem_sink, &m, NULL, err, cap)) {
        free(m.p);
        return -1;
    }
    int r = upd_release_parse(m.p, m.n, base_dl, rel, err, cap);
    free(m.p);
    return r;
}

/* ------------------------------------------------------------ unpacking */

static size_t upd_zread(void *op, mz_uint64 ofs, void *buf, size_t n) {
    HANDLE h = (HANDLE)op;
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)ofs;
    DWORD got = 0;
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN) || n > 0x7fffffff || !ReadFile(h, buf, (DWORD)n, &got, NULL)) return 0;
    return got;
}
typedef struct { HANDLE h; uint64_t n; } upd_zout;
static size_t upd_zwrite(void *op, mz_uint64 ofs, const void *buf, size_t n) {
    upd_zout *o = (upd_zout *)op;
    DWORD w = 0;
    if (ofs != o->n || n > 0x7fffffff || !WriteFile(o->h, buf, (DWORD)n, &w, NULL) || w != n) return 0;
    o->n += n;
    return n;
}

/* every folder of rel (a '/' path) under base */
static int upd_mkdirs(const wchar_t *base, const char *rel, int include_last) {
    char part[512];
    size_t n = strlen(rel);
    for (size_t i = 0; i <= n; i++) {
        if (rel[i] == '/' || (include_last && i == n && n && rel[n - 1] != '/')) {
            if (!i) continue;
            snprintf(part, sizeof part, "%.*s", (int)i, rel);
            for (char *q = part; *q; q++)
                if (*q == '/') *q = '\\';
            wchar_t wp[600], full[1700];
            upd_u2w(part, wp, 600);
            _snwprintf(full, 1700, L"%ls\\%ls", base, wp);
            full[1699] = 0;
            if (!CreateDirectoryW(full, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return -1;
            DWORD a = GetFileAttributesW(full);
            if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT))
                return -1;
        }
    }
    return 0;
}

/* the zip into dest (a new, empty folder): only entries under the release's folder (game_zip_dir),
 * every name checked before anything is written */
static int upd_unpack(const wchar_t *zip, const wchar_t *dest, char *err, size_t cap) {
    HANDLE h = CreateFileW(zip, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        snprintf(err, cap, "the download could not be opened");
        return -1;
    }
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    mz_zip_archive z;
    memset(&z, 0, sizeof z);
    z.m_pRead = upd_zread;
    z.m_pIO_opaque = h;
    int rc = -1;
    if (!mz_zip_reader_init(&z, (mz_uint64)sz.QuadPart, 0)) {
        snprintf(err, cap, "the download is not a readable zip file");
        CloseHandle(h);
        return -1;
    }
    mz_uint n = mz_zip_reader_get_num_files(&z);
    uint64_t total = 0;
    if (n == 0 || n > UPD_UNPACK_FILES) {
        snprintf(err, cap, "the zip has %u entries (not a %s release)", n, game_product());
        goto out;
    }
    const size_t skip = strlen(game_zip_dir()) + 1;   /* "STILLBLEED/" (upd_zip_name_ok checks it) */
    /* every name first: one bad entry and nothing is unpacked */
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st)) {
            snprintf(err, cap, "the zip's entry %u cannot be read", i);
            goto out;
        }
        if (!upd_zip_name_ok(st.m_filename)) {
            snprintf(err, cap, "the zip holds an entry with an unsafe name (%.120s): refused", st.m_filename);
            goto out;
        }
        if (st.m_is_encrypted || !st.m_is_supported) {
            snprintf(err, cap, "the zip's entry %.120s is encrypted or uses an unsupported method", st.m_filename);
            goto out;
        }
        /* the release never holds the player's folders */
        const char *r = st.m_filename + skip;
        if (!_strnicmp(r, "game", 4) && (r[4] == '/' || !r[4])) {
            snprintf(err, cap, "the zip holds a game\\ folder (a release never does): refused");
            goto out;
        }
        if (!_strnicmp(r, "update", 6) && (r[6] == '/' || !r[6])) {
            snprintf(err, cap, "the zip holds an update\\ folder: refused");
            goto out;
        }
        total += st.m_uncomp_size;
        if (total > (uint64_t)UPD_UNPACK_MAX) {
            snprintf(err, cap, "the zip unpacks to more than %lld MB: refused", UPD_UNPACK_MAX / 1000000);
            goto out;
        }
    }
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        mz_zip_reader_file_stat(&z, i, &st);
        const char *rel = st.m_filename + skip;
        if (!*rel) continue;
        if (mz_zip_reader_is_file_a_directory(&z, i)) {
            if (upd_mkdirs(dest, rel, 1)) {
                snprintf(err, cap, "cannot create the folder %.120s", rel);
                goto out;
            }
            continue;
        }
        if (upd_mkdirs(dest, rel, 0)) {
            snprintf(err, cap, "cannot create the folder for %.120s", rel);
            goto out;
        }
        char rp[512];
        snprintf(rp, sizeof rp, "%s", rel);
        for (char *q = rp; *q; q++)
            if (*q == '/') *q = '\\';
        wchar_t wr[600], full[1700];
        upd_u2w(rp, wr, 600);
        _snwprintf(full, 1700, L"%ls\\%ls", dest, wr);
        full[1699] = 0;
        /* CREATE_NEW: two entries with one name (in any case) fail here */
        upd_zout o = {CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL), 0};
        if (o.h == INVALID_HANDLE_VALUE) {
            snprintf(err, cap, "cannot write %.120s (listed twice?)", rel);
            goto out;
        }
        int ok = mz_zip_reader_extract_to_callback(&z, i, upd_zwrite, &o, 0) && o.n == st.m_uncomp_size;
        CloseHandle(o.h);
        if (!ok) {
            snprintf(err, cap, "%.120s could not be unpacked (a damaged zip, or the disk is full)", rel);
            goto out;
        }
    }
    rc = 0;
out:
    mz_zip_reader_end(&z);
    CloseHandle(h);
    return rc;
}

/* the release's top-level exe and its setup (gamedesc.h: the game's names,
 * STILLBLEED.exe and stillbleed-setup.exe for STILLBLEED; code review D2-2 N12) */
static void upd_names_w(wchar_t stub[64], wchar_t setup[64]) {
    upd_u2w(game_stub_exe(), stub, 64);
    upd_u2w(game_setup_exe(), setup, 64);
}

/* the unpacked release: its top-level exe, the setup and its expected.json of version */
static int upd_check_staged(const wchar_t *dir, const char *version, char *err, size_t cap) {
    wchar_t p[1200], ws[64], wt[64];
    upd_names_w(ws, wt);
    _snwprintf(p, 1200, L"%ls\\%ls", dir, ws);
    p[1199] = 0;
    if (!upd_exists_w(p)) { snprintf(err, cap, "the release has no %s", game_stub_exe()); return -1; }
    _snwprintf(p, 1200, L"%ls\\setup\\%ls", dir, wt);
    if (!upd_exists_w(p)) { snprintf(err, cap, "the release has no setup\\%s", game_setup_exe()); return -1; }
    _snwprintf(p, 1200, L"%ls\\setup\\expected.json", dir);
    size_t n = 0;
    char *t = upd_read_w(p, 64u << 20, &n);
    char v[64] = "";
    int r = t ? upd_json_str(t, n, "version", v, sizeof v) : 0;
    free(t);
    if (r != 1 || strcmp(v, version)) {
        snprintf(err, cap, "the release's setup is for version %s, not %s", v[0] ? v : "?", version);
        return -1;
    }
    return 0;
}

/* download, verify and unpack rel into <root>\update\staging */
static int upd_fetch_into(const upd_release *rel, const wchar_t *root, volatile int64_t *done, char *err, size_t cap) {
    wchar_t upd[1100], dl[1100], part[1300], zip[1300], stp[1100], st[1100], mark[1200];
    _snwprintf(upd, 1100, L"%ls\\update", root);
    _snwprintf(dl, 1100, L"%ls\\download", upd);
    _snwprintf(stp, 1100, L"%ls\\staging.part", upd);
    _snwprintf(st, 1100, L"%ls\\staging", upd);
    wchar_t wname[200];
    upd_u2w(rel->zip.name, wname, 200);
    _snwprintf(part, 1300, L"%ls\\%ls.part", dl, wname);
    _snwprintf(zip, 1300, L"%ls\\%ls", dl, wname);
    _snwprintf(mark, 1200, L"%ls\\.stillbleed-update", st);
    upd[1099] = dl[1099] = stp[1099] = st[1099] = part[1299] = zip[1299] = mark[1199] = 0;
    CreateDirectoryW(upd, NULL);
    upd_rm_tree(dl);
    if (!CreateDirectoryW(dl, NULL)) {
        snprintf(err, cap, "cannot create the update folder beside the game (is it read-only?)");
        return -1;
    }
    int rc = -1;
    /* 1. the published hashes */
    upd_mem m = {NULL, 0, 0, UPD_SUMS_MAX};
    char want[65];
    if (upd_http_get(rel->sums.url, "application/octet-stream", UPD_SUMS_MAX, rel->sums.size, upd_mem_sink, &m, NULL,
                     err, cap)) {
        free(m.p);
        goto out;
    }
    int s = upd_sums_find(m.p ? m.p : "", m.n, rel->zip.name, want);
    free(m.p);
    if (s != 1) {
        snprintf(err, cap, s < 0 ? "SHA256SUMS.txt of the release is malformed: nothing installed"
                                 : "SHA256SUMS.txt of the release does not list the zip: nothing installed");
        goto out;
    }
    /* 2. the zip, hashed as it is written */
    {
        upd_file f;
        f.h = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f.h == INVALID_HANDLE_VALUE || upd_sha_init(&f.sha)) {
            if (f.h != INVALID_HANDLE_VALUE) CloseHandle(f.h);
            snprintf(err, cap, "cannot write the download");
            goto out;
        }
        int g = upd_http_get(rel->zip.url, "application/octet-stream", UPD_ZIP_MAX, rel->zip.size, upd_file_sink, &f,
                             done, err, cap);
        char got[65];
        upd_sha_end(&f.sha, got);
        CloseHandle(f.h);
        if (g) goto out;
        if (strcmp(got, want)) {
            snprintf(err, cap, "the download's SHA-256 (%.16s...) is not the one the release publishes (%.16s...): "
                               "deleted, nothing installed", got, want);
            goto out;
        }
        if (!MoveFileExW(part, zip, MOVEFILE_REPLACE_EXISTING)) {
            snprintf(err, cap, "cannot rename the download");
            goto out;
        }
        upd_logf("downloaded %s, SHA-256 %s (as published)", rel->zip.name, got);
    }
    /* 3. unpacked beside, checked, then put in place */
    upd_rm_tree(stp);
    if (!CreateDirectoryW(stp, NULL)) {
        snprintf(err, cap, "cannot create the staging folder");
        goto out;
    }
    if (upd_unpack(zip, stp, err, cap) || upd_check_staged(stp, rel->version, err, cap)) {
        upd_rm_tree(stp);
        goto out;
    }
    upd_rm_tree(st);
    if (!MoveFileExW(stp, st, 0)) {
        snprintf(err, cap, "cannot move the unpacked release into place");
        upd_rm_tree(stp);
        goto out;
    }
    {
        char mk[160];
        snprintf(mk, sizeof mk, "%s\n%s\n", rel->version, want);
        upd_write_w(mark, mk);
    }
    rc = 0;
out:
    upd_rm_tree(dl);   /* the zip is unpacked (or bad): it goes either way */
    return rc;
}

/* ------------------------------------------------------------ where the game is */

static void upd_detect(void) {
    wchar_t exe[1024];
    DWORD n = GetModuleFileNameW(NULL, exe, 1024);
    g_st.available = UPD_AV_DEV;
    g_root_w[0] = 0;
    snprintf(g_st.current, sizeof g_st.current, "%s", stillbleed_version);
#ifdef STILLBLEED_UPDATER_TEST
    const char *tb = getenv("STILLBLEED_UPDATE_TEST_API");
    if (tb && *tb) {
        if (upd_test_base_ok(tb)) {
            snprintf(g_test_base, sizeof g_test_base, "%s", tb);
            const char *tr = getenv("STILLBLEED_UPDATE_TEST_REPO");
            snprintf(g_repo, sizeof g_repo, "%s", tr && *tr ? tr : "test/STILLBLEED");
            upd_logf("test mode: releases from %s (STILLBLEED_UPDATE_TEST_API)", g_test_base);
        } else {
            upd_logf("STILLBLEED_UPDATE_TEST_API ignored: only http://127.0.0.1:<port> or http://localhost:<port>");
        }
    }
#endif
    if (!g_test_base[0]) snprintf(g_repo, sizeof g_repo, "%s", game_update_repo());
    /* a game not updated from inside (gamedesc.h update_repo ""): every copy
     * is one to update by hand, as a developer build */
    if (!g_test_base[0] && !g_repo[0]) return;
    if (!n || n >= 1024) return;
    wchar_t *s = wcsrchr(exe, L'\\');
    if (!s) return;
    *s = 0;   /* exe -> <root>\game */
    wchar_t game[1024], bj[1100], stub[1100], setup[1100];
    wcscpy(game, exe);
    s = wcsrchr(exe, L'\\');
    if (!s) return;
    *s = 0;   /* <root> */
    _snwprintf(bj, 1100, L"%ls\\build.json", game);
    wchar_t ws[64], wt[64];
    upd_names_w(ws, wt);
    _snwprintf(stub, 1100, L"%ls\\%ls", exe, ws);
    _snwprintf(setup, 1100, L"%ls\\setup\\%ls", exe, wt);
    bj[1099] = stub[1099] = setup[1099] = 0;
    size_t bn = 0;
    char *b = upd_read_w(bj, 1 << 20, &bn);
    if (!b || !upd_exists_w(stub) || !upd_exists_w(setup)) {
        free(b);
        return;   /* a developer build, or a folder not laid out as a release */
    }
    int launcher = 0;
    upd_json_bool(b, bn, "launcher", &launcher);
    free(b);
    wcscpy(g_root_w, exe);
    upd_w2u(g_root_w, g_st.root, sizeof g_st.root);
    const char *la = getenv("STILLBLEED_LAUNCHER");
    if (launcher || (la && *la)) g_st.available = UPD_AV_LAUNCHER;
    else if (!g_test_base[0] && !bugrep_repo_set(g_repo)) g_st.available = UPD_AV_NO_REPO;
    else g_st.available = UPD_AV_OK;
}

#ifdef STILLBLEED_UPDATER_TEST
static void upd_test_state(void);
#endif
static BOOL CALLBACK upd_init_once(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_lk);
    upd_detect();
#ifdef STILLBLEED_UPDATER_TEST
    upd_test_state();
#endif
    if (g_root_w[0]) {
        wchar_t lc[1100];
        _snwprintf(lc, 1100, L"%ls\\update\\last-check.txt", g_root_w);
        lc[1099] = 0;
        char *t = upd_read_w(lc, 64, NULL);
        if (t) g_st.last_check = _strtoi64(t, NULL, 10);
        free(t);
    }
    upd_logf("version %s; %s", g_st.current,
             g_st.available == UPD_AV_OK ? "updates from the release page" :
             g_st.available == UPD_AV_LAUNCHER ? "installed by a launcher (it updates the game)" :
             g_st.available == UPD_AV_NO_REPO ? "the repository is not published yet" : "not an installed release");
    return TRUE;
}
static void upd_init(void) { InitOnceExecuteOnce(&g_once, upd_init_once, NULL, NULL); }
void updater_init(void) { upd_init(); }

/* ------------------------------------------------------------ the workers */

static void upd_set(int state, const char *error) {
    EnterCriticalSection(&g_lk);
    g_st.state = state;
    if (error) snprintf(g_st.error, sizeof g_st.error, "%s", error);
    LeaveCriticalSection(&g_lk);
}

static void upd_notice(const char *fmt, ...) {
    EnterCriticalSection(&g_lk);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_notice, sizeof g_notice, fmt, ap);
    va_end(ap);
    g_have_notice = 1;
    LeaveCriticalSection(&g_lk);
}

static DWORD WINAPI upd_check_thread(LPVOID p) {
    int manual = (int)(intptr_t)p;
    upd_release rel;
    char err[512] = "";
    int64_t now = (int64_t)time(NULL);
    {
        wchar_t d[1100], lc[1100];
        _snwprintf(d, 1100, L"%ls\\update", g_root_w);
        _snwprintf(lc, 1100, L"%ls\\update\\last-check.txt", g_root_w);
        d[1099] = lc[1099] = 0;
        CreateDirectoryW(d, NULL);
        char t[32];
        snprintf(t, sizeof t, "%lld\n", (long long)now);
        upd_write_w(lc, t);
    }
    int r = upd_check_with(g_test_base[0] ? g_test_base : UPD_API, g_repo, &rel, err, sizeof err);
    EnterCriticalSection(&g_lk);
    g_st.last_check = now;
    if (r) {
        g_st.state = UPD_FAILED;
        snprintf(g_st.error, sizeof g_st.error, "The check failed: %s", err);
    } else if (upd_is_newer(rel.version, g_st.current) == 1) {
        g_rel = rel;
        g_st.state = UPD_AVAILABLE;
        snprintf(g_st.latest, sizeof g_st.latest, "%s", rel.version);
        snprintf(g_st.title, sizeof g_st.title, "%s", rel.title);
        memcpy(g_st.notes, rel.notes, sizeof g_st.notes);
    } else {
        g_st.state = UPD_UP_TO_DATE;
        snprintf(g_st.latest, sizeof g_st.latest, "%s", rel.version);
    }
    int st = g_st.state;
    LeaveCriticalSection(&g_lk);
    upd_logf("%s check: %s", manual ? "manual" : "daily",
             r ? err : st == UPD_AVAILABLE ? "a newer release" : "up to date");
    if (!manual && st == UPD_AVAILABLE) upd_notice("%s %s is available - Settings > Help", game_product(), rel.version);
    return 0;
}

static DWORD WINAPI upd_fetch_thread(LPVOID p) {
    (void)p;
    upd_release rel;
    EnterCriticalSection(&g_lk);
    rel = g_rel;
    LeaveCriticalSection(&g_lk);
    char err[512] = "";
    int r = upd_fetch_into(&rel, g_root_w, &g_st.done, err, sizeof err);
    EnterCriticalSection(&g_lk);
    if (r) {
        g_st.state = UPD_FAILED;
        snprintf(g_st.error, sizeof g_st.error, "The download failed: %s", err);
    } else {
        g_st.state = UPD_READY;
    }
    LeaveCriticalSection(&g_lk);
    upd_logf("download of %s: %s", rel.version, r ? err : "verified and unpacked");
    if (!r) upd_notice("%s %s is downloaded and checked - Settings > Help to install", game_product(), rel.version);
    return 0;
}

/* starts fn when no worker runs; 0 started */
static int upd_spawn(LPTHREAD_START_ROUTINE fn, void *arg) {
    if (g_worker) {
        if (WaitForSingleObject(g_worker, 0) != WAIT_OBJECT_0) return -1;
        CloseHandle(g_worker);
        g_worker = NULL;
    }
    g_worker = CreateThread(NULL, 0, fn, arg, 0, NULL);
    return g_worker ? 0 : -1;
}

/* the start-up work: clean-up after an update, a staged release, the daily check */
static DWORD WINAPI upd_startup_thread(LPVOID p) {
    int do_check = (int)(intptr_t)p;
    wchar_t upd[1100], f[1200];
    _snwprintf(upd, 1100, L"%ls\\update", g_root_w);
    upd[1099] = 0;
    /* the stub's verdict on the last update */
    _snwprintf(f, 1200, L"%ls\\result.txt", upd);
    f[1199] = 0;
    char *res = upd_read_w(f, 4096, NULL);
    if (res) {
        char *nl = strchr(res, '\n');
        if (nl) *nl = 0;
        const char *msg = nl ? nl + 1 : "";
        if (!strncmp(res, "ok ", 3)) upd_notice("Updated to %s %s", game_product(), res + 3);
        else upd_notice("The update did not install: %.180s (the game is unchanged; game\\logs\\update.log)", msg);
        upd_logf("last update: %s %s", res, msg);
        DeleteFileW(f);
        free(res);
    }
    /* backups of the previous version: this version started, so they go */
    _snwprintf(f, 1200, L"%ls\\backup", upd);
    for (int k = 0; k < 10 && upd_exists_w(f); k++) {
        if (!upd_rm_tree(f)) {
            upd_logf("removed the previous version's backup");
            break;
        }
        Sleep(1000);   /* the stub that started us may still be closing */
    }
    _snwprintf(f, 1200, L"%ls\\download", upd);
    upd_rm_tree(f);
    _snwprintf(f, 1200, L"%ls\\staging.part", upd);
    upd_rm_tree(f);
    /* a release downloaded earlier and not installed: ready again, if newer */
    _snwprintf(f, 1200, L"%ls\\staging\\.stillbleed-update", upd);
    char *mk = upd_read_w(f, 512, NULL);
    char ver[64] = "";
    if (mk) sscanf(mk, "%63s", ver);
    free(mk);
    _snwprintf(f, 1200, L"%ls\\staging", upd);
    if (ver[0] && upd_is_newer(ver, g_st.current) == 1 && !upd_check_staged(f, ver, NULL, 0)) {
        EnterCriticalSection(&g_lk);
        if (g_st.state == UPD_IDLE || g_st.state == UPD_CHECKING) {
            g_st.state = UPD_READY;
            snprintf(g_st.latest, sizeof g_st.latest, "%s", ver);
            snprintf(g_st.title, sizeof g_st.title, "%s %s", game_product(), ver);
            g_st.notes[0] = 0;
        }
        LeaveCriticalSection(&g_lk);
        upd_logf("%s %s is downloaded and ready to install", game_product(), ver);
        return 0;
    }
    for (int k = 0; k < 10 && upd_exists_w(f); k++) {
        if (!upd_rm_tree(f)) break;
        Sleep(1000);
    }
    if (do_check) upd_check_thread((LPVOID)0);
    return 0;
}

/* ------------------------------------------------------------ the API */

void updater_status(upd_status *out) {
    upd_init();
    EnterCriticalSection(&g_lk);
    *out = g_st;
    out->done = InterlockedCompareExchange64((volatile LONG64 *)&g_st.done, 0, 0);
    LeaveCriticalSection(&g_lk);
}

void updater_check(int manual) {
    upd_init();
    if (g_st.available != UPD_AV_OK) return;
    EnterCriticalSection(&g_lk);
    int st = g_st.state;
    int busy = st == UPD_CHECKING || st == UPD_DOWNLOADING || st == UPD_INSTALLING || st == UPD_READY;
    if (!busy && !upd_spawn(upd_check_thread, (void *)(intptr_t)manual)) {
        g_st.state = UPD_CHECKING;
        g_st.dismissed = 0;
        g_st.error[0] = 0;
    }
    LeaveCriticalSection(&g_lk);
}

void updater_download(void) {
    upd_init();
    EnterCriticalSection(&g_lk);
    if (g_st.state == UPD_AVAILABLE && !upd_spawn(upd_fetch_thread, NULL)) {
        g_st.state = UPD_DOWNLOADING;
        g_st.done = 0;
        g_st.total = g_rel.zip.size;
    }
    LeaveCriticalSection(&g_lk);
}

void updater_dismiss(int on) {
    upd_init();
    EnterCriticalSection(&g_lk);
    g_st.dismissed = on != 0;
    LeaveCriticalSection(&g_lk);
}

int updater_install(void) {
    upd_init();
    EnterCriticalSection(&g_lk);
    int st = g_st.state;
    LeaveCriticalSection(&g_lk);
    if (st != UPD_READY) return -1;
    wchar_t exe[1200], cwd[1100], cmd[4096], ws[64], wt[64];
    upd_names_w(ws, wt);
    _snwprintf(exe, 1200, L"%ls\\update\\staging\\%ls", g_root_w, ws);
    _snwprintf(cwd, 1100, L"%ls\\update", g_root_w);
    _snwprintf(cmd, 4096, L"\"%ls\" --apply-update --root \"%ls\" --wait-pid %lu", exe, g_root_w,
               (unsigned long)GetCurrentProcessId());
    exe[1199] = cwd[1099] = cmd[4095] = 0;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    /* out of a launcher's job when it allows that, so closing the game does not end it */
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_BREAKAWAY_FROM_JOB | CREATE_NEW_PROCESS_GROUP, NULL, cwd,
                             &si, &pi);
    if (!ok) ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, cwd, &si, &pi);
    if (!ok) {
        char e[200];
        snprintf(e, sizeof e, "The installer could not be started (error %lu)", (unsigned long)GetLastError());
        upd_set(UPD_FAILED, e);
        upd_logf("%s", e);
        return -1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    upd_set(UPD_INSTALLING, NULL);
    upd_logf("installing %s: the game closes, the release's %s (pid %lu) takes over", g_st.latest, game_stub_exe(),
             (unsigned long)pi.dwProcessId);
    return 0;
}

void updater_startup(void) {
    static int done;
    if (done) return;
    done = 1;
    upd_init();
    if (!g_root_w[0] || g_st.available == UPD_AV_DEV || g_st.available == UPD_AV_LAUNCHER) return;
    int64_t now = (int64_t)time(NULL);
    int due = g_hostopt.update_check && g_st.available == UPD_AV_OK &&
              (g_st.last_check <= 0 || now - g_st.last_check >= UPD_DAY || now < g_st.last_check);
    if (g_hostopt.update_check && !due) upd_logf("daily check: the last one was less than a day ago");
    EnterCriticalSection(&g_lk);
    if (!upd_spawn(upd_startup_thread, (void *)(intptr_t)due) && due) g_st.state = UPD_CHECKING;
    LeaveCriticalSection(&g_lk);
}

int updater_take_notice(char *out, size_t cap) {
    upd_init();
    EnterCriticalSection(&g_lk);
    int r = g_have_notice;
    if (r) snprintf(out, cap, "%s", g_notice);
    g_have_notice = 0;
    LeaveCriticalSection(&g_lk);
    return r;
}

int updater_first_launch_open(void) {
    if (hostopt_update_check_chosen()) return 0;
    upd_status s;
    updater_status(&s);
    /* a game not updated from inside (gamedesc.h update_repo ""): no
     * question about a check that could never run (g_repo is set now) */
    return s.available != UPD_AV_LAUNCHER && g_repo[0];
}

void updater_first_launch_choose(int on) {
    hostopt_update_check_set(on);
    fprintf(stderr, "[update] first launch: daily update check %s\n", on ? "on" : "off");
}
/* ------------------------------------------------------------ tests */
#ifdef STILLBLEED_UPDATER_TEST

int updater_test_check(const char *api_base, const char *repo, upd_release *rel, char *err, size_t cap) {
    upd_init();
    if (!api_base || strcmp(api_base, UPD_API)) {
        if (!upd_test_base_ok(api_base)) {
            snprintf(err, cap, "not a test origin: %s", api_base ? api_base : "(null)");
            return -1;
        }
        snprintf(g_test_base, sizeof g_test_base, "%s", api_base);
    }
    return upd_check_with(api_base, repo, rel, err, cap);
}

int updater_test_fetch(const char *api_base, const upd_release *rel, const char *root, char *err, size_t cap) {
    upd_init();
    if (api_base && strcmp(api_base, UPD_API)) {
        if (!upd_test_base_ok(api_base)) {
            snprintf(err, cap, "not a test origin");
            return -1;
        }
        snprintf(g_test_base, sizeof g_test_base, "%s", api_base);
    }
    wchar_t w[1024];
    upd_u2w(root, w, 1024);
    static volatile int64_t done;
    return upd_fetch_into(rel, w, &done, err, cap);
}

/* overlay screenshots: STILLBLEED_UPDATE_TEST_STATE=idle|available|downloading|ready|failed|uptodate
 * shows Settings > Help as an installed release in that state (no network) */
static void upd_test_state(void) {
    const char *s = getenv("STILLBLEED_UPDATE_TEST_STATE");
    if (!s || !*s) return;
    g_st.available = UPD_AV_OK;
    g_st.last_check = 1797500000;
    snprintf(g_st.latest, sizeof g_st.latest, "1.0.1");
    snprintf(g_st.title, sizeof g_st.title, "STILLBLEED 1.0.1");
    snprintf(g_st.notes, sizeof g_st.notes, "%s",
             "v1.0.1\n\nFixed\n\n- The attraction 6 boss: every ring dies in one hit with one-hit kills.\n"
             "- No hitch after closing Settings.\n- The mouse stays on the map.");
    if (!strcmp(s, "available")) g_st.state = UPD_AVAILABLE;
    else if (!strcmp(s, "downloading")) {
        g_st.state = UPD_DOWNLOADING;
        g_st.total = 15300000;
        g_st.done = 6120000;
    } else if (!strcmp(s, "ready")) g_st.state = UPD_READY;
    else if (!strcmp(s, "uptodate")) g_st.state = UPD_UP_TO_DATE;
    else if (!strcmp(s, "failed")) {
        g_st.state = UPD_FAILED;
        snprintf(g_st.error, sizeof g_st.error, "The check failed: could not reach GitHub (no network?)");
    } else g_st.state = UPD_IDLE;
}
#endif   /* STILLBLEED_UPDATER_TEST */

#else   /* not Windows: no updater */

void updater_init(void) {}
int updater_first_launch_open(void) { return !hostopt_update_check_chosen() && game_update_repo()[0]; }
void updater_first_launch_choose(int on) { hostopt_update_check_set(on); }
void updater_status(upd_status *out) {
    memset(out, 0, sizeof *out);
    out->available = UPD_AV_DEV;
    snprintf(out->current, sizeof out->current, "%s", stillbleed_version);
}
void updater_check(int manual) { (void)manual; }
void updater_download(void) {}
void updater_dismiss(int on) { (void)on; }
int updater_install(void) { return -1; }
void updater_startup(void) {}
int updater_take_notice(char *out, size_t cap) { (void)out; (void)cap; return 0; }
#ifdef STILLBLEED_UPDATER_TEST
int updater_test_check(const char *a, const char *r, upd_release *rel, char *err, size_t cap) {
    (void)a; (void)r; (void)rel;
    snprintf(err, cap, "no updater on this system");
    return -1;
}
int updater_test_fetch(const char *a, const upd_release *rel, const char *root, char *err, size_t cap) {
    (void)a; (void)rel; (void)root;
    snprintf(err, cap, "no updater on this system");
    return -1;
}
#endif
#endif
