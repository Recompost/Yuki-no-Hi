/* The pad's Back shortcuts (padcombo.h). */
#include "padcombo.h"

static int others_down(uint16_t xi, uint8_t lt, uint8_t rt) {
    return (xi & (uint16_t)~PADC_XI_BACK) != 0 || lt > PADC_TRIG_OTHER || rt > PADC_TRIG_OTHER;
}

int padc_step(padc_state *s, uint16_t xi, uint8_t lt, uint8_t rt) {
    int r = PADC_NONE;
    int back = (xi & PADC_XI_BACK) != 0;
    int others = others_down(xi, lt, rt);
    if (back && !s->back) {   /* Back pressed: a fresh chord (anything already held counts) */
        s->other = others;
        if (!others) r = PADC_SETTINGS;   /* a clean press: at once, on the press */
    } else if (back) {
        if (others && !s->other) r = PADC_CHORD;   /* the clean press became a chord */
        s->other |= others;
    } else if (s->back) {   /* Back released: nothing (Settings opened on the press) */
        s->other = 0;
    }
    s->back = back;
    return r;
}

int padc_quick_chord(uint16_t xi, uint8_t lt, uint8_t rt) {
    if (!(xi & PADC_XI_BACK) || lt > PADC_TRIG_OTHER || rt > PADC_TRIG_OTHER) return PADC_NONE;
    uint16_t o = (uint16_t)(xi & ~PADC_XI_BACK);
    return o == PADC_XI_RB ? PADC_QSAVE : o == PADC_XI_LB ? PADC_QLOAD : PADC_NONE;
}

void padc_disconnected(padc_state *s) {
    /* as if Back were held in a chord: a Back still down when the pad comes
     * back is not a fresh press, and its release does nothing */
    s->back = 1;
    s->other = 1;
}

int padc_r3_step(padc_r3_state *s, uint16_t xi, int moved, int blocked) {
    int back = (xi & PADC_XI_BACK) != 0;
    if (xi & PADC_XI_RS) {
        if (!s->down) {   /* a new press: Back already held makes it a chord */
            s->down = 1;
            s->spoiled = 0;
        }
        if (back || moved || blocked) s->spoiled = 1;
        return 0;
    }
    if (!s->down) return 0;
    s->down = 0;
    return !s->spoiled && !back && !blocked;   /* released with Back or a menu: not a click either */
}

void padc_r3_disconnected(padc_r3_state *s) {
    s->down = 1;      /* as if held in a chord: its release does nothing */
    s->spoiled = 1;
}

int padc_l_blocked(int *blocked, uint16_t xi, uint8_t lt) {
    if (xi & PADC_XI_BACK) *blocked = 1;
    else if (!(xi & PADC_XI_LB) && lt <= PADC_TRIG_OTHER) *blocked = 0;
    return *blocked;
}
