#!/usr/bin/env python3
"""Read probe disc 5's QR codes from phone photos (or screen dumps) back to
text, check every checksum, and compare with the expected results.

Original work, MIT licence (part of illbleed-recomp).

Needs Python packages zxing-cpp (Apache-2.0) and Pillow (MIT-CMU), e.g. in a
virtual environment:

  python -m venv qrvenv && qrvenv\\Scripts\\pip install zxing-cpp pillow
  qrvenv\\Scripts\\python tools/dc_timing_probe/qr_decode5.py PHOTO_OR_DIR ... \\
      [--expected tools/dc_timing_probe/results/probe5_expected.txt] [--out results.txt]

Each photo may hold one or more QR codes (photos of the TV, screenshots,
the harness's BMP dumps).  For each QR found:
  * the last line "PCK xxxxxxxx" must equal FNV-1a 32 of everything before
    it (else the photo was misread: retake it);
  * each row's 2-digit checksum (columns 38-39 on screen, " #XY" at the end
    of the line in the QR) is checked the way the disc computes it (over
    non-space characters; the QR collapses runs of spaces, which the
    checksum ignores);
  * the summary page's rows P1-P4 and TOTAL are checked against the other
    pages' PCK values when those pages were read too.
Pages read are written in page order (--out), then diffed against the
expected file's page of the same number (numbers differ on hardware: that is
the point; the diff shows them side by side).
"""
import argparse
import os
import re
import sys

PAGE_RE = re.compile(r"PAGE (\d)/(\d)")


def fnv1a(data, h=0x811C9DC5):
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def row_ck(text):
    """The disc's cksum_ns over a row's first 38 columns: c = c * 31 + ch over
    non-space characters, low byte."""
    c = 0
    for ch in text.encode("latin-1"):
        if ch != 32:
            c = (c * 31 + ch) & 0xFF
    return c


def check_payload(txt):
    """-> (page number or None, lines, list of problems)"""
    probs = []
    raw = txt.encode("latin-1", "replace")
    lines = txt.rstrip("\n").split("\n")
    m = re.fullmatch(r"PCK ([0-9A-F]{8})", lines[-1]) if lines else None
    if not m:
        probs.append("no PCK line (QR cut or misread)")
    else:
        body = raw[: raw.rfind(b"PCK ")]
        if fnv1a(body) != int(m.group(1), 16):
            probs.append(f"PCK mismatch: computed {fnv1a(body):08X}, shown {m.group(1)}")
    page = None
    if lines:
        pm = PAGE_RE.search(lines[0])
        if pm:
            page = int(pm.group(1))
    for ln in lines[1:-1]:
        mm = re.fullmatch(r"(.*) #([0-9A-F]{2})", ln)
        if mm and row_ck(mm.group(1)) != int(mm.group(2), 16):
            probs.append(f"row checksum mismatch: {ln!r}")
    return page, lines, probs


def decode_image(path):
    import zxingcpp
    from PIL import Image, ImageOps
    img = Image.open(path)
    img = ImageOps.exif_transpose(img).convert("L")
    found = []
    # several tries: as is, scaled down (phone photos are large), contrast stretched
    tries = [img]
    if max(img.size) > 2000:
        s = 2000 / max(img.size)
        tries.append(img.resize((int(img.width * s), int(img.height * s))))
    tries.append(ImageOps.autocontrast(img, cutoff=2))
    for t in tries:
        for r in zxingcpp.read_barcodes(t, formats=zxingcpp.BarcodeFormat.QRCode, try_rotate=True,
                                        try_downscale=True):
            raw = r.bytes if hasattr(r, "bytes") else r.text.encode("latin-1", "replace")
            txt = bytes(raw).decode("latin-1")
            if txt not in found:
                found.append(txt)
        if found:
            break
    return found


def parse_expected(path):
    """Expected file: blocks '---- page N ----' followed by the page's QR text
    (as --out writes it); a line starting '==== ' ends a block."""
    pages = {}
    cur = None
    with open(path, encoding="latin-1") as f:
        for ln in f:
            ln = ln.rstrip("\r\n")
            m = re.fullmatch(r"---- page (\d+) ----", ln)
            if m:
                cur = int(m.group(1))
                pages[cur] = []
                continue
            if cur is not None:
                if ln.startswith("==== "):
                    cur = None
                    continue
                s = " ".join(ln.split())
                if s and not s.startswith("PCK "):
                    pages[cur].append(s)
    return pages


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("inputs", nargs="+", help="photos / PNG / BMP files or folders of them")
    ap.add_argument("--expected", help="results/probe5_expected.txt (our runtime's pages)")
    ap.add_argument("--out", help="write the decoded pages here")
    ap.add_argument("--payload-dir", help="also compare with payload_pN.txt files (harness dumps)")
    a = ap.parse_args()
    files = []
    for p in a.inputs:
        if os.path.isdir(p):
            for fn in sorted(os.listdir(p)):
                if fn.lower().endswith((".jpg", ".jpeg", ".png", ".bmp", ".heic", ".webp")):
                    files.append(os.path.join(p, fn))
        else:
            files.append(p)
    pages = {}
    bad = 0
    for fp in files:
        try:
            codes = decode_image(fp)
        except Exception as e:  # unreadable file
            print(f"{fp}: cannot read ({e})")
            bad += 1
            continue
        if not codes:
            print(f"{fp}: no QR code found")
            continue
        for txt in codes:
            page, lines, probs = check_payload(txt)
            tag = f"page {page}" if page else "page ?"
            if probs:
                bad += 1
                print(f"{fp}: {tag}: " + "; ".join(probs))
            else:
                print(f"{fp}: {tag}: OK ({len(txt)} bytes, {lines[-1]})")
                pages.setdefault(page, txt)
            if a.payload_dir and page:
                pp = os.path.join(a.payload_dir, f"payload_p{page}.txt")
                if os.path.exists(pp):
                    with open(pp, "rb") as f:
                        want = f.read().decode("latin-1")
                    print(f"    payload dump: {'identical' if want == txt else 'DIFFERENT'}")
                    if want != txt:
                        bad += 1
    # summary page cross-check
    if 5 in pages:
        sm = {}
        total = None
        for ln in pages[5].split("\n"):
            m = re.match(r"P(\d) .* \d+ ([0-9A-F]{8}) #[0-9A-F]{2}$", ln)
            if m:
                sm[int(m.group(1))] = int(m.group(2), 16)
            m = re.match(r"TOTAL P1-P4 ([0-9A-F]{8})", ln)
            if m:
                total = int(m.group(1), 16)
        if len(sm) == 4 and total is not None:
            t = fnv1a(b"".join(sm[i].to_bytes(4, "little") for i in range(1, 5)))
            print(f"summary: TOTAL {'OK' if t == total else 'MISMATCH (computed %08X)' % t}")
            if t != total:
                bad += 1
        for p, v in sorted(sm.items()):
            if p in pages:
                got = int(pages[p].rstrip("\n").split("\n")[-1][4:], 16)
                print(f"summary: page {p} PCK {'matches' if got == v else 'DIFFERS from'} its QR")
                if got != v:
                    bad += 1
    missing = [p for p in range(1, 7) if p not in pages]
    if missing:
        print("pages not read yet: " + ", ".join(map(str, missing)) + (" (page 6 is optional text)" if missing == [6] else ""))
    if a.out:
        with open(a.out, "w", encoding="latin-1", newline="\n") as f:
            for p in sorted(pages):
                f.write(f"---- page {p} ----\n{pages[p]}")
        print(f"wrote {a.out}")
    if a.expected:
        exp = parse_expected(a.expected)
        for p in sorted(pages):
            got = [ln for ln in pages[p].rstrip("\n").split("\n")[:-1] if ln]
            want = exp.get(p, [])
            print(f"==== page {p}: hardware (left) vs expected (right) ====")
            for i in range(max(len(got), len(want))):
                g = got[i] if i < len(got) else ""
                w = want[i] if i < len(want) else ""
                mark = "  " if g == w else "<>"
                print(f"{mark} {g:<40} | {w}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
