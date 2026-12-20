/* Indirect control flow and exception-like instructions. */
#include "sh4.h"
#include "sh4rt.h"
#include "sh4interp.h"
#include "watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* provided by the generated dispatch.c */
extern const uint32_t sh4_func_addrs[];
extern const sh4_func sh4_func_ptrs[];
extern const uint32_t sh4_func_count;

#define UNRESOLVED_ABORT_LIMIT 1000

static sh4_func lookup_bsearch(uint32_t addr) {
    uint32_t lo = 0, hi = sh4_func_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t a = sh4_func_addrs[mid];
        if (a == addr) return sh4_func_ptrs[mid];
        if (a < addr) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

/* Address -> function hash (open addressing, linear probing, load <= 1/4),
 * built on first use from the sorted table.  Indirect calls are frequent
 * enough that the binary search's ~13 dependent cache misses showed up in
 * profiles.  Key 0 marks an empty slot (no function lives at address 0). */
static uint32_t *g_hkey;
static sh4_func *g_hval;
static uint32_t g_hmask, g_hshift;

static inline uint32_t hash_slot(uint32_t addr) {
    return ((addr >> 1) * 0x9E3779B1u) >> g_hshift;
}

static void hash_build(void) {
    uint32_t bits = 4;
    while ((1u << bits) < 4u * sh4_func_count + 16u) bits++;
    uint32_t size = 1u << bits;
    g_hkey = (uint32_t *)calloc(size, sizeof *g_hkey);
    g_hval = (sh4_func *)calloc(size, sizeof *g_hval);
    if (!g_hkey || !g_hval) { fprintf(stderr, "[dispatch] out of memory\n"); abort(); }
    g_hmask = size - 1;
    g_hshift = 32 - bits;
    for (uint32_t i = 0; i < sh4_func_count; i++) {
        uint32_t a = sh4_func_addrs[i];
        if (!a) continue;   /* never looked up through the hash (see lookup_exact) */
        uint32_t s = hash_slot(a);
        while (g_hkey[s] && g_hkey[s] != a) s = (s + 1) & g_hmask;
        g_hkey[s] = a;
        g_hval[s] = sh4_func_ptrs[i];
    }
}

static sh4_func lookup_exact(uint32_t addr) {
    if (!g_hkey) {
        if (sh4_func_count == 0 || addr == 0) return lookup_bsearch(addr);
        hash_build();
    }
    if (addr == 0) return lookup_bsearch(addr);
    for (uint32_t s = hash_slot(addr);; s = (s + 1) & g_hmask) {
        uint32_t k = g_hkey[s];
        if (k == addr) return g_hval[s];
        if (!k) return NULL;
    }
}

/* ------------------------------------------------------------------------
 * Code copied at run time.  Shinobi's syIntInit copies its exception and
 * interrupt stubs (syIntISRRTE, syIntExpISRTop, syIntISRTop) to VBR+0x000,
 * +0x100 and +0x600, below the executable, so the CPU's vector addresses
 * have no translation.  For a RAM address below 0x8C010000 we look for the
 * same 32 bytes inside the loaded executable at a translated function entry
 * and use that function.  Results (including misses) are cached and
 * revalidated against the current RAM contents on every lookup.
 * ---------------------------------------------------------------------- */
#define COPY_MATCH_BYTES 32u
#define COPY_CACHE 64
#define IMAGE_BASE 0x8C010000u

static const uint8_t *g_ram;
static struct { uint32_t addr; uint8_t bytes[COPY_MATCH_BYTES]; sh4_func f; int used; } g_copy[COPY_CACHE];
static int g_copy_next;

void sh4rt_dispatch_init(sh4_ctx *c) { g_ram = c->ram; }

static sh4_func lookup_copy(uint32_t canon) {
    if (!g_ram || canon < 0x8C000000u || canon >= IMAGE_BASE || sh4_func_count == 0) return NULL;
    const uint8_t *cur = g_ram + SH4_RAM_OFF(canon);
    for (int i = 0; i < COPY_CACHE; i++)
        if (g_copy[i].used && g_copy[i].addr == canon &&
            memcmp(g_copy[i].bytes, cur, COPY_MATCH_BYTES) == 0)
            return g_copy[i].f;

    sh4_func found = NULL;
    uint32_t src = 0;
    static const uint8_t zero[COPY_MATCH_BYTES];
    if (memcmp(cur, zero, COPY_MATCH_BYTES) != 0) {
        uint32_t end = sh4_func_addrs[sh4_func_count - 1] + 0x10000u;
        if (end > 0x8D000000u - COPY_MATCH_BYTES) end = 0x8D000000u - COPY_MATCH_BYTES;
        for (uint32_t a = IMAGE_BASE; a < end; a += 2) {
            const uint8_t *p = g_ram + SH4_RAM_OFF(a);
            if (p[0] == cur[0] && p[1] == cur[1] && memcmp(p, cur, COPY_MATCH_BYTES) == 0) {
                sh4_func f = lookup_exact(a);
                if (f) { found = f; src = a; break; }
            }
        }
    }
    int slot = g_copy_next++ % COPY_CACHE;
    g_copy[slot].used = 1;
    g_copy[slot].addr = canon;
    memcpy(g_copy[slot].bytes, cur, COPY_MATCH_BYTES);
    g_copy[slot].f = found;
    if (found)
        fprintf(stderr, "[dispatch] 0x%08X holds a copy of translated code at 0x%08X\n", canon, src);
    return found;
}

sh4_func sh4_lookup(uint32_t addr) {
    sh4_func f = lookup_exact(addr);
    if (f) return f;
    /* main RAM aliases (P0/P2/P3, other area-3 mirrors) -> canonical P1 0x8Cxxxxxx */
    if (SH4_IS_RAM(addr)) {
        uint32_t canon = 0x8C000000u | SH4_RAM_OFF(addr);
        if (canon != addr && (f = lookup_exact(canon)) != NULL) return f;
        return lookup_copy(canon);
    }
    return NULL;
}

void sh4_call(sh4_ctx *c, uint32_t target) {
    static unsigned unresolved;
    sh4_func f = sh4_lookup(target);
    if (f) { f(c); return; }

    /* BIOS vectors live below the executable; RAM aliases (0xAC..., 0x0C...)
     * above it are game code, never syscalls. */
    uint32_t canon = SH4_IS_RAM(target) ? (0x8C000000u | SH4_RAM_OFF(target)) : target;
    if (canon < 0x8C010000u || (!SH4_IS_RAM(target) && (target & 0xE0000000u) == 0xA0000000u)) {
        sh4_hle_syscall(c, target);
        return;
    }
    /* game code in RAM without a translation: interpret it (interp.c logs the
     * entry point once and records it in interp_entries.txt) */
    if (sh4_interp_fallback(c, target)) return;
    unresolved++;
    fprintf(stderr,
            "[dispatch] unresolved indirect call to 0x%08X (#%u, pr=0x%08X): "
            "add 0x%08X to config/extra_functions.txt and re-run recomp\n",
            target, unresolved, c->pr, canon);
    if (unresolved >= UNRESOLVED_ABORT_LIMIT) {
        fprintf(stderr, "[dispatch] too many unresolved indirect calls, aborting\n");
        if (watchdog_enabled()) pvr_stop_game(c, "too many calls to code with no translation");   /* never returns */
        abort();
    }
}

/* TRAPA #imm: SSR=SR, SPC=PC+2, SGR=R15, TRA=imm<<2, EXPEVT=0x160,
 * SR.MD=SR.RB=SR.BL=1, PC=VBR+0x100.  If the general exception handler was
 * translated we enter it (its RTE returns here); otherwise just log. */
void sh4_trapa(sh4_ctx *c, uint32_t imm, uint32_t pc) {
    static unsigned count;
    uint32_t handler = c->vbr + 0x100u;
    sh4_func f = sh4_lookup(handler);
    if (count++ < 32)
        fprintf(stderr, "[trapa] #0x%02X at 0x%08X -> handler 0x%08X%s\n", imm & 0xFFu, pc,
                handler, f ? "" : " (not translated, ignored)");
    if (!f) return;
    c->ssr = sh4_get_sr(c);
    c->spc = pc + 2;
    c->sgr = c->r[15];
    sh4rt_reg_set(0xFF000020u, (imm & 0xFFu) << 2); /* TRA */
    sh4rt_reg_set(0xFF000024u, 0x160u);             /* EXPEVT */
    sh4_set_sr(c, sh4_get_sr(c) | 0x70000000u);
    f(c);
}

/* sh4_sleep lives in sched.c (it fast-forwards to the next event). */

/* RTE: SR = SSR (PC = SPC is the caller's concern: we simply return). */
void sh4_rte(sh4_ctx *c, uint32_t pc) {
    (void)pc;
    sh4_set_sr(c, c->ssr);
}

void sh4_illegal(sh4_ctx *c, uint32_t pc) {
    fprintf(stderr, "[fatal] illegal instruction at 0x%08X (pr=0x%08X r15=0x%08X)\n", pc,
            c->pr, c->r[15]);
    fflush(stderr);
    if (watchdog_enabled()) {   /* a message, a bug report and a closed window instead of a crash (watchdog.h) */
        char why[96];
        snprintf(why, sizeof why, "illegal instruction at 0x%08X (pr=0x%08X)", pc, c->pr);
        pvr_stop_game(c, why);
    }
    abort();
}

void sh4_bad_jump(sh4_ctx *c, uint32_t pc, uint32_t target) {
    fprintf(stderr, "[fatal] bad jump at 0x%08X to 0x%08X (pr=0x%08X r15=0x%08X)\n", pc, target,
            c->pr, c->r[15]);
    fflush(stderr);
    if (watchdog_enabled()) {
        char why[96];
        snprintf(why, sizeof why, "a jump to no code: 0x%08X from 0x%08X", target, pc);
        pvr_stop_game(c, why);
    }
    abort();
}
