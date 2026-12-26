/* Maple bus: the Holly Maple DMA registers and the devices on the ports.
 *
 * Registers (0x005F6C00-0x005F6CFF):
 *   0x04 SB_MDSTAR  DMA command table address
 *   0x10 SB_MDTSEL  trigger select (0 = software via SB_MDST)
 *   0x14 SB_MDEN    DMA enable
 *   0x18 SB_MDST    write 1 = start; reads 1 while the DMA runs
 *   0x80 SB_MSYS    bus timeout / speed
 *   0x8C SB_MDAPRO  receive-address protection (write key 0x6155 in the top half)
 *   0xE8 SB_MMSEL   MSB select
 *   0xF4/F8/FC      SB_MTXDAD / SB_MRXDAD / SB_MRXDBD  (last addresses, read only)
 *
 * The command table is a list of entries, each opened by a header word:
 *   bit 31     last entry
 *   bits 16-17 port (A-D)
 *   bits 8-10  pattern: 0 = frame, 2 = light gun on, 3 = reset,
 *              4 = light gun off, 7 = NOP; only pattern 0 has more words
 *   bits 0-7   (pattern 0) the frame's data words
 * A frame entry continues with the receive buffer address and the frame:
 * the command word (bytes in memory: command, recipient, sender, data words)
 * and the data words.  The response frame (same layout: response code,
 * recipient, sender, data words) goes to the receive buffer, or 0xFFFFFFFF
 * where no device answers.
 *
 * The DMA runs to completion when SB_MDST is written: responses are in RAM,
 * SB_MDST reads 0 and the Maple DMA end interrupt (SB_ISTNRM bit 12) is
 * raised before the write returns.  The Katana SDK starts frames from its
 * vblank handler (kdVbInHandler) and receives them from the DMA-end handler
 * (kdDmaEndHandler0), so the immediate completion is invisible to it.
 */
#include "sh4.h"
#include "sh4rt.h"
#include "maple_internal.h"
#include "vmucards.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAPLE_BASE   0x005F6C00u
#define MAPLE_SIZE   0x100u
#define R_MDSTAR     0x04u
#define R_MDTSEL     0x10u
#define R_MDEN       0x14u
#define R_MDST       0x18u
#define R_MSYS       0x80u
#define R_MDAPRO     0x8Cu
#define R_MMSEL      0xE8u
#define R_MTXDAD     0xF4u
#define R_MRXDAD     0xF8u
#define R_MRXDBD     0xFCu

#define ISTNRM_MAPLE_DMA_END 12

#define PATTERN_FRAME   0
#define PATTERN_GUN_ON  2
#define PATTERN_RESET   3
#define PATTERN_GUN_OFF 4
#define PATTERN_NOP     7

/* entries walked per DMA before the walk gives up on a table without a last flag */
#define MAX_ENTRIES 1024

enum dev_kind { DEV_NONE, DEV_CONTROLLER, DEV_VMU, DEV_JUMPPACK };

static uint32_t g_regs[MAPLE_SIZE / 4];
static uint8_t g_slots[4][6];          /* [port][0 = root, 1-5 = expansion socket] */
static int g_override_on[4];
static maple_cond g_override[4];
static int g_inited;
static uint64_t g_dma_count;
static uint64_t g_frame_count;
static long g_log_frames;            /* frames still to log ($ILLBLEED_MAPLE_LOG) */

/* ------------------------------------------------------------------------
 * response helpers
 * ---------------------------------------------------------------------- */
uint32_t maple_req_func(const maple_req *rq) {
    if (rq->nwords < 1) return 0;
    const uint8_t *d = rq->data;
    return ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
}

void maple_resp_bytes(maple_resp *rs, const void *src, uint32_t n) {
    if (rs->nbytes + n > sizeof rs->data) n = (uint32_t)sizeof rs->data - rs->nbytes;
    if (src) memcpy(rs->data + rs->nbytes, src, n);
    else memset(rs->data + rs->nbytes, 0, n);
    rs->nbytes += n;
}

void maple_resp_u8(maple_resp *rs, uint8_t v) { maple_resp_bytes(rs, &v, 1); }

void maple_resp_u16(maple_resp *rs, uint16_t v) {
    uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    maple_resp_bytes(rs, b, 2);
}

void maple_resp_func(maple_resp *rs, uint32_t fn) {
    uint8_t b[4] = {(uint8_t)(fn >> 24), (uint8_t)(fn >> 16), (uint8_t)(fn >> 8), (uint8_t)fn};
    maple_resp_bytes(rs, b, 4);
}

void maple_resp_padded(maple_resp *rs, const char *s, uint32_t width) {
    uint8_t buf[80];
    uint32_t n = (uint32_t)strlen(s);
    memset(buf, ' ', sizeof buf);
    memcpy(buf, s, n < width ? n : width);
    maple_resp_bytes(rs, buf, width);
}

/* The DEVINFO payload (28 words): function codes, three function definition
 * words, region, connector direction, product name (30), licence (60),
 * standby and maximum current (0.1 mA, little-endian).  ALLINFO appends 80
 * bytes of free-form version text (48 words in all). */
static void devinfo_common(maple_resp *rs, uint32_t fn, const uint8_t fd[12], const char *name,
                           uint16_t standby, uint16_t maxpow, const char *version, int all) {
    rs->code = all ? MAPLE_RES_ALLINFO : MAPLE_RES_DEVINFO;
    maple_resp_func(rs, fn);
    maple_resp_bytes(rs, fd, 12);
    maple_resp_u8(rs, 0xFF);   /* region: all */
    maple_resp_u8(rs, 0x00);   /* connector direction */
    maple_resp_padded(rs, name, 30);
    maple_resp_padded(rs, "Produced By or Under License From SEGA ENTERPRISES,LTD.", 60);
    maple_resp_u16(rs, standby);
    maple_resp_u16(rs, maxpow);
    if (all) maple_resp_padded(rs, version, 80);
}

/* ------------------------------------------------------------------------
 * standard controller (function 0x001)
 * ---------------------------------------------------------------------- */
static void controller_handle(sh4_ctx *c, int port, const maple_req *rq, maple_resp *rs) {
    switch (rq->cmd) {
    case MAPLE_CMD_DEVINFO:
    case MAPLE_CMD_ALLINFO: {
        /* fd[0] = supported inputs 0x000F06FE: A B Start D-pad X Y, analog R L X1 Y1 */
        static const uint8_t fd[12] = {0x00, 0x0F, 0x06, 0xFE};
        devinfo_common(rs, MAPLE_FN_CONTROLLER, fd, "Dreamcast Controller", 0x01AE, 0x01F4,
                       "Version 1.010,1998/09/28,315-6211-AB   ,Analog Module : The 4th Edition.5/8  +DF",
                       rq->cmd == MAPLE_CMD_ALLINFO);
        return;
    }
    case MAPLE_CMD_RESET:
    case MAPLE_CMD_KILL:
        rs->code = MAPLE_RES_OK;
        return;
    case MAPLE_CMD_GETCOND: {
        if (!(maple_req_func(rq) & MAPLE_FN_CONTROLLER)) { rs->code = MAPLE_RES_BADFUNC; return; }
        maple_cond st;
        static const maple_cond idle = {0xFFFF, 0, 0, 0x80, 0x80, 0x80, 0x80};
        if (g_override_on[port]) st = g_override[port];
        else if (port != 0) st = idle;   /* ports B-D: a controller holding a memory card, never touched */
        else maple_input_poll(c, port, &st);
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_CONTROLLER);
        maple_resp_u16(rs, st.buttons);
        maple_resp_u8(rs, st.rtrig);
        maple_resp_u8(rs, st.ltrig);
        maple_resp_u8(rs, st.joyx);
        maple_resp_u8(rs, st.joyy);
        maple_resp_u8(rs, st.joy2x);
        maple_resp_u8(rs, st.joy2y);
        return;
    }
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
}

/* ------------------------------------------------------------------------
 * Jump Pack / Puru Puru Pack (function 0x100)
 *
 * SETCOND carries 4 bytes per vibration: unit << 4 | continuous flag, power
 * (positive in bits 4-6, negative magnitude in bits 0-2, plus the
 * exhalation/convergence flags), frequency, increment.  It is mapped onto
 * the host pad's motors: strength = power / 7; a continuous vibration runs
 * until the auto-stop time (BWRITE, 0.25 s units, default 5 s) or a power-0
 * condition, a single one for 250 ms.
 * ---------------------------------------------------------------------- */
static uint8_t g_vib_autostop = 20;   /* 0.25 s units */

static void jumppack_handle(int port, const maple_req *rq, maple_resp *rs) {
    switch (rq->cmd) {
    case MAPLE_CMD_DEVINFO:
    case MAPLE_CMD_ALLINFO: {
        static const uint8_t fd[12] = {0x01, 0x01, 0x00, 0x00};  /* 1 unit, 1 simultaneous */
        devinfo_common(rs, MAPLE_FN_VIBRATION, fd, "Puru Puru Pack", 0x00C8, 0x0640,
                       "Version 1.000,1998/11/10,315-6211-AH   ,Vibration Motor:1 , Fm:4 - 30Hz ,Pow:7",
                       rq->cmd == MAPLE_CMD_ALLINFO);
        return;
    }
    case MAPLE_CMD_RESET:
    case MAPLE_CMD_KILL:
        maple_input_rumble(port, 0, 0);
        rs->code = MAPLE_RES_OK;
        return;
    case MAPLE_CMD_GETMINFO:
    case MAPLE_CMD_GETCOND:
    case MAPLE_CMD_BREAD:
    case MAPLE_CMD_BWRITE:
    case MAPLE_CMD_SETCOND:
        break;
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
    if (!(maple_req_func(rq) & MAPLE_FN_VIBRATION)) { rs->code = MAPLE_RES_BADFUNC; return; }
    switch (rq->cmd) {
    case MAPLE_CMD_GETMINFO:
    case MAPLE_CMD_GETCOND: {
        /* unit 1, position 0, axis 0; power/continuous/direction control;
         * frequency range 7-59 (pdVib clamps the minimum to 15) */
        static const uint8_t desc[4] = {0x10, 0xE0, 0x07, 0x3B};
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_VIBRATION);
        maple_resp_bytes(rs, desc, 4);
        return;
    }
    case MAPLE_CMD_BREAD: {
        rs->code = MAPLE_RES_DATA;
        maple_resp_func(rs, MAPLE_FN_VIBRATION);
        maple_resp_bytes(rs, rq->nwords >= 2 ? rq->data + 4 : NULL, 4);
        uint8_t blk[4] = {0x00, 0x02, g_vib_autostop, 0x00};  /* unit mask (unit 1), time */
        maple_resp_bytes(rs, blk, 4);
        return;
    }
    case MAPLE_CMD_BWRITE:
        /* auto-stop block: unit mask (2 bytes, big-endian), then a time per unit */
        if (rq->nwords >= 3) {
            const uint8_t *b = rq->data + 8;
            if (((b[0] << 8) | b[1]) & 0x0002) g_vib_autostop = b[2];
        }
        rs->code = MAPLE_RES_OK;
        return;
    case MAPLE_CMD_SETCOND: {
        int level = 0, continuous = 0;
        for (uint32_t w = 1; w < rq->nwords; w++) {
            const uint8_t *v = rq->data + w * 4;
            int pos = (v[1] >> 4) & 7, neg = v[1] & 7;
            int l = pos > neg ? pos : neg;
            if (l > level) level = l;
            if (v[0] & 1) continuous = 1;
        }
        uint32_t ms = continuous ? (g_vib_autostop ? g_vib_autostop * 250u : 5000u) : 250u;
        maple_input_rumble(port, level, level ? ms : 0);
        rs->code = MAPLE_RES_OK;
        return;
    }
    default:
        rs->code = MAPLE_RES_BADCMD;
        return;
    }
}

/* ------------------------------------------------------------------------
 * DMA
 * ---------------------------------------------------------------------- */
/* A port's card pulled out for this many more DMAs (one a field): after a state load (maple_vmu.c
 * vmu_state_io).  The game's library keeps the card's directory in RAM; without this it goes on with the
 * state's old one, shows the card's newer saves as empty and writes over them.  Out and in again, it reads
 * the card anew, as on a Dreamcast. */
static uint32_t g_card_out[4];
void maple_card_out(int port, uint32_t dmas) { g_card_out[port & 3] = dmas; }
uint32_t maple_card_out_left(int port) { return g_card_out[port & 3]; }

static int slot_of(uint8_t addr) {
    if (addr & 0x20) return 0;
    for (int i = 0; i < 5; i++)
        if (addr & (1u << i)) return i + 1;
    return -1;
}

/* the address a device answers from: a root device adds a bit for each
 * occupied expansion socket (the SDK reads the sockets in use from it) */
static uint8_t sender_addr(int port, int slot) {
    uint8_t a = (uint8_t)(port << 6);
    if (slot == 0) {
        a |= 0x20;
        for (int i = 1; i <= 5; i++)
            if (g_slots[port][i] != DEV_NONE && !(g_card_out[port] && g_slots[port][i] == DEV_VMU))
                a |= (uint8_t)(1u << (i - 1));
    } else {
        a |= (uint8_t)(1u << (slot - 1));
    }
    return a;
}

/* returns 0 if no device answers */
static int process_frame(sh4_ctx *c, int port, const maple_req *rq, maple_resp *rs) {
    int slot = slot_of(rq->dest);
    if (slot < 0) return 0;
    int kind = g_slots[port][slot];
    if (kind == DEV_NONE) return 0;
    /* an expansion socket answers only while the root device is there */
    if (slot > 0 && g_slots[port][0] == DEV_NONE) return 0;
    rs->code = MAPLE_RES_BADCMD;
    rs->nbytes = 0;
    switch (kind) {
    case DEV_CONTROLLER: controller_handle(c, port, rq, rs); break;
    case DEV_VMU:   /* the card in port k's socket 1 is unit k (vmucards.h) */
        if (!vmu_unit_open(port) || g_card_out[port]) return 0;
        vmu_handle_unit(port, rq, rs);
        break;
    case DEV_JUMPPACK: jumppack_handle(port, rq, rs); break;
    default: return 0;
    }
    return 1;
}

static void maple_dma(sh4_ctx *c) {
    uint32_t addr = g_regs[R_MDSTAR / 4] & 0x1FFFFFE0u;
    uint8_t frame[4 + 255 * 4];
    static maple_resp rs;
    g_dma_count++;
    for (int n = 0; n < MAX_ENTRIES; n++) {
        uint32_t hdr = sh4_read32(c, addr);
        addr += 4;
        int last = (int)(hdr >> 31);
        int port = (int)((hdr >> 16) & 3u);
        int pattern = (int)((hdr >> 8) & 7u);
        if (pattern == PATTERN_FRAME) {
            uint32_t len = hdr & 0xFFu;
            uint32_t rx = sh4_read32(c, addr) & 0x1FFFFFE0u;
            addr += 4;
            for (uint32_t i = 0; i <= len; i++) {
                uint32_t w = sh4_read32(c, addr + i * 4);
                memcpy(frame + i * 4, &w, 4);
            }
            addr += (len + 1) * 4;
            g_regs[R_MTXDAD / 4] = addr;

            maple_req rq;
            rq.cmd = frame[0];
            rq.dest = frame[1];
            rq.origin = frame[2];
            rq.nwords = frame[3];
            if (rq.nwords > len) rq.nwords = (uint8_t)len;   /* trust the DMA length */
            rq.data = frame + 4;
            g_frame_count++;

            if (!SH4_IS_RAM(rx | 0x80000000u)) {
                static int warned;
                if (warned++ < 8)
                    fprintf(stderr, "[maple] receive buffer 0x%08X is not main RAM\n", rx);
                continue;
            }
            int answered = process_frame(c, port, &rq, &rs);
            if (g_log_frames > 0) {
                g_log_frames--;
                if (answered)
                    fprintf(stderr, "[maple] DMA %llu: port %c cmd 0x%02X to 0x%02X (%u words, fn 0x%X) -> 0x%02X, %u bytes\n",
                            (unsigned long long)g_dma_count, 'A' + port, rq.cmd, rq.dest, rq.nwords,
                            maple_req_func(&rq), rs.code, rs.nbytes);
                else
                    fprintf(stderr, "[maple] DMA %llu: port %c cmd 0x%02X to 0x%02X -> no device\n",
                            (unsigned long long)g_dma_count, 'A' + port, rq.cmd, rq.dest);
            }
            if (!answered) {
                sh4_write32(c, rx, 0xFFFFFFFFu);
                g_regs[R_MRXDAD / 4] = rx + 4;
            } else {
                uint32_t words = (rs.nbytes + 3) / 4;
                if (words > 255) words = 255;
                int slot = slot_of(rq.dest);
                uint32_t h = (uint32_t)rs.code | ((uint32_t)rq.origin << 8) |
                             ((uint32_t)sender_addr(port, slot) << 16) | (words << 24);
                sh4_write32(c, rx, h);
                if (rs.nbytes & 3) memset(rs.data + rs.nbytes, 0, 4 - (rs.nbytes & 3));
                for (uint32_t i = 0; i < words; i++) {
                    uint32_t w;
                    memcpy(&w, rs.data + i * 4, 4);
                    sh4_write32(c, rx + 4 + i * 4, w);
                }
                g_regs[R_MRXDAD / 4] = rx + 4 + words * 4;
            }
        } else if (pattern == PATTERN_RESET) {
            for (int s = 0; s < 6; s++)
                if (g_slots[port][s] == DEV_JUMPPACK) maple_input_rumble(port, 0, 0);
        } else if (pattern != PATTERN_NOP && pattern != PATTERN_GUN_ON &&
                   pattern != PATTERN_GUN_OFF) {
            static int warned;
            if (warned++ < 8)
                fprintf(stderr, "[maple] unknown pattern %d (header 0x%08X)\n", pattern, hdr);
        }
        if (last) break;
    }
    for (int p = 0; p < 4; p++)
        if (g_card_out[p]) g_card_out[p]--;
    g_regs[R_MDST / 4] = 0;
    holly_raise(c, 0, ISTNRM_MAPLE_DMA_END);
}

/* ------------------------------------------------------------------------
 * registers
 * ---------------------------------------------------------------------- */
static int maple_read(void *user, sh4_ctx *c, uint32_t addr, int size, uint32_t *val) {
    (void)user; (void)c;
    uint32_t off = addr - MAPLE_BASE;
    uint32_t v = g_regs[(off & ~3u) / 4] >> ((off & 3u) * 8);
    *val = size >= 4 ? v : (v & ((1u << (size * 8)) - 1u));
    return 1;
}

static int maple_write(void *user, sh4_ctx *c, uint32_t addr, uint32_t val, int size) {
    (void)user;
    uint32_t off = addr - MAPLE_BASE;
    if (size != 4) {   /* merge partial writes */
        uint32_t sh = (off & 3u) * 8, mask = ((size >= 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1u)) << sh;
        val = (g_regs[(off & ~3u) / 4] & ~mask) | ((val << sh) & mask);
        off &= ~3u;
    }
    switch (off) {
    case R_MDST:
        if ((val & 1) && (g_regs[R_MDEN / 4] & 1)) {
            g_regs[R_MDST / 4] = 1;
            maple_dma(c);
        }
        return 1;
    case R_MDAPRO:
        if ((val >> 16) == 0x6155) g_regs[off / 4] = val & 0x7F7Fu;
        return 1;
    case R_MDTSEL:
        g_regs[off / 4] = val & 1;
        if (val & 1) {
            static int warned;
            if (!warned++)
                fprintf(stderr, "[maple] SB_MDTSEL=1 (vblank-triggered DMA) not supported\n");
        }
        return 1;
    case R_MTXDAD:
    case R_MRXDAD:
    case R_MRXDBD:
        return 1;   /* read only */
    default:
        g_regs[off / 4] = val;
        return 1;
    }
}

/* ------------------------------------------------------------------------ */
void maple_set_pad_override(int port, const maple_cond *cond) {
    if (port < 0 || port > 3) return;
    g_override_on[port] = cond != NULL;
    if (cond) g_override[port] = *cond;
}

/* ports B-D as the session's memory-card count has them (vmucards.h): a
 * controller with the card in socket 1, or nothing */
static void layout_other_ports(void) {
    int n = vmucards_session_count();
    for (int p = 1; p < 4; p++) {
        memset(g_slots[p], 0, sizeof g_slots[p]);
        if (p < n) {
            g_slots[p][0] = DEV_CONTROLLER;
            g_slots[p][1] = DEV_VMU;
        }
    }
}

void maple_init(sh4_ctx *c) {
    (void)c;
    if (!g_inited) {
        sh4rt_mmio_register(MAPLE_BASE, MAPLE_SIZE, maple_read, maple_write, NULL);
        atexit(maple_shutdown);   /* stop rumble, close the VMU image */
        g_inited = 1;
    }
    memset(g_regs, 0, sizeof g_regs);
    memset(g_slots, 0, sizeof g_slots);
    g_slots[0][0] = DEV_CONTROLLER;
    g_slots[0][1] = DEV_VMU;
    const char *jp = getenv("ILLBLEED_JUMPPACK");
    const char *lg = getenv("ILLBLEED_MAPLE_LOG");
    g_log_frames = lg ? strtol(lg, NULL, 0) : 0;
    if (!(jp && jp[0] == '0')) g_slots[0][2] = DEV_JUMPPACK;

    /* the memory cards: unit k in port k's socket 1, each its own file; what
     * Settings > Saves staged for a card (a restore, deletions) is done first,
     * before the game can read it, for every card, plugged in this run or not
     * (the page manages any card with a file; vmucards.c) */
    vmu_close();
    int n = vmucards_session_begin();
    layout_other_ports();
    vmucards_apply_all_pending(NULL, 0);
    for (int k = 0; k < n; k++) {
        char path[1024];
        vmucards_card_path(k, path, sizeof path);
        int r = vmu_open_unit(k, path);
        if (k == 0)
            fprintf(stderr, "[maple] port A: controller + VMU (%s%s)%s\n", path, r ? ", NOT persisted" : "",
                    g_slots[0][2] ? " + Jump Pack" : "");
        else
            fprintf(stderr, "[maple] port %c: controller + VMU (%s%s)\n", 'A' + k, path, r ? ", NOT persisted" : "");
    }
}

void maple_shutdown(void) {
    if (g_dma_count)
        fprintf(stderr, "[maple] %llu DMAs, %llu frames\n", (unsigned long long)g_dma_count,
                (unsigned long long)g_frame_count);
    g_dma_count = g_frame_count = 0;
    vmu_close();
    maple_input_shutdown();
}

/* ---- save states (savestate.c): bus registers, attached devices, held pad
 * conditions, Jump Pack auto-stop ---- */
#include "savestate.h"
void maple_state_io(ss_io *io) {
    SS_VAR(io, g_regs);
    SS_VAR(io, g_slots);
    /* ports B-D hold this session's memory cards, whatever the state had
     * (the game sees a card come or go as on a Dreamcast) */
    if (ss_loading(io)) layout_other_ports();
    SS_VAR(io, g_override_on);
    SS_VAR(io, g_override);
    SS_VAR(io, g_vib_autostop);
    SS_VAR(io, g_dma_count);
    SS_VAR(io, g_frame_count);
}
