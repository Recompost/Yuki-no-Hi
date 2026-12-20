/* Runtime-internal declarations (not used by generated code). */
#ifndef SH4RT_H
#define SH4RT_H

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* memory.c */
int sh4_mem_init(sh4_ctx *c);                  /* allocates c->ram (16 MiB); 0 on success */
void sh4_mem_shutdown(sh4_ctx *c);
uint32_t sh4rt_reg_get(uint32_t addr);         /* register-file peek (no logging) */
void sh4rt_reg_set(uint32_t addr, uint32_t v); /* register-file poke (no logging) */
/* every register-file entry (canonical aligned address, value), in table order */
void sh4rt_reg_foreach(void (*fn)(void *u, uint32_t key, uint32_t val), void *u);
/* Store queues.  A PREF of addr (0xE0000000-0xE3FFFFFF) bursts SQ0 or SQ1
 * (addr bit 5) to this target (MMU off; QACR0 0xFF000038, QACR1 0xFF00003C). */
#define SH4RT_QACR0 0xFF000038u
#define SH4RT_QACR1 0xFF00003Cu
static inline uint32_t sh4rt_sq_target(uint32_t addr, uint32_t qacr) {
    return (((qacr >> 2) & 7u) << 26) | (addr & 0x03FFFFE0u);
}
/* Called by sh4_sq_flush for every burst whose target is not main RAM (TA
 * FIFO, YUV converter, direct texture path, texture memory, sound RAM,
 * unhandled), before it is delivered; nonzero = consumed, not delivered.
 * NULL except while the shadow checker runs a function for real (shadow.c),
 * so it costs one test per such burst. */
extern int (*sh4rt_sq_tap)(uint32_t target, const uint8_t *data);
uint8_t *sh4rt_vram(void);                     /* 8 MiB texture memory, 64-bit-path order */
uint8_t *sh4rt_aram(void);                     /* AICA sound RAM, 2 MiB (shared with aica.c) */
/* VRAM write generations.  Every write to texture memory stamps the 4 KiB
 * pages it touches (64-bit-path offsets) with a new value of one counter, so
 * a reader can tell whether a range changed since it last looked (the
 * texture hashing in pvr_rlist.c).  sh4_mmio_write (CPU stores, store
 * queues, TA texture DMA) stamps by itself; anything that stores through
 * sh4rt_vram() directly (render output, the YUV converter, a state load,
 * tests) must call sh4rt_vram_touch*, or textures there go stale. */
#define SH4RT_VRAM_PAGE_SHIFT 12
void sh4rt_vram_touch(uint32_t off, uint32_t len);   /* 64-bit-path offsets [off, off + len), wrapping */
void sh4rt_vram_touch32(uint32_t a32, uint32_t len); /* 32-bit-path addresses [a32, a32 + len) */
void sh4rt_vram_touch_all(void);
uint64_t sh4rt_vram_seq(void);                       /* the newest stamp handed out so far */
uint64_t sh4rt_vram_range_seq(uint32_t first, uint32_t last);   /* newest stamp in [first, last) (64-bit path) */

/* Device registration. Addresses passed to handlers are normalised: below
 * 0xE0000000 the P0-P3 alias bits are stripped (0xA05F6900 -> 0x005F6900);
 * at or above it (SH-4 on-chip registers, store queues) they are unchanged.
 * A handler returns 1 if it handled the access, 0 to fall through to the
 * generic register file (which logs and remembers written values). */
typedef int (*sh4rt_dev_read)(void *user, sh4_ctx *c, uint32_t addr, int size, uint32_t *val);
typedef int (*sh4rt_dev_write)(void *user, sh4_ctx *c, uint32_t addr, uint32_t val, int size);
int sh4rt_mmio_register(uint32_t base, uint32_t size, sh4rt_dev_read rd, sh4rt_dev_write wr,
                        void *user);

/* Interrupts (implemented by the interrupt/timing module).
 * Holly (system bus) interrupt sources: reg 0 = SB_ISTNRM, 1 = SB_ISTEXT,
 * 2 = SB_ISTERR; bit = source bit within that register. Raising a source
 * that is unmasked makes it pending and forces a poll (c->next_event = 0). */
void holly_raise(sh4_ctx *c, int reg, int bit);
void holly_clear(sh4_ctx *c, int reg, int bit);   /* level sources (e.g. ISTEXT GD-ROM) */

/* dispatch.c */
sh4_func sh4_lookup(uint32_t addr);            /* NULL if no translated function */

/* hle.c */
void sh4_hle_syscall(sh4_ctx *c, uint32_t target);

/* Dreamcast BIOS syscall vectors (each holds the address of a handler).
 * main.c points each vector at its own address so sh4_hle_syscall can tell
 * which one was called. */
#define SH4_SYSCALL_SYSINFO  0x8C0000B0u
#define SH4_SYSCALL_ROMFONT  0x8C0000B4u
#define SH4_SYSCALL_FLASHROM 0x8C0000B8u
#define SH4_SYSCALL_GDROM    0x8C0000BCu
#define SH4_SYSCALL_GDROM2   0x8C0000C0u
#define SH4_SYSCALL_MISC     0x8C0000E0u

/* hle.c: BIOS state (GD-ROM drive, flash ROM, sysinfo record, ROM font) and
 * the IP.BIN load to 0x8C008000.  gdi_path may be NULL: then $ILLBLEED_GDI.
 * Runs without a disc if there is no image or it can't be opened (the drive
 * then reports no disc). */
void hle_init(sh4_ctx *c, const char *gdi_path);
/* The disc image that goes with a boot file at <dir>/files/1ST_READ.BIN:
 * the path on the first line of <dir>/disc_image.txt (relative to <dir>),
 * else the first *.gdi in <dir> by name.  0 and the path in out if found.
 * No compiled-in default path.  Later lines "disc<n>=<path>" (setup, a set
 * read in place) name the image the player chose for disc n; hle_init then
 * takes it before the folder scan when it starts from the returned path. */
int hle_find_disc(const char *boot_bin, char *out, size_t cap);
/* The player-facing message for a run with no usable disc image, after
 * hle_find_disc: names the path disc_image.txt gave (moved or renamed) and
 * how to fix it (run setup again, or edit data\disc_image.txt).  tried: an
 * image that was given or found but did not open, else NULL. */
void hle_disc_missing_message(const char *tried, char *out, size_t cap);
/* Multi-disc games (hle.c): the other discs are found next to the first
 * image by their IP.BIN (same product and version, "GD-ROMn/m").
 * hle_disc_change(0) opens the tray; hle_disc_change(n) closes it with disc
 * n in (0, or -1 if disc n is not in the set).  Emulation thread only.
 * hle_disc_number: the disc in the drive (0: none, tray open, or unknown);
 * hle_disc_count: m of GD-ROMn/m (0 unknown). */
int hle_disc_change(int n);
int hle_disc_number(void);
int hle_disc_count(void);
/* the image of disc n in the set as hle_init built it ("" unknown; tests) */
const char *hle_disc_set_image(int n);

/* logfile.c: the session log.  The error output also goes to <saves dir>\log.txt
 * ($ILLBLEED_LOG=<file> elsewhere, =0 none; the previous one is kept as
 * log.prev.txt), unless it already goes to a file.  sh4rt_log_path: the log
 * file (NULL if none); sh4rt_log_flush: copy everything pending (crash/exit). */
void sh4rt_log_init(void);
void sh4rt_log_flush(void);
const char *sh4rt_log_path(void);
/* the longest write-out of buffered stderr (ms) since the last call, and how many took
 * 20 ms or more; the [spg] line prints them (a slow one holds every fprintf of the game) */
double sh4rt_log_flush_take(unsigned *slow);
/* Ctrl+C, Ctrl+Break, the console closed, log off or shut down: the hook
 * (pvr_display.c) asks the emulation thread to exit through exit(), and the
 * console handler waits for it (3 s); without a hook, or if it does not
 * exit in time, the log is flushed and the console's mode restored first. */
void sh4rt_log_set_quit_hook(void (*hook)(void));
/* the crash report's minidump from a helper process: the game's exe takes
 * `--crash-dump <pid> <tid> <exception pointers> <file>` first thing
 * (sh4rt_crash_dump_main) and says so with sh4rt_log_crash_helper(); without
 * it the dump is written in-process */
void sh4rt_log_crash_helper(void);
int sh4rt_crash_dump_main(int argc, char **argv);
/* 64 KiB of stack kept for the crash report after a stack overflow, on the
 * calling thread or fiber (Windows: SetThreadStackGuarantee, per fiber) */
void sh4rt_log_stack_guarantee(void);

/* gdrom.c: the disc image (.gdi, .cue/.bin or .chd, read in place by
 * discimg.c).  Addresses are FADs (frame addresses): FAD = LBA + 150.  The
 * high-density area starts at FAD 45150. */
#define GDROM_HD_START_FAD 45150u
#define GDROM_TOC_WORDS 102            /* 99 tracks + first, last, lead-out */
typedef struct {
    int num;            /* track number (1-based) */
    uint32_t fad;       /* first FAD */
    uint32_t nsect;     /* length in sectors */
    int is_data;
} gdrom_track;
int gdrom_open(const char *path);      /* .gdi, .cue or .chd; 0 on success */
void gdrom_close(void);
int gdrom_is_open(void);
const char *gdrom_last_error(void);    /* why the last gdrom_open failed ("" after a success) */
int gdrom_track_count(void);
int gdrom_track_info(int idx, gdrom_track *out);   /* idx 0-based; 0 on success */
int gdrom_track_of(uint32_t fad);      /* track number holding fad, 0 if none */
/* read count sectors from fad: 2048 user bytes each, or the 2352-byte stored
 * sector when raw (audio tracks only in raw mode).  0 on success, -1 if any
 * sector is outside the image or cannot be read (gdrom_read_error says
 * which). */
int gdrom_read_sectors(uint32_t fad, uint32_t count, uint8_t *dst, int raw);
/* why the last gdrom_read_sectors failed: DISCIMG_ERR_* (discimg.h; RANGE
 * with no image), and the open image's kind ("data" = the installed game data) */
int gdrom_read_error(void);
/* gdrom_read_sectors that also gives the reason of a failure (DISCIMG_ERR_*,
 * NONE on success) taken with the read, so another thread's read in between
 * cannot change it (the disc thread, gdasync.c) */
int gdrom_read_sectors_why(uint32_t fad, uint32_t count, uint8_t *dst, int raw, int *why);
const char *gdrom_image_kind(void);
/* hle.c: the window message for a failed read (A-1): damaged data or an
 * I/O error, worded apart; "" for a read outside the image.  The last one
 * shown (hle_disc_last_message) is kept for tests. */
void hle_disc_read_message(int why, const char *kind, char *out, size_t cap);
const char *hle_disc_last_message(void);
/* the title of main.c's message box for hle_disc_missing_message(tried) */
const char *hle_disc_missing_title(const char *tried);
/* the reads' host cost since the last call, which clears it (spg.c's [disc]
 * line): wall time and its parts (discimg.h discimg_times), the emulation
 * thread's kernel / user time and the process's page faults, and the slowest
 * read (fad, count).  The kernel / user time and the faults are sampled only
 * while the [disc] line is on (ILLBLEED_DISC_SLOW_MS >= 0): with 0 around
 * every read; above 0 (the default, 20) from the start of the interval's
 * first read to the end of its last read once the reads have taken that long
 * (so in an interval that gets the line; guest work between the reads is
 * included), and not at all in the intervals that stay below it. */
typedef struct {
    double ms, check_io_ms, check_crc_ms, read_io_ms, copy_ms, kernel_ms, user_ms, max_ms;
    uint32_t reads, sectors, chunks, runs, faults, max_fad, max_count;
    uint32_t async_reads;   /* of reads: made by the disc thread (gdasync.h), which the game did not wait for */
} gdrom_times;
void gdrom_times_take(gdrom_times *out);
/* BIOS GETTOC2 layout for area 0 (single density) or 1 (high density) */
int gdrom_build_toc(int area, uint32_t toc[GDROM_TOC_WORDS]);

/* maple.c: Maple bus (registers 0x005F6C00-0x005F6CFF and the Maple DMA).
 * Port A = standard controller with a VMU in socket 1 and a Jump Pack in
 * socket 2; ports B-D empty.  The VMU image is $ILLBLEED_VMU, or
 * saves/vmu_a1.bin beside the executable (created and formatted if missing).
 * ILLBLEED_JUMPPACK=0 removes the Jump Pack; ILLBLEED_MAPLE_LOG=n logs the
 * first n frames.  Maple DMA end raises
 * holly_raise(c, 0, 12). */
void maple_init(sh4_ctx *c);
void maple_shutdown(void);

/* one controller condition, as GETCOND reports it */
typedef struct {
    uint16_t buttons;   /* Dreamcast bit order, active low (0xFFFF = none pressed) */
    uint8_t rtrig, ltrig;                /* 0 = released .. 255 */
    uint8_t joyx, joyy, joy2x, joy2y;    /* 0x80 = centre */
} maple_cond;
/* replace the host input of port (0-3) with *cond, or restore it with NULL */
void maple_set_pad_override(int port, const maple_cond *cond);

/* sched.c: scheduler, SH-4 INTC and interrupt delivery.
 * sh4rt_timing_init sets VBR to the boot ROM's 0x8C00F400, registers the
 * INTC and initialises holly.c, tmu.c and spg.c. */
void sh4rt_timing_init(sh4_ctx *c);

/* The SH-4 core clock (Iphi): c->cycles per second.  Measured on a real
 * Dreamcast (probe disc 3, performance counter in elapsed-time mode):
 * 199,494,333 CPU cycles per AICA RTC second, 15.9999 per TMU0 tick; probe
 * disc 2: 12,468,404.7 TMU0 ticks per RTC second.  The nominal 200 MHz is
 * 0.25% fast.  The AICA (sample clock), its RTC and the video clock are the
 * stable references; only the CPU domain (TMU = cycles / 16, the system and
 * G2 buses) is slow.  Everything that converts between c->cycles and real
 * time uses sh4rt_cpu_hz:
 *   - AICA sample n falls at t0 + n * sh4rt_cpu_hz / SH4RT_AICA_HZ, exact
 *     in integers (aica.c).  The sample clock is taken as exactly 44,100
 *     samples per RTC second; hardware showed 44,101.2 (+27 ppm, within
 *     crystal tolerance of the RTC's crystal), which is not modelled.  So
 *     the guest sees 282.73 TMU ticks per sample (hardware 282.72; the
 *     200 MHz model gave 283.45).
 *   - the AICA RTC with ILLBLEED_RTC (cycles / sh4rt_cpu_hz);
 *   - the video field (spg.c): lines x pixel clocks at 27 / 13.5 MHz,
 *     exact in CPU cycles per field (VGA: 3,328,230 cycles = 59.940 Hz;
 *     hardware 59.938 Hz by the RTC);
 *   - host pacing (field cycles / sh4rt_cpu_hz of real time), the
 *     guest-seconds of ILLBLEED_EXIT_AFTER and the statistics.
 * Ratios inside the CPU clock domain stay in cycles (TMU /16, G2 DMA 4
 * cycles a byte, GD-ROM and render-done delays).  ILLBLEED_CPU_HZ=<Hz>
 * overrides it (100e6..400e6; 200000000 = the old model, for A/B tests);
 * set once by sh4rt_timing_init before any device schedules. */
#define SH4RT_CPU_HZ_DEFAULT 199494333u
#define SH4RT_AICA_HZ 44100u
extern uint64_t sh4rt_cpu_hz;
/* t0 + n * sh4rt_cpu_hz / hz without overflow for any guest run time */
static inline uint64_t sh4rt_cycles_at(uint64_t t0, uint64_t n, uint32_t hz) {
    return t0 + (n / hz) * sh4rt_cpu_hz + (n % hz) * sh4rt_cpu_hz / hz;
}

typedef void (*sh4rt_event_fn)(sh4_ctx *c, void *user);
int sh4rt_event_new(sh4rt_event_fn fn, void *user, const char *name); /* returns an id */
void sh4rt_event_schedule(sh4_ctx *c, int id, uint64_t when);         /* absolute c->cycles */
void sh4rt_event_cancel(sh4_ctx *c, int id);
uint64_t sh4rt_event_next(void);
/* interrupt sources: level 0 = not pending, else priority 1-15 */
enum { SH4_IRQ_IRL, SH4_IRQ_TMU0, SH4_IRQ_TMU1, SH4_IRQ_TMU2, SH4_IRQ_COUNT };
void sh4rt_irq_set(sh4_ctx *c, int src, int level, uint32_t intevt);
void sh4rt_irq_stats(uint64_t out[SH4_IRQ_COUNT]);   /* deliveries per source */
int sh4rt_irq_nest(void);                            /* handlers currently active */
int sh4rt_intc_tmu_level(int ch);                    /* IPRA priority of TMU ch */
void sh4rt_intc_set_listener(void (*fn)(sh4_ctx *c)); /* called on IPRx writes */

/* holly.c / tmu.c / spg.c (called by sh4rt_timing_init) */
void holly_init(sh4_ctx *c);
uint32_t holly_status(int reg);              /* current SB_ISTNRM/EXT/ERR value */
uint64_t holly_raise_count(int reg, int bit);
void tmu_init(sh4_ctx *c);
uint64_t tmu_underflow_count(int n);
void spg_init(sh4_ctx *c);
/* spg.c: the emulation was paused (the Settings screen, pvr_display.c): real-
 * time pacing restarts at the next vblank and the pause is no stall */
void spg_pace_rebase(void);
void spg_set_fast_forward(int on);   /* unpaced for a while (d2_game.c cutscene fast-forward) */
int spg_fast_forward(void);
/* spg.c (framepace.c): CPU cycles a field, and the cycle at which the last
 * vblank-in at or before t began (guest time only) */
uint64_t spg_field_cycles(void);
uint64_t spg_vblank_in_before(uint64_t t);
/* aica.c: the console's clocks without ILLBLEED_RTC (the AICA RTC, the
 * BIOS's boot time in hle.c, the VMU's calendar): Unix seconds of the host's
 * local time, as a Dreamcast set by its owner counts (sh4rt_local_offset: the
 * zone's offset from UTC at t, DST included; 0 when unknown).  A pinned
 * ILLBLEED_RTC never goes through these: its runs are the same in every zone. */
int64_t sh4rt_local_offset(int64_t t);
int64_t sh4rt_host_clock(void);
/* spg.c: host-time profile of the emulation thread.  Each vblank interval's
 * host work (everything but the pacing sleep) is measured; the 5 s stats
 * line reports the longest one with what it was spent on, and
 * ILLBLEED_STALL_LOG=<ms> logs every interval longer than <ms>.  Devices
 * add the host time of their own work (QueryPerformanceCounter ticks).
 * An interval whose disc reads took ILLBLEED_DISC_SLOW_MS (default 20; 0 =
 * every interval with reads, -1 off) or more also gets a [disc] line with
 * their parts (gdrom_times above). */
enum {
    HOSTPROF_RENDER,     /* pvr_start_render: all of a render (the next two are parts of it) */
    HOSTPROF_RLIST,      /* render list build, texture decodes included */
    HOSTPROF_GPU,        /* Vulkan: submit and wait for the GPU */
    HOSTPROF_GD,         /* GD-ROM image reads */
    HOSTPROF_AICA,       /* ARM7 + mixer */
    HOSTPROF_VBLANK,     /* pvr_vblank: scan-out, window, overlay, dumps */
    HOSTPROF_INPUT,      /* XInput reads (maple_input.c): the game's are part of the SH-4 share, the
                          * overlay's of VBLANK (microseconds unless XInput stalls) */
    HOSTPROF_LOG,        /* the 5-s statistics lines at the start of an interval (stderr lock waits included) */
    HOSTPROF_INPUT_VB,   /* the part of HOSTPROF_INPUT inside pvr_vblank (already in VBLANK) */
    /* parts of HOSTPROF_RENDER (Vulkan, the emulation thread only; already in RENDER) */
    HOSTPROF_VK_PIPE,    /* pipelines built because a frame needed them */
    HOSTPROF_VK_MEM,     /* GPU memory: images and buffers made or freed (texture images, trims, regrowths) */
    HOSTPROF_VK_TEX,     /* texture texels copied into the staging buffer */
    HOSTPROF_COUNT
};
int64_t hostprof_ticks(void);                   /* QueryPerformanceCounter (0 off Windows) */
void hostprof_add(int kind, int64_t ticks);
/* the GPU's own time for a render completed in this interval (Vulkan
 * timestamps, pvr_vk.c), for the [stall] / [stallwatch] lines */
void hostprof_gpu_ms(double ms);
/* Per-vblank host frame record (spg.c keeps the last HOSTPROF_HISTORY of
 * them for the overlay's frame-time graph; ILLBLEED_FRAME_LOG=<file> writes
 * every one as CSV, and a percentile summary is printed at exit).  Times in
 * ms: work = the emulation thread's work in the interval (everything but the
 * pacing wait); sh4 = work - render - aica - gd - vblank (translated code,
 * MMIO, scheduler); gpu = time blocked on the GPU; wait = the pacing wait
 * that began the interval; interval = real time since the previous vblank;
 * lag = how far emulation was behind real time (ms).  The CSV adds, per
 * interval: run = percent of the work time the emulation thread was running
 * (QueryThreadCycleTime against the TSC: far below 100 = the host did not
 * schedule it; the [spg] line's "ran" is the same for its longest interval),
 * others / own = cores busy in other processes / in this process's other
 * threads, tex / up / pipe = texture decodes, uploads, pipelines built,
 * cpu = the logical CPU at the vblank, pad = XInput reads (ms).  With
 * ILLBLEED_FRAME_LOG_CALIB=1 also calib = microseconds of a fixed L1
 * pointer chase (the core's clock: it hardly slows with a busy SMT sibling)
 * and sib = busy share of the SMT sibling (CPU ^ 1); otherwise 0 and -1. */
typedef struct {
    uint64_t vblank;
    float work, sh4, render, rlist, gpu, aica, gd, vblank_ms, wait, interval, lag;
    uint32_t underruns;   /* host audio underruns so far */
} hostprof_frame;
#define HOSTPROF_HISTORY 512
/* copies the newest n (<= HOSTPROF_HISTORY) records, oldest first; returns
 * how many were copied */
int hostprof_history(hostprof_frame *out, int n);
double hostprof_field_ms(void);                 /* the guest's field period in ms */
/* stallwatch.c: a watcher thread samples the emulation thread while an
 * interval's work runs past ILLBLEED_STALL_WATCH_MS (default 50, 25 once the
 * game window exists (stallwatch_play_session); 0 off):
 * scheduler state and wait reason, where it is (return addresses on its
 * stack, module + offset), the process's hard page faults.  spg.c calls
 * work_begin / work_end around each interval's work and prints the report
 * of an interval over the threshold as a [stallwatch] line.  Host-only. */
void stallwatch_init(void);
void stallwatch_play_session(void);   /* the game window exists: 25 ms unless the environment set one */
void stallwatch_work_begin(int64_t qpc);
void stallwatch_work_end(void);
int stallwatch_report(char *out, size_t cap, double work_ms);   /* length, 0 = nothing */
int stallwatch_hard_faults(uint32_t *hard);                     /* 0 = not known */
/* the core-speed probe (stallwatch.c): a fixed tiny workload timed on this
 * thread (fastest of reps, us); a report's "core speed: ..." text from it, its
 * baseline and the fixed parts (aica + vblank) against their typical value;
 * spg.c notes each interval's fixed parts */
double stallwatch_core_probe_us(int reps);
int stallwatch_core_text(char *out, size_t cap, double probe_us, double base_us, double fixed_ms, double fixed_typ_ms);
void stallwatch_note_fixed(double fixed_ms, double work_ms);
/* events counted per interval (shown on [stall] lines) */
enum { HOSTCNT_TEX_DECODE, HOSTCNT_TEX_UPLOAD, HOSTCNT_GPU_REALLOC, HOSTCNT_PIPELINE, HOSTCNT_GPU_FREE, HOSTCNT_COUNT };
void hostprof_count(int kind, uint32_t n);
/* dma.c: CH2 (TA/texture) and G2 DMA, and the TA end-of-list scanner */
void dma_init(sh4_ctx *c);
void ta_fifo_input(sh4_ctx *c, const uint8_t *data, uint32_t len);  /* 32-byte units */
void ta_list_reset(void);
void dma_stats(uint64_t *ch2, uint64_t *g2, uint64_t *ta_lists);
/* ILLBLEED_G2_COST=hw (opt-in; default off, bit-identical): the G2 costs
 * probe discs 4 and 5 measured.  G2 DMA 26.5 CPU cycles a byte to the AICA,
 * 39.7 from it; SH-4 accesses to 0x00700000-0x00FFFFFF (AICA registers, RTC,
 * sound RAM) are posted writes that pace the bus (the next G2 access waits:
 * 104 cycles after a 32-bit write, 160 after a 16/8-bit one), reads wait for
 * the bus and cost 253 (32-bit) / 181; the G2 FIFO status (0x005F688C)
 * reads busy while a write is pending and costs 17.  memory.c calls
 * dma_g2_cpu_access for every CPU access to that range while
 * sh4rt_g2_cost_hw is set; G2 DMA's own word copies are not charged. */
extern int sh4rt_g2_cost_hw;
void dma_g2_cpu_access(sh4_ctx *c, int size, int write);

/* dispatch.c: lets sh4_lookup resolve code the game copied below
 * 0x8C010000 at run time (Shinobi's VBR stubs) to the translated original. */
void sh4rt_dispatch_init(sh4_ctx *c);

/* helpers.c: host FP mode (per thread and per fiber) */
void sh4rt_fp_resync(sh4_ctx *c);
void sh4rt_fp_check(sh4_ctx *c);
uint64_t sh4rt_fp_clobbers(void);

/* statehash.c: per-area guest-state hashes (`hash` script item, ILLBLEED_HASH_AT,
 * ILLBLEED_HASH_OUT, ILLBLEED_HASH_DUMP); called at the controller poll */
void sh4rt_state_hash(sh4_ctx *c, const char *label, uint64_t vblank);
void sh4rt_state_hash_poll(sh4_ctx *c, uint64_t vblank);

/* shadow.c: re-run one recorded shadow-check mismatch (ILLBLEED_SHADOW) */
int sh4_shadow_replay(const char *case_path);
/* shadow.c: totals so far (tests) */
typedef struct {
    uint64_t checks, matched, mismatched, abandoned;
    uint64_t sq_checks;        /* compared checks whose call used the store queues */
    uint64_t sq_dev_bursts;    /* bursts to the TA / texture memory / other devices, compared */
    uint64_t sq_ram_bursts;    /* bursts to main RAM (compared as RAM writes) */
    uint64_t sq_mismatched;    /* checks whose store-queue results differed */
} sh4_shadow_totals;
void sh4_shadow_get_totals(sh4_shadow_totals *t);

/* fiber.c: guest fibers on host fibers (setjmp/longjmp, Shinobi syFbr) */
void sh4rt_fiber_irq_exit(sh4_ctx *c);
void sh4rt_fiber_stats(uint64_t *switches, uint64_t *starts);
void sh4rt_fiber_sy_stats(uint64_t *switches, uint64_t *starts);

#ifdef __cplusplus
}
#endif
#endif
