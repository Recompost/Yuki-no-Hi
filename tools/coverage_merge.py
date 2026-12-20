"""Merge the coverage maps of several runs (ILLBLEED_COVERAGE=<file>, runtime/src/coverage.c).

    python -I tools/coverage_merge.py run1.txt run2.txt ... [-o merged.txt] [--never never.txt]
                                      [--only-in a.txt --not-in b.txt]

Each map lists every translated function with 1 (ran) or 0.  The merge is
the union: a function ran if it ran in any map.  The maps must come from the
same build (the same function list); a map with other functions is refused.

  -o FILE         the merged map, in the same format (so merges merge again)
  --never FILE    the functions no run reached, one per line
  --only-in A --not-in B
                  what the runs in A reached and the runs in B did not (A and
                  B: comma-separated maps), e.g. a new play-test's functions
                  the test suite never runs

A summary goes to stdout: per map, and the union.  Exit 1 on a bad map.
"""
import argparse
import sys


def read_map(path):
    head, order, ran = '', [], {}
    with open(path, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            if line.startswith('#'):
                head = head or line
                continue
            parts = line.split()
            if len(parts) != 2 or parts[1] not in ('0', '1'):
                raise ValueError('%s:%d: not a coverage line: %s' % (path, n, line))
            a = int(parts[0], 16)
            order.append(a)
            ran[a] = parts[1] == '1'
    if not order:
        raise ValueError('%s: no functions' % path)
    return head, order, ran


def union(maps):
    head, order, _ = maps[0]
    out = {a: False for a in order}
    for path_head, o, ran in maps:
        for a, r in ran.items():
            out[a] = out[a] or r
    return head, order, out


def write_map(path, head, order, ran):
    game = head.split('coverage:', 1)[1].split()[0] if 'coverage:' in head else 'unknown'
    with open(path, 'w', newline='\n') as f:
        f.write('# sh4rt coverage: %s functions %d ran %d (merged)\n' % (game, len(order), sum(ran[a] for a in order)))
        for a in order:
            f.write('0x%08X %d\n' % (a, 1 if ran[a] else 0))


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('maps', nargs='*')
    ap.add_argument('-o', '--out', default='')
    ap.add_argument('--never', default='')
    ap.add_argument('--only-in', default='')
    ap.add_argument('--not-in', default='')
    args = ap.parse_args(argv[1:])
    paths = list(args.maps)
    a_paths = [p for p in args.only_in.split(',') if p]
    b_paths = [p for p in args.not_in.split(',') if p]
    if not paths and not a_paths:
        ap.error('no maps')
    try:
        loaded = {p: read_map(p) for p in dict.fromkeys(paths + a_paths + b_paths)}
    except (OSError, ValueError) as e:
        print('coverage_merge: %s' % e)
        return 1
    ref = next(iter(loaded.values()))[1]
    for p, (h, order, ran) in loaded.items():
        if order != ref:
            print('coverage_merge: %s lists other functions (another build?)' % p)
            return 1
    for p in paths:
        h, order, ran = loaded[p]
        print('%-60s %6d of %d ran' % (p, sum(ran.values()), len(order)))
    if paths:
        head, order, ran = union([loaded[p] for p in paths])
        print('%-60s %6d of %d ran (%.1f%%)' % ('union', sum(ran.values()), len(order),
                                                100.0 * sum(ran.values()) / len(order)))
        if args.out:
            write_map(args.out, head, order, ran)
        if args.never:
            with open(args.never, 'w', newline='\n') as f:
                for a in order:
                    if not ran[a]:
                        f.write('0x%08X\n' % a)
    if a_paths:
        _, order, ra = union([loaded[p] for p in a_paths])
        rb = union([loaded[p] for p in b_paths])[2] if b_paths else {a: False for a in order}
        only = [a for a in order if ra[a] and not rb[a]]
        print('only in %s, not in %s: %d' % (','.join(a_paths), ','.join(b_paths) or '(nothing)', len(only)))
        for a in only:
            print('0x%08X' % a)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
