/* The stick as the D-pad in the bonus minigame (minigame.h): the 8-way
 * mapping with its dead zone; the guest side ORs the bits into the
 * condition only with the option on and only while game mode 7 / program 0
 * runs, never in other modes; the preset values. */
#include "minigame.h"
#include "hostopt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_EQ(a, b) do { \
    long long a_ = (long long)(a), b_ = (long long)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

#define U MG_DC_UP
#define D MG_DC_DOWN
#define L MG_DC_LEFT
#define R MG_DC_RIGHT

/* the stick at an angle (degrees, 0 = right, 90 = up) and a tilt 0..1, as maple_input.c's axis() makes it */
static uint32_t at(double deg, double tilt) {
    double r = deg * 3.14159265358979 / 180.0;
    double x = cos(r) * tilt, y = -sin(r) * tilt;   /* Dreamcast y: down positive */
    long jx = lround(128.0 + x * 127.5), jy = lround(128.0 + y * 127.5);
    if (jx < 0) jx = 0;
    if (jx > 255) jx = 255;
    if (jy < 0) jy = 0;
    if (jy > 255) jy = 255;
    return minigame_stick_bits((uint8_t)jx, (uint8_t)jy);
}

static void mapping(void) {
    /* centre and inside the dead zone: nothing */
    CHECK_EQ(minigame_stick_bits(0x80, 0x80), 0);
    CHECK_EQ(minigame_stick_bits(0x80 + 47, 0x80), 0);
    CHECK_EQ(minigame_stick_bits(0x80, 0x80 - 47), 0);
    CHECK_EQ(minigame_stick_bits(0x80 + 33, 0x80 + 33), 0);   /* radius 46.7 */
    for (int a = 0; a < 360; a += 5) CHECK_EQ(at(a, 0.3), 0);
    /* just past it */
    CHECK_EQ(minigame_stick_bits(0x80 + 48, 0x80), R);
    CHECK_EQ(minigame_stick_bits(0x80 - 48, 0x80), L);
    CHECK_EQ(minigame_stick_bits(0x80, 0x80 - 48), U);
    CHECK_EQ(minigame_stick_bits(0x80, 0x80 + 48), D);
    /* full tilt on the axes (the byte range ends: 0 and 255) */
    CHECK_EQ(minigame_stick_bits(255, 0x80), R);
    CHECK_EQ(minigame_stick_bits(0, 0x80), L);
    CHECK_EQ(minigame_stick_bits(0x80, 0), U);
    CHECK_EQ(minigame_stick_bits(0x80, 255), D);
    /* the 8 directions, each 45-degree sector centred on its direction */
    static const uint32_t dir8[8] = {R, U | R, U, U | L, L, D | L, D, D | R};
    for (int k = 0; k < 8; k++) {
        for (int off = -20; off <= 20; off += 5) {
            CHECK_EQ(at(k * 45 + off, 1.0), dir8[k]);
            CHECK_EQ(at(k * 45 + off, 0.6), dir8[k]);
        }
    }
    /* the sector edges at 22.5 degrees */
    CHECK_EQ(at(21.5, 1.0), R);
    CHECK_EQ(at(23.5, 1.0), U | R);
    CHECK_EQ(at(66.5, 1.0), U | R);
    CHECK_EQ(at(68.5, 1.0), U);
    /* WASD: full tilt on an axis or a diagonal (kbm.c, 0.7071 each) */
    CHECK_EQ(minigame_stick_bits(0x80, 0x80 - 127), U);   /* W */
    CHECK_EQ(minigame_stick_bits(0x80 - 128, 0x80), L);   /* A */
    CHECK_EQ(at(225, 1.0), D | L);                        /* S + A */
    /* never two opposite directions */
    for (int x = 0; x < 256; x += 3)
        for (int y = 0; y < 256; y += 3) {
            uint32_t b = minigame_stick_bits((uint8_t)x, (uint8_t)y);
            CHECK(!((b & U) && (b & D)) && !((b & L) && (b & R)) && !(b & ~0xF0u));
        }
}

static uint8_t *g_ram;
static void wr16(uint32_t a, uint16_t v) { memcpy(g_ram + SH4_RAM_OFF(a), &v, 2); }
static void wr32(uint32_t a, uint32_t v) { memcpy(g_ram + SH4_RAM_OFF(a), &v, 4); }

static void guest(void) {
    g_ram = (uint8_t *)calloc(16u << 20, 1);
    if (!g_ram) { g_fail++; return; }
    sh4_ctx c;
    memset(&c, 0, sizeof c);
    c.ram = g_ram;
    uint16_t b;
    uint64_t vb = 100;
    /* the minigame: mode 7, program 0 */
    wr16(MG_MODE_WORD, MG_MODE_MINI);
    wr32(MG_PROGRAM, 0);
    CHECK(minigame_running(g_ram));
    /* off: the condition unchanged */
    g_hostopt.minigame_stick_dpad = 0;
    b = 0xFFFF;
    minigame_dpad_poll(&c, 0, &b, 0, 0x80, vb++);
    CHECK_EQ(b, 0xFFFF);
    /* on: stick left = Left pressed (active low), the other buttons kept */
    g_hostopt.minigame_stick_dpad = 1;
    b = 0xFFFF;
    minigame_dpad_poll(&c, 0, &b, 0, 0x80, vb++);
    CHECK_EQ(b, 0xFFFF & ~MG_DC_LEFT);
    b = (uint16_t)~0x0004u;   /* A held */
    minigame_dpad_poll(&c, 0, &b, 255, 255, vb++);
    CHECK_EQ(b, (uint16_t)~(0x0004u | MG_DC_RIGHT | MG_DC_DOWN));
    /* the D-pad and the stick: ORed */
    b = (uint16_t)~MG_DC_UP;
    minigame_dpad_poll(&c, 0, &b, 255, 0x80, vb++);
    CHECK_EQ(b, (uint16_t)~(MG_DC_UP | MG_DC_RIGHT));
    b = (uint16_t)~MG_DC_LEFT;   /* the D-pad left, the stick centred: left */
    minigame_dpad_poll(&c, 0, &b, 0x80, 0x80, vb++);
    CHECK_EQ(b, (uint16_t)~MG_DC_LEFT);
    /* another port (a pad there): the same */
    b = 0xFFFF;
    minigame_dpad_poll(&c, 2, &b, 0x80, 0, vb++);
    CHECK_EQ(b, (uint16_t)~MG_DC_UP);
    /* other modes: nothing (play 2, the title 4, mode 7's other value) */
    static const int16_t modes[] = {0, 1, 2, 3, 4, 5, 6, 8, -1};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        wr16(MG_MODE_WORD, (uint16_t)modes[i]);
        b = 0xFFFF;
        minigame_dpad_poll(&c, 0, &b, 0, 0, vb++);
        CHECK_EQ(b, 0xFFFF);
    }
    wr16(MG_MODE_WORD, MG_MODE_MINI);
    wr32(MG_PROGRAM, 1);
    b = 0xFFFF;
    minigame_dpad_poll(&c, 0, &b, 0, 0x80, vb++);
    CHECK_EQ(b, 0xFFFF);
    /* the high half of the mode word's neighbour does not count */
    wr32(MG_PROGRAM, 0);
    wr16(MG_MODE_WORD + 2, 0x14);
    b = 0xFFFF;
    minigame_dpad_poll(&c, 0, &b, 0, 0x80, vb++);
    CHECK_EQ(b, 0xFFFF & ~MG_DC_LEFT);
    /* no RAM: nothing */
    sh4_ctx none;
    memset(&none, 0, sizeof none);
    b = 0xFFFF;
    minigame_dpad_poll(&none, 0, &b, 0, 0x80, vb++);
    minigame_dpad_poll(NULL, 0, &b, 0, 0x80, vb++);
    CHECK_EQ(b, 0xFFFF);
    g_hostopt.minigame_stick_dpad = 0;
    free(g_ram);
}

static void preset(void) {
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "minigame_stick_dpad"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "minigame_stick_dpad"), 0);
    g_hostopt.minigame_stick_dpad = 0;
    int base = hostopt_guest_modified();
    g_hostopt.minigame_stick_dpad = 1;
    CHECK(hostopt_guest_modified());
    g_hostopt.minigame_stick_dpad = 0;
    CHECK_EQ(hostopt_guest_modified(), base);
}

int main(void) {
    mapping();
    guest();
    preset();
    printf("test_minigame: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
