/* Bug reports (bugreport.h): F12, Settings > Help, the input-script item
 * `bugreport` or ILLBLEED_BUGREPORT_AT=<vblank>.
 *
 * Emulation thread (bugreport_vblank at the start of pvr_vblank): creates the
 * folder, asks for a save state into it (sh4rt_ss_request: taken at the next
 * safe point and coded and written by the savestate writer thread, as F5
 * does), copies what belongs to the emulation thread (input ring, options,
 * frame-time data, place in the game, display state) and asks pvr_vblank for
 * the presented picture (bugreport_frame).  Then a worker thread writes the
 * PNG, system.txt and the rest, waits for the save state, copies the log
 * last (so it includes the save) and posts the result, which the next
 * vblank shows as a toast.  Nothing is uploaded.
 *
 * Privacy: every text file and the issue URL's values go through
 * bugrep_redact_names (the profile folder in its ANSI and UTF-8 forms, any
 * <drive>\Users\<name> also in MSYS / WSL form, and <root>home\<name>, become
 * %USERPROFILE%; the account and profile names as a folder of another rooted
 * path become %USERNAME%; bugreport.h).  system.txt names no user,
 * computer or device path. */
#include "bugreport.h"
#include "aica.h"
#include "display.h"
#include "hostopt.h"
#include "input_script.h"
#include "picstrip.h"
#include "pvr.h"
#include "replay.h"
#include "rendersel.h"
#include "savestate.h"
#include "qsmeta.h"
#include "gamedesc.h"

/* the program's name in the report: STILLBLEED for Illbleed (as released), another game's own */
static const char *product(void) { return game_text_get()->product; }
/* the report's save states: savestate.ilbstate (0), replay-base.ilbstate (1), with the game's extension */
static const char *sv_name(int base) {
    static char t[2][48];
    snprintf(t[base], sizeof t[base], "%s%s", base ? "replay-base" : "savestate", game_state_ext());
    return t[base];
}
static const char *prodcolon(void) {   /* "STILLBLEED:" (system.txt's version line) */
    static char t[40];
    snprintf(t, sizeof t, "%s:", product());
    return t;
}
#include "sh4interp.h"
#include "sh4rt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t hostprof_session_copy(float **work, float **interval, uint64_t *from_vblank);   /* spg.c */

/* ------------------------------------------------------------------------
 * Input ring: port A as the game saw it, one entry per change
 * ---------------------------------------------------------------------- */
#define IN_RING   65536   /* changes: 10 minutes of a stick moved every vblank, and more */
#define IN_WINDOW 3600    /* vblanks in a report without a replay base: 60 s */
typedef struct { uint64_t v; ins_pad p; } in_ent;
static in_ent g_in[IN_RING];
static uint64_t g_in_n;

static int pad_same(const ins_pad *a, const ins_pad *b) {
    return a->buttons == b->buttons && a->lt == b->lt && a->rt == b->rt && a->x == b->x && a->y == b->y;
}
static int pad_idle(const ins_pad *p) { return !p->buttons && !p->lt && !p->rt && p->x == 0x80 && p->y == 0x80; }

void bugreport_input_feed(uint64_t v, uint32_t buttons, uint8_t lt, uint8_t rt, uint8_t x, uint8_t y) {
    ins_pad p;
    p.buttons = buttons;
    p.lt = lt;
    p.rt = rt;
    p.x = x;
    p.y = y;
    if (g_in_n) {
        in_ent *e = &g_in[(g_in_n - 1) % IN_RING];
        if (pad_same(&e->p, &p)) return;
        if (e->v == v) { e->p = p; return; }   /* several polls in one vblank: the last one wins */
    }
    in_ent *e = &g_in[g_in_n % IN_RING];
    e->v = v;
    e->p = p;
    g_in_n++;
}

/* port A from vblank `from` (the replay base, else IN_WINDOW before) up to
 * `now` as input-script lines (malloc'd); with a base, times count from it
 * (ILLBLEED_LOADSTATE restarts a script's clock at the loaded vblank) */
static char *input_text(uint64_t now, uint64_t base) {
    size_t cap = 4096 + 96 * (size_t)(g_in_n < IN_RING ? g_in_n : IN_RING), n = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    uint64_t from = base ? base : now > IN_WINDOW ? now - IN_WINDOW : 0;
    /* oldest entry of this timeline inside the window (a state load sets the
     * vblank count back: entries before it belong to another timeline) */
    uint64_t first = g_in_n, avail = g_in_n < IN_RING ? g_in_n : IN_RING;
    for (uint64_t k = 0; k < avail; k++) {
        uint64_t i = g_in_n - 1 - k;
        const in_ent *e = &g_in[i % IN_RING];
        if (e->v > now) break;
        if (k && e->v > g_in[(i + 1) % IN_RING].v) break;
        first = i;
        if (e->v <= from) break;
    }
    if (base)
        n += (size_t)snprintf(out + n, cap - n,
            "# %s bug report: controller input (port A) from the state in replay-base%s (vblank %llu)\n"
            "# to the report (vblank %llu, %.1f s later), as the game saw it (after the assists), in the\n"
            "# input-script format (runtime/src/input_script.h):  <time> <buttons> <frames> [x= y= lt= rt=]\n"
            "# Times count from the state's vblank, as ILLBLEED_LOADSTATE=replay-base%s with\n"
            "# ILLBLEED_INPUT_SCRIPT=input.txt starts them; idle stretches have no line, and of several polls\n"
            "# in one vblank the last is shown.  This is for reading: the exact replay is replay.txt\n"
            "# (ILLBLEED_REPLAY=<this folder>), which also has the keys, mouse, right stick and clock.\n",
            product(), game_state_ext(), (unsigned long long)base, (unsigned long long)now, (double)(now - base) / 59.94,
            game_state_ext());
    else
        n += (size_t)snprintf(out + n, cap - n,
            "# %s bug report: controller input (port A) of the last %d s before the report, as the game\n"
            "# saw it, in the input-script format (runtime/src/input_script.h):\n"
            "#   <vblank> <buttons> <frames> [x= y= lt= rt=]\n"
            "# Times are this session's vblank numbers; the report was made at vblank %llu.  Idle stretches\n"
            "# have no line.  The save state in this folder is taken at the END of this input, so the lines\n"
            "# show what was pressed before the problem; replaying them needs a state saved at or before the\n"
            "# first line's vblank (ILLBLEED_INPUT_SCRIPT=input.txt with ILLBLEED_LOADSTATE=<that state>).\n",
            product(), IN_WINDOW / 60, (unsigned long long)now);
    int lines = 0;
    for (uint64_t i = first; i < g_in_n; i++) {
        const in_ent *e = &g_in[i % IN_RING];
        uint64_t start = e->v < from ? from : e->v;
        uint64_t end = i + 1 < g_in_n ? g_in[(i + 1) % IN_RING].v : now + 1;
        if (pad_idle(&e->p) || end <= start) continue;
        char line[256];
        ins_format(line, sizeof line, start - (base ? base : 0), end - start, &e->p);
        if (n + strlen(line) + 2 >= cap) break;
        n += (size_t)snprintf(out + n, cap - n, "%s\n", line);
        lines++;
    }
    if (!lines) snprintf(out + n, cap - n, "# (no input in this window)\n");
    return out;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <shellapi.h>

void overlay_message(const char *msg);   /* overlay.cpp: a toast */

/* ------------------------------------------------------------------------
 * The job: what the emulation thread hands the worker
 * ---------------------------------------------------------------------- */
typedef struct {
    char dir[1024], name[64], why[256], state[1100];   /* why: up to the watchdog's reason */
    SYSTEMTIME when;
    uint64_t vblank;
    double t0;                              /* QPC ms at the start */
    double hold_ms;                         /* emulation thread time spent on the snapshot */
    uint32_t *px;                           /* the picture */
    int w, h;
    char frame_what[96];
    char *input, *settings;
    char ini[1024];
    /* place in the game */
    char where[200];   /* the report's "Where:" (the game's report_where, or its area name) */
    int assists;
    /* frame times */
    float *work, *interval;
    size_t nsum;
    uint64_t sum_from;
    hostprof_frame hist[HOSTPROF_HISTORY];
    int nhist;
    uint64_t underruns, dropped;
    audio_out_detail ad;
    /* display and renderer */
    int dmode, dw, dh, dhz, window;
    char renderer[160], aa[32];
    char presenter[288];             /* pvr_presenter_text: what shows the picture */
    unsigned scale, scale_setting;
    float wide;
    /* for the GitHub issue form (filled by system_text and perf_summary) */
    char os[200], cpu[220], gpu[300], ram[48], perf[400], launcher[64];
    int with_state;                         /* the zip includes the save state (opt-in) */
    /* the picture strip (picstrip.h): frozen at the start, thawed by the worker */
    int strip_n, strip_on;
    double strip_ms;                        /* host time of the report (the strip's clock) */
    /* the replay (replay.h): the tape since the last state on disk */
    replay_snap *tape;
    char tape_why[200];
    int replay_ok;
} bug_job;

static volatile LONG g_requested;
static char g_req_why[256];
static volatile LONG g_busy;                /* from the start of a report until its toast */
static volatile LONG g_done;                /* the worker finished: g_done_msg to show */
static char g_done_msg[1400];
static bug_job *g_job;                      /* waiting for its frame (emulation thread) */
static HANDLE g_worker;
static volatile LONG g_exiting;
static uint64_t g_at = ~0ull;               /* ILLBLEED_BUGREPORT_AT */
static int g_init;

static double br_now_ms(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

void bugreport_request(const char *why) {
    snprintf(g_req_why, sizeof g_req_why, "%s", why ? why : "request");
    InterlockedExchange(&g_requested, 1);
}
int bugreport_busy(void) { return g_busy != 0 || g_requested != 0; }

/* ------------------------------------------------------------------------
 * Files
 * ---------------------------------------------------------------------- */
/* every form of the user's names (USERPROFILE and USERNAME, ANSI and UTF-8;
 * bugreport.h): read on the worker thread for each report */
static const bugrep_names *names(void) {
    static bugrep_names nm;
    bugrep_names_from_env(&nm);
    return &nm;
}

/* text through the redaction into a file; 1 on success */
static int write_redacted(const char *dir, const char *file, const char *text) {
    char path[1200];
    snprintf(path, sizeof path, "%s\\%s", dir, file);
    size_t n = strlen(text), cap = n * 6 + 64;   /* a 2-letter user name grows 5x as %USERNAME% */
    char *r = (char *)malloc(cap);
    if (!r) return 0;
    size_t rn = bugrep_redact_names(text, names(), r, cap);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(r, 1, rn, f) == rn;
    if (f && fclose(f) != 0) ok = 0;
    free(r);
    return ok;
}

static int write_bytes(const char *dir, const char *file, const void *p, size_t n) {
    char path[1200];
    snprintf(path, sizeof path, "%s\\%s", dir, file);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(p, 1, n, f) == n;
    if (f && fclose(f) != 0) ok = 0;
    return ok;
}

/* a growing text buffer */
typedef struct { char *p; size_t n, cap; } sbuf;
static void sb_printf(sbuf *b, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        size_t room = b->cap - b->n;
        va_start(ap, fmt);
        int k = b->p ? vsnprintf(b->p + b->n, room, fmt, ap) : -1;
        va_end(ap);
        if (k >= 0 && (size_t)k < room) { b->n += (size_t)k; return; }
        size_t nc = b->cap ? b->cap * 2 : 4096;
        if (k >= 0 && nc < b->n + (size_t)k + 1) nc = b->n + (size_t)k + 1024;
        char *q = (char *)realloc(b->p, nc);
        if (!q) return;
        b->p = q;
        b->cap = nc;
    }
}

static void mkdirs(const char *path) {
    char t[1024];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; *p; p++) {
        if ((*p == '\\' || *p == '/') && p[-1] != ':') {
            char c = *p;
            *p = 0;
            CreateDirectoryA(t, NULL);
            *p = c;
        }
    }
    CreateDirectoryA(t, NULL);
}

static void br_dir_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *s = strrchr(out, '\\'), *s2 = strrchr(out, '/');
    if (s2 > s) s = s2;
    if (s) *s = 0;
    else snprintf(out, cap, ".");
}

/* where reports go (bugreport.h) */
void bugreport_dir(char *out, size_t cap) {
    const char *e = getenv("ILLBLEED_BUGREPORT_DIR");
    if (e && *e) { snprintf(out, cap, "%s", e); return; }
    char d[1024];
    const char *vmu = getenv("ILLBLEED_VMU");
    if (vmu && *vmu) br_dir_of(vmu, d, sizeof d);
    else {
        char exe[1024];
        DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof exe);
        if (n == 0 || n >= sizeof exe) snprintf(exe, sizeof exe, ".\\x");
        br_dir_of(exe, d, sizeof d);
    }
    snprintf(out, cap, "%s\\bugreports", d);
}

/* ------------------------------------------------------------------------
 * system.txt
 * ---------------------------------------------------------------------- */
static int reg_str(const char *key, const char *val, char *out, DWORD cap) {
    DWORD sz = cap;
    out[0] = 0;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, val, RRF_RT_REG_SZ, NULL, out, &sz) != ERROR_SUCCESS) { out[0] = 0; return 0; }
    return 1;
}
static int reg_dword(const char *key, const char *val, DWORD *out) {
    DWORD sz = sizeof *out;
    return RegGetValueA(HKEY_LOCAL_MACHINE, key, val, RRF_RT_REG_DWORD, NULL, out, &sz) == ERROR_SUCCESS;
}

static void trim_spaces(char *s) {
    char *p = s;
    while (*p == ' ') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
}

static void sys_windows(sbuf *b, bug_job *j) {
    typedef LONG(WINAPI * rtl_fn)(OSVERSIONINFOEXW *);
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    rtl_fn rtl = nt ? (rtl_fn)(void (*)(void))GetProcAddress(nt, "RtlGetVersion") : NULL;
    OSVERSIONINFOEXW vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    if (rtl) rtl(&vi);
    const char *cv = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    char product[128], disp[64], name[160];
    DWORD ubr = 0;
    reg_str(cv, "ProductName", product, sizeof product);
    if (!reg_str(cv, "DisplayVersion", disp, sizeof disp)) reg_str(cv, "ReleaseId", disp, sizeof disp);
    reg_dword(cv, "UBR", &ubr);
    bugrep_windows_name(product, vi.dwBuildNumber, name, sizeof name);
    snprintf(j->os, sizeof j->os, "%s%s%s (build %lu.%lu)", name, disp[0] ? " " : "", disp, (unsigned long)vi.dwBuildNumber, (unsigned long)ubr);
    sb_printf(b, "Windows:     %s%s%s, version %lu.%lu build %lu.%lu%s\n", name, disp[0] ? " " : "", disp,
              (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber,
              (unsigned long)ubr, sizeof(void *) == 8 ? ", 64-bit" : "");
    typedef const char *(*wine_fn)(void);
    wine_fn wine = nt ? (wine_fn)(void (*)(void))GetProcAddress(nt, "wine_get_version") : NULL;
    if (wine) {
        sb_printf(b, "Wine:        %s (Proton / Wine, not Windows)\n", wine());
        size_t l = strlen(j->os);
        snprintf(j->os + l, sizeof j->os - l, " on Wine %s", wine());
    }
}

static void sys_cpu_ram(sbuf *b, bug_job *j) {
    char cpu[160] = "";
    DWORD mhz = 0;
    const char *ck = "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    reg_str(ck, "ProcessorNameString", cpu, sizeof cpu);
    reg_dword(ck, "~MHz", &mhz);
    trim_spaces(cpu);
    int cores = 0, threads = 0, eff[4] = {0, 0, 0, 0}, maxeff = 0;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    uint8_t *buf = len ? (uint8_t *)malloc(len) : NULL;
    if (buf && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
        for (DWORD at = 0; at < len;) {
            PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX p = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + at);
            if (p->Relationship == RelationProcessorCore) {
                cores++;
                for (WORD g = 0; g < p->Processor.GroupCount; g++) {
                    KAFFINITY m = p->Processor.GroupMask[g].Mask;
                    while (m) { threads += (int)(m & 1); m >>= 1; }
                }
                /* EfficiencyClass: the byte after Flags (not in every SDK's headers) */
                int ec = ((const BYTE *)&p->Processor.Flags)[1];
                if (ec >= 0 && ec < 4) eff[ec]++;
                if (ec > maxeff && ec < 4) maxeff = ec;
            }
            if (!p->Size) break;
            at += p->Size;
        }
    }
    free(buf);
    sb_printf(b, "CPU:         %s", cpu[0] ? cpu : "(unknown)");
    if (mhz) sb_printf(b, ", %lu MHz", (unsigned long)mhz);
    sb_printf(b, "\n             %d cores, %d threads", cores, threads);
    if (maxeff > 0) sb_printf(b, " (hybrid: %d performance, %d efficiency cores)", eff[maxeff], cores - eff[maxeff]);
    snprintf(j->cpu, sizeof j->cpu, "%s (%d cores, %d threads)", cpu[0] ? cpu : "unknown", cores, threads);
    sb_printf(b, "\n");
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        char t[32], a[32];
        bugrep_bytes(ms.ullTotalPhys, t, sizeof t);
        bugrep_bytes(ms.ullAvailPhys, a, sizeof a);
        sb_printf(b, "RAM:         %s (%s free at the time of the report)\n", t, a);
        snprintf(j->ram, sizeof j->ram, "%s", t);
    }
}

static void sys_gpu(sbuf *b, bug_job *j) {
    pvr_vk_handles h;
    if (pvr_vk_get_handles(&h) && h.get_instance_proc) {
        PFN_vkGetPhysicalDeviceProperties2 props2 =
            (PFN_vkGetPhysicalDeviceProperties2)(void (*)(void))h.get_instance_proc(h.instance, "vkGetPhysicalDeviceProperties2");
        PFN_vkGetPhysicalDeviceMemoryProperties memp =
            (PFN_vkGetPhysicalDeviceMemoryProperties)(void (*)(void))h.get_instance_proc(h.instance, "vkGetPhysicalDeviceMemoryProperties");
        VkPhysicalDeviceDriverProperties drv;
        memset(&drv, 0, sizeof drv);
        drv.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 pr;
        memset(&pr, 0, sizeof pr);
        pr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        pr.pNext = &drv;
        if (props2) {
            props2((VkPhysicalDevice)h.phys, &pr);
            const VkPhysicalDeviceProperties *p = &pr.properties;
            char dv[48];
            bugrep_vk_driver_version(p->vendorID, p->driverVersion, dv, sizeof dv);
            sb_printf(b, "GPU:         %s (vendor 0x%04X, device 0x%04X)\n", p->deviceName, p->vendorID, p->deviceID);
            int same = !strcmp(drv.driverInfo, dv);
            sb_printf(b, "Driver:      %s %s%s%s%s, Vulkan %u.%u.%u\n", drv.driverName[0] ? drv.driverName : "?",
                      drv.driverInfo[0] ? drv.driverInfo : dv, same || !drv.driverInfo[0] ? "" : " (driver version ",
                      same || !drv.driverInfo[0] ? "" : dv, same || !drv.driverInfo[0] ? "" : ")", VK_API_VERSION_MAJOR(p->apiVersion),
                      VK_API_VERSION_MINOR(p->apiVersion), VK_API_VERSION_PATCH(p->apiVersion));
            snprintf(j->gpu, sizeof j->gpu, "%s, driver %s (%s)", p->deviceName, drv.driverInfo[0] ? drv.driverInfo : dv, drv.driverName[0] ? drv.driverName : "Vulkan");
        }
        if (memp) {
            VkPhysicalDeviceMemoryProperties mp;
            memset(&mp, 0, sizeof mp);
            memp((VkPhysicalDevice)h.phys, &mp);
            uint64_t vram = 0;
            for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
                if ((mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && mp.memoryHeaps[i].size > vram) vram = mp.memoryHeaps[i].size;
            char t[32];
            bugrep_bytes(vram, t, sizeof t);
            sb_printf(b, "VRAM:        %s (largest device-local heap)\n", t);
        }
    } else {
        sb_printf(b, "GPU:         no Vulkan device in use (software renderer)\n");
    }
    sb_printf(b, "Presenter:   %s\n", j->presenter);
    sb_printf(b, "Renderer:    %s", j->renderer);
    if (j->scale) sb_printf(b, ", internal resolution %ux (%s), anti-aliasing %s", j->scale, j->scale_setting ? "set" : "auto", j->aa);
    sb_printf(b, ", aspect %.4f\n", 4.0 / 3.0 * j->wide);
    /* every display adapter Windows knows (laptops: integrated + discrete) */
    char seen[8][128];
    int nseen = 0;
    DISPLAY_DEVICEA dd;
    for (DWORD i = 0; nseen < 8; i++) {
        memset(&dd, 0, sizeof dd);
        dd.cb = sizeof dd;
        if (!EnumDisplayDevicesA(NULL, i, &dd, 0)) break;
        if (dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) continue;
        int dup = 0;
        for (int k = 0; k < nseen; k++) dup |= !strcmp(seen[k], dd.DeviceString);
        if (dup || !dd.DeviceString[0]) continue;
        snprintf(seen[nseen++], sizeof seen[0], "%s", dd.DeviceString);
    }
    for (int k = 0; k < nseen; k++) sb_printf(b, "%s %s\n", k ? "            " : "Adapters:   ", seen[k]);
    if (!j->gpu[0] && nseen) snprintf(j->gpu, sizeof j->gpu, "%s (software renderer: no Vulkan device)", seen[0]);
}

static BOOL CALLBACK monitor_cb(HMONITOR m, HDC dc, LPRECT r, LPARAM lp) {
    (void)dc;
    (void)r;
    sbuf *b = (sbuf *)lp;
    MONITORINFOEXA mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoA(m, (MONITORINFO *)&mi)) return TRUE;
    DEVMODEA dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    DISPLAY_DEVICEA mon;
    memset(&mon, 0, sizeof mon);
    mon.cb = sizeof mon;
    EnumDisplayDevicesA(mi.szDevice, 0, &mon, 0);
    char adapter[128] = "";
    DISPLAY_DEVICEA ad;
    for (DWORD i = 0;; i++) {
        memset(&ad, 0, sizeof ad);
        ad.cb = sizeof ad;
        if (!EnumDisplayDevicesA(NULL, i, &ad, 0)) break;
        if (!strcmp(ad.DeviceName, mi.szDevice)) { snprintf(adapter, sizeof adapter, "%s", ad.DeviceString); break; }
    }
    sb_printf(b, "             %lux%lu at %lu Hz, %lu-bit%s - %s on %s\n", (unsigned long)dm.dmPelsWidth,
              (unsigned long)dm.dmPelsHeight, (unsigned long)dm.dmDisplayFrequency, (unsigned long)dm.dmBitsPerPel,
              (mi.dwFlags & MONITORINFOF_PRIMARY) ? " (primary)" : "", mon.DeviceString[0] ? mon.DeviceString : "monitor",
              adapter[0] ? adapter : "?");
    return TRUE;
}

static void sys_display(sbuf *b, const bug_job *j) {
    sb_printf(b, "Displays:\n");
    EnumDisplayMonitors(NULL, NULL, monitor_cb, (LPARAM)b);
    if (j->window)
        sb_printf(b, "Game:        %s, %dx%d", dm_mode_names[j->dmode >= 0 && j->dmode < 3 ? j->dmode : 0], j->dw, j->dh);
    else
        sb_printf(b, "Game:        headless (no window)");
    if (j->window && j->dhz) sb_printf(b, " at %d Hz", j->dhz);
    sb_printf(b, ", VSync %s\n", g_hostopt.vsync ? "on" : "off");
}

/* XInput's capabilities structure, declared here (no xinput.h dependency) */
typedef struct {
    BYTE type, subtype;
    WORD flags;
    BYTE pad[12];          /* XINPUT_GAMEPAD */
    WORD vib[2];           /* XINPUT_VIBRATION */
} xi_caps;
typedef struct { BYTE type, level; } xi_battery;

static void sys_controllers(sbuf *b) {
    sb_printf(b, "Controllers:\n");
    HMODULE xi = LoadLibraryA("xinput1_4.dll");
    if (!xi) xi = LoadLibraryA("xinput9_1_0.dll");
    typedef DWORD(WINAPI * caps_fn)(DWORD, DWORD, xi_caps *);
    typedef DWORD(WINAPI * bat_fn)(DWORD, BYTE, xi_battery *);
    caps_fn caps = xi ? (caps_fn)(void (*)(void))GetProcAddress(xi, "XInputGetCapabilities") : NULL;
    bat_fn bat = xi ? (bat_fn)(void (*)(void))GetProcAddress(xi, "XInputGetBatteryInformation") : NULL;
    int nxi = 0;
    static const char *const sub[] = {"unknown", "gamepad", "wheel", "arcade stick", "flight stick", "dance pad",
                                      "guitar", "guitar", "drum kit", "?", "?", "guitar (bass)", "?", "?", "?", "?",
                                      "?", "?", "?", "arcade pad"};
    for (DWORD u = 0; caps && u < 4; u++) {
        xi_caps c;
        memset(&c, 0, sizeof c);
        if (caps(u, 0, &c) != ERROR_SUCCESS) continue;
        nxi++;
        const char *s = c.subtype < sizeof sub / sizeof sub[0] ? sub[c.subtype] : "?";
        sb_printf(b, "             XInput slot %lu: %s%s", (unsigned long)u, s, (c.flags & 0x0004) ? ", wireless" : "");
        xi_battery bt;
        if (bat && bat(u, 0, &bt) == ERROR_SUCCESS) {
            static const char *const bty[] = {"disconnected", "wired", "alkaline battery", "NiMH battery"};
            static const char *const lvl[] = {"empty", "low", "medium", "full"};
            if (bt.type >= 2 && bt.type <= 3) sb_printf(b, ", %s %s", bty[bt.type], lvl[bt.level & 3]);
        }
        sb_printf(b, "%s\n", nxi == 1 ? " (the game reads this one: player 1)" : "");
    }
    if (!caps) sb_printf(b, "             XInput not available\n");
    else if (!nxi) sb_printf(b, "             no XInput controller connected\n");
    /* HID game controllers (also those XInput does not see: DualShock,
     * DualSense, Switch Pro, generic pads); names only, no device paths */
    typedef BOOLEAN(WINAPI * hidstr_fn)(HANDLE, PVOID, ULONG);
    HMODULE hid = LoadLibraryA("hid.dll");
    hidstr_fn prod = hid ? (hidstr_fn)(void (*)(void))GetProcAddress(hid, "HidD_GetProductString") : NULL;
    UINT n = 0;
    GetRawInputDeviceList(NULL, &n, sizeof(RAWINPUTDEVICELIST));
    RAWINPUTDEVICELIST *list = n ? (RAWINPUTDEVICELIST *)calloc(n, sizeof *list) : NULL;
    if (list && GetRawInputDeviceList(list, &n, sizeof *list) != (UINT)-1) {
        char seen[16][160];
        int nseen = 0;
        for (UINT i = 0; i < n; i++) {
            if (list[i].dwType != RIM_TYPEHID) continue;
            RID_DEVICE_INFO info;
            memset(&info, 0, sizeof info);
            info.cbSize = sizeof info;
            UINT sz = sizeof info;
            if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICEINFO, &info, &sz) == (UINT)-1) continue;
            if (info.hid.usUsagePage != 1 || (info.hid.usUsage != 4 && info.hid.usUsage != 5 && info.hid.usUsage != 8)) continue;
            char name[512];
            UINT nl = sizeof name;
            if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICENAME, name, &nl) == (UINT)-1) name[0] = 0;
            name[sizeof name - 1] = 0;
            int is_xi = strstr(name, "IG_") != NULL;
            char product[128] = "";
            if (prod && name[0]) {
                HANDLE hd = CreateFileA(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
                if (hd != INVALID_HANDLE_VALUE) {
                    WCHAR w[128];
                    memset(w, 0, sizeof w);
                    if (prod(hd, w, sizeof w - sizeof(WCHAR)))
                        WideCharToMultiByte(CP_UTF8, 0, w, -1, product, (int)sizeof product, NULL, NULL);
                    CloseHandle(hd);
                }
            }
            char line[160];
            snprintf(line, sizeof line, "HID %s %04lX:%04lX %s%s", info.hid.usUsage == 5 ? "gamepad" : info.hid.usUsage == 4 ? "joystick" : "controller",
                     (unsigned long)info.hid.dwVendorId, (unsigned long)info.hid.dwProductId,
                     product[0] ? product : "(no name)", is_xi ? " (XInput)" : " (not XInput: the game does not read it)");
            int dup = 0;
            for (int k = 0; k < nseen; k++) dup |= !strcmp(seen[k], line);
            if (dup || nseen >= 16) continue;
            snprintf(seen[nseen++], sizeof seen[0], "%s", line);
            sb_printf(b, "             %s\n", line);
        }
    }
    free(list);
    sb_printf(b, "             keyboard: always read while the game window has the focus\n");
    if (hid) FreeLibrary(hid);
    if (xi) FreeLibrary(xi);
}

static void sys_audio(sbuf *b, const bug_job *j) {
    const char *e = getenv("ILLBLEED_AUDIO");
    sb_printf(b, "Audio:       %s, target latency %.0f ms, rate adjustment %d ppm, %llu underruns, %llu frames dropped\n",
              j->ad.null_device ? "null device (silent)" : (e && e[0] == '0' && !e[1]) ? "off (ILLBLEED_AUDIO=0)" : "WASAPI shared",
              j->ad.target_ms, (int)j->ad.rate_adj_ppm, (unsigned long long)j->underruns, (unsigned long long)j->dropped);
}

static char *system_text(bug_job *j) {
    sbuf b = {0, 0, 0};
    char exe[1024] = "";
    GetModuleFileNameA(NULL, exe, (DWORD)sizeof exe);
    sb_printf(&b, "%s system information (bug report %s)\n\n", product(), j->name);
    sb_printf(&b, "%-12s %s\n", prodcolon(), stillbleed_build_info);
    sb_printf(&b, "Executable:  %s\n", exe);
    sb_printf(&b, "Build:       %s\n", sh4rt_build_flavor);   /* toolchain, ThinLTO, PGO profile (version.cmake) */
#if defined(__clang__)
    sb_printf(&b, "Compiler:    clang %d.%d.%d%s\n", __clang_major__, __clang_minor__, __clang_patchlevel__,
#if defined(__MINGW32__)
              " (mingw)"
#else
              " (clang-cl)"
#endif
    );
#endif
    sys_windows(&b, j);
    sys_cpu_ram(&b, j);
    sys_gpu(&b, j);
    sys_display(&b, j);
    sys_controllers(&b);
    sys_audio(&b, j);
    return b.p;
}

/* ------------------------------------------------------------------------
 * report.txt
 * ---------------------------------------------------------------------- */
static int cmp_f(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static void perf_summary(sbuf *b, bug_job *j) {
    double field = hostprof_field_ms(), over_pct = 0;
    float sw99 = 0, si99 = 0, simax = 0, rw99 = 0, ri99 = 0;
    uint32_t ur_recent = 0;
    if (j->nsum >= 2) {
        qsort(j->work, j->nsum, sizeof(float), cmp_f);
        qsort(j->interval, j->nsum, sizeof(float), cmp_f);
        sw99 = bugrep_pct(j->work, j->nsum, .99);
        si99 = bugrep_pct(j->interval, j->nsum, .99);
        simax = j->interval[j->nsum - 1];
        sb_printf(b, "This session (%zu vblanks from %llu; the field is %.2f ms):\n", j->nsum, (unsigned long long)j->sum_from, field);
        sb_printf(b, "  work per vblank      p50 %.2f  p95 %.2f  p99 %.2f  max %.2f ms\n", bugrep_pct(j->work, j->nsum, .5),
                  bugrep_pct(j->work, j->nsum, .95), sw99, j->work[j->nsum - 1]);
        sb_printf(b, "  interval (pacing)    p50 %.2f  p95 %.2f  p99 %.2f  max %.2f ms\n", bugrep_pct(j->interval, j->nsum, .5),
                  bugrep_pct(j->interval, j->nsum, .95), si99, simax);
        size_t over = 0;
        for (size_t i = 0; i < j->nsum; i++) over += j->work[i] > field;
        over_pct = 100.0 * (double)over / (double)j->nsum;
        sb_printf(b, "  vblanks over the field budget: %zu (%.2f%%)\n", over, over_pct);
    } else {
        sb_printf(b, "This session: no frame-time data yet.\n");
    }
    if (j->nhist >= 2) {
        float w[HOSTPROF_HISTORY], iv[HOSTPROF_HISTORY];
        double lag = 0;
        for (int i = 0; i < j->nhist; i++) {
            w[i] = j->hist[i].work;
            iv[i] = j->hist[i].interval;
            if (j->hist[i].lag > lag) lag = j->hist[i].lag;
        }
        qsort(w, (size_t)j->nhist, sizeof(float), cmp_f);
        qsort(iv, (size_t)j->nhist, sizeof(float), cmp_f);
        ur_recent = j->hist[j->nhist - 1].underruns - j->hist[0].underruns;
        rw99 = bugrep_pct(w, (size_t)j->nhist, .99);
        ri99 = bugrep_pct(iv, (size_t)j->nhist, .99);
        sb_printf(b, "Last %d vblanks (%.1f s) before the report:\n", j->nhist, j->nhist / 59.94);
        sb_printf(b, "  work p50 %.2f  p99 %.2f  max %.2f ms; interval p50 %.2f  p99 %.2f  max %.2f ms; "
                     "up to %.1f ms behind real time\n",
                  bugrep_pct(w, (size_t)j->nhist, .5), rw99, w[j->nhist - 1], bugrep_pct(iv, (size_t)j->nhist, .5), ri99,
                  iv[j->nhist - 1], lag);
        sb_printf(b, "  audio underruns in this window: %u\n", ur_recent);
    }
    sb_printf(b, "Audio underruns since start: %llu (frames dropped: %llu; target latency now %.0f ms)\n",
              (unsigned long long)j->underruns, (unsigned long long)j->dropped, j->ad.target_ms);
    sb_printf(b, "(Speed problems show as work over the field budget; sync problems as intervals far from the field\n"
                 " with normal work, or underruns with low work.  log.txt has the [frametime], [audio] and [aica] lines.)\n");
    snprintf(j->perf, sizeof j->perf,
             "session: work p99 %.2f ms, interval p99 %.2f / max %.2f ms, %.2f%% of vblanks over the %.2f ms field; "
             "last %.0f s: work p99 %.2f, interval p99 %.2f ms, %u underruns; underruns since start %llu",
             sw99, si99, simax, over_pct, field, j->nhist / 59.94, rw99, ri99, ur_recent, (unsigned long long)j->underruns);
}

static char *report_text(bug_job *j, const char *files, int state_ok, int state_in_zip, const char *log_note) {
    sbuf b = {0, 0, 0};
    const SYSTEMTIME *t = &j->when;
    sb_printf(&b, "%s bug report\n%.*s\n\n", product(), (int)strlen(product()) + 11, "=========================");
    {   /* the GitHub issue form only for a game with a tracker (gamedesc.h issue_repo) */
        char req[600];
        bugrep_report_request(game_text_get()->issue_repo != NULL, j->name, req, sizeof req);
        sb_printf(&b, "%s", req);
    }
    sb_printf(&b, "1. What happened?\n\n\n\n");
    sb_printf(&b, "2. What did you expect to happen?\n\n\n\n");
    sb_printf(&b, "3. Can you make it happen again? (always / sometimes / once) If so, how?\n\n\n\n");
    sb_printf(&b, "-----------------------------------------------------------------------------\n");
    sb_printf(&b, "Created:     %04d-%02d-%02d %02d:%02d:%02d (local time), from %s\n", t->wYear, t->wMonth, t->wDay, t->wHour,
              t->wMinute, t->wSecond, j->why);
    sb_printf(&b, "Version:     %s\n", stillbleed_build_info);
    if (j->launcher[0]) sb_printf(&b, "Launcher:    %s\n", j->launcher);
    sb_printf(&b, "Play time:   vblank %llu (%.1f min of game time since start or since the loaded state's start)\n",
              (unsigned long long)j->vblank, (double)j->vblank / 59.94 / 60.0);
    sb_printf(&b, "Where:       %s\n", j->where[0] ? j->where : "not known");
    sb_printf(&b, "Preset:      %s%s\n", hostopt_preset_names[g_hostopt.preset >= 0 && g_hostopt.preset < 3 ? g_hostopt.preset : 2],
              j->assists ? " (assists on)" : "");
    sb_printf(&b, "Developer:   developer mode %s (%s)\n", hostopt_developer() ? "on" : "off", hostopt_developer_source());
    sb_printf(&b, "Picture:     %s; shown with %s\n", j->frame_what, j->presenter);
    const char *xt = game_state_ext();
    if (!state_ok)
        sb_printf(&b, "Save state:  NOT written (no safe point was reached in time; the rest of the report is complete)\n");
    else if (state_in_zip == 2)
        sb_printf(&b, "Save state:  savestate%s and replay-base%s, also in the zip (you chose to include them:\n"
                      "             they hold the game's memory, so send the zip privately, never attach it to a public issue)\n", xt, xt);
    else if (state_in_zip)
        sb_printf(&b, "Save state:  savestate%s, also in the zip (you chose to include it: it holds the game's memory,\n"
                      "             so send the zip privately, never attach it to a public issue)%s%s%s\n", xt,
                  j->replay_ok ? ";\n             replay-base" : "", j->replay_ok ? xt : "",
                  j->replay_ok ? " in this folder only (both would exceed 25 MB)" : "");
    else
        sb_printf(&b, "Save state:  savestate%s%s%s, in this folder only: not in the zip%s (it holds the game's memory;\n"
                      "             to include it, tick \"Include a save state\" in Settings > Help and report again)\n",
                  xt, j->replay_ok ? " and replay-base" : "", j->replay_ok ? xt : "", j->with_state ? " because the zip would exceed 25 MB" : "");
    if (j->replay_ok)
        sb_printf(&b, "Replay:      from a save state (on disk, or one the game keeps in memory every minute) to the report:\n             replay-base%s and replay.txt\n"
                      "             (ILLBLEED_REPLAY=<this folder> plays it; developers' tool)\n", xt);
    else
        sb_printf(&b, "Replay:      none (%s)\n", j->tape_why[0] ? j->tape_why : "no tape");
    sb_printf(&b, "Log:         %s\n\n", log_note);
    perf_summary(&b, j);
    sb_printf(&b, "\nFiles:\n%s", files);
    sb_printf(&b, "\nPrivacy: paths have your user folder replaced by %%USERPROFILE%%.  Nothing was sent anywhere.\n");
    return b.p;
}


/* ------------------------------------------------------------------------
 * The log: the game's error output, when it goes to a file
 * ---------------------------------------------------------------------- */
#define LOG_HEAD (1u << 20)        /* a very long log: the first MiB ... */
#define LOG_TAIL (16u << 20)       /* ... and the last 16 MiB (the zip stays under 25 MB) */

static int copy_log(const char *dir, char *note, size_t ncap) {
    WCHAR wpath[1024];
    const char *lp = sh4rt_log_path();   /* logfile.c: the session log (saves\log.txt or $ILLBLEED_LOG) */
    HANDLE eh = GetStdHandle(STD_ERROR_HANDLE);
    fflush(stderr);   /* stderr is fully buffered: also with ILLBLEED_LOG=0 and "2> file" (N9) */
    if (lp) {
        Sleep(50);                       /* the tee thread copies the last lines */
        if (!MultiByteToWideChar(CP_ACP, 0, lp, -1, wpath, 1024)) {
            snprintf(note, ncap, "not included: the log file's path is unknown");
            return 0;
        }
    } else if (!eh || eh == INVALID_HANDLE_VALUE || GetFileType(eh) != FILE_TYPE_DISK) {
        snprintf(note, ncap, "not included: there is no log file this session (turned off?)");
        const char *t = "There was no log file in this session (it was turned off), so there is no log to copy.\n"
                        "Start the game the usual way and make the report again.\n";
        write_bytes(dir, "log.txt", t, strlen(t));
        return 0;
    } else {
        DWORD n = GetFinalPathNameByHandleW(eh, wpath, 1024, FILE_NAME_NORMALIZED);
        if (!n || n >= 1024) { snprintf(note, ncap, "not included: the log file's path is unknown"); return 0; }
    }
    HANDLE f = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        snprintf(note, ncap, "not included: the log file cannot be opened for reading (error %lu)", (unsigned long)GetLastError());
        return 0;
    }
    LARGE_INTEGER sz;
    GetFileSizeEx(f, &sz);
    uint64_t size = (uint64_t)sz.QuadPart;
    int cut = size > (uint64_t)LOG_HEAD + LOG_TAIL;
    size_t want = cut ? LOG_HEAD + LOG_TAIL : (size_t)size;
    char *buf = (char *)malloc(want + 256);
    if (!buf) { CloseHandle(f); snprintf(note, ncap, "not included: out of memory"); return 0; }
    size_t got = 0;
    DWORD r;
    size_t part1 = cut ? LOG_HEAD : want;
    while (got < part1 && ReadFile(f, buf + got, (DWORD)(part1 - got > (1u << 24) ? (1u << 24) : part1 - got), &r, NULL) && r) got += r;
    if (cut) {
        /* both cuts at a line (review round 2 N10): a cut inside a path
         * leaves a fragment with the user name that redaction cannot see */
        size_t h = got;
        while (h > 0 && buf[h - 1] != '\n') h--;
        if (h) got = h;
        static const char gap[] = "\n[bugreport] ... (log shortened: the middle is left out) ...\n";
        memcpy(buf + got, gap, sizeof gap - 1);
        got += sizeof gap - 1;
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)(size - LOG_TAIL);
        SetFilePointerEx(f, at, NULL, FILE_BEGIN);
        size_t t0 = got, end = got + LOG_TAIL;
        while (got < end && ReadFile(f, buf + got, (DWORD)(end - got > (1u << 24) ? (1u << 24) : end - got), &r, NULL) && r) got += r;
        char *nl = (char *)memchr(buf + t0, '\n', got - t0);
        size_t skip = nl ? (size_t)(nl + 1 - (buf + t0)) : got - t0;
        memmove(buf + t0, buf + t0 + skip, got - t0 - skip);
        got -= skip;
    }
    CloseHandle(f);
    /* NULs (a file the writer pre-extended) would end the text early */
    for (size_t i = 0; i < got; i++)
        if (!buf[i]) buf[i] = ' ';
    buf[got] = 0;
    int ok = write_redacted(dir, "log.txt", buf);
    free(buf);
    char sizes[32];
    bugrep_bytes(size, sizes, sizeof sizes);
    snprintf(note, ncap, "log.txt, the session log up to the report (%s%s)", sizes, cut ? ", shortened in the middle" : "");
    return ok;
}

/* ------------------------------------------------------------------------
 * The worker
 * ---------------------------------------------------------------------- */
static int file_exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static char *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *t = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len >= 0 && (t = (char *)malloc((size_t)len + 1)) != NULL) {
            *n = fread(t, 1, (size_t)len, f);
            t[*n] = 0;
        }
    }
    fclose(f);
    return t;
}

/* <folder>.zip next to the folder: every file of the report, the save
 * states only with `with_state` (1: the report's, 2: also the replay's
 * base); returns the zip's size (0: not written) */
static size_t make_zip(const bug_job *j, const char *zip, int with_state) {
    const char *const nst = sv_name(0), *const nbase = sv_name(1);
    const struct { const char *name; int deflate; } k[] = {
        {"report.txt", 1}, {"system.txt", 1}, {"settings.txt", 1}, {game_ini_name(), 1}, {"input.txt", 1},
        {"log.txt", 1}, {"setup.log", 1}, {"screenshot.png", 0}, {"strip.png", 0}, {"strip.txt", 1},
        {"replay.txt", 1}, {nst, 1}, {nbase, 1}};
    enum { NK = sizeof k / sizeof k[0] };
    bugrep_zip_entry e[NK];
    char *data[NK];
    char names[NK][96];
    int n = 0;
    for (int i = 0; i < NK; i++) {
        if (!strcmp(k[i].name, nst) && with_state < 1) continue;
        if (!strcmp(k[i].name, nbase) && with_state < 2) continue;
        char path[1200];
        snprintf(path, sizeof path, "%s\\%s", j->dir, k[i].name);
        size_t len = 0;
        char *t = read_all(path, &len);
        if (!t) continue;
        data[n] = t;
        snprintf(names[n], sizeof names[n], "%s/%s", j->name, k[i].name);   /* unpacks into a folder of the report's name */
        e[n].name = names[n];
        e[n].data = t;
        e[n].size = len;
        e[n].deflate = k[i].deflate;
        n++;
    }
    size_t zn = 0;
    uint8_t *z = n ? bugrep_zip(e, n, j->when.wYear, j->when.wMonth, j->when.wDay, j->when.wHour, j->when.wMinute,
                                j->when.wSecond, &zn) : NULL;
    for (int i = 0; i < n; i++) free(data[i]);
    if (!z) return 0;
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp", zip);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(z, 1, zn, f) == zn;
    if (f && fclose(f) != 0) ok = 0;
    free(z);
    if (ok) ok = MoveFileExA(tmp, zip, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) { DeleteFileA(tmp); return 0; }
    return zn;
}

static char g_done_zip[1100], g_done_url[BUGREP_URL_MAX + 64];
static char g_last_zip[1100], g_last_url[BUGREP_URL_MAX + 64];
static int g_have_last;

static DWORD WINAPI br_worker(LPVOID arg) {
    bug_job *j = (bug_job *)arg;
    sbuf files = {0, 0, 0};
    int fails = 0;
    char why_fail[256] = "";
#define NOTE_FILE(ok, file, what) do { \
        if (ok) sb_printf(&files, "  %-19s %s\n", file, what); \
        else { fails++; if (!why_fail[0]) snprintf(why_fail, sizeof why_fail, "cannot write %s", file); \
               sb_printf(&files, "  %-19s NOT WRITTEN\n", file); } } while (0)
    /* screenshot */
    if (j->px && j->w > 0 && j->h > 0) {
        size_t pn = 0;
        uint8_t *png = bugrep_png(j->px, j->w, j->h, &pn);
        char what[96];
        snprintf(what, sizeof what, "the last presented picture, %dx%d", j->w, j->h);
        NOTE_FILE(png && write_bytes(j->dir, "screenshot.png", png, pn), "screenshot.png", what);
        free(png);
    } else {
        sb_printf(&files, "  %-19s none (video off at the time of the report)\n", "screenshot.png");
    }
    free(j->px);
    j->px = NULL;
    /* the picture strip (picstrip.h): the frozen ring as a contact sheet and
     * its index, then the ring runs again */
    double tstrip = br_now_ms();
    if (j->strip_on) {
        picstrip_snap s;
        if (picstrip_snapshot(&s)) {
            int sw = 0, sh = 0;
            uint32_t *sheet = picstrip_sheet(&s, PICSTRIP_COLS, &sw, &sh);
            size_t pn = 0;
            uint8_t *png = sheet ? bugrep_png(sheet, sw, sh, &pn) : NULL;
            char what[160];
            snprintf(what, sizeof what, "the last %d pictures shown (%.1f s), %d across, oldest first", s.n,
                     (s.meta[s.n - 1].host_ms - s.meta[0].host_ms) / 1000.0, s.n < PICSTRIP_COLS ? s.n : PICSTRIP_COLS);
            NOTE_FILE(png && write_bytes(j->dir, "strip.png", png, pn), "strip.png", what);
            free(png);
            free(sheet);
            char *idx = picstrip_index_text(&s, PICSTRIP_COLS, product(), j->vblank, j->strip_ms);
            NOTE_FILE(idx && write_redacted(j->dir, "strip.txt", idx), "strip.txt",
                      "each picture's time, guest vblank and render number (did the game draw it?)");
            free(idx);
        } else {
            sb_printf(&files, "  %-19s none: no picture was shown yet\n", "strip.png");
        }
        picstrip_thaw();
    } else {
        sb_printf(&files, "  %-19s none: the picture strip is off (Settings > Help)\n", "strip.png");
    }
    double strip_ms = br_now_ms() - tstrip;
    /* the replay (replay.h): the last state on disk, if it is still the one
     * the tape starts from (same vblank and cycles), copied, and the tape */
    double trep = br_now_ms();
    int replay_ok = 0;
    if (j->tape) {
        uint64_t bv = 0, bc = 0, fv = 0, fc = 0;
        const char *bp = replay_snap_base(j->tape, &bv, &bc);
        char dst[1200];
        snprintf(dst, sizeof dst, "%s\\%s", j->dir, sv_name(1));
        void *snap = replay_snap_snapshot(j->tape);
        if (snap && !sh4rt_ss_roll_write(snap, dst)) {   /* a snapshot kept in memory (savestate.h): coded and written
                                                          * here, off the emulation thread */
            snprintf(j->tape_why, sizeof j->tape_why, "the snapshot in memory could not be written");
        } else if (!snap && (!sh4rt_ss_peek(bp, &fv, &fc) || fv != bv || fc != bc)) {
            snprintf(j->tape_why, sizeof j->tape_why, "the last state saved or loaded (vblank %llu) is no longer in its file",
                     (unsigned long long)bv);
        } else if (!snap && !CopyFileA(bp, dst, FALSE)) {
            snprintf(j->tape_why, sizeof j->tape_why, "the last state could not be copied (error %lu)", (unsigned long)GetLastError());
        } else {
            char *tape = replay_snap_text(j->tape, product());
            replay_ok = tape && write_bytes(j->dir, "replay.txt", tape, strlen(tape));
            free(tape);
            if (!replay_ok) {
                DeleteFileA(dst);
                snprintf(j->tape_why, sizeof j->tape_why, "cannot write replay.txt");
            }
        }
        if (replay_ok) {
            char what[200];
            snprintf(what, sizeof what, "%s before the report (%.1f s before it), where the replay starts",
                     snap ? "a state the game kept in memory" : "the last save state", (double)(j->vblank - bv) / 59.94);
            sb_printf(&files, "  %-19s %s\n", sv_name(1), what);
            snprintf(what, sizeof what, "the input from that state to the report, to play it again (%llu changes)",
                     (unsigned long long)replay_snap_changes(j->tape));
            sb_printf(&files, "  %-19s %s\n", "replay.txt", what);
        }
        replay_snap_free(j->tape);
        j->tape = NULL;
    }
    if (!replay_ok) sb_printf(&files, "  %-19s none: %s\n", "replay.txt", j->tape_why[0] ? j->tape_why : "no tape");
    j->replay_ok = replay_ok;
    double rep_ms = br_now_ms() - trep;
    /* input, settings */
    NOTE_FILE(j->input && write_redacted(j->dir, "input.txt", j->input), "input.txt",
              replay_ok ? "the controller input from that state to the report (input-script format)"
                        : "the last 60 s of controller input (input-script format)");
    NOTE_FILE(j->settings && write_redacted(j->dir, "settings.txt", j->settings), "settings.txt",
              "the options in effect, the preset, ILLBLEED_* variables");
    if (j->ini[0] && file_exists(j->ini)) {
        size_t n = 0;
        char *t = read_all(j->ini, &n);
        if (t && n > (1u << 20)) t[1u << 20] = 0;
        NOTE_FILE(t && write_redacted(j->dir, game_ini_name(), t), game_ini_name(), "a copy of the settings file");
        free(t);
    }
    /* system */
    double ts = br_now_ms();
    char *sys = system_text(j);
    NOTE_FILE(sys && write_redacted(j->dir, "system.txt", sys), "system.txt", "Windows, CPU, RAM, GPU and driver, displays, controllers");
    free(sys);
    double sys_ms = br_now_ms() - ts;
    /* the save state: written by the savestate writer thread at the next safe point */
    int state_ok = 0;
    /* up to 2.5 s (the queued save gives up after 2.5 s too: savestate.c); a
     * report without a state is fine, a minute-long wait is not (D2 build 2:
     * 61 s when no safe point came) */
    for (int i = 0; j->state[0] && i < 50; i++) {
        if (file_exists(j->state)) { state_ok = 1; break; }
        if (g_exiting && i > 6) break;   /* closing: 0.35 s (was i > 60, never true inside i < 50: code review D2-1 L6) */
        Sleep(50);
    }
    if (state_ok) sb_printf(&files, "  %-19s a save state at the moment of the report (in the zip only if you opted in)\n", sv_name(0));
    else if (!sh4rt_ss_available()) sb_printf(&files, "  %-19s none: no state for this game (it has no save-state safe points yet)\n", sv_name(0));
    else sb_printf(&files, "  %-19s NOT WRITTEN (no safe point within 2.5 s)\n", sv_name(0));
    /* the log last: it then has the save state's line */
    char log_note[320];
    int log_ok = copy_log(j->dir, log_note, sizeof log_note);
    sb_printf(&files, "  %-19s %s\n", "log.txt", log_ok ? "the session log up to the report" : "see the Log line above");
    /* the untranslated code the interpreter ran (interp.c): the entries this
     * build is missing, also from earlier sessions; the last 256 KB */
    {
        const char *ip = sh4_interp_log_path();
        if (!ip) ip = getenv("ILLBLEED_INTERP_LOG");
        if (!ip || !*ip) ip = "interp_entries.txt";
        size_t in = 0;
        char *it = file_exists(ip) ? read_all(ip, &in) : NULL;
        if (it) {
            const char *s = it;
            if (in > (256u << 10)) {
                const char *nl = strchr(it + in - (256u << 10), '\n');
                s = nl ? nl + 1 : it + in;
            }
            NOTE_FILE(write_redacted(j->dir, "interp_entries.txt", s), "interp_entries.txt",
                      "code this build had no translation for (interpreted)");
            free(it);
        } else {
            sb_printf(&files, "  %-19s none: no untranslated code has run\n", "interp_entries.txt");
        }
    }
    /* the installer's log (review H3): logs\setup.log beside the exe of an
     * installed game.  Redacted when the installer wrote it, and again here
     * (an older installer wrote it as is); the last 1 MB. */
    {
        char exe[1024], sl[1100];
        DWORD en = GetModuleFileNameA(NULL, exe, (DWORD)sizeof exe);
        char *slash = en && en < sizeof exe ? strrchr(exe, '\\') : NULL;
        if (slash) {
            *slash = 0;
            snprintf(sl, sizeof sl, "%s\\logs\\setup.log", exe);
            size_t sn = 0;
            char *st = file_exists(sl) ? read_all(sl, &sn) : NULL;
            if (st) {
                const char *s = st;
                if (sn > (1u << 20)) {   /* the last 1 MB from a line start (N10) */
                    const char *nl = strchr(st + sn - (1u << 20), '\n');
                    s = nl ? nl + 1 : st + sn;
                }
                NOTE_FILE(write_redacted(j->dir, "setup.log", s), "setup.log", "the installer's log (how this game was built)");
                free(st);
            }
        }
    }
    sb_printf(&files, "  %-19s this file\n", "report.txt");
    /* report.txt and the zip; with the state opted in but too big for a
     * GitHub attachment, both again without it */
    char zip[1100];
    snprintf(zip, sizeof zip, "%s.zip", j->dir);
    int in_zip = j->with_state && state_ok ? (j->replay_ok ? 2 : 1) : 0, rep_ok = 0;
    size_t zn = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        char *rep = report_text(j, files.p ? files.p : "", state_ok, in_zip, log_note);
        rep_ok = rep && write_redacted(j->dir, "report.txt", rep);
        free(rep);
        zn = make_zip(j, zip, in_zip);
        if (!in_zip || (zn && zn <= BUGREP_ZIP_MAX)) break;
        fprintf(stderr, "[bugreport] the zip with %s is %.1f MB, over %s25 MB: made again %s\n",
                in_zip == 2 ? "both save states" : "the save state", zn / 1e6,
                game_text_get()->issue_repo ? "GitHub's " : "",   /* no GitHub for a game without a tracker */
                in_zip == 2 ? "with the report's state only" : "without it");
        in_zip--;
    }
    if (!rep_ok) { fails++; if (!why_fail[0]) snprintf(why_fail, sizeof why_fail, "cannot write report.txt"); }
    if (!zn) { fails++; if (!why_fail[0]) snprintf(why_fail, sizeof why_fail, "cannot write the zip"); }
    free(files.p);
    /* the prefilled GitHub issue (opened only by the player's click) */
    bugrep_kv kv[] = {{"version", stillbleed_version}, {"launcher", j->launcher}, {"os", j->os}, {"cpu", j->cpu},
                      {"gpu", j->gpu}, {"ram", j->ram}, {"performance", j->perf}};
    /* the values go into a URL the player may open: redacted as the files
     * are (STILLBLEED_LAUNCHER can be a path) */
    static char kv_red[sizeof kv / sizeof kv[0]][1024];
    for (size_t i = 0; i < sizeof kv / sizeof kv[0]; i++) {
        bugrep_redact_names(kv[i].value ? kv[i].value : "", names(), kv_red[i], sizeof kv_red[i]);
        kv[i].value = kv_red[i];
    }
    /* a game with a public tracker (STILLBLEED's); another game's report is sent as its README says */
    if (game_text_get()->issue_repo)
        bugrep_issue_url(game_text_get()->issue_repo, kv, (int)(sizeof kv / sizeof kv[0]), g_done_url, sizeof g_done_url);
    else
        g_done_url[0] = 0;
    snprintf(g_done_zip, sizeof g_done_zip, "%s", zn ? zip : j->dir);
    double total = br_now_ms() - j->t0;
    fprintf(stderr, "[bugreport] %s %s: state %s (%s the zip), log %s, zip %.2f MB, %d file error(s); %.0f ms in all, "
                    "%.1f ms holding the emulation (system queries %.0f ms, picture strip %d frames %.0f ms, replay %s %.0f ms)\n",
            rep_ok && !fails ? "saved" : "INCOMPLETE", j->dir, state_ok ? "ok" : "missing", in_zip ? "in" : "not in",
            log_ok ? "ok" : "missing", zn / 1e6, fails, total, j->hold_ms, sys_ms, j->strip_n, strip_ms,
            j->replay_ok ? "ok" : "none", rep_ms);
    if (rep_ok && !fails)
        snprintf(g_done_msg, sizeof g_done_msg, "Bug report saved: %s (%s). %s", zip,
                 in_zip ? "with the save state: send it privately" : "save state not included",
                 g_done_url[0] ? "F1 > Help: Open a bug report on GitHub" : "Send this zip as README.md describes");
    else
        snprintf(g_done_msg, sizeof g_done_msg, "Bug report failed: %s (%s)", why_fail[0] ? why_fail : "unknown error", j->dir);
    free(j->input);
    free(j->settings);
    free(j->work);
    free(j->interval);
    free(j);
    InterlockedExchange(&g_done, 1);
    return 0;
#undef NOTE_FILE
}

static void at_exit(void) {
    InterlockedExchange(&g_exiting, 1);
    if (g_worker) {
        WaitForSingleObject(g_worker, 15000);
        CloseHandle(g_worker);
        g_worker = NULL;
    }
}

/* ------------------------------------------------------------------------
 * Emulation thread
 * ---------------------------------------------------------------------- */
static void fail_now(const char *msg) {
    fprintf(stderr, "[bugreport] failed: %s\n", msg);
    char m[1200];
    snprintf(m, sizeof m, "Bug report failed: %s", msg);
    overlay_message(m);
    InterlockedExchange(&g_busy, 0);
}

static void env_settings(sbuf *b) {
    sb_printf(b, "\n# ILLBLEED_* environment variables of this session\n");
    int any = 0;
    LPCH env = GetEnvironmentStringsA();
    for (LPCH p = env; p && *p; p += strlen(p) + 1)
        if (!_strnicmp(p, "ILLBLEED_", 9)) { sb_printf(b, "#   %s\n", p); any = 1; }
    if (env) FreeEnvironmentStringsA(env);
    if (!any) sb_printf(b, "#   (none)\n");
}

static int start_job(sh4_ctx *c, uint64_t vblank) {
    double t0 = br_now_ms();
    bug_job *j = (bug_job *)calloc(1, sizeof *j);
    if (!j) { fail_now("out of memory"); return 0; }
    j->t0 = t0;
    j->vblank = vblank;
    snprintf(j->why, sizeof j->why, "%s", g_req_why);
    GetLocalTime(&j->when);
    bugrep_folder_name(j->when.wYear, j->when.wMonth, j->when.wDay, j->when.wHour, j->when.wMinute, j->when.wSecond, j->name,
                       sizeof j->name);
    if (strcmp(game_zip_prefix(), "STILLBLEED")) {   /* <the release's name>-report-..., not STILLBLEED-report-... */
        char t[sizeof j->name];
        snprintf(t, sizeof t, "%s%s", game_zip_prefix(), j->name + strlen("STILLBLEED"));
        snprintf(j->name, sizeof j->name, "%s", t);
    }
    char base[1024];
    bugreport_dir(base, sizeof base);
    mkdirs(base);
    snprintf(j->dir, sizeof j->dir, "%s\\%s", base, j->name);
    char name0[sizeof j->name];
    snprintf(name0, sizeof name0, "%s", j->name);
    for (int k = 2; file_exists(j->dir) && k < 100; k++) {   /* two reports in one second: -2, -3, ... */
        char nm[sizeof j->name + 8];
        snprintf(nm, sizeof nm, "%s-%d", name0, k);
        snprintf(j->name, sizeof j->name, "%s", nm);
        snprintf(j->dir, sizeof j->dir, "%s\\%s", base, j->name);
    }
    if (!CreateDirectoryA(j->dir, NULL)) {
        char m[1200];
        snprintf(m, sizeof m, "cannot create %s (error %lu)", j->dir, (unsigned long)GetLastError());
        free(j);
        fail_now(m);
        return 0;
    }
    /* the save state, as F5 takes it (the writer thread codes and writes it) */
    snprintf(j->state, sizeof j->state, "%s\\%s", j->dir, sv_name(0));
    if (!sh4rt_ss_save_queued(j->state)) j->state[0] = 0;   /* a queue of its own: F5 / F9 cannot replace it */
    /* the emulation thread's data */
    j->tape = replay_snap_take(vblank, j->tape_why, sizeof j->tape_why);
    uint64_t base_v = 0, base_cyc = 0;
    if (j->tape) replay_snap_base(j->tape, &base_v, &base_cyc);
    j->input = input_text(vblank, base_v);
    size_t scap = 16384;
    j->settings = (char *)malloc(scap);
    if (j->settings) {
        sbuf sb = {0, 0, 0};
        const char *ini = hostopt_ini_path();
        snprintf(j->ini, sizeof j->ini, "%s", ini);
        sb_printf(&sb, "# %s options in effect at the time of the report (%s format)\n"
                       "# preset: %s; settings file: %s\n", product(), game_ini_name(), hostopt_preset_names[g_hostopt.preset >= 0 && g_hostopt.preset < 3 ? g_hostopt.preset : 2],
                  ini[0] ? ini : "none (ILLBLEED_INI=none)");
        hostopt_format_active(j->settings, scap);
        sb_printf(&sb, "%s", j->settings);
        env_settings(&sb);
        free(j->settings);
        j->settings = sb.p;
    }
    /* where the player is, as the game knows it (gamedesc.h report_where);
     * another game: its area name only (Illbleed's stage, position and
     * camera were read for every game: code review D-6) */
    if (c && c->ram) {
        if (game_ops()->report_where) {
            game_ops()->report_where(c, j->where, sizeof j->where);
        } else {
            char area[64] = "";
            game_area_name(c, area, sizeof area);
            if (area[0]) snprintf(j->where, sizeof j->where, "area %s (no position for this game)", area);
        }
    }
    j->assists = hostopt_assists_on();
    j->nsum = hostprof_session_copy(&j->work, &j->interval, &j->sum_from);
    j->nhist = hostprof_history(j->hist, HOSTPROF_HISTORY);
    uint32_t fill = 0;
    audio_out_stats(&j->underruns, &j->dropped, &fill);
    audio_out_info(&j->ad);
    j->window = !sh4rt_headless();
    j->dmode = display_current(&j->dw, &j->dh, &j->dhz);
    pvr_vk_handles vh;
    if (pvr_renderer_is_vulkan() && pvr_vk_get_handles(&vh)) {
        snprintf(j->renderer, sizeof j->renderer, "Vulkan (%s)", pvr_vk_device_name());
        j->scale = pvr_vk_scale();
        j->scale_setting = pvr_vk_scale_setting();
        snprintf(j->aa, sizeof j->aa, "%s", pvr_vk_aa_status());
    } else {
        snprintf(j->renderer, sizeof j->renderer, "%s", rsel_why_text(pvr_renderer_why()));
    }
    snprintf(j->presenter, sizeof j->presenter, "%s", pvr_presenter_text());
    j->wide = pvr_wide_factor();
    j->with_state = g_hostopt.bugreport_state != 0;
    const char *la = getenv("STILLBLEED_LAUNCHER");   /* set by a launcher (RecompLauncher, Quiver) */
    snprintf(j->launcher, sizeof j->launcher, "%s", la && *la ? la : "");
    /* the picture strip stops here: its last frames are the ones before the report */
    j->strip_ms = br_now_ms();
    j->strip_on = picstrip_on();
    j->strip_n = j->strip_on ? picstrip_freeze() : 0;
    j->hold_ms = br_now_ms() - t0;
    g_job = j;
    fprintf(stderr, "[bugreport] %s at vblank %llu: writing %s\n", j->why, (unsigned long long)vblank, j->dir);
    overlay_message("Creating a bug report...");
    return 1;
}

int bugreport_vblank(sh4_ctx *c, uint64_t vblank) {
    if (!g_init) {
        g_init = 1;
        const char *e = getenv("ILLBLEED_BUGREPORT_AT");
        if (e && *e) g_at = strtoull(e, NULL, 10);
    }
    if (g_done) {   /* the worker finished: its toast */
        InterlockedExchange(&g_done, 0);
        if (g_worker) { CloseHandle(g_worker); g_worker = NULL; }
        memcpy(g_last_zip, g_done_zip, sizeof g_last_zip);
        memcpy(g_last_url, g_done_url, sizeof g_last_url);
        g_have_last = 1;
        overlay_message(g_done_msg);
        InterlockedExchange(&g_busy, 0);
    }
    if (vblank >= g_at) {
        g_at = ~0ull;
        bugreport_request("ILLBLEED_BUGREPORT_AT");
    }
    if (g_job) return 1;   /* still waiting for its frame (should not happen: the same vblank delivers it) */
    if (!g_requested) return 0;
    if (g_busy) {
        InterlockedExchange(&g_requested, 0);
        overlay_message("A bug report is still being written: wait for it, then try again");
        return 0;
    }
    {   /* a quick save / load waits for its safe point: the report after it,
         * but never more than 2 s (a request that cannot be served, as F9 in
         * a D2 build without safe points did, held F12 back for good) */
        static uint64_t wait_from = ~0ull;
        if (sh4rt_ss_pending()) {
            if (wait_from == ~0ull) wait_from = vblank;
            if (vblank - wait_from < 120) return 0;
            fprintf(stderr, "[bugreport] a save-state request is still waiting for its safe point: the report goes ahead\n");
        }
        wait_from = ~0ull;
    }
    InterlockedExchange(&g_requested, 0);
    InterlockedExchange(&g_busy, 1);
    static int registered;
    if (!registered) { registered = 1; atexit(at_exit); }
    return start_job(c, vblank);
}

/* the emulation thread (the Settings screen) */
int bugreport_last(char *zip, size_t zcap, char *url, size_t ucap) {
    if (!g_have_last) return 0;
    snprintf(zip, zcap, "%s", g_last_zip);
    snprintf(url, ucap, "%s", g_last_url);
    return 1;
}

int bugreport_open_issue(void) {
    if (!g_have_last || !g_last_url[0]) return 0;
    HINSTANCE r = ShellExecuteA(NULL, "open", g_last_url, NULL, NULL, SW_SHOWNORMAL);
    fprintf(stderr, "[bugreport] GitHub issue form opened in the browser (%s)\n", (INT_PTR)r > 32 ? "ok" : "failed");
    return (INT_PTR)r > 32;
}

void bugreport_frame(uint32_t *argb, int w, int h, const char *what) {
    bug_job *j = g_job;
    if (!j) { free(argb); return; }
    double t0 = br_now_ms();
    g_job = NULL;
    j->px = argb;
    j->w = argb ? w : 0;
    j->h = argb ? h : 0;
    snprintf(j->frame_what, sizeof j->frame_what, "%s", argb ? what : "none (video off)");
    j->hold_ms = br_now_ms() - j->t0;   /* the snapshot and the picture's readback */
    (void)t0;
    g_worker = CreateThread(NULL, 0, br_worker, j, 0, NULL);
    if (!g_worker) {
        if (j->strip_on) picstrip_thaw();
        replay_snap_free(j->tape);
        free(j->px);
        free(j->input);
        free(j->settings);
        free(j->work);
        free(j->interval);
        free(j);
        fail_now("cannot start the report thread");
    }
}

#else /* !_WIN32: no reports */

void bugreport_request(const char *why) { (void)why; }
int bugreport_busy(void) { return 0; }
void bugreport_dir(char *out, size_t cap) { if (cap) out[0] = 0; }
int bugreport_last(char *zip, size_t zcap, char *url, size_t ucap) { (void)zip; (void)zcap; (void)url; (void)ucap; return 0; }
int bugreport_open_issue(void) { return 0; }
int bugreport_vblank(sh4_ctx *c, uint64_t vblank) { (void)c; (void)vblank; return 0; }
void bugreport_frame(uint32_t *argb, int w, int h, const char *what) { (void)w; (void)h; (void)what; free(argb); }

#endif
