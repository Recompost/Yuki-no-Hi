#!/usr/bin/env python3
"""Ahead-of-time translation of an ARM7 sound driver (the AICA's ARM7DI,
ARMv4, ARM state) into C for runtime/src/arm7x.c.

  python -I recomp/arm7_recomp.py --drv extracted/files/AMAZON/MANATEE.DRV \
         --entries config/arm7_entries.txt --out <build>/arm7x_driver.c

The image is the file minus its 0x20-byte "SDRV" header (sdDrvInit uploads
it to sound RAM 0).  Run at build time by CMake: the output is derived from
the user's game files and must not be committed.  Without the driver file
it writes an image with no translation (the runtime then interprets).

Discovery: recursive descent from the eight exception vectors and the
addresses in --entries (entry points found at run time with
ILLBLEED_ARM7_COVERAGE, which indirect jumps hide from a static walk),
following fall-through and direct branch targets.  Only words reached this
way are translated, so data and literal pools are not.

Emission (see emit): contiguous runs of instruction words, cut at every BL
target, become chunks, one C function each with every instruction an entry.
Each instruction is the interpreter's arm7_exec() on its constant word
(runtime/src/arm7_exec.h), so the compiler folds the decode and the
semantics, cycle costs and bus order are the interpreter's.  After each
instruction the code stops where the interpreter's arm7_run would (cycle
budget), returns after anything that could make an FIQ deliverable or modify
translated code, and follows the PC: gotos inside the chunk, a C call for a
BL (continuing after it only if the callee comes back to the return address
with nothing pending), a tail call for a branch into another chunk, else a
return (to the C caller or the dispatcher, which resumes from r[15]).

--raw --symbol make a test image (tests/arm7x/make_test_image.py).
"""
import argparse
import os
import struct
import sys

HEADER = 0x20
MAX_CHUNK = 512           # instructions per C function


def fnv1a64(b):
    h = 0xCBF29CE484222325
    for x in b:
        h ^= x
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def cls(w):
    return (w >> 25) & 7


def cond(w):
    return w >> 28


def is_undefined(w):
    c = cls(w)
    return (c in (2, 3) and (w & 0x02000010) == 0x02000010) or c == 6 or (c == 7 and not (w >> 24) & 1)


def is_swi(w):
    return cls(w) == 7 and (w >> 24) & 1


def branch_target(pc, w):
    off = ((w & 0xFFFFFF) ^ 0x800000) - 0x800000
    return (pc + 8 + off * 4) & 0xFFFFFFFF


def is_memory(w):
    """may access the bus or sound RAM (over-approximate)"""
    c = cls(w)
    if c in (2, 3):
        return not is_undefined(w)
    if c == 4:
        return True
    return c == 0 and (w & 0x90) == 0x90


def changes_cpsr_control(w):
    """may change the mode or the I/F bits (over-approximate): then return to
    the dispatcher, which checks for a deliverable FIQ"""
    c = cls(w)
    if is_undefined(w) or is_swi(w):
        return True
    if c == 0 and (w & 0x0FB0FFF0) == 0x0120F000:
        return True                                   # MSR register
    if c == 1 and (w & 0x0FB0F000) == 0x0320F000:
        return True                                   # MSR immediate
    if c in (0, 1) and (w >> 20) & 1 and ((w >> 12) & 15) == 15:
        return True                                   # S with Rd = PC: CPSR = SPSR
    if c == 4 and (w >> 22) & 1:
        return True                                   # LDM/STM ^
    return False


def always_leaves(w):
    """with condition AL: control never falls through to the next word"""
    if cond(w) != 14:
        return False
    c = cls(w)
    if c == 5:
        return not (w >> 24) & 1                       # B (BL returns)
    if is_undefined(w):
        return True
    if is_swi(w):
        return False                                   # the handler returns past it
    rd = (w >> 12) & 15
    if c in (0, 1):
        if c == 0 and (w & 0x90) == 0x90:
            if (w & 0x0FC000F0) == 0x90 or (w & 0x0F8000F0) == 0x00800090 or (w & 0x0FB00FF0) == 0x01000090:
                return False                           # multiplies, SWP
            if w & 0x60:
                return bool((w >> 20) & 1) and rd == 15  # LDRH/LDRSB/LDRSH pc
        if (w & 0x0FBF0FFF) == 0x010F0000 or (w & 0x0FB0FFF0) == 0x0120F000 or (w & 0x0FB0F000) == 0x0320F000:
            return False                               # MRS / MSR
        op = (w >> 21) & 15
        return not (8 <= op <= 11) and rd == 15
    if c in (2, 3):
        return bool((w >> 20) & 1) and rd == 15
    if c == 4:
        return bool((w >> 20) & 1) and bool(w & 0x8000)
    return False


def discover(words, seeds):
    n = len(words)
    seen = set()
    work = list(seeds)
    while work:
        pc = work.pop()
        while 0 <= pc < n * 4 and not (pc & 3) and pc not in seen:
            seen.add(pc)
            w = words[pc // 4]
            if cls(w) == 5:
                work.append(branch_target(pc, w))
            if always_leaves(w):
                break
            pc += 4
    return sorted(seen)


def calls_of(words, addrs):
    """BL targets: function entries, where chunks may start"""
    return {branch_target(pc, words[pc // 4]) for pc in addrs
            if cls(words[pc // 4]) == 5 and (words[pc // 4] >> 24) & 1}


def chunks_of(addrs, starts, max_chunk):
    """contiguous runs of instruction words, cut at every function entry (BL
    target: calls enter a chunk at its head) and at max_chunk"""
    out = []
    for a in addrs:
        if out and out[-1][-1] + 4 == a and len(out[-1]) < max_chunk and a not in starts:
            out[-1].append(a)
        else:
            out.append([a])
    return out


def read_entries(path):
    out = []
    if not path or not os.path.exists(path):
        return out
    for line in open(path):
        line = line.split('#', 1)[0].strip()
        if line:
            out.append(int(line.split()[0], 0))
    return out


def emit(out, name, image, words, chunks, symbol='arm7x_builtin_image'):
    """One C function per chunk (chunks start at every BL target), on the
    real CPU struct.  Every instruction has a label; entering at the chunk's
    first word skips the switch (head = 1), any other entry goes through it.

    After each instruction, in this order: stop if the budget is spent
    (exactly where arm7_run stops); after a load/store return if an FIQ
    became deliverable or translated code was written; after a possible
    CPSR mode/mask change return; then follow r[15]:
      - the next word: fall through;
      - a direct branch target in the chunk: goto;
      - a BL: call the target's chunk (while valid) as a C function, and
        continue after the BL when it returns with r[15] at the return
        address, the budget left and nothing pending; else return (and past
        ARM7X_MAX_DEPTH nested calls: a BL that never returns nests frames);
      - B to another chunk: tail call it (while valid);
      - anything else: an indirect target in the chunk through its switch,
        else return (to the C caller, which checks r[15], or the
        dispatcher, which looks it up).
    Returning is always safe: the state is complete after every instruction
    and the dispatcher resumes from r[15]."""
    ninsns = sum(len(c) for c in chunks)
    chunk_of = {}
    for i, ch in enumerate(chunks):
        for pc in ch:
            chunk_of[pc] = i
    L = []
    L.append('/* GENERATED by recomp/arm7_recomp.py from %s: do not edit, do not commit\n' % name)
    L.append(' * (derived from the game\'s files).  %d instructions in %d chunks. */\n' % (ninsns, len(chunks)))
    L.append('#include "arm7x.h"\n#define ARM7_EXEC_TU drv\n#include "arm7_exec.h"\n\n')
    L.append('#define X_FLUSH (a->instructions += ni)\n')
    L.append('#define X_EXIT do { X_FLUSH; return spent; } while (0)\n')
    L.append('#define X_FIQ(a) ((a)->fiq_line && !((a)->cpsr & ARM7_F))\n\n')
    for ch in chunks:
        L.append('static int x_%05X(arm7 *a, int spent, int cycles, int head);\n' % ch[0])
    L.append('\n')

    def jump(src, t):
        """C statement: continue at t (a jump, not a call)"""
        if t not in chunk_of:
            return 'X_EXIT;'
        if chunk_of[t] == src:
            return 'goto L%05X;' % t
        k = chunk_of[t]
        return '{ X_FLUSH; if (arm7x_chunk_ok[%d]) return x_%05X(a, spent, cycles, %d); return spent; }' \
            % (k, chunks[k][0], int(t == chunks[k][0]))

    for ci, ch in enumerate(chunks):
        lo, hi = ch[0], ch[-1] + 4
        L.append('static int x_%05X(arm7 *a, int spent, int cycles, int head) {\n' % lo)
        L.append('    unsigned ni = 0;\n')
        L.append('    if (head) goto L%05X;\n' % lo)
        L.append('X_LOCAL:\n    switch (a->r[15]) {\n')
        for pc in ch:
            L.append('    case 0x%Xu: goto L%05X;\n' % (pc, pc))
        L.append('    default: X_EXIT;\n    }\n')
        for pc in ch:
            w = words[pc // 4]
            nx = pc + 4
            L.append('L%05X: a->r[15] = 0x%Xu; ni++; spent += arm7_exec(a, 0x%Xu, 0x%08Xu);\n' % (pc, nx, pc, w))
            L.append('    if (spent >= cycles) X_EXIT;\n')
            if is_memory(w):
                L.append('    if (X_FIQ(a) || arm7x_dirty) X_EXIT;\n')
            if changes_cpsr_control(w):
                L.append('    X_EXIT;\n')
                continue
            t = branch_target(pc, w) if cls(w) == 5 else None
            link = t is not None and (w >> 24) & 1
            if link and t in chunk_of and t == chunks[chunk_of[t]][0]:
                k = chunk_of[t]
                L.append('    if (a->r[15] != 0x%Xu) {\n' % nx)
                L.append('        if (a->r[15] != 0x%Xu || !arm7x_chunk_ok[%d] || arm7x_depth >= ARM7X_MAX_DEPTH) goto X_LOCAL;\n' % (t, k))
                L.append('        X_FLUSH; ni = 0;\n')
                L.append('        arm7x_depth++; spent = x_%05X(a, spent, cycles, 1); arm7x_depth--;\n' % t)
                L.append('        if (spent >= cycles || a->r[15] != 0x%Xu || X_FIQ(a) || arm7x_dirty) return spent;\n' % nx)
                L.append('    }\n')
            elif t is not None and t != nx:
                L.append('    if (a->r[15] != 0x%Xu) { if (a->r[15] == 0x%Xu) %s goto X_LOCAL; }\n' % (nx, t, jump(ci, t)))
            else:
                L.append('    if (a->r[15] != 0x%Xu) goto X_LOCAL;\n' % nx)
            if nx not in chunk_of or chunk_of[nx] != ci:
                L.append('    %s\n' % jump(ci, nx))
        L.append('}\n\n')
    L.append('static const arm7x_chunk k_chunks[%d] = {\n' % len(chunks))
    for ch in chunks:
        L.append('    {0x%Xu, 0x%Xu, x_%05X},\n' % (ch[0], ch[-1] + 4, ch[0]))
    L.append('};\n\n')
    L.append('static const uint32_t k_words[%d] = {\n' % len(words))
    for i in range(0, len(words), 8):
        L.append('    ' + ', '.join('0x%08Xu' % x for x in words[i:i + 8]) + ',\n')
    L.append('};\n\n')
    L.append('const arm7x_image %s = {"%s", 0x%Xu, 0x%016XULL, k_words, %du, k_chunks, %du};\n'
             % (symbol, name, len(words) * 4, fnv1a64(image[:len(words) * 4]), len(chunks), ninsns))
    tmp = out + '.tmp'
    with open(tmp, 'w', newline='\n') as f:
        f.write(''.join(L))
    os.replace(tmp, out)
    return ninsns


def emit_empty(out, why, symbol='arm7x_builtin_image'):
    tmp = out + '.tmp'
    with open(tmp, 'w', newline='\n') as f:
        f.write('/* GENERATED by recomp/arm7_recomp.py: no driver translated (%s) */\n' % why)
        f.write('#include "arm7x.h"\n\nconst arm7x_image %s = {0};\n' % symbol)
    os.replace(tmp, out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--drv', required=True, help='driver file (SDRV header + image)')
    ap.add_argument('--entries', help='extra entry points, one address per line')
    ap.add_argument('--out', required=True)
    ap.add_argument('--raw', action='store_true', help='the file is a bare image (no SDRV header)')
    ap.add_argument('--symbol', default='arm7x_builtin_image', help='name of the arm7x_image')
    ap.add_argument('--max-chunk', type=int, default=MAX_CHUNK, help='instructions per chunk')
    a = ap.parse_args()
    if not os.path.exists(a.drv):
        emit_empty(a.out, 'driver file not found', a.symbol)
        print('arm7_recomp: %s not found: no translation' % a.drv)
        return 0
    data = open(a.drv, 'rb').read()
    if a.raw:
        image = data
    else:
        if data[:4] != b'SDRV':
            emit_empty(a.out, 'no SDRV header', a.symbol)
            print('arm7_recomp: %s has no SDRV header: no translation' % a.drv)
            return 0
        image = data[HEADER:]
    n = len(image) // 4
    words = list(struct.unpack('<%dI' % n, image[:n * 4]))
    seeds = list(range(0, 0x20, 4))
    extra = [e for e in read_entries(a.entries) if 0 <= e < n * 4 and not (e & 3)]
    addrs = discover(words, seeds + extra)
    chunks = chunks_of(addrs, calls_of(words, addrs), a.max_chunk)
    ninsns = emit(a.out, os.path.basename(a.drv), image, words, chunks, a.symbol)
    print('arm7_recomp: %s: %d instructions in %d chunks (%d extra entries) -> %s'
          % (os.path.basename(a.drv), ninsns, len(chunks), len(extra), a.out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
