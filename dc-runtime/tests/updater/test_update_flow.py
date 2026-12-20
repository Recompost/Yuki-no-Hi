"""The updater's network half against a local HTTP server (no internet).

runtime/src/updater.c is driven through test_updater --fetch: the release
check (GET /repos/<repo>/releases/latest), the download of SHA256SUMS.txt and
the zip, the SHA-256 comparison, the unpacking into <root>\\update\\staging.
Plain HTTP on 127.0.0.1 is accepted only by the test entry points (and by the
game only with STILLBLEED_UPDATE_TEST_API set); the real updater talks HTTPS
to GitHub.  Each case gets a fresh root:

  ok             a good release: staged, marker written, download removed
  redirect       the download answers 302 to the same test origin (GitHub's
                 assets redirect too): followed, staged
  bad-hash       SHA256SUMS.txt has another hash: refused, nothing staged
  not-listed     SHA256SUMS.txt does not list the zip: refused
  off-origin     the download redirects to another host: refused
  short          the zip is longer than the release says: refused
  traversal      a zip entry "STILLBLEED/../evil.txt": refused, nothing written
  outside        a zip entry outside STILLBLEED/: refused
  no-setup       the zip has no setup\\stillbleed-setup.exe: refused
  wrong-version  the zip's expected.json is another version: refused

  python -I test_update_flow.py --tool <test_updater.exe> --work <dir>
"""
import argparse
import hashlib
import http.server
import io
import json
import os
import shutil
import subprocess
import sys
import threading
import zipfile

REPO = 'test/STILLBLEED'
VERSION = '9.9.9'
ZIP_NAME = f'STILLBLEED-v{VERSION}-Windows-x64.zip'


def make_zip(entries):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in entries:
            z.writestr(name, data)
    return b.getvalue()


def good_entries(version=VERSION):
    return [
        ('STILLBLEED/', b''),
        ('STILLBLEED/STILLBLEED.exe', b'MZ not really a program'),
        ('STILLBLEED/README.md', b'# STILLBLEED\n'),
        ('STILLBLEED/setup/', b''),
        ('STILLBLEED/setup/stillbleed-setup.exe', b'MZ not really setup either'),
        ('STILLBLEED/setup/expected.json', json.dumps({'version': version}).encode()),
        ('STILLBLEED/setup/runtime/lib/libsh4rt.a', os.urandom(300000)),
    ]


class Site:
    """what the server answers: path -> bytes, or ('redirect', location)"""
    routes = {}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        r = Site.routes.get(self.path)
        if r is None:
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if isinstance(r, tuple):
            self.send_response(302)
            self.send_header('Location', r[1])
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        self.send_response(200)
        self.send_header('Content-Length', str(len(r)))
        self.end_headers()
        self.wfile.write(r)


def publish(base, zip_bytes, sums=None, size=None, redirect=None):
    """the routes of one release"""
    dl = f'/{REPO}/releases/download/v{VERSION}/'
    sha = hashlib.sha256(zip_bytes).hexdigest()
    if sums is None:
        sums = f'{sha}  {ZIP_NAME}\n'
    sums = sums.encode()
    rel = {
        'tag_name': f'v{VERSION}', 'name': f'STILLBLEED {VERSION}', 'draft': False, 'prerelease': False,
        'html_url': f'{base}/{REPO}/releases/tag/v{VERSION}',
        'body': '## Fixed\n\n- **Everything**, see [the log](https://example.invalid/).',
        'assets': [
            {'name': ZIP_NAME, 'size': len(zip_bytes) if size is None else size,
             'browser_download_url': f'{base}{dl}{ZIP_NAME}'},
            {'name': 'SHA256SUMS.txt', 'size': len(sums), 'browser_download_url': f'{base}{dl}SHA256SUMS.txt'},
        ],
    }
    Site.routes = {
        f'/repos/{REPO}/releases/latest': json.dumps(rel).encode(),
        dl + 'SHA256SUMS.txt': sums,
        dl + ZIP_NAME: zip_bytes,
    }
    if redirect:
        Site.routes[dl + ZIP_NAME] = ('redirect', redirect)
        Site.routes['/assets/blob'] = zip_bytes
    return sha


def run(tool, base, root):
    p = subprocess.run([tool, '--fetch', base, REPO, root], capture_output=True, text=True, timeout=120)
    return p.returncode, (p.stdout + p.stderr).strip()


def tree(root):
    out = []
    for d, _, fs in os.walk(root):
        for f in fs:
            out.append(os.path.relpath(os.path.join(d, f), root).replace('\\', '/'))
    return sorted(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tool', required=True)
    ap.add_argument('--work', required=True)
    a = ap.parse_args()
    if os.path.isdir(a.work):
        shutil.rmtree(a.work)
    os.makedirs(a.work)
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    base = f'http://127.0.0.1:{srv.server_address[1]}'
    fails = []

    def case(name, zip_bytes, want_ok, expect_in=None, **kw):
        root = os.path.join(a.work, name)
        os.makedirs(root)
        sha = publish(base, zip_bytes, **kw)
        code, out = run(a.tool, base, root)
        files = tree(root)
        staged = [f for f in files if f.startswith('update/staging/')]
        ok = code == 0 and f'fetch ok {VERSION}' in out
        why = []
        if ok != want_ok:
            why.append(f'exit {code}, wanted {"success" if want_ok else "a refusal"}')
        if want_ok:
            if 'update/staging/setup/stillbleed-setup.exe' not in staged:
                why.append('setup not staged')
            mark = os.path.join(root, 'update', 'staging', '.stillbleed-update')
            if not os.path.isfile(mark) or open(mark).read().split() != [VERSION, sha]:
                why.append('marker missing or wrong')
        else:
            if staged:
                why.append(f'something was staged: {staged[:3]}')
            if expect_in and expect_in not in out:
                why.append(f'expected "{expect_in}" in the output')
        if any(f.startswith('update/download/') or f.startswith('update/staging.part/') for f in files):
            why.append('the download or a half unpacked release was left behind')
        if any('evil' in f for f in tree(a.work)):
            why.append('a file escaped the staging folder')
        said = [l for l in out.splitlines() if l.startswith(('fetch ', 'check failed'))]
        print(f'{"PASS" if not why else "FAIL"}  {name}: {said[-1] if said else "(no verdict)"}')
        if why:
            print('      ' + '; '.join(why))
            print('      ' + out.replace('\n', '\n      '))
            fails.append(name)

    good = make_zip(good_entries())
    case('ok', good, True)
    case('redirect', good, True, redirect=f'{base}/assets/blob')
    case('bad-hash', good, False, 'SHA-256', sums=f'{"0" * 64}  {ZIP_NAME}\n')
    case('not-listed', good, False, 'does not list', sums=f'{"0" * 64}  other.zip\n')
    off = base.replace('127.0.0.1', 'localhost')
    case('off-origin', good, False, redirect=f'{off}/assets/blob')
    case('short', good, False, size=len(good) - 10)
    case('traversal', make_zip(good_entries() + [('STILLBLEED/../evil.txt', b'x')]), False)
    case('outside', make_zip(good_entries() + [('evil.txt', b'x')]), False)
    case('no-setup', make_zip([e for e in good_entries() if 'stillbleed-setup' not in e[0]]), False)
    case('wrong-version', make_zip(good_entries('9.9.8')), False)
    srv.shutdown()
    print(f'test_update_flow: {10 - len(fails)} of 10 cases passed')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
