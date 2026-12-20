/* Where STILLBLEED is installed (STILLBLEED.exe's setup window, --headless
 * --install-dir, --uninstall and --apply-update):
 *   - the install folder's checks (inst_refusal) and Inno-style naming
 *   - the package copy from the downloaded folder into the install folder,
 *     and the list of the package's top-level names (.stillbleed-install)
 *   - the Start menu and desktop shortcuts (IShellLinkW)
 *   - the per-user Installed apps entry (HKCU ... Uninstall\STILLBLEED)
 *   - the uninstall's file selection: the player's own files (illbleed.ini,
 *     saves\, bugreports\ under game\) can be kept
 * Saves, settings and logs always stay inside the install folder (the
 * portable layout); nothing here writes anywhere else but the registry entry
 * and the two shortcuts.  Windows only; the inst_* path functions without
 * I/O are unit-tested (tools/setup/test_install.c).
 *
 * Tests redirect the machine-wide places; compiled in only with
 * SETUP_TEST_HOOKS (the stub's test copy; ctest setup_no_test_hook checks
 * the shipped stubs have neither):
 *   STILLBLEED_TEST_UNINSTALL_KEY  the HKCU subkey used instead of the real
 *                                  Uninstall\STILLBLEED key
 *   STILLBLEED_TEST_SHORTCUTS      a folder: the Start menu shortcut goes to
 *                                  <it>\Programs, the desktop one to <it>\Desktop */
#ifndef STILLBLEED_SETUP_INSTALL_H
#define STILLBLEED_SETUP_INSTALL_H

#include <stdint.h>

#include "product.h"   /* the product's names (STILLBLEED's by default) */

#define INST_APP_NAME PRODUCT_NAME
#define INST_PUBLISHER PRODUCT_PUBLISHER
#define INST_URL PRODUCT_URL
#define INST_MANIFEST PRODUCT_INSTALL_MANIFEST
/* the release's own top-level names, one per line, written by
 * tools/make_release.py (a later release can add names) */
#define INST_PKG_LIST "setup\\package-files.txt"
#define INST_UNINSTALL_KEY "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" PRODUCT_DIR

typedef void (*inst_log_fn)(void *user, const char *line);

/* ---- paths (no I/O) ---- */

/* malloc'd: '/' as '\', no trailing '\' (but "C:\") */
char *inst_path_norm(const char *p);
/* same folder (case-insensitive, either slash, trailing slash ignored) */
int inst_path_eq(const char *a, const char *b);
/* p is root or inside it */
int inst_path_under(const char *p, const char *root);
/* "C:\..." or "\\server\share\..." */
int inst_path_is_abs(const char *p);
/* "C:\", "C:" or "\\server\share" */
int inst_path_is_root(const char *p);

typedef struct {
    const char *windir;         /* SystemRoot */
    const char *pf[3];          /* ProgramFiles, ProgramFiles(x86), ProgramW6432 */
    const char *localappdata;
    const char *userprofile;
    const char *cache;          /* setup's build cache (%LOCALAPPDATA%\STILLBLEED) */
    const char *pkg_root;       /* the folder STILLBLEED.exe runs from */
} inst_env;

/* NULL when dir may be the install folder, else why not (a static
 * sentence for the window).  Refused: not a full path, a drive root, a
 * name Windows cannot use, the Windows folder, Program Files (needs
 * administrator rights), the user profile or LOCALAPPDATA themselves, the
 * build cache, a folder inside the downloaded one or one that contains it.
 * The downloaded folder itself is fine (an install in place). */
const char *inst_refusal(const char *dir, const inst_env *e);

/* fills e from this process's environment (strings owned by a static copy) */
void inst_env_from_process(inst_env *e, const char *cache, const char *pkg_root);

/* <localappdata>\Programs\STILLBLEED, malloc'd */
char *inst_default_dir(const char *localappdata);

/* the folder a "Change..." pick gives: <picked>\STILLBLEED, unless picked is
 * already named STILLBLEED or is the downloaded folder (malloc'd) */
char *inst_pick_to_dir(const char *picked, const char *pkg_root);

/* rel (relative to the install folder) is the player's own: game\illbleed.ini,
 * game\saves\..., game\bugreports\... (kept by "keep my saves and settings") */
int inst_is_user_data(const char *rel);

/* a top-level name the package or setup puts in an install folder (the
 * uninstall removes these, and the names in .stillbleed-install) */
int inst_is_package_name(const char *name);

/* the release's own top-level names in pkg_root ("name\n" lines, malloc'd):
 * <pkg_root>\setup\package-files.txt plus the built-in ones (STILLBLEED.exe,
 * setup, the documents, recomplauncher.json); never game, update, cache or
 * the manifest.  Only these are copied, listed in the manifest, swapped by
 * the updater or (when the manifest lists them) removed by the uninstall:
 * anything else in the folder is the player's (review 8 F-1). */
char *inst_release_names(const char *pkg_root);
int inst_is_release_name(const char *pkg_root, const char *name);

/* the Installed apps entry's values */
typedef struct {
    const char *name;
    int dword;                  /* 1: REG_DWORD d, 0: REG_SZ s */
    char *s;
    uint32_t d;
} inst_regval;
#define INST_REGVALS_MAX 16
/* dir: the install folder; date: "YYYYMMDD".  Returns the count. */
int inst_uninstall_values(const char *dir, const char *version, uint64_t size_bytes, const char *date,
                          inst_regval *out, int cap);
void inst_regvals_free(inst_regval *v, int n);

/* ---- the install folder ---- */

enum { INST_DIR_EMPTY = 0,      /* missing or empty */
       INST_DIR_OURS = 1,       /* holds STILLBLEED.exe (a copy, maybe not built) or the
                                   manifest (a copy that stopped early) */
       INST_DIR_BUILT = 2,      /* STILLBLEED.exe and game\build.json: an install */
       INST_DIR_FOREIGN = 3,    /* other files */
       INST_DIR_NOT_DIR = 4,    /* a file */
       INST_DIR_KEPT = 5 };     /* only saves and settings an uninstall kept: install there */
int inst_dir_state(const char *dir);

/* copies the package from from_root to to_root: the release's own names
 * (inst_release_names) only; reparse points are skipped.  cancel (may be
 * NULL) is polled between files.  0 ok. */
int inst_copy_package(const char *from_root, const char *to_root, volatile long *cancel, inst_log_fn log,
                      void *user);

/* writes <root>\.stillbleed-install: the release's names that names_from
 * (the package) holds, plus the release names already listed there.  0 ok */
int inst_write_manifest(const char *root, const char *names_from);
/* adds one release name to an existing manifest (the updater's swap) */
void inst_manifest_add(const char *root, const char *name);

/* bytes under dir (reparse points not followed) */
uint64_t inst_dir_size(const char *dir);

/* the uninstall: removes the package's entries from root (keeping the
 * player's own files when keep_user), then root itself if it is empty.
 * setup\, STILLBLEED.exe and the manifest go last, and only when nothing
 * else failed (so the uninstall can run again). */
typedef struct {
    int removed, failed, kept, foreign;
    int root_removed;
} inst_un_result;
int inst_remove_files(const char *root, int keep_user, inst_log_fn log, void *user, inst_un_result *r);

/* ---- the Installed apps entry (HKCU) ---- */

const char *inst_reg_key(void);           /* the real key, or the test key */
int inst_reg_write(const char *dir, const char *version, uint64_t size_bytes);   /* 0 ok */
char *inst_reg_get(const char *value);    /* malloc'd REG_SZ, NULL if none */
int inst_reg_points_to(const char *dir);  /* InstallLocation is dir */
/* rewrites DisplayVersion and EstimatedSize when the entry is dir's: the
 * updater and a rebuild in place end in the same state as an install */
int inst_reg_refresh(const char *dir, const char *version);
int inst_reg_delete_if(const char *dir);  /* 1 deleted, 0 not ours, -1 error */

/* ---- an install with the product's earlier names (product.h PRODUCT_OLD_*;
 * a product without them: never found, nothing done) ---- */

/* dir holds the old stub, setup, game exe or list */
int inst_old_present(const char *dir);
/* the old Installed apps entry's value (malloc'd REG_SZ), NULL if none */
char *inst_old_reg_get(const char *value);
/* after dir was upgraded (the new names are in place and ready): the old
 * exes and list go, a folder that still has the old product's name gets the
 * new one (not while this program runs from it, or when that folder exists),
 * the old Installed apps entry and shortcuts are replaced by the new ones.
 * game\\saves, game\\bugreports, the settings and the game data are not
 * touched.  Returns the install's folder now (malloc'd) */
char *inst_old_adopt(const char *dir, const char *version, inst_log_fn log, void *user);

/* ---- shortcuts ---- */

/* the Start menu (per-user Programs) and desktop folders (malloc'd) */
int inst_shortcut_dirs(char **programs, char **desktop);
int inst_shortcut_create(const char *lnk, const char *target, const char *workdir, const char *desc);
char *inst_shortcut_target(const char *lnk);     /* malloc'd, NULL if unreadable */
/* creates <programs>\STILLBLEED.lnk and/or <desktop>\STILLBLEED.lnk to
 * <dir>\STILLBLEED.exe; 0 ok */
int inst_shortcuts_make(const char *dir, int start_menu, int desktop, inst_log_fn log, void *user);
/* removes those two when they point into dir; the count removed */
int inst_shortcuts_remove(const char *dir, inst_log_fn log, void *user);

#endif
