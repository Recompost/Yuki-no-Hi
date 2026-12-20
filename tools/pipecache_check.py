#!/usr/bin/env python3
"""The pipeline cache across versions, end to end (pipecache.h, pvr_vk.c
"Pipeline cache and warm-up").

  python -I tools/pipecache_check.py --exe build/illbleed.exe [--vblanks N] [--keep DIR]

Run 1 boots headless on Vulkan with an empty cache file and writes it.  Then
synthetic files stand for other builds:
  - another shader digest, the same key layout (an update): the key list is
    kept and the warm-up builds every listed pipeline at start ("N of N",
    N > 0), with the cache data reused; the file is rewritten with this
    build's digest;
  - the old "ILBPIPE1" format with another digest (Yuki no Hi 0.5.2's file after
    an update): likewise, keys and data kept;
  - another key layout: the whole file is ignored, 0 pipelines listed.
Then `illbleed.exe --build-pipelines` (setup's install-time pass) with
msaa4: every pipeline listed and built without running the game; a boot
after it warms them all from the file's data (msaa4; with anti-aliasing off,
all but the MSAA ones) and builds none in play; with another driver in the
header the data is dropped, the keys kept and compiled by the warm-up.
Without a disc image (ILLBLEED_GDI or extracted/disc_image.txt) or a Vulkan
device the check SKIPs (77).  Every run is headless, host input off, no
sound, in a temporary directory (or --keep).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "extracted", "files", "1ST_READ.BIN")
SKIP = 77
OFF_SHADER, OFF_KEYS_DIGEST = 40, 48   # pipecache.h pc_header (test_pipecache checks the offsets)
OFF_DRIVER = 20                        # pc_header.driver
V2_MAGIC, V1_MAGIC = b"ILBPIPE2", b"ILBPIPE1"
CACHE_LINE = r"\[vk\] pipeline cache .*?: ((?:none yet|cache data|keys|another|not a|unreadable).*), (\d+) pipelines listed"


def disc_found():
    gdi = os.environ.get("ILLBLEED_GDI", "")
    if gdi:
        return os.path.exists(gdi)
    txt = os.path.join(REPO, "extracted", "disc_image.txt")
    if not os.path.exists(txt):
        return False
    with open(txt, encoding="utf-8-sig") as f:
        p = f.readline().strip()
    return bool(p) and os.path.exists(p if os.path.isabs(p) else os.path.join(REPO, "extracted", p))


def keys_of(path):
    """the key list: 11 kinds (pvr_vk.c PCK_*) of 128 bits"""
    with open(path, "rb") as f:
        b = f.read(OFF_KEYS_DIGEST + 8 + 176)
    q = struct.unpack_from("<22Q", b, OFF_KEYS_DIGEST + 8)
    return [bin(q[2 * k]).count("1") + bin(q[2 * k + 1]).count("1") for k in range(11)]


def msaa_keys(path):
    """listed MSAA pipelines (PCK_MS_* = kinds 4..10)"""
    return sum(keys_of(path)[4:]) if os.path.exists(path) else 0


def run(exe, work, cache, tag, vblanks, extra=None, args=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("ILLBLEED_") or k == "ILLBLEED_GDI"}
    env.update({
        "ILLBLEED_RTC": "1000000000", "ILLBLEED_INI": "none", "ILLBLEED_FAST": "1",
        "ILLBLEED_WINDOW": "0", "ILLBLEED_AUDIO": "null", "ILLBLEED_HOST_INPUT": "0",
        "ILLBLEED_OUTPUT_SIZE": "640x480", "ILLBLEED_RENDERER": "vulkan",
        "ILLBLEED_PIPELINE_CACHE": cache, "ILLBLEED_EXIT_AFTER_VBLANKS": str(vblanks),
        "ILLBLEED_VMU": os.path.join(work, "vmu.bin"),
        "ILLBLEED_SAVESTATE_DIR": work, "ILLBLEED_BUGREPORT_DIR": os.path.join(work, "bugreports"),
    })
    env.update(extra or {})
    flags = 0x4000 if os.name == "nt" else 0   # BELOW_NORMAL_PRIORITY_CLASS
    p = subprocess.run([exe] + (args or [BINARY]), cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=600, creationflags=flags)
    log = p.stdout.decode("utf-8", "replace").splitlines()
    with open(os.path.join(work, tag + ".log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log) + "\n")
    return p.returncode, log


def line(log, pat):
    for ln in log:
        m = re.search(pat, ln)
        if m:
            return m
    return None


def to_v1(b, digest):
    """the v2 file as the old format wrote it: no key digest field"""
    return V1_MAGIC + b[8:OFF_SHADER] + struct.pack("<Q", digest) + b[OFF_KEYS_DIGEST + 8:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--vblanks", type=int, default=900)
    ap.add_argument("--keep")
    a = ap.parse_args()
    if not disc_found() or not os.path.exists(BINARY):
        print("SKIP: no disc image (ILLBLEED_GDI or extracted/disc_image.txt)")
        return SKIP
    work = a.keep or tempfile.mkdtemp(prefix="pipecache_")
    os.makedirs(work, exist_ok=True)
    cache = os.path.join(work, "pipelines.bin")
    fails = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what)
        if not ok:
            fails.append(what)

    try:
        if os.path.exists(cache):
            os.remove(cache)
        rc, log = run(a.exe, work, cache, "1-fresh", a.vblanks)
        if line(log, r"\[vk\] Vulkan unavailable") or not line(log, r"\[vk\] Vulkan backend on"):
            print("SKIP: no Vulkan device")
            return SKIP
        check(rc == 0, "fresh run: exit code %d" % rc)
        check(line(log, r"\[vk\] pipeline cache .*: none yet, 0 pipelines listed") is not None, "fresh run: no cache yet")
        if not os.path.exists(cache):
            check(False, "fresh run: the cache file was written")
            return 1
        with open(cache, "rb") as f:
            good = f.read()
        check(good[:8] == V2_MAGIC, "the file is in the new format (%r)" % good[:8])
        shader = good[OFF_SHADER:OFF_SHADER + 8]

        # the same build again: everything from the file
        rc, log = run(a.exe, work, cache, "2-same", a.vblanks)
        m = line(log, CACHE_LINE)
        n = int(m.group(2)) if m else 0
        check(m is not None and m.group(1) == "cache data and keys" and n > 0,
              "same build: %s" % (m.group(0) if m else "no cache line"))
        w = line(log, r"\[vk\] pipeline warm-up: (\d+) of (\d+) listed pipelines built")
        check(w is not None and int(w.group(1)) == n and int(w.group(2)) == n, "same build: warm-up %s" % (w.group(0) if w else "missing"))

        # another shader digest, the same key layout
        with open(cache, "rb") as f:
            cur = bytearray(f.read())
        cur[OFF_SHADER] ^= 0x5A
        with open(cache, "wb") as f:
            f.write(cur)
        rc, log = run(a.exe, work, cache, "3-shaders", a.vblanks)
        check(rc == 0, "other shaders: exit code %d" % rc)
        m = line(log, CACHE_LINE)
        check(m is not None and m.group(1).startswith("keys and cache data kept (shaders changed") and int(m.group(2)) == n,
              "other shaders: keys and data kept (%s)" % (m.group(0) if m else "no cache line"))
        w = line(log, r"\[vk\] pipeline warm-up: (\d+) of (\d+) listed pipelines built")
        check(w is not None and int(w.group(1)) == n and int(w.group(2)) == n,
              "other shaders: the warm-up built every listed pipeline (%s)" % (w.group(0) if w else "missing"))
        with open(cache, "rb") as f:
            after = f.read()
        check(after[:8] == V2_MAGIC and after[OFF_SHADER:OFF_SHADER + 8] == shader,
              "other shaders: the file was rewritten with this build's digest")

        # the old format, another digest (0.5.2's file after an update)
        with open(cache, "wb") as f:
            f.write(to_v1(after, 0x0123456789ABCDEF))
        rc, log = run(a.exe, work, cache, "4-oldformat", a.vblanks)
        m = line(log, CACHE_LINE)
        check(m is not None and m.group(1).startswith("keys and cache data kept (an older file") and int(m.group(2)) == n,
              "old format: keys and data kept (%s)" % (m.group(0) if m else "no cache line"))
        w = line(log, r"\[vk\] pipeline warm-up: (\d+) of (\d+) listed pipelines built")
        check(w is not None and int(w.group(1)) == n, "old format: warm-up %s" % (w.group(0) if w else "missing"))
        with open(cache, "rb") as f:
            check(f.read(8) == V2_MAGIC, "old format: rewritten in the new format")

        # another key layout: ignored
        with open(cache, "rb") as f:
            cur = bytearray(f.read())
        cur[OFF_KEYS_DIGEST] ^= 0x5A
        with open(cache, "wb") as f:
            f.write(cur)
        rc, log = run(a.exe, work, cache, "5-layout", a.vblanks)
        m = line(log, CACHE_LINE)
        check(m is not None and m.group(1) == "another key layout: ignored" and m.group(2) == "0",
              "another key layout: discarded (%s)" % (m.group(0) if m else "no cache line"))
        check(line(log, r"\[vk\] pipeline warm-up:") is None, "another key layout: no warm-up")

        # --build-pipelines (setup, at install): every pipeline listed and
        # built, the MSAA ones at msaa4 (the Enhanced preset's), no game run
        os.remove(cache)
        rc, log = run(a.exe, work, cache, "6-build", a.vblanks, {"ILLBLEED_AA": "msaa4"}, ["--build-pipelines"])
        m = line(log, r"\[vk\] --build-pipelines: (\d+) of (\d+) pipelines built in (\d+) ms")
        n = int(m.group(2)) if m else 0
        check(rc == 0 and m is not None and int(m.group(1)) == n and n >= 200,
              "--build-pipelines: exit %d, %s" % (rc, m.group(0) if m else "no summary line"))
        check(os.path.exists(cache) and sum(keys_of(cache)) == n and msaa_keys(cache) > 0,
              "--build-pipelines: the file lists them all, the MSAA ones too")
        check(line(log, r"^loaded .*1ST_READ") is None, "--build-pipelines: the game did not run")
        # the game then needs none of its own: it starts from the file's data
        # and lists no new pipeline (msaa4 and off)
        for aa in ("msaa4", "off"):
            rc, log = run(a.exe, work, cache, "7-after-build-" + aa, a.vblanks, {"ILLBLEED_AA": aa})
            w = line(log, r"\[vk\] pipeline warm-up: (\d+) of (\d+) listed pipelines built in ([\d.]+) ms \(from the cache data\)")
            want = n if aa == "msaa4" else n - msaa_keys(cache)
            check(rc == 0 and w is not None and int(w.group(2)) == n and int(w.group(1)) == want,
                  "after --build-pipelines (%s): %s" % (aa, w.group(0) if w else "no warm-up from the cache data"))
            check(sum(keys_of(cache)) == n, "after --build-pipelines (%s): no pipeline built in play" % aa)
        # another driver (an update, another GPU): the data is dropped, the key
        # list kept, and the warm-up compiles them off the emulation thread
        with open(cache, "rb") as f:
            cur = bytearray(f.read())
        cur[OFF_DRIVER] ^= 0x5A
        with open(cache, "wb") as f:
            f.write(cur)
        rc, log = run(a.exe, work, cache, "8-other-driver", a.vblanks, {"ILLBLEED_AA": "msaa4"})
        w = line(log, r"\[vk\] pipeline warm-up: (\d+) of (\d+) listed pipelines built in ([\d.]+) ms \(compiled")
        check(rc == 0 and w is not None and int(w.group(1)) == n and int(w.group(2)) == n,
              "another driver: the keys kept and compiled by the warm-up (%s)" % (w.group(0) if w else "missing"))
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)
    print("pipecache_check: %s" % ("FAIL (%d)" % len(fails) if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
