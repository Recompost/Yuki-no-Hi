/* The memory cards: their files, and Settings > Saves' list, backups,
 * restores and deletions (vmucards.h). */
#include "vmucards.h"
#include "hostopt.h"
#include "maple_internal.h"
#include "host.h"
#include "gamedesc.h"   /* the product's name in the messages */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
void overlay_message(const char *msg);   /* overlay.cpp: a toast */
#endif

#define BUSY_VBLANKS 120   /* a block written in the last 2 s of play: the game is saving */

static int g_session;
static const char *const k_names[VMUC_MAX] = {"A1", "B1", "C1", "D1"};

static void card_dir(char *out, size_t cap);
int vmucards_session_begin(void) {
    char d[8];
    card_dir(d, sizeof d);   /* the folder, before any other thread asks */
    int n = g_hostopt.vmu_cards;
    g_session = n < 1 ? 1 : n > VMUC_MAX ? VMUC_MAX : n;
    return g_session;
}
int vmucards_session_count(void) { return g_session ? g_session : 1; }
const char *vmucards_card_name(int card) { return card >= 0 && card < VMUC_MAX ? k_names[card] : "?"; }

/* ---------------- paths ---------------- */
/* card A1: ILLBLEED_VMU, else saves\vmu_a1.bin beside the executable (the
 * folder made if missing) */
static void base_path(char *out, size_t cap) {
    const char *env = getenv("ILLBLEED_VMU");
    if (env && *env) { snprintf(out, cap, "%s", env); return; }
#ifdef _WIN32
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof exe);
    if (n > 0 && n < sizeof exe) {
        char *slash = strrchr(exe, '\\');
        if (slash) {
            slash[1] = 0;
            snprintf(out, cap, "%ssaves", exe);
            CreateDirectoryA(out, NULL);
            snprintf(out, cap, "%ssaves\\vmu_a1.bin", exe);
            return;
        }
    }
#endif
    host_mkdir("saves");
    snprintf(out, cap, "saves/vmu_a1.bin");
}

/* where a path's file name starts */
static const char *file_part(const char *p) {
    const char *a = strrchr(p, '\\'), *b = strrchr(p, '/');
    if (b > a) a = b;
    return a ? a + 1 : p;
}

static int vc_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

void vmucards_card_path(int card, char *out, size_t cap) {
    char base[1024];
    base_path(base, sizeof base);
    if (card <= 0 || card >= VMUC_MAX) { snprintf(out, cap, "%s", base); return; }
    const char *name = file_part(base);
    int dir_len = (int)(name - base);
    char id[3] = {(char)tolower((unsigned char)k_names[card][0]), k_names[card][1], 0};
    if (vc_ieq(name, "vmu_a1.bin")) {
        snprintf(out, cap, "%.*svmu_%s.bin", dir_len, base, id);
        return;
    }
    const char *dot = strrchr(name, '.');
    int stem = dot ? (int)(dot - base) : (int)strlen(base);
    snprintf(out, cap, "%.*s_%s%s", stem, base, id, dot ? dot : "");
}

/* the folder the cards are in (worked out once: no disk access after the
 * first call), and its backups / pending folders */
static char g_dir[1024];
static void card_dir(char *out, size_t cap) {
    if (!g_dir[0]) {
        char base[1024];
        base_path(base, sizeof base);
        int n = (int)(file_part(base) - base);
        if (n > 0) snprintf(g_dir, sizeof g_dir, "%.*s", n - 1, base);
        else snprintf(g_dir, sizeof g_dir, ".");
    }
    snprintf(out, cap, "%s", g_dir);
}
static void sub_dir(const char *sub, char *out, size_t cap) {
    char d[1024];
    card_dir(d, sizeof d);
    snprintf(out, cap, "%s" HOST_SEP "%s", d, sub);
}
static void pending_path(int card, const char *ext, char *out, size_t cap) {
    char d[1024];
    sub_dir("pending", d, sizeof d);
    snprintf(out, cap, "%s" HOST_SEP "%s.%s", d, k_names[card], ext);
}
static void make_dir(const char *p) {
#ifdef _WIN32
    CreateDirectoryA(p, NULL);
#else
    host_mkdir(p);
#endif
}

/* ---------------- files ---------------- */
/* 0 a 128 KiB image, -1 no such file, -2 a file that is not one, -3 a file
 * that is there but cannot be opened (another program holds it, no
 * permission): never taken for a missing one (review round 5 F-1) */
static int read_image(const char *path, uint8_t *img) {
    FILE *f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? -1 : -3;
    size_t n = fread(img, 1, VMUFS_IMAGE, f);
    int extra = fgetc(f) != EOF;
    fclose(f);
    return n == VMUFS_IMAGE && !extra ? 0 : -2;
}

/* written whole to path.tmp, then moved over path; read back */
static int write_image(const char *path, const uint8_t *img) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int ok = fwrite(img, 1, VMUFS_IMAGE, f) == VMUFS_IMAGE && fflush(f) == 0;
    ok &= fclose(f) == 0;
    if (!ok) { remove(tmp); return -1; }
#ifdef _WIN32
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(tmp); return -1; }
#else
    if (host_replace_file(tmp, path)) { remove(tmp); return -1; }
#endif
    static uint8_t back[VMUFS_IMAGE];
    return read_image(path, back) == 0 && !memcmp(back, img, VMUFS_IMAGE) ? 0 : -1;
}

static void stamp(char *out, size_t cap) {
    time_t t = time(NULL);
    struct tm lt;
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    lt = *localtime(&t);
#endif
    strftime(out, cap, "%Y%m%d-%H%M%S", &lt);
}

/* a file's size in bytes, -1 when it cannot be opened */
static long long vc_file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    long long n = -1;
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) == 0) n = _ftelli64(f);
#else
    if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
#endif
    fclose(f);
    return n;
}

/* src copied byte for byte, whatever its size, to dst (through dst.tmp) */
static int copy_raw(const char *src, const char *dst) {
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(tmp, "wb");
    if (!out) { fclose(in); return -1; }
    static char buf[65536];
    size_t n;
    int ok = 1;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    ok &= !ferror(in);
    fclose(in);
    ok &= fflush(out) == 0;
    ok &= fclose(out) == 0;
    if (!ok) { remove(tmp); return -1; }
#ifdef _WIN32
    if (!MoveFileExA(tmp, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(tmp); return -1; }
#else
    if (host_replace_file(tmp, dst)) { remove(tmp); return -1; }
#endif
    long long ns = vc_file_size(src), nd = vc_file_size(dst);   /* -1 (not readable) is never a match */
    return ns >= 0 && nd >= 0 && ns == nd ? 0 : -1;
}

/* saves\backups\<card>-<time><suffix>.bin: the image img, or (img NULL) the
 * file src as it is, whatever its size; its name to name, its path to full */
static int write_backup_from(int card, const uint8_t *img, const char *src, const char *suffix, char *name,
                             size_t cap, char *full, size_t fcap) {
    char d[1024], ts[32], path[1200];
    sub_dir("backups", d, sizeof d);
    make_dir(d);
    stamp(ts, sizeof ts);
    snprintf(name, cap, "%s-%s%s.bin", k_names[card], ts, suffix);
    snprintf(path, sizeof path, "%s" HOST_SEP "%s", d, name);
    for (int k = 2; k < 100; k++) {   /* two in the same second */
        FILE *f = fopen(path, "rb");
        if (!f) break;
        fclose(f);
        snprintf(name, cap, "%s-%s%s-%d.bin", k_names[card], ts, suffix, k);
        snprintf(path, sizeof path, "%s" HOST_SEP "%s", d, name);
    }
    if (full) snprintf(full, fcap, "%s", path);
    return img ? write_image(path, img) : copy_raw(src, path);
}
static int write_backup(int card, const uint8_t *img, const char *suffix, char *name, size_t cap) {
    return write_backup_from(card, img, NULL, suffix, name, cap, NULL, 0);
}

static int vc_file_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

/* ---------------- messages ---------------- */
#ifdef _WIN32
static CRITICAL_SECTION g_cs;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_cs(PINIT_ONCE o, PVOID p, PVOID *c) { (void)o; (void)p; (void)c; InitializeCriticalSection(&g_cs); return TRUE; }
static void lock(void) { InitOnceExecuteOnce(&g_once, init_cs, NULL, NULL); EnterCriticalSection(&g_cs); }
static void unlock(void) { LeaveCriticalSection(&g_cs); }
#else
static void lock(void) {}
static void unlock(void) {}
#endif

static char g_msg[300];
static unsigned g_msg_gen, g_msg_taken;
/* "STILLBLEED": in "when <it> next starts" */
static const char *product_name(void) {
    const char *p = game_text_get()->product;
    return p && *p ? p : "STILLBLEED";
}

static void message(const char *fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[vmucards] %s\n", b);
    lock();
    snprintf(g_msg, sizeof g_msg, "%s", b);
    g_msg_gen++;
    unlock();
}
int vmucards_take_message(char *out, size_t cap) {
    int r = 0;
    lock();
    if (g_msg_taken != g_msg_gen) {
        g_msg_taken = g_msg_gen;
        snprintf(out, cap, "%s", g_msg);
        r = 1;
    }
    unlock();
    return r;
}

/* ---------------- start-up: what is staged ---------------- */
static int read_text(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    return 0;
}

static void drop_pending(int card) {
    char p[1200];
    pending_path(card, "restore", p, sizeof p);
    remove(p);
    pending_path(card, "restore.txt", p, sizeof p);
    remove(p);
    pending_path(card, "delete", p, sizeof p);
    remove(p);
}

/* what is staged for one card, done: 0 nothing staged, 1 done, -1 failed
 * (the card left as it was); the toast to toast, a shorter line for a
 * message about several cards to brief */
static int apply_one(int card, const char *path, char *toast, size_t tcap, char *brief, size_t bcap, int *backed) {
    toast[0] = brief[0] = 0;
    *backed = 0;
    if (card < 0 || card >= VMUC_MAX) return 0;
    char pr[1200], pd[1200];
    pending_path(card, "restore", pr, sizeof pr);
    pending_path(card, "delete", pd, sizeof pd);
    int restore = vc_file_exists(pr), del = !restore && vc_file_exists(pd);
    if (!restore && !del) return 0;
    static uint8_t cur[VMUFS_IMAGE], next[VMUFS_IMAGE];
    const char *cn = k_names[card];
    char why[160] = "", bk[96] = "", bkpath[1200] = "", gone[200] = "";
    int rr = read_image(path, cur);
    int have = rr == 0;
    int odd = rr == -2;   /* a file that is not a 128 KiB image: kept, as it is, before it is replaced */
    int ok = 1;
    if (rr == -3) {   /* there, but not readable now: neither backed up nor replaced (review round 5 F-1) */
        ok = 0;
        snprintf(why, sizeof why, "the card's file cannot be read");
    } else if (restore) {
        ok = read_image(pr, next) == 0 && vmufs_check(next, why, sizeof why) == 0;
        if (!ok && !why[0]) snprintf(why, sizeof why, "the staged backup is not a card image");
    } else {
        char list[2048];
        ok = have && read_text(pd, list, sizeof list) == 0;
        if (!ok) snprintf(why, sizeof why, "the card's file cannot be read");
        if (ok) memcpy(next, cur, VMUFS_IMAGE);
        for (char *line = list, *nl; ok && line && *line; line = nl) {
            nl = strchr(line, '\n');
            if (nl) *nl++ = 0;
            size_t k = strlen(line);
            while (k && (line[k - 1] == '\r' || line[k - 1] == ' ')) line[--k] = 0;
            if (!k) continue;
            vmufs_file fl[64];
            int nf = vmufs_list(next, fl, 64), there = 0;
            for (int i = 0; i < nf; i++) there |= !strcmp(fl[i].name, line);
            if (there && vmufs_delete(next, line, why, sizeof why)) ok = 0;
            if (there && ok && strlen(gone) + k + 3 < sizeof gone)
                snprintf(gone + strlen(gone), sizeof gone - strlen(gone), "%s%s", gone[0] ? ", " : "", line);
        }
    }
    if (ok && (have || odd) &&
        write_backup_from(card, have ? cur : NULL, path, restore ? "-before-restore" : "-before-delete", bk, sizeof bk,
                          bkpath, sizeof bkpath)) {
        ok = 0;
        bk[0] = 0;
        snprintf(why, sizeof why, "its backup could not be written");
    }
    int wrote = 0;
    if (ok && write_image(path, next)) {
        ok = 0;
        wrote = 1;
        snprintf(why, sizeof why, "the new card could not be written");
    } else if (ok) {
        wrote = 1;
    }
    if (ok) {   /* read back and checked */
        static uint8_t back[VMUFS_IMAGE];
        ok = read_image(path, back) == 0 && vmufs_check(back, why, sizeof why) == 0;
        if (ok && !restore) {   /* and the files are gone */
            vmufs_file fl[64];
            int nf = vmufs_list(back, fl, 64);
            for (int i = 0; ok && i < nf; i++) {
                size_t n = strlen(fl[i].name);
                for (const char *q = strstr(gone, fl[i].name); ok && q; q = strstr(q + 1, fl[i].name))
                    if ((q == gone || q[-1] == ' ') && (q[n] == 0 || q[n] == ',')) {
                        ok = 0;
                        snprintf(why, sizeof why, "%s is still on the card", fl[i].name);
                    }
            }
        }
    }
    if (ok && restore) {
        char src[200] = "";
        pending_path(card, "restore.txt", pr, sizeof pr);
        read_text(pr, src, sizeof src);
        snprintf(toast, tcap, "Memory card %s restored from %s%s%s.", cn, src[0] ? src : "a backup",
                 !bk[0] ? "" : odd ? "; its old file (not a card image) is in backups as " : "; the card before it is in backups as ",
                 bk);
        snprintf(brief, bcap, "Memory card %s restored from %s.", cn, src[0] ? src : "a backup");
    } else if (ok) {
        if (gone[0])
            snprintf(toast, tcap, "Memory card %s: %s deleted%s%s.", cn, gone,
                     bk[0] ? "; the card before it is in backups as " : "", bk);
        else
            snprintf(toast, tcap, "Memory card %s: the files to delete were no longer on it.", cn);
        if (gone[0]) snprintf(brief, bcap, "Memory card %s: %s deleted.", cn, gone);
        else snprintf(brief, bcap, "%s", toast);
    } else {
        snprintf(toast, tcap, "Memory card %s was left as it was: %s.", cn, why);
        snprintf(brief, bcap, "%s", toast);
        if (have && wrote) write_image(path, cur);       /* the old card back, as it was */
        if (odd && wrote) copy_raw(bkpath, path);        /* or the old file */
    }
    drop_pending(card);
    *backed = ok && bk[0];
    fprintf(stderr, "[vmucards] %s\n", toast);
    return ok ? 1 : -1;
}

int vmucards_apply_pending(int card, const char *path) {
    char toast[400], brief[300];
    int backed;
    int r = apply_one(card, path, toast, sizeof toast, brief, sizeof brief, &backed);
#ifdef _WIN32
    if (r) overlay_message(toast);
#endif
    return r < 0 ? -1 : 0;
}

int vmucards_apply_all_pending(char *out, size_t cap) {
    static char toast[VMUC_MAX][400], brief[VMUC_MAX][300];
    int res[VMUC_MAX], done = 0, failed = 0, last = -1, backups = 0;
    for (int k = 0; k < VMUC_MAX; k++) {   /* every card: one not plugged in this run can have a change staged too */
        char path[1024];
        vmucards_card_path(k, path, sizeof path);
        int backed;
        res[k] = apply_one(k, path, toast[k], sizeof toast[k], brief[k], sizeof brief[k], &backed);
        backups += backed;
        if (res[k]) last = k;
        done += res[k] > 0;
        failed += res[k] < 0;
    }
    char m[1200] = "";
    if (done + failed == 1) {
        snprintf(m, sizeof m, "%s", toast[last]);
    } else if (done + failed > 1) {   /* one message (a toast shows only the newest): failures first */
        for (int pass = 0; pass < 2; pass++)
            for (int k = 0; k < VMUC_MAX; k++)
                if (pass ? res[k] > 0 : res[k] < 0)
                    snprintf(m + strlen(m), sizeof m - strlen(m), "%s%s", m[0] ? " " : "", brief[k]);
        if (backups) {   /* the real folder when ILLBLEED_VMU puts the cards elsewhere */
            char bd[1100] = "saves" HOST_SEP "backups";
            const char *env = getenv("ILLBLEED_VMU");
            if (env && *env) sub_dir("backups", bd, sizeof bd);
            snprintf(m + strlen(m), sizeof m - strlen(m), " The cards as they were are in %s.", bd);
        }
    }
    if (out && cap) snprintf(out, cap, "%s", m);
#ifdef _WIN32
    if (m[0]) overlay_message(m);
#endif
    return failed ? -1 : 0;
}

/* ---------------- the worker ---------------- */
enum { J_SCAN, J_BACKUP, J_RESTORE, J_DELETE, J_CANCEL, J_FOLDER };
typedef struct {
    int kind, card;
    char arg[64];
} job;
static job g_q[16];
static int g_qn;
static vmuc_status g_st;   /* under lock() */

static int cmp_desc(const void *a, const void *b) { return strcmp((const char *)b, (const char *)a); }

static void scan_backups(int card, vmuc_card *c) {
    c->nbackups = 0;
#ifdef _WIN32
    char d[1024], pat[1200];
    sub_dir("backups", d, sizeof d);
    snprintf(pat, sizeof pat, "%s" HOST_SEP "%s-*.bin", d, k_names[card]);
    static char names[256][64];
    int n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strlen(fd.cFileName) < 64 && n < 256)
                snprintf(names[n++], 64, "%s", fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(names, (size_t)n, 64, cmp_desc);
    for (int i = 0; i < n && i < VMUC_BACKUPS; i++) snprintf(c->backups[i], 64, "%s", names[i]);
    c->nbackups = n < VMUC_BACKUPS ? n : VMUC_BACKUPS;
#else
    (void)card;
#endif
}

/* the card's image as the game sees it (in use, its file the card) or its
 * file: 1 an image, 2 a file that is not a 128 KiB image, 0 no file, 3 a
 * file that is there but cannot be opened (review round 6 N-2).  A card
 * the game has in memory only (its file the wrong size, or not creatable) is
 * read from its file: the blank in memory is not what the player has. */
enum { CI_NONE, CI_IMAGE, CI_ODD, CI_LOCKED };
static int card_image(int card, uint8_t *img, int *busy) {
    long long writes = 0, idle = -1;
    *busy = 0;
    if (card < vmucards_session_count() && vmu_unit_persisted(card) &&
        vmu_unit_snapshot(card, img, &writes, &idle) == 0) {
        *busy = idle >= 0 && idle < BUSY_VBLANKS;
        return CI_IMAGE;
    }
    char path[1024];
    vmucards_card_path(card, path, sizeof path);
    int r = read_image(path, img);
    return r == 0 ? CI_IMAGE : r == -2 ? CI_ODD : r == -3 ? CI_LOCKED : CI_NONE;
}

static void scan_card(int card, vmuc_card *c) {
    static uint8_t img[VMUFS_IMAGE];
    memset(c, 0, sizeof *c);
    c->known = 1;
    c->in_use = card < vmucards_session_count() && vmu_unit_open(card);
    c->mem_only = c->in_use && !vmu_unit_persisted(card);
    int busy;
    int got = card_image(card, img, &busy);
    c->exists = got != CI_NONE && got != CI_LOCKED;
    c->locked = got == CI_LOCKED;
    c->busy = busy;
    if (got == CI_ODD) {
        char path[1024];
        vmucards_card_path(card, path, sizeof path);
        snprintf(c->why, sizeof c->why, "its file is %lld bytes, not a %d-byte card image", vc_file_size(path),
                 (int)VMUFS_IMAGE);
    } else if (c->exists) {
        c->valid = vmufs_check(img, c->why, sizeof c->why) == 0;
        if (c->valid) {
            vmufs_file fl[VMUC_FILES];
            int n = vmufs_list(img, fl, VMUC_FILES);
            c->nfiles = n < 0 ? 0 : n;
            for (int i = 0; i < c->nfiles; i++) {
                c->files[i].f = fl[i];
                c->files[i].ib_ok = vmufs_illbleed_slots(img, &fl[i], c->files[i].ib);
            }
            c->free_blocks = vmufs_free_blocks(img);
            c->user_blocks = vmufs_user_blocks(img);
        }
    }
    char p[1200], txt[2048];
    pending_path(card, "restore", p, sizeof p);
    if (vc_file_exists(p)) {
        c->pending = VMUC_PEND_RESTORE;
        pending_path(card, "restore.txt", p, sizeof p);
        txt[0] = 0;
        read_text(p, txt, 200);
        snprintf(c->pending_what, sizeof c->pending_what, "%s", txt[0] ? txt : "a backup");
    } else {
        pending_path(card, "delete", p, sizeof p);
        if (read_text(p, txt, sizeof txt) == 0 && txt[0]) {
            c->pending = VMUC_PEND_DELETE;
            for (char *q = txt; *q; q++)
                if (*q == '\n') *q = q[1] ? ',' : 0;
            for (char *q = txt; *q; q++)
                if (*q == '\r') memmove(q, q + 1, strlen(q));
            snprintf(c->pending_what, sizeof c->pending_what, "%s", txt);
        }
    }
    scan_backups(card, c);
}

static void do_scan(void) {
    static vmuc_card cards[VMUC_MAX];
    for (int k = 0; k < VMUC_MAX; k++) scan_card(k, &cards[k]);
    lock();
    memcpy(g_st.card, cards, sizeof cards);
    g_st.scans++;
    unlock();
}

static void do_backup(int card) {
    static uint8_t img[VMUFS_IMAGE];
    int busy;
    const char *cn = k_names[card];
    int got = card_image(card, img, &busy);
    if (got == CI_LOCKED) { message("Memory card %s's file cannot be read right now: another program may have it open.", cn); return; }
    if (got == CI_NONE) { message("Memory card %s has no file to back up.", cn); return; }
    if (busy) { message("The game is saving to memory card %s: back it up when the save is done.", cn); return; }
    char why[160], name[96];
    if (got == CI_ODD) {   /* the file itself, as it is: it may be all there is */
        char path[1024];
        vmucards_card_path(card, path, sizeof path);
        if (write_backup_from(card, NULL, path, "", name, sizeof name, NULL, 0))
            message("Memory card %s could not be backed up.", cn);
        else
            message("Memory card %s's file is not a card image; it is backed up as it is, as %s.", cn, name);
        return;
    }
    if (vmufs_check(img, why, sizeof why)) {   /* still kept: it may be all there is */
        message("Memory card %s does not read as a sound card (%s); backing it up as it is.", cn, why);
    }
    if (write_backup(card, img, "", name, sizeof name)) message("Memory card %s could not be backed up.", cn);
    else message("Memory card %s backed up as %s.", cn, name);
}

static void do_restore(int card, const char *backup) {
    static uint8_t img[VMUFS_IMAGE], now[VMUFS_IMAGE];
    const char *cn = k_names[card];
    int busy;
    card_image(card, now, &busy);
    if (busy) { message("The game is saving to memory card %s: try again when the save is done.", cn); return; }
    char d[1024], path[1200], why[160];
    sub_dir("backups", d, sizeof d);
    snprintf(path, sizeof path, "%s" HOST_SEP "%s", d, backup);
    if (strchr(backup, '\\') || strchr(backup, '/') || read_image(path, img)) {
        message("%s is not a memory card image.", backup);
        return;
    }
    if (vmufs_check(img, why, sizeof why)) { message("%s cannot be restored: %s.", backup, why); return; }
    char pd[1200], pr[1200];
    sub_dir("pending", pd, sizeof pd);
    make_dir(pd);
    pending_path(card, "delete", pd, sizeof pd);
    remove(pd);   /* the restore replaces the card: staged deletions go */
    pending_path(card, "restore", pr, sizeof pr);
    if (write_image(pr, img)) { message("The restore of memory card %s could not be staged.", cn); return; }
    pending_path(card, "restore.txt", pr, sizeof pr);
    FILE *f = fopen(pr, "wb");
    if (f) {
        fputs(backup, f);
        fclose(f);
    }
    message("Memory card %s will be restored from %s when %s next starts.", cn, backup, product_name());
}

static void do_delete(int card, const char *file) {
    static uint8_t img[VMUFS_IMAGE];
    const char *cn = k_names[card];
    char p[1200], why[160];
    pending_path(card, "restore", p, sizeof p);
    if (vc_file_exists(p)) { message("A restore is staged for memory card %s: cancel it first.", cn); return; }
    int busy;
    int got = card_image(card, img, &busy);
    if (got == CI_LOCKED) { message("Memory card %s's file cannot be read right now: another program may have it open.", cn); return; }
    if (got == CI_NONE) { message("Memory card %s has no file.", cn); return; }
    if (got == CI_ODD) { message("Memory card %s's file is not a card image.", cn); return; }
    if (busy) { message("The game is saving to memory card %s: try again when the save is done.", cn); return; }
    if (vmufs_delete(img, file, why, sizeof why)) {   /* a trial on a copy: the result checks out */
        message("%s cannot be deleted from memory card %s: %s.", file, cn, why);
        return;
    }
    char d[1024], txt[2048] = "";
    sub_dir("pending", d, sizeof d);
    make_dir(d);
    pending_path(card, "delete", p, sizeof p);
    read_text(p, txt, sizeof txt);
    char line[80];
    snprintf(line, sizeof line, "%s\n", file);
    int staged = 0;   /* whole lines: AA.DAT staged does not stage A.DAT (review round 5 F-4) */
    for (const char *q = strstr(txt, line); q && !staged; q = strstr(q + 1, line))
        staged = q == txt || q[-1] == '\n';
    if (!staged) {
        FILE *f = fopen(p, "ab");
        if (!f || fputs(line, f) < 0) {
            if (f) fclose(f);
            message("The deletion could not be staged.");
            return;
        }
        fclose(f);
    }
    message("%s will be deleted from memory card %s when %s next starts.", file, cn, product_name());
}

static void do_cancel(int card) {
    drop_pending(card);
    message("Memory card %s: nothing will change at the next start.", k_names[card]);
}

static void do_folder(void) {
#ifdef _WIN32
    char d[1024];
    card_dir(d, sizeof d);
    make_dir(d);
    ShellExecuteA(NULL, "open", d, NULL, NULL, SW_SHOWNORMAL);
#endif
}

#ifdef _WIN32
static HANDLE g_ev;
static DWORD WINAPI worker(LPVOID p) {
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        WaitForSingleObject(g_ev, INFINITE);
        for (;;) {
            job j;
            lock();
            if (!g_qn) {
                g_st.working = 0;
                unlock();
                break;
            }
            j = g_q[0];
            memmove(g_q, g_q + 1, sizeof(job) * (size_t)--g_qn);
            unlock();
            switch (j.kind) {
            case J_SCAN: break;
            case J_BACKUP: do_backup(j.card); break;
            case J_RESTORE: do_restore(j.card, j.arg); break;
            case J_DELETE: do_delete(j.card, j.arg); break;
            case J_CANCEL: do_cancel(j.card); break;
            case J_FOLDER: do_folder(); break;
            }
            if (j.kind != J_FOLDER) do_scan();   /* every change shows */
        }
    }
    return 0;
}
#endif

static void enqueue(int kind, int card, const char *arg) {
    if (kind != J_SCAN && kind != J_FOLDER && (card < 0 || card >= VMUC_MAX)) return;
#ifdef _WIN32
    lock();
    if (!g_ev) {
        g_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
        HANDLE t = g_ev ? CreateThread(NULL, 0, worker, NULL, 0, NULL) : NULL;
        if (t) CloseHandle(t);
    }
    int dup = 0;
    for (int i = 0; i < g_qn; i++) dup |= g_q[i].kind == kind && kind == J_SCAN;
    if (!dup && g_qn < (int)(sizeof g_q / sizeof g_q[0])) {
        job *j = &g_q[g_qn++];
        j->kind = kind;
        j->card = card;
        snprintf(j->arg, sizeof j->arg, "%s", arg ? arg : "");
        g_st.working = 1;
    }
    unlock();
    SetEvent(g_ev);
#else
    (void)kind; (void)card; (void)arg;
#endif
}

void vmucards_status(vmuc_status *out) {
    lock();
    *out = g_st;
    unlock();
    out->session = vmucards_session_count();
    card_dir(out->dir, sizeof out->dir);
}
void vmucards_scan(void) { enqueue(J_SCAN, 0, NULL); }
void vmucards_backup(int card) { enqueue(J_BACKUP, card, NULL); }
void vmucards_stage_restore(int card, const char *backup) { enqueue(J_RESTORE, card, backup); }
void vmucards_stage_delete(int card, const char *file) { enqueue(J_DELETE, card, file); }
void vmucards_cancel(int card) { enqueue(J_CANCEL, card, NULL); }
void vmucards_open_folder(void) { enqueue(J_FOLDER, 0, NULL); }
