/* Clearing the installer's build cache (<cache>: --cache, RECOMPLAUNCHER_DATA
 * or %LOCALAPPDATA%\STILLBLEED) after an install.
 *
 * Only what setup itself creates is removed, by exact name:
 *   toolchain\<id>\ (and <id>.tmp\, <id>.zip, <id>.zip.part), and any other
 *              toolchain\<dir>\ holding setup's .stillbleed-toolchain marker
 *   work\      1ST_READ.BIN, MANATEE.DRV, gen\, arm7x\, rt\, bootcheck\, icon\, ...
 *              (CC_WORK_FILES / CC_WORK_DIRS in cacheclean.c), and only when
 *              work\ holds setup's .stillbleed-work marker (cc_work_prepare):
 *              a work\ setup did not create is left whole
 *   obj\       <64 hex>.o and <64 hex>.o.<pid>.tmp
 * and then each of those three folders if it is empty.  Anything else is
 * left in place and reported.  The cache folder itself is removed only when
 * setup owns it (cc_root_is_ours: the default %LOCALAPPDATA%\STILLBLEED, not
 * a launcher's data folder) and it is empty.
 *
 * Junctions, symbolic links and other reparse points are never followed:
 * the link itself is removed, never anything behind it.  A file that cannot
 * be deleted (in use) is retried briefly, then reported; it never fails the
 * install. */
#ifndef STILLBLEED_SETUP_CACHECLEAN_H
#define STILLBLEED_SETUP_CACHECLEAN_H

#include <stdint.h>

typedef void (*cc_log_fn)(void *user, const char *line);

typedef struct {
    int64_t bytes_freed;    /* sizes of the files deleted */
    int64_t bytes_left;     /* sizes of the files that could not be deleted or were not ours */
    int removed;            /* files, folders and links removed */
    int failed;             /* entries that could not be removed */
    int foreign;            /* entries left because setup did not create them */
} cc_result;

/* NULL when <cache> may be cleared, else the reason it is refused (a static
 * string).  Refused: empty or relative paths, a drive or share root, and
 * any folder that is (or contains) one of protect[0..n) (the user profile,
 * LOCALAPPDATA, the Windows folder, the game folder, ...).  The check runs
 * on the path as given and on the final path behind any junction. */
const char *cc_refusal(const char *cache, const char *const *protect, int n);

/* cc_refusal with this process's environment: USERPROFILE, LOCALAPPDATA,
 * APPDATA, SystemRoot, ProgramFiles, ProgramFiles(x86), ProgramData, PUBLIC,
 * plus extra[0..n) (the game folder, the setup folder) */
const char *cc_refusal_env(const char *cache, const char *const *extra, int n);

/* 1 when setup owns the cache folder itself and may remove it once empty:
 * <cache> is <localappdata>\STILLBLEED, it is not <launcher_data> (the
 * launcher owns that folder) and setup was not started by a launcher */
int cc_root_is_ours(const char *cache, const char *localappdata, const char *launcher_data, int launcher);

/* Creates <cache>\work for setup and marks it as setup's own when setup
 * creates it, or when it already holds what a setup before the marker left
 * there (gen.stamp, or 1ST_READ.BIN and MANATEE.DRV).  0 ok. */
int cc_work_prepare(const char *cache);

/* bytes that cc_clear would free (setup's own entries only) */
int64_t cc_size(const char *cache, const char *toolchain_id);

/* clears <cache> as described above; log gets one line per removed entry
 * and per problem.  Returns 0 when everything of setup's was removed. */
int cc_clear(const char *cache, const char *toolchain_id, int remove_root, cc_log_fn log, void *user,
             cc_result *res);

/* <64 hex digits>.o or <64 hex digits>.o.<digits>.tmp: the object cache's own files */
int cc_is_obj_name(const char *nm);

/* "415 MB", "1.19 GB" */
void cc_format_size(int64_t bytes, char *out, int cap);

#endif
