# Dreamcast SH-4 timing probe

A homebrew GD-ROM image that times small SH-4 loops on a real Dreamcast with
TMU0 and shows the results on screen, so they can be photographed and typed
back in. It is used to calibrate the recompiled runtime's cycle model (the
`ILLBLEED_CPI` and memory and bus costs) against the hardware, and to compare
both with Flycast.

**The results, what they changed in STILLBLEED and how to run the discs on your
own console are summarised in [docs/HARDWARE.md](../../docs/HARDWARE.md)**
(with a CSV of the measured values). This README is the detailed reference for
the discs themselves.

Everything here is original work under the MIT licence, except
`dclib/font8x8_basic.s` (public domain, see below). The disc build copies the
IP.BIN bootstrap from **your own** game disc at build time. Sega's bootstrap
is never stored in this repository, and the images are for personal use only.

## Files

| File | What it is |
|---|---|
| `probe.s` | The probe program: kernels, measurement, result pages. |
| `fill.s` | Test disc A: the smallest 1ST_READ.BIN that shows whether our code runs at all (screen blue, then green). |
| `dclib/*.s` | Reusable SH-4 code for test discs. `hw.s` has register addresses and the entry state the real bootstrap leaves. `macros.s` has CALL/ENTER/LEAVE, `DIAG_ENTRY` and `CRASHPOINT`. `sys.s` has `ccr_set`, `tmu_init` and `wait_vbl`. `video.s` has cable detection and 640x480 RGB565 modes. `text.s` has 12x16 framebuffer text, decimal and hex formatting, and row checksums. `diag.s` has the stage colours and the exception screen. Plus the font. |
| `sh4asm.py` | A small SH-4 assembler with literal pools, macros, `.rept`, `.include` and `.assert`. Every instruction is cross-checked with `recomp/sh4/decode.py`. |
| `dcdisc.py` | GD-ROM image writer: ISO9660, IP.BIN header, and two layouts: openMenu's 5-track cooked layout (default) and the old 3-track TOSEC one (raw Mode 1 sectors with EDC/ECC). |
| `build.py` | Assembles `probe.s` (or `fill.s` with `--fill`), writes the IP.BIN and the disc, and runs `check_gdi.py`. |
| `check_gdi.py` | Reads a `.gdi` the way GD MENU Card Manager does, reads the boot file through the ISO9660 by absolute sector as the BIOS does, and prints what the manager and openMenu will show. |
| `check_rows.py` | Checks the checksums of rows typed in from a photo and turns them into CSV. |
| `harness/probe_harness.c` | Runs the probe's `1ST_READ.BIN` in this repo's runtime and prints the same table (for disc 2: all eight pages as text). |
| `probe2.s` | Disc 2: clock, FPU and AICA tests (see "Probe disc 2" below). |
| `probe2_gen.py` | Disc 2's generated data: FPU cases with the bit-exact result under each rounding hypothesis, FSCA/FSRRA exact values, AICA DSP programs and command lists, envelope and rate settings. `--table` prints the hypothesis table. |
| `harness/dsp_expect.c` | Links `runtime/src/aica_dsp.c` and `aica_voice.c` and runs disc 2's DSP command lists on our model; its values are the disc's "OURS" column. |
| `build2.py` | Builds disc 2 (generator, `dsp_expect`, assembler, IP.BIN, openMenu layout, `check_gdi`). |
| `flycast_run2.py` | Runs disc 2 in Flycast on a hidden Windows desktop (no window appears) and prints its pages over GDB. Also runs disc 3 (`--sym build-dcprobe3/probe3.sym`). |
| `probe3.s` | Disc 3: bit-exact FPU tests (FSCA, FSRRA, FIPR, FTRV, FPSCR flags, plain IEEE ops) and the CPU clock (see "Probe disc 3" below). |
| `harness/probe3_expect.c` | Disc 3's expected values: the bit-exact model in `third_party/sh4_fpu_approx` (MIT) and our runtime's IEEE semantics; block hashes, tables, case records. |
| `build3.py` | Builds disc 3 (`probe3_expect`, `gen/probe3_data.s`, assembler, IP.BIN, openMenu layout, `check_gdi`, `--copy-to`). |
| `probe4.s` | Disc 4: clock, AICA DSP redo, SH-4 memory / MMIO / cache / instruction timing, ARM7 timing, DMA and TA input (see "Probe disc 4" below). |
| `probe4_gen.py` | Disc 4's generated parts: the SH-4 timing kernels, the DSP command lists (disc 2's programs, loaded safely), a small ARM7 assembler and the ARM7 test program, `gen/kernels.txt` (what every row measures). |
| `build4.py` | Builds disc 4 (`probe4_gen`, `dsp_expect`, assembler, IP.BIN, openMenu layout, `check_gdi`, `--copy-to`). |

| `probe5.s` | Disc 5: sound RAM clear timing, Maple DMA timing, optional AICA filter tones; every page as a QR code and as text (see "Probe disc 5" below). |
| `probe5_gen.py` | Disc 5's generated parts: QR tables, AICA lists, the tone sequence, the ARM7 loop program. |
| `build5.py` | Builds disc 5 (`probe5_gen`, assembler, IP.BIN, openMenu layout, `check_gdi`, `--copy-to`). |
| `qrgen.py` | QR code tables for `dclib/qr.s` and a reference encoder (after Project Nayuki's QR Code generator, MIT). |
| `dclib/qr.s` | QR encoder for test discs (byte mode, one fixed version / level / mask): Reed-Solomon, placement, drawing. |
| `probe6.s`, `probe6_gen.py`, `build6.py` | Disc 6: PowerVR exactness and timing, ARM7 FIQ, CH2 DMA; results as looping QR pages (see "Probe disc 6" below). |
| `probe7.s`, `probe7_gen.py`, `build7.py` | Disc 7: render sanity cases, then disc 6's render cases with a fixed render setup; QR pages (see "Probe disc 7" below). |
| `probe8.s`, `probe8_gen.py`, `build8.py`, `probe8_read.py`, `probe8_fit.py` | Disc 8: targeted PowerVR stimuli with every target dumped whole; `probe8_read.py` decodes the pixels, `probe8_fit.py` checks them against the rules measured on the console (see "Probe disc 8" below). |
| `probe9.s`, `probe9_gen.py`, `build9.py`, `probe9_fit.py` | Disc 9: blend, dither, fog blend, bilinear scales, HALF_OFFSET bits, the bit-20 VRAM scan and vblank / RTC timing; `probe9_gen.py` checks every render's tiles at build time (see "Probe disc 9" below). |
| `probe10.s`, `probe10_gen.py`, `build10.py`, `probe10_fit.py` | Disc 10: ARM7 / AICA timing by the sample clock (CA), timers A/B/C, ARM7 instruction classes and register wait states, FIQ behaviour, TA parameter sizes and render-done times of small scenes (see "Probe disc 10" below). |
| `oracle.py`, `oracle_expect.json`, `results/hw6..9_2026-12-13_payload.dat`, `results/hw10_2026-12-15_payload.dat` | The hardware oracle: runs discs 6-10 in our runtime and compares every result with the console's payload; known differences are tied to d2.md's fix list, disc 10's to hardware-probes.md's (see "Hardware oracle" below). |
| `qr_decode6.py` | Reads disc 6's, 7's, 8's, 9's and 10's QR pages from a phone video, photos or dumps; checks, decompresses and compares per case with our runtime and Flycast. |
| `flycast_run6.py` | Runs disc 6 in Flycast on a hidden desktop and saves its payload. |
| `qr_decode5.py` | Reads disc 5's QR codes from photos or screen dumps (zxing-cpp), checks every checksum, diffs against the expected pages. |

## Build

```powershell
python -I tools/dc_timing_probe/build.py                     # disc B, the probe (IP.BIN template: extracted/IP.BIN)
python -I tools/dc_timing_probe/build.py --fill              # disc A, the green-screen test
python -I tools/dc_timing_probe/build.py --ip-template "<your disc>.gdi"   # opened read-only
python -I tools/dc_timing_probe/build.py --safe              # safe variant, see below
python -I tools/dc_timing_probe/build.py --layout tosec      # the old 3-track layout (V1.001)
python -I tools/dc_timing_probe/build.py -D CRASH_AT=5 --out <dir>   # test the exception screen
```

Output goes to `build-dcprobe/`, which is gitignored:

- `build-dcprobe/gdemu/A/` (disc A) and `build-dcprobe/gdemu/B/` (disc B, the probe) each hold `disc.gdi`, `track01.iso`, `track02.raw`, `track03.iso`, `track04.raw` and `track05.iso`. **These two folders are the deliverables.**
- `1ST_READ.BIN`, `IP.BIN`, `probe.lst` (listing), `probe.dis` (independent disassembly) and `probe.sym`; disc A's are in `build-dcprobe/fill/`.

`--safe` builds `build-dcprobe-safe/gdemu/SAFE/`: title `ILLBLEED RECOMP
TIMING PROBE SAFE`, serial `T0000IRS`. It never writes CCR, so the caches stay
off as the bootstrap left them, and it skips the two store-queue tests (they
show 0.00). Its numbers are not comparable with the normal disc; it exists to
tell a cache or store-queue problem apart from anything else.

### Disc layout (since V1.002): a copy of openMenu's disc

V1.000 and V1.001 used the TOSEC 3-track layout (raw 2352-byte tracks, the
ISO9660 and 1ST_READ.BIN at the start of track 3) and reset straight after the
SEGA licence screen on the user's console, without running our first
instruction. The menu disc that GD MENU Card Manager writes for openMenu boots
on the same console, so the discs now copy its layout. The rules come from the
manager's `DiscUtils/GDROM/GDromBuilder.cs` and were checked against the
openMenu disc on the user's SD card:

```
5
1 0 4 2048 track01.iso 0          cooked ISO9660 at LBA 0: 16 empty sectors, PVD, path tables, root, README.TXT
2 450 0 2352 track02.raw 0        audio, ONE silent sector
3 45000 4 2048 track03.iso 0      IP.BIN (0-15), PVD 16, terminator 17, path tables 18-19, root 20: 21 sectors
4 <t5 - 151> 0 2352 track04.raw 0 audio, one silent sector, 150 sectors before track 5
5 <t5> 4 2048 track05.iso 0       1ST_READ.BIN, then 150 zero sectors, ending at LBA 549150
```

- The ISO9660 covers the whole high-density area (LBA 45000-549150) with absolute sector numbers. Its volume space size is 504150.
- The boot file is placed last, at 549150 - 150 - its sector count, so it ends 150 sectors before the end of the area. Track 5 starts at the first file.
- Track 3 holds only the IP.BIN and the ISO9660 structures, and the path tables and root directory there point at the file in track 5.
- Data tracks are cooked 2048-byte `.iso` files and the `.gdi` has LF line ends.
- Directory records carry volume sequence number 0 and the PVD's root record carries 1, as DiscUtils writes them.
- The IP.BIN TOC is in GDromBuilder's form: the 0x100 magic and the first/last/lead-out words are zero, and the entries for tracks 3, 4 and 5 are FAD + type (0x41 data, 0x01 audio). There is no `TOC1` table.

The only differences left from openMenu's disc are listed in "Differences from openMenu's disc" below.

The IP.BIN header:

| Field | Value |
|---|---|
| Title | `ILLBLEED RECOMP TIMING PROBE` (disc A: `PROBE TEST A FILL`) |
| Serial (product number) | `T0000IRP` (disc A: `T0000IRA`) |
| Version | `V1.002` (disc A: `V1.000`). V1.000 and V1.001 used the old layout and reset after the licence screen. |
| Date | build date |
| Media | `GD-ROM1/1` |
| Area | `JUE` (region free, with the bootstrap's three area strings set to match) |
| Peripherals | `E000F10`: VGA allowed, standard controller |
| Maker | `SEGA ENTERPRISES` |
| Boot file | `1ST_READ.BIN` |

The device-info CRC is computed over the serial and version.

The bootstrap (0x300-0x7FFF) is Illbleed's, copied at build time. openMenu's
IP.BIN has an older Sega bootstrap with a cut-down bootstrap 1 (no
register-init table, no Windows CE or flash check). It is not used, for two
reasons:

- **Licence.** It ships in GD MENU Card Manager's repository under GPL-3, and
  openMenu's own source (BSD) does not contain it. Either way, the code is
  Sega's bootstrap with small patches, so no licence can permit reusing it.
- **Testing.** Keeping Illbleed's bootstrap means A and B change only the
  layout compared with V1.001, so the result isolates the layout.

`--ip-template <openMenu disc.gdi>` would copy openMenu's bootstrap instead,
at build time and for personal use, if the layout turns out not to be the
cause. The other templates write their own header in the same way.

The old 3-track writer (`--layout tosec`) still writes a full `TOC1` table
(track 3 at FAD 45150, lead-out) and reproduces Illbleed's own IP.BIN byte for
byte from Illbleed's layout.

### Differences from openMenu's disc

Compared byte by byte with the openMenu disc on the user's SD card:

- **IP.BIN header:** title, serial, version, date, company, CRC and peripherals (`E000F10`, where openMenu has `0199810`). Both have VGA set and Windows CE off. Area `JUE`, maker, media and boot file name are identical.
- **IP.BIN TOC:** same form. Only the track 4 and track 5 positions differ.
- **IP.BIN bootstrap:** Illbleed's instead of openMenu's. The differences are 10 bytes at the 0x3800 entry (Illbleed's also sets r15), 881 bytes in bootstrap 1 (0x5800-0x5FFF) and 75 bytes in bootstrap 2 (its literal at 0x60C0 and the IP version string). The area strings at 0x3700 are identical.
- **ISO9660:** volume ID, dates, and the path table size (openMenu has 10 subdirectories, we have none). Track 3 has 21 sectors, where openMenu's has 31 for those directories. Track 1 has 22 sectors (one file, where openMenu has two).
- **Track 5:** 151 sectors on disc A and 155 on disc B, where openMenu's has 3411. Our only file is small, but it ends at the same place (LBA 549000) with the same 150-sector tail.

On real hardware the IP.BIN bootstrap (not the BIOS) enters `1ST_READ.BIN`.
Disassembled from Illbleed's IP.BIN, bootstrap 2 at 0x8C00E000 leaves this
state:

- PC = 0xAC010000 (P2)
- SR = 0x700000F0, so BL = 1
- VBR = 0x8C00F400, which the bootstrap has just zeroed
- r15 = 0x8C00F400
- FPSCR = 0x00040000
- CCR = 0 (both caches off)

With BL = 1, any exception is a manual reset. V1.000 also kept BL = 1, so any
fault would have dropped the console straight back to the menu. V1.001 installs
its own vectors and runs with BL = 0.

## Loading it with GD MENU Card Manager (openMenu)

1. Copy both folders, `build-dcprobe/gdemu/A/` and `build-dcprobe/gdemu/B/`, from the Windows PC to the Mac, using a USB stick or a network share. Keep each folder's six files together. Each folder is under 0.5 MB.
2. In GD MENU Card Manager (v2.1.0, openMenu selected), first **remove the old probe entry** (ILLBLEED RECOMP TIMING PROBE, serial T0000IRP, V1.001) and the SAFE one (T0000IRS) if it is still there.
3. Press **+** and pick `A/disc.gdi`, then press **+** again and pick `B/disc.gdi`. The two discs have different serials, so both can be added at once. The list should show:
   - **PROBE TEST A FILL**, serial **T0000IRA**
   - **ILLBLEED RECOMP TIMING PROBE**, serial **T0000IRP**, version V1.002

   Leave "GDI Shrink" unchecked.
4. Press **Save Changes**. The manager copies each disc into the next numbered folder on the SD card and rebuilds openMenu's list.
5. Put the card in the drive and power on. Try **A first**, then **B**. After a reset, `reset_goto = 1` in GDEMU.ini brings the console back to openMenu.

**What disc A tells us.** After the SEGA licence screen, disc A should show:

| What you see | What it means |
|---|---|
| Blue screen for about a second, then solid green, held | Our code runs and our video setup works. The layout or load step was the V1.000/V1.001 problem. Go on to B. |
| Blue screen that stays | Our code runs, but `video_init` went wrong. Report the cable type and the TV or VGA mode. |
| Licence screen, then straight back to openMenu, with no blue | Our first instruction still never runs, even on openMenu's layout. The remaining suspects are the bootstrap, which is Illbleed's here, and the header fields. The next disc would be A rebuilt with `--ip-template` set to openMenu's disc, one change at a time. |

**What disc B tells us.** Disc B is the full probe, the same program as V1.001
with its stage colours and exception screen, on the new layout. If A works,
B should get through the stage colours to the results pages. Where it stops
shows which probe step fails on hardware: see the colour table below, or
photograph the exception screen. If A works and B resets with no colour, the
difference is in the program itself, not the disc.

To check an image yourself, run `python -I tools/dc_timing_probe/check_gdi.py build-dcprobe/gdemu/B/disc.gdi`. It reproduces the manager's rules:

- **GDI line format:** Aaru's GDI regex; a blank line is an error.
- **File list:** track file names must match `trackNN.ext`.
- **Sector counts:** each track file's size must be a multiple of the sector size.
- **Legacy Redump rejection:** a GDI with no `.raw` track whose track 2 LBA equals track 1's sector count is refused.
- **IP.BIN location:** the first sector of the second data track.

It then reads `1ST_READ.BIN` the way the BIOS does: PVD at LBA 45016, root
directory, and the file's absolute sector, which on this layout is in track 5.
It also checks the IP.BIN TOC against the tracks, in either form, and prints
the name, serial, region, VGA flag and the `OPENMENU.INI` entry. On the
openMenu disc itself it reports OK.

Without the manager (plain GDEMU or MODE), copy the six files into a new numbered folder on the SD card instead.

## What appears on screen and what to photograph

After the SEGA licence screen, the probe shows **stage colours**. They are set
in the border and, once its video mode is up, across the whole screen (early
stages) or as a bar along the top (later stages). If the console resets or
hangs, the last colour seen says how far it got:

| Colour | Stage | Where shown |
|---|---|---|
| Blue | 0: first instruction ran | Border; the framebuffer is switched off, so on hardware this should fill the screen |
| Cyan | 1: own exception vectors installed, SR.BL = 0 | Border |
| Green | 2: video mode set | Whole screen, held about 0.1-2 s |
| Magenta | 3: caches switched on (CCR) | Whole screen, held |
| Yellow | 4: TMU0 running | Whole screen, held |
| Orange | 5: text screen drawn ("MEASURING VBLANK RATE") | Bar at the top |
| White | 6: pass A tests running | Bar at the top |
| Grey | 7: pass B tests running | Bar at the top |
| Black | 8: results | Bar at the top |
| **Red** | **Exception** | See below |

**Exception screen.** A dark red screen headed "EXCEPTION - PLEASE PHOTOGRAPH
THIS". It lists:

- the vector: 1 general, 4 TLB miss, 6 interrupt
- EXPEVT, INTEVT and TEA
- SPC, with the opcode at SPC
- SSR, PR, R15 and R8-R14
- STAGE
- WHERE A / WHERE B, which are the pass (0 = A, 1 = B) and the test ID

Each row has a checksum. The console then halts rather than resetting.

After the stages, the screen shows:

1. **Boot.** The title, "MEASURING VBLANK RATE (2 S)...", then "RUNNING PASS A/B TEST nn OF 39", and "VERSION 1.002". This takes well under a minute on hardware; Flycast's interpreter needs about a minute.
2. **Results.** Four pages, switching every 7 seconds and repeating forever:
   - pages 1 and 2: pass A, which writes CCR = 0x0909 (caches on)
   - pages 3 and 4: pass B, which writes CCR = 0x0009 (instruction cache off, N/4 iterations)

   The CCR shown is read back from the register. On hardware the invalidate
   bits read as 0, so expect 0101 for pass A and 0001 for pass B.

Each page has the following rows:

| Row | Content |
|---|---|
| Title line | Page number. |
| `PASS x CCR=.... CABLE=c MODE=...` | Cable: 0 VGA, 2 RGB, 3 composite. Mode: VGA, NTSC or PAL. |
| `VBL 120F <ticks> TK <hz>HZ` | 120 vblanks timed with TMU0. Should read about 59.94 Hz, or 50.00 Hz on PAL. |
| Up to 20 test rows | `ID NAME MIN-CYC MED-CYC INSN CPI CK`. MIN and MED are 200 MHz CPU cycles per loop iteration, the minimum and median of 7 runs. INSN is instructions per iteration. CPI is MIN-CYC / INSN. |

**CK** is a checksum of the row's 38 characters: h = (h × 31 + c) & 0xFF.
It lets misreadings be caught when the rows are typed in from a photo.

**Photograph all four pages.** Hold the camera square to the screen, with the
whole text area sharp. Send the photos, or the typed rows, back. If it fails
instead, send the photo of the exception screen. If there is no exception
screen, report the last colour seen and whether the console reset or hung.
Then:

```powershell
python -I tools/dc_timing_probe/check_rows.py rows.txt > results.csv
```

Each row is reported OK or BAD. A BAD row has a misread character.

## Kernels

Pass A uses CCR 0x0909 and pass B uses CCR 0x0009. The value N is the pass A
iteration count; pass B runs N/4.

**Measurement overhead**

| ID | Name | What it measures | N |
|---|---|---|---|
| 0 | MEASOVH | Empty kernel: call and TMU read overhead, in cycles total. | 1 |

**Loops and ALU**

| ID | Name | What it measures | N |
|---|---|---|---|
| 1 | EMPTY | `dt` / `bf` loop. | 1M |
| 2 | EMPTYDS | `dt` / `bf/s` with a nop in the delay slot. | 1M |
| 3 | ADDDEP | Dependent `add` chain. | 128K |
| 4 | ADDIND | Independent adds, so dual issue is possible. | 128K |
| 5 | ADD+MOV | add + mov pairs. | 128K |
| 6 | ADD+LD | add + load pairs. | 128K |

**Cached loads**

| ID | Name | What it measures | N |
|---|---|---|---|
| 7 | LDHIT | Loads that hit the operand cache (P1). | 256K |
| 8 | LDSEQ2M | Sequential loads streaming over 2 MB. | 64K |
| 9 | LDSTR32 | Loads at a 32-byte stride, so every load misses. | 16K |

**Stores**

| ID | Name | What it measures | N |
|---|---|---|---|
| 10 | STP1WT | Single stores to P1, which is write-through. | 64K |
| 11 | STP1WT8 | Eight stores per iteration to P1, write-through. | 8K |
| 12 | STP0CB | Single stores to P0, which is copy-back. | 64K |
| 13 | STP0CB8 | Eight stores per iteration to P0, copy-back. | 8K |
| 14 | STCBHIT | Copy-back stores to cached lines. | 64K |

**Uncached P2 access**

| ID | Name | What it measures | N |
|---|---|---|---|
| 15 | LDP2 | Uncached loads from P2. | 16K |
| 16 | STP2 | Uncached stores to P2. | 16K |

**VRAM**

| ID | Name | What it measures | N |
|---|---|---|---|
| 17 | VRAM64 | Stores to VRAM 64-bit 0xA4…, store/add/dt/bf shape. | 64K |
| 18 | VRAM32 | Stores to VRAM 32-bit 0xA5…, store/add/dt/bf shape. | 64K |
| 19 | VR32X8 | Eight 32-bit VRAM stores per iteration. | 8K |
| 20 | VR32LD | Loads from 32-bit VRAM. | 8K |

**Store queues**

| ID | Name | What it measures | N |
|---|---|---|---|
| 21 | SQVRAM | Store-queue burst (8 longs + `pref`) to VRAM. | 8K |
| 22 | SQRAM | Store-queue burst (8 longs + `pref`) to main RAM. | 8K |

**memcpy**

| ID | Name | What it measures | N |
|---|---|---|---|
| 23 | MCPYHIT | memcpy-like load/store pairs, 32 bytes per iteration, cache-resident. | 64K |
| 24 | MCPYBIG | The same, streaming over a large buffer. | 8K |

**Calls**

| ID | Name | What it measures | N |
|---|---|---|---|
| 25 | CALL0 | `jsr` to an empty function, then `rts`. | 256K |
| 26 | CALLSM | `jsr` to a small leaf function. | 256K |
| 27 | CALLNST | Nested calls. | 128K |

**FPU**

| ID | Name | What it measures | N |
|---|---|---|---|
| 28 | FADDDEP | Dependent `fadd` chain. | 128K |
| 29 | FADDIND | Independent `fadd`. | 128K |
| 30 | FMULDEP | Dependent `fmul` chain. | 128K |
| 31 | FMACDEP | Dependent `fmac` chain. | 128K |
| 32 | FMOVLD | `fmov` loads. | 128K |
| 33 | FTRV | `ftrv`. | 128K |
| 34 | FDIV | `fdiv`. | 64K |

**Branches**

| ID | Name | What it measures | N |
|---|---|---|---|
| 35 | BRTAKEN | A chain of taken branches. | 128K |
| 36 | BRALT | A branch alternating between taken and not taken. | 256K |

**Register reads**

| ID | Name | What it measures | N |
|---|---|---|---|
| 37 | TMUREAD | TCNT0 read cost. | 16K |
| 38 | HOLLYRD | Holly register read cost (ISTNRM). | 16K |

Cycles per iteration are computed as ticks × 16 / N: TMU0 runs at Pphi/4,
which is 12.5 MHz, so one tick is 16 CPU cycles. Results also stay in RAM:
`INFO` at 0x8C0BFF00 and `RESULTS` at 0x8C0C0000 (see the top of `probe.s`).

## Running it elsewhere

**Flycast.** Run `flycast.exe build-dcprobe/gdemu/B/disc.gdi`. Flycast's
interpreter charges about 4 cycles per instruction (some ops 8), so its
numbers are not hardware numbers.

**This repository's runtime.** Build the harness from the repo root:

```powershell
$cl = "$env:USERPROFILE\scoop\apps\llvm\current\bin\clang-cl.exe"
$src = (Get-ChildItem runtime\src\*.c | ? Name -ne main.c).FullName
& $cl /nologo /O2 /fp:precise /clang:-fno-strict-aliasing /clang:-ffp-contract=off /clang:-frounding-math `
  /D_CRT_SECURE_NO_WARNINGS /Iruntime\include /Ithird_party\vulkan\include /Fobuild-dcprobe\h\ `
  /Iruntime\src /Febuild-dcprobe\probe_harness.exe $src build\arm7x\arm7x_driver.c runtime\tests\stub_funcs.c `
  tools\dc_timing_probe\harness\probe_harness.c
```

`build\arm7x\arm7x_driver.c` is the translated sound driver written by the main build
(`python -I recomp/arm7_recomp.py --drv none --out <file>` writes an empty one). The probes'
ARM code is not MANATEE.DRV, so it always runs on the interpreter.

Then run it:

```powershell
$env:ILLBLEED_GDI = "none.gdi"
$tests = (Select-String build-dcprobe\probe.sym -Pattern " tests$").Line.Split()[0]
build-dcprobe\probe_harness.exe build-dcprobe\1ST_READ.BIN build-dcprobe\ours.bmp $tests
```

Use `ILLBLEED_CPI=n` to try other cycle models.

## Probe disc 2 (clock, FPU, AICA)

`probe2.s`, built by `build2.py`: title **ILLBLEED RECOMP HW PROBE 2**, serial
**T0000IRQ**, V2.000, openMenu layout, output in `build-dcprobe2/gdemu/P2/`.
It boots like disc B (SR.BL = 1, own VBR, exception screen, stage bars) and
uses no interrupts. The ARM7 stays in reset and MVOL is 0, so it is silent.

```
python -I tools/dc_timing_probe/build2.py                 # the disc
python -I tools/dc_timing_probe/build2.py --out build-dcprobe2/fast -D CLOCK_SECS=10 -D HOLD_FIELDS=2 -D PAGE_FIELDS=2
build-dcprobe2/probe_harness.exe build-dcprobe2/fast/1ST_READ.BIN   # our runtime
python -I tools/dc_timing_probe/flycast_run2.py build-dcprobe2/fast/gdemu/P2/disc.gdi build-dcprobe2/fly_fast
python -I tools/dc_timing_probe/check_rows.py --probe2 rows.txt   # rows typed from photos
```

Every result row ends in a 2-digit checksum over its **non-space**
characters, so rows can be typed with any spacing. Each page is shown for
7 s as soon as its test is done (so a later hang cannot lose it). After the
last test, all eight pages repeat, 8 s each, forever.

| Page | Test | Time |
|---|---|---|
| 1 CLOCK | TMU0 ticks and vblanks across 90 whole AICA RTC seconds: ticks per RTC second, TMU error in ppm, vblank Hz by the RTC and by a nominal 12.5 MHz TMU0. A progress row counts the seconds. | ~92 s |
| 2 FPU1 | FIPR (10 cases) and FMAC (6), RN and RZ. | instant |
| 3 FPU2 | FTRV (8 cases), FSRRA (12 inputs, ULP from the correctly rounded value). | instant |
| 4 FSCA | 12 angles: sin and cos bits, ULP from the correctly rounded value. | instant |
| 5-6 DSP | 43 values from two DSP programs (shifter modes, saturation, NEGB/ZERO/YSEL, FRC, float conversions, ADRS/MASA, interpolation, ring buffer, TEMP delay, MIXS sums and overflow, EXTS, EFREG; pipeline quirks), each next to our model's value, `=` or `X`; then stray writes outside the expected words. | ~0.5 s |
| 7 ENV | Two channels (KRS 15 / KRS 0, OCT -2), monitor read every 80 ms: raw 0x2810 word, EG level, phase (A/1/2/R); key off at sample 13. | ~1.8 s |
| 8 RATE | CA advance over a TMU0 interval at 7 OCT/FNS settings, AICA 44.1 kHz versus TMU0 in ppm; then 10 timing rows (min/median cycles, CPI). | ~10 s |

FPU rows show the result and four letters, one per hypothesis, each
printed only when the result equals that hypothesis' value (`.` otherwise):
**E** exact sum with one rounding, **S** stepwise (each product and sum
rounded; what our runtime does), **P** pairwise sums, **F** rounded products
summed exactly. For FMAC, E is fused and S is multiply then add.

The clock page answers whether the VGA measurement of 60.090 Hz (probe 1) is
the display rate or a TMU0 that runs 0.24% slow: if TMU ticks per RTC second
come out near 12,500,000, the vblank rate is the one to trust.

Flycast only runs with no visible window on a separate desktop
(`CreateDesktop`, `STARTUPINFO.lpDesktop`); settings go in as `-config`
overrides, except the GDB ones, which must stay in Flycast's emu.cfg (an
override of `Debug.GDBPort` stops the GDB server from starting).

## Probe disc 3 (bit-exact FPU, CPU clock)

`probe3.s`, built by `build3.py`: title **ILLBLEED RECOMP HW PROBE 3**, serial
**T0000IRR**, V3.000, openMenu layout, output in `build-dcprobe3/gdemu/P3/`
(`--copy-to DIR` copies the six files, e.g. to a folder for the SD card). It
boots like disc 2 and is silent. An FPU exception trap (EXPEVT 0x120) is
counted and skipped instead of stopping the disc; any other exception shows
the exception screen.

```
python -I tools/dc_timing_probe/build3.py --copy-to <folder>
python -I tools/dc_timing_probe/build3.py --out build-dcprobe3/fast --no-disc -D CLOCK_SECS=3 -D HOLD_FIELDS=2 -D PAGE_FIELDS=2
build-dcprobe3/probe_harness.exe build-dcprobe3/fast/1ST_READ.BIN       # our runtime (build as above)
python -I tools/dc_timing_probe/flycast_run2.py build-dcprobe3/gdemu/P3/disc.gdi build-dcprobe3/fly --sym build-dcprobe3/probe3.sym
```

Each FPU test computes its outputs on the console into a buffer, block by
block. Every block is hashed (FNV-1a over the 32-bit words) and compared with
the hash baked in at build time, and the first words of each test are also
compared one by one against tables on the disc. Expected values come from
`harness/probe3_expect.c`: the bit-exact model (`third_party/sh4_fpu_approx`)
for FSCA / FSRRA / FIPR / FTRV and their FPSCR updates, and our runtime's
semantics (SSE, FTZ/DAZ, FMA3, saturating FTRC) for the plain operations.
Operands come from a xorshift32 generator that the disc runs too, so a wrong
vector can be rebuilt from its index.

| ID | Test | Inputs | Checked word by word |
|---|---|---|---|
| 0, 1 | FSCA_RN / _RZ | all 65,536 angles, sin then cos | all |
| 2, 3 | RRA14_RN / _RZ | FSRRA, all 16.7 M inputs in [1, 4) | block hashes (16,384 inputs) only |
| 4, 5 | RRAALL_RN / _RZ | FSRRA, 16,384 inputs over every exponent: x = 0x00800000 + i * 130000 + ((i * 12347) & 0x7FFF) | all |
| 6, 7 | FIPR_RN / _RZ | 262,144 random vectors, exponents 112-143, DN = 1 | first 4,096 |
| 8, 9 | FIPR0_RN / _RZ | 262,144 vectors, DN = 0: FVm exponents 0-31 (denormals, underflow), FVn 80-111 | first 4,096 |
| 10, 11 | FTRV_RN / _RZ | 65,536 random matrix + vector sets | first 1,024 sets |
| 12 | SPECIAL | 97 cases: FSRRA / FSCA / FIPR / FTRV specials (zeros, denormals, infinities, NaNs, cancellation, overflow, preset cause bits), value + FPSCR after | all |
| 13, 14 | BASIC_RN / _RZ | 8,192 sets of FADD, FSUB, FMUL, FDIV, FSQRT, FMAC, FLOAT, FTRC, DN = 1 | first 2,048 sets |
| 15 | EDGE | 53 edge cases x RN/RZ (106) of the plain operations (DN = 1 underflow and tininess, signed zeros, division by zero, overflow, FLOAT rounding, FTRC saturation and NaN) | all |

Then the clock: CPU cycles (performance counter 1, elapsed-time mode, CPU
clock), TMU0 and vblanks across 20 whole AICA RTC seconds.

Pages (each row ends in the usual 2-digit checksum):

| Page | Contents |
|---|---|
| 1 SUMMARY | One row per test: PASS/FAIL, total hash, wrong words, wrong blocks; then pass/fail counts and FPU traps. Fills in while the tests run. |
| 2-3 DETAILS | Per test: first wrong word index and traps; then `IN` (the input: FSCA angle, FSRRA input, vector or set index, or case word index), `HW` and `EX` (expected), or the first wrong block's hashes. Page 3 ends with the plain operations' wrong counts per operation. |
| 4 SPECIAL | The first 21 wrong words of test 12 (`W` = word index; `results/probe3_special_index.txt` says which case and whether it is a value or the FPSCR). |
| 5 EDGE | The first 21 wrong words of test 15 (`results/probe3_edge_index.txt`). |
| 6 CLOCK | As disc 2's clock page, plus CPU cycles per RTC second (199.49 M expected if the earlier TMU result holds) and CPU cycles per TMU0 tick (16.0000 expected). |

`results/probe3_expected.txt` has the expected page 1 and how to read the
rest.

**Hardware result (2026-12-06, `results/hw3_2026-12-06_vga.txt`):** 14 of 16
PASS. SPECIAL and EDGE fail on three words, all for one rule: with DN = 1 and
RN, a result of exactly (2^24 - 1) * 2^-150 is 2^-126 on the SH-4 (it rounds
at the denormal position before the flush), where the model and SSE FTZ give
0. The runtime on fpu-approx now does the same. The EDGE hash then equals the
console's (461F00C2). The disc's baked expectations are unchanged (V3.000 as
it was run). Clock: 199,494,333 CPU cycles per RTC second and 15.9999 per
TMU0 tick.

## Probe disc 4 (DSP redo, SH-4 / ARM7 / bus timing, DMA)

`probe4.s`, built by `build4.py`: title **ILLBLEED RECOMP HW PROBE 4**, serial
**T0000IR4**, V4.000, openMenu layout, output in `build-dcprobe4/gdemu/P4/`.
It boots like disc 3 (own VBR: FPU traps counted and skipped, `trapa #0x30`
counted and returned from, the TMU1 interrupt counted; anything else shows
the exception screen) and is silent (MVOL 0, all channels on zero samples).

```
python -I tools/dc_timing_probe/build4.py --copy-to <folder>
python -I tools/dc_timing_probe/build4.py --out build-dcprobe4/fast --no-disc -D CLOCK_SECS=2 -D HOLD_FIELDS=2 -D SAFE_FIELDS=2 -D PAGE_FIELDS=2
build-dcprobe4/probe_harness.exe build-dcprobe4/fast/1ST_READ.BIN       # our runtime (harness built as above)
python -I tools/dc_timing_probe/build4.py --out build-dcprobe4/flyfast -D NO_TRAPA=1 -D CLOCK_SECS=2 -D HOLD_FIELDS=2 -D SAFE_FIELDS=2 -D PAGE_FIELDS=2
python -I tools/dc_timing_probe/flycast_run2.py build-dcprobe4/flyfast/gdemu/P4/disc.gdi build-dcprobe4/fly --sym build-dcprobe4/flyfast/probe4.sym
```

`NO_TRAPA=1` replaces the TRAPA kernel by nops (Flycast's GDB server takes
`trapa`). `RISKY=0` leaves out the last stage (page 13).

Order: clock, DSP, the six SH-4 kernel pages, the two ARM7 pages (each page
shown for 6 s as soon as it is done), then one pass over pages 1-12 (5 s
each) so all of them can be photographed before the risky stage, then page
13, then all 13 pages forever (8 s each). About 2.5 minutes to the loop.

| Page | Contents |
|---|---|
| 1 CLOCK | Disc 3's clock page over 5 RTC seconds, plus whether the performance counter runs (`PMC RUNS`). |
| 2-4 DSP | Disc 2's two DSP programs again, loaded the safe way: MADRS[0] points at a scratch word (no step accesses memory through an unset MADRS), each MPRO step written word 3, 1, 0, 2, the results read while the program still runs, and the program stopped by clearing word 2 of every step first. 54 rows: disc 2's 43 values, MEMS 3 / 8-12 (P1) and 13-17 (P2) read directly from 0x4400 + 8n (24 bits), then stray writes. HW, OURS (our model), `=`/`X`. |
| 5 MEM RD | Loads: O-cache hit / miss (line fill) / sequential / with `pref`, P2 main RAM, VRAM 32/64-bit (and 64-bit FMOV), PVR, system bus, G2 FIFO status, AICA register, sound RAM 32/16-bit, TMU, PMC, operand cache as RAM. |
| 6 MEM WR | Stores: cache hit write-through / copy-back, streaming write-through, copy-back miss with dirty victim, P2 main RAM, the write buffer (one P2 store among 7 adds vs the adds alone), VRAM 32/64, store queues to VRAM 32/64 and RAM, PVR and system bus registers, AICA register and sound RAM with the G2 FIFO wait, OC RAM. |
| 7 CACHE | Straight-line code 2 KB vs 16 KB (I-cache line fills), memcpy plain vs `pref`+`movca.l`, `ocbwb`, `ocbi`, `tas.b`, uncached load-use. |
| 8 CPU | Dual issue (nop, add/add, add/mov, add/load), dependent chains, load-use, shifts, `mul.l` / `dmuls.l` / `mac.w`, branches taken / not taken / delayed, `bsr`/`jsr`+`rts`, `braf`, `stc`/`ldc sr`. |
| 9 FPU | FADD / FMUL / FMAC dependent and independent, FDIV / FSQRT (and FDIV overlapping integer work), FIPR, FTRV, FSCA, FSRRA, FMOV, FLOAT/FTRC, FCMP + BT. |
| 10 FPU2 | Double FADD / FMUL / FDIV / FSQRT, FCNVSD/FCNVDS, 64-bit FMOV (register, load, store), FSCHG, FRCHG, LDS FPSCR, `trapa` round trip (16-instruction handler), an add loop with and without TMU1 interrupting every 10 us; row 21: interrupts, cycles per interrupt (entry + a 14-instruction handler including RTE), trapa count. |
| 11 ARM1 | ARM7 kernels in sound RAM (loop, ALU, LDR, STR, LDM/STM 8 registers, MUL, AICA register read / write, BL + MOV PC): samples taken (channel 0's CA), ARM cycles per iteration at 512 per sample, instructions, cycles per instruction, SH-4 ms. Then the CPSR, R13, R14 the ARM7 came out of reset with, and boots counted / tests run. |
| 12 ARM2 | The 18-instruction ALU loop while the SH-4 reads sound RAM, writes it (FIFO-waited), reads an AICA register, or 63 more channels play; and with a timer A FIQ every 64 samples or the sample FIQ every sample (FIQs counted). |
| 13 DMA | AICA register / sound RAM writes with no FIFO wait (and one write among 64 adds); then G2 DMA 64 KB to and from sound RAM (a second try after writing G2APRO if the first times out), CH2 DMA 256 KB to texture memory, and a 256 KB TA list (offscreen strips) by store queues, CH2 DMA and plain stores, each timed to the opaque end-of-list interrupt: cycles, cycles per byte, MB/s, `Y`/`N` (data checked) or `T` (timeout, 50 ms), attempts. A row stays `RUNNING ...` if the disc hangs there. |

Kernel rows: name, CPU cycles per loop iteration (minimum of 5 runs), U
operations per iteration, minimum and median cycles per operation. Every
iteration includes the `dt`/`bf` (EMPTYLP). Cycles come from performance
counter 1 (CPU clock); where it does not run (Flycast) from TMU0 x 16, and
the green row 23 says which (`PMC 1` and 15.96 PMC cycles per TMU tick on the
hardware). `gen/kernels.txt` lists every kernel with N, U and what it
measures; `results/probe4_expected.txt` has both emulators' pages.

**Hardware result (2026-12-07, `results/hw4_2026-12-07_vga.txt`, analysis in
`results/probe4_analysis.md`):** all 205 rows pass their checksums. Page 13 completed;
nothing hung.
- Clock: as disc 3 (199,494,092 CPU cycles per RTC second).
- DSP: with the fixed loader, all of P1 (39 rows plus EFREG0, MIXS2/3 and MEMS3/8/9/10)
  equals our model, and there are no stray writes. P2's memory-read rows show one read
  latch that IWT converts with the NOFL of the step two before it.
- SH-4: dt/bf costs 3 cycles and integer pairs dual-issue. Dependent FADD/FMUL is 3, FDIV
  10-12, FTRV 4/7. AICA reads cost 253, posted G2 writes ~104 each, VRAM loads 93, PVR
  register reads 76, store-queue bursts to VRAM ~64 extra.
- ARM7: every memory access (instruction fetch included) costs ~8.13 of the 512 cycles
  per sample and an internal cycle ~3.9. That makes the ARM 4.6-8.1x slower than our
  model. SH-4 sound-RAM traffic slows it by up to 20%.
- The FIQ tests timed out (as in Flycast). G2 DMA runs at 26.5 cycles per byte to the
  AICA and 39.7 from it (not 4), CH2 DMA at 0.372, and TA input by store queues at 52.6
  cycles per 32-byte unit. TA by CH2 DMA and by plain stores timed out.

## Probe disc 5 (sound RAM clear, Maple timing, filter tones; QR output)

`probe5.s`, built by `build5.py`: title **ILLBLEED RECOMP HW PROBE 5**, serial
**T0000IR5**, V5.000, openMenu layout, output in `build-dcprobe5/gdemu/P5/`.
It boots like disc 4 (own VBR, exception screen, stage bars), with no
interrupts, and is silent unless the optional tone page is started with X.
`probe5_gen.py` writes `gen/`: the QR tables (`qrgen.py`), the AICA lists,
the tone sequence (`gen/tones.txt`) and the ARM7 program.

```
python -I tools/dc_timing_probe/build5.py --ip-template <your IP.BIN> --copy-to <folder>
python -I tools/dc_timing_probe/build5.py --out build-dcprobe5/fast --no-disc -D AUTO=1 -D HOLD_FIELDS=2
$env:PROBE_DUMP_DIR = "build-dcprobe5/run"      # a BMP per screen + payload_pN.txt
build-dcprobe5/probe_harness.exe build-dcprobe5/fast/1ST_READ.BIN build-dcprobe5/run/final.bmp
<venv>\Scripts\python tools/dc_timing_probe/qr_decode5.py build-dcprobe5/run --payload-dir build-dcprobe5/run
```

`AUTO=1` shows every screen (QR and text view of each page) once for
`AUTO_HOLD` fields and then sets INFO+60, where the harness stops;
`AUTO_FILTER=1` also plays the tone sequence (with `ILLBLEED_AUDIO_WAV` set,
the runtime records it). A normal build stops in the harness with
`PROBE_STOP_AT_DONE=1`. The harness now also needs libchdr: compile
`third_party/libchdr`'s sources (the list and defines are in
`third_party/libchdr/libchdr.cmake`) and link them, plus `winhttp`, `bcrypt`,
`ole32`, `winmm`, `dbghelp`, `advapi32`, `shell32`, `user32`, `gdi32`,
`imm32`, `dwmapi`.

| Page | Contents |
|---|---|
| 1 SETUP | Cable, CCR, PMC; TMU0 ticks and CPU cycles over 120 vblanks; DEVINFO (one DMA) to A, A1, A2, B, C, D: response code, function word, product name. |
| 2 SOUND RAM CLEAR | Clearing sound RAM, timed: the Katana SDK's `sdSndMemClear` shape (syG2Write's C loop, G2 and AICA FIFO waits every 8th 32-bit store, ARM7 held), tight 32-bit loops with a FIFO wait every 8 or every store, 16-bit stores, G2 DMA in 64 KB chunks; the last 2 MB - 64 KB with the ARM7 held, spinning, or running a counted load/store loop; and (after the Maple pages, the riskiest) 32-bit stores with no FIFO wait. ms, cycles per 32-bit word, Y/N/T (64 markers read back zero / not / DMA timeout), ARM7 loops per ms. |
| 3 MAPLE 1 | 32 DMAs per test, each started right after vblank-in with the game's register values: min / median / max microseconds from MDST = 1 to ISTNRM bit 12, median scanline at start and end, response code. Tests: the game's frame (GETCOND A + DEVINFO B, C, D), GETCOND A, DEVINFO to each port and to A1 / A2, and only if A1 is a memory card GETMINFO and BREAD of block 255 (both read only). |
| 4 MAPLE 2 | Median time until SB_MDST reads 0, timeouts, frames, response codes of up to 4 frames; the GETCOND and GETMINFO answer words. |
| 5 SUMMARY | PCK of pages 1-4 and their TOTAL. |
| 6 FILTER | Optional: X plays ~40 s of tones on channel 0 (sync beeps, sine, noise unfiltered, noise through the game's filter values FLV 1902 Q4 / Q0, an FLV sweep, a Q sweep, a saw and noise with the game's whole envelope, the saw unfiltered as reference, sync beeps). |

Nothing is ever written to a memory card (no BWRITE / GETLASTERR), and the
Jump Pack gets only DEVINFO.

**Hardware run (2026-12-10):** `results/hw5_2026-12-10_vga.txt`, analysis in
`results/probe5_analysis.md`. To compare our runtime under the hardware cost
models, run the harness with `ILLBLEED_ARM_COST=hw` and `ILLBLEED_G2_COST=hw`
(page 2 then matches the console within 3.5% per row; `probe5_expected.txt`
is the default models). Page 1's CYC/VBL and HZ rows are not a clock
measurement: the alignment wait can return on a stale vblank bit.

**Output: a QR code per page.** The viewer starts on page 1's QR code (QR
version 20-M, 97 x 97 modules at 4 pixels, byte mode, mask 0; up to 666
bytes). A = next page, B = previous, Y = text view of the same page (the
fallback: rows with the 2-digit checksum as on discs 2-4), X on page 6 =
play the tones. With no controller in port A the screens cycle, 8 s each.
The QR text is the page's rows with runs of spaces collapsed, a row's
checksum written as ` #XY`, and a last line `PCK xxxxxxxx` = FNV-1a 32 of
everything before it. The encoder (`dclib/qr.s`) runs on the console from
tables that `qrgen.py` precomputes (codeword placement, mask, Reed-Solomon
log tables); `qrgen.py` also holds a reference encoder in Python.

**Reading the results.** Scan each QR with a phone camera app and paste the
texts into a file, or photograph each QR screen (straight on, the whole code
in the frame) and run, in a venv with `zxing-cpp` and `pillow`:

```
python -m venv qrvenv; qrvenv\Scripts\pip install zxing-cpp pillow
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode5.py <photos> --expected tools/dc_timing_probe/results/probe5_expected.txt --out hw5.txt
```

It checks the PCK of every code, every row checksum, page 5's TOTAL and the
other pages' PCKs against page 5, and prints each page beside our runtime's.

**Audio capture of page 6 (Elgato).** Use the console's own audio (the
composite / VGA box's RCA audio into the capture device; no game audio
processing, no "audio enhancements"). Record 48 kHz stereo WAV/PCM, not a
lossy stream if the capture software offers it; set the TV/monitor volume
low (the noise steps are loud). Start the recording, press X on page 6, wait
for the second three beeps and the status row to read `PLAYED 1 TIMES`, stop
the recording. The three beeps at each end (1 kHz, 150 ms on / off) align
the capture with `gen/tones.txt` and with the runtime's rendering
(`AUTO_FILTER=1` + `ILLBLEED_AUDIO_WAV`). Compare RMS and spectra per step.

## Probe disc 6 (PowerVR exactness and timing, ARM7 FIQ, CH2 DMA; QR video output)

`probe6.s`, built by `build6.py`: title **D2 RC HW PROBE 6**, serial
**T0000IR6**, V6.000, openMenu layout, output in `build-dcprobe6/gdemu/P6/`.

### Owner how-to

1. Copy the folder `build-dcprobe6/gdemu/P6/` (`disc.gdi` and its tracks) to the
   SD card as a new game, the same way as discs 2-5. It appears in openMenu as
   "D2 RC HW PROBE 6". A VGA cable is preferred; composite works.
2. Boot it. No controller input is needed. It never writes a memory card or
   flash, and it uses no rumble.
3. For a few seconds a progress bar fills (green on a grey frame); the screen
   colour changes as the stages pass.
4. Then the QR pages loop forever: one code in the middle, "PAGE n/N" on the
   left. Each page stays up for 1 second (60 Hz; 1.2 s at 50 Hz).
5. Start filming once the first QR code appears:
   - film at 30 fps or more, 1080p if possible;
   - hold the phone steady, straight on, with the whole code in frame and no
     glare;
   - keep filming through at least **two full loops**, about N x 2 seconds
     (N is shown on screen; expect about 10-25 pages, so about a minute).
6. If a red screen appears instead (an exception), film it too: it alternates
   the register text with a QR code of the same data.
7. Send the video. To decode it:

```
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py <video.mp4> --out hw6.bin `
    --ours build-dcprobe6/run_baked/raw.bin --flycast build-dcprobe6/fly_full/raw.bin [--full]
```

The decoder:
- extracts frames with ffmpeg (or OpenCV);
- decodes them with zxing-cpp and Pillow;
- drops damaged or torn frames by their checksums and keeps one copy of each page;
- lists any missing pages;
- decompresses the pages and checks the whole payload's checksum;
- prints one row per case: hash blocks equal to ours / to Flycast, plus the
  timings and register values (`--full` shows every word).

### What it runs

155 cases, all generated by `probe6_gen.py`. All geometry and textures are
synthetic; no game data is used.

| Area | Cases | What |
|---|---|---|
| boot | 1 | 37 PVR registers, fog table and palette entries, read before anything writes the PVR (PT_ALPHA_REF first: D2 never writes it). |
| fog | 16 | First render; identity, linear, exp, step and hi/lo tables; density sweeps; vertex fog; table mode 2; colour clamp with and without fog; translucent. |
| modvol | 11 | Cheap shadow (in, out, deep); two-volume polygons (inside, outside, overlap; textured, intensity, translucent, punch-through). |
| sprite | 4 | Flat, bilinear / point at sub-pixel positions, translucent. |
| texture | 19 | VQ 8 / 64 / 256 / 1024 / 64x32, small VQ, twiddled, rectangular, stride, UV repeat / flip / clamp, mipmaps (bilinear, trilinear), supersampling. |
| shading | 13 | Shading instructions 0-3, ignore texture alpha, use alpha, offset, intensity 1/2, float colours, blend modes, secondary accumulation buffer. |
| palette | 7 | PAL4 / PAL8 in all 4 palette RAM formats, bank selection. |
| yuv | 5 | YUV converter 4:2:0 / 4:2:2 / tex-mode bit (its output hashed too), then sampled; YUV422 textures. |
| fbformat | 18 | Pack modes 0-6, dither on 0-3, alpha threshold, K value; render to texture in 3 formats, then sampled. |
| sort | 19 | PT at the boot reference and at 00 / 80 / FF / 41; autosort vs presort (ISP_FEED_CFG and region-array bit); 8 depth modes; Z-write disable; cull modes; background gradient; background with every list pointer empty; ISP_BACKGND_T tag-address layout; user clip; HALF_OFFSET 0. |
| timing | 13 | 640x480 scenes from background only to 9,600 triangles, translucent, presort, VQ 1024, 8 modifier volumes; each rendered twice. |
| ch2dma | 4 | One list by CH2 DMA (disc 4's order; LMMODE + CHCR last; from P2) or by plain 32-bit stores; all registers read afterwards. |
| arm7 | 25 | ALU and load/store loops while the SH-4 is idle, writes or reads sound RAM (gaps 0-4,096) or runs G2 DMA; FIQ with disc 4's handler and with DOLPHIN.DRV's acknowledge order (levels, M written 1 or 4 times, under SH-4 writes, sample interrupt). |

Each render case is drawn by the PowerVR from a TA list sent through the store
queues. The target (64x64 ARGB8888 unless said otherwise) is hashed in 4x4
blocks with FNV-1a 32 and compared with our runtime's hashes, which are baked
in at build time. The first wrong block of each hash is put in the payload,
up to 12 KB in all. Timings are PMC cycles:
- store-queue push;
- the end-of-list interrupt bits;
- STARTRENDER to ISTNRM bits 0, 1 and 2.

Every wait has a TMU timeout (50 or 100 ms).

### Building and checking

```
python -I tools/dc_timing_probe/build6.py --out build-dcprobe6/base --no-disc -D AUTO=1 -D AUTO_HOLD=2
$env:PROBE_DUMP_DIR = "build-dcprobe6/run_base"; build-dcprobe6/probe_harness.exe build-dcprobe6/base/1ST_READ.BIN build-dcprobe6/run_base/final.bmp
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py --raw build-dcprobe6/run_base/raw.bin --emit-expect build-dcprobe6/expect_ours.json
python -I tools/dc_timing_probe/build6.py --ip-template <your IP.BIN or .gdi>          # the disc, hashes baked
python -I tools/dc_timing_probe/flycast_run6.py build-dcprobe6/gdemu/P6/disc.gdi build-dcprobe6/fly_full --sym build-dcprobe6/probe6.sym
```

- **Harness.** The harness build is as for disc 5. It now loads up to 4 MB;
  for disc 6 it writes `raw.bin` and `lz.bin`, and one BMP plus
  `payload_pN.txt` per QR page.
- **Debug dumps.** `-D DEBUG_DUMP=1 -D DUMP_BUDGET=0x3E0000` (with optional
  `-D FIRST_CASE=` / `LAST_CASE=`) dumps every block instead and skips the QR
  pages. `qr_decode6.py --raw ... --images DIR` then writes every target as a
  PNG.
- **Synthetic-video test.** `qr_decode6.py --synth-video OUT.mp4 DUMP_DIR`
  turns the page dumps into a phone-like video: scaled, rotated, blurred,
  noisy, x264. Decoding it must give back `raw.bin` byte for byte.
- **Flycast** runs with its HLE BIOS, so its boot-register case is not a real
  boot. It is a black-box second opinion only, with known deviations:
  - no VRAM write for its first render, or when the region array has no list;
  - modifier volumes;
  - no dither.

## Probe disc 7 (render sanity, then disc 6's render cases fixed; QR video output)

On the console every disc 6 render timed out, while the TA lists ended normally.
Disc 7 finds out why, then asks disc 6's render questions again.

`probe7.s`, built by `build7.py`: title **D2 RC HW PROBE 7**, serial
**T0000IR7**, V7.000, openMenu layout, output in `build-dcprobe7/gdemu/P7/`.

### Owner how-to

Exactly as disc 6: copy `build-dcprobe7/gdemu/P7/` to the SD card as a new game
("D2 RC HW PROBE 7"), boot it with no input, and film at least two full loops
of the QR pages (about 10 pages: 20-30 seconds of filming). A red screen means
an exception: film that too. Decode with:

```
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py <video.mp4> --out hw7.bin `
    --ours build-dcprobe7/run_final/raw.bin --flycast build-dcprobe7/fly_final/raw.bin [--full]
```

The sanity rows come first: each shows the render-done timings (or TIMEOUT), ISTERR,
ISTNRM after the clear / just after STARTRENDER / at the end, and the render and TA
registers read back.

### What it runs

136 cases: the boot snapshot, 10 sanity cases, and disc 6's 125 render cases
(ARM7 and CH2 dropped).

| Sanity case | What it changes |
|---|---|
| SAN_DISC6 | Disc 6's setup and STARTRENDER = 1, as the first render after boot, no core reset: should reproduce the timeout. |
| SAN_DISC6_GOFF | The same with STARTRENDER = 0xFFFFFFFF (what Kamui and KOS write). |
| SAN_DISC6_CORE | SOFTRESET 2, 0 (core) before the render, STARTRENDER = 1. |
| SAN_DISC6_AGAIN | Disc 6's setup again: does a render work once one has? |
| SAN_FIXED | The render cases' setup: SOFTRESET 3, 0 per case; KOS's dummy first region; OPB grows up (TA_ALLOC_CTRL bit 20 clear); STARTRENDER 0xFFFFFFFF. |
| SAN_FIXED_START1 / _NOFIRST / _TARESET / _DOWN | SAN_FIXED less one fix: STARTRENDER 1; no dummy region; TA-only reset; OPB grows down. |
| SAN_FIXED_REPEAT | SAN_FIXED again, after the variants. |

The disc 6 group does not reset the core after a timeout, so the next case meets
the same state. From SAN_FIXED on, and in every render case, a timeout is followed
by a core reset, so one hang cannot spread.

### Building and checking

```
python -I tools/dc_timing_probe/build7.py --out build-dcprobe7/base --no-disc -D AUTO=1
$env:PROBE_DUMP_DIR = "build-dcprobe7/run_base"; build-dcprobe6/probe_harness.exe build-dcprobe7/base/1ST_READ.BIN build-dcprobe7/run_base/final.bmp
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py --raw build-dcprobe7/run_base/raw.bin --emit-expect build-dcprobe7/expect_ours.json
python -I tools/dc_timing_probe/build7.py --ip-template <your IP.BIN or .gdi>          # the disc, hashes baked
python -I tools/dc_timing_probe/flycast_run6.py build-dcprobe7/gdemu/P7/disc.gdi build-dcprobe7/fly_final --flycast <flycast.exe> --sym build-dcprobe7/probe7.sym
```

- **Checks so far:**
  - in our harness the 125 render cases hash exactly as they did on disc 6, and the
    baked disc reports 0 wrong hashes on 10 pages;
  - a synthetic phone video decodes to the identical payload;
  - Flycast runs it in 11 s and finishes every render, with the same known deviations
    as for disc 6 (it skips the first render).
- `qr_decode6.py` reads both discs (the "D6" or "D7" pages pick the generator).
  `probe7_gen.py` loads its own copy of `probe6_gen.py`, so disc 6's build and
  decoding stay as they were.
## Probe disc 8 (targeted PowerVR rules, raw pixels; QR video output)

On disc 7 the renders worked on the console (TA_ALLOC_CTRL bit 20 clear), but most
images differed from both emulators, and hashes can't say why. Disc 8 renders stimuli
whose pixels each decode one rule, and ships every target's pixels whole.

`probe8.s`, built by `build8.py`: title **D2 RC HW PROBE 8**, serial
**T0000IR8**, V8.000, openMenu layout, output in `build-dcprobe8/gdemu/P8/`.

### Owner how-to

1. Copy `build-dcprobe8/gdemu/P8/` to the SD card as a new game ("D2 RC HW PROBE 8")
   and boot it. No input is needed; the tests take about 5 seconds.
2. The QR pages then loop: **129 pages, 0.5 s each (0.6 s at 50 Hz), so one loop
   takes about 65 s** (78 s at 50 Hz).
3. Film from the first QR code for **about 80 seconds (95 s at 50 Hz): one full loop
   plus 15 s**. Hold the phone as for disc 7; 30 fps or more.
4. Decode. Any pages that are missing are listed: film again for one more loop if
   so.

```
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py <video.mov> --out hw8.bin `
    --ours build-dcprobe8/run_final/raw.bin --flycast build-dcprobe8/fly_final/raw.bin
python -I tools/dc_timing_probe/probe8_read.py hw8.bin [--case NAME] [--vs build-dcprobe8/run_final/raw.bin]
```

`qr_decode6.py` reads videos at 15 frames per second (`--fps`), which gives about 7
reads of each page in one loop. `probe8_read.py` prints the decoded values; `--vs`
shows only the rows that differ from ours.

### What it runs

23 cases (the first, WARMUP, is an unhashed render: Flycast skips the first render after boot). Every render polls until all three render-done bits (ISP, TSP, video) are
set. Every target is dumped whole: about 200 KB of pixels, about 98 KB after LZSS.

| Case | What the pixels say |
|---|---|
| ADDR_1TO1_HO7 / _HO0 | Texel (u, v) sampled per pixel (texels hold u << 6 \| v): twiddled, rectangular, stride and VQ at 1:1, HALF_OFFSET 7 and 0. |
| ADDR_SUB_HO7 / _HO0 | The same at sub-pixel offsets 0, 1/4, 1/2 and 3/4, at 1:1 and 4x magnified. |
| ADDR_MIN | Point minification by 2x and 1.5x. |
| BILINEAR | Bilinear weights: a 2 x 2 colour pattern magnified 16x, in 565, 4444, 1555 and PAL8 ARGB8888. |
| EXPAND | Every 565 / 4444 / 1555 channel value at 1:1: bit replication or shift. |
| SHADE_MODULATE / _DECAL_ALPHA / _MOD_ALPHA / _MOD_OFFSET | 16 texel values x 16 flat colours (plus offset colours) in 4 x 4 cells: the shading arithmetic. |
| BLEND | 16 source / destination instruction pairs, one row each, for all 256 alphas. |
| FOG_FF07 / _8000 / _C0FD / _810A | 64 depths (z = 2^((x - 32) / 2)) against an identity fog table. |
| GOURAUD | A 64 x 32 quad and a large clipped triangle: colour interpolation and rounding. |
| OPB_UP / OPB_DOWN | No render. The OL area (8 KB around TA_OL_BASE, pre-filled with 0xA5) and the first 1 KB of parameters after a small list, with TA_ALLOC_CTRL bit 20 clear and set, plus TA_NEXT_OPB and TA_ITP_CURRENT. |
| DITHER_565 / _4444 | An 8-bit grey ramp written with dither. |

### Building and checking

```
python -I tools/dc_timing_probe/build8.py --out build-dcprobe8/base --no-disc -D AUTO=1
$env:PROBE_DUMP_DIR = "build-dcprobe8/run_base"; build-dcprobe6/probe_harness.exe build-dcprobe8/base/1ST_READ.BIN build-dcprobe8/run_base/final.bmp
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py --raw build-dcprobe8/run_base/raw.bin --emit-expect build-dcprobe8/expect_ours.json
python -I tools/dc_timing_probe/build8.py --ip-template <your IP.BIN or .gdi>
python -I tools/dc_timing_probe/flycast_run6.py build-dcprobe8/gdemu/P8/disc.gdi build-dcprobe8/fly_final --flycast <flycast.exe> --sym build-dcprobe8/probe8.sym
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py --synth-video build-dcprobe8/synth.mp4 build-dcprobe8/run_final --page-s 0.5
```

- `probe8.s` is `probe7.s` with four changes:
  - the render poll waits for all three render-done bits;
  - FULL_DUMP dumps every block of every hash;
  - the QR matrices are moved, so there is room for 190 pages;
  - pages last 0.5 s.
- `probe8_gen.py` loads private copies of `probe7_gen.py` and `probe6_gen.py`.
### Hardware result (2026-12-13)

The owner's 70 s video decoded fully: 115/115 pages, 0 rejected. The rules are in the
findings skill (hardware-probes.md, "Probe disc 8 on hardware"); `probe8_fit.py RAW`
checks a payload against them. The cases with targets under 32 rows (EXPAND, BLEND,
FOG_*, DITHER_*) had no tiles in the generator's set-up (`h // 32` = 0). Both emulators
rendered them anyway, but on the console they lost polygons or hung (both DITHER cases),
so only their drawn pixels count. A disc 9 must keep targets to whole tiles.
## Probe disc 9 (blend, dither, fog blend, bilinear scales, HALF_OFFSET bits, bit-20 scan, timing)

Disc 9 covers what disc 8 left open:

- the cases that disc 8's tile-count bug spoiled, now at whole tiles;
- the questions disc 8's results raised;
- one timing case for D2's animation pacing.

`probe9.s` is built by `build9.py`: title **D2 RC HW PROBE 9**, serial **T0000IR9**,
V9.000, openMenu layout, output in `build-dcprobe9/gdemu/P9/`.

`probe9_gen.py` rounds tile counts up. Its `check_case()` checks every render at build
time and stops the build on any mismatch:

- tile clip;
- region array: written in the same case, every target tile once, the last-tile bit on
  the last entry only, list pointers where the TA puts the heads;
- TA_NEXT_OPB_INIT past the heads.

Run against disc 8's cases, it rejects exactly the eight that failed on the console.

### Owner how-to

1. Copy `build-dcprobe9/gdemu/P9/` to the SD card as a new game ("D2 RC HW PROBE 9")
   and boot it. No input is needed; the tests take about 10 seconds.
   - The timing case waits for the clock to tick.
   - The last two cases fill most of video RAM.
2. The QR pages then loop: **153 pages at 0.5 s each, so one loop is about 77 s** (92 s at
   50 Hz). The console's own payload may compress to fewer pages; disc 8's came to 115
   against our 129.
3. Film from the first QR code for **about 85 seconds** (100 s at 50 Hz): one loop plus a
   few seconds. Each page is read about 7 times per loop, so a short overlap is enough.
4. Decode as for disc 8:

```
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py <video.mov> --out hw9.bin `
    --ours build-dcprobe9/run_final/raw.bin --flycast build-dcprobe9/fly_final/raw.bin
python -I tools/dc_timing_probe/probe8_read.py hw9.bin --case BLEND
```

### What it runs

| Case | What it measures |
|---|---|
| TIMING | CPU cycles and TMU0 ticks over 120 vblanks. Then the vblanks, cycles and TMU0 ticks in one RTC second: the console's video rate against its own clock, for the "cutscene looks quick" question. Ours: 60 vblanks per RTC second, 60.4 Hz by TMU0. Flycast: 60.12 Hz. |
| HO_0 / HO_1 / HO_2 / HO_4 | HALF_OFFSET 0 and each bit alone. Top half: disc 8's ADDR_SUB bands (point sampling at sub-pixel offsets, 1:1 and 4x). Bottom half: a 16x bilinear patch. |
| BILIN32 / BILIN4 | Bilinear at 32x (separates "centre, 1/16 weights" from "corner, exact weights") and at 4x over random texels. |
| EXP1555 | 1555 R, G and B ramps (alpha 1) and a grey ramp with alpha 0. |
| BLEND | All 8 x 8 source and destination instructions, one row each, for all 256 alphas (destination alpha 255 - x), 256 x 64. |
| DITHER_565 / _4444 | All 256 grey values (alpha the same), 4 bands of 64, dither on. |
| FOG_BLEND | 64 fog values (table entry i = 4i + 3 in both bytes) over 32 texel colours, fog colour 0xC08040: the fog blend formula. |
| FOG_INTERP | 64 fractions within table entry 56 (bytes 0x40, 0xC0) and entry 57 (0xC0, 0x40): the interpolation between an entry's bytes. |
| OPB_UP / OPB_DOWN | TA_ALLOC_CTRL bit 20 clear and set, no render. VRAM 0x140000-0x4FFFFF and 0x600000-0x7FFFFF are filled with 0xA5, a small list is sent, then both ranges are scanned. Each scan gives the count of changed words and the first 64 (address, value) pairs: where the bit-20 list heads go. |

### Building and checking

As for disc 8, with `build9.py` and `build-dcprobe9`. The check results:

- the baked disc passes in our harness (0 wrong hashes, 153 pages);
- the synthetic video at `--page-s 0.5` decodes byte-identical;
- check_gdi passes;
- Flycast finishes all 17 cases in 82 s.

The TIMING case needs the RTC: in an emulator without one it reports "RTC did not tick"
after 1.5 s.

### Hardware result (2026-12-13)

The owner's 100 s video decoded fully: 177/177 pages, 0 rejected. Every render completed.
The rules are in the findings skill (hardware-probes.md, "Probe disc 9 on hardware").
`probe9_fit.py RAW` checks a payload against them; on the console's payload every count
is 0, except 28 and 49 exact-boundary point samples in HO_1 and HO_2.

The 120-vblank half of TIMING is short by a fraction of a field: `wait_vbl` returns at
once on a vblank-in that is already latched. Use the RTC half, or clear ISTNRM bit 3
first in a later disc.

## Probe disc 10 (ARM7 / AICA timing, FIQ behaviour, TA parameter sizes, small-scene render times)

Disc 10 measures what disc 6 left open on the sound side (ours runs ARM7 code about 8x fast),
plus the PowerVR items no disc had measured: TA parameter sizes per polygon kind and the
render-done times of small translucent and textured scenes.

`probe10.s` is built by `build10.py`: title **D2 RC HW PROBE 10**, serial **T0000IR10**,
V10.00, openMenu layout, output in `build-dcprobe10/gdemu/P10/`. Pages are "DA", the
payload "DARS", version 0x0A00. `probe10_gen.py` builds the cases (and the 48 ARM7 programs)
from probe9_gen.py's helpers; every render passes `check_case()` at build time.

The time base is the console's own sample clock. Channel 0 plays silent PCM (zeros) at
OCT 0 / FNS 0, so its play position CA, read through the monitor register (0x2814,
MSLC = 0), counts 44.1 kHz samples; one sample is 512 ARM7 clocks (22.5792 MHz). The SH-4
side uses its cycle counter, as disc 9 (199,494,333 Hz by the RTC).

### Owner how-to

1. Copy `build-dcprobe10/gdemu/P10/` to the SD card as a new game ("D2 RC HW PROBE 10")
   and boot it. No input is needed; the tests take about 10 seconds (about 3.5 s in ours;
   up to about 20 s if the ARM7 is much slower than the model, every ARM7 case has a
   0.4 s limit).
2. The QR pages then loop: **5 pages at 0.5 s each, so one loop is about 2.5 s** (3 s at
   50 Hz). The console's payload may come to 5 or 6 pages.
3. Film from the first QR code for **about 20 seconds**: several loops.
4. Decode:

```
qrvenv\Scripts\python tools/dc_timing_probe/qr_decode6.py <video.mov> --out hw10.bin `
    --ours build-dcprobe10/run_final/raw.bin --flycast build-dcprobe10/fly_final/raw.bin
python -I tools/dc_timing_probe/probe10_fit.py hw10.bin --vs build-dcprobe10/run_final/raw.bin
```

### What it runs

| Case | What it measures |
|---|---|
| BOOT | PT_ALPHA_REF, FPU_PARAM_CFG, TA_ALLOC_CTRL, HALF_OFFSET and the AICA common registers (0x2800, ARM reset, TIMA, SCIEB, SCIPD, MCIEB, MCIPD) as the BIOS leaves them. |
| AICA_SETUP | Sound RAM 0x30000 cleared, channel 0 keyed on (PCM16, loop 0-0xFFFF, OCT 0), MSLC = 0. |
| CA_SPARSE / CA_DENSE | 64 reads of CA 2 ms apart, then 128 back to back: the sample clock in SH-4 cycles, and how CA steps (one by one, or in blocks). |
| TIMERS_P012 / P345 / P670 | Timers A, B and C together at count 0 with prescales 0-7 (A/B/C = 0/1/2, 3/4/5, 6/7/0), polled through MCIPD for 160 / 460 / 820 ms: overflows, the first and last overflow time, the count just after the first overflow, SCIPD / MCIPD. Gives each prescale's tick rate. |
| TPHASE_P0 / P3 / P7 | Timer A written with 0xFF at 12 phases 0.11 ms apart: cycles to its overflow bit. Constant: the prescaler restarts on a write; spread over one prescaled tick: it runs free. |
| ARM_* (36) | ARM7 kernels, ~20 ms each by the hw model, timed by CA: loop overhead, ALU, register-specified shifts, condition-false, MRS/MSR, LDR/LDRB/STR/STRB to sound RAM, LDR above 0x1F0000, LDM/STM of 1/4/8 registers, MUL with multiplier sizes m = 1-4 (and a negative one), MLA, SWP, B, LDR PC, SWI round trips, reads of a channel register, common register, CA, SCIPD, L, a DSP coefficient and MEMS, writes of a channel register, a common register, a DSP coefficient, and UMULL (an undefined-instruction trap counter shows whether the ARM7DI has it). |
| FQ_* (15) | FIQ main loop for 50 ms (by CA): FQ_NONE (no FIQ: the main loop's own rate), DOLPHIN's order at prescale 0 and 2, disc 4's order at prescale 0 and 2, no timer reload, M only, M first, timers B and C, timer A at level 0, the sample interrupt (SCIEB 0x400) at level 1 and level 0, and two ring cases that log the main loop's count, CA and the timer at 64 FIQ entries. FIQs, main-loop passes, L, SCIPD, the timer at the end. |
| AICA_OFF | Channel 0 keyed off. |
| TS_* (17) | One polygon per list, no render: TA_ITP_CURRENT before and after (parameter words) and TA_NEXT_OPB, for untextured (packed, float, intensity), textured (32-bit and 16-bit UV, offset colour, float, translucent), two-volume (untextured, textured, textured with offset), sprite (untextured, textured) and a modifier volume. The first OL words and parameter words are kept too. |
| RD_* (18) | Render twice, ISTNRM bits 0 / 1 / 2 timed: empty, one opaque, 1 / 2 / 4 / 8 stacked translucent 64x64 quads, translucent 32x32 and 128x128, four 128x128, punch-through, textured 1:1 (point and bilinear), 4:1 minified, 8x magnified, textured translucent, textured 128x128, and 64-tile opaque / translucent scenes. |

### Building and checking

As for disc 9, with `build10.py` and `build-dcprobe10`. The check results:

- our harness: all 97 cases finish in 3.5 guest seconds, 5 pages; the AUTO build and the
  disc's own 1ST_READ.BIN give the same payload;
- the synthetic video at `--page-s 0.5` decodes byte-identical; `probe10_fit.py --check`
  passes on it;
- check_gdi passes;
- Flycast finishes the disc in 26 s. Its FIQ cases storm (known: disc 6), and it does not
  model TA_ITP_CURRENT (0 words).

## Hardware oracle (regression test against the console's payloads)

`oracle.py` turns discs 6-10's hardware results into a regression test. Every renderer or
timing change in the runtime is checked against what the owner's Dreamcast produced.

**Inputs.** The console's decoded payloads are in `results/hw6_2026-12-13_payload.dat` to
`hw9_...`. They hold only the probes' own measurements: result words (registers, timings),
hashes, and 4 x 4 blocks of the synthetic render targets. There is no game data in them.

**What it does, per disc:**
1. Builds the disc from source with `buildN.py --no-disc`, with the console's hashes baked
   in. The disc's dumps are then of the blocks that differ from the console. No IP.BIN or
   game files are needed.
2. Runs it in `probe_harness` until the tests are done (`PROBE_STOP_AT_DONE=1`), headless,
   with the software renderer, one renderer thread, no settings file, at below-normal
   priority, and with the runtime's default cost models. The software renderer is the
   reference that d2.md's fix list is written against; without `ILLBLEED_RENDERER` the
   CMake-built harness would pick Vulkan on the GPU. The payload is the same one
   `build-dcprobeN/run_final/raw.bin` holds (checked: identical but for SPG_STATUS).
3. Compares the payload with the console's, element by element:
   - `img:LABEL:B`: 4 x 4 block B of a hashed render target;
   - `w:NAME`: a register or result word, exact. ISTNRM-type words ignore the vblank,
     Maple and G1/G2 bits; the ARM7 reset CPSR ignores the C flag, which varies between
     console runs;
   - `t:NAME`: a timing word, within 15 % (the RTC second of disc 9 within 100 ppm). A
     timeout only matches a timeout;
   - `rule:NAME` (discs 8-9): `probe8_fit.py` / `probe9_fit.py` rules. Ours matches when
     it misses the rule no more often than the console does.
   - disc 10 is compared as the numbers `probe10_fit.py` derives (`oracle.py`
     `disc10_elements`): ARM7 cycles per kernel and main-loop passes within 2 %, the sample
     clock and timer rates within 0.1 %, FIQ counts, L, SCIPD and the timer read-back exact,
     TPHASE within one prescaled tick and half a sample, CA no more uneven between reads
     than the console's, parameter words exact, render-done times within 15 %. Its known
     differences name hardware-probes.md's fix list (`p10.1` .. `p10.6`).
4. Classifies every element with `oracle_expect.json`:

| Status | Meaning |
|---|---|
| match | equal to the console |
| known | differs, and recorded under `differ`; `known` gives the reason and the item on d2.md's final fix list (discs 6-9), or says it is not on the list |
| excluded | the console's value is not a measurement (see below); not checked |
| FIXED | was recorded as differing and now matches: the test passes and asks for `--prune` |
| NEW | differs and is not recorded: **the test fails** |

So the test fails on a new difference, including a block or word that used to match. A
fix from the list can land without editing the test first.

**Excluded, with the reason in the file:**
- every disc 6 render (image blocks and render timings). Disc 6 set TA_ALLOC_CTRL bit 20,
  so every render hung on the console. Disc 7 repeats them with the bit clear;
- disc 8's tile-count bug cases (EXPAND, BLEND, FOG_*, DITHER_*): images, words and
  timings. Their FOG_* rule checks stay, because they read only the columns that were drawn;
- render-done bit 0 times that the console did not record (0xFFFFFFFF on discs 7-9);
- disc 9's 120-vblank count (lesson 28's `wait_vbl` flaw). Its RTC second is checked.

### Running it

The CMake build has the harness as a target and one CTest entry per disc (label `oracle`).
They need Python and nothing from the game:

```
cmake --build build --target probe_harness
ctest --test-dir build -L oracle                 # oracle_probe6 .. oracle_probe10
python -I tools/dc_timing_probe/oracle.py --disc 9 --harness build/probe_harness.exe --work build/oracle
python -I tools/dc_timing_probe/oracle.py --disc 9 --ours build/oracle/d9/run/raw.bin -v   # no rerun; -v lists known ones
python -I tools/dc_timing_probe/oracle.py --report d2_oracle.md --work build/oracle         # the match table, for d2.md
```

Each disc takes 9-21 s on one core, and all four about a minute (see "Timings" below).
Without `--harness` or `--ours`, the script reads `<work>/dN/run/raw.bin` from the last run.
`--report` writes three markdown tables:
- each fitted rule: the console's misses and ours;
- per disc and area: checked, matching, known, excluded, NEW;
- known differences per fix-list item.

### After a renderer or timing fix

1. Run the test (`ctest -L oracle`, or `oracle.py` on the discs concerned). CTest shows
   no output for a test that passes, so afterwards run
   `python -I tools/dc_timing_probe/oracle.py --work build/oracle`. It reuses the last run's
   payloads, takes a few seconds and prints the FIXED and NEW lines.
2. **FIXED** lines are differences that now match the console. Run the same command with
   `--prune`: it removes only those from `differ` and adds nothing.
3. **NEW** lines are new differences. If one is a regression, fix it. If it is an intended
   change, for example a fix that moves a block from one known difference to another, check
   that it falls under a `known` entry with the right fix item (add or edit one if not).
   Then run with `--update`, which records every difference that a `known` entry explains.
   Differences with no entry stay NEW, and the run still fails.
4. Regenerate the table with `--report` and update d2.md's oracle table. Commit
   `oracle_expect.json` together with the fix.

When a whole item is done, delete its `known` entry. Anything that still differs under it
then shows as NEW.

### Timings

Measured on the shared development PC, one core each at below-normal priority, Release
clang-cl build:

| Test | Building the disc | Harness run | ctest total |
|---|---|---|---|
| oracle_probe6 | 7 s | 7 s | 21 s |
| oracle_probe7 | 6 s | 5 s | 15 s |
| oracle_probe8 | 2 s | 6 s | 9 s |
| oracle_probe9 | 2 s | 15 s | 18 s |
| oracle_probe10 | 4 s | 9 s | 14 s |

The rest is loading and comparing; disc 9's BLEND rule check is the slowest part. The
CTest time limit is 300 s per disc.
## Writing another test disc

The same tools are meant for further discs, such as an AICA DSP/voice test.

1. Write a `.s` file:
   - Start with `.include "dclib/hw.s"` and `.include "dclib/macros.s"`.
   - Define `TEXT_X0` / `TEXT_Y0`.
   - `.org 0x8C010000`.
   - After the entry code, include `dclib/sys.s`, `dclib/video.s` and `dclib/text.s`.
2. In the entry code:
   - Start with `DIAG_ENTRY`, set r15, then `CALL diag_install`. Include `dclib/diag.s`.
   - Call `video_init`. It fills `vid_info` with cable, mode and SPG_CONTROL.
   - Call `diag_fb_ready` and `diag_stage n` as the program goes.
   - Call `tmu_init` if you need timing.
   - Do not assume Flycast's HLE boot state. The real bootstrap leaves SR.BL = 1, a dead VBR and the caches off (see `dclib/hw.s`).
3. Print rows with `clear_line`, `fmt_udec` / `fmt_hex` into `linebuf`, `cksum` and `draw_line`. Use the same row checksum so `check_rows.py`'s rule carries over.
4. Build the disc:
   - Assemble with `sh4asm.Assembler().assemble(path)` and verify with `sh4asm.verify_image`, as `build.py`'s `assemble()` does.
   - Write the disc with `dcdisc.make_ip(...)` and `dcdisc.build_gdi_openmenu(...)`.
   - Give every disc its own serial (`T0000IR?`) and title, so the menu entries don't collide.

## Third-party material

- `dclib/font8x8_basic.s`: glyphs U+0020-U+007F from font8x8 by Daniel Hepper
  (github.com/dhepper/font8x8), public domain, based on Marcel Sondaar's
  IBM-PC-style font.
- The video register values (`dclib/video.s`) follow KallistiOS
  `kernel/arch/dreamcast/hardware/video.c`: the `vid_builtin[]` 640x480
  VGA / NTSC interlaced / PAL interlaced modes and `vid_set_mode_ex`. The
  cable detection follows its `vid_check_cable`. KallistiOS is under the BSD
  licence. Only the register values are used; no code is copied.
- The openMenu disc layout (`dcdisc.build_gdi_openmenu`) follows the rules of
  `GDromBuilder.cs` in sonik-br/GDMENUCardManager (GPL-3), which is derived
  from Feyris-Tan's gdidrop (BSD 2-clause) and uses DiscUtils (MIT). The layout
  was re-implemented from a description of those rules; no code is copied.
- `qrgen.py` and `dclib/qr.s` follow Project Nayuki's QR Code generator
  library (https://www.nayuki.io/page/qr-code-generator-library, MIT licence,
  Copyright (c) Project Nayuki): its ECC tables, Reed-Solomon divisor and
  remainder, function-pattern drawing, codeword placement and masks. See
  THIRD_PARTY_NOTICES.md.
- `qr_decode5.py` uses zxing-cpp (Apache-2.0) and Pillow (MIT-CMU) when run;
  neither is shipped or copied.
