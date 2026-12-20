/* The game's title screens and Settings' "Title screen" (titlereset.h). */
#include "titlereset.h"
#include "sh4.h"
#include "sh4rt.h"
#include "gamedesc.h"   /* title_words */

#include <stdio.h>
#include <string.h>

void overlay_message(const char *msg);   /* overlay.cpp: a toast */

int title_screen_from(uint32_t mode, uint32_t phase) {
    if ((mode & 0xFFFFu) != 0) return TITLE_NONE;
    return phase == 3 ? TITLE_PRESS_START : phase == 4 ? TITLE_MENU : TITLE_NONE;
}

/* The modes where the reset was seen to take the game back to the title
 * (findings: play with its pause screens and map, the intro story, the card
 * and OPTIONS screens, the minigame).  Mode 0 is the boot sequence and the
 * title itself, mode 1 the boot movies: there the combination makes the
 * game's main function return, which on the Dreamcast is the way back to
 * the console's own menu, and here ends STILLBLEED.  Never pressed there;
 * nor in a mode never seen (no guess). */
static int mode_resets(uint32_t mode) {
    mode &= 0xFFFFu;
    return mode == 2 || mode == 3 || mode == 4 || mode == 7;
}

int tr_unavailable(const titlereset *t, uint32_t mode) {
    if (t->state != TR_IDLE) return TR_BUSY;
    return mode_resets(mode) ? TR_OK : TR_AT_TITLE;
}

void tr_begin(titlereset *t, uint64_t v) {
    memset(t, 0, sizeof *t);
    t->state = TR_PRESSING;
    t->t0 = v;
}

void tr_cancel(titlereset *t) { memset(t, 0, sizeof *t); }

int tr_pad(const titlereset *t, uint64_t v, uint32_t *buttons) {
    *buttons = 0;
    if (t->state == TR_IDLE) return 0;
    if (t->state == TR_PRESSING && v >= t->t0) {
        uint64_t k = (v - t->t0) % (2 * TR_HOLD + TR_GAP);
        if (k < TR_HOLD) *buttons = TR_DC_ABXY;
        else if (k < 2 * TR_HOLD) *buttons = TR_DC_ABXY | TR_DC_START;
    }
    return 1;   /* pressing or waiting for the title: the game's pad is ours */
}

int tr_vblank(titlereset *t, uint64_t v, uint32_t mode, uint32_t phase) {
    switch (t->state) {
    case TR_PRESSING: {
        uint64_t k = v >= t->t0 ? v - t->t0 : 0;
        t->tries = (int)(k / (2 * TR_HOLD + TR_GAP)) + 1;
        if ((mode & 0xFFFFu) == 0) {   /* the game is resetting: let go at once (on the title it would quit) */
            t->state = TR_RESETTING;
            t->begun = v;
            return TR_EV_BEGUN;
        }
        if (k >= TR_TIMEOUT) {
            t->state = TR_IDLE;
            return TR_EV_FAILED;
        }
        return TR_EV_NONE;
    }
    case TR_RESETTING:
        if (title_screen_from(mode, phase) != TITLE_NONE) {
            t->state = TR_IDLE;
            return TR_EV_DONE;
        }
        if (v - t->begun >= TR_SETTLE) {
            t->state = TR_IDLE;
            return TR_EV_LATE;
        }
        return TR_EV_NONE;
    }
    return TR_EV_NONE;
}

/* ---- the running game ---- */
static titlereset g_tr;

/* the game's words (gamedesc.h title_words; Illbleed: TR_MODE / TR_PHASE) */
static void rd_words(sh4_ctx *c, uint32_t *mode, uint32_t *phase) {
    *mode = *phase = 0;
    if (!c || !c->ram) return;
    if (game_ops()->title_words) { game_ops()->title_words(c, mode, phase); return; }
    *mode = sh4_read16(c, TR_MODE);
    *phase = sh4_read32(c, TR_PHASE);
}
static uint32_t rd_mode(sh4_ctx *c) { uint32_t m, p; rd_words(c, &m, &p); return m; }
static uint32_t rd_phase(sh4_ctx *c) { uint32_t m, p; rd_words(c, &m, &p); return p; }

int titlereset_screen(sh4_ctx *c) {
    if (!c || !c->ram) return TITLE_NONE;
    return title_screen_from(rd_mode(c), rd_phase(c));
}

int titlereset_unavailable(sh4_ctx *c) {
    if (!c || !c->ram) return TR_AT_TITLE;
    return tr_unavailable(&g_tr, rd_mode(c));
}

int titlereset_running(void) { return g_tr.state != TR_IDLE; }

void titlereset_request(sh4_ctx *c) {
    uint64_t v = holly_raise_count(0, 3);
    int why = titlereset_unavailable(c);
    if (why != TR_OK) {
        fprintf(stderr, "[overlay] return to title: not available here (%s, game mode %u)\n",
                why == TR_BUSY ? "already running" : "the boot sequence or the title", rd_mode(c));
        return;
    }
    tr_begin(&g_tr, v + 1);   /* from the next vblank: Settings has just closed */
    fprintf(stderr, "[overlay] return to title: pressing A+B+X+Y, then Start, from vblank %llu (game mode %u)\n",
            (unsigned long long)(v + 1), rd_mode(c));
}

void titlereset_vblank(sh4_ctx *c) {
    if (g_tr.state == TR_IDLE || !c || !c->ram) return;
    uint64_t v = holly_raise_count(0, 3);
    int ev = tr_vblank(&g_tr, v, rd_mode(c), rd_phase(c));
    switch (ev) {
    case TR_EV_BEGUN:
        fprintf(stderr, "[overlay] return to title: the game is resetting (vblank %llu, %d press%s)\n",
                (unsigned long long)v, g_tr.tries, g_tr.tries == 1 ? "" : "es");
        break;
    case TR_EV_DONE:
        fprintf(stderr, "[overlay] return to title: at the title screen (vblank %llu, %llu after the reset began)\n",
                (unsigned long long)v, (unsigned long long)(v - g_tr.begun));
        break;
    case TR_EV_LATE:
        fprintf(stderr, "[overlay] return to title: the game reset, but no title screen after %d vblanks (vblank %llu)\n",
                TR_SETTLE, (unsigned long long)v);
        break;
    case TR_EV_FAILED:
        fprintf(stderr, "[overlay] return to title: the game did not reset in %d vblanks (game mode %u): given up\n",
                TR_TIMEOUT, rd_mode(c));
        overlay_message("Can't return to the title here");
        break;
    }
}

void titlereset_poll(uint16_t *buttons_active_low, uint8_t *lt, uint8_t *rt, uint8_t *x, uint8_t *y) {
    if (g_tr.state == TR_IDLE) return;
    uint32_t b;
    if (!tr_pad(&g_tr, holly_raise_count(0, 3), &b)) return;
    *buttons_active_low = (uint16_t)~b;
    *lt = *rt = 0;
    *x = *y = 0x80;
}

void titlereset_state_loaded(void) {
    if (g_tr.state != TR_IDLE) fprintf(stderr, "[overlay] return to title: cancelled by a state load\n");
    tr_cancel(&g_tr);
}
