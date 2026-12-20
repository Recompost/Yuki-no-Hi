#!/usr/bin/env python3
"""Dreamcast GD-ROM image writer for homebrew test discs (GDEMU / MODE /
GD MENU Card Manager + openMenu).

Original work, MIT licence (part of illbleed-recomp).

    import dcdisc
    dcdisc.build_gdi(out_dir, first_read_bin,
                     title="ILLBLEED RECOMP TIMING PROBE", product="T0000IRP",
                     ip_template=dcdisc.load_ip_template(None))

Two layouts.  build_gdi_openmenu() (the default in build.py since V1.002)
copies the 5-track layout of the openMenu disc that GD MENU Card Manager
writes, which boots on the user's console; see the comment above it.

build_gdi() writes the older TOSEC-layout 3-track image (V1.000/V1.001,
which reset after the licence screen on the user's console):

    disc.gdi       3 / 1 0 4 2352 track01.bin 0 / 2 450 0 2352 track02.raw 0 /
                   3 45000 4 2352 track03.bin 0          (CRLF line ends)
    track01.bin    low-density Mode 1 data, 300 sectors, small ISO9660 + README
    track02.raw    low-density audio, 302 sectors (4 s) of silence
    track03.bin    high-density Mode 1 data from LBA 45000: IP.BIN in sectors
                   0-15, ISO9660 (absolute LBAs) holding 1ST_READ.BIN

All data sectors are raw 2352-byte Mode 1 (sync, header, EDC, ECC).  The
1ST_READ.BIN is stored unscrambled (GD-ROM boot; a CD-R/CDI boot would need
the scrambled form).

IP.BIN: the 256-byte header is written here; the bootstrap code
(0x100-0x7FFF) is copied at build time from YOUR OWN game disc's IP.BIN
(default <repo>/extracted/IP.BIN, from tools/gdi_extract.py, or
--ip-template <IP.BIN or .gdi>).  Sega's bootstrap is never stored in the
repository; images built this way are for personal use only.
"""
import datetime
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

RAW = 2352
USER = 2048
HD_LBA = 45000          # high-density area (track 3) start, .gdi numbering
T1_SECTORS = 300        # track 1 (low density data), as on pressed GD-ROMs
T2_LBA = 450            # track 2 (audio) after the 150-sector gap (TOSEC style)
T2_SECTORS = 302        # >= 4 s of silence
T3_MIN_SECTORS = 1024   # pad the data track to a plausible size

# ----------------------------------------------------------------------------
# CD-ROM Mode 1 sector: sync, header, EDC, ECC (ECMA-130 annex A/B)
# ----------------------------------------------------------------------------
_ECC_F = [0] * 256
_ECC_B = [0] * 256
_EDC = [0] * 256
for _i in range(256):
    _j = ((_i << 1) ^ (0x11D if _i & 0x80 else 0)) & 0xFF
    _ECC_F[_i] = _j
    _ECC_B[_i ^ _j] = _i
    _e = _i
    for _ in range(8):
        _e = (_e >> 1) ^ (0xD8018001 if _e & 1 else 0)
    _EDC[_i] = _e


def edc(data):
    e = 0
    for b in data:
        e = (e >> 8) ^ _EDC[(e ^ b) & 0xFF]
    return e


def _ecc_block(sec, src, major_count, minor_count, major_mult, minor_inc, dst):
    size = major_count * minor_count
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = sec[src + index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = _ECC_F[a]
        a = _ECC_B[_ECC_F[a] ^ b]
        sec[dst + major] = a
        sec[dst + major + major_count] = a ^ b


def bcd(n):
    return ((n // 10) << 4) | (n % 10)


def mode1_sector(lba, user):
    assert len(user) == USER
    sec = bytearray(RAW)
    sec[0:12] = b"\x00" + b"\xff" * 10 + b"\x00"
    fad = lba + 150
    sec[12] = bcd(fad // (60 * 75))
    sec[13] = bcd((fad // 75) % 60)
    sec[14] = bcd(fad % 75)
    sec[15] = 1
    sec[16:16 + USER] = user
    struct.pack_into("<I", sec, 0x810, edc(sec[0:0x810]))
    _ecc_block(sec, 0xC, 86, 24, 2, 86, 0x81C)           # P parity
    _ecc_block(sec, 0xC, 52, 43, 86, 88, 0x81C + 0xAC)   # Q parity
    return bytes(sec)


def write_data_track(path, first_lba, user_sectors):
    with open(path, "wb") as f:
        for i, u in enumerate(user_sectors):
            f.write(mode1_sector(first_lba + i, u))


# ----------------------------------------------------------------------------
# ISO9660 (level 1, root directory only)
# ----------------------------------------------------------------------------
def _both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def _both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def _dirrec(name, lba, size, is_dir, when, volseq=1):
    n = len(name)
    rec = bytearray(33 + n + (1 if n % 2 == 0 else 0))
    rec[0] = len(rec)
    rec[2:10] = _both32(lba)
    rec[10:18] = _both32(size)
    rec[18:25] = when
    rec[25] = 2 if is_dir else 0
    rec[28:32] = _both16(volseq)
    rec[32] = n
    rec[33:33 + n] = name
    return bytes(rec)


def _pad(s, n, fill=b" "):
    s = s.encode("ascii") if isinstance(s, str) else s
    if len(s) > n:
        raise ValueError(f"{s!r} is longer than {n} bytes")
    return s + fill * (n - len(s))


def build_iso(files, base_lba, first_free, volume_id, app_id="", when=None):
    """files: list of (name, data), names 8.3 upper case.  Sector numbers are
    absolute (base_lba + track-relative).  Returns ({track-relative sector:
    2048 bytes}, track-relative sectors used).  Sectors 0-15 are left to the
    caller."""
    when = when or datetime.datetime(2026, 12, 6, 12, 0, 0)
    rec_time = bytes([when.year - 1900, when.month, when.day, when.hour, when.minute,
                      when.second, 0])
    vd_time = when.strftime("%Y%m%d%H%M%S00").encode("ascii") + b"\x00"
    sectors = {}
    pt_l, pt_m, root = 18, 19, 20
    cur = max(first_free, 21)
    placed = []
    for name, data in files:
        n = (len(data) + USER - 1) // USER
        placed.append((name, cur, data))
        for k in range(max(n, 1)):
            sectors[cur + k] = data[k * USER:(k + 1) * USER].ljust(USER, b"\0")
        cur += max(n, 1)
    total = cur
    d = bytearray()
    d += _dirrec(b"\x00", base_lba + root, USER, True, rec_time)
    d += _dirrec(b"\x01", base_lba + root, USER, True, rec_time)
    for name, lba, data in sorted(placed):
        d += _dirrec((name + ";1").encode("ascii"), base_lba + lba, len(data), False, rec_time)
    assert len(d) <= USER
    sectors[root] = bytes(d).ljust(USER, b"\0")
    ptl = bytes([1, 0]) + struct.pack("<I", base_lba + root) + struct.pack("<H", 1) + b"\0\0"
    ptm = bytes([1, 0]) + struct.pack(">I", base_lba + root) + struct.pack(">H", 1) + b"\0\0"
    sectors[pt_l] = ptl.ljust(USER, b"\0")
    sectors[pt_m] = ptm.ljust(USER, b"\0")
    pvd = bytearray(USER)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = _pad("", 32)
    pvd[40:72] = _pad(volume_id, 32)
    pvd[80:88] = _both32(base_lba + total)
    pvd[120:124] = _both16(1)
    pvd[124:128] = _both16(1)
    pvd[128:132] = _both16(USER)
    pvd[132:140] = _both32(len(ptl))
    pvd[140:144] = struct.pack("<I", base_lba + pt_l)
    pvd[148:152] = struct.pack(">I", base_lba + pt_m)
    pvd[156:190] = _dirrec(b"\x00", base_lba + root, USER, True, rec_time)
    pvd[190:318] = _pad(volume_id, 128)
    pvd[318:446] = _pad("", 128)
    pvd[446:574] = _pad("", 128)
    pvd[574:702] = _pad(app_id[:128], 128)
    pvd[702:739] = _pad("", 37)
    pvd[739:776] = _pad("", 37)
    pvd[776:813] = _pad("", 37)
    pvd[813:830] = vd_time
    pvd[830:847] = vd_time
    pvd[847:864] = b"0000000000000000\x00"
    pvd[864:881] = b"0000000000000000\x00"
    pvd[881] = 1
    sectors[16] = bytes(pvd)
    term = bytearray(USER)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1
    sectors[17] = bytes(term)
    return sectors, total


# ----------------------------------------------------------------------------
# IP.BIN
# ----------------------------------------------------------------------------
def ip_crc(data):
    """Device-info CRC over product number + version (16 bytes), as the Sega
    IP.BIN format and makeip compute it."""
    n = 0xFFFF
    for b in data:
        n ^= b << 8
        for _ in range(8):
            n = ((n << 1) ^ 0x1021) if n & 0x8000 else (n << 1)
    return n & 0xFFFF


# Area-protection strings the bootstrap prints/compares, one per area symbol
# (J, U, E).  Each is preceded by the bytes 0e a0 09 00 in every retail IP.BIN.
AREA_TEXT = {0x3704: "For JAPAN,TAIWAN,PHILIPINES.",
             0x3724: "For USA and CANADA.",
             0x3744: "For EUROPE."}

# Peripheral field: hex digits.  0xE000F10 = Windows CE off, VGA box OK
# (0x10), standard buttons (start, A, B, X, Y, D-pad: 0xF00), analog etc.
# (0xE000000); the field's 6th character ('1') is what GD MENU Card
# Manager / openMenu read as "VGA".
PERIPHERALS_VGA = "E000F10"


def make_ip(template, *, title, product, version="V1.000", date=None,
            company="HOMEBREW", area="JUE", peripherals=PERIPHERALS_VGA,
            boot_file="1ST_READ.BIN"):
    """Return a 32 KB IP.BIN: header built here, bootstrap from template.

    product: up to 10 characters (the "serial" menus show); title: up to 128.
    area "JUE" = region free (the bootstrap's area strings are set to match).
    """
    if len(template) < 0x8000 or not template.startswith(b"SEGA SEGAKATANA"):
        raise SystemExit("IP.BIN template does not look like a Dreamcast IP.BIN")
    date = date or datetime.date.today().strftime("%Y%m%d")
    if not (len(date) == 8 and date.isdigit()):
        raise ValueError("date must be YYYYMMDD")
    if not (len(version) == 6 and version[0] == "V"):
        raise ValueError("version must look like V1.000")
    ip = bytearray(template[:0x8000])
    crc = ip_crc(_pad(product, 10) + _pad(version, 6))
    hdr = (_pad("SEGA SEGAKATANA", 16) + _pad("SEGA ENTERPRISES", 16)
           + _pad(f"{crc:04X} GD-ROM1/1", 16)
           + _pad(area, 8)
           + _pad(peripherals, 8)
           + _pad(product, 10) + _pad(version, 6)
           + _pad(date, 16)
           + _pad(boot_file, 16)
           + _pad(company, 16)
           + _pad(title, 128))
    assert len(hdr) == 0x100
    ip[0:0x100] = hdr
    for off, text in AREA_TEXT.items():
        if ip[off - 4:off] != b"\x0e\xa0\x09\x00":
            raise SystemExit(f"unexpected IP.BIN bootstrap layout at 0x{off - 4:04X}")
        ip[off:off + 28] = _pad(text, 28)
    return bytes(ip)


def set_ip_toc(ip, hd_tracks, leadout_lba):
    """Write the high-density area TOC that mastered GD-ROM IP.BINs carry at
    0x100 (and GDI builders update): "TOC1", then 97 entries for tracks
    3..99 (FAD 24-bit LE + (ctrl << 4 | adr 1), unused = FFFFFFFF), first
    track, last track, lead-out FAD.  hd_tracks: [(track_no, lba, ctrl)].
    Verified against Illbleed's IP.BIN: track 3 at FAD 45150 type 0x41,
    lead-out FAD 549300 = 45150 + its 504150 track-3 sectors."""
    ip = bytearray(ip)
    ip[0x100:0x104] = b"TOC1"
    for t in range(97):
        struct.pack_into("<I", ip, 0x104 + 4 * t, 0xFFFFFFFF)
    for no, lba, ctrl in hd_tracks:
        struct.pack_into("<I", ip, 0x104 + 4 * (no - 3), ((ctrl << 4 | 1) << 24) | (lba + 150))
    first, last = hd_tracks[0], hd_tracks[-1]
    struct.pack_into("<I", ip, 0x288, ((first[2] << 4 | 1) << 24) | (first[0] << 16))
    struct.pack_into("<I", ip, 0x28C, ((last[2] << 4 | 1) << 24) | (last[0] << 16))
    struct.pack_into("<I", ip, 0x290, ((last[2] << 4 | 1) << 24) | (leadout_lba + 150))
    return bytes(ip)


def read_ip_toc(ip):
    """-> (entries [(track_no, lba, ctrl)], first, last, leadout_lba) or None."""
    if ip[0x100:0x104] != b"TOC1":
        return None
    ents = []
    for t in range(97):
        v = struct.unpack_from("<I", ip, 0x104 + 4 * t)[0]
        if v != 0xFFFFFFFF:
            ents.append((t + 3, (v & 0xFFFFFF) - 150, (v >> 28) & 0xF))
    first = (struct.unpack_from("<I", ip, 0x288)[0] >> 16) & 0xFF
    last = (struct.unpack_from("<I", ip, 0x28C)[0] >> 16) & 0xFF
    leadout = (struct.unpack_from("<I", ip, 0x290)[0] & 0xFFFFFF) - 150
    return ents, first, last, leadout


def read_ip_from_gdi(gdi_path):
    """First 16 user sectors of the LBA-45000 data track (opened read-only)."""
    base = os.path.dirname(os.path.abspath(gdi_path))
    with open(gdi_path, "r", encoding="utf-8", errors="replace") as f:
        lines = [l.strip() for l in f if l.strip()]
    for line in lines[1:]:
        if '"' in line:
            pre, fname, post = line.split('"')
            num, lba, ttype, size = pre.split()
        else:
            num, lba, ttype, size, fname, _ = line.split()
        if int(lba) == HD_LBA and int(ttype) == 4:   # .bin (2352) or .iso (2048)
            size = int(size)
            skip = 16 if size == RAW else 0
            out = bytearray()
            with open(os.path.join(base, fname), "rb") as t:
                for s in range(16):
                    t.seek(s * size + skip)
                    out += t.read(USER)
            return bytes(out)
    raise SystemExit(f"{gdi_path}: no data track at LBA {HD_LBA}")


def load_ip_template(path):
    if path:
        if path.lower().endswith(".gdi"):
            return read_ip_from_gdi(path)
        with open(path, "rb") as f:
            return f.read()
    cand = os.path.join(REPO, "extracted", "IP.BIN")
    if os.path.exists(cand):
        with open(cand, "rb") as f:
            return f.read()
    raise SystemExit("no IP.BIN template: run tools/gdi_extract.py on your own disc image, "
                     "or pass --ip-template <your IP.BIN or .gdi>")


# ----------------------------------------------------------------------------
# Whole disc
# ----------------------------------------------------------------------------
def build_gdi(out_dir, first_read, *, ip, volume_id, readme_text,
              extra_files=()):
    """Write disc.gdi + track01.bin + track02.raw + track03.bin to out_dir.

    first_read: 1ST_READ.BIN bytes (loaded at 0x8C010000).  ip: 32 KB from
    make_ip().  extra_files: more (NAME.EXT, bytes) for the track 3 ISO.
    The IP.BIN's high-density TOC is rewritten to match this disc.
    Returns (track 3 sector count, the IP.BIN as written)."""
    os.makedirs(out_dir, exist_ok=True)
    assert len(ip) == 0x8000
    iso, used = build_iso([("1ST_READ.BIN", first_read)] + list(extra_files),
                          HD_LBA, 21, volume_id, app_id=volume_id)
    total = max(used, T3_MIN_SECTORS)
    ip = set_ip_toc(ip, [(3, HD_LBA, 4)], HD_LBA + total)
    for s in range(16):
        iso[s] = ip[s * USER:(s + 1) * USER]
    write_data_track(os.path.join(out_dir, "track03.bin"), HD_LBA,
                     [iso.get(s, bytes(USER)) for s in range(total)])

    iso1, _ = build_iso([("README.TXT", readme_text)], 0, 21, volume_id[:24] + "_LD")
    write_data_track(os.path.join(out_dir, "track01.bin"), 0,
                     [iso1.get(s, bytes(USER)) for s in range(T1_SECTORS)])

    with open(os.path.join(out_dir, "track02.raw"), "wb") as f:
        f.write(bytes(RAW * T2_SECTORS))

    with open(os.path.join(out_dir, "disc.gdi"), "w", newline="\r\n") as f:
        f.write("3\n")
        f.write(f"1 0 4 {RAW} track01.bin 0\n")
        f.write(f"2 {T2_LBA} 0 {RAW} track02.raw 0\n")
        f.write(f"3 {HD_LBA} 4 {RAW} track03.bin 0\n")
    return total, ip


# ----------------------------------------------------------------------------
# openMenu-style 5-track layout (what GD MENU Card Manager writes for the
# openMenu disc, which boots on the user's GDEMU-type drive)
# ----------------------------------------------------------------------------
# The layout rules, read from GDMENUCardManager's
# src/GDMENUCardManager.Core/DiscUtils/GDROM/GDromBuilder.cs (GPL-3; only the
# rules are reimplemented here, no code is copied) and checked against the
# openMenu disc on the user's SD card:
#
#   * the ISO9660 is built for the whole high-density area, LBA 45000-549150
#     (GD_START_LBA / GD_END_LBA), with absolute sector numbers; volume space
#     size = 549150 - 45000 = 504150
#   * the boot file named in the IP.BIN goes LAST, at 549150 - 150 - its
#     sector count (LastFileStartSector), so it ends 150 sectors before the
#     end of the area; other files are packed before it
#   * the "header" extents (IP.BIN 0-15, PVD 16, terminator 17, L and M path
#     tables 18-19, directories 20...) form track 3 at 45000, truncated to just
#     those sectors (TruncateData)
#   * an audio track (here one silent sector) sits 150 sectors before the
#     first file; the last data track (track05.iso) starts at the first file
#     and runs to 549150, so it ends with 150 zero sectors
#   * cooked 2048-byte data tracks (.iso), 2352-byte audio (.raw)
#   * the IP.BIN TOC is not rewritten as a "TOC1" table: UpdateIPBIN only
#     fills the 97 track entries at 0x104 (FAD + (type << 4 | 1), unused
#     0xFFFFFFFF) of a template whose 0x100 magic and first/last/lead-out
#     words are zero
#   * track01.iso: a small cooked ISO9660 at LBA 0 (16 empty sectors, PVD,
#     terminator, path tables, root, files), track02.raw: one silent sector at
#     LBA 450
#   * disc.gdi: LF line ends
GD_END_LBA = 549150
OM_TRAILER = 150
OM_GAP = 150


def build_iso_gdrom(files, boot_name, volume_id, when=None):
    """GDromBuilder-style ISO9660 over the high-density area.

    files: [(NAME.EXT, bytes)], must include boot_name (placed last).
    Returns (header {rel sector: 2048 bytes} for sectors 16..20,
    {absolute LBA: 2048 bytes} of file data, first file LBA)."""
    when = when or datetime.datetime(2026, 12, 6, 12, 0, 0)
    boot = [f for f in files if f[0] == boot_name]
    if len(boot) != 1:
        raise ValueError(f"{boot_name} must be in the file list once")
    others = [f for f in files if f[0] != boot_name]
    nsec = lambda d: max((len(d) + USER - 1) // USER, 1)   # noqa: E731
    boot_lba = GD_END_LBA - OM_TRAILER - nsec(boot[0][1])
    first = boot_lba - sum(nsec(d) for _, d in others)
    placed, cur = [], first
    for name, data in others + boot:
        placed.append((name, cur, data))
        cur += nsec(data)
    assert cur == GD_END_LBA - OM_TRAILER
    hdr = _iso_headers(placed, HD_LBA, GD_END_LBA - HD_LBA, volume_id, when)
    data = {}
    for _, lba, d in placed:
        for k in range(nsec(d)):
            data[lba + k] = d[k * USER:(k + 1) * USER].ljust(USER, b"\0")
    return hdr, data, first


def _iso_headers(placed, base_lba, space, volume_id, when):
    """PVD, terminator, path tables and root directory at track-relative
    sectors 16-20, as DiscUtils' CDBuilder lays them out.  placed: [(name,
    absolute lba, data)]; base_lba: the track's first LBA; space: volume
    space size field."""
    rec_time = bytes([when.year - 1900, when.month, when.day, when.hour, when.minute,
                      when.second, 0])
    vd_time = when.strftime("%Y%m%d%H%M%S00").encode("ascii") + b"\x00"
    root = base_lba + 20
    # DiscUtils writes volume sequence number 0 in directory sectors (1 only
    # in the PVD's root record); openMenu's disc has exactly that
    d = bytearray()
    d += _dirrec(b"\x00", root, USER, True, rec_time, volseq=0)
    d += _dirrec(b"\x01", root, USER, True, rec_time, volseq=0)
    for name, lba, data in placed:
        d += _dirrec((name + ";1").encode("ascii"), lba, len(data), False, rec_time, volseq=0)
    assert len(d) <= USER
    ptl = bytes([1, 0]) + struct.pack("<I", root) + struct.pack("<H", 1) + b"\0\0"
    ptm = bytes([1, 0]) + struct.pack(">I", root) + struct.pack(">H", 1) + b"\0\0"
    pvd = bytearray(USER)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = _pad("", 32)
    pvd[40:72] = _pad(volume_id, 32)
    pvd[80:88] = _both32(space)
    pvd[120:124] = _both16(1)
    pvd[124:128] = _both16(1)
    pvd[128:132] = _both16(USER)
    pvd[132:140] = _both32(len(ptl))
    pvd[140:144] = struct.pack("<I", base_lba + 18)
    pvd[148:152] = struct.pack(">I", base_lba + 19)
    pvd[156:190] = _dirrec(b"\x00", root, USER, True, rec_time)
    pvd[190:813] = b" " * (813 - 190)        # set, publisher, preparer, app, 3 file ids
    pvd[813:830] = vd_time                   # creation
    pvd[830:847] = vd_time                   # modification
    pvd[847:864] = b"0000000000000000\x00"   # expiration
    pvd[864:881] = vd_time                   # effective
    pvd[881] = 1
    term = bytearray(USER)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1
    return {16: bytes(pvd), 17: bytes(term), 18: ptl.ljust(USER, b"\0"),
            19: ptm.ljust(USER, b"\0"), 20: bytes(d).ljust(USER, b"\0")}


def set_ip_toc_openmenu(ip, tracks):
    """GDromBuilder.UpdateIPBIN on openMenu's template: 0x100 and the
    first/last/lead-out words zero, entries at 0x104 for tracks 3.. =
    FAD + ((type << 4 | 1) << 24), the rest 0xFFFFFFFF.
    tracks: [(lba, type 4 data / 0 audio)] for tracks 3, 4, ..."""
    ip = bytearray(ip)
    ip[0x100:0x104] = bytes(4)
    for t in range(97):
        v = 0xFFFFFFFF
        if t < len(tracks):
            lba, typ = tracks[t]
            v = (((typ << 4) | 1) << 24) | (lba + 150)
        struct.pack_into("<I", ip, 0x104 + 4 * t, v)
    ip[0x288:0x300] = bytes(0x300 - 0x288)
    return bytes(ip)


def build_gdi_openmenu(out_dir, first_read, *, ip, volume_id, readme_text,
                       extra_files=(), boot_name="1ST_READ.BIN", when=None):
    """Write disc.gdi + track01.iso .. track05.iso (openMenu's layout).

    Returns a dict: track LBAs and sector counts, boot file LBA, the IP.BIN
    as written."""
    os.makedirs(out_dir, exist_ok=True)
    assert len(ip) == 0x8000
    hdr, data, first = build_iso_gdrom([(boot_name, first_read)] + list(extra_files),
                                       boot_name, volume_id, when)
    t5_lba = first
    t4_lba = t5_lba - OM_GAP - 1
    ip = set_ip_toc_openmenu(ip, [(HD_LBA, 4), (t4_lba, 0), (t5_lba, 4)])
    t3 = [ip[s * USER:(s + 1) * USER] for s in range(16)] + [hdr[s] for s in range(16, 21)]
    with open(os.path.join(out_dir, "track03.iso"), "wb") as f:
        f.write(b"".join(t3))
    with open(os.path.join(out_dir, "track05.iso"), "wb") as f:
        for lba in range(t5_lba, GD_END_LBA):
            f.write(data.get(lba, bytes(USER)))
    for name in ("track02.raw", "track04.raw"):
        with open(os.path.join(out_dir, name), "wb") as f:
            f.write(bytes(RAW))
    # track 1: cooked ISO, files from sector 21, sector numbers from LBA 0
    nsec = lambda d: max((len(d) + USER - 1) // USER, 1)   # noqa: E731
    files1, cur = [], 21
    for name, d in [("README.TXT", readme_text)]:
        files1.append((name, cur, d))
        cur += nsec(d)
    h1 = _iso_headers(files1, 0, cur, volume_id, when or datetime.datetime(2026, 12, 6, 12, 0, 0))
    t1 = [bytes(USER)] * 16 + [h1[s] for s in range(16, 21)]
    for _, lba, d in files1:
        t1 += [d[k * USER:(k + 1) * USER].ljust(USER, b"\0") for k in range(nsec(d))]
    with open(os.path.join(out_dir, "track01.iso"), "wb") as f:
        f.write(b"".join(t1))
    with open(os.path.join(out_dir, "disc.gdi"), "w", newline="\n") as f:
        f.write("5\n")
        f.write(f"1 0 4 {USER} track01.iso 0\n")
        f.write(f"2 {T2_LBA} 0 {RAW} track02.raw 0\n")
        f.write(f"3 {HD_LBA} 4 {USER} track03.iso 0\n")
        f.write(f"4 {t4_lba} 0 {RAW} track04.raw 0\n")
        f.write(f"5 {t5_lba} 4 {USER} track05.iso 0\n")
    return {"t3_sectors": len(t3), "t4_lba": t4_lba, "t5_lba": t5_lba,
            "t5_sectors": GD_END_LBA - t5_lba,
            "boot_lba": GD_END_LBA - OM_TRAILER - nsec(first_read), "ip": ip}
