"""Python port of sh4_fpu_approx.h (bit-exact SH-4 FIPR/FTRV/FSCA/FSRRA models).

The model, its ROM tables and its rules are the work of Stefanos Kornilios
Mitsis Poiitidis (https://gist.github.com/skmp/4bd7b38149fc455978b5104201573236),
see the notice below and LICENSE next to this file.  This file is a line-by-
line port to Python of the C header in this directory (values and FPSCR cause
bits), made for illbleed-recomp's difftest reference and probe-disc generator.
It is checked against the C header by runtime/tests/test_fpu_approx.c and
tools/dc_timing_probe/probe3_gen.py.

The MIT License (MIT)

Copyright (c) 2026 Stefanos Kornilios Mitsis Poiitidis

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

All values are IEEE-754 bit patterns (ints).  rz = (FPSCR.RM == 1).
Cause bits: I = 1, U = 2, O = 4, Z = 8, V = 16, E = 32.
Python ints are unbounded and >> on a negative int is an arithmetic shift,
so the C helpers' care about shifts of negative values is not needed here.
"""

K = 1 << 19
QNAN = 0x7FBFFFFF


def arr(rec, mul):
    """the truncated Booth radix-4 multiplier array (before the 2^19 constant)"""
    lo = rec & 0x3FFFF
    slo = lo - (0x40000 if lo & 0x20000 else 0)
    t = (rec - slo) * mul
    bits = lo << 1
    m15 = p16 = 0
    for k in range(9):
        d = (bits & 1) + ((bits >> 1) & 1) - 2 * ((bits >> 2) & 1)
        bits >>= 2
        mag = abs(d) * mul
        row = (~mag if d < 0 else mag) << (2 * k)
        t += (row >> 16) << 16
        if k < 3:
            m15 += (row >> 15) & 1
        if k >= 6:
            p16 ^= (row >> 16) & 1
    if m15 >= 2:
        t += 65536
    if p16:
        t -= 65536
    return t


def sm(p, u):
    """the aligner's truncation of a signed product (toward zero)"""
    return p >> u if p >= 0 else -((~p) >> u)


# ---- FIPR / FTRV ------------------------------------------------------------
def dot(mul, rec, rz, dn=1):
    """one inner product: mul = multiplicands (FIPR: FVm; FTRV: the vector),
    rec = recoded operands (FIPR: FVn; FTRV: a matrix row) -> (bits, cause)"""
    nan = invalid = pinf = ninf = 0
    sign0 = ((mul[0] ^ rec[0]) >> 31) & 1
    prods = []
    for a, b in zip(mul, rec):
        fa, fb = a & 0x7FFFFF, b & 0x7FFFFF
        ea, eb = (a >> 23) & 0xFF, (b >> 23) & 0xFF
        neg = ((a ^ b) >> 31) & 1
        za = ea == 0 and (dn or fa == 0)
        zb = eb == 0 and (dn or fb == 0)
        ia, ib = ea == 255 and fa == 0, eb == 255 and fb == 0
        na, nb = ea == 255 and fa != 0, eb == 255 and fb != 0
        if na or nb:
            nan = 1
            if (na and fa & 0x400000) or (nb and fb & 0x400000):
                invalid = 1
            continue
        if (ia and zb) or (ib and za):
            nan = invalid = 1
            continue
        if ia or ib:
            if neg:
                ninf += 1
            else:
                pinf += 1
            continue
        if za or zb:
            continue
        if not ea:
            ea = 1
        else:
            fa |= 0x800000
        if not eb:
            eb = 1
        else:
            fb |= 0x800000
        if ea + eb <= 75:
            continue
        p = (arr(fb, fa) + K) >> 20
        if not p:
            continue
        prods.append((neg, ea + eb, p))
    if pinf and ninf:
        nan = invalid = 1
    if nan:
        return QNAN, (16 if invalid else 0)
    if pinf + ninf >= 2:
        return (0xFF800000 if sign0 else 0x7F800000), 0
    if pinf:
        return 0x7F800000, 0
    if ninf:
        return 0xFF800000, 0
    emax = max((e for _, e, _ in prods), default=0)
    s = 0
    for neg, e, p in prods:
        d = emax - e
        x = 0 if d >= 40 else p >> d
        s += -x if neg else x
    if not s:
        return 0, 3
    sign = 1 if s < 0 else 0
    s = abs(s)
    top = s.bit_length() - 1
    e = top + emax - 280 + 127
    sh = top - 23
    # below the normal range: rounded at the denormal position with DN = 1 too, and kept if it
    # rounds up to 2^-126 (hardware, probe disc 3; the C model flushes it)
    if e < 1:
        sh += 1 - e
    if sh >= 62:
        q = 0
    elif sh > 0:
        r, h = s & ((1 << sh) - 1), 1 << (sh - 1)
        q = s >> sh
        if not rz:
            q += (r > h) or (r == h and (q & 1))
    else:
        q = s << (-sh)
    if e < 1:
        return (sign << 31) | (q if (not dn or q >> 23) else 0), 3
    if q >> 24:
        q >>= 1
        e += 1
    if e < 1:
        return sign << 31, 3
    if e >= 255:
        return (sign << 31) | (0x7F7FFFFF if rz else 0x7F800000), 5
    return (sign << 31) | (e << 23) | (q & 0x7FFFFF), 1


def fipr(fvm, fvn, rz, dn=1):
    """FIPR FVm,FVn -> FR[n+3] bits"""
    return dot(fvm, fvn, rz, dn)[0]


def ftrv(xmtrx, fv, rz, dn=1):
    """FTRV XMTRX,FVn: xmtrx[16] = XF0..XF15 (column major) -> 4 result bits"""
    return [dot(fv, [xmtrx[i + 4 * j] for j in range(4)], rz, dn)[0] for i in range(4)]


# ---- FSCA -------------------------------------------------------------------
FSCA_ROM = [  # (C0, L, E, Q), word m from sin(m pi / 32)
    (0, 0x000000, 0, 0x000), (6577819, 0x4ED47F, 3, 0x103), (13092290, 0x4E7352, 2, 0x204),
    (19480674, 0x74BAFB, 2, 0x300), (25681450, 0x4CF16D, 1, 0x3F5), (31634899, 0x5EC7AA, 1, 0x4DF),
    (37283686, 0x6FB43B, 1, 0x5BE), (42573411, 0x7F8D66, 1, 0x68F), (47453131, 0x47160C, 0, 0x74F),
    (51875851, 0x4DB624, 0, 0x7FD), (55798982, 0x5396A4, 0, 0x898), (59184735, 0x58A910, 0, 0x91D),
    (62000504, 0x5CE0E5, 0, 0x98C), (64219180, 0x6033BF, 0, 0x9E4), (65819382, 0x62996B, 0, 0xA23),
    (66785715, 0x640C00, 0, 0xA49), (67108863, 0x6487ED, 0, 0xA56),
]
FSCA_KC = 0x648340


def fsca_internal(angle):
    a = angle & 0xFFFF
    node = ((a + 512) >> 10) & 63
    r, quad = node & 15, node >> 4
    t = ((a + 512) & 1023) - 512
    swap = quad & 1
    m = 16 - r if swap else r
    w, x = FSCA_ROM[m], FSCA_ROM[16 - m]
    dx = t * 8192
    sq = (arr(dx, dx) + K) >> 23
    t1 = sm(arr(x[1], dx) + K, 23 + x[2])
    a3 = (arr(sq, dx) + K) >> 23
    t3 = sm(arr(x[3] * 32, a3) + K, 26)
    i1 = (arr(FSCA_KC, dx) + K) >> 23
    j = (arr(dx, i1) + K) >> 23
    t2 = sm(arr(w[1], j) + K, 27 + w[2])
    v = w[0] + ((t3 - t1) if swap else (t1 - t3)) - t2
    return -v if quad & 2 else v


def _fsca_to_float(v, rz):
    if not v:
        return 0
    sign, mag = (1 if v < 0 else 0), abs(v)
    p = mag.bit_length() - 1
    sh = p - 23
    if sh <= 0:
        q = mag << (-sh)
    else:
        rem, half = mag & ((1 << sh) - 1), 1 << (sh - 1)
        q = mag >> sh
        if not rz:
            q += (rem > half) or (rem == half and (q & 1))
            if q >> 24:
                q >>= 1
                p += 1
    return (sign << 31) | ((127 - 26 + p) << 23) | (q & 0x7FFFFF)


def fsca(fpul, rz):
    """-> (sin bits, cos bits)"""
    return (_fsca_to_float(fsca_internal(fpul), rz),
            _fsca_to_float(fsca_internal((fpul + 0x4000) & 0xFFFFFFFF), rz))


# ---- FSRRA ------------------------------------------------------------------
FSRRA_ROM = [  # (C0, REC1, E1, C2F, C3F), index parity * 17 + node
    (67108864, 0x400000, 2, 12296, 320), (65105160, 0x74DFA6, 1, 10566, 260),
    (63270842, 0x6B454D, 1, 9159, 212), (61583317, 0x62EA16, 1, 8000, 176),
    (60023991, 0x5B96DF, 1, 7037, 148), (58577421, 0x552032, 1, 6228, 124),
    (57230630, 0x4F6360, 1, 5545, 106), (55972662, 0x4A4474, 1, 4962, 90),
    (54794160, 0x45ACA4, 1, 4460, 78), (53687088, 0x418937, 1, 4029, 68),
    (52644524, 0x7B9555, 0, 3651, 58), (51660427, 0x74C814, 0, 3323, 52),
    (50729532, 0x6E94E4, 0, 3035, 46), (49847212, 0x68E955, 0, 2779, 40),
    (49009384, 0x63B5B8, 0, 2553, 36), (48212432, 0x5EEC9F, 0, 2352, 32),
    (47453132, 0x5A8279, 0, 2174, 28),
    (47453132, 0x5A8279, 1, 8695, 226), (46036301, 0x52A463, 1, 7471, 183),
    (44739243, 0x4BDA13, 1, 6476, 151), (43545981, 0x45F16B, 1, 5658, 124),
    (42443371, 0x40C371, 1, 4976, 104), (41420491, 0x7862D1, 0, 4404, 87),
    (40468166, 0x704598, 0, 3921, 74), (39578650, 0x6907AB, 0, 3508, 63),
    (38745321, 0x6288D1, 0, 3154, 55), (37962507, 0x5CAE91, 0, 2847, 47),
    (37225301, 0x5762F9, 0, 2581, 41), (36529438, 0x5293B8, 0, 2350, 36),
    (35871196, 0x4E3168, 0, 2146, 32), (35247303, 0x4A2F01, 0, 1965, 28),
    (34654868, 0x468169, 0, 1805, 25), (34091336, 0x431F22, 0, 1664, 22),
    (33554432, 0x400000, 0, 1537, 20),
]


def fsrra_internal(man, parity):
    m = man & 0x7FFFFF
    node = (m + (1 << 18)) >> 19
    t = m - node * (1 << 19)
    c0, rec1, e1, c2f, c3f = FSRRA_ROM[(17 if parity else 0) + node]
    dx = t * 16
    sq = (arr(dx, dx) + K) >> 23
    t1 = sm(arr(rec1, dx) + K, 26 - e1)
    t2 = sm(arr(c2f * 512, sq) + K, 29)
    i = (arr(c3f * 256, sq) + K) >> 23
    t3 = sm(arr(dx, i) + K, 27)
    return c0 - t1 + t2 - t3


def fsrra(x, rz):
    """value with no trap (denormals as with DN = 1)"""
    sign, exp, man = x >> 31, (x >> 23) & 0xFF, x & 0x7FFFFF
    if exp == 0xFF:
        return QNAN if (man or sign) else 0
    if exp == 0:
        return (sign << 31) | 0x7F800000
    if sign:
        return QNAN
    e = exp - 127
    parity = e & 1
    k = (e - parity) // 2
    w = fsrra_internal(man, parity)
    top = 26 if w >> 26 else 25
    sh = top - 23
    q = w >> sh
    if not rz:
        r, h = w & ((1 << sh) - 1), 1 << (sh - 1)
        q += (r > h) or (r == h and (q & 1))
        if q >> 24:
            q >>= 1
            top += 1
    return ((top - 26 - k + 127) << 23) | (q & 0x7FFFFF)
