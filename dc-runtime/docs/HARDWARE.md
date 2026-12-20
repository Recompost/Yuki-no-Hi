# Dreamcast hardware measurements

STILLBLEED is a static recompilation, so the runtime around the translated game
has to behave like a Dreamcast. Documentation, emulators and our own first
guesses disagreed on a number of points: clock rates, FPU rounding, sound-chip
behaviour and bus speeds. To settle them we wrote small homebrew **probe discs**,
ran them on a real Dreamcast and read the results off the screen.

This page is written for emulator, recompilation and homebrew developers. It
covers:

- what we measured and under which conditions, with the numbers in full;
- how we measured it, and how to run the same discs on your own console;
- which problems the measurements solved in STILLBLEED, and which are measured
  but not yet used.

Everything here comes from five probe discs run on **one console** between
2026-12-06 and 2026-12-10. Read the [limitations](#7-limitations-and-open-questions)
before you generalise from it. Results from other consoles are very welcome; see
[Contributing results](#57-contributing-results).

A machine-readable summary of the main values is in
[hardware_measurements.csv](hardware_measurements.csv).

## Contents

1. [At a glance](#1-at-a-glance)
2. [Test setup and conditions](#2-test-setup-and-conditions)
3. [Reference tables](#3-reference-tables)
   1. [Clocks and video timing](#31-clocks-and-video-timing)
   2. [SH-4 FPU arithmetic](#32-sh-4-fpu-arithmetic)
   3. [SH-4 instruction and memory timing](#33-sh-4-instruction-and-memory-timing)
   4. [Buses and DMA](#34-buses-and-dma)
   5. [ARM7 sound CPU](#35-arm7-sound-cpu)
   6. [AICA: sample rate, pitch, envelope, mixer](#36-aica-sample-rate-pitch-envelope-mixer)
   7. [AICA effect DSP](#37-aica-effect-dsp)
   8. [Boot and reset state](#38-boot-and-reset-state)
   9. [Maple bus DMA](#39-maple-bus-dma)
4. [Problems solved: case studies](#4-problems-solved-case-studies)
5. [Method: reproduce it yourself](#5-method-reproduce-it-yourself)
6. [Raw data and file formats](#6-raw-data-and-file-formats)
7. [Limitations and open questions](#7-limitations-and-open-questions)
8. [Licence and how to cite](#8-licence-and-how-to-cite)

---

## 1. At a glance

| Finding | Value | Disc | Used in STILLBLEED |
|---|---|---|---|
| SH-4 core clock, measured against the AICA real-time clock | **199,494,333 Hz** (not 200 MHz; -2528.3 ppm) | 3 (and 4) | Yes, since v0.6.1 |
| TMU0 rate | CPU / 16 exactly (15.9999 CPU cycles per tick); 12,468,396.0 ticks per second | 2, 3, 4 | Yes, v0.6.1 |
| VGA field rate, measured against the RTC | **59.9383 Hz** | 2, 3, 4 | Yes, v0.6.1 (59.9401 Hz; 30 ppm residual) |
| AICA output rate | 44,100 Hz within about one sample in a second (derived: 44,101.2 Hz, +26 ppm) | 2 | Modelled as exactly 44,100 per RTC second |
| FIPR / FTRV | Not IEEE stepwise and not exact: a truncated Booth-array sum with one rounding | 2, 3 | Yes, bit-exact since v0.5.4 |
| FMAC | Fused (one rounding) | 2, 3 | Yes, v0.5.1 |
| FPSCR.DN = 1 tiny results | Rounded at the denormal position, flushed only if still denormal | 3 | Yes, v0.5.4 |
| AICA envelope | Integer step machine; KRS 15 = off; a negative KRS + OCT adds nothing | 2 | Yes, v0.5.1 |
| AICA DSP MIXS send gain | 127/128 | 2, 4 | Yes, v0.5.1 |
| ARM7 cost | ~8.125 ARM cycles per memory access, ~3.9 per internal cycle: **4.6-8.1x slower** than a 1-cycle-per-access model | 4 | Opt-in only (`ILLBLEED_ARM_COST=hw`) |
| G2 DMA | **26.52** SH-4 cycles per byte to sound RAM, **39.69** from it (disc 5: 26.47 over 2 MB) | 4, 5 | Opt-in only (`ILLBLEED_G2_COST=hw`); default 4 |
| SH-4 writes to sound RAM / AICA | Posted, but the bus takes **~104-106 cycles** per 32-bit write (162 per 16-bit), with or without FIFO polling: a 2 MB clear takes **303 ms** | 4, 5 | Opt-in only (`ILLBLEED_G2_COST=hw`) |
| Maple DMA | GETCOND to a pad **202 us**; DEVINFO answered 1007 us; empty port **1028 us** (the MSYS time-out); a frame's commands run one after another | 5 | Not modelled: ours completes at once (one field less input latency than the console) |
| AICA DSP memory reads | One read latch; IWT uses the NOFL bit of the step two before it | 4 | Not yet |

---

## 2. Test setup and conditions

These conditions apply to every measurement on this page unless a row says
otherwise.

| Item | Value |
|---|---|
| Console | One retail Dreamcast. Board revision, region and serial were **not recorded**. |
| Video | VGA, 640x480, through a Retro-Bit VGA adapter (the probe's cable detection read cable type 0 = VGA). No NTSC or PAL runs yet. |
| Disc drive | A GDEMU-type optical drive emulator (SD card), with openMenu as the menu. **Not** a real GD-ROM drive. |
| Discs | Homebrew images built with `tools/dc_timing_probe/` and laid out like openMenu's own disc (5 tracks). See [5.2](#52-build-the-discs). |
| Caches | On, unless stated. The probes write CCR = 0x0909 (operand and instruction caches on; P1 write-through, because CB = 0). The register then reads back 0x0101. Disc 1's pass B ran with the instruction cache off (CCR 0x0009, reads 0x0001). |
| Cycle counter | SH-4 performance counter 1 (PMCR 0xFF000084 = 0xC023, elapsed-time mode) on discs 3 and 4. On discs 1 and 2, TMU0 ticks x 16, which is exact in CPU cycles (TMU0 = CPU / 16; see 3.1). |
| Time reference | The AICA real-time clock (RTC, 0x00710000/04): whole seconds, timed edge to edge. It is the only independent clock a Dreamcast program can read. |
| Repeats | SH-4 kernels: 7 runs (disc 1) or 5 runs (disc 4); the tables give the minimum, and the transcripts also have the median. DMA tests: one run each. |
| Output | Text pages on screen with a checksum on every row, photographed and typed in (disc 5: each page also as a QR code, decoded from the photos by `qr_decode5.py`). See [5.4](#54-read-the-results). |

The discs:

| Disc | Serial / version | Run on | Contents | Transcript |
|---|---|---|---|---|
| 1 | T0000IRP V1.002 | 2026-12-06 | 39 SH-4 loop kernels, caches on and off; vblank rate by TMU0 | [hw_2026-12-06_vga.txt](../tools/dc_timing_probe/results/hw_2026-12-06_vga.txt) (81 rows) |
| 2 | T0000IRQ V2.000 | 2026-12-06 | Clock against the RTC (90 s); FIPR / FTRV / FMAC / FSRRA / FSCA cases; AICA DSP (43 values); envelope; playback rate and pitch; MMIO read costs | [hw2_2026-12-06_vga.txt](../tools/dc_timing_probe/results/hw2_2026-12-06_vga.txt) (142 rows) |
| 3 | T0000IRR V3.000 | 2026-12-06 | Bit-exact FPU over millions of inputs, FPSCR flags, plain IEEE operations; CPU clock by the performance counter (20 s) | [hw3_2026-12-06_vga.txt](../tools/dc_timing_probe/results/hw3_2026-12-06_vga.txt) |
| 4 | T0000IR4 V4.000 | 2026-12-07 | Clock (5 s); DSP redo; SH-4 memory, MMIO, cache, integer and FPU timing; ARM7 timing and contention; G2, CH2 and TA DMA | [hw4_2026-12-07_vga.txt](../tools/dc_timing_probe/results/hw4_2026-12-07_vga.txt) (205 rows), [analysis](../tools/dc_timing_probe/results/probe4_analysis.md) |
| 5 | T0000IR5 V5.000 | 2026-12-10 | Sound RAM clear (the Katana SDK's loop shape, tight loops, 16-bit, G2 DMA) with the ARM7 held / spinning / running; Maple DMA timing; output as QR codes | [hw5_2026-12-10_vga.txt](../tools/dc_timing_probe/results/hw5_2026-12-10_vga.txt) (QR-decoded, every checksum verified), [analysis](../tools/dc_timing_probe/results/probe5_analysis.md) |

"Ours" in the tables means STILLBLEED's runtime, measured by running the same
disc image in the probe harness (`tools/dc_timing_probe/harness/`). "Flycast"
means the Flycast build we use as a comparison oracle (built from source with
its GDB server; run only, as a separate program). Where we give an emulator's
value, it is the value that emulator printed on the same probe page. It is not
a statement about every version of it.

---

## 3. Reference tables

Units: "cycles" are SH-4 CPU cycles (Iphi) unless stated. "ppm" is parts per
million against the nominal value. "RN" and "RZ" are the FPSCR rounding modes
(nearest, toward zero). Numbers are given as printed by the console. Values we
derived from them say "derived".

### 3.1 Clocks and video timing

| Quantity | Measured | Units | How | Samples / spread | Disc, page | Commonly assumed |
|---|---|---|---|---|---|---|
| SH-4 core clock | **199,494,333** | Hz (CPU cycles per RTC second) | Performance counter 1 over whole RTC seconds | 20 s | 3, p. 6 | 200,000,000 |
| SH-4 core clock, repeat | 199,494,092 | Hz | As above | 5 s; 241 Hz (1.2 ppm) from disc 3, within the shorter window's resolution | 4, p. 1 | |
| CPU cycles per TMU0 tick | 15.9999 | cycles | Performance counter against TMU0 (TCR = Pphi/4) | 20 s and 5 s | 3 p. 6, 4 p. 1 | 16 |
| TMU0 ticks per RTC second | 12,468,404.7 | ticks/s | TMU0 count across whole RTC seconds | 90 s; per second 12,468,378 to 12,468,440; 90 edges, 0 jumps, 1 glitch | 2, p. 1 | 12,500,000 |
| | 12,468,396.0 | ticks/s | As above | 20 s; per second 12,468,378 to 12,468,408; 0 glitches | 3, p. 6 | |
| | 12,468,381.2 | ticks/s | As above | 5 s; per second 12,468,369 to 12,468,395 | 4, p. 1 | |
| TMU0 error against the RTC | -2527.6 / -2528.3 / -2529.5 | ppm | From the rows above | discs 2 / 3 / 4 | | 0 |
| VGA field rate, by the RTC | **59.9383** | Hz | Vblank count across whole RTC seconds | 5,395 fields in 90 s (disc 2); 1,198 in 20 s (disc 3) | 2 p. 1, 3 p. 6 | 59.94 nominal; 60 often used |
| | 59.9382 | Hz | As above | 299 fields in 5 s | 4, p. 1 | |
| VGA field rate, by a nominal 12.5 MHz TMU0 | 60.0902 (disc 1: 60.090) | Hz | The same count timed with TMU0, assuming 12.5 MHz | | 2 p. 1, 1 | **This is an artefact** of the 0.25% slow CPU clock, not the display rate. |
| VGA field length | 3,328,328 to 3,328,334 (derived) | CPU cycles | Field period by RTC x measured CPU clock; 3,328,330 by TMU0 x 16 | | 4 (analysis) | about 3,336,670 (200 MHz / 59.94 Hz) |
| TMU0 ticks per AICA output sample | 282.72 (derived) | ticks | 12,468,396 / 44,100 | | 2, 3 | 283.4 at 12.5 MHz |

What this means: the AICA crystal, the RTC and the video clock agree with each
other. Only the SH-4 clock domain (CPU, TMU, and the buses clocked from it) is
0.25% below its nominal 200 MHz. "TMU0 = CPU / 16" holds exactly, so the slow
TMU is the whole CPU clock, not a divider quirk.

Emulator comparison, same pages: Flycast printed 12,500,000.6 ticks per RTC
second and 59.9453 Hz (disc 2), and 12,499,998.5 and 59.9452 Hz (disc 4). Our
runtime before v0.6.1 printed exactly 12,500,000 and 59.9358 Hz.

### 3.2 SH-4 FPU arithmetic

Disc 2 tested hand-picked cases against four hypotheses for FIPR/FTRV:
**E** (exact sum, one rounding), **S** (stepwise: every product and sum rounded),
**P** (pairwise sums) and **F** (rounded products, exact sum). Disc 3 then
tested a candidate model over millions of inputs, with block hashes computed on
the console.

| Operation | Hardware behaviour | Evidence (inputs, modes) | Disc | Commonly assumed |
|---|---|---|---|---|
| FIPR, FTRV | Matches none of E, S, P or F. It matches the bit-exact model by Stefanos Kornilios Mitsis Poiitidis (`sh4_fpu_approx`, MIT): a truncated radix-4 Booth multiplier array with one final rounding. | Disc 2: 10 FIPR + 8 FTRV cases, RN and RZ. Disc 3: FIPR 262,144 random vectors x RN/RZ with DN = 1, and 262,144 x RN/RZ with DN = 0 (denormal operands); FTRV 65,536 matrix + vector sets x RN/RZ. All PASS, 0 FPU traps. | 2 pp. 2-3; 3 p. 1 | Float stepwise (S), or double (E). E differs from hardware by up to 0x27E ULP under cancellation: case 6, E = BC2BF182, hardware BC2BF400. |
| FIPR, simpler rule | "Exact products, each truncated toward zero at 2^(Emax-26), summed exactly, rounded once" fits all 18 disc 2 cases, but disagrees with the Booth model on 6.3% (RN) / 5.5% (RZ) of 4M random vectors, mostly by 1 ULP. Use the model. | Fit over truncation widths 20-39; then the model comparison | 2 | |
| FMAC | Fused: one rounding | 6 of 6 cases (RN and RZ); disc 3 BASIC sets | 2 p. 2; 3 | Multiply then add (two roundings). Case 18: fused 33800000, mul + add 00000000. |
| FSRRA | Within 1 ULP of the correctly rounded 1/sqrt(x); bit-exact to the model | Disc 2: exact on 10 of 12 inputs (x = 0.001: +1 ULP, 41FCFB73; x = 1e6: -1 ULP, 3A83126E). Disc 3: all 2^24 inputs in [1, 4) in RN and RZ (block hashes) and 16,384 inputs across every exponent. | 2 p. 3; 3 | 1/sqrtf (matched 8 of 12) |
| FSCA | A fixed table, bit-exact to the model, in RN and RZ. FPSCR.RM changes the result (the RN and RZ tables hash differently). +0.0 at cos(0x4000) and sin(0x8000). | Disc 2: 12 angles (24 values). Disc 3: all 65,536 angles, sin and cos, RN and RZ. | 2 p. 4; 3 | Correctly rounded sin/cos: 7 of 24 values differ. sin(1) and sin(0x10001): hardware 38C91000, correctly rounded 38C90FDB (+37 ULP). Flycast's table matches except -0.0 at those two points, and it ignores RM for FSCA. |
| FPSCR.DN = 1, tiny results | A result whose exact value is (2^24 - 1) x 2^-150 gives **0x00800000** (2^-126) in RN. In RZ it gives 0, and 2^-127 exactly gives 0. So the SH-4 rounds at the denormal position (as IEEE gradual underflow does), then flushes a result that is still denormal. | FMUL 3F7FFFFF x 00800000; FDIV 00FFFFFF / 40000000; FTRV with the same product as one term | 3 (SPECIAL word 256, EDGE words 1 and 25) | SSE FTZ (and the model's DN = 1 path) flush first and give 0 |
| FADD, FSUB, FMUL, FDIV, FSQRT, FLOAT, FTRC | IEEE single precision, as implemented by STILLBLEED's runtime (SSE with FTZ/DAZ for DN = 1, saturating FTRC) | 2 x 8,192 random sets (first 2,048 compared word by word, all hashed); 53 edge cases x RN/RZ | 3 | |
| FPSCR cause and flag bits after FSRRA, FSCA, FIPR, FTRV with special operands | As the model predicts | 97 special cases (zeros, denormals, infinities, NaNs, cancellation, overflow, preset cause bits) | 3 | Flycast does not update them for these four instructions |
| FPU traps during all of the above | 0 | | 3 | |

FMAC with a DN = 1 tiny result is assumed to behave like FMUL, but this was not
measured.

### 3.3 SH-4 instruction and memory timing

Disc 4, performance-counter cycles, caches on (CCR 0x0909). Each kernel runs N
iterations of U operations plus a `dt` / `bf` loop, which costs **3** cycles on
hardware. "Raw" is the console's MIN/OP column: the minimum of 5 runs, cycles
per iteration divided by U, loop included. "Per access" is
(cycles per iteration - 3 - other instructions) / U, as worked out in
[probe4_analysis.md](../tools/dc_timing_probe/results/probe4_analysis.md).
STILLBLEED's runtime charges 1 cycle per instruction and nothing per access, so
"ours" is about 1 on every row.

**Loads (disc 4 page 5)**

| Access | Raw (cycles/op) | Per access | Row |
|---|---|---|---|
| Cached load, hit | 1.25 | 1 | LDHIT |
| Operand cache used as RAM | 1.25 | 1 | OCRAMLD |
| Load miss, line fill, clean victim (stride 32) | 16.53 | ~16 | LDMISS |
| Sequential loads | 3.53 | ~3.2 per load (line fill ~18) | LDSEQ |
| Sequential loads with `pref` | 2.16 | 1.8 | PREFLD |
| P2 (uncached) main RAM | 16.39 | 16 (load-use 16.6) | LDP2, LDUSEP2 |
| VRAM, 32-bit path | 93.30 | 93 | VR32LD |
| VRAM, 64-bit path | 97.88 | 97.5 | VR64LD |
| VRAM, 64-bit FMOV | 195.17 | 195 | VR64LDD |
| PVR register | 76.81 | 76.4 | PVRRD |
| System-bus (Holly) register | 18.34 | 18.0 | SBRD |
| G2 FIFO status (0xA05F688C) | 18.34 | 18.0 | G2FIFO |
| AICA register | 253.55 | 253 | AICARD |
| Sound RAM, 32-bit | 254.24 | 254 | ARAMRD |
| Sound RAM, 16-bit | 182.33 | 182 | ARAMRDW |
| TMU register | 20.00 | 19.6 | TMURD |
| Performance counter | 3.25 | 2.9 | PMCRD |

**Stores (page 6; G2 rows from page 13)**

| Access | Raw (cycles/op) | Per access | Row |
|---|---|---|---|
| Cache hit, copy-back | 1.25 | 1 | STHITCB |
| Cache hit, write-through (P1 with CB = 0) | 10.08 | 9.7 | STHITWT |
| Streaming write-through | 10.09 | 9.7 | STSEQWT |
| P2 main RAM | 10.09 | 9.6 | STP2 |
| One P2 store among 7 ALU operations | 12.08 per iteration vs 11.00 without | +1 (the write buffer absorbs it) | STP2ALU, ALU8REF |
| Copy-back miss with a dirty victim | 42.14 | ~41 | CBMISS |
| VRAM, 32-bit path | 23.99 | 23.5 | VR32ST |
| VRAM, 64-bit path | 24.71 | 24.2 | VR64ST |
| VRAM, 64-bit FMOV | 49.82 | 48.5 | VR64STD |
| Store-queue burst (32 bytes) to VRAM, 32-bit path | 76.91 per burst | +64 over issue | SQVR32 |
| Store-queue burst to VRAM, 64-bit path | 82.92 per burst | +70 over issue | SQVR64 |
| Store-queue burst to main RAM | 14.19 per burst | +1 over issue | SQRAM |
| PVR register | 24.00 | 23.6 | PVRWR |
| System-bus register | 10.05 | 9.7 | SBWR |
| AICA register, back to back, no FIFO wait | 104.08 | 103.7 | AICAWR |
| Sound RAM, back to back, no FIFO wait | 105.57 | 104.2 | ARAMWR |
| One sound RAM write among 64 adds | 102.36 per iteration (about 67 without the write) | Writes are posted, but the next G2 access waits ~104 cycles for the previous one | ARAMW1 |
| AICA register, after polling the G2 FIFO | 120.66 | 120.7 | AICAWRW |
| Sound RAM, after polling the G2 FIFO | 121.15 | 121.2 | ARAMWRW |

**Cache and code fetch (page 7)**

| Measurement | Value | Row |
|---|---|---|
| I-cache miss | +10.3 cycles per 32-byte line (16 KB of straight-line code vs 2 KB) | IC16K vs IC2K |
| memcpy, 32 bytes, plain | 84.04 cycles | MCPYPL |
| memcpy, 32 bytes, `pref` + `movca.l` | 54.20 cycles | MCPYMCA |
| `ocbwb` / `ocbi` round (store miss + operation) | 34.38 / 26.33 | OCBWB, OCBI |
| `tas.b` on a cached byte | 30.24 | TASB |

**Integer pipeline (page 8), per operation**

| Operation | Cycles |
|---|---|
| `nop` pairs, `add` + `mov`, `add` + load (dual issue) | 0.5 each |
| Dependent or independent `add` | 1 |
| Load-use in these loops | no extra cost |
| `mul.l`, `dmuls.l` | issue every 2 |
| `mul.l` -> `sts macl` -> `mul.l` chain | 6.75 per pair |
| `mac.w` | ~2.1 |
| `bsr` or `jsr` + `rts` (with `nop` slots) | 6 per call |
| `braf` | 3 |
| `dt` + `bf` loop | 3 |
| `stc sr` + `ldc sr` | 7 per pair |
| `lds` to FPSCR | 4 |
| `trapa` + 10-instruction handler + `rte` | 42 per round trip |
| Interrupt entry + 14-instruction handler + `rte` (TMU1, 2,334 interrupts) | 35.06 per interrupt (~20 of it entry and exit) |

**FPU timing (pages 9-10), dependent / independent, cycles per operation**

| Operation | Dependent | Independent |
|---|---|---|
| FADD, FMUL, FMAC | 3 | 1 |
| FDIV | 12 | 10 (not pipelined; overlaps 16 integer adds completely) |
| FSQRT | 11 | |
| FIPR | 4 | 1.5 |
| FTRV | 7 | 4 |
| FSCA | 4 | |
| FSRRA | 6 | 3 |
| FMOV (register, 32- and 64-bit load and store) | 1 | |
| `lds` / `float` / `ftrc` / `sts` chain | 8 | |
| `fcmp` + `bt` group | 3 | |
| Double FADD, FMUL | 8 | 6 |
| Double FDIV / FSQRT | 25 / 24 | |
| `fcnvsd` + `fcnvds` | 8 per pair | |
| FSCHG, FRCHG | 1 | |

Disc 1's earlier figures (dependent FADD 2.4, FDIV 8, FTRV 3.2) had the loop
overhead divided in. The disc 4 figures replace them.

**Caches off.** With CCR = 0x0009 (disc 1 pass B: instruction cache off),
ordinary instructions cost about 9 to 16 cycles each. See the second half of
[hw_2026-12-06_vga.txt](../tools/dc_timing_probe/results/hw_2026-12-06_vga.txt).

**Reproducibility.** Disc 2 repeated six of disc 1's kernels on another boot
and got the same values to two decimals (EMPTY 3.00, LDP2 18.15, VRAM32 24.00,
VR32LD 96.77, TMUREAD 160.00, HOLLYRD 614.53).

### 3.4 Buses and DMA

Disc 4 page 13. Single run each. "Y1" means the data was checked and correct on
the first attempt; "T1" means no completion within the 50 ms timeout. Nothing
hung.

| Transfer | Cycles | Cycles per byte | MB/s | Result | Ours / Flycast (same page) |
|---|---|---|---|---|---|
| G2 DMA, 64 KB main RAM -> sound RAM | 1,738,199 | **26.522** | 7.52 | Y1 | 4.000 / 4.004 |
| G2 DMA, 64 KB sound RAM -> main RAM | 2,600,866 | **39.686** | 5.02 | Y1 | 4.000 / 4.004 |
| CH2 DMA, 256 KB -> texture memory (64-bit path) | 97,724 | 0.372 | 535.13 | Y1 | 0.132 / ~0 |
| TA list, 256 KB of offscreen strips by store queues, to the opaque end-of-list interrupt | 430,555 | 1.642 (52.6 per 32-byte unit) | 121.45 | Y1 | 0.625 (20 per unit, CPU issue only) / 4.50 |
| TA list by CH2 DMA | | | | T1 (unexplained; CH2 to texture memory worked in the same run) | both emulators complete it |
| TA list by plain 32-bit stores | | | | T1 | both emulators time out too |

Notes:

- G2 DMA moves a word to sound RAM about every 106 cycles, the same pace as CPU
  writes (~104). So the sound-RAM side limits G2 DMA, not the 16-bit bus. Reads
  come back at about 159 cycles a word (CPU reads: 254).
- Our earlier 4 cycles per byte was an estimate from the bus width (16-bit at
  25 MHz), never a measurement. The BIOS's G2 wait settings were in effect; a
  game could program others.
- The PMC/TMU ratio on page 13 was 15.9799, against 15.999 on the other pages:
  the counter ran 0.12% slow during the DMA and TA tests. The cause is unknown;
  the effect on these figures is below their precision.

**Clearing 2 MB of sound RAM** (disc 5 page 2; one run each, PMC cycles, the
64 marker words read back zero in every row). "Cycles / word" is per 32-bit
word (per 4 bytes for DMA). The SDK row copies the shape of the Katana SDK's
`sdSndMemClear` (syG2Write's C loop, a G2 and an AICA FIFO wait every 8th
word, ARM7 held).

| Test | ms | Cycles / word | Ours (default) | Ours, `ILLBLEED_G2_COST=hw` |
|---|---|---|---|---|
| SDK loop, 2 MB | **303.12** | 115.3 | 76.87 / 29.2 | 300.26 / 114.2 |
| 32-bit stores, FIFO wait every 8th | 290.11 | 110.3 | 4.59 / 1.7 | 279.89 / 106.4 |
| 32-bit stores, FIFO wait every store | 325.85 | 123.9 | 18.39 / 7.0 | 325.88 / 123.9 |
| 32-bit stores, no FIFO wait | 278.29 | 105.8 | 3.61 / 1.3 | 273.32 / 103.9 |
| 16-bit stores, FIFO wait every 8th | 853.82 | 324.8 (162.4 per store) | 9.85 / 3.7 | 844.28 / 321.2 |
| G2 DMA, 32 x 64 KB | 278.32 | 105.9 (26.47 per byte) | 42.06 / 16.0 | 278.59 / 106.0 |
| SDK loop, last 2 MB - 64 KB: ARM held / spinning / running a load-store loop | 293.70 / 293.74 / 293.73 | 115.3 | 74.47 | 290.88 |

- A posted G2 write occupies the bus for ~104-106 cycles; the next G2 access
  waits. Polling the FIFO adds only the poll (+18 a store); leaving it out
  saves nothing and did not hang the bus.
- The ARM7 running, spinning or held makes no difference to the SH-4 (0.0%).
- `ILLBLEED_G2_COST=hw` is the runtime's opt-in model of these numbers (32-bit
  write 104, 16/8-bit 160, reads 253/181, FIFO status +17 and busy while a
  write is pending, DMA 26.5/39.7). It reproduces every row within 3.5%.

### 3.5 ARM7 sound CPU

Measured without an ARM timer. A silent AICA channel (16-bit PCM zeros, loop
0-0xFFFF, OCT 0) acts as a 44.1 kHz counter. The ARM reads its current address
(CA, through the channel monitor at ARM address 0x802814) at the start and end
of each kernel. ARM cycles are then **samples x 512**, i.e. 22.5792 MHz nominal.
Only the product of clock and wait states is measured: a wait state, an
arbitration slot and a slower core clock would look the same.

| Kernel (body per iteration) | Hardware (ARM cycles / iteration) | Model with A = 65/8, I = 31/8 | Error | Ours (1 cycle per S/N/I) | Ratio, hardware / ours |
|---|---|---|---|---|---|
| LOOP: `subs` + `bne` | 32.50 | 4A = 32.50 | 0.0% | 4.00 | 8.1 |
| ALU16: 16 `add` + loop | 162.54 | 20A = 162.50 | 0.0% | 20.00 | 8.1 |
| LDR8: 8 `ldr` + loop | 194.22 | 20A + 8I = 193.50 | -0.4% | 27.99 | 6.9 |
| STR8: 8 `str` + loop | 162.54 | 20A = 162.50 | 0.0% | 20.00 | 8.1 |
| LDM2X8: 2 `ldm` of 8 registers + loop | 186.19 | 22A + 2I = 186.50 | +0.2% | 24.00 | 7.8 |
| STM2X8: 2 `stm` of 8 registers + loop | 178.80 | 22A = 178.75 | 0.0% | 24.00 | 7.5 |
| MUL8: 8 `mul` (Rs = 3) + loop | 128.00 | 12A + 8I = 128.50 | +0.4% | 27.99 | 4.6 |
| REGRD8: 8 `ldr` from AICA registers + loop | 193.02 | 20A + 8I = 193.50 | +0.2% | 27.96 | 6.9 |
| REGWR8: 8 `str` to an AICA register + loop | 160.96 | 20A = 162.50 | +1.0% | 19.96 | 8.1 |
| CALL4: 4 x (`bl` + `mov pc, lr`) + loop | 227.55 | 28A = 227.50 | 0.0% | 27.99 | 8.1 |

| Quantity | Value | Notes |
|---|---|---|
| Cost per memory access, instruction fetches included (A) | **8.125** ARM cycles (65/8; 512/63 = 8.127) | Sequential or not, sound RAM or AICA register |
| Cost per internal cycle (I) | ~3.9 (3.70-3.96 by row; 31/8 fits) | |
| Memory accesses per output sample | ~63 | 2.78 M per second; pure ALU code runs at about 2.78 MIPS, not 22.6 |
| Slowdown while the SH-4 reads sound RAM continuously | **6.8%** | One read per ~254 SH-4 cycles (785 k/s); ~1.8 ARM cycles per SH-4 read |
| Slowdown while the SH-4 writes sound RAM (FIFO-polled) | **20.5%** | 1.65 M writes/s; ~2.3 ARM cycles per write |
| Slowdown while the SH-4 reads an AICA register | 0.0% | |
| Slowdown with 63 more channels playing | 1.6% | ~8 cycles per sample |
| Slowdown during G2 DMA | **29%** (disc 5) | ARM loop of sound-RAM loads and stores, during a 2 MB DMA to sound RAM |
| Slowdown of a sound-RAM load/store loop while the SH-4 clears sound RAM | **26-30%** (disc 5) | 230.7-245.7 iterations per ms against 331.5 idle; ~3.3 ARM cycles per SH-4 write |
| Disc 5's load/store loop (`ldr`, `add`, `str`, `b`: 8 accesses + 1 internal) | **331.5** iterations per ms | The model above predicts 327.8 (8A + I = 68.9 ARM cycles), -1.1%; harness with `ILLBLEED_ARM_COST=hw` 328.2; the default model 2512 |
| CPSR at the reset vector | 0x200000D3 | SVC mode, I and F set, **C flag set** |
| R13 / R14 at the reset vector | 0x0000B000 / 0x0000689C | Not cleared by reset: left over from the previous ARM program |
| FIQ tests (timer A every 64 samples; sample interrupt) | Timed out after 3 s | Unresolved; see [7](#7-limitations-and-open-questions) |

Disc 4 pages 11-12. The S/N/I decomposition for classes not measured directly
(MULL, SWP, exception entry, LDR to PC) is in
[probe4_analysis.md](../tools/dc_timing_probe/results/probe4_analysis.md),
section (b). It follows from the same two weights but is unverified.

### 3.6 AICA: sample rate, pitch, envelope, mixer

**Sample rate and pitch** (disc 2 page 8). Each row keys a channel on at a
given OCT and FNS and counts how far CA advances over a TMU0 interval. The last
column is samples per 12,500,000 TMU0 ticks.

| OCT | FNS | CA advance (samples) | TMU0 ticks | Samples per 12.5 M ticks | Ratio to OCT 0 / FNS 0 | Expected ratio |
|---|---|---|---|---|---|---|
| +0 | 0x000 | 44,213 | 12,500,023 | 44,212.91 | 1 | 1 |
| +0 | 0x200 | 53,055 | 10,000,021 | 66,318.61 | 1.49998 | 1.5 |
| -1 | 0x000 | 22,106 | 12,500,022 | 22,105.96 | 0.49999 | 0.5 |
| +1 | 0x000 | 44,214 | 6,250,021 | 88,427.70 | 2.00004 | 2 |
| -3 | 0x155 | 7,368 | 12,500,021 | 7,367.98 | 0.16665 | 0.16663 |
| +0 | 0x3FF | 53,030 | 7,500,022 | 88,383.07 | 1.99903 | 1.99902 |
| +2 | 0x000 | 53,056 | 3,750,020 | 176,852.39 | 4.00002 | 4 |

- **Pitch.** The CA advance per output sample is (1024 + FNS) / 1024 x 2^OCT
  exactly, within the +-1 sample resolution of each row.
- **Output rate.** 44,212.91 samples per 12.5 M TMU0 ticks is +2560.3 ppm
  against TMU0 (the console prints this row). With TMU0 at 12,468,404.7 ticks
  per RTC second (same disc), that is **44,101.2 samples per RTC second**
  (derived, +26 ppm). One sample in this window is about 23 ppm, so this is
  44,100 Hz to within about one sample plus normal crystal tolerance.

**Envelope** (disc 2 page 7). Two channels: channel 8 with KRS 15 and OCT 0, and
channel 9 with KRS 0 and OCT -2. Both had AR 10, D1R 14, DL 8, D2R 10, RR 15 and
FNS 0, so the effective rates were 20 / 28 / 20 / 30. The monitor (0x2810) was
read every 80 ms by TMU0 (3,537 samples); key-off came at sample 13 of 22.

| Finding | Value |
|---|---|
| Channels 8 and 9 | **Identical** at all 22 samples |
| KRS = 15 | Key-rate scaling off, as the manual says |
| KRS 0 with OCT -2 | No rate change: the KRS + OCT term is clamped at 0 (or OCT is not used; these data cannot tell which). Positive KRS + OCT is untested. |
| Step period per rate | P(20) ~250-256, P(28) = 64.0, P(30) = 42.6 samples per step. Fits P(4k + m) = 2^(13-k) x 4 / (4 + m). |
| Attack | From 0x280, each step does L -= (L >> 4) + 1. This reproduces 254, 98, 35 and 10 exactly; from 0x280 to 0 takes 66 steps = 380 ms at rate 20 (the manual's attack time). |
| Decay 1, decay 2, release | +1 per step. D1 -> D2 at DL << 5 (256 for DL 8). |
| End of release | A level of 0x3C0 or more ends the envelope: the monitor reads 0x1FFF (887 at 1600 ms, 0x1FFF at 1680 ms). Ours ended at 0x3FF. |
| Before key-on is processed | The monitor shows LP = 0, SGC = release, EG = 0x1FFF, also on the read right after the KYONEX write: KYONEX acts at the next sample. |
| Step timing (fitted) | The Yamaha OPN (YM2612) `eg_inc` pattern on a global sample counter fits all 22 rows, for clock phases 77-80 mod 256 at key-on and no other. A uniform step period does not fit (it misses decay 2 by one step). This is a fit to 22 rows, not a proof. |

Raw rows: sample time in ms, raw 0x2810 word, EG level, phase (A/1/2/R), once
per channel. For example, `80 80FE 254 A 80FE 254 A` and
`1680 FFFF 8191 R FFFF 8191 R`.

**Mixer: MIXS send gain** (disc 2, confirmed by disc 4).

| Finding | Value |
|---|---|
| Send to the DSP's MIXS input | ((s << 4) x 127) >> 7 of the attenuated sample s, i.e. **127/128** at TL 0, IMXL 15 and envelope 0 |
| One 0x4000 sample | MIXS 0x3F800 (not 0x40000) |
| Two 0x7FFF channels | 0xFDFE0, i.e. 0x7EFF0 each. Shifting after the multiply would give FDFC0. |
| IMXL 13 or TL 16 | Each halves it exactly (0x1FC00) |
| MIXS width | 20-bit sum that wraps, with no clamp |
| MIXS register read format | (+4) << 4 \| (+0) & 15 |
| Direct (DISDL) output path | **Not tested** whether it has the same 127/128 |

### 3.7 AICA effect DSP

Disc 2 ran two small DSP programs with 43 checked values, and disc 4 ran them
again with a safer loader (54 rows). On disc 4, **every row of program P1
equals STILLBLEED's DSP model** (`runtime/src/aica_dsp.c`): 39 rows plus
EFREG0, the MIXS2/3 register reads and MEMS 3/8/9/10 read directly, with no
stray writes. That covers:

- ACC persisting across samples (step 0 sees step 127's ACC);
- even-step MWT writing memory;
- the all-zero step (ACC = TEMP[MDEC] x FRC / 4096 + TEMP[MDEC], no write);
- SHFT 0/1 saturation and SHFT 2/3 writes;
- NEGB with TEMP as B; ZERO; YSEL 2 = Y_REG[23:11]; YSEL 3 = Y_REG[15:4];
- NOFL reads (<< 8); float writes (big, small, negative); the float read of
  0x3A55 (FF5A);
- ADRS from INPUTS[23:16]; interpolation (SHFT 3 + ADRL + FRCL); NXADR; EFREG;
- ring-buffer same-sample and last-sample reads, and the TEMP delay;
- the MIXS gain above.

**Memory-read pipeline (program P2), measured but not modelled.** One rule fits
every stable row:

> The DSP holds the raw 16-bit word of the last memory read in one latch. A read
> lands there 2 steps after an odd-step MRD and stays until the next read lands.
> IWT converts the latch with the **NOFL bit of the step two before the IWT
> step**. An even-step MRD does read, but its data has not landed by MRD+2.

| Row | IWT position | Hardware MEMS | Explained by |
|---|---|---|---|
| 46 / 51 | MRD+2 (odd MRD) | 7FFF00 | latch 7FFF, step-2 NOFL 1 |
| 47 / 52 | MRD+3 | 0007FF | float(7FFF), step-2 NOFL 0 |
| 48 / 53 | MRD+4 | 0007FF | the same |
| 44 | after an even-step MRD | row C000 | the previous read's data (0x4000) |
| 45 | MRD+1 | row EB98 | the previous latch, float(0x1234) = 0x146800 |

STILLBLEED's model (a 4-slot ring, each MRD with its own NOFL) agrees only for
an IWT exactly 2 steps after an odd MRD, which is the placement the AICA manual
requires. Still unexplained: MEMS13/14, read directly, held conversions of
0xEB98, the program's own result word for row 45. The latch seems to pick up
other traffic as well.

### 3.8 Boot and reset state

| Item | Value | How known |
|---|---|---|
| Entry to 1ST_READ.BIN from a retail IP.BIN bootstrap | PC = 0xAC010000 (P2), SR = 0x700000F0 (**BL = 1**), VBR = 0x8C00F400 (just zeroed), r15 = 0x8C00F400, r0-r14 = 0, FPSCR = 0x00040000 (RN, DN = 1), CCR = 0 (caches off) | Disassembly of the bootstrap. The consequence was seen on hardware: with BL = 1, any exception is a manual reset (licence screen, then back to the menu). |
| CCR read-back | Writing 0x0909 reads back 0x0101: the ICI/OCI invalidate bits read 0 | Discs 3, 4 |
| ARM7 at reset | CPSR 0x200000D3; R13 and R14 left over | Disc 4 (3.5) |

Flycast's HLE boot enters 1ST_READ.BIN at the same address but does not model
the BL = 1 reset.

### 3.9 Maple bus DMA

Disc 5 pages 3-4. Each test: 32 DMAs, each started right after vblank-in
(line 520) with the register values Illbleed uses (MDTSEL 0, MSYS 0xC3500000,
MDAPRO 0x615540FF). Microseconds from SB_MDST = 1 to the Maple DMA end bit
(ISTNRM bit 12); min / median / max were within 2 us, SB_MDST dropped at the
same time, no time-outs. A Dreamcast controller in port A, nothing else.

| Frame(s) | us | Answer |
|---|---|---|
| GETCOND (controller) to port A | **202** | 16 bytes (data) |
| DEVINFO to port A | **1007** | 116 bytes (device info) |
| DEVINFO to an empty port (B, C, D) or empty sub-unit (A1, A2) | **1028** | none: the MSYS time-out, 0xC350 x 20 ns = 1000 us, plus 28 |
| GETCOND A + DEVINFO B, C, D in one DMA (Illbleed's frame every vblank) | **3283** (ends at line ~98) | about 202 + 3 x 1028 (3286): frames run one after another |

Derived: an answered frame costs ~73 us plus ~8.05 us per answer byte.

A second run the same evening with a Visual Memory in A1 and a Puru Puru
Pack (Jump Pack) in A2 (transcript
[hw5b_2026-12-10_vga_vmu.txt](../tools/dc_timing_probe/results/hw5b_2026-12-10_vga_vmu.txt);
all other rows within 1 us of the first run). Read-only commands only:

| Frame | us | Answer |
|---|---|---|
| DEVINFO to A1 (Visual Memory) | **1753** | 196 bytes (extended device info) |
| DEVINFO to A2 (Puru Puru Pack) | **1010** | 116 bytes |
| GETMINFO to A1 (memory card media info) | **658** | 28 bytes + header |
| BREAD block 255 from A1 (one 512-byte block) | **6105** (ends at line ~187) | 512 bytes + header |

So one VMU block read takes about 6.1 ms, over a third of a field: a whole
save file read block by block costs the console several fields per block
group. STILLBLEED answers memory card commands at once (no player-visible
difference except faster saves and loads); the numbers are for a future
opt-in Maple latency model.

What this means for a game using the Katana SDK: the frame starts in the
vblank-in handler, the answers reach the per-port records in the DMA-end
handler, and `pdExecPeripheralServer` turns them into pad state. Illbleed calls
it 0.3-0.65 ms after vblank-in, so on the console it always reads the
previous field's answers. STILLBLEED completes the DMA at once, so the game
gets the pad sampled at this vblank: one field (16.7 ms) less input latency
than the console. We keep that on purpose; see
[probe5_analysis.md](../tools/dc_timing_probe/results/probe5_analysis.md).

---

## 4. Problems solved: case studies

Each case follows the same order: the symptom, the assumption that was wrong,
what the hardware showed, what changed in STILLBLEED, and the result. The
[status table](#48-status-applied-opt-in-or-queued) at the end says what is
in the runtime today.

### 4.1 Audio and video from one clock: 199.49 MHz and the 59.94 Hz field

**Symptom.** Choppy audio *and* video together, on PCs that should be fast
enough, is a common symptom in Dreamcast ports. It has two possible causes:

- the guest runs slower than real time (CPU cost); or
- the guest's clocks disagree: the CPU clock, the video field rate and the
  audio sample rate are derived inconsistently, so the host audio buffer slowly
  starves or overflows and frame pacing slips.

Hardware data addresses the second cause. The first is a host-performance
problem (see the end of this case).

**Wrong assumption.** The SH-4 runs at 200 MHz and TMU0 at 12.5 MHz. Our first
probe even measured the VGA field at **60.090 Hz**, because it timed the field
with TMU0 and assumed 12.5 MHz.

**Hardware.** Against the AICA's RTC, TMU0 counts 12,468,404.7 ticks per second
(disc 2, 90 s), and the performance counter gives **199,494,333** CPU cycles per
second (disc 3, 20 s) with exactly 16 CPU cycles per TMU0 tick. The VGA field
is **59.9383 Hz** by the RTC, and the AICA produces 44,100 samples per RTC
second to within about one sample (3.6). So the video and audio crystals agree
with the RTC, and only the CPU domain is 0.25% slow. The 60.090 Hz reading was
the CPU clock, not the display.

**Change.** v0.6.1, commit `7ea05f5`:

- One integer clock, `sh4rt_cpu_hz` = 199,494,333, drives every conversion
  between CPU cycles and real time: video timing, AICA sample scheduling, the
  RTC and host pacing. TMU stays CPU / 16.
- AICA sample n is due at t0 + n x cpu_hz / 44,100 CPU cycles, computed exactly
  in integers, with no drift. The guest sees 282.73 TMU0 ticks per sample
  (hardware 282.72; 283.4 at 200 MHz).
- The VGA field is lines x pixels converted to CPU cycles once (3,328,230
  cycles = 59.9401 Hz), and each line starts at a rounded fraction of it. The
  old 6,356 cycles x 525 lines gave 59.9358 Hz.

Host audio and host pacing then agree by construction: one field lasts
field_cycles / cpu_hz seconds of real time, and the AICA makes 44,100 samples
per cpu_hz cycles. The host's audio output only has to absorb the small drift
between the PC's own audio clock and its timer. It does that with an adaptive
ring buffer (rate matching of +-0.5%) that is host-side work, not hardware data.

**Result.**

- Running disc 3 in the probe harness, the runtime now prints the hardware's
  clock page: 199,494,332 CPU cycles per RTC second (hardware 199,494,333);
  12,468,395.8 TMU0 ticks per RTC second (hardware 12,468,396.0); -2528.3 ppm
  (hardware -2528.3); VGA 59.9400 Hz (hardware 59.9383).
- Disc 2's envelope page, which the console times with TMU0, matched on 11 of
  18 rows instead of 5; the rest are within one step.
- In real-time steady play: 59.94 vblanks per second and 0 underruns in the
  pre-release check.

**Arithmetic worth knowing** (derived, not measured):

- A port that paces video at 60.000 Hz while the game expects 59.94 Hz gains
  one field about every 16 s. STILLBLEED's README warns of this for 60 Hz
  monitors, and suggests 59.94 Hz ("59 Hz" in Windows) for that reason.
- A 0.25% mismatch between audio and guest time is about 110 samples per
  second at 44.1 kHz. That drains or fills a 95 ms buffer in well under a
  minute unless something resamples.

**Not done yet.** The field is 3,328,230 cycles, where the hardware gives about
3,328,330: 30 ppm short, about one field in 9 minutes against the audio. The
fix is a constant, queued as low priority. The +26 ppm between the AICA and the
RTC is within crystal tolerance and is not modelled.

**The CPU-cost side.** Hardware data does not make a port faster. STILLBLEED's
CPU cost comes down through other work:

- the ARM7 sound driver translated ahead of time (about 0.4 ms per frame
  instead of 1.4-1.6 ms);
- translator fast paths;
- PGO and ThinLTO builds;
- a release gate on frame-time p99 and audio underruns.

The log reports frame times and underruns by default (`[frametime]` and
`[aica]` lines), so a player's log shows whether a problem is speed or sync.

### 4.2 AICA envelope, key-rate scaling and MIXS gain

**Symptom.** Found by the probe, not by ear: our envelopes had the wrong shape
and length (notes with negative octaves decayed and released far too slowly),
and the reverb send level was slightly high.

**Wrong assumptions.**

- Key-rate scaling: effective rate = (KRS + OCT) x 2 + FNS bit 9 + rate x 2,
  with only the final value clamped. This was our reading of the manual.
- The envelope as continuous curves: an exponential attack from 0x3FF over the
  manual's milliseconds, and linear decay and release over 0x3FF steps. This
  made decay and release 6.6% too fast, and release ended at 0x3FF.
- The send to the DSP at unity gain.

**Hardware.** See 3.6:

- KRS 15 is off, and a negative KRS + OCT adds nothing.
- The envelope is an integer step machine with per-rate step periods, the
  attack rule L -= (L >> 4) + 1, and an end at 0x3C0.
- KYONEX acts at the next sample.
- The MIXS send gain is 127/128.

Flycast's printout had both channels identical as well, but its attack was too
fast (164 at 80 ms, hardware 254).

**Change.** v0.5.1:

- Commit `7472de4`: the envelope step machine on the global sample counter, the
  KRS rule (also used by the filter envelope), and KYONEX at the next sample.
  `test_aica` replays all 22 rows of the hardware page.
- Commit `7b0a937`: the MIXS gain of 127/128.

**Result.**

- 1,504 of Illbleed's 1,507 gameplay key-ons use KRS 0 with OCT -1 to -3. The
  old rule made them up to 6 rate steps (about 2.8x) slower than on hardware.
  The new rule gives them no reduction.
- A level check of the title music (30 s, fixed RTC): peak -4.02 -> -3.90 dBFS,
  RMS -21.28 -> -21.24 dBFS, and at most 13 simultaneous voices instead of 16,
  because the release tails are shorter.
- With the MIXS fix, disc 2's DSP page matched on 20 of 43 rows as printed (27
  with the probe's own corruption modelled). The rest were probe artefacts,
  which disc 4 later confirmed (4.6).

### 4.3 FPU: FIPR/FTRV, FMAC, FSRRA, FSCA and denormal rounding

**Symptom.** In a recompilation, the float results of vertex transforms,
lighting and physics decide where things are. If they are off by an ULP, the
game state diverges from the console's. You cannot check against hardware
without knowing the hardware's exact arithmetic.

**Wrong assumptions.**

- FIPR/FTRV computed stepwise in float (what our runtime did), or exactly in
  double (what our reference emulator does).
- FMAC as a multiply then an add.
- FSRRA as 1/sqrtf, and FSCA as a correctly rounded sine.
- SSE flush-to-zero standing in for FPSCR.DN = 1.

**Hardware.**

- Disc 2's cases fitted none of the four simple hypotheses for FIPR/FTRV.
  FMAC is fused.
- Disc 3 then confirmed a published bit-exact model (truncated Booth array)
  over 262,144 FIPR vectors per mode and DN setting, 65,536 FTRV sets per mode,
  every FSCA angle, and every FSRRA input in [1, 4), in RN and RZ.
- Disc 3 also found one rule nobody had modelled: with DN = 1, a tiny result is
  rounded before it is flushed (3.2).

**Change.**

- v0.5.1: fused FMAC and correctly rounded FSRRA (commit `05726a7`), and the
  interim FIPR/FTRV rule (commit `ce76543`).
- v0.5.4: the bit-exact model for FIPR/FTRV/FSRRA/FSCA (vendored unmodified,
  MIT), and DN = 1 tiny-result rounding in FIPR/FTRV, FMUL, FDIV and FMAC
  (commit `94fa486`). Then a closed-form, SIMD version of the Booth array with
  the same bits (commit `c30afe2`), proven equal to the model on 17.2 G array
  pairs.
- FSCA uses the model's tables, which also match the FSCA ROM hashes published
  by GeneralAtrox/sh4-fsca-rom. No GPL table was used.

**Result.**

- Disc 3 run in our runtime gives the console's hashes, including the EDGE
  block (461F00C2).
- The differential test against the reference interpreter: 0 mismatches over
  3,000 random cases and a focused FIPR/FTRV/FSCA/FSRRA/FMAC run.
- The shadow check (interpreter against translated code during the game):
  7.19 M compared calls, 0 mismatches.
- Cost: about +3.3% whole-game host time.

### 4.4 The ARM7 is 4.6-8.1x slower than a naive model

**Symptom.** The sound CPU's speed decides the sound driver's command latency,
the time to the first sound, and races between the SH-4 and the driver. We had
one: a boot-time "driver busy" (SDE_ERR_DRV_BUSY) right after the driver
starts. It is also a large host cost: the driver never idles, so an emulator
runs as many ARM instructions as its cost model allows.

**Wrong assumption.** One ARM cycle per S/N/I cycle at about 22.6 MHz, i.e.
around 1 cycle per simple instruction. This is common in emulators.

**Hardware.** Disc 4 (3.5): every memory access, instruction fetches included,
costs about 8.125 ARM cycles, and every internal cycle about 3.9. The ARM gets
about 63 memory accesses per sample, 2.78 M per second. Simple loops are 8.1x
slower than the 1-cycle model, multiplies 4.6x. SH-4 traffic to sound RAM
slows the ARM by a further 6.8% (reads) to 20.5% (writes).

**Change.** v0.6.2, commit `9f982bd`: ARM7 cycle costs come from a per-class
table of (memory accesses, internal cycles) in eighths of a cycle. Setting
`ILLBLEED_ARM_COST=hw` selects A = 65/8 and I = 31/8.

**Result.** Under `hw`, the probe harness's ARM7 page matches the console's
photos within 1% on all ten kernels. The sound driver runs 7.4x fewer
instructions (94.9 M instead of 699.0 M on the attraction test route). Disc 5
then timed a loop the weights were not fitted to (sound-RAM load, add, store,
branch): 331.5 iterations per ms on the console, 328.2 under `hw`, 2512 under
the default model.

**Not done yet.** `hw` is **opt-in**. The default keeps the old model, because
the change alters guest timing (driver latency, the boot race) and the golden
hashes. It needs its own playtest-gated change before it becomes the default.

### 4.5 G2 DMA: 26.5 and 39.7 cycles per byte, not 4

**Symptom.** Sound data uploads to sound RAM complete at the wrong time
relative to the SH-4 code that waits for them and the driver that uses them.
We first noticed it as a boot segment that took 6.1 ms in our runtime and
49.8 ms in Flycast.

**Wrong assumption.** First len / 4 cycles, which was 16x too fast. Then 4 CPU
cycles per byte, from the G2 bus width (16-bit at 25 MHz, 50 MB/s). Flycast
uses about the same (4.004 on the probe page).

**Hardware.** 26.52 cycles per byte to sound RAM (7.52 MB/s), 39.69 from it
(5.02 MB/s). That is 6.6x and 9.9x longer. Sound RAM sets the pace, not the
bus (3.4).

**Change.** Opt-in: `ILLBLEED_G2_COST=hw` (after disc 5) uses the measured
rates, together with the measured cost of SH-4 accesses to sound RAM and the
AICA (3.4). The default still uses 4 cycles per byte and charges nothing for
CPU accesses, so the golden hashes are unchanged. It costs nothing at run
time, but it changes guest timing, so becoming the default waits for the same
playtest gate as 4.4.

**Result.** Disc 5 confirmed the DMA rate over 2 MB (26.47) and measured the
CPU side (about 105 cycles per 32-bit write, FIFO-polled or not). With
`ILLBLEED_G2_COST=hw` the probe harness gives disc 5's sound-RAM page within
3.5% on every row. In the game, the boot-time sound RAM clear
(`sdSndMemClear`, once, in `sdDrvInit`) takes 295 ms instead of 100 ms, the
console's ~303; the game's main loop starts 0.4 s later and control comes 3
fields later on the golden route.

### 4.6 The DSP read latch, and a probe that corrupted its own results

**Symptom.** Disc 2's DSP pages disagreed with our model on 23 of 43 rows, and
with Flycast on 41.

**Wrong assumption, in the probe.** The probe loaded each program 16 bits at a
time while the DSP was running, and stopped it by zeroing the program while it
ran. Two artefacts followed:

- **Load.** A step whose word 2 (MWT, TABLE, SHIFT) was already written but
  whose word 3 (MASA, NOFL) was not yet written stored 0x0800 into the data
  word that MADRS[0] pointed to. Re-running our model with that value
  reproduces 7 of the "wrong" rows exactly.
- **Stop.** Zeroing the program mid-run turned the steps before a write into
  all-zero steps. Several rows hold exactly 0x40000 x (1 + 0x800 / 4096), the
  all-zero step's ACC.

**Hardware, done right** (disc 4). MADRS[0] points at a scratch word. Each MPRO
step is written in the order word 3, 1, 0, 2, so the fields that start memory
traffic land last. Results are read while the program still runs, and the
program is stopped by clearing word 2 of every step first. With that, every
row of program P1 equals our model (3.7), so disc 2's mismatches were the
probe's fault. What remains is the read-latch rule for memory reads.

**Change.**

- None needed for P1.
- The latch rule is **not implemented**. It changes results only for a program
  that puts an IWT anywhere other than 2 steps after an odd-step MRD, which the
  manual forbids. The next step is to check Illbleed's 108-step reverb program
  once for such placements. If there are none, this stays documentation.

### 4.7 Probe discs that never ran

**Symptom.** Disc 1 versions V1.000 and V1.001 showed the BIOS logo and the SEGA
licence screen, then reset to the menu. Not even the first stage colour (a blue
border) appeared, so our first instruction never ran.

**Wrong assumption.** That a TOSEC-style 3-track image would boot from the
drive emulator. It used raw 2352-byte sectors, the boot file at the start of the
high-density area, and a full TOC1 table in IP.BIN.

**Hardware.** The same program, rebuilt on the 5-track layout of openMenu's own
disc, ran to completion (V1.002). That layout uses cooked 2048-byte data tracks,
the boot file at the **end** of the high-density area, and the TOC in the form
GD MENU Card Manager writes. The cause was the layout, not the program or the
bootstrap. Which detail matters (the boot file position, the sector format or
the TOC) was not isolated.

**Change.** `dcdisc.py` writes the openMenu layout by default (commit
`bb92586`). Every later disc booted first time.

### 4.8 Status: applied, opt-in or queued

| Item | Measured | In STILLBLEED | Commit (tag) |
|---|---|---|---|
| SH-4 clock 199,494,333 Hz; TMU = CPU / 16 | Discs 2, 3, 4 | Applied | `7ea05f5` (v0.6.1) |
| VGA field 59.94 Hz from a pixel-clock field length | Discs 2, 3, 4 | Applied (59.9401 Hz; 30 ppm residual queued) | `7ea05f5` (v0.6.1) |
| AICA 44,100 per RTC second, exact integer schedule | Disc 2 | Applied (+26 ppm not modelled) | `7ea05f5` (v0.6.1) |
| Cycles per instruction about 1 for cache-resident code (not about 4) | Discs 1, 4 | Confirmed: the default CPI 1 (introduced as a guess in `374fdd6`) was kept | `374fdd6` (v0.5.0) |
| FMAC fused, FSRRA correctly rounded | Disc 2 | Applied, then superseded by the model | `05726a7` (v0.5.1) |
| FIPR/FTRV/FSRRA/FSCA bit-exact; DN = 1 tiny-result rounding | Discs 2, 3 | Applied | `94fa486`, `c30afe2` (v0.5.4) |
| Envelope step machine, KRS rule, KYONEX timing | Disc 2 | Applied | `7472de4` (v0.5.1) |
| MIXS send gain 127/128 | Discs 2, 4 | Applied | `7b0a937` (v0.5.1) |
| DSP P1 semantics | Disc 4 | Model confirmed, no change | |
| ARM7 cost weights A = 65/8, I = 31/8 | Disc 4; confirmed on a new kernel by disc 5 (-1.1%) | **Opt-in** (`ILLBLEED_ARM_COST=hw`) | `9f982bd` (v0.6.2) |
| G2 DMA 26.5 / 39.7 cycles per byte | Discs 4, 5 | **Opt-in** (`ILLBLEED_G2_COST=hw`; default 4) | branch `hw5-timing` |
| G2 CPU access costs with posted writes (104 / 160 per write, reads 253 / 181, FIFO status) | Discs 4, 5 | **Opt-in** (`ILLBLEED_G2_COST=hw`) | branch `hw5-timing` |
| Maple DMA time (202 us GETCOND, 1028 us time-out, frames in series) | Disc 5 | Not modelled on purpose: completing at once gives one field less input latency than the console | |
| ARM slowed by SH-4 sound-RAM writes and G2 DMA (26-30%) | Disc 5 | Queued, low value | |
| TA input by store queues, 52.6 cycles per 32-byte unit | Disc 4 | Queued (measure Illbleed's per-frame burst count first) | |
| VRAM, PVR, system-bus and TMU per-access costs | Disc 4 | Queued | |
| CH2 DMA 0.372 cycles per byte | Disc 4 | Queued | |
| Static SH-4 pipeline costs per block (FPU latency, dual issue) | Disc 4 | Queued (translator work) | |
| DSP memory-read latch | Disc 4 | Queued (check the game's program first) | |
| Interrupt entry ~20 cycles; CCR read-back; VGA field 3,328,330 | Discs 3, 4 | Queued, low value | |
| ARM contention from SH-4 accesses | Disc 4 | Queued, low value | |
| Cache-miss, P2 and write-through costs | Disc 1, 4 | Not planned (would need a cache-tag model on the fast path) | |

The ranking and reasoning for the queued items are in
[probe4_analysis.md](../tools/dc_timing_probe/results/probe4_analysis.md),
"Ranked runtime changes". The rule we follow: model only what the game can
observe, or what costs nothing at run time.

---

## 5. Method: reproduce it yourself

### 5.1 What you need

- A Dreamcast with a way to boot homebrew GD-ROM images. We used a GDEMU-type
  optical drive emulator with openMenu, managed with GD MENU Card Manager.
  Other loaders should work, but the disc layout has only been proven on that
  setup (4.7).
- A display. We used VGA. The probes also detect RGB and composite cables, and
  NTSC and PAL modes, but they have not been run that way yet.
- A camera or phone for photographing the screen.
- On the PC: Python 3, and clang-cl for the discs that build expected values
  from our runtime's C code (discs 2, 3 and 4). The build scripts look for
  clang-cl under a Scoop install; see `CLANG` in `tools/dc_timing_probe/build2.py`.
- **An IP.BIN from a disc you own.** A GD-ROM needs Sega's IP.BIN bootstrap to
  boot. It is not in this repository and never will be. The build copies it at
  build time, read-only, from `--ip-template <your IP.BIN or .gdi>`, or from
  `extracted/IP.BIN` if you have run `tools/gdi_extract.py` on your own disc
  image. Apart from that bootstrap, the discs contain only our own code and
  data. The images are for personal use; do not distribute them.

### 5.2 Build the discs

From the repository root:

```powershell
python -I tools/dc_timing_probe/build.py  --ip-template "<your disc>.gdi"   # disc 1 (and --fill: test disc A)
python -I tools/dc_timing_probe/build2.py --ip-template "<your disc>.gdi"   # disc 2
python -I tools/dc_timing_probe/build3.py --ip-template "<your disc>.gdi" --copy-to <folder>   # disc 3
python -I tools/dc_timing_probe/build4.py --ip-template "<your disc>.gdi" --copy-to <folder>   # disc 4
```

Each build writes a folder of six files (`disc.gdi`, `track01.iso`,
`track02.raw`, `track03.iso`, `track04.raw`, `track05.iso`), under
`build-dcprobe*/gdemu/` (gitignored). It then runs `check_gdi.py`, which reads
the image the way GD MENU Card Manager and the BIOS do. `--copy-to` copies the
six files to a folder of your choice. Every disc has its own serial
(T0000IRP / IRQ / IRR / IR4), so they can sit side by side in the menu.

Full details (page layouts, kernels, build options, shorter test builds) are in
[tools/dc_timing_probe/README.md](../tools/dc_timing_probe/README.md).

### 5.3 Load and run

1. In GD MENU Card Manager (openMenu selected), add the `disc.gdi` and save to
   the SD card. Leave "GDI Shrink" unchecked.
2. Boot it from openMenu. After the SEGA licence screen the probe shows stage
   colours, then its pages.
3. Discs 2-4 show each page as soon as its test finishes, so a later hang
   cannot lose it. Then all pages repeat forever.
4. Run times: disc 2's clock page alone takes about 92 s; disc 4 takes about
   2.5 minutes to reach the repeating loop.
5. Discs 2-4 are silent: MVOL is 0, and the channels play zero samples.

If the console resets or hangs, the last stage colour shows how far it got. A
dark red **exception screen** lists the vector, EXPEVT, SPC, the registers and
the test that was running. Photograph it.

### 5.4 Read the results

- **Photograph every page**, square to the screen, with the whole text area
  sharp.
- **Per-row checksums.** Every row ends in a 2-digit hex checksum,
  h = (h x 31 + c) & 0xFF.
  - Disc 1 hashes the row's first 38 characters as laid out.
  - Discs 2-4 hash only non-space characters, so a row can be typed with any
    spacing.
- **Check the typed rows:**

  ```powershell
  python -I tools/dc_timing_probe/check_rows.py rows.txt            # disc 1; also prints a CSV of the kernel rows
  python -I tools/dc_timing_probe/check_rows.py --probe2 rows.txt   # discs 2-4
  ```

  Each row prints OK or BAD. A BAD row has a misread character: look at the
  photo again. Our transcripts passed 81/81 (disc 1), 142/142 (disc 2) and
  205/205 (disc 4).
- **Disc 3** checks itself. The console computes every output, hashes it per
  block (FNV-1a), and compares it with hashes baked in at build time, so its
  page 1 shows only PASS/FAIL, hashes and counts. On a FAIL, pages 2-5 give the
  first wrong input, the hardware value and the expected value. The operands
  come from an xorshift32 generator that the disc also runs, so any failing
  input can be rebuilt from its index.
- **QR codes (disc 5).** Each page is also shown as a QR code of its text (Y
  switches views). Scan it with a phone, or photograph it and run
  `qr_decode5.py`, which decodes the photos, checks every row checksum and the
  page checksum (PCK, FNV-1a) and lines the pages up against the expected file.

### 5.5 Compare with an emulator or a runtime

The same disc images run in:

- **STILLBLEED's runtime**, through the probe harness. It prints the same pages
  as text; the build command is in the probe README.
- **Flycast**, through `flycast_run2.py`. It runs Flycast on a hidden desktop
  and reads the pages over its GDB server. Build the disc with `-D NO_TRAPA=1`
  for disc 4, because Flycast's GDB agent intercepts `trapa`.

Shorter builds for this (`-D CLOCK_SECS=2 -D HOLD_FIELDS=2 ...`) are listed in
the README. [probe4_expected.txt](../tools/dc_timing_probe/results/probe4_expected.txt)
holds both emulators' disc 4 pages next to each other. To check your own
emulator, run the discs and compare page by page with the hardware transcripts.

### 5.6 Design pitfalls we hit

- **The real boot state is hostile.** The bootstrap enters 1ST_READ.BIN with
  SR.BL = 1, a zeroed VBR and the caches off (3.8). Any exception is then a
  silent reset. Install your own VBR handlers and clear BL before anything
  else, and draw an exception screen instead of resetting. Emulators with HLE
  boot do not show this.
- **The disc layout matters on a drive emulator.** Copy a layout that is known
  to boot on the target setup (4.7). Change one thing per test disc, so that a
  failure points at one cause. Test disc A (`--fill`, a colour fill and
  nothing else) exists for this.
- **Do not write a running DSP program.** Load it step by step with the
  memory-traffic fields last, and point MADRS[0] at scratch. Read the results
  before stopping it, and stop it by clearing word 2 of every step first
  (4.6).
- **FPU traps must not end the disc.** Disc 3 feeds denormals and special
  values. Its own VBR+0x100 handler counts EXPEVT 0x120, sets SPC += 2 and
  RTEs. The main code runs with SR.RB = 0, so the handler's bank-1 registers
  do not clobber it. Keep FPU instructions out of delay slots so that SPC + 2
  is right. In the end there were 0 traps, but the guard cost nothing.
- **Do not time with TMU0 and assume 12.5 MHz.** Time against the AICA RTC, and
  use performance counter 1 for CPU cycles. The PMC needs a clear (0x2000)
  before 0xC023, and the 48-bit count's high word should be read twice.
- **Subtract the loop.** `dt` / `bf` costs 3 cycles on hardware, and dividing
  it in skewed disc 1's FPU latencies. Measure an empty loop on the same disc.
- **Long kernels outgrow branches and literal pools.** A 16 KB straight-line
  body is out of reach of `bf` / `bra` and its pool. Put the pool before the
  loop and close the loop with `bt` + `jmp`.
- **Clear an interrupt status bit before you align to it.** Disc 5 waited for
  ISTNRM's vblank bit to start a 120-vblank window, but the bit was already
  set, so the window started mid-field and its "field rate" was 0.8% off.
  Clear the bit, then wait twice.
- **Record which cost model produced the expected pages.** Disc 5's expected
  ARM7 rate came from the runtime's default model, which looked like a 7.6x
  discrepancy; under the hardware model it was 1% off.
- **Report progress from inside a test, not just at the end.** Disc 4's FIQ
  tests timed out, and because the count is written only on completion we
  cannot tell an FIQ storm from no FIQ or a crash.
- **Read MEMS registers directly** (0x4400 + 8n) to tell "IWT did not write"
  from "IWT wrote other data".
- **Emulators are not ground truth for these questions.** They are excellent
  oracles for "same instructions, same result", but on these pages every
  emulator we compared differed from the console somewhere: clock, FPU edge
  cases, DSP, ARM7 speed or DMA rates.

### 5.7 Contributing results

Data from more consoles makes every number here stronger. Especially useful:

- other board revisions and regions (and the console's serial range, if you
  know it);
- NTSC (480i) and PAL (50 Hz) runs, not only VGA;
- a real GD-ROM drive (burned discs or a drive emulator in a different mode);
- repeat runs of the clock pages: the crystal tolerance between consoles is
  exactly what a single console cannot show.

To contribute, run the discs, photograph every page, type the rows in, and
check them with `check_rows.py`. Then send the transcript in the format of the
files in `tools/dc_timing_probe/results/` (header lines saying the disc,
version, date, console region and revision if known, video mode and loader,
then the rows). Please do not send disc images or anything from a game disc.

---

## 6. Raw data and file formats

All in [tools/dc_timing_probe/results/](../tools/dc_timing_probe/results/):

| File | Contents | Format |
|---|---|---|
| `hw_2026-12-06_vga.txt` | Disc 1, both passes, 81 rows | One screen row per line, ending in its checksum. No header. `check_rows.py` turns the kernel rows into CSV. |
| `hw2_2026-12-06_vga.txt` | Disc 2, all 8 pages, 142 rows | One screen row per line, checksum last. No header; page order as in the probe README. |
| `hw3_2026-12-06_vga.txt` | Disc 3 pages 1, 3-6 and an explanation of the three wrong words | A header, then the rows as summarised text. Not row-checksummed: disc 3 verifies itself with block hashes. |
| `hw4_2026-12-07_vga.txt` | Disc 4, all 13 pages, 205 rows | A header, then rows grouped by page with the checksum last, then a summary |
| `probe3_expected.txt`, `probe3_special_index.txt`, `probe3_edge_index.txt` | Disc 3's expected page 1, and which case and word each SPECIAL / EDGE index is | Text |
| `probe4_expected.txt` | Disc 4's pages from STILLBLEED's runtime and from Flycast | Text, same layout as the hardware pages |
| `probe4_analysis.md` | Disc 4: per-access derivations, ARM7 model fit, DSP latch rule, ranked runtime changes | Markdown |
| `hw5_2026-12-10_vga.txt` | Disc 5, pages 1-6 as decoded from the QR codes | A header, then each page's QR text: rows with " #XY" checksums, a last "PCK" line (FNV-1a 32 of the page) |
| `probe5_expected.txt`, `probe5_analysis.md` | Disc 5: what each page measures and our runtime's pages; the analysis of the hardware run and the runtime changes | Text, Markdown |

Disc 4's `gen/kernels.txt` (written by `build4.py`) says what every kernel row
measures, with N and U. The kernel code itself is in `probe4_gen.py`
(`define_kernels`, `arm_program`), and in `probe.s` for disc 1.

The rows are plain whitespace-separated text and parse easily. The checksum
makes each row self-validating, which is worth keeping if you transcribe your
own runs. [docs/hardware_measurements.csv](hardware_measurements.csv) is a
hand-made, one-row-per-fact summary of the values on this page, with the
source page for each.

The original photographs are ours. They are not in the repository; the
transcripts are the published record.

---

## 7. Limitations and open questions

**Scope.**

- **One console.** Its revision, region and serial were not recorded.
  Crystal-dependent values (the clock rates in 3.1, the AICA's +26 ppm) can
  differ by tens of ppm between consoles. Treat them as one sample, not a
  specification.
- **VGA only.** No NTSC 480i or PAL runs. 59.9383 Hz is the VGA field; other
  modes are unmeasured.
- **An emulated drive.** All discs ran from a GDEMU-type drive emulator, not a
  real GD-ROM. Nothing here measures real drive timing (seek, read speed).
  STILLBLEED's drive timing is a model, not a measurement.
- **Short windows.** The clock repeats to about 2 ppm across discs, but disc 4's
  5 s window is short. The AICA rate comes from a single interval of about
  1 s, with a resolution of about 23 ppm.
- **Single-run DMA rows.** The DMA and TA rows are one run each, not
  minimum-of-5.

**Open questions.**

- **ARM7 FIQ.** Both FIQ tests timed out on hardware (Flycast too; our runtime
  completes them). We cannot yet tell an FIQ storm (an acknowledge sequence the
  hardware does not accept) from no FIQ or a crash. Illbleed's own sound
  driver's FIQ handler works on hardware with its own sequence, so this is
  about the probe.
- **TA by CH2 DMA** timed out, although CH2 DMA to texture memory worked in the
  same run. The DMAC/SB setup for the TA path is unverified.
- **DSP latch.** MEMS13/14 read directly held a value the in-program rows did
  not show (3.7).
- **Untested.** Whether the direct (DISDL) output has the 127/128 gain;
  positive KRS + OCT; the S/N/I classes of 3.5 that were not timed; FMAC with a
  DN = 1 tiny result; memory-card (VMU) Maple commands (no card answered on the
  disc 5 run).
- **Disc 5's page 1 clock rows** (CYC/VBL 3,301,884, "60.5714 Hz by TMU0") are
  not a clock measurement: the alignment wait returned at once on a stale
  vblank bit, so the 120-vblank window was 119.05 fields (our runtime, with the
  same disc: 119.53). Discs 2-4's 59.9383 Hz stands.
- **Unexplained.** The 0.12% slower PMC/TMU ratio during the DMA tests (3.4).

**Provenance.** The photographs and transcripts are our own work. Each
transcript was typed from photographs of each page and checked row by row with
`check_rows.py`, except disc 3, whose console-side hashes are the check. The
FPU model is third-party work (credited below); the probe discs only test it.

---

## 8. Licence and how to cite

**Licence.** The probe-disc sources, the tools, the transcripts, the analysis,
this document and `hardware_measurements.csv` are part of STILLBLEED and are
under the MIT licence ([LICENSE](../LICENSE)). You may reuse the numbers and the
data files in emulators, recompilations, documentation and homebrew, with
attribution as the licence requires.

Third-party parts keep their own terms
([THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)):

- the probe font (font8x8, public domain);
- the bit-exact SH-4 FPU model `sh4_fpu_approx` by Stefanos Kornilios Mitsis
  Poiitidis (MIT; write-up at drk.emudev.org/blog/sh4-fpu/).

The video register values follow KallistiOS (BSD), and the disc layout follows
the rules of GD MENU Card Manager; no code is copied from either. Flycast is
named on this page only as a comparison: it was run as a separate, unmodified
program, and nothing from it is included.

The IP.BIN bootstrap that a built disc contains is Sega's. It is copied from
your own disc at build time and is not covered by this licence.

**How to cite.** Please cite the document and the exact commit you read, for
example:

> STILLBLEED project, "Dreamcast hardware measurements" (docs/HARDWARE.md),
> probe discs 1-5, measured 2026-12-06 to 2026-12-10, commit `<hash>`.

For a single value, add the disc and page (for example "disc 3, page 6: 199,494,333
CPU cycles per RTC second"). The transcripts in
`tools/dc_timing_probe/results/` are the primary source. Prefer them over
this summary if the two ever disagree, and please tell us if they do.
