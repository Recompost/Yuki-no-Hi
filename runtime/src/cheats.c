/* Cheats (hostopt.h): RAM writes at the per-frame safe point (entry of the
 * game's per-frame function 0x8C05E650, savestate.c), plus the guest-state
 * reads behind the overlay's stats panel.  Nothing is written while every
 * cheat is off (except to undo what the Horror Monitor cheat did, see
 * below).  Addresses: the findings skill, illbleed.md.
 *
 * Turning an assist off stops its writes; it does not undo what it already
 * wrote.  Values the game owns stay as the assist left them until the game
 * changes them itself: life, adrenaline, pulse and bleeding (ordinary game
 * values from then on), enemies already set to HP 1 by one-hit kills (until
 * they are hit or respawn) and the money (the maximum; in the saved progress
 * struct and so also in the game's own save).  Restoring them is not
 * attempted: the original HP of an armed enemy and the money the player
 * would have had are not known.  The undos are the Horror Monitor's: its
 * raised maximum (static item data, not in the game's own save) goes back to
 * 1, and a monitor the assist gave (count 0 -> 1, the game has not changed
 * the count since) is taken back (cheats_monitor_count).  A monitor the
 * player found (the game's own pick-up, also with the assist on) is kept, and
 * so is one whose origin is not known (a loaded state or memory-card save). */
#include "hostopt.h"
#include "sh4rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STATS       0x8C1A3984u   /* 5 character records of 0x24 bytes (index = character id) */
#define STATS_SIZE  0x24u
/* Each gauge is stored maximum first, then the current value (v0.5.2 had
 * them the other way round, so invincibility and infinite adrenaline never
 * wrote: "current < maximum" read as "maximum < current").  The game's own
 * adders, each value += delta, clamped to [0, maximum]:
 *   sub_8C055BF6  life       current +0x08, maximum +0x04 (damage)
 *   sub_8C055AB8  adrenaline current +0x10, maximum +0x0C (the Horror
 *                 Monitor costs 10 for Eriko each time R opens its view:
 *                 sub_8C057A8A, cost table 0x8C0A9B74 + character * 0x30)
 *   sub_8C055C8E  pulse +0x18 (clamped to a constant, no maximum field)
 *   sub_8C055B58  bleeding +0x14 (cc/min; delta x 2/3 with THE OTHERS item
 *                 0x2B, x the record's +0x1C scale; clamped to [0, 100]).
 *                 While it is above 0 the life drains until treated.
 * The HUD's pulse readout (s16 0x8C1A4346) follows +0x18. */
#define ST_LIFE_MAX 0x04u
#define ST_LIFE     0x08u
#define ST_ADR_MAX  0x0Cu
#define ST_ADR      0x10u
#define ST_BLEED    0x14u
#define ST_PULSE    0x18u
#define STAGE_ID    0x8C1A3968u   /* (world << 16) | (group << 8) | index */
#define CAM_MODE    0x8C1A397Au
#define CHARACTER   0x8C1A397Bu
#define AREA_PTR    0x8C1A40C4u   /* -> stage table entry, name pointer first */
#define IN_SCENE    0x8C0C4CA8u   /* 1 while a gameplay scene is up */
#define CONTROL     0x8C16777Cu   /* NOT player control: the first MIDI handle's status (see cheats_player_free) */
#define EVENT_LOCK  0x8C1A41E8u   /* non-zero: event camera (the game refuses camera changes) */
#define PLAYER_X    0x8C168208u

/* Horror Monitor: item count bytes per inventory category, u32 pointers at
 * 0x8C0A9650 (0 RECOVERY -> 0x8C1A3C88, 1 THE OTHERS -> 0x8C1A3CA0, 2
 * DOCUMENTS -> 0x8C1A3CD8, all inside the saved progress struct).  The
 * monitor is THE OTHERS index 7 (0x8C1A3CA7).  Its maximum is 1: s16 +0x0C of
 * its 0x20-byte definition (u32 pointers per category at 0x8C0B8CD8, static
 * data of 1ST_READ.BIN).  First-person A (sub_8C057A8A) opens the monitor
 * view only when the count is non-zero; the stage start sub_8C07C1C4 zeroes
 * it on entering an attraction, and the re-init after a soft reset or a game
 * over zeroes every inventory count (headless: about 80 vblanks after the
 * scene goes down, before the title's NEW GAME; the memsets are in
 * sub_8C035EF8, called only from the boot task sub_8C06F98C).  Picking an
 * item up (sub_8C054B2C examine, sub_8C05BDB0 take, sub_8C05E002 add,
 * clamped at the maximum) happens only while count < maximum; otherwise the game says "cannot be obtained", leaves
 * the item where it is and never sets its taken flag.  So with the cheat on
 * the maximum is raised to 2 and the count held at 1: the game's own pick-up
 * still runs (scene, taken flag) and the count is put back to 1 next frame. */
#define ITEM_COUNTS   0x8C0A9650u
#define ITEM_DEFS     0x8C0B8CD8u
#define ITEM_DEF_SIZE 0x20u
#define ITEM_DEF_MAX  0x0Cu
#define MONITOR_CAT   1u
#define MONITOR_IDX   7u
#define MONITOR_MAX_CHEAT 2
#define STAGE_TABLE   0x8C1A4130u   /* non-zero while a stage is loaded */

int g_cheats_monitor_known = 1;
int g_cheats_adrenaline_known = 1;   /* +0x0C/+0x10 = "Adrenalin" on VISITOR STATUS */

static uint32_t cheat_rd32(sh4_ctx *c, uint32_t a) { uint32_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
static float cheat_rdf(sh4_ctx *c, uint32_t a) { float v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
static void cheat_wrf(sh4_ctx *c, uint32_t a, float v) { memcpy(c->ram + SH4_RAM_OFF(a), &v, 4); }

/* n bytes at guest address a are all in main RAM and contiguous in c->ram
 * (16 MiB, mirrored): a pointer the game left stale or a mirror's last bytes
 * must not make a multi-byte host access run past the buffer.  Every pointer
 * read from guest memory is checked for its whole access width (review
 * round 2 N8: the checks covered the first byte only). */
static int ram_span(uint32_t a, uint32_t n) {
    return n && SH4_IS_RAM(a) && SH4_IS_RAM(a + n - 1) && SH4_RAM_OFF(a) + n <= 0x1000000u;
}

static uint8_t *monitor_count(sh4_ctx *c) {
    uint32_t inv = cheat_rd32(c, ITEM_COUNTS + 4u * MONITOR_CAT);
    if (!ram_span(inv + MONITOR_IDX, 1)) return NULL;
    return c->ram + SH4_RAM_OFF(inv + MONITOR_IDX);
}

static uint8_t *monitor_max(sh4_ctx *c) {   /* s16, little-endian */
    uint32_t defs = cheat_rd32(c, ITEM_DEFS + 4u * MONITOR_CAT);
    uint32_t a = defs + MONITOR_IDX * ITEM_DEF_SIZE + ITEM_DEF_MAX;
    if (!SH4_IS_RAM(defs) || !ram_span(a, 2)) return NULL;
    return c->ram + SH4_RAM_OFF(a);
}
static int16_t get16(const uint8_t *p) { int16_t v; memcpy(&v, p, 2); return v; }
static void cheat_put16(uint8_t *p, int16_t v) { memcpy(p, &v, 2); }

/* a plausible gauge pair (the records are garbage before a game starts) */
static int sane(float v, float max) { return max > 0.f && max <= 100000.f && v == v && v >= 0.f && v <= max * 4.f; }

void cheats_read(sh4_ctx *c, game_stats *s) {
    memset(s, 0, sizeof *s);
    if (!c || !c->ram) return;
    s->stage_id = cheat_rd32(c, STAGE_ID);
    s->cam_mode = c->ram[SH4_RAM_OFF(CAM_MODE)];
    s->character = c->ram[SH4_RAM_OFF(CHARACTER)];
    s->in_scene = (int)cheat_rd32(c, IN_SCENE);
    s->control = (int)cheat_rd32(c, CONTROL);
    s->px = cheat_rdf(c, PLAYER_X);
    s->py = cheat_rdf(c, PLAYER_X + 4);
    s->pz = cheat_rdf(c, PLAYER_X + 8);
    const uint8_t *mon = cheat_rd32(c, STAGE_TABLE) ? monitor_count(c) : NULL;
    s->monitor = mon ? (*mon != 0) : -1;
    for (int i = 0; i < GAME_NCHARS; i++) {
        uint32_t b = STATS + (uint32_t)i * STATS_SIZE;
        s->ch[i].flags = cheat_rd32(c, b);
        s->ch[i].life = cheat_rdf(c, b + ST_LIFE);
        s->ch[i].life_max = cheat_rdf(c, b + ST_LIFE_MAX);
        s->ch[i].gauge = cheat_rdf(c, b + ST_ADR);
        s->ch[i].gauge_max = cheat_rdf(c, b + ST_ADR_MAX);
        s->ch[i].pulse = cheat_rdf(c, b + ST_PULSE);
        s->ch[i].bleed = cheat_rdf(c, b + ST_BLEED);
    }
}

/* The player walks freely (the host's play options may act): the game's own
 * test.  sub_8C053920 is the player task's per-frame function (r5 = the
 * task, *0x8C1A4224); it calls the handler of the player's current state
 * (stand, walk, run, first-person look, ...: the code that reads the stick)
 * only while the event lock 0x8C1A41E8 is 0.  The lock is 3 while VISITOR
 * STATUS (Start) is up, 15 in event scenes and an attraction's intro and
 * menus, 1-2 around area changes.  When the game stops running the player
 * task altogether (loading, the title, the intro story chapters, where the
 * task pointer is 0) the hook below stops seeing it.  0x8C1A41FC is 2 while
 * the player is in a scripted action with the lock still 0: a door's "Do
 * you want to enter ...?" prompt (player state 29, the stick moves the
 * cursor) and an item pick-up (state 25); sub_8C053920 sets it, and refuses
 * some state changes while it is 2.  So: free = the player task ran within
 * the last two game frames, the lock is 0, 0x8C1A41FC is not 2 and an area
 * is set (the area pointer 0x8C1A40C4, which names the area, e.g. "HB00A").
 *
 * Up to v0.7.21 the last test was 0x8C1A4130 != 0 ("stage table").  That
 * word is not "a stage is loaded": the area loader sub_8C03687E clears it
 * and sets it only from one optional kind of area resource, so some areas
 * never have it.  Attraction 5's HM08A (stage 0x508) is one: there the
 * player walks with it 0, and the right-stick camera, the full-tilt run and
 * the first-person invert all stood down (v0.7.21 play-test).  The stage id
 * 0x8C1A3968 is no substitute: attraction 1's HB00A is stage 0.
 *
 * Up to v0.7.2 this used 0x8C16777C as a "control" word.  It is not one: it
 * is the status of the first MIDI (music) handle, filled each frame from
 * sdMidiGetStat by sub_8C01066C (1 = playing, 4/5 fading/starting, 0 =
 * stopped).  It matched play in the park only because the park's music plays
 * there; attraction 1's mud area has none, and every pause (VISITOR STATUS)
 * restarts or stops the music, so the old rule flipped with each pause. */
#define PLAYER_TASK_FN 0x8C053920u
#define PLAYER_TASK    0x8C1A4224u   /* -> player task; its first word -> player object */
#define PLAYER_ACTION  0x8C1A41FCu   /* 2: a scripted action (door prompt, pick-up) */
#define FREE_FRAMES    2            /* game frames since the player task last ran */
static unsigned g_player_since = 1u << 20;

static void enemy_seen(sh4_ctx *c, uint32_t obj);   /* one-hit kills, below */
static int enemy_log_on(void);
#define ENEMY_TASK_FN 0x8C03A21Cu   /* every enemy's per-frame task (r5 = the enemy object) */
#define ENEMY_HIT_FN  0x8C012088u   /* an enemy's hit and action update (r4 = the enemy object + 0x20) */
static void enemy_hit_entry(sh4_ctx *c, uint32_t obj);
#define DOLL_HIT_FN   0x8C0169A4u   /* the doll's on-hit handler (r4 = the enemy object + 0x20) */
static void doll_hit(sh4_ctx *c, uint32_t obj);

int cheats_hook(sh4_ctx *c, uint32_t addr) {
    if (addr == ENEMY_TASK_FN) {
        if ((g_hostopt.cheat_one_hit_kill || enemy_log_on()) && c && c->ram) enemy_seen(c, c->r[5]);
        return 1;
    }
    if (addr == ENEMY_HIT_FN) {
        if (g_hostopt.cheat_one_hit_kill && c && c->ram) enemy_hit_entry(c, c->r[4] - 0x20u);
        return 1;
    }
    if (addr == DOLL_HIT_FN) {
        if (g_hostopt.cheat_one_hit_kill && c && c->ram) doll_hit(c, c->r[4] - 0x20u);
        return 1;
    }
    if (addr != PLAYER_TASK_FN) return 0;
    if (c && c->ram && c->r[5] && c->r[5] == cheat_rd32(c, PLAYER_TASK)) g_player_since = 0;
    return 1;
}

int cheats_player_free(sh4_ctx *c) {
    if (!c || !c->ram) return 0;
    uint32_t task = cheat_rd32(c, PLAYER_TASK);
    return g_player_since <= FREE_FRAMES && task && SH4_IS_RAM(task) && cheat_rd32(c, EVENT_LOCK) == 0 &&
           cheat_rd32(c, PLAYER_ACTION) != 2 && SH4_IS_RAM(cheat_rd32(c, AREA_PTR));
}

const char *cheats_area_name(sh4_ctx *c) {
    static char name[16];
    name[0] = 0;
    if (!c || !c->ram) return name;
    uint32_t e = cheat_rd32(c, AREA_PTR);
    if (!ram_span(e, 4)) return name;
    uint32_t p = cheat_rd32(c, e);
    if (!ram_span(p, 15)) return name;
    for (int i = 0; i < 15; i++) {
        char ch = (char)c->ram[SH4_RAM_OFF(p + (uint32_t)i)];
        if (ch < 0x20 || ch > 0x7E) break;
        name[i] = ch;
        name[i + 1] = 0;
    }
    return name;
}

/* Full tilt always runs.  The game decides walk or run once per push of the
 * stick (sub_8C053920, the player task's per-frame update): byte +0x8C of the
 * player object counts frames since the stick left neutral (reset to 0 at
 * magnitude 0, +1 per frame, capped at 30); if the magnitude (pad record
 * 0x8C1A4DB8 +8, float, after the game's per-axis dead zone of 20) exceeds 125
 * while the count is still below 10, the byte becomes 100 = "run".  The walk
 * state (player state byte 0x8C168220 == 1) moves on to the run state at the
 * end of a walk cycle when the byte is >= 100.  A push that starts slowly
 * therefore stays a walk until the stick returns to neutral.  With the option
 * on, the latch is set here when the stick is past the game's own threshold
 * during a walk, and the game's walk handler makes the change itself. */
#define PAD0_MAG     (0x8C1A4DB8u + 8u)
#define PLAYER_STATE  0x8C168220u   /* 0 stand, 1 walk, 2 run, 7 first-person look */
#define RUN_LATCH_OFF 0x8Cu
#define RUN_LATCH     100
#define RUN_MAG       125.f         /* the game's threshold (literal at 0x8C053D84) */

static void run_full_tilt(sh4_ctx *c) {
    if (!cheats_player_free(c) || c->ram[SH4_RAM_OFF(PLAYER_STATE)] != 1) return;
    if (!(cheat_rdf(c, PAD0_MAG) > RUN_MAG)) return;
    uint32_t task = cheat_rd32(c, PLAYER_TASK);
    if (!ram_span(task, 4)) return;
    uint32_t obj = cheat_rd32(c, task);
    if (!SH4_IS_RAM(obj) || !ram_span(obj + RUN_LATCH_OFF, 1)) return;
    uint8_t *latch = c->ram + SH4_RAM_OFF(obj + RUN_LATCH_OFF);
    if (*latch < RUN_LATCH) *latch = RUN_LATCH;
}

/* One-hit kills, bosses only (findings skill "The ENEMY bar"): the HUD's
 * ENEMY bar shows int 0x8C1A41A0 against the maximum at 0x8C1A41A4 (-1 = no
 * boss).  That int is a per-frame copy of the boss object's s16 HP: the
 * object is at the pointer in 0x8C1A48D8, HP at +0x30, maximum at +0x32
 * (Queen Worm: 641).  When the object's HP drops between two safe points (a
 * hit landed) it is set to 0, once, so the game's own death test runs.
 * Never held at 0.  Nothing happens, and the baseline is forgotten, while
 * there is no boss (maximum -1; the pointer can also show an infinite regular
 * enemy, maximum and HP -1), the pointer is not RAM, the object is not alive
 * (+0x1A != 1 or no type routine at +0x38), the HP is outside 0..maximum,
 * the object's maximum differs from the bar's, the object or the stage changed, or a state was
 * loaded (cheats_state_loaded): the first frame after any of these only
 * records the HP.  A rise (a phase or HP reset) only moves the baseline up.
 * Checked only on bosses (the Queen Worm): the option is "bosses only". */
#define BOSS_HP_MAX 0x8C1A41A4u
#define BOSS_OBJ    0x8C1A48D8u
#define BOSS_STATE   0x1Au   /* byte: 1 alive, 2 dead (or infinite) */
#define BOSS_ROUTINE 0x38u   /* the type routine; 0 after death */
static int32_t g_boss_prev = -1;
static uint32_t g_boss_obj, g_boss_stage;
/* A boss whose death test runs only inside the game's damage path (the true
 * ending's final boss, 2026-12-11: alive at HP 0 with an empty bar) is not
 * killed by the 0 above: still alive at 0 for BOSS_ZERO_FRAMES safe points
 * after this rule set it, it gets HP 1, so the next hit kills it through the
 * game's own code (as regular enemies are armed, below).  Once per zeroing. */
#define BOSS_ZERO_FRAMES 30
static int g_boss_zeroed;   /* safe points since this rule set HP 0 (0: not set) */
static void one_hit_kill(sh4_ctx *c) {
    int32_t max = (int32_t)cheat_rd32(c, BOSS_HP_MAX);
    uint32_t obj = cheat_rd32(c, BOSS_OBJ), stage = cheat_rd32(c, STAGE_ID);
    /* reads +0x30..+0x3B (HP, max, state +0x1A, routine +0x38) */
    if (!(max > 0 && max < 32768) || !ram_span(obj, 0x3C)) { g_boss_prev = -1; return; }
    int16_t hp, omax;
    memcpy(&hp, c->ram + SH4_RAM_OFF(obj + 0x30), 2);
    memcpy(&omax, c->ram + SH4_RAM_OFF(obj + 0x32), 2);
    /* alive: +0x1A == 1 and a type routine at +0x38 (after death +0x38 is 0
     * and +0x1A is 2); HP within 0..max */
    int alive = c->ram[SH4_RAM_OFF(obj + BOSS_STATE)] == 1 && cheat_rd32(c, obj + BOSS_ROUTINE) != 0;
    if (!alive || omax != max || hp < 0 || hp > omax || obj != g_boss_obj || stage != g_boss_stage ||
        g_boss_prev < 0) {
        g_boss_obj = obj;
        g_boss_stage = stage;
        g_boss_prev = alive && omax == max && hp >= 0 && hp <= omax ? hp : -1;
        g_boss_zeroed = 0;
        return;
    }
    if (g_boss_prev > 0 && hp > 0 && hp < g_boss_prev) {
        int16_t z = 0;
        memcpy(c->ram + SH4_RAM_OFF(obj + 0x30), &z, 2);
        fprintf(stderr, "[cheats] one-hit kill: boss HP %d -> %d, set to 0 (max %d)\n", g_boss_prev, hp, max);
        hp = 0;
        g_boss_zeroed = 1;
    } else if (g_boss_zeroed && hp == 0) {
        if (++g_boss_zeroed > BOSS_ZERO_FRAMES) {
            int16_t one = 1;
            memcpy(c->ram + SH4_RAM_OFF(obj + 0x30), &one, 2);
            fprintf(stderr, "[cheats] one-hit kill: boss still alive at HP 0 after %d frames; HP set to 1, the next hit "
                            "kills it (max %d)\n", BOSS_ZERO_FRAMES, max);
            hp = 1;
            g_boss_zeroed = 0;
        }
    } else {
        g_boss_zeroed = 0;
    }
    g_boss_prev = hp;
}

/* Regular enemies (experimental): every enemy, the Queen Worm too, is a task
 * {object, 0x8C03A21C, id} whose per-frame function gets the object in r5
 * (config/hooks.txt).  The object has the boss's layout: s16 HP +0x30, s16
 * max +0x32 (-1 = cannot be hurt: "ENEMY" infinity), byte +0x1A 1 alive / 2
 * dead or infinite.  A regular enemy's death test runs only inside the
 * game's damage path (v0.7.7, attraction 2's id-3 enemies): HP set to 0 after
 * a hit leaves it walking at 0 until the next hit, but a hit that takes it
 * from 1 to 0 kills it at once.  So the entry hook records each object the
 * task runs while the assist is on, and at the safe point an alive object
 * with max > 0 and 1 < HP <= max gets HP 1 ("armed"), once, the first safe
 * point it is seen so; the first hit then kills it through the game's own
 * code.  If the game raises the HP again it is not re-armed, unless back to
 * the maximum (a new enemy in a reused object: so is one seen dead); a hit that
 * leaves it above 1 sets it back to 1.  The boss shown on the ENEMY bar
 * (maximum > 0) is left to one_hit_kill above only when that rule takes it:
 * its own maximum equals the bar's.  A boss of several parts splits the bar
 * (attraction 6's Toy Hunter: 8 rings, bar maximum 180 = the sum of their
 * maxima, the pointer naming one ring of maximum 22); the boss rule ignores
 * that ring, so it is armed here like the other seven (up to v0.7.23 it fell
 * through both rules and took normal damage; cheats_boss_rule_owns).  The
 * table is cleared with the assist off, on a stage change and on a state load; an object not run for
 * 600 safe points is forgotten.
 *
 * Armour (v0.7.15 playtest: the attraction 3 lumberjack and puppets took
 * several hits at HP 1).  0x8C012088, each enemy's hit and action update
 * (r4 = object + 0x20), applies the hit's damage to HP (0x8C011A56; HP clamps
 * at 0) and then calls the type's on-hit handler (the first entry of the
 * method table at [+0x4C]), which decides death, only when bit 3 of +0x24 is
 * clear.  0x8C01246A sets that bit every frame from the animation table at
 * [+0x5C] (per animation: never, always, or per frame): the armoured frames
 * of an attack.  A hit there takes HP 1 -> 0 and nothing else: the enemy goes
 * on at HP 0 until a hit lands outside its armour, and the game does the same
 * with the assist off (a last hit inside the armour).  So at 0x8C012088's
 * entry an object the assist armed, alive at HP 1, has bit 3 cleared (the game
 * sets it again from the animation the next frame, before this call): the
 * first hit that does damage runs the handler and kills. */
#define ENEMY_SLOTS 64
#define ENEMY_IDLE  600
static struct { uint32_t obj; int16_t prev, max; uint16_t idle; uint8_t seen, armed; } g_en[ENEMY_SLOTS];
static uint32_t g_en_stage;
#define ENEMY_SPAN 0x80u   /* the object bytes read (enemy_log reads all 0x80) */

static void enemy_seen(sh4_ctx *c, uint32_t obj) {
    (void)c;
    if (!ram_span(obj, ENEMY_SPAN)) return;
    int free_slot = -1;
    for (int i = 0; i < ENEMY_SLOTS; i++) {
        if (g_en[i].obj == obj) { g_en[i].seen = 1; return; }
        if (!g_en[i].obj && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return;
    g_en[free_slot].obj = obj;
    g_en[free_slot].prev = -1;
    g_en[free_slot].max = 0;
    g_en[free_slot].idle = 0;
    g_en[free_slot].seen = 1;
    g_en[free_slot].armed = 0;
}

/* +0x24 flags at 0x8C012088's entry for a tracked enemy: bit 3 (armour)
 * cleared when the assist armed it and it is alive at HP 1 (unit-tested in
 * test_settings) */
uint32_t cheats_enemy_hit_flags(uint32_t flags, int armed, int alive, int hp) {
    return armed && alive && hp == 1 ? flags & ~8u : flags;
}

/* a tracked object the assist armed, in the life it was armed in (the object
 * reused since the last safe point by another enemy, with another maximum,
 * or a naturally 1-HP enemy, which the assist never arms, is not); *hp = its
 * HP.  The caller checked ram_span(obj, ENEMY_SPAN). */
static int enemy_armed(sh4_ctx *c, uint32_t obj, int16_t *hp) {
    for (int i = 0; i < ENEMY_SLOTS; i++) {
        if (g_en[i].obj != obj) continue;
        int16_t max;
        memcpy(hp, c->ram + SH4_RAM_OFF(obj + 0x30), 2);
        memcpy(&max, c->ram + SH4_RAM_OFF(obj + 0x32), 2);
        return g_en[i].armed && max == g_en[i].max && max > 1;
    }
    return 0;
}

static void enemy_hit_entry(sh4_ctx *c, uint32_t obj) {
    if (!ram_span(obj, ENEMY_SPAN)) return;
    int16_t hp;
    int armed = enemy_armed(c, obj, &hp);
    if (!armed) return;
    uint8_t *f = c->ram + SH4_RAM_OFF(obj + 0x24);
    *f = (uint8_t)cheats_enemy_hit_flags(*f, armed, c->ram[SH4_RAM_OFF(obj + BOSS_STATE)] == 1, hp);
}

/* The doll (attraction 4, HK; v0.7.19 play-test: three hits with the assist
 * on).  Its on-hit handler 0x8C0169A4 (the first entry of its method table
 * 0x8C0A2B20; r4 = object + 0x20) is called by 0x8C012088 after a hit did
 * damage outside the armour.  While byte +0xA1 is 0 (not woken yet: hits in
 * its armoured frames do damage without calling the handler) it only wakes it up (+0x77 = 4, then the action routine sets +0xA1
 * = 1 and +0x77 = 5), whatever the HP; with +0xA1 set, HP 0 is its death (+0x77
 * = 9 or 7, +0x1A = 2 about 260 vblanks later).  So an armed doll's first hit
 * took HP 1 -> 0 and only woke it, and it lived at HP 0 until a later hit
 * outside its armour.  At this handler's entry the hit's damage is already
 * applied: an armed doll alive at HP 0 with +0xA1 still 0 gets +0xA1 = 1,
 * and the handler kills it.  Only this handler: other types use +0xA1
 * differently (0x8C017AE0 ignores hits while it is set). */
#define DOLL_AWAKE  0xA1u

/* should the doll's handler see it awake?  (unit-tested in test_settings) */
int cheats_doll_wake(int armed, int alive, int hp, int awake) {
    return armed && alive && hp == 0 && !awake;
}

static void doll_hit(sh4_ctx *c, uint32_t obj) {
    if (!ram_span(obj, DOLL_AWAKE + 1)) return;
    int16_t hp;
    int armed = enemy_armed(c, obj, &hp);
    if (!armed) return;
    uint8_t *awake = c->ram + SH4_RAM_OFF(obj + DOLL_AWAKE);
    if (!cheats_doll_wake(armed, c->ram[SH4_RAM_OFF(obj + BOSS_STATE)] == 1, hp, *awake)) return;
    *awake = 1;
    fprintf(stderr, "[cheats] one-hit kills: enemy %08X hit before it woke (doll): +0xA1 set, the hit kills\n", obj);
}

static void enemy_set_hp1(sh4_ctx *c, uint32_t obj, int16_t hp, int16_t max, const char *why) {
    int16_t one = 1;
    memcpy(c->ram + SH4_RAM_OFF(obj + 0x30), &one, 2);
    fprintf(stderr, "[cheats] one-hit kills: enemy %08X HP %d -> 1 (%s, max %d)\n", obj, hp, why, max);
}

int cheats_boss_rule_owns(uint32_t obj, int max, uint32_t bar_obj, int32_t bar_max) {
    return bar_max > 0 && obj == bar_obj && max == bar_max;
}

/* a life to arm: never seen alive (prev < 0), dead before (prev 0: a slot the
 * game reused for a new enemy between safe points), or back at full HP after
 * being armed or hit (a respawn in the same object) */
int cheats_enemy_new_life(int prev, int hp, int max) {
    return prev <= 0 || (hp == max && hp > prev);
}

/* ILLBLEED_ENEMY_LOG=1 (developer): every tracked enemy object's first 0x80
 * bytes on stderr when they change ("[enemylog] v<vblank> <object> <hex>
 * player <state>"), the assist on or off (off: tracking only, no writes) */
static int enemy_log_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("ILLBLEED_ENEMY_LOG"); on = e && *e && strcmp(e, "0"); }
    return on;
}
static void enemy_log(sh4_ctx *c, int i) {
    static uint8_t last[ENEMY_SLOTS][0x80];
    uint32_t obj = g_en[i].obj;
    const uint8_t *p = c->ram + SH4_RAM_OFF(obj);
    if (!memcmp(last[i], p, 0x80)) return;
    char hex[0x80 * 3 + 1];
    for (int k = 0; k < 0x80; k++) snprintf(hex + k * 3, 4, "%02X%s", p[k], (k & 15) == 15 ? "|" : " ");
    fprintf(stderr, "[enemylog] v%llu %08X %s player %u\n", (unsigned long long)holly_raise_count(0, 3), obj, hex, c->ram[SH4_RAM_OFF(PLAYER_STATE)]);
    memcpy(last[i], p, 0x80);
}

static void one_hit_kill_enemies(sh4_ctx *c) {
    uint32_t stage = cheat_rd32(c, STAGE_ID);
    if (stage != g_en_stage) { memset(g_en, 0, sizeof g_en); g_en_stage = stage; return; }
    int32_t bar_max = (int32_t)cheat_rd32(c, BOSS_HP_MAX);
    uint32_t bar_obj = bar_max > 0 ? cheat_rd32(c, BOSS_OBJ) : 0;
    for (int i = 0; i < ENEMY_SLOTS; i++) {
        uint32_t obj = g_en[i].obj;
        if (!obj) continue;
        if (!g_en[i].seen) {
            if (++g_en[i].idle > ENEMY_IDLE) g_en[i].obj = 0;
            continue;
        }
        g_en[i].seen = 0;
        g_en[i].idle = 0;
        if (enemy_log_on()) enemy_log(c, i);
        if (!g_hostopt.cheat_one_hit_kill) continue;
        int16_t hp, max;
        memcpy(&hp, c->ram + SH4_RAM_OFF(obj + 0x30), 2);
        memcpy(&max, c->ram + SH4_RAM_OFF(obj + 0x32), 2);
        int alive = c->ram[SH4_RAM_OFF(obj + BOSS_STATE)] == 1;
        if (!alive || max <= 0 || hp < 0 || hp > max || cheats_boss_rule_owns(obj, max, bar_obj, bar_max)) {
            g_en[i].prev = -1;
            g_en[i].armed = 0;
            continue;
        }
        if (max != g_en[i].max) {   /* another enemy in a reused object: a new life */
            g_en[i].prev = -1;
            g_en[i].max = max;
        }
        int new_life = cheats_enemy_new_life(g_en[i].prev, hp, max);
        if (new_life) g_en[i].armed = 0;   /* not carried over from the object's last life (N8) */
        if (hp > 1 && (new_life || hp < g_en[i].prev)) {
            enemy_set_hp1(c, obj, hp, max, new_life ? "armed" : "hit");
            hp = 1;
            g_en[i].armed = 1;
        }
        g_en[i].prev = hp;
    }
}

/* Max money (findings skill "Money").  The money is the s32 at 0x8C1A3964
 * (+0x18 of the saved progress struct 0x8C1A394C, so also in the game's own
 * save).  Every gain and every payment goes through sub_8C055D08(delta),
 * which clamps the sum to [0, 99,999,999] (0x05F5E0FF, the game's own
 * maximum: eight digits, shown whole in the shop and on VISITOR STATUS);
 * the game tests "money >= price" (signed) before it takes a payment
 * (sub_8C05DBD2 for Bloody Mary's drug store, sub_8C02C152, the event-script
 * conditions of sub_8C07AC08).  So while the assist is on, a stage is loaded
 * and the value is one the game could hold, it is put back to the maximum at
 * the safe point: a purchase lowers it for one frame, a prize adds nothing
 * (clamped), and nothing can wrap or go negative.  Written only when it
 * differs, so a save screen (money unchanged) sees no write.
 * cheats_money_target is unit-tested in test_settings. */
#define MONEY      0x8C1A3964u
#define MONEY_MAX  99999999

int32_t cheats_money_target(int32_t money, int stage_loaded) {
    if (!stage_loaded || money < 0 || money >= MONEY_MAX) return money;
    return MONEY_MAX;
}

static void money_max(sh4_ctx *c) {
    int32_t m = (int32_t)cheat_rd32(c, MONEY);
    int32_t t = cheats_money_target(m, cheat_rd32(c, STAGE_TABLE) != 0);
    if (t != m) memcpy(c->ram + SH4_RAM_OFF(MONEY), &t, 4);
}

/* Turning the assist off takes back a monitor it gave (v0.7.32 owner report:
 * the monitor stayed after the assist was switched off).  *owned = the count
 * of 1 is the assist's: set when the assist writes it 0 -> 1, cleared when
 * the game changes the count itself (0: taken away on entering an attraction,
 * by the soft reset's or game over's re-init, or a new game; 2 with the
 * raised maximum: the game's own pick-up ran, so the player found one).  With
 * the assist off and *owned set, the count goes back to 0 once the player is
 * not in the first-person / monitor view (busy).  Not known after a state or
 * a memory-card save is loaded (*owned 0): the monitor is then kept.
 * Returns the count to store (unit-tested in test_settings). */
int cheats_monitor_count(int on, int stage_loaded, int count, int busy, int *owned) {
    if (on) {
        if (count >= 2 || (count == 0 && !stage_loaded)) *owned = 0;
        if (!stage_loaded || count == 1) return count;
        if (count == 0) *owned = 1;
        return 1;
    }
    if (!*owned) return count;
    if (count != 1) { *owned = 0; return count; }
    if (busy) return count;
    *owned = 0;
    return 0;
}

static int g_monitor_owned;   /* cheats_monitor_count's *owned */

static void monitor_always(sh4_ctx *c, int on) {
    uint8_t *max = monitor_max(c);
    if (!on) {
        /* put the game's maximum back (cheat turned off, or a state saved with it on) */
        if (max && get16(max) == MONITOR_MAX_CHEAT) cheat_put16(max, 1);
    } else if (max && get16(max) == 1) {
        cheat_put16(max, MONITOR_MAX_CHEAT);
    }
    if (!on && !g_monitor_owned) return;   /* off: nothing more read or written */
    uint8_t *n = monitor_count(c);
    if (!n) return;
    /* the first-person look (state 7) is also the monitor view */
    int busy = g_player_since <= FREE_FRAMES && c->ram[SH4_RAM_OFF(PLAYER_STATE)] == 7;
    int v = cheats_monitor_count(on, cheat_rd32(c, STAGE_TABLE) != 0, *n, busy, &g_monitor_owned);
    if (v == *n) return;
    if (!on) fprintf(stderr, "[cheats] Horror Monitor assist off: the monitor it gave is taken back (count 1 -> 0)\n");
    *n = (uint8_t)v;
}

void cheats_safe_point(sh4_ctx *c) {
    const hostopt *o = &g_hostopt;
    if (!c || !c->ram) return;
    if (g_player_since < (1u << 20)) g_player_since++;   /* one game frame more since the player task ran */
    if (o->cheat_money) money_max(c);   /* off: no reads, no writes */
    if (o->run_full_tilt) run_full_tilt(c);
    if (o->cheat_one_hit_kill || enemy_log_on()) {
        if (o->cheat_one_hit_kill) one_hit_kill(c);
        one_hit_kill_enemies(c);
    } else if (g_boss_prev >= 0 || g_en_stage) {
        g_boss_prev = -1;
        memset(g_en, 0, sizeof g_en);
        g_en_stage = 0;
    }
    monitor_always(c, o->cheat_monitor && g_cheats_monitor_known);   /* off: reads only, unless undoing */
    if (!(o->cheat_invincible || o->cheat_pulse || o->cheat_adrenaline || o->cheat_no_bleed)) return;
    for (int i = 0; i < GAME_NCHARS; i++) {
        uint32_t b = STATS + (uint32_t)i * STATS_SIZE;
        if (o->cheat_invincible) {
            float life = cheat_rdf(c, b + ST_LIFE), max = cheat_rdf(c, b + ST_LIFE_MAX);
            if (sane(life, max) && life > 0.f && life < max) cheat_wrf(c, b + ST_LIFE, max);
        }
        if (o->cheat_pulse) {
            float p = cheat_rdf(c, b + ST_PULSE), cap = (float)o->cheat_pulse_cap;
            if (p == p && p > cap && p < 1000.f) cheat_wrf(c, b + ST_PULSE, cap);
        }
        if (o->cheat_adrenaline && g_cheats_adrenaline_known) {
            float v = cheat_rdf(c, b + ST_ADR), max = cheat_rdf(c, b + ST_ADR_MAX);
            if (sane(v, max) && v < max) cheat_wrf(c, b + ST_ADR, max);
        }
        if (o->cheat_no_bleed) {
            float bl = cheat_rdf(c, b + ST_BLEED);
            if (bl == bl && bl > 0.f && bl <= 1000.f) cheat_wrf(c, b + ST_BLEED, 0.f);
        }
    }
}

/* savestate.c, after a state was loaded: forget what was seen before it (the
 * player task's last run belongs to the old timeline); the free camera's
 * bookkeeping goes with it (freecam.c) */
void cheats_state_loaded(void) {
    g_player_since = 1u << 20;
    g_boss_prev = -1;
    g_boss_obj = 0;
    g_boss_stage = 0;
    memset(g_en, 0, sizeof g_en);
    g_en_stage = 0;
    g_monitor_owned = 0;   /* who gave a loaded state's monitor is not known: it is kept */
    freecam_state_loaded();
}
