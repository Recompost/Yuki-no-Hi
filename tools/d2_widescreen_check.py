#!/usr/bin/env python3
"""D2 widescreen against 4:3 (runtime/src/d2_wide.c; pvr.h "Widescreen"):
the golden route run twice, at 4:3 and at a wide aspect, with frames dumped,
and the pictures compared numerically.

  python -I tools/d2_widescreen_check.py --exe build/illbleed.exe
         [--script tests/golden/d2_boot_to_cabin.script] [--aspect 16:9]
         [--every 300] [--keep DIR]

Checks:
  - both runs end with exit code 0 (the route's waits) and reach every hash
    label of the route at the same vblank with the same registers and video
    memory (RAM differs: the wider view passes more objects through the
    game's culling; the CPU cycles to within a few hundred; sound RAM and the
    AICA, PVR and other device registers may differ: frame and sound timing,
    see TIMING_AREAS);
  - the same sounds keyed on in the same order (keyon_sequence);
  - the wide run's log: the projection divided (njSetAspect), the camera's
    screen distance put back (njSetCamera), the cutscene zoom on and off;
  - play frames (no cutscene zoom): the 4:3 centre of the wide picture is the
    4:3 picture (3D Hor+ with the same centre, 2D the same size in the
    middle), and where the 4:3 picture reaches its left and right edges the
    wide one goes on beyond them (3D to the edges);
  - cutscene frames (zoom on): the wide picture is the 4:3 picture enlarged
    by 480/352 about the centre (the letterbox bars cut off).
Frames within a few vblanks of a change (zoom, projection) are not compared.

Like d2_route_check.py: the disc image is found as golden.py finds it, the
check SKIPs (77) without it; headless, host input off, BELOW_NORMAL, the
runs in a temporary directory (or --keep).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "tools"))
from d2_route_check import BASE_ENV, BINARY, SKIP, disc_found  # noqa: E402

ZOOM = 480.0 / 352.0   # d2_wide.c LETTERBOX_LINES
SETTLE = 8             # vblanks after a change before a frame is compared
PLAY_MAX = 6.0         # mean abs difference per channel, the 4:3 centre (filtering, translucency order)
ZOOM_MAX = 12.0        # the same for the zoomed picture (resampled: edges differ)
# the guest state compared at each hash label: the same vblank, registers,
# video, sound and device state; not RAM and the frame (Ninja's aspect and
# screen distance, and with the wider view more objects pass the game's
# culling: its draw lists differ), and the CPU cycles only to within CYC_SLACK
# (the culling's branches; measured: 8 to 34 cycles by the cabin)
SAME_AREAS = ("v", "regs", "vram")
# Sound RAM, the AICA registers, the PVR registers and the other MMIO may
# differ.  With the console's sound timing (the AICA sample by sample, the
# ARM7 at its own speed: Yuki no Hi 0.6) the game's frames are timed against its
# sound CPU and PVR to the cycle, and the wider view's own guest work (Ninja
# projecting with the divided aspect factor; the hooks cost no guest cycles)
# moves frame starts by tens of cycles (mean 27, at most 1,685 over 13,053
# frames): one frame that ends right at a vblank then takes one more, and from
# there the two runs are a frame apart (the PVR's double buffer the other
# way round, the sound driver polled a frame later).  Measured on the check's
# route: the first such frame at vblank 30313, 51 cycles later at 16:9.  What
# the player sees and hears is guarded instead: the same vblank at every
# label, the frames compared below, and the same key-on sequence.
TIMING_AREAS = ("aram", "aica", "pvr", "mmio")
# A label taken in an exception handler (SR.RB set) also hashes the context of
# the code the interrupt stopped: SSR, SPC, SGR, the other register bank and
# the FPU registers.  When the game is still computing its frame at that
# vblank, that code is the culling and drawing that differ between aspects
# (as RAM does), so those registers may differ; the handler's own must not.
INTERRUPTED = re.compile(r"^(ssr|spc|sgr|rb\d+|fpul|fpscr|fr\d+|xf\d+|info_\w+)$")


def regs_differ_beyond_interrupted(dirs, lab):
    """the registers at `lab` (ILLBLEED_HASH_DUMP .regs) differ other than in the interrupted context"""
    r = []
    for k in ("narrow", "wide"):
        p = os.path.join(dirs[k], "dump", lab + ".regs")
        if not os.path.exists(p):
            return True
        with open(p) as f:
            r.append(dict(kv.split("=", 1) for kv in f.read().split() if "=" in kv))
    if any(not (int(x.get("sr", "0"), 16) >> 29) & 1 for x in r):
        return True   # not in a handler: every register counts
    return any(r[0].get(k) != r[1].get(k) for k in set(r[0]) | set(r[1]) if not INTERRUPTED.match(k))
CYC_SLACK = 1000


KEYON = re.compile(r"\[aica\] key on ch(\d+) (SA=\S+ fmt=\S+ LSA=\S+ LEA=\S+ loop=\S+ oct=\S+ fns=\S+)"
                   r".*\(sample (\d+)")


def keyon_sequence(log):
    """the sounds keyed on, in order: [group, repeats] where a group is the
    channels and samples (start, format, loop, pitch; not level or pan)
    keyed on at one sample, and repeats counts the same group keyed again
    right after (a stream or loop restarted, e.g. with a new level or pan)"""
    groups = []
    for ln in log:
        m = KEYON.search(ln)
        if not m:
            continue
        snd = "ch%s %s" % (m.group(1), m.group(2))
        if groups and groups[-1][0] == m.group(3):
            groups[-1][1].append(snd)
        else:
            groups.append([m.group(3), [snd]])
    seq = []
    for _, snds in groups:
        g = " + ".join(sorted(snds))
        if seq and seq[-1][0] == g:
            seq[-1][1] += 1
        else:
            seq.append([g, 1])
    return seq


def keyons_match(a, b):
    """the same groups in the same order, each repeated as often, but for
    the last: a restart still repeating when the route ends is cut there
    (D2's cabin restarts a positional stream at a rate that follows the
    frame timing)"""
    if [g for g, _ in a] != [g for g, _ in b]:
        return False
    return all(x[1] == y[1] for x, y in zip(a[:-1], b[:-1]))


def read_bmp(path):
    with open(path, "rb") as f:
        b = f.read()
    off, = struct.unpack_from("<I", b, 10)
    w, h, _, bpp = struct.unpack_from("<iiHH", b, 18)
    bypp = bpp // 8
    stride = (w * bypp + 3) & ~3
    rows = []
    for y in range(abs(h)):
        r = y if h < 0 else abs(h) - 1 - y
        rows.append(b[off + r * stride: off + r * stride + w * bypp])
    return w, abs(h), bypp, rows


def px(img, x, y):
    w, h, bypp, rows = img
    o = x * bypp
    r = rows[y]
    return r[o], r[o + 1], r[o + 2]


def mean_diff(pairs):
    n = s = 0
    for a, b in pairs:
        s += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
        n += 3
    return s / n if n else 0.0


def column_mean(img, x0, x1, step=3):
    w, h, bypp, rows = img
    s = n = 0
    for y in range(0, h, step):
        for x in range(x0, x1, step):
            p = px(img, x, y)
            s += p[0] + p[1] + p[2]
            n += 3
    return s / n if n else 0.0


def run(exe, script, work, aspect, every, timeout):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update(BASE_ENV)
    frames = os.path.join(work, "frames")
    os.makedirs(frames, exist_ok=True)
    env.update({"ILLBLEED_INPUT_SCRIPT": script, "ILLBLEED_VMU": os.path.join(work, "vmu.bin"),
                "ILLBLEED_ASPECT": aspect, "ILLBLEED_SCALE": "1", "ILLBLEED_DUMP_FRAMES": frames,
                "ILLBLEED_DUMP_EVERY": str(every), "ILLBLEED_DUMP_HIGH": "1", "ILLBLEED_D2_WIDE_LOG": "2",
                "ILLBLEED_AICA_LOG": "keyon",
                "ILLBLEED_HASH_DUMP": os.path.join(work, "dump")})
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    log = open(os.path.join(work, "run.log"), "wb")
    p = subprocess.Popen([exe, BINARY], cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, creationflags=flags)
    return p, log


def changes(log):
    """vblanks of the wide run's changes: render zoom, the guest projection"""
    zoom, other = [], []
    for ln in log:
        m = re.search(r"\[d2 wide\] vblank (\d+): render zoom x([0-9.]+)", ln)
        if m:
            zoom.append((int(m.group(1)), float(m.group(2))))
            continue
        m = re.search(r"\[d2 wide\] vblank (\d+): (_nj_scr_aspect_x_|njSetAspect|cutscene zoom)", ln)
        if m:
            other.append(int(m.group(1)))
    return zoom, other


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--script", default=os.path.join(REPO, "tests", "golden", "d2_boot_to_cabin.script"))
    ap.add_argument("--aspect", default="16:9")
    ap.add_argument("--every", type=int, default=300)
    ap.add_argument("--keep")
    ap.add_argument("--timeout", type=int, default=1500)
    a = ap.parse_args()
    if not os.path.exists(a.exe) or not os.path.exists(BINARY) or not disc_found():
        print("SKIP: no executable, boot file or D2 disc image")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="d2wide_")
    os.makedirs(work, exist_ok=True)
    try:
        dirs = {k: os.path.join(work, k) for k in ("narrow", "wide")}
        procs = {}
        script = os.path.abspath(a.script)
        for k, d in dirs.items():
            os.makedirs(d, exist_ok=True)
            procs[k] = run(a.exe, script, d, "4:3" if k == "narrow" else a.aspect, a.every, a.timeout)
        logs, ok = {}, True
        for k, (p, f) in procs.items():
            try:
                rc = p.wait(timeout=a.timeout)
            except subprocess.TimeoutExpired:
                p.kill()
                rc = -1
            f.close()
            with open(os.path.join(dirs[k], "run.log"), encoding="utf-8", errors="replace") as f:
                logs[k] = f.read().splitlines()
            if rc != 0:
                print("FAIL: the %s run ended with exit code %d:\n  %s" % (k, rc, "\n  ".join(logs[k][-12:])))
                ok = False
        if not ok:
            return 1
        # the game the same at both aspects
        hashes = {k: {m.group(1): m.group(2) for m in (re.match(r"\[hash\] (\S+) (.*)", ln) for ln in logs[k]) if m}
                  for k in logs}
        common = sorted(set(hashes["narrow"]) & set(hashes["wide"]))
        if not common:
            print("FAIL: no hash label in the route")
            ok = False
        for lab in common:
            fields = [{m.group(1): m.group(2) for m in re.finditer(r"(\w+)=(\S+)", hashes[k][lab])} for k in ("narrow", "wide")]
            diff = [f for f in SAME_AREAS if fields[0].get(f) != fields[1].get(f)]
            note = ""
            if "regs" in diff and not regs_differ_beyond_interrupted(dirs, lab):
                diff.remove("regs")
                note = " (the interrupted code's SSR / SGR / FPU registers differ: the game was computing its frame)"
            if abs(int(fields[0].get("cyc", "0")) - int(fields[1].get("cyc", "0"))) > CYC_SLACK:
                diff.append("cyc")
            timing = [f for f in TIMING_AREAS if fields[0].get(f) != fields[1].get(f)]
            if timing:
                note += " (%s differ: frame and sound timing, allowed)" % " ".join(timing)
            print("%s: hash %s %s" % ("ok" if not diff else "FAIL", lab,
                                      ("the same at both aspects (%s)" % " ".join(SAME_AREAS) + note) if not diff else "differs: " + " ".join(diff)))
            ok &= not diff
        # the same sounds in the same order (ILLBLEED_AICA_LOG=keyon)
        seqs = {k: keyon_sequence(logs[k]) for k in logs}
        if not seqs["narrow"]:
            print("FAIL: no key-on in the 4:3 run's log")
            ok = False
        elif not keyons_match(seqs["narrow"], seqs["wide"]):
            i = next((i for i, (x, y) in enumerate(zip(seqs["narrow"], seqs["wide"])) if x != y),
                     min(len(seqs["narrow"]), len(seqs["wide"])))
            print("FAIL: key-on sequence differs at group %d of %d / %d: %s | %s" % (
                i, len(seqs["narrow"]), len(seqs["wide"]),
                seqs["narrow"][i] if i < len(seqs["narrow"]) else "-", seqs["wide"][i] if i < len(seqs["wide"]) else "-"))
            ok = False
        else:
            print("ok: the same key-ons in the same order at both aspects (%d groups, %d / %d key-on groups%s)" % (
                len(seqs["narrow"]), sum(n for _, n in seqs["narrow"]), sum(n for _, n in seqs["wide"]),
                "" if seqs["narrow"] == seqs["wide"] else "; the last restarted %d / %d times by the end"
                % (seqs["narrow"][-1][1], seqs["wide"][-1][1])))
        wl = logs["wide"]
        for rx, what in ((r"njSetAspect\(.*: x 0\.\d+", "projection divided"),
                         (r"njSetCamera from .*: dist", "camera distance put back"),
                         (r"cutscene zoom on", "cutscene zoom on"), (r"cutscene zoom off", "cutscene zoom off"),
                         (r"render zoom x1\.3", "zoomed renders")):
            hit = next((ln for ln in wl if re.search(rx, ln)), None)
            print("%s: %s%s" % ("ok" if hit else "FAIL", what, ": " + hit if hit else ""))
            ok &= hit is not None
        zoom, other = changes(wl)
        marks = [v for v, _ in zoom] + other

        def zoom_at(v):
            z = 1.0
            for zv, zz in zoom:
                if zv <= v:
                    z = zz
            return z

        nplay = nzoom = 0
        worst = (0.0, None)
        fn = os.path.join(dirs["narrow"], "frames")
        fw = os.path.join(dirs["wide"], "frames")
        for name in sorted(os.listdir(fn)):
            m = re.match(r"frame_(\d+)\.bmp$", name)
            if not m:
                continue
            v = int(m.group(1))
            wide_path = os.path.join(fw, "frame_%06d_high.bmp" % v)
            if not os.path.exists(wide_path) or any(0 <= v - c <= SETTLE for c in marks):
                continue
            n43 = read_bmp(os.path.join(fn, name))
            w169 = read_bmp(wide_path)
            if n43[0] != 640 or n43[1] != 480 or w169[1] != 480:
                continue
            ww = w169[0]
            pad = (ww - 640) // 2
            z = zoom_at(v)
            if z == 1.0:
                d = mean_diff((px(n43, x, y), px(w169, x + pad, y)) for y in range(0, 480, 3) for x in range(0, 640, 3))
                edge = min(column_mean(n43, 0, 24), column_mean(n43, 616, 640))
                side = min(column_mean(w169, 0, pad), column_mean(w169, ww - pad, ww))
                # 3D to the edges: in the game (from the first cutscene on; the
                # boot logos are 2D, pillarboxed)
                in_game = zoom and v > zoom[0][0]
                good = d <= PLAY_MAX and (not in_game or edge < 12.0 or side >= 0.25 * edge)
                nplay += 1
                kind = "play"
            else:
                pairs = []
                for y in range(0, 480, 3):
                    sy = int(round(240 + (y - 240) / z))
                    for x in range(0, ww, 3):
                        sx = int(round(320 + (x - ww / 2.0) / z))
                        if 0 <= sx < 640 and 0 <= sy < 480:
                            pairs.append((px(n43, sx, sy), px(w169, x, y)))
                d = mean_diff(pairs)
                good = d <= ZOOM_MAX
                side = edge = 0.0
                nzoom += 1
                kind = "zoom"
            if not good or d > worst[0]:
                worst = max(worst, (d, v), key=lambda t: t[0])
            if not good:
                print("FAIL: vblank %d (%s): mean difference %.2f, edge %.1f, sides %.1f" % (v, kind, d, edge, side))
                ok = False
        print("%s: %d play frames and %d zoomed cutscene frames compared (largest difference %.2f at vblank %s)"
              % ("ok" if nplay and nzoom else "FAIL", nplay, nzoom, worst[0], worst[1]))
        ok &= bool(nplay and nzoom)
        print("PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
