/* test_setup_cache: the installer's build-cache clear (tools/setup/cacheclean.c).
 *
 *   test_setup_cache <scratch folder>
 *
 * Path refusals (empty, relative, drive and share roots, the user profile,
 * LOCALAPPDATA and the folders above them, a cache that is a junction to a
 * protected folder), the launcher's data folder kept, and a clear of a fake
 * cache in the scratch folder: only setup's entries go, a junction inside
 * the cache is removed as a link and its target survives, a locked file is
 * reported without failing. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "cacheclean.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...)                                   \
    do {                                                \
        if (c) printf("ok    ");                        \
        else { printf("FAIL  "); fails++; }             \
        printf(__VA_ARGS__);                            \
        printf("\n");                                   \
    } while (0)

static const char *TC = "llvm-mingw-test-id";

static int64_t put(const char *base, const char *rel, size_t n) {
    char *p = path_join(base, rel);
    char *d = path_dir(p);
    mkdir_p(d);
    char *buf = (char *)calloc(1, n ? n : 1);
    write_all(p, buf, n);
    free(buf);
    free(d);
    free(p);
    return (int64_t)n;
}

static int exists(const char *base, const char *rel) {
    char *p = rel ? path_join(base, rel) : xstrdup(base);
    int r = path_exists(p);
    free(p);
    return r;
}

static int junction(const char *link, const char *target) {
    char *cmd = xprintf("cmd /c mklink /J \"%s\" \"%s\" >nul 2>nul", link, target);
    wchar_t *w = u2w(cmd);
    int r = _wsystem(w);
    free(w);
    free(cmd);
    DWORD a = GetFileAttributesW(u2w(link));
    return r == 0 && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

static void logl(void *u, const char *line) {
    (void)u;
    printf("      | %s\n", line);
}

/* removes a scratch tree; junctions are removed as links (never followed) */
static void scrub(const char *p) {
    cc_result r;
    (void)r;
    rm_rf(p);
}

static void test_refusals(const char *base) {
    const char *prot[] = {"C:\\Users\\Bob", "C:\\Users\\Bob\\AppData\\Local", "C:\\Windows"};
    struct { const char *path; int refused; } cases[] = {
        {"", 1},
        {"   ", 1},
        {"relative\\cache", 1},
        {"C:", 1},
        {"C:\\", 1},
        {"c:/", 1},
        {"D:\\", 1},
        {"\\\\server\\share", 1},
        {"\\\\server\\share\\", 1},
        {"C:\\Users\\Bob", 1},                          /* the user profile */
        {"C:\\Users\\Bob\\", 1},
        {"c:\\users\\bob", 1},
        {"C:\\Users", 1},                               /* above the profile */
        {"C:\\Users\\Bob\\AppData\\Local", 1},          /* LOCALAPPDATA */
        {"C:\\Users\\Bob\\AppData\\Local\\", 1},
        {"C:\\Users\\Bob\\AppData", 1},                 /* above LOCALAPPDATA */
        {"C:\\Windows", 1},
        {"C:\\Users\\Bob\\AppData\\Local\\STILLBLEED", 0},
        {"C:\\Users\\Bob\\AppData\\Local\\STILLBLEED\\", 0},
        {"C:\\Users\\Bobby", 0},                        /* a prefix, not a parent */
        {"D:\\Games\\STILLBLEED-cache", 0},
        {"\\\\server\\share\\cache", 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const char *why = cc_refusal(cases[i].path, prot, 3);
        CHECK((why != NULL) == cases[i].refused, "refusal '%s': %s", cases[i].path, why ? why : "allowed");
    }
    CHECK(cc_refusal(NULL, prot, 3) != NULL, "refusal NULL");

    /* with this process's environment */
    char *up = NULL, *la = NULL;
    {
        const wchar_t *v = _wgetenv(L"USERPROFILE");
        if (v) up = w2u(v);
        v = _wgetenv(L"LOCALAPPDATA");
        if (v) la = w2u(v);
    }
    if (up) CHECK(cc_refusal_env(up, NULL, 0) != NULL, "env: %%USERPROFILE%% refused");
    if (la) {
        CHECK(cc_refusal_env(la, NULL, 0) != NULL, "env: %%LOCALAPPDATA%% refused");
        char *d = xprintf("%s\\STILLBLEED", la);
        CHECK(cc_refusal_env(d, NULL, 0) == NULL, "env: %%LOCALAPPDATA%%\\STILLBLEED allowed");
        free(d);
    }
    {
        const char *extra[1] = {"D:\\Games\\STILLBLEED\\game"};
        CHECK(cc_refusal_env("D:\\Games\\STILLBLEED", extra, 1) != NULL, "env: a folder above the game folder refused");
        CHECK(cc_refusal_env("D:\\Games\\STILLBLEED\\game", extra, 1) != NULL, "env: the game folder refused");
    }

    /* a cache that is a junction to a protected folder: refused by its final path */
    char *pf = path_join(base, "profile");
    char *lk = path_join(base, "cache-link");
    mkdir_p(pf);
    if (junction(lk, pf)) {
        const char *p2[1] = {pf};
        CHECK(cc_refusal(lk, p2, 1) != NULL, "a junction to the profile refused (%s)", cc_refusal(lk, p2, 1));
        char *inside = path_join(lk, "sub");
        CHECK(cc_refusal(lk, p2, 1) != NULL && cc_refusal(inside, p2, 1) == NULL,
              "a folder inside it is not the profile itself");
        free(inside);
    } else {
        CHECK(0, "mklink /J failed: cannot test the junction refusal");
    }
    free(pf);
    free(lk);
    free(up);
    free(la);
}

static void test_root_owner(void) {
    const char *la = "C:\\Users\\Bob\\AppData\\Local";
    CHECK(cc_root_is_ours("C:\\Users\\Bob\\AppData\\Local\\STILLBLEED", la, NULL, 0) == 1, "root: the default folder is setup's");
    CHECK(cc_root_is_ours("c:\\users\\bob\\appdata\\local\\stillbleed\\", la, "", 0) == 1, "root: any spelling of it");
    CHECK(cc_root_is_ours("C:\\Users\\Bob\\AppData\\Local\\STILLBLEED", la, "C:\\Users\\Bob\\AppData\\Local\\STILLBLEED", 0) == 0,
          "root: RECOMPLAUNCHER_DATA is the launcher's, even there");
    CHECK(cc_root_is_ours("D:\\Launcher\\data\\stillbleed", la, "D:\\Launcher\\data\\stillbleed", 0) == 0,
          "root: the launcher's data folder is kept");
    CHECK(cc_root_is_ours("C:\\Users\\Bob\\AppData\\Local\\STILLBLEED", la, NULL, 1) == 0, "root: --launcher keeps it");
    CHECK(cc_root_is_ours("D:\\my-cache", la, NULL, 0) == 0, "root: a --cache folder of the user's is kept");
    CHECK(cc_root_is_ours("D:\\my-cache", NULL, NULL, 0) == 0, "root: no LOCALAPPDATA");
}

static void test_names(void) {
    const char *h = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF";
    char b[128];
    snprintf(b, sizeof b, "%s.o", h);
    CHECK(cc_is_obj_name(b), "obj: <hex>.o");
    snprintf(b, sizeof b, "%s.o.1234.tmp", h);
    CHECK(cc_is_obj_name(b), "obj: <hex>.o.<pid>.tmp");
    CHECK(!cc_is_obj_name("readme.o"), "obj: other names are not ours");
    snprintf(b, sizeof b, "%s.obj", h);
    CHECK(!cc_is_obj_name(b), "obj: .obj is not ours");
    char s[32];
    cc_format_size(435417323, s, sizeof s);
    CHECK(!strcmp(s, "435 MB"), "size %s", s);
    cc_format_size(1188056838, s, sizeof s);
    CHECK(!strcmp(s, "1.19 GB"), "size %s", s);
}

static void test_clear(const char *base) {
    char *cache = path_join(base, "cache");
    char *victim = path_join(base, "victim");
    char *tcd = xprintf("toolchain\\%s", TC);
    int64_t ours = 0;
    char rel[256];
    snprintf(rel, sizeof rel, "%s\\bin\\clang.exe", tcd);
    ours += put(cache, rel, 3000);
    snprintf(rel, sizeof rel, "%s\\.stillbleed-toolchain", tcd);
    ours += put(cache, rel, 20);
    snprintf(rel, sizeof rel, "toolchain\\%s.zip.part", TC);
    ours += put(cache, rel, 500);
    ours += put(cache, "toolchain\\llvm-mingw-older\\.stillbleed-toolchain", 10);   /* an older release's */
    ours += put(cache, "toolchain\\llvm-mingw-older\\lib\\x.a", 700);
    put(cache, "toolchain\\stranger\\keep.txt", 5);   /* no marker: not ours */
    put(cache, "work\\.stillbleed-work", 0);         /* setup created work\ */
    ours += put(cache, "work\\1ST_READ.BIN", 1400);
    ours += put(cache, "work\\gen\\funcs_000.c", 2000);
    ours += put(cache, "work\\gen.stamp", 64);
    ours += put(cache, "work\\compile-3.log", 9);
    ours += put(cache, "work\\illbleed.exe.tmp1a2b3c", 11);
    ours += put(cache, "work\\bootcheck\\log.txt", 30);
    put(cache, "work\\notes.txt", 7);   /* not setup's */
    const char *h = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    snprintf(rel, sizeof rel, "obj\\%s.o", h);
    ours += put(cache, rel, 4096);
    put(cache, "obj\\readme.txt", 3);
    /* a junction inside the cache, named like setup's folders, to a folder
     * outside it: the link goes, the target and its file stay */
    put(victim, "precious.txt", 123);
    char *jl = path_join(cache, "work\\gen.new");
    int have_j = junction(jl, victim);
    CHECK(have_j, "junction work\\gen.new -> victim");
    /* and one named like nothing of setup's: left alone entirely */
    char *jl2 = path_join(cache, "work\\elsewhere");
    junction(jl2, victim);
    /* a junction nested inside one of setup's folders (review 4 nit): the
     * folder goes, the link inside it goes as a link, its target stays */
    char *jl3 = path_join(cache, "work\\gen\\deeper\\nested");
    {
        char *d = path_join(cache, "work\\gen\\deeper");
        mkdir_p(d);
        free(d);
    }
    CHECK(junction(jl3, victim), "junction work\\gen\\deeper\\nested -> victim");

    int64_t sz = cc_size(cache, TC);
    CHECK(sz == ours, "cc_size %lld == the files setup made %lld (the junction's target not counted)", (long long)sz,
          (long long)ours);

    cc_result r;
    int rc = cc_clear(cache, TC, 0, logl, NULL, &r);
    CHECK(rc == 0 && r.failed == 0, "clear: rc %d, %d failed", rc, r.failed);
    CHECK(r.bytes_freed == ours, "clear: %lld bytes freed, expected %lld", (long long)r.bytes_freed, (long long)ours);
    CHECK(exists(victim, "precious.txt"), "clear: the junction's target survives");
    CHECK(!exists(cache, "work\\gen"), "clear: work\\gen with a junction nested inside it is gone");
    CHECK(exists(cache, "work\\.stillbleed-work"), "clear: work\\ keeps its marker while other files remain in it");
    CHECK(!exists(cache, "work\\gen.new"), "clear: the junction itself is gone");
    CHECK(exists(cache, "work\\elsewhere") && exists(cache, "work\\elsewhere\\precious.txt"),
          "clear: a junction with a name that is not setup's stays");
    CHECK(exists(cache, "work\\notes.txt"), "clear: a file setup did not make stays");
    CHECK(exists(cache, "toolchain\\stranger\\keep.txt"), "clear: a toolchain folder without the marker stays");
    CHECK(!exists(cache, "toolchain\\llvm-mingw-older"), "clear: an older toolchain with the marker goes");
    snprintf(rel, sizeof rel, "%s", tcd);
    CHECK(!exists(cache, rel), "clear: the pinned toolchain goes");
    CHECK(!exists(cache, "work\\gen") && !exists(cache, "work\\1ST_READ.BIN") && !exists(cache, "work\\compile-3.log"),
          "clear: work's entries go");
    CHECK(exists(cache, "obj\\readme.txt") && !exists(cache, "obj\\0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef.o"),
          "clear: objects go, other files in obj stay");
    CHECK(exists(cache, NULL), "clear: the cache folder stays (not ours to remove)");
    CHECK(r.foreign >= 4, "clear: %d entries reported as not setup's", r.foreign);

    /* a top-level folder that is a junction: removed as a link, never entered */
    char *cache2 = path_join(base, "cache2");
    char *victim2 = path_join(base, "victim2");
    put(victim2, "1ST_READ.BIN", 77);
    mkdir_p(cache2);
    char *w2 = path_join(cache2, "work");
    if (junction(w2, victim2)) {
        rc = cc_clear(cache2, TC, 1, logl, NULL, &r);
        CHECK(rc == 0 && exists(victim2, "1ST_READ.BIN") && !exists(cache2, "work"),
              "clear: <cache>\\work as a junction: the link goes, 1ST_READ.BIN behind it stays");
        CHECK(!exists(cache2, NULL), "clear: an emptied cache folder of setup's is removed");
    } else {
        CHECK(0, "mklink /J failed for cache2\\work");
    }

    /* the cache folder itself as a junction (a user's choice): cleared through, kept */
    char *real3 = path_join(base, "real3");
    char *cache3 = path_join(base, "cache3");
    put(real3, "work\\.stillbleed-work", 0);
    put(real3, "work\\link.rsp", 10);
    if (junction(cache3, real3)) {
        rc = cc_clear(cache3, TC, 1, logl, NULL, &r);
        CHECK(rc == 0 && !exists(real3, "work") && exists(cache3, NULL) && exists(real3, NULL),
              "clear: a cache folder that is a junction is cleared but not removed");
    }

    /* the launcher's folder: emptied, never removed */
    char *cache4 = path_join(base, "cache4");
    put(cache4, "obj\\0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef.o", 8);
    rc = cc_clear(cache4, TC, 0, logl, NULL, &r);
    CHECK(rc == 0 && exists(cache4, NULL) && !exists(cache4, "obj"), "clear: remove_root 0 keeps the emptied folder");

    /* a locked file: reported, the rest goes, no crash; a second clear finishes */
    char *cache5 = path_join(base, "cache5");
    put(cache5, "work\\.stillbleed-work", 0);
    put(cache5, "work\\illbleed.exe", 100);
    put(cache5, "work\\link.rsp", 10);
    char *locked = path_join(cache5, "work\\illbleed.exe");
    wchar_t *wl = u2w(locked);
    HANDLE hl = CreateFileW(wl, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    rc = cc_clear(cache5, TC, 1, logl, NULL, &r);
    CHECK(hl != INVALID_HANDLE_VALUE && rc == 1 && r.failed >= 1 && r.bytes_left == 100 && r.bytes_freed == 10 &&
              exists(cache5, "work\\illbleed.exe") && !exists(cache5, "work\\link.rsp"),
          "clear: a file in use is reported (rc %d, %d failed, %lld left), the rest is removed", rc, r.failed,
          (long long)r.bytes_left);
    if (hl != INVALID_HANDLE_VALUE) CloseHandle(hl);
    rc = cc_clear(cache5, TC, 1, logl, NULL, &r);
    CHECK(rc == 0 && !exists(cache5, NULL), "clear: once closed, a second clear removes it");
    free(wl);
    free(locked);

    /* review 4 A-7: a work\ setup did not create (no marker) is left whole,
     * though its names are setup's; cc_work_prepare marks only a new work\
     * or one an older setup left (gen.stamp, or both build inputs) */
    char *cache6 = path_join(base, "cache6");
    put(cache6, "work\\1ST_READ.BIN", 40);
    put(cache6, "work\\gen\\funcs_000.c", 50);
    CHECK(cc_size(cache6, TC) == 0, "size: an unmarked work\\ counts nothing");
    rc = cc_clear(cache6, TC, 1, logl, NULL, &r);
    CHECK(rc == 0 && r.foreign == 1 && exists(cache6, "work\\1ST_READ.BIN") && exists(cache6, "work\\gen\\funcs_000.c"),
          "clear: an unmarked work\\ is left whole (rc %d, %d not setup's)", rc, r.foreign);
    CHECK(cc_work_prepare(cache6) == 0 && !exists(cache6, "work\\.stillbleed-work"),
          "prepare: a work\\ of someone else's is not marked");
    put(cache6, "work\\MANATEE.DRV", 9);
    CHECK(cc_work_prepare(cache6) == 0 && exists(cache6, "work\\.stillbleed-work"),
          "prepare: a work\\ with an older setup's build inputs is marked");
    rc = cc_clear(cache6, TC, 1, logl, NULL, &r);
    CHECK(rc == 0 && !exists(cache6, NULL), "clear: then it is cleared, marker and all, and the empty cache goes");
    char *cache7 = path_join(base, "cache7");
    CHECK(cc_work_prepare(cache7) == 0 && exists(cache7, "work\\.stillbleed-work"), "prepare: a new work\\ is marked");
    put(cache7, "work\\gen.stamp", 64);
    rc = cc_clear(cache7, TC, 1, logl, NULL, &r);
    CHECK(rc == 0 && !exists(cache7, NULL), "clear: a marked work\\ goes whole");
    put(cache7, "work\\gen.stamp", 64);
    CHECK(cc_work_prepare(cache7) == 0 && exists(cache7, "work\\.stillbleed-work"),
          "prepare: a work\\ with an older setup's gen.stamp is marked");
    rm_rf(cache7);

    /* rm_rf given a junction itself (review 4 nit): only the link goes */
    char *jl4 = path_join(base, "link-to-victim");
    if (junction(jl4, victim)) {
        CHECK(rm_rf(jl4) == 0 && !exists(jl4, NULL) && exists(victim, "precious.txt"),
              "rm_rf of a junction: the link goes, its target and contents stay");
    } else {
        CHECK(0, "mklink /J failed for link-to-victim");
    }

    /* refused paths are never touched */
    rc = cc_clear("", TC, 1, logl, NULL, &r);
    CHECK(rc == -1, "clear: an empty path is refused");
    rc = cc_clear("relative-cache", TC, 1, logl, NULL, &r);
    CHECK(rc == -1, "clear: a relative path is refused");
    CHECK(cc_size("", TC) == 0, "size: 0 for a refused path");

    free(cache);
    free(victim);
    free(tcd);
    free(jl);
    free(jl2);
    free(jl3);
    free(jl4);
    free(cache6);
    free(cache7);
    free(cache2);
    free(victim2);
    free(w2);
    free(real3);
    free(cache3);
    free(cache4);
    free(cache5);
}

int main(int argc, char **argv) {
    char *base = path_abs(argc > 1 ? argv[1] : "test_setup_cache");
    scrub(base);
    mkdir_p(base);
    test_names();
    test_root_owner();
    test_refusals(base);
    test_clear(base);
    scrub(base);
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
    free(base);
    return fails ? 1 : 0;
}
