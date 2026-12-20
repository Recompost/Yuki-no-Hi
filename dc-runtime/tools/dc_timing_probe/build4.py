#!/usr/bin/env python3
"""Build hardware probe disc 4 (probe4.s): clock, AICA DSP redo, SH-4 memory /
MMIO / cache / instruction timing, ARM7 timing, DMA and TA input.

Original work, MIT licence (part of illbleed-recomp).

  python -I tools/dc_timing_probe/build4.py [--out DIR] [--ip-template IP.BIN|.gdi]
                                            [--copy-to DIR] [-D NAME=VALUE ...] [--no-disc]

Steps:
  1. probe4_gen.py writes <out>/gen/: the SH-4 kernels, the AICA command
     lists, the ARM7 program (arm7.bin) and kernels.txt (what each row is)
  2. harness/dsp_expect.c (linked with runtime/src/aica_dsp.c and
     aica_voice.c) runs the DSP lists on our model -> gen/dsp_expect4.s
  3. assemble probe4.s, verify every instruction with recomp/sh4/decode.py,
     write 1ST_READ.BIN + listing + symbols
  4. IP.BIN (title ILLBLEED RECOMP HW PROBE 4, serial T0000IR4, V4.000;
     bootstrap copied at build time from your own game's IP.BIN, never stored
     in the repo), openMenu 5-track layout -> <out>/gdemu/P4/
  5. check_gdi.py's checks; --copy-to copies the disc folder (six files)

Defines worth knowing: NO_TRAPA=1 (emulators whose debugger takes trapa),
RISKY=0 (no DMA / TA / unguarded G2 stage), CLOCK_SECS, HOLD_FIELDS,
SAFE_FIELDS, PAGE_FIELDS (shorter runs).
"""
import argparse
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import dcdisc  # noqa: E402
import check_gdi  # noqa: E402
import probe4_gen  # noqa: E402
from build2 import CLANG, run_low, assemble  # noqa: E402

TITLE = "ILLBLEED RECOMP HW PROBE 4"
PRODUCT = "T0000IR4"
VERSION = "V4.000"
VOLUME_ID = "IRP_HW_PROBE_4"
README_TXT = (b"ILLBLEED RECOMP HW PROBE 4 - homebrew Dreamcast test disc (clock, AICA DSP,\r\n"
              b"SH-4 and ARM7 timing, DMA; illbleed-recomp, MIT licence).  Not an audio CD.\r\n")


def dsp_expect(out, gen, rows):
    exe = os.path.join(out, "dsp_expect.exe")
    srcs = [os.path.join(HERE, "harness", "dsp_expect.c"),
            os.path.join(REPO, "runtime", "src", "aica_dsp.c"),
            os.path.join(REPO, "runtime", "src", "aica_voice.c")]
    hdrs = [os.path.join(REPO, "runtime", "src", h) for h in ("aica_dsp.h", "aica_voice.h")]
    newest = max(os.path.getmtime(p) for p in srcs + hdrs)
    if not os.path.exists(exe) or os.path.getmtime(exe) < newest:
        obj = os.path.join(out, "obj") + os.sep
        os.makedirs(obj, exist_ok=True)
        r = run_low([CLANG, "/nologo", "/O2", "/fp:precise", "/clang:-ffp-contract=off",
                     "/D_CRT_SECURE_NO_WARNINGS", "/Fo" + obj, "/Fe" + exe] + srcs,
                    capture_output=True, text=True)
        if r.returncode:
            print(r.stdout, r.stderr)
            raise SystemExit("dsp_expect.c did not compile")
    r = run_low([exe, os.path.join(gen, "dsp_script.txt")], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout, r.stderr)
        raise SystemExit("dsp_expect failed")
    sys.stderr.write(r.stderr)
    with open(os.path.join(gen, "dsp_expect.txt"), "w") as f:
        f.write(r.stdout)
    return probe4_gen.write_expect(gen, r.stdout, rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(REPO, "build-dcprobe4"))
    ap.add_argument("--ip-template", help="your own IP.BIN, or a .gdi to read it from (read only)")
    ap.add_argument("--date", help="IP.BIN date YYYYMMDD (default today)")
    ap.add_argument("--copy-to", help="copy the disc folder (six files) here, e.g. for the SD card")
    ap.add_argument("--no-disc", action="store_true")
    ap.add_argument("-D", action="append", default=[], metavar="NAME=VALUE")
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    gen = os.path.join(out, "gen")
    os.makedirs(gen, exist_ok=True)
    defines = {}
    for d in args.D:
        k, v = d.split("=", 1)
        defines[k.strip()] = int(v, 0)

    rows = probe4_gen.emit(gen, no_trapa=bool(defines.get("NO_TRAPA", 0)))
    vals = dsp_expect(out, gen, rows)
    print(f"{len(vals)} DSP rows, {len(probe4_gen.KERNELS)} kernels, {len(probe4_gen.ARM_TESTS)} ARM tests")
    image = assemble(os.path.join(HERE, "probe4.s"), out, defines, [gen])
    if args.no_disc:
        return 0
    ip = dcdisc.make_ip(dcdisc.load_ip_template(args.ip_template), title=TITLE, product=PRODUCT,
                        version=VERSION, date=args.date)
    disc = os.path.join(out, "gdemu", "P4")
    r = dcdisc.build_gdi_openmenu(disc, image, ip=ip, volume_id=VOLUME_ID, readme_text=README_TXT)
    with open(os.path.join(out, "IP.BIN"), "wb") as f:
        f.write(r["ip"])
    print(f"disc image: {os.path.join(disc, 'disc.gdi')} (openMenu layout: track05 at {r['t5_lba']} "
          f"x {r['t5_sectors']}, boot file at {r['boot_lba']})")
    info = check_gdi.check(os.path.join(disc, "disc.gdi"))
    if info["Name"] != TITLE or info["ProductNumber"] != PRODUCT or info["Version"] != VERSION:
        raise SystemExit("IP.BIN check: unexpected name/serial/version")
    if info.get("BootData") != image:
        raise SystemExit("1ST_READ.BIN read back through the ISO9660 differs from the assembled one")
    if args.copy_to:
        dst = os.path.abspath(args.copy_to)
        os.makedirs(dst, exist_ok=True)
        for fn in sorted(os.listdir(disc)):
            shutil.copy2(os.path.join(disc, fn), os.path.join(dst, fn))
        print(f"copied {len(os.listdir(disc))} files to {dst}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
