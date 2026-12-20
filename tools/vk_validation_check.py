#!/usr/bin/env python3
"""The golden route on the Vulkan renderer with the validation layer on: any
message fails.

    python -I tools/vk_validation_check.py --exe build/illbleed.exe [--game illbleed|d2] [--sdk <Vulkan SDK>]
                                           [--sync] [--keep DIR]

Lesson 94 (the findings skill): two Vulkan faults shipped in every build since
the move to SPIR-V 1.6 and showed nowhere on screen; only the validation layer
found them.  This runs the game's golden route once (tools/golden.py's route,
checkpoints and environment: headless, FAST, no host audio) with
ILLBLEED_RENDERER=vulkan and VK_LAYER_KHRONOS_validation enabled through the
loader (VK_LAYER_PATH, VK_INSTANCE_LAYERS; errors, warnings and performance
warnings, written to a file), and fails on any message in that file.

The same run has the loader's layer log (VK_LOADER_DEBUG=layer): unless it
shows the layer inserted into the game's instance, and the game on the
Vulkan backend, the check does not pass (no silent pass on a run the layer
never saw).  The hashes must still match the golden file.

The SDK: --sdk, else VULKAN_SDK, else the newest C:\\VulkanSDK\\<version> with
Bin\\VkLayer_khronos_validation.json.  Exit 77 (ctest: skipped) without the
layer, a Vulkan device, the game files or (D2) the disc image.  --sync adds
synchronisation validation (slower; not part of the ctest).  Exit 0 no
message, 1 messages or the layer not loaded, 2 the route failed.
"""
import argparse
import glob
import os
import re
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # -I leaves the script's folder out
import golden  # noqa: E402

SKIP = 77
LAYER = "VK_LAYER_KHRONOS_validation"
LAYER_JSON = "VkLayer_khronos_validation.json"


def find_layer_dir(arg):
    """the folder holding the layer's manifest, or None"""
    cands = []
    if arg:
        cands.append(arg)
    if os.environ.get("VULKAN_SDK"):
        cands.append(os.environ["VULKAN_SDK"])
    if os.name == "nt":
        def ver(p):
            return [int(x) if x.isdigit() else 0 for x in os.path.basename(p).split(".")]
        cands += sorted(glob.glob(r"C:\VulkanSDK\*"), key=ver, reverse=True)
    for c in cands:
        for sub in ("Bin", "bin", os.path.join("share", "vulkan", "explicit_layer.d"), ""):
            d = os.path.join(c, sub)
            if os.path.isfile(os.path.join(d, LAYER_JSON)):
                return d
    return None


def layer_env(layer_dir, log, sync):
    env = {
        "VK_LAYER_PATH": layer_dir,
        "VK_INSTANCE_LAYERS": LAYER,
        "VK_LOADER_DEBUG": "layer",
        "VK_KHRONOS_VALIDATION_REPORT_FLAGS": "error,warn,perf",
        "VK_KHRONOS_VALIDATION_DEBUG_ACTION": "VK_DBG_LAYER_ACTION_LOG_MSG",
        "VK_KHRONOS_VALIDATION_LOG_FILENAME": log,
        "ILLBLEED_RENDERER": "vulkan",
    }
    if sync:
        env["VK_KHRONOS_VALIDATION_VALIDATE_SYNC"] = "true"
    return env


def messages(text):
    """the layer's messages (one per report; the log's continuation lines left out)"""
    return [l for l in text.splitlines()
            if re.search(r"Validation (Error|Warning|Performance Warning|Information)|VUID-|UNASSIGNED-|WARNING-|BestPractices-", l)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--game", choices=sorted(golden.GAMES), default="illbleed")
    ap.add_argument("--sdk", help="the Vulkan SDK folder (default VULKAN_SDK, else the newest C:\\VulkanSDK\\*)")
    ap.add_argument("--sync", action="store_true", help="also synchronisation validation (slower)")
    ap.add_argument("--keep", help="keep the layer's log (validation.txt) and the game's output here")
    a = ap.parse_args()
    golden.select_game(a.game)
    if not os.path.isfile(a.exe):
        print(f"SKIP: {a.exe} not found")
        return SKIP
    if not os.path.isfile(golden.BINARY):
        print(f"SKIP: {golden.BINARY} not found (extract the disc first)")
        return SKIP
    if golden.GAMES[a.game]["disc"] and not golden.disc_found():
        print("SKIP: no disc image (ILLBLEED_GDI or extracted/disc_image.txt)")
        return SKIP
    layer_dir = find_layer_dir(a.sdk)
    if not layer_dir:
        print(f"SKIP: no Vulkan SDK with {LAYER_JSON} (install the LunarG SDK, or --sdk / VULKAN_SDK)")
        return SKIP
    work = os.path.abspath(a.keep) if a.keep else tempfile.mkdtemp(prefix="vkval_")
    os.makedirs(work, exist_ok=True)
    try:
        log = os.path.join(work, "validation.txt")
        if os.path.exists(log):
            os.remove(log)
        # validation costs time: three times the route's usual timeout
        hashes, dt, out, rc = golden.run(os.path.abspath(a.exe), extra_env=layer_env(layer_dir, log, a.sync),
                                         timeout=golden.TIMEOUT * 3, tag="vkval")
        if a.keep:
            with open(os.path.join(work, "game_output.txt"), "w", encoding="utf-8") as f:
                f.write("\n".join(out) + "\n")
        text = ""
        if os.path.exists(log):
            with open(log, encoding="utf-8", errors="replace") as f:
                text = f.read()
        on_vulkan = any(l.startswith("[vk] Vulkan backend on") or l.startswith("[pvr] renderer: Vulkan") for l in out)
        loaded = any(LAYER in l and re.search(r"[Ii]nsert|[Ll]oading|[Aa]ctivated", l) for l in out)
        print(f"{a.game} golden route under {LAYER} ({layer_dir}): {dt:.0f} s, exit {rc}, "
              f"Vulkan {'yes' if on_vulkan else 'no'}, layer loaded {'yes' if loaded else 'no'}")
        if not on_vulkan:
            if rc == 0:
                print("SKIP: the game did not run on the Vulkan backend here (no Vulkan 1.3 device?)")
                return SKIP
            print("FAIL: the game did not start on the Vulkan backend under the layer; last output:\n  " +
                  "\n  ".join(out[-15:]))
            return 2
        if not loaded:
            print(f"FAIL: the loader's log does not show {LAYER} inserted into the game's instance; "
                  "the run proves nothing (VK_LOADER_DEBUG=layer)")
            return 1
        msgs = messages(text)
        if text.strip():
            ids = sorted({m.group(0) for l in msgs
                          for m in [re.search(r"(VUID-[\w-]+|UNASSIGNED-[\w-]+|WARNING-[\w-]+|BestPractices-[\w-]+)", l)] if m})
            print(f"FAIL: the validation layer reported {len(msgs) or 'some'} message(s)"
                  + (f": {', '.join(ids[:10])}" if ids else "")
                  + (f" (log: {log})" if a.keep else " (--keep DIR keeps the log)"))
            for l in (msgs or text.splitlines())[:8]:
                print("  " + l[:400])
            return 1
        if rc != 0:
            print(f"FAIL: the route exited with {rc} under the layer")
            return 2
        ref = golden.read_golden(golden.GOLDEN)
        bad = golden.compare(ref, hashes)
        if bad:
            golden.report(bad, ref, hashes)
            print("FAIL: the hashes under the layer differ from the golden file")
            return 2
        print(f"PASS: 0 validation messages on the {a.game} golden route ({len(hashes)} checkpoints match)")
        return 0
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
