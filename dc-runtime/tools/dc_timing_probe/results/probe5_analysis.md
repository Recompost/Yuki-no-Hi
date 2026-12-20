# Probe disc 5 on hardware: analysis (2026-12-10)

Disc: T0000IR5 V5.000 (`probe5.s`, `build5.py`). Hardware pages:
[hw5_2026-12-10_vga.txt](hw5_2026-12-10_vga.txt) (QR-decoded, every checksum
verified). Our runtime's pages under the default models:
[probe5_expected.txt](probe5_expected.txt). Same console as discs 1-4, VGA.

## Summary

| Question | Hardware | Ours (default) | What it means |
|---|---|---|---|
| The game's sound RAM clear (sdSndMemClear shape, 2 MB) | 303.1 ms, 115.3 cycles per word | 76.9 ms on the disc; **100.0 ms in-game** | Boot only (one call, in sdDrvInit). Ours boots ~0.2 s sooner there. |
| A G2 write to sound RAM | ~104-106 cycles each, FIFO waits or not; 16-bit stores ~162 | ~1 | The bus pace, as disc 4 measured. Our in-game clear (100 ms) is CPI 1 instruction count only. |
| G2 DMA, 2 MB to sound RAM | 278.3 ms (26.47 cycles a byte) | 42.1 ms (4) | Confirms disc 4's 26.52. |
| ARM7 load/store loop, iterations per ms | 331.5 | 2512 (default) / **328.2** with `ILLBLEED_ARM_COST=hw` | Disc 4's hardware cost model predicts a loop it never saw within 1.0%. The 7.6x is the default model, not a new discrepancy. |
| ARM7 loop while the SH-4 clears sound RAM | 230-246 (-26 to -30%) | no contention modelled | SH-4 G2 traffic slows the ARM; the ARM never slows the SH-4 (0.0%). |
| Maple DMA, the game's per-vblank frame | 3283 us, ends at line ~98 | 0 us | Ours hands the game its pad state one field earlier than the console (below). |
| CYC/VBL, HZ (page 1) | 3,301,884 / 60.5714 | 3,315,142 / 60.3292 | A probe artefact (stale vblank flag), not a clock change. Discs 2-4's 59.9383 Hz stands. |

## 1. Sound RAM clear

Hardware (page 2, ms for 2 MB, cycles per 32-bit word):

| Row | Hardware | Ours (default) | Ours with `ILLBLEED_G2_COST=hw` (new) | hw model error |
|---|---|---|---|---|
| SDK 2M (the game's loop) | 303.12 / 115.3 | 76.87 / 29.2 | 300.26 / 114.2 | -0.9% |
| W32 W8 (FIFO wait every 8th) | 290.11 / 110.3 | 4.59 / 1.7 | 279.89 / 106.4 | -3.5% |
| W32 W1 (FIFO wait every store) | 325.85 / 123.9 | 18.39 / 7.0 | 325.88 / 123.9 | 0.0% |
| W16 W8 (16-bit stores) | 853.82 / 324.8 | 9.85 / 3.7 | 844.28 / 321.2 | -1.1% |
| DMA 2M (32 x 64 KB) | 278.32 / 105.9 | 42.06 / 16.0 | 278.59 / 106.0 | +0.1% |
| SDK PT (2 MB - 64 KB, ARM held) | 293.70 | 74.47 | 290.88 | -1.0% |
| W32 NW (no FIFO wait) | 278.29 / 105.8 | 3.61 / 1.3 | 273.32 / 103.9 | -1.8% |

- A G2 write costs the bus ~104-106 cycles whether or not the code polls the
  FIFO: the writes are posted and the next one waits (disc 4 found 104 for 8
  back-to-back writes, 121 FIFO-polled). The FIFO wait only adds its poll
  (W1: +18 a store). The ARM running or held changes nothing for the SH-4
  (SDK PT = SP = LD = 293.7; W32 LD and DMA LD scale exactly with their
  shorter range).
- 16-bit stores are not half price: 162 cycles each, so a 16-bit clear is 2.9x
  slower than a 32-bit one.
- G2 DMA to sound RAM is no faster than CPU stores (26.47 cycles a byte here,
  26.52 on disc 4): sound RAM sets the pace.

**Why our in-game clear is 398.9 ms in timing.md but 77 ms on the disc.** The
398.9 ms (and Flycast's 461.6) were measured with `ILLBLEED_CPI=4` for the
Flycast comparison (timing.md, "Remaining known timing differences vs Flycast
(CPI 4)"). At the default CPI 1 an oracle-hook trace of the golden route
(sdSndMemClear 0x8C0DC76C -> syG2Write 0x8C0DFFB0 entry to the next
sdMemBlkTransfer) gives **100.0 ms** (19.9 M cycles, ~38 per word; 4 x 100 =
the old 399). The in-game loop runs ~30% more instructions per word than the
disc's copy of its shape (29.2), which only matters while the bus is free:
on hardware both are bus-bound, ~300 ms. With `ILLBLEED_G2_COST=hw` the
in-game clear takes **295.3 ms**.

**For the game.** sdSndMemClear runs once, in sdDrvInit at boot (at 371 ms of
guest time, before the title). Interrupts are masked while it runs (no vblank
handler in it). No other call on the golden route. Music start, title and
loading screens follow it, so on the console they come ~0.2 s (12 fields)
later than in ours. Not player-visible as a defect.

## 2. ARM7 speed

The disc's ARM loop is `ldr r3,[r10]; add r2,r2,#1; str r2,[r9]; b loop`:
8 memory accesses (4 fetches, the branch's 2 refill fetches, 1 load, 1 store;
all to sound RAM) and 1 internal cycle. With disc 4's weights (A = 65/8,
I = 31/8): 8 x 8.125 + 3.875 = 68.9 ARM cycles, i.e. 22,579,200 / 68.9 / 1000
= **327.8 per ms**; hardware 331.5 (+1.1%). The probe harness with
`ILLBLEED_ARM_COST=hw` prints 328.2. The default model (1 cycle per access)
gives 9 cycles = 2509 per ms; the harness 2512. So disc 5 is an independent
confirmation of the hw cost model on a kernel it was not fitted to, and the
"7.6x" is exactly the known gap of the default model.

Contention: with the SH-4 clearing sound RAM, the ARM loop ran 230.7-245.7 per
ms (-26 to -30%), with G2 DMA 236.5 (-29%). Disc 4 had -20.5% for FIFO-polled
SH-4 writes against an ALU loop (fetches only); this loop touches sound RAM on
every access, so it loses more: ~3.3 ARM cycles per SH-4 write (105 SH-4 cycles
= 11.9 ARM cycles apart). Not modelled. The SH-4 is not slowed by the ARM.

**For the game.** MANATEE's tempo is timer-driven (AICA timers), so the
default model's 7.4x faster ARM does not change song speed. What it changes is
how soon the driver answers SH-4 commands. sdHostCmd2ndBufSend returns
SDE_ERR_DRV_BUSY (the batch stays queued and goes out on a later call; nothing
is dropped, see the SDK source) when the driver has not finished the previous
batch. On the golden route (oracle trace, sdSysErrTrap 0x8C0DDD4C, all from
sdHostCmd2ndBufSend):

| Models | sdSysErrTrap calls | Game loop entered | gameplay_start vblank |
|---|---|---|---|
| default | 6 | 1622 ms | 950 |
| `ILLBLEED_ARM_COST=hw` | 11 | 1665 ms | 950 |
| `ILLBLEED_G2_COST=hw` | 13 | 2025 ms | 953 |
| both hw | 12 | 2068 ms | 957 |

So the console most likely sees about twice as many one-call delays of a
sound-command batch as ours (each a frame or less). Inaudible in practice;
the boot "driver busy" race in timing.md is the same mechanism. Host cost goes
down with `ARM_COST=hw` (AICA 1.09 -> 0.78 ms per frame on this route).

## 3. Maple DMA

Page 3/4, microseconds from SB_MDST = 1 to ISTNRM bit 12, 32 DMAs each,
min/median/max within 2 us; SB_MDST drops at the same time (page 4):

| Frame | Hardware | Note |
|---|---|---|
| GETCOND to the pad (A) | 202 | 16-byte answer |
| DEVINFO to the pad | 1007 | 116-byte answer |
| DEVINFO to an empty port or sub-unit | 1028 | the SB_MSYS time-out: 0xC350 x 20 ns = 1000 us, +28 |
| The game's frame: GETCOND A + DEVINFO B, C, D (empty) | **3283** | = 202 + 3 x 1028 (3286): frames run one after another |

A port that answers costs ~73 us + ~8.05 us per answer byte (from the two
answered rows; 1 Mbit/s effective). The game's frame starts at vblank-in
(line 520) and ends at line ~98 of the next field.

**Does the game depend on it?** The Katana SDK starts the frame in
kdVbInHandler (0x8C0E0570, the vblank-in interrupt); kdDmaEndHandler0
(0x8C0E05B0) copies the answers into the per-port device records
(kdRecvFrame); pdExecPeripheralServer (0x8C0D475E) turns the device records
into the pad state the game reads. An oracle-hook trace of the golden route
(1271 vblanks) puts every one of the 694 pdExecPeripheralServer calls
**300-650 us after kdVbInHandler** (called from the per-frame function
0x8C05E650 right after its vsync wait; 682 of 694). On the console the frame's
DMA ends 3283 us after vblank-in, so pdExecPeripheralServer always reads the
answers of the *previous* field's DMA. In ours the DMA completes inside
kdVbInHandler, kdDmaEndHandler0 runs ~40 us later, and pdExecPeripheralServer
reads the pad sampled at this vblank.

- Input latency: ours is **one field (16.7 ms) shorter** than the console's,
  at 60 and at 30 frames per second alike. Better for players, not a defect.
  Making it accurate would add that field back.
- The end-of-DMA interrupt lands in the first 3.3 ms of the field on the
  console, while the game already runs; in ours it lands right after the
  vblank handler. Nothing in the trace waits on it. kdVbInHandler's "cannot
  send" path (a DMA still busy at the next vblank) cannot trigger: 3.3 ms is far
  below a field.
- Memory-card commands (BREAD/BWRITE to the VMU) were not measured: no card
  answered in A1 on the owner's console this time (RC FF on A1 and A2; the
  owner's setup normally has a VMU in A1, so it was probably not plugged in).
  Our VMU reads and writes complete at once; on the console a block takes
  milliseconds and the bu library spreads it over frames. Saves are therefore
  faster in ours.

## 4. Page 1 clock rows are a probe artefact

CYC/VBL 3,301,884 and "60.5714 Hz by TMU0" disagree with discs 2-4 (VGA
59.9383 Hz by the RTC, 3,328,330 cycles a field). Our runtime, whose VGA field
is exactly 3,328,230 cycles, prints 3,315,142 on the same page. Both
measurements span less than 120 fields (hardware 119.05, ours 119.53): the
disc's first `wait_vbl` (the one that should align the start to a vblank)
returns at once on an ISTNRM vblank bit left set from before, so the start is
somewhere inside a field. Fix for a later disc: clear ISTNRM bit 3, then wait
twice. Nothing changes in the runtime.

## 5. Proposed runtime changes (ranked by player-visible value and risk)

1.0 is tomorrow. Nothing measured here makes the game wrong for a player; the
differences make ours faster to boot and more responsive than the console.

1. **`ILLBLEED_G2_COST=hw` (done, opt-in, default off).** G2 DMA 26.5 / 39.7
   cycles a byte; SH-4 accesses to 0x00700000-0x00FFFFFF posted, 104 (32-bit)
   / 160 (16/8-bit) cycles of bus time each, reads wait and cost 253 / 181, G2
   FIFO status reads busy while a write is pending (+17). Reproduces disc 5's
   page 2 within 3.5% on every row and disc 4's DMA rates.
   - Player: nothing by default. With it: boot ~0.4 s longer (game loop at 2.02
     s instead of 1.62 s), control 3 fields later on the golden route.
   - Determinism/golden: default bit-identical (golden PASS). With it, the
     golden route first differs at vblank 36 (cycle count only), as expected.
   - Tests: test_aica checks the costs (8 writes = 7 x 104, FIFO busy, read
     after a write, 16-bit pace); default-off check.
   - Default-on: post-1.0, together with `ILLBLEED_ARM_COST=hw`, behind the
     playtest gate, with a golden re-baseline.
2. **`ILLBLEED_ARM_COST=hw` as the default** (post-1.0). Now confirmed on two
   discs. Player value: lower AICA host cost (-0.3 ms a frame), console-like
   driver latency. Risk: guest audio timing and golden hashes change; more
   DRV_BUSY retries (harmless by the SDK code). Needs the playtest gate and an
   audio comparison.
3. **ARM contention from SH-4 G2 traffic** (post-1.0, low value): ~3.3 ARM
   cycles per SH-4 sound-RAM write (disc 5), ~1.8 per read, ~2.3 per FIFO-polled
   write on an ALU loop (disc 4). Only matters during the boot clear and
   uploads.
4. **Maple DMA latency** (post-1.0, opt-in only, if ever): end the DMA after
   sum over frames of (answered: ~73 us + 8.05 us per answer byte; no device:
   MSYS time-out + 28 us), keep SB_MDST = 1 until then, raise ISTNRM bit 12
   then. It would add one field of input latency to match the console, so it
   should never be the default. Needs a save-state field for the pending end
   and VMU timings (a disc-5 rerun with a VMU in A1).
5. **Probe fixes for disc 6:** the stale-vblank alignment (section 4); VMU
   BREAD/BWRITE timing with a card plugged in; ARM loop variants that do not
   touch sound RAM during the SH-4 clear, to split fetch from data contention.
