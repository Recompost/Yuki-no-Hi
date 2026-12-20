"""STILLBLEED.exe's install flows without the window (tools/setup/stub.c,
install.c), on made-up release folders with a stand-in setup
(test_setup_fakesetup: no disc, no compiler):

  inplace   --headless --disc ... (no --install-dir): installs in the
            folder the exe is in, as before; no Installed apps entry, no
            shortcuts, no .stillbleed-install (also with --portable)
  portable  --portable --install-dir <another folder>: copied and built
            there with a .stillbleed-install, but no Installed apps entry
            and no shortcuts (even with --shortcuts start,desktop); saves
            written there; an explicit --uninstall --root of it works
  install  --install-dir <new folder, not ASCII>: the package copied there
            (not its game\\), built there, ready; the Installed apps entry
            (a test key under HKCU) and the Start menu shortcut (a test
            folder) made; no desktop shortcut
  linger    setup leaving a process that holds its output pipe: the stub
            ends with setup, not with that process
  refused   Program Files, a folder with other files, a folder inside the
            downloaded one: exit 2, nothing written
  update    a newer release's --install-dir <that install>: installed the
            updater's way (update\\staging, --apply-update): the new files,
            DisplayVersion updated, saves and settings untouched
  keep      --uninstall --headless from the install (a copy in %TEMP%
            takes over): game files, shortcut and entry gone, saves and
            settings kept, the build cache kept with --keep-cache
  delete    --uninstall --delete-saves: the folder gone, the build cache's
            own files removed
  foreign   --uninstall of a folder that is not STILLBLEED's: exit 2
Review 8: the player's own files beside the release (an install in place,
portable or with an entry; a copy from a download folder; an update) are
never copied, moved, listed or removed; a failed uninstall keeps what runs
it again; a STILLBLEED.exe alone or a RecompLauncher install is refused by
--uninstall (and the latter as an install folder, and with
RECOMPLAUNCHER_DATA set); a copy that stopped early can be installed over.

Everything is under --work; LOCALAPPDATA is pointed there too, so the
default build cache is never the real one.  The test key is deleted at the
end.

  python -I test_install_flow.py --stub <STILLBLEED.exe> --fakesetup <test_setup_fakesetup.exe> --work <dir>
"""
import argparse
import ctypes
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import winreg

FAILS = []


def check(cond, what):
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond:
        FAILS.append(what)


def write(p, data):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(data if isinstance(data, bytes) else data.encode())


def read(p):
    with open(p, 'rb') as f:
        return f.read()


def make_package(root, stub, fakesetup, version, extra=None, foreign=None):
    """a release as make_release.py lays it out (setup\\package-files.txt
    lists its top-level names); foreign: the player's own files put beside
    it afterwards (not in the list)"""
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(os.path.join(root, 'setup'))
    shutil.copy2(stub, os.path.join(root, 'STILLBLEED.exe'))
    shutil.copy2(fakesetup, os.path.join(root, 'setup', 'stillbleed-setup.exe'))
    write(os.path.join(root, 'setup', 'expected.json'), json.dumps({'version': version}))
    write(os.path.join(root, 'README.md'), 'readme ' + version)
    write(os.path.join(root, 'DISCLAIMER.md'), '# Disclaimer\n\nmade up\n')
    for k, v in (extra or {}).items():
        write(os.path.join(root, k), v)
    write(os.path.join(root, 'setup', 'package-files.txt'),
          '# the release\n' + ''.join(n + '\n' for n in sorted(os.listdir(root))))
    for k, v in (foreign or {}).items():
        write(os.path.join(root, k), v)


# the player's own files, kept beside STILLBLEED.exe (review 8 F-1)
FOREIGN = {'My disc image\\Illbleed (USA) (Track 3).bin': 'disc', 'notes.txt': 'mine',
           'Other game\\save.dat': 'another game\'s save'}


def foreign_left(root):
    return all(os.path.isfile(os.path.join(root, k)) for k in FOREIGN)


def foreign_none(root):
    return not any(os.path.exists(os.path.join(root, k.split('\\')[0])) for k in FOREIGN)


def reg_values(key):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k:
            out = {}
            i = 0
            while True:
                try:
                    n, v, _ = winreg.EnumValue(k, i)
                except OSError:
                    break
                out[n] = v
                i += 1
            return out
    except OSError:
        return None


def reg_delete_tree(key):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key, 0, winreg.KEY_ALL_ACCESS) as k:
            while True:
                try:
                    sub = winreg.EnumKey(k, 0)
                except OSError:
                    break
                reg_delete_tree(key + '\\' + sub)
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, key)
    except OSError:
        pass


def wait_pid(pid, timeout=120):
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x00100000, False, pid)   # SYNCHRONIZE
    if not h:
        return True
    r = k.WaitForSingleObject(h, int(timeout * 1000))
    k.CloseHandle(h)
    return r == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stub', required=True)
    ap.add_argument('--fakesetup', required=True)
    ap.add_argument('--work', required=True)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    test_root = 'Software\\STILLBLEED-test-%d' % os.getpid()
    key = test_root + '\\Uninstall\\STILLBLEED'
    links = os.path.join(work, 'links')
    lad = os.path.join(work, 'localappdata')
    os.makedirs(lad)
    cache = os.path.join(lad, 'STILLBLEED')
    game_v1, game_v2 = b'game 1.0.0', b'game 1.0.1'

    def env(version, game):
        e = {k: v for k, v in os.environ.items() if not k.startswith(('ILLBLEED_', 'STILLBLEED_', 'RECOMPLAUNCHER'))}
        e.update({'STILLBLEED_FAKESETUP_VERSION': version, 'STILLBLEED_FAKESETUP_EXE': game.decode(),
                  'STILLBLEED_FAKESETUP_SHA': hashlib.sha256(game).hexdigest(),
                  'STILLBLEED_TEST_UNINSTALL_KEY': key, 'STILLBLEED_TEST_SHORTCUTS': links, 'LOCALAPPDATA': lad,
                  'STILLBLEED_TOOLCHAIN': os.path.join(work, 'no-toolchain.zip')})
        return e

    def run(exe, args, version='1.0.0', game=game_v1, timeout=180, extra_env=None):
        e = env(version, game)
        e.update(extra_env or {})
        p = subprocess.run([exe] + args, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           encoding='utf-8', errors='replace', timeout=timeout, env=e)
        out = p.stdout + p.stderr
        for ln in out.splitlines()[-5:]:
            print('      | ' + ln)
        return p.returncode, out

    try:
        pkg = os.path.join(work, 'Downloads', 'STILLBLEED')
        make_package(pkg, a.stub, a.fakesetup, '1.0.0')
        exe = os.path.join(pkg, 'STILLBLEED.exe')

        # inplace
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch'])
        check(rc == 0 and read(os.path.join(pkg, 'game', 'illbleed.exe')) == game_v1,
              'inplace: built in the downloaded folder (exit %d)' % rc)
        check(reg_values(key) is None and not os.path.exists(links) and
              not os.path.exists(os.path.join(pkg, '.stillbleed-install')),
              'inplace: no Installed apps entry, no shortcuts, no manifest')
        # inplace --portable: the same (no --install-dir: in place as before)
        rc, out = run(exe, ['--headless', '--portable', '--disc', 'D:\\made-up.gdi', '--no-launch'])
        check(rc == 0 and reg_values(key) is None and not os.path.exists(links) and
              not os.path.exists(os.path.join(pkg, '.stillbleed-install')),
              'inplace --portable: built in place, no entry, no shortcuts, no manifest (exit %d)' % rc)
        # code review D2-2 N11: the setup window's disc box may hold several
        # images, each in double quotes (a game on several discs: the player's
        # choice for any disc); the stub passes each as its own --disc, and a
        # single path as it is
        argl = os.path.join(work, 'fakesetup-args.txt')
        rc, out = run(exe, ['--headless', '--disc', '"D:\\Set\\Disc 1\\d1.gdi" "E:\\Other place\\d3.chd"', '--no-launch'],
                      extra_env={'STILLBLEED_FAKESETUP_ARGS': argl})
        args = read(argl).decode('utf-8').splitlines() if os.path.exists(argl) else []
        discs = [args[i + 1] for i, x in enumerate(args) if x == '--disc' and i + 1 < len(args)]
        check(rc == 0 and discs == ['D:\\Set\\Disc 1\\d1.gdi', 'E:\\Other place\\d3.chd'] and '--repair' not in args,
              'N11 the disc box with two quoted images: two --disc, no --repair (exit %d, %s)' % (rc, discs))
        os.remove(argl)
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch'],
                      extra_env={'STILLBLEED_FAKESETUP_ARGS': argl})
        args = read(argl).decode('utf-8').splitlines() if os.path.exists(argl) else []
        check(rc == 0 and [args[i + 1] for i, x in enumerate(args) if x == '--disc'] == ['D:\\made-up.gdi'],
              'N11 one path: passed as it is (exit %d)' % rc)
        os.remove(argl)
        write(os.path.join(pkg, 'game', 'illbleed.ini'), 'from the downloaded folder\n')

        # infoder: an install in place (portable, then with an entry) of an
        # unzipped folder that also holds the player's own files: the
        # manifest lists only the release, the uninstall leaves the rest
        # (review 8 F-1)
        unz = os.path.join(work, 'Unzipped', 'STILLBLEED')
        for portable in (True, False):
            what = 'infolder %s' % ('portable' if portable else 'with an entry')
            make_package(unz, a.stub, a.fakesetup, '1.0.0', foreign=FOREIGN)
            rc, out = run(os.path.join(unz, 'STILLBLEED.exe'),
                          ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', unz] +
                          (['--portable'] if portable else []))
            check(rc == 0 and 'in place' in out, '%s: installed in place (exit %d)' % (what, rc))
            mf = read(os.path.join(unz, '.stillbleed-install')).decode()
            check('STILLBLEED.exe' in mf and 'README.md' in mf and
                  not any(n in mf for n in ('My disc image', 'notes.txt', 'Other game')),
                  '%s: the manifest lists the release only' % what)
            check((reg_values(key) is None) == portable, '%s: Installed apps entry %s' % (what, 'none' if portable else 'made'))
            rc, out = run(exe, ['--uninstall', '--headless', '--keep-cache', '--root', unz])
            check(rc == 0 and not os.path.exists(os.path.join(unz, 'STILLBLEED.exe')) and
                  not os.path.exists(os.path.join(unz, 'setup')) and not os.path.exists(os.path.join(unz, 'README.md'))
                  and not os.path.exists(os.path.join(unz, 'game', 'illbleed.exe')),
                  '%s: uninstalled (exit %d)' % (what, rc))
            check(foreign_left(unz) and 'left 3' in out, '%s: the player\'s files left in place' % what)
            check(reg_values(key) is None and not os.path.exists(os.path.join(links, 'Programs', 'STILLBLEED.lnk')),
                  '%s: no entry or shortcut left' % what)
        shutil.rmtree(os.path.join(work, 'Unzipped'))

        # portable: --portable --install-dir <another folder> (--shortcuts is overridden)
        pdest = os.path.join(work, 'USB', 'STILLBLEED')
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', pdest,
                            '--portable', '--shortcuts', 'start,desktop'])
        check(rc == 0 and 'a new install, portable' in out, 'portable: exit %d' % rc)
        check(os.path.isfile(os.path.join(pdest, 'STILLBLEED.exe')) and
              read(os.path.join(pdest, 'game', 'illbleed.exe')) == game_v1 and
              not os.path.exists(os.path.join(pdest, 'game', 'illbleed.ini')),
              'portable: the package copied and built there')
        p = subprocess.run([os.path.join(pdest, 'STILLBLEED.exe'), '--check'], capture_output=True, text=True)
        check(p.returncode == 0, 'portable: STILLBLEED.exe --check says ready')
        check(reg_values(key) is None, 'portable: no Installed apps entry')
        check(not os.path.exists(os.path.join(links, 'Programs', 'STILLBLEED.lnk')) and
              not os.path.exists(os.path.join(links, 'Desktop', 'STILLBLEED.lnk')), 'portable: no shortcuts')
        mf = os.path.join(pdest, '.stillbleed-install')
        check(os.path.isfile(mf) and 'STILLBLEED.exe' in read(mf).decode(), 'portable: the manifest lists the package')
        psave = os.path.join(pdest, 'game', 'saves', 'vmu_a1.bin')
        write(psave, b'\x03' * 1024)
        write(os.path.join(pdest, 'game', 'illbleed.ini'), 'preset = enhanced\r\n')
        check(read(psave) == b'\x03' * 1024, 'portable: game\\saves in the folder is writable')
        # an explicit --uninstall of it (no entry to find): the game removed, saves kept
        rc, out = run(exe, ['--uninstall', '--headless', '--keep-cache', '--root', pdest])
        check(rc == 0 and 'Installed apps entry none' in out and not os.path.exists(os.path.join(pdest, 'STILLBLEED.exe'))
              and read(psave) == b'\x03' * 1024 and os.path.isfile(os.path.join(pdest, 'game', 'illbleed.ini')),
              'portable: --uninstall --root works without an entry, saves kept (exit %d)' % rc)
        check(reg_values(key) is None and not os.path.exists(os.path.join(links, 'Programs', 'STILLBLEED.lnk')),
              'portable: still no entry or shortcuts after the uninstall')

        # linger: setup leaves a process running that holds its output pipe
        # (as one the build or the game left would): the stub finishes when
        # setup has ended, not when that process lets go of the pipe
        ldest = os.path.join(work, 'Linger', 'STILLBLEED')
        t0 = time.time()
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', ldest,
                            '--portable'],
                      extra_env={'STILLBLEED_FAKESETUP_MODE': 'linger', 'STILLBLEED_FAKESETUP_LINGER_S': '40'})
        took = time.time() - t0
        lpid = [int(ln.split()[-1]) for ln in out.splitlines() if ln.startswith('linger pid ')]
        check(rc == 0 and 'ready' in out and lpid and took < 20,
              'linger: the stub ends with setup, not with the process left holding its pipe (exit %d, %.1f s)'
              % (rc, took))
        for pid in lpid:
            wait_pid(pid)   # (the stub's job ends it with the stub)
        shutil.rmtree(os.path.join(work, 'Linger'))

        # install (the downloaded folder also holds the player's own files)
        for k, v in FOREIGN.items():
            write(os.path.join(pkg, k), v)
        dest = os.path.join(work, 'Programs', 'Spieler-\u00dcn\u00efc\u00f8d\u00e9-\u0442\u0435\u0441\u0442', 'STILLBLEED')
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', dest])
        check(rc == 0 and 'a new install' in out, 'install: exit %d' % rc)
        check(foreign_none(dest) and foreign_left(pkg), 'install: the player\'s files beside the download not copied')
        check(os.path.isfile(os.path.join(dest, 'STILLBLEED.exe')) and
              os.path.isfile(os.path.join(dest, 'setup', 'stillbleed-setup.exe')) and
              read(os.path.join(dest, 'README.md')) == b'readme 1.0.0', 'install: the package copied')
        check(read(os.path.join(dest, 'game', 'illbleed.exe')) == game_v1 and
              not os.path.exists(os.path.join(dest, 'game', 'illbleed.ini')),
              'install: built there; the downloaded folder\'s game\\ not copied')
        p = subprocess.run([os.path.join(dest, 'STILLBLEED.exe'), '--check'], capture_output=True, text=True)
        check(p.returncode == 0, 'install: STILLBLEED.exe --check says ready')
        v = reg_values(key) or {}
        check(v.get('DisplayName') == 'STILLBLEED' and v.get('DisplayVersion') == '1.0.0' and
              v.get('Publisher') == 'Recompost' and os.path.normcase(v.get('InstallLocation', '')) == os.path.normcase(dest)
              and v.get('UninstallString') == '"%s\\STILLBLEED.exe" --uninstall' % dest and v.get('NoModify') == 1 and
              v.get('NoRepair') == 1 and v.get('EstimatedSize', 0) > 0 and
              v.get('URLInfoAbout') == 'https://github.com/Recompost/STILLBLEED',
              'install: the Installed apps entry (%s)' % sorted(v))
        check(os.path.isfile(os.path.join(links, 'Programs', 'STILLBLEED.lnk')) and
              not os.path.exists(os.path.join(links, 'Desktop', 'STILLBLEED.lnk')),
              'install: a Start menu shortcut, no desktop shortcut')
        mf = read(os.path.join(dest, '.stillbleed-install')).decode()
        check('STILLBLEED.exe' in mf and 'setup' in mf and '\ngame\n' not in mf and 'notes.txt' not in mf and
              'My disc image' not in mf, 'install: the manifest lists the package (only)')

        # refused
        before = sorted(os.listdir(work))
        foreign = os.path.join(work, 'Photos')
        write(os.path.join(foreign, 'a.jpg'), 'x')
        pf = os.environ.get('ProgramFiles', 'C:\\Program Files')
        for d, what in ((os.path.join(pf, 'STILLBLEED-test-never'), 'Program Files'), (foreign, 'other files'),
                        (os.path.join(pkg, 'sub'), 'inside the download'), (lad, 'LOCALAPPDATA itself'),
                        (cache, 'the build cache')):
            rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', d])
            check(rc == 2 and not os.path.exists(os.path.join(d, 'STILLBLEED.exe')), 'refused: %s (exit %d)' % (what, rc))
        check(not os.path.exists(os.path.join(pf, 'STILLBLEED-test-never')), 'refused: nothing in Program Files')

        # update
        write(os.path.join(dest, 'game', 'illbleed.ini'), 'preset = enhanced\r\n')
        write(os.path.join(dest, 'game', 'saves', 'vmu_a1.bin'), b'\x01' * 1024)
        write(os.path.join(dest, 'game', 'bugreports', 'r1', 'report.txt'), 'a report')
        keep = {k: read(os.path.join(dest, 'game', k)) for k in ('illbleed.ini', 'saves\\vmu_a1.bin',
                                                                  'bugreports\\r1\\report.txt')}
        mine = os.path.join(dest, 'My notes.txt')   # the player's file in the install folder
        write(mine, 'mine')
        pkg2 = os.path.join(work, 'Downloads2', 'STILLBLEED')
        make_package(pkg2, a.stub, a.fakesetup, '1.0.1', {'NEW.txt': 'only in 1.0.1'}, foreign=FOREIGN)
        rc, out = run(os.path.join(pkg2, 'STILLBLEED.exe'), ['--headless', '--no-launch', '--install-dir', dest],
                      version='1.0.1', game=game_v2)
        check(rc == 0 and 'an update of the install there' in out, 'update: exit %d' % rc)
        check(foreign_none(dest) and os.path.isfile(mine) and
              not os.path.exists(os.path.join(dest, 'update', 'backup', 'root', 'My notes.txt')) and
              'My notes.txt' not in read(os.path.join(dest, '.stillbleed-install')).decode(),
              'update: the player\'s files neither copied in nor moved, nor listed')
        check(json.loads(read(os.path.join(dest, 'setup', 'expected.json')))['version'] == '1.0.1' and
              read(os.path.join(dest, 'README.md')) == b'readme 1.0.1' and os.path.isfile(os.path.join(dest, 'NEW.txt'))
              and read(os.path.join(dest, 'game', 'illbleed.exe')) == game_v2, 'update: the new release installed')
        check(all(read(os.path.join(dest, 'game', k)) == b for k, b in keep.items()),
              'update: illbleed.ini, saves and bug reports untouched')
        check((reg_values(key) or {}).get('DisplayVersion') == '1.0.1', 'update: DisplayVersion 1.0.1')
        check('NEW.txt' in read(os.path.join(dest, '.stillbleed-install')).decode(), 'update: the manifest has NEW.txt')
        check(read(os.path.join(dest, 'update', 'result.txt')).decode().startswith('ok 1.0.1'),
              'update: result.txt says ok (as the in-game updater\'s)')

        # keep: uninstall from the install itself
        objdir = os.path.join(cache, 'obj')
        obj = os.path.join(objdir, 'a' * 64 + '.o')
        write(obj, b'\0' * 4096)
        rc, out = run(os.path.join(dest, 'STILLBLEED.exe'), ['--uninstall', '--headless', '--keep-cache'])
        pid = int(out.split('continues in pid')[1].split()[0]) if 'continues in pid' in out else 0
        check(rc == 0 and pid > 0, 'keep: a copy in %%TEMP%% takes over (pid %d)' % pid)
        check(wait_pid(pid), 'keep: the uninstall finished')
        check(all(read(os.path.join(dest, 'game', k)) == b for k, b in keep.items()),
              'keep: illbleed.ini, saves and bug reports kept')
        check(not os.path.exists(os.path.join(dest, 'STILLBLEED.exe')) and
              not os.path.exists(os.path.join(dest, 'setup')) and
              not os.path.exists(os.path.join(dest, 'game', 'illbleed.exe')) and
              not os.path.exists(os.path.join(dest, 'NEW.txt')) and not os.path.exists(os.path.join(dest, 'update')),
              'keep: the game, setup, release files and update folder removed')
        check(os.path.isfile(mine), 'keep: the player\'s file in the install folder left')
        check(reg_values(key) is None, 'keep: the Installed apps entry removed')
        check(not os.path.exists(os.path.join(links, 'Programs', 'STILLBLEED.lnk')), 'keep: the shortcut removed')
        check(os.path.isfile(obj), 'keep: --keep-cache kept the build cache')
        tmp = os.path.join(os.environ['TEMP'], 'STILLBLEED-uninstall-%d' % pid)
        for _ in range(40):   # the self-removal waits ~2 s after the copy exits
            if not os.path.exists(tmp):
                break
            time.sleep(0.5)
        check(not os.path.exists(tmp), 'keep: the copy in %%TEMP%% removed itself (%s)' % tmp)

        # delete: install again elsewhere, uninstall with --delete-saves
        dest2 = os.path.join(work, 'Games', 'STILLBLEED')
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', dest2,
                            '--shortcuts', 'start,desktop'])
        check(rc == 0 and os.path.isfile(os.path.join(links, 'Desktop', 'STILLBLEED.lnk')),
              'delete: installed with both shortcuts (exit %d)' % rc)
        write(os.path.join(dest2, 'game', 'saves', 'vmu_a1.bin'), b'\x02' * 1024)
        # launcher: with RECOMPLAUNCHER_DATA set the uninstall is the launcher's (review 8 F-6)
        rc, out = run(exe, ['--uninstall', '--headless', '--delete-saves', '--root', dest2],
                      extra_env={'RECOMPLAUNCHER_DATA': os.path.join(work, 'launcher-data')})
        check(rc == 2 and os.path.isfile(os.path.join(dest2, 'STILLBLEED.exe')) and reg_values(key) is not None,
              'launcher: --uninstall refused with RECOMPLAUNCHER_DATA set (exit %d)' % rc)
        # failed: a file that cannot be removed keeps STILLBLEED.exe, the entry
        # and the shortcuts, so the uninstall can run again (review 8 F-2)
        with open(os.path.join(dest2, 'game', 'build.json'), 'rb'):   # open without delete sharing
            rc, out = run(exe, ['--uninstall', '--headless', '--delete-saves', '--keep-cache', '--root', dest2])
        check(rc == 1 and 'failed 1' in out, 'failed: the uninstall reports the file it could not remove (exit %d)' % rc)
        check(os.path.isfile(os.path.join(dest2, 'STILLBLEED.exe')) and
              os.path.isfile(os.path.join(dest2, '.stillbleed-install')) and
              os.path.isdir(os.path.join(dest2, 'setup')) and reg_values(key) is not None and
              os.path.isfile(os.path.join(links, 'Desktop', 'STILLBLEED.lnk')),
              'failed: STILLBLEED.exe, setup\\, the manifest, the entry and the shortcuts kept')
        rc, out = run(exe, ['--uninstall', '--headless', '--delete-saves', '--root', dest2])
        check(rc == 0 and not os.path.exists(dest2), 'delete: the whole folder removed (exit %d)' % rc)
        check(reg_values(key) is None and not os.path.exists(os.path.join(links, 'Desktop', 'STILLBLEED.lnk')),
              'delete: the entry and both shortcuts removed')
        check(not os.path.exists(obj), 'delete: the build cache\'s own files removed')

        # foreign
        rc, out = run(exe, ['--uninstall', '--headless', '--root', foreign])
        check(rc == 2 and os.path.isfile(os.path.join(foreign, 'a.jpg')), 'foreign: refused, nothing removed (exit %d)' % rc)
        # a STILLBLEED.exe alone does not make a folder STILLBLEED's (review 8 F-5)
        lone = os.path.join(work, 'Tools')
        os.makedirs(lone)
        shutil.copy2(a.stub, os.path.join(lone, 'STILLBLEED.exe'))
        for k in ('LICENSE', 'game\\notes.txt', 'cache\\x.bin', 'game\\build.json'):
            write(os.path.join(lone, k), '{"version": "mine"}' if k.endswith('.json') else 'not STILLBLEED\'s')
        rc, out = run(exe, ['--uninstall', '--headless', '--root', lone])
        check(rc == 2 and all(os.path.isfile(os.path.join(lone, k)) for k in
                              ('STILLBLEED.exe', 'LICENSE', 'game\\notes.txt', 'cache\\x.bin')),
              'lone exe: --uninstall refused, nothing removed (exit %d)' % rc)
        # a RecompLauncher install as the install folder (review 8 F-6)
        lfold = os.path.join(work, 'RecompLauncher', 'STILLBLEED')
        make_package(lfold, a.stub, a.fakesetup, '1.0.0')
        write(os.path.join(lfold, 'game', 'build.json'),
              json.dumps({'version': '1.0.0', 'launcher': True, 'exe_sha256': hashlib.sha256(game_v1).hexdigest()}))
        write(os.path.join(lfold, 'game', 'illbleed.exe'), game_v1)
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', lfold])
        check(rc == 2 and 'RecompLauncher' in out and reg_values(key) is None,
              'launcher folder: refused as the install folder (exit %d)' % rc)
        rc, out = run(exe, ['--uninstall', '--headless', '--root', lfold])
        check(rc == 2 and os.path.isfile(os.path.join(lfold, 'STILLBLEED.exe')),
              'launcher folder: --uninstall refused (exit %d)' % rc)
        # retry: a copy that stopped early (the manifest and part of setup\)
        # is STILLBLEED's: installing there again works (review 8 F-3)
        part = os.path.join(work, 'Partial', 'STILLBLEED')
        write(os.path.join(part, '.stillbleed-install'), '# STILLBLEED\nsetup\nSTILLBLEED.exe\n')
        write(os.path.join(part, 'setup', 'expected.json'), '{')
        rc, out = run(exe, ['--headless', '--disc', 'D:\\made-up.gdi', '--no-launch', '--install-dir', part,
                            '--portable'])
        check(rc == 0 and 'a new install' in out and os.path.isfile(os.path.join(part, 'STILLBLEED.exe')),
              'retry: a copy that stopped early is installed over (exit %d)' % rc)
    finally:
        reg_delete_tree(test_root)
    check(reg_values(test_root) is None, 'the test key is gone')
    shutil.rmtree(work, ignore_errors=True)
    print('%s: %d failure(s)' % ('FAIL' if FAILS else 'PASS', len(FAILS)))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
