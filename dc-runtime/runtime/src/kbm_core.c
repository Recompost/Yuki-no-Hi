/* Keyboard and mouse bindings, mapping and mouse maths (kbm.h).  No host
 * dependencies: unit-tested by runtime/tests/test_kbm.c. */
#include "kbm.h"
#include "titlereset.h"   /* TITLE_PRESS_START (constants only) */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Dreamcast condition bits (maple_input.c; 1 = pressed here) */
#define DC_B     (1u << 1)
#define DC_A     (1u << 2)
#define DC_START (1u << 3)
#define DC_UP    (1u << 4)
#define DC_DOWN  (1u << 5)
#define DC_LEFT  (1u << 6)
#define DC_RIGHT (1u << 7)
#define DC_Y     (1u << 9)
#define DC_X     (1u << 10)

const char *const kbm_action_keys[KA_COUNT] = {
    "forward", "back", "left", "right", "walk", "action", "cancel", "attack", "context", "map", "start",
    "recentre", "first_person", "dpad_up", "dpad_down", "dpad_left", "dpad_right"};
const char *const kbm_action_labels[KA_COUNT] = {
    "Move forward", "Move back", "Move left", "Move right", "Walk (hold)",
    "Action / examine / confirm (A)", "Cancel / back (B)",
    "Jump / attack (X): jump exploring, attack in a fight",
    "Action or attack: A exploring, X in a fight", "Map (Y)",
    "Pause: Visitor Status (Start)", "Re-centre camera (L)", "First person / Horror Monitor view (R)",
    "D-pad up (menus, camera mode)", "D-pad down (menus, camera mode)", "D-pad left (menus)", "D-pad right (menus)"};

const int kbm_default_bind[KA_COUNT] = KBM_DEFAULTS_INIT;

int kbm_is_mouse_button(int vk) {
    return vk == KBM_VK_LBUTTON || vk == KBM_VK_RBUTTON || vk == KBM_VK_MBUTTON || vk == KBM_VK_XBUTTON1 ||
           vk == KBM_VK_XBUTTON2;
}

int kbm_key_reserved(int vk) {
    return vk == 0x70 /* F1 */ || vk == 0x74 /* F5 */ || vk == 0x78 /* F9 */ || vk == 0x7B /* F12 */;
}

static const struct { int vk; const char *name; } k_names[] = {
    {0x01, "Mouse1"}, {0x02, "Mouse2"}, {0x04, "Mouse3"}, {0x05, "Mouse4"}, {0x06, "Mouse5"},
    {0x08, "Backspace"}, {0x09, "Tab"}, {0x0D, "Enter"}, {0x13, "Pause"}, {0x14, "CapsLock"},
    {0x1B, "Esc"}, {0x20, "Space"}, {0x21, "PageUp"}, {0x22, "PageDown"}, {0x23, "End"}, {0x24, "Home"},
    {0x25, "Left"}, {0x26, "Up"}, {0x27, "Right"}, {0x28, "Down"}, {0x2D, "Insert"}, {0x2E, "Delete"},
    {0x60, "Num0"}, {0x61, "Num1"}, {0x62, "Num2"}, {0x63, "Num3"}, {0x64, "Num4"}, {0x65, "Num5"},
    {0x66, "Num6"}, {0x67, "Num7"}, {0x68, "Num8"}, {0x69, "Num9"}, {0x6A, "NumMultiply"}, {0x6B, "NumPlus"},
    {0x6D, "NumMinus"}, {0x6E, "NumDecimal"}, {0x6F, "NumDivide"},
    {0xA0, "LShift"}, {0xA1, "RShift"}, {0xA2, "LCtrl"}, {0xA3, "RCtrl"}, {0xA4, "LAlt"}, {0xA5, "RAlt"},
    {0xBA, "Semicolon"}, {0xBB, "Equals"}, {0xBC, "Comma"}, {0xBD, "Minus"}, {0xBE, "Period"}, {0xBF, "Slash"},
    {0xC0, "Grave"}, {0xDB, "LBracket"}, {0xDC, "Backslash"}, {0xDD, "RBracket"}, {0xDE, "Quote"},
    /* aliases (parse only: after the canonical names) */
    {0x0D, "Return"}, {0x1B, "Escape"}, {0xA0, "Shift"}, {0xA2, "Ctrl"}, {0xA4, "Alt"},
    {0x01, "LMB"}, {0x02, "RMB"}, {0x04, "MMB"},
};
#define NNAMES ((int)(sizeof k_names / sizeof k_names[0]))

static int kbm_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

const char *kbm_key_name(int vk, char *buf, size_t cap) {
    if (!cap) return buf;
    if (vk <= 0) { snprintf(buf, cap, "none"); return buf; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(buf, cap, "%c", vk); return buf; }
    if (vk >= 0x70 && vk <= 0x87) { snprintf(buf, cap, "F%d", vk - 0x70 + 1); return buf; }
    for (int i = 0; i < NNAMES; i++)
        if (k_names[i].vk == vk) { snprintf(buf, cap, "%s", k_names[i].name); return buf; }
    snprintf(buf, cap, "VK_%02X", vk & 0xFF);
    return buf;
}

int kbm_key_parse(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    char t[32];
    if (n >= sizeof t) return -1;
    memcpy(t, s, n);
    t[n] = 0;
    if (!n || kbm_ieq(t, "none")) return 0;
    if (n == 1 && isalnum((unsigned char)t[0])) return toupper((unsigned char)t[0]);
    if ((t[0] == 'F' || t[0] == 'f') && isdigit((unsigned char)t[1])) {
        char *end;
        long f = strtol(t + 1, &end, 10);
        if (!*end && f >= 1 && f <= 24) return 0x70 + (int)f - 1;
    }
    for (int i = 0; i < NNAMES; i++)
        if (kbm_ieq(t, k_names[i].name)) return k_names[i].vk;
    if (!strncmp(t, "VK_", 3) || !strncmp(t, "vk_", 3)) {
        char *end;
        long v = strtol(t + 3, &end, 16);
        if (!*end && v > 0 && v < 0xFF) return (int)v;
    }
    return -1;
}

int kbm_bind_get(int packed, int slot) {
    if (slot < 0 || slot >= KBM_SLOTS) return 0;
    return (packed >> (8 * slot)) & 0xFF;
}

int kbm_bind_set(int packed, int slot, int vk) {
    if (slot < 0 || slot >= KBM_SLOTS) return packed;
    packed &= ~(0xFF << (8 * slot));
    return packed | (vk & 0xFF) << (8 * slot);
}

int kbm_bind_has(int packed, int vk) {
    if (vk <= 0) return 0;
    for (int s = 0; s < KBM_SLOTS; s++)
        if (kbm_bind_get(packed, s) == vk) return 1;
    return 0;
}

int kbm_bind_remove(int packed, int vk) {
    int out = 0, k = 0;
    for (int s = 0; s < KBM_SLOTS; s++) {
        int v = kbm_bind_get(packed, s);
        if (v && v != vk) out = kbm_bind_set(out, k++, v);
    }
    return out;
}

int kbm_bind_parse(const char *text, int *packed) {
    int out = 0, k = 0;
    const char *p = text;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t n = c ? (size_t)(c - p) : strlen(p);
        char t[32];
        if (n >= sizeof t) return 0;
        memcpy(t, p, n);
        t[n] = 0;
        int vk = kbm_key_parse(t);
        if (vk < 0) return 0;
        if (vk > 0 && !kbm_bind_has(out, vk)) {
            if (k >= KBM_SLOTS) return 0;
            out = kbm_bind_set(out, k++, vk);
        }
        p += n;
        if (*p == ',') p++;
    }
    *packed = out;
    return 1;
}

void kbm_bind_format(int packed, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    size_t n = 0;
    for (int s = 0; s < KBM_SLOTS; s++) {
        int vk = kbm_bind_get(packed, s);
        if (!vk) continue;
        char nb[16];
        int w = snprintf(out + n, cap - n, "%s%s", n ? ", " : "", kbm_key_name(vk, nb, sizeof nb));
        if (w < 0 || (size_t)w >= cap - n) break;
        n += (size_t)w;
    }
    if (!n) snprintf(out, cap, "none");
}

static int held(const int bind[KA_COUNT], int a, kbm_down_fn down, void *user) {
    for (int s = 0; s < KBM_SLOTS; s++) {
        int vk = kbm_bind_get(bind[a], s);
        if (vk && down(user, vk)) return 1;
    }
    return 0;
}

int kbm_action_held(const int bind[KA_COUNT], int action, kbm_down_fn down, void *user) {
    return action >= 0 && action < KA_COUNT && held(bind, action, down, user);
}

int kbm_combat_from(uint32_t mode, uint32_t lock) { return mode == 5 && lock == 0; }

uint32_t kbm_title_start(const int bind[KA_COUNT], kbm_down_fn down, void *user, int title) {
    if (title != TITLE_PRESS_START) return 0;
    return held(bind, KA_ACTION, down, user) || held(bind, KA_CONTEXT, down, user) ? DC_START : 0;
}

int kbm_title_apply(const int bind[KA_COUNT], kbm_down_fn down, void *user, int title, int *latch, uint32_t *buttons) {
    int confirm = kbm_title_start(bind, down, user, TITLE_PRESS_START) != 0;   /* a confirm key is down */
    if (!confirm) *latch = 0;
    else if (title == TITLE_PRESS_START) *latch = 1;   /* pressed (or still held) on PRESS START BUTTON */
    if (!*latch) return 0;
    *buttons &= ~DC_A;   /* that press is Start, not A, until it is let go */
    if (title == TITLE_PRESS_START) *buttons |= DC_START;
    return 1;
}

int kbm_context_latch(int *latch, int held_now, int combat_now) {
    if (!held_now) *latch = -1;
    else if (*latch < 0) *latch = combat_now ? 1 : 0;   /* chosen at the press, kept while held */
    return *latch > 0;
}

int kbm_capture_mode(int engaged, int foreground, int menu_open, uint32_t event_lock) {
    if (!engaged || !foreground || menu_open) return KBM_CAP_OFF;   /* our own menus need the cursor */
    return event_lock == KBM_LOCK_PAUSE ? KBM_CAP_HOLD : KBM_CAP_LOOK;   /* the map / VISITOR STATUS: pad screens */
}

int kbm_auto_engage(int fullscreen, int foreground, int menu_open, uint32_t event_lock, int input) {
    if (!input || !fullscreen || !foreground || menu_open) return 0;
    return event_lock != KBM_LOCK_PAUSE;   /* the map / VISITOR STATUS: not from there */
}

int kbm_key_is_game_input(const int bind[KA_COUNT], int vk, int win_held) {
    vk &= 0xFF;
    if (!vk || win_held || kbm_is_mouse_button(vk) || kbm_key_reserved(vk)) return 0;
    if (vk == 0x12 || vk == 0xA4 || vk == 0xA5 || vk == 0x5B || vk == 0x5C) return 0;   /* Alt, LAlt, RAlt, LWin, RWin */
    for (int a = 0; a < KA_COUNT; a++)
        if (kbm_bind_has(bind[a], vk)) return 1;
    return 0;
}

int kbm_pointer_moved(kbm_ptr *p, long x, long y) {
    int moved = p->have && (x != p->x || y != p->y);
    p->have = 1;
    p->x = x;
    p->y = y;
    return moved;
}

int kbm_key_gate(uint8_t suppress[256], int vk, int down, int refocus) {
    vk &= 0xFF;
    if (refocus && down) suppress[vk] = 1;
    if (suppress[vk]) {
        if (!down) suppress[vk] = 0;   /* released: its binding again from the next poll */
        return 0;
    }
    return down;
}

uint32_t kbm_pause_mouse_step(kbm_pause_mouse *m, int pause, kbm_down_fn down, void *user) {
    static const int mb[5] = {KBM_VK_LBUTTON, KBM_VK_RBUTTON, KBM_VK_MBUTTON, KBM_VK_XBUTTON1, KBM_VK_XBUTTON2};
    for (int i = 0; i < 5; i++) {
        int d = down(user, mb[i]);
        if (!d) m->supp[mb[i]] = 0;          /* released: its binding again */
        else if (pause) m->supp[mb[i]] = 1;  /* down on a pause screen: not its binding until released */
    }
    int r = down(user, KBM_VK_RBUTTON);
    if (!r || !pause) m->back = 0;           /* never carried out of the pause screen */
    else if (!m->rprev) m->back = 1;         /* pressed here, not held as the screen opened */
    m->rprev = r;
    return m->back ? DC_B : 0;
}

int kbm_pause_down(void *wrap, int vk) {
    const kbm_pause_wrap *w = (const kbm_pause_wrap *)wrap;
    if (kbm_is_mouse_button(vk) && w->m->supp[vk & 7]) return 0;
    return w->down(w->user, vk);
}

int kbm_migrate_context(int kb[KA_COUNT], int had_context_line) {
    if (had_context_line) return 0;
    int changed = 0;
    if (kb[KA_ATTACK] == KBM_OLD_ATTACK_DEFAULT) {   /* the old default: Mouse1 becomes context */
        kb[KA_ATTACK] = kbm_bind_remove(kb[KA_ATTACK], KBM_VK_LBUTTON);
        changed = 1;
    }
    /* the context binding's defaults give way to the player's own bindings
     * (e.g. key_attack = Mouse1, J: Mouse1 stays attack only) */
    for (int s = KBM_SLOTS - 1; s >= 0; s--) {
        int vk = kbm_bind_get(kb[KA_CONTEXT], s);
        for (int a = 0; vk && a < KA_COUNT; a++)
            if (a != KA_CONTEXT && kbm_bind_has(kb[a], vk)) {
                kb[KA_CONTEXT] = kbm_bind_remove(kb[KA_CONTEXT], vk);
                changed = 1;
                break;
            }
    }
    return changed;
}

/* vk bound to an action other than skip1 / skip2 (-1: none skipped) */
static int bound_elsewhere(const int kb[KA_COUNT], int vk, int skip1, int skip2) {
    for (int a = 0; a < KA_COUNT; a++)
        if (a != skip1 && a != skip2 && kbm_bind_has(kb[a], vk)) return 1;
    return 0;
}

/* the rule is in kbm.h: never lose a working key, never bind one twice */
int kbm_migrate_space(int kb[KA_COUNT]) {
    const int space = 0x20;
    int act_old = kb[KA_ACTION] == KBM_V0731_ACTION_DEFAULT;
    int atk_old = kb[KA_ATTACK] == KBM_V0731_ATTACK_DEFAULT;
    if (act_old && atk_old) {
        /* both untouched: Space moves to attack and F is left unbound,
         * unless Space is also some other action's (then the player's
         * layout is left as it is) */
        if (bound_elsewhere(kb, space, KA_ACTION, KA_ATTACK)) return 0;
        kb[KA_ACTION] = kbm_default_bind[KA_ACTION];   /* E, Enter */
        kb[KA_ATTACK] = kbm_default_bind[KA_ATTACK];   /* Space */
        return KBM_MIGRATED_SWAP;
    }
    if (atk_old && !bound_elsewhere(kb, space, -1, -1)) {
        /* the player's own action, attack still F: Space is added (F kept) */
        kb[KA_ATTACK] = KBM_PACK2(space, 'F');
        return KBM_MIGRATED_ADDED;
    }
    return 0;   /* old action with the player's own attack, or anything else: unchanged */
}

void kbm_map(const int bind[KA_COUNT], kbm_down_fn down, void *user, int combat, kbm_pad *out) {
    memset(out, 0, sizeof *out);
    static const struct { int a; uint32_t bit; } k_btn[] = {
        {KA_ACTION, DC_A}, {KA_CANCEL, DC_B}, {KA_ATTACK, DC_X}, {KA_MAP, DC_Y}, {KA_START, DC_START},
        {KA_DUP, DC_UP}, {KA_DDOWN, DC_DOWN}, {KA_DLEFT, DC_LEFT}, {KA_DRIGHT, DC_RIGHT}};
    for (size_t i = 0; i < sizeof k_btn / sizeof k_btn[0]; i++)
        if (held(bind, k_btn[i].a, down, user)) out->buttons |= k_btn[i].bit;
    if (held(bind, KA_CONTEXT, down, user)) out->buttons |= combat ? DC_X : DC_A;
    if (held(bind, KA_RECENTRE, down, user)) out->lt = 255;
    if (held(bind, KA_FIRST, down, user)) out->rt = 255;
    float x = 0.f, y = 0.f;
    if (held(bind, KA_LEFT, down, user)) x -= 1.f;
    if (held(bind, KA_RIGHT, down, user)) x += 1.f;
    if (held(bind, KA_FORWARD, down, user)) y -= 1.f;
    if (held(bind, KA_BACK, down, user)) y += 1.f;
    if (x != 0.f || y != 0.f) {
        float len = sqrtf(x * x + y * y);   /* a diagonal as long as a straight push */
        float tilt = held(bind, KA_WALK, down, user) ? KBM_WALK_TILT : 1.f;
        out->sx = x / len * tilt;
        out->sy = y / len * tilt;
        out->stick = 1;
    }
    out->any = out->buttons || out->lt || out->rt || out->stick;
}

/* ---- a game's own key layout (kbm.h) ---- */
static int plain_out(int action) {
    static const uint8_t k[KA_COUNT] = {
        [KA_FORWARD] = KO_SUP, [KA_BACK] = KO_SDOWN, [KA_LEFT] = KO_SLEFT, [KA_RIGHT] = KO_SRIGHT, [KA_WALK] = KO_NONE,
        [KA_ACTION] = KO_A, [KA_CANCEL] = KO_B, [KA_ATTACK] = KO_X, [KA_CONTEXT] = KO_A, [KA_MAP] = KO_Y,
        [KA_START] = KO_START, [KA_RECENTRE] = KO_LT, [KA_FIRST] = KO_RT, [KA_DUP] = KO_DUP, [KA_DDOWN] = KO_DDOWN,
        [KA_DLEFT] = KO_DLEFT, [KA_DRIGHT] = KO_DRIGHT};
    return k[action];
}

static int layout_out(const kbm_layout *lay, int action, int vk, int *live) {
    *live = 0;
    for (int i = 0; lay && i < lay->nrules; i++) {
        const kbm_rule *r = &lay->rules[i];
        if (r->action != action || (r->vk && r->vk != vk)) continue;
        *live = r->live;
        return r->out;
    }
    return plain_out(action);
}

/* the wheel's part: the KO_* bit of the notch being pressed */
static uint32_t layout_wheel(const kbm_layout *lay, kbm_layout_state *st, int changed, float notches, int ready, uint64_t now) {
    int used = lay && (lay->wheel_up || lay->wheel_down);
    if (changed || !used) {   /* never a notch carried into another layout */
        st->wheel = 0.f;
        st->queue = 0;
        st->wheel_out = KO_NONE;
        if (!used) return 0;
    }
    if (now + KBM_WHEEL_PRESS + KBM_WHEEL_GAP < st->wheel_next) st->wheel_off = st->wheel_next = 0;   /* a state load: the clock went back */
    if (notches * st->wheel < 0.f) st->wheel = 0.f;   /* turned back: the part notch is dropped */
    st->wheel += notches;
    int whole = (int)st->wheel;   /* toward 0 */
    if (whole) {
        st->wheel -= (float)whole;
        if ((whole > 0) != (st->queue > 0)) st->queue = 0;   /* turned back: so are the notches waiting */
        st->queue += whole;
        if (st->queue > KBM_WHEEL_QUEUE) st->queue = KBM_WHEEL_QUEUE;
        if (st->queue < -KBM_WHEEL_QUEUE) st->queue = -KBM_WHEEL_QUEUE;
    }
    if (st->wheel_out && now >= st->wheel_off) st->wheel_out = KO_NONE;
    if (!st->wheel_out && st->queue && ready && now >= st->wheel_next) {
        st->wheel_out = st->queue > 0 ? lay->wheel_up : lay->wheel_down;
        st->queue += st->queue > 0 ? -1 : 1;
        st->wheel_off = now + KBM_WHEEL_PRESS;
        st->wheel_next = now + KBM_WHEEL_PRESS + KBM_WHEEL_GAP;
    }
    return 1u << st->wheel_out;
}

int kbm_map_layout(const int bind[KA_COUNT], const kbm_layout *lay, kbm_layout_state *st, kbm_down_fn down, void *user,
                   float notches, int ready, uint64_t now, kbm_pad *out) {
    static const struct { uint8_t ko; uint32_t bit; } k_bits[] = {
        {KO_A, DC_A}, {KO_B, DC_B}, {KO_X, DC_X}, {KO_Y, DC_Y}, {KO_START, DC_START},
        {KO_DUP, DC_UP}, {KO_DDOWN, DC_DOWN}, {KO_DLEFT, DC_LEFT}, {KO_DRIGHT, DC_RIGHT}};
    memset(out, 0, sizeof *out);
    int changed = lay != st->lay;
    st->lay = lay;
    uint32_t on = layout_wheel(lay, st, changed, notches, ready, now);   /* the KO_* given, a bit each */
    for (int a = 0; a < KA_COUNT; a++) {
        for (int s = 0; s < KBM_SLOTS; s++) {
            int vk = kbm_bind_get(bind[a], s), live;
            if (!vk || !down(user, vk)) {
                st->st[a][s] = 0;
                continue;
            }
            int want = layout_out(lay, a, vk, &live);
            if (!st->st[a][s] || (live && changed)) {
                st->st[a][s] = 1;
                st->out[a][s] = (uint8_t)want;
            } else if (st->out[a][s] != want) {
                st->st[a][s] = 2;
            }
            if (st->st[a][s] == 1) on |= 1u << st->out[a][s];
        }
    }
#define ON(o) ((int)(on >> (o) & 1u))
    for (size_t i = 0; i < sizeof k_bits / sizeof k_bits[0]; i++)
        if (ON(k_bits[i].ko)) out->buttons |= k_bits[i].bit;
    if (ON(KO_LT)) out->lt = 255;
    if (ON(KO_RT)) out->rt = 255;
    float x = (float)(ON(KO_SRIGHT) - ON(KO_SLEFT)), y = (float)(ON(KO_SDOWN) - ON(KO_SUP));
#undef ON
    if (x != 0.f || y != 0.f) {
        float len = sqrtf(x * x + y * y);   /* as kbm_map */
        float tilt = held(bind, KA_WALK, down, user) ? KBM_WALK_TILT : 1.f;
        out->sx = x / len * tilt;
        out->sy = y / len * tilt;
        out->stick = 1;
    }
    out->any = out->buttons || out->lt || out->rt || out->stick;
    return changed;
}

int kbm_migrate_defaults(int kb[KA_COUNT], const uint8_t had[KA_COUNT], const int oldd[KA_COUNT], const int newd[KA_COUNT]) {
    for (int a = 0; a < KA_COUNT; a++)
        if (!had[a]) kb[a] = oldd[a];
    int n = 0;
    for (int a = 0; a < KA_COUNT; a++) {
        if (oldd[a] == newd[a]) continue;
        if (kb[a] != oldd[a]) return 0;   /* the player's own */
        n++;
    }
    for (int a = 0; a < KA_COUNT; a++)
        if (oldd[a] != newd[a]) kb[a] = newd[a];
    for (int a = 0; a < KA_COUNT; a++) {
        if (oldd[a] == newd[a]) continue;
        for (int s = KBM_SLOTS - 1; s >= 0; s--) {   /* a key the player gave an action that did not move stays there */
            int vk = kbm_bind_get(kb[a], s);
            for (int b = 0; vk && b < KA_COUNT; b++)
                if (b != a && oldd[b] == newd[b] && kbm_bind_has(kb[b], vk)) {
                    kb[a] = kbm_bind_remove(kb[a], vk);
                    break;
                }
        }
    }
    return n > 0;
}

void kbm_mouse_angles(double dx, double dy, int sens, int invert_y, float *right, float *up) {
    double k = (double)sens * (double)KBM_DEG_PER_COUNT * 3.14159265358979 / 180.0;
    *right = (float)(dx * k);
    *up = (float)((invert_y ? dy : -dy) * k);
}
