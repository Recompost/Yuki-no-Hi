/* The left stick as the D-pad in the bonus minigame (option
 * minigame_stick_dpad, Enhanced).
 *
 * After a clear, X + A on Options starts a 1-4 player minigame (the menu
 * 1 PLAYER .. 4 PLAYERS / DATA SAVE / DATA LOAD / EXIT, then the bird that
 * dodges falling drills).  It is main game mode 7: the s16 mode word
 * 0x8C1A4FA8 (sub_8C05E4AC runs {init, frame, exit} of the table entry it
 * names; sub_8C02E10C registers modes 0..7) is 7, and mode 7's program
 * index 0x8C1AF6B4 is 0, the only entry of its table 0x8C0BBF38 ({init
 * 0x8C0960DC, frame 0x8C096342, exit 0x8C09751A}).  Options enters it at
 * 0x8C07051E; an event command at 0x8C03665E / 0x8C036668 also can.  Nothing
 * else uses mode 7 (findings skill illbleed.md, "The bonus minigame").
 *
 * The minigame moves the bird with the digital D-pad only: it reads the
 * Shinobi PDS_PERIPHERAL's `on` word (+8; LEFT 0x40 / RIGHT 0x80, at
 * 0x8C097F86 / 0x8C097FAE) and its `press` word (+0x10: A, B, X, Start)
 * through the per-port pad record 0x8C1A4DB8 + port * 28, never the
 * record's +0x14 / +0x18 words, where the game's pad step (sub_8C05E726)
 * adds the stick as 8-way bits.  So the analog stick (and WASD, which is
 * the stick) does not move the bird.  Its menu (cursor: s16 +0xC of the
 * struct at *(0x8C1B83CC)) and name entry read +0x18, so the stick already
 * works there.
 *
 * With the option on, while mode 7 / program 0 runs, the stick past a dead
 * zone (MG_STICK_DEAD of 127.5, radial) gives 8-way D-pad bits, ORed into
 * the Maple condition's buttons; the stick itself is passed on as it is.
 * Per port: only ports with a controller are polled (port A in this
 * runtime).  With the option off, or in any other mode, nothing is read
 * beyond the two words and the condition is unchanged.
 *
 * minigame_stick_bits is the mapping (unit-tested in runtime/tests/
 * test_minigame.c); minigame_dpad_poll applies it (maple_input.c). */
#ifndef MINIGAME_H
#define MINIGAME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MG_MODE_WORD   0x8C1A4FA8u   /* s16: the main game mode */
#define MG_MODE_MINI   7
#define MG_PROGRAM     0x8C1AF6B4u   /* u32: mode 7's program index (0: the minigame) */
#define MG_STICK_DEAD  48            /* radial, of the stick's 127.5 (~38 % tilt) */

#define MG_DC_UP    0x10u
#define MG_DC_DOWN  0x20u
#define MG_DC_LEFT  0x40u
#define MG_DC_RIGHT 0x80u

/* the stick bytes (0x80 centre, y down positive) as Dreamcast D-pad bits
 * (1 = pressed): 0 inside the dead zone, else one of 8 directions (45
 * degree sectors, so a direction within 22.5 degrees of an axis is that
 * axis alone) */
uint32_t minigame_stick_bits(uint8_t jx, uint8_t jy);
/* the minigame runs: mode word 7 and program 0 (ram: 16 MiB main RAM) */
int minigame_running(const uint8_t *ram);

struct sh4_ctx;
/* one port's condition (buttons active low) */
void minigame_dpad_poll(struct sh4_ctx *c, int port, uint16_t *buttons_active_low, uint8_t jx, uint8_t jy,
                        uint64_t vblank);

#ifdef __cplusplus
}
#endif

#endif
