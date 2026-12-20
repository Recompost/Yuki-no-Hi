#!/usr/bin/env python3
"""The assists are listed in more than one place: each game's table
(game_<game>.c `static const game_assist k_...[]`, which Settings' Assists page
and the quick menu's Assists column both draw, and "Assists · On" reads),
Settings' own list for a game without a table (overlay.cpp page_s_access,
after the table branch: Illbleed's), and the gameplay notice's k_assists /
k_assist_names (overlay.cpp: one list for every game).  An assist added to one
and not the others gives a notice that misses it or names it wrongly (STILLBLEED
1.1.1 review C-4, adapted: STILLBLEED has one game and three lists of the
same assists in the same order).  This reads them from the sources and checks:

  - Settings' own list and the notice start with the same assists, by label
    and option, in the same order;
  - every entry of every game's table is in the notice under the same label,
    and its ini key is its option's name;
  - the notice has nothing that neither Settings' list nor a table shows.

Static (no build needed).

  python -I tools/assists_lists_check.py

Exit 0 pass, 1 failure.
"""
import glob
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def body(text, start, end_pat):
    i = text.find(start)
    if i < 0:
        return ""
    j = re.compile(end_pat, re.M).search(text, i)
    return text[i:j.start() if j else len(text)]


def settings_list(ov):
    """Settings' own Assists list: opt_toggle("<label>", &o-><field>, "<key>", ...
    after the game table's branch; (list, problems)"""
    page = body(ov, "static void page_s_access()", r"^}")
    i = page.find("game_assists(")
    if i >= 0:   # the table's branch returns: the list after it
        j = page.find("return;", i)
        page = page[j:] if j >= 0 else page
    out, bad = [], []
    for m in re.finditer(r'opt_toggle\(\s*"([^"]+)",\s*&o->(\w+),\s*"(\w+)"', page):
        out.append((m.group(1), m.group(2)))
        if m.group(2) != m.group(3):
            bad.append(f"Settings: the option {m.group(2)} is saved as {m.group(3)}")
    return out, bad


def notice_list(ov):
    ptrs = re.findall(r"&g_hostopt\.(\w+)", body(ov, "static int *const k_assists[]", r";"))
    names = re.findall(r'"([^"]+)"', body(ov, "static const char *const k_assist_names[]", r";"))
    return list(zip(names, ptrs)) if len(names) == len(ptrs) and ptrs else None


def game_tables(src_dir):
    """{file: [(label, option)]} for each game_*.c with a game_assist table; problems"""
    out, bad = {}, []
    for path in sorted(glob.glob(os.path.join(src_dir, "game_*.c"))):
        text = read(path)
        m = re.search(r"static const game_assist \w+\[\]\s*=\s*\{", text)
        if not m:
            continue
        table = body(text, m.group(0), r"^};")
        rows = []
        for r in re.finditer(r'\{\s*"([^"]+)",\s*"(\w+)",.*?&g_hostopt\.(\w+)\s*,', table, re.S):
            rows.append((r.group(1), r.group(3)))
            if r.group(2) != r.group(3):
                bad.append(f"{os.path.basename(path)}: \"{r.group(1)}\" has the key {r.group(2)} for the option {r.group(3)}")
        out[os.path.basename(path)] = rows
    return out, bad


def check(ov, src_dir):
    """the problems found (empty: the lists agree) and what was read"""
    settings, bad = settings_list(ov)
    notice = notice_list(ov)
    tables, bad2 = game_tables(src_dir)
    bad += bad2
    if notice is None:
        bad.append("the notice's k_assists and k_assist_names differ in length (or are missing)")
        return bad, settings, notice, tables
    if not settings:
        bad.append("Settings' own Assists list not found (page_s_access)")
    if notice[:len(settings)] != settings:
        bad.append("Settings' own list and the notice's first entries differ")
    by_opt = {o: n for n, o in notice}
    for f, rows in tables.items():
        for label, opt in rows:
            if opt not in by_opt:
                bad.append(f"{f}: \"{label}\" ({opt}) is not in the notice's list")
            elif by_opt[opt] != label:
                bad.append(f"{f}: \"{label}\" ({opt}) is \"{by_opt[opt]}\" in the notice")
    shown = {o for _, o in settings} | {o for rows in tables.values() for _, o in rows}
    for n, o in notice:
        if o not in shown:
            bad.append(f"the notice lists \"{n}\" ({o}), which no Assists page shows")
    return bad, settings, notice, tables


def main():
    # overlay.cpp is the runtime's (the dc-runtime submodule), the game_*.c tables the game's
    src = os.path.join(REPO, "runtime", "src")
    bad, settings, notice, tables = check(read(os.path.join(REPO, "dc-runtime", "runtime", "src", "overlay.cpp")), src)
    print(f"Settings' own Assists list: {settings}")
    print(f"the gameplay notice:        {notice}")
    for f, rows in tables.items():
        print(f"{f + ':':27} {rows}")
    for b in bad:
        print("FAIL  " + b)
    print("assists_lists_check: " + ("the lists agree" if not bad else "FAIL: the lists differ"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
