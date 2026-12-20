#!/usr/bin/env python3
"""Read probe disc 6's, 7's, 8's, 9's or 10's QR pages back from a phone video (or photos, or the
harness's screen dumps), check them, decompress the results and compare them
case by case with our runtime's and Flycast's.

Original work, MIT licence (part of the game repository).

Needs zxing-cpp (Apache-2.0) and Pillow (MIT-CMU) in the Python that runs it,
and ffmpeg (LGPL/GPL, run as a separate program) on PATH for videos; without
ffmpeg, OpenCV (cv2, Apache-2.0) is used if installed:

  python -m venv qrvenv && qrvenv\\Scripts\\pip install zxing-cpp pillow
  qrvenv\\Scripts\\python tools/dc_timing_probe/qr_decode6.py VIDEO_OR_IMAGES_OR_DIR ... \\
      [--ours build-dcprobe6/run/raw.bin] [--flycast build-dcprobe6/fly/raw.bin] \\
      [--out results6.bin] [--full]

  --raw FILE            use an already decoded payload (raw.bin) instead of QR input
  --emit-expect FILE    write that payload's hashes as build6.py --expect JSON
  --synth-video OUT.mp4 DIR   (test) make a phone-like video of the BMP
                        dumps in DIR (each page 1 s at 30 fps, scaled,
                        rotated, blurred, noisy)

Discs 7 and 8 use the same format with "D7" / "D7RS" and "D8" / "D8RS" (their
layouts from probe7_gen.py / probe8_gen.py); disc 9 "D9" / "D9RS", disc 10 "DA" /
"DARS" (probe10_fit.py reads disc 10's results).  Disc 8 shows each page for 0.5 s:
videos are read at --fps (default 15) frames per second.

Page format (bytes): "D6", format 1, kind ('R' results, 'X' exception),
page, pages, data length (u16 LE), FNV-1a 32 of the data, the data.  The
pages' data joined: raw length (u32), FNV-1a 32 of the raw payload, LZSS
tokens.  Raw payload: "D6RS", version, cases, result words, dump bytes,
video info, CCR, TMU0 ticks of the run; result words; dumps (a header word
hash index << 16 | block << 8, then the block's bytes).
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
CPU_HZ = 199.5e6


def fnv1a(data, h=0x811C9DC5):
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def lz_decompress(src, n):
    out = bytearray()
    i = 0
    while len(out) < n and i < len(src):
        flags = src[i]
        i += 1
        for bit in range(8):
            if len(out) >= n or i >= len(src):
                break
            if flags >> bit & 1:
                b0, b1 = src[i], src[i + 1]
                i += 2
                off = ((b0 << 4) | (b1 >> 4)) + 1
                ln = (b1 & 15) + 3
                for _ in range(ln):
                    out.append(out[-off])
            else:
                out.append(src[i])
                i += 1
    return bytes(out)


def parse_page(b):
    """-> (kind, page, pages, data) or None if the page is damaged"""
    if len(b) < 12 or b[:2] not in (b"D6", b"D7", b"D8", b"D9", b"DA") or b[2] != 1:
        return None
    n = b[6] | b[7] << 8
    data = b[12:12 + n]
    if len(data) != n or fnv1a(data) != struct.unpack_from("<I", b, 8)[0]:
        return None
    return chr(b[3]), b[4], b[5], data


# ---------------------------------------------------------------------------
# input
# ---------------------------------------------------------------------------
FPS = 15


def video_frames(path, tmp, fps=None):
    fps = fps or FPS
    ff = shutil.which("ffmpeg")
    if ff:
        subprocess.run([ff, "-v", "error", "-i", path, "-vf", f"fps={fps}", os.path.join(tmp, "f%06d.png")],
                       check=True)
        return sorted(os.path.join(tmp, f) for f in os.listdir(tmp) if f.endswith(".png"))
    import cv2  # noqa: F401  (OpenCV fallback)
    cap = cv2.VideoCapture(path)
    src_fps = cap.get(cv2.CAP_PROP_FPS) or 30
    step = max(1, round(src_fps / fps))
    out, k = [], 0
    while True:
        ok, fr = cap.read()
        if not ok:
            break
        if k % step == 0:
            p = os.path.join(tmp, f"f{k:06d}.png")
            cv2.imwrite(p, fr)
            out.append(p)
        k += 1
    return out


def decode_image(path):
    import zxingcpp
    from PIL import Image, ImageOps
    img = ImageOps.exif_transpose(Image.open(path)).convert("L")
    tries = [img]
    if max(img.size) > 1600:
        s = 1600 / max(img.size)
        tries.append(img.resize((int(img.width * s), int(img.height * s))))
    tries.append(ImageOps.autocontrast(img, cutoff=2))
    found = []
    for t in tries:
        for r in zxingcpp.read_barcodes(t, formats=zxingcpp.BarcodeFormat.QRCode, try_rotate=True,
                                        try_downscale=True):
            b = bytes(r.bytes)
            if b not in found:
                found.append(b)
        if any(parse_page(b) for b in found):
            break
    return found


def collect(inputs):
    files, vids = [], []
    for p in inputs:
        if os.path.isdir(p):
            for fn in sorted(os.listdir(p)):
                if fn.lower().endswith((".jpg", ".jpeg", ".png", ".bmp", ".webp")):
                    files.append(os.path.join(p, fn))
                elif fn.lower().endswith((".mp4", ".mov", ".mkv", ".avi", ".m4v", ".webm")):
                    vids.append(os.path.join(p, fn))
        elif p.lower().endswith((".mp4", ".mov", ".mkv", ".avi", ".m4v", ".webm")):
            vids.append(p)
        else:
            files.append(p)
    pages, crash = {}, None
    npages = None
    stats = {"frames": 0, "qr": 0, "bad": 0}

    def take(paths):
        nonlocal crash, npages
        for fp in paths:
            stats["frames"] += 1
            for b in decode_image(fp):
                stats["qr"] += 1
                pg = parse_page(b)
                if not pg:
                    stats["bad"] += 1
                    continue
                kind, page, n, data = pg
                if kind == "X":
                    crash = data
                    continue
                if npages is not None and n != npages:
                    print(f"warning: {fp}: page says {n} pages, others {npages} (two different runs?)")
                npages = n
                pages.setdefault(page, data)

    take(files)
    for v in vids:
        with tempfile.TemporaryDirectory() as tmp:
            fr = video_frames(v, tmp)
            print(f"{v}: {len(fr)} frames extracted")
            take(fr)
    print(f"{stats['frames']} images, {stats['qr']} QR codes read, {stats['bad']} rejected (damaged / torn / "
          f"not disc 6 / 7 / 8 / 9 / 10), {len(pages)} distinct pages" + (f" of {npages}" if npages else ""))
    return pages, npages, crash


def assemble(pages, npages):
    missing = [p + 1 for p in range(npages) if p not in pages]
    if missing:
        print("MISSING pages (1-based): " + ", ".join(map(str, missing)) + " - film longer: every page "
              "repeats every ~" + str(npages) + " s")
        return None
    stream = b"".join(pages[p] for p in range(npages))
    rawlen, rawfnv = struct.unpack_from("<II", stream, 0)
    raw = lz_decompress(stream[8:], rawlen)
    if len(raw) != rawlen or fnv1a(raw) != rawfnv:
        print("decompressed payload FAILS its checksum")
        return None
    print(f"all {npages} pages read; payload {rawlen} bytes, checksum OK")
    return raw


# ---------------------------------------------------------------------------
# the payload
# ---------------------------------------------------------------------------
class Payload:
    def __init__(self, raw):
        magic, ver, ncases, nres, ndump, vid, ccr, ticks = struct.unpack_from("<4s7I", raw, 0)
        if magic == b"D6RS":
            import probe6_gen as gen
        elif magic == b"D7RS":
            import probe7_gen as gen
        elif magic == b"D8RS":
            import probe8_gen as gen
        elif magic == b"D9RS":
            import probe9_gen as gen
        elif magic == b"DARS":
            import probe10_gen as gen
        else:
            raise SystemExit("not a disc 6, 7, 8, 9 or 10 payload")
        self.gen = gen
        self.layout = gen.result_layout()
        self.hashes = gen.ALL_HASHES
        self.version, self.vid, self.ccr, self.ticks = ver, vid, ccr, ticks
        exp = sum(len(r) for _, _, r in self.layout)
        if ncases != len(self.layout) or nres != exp:
            raise SystemExit(f"payload has {ncases} cases / {nres} words; this probe6_gen.py builds "
                             f"{len(self.layout)} / {exp} (a different disc version?)")
        words = struct.unpack_from(f"<{nres}I", raw, 32)
        self.cases = []
        k = 0
        hidx = 0
        for name, area, names in self.layout:
            vals = dict(zip(names, words[k:k + len(names)]))
            hs = []
            for nm in names:
                if nm.endswith("_h0"):
                    lbl = nm[:-3]
                    hs.append((hidx, lbl, [vals[f"{lbl}_h{b}"] for b in range(16)]))
                    hidx += 1
            self.cases.append({"name": name, "area": area, "names": names, "vals": vals,
                               "words": words[k:k + len(names)], "hashes": hs})
            k += len(names)
        self.dumps = {}
        d = raw[32 + 4 * nres: 32 + 4 * nres + ndump]
        i = 0
        while i + 4 <= len(d):
            hdr = struct.unpack_from("<I", d, i)[0]
            idx, blk = hdr >> 16, (hdr >> 8) & 255
            _, _, _, _, rowbytes, rows = self.hashes[idx]
            n = (rowbytes // 4) * (rows // 4)
            self.dumps[(idx, blk)] = d[i + 4:i + 4 + n]
            i += 4 + n

    def expect_json(self):
        out = {}
        for c in self.cases:
            for idx, _, h in c["hashes"]:
                out[str(idx)] = h
        return out


def fmt_cyc(v):
    if v == 0xFFFFFFFF:
        return "TIMEOUT"
    return f"{v / CPU_HZ * 1e6:9.1f}us"


def summary(c):
    v = c["vals"]
    a = c["area"]
    if a == "boot":
        return "  ".join(f"{k}={v[k]:08X}" for k in c["names"][:6])
    if a == "sanity":
        return (f"R b0 {fmt_cyc(v['R_b0'])} b1 {fmt_cyc(v['R_b1'])} b2 {fmt_cyc(v['R_b2'])} ISTERR {v['R_isterr']:X}  "
                + " ".join(f"{n[2:]}={v[n]:X}" for n in c["names"] if n.startswith("R_") and n[2:] not in
                           ("b0", "b1", "b2", "isterr")))
    if a == "arm7":
        win = v["window_cyc"] or 1
        return (f"ARM loop {v['progress'] * CPU_HZ / win:10.0f}/s  FIQs {v['fiqs']:6d}  lastL {v['lastL']:X}  "
                f"cpsr {v['cpsr']:X} alive {v['alive']:X} sh4ops {v['sh4ops']} SCIPD {v['SCIPD']:X}")
    if a == "ch2dma":
        return (f"TA end {fmt_cyc(v['taend'])} DMA end {fmt_cyc(v['dmaend'])} DMATCR2 {v['DMATCR2']:X} "
                f"CHCR2 {v['CHCR2']:X} DMAOR {v['DMAOR']:X} C2DLEN {v['C2DLEN']:X} ISTERR {v['ISTERR']:X}")
    if a == "timing":   # disc 9: vbl_rtc
        s = f"120 vbl: {v['VBL120_cyc']} cyc, {v['VBL120_tmu']} TMU0"
        if v["VBL120_tmu"] not in (0, 0xFFFFFFFF):
            s += f" ({120 * 12.5e6 / v['VBL120_tmu']:.4f} Hz by TMU0 at 12.5 MHz)"
        if v["RTC_vbl"] == 0xFFFFFFFF:
            return s + "; RTC did not tick"
        return s + f"; 1 RTC s: {v['RTC_vbl']} vbl, {v['RTC_cyc']} cyc, {v['RTC_tmu']} TMU0"
    parts = []
    if a == "opb" and "S0_count" in v:   # disc 9: vram_scan
        for k in (0, 1):
            hits = [(v[f"S{k}_a{i}"], v[f"S{k}_v{i}"]) for i in range(64) if v[f"S{k}_a{i}"] != 0xFFFFFFFF]
            parts.append(f"scan{k}: {v[f'S{k}_count']} changed" +
                         (f", first {hits[0][0] & 0xFFFFFF:06X}={hits[0][1]:08X}" if hits else ""))
        parts.append(f"NEXT_OPB {v['TA_NEXT_OPB']:X}")
    for nm in c["names"]:
        if nm.endswith("_wait"):
            parts.append(f"{nm[:-5]} {fmt_cyc(v[nm])}")
        elif nm.endswith("_b2"):
            parts.append(f"{nm[:-3]} {fmt_cyc(v[nm])}")
        elif nm.endswith("_isterr") and v[nm]:
            parts.append(f"{nm} {v[nm]:X}")
    return "  ".join(parts)


def compare(hw, others, full=False):
    """per-case table: the hashes against each reference, timing summary"""
    print(f"\npayload version {hw.version:X}, cable/mode {hw.vid:X}, CCR {hw.ccr:X}, run "
          f"{hw.ticks / 12.5e6:.2f} s; dumps of {len(hw.dumps)} wrong blocks")
    refs = [(n, p) for n, p in others if p]
    head = f"{'#':>3} {'area':8} {'case':24} " + " ".join(f"{n:>8}" for n, _ in refs)
    print(head + "  results")
    tot = {n: [0, 0] for n, _ in refs}
    for i, c in enumerate(hw.cases):
        cols = []
        for n, p in refs:
            oc = p.cases[i]
            if c["hashes"]:
                good = sum(1 for (idx, _, h), (_, _, oh) in zip(c["hashes"], oc["hashes"]) for a, b in zip(h, oh)
                           if a == b)
                alln = 16 * len(c["hashes"])
                tot[n][0] += good
                tot[n][1] += alln
                cols.append(f"{good:3d}/{alln:<4d}")
            elif c["area"] == "boot":
                same = sum(1 for a, b in zip(c["words"], oc["words"]) if a == b)
                cols.append(f"{same:3d}/{len(c['words']):<4d}")
            else:
                cols.append(f"{'-':>8}")
        print(f"{i:3d} {c['area']:8} {c['name'][:24]:24} " + " ".join(cols) + "  " + summary(c))
        if full:
            for k, nm in enumerate(c["names"]):
                row = f"      {nm:16} {c['words'][k]:08X}"
                for n, p in refs:
                    w = p.cases[i]["words"][k]
                    row += f"  {n}:{w:08X}{'' if w == c['words'][k] else ' *'}"
                print(row)
    for n, (g, a) in tot.items():
        print(f"hash blocks equal to {n}: {g}/{a}")


def px_rgb(fmt, b, i):
    """pixel i of a framebuffer row in FB_W_CTRL packmode fmt -> (r, g, b)"""
    if fmt in (0, 1, 2, 3):
        p = b[2 * i] | b[2 * i + 1] << 8
        if fmt == 1:
            return (p >> 11 & 31) * 255 // 31, (p >> 5 & 63) * 255 // 63, (p & 31) * 255 // 31
        if fmt == 2:
            return (p >> 8 & 15) * 17, (p >> 4 & 15) * 17, (p & 15) * 17
        return (p >> 10 & 31) * 255 // 31, (p >> 5 & 31) * 255 // 31, (p & 31) * 255 // 31
    if fmt == 4:
        return b[3 * i + 2], b[3 * i + 1], b[3 * i]
    return b[4 * i + 2], b[4 * i + 1], b[4 * i]


def write_images(p, outdir, prefix):
    """every hash whose 16 blocks were all dumped (DEBUG_DUMP builds) as a PNG"""
    from PIL import Image
    os.makedirs(outdir, exist_ok=True)
    n = 0
    for c in p.cases:
        for idx, lbl, _ in c["hashes"]:
            if not all((idx, b) in p.dumps for b in range(16)):
                continue
            _, _, _, _, rowbytes, rows = p.hashes[idx]
            fmt = p.gen.HASH_FMT[idx]
            bw, bh = rowbytes // 4, rows // 4
            bpp = {0: 2, 1: 2, 2: 2, 3: 2, 4: 3, 5: 4, 6: 4, "yuv": 2}[fmt]
            w = rowbytes // bpp
            img = Image.new("RGB", (w, rows))
            for blk in range(16):
                d = p.dumps[(idx, blk)]
                for y in range(bh):
                    row = d[y * bw:(y + 1) * bw]
                    for x in range(bw // bpp):
                        if fmt == "yuv":
                            v = row[2 * x + 1]
                            rgb = (v, v, v)      # the Y byte (U / V on alternate texels)
                        else:
                            rgb = px_rgb(fmt, row, x)
                        img.putpixel(((blk & 3) * (bw // bpp) + x, (blk >> 2) * bh + y), rgb)
            if w <= 128:
                img = img.resize((w * 4, rows * 4), Image.NEAREST)
            img.save(os.path.join(outdir, f"{prefix}{idx:03d}_{c['name']}_{lbl}.png"))
            n += 1
    print(f"wrote {n} images to {outdir}")


def synth_video(out, src_dir, page_s=1.0):
    """phone-like test video of the harness's QR screen dumps"""
    ff = shutil.which("ffmpeg")
    if not ff:
        raise SystemExit("--synth-video needs ffmpeg")
    imgs = sorted(f for f in os.listdir(src_dir) if f.startswith("scr") and f.endswith("_qr.bmp"))
    if not imgs:
        raise SystemExit("no scr*_qr.bmp in " + src_dir)
    with tempfile.TemporaryDirectory() as tmp:
        lst = os.path.join(tmp, "list.txt")
        with open(lst, "w") as f:
            for rnd in range(2):          # the disc loops: two rounds, starting mid-way
                for fn in (imgs[len(imgs) // 2:] + imgs[:len(imgs) // 2]) if rnd == 0 else imgs:
                    f.write(f"file '{os.path.abspath(os.path.join(src_dir, fn))}'\nduration {page_s}\n")
            f.write(f"file '{os.path.abspath(os.path.join(src_dir, imgs[-1]))}'\n")
        vf = ("scale=1280:960:flags=bilinear,rotate=0.035:fillcolor=gray,"
              "gblur=sigma=1.2,noise=alls=12:allf=t,eq=contrast=0.85:brightness=0.03,fps=30")
        subprocess.run([ff, "-v", "error", "-y", "-f", "concat", "-safe", "0", "-i", lst, "-vf", vf,
                        "-c:v", "libx264", "-crf", "28", "-pix_fmt", "yuv420p", out], check=True)
    print(f"wrote {out} ({len(imgs)} pages, {page_s} s each, 2 rounds, 30 fps)")


def load_raw(path):
    with open(path, "rb") as f:
        return Payload(f.read())


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("inputs", nargs="*", help="video(s), photos, BMP dumps, or folders of them")
    ap.add_argument("--raw", help="a decoded payload (raw.bin) instead of QR input")
    ap.add_argument("--ours", help="our runtime's raw.bin (harness run of the same build)")
    ap.add_argument("--flycast", help="Flycast's raw.bin (flycast_run6.py)")
    ap.add_argument("--out", help="write the decoded raw payload here")
    ap.add_argument("--emit-expect", help="write the payload's hashes as build6.py --expect JSON")
    ap.add_argument("--full", action="store_true", help="every result word")
    ap.add_argument("--images", help="write the dumped render targets as PNGs here (DEBUG_DUMP payloads)")
    ap.add_argument("--synth-video", nargs=2, metavar=("OUT", "DUMP_DIR"))
    ap.add_argument("--fps", type=float, default=15, help="video frames read per second (default 15)")
    ap.add_argument("--page-s", type=float, default=1.0, help="--synth-video: seconds per page (disc 8: 0.5)")
    a = ap.parse_args()
    global FPS
    FPS = a.fps
    if a.synth_video:
        synth_video(*a.synth_video, page_s=a.page_s)
        return 0
    if a.raw:
        with open(a.raw, "rb") as f:
            raw = f.read()
    else:
        if not a.inputs:
            ap.error("no input")
        pages, npages, crash = collect(a.inputs)
        if crash:
            regs = struct.unpack_from("<16I4I4I", crash, 0)
            nm = ["VEC", "EXPEVT", "INTEVT", "TEA", "SPC", "SSR", "PR", "R15"] + [f"R{8 + k}" for k in range(7)]
            print("EXCEPTION page: " + " ".join(f"{n}={v:08X}" for n, v in zip(nm, regs)))
            print(f"  stage {regs[16]} where {regs[17]:X}/{regs[18]:X}  case {regs[20]} op {regs[21]} "
                  f"results at {regs[22]:08X}")
        if not npages:
            print("no disc 6 result pages found")
            return 1
        raw = assemble(pages, npages)
        if raw is None:
            return 1
    if a.out:
        with open(a.out, "wb") as f:
            f.write(raw)
        print(f"wrote {a.out}")
    hw = Payload(raw)
    if a.emit_expect:
        with open(a.emit_expect, "w") as f:
            json.dump(hw.expect_json(), f)
        print(f"wrote {a.emit_expect} ({len(hw.expect_json())} hashes)")
    if a.images:
        write_images(hw, a.images, "")
    others = [("ours", load_raw(a.ours) if a.ours else None), ("flycast", load_raw(a.flycast) if a.flycast else None)]
    compare(hw, others, a.full)
    return 0


if __name__ == "__main__":
    sys.exit(main())
