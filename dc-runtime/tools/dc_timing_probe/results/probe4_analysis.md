# Probe disc 4 on real hardware: analysis

Hardware run 2026-12-07 (user's Dreamcast, VGA). Transcript:
`hw4_2026-12-07_vga.txt` (all 205 checksummed rows pass, 13 photos = pages 1-13, none
missing). Our runtime's and Flycast's pages: `probe4_expected.txt` (master 9f75a41).
Kernel definitions: `probe4_gen.py` (`define_kernels`, `arm_program`).

Cycle figures are SH-4 performance-counter cycles (`PMC RUNS 1`; 15.999 PMC cycles per
TMU tick on pages 5-10). Every SH-4 kernel iteration includes `dt` + `bf`, which costs
**3** cycles on hardware (EMPTYLP), 2 in our runtime. "Per access" below = (CYC/IT - 3
- other instructions) / U.

Page 13 did not hang: every row finished, TA DMA and TA STR with a 50 ms timeout.

## Page 1: clock

| | Hardware (disc 4, 5 s) | Hardware (disc 3, 20 s) | Our runtime | Flycast |
|---|---|---|---|---|
| CPU cycles per RTC s | 199,494,092 | 199,494,333 | 199,494,333 | 0 (no PMC) |
| TMU ticks per RTC s | 12,468,381.2 (-2529.5 ppm) | 12,468,396.0 (-2528.3) | 12,468,395.8 | 12,499,998.5 |
| VGA vblank Hz by RTC | 59.9382 | 59.9383 | 59.9400 | 59.9452 |
| CCR read after writing 0909 | 0101 | 0101 | 0909 | 0101 |

- The clock repeats disc 3 within the 5 s window's resolution (per-second ticks span
  12,468,369-12,468,395 = 2 ppm). No change to `sh4rt_cpu_hz`.
- VGA: the runtime's field is 3,328,230 CPU cycles; hardware is 3,328,330 by TMU x 16
  (60.0902 Hz by TMU) and 3,328,328-3,328,334 by RTC: ours is 100 cycles (30 ppm) short.
  Free to fix (a constant), invisible in practice (one vblank in ~9 minutes against the
  AICA).
- CCR: the ICI/OCI bits (0x0800, 0x0008) read back 0. Free to fix; the game is not known to
  read CCR.

## Pages 2-4: AICA DSP

**P1 (rows 0-38) matches our model on every row**, including EFREG0, the MIXS2/3
register reads and MEMS3/8/9/10 read directly. Stray writes: 0 (expected 0). So:

- Disc 2's load/stop artefacts are gone with the new loader (MADRS[0] on scratch, MPRO
  word order 3,1,0,2, read while running, stop by clearing word 2 first). This confirms
  that disc 2's 23 differing rows were the probe's fault, not the model's.
- Every item disc 2 left open is now settled in favour of `aica_dsp.c`: the SHFT 2/3
  writes (rows 3, 4, 7, 8), FRC_REG from SHFT 0 (15), ring-buffer same-sample and
  last-sample reads (24, 25), the TEMP delay (26), the float read of 0x3A55 (19: FF5A as
  ours; disc 2's FFC0 was an artefact), ITP ADR+1 (22), the MIXS 127/128 gain (27-30,
  33, 34).
- Rows 39/40 (MEMS11/12, the ring buffer read the same sample / one sample late) change
  every sample, so they are not comparable between runs. Hardware 98C000 / 98BC00 differ by
  0x400, the counter's per-sample step, exactly as ours (675C00 / 675800). This is
  consistent with the model.

**P2 (rows 41-53), memory-read pipeline.** ACC across samples (41), the all-zero step
(42), the even-step MWT (43), IWT at MRD+2 (46) and MEMS15 (51) match. The rest differ.
All the stable values fit one rule:

> The DSP holds the raw 16-bit word of the last memory read in one latch. A read lands
> there 2 steps after an odd-step MRD and stays until the next read lands. IWT converts
> the latch with the **NOFL bit of the step two before the IWT step** (NOFL = 1: << 8;
> NOFL = 0: the float decode). An even-step MRD does read, but its data has not landed by
> MRD+2.

Checks, with D0 = 0x4000, D1 = 0x7FFF, D4 = 0x1234 (`probe2_gen.DATA`); the IWT steps
themselves have NOFL = 0 (`keep()`):

| Row | IWT step (step -2 NOFL) | Latch | Predicted MEMS | Hardware |
|---|---|---|---|---|
| 46/51 MRD+2 | 35 (33: MRD, NOFL 1) | 7FFF | 7FFF00 | 7FFF00, row 8001 |
| 47/52 MRD+3 | 36 (34: NOFL 0) | 7FFF | float(7FFF) = 0007FF | 0007FF, row FFF8 = -0x7FF >> 8 |
| 48/53 MRD+4 | 37 (35: NOFL 0) | 7FFF | 0007FF | 0007FF, row FFF8 |
| 44 even MRD | 20 (18: even MRD, NOFL 1) | 4000 (D0, step 3; D4 not landed yet) | 400000 | row C000 = -0x4000 |
| 45 MRD+1 | 34 (32: NOFL 0) | 1234 (D4 from the even MRD, landed late) | float(1234) = 146800 | row EB98 = -0x1468 |

Our model (a 4-slot ring indexed by step & 3, each slot converted with the MRD's own
NOFL) gives the same as hardware only for IWT at exactly MRD+2 from an odd MRD.

Unresolved: MEMS13 and MEMS14 read directly (rows 49, 50) are EB9800 and FFFB98. These
are the NOFL = 1 and float conversions of **0xEB98**, which is the word the program
itself writes for row 45. So at that moment the latch held a value that the in-program
rows did not show. The latch seems to take up other traffic (the SH-4's G2 reads of the
result words, or an address quirk of the even-step MRD). It varies between samples.

## Pages 5-10: SH-4 kernel costs

Our runtime charges 1 cycle per instruction and nothing per access, so its pages show
instruction counts (e.g. every MMIO read 1.25 per op). Hardware per access, total cycles
including the instruction's own issue:

| Access | Hardware cycles | Ours | Row(s) |
|---|---|---|---|
| Cached load hit / OC-RAM | 1 | 1 | LDHIT, OCRAMLD |
| Load miss (line fill, clean victim) | ~16 | 1 | LDMISS |
| Sequential loads (fill per 32 B) | ~3.2 per load (~18 per line); with `pref` 1.8 | 1 | LDSEQ, PREFLD |
| P2 (uncached) RAM load | 16 (load-use 16.6) | 1 | LDP2, LDUSEP2 |
| VRAM 32-bit load / 64-bit area load / 64-bit FMOV load | 93 / 97.5 / 195 | 1 | VR32LD, VR64LD, VR64LDD |
| PVR register read | 76.4 | 1 | PVRRD |
| System-bus register / G2 FIFO status read | 18.0 | 1 | SBRD, G2FIFO |
| AICA register / sound RAM 32-bit / 16-bit read | 253 / 254 / 182 | ~1 | AICARD, ARAMRD, ARAMRDW |
| TMU read / PMC read | 19.6 / 2.9 | 1 | TMURD, PMCRD |
| Store, copy-back hit / OC-RAM | 1 | 1 | STHITCB, OCRAMST |
| Store, write-through (CCR.CB = 0 in P1) / P2 RAM | 9.7 / 9.6 | 1 | STHITWT, STSEQWT, STP2 |
| One P2 store among 7 ALU ops | +1 (write buffer absorbs it) | 0 | STP2ALU vs ALU8REF |
| Copy-back store miss with dirty victim | ~41 | 1 | CBMISS |
| VRAM 32-bit / 64-bit area store / 64-bit FMOV store | 23.5 / 24.2 / 48.5 | 1 | VR32ST, VR64ST, VR64STD |
| Store-queue burst (32 B) to VRAM 32 / VRAM 64 / RAM | +64 / +70 / +1 over issue | 0 | SQVR32, SQVR64, SQRAM |
| PVR register / system-bus register write | 23.6 / 9.7 | 1 | PVRWR, SBWR |
| AICA register / sound RAM write, no wait (back to back) | 103.7 / 104.2 | 1 | AICAWR, ARAMWR (p. 13) |
| One sound RAM write among 64 adds | posted: the iteration takes 102.4 (68 without it), i.e. the next G2 write waits for the previous one | | ARAMW1 |
| AICA / sound RAM write after a G2 FIFO wait | 120.7 / 121.2 | 4.25 / 5.25 (the poll loop) | AICAWRW, ARAMWRW |
| I-cache miss (32 B line) | +10.3 per line | 0 | IC16K vs IC2K |
| memcpy 32 B plain / with pref + movca.l | 84 / 54 | 19 / 21 | MCPYPL, MCPYMCA |
| ocbwb / ocbi round (store miss + op) | 34 / 26 | 5 | OCBWB, OCBI |
| tas.b on a cached byte | 30 | 1 | TASB |

Pipeline (page 8-10), per operation on hardware, ours in brackets:
- Integer: dual issue is real. nop / add+mov / add+load pairs cost 0.5 each [1]. ADD
  chains and independent ADDs (both EX) cost 1 [1]. Load-use costs nothing extra in these
  loops.
- mul.l / dmuls.l issue every 2 cycles [1]. A mul.l -> sts macl -> mul.l chain costs 6.75
  per pair [2]. mac.w ~2.1 [1].
- Branches: a not-taken bt group (3 instructions) costs 2. A taken bt / bra over a nop
  costs 2-2.5 per group. bsr/jsr + rts with nop slots costs 6 per call [4]. braf costs 3
  [2]. The loop's dt/bf costs 3 [2].
- stc sr + ldc sr: 7 per pair [2]. lds to FPSCR: 4 [1].
- FPU single: FADD/FMUL/FMAC dependent 3, independent 1 [1]. FDIV dependent 12,
  independent 10 (not pipelined) [1]. An FDIV overlaps 16 integer adds completely
  (FDIVOVL 19 = 16 + 3). FSQRT 11 [1]. FIPR dependent 4, independent 1.5 [1]. FTRV
  dependent 7, independent 4 [1]. FSCA 4 [1]. FSRRA dependent 6, independent 3 [1]. FMOV
  1 [1]. lds/float/ftrc/sts chain 8 [4]. fcmp + bt group 3 [3].
- FPU double: FADD/FMUL dependent 8, independent 6 [1]. FDIV 25, FSQRT 24 [1].
  fcnvsd + fcnvds 8 per pair [2]. 64-bit FMOV register, load and store 1 [1].
  FSCHG/FRCHG 1 [1].
- trapa + a 10-instruction handler + rte: 42 per round trip (ours: trapa ignored). TRAP
  163,840 = every trapa taken.
- TMU1 interrupt (one per ~10 us, 2,334 per run): 35 cycles per interrupt for entry + a
  14-instruction handler + RTE, i.e. ~20 cycles of entry/exit. Ours: 0 interrupts (the
  test disc's handler is not translated).

Disc 1's table (timing.md) gave "dependent fadd 2.4, fdiv 8, ftrv 3.2". Those divided
the loop overhead in. The figures above replace them.

### (a) What this means for the SH-4 timing model

The game is paced by vblank (gameplay renders at 60 fps). CPU cycles are observable only
in three ways:

1. A frame that overruns the field (slowdown). On hardware, only if the real cost of a
   frame exceeds 3.33 M cycles.
2. The order of CPU work against interrupts and the ARM7: races such as the boot-time
   "driver busy", and how many SH-4 polls fit between ARM steps.
3. The length of CPU-bound loads: the VRAM clear at boot, sound RAM fills, decompression.

Extra cycles inside a wait-for-vblank or a poll loop are absorbed and invisible.

Per-access costs to add. All of these are on the runtime's slow path (`sh4_mmio_read` /
`sh4_mmio_write`, `sh4_sq_flush`), so one add each costs nothing measurable. **But**
`dma.c` (G2 and CH2 DMA) calls `sh4_mmio_write` / `sh4_mmio_read` per word. Charge the
CPU in a separate entry used only by generated and interpreted code, or pass a flag, or
the DMA paths would bill the CPU.
- G2 (0x00700000-0x00FFFFFF: AICA registers, RTC, sound RAM): reads +252 (32-bit) / +181
  (16-bit). Writes are posted, with a G2 busy-until time stamp: a write waits for
  `g2_busy`, then sets `g2_busy = now + 103`. A read waits for `g2_busy` too. The G2 FIFO
  status (0xA05F688C) reports busy while `now < g2_busy` and costs +17.
- VRAM (area 1) CPU accesses: read +92 (32-bit path), +96 (64-bit path), +194 for a 64-bit
  FMOV; write +23, +47 for a 64-bit FMOV.
- PVR registers (0x005F8000-0x005F9FFF): read +75, write +23. System-bus/Holly registers
  (0x005F6800-0x005F7FFF): read +17, write +9.
- TMU (0xFFD8xxxx) read +19. Leave other on-chip registers alone (PMC +2).
- Store-queue bursts: to VRAM +64 (32-bit path) / +70 (64-bit path), to RAM +1. To the TA:
  see (d).
- Not cheaply: cache misses (~16 per line fill, ~41 for a dirty victim), P2 RAM accesses
  (+15 / +9) and write-through stores (+9). Main RAM is accessed inline on the fast path,
  and modelling these needs a tag check per access. Leave them out unless a game-visible
  need appears. Also check which CCR Illbleed sets: the probe ran P1 write-through (CCR
  0x0909, CB = 0). A copy-back game pays 1 cycle per store hit.
- Static, free at run time: the translator emits one SH4_TICK constant per block. A
  simple per-block scoreboard could replace "1 per instruction": dual issue, FPU latency
  3, FDIV 10-12, FSQRT 11, FTRV 4/7, FIPR 1.5/4, doubles 6-8/24-25, lds fpscr 4, ldc sr 6,
  mul.l 2, bsr/jsr+rts 6, taken branch +1. That needs translator work, a full regenerate
  and a golden re-baseline. Ordinary integer code stays near 1 CPI, so the gain is in
  FPU-heavy blocks (Ninja's transforms).
- Interrupt entry + RTE: add ~20 cycles per delivered interrupt (free).

Before any of this: measure whether it can matter. Count per vblank, in the runtime, the
G2 / VRAM / PVR accesses, the SQ bursts to the TA (`g_sq_ta_count`) and the cycles the
game spends waiting for vblank. If the hardware-cost estimate of a frame stays well under
3.33 M cycles, the per-access costs only shift load times and the SH-4/ARM interleaving.

## Pages 11-12: ARM7

### Cycle cost per instruction class

All rows are in ARM cycles at 22.5792 MHz (512 per sample).

| Row | Body per iteration | Hardware | Our model | Ratio |
|---|---|---|---|---|
| LOOP | subs + bne | 32.50 | 4.00 | 8.1 |
| ALU16 | 16 add + subs + bne | 162.54 | 20.00 | 8.1 |
| LDR8 | 8 ldr + loop | 194.22 | 27.99 | 6.9 |
| STR8 | 8 str + loop | 162.54 | 20.00 | 8.1 |
| LDM2X8 | 2 ldm (8 regs) + loop | 186.19 | 24.00 | 7.8 |
| STM2X8 | 2 stm (8 regs) + loop | 178.80 | 24.00 | 7.5 |
| MUL8 | 8 mul (Rs = 3, m = 1) + loop | 128.00 | 27.99 | 4.6 |
| REGRD8 | 8 ldr from 0x802800 + loop | 193.02 | 27.96 | 6.9 |
| REGWR8 | 8 str to ch 63 FLV0 + loop | 160.96 | 19.96 | 8.1 |
| CALL4 | 4 x (bl + mov pc,lr) + loop | 227.55 | 27.99 | 8.1 |

Every row fits the ARM7's S/N/I cycle decomposition with **one cost per memory access**
(instruction fetch or data, sequential or not) **A = 8.125** (= 65/8; 512/63 = 8.127)
**and one cost per internal cycle I ~ 3.9** (3.70-3.96 by row; 31/8 fits all within
0.4%):

| Row | Accesses x A + I cycles x I | Predicted with A = 65/8, I = 31/8 | Error |
|---|---|---|---|
| LOOP | 4A | 32.50 | 0.0% |
| ALU16 | 20A | 162.50 | 0.0% |
| LDR8 | 20A + 8I | 193.50 | -0.4% |
| STR8 | 20A | 162.50 | 0.0% |
| LDM2X8 | 22A + 2I | 186.50 | +0.2% |
| STM2X8 | 22A | 178.75 | 0.0% |
| MUL8 | 12A + 8I | 128.50 | +0.4% |
| REGRD8 | 20A + 8I | 193.50 | +0.2% |
| REGWR8 | 20A | 162.50 | +1.0% |
| CALL4 | 28A | 227.50 | 0.0% |

So the ARM gets about **63 memory accesses per sample** (2.78 M per second). Pure ALU code
runs at 2.78 MIPS, not 22.6. A wait state, the arbitration slot or a slower core clock
would all look the same from here; only the products are measured. AICA register accesses
from the ARM cost the same as sound RAM (REGRD8 = LDR8, REGWR8 = STR8 within 1%).

### Reset state

The CPSR at the reset vector is 0x200000D3: SVC, I and F set as expected, but the C flag is
set. R13 = 0x0000B000 and R14 = 0x0000689C: reset does not clear the flags or the register
file, so these are left over from whatever ran on the ARM before (the boot ROM's or
openMenu's sound program). BOOTS 1/16 means every release restarts at 0, as ours does.
Ours: 0xD3, 0, 0. The values are undefined on hardware and not observable by a driver that
sets them up, so this is documentation only.

### SH-4 contention

Page 12, the ALU16 kernel; our runtime shows no slowdown on any row.
- The SH-4 reading sound RAM continuously (one read per ~254 cycles, 785 k/s) slows the ARM
  by **6.8%**, about 1.8 ARM cycles per SH-4 read.
- The SH-4 writing sound RAM continuously with FIFO waits (1.65 M/s) slows it by **20.5%**,
  about 2.3 ARM cycles per SH-4 write.
- The SH-4 reading an AICA register continuously: **0.0%**.
- 63 more channels playing (PCM16): **1.6%**, about 8 cycles per sample.
- G2 DMA contention was not measured. It moves words at the same ~104-cycle pace as CPU
  writes, so expect about the same ~20%.

### FIQ

Both FIQ tests (timer A every 64 samples, the sample interrupt) timed out after 3 s on
hardware, as in Flycast. Our runtime completes them (23 and 1,539 FIQs). The FIQ count is
written only when the kernel finishes, so the hardware run cannot tell an FIQ storm (the
interrupt not cleared by the probe's handler: SCIRE write, timer A reload, 0x2D04 = 1,
`subs pc, lr, #4`), from a crash or an FIQ that never fired. This is not a statement
about MANATEE: its FIQ handler works on hardware, and it uses its own sequence. To settle
it, the next disc should count inside the handler (store r8 to the parameter block on each
entry), record a progress counter from the kernel, and try MANATEE's acknowledge order.

### (b) What this means for the ARM7 cost model

The hardware-faithful model in the runtime's units: keep 512 per sample, count in eighths
(4096 per sample), and charge:

| Instruction | Accesses | I cycles | Eighths (A = 65, I = 31) | Now |
|---|---|---|---|---|
| Data processing / MRS / MSR | 1 | 0 | 65 | 1 x 8 |
| ... with a register-specified shift | 1 | 1 | 96 | 2 x 8 |
| ... writing PC | 3 | 0 (+1 with register shift) | 195 | 3 x 8 |
| Condition false (any class) | 1 | 0 | 65 | 1 x 8 |
| B / BL | 3 | 0 | 195 | 3 x 8 |
| LDR / LDRB / LDRH / LDRSx | 2 | 1 | 161 | 3 x 8 |
| LDR to PC | 4 | 1 | 291 | 5 x 8 |
| STR / STRB / STRH | 2 | 0 | 130 | 2 x 8 |
| LDM, n registers | n + 1 | 1 | 65(n+1) + 31 (+130 if PC loaded) | (n + 2) x 8 |
| STM, n registers | n + 1 | 0 | 65(n+1) | (n + 2) x 8 |
| MUL / MLA (m = 1..4 by Rs, MLA +1 I) | 1 | m (+1) | 65 + 31m | 3 x 8 |
| MULL / MLAL (unmeasured) | 1 | m + 1 (+1) | 65 + 31(m+1) | 4 x 8 |
| SWP (unmeasured) | 3 | 1 | 226 | 4 x 8 |
| Exception entry (FIQ, SWI, undefined; unmeasured) | 3 | 0 | 195 | 3 x 8 |

Measured directly: data processing, a false condition (by construction: a fetch), B/BL,
MOV PC, LDR, STR, LDM/STM with 8 registers, MUL with m = 1. The rest follows the ARM7
S/N/I counts with the same two weights. This is unverified for those classes.

How it interacts with the rest:
- MANATEE "never idles" (audio.md: ~10.4 MIPS of real work in our runtime). With these
  weights, it gets ~1.5-2.5 M instructions per second, depending on the mix. So every
  main-loop pass takes 4-8x longer in guest time, and SH-4 -> driver command latency
  grows the same way.
  - This is what the game was written against. It is also directly observable: the
    boot-time "driver busy" race (timing.md), the time to the first sound, the response to
    sdk calls that poll the driver.
  - Host cost falls: the ARM interpreter (most of the 2.0-2.4 ms of AICA host time per
    vblank) would run 4-6x fewer instructions.
- SH-4 contention: a per-sample budget reduction of ~1.8 per SH-4 sound-RAM read and ~2.3
  per write (counted on the SH-4 side per batch), 0 for register reads. It is cheap, but
  worth at most a 20% slowdown during bulk uploads. Low value.
- FIQ: our entry costs 3 (current units). Hardware is probably 3 accesses = 195 eighths,
  unmeasured. FIQ timing on hardware is unresolved (above); keep the current semantics.
- The per-sample budget becomes ~63 accesses. The existing carry (a negative budget rolls
  into the next sample) already handles instructions and loop passes longer than a
  sample.

## Page 13: G2 without the FIFO wait, DMA, TA

| Test | Hardware | Our runtime | Flycast |
|---|---|---|---|
| AICA register write, no wait | 104.1 per write | 1.25 | 8.05 |
| Sound RAM write, no wait | 105.6 per write | 2.25 | 9.05 |
| One sound RAM write + 64 adds | 102.4 per iteration | 67.0 | 520.4 |
| G2 DMA 64 KB to sound RAM | 26.52 cyc/B (7.52 MB/s), Y1 | 4.000 (49.86 MB/s) | 4.004 |
| G2 DMA 64 KB from sound RAM | 39.69 cyc/B (5.02 MB/s), Y1 | 4.000 | 4.004 |
| CH2 DMA 256 KB to texture memory (64-bit) | 0.372 cyc/B (535 MB/s), Y1 | 0.132 (1503 MB/s) | ~0 |
| TA list 256 KB by store queues, to the opaque end of list | 1.642 cyc/B = 52.6 per 32 B unit (121 MB/s), Y1 | 0.625 = 20.0 per unit (CPU issue only) | 4.50 |
| TA list by CH2 DMA | T1: no end of list in 50 ms | 0.133, Y1 | ~0, Y1 |
| TA list by plain 32-bit stores | T1 | T1 | T1 |

- G2 DMA moves a word to sound RAM every ~106 cycles. That is the same pace as CPU
  writes (~104), so the sound-RAM side limits G2, not the 16-bit bus. Reads come back
  at ~159 cycles a word (CPU reads: 254). The first attempt worked: G2APRO was not needed.
- The PMC/TMU ratio on page 13 is 15.98 (15.999 elsewhere): the counter ran 0.12% slow
  during the DMA/TA tests. This is too small to matter here.
- TA by CH2 DMA timing out on hardware is unexplained (CH2 to texture memory worked in the
  same run). Illbleed sends vertices by store queues, so it is not urgent.

### (d) What this means for the DMA/TA timings

- **G2 DMA: 4 -> 26.5 cycles per byte to the AICA, 39.7 from it** (`dma.c`
  `G2_CYCLES_PER_BYTE`, by direction). It costs nothing, and it is observable: the game's
  sound-data uploads take ~6.6x longer, which moves the SH-4 code that waits for the
  completion interrupt and the moment the driver may use the data.
  - The data is still copied at once. Copying it in chunks on the schedule would be needed
    only if a race showed up.
  - timing.md's "4 cycles a byte" entry came from the bus width, not a measurement. The
    hardware has replaced it. The BIOS's G2 wait settings were in effect, and Illbleed
    could program others; check the game's 0x005F78xx writes once.
- **CH2 DMA: `2000 + len/8` -> `len * 3/8`** (0.375 cycles per byte; measured 0.373 with no
  visible setup). Free. Observable only as texture-upload completion time in loads.
- **TA input via store queues: ~52.6 cycles per 32-byte unit** (3.8 M units/s; ours 20,
  i.e. CPU issue only). The FIFO is small, so the CPU most likely stalls when it outruns
  the TA. A free model: per SQ burst to the TA, `now = max(now, ta_free); ta_free = now +
  52` (minus the burst's own ~11 issue cycles if charged as stall).
  - The end-of-list interrupt then comes no earlier than `ta_free`.
  - Observable only if Ninja's vertex traffic per frame times ~41 extra cycles pushes a
    60 fps frame over the field. Measure the per-vblank burst count first.
  - The per-unit cost may depend on the vertex/strip type; the probe used offscreen
    strips.
- The TA DMA timeout and the plain-store timeout need no runtime change (Illbleed uses
  neither; plain stores already time out in ours).

## (c) What this means for the AICA DSP model

- The arithmetic, shifter, conversion, addressing, ring-buffer, TEMP, MIXS and EFREG model
  is right on hardware for every row P1 tests. No change.
- The MRD -> IWT latch rule above is cheap to model exactly: one latch of the raw word,
  conversion by the NOFL of step i-2, worked out when the program is decoded. That costs
  nothing at run time. It changes results only when a program puts an IWT somewhere
  other than MRD+2 or uses an even-step MRD. The manual forbids both, and Sega's tools
  follow the +2 rule.
- Observable? Only if Illbleed's 108-step reverb breaks that rule. Check it once: decode
  the MPRO the game loads (`ILLBLEED_AICA_USAGE=1` prints the program summary). Look for
  any IWT not 2 steps after an odd MRD, any even-step MRD, and any pair where the NOFL of
  step IWT-2 differs from the MRD's. If none, this is documentation only.
- The unexplained latch value seen by the direct MEMS reads should stay documented. It
  needs a dedicated disc (MRD/IWT at every offset 0-6, MRD on even steps, with and without
  SH-4 sound-RAM traffic during the program).

## Ranked runtime changes (benefit vs run-time cost)

The rule is to model only what the game can observe, or what costs nothing at run time.

1. **ARM7 cost weights: A = 65/8 per access, I = 31/8 per internal cycle** (table in (b)).
   - Benefit: hardware-paced sound driver, with command latency and boot timing as on the
     console. 4-6x fewer ARM instructions per guest second.
   - Run-time cost: negative. Most of the ARM's share of AICA host time goes away.
   - Observable: yes. Driver response times, the boot "driver busy" race, time to first
     sound.
   - Risk: it changes golden hashes and audio timing, so validate with the playtest gate
     and audio comparisons.
2. **G2 DMA 26.5 / 39.7 cycles per byte** (direction-dependent constant in `dma.c`).
   - Cost: none.
   - Observable: yes. Sound-data upload completion times are 6.6-9.9x longer.
3. **G2 CPU access costs with posting** (reads +252/+181, writes busy 103, FIFO status
   tied to it, +17 per status read).
   - Cost: none (slow path); keep DMA out of it.
   - Observable: the SH-4 side of every driver handshake and sound-RAM fill, and the
     interleaving with item 1.
4. **TA input rate via store queues, 52.6 cycles per unit, with CPU stall**.
   - Cost: none (an add and a compare per SQ burst).
   - Observable only if frames get close to the field. Measure the per-vblank burst count
     first.
5. **VRAM / PVR / system-bus / TMU per-access costs** (+92/+23, +75/+23, +17/+9, +19).
   - Cost: none.
   - Observable: boot/load durations (Kamui's VRAM clear), minor per-frame CPU.
6. **CH2 DMA `len * 3/8`**. Cost: none. Observable: texture-upload completion in loads
   (small).
7. **Static per-block SH-4 pipeline costs** in the translator (FPU latencies, dual issue,
   calls, taken branches).
   - Run-time cost: none. Build cost: translator work, regenerate, re-baseline.
   - Observable only if the game nears its frame budget on hardware.
8. **DSP MRD/IWT latch rule**. Cost: none. Observable only if the game's program breaks
   the +2 rule (check first).
9. **Interrupt entry ~20 cycles, VGA field 3,328,330, CCR read-back** (ICI/OCI read 0).
   Free, essentially unobservable. Do them when the surrounding code is touched.
10. **ARM contention from SH-4 accesses** (budget -1.8 per read, -2.3 per write).
    - Cost: a counter per batch.
    - Benefit: ≤20% ARM slowdown during bulk sound-RAM writes. Low.
11. **Documentation only**: ARM reset flags and registers, cache-miss / P2 / write-through
    costs (need a tag model on the fast path; skip), trapa costs (the game does not
    depend on the runtime ignoring them), TA by DMA / plain stores.
