/* Heading jump in the game's Items list (option menu_heading_jump, Enhanced).
 *
 * VISITOR STATUS (Start) > ITEM LIST shows three headings, RECOVERY, THE
 * OTHERS and DOCUMENTS, each a grid of three columns.  The game moves the
 * cursor along a row with the D-pad's Left / Right and only changes the
 * heading when the cursor runs off the end of the row.  With the option on,
 * the Dreamcast L / R trigger (LB / RB and LT / RT by default; on the keyboard
 * the keys bound to L and R) pressed in that list goes to the previous / next
 * heading: the press is kept from the game, which ignores L / R in the list
 * anyway, and the game's own Left / Right is pressed for it, one press at a
 * time, until the heading has changed.  So the game moves the cursor itself
 * (its sound, scrolling, description, wrap-around from DOCUMENTS to RECOVERY),
 * and nothing is written to guest memory.  Right lands on the first item of
 * the row, Left on the last, as the game's own moves do.
 *
 * Each press is held until the game has moved the cursor and let go until the
 * game's copy of the pad shows the release (one vblank each: the list runs at
 * 60 frames a second), so a jump over a full row of three takes 6 vblanks.
 * While the game slides one heading off the screen (about 25 vblanks) it
 * ignores the D-pad: a second press waits for the slide (two at most are
 * kept).  Any other button or the stick pushed during a jump ends it.
 *
 * Guest state read (findings skill, illbleed.md "The Items list"): the event
 * lock 0x8C1A41E8 (3 = VISITOR STATUS), the pause screen 0x8C1A41EC (12 = the
 * Items list), the list's struct at 0x8C16E480 and the game's copy of the pad
 * at 0x8C1A4E98.  With the option off nothing is read and the pad data is
 * unchanged.
 *
 * menujump_step is the state machine on a snapshot of that state (unit-tested
 * in runtime/tests/test_menujump.c); menujump_poll reads the snapshot from
 * guest RAM and applies the step to a pad reading (maple_input.c, port A). */
#ifndef MENUJUMP_H
#define MENUJUMP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* guest addresses (Illbleed USA) */
#define MJ_EVENT_LOCK  0x8C1A41E8u   /* u32: 3 while VISITOR STATUS (or the map) is up */
#define MJ_SCREEN      0x8C1A41ECu   /* u32: the pause screen: 4 VISITOR STATUS, 12 Items list, 13 document reader, 30 character */
#define MJ_LIST        0x8C16E480u   /* the Items list's struct (sub_8C02560C sets it up, sub_8C0256AA runs it) */
#define MJ_SLIDE       (MJ_LIST + 0x00u)   /* float: the heading slide (+-435 -> 0); directions ignored while != 0 */
#define MJ_HEADING     (MJ_LIST + 0x0Cu)   /* s8: 0 RECOVERY, 1 THE OTHERS, 2 DOCUMENTS */
#define MJ_STATE       (MJ_LIST + 0x0Fu)   /* u8: 1 the list, 2 the "use / read ...?" question */
#define MJ_COLUMN      (MJ_LIST + 0x10u)   /* s8: 0..2 */
#define MJ_PAGE_ROW    (MJ_LIST + 0x11u)   /* s8: the row on the page, 0..1 */
#define MJ_ROW         (MJ_LIST + 0x14u)   /* s32: the row in the list */
#define MJ_TICK        (MJ_LIST + 0x18u)   /* s32: + 327 every frame the list runs (wraps at 0x7FFF) */
#define MJ_PAD_ON      0x8C1A4EA0u   /* u32: the game's copy of port A's PDS_PERIPHERAL.on (per frame) */
#define MJ_SCREEN_ITEMS 12u

/* Dreamcast buttons, pressed = 1 (input_script.h's INS_* bits) */
#define MJ_DC_LEFT  (1u << 6)
#define MJ_DC_RIGHT (1u << 7)

/* the snapshot of the game that a step needs */
typedef struct {
    int list;         /* the Items list is up, in its list state, and the game ran it lately */
    int sliding;      /* a heading is sliding: the game ignores the D-pad */
    int heading;      /* MJ_HEADING */
    uint32_t cursor;  /* column, page row and row: changes with every cursor move */
    int dir_held;     /* the game's copy of the pad has Left or Right down */
} mj_view;

/* a pad reading as the game will get it (pressed = 1; 0x80 = stick centre) */
typedef struct {
    uint32_t buttons;
    uint8_t lt, rt, x, y;
} mj_pad;

enum { MJ_IDLE, MJ_PRESS, MJ_RELEASE };
#define MJ_TRIG_ON  128   /* a trigger counts as pressed from here ... */
#define MJ_TRIG_OFF 64    /* ... and as let go below this (hysteresis) */
#define MJ_QUEUE_MAX 2    /* jumps kept while one is running or a heading slides */
#define MJ_MAX_PRESSES 4  /* a row has three items: the fourth move would be a fault */
#define MJ_TIMEOUT 8      /* vblanks without the game reacting: give up */

typedef struct {
    int l_down, r_down;   /* the trigger as read (hysteresis) */
    int l_eat, r_eat;     /* a press that started in the list: kept from the game until let go */
    int pending;          /* queued jumps: > 0 next heading, < 0 previous */
    int phase;            /* MJ_IDLE / MJ_PRESS / MJ_RELEASE */
    int dir;              /* +1 Right, -1 Left: the jump running */
    int from_heading;
    uint32_t snap;        /* the cursor when the press went out */
    int presses, wait;
    int done;             /* jumps finished (tests and the log) */
    int gave_up;          /* jumps abandoned (the game did not react, or the player took over) */
    /* menujump_poll's liveness check of the list (MJ_TICK) */
    int tick_known;
    int32_t tick;
    int stale;            /* polls since MJ_TICK last changed */
} menujump;

/* one pad reading: may queue a jump (L / R pressed in the list), withholds a
 * trigger it took, and adds the D-pad press of the jump running.  Returns 1
 * when a jump finished at this reading (the heading changed). */
int menujump_step(menujump *m, const mj_view *v, mj_pad *p);
void menujump_reset(menujump *m);

/* maple_input.c, port A, every condition read after the pad is final (the
 * script or the host pad, the R3 re-centre) and before an open Settings
 * screen idles it.  Does nothing (and reads nothing) unless
 * g_hostopt.menu_heading_jump is on; an open Settings screen
 * (g_hostopt_capture) drops a jump. */
struct sh4_ctx;
void menujump_poll(struct sh4_ctx *c, uint16_t *buttons_active_low, uint8_t *lt, uint8_t *rt, uint8_t x, uint8_t y,
                   uint64_t vblank);
void menujump_state_loaded(void);   /* a state load: the jump belongs to the old timeline */

#ifdef __cplusplus
}
#endif
#endif
