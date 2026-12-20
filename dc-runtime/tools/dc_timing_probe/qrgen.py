#!/usr/bin/env python3
"""QR Code (model 2) tables for the probe discs' SH-4 encoder, and a reference
encoder in Python that uses the same tables.

Part of illbleed-recomp, MIT licence.  The QR algorithm (block structure
tables, Reed-Solomon divisor, function patterns, format / version bits,
codeword placement and interleaving) follows Project Nayuki's "QR Code
generator library" (https://www.nayuki.io/page/qr-code-generator-library),
Copyright (c) Project Nayuki, MIT licence; see THIRD_PARTY_NOTICES.md.  This
is a re-implementation for table generation, not a copy of that library.

Only byte mode, one fixed version, one error correction level and one fixed
mask are supported: everything that depends only on those (the function
patterns with the format and version bits, the module of every codeword bit,
the mask bit of every data module, the interleaving order, the generator
polynomial) is computed here at build time, so the console only has to
build the data codewords, run the Reed-Solomon division per block and drop
bits into the matrix (dclib/qr.s).

  python -I qrgen.py --version 15 --ecc M --mask 0 --asm out.s   # tables for dclib/qr.s
  python -I qrgen.py --text "HELLO"                              # print a matrix (test)
"""
import argparse
import sys

ECL = {"L": 0, "M": 1, "Q": 2, "H": 3}
FORMAT_BITS = {"L": 1, "M": 0, "Q": 3, "H": 2}

# per error correction level (L, M, Q, H), index = version (1..40)
ECC_CODEWORDS_PER_BLOCK = [
    [-1, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26,
     28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30],
    [-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28,
     28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28],
    [-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30,
     28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30],
    [-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30,
     30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30],
]
NUM_ERROR_CORRECTION_BLOCKS = [
    [-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8, 8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16,
     17, 18, 19, 19, 20, 21, 22, 24, 25],
    [-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28,
     29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49],
    [-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35,
     38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68],
    [-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42,
     45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81],
]

# ---------------------------------------------------------------------------
# GF(256), polynomial 0x11D
# ---------------------------------------------------------------------------
GF_EXP = [0] * 512
GF_LOG = [0] * 256
_x = 1
for _i in range(255):
    GF_EXP[_i] = _x
    GF_LOG[_x] = _i
    _x <<= 1
    if _x & 0x100:
        _x ^= 0x11D
for _i in range(255, 512):
    GF_EXP[_i] = GF_EXP[_i - 255]


def gf_mul(a, b):
    if a == 0 or b == 0:
        return 0
    return GF_EXP[GF_LOG[a] + GF_LOG[b]]


def rs_divisor(degree):
    r = [0] * (degree - 1) + [1]
    root = 1
    for _ in range(degree):
        for j in range(degree):
            r[j] = gf_mul(r[j], root)
            if j + 1 < degree:
                r[j] ^= r[j + 1]
        root = gf_mul(root, 2)
    return r


def rs_remainder(data, divisor):
    r = [0] * len(divisor)
    for b in data:
        f = b ^ r.pop(0)
        r.append(0)
        for i, c in enumerate(divisor):
            r[i] ^= gf_mul(c, f)
    return r


# ---------------------------------------------------------------------------
# geometry
# ---------------------------------------------------------------------------
def num_raw_data_modules(ver):
    r = (16 * ver + 128) * ver + 64
    if ver >= 2:
        na = ver // 7 + 2
        r -= (25 * na - 10) * na - 55
        if ver >= 7:
            r -= 36
    return r


def alignment_positions(ver):
    if ver == 1:
        return []
    size = ver * 4 + 17
    na = ver // 7 + 2
    step = (ver * 8 + na * 3 + 5) // (na * 4 - 4) * 2
    r = [size - 7 - i * step for i in range(na - 1)] + [6]
    return list(reversed(r))


class Spec:
    """everything fixed by (version, ecc level, mask)"""

    def __init__(self, ver, ecl, mask):
        assert 1 <= ver <= 40 and ecl in ECL and 0 <= mask <= 7
        self.ver, self.ecl, self.mask = ver, ecl, mask
        self.size = size = ver * 4 + 17
        e = ECL[ecl]
        self.ecc_len = ECC_CODEWORDS_PER_BLOCK[e][ver]
        self.nblocks = NUM_ERROR_CORRECTION_BLOCKS[e][ver]
        self.raw_cw = num_raw_data_modules(ver) // 8
        self.ndata = self.raw_cw - self.ecc_len * self.nblocks
        self.nshort = self.nblocks - self.raw_cw % self.nblocks
        self.short_len = self.raw_cw // self.nblocks       # data + ecc of a short block
        self.cc_bits = 8 if ver <= 9 else 16
        self.capacity = (self.ndata * 8 - 4 - self.cc_bits) // 8
        # blocks: (data offset, data length)
        self.blocks = []
        off = 0
        for b in range(self.nblocks):
            dl = self.short_len - self.ecc_len + (0 if b < self.nshort else 1)
            self.blocks.append((off, dl))
            off += dl
        assert off == self.ndata
        self.divisor = rs_divisor(self.ecc_len)
        assert all(c != 0 for c in self.divisor)
        # interleaving: final codeword k = combined[order[k]], combined = data
        # (all blocks, in order) then ECC (block-major)
        self.order = []
        lists = []
        for b, (doff, dl) in enumerate(self.blocks):
            # data, a gap where a short block lacks the long blocks' last data byte, ECC
            lst = list(range(doff, doff + dl)) + ([None] if b < self.nshort else [])
            lst += [self.ndata + b * self.ecc_len + j for j in range(self.ecc_len)]
            lists.append(lst)
        for i in range(self.short_len + 1):
            for lst in lists:
                if lst[i] is not None:
                    self.order.append(lst[i])
        assert len(self.order) == self.raw_cw and sorted(self.order) == list(range(self.raw_cw))
        self._function_patterns()
        self._placement()

    # matrices are [y][x], 1 = dark
    def _set(self, x, y, dark):
        self.base[y][x] = 1 if dark else 0
        self.isfunc[y][x] = 1

    def _function_patterns(self):
        n = self.size
        self.base = [[0] * n for _ in range(n)]
        self.isfunc = [[0] * n for _ in range(n)]
        for i in range(n):
            self._set(6, i, i % 2 == 0)
            self._set(i, 6, i % 2 == 0)
        for cx, cy in ((3, 3), (n - 4, 3), (3, n - 4)):
            for dy in range(-4, 5):
                for dx in range(-4, 5):
                    x, y = cx + dx, cy + dy
                    if 0 <= x < n and 0 <= y < n:
                        d = max(abs(dx), abs(dy))
                        self._set(x, y, d not in (2, 4))
        ap = alignment_positions(self.ver)
        na = len(ap)
        for i in range(na):
            for j in range(na):
                if (i == 0 and j == 0) or (i == 0 and j == na - 1) or (i == na - 1 and j == 0):
                    continue
                for dy in range(-2, 3):
                    for dx in range(-2, 3):
                        self._set(ap[i] + dx, ap[j] + dy, max(abs(dx), abs(dy)) != 1)
        # format bits
        data = FORMAT_BITS[self.ecl] << 3 | self.mask
        rem = data
        for _ in range(10):
            rem = (rem << 1) ^ ((rem >> 9) * 0x537)
        bits = (data << 10 | rem) ^ 0x5412
        assert bits >> 15 == 0
        b = lambda i: (bits >> i) & 1  # noqa: E731
        for i in range(6):
            self._set(8, i, b(i))
        self._set(8, 7, b(6))
        self._set(8, 8, b(7))
        self._set(7, 8, b(8))
        for i in range(9, 15):
            self._set(14 - i, 8, b(i))
        for i in range(8):
            self._set(n - 1 - i, 8, b(i))
        for i in range(8, 15):
            self._set(8, n - 15 + i, b(i))
        self._set(8, n - 8, 1)
        # version bits
        if self.ver >= 7:
            rem = self.ver
            for _ in range(12):
                rem = (rem << 1) ^ ((rem >> 11) * 0x1F25)
            vb = self.ver << 12 | rem
            assert vb >> 18 == 0
            for i in range(18):
                bit = (vb >> i) & 1
                a, c = n - 11 + i % 3, i // 3
                self._set(a, c, bit)
                self._set(c, a, bit)

    def mask_bit(self, x, y):
        m = self.mask
        return int([(x + y) % 2 == 0, y % 2 == 0, x % 3 == 0, (x + y) % 3 == 0,
                    (x // 3 + y // 2) % 2 == 0, x * y % 2 + x * y % 3 == 0,
                    (x * y % 2 + x * y % 3) % 2 == 0, ((x + y) % 2 + x * y % 3) % 2 == 0][m])

    def _placement(self):
        """self.pos: (x, y) of every non-function module in placement order;
        the first raw_cw * 8 hold the codeword bits (MSB first), the rest are
        remainder bits (0, masked)"""
        n = self.size
        self.pos = []
        right = n - 1
        while right >= 1:
            if right == 6:
                right = 5
            for vert in range(n):
                for j in range(2):
                    x = right - j
                    upward = ((right + 1) & 2) == 0
                    y = n - 1 - vert if upward else vert
                    if not self.isfunc[y][x]:
                        self.pos.append((x, y))
            right -= 2
        assert len(self.pos) == num_raw_data_modules(self.ver)
        # remainder modules: 0 xor mask, part of the base matrix
        for x, y in self.pos[self.raw_cw * 8:]:
            self.base[y][x] = self.mask_bit(x, y)

    # ---- reference encoder (same tables as the console) ----
    def data_codewords(self, payload):
        payload = bytes(payload)[:self.capacity]
        bits = []

        def put(v, n):
            for i in range(n - 1, -1, -1):
                bits.append((v >> i) & 1)
        put(4, 4)
        put(len(payload), self.cc_bits)
        for c in payload:
            put(c, 8)
        cap = self.ndata * 8
        bits += [0] * min(4, cap - len(bits))
        bits += [0] * (-len(bits) % 8)
        out = [int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8)]
        k = 0
        while len(out) < self.ndata:
            out.append(0xEC if k % 2 == 0 else 0x11)
            k += 1
        return out

    def matrix(self, payload):
        data = self.data_codewords(payload)
        ecc = []
        for doff, dl in self.blocks:
            ecc += rs_remainder(data[doff:doff + dl], self.divisor)
        comb = data + ecc
        final = [comb[i] for i in self.order]
        m = [row[:] for row in self.base]
        for k, c in enumerate(final):
            for b in range(8):
                x, y = self.pos[k * 8 + b]
                m[y][x] = ((c >> (7 - b)) & 1) ^ self.mask_bit(x, y)
        return m

    # ---- tables for dclib/qr.s ----
    def asm(self):
        """-> (constants, data): the .equ lines (include before .org) and the tables"""
        n = self.size
        E = ["! generated by qrgen.py: QR version %d-%s, mask %d (do not edit)" % (self.ver, self.ecl, self.mask),
             f"    .equ QR_VER,    {self.ver}",
             f"    .equ QR_SIZE,   {n}",
             f"    .equ QR_NDATA,  {self.ndata}",
             f"    .equ QR_ECC,    {self.ecc_len}",
             f"    .equ QR_NBLK,   {self.nblocks}",
             f"    .equ QR_TOTAL,  {self.raw_cw}",
             f"    .equ QR_CCBITS, {self.cc_bits}",
             f"    .equ QR_CAP,    {self.capacity}"]
        L = ["! generated by qrgen.py: QR version %d-%s, mask %d (do not edit)" % (self.ver, self.ecl, self.mask),
             "    .align 4", "qr_t_blocks:"]
        for doff, dl in self.blocks:
            L.append(f"    .word {doff}, {dl}")
        L += ["    .align 4", "qr_t_order:"]
        for i in range(0, len(self.order), 16):
            L.append("    .word " + ", ".join(str(v) for v in self.order[i:i + 16]))
        L += ["    .align 4", "qr_t_pos:"]
        pos = [(y * n + x) | (self.mask_bit(x, y) << 15) for x, y in self.pos[:self.raw_cw * 8]]
        for i in range(0, len(pos), 16):
            L.append("    .word " + ", ".join(f"0x{v:04X}" for v in pos[i:i + 16]))
        L += ["    .align 4", "qr_t_glog:"]
        glog = [GF_LOG[c] for c in self.divisor]
        L.append("    .byte " + ", ".join(str(v) for v in glog))
        L += ["    .align 4", "qr_t_exp:"]
        for i in range(0, 512, 32):
            L.append("    .byte " + ", ".join(str(v) for v in GF_EXP[i:i + 32]))
        L += ["qr_t_log:"]
        for i in range(0, 256, 32):
            L.append("    .byte " + ", ".join(str(v) for v in GF_LOG[i:i + 32]))
        L += ["    .align 4", "qr_t_base:"]
        flat = [self.base[y][x] for y in range(n) for x in range(n)]
        for i in range(0, len(flat), 64):
            L.append("    .byte " + ", ".join(str(v) for v in flat[i:i + 64]))
        L.append("    .align 4")
        return "\n".join(E) + "\n", "\n".join(L) + "\n"


def to_text(m):
    return "\n".join("".join("#" if v else "." for v in row) for row in m)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--version", type=int, default=15)
    ap.add_argument("--ecc", default="M")
    ap.add_argument("--mask", type=int, default=0)
    ap.add_argument("--asm")
    ap.add_argument("--text")
    a = ap.parse_args(argv)
    s = Spec(a.version, a.ecc, a.mask)
    if a.asm:
        consts, data = s.asm()
        with open(a.asm, "w") as f:
            f.write(consts + data.split("\n", 1)[1])
    print(f"version {s.ver}-{s.ecl} mask {s.mask}: {s.size}x{s.size}, {s.ndata} data + "
          f"{s.nblocks}x{s.ecc_len} ECC codewords, byte capacity {s.capacity}", file=sys.stderr)
    if a.text is not None:
        print(to_text(s.matrix(a.text.encode("latin-1"))))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
