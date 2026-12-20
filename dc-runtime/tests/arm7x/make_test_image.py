#!/usr/bin/env python3
"""Writes a synthetic ARM7 program for test_arm7x (runtime/tests/test_arm7x.c):
a bare image loaded at address 0 and its entry list, for recomp/arm7_recomp.py.

  python -I tests/arm7x/make_test_image.py <out.bin> <out_entries.txt> [seed]

The program exercises what the translation must reproduce exactly: every
data-processing opcode with immediate, immediate-shift and register-shift
operands, all conditions, S and flag effects; multiplies; word/byte/
halfword/signed loads and stores with pre/post indexing and write-back;
LDM/STM (all four modes, write-back, user-bank ^); SWP; MRS/MSR; SWI and
undefined-instruction handlers; BL calls and returns by MOV, LDM and LDR
pc; a jump table (ADD pc); FIQ masking and unmasking; bus accesses at
0x800000 (the test's bus raises and clears FIQ on writes); self-modifying
code (an instruction rewritten before it runs, then restored); and jump-table
targets left out of the entry list (untranslated: the interpreter runs them).

Registers: r0-r7 random work; r9 = data window base (0x6000); r10 = bus
base (0x800000); r11 = scratch address; r13 = stack (SVC 0x7F00, FIQ
0x7E00, UND 0x7D00); r14 = link.  Nothing here is game data.
"""
import random
import struct
import sys

COND_AL = 14
DATA = 0x6000          # data window (0x400 bytes), above the code
IO = 0x800000


class Asm:
    def __init__(self):
        self.words = {}
        self.pc = 0
        self.fix = []      # (pc, label, kind)
        self.labels = {}
        self.entries = set()
        self.hidden = set()     # reached only through a jump table: left to the interpreter

    def emit(self, w):
        self.words[self.pc] = w & 0xFFFFFFFF
        self.pc += 4

    def label(self, name):
        self.labels[name] = self.pc

    def b(self, name, cond=COND_AL, link=False):
        self.fix.append((self.pc, name, cond, link))
        self.emit(0)

    def resolve(self):
        for pc, name, cond, link in self.fix:
            off = (self.labels[name] - (pc + 8)) >> 2
            self.words[pc] = (cond << 28) | (0x0B000000 if link else 0x0A000000) | (off & 0xFFFFFF)

    def image(self):
        top = max(self.words) + 4
        return b''.join(struct.pack('<I', self.words.get(a, 0)) for a in range(0, top, 4))


def dp(op, rd, rn, op2, s=0, cond=COND_AL, imm=False):
    return (cond << 28) | (0x02000000 if imm else 0) | (op << 21) | (s << 20) | (rn << 16) | (rd << 12) | op2


def imm8(v, rot=0):
    return (rot << 8) | (v & 255)


def mov_imm(rd, v, cond=COND_AL):
    """MOV rd, #v for v an 8-bit value rotated by an even amount"""
    for rot in range(16):
        x = ((v << (2 * rot)) | (v >> (32 - 2 * rot))) & 0xFFFFFFFF if rot else v
        if x < 256:
            return dp(13, rd, 0, imm8(x, rot), cond=cond, imm=True)
    raise ValueError(hex(v))


def ldst(load, rd, rn, off, byte=0, pre=1, up=1, wb=0, cond=COND_AL):
    return (cond << 28) | 0x04000000 | (pre << 24) | (up << 23) | (byte << 22) | (wb << 21) | (load << 20) | \
        (rn << 16) | (rd << 12) | (off & 0xFFF)


def ldst_reg(load, rd, rn, rm, sh=0, typ=0, byte=0, pre=1, up=1, wb=0, cond=COND_AL):
    return (cond << 28) | 0x06000000 | (pre << 24) | (up << 23) | (byte << 22) | (wb << 21) | (load << 20) | \
        (rn << 16) | (rd << 12) | (sh << 7) | (typ << 5) | rm


def half(load, rd, rn, off, sh, pre=1, up=1, wb=0, cond=COND_AL):
    return (cond << 28) | (pre << 24) | (up << 23) | (1 << 22) | (wb << 21) | (load << 20) | (rn << 16) | \
        (rd << 12) | ((off >> 4) << 8) | 0x90 | (sh << 5) | (off & 15)


def ldm(load, rn, regs, pre, up, wb=0, s=0, cond=COND_AL):
    return (cond << 28) | 0x08000000 | (pre << 24) | (up << 23) | (s << 22) | (wb << 21) | (load << 20) | \
        (rn << 16) | regs


def main():
    out_bin, out_ent = sys.argv[1], sys.argv[2]
    rnd = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 7)
    A = Asm()
    # vectors
    for name in ('reset', 'undef_h', 'swi_h', 'hang', 'hang', 'hang', 'hang', 'fiq_h'):
        A.b(name)
    A.pc = 0x40
    A.label('hang')
    A.b('hang')
    # FIQ handler: count in r8 (banked), acknowledge on the bus, return
    A.label('fiq_h')
    A.emit(dp(4, 8, 8, imm8(1), imm=True))                  # add r8, r8, #1
    A.emit(ldst(0, 8, 10, 0x10))                            # str r8, [r10, #0x10]: clears the FIQ line
    A.emit(ldst(1, 9, 10, 0x20))                            # ldr r9 (FIQ bank), [r10, #0x20]
    A.emit(dp(2, 15, 14, imm8(4), s=1, imm=True))         # subs pc, lr, #4
    # undefined handler: movs pc, lr
    A.label('undef_h')
    A.emit(dp(4, 0, 0, imm8(1), imm=True))                  # add r0, r0, #1
    A.emit(dp(13, 15, 0, 14, s=1))                          # movs pc, lr
    # SWI handler: stack, work, ldmfd sp!, {r0, r1, pc}^
    A.label('swi_h')
    A.emit(ldm(0, 13, 0x4003, pre=1, up=0, wb=1))           # stmfd sp!, {r0, r1, lr}
    A.emit(dp(4, 1, 1, imm8(3), imm=True))
    A.emit(mov_imm(0, 0x55))
    A.emit(ldm(1, 13, 0x8003, pre=0, up=1, wb=1, s=1))      # ldmfd sp!, {r0, r1, pc}^
    # subroutines
    A.label('sub_mov')
    A.emit(dp(4, 2, 2, imm8(7), imm=True))
    A.emit(dp(13, 15, 0, 14))                               # mov pc, lr
    A.label('sub_ldm')
    A.emit(ldm(0, 13, 0x4010, pre=1, up=0, wb=1))           # stmfd sp!, {r4, lr}
    A.emit(dp(1, 4, 4, 3))                                  # eor r4, r4, r3
    A.emit(dp(4, 3, 3, 4))                                  # add r3, r3, r4
    A.emit(ldm(1, 13, 0x8010, pre=0, up=1, wb=1))           # ldmfd sp!, {r4, pc}
    A.label('sub_ldr')
    A.emit(ldst(0, 14, 13, 4, pre=1, up=0, wb=1))           # str lr, [sp, #-4]!
    A.emit(dp(12, 5, 5, imm8(1, 4), imm=True))              # orr r5, r5, #0x01000000
    A.emit(ldst(1, 15, 13, 4, pre=0, up=1))                 # ldr pc, [sp], #4
    # reset: stacks per mode, constants
    A.label('reset')
    A.emit(dp(13, 0, 0, imm8(0xD1), imm=True) | (0 << 16))  # mov r0, #0xD1
    A.emit(0xE121F000)                                      # msr cpsr_c, r0 (FIQ mode, I+F)
    A.emit(mov_imm(13, 0x7E00))
    A.emit(mov_imm(8, 0))
    A.emit(mov_imm(10, IO))
    A.emit(mov_imm(0, 0xDB))
    A.emit(0xE121F000)                                      # UND mode
    A.emit(mov_imm(13, 0x7D00))
    A.emit(mov_imm(0, 0x93))                                # SVC, I set, F clear
    A.emit(0xE121F000)
    A.emit(mov_imm(13, 0x7F00))
    A.emit(mov_imm(9, DATA))
    A.emit(mov_imm(10, IO))
    A.label('main')
    A.entries.add(A.pc)
    smc_done = False
    tables = 0
    for i in range(2400):
        k = rnd.random()
        c = rnd.choice([COND_AL] * 6 + list(range(14)))
        r = lambda: rnd.randrange(8)
        if k < 0.40:                                        # data processing
            op = rnd.randrange(16)
            s = rnd.randrange(2) if op < 8 or op > 11 else 1
            form = rnd.randrange(3)
            if form == 0:
                op2, imm = imm8(rnd.randrange(256), rnd.randrange(16)), True
            elif form == 1:
                op2, imm = (rnd.randrange(32) << 7) | (rnd.randrange(4) << 5) | r(), False
            else:
                op2, imm = (r() << 8) | (rnd.randrange(4) << 5) | 0x10 | r(), False
            A.emit(dp(op, r(), r(), op2, s=s, cond=c, imm=imm))
        elif k < 0.46:                                      # multiplies
            m = rnd.randrange(3)
            rd, rn, rs, rm = rnd.sample(range(8), 4)
            if m == 0:
                A.emit((c << 28) | (rnd.randrange(2) << 21) | (rnd.randrange(2) << 20) | (rd << 16) | (rn << 12) |
                       (rs << 8) | 0x90 | rm)
            else:
                A.emit((c << 28) | 0x00800000 | (rnd.randrange(2) << 22) | (rnd.randrange(2) << 21) |
                       (rnd.randrange(2) << 20) | (rd << 16) | (rn << 12) | (rs << 8) | 0x90 | rm)
        elif k < 0.62:                                      # loads / stores in the data window
            A.emit(dp(0, 11, rnd.randrange(8), imm8(0xFF, 15), imm=True))   # and r11, rX, #0x3FC
            A.emit(dp(4, 11, 11, 9))                                         # add r11, r11, r9
            t = rnd.randrange(5)
            if t == 0:
                A.emit(ldst(rnd.randrange(2), r(), 11, rnd.randrange(0x40), byte=rnd.randrange(2),
                            pre=rnd.randrange(2), wb=rnd.randrange(2), cond=c))
            elif t == 1:
                A.emit(ldst_reg(rnd.randrange(2), r(), 11, 11, sh=0, typ=rnd.choice([1, 2]), byte=rnd.randrange(2),
                                pre=1, up=0, cond=c))
            elif t == 2:
                A.emit(half(rnd.randrange(2), r(), 11, rnd.randrange(0x40) & ~1, rnd.choice([1, 2, 3]),
                            pre=rnd.randrange(2), wb=rnd.randrange(2), cond=c))
            elif t == 3:
                regs = rnd.randrange(1, 256)
                A.emit(ldm(rnd.randrange(2), 11, regs, rnd.randrange(2), 1, wb=rnd.randrange(2), cond=c))
            else:
                A.emit((c << 28) | 0x01000090 | (rnd.randrange(2) << 22) | (11 << 16) | (r() << 12) | r())  # swp
        elif k < 0.67:                                      # bus: reads, and writes that raise FIQ
            if rnd.random() < 0.5:
                A.emit(ldst(1, r(), 10, rnd.choice([0x20, 0x24, 0x28]), byte=rnd.randrange(2), cond=c))
            else:
                A.emit(ldst(0, r(), 10, 0x14, cond=c))       # str: FIQ line = bit 0
        elif k < 0.72:                                      # FIQ unmask / mask, flags
            t = rnd.randrange(4)
            if t == 0:
                A.emit(mov_imm(11, 0x13))
                A.emit(0xE121F00B)                          # msr cpsr_c, r11: SVC, FIQ unmasked
            elif t == 1:
                A.emit(mov_imm(11, 0x53))
                A.emit(0xE121F00B)                          # FIQ masked
            elif t == 2:
                A.emit(0xE10F0000 | (r() << 12))            # mrs rX, cpsr
            else:
                A.emit(0xE128F000 | r())                    # msr cpsr_f, rX
        elif k < 0.80:                                      # calls
            A.b(rnd.choice(['sub_mov', 'sub_ldm', 'sub_ldr']), cond=c, link=True)
            A.entries.add(A.pc)
        elif k < 0.85:                                      # forward branch
            name = 'f%d' % i
            A.b(name, cond=c)
            for _ in range(rnd.randrange(1, 4)):
                A.emit(dp(4, r(), r(), imm8(rnd.randrange(256)), imm=True))
            A.label(name)
            A.entries.add(A.pc)
        elif k < 0.87:                                      # SWI / undefined
            A.emit((c << 28) | (0x0F000000 if rnd.random() < 0.7 else 0x06000010) | rnd.randrange(0x100))
            A.entries.add(A.pc)
        elif k < 0.89 and tables < 6:                       # jump table
            tables += 1
            A.emit(dp(0, 11, r(), imm8(3), imm=True))       # and r11, rX, #3
            A.emit(dp(4, 15, 15, (2 << 7) | 11))            # add pc, pc, r11, lsl #2
            A.emit(dp(4, 0, 0, imm8(1), imm=True))          # (skipped)
            name = 'jt%d' % i
            for j in range(4):
                A.hidden.add(A.pc)
                A.b('%s_%d' % (name, j))
            for j in range(4):
                A.label('%s_%d' % (name, j))
                A.hidden.add(A.pc)
                A.emit(dp(4, j, j, imm8(j + 1), imm=True))
                A.b(name + '_end')
            A.label(name + '_end')
            A.entries.add(A.pc)
        elif k < 0.90 and not smc_done:                     # self-modifying code
            smc_done = True
            # r11 = address of the target; store a new instruction; run it; restore
            A.emit(dp(4, 11, 15, imm8(12), imm=True))       # add r11, pc, #12 -> the target (+20)
            A.emit(0xE59F0004)                              # ldr r0, [pc, #4] -> the new word (+16)
            A.emit(ldst(0, 0, 11, 0))                       # str r0, [r11]
            A.emit(0xEA000000)                              # b over the literal
            A.emit(0xE3A010AB)                              # literal: mov r1, #0xAB
            A.emit(0xE3A010CD)                              # target: mov r1, #0xCD (replaced by #0xAB)
            A.emit(dp(4, 2, 1, 0))                          # add r2, r1, r0 (r1 = 0xAB on hardware)
            A.emit(0xE59F0004)                              # ldr r0, [pc, #4] -> the original (+40)
            A.emit(ldst(0, 0, 11, 0))                       # str r0, [r11]: restored
            A.emit(0xEA000000)
            A.emit(0xE3A010CD)                              # literal: the original
            A.entries.add(A.pc)
        else:
            A.emit(dp(13, r(), 0, imm8(rnd.randrange(256), rnd.randrange(16)), imm=True))
    A.b('main')
    A.resolve()
    if A.pc >= DATA:
        raise SystemExit('program too large')
    open(out_bin, 'wb').write(A.image())
    with open(out_ent, 'w') as f:
        for e in sorted((A.entries | set(A.labels.values())) - A.hidden):
            f.write('0x%X\n' % e)


if __name__ == '__main__':
    main()
