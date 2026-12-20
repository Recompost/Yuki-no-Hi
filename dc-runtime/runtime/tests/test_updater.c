/* The updater (updater.h): versions, SHA256SUMS.txt, GitHub's release JSON
 * (tests/updater/release_latest.json and variants of it), release notes as
 * plain text, zip entry names, the URLs it may contact.  No network.
 *
 *   test_updater [<tests/updater folder>]
 *   test_updater --fetch <test origin> <owner/name> <release folder>
 *       (tests/updater/test_update_flow.py: the check, the download, the
 *       verification and the unpacking against a local HTTP server; prints
 *       "fetch ok <version>" or "fetch failed: <why>"; exit 0 / 1) */
#include "updater.h"
#include "bugreport.h"
#include "game.h"       /* g_sh4rt_game */
#include "gamedesc.h"   /* game_update_repo */
#include "hostopt.h"    /* hostopt_update_check_chosen */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_STR(got, want) do { \
    const char *g_ = (got), *w_ = (want); \
    if (!strcmp(g_, w_)) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: \"%s\", expected \"%s\"\n", __FILE__, __LINE__, g_, w_); } \
} while (0)

static int newer(const char *a, const char *b) { return upd_is_newer(a, b); }

static void test_versions(void) {
    upd_ver v;
    CHECK(upd_ver_parse("1.2.3", &v) && v.major == 1 && v.minor == 2 && v.patch == 3 && !v.pre[0] && !v.dev);
    CHECK(upd_ver_parse("v0.7.24", &v) && v.minor == 7 && v.patch == 24);
    CHECK(upd_ver_parse("1.0.0-rc.2", &v) && !strcmp(v.pre, "rc.2") && !v.dev);
    CHECK(upd_ver_parse("v0.7.24-3-gabc1234", &v) && v.patch == 24 && !v.pre[0] && v.dev);
    CHECK(upd_ver_parse("v0.7.24-3-gabc1234-dirty", &v) && v.dev && !v.pre[0]);
    CHECK(upd_ver_parse("v0.7.24-dirty", &v) && v.dev && !v.pre[0]);
    CHECK(upd_ver_parse("v1.0.0-rc1-2-g0123abcd", &v) && v.dev && !strcmp(v.pre, "rc1"));
    CHECK(upd_ver_parse("v0.7.24 (no git)", &v) && v.patch == 24);
    CHECK(upd_ver_parse("1.0.0+build.5", &v) && !v.pre[0]);
    CHECK(!upd_ver_parse("unknown", &v));
    CHECK(!upd_ver_parse("1.0", &v));
    CHECK(!upd_ver_parse("1.0.0-", &v));
    CHECK(upd_ver_parse("1.0.0-a b", &v) && !strcmp(v.pre, "a"));   /* text after a space: ignored */
    CHECK(!upd_ver_parse("1.0.0-a_b", &v));
    CHECK(!upd_ver_parse("1.0.0x", &v));
    CHECK(!upd_ver_parse("1234567890.0.0", &v));
    /* order */
    CHECK(newer("1.0.0", "0.7.24") == 1);
    CHECK(newer("0.7.24", "1.0.0") == 0);
    CHECK(newer("1.0.0", "1.0.0") == 0);
    CHECK(newer("v1.0.0", "1.0.0") == 0);
    CHECK(newer("1.0.10", "1.0.9") == 1);    /* numeric, not text */
    CHECK(newer("1.10.0", "1.9.9") == 1);
    CHECK(newer("1.0.0", "1.0.0-rc1") == 1);   /* a release is above its pre-releases */
    CHECK(newer("1.0.0-rc.2", "1.0.0-rc.1") == 1);
    CHECK(newer("1.0.0-rc.10", "1.0.0-rc.9") == 1);
    CHECK(newer("1.0.0-beta", "1.0.0-alpha") == 1);
    CHECK(newer("1.0.0-alpha.1", "1.0.0-alpha") == 1);
    CHECK(newer("1.0.0-alpha.beta", "1.0.0-alpha.1") == 1);   /* alphanumeric above numeric */
    CHECK(newer("0.7.24", "v0.7.24-3-gabc1234") == 0);         /* a dev build after the tag is not behind it */
    CHECK(newer("0.7.25", "v0.7.24-3-gabc1234") == 1);
    CHECK(newer("1.0.0", "v1.0.0-rc1-2-g0123abcd") == 1);
    CHECK(newer("1.0.0", "unknown") == -1);
    CHECK(newer("x", "1.0.0") == -1);
}

static void test_sums(void) {
    const char *h1 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char sums[1024], out[65];
    snprintf(sums, sizeof sums,
             "%s  recomplauncher.json\n"
             "%s  STILLBLEED-v1.0.1-Windows-x64.zip\r\n"
             "\n",
             "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
             "0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef");
    CHECK(upd_sums_find(sums, strlen(sums), "STILLBLEED-v1.0.1-Windows-x64.zip", out) == 1);
    CHECK_STR(out, h1);
    CHECK(upd_sums_find(sums, strlen(sums), "STILLBLEED-v1.0.2-Windows-x64.zip", out) == 0);
    CHECK(upd_sums_find(sums, strlen(sums), "STILLBLEED-v1.0.1-Windows-x64.zi", out) == 0);   /* whole name only */
    snprintf(sums, sizeof sums, "%s *a.zip\n", h1);
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == 1);
    snprintf(sums, sizeof sums, "%s a.zip\n", h1);   /* one space */
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == 1);
    snprintf(sums, sizeof sums, "%s  a.zip\n%s  a.zip\n", h1, h1);   /* twice, the same: fine */
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == 1);
    snprintf(sums, sizeof sums, "%s  a.zip\n%s  a.zip\n", h1,
             "1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == -1);   /* twice, two hashes */
    snprintf(sums, sizeof sums, "<html>not found</html>\n");
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == -1);
    snprintf(sums, sizeof sums, "0123  a.zip\n");
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == -1);
    snprintf(sums, sizeof sums, "g123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef  a.zip\n");
    CHECK(upd_sums_find(sums, strlen(sums), "a.zip", out) == -1);
    CHECK(upd_sums_find("", 0, "a.zip", out) == 0);
}

static char *read_file(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)sz + 1);
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); b = NULL; }
    fclose(f);
    if (b) { b[sz] = 0; *n = (size_t)sz; }
    return b;
}

/* the fixture with one substring replaced */
static int parse_variant(const char *fx, const char *from, const char *to, upd_release *r, char *err) {
    const char *p = strstr(fx, from);
    if (!p) { fprintf(stderr, "fixture has no \"%s\"\n", from); return 99; }
    size_t n = strlen(fx) - strlen(from) + strlen(to);
    char *v = (char *)malloc(n + 1);
    memcpy(v, fx, (size_t)(p - fx));
    strcpy(v + (p - fx), to);
    strcat(v, p + strlen(from));
    int rc = upd_release_parse(v, strlen(v), "https://github.com/example-owner/STILLBLEED/releases/download/", r, err, 300);
    free(v);
    return rc;
}

static void test_release(const char *dir) {
    static upd_release r;
    char err[300] = "", path[1024];
    size_t n = 0;
    snprintf(path, sizeof path, "%s/release_latest.json", dir);
    char *fx = read_file(path, &n);
    CHECK(fx != NULL);
    if (!fx) return;
    const char *base = "https://github.com/example-owner/STILLBLEED/releases/download/";
    CHECK(upd_release_parse(fx, n, base, &r, err, sizeof err) == 0);
    if (err[0]) fprintf(stderr, "  (%s)\n", err);
    CHECK_STR(r.version, "1.0.1");
    CHECK_STR(r.tag, "v1.0.1");
    CHECK_STR(r.title, "STILLBLEED 1.0.1");
    CHECK_STR(r.zip.name, "STILLBLEED-v1.0.1-Windows-x64.zip");
    CHECK(r.zip.size == 15123456);
    CHECK_STR(r.sums.url, "https://github.com/example-owner/STILLBLEED/releases/download/v1.0.1/SHA256SUMS.txt");
    CHECK_STR(r.notes, "v1.0.1\n\nFixed\n\n- One-hit kills: the doll dies at once (#12).\n- Caf\xc3\xa9 \xf0\x9f\x98\x80 text");
    /* the owner's name in another case is the same repository */
    CHECK(upd_release_parse(fx, n, "https://github.com/Example-Owner/STILLBLEED/releases/download/", &r, err,
                            sizeof err) == 0);
    /* refused */
    CHECK(parse_variant(fx, "\"draft\": false", "\"draft\": true", &r, err) != 0);
    CHECK(parse_variant(fx, "\"prerelease\": false", "\"prerelease\": true", &r, err) != 0);
    CHECK(parse_variant(fx, "\"prerelease\": false,", "", &r, err) != 0);   /* not stated: not offered */
    CHECK(parse_variant(fx, "\"tag_name\": \"v1.0.1\"", "\"tag_name\": \"v1.0.1-rc1\"", &r, err) != 0);
    CHECK(parse_variant(fx, "\"tag_name\": \"v1.0.1\"", "\"tag_name\": \"nightly\"", &r, err) != 0);
    CHECK(parse_variant(fx, "https://github.com/example-owner/STILLBLEED/releases/download/v1.0.1/STILLBLEED-v1.0.1",
                        "https://evil.example/example-owner/STILLBLEED/releases/download/v1.0.1/STILLBLEED-v1.0.1", &r,
                        err) != 0);
    CHECK(parse_variant(fx, "https://github.com/example-owner/STILLBLEED/releases/download/v1.0.1/SHA256SUMS.txt",
                        "https://github.com/other/STILLBLEED/releases/download/v1.0.1/SHA256SUMS.txt", &r, err) != 0);
    CHECK(parse_variant(fx, "\"size\": 15123456", "\"size\": 900000000", &r, err) != 0);   /* over UPD_ZIP_MAX */
    CHECK(parse_variant(fx, "\"size\": 400", "\"size\": 900000", &r, err) != 0);            /* sums too large */
    CHECK(parse_variant(fx, "\"name\": \"SHA256SUMS.txt\"", "\"name\": \"sums.txt\"", &r, err) != 0);
    CHECK(parse_variant(fx, "\"name\": \"recomplauncher.json\"", "\"name\": \"SHA256SUMS.txt\"", &r, err) != 0);   /* twice */
    CHECK(parse_variant(fx, "\"name\": \"STILLBLEED-v1.0.1-Windows-x64.zip\"",
                        "\"name\": \"STILLBLEED-v1.0.1-Windows-x64-candidate.zip\"", &r, err) != 0);
    CHECK(parse_variant(fx, "\"assets\": [", "\"assets\": [}", &r, err) != 0);   /* not JSON */
    CHECK(upd_release_parse("[]", 2, base, &r, err, sizeof err) != 0);
    CHECK(upd_release_parse("", 0, base, &r, err, sizeof err) != 0);
    CHECK(upd_release_parse("{\"tag_name\":\"v1.0.0\"} x", 22, base, &r, err, sizeof err) != 0);
    /* a deep nest is refused, not a stack overflow */
    {
        static char deep[4096];
        int k = 0;
        for (; k < 2000; k++) deep[k] = '[';
        deep[k] = 0;
        CHECK(upd_release_parse(deep, strlen(deep), base, &r, err, sizeof err) != 0);
    }
    free(fx);
    /* top-level helpers (build.json, expected.json) */
    char s[64];
    int b = -1;
    const char *bj = "{\"version\": \"1.0.0\", \"launcher\": true, \"n\": 3}";
    CHECK(upd_json_str(bj, strlen(bj), "version", s, sizeof s) == 1 && !strcmp(s, "1.0.0"));
    CHECK(upd_json_str(bj, strlen(bj), "n", s, sizeof s) == 0);
    CHECK(upd_json_str(bj, strlen(bj), "missing", s, sizeof s) == 0);
    CHECK(upd_json_bool(bj, strlen(bj), "launcher", &b) == 1 && b == 1);
    CHECK(upd_json_bool("nope", 4, "launcher", &b) == -1);
}

static void test_notes(void) {
    char o[64];
    upd_plain_notes("# Title\n**bold** and `code` and [link](http://x)", o, sizeof o);
    CHECK_STR(o, "Title\nbold and code and link");
    upd_plain_notes("a\x01\x1b[31mb\r\nc\n\n\n", o, sizeof o);
    CHECK_STR(o, "a[31mb\nc");
    upd_plain_notes("[not a link] (x)", o, sizeof o);
    CHECK_STR(o, "[not a link] (x)");
    upd_plain_notes(NULL, o, sizeof o);
    CHECK_STR(o, "");
    char small[12];
    upd_plain_notes("abcdefghijklmnopqrstuvwxyz", small, sizeof small);
    CHECK_STR(small, "abcdefgh...");
    upd_plain_notes("abcdefg\xc3\xa9\xc3\xa9\xc3\xa9", small, sizeof small);   /* never half a character */
    CHECK_STR(small, "abcdefg...");
}

static void test_names(void) {
    CHECK(upd_zip_name_ok("STILLBLEED/"));
    CHECK(upd_zip_name_ok("STILLBLEED/STILLBLEED.exe"));
    CHECK(upd_zip_name_ok("STILLBLEED/setup/runtime/lib/libsh4rt.a"));
    CHECK(upd_zip_name_ok("STILLBLEED/setup/python/"));
    CHECK(upd_zip_name_ok("STILLBLEED/setup/translator/recomp/a.b.py"));
    CHECK(!upd_zip_name_ok(""));
    CHECK(!upd_zip_name_ok("STILLBLEED.exe"));                  /* outside STILLBLEED/ */
    CHECK(!upd_zip_name_ok("other/STILLBLEED.exe"));
    CHECK(!upd_zip_name_ok("/STILLBLEED/x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/../x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/setup/../../x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/./x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/..\\x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/setup\\x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/C:/Windows/x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/x:stream"));
    CHECK(!upd_zip_name_ok("STILLBLEED//x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/x."));
    CHECK(!upd_zip_name_ok("STILLBLEED/x "));
    CHECK(!upd_zip_name_ok("STILLBLEED/ x"));
    CHECK(!upd_zip_name_ok("STILLBLEED/CON"));
    CHECK(!upd_zip_name_ok("STILLBLEED/nul.txt"));
    CHECK(!upd_zip_name_ok("STILLBLEED/setup/com1.exe"));
    CHECK(!upd_zip_name_ok("STILLBLEED/LPT9"));
    CHECK(upd_zip_name_ok("STILLBLEED/console.txt"));
    CHECK(upd_zip_name_ok("STILLBLEED/COM10"));
    CHECK(!upd_zip_name_ok("STILLBLEED/a*b"));
    CHECK(!upd_zip_name_ok("STILLBLEED/a\x01"));
    char longn[260];
    memset(longn, 'a', sizeof longn);
    memcpy(longn, "STILLBLEED/", 11);
    longn[259] = 0;
    CHECK(!upd_zip_name_ok(longn));
}

/* another game's release: its own zip name and folder, and not STILLBLEED's */
static void test_game_names(void) {
    const int was = g_sh4rt_game;
    CHECK_STR(game_zip_prefix(), "STILLBLEED");
    CHECK_STR(game_zip_dir(), "STILLBLEED");
    g_sh4rt_game = SH4RT_GAME_D2;
    const char *dir = game_zip_dir(), *pre = game_zip_prefix();
    char n[300], js[2400], err[512] = "";
    CHECK(strcmp(dir, "STILLBLEED") && strcmp(pre, "STILLBLEED") && strcmp(game_product(), "STILLBLEED"));
    snprintf(n, sizeof n, "%s/%s", dir, game_stub_exe());
    CHECK(upd_zip_name_ok(n));
    snprintf(n, sizeof n, "%s/../x", dir);
    CHECK(!upd_zip_name_ok(n));
    snprintf(n, sizeof n, "%sx/y", dir);
    CHECK(!upd_zip_name_ok(n));
    CHECK(!upd_zip_name_ok(dir));
    CHECK(!upd_zip_name_ok("STILLBLEED/STILLBLEED.exe"));
    static upd_release r;
    const char *base = "https://github.com/o/r/releases/download/";
    for (int other = 0; other < 2; other++) {
        snprintf(n, sizeof n, "%s-v1.0.1-Windows-x64.zip", other ? "STILLBLEED" : pre);
        snprintf(js, sizeof js,
                 "{\"tag_name\": \"v1.0.1\", \"draft\": false, \"prerelease\": false, \"assets\": ["
                 "{\"name\": \"%s\", \"size\": 100, \"browser_download_url\": \"%sv1.0.1/%s\"},"
                 "{\"name\": \"SHA256SUMS.txt\", \"size\": 100, \"browser_download_url\": \"%sv1.0.1/SHA256SUMS.txt\"}]}",
                 n, base, n, base);
        CHECK((upd_release_parse(js, strlen(js), base, &r, err, sizeof err) == 0) == !other);
    }
    g_sh4rt_game = was;
}

static void test_urls(void) {
    CHECK(upd_url_allowed("https://api.github.com/repos/o/r/releases/latest", NULL));
    CHECK(upd_url_allowed("https://github.com/o/r/releases/download/v1/a.zip", NULL));
    CHECK(upd_url_allowed("https://objects.githubusercontent.com/x?y=1", NULL));
    CHECK(upd_url_allowed("https://release-assets.githubusercontent.com/x", NULL));
    CHECK(upd_url_allowed("https://GitHub.com/o/r", NULL));
    CHECK(!upd_url_allowed("http://github.com/o/r", NULL));                 /* not TLS */
    CHECK(!upd_url_allowed("https://github.com.evil.example/o", NULL));
    CHECK(!upd_url_allowed("https://evilgithub.com/o", NULL));
    CHECK(!upd_url_allowed("https://github.com@evil.example/o", NULL));
    CHECK(!upd_url_allowed("https://user@github.com/o", NULL));
    CHECK(!upd_url_allowed("https://github.com:8443/o", NULL));
    CHECK(!upd_url_allowed("https://github.com", NULL));
    CHECK(!upd_url_allowed("https://github.com\\@evil/", NULL));
    CHECK(!upd_url_allowed("https://github.com/a b", NULL));
    CHECK(!upd_url_allowed("https://raw.githubusercontent.com/o/r/x", NULL));
    CHECK(!upd_url_allowed("ftp://github.com/x", NULL));
    CHECK(!upd_url_allowed(NULL, NULL));
    CHECK(upd_url_allowed("http://127.0.0.1:8080/x", "http://127.0.0.1:8080"));
    CHECK(!upd_url_allowed("http://127.0.0.1:8081/x", "http://127.0.0.1:8080"));
    CHECK(!upd_url_allowed("http://127.0.0.1:80800/x", "http://127.0.0.1:8080"));
    CHECK(!upd_url_allowed("https://github.com/x", "http://127.0.0.1:8080"));   /* test mode: only the test origin */
    CHECK(upd_test_base_ok("http://127.0.0.1:8080"));
    CHECK(upd_test_base_ok("http://localhost:1"));
    CHECK(!upd_test_base_ok("http://127.0.0.1:8080/"));
    CHECK(!upd_test_base_ok("http://example.com:8080"));
    CHECK(!upd_test_base_ok("https://127.0.0.1:8080"));
    CHECK(!upd_test_base_ok("http://127.0.0.1:"));
    CHECK(!upd_test_base_ok("http://127.0.0.1:99999"));
    CHECK(!upd_test_base_ok("http://127.0.0.10:80"));
    CHECK(!upd_test_base_ok(NULL));
}

static int fetch_mode(const char *base, const char *repo, const char *root) {
    static upd_release r;
    char err[512] = "";
    if (updater_test_check(base, repo, &r, err, sizeof err)) {
        printf("check failed: %s\n", err);
        return 1;
    }
    printf("release %s (%s), newer than 1.0.0: %d\n", r.version, r.zip.name, upd_is_newer(r.version, "1.0.0"));
    if (updater_test_fetch(base, &r, root, err, sizeof err)) {
        printf("fetch failed: %s\n", err);
        return 1;
    }
    printf("fetch ok %s\n", r.version);
    return 0;
}

/* a game not updated from inside (gamedesc.h update_repo "") asks no
 * update question at its first launch.  Last: the updater's state is set up
 * once, for the game running at that moment (STILLBLEED's question stays, as
 * its tests/updater flows check) */
static void test_first_launch_no_repo(void) {
    g_sh4rt_game = SH4RT_GAME_OTHER;
    CHECK(game_update_repo()[0] == 0);
    if (!getenv("STILLBLEED_UPDATE_TEST_API") && !hostopt_update_check_chosen()) CHECK(updater_first_launch_open() == 0);
}

int main(int argc, char **argv) {
    if (argc >= 5 && !strcmp(argv[1], "--fetch")) return fetch_mode(argv[2], argv[3], argv[4]);
    const char *dir = argc >= 2 ? argv[1] : "tests/updater";
    test_versions();
    test_sums();
    test_release(dir);
    test_notes();
    test_names();
    test_game_names();
    test_urls();
    test_first_launch_no_repo();
    printf("test_updater: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
