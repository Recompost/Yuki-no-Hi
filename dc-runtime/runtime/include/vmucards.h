/* The memory cards (Visual Memory) and Settings > Saves' card management.
 *
 * Cards: illbleed.ini `vmu_cards` / ILLBLEED_VMU_CARDS = 1 (default), 2 or 4
 * (1..4 accepted): card k is in controller port k's socket 1 (A1, B1, C1,
 * D1), each its own image file: saves\vmu_a1.bin beside illbleed.exe (or
 * ILLBLEED_VMU), the others beside it (vmu_b1.bin ...; with ILLBLEED_VMU
 * naming another file, <its name>_b1<its extension> ...).  Ports B-D get a
 * controller that is never pressed, so the card has a socket, as on a
 * Dreamcast.  Illbleed's save screen offers every card it finds (Left / Right
 * pick the port, Up / Down the socket; FUN_8C01CB30 / FUN_8C01CBE8).  The
 * count is read once, at start-up (maple_init): a change applies at the next
 * start.  Changing it never touches a card's file; a new card's file is
 * created blank and formatted on first use, like vmu_a1.bin.  Port A's
 * socket 2 keeps the Jump Pack.
 *
 * Management (Settings > Saves; every disk access on a worker thread, never
 * the game thread):
 *  - the list: per card its files (name, blocks, time; Illbleed's saves
 *    decoded: used slots, character, money, where), its free blocks, its
 *    backups.  A card in use is read from the game's copy in memory.
 *  - Back up: the card as the game sees it to saves\backups\<card>-<yyyymmdd-
 *    hhmmss>.bin.  Refused while the game is writing that card (a block
 *    written in the last 2 s, or during the copy).
 *  - Restore a backup / delete a file: staged in saves\pending and done at
 *    the next start, before the game reads the card.  The game's memory-card
 *    library keeps the card's FAT and directory in RAM while it runs, so a
 *    card changed under a running game would be overwritten with the old
 *    ones at its next save.  At that start the card is first backed up
 *    (<card>-<time>-before-restore.bin / -before-delete.bin), the change
 *    written to a temporary file, checked (vmufs.h), put in place and read
 *    back.  A pending change can be cancelled until then.
 */
#ifndef VMUCARDS_H
#define VMUCARDS_H

#include <stddef.h>
#include <stdint.h>

#include "vmufs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VMUC_MAX      4
#define VMUC_FILES    16
#define VMUC_BACKUPS  10

/* ---- start-up (maple.c) ---- */
int vmucards_session_begin(void);        /* the count for this run (g_hostopt.vmu_cards, 1..4) */
int vmucards_session_count(void);        /* the same afterwards (1 before maple_init) */
const char *vmucards_card_name(int card);   /* "A1", "B1", "C1", "D1" */
void vmucards_card_path(int card, char *out, size_t cap);
/* do what is staged for the card (a restore, deletions) before it is
 * opened; 0 when nothing was staged or it was done, -1 when it failed (the
 * card is then left as it was and the staged change dropped, with a toast) */
int vmucards_apply_pending(int card, const char *path);
/* the same for every card, A1 to D1, plugged in this run or not (Settings >
 * Saves stages changes for any card with a file), with one toast for all
 * (failures first), its text also to out; -1 when any failed */
int vmucards_apply_all_pending(char *out, size_t cap);

/* ---- Settings > Saves (any thread; the work is queued) ---- */
typedef struct {
    vmufs_file f;
    int ib_ok;                             /* Illbleed's save, decoded */
    vmufs_ib_slot ib[VMUFS_IB_SLOTS];
} vmuc_file;

typedef struct {
    int known;                /* scanned at least once */
    int in_use;               /* plugged in this run */
    int mem_only;             /* in use, but on a blank card in memory: its file could not be used, saves not kept */
    int exists;               /* its file is there (or it is in use with its file) */
    int locked;               /* its file is there but cannot be opened (another program holds it): exists is 0 */
    int valid;                /* a sound filesystem */
    char why[96];             /* when not */
    int free_blocks, user_blocks, nfiles;
    vmuc_file files[VMUC_FILES];
    int busy;                 /* the game wrote it in the last 2 s */
    int pending;              /* VMUC_PEND_* staged for the next start */
    char pending_what[160];
    int nbackups;
    char backups[VMUC_BACKUPS][64];   /* file names in saves\backups, newest first */
} vmuc_card;
enum { VMUC_PEND_NONE, VMUC_PEND_RESTORE, VMUC_PEND_DELETE };

typedef struct {
    int session;              /* cards plugged in this run */
    unsigned scans;           /* scans finished so far */
    int working;              /* a job is queued or running */
    vmuc_card card[VMUC_MAX];
    char dir[600];            /* the saves folder */
} vmuc_status;

void vmucards_status(vmuc_status *out);
void vmucards_scan(void);                                   /* refresh the list */
void vmucards_backup(int card);
void vmucards_stage_restore(int card, const char *backup);  /* a name from backups[] */
void vmucards_stage_delete(int card, const char *file);     /* a name from files[] */
void vmucards_cancel(int card);                             /* drop what is staged */
void vmucards_open_folder(void);
/* the newest result of an action, for a toast ("Card A1 backed up ..."):
 * 1 and the text once per result, else 0 */
int vmucards_take_message(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
