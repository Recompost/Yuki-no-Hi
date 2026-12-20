/* Settings > Saves: the memory cards (vmucards.h does the work, on its own
 * thread: nothing here touches the disk).  Self-contained like
 * overlay_updates.cpp: the page calls draw_memory_cards_section() and
 * draw_saves_folder_button(); the rows are the Settings list's own
 * (overlay_internal.h ov_*), so the selected row's text goes to the
 * description panel.  A deletion or a restore asks first, in rows right
 * under the one chosen, and is done at the next start (vmucards.h says why). */
#include "overlay_internal.h"

extern "C" {
#include "hostopt.h"
#include "vmucards.h"
#include "gamedesc.h"   /* the product's name in the texts */
void overlay_message(const char *msg);   /* overlay.cpp: a toast */
}

#include <stdio.h>
#include <string.h>

enum { ASK_NONE, ASK_DELETE, ASK_RESTORE };
static struct {
    int kind, card;
    char name[64];
} g_ask;
static bool g_restore_list[VMUC_MAX];   /* a card's backups shown */
static double g_scan_t = -1e9;
static vmuc_status g_st;

static const char *k_count_desc =
    "How many memory cards are plugged in. The game's save and load screens let you pick one: Left / Right choose the "
    "controller port (A to D), and each card sits in its controller's first slot (A1, B1, C1, D1). Each card is its "
    "own file in the saves folder (vmu_a1.bin, vmu_b1.bin, ...), made blank the first time the game sees it.";

/* the product's name ("STILLBLEED") in "when <it> next starts" */
static const char *ov_product() {
    const char *p = game_text_get()->product;
    return p && *p ? p : "STILLBLEED";
}

static void money_text(int32_t m, char *out, size_t cap) {
    char d[24];
    snprintf(d, sizeof d, "%ld", (long)(m < 0 ? -m : m));
    char t[40];
    size_t n = strlen(d), k = 0;
    for (size_t i = 0; i < n; i++) {
        if (i && (n - i) % 3 == 0) t[k++] = ',';
        t[k++] = d[i];
    }
    t[k] = 0;
    snprintf(out, cap, "%s$%s", m < 0 ? "-" : "", t);
}

/* "2026-12-10 20:20" from a backup's name A1-20261210-202000[-before-...].bin */
static void backup_when(const char *name, char *out, size_t cap, const char **kind) {
    *kind = strstr(name, "-before-restore") ? "before a restore" : strstr(name, "-before-delete") ? "before a deletion" : "";
    const char *p = strchr(name, '-');
    int y, mo, d, h, mi, s;
    if (p && sscanf(p + 1, "%4d%2d%2d-%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) == 6)
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
    else
        snprintf(out, cap, "%s", name);
}

static void file_desc(const vmuc_file &f, char *out, size_t cap) {
    size_t k = 0;
    if (f.ib_ok) {
        int used = 0;
        for (int s = 0; s < VMUFS_IB_SLOTS; s++) used += f.ib[s].used;
        k += (size_t)snprintf(out + k, cap - k, "Illbleed's save file, %d of %d saves used:", used, VMUFS_IB_SLOTS);
        for (int s = 0; s < VMUFS_IB_SLOTS && k < cap; s++) {
            const vmufs_ib_slot &v = f.ib[s];
            if (!v.used) {
                k += (size_t)snprintf(out + k, cap - k, "\n%d: empty", s + 1);
                continue;
            }
            char who[24], where[64], m[40];
            if (v.character == 1) snprintf(who, sizeof who, "Eriko");
            else snprintf(who, sizeof who, "character %d", v.character);
            vmufs_illbleed_area(v.stage, where, sizeof where);
            money_text(v.money, m, sizeof m);
            k += (size_t)snprintf(out + k, cap - k, "\n%d: %s, in %s, %s", s + 1, who, where, m);
        }
    } else {
        k += (size_t)snprintf(out + k, cap - k, "%s%s%s", f.f.desc_vm[0] ? f.f.desc_vm : "A file",
                              f.f.desc_dc[0] ? ": " : ".", f.f.desc_dc);
    }
    if (k < cap)
        snprintf(out + k, cap - k, "\n\nChoose it to delete it from the card (you are asked first).");
}

static void draw_card(int k) {
    const vmuc_card &c = g_st.card[k];
    const char *cn = vmucards_card_name(k);
    char t[256], v[96], id[96];
    snprintf(t, sizeof t, "MEMORY CARD %s", cn);
    ov_section(t);
    if (!c.known) {
        ov_info("Reading the card...", OV_MUTED);
        return;
    }
    if (!c.in_use) ov_info("Not plugged in this time (Memory cards above): shown so you can manage its saves.", OV_MUTED);
    if (c.mem_only) {
        snprintf(t, sizeof t, "This time the game could not use card %s's file, so it plays on a blank card in memory: "
                              "saves to card %s are lost when %s closes.", cn, cn, ov_product());
        ov_info(t, OV_WARN);
    }
    if (c.locked) {
        snprintf(t, sizeof t, "Its file is there but cannot be read right now: another program (a sync tool or a virus "
                              "scanner) may have it open. The file is left as it is; close that program, then restart %s.",
                 ov_product());
        ov_info(t, OV_WARN);
    } else if (!c.exists && c.mem_only) {
        ov_info("No file: it could not be made. Check that the saves folder can be written to.", OV_WARN);
    } else if (!c.exists) {
        ov_info("Empty: its file is made, blank, when the game first sees the card.", OV_MUTED);
    } else if (!c.valid) {
        snprintf(t, sizeof t, "This card does not read as a memory card (%s). Restore a backup below, or move its file "
                              "out of the saves folder and the game starts a blank one.", c.why);
        ov_info(t, OV_WARN);
    } else {
        snprintf(t, sizeof t, "%d of %d blocks free.%s", c.free_blocks, c.user_blocks,
                 c.busy ? "  The game is saving to it." : "");
        ov_info(t, OV_MUTED);
        if (!c.nfiles) ov_info("No files on it yet.", OV_MUTED);
        for (int i = 0; i < c.nfiles; i++) {
            const vmuc_file &f = c.files[i];
            char d[700], when[40] = "";
            file_desc(f, d, sizeof d);
            if (f.f.year) snprintf(when, sizeof when, ", %04d-%02d-%02d %02d:%02d", f.f.year, f.f.month, f.f.day, f.f.hour, f.f.minute);
            snprintf(v, sizeof v, "%d block%s%s", f.f.blocks, f.f.blocks == 1 ? "" : "s", when);
            snprintf(id, sizeof id, "%s##%s:%s", f.f.name, cn, f.f.name);
            bool asking = g_ask.kind == ASK_DELETE && g_ask.card == k && !strcmp(g_ask.name, f.f.name);
            if (ov_button(id, v, d)) {
                if (asking) g_ask.kind = ASK_NONE;
                else {
                    g_ask.kind = ASK_DELETE;
                    g_ask.card = k;
                    snprintf(g_ask.name, sizeof g_ask.name, "%s", f.f.name);
                }
            }
            if (g_ask.kind == ASK_DELETE && g_ask.card == k && !strcmp(g_ask.name, f.f.name)) {
                snprintf(t, sizeof t, "Delete %s from memory card %s? %s", f.f.name, cn,
                         f.ib_ok ? "All three of its saves go with it." : "");
                ov_info(t, OV_WARN);
                snprintf(id, sizeof id, "Yes, delete %s##del%s", f.f.name, cn);
                char desc[400];
                snprintf(desc, sizeof desc, "The file is deleted when %s next starts, before the game reads the card: "
                                            "the game keeps the card's index in memory while it runs, so changing the "
                                            "card under it now could cost you saves. The card is backed up first "
                                            "(saves\\backups).", ov_product());
                if (ov_button_note(id, "at the next start", desc, "Until then you can cancel it here.")) {
                    vmucards_stage_delete(k, f.f.name);
                    g_ask.kind = ASK_NONE;
                }
                snprintf(id, sizeof id, "No, keep it##keep%s", cn);
                if (ov_button(id, "", "Leaves the card as it is.")) g_ask.kind = ASK_NONE;
            }
        }
    }
    if (c.pending) {
        if (c.pending == VMUC_PEND_RESTORE)
            snprintf(t, sizeof t, "At the next start this card is replaced by the backup %s (the card as it is then is "
                                  "backed up first).", c.pending_what);
        else
            snprintf(t, sizeof t, "At the next start %s %s deleted from this card (backed up first).", c.pending_what,
                     strchr(c.pending_what, ',') ? "are" : "is");
        ov_info(t, OV_WARN);
        snprintf(id, sizeof id, "Cancel the change##cancel%s", cn);
        if (ov_button(id, "", "Nothing happens to the card at the next start.")) vmucards_cancel(k);
    }
    if (c.exists) {
        snprintf(id, sizeof id, "Back up card %s##backup%s", cn, cn);
        const char *kind;
        char when[40] = "";
        if (c.nbackups) backup_when(c.backups[0], when, sizeof when, &kind);
        snprintf(v, sizeof v, "%s%s", c.nbackups ? "last " : "", when);
        if (ov_button_note(id, v,
                           c.mem_only ? "Copies the card's file, as it is on disk, to saves\\backups (named by the card "
                                        "and the time): the game has a blank card in memory this time, which is not "
                                        "saved. Done in the background."
                                      : "Copies the card, as the game has it now, to saves\\backups (named by the card "
                                        "and the time). Done in the background; refused while the game is saving to "
                                        "the card.",
                           "Backups are plain card images: a Dreamcast emulator reads them as well."))
            vmucards_backup(k);
    }
    snprintf(id, sizeof id, "Restore card %s from a backup##restore%s", cn, cn);
    snprintf(v, sizeof v, c.nbackups ? "%d backup%s" : "none yet", c.nbackups, c.nbackups == 1 ? "" : "s");
    if (ov_button(id, v, "Shows this card's backups; choose one to put it back on the card at the next start (you are "
                         "asked first)."))
        g_restore_list[k] = !g_restore_list[k];
    if (!g_restore_list[k]) return;
    if (!c.nbackups) ov_info("No backups of this card yet.", OV_MUTED);
    for (int b = 0; b < c.nbackups; b++) {
        const char *kind;
        char when[40];
        backup_when(c.backups[b], when, sizeof when, &kind);
        snprintf(id, sizeof id, "%s##bk%s%d", when, cn, b);
        if (ov_button(id, kind, c.backups[b])) {
            g_ask.kind = ASK_RESTORE;
            g_ask.card = k;
            snprintf(g_ask.name, sizeof g_ask.name, "%s", c.backups[b]);
        }
        if (g_ask.kind == ASK_RESTORE && g_ask.card == k && !strcmp(g_ask.name, c.backups[b])) {
            snprintf(t, sizeof t, "Replace memory card %s with the backup from %s? Saves made since then are lost "
                                  "(the card is backed up first).", cn, when);
            ov_info(t, OV_WARN);
            snprintf(id, sizeof id, "Yes, restore it##rs%s", cn);
            char desc[300];
            snprintf(desc, sizeof desc, "The card is replaced when %s next starts, before the game reads it: the game "
                                        "keeps the card's index in memory while it runs. The card as it is then is "
                                        "backed up first.", ov_product());
            if (ov_button_note(id, "at the next start", desc, "Until then you can cancel it here.")) {
                vmucards_stage_restore(k, c.backups[b]);
                g_ask.kind = ASK_NONE;
                g_restore_list[k] = false;
            }
            snprintf(id, sizeof id, "No, keep the card##rk%s", cn);
            if (ov_button(id, "", "Leaves the card as it is.")) g_ask.kind = ASK_NONE;
        }
    }
}

void draw_memory_cards_section() {
    double now = ImGui::GetTime();
    vmucards_status(&g_st);
    if (now - g_scan_t > 2.0 || now < g_scan_t) {   /* the list stays current while the page is up */
        g_scan_t = now;
        vmucards_scan();
    }
    char m[320];
    if (vmucards_take_message(m, sizeof m)) overlay_message(m);

    ov_section("MEMORY CARDS");
    static const char *const k_all[4] = {"1 (A1)", "2 (A1, B1)", "3 (A1, B1, C1)", "4 (A1 to D1)"};
    const char *names[4];
    int vals[4], n = 0, cur = g_hostopt.vmu_cards, idx = 0;
    for (int c = 1; c <= 4; c++) {
        if (c == 3 && cur != 3) continue;   /* 1, 2 or 4; 3 only when the ini says so */
        if (c == cur) idx = n;
        names[n] = k_all[c - 1];
        vals[n++] = c;
    }
    char note[160] = "";
    if (cur != g_st.session)
        snprintf(note, sizeof note, "Plugged in now: %d. %d from the next start of %s.", g_st.session, cur, ov_product());
    else
        snprintf(note, sizeof note, "A change applies at the next start. It never changes what is on a card.");
    if (ov_choice("Memory cards", &idx, names, n, "vmu_cards", k_count_desc, note)) {
        g_hostopt.vmu_cards = vals[idx];
        overlay_option_changed();
        overlay_restart_option("Memory cards");
    }
    if (cur != g_st.session) {
        char t[160];
        snprintf(t, sizeof t, "%d card%s from the next start (now %d).", cur, cur == 1 ? "" : "s", g_st.session);
        ov_info(t, OV_WARN);
    }
    int shown = g_st.session > cur ? g_st.session : cur;
    for (int k = 0; k < VMUC_MAX; k++)
        if (k < shown || (g_st.card[k].known && (g_st.card[k].exists || g_st.card[k].locked))) draw_card(k);
}

void draw_saves_folder_button() {
    if (ov_button_note("Open saves folder", "", "Opens the folder with the memory cards and their backups in File "
                                                "Explorer.",
                       g_st.dir[0] ? g_st.dir : nullptr))
        vmucards_open_folder();
}
