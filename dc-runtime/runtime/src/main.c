/* Host entry point: load 1ST_READ.BIN to 0x8C010000 and run the translation. */
#include "sh4.h"
#include "replay.h"
#include "sh4rt.h"
#include "aica.h"
#include "savestate.h"
#include "hostopt.h"
#include "updater.h"
#include "display.h"
#include "sh4interp.h"
#include "saveicon.h"
#include "game.h"
#include "coverage.h"   /* ILLBLEED_COVERAGE */
#include "pvr.h"        /* --build-pipelines */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <crtdbg.h>
#endif

void sub_8C010000(sh4_ctx *c);

#define LOAD_ADDR 0x8C010000u

static int load_file(sh4_ctx *c, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return -1; }
    size_t max = 0x01000000u - SH4_RAM_OFF(LOAD_ADDR);
    size_t n = fread(c->ram + SH4_RAM_OFF(LOAD_ADDR), 1, max, f);
    int extra = fgetc(f);
    fclose(f);
    if (n == 0) { fprintf(stderr, "%s is empty\n", path); return -1; }
    if (extra != EOF) { fprintf(stderr, "%s does not fit in RAM\n", path); return -1; }
    fprintf(stderr, "loaded %s: %zu bytes at 0x%08X\n", path, n, LOAD_ADDR);
    sh4rt_game_identify(c->ram + SH4_RAM_OFF(LOAD_ADDR), n);   /* game.h: Illbleed-only features off for others */
    sh4rt_coverage_init();   /* coverage.h: ILLBLEED_COVERAGE=<file> */
    return 0;
}

static void install_syscall_vectors(sh4_ctx *c) {
    /* each vector points at itself so sh4_call -> sh4_hle_syscall can identify it */
    static const uint32_t vecs[] = {SH4_SYSCALL_SYSINFO, SH4_SYSCALL_ROMFONT,
                                    SH4_SYSCALL_FLASHROM, SH4_SYSCALL_GDROM,
                                    SH4_SYSCALL_GDROM2, SH4_SYSCALL_MISC};
    for (size_t i = 0; i < sizeof vecs / sizeof vecs[0]; i++)
        sh4_write32(c, vecs[i], vecs[i]);
}

void sampler_start(void);

/* <exe dir>\data\files\1ST_READ.BIN if it exists (portable install), else NULL */
static const char *default_boot_path(char *out, size_t cap) {
#ifdef _WIN32
    char d[1024];
    DWORD n = GetModuleFileNameA(NULL, d, (DWORD)sizeof d);
    if (n == 0 || n >= sizeof d) return NULL;
    char *s = strrchr(d, '\\');
    if (s) s[1] = 0;
    else d[0] = 0;
    snprintf(out, cap, "%sdata\\files\\1ST_READ.BIN", d);
#else
    snprintf(out, cap, "data/files/1ST_READ.BIN");
#endif
    FILE *f = fopen(out, "rb");
    if (!f) return NULL;
    fclose(f);
    return out;
}

#ifdef _WIN32
#include <io.h>
/* The game is a console program (its log lines show in a terminal), so
 * Windows gives it a console window of its own when whatever started it has
 * none: a launcher starts game\<game>.exe directly, that window stayed open
 * beside the game, and closing it ended the game.  When this process is the
 * console's only one, the console was made for it alone: let it go, and the
 * window closes.  From a terminal the console is shared (the shell is on it
 * too) and stays.  Output that is not the console (a launcher's pipe, a file)
 * is untouched; console output goes to NUL, and the session log (logfile.c,
 * saves\log.txt) is written as before.  1 if the console was released. */
static int g_console_released;
static void release_own_console(void) {
    DWORD ids[2];
    if (GetConsoleProcessList(ids, 2) != 1) return;   /* 0: none; 2 or more: a terminal's */
    HANDLE oh = GetStdHandle(STD_OUTPUT_HANDLE), eh = GetStdHandle(STD_ERROR_HANDLE);
    int out_con = oh && oh != INVALID_HANDLE_VALUE && GetFileType(oh) == FILE_TYPE_CHAR;
    int err_con = eh && eh != INVALID_HANDLE_VALUE && GetFileType(eh) == FILE_TYPE_CHAR;
    fflush(stdout);
    fflush(stderr);
    if (!FreeConsole()) return;
    g_console_released = 1;
    if (out_con && freopen("NUL", "w", stdout))
        SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE)_get_osfhandle(_fileno(stdout)));
    if (err_con && freopen("NUL", "w", stderr))
        SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
}
#endif

int main(int argc, char **argv) {
    /* the crash report's minidump helper (logfile.c), before anything else */
    if (argc >= 2 && !strcmp(argv[1], "--crash-dump")) return sh4rt_crash_dump_main(argc, argv);
#ifdef _WIN32
    release_own_console();
    /* a fatal error (abort, assert, crash) prints and exits: never a modal
     * dialog that blocks headless and scripted runs */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
#ifdef __SWITCH__
    /* host_switch.c: sdmc:/stillbleed is the game's folder; env.txt there
     * stands in for the environment */
    void host_platform_init(void);
    host_platform_init();
#endif
    /* --dev anywhere: developer mode (the Developer tab in Settings and
     * Shift+F1; settings.c), taken out before the positional arguments */
    {
        int n = argc > 0 ? 1 : 0;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--dev")) { hostopt_set_dev_flag(1); continue; }
            argv[n++] = argv[i];
        }
        if (argc > 0) { argv[n] = NULL; argc = n; }
    }
    /* the game: argv[1], else <exe dir>\data\files\1ST_READ.BIN (an installed copy) */
    char def_boot[1024];
    /* --write-icon <out.ico> [<1ST_READ.BIN>]: the game's VMU save icon as a
     * shortcut icon (saveicon.h), then exit; nothing runs */
    if (argc >= 3 && !strcmp(argv[1], "--write-icon"))
        return saveicon_write_ico(argc >= 4 ? argv[3] : default_boot_path(def_boot, sizeof def_boot), argv[2]);
    /* --build-pipelines: every Vulkan pipeline the renderer can use, built
     * into the pipeline cache file, then exit (pvr.h pvr_vk_build_pipelines;
     * setup runs it at install, so a fresh install's first play builds none
     * in a frame); nothing of the game runs */
    if (argc >= 2 && !strcmp(argv[1], "--build-pipelines")) {
        char msg[1400];
        int r = pvr_vk_build_pipelines(msg, sizeof msg);
        fprintf(stderr, "[vk] --build-pipelines: %s\n", msg);
        return r;
    }
    const char *boot = argc >= 2 ? argv[1] : default_boot_path(def_boot, sizeof def_boot);
    if (!boot) {
        fprintf(stderr, "usage: %s [--dev] [<path to 1ST_READ.BIN> [disc image: .gdi, .cue or .chd]]\n"
                        "       %s --shadow-replay <shadow_*.case>\n"
                        "       %s --list-display-modes\n"
                        "       %s --write-icon <out.ico> [<path to 1ST_READ.BIN>]\n"
                        "       %s --build-pipelines\n"
                        "Without arguments: data\\files\\1ST_READ.BIN beside the exe.\n",
                argc > 0 ? argv[0] : "illbleed.exe", argc > 0 ? argv[0] : "illbleed.exe", argc > 0 ? argv[0] : "illbleed.exe",
                argc > 0 ? argv[0] : "illbleed.exe", argc > 0 ? argv[0] : "illbleed.exe");
        return 2;
    }
    if (argc >= 3 && !strcmp(argv[1], "--shadow-replay")) return sh4_shadow_replay(argv[2]);   /* shadow.c */
    if (argc >= 2 && !strcmp(argv[1], "--list-display-modes")) return display_print_modes();   /* display_modes.c */
    sh4rt_log_init();       /* logfile.c: the error output also goes to saves\log.txt ($ILLBLEED_LOG) */
#ifdef _WIN32
    if (g_console_released) fprintf(stderr, "[main] started without a terminal: the console window was closed (the log is this file)\n");
#endif
    sh4rt_log_crash_helper();   /* a crash's minidump: this exe with --crash-dump */
    sh4_ctx *c = (sh4_ctx *)calloc(1, sizeof *c);
    if (!c || sh4_mem_init(c) != 0) return 1;

    /* Boot state: SR = 0x700000F0 (MD=1, RB=1, BL=1, IMASK=15).  r[] is the
     * visible bank already, so set the fields directly (no bank swap). */
    c->sr_rest = 0x700000F0u;
    c->t = c->s = c->q = c->m = 0;
    /* FPSCR as the disc's IP.BIN bootstrap leaves it: DN=1, round to NEAREST.
     * (0x00040001, round to zero, is the BIOS value before IP.BIN runs; the
     * game never sets RM itself.  Found by the Flycast oracle: fr values were
     * 1 ULP off at every frame.)  Also syncs the host FP mode. */
    sh4_set_fpscr(c, 0x00040000u);
    sh4_fsca_init();    /* FSCA tables (~14 ms), here rather than at the first FSCA */
    if (sh4_interp_enabled()) sh4_interp_init();   /* the interpreter's decoder, likewise (not mid-play) */
    /* Register state as the boot ROM leaves it when it jumps to 1ST_READ.BIN
     * (values per IllbleedRecomp's Flycast-validated boot entry test). */
    c->r[15] = 0x8C00F400u;
    c->vbr = 0x8C00F400u;
    c->gbr = 0x8C000000u;
    c->pr = 0xAC00E0B2u;

    install_syscall_vectors(c);
    if (load_file(c, boot) != 0) return 1;
    saveicon_load_boot(boot);   /* the game's VMU save icon for the quick save / load indicator (saveicon.h) */

    replay_init();          /* replay.c: ILLBLEED_REPLAY=<report folder> (its state, settings, scratch folder) */
    hostopt_init();         /* settings.c: illbleed.ini + ILLBLEED_* overrides (before the devices read them) */
    hostopt_priority_init();   /* settings.c: priority = high raises this (the emulation) thread */
    if (!sh4rt_headless()) updater_init();   /* updater.c: where the release is installed (no network) */
    sampler_start();        /* sampler.c: ILLBLEED_SAMPLE_PROF=<file> (host-side profiler, off by default) */
    /* ---- device init: one line per device module ---- */
    sh4rt_timing_init(c);   /* scheduler, INTC, Holly IRQs, TMU, PVR SPG */
    /* disc image: the .gdi argument, $ILLBLEED_GDI, else the one beside the
     * game files (hle_find_disc: data\disc_image.txt or data\*.gdi) */
    const char *gdi = argc > 2 ? argv[2] : getenv("ILLBLEED_GDI");
    char found[1024];
    if ((!gdi || !*gdi) && hle_find_disc(boot, found, sizeof found) == 0) gdi = found;
    hle_init(c, gdi);       /* BIOS: GD-ROM, flash, sysinfo */
    if (!gdrom_is_open()) {
        /* The game cannot run without its disc.  Say so plainly, and how to
         * fix it: an installed game whose image was moved or renamed is the
         * usual case (data\disc_image.txt names the old path).  With a window
         * the message is also shown in a box and the game ends; a headless
         * run (tests) carries on with no disc, as before. */
        char msg[4096];
        hle_disc_missing_message(gdi, msg, sizeof msg);
        fprintf(stderr, "\n%s\n\n", msg);
        fflush(stderr);
#ifdef _WIN32
        if (!sh4rt_headless()) {
            int n = MultiByteToWideChar(CP_UTF8, 0, msg, -1, NULL, 0);
            wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)(n > 0 ? n : 1));
            wchar_t title[128];
            if (!MultiByteToWideChar(CP_UTF8, 0, hle_disc_missing_title(gdi), -1, title, 128)) title[0] = 0;
            if (w && n > 0) {
                MultiByteToWideChar(CP_UTF8, 0, msg, -1, w, n);
                MessageBoxW(NULL, w, title, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
            }
            free(w);
            sh4_mem_shutdown(c);
            free(c);
            return 1;
        }
#endif
    }
    maple_init(c);          /* Maple: pad (XInput/keyboard) + VMU ($ILLBLEED_VMU) + Jump Pack on port A */
    aica_init(c);           /* AICA: ARM7 + MANATEE, timers, 64 voices, RTC; host audio ($ILLBLEED_AUDIO=0 off) */
    /* ---- end device init ---- */

    sh4rt_ss_run(c, boot, sub_8C010000);   /* savestate.c: boots, or starts from $ILLBLEED_LOADSTATE */

    fprintf(stderr, "sub_8C010000 returned (r0=0x%08X pr=0x%08X)\n", c->r[0], c->pr);
    sh4_mem_shutdown(c);
    free(c);
    return 0;
}
