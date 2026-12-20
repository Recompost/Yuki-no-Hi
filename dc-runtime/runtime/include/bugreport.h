/* Bug reports (bugreport.c, bugreport_fmt.c): one key (F12), the Settings
 * screen's Help page, an input-script item (`bugreport`) or
 * ILLBLEED_BUGREPORT_AT=<vblank> writes a folder a tester can zip and send:
 *
 *   <dir>\STILLBLEED-report-YYYYMMDD-HHMMSS\
 *     report.txt        template to fill in, time, place in the game,
 *                       frame-time / audio-underrun summary, file list
 *     system.txt        Windows, CPU, RAM, GPU + driver + VRAM, displays,
 *                       controllers, STILLBLEED version
 *     settings.txt      the options in effect (preset; which ones the
 *                       environment set), illbleed.ini: a copy of the file
 *     log.txt           the session log so far (the game's error output when
 *                       it goes to a file, as with tools/play.ps1)
 *     screenshot.png    the last presented picture (without the menu)
 *     savestate.ilbstate a save state at the moment of the report
 *     replay-base.ilbstate, replay.txt  a save state (one saved or loaded,
 *                       or a snapshot the game keeps in memory every minute;
 *                       at most 10 minutes before) and
 *                       the host input since then: ILLBLEED_REPLAY=<folder>
 *                       plays it to the report (replay.h)
 *     input.txt         port A from that state (else the last 60 s) as an
 *                       input script, for reading
 *     strip.png, strip.txt  the last 2 s of presented pictures (picstrip.h)
 *
 * and next to the folder STILLBLEED-report-YYYYMMDD-HHMMSS.zip with every
 * file except the save states, which are only included when the player opts
 * in (Settings > Help "Include a save state", illbleed.ini
 * bugreport_savestate = 1, ILLBLEED_BUGREPORT_SAVESTATE=1): it holds game
 * memory and must be sent privately.  The zip is kept under GitHub's 25 MB
 * attachment limit (the state is left out again if it does not fit).
 * Settings > Help then offers "Open a bug report on GitHub" (a prefilled
 * issue form, .github/ISSUE_TEMPLATE/bug_report.yml).
 *
 * <dir>: ILLBLEED_BUGREPORT_DIR, else <the folder of ILLBLEED_VMU (the play
 * folder)>\bugreports, else <exe folder>\bugreports.  Paths in every text
 * file have the Windows user's profile folder replaced by %USERPROFILE%.
 * Nothing is sent anywhere.
 *
 * The emulation thread only takes the snapshot (save-state request on the
 * savestate writer thread as F5 does, the frame, the input ring, the
 * settings, the frame-time history); everything else (PNG encoding, system
 * queries, the log copy) runs on a worker thread, which waits for the save
 * state to be written and then reports by a toast. */
#ifndef BUGREPORT_H
#define BUGREPORT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- requests (any thread) ---- */
void bugreport_request(const char *why);    /* why: "F12", "settings", "script", ... (logged) */
int bugreport_busy(void);                   /* a report is asked for or being written */
void bugreport_dir(char *out, size_t cap);  /* where reports go */
/* the last finished report: its zip (or folder) path and the prefilled
 * GitHub issue URL ("" while STILLBLEED_GITHUB_REPO is not set); 0 if none */
int bugreport_last(char *zip, size_t zcap, char *url, size_t ucap);
/* Settings > Help "Open a bug report on GitHub": opens the last report's
 * issue URL in the default browser (only on this explicit click); returns 0
 * when there is none or the repository is not set */
int bugreport_open_issue(void);

/* ---- emulation thread (pvr_display.c pvr_vblank) ---- */
/* start of every vblank: starts a requested report; returns 1 when the
 * picture of this vblank is wanted (bugreport_frame must be called) */
int bugreport_vblank(sh4_ctx *c, uint64_t vblank);
/* the presented picture, 0xAARRGGBB, w x h (taken over: freed by the
 * report); NULL when there is none (video off) */
void bugreport_frame(uint32_t *argb, int w, int h, const char *what);
/* maple_input.c: port A as the game sees it, every poll (INS_* buttons) */
void bugreport_input_feed(uint64_t vblank, uint32_t buttons, uint8_t lt, uint8_t rt, uint8_t x, uint8_t y);

/* ---- formatting (bugreport_fmt.c; no host calls: unit-tested) ---- */
/* Replace the user's profile folder in paths: first `profile` itself (e.g.
 * the value of USERPROFILE; case-insensitive, either slash), then any
 * <drive>:\Users\<name> (either slash; also /c/Users/<name>, /mnt/c/...,
 * /cygdrive/c/...) by %USERPROFILE%; then the profile's user name (2+
 * characters) as a whole folder of any other path (D:\<name>\Games) by
 * %USERNAME%.  out may not
 * overlap in; returns the length written (truncated to cap - 1). */
size_t bugrep_redact(const char *in, const char *profile, char *out, size_t cap);
/* The same with every form of the user's names (review M3), for the report
 * and for other tools' logs (tools/setup: compile bugreport_fmt.c; it needs
 * only the C library and, on Windows, kernel32):
 *   profile folders: replaced by %USERPROFILE% where a path starts with one
 *     (the ANSI and the UTF-8 form of USERPROFILE differ for a non-ASCII
 *     name); any <root>Users\<name> and <root>home\<name> (Wine's
 *     Z:\home\<name>, /home/<name>) likewise, the name running to the next
 *     separator when one follows (names with spaces);
 *   user names (2+ characters): replaced by %USERNAME% as a whole folder
 *     inside a rooted path only (C:\, \\server, /x), so a user named "data"
 *     leaves a relative data\file alone.
 * bugrep_names_add_profile also adds the profile's leaf and the leaf without
 * a domain suffix ("jdoe.CORP" -> "jdoe") as user names.
 * bugrep_names_from_env (Windows): USERPROFILE and USERNAME, each in the ANSI
 * code page and in UTF-8. */
#define BUGREP_MAX_PROFILES 4
#define BUGREP_MAX_USERS 8
typedef struct {
    char profile[BUGREP_MAX_PROFILES][1024];
    char user[BUGREP_MAX_USERS][256];
    int nprofile, nuser;
} bugrep_names;
void bugrep_names_init(bugrep_names *nm);
void bugrep_names_add_profile(bugrep_names *nm, const char *profile);
void bugrep_names_add_user(bugrep_names *nm, const char *user);
size_t bugrep_redact_names(const char *in, const bugrep_names *nm, char *out, size_t cap);
#ifdef _WIN32
void bugrep_names_from_env(bugrep_names *nm);
#endif
/* the user name part of a profile path ("C:\Users\Sam" -> "Sam"), "" if none */
const char *bugrep_profile_user(const char *profile, char *out, size_t cap);
/* "16.0 GiB", "512 MiB", "1.5 KiB", "12 bytes" */
void bugrep_bytes(uint64_t n, char *out, size_t cap);
/* a Vulkan driverVersion as the vendor writes it (NVIDIA 566.36, Intel on
 * Windows 101.6079, others major.minor.patch) */
void bugrep_vk_driver_version(uint32_t vendor_id, uint32_t v, char *out, size_t cap);
/* the Windows marketing name: build 22000 and later is Windows 11 even when
 * the registry's ProductName says "Windows 10 Pro" */
void bugrep_windows_name(const char *product, uint32_t build, char *out, size_t cap);
/* percentile (0..1) of a sorted array, nearest rank as spg.c's [frametime] */
float bugrep_pct(const float *sorted, size_t n, double p);
/* PNG (RGB, 8 bits, zlib with a small LZ77 + fixed Huffman) of 0xAARRGGBB
 * pixels; returns a malloc'd buffer and its size in *n, NULL on failure */
uint8_t *bugrep_png(const uint32_t *argb, int w, int h, size_t *n);
/* A zip archive in memory (stored or deflated entries, the given DOS time);
 * malloc'd, NULL on failure.  An entry with deflate = 1 is stored when
 * deflating does not make it smaller. */
typedef struct { const char *name; const void *data; size_t size; int deflate; } bugrep_zip_entry;
uint8_t *bugrep_zip(const bugrep_zip_entry *e, int n, int year, int mon, int day, int hour, int min, int sec, size_t *out_n);
#define BUGREP_ZIP_MAX (25u * 1000u * 1000u)   /* GitHub's attachment limit (25 MB) */

/* The GitHub repository for issues: ONE place (also .github/ISSUE_TEMPLATE/
 * config.yml).  The owner "OWNER" (a placeholder) opens no browser: the
 * player is shown the zip's path instead. */
#define STILLBLEED_GITHUB_REPO "Recompost/STILLBLEED"
#define BUGREP_URL_MAX 8000u
typedef struct { const char *key, *value; } bugrep_kv;
int bugrep_repo_set(const char *repo);   /* "owner/name" with a real owner (not the OWNER placeholder) */
/* https://github.com/<repo>/issues/new?template=bug_report.yml&<key>=<value>...
 * (values percent-encoded; empty values and any field that would take the
 * URL over min(cap - 1, BUGREP_URL_MAX) are left out); returns its length, 0
 * (out = "") when the repository is not set */
size_t bugrep_issue_url(const char *repo, const bugrep_kv *kv, int n, char *out, size_t cap);
/* report.txt's request above the three questions, for the report <name>
 * (its zip <name>.zip): with an issue tracker (gamedesc.h game_text
 * issue_repo, STILLBLEED's) it names the GitHub issue form, as released;
 * without one the zip goes to whoever gave the
 * player the build, as the package README's "Reporting bugs" says */
void bugrep_report_request(int tracker, const char *name, char *out, size_t cap);
/* "STILLBLEED-report-YYYYMMDD-HHMMSS" */
void bugrep_folder_name(int y, int mo, int d, int h, int mi, int s, char *out, size_t cap);

/* the STILLBLEED version baked in at build time (CMake: git describe) */
extern const char stillbleed_version[];
extern const char stillbleed_build_info[];
/* what the build is: "llvm-mingw Clang 21.1.7, ThinLTO, PGO 1a2b3c4d" (CMakeLists.txt
 * _flavor; in the exe's bytes after "SH4RT-BUILD: ") */
extern const char *const sh4rt_build_flavor;

#ifdef __cplusplus
}
#endif
#endif
