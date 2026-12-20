/* Heading jump in the game's Items list (menujump.h). */
#include "menujump.h"
#include "hostopt.h"

#include <stdio.h>
#include <string.h>

static int trig_down(int was, uint8_t v) { return was ? v >= MJ_TRIG_OFF : v >= MJ_TRIG_ON; }

static void cancel(menujump *m, int gave_up) {
    if (gave_up && (m->phase != MJ_IDLE || m->pending)) m->gave_up++;
    m->pending = 0;
    m->phase = MJ_IDLE;
    m->presses = m->wait = 0;
}

/* a new press: the opposite direction replaces what is queued */
static void queue(menujump *m, int d) {
    if ((m->pending > 0 && d < 0) || (m->pending < 0 && d > 0)) m->pending = 0;
    m->pending += d;
    if (m->pending > MJ_QUEUE_MAX) m->pending = MJ_QUEUE_MAX;
    if (m->pending < -MJ_QUEUE_MAX) m->pending = -MJ_QUEUE_MAX;
}

void menujump_reset(menujump *m) {
    int l = m->l_down, r = m->r_down, le = m->l_eat, re = m->r_eat;
    memset(m, 0, sizeof *m);
    m->l_down = l;   /* a trigger still held is not a new press */
    m->r_down = r;
    m->l_eat = le;
    m->r_eat = re;
    m->stale = 1000;
}

static int player_input(const mj_pad *p) {
    int dx = (int)p->x - 0x80, dy = (int)p->y - 0x80;
    return p->buttons != 0 || dx > 48 || dx < -48 || dy > 48 || dy < -48;
}

int menujump_step(menujump *m, const mj_view *v, mj_pad *p) {
    int l = trig_down(m->l_down, p->lt), r = trig_down(m->r_down, p->rt);
    int l_press = l && !m->l_down, r_press = r && !m->r_down;
    m->l_down = l;
    m->r_down = r;
    if (!l) m->l_eat = 0;
    if (!r) m->r_eat = 0;
    if (v->list) {   /* the game ignores L / R in the list: the press is the jump's */
        if (l_press) { m->l_eat = 1; queue(m, -1); }
        if (r_press) { m->r_eat = 1; queue(m, +1); }
    }
    if (m->l_eat) p->lt = 0;   /* held until let go, also if the list closes meanwhile */
    if (m->r_eat) p->rt = 0;
    if (!v->list) {   /* another screen, the question, the list closing: nothing */
        cancel(m, 1);
        return 0;
    }
    if ((m->phase != MJ_IDLE || m->pending) && player_input(p)) {   /* the player takes over */
        cancel(m, 1);
        return 0;
    }
    int finished = 0;
    if (m->phase == MJ_PRESS) {
        if (v->heading != m->from_heading) {   /* there: let go (the game slides the heading in) */
            m->done++;
            m->phase = MJ_IDLE;
            finished = 1;
        } else if (v->cursor != m->snap) {     /* one step along the row: let go, then the next */
            m->presses++;
            m->phase = MJ_RELEASE;
            m->wait = 0;
        } else if (++m->wait > MJ_TIMEOUT) {
            cancel(m, 1);
        }
    } else if (m->phase == MJ_RELEASE) {
        if (!v->dir_held) {   /* the game saw the release: the next press is a new one */
            if (m->presses >= MJ_MAX_PRESSES) cancel(m, 1);
            else {
                m->phase = MJ_PRESS;
                m->snap = v->cursor;
                m->wait = 0;
            }
        } else if (++m->wait > MJ_TIMEOUT) {
            cancel(m, 1);
        }
    }
    if (m->phase == MJ_IDLE && m->pending && !v->sliding && !v->dir_held) {
        m->dir = m->pending > 0 ? 1 : -1;
        m->pending -= m->dir;
        m->from_heading = v->heading;
        m->snap = v->cursor;
        m->presses = m->wait = 0;
        m->phase = MJ_PRESS;
    }
    if (m->phase == MJ_PRESS) p->buttons |= m->dir > 0 ? MJ_DC_RIGHT : MJ_DC_LEFT;
    return finished;
}

/* ---- guest side ---- */
static menujump g_mj = {.stale = 1000};

static uint32_t mj_rd32(const uint8_t *ram, uint32_t a) {
    uint32_t v;
    memcpy(&v, ram + SH4_RAM_OFF(a), 4);
    return v;
}

void menujump_state_loaded(void) { menujump_reset(&g_mj); }

void menujump_poll(sh4_ctx *c, uint16_t *buttons, uint8_t *lt, uint8_t *rt, uint8_t x, uint8_t y, uint64_t vblank) {
    if (!g_hostopt.menu_heading_jump || hostopt_capture_game() || !c || !c->ram) {
        /* off, or Settings open (the game gets an idle pad): no jump, nothing withheld */
        if (g_mj.phase != MJ_IDLE || g_mj.pending || g_mj.l_eat || g_mj.r_eat) {
            menujump_reset(&g_mj);
            g_mj.l_eat = g_mj.r_eat = 0;
        }
        g_mj.tick_known = 0;
        g_mj.stale = 1000;
        return;
    }
    const uint8_t *ram = c->ram;
    int32_t tick = (int32_t)mj_rd32(ram, MJ_TICK);
    if (g_mj.tick_known && tick != g_mj.tick) g_mj.stale = 0;
    else if (g_mj.stale < 1000) g_mj.stale++;
    g_mj.tick = tick;
    g_mj.tick_known = 1;
    mj_view v;
    /* the list runs every frame (60 a second); 3 vblanks without a frame is
     * a closing list (the screen number stays 12 for ~20 vblanks after B) */
    v.list = mj_rd32(ram, MJ_EVENT_LOCK) == 3 && mj_rd32(ram, MJ_SCREEN) == MJ_SCREEN_ITEMS &&
             ram[SH4_RAM_OFF(MJ_STATE)] == 1 && g_mj.stale <= 3;
    v.sliding = (mj_rd32(ram, MJ_SLIDE) & 0x7FFFFFFFu) != 0;   /* +-0.0 is still */
    v.heading = (int8_t)ram[SH4_RAM_OFF(MJ_HEADING)];
    v.cursor = (uint32_t)ram[SH4_RAM_OFF(MJ_COLUMN)] | (uint32_t)ram[SH4_RAM_OFF(MJ_PAGE_ROW)] << 8 |
               (mj_rd32(ram, MJ_ROW) & 0xFFFFu) << 16;
    v.dir_held = (mj_rd32(ram, MJ_PAD_ON) & (MJ_DC_LEFT | MJ_DC_RIGHT)) != 0;
    mj_pad p = {(uint32_t)(uint16_t)~*buttons, *lt, *rt, x, y};
    int done = g_mj.done, gave_up = g_mj.gave_up, pending = g_mj.pending, phase = g_mj.phase;
    int from = g_mj.from_heading;
    menujump_step(&g_mj, &v, &p);
    if (g_mj.pending != pending && g_mj.pending && phase == MJ_IDLE && g_mj.phase == MJ_IDLE)
        fprintf(stderr, "[menujump] vblank %llu: %s queued (heading sliding)\n", (unsigned long long)vblank,
                g_mj.pending > 0 ? "next" : "previous");
    if (g_mj.done != done)
        fprintf(stderr, "[menujump] vblank %llu: heading %d -> %d (%d move%s along the row first)\n",
                (unsigned long long)vblank, from, v.heading, g_mj.presses, g_mj.presses == 1 ? "" : "s");
    if (g_mj.gave_up != gave_up)
        fprintf(stderr, "[menujump] vblank %llu: jump dropped (%s)\n", (unsigned long long)vblank,
                !v.list ? "the list is not up" : "another button, or the game did not move the cursor");
    *buttons = (uint16_t)~p.buttons;
    *lt = p.lt;
    *rt = p.rt;
}
