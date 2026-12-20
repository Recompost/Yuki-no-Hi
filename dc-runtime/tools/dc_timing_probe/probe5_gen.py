#!/usr/bin/env python3
"""Generated data for hardware probe disc 5 (probe5.s).

Original work, MIT licence (part of illbleed-recomp).

Writes into <out>/gen/:

  qr_tables.s     QR tables for dclib/qr.s (qrgen.py; version / level / mask
                  from the build's defines)
  probe5_data.s   the AICA command lists (init, tone sequence for the optional
                  filter page), the tone names, the test-tone samples and the
                  ARM7 program (contention loops during the sound-RAM clear)
  tones.txt       what the optional filter page plays, step by step, with the
                  register values (for the audio capture's analysis)

AICA command lists (probe5.s run_list): (op << 24 | address, value)
  0 register write, 1 sound RAM write (32 bits), 4 wait (address = ms),
  0x20 status row (value = tone name index), 0x7F end
"""
import os
import struct
import sys
import math

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qrgen  # noqa: E402
import probe4_gen as g4  # noqa: E402  (ArmAsm)

# sound RAM layout (byte offsets) used by disc 5
ARM_PAR = 0x100            # +0 mode (0 spin, 1 load/store loop), +4 iteration count
ARM_DATA = 0x8000          # what the ARM's loop loads
PART_START = 0x10000       # partial clear range (ARM program below it)
SINE_SA = 0x1F0000         # test samples (written by the filter page only)
SAW_SA = 0x1F1000
SINE_LEN = 44              # 44100 / 44 = 1002 Hz at OCT 0 FNS 0
SAW_LEN = 64               # 689 Hz at OCT 0


def arm_program():
    A = g4.ArmAsm()
    A.b("reset")
    for _ in range(7):
        A.b("hang")
    A.label("hang")
    A.b("hang")
    A.org(0x200)
    A.label("reset")
    A.mov(1, imm=ARM_PAR)
    A.ldr(0, 1, 0)                     # mode
    A.ldr_const(9, ARM_PAR + 4)        # count
    A.mov(10, imm=ARM_DATA)
    A.mov(2, imm=0)
    A.dp("cmp", 0, 0, imm=0)
    A.b("spin", cond="eq")
    A.label("loop")                    # load, count, store the count
    A.ldr(3, 10, 0)
    A.dp("add", 2, 2, imm=1)
    A.str_(2, 9, 0)
    A.b("loop")
    A.label("spin")
    A.b("spin")
    blob = A.assemble()
    assert len(blob) < ARM_DATA
    return blob


# ---------------------------------------------------------------------------
# AICA lists
# ---------------------------------------------------------------------------
def list_init():
    """ARM7 held, MVOL 0 (silent), all channels keyed off, DSP program cleared"""
    out = [("w", 0x2C00, 1), ("w", 0x2800, 0)]
    for ch in range(64):
        out.append(("w", ch * 0x80 + 0x00, 0x8000))
        out.append(("w", ch * 0x80 + 0x14, 0x1F))
        out.append(("w", ch * 0x80 + 0x24, 0))
        out.append(("w", ch * 0x80 + 0x20, 0))
    out += [("w", 0x3400 + 16 * s + 4 * k, 0) for s in range(128) for k in (2, 0, 1, 3)]
    out += [("t", 20, 0)]
    return out


TONE_NAMES = []


def tone_regs(ch=0, sa=SINE_SA, length=SINE_LEN, noise=0, oct_=0, fns=0, ar=31, d1r=0, d2r=0, rr=31,
              dl=0, krs=15, tl=16, lpoff=1, q=4, flv=(0x1FF8,) * 5, frates=(0, 0, 0, 0)):
    b = ch * 0x80
    w0 = (noise << 10) | (1 << 9) | (0 << 7) | ((sa >> 16) & 0x7F)   # PCM16, loop
    regs = [
        (b + 0x04, sa & 0xFFFF), (b + 0x08, 0), (b + 0x0C, length),
        (b + 0x10, (d2r << 11) | (d1r << 6) | ar),
        (b + 0x14, (krs << 10) | (dl << 5) | rr),
        (b + 0x18, ((oct_ & 15) << 11) | fns),
        (b + 0x1C, 0), (b + 0x20, 0),
        (b + 0x24, 15 << 8),                                   # DISDL 15, centre
        (b + 0x28, (tl << 8) | (lpoff << 5) | q),
    ]
    regs += [(b + 0x2C + 4 * i, v) for i, v in enumerate(flv)]
    far, fd1r, fd2r, frr = frates
    regs += [(b + 0x40, (far << 8) | fd1r), (b + 0x44, (fd2r << 8) | frr)]
    regs.append((b + 0x00, w0))
    return regs, w0


def tone_step(name, on_ms, off_ms, **kw):
    idx = len(TONE_NAMES)
    TONE_NAMES.append((name, on_ms, off_ms, kw))
    regs, w0 = tone_regs(**kw)
    out = [("n", 0, idx)]
    out += [("w", r, v) for r, v in regs]
    out += [("w", 0x0000, w0 | 0x4000 | 0x8000)]      # KYONB + KYONEX
    out += [("t", on_ms, 0)]
    out += [("w", 0x0000, w0 | 0x8000)]               # key off
    out += [("t", off_ms, 0)]
    return out


GAME_ENV = dict(ar=31, d1r=0, d2r=0, rr=9, dl=0, krs=0, q=4, lpoff=0,
                flv=(0x1902, 0x1FF8, 0x1FF8, 0x1FF8, 0x1FF8), frates=(21, 25, 25, 25))


def list_tones():
    TONE_NAMES.clear()
    out = [("w", 0x2800, 0x000F)]                     # MVOL 15
    for _ in range(3):
        out += tone_step("SYNC BEEP 1 KHZ", 150, 150)
    out += tone_step("SINE 1 KHZ FILTER OFF", 2000, 500)
    out += tone_step("NOISE FILTER OFF", 2000, 500, noise=1)
    out += tone_step("NOISE FLV 1902 Q4", 2000, 500, noise=1, lpoff=0, q=4, flv=(0x1902,) * 5)
    out += tone_step("NOISE FLV 1902 Q0", 2000, 500, noise=1, lpoff=0, q=0, flv=(0x1902,) * 5)
    for f in (0x1000, 0x1400, 0x1800, 0x1C00, 0x1FF8):
        out += tone_step(f"NOISE FLV {f:04X} Q4", 1500, 300, noise=1, lpoff=0, q=4, flv=(f,) * 5)
    for q in (0, 4, 8, 16, 24, 31):
        out += tone_step(f"NOISE FLV 1800 Q{q}", 1500, 300, noise=1, lpoff=0, q=q, flv=(0x1800,) * 5)
    out += tone_step("SAW GAME ENV FLV 1902>1FF8", 1500, 1500, sa=SAW_SA, length=SAW_LEN, oct_=-1, fns=329,
                     **GAME_ENV)
    out += tone_step("NOISE GAME ENV", 1500, 1500, noise=1, oct_=-1, fns=329, **GAME_ENV)
    out += tone_step("SAW FILTER OFF (REF)", 1500, 500, sa=SAW_SA, length=SAW_LEN, oct_=-1, fns=329)
    for _ in range(3):
        out += tone_step("SYNC BEEP 1 KHZ", 150, 150)
    out += [("w", 0x2800, 0), ("w", 0x0000, 0x8000)]
    return out


def samples():
    sine = [int(round(0x4000 * math.sin(2 * math.pi * i / SINE_LEN))) for i in range(SINE_LEN)]
    saw = [int(round(0x4000 * (2 * i / SAW_LEN - 1))) for i in range(SAW_LEN)]
    out = []
    for base, s in ((SINE_SA, sine), (SAW_SA, saw)):
        s = s + [0] * (-len(s) % 2)
        for i in range(0, len(s), 2):
            out.append(("m", base + 2 * i, (s[i] & 0xFFFF) | ((s[i + 1] & 0xFFFF) << 16)))
    return out


def emit_list(name, cmds):
    codes = {"w": 0, "m": 1, "t": 4, "n": 0x20}
    L = ["    .align 4", f"{name}:"]
    for op, a, v in cmds:
        if op == "t":
            L.append(f"    .long 0x{(4 << 24) | a:08X}, 0")
        else:
            L.append(f"    .long 0x{(codes[op] << 24) | a:08X}, 0x{v & 0xFFFFFFFF:08X}")
    L.append("    .long 0x7F000000, 0")
    return L


def emit(gen, qr_ver=15, qr_ecc="M", qr_mask=0):
    spec = qrgen.Spec(qr_ver, qr_ecc, qr_mask)
    consts, data = spec.asm()
    with open(os.path.join(gen, "qr_tables.s"), "w") as f:
        f.write(consts)
    with open(os.path.join(gen, "qr_tables_data.s"), "w") as f:
        f.write(data)
    blob = arm_program()
    with open(os.path.join(gen, "arm5.bin"), "wb") as f:
        f.write(blob)
    tones = list_tones()
    L = ["! generated by probe5_gen.py (do not edit)",
         f"    .equ ARM_PAR,    0x{ARM_PAR:X}",
         f"    .equ ARM_DATA,   0x{ARM_DATA:X}",
         f"    .equ PART_START, 0x{PART_START:X}",
         f"    .equ N_TONES,    {len(TONE_NAMES)}"]
    L += emit_list("aica_init_list", list_init())
    L += emit_list("tone_samples", samples())
    L += emit_list("tone_list", tones)
    L += ["    .align 4", "tone_name_tab:"]
    L += [f"    .long tone_n{i}" for i in range(len(TONE_NAMES))]
    for i, (nm, *_r) in enumerate(TONE_NAMES):
        assert len(nm) <= 30
        L.append(f'tone_n{i}: .asciz "{nm}"')
    L += ["    .align 4", "arm_blob:", '    .incbin "arm5.bin"', "arm_blob_end:", "    .align 4"]
    with open(os.path.join(gen, "probe5_data.s"), "w") as f:
        f.write("\n".join(L) + "\n")
    # what the filter page plays
    T = ["# probe disc 5, optional page 6: the tone sequence (channel 0, DISDL 15, MVOL 15)",
         "# step  on_ms  off_ms  name  | settings (others: PCM16 loop, AR31 D1R0 D2R0 RR31 KRS15 TL16, filter off)"]
    t = 0
    for i, (nm, on, off, kw) in enumerate(TONE_NAMES):
        T.append(f"{i:2d} t={t / 1000:6.2f}s {on:5d} {off:5d}  {nm:30s} | {kw}")
        t += on + off
    T.append(f"# total {t / 1000:.1f} s (plus register writes)")
    with open(os.path.join(gen, "tones.txt"), "w") as f:
        f.write("\n".join(T) + "\n")
    return spec


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    s = emit(out)
    print(open(os.path.join(out, "tones.txt")).read())
