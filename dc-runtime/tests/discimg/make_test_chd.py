#!/usr/bin/env python3
"""Writes a GD-ROM CHD (MAME's v5 format, GD-ROM track metadata) from a .gdi
or a Redump-style .cue, to test runtime/src/discimg.c's CHD path on a real
image.  Our own writer from the format as libchdr reads it; not chdman.

  python -I tests/discimg/make_test_chd.py <image.gdi|image.cue> <out.chd> [--codecs cdlz,cdzl]

Hunks are 8 frames of 2448 bytes (2352 sector bytes, 96 zero subcode bytes;
audio stored big-endian as in every CD CHD), each track padded to a multiple
of 4 frames.  Every hunk is compressed with each listed codec (cdlz = LZMA for
the sectors + deflate for the subcode; cdzl = deflate for both) and the
smaller is kept, as chdman does; cdfl (FLAC) and cdzs (zstd) are not written
(Python has no encoder for them), so those decoders are not exercised here.
The hunk map is written in the compressed v5 form (a Huffman tree of 4-bit
codes, then lengths and CRCs).  Sync/ECC bytes are stored, never rebuilt.

The output holds the whole disc: write it to scratch only and delete it after
the test (it is the player's game data).
"""
import argparse
import binascii
import multiprocessing
import hashlib
import lzma
import os
import re
import struct
import sys
import zlib

FRAME = 2448
SECTOR = 2352
FPH = 8                       # frames per hunk
HUNK = FRAME * FPH


def crc16(data):
    """CRC-16/CCITT as chd_crc16 (poly 0x1021, init 0xFFFF)"""
    return binascii.crc_hqx(data, 0xFFFF)


def lzma_dict_size(hunkbytes):
    """libchdr's lzma_compute_aligned_dictionary_size (level 6)"""
    d = 1 << (6 + 20)
    if d > hunkbytes:
        d = min(d, max(hunkbytes, 1 << 12))
    if d >= (1 << 21):
        m = (1 << 20) - 1
        return (d + m) & ~m
    i = 11 * 2
    while True:
        a = (2 + (i & 1)) << (i >> 1)
        i += 1
        if a >= d:
            return a


class BitWriter:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def write(self, val, bits):
        for i in range(bits - 1, -1, -1):
            self.acc = (self.acc << 1) | ((val >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                self.acc = self.n = 0

    def flush(self):
        if self.n:
            self.out.append(self.acc << (8 - self.n))
            self.acc = self.n = 0
        return bytes(self.out)


def read_tracks(path):
    """[(num, is_audio, file, first_byte, frames, stored_pregap)] in disc order"""
    d = os.path.dirname(os.path.abspath(path))
    tracks = []
    if path.lower().endswith('.gdi'):
        lines = [l.strip() for l in open(path, encoding='utf-8') if l.strip()]
        for l in lines[1:]:
            m = re.match(r'(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+("([^"]+)"|(\S+))\s+(\d+)', l)
            num, typ, ss = int(m.group(1)), int(m.group(3)), int(m.group(4))
            if ss != SECTOR:
                sys.exit('only 2352-byte sectors')
            f = os.path.join(d, m.group(6) or m.group(7))
            off = int(m.group(8))
            tracks.append((num, typ == 0, f, off, (os.path.getsize(f) - off) // SECTOR, 0))
        return tracks
    cur = None
    for l in open(path, encoding='utf-8-sig'):
        t = l.split()
        if not t:
            continue
        if t[0] == 'FILE':
            cur = os.path.join(d, l.split('"')[1])
        elif t[0] == 'TRACK':
            tracks.append([int(t[1]), t[2] == 'AUDIO', cur, 0, os.path.getsize(cur) // SECTOR, 0])
        elif t[0] == 'INDEX' and t[1] == '01':
            mm, ss, ff = (int(x) for x in t[2].split(':'))
            tracks[-1][5] = (mm * 60 + ss) * 75 + ff    # stored pregap (INDEX 00 .. 01)
    return [tuple(x) for x in tracks]


def compress_hunk(job):
    """(codec index or -1 = store, compressed blob, the hunk as stored frames)"""
    codecs, dict_size, secs = job
    base = b''.join(secs)
    full = b''.join(s + bytes(96) for s in secs)
    cs = zlib.compressobj(6, zlib.DEFLATED, -15)
    subc = cs.compress(bytes(96 * FPH)) + cs.flush()
    best = None
    for ci, c in enumerate(codecs):
        if c == 'cdlz':
            enc = lzma.compress(base, format=lzma.FORMAT_RAW, filters=[{
                'id': lzma.FILTER_LZMA1, 'dict_size': dict_size, 'lc': 3, 'lp': 0, 'pb': 2,
                'mode': lzma.MODE_FAST, 'nice_len': 32, 'mf': lzma.MF_HC4}])
        else:
            co = zlib.compressobj(6, zlib.DEFLATED, -15)
            enc = co.compress(base) + co.flush()
        blob = bytes((FPH + 7) // 8) + struct.pack('>H', len(enc)) + enc + subc
        if best is None or len(blob) < len(best[1]):
            best = (ci, blob)
    if len(best[1]) >= HUNK:
        return -1, b'', full
    return best[0], best[1], full


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image')
    ap.add_argument('out')
    ap.add_argument('--codecs', default='cdlz,cdzl')
    ap.add_argument('--jobs', type=int, default=3)
    a = ap.parse_args()
    codecs = a.codecs.split(',')
    tracks = read_tracks(a.image)

    # metadata (GD-ROM 'CHGD'), and the frame list
    metas = []
    total = 0
    for num, audio, f, off, frames, pg in tracks:
        typ = 'AUDIO' if audio else 'MODE1_RAW'
        pad = ((frames + 3) & ~3) - frames
        pgtype = ('V' + typ) if pg else ('AUDIO' if audio else 'MODE1')
        metas.append(('TRACK:%d TYPE:%s SUBTYPE:NONE FRAMES:%d PAD:%d PREGAP:%d PGTYPE:%s PGSUB:RW POSTGAP:0'
                      % (num, typ, frames, pad, pg, pgtype)).encode() + b'\0')
        total += frames + pad
    nhunks = (total + FPH - 1) // FPH
    logical = nhunks * HUNK

    def frames_iter():
        for num, audio, f, off, frames, pg in tracks:
            pad = ((frames + 3) & ~3) - frames
            with open(f, 'rb') as fh:
                fh.seek(off)
                for _ in range(frames):
                    s = fh.read(SECTOR)
                    if audio:   # big-endian samples in a CHD
                        b = bytearray(s)
                        b[0::2], b[1::2] = s[1::2], s[0::2]
                        s = bytes(b)
                    yield s
            for _ in range(pad):
                yield bytes(SECTOR)

    tag = {'cdlz': b'cdlz', 'cdzl': b'cdzl'}
    dict_size = lzma_dict_size(FPH * SECTOR)
    with open(a.out, 'wb') as o:
        o.write(bytes(124))
        # metadata chain
        meta_off = o.tell()
        for i, m in enumerate(metas):
            here = o.tell()
            nxt = here + 16 + len(m) if i + 1 < len(metas) else 0
            o.write(b'CHGD' + struct.pack('>I', (0x01 << 24) | len(m)) + struct.pack('>Q', nxt) + m)
        first = o.tell()
        raw = hashlib.sha1()
        entries = []
        it = frames_iter()

        def hunks():
            for _ in range(nhunks):
                yield (codecs, dict_size, [next(it, bytes(SECTOR)) for _ in range(FPH)])

        with multiprocessing.Pool(a.jobs) as pool:
            for h, (ci, blob, full) in enumerate(pool.imap(compress_hunk, hunks(), chunksize=32)):
                raw.update(full)
                if ci < 0:
                    entries.append((4, HUNK, o.tell(), crc16(full)))   # COMPRESSION_NONE
                    o.write(full)
                else:
                    entries.append((ci, len(blob), o.tell(), crc16(full)))
                    o.write(blob)
                if h % 5000 == 0:
                    print(f'\r{h}/{nhunks} hunks', end='', file=sys.stderr, flush=True)
        print(file=sys.stderr)

        # compressed map: tree of 16 4-bit codes (symbol = code), types, then lengths + CRCs
        map_off = o.tell()
        lengthbits = max(1, max(e[1] for e in entries).bit_length())
        bw = BitWriter()
        for _ in range(16):
            bw.write(4, 4)
        for e in entries:
            bw.write(e[0], 4)
        for e in entries:
            if e[0] != 4:
                bw.write(e[1], lengthbits)
            bw.write(e[3], 16)
        blob = bw.flush()
        rawmap = b''.join(bytes([e[0]]) + e[1].to_bytes(3, 'big') + e[2].to_bytes(6, 'big') + e[3].to_bytes(2, 'big')
                          for e in entries)
        o.write(struct.pack('>I', len(blob)) + first.to_bytes(6, 'big') + struct.pack('>H', crc16(rawmap))
                + bytes([lengthbits, 0, 0, 0]) + blob)
        o.write(bytes(16))   # libchdr wants the map to end before the file does

        # header
        comp = [tag[c] for c in codecs] + [b'\0\0\0\0'] * (4 - len(codecs))
        rawsha = raw.digest()
        hdr = (b'MComprHD' + struct.pack('>II', 124, 5) + b''.join(comp)
               + struct.pack('>QQQII', logical, map_off, meta_off, HUNK, FRAME)
               + rawsha + hashlib.sha1(rawsha).digest() + bytes(20))
        assert len(hdr) == 124
        o.seek(0)
        o.write(hdr)
    print(f'{a.out}: {nhunks} hunks, {os.path.getsize(a.out)} bytes')


if __name__ == '__main__':
    main()
