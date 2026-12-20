"""test_setup_set: setup with a game on several discs (D2: four), on a fake set.

    python -I test_setup_set.py --setup <stillbleed-setup.exe> --work <dir>

No game data: two synthetic GD-ROM images (test_setup_flow.make_disc, with
"GD-ROM1/2" and "GD-ROM2/2" in their IP.BIN), one folder each side by side,
as sets are often unpacked; expected.json describes disc 1 ("disc", "files")
and the set's disc 2 ("set").  Every run stops at the compiler step (a
--toolchain that does not exist), after the discs are checked and their
game data installed, so nothing is built and nothing reaches the network.

Covers: disc 1's image alone finds disc 2 in the folder next to it; every
disc is checked against its own list and installed as game data side by
side (data\\<data name> and data\\disc2.sbd); --disc1= / --disc2= (RecompLauncher's form) in any order; a disc 2
that does not match its list, a missing disc 2 and an image of another game
are refused as a wrong disc (exit 2) before the compiler.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # -I leaves the script's folder out
import test_setup_flow as flow  # noqa: E402

EXIT_DISC = 2
FAILS = []


def check(cond, what):
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond:
        FAILS.append(what)


def make_set_disc(folder, product, version, n, m):
    gdi, files = flow.make_disc(folder, product, version)
    trk = os.path.join(folder, 'track03.bin')
    dev = ('8075 GD-ROM%d/%d' % (n, m)).ljust(16).encode()
    with open(trk, 'r+b') as f:   # IP.BIN is the track's first sector; user data at 16
        f.seek(16 + 0x20)
        f.write(dev)
    return gdi, files


def run(setup, out, cache, discs, *extra, data='--install-data', test_env=None):
    cmd = [setup, '--out', out, '--cache', cache, data, '--keep-cache', '--jobs', '2',
           '--toolchain', os.path.join(os.path.dirname(out), 'no-such-toolchain.zip')]
    for d in discs:
        cmd += d if isinstance(d, list) else ['--disc', d]
    cmd += list(extra)
    env = {k: v for k, v in os.environ.items() if not k.startswith('ILLBLEED_') and k != 'RECOMPLAUNCHER_DATA'
           and not k.startswith('STILLBLEED_TEST_')}
    env.update(test_env or {})
    p = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding='utf-8',
                       errors='replace', timeout=300, env=env)
    print('      | exit %d' % p.returncode)
    for ln in (p.stdout + p.stderr).splitlines()[-6:]:
        print('      | ' + ln)
    return p.returncode, p.stdout + p.stderr


def copy_disc(gdi, dest_dir):
    """a copy of the image's folder at dest_dir; its sheet's path there"""
    if os.path.isdir(dest_dir):
        shutil.rmtree(dest_dir)
    shutil.copytree(os.path.dirname(gdi), dest_dir)
    return os.path.join(dest_dir, os.path.basename(gdi))


def test_whole_set(setup, work, out, cache, g1, g2):
    """code review D2-2 N1: the game finds discs 2..m only beside disc 1's
    image (or its data): the set is installed whole or read in place whole,
    and setup fails (exit 2, before the compiler) when an image is not where
    the game will look"""
    far = copy_disc(g2, os.path.join(work, 'elsewhere', 'deep', 'Disc 2'))   # not beside disc 1's folder
    shutil.rmtree(os.path.join(out, 'data'), ignore_errors=True)

    # disc 2's data cannot be written: the whole set is read in place
    rc, text = run(setup, out, cache, [g1], test_env={'STILLBLEED_TEST_DATA_FAIL': '2'})
    check(rc == 1 and 'Preparing the compiler' in text and 'reads all 2 disc images where they are' in text,
          'N1 disc 2 not installed, images side by side: the whole set in place, then the compiler (exit %d)' % rc)
    # ... with disc 2 somewhere the game does not look: refused
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + far]], test_env={'STILLBLEED_TEST_DATA_FAIL': '2'})
    check(rc == EXIT_DISC and 'is not where' in text and 'Preparing the compiler' not in text,
          'N1 disc 2 not installed and its image elsewhere: refused before the compiler (exit %d)' % rc)
    # disc 1's data cannot be written: in place too
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + far]], test_env={'STILLBLEED_TEST_DATA_FAIL': '1'})
    check(rc == EXIT_DISC and 'is not where' in text and 'Preparing the compiler' not in text,
          'N1 disc 1 not installed and disc 2 elsewhere: refused (exit %d)' % rc)
    # read in place, chosen: an image elsewhere is refused, side by side is fine
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + far]], data='--disc-in-place')
    check(rc == EXIT_DISC and 'is not where' in text, 'N1 --disc-in-place, disc 2 elsewhere: refused (exit %d)' % rc)
    rc, text = run(setup, out, cache, [g1], data='--disc-in-place')
    check(rc == 1 and 'Preparing the compiler' in text, 'N1 --disc-in-place, side by side: the compiler (exit %d)' % rc)
    # D2-2b point 3: a folder beside disc 1's whose name starts with '.' is one
    # the game never looks in (hle.c discset_build, discset.h): refused too
    dot = copy_disc(g2, os.path.join(os.path.dirname(os.path.dirname(g1)), '.Disc 2'))
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + dot]], data='--disc-in-place')
    check(rc == EXIT_DISC and 'is not where' in text,
          'D2-2b --disc-in-place, disc 2 in a folder beside named .Disc 2: refused (exit %d)' % rc)
    shutil.rmtree(os.path.dirname(dot), ignore_errors=True)
    # not enough space for the set: decided for all discs at once
    shutil.rmtree(os.path.join(out, 'data'), ignore_errors=True)
    rc, text = run(setup, out, cache, [g1], test_env={'STILLBLEED_TEST_FREE_BYTES': '1000'})
    data = os.path.join(out, 'data')
    sbds = [n for n in os.listdir(data) if n.endswith('.sbd')] if os.path.isdir(data) else []
    check(rc == 1 and 'game data of the 2 discs needs' in text and 'Preparing the compiler' in text and not sbds,
          'N1 too little space for the set: none installed, read in place (exit %d, %s)' % (rc, sbds))
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + far]], test_env={'STILLBLEED_TEST_FREE_BYTES': '1000'})
    check(rc == EXIT_DISC and 'needs' in text and 'is not where' in text,
          'N1 too little space and disc 2 elsewhere: refused, saying both (exit %d)' % rc)
    # installed whole, the images' places do not matter (RecompLauncher's separate inputs)
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + far]])
    sbds = [n for n in os.listdir(data) if n.endswith('.sbd')] if os.path.isdir(data) else []
    check(rc == 1 and 'Preparing the compiler' in text and len(sbds) == 2,
          'N1 installed: disc 2 from anywhere, both in data (exit %d, %s)' % (rc, sbds))
    shutil.rmtree(os.path.dirname(os.path.dirname(far)), ignore_errors=True)


GAME_EXE = {'stillbleed-setup.exe': 'illbleed.exe'}   # another game's: --game-exe


def data_sha(path):
    """discdata_verify's SHA-256: the sectors after the header (discdata.c H_DATAOFF)"""
    with open(path, 'rb') as f:
        hdr = f.read(4096)
        f.seek(int.from_bytes(hdr[24:32], 'little'))
        return hashlib.sha256(f.read()).hexdigest()


def test_installed_set(setup, work, out, cache, g1, g2, f1, expected):
    """code review D2-2 N2: "Already built" checks every disc's installed
    data and repairs a damaged or missing one without a rebuild; N4: a
    sheet whose tracks are gone is not "another game's disc" """
    exe_name = GAME_EXE.get(os.path.basename(setup).lower())
    if not exe_name:
        print('skip  N2: the game exe name of %s is not known here' % os.path.basename(setup))
        return
    shutil.rmtree(out, ignore_errors=True)
    rc, text = run(setup, out, cache, [g1])   # both discs installed; stops at the compiler
    data = os.path.join(out, 'data')
    sbds = sorted(n for n in os.listdir(data) if n.endswith('.sbd'))
    n2 = [n for n in sbds if n.endswith('disc2.sbd')]
    n1 = [n for n in sbds if not n.endswith('disc2.sbd')]
    if rc != 1 or len(n1) != 1 or len(n2) != 1:
        check(False, 'N2: the set installed for the "built" game (exit %d, %s)' % (rc, sbds))
        return
    d1, d2 = os.path.join(data, n1[0]), os.path.join(data, n2[0])
    # a game "built" by an earlier run (test_setup_flow's way: only hashed)
    exe = os.path.join(out, exe_name)
    with open(exe, 'wb') as f:
        f.write(b'MZ a built game')
    boot = os.path.join(data, 'files', '1ST_READ.BIN')
    os.makedirs(os.path.dirname(boot), exist_ok=True)
    with open(boot, 'wb') as f:
        f.write(f1['1ST_READ.BIN'])

    def sha(p):
        return hashlib.sha256(open(p, 'rb').read()).hexdigest()
    good2 = data_sha(d2)
    build = {'format': 1, 'version': expected['version'], 'mode': 'lto', 'toolchain': 'tc-settest',
             'exe_sha256': sha(exe), 'boot_sha256': sha(boot), 'disc': g1, 'disc_kind': 'gdi',
             'disc_fingerprint': '', 'manifest': '', 'boot_check': 'title cyc=1 ram=00',
             'game_data': n1[0], 'game_data_sha256': data_sha(d1), 'game_data_size': os.path.getsize(d1),
             'set': [{'number': 2, 'disc': g2, 'game_data': n2[0], 'game_data_sha256': good2,
                      'game_data_size': os.path.getsize(d2)}]}
    bj = os.path.join(out, 'build.json')
    with open(bj, 'w') as f:
        json.dump(build, f, indent=2)
    rc, text = run(setup, out, cache, [g1])
    check(rc == 0 and 'Already built' in text, 'N2: the set as recorded: Already built (exit %d)' % rc)

    # N11: a rerun hashes disc 2's data in full only when something changed:
    # the record above has no time (an older setup), so it is hashed and its
    # time recorded; the next run only quick-checks it
    log = os.path.join(out, 'logs', 'setup.log')
    s0 = json.load(open(bj))['set'][0]
    check('hashed in full (no length and time recorded' in open(log, encoding='utf-8').read() and
          s0.get('game_data_mtime') and s0['game_data_sha256'] == good2,
          'N11: an older record: disc 2 hashed in full once, its time recorded (%s)' % s0.get('game_data_mtime'))
    rc, text = run(setup, out, cache, [g1])
    lt = open(log, encoding='utf-8').read()
    check(rc == 0 and 'Already built' in text and 'unchanged (length, time and header as recorded)' in lt and
          'hashed in full' not in lt, 'N11: unchanged: quick-checked, not hashed again (exit %d)' % rc)
    # damage the length and time do not show (the time put back): the quick
    # check passes; --repair (the stub's --setup) hashes in full and repairs
    with open(d2, 'rb') as f:
        off = int.from_bytes(f.read(4096)[24:32], 'little')
    st = os.stat(d2)
    flow.flip(d2, off + 100)
    os.utime(d2, ns=(st.st_atime_ns, st.st_mtime_ns))
    rc, text = run(setup, out, cache, [g1])
    check(rc == 0 and 'Already built' in text, 'N11: damage with the time put back: the quick check passes (exit %d)' % rc)
    rc, text = run(setup, out, cache, [g1], '--repair')
    check(rc == 0 and 'repairing it' in text and data_sha(d2) == good2 and 'Preparing the compiler' not in text,
          'N11 --repair: disc 2 hashed in full and repaired (exit %d)' % rc)
    # a rebuild (another version over the set): disc 2's data unchanged is
    # kept without reading its image or hashing it
    b3 = json.load(open(bj))
    with open(bj, 'w') as f:
        json.dump(dict(b3, version='0.0.0-older'), f, indent=2)
    rc, text = run(setup, out, cache, [g1])
    check(rc == 1 and 'Disc 2: the installed game data is unchanged' in text and 'Disc 2 checked' not in text and
          'Preparing the compiler' in text, 'N11 a rebuild: disc 2\'s unchanged data kept, its image not read (exit %d)' % rc)
    with open(bj, 'w') as f:
        json.dump(b3, f, indent=2)

    # disc 2's data damaged: repaired from its image, nothing rebuilt
    with open(d2, 'rb') as f:
        off = int.from_bytes(f.read(4096)[24:32], 'little')
    flow.flip(d2, off + 100)
    rc, text = run(setup, out, cache, [g1])
    check(rc == 0 and 'Game data of disc 2' in text and 'repairing it' in text and 'Preparing the compiler' not in text
          and data_sha(d2) == good2, 'N2 disc 2 damaged: repaired without a rebuild (exit %d)' % rc)
    b2 = json.load(open(bj))
    check(b2['exe_sha256'] == build['exe_sha256'] and b2['game_data_sha256'] == build['game_data_sha256'] and
          b2['set'][0]['game_data_sha256'] == good2, 'N2: build.json keeps the build and records disc 2 again')
    # disc 2's data deleted: written again
    os.remove(d2)
    rc, text = run(setup, out, cache, [g1])
    check(rc == 0 and os.path.exists(d2) and data_sha(d2) == good2 and 'Preparing the compiler' not in text,
          'N2 disc 2 deleted: written again (exit %d)' % rc)
    rc, text = run(setup, out, cache, [g1])
    check(rc == 0 and 'Already built' in text, 'N2: then Already built (exit %d)' % rc)

    # D2-2b point 2: a rebuild over the installed set (an older version's
    # build.json) where one disc's data cannot be written: setup fails and the
    # other discs' data stays; the set is not switched to in place
    older = dict(build, version='0.0.0-older')
    with open(bj, 'w') as f:
        json.dump(older, f, indent=2)
    flow.flip(d2, off + 100)
    rc, text = run(setup, out, cache, [g1], test_env={'STILLBLEED_TEST_DATA_FAIL': '2'})
    check(rc == EXIT_DISC and 'is installed and is kept' in text and 'Preparing the compiler' not in text
          and os.path.exists(d1) and data_sha(d1) == build['game_data_sha256'] and 'reads all 2' not in text,
          'D2-2b disc 2 cannot be written over an installed set: fails, disc 1\'s data kept (exit %d)' % rc)
    if os.path.exists(d2):
        os.remove(d2)
    rc, text = run(setup, out, cache, [g1], test_env={'STILLBLEED_TEST_FREE_BYTES': '1000'})
    check(rc == EXIT_DISC and 'needs' in text and 'is installed and is kept' in text and os.path.exists(d1),
          'D2-2b too little space for disc 2 over an installed set: fails, disc 1\'s data kept (exit %d)' % rc)
    rc, text = run(setup, out, cache, [g1])   # space again: disc 2 written, the rebuild goes on
    check(rc == 1 and 'Preparing the compiler' in text and os.path.exists(d2) and data_sha(d2) == good2,
          'D2-2b then with space: disc 2 written again, on to the compiler (exit %d)' % rc)
    with open(bj, 'w') as f:
        json.dump(build, f, indent=2)

    # N4: disc 2's sheet without its track, the data installed: not "another game's"
    trk2 = os.path.join(os.path.dirname(g2), 'track03.bin')
    os.replace(trk2, trk2 + '.away')
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + g2]])
    check(rc == 0 and 'is not a disc of' not in text and 'installed game data stands in' in text and 'Already built' in text,
          'N4 disc 2 sheet without its track, data installed: the data stands in (exit %d)' % rc)
    # ... and its data damaged too: nothing to repair it from
    flow.flip(d2, off + 100)
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + g2]])
    check(rc == EXIT_DISC and 'not found to repair' in text, 'N2 disc 2 damaged and its image unreadable: refused (exit %d)' % rc)
    # ... and nothing installed: "tracks missing", not "not a disc of"
    os.remove(bj)
    shutil.rmtree(data, ignore_errors=True)
    rc, text = run(setup, out, cache, [['--disc1=' + g1], ['--disc2=' + g2]])
    check(rc == EXIT_DISC and 'tracks missing' in text and 'is not a disc of' not in text,
          'N4 a sheet without its track, nothing installed: says the tracks are missing (exit %d)' % rc)
    os.replace(trk2 + '.away', trk2)


def test_inplace_choice(setup, work, out, cache, g1, g2):
    """code review D2-3 #1: read in place, the image the player chose for disc
    2 is the one the game opens: data\\disc_image.txt names it on a
    "disc2=" line (hle.c takes it before its folder scan, which could find
    another image of disc 2 first)"""
    exe_name = GAME_EXE.get(os.path.basename(setup).lower())
    if not exe_name:
        print('skip  D2-3 #1: the game exe name of %s is not known here' % os.path.basename(setup))
        return
    shutil.rmtree(out, ignore_errors=True)
    # a second image of disc 2 beside the first (the same track), the player's choice
    chosen = os.path.join(os.path.dirname(g2), 'zz chosen.gdi')
    shutil.copy2(g2, chosen)
    discs = [['--disc1=' + g1], ['--disc2=' + chosen]]
    rc, text = run(setup, out, cache, discs, data='--disc-in-place')
    log = os.path.join(out, 'logs', 'setup.log')
    lt = open(log, encoding='utf-8').read() if os.path.exists(log) else ''
    fps = [ln.split('disc 1 fingerprint ')[1].strip() for ln in lt.splitlines() if 'disc 1 fingerprint ' in ln]
    if rc != 1 or not fps:
        check(False, 'D2-3 #1: the set read in place up to the compiler (exit %d, fingerprint %s)' % (rc, fps))
        os.remove(chosen)
        return
    # a game "built" by that run, reading in place (test_installed_set's way)
    data = os.path.join(out, 'data')
    exe = os.path.join(out, exe_name)
    with open(exe, 'wb') as f:
        f.write(b'MZ a built game')
    boot = os.path.join(data, 'files', '1ST_READ.BIN')
    os.makedirs(os.path.dirname(boot), exist_ok=True)
    if not os.path.exists(boot):
        with open(boot, 'wb') as f:
            f.write(b'boot')

    def sha(p):
        return hashlib.sha256(open(p, 'rb').read()).hexdigest()
    ver = json.load(open(os.path.join(os.path.dirname(setup), 'expected.json')))['version']
    build = {'format': 1, 'version': ver, 'mode': 'lto', 'toolchain': 'tc-settest', 'exe_sha256': sha(exe),
             'boot_sha256': sha(boot), 'disc': g1, 'disc_kind': 'gdi', 'disc_fingerprint': fps[-1], 'manifest': '',
             'boot_check': 'title cyc=1 ram=00', 'game_data': '', 'game_data_sha256': '', 'game_data_size': 0,
             'set': [{'number': 2, 'disc': g2, 'game_data': '', 'game_data_sha256': '', 'game_data_size': 0}]}
    with open(os.path.join(out, 'build.json'), 'w') as f:
        json.dump(build, f, indent=2)
    dit = os.path.join(data, 'disc_image.txt')
    with open(dit, 'w', encoding='utf-8') as f:
        f.write(g1 + '\n')   # an earlier setup's file: disc 1 only
    rc, text = run(setup, out, cache, discs, data='--disc-in-place')
    lines = open(dit, encoding='utf-8').read().splitlines() if os.path.exists(dit) else []
    check(rc == 0 and 'Already built' in text and lines == [g1, 'disc2=' + chosen],
          'D2-3 #1 read in place: disc_image.txt names the chosen disc 2 (exit %d, %s)' % (rc, lines))
    os.remove(chosen)
    shutil.rmtree(out, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--setup', required=True)
    ap.add_argument('--work', required=True)
    ap.add_argument('--game-exe', help="the built game's name, for a setup not listed in GAME_EXE")
    a = ap.parse_args()
    if a.game_exe:
        GAME_EXE[os.path.basename(a.setup).lower()] = a.game_exe
    work = os.path.abspath(a.work)
    if os.path.isdir(work):
        shutil.rmtree(work)
    sdir, out, cache = (os.path.join(work, n) for n in ('setup', 'game', 'cache'))
    os.makedirs(sdir)
    setup = os.path.join(sdir, os.path.basename(a.setup))
    shutil.copy2(a.setup, setup)
    g1, f1 = make_set_disc(os.path.join(work, 'set', 'Disc 1'), 'T88888S', 'V1.000', 1, 2)
    g2, f2 = make_set_disc(os.path.join(work, 'set', 'Disc 2'), 'T88888S', 'V1.000', 2, 2)
    other, _ = flow.make_disc(os.path.join(work, 'other'), 'T77777X', 'V1.000')

    def listing(files):
        return [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()} for p, d in sorted(files.items())]
    expected = {
        'version': '0.0.0-settest',
        'disc': {'product': 'T88888S', 'version': 'V1.000', 'device': 'GD-ROM1/2'},
        'files': listing(f1),
        'set': [{'number': 2, 'device': 'GD-ROM2/2', 'files': listing(f2)}],
        'boot_check': {'hash': 'title cyc=1 ram=00'},
    }
    with open(os.path.join(sdir, 'expected.json'), 'w') as f:
        json.dump(expected, f, indent=2)

    # disc 1's image alone: disc 2 is found in the folder next to it
    rc, text = run(setup, out, cache, [g1])
    data = os.path.join(out, 'data')
    sbds = sorted(n for n in os.listdir(data) if n.endswith('.sbd')) if os.path.isdir(data) else []
    check('Disc set (2 discs): 1 found, 2 found' in text, 'disc 1 alone: the set is found (1 found, 2 found)')
    check('Disc 2 checked: every file matches the original' in text, 'disc 2 is checked against its own list')
    check(len(sbds) == 2 and 'disc2.sbd' in ' '.join(sbds), 'both discs installed as game data side by side: %s' % sbds)
    check(rc == 1 and 'Preparing the compiler' in text, 'then the compiler step (no toolchain: exit %d)' % rc)

    # RecompLauncher's form, in any order
    rc, text = run(setup, out, cache, [['--disc2=' + g2], ['--disc1=' + g1]])
    check('Disc set (2 discs): 1 found, 2 found' in text and rc == 1 and 'Preparing the compiler' in text,
          '--disc2= / --disc1=: the set, the discs checked, the compiler step (exit %d)' % rc)

    # disc 2 does not match its list: a wrong disc, before the compiler
    trk2 = os.path.join(os.path.dirname(g2), 'track03.bin')
    flow.flip(trk2, 34 * 2352 + 16 + 5)   # OTHER.TXT's first sector
    rc, text = run(setup, out, cache, [g1])
    check(rc == EXIT_DISC and 'OTHER.TXT does not match' in text and 'Preparing the compiler' not in text,
          'a damaged disc 2: refused as a wrong disc (exit %d)' % rc)
    # N11: the player's own image for disc 2 (the setup window's disc box with
    # a second image) is used instead of the damaged one the scan finds, and
    # of two given for disc 2 the later one
    good = os.path.join(work, 'good disc 2')
    flow.flip(trk2, 34 * 2352 + 16 + 5)
    g2good = copy_disc(g2, good)
    flow.flip(trk2, 34 * 2352 + 16 + 5)
    rc, text = run(setup, out, cache, [g1, g2good])
    check(rc == 1 and 'Disc 2 checked' in text and 'good disc 2' in text and 'Preparing the compiler' in text,
          'N11 a damaged disc 2 beside disc 1, the player\'s own disc 2 given: that one is used (exit %d)' % rc)
    rc, text = run(setup, out, cache, [g1, g2, g2good])
    check(rc == 1 and 'Disc 2 checked' in text and 'Preparing the compiler' in text,
          'N11 two images given for disc 2: the later one is used (exit %d)' % rc)
    # D2-3 #6: an image given wins over a folder given after it (the damaged
    # disc 2's folder), whatever the order
    rc, text = run(setup, out, cache, [g1, ['--disc2=' + g2good], os.path.dirname(g2)])
    check(rc == 1 and 'Disc 2 checked' in text and 'good disc 2' in text and 'Preparing the compiler' in text,
          'D2-3 #6 --disc2=<image> then --disc <folder with a damaged disc 2>: the image is used (exit %d)' % rc)
    shutil.rmtree(good, ignore_errors=True)
    flow.flip(trk2, 34 * 2352 + 16 + 5)

    # disc 2 missing (and no installed copy recorded): refused
    shutil.rmtree(os.path.join(out, 'data'), ignore_errors=True)
    os.replace(os.path.dirname(g2), os.path.join(work, 'disc2-away'))   # out of the set's folders
    rc, text = run(setup, out, cache, [g1])
    check(rc == EXIT_DISC and 'disc 2' in text and 'missing' in text and 'Preparing the compiler' not in text,
          'disc 2 missing: refused, naming it (exit %d)' % rc)
    os.replace(os.path.join(work, 'disc2-away'), os.path.dirname(g2))

    # an image of another game among the discs given: refused
    rc, text = run(setup, out, cache, [g1, other])
    check(rc == EXIT_DISC and 'is not a disc of' in text, 'another game\'s image: refused (exit %d)' % rc)

    test_whole_set(setup, work, out, cache, g1, g2)
    test_installed_set(setup, work, out, cache, g1, g2, f1, expected)
    test_inplace_choice(setup, work, out, cache, g1, g2)

    if FAILS:
        print('%d check(s) failed' % len(FAILS))
        return 1
    print('all checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
