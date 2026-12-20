/* Scripted and recorded controller input (port A), timed in guest vblanks.
 *
 * ILLBLEED_INPUT_SCRIPT=<file> replaces the host pad with a script until the
 * script ends (then the host pad works again).  ILLBLEED_INPUT_RECORD=<file>
 * writes the pad as it is reported to the game in the same format, so a
 * played route can be replayed.  The clock is the number of vblank-in
 * interrupts so far (the frame number of ILLBLEED_DUMP_FRAMES), not host time.
 *
 * Script format: one item per line; '#' starts a comment.
 *
 *   <time> <buttons> [frames] [x=<f>] [y=<f>] [lt=<n>] [rt=<n>]
 *       Hold <buttons> for <frames> vblanks (default 4) from <time>:
 *         N    vblank base+N (base = 0, or where the last wait finished)
 *         +N   N vblanks after the end of the previous press (or after base)
 *       buttons: names joined with '+', case-insensitive, or '-' for none:
 *         A B X Y C Z D START UP DOWN LEFT RIGHT, and L / R (full trigger);
 *         BACK is the host pad's Back (View): never sent to the game, it
 *         drives the overlay's Back shortcuts (padcombo.h) in headless tests;
 *         RS is the host pad's R3 (right stick clicked in), likewise never
 *         sent as a button: its click is the camera re-centre (freecam.c).
 *       x, y: analog stick -1..1 (y: -1 = up); lt, rt: triggers 0..255.
 *       Presses that overlap are merged (buttons ORed, the later stick wins).
 *       keys=<names>: keyboard keys / mouse buttons held (kbm.h names joined
 *       with '+', e.g. keys=W+LShift or keys=Mouse1), mapped by the key
 *       bindings as the real keyboard is; mouse=<dx>,<dy>: mouse counts per
 *       vblank while held (no capture needed), e.g. mouse=20,0 turns right;
 *       wheel=<n>: mouse wheel notches per vblank while held (positive:
 *       away from the player; the map zoom, mapzoom.h).
 *       rstick=<x>,<y>: the host pad's right stick while held, -1..1 (y: -1
 *       = up, as y=); never the game's (D2's camera and look, d2_game.c).
 *   wait <n>                 base = end of the previous press (or base) + n
 *   wait-mem<8|16|32> <addr> <op> <value> [timeout]
 *       Wait until the guest RAM value compares true (op: == != < <= > >=
 *       or & for "any of these bits set"), then base = that vblank.
 *       After <timeout> vblanks the script stops with an error message.
 *       Options press=<buttons> every=<n> [frames=<f>]: while waiting, press
 *       <buttons> for f vblanks (default 4) every n vblanks, starting at once
 *       (e.g. skip cutscenes until a state variable says "in game").
 *       x=<f> y=<f> may come with press= (use press=- for the stick alone):
 *       e.g. walk until a position is reached.
 *   wait-memf <addr> <op> <float> [timeout] [press=... every=... x= y=]
 *       The same for a float32 variable (op: == != < <= > >=), e.g. a
 *       player coordinate.
 *   walk-to <x> <z> [radius] [timeout] [speed=<0..1>] [push]
 *       Steer the analog stick (camera-relative) toward the world point
 *       (x, z) until the player is within radius (default 3), then base =
 *       that vblank.  Stops the script after <timeout> vblanks, or with
 *       push just goes on (to walk into something and face it).
 *   walk-to @<addr> [radius] [timeout] [speed=<0..1>] [push]
 *       The same toward a moving target: the x and z floats at guest
 *       address addr and addr + 8, read every vblank (an enemy object's
 *       position: walk up to it to attack it).
 *   poke<8|16|32|f> <addr> <value>
 *                            write a guest RAM value (a test's stand-in for
 *                            game events that are hard to reach by input,
 *                            e.g. damage for the invincibility check)
 *   log <text>               print "[input] vblank N: <text>" when reached
 *   bugreport                make a bug report as F12 does (bugreport.h;
 *                            the folder: ILLBLEED_BUGREPORT_DIR in tests)
 *   tray-open                open the GD-ROM tray (the drive reports "open")
 *   disc <n>                 close the tray with disc n of the set in the
 *                            drive (hle_disc_change; open it first with
 *                            tray-open and a wait, as a player would)
 *   exit [code]              exit the process when reached
 *   include <file>           the items of another script (path relative to
 *                            this one), e.g. a boot route (ins_load only;
 *                            error line numbers count the expanded text)
 *   dump-ram <file>          write the 16 MiB main RAM (0x0C000000..) to <file>
 *                            (for finding game-state variables for wait-mem)
 *   hash <label>             print per-area hashes of the guest state labelled
 *                            <label> (runtime/src/statehash.c; regression tests)
 *   savestate <file>         save a state at the next safe point (savestate.c)
 *   loadstate <file>         load a state at the next safe point; the script
 *                            goes on with its next item, its clock (base)
 *                            restarted at the loaded vblank.  The file
 *                            `quick` is the F5/F9 quick slot (a save
 *                            rotates its backups); `loadstate quick-backup`
 *                            is Shift+F9 (the next older backup)
 *
 * Items run in order: a press is issued when its time comes, a wait holds
 * up every later item. */
#ifndef INPUT_SCRIPT_H
#define INPUT_SCRIPT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define INS_DEFAULT_FRAMES 4

/* Dreamcast button bits (pressed = 1 here; GETCOND reports them inverted) */
#define INS_C     (1u << 0)
#define INS_B     (1u << 1)
#define INS_A     (1u << 2)
#define INS_START (1u << 3)
#define INS_UP    (1u << 4)
#define INS_DOWN  (1u << 5)
#define INS_LEFT  (1u << 6)
#define INS_RIGHT (1u << 7)
#define INS_Z     (1u << 8)
#define INS_Y     (1u << 9)
#define INS_X     (1u << 10)
#define INS_D     (1u << 11)
#define INS_BACK  (1u << 16)   /* host pad's Back: not a Dreamcast button (dropped before the game) */
#define INS_RS    (1u << 17)   /* host pad's R3 (right stick clicked): the camera re-centre, never the game's */
#define INS_LB    (1u << 18)   /* host pad's LB / RB for its shortcuts (Back + RB / LB, the quick save chord); */
#define INS_RB    (1u << 19)   /* the game's L / R are the script's L / R (triggers) */
#define INS_HOST  (INS_BACK | INS_RS | INS_LB | INS_RB)

typedef struct {
    uint32_t buttons;            /* INS_* bits, 1 = pressed */
    uint8_t lt, rt;              /* 0..255 */
    uint8_t x, y;                /* 0x80 = centre */
} ins_pad;

enum { INS_PRESS, INS_WAIT, INS_WAIT_MEM, INS_LOG, INS_EXIT, INS_DUMP_RAM, INS_HASH, INS_SAVESTATE,
       INS_LOADSTATE, INS_WALK_TO, INS_POKE, INS_BUGREPORT, INS_DISC };

/* walk-to reads the player position and the camera (Illbleed addresses,
 * findings skill illbleed.md) */
#define INS_PLAYER_X 0x8C168208u   /* x, y, z floats */
#define INS_CAM_EYE  0x8C1A5140u   /* eye xyz, target xyz */

typedef struct {
    int kind;
    int line;                    /* source line, for messages */
    int relative;                /* press: time is +N */
    uint64_t time;               /* press: N; wait: n */
    uint32_t frames;
    ins_pad pad;
    int has_x, has_y;
    uint32_t addr, value;        /* wait-mem */
    int size;                    /* 1, 2, 4 */
    int isfloat;                 /* wait-memf: addr/value are float32 */
    char op[3];
    uint64_t timeout;            /* 0 = none */
    uint64_t every;              /* wait-mem: press pad every n vblanks while waiting (0 = no) */
    char *text;                  /* log */
    int code;                    /* exit */
    float tx, tz, radius, speed; /* walk-to */
    uint32_t follow;             /* walk-to @addr: the target is the x, z floats at addr, addr + 8 */
    uint8_t keys[6];             /* press: keys= (virtual key codes, kbm.h) */
    int nkeys;
    float mx, my;                /* press: mouse= counts per vblank */
    float wheel;                 /* press: wheel= notches per vblank */
    float rsx, rsy;              /* press: rstick= (the host right stick) */
    int has_rs;
} ins_item;

typedef struct {
    uint64_t end;                /* exclusive vblank */
    ins_pad pad;
    int has_x, has_y;
} ins_active;

/* reads a guest value (size 1/2/4 bytes) at addr; 0 if unreadable */
typedef uint32_t (*ins_read_fn)(void *user, uint32_t addr, int size);

typedef struct {
    ins_item *items;
    size_t n, cap;
    /* run state */
    size_t next;
    uint64_t base, last_end;
    int started;
    uint64_t wait_since, wait_next_press;
    ins_active act[16];
    int nact;
    int done, failed, exit_requested, exit_code;
    void (*dump_ram)(void *user, const char *path);   /* dump-ram handler (NULL: ignored) */
    void *dump_user;
    void (*hash)(void *user, const char *label, uint64_t v);   /* hash handler (NULL: ignored) */
    /* savestate/loadstate handler (NULL: ignored); a loadstate ends the step */
    void (*state)(void *user, int load, const char *path, uint64_t v);
    /* poke handler (NULL: ignored): write size bytes of value at addr */
    void (*poke)(void *user, uint32_t addr, int size, uint32_t value);
    /* bugreport handler (NULL: ignored): F12's bug report (bugreport.h) */
    void (*report)(void *user);
    /* disc handler (NULL: ignored): n = 0 opens the GD-ROM tray, n > 0
     * closes it with disc n of the set in the drive (hle_disc_change) */
    void (*disc)(void *user, int n);
    FILE *log;                /* messages (stderr by default; NULL = quiet) */
    /* keys= / mouse= of the presses held now (not in save states: tests only) */
    struct { uint64_t end; uint8_t keys[6]; int nkeys; float mx, my, wheel, rx, ry; } kact[8];
    int nkact;
    uint8_t kb_keys[16];       /* ins_step's output: the virtual keys down at this vblank */
    int kb_nkeys;
    float kb_mx, kb_my;        /* mouse counts per vblank */
    float kb_wheel;            /* mouse wheel notches per vblank */
    float kb_rx, kb_ry;        /* the host right stick (rstick=), -1..1 */
} ins_script;

void ins_pad_idle(ins_pad *p);
/* parse a whole script; 0 on success, else -1 with a message in err */
int ins_parse(ins_script *s, const char *text, char *err, size_t errcap);
int ins_load(ins_script *s, const char *path, char *err, size_t errcap);
void ins_free(ins_script *s);
/* The pad at vblank v (non-decreasing between calls).  Returns 1 while the
 * script drives the pad (*out set), 0 once it has ended.  After an `exit`
 * item, s->exit_requested is set (the caller exits). */
int ins_step(ins_script *s, uint64_t v, ins_read_fn rd, void *user, ins_pad *out);

/* Recorder: feed the pad seen at every poll; writes a line whenever the
 * state changes away from a non-idle one. */
typedef struct {
    FILE *f;
    int have;
    uint64_t start, last;
    ins_pad cur;
} ins_recorder;
void ins_rec_open(ins_recorder *r, FILE *f);
void ins_rec_feed(ins_recorder *r, uint64_t v, const ins_pad *p);
void ins_rec_close(ins_recorder *r, uint64_t v);   /* flushes the open state */
/* one script line for a pad held from `start` for `frames` (no newline) */
void ins_format(char *out, size_t cap, uint64_t start, uint64_t frames, const ins_pad *p);

#endif
