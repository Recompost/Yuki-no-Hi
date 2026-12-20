#!/usr/bin/env python3
"""Survey the content of Dreamcast GD-ROM images (written for D2's four discs).

Reads each disc's ISO9660 file system straight from its .gdi tracks (read only,
nothing is extracted) and prints, per disc and across discs:

  files   - file counts and sizes per extension; files identical on every disc;
  code    - per file, the SH-4 epilogue pair `lds.l @r15+,pr; rts` (26 4F 0B 00,
            2-byte aligned) and the prologue `sts.l pr,@-r15` (22 4F); any file
            other than the boot file with an epilogue pair is listed (a data file
            holding SH-4 code would show tens of them; random data almost never
            has one). Files starting with an "SDRV" header (AICA ARM7 drivers)
            are listed with their ARM vector table check;
  media   - Sofdec .SFD (demuxed: video size, frame-rate code, pictures and
            I/P/B counts, duration, the ADX header of the audio stream), raw
            MPEG-1 .M1V (sequence header, pictures), .AFS archives (ADX entry
            kinds: channels, rate, encoding, header version, looped or not).

Only counts and header parameters are printed: no game data. Output is plain
text; --json <file> also writes everything as JSON.

Usage: python -I tools/d2_content_survey.py <disc.gdi> [<disc.gdi> ...]
           [--only files,code,media] [--json out.json]

Runs at whatever priority it is started with; the full scan of D2's four discs
reads about 3.8 GB (a minute or two per disc).
"""
import collections
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gdi_extract  # noqa: E402  (same folder: the .gdi reader and ISO9660 walk)

USER = 2048
EPILOGUE = b"\x26\x4f\x0b\x00"   # lds.l @r15+,pr ; rts
PROLOGUE = b"\x22\x4f"           # sts.l pr,@-r15
MPEG1_FPS = {1: "23.976", 2: "24", 3: "25", 4: "29.97", 5: "30", 6: "50", 7: "59.94", 8: "60"}


def list_files(disc):
    tracks = disc.tracks
    hd = [t for t in tracks if t.is_data and t.lba >= 45000][0]
    pvd = disc.read(hd.lba + 16)
    assert pvd[1:6] == b"CD001", "no ISO9660 volume descriptor"
    root = pvd[156:156 + 34]
    entries = []
    gdi_extract.walk_dir(disc, gdi_extract.both_endian32(root, 2), gdi_extract.both_endian32(root, 10), "", entries)
    return sorted(entries, key=lambda e: e[1])


def read_file(disc, lba, size, limit=None):
    n = size if limit is None else min(size, limit)
    out = bytearray()
    while len(out) < n:
        k = min(512, (n - len(out) + USER - 1) // USER)
        out += disc.read(lba, k)
        lba += k
    return bytes(out[:n])


def count_aligned(b, pat):
    n, i = 0, b.find(pat)
    while i >= 0:
        if i % 2 == 0:
            n += 1
        i = b.find(pat, i + 1)
    return n


def adx_header(b, o=0):
    if len(b) < o + 0x20 or b[o] != 0x80 or b[o + 1] != 0:
        return None
    off = struct.unpack_from(">H", b, o + 2)[0]
    enc, bs, bits, ch = b[o + 4], b[o + 5], b[o + 6], b[o + 7]
    rate, samples = struct.unpack_from(">II", b, o + 8)
    ver, flags = b[o + 0x12], b[o + 0x13]
    loop = None
    if ver == 3 and off >= 0x2C:
        loop = struct.unpack_from(">I", b, o + 0x18)[0]
    elif ver == 4 and off >= 0x38:
        loop = struct.unpack_from(">I", b, o + 0x24)[0]
    return {"enc": enc, "block": bs, "bits": bits, "ch": ch, "rate": rate, "samples": samples,
            "secs": round(samples / rate, 1) if rate else 0, "ver": ver, "flags": flags, "looped": bool(loop)}


def seq_header(v, i):
    w = (v[i + 4] << 4) | (v[i + 5] >> 4)
    h = ((v[i + 5] & 15) << 8) | v[i + 6]
    return {"w": w, "h": h, "pel_aspect_code": v[i + 7] >> 4, "fps": MPEG1_FPS.get(v[i + 7] & 15, v[i + 7] & 15),
            "bitrate_kbps": ((v[i + 8] << 10) | (v[i + 9] << 2) | (v[i + 10] >> 6)) * 400 // 1000}


def picture_stats(v):
    types = collections.Counter()
    j = v.find(b"\x00\x00\x01\x00")
    while j >= 0 and j + 6 <= len(v):
        types["?IPBD"[min((v[j + 5] >> 3) & 7, 4)]] += 1
        j = v.find(b"\x00\x00\x01\x00", j + 4)
    return sum(types.values()), dict(types)


def demux_ps(b):
    """MPEG-1 program stream: concatenated payload of stream 0xE0, audio packets' first payload, ids."""
    o, n = 0, len(b)
    video, audio_first, ids, audio_bytes = bytearray(), {}, collections.Counter(), 0
    while o < n - 6:
        if b[o:o + 3] != b"\x00\x00\x01":
            o += 1
            continue
        sid = b[o + 3]
        if sid == 0xBA:
            o += 12 if (b[o + 4] >> 4) == 2 else 14
            continue
        if sid == 0xB9 or sid < 0xBB:
            o += 4 if sid == 0xB9 else 1
            continue
        ln = struct.unpack_from(">H", b, o + 4)[0]
        ids[f"{sid:#x}"] += 1
        if 0xC0 <= sid <= 0xEF:
            p = o + 6
            while p < n and b[p] == 0xFF:
                p += 1
            if (b[p] >> 6) == 1:
                p += 2
            p += {2: 5, 3: 10}.get(b[p] >> 4, 1)
            payload = b[p:o + 6 + ln]
            if sid == 0xE0:
                video += payload
            elif sid < 0xE0:
                audio_bytes += len(payload)
                audio_first.setdefault(sid, payload[:64])
        o += 6 + ln
    return bytes(video), audio_first, audio_bytes, dict(ids)


def media_info(disc, path, lba, size):
    ext = path.rsplit(".", 1)[-1].upper()
    if ext == "AFS":
        head = read_file(disc, lba, size, 1 << 20)
        n = struct.unpack_from("<I", head, 4)[0]
        kinds, secs, longest, other = collections.Counter(), 0.0, 0.0, collections.Counter()
        for i in range(n):
            off, sz = struct.unpack_from("<II", head, 8 + 8 * i)
            sec = disc.read(lba + off // USER, 1)[off % USER:]
            if off % USER > USER - 0x40:
                sec += disc.read(lba + off // USER + 1, 1)
            a = adx_header(sec)
            if a:
                kinds[f"ch{a['ch']} {a['rate']}Hz enc{a['enc']} ver{a['ver']} {'loop' if a['looped'] else 'once'}"] += 1
                secs += a["secs"]
                longest = max(longest, a["secs"])
            else:
                other[sec[:4].hex()] += 1
        return {"kind": "AFS", "entries": n, "adx": dict(kinds), "other": dict(other),
                "adx_minutes": round(secs / 60, 1), "longest_s": longest}
    b = read_file(disc, lba, size)
    if ext == "M1V":
        pics, types = picture_stats(b)
        sh = seq_header(b, b.find(b"\x00\x00\x01\xb3"))
        return {"kind": "M1V", "video": sh, "pictures": pics, "types": types,
                "secs": round(pics / float(sh["fps"]), 1) if isinstance(sh["fps"], str) else None}
    video, audio_first, audio_bytes, ids = demux_ps(b)
    i = b[:0x4000].find(b"SofdecStream")
    pics, types = picture_stats(video)
    sh = seq_header(video, video.find(b"\x00\x00\x01\xb3"))
    return {"kind": "SFD", "sofdec_header": i >= 0, "packets": ids, "video": sh, "pictures": pics, "types": types,
            "secs": round(pics / float(sh["fps"]), 1) if isinstance(sh["fps"], str) else None,
            "video_mbps": round(len(video) * 8 / max(1e-9, pics / 29.97) / 1e6, 2) if pics else None,
            "audio": {k_: (adx_header(v) or v[:8].hex()) for k_, v in ((f"{k:#x}", v) for k, v in audio_first.items())},
            "audio_bytes": audio_bytes}


def arm_vectors(b):
    """SDRV driver: the eight words after the 0x20-byte header are ARM branches (cond AL, op B)."""
    w = struct.unpack_from("<8I", b, 0x20) if len(b) >= 0x40 else ()
    return bool(w) and all((x >> 24) == 0xEA for x in w)


def main():
    args = sys.argv[1:]
    out_json, only = None, {"files", "code", "media"}
    if "--json" in args:
        i = args.index("--json")
        out_json = args[i + 1]
        del args[i:i + 2]
    if "--only" in args:
        i = args.index("--only")
        only = set(args[i + 1].split(","))
        del args[i:i + 2]
    if not args:
        print(__doc__)
        sys.exit(1)
    report = {}
    per_disc = {}
    for gdi in args:
        name = os.path.basename(gdi)
        disc = gdi_extract.Disc(gdi_extract.parse_gdi(gdi))
        entries = list_files(disc)
        hd = [t for t in disc.tracks if t.is_data and t.lba >= 45000][0]
        boot = disc.read(hd.lba, 1)[0x60:0x70].decode("ascii", "replace").strip()
        rep = {"files": len(entries), "boot": boot}
        if "files" in only:
            ext = collections.defaultdict(lambda: [0, 0])
            for p, _, s in entries:
                e = os.path.splitext(p)[1].upper() or "(none)"
                ext[e][0] += 1
                ext[e][1] += s
            rep["by_ext"] = {e: {"n": n, "MB": round(s / 1e6, 2)} for e, (n, s) in sorted(ext.items(), key=lambda x: -x[1][1])}
        code, drivers, media, sizes = {}, {}, {}, {}
        for p, lba, s in entries:
            sizes[p] = s
            e = os.path.splitext(p)[1].upper()
            if "code" in only:
                b = read_file(disc, lba, s)
                ep = count_aligned(b, EPILOGUE)
                if ep or p.upper() == boot.upper():
                    code[p] = {"epilogues": ep, "prologues": count_aligned(b, PROLOGUE), "size": s}
                if b[:4] == b"SDRV":
                    drivers[p] = {"size": s, "arm_vectors_at_0x20": arm_vectors(b)}
            if "media" in only and e in (".SFD", ".M1V", ".AFS"):
                media[p] = media_info(disc, p, lba, s)
        rep.update({"code": code, "sdrv_drivers": drivers, "media": media})
        per_disc[name] = sizes
        report[name] = rep
        print(f"== {name}: {len(entries)} files, boot {boot}")
        for e, v in rep.get("by_ext", {}).items():
            print(f"   {e:8} {v['n']:5} {v['MB']:10.2f} MB")
        if "code" in only:
            others = {p: c for p, c in code.items() if p.upper() != boot.upper()}
            print(f"   code: boot file {code.get(boot, {})}; other files with SH-4 epilogue pairs: {others or 'none'}")
            print(f"   SDRV drivers: {drivers or 'none'}")
        for p, m in media.items():
            print(f"   {p}: {json.dumps(m)}")
    if len(per_disc) > 1 and "files" in only:
        names = list(per_disc)
        common = set.intersection(*(set(v) for v in per_disc.values()))
        same_size = sorted(p for p in common if len({per_disc[n][p] for n in names}) == 1)
        print(f"== across {len(names)} discs: {len(common)} paths on every disc ({len(same_size)} with equal sizes)")
        for n in names:
            own = sorted(set(per_disc[n]) - set().union(*(set(per_disc[m]) for m in names if m != n)))
            print(f"   only on {n}: {len(own)} files")
        report["_common_paths"] = len(common)
    if out_json:
        with open(out_json, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)


if __name__ == "__main__":
    main()
