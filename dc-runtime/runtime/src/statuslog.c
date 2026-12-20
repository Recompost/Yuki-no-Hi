/* Per-vblank status log for tests (tools/prerelease_check.py): the game
 * variables the host options gate on, what they did, and what the display
 * shows.  Reads guest RAM and registers only.
 *
 *   ILLBLEED_STATUS_LOG=<file>     one line per vblank (header line first)
 *   ILLBLEED_STATUS_EVERY=<n>      every n-th vblank only (default 1)
 *
 * Columns (addresses: findings skill, illbleed.md):
 *   v       vblank
 *   ctl     0x8C16777C: NOT control but the first MIDI handle's status (1 music playing)
 *   scene   0x8C0C4CA8, menu 0x8C1679AC, lock 0x8C1A41E8 (event camera)
 *   stage   0x8C1A3968, area name, tbl (0x8C1A4130 != 0: a stage is loaded)
 *   cam     camera mode byte 0x8C1A397A, pst player state byte 0x8C168220
 *   mag     the pad magnitude the game computed (0x8C1A4DB8 + 8)
 *   x y z   player position
 *   roty    view yaw (Ninja angle at 0x8C1A515C, as degrees)
 *   fc      free camera: 1 applied this frame, else 0; fcyaw its yaw offset
 *           (degrees); fcwhy why it is off ("-" when on)
 *   trap    trap pulse intensity
 *   mon     Horror Monitor count (-1 no stage); life, adr (adrenaline) and pulse:
 *           current values of the playing character (0x8C1A397B) record;
 *           hud the HUD's pulse readout (s16 0x8C1A4346)
 *   rnd     renders so far
 *   show    what the window shows: S = the GPU picture of a render (hi-res,
 *           widescreen), N = the native scan-out, B = video off (border colour)
 *   fbr     FB_R_CTRL, vo VO_CONTROL, sof FB_R_SOF1, bord VO_BORDER_COL
 *   free    cheats_player_free (the player walks: host play options may act)
 *   bleed   bleeding (cc/min) of the playing character (record +0x14)
 *   fl      first-person free look acted at the last camera hook; flreb how many times
 *           it moved a look offset into the base (past the game's own limits)
 *   fly flp first-person look direction the Horror Monitor searches (base + target
 *           offset in 0x8C1A4950): yaw (-180..180) and pitch, degrees
 */
#include "hostopt.h"
#include "pvr.h"
#include "sh4rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_f;
static int g_init, g_every = 1;
/* ILLBLEED_STATUS_WATCH=<addr>[:1|2|4],... extra columns w0 w1 ... (hex) */
static uint32_t g_waddr[16];
static int g_wsize[16], g_nw;

static uint32_t slog_rd32(sh4_ctx *c, uint32_t a) { uint32_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
static float slog_rdf(sh4_ctx *c, uint32_t a) { float v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }

int statuslog_on(void) {
    if (!g_init) {
        g_init = 1;
        const char *w = getenv("ILLBLEED_STATUS_WATCH");
        while (w && *w && g_nw < 16) {
            char *end;
            g_waddr[g_nw] = (uint32_t)strtoul(w, &end, 16);
            g_wsize[g_nw] = 4;
            if (*end == ':') g_wsize[g_nw] = (int)strtol(end + 1, &end, 10);
            if (g_wsize[g_nw] != 1 && g_wsize[g_nw] != 2) g_wsize[g_nw] = 4;
            if (SH4_IS_RAM(g_waddr[g_nw])) g_nw++;
            w = end;
            while (*w == ',' || *w == ' ') w++;
        }
        const char *e = getenv("ILLBLEED_STATUS_LOG");
        if (e && *e) {
            g_f = fopen(e, "w");
            if (!g_f) fprintf(stderr, "[status] cannot write %s\n", e);
            else {
                fprintf(g_f, "v ctl scene menu lock stage area tbl cam pst mag x y z roty fc fcyaw fcwhy trap mon life adr pulse hud rnd show "
                             "fbr vo sof bord free bleed fl flreb fly flp");
                for (int i = 0; i < g_nw; i++) fprintf(g_f, " w%d", i);
                fprintf(g_f, "\n");
            }
        }
        e = getenv("ILLBLEED_STATUS_EVERY");
        if (e && atoi(e) > 0) g_every = atoi(e);
    }
    return g_f != NULL;
}

void statuslog_vblank(sh4_ctx *c, uint64_t vblank, uint64_t renders, char show) {
    if (!statuslog_on() || !c || !c->ram) return;
    if (vblank % (uint64_t)g_every) return;
    game_stats s;
    cheats_read(c, &s);
    freecam_status fc;
    freecam_get_status(&fc);
    traprumble_status tr;
    traprumble_get_status(&tr);
    char why[32];
    snprintf(why, sizeof why, "%s", fc.why_off ? fc.why_off : "-");
    for (char *p = why; *p; p++)
        if (*p == ' ') *p = '_';
    const char *area = cheats_area_name(c);
    int roty = (int)slog_rd32(c, 0x8C1A515Cu);
    const char_stats *ch = &s.ch[s.character >= 0 && s.character < GAME_NCHARS ? s.character : 1];
    fprintf(g_f, "%llu %d %d 0x%X %u 0x%08X %s %d %d %d %.1f %.2f %.2f %.2f %.1f %d %.1f %s %.3f %d %.1f %.1f %.1f %d %llu %c %08X %08X %08X %08X",
            (unsigned long long)vblank, s.control, s.in_scene, slog_rd32(c, 0x8C1679ACu), slog_rd32(c, 0x8C1A41E8u), s.stage_id,
            area[0] ? area : "-", slog_rd32(c, 0x8C1A4130u) != 0, s.cam_mode, c->ram[SH4_RAM_OFF(0x8C168220u)],
            slog_rdf(c, 0x8C1A4DB8u + 8u), s.px, s.py, s.pz, (double)(roty & 0xFFFF) * 360.0 / 65536.0, fc.active,
            fc.yaw * 57.29578f, why, tr.intensity, s.monitor, ch->life, ch->gauge, ch->pulse,
            (int)(int16_t)sh4_read16(c, 0x8C1A4346u), (unsigned long long)renders, show,
            sh4rt_reg_get(0x005F8044u), sh4rt_reg_get(0x005F80E8u), sh4rt_reg_get(0x005F8050u), sh4rt_reg_get(0x005F8040u));
    fprintf(g_f, " %d %.2f", cheats_player_free(c), ch->bleed);
    {   /* first-person look (camera struct 0x8C1A4950): the direction the Horror Monitor searches,
         * base + target offset, yaw / pitch in degrees (findings skill illbleed.md) */
        int32_t tp = (int32_t)slog_rd32(c, 0x8C1A495Cu), ty = (int32_t)slog_rd32(c, 0x8C1A4960u);
        int32_t bp = (int32_t)slog_rd32(c, 0x8C1A4964u), by = (int32_t)slog_rd32(c, 0x8C1A4968u);
        fprintf(g_f, " %d %u %.1f %.1f", fc.fl_active, fc.fl_rebased, (double)(int16_t)(uint16_t)(by + ty) * 360.0 / 65536.0,
                (double)(bp + tp) * 360.0 / 65536.0);
    }
    for (int i = 0; i < g_nw; i++) {
        uint32_t v = 0;
        memcpy(&v, c->ram + SH4_RAM_OFF(g_waddr[i]), (size_t)g_wsize[i]);
        fprintf(g_f, " %X", v);
    }
    fprintf(g_f, "\n");
    if (vblank % 600 == 0) fflush(g_f);
}
