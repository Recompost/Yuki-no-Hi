"""STILLBLEED.exe --apply-update (tools/setup/stub.c), the installing half
of the in-game updater, on a made-up install (no game data, no compiler):

  <work>\\<case>\\STILLBLEED.exe, setup\\ (version 1.0.0), README.md, game\\
  (illbleed.exe, build.json, illbleed.ini, saves\\, bugreports\\)
  <work>\\<case>\\update\\staging\\  the "new release" 1.0.1: the same stub,
  setup\\stillbleed-setup.exe = test_setup_fakesetup, README.md, NEW.txt

Cases:
  ok        the new setup rebuilds, the release files are swapped in, the
            install says ready, result.txt "ok 1.0.1"; illbleed.ini, saves
            and bug reports untouched; the old build kept in update\\backup
  fail      the new setup fails: every file as it was, result.txt "failed"
  not-ready the new setup installs a build the stub does not accept: the
            swap is undone and the old game put back
  elsewhere --apply-update from a folder that is not <install>\\update\\
            staging: refused, nothing touched

  python -I test_apply_update.py --stub <STILLBLEED.exe> --fakesetup <test_setup_fakesetup.exe> --work <dir>
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

FAILS = []


def check(cond, what):
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond:
        FAILS.append(what)


def sha_bytes(b):
    return hashlib.sha256(b).hexdigest()


def write(p, data):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(data if isinstance(data, bytes) else data.encode())


def read(p):
    with open(p, 'rb') as f:
        return f.read()


def make_install(root, stub, fakesetup):
    old_game = b'old game 1.0.0'
    write(os.path.join(root, 'README.md'), 'old readme')
    shutil.copy2(stub, os.path.join(root, 'STILLBLEED.exe'))
    write(os.path.join(root, 'setup', 'stillbleed-setup.exe'), b'old setup')
    write(os.path.join(root, 'setup', 'expected.json'), json.dumps({'version': '1.0.0'}))
    g = os.path.join(root, 'game')
    write(os.path.join(g, 'illbleed.exe'), old_game)
    write(os.path.join(g, 'build.json'), json.dumps({'format': 1, 'version': '1.0.0',
                                                     'exe_sha256': sha_bytes(old_game)}))
    write(os.path.join(g, 'illbleed.ini'), 'preset = enhanced\r\nupdate_check = 1\r\n')
    write(os.path.join(g, 'saves', 'vmu_a1.bin'), b'\x01' * 1024)
    write(os.path.join(g, 'saves', 'quick.state'), b'\x02' * 512)
    write(os.path.join(g, 'bugreports', 'r1', 'report.txt'), 'a report')
    st = os.path.join(root, 'update', 'staging')
    os.makedirs(os.path.join(st, 'setup'), exist_ok=True)
    shutil.copy2(stub, os.path.join(st, 'STILLBLEED.exe'))
    shutil.copy2(fakesetup, os.path.join(st, 'setup', 'stillbleed-setup.exe'))
    write(os.path.join(st, 'setup', 'expected.json'), json.dumps({'version': '1.0.1'}))
    write(os.path.join(st, 'README.md'), 'new readme')
    write(os.path.join(st, 'NEW.txt'), 'only in 1.0.1')
    # the release's list of its top-level names (make_release.py): only these are swapped in
    write(os.path.join(st, 'setup', 'package-files.txt'), 'NEW.txt\nREADME.md\nSTILLBLEED.exe\nsetup\n')
    write(os.path.join(st, 'stray.txt'), 'not the release\'s')
    write(os.path.join(st, '.stillbleed-update'), '1.0.1\n' + '0' * 64 + '\n')
    return old_game


def snapshot(root):
    """every file outside update\\ and game\\logs\\: path -> SHA-256"""
    out = {}
    for d, dirs, fs in os.walk(root):
        rel = os.path.relpath(d, root)
        if rel.split(os.sep)[0] == 'update' or rel.replace('\\', '/').startswith('game/logs'):
            continue
        for f in fs:
            out[os.path.join(rel, f)] = sha_bytes(read(os.path.join(d, f)))
    return out


def apply(exe, root, mode, new_game):
    env = {k: v for k, v in os.environ.items() if not k.startswith(('ILLBLEED_', 'STILLBLEED_'))}
    env.update({'STILLBLEED_FAKESETUP_MODE': mode, 'STILLBLEED_FAKESETUP_VERSION': '1.0.1',
                'STILLBLEED_FAKESETUP_EXE': new_game.decode(), 'STILLBLEED_FAKESETUP_SHA': sha_bytes(new_game),
                'STILLBLEED_TOOLCHAIN': os.path.join(root, 'no-toolchain.zip')})
    p = subprocess.run([exe, '--apply-update', '--root', root, '--headless', '--no-launch', '--cache',
                        os.path.join(root, 'cache')], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                       timeout=180, env=env)
    out = p.stdout + p.stderr
    for ln in out.splitlines()[-6:]:
        print('      | ' + ln)
    return p.returncode, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stub', required=True)
    ap.add_argument('--fakesetup', required=True)
    ap.add_argument('--work', required=True)
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    if os.path.isdir(work):
        shutil.rmtree(work)
    new_game = b'new game 1.0.1'

    # ok
    root = os.path.join(work, 'ok')
    old_game = make_install(root, a.stub, a.fakesetup)
    before = snapshot(root)
    rc, out = apply(os.path.join(root, 'update', 'staging', 'STILLBLEED.exe'), root, 'ok', new_game)
    after = snapshot(root)
    check(rc == 0 and 'update ok 1.0.1' in out, 'ok: the update installs (exit %d)' % rc)
    check(json.loads(read(os.path.join(root, 'setup', 'expected.json')))['version'] == '1.0.1' and
          read(os.path.join(root, 'README.md')) == b'new readme' and os.path.isfile(os.path.join(root, 'NEW.txt')),
          'ok: the release files are the new ones')
    check(read(os.path.join(root, 'game', 'illbleed.exe')) == new_game, 'ok: the new game is installed')
    check(not os.path.exists(os.path.join(root, '.stillbleed-update')), 'ok: the download marker is not swapped in')
    check(not os.path.exists(os.path.join(root, 'stray.txt')), 'ok: a name not in the release\'s list is not swapped in')
    kept = [k for k in before if k.startswith(os.path.join('game', 'saves')) or
            k.startswith(os.path.join('game', 'bugreports')) or k == os.path.join('game', 'illbleed.ini')]
    check(len(kept) == 4 and all(after.get(k) == before[k] for k in kept),
          'ok: illbleed.ini, saves, quick saves and bug reports untouched')
    check(read(os.path.join(root, 'update', 'result.txt')).decode().startswith('ok 1.0.1'), 'ok: result.txt says ok')
    check(read(os.path.join(root, 'update', 'backup', 'game', 'illbleed.exe')) == old_game and
          read(os.path.join(root, 'update', 'backup', 'root', 'README.md')) == b'old readme',
          'ok: the old build and release files are kept in update\\backup')
    p = subprocess.run([os.path.join(root, 'STILLBLEED.exe'), '--check'], capture_output=True, text=True)
    check(p.returncode == 0, 'ok: STILLBLEED.exe --check says ready')
    log = read(os.path.join(root, 'game', 'logs', 'update.log')).decode('utf-8', 'replace')
    check('updated to STILLBLEED 1.0.1' in log and os.environ.get('USERNAME', '\0') not in log,
          'ok: game\\logs\\update.log says so (redacted)')

    # fail / not-ready: every file as it was
    for mode, name in (('fail', 'fail'), ('sha', 'not-ready')):
        root = os.path.join(work, name)
        make_install(root, a.stub, a.fakesetup)
        before = snapshot(root)
        rc, out = apply(os.path.join(root, 'update', 'staging', 'STILLBLEED.exe'), root, mode, new_game)
        check(rc != 0 and 'update failed' in out, '%s: the update reports failure (exit %d)' % (name, rc))
        after = snapshot(root)
        diff = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
        check(not diff, '%s: every file as it was (%s)' % (name, diff[:4]))
        res = read(os.path.join(root, 'update', 'result.txt')).decode()
        check(res.startswith('failed 1.0.1'), '%s: result.txt says failed (%r)' % (name, res[:80]))
        p = subprocess.run([os.path.join(root, 'STILLBLEED.exe'), '--check'], capture_output=True, text=True)
        check(p.returncode == 0, '%s: the old version is still ready' % name)
        check(os.path.isfile(os.path.join(root, 'update', 'staging', 'setup', 'stillbleed-setup.exe')),
              '%s: the downloaded release stays staged (installable again)' % name)

    # elsewhere: refused
    root = os.path.join(work, 'elsewhere')
    make_install(root, a.stub, a.fakesetup)
    other = os.path.join(work, 'other')
    shutil.copytree(os.path.join(root, 'update', 'staging'), other)
    before = snapshot(root)
    rc, out = apply(os.path.join(other, 'STILLBLEED.exe'), root, 'ok', new_game)
    check(rc == 2 and snapshot(root) == before and not os.path.exists(os.path.join(root, 'update', 'result.txt')),
          'elsewhere: refused, nothing touched (exit %d)' % rc)

    shutil.rmtree(work, ignore_errors=True)
    print('%s: %d failure(s)' % ('FAIL' if FAILS else 'PASS', len(FAILS)))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
