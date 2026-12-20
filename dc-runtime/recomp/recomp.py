#!/usr/bin/env python3
"""SH-4 -> C static recompiler for Dreamcast 1ST_READ.BIN.

Usage:
  python -I recomp/recomp.py <1ST_READ.BIN> <out_dir>
        [--seeds config/seeds.txt] [--symbols analysis/local/sdk_symbols.csv]
        [--hle config/hle.txt] [--files 64 | --per-file N]

Seeds = config/seeds.txt (Ghidra functions + SDK signature matches, addresses
only) + config/extra_functions.txt + config/pointer_functions.txt + entry
point. Writes funcs.h, funcs_NNN.c, dispatch.c and functions.txt into out_dir.
Function names (functions.txt only) come from the optional, local, never
committed analysis/local/sdk_symbols.csv; without it every name is "-".
"""
import argparse
import csv
import os
import sys
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from analysis import BASE, Image, discover  # noqa: E402
from emit import Emitter, fn_name  # noqa: E402


def load_seeds(args):
    """Entry points: config/seeds.txt (addresses + how), --functions (an extra
    Ghidra export, optional), --extra files.  Names come only from the optional
    local --symbols file and never change the generated C (only functions.txt
    and <name> lookups in the config files)."""
    seeds = {BASE}
    names = {}
    if args.seeds:
        for line in open(args.seeds):
            line = line.split("#", 1)[0].strip()
            if line:
                seeds.add(int(line.split()[0], 16))
    if args.functions and os.path.exists(args.functions):
        for r in csv.DictReader(open(args.functions)):
            seeds.add(int(r["start"], 16))
    if args.symbols and os.path.exists(args.symbols):
        for r in csv.DictReader(open(args.symbols)):
            names[int(r["addr"], 16)] = r["name"]
    for path in (args.extra or "").split(","):
        if path and os.path.exists(path):
            for line in open(path):
                line = line.split("#", 1)[0].strip()
                if line:
                    seeds.add(int(line.split()[0], 16))
    return seeds, names


def load_hooks(path, names):
    """--hooks file: one `<name|0xaddr> [exit]` per line; each listed function
    calls sh4rt_hook(c, addr) at entry (runtime/src/oracle.c), or with `exit`
    sh4rt_hook_exit(c, addr) at each of its own returns instead (rts, after
    the delay slot; not on a tail call out of it). No file = no hooks.
    Returns (entry hooks, exit hooks)."""
    hooks, exits = set(), set()
    if not path or not os.path.exists(path):
        return hooks, exits
    by_name = {v: k for k, v in names.items()}
    for line in open(path):
        line = line.split("#", 1)[0].split()
        if line:
            a = int(line[0], 16) if line[0].lower().startswith("0x") else by_name[line[0]]
            (exits if len(line) > 1 and line[1] == "exit" else hooks).add(a)
    return hooks, exits


def load_unwinds(path, names):
    """--unwinds file: one `<name|0xaddr>` per line, functions that may return
    to their caller's caller (a context restore that runs a saved continuation
    on the caller's frame: the continuation's epilogue pops that frame, and
    the restore's rts goes to the return address the frame held).  A call to
    one is followed by `if (c->pr != <return address>) return;`: when the rts
    went elsewhere, the calling function has returned too.  No file = none."""
    out = set()
    if not path or not os.path.exists(path):
        return out
    by_name = {v: k for k, v in names.items()}
    for line in open(path):
        line = line.split("#", 1)[0].split()
        if line:
            out.add(int(line[0], 16) if line[0].lower().startswith("0x") else by_name[line[0]])
    return out


def load_savestate(path, names):
    """--savestate file (config/savestate.txt): `point <name|0xaddr>` = a
    safe-point function (sh4rt_ss_point at entry), `resume <name|0xaddr>` = a
    function on the host call chain down to a safe point, re-enterable after
    each of its calls (runtime/src/savestate.c), `resume-callers <name|0xaddr>`
    = every function that can reach it through direct calls and tail calls
    (where a parked fiber waits), `resume-callees <name|0xaddr>` = it and
    every function it reaches (code a preempted fiber runs), `resume-all` =
    every function. No file = no save states."""
    points, resume, callers, callees = set(), set(), set(), set()
    if not path or not os.path.exists(path):
        return points, resume, callers, callees
    by_name = {v: k for k, v in names.items()}
    for line in open(path):
        line = line.split("#", 1)[0].split()
        if len(line) >= 2:
            for w in line[1:]:
                a = int(w, 16) if w.lower().startswith("0x") else by_name[w]
                {"point": points, "resume": resume, "resume-callers": callers,
                 "resume-callees": callees}[line[0]].add(a)
        elif line == ["resume-all"]:   # analysis builds: every function (slower)
            resume.add(-1)
    return points, resume, callers, callees


def callees_of(funcs, roots):
    """the roots and every function they reach through direct calls/tail calls"""
    out, todo = set(), [r for r in roots if r in funcs]
    while todo:
        e = todo.pop()
        if e in out:
            continue
        out.add(e)
        todo.extend(t for t in funcs[e].all_targets() if t in funcs and t not in out)
    return out


def callers_of(funcs, targets):
    """functions from which a direct call/tail-call chain reaches a target"""
    rev = {}
    for e, f in funcs.items():
        for t in f.all_targets():
            rev.setdefault(t, set()).add(e)
    out, todo = set(), list(targets)
    while todo:
        for e in rev.get(todo.pop(), ()):
            if e not in out:
                out.add(e)
                todo.append(e)
    return out


def load_hle(path, names):
    """config/hle.txt: `<name|0xaddr> <runtime_function>` replaces the guest
    function with a call to a runtime function; `<name|0xaddr> @setjmp` keeps
    the function but gives each of its call sites a host setjmp (see sh4.h)."""
    hle, setjmps, consts = {}, set(), {}
    if not path or not os.path.exists(path):
        return hle, setjmps, consts
    by_name = {v: k for k, v in names.items()}
    for line in open(path):
        line = line.split("#", 1)[0].split()
        if not line:
            continue
        addr = int(line[0], 16) if line[0].startswith("0x") else by_name[line[0]]
        if line[1] == "@setjmp":
            setjmps.add(addr)
        elif line[1].startswith("&"):
            consts[line[1][1:]] = addr
        else:
            hle[addr] = line[1]
    return hle, setjmps, consts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("out")
    ap.add_argument("--game", default="",
                    help="per-game config folder config/<game>/ (e.g. d2): the defaults of --seeds, "
                         "--extra, --hle, --hooks, --savestate and --unwinds are read from there instead of "
                         "config/ (Illbleed's); an absent file there means none")
    ap.add_argument("--seeds", default="config/seeds.txt",
                    help="function entry points, one hex address (+ how) per line")
    ap.add_argument("--functions", default="",
                    help="optional extra Ghidra function list (ExportFunctions.java CSV)")
    ap.add_argument("--symbols", default="analysis/local/sdk_symbols.csv",
                    help="optional local names (tools/sigmatch.py output; never committed)")
    ap.add_argument("--name-comments", action="store_true",
                    help="put each function's --symbols name in a comment in the C (off: the C "
                         "does not depend on local files)")
    ap.add_argument("--extra", default="config/extra_functions.txt,config/pointer_functions.txt",
                    help="comma-separated files of additional entry points, one hex address per line")
    ap.add_argument("--hle", default="config/hle.txt",
                    help="functions implemented natively by the runtime (not emitted)")
    ap.add_argument("--files", type=int, default=64,
                    help="number of funcs_NNN.c files to aim for, split by C text size (compile cost)")
    ap.add_argument("--per-file", type=int, default=0,
                    help="split by function count instead (the old default was 150)")
    ap.add_argument("--hooks", default="config/hooks.txt",
                    help="functions whose entry calls sh4rt_hook (oracle); absent file = none")
    ap.add_argument("--savestate", default="config/savestate.txt",
                    help="save-state safe points and resumable functions; absent file = none")
    ap.add_argument("--unwinds", default="config/unwinds.txt",
                    help="functions that may return to their caller's caller (load_unwinds); absent file = none")
    args = ap.parse_args()
    if args.game:
        # every default that names a config/ file moves to config/<game>/
        gdir = os.path.join("config", args.game)
        if not os.path.isdir(gdir):
            raise SystemExit(f"--game {args.game}: no folder {gdir}")
        for key in ("seeds", "extra", "hle", "hooks", "savestate", "unwinds"):
            if getattr(args, key) == ap.get_default(key):
                setattr(args, key, ",".join(p.replace("config/", gdir.replace("\\", "/") + "/", 1)
                                            for p in ap.get_default(key).split(",")))

    t0 = time.time()
    img = Image(open(args.binary, "rb").read())
    seeds, names = load_seeds(args)
    funcs = discover(img, seeds)
    hle, setjmps, consts = load_hle(args.hle, names)
    hooks, exit_hooks = load_hooks(args.hooks, names)
    for a in sorted(hooks | exit_hooks):
        if a not in funcs or a in hle:
            print(f"warning: hook 0x{a:08X} is not a translated function entry")
    ss_points, ss_resume, ss_callers, ss_callees = load_savestate(args.savestate, names)
    ss_resume |= {a for a in callers_of(funcs, ss_callers) | callees_of(funcs, ss_callees) if a not in hle}
    if -1 in ss_resume:
        ss_resume = {a for a in funcs if a not in hle}
    if ss_points or ss_resume:
        print(f"save states: {len(ss_points)} safe points, {len(ss_resume)} resumable functions")
    for a in sorted(ss_points | ss_resume):
        if a not in funcs or a in hle:
            print(f"warning: save-state function 0x{a:08X} is not a translated function entry")
    unwinds = load_unwinds(args.unwinds, names)
    for a in sorted(unwinds):
        if a not in funcs or a in hle:
            print(f"warning: unwinding function 0x{a:08X} is not a translated function entry")
    em = Emitter(img, funcs, names if args.name_comments else {}, hle, setjmps, frozenset(hooks), frozenset(ss_points), frozenset(ss_resume),
                 frozenset(exit_hooks), frozenset(unwinds))

    os.makedirs(args.out, exist_ok=True)
    entries = sorted(funcs)
    em.cov_index = {e: i for i, e in enumerate(entries)}
    with open(os.path.join(args.out, "funcs.h"), "w", newline="\n") as h:
        h.write("/* generated by recomp.py - do not edit */\n#pragma once\n#include \"sh4.h\"\n\n")
        h.write("/* coverage (runtime/src/coverage.c): one byte per function, in sh4_func_addrs order */\n"
                "extern uint8_t sh4_cov_map[];\n#define SH4_COV(i) (sh4_cov_map[i] = 1)\n\n")
        if hooks:
            h.write("void sh4rt_hook(sh4_ctx *c, uint32_t addr);  /* runtime/src/oracle.c */\n\n")
        if exit_hooks:
            h.write("void sh4rt_hook_exit(sh4_ctx *c, uint32_t addr);  /* runtime/src/oracle.c */\n\n")
        if ss_points or ss_resume:
            h.write("/* save states (runtime/src/savestate.c) */\n"
                    "extern int sh4rt_ss_resuming;\n"
                    "uint32_t sh4rt_ss_resume(sh4_ctx *c, uint32_t entry);\n"
                    "void sh4rt_ss_enter(sh4_ctx *c, uint32_t entry);\n"
                    "void sh4rt_ss_call(sh4_ctx *c, uint32_t entry);\n"
                    "void sh4rt_ss_tail(sh4_ctx *c, uint32_t entry, uint32_t site);\n"
                    "void sh4rt_ss_point(sh4_ctx *c, uint32_t entry);\n"
                    "void sh4rt_ss_poll(sh4_ctx *c, uint32_t entry, uint32_t site);\n"
                    "int sh4rt_ss_poll_entry(sh4_ctx *c, uint32_t entry, sh4_func self);\n"
                    "void sh4rt_ss_sleep(sh4_ctx *c, uint32_t entry, uint32_t site, uint32_t pc);\n"
                    "jmp_buf *sh4rt_ss_rejmp(sh4_ctx *c);\n"
                    "void sh4rt_ss_park(sh4_ctx *c);\n\n")
        for e in entries:
            h.write(f"void {fn_name(e)}(sh4_ctx *c);\n")

    emitted = [e for e in entries if e not in hle]
    insns = 0
    gen_id = zlib.crc32(img.data)
    texts = []
    for e in emitted:
        text = em.function(funcs[e])
        gen_id = zlib.crc32(text.encode(), gen_id)
        texts.append(text)
        insns += len(funcs[e].stream)
    # Split into files of about equal compile cost (the C text size tracks
    # clang's time closely: ~9 s/MB at /O2), in address order, so a parallel
    # build has no single long file on its critical path.  Deterministic: the
    # split depends only on the text.  --per-file N: N functions a file instead.
    chunks = []
    if args.per_file:
        for k in range(0, len(emitted), args.per_file):
            chunks.append(list(range(k, min(k + args.per_file, len(emitted)))))
    else:
        total = sum(len(t) for t in texts)
        target = max(1, -(-total // max(1, args.files)))
        cur, cost = [], 0
        for i, t in enumerate(texts):
            if cur and cost + len(t) > target:
                chunks.append(cur)
                cur, cost = [], 0
            cur.append(i)
            cost += len(t)
        if cur:
            chunks.append(cur)
    for nfiles, chunk in enumerate(chunks):
        path = os.path.join(args.out, f"funcs_{nfiles:03d}.c")
        with open(path, "w", newline="\n") as fo:
            fo.write("/* generated by recomp.py - do not edit */\n#include \"funcs.h\"\n\n")
            for i in chunk:
                fo.write(texts[i])
                fo.write("\n\n")
    nfiles = len(chunks)
    # files left over from a run that wrote more of them (CMake globs *.c)
    k = nfiles
    while os.path.exists(os.path.join(args.out, f"funcs_{k:03d}.c")):
        os.remove(os.path.join(args.out, f"funcs_{k:03d}.c"))
        k += 1

    with open(os.path.join(args.out, "dispatch.c"), "w", newline="\n") as fo:
        fo.write("/* generated by recomp.py - do not edit */\n#include \"funcs.h\"\n\n")
        for nm, a in sorted(consts.items()):
            fo.write(f"const uint32_t {nm} = 0x{a:08X}u;\n")
        for e, rt in sorted(hle.items()):
            fo.write(f"void {rt}(sh4_ctx *c);\nvoid {fn_name(e)}(sh4_ctx *c) {{ {rt}(c); }}\n")
        # HLE entries (runtime/src/shadow.c: the interpreter must not run them)
        hl = sorted(hle)
        fo.write(f"const uint32_t sh4_hle_count = {len(hl)};\n")
        fo.write("const uint32_t sh4_hle_addrs[] = {" + "".join(f"0x{e:08X}u, " for e in hl) + "0};\n")
        # save states (savestate.c): the generated code's id (informational: a
        # state names the build that wrote it) and every resume site, so a
        # state's call chains are checked against this build before a load
        fo.write(f"const uint32_t sh4rt_gen_id = 0x{gen_id:08X}u;\n")
        sites = sorted(em.ss_table)
        fo.write(f"const uint32_t sh4rt_ss_site_count = {len(sites)};\n")
        fo.write("const uint32_t sh4rt_ss_sites[] = {" +
                 "".join(f"0x{e:08X}u, 0x{s:08X}u, " for e, s in sites) + "0, 0};\n")
        fo.write(f"const uint32_t sh4_func_count = {len(entries)};\n")
        fo.write(f"uint8_t sh4_cov_map[{len(entries)}];\n")
        fo.write("const uint32_t sh4_func_addrs[] = {\n")
        for e in entries:
            fo.write(f"    0x{e:08X}u,\n")
        fo.write("};\nconst sh4_func sh4_func_ptrs[] = {\n")
        for e in entries:
            fo.write(f"    {fn_name(e)},\n")
        fo.write("};\n")

    with open(os.path.join(args.out, "functions.txt"), "w", newline="\n") as fo:
        for e in entries:
            f = funcs[e]
            fo.write(f"0x{e:08X} {len(f.stream):6d} {names.get(e, '-')}"
                     f"{' HLE' if e in hle else ''}\n")

    indirect = sum(f.indirect for f in funcs.values())
    print(f"{len(entries)} functions ({len(hle)} HLE), {insns} instructions, {nfiles} C files")
    print(f"jump tables {em.stats['jtables']}, dynamic calls {em.stats['dyn_calls']}, "
          f"dynamic jumps {em.stats['dyn_jumps']}, unresolved at discovery {indirect}")
    print(f"done in {time.time() - t0:.1f}s")


if __name__ == "__main__":
    main()
