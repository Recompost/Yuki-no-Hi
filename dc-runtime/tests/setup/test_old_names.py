"""An install with a product's earlier names (tools/setup/product.h
PRODUCT_OLD_*, from the game's package.json "old") upgraded by the release
with its new names, without the window and with a stand-in setup
(test_setup_fakesetup: no disc, no compiler):

  upgrade  the old install, in a folder with the old name, listed under the
           old Installed apps key and with both old shortcuts: upgraded in
           place, the folder renamed, one entry (the new), the new shortcuts
           where the old ones were; saves, settings, reports and game data
           byte for byte as they were; the old exes and list gone; the old
           build cache under the new name
  taken    the new folder name is in use: the install keeps its folder
  fail     the new version does not build: the old install as it was, still
           listed and started by its own shortcut
  kept     an old install elsewhere, not listed, in a folder with another
           name: upgraded there, no entry made
  remove   the upgraded install's uninstall leaves nothing of either name

Everything is under --work, the registry entries are test keys.

  python -I test_old_names.py --stub <stub with test hooks> --fakesetup <exe>
         --package <config/<game>/package.json> --work <dir>
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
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


def reg_values(key):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k:
            return {winreg.EnumValue(k, i)[0]: winreg.EnumValue(k, i)[1] for i in range(winreg.QueryInfoKey(k)[1])}
    except OSError:
        return None


def reg_delete(key):
    try:
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, key)
    except OSError:
        pass


def make_lnk(path, target):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    ps = ("$s=(New-Object -ComObject WScript.Shell).CreateShortcut($env:T_LNK);$s.TargetPath=$env:T_TGT;$s.Save()")
    subprocess.run(['powershell', '-NoProfile', '-Command', ps], env=dict(os.environ, T_LNK=path, T_TGT=target), check=True)


def lnk_target(path):
    ps = "(New-Object -ComObject WScript.Shell).CreateShortcut($env:T_LNK).TargetPath"
    return subprocess.run(['powershell', '-NoProfile', '-Command', ps], env=dict(os.environ, T_LNK=path),
                          capture_output=True, text=True, check=True).stdout.strip()


# the player's files in game\ (none may change)
PLAYER = {'saves\\vmu_a1.bin': b'\x01card' * 999, 'saves\\quicksave.ilbstate': b'state', 'saves\\log.txt': b'log',
          'bugreports\\old-report\\report.txt': b'a report', 'illbleed.ini': b'preset = custom\r\nvolume = 40\r\n',
          'data\\disc1.bin': b'\x02disc' * 5000}


def main():
    ap = argparse.ArgumentParser()
    for n in ('stub', 'fakesetup', 'package', 'work'):
        ap.add_argument('--' + n, required=True)
    a = ap.parse_args()
    with open(a.package, encoding='utf-8') as f:
        P = json.load(f)
    O = P['old']
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    base = 'Software\\dc-runtime-test\\oldnames-%d' % os.getpid()
    nkey, okey = base + '-new', base + '-old'
    la = os.path.join(work, 'la')
    sc = os.path.join(work, 'sc')
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(('STILLBLEED_', 'RECOMPLAUNCHER_', 'ILLBLEED_'))}
    env.update(LOCALAPPDATA=la, STILLBLEED_TEST_UNINSTALL_KEY=nkey, STILLBLEED_TEST_OLD_UNINSTALL_KEY=okey,
               STILLBLEED_TEST_SHORTCUTS=sc, STILLBLEED_FAKESETUP_GAME_EXE=P['game_exe'],
               STILLBLEED_FAKESETUP_VERSION='1.0.0', STILLBLEED_FAKESETUP_EXE='new game',
               STILLBLEED_FAKESETUP_SHA=hashlib.sha256(b'new game').hexdigest())

    new = os.path.join(work, 'download', P['dir'])
    shutil.copy2(a.stub, write(os.path.join(new, 'x'), '') or os.path.join(new, P['stub_exe']))
    os.remove(os.path.join(new, 'x'))
    os.makedirs(os.path.join(new, 'setup'))
    shutil.copy2(a.fakesetup, os.path.join(new, 'setup', P['setup_exe']))
    write(os.path.join(new, 'setup', 'expected.json'), json.dumps({'version': '1.0.0'}))
    write(os.path.join(new, 'README.md'), 'new readme')
    write(os.path.join(new, 'setup', 'package-files.txt'), P['stub_exe'] + '\nsetup\nREADME.md\n')

    def old_install(root, entry=True):
        shutil.rmtree(root, ignore_errors=True)
        shutil.rmtree(sc, ignore_errors=True)
        reg_delete(nkey)
        reg_delete(okey)
        write(os.path.join(root, O['stub_exe']), 'old stub')
        write(os.path.join(root, 'setup', O['setup_exe']), 'old setup')
        write(os.path.join(root, 'setup', 'expected.json'), json.dumps({'version': '0.6.5'}))
        write(os.path.join(root, 'README.md'), 'old readme')
        write(os.path.join(root, O['install_manifest']), O['stub_exe'] + '\nsetup\nREADME.md\n')
        write(os.path.join(root, 'game', O['game_exe']), 'old game')
        write(os.path.join(root, 'game', 'build.json'),
              json.dumps({'version': '0.6.5', 'exe_sha256': hashlib.sha256(b'old game').hexdigest()}))
        for k, v in PLAYER.items():
            write(os.path.join(root, 'game', k), v)
        if entry:
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, okey) as k:
                for n, v in (('DisplayName', O['name']), ('DisplayVersion', '0.6.5'), ('InstallLocation', root)):
                    winreg.SetValueEx(k, n, 0, winreg.REG_SZ, v)
            for d in ('Programs', 'Desktop'):
                make_lnk(os.path.join(sc, d, O['name'] + '.lnk'), os.path.join(root, O['stub_exe']))

    def player_ok(root):
        bad = [k for k, v in PLAYER.items()
               if not os.path.isfile(os.path.join(root, 'game', k)) or read(os.path.join(root, 'game', k)) != v]
        return not bad, bad

    def links():
        return sorted(os.path.join(d, f) for d in ('Programs', 'Desktop') if os.path.isdir(os.path.join(sc, d))
                      for f in os.listdir(os.path.join(sc, d)))

    def run(root, *more, **kv):
        r = subprocess.run([os.path.join(new, P['stub_exe']), '--headless', '--no-launch', '--install-dir', root, *more],
                           env=dict(env, **kv), capture_output=True, text=True, timeout=180)
        return r.returncode, r.stdout + r.stderr

    def old_gone(root):
        return [f for f in (O['stub_exe'], O['install_manifest'], 'setup\\' + O['setup_exe'], 'game\\' + O['game_exe'])
                if os.path.exists(os.path.join(root, f))]

    progs = os.path.join(la, 'Programs')
    oroot, nroot = os.path.join(progs, O['dir']), os.path.join(progs, P['dir'])
    try:
        # upgrade
        old_install(oroot)
        write(os.path.join(la, O['dir'], 'toolchain', 'cc.txt'), 'compiler')
        rc, out = run(oroot, '--shortcuts', 'none')
        check(rc == 0 and 'an update of the install there' in out, 'upgrade: exit %d' % rc)
        if rc:
            print(out)
        check(os.path.isdir(nroot) and not os.path.exists(oroot), 'upgrade: the folder has the new name')
        check(player_ok(nroot)[0], 'upgrade: saves, settings, reports and game data unchanged %s' % player_ok(nroot)[1])
        check(old_gone(nroot) == [], 'upgrade: nothing of the old program left %s' % old_gone(nroot))
        check(read(os.path.join(nroot, 'game', P['game_exe'])) == b'new game' and
              read(os.path.join(nroot, 'README.md')) == b'new readme', 'upgrade: the new version is there')
        v = reg_values(nkey) or {}
        check(reg_values(okey) is None and v.get('DisplayName') == P['name'] and v.get('InstallLocation') == nroot and
              v.get('DisplayVersion') == '1.0.0' and P['stub_exe'] in v.get('UninstallString', ''),
              'upgrade: one Installed apps entry, the new (%s)' % v.get('InstallLocation'))
        want = ['Desktop\\' + P['name'] + '.lnk', 'Programs\\' + P['name'] + '.lnk']
        check(links() == want, 'upgrade: the new shortcuts in place of the old %s' % links())
        check(all(lnk_target(os.path.join(sc, k)).lower() == os.path.join(nroot, P['stub_exe']).lower() for k in links()),
              'upgrade: they start the new exe')
        check(os.path.isfile(os.path.join(la, P['dir'], 'toolchain', 'cc.txt')) and not os.path.exists(os.path.join(la, O['dir'])),
              'upgrade: the build cache kept under the new name')
        r = subprocess.run([os.path.join(nroot, P['stub_exe']), '--check'], env=env, capture_output=True, timeout=60)
        check(r.returncode == 0, 'upgrade: --check says ready (%d)' % r.returncode)
        # again: the new install is updated like any other
        rc, out = run(nroot, '--shortcuts', 'none')
        check(rc == 0 and player_ok(nroot)[0] and links() == want, 'upgrade: the same release again (exit %d)' % rc)

        # remove
        r = subprocess.run([os.path.join(new, P['stub_exe']), '--uninstall', '--headless', '--delete-saves', '--keep-cache',
                            '--root', nroot], env=env, capture_output=True, text=True, timeout=120)
        check(r.returncode == 0 and not os.path.exists(nroot) and reg_values(nkey) is None and links() == [],
              'remove: nothing of either name left (exit %d)' % r.returncode)

        # taken
        old_install(oroot)
        write(os.path.join(nroot, 'mine.txt'), 'x')
        rc, out = run(oroot, '--shortcuts', 'none')
        check(rc == 0 and os.path.isfile(os.path.join(oroot, P['stub_exe'])) and read(os.path.join(nroot, 'mine.txt')) == b'x' and
              old_gone(oroot) == [] and player_ok(oroot)[0] and (reg_values(nkey) or {}).get('InstallLocation') == oroot and
              reg_values(okey) is None, 'taken: upgraded in its own folder (exit %d)' % rc)
        shutil.rmtree(nroot)

        # fail
        old_install(oroot)
        rc, out = run(oroot, '--shortcuts', 'none', STILLBLEED_FAKESETUP_MODE='fail')
        check(rc != 0 and read(os.path.join(oroot, O['stub_exe'])) == b'old stub' and
              read(os.path.join(oroot, 'game', O['game_exe'])) == b'old game' and
              read(os.path.join(oroot, 'setup', O['setup_exe'])) == b'old setup' and
              not os.path.exists(os.path.join(oroot, P['stub_exe'])) and
              not os.path.exists(os.path.join(oroot, 'game', P['game_exe'])) and player_ok(oroot)[0] and
              reg_values(nkey) is None and (reg_values(okey) or {}).get('InstallLocation') == oroot and len(links()) == 2,
              'fail: the old install as it was (exit %d)' % rc)
        # a build that is put in place but does not check out: rolled back too
        old_install(oroot)
        rc, out = run(oroot, '--shortcuts', 'none', STILLBLEED_FAKESETUP_MODE='sha')
        check(rc != 0 and os.path.isfile(os.path.join(oroot, O['stub_exe'])) and
              json.loads(read(os.path.join(oroot, 'game', 'build.json')))['version'] == '0.6.5' and
              not os.path.exists(os.path.join(oroot, P['stub_exe'])) and
              not os.path.exists(os.path.join(oroot, 'game', P['game_exe'])) and player_ok(oroot)[0],
              'fail: rolled back after the swap (exit %d)' % rc)

        # kept
        other = os.path.join(work, 'Spiele \u00dc', 'my game')
        old_install(other, entry=False)
        rc, out = run(other, '--no-register', '--shortcuts', 'none')
        check(rc == 0 and old_gone(other) == [] and player_ok(other)[0] and reg_values(nkey) is None and
              os.path.isfile(os.path.join(other, P['install_manifest'])), 'kept: upgraded, not listed (exit %d)' % rc)
    finally:
        reg_delete(nkey)
        reg_delete(okey)
    print('test_old_names: %s' % ('%d FAILED' % len(FAILS) if FAILS else 'all passed'))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
