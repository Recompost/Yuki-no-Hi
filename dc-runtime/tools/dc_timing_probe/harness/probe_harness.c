/* Run the timing probe's 1ST_READ.BIN on the illbleed-recomp runtime
 * (interpreter fallback: there is no translated code, so every guest
 * instruction is interpreted and charged ILLBLEED_CPI cycles; device time is
 * the runtime's clock, sh4rt_cpu_hz: 199.49 MHz or ILLBLEED_CPU_HZ).  When the probe has drawn its first results
 * page, prints the results table from guest RAM, writes the framebuffer to
 * a BMP and exits.
 *
 * Original work, MIT licence (part of illbleed-recomp).  Build: see
 * tools/dc_timing_probe/README.md.
 *
 *   probe_harness <1ST_READ.BIN> [out.bmp]
 * Environment: ILLBLEED_CPI, and ILLBLEED_WINDOW=0 ILLBLEED_FAST=1 are set
 * by default (headless, unthrottled); ILLBLEED_RTC=1000000000 makes the AICA
 * RTC run on guest time.
 *
 * Probe disc 2 (probe2.s, INFO version 0x200+) keeps its page text in RAM:
 * when it has finished (INFO magic DONE), every page is printed as text,
 * as it appears on screen. */
#include "sh4.h"
#include "sh4rt.h"
#include "aica.h"
#include "game.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOAD_ADDR 0x8C010000u
#define INFO      0x8C0BFF00u
#define RESULTS   0x8C0C0000u
#define TESTS_SYM_NAME_OFS 16

/* the in-game overlay (runtime/src/overlay.cpp, Dear ImGui) is not linked
 * into the hand-built harness (README): headless, nothing to draw.  The CMake
 * target probe_harness links the sh4rt library instead, which brings the
 * overlay and the version strings with it (PROBE_HARNESS_WITH_SH4RT). */
#ifndef PROBE_HARNESS_WITH_SH4RT
void overlay_vblank(sh4_ctx *c, void *hwnd, int vk_present) { (void)c; (void)hwnd; (void)vk_present; }
int overlay_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp) {
    (void)hwnd; (void)msg; (void)wp; (void)lp; return 0;
}
void overlay_gdi_paint(void *dc, int cw, int ch) { (void)dc; (void)cw; (void)ch; }
void overlay_dump(const char *dir, uint64_t vblank, int slot, const uint32_t *scan, int sw, int sh) {
    (void)dir; (void)vblank; (void)slot; (void)scan; (void)sw; (void)sh;
}
void overlay_note_render(double ms) { (void)ms; }
void overlay_vk_present(void *cmd, void *image, uint32_t w, uint32_t h, int format) {
    (void)cmd; (void)image; (void)w; (void)h; (void)format;
}
void overlay_vk_swapchain_reset(void) {}
void overlay_message(const char *msg) { (void)msg; }
int overlay_pauses(void) { return 0; }
void overlay_paused_frame(sh4_ctx *c, void *hwnd, int vk_present) { (void)c; (void)hwnd; (void)vk_present; }
void overlay_display_toggling(void) {}
void overlay_save_if_dirty(void) {}
void overlay_save_indicator(int loaded, const char *msg) { (void)loaded; (void)msg; }
int overlay_layer(int w, int h, const uint32_t **px, int dirty[4]) {
    (void)w; (void)h; (void)dirty; *px = NULL; return 0;
}
const char stillbleed_version[] = "probe-harness";
const char stillbleed_build_info[] = "probe-harness";
#endif

/* normally from the generated dispatch.c (runtime/src/shadow.c uses them) */
const uint32_t sh4_hle_addrs[1] = {0};
const uint32_t sh4_hle_count = 0;

static const char *g_bmp = "probe_ours.bmp";
static uint32_t g_tests_addr;   /* from argv (probe.sym) or 0 */

static void dump_bmp(sh4_ctx *c, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const int w = 640, h = 480;
    uint32_t size = 54 + (uint32_t)(w * h * 3);
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &size, 4);
    uint32_t v = 54; memcpy(hdr + 10, &v, 4);
    v = 40; memcpy(hdr + 14, &v, 4);
    int32_t sw = w, sh = -h; memcpy(hdr + 18, &sw, 4); memcpy(hdr + 22, &sh, 4);
    uint16_t planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    fwrite(hdr, 1, 54, f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t p = sh4_read16(c, 0xA5000000u + (uint32_t)(y * 1280 + x * 2));
            uint8_t px[3] = {(uint8_t)((p & 31) << 3), (uint8_t)(((p >> 5) & 63) << 2),
                             (uint8_t)(((p >> 11) & 31) << 3)};
            fwrite(px, 1, 3, f);
        }
    fclose(f);
}

static void report(sh4_ctx *c) {
    uint32_t ntests = sh4_read32(c, INFO + 20);
    uint32_t ticks = sh4_read32(c, INFO + 4), fields = sh4_read32(c, INFO + 8);
    printf("cable %u mode %u  vbl: %u fields in %u TMU ticks", sh4_read32(c, INFO + 12),
           sh4_read32(c, INFO + 16), fields, ticks);
    if (ticks) printf(" = %.3f Hz at 12.5 MHz", fields * 12.5e6 / ticks);
    printf("\nguest cycles total %llu (%.3f s)\n", (unsigned long long)c->cycles,
           c->cycles / (double)sh4rt_cpu_hz);
    for (int pass = 0; pass < 2; pass++) {
        printf("pass %c\n%-3s %-8s %10s %10s %6s %7s\n", 'A' + pass, "id", "name", "min_cyc",
               "med_cyc", "insn", "cpi");
        for (uint32_t t = 0; t < ntests; t++) {
            uint32_t r = RESULTS + (pass * ntests + t) * 16;
            uint32_t d = g_tests_addr + t * 24;
            char name[9] = {0};
            uint32_t ins10 = 0;
            if (g_tests_addr) {
                for (int k = 0; k < 8; k++) name[k] = (char)sh4_read8(c, d + 16 + (uint32_t)k);
                ins10 = sh4_read32(c, d + 8);
            }
            double mn = sh4_read32(c, r + 8) / 100.0, md = sh4_read32(c, r + 12) / 100.0;
            printf("%02u  %-8s %10.2f %10.2f %6.1f %7.2f\n", t, name, mn, md, ins10 / 10.0,
                   ins10 ? mn * 10.0 / ins10 : 0.0);
        }
    }
    fflush(stdout);
}

/* probe2: INFO +44 pages, +48 TEXT ([page][25] rows of 44 bytes, 40 chars) */
static void report_v2(sh4_ctx *c) {
    uint32_t pages = sh4_read32(c, INFO + 44), text = sh4_read32(c, INFO + 48);
    printf("guest cycles total %llu (%.3f s)\n", (unsigned long long)c->cycles, c->cycles / (double)sh4rt_cpu_hz);
    for (uint32_t p = 0; p < pages && p < 16; p++) {
        printf("---- page %u ----\n", p + 1);
        for (uint32_t r = 0; r < 25; r++) {
            uint32_t a = text + (p * 25 + r) * 44;
            char line[41];
            for (int k = 0; k < 40; k++) line[k] = (char)sh4_read8(c, a + (uint32_t)k);
            line[40] = 0;
            if (!line[0]) continue;
            int n = 40;
            while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == 0)) line[--n] = 0;
            printf("%s\n", line);
        }
    }
    fflush(stdout);
}

/* probe5 (INFO version 0x500+): with PROBE_DUMP_DIR set, every new screen
 * (INFO +28 counts them, +56 = page * 2 + view, view 0 = QR, 1 = text) is
 * written as scr<NN>_p<page>_<qr|text>.bmp, and for a QR screen the
 * payload the disc encoded (INFO +64 address, +68 length) as
 * payload_p<page>.txt.  The run ends when the disc's AUTO pass is done
 * (INFO +60 = 1; build with -D AUTO=1). */
static void probe5_dump(sh4_ctx *c) {
    const char *dir = getenv("PROBE_DUMP_DIR");
    static uint32_t last;
    uint32_t n = sh4_read32(c, INFO + 28);
    if (!dir || !dir[0] || n == last) return;
    last = n;
    uint32_t scr = sh4_read32(c, INFO + 56), page = scr >> 1, view = scr & 1;
    char path[1024];
    snprintf(path, sizeof path, "%s/scr%02u_p%u_%s.bmp", dir, n, page + 1, view ? "text" : "qr");
    dump_bmp(c, path);
    if (view == 0) {
        uint32_t a = sh4_read32(c, INFO + 64), len = sh4_read32(c, INFO + 68);
        snprintf(path, sizeof path, "%s/payload_p%u.txt", dir, page + 1);
        FILE *f = fopen(path, "wb");
        if (f) {
            for (uint32_t i = 0; i < len && i < 4096; i++) fputc(sh4_read8(c, a + i), f);
            fclose(f);
        }
    }
}

/* probe6 (INFO version 0x600+): when the tests are done (INFO magic DONE),
 * the raw (uncompressed) payload, INFO +88 address / +92 length, is written
 * to PROBE_DUMP_DIR/raw.bin (and the compressed stream, +96 / +100, to
 * lz.bin); every QR page as probe5 (payload_p<n>.txt holds its bytes) */
static void probe6_done(sh4_ctx *c) {
    const char *dir = getenv("PROBE_DUMP_DIR");
    static int done;
    if (done || !dir || !dir[0] || sh4_read32(c, INFO) != 0x454E4F44u) return;
    done = 1;
    static const struct { const char *name; uint32_t ofs; } outs[] = {{"raw.bin", 88}, {"lz.bin", 96}};
    for (int k = 0; k < 2; k++) {
        uint32_t a = sh4_read32(c, INFO + outs[k].ofs), len = sh4_read32(c, INFO + outs[k].ofs + 4);
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, outs[k].name);
        FILE *f = fopen(path, "wb");
        if (!f) continue;
        for (uint32_t i = 0; i < len && i < 0x1000000u; i++) fputc(sh4_read8(c, a + i), f);
        fclose(f);
    }
    fprintf(stderr, "probe6: tests done at %.3f guest s; raw %u bytes, compressed %u, %u pages, "
            "%u wrong hashes\n", c->cycles / (double)sh4rt_cpu_hz, sh4_read32(c, INFO + 92),
            sh4_read32(c, INFO + 100), sh4_read32(c, INFO + 104), sh4_read32(c, INFO + 112));
}

static int g_ev;
static void check(sh4_ctx *c, void *user) {
    (void)user;
    if (sh4_read32(c, INFO + 32) >= 0x500) {
        if (sh4_read32(c, INFO + 32) >= 0x600) probe6_done(c);
        probe5_dump(c);
        /* PROBE_STOP_AT_DONE=1: a normal (not AUTO) build, stop once the tests are done */
        const char *sd = getenv("PROBE_STOP_AT_DONE");
        if (sh4_read32(c, INFO) == 0x454E4F44u &&
            (sh4_read32(c, INFO + 60) == 1 || (sd && sd[0] == '1'))) {
            report_v2(c);
            fprintf(stderr, "probe5: done, %u screens drawn\n", sh4_read32(c, INFO + 28));
            exit(0);
        }
        if (sh4_read32(c, 0x8C0BFE00u + 4) | sh4_read32(c, 0x8C0BFE00u + 8)) goto exc;
        if (c->cycles > sh4rt_cpu_hz * 600) goto slow;
        sh4rt_event_schedule(c, g_ev, c->cycles + 4000000u);
        return;
    }
exc:
    /* dclib/diag.s exception screen: once the handler has saved EXPEVT /
     * INTEVT at DIAG_SAVE (vector, EXPEVT, INTEVT, TEA, SPC, SSR, PR, R15,
     * R8-R14), give it 0.2 s of guest time to draw, then report and stop */
    if (sh4_read32(c, 0x8C0BFE00u + 4) | sh4_read32(c, 0x8C0BFE00u + 8)) {
        static uint64_t seen;
        if (!seen) seen = c->cycles;
        if (c->cycles - seen < sh4rt_cpu_hz / 5) return;
        static const char *nm[] = {"VEC", "EXPEVT", "INTEVT", "TEA", "SPC", "SSR", "PR", "R15"};
        printf("EXCEPTION SCREEN:");
        for (int k = 0; k < 8; k++) printf(" %s=%08X", nm[k], sh4_read32(c, 0x8C0BFE00u + 4u * (uint32_t)k));
        printf("\n");
        dump_bmp(c, g_bmp);
        fprintf(stderr, "wrote %s (exception screen)\n", g_bmp);
        exit(2);
    }
    if (sh4_read32(c, INFO) == 0x454E4F44u && sh4_read32(c, INFO + 32) >= 0x200) {
        report_v2(c);
        dump_bmp(c, g_bmp);
        fprintf(stderr, "wrote %s\n", g_bmp);
        exit(0);
    }
    if (sh4_read32(c, INFO) == 0x454E4F44u && sh4_read32(c, INFO + 28) >= 1) {
        report(c);
        dump_bmp(c, g_bmp);
        fprintf(stderr, "wrote %s\n", g_bmp);
        exit(0);
    }
slow:
    if (c->cycles > sh4rt_cpu_hz * 600) {
        fprintf(stderr, "probe did not finish in 600 guest seconds (INFO magic %08X)\n",
                sh4_read32(c, INFO));
        dump_bmp(c, g_bmp);
        exit(1);
    }
    sh4rt_event_schedule(c, g_ev, c->cycles + 20000000u);
}

static void install_syscall_vectors(sh4_ctx *c) {
    static const uint32_t vecs[] = {SH4_SYSCALL_SYSINFO, SH4_SYSCALL_ROMFONT,
                                    SH4_SYSCALL_FLASHROM, SH4_SYSCALL_GDROM,
                                    SH4_SYSCALL_GDROM2, SH4_SYSCALL_MISC};
    for (size_t i = 0; i < sizeof vecs / sizeof vecs[0]; i++)
        sh4_write32(c, vecs[i], vecs[i]);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <1ST_READ.BIN> [out.bmp] [tests address hex]\n", argv[0]);
        return 2;
    }
    if (argc > 2) g_bmp = argv[2];
    if (argc > 3) g_tests_addr = (uint32_t)strtoul(argv[3], NULL, 16);
#ifdef _WIN32
    if (!getenv("ILLBLEED_WINDOW")) _putenv("ILLBLEED_WINDOW=0");
    if (!getenv("ILLBLEED_FAST")) _putenv("ILLBLEED_FAST=1");
    if (!getenv("ILLBLEED_AUDIO")) _putenv("ILLBLEED_AUDIO=0");
    if (!getenv("ILLBLEED_INTERP_LOG")) _putenv("ILLBLEED_INTERP_LOG=probe_interp_entries.txt");
    if (!getenv("ILLBLEED_RTC")) _putenv("ILLBLEED_RTC=1000000000");
#endif
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;
    c->sr_rest = 0x700000F0u;
    sh4_set_fpscr(c, 0x00040000u);
    c->r[15] = 0x8C00F400u;
    c->vbr = 0x8C00F400u;
    c->gbr = 0x8C000000u;
    c->pr = 0xAC00E0B2u;
    install_syscall_vectors(c);

    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    size_t n = fread(c->ram + SH4_RAM_OFF(LOAD_ADDR), 1, 0x00400000, f);   /* probe6: ~2 MB */
    fclose(f);
    fprintf(stderr, "loaded %zu bytes\n", n);
    /* as main.c does: a probe is an unknown game, so the runtime runs as on a
     * console (game.h: Illbleed's own features and its released device
     * values are for Illbleed only; g_sh4rt_game would stay Illbleed) */
    sh4rt_game_identify(c->ram + SH4_RAM_OFF(LOAD_ADDR), n);

    sh4rt_timing_init(c);
    hle_init(c, NULL);
    maple_init(c);
    aica_init(c);
    g_ev = sh4rt_event_new(check, NULL, "probe_check");
    sh4rt_event_schedule(c, g_ev, c->cycles + 20000000u);

    sh4_call(c, LOAD_ADDR);
    fprintf(stderr, "probe returned (unexpected)\n");
    return 1;
}
