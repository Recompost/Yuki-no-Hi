"""Fail when two runtime source files define a static function with one name.

    python -I tools/check_static_names.py [dc-runtime/runtime/src runtime/src]

Why: the release must be reproducible (docs/DEVELOPING.md, "Reproducible
builds").  ld.lld's call-graph profile sort in the pinned toolchain keys its
order by symbol name, so two functions with the same name land in a random
order and identical links differ.  make_release's function_twins check
catches a pair only when the optimiser left both out of line, which depends
on the PGO profile; this check catches it in the source, before a retrain
can.  Static functions therefore get names unique across runtime/src (a
prefix of the file's, as rlist_grow, oracle_init).

Only .c and .cpp files are read (headers included by several files, such as
arm7_exec.h, rename their helpers per includer); third_party folders are
skipped.  Comments, strings and preprocessor lines are ignored.  A static
definition is `static ... name(...)` followed by `{`.  Exit 0 if every name is
unique, 1 if not (each name and its files are listed).
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

_TOKENS = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
_STATIC = re.compile(r'\bstatic\b([^;{}()=]*?)\b([A-Za-z_]\w*)\s*\(')
_NOT_NAMES = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'void', 'int', 'char', 'float', 'double',
              'long', 'short', 'unsigned', 'signed', 'const', 'bool', 'auto', 'decltype', 'alignas',
              '__declspec', '__attribute__', 'operator'}


def strip(text):
    """comments and string/char literals blanked (newlines kept), # lines dropped"""
    def blank(m):
        s = m.group(0)
        if s.startswith('/'):
            return '\n' * s.count('\n') if s.startswith('/*') else ''
        return s[0] + s[-1]
    text = _TOKENS.sub(blank, text)
    out = []
    cont = False
    for line in text.split('\n'):
        is_pp = cont or line.lstrip().startswith('#')
        cont = is_pp and line.rstrip().endswith('\\')
        out.append('' if is_pp else line)
    return '\n'.join(out)


def static_functions(text):
    """names of the static functions defined in text (already stripped)"""
    names = set()
    for m in _STATIC.finditer(text):
        name = m.group(2)
        if name in _NOT_NAMES:
            continue
        i = m.end() - 1   # the '('
        depth = 0
        while i < len(text):
            ch = text[i]
            if ch == '(':
                depth += 1
            elif ch == ')':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        j = i + 1
        while j < len(text) and text[j].isspace():
            j += 1
        # C++ trailing qualifiers / noexcept before the body
        rest = text[j:j + 40]
        q = re.match(r'(?:(?:noexcept|const)\s*)*', rest)
        if q:
            j += q.end()
        if j < len(text) and text[j] == '{':
            names.add(name)
    return names


def scan(src_dir):
    where = {}
    for dirpath, dirnames, filenames in os.walk(src_dir):
        dirnames[:] = sorted(d for d in dirnames if d.lower() not in ('third_party', 'thirdparty'))
        for fn in sorted(filenames):
            if not fn.endswith(('.c', '.cpp')):
                continue
            path = os.path.join(dirpath, fn)
            with open(path, encoding='utf-8', errors='replace') as f:
                text = strip(f.read())
            rel = os.path.relpath(path, src_dir).replace('\\', '/')
            for name in static_functions(text):
                where.setdefault(name, []).append(rel)
    return where


def main(argv):
    # the runtime's sources (the dc-runtime submodule) and the game's own: one set of names
    src_dirs = argv[1:] or [os.path.join(ROOT, 'dc-runtime', 'runtime', 'src'), os.path.join(ROOT, 'runtime', 'src')]
    src_dir = ', '.join(src_dirs)
    where = {}
    for d in src_dirs:
        for name, files in scan(d).items():
            where.setdefault(name, []).extend(files)
    dup = {n: fs for n, fs in where.items() if len(fs) > 1}
    if not where:
        print('check_static_names: no static functions found in %s' % src_dir)
        return 1
    if dup:
        for n in sorted(dup):
            print('FAIL: static %s defined in %s' % (n, ', '.join(dup[n])))
        print('check_static_names: %d shared name(s); give each a name unique across runtime/src' % len(dup))
        return 1
    print('check_static_names: %d static functions, every name unique' % len(where))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
