/* Unit tests for install.c: the install folder's checks, "is this an install
 * in place", the Inno-style folder naming, the Installed apps entry's
 * values, the uninstall's keep-saves selection, and (in a scratch folder
 * under argv[1]) the package copy, the manifest and the uninstall's file
 * removal.  No registry, no shortcuts. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "install.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;

static void check(int cond, const char *what) {
    checks++;
    if (!cond) {
        fails++;
        printf("FAIL  %s\n", what);
    }
}

static void put(const char *root, const char *rel, const char *text) {
    char *p = path_join(root, rel), *d = path_dir(p);
    mkdir_p(d);
    write_all(p, text, strlen(text));
    free(p);
    free(d);
}

static int has(const char *root, const char *rel) {
    char *p = path_join(root, rel);
    int r = path_exists(p);
    free(p);
    return r;
}

static void test_paths(void) {
    check(inst_path_eq("C:\\Games\\STILLBLEED\\", "c:/games/stillbleed"), "path_eq: case, slash, trailing slash");
    check(!inst_path_eq("C:\\Games\\STILLBLEED", "C:\\Games\\STILLBLEED2"), "path_eq: a longer name differs");
    check(inst_path_under("C:\\Games\\STILLBLEED\\game", "C:\\Games\\STILLBLEED"), "path_under: inside");
    check(inst_path_under("C:\\Games", "C:\\Games"), "path_under: itself");
    check(!inst_path_under("C:\\GamesX\\a", "C:\\Games"), "path_under: not a prefix of a name");
    check(inst_path_under("C:\\Games", "C:\\"), "path_under: a drive root holds everything");
    check(inst_path_is_root("C:\\") && inst_path_is_root("C:") && inst_path_is_root("\\\\srv\\share") &&
          !inst_path_is_root("\\\\srv\\share\\x") && !inst_path_is_root("C:\\x"), "path_is_root");
    check(inst_path_is_abs("C:\\x") && inst_path_is_abs("\\\\srv\\share\\x") && !inst_path_is_abs("x\\y") &&
          !inst_path_is_abs("\\x") && !inst_path_is_abs("C:x"), "path_is_abs");
    /* "is this an install in place": the chosen folder is the one STILLBLEED.exe runs from */
    check(inst_path_eq("C:\\Users\\P\\Downloads\\STILLBLEED\\", "c:\\users\\p\\downloads\\stillbleed"),
          "in place: the same folder written differently");
}

static void test_refusal(void) {
    inst_env e;
    memset(&e, 0, sizeof e);
    e.windir = "C:\\Windows";
    e.pf[0] = "C:\\Program Files";
    e.pf[1] = "C:\\Program Files (x86)";
    e.pf[2] = "C:\\Program Files";
    e.localappdata = "C:\\Users\\P\\AppData\\Local";
    e.userprofile = "C:\\Users\\P";
    e.cache = "C:\\Users\\P\\AppData\\Local\\STILLBLEED";
    e.pkg_root = "C:\\Users\\P\\Downloads\\STILLBLEED";
    struct { const char *dir; int ok; } cases[] = {
        {"", 0},
        {"Games\\STILLBLEED", 0},
        {"C:\\", 0},
        {"D:", 0},
        {"\\\\server\\share", 0},
        {"\\\\server\\share\\STILLBLEED", 1},
        {"C:\\Windows\\STILLBLEED", 0},
        {"c:\\windows", 0},
        {"C:\\Program Files\\STILLBLEED", 0},
        {"c:/program files (x86)/STILLBLEED", 0},
        {"C:\\Program FilesX\\STILLBLEED", 1},
        {"C:\\Users\\P\\AppData\\Local\\STILLBLEED", 0},
        {"C:\\Users\\P\\AppData\\Local\\STILLBLEED\\game", 0},
        {"C:\\Users\\P\\AppData\\Local", 0},
        {"C:\\Users\\P\\AppData\\Local\\Programs", 0},
        {"C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED", 1},
        {"C:\\Users\\P", 0},
        {"C:\\Users\\P\\Downloads\\STILLBLEED", 1},          /* in place */
        {"C:\\Users\\P\\Downloads\\STILLBLEED\\", 1},
        {"C:\\Users\\P\\Downloads\\STILLBLEED\\game", 0},    /* inside the download */
        {"C:\\Users\\P\\Downloads", 0},                      /* holds the download */
        {"C:\\Games\\STILLBLEED", 1},
        {"D:\\Spiele\\Spieler-\xC3\x9C" "n\xC3\xAF" "c\xC3\xB8" "d\xC3\xA9\\STILLBLEED", 1},
        {"C:\\Games\\CON", 0},
        {"C:\\Games\\nul.txt\\x", 0},
        {"C:\\Games\\what?", 0},
        {"C:\\Games\\a:b", 0},
        {"C:\\Games\\trailing.", 0},
        {"C:\\Games\\trailing \\x", 0},
        {"C:\\Games\\..\\Windows", 0},
        {"C:\\Games\\CONSOLE", 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const char *why = inst_refusal(cases[i].dir, &e);
        char what[512];
        snprintf(what, sizeof what, "refusal: \"%s\" %s (%s)", cases[i].dir, cases[i].ok ? "accepted" : "refused",
                 why ? why : "ok");
        check((why == NULL) == cases[i].ok, what);
    }
    char *d = inst_default_dir("C:\\Users\\P\\AppData\\Local");
    check(!strcmp(d, "C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED"), "default dir: %LOCALAPPDATA%\\Programs\\STILLBLEED");
    check(inst_refusal(d, &e) == NULL, "default dir: accepted");
    free(d);
}

static void test_pick(void) {
    const char *pkg = "C:\\Users\\P\\Downloads\\STILLBLEED";
    struct { const char *in, *out; } c[] = {
        {"D:\\Games", "D:\\Games\\STILLBLEED"},
        {"D:\\Games\\", "D:\\Games\\STILLBLEED"},
        {"D:\\Games\\stillbleed", "D:\\Games\\stillbleed"},
        {"D:\\", "D:\\STILLBLEED"},
        {"c:\\users\\p\\downloads\\stillbleed", "c:\\users\\p\\downloads\\stillbleed"},
        {"C:\\Users\\P\\Downloads", "C:\\Users\\P\\Downloads\\STILLBLEED"},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char *r = inst_pick_to_dir(c[i].in, pkg);
        char what[512];
        snprintf(what, sizeof what, "pick: %s -> %s (got %s)", c[i].in, c[i].out, r);
        check(!strcmp(r, c[i].out), what);
        free(r);
    }
}

static void test_user_data(void) {
    struct { const char *rel; int keep; } c[] = {
        {"game\\illbleed.ini", 1},
        {"game/illbleed.ini", 1},
        {"GAME\\Illbleed.ini", 1},
        {"game\\saves", 1},
        {"game\\saves\\vmu_a1.bin", 1},
        {"game\\saves\\backups\\A1-20261212-101010.bin", 1},
        {"game\\saves\\quicksave.1.ilbstate", 1},
        {"game\\saves\\log.txt", 1},
        {"game\\bugreports", 1},
        {"game\\bugreports\\STILLBLEED-report-1\\report.txt", 1},
        {"game", 0},
        {"game\\illbleed.exe", 0},
        {"game\\build.json", 0},
        {"game\\illbleed.ini.vulkan-starting", 0},
        {"game\\illbleed.ini\\x", 0},
        {"game\\savesX", 0},
        {"game\\data\\illbleed.sbd", 0},
        {"game\\logs\\setup.log", 0},
        {"illbleed.ini", 0},
        {"saves\\vmu_a1.bin", 0},
        {"setup\\defaults\\illbleed.ini", 0},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        char what[256];
        snprintf(what, sizeof what, "keep saves: %s %s", c[i].rel, c[i].keep ? "kept" : "removed");
        check(inst_is_user_data(c[i].rel) == c[i].keep, what);
    }
    check(inst_is_package_name("STILLBLEED.exe") && inst_is_package_name("setup") && inst_is_package_name("game") &&
          inst_is_package_name("readme.md") && !inst_is_package_name("My Documents") && !inst_is_package_name("x.txt"),
          "package names");
}

static const inst_regval *find(const inst_regval *v, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (!strcmp(v[i].name, name)) return &v[i];
    return NULL;
}

static void test_values(void) {
    inst_regval v[INST_REGVALS_MAX];
    int n = inst_uninstall_values("C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED\\", "1.0.0", 1025, "20261212", v,
                                  INST_REGVALS_MAX);
    const inst_regval *x;
    check(n == 11, "entry: 11 values");
    check((x = find(v, n, "DisplayName")) && !x->dword && !strcmp(x->s, "STILLBLEED"), "entry: DisplayName");
    check((x = find(v, n, "DisplayVersion")) && !strcmp(x->s, "1.0.0"), "entry: DisplayVersion");
    check((x = find(v, n, "Publisher")) && !strcmp(x->s, "Recompost"), "entry: Publisher");
    check((x = find(v, n, "InstallLocation")) && !strcmp(x->s, "C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED"),
          "entry: InstallLocation (no trailing slash)");
    check((x = find(v, n, "DisplayIcon")) &&
              !strcmp(x->s, "C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED\\game\\illbleed.exe,0"),
          "entry: DisplayIcon (the game's icon)");
    check((x = find(v, n, "UninstallString")) &&
              !strcmp(x->s, "\"C:\\Users\\P\\AppData\\Local\\Programs\\STILLBLEED\\STILLBLEED.exe\" --uninstall"),
          "entry: UninstallString (quoted, --uninstall)");
    check((x = find(v, n, "URLInfoAbout")) && !strcmp(x->s, "https://github.com/Recompost/STILLBLEED"),
          "entry: URLInfoAbout");
    check((x = find(v, n, "InstallDate")) && !strcmp(x->s, "20261212"), "entry: InstallDate");
    check((x = find(v, n, "NoModify")) && x->dword && x->d == 1, "entry: NoModify = 1");
    check((x = find(v, n, "NoRepair")) && x->dword && x->d == 1, "entry: NoRepair = 1");
    check((x = find(v, n, "EstimatedSize")) && x->dword && x->d == 2, "entry: EstimatedSize in KB, rounded up");
    inst_regvals_free(v, n);
    n = inst_uninstall_values("D:\\S", "1.0.0", (uint64_t)1300 * 1024 * 1024, "", v, INST_REGVALS_MAX);
    check((x = find(v, n, "EstimatedSize")) && x->d == 1300 * 1024 && !find(v, n, "InstallDate"),
          "entry: 1.3 GB in KB; no date when none is given");
    inst_regvals_free(v, n);
}

static void make_install(const char *root) {
    rm_rf(root);
    put(root, "STILLBLEED.exe", "stub");
    put(root, "setup\\stillbleed-setup.exe", "setup");
    put(root, "setup\\expected.json", "{\"version\": \"1.0.0\"}");
    put(root, INST_PKG_LIST, "# names\nSTILLBLEED.exe\nsetup\nREADME.md\nLICENSE\nNEW.txt\n");
    put(root, "README.md", "readme");
    put(root, "LICENSE", "mit");
    put(root, "NEW.txt", "a file a later release added");
    put(root, INST_MANIFEST, "# names\nNEW.txt\nSTILLBLEED.exe\n..\nx\\y\n");
    put(root, "game\\illbleed.exe", "game");
    put(root, "game\\build.json", "{}");
    put(root, "game\\illbleed.ini", "preset = enhanced\n");
    put(root, "game\\illbleed.ini.vulkan-starting", "");
    put(root, "game\\saves\\vmu_a1.bin", "card");
    put(root, "game\\saves\\quicksave.ilbstate", "state");
    put(root, "game\\saves\\log.txt", "log");
    put(root, "game\\bugreports\\r1\\report.txt", "report");
    put(root, "game\\logs\\setup.log", "setup log");
    put(root, "game\\data\\illbleed.sbd", "data");
    put(root, "update\\backup\\game\\illbleed.exe", "old");
}

static void test_files(const char *work) {
    char *root = path_join(work, "inst");
    char *empty = path_join(work, "empty"), *missing = path_join(work, "missing"), *foreign = path_join(work, "foreign");
    rm_rf(empty);
    mkdir_p(empty);
    rm_rf(foreign);
    put(foreign, "photo.jpg", "x");
    make_install(root);
    check(inst_dir_state(root) == INST_DIR_BUILT, "dir state: an install");
    check(inst_dir_state(empty) == INST_DIR_EMPTY && inst_dir_state(missing) == INST_DIR_EMPTY, "dir state: empty / missing");
    check(inst_dir_state(foreign) == INST_DIR_FOREIGN, "dir state: other files");
    {   /* code review D2-2 N5: an old play folder holding an exe of the stub's
         * name (YukiNoHi.exe is also the game's), its saves and ini: not ours */
        char *play = path_join(work, "playfolder");
        rm_rf(play);
        put(play, PRODUCT_STUB_EXE, "an older game exe");
        put(play, "illbleed.ini", "preset = custom\n");
        put(play, "saves\\vmu_a1.bin", "card");
        check(inst_dir_state(play) == INST_DIR_FOREIGN, "dir state: the stub's name without the package's setup: other files (N5)");
        put(play, "setup\\" PRODUCT_SETUP_EXE, "setup");
        check(inst_dir_state(play) == INST_DIR_OURS, "dir state: the stub with the package's setup beside it: ours");
        rm_rf(play);
        free(play);
    }
    {
        char *f = path_join(foreign, "photo.jpg");
        check(inst_dir_state(f) == INST_DIR_NOT_DIR, "dir state: a file");
        free(f);
    }
    {   /* what an uninstall keeping the saves leaves: install there again */
        char *kept = path_join(work, "kept");
        rm_rf(kept);
        put(kept, "game\\illbleed.ini", "preset = enhanced\n");
        put(kept, "game\\saves\\vmu_a1.bin", "card");
        put(kept, "game\\saves\\log.txt", "log");
        put(kept, "game\\bugreports\\r1\\report.txt", "report");
        check(inst_dir_state(kept) == INST_DIR_KEPT, "dir state: only kept saves and settings");
        put(kept, "game\\other.txt", "x");
        check(inst_dir_state(kept) == INST_DIR_FOREIGN, "dir state: kept saves plus another file");
        rm_rf(kept);
        free(kept);
    }
    /* keep the saves: the player's files stay, a foreign file stays, the rest goes */
    put(root, "My notes.txt", "mine");
    inst_un_result r;
    int rc = inst_remove_files(root, 1, NULL, NULL, &r);
    check(rc == 0 && !r.failed, "uninstall (keep): no failures");
    check(has(root, "game\\illbleed.ini") && has(root, "game\\saves\\vmu_a1.bin") &&
          has(root, "game\\saves\\quicksave.ilbstate") && has(root, "game\\bugreports\\r1\\report.txt"),
          "uninstall (keep): illbleed.ini, saves, quick saves, bug reports kept");
    check(!has(root, "game\\illbleed.exe") && !has(root, "game\\build.json") && !has(root, "game\\data") &&
          !has(root, "game\\logs") && !has(root, "game\\illbleed.ini.vulkan-starting") && !has(root, "setup") &&
          !has(root, "STILLBLEED.exe") && !has(root, "README.md") && !has(root, "LICENSE") && !has(root, "update"),
          "uninstall (keep): the game, setup, documents and update folder removed");
    check(!has(root, "NEW.txt") && !has(root, INST_MANIFEST), "uninstall (keep): a name from the manifest removed, then it");
    check(has(root, "My notes.txt") && r.foreign == 1, "uninstall (keep): a file not STILLBLEED's is left");
    check(!r.root_removed && r.kept == 3, "uninstall (keep): the folder stays (3 kept entries)");
    /* delete the saves too: the folder goes when only STILLBLEED's files were in it */
    make_install(root);
    rc = inst_remove_files(root, 0, NULL, NULL, &r);
    check(rc == 0 && r.root_removed && !path_exists(root), "uninstall (delete): everything and the folder removed");
    /* the package copy: game\, update\ and cache\ stay behind; the manifest lists the rest */
    char *pkg = path_join(work, "pkg"), *dst = path_join(work, "dst");
    rm_rf(pkg);
    rm_rf(dst);
    put(pkg, "STILLBLEED.exe", "stub");
    put(pkg, "setup\\runtime\\lib\\x.a", "lib");
    put(pkg, "README.md", "readme");
    put(pkg, "game\\illbleed.ini", "not copied");
    put(pkg, "update\\x", "not copied");
    put(pkg, "cache\\y", "not copied");
    put(dst, "setup\\old-only.txt", "from an older version");
    rc = inst_copy_package(pkg, dst, NULL, NULL, NULL);
    check(rc == 0 && has(dst, "STILLBLEED.exe") && has(dst, "setup\\runtime\\lib\\x.a") && has(dst, "README.md"),
          "copy: the package copied");
    check(!has(dst, "game") && !has(dst, "update") && !has(dst, "cache"), "copy: game, update, cache not copied");
    check(!has(dst, "setup\\old-only.txt"), "copy: an older setup\\ replaced whole");
    check(inst_write_manifest(dst, pkg) == 0, "manifest written");
    {
        char *mp = path_join(dst, INST_MANIFEST);
        char *t = (char *)read_all(mp, NULL);
        check(t && strstr(t, "\nSTILLBLEED.exe\n") && strstr(t, "\nsetup\n") && strstr(t, "\nREADME.md\n") &&
              !strstr(t, "\ngame\n") && !strstr(t, "\nupdate\n"), "manifest: the package's names only");
        free(t);
        put(dst, INST_PKG_LIST, "NEWER.txt\n");   /* the updated release's list names it */
        inst_manifest_add(dst, "NEWER.txt");
        inst_manifest_add(dst, "NEWER.txt");
        inst_manifest_add(dst, "My notes.txt");
        t = (char *)read_all(mp, NULL);
        const char *first = t ? strstr(t, "\nNEWER.txt\n") : NULL;
        check(first && !strstr(first + 1, "\nNEWER.txt\n"), "manifest: a name added once");
        check(t && !strstr(t, "My notes.txt"), "manifest: a name not the release's is not added");
        free(t);
        free(mp);
    }
    check(inst_dir_size(dst) == strlen("stub") + strlen("lib") + strlen("readme") + strlen("NEWER.txt\n") +
                                    file_size_u(path_join(dst, INST_MANIFEST)),
          "dir size: the bytes of the files");
    rm_rf(pkg);
    rm_rf(dst);
    rm_rf(empty);
    rm_rf(foreign);
    free(root);
    free(empty);
    free(missing);
    free(foreign);
    free(pkg);
    free(dst);
}

static int manifest_lists(const char *root, const char *name) {
    char *mp = path_join(root, INST_MANIFEST);
    char *t = (char *)read_all(mp, NULL);
    char *want = xprintf("\n%s\n", name);
    int r = t && strstr(t, want) != NULL;
    free(want);
    free(t);
    free(mp);
    return r;
}

/* an unzipped release with the player's own files beside it */
static void make_download(const char *root, int with_list) {
    rm_rf(root);
    put(root, "STILLBLEED.exe", "stub");
    put(root, "setup\\stillbleed-setup.exe", "setup");
    put(root, "setup\\expected.json", "{\"version\": \"1.0.0\"}");
    if (with_list)
        put(root, INST_PKG_LIST, "# the release\nSTILLBLEED.exe\nsetup\nREADME.md\nLICENSE\nEXTRA.md\n"
                                 "game\nupdate\n..\na\\b\n");
    put(root, "README.md", "readme");
    put(root, "LICENSE", "mit");
    put(root, "EXTRA.md", "a name only the list knows");
    put(root, "My disc image\\track03.bin", "disc");
    put(root, "notes.txt", "mine");
    put(root, "Other game\\save.dat", "another game's save");
}

/* review 8: F-1 (only the release's own names are copied, listed and
 * removed), F-2 (a failed uninstall keeps what runs it again), F-3 (a copy
 * that stopped early leaves a folder that is still STILLBLEED's) */
static void test_foreign(const char *work) {
    /* the release's names: the shipped list (its bad lines dropped) plus the built-in ones */
    char *pkg = path_join(work, "dl"), *dst = path_join(work, "copy");
    make_download(pkg, 1);
    {
        char *n = inst_release_names(pkg);
        check(strstr(n, "EXTRA.md\n") && strstr(n, "STILLBLEED.exe\n") && strstr(n, "THIRD_PARTY_NOTICES.md\n") &&
              !strstr(n, "game\n") && !strstr(n, "update\n") && !strstr(n, "..\n") && !strstr(n, "a\\b") &&
              !strstr(n, "#") && !strstr(n, "notes.txt"),
              "release names: the list's plain names and the built-in ones, never game / update / paths");
        free(n);
        n = inst_release_names(dst);   /* no list there */
        check(strstr(n, "STILLBLEED.exe\n") && strstr(n, "setup\n") && !strstr(n, "EXTRA.md") && !strstr(n, "game\n"),
              "release names: the built-in ones without a list");
        free(n);
    }
    /* an install in place: the manifest lists the release, not the player's files */
    check(inst_write_manifest(pkg, pkg) == 0, "in place: manifest written");
    check(manifest_lists(pkg, "STILLBLEED.exe") && manifest_lists(pkg, "setup") && manifest_lists(pkg, "EXTRA.md") &&
          !manifest_lists(pkg, "notes.txt") && !manifest_lists(pkg, "My disc image") &&
          !manifest_lists(pkg, "Other game"),
          "in place: the manifest lists the release's names only (F-1)");
    put(pkg, "game\\illbleed.exe", "game");
    put(pkg, "game\\saves\\vmu_a1.bin", "card");
    inst_un_result r;
    int rc = inst_remove_files(pkg, 1, NULL, NULL, &r);
    check(rc == 0 && has(pkg, "My disc image\\track03.bin") && has(pkg, "notes.txt") && has(pkg, "Other game\\save.dat")
              && r.foreign == 3,
          "in place: the uninstall leaves the player's files (F-1)");
    check(!has(pkg, "STILLBLEED.exe") && !has(pkg, "setup") && !has(pkg, "EXTRA.md") && !has(pkg, "game\\illbleed.exe")
              && has(pkg, "game\\saves\\vmu_a1.bin") && !has(pkg, INST_MANIFEST),
          "in place: the release's files removed, the saves kept");
    /* a manifest of an earlier version that listed the player's files: ignored for them */
    make_download(pkg, 1);
    put(pkg, INST_MANIFEST, "# old\nSTILLBLEED.exe\nnotes.txt\nMy disc image\nOther game\nEXTRA.md\n");
    rc = inst_remove_files(pkg, 1, NULL, NULL, &r);
    check(rc == 0 && has(pkg, "notes.txt") && has(pkg, "My disc image\\track03.bin") && has(pkg, "Other game\\save.dat")
              && !has(pkg, "EXTRA.md") && !has(pkg, "STILLBLEED.exe"),
          "old manifest: names not the release's are never removed (F-1)");
    make_download(pkg, 1);
    put(pkg, INST_MANIFEST, "# old\nnotes.txt\n");
    inst_write_manifest(pkg, pkg);
    check(!manifest_lists(pkg, "notes.txt") && manifest_lists(pkg, "STILLBLEED.exe"),
          "old manifest: rewritten without the player's names");
    /* a copy from a download folder with the player's files in it */
    make_download(pkg, 1);
    rm_rf(dst);
    check(inst_copy_package(pkg, dst, NULL, NULL, NULL) == 0, "copy (foreign beside): ok");
    check(has(dst, "STILLBLEED.exe") && has(dst, "setup\\expected.json") && has(dst, "EXTRA.md") && has(dst, "LICENSE"),
          "copy (foreign beside): the release copied");
    check(!has(dst, "notes.txt") && !has(dst, "My disc image") && !has(dst, "Other game"),
          "copy (foreign beside): the player's files not copied (F-1)");
    inst_write_manifest(dst, pkg);
    check(manifest_lists(dst, "EXTRA.md") && !manifest_lists(dst, "notes.txt"), "copy: the manifest lists the release");
    /* without the shipped list: the built-in names only */
    make_download(pkg, 0);
    rm_rf(dst);
    inst_copy_package(pkg, dst, NULL, NULL, NULL);
    check(has(dst, "STILLBLEED.exe") && has(dst, "README.md") && !has(dst, "EXTRA.md") && !has(dst, "notes.txt"),
          "copy (no list): the built-in names only");
    /* F-2: a file that cannot be removed: STILLBLEED.exe, setup\ and the manifest stay */
    make_download(pkg, 1);
    inst_write_manifest(pkg, pkg);
    put(pkg, "game\\illbleed.exe", "game");
    {
        char *lp = path_join(pkg, "game\\illbleed.exe");
        wchar_t *w = u2w(lp);
        HANDLE h = CreateFileW(w, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);   /* the game running */
        rc = inst_remove_files(pkg, 1, NULL, NULL, &r);
        check(rc != 0 && r.failed && has(pkg, "STILLBLEED.exe") && has(pkg, INST_MANIFEST) && has(pkg, INST_PKG_LIST),
              "failed uninstall: STILLBLEED.exe, setup\\ and the manifest kept to run it again (F-2)");
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        rc = inst_remove_files(pkg, 1, NULL, NULL, &r);
        check(rc == 0 && !has(pkg, "STILLBLEED.exe") && !has(pkg, "setup") && !has(pkg, "EXTRA.md") &&
                  !has(pkg, INST_MANIFEST) && !has(pkg, "game") && has(pkg, "notes.txt"),
              "failed uninstall: run again, it finishes");
        free(w);
        free(lp);
    }
    /* F-3: the manifest written first, then the copy cancelled: still STILLBLEED's */
    make_download(pkg, 1);
    rm_rf(dst);
    mkdir_p(dst);
    inst_write_manifest(dst, pkg);
    volatile long cancel = 1;
    rc = inst_copy_package(pkg, dst, &cancel, NULL, NULL);
    check(rc == -2 && !has(dst, "STILLBLEED.exe"), "cancelled copy: stopped before STILLBLEED.exe");
    check(inst_dir_state(dst) == INST_DIR_OURS, "cancelled copy: the folder is STILLBLEED's, not foreign (F-3)");
    check(inst_copy_package(pkg, dst, NULL, NULL, NULL) == 0 && has(dst, "STILLBLEED.exe"),
          "cancelled copy: a retry there works");
    rm_rf(pkg);
    rm_rf(dst);
    free(pkg);
    free(dst);
}

int main(int argc, char **argv) {
    test_paths();
    test_refusal();
    test_pick();
    test_user_data();
    test_values();
    if (argc > 1) {
        char *work = path_abs(argv[1]);
        mkdir_p(work);
        test_files(work);
        test_foreign(work);
        free(work);
    } else {
        printf("(no work folder given: the file tests are skipped)\n");
    }
    printf("%s: %d of %d checks failed\n", fails ? "FAIL" : "PASS", fails, checks);
    return fails ? 1 : 0;
}
