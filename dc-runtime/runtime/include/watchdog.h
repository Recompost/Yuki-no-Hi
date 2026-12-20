/* Watchdog (watchdog.c): notices a game that has stopped for good, so the
 * player sees a message and gets a bug report instead of a frozen picture
 * (D2 build 2's combat lock-up: the main loop called the "syscalls" 0x200 and
 * 0x9 for ever with SR.BL set, and wrote a 595 MB log).
 *
 * Signs, each checked at every vblank (the SPG's vblank keeps coming while
 * the guest spins):
 *   - SR.BL (exceptions and interrupts blocked) set at WD_BL_VBLANKS
 *     vblanks in a row: no interrupt can ever be taken again;
 *   - calls to addresses that are neither code nor a BIOS vector ("unknown
 *     syscall"): WD_SYSCALL_STORM of them within WD_SYSCALL_WINDOW vblanks;
 *   - no render started for WD_NORENDER_S seconds of vblanks (the game draws
 *     every frame, its loading and disc screens too);
 *   - and, at once, from the translated code: an illegal instruction, a jump
 *     to no code, too many calls nothing can run (pvr_stop_game).
 *
 * Then pvr_display.c stops the emulation, writes a bug report, shows
 * "The game stopped responding - a bug report was saved to ..." and waits
 * for the player to close the window (headless: exits with WD_EXIT_CODE once
 * the report is written).
 *
 * On for every game except Illbleed (STILLBLEED is maintenance-only: its
 * behaviour stays as released); ILLBLEED_WATCHDOG=0 turns it off, =1 on for
 * any game.  ILLBLEED_WATCHDOG_RENDER_S sets the render limit.
 * Host-only: reads guest state, never writes it. */
#ifndef WATCHDOG_H
#define WATCHDOG_H

#include <stddef.h>
#include <stdint.h>

#define WD_BL_VBLANKS      300u    /* 5 s */
#define WD_SYSCALL_STORM   64u
#define WD_SYSCALL_WINDOW  120u    /* 2 s */
#define WD_NORENDER_S      30.0
#define WD_EXIT_CODE       3       /* headless: the game stopped responding */

#ifdef __cplusplus
extern "C" {
#endif

int watchdog_enabled(void);
/* hle.c: a call to an unknown syscall target */
void watchdog_unknown_syscall(uint32_t target, uint32_t pr);
/* every vblank: sr the guest's SR now, renders the renders started so far.
 * Returns 1 the first time the game is found dead (why: the reason) */
int watchdog_vblank(uint32_t sr, uint64_t vblank, uint64_t renders, char *why, size_t cap);
/* the reason given (watchdog_vblank or pvr_stop_game), "" while alive */
const char *watchdog_reason(void);
void watchdog_set_reason(const char *why);
/* the longest stretch without a render so far, in vblanks (logged, for the limit) */
uint64_t watchdog_longest_gap(void);
/* tests */
void watchdog_reset(int enabled);

/* pvr_display.c: stop now (from the translated code: an illegal instruction,
 * a bad jump).  Writes the report, shows the message, never returns. */
void pvr_stop_game(void *ctx, const char *why);

#ifdef __cplusplus
}
#endif

#endif
