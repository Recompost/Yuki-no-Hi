"""test_setup_flow: stillbleed-setup's disc and game-data paths, on a fake disc.

    python -I test_setup_flow.py --setup <stillbleed-setup.exe> --fakegame <test_setup_fakegame.exe> --work <dir>

No game data: the disc is a synthetic GD-ROM image (a .gdi with one data
track at LBA 45000: an IP.BIN with a made-up product number and an ISO 9660
tree of three made-up files), and expected.json describes that disc.  The
built game is test_setup_fakegame, which writes one fixed boot-check hash.
Everything is written under --work (removed first); nothing is installed
anywhere else, and no run reaches the network: a run that gets as far as the
compiler step is given a --toolchain that does not exist and fails there.
The fake boot file has no VMU save icon: setup's icon step logs that and
goes on (the game would get the default icon).

Covers review 4:
  A-3  a built game whose game data is missing or damaged: only the data is
       written again (from the image), the boot check runs, setup stops
       before the compiler; "Already built" once it verifies
  A-2  the image's sheet is there but its track is gone: setup uses the
       installed game data
       ... and with the data damaged too: a "wrong-input disc" refusal that
       asks for the image (exit 2), not a crash or a rebuild
  A-7  an .sbd setup has no record of is written again from the image;
       setup marks the work\\ folder it creates as its own
and the in-game updater's setup options:
  U    --update-check on|off writes update_check into illbleed.ini (the rest
       of the file kept); --update reuses the installed game data (checked
       once when the image is gone), never rewrites it (damaged: refused,
       exit 2), leaves the old build untouched when the new one fails, and
       refuses launcher installs and installs without build.json
  D    started with no arguments by a double-click (a console of its own) it
       opens the release's top-level exe, one folder up; without that exe,
       or from somebody's console, it prints the usage
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

EXIT_DISC = 2
FAILS = []


def check(cond, what):
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond:
        FAILS.append(what)


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


# ------------------------------------------------------------------ the fake disc

HD_LBA = 45000
NSECT = 64


def dir_record(name, lba, size, is_dir):
    nb = name if isinstance(name, bytes) else name.encode('ascii')
    ln = 33 + len(nb)
    ln += ln & 1
    r = bytearray(ln)
    r[0] = ln
    r[2:6] = lba.to_bytes(4, 'little')
    r[6:10] = lba.to_bytes(4, 'big')
    r[10:14] = size.to_bytes(4, 'little')
    r[14:18] = size.to_bytes(4, 'big')
    r[25] = 2 if is_dir else 0
    r[28] = 1
    r[32] = len(nb)
    r[33:33 + len(nb)] = nb
    return bytes(r)


def make_disc(folder, product, version):
    """a .gdi with one 2352-byte data track; returns (gdi, files {path: bytes})"""
    os.makedirs(folder, exist_ok=True)
    rnd = hashlib.sha256(b'stillbleed setup test').digest()

    def blob(n, salt):
        out = bytearray()
        k = 0
        while len(out) < n:
            out += hashlib.sha256(rnd + salt + k.to_bytes(4, 'little')).digest()
            k += 1
        return bytes(out[:n])

    files = {'1ST_READ.BIN': blob(5000, b'boot'), 'AMAZON/MANATEE.DRV': blob(3000, b'drv'),
             'OTHER.TXT': blob(2100, b'other')}
    user = [bytearray(2048) for _ in range(NSECT)]
    ip = user[0]
    ip[0:16] = b'SEGA SEGAKATANA '
    ip[0x10:0x20] = b'SEGA ENTERPRISES'
    ip[0x30:0x38] = b'U       '
    ip[0x40:0x4A] = product.ljust(10).encode()
    ip[0x4A:0x50] = version.ljust(6).encode()
    ip[0x50:0x58] = b'20260101'
    ip[0x60:0x70] = b'1ST_READ.BIN    '
    ip[0x80:0x80 + 16] = b'SETUP TEST DISC '
    root_lba, amazon_lba = HD_LBA + 20, HD_LBA + 21
    places = {'1ST_READ.BIN': 24, 'AMAZON/MANATEE.DRV': 30, 'OTHER.TXT': 34}
    for p, s in places.items():
        d = files[p]
        for i in range(0, len(d), 2048):
            chunk = d[i:i + 2048]
            user[s + i // 2048][:len(chunk)] = chunk
    root = (dir_record(b'\x00', root_lba, 2048, True) + dir_record(b'\x01', root_lba, 2048, True) +
            dir_record('1ST_READ.BIN;1', HD_LBA + places['1ST_READ.BIN'], len(files['1ST_READ.BIN']), False) +
            dir_record('AMAZON', amazon_lba, 2048, True) +
            dir_record('OTHER.TXT;1', HD_LBA + places['OTHER.TXT'], len(files['OTHER.TXT']), False))
    user[20][:len(root)] = root
    am = (dir_record(b'\x00', amazon_lba, 2048, True) + dir_record(b'\x01', root_lba, 2048, True) +
          dir_record('MANATEE.DRV;1', HD_LBA + places['AMAZON/MANATEE.DRV'], len(files['AMAZON/MANATEE.DRV']),
                     False))
    user[21][:len(am)] = am
    pvd = user[16]
    pvd[0] = 1
    pvd[1:6] = b'CD001'
    pvd[6] = 1
    pvd[40:72] = b'SETUPTEST'.ljust(32)
    pvd[156:156 + 34] = dir_record(b'\x00', root_lba, 2048, True)
    user[17][0] = 255
    user[17][1:6] = b'CD001'
    track = bytearray()
    for i, u in enumerate(user):
        s = bytearray(2352)
        s[1:11] = b'\xff' * 10
        s[15] = 1
        s[16:16 + 2048] = u
        track += s
    with open(os.path.join(folder, 'track03.bin'), 'wb') as f:
        f.write(track)
    gdi = os.path.join(folder, 'disc.gdi')
    with open(gdi, 'w', newline='\n') as f:
        f.write('1\n3 %d 4 2352 track03.bin 0\n' % HD_LBA)
    return gdi, files


# ------------------------------------------------------------------ setup runs

def run(setup, out, cache, disc, *extra):
    cmd = [setup, '--out', out, '--cache', cache, '--install-data', '--keep-cache', '--jobs', '2',
           '--toolchain', os.path.join(os.path.dirname(out), 'no-such-toolchain.zip')]
    if disc:
        cmd += ['--disc', disc]
    cmd += list(extra)
    env = {k: v for k, v in os.environ.items() if not k.startswith('ILLBLEED_') and k != 'RECOMPLAUNCHER_DATA'}
    p = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding='utf-8',
                       errors='replace', timeout=300, env=env)
    log = ''
    lp = os.path.join(out, 'logs', 'setup.log')
    if os.path.exists(lp):
        with open(lp, encoding='utf-8', errors='replace') as f:
            log = f.read()
    print('      | exit %d' % p.returncode)
    for ln in (p.stdout + p.stderr).splitlines()[-8:]:
        print('      | ' + ln)
    return p.returncode, p.stdout + p.stderr, log


def no_args(a, work):
    """D: the folders of a release: <root>/<stub>, <root>/setup/<setup>"""
    root = os.path.join(work, 'release')
    os.makedirs(os.path.join(root, 'setup'))
    setup = shutil.copy2(a.setup, os.path.join(root, 'setup', 'stillbleed-setup.exe'))
    said = os.path.join(work, 'stub_said.txt')
    env = dict(os.environ, TEST_FAKESTUB_OUT=said)

    def double_click():
        si = subprocess.STARTUPINFO()
        si.dwFlags, si.wShowWindow = subprocess.STARTF_USESHOWWINDOW, 0   # its console unseen
        return subprocess.run([setup], env=env, startupinfo=si, timeout=60,
                              creationflags=subprocess.CREATE_NEW_CONSOLE).returncode

    rc = double_click()
    check(rc != 0 and not os.path.exists(said), 'D no top-level exe: the usage (exit %d)' % rc)
    shutil.copy2(a.fakegame, os.path.join(root, 'STILLBLEED.exe'))
    p = subprocess.run(['cmd', '/c', setup], env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
    time.sleep(0.5)
    check(p.returncode != 0 and 'usage:' in p.stderr and not os.path.exists(said),
          'D from a console: the usage, nothing opened (exit %d)' % p.returncode)
    rc = double_click()
    for _ in range(100):
        if os.path.exists(said) and os.path.getsize(said):
            break
        time.sleep(0.1)
    got = open(said).read() if os.path.exists(said) else ''
    check(rc == 0 and os.path.normcase(got) == os.path.normcase(root),
          'D a double-click opens the top-level exe in its folder (exit %d, %r)' % (rc, got))


def flip(path, offset):
    with open(path, 'r+b') as f:
        f.seek(offset)
        b = f.read(1)
        f.seek(offset)
        f.write(bytes([b[0] ^ 0x5A]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--setup', required=True)
    ap.add_argument('--fakegame', required=True)
    ap.add_argument('--work', required=True)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    if os.path.isdir(work):
        shutil.rmtree(work)
    sdir, out, cache, imgdir = (os.path.join(work, n) for n in ('setup', 'game', 'cache', 'image'))
    os.makedirs(sdir)
    setup = os.path.join(sdir, 'stillbleed-setup.exe')
    shutil.copy2(a.setup, setup)
    no_args(a, work)
    gdi, files = make_disc(imgdir, 'T99999T', 'V9.001')
    expected = {
        'version': '0.0.0-setuptest',
        'disc': {'product': 'T99999T', 'version': 'V9.001'},
        'files': [{'path': p, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
                  for p, d in sorted(files.items())],
        'boot_check': {'hash': 'title cyc=1 ram=00'},
    }
    with open(os.path.join(sdir, 'expected.json'), 'w') as f:
        json.dump(expected, f, indent=2)

    # a game "built" by an earlier run: the exe, the boot file, build.json;
    # its game data is gone
    os.makedirs(os.path.join(out, 'data', 'files'))
    exe = os.path.join(out, 'illbleed.exe')
    shutil.copy2(a.fakegame, exe)
    boot = os.path.join(out, 'data', 'files', '1ST_READ.BIN')
    with open(boot, 'wb') as f:
        f.write(files['1ST_READ.BIN'])
    build = {'format': 1, 'version': expected['version'], 'mode': 'lto', 'toolchain': 'tc-setuptest',
             'exe_sha256': sha(exe), 'boot_sha256': sha(boot), 'disc': gdi, 'disc_kind': 'gdi',
             'disc_fingerprint': '', 'manifest': '', 'boot_check': 'title cyc=1 ram=00',
             'game_data': 'illbleed.sbd', 'game_data_sha256': '0' * 64, 'game_data_size': 1}
    bj = os.path.join(out, 'build.json')
    with open(bj, 'w') as f:
        json.dump(build, f, indent=2)
    sbd = os.path.join(out, 'data', 'illbleed.sbd')

    # A-3: the data is missing: repaired from the image, no rebuild
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0, 'A-3 missing data: setup succeeds (exit %d)' % rc)
    check('notice: STILLBLEED is an unofficial fan project, provided as is' in log and
          'without warranty' not in text,
          'notice: not a console, so one line in setup.log and nothing on the output')
    check(os.path.exists(sbd), 'A-3 missing data: the game data is written again')
    check('repairing it from your disc image' in text, 'A-3 missing data: says it repairs the data')
    check('Preparing the compiler' not in text and 'no-such-toolchain' not in log,
          'A-3 missing data: no compiler step')
    check('boot check: exit 0' in log, 'A-3 missing data: the boot check ran on the new data')
    check(not os.path.exists(os.path.join(cache, 'work')), 'A-3 missing data: no work folder in the cache')
    b2 = json.load(open(bj))
    check(b2['exe_sha256'] == build['exe_sha256'] and b2['boot_sha256'] == build['boot_sha256'] and
          b2['toolchain'] == 'tc-setuptest' and b2['game_data'] == 'illbleed.sbd' and
          len(b2['game_data_sha256']) == 64 and b2['game_data_sha256'] != build['game_data_sha256'] and
          b2['game_data_size'] == os.path.getsize(sbd),
          'A-3 missing data: build.json keeps the build and records the new data')
    with open(os.path.join(out, 'data', 'disc_image.txt')) as f:
        check(f.read().strip() == 'illbleed.sbd', 'A-3: disc_image.txt names the game data')

    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0 and 'Already built' in text, 'A-3: a second run finds it built')
    good_sha = sha(sbd)

    # A-3: damaged data (a byte in the first chunk's sectors): repaired
    with open(sbd, 'rb') as f:
        hdr = f.read(4096)
    data_off = int.from_bytes(hdr[24:32], 'little')   # discdata.c H_DATAOFF
    flip(sbd, data_off + 100)
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0 and 'repairing it from your disc image' in text and 'Preparing the compiler' not in text,
          'A-3 damaged data: repaired without a rebuild (exit %d)' % rc)
    check(sha(sbd) == good_sha, 'A-3 damaged data: the repaired file is the good one again')
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0 and 'Already built' in text, 'A-3 damaged data: then built')

    # A-2: the image's sheet is there, its track is gone: the installed data is the disc
    trk = os.path.join(imgdir, 'track03.bin')
    os.replace(trk, trk + '.away')
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0 and 'using the installed game data' in text and 'Already built' in text,
          'A-2 sheet without its track: setup uses the installed game data (exit %d)' % rc)
    # ... and with the data damaged too: refused, asking for the image
    flip(sbd, data_off + 100)
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == EXIT_DISC and 'wrong-input disc' in text and 'disc image' in text and
          'Preparing the compiler' not in text,
          'A-2 no image and damaged data: refused with a request for the image (exit %d)' % rc)
    # the image back: repaired
    os.replace(trk + '.away', trk)
    rc, text, log = run(setup, out, cache, gdi)
    check(rc == 0 and sha(sbd) == good_sha, 'A-2 the image back: the data is repaired (exit %d)' % rc)

    # --update-check: the updater's daily check, written into illbleed.ini
    # (the rest of the file as it was), also when the game is already built
    ini = os.path.join(out, 'illbleed.ini')
    with open(ini, 'w', newline='\r\n') as f:
        f.write('# kept\npreset = enhanced\nvolume = 80\n')
    rc, text, log = run(setup, out, cache, gdi, '--update-check', 'on')
    lines = open(ini).read().splitlines()
    check(rc == 0 and 'Already built' in text and lines == ['# kept', 'preset = enhanced', 'volume = 80',
                                                             'update_check = 1'],
          'U --update-check on: added to illbleed.ini, the rest kept (%r)' % lines)
    rc, text, log = run(setup, out, cache, gdi, '--update-check', 'off')
    lines = open(ini).read().splitlines()
    check(rc == 0 and lines.count('update_check = 0') == 1 and 'update_check = 1' not in lines and
          'volume = 80' in lines, 'U --update-check off: the line replaced (%r)' % lines)

    # --update (the game's updater): a newer release's setup over this
    # install.  Nothing is asked, the game data is reused (never written),
    # and the old build stays until the new one is built and checked: here
    # the run stops at the compiler (no toolchain), the old game untouched.
    expected['version'] = '0.0.1-setuptest'
    with open(os.path.join(sdir, 'expected.json'), 'w') as f:
        json.dump(expected, f, indent=2)
    exe_sha, sbd_m, bj_text = sha(exe), os.stat(sbd).st_mtime_ns, open(bj).read()
    rc, text, log = run(setup, out, cache, None, '--update')
    check(rc != 0 and 'Updating STILLBLEED 0.0.0-setuptest to 0.0.1-setuptest' in text and
          'no-such-toolchain' in text, 'U --update: a new version is built (stops at the compiler here, exit %d)' % rc)
    check('reusing it' in text and os.stat(sbd).st_mtime_ns == sbd_m, 'U --update: the installed game data is reused')
    check(sha(exe) == exe_sha and open(bj).read() == bj_text, 'U --update failed: the old game and build.json untouched')
    # the image gone: the installed data is the disc, checked once against its recorded SHA-256
    os.replace(trk, trk + '.away')
    rc, text, log = run(setup, out, cache, None, '--update')
    check(rc != 0 and 'update: the installed game data verifies' in log and 'no-such-toolchain' in text and
          os.stat(sbd).st_mtime_ns == sbd_m,
          'U --update without the image: the installed data verifies once and is used (exit %d)' % rc)
    # ... damaged: refused (exit 2), the data left as it is (not deleted, not rewritten)
    flip(sbd, data_off + 100)
    rc, text, log = run(setup, out, cache, None, '--update')
    # (refused by the disc identity check, or by the data check: either way before anything is written)
    check(rc == EXIT_DISC and 'wrong-input disc' in text and os.path.exists(sbd) and 'Installing' not in text and
          sha(exe) == exe_sha and open(bj).read() == bj_text,
          'U --update with damaged data: refused, nothing changed (exit %d)' % rc)
    flip(sbd, data_off + 100)
    os.replace(trk + '.away', trk)
    # a launcher's install: --update refuses (the launcher updates it)
    b3 = json.load(open(bj))
    b3['launcher'] = True
    with open(bj, 'w') as f:
        json.dump(b3, f, indent=2)
    rc, text, log = run(setup, out, cache, None, '--update')
    check(rc != 0 and 'managed by a launcher' in text, 'U --update on a launcher install: refused (exit %d)' % rc)
    with open(bj, 'w') as f:
        f.write(bj_text)
    rc, text, log = run(setup, out, cache, None, '--update', '--launcher')
    check(rc != 0 and 'not for launchers' in text, 'U --update --launcher: refused (exit %d)' % rc)

    # A-7: an .sbd setup has no record of (a fresh install over a copied-in
    # file) is written again from the image, not reused; the run then stops
    # at the compiler (a --toolchain that does not exist), after marking the
    # work folder it created
    os.remove(bj)
    flip(sbd, data_off + 100)
    flip(sbd, data_off + 100)   # the same bytes: a valid file, but not this install's
    before = os.stat(sbd).st_mtime_ns
    rc, text, log = run(setup, out, cache, gdi)
    check('was not written by this install' in text, 'A-7 an unrecorded .sbd: setup says it writes it again')
    check(os.stat(sbd).st_mtime_ns != before and sha(sbd) == good_sha,
          'A-7 an unrecorded .sbd: written again from the image')
    check(rc != 0 and 'no-such-toolchain' in text, 'A-7 the run stops at the compiler step (exit %d)' % rc)
    # the game's icon: this disc's boot file has none, so setup notes it in
    # the log and goes on without it (the compiler step comes next)
    check('icon: not used (the save file name ILLBLEED.SAV is not in the boot file); the game gets the default icon'
          in log and log.find('icon: not used') < log.find('no-such-toolchain'),
          'icon fallback: no icon on the disc is logged, and setup goes on to the compiler')
    check(not os.path.exists(os.path.join(cache, 'work', 'icon')), 'icon fallback: no icon folder in the cache')
    check(os.path.isfile(os.path.join(cache, 'work', '.stillbleed-work')),
          'A-7 the work folder setup created is marked as setup\'s')
    # --update needs an install to update
    rc, text, log = run(setup, out, cache, gdi, '--update')
    check(rc != 0 and 'no earlier install' in text, 'U --update without build.json: refused (exit %d)' % rc)

    shutil.rmtree(work, ignore_errors=True)
    print('%s: %d failure(s)' % ('FAIL' if FAILS else 'PASS', len(FAILS)))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
