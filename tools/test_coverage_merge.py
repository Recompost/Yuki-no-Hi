"""Unit tests for tools/coverage_merge.py (ctest coverage_merge)."""
import io
import os
import sys
import tempfile
from contextlib import redirect_stdout

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coverage_merge  # noqa: E402

FAILS = []


def check(name, cond):
    if not cond:
        FAILS.append(name)
        print('FAIL: ' + name)


def write(d, name, ran, head='# sh4rt coverage: D2 functions 3 ran 1'):
    p = os.path.join(d, name)
    with open(p, 'w', newline='\n') as f:
        f.write(head + '\n')
        for a, r in zip((0x8C010000, 0x8C010100, 0x8C010200), ran):
            f.write('0x%08X %d\n' % (a, r))
    return p


def run(args):
    out = io.StringIO()
    with redirect_stdout(out):
        rc = coverage_merge.main(['coverage_merge.py'] + args)
    return rc, out.getvalue()


def main():
    with tempfile.TemporaryDirectory() as d:
        a = write(d, 'a.txt', (1, 0, 0))
        b = write(d, 'b.txt', (0, 1, 0))
        merged = os.path.join(d, 'm.txt')
        never = os.path.join(d, 'never.txt')
        rc, out = run([a, b, '-o', merged, '--never', never])
        check('merge exit 0', rc == 0)
        check('union counted', '2 of 3 ran' in out)
        _, order, ran = coverage_merge.read_map(merged)
        check('merged map', [ran[x] for x in order] == [True, True, False])
        check('merged header names the game', open(merged).readline().startswith('# sh4rt coverage: D2'))
        check('never list', open(never).read().split() == ['0x8C010200'])
        rc, out = run(['--only-in', a, '--not-in', b])
        check('only-in', rc == 0 and '0x8C010000' in out and '0x8C010100' not in out)
        rc, out = run([merged, a])   # a merged map merges again
        check('merge of a merge', rc == 0 and '2 of 3 ran' in out)
        other = os.path.join(d, 'other.txt')
        with open(other, 'w') as f:
            f.write('0x8C010000 1\n')
        rc, out = run([a, other])
        check('another build refused', rc == 1 and 'other functions' in out)
        bad = os.path.join(d, 'bad.txt')
        with open(bad, 'w') as f:
            f.write('0x8C010000 yes\n')
        rc, out = run([bad])
        check('bad line refused', rc == 1)
    print('PASS' if not FAILS else 'FAIL: %d' % len(FAILS))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
