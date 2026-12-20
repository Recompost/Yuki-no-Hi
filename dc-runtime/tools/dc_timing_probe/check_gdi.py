#!/usr/bin/env python3
"""Check a .gdi the way GD MENU Card Manager (sonik-br, v2.x) reads it, and
print what it will show / write to openMenu's OPENMENU.INI.

Original work, MIT licence (part of illbleed-recomp).  Re-implements the
checks described in these files of github.com/sonik-br/GDMENUCardManager
(src/GDMENUCardManager.Core/):

  Aaru/Images/GDI/Read.cs + Constants.cs   line 1 must be an integer; every
      other line must match
      \\s?(track)\\s+(start)\\s(flags)\\s(2352|2048)\\s(filename)\\s(offset)$
      (a blank line is an error); (file size - offset) % sector size == 0;
      track 1 first; LBA 45000 starts the high-density area
  RegularExpressions.cs GdiRegexp           "\\d+ \\d+ \\d+ \\d+ (track\\d+.\\w+) \\d+$"
      lists the track files that are copied to the SD card
  LegacyRedumpGdiDetector.cs                rejected if no .raw track and
      track 2's LBA == track 1's sector count
  ImageHelper.cs                            IP.BIN = first sector of the
      second data track; Aaru Dreamcast.DecodeIPBin needs "SEGA SEGAKATANA ";
      Vga = peripherals[5] == '1'; strings ASCII, trimmed, cut at NUL
  Manager.cs FillListText                   openMenu product = serial
      without '-', up to the first space

  python -I check_gdi.py path/to/disc.gdi
"""
import os
import re
import struct
import sys

AARU_TRACK = re.compile(r"\s?(?P<track>\d+)\s+(?P<start>\d+)\s(?P<flags>\d)\s(?P<type>2352|2048)"
                        r"\s(?P<filename>.+)\s(?P<offset>\d+)$")
GDI_REGEXP = re.compile(r"\d+ \d+ \d+ \d+ (track\d+.\w+) \d+$", re.I)

# Aaru Decoders/Sega/Dreamcast.cs struct IPBin (sequential, packed)
IP_FIELDS = [("SegaHardwareID", 16), ("maker_id", 16), ("dreamcast_crc", 4), ("spare_space1", 1),
             ("dreamcast_media", 6), ("disc_no", 1), ("disc_no_separator", 1),
             ("disc_total_nos", 1), ("spare_space2", 2), ("region_codes", 8),
             ("peripherals", 7), ("spare_space3", 1), ("product_no", 10),
             ("product_version", 6), ("release_date", 8), ("spare_space4", 8),
             ("boot_filename", 12), ("spare_space5", 4), ("producer", 16),
             ("product_name", 128)]


class GdiError(Exception):
    pass


def _s(b):
    s = b.decode("ascii", "replace").strip()
    i = s.find("\0")
    return s[:i].strip() if i >= 0 else s


def decode_ipbin(sector):
    if len(sector) < 512:
        return None
    ip, o = {}, 0
    for name, n in IP_FIELDS:
        ip[name] = sector[o:o + n]
        o += n
    assert o == 256
    return ip if ip["SegaHardwareID"] == b"SEGA SEGAKATANA " else None


def ip_crc(data):
    n = 0xFFFF
    for b in data:
        n ^= b << 8
        for _ in range(8):
            n = ((n << 1) ^ 0x1021) if n & 0x8000 else (n << 1)
    return n & 0xFFFF


def parse_gdi(path):
    """Aaru GDI Open(): returns tracks [{seq, start, pregap, flags, bps, file, sectors}]."""
    base = os.path.dirname(os.path.abspath(path))
    raw = open(path, "rb").read()
    text = raw.decode("ascii")
    # StreamReader.ReadLine splits on \r\n, \n or \r; a final terminator adds no line
    lines = re.split(r"\r\n|\n|\r", text)
    if lines and lines[-1] == "":
        lines.pop()
    try:
        int(lines[0].strip())
    except ValueError:
        raise GdiError("line 1 is not an integer (Not a correct Dreamcast GDI image)")
    tracks, cur = [], 0
    high = False
    for no, line in enumerate(lines[1:], 2):
        m = AARU_TRACK.search(line)
        if not m:
            raise GdiError(f"Unknown line {line!r} at line {no}")
        fname = m["filename"].replace('\\"', '"').strip('"')
        fpath = os.path.join(base, fname)
        if not os.path.exists(fpath):
            raise GdiError(f"missing track file {fname}")
        t = dict(seq=int(m["track"]), start=int(m["start"]), flags=int(m["flags"]),
                 bps=int(m["type"]), offset=int(m["offset"]), file=fpath, pregap=0)
        if t["start"] < cur:
            raise GdiError(f"track {t['seq']} starts at {t['start']} < {cur} (overlap)")
        if t["start"] > cur:
            if t["start"] == 45000:
                high = True
                cur = t["start"]
            else:
                t["pregap"] = t["start"] - cur
                t["start"] = cur
        size = os.path.getsize(fpath) - t["offset"]
        if size % t["bps"]:
            raise GdiError(f"{fname}: Track size not a multiple of sector size")
        t["sectors"] = size // t["bps"] + t["pregap"]
        cur += t["sectors"]
        t["high"] = high
        t["audio"] = (t["flags"] & 4) == 0
        tracks.append(t)
    for i, t in enumerate(tracks):
        if t["seq"] == 1 and i != 0:
            raise GdiError("Unordered tracks")
    return lines, tracks


def read_user_sector(track, lba):
    """User data of absolute sector lba (Mode 1: skip sync + header)."""
    rel = lba - track["start"] - track["pregap"]
    if track["start"] == 45000:
        rel = lba - 45000
    with open(track["file"], "rb") as f:
        f.seek(track["offset"] + rel * track["bps"] + (16 if track["bps"] == 2352 else 0))
        return f.read(2048)


def track_of(tracks, lba):
    """The data track holding absolute sector lba (as the drive maps FAD =
    lba + 150 to a track), or None."""
    for t in tracks:
        first = t["start"] + t["pregap"]
        if not t["audio"] and first <= lba < first + t["sectors"] - t["pregap"]:
            return t
    return None


def read_abs(tracks, lba):
    t = track_of(tracks, lba)
    if t is None:
        raise GdiError(f"sector {lba} is not in any data track")
    return read_user_sector(t, lba)


def check(path, verbose=True):
    lines, tracks = parse_gdi(path)
    # legacy Redump layout
    by = {t["seq"]: t for t in tracks}
    has_raw = any(t["file"].lower().endswith(".raw") for t in tracks)
    if not has_raw and 1 in by and 2 in by:
        t1_sectors = (os.path.getsize(by[1]["file"])) // by[1]["bps"]
        if by[2]["start"] + by[2]["pregap"] == t1_sectors:
            raise GdiError("legacy Redump GDI layout (rejected by the manager)")
    # companion files the manager copies / its fallback IP.BIN reader uses
    copied = []
    for line in lines[1:]:
        m = GDI_REGEXP.search(line)
        if not m:
            raise GdiError(f"GdiRegexp does not match {line!r}: track file would not be copied")
        copied.append(m.group(1))
    # IP.BIN: second non-audio partition
    data = [t for t in tracks if not t["audio"]]
    if len(data) < 2:
        raise GdiError("fewer than two data tracks")
    ipt = data[1]
    if ipt["start"] != 45000:
        raise GdiError("second data track does not start at LBA 45000")
    sector0 = read_user_sector(ipt, 45000)
    ip = decode_ipbin(sector0)
    if ip is None:
        raise GdiError("IP.BIN not found (no 'SEGA SEGAKATANA ' at track 3 sector 0)")
    if ip["disc_no"][0] == 32 or ip["disc_total_nos"][0] == 32:
        disc = "1/1"
    else:
        disc = f"{chr(ip['disc_no'][0])}/{chr(ip['disc_total_nos'][0])}"
    info = {
        "CRC": _s(ip["dreamcast_crc"]),
        "Disc": disc,
        "Region": _s(ip["region_codes"]),
        "Vga": ip["peripherals"][5] == ord("1"),
        "ProductNumber": _s(ip["product_no"]),
        "Version": _s(ip["product_version"]),
        "ReleaseDate": _s(ip["release_date"]),
        "Name": _s(ip["product_name"]),
        "BootFile": _s(ip["boot_filename"]),
        "Maker": _s(ip["maker_id"]),
        "Media": _s(ip["dreamcast_media"]),
    }
    # extra sanity checks (boot ROM / menus), beyond what the manager enforces
    problems = []
    if info["Maker"] != "SEGA ENTERPRISES":
        problems.append("maker id is not 'SEGA ENTERPRISES' (boot ROM checks it)")
    want_crc = f"{ip_crc(ip['product_no'] + ip['product_version']):04X}"
    if info["CRC"] != want_crc:
        problems.append(f"device-info CRC {info['CRC']} != {want_crc}")
    if info["Media"] != "GD-ROM":
        problems.append("media is not GD-ROM")
    if not (len(info["ReleaseDate"]) == 8 and info["ReleaseDate"].isdigit()):
        problems.append("release date is not YYYYMMDD")
    # openMenu's own disc (boots on the user's console) has "V0.1.0", so only
    # the field shape is checked
    if not re.fullmatch(r"V[0-9.]{5}", info["Version"]):
        problems.append("version is not V + 5 digits/dots")
    if not all(c in "JUE" for c in info["Region"]) or not info["Region"]:
        problems.append("region field is not a subset of JUE")
    if not re.fullmatch(r"[0-9A-F]{7}", _s(ip["peripherals"])):
        problems.append("peripherals is not 7 hex digits")
    if not info["ProductNumber"] or " " in info["ProductNumber"]:
        problems.append("serial empty or contains spaces")
    # boot file present in the ISO9660 root of track 3
    pvd = read_user_sector(ipt, 45016)
    if pvd[1:6] != b"CD001":
        problems.append("no ISO9660 PVD at track 3 sector 16")
    else:
        root_lba, root_len = struct.unpack_from("<I", pvd, 156 + 2)[0], struct.unpack_from("<I", pvd, 156 + 10)[0]
        d = read_abs(tracks, root_lba)[:root_len]
        names, o = [], 0
        while o < len(d) and d[o]:
            n = d[o + 32]
            names.append(d[o + 33:o + 33 + n].decode("ascii", "replace").split(";")[0])
            o += d[o]
        if info["BootFile"] not in names:
            problems.append(f"boot file {info['BootFile']} not in the ISO root {names}")
        else:
            # load it as the boot ROM does: the directory record's absolute
            # LBA (+150 = FAD) and size, read from the drive by FAD
            o = 0
            while o < len(d) and d[o]:
                n = d[o + 32]
                if d[o + 33:o + 33 + n].decode("ascii", "replace").split(";")[0] == info["BootFile"]:
                    lba = struct.unpack_from("<I", d, o + 2)[0]
                    size = struct.unpack_from("<I", d, o + 10)[0]
                    break
                o += d[o]
            nsec = (size + 2047) // 2048
            outside = [lba + k for k in range(nsec) if track_of(tracks, lba + k) is None]
            if size == 0 or outside:
                problems.append(f"boot file extent {lba}+{size} is outside the data tracks")
            else:
                boot = b"".join(read_abs(tracks, lba + k) for k in range(nsec))[:size]
                info["BootLBA"], info["BootSize"], info["BootData"] = lba, size, boot
                info["BootTrack"] = track_of(tracks, lba)["seq"]
    # high-density TOC in the IP.BIN must describe this disc.  Two forms:
    # mastered discs (and our 3-track writer) carry "TOC1" + entries + first/
    # last/lead-out; GD MENU Card Manager's GDromBuilder (openMenu's disc)
    # fills only the entries and leaves 0x100 and first/last/lead-out zero.
    ip16 = b"".join(read_user_sector(ipt, 45000 + k) for k in range(16))
    hd = [t for t in tracks if t["high"]]
    toc = {}
    for t in range(97):
        v = struct.unpack_from("<I", ip16, 0x104 + 4 * t)[0]
        if v != 0xFFFFFFFF:
            toc[t + 3] = ((v & 0xFFFFFF) - 150, (v >> 28) & 0xF)
    want = {t["seq"]: (t["start"] + t["pregap"], 0 if t["audio"] else 4) for t in hd}
    end = hd[-1]["start"] + hd[-1]["sectors"]
    if ip16[0x100:0x104] == b"TOC1":
        leadout = (struct.unpack_from("<I", ip16, 0x290)[0] & 0xFFFFFF) - 150
        info["IpToc"] = ("TOC1", toc, leadout)
        if toc != want:
            problems.append(f"IP.BIN TOC tracks {toc} != disc {want}")
        if leadout != end:
            problems.append(f"IP.BIN TOC lead-out LBA {leadout} != disc end {end}")
    elif ip16[0x100:0x104] == bytes(4) and not any(ip16[0x288:0x294]):
        info["IpToc"] = ("GDromBuilder (no TOC1, no lead-out)", toc, None)
        if toc != want:
            problems.append(f"IP.BIN TOC tracks {toc} != disc {want}")
    else:
        problems.append("IP.BIN has neither a TOC1 table nor GDromBuilder's form at 0x100")
    for a, s in ((0x3704, "For JAPAN,TAIWAN,PHILIPINES."), (0x3724, "For USA and CANADA."),
                 (0x3744, "For EUROPE.")):
        sec = read_user_sector(ipt, 45000 + a // 2048)
        if not sec[a % 2048:].startswith(s.encode()):
            problems.append(f"area string at 0x{a:04X} is not {s!r}")
    openmenu_product = info["ProductNumber"].replace("-", "").split(" ")[0]
    if verbose:
        print(f"{path}: OK for GD MENU Card Manager")
        print(f"  tracks: " + ", ".join(
            f"{t['seq']}@{t['start'] + t['pregap']} {'audio' if t['audio'] else 'data'} "
            f"{t['bps']} x {t['sectors'] - t['pregap']}" for t in tracks))
        print(f"  files copied: {' '.join(copied)}")
        for k in ("Name", "ProductNumber", "Version", "ReleaseDate", "Region", "Vga", "Disc", "CRC"):
            print(f"  {k:14s} {info[k]}")
        if "BootLBA" in info:
            print(f"  boot file      {info['BootFile']} at LBA {info['BootLBA']} (track "
                  f"{info['BootTrack']}), {info['BootSize']} bytes")
        if "IpToc" in info:
            print(f"  IP.BIN TOC     {info['IpToc'][0]}: {info['IpToc'][1]} lead-out {info['IpToc'][2]}")
        print("  OPENMENU.INI: name=%s disc=%s vga=%d region=%s version=%s date=%s product=%s" % (
            info["Name"], info["Disc"], info["Vga"], info["Region"], info["Version"],
            info["ReleaseDate"], openmenu_product))
        for p in problems:
            print("  WARNING:", p)
    if problems:
        raise GdiError("; ".join(problems))
    return info


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    try:
        check(sys.argv[1])
    except GdiError as e:
        sys.exit(f"{sys.argv[1]}: REJECTED: {e}")
