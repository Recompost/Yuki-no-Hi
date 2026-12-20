#!/usr/bin/env python3
"""Build hardware probe disc 2 (probe2.s): clock, FPU and AICA tests.

Original work, MIT licence (part of illbleed-recomp).

  python -I tools/dc_timing_probe/build2.py [--out DIR] [--ip-template IP.BIN|.gdi]
                                            [-D NAME=VALUE ...] [--no-disc]

Steps:
  1. probe2_gen.py -> <out>/gen/probe2_data.s, dsp_script.txt
  2. harness/dsp_expect.c (linked with runtime/src/aica_dsp.c and
     aica_voice.c; compiled with clang-cl if out of date) runs the DSP
     command lists on our AICA model -> <out>/gen/dsp_expect.s
  3. assemble probe2.s (include path <out>/gen), verify every instruction
     with recomp/sh4/decode.py, write 1ST_READ.BIN + listing + symbols
  4. IP.BIN (title ILLBLEED RECOMP HW PROBE 2, serial T0000IRQ, V2.000;
     bootstrap copied at build time from your own game's IP.BIN, never
     stored in the repo), openMenu 5-track layout -> <out>/gdemu/P2/
  5. check_gdi.py's checks

Output (default <repo>/build-dcprobe2/, gitignored).  -D overrides go to
the assembler, e.g. -D CLOCK_SECS=10 -D HOLD_FIELDS=2 for emulator runs
(use --out for those so the disc for the console is not replaced).
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import sh4asm  # noqa: E402
import dcdisc  # noqa: E402
import check_gdi  # noqa: E402
import build  # noqa: E402
import probe2_gen  # noqa: E402

TITLE = "ILLBLEED RECOMP HW PROBE 2"
PRODUCT = "T0000IRQ"
VERSION = "V2.000"
VOLUME_ID = "IRP_HW_PROBE_2"
README_TXT = (b"ILLBLEED RECOMP HW PROBE 2 - homebrew Dreamcast test disc (clock, FPU,\r\n"
              b"AICA DSP and voice tests; illbleed-recomp, MIT licence).  Not an audio CD.\r\n")
CLANG = os.path.join(os.environ.get("USERPROFILE", ""), "scoop", "apps", "llvm", "current", "bin",
                     "clang-cl.exe")
BELOW_NORMAL = 0x00004000


def run_low(cmd, **kw):
    """run a tool at below-normal priority (keeps the machine responsive)"""
    flags = BELOW_NORMAL if os.name == "nt" else 0
    return subprocess.run(cmd, creationflags=flags, **kw)


def dsp_expect(out, gen):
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
    return probe2_gen.write_expect(gen, r.stdout)


def assemble(src, out, defines, include_dirs):
    a = sh4asm.Assembler(defines, include_dirs=include_dirs)
    image, items = a.assemble(src)
    dec = build.load_decoder()
    n = sh4asm.verify_image(image, a.base, items, dec)
    stem = os.path.splitext(os.path.basename(src))[0]
    with open(os.path.join(out, "1ST_READ.BIN"), "wb") as f:
        f.write(image)
    with open(os.path.join(out, stem + ".lst"), "w") as f:
        f.write(sh4asm.listing(image, a.base, items))
    with open(os.path.join(out, stem + ".dis"), "w") as f:
        f.write(build.disassemble(image, a.base, items, dec))
    with open(os.path.join(out, stem + ".sym"), "w") as f:
        for k, v in sorted(a.symbols.items(), key=lambda kv: kv[1]):
            f.write(f"{v & 0xFFFFFFFF:08X} {k}\n")
    print(f"1ST_READ.BIN: {len(image)} bytes, {n} instructions verified against decode.py")
    return image


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(REPO, "build-dcprobe2"))
    ap.add_argument("--ip-template", help="your own IP.BIN, or a .gdi to read it from (read only)")
    ap.add_argument("--date", help="IP.BIN date YYYYMMDD (default today)")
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

    probe2_gen.emit_data(gen)
    vals = dsp_expect(out, gen)
    print(f"DSP expected values: {len(vals)} rows from our model")
    image = assemble(os.path.join(HERE, "probe2.s"), out, defines, [gen])
    if args.no_disc:
        return 0
    ip = dcdisc.make_ip(dcdisc.load_ip_template(args.ip_template), title=TITLE, product=PRODUCT,
                        version=VERSION, date=args.date)
    disc = os.path.join(out, "gdemu", "P2")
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
    return 0


if __name__ == "__main__":
    sys.exit(main())
