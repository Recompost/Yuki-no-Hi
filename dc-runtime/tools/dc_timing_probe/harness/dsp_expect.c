/* Expected values for probe disc 2's AICA DSP page, from this repository's
 * AICA model: runtime/src/aica_dsp.c (the effect DSP) and aica_voice.c (the
 * channels that feed MIXS).  Nothing of the model is duplicated here: this
 * file only applies the disc's register and sound RAM writes the way
 * runtime/src/aica.c does (register file image, KYONEX, program re-decode on
 * COEF/MADRS/MPRO writes, TEMP/MEMS writes into the DSP) and runs the
 * per-sample loop of aica.c's mix(): channels -> MIXS sums, DSP step on the
 * previous sample's MIXS, latch.
 *
 * Original work, MIT licence (part of illbleed-recomp).
 *
 *   dsp_expect <dsp_script.txt>      (written by probe2_gen.py)
 *
 * Script lines (hex numbers):
 *   w <reg> <v16>     AICA register write        m <addr> <v32>  sound RAM write
 *   z <addr> <n>      n zero words                k <addr> <n>    n marker words
 *   t <ms> 0          run ms * 44.1 samples       s <addr> <n>    scan for non-marker words
 *   r <kind> <addr>   print a result: kind 0 sound RAM word, 1 register, 2 MIXS (20 bits),
 *                     3 MEMS (24 bits)
 * Output: "R <kind> <addr> <value>" and "S <addr> <count> <first>".
 */
#include "../../../runtime/src/aica_dsp.h"
#include "../../../runtime/src/aica_voice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARK32 0x5A5A5A5Au

static uint8_t g_ram[AICA_RAM_SIZE];
static uint8_t g_regs[0x8000];
static aica_voice g_voice[64];
static aica_dsp g_dsp;
static int g_dirty = 1;
static int g_kyonex;        /* aica.c: KYONEX takes effect at the next sample */
static uint32_t g_clock;    /* global sample counter (envelope clock) */

static uint16_t reg16(uint32_t o) { return (uint16_t)(g_regs[o] | g_regs[o + 1] << 8); }
static void set16(uint32_t o, uint16_t v) { g_regs[o] = (uint8_t)v; g_regs[o + 1] = (uint8_t)(v >> 8); }

/* aica.c key_channels() */
static void key_channels(void) {
    for (unsigned ch = 0; ch < 64; ch++) {
        aica_voice *v = &g_voice[ch];
        int on = (reg16(ch * 0x80u) & 0x4000) != 0;
        if (on && v->phase == EG_RELEASE) {
            aica_vregs r;
            aica_vregs_decode(&r, &g_regs[ch * 0x80u]);
            aica_voice_key_on(v, &r, g_ram);
        } else if (!on && v->phase != EG_RELEASE) {
            aica_voice_key_off(v);
        }
    }
}

/* aica.c write16(), the parts the disc uses */
static void reg_write(uint32_t o, uint16_t v) {
    if (o < 0x2000) {
        set16(o, (o & 0x7F) == 0 ? (uint16_t)(v & 0x7FFF) : v);
        if ((o & 0x7F) == 0 && (v & 0x8000)) g_kyonex = 1;   /* at the next sample */
        return;
    }
    set16(o, v);
    if (o >= 0x3000 && o < 0x3C00) g_dirty = 1;
    else if (o >= 0x4000 && o < 0x45C8) aica_dsp_reg_write(&g_dsp, o, v);
}

/* aica.c mix(), without the output stage */
static void sample(void) {
    if (g_kyonex) { g_kyonex = 0; key_channels(); }
    for (unsigned ch = 0; ch < 64; ch++) {
        aica_voice *v = &g_voice[ch];
        if (!v->active) continue;
        aica_vregs r;
        aica_vregs_decode(&r, &g_regs[ch * 0x80u]);
        int32_t l, rt, send;
        aica_voice_step(v, &r, g_ram, &l, &rt, &send, 0, g_clock);
        if (send) aica_dsp_send(&g_dsp, r.isel, send);
    }
    if (g_dirty) { aica_dsp_load_program(&g_dsp, g_regs); g_dirty = 0; }
    aica_dsp_set_ring(&g_dsp, reg16(0x2804));
    aica_dsp_step(&g_dsp, g_ram, AICA_RAM_MASK);
    aica_dsp_latch_mixs(&g_dsp);
    g_clock++;
}

static uint32_t ram32(uint32_t a) {
    a &= AICA_RAM_MASK & ~3u;
    return (uint32_t)g_ram[a] | (uint32_t)g_ram[a + 1] << 8 | (uint32_t)g_ram[a + 2] << 16 | (uint32_t)g_ram[a + 3] << 24;
}
static void ram_w32(uint32_t a, uint32_t v) {
    a &= AICA_RAM_MASK & ~3u;
    for (int i = 0; i < 4; i++) g_ram[a + i] = (uint8_t)(v >> (8 * i));
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s dsp_script.txt\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "r");
    if (!f) { perror(argv[1]); return 1; }
    aica_dsp_init(&g_dsp);
    for (int i = 0; i < 64; i++) aica_voice_init(&g_voice[i]);
    char line[256];
    uint64_t samples = 0;
    while (fgets(line, sizeof line, f)) {
        char op;
        unsigned a, b;
        if (line[0] == '#' || sscanf(line, " %c %x %x", &op, &a, &b) != 3) continue;
        switch (op) {
        case 'w': reg_write(a & 0x7FFE, (uint16_t)b); break;
        case 'm': ram_w32(a, b); break;
        case 'z': for (unsigned i = 0; i < b; i++) ram_w32(a + 4 * i, 0); break;
        case 'k': for (unsigned i = 0; i < b; i++) ram_w32(a + 4 * i, MARK32); break;
        case 't': {
            unsigned n = a * 441u / 10u;
            for (unsigned i = 0; i < n; i++) sample();
            samples += n;
            break;
        }
        case 's': {
            unsigned cnt = 0, first = 0;
            for (unsigned i = 0; i < b; i++) {
                uint32_t v = ram32(a + 4 * i);
                if (v != MARK32) { if (!cnt) first = a + 4 * i; cnt++; }
            }
            printf("S %06X %u %06X\n", a, cnt, first);
            break;
        }
        case 'r': {
            uint32_t v = 0;
            if (a == 0) v = (uint16_t)(g_ram[b & AICA_RAM_MASK] | g_ram[(b + 1) & AICA_RAM_MASK] << 8);
            else if (a == 1) { uint16_t t; v = aica_dsp_reg_read(&g_dsp, b, &t) ? t : reg16(b & 0x7FFE); }
            else if (a == 2) v = (uint32_t)g_dsp.mixs[((b - 0x4500) >> 3) & 15] & 0xFFFFFu;
            else {   /* 3: MEMS, 24 bits from its two registers (probe disc 4) */
                uint16_t lo = 0, hi = 0;
                aica_dsp_reg_read(&g_dsp, b, &lo);
                aica_dsp_reg_read(&g_dsp, b + 4, &hi);
                v = ((uint32_t)hi << 8 | (lo & 0xFFu)) & 0xFFFFFFu;
            }
            printf("R %u %06X %08X\n", a, b, v);
            break;
        }
        }
    }
    fclose(f);
    fprintf(stderr, "dsp_expect: %llu samples, DSP program %d steps, MIXS wraps %llu\n",
            (unsigned long long)samples, g_dsp.last, (unsigned long long)g_dsp.mixs_wraps);
    return 0;
}
