#!/usr/bin/env python3
"""Hardware oracle: run probe discs 6-10 through our runtime and compare every
result with what the owner's Dreamcast produced.

Original work, MIT licence (part of the game repository).

  python -I tools/dc_timing_probe/oracle.py --disc 9 --harness build/probe_harness.exe [--work DIR]
  python -I tools/dc_timing_probe/oracle.py --disc 9 --ours RAW          # a payload you already have
  python -I tools/dc_timing_probe/oracle.py --report [--work DIR]        # the match table, for d2.md
  python -I tools/dc_timing_probe/oracle.py --disc 9 --ours RAW --prune  # forget fixed differences
  python -I tools/dc_timing_probe/oracle.py --disc 9 --ours RAW --update # record reviewed differences
  python -I tools/dc_timing_probe/oracle.py --disc 9 --harness EXE --renderer vulkan   # the Vulkan renderer

For each disc this builds the probe from source (buildN.py --no-disc, the console's
own hashes baked in, so the disc's dumps are of the blocks that differ from it),
runs it in probe_harness until its tests are done (PROBE_STOP_AT_DONE=1; the same
payload as build-dcprobeN/run_final/raw.bin), and compares the payload with the
console's (results/hwN_2026-12-13_payload.dat) element by element:

  img:LABEL:B   4 x 4 block B of a hashed render target (hash equality)
  w:NAME        a register or result word, exact (some masked: MASKED_WORDS)
  t:NAME        a timing word: equal within a tolerance, and a timeout only matches a timeout
  rule:NAME     discs 8-9: a rule fitted to the console's pixels (probe8_fit / probe9_fit):
                ours matches when it misses the rule no more often than the console does

Every element that differs is then looked up in oracle_expect.json:
  excluded  the console's value is not a valid measurement (probe bugs, timeouts); not checked
  known     a known difference, tied to d2.md's final fix list (item N) or marked as not on it;
            only the elements recorded under "differ" are expected to differ
  NEW       anything else: the test fails
An element recorded as differing that now matches is reported as FIXED (the test
passes and asks for --prune).  Exit status: 0 = no NEW difference, 1 = NEW, 2 = error.
"""
import argparse
import fnmatch
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import qr_decode6 as q  # noqa: E402

DISCS = (6, 7, 8, 9, 10)
HW_PAYLOAD = {n: os.path.join(HERE, "results", f"hw{n}_2026-12-13_payload.dat") for n in DISCS}
HW_PAYLOAD[10] = os.path.join(HERE, "results", "hw10_2026-12-15_payload.dat")
EXPECT_FILE = os.path.join(HERE, "oracle_expect.json")
TIME_TOL = 0.15            # timing words: within 15 % of the console
TIMEOUT = 0xFFFFFFFF


# ---------------------------------------------------------------------------
# what each result word is
# ---------------------------------------------------------------------------
CLOCK_WORDS = {"RTC_cyc": 1e-4, "RTC_tmu": 1e-4}          # disc 9: one RTC second, within 100 ppm
TIME_WORDS = {"cycles", "taend", "dmaend", "progress", "sh4ops", "fiqs", "window_cyc", "VBL120_cyc", "VBL120_tmu"}
SKIP_WORDS = {"R_SPG_STATUS": "the scanline when the register was read"}
# ISTNRM: bits 3-5 (vblank / hblank) and 12-15 (Maple, G1 / G2 DMA) depend on when it was read
# and on the drive and pads; the render, list-end and DMA bits are compared
MASKED_WORDS = {"ISTNRM": 0xFFFF0FC7, "R_IST_clr": 0xFFFF0FC7, "R_IST_post": 0xFFFF0FC7,
                "R_IST_end": 0xFFFF0FC7, "cpsr": 0xDFFFFFFF}   # ARM7 reset CPSR: C varies run to run


def word_kind(name):
    """-> ("w", mask) exact | ("t", tolerance) timing | ("skip", why)"""
    if name in SKIP_WORDS:
        return "skip", SKIP_WORDS[name]
    if name in CLOCK_WORDS:
        return "t", CLOCK_WORDS[name]
    if (name in TIME_WORDS or name.endswith(("_push", "_wait"))
            or name.rsplit("_", 1)[-1] in ("b0", "b1", "b2")):
        return "t", TIME_TOL
    return "w", MASKED_WORDS.get(name, 0xFFFFFFFF)


def is_hash_word(name):
    head, _, tail = name.rpartition("_h")
    return bool(head) and tail.isdigit()


# ---------------------------------------------------------------------------
# elements
# ---------------------------------------------------------------------------
class El:
    __slots__ = ("case", "area", "elem", "hw", "ours", "equal", "hwval")

    def __init__(self, case, area, elem, hw, ours, equal, hwval=None):
        self.case, self.area, self.elem, self.hw, self.ours, self.equal = case, area, elem, hw, ours, equal
        self.hwval = hwval


def word_elements(hw, ours):
    out = []
    for i, c in enumerate(hw.cases):
        oc = ours.cases[i]
        if oc["name"] != c["name"]:
            raise SystemExit(f"case {i}: console {c['name']}, ours {oc['name']}: not the same disc")
        for idx, lbl, hh in c["hashes"]:
            oh = [h for j, l2, h in oc["hashes"] if l2 == lbl][0]
            for b in range(16):
                out.append(El(c["name"], c["area"], f"img:{lbl}:{b}", f"{hh[b]:08X}", f"{oh[b]:08X}", hh[b] == oh[b]))
        for k, nm in enumerate(c["names"]):
            if is_hash_word(nm):
                continue
            a, b = c["words"][k], oc["words"][k]
            kind, arg = word_kind(nm)
            if kind == "skip":
                continue
            if kind == "w":
                eq = (a & arg) == (b & arg)
            elif TIMEOUT in (a, b):
                eq = a == b
            else:
                eq = abs(b - a) <= arg * max(a, 1)
            out.append(El(c["name"], c["area"], f"{kind}:{nm}", f"{a:08X}", f"{b:08X}", eq, a))
    return out


def rule_rows(disc):
    """-> [(rule name, case name, function(payload) -> (misses, total))] from probe8_fit / probe9_fit"""
    if disc == 8:
        import probe8_fit as f
        rows = [(n, n, lambda p, n=n: f.check_addr(p, n))
                for n in ("ADDR_1TO1_HO7", "ADDR_1TO1_HO0", "ADDR_SUB_HO7", "ADDR_SUB_HO0", "ADDR_MIN")]
        rows.append(("BILINEAR", "BILINEAR", f.check_bilinear))
        rows += [(n, n, lambda p, n=n: f.check_shade(p, n))
                 for n in ("SHADE_MODULATE", "SHADE_DECAL_ALPHA", "SHADE_MOD_ALPHA", "SHADE_MOD_OFFSET")]
        rows += [(f"FOG_{d:04X}", f"FOG_{d:04X}", lambda p, d=d: f.check_fog(p, d))
                 for d in (0xFF07, 0x8000, 0xC0FD, 0x810A)]
        rows.append(("GOURAUD", "GOURAUD", f.check_gouraud))
        return rows
    if disc == 9:
        import probe9_fit as f
        rows = [("BLEND", "BLEND", f.check_blend),
                ("DITHER_565", "DITHER_565", lambda p: f.check_dither(p, "DITHER_565")),
                ("DITHER_4444", "DITHER_4444", lambda p: f.check_dither(p, "DITHER_4444")),
                ("FOG_BLEND", "FOG_BLEND", f.check_fog_blend), ("FOG_INTERP", "FOG_INTERP", f.check_fog_interp),
                ("BILIN32", "BILIN32", lambda p: f.check_bilinear(p, "BILIN32")),
                ("BILIN4", "BILIN4", lambda p: f.check_bilinear(p, "BILIN4"))]
        for h in (0, 1, 2, 4):
            rows.append((f"HO_{h}_bilinear", f"HO_{h}", lambda p, h=h: f.check_bilinear(p, f"HO_{h}", h)))
            rows.append((f"HO_{h}_point", f"HO_{h}", lambda p, h=h: f.check_point(p, f"HO_{h}", h)))
        return rows
    return []


def rule_elements(disc, hw, ours):
    area = {c["name"]: c["area"] for c in hw.cases}
    out = []
    for rule, case, fn in rule_rows(disc):
        hm, tot = fn(hw)
        om, _ = fn(ours)
        out.append(El(case, area[case], f"rule:{rule}", f"{hm}/{tot} miss", f"{om}/{tot} miss", om <= hm))
    return out


# The console's VGA field in SH-4 cycles: 199,494,333 Hz / 59.9383 Hz, the field rate
# discs 2-4 and 9 measured by the RTC (hardware-probes.md; d2.md fix item 12).  The
# payload's own vblank count cannot give it (VBL120 is short by a fraction of a field,
# lessons.md 28), so ours is read from the harness's "[spg] timing" log line.
VGA_FIELD_CYCLES = 3328330


def log_elements(disc, hw, log):
    if disc != 9 or not log or not os.path.exists(log):
        return []
    import re
    cyc = None
    with open(log, errors="replace") as f:
        for line in f:
            m = re.search(r"\[spg\] timing: 525 lines, (\d+) cycles a field", line)
            if m and "(interlaced)" not in line:
                cyc = int(m.group(1))
    if cyc is None:
        return []
    area = {c["name"]: c["area"] for c in hw.cases}
    return [El("TIMING", area["TIMING"], "log:VGA_field_cycles", str(VGA_FIELD_CYCLES), str(cyc),
               cyc == VGA_FIELD_CYCLES)]


# Disc 10 (ARM7 / AICA timing, FIQ, TA sizes, small renders) is compared as the numbers
# probe10_fit.py derives from its words, each with its own tolerance:
ARM_TOL = 0.02             # ARM7 cycles per kernel iteration, main-loop passes: 2 % (the
                           # console's resolution is 0.2-0.4 cycle in 130-325)
RATE_TOL = 1e-3            # the sample clock and the timers' tick rates: 0.1 %


def disc10_elements(hw, ours):
    """-> [El] for disc 10 (hardware-probes.md "Probe disc 10 on hardware")"""
    import probe10_fit as f
    import probe10_gen as gen
    H, O = f.by_name(hw), f.by_name(ours)
    out = []

    def add(case, elem, hv, ov, eq, hwval=None):
        out.append(El(case, H[case]["area"], elem, hv, ov, bool(eq), hwval))

    def word(case, name, mask=0xFFFFFFFF):
        a, b = H[case]["vals"][name], O[case]["vals"][name]
        add(case, f"w:{name}", f"{a:08X}", f"{b:08X}", (a & mask) == (b & mask), a)

    def near(x, y, tol):
        return x is not None and y is not None and abs(y - x) <= tol * max(abs(x), 1e-9)

    for k in H["BOOT"]["vals"]:
        word("BOOT", k)
    # CA: the sample clock against the SH-4's, and how CA steps between reads
    hz, _ = f.ca_rate(H["CA_SPARSE"], 64)
    ohz, _ = f.ca_rate(O["CA_SPARSE"], 64)
    add("CA_SPARSE", "t:rate_hz", f"{hz:.1f}", f"{ohz:.1f}", near(hz, ohz, RATE_TOL))
    for nm, n in (("CA_SPARSE", 64), ("CA_DENSE", 128)):
        _, st = f.ca_rate(H[nm], n)
        _, ost = f.ca_rate(O[nm], n)
        fmt = lambda s: " ".join(f"+{d}:{k}" for d, k in sorted(s.items()))  # noqa: E731
        # back to back (DENSE) the console's CA moves by 0 or 1; 25,000 cycles apart (SPARSE)
        # by 88 or 89: ours must step no more unevenly than the console's
        add(nm, "rule:steps", fmt(st), fmt(ost), max(ost) - min(ost) <= max(st) - min(st) and max(ost) > 0)
    # timers: tick rate, overflow count, and the register read back
    for c in f.cases(hw, "timers"):
        nm = c["name"]
        rows, orows = f.timer_rows(c)[0], f.timer_rows(O[nm])[0]
        for (t, pr, cnt, _, _, _, _, rate), (_, _, ocnt, _, _, _, _, orate) in zip(rows, orows):
            add(nm, f"t:{t}_rate", f"{rate or 0:.2f}", f"{orate or 0:.2f}", near(rate, orate, RATE_TOL))
            add(nm, f"t:{t}_count", str(cnt), str(ocnt), abs(cnt - ocnt) <= 1, cnt)
            word(nm, f"{t}_rb_first")
            word(nm, f"{t}_rb_end")
        word(nm, "SCIPD")
        word(nm, "MCIPD")
    # TPHASE: from writing 0xFF to the overflow, in samples: within one prescaled tick
    # (the prescaler runs free) and half a sample
    for c in f.cases(hw, "tphase"):
        nm, p = c["name"], int(c["name"][-1])
        lim = 2 ** p + 0.5
        sm = lambda v: [v[f"dt{k}"] / f.CPU_HZ * f.FS_NOMINAL for k in range(12)]  # noqa: E731
        hs, os_ = sm(c["vals"]), sm(O[nm]["vals"])
        add(nm, "rule:within_tick", f"{min(hs):.2f}..{max(hs):.2f} smp", f"{min(os_):.2f}..{max(os_):.2f} smp",
            max(os_) <= lim and min(os_) >= 0)
    # ARM7 kernels: cycles per iteration
    orows = {r[0]: r for r in f.kernel_rows(ours)}
    for nm, _, _, _, done, _, cyc, und, _ in f.kernel_rows(hw):
        o = orows[nm]
        add(f"ARM_{nm}", "t:cycles", f"{cyc:.2f}" if done else "NOT DONE", f"{o[6]:.2f}" if o[4] else "NOT DONE",
            done and o[4] and near(cyc, o[6], ARM_TOL))
        add(f"ARM_{nm}", "w:undefs", str(und), str(o[7]), und == o[7])
    # FIQ: finished or stormed, FIQ count, main-loop passes, L, SCIPD, the timer read back
    for c in f.cases(hw, "fiq"):
        nm = c["name"]
        v, _, fq = f.fiq_vals(c)
        ov, _, ofq = f.fiq_vals(O[nm])
        hd, od = v["done"] == gen.DONE, ov["done"] == gen.DONE
        add(nm, "w:done", "done" if hd else "storm", "done" if od else "storm", hd == od)
        add(nm, "t:fiqs", str(fq) if hd else "storm", str(ofq) if od else "storm", (hd and od and fq == ofq) or
            (not hd and not od), fq)
        if hd:
            add(nm, "t:mainloop", str(v["mainloop"]), str(ov["mainloop"]),
                od and near(v["mainloop"], ov["mainloop"], ARM_TOL))
        for k in ("lastL", "L_end", "SCIPD", "timer_end"):
            word(nm, k)
    for c in f.cases(hw, "fiq", "FQ_RING"):
        nm = c["name"]

        def ring(v):
            ents = [(v[f"r{k}_main"], v[f"r{k}_ca"] & 0xFFFF, v[f"r{k}_tmr"] & 0xFF) for k in range(64)]
            ents = [e for e in ents if e != (0, 0, 0)]
            dm = [b[0] - a[0] for a, b in zip(ents, ents[1:])]
            dc = sorted({(b[1] - a[1]) & 0xFFFF for a, b in zip(ents, ents[1:])})
            return (sum(dm) / len(dm) if dm else 0.0), dc, sorted({e[2] for e in ents})
        hm, hc, ht = ring(c["vals"])
        om, oc, ot = ring(O[nm]["vals"])
        add(nm, "t:passes_between", f"{hm:.2f}", f"{om:.2f}", near(hm, om, ARM_TOL))
        add(nm, "rule:ca_steps", str(hc), str(oc), hc == oc)
        add(nm, "rule:timer_at_entry", str(ht), str(ot), ht == ot)
    # TA: parameter words per polygon, the end-of-list time, the object list, NEXT_OPB
    for c in f.cases(hw, "tasize"):
        nm = c["name"]
        v, ov = c["vals"], O[nm]["vals"]
        w, ow = f.s32(v["TA_ITP_CURRENT"] - v["ITP_before"]) // 4, f.s32(ov["TA_ITP_CURRENT"] - ov["ITP_before"]) // 4
        add(nm, "w:param_words", str(w), str(ow), w == ow, w)
        a, b = v["TA_wait"], ov["TA_wait"]
        add(nm, "t:TA_wait", f"{a:08X}", f"{b:08X}", a == b if TIMEOUT in (a, b) else near(a, b, TIME_TOL), a)
        for k in ("TA_isterr", "TA_NEXT_OPB", "ol0", "ol1"):
            word(nm, k)
    # render-done: microseconds from STARTRENDER to ISTNRM bits 0 / 1 / 2, both renders
    for c in f.cases(hw, "render"):
        nm = c["name"]
        for k in ("R_b0", "R_b1", "R_b2", "R2_b0", "R2_b1", "R2_b2"):
            a, b = c["vals"][k], O[nm]["vals"][k]
            eq = a == b if TIMEOUT in (a, b) else abs(b - a) <= TIME_TOL * max(a, 1)
            add(nm, f"t:{k}", f"{a:08X}", f"{b:08X}", eq, a)
        word(nm, "R_isterr")
    return out


def elements(disc, hw, ours, log=None):
    if disc == 10:
        return disc10_elements(hw, ours)
    return word_elements(hw, ours) + rule_elements(disc, hw, ours) + log_elements(disc, hw, log)


# ---------------------------------------------------------------------------
# expectations
# ---------------------------------------------------------------------------
def disc_ok(spec, disc):
    d = spec.get("disc", "*")
    return d == "*" or d == disc or (isinstance(d, list) and disc in d)


def any_glob(value, pats):
    return any(fnmatch.fnmatchcase(value, p) for p in (pats if isinstance(pats, list) else [pats]))


def pat_ok(spec, disc, el):
    """spec: disc (number, list or "*"), case / area / elem (glob or list of globs), hw (hex value)"""
    if not disc_ok(spec, disc):
        return False
    if not any_glob(el.case, spec.get("case", "*")) or not any_glob(el.area, spec.get("area", "*")):
        return False
    if not any_glob(el.elem, spec.get("elem", "*")):
        return False
    if "hw" in spec and (el.hwval is None or el.hwval != int(spec["hw"], 16)):
        return False
    return True


def encode_differ(elems):
    """sorted element names -> one compact string: img blocks become label=hex mask"""
    masks, rest = {}, []
    for e in elems:
        if e.startswith("img:"):
            _, lbl, b = e.split(":")
            masks[lbl] = masks.get(lbl, 0) | 1 << int(b)
        else:
            rest.append(e)
    return " ".join([f"img:{lbl}={m:04X}" for lbl, m in sorted(masks.items())] + sorted(rest))


def decode_differ(s):
    out = set()
    for tok in s.split():
        if tok.startswith("img:") and "=" in tok:
            lbl, m = tok[4:].split("=")
            out |= {f"img:{lbl}:{b}" for b in range(16) if int(m, 16) >> b & 1}
        else:
            out.add(tok)
    return out


RENDERERS = ("software", "vulkan")


def differ_key(renderer):
    """each renderer keeps its own record of the elements that differ from the console"""
    return "differ" if renderer == "software" else f"differ_{renderer}"


class Expect:
    """known / excluded rules are shared; an entry with "renderer" applies to that renderer only"""

    def __init__(self, path=EXPECT_FILE, renderer="software"):
        self.path, self.renderer = path, renderer
        with open(path, encoding="utf-8") as f:
            self.data = json.load(f)
        self.key = differ_key(renderer)
        self.differ = {k: decode_differ(v) for k, v in self.data.get(self.key, {}).items()}

    def applies(self, entry):
        r = entry.get("renderer", "*")
        return r == "*" or r == self.renderer

    def excluded(self, disc, el):
        for x in self.data["excluded"]:
            if self.applies(x) and pat_ok(x, disc, el):
                return x
        return None

    def known(self, disc, el):
        for k in self.data["known"]:
            if self.applies(k) and any(pat_ok(m, disc, el) for m in k["match"]):
                return k
        return None

    def recorded(self, disc, el):
        return el.elem in self.differ.get(f"{disc}/{el.case}", ())

    def save(self):
        self.data[self.key] = {k: encode_differ(v) for k, v in sorted(self.differ.items(),
                               key=lambda kv: (int(kv[0].split("/")[0]), kv[0])) if v}
        # one entry per line, so diffs of the file stay readable
        dump = lambda v: json.dumps(v, ensure_ascii=False)  # noqa: E731
        parts = []
        for key, val in self.data.items():
            if isinstance(val, list):
                body = ",\n".join("  " + dump(v) for v in val)
                parts.append(f" {dump(key)}: [\n{body}\n ]")
            elif isinstance(val, dict):
                body = ",\n".join(f"  {dump(k)}: {dump(v)}" for k, v in val.items())
                parts.append(f" {dump(key)}: {{\n{body}\n }}" if val else f" {dump(key)}: {{}}")
            else:
                parts.append(f" {dump(key)}: {dump(val)}")
        with open(self.path, "w", encoding="utf-8", newline="\n") as f:
            f.write("{\n" + ",\n".join(parts) + "\n}\n")


def item_text(k):
    if k is None:
        return "-"
    items = k.get("items") or []
    return ("item " + "/".join(map(str, items))) if items else "not on the fix list"


def classify(disc, els, ex):
    """-> list of (status, El, expectation entry); status match/known/fixed/excluded/new"""
    out = []
    for el in els:
        x = ex.excluded(disc, el)
        if x is not None:
            out.append(("excluded", el, x))
            continue
        k = ex.known(disc, el)
        rec = ex.recorded(disc, el)
        if el.equal:
            out.append(("fixed" if rec else "match", el, k))
        elif rec and k is not None:
            out.append(("known", el, k))
        else:
            out.append(("new", el, k))
    return out


# ---------------------------------------------------------------------------
# running a disc
# ---------------------------------------------------------------------------
class NoVulkan(Exception):
    """--renderer vulkan on a machine without a usable Vulkan device: the test is skipped"""


# the Vulkan renderer as the oracle runs it: 1x internal resolution (the native readback
# is then the picture itself, no box reduction), no MSAA, the per-pixel translucency
# sort on (the default), the game's own texture filtering, no presenter effects
VULKAN_ENV = {"ILLBLEED_RENDERER": "vulkan", "ILLBLEED_SCALE": "1", "ILLBLEED_AA": "off", "ILLBLEED_OIT": "1",
              "ILLBLEED_TEXFILTER": "game", "ILLBLEED_SMOOTH_TEXTURES": "0", "ILLBLEED_VK_GUARD": "0",
              "ILLBLEED_ASPECT": "4:3"}


def run_disc(disc, harness, work, timeout, renderer="software"):
    """build disc N from source, run it in the harness -> path of its raw.bin"""
    d = os.path.join(work, f"d{disc}" if renderer == "software" else f"d{disc}-{renderer}")
    run = os.path.join(d, "run")
    shutil.rmtree(run, ignore_errors=True)
    os.makedirs(run)
    hw = q.load_raw(HW_PAYLOAD[disc])
    exp = os.path.join(d, "expect_hw.json")
    with open(exp, "w") as f:
        json.dump(hw.expect_json(), f)
    t0 = time.time()
    flags = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
    b = subprocess.run([sys.executable, "-I", os.path.join(HERE, f"build{disc}.py"), "--out", os.path.join(d, "build"),
                        "--no-disc", "--expect", exp], capture_output=True, text=True, creationflags=flags)
    if b.returncode:
        sys.stderr.write(b.stdout + b.stderr)
        raise SystemExit(f"disc {disc}: build{disc}.py failed")
    t1 = time.time()
    env = dict(os.environ)
    # headless, no settings file, the software (reference) renderer: no GPU, and the
    # renderer d2.md's fix list is written against; the VMU file stays in the run folder
    env.update({"ILLBLEED_WINDOW": "0", "ILLBLEED_HOST_INPUT": "0", "ILLBLEED_AUDIO": "null",
                "ILLBLEED_INI": "none", "ILLBLEED_RENDERER": "software", "PROBE_DUMP_DIR": run,
                "PROBE_STOP_AT_DONE": "1", "ILLBLEED_VMU": os.path.join(run, "vmu_a1.bin"),
                "ILLBLEED_INTERP_LOG": os.path.join(run, "interp_entries.txt")})
    env.setdefault("ILLBLEED_PVR_THREADS", "1")
    env.setdefault("ILLBLEED_TEX_THREADS", "1")
    for k in ("ILLBLEED_CPI", "ILLBLEED_ARM_COST", "ILLBLEED_G2_COST", "ILLBLEED_FAST_BOOT"):
        env.pop(k, None)              # the runtime's own defaults: what the game runs with
    if renderer == "vulkan":
        env.update(VULKAN_ENV)
    with open(os.path.join(run, "out.txt"), "w") as fo, open(os.path.join(run, "err.txt"), "w") as fe:
        p = subprocess.Popen([harness, os.path.join(d, "build", "1ST_READ.BIN"), os.path.join(run, "final.bmp")],
                             stdout=fo, stderr=fe, env=env, cwd=run, creationflags=flags)
        try:
            rc = p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            raise SystemExit(f"disc {disc}: the harness did not finish in {timeout} s (see {run}/err.txt)")
    raw = os.path.join(run, "raw.bin")
    if renderer == "vulkan":
        with open(os.path.join(run, "err.txt"), errors="replace") as f:
            log = f.read()
        if "[pvr] renderer: Vulkan" not in log:
            raise NoVulkan(f"disc {disc}: the harness did not start the Vulkan renderer (no usable device?)")
    if rc != 0 or not os.path.exists(raw):
        with open(os.path.join(run, "err.txt")) as f:
            sys.stderr.write("".join(f.readlines()[-20:]))
        raise SystemExit(f"disc {disc}: the harness failed (exit {rc}); no payload")
    print(f"disc {disc}: built in {t1 - t0:.1f} s, ran in {time.time() - t1:.1f} s")
    return raw


# ---------------------------------------------------------------------------
# output
# ---------------------------------------------------------------------------
STATUSES = ("match", "known", "fixed", "excluded", "new")


def print_disc(disc, res, verbose=False):
    areas = {}
    for st, el, _ in res:
        areas.setdefault(el.area, dict.fromkeys(STATUSES, 0))[st] += 1
    print(f"\n== disc {disc}: {len(res)} elements vs the console")
    print(f"   {'area':10} " + " ".join(f"{s:>8}" for s in STATUSES))
    for a, cnt in areas.items():
        print(f"   {a:10} " + " ".join(f"{cnt[s]:8d}" for s in STATUSES))
    tot = {s: sum(1 for r in res if r[0] == s) for s in STATUSES}
    print(f"   {'total':10} " + " ".join(f"{tot[s]:8d}" for s in STATUSES))
    shown = ("new", "fixed", "known", "excluded") if verbose else ("new", "fixed")
    for want in shown:
        groups = {}
        for st, el, k in res:
            if st == want:
                label = (k["why"][:50] + "...") if st == "excluded" else (
                    f"{item_text(k)}: {k['id']}" if k else "no known rule covers it")
                groups.setdefault((el.case, label), []).append(el)
        for (case, label), els in groups.items():
            tag = {"new": "NEW", "fixed": "FIXED", "known": "known", "excluded": "excl."}[want]
            print(f"   {tag:5} {case}: {encode_differ([e.elem for e in els])}  [{label}]")
            for e in els:
                if want in ("new", "fixed") and not e.elem.startswith("img:"):
                    print(f"            {e.elem}: console {e.hw}, ours {e.ours}")
    if tot["fixed"]:
        print("   FIXED elements now equal the console: run --prune to drop them from oracle_expect.json")
    if tot["new"]:
        print("   NEW elements: not recorded as known differences (a regression, or a change to review)")
    return tot


def report(results, ex):
    """markdown: the rules table, then counts per disc and area, then known differences per fix item"""
    lines = ["**Hardware oracle (`tools/dc_timing_probe/oracle.py`): our runtime against the console**", "",
             "Rules fitted to the console's pixels (discs 8-9; misses = pixels or channels off the rule):", "",
             "| Rule | Disc | Console misses | Ours misses | Ours | Fix item |", "|---|---|---|---|---|---|"]
    for disc, res in results:
        for st, el, k in res:
            if el.elem.startswith("rule:"):
                verdict = {"match": "matches", "fixed": "matches (fixed)", "known": "differs",
                           "new": "differs (NEW)", "excluded": "excluded"}[st]
                lines.append(f"| {el.elem[5:]} | {disc} | {el.hw.split()[0]} | {el.ours.split()[0]} | {verdict} "
                             f"| {item_text(k) if k else '-'} |")
    lines += ["", "Elements per disc and area (4 x 4 image blocks, register and result words, timings, rules):", "",
              "| Disc | Area | Checked | Match console | Known difference | Excluded | NEW |", "|---|---|---|---|---|---|---|"]
    per_item = {}
    for disc, res in results:
        areas = {}
        for st, el, k in res:
            a = areas.setdefault(el.area, dict.fromkeys(STATUSES, 0))
            a[st] += 1
            if st == "known":
                key = item_text(k) + ": " + k["id"]
                per_item[key] = per_item.get(key, 0) + 1
        for a, c in areas.items():
            chk = c["match"] + c["fixed"] + c["known"] + c["new"]
            lines.append(f"| {disc} | {a} | {chk} | {c['match'] + c['fixed']} | {c['known']} | {c['excluded']} "
                         f"| {c['new']} |")
    lines += ["", "Known differences by fix-list item (elements):", "", "| Fix item | Elements |", "|---|---|"]

    def order(kv):   # d2.md's items by number, then disc 10's ("p10.N", hardware-probes.md)
        t = kv[0]
        if not t.startswith("item "):
            return (2, 0.0, "")
        first = t.split()[1].split("/")[0].rstrip(":")
        return (0, float(first), "") if first.isdigit() else (1, 0.0, first)
    for key, n in sorted(per_item.items(), key=order):
        lines.append(f"| {key} | {n} |")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--disc", type=int, action="append", choices=DISCS, help="disc(s); default all")
    ap.add_argument("--harness", help="probe_harness.exe (the CMake target probe_harness)")
    ap.add_argument("--work", default=os.path.join(os.getcwd(), "oracle_work"), help="build / run directory")
    ap.add_argument("--ours", help="compare this payload instead of running the harness (one --disc)")
    ap.add_argument("--timeout", type=int, default=240, help="harness time limit per disc, seconds")
    ap.add_argument("--report", nargs="?", const="-", help="write the match table (markdown) to a file or -")
    ap.add_argument("--prune", action="store_true", help="drop recorded differences that now match")
    ap.add_argument("--update", action="store_true",
                    help="record every difference a known rule explains (review the NEW list first)")
    ap.add_argument("--expect", default=EXPECT_FILE)
    ap.add_argument("--renderer", choices=RENDERERS, default="software",
                    help="the renderer the harness runs (vulkan: 1x, no MSAA; exit 77 without a Vulkan device)")
    ap.add_argument("-v", "--verbose", action="store_true", help="list known and excluded elements too")
    a = ap.parse_args()
    discs = a.disc or list(DISCS)
    if a.ours and len(discs) != 1:
        ap.error("--ours needs exactly one --disc")
    ex = Expect(a.expect, a.renderer)
    results = []
    for disc in discs:
        if a.ours:
            raw = a.ours
        elif a.harness:
            raw = run_disc(disc, os.path.abspath(a.harness), os.path.abspath(a.work), a.timeout, a.renderer)
        else:
            sub = f"d{disc}" if a.renderer == "software" else f"d{disc}-{a.renderer}"
            raw = os.path.join(os.path.abspath(a.work), sub, "run", "raw.bin")
            if not os.path.exists(raw):
                raise SystemExit(f"disc {disc}: no {raw}; give --harness to run it, or --ours")
        hw, ours = q.load_raw(HW_PAYLOAD[disc]), q.load_raw(raw)
        log = None if a.ours else os.path.join(os.path.dirname(raw), "err.txt")
        res = classify(disc, elements(disc, hw, ours, log), ex)
        results.append((disc, res))
        if a.update or a.prune:
            for st, el, k in res:
                key = f"{disc}/{el.case}"
                if st == "fixed":
                    ex.differ.get(key, set()).discard(el.elem)
                elif st == "new" and a.update and k is not None:
                    ex.differ.setdefault(key, set()).add(el.elem)
    failed = False
    for disc, res in results:
        tot = print_disc(disc, res, a.verbose)
        failed |= tot["new"] > 0
    if a.update or a.prune:
        ex.save()
        print(f"\nwrote {a.expect}")
        results = [(d, classify(d, [el for _, el, _ in r], Expect(a.expect, a.renderer))) for d, r in results]
        failed = any(st == "new" for _, r in results for st, _, _ in r)
        if failed:
            print("still NEW (no known rule in oracle_expect.json covers them: add one with its fix item first):")
            for d, r in results:
                for st, el, _ in r:
                    if st == "new":
                        print(f"   disc {d} {el.case} {el.elem}: console {el.hw}, ours {el.ours}")
    if a.report:
        text = report(results, ex)
        if a.report == "-":
            print("\n" + text)
        else:
            with open(a.report, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            print(f"wrote {a.report}")
    if failed:
        print("\nORACLE: NEW difference(s) from the console (see above): a regression, or a change that needs "
              "a reviewed entry in oracle_expect.json")
        return 1
    fixed = sum(1 for _, r in results for st, _, _ in r if st == "fixed")
    print(f"\nORACLE: OK - no new difference from the console" +
          (f"; {fixed} known difference(s) now match: run with --prune" if fixed else ""))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except NoVulkan as e:            # no Vulkan device here: skipped (CTest SKIP_RETURN_CODE 77)
        print(f"SKIP: {e}")
        sys.exit(77)
    except SystemExit as e:         # a message (build or harness failure, bad payload): exit 2
        if isinstance(e.code, str):
            print(e.code, file=sys.stderr)
            sys.exit(2)
        raise
    except Exception:                # a crash of the oracle itself is an error too, not a NEW difference
        import traceback
        traceback.print_exc()
        sys.exit(2)
