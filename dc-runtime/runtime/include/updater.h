/* The in-game updater (updater.c, updater_fmt.c).  Host only: nothing here
 * touches guest state.
 *
 * Nothing goes online unless the player asks: Settings > Help "Check for
 * updates", or the option update_check (illbleed.ini; ILLBLEED_UPDATE_CHECK;
 * default off), which checks at most once a day at start-up on a background
 * thread.  A check is one GET of the public GitHub Releases API
 * (https://api.github.com/repos/<STILLBLEED_GITHUB_REPO>/releases/latest)
 * with the User-Agent "<zip prefix>-updater/<version>" and nothing else about
 * the player; WinHTTP, no cookies, no credentials, TLS 1.2 or newer.
 *
 * Download and install (only on the player's clicks):
 *   1. SHA256SUMS.txt of the release (at most 64 KB), then the release zip
 *      STILLBLEED-v<version>-Windows-x64.zip (at most UPD_ZIP_MAX and exactly
 *      the size the release lists) into <root>\update\download, hashed while
 *      it is written; its SHA-256 must be the one SHA256SUMS.txt lists.  Every
 *      URL is https on github.com, and a redirect is followed only to GitHub's
 *      download hosts (upd_url_allowed); a TLS error, any other host, a size
 *      over the limit or a hash mismatch fails, and the partial files go.
 *   2. The zip is unpacked (miniz) into <root>\update\staging.part, every
 *      entry name checked first (upd_zip_name_ok: no absolute paths, drive
 *      letters, "..", device names, nothing outside STILLBLEED/), then renamed
 *      to <root>\update\staging once it holds STILLBLEED.exe,
 *      setup\stillbleed-setup.exe and a setup\expected.json of that version.
 *   3. "Install now" starts <root>\update\staging\STILLBLEED.exe
 *      --apply-update --root <root> --wait-pid <this process> and closes the
 *      game the way the window's close button does (settings saved; the
 *      memory card is written as the game writes it).  The stub (stub.c)
 *      backs up the game's exe and build record, runs the new release's
 *      stillbleed-setup --update (reusing the installed game data and the
 *      build cache; boot check and exe-hash comparison as at install), swaps
 *      the release files (STILLBLEED.exe, setup\, the documents) with backups
 *      in <root>\update\backup, checks the result and starts the game; any
 *      failure puts every backed-up file back, so the installed version still
 *      runs.  illbleed.ini, saves\ and bugreports\ are never touched.
 *   4. The next start of the game removes <root>\update\backup and staging.
 *
 * <root> is the release folder: illbleed.exe in <root>\game with build.json
 * beside it, <root>\STILLBLEED.exe and <root>\setup\stillbleed-setup.exe.  A
 * game installed by a launcher (build.json "launcher": true, written by setup
 * --launcher, or STILLBLEED_LAUNCHER set) is updated by the launcher instead;
 * a developer build (no build.json) is not updated at all.
 *
 * Test builds only (compiled with STILLBLEED_UPDATER_TEST: the updater's test
 * targets, never the game or a release): STILLBLEED_UPDATE_TEST_API=
 * http://127.0.0.1:<port> (or localhost) replaces https://api.github.com, and then every URL must be on
 * that loopback origin; any other value (another host, https, a path) is
 * ignored with a log line.  STILLBLEED_UPDATE_TEST_REPO names the repository
 * then (default test/STILLBLEED), and STILLBLEED_UPDATE_TEST_STATE=idle|
 * available|downloading|ready|failed|uptodate fakes a state for screenshots. */
#ifndef UPDATER_H
#define UPDATER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UPD_ZIP_MAX (256ll * 1000 * 1000)   /* the release zip (v0.7.24: 15 MB) */
#define UPD_SUMS_MAX (64 * 1024)
#define UPD_JSON_MAX (1024 * 1024)
#define UPD_NOTES_MAX 6000                  /* release notes shown, in bytes */
#define UPD_UNPACK_MAX (1024ll * 1000 * 1000)   /* everything unpacked */
#define UPD_UNPACK_FILES 20000

/* ---- formatting and checks (updater_fmt.c; no host calls: unit-tested) ---- */

/* A version: [v]MAJOR.MINOR.PATCH[-pre][+build], or what `git describe`
 * gives (0.7.24-3-gabc1234[-dirty]: a build after 0.7.24, dev = 1), with
 * " (no git)" and the like after a space ignored. */
typedef struct {
    int major, minor, patch;
    char pre[40];   /* "rc1" for 1.0.0-rc1; "" for a release */
    int dev;        /* git describe: commits after the tag (or -dirty) */
} upd_ver;
int upd_ver_parse(const char *s, upd_ver *v);   /* 1 ok, 0 not a version */
/* semver precedence: <0, 0, >0.  A pre-release is below its release; a dev
 * build (commits after a tag) is above the tag and below the next version. */
int upd_ver_cmp(const upd_ver *a, const upd_ver *b);
/* 1 latest is newer than current, 0 not, -1 either does not parse */
int upd_is_newer(const char *latest, const char *current);

/* SHA256SUMS.txt ("<64 hex>  <name>" or "<64 hex> *<name>" per line): the
 * hash listed for name, lower case.  1 found, 0 not listed, -1 the text is
 * malformed (a line that is neither blank nor such a line, or name listed
 * twice with different hashes). */
int upd_sums_find(const char *text, size_t n, const char *name, char hex_out[65]);

/* GitHub's "latest release" JSON for repo ("owner/name").  The release must
 * be published (not a draft, not a pre-release) and its tag a version; the
 * zip is <game_zip_prefix()>-v<version>-Windows-x64.zip and the sums SHA256SUMS.txt,
 * each with a browser_download_url under base_dl
 * ("https://github.com/<repo>/releases/download/" or the test origin's) and
 * a size (the zip at most UPD_ZIP_MAX, the sums at most UPD_SUMS_MAX).
 * notes: the body as plain text (upd_plain_notes). */
typedef struct {
    char name[160];
    char url[1024];
    int64_t size;
} upd_asset;
typedef struct {
    char tag[64], version[64], title[160];
    char notes[UPD_NOTES_MAX];
    char html_url[512];
    upd_asset zip, sums;
} upd_release;
/* 0 ok; else err says why (the release is not offered) */
int upd_release_parse(const char *json, size_t n, const char *base_dl, upd_release *r, char *err, size_t cap);
/* markdown -> plain text for the Settings screen: heading marks, emphasis
 * and code ticks dropped, links as their text, CRLF as LF, control
 * characters dropped; cut at cap - 1 bytes on a UTF-8 boundary ("..." then) */
void upd_plain_notes(const char *md, char *out, size_t cap);

/* a zip entry name the unpacker accepts: relative, '/'-separated, under
 * "<game_zip_dir()>/", no empty, "." or ".." part, no backslash, colon, control
 * or wildcard character, no part ending in a dot or a space, no Windows
 * device name (CON, NUL, COM1, ...), at most 200 bytes */
int upd_zip_name_ok(const char *name);

/* A URL the updater may contact.  test_base NULL: https only, host
 * api.github.com, github.com, objects.githubusercontent.com or
 * release-assets.githubusercontent.com, default port, no user info.  Else
 * the URL must start with test_base followed by '/' (the loopback test
 * origin).  1 allowed. */
int upd_url_allowed(const char *url, const char *test_base);
/* a test origin as STILLBLEED_UPDATE_TEST_API may give it: exactly
 * http://127.0.0.1:<port> or http://localhost:<port> (no path); 1 ok */
int upd_test_base_ok(const char *base);

/* a top-level string / boolean of a JSON object (build.json, expected.json):
 * 1 found (out filled), 0 absent or another type, -1 not a JSON object */
int upd_json_str(const char *json, size_t n, const char *key, char *out, size_t cap);
int upd_json_bool(const char *json, size_t n, const char *key, int *out);

/* ---- the updater (updater.c, Windows) ---- */
enum {
    UPD_AV_OK = 0,        /* can update itself */
    UPD_AV_DEV,           /* not an installed release (no build.json): update by hand */
    UPD_AV_LAUNCHER,      /* installed by a launcher: it updates the game */
    UPD_AV_NO_REPO,       /* the repository is not published yet (STILLBLEED_GITHUB_REPO placeholder) */
};
enum {
    UPD_IDLE = 0, UPD_CHECKING, UPD_UP_TO_DATE, UPD_AVAILABLE, UPD_DOWNLOADING, UPD_READY, UPD_INSTALLING,
    UPD_FAILED
};
typedef struct {
    int state;               /* UPD_* */
    int available;           /* UPD_AV_* */
    int dismissed;           /* "Not now" for this version (this session) */
    char current[64];        /* this build's version */
    char latest[64];         /* the release found (UPD_AVAILABLE and later) */
    char title[160];
    char notes[UPD_NOTES_MAX];
    char error[512];         /* UPD_FAILED: why, in plain words */
    int64_t done, total;     /* download bytes */
    int64_t last_check;      /* Unix seconds of the last check, 0 never */
    char root[1024];         /* the release folder ("" when not installed) */
} upd_status;

/* main.c at start-up, with a window: where the game is installed and
 * whether it can update itself (reads build.json; never the network) */
void updater_init(void);
void updater_status(upd_status *out);
/* the background check (manual: the button; else the daily automatic one) */
void updater_check(int manual);
void updater_download(void);      /* UPD_AVAILABLE -> UPD_DOWNLOADING -> UPD_READY / UPD_FAILED */
void updater_dismiss(int on);     /* "Not now" (1) / "Show" (0) */
/* UPD_READY: starts the staged release's STILLBLEED.exe --apply-update; 0
 * when it runs (the caller then closes the game), else -1 and status.error */
int updater_install(void);
/* once, on the first vblank with a window (overlay): the clean-up after an
 * update, and the automatic check when update_check is on and the last one
 * is a day old.  Never blocks: both run on a background thread. */
void updater_startup(void);
/* a one-line notice for a toast (the automatic check found a release, a
 * download finished, the game was updated); 1 and out filled once per event */
int updater_take_notice(char *out, size_t cap);

/* The first-launch welcome screen (overlay.cpp, with STILLBLEED_UPDATER
 * defined): _open is 1 when update_check is not chosen yet (setup did not
 * write it, no ILLBLEED_UPDATE_CHECK) and the game is not a launcher's, so
 * the screen draws an "Automatically check for updates" box (default off);
 * _choose is called once with the box's value from prompt_choose, before
 * hostopt_save, which then writes it. */
int updater_first_launch_open(void);
void updater_first_launch_choose(int on);
#ifdef STILLBLEED_UPDATER_TEST
/* tests (test_updater): the same steps on the calling thread.  root: the
 * release folder; api_base: "https://api.github.com" or a test origin;
 * repo: owner/name.  0 ok, else err. */
int updater_test_check(const char *api_base, const char *repo, upd_release *rel, char *err, size_t cap);
int updater_test_fetch(const char *api_base, const upd_release *rel, const char *root, char *err, size_t cap);
#endif

#ifdef __cplusplus
}
#endif
#endif
