"""Fail when a shared runtime file tests which game is running.

    python -I tools/check_game_split.py [<dir>...] [--waivers tools/game_split_waivers.txt]
    (default: dc-runtime/runtime/src, dc-runtime/runtime/include, runtime/src, runtime/include)

Why: the shared runtime stays game-agnostic (docs/RUNTIME_SPLIT.md).  What
differs between games sits behind the game descriptor (gamedesc.h
game_ops(), game_text_get()) or in the game's own files, so a new game is a
new descriptor and its files, not a hunt through the shared ones.

A "game test" is a code line (comments and strings ignored; preprocessor
lines too, so a #define is seen) naming g_sh4rt_game,
sh4rt_game_is_illbleed, SH4RT_GAME_D2 / _ILLBLEED / _OTHER or a game's own
descriptor (game_ops_d2 / _illbleed / _other), or comparing a string with a
game id ("d2", "illbleed": strcmp(game_text_get()->id, "d2")).  A "game
module call" is a code line naming a game module's function (d2_*, ill_*,
cheats_*: Illbleed's cheats.c) outside that game's files.  The waiver file
says where they may be:

    game <glob>          a game's own file (any number of either)
    waive <file> <n>     a shared file allowed n game-test lines, with the
                         reason after a '#' (the renderer's, for one, until it moves)
    calls <file> <n>     a shared file allowed n game-module-call lines, likewise

Exit 0 when every shared file is within its waivers, 1 otherwise (each line
listed; a waiver larger than needed is reported too, so it shrinks as code
moves).  Not seen: guest addresses in a shared file with no game test (a
shared file reading one game's RAM layout), and which lines a count waives
(a waived line can be swapped for another; the count holds).
"""
import fnmatch
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check_static_names import _TOKENS  # noqa: E402  (comments and string / char literals)

GAME_TEST = re.compile(r'\bg_sh4rt_game\b|\bsh4rt_game_is_illbleed\b|\bSH4RT_GAME_(?:D2|ILLBLEED|OTHER)\b'
                       r'|\bgame_ops_(?:d2|illbleed|other)\b')
# a string compared with a game id (strings kept, comments blanked)
ID_COMPARE = re.compile(r'\b(?:strn?cmp|_strn?icmp|strn?casecmp)\s*\([^;]*"(?:d2|illbleed)"', re.I)
MODULE_CALL = re.compile(r'\b(?:d2|ill|cheats)_\w+\s*\(')


def blank(text, strings):
    """comments blanked (newlines kept); string and char literals too when
    strings, else kept.  Preprocessor lines stay (code review D-11: a game
    test in a #define was invisible)"""
    def sub(m):
        s = m.group(0)
        if s.startswith('/'):
            return '\n' * s.count('\n') if s.startswith('/*') else ''
        return s[0] + s[-1] if strings else s
    return _TOKENS.sub(sub, text)


def read_waivers(path):
    games, waive, calls, errors = [], {}, {}, []
    with open(path, encoding='utf-8') as f:
        for n, raw in enumerate(f, 1):
            line = raw.split('#', 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            if parts[0] == 'game' and len(parts) == 2:
                games.append(parts[1])
            elif parts[0] in ('waive', 'calls') and len(parts) == 3 and parts[2].isdigit():
                if '#' not in raw:
                    errors.append('%s:%d: a waiver needs its reason after #' % (path, n))
                (waive if parts[0] == 'waive' else calls)[parts[1]] = int(parts[2])
            else:
                errors.append('%s:%d: not understood: %s' % (path, n, raw.rstrip()))
    return games, waive, calls, errors


def game_tests(text):
    """(line number, line) of each code line that tests the game"""
    out = []
    raw = text.split('\n')
    code, with_strings = blank(text, True).split('\n'), blank(text, False).split('\n')
    for i, line in enumerate(code):
        if GAME_TEST.search(line) or (i < len(with_strings) and ID_COMPARE.search(with_strings[i])):
            out.append((i + 1, raw[i].strip() if i < len(raw) else line.strip()))
    return out


def module_calls(text):
    """(line number, line) of each code line naming a game module's function"""
    raw = text.split('\n')
    return [(i + 1, raw[i].strip() if i < len(raw) else line.strip())
            for i, line in enumerate(blank(text, True).split('\n')) if MODULE_CALL.search(line)]


def scan(dirs, games, waive, calls=None):
    calls = calls or {}
    fails, notes = [], []
    seen = set()
    for d in dirs:
        for fn in sorted(os.listdir(d)):
            if not fn.endswith(('.c', '.cpp', '.h')):
                continue
            if any(fnmatch.fnmatch(fn, g) for g in games):
                continue
            with open(os.path.join(d, fn), encoding='utf-8', errors='replace') as f:
                text = f.read()
            for kind, hits, table, what in (('waive', game_tests(text), waive, 'game test(s)'),
                                            ('calls', module_calls(text), calls, 'game module call(s)')):
                allowed = table.get(fn, 0)
                if fn in table:
                    seen.add((kind, fn))
                if len(hits) > allowed:
                    for n, line in hits:
                        fails.append('%s:%d: %s' % (fn, n, line))
                    fails.append('%s: %d %s, %d waived: move them behind the game descriptor '
                                 '(docs/RUNTIME_SPLIT.md)' % (fn, len(hits), what, allowed))
                elif len(hits) < allowed:
                    notes.append('%s: %d %s, the waiver allows %d: lower it' % (fn, len(hits), what, allowed))
    for kind, table in (('waive', waive), ('calls', calls)):
        for fn in sorted(set(table) - {f for k, f in seen if k == kind}):
            notes.append('%s: waived (%s) but not found' % (fn, kind))
    return fails, notes


def main(argv):
    args = argv[1:]
    wpath = os.path.join(ROOT, 'tools', 'game_split_waivers.txt')
    if '--waivers' in args:
        i = args.index('--waivers')
        wpath = args[i + 1]
        del args[i:i + 2]
    # the runtime's files (the dc-runtime submodule) and the game's own
    dirs = args or [os.path.join(ROOT, 'dc-runtime', 'runtime', 'src'), os.path.join(ROOT, 'dc-runtime', 'runtime', 'include'),
                    os.path.join(ROOT, 'runtime', 'src'), os.path.join(ROOT, 'runtime', 'include')]
    # a game may have no headers of its own (no runtime/include folder): nothing to scan there
    dirs = [d for d in dirs if os.path.isdir(d) or print('check_game_split: %s: no such folder, skipped' % d)]
    games, waive, calls, errors = read_waivers(wpath)
    fails, notes = scan(dirs, games, waive, calls)
    for e in errors + fails + notes:
        print('FAIL: ' + e)
    if errors or fails or notes:
        print('check_game_split: shared files test the game outside their waivers (%s)' % wpath)
        return 1
    print('check_game_split: every shared file is within its waivers (%d waived)' % (len(waive) + len(calls)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
