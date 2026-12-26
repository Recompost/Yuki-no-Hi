/* Shared declarations of the Maple bus modules (maple.c, maple_vmu.c,
 * maple_input.c).  Not used outside runtime/src. */
#ifndef MAPLE_INTERNAL_H
#define MAPLE_INTERNAL_H

#include <stdint.h>

#include "sh4rt.h"

/* Function codes as the Katana SDK numbers them (KDD_FUNC_*): the function
 * word of a frame read as its four bytes in memory order, most significant
 * first.  (KallistiOS reads the same word little-endian: 0x01000000 etc.) */
#define MAPLE_FN_CONTROLLER 0x00000001u
#define MAPLE_FN_STORAGE    0x00000002u
#define MAPLE_FN_LCD        0x00000004u
#define MAPLE_FN_CLOCK      0x00000008u
#define MAPLE_FN_VIBRATION  0x00000100u

/* command codes (host -> device) */
#define MAPLE_CMD_DEVINFO   0x01
#define MAPLE_CMD_ALLINFO   0x02
#define MAPLE_CMD_RESET     0x03
#define MAPLE_CMD_KILL      0x04
#define MAPLE_CMD_GETCOND   0x09
#define MAPLE_CMD_GETMINFO  0x0A
#define MAPLE_CMD_BREAD     0x0B
#define MAPLE_CMD_BWRITE    0x0C
#define MAPLE_CMD_GETLERR   0x0D   /* "block sync" / get last error */
#define MAPLE_CMD_SETCOND   0x0E

/* response codes (device -> host) */
#define MAPLE_RES_DEVINFO   0x05
#define MAPLE_RES_ALLINFO   0x06
#define MAPLE_RES_OK        0x07
#define MAPLE_RES_DATA      0x08
#define MAPLE_RES_FILEERR   0xFB
#define MAPLE_RES_AGAIN     0xFC
#define MAPLE_RES_BADCMD    0xFD
#define MAPLE_RES_BADFUNC   0xFE

/* one command frame, as the device sees it */
typedef struct {
    uint8_t cmd, dest, origin, nwords;  /* nwords: data words after the command word */
    const uint8_t *data;                /* nwords * 4 bytes, memory order */
} maple_req;

/* a response under construction: the header's code and the payload words */
typedef struct {
    uint8_t code;
    uint32_t nbytes;                    /* payload bytes, a multiple of 4 when sent */
    uint8_t data[1024];
} maple_resp;

/* request helpers */
uint32_t maple_req_func(const maple_req *rq);     /* data word 0 as an SDK function code */
void maple_resp_func(maple_resp *rs, uint32_t fn);
void maple_resp_bytes(maple_resp *rs, const void *src, uint32_t n);
void maple_resp_u8(maple_resp *rs, uint8_t v);
void maple_resp_u16(maple_resp *rs, uint16_t v); /* little-endian */
void maple_resp_padded(maple_resp *rs, const char *s, uint32_t width); /* space-padded text, width <= 80 */

/* ---- VMU (maple_vmu.c) ---- */
#define VMU_BLOCK_SIZE  512u
#define VMU_BLOCKS      256u
#define VMU_IMAGE_SIZE  (VMU_BLOCK_SIZE * VMU_BLOCKS)   /* 128 KiB */

#define VMU_UNITS       4                               /* cards: one per controller port (vmucards.h) */

int vmu_open(const char *path);            /* unit 0 (the others closed); 0 = persisted, 1 = in memory only */
int vmu_open_unit(int unit, const char *path);   /* 0 = persisted to path, 1 = in memory only */
void vmu_close(void);                      /* every unit */
void vmu_format(uint8_t *image);           /* write an empty, standard-format filesystem */
void vmu_handle(const maple_req *rq, maple_resp *rs);  /* unit 0: storage / LCD / clock */
void vmu_handle_unit(int unit, const maple_req *rq, maple_resp *rs);
int vmu_unit_open(int unit);
void maple_card_out(int port, uint32_t dmas);   /* maple.c: the port's card is out for so many DMAs (0: in) */
uint32_t maple_card_out_left(int port);
#define MAPLE_CARD_OUT 60u                      /* the DMAs a card is out after a state load (maple_vmu.c) */
/* open and its file is the card; 0 when the game has a blank card in memory
 * only (the file the wrong size, or not creatable: "NOT persisted") */
int vmu_unit_persisted(int unit);
/* any thread: a copy of the unit's image as the game sees it, its block
 * writes so far and the guest vblanks since the last one (-1: none; the
 * count stands still while the emulation is paused, so a save paused
 * half-way still counts as recent); -1 when not open */
int vmu_unit_snapshot(int unit, uint8_t *out, long long *writes, long long *idle_vbl);
long long vmu_unit_idle_vbl(int unit);   /* vblanks since its last write, -1 none */
#define VMU_QUIET_VBL 120u                /* no block written for this long: the game's save is done */
int vmu_cards_busy(void);                 /* any port's card written less than VMU_QUIET_VBL ago */

/* ---- host input (maple_input.c); maple_cond is declared in sh4rt.h ---- */
void maple_input_poll(sh4_ctx *c, int port, maple_cond *out);   /* c: guest RAM (input scripts) */
void maple_input_rumble(int port, int level /*0..7*/, uint32_t ms);
void maple_input_shutdown(void);
#ifdef _WIN32
/* tests only: XInputGetState / XInputSetState replaced by fakes (same
 * signatures), host input on; no real pad is touched */
void maple_input_test_xinput(void *get_state, void *set_state);
#endif

#endif
