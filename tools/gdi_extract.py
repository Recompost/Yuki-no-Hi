#!/usr/bin/env python3
"""Extract a Dreamcast GD-ROM image (.gdi + raw 2352-byte tracks).

Outputs:
  <out>/IP.BIN          - 32 KiB bootstrap (first 16 sectors of the high-density data track)
  <out>/files/...       - ISO9660 filesystem contents
  <out>/tracks/*.raw    - audio tracks as raw 16-bit LE stereo PCM (and .wav copies)
  <out>/manifest.json   - file list with LBA, size, sha1
  <out>/disc_image.txt  - the .gdi's absolute path, UTF-8 (the game's default disc for
                          <out>/files/1ST_READ.BIN; local, never committed)

Usage: python -I gdi_extract.py <game.gdi> <out_dir> [only_glob]
  only_glob limits extracted files, e.g. "1ST_READ.BIN"
"""
import fnmatch
import hashlib
import json
import os
import struct
import sys
import wave

SECTOR_RAW = 2352
USER = 2048


class Track:
    def __init__(self, num, lba, ttype, sector_size, path, offset):
        self.num, self.lba, self.ttype = num, lba, ttype
        self.sector_size, self.path, self.offset = sector_size, path, offset
        self.nsectors = (os.path.getsize(path) - offset) // sector_size
        self.f = open(path, "rb") if ttype == 4 else None

    @property
    def is_data(self):
        return self.ttype == 4

    def user_header_skip(self):
        if self.sector_size == 2352:
            return 16  # sync(12) + header(4), MODE1
        if self.sector_size == 2336:
            return 8
        return 0


def parse_gdi(path):
    base = os.path.dirname(os.path.abspath(path))
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        lines = [l.strip() for l in f if l.strip()]
    count = int(lines[0])
    tracks = []
    for line in lines[1 : 1 + count]:
        # num lba type size "file name" offset
        if '"' in line:
            pre, fname, post = line.split('"')
            num, lba, ttype, size = pre.split()
            offset = post.split()[0] if post.split() else "0"
        else:
            num, lba, ttype, size, fname, offset = line.split()
        tracks.append(Track(int(num), int(lba), int(ttype), int(size),
                            os.path.join(base, fname), int(offset)))
    return tracks


class Disc:
    def __init__(self, tracks):
        self.tracks = tracks

    def track_for(self, lba):
        best = None
        for t in self.tracks:
            if t.is_data and t.lba <= lba < t.lba + t.nsectors:
                best = t
        return best

    def read(self, lba, count=1):
        out = bytearray()
        for i in range(count):
            t = self.track_for(lba + i)
            if t is None:
                raise ValueError(f"LBA {lba + i} not in any data track")
            t.f.seek(t.offset + (lba + i - t.lba) * t.sector_size + t.user_header_skip())
            out += t.f.read(USER)
        return bytes(out)


def both_endian32(b, off):
    return struct.unpack_from("<I", b, off)[0]


def walk_dir(disc, extent, size, rel, entries):
    data = disc.read(extent, (size + USER - 1) // USER)
    pos = 0
    while pos < size:
        ln = data[pos]
        if ln == 0:  # padding up to next sector
            pos = (pos // USER + 1) * USER
            continue
        rec = data[pos : pos + ln]
        ext = both_endian32(rec, 2)
        dlen = both_endian32(rec, 10)
        flags = rec[25]
        nlen = rec[32]
        name = rec[33 : 33 + nlen]
        pos += ln
        if name in (b"\x00", b"\x01"):
            continue
        name = name.decode("ascii", "replace").split(";")[0]
        path = f"{rel}/{name}" if rel else name
        if flags & 2:
            walk_dir(disc, ext, dlen, path, entries)
        else:
            entries.append((path, ext, dlen))


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        sys.exit(1)
    gdi, out = sys.argv[1], sys.argv[2]
    only = sys.argv[3] if len(sys.argv) == 4 else None
    tracks = parse_gdi(gdi)
    disc = Disc(tracks)
    os.makedirs(out, exist_ok=True)

    hd = [t for t in tracks if t.is_data and t.lba >= 45000][0]
    ip = disc.read(hd.lba, 16)
    with open(os.path.join(out, "IP.BIN"), "wb") as f:
        f.write(ip)
    meta = {
        "hardware_id": ip[0x00:0x10].decode("ascii", "replace").strip(),
        "maker_id": ip[0x10:0x20].decode("ascii", "replace").strip(),
        "device_info": ip[0x20:0x30].decode("ascii", "replace").strip(),
        "area": ip[0x30:0x38].decode("ascii", "replace").strip(),
        "product_no": ip[0x40:0x4A].decode("ascii", "replace").strip(),
        "version": ip[0x4A:0x50].decode("ascii", "replace").strip(),
        "release_date": ip[0x50:0x60].decode("ascii", "replace").strip(),
        "boot_file": ip[0x60:0x70].decode("ascii", "replace").strip(),
        "company": ip[0x70:0x80].decode("ascii", "replace").strip(),
        "title": ip[0x80:0x100].decode("ascii", "replace").strip(),
    }

    pvd = disc.read(hd.lba + 16)
    assert pvd[1:6] == b"CD001", "No ISO9660 PVD found"
    root = pvd[156:156 + 34]
    entries = []
    walk_dir(disc, both_endian32(root, 2), both_endian32(root, 10), "", entries)

    files_dir = os.path.join(out, "files")
    manifest = []
    if only:
        entries = [e for e in entries if fnmatch.fnmatch(e[0].upper(), only.upper())]
    for path, ext, size in sorted(entries, key=lambda e: e[1]):
        dst = os.path.join(files_dir, *path.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        h = hashlib.sha1()
        remaining, lba = size, ext
        with open(dst, "wb") as f:
            while remaining > 0:
                n = min(512, (remaining + USER - 1) // USER)
                chunk = disc.read(lba, n)[:remaining]
                f.write(chunk)
                h.update(chunk)
                remaining -= len(chunk)
                lba += n
        manifest.append({"path": path, "lba": ext, "size": size, "sha1": h.hexdigest()})
        print(f"{ext:8d} {size:12d} {path}")

    tdir = os.path.join(out, "tracks")
    os.makedirs(tdir, exist_ok=True)
    for t in tracks:
        if t.is_data:
            continue
        with open(t.path, "rb") as src:
            src.seek(t.offset)
            pcm = src.read()
        wp = os.path.join(tdir, f"track{t.num:02d}.wav")
        with wave.open(wp, "wb") as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(44100)
            w.writeframes(pcm)

    with open(os.path.join(out, "manifest.json"), "w") as f:
        json.dump({"ip": meta, "files": manifest}, f, indent=2)
    # the image the files came from: the game finds its disc here when it is
    # started with <out>/files/1ST_READ.BIN and no .gdi (hle_find_disc)
    # UTF-8 without a BOM, as tools/setup writes it and the runtime reads it
    # (hle_find_disc -> discimg_fopen): not the ANSI code page
    with open(os.path.join(out, "disc_image.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write(os.path.abspath(gdi) + "\n")
    print(json.dumps(meta, indent=2))
    print(f"{len(manifest)} files extracted to {files_dir}")


if __name__ == "__main__":
    main()
