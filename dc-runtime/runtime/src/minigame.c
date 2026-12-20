/* The left stick as the D-pad in the bonus minigame (minigame.h). */
#include "minigame.h"
#include "hostopt.h"

#include <stdio.h>
#include <string.h>

uint32_t minigame_stick_bits(uint8_t jx, uint8_t jy) {
    int dx = (int)jx - 0x80, dy = (int)jy - 0x80;   /* -128..127, y down positive */
    if (dx * dx + dy * dy < MG_STICK_DEAD * MG_STICK_DEAD) return 0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    uint32_t b = 0;
    /* tan(22.5 degrees) = 0.4142: an axis counts once the stick is more
     * than 22.5 degrees away from the other axis */
    if (ax * 10000 > ay * 4142) b |= dx < 0 ? MG_DC_LEFT : MG_DC_RIGHT;
    if (ay * 10000 > ax * 4142) b |= dy < 0 ? MG_DC_UP : MG_DC_DOWN;
    return b;
}

int minigame_running(const uint8_t *ram) {
    int16_t mode;
    uint32_t prog;
    memcpy(&mode, ram + SH4_RAM_OFF(MG_MODE_WORD), 2);
    memcpy(&prog, ram + SH4_RAM_OFF(MG_PROGRAM), 4);
    return mode == MG_MODE_MINI && prog == 0;
}

static int g_logged = -1;   /* the last state logged: -1 none, 0 not in the minigame, 1 in it */

void minigame_dpad_poll(sh4_ctx *c, int port, uint16_t *buttons, uint8_t jx, uint8_t jy, uint64_t vblank) {
    if (!g_hostopt.minigame_stick_dpad || !c || !c->ram) return;
    int on = minigame_running(c->ram);
    if (port == 0 && on != g_logged) {
        if (on || g_logged == 1)
            fprintf(stderr, "[minigame] vblank %llu: %s\n", (unsigned long long)vblank,
                    on ? "the minigame runs: the left stick also works as the D-pad" : "the minigame ended");
        g_logged = on;
    }
    if (!on) return;
    *buttons = (uint16_t)(*buttons & ~minigame_stick_bits(jx, jy));   /* active low: ORed with the D-pad */
}
