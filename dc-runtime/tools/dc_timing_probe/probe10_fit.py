#!/usr/bin/env python3
"""Read a disc 10 payload as the numbers its cases were built to measure.

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/probe10_fit.py RAW [--vs RAW2] [--case PREFIX] [--check]

RAW is a disc 10 payload: from the console via qr_decode6.py (--out hw10.bin),
from our harness (PROBE_DUMP_DIR/raw.bin) or from flycast_run6.py.  --vs prints a
second payload's numbers beside each row (ours against the console's).  --check
only verifies that every section parses and every case finished (exit 1 if not):
the end-to-end test of a run.

Sections (hardware-probes.md, "Probe disc 10 (built)", says what each decides):
  CA       the sample clock against the SH-4's (Hz at the console's 199,494,333 Hz
           CPU clock) and how CA steps when read back to back
  TIMERS   each AICA timer's tick rate and its first-overflow / readback values
  TPHASE   cycles from a timer write to its overflow: prescaler reset or free
  ARM      ARM7 cycles per loop iteration (CA x 512 / N) against the hw model
           (A = 65/8, I = 31/8 per access / internal cycle), and a least-squares
           fit of A and I to every kernel
  FIQ      FIQs, main-loop passes, the handler's cost against FQ_NONE, L, SCIPD
  RING     per-FIQ main-loop passes, CA and the timer at entry
  TA       parameter words per polygon kind (TA_ITP_CURRENT) and the OL words
  RENDER   render-done bits 0 / 1 / 2 in microseconds, first and second render
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qr_decode6 as q  # noqa: E402

CPU_HZ = 199494333.0          # the console's SH-4 clock by its RTC (discs 3, 4, 9)
FS_NOMINAL = 44100.0
TMO = 0xFFFFFFFF


def s32(v):
    return v - (1 << 32) if v & 0x80000000 else v


def cases(p, area=None, prefix=None):
    for c in p.cases:
        if (area is None or c["area"] == area) and (prefix is None or c["name"].startswith(prefix)):
            yield c


def by_name(p):
    return {c["name"]: c for c in p.cases}


# ---------------------------------------------------------------------------
def ca_rate(c, npts):
    """(Hz by least squares, the CA steps seen between consecutive reads)"""
    v = c["vals"]
    t, ca = [], []
    acc = 0
    prev = None
    steps = {}
    for k in range(npts):
        cyc, x = v[f"cyc{k}"], v[f"ca{k}"] & 0xFFFF
        if prev is not None:
            d = (x - prev) & 0xFFFF
            acc += d
            steps[d] = steps.get(d, 0) + 1
        prev = x
        t.append(cyc / CPU_HZ)
        ca.append(acc)
    n = len(t)
    mt, mc = sum(t) / n, sum(ca) / n
    den = sum((a - mt) ** 2 for a in t)
    hz = sum((a - mt) * (b - mc) for a, b in zip(t, ca)) / den if den else 0.0
    return hz, steps


def show_ca(p, o):
    print("== CA (channel 0, OCT 0 FNS 0: one sample per output sample) against the SH-4 clock")
    for nm, n in (("CA_SPARSE", 64), ("CA_DENSE", 128)):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            c = by_name(pp)[nm]
            hz, steps = ca_rate(c, n)
            span = c["vals"][f"cyc{n - 1}"] / CPU_HZ * 1e3
            st = " ".join(f"+{d}:{k}" for d, k in sorted(steps.items()))
            print(f"  {tag}{nm:10s} {hz:10.1f} Hz over {span:7.2f} ms   steps between reads {st}")


def timer_rows(c):
    v = c["vals"]
    pre = {"TIMERS_P012": (0, 1, 2), "TIMERS_P345": (3, 4, 5), "TIMERS_P670": (6, 7, 0)}[c["name"]]
    out = []
    for t, p in zip("ABC", pre):
        cnt, first, last = v[f"{t}_count"], v[f"{t}_first"], v[f"{t}_last"]
        rate = None
        if cnt >= 2 and first != TMO and last != TMO:
            ticks = 256 * (cnt - 1)
            rate = ticks / ((last - first) / CPU_HZ)          # timer ticks per second
        out.append((t, p, cnt, first, last, v[f"{t}_rb_first"], v[f"{t}_rb_end"], rate))
    return out, v["SCIPD"], v["MCIPD"]


def show_timers(p, o):
    print("== TIMERS: ticks per second (256 ticks per overflow), x 2^prescale = the base clock")
    for c in cases(p, "timers"):
        rows, scipd, mcipd = timer_rows(c)
        orows = timer_rows(by_name(o)[c["name"]])[0] if o else None
        print(f"  {c['name']}  SCIPD {scipd:X} MCIPD {mcipd:X}")
        for k, (t, pr, cnt, first, last, rbf, rbe, rate) in enumerate(rows):
            s = (f"    {t} p{pr}: {cnt:4d} overflows, first {first / CPU_HZ * 1e3 if first != TMO else -1:8.3f} ms, "
                 f"count just after it {rbf & 0xFF if rbf != TMO else -1:3d} (register {rbf & 0xFFFF:04X}), "
                 f"at the end {rbe & 0xFFFF:04X}")
            if rate:
                s += f"; {rate:9.2f} ticks/s = base {rate * 2 ** pr:9.1f} Hz"
            if orows and orows[k][7]:
                s += f"   (vs {orows[k][7] * 2 ** pr:9.1f} Hz)"
            print(s)


def show_tphase(p, o):
    print("== TPHASE: cycles from writing count 0xFF to the overflow, in samples (at 44.1 kHz)")
    for c in cases(p, "tphase"):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            v = by_name(pp)[c["name"]]["vals"]
            xs = [v[f"dt{k}"] for k in range(12)]
            sm = ["TMO" if x == TMO else f"{x / CPU_HZ * FS_NOMINAL:6.2f}" for x in xs]
            print(f"  {tag}{c['name']:10s} " + " ".join(sm))


# ---------------------------------------------------------------------------
def kernel_rows(p):
    import probe10_gen as gen
    rows = []
    for c in cases(p, "armk"):
        v = c["vals"]
        name = c["name"][4:]
        _, a, i, _ = gen.KERNELS[name]
        n = gen.kernel_n(name)
        done = v["done"] == gen.DONE
        samples = (v["ca1"] - v["ca0"]) & 0xFFFF
        cyc = samples * 512.0 / n if done else None
        rows.append((name, a, i, n, done, samples, cyc, v["undefs"], v["sh4_cyc"]))
    return rows


def fit_ai(rows, skip=("UMULL4", "SWI4", "LDRPC4", "SWP8")):
    """least squares cyc = A a + I i over the kernels (the measured classes
    first; the unverified ones are checked against the fit, not fitted)"""
    pts = [(a, i, cyc) for (nm, a, i, n, done, s, cyc, u, _) in rows if done and cyc and nm not in skip]
    saa = sum(a * a for a, i, y in pts)
    sii = sum(i * i for a, i, y in pts)
    sai = sum(a * i for a, i, y in pts)
    say = sum(a * y for a, i, y in pts)
    siy = sum(i * y for a, i, y in pts)
    det = saa * sii - sai * sai
    if not det:
        return None, None
    return (say * sii - siy * sai) / det, (siy * saa - say * sai) / det


def show_arm(p, o):
    rows = kernel_rows(p)
    orows = {r[0]: r for r in kernel_rows(o)} if o else {}
    A, I = fit_ai(rows)
    print("== ARM: ARM7 cycles per iteration (CA samples x 512 / N); hw model = A x 65/8 + I x 31/8")
    if A:
        print(f"   least-squares fit over the measured classes: A = {A:.3f}, I = {I:.3f} ARM cycles"
              f" (disc 4: 8.125, 3.875)")
    print(f"   {'kernel':12s} {'A':>3s} {'I':>3s} {'N':>6s} {'cycles':>8s} {'hw model':>8s} {'diff':>6s}"
          f" {'fit':>8s}  undef" + ("   vs: cycles  ratio" if o else ""))
    for nm, a, i, n, done, s, cyc, und, sh4 in rows:
        model = a * 65 / 8 + i * 31 / 8
        if not done:
            print(f"   {nm:12s} {a:3d} {i:3d} {n:6d}  NOT DONE (sh4 {s32(sh4)})")
            continue
        fit = a * A + i * I if A else 0
        s = f"   {nm:12s} {a:3d} {i:3d} {n:6d} {cyc:8.2f} {model:8.2f} {100 * (cyc / model - 1):+5.1f}% {fit:8.2f}  {und}"
        if nm in orows and orows[nm][6]:
            s += f"   {orows[nm][6]:8.2f} {cyc / orows[nm][6]:6.2f}x"
        print(s)


def fiq_vals(c):
    v = c["vals"]
    win = (v["ca1"] - v["ca0"]) & 0xFFFF
    fiqs = v["fiqs_bank"] if v["done"] == 0x600D else v["fiqs"]
    return v, win, fiqs


def show_fiq(p, o):
    print("== FIQ: per case FIQs and main-loop passes over the window (samples by CA)")
    base = None
    if "FQ_NONE" in by_name(p):
        v, win, _ = fiq_vals(by_name(p)["FQ_NONE"])
        if win:
            base = v["mainloop"] / win                 # passes per sample, no FIQ
    for c in cases(p, "fiq"):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            v, win, fiqs = fiq_vals(by_name(pp)[c["name"]])
            done = "done" if v["done"] == 0x600D else f"NOT DONE ({v['done']:X})"
            rate = fiqs / win * FS_NOMINAL if win else 0
            per = ""
            if tag == "" and base and fiqs and win:
                lost = base * win - v["mainloop"]                 # passes the FIQs took
                per = f", {lost / fiqs * (512 / base) if base else 0:7.1f} ARM cycles per FIQ"
            print(f"  {tag}{c['name']:14s} {done:9s} window {win:5d} smp  FIQs {fiqs:6d} ({rate:7.1f}/s)  main "
                  f"{v['mainloop']:7d}  L {v['lastL']:X}/{v['L_end']:X}  SCIPD {v['SCIPD']:X}  timer {v['timer_end']:X}"
                  f"{per}")


def show_ring(p, o):
    print("== RING: at each FIQ entry the main loop's count, CA and the timer (before its reload)")
    for c in cases(p, "fiq", "FQ_RING"):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            v = by_name(pp)[c["name"]]["vals"]
            ents = [(v[f"r{k}_main"], v[f"r{k}_ca"] & 0xFFFF, v[f"r{k}_tmr"] & 0xFFFF) for k in range(64)]
            ents = [e for e in ents if e != (0, 0, 0)]
            dm = [b[0] - a[0] for a, b in zip(ents, ents[1:])]
            dc = [(b[1] - a[1]) & 0xFFFF for a, b in zip(ents, ents[1:])]
            tm = sorted(set(e[2] & 0xFF for e in ents))
            h = lambda xs: " ".join(f"{x}:{xs.count(x)}" for x in sorted(set(xs)))  # noqa: E731
            print(f"  {tag}{c['name']}: {len(ents)} entries; main passes between FIQs {h(dm)}; CA steps {h(dc)}; "
                  f"timer at entry {tm}")


def show_ta(p, o):
    print("== TA: parameter words per polygon (TA_ITP_CURRENT - before) and the tile's first OL words")
    for c in cases(p, "tasize"):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            v = by_name(pp)[c["name"]]["vals"]
            words = (s32(v["TA_ITP_CURRENT"] - v["ITP_before"])) // 4
            ol = " ".join(f"{v[f'ol{k}']:08X}" for k in range(4))
            wait = "TMO" if v["TA_wait"] == TMO else f"{v['TA_wait'] / CPU_HZ * 1e6:6.1f}us"
            print(f"  {tag}{c['name']:16s} {words:4d} words  ISTERR {v['TA_isterr']:X}  end {wait}  "
                  f"NEXT_OPB {v['TA_NEXT_OPB']:X}  OL {ol}")


def us(x):
    return "    TMO" if x == TMO else f"{x / CPU_HZ * 1e6:7.1f}"


def show_render(p, o):
    print("== RENDER: microseconds from STARTRENDER to ISTNRM bits 0 / 1 / 2 (first render | second)")
    for c in cases(p, "render"):
        for tag, pp in (("", p), ("vs ", o)):
            if pp is None:
                continue
            v = by_name(pp)[c["name"]]["vals"]
            r1 = f"{us(v['R_b0'])} {us(v['R_b1'])} {us(v['R_b2'])}"
            r2 = f"{us(v['R2_b0'])} {us(v['R2_b1'])} {us(v['R2_b2'])}"
            err = v["R_isterr"] | v["R2_isterr"] | v["TA_isterr"]
            print(f"  {tag}{c['name']:15s} {r1} | {r2}" + (f"  ISTERR {err:X}" if err else ""))


def check(p):
    """every case finished: ARM programs done, TA lists and renders not timed out"""
    import probe10_gen as gen
    bad = []
    for c in p.cases:
        v = c["vals"]
        if c["name"] == "FQ_MONLY":
            continue        # M only, SCIPD never cleared: a storm (the time limit) is a valid answer
        if c["area"] in ("armk", "fiq") and v["done"] != gen.DONE:
            bad.append(f"{c['name']}: ARM program not done ({v['done']:X})")
        for k in ("TA_wait", "R_b2", "R2_b2"):
            if k in v and v[k] == TMO:
                bad.append(f"{c['name']}: {k} timed out")
        if c["area"] == "timers" and v["A_count"] == 0:
            bad.append(f"{c['name']}: timer A never overflowed")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("raw")
    ap.add_argument("--vs")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    p = q.load_raw(a.raw)
    o = q.load_raw(a.vs) if a.vs else None
    if p.version != 0x0A00:
        sys.exit(f"payload version {p.version:X}: not disc 10")
    print(f"disc 10 payload: {len(p.cases)} cases, run {p.ticks / 12.5e6:.2f} s (TMU0 at 12.5 MHz), "
          f"CCR {p.ccr:X}, video {p.vid:X}")
    if a.check:
        bad = check(p)
        for b in bad:
            print("  " + b)
        print(f"check: {len(bad)} problem(s)")
        return 1 if bad else 0
    boot = by_name(p)["BOOT"]["vals"]
    print("== BOOT: " + "  ".join(f"{k}={v:X}" for k, v in boot.items()))
    show_ca(p, o)
    show_timers(p, o)
    show_tphase(p, o)
    show_arm(p, o)
    show_fiq(p, o)
    show_ring(p, o)
    show_ta(p, o)
    show_render(p, o)
    bad = check(p)
    print(f"\n{len(bad)} case(s) did not finish" + (": " + "; ".join(bad) if bad else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
