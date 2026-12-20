/* The updater's part of the Settings screen (updater.h does the work).
 * Self-contained so a page only has to call draw_updates_section() where
 * updates belong (Settings > Help); it draws with the Settings list's own
 * rows (overlay_internal.h ov_*), so the selected row's text goes to the
 * description panel like every other option's.  The first-launch screen
 * offers the daily check through updater_first_launch_open / _choose
 * (updater.h). */
#include "overlay_internal.h"

extern "C" {
#include "bugreport.h"
#include "hostopt.h"
#include "updater.h"
#include "gamedesc.h"    /* the product's names */
void overlay_message(const char *msg);   /* overlay.cpp: a toast */
}
#include "savestate.h"   /* sh4rt_ss_pending */

#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *upd_privacy() {
    static char b[256];
    snprintf(b, sizeof b, "Nothing goes online unless you press Check for updates or switch the daily check on. A check "
             "asks GitHub for %s's newest release; nothing about you or this PC is sent.", game_product());
    return b;
}

static void upd_daily_option(const upd_status &s) {
    if (s.available == UPD_AV_DEV || s.available == UPD_AV_LAUNCHER) return;
    if (ov_toggle("Check for updates automatically", g_hostopt.update_check != 0, "update_check",
                  "Once a day, when the game starts, look for a new release in the background; a short notice says "
                  "when there is one. Off: only when you press Check for updates.")) {
        hostopt_update_check_set(!g_hostopt.update_check);
        overlay_option_changed();
        if (g_hostopt.update_check) overlay_restart_option("Check for updates automatically");
    }
}

/* the release notes, shortened for the list (the release page has all of it) */
static void upd_notes(const char *n) {
    /* compact: no blank lines, no markdown heading marks, no carriage returns */
    char b[1400];
    size_t k = 0;
    bool line_start = true, cut = false;
    for (const char *p = n; *p; p++) {
        if (*p == '\r') continue;
        if (line_start) {
            if (*p == '\n') continue;                       /* blank line */
            if (*p == '#') {                                 /* "## Fixed" -> "Fixed" */
                while (*p == '#') p++;
                while (*p == ' ') p++;
                if (!*p) break;
                if (*p == '\n') continue;
            }
        }
        if (k >= sizeof b - 4) { cut = true; break; }
        b[k++] = *p;
        line_start = (*p == '\n');
    }
    while (k > 0 && b[k - 1] == '\n') k--;
    if (cut)
        while (k > 0 && ((unsigned char)b[k] & 0xC0) == 0x80) k--;   /* never half a character */
    if (!k) return;
    memcpy(b + k, cut ? "..." : "", cut ? 4 : 1);
    ov_info(b, OV_TEXT);
}

void draw_updates_section() {
    upd_status s;
    updater_status(&s);
    static bool explained;   /* the button pressed while the release page is not published */
    ov_section("UPDATES");
    /* the product's own names (gamedesc.h: STILLBLEED's for STILLBLEED) */
    const char *pn = game_product(), *stub = game_stub_exe(), *k_upd_privacy = upd_privacy();
    char cur[96], t[400];
    snprintf(cur, sizeof cur, "This is %s %s.", pn, s.current);
    switch (s.available) {
    case UPD_AV_DEV:
        ov_info(cur, OV_MUTED);
        if (!game_update_repo()[0])   /* a game with no in-game updates  */
            snprintf(t, sizeof t, "%s is not updated from here: unpack a new release and run its %s.", pn, stub);
        else
            snprintf(t, sizeof t, "This copy was not installed by %s's setup (a developer build), so it is not updated "
                     "from here: build the new version, or unpack a new release and run its %s.", pn, stub);
        ov_info(t, OV_MUTED);
        return;
    case UPD_AV_LAUNCHER:
        ov_info(cur, OV_MUTED);
        snprintf(t, sizeof t, "%s was installed by a launcher (RecompLauncher, Quiver): the launcher updates it.", pn);
        ov_info(t, OV_MUTED);
        return;
    case UPD_AV_NO_REPO:
        if (ov_button("Check for updates", s.current, k_upd_privacy)) explained = true;
        if (explained) {
            snprintf(t, sizeof t, "Updates will be offered here once %s's release page is published. Until then, new "
                     "versions come from where you got this one: unpack the new release over this folder and start "
                     "its %s.", pn, stub);
            ov_info(t, OV_MUTED);
        }
        upd_daily_option(s);
        return;
    }
    char v[96];
    switch (s.state) {
    case UPD_CHECKING:
        ImGui::BeginDisabled();
        ov_button("Check for updates", "Checking...", k_upd_privacy);
        ImGui::EndDisabled();
        break;
    case UPD_AVAILABLE:
        snprintf(v, sizeof v, "%s available", s.latest);
        if (s.dismissed) {
            if (ov_button("Show the new version", v, "Shows the release notes again, with Download and install."))
                updater_dismiss(0);
            break;
        }
        /* the release title only when it says more than the version ("STILLBLEED 1.0.1" says nothing new) */
        if (s.title[0] && !strstr(s.title, s.latest))
            snprintf(cur, sizeof cur, "%s %s is available (%s)", pn, s.latest, s.title);
        else
            snprintf(cur, sizeof cur, "%s %s is available", pn, s.latest);
        ov_info(cur, OV_GOOD);
        upd_notes(s.notes);
        if (ov_button("Download and install", s.latest,
                      "Downloads the release from GitHub in the background (the game keeps running) and checks it "
                      "against the SHA-256 the release publishes. Nothing is installed until you choose Install now."))
            updater_download();
        if (ov_button("Not now", "", "Keeps this version. Check for updates shows the new one again."))
            updater_dismiss(1);
        break;
    case UPD_DOWNLOADING: {
        char lab[160];
        float f = s.total > 0 ? (float)((double)s.done / (double)s.total) : 0.f;
        snprintf(lab, sizeof lab, "Downloading %s %s:  %.1f of %.1f MB", pn, s.latest, (double)s.done / 1e6,
                 (double)s.total / 1e6);
        ov_progress(f, lab);
        break;
    }
    case UPD_READY: {
        snprintf(cur, sizeof cur, "%s %s is downloaded and checked.", pn, s.latest);
        ov_info(cur, OV_GOOD);
        bool busy = sh4rt_ss_pending() || bugreport_busy();
        ImGui::BeginDisabled(busy);
        if (ov_button("Install now and restart", busy ? "waiting for a save or report" : s.latest,
                      "Closes the game (your settings are saved; progress since your last save in the game is lost), "
                      "rebuilds it from your installed game data in a small window (a minute or two) and starts it "
                      "again. Your saves, quick saves, settings and bug reports are kept. If anything fails, this "
                      "version stays installed.") &&
            updater_install() == 0)
            overlay_close_game();
        ImGui::EndDisabled();
        break;
    }
    case UPD_INSTALLING:
        ov_info("Closing the game to install the update...", OV_MUTED);
        break;
    default:   /* idle, up to date, failed */
        if (ov_button("Check for updates", s.state == UPD_UP_TO_DATE ? "Up to date" : s.current, k_upd_privacy))
            updater_check(1);
        if (s.state == UPD_UP_TO_DATE) {
            snprintf(cur, sizeof cur, "You have the newest version (%s).", s.current);
            ov_info(cur, OV_GOOD);
        }
        if (s.state == UPD_FAILED) ov_info(s.error, OV_WARN);
        break;
    }
    if (s.last_check > 0) {
        time_t t = (time_t)s.last_check;
        struct tm lt;
        char when[64] = "";
#ifdef _WIN32
        if (localtime_s(&lt, &t) == 0) strftime(when, sizeof when, "%Y-%m-%d %H:%M", &lt);
#else
        if (localtime_r(&t, &lt)) strftime(when, sizeof when, "%Y-%m-%d %H:%M", &lt);
#endif
        snprintf(cur, sizeof cur, "Last checked: %s", when);
        ov_info(cur, OV_MUTED);
    }
    upd_daily_option(s);
}

void updates_vblank(bool quiet) {
    updater_startup();
    if (quiet) return;
    char m[256];
    if (updater_take_notice(m, sizeof m)) overlay_message(m);
}
