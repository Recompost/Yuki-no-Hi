/* stillbleed-setup.exe: builds STILLBLEED from the player's own Illbleed disc.
 *
 *   stillbleed-setup --disc <image> --out <game dir> --cache <dir>
 *                    [--launcher] [--toolchain <dir|zip>] [--jobs N] [--fast]
 *                    [--update] [--update-check on|off]
 *   stillbleed-setup --make-manifest <image>      (release tooling: JSON on stdout)
 *
 * Steps (each skipped when its inputs are unchanged):
 *   1. verify    IP.BIN (product, version), then every file of the disc
 *                against expected.json (size + SHA-256), streamed from the
 *                image; 1ST_READ.BIN and MANATEE.DRV are kept in the work dir;
 *                the game's VMU save icon from 1ST_READ.BIN as work\icon\
 *                illbleed.ico (vmuicon.c; without it, the default icon)
 *   2. toolchain the pinned llvm-mingw, from --toolchain or the cache
 *   3. translate recomp.py + arm7_recomp.py with the bundled Python
 *   4. compile   the translated C against the prebuilt runtime (largest
 *                first, N jobs, content-hash object cache)
 *   5. link      with the shipped profile and ThinLTO (--fast: no LTO for the
 *                game's objects), and the icon as a resource (windres)
 *   6. check     the exe's SHA-256 against expected.json (a warning)
 *   7. boot      headless, FAST: the title at vblank 360 and the golden route
 *                (setup\bootcheck.txt: boot to the first controllable scene
 *                and a short walk); its guest-state hashes must match
 *                expected.json (a missing reference or a non-zero exit fails)
 *   8. install   atomically into --out; build.json and data\disc_image.txt
 *   9. cache     the build cache (about 435 MB: compiler, translated C,
 *                objects) is kept, or removed with --clear-cache or a "y"
 *                at the console's question (cacheclean.c: setup's own
 *                entries by name, never through a junction)
 *
 * Output: "progress <0..1> <label>" lines; "wrong-input disc <reason>" and a
 * non-zero exit for a disc that is not the supported one (RecompLauncher's
 * prepare contract).  Exit 0 ok, 1 error, 2 wrong disc.  Everything is logged
 * to <out>\logs\setup.log.
 *
 * Layout next to this exe (the release's setup\ folder): expected.json,
 * runtime\ (prebuilt runtime: lib\, include\, sh4rt_prebuilt.cmake),
 * translator\ (recomp\, config\), python\ (embeddable CPython),
 * game.profdata, defaults\illbleed.ini. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <urlmon.h>
#include <wininet.h>   /* DeleteUrlCacheEntryW */

#include "bugreport.h"   /* bugrep_redact_names (runtime/src/bugreport_fmt.c) */
#include "cacheclean.h"
#include "disc.h"
#include "discdata.h"
#include "discset.h"   /* the folders the game looks in for the other discs */
#include "util.h"
#include "vmuicon.h"
#include "miniz.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* the pinned toolchain: trimmed llvm-mingw 20261202 (UCRT, x86_64; no GPL tools) */
#define TOOLCHAIN_ID "llvm-mingw-20261202-ucrt-x86_64-trim1"
#define TOOLCHAIN_SHA256 "a704cbcbeea2232bfc6fa866f6da15f55ec7f0cb6250ebe5d4a799172be09a15"
#define TOOLCHAIN_ROOT "llvm-mingw-x64/"
/* The pinned zip, a release asset in its own public repository (tagged with
 * the toolchain's id, so no game release ever moves it); the release gate
 * downloads it and checks the SHA-256 (make_release --verify-toolchain-url).
 * --toolchain-url <url> overrides it (the release's reference build fetches
 * the pinned zip from a local HTTP server that way). */
#define TOOLCHAIN_AT(repo) "https://github.com/" repo "/releases/download/" TOOLCHAIN_ID "/" TOOLCHAIN_ID ".zip"
/* the product's own address first, then the one every release so far used:
 * the zip is the same and its SHA-256 is checked whichever served it */
static const char *const k_toolchain_urls[] = {TOOLCHAIN_AT(PRODUCT_TOOLCHAIN_REPO),
                                               TOOLCHAIN_AT("Recompost/stillbleed-toolchain")};

#define BOOT_VBLANK 360
#define EXIT_ERR 1
#define EXIT_DISC 2

static struct {
    char *disc, *out, *cache, *toolchain_arg, *toolchain_url;
    int launcher, jobs, fast, record;
    int update;         /* --update: the in-game updater's rebuild (no questions, no data rewrite) */
    int repair;         /* --repair: every disc's installed data hashed in full, not only the quick check (N11) */
    int upd_check;      /* --update-check: -1 not given (a console asks), 0 off, 1 on */
    char data_ok[65];   /* --update: the installed game data, checked once already (its SHA-256) */
    int cache_choice;   /* CACHE_ASK, CACHE_CLEAR (--clear-cache), CACHE_KEEP (--keep-cache) */
    int data_choice;    /* DATA_ASK, DATA_INSTALL (--install-data), DATA_INPLACE (--disc-in-place) */
    int cache_root_ours;   /* the cache folder itself may go once empty (cc_root_is_ours) */
    char *setup_dir, *work, *tc_dir, *tc_id;
    int tc_pinned;
    FILE *log;
    jval *expected;
    jval *prev_build;   /* the earlier build.json (the set's records), or NULL */
    const char *version;
    double t0;
} G;

/* ------------------------------------------------------------ output */

static double now_s(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* Everything written to setup.log and stdout goes through the bug report's
 * redaction (review H3): the user profile folder becomes %USERPROFILE% and the
 * user name as a folder %USERNAME%, so the log can be attached to a bug report
 * (and a launcher's copy of stdout says no more).  Child output (the
 * translator, the linker) is collected and redacted the same way. */
static bugrep_names g_names;
static char *read_text(const char *p);

/* s redacted, malloc'd */
static char *redact(const char *s) {
    size_t n = strlen(s), cap = n * 6 + 256;
    char *o = (char *)malloc(cap);
    if (!o) abort();
    bugrep_redact_names(s, &g_names, o, cap);
    return o;
}

static void log_raw(const char *s) {
    if (!G.log) return;
    char *r = redact(s);
    fputs(r, G.log);
    fflush(G.log);
    free(r);
}

static void out_line(const char *s) {
    char *r = redact(s);
    fputs(r, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    if (G.log) {
        fprintf(G.log, "[%7.1f] %s\n", now_s() - G.t0, r);
        fflush(G.log);
    }
    free(r);
}

/* an error line on stderr (or stdout), redacted like the log: a launcher
 * captures both and may attach them to a report (R3-8) */
static void err_to(FILE *f, const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    char *r = redact(s);
    fputs(r, f);
    fputc('\n', f);
    fflush(f);
    free(r);
}

static void logf_(const char *fmt, ...) {
    if (!G.log) return;
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = (char *)malloc(n > 0 ? (size_t)n + 1 : 1);
    if (!s) abort();
    if (n > 0) vsnprintf(s, (size_t)n + 1, fmt, ap2);
    else *s = 0;
    va_end(ap2);
    char *line = xprintf("[%7.1f] %s\n", now_s() - G.t0, s);
    log_raw(line);
    free(line);
    free(s);
}

static void progress(double f, const char *fmt, ...) {
    char lab[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lab, sizeof lab, fmt, ap);
    va_end(ap);
    char line[600];
    snprintf(line, sizeof line, "progress %.3f %s", f < 0 ? 0 : f > 1 ? 1 : f, lab);
    out_line(line);
}

static void say(const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    out_line(s);
}

static void fail(const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    char line[2100];
    snprintf(line, sizeof line, "error: %s", s);
    out_line(line);
    exit(EXIT_ERR);
}

/* a disc the player has to replace: the reason goes last, in plain words */
static void fail_disc(const char *fmt, ...) {
    char s[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    char line[2100];
    snprintf(line, sizeof line, "wrong-input disc %s", s);
    out_line(line);
    exit(EXIT_DISC);
}

/* ------------------------------------------------------------ small helpers */

static int hash_tree_add(sha256_ctx *c, const char *dir, const char *rel) {
    char *full = rel[0] ? path_join(dir, rel) : xstrdup(dir);
    char *pat = path_join(full, "*");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    /* sorted names: FindFirstFile order is not guaranteed */
    char **names = NULL;
    int n = 0, cap = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || !wcscmp(fd.cFileName, L"__pycache__"))
                continue;
            if (n == cap) { cap = cap ? cap * 2 : 64; names = (char **)realloc(names, sizeof(char *) * (size_t)cap); }
            names[n++] = w2u(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (strcmp(names[j], names[i]) < 0) { char *t = names[i]; names[i] = names[j]; names[j] = t; }
    for (int i = 0; i < n; i++) {
        char *r = rel[0] ? xprintf("%s/%s", rel, names[i]) : xstrdup(names[i]);
        char *p = path_join(dir, r);
        if (path_is_dir(p)) hash_tree_add(c, dir, r);
        else {
            char hx[65];
            if (sha256_file(p, hx) == 0) {
                sha256_update(c, r, strlen(r) + 1);
                sha256_update(c, hx, 64);
            }
        }
        free(p);
        free(r);
        free(names[i]);
    }
    free(names);
    free(full);
    return 0;
}

static void hash_tree(const char *dir, char hex[65]) {
    sha256_ctx c;
    sha256_init(&c);
    hash_tree_add(&c, dir, "");
    sha256_final(&c, hex);
}

/* file text, or NULL */
static char *read_text(const char *p) { return (char *)read_all(p, NULL); }

/* the value list of "set(NAME a b c)" in sh4rt_prebuilt.cmake */
static char *cmake_set(const char *text, const char *name) {
    char key[128];
    snprintf(key, sizeof key, "set(%s ", name);
    const char *p = strstr(text, key);
    if (!p) return xstrdup("");
    p += strlen(key);
    const char *e = strchr(p, ')');
    if (!e) return xstrdup("");
    char *v = (char *)malloc((size_t)(e - p) + 1);
    memcpy(v, p, (size_t)(e - p));
    v[e - p] = 0;
    /* strip quotes */
    char *w = v;
    for (char *r = v; *r; r++)
        if (*r != '"') *w++ = *r;
    *w = 0;
    return v;
}

/* sha256 of "path|size|mtime" for every file of the image (the sheet too) */
static void disc_fingerprint(discimg *d, const char *sheet, char hex[65]) {
    sbuf b = {0};
    sb_add(&b, "");
    char *abs = path_abs(sheet);
    sb_printf(&b, "%s|%lld|%lld\n", abs, (long long)file_size_u(abs), (long long)file_mtime_u(abs));
    free(abs);
    for (int i = 0; d && i < discimg_file_count(d); i++) {
        const char *p = discimg_file_path(d, i);
        sb_printf(&b, "%s|%lld|%lld\n", p, (long long)file_size_u(p), (long long)file_mtime_u(p));
    }
    sha256_mem(b.s, b.len, hex);
    sb_free(&b);
}

/* a stable key for expected.json's file list */
static void manifest_key(const jval *files, char hex[65]) {
    sbuf b = {0};
    sb_add(&b, "");
    for (int i = 0; files && i < files->n; i++) {
        const jval *f = &files->kids[i];
        sb_printf(&b, "%s|%.0f|%s\n", json_str(f, "path") ? json_str(f, "path") : "", json_num(f, "size", -1),
                  json_str(f, "sha256") ? json_str(f, "sha256") : "");
    }
    sha256_mem(b.s, b.len, hex);
    sb_free(&b);
}

/* ------------------------------------------------------------ manifest (release tooling) */

typedef struct { sha256_ctx sha; FILE *keep; } hash_job;

static int hash_cb(void *u, const uint8_t *p, size_t n) {
    hash_job *j = (hash_job *)u;
    sha256_update(&j->sha, p, n);
    if (j->keep && fwrite(p, 1, n, j->keep) != n) return 1;
    return 0;
}

static int make_manifest(const char *image) {
    char err[1200];
    discimg *d = discimg_open(image, err, sizeof err);
    if (!d) { err_to(stderr, "%s", err); return EXIT_DISC; }
    ip_info ip;
    if (disc_read_ip(d, &ip, err, sizeof err)) { err_to(stderr, "%s", err); return EXIT_DISC; }
    iso_file *f;
    int n;
    if (disc_list_files(d, &f, &n, err, sizeof err)) { err_to(stderr, "%s", err); return EXIT_DISC; }
    sbuf b = {0};
    sb_add(&b, "{\n  \"disc\": {\"product\": ");
    json_esc(&b, ip.product);
    sb_add(&b, ", \"version\": ");
    json_esc(&b, ip.version);
    sb_add(&b, ", \"date\": ");
    json_esc(&b, ip.date);
    sb_add(&b, ", \"area\": ");
    json_esc(&b, ip.area);
    sb_add(&b, ", \"title\": ");
    json_esc(&b, ip.title);
    sb_add(&b, ", \"device\": ");   /* "GD-ROMn/m": which disc of a set */
    json_esc(&b, ip.device);
    sb_add(&b, "},\n  \"files\": [\n");
    for (int i = 0; i < n; i++) {
        hash_job j = {0};
        sha256_init(&j.sha);
        if (disc_stream(d, &f[i], hash_cb, &j)) { err_to(stderr, "cannot read %s", f[i].path); return EXIT_DISC; }
        char hx[65];
        sha256_final(&j.sha, hx);
        sb_add(&b, "    {\"path\": ");
        json_esc(&b, f[i].path);
        sb_printf(&b, ", \"size\": %u, \"sha256\": \"%s\"}%s\n", f[i].size, hx, i + 1 < n ? "," : "");
    }
    sb_add(&b, "  ]\n}\n");
    fwrite(b.s, 1, b.len, stdout);
    sb_free(&b);
    disc_free_files(f, n);
    discimg_close(d);
    return 0;
}

/* ------------------------------------------------------------ step 1: verify */

/* The game this setup builds (expected.json; Illbleed when a key is absent):
 *   "game"          its name in messages ("Illbleed", "D2")
 *   "config"        the translator's config/<name>/ folder (recomp.py --game)
 *   "sound_driver"  the ARM7 sound driver's path on the disc (D2: DOLPHIN.DRV)
 * The boot file and the sound driver are kept in the work dir under their
 * file names. */
static const char *KEEP_FILES[2] = {"1ST_READ.BIN", "AMAZON/MANATEE.DRV"};
static const char *KEEP_NAMES[2] = {"1ST_READ.BIN", "MANATEE.DRV"};
static const char *g_game_name = PRODUCT_GAME;
static const char *g_game_config = NULL;

static void game_profile(void) {
    const char *name = json_str(G.expected, "game"), *cfg = json_str(G.expected, "config");
    const char *drv = json_str(G.expected, "sound_driver");
    if (name && *name) g_game_name = name;
    if (cfg && *cfg) g_game_config = cfg;
    if (drv && *drv) {
        KEEP_FILES[1] = drv;
        const char *b = strrchr(drv, '/');
        KEEP_NAMES[1] = b ? b + 1 : drv;
    }
}

static void identify(discimg *d) {
    char err[1200];
    ip_info ip;
    if (disc_read_ip(d, &ip, err, sizeof err)) fail_disc("%s", err);
    const jval *want = json_get(G.expected, "disc");
    const char *prod = json_str(want, "product"), *ver = json_str(want, "version");
    logf_("IP.BIN: %s | %s | %s | %s | area %s | %s", ip.hardware, ip.product, ip.version, ip.date, ip.area, ip.title);
    if (prod && strcmp(ip.product, prod))
        fail_disc("This disc is %s (%s %s), not %s for Dreamcast (USA, %s %s). " PRODUCT_NAME " needs "
                  "an image of the USA disc.", ip.title[0] ? ip.title : "another game", ip.product, ip.version,
                  g_game_name, prod, ver ? ver : "");
    if (ver && strcmp(ip.version, ver))
        fail_disc("This is %s %s %s; " PRODUCT_NAME " needs the USA release %s %s.", g_game_name, ip.product, ip.version,
                  prod ? prod : "", ver);
    /* a game on several discs ("disc": {"device": "GD-ROM1/4"}): the discs
     * share product and version; the setup builds from the one named (D2:
     * disc 1, whose boot file is the game; the others are only played) */
    const char *dev = json_str(want, "device");
    if (dev && *dev && !strstr(ip.device, dev)) {
        const char *n = strstr(ip.device, "GD-ROM");
        fail_disc("This is %s %s, but the setup needs %s %s: choose the image of %s.", g_game_name,
                  n ? n : (ip.device[0] ? ip.device : "another disc"), g_game_name, dev,
                  strchr(dev, '/') ? "that disc of the set" : "that disc");
    }
    say("Disc: %s %s %s (%s image)", ip.title, ip.product, ip.version, discimg_kind(d));
}

typedef struct { hash_job j; uint64_t done, total; double base, span; double last; const char *name; } vjob;

static int verify_cb(void *u, const uint8_t *p, size_t n) {
    vjob *v = (vjob *)u;
    int r = hash_cb(&v->j, p, n);
    v->done += n;
    double t = now_s();
    if (t - v->last > 0.5) {
        v->last = t;
        progress(v->base + v->span * (double)v->done / (double)(v->total ? v->total : 1),
                 "Checking your disc (%d%%)", (int)(100.0 * (double)v->done / (double)(v->total ? v->total : 1)));
    }
    return r;
}

/* checks every manifest file (full) or only the two build inputs; keeps
 * those two in the work dir when keep_inputs (a repair of the game data
 * builds nothing and needs no work dir) */
static void verify_files(discimg *d, int full, int keep_inputs, const jval *files) {
    char err[1200];
    iso_file *f;
    int n;
    if (disc_list_files(d, &f, &n, err, sizeof err)) fail_disc("%s", err);
    if (!files) files = json_get(G.expected, "files");   /* disc 1 (or the only disc) */
    if (!files || files->t != J_ARR || files->n == 0) fail("expected.json has no file list");
    /* "every file matches the original" (review round 1 low): the image holds
     * exactly the original's files, each once.  The list is sorted by path
     * (disc.c), so a name listed twice is a neighbour; with no duplicate on
     * either side and every expected file found, equal counts leave no extra
     * file. */
    for (int i = 1; i < n; i++)
        if (!_stricmp(f[i - 1].path, f[i].path))
            fail_disc("%s is listed twice in the image's file system: the image is damaged or modified. Make a new "
                      "image of your disc.", f[i].path);
    if (full) {
        for (int i = 0; i < files->n; i++)
            for (int k = i + 1; k < files->n && k < i + 2; k++) {
                const char *a = json_str(&files->kids[i], "path"), *b = json_str(&files->kids[k], "path");
                if (a && b && !_stricmp(a, b)) fail("expected.json lists %s twice", a);
            }
        if (n != files->n)
            fail_disc("The image has %d files, the original disc %d: the image is modified or not the original disc.",
                      n, files->n);
    }
    vjob v = {0};
    v.base = 0.02;
    v.span = 0.23;
    for (int i = 0; i < files->n; i++)
        if (full || !_stricmp(json_str(&files->kids[i], "path"), KEEP_FILES[0]) ||
            !_stricmp(json_str(&files->kids[i], "path"), KEEP_FILES[1]))
            v.total += (uint64_t)json_num(&files->kids[i], "size", 0);
    double t0 = now_s();
    for (int i = 0; i < files->n; i++) {
        const jval *e = &files->kids[i];
        const char *path = json_str(e, "path"), *sha = json_str(e, "sha256");
        double size = json_num(e, "size", -1);
        if (!path || !sha) fail("expected.json: a file entry without path or sha256");
        int keep = -1;
        for (int k = 0; k < 2; k++)
            if (!_stricmp(path, KEEP_FILES[k])) keep = k;
        if (!full && keep < 0) continue;
        if (!keep_inputs) keep = -1;
        const iso_file *df = disc_find(f, n, path);
        if (!df) fail_disc("%s is missing from the disc image: the image is incomplete or not the original disc.", path);
        if ((double)df->size != size)
            fail_disc("%s has the wrong size (%u bytes, the original has %.0f): the image is damaged or modified. "
                      "Make a new image of your disc.", path, df->size, size);
        char *tmp = NULL;
        memset(&v.j, 0, sizeof v.j);
        sha256_init(&v.j.sha);
        if (keep >= 0) {
            tmp = xprintf("%s\\%s.part", G.work, KEEP_NAMES[keep]);
            v.j.keep = ufopen(tmp, "wb");
            if (!v.j.keep) fail("cannot write %s", tmp);
        }
        int r = disc_stream(d, df, verify_cb, &v);
        if (v.j.keep) fclose(v.j.keep);
        char hx[65];
        sha256_final(&v.j.sha, hx);
        if (r) fail_disc("%s could not be read from the image (a read error or a truncated image).", path);
        if (_stricmp(hx, sha))
            fail_disc("%s does not match the original disc (SHA-256 %.16s..., expected %.16s...): the image is "
                      "damaged or modified. Make a new image of your disc.", path, hx, sha);
        if (tmp) {
            char *dst = xprintf("%s\\%s", G.work, KEEP_NAMES[keep]);
            if (move_replace(tmp, dst, 20)) fail("cannot write %s", dst);
            free(dst);
            free(tmp);
        }
    }
    logf_("verified %d files, %.0f MB in %.1f s", full ? files->n : 2, (double)v.done / 1e6, now_s() - t0);
    disc_free_files(f, n);
}

/* ------------------------------------------------------------ a game on several discs */

/* expected.json "set" (a game on several discs, D2: four): the other discs,
 *   [{"number": 2, "device": "GD-ROM2/4", "files": [...]}, ...]
 * Disc 1 is "disc" / "files" as for a game on one disc: the game is built
 * from it.  Every other disc is checked file by file against its own list
 * and installed as game data beside disc 1's (data\<PRODUCT_DATA_EXTRA>),
 * where the game finds the set by IP.BIN (runtime hle.c, the disc set).
 *
 * The images: every --disc / --discN given, and the .gdi/.cue/.chd in the
 * folders they are in and the folders next to those (one folder per disc,
 * as sets are often unpacked).  Each is placed by its IP.BIN's "GD-ROMn/m";
 * an image of another game given on the command line is refused. */
#define SET_MAX 8
static char *g_given[16];   /* the images given, in order */
static int g_ngiven;
static char *g_set[SET_MAX + 1];   /* [n]: the image of disc n, NULL not found */
static int g_set_total;            /* m: 1 for a game on one disc */

static const jval *set_entry(int n) {
    const jval *s = json_get(G.expected, "set");
    for (int i = 0; s && s->t == J_ARR && i < s->n; i++)
        if ((int)json_num(&s->kids[i], "number", 0) == n) return &s->kids[i];
    return NULL;
}

/* the disc number of an image of this game ("GD-ROMn/m"), 0 another game's,
 * -1 this game's without a number, -2 unreadable (a sheet whose tracks are
 * gone, a damaged file: code review D2-2 N4; why in rerr when given) */
static int set_number_err(const char *path, int *total, char *rerr, size_t rcap) {
    char err[1200];
    discimg *d = discimg_open(path, err, sizeof err);
    if (!d) {
        if (rerr) snprintf(rerr, rcap, "%s", err);
        return -2;
    }
    ip_info ip;
    int ok = disc_read_ip(d, &ip, err, sizeof err) == 0;
    discimg_close(d);
    if (!ok) {
        if (rerr) snprintf(rerr, rcap, "%s", err);
        return -2;
    }
    const jval *want = json_get(G.expected, "disc");
    const char *prod = json_str(want, "product"), *ver = json_str(want, "version");
    if ((prod && strcmp(ip.product, prod)) || (ver && strcmp(ip.version, ver))) return 0;
    const char *g = strstr(ip.device, "GD-ROM");
    if (!g || g[6] < '1' || g[6] > '9' || g[7] != '/' || g[8] < '1' || g[8] > '9') return -1;
    if (total) *total = g[8] - '0';
    return g[6] - '0';
}
static int set_number(const char *path, int *total) { return set_number_err(path, total, NULL, 0); }

static void set_consider(const char *path) {
    int m = 0, n = set_number(path, &m);
    if (n >= 1 && n <= SET_MAX && !g_set[n]) {
        g_set[n] = path_abs(path);
        logf_("disc set: disc %d of %d is %s", n, m, g_set[n]);
    }
}

static void set_scan_dir(const char *dir) {
    static const char *const kinds[] = {"*.gdi", "*.chd", "*.cue"};
    for (int k = 0; k < 3; k++) {
        char *pat = path_join(dir, kinds[k]);
        wchar_t *wp = u2w(pat);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wp, &fd);
        free(wp);
        free(pat);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            char *nm = w2u(fd.cFileName), *p = path_join(dir, nm);
            set_consider(p);
            free(p);
            free(nm);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

static int set_complete(void) {
    for (int i = 1; i <= g_set_total; i++)
        if (!g_set[i]) return 0;
    return 1;
}

/* fills g_set from the images given (and found next to them); G.disc
 * becomes disc 1's.  A game on one disc: G.disc as given. */
static void set_find(void) {
    const jval *s = json_get(G.expected, "set");
    g_set_total = s && s->t == J_ARR ? s->n + 1 : 1;
    if (g_set_total > SET_MAX) fail("expected.json: a set of %d discs", g_set_total);
    if (g_set_total == 1) {
        if (g_ngiven > 1) fail("%s is on one disc: give one --disc", g_game_name);
        return;
    }
    /* the last image given for a disc is the one used (code review D2-2 N11:
     * the setup window adds the player's later choice after the earlier
     * ones), and every image given comes before any folder's scan, a folder
     * given (--disc <folder>, in any order: code review D2-3 #6) or the
     * folders next to an image below */
    for (int k = 2 * g_ngiven - 1; k >= 0; k--) {   /* images (k >= g_ngiven), then folders */
        const int i = k % g_ngiven, folders = k < g_ngiven;
        char *a = path_abs(g_given[i]);
        if (!!path_is_dir(a) != folders) {
            free(a);
            continue;
        }
        if (folders) {
            set_scan_dir(a);
        } else {
            if (!path_exists(a)) { free(a); continue; }   /* disc 1 gone: the main flow says what is missing */
            char rerr[1200] = "";
            int n = set_number_err(a, NULL, rerr, sizeof rerr);
            if (n == -2) {
                /* code review D2-2 N4: a sheet whose track files were deleted
                 * (allowed once the game data is installed) is not another
                 * game's disc: the installed data stands in (disc 1: the main
                 * flow; discs 2..m: set_install), else the player is told */
                const char *gd = G.prev_build ? json_str(G.prev_build, "game_data") : NULL;
                if (gd && *gd) {
                    say("The disc image %s cannot be read (%s); the installed game data stands in for it", a, rerr);
                    free(a);
                    continue;
                }
                fail_disc("The disc image %s cannot be read (%s). If it is a .gdi or .cue sheet, its track files must "
                          "be beside it (tracks missing?).", a, rerr);
            }
            if (n == 0)
                fail_disc("%s is not a disc of %s (%s): choose the images of your %s discs.", a, g_game_name,
                          PRODUCT_DISC_DESC, g_game_name);
            if (n < 0) fail_disc("%s has no disc number in its IP.BIN: it is not a disc of the set.", a);
            set_consider(a);
        }
        free(a);
    }
    for (int i = 0; i < g_ngiven && !set_complete(); i++) {
        char *a = path_abs(g_given[i]);
        char *dir = path_is_dir(a) ? xstrdup(a) : path_dir(a);
        if (!path_is_dir(a)) set_scan_dir(dir);
        /* one folder per disc: the folders next to this one */
        char *parent = path_dir(dir);
        if (*parent && !set_complete()) {
            char *pat = path_join(parent, "*");
            wchar_t *wp = u2w(pat);
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(wp, &fd);
            free(wp);
            free(pat);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !discset_dir_scanned_w(fd.cFileName)) continue;
                    char *nm = w2u(fd.cFileName), *sub = path_join(parent, nm);
                    set_scan_dir(sub);
                    free(sub);
                    free(nm);
                } while (FindNextFileW(h, &fd) && !set_complete());
                FindClose(h);
            }
        }
        free(parent);
        free(dir);
        free(a);
    }
    if (g_set[1]) {
        free(G.disc);
        G.disc = xstrdup(g_set[1]);
    }
}

/* the set as found, for the log and the player: "1 found, 2 MISSING, ..." */
static void set_say(void) {
    if (g_set_total <= 1) return;
    sbuf b = {0};
    sb_add(&b, "");
    for (int i = 1; i <= g_set_total; i++) sb_printf(&b, "%s%d %s", i > 1 ? ", " : "", i, g_set[i] ? "found" : "MISSING");
    say("Disc set (%d discs): %s", g_set_total, b.s);
    sb_free(&b);
}

/* step 1d: discs 2..m checked and installed (or, reading in place, only
 * checked: the game finds them next to disc 1's image).  The installed data
 * of a disc whose image is gone is kept when it is the one recorded. */
/* fp / mkey: the image's fingerprint and its list's key when this run checked
 * it (or found it unchanged), "" otherwise; build.json keeps them per disc */
typedef struct { char sha[65]; int64_t size; int in_data, done; char fp[65], mkey[65]; } set_rec;
static int install_data(discimg *src, const char *data_final, int source_is_final, const char *prev_sha,
                        char sha_out[65], int64_t *size_out);
static int same_path(const char *a, const char *b);
static void delete_u(const char *p);
static set_rec g_setrec[SET_MAX + 1];
static int g_data_disc = 1;   /* the disc install_data is writing (the test hook) */

/* the installed game data of disc n: data\<PRODUCT_DATA_NAME> for disc 1,
 * data\<PRODUCT_DATA_EXTRA> for the others */
static char *set_data_path(int n) {
    if (n <= 1) return path_join(G.out, "data\\" PRODUCT_DATA_NAME);
    char *rel = xprintf("data\\" PRODUCT_DATA_EXTRA, n);
    char *p = path_join(G.out, rel);
    free(rel);
    return p;
}

/* Where the game finds the set (code review D2-2 N1).  The runtime (hle.c
 * discset_build) looks for discs 2..m only in the folder of the image named
 * in data\disc_image.txt and in the folders beside that folder; nothing
 * reads the per-disc paths in build.json.  So a set is either installed
 * whole (every disc's data side by side in data\) or read in place whole,
 * with every image there.  1 when image p is found from first so: in the
 * same folder, or in a folder beside it that the game looks in (discset.h:
 * not a folder whose name starts with '.'; code review D2-2b point 3). */
static int set_reachable(const char *first, const char *p) {
    char *d1 = path_dir(first), *dn = path_dir(p);
    int ok = same_path(d1, dn);
    if (!ok) {
        char *p1 = path_dir(d1), *pn = path_dir(dn);
        const char *base = strrchr(dn, '\\');
        if (!base) base = strrchr(dn, '/');
        base = base ? base + 1 : dn;
        ok = *p1 && *pn && same_path(p1, pn) && discset_dir_scanned(base);
        free(p1);
        free(pn);
    }
    free(d1);
    free(dn);
    return ok;
}

/* reading the set in place from disc 1's image first: the first disc whose
 * image is missing or where the game will not look, 0 when every one is */
static int set_inplace_bad(const char *first) {
    for (int n = 2; n <= g_set_total; n++)
        if (!g_set[n] || !set_reachable(first, g_set[n])) return n;
    return 0;
}

static void set_inplace_fail(const char *first, int n, const char *why) {
    if (!g_set[n])
        fail_disc("%sThe image of disc %d of %s is missing, so the set cannot be read in place. Put the images of all %d "
                  "discs in one folder (or one folder each, side by side) and run setup again.", why, n, g_game_name,
                  g_set_total);
    char *d1 = path_dir(first);
    fail_disc("%sDisc %d's image (%s) is not where %s looks for the other discs when it reads them in place: the folder "
              "of disc 1's image (%s) or a folder beside it. Put the images of all %d discs in one folder (or one folder "
              "each, side by side) and run setup again.", why, n, g_set[n], g_game_name, d1, g_set_total);
}

/* data\disc_image.txt: what the game reads.  The installed data: its name
 * (relative, so the game folder can move; discs 2..m are beside it).  Read
 * in place: disc 1's image, then for a set one line "disc<n>=<image>" per
 * other disc, the image setup checked (the player's choice), which the game
 * takes before its own folder scan (hle.c hle_find_disc / discset_build;
 * code review D2-3 #1: a scan could pick another image of that disc). */
static char *disc_image_txt(int use_data, const char *disc_abs) {
    if (use_data) return xstrdup(PRODUCT_DATA_NAME "\n");
    sbuf b = {0};
    sb_printf(&b, "%s\n", disc_abs);
    for (int n = 2; n <= g_set_total && n <= 9; n++)
        if (g_set[n]) sb_printf(&b, "disc%d=%s\n", n, g_set[n]);
    return b.s;
}

/* build.json's record of disc n of the set ("set": [{"number": n, ...}]), or NULL */
static const jval *set_prev(const jval *ps, int n) {
    const jval *pe = NULL;
    for (int i = 0; ps && ps->t == J_ARR && i < ps->n; i++)
        if ((int)json_num(&ps->kids[i], "number", 0) == n) pe = &ps->kids[i];
    return pe;
}

/* Code review D2-2 N11: a rerun does not hash discs 2..m's installed data in
 * full (about 3.6 GB for D2) when it is unchanged since setup wrote or last
 * checked it.  The quick check: the length and the last write time recorded
 * in build.json, and the file's header (its own CRCs, the file's length, the
 * track table) carrying the SHA-256 recorded.  Damage the time does not show
 * is still found: the game checks every chunk as it reads it and then sends
 * the player to <stub>.exe --setup, which runs setup with --repair (every
 * disc hashed in full).  1 when it passes; else 0, and why (logged). */
static int data_quick_ok(const char *p, const jval *pe, char *why, size_t cap) {
    const char *gs = pe ? json_str(pe, "game_data_sha256") : NULL, *gt = pe ? json_str(pe, "game_data_mtime") : NULL;
    const double gz = pe ? json_num(pe, "game_data_size", -1) : -1;
    char want[32];
    snprintf(want, sizeof want, "%lld", (long long)file_mtime_u(p));
    if (G.repair) snprintf(why, cap, "--repair: checked in full");
    else if (!gs || !*gs || !gt || !*gt) snprintf(why, cap, "no length and time recorded (an older setup)");
    else if (!(gz > 0 && (double)file_size_u(p) == gz)) snprintf(why, cap, "its length changed");
    else if (strcmp(gt, want)) snprintf(why, cap, "it was written since it was checked");
    else {
        discdata_header h;
        char err[400];
        if (discdata_read_header(p, &h, NULL, err, sizeof err)) {
            snprintf(why, cap, "its header: %s", err);
        } else {
            char hex[65];
            for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h.sha256[i]);
            if (_stricmp(hex, gs)) snprintf(why, cap, "its header has another SHA-256");
            else return 1;
        }
    }
    return 0;
}

/* 0 when every recorded set disc's installed data verifies (the length and
 * the SHA-256 in build.json, as disc 1's: code review D2-2 N2; unchanged by
 * the quick check above, or hashed in full); else bad[n] is set for each one
 * that does not, and their count returned.  *hashed: how many passed a full
 * hash (their records then take this run's times: g_setrec) */
typedef struct { const char *label; double last; } dprog;
static int data_progress(void *u, uint64_t done, uint64_t total);
static int set_check_installed(const jval *ps, int *bad, int *hashed) {
    int nbad = 0;
    *hashed = 0;
    for (int n = 2; n <= g_set_total; n++) {
        const jval *pe = NULL;
        for (int i = 0; ps && ps->t == J_ARR && i < ps->n; i++)
            if ((int)json_num(&ps->kids[i], "number", 0) == n) pe = &ps->kids[i];
        const char *gd = pe ? json_str(pe, "game_data") : NULL, *gs = pe ? json_str(pe, "game_data_sha256") : NULL;
        const double gz = pe ? json_num(pe, "game_data_size", -1) : -1;
        char *p = set_data_path(n);
        char why[1400] = "", sha[65] = "";
        if (!gd || !*gd || !gs || !*gs)
            snprintf(why, sizeof why, "it is not installed");
        else if (!path_exists(p))
            snprintf(why, sizeof why, "it is missing");
        else if (!(gz > 0 && (double)file_size_u(p) == gz))
            snprintf(why, sizeof why, "it has the wrong length (an interrupted copy?)");
        else if (data_quick_ok(p, pe, why, sizeof why)) {
            why[0] = 0;
            logf_("game data of disc %d: unchanged (length, time and header as recorded): not hashed again", n);
        } else {
            logf_("game data of disc %d: hashed in full (%s)", n, why);
            why[0] = 0;
            dprog pr = {"Checking the installed game data", 0};
            progress(0.25, "%s (disc %d)", pr.label, n);
            if (discdata_verify(p, data_progress, &pr, sha, why, sizeof why)) {
                if (!why[0]) snprintf(why, sizeof why, "it cannot be read");
            } else if (_stricmp(sha, gs)) {
                snprintf(why, sizeof why, "its SHA-256 is not the one recorded");
            } else {
                /* verified in full: recorded again with its time, so the next
                 * run's quick check can pass (an install from before N11) */
                set_rec *r = &g_setrec[n];
                snprintf(r->sha, sizeof r->sha, "%s", gs);
                r->size = file_size_u(p);
                const char *pf = json_str(pe, "disc_fingerprint"), *pm = json_str(pe, "manifest");
                snprintf(r->fp, sizeof r->fp, "%s", pf ? pf : "");
                snprintf(r->mkey, sizeof r->mkey, "%s", pm ? pm : "");
                r->in_data = r->done = 1;
                (*hashed)++;
            }
        }
        if (why[0]) {
            bad[n] = 1;
            nbad++;
            say("Game data of disc %d: %s", n, why);
        }
        free(p);
    }
    return nbad;
}

/* the set's discs marked in bad written again from their images (checked
 * first against their lists); a disc that cannot be is a failure: the set
 * must stay whole (N1) */
static void set_repair(const int *bad) {
    for (int n = 2; n <= g_set_total; n++) {
        if (!bad[n]) continue;
        if (!g_set[n])
            fail_disc("The installed game data of disc %d cannot be used, and its image was not found to repair it. "
                      "Put the images of all %d discs in one folder (or one folder each, side by side), choose disc 1's "
                      "and run setup again.", n, g_set_total);
        char err[1200];
        discimg *d = discimg_open(g_set[n], err, sizeof err);
        if (!d) fail_disc("The image of disc %d cannot be read: %s", n, err);
        say("Game data of disc %d: repairing it from %s (the game itself is unchanged: nothing is rebuilt)", n, g_set[n]);
        progress(0.25, "Checking disc %d of %d", n, g_set_total);
        verify_files(d, 1, 0, json_get(set_entry(n), "files"));
        disc_fingerprint(d, g_set[n], g_setrec[n].fp);
        manifest_key(json_get(set_entry(n), "files"), g_setrec[n].mkey);
        char *final = set_data_path(n);
        delete_u(final);   /* it failed its check: written anew */
        g_data_disc = n;
        g_setrec[n].in_data = install_data(d, final, 0, NULL, g_setrec[n].sha, &g_setrec[n].size);
        g_data_disc = 1;
        discimg_close(d);
        if (!g_setrec[n].in_data)
            fail_disc("The game data of disc %d could not be written again (see above). Free space on the drive of the "
                      "game folder and run setup again.", n);
        g_setrec[n].done = 1;
        free(final);
    }
}

/* the set's game data was installed before this run (code review D2-2b point
 * 2): a disc whose data cannot be written now fails setup and the other
 * discs' data is kept, rather than the whole set going in place and the good
 * data of the others being removed (the game cannot read a set that is part
 * installed, part in place: hle.c discset_build looks only beside disc 1's
 * data, or only beside its image) */
static int g_keep_set;

static void set_keep_fail(const char *why) {
    fail_disc("%sThe game data of the other discs is installed and is kept. Free space on the drive of the game folder "
              "and run setup again (or choose to read the disc images in place).", why);
}

/* discs 2..m: 1 when every one ends up in data\ (with use_data); once one
 * cannot be installed the rest are only checked, and the caller reads the
 * whole set in place (N1); with g_keep_set, setup fails there instead */
static int set_install(int use_data, const jval *prev_set) {
    int all = use_data;
    for (int n = 2; n <= g_set_total; n++) {
        const jval *e = set_entry(n);
        if (!e) fail("expected.json: the set has no disc %d", n);
        char *name = xprintf(PRODUCT_DATA_EXTRA, n);
        char *rel = xprintf("data\\%s", name);
        char *final = path_join(G.out, rel);
        const jval *pe = set_prev(prev_set, n);
        const char *prev_sha = pe ? json_str(pe, "game_data_sha256") : NULL;
        char qwhy[600] = "";
        /* N11: installed before and unchanged since (the quick check): kept
         * as it is, without reading the image or hashing the data again */
        if (use_data && all && prev_sha && *prev_sha && path_exists(final) && data_quick_ok(final, pe, qwhy, sizeof qwhy)) {
            say("Disc %d: the installed game data is unchanged since it was checked (length, time and header as "
                "recorded); kept", n);
            snprintf(g_setrec[n].sha, sizeof g_setrec[n].sha, "%s", prev_sha);
            g_setrec[n].size = file_size_u(final);
            const char *pf = json_str(pe, "disc_fingerprint"), *pm = json_str(pe, "manifest");
            snprintf(g_setrec[n].fp, sizeof g_setrec[n].fp, "%s", pf ? pf : "");
            snprintf(g_setrec[n].mkey, sizeof g_setrec[n].mkey, "%s", pm ? pm : "");
            g_setrec[n].in_data = g_setrec[n].done = 1;
            goto next;
        }
        if (use_data && prev_sha && *prev_sha && path_exists(final)) logf_("game data of disc %d: %s", n, qwhy);
        if (!g_set[n]) {
            /* no image: the data installed earlier, as recorded, stands in */
            char sha[65] = "", err[1400] = "";
            if (use_data && prev_sha && *prev_sha && path_exists(final) &&
                discdata_verify(final, NULL, NULL, sha, err, sizeof err) == 0 && !_stricmp(sha, prev_sha) &&
                set_number(final, NULL) == n) {
                say("Disc %d: no image given; the installed game data verifies, kept", n);
                memcpy(g_setrec[n].sha, sha, 65);
                g_setrec[n].size = file_size_u(final);
                g_setrec[n].in_data = g_setrec[n].done = 1;
                goto next;
            }
            fail_disc("The image of disc %d of %s is missing. Put the images of all %d discs in one folder (or one "
                      "folder each, side by side) and choose disc 1's.", n, g_game_name, g_set_total);
        }
        {
            char err[1200];
            discimg *d = discimg_open(g_set[n], err, sizeof err);
            if (!d) fail_disc("The image of disc %d cannot be read: %s", n, err);
            progress(0.25, "Checking disc %d of %d", n, g_set_total);
            say("Disc %d: %s (%s image)", n, g_set[n], discimg_kind(d));
            /* the image checked in full unless it is the one an earlier run
             * checked, unchanged (its files' paths, lengths and times: as disc
             * 1's "Disc already checked"), and not --repair */
            char fp[65], mkey[65];
            disc_fingerprint(d, g_set[n], fp);
            manifest_key(json_get(e, "files"), mkey);
            const char *pf = pe ? json_str(pe, "disc_fingerprint") : NULL, *pm = pe ? json_str(pe, "manifest") : NULL;
            if (!G.repair && pf && pm && !strcmp(pf, fp) && !strcmp(pm, mkey)) {
                say("Disc %d already checked (the same image, unchanged)", n);
            } else {
                verify_files(d, 1, 0, json_get(e, "files"));
                say("Disc %d checked: every file matches the original", n);
            }
            memcpy(g_setrec[n].fp, fp, sizeof fp);
            memcpy(g_setrec[n].mkey, mkey, sizeof mkey);
            if (use_data && all) {
                g_data_disc = n;
                g_setrec[n].in_data = install_data(d, final, 0, prev_sha, g_setrec[n].sha, &g_setrec[n].size);
                g_data_disc = 1;
                if (!g_setrec[n].in_data && g_keep_set) {
                    char *why = xprintf("The game data of disc %d could not be written (see above). ", n);
                    set_keep_fail(why);
                }
                if (!g_setrec[n].in_data) all = 0;   /* the rest only checked: the set is read in place */
            }
            g_setrec[n].done = 1;
            discimg_close(d);
        }
    next:
        free(final);
        free(rel);
        free(name);
    }
    return all;
}

/* ------------------------------------------------------------ step 2: toolchain */

static int tc_valid(const char *dir) {
    char *cc = xprintf("%s\\bin\\x86_64-w64-mingw32-clang.exe", dir);
    int ok = path_exists(cc);
    free(cc);
    return ok;
}

static void extract_zip(const char *zip, const char *dest_final) {
    char *tmp = xprintf("%s.tmp", dest_final);
    rm_rf(tmp);
    if (mkdir_p(tmp)) fail("cannot create %s", tmp);
    FILE *fz = ufopen(zip, "rb");
    if (!fz) fail("cannot open %s", zip);
    mz_zip_archive z;
    memset(&z, 0, sizeof z);
    if (!mz_zip_reader_init_cfile(&z, fz, 0, 0)) fail("%s is not a readable zip file", zip);
    mz_uint n = mz_zip_reader_get_num_files(&z);
    size_t rl = strlen(TOOLCHAIN_ROOT);
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st)) fail("%s: bad zip entry %u", zip, i);
        const char *name = st.m_filename;
        if (!strncmp(name, TOOLCHAIN_ROOT, rl)) name += rl;
        if (!*name || strstr(name, "..")) continue;
        char *rel = xstrdup(name);
        for (char *q = rel; *q; q++) if (*q == '/') *q = '\\';
        char *dst = path_join(tmp, rel);
        if (mz_zip_reader_is_file_a_directory(&z, i)) {
            mkdir_p(dst);
        } else {
            char *dd = path_dir(dst);
            mkdir_p(dd);
            free(dd);
            FILE *fo = ufopen(dst, "wb");
            if (!fo || !mz_zip_reader_extract_to_cfile(&z, i, fo, 0)) fail("cannot unpack %s", rel);
            fclose(fo);
        }
        if (i % 200 == 0) progress(0.27 + 0.05 * (double)i / (double)n, "Unpacking the compiler (%u of %u files)", i, n);
        free(dst);
        free(rel);
    }
    mz_zip_reader_end(&z);
    fclose(fz);
    char *mark = path_join(tmp, ".stillbleed-toolchain");
    write_all(mark, TOOLCHAIN_ID "\n", strlen(TOOLCHAIN_ID) + 1);
    free(mark);
    rm_rf(dest_final);
    if (move_replace(tmp, dest_final, 20)) fail("cannot move the compiler into %s", dest_final);
    free(tmp);
}

static void setup_toolchain(void) {
    char *cached = xprintf("%s\\toolchain\\%s", G.cache, TOOLCHAIN_ID);
    G.tc_id = xstrdup(TOOLCHAIN_ID);
    if (G.toolchain_arg && path_is_dir(G.toolchain_arg)) {
        if (!tc_valid(G.toolchain_arg)) fail("--toolchain %s has no bin\\x86_64-w64-mingw32-clang.exe", G.toolchain_arg);
        G.tc_dir = path_abs(G.toolchain_arg);
        char *mark = path_join(G.tc_dir, ".stillbleed-toolchain");
        char *id = read_text(mark);
        G.tc_pinned = id && !strncmp(id, TOOLCHAIN_ID, strlen(TOOLCHAIN_ID));
        if (!G.tc_pinned) {
            say("Using the compiler in %s as given (not the pinned %s: the exe hash is not compared)", G.tc_dir, TOOLCHAIN_ID);
            /* the object cache key names the compiler: objects from one
             * unpinned compiler must not be reused for another */
            sbuf k = {0};
            sb_add(&k, "");
            static const char *const tools[] = {"x86_64-w64-mingw32-clang.exe", "clang.exe", "ld.lld.exe", "lld.exe",
                                                NULL};
            for (int i = 0; tools[i]; i++) {
                char *tp = xprintf("%s\\bin\\%s", G.tc_dir, tools[i]), hx[65];
                if (sha256_file(tp, hx) == 0) sb_printf(&k, "%s %s\n", tools[i], hx);
                free(tp);
            }
            char kh[65];
            sha256_mem(k.s, k.len, kh);
            sb_free(&k);
            free(G.tc_id);
            G.tc_id = xprintf("custom-%.16s", kh);
        }
        free(id);
        free(mark);
        free(cached);
        return;
    }
    char *mark = path_join(cached, ".stillbleed-toolchain");
    if (tc_valid(cached) && path_exists(mark)) {
        G.tc_dir = cached;
        G.tc_pinned = 1;
        free(mark);
        logf_("compiler: %s (cached)", cached);
        return;
    }
    free(mark);
    char *zip = G.toolchain_arg ? path_abs(G.toolchain_arg) : NULL;
    if (!zip) {
        char *tcd = xprintf("%s\\toolchain", G.cache);
        mkdir_p(tcd);
        zip = xprintf("%s\\%s.zip", tcd, TOOLCHAIN_ID);
        free(tcd);
        if (!path_exists(zip)) {
            const char *url = G.toolchain_url ? G.toolchain_url : k_toolchain_urls[0];
            progress(0.26, "Downloading the compiler (about 86 MB, once)");
        again:
            logf_("downloading %s", url);
            char *part = xprintf("%s.part", zip);
            wchar_t *wu = u2w(url), *wp = u2w(part);
            /* URLDownloadToFile goes through the WinINet cache (review round
             * 1 low): a stale or damaged cached copy would be served again on
             * every retry, and a good one would leave a second 86 MB copy in
             * the user's Internet cache.  Drop the entry before and after. */
            DeleteUrlCacheEntryW(wu);
            HRESULT hr = URLDownloadToFileW(NULL, wu, wp, 0, NULL);
            DeleteUrlCacheEntryW(wu);
            free(wu);
            free(wp);
            if (hr != S_OK && url == k_toolchain_urls[0] && strcmp(url, k_toolchain_urls[1])) {
                logf_("no compiler there (error 0x%08lX)", (unsigned long)hr);
                url = k_toolchain_urls[1];
                free(part);
                goto again;
            }
            if (hr != S_OK || move_replace(part, zip, 5))
                fail("The compiler could not be downloaded from %s (error 0x%08lX). Check the internet connection "
                     "and try again, or pass --toolchain <folder or zip> with %s.", url, (unsigned long)hr,
                     TOOLCHAIN_ID);
            free(part);
        }
    }
    progress(0.26, "Checking the compiler download");
    char hx[65];
    if (sha256_file(zip, hx)) fail("cannot read %s", zip);
    if (_stricmp(hx, TOOLCHAIN_SHA256)) {
        if (!G.toolchain_arg) DeleteFileW(u2w(zip));   /* a bad download: fetch again next time */
        fail("%s is not the pinned compiler %s (SHA-256 %s, expected %s)", zip, TOOLCHAIN_ID, hx, TOOLCHAIN_SHA256);
    }
    extract_zip(zip, cached);
    if (!G.toolchain_arg) DeleteFileW(u2w(zip));   /* unpacked: the 86 MB zip is not needed */
    G.tc_dir = cached;
    G.tc_pinned = 1;
    free(zip);
}

/* ------------------------------------------------------------ steps 3-5 */

static char *tc_bin(const char *tool) { return xprintf("%s\\bin\\%s", G.tc_dir, tool); }

/* the last 8 KB of a child's output file, redacted, into setup.log.  The
 * whole text is redacted first and the cut starts at a line (review round 2
 * N10): cut first, a profile path split by the cut left a fragment with the
 * user name that no redaction rule recognises. */
static void log_file_tail(const char *p) {
    char *txt = read_text(p);
    if (!txt) return;
    char *r = redact(txt);
    free(txt);
    size_t n = strlen(r);
    const char *s = r;
    if (n > 8192) {
        s = r + n - 8192;
        const char *nl = strchr(s, '\n');
        s = nl ? nl + 1 : r + n;
    }
    char *head = xprintf("--- %s (%s) ---\n", p, n > 8192 ? "last 8 KB" : "all");
    log_raw(head);
    log_raw(s);
    log_raw("\n--- end ---\n");
    free(head);
    free(r);
}

/* runs one command to completion; output appended to the log */
static int run_logged(const char *cmd, const char *cwd, const char *env, const char *path_pre, int clean,
                      unsigned timeout_ms) {
    char *plus = xprintf("+ %s\n", cmd);
    log_raw(plus);
    free(plus);
    /* the child writes to its own file; its text joins the log redacted.  The
     * raw file lives in the cache's work folder, not beside setup.log, so a
     * setup closed mid-step leaves no unredacted output in game\logs (N10). */
    char *outp = xprintf("%s\\child-output.tmp", G.work);
    wchar_t *woutp = u2w(outp);
    DeleteFileW(woutp);
    child c;
    if (child_start(&c, cmd, cwd, env, path_pre, clean, outp, 0)) { free(woutp); free(outp); return -1; }
    unsigned long code = 1;
    if (child_wait(&c, timeout_ms, &code)) { child_kill(&c); code = 0xFFFF; }
    child_close(&c);
    char *txt = read_text(outp);
    if (txt) {
        log_raw(txt);
        if (*txt && txt[strlen(txt) - 1] != '\n') log_raw("\n");
        free(txt);
    }
    DeleteFileW(woutp);
    free(woutp);
    free(outp);
    return (int)code;
}

static void translate(const char *sha_boot, const char *sha_drv) {
    char *tdir = path_join(G.setup_dir, "translator");
    char *py = xprintf("%s\\python\\python.exe", G.setup_dir);
    if (!path_exists(py)) fail("the bundled Python is missing (%s)", py);
    char th[65], key[65];
    hash_tree(tdir, th);
    /* not the install path: moving the install keeps the translation */
    char *k = xprintf("translator %s|boot %s|drv %s", th, sha_boot, sha_drv);
    sha256_mem(k, strlen(k), key);
    free(k);
    char *gen = path_join(G.work, "gen"), *stamp = path_join(G.work, "gen.stamp");
    char *old = read_text(stamp);
    char *drvc = xprintf("%s\\arm7x\\arm7x_driver.c", G.work);
    if (old && !strncmp(old, key, 64) && path_exists(drvc) && path_is_dir(gen)) {
        progress(0.45, "Game code already translated");
        free(old);
        goto done;
    }
    free(old);
    {
        progress(0.33, "Translating the game's program to C");
        DeleteFileW(u2w(stamp));
        char *gnew = path_join(G.work, "gen.new");
        rm_rf(gnew);
        sbuf cmd = {0};
        arg_add(&cmd, py);
        arg_add(&cmd, "-I");   /* -I ignores PYTHON* variables: UTF-8 mode on the command line */
        arg_add(&cmd, "-X");
        arg_add(&cmd, "utf8");
        arg_add(&cmd, "-B");
        arg_add(&cmd, "recomp\\recomp.py");
        char *boot = path_join(G.work, "1ST_READ.BIN");
        arg_add(&cmd, boot);
        arg_add(&cmd, gnew);
        if (g_game_config) {   /* config/<game>/ instead of config/ */
            arg_add(&cmd, "--game");
            arg_add(&cmd, g_game_config);
        }
        double t = now_s();
        if (run_logged(cmd.s, tdir, "PYTHONDONTWRITEBYTECODE=1\0PYTHONUTF8=1\0", NULL, 1, 15 * 60 * 1000))
            fail("translating the game failed (see logs\\setup.log)");
        sb_free(&cmd);
        logf_("translate: %.1f s", now_s() - t);
        progress(0.43, "Translating the sound driver");
        char *a7 = path_join(G.work, "arm7x");
        mkdir_p(a7);
        char *drv = path_join(G.work, KEEP_NAMES[1]);
        char *a7e = g_game_config ? xprintf("config\\%s\\arm7_entries.txt", g_game_config)
                                  : xprintf("config\\arm7_entries.txt");
        arg_add(&cmd, py);
        arg_add(&cmd, "-I");   /* -I ignores PYTHON* variables: UTF-8 mode on the command line */
        arg_add(&cmd, "-X");
        arg_add(&cmd, "utf8");
        arg_add(&cmd, "-B");
        arg_add(&cmd, "recomp\\arm7_recomp.py");
        arg_add(&cmd, "--drv");
        arg_add(&cmd, drv);
        arg_add(&cmd, "--entries");
        arg_add(&cmd, a7e);
        arg_add(&cmd, "--out");
        arg_add(&cmd, drvc);
        if (run_logged(cmd.s, tdir, "PYTHONDONTWRITEBYTECODE=1\0PYTHONUTF8=1\0", NULL, 1, 15 * 60 * 1000))
            fail("translating the sound driver failed (see logs\\setup.log)");
        sb_free(&cmd);
        rm_rf(gen);
        if (move_replace(gnew, gen, 20)) fail("cannot move %s", gnew);
        write_atomic(stamp, key, 64);
        free(gnew);
        free(boot);
        free(a7);
        free(drv);
        free(a7e);
    }
done:
    free(drvc);
    free(gen);
    free(stamp);
    free(tdir);
    free(py);
}

typedef struct { char *src, *obj, *key; int64_t size; } cjob;

static int cmp_cjob(const void *a, const void *b) {
    int64_t x = ((const cjob *)a)->size, y = ((const cjob *)b)->size;
    return x < y ? 1 : x > y ? -1 : strcmp(((const cjob *)a)->src, ((const cjob *)b)->src);
}
static int cmp_cjob_name(const void *a, const void *b) {
    return strcmp(((const cjob *)a)->src, ((const cjob *)b)->src);
}

/* the compile command for one translated file (cwd = the work dir; relative
 * source paths keep the objects independent of where things are installed) */
static void compile_cmd(sbuf *cmd, const char *cc, const char *rtinc, const char *prof, const char *src,
                        const char *obj) {
    arg_add(cmd, cc);
    static const char *const flags[] = {
        "-D_CRT_SECURE_NO_WARNINGS", "-O2", "-DNDEBUG", "-std=c11", "-fno-strict-aliasing", "-ffp-contract=off",
        "-frounding-math", "-Wno-unused-label", "-Wno-unused-variable", "-Wno-unused-but-set-variable",
        "-Wno-unused-function", "-Wno-overriding-option",
        /* the bitcode records the compilation directory (the work folder:
         * "C:/Users/<name>/.../cache/work") next to the source name; "."
         * keeps objects, and so the exe, independent of where things are
         * installed (measured: every object differed between two installs) */
        "-ffile-compilation-dir=.", NULL};
    arg_add(cmd, "-Igen");
    arg_add(cmd, "-isystem");
    arg_add(cmd, rtinc);
    for (int i = 0; flags[i]; i++) arg_add(cmd, flags[i]);
    if (prof) {
        char *p = xprintf("-fprofile-instr-use=%s", prof);
        arg_add(cmd, p);
        free(p);
        arg_add(cmd, "-Wno-profile-instr-unprofiled");
        arg_add(cmd, "-Wno-profile-instr-out-of-date");
        arg_add(cmd, "-Wno-backend-plugin");
    }
    if (!G.fast) arg_add(cmd, "-flto=thin");
    arg_add(cmd, "-c");
    arg_add(cmd, src);
    arg_add(cmd, "-o");
    arg_add(cmd, obj);
}

static char *list_sources(cjob **out, int *nout) {
    cjob *v = NULL;
    int n = 0, cap = 0;
    char *gen = path_join(G.work, "gen");
    char *pat = path_join(gen, "*.c");
    wchar_t *wp = u2w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (n + 2 > cap) { cap = cap ? cap * 2 : 128; v = (cjob *)realloc(v, sizeof(cjob) * (size_t)cap); }
            char *nm = w2u(fd.cFileName);
            v[n].src = xprintf("gen\\%s", nm);
            v[n].size = ((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            v[n].obj = v[n].key = NULL;
            free(nm);
            n++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (n + 1 > cap) v = (cjob *)realloc(v, sizeof(cjob) * (size_t)(n + 1));
    v[n].src = xstrdup("arm7x\\arm7x_driver.c");
    char *a = path_join(G.work, v[n].src);
    v[n].size = file_size_u(a);
    v[n].obj = v[n].key = NULL;
    free(a);
    n++;
    *out = v;
    *nout = n;
    return gen;
}

/* ------------------------------------------------------------ the game's icon */

/* Step 1c: the game's VMU save icon from the verified boot file, as
 * <work>\icon\illbleed.ico (vmuicon.c).  Never fails the install: without
 * it the game has Windows' default icon, and the log says why.  Built on the
 * player's PC from their disc, like the code; never shipped. */
#define ICON_DIR "icon"
static void icon_prepare(const char *wboot) {
    char *dir = path_join(G.work, ICON_DIR);
    rm_rf(dir);   /* an earlier run's icon is never used for this one */
    size_t n = 0, off = 0;
    uint8_t *bin = read_all(wboot, &n);
    char why[300] = "";
    uint8_t *ico = NULL;
    size_t ilen = 0;
    size_t boff = 0;
    if (!bin) snprintf(why, sizeof why, "cannot read %s", wboot);
    else if (PRODUCT_ICON_VMS) {   /* (product.h) the icon from the save code's VMS description */
        if (vmuicon_locate_vms(bin, n, VMUICON_LOAD_ADDR, &off, &boff, why, sizeof why) == 0) {
            uint8_t icon[VMUICON_BYTES];   /* palette and frame 0 side by side, as vmuicon_make_ico takes them */
            memcpy(icon, bin + off, VMUICON_PAL_BYTES);
            memcpy(icon + VMUICON_PAL_BYTES, bin + boff, VMUICON_FRAME_BYTES);
            ico = vmuicon_make_ico(icon, 1, &ilen);
            if (!ico) snprintf(why, sizeof why, "the .ico could not be made (out of memory?)");
        }
    } else if (vmuicon_locate_name(bin, n, VMUICON_LOAD_ADDR, PRODUCT_SAVE_NAME, &off, why, sizeof why) == 0) {
        ico = vmuicon_make_ico(bin + off, 1, &ilen);   /* the game's save icon has one frame */
        if (!ico) snprintf(why, sizeof why, "the .ico could not be made (out of memory?)");
    }
    if (ico) {
        char *p = path_join(dir, "illbleed.ico");
        if (mkdir_p(dir) || write_all(p, ico, ilen)) snprintf(why, sizeof why, "cannot write %s", p);
        else if (PRODUCT_ICON_VMS)
            logf_("icon: the VMU save icon at 1ST_READ.BIN+0x%zX (palette) and +0x%zX (picture), %s (%zu bytes)", off, boff,
                  p, ilen);
        else logf_("icon: the VMU save icon at 1ST_READ.BIN+0x%zX, %s (%zu bytes)", off, p, ilen);
        free(p);
    }
    if (*why) logf_("icon: not used (%s); the game gets the default icon", why);
    free(ico);
    free(bin);
    free(dir);
}

/* Before the link: the .ico as a resource object (the toolchain's windres,
 * no preprocessor), "icon/illbleed_icon.o" relative to the work folder.
 * NULL (and a log line) without an icon or when it fails. */
static const char *icon_object(const char *tcbin) {
    char *dir = path_join(G.work, ICON_DIR), *ico = path_join(dir, "illbleed.ico");
    char *rc = path_join(dir, "illbleed_icon.rc"), *obj = path_join(dir, "illbleed_icon.o");
    const char *res = NULL;
    if (path_exists(ico)) {
        /* 101: runtime/src/pvr_display.c loads it for the window */
        static const char text[] = "101 ICON \"illbleed.ico\"\n";
        {
            wchar_t *wo = u2w(obj);
            DeleteFileW(wo);
            free(wo);
        }
        char *wr = tc_bin("x86_64-w64-mingw32-windres.exe");
        sbuf cmd = {0};
        arg_add(&cmd, wr);
        arg_add(&cmd, "--no-preprocess");
        arg_add(&cmd, "-O");
        arg_add(&cmd, "coff");
        arg_add(&cmd, "-i");
        arg_add(&cmd, "illbleed_icon.rc");
        arg_add(&cmd, "-o");
        arg_add(&cmd, "illbleed_icon.o");
        int code = -2;
        if (write_all(rc, text, sizeof text - 1)) logf_("icon: cannot write %s", rc);
        else code = run_logged(cmd.s, dir, NULL, tcbin, 1, 5 * 60 * 1000);
        if (code == 0 && path_exists(obj)) {
            res = "icon/illbleed_icon.o";
            logf_("icon: embedded (resource 101)");
        } else {
            logf_("icon: not used (the resource compiler failed: %d); the game gets the default icon", code);
            say("note: the game's icon could not be made; the game gets the default icon (see logs\\setup.log)");
        }
        sb_free(&cmd);
        free(wr);
    }
    free(dir);
    free(ico);
    free(rc);
    free(obj);
    return res;
}

static void compile_and_link(char *exe_out) {
    char *rt = path_join(G.setup_dir, "runtime");
    char *rtinc = path_join(rt, "include");
    char *prof = xprintf("%s\\game.profdata", G.setup_dir);
    if (!path_exists(prof)) { free(prof); prof = NULL; }
    char *cc = tc_bin("x86_64-w64-mingw32-clang.exe");
    char *tcbin = path_join(G.tc_dir, "bin");
    char *objdir = xprintf("%s\\obj", G.cache);
    mkdir_p(objdir);

    /* everything an object depends on besides its own source */
    /* an object depends on the runtime's headers and build settings, not on
     * its archives: an update that changes only runtime code just relinks */
    char rth[65], genh[65], profh[65] = "none", common[65];
    {
        char rti[65], rtp[65];
        hash_tree(rtinc, rti);
        char *pc = path_join(rt, "sh4rt_prebuilt.cmake");
        if (sha256_file(pc, rtp)) strcpy(rtp, "none");
        free(pc);
        char *k2 = xprintf("include %s|prebuilt %s", rti, rtp);
        sha256_mem(k2, strlen(k2), rth);
        free(k2);
    }
    {
        sha256_ctx c;
        sha256_init(&c);
        char *gen = path_join(G.work, "gen"), *pat = path_join(gen, "*.h");
        wchar_t *wp = u2w(pat);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wp, &fd);
        char **hs = NULL;
        int hn = 0;
        if (h != INVALID_HANDLE_VALUE) {
            do { hs = (char **)realloc(hs, sizeof(char *) * (size_t)(hn + 1)); hs[hn++] = w2u(fd.cFileName); }
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        for (int i = 0; i < hn; i++)
            for (int j = i + 1; j < hn; j++)
                if (strcmp(hs[j], hs[i]) < 0) { char *t = hs[i]; hs[i] = hs[j]; hs[j] = t; }
        for (int i = 0; i < hn; i++) {
            char *p = path_join(gen, hs[i]), hx[65];
            sha256_file(p, hx);
            sha256_update(&c, hs[i], strlen(hs[i]) + 1);
            sha256_update(&c, hx, 64);
            free(p);
            free(hs[i]);
        }
        free(hs);
        free(wp);
        free(pat);
        free(gen);
        sha256_final(&c, genh);
    }
    if (prof) sha256_file(prof, profh);
    char *ck = xprintf("tc %s|rt %s|genh %s|prof %s|fast %d", G.tc_id, rth, genh, profh, G.fast);
    sha256_mem(ck, strlen(ck), common);
    free(ck);

    cjob *jobs;
    int n;
    char *gen = list_sources(&jobs, &n);
    int64_t total = 0, done_bytes = 0;
    int cached = 0;
    for (int i = 0; i < n; i++) {
        char *src = path_join(G.work, jobs[i].src), hx[65];
        if (sha256_file(src, hx)) fail("cannot read %s", src);
        sbuf cmd = {0};
        compile_cmd(&cmd, "clang", "RT", prof ? "PROF" : NULL, jobs[i].src, "OBJ");
        char *k = xprintf("%s|%s|%s", common, hx, cmd.s), key[65];
        sha256_mem(k, strlen(k), key);
        free(k);
        sb_free(&cmd);
        jobs[i].key = xstrdup(key);
        jobs[i].obj = xprintf("%s\\%s.o", objdir, key);
        total += jobs[i].size;
        free(src);
    }
    qsort(jobs, (size_t)n, sizeof *jobs, cmp_cjob);

    /* compile what the cache does not have, largest first */
    progress(0.45, "Compiling the game");
    double t = now_s();
    child *running = (child *)calloc((size_t)G.jobs, sizeof(child));
    int *slot_job = (int *)calloc((size_t)G.jobs, sizeof(int));
    int next = 0, active = 0, failed = 0;
    for (;;) {
        while (!failed && active < G.jobs && next < n) {
            cjob *j = &jobs[next];
            if (path_exists(j->obj)) {
                cached++;
                done_bytes += j->size;
                next++;
                continue;
            }
            int s = 0;
            while (running[s].proc) s++;
            char *tmpobj = xprintf("%s.%lu.tmp", j->obj, GetCurrentProcessId());
            sbuf cmd = {0};
            compile_cmd(&cmd, cc, rtinc, prof, j->src, tmpobj);
            {
                char *plus = xprintf("+ %s\n", cmd.s);
                log_raw(plus);
                free(plus);
            }
            char *logp = xprintf("%s\\compile-%d.log", G.work, s);   /* raw: in the cache, not game\logs (N10) */
            if (child_start(&running[s], cmd.s, G.work, NULL, tcbin, 1, logp, 0)) fail("cannot start the compiler");
            free(logp);
            free(tmpobj);
            sb_free(&cmd);
            slot_job[s] = next++;
            active++;
        }
        if (!active) break;
        HANDLE hs[64];
        int map[64], k = 0;
        for (int s = 0; s < G.jobs; s++)
            if (running[s].proc) { hs[k] = running[s].proc; map[k++] = s; }
        DWORD w = WaitForMultipleObjects((DWORD)k, hs, FALSE, INFINITE);
        int s = map[w - WAIT_OBJECT_0];
        unsigned long code = 1;
        child_wait(&running[s], 0, &code);
        child_close(&running[s]);
        active--;
        cjob *j = &jobs[slot_job[s]];
        char *tmpobj = xprintf("%s.%lu.tmp", j->obj, GetCurrentProcessId());
        char *logp = xprintf("%s\\compile-%d.log", G.work, s);
        if (code) {
            char *txt = read_text(logp);
            logf_("compile %s failed (%lu):\n%s", j->src, code, txt ? txt : "");
            free(txt);
            failed = 1;
        } else if (move_replace(tmpobj, j->obj, 20)) {
            failed = 1;
        }
        DeleteFileW(u2w(logp));
        free(logp);
        free(tmpobj);
        done_bytes += j->size;
        progress(0.45 + 0.40 * (double)done_bytes / (double)(total ? total : 1), "Compiling the game (%d%%)",
                 (int)(100.0 * (double)done_bytes / (double)(total ? total : 1)));
    }
    free(running);
    free(slot_job);
    if (failed) fail("compiling the game failed (see logs\\setup.log)");
    logf_("compile: %d files (%d from the cache) in %.1f s, -j%d", n, cached, now_s() - t, G.jobs);

    /* link */
    progress(0.86, "Linking");
    t = now_s();
    char *pre = path_join(rt, "sh4rt_prebuilt.cmake");
    char *pretext = read_text(pre);
    if (!pretext) fail("the prebuilt runtime is missing (%s)", pre);
    char *syslibs = cmake_set(pretext, "SH4RT_PREBUILT_SYSLIBS");
    char *ovlibs = cmake_set(pretext, "SH4RT_PREBUILT_OVERLAY_SYSLIBS");
    char *rtlto = cmake_set(pretext, "SH4RT_PREBUILT_LTO");
    qsort(jobs, (size_t)n, sizeof *jobs, cmp_cjob_name);
    /* Every input by a path relative to the work folder (the archives copied
     * into work\rt): ThinLTO names archive members by their path, and those
     * names reach the output, so absolute paths would make the exe depend on
     * where the release and the cache are. */
    char *rtw = path_join(G.work, "rt");
    mkdir_p(rtw);
    /* game_manifest.o: the UTF-8 process code page manifest (review M2) */
    const char *libs[5] = {"libsh4rt_main.a", "libsh4rt.a", "libgame_overlay.a", "game_manifest.o", NULL};
    for (int i = 0; libs[i]; i++) {
        char *from = xprintf("%s\\lib\\%s", rt, libs[i]), *to = path_join(rtw, libs[i]);
        if (copy_file_u(from, to)) fail("cannot copy %s to %s", from, to);
        free(from);
        free(to);
    }
    free(rtw);
    sbuf rsp = {0};
    sb_add(&rsp, "");
    for (int i = 0; i < n; i++) sb_printf(&rsp, "\"../obj/%s.o\"\n", jobs[i].key);
    sb_add(&rsp, "\"rt/game_manifest.o\"\n\"rt/libsh4rt_main.a\"\n\"rt/libsh4rt.a\"\n");
    {
        const char *icon = icon_object(tcbin);
        if (icon) sb_printf(&rsp, "\"%s\"\n", icon);
    }
    for (char *tok = strtok(syslibs, " \t\r\n"); tok; tok = strtok(NULL, " \t\r\n")) sb_printf(&rsp, "-l%s\n", tok);
    sb_add(&rsp, "\"rt/libgame_overlay.a\"\n");
    for (char *tok = strtok(ovlibs, " \t\r\n"); tok; tok = strtok(NULL, " \t\r\n")) sb_printf(&rsp, "-l%s\n", tok);
    char *rspp = path_join(G.work, "link.rsp");
    write_all(rspp, rsp.s, rsp.len);
    sb_free(&rsp);
    /* <cache>\obj must be <work>\..\obj for the relative object paths */
    {
        char *wobj = xprintf("%s\\..\\obj", G.work);
        char *a1 = path_abs(wobj), *a2 = path_abs(objdir);
        if (_stricmp(a1, a2)) fail("internal: the object cache %s is not next to the work folder %s", objdir, G.work);
        free(wobj);
        free(a1);
        free(a2);
    }
    sbuf cmd = {0};
    char *cxx = tc_bin("x86_64-w64-mingw32-clang++.exe");   /* the overlay is C++: libc++ */
    arg_add(&cmd, cxx);
    free(cxx);
    arg_add(&cmd, "-O2");
    arg_add(&cmd, "-static");
    arg_add(&cmd, "-Wl,--no-insert-timestamp");
    int lto = !G.fast || !strcmp(rtlto, "ON");
    if (lto) {
        arg_add(&cmd, "-flto=thin");
        char *j = xprintf("-Wl,--thinlto-jobs=%d", G.jobs);
        arg_add(&cmd, j);
        free(j);
        /* The output is the same for any --thinlto-jobs (each module's
         * code is generated on its own; tested -j2/-j4).  No
         * --thinlto-cache-dir: a first build has nothing cached anyway, and
         * it was seen to change the .text layout (before the twin-name fix
         * below; not retested).  Reproducible: no two functions of the
         * game may share a name, because ld.lld 23's call-graph sort keys
         * its order by name (make_release fails a release that has twins;
         * docs/DEVELOPING.md "Reproducible builds"). */
    }
    arg_add(&cmd, "@link.rsp");
    arg_add(&cmd, "-o");
    arg_add(&cmd, PRODUCT_GAME_EXE);
    {
        char *expect = path_join(G.work, PRODUCT_GAME_EXE);
        if (_stricmp(expect, exe_out)) fail("internal: link output %s", exe_out);
        free(expect);
    }
    DeleteFileW(u2w(exe_out));
    if (run_logged(cmd.s, G.work, NULL, tcbin, 1, 30 * 60 * 1000) || !path_exists(exe_out))
        fail("linking the game failed (see logs\\setup.log)");
    sb_free(&cmd);
    logf_("link: %.1f s (%s)", now_s() - t, lto ? "ThinLTO" : "no LTO");
    /* keep only this build's objects: older releases' would pile up.  Only
     * files named like our objects (<64 hex>.o, <64 hex>.o.<pid>.tmp) are
     * touched, whatever else a --cache folder holds. */
    {
        char *pat = path_join(objdir, "*");
        wchar_t *wp = u2w(pat);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wp, &fd);
        int pruned = 0;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                char *nm = w2u(fd.cFileName);
                int keep = !cc_is_obj_name(nm);
                for (int i = 0; i < n && !keep; i++) {
                    size_t kl = strlen(jobs[i].key);
                    keep = !strncmp(nm, jobs[i].key, kl) && !strcmp(nm + kl, ".o");
                }
                if (!keep) {
                    char *full = path_join(objdir, nm);
                    wchar_t *wf = u2w(full);
                    pruned += DeleteFileW(wf) != 0;
                    free(wf);
                    free(full);
                }
                free(nm);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        free(wp);
        free(pat);
        if (pruned) logf_("object cache: %d old object(s) removed", pruned);
    }
    for (int i = 0; i < n; i++) { free(jobs[i].src); free(jobs[i].obj); free(jobs[i].key); }
    free(jobs);
    free(gen);
    free(rspp);
    free(pre);
    free(pretext);
    free(syslibs);
    free(ovlibs);
    free(rtlto);
    free(rt);
    free(rtinc);
    free(prof);
    free(cc);
    free(tcbin);
    free(objdir);
}

/* ------------------------------------------------------------ step 9: pipelines */

/* The installed game builds every Vulkan pipeline its renderer can use into
 * its pipeline cache, beside it (`<game exe> --build-pipelines`: pvr.h
 * pvr_vk_build_pipelines; no game runs), so a fresh install's first play
 * builds none in a frame: without this step Yuki no Hi 0.5.8's fresh test
 * install's gate had first-use builds of 474 and 101 ms.  The MSAA
 * ones at msaa4, the Enhanced preset's.  Headless on the player's GPU; about
 * 3 s compiled from nothing (RTX 3070), well under a second when the driver
 * has them already.  Another GPU or driver later only drops the file's
 * driver data: the game keeps its list and builds it again at start, off the
 * emulation thread.  Never fails the install (no Vulkan: the game builds
 * them as it meets them, as before). */
static void build_pipelines(const char *exe) {
    double t = now_s();
    char *cache = path_join(G.out, PRODUCT_PIPELINES);
    if (strcmp(PRODUCT_PIPELINES, PRODUCT_FIRST_PIPELINES) && !path_exists(cache)) {
        /* the list of the install's earlier name: what this player's game has met */
        char *old = path_join(G.out, PRODUCT_FIRST_PIPELINES);
        if (path_exists(old)) copy_file_u(old, cache);
        free(old);
    }
    char *outp = xprintf("%s\\child-output.tmp", G.work);
    wchar_t *woutp = u2w(outp);
    DeleteFileW(woutp);
    sbuf env = {0};
    sb_printf(&env, "ILLBLEED_WINDOW=0%cILLBLEED_AUDIO=null%cILLBLEED_INI=none%cILLBLEED_AA=msaa4%c"
                    "ILLBLEED_PIPELINE_CACHE=%s%c",
              0, 0, 0, 0, cache, 0);
    sb_addn(&env, "\0", 1);
    sbuf cmd = {0};
    arg_add(&cmd, exe);
    sb_add(&cmd, " --build-pipelines");
    {
        char *plus = xprintf("+ %s\n", cmd.s);
        log_raw(plus);
        free(plus);
    }
    child c;
    unsigned long code = 0xFFFF;
    if (!child_start(&c, cmd.s, G.out, env.s, NULL, 2, outp, 0)) {
        if (child_wait(&c, 120000u, &code)) {
            child_kill(&c);
            code = 0xFFFF;
        }
        child_close(&c);
    }
    char *txt = read_text(outp);
    const char *sum = txt ? strstr(txt, "[vk] --build-pipelines: ") : NULL;
    if (sum) {
        sum += strlen("[vk] --build-pipelines: ");
        char *line = xprintf("%.*s", (int)strcspn(sum, "\r\n"), sum), *r = redact(line);   /* the cache's path */
        logf_("pipelines step: exit %lu, %.1f s: %s", code, now_s() - t, r);
        free(r);
        free(line);
    } else logf_("pipelines step: exit %lu, %.1f s (no summary)", code, now_s() - t);
    if (code != 0) log_file_tail(outp);
    free(txt);
    DeleteFileW(woutp);
    free(woutp);
    free(outp);
    free(cache);
    sb_free(&env);
    sb_free(&cmd);
}

/* ------------------------------------------------------------ step 7: boot check */

/* Step 7 runs the built game headless with a fixed clock and compares guest-
 * state hashes with the reference build's (expected.json "boot_check"): the
 * title screen at vblank 360 and, when the release ships a route script
 * ("script", setup\bootcheck.txt: the golden route of tools/golden.py, boot
 * to the first controllable scene and a short walk), every `hash` checkpoint
 * along it.  The result is "<label> cyc=... mmio=..." per checkpoint, joined
 * by " | ".  A non-zero exit, a missing checkpoint or a missing reference
 * (unless --record-reference) fails the install.  A longer route says how
 * far it runs: "exit_vblanks" (default 6000, Illbleed's route) and
 * "timeout_s" (default 180; D2's route to the cabin runs about 38100 vblanks). */
static void boot_check(const char *exe, const char *boot_bin, const char *disc_abs, const char *dir_in,
                       char *hash_out, size_t cap) {
    progress(0.93, "Starting the game once to check it (no window)");
    char *dir = xstrdup(dir_in);
    rm_rf(dir);
    mkdir_p(dir);
    char *hashf = path_join(dir, "hash.txt");
    const jval *bc = json_get(G.expected, "boot_check");
    const char *script_name = json_str(bc, "script");
    int exit_v = (int)json_num(bc, "exit_vblanks", 6000), limit_s = (int)json_num(bc, "timeout_s", 180);
    char *script = NULL;
    if (script_name) {
        script = path_join(G.setup_dir, script_name);
        if (!path_exists(script)) fail("the boot check's route %s is missing from the setup folder", script);
    }
    sbuf env = {0};
    sb_printf(&env, "ILLBLEED_WINDOW=0%cILLBLEED_AUDIO=null%cILLBLEED_FAST=1%cILLBLEED_INI=none%c"
                    "ILLBLEED_RTC=1000000000%cILLBLEED_VMU=%s\\vmu.bin%cILLBLEED_LOG=%s\\log.txt%c"
                    "ILLBLEED_HASH_AT=%d%cILLBLEED_HASH_OUT=%s%cILLBLEED_EXIT_AFTER_VBLANKS=%d%c"
                    "ILLBLEED_GDI=%s%cILLBLEED_SAVESTATE_DIR=%s%cILLBLEED_BUGREPORT_DIR=%s%c",
              0, 0, 0, 0, 0, dir, 0, dir, 0, BOOT_VBLANK, 0, hashf, 0, script ? exit_v : BOOT_VBLANK + 5, 0, disc_abs, 0,
              dir, 0, dir, 0);
    if (script) sb_printf(&env, "ILLBLEED_INPUT_SCRIPT=%s%c", script, 0);
    {   /* the route's own settings ("env": {"ILLBLEED_X": "v"}; D2: the cutscene fast-forward off, as golden) */
        const jval *ev = json_get(bc, "env");
        for (int i = 0; ev && ev->t == J_OBJ && i < ev->n; i++)
            if (ev->kids[i].key && ev->kids[i].t == J_STR && !strncmp(ev->kids[i].key, "ILLBLEED_", 9))
                sb_printf(&env, "%s=%s%c", ev->kids[i].key, ev->kids[i].str, 0);
    }
    sb_addn(&env, "\0", 1);
    sbuf cmd = {0};
    arg_add(&cmd, exe);
    char *boot = xstrdup(boot_bin);
    arg_add(&cmd, boot);
    arg_add(&cmd, disc_abs);
    double t = now_s();
    {
        char *plus = xprintf("+ %s\n", cmd.s);
        log_raw(plus);
        free(plus);
    }
    child c;
    char *outp = path_join(dir, "stderr.txt");
    if (child_start(&c, cmd.s, dir, env.s, NULL, 2, outp, 0)) fail("cannot start the built game");
    unsigned long code = 1;
    if (child_wait(&c, (unsigned)limit_s * 1000u, &code)) {
        child_kill(&c);
        child_close(&c);
        log_file_tail(outp);
        fail("the built game did not finish its headless check (%s) within %d s (see %s)",
             script ? "the boot route" : "the title screen", limit_s, outp);
    }
    child_close(&c);
    char *h = read_text(hashf);
    sbuf hs = {0};
    sb_add(&hs, "");
    int nck = 0;
    /* "[hash] <label> v=<n> cyc=... ram=... fb=..." -> "<label> cyc=... mmio=..." (fb, the rendered
     * picture, depends on the renderer) */
    for (char *ln = h; ln && *ln;) {
        char *end = ln + strcspn(ln, "\r\n");
        if (!strncmp(ln, "[hash] ", 7)) {
            char *lab = ln + 7, *labe = lab + strcspn(lab, " \r\n");
            char *p = strstr(ln, "cyc=");
            if (p && p < end) {
                char *e = strstr(p, " fb=");
                if (!e || e > end) e = end;
                sb_printf(&hs, "%s%.*s %.*s", nck ? " | " : "", (int)(labe - lab), lab, (int)(e - p), p);
                nck++;
            }
        }
        ln = end + strspn(end, "\r\n");
    }
    free(h);
    snprintf(hash_out, cap, "%s", hs.s);
    if (hs.len >= cap) hash_out[0] = 0;   /* never compare a truncated record */
    sb_free(&hs);
    logf_("boot check: exit %lu, %.1f s, %d checkpoint(s): %s", code, now_s() - t, nck,
          hash_out[0] ? hash_out : "(no hash)");
    if (code != 0 || !hash_out[0] || nck < (script ? 2 : 1)) log_file_tail(outp);
    if (code != 0)
        fail("the built game stopped with exit code %lu during the headless check (see %s)", code, outp);
    if (!hash_out[0] || nck < (script ? 2 : 1))
        fail("the built game did not reach the boot check's checkpoints (%d reached; see %s)", nck, outp);
    const char *want = json_str(bc, "hash");
    if (want && strcmp(want, hash_out)) {
        logf_("boot check: expected %s", want);
        fail("the built game does not behave like the reference build (guest-state hashes differ; "
             "see logs\\setup.log)");
    }
    if (!want) {
        if (!G.record)
            fail("expected.json has no reference boot hash: this setup cannot check the game it built (a broken "
                 "release package)");
        say("Recording the reference boot hashes (--record-reference)");
    }
    free(script);
    free(boot);
    free(outp);
    free(hashf);
    free(dir);
    sb_free(&cmd);
    sb_free(&env);
}

/* ------------------------------------------------------------ build.json */

typedef struct {
    jval *j;
    const char *version, *mode, *toolchain, *exe_sha, *disc, *disc_fp, *manifest, *boot_sha;
    const char *game_data, *game_data_sha;   /* the installed game data (discdata.h), "" if in place */
    double game_data_size;
} build_rec;

static void read_build(build_rec *b) {
    memset(b, 0, sizeof *b);
    char *p = path_join(G.out, "build.json");
    char *t = read_text(p);
    free(p);
    if (!t) return;
    b->j = json_parse(t, NULL, 0);
    free(t);
    if (!b->j) return;
    b->version = json_str(b->j, "version");
    b->mode = json_str(b->j, "mode");
    b->toolchain = json_str(b->j, "toolchain");
    b->exe_sha = json_str(b->j, "exe_sha256");
    b->disc = json_str(b->j, "disc");
    b->disc_fp = json_str(b->j, "disc_fingerprint");
    b->manifest = json_str(b->j, "manifest");
    b->boot_sha = json_str(b->j, "boot_sha256");
    b->game_data = json_str(b->j, "game_data");
    b->game_data_sha = json_str(b->j, "game_data_sha256");
    b->game_data_size = json_num(b->j, "game_data_size", -1);
}

static void write_build(const char *exe_sha, const char *disc, const char *fp, const char *mkey,
                        const char *boot_sha, const char *boot_hash, const char *kind, const char *data_sha,
                        int64_t data_size) {
    sbuf b = {0};
    time_t now = time(NULL);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
    sb_add(&b, "{\n  \"format\": 1,\n  \"version\": ");
    json_esc(&b, G.version);
    sb_add(&b, ",\n  \"mode\": ");
    json_esc(&b, G.fast ? "fast" : "lto");
    sb_add(&b, ",\n  \"toolchain\": ");
    json_esc(&b, G.tc_id);
    sb_printf(&b, ",\n  \"exe_sha256\": \"%s\",\n", exe_sha);
    {
        /* the release's official SHA-256 for this toolchain and mode (expected.json) */
        char *ekey = xprintf("%s/%s", G.tc_id, G.fast ? "fast" : "lto");
        const char *want = json_str(json_get(G.expected, "exe_sha256"), ekey);
        sb_printf(&b, "  \"official_exe_sha256\": \"%s\",\n  \"exe_matches_official\": %s,\n", want ? want : "",
                  !want ? "null" : !_stricmp(want, exe_sha) ? "true" : "false");
        free(ekey);
    }
    sb_printf(&b, "  \"boot_sha256\": \"%s\",\n  \"disc\": ", boot_sha);
    json_esc(&b, disc);
    sb_add(&b, ",\n  \"disc_kind\": ");
    json_esc(&b, kind);
    sb_printf(&b, ",\n  \"disc_fingerprint\": \"%s\",\n  \"manifest\": \"%s\",\n  \"boot_check\": ", fp, mkey);
    json_esc(&b, boot_hash);
    /* the game data the game reads (relative to data\), or "" when it reads the image in place */
    sb_add(&b, ",\n  \"game_data\": ");
    json_esc(&b, data_sha ? PRODUCT_DATA_NAME : "");
    sb_printf(&b, ",\n  \"game_data_sha256\": \"%s\",\n  \"game_data_size\": %lld", data_sha ? data_sha : "",
              (long long)(data_sha ? data_size : 0));
    /* the set's other discs: their images and installed data (a disc not
     * handled in this run keeps its earlier record) */
    if (g_set_total > 1) {
        const jval *ps = G.prev_build ? json_get(G.prev_build, "set") : NULL;
        sb_add(&b, ",\n  \"set\": [");
        for (int n = 2; n <= g_set_total; n++) {
            const jval *pe = NULL;
            for (int i = 0; ps && ps->t == J_ARR && i < ps->n; i++)
                if ((int)json_num(&ps->kids[i], "number", 0) == n) pe = &ps->kids[i];
            const set_rec *r = &g_setrec[n];
            char *nm = xprintf(PRODUCT_DATA_EXTRA, n);
            const char *img = g_set[n] ? g_set[n] : pe ? json_str(pe, "disc") : NULL;
            const char *gd = r->done ? (r->in_data ? nm : "") : pe ? json_str(pe, "game_data") : NULL;
            const char *gs = r->done ? (r->in_data ? r->sha : "") : pe ? json_str(pe, "game_data_sha256") : NULL;
            double gz = r->done ? (r->in_data ? (double)r->size : 0) : pe ? json_num(pe, "game_data_size", 0) : 0;
            /* N11: what the next run's quick checks compare (the data file's
             * last write time; the image's fingerprint and list key when this
             * run checked it) */
            char mt[32] = "";
            const char *gt = NULL, *dfp = NULL, *dmk = NULL;
            if (r->done) {
                if (r->in_data) {
                    char *dp = set_data_path(n);
                    snprintf(mt, sizeof mt, "%lld", (long long)file_mtime_u(dp));
                    free(dp);
                }
                gt = mt;
                dfp = r->fp;
                dmk = r->mkey;
            } else if (pe) {
                gt = json_str(pe, "game_data_mtime");
                dfp = json_str(pe, "disc_fingerprint");
                dmk = json_str(pe, "manifest");
            }
            sb_printf(&b, "%s\n    {\"number\": %d, \"disc\": ", n > 2 ? "," : "", n);
            json_esc(&b, img ? img : "");
            sb_add(&b, ", \"game_data\": ");
            json_esc(&b, gd ? gd : "");
            sb_add(&b, ", \"game_data_sha256\": ");
            json_esc(&b, gs ? gs : "");
            sb_printf(&b, ", \"game_data_size\": %.0f", gz);
            sb_add(&b, ", \"game_data_mtime\": ");
            json_esc(&b, gt ? gt : "");
            sb_add(&b, ", \"disc_fingerprint\": ");
            json_esc(&b, dfp ? dfp : "");
            sb_add(&b, ", \"manifest\": ");
            json_esc(&b, dmk ? dmk : "");
            sb_add(&b, "}");
            free(nm);
        }
        sb_add(&b, "\n  ]");
    }
    /* a launcher manages this install (and its updates): the game's updater stays out */
    if (G.launcher) sb_add(&b, ",\n  \"launcher\": true");
    sb_printf(&b, ",\n  \"built\": \"%s\"\n}\n", ts);
    char *p = path_join(G.out, "build.json");
    if (write_atomic(p, b.s, b.len)) fail("cannot write %s", p);
    free(p);
    sb_free(&b);
}

/* ------------------------------------------------------------ main */

static void usage(void) {
    fputs("usage: " PRODUCT_SETUP_CMD " --disc <image.gdi|.cue|.chd> --out <game folder> --cache <folder>\n"
          "                        [--launcher] [--toolchain <folder|zip>] [--toolchain-url <url>] [--jobs N] [--fast]\n"
          "                        [--install-data | --disc-in-place] [--clear-cache | --keep-cache]\n"
          "       " PRODUCT_SETUP_CMD " --clear-cache-only --out <game folder> [--cache <folder>]\n"
          "       " PRODUCT_SETUP_CMD " --make-manifest <image>\n"
          "  --install-data (the default) / --disc-in-place: write the game data into <game folder>\\data (about\n"
          "    1.2 GB; the disc image is then no longer needed) or keep reading the image where it is.  Without\n"
          "    either, a console asks (default: install); runs without a console install it.\n"
          "  --clear-cache / --keep-cache: after the install, remove or keep the build cache (the compiler, the\n"
          "    translated code, the objects; the game needs none of it).  Without either, a console asks\n"
          "    (default: keep); runs without a console (launchers, scripts) keep it.\n"
          "  --update: the game's updater (a new release's setup over an install): no questions, the game data and\n"
          "    the disc choice as they are (the data is never written again: a damaged copy fails the update)\n"
          "  --update-check on|off: write update_check into <game folder>\\" PRODUCT_INI " (the game looks for a new\n"
          "    release once a day at start-up).  Without it, a console asks once (default: no).\n"
          "  --repair: a game on several discs: hash every disc's installed game data in full (a rerun otherwise\n"
          "    checks an unchanged data file by its length, time and header only)\n"
          "  --record-reference: release tooling only; the boot check may run without reference hashes\n"
          "  A game on several discs: --disc once per disc (or --disc1=<image> ... --discN=<image>, or a folder);\n"
          "    the images are placed by their IP.BIN, and the discs not given are looked for next to them\n",
          stderr);
}

/* an environment variable as UTF-8, or NULL */
static char *env_u(const char *name) {
    wchar_t *wn = u2w(name);
    const wchar_t *v = _wgetenv(wn);
    free(wn);
    return v ? w2u(v) : NULL;
}

/* ------------------------------------------------------------ illbleed.ini: update_check */

/* the line "key = value" (spaces optional) of an ini text: its start, or NULL */
static const char *ini_find(const char *t, const char *key) {
    size_t kl = strlen(key);
    for (const char *p = t; p && *p;) {
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        if (!_strnicmp(s, key, kl)) {
            const char *q = s + kl;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '=') return p;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return NULL;
}

static int ini_has(const char *ini, const char *key) {
    char *t = read_text(ini);
    int r = t && ini_find(t, key) != NULL;
    free(t);
    return r;
}

/* set "key = value" in the game's illbleed.ini: the line replaced, or added;
 * the rest of the file as it was */
static int ini_set(const char *ini, const char *key, const char *value) {
    char *t = read_text(ini);
    sbuf b = {0};
    const char *line = t ? ini_find(t, key) : NULL;
    if (line) {
        const char *end = strchr(line, '\n');
        sb_addn(&b, t, (size_t)(line - t));
        sb_printf(&b, "%s = %s\r\n", key, value);
        if (end) sb_add(&b, end + 1);
    } else {
        if (t) {
            sb_add(&b, t);
            if (b.len && b.s[b.len - 1] != '\n') sb_add(&b, "\r\n");
        }
        sb_printf(&b, "%s = %s\r\n", key, value);
    }
    int r = write_atomic(ini, b.s, b.len);
    sb_free(&b);
    free(t);
    return r;
}

/* the player's settings: game\\<ini>, or the file of the product's first name
 * while only that is there */
static char *ini_to_read(void) {
    char *ini = path_join(G.out, PRODUCT_INI);
    if (strcmp(PRODUCT_INI, PRODUCT_FIRST_INI) && !path_exists(ini)) {
        char *old = path_join(G.out, PRODUCT_FIRST_INI);
        if (path_exists(old)) {
            free(ini);
            return old;
        }
        free(old);
    }
    return ini;
}
/* ... copied to the new name at the end of an install (the old file stays) */
static void take_first_ini(void) {
    char *ini = path_join(G.out, PRODUCT_INI), *from = ini_to_read();
    if (strcmp(ini, from)) {
        char *tmp = xprintf("%s.new", ini);
        if (copy_file_u(from, tmp) || move_replace(tmp, ini, 10)) say("note: the settings in %s could not be copied", from);
        else logf_("settings: " PRODUCT_FIRST_INI " copied to " PRODUCT_INI);
        free(tmp);
    }
    free(ini);
    free(from);
}

/* --update-check, or the console's answer: into the settings file (after the
 * install, and on "Already built") */
static void write_update_check(void) {
    if (G.upd_check < 0) return;
    take_first_ini();
    char *ini = path_join(G.out, PRODUCT_INI);
    if (ini_set(ini, "update_check", G.upd_check ? "1" : "0"))
        say("note: could not write update_check into %s", ini);
    else
        logf_(PRODUCT_INI ": update_check = %d", G.upd_check);
    free(ini);
}

/* ------------------------------------------------------------ clearing the build cache */

enum { CACHE_ASK, CACHE_CLEAR, CACHE_KEEP };

/* A person at a console: stdin and stdout are both a console, and no
 * launcher or release tool started us.  Pipes (STILLBLEED.exe, RecompLauncher),
 * files (tools/gate.py) and NUL are not: those runs never wait for an answer. */
static int interactive(void) {
    if (G.launcher || G.record || G.update) return 0;
    DWORD m;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &m) && GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &m);
}

/* y/yes -> 1, n/no -> 0; an empty line or end of input -> def */
static int ask_yes_no(const char *question, int def) {
    char *r = redact(question);
    fputs(r, stdout);
    fputs(def ? " [Y/n] " : " [y/N] ", stdout);
    fflush(stdout);
    logf_("asked: %s", question);
    free(r);
    wchar_t buf[64];
    DWORD n = 0;
    int yes = def;
    if (ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), buf, 63, &n, NULL) && n) {
        buf[n] = 0;
        const wchar_t *p = buf;
        while (*p == L' ' || *p == L'\t') p++;
        if (*p == L'y' || *p == L'Y') yes = 1;
        else if (*p == L'n' || *p == L'N') yes = 0;
    }
    logf_("answer: %s", yes ? "yes" : "no");
    return yes;
}

/* ------------------------------------------------------------ the game data */

enum { DATA_ASK, DATA_INSTALL, DATA_INPLACE };

static int data_progress(void *u, uint64_t done, uint64_t total) {
    dprog *p = (dprog *)u;
    double t = now_s();
    if (t - p->last > 0.5) {
        p->last = t;
        progress(0.25, "%s (%d%%)", p->label, (int)(100.0 * (double)done / (double)(total ? total : 1)));
    }
    return 0;
}

static int same_path(const char *a, const char *b) {
    char *x = path_abs(a), *y = path_abs(b);
    int r = !_stricmp(x, y);
    free(x);
    free(y);
    return r;
}

static void delete_u(const char *p) {
    wchar_t *w = u2w(p);
    SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(w);
    free(w);
}

/* the free bytes on the volume holding dir, or -1 */
static int64_t free_bytes(const char *dir) {
#ifdef SETUP_TEST_HOOKS
    /* test hook (tests/setup/test_setup_set.py): the drive's free space; only
     * in the test build of setup, never in a release (ctest setup_no_test_hook) */
    const char *t = getenv("STILLBLEED_TEST_FREE_BYTES");
    if (t && *t) return _strtoi64(t, NULL, 10);
#endif
    wchar_t *w = u2w(dir);
    ULARGE_INTEGER avail;
    BOOL ok = GetDiskFreeSpaceExW(w, &avail, NULL, NULL);
    free(w);
    return ok ? (int64_t)avail.QuadPart : -1;
}

/* 1 when the IP.BIN of the image at path is the supported disc (no exit on failure) */
static int is_our_disc(const char *path) {
    char err[1200];
    discimg *d = discimg_open(path, err, sizeof err);
    if (!d) return 0;
    ip_info ip;
    int ok = disc_read_ip(d, &ip, err, sizeof err) == 0;
    const jval *want = json_get(G.expected, "disc");
    const char *prod = json_str(want, "product"), *ver = json_str(want, "version");
    if (ok && prod && strcmp(ip.product, prod)) ok = 0;
    if (ok && ver && strcmp(ip.version, ver)) ok = 0;
    discimg_close(d);
    return ok;
}

/* Step 1b: the game data (game\data\illbleed.sbd, discdata.h), a sector-exact
 * copy of the disc the game reads instead of the image.  Reused when the one
 * there verifies; else written to <name>.part, read back and checked, then
 * renamed.  Any failure leaves nothing half-written in use and falls back to
 * reading the image in place.  1 when the game uses the data file;
 * sha_out/size_out describe it. */
static int install_data(discimg *src, const char *data_final, int source_is_final, const char *prev_sha,
                        char sha_out[65], int64_t *size_out) {
    char err[1400];
    char *dir = path_dir(data_final);
    mkdir_p(dir);
    char *part = xprintf("%s.part", data_final);
    delete_u(part);   /* a write that was cancelled or killed */
    int ok = 0;
    double t = now_s();
    dprog pr = {NULL, 0};
    if (path_exists(data_final) && !source_is_final && (!prev_sha || !*prev_sha)) {
        /* review 4 A-7: a data file this install has no record of (copied
         * in, or left by another install) is consistent with itself, but
         * nothing says it holds the original disc's files: it is written
         * again from the image, which was checked against the manifest */
        say("Game data: %s was not written by this install (no recorded SHA-256); writing it again from your disc "
            "image", data_final);
        delete_u(data_final);
    }
    if (path_exists(data_final) && G.data_ok[0] && source_is_final) {
        /* checked a moment ago (the update's check above) */
        memcpy(sha_out, G.data_ok, 65);
        say("Game data: the installed copy verifies; reusing it");
        ok = 1;
        goto done;
    }
    if (path_exists(data_final)) {
        pr.label = "Checking the installed game data";
        progress(0.25, "%s", pr.label);
        int r = discdata_verify(data_final, data_progress, &pr, sha_out, err, sizeof err);
        if (r == 0 && (source_is_final || !_stricmp(prev_sha, sha_out)) && is_our_disc(data_final)) {
            say("Game data: the installed copy verifies (%.1f s); reusing it", now_s() - t);
            ok = 1;
            goto done;
        }
        if (G.update)   /* never written again by an update: the old game must stay playable */
            fail_disc("The installed game data cannot be used (%s). This version stays installed: start " PRODUCT_STUB_EXE " "
                      "and choose your disc image to repair it, then update again.", r ? err : "a different disc");
        if (source_is_final)
            fail_disc("The installed game data is damaged (%s), and the disc image is not available to repair it. "
                      "Choose your disc image (the .gdi, .cue or .chd) and run setup again.", err);
        say("Game data: the installed copy cannot be used (%s); writing it again", r ? err : "a different disc");
        delete_u(data_final);
    }
    {
        int64_t need = (int64_t)discdata_size_for(src), have = free_bytes(dir);
        char sn[32], sh[32];
        cc_format_size(need, sn, sizeof sn);
        cc_format_size(have, sh, sizeof sh);
        logf_("game data: %lld bytes needed, %lld free", (long long)need, (long long)have);
        if (have >= 0 && have < need + 64ll * 1000 * 1000) {
            say("note: the game data was not installed: it needs %s and %s is free on that drive. The game reads your "
                "disc image where it is instead (keep it there).", sn, sh);
            goto done;
        }
        pr.label = "Installing the game data";
        progress(0.25, "%s (%s)", pr.label, sn);
        char sha_w[65];
        int test_fail = 0;
#ifdef SETUP_TEST_HOOKS
        /* test hook (tests/setup/test_setup_set.py): STILLBLEED_TEST_DATA_FAIL=<n>,
         * the write of disc n's game data fails (a full drive, a write error);
         * only in the test build of setup (ctest setup_no_test_hook) */
        const char *tf = getenv("STILLBLEED_TEST_DATA_FAIL");
        test_fail = tf && atoi(tf) == g_data_disc;
        if (test_fail) snprintf(err, sizeof err, "STILLBLEED_TEST_DATA_FAIL=%d", g_data_disc);
#endif
        if (test_fail || discdata_write(src, part, data_progress, &pr, sha_w, err, sizeof err)) {
            delete_u(part);
            say("note: the game data could not be written (%s). The game reads your disc image where it is instead.", err);
            goto done;
        }
        pr.label = "Checking the game data";
        if (discdata_verify(part, data_progress, &pr, sha_out, err, sizeof err) || _stricmp(sha_w, sha_out)) {
            delete_u(part);
            say("note: the game data did not verify after writing (%s). The game reads your disc image where it is "
                "instead.", err);
            goto done;
        }
        if (move_replace(part, data_final, 20)) {
            delete_u(part);
            say("note: the game data could not be put in place (%s). The game reads your disc image where it is "
                "instead.", data_final);
            goto done;
        }
        say("Game data: installed (%s, SHA-256 %.16s...) in %.1f s", sn, sha_out, now_s() - t);
        ok = 1;
    }
done:
    if (ok) *size_out = file_size_u(data_final);
    logf_("game data step: %.1f s (%s)", now_s() - t, ok ? "installed" : "in place");
    free(part);
    free(dir);
    return ok;
}

static void cc_log(void *u, const char *line) {
    (void)u;
    logf_("cache: %s", line);
}

/* after a successful install (or "Already built" with --clear-cache): offer
 * to free the build cache; never fails the install */
static void finish_cache(void) {
    int64_t sz = cc_size(G.cache, TOOLCHAIN_ID);
    char s[32];
    cc_format_size(sz, s, sizeof s);
    const char *extra[2] = {G.out, G.setup_dir};
    const char *why = cc_refusal_env(G.cache, extra, 2);
    if (sz <= 0) {
        logf_("setup files in %s: none to clear", G.cache);
        return;
    }
    int clear = G.cache_choice == CACHE_CLEAR;
    if (G.cache_choice == CACHE_ASK && !why && interactive()) {
        char *q = xprintf("Free %s of setup files in %s? The game does not need them; a later update or rebuild "
                          "would download the compiler again (about 86 MB) and take about a minute longer.",
                          s, G.cache);
        clear = ask_yes_no(q, 0);
        free(q);
    }
    if (!clear) {
        say("Setup files kept: %s in %s (the game does not need them; " PRODUCT_SETUP_CMD " --clear-cache-only "
            "--out <game folder> removes them)", s, G.cache);
        return;
    }
    if (why) {
        say("note: the setup files in %s were not removed: %s", G.cache, why);
        return;
    }
    cc_result r;
    cc_clear(G.cache, TOOLCHAIN_ID, G.cache_root_ours, cc_log, NULL, &r);
    char fr[32], left[32];
    cc_format_size(r.bytes_freed, fr, sizeof fr);
    cc_format_size(r.bytes_left, left, sizeof left);
    logf_("cache: %lld bytes freed, %d entries removed, %d could not be removed, %d not setup's (%lld bytes left)",
          (long long)r.bytes_freed, r.removed, r.failed, r.foreign, (long long)r.bytes_left);
    if (r.failed)
        say("Setup files: %s freed; %d item(s) could not be removed (in use?), %s left in %s (see logs\\setup.log). "
            "The game is installed and does not need them.", fr, r.failed, left, G.cache);
    else
        say("Setup files: %s freed in %s", fr, G.cache);
}

/* Review 4 A-3: the game is built and unchanged (version, mode, exe and boot
 * file as recorded), and only the installed game data fails.  It is written
 * again from the disc image, the built game's boot check runs on it, and
 * setup stops: no compiler, no translation, no rebuild (which also needed
 * the build cache and, for the compiler, the internet).  The image is
 * needed: the data itself is what is damaged.  Never returns. */
static void repair_data(discimg *d, const build_rec *prev, const char *disc_abs, int source_is_final,
                        const char *fp, const char *mkey, const char *exe_final, const char *boot_final,
                        const char *data_final, const char *why, const int *set_bad) {
    if (source_is_final)
        fail_disc("The installed game data cannot be used (%s), and the disc image is not available to repair it. "
                  "Choose your disc image (the .gdi, .cue or .chd) and run setup again.", why);
    say("Game data: the installed copy cannot be used (%s); repairing it from your disc image (the game itself is "
        "unchanged: nothing is rebuilt)", why);
    progress(0.01, "Reading the disc image");
    identify(d);
    /* the image must hold the original disc's files: checked in full unless
     * it is the very image the install checked (same files, same manifest) */
    int verified = prev->disc_fp && !strcmp(prev->disc_fp, fp) && prev->manifest && !strcmp(prev->manifest, mkey);
    double tv = now_s();
    if (verified) progress(0.25, "Disc already checked");
    else {
        verify_files(d, 1, 0, NULL);
        progress(0.25, "Disc checked: every file matches the original");
    }
    logf_("verify step: %.1f s", now_s() - tv);
    const char *disc_kind = discimg_kind(d);
    char data_sha[65] = "";
    int64_t data_size = 0;
    delete_u(data_final);   /* it failed its check above: install_data writes it anew */
    int use_data = install_data(d, data_final, 0, NULL, data_sha, &data_size);
    discimg_close(d);
    if (g_set_total > 1) {
        /* the set stays whole (code review D2-2 N1, N2): disc 1's data must
         * be installed with the others', and theirs that failed are repaired */
        if (!use_data)
            fail_disc("The game data of disc 1 could not be written again (see above). Free space on the drive of the "
                      "game folder and run setup again.");
        set_repair(set_bad);
    }
    const char *game_disc = use_data ? data_final : disc_abs;
    /* the game as built, on the new data; its checkpoints must match the reference */
    char bh[4096];
    char *logs = path_join(G.out, "logs");
    char *bdir = path_join(logs, "bootcheck");
    double ts = now_s();
    boot_check(exe_final, boot_final, game_disc, bdir, bh, sizeof bh);
    logf_("boot step: %.1f s", now_s() - ts);
    rm_rf(bdir);
    free(bdir);
    free(logs);
    char *dit = path_join(G.out, "data\\disc_image.txt");
    char *line = disc_image_txt(use_data, disc_abs);
    if (write_atomic(dit, line, strlen(line))) fail("cannot write %s", dit);
    G.tc_id = xstrdup(prev->toolchain ? prev->toolchain : "");
    write_build(prev->exe_sha, disc_abs, fp, mkey, prev->boot_sha, bh, disc_kind, use_data ? data_sha : NULL,
                data_size);
    progress(1, use_data ? "Done: the game data is repaired" : "Done: the game reads your disc image where it is");
    if (!use_data)
        say("Game data: not installed (see above); the game reads your disc image where it is: %s (keep it there)",
            disc_abs);
    logf_("total %.1f s", now_s() - G.t0);
    if (G.cache_choice == CACHE_CLEAR) finish_cache();
    if (G.log) fclose(G.log);
    exit(0);
}

/* build.json written again as it was, with this run's records of the set's
 * discs (g_setrec: repaired, or checked in full) */
static void write_build_as_before(const build_rec *prev, const char *disc_abs) {
    G.tc_id = xstrdup(prev->toolchain ? prev->toolchain : "");
    const jval *lj = json_get(prev->j, "launcher");
    if (lj && lj->t == J_BOOL && lj->b) G.launcher = 1;   /* a launcher's install stays one */
    const char *bc = json_str(prev->j, "boot_check"), *kind = json_str(prev->j, "disc_kind");
    write_build(prev->exe_sha, prev->disc ? prev->disc : disc_abs, prev->disc_fp ? prev->disc_fp : "",
                prev->manifest ? prev->manifest : "", prev->boot_sha, bc ? bc : "", kind ? kind : "",
                prev->game_data_sha ? prev->game_data_sha : "", (int64_t)prev->game_data_size);
}

/* Code review D2-2 N2: the game is built and disc 1's data verifies, but the
 * installed data of another disc of the set does not (damaged, deleted, or
 * never installed beside disc 1's).  Those discs are written again from
 * their images; nothing is rebuilt and disc 1's record stays.  Never
 * returns. */
static void repair_set_only(discimg *d, const build_rec *prev, const char *disc_abs, const int *set_bad) {
    discimg_close(d);
    set_repair(set_bad);
    write_build_as_before(prev, disc_abs);
    progress(1, "Done: the game data is repaired");
    logf_("total %.1f s", now_s() - G.t0);
    if (G.cache_choice == CACHE_CLEAR) finish_cache();
    if (G.log) fclose(G.log);
    exit(0);
}

/* Started with no arguments from Explorer (a double-click: the console was
 * made for this process, nobody else is on it), the builder's usage would
 * flash by and vanish.  The player wanted the setup window: start the
 * release's top-level stub, one folder up.  1 when it was started; from a
 * person's own console, a pipe or a launcher nothing changes (the usage). */
static int open_setup_window(void) {
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) != 1) return 0;
    char *dir = exe_dir(), *rel = path_join(dir, "..\\" PRODUCT_STUB_EXE), *stub = path_abs(rel);
    int ok = 0;
    if (path_exists(stub)) {
        char *q = xprintf("\"%s\"", stub), *cut = strrchr(stub, '\\');
        wchar_t *app = u2w(stub), *cmd = u2w(q), *cwd;
        if (cut) *cut = 0;
        cwd = u2w(stub);
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        ok = CreateProcessW(app, cmd, NULL, NULL, FALSE, 0, NULL, cwd, &si, &pi) != 0;
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        free(q); free(app); free(cmd); free(cwd);
    }
    free(dir); free(rel); free(stub);
    return ok;
}

int main(void) {
    int argc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; i < argc; i++) argv[i] = w2u(wargv[i]);
    SetConsoleOutputCP(CP_UTF8);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    G.t0 = now_s();
    G.upd_check = -1;
    bugrep_names_from_env(&g_names);
    int clear_only = 0;
    if (argc <= 1 && open_setup_window()) return 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--make-manifest") && v) return make_manifest(v);
        else if (!strcmp(a, "--disc") && v) { G.disc = xstrdup(v); if (g_ngiven < 16) g_given[g_ngiven++] = G.disc; i++; }
        else if (!strncmp(a, "--disc", 6) && (a[6] == '=' || (a[6] >= '1' && a[6] <= '9'))) {
            /* --disc=<image>, --discN <image>, --discN=<image> (RecompLauncher: one input per disc);
             * the number is not trusted: every image is placed by its IP.BIN */
            const char *eq = strchr(a, '=');
            const char *val = eq ? eq + 1 : v;
            if (!val || !*val || (!eq && a[7])) { usage(); err_to(stderr, "%s needs a disc image", a); return EXIT_ERR; }
            if (!eq) i++;
            if (g_ngiven < 16) g_given[g_ngiven++] = xstrdup(val);
            if (!G.disc || a[6] == '1' || a[6] == '=') G.disc = xstrdup(val);
        }
        else if ((!strcmp(a, "--out") || !strcmp(a, "--cache")) && v && !*v) {
            /* an empty folder name resolves to the current drive's root */
            usage();
            err_to(stderr, "%s needs a folder", a);
            return EXIT_ERR;
        }
        else if (!strcmp(a, "--out") && v) { G.out = path_abs(v); i++; }
        else if (!strcmp(a, "--cache") && v) { G.cache = path_abs(v); i++; }
        else if (!strcmp(a, "--toolchain") && v) { G.toolchain_arg = xstrdup(v); i++; }
        else if (!strcmp(a, "--toolchain-url") && v) { G.toolchain_url = xstrdup(v); i++; }
        else if (!strcmp(a, "--record-reference")) G.record = 1;
        else if (!strcmp(a, "--jobs") && v) { G.jobs = atoi(v); i++; }
        else if (!strcmp(a, "--fast")) G.fast = 1;
        else if (!strcmp(a, "--launcher")) G.launcher = 1;
        else if (!strcmp(a, "--update")) G.update = 1;
        else if (!strcmp(a, "--repair")) G.repair = 1;
        else if (!strcmp(a, "--update-check") && v && (!strcmp(v, "on") || !strcmp(v, "off"))) {
            G.upd_check = !strcmp(v, "on");
            i++;
        }
        else if (!strcmp(a, "--clear-cache") || !strcmp(a, "--keep-cache")) {
            int c = !strcmp(a, "--clear-cache") ? CACHE_CLEAR : CACHE_KEEP;
            if (G.cache_choice != CACHE_ASK && G.cache_choice != c) {
                usage();
                fprintf(stderr, "--clear-cache and --keep-cache contradict each other\n");
                return EXIT_ERR;
            }
            G.cache_choice = c;
        }
        else if (!strcmp(a, "--clear-cache-only")) clear_only = 1;
        else if (!strcmp(a, "--install-data") || !strcmp(a, "--disc-in-place")) {
            int c = !strcmp(a, "--install-data") ? DATA_INSTALL : DATA_INPLACE;
            if (G.data_choice != DATA_ASK && G.data_choice != c) {
                usage();
                fprintf(stderr, "--install-data and --disc-in-place contradict each other\n");
                return EXIT_ERR;
            }
            G.data_choice = c;
        }
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return 0; }
        else { usage(); err_to(stderr, "unknown argument %s", a); return EXIT_ERR; }
    }
    if (!G.out) { usage(); return EXIT_ERR; }
    if (G.update && G.launcher) { usage(); fprintf(stderr, "--update is not for launchers (they update themselves)\n"); return EXIT_ERR; }
    if (G.launcher) G.upd_check = -1;   /* a launcher's install: the launcher updates it */
    {
        /* wide: the narrow getenv gives the ANSI code page, and a user
         * folder outside it would be mangled */
        char *rd = env_u("RECOMPLAUNCHER_DATA");
        char *la = env_u("LOCALAPPDATA");
        if (!G.cache) {
            if (rd && *rd) G.cache = path_abs(rd);
            else G.cache = la && *la ? xprintf("%s" "\\" PRODUCT_DIR, la) : path_join(G.out, "..\\cache");
        }
        /* only the default folder is setup's own; a launcher's data folder
         * (RECOMPLAUNCHER_DATA, --launcher's --cache {data}) is the launcher's */
        G.cache_root_ours = cc_root_is_ours(G.cache, la, rd, G.launcher);
        free(la);
        free(rd);
    }
    if (clear_only) {
        /* STILLBLEED.exe's finish screen: clear the cache of a finished
         * install, appending to its setup.log (not starting a new one) */
        G.setup_dir = exe_dir();
        char *logs = path_join(G.out, "logs");
        mkdir_p(logs);
        char *lp = path_join(logs, "setup.log");
        G.log = ufopen(lp, "ab");
        free(lp);
        free(logs);
        logf_(PRODUCT_SETUP_CMD " --clear-cache-only; out %s; cache %s", G.out, G.cache);
        G.cache_choice = CACHE_CLEAR;
        finish_cache();
        if (G.log) fclose(G.log);
        return 0;
    }
    if (G.jobs <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        G.jobs = (int)si.dwNumberOfProcessors;
    }
    if (G.jobs > 64) G.jobs = 64;
    job_init();
    G.setup_dir = exe_dir();

    if (mkdir_p(G.out)) { err_to(stdout, "error: cannot create %s", G.out); return EXIT_ERR; }
    char *logs = path_join(G.out, "logs");
    mkdir_p(logs);
    /* raw child output that a setup before v0.7.17 left beside setup.log when
     * it was closed mid-step (N10): unredacted, so it goes */
    for (int i = -1; i < 64; i++) {
        char *stale = i < 0 ? path_join(logs, "child-output.tmp") : xprintf("%s\\compile-%d.log", logs, i);
        wchar_t *ws = u2w(stale);
        DeleteFileW(ws);
        free(ws);
        free(stale);
    }
    char *logp = path_join(logs, "setup.log");
    char *prevp = path_join(logs, "setup.prev.log");
    /* the last run's log becomes setup.prev.log, passed through the redaction
     * again: a log written by v0.7.16 or older holds raw paths (R3-8).  With
     * no last log, an older prev log goes rather than staying stale. */
    {
        char *old = read_text(logp);
        if (!old) {
            delete_u(prevp);
        } else {
            char *r = redact(old);
            if (write_atomic(prevp, r, strlen(r))) delete_u(prevp);   /* never a stale one */
            delete_u(logp);
            free(r);
            free(old);
        }
    }
    G.log = ufopen(logp, "ab");
    free(prevp);
    logf_(PRODUCT_SETUP_CMD " in %s; out %s; cache %s; jobs %d%s%s", G.setup_dir, G.out, G.cache, G.jobs,
          G.fast ? "; fast" : "", G.launcher ? "; launcher" : "");

    char *expp = path_join(G.setup_dir, "expected.json");
    char *expt = read_text(expp);
    char jerr[200];
    G.expected = expt ? json_parse(expt, jerr, sizeof jerr) : NULL;
    if (!G.expected) fail("%s is missing or unreadable", expp);
    G.version = json_str(G.expected, "version");
    if (!G.version) fail("expected.json has no version");
    game_profile();
    progress(0, PRODUCT_NAME " %s setup", G.version);
    /* the plain notice: on a person's console before anything is installed;
     * otherwise (STILLBLEED.exe's window shows it itself, --update,
     * --launcher, scripts) one line in setup.log */
    if (interactive()) {
        fputs("\n" STILLBLEED_NOTICE "\n\n", stdout);
        fflush(stdout);
    }
    logf_("notice: " STILLBLEED_NOTICE);

    build_rec prev;
    read_build(&prev);
    G.prev_build = prev.j;
    if (G.update) {
        /* the in-game updater: a new release's setup over this install.  It
         * keeps every earlier choice and asks nothing; the old game stays in
         * place until the new one has passed its boot check (step 8). */
        if (!prev.version || !prev.exe_sha) fail("--update: %s has no earlier install (build.json)", G.out);
        const jval *lj = json_get(prev.j, "launcher");
        if (lj && lj->t == J_BOOL && lj->b)
            fail("--update: this install is managed by a launcher; update it there");
        say("Updating " PRODUCT_NAME " %s to %s", prev.version, G.version);
        if (G.data_choice == DATA_ASK && prev.game_data) G.data_choice = *prev.game_data ? DATA_INSTALL : DATA_INPLACE;
        if (G.cache_choice == CACHE_ASK) G.cache_choice = CACHE_KEEP;
        if (prev.mode && !strcmp(prev.mode, "fast")) G.fast = 1;   /* the mode it was built in */
    }
    {
        /* the updater's question, once: only at a console, and only while
         * illbleed.ini does not have the answer (an update keeps it); never
         * for a game not updated from inside (PRODUCT_UPDATES 0) */
        char *ini = ini_to_read();
        if (PRODUCT_UPDATES && G.upd_check < 0 && interactive() && !ini_has(ini, "update_check"))
            G.upd_check = ask_yes_no("Automatically check for updates? The game then asks GitHub for a new release "
                                     "of " PRODUCT_NAME " once a day when it starts (nothing about you is sent; Settings > "
                                     "Help changes it, and has a Check for updates button either way).", 0);
        free(ini);
    }
    if (!G.disc && prev.disc) {
        G.disc = xstrdup(prev.disc);
        say("Using the disc image of the last build: %s", G.disc);
    }
    if (g_ngiven == 0 && G.disc) g_given[g_ngiven++] = G.disc;
    set_find();
    set_say();
    if (!G.disc) { usage(); fail("--disc <image> is required (a .gdi, .cue or .chd of your " PRODUCT_GAME " disc)"); }
    char *disc_abs = path_abs(G.disc);
    char *data_final = path_join(G.out, "data\\" PRODUCT_DATA_NAME);
    int prev_data = prev.game_data && *prev.game_data;
    char err[1200];
    discimg *d = path_exists(disc_abs) ? discimg_open(disc_abs, err, sizeof err) : NULL;
    if (!d && prev_data && path_exists(data_final) && !same_path(disc_abs, data_final)) {
        /* the original was moved or deleted after the game data was
         * installed, or only its sheet is left (review 4 A-2: the README
         * allows deleting the track files): the game data is the disc now */
        if (path_exists(disc_abs))
            say("The disc image %s cannot be read (%s); using the installed game data", disc_abs, err);
        else
            say("The disc image %s is not there any more; using the installed game data", disc_abs);
        free(disc_abs);
        disc_abs = path_abs(data_final);
        d = discimg_open(disc_abs, err, sizeof err);
        if (!d)
            fail_disc("The installed game data cannot be read either (%s). Choose your disc image (the .gdi, .cue or "
                      ".chd) and run setup again to install it again.", err);
    }
    if (!d) {
        if (!path_exists(disc_abs)) fail_disc("The disc image %s does not exist.", disc_abs);
        if (same_path(disc_abs, data_final))
            fail_disc("The installed game data cannot be read (%s). Choose your disc image (the .gdi, .cue or .chd) "
                      "and run setup again to install it again.", err);
        fail_disc("The disc image cannot be read: %s", err);
    }
    int source_is_final = same_path(disc_abs, data_final);

    char fp[65], mkey[65];
    disc_fingerprint(d, disc_abs, fp);
    manifest_key(json_get(G.expected, "files"), mkey);
    logf_("disc 1 fingerprint %s", fp);
    char *exe_final = path_join(G.out, PRODUCT_GAME_EXE);
    char *boot_final = path_join(G.out, "data\\files\\1ST_READ.BIN");

    /* already built?  The same version and mode, and the installed exe and
     * boot file are the ones recorded.  With the game data installed, the
     * image no longer matters: the data file must verify against its
     * recorded SHA-256 (setup is run again to repair: a file damaged since,
     * the game says so, must not pass), and the choice not changed to in
     * place; if it does not, only the data is written again (review 4 A-3:
     * no compiler, no rebuild).  Reading in place, it is the same image as
     * before. */
    int same_build = 0;
    if (prev.version && !strcmp(prev.version, G.version) && prev.mode && !strcmp(prev.mode, G.fast ? "fast" : "lto") &&
        prev.exe_sha && prev.boot_sha) {
        char e1[65], e2[65];
        same_build = sha256_file(exe_final, e1) == 0 && !strcmp(e1, prev.exe_sha) &&
                     sha256_file(boot_final, e2) == 0 && !strcmp(e2, prev.boot_sha);
    }
    if (same_build && prev_data && G.data_choice != DATA_INPLACE) {
        char derr[1400] = "it is missing", sha[65] = "";
        int good = path_exists(data_final);
        if (good && !(prev.game_data_size > 0 && (double)file_size_u(data_final) == prev.game_data_size)) {
            snprintf(derr, sizeof derr, "it has the wrong length (an interrupted copy?)");
            good = 0;
        }
        if (good) {
            dprog pr = {"Checking the installed game data", 0};
            progress(0.25, "%s", pr.label);
            if (discdata_verify(data_final, data_progress, &pr, sha, derr, sizeof derr)) good = 0;
            else if (prev.game_data_sha && *prev.game_data_sha && _stricmp(sha, prev.game_data_sha)) {
                snprintf(derr, sizeof derr, "its SHA-256 is not the one recorded");
                good = 0;
            }
        }
        /* the set's other discs too (code review D2-2 N2): each recorded data
         * file verifies, else it is repaired here like disc 1's */
        int set_bad[SET_MAX + 1] = {0}, hashed = 0;
        const int nbad = g_set_total > 1 ? set_check_installed(json_get(prev.j, "set"), set_bad, &hashed) : 0;
        if (good && !nbad) {
            if (hashed) write_build_as_before(&prev, disc_abs);   /* N11: their times recorded for the quick check */
            progress(1, "Already built");
            write_update_check();
            if (G.cache_choice == CACHE_CLEAR) finish_cache();   /* asked for: nothing else to do */
            if (G.log) fclose(G.log);
            return 0;
        }
        if (good) repair_set_only(d, &prev, disc_abs, set_bad);
        repair_data(d, &prev, disc_abs, source_is_final, fp, mkey, exe_final, boot_final, data_final, derr, set_bad);
    } else if (same_build && !prev_data && G.data_choice != DATA_INSTALL && prev.disc && !strcmp(prev.disc, disc_abs) &&
               prev.disc_fp && !strcmp(prev.disc_fp, fp)) {
        /* read in place: every disc of the set must be where the game looks (N1) */
        const int bad = g_set_total > 1 ? set_inplace_bad(disc_abs) : 0;
        if (bad) set_inplace_fail(disc_abs, bad, "");
        if (g_set_total > 1) {
            /* D2-3 #1: the images chosen this time (another disc 2, say) are
             * the ones the game opens */
            char *dit = path_join(G.out, "data\\disc_image.txt"), *line = disc_image_txt(0, disc_abs);
            char *now = read_text(dit);
            if (!now || strcmp(now, line)) {
                if (write_atomic(dit, line, strlen(line))) fail("cannot write %s", dit);
                logf_("data\\disc_image.txt: the set's images written again");
            }
            free(now);
            free(line);
            free(dit);
        }
        progress(1, "Already built");
        write_update_check();
        if (G.cache_choice == CACHE_CLEAR) finish_cache();
        if (G.log) fclose(G.log);
        return 0;
    }

    /* 1. verify */
    G.work = xprintf("%s\\work", G.cache);
    /* marked as setup's own when setup creates it (review 4 A-7): the cache
     * clear removes nothing from a work\ it did not create */
    if (cc_work_prepare(G.cache)) fail("cannot create %s", G.work);
    progress(0.01, "Reading the disc image");
    identify(d);
    /* the game data: the console's question comes now, before the long steps */
    int want_data;
    if (source_is_final) want_data = 1;   /* the installed data is the only disc left */
    else if (G.data_choice != DATA_ASK) want_data = G.data_choice == DATA_INSTALL;
    else if (interactive()) {
        char sz[32];
        cc_format_size((int64_t)discdata_size_for(d), sz, sizeof sz);
        char *q = xprintf("Install the game data (%s, recommended)? The game then no longer needs your disc image. "
                          "(n: keep using the disc image where it is)", sz);
        want_data = ask_yes_no(q, 1);
        free(q);
    } else if (prev.game_data) want_data = prev_data;   /* an update keeps the earlier choice */
    else want_data = 1;                                 /* the default (also over a v0.7.17 install) */
    g_keep_set = g_set_total > 1 && want_data && prev_data && !source_is_final;
    if (g_set_total > 1 && want_data && !source_is_final) {
        /* code review D2-2 N1: the set is installed whole or read in place
         * whole, so the free space is checked for all its discs at once (a
         * data file there now is replaced or reused: only the difference) */
        int64_t need = 0;
        for (int n = 1; n <= g_set_total; n++) {
            char e2[1200];
            discimg *x = n == 1 ? d : g_set[n] ? discimg_open(g_set[n], e2, sizeof e2) : NULL;
            if (!x) continue;
            const int64_t sz = (int64_t)discdata_size_for(x);
            if (n > 1) discimg_close(x);
            char *p = set_data_path(n);
            const int64_t have = path_exists(p) ? file_size_u(p) : 0;
            free(p);
            if (sz > have) need += sz - have;
        }
        char *ddir = path_join(G.out, "data");
        mkdir_p(ddir);
        const int64_t fb = free_bytes(ddir);
        free(ddir);
        logf_("game data of the set: %lld bytes more needed, %lld free", (long long)need, (long long)fb);
        if (fb >= 0 && fb < need + 64ll * 1000 * 1000) {
            char sn[32], sh[32];
            cc_format_size(need, sn, sizeof sn);
            cc_format_size(fb, sh, sizeof sh);
            char *why = xprintf("The game data of the %d discs needs %s more and %s is free on that drive. ", g_set_total,
                                sn, sh);
            if (g_keep_set) set_keep_fail(why);
            const int bad = set_inplace_bad(disc_abs);
            if (bad) set_inplace_fail(disc_abs, bad, why);
            say("note: the game data was not installed: %sThe game reads your disc images where they are instead (keep "
                "them there).", why);
            free(why);
            want_data = 0;
        }
    }
    int verified = prev.disc_fp && !strcmp(prev.disc_fp, fp) && prev.manifest && !strcmp(prev.manifest, mkey);
    if (G.update && !verified && source_is_final && prev.manifest && !strcmp(prev.manifest, mkey) &&
        prev.game_data_sha && *prev.game_data_sha) {
        /* an update reading the installed game data (the image is gone): the
         * data was written from a checked disc under the same manifest; when it
         * still has its recorded SHA-256 it is that disc, so it is checked once
         * here (install_data then reuses the result), not file by file again */
        char sha[65] = "", derr[1400] = "";
        dprog pr = {"Checking the installed game data", 0};
        progress(0.02, "%s", pr.label);
        if (discdata_verify(data_final, data_progress, &pr, sha, derr, sizeof derr) == 0 &&
            !_stricmp(sha, prev.game_data_sha) && is_our_disc(data_final)) {
            verified = 1;
            memcpy(G.data_ok, sha, sizeof G.data_ok);
            logf_("update: the installed game data verifies (SHA-256 as recorded)");
        } else {
            fail_disc("The installed game data cannot be used (%s). This version stays installed: start " PRODUCT_STUB_EXE " "
                      "and choose your disc image to repair it, then update again.", derr[0] ? derr : "a different SHA-256");
        }
    }
    char *wboot = path_join(G.work, "1ST_READ.BIN"), *wdrv = path_join(G.work, KEEP_NAMES[1]);
    char sboot[65] = "", sdrv[65] = "";
    const jval *files = json_get(G.expected, "files");
    const char *want_boot = NULL, *want_drv = NULL;
    for (int i = 0; files && i < files->n; i++) {
        if (!_stricmp(json_str(&files->kids[i], "path"), KEEP_FILES[0])) want_boot = json_str(&files->kids[i], "sha256");
        if (!_stricmp(json_str(&files->kids[i], "path"), KEEP_FILES[1])) want_drv = json_str(&files->kids[i], "sha256");
    }
    if (!want_boot || !want_drv) fail("expected.json does not list %s and %s", KEEP_FILES[0], KEEP_FILES[1]);
    int have = sha256_file(wboot, sboot) == 0 && sha256_file(wdrv, sdrv) == 0 && !_stricmp(sboot, want_boot) &&
               !_stricmp(sdrv, want_drv);
    double tv = now_s();
    if (verified && have) {
        progress(0.25, "Disc already checked");
    } else {
        verify_files(d, !verified, 1, NULL);
        progress(0.25, "Disc checked: every file matches the original");
    }
    logf_("verify step: %.1f s", now_s() - tv);
    sha256_file(wboot, sboot);
    sha256_file(wdrv, sdrv);
    const char *disc_kind = discimg_kind(d);   /* a string literal */

    /* 1c. the game's icon, from the verified boot file */
    icon_prepare(wboot);

    /* 1b. the game data */
    char data_sha[65] = "";
    int64_t data_size = 0;
    int use_data = 0;
    if (want_data) use_data = install_data(d, data_final, source_is_final, prev.game_data_sha, data_sha, &data_size);
    discimg_close(d);
    if (want_data && !use_data && g_keep_set) set_keep_fail("The game data of disc 1 could not be written (see above). ");
    /* 1d. the set's other discs: checked, and installed beside disc 1's data */
    if (g_set_total > 1) {
        const int all = set_install(use_data, prev.j ? json_get(prev.j, "set") : NULL);
        if (use_data && !all) {
            /* a disc's data could not be installed (code review D2-2 N1): the
             * game finds the set only all in data\ or all beside disc 1's
             * image, so the whole set is read in place, or setup fails */
            const char *why = "The game data of every disc could not be installed (see above). ";
            if (source_is_final)
                fail_disc("%sDisc 1's image is not available to read the set in place. Free space on the drive of the "
                          "game folder, choose disc 1's image and run setup again.", why);
            const int bad = set_inplace_bad(disc_abs);
            if (bad) set_inplace_fail(disc_abs, bad, why);
            say("note: %sThe game reads all %d disc images where they are instead (keep them there).", why, g_set_total);
            use_data = 0;
            for (int n = 2; n <= g_set_total; n++) g_setrec[n].in_data = 0;
        }
        if (!use_data) {
            /* read in place: every image where the game looks (N1) */
            const int bad = set_inplace_bad(disc_abs);
            if (bad) set_inplace_fail(disc_abs, bad, "");
        }
    }
    /* what the game reads from now on: the boot check below runs on it */
    char *game_disc = use_data ? xstrdup(data_final) : xstrdup(disc_abs);

    /* 2. toolchain */
    double ts = now_s();
    progress(0.26, "Preparing the compiler");
    setup_toolchain();
    logf_("toolchain step: %.1f s (%s)", now_s() - ts, G.tc_dir);

    /* 3. translate */
    ts = now_s();
    translate(sboot, sdrv);
    logf_("translate step: %.1f s", now_s() - ts);

    /* 4-5. compile, link */
    ts = now_s();
    char *exe_new = path_join(G.work, PRODUCT_GAME_EXE);
    compile_and_link(exe_new);
    logf_("compile+link step: %.1f s", now_s() - ts);

    /* 6. exe hash */
    char esha[65];
    sha256_file(exe_new, esha);
    const jval *exp_exe = json_get(G.expected, "exe_sha256");
    char *ekey = xprintf("%s/%s", G.tc_id, G.fast ? "fast" : "lto");
    const char *want_exe = json_str(exp_exe, ekey);
    /* The build is reproducible: the same release and the same (verified)
     * disc give a byte-identical illbleed.exe on every PC, whatever the
     * folders, the job count or the time (docs/DEVELOPING.md "Reproducible
     * builds"; the release gate installs and compares).  A mismatch only
     * warns: the guest-state boot check below is what keeps a broken build
     * from being installed, and it still runs and still fails the install
     * on its own.  A different exe that boots and plays the same is not
     * worth refusing a player's install over (it would say the toolchain
     * or the package differs from the release's, which the log records). */
    int exe_match = want_exe ? !_stricmp(want_exe, esha) : -1;
    logf_("exe sha256 %s (official %s): %s", esha, want_exe ? want_exe : "none",
          exe_match > 0 ? "identical" : exe_match == 0 ? "DIFFERENT" : "no official hash");

    /* 7. boot check */
    ts = now_s();
    char bh[4096];
    {
        char *bdir = path_join(G.work, "bootcheck");
        boot_check(exe_new, wboot, game_disc, bdir, bh, sizeof bh);
        free(bdir);
    }
    logf_("boot step: %.1f s", now_s() - ts);
    if (exe_match > 0)
        say("Your build matches the official build exactly (SHA-256 %s)", esha);
    else if (exe_match == 0)
        say("warning: your build differs from the official build (SHA-256 %s, official %s). The boot check passed, "
            "so the game plays the same; please report this with logs\\setup.log", esha, want_exe);
    else
        say("No official SHA-256 for %s in this release: your build's SHA-256 is %s", ekey, esha);

    /* 8. install */
    progress(0.97, "Installing");
    char *dfiles = path_join(G.out, "data\\files");
    char *saves = path_join(G.out, "saves");
    mkdir_p(dfiles);
    mkdir_p(saves);
    char *tmpb = xprintf("%s.new", boot_final), *tmpe = xprintf("%s.new", exe_final);
    if (copy_file_u(wboot, tmpb) || move_replace(tmpb, boot_final, 40)) fail("cannot write %s", boot_final);
    if (copy_file_u(exe_new, tmpe) || move_replace(tmpe, exe_final, 40))
        fail("cannot replace %s: close " PRODUCT_NAME " if it is running and try again", exe_final);
    char *dit = path_join(G.out, "data\\disc_image.txt");
    /* relative (to data\) for the game data, so the game folder can move */
    char *line = disc_image_txt(use_data, disc_abs);
    if (write_atomic(dit, line, strlen(line))) fail("cannot write %s", dit);
    take_first_ini();
    char *ini = path_join(G.out, PRODUCT_INI);
    char *defini = path_join(G.setup_dir, "defaults\\" PRODUCT_INI);
    if (!path_exists(ini) && path_exists(defini)) copy_file_u(defini, ini);
    write_update_check();
    write_build(esha, disc_abs, fp, mkey, sboot, bh, disc_kind, use_data ? data_sha : NULL, data_size);
    if (!use_data && path_exists(data_final)) {
        /* reading in place (chosen, or the data could not be written): an
         * earlier install's data file goes, now that nothing names it */
        delete_u(data_final);
        say("Game data: removed the earlier installed copy (the game reads your disc image where it is)");
    }
    if (!use_data && g_set_total > 1) {
        /* code review D2-2 N7: the other discs' data too (only setup's own
         * files: data\<PRODUCT_DATA_EXTRA> and its .part, discs 2..m) */
        int removed = 0;
        for (int n = 2; n <= g_set_total; n++) {
            char *p = set_data_path(n), *part = xprintf("%s.part", p);
            if (path_exists(p)) {
                delete_u(p);
                removed++;
            }
            delete_u(part);
            free(part);
            free(p);
        }
        if (removed) say("Game data: removed the earlier installed copies of %d other disc(s) (the game reads your disc "
                         "images where they are)", removed);
    }
    /* 9. the installed game's Vulkan pipelines, built once now */
    build_pipelines(exe_final);
    progress(1, "Done: " PRODUCT_NAME " is ready");
    {
        char s[32];
        cc_format_size(data_size, s, sizeof s);
        if (use_data)
            say("Game data: %s in %s; the game no longer needs your disc image (you can move or delete it)", s,
                data_final);
        else
            say("Game data: not installed; the game reads your disc image where it is: %s (keep it there)", disc_abs);
    }
    logf_("total %.1f s", now_s() - G.t0);
    /* the game needs nothing in the cache (it reads game\ and the disc image);
     * a later build re-creates what it needs.  Never fails the install. */
    finish_cache();
    if (G.log) fclose(G.log);
    return 0;
}
