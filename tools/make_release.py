#!/usr/bin/env python3
"""Builds the STILLBLEED release package, or another game's (--game d2:
D2), (the player builds the game from their own disc with it; nothing
game-derived is inside).

  python -I tools/make_release.py --disc <your image> --toolchain-zip <trim.zip>
         [--version 1.0.0] [--profile <file.profdata> | --train] [--out <dist dir>] [--work <dir>]
         [--python-zip <python-3.11.9-embed-amd64.zip>] [--jobs 3] [--no-fast] [--repo owner/name]
         [--allow-placeholders]
  python -I tools/make_release.py --verify-toolchain-url <release zip | stillbleed-setup.exe>
         (after uploading the toolchain: downloads the compiled-in URL, checks the SHA-256)

tools/gate.py runs this as part of the whole release gate; use that.

Steps:
  0. the release gate, first part: a clean working tree, HEAD tagged
     v<--version> (git describe --exact-match), README's "Current version"
     equal to --version, a CHANGELOG heading for it
  1. the PGO + ThinLTO prebuilt runtime and the installer exes, with the
     pinned llvm-mingw, unpacked here from --toolchain-zip (its SHA-256 is
     checked; CMake + Ninja here, never on the player's PC):
     cmake --install --component sh4rt into setup/runtime
  2. the package tree: STILLBLEED.exe, setup/ (stillbleed-setup.exe, runtime,
     translator = recomp/ + config/, embeddable CPython, the profile,
     defaults/illbleed.ini), LICENSE, THIRD_PARTY_NOTICES.md, DISCLAIMER.md,
     README.md, recomplauncher.json; setup/package-files.txt lists these
     top-level names (the installer touches no others)
  3. expected.json: the disc's IP.BIN identity and per-file manifest (path,
     size, SHA-256: hashes only) from --disc; then a reference build with the
     package's own installer (--record-reference; the compiler is downloaded
     from a local HTTP server serving --toolchain-zip, so the player's
     download path runs too) gives the official exe SHA-256 per
     toolchain/mode (the build is reproducible: every player's install of
     this release from the verified disc gives these bytes, setup says
     whether it did, and tools/gate.py's own install must match; the
     reference exe must have no two functions with one name, see
     function_twins) and the boot-check guest-state hashes (vblank 360 and the golden route in
     setup/bootcheck.txt), written back into expected.json.  Before the
     reference game is deleted, tools/golden.py --release and
     tools/prerelease_check.py --release run on it: the release stops if
     either fails (the binary players get is checked against the goldens,
     not only against itself), and the linked exe is scanned for this
     machine's paths and the placeholders (string constants in the
     archives' bitcode are not visible to a byte scan).  The Fast setup
     variant (--fast, no LTO) is built and golden-checked too, and its boot
     hashes must equal the LTO build's; --no-fast skips it and removes the
     option from recomplauncher.json
  4. the deny-list scan: the package fails if anything game-derived is in it
     (disc files by name or hash, translated C, ARM7 driver C/objects, save
     states, disc images, .ico/.res files); the icon scan: the reference
     exes must hold the game's icon (RT_GROUP_ICON, setup made it from the
     disc), and neither the package nor any file in git may hold it (the raw
     VMU icon from the disc's 1ST_READ.BIN, the reference install's .ico or
     any of its images); the privacy scan: it fails if any packaged file
     names this machine's folders (the repository, the work folder, the
     disc's folder, the user profile) or the user name, with either slash,
     in ASCII/UTF-8 or UTF-16LE; and the release gate's second part:
     placeholders (example.invalid, OWNER/, "to be announced") fail, or are
     WARN with --allow-placeholders while the repository is unpublished; a
     TODO in a shipped document fails
  5. STILLBLEED-v<version>-Windows-x64-candidate.zip, SHA256SUMS.txt,
     release notes: a GitHub-release (Quiver) layout in <out>/<version>/,
     emptied of an earlier run's files first.  Nothing is published.  The
     name is always a candidate's: only tools/gate.py, after its last step
     passed, renames it to the release name and writes gate-record.json
     (the commit and the zip's SHA-256).  With --allow-placeholders or
     --skip-prerelease the name also says -UNGATED and expected.json
     "release_gate" lists the flags.  expected.json records the commit.

--disc is the developer's own image: it is only read (manifest and the
reference build in <work>), and nothing from it goes into the package.

--game d2 (or any game with config/<game>/package.json, the package
descriptor): every name (the stub, the setup exe, the built game, the zip,
the install folder, the launcher manifest) comes from the descriptor, so a
rename is one edit there.  A game on several discs (D2: four) takes disc 1's
--disc (the others are found beside it, as setup finds them, or given with
more --disc); expected.json then lists every disc's files ("set"), and the
reference build installs all of them.  For such a game the release gate is
the game's own (D2: tools/d2_playtest_gate.py, run separately): the tree
gate, the goldens and the prerelease check are not run here, the boot check
is a short route (the title and the opening), and the zip is
<zip_prefix>-v<version>-Windows-x64.zip (the name the in-game updater asks
for) with nothing to rename.
--python-zip defaults to a download from python.org into <work>/cache,
checked against PYTHON_SHA256.
"""
import argparse
import fnmatch
import functools
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYTHON_URL = 'https://www.python.org/ftp/python/3.11.9/python-3.11.9-embed-amd64.zip'
# python.org lists MD5 6d9aa08531d48fcc261ba667e2df17c4 for this file (checked 2026-12-08)
PYTHON_SHA256 = '009d6bf7e3b2ddca3d784fa09f90fe54336d5b60f0e0f305c37f400bf83cfd3b'
TOOLCHAIN_ID = 'llvm-mingw-20261202-ucrt-x86_64-trim1'   # = tools/setup/setup.c
TOOLCHAIN_SHA256 = 'a704cbcbeea2232bfc6fa866f6da15f55ec7f0cb6250ebe5d4a799172be09a15'
BOOT_VBLANK = 360

# what a package must never contain (game data or anything derived from it)
DENY_NAMES = ['1st_read.bin', '1st_read.elf', 'ip.bin', 'manatee.drv', '*.gdi', '*.cue', '*.chd', '*.cdi',
              '*.iso', '*.bin', '*.raw', '*.ilbstate', '*.ynhstate', 'vmu*.bin', 'funcs_*.c', 'funcs.h', 'dispatch.c',
              'functions.txt', 'arm7x_driver.c', 'libillbleed_arm7x.a', '*.obj', '*.o', '*.sfd', '*.adx', '*.sbd',
              '*.afs', '*.pvr', '*.nj', '*.pmc', 'aram.bin', 'interp_entries.txt', 'gen.stamp', 'manifest.json',
              # the game's icon is made from the player's disc at install
              # time (tools/setup/vmuicon.c), never shipped: no icon files
              '*.ico', '*.res', 'illbleed_icon.*']
DENY_DIRS = ['extracted', 'build-gen', 'gen', 'arm7x', 'work', 'saves', 'bootcheck', 'amazon']
MANIFEST_OBJ = os.path.join('setup', 'runtime', 'lib', 'game_manifest.o')
# generated C has these shapes
DENY_TEXT = [re.compile(rb'generated by recomp\.py'), re.compile(rb'sub_8C[0-9A-F]{6}\(sh4_ctx'),
             re.compile(rb'generated by arm7_recomp'), re.compile(rb'arm7x_builtin_image\s*=')]


# Hot static functions that must have a profile record with a non-zero entry
# count.  clang keys a static function's PGO record by file and name
# ("aica_voice.c:av_fetch"), so renaming one orphans its record, and the build
# (-Wno-profile-instr-out-of-date / -unprofiled) says nothing: the function is
# then optimised as cold.  A profile trained before such a rename fails here;
# retrain it (docs/DEVELOPING.md "Reproducible builds").
PROFILE_HOT_STATICS = ('aica_voice.c:av_fetch', 'aica_voice.c:av_field', 'audio_out.c:ao_put',
                       'pvr_rlist.c:rl_mix64')
# Records that must not be in a shipped profile: tools/pgo_build.py's
# DROP_RECORDS leaves them out of the merge (with pvr_ta.c:ta_f32's the Queen
# Worm fight ran 0.43 ms slower); a --profile made some other way is held to
# it here (review round 6 N-4).
PROFILE_DROPPED = ('pvr_ta.c:ta_f32',)


def profile_counts(show_text):
    """{function: entry count} from `llvm-profdata show --all-functions`"""
    counts, name = {}, None
    for line in show_text.splitlines():
        if line.startswith('  ') and not line.startswith('   ') and line.endswith(':'):
            name = line[2:-1]
        elif name and line.strip().startswith('Function count:'):
            counts[name] = int(line.split(':')[-1])
            name = None
    return counts


def profile_missing_hot(counts, hot=PROFILE_HOT_STATICS):
    """the hot statics with no record, or a zero count, in the profile"""
    return [n for n in hot if counts.get(n, 0) <= 0]


def profile_unwanted(counts, dropped=PROFILE_DROPPED):
    """the records the profile should not have"""
    return [n for n in dropped if n in counts]


def check_profile(toolchain, profile):
    show = subprocess.run([os.path.join(toolchain, 'bin', 'llvm-profdata.exe'), 'show', '--all-functions', profile],
                          capture_output=True, text=True, check=True).stdout
    counts = profile_counts(show)
    missing = profile_missing_hot(counts)
    if missing:
        sys.exit(f'{profile}: no profile record (or a zero count) for {", ".join(missing)}: trained before a '
                 'static function was renamed? Retrain it (tools/pgo_build.py)')
    unwanted = profile_unwanted(counts)
    if unwanted:
        sys.exit(f'{profile}: has a record for {", ".join(unwanted)}, which tools/pgo_build.py leaves out '
                 '(DROP_RECORDS): make it with pgo_build.py, or drop it with llvm-profdata merge --no-function')


CANDIDATE_SUFFIX = '-candidate'

# The package's names.  STILLBLEED's are built in (as released); another
# game's come from its descriptor, config/<game>/package.json (load_package).
PKG = {
    'game_id': '',
    'name': 'STILLBLEED',
    'game': 'Illbleed',
    'disc_desc': 'USA, T-46001N V1.002',
    'discs': 1,
    'stub_exe': 'STILLBLEED.exe',
    'setup_exe': 'stillbleed-setup.exe',
    'game_exe': 'illbleed.exe',
    'zip_prefix': 'STILLBLEED',
    'dir': 'STILLBLEED',
    'ini_name': 'illbleed.ini',
    'repo': 'Recompost/STILLBLEED',
    'install_manifest': '.stillbleed-install',
    'disc': {'product': 'T46001N', 'version': 'V1.002'},
    'config': '',
    'sound_driver': '',
    'golden_script': 'tests/golden/boot_to_gameplay.script',
    'boot_check': {},
}


def load_package(game):
    """PKG for --game (illbleed: the built-in names)"""
    if not game or game == 'illbleed':
        return dict(PKG)
    path = os.path.join(ROOT, 'config', game, 'package.json')
    if not os.path.isfile(path):
        sys.exit(f'--game {game}: no package descriptor {path}')
    with open(path, encoding='utf-8') as f:
        d = json.load(f)
    p = dict(PKG)
    p.update({k: v for k, v in d.items() if not k.startswith('_')})
    p['game_id'] = game
    return p


def release_files(pkg=None):
    """what make_release writes into <out>/<version>/ (and gate.py's record):
    all that clean_release_dir removes"""
    z = (pkg or PKG)['zip_prefix']
    return [f'{z}-v*.zip', f'{z}-v*.zip.part', f'{z}-v*.files.sha256', 'recomplauncher.json',
            'release-notes.md', 'SHA256SUMS.txt', 'gate-record.json']


RELEASE_FILES = release_files()


def check_release_dir(rel_dir):
    """review 4 A-9: before any of the long steps, not after them.  A folder
    with gate-record.json holds a gated release (tools/gate.py promoted it):
    make_release never replaces one; and a file it did not write stops the
    run now rather than after the build."""
    if not os.path.isdir(rel_dir):
        return
    names = sorted(os.listdir(rel_dir))
    if 'gate-record.json' in names:
        sys.exit(f'{rel_dir} holds a gated release (gate-record.json): make_release does not replace it. Move the '
                 'folder, or use another --out')
    for n in names:
        p = os.path.join(rel_dir, n)
        if not (os.path.isfile(p) and not os.path.islink(p) and any(fnmatch.fnmatch(n, g) for g in RELEASE_FILES)):
            sys.exit(f'{rel_dir} holds {n}, which make_release did not write: move it, or use another --out')


def clean_release_dir(rel_dir):
    """review 3 R3-5: an earlier run's zips (an -UNGATED one, a candidate)
    must not sit beside this run's and be listed in its sums.  Removes only
    the files make_release and gate.py write; anything else stops the run."""
    if not os.path.isdir(rel_dir):
        return
    for n in sorted(os.listdir(rel_dir)):
        p = os.path.join(rel_dir, n)
        if os.path.isfile(p) and not os.path.islink(p) and any(fnmatch.fnmatch(n, g) for g in RELEASE_FILES):
            os.remove(p)
            print(f'removed the earlier {n}')
        else:
            sys.exit(f'{rel_dir} holds {n}, which make_release did not write: move it, or use another --out')


def commit_in_exe(data, commit):
    """the build info cmake/version.cmake writes: "<version>, commit <10 hex>" """
    return bool(commit) and (b'commit ' + commit[:10].encode('ascii')) in data


def run(cmd, **kw):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def git_version():
    try:
        v = subprocess.run(['git', '-C', ROOT, 'describe', '--tags', '--always', '--dirty'], capture_output=True,
                           text=True, check=True).stdout.strip()
        return v.lstrip('v')
    except Exception:
        return '0.0.0-dev'


# ---- the release gate --------------------------------------------------------

# Placeholders that must be gone before a release is published.  While the
# repository is unpublished they are expected: --allow-placeholders reports
# them as WARN.  (bytes, what)
PLACEHOLDERS = [(b'example.invalid', 'the compiler download URL is a placeholder (k_toolchain_urls in tools/setup/setup.c)'),
                (b'OWNER/', 'the repository owner is a placeholder (STILLBLEED_GITHUB_REPO, .github/ISSUE_TEMPLATE)'),
                (b'to be announced', 'the bug tracker / contact address is not announced yet (README, DISCLAIMER)')]
SHIPPED_DOCS = ('README.md', 'CHANGELOG.md', 'DISCLAIMER.md', 'THIRD_PARTY_NOTICES.md', 'LICENSE')


class Gate:
    def __init__(self, allow_placeholders):
        self.allow = allow_placeholders
        self.fails, self.warns = [], []

    def fail(self, msg):
        self.fails.append(msg)

    def placeholder(self, msg):
        (self.warns if self.allow else self.fails).append(msg)

    def report(self, stage):
        for m in self.warns:
            print(f'WARN  release gate: {m}')
        for m in self.fails:
            print(f'FAIL  release gate: {m}')
        if self.fails:
            sys.exit(f'release gate ({stage}): {len(self.fails)} failure(s), {len(self.warns)} warning(s): not packaged')
        print(f'release gate ({stage}): PASS, {len(self.warns)} warning(s)')
        self.warns = []


def version_given(argv):
    """--version given on the command line, as `--version X` or `--version=X`
    (code review D2-2 N8: the `=` form was not seen, and VERSION won)"""
    return any(x == '--version' or x.startswith('--version=') for x in argv)


def gate_tree(g, version, own_gate=False, version_file=None):
    """before anything is built: the tree and the documents name this version.
    own_gate (D2): the game's own README has no version line, and its
    CHANGELOG names versions under "## Unreleased" as "### v<version>"; the
    other checks fail the build as for STILLBLEED (code review D2-2 N8: they
    were warnings).  version_file: config/<game>/VERSION, which must agree."""
    st = subprocess.run(['git', '-C', ROOT, 'status', '--porcelain', '--untracked-files=normal'], capture_output=True,
                        text=True)
    if st.returncode != 0:
        g.fail('not a git checkout (git status failed): a release is built from a clean tree')
    elif st.stdout.strip():
        g.fail('the working tree is not clean (commit or remove these first):\n    '
               + '\n    '.join(st.stdout.strip().splitlines()[:20]))
    if version.endswith('-dirty'):
        g.fail(f'--version {version} is a dirty tree')
    # review round 2 N2: the version is the tag on this very commit (two
    # commits after a tag must not package as that tag's version)
    d = subprocess.run(['git', '-C', ROOT, 'describe', '--exact-match', '--tags', 'HEAD'], capture_output=True,
                       text=True)
    tag = d.stdout.strip() if d.returncode == 0 else ''
    # (describe names one tag; another tag on the same commit is fine)
    tags = subprocess.run(['git', '-C', ROOT, 'tag', '--points-at', 'HEAD'], capture_output=True,
                          text=True).stdout.split()
    if not tag:
        g.fail(f'HEAD is not tagged (git describe --exact-match): tag it v{version} first')
    elif tag.lstrip('v') != version and 'v' + version not in tags:
        g.fail(f'HEAD is tagged {tag}, but --version is {version}')
    if version_file:
        try:
            fv = open(version_file, encoding='utf-8').read().strip()
        except OSError:
            fv = None
        if fv != version:
            g.fail(f'{os.path.relpath(version_file, ROOT)} says {fv}, this release is {version}')
    if not own_gate:
        readme = open(os.path.join(ROOT, 'README.md'), encoding='utf-8').read()
        m = re.search(r'Current version: \*\*v([^*\s]+)\*\*', readme)
        if not m:
            g.fail('README.md has no "Current version: **v<version>**" line')
        elif m.group(1) != version:
            g.fail(f'README.md says the current version is v{m.group(1)}, this release is v{version}')
    log = open(os.path.join(ROOT, 'CHANGELOG.md'), encoding='utf-8').read()
    head = r'(?m)^###? v' if own_gate else r'(?m)^## v'
    if not re.search(head + re.escape(version) + r'(\s|$)', log):
        g.fail(f'CHANGELOG.md has no "{"###" if own_gate else "##"} v{version}" heading')


def private_needles(work, disc):
    """this machine's paths and the user name, as (bytes needle, what): both
    slash forms, ASCII/UTF-8 and UTF-16LE, matched case-insensitively.  disc:
    one image, or a list (every disc of a set: each image's folder; code
    review D2-2 N10)"""
    raw = []
    discs = [disc] if isinstance(disc, str) else list(disc)
    places = [('the repository folder', ROOT), ('the work folder', work)]
    places += [('the disc image folder', os.path.dirname(os.path.abspath(d))) for d in discs]
    places += [('the user profile folder', os.environ.get('USERPROFILE', ''))]
    for what, p in places:
        p = os.path.abspath(p) if p else ''
        if len(p) > 3:
            raw += [(p.replace('/', '\\'), what), (p.replace('\\', '/'), what)]
    # The user name as a path component (a folder of its own anywhere): as
    # bare text it would also match an author's name in LICENSE and README.
    for user in {os.environ.get('USERNAME', ''), os.path.basename(os.environ.get('USERPROFILE', ''))}:
        if user:
            for pre in ('\\', '/'):
                for post in ('\\', '/', '"', "'", ' ', '\0', '\r', '\n'):
                    raw.append((pre + user + post, 'the user name as a folder'))
    # The scan lowers only ASCII letters (bytes.lower()), so a name with a
    # non-ASCII capital ("\\Ömer\\") is looked for as written, in lower case
    # and in upper case (review round 2 N13); each needle ASCII-lowered the
    # same way as the data.
    out, seen = [], set()
    for s, what in raw:
        for enc in ('utf-8', 'utf-16-le'):
            for v in (s, s.lower(), s.upper()):
                n = v.encode(enc).lower()
                if n not in seen:
                    seen.add(n)
                    out.append((n, f'{what} ({enc})'))
    return out


# Known hits that the scheduled pre-publish scrub removes (a real-looking
# profile path in a comment): a placeholder until then, so WARN only with
# --allow-placeholders.  Remove entries as the scrub lands.
KNOWN_SCRUB = set()


def scan_bytes(g, rel, data, needles):
    """one file's bytes: this machine's paths and the user name (FAIL, or WARN
    for the known scrub sites), and the placeholders (WARN/FAIL)"""
    low = data.lower()
    for n, what in needles:
        if n in low:
            msg = f'{rel} contains {what}: {n.decode("utf-16-le" if "utf-16" in what else "utf-8", "replace")!r}'
            if rel in KNOWN_SCRUB:
                g.placeholder(msg + ' (known: the pre-publish scrub removes it)')
            else:
                g.fail(msg)
    for n, what in PLACEHOLDERS:
        if n in data or n.decode().encode('utf-16-le') in data:
            g.placeholder(f'{rel}: {what}')


def gate_package(g, pkg, needles):
    """every packaged file: placeholders, TODOs in documents, this machine's paths"""
    for dp, dns, fns in os.walk(pkg):
        dns.sort()
        for f in sorted(fns):
            p = os.path.join(dp, f)
            rel = os.path.relpath(p, pkg)
            data = open(p, 'rb').read()
            scan_bytes(g, rel, data, needles)
            if f in SHIPPED_DOCS or f.lower().endswith(('.md', '.txt', '.ini', '.json')) and \
                    os.path.dirname(rel) in ('', os.path.join('setup', 'defaults')):
                for i, line in enumerate(data.decode('utf-8', 'replace').splitlines(), 1):
                    if re.search(r'\bTODO\b', line):
                        g.fail(f'{rel}:{i}: a TODO in a shipped document: {line.strip()[:100]}')
    # not shipped, but published with the release: the issue forms
    gh = os.path.join(ROOT, '.github')
    for dp, dns, fns in os.walk(gh):
        for f in fns:
            data = open(os.path.join(dp, f), 'rb').read()
            for n, what in PLACEHOLDERS:
                if n in data:
                    g.placeholder(f'{os.path.relpath(os.path.join(dp, f), ROOT)}: {what}')


def release_zip_name(pkg, version):
    """the release zip without .zip: what the game's updater asks for
    (dc-runtime/runtime/src/updater_fmt.c; tools/check_package_names.py compares them)"""
    return f'{pkg["zip_prefix"]}-v{version}-Windows-x64'


def unpack_toolchain(zip_path, work):
    """the pinned llvm-mingw from its zip (hash-checked by the caller): the
    runtime is built with exactly what players download"""
    dest = os.path.join(work, 'toolchain')
    mark = os.path.join(dest, '.stillbleed-toolchain')
    if os.path.exists(mark) and open(mark).read().strip() == TOOLCHAIN_SHA256:
        pass
    else:
        shutil.rmtree(dest, ignore_errors=True)
        print('unpacking', zip_path)
        with zipfile.ZipFile(zip_path) as z:
            z.extractall(dest + '.tmp')
        os.replace(dest + '.tmp', dest)
        with open(mark, 'w') as f:
            f.write(TOOLCHAIN_SHA256 + '\n')
    tops = [d for d in os.listdir(dest) if os.path.isdir(os.path.join(dest, d, 'bin'))]
    if len(tops) != 1:
        sys.exit(f'{zip_path}: expected one toolchain folder with bin/, found {tops}')
    return os.path.join(dest, tops[0])


class ZipServer:
    """a local HTTP server for the toolchain zip: the reference build fetches
    it like a player's setup does (URLDownloadToFile, HTTP)"""

    def __init__(self, path):
        h = functools.partial(http.server.SimpleHTTPRequestHandler, directory=os.path.dirname(os.path.abspath(path)))
        h.log_message = lambda *a, **k: None
        self.httpd = http.server.ThreadingHTTPServer(('127.0.0.1', 0), h)
        self.url = f'http://127.0.0.1:{self.httpd.server_address[1]}/{os.path.basename(path)}'
        self.t = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.t.start()

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def bootcheck_script():
    """setup/bootcheck.txt: the golden route (tests/golden/boot_to_gameplay.script)
    with its include inlined; the installer's boot check runs it"""
    def expand(path, depth=0):
        out = []
        for line in open(path, encoding='utf-8'):
            s = line.split('#', 1)[0].strip()
            if s.startswith('include '):
                if depth > 4:
                    sys.exit(f'{path}: includes nested too deep')
                out += expand(os.path.normpath(os.path.join(os.path.dirname(path), s.split(None, 1)[1])), depth + 1)
            elif s:
                out.append(s + '\n')
        return out
    if PKG['game_id']:
        # a game whose golden route is long (D2: about 38,000 vblanks) checks
        # a short one at install: the title, Start Game and into the opening
        # (the first scenes' loads from the disc)
        return (f'# {PKG["name"]} setup boot check: the title (vblank 1440), Start Game and the opening\n'
                '1440 -\nhash title\n+60 START\n+90 START\n+90 START\n+90 START\n+90 START\n+90 START\n+90 -\n'
                'hash opening\nexit\n')
    return ('# STILLBLEED setup boot check: the golden route (tests/golden/boot_to_gameplay.script)\n'
            + ''.join(expand(os.path.join(ROOT, 'tests', 'golden', 'boot_to_gameplay.script'))))


def check_reference(exe, work, display_test, label):
    """tools/golden.py and tools/prerelease_check.py (release mode) on the
    reference install: the binary players get, checked against the goldens"""
    ini = os.path.join(work, 'gate.ini')
    open(ini, 'w').close()
    env = {k: v for k, v in os.environ.items()   # the caller's game options never; the prerelease states yes
           if not k.startswith('ILLBLEED_') or k.startswith('ILLBLEED_PRERELEASE_')}
    env.update(ILLBLEED_WINDOW='0', ILLBLEED_AUDIO='null', ILLBLEED_INI=ini)
    r = subprocess.run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'golden.py'), '--release', '--exe', exe],
                       cwd=ROOT, env=env)
    if r.returncode != 0:
        sys.exit(f'golden.py failed on the {label} reference build (exit {r.returncode}): not packaged')
    if display_test is None:
        return
    r = subprocess.run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'prerelease_check.py'), '--release',
                        '--exe', exe, '--display-test', display_test], cwd=ROOT, env=env)
    if r.returncode != 0:
        sys.exit(f'prerelease_check.py --release failed on the {label} reference build (exit {r.returncode}): '
                 'not packaged')


def mingw_env(tc):
    bindir = os.path.join(tc, 'bin')
    env = {k: v for k, v in os.environ.items()
           if k.upper() not in ('INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR', 'WINDOWSSDKDIR', 'CC', 'CXX')}
    tools = [os.path.dirname(p) for p in (shutil.which('cmake'), shutil.which('ninja'), sys.executable) if p]
    sysroot = os.environ.get('SystemRoot', r'C:\Windows')
    env['PATH'] = os.pathsep.join([bindir] + tools + [os.path.join(sysroot, 'System32'), sysroot])
    return env


def build_runtime(a, bdir, prefix, profile, commit):
    tc = os.path.abspath(a.toolchain)
    env = mingw_env(tc)
    b = os.path.join(tc, 'bin')
    # Paths: sources reach clang relative to the build folder (tools/relpath_cc.py:
    # a ThinLTO module is named after its input path), and the prefix maps and
    # the compilation directory keep the rest of this machine's folders out of
    # the archives that ship (the privacy scan checks).
    pmap = ' '.join(['-ffile-prefix-map=%s=src' % ROOT.replace('\\', '/'),
                     '-ffile-prefix-map=%s=build' % os.path.abspath(bdir).replace('\\', '/'),
                     '-ffile-compilation-dir=.'])
    launcher = ';'.join([sys.executable.replace('\\', '/'), '-I', os.path.join(ROOT, 'tools', 'relpath_cc.py').replace('\\', '/')])
    # configured every time: the version and the profile are cache variables
    if True:
        run(['cmake', '-S', ROOT, '-B', bdir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DSH4RT_TESTS_ONLY=ON',
             '-DCMAKE_C_COMPILER=' + os.path.join(b, 'x86_64-w64-mingw32-clang.exe').replace('\\', '/'),
             '-DCMAKE_CXX_COMPILER=' + os.path.join(b, 'x86_64-w64-mingw32-clang++.exe').replace('\\', '/'),
             '-DCMAKE_RC_COMPILER=' + os.path.join(b, 'x86_64-w64-mingw32-windres.exe').replace('\\', '/'),
             '-DILLBLEED_PYTHON=' + sys.executable.replace('\\', '/'),
             '-DCMAKE_C_FLAGS=' + pmap, '-DCMAKE_CXX_FLAGS=' + pmap,
             '-DCMAKE_C_COMPILER_LAUNCHER=' + launcher, '-DCMAKE_CXX_COMPILER_LAUNCHER=' + launcher,
             # no driver: the runtime package must not depend on game files
             # (a file that is not there, named as the game's driver: the configure
             # checks the name, config/<game>/arm7_driver.txt)
             '-DARM7_DRIVER=' + os.path.join(bdir, 'no-driver', PKG['sound_driver'] or 'MANATEE.DRV').replace('\\', '/'),
             '-DILLBLEED_PGO=' + profile.replace('\\', '/'), '-DILLBLEED_LTO=ON',
             '-DSTILLBLEED_VERSION=' + a.version,
             # the installer's names (config/<game>/package.json); the runtime is the same for every game
             '-DGAME=' + PKG['game_id'],
             # review 4 A-8: the commit as a definition, not from a git that
             # the reduced PATH above may not reach
             '-DSTILLBLEED_COMMIT=' + commit], env=env)
    # test_display: the prerelease check's display stage on the reference build
    # a game with a package descriptor: its own installer pair (CMakeLists.txt
    # game-setup / game-stub, with its names); STILLBLEED: the default pair
    installer = ['game-setup', 'game-stub'] if PKG['game_id'] else ['stillbleed-setup', 'STILLBLEED']
    run(['cmake', '--build', bdir, '-j%d' % a.jobs, '--target', 'sh4rt', 'sh4rt_main', 'illbleed_overlay',
         'illbleed_manifest'] + installer + ['test_display'], env=env)
    if os.path.isdir(prefix):
        shutil.rmtree(prefix)
    run(['cmake', '--install', bdir, '--component', 'sh4rt', '--prefix', prefix], env=env)


def train_profile(a, work):
    out = os.path.join(work, 'pgo-train')
    gen = os.path.join(work, 'gen-train')
    run([sys.executable, '-I', os.path.join(ROOT, 'recomp', 'recomp.py'),
         os.path.join(ROOT, 'extracted', 'files', '1ST_READ.BIN'), gen], cwd=ROOT)
    run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'pgo_build.py'), '--gen', gen, '--toolchain', 'mingw',
         '--mingw', a.toolchain, '--out', os.path.join(work, 'pgo-opt'), '--work', out, '--jobs', str(a.jobs)],
        cwd=ROOT)
    return os.path.join(out, 'illbleed.profdata')


def python_zip(a, work):
    if a.python_zip:
        p = a.python_zip
    else:
        d = os.path.join(work, 'cache')
        os.makedirs(d, exist_ok=True)
        p = os.path.join(d, os.path.basename(PYTHON_URL))
        if not os.path.exists(p):
            print('downloading', PYTHON_URL)
            urllib.request.urlretrieve(PYTHON_URL, p + '.part')
            os.replace(p + '.part', p)
    h = sha256(p)
    if h != PYTHON_SHA256:
        sys.exit(f'{p}: SHA-256 {h}, expected {PYTHON_SHA256}')
    return p


DEFAULT_INI = """\
# {name} settings.  This file is written by the game's Settings screen
# (F1, or Back on the controller); keys are listed in docs/DEVELOPING.md.
# With no settings in it the game asks on its first start whether to play
# Original (as on the Dreamcast) or Enhanced (widescreen, modern controls).
"""


def launcher_inputs():
    """RecompLauncher's inputs and the setup's disc arguments: one "game"
    input for a game on one disc; role "disc" inputs disc1..discN for a set
    (the schema's multi-disc form: one file per input, --discN={input:discN})"""
    n = int(PKG['discs'])
    if n <= 1:
        return ([{
            'id': 'disc',
            'label': f'Your {PKG["game"]} disc image ({PKG["disc_desc"]}) as .gdi, .cue or .chd',
            'help': 'Made from your own disc. Every file is checked against the original before the game is built.',
            'role': 'game',
            'formats': [{'type': 'file', 'extensions': ['gdi', 'cue', 'chd']}],
        }], ['--disc', '{input:disc}'])
    ins, args = [], []
    for k in range(1, n + 1):
        ins.append({
            'id': f'disc{k}',
            'label': f'Disc {k} (.gdi, .cue or .chd)',
            'help': f'Your {PKG["game"]} disc {k} image ({PKG["disc_desc"]}) as .gdi, .cue or .chd, made from your '
                    'own disc. Every file of every disc is checked against the original before the game is built.',
            'role': 'disc',
            'formats': [{'type': 'file', 'extensions': ['gdi', 'cue', 'chd']}],
        })
        args.append(f'--disc{k}={{input:disc{k}}}')
    return ins, args


def sheet_labels(inputs):
    """RecompLauncher hands the player's copy (a set's Disc 1) over as the
    .gdi / .cue picked only when the input's label names that kind of file;
    else it passes the first data track's .bin, which setup refuses
    (Yuki no Hi 1.0.0; their docs/DEVELOPERS.md, "CD games kept as several
    files").  The inputs whose label leaves one out."""
    bad = []
    for i in inputs:
        words = re.split(r'[^a-z0-9]+', i['label'].lower())
        for f in i.get('formats', []):
            bad += [(i['id'], e) for e in f.get('extensions', []) if e in ('gdi', 'cue', 'm3u') and e not in words]
    return bad


def launcher_manifest(a):
    name, gexe = PKG['name'], PKG['game_exe']
    m = {
        '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
        'format': 1,
        'name': name,
    }
    if a.repo:
        m['repo'] = a.repo
    inputs, disc_args = launcher_inputs()
    if sheet_labels(inputs):
        raise SystemExit(f'recomplauncher.json: labels that do not name their disc sheet: {sheet_labels(inputs)}')
    m.update({
        'inputs': inputs,
        'prepare': {
            'program': ['setup/' + PKG['setup_exe']],
            'args': disc_args + ['--out', '{install}/game', '--cache', '{data}', '--launcher'],
            'label': f'Building {name} from your disc' + ('s' if int(PKG['discs']) > 1 else ''),
            'done': ['{install}/game/' + gexe],
            'options': [{
                'id': 'fast',
                'label': 'Fast setup',
                'note': 'For slower PCs: a quicker build without link-time optimisation; the game runs a little slower.',
                'args': ['--fast'],
                'os': ['windows'],
            }],
        },
        'start': {'program': ['game/' + gexe]},
        'saves': ['{install}/game/saves'],
        'config': [{'id': 'main', 'format': 'ini', 'file': [{'path': '{install}/game/' + PKG['ini_name']}]}],
        'settings': [
            {'id': 'preset', 'label': 'Mode', 'group': 'Game',
             'help': 'Original plays as on the Dreamcast; Enhanced is widescreen with modern controls.',
             'choices': [{'label': 'Original', 'set': {'preset': 'original'}},
                         {'label': 'Enhanced', 'set': {'preset': 'enhanced'}}],
             'defaults': {'preset': 'original'}},
            {'id': 'display_mode', 'label': 'Display mode', 'group': 'Video',
             'choices': [{'label': 'Window', 'set': {'display_mode': 'windowed'}},
                         {'label': 'Borderless fullscreen', 'set': {'display_mode': 'borderless'}},
                         {'label': 'Exclusive fullscreen', 'set': {'display_mode': 'exclusive'}}],
             'defaults': {'display_mode': 'windowed'}},
            {'id': 'aspect', 'label': 'Aspect ratio', 'group': 'Video',
             'choices': [{'label': 'Auto (your screen)', 'set': {'aspect': 'auto'}},
                         {'label': '4:3 (original)', 'set': {'aspect': '4:3'}},
                         {'label': '16:10', 'set': {'aspect': '16:10'}},
                         {'label': '16:9', 'set': {'aspect': '16:9'}},
                         {'label': '21:9', 'set': {'aspect': '21:9'}},
                         {'label': '32:9', 'set': {'aspect': '32:9'}}],
             'defaults': {'aspect': '4:3'}},
            {'id': 'vsync', 'label': 'VSync', 'group': 'Video',
             'choices': [{'label': 'Off', 'set': {'vsync': '0'}}, {'label': 'On', 'set': {'vsync': '1'}}],
             'defaults': {'vsync': '0'}},
            {'id': 'volume', 'label': 'Volume', 'group': 'Audio',
             'slider': {'key': 'volume', 'min': 0, 'max': 100, 'step': 5, 'format': '%g'},
             'defaults': {'volume': '100'}},
        ],
        'folders': {
            'saves': [{'path': '{install}/game/saves'}],
            'logs': [{'path': '{install}/game/logs'}],
            'game': [{'path': '{install}/game'}],
        },
        'actions': [
            {'id': 'open_saves', 'label': 'Open the saves folder', 'open': 'saves'},
            {'id': 'open_logs', 'label': 'Open the setup log', 'open': 'logs'},
        ],
        'exit_codes': {'0': 'ok', '2': f'{name} was started with options it does not accept.'},
        'system': {'windows': {'version': '10'}},
    })
    if a.no_fast:   # not gated: not offered
        del m['prepare']['options']
    return m


def find_set(setup_exe, given, want_id, total):
    """{n: (image, manifest)} for discs 1..total of a set: the images given,
    then the .gdi/.cue/.chd beside them and in the folders next to theirs (as
    setup finds them), each placed by its IP.BIN's GD-ROMn/m"""
    found, seen = {}, set()

    def consider(p):
        p = os.path.abspath(p)
        if p.lower() in seen:
            return
        seen.add(p.lower())
        r = subprocess.run([setup_exe, '--make-manifest', p], capture_output=True)
        if r.returncode != 0:
            return
        m = json.loads(r.stdout)
        dev = m['disc'].get('device', '')
        k = dev.find('GD-ROM')
        if (m['disc']['product'], m['disc']['version']) != want_id or k < 0:
            return
        n = int(dev[k + 6])
        found.setdefault(n, (p, m))

    def scan(d):
        for ext in ('.gdi', '.chd', '.cue'):
            for f in sorted(os.listdir(d)):
                if f.lower().endswith(ext) and os.path.isfile(os.path.join(d, f)):
                    consider(os.path.join(d, f))
    for p in given:
        consider(p)
    for p in given:
        d = os.path.dirname(os.path.abspath(p))
        for sub in [d] + sorted(os.path.join(os.path.dirname(d), x) for x in os.listdir(os.path.dirname(d))):
            if len(found) >= total:
                break
            if os.path.isdir(sub):
                scan(sub)
    missing = [n for n in range(1, total + 1) if n not in found]
    if missing:
        sys.exit(f'--disc: discs {missing} of {total} not found beside {given}')
    for n in range(1, total + 1):
        print(f'disc {n}: {found[n][0]} ({len(found[n][1]["files"])} files)')
    return found


def shipped_changelog():
    """the package's CHANGELOG.md for package.json "changelog": "trim" (D2):
    the game's own history, made from the repository's (tools/package_changelog.py)"""
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    import package_changelog
    text, _unused, broken, _pkg = package_changelog.build(PKG['game_id'])
    bad = [l for l in text.split('\n') if package_changelog.names_other(l)]
    if bad or broken:
        sys.exit(f'the shipped CHANGELOG.md still names another game or has a broken entry '
                 f'(python -I tools/package_changelog.py --game {PKG["game_id"]} --check)')
    return text


def release_notes(version):
    path = os.path.join(ROOT, 'CHANGELOG.md')
    try:
        text = shipped_changelog() if PKG.get('changelog') == 'trim' else open(path, encoding='utf-8').read()
    except OSError:
        return f'{PKG["name"]} {version}\n'
    parts = re.split(r'(?m)^## ', text)
    for p in parts[1:]:
        if p.split('\n', 1)[0].strip().lstrip('v').startswith(version.split('-')[0]):
            return '## ' + p
    return '## ' + parts[1] if len(parts) > 1 else text


def deny_scan(pkg, disc_hashes):
    """paths in the package that look game-derived; [] when clean"""
    bad = []
    for dp, dns, fns in os.walk(pkg):
        rel_dir = os.path.relpath(dp, pkg)
        for d in dns:
            if d.lower() in DENY_DIRS:
                bad.append((os.path.join(rel_dir, d), 'directory name'))
        for f in fns:
            p = os.path.join(dp, f)
            rel = os.path.relpath(p, pkg)
            low = f.lower()
            # the one object the runtime ships: the UTF-8 manifest resource
            # (runtime/src/utf8.rc), no code; checked to be only that
            if rel == MANIFEST_OBJ:
                if os.path.getsize(p) > 8192 or b'activeCodePage' not in open(p, 'rb').read():
                    bad.append((rel, 'not the UTF-8 manifest resource'))
                continue
            for pat in DENY_NAMES:
                if fnmatch.fnmatch(low, pat):
                    bad.append((rel, 'name ' + pat))
                    break
            size = os.path.getsize(p)
            # (the disc has empty and tiny files: those say nothing)
            if size >= 64 and size in disc_hashes and sha256(p) in disc_hashes[size]:
                bad.append((rel, 'a file of the disc'))
            if low.endswith(('.c', '.h', '.inc')) and size < 64 << 20:
                data = open(p, 'rb').read()
                for rx in DENY_TEXT:
                    if rx.search(data):
                        bad.append((rel, 'generated code: ' + rx.pattern.decode()))
                        break
                if low.endswith(('.c', '.h')) and size > 2 << 20:
                    bad.append((rel, 'a C file over 2 MB (generated?)'))
            if low.endswith(('.a', '.lib', '.exe', '.dll')):
                # translated game code: thousands of sub_8Cxxxxxx symbols (the
                # runtime itself names only the entry point) or the driver's objects
                data = open(p, 'rb').read()
                n = len(set(re.findall(rb'sub_8C[0-9A-F]{6}', data)))
                if n > 16:
                    bad.append((rel, f'{n} translated-function symbols'))
                for member in (b'funcs_0', b'arm7x_driver.c'):
                    if low.endswith(('.a', '.lib')) and member in data:
                        bad.append((rel, 'holds ' + member.decode()))
                        break
    return bad


# ---- the game's icon: made on the player's PC, never in the package or the repo
VMUICON_PAL, VMUICON_FRAME = 32, 512
VMUICON_LOAD = 0x8C010000
RT_ICON, RT_GROUP_ICON = 3, 14


def vmu_icon(boot):
    """the VMU save icon (palette + frame 0, 544 bytes) in a 1ST_READ.BIN, as
    tools/setup/vmuicon.c finds it: the one copy of b'ILLBLEED.SAV\\0' with
    the icon in front of it and a literal pool holding the palette's and the
    bitmap's addresses; None if there is not exactly one"""
    hits = []
    i = boot.find(b'ILLBLEED.SAV\0')
    while i >= 0:
        c = i - VMUICON_PAL - VMUICON_FRAME
        if c >= 0:
            pool = (VMUICON_LOAD + c).to_bytes(4, 'little') + (VMUICON_LOAD + c + VMUICON_PAL).to_bytes(4, 'little')
            j = boot.find(pool)
            while j >= 0 and j % 4:
                j = boot.find(pool, j + 1)
            frame = boot[c + VMUICON_PAL:i]
            colours = {b >> 4 for b in frame} | {b & 15 for b in frame}
            if j >= 0 and len(colours) >= 2 and any(boot[c:c + VMUICON_PAL]):
                hits.append(boot[c:i])
        i = boot.find(b'ILLBLEED.SAV\0', i + 1)
    return hits[0] if len(hits) == 1 else None


def ico_images(data):
    """the images of a .ico file (BMP or PNG entries)"""
    if len(data) < 6 or data[:4] != b'\0\0\1\0':
        return []
    n = int.from_bytes(data[4:6], 'little')
    out = []
    for k in range(n):
        e = data[6 + 16 * k:22 + 16 * k]
        if len(e) < 16:
            break
        size, off = int.from_bytes(e[8:12], 'little'), int.from_bytes(e[12:16], 'little')
        out.append(data[off:off + size])
    return out


def pe_resource_types(data):
    """the top-level resource types of a PE file (3 RT_ICON, 14 RT_GROUP_ICON,
    24 RT_MANIFEST); an empty set when it has none or is not a PE file"""
    try:
        if data[:2] != b'MZ':
            return set()
        pe = int.from_bytes(data[0x3c:0x40], 'little')
        if data[pe:pe + 4] != b'PE\0\0':
            return set()
        nsec = int.from_bytes(data[pe + 6:pe + 8], 'little')
        optsz = int.from_bytes(data[pe + 20:pe + 22], 'little')
        opt = pe + 24
        ddir = opt + (112 if data[opt:opt + 2] == b'\x0b\x02' else 96)
        rva = int.from_bytes(data[ddir + 16:ddir + 20], 'little')   # data directory 2: resources
        if not rva:
            return set()
        for k in range(nsec):
            s = opt + optsz + 40 * k
            vsize, vaddr, rawsize, rawptr = (int.from_bytes(data[s + 8 + 4 * m:s + 12 + 4 * m], 'little')
                                             for m in range(4))
            if vaddr <= rva < vaddr + max(vsize, rawsize):
                off = rawptr + rva - vaddr
                named = int.from_bytes(data[off + 12:off + 14], 'little')
                ids = int.from_bytes(data[off + 14:off + 16], 'little')
                out = set()
                for m in range(named + ids):
                    name = int.from_bytes(data[off + 16 + 8 * m:off + 20 + 8 * m], 'little')
                    if not name & 0x80000000:
                        out.add(name)
                return out
    except (IndexError, ValueError):
        pass
    return set()


# ---- reproducible builds: no two functions of the linked game share a name
# ld.lld 23's call-graph profile sort (on by default; the PGO profile feeds it)
# stores its order in a map keyed by symbol name, filled by walking a map keyed
# by heap address: of two functions with one name, a random one's place wins
# and both land there.  The exe then differs from link to link (measured: one
# pair of `grow` or `init`s moved, everything else identical).  So every
# function name must be unique; the mingw CRT's own twins (its printf core,
# built twice, not bitcode and not in the profile) are the one exception.
TWINS_ALLOWED_PREFIXES = ('__pformat_',)


def function_twins(data):
    """{name: count} of the functions (COFF symbol table: external or static,
    DTYPE_FUNCTION) that share a name; None without a symbol table"""
    if data[:2] != b'MZ':
        return None
    pe = int.from_bytes(data[0x3c:0x40], 'little')
    if data[pe:pe + 4] != b'PE\0\0':
        return None
    ptr = int.from_bytes(data[pe + 12:pe + 16], 'little')
    nsym = int.from_bytes(data[pe + 16:pe + 20], 'little')
    if not ptr or not nsym:
        return None
    strtab = ptr + 18 * nsym
    counts = {}
    i = 0
    while i < nsym:
        s = data[ptr + 18 * i:ptr + 18 * i + 18]
        if s[:4] == b'\0\0\0\0':
            off = strtab + int.from_bytes(s[4:8], 'little')
            name = data[off:data.index(b'\0', off)]
        else:
            name = s[:8].rstrip(b'\0')
        typ = int.from_bytes(s[14:16], 'little')
        cls, naux = s[16], s[17]
        # IMAGE_SYM_CLASS_EXTERNAL / STATIC, complex type DTYPE_FUNCTION
        if cls in (2, 3) and (typ >> 4) == 2 and not name.startswith(b'.'):
            n = name.decode('utf-8', 'replace')
            counts[n] = counts.get(n, 0) + 1
        i += 1 + naux
    return {n: c for n, c in sorted(counts.items()) if c > 1 and not n.startswith(TWINS_ALLOWED_PREFIXES)}


def icon_needles(boot, ico):
    """(bytes, what) for every form of the game's icon a file could hold: the
    raw VMU icon (palette + bitmap, and the bitmap alone) and every image of
    the .ico setup made from it (the reference install's)"""
    out = []
    raw = vmu_icon(boot) if boot else None
    if raw:
        out += [(raw, 'the VMU icon (palette + bitmap)'), (raw[VMUICON_PAL:], 'the VMU icon bitmap')]
    if ico:
        out.append((ico, 'the generated .ico'))
        for k, img in enumerate(ico_images(ico)):
            if len(img) >= 256:
                out.append((img, f'image {k} of the generated .ico'))
    return out


# .ico files allowed in the repository by exact path: the owner's own
# artwork, not game-derived (STILLBLEED.exe's icon, tools/setup/stub.rc).
# Still scanned for the game's icon like every other file; never packaged
# as a file (it is compiled into the stub), so deny_scan stays strict.
OWN_ICONS = {'tools/setup/setup.ico'}


def icon_scan(files, needles):
    """[(rel, why)] for files (rel, path) that are or hold the game's icon: an
    .ico (none is shipped or committed but OWN_ICONS), or any needle of
    icon_needles"""
    bad = []
    for rel, p in files:
        if rel.lower().endswith('.ico') and rel.replace('\\', '/') not in OWN_ICONS:
            bad.append((rel, 'an .ico file'))
        try:
            if os.path.getsize(p) > 256 << 20:
                continue
            data = open(p, 'rb').read()
        except OSError:
            continue
        for n, what in needles:
            if n in data:
                bad.append((rel, 'holds ' + what))
                break
    return bad


def tracked_files():
    """(rel, path) of every file in git (the working tree's copy)"""
    names = subprocess.run(['git', '-C', ROOT, 'ls-files', '-z'], capture_output=True,
                           check=True).stdout.decode('utf-8').split('\0')
    return [(n, os.path.join(ROOT, *n.split('/'))) for n in names if n and os.path.isfile(os.path.join(ROOT, *n.split('/')))]


def package_files(pkg):
    out = []
    for dp, dns, fns in os.walk(pkg):
        for f in fns:
            p = os.path.join(dp, f)
            out.append((os.path.relpath(p, pkg), p))
    return out


def verify_toolchain_url(src):
    """review round 2 N2, after the toolchain zip is uploaded: the URL
    compiled into the release's stillbleed-setup.exe (read from the exe, or
    from the release zip's setup/stillbleed-setup.exe) is downloaded and its
    SHA-256 compared with the pinned one.  A typo or a missing upload fails
    here instead of at every player's "Downloading the compiler".  A setup with
    a second address (tools/setup/setup.c k_toolchain_urls) has each checked; one
    that serves the zip is enough for players, so only all failing is a
    failure, and each failure is printed.  Returns an
    exit status (0 = the URL serves the pinned toolchain)."""
    if src.lower().endswith('.zip'):
        with zipfile.ZipFile(src) as z:
            names = [n for n in z.namelist() if re.search(r'/setup/[\w-]+-setup\.exe$', n.lower())]
            if len(names) != 1:
                return f'{src}: no single setup/*-setup.exe inside ({names})'
            exe = z.read(names[0])
    else:
        exe = open(src, 'rb').read()
    urls = sorted(set(re.findall(rb'https?://[\x21-\x7e]+?' + re.escape(TOOLCHAIN_ID.encode()) + rb'\.zip', exe)))
    if not urls:
        return f'{src}: no compiled-in toolchain URL ending in {TOOLCHAIN_ID}.zip'
    good = 0
    for u in urls:
        url = u.decode()
        print('compiled-in toolchain URL:', url)
        if b'example.invalid' in u:
            return 'the URL is still the placeholder (k_toolchain_urls in tools/setup/setup.c): not verifiable'
        h = hashlib.sha256()
        n = 0
        try:
            req = urllib.request.Request(url, headers={'User-Agent': 'release-check'})
            with urllib.request.urlopen(req, timeout=60) as r:
                for b in iter(lambda: r.read(1 << 20), b''):
                    h.update(b)
                    n += len(b)
        except Exception as e:
            print(f'  download failed: {e}')
            continue
        got = h.hexdigest()
        print(f'  downloaded {n} bytes, SHA-256 {got}')
        if got != TOOLCHAIN_SHA256:
            return f'{url} does not serve the pinned toolchain (expected SHA-256 {TOOLCHAIN_SHA256})'
        good += 1
    if not good:
        return 'no compiled-in address serves the toolchain'
    print('toolchain URL: PASS')
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--disc', required=True, action='append',
                    help="the developer's own disc image (read only); a game on several discs: disc 1's (the "
                         "others are found beside it), or --disc once per disc")
    ap.add_argument('--game', default='illbleed',
                    help='the game: illbleed (STILLBLEED), or a config/<game>/package.json (d2: Yuki no Hi)')
    ap.add_argument('--toolchain-zip', required=True,
                    help='the pinned llvm-mingw zip: unpacked here for the runtime build, and served to the '
                         'reference install over a local HTTP server')
    ap.add_argument('--version', default=git_version())
    ap.add_argument('--profile', help='an existing .profdata (else --train)')
    ap.add_argument('--train', action='store_true', help='train a new profile (tools/pgo_build.py, mingw)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'dist'))
    ap.add_argument('--work', default=os.path.join(ROOT, 'dist', 'work'))
    ap.add_argument('--python-zip')
    ap.add_argument('--jobs', type=int, default=3)
    ap.add_argument('--with-fast', action='store_true', help=argparse.SUPPRESS)   # the default since v0.7.17
    ap.add_argument('--no-fast', action='store_true',
                    help='skip the Fast setup (no LTO) reference build and its golden check; the launcher '
                         'manifest then offers no Fast setup option (review round 2 N2: an ungated variant '
                         'is not offered)')
    ap.add_argument('--repo', default=None,
                    help='owner/name for recomplauncher.json (default: the package\'s repo, STILLBLEED: '
                         'STILLBLEED_GITHUB_REPO, Recompost/STILLBLEED)')
    ap.add_argument('--keep-work', action='store_true')
    ap.add_argument('--allow-placeholders', action='store_true',
                    help='while the repository is unpublished: the toolchain URL, OWNER and "to be announced" '
                         'placeholders are WARN, not FAIL')
    ap.add_argument('--skip-prerelease', action='store_true',
                    help='testing the packager only: no prerelease check on the reference build (golden still runs)')
    ap.add_argument('--prerelease-in-gate', action='store_true',
                    help='for tools/gate.py only: the prerelease check runs once, on the gate\'s own install, whose '
                         'illbleed.exe the gate requires to be byte-identical to this reference build; not run here '
                         '(golden still runs). Not an ungated package.')
    ap.add_argument('--verify-toolchain-url', metavar='ZIP_OR_EXE',
                    help='after the toolchain upload: download the URL compiled into this release zip\'s (or this) '
                         'stillbleed-setup.exe and check its SHA-256; nothing else runs')
    if '--verify-toolchain-url' in sys.argv[1:]:
        for act in ap._actions:   # the other required options do not apply to this step
            act.required = False
    a = ap.parse_args()
    global PKG, RELEASE_FILES
    PKG = load_package(a.game)
    RELEASE_FILES = release_files(PKG)
    if a.repo is None:
        a.repo = PKG['repo']
    multi = int(PKG['discs']) > 1
    own_gate = bool(PKG['game_id'])   # the game's own release gate runs elsewhere (D2: d2_playtest_gate.py)
    version_file = os.path.join(ROOT, 'config', PKG['game_id'], 'VERSION') if own_gate else None
    if own_gate and not version_given(sys.argv[1:]):
        with open(version_file, encoding='utf-8') as f:
            a.version = f.read().strip()
    if a.verify_toolchain_url:
        sys.exit(verify_toolchain_url(a.verify_toolchain_url))
    if not a.disc or not a.toolchain_zip:
        ap.error('--disc and --toolchain-zip are required')
    discs_given = a.disc
    a.disc = a.disc[0]
    t0 = time.time()
    # the game's own gate (D2) runs the game's checks elsewhere; the tree
    # gate itself (a clean tree, the tag, the version) fails the build here
    # too (code review D2-2 N8: it only warned, and a dirty or untagged tree
    # was packaged under a commit id that lacked its edits)
    g = Gate(a.allow_placeholders)
    gate_tree(g, a.version, own_gate, version_file)
    g.report('tree')
    if sha256(a.toolchain_zip) != TOOLCHAIN_SHA256:
        sys.exit(f'{a.toolchain_zip} is not the pinned toolchain {TOOLCHAIN_ID}')
    rel_dir = os.path.join(os.path.abspath(a.out), a.version)
    check_release_dir(rel_dir)
    work = os.path.abspath(a.work)
    os.makedirs(work, exist_ok=True)
    a.toolchain = unpack_toolchain(os.path.abspath(a.toolchain_zip), work)
    if a.train:
        profile = train_profile(a, work)
    elif a.profile:
        profile = os.path.abspath(a.profile)
    else:
        sys.exit('--profile <file.profdata> or --train')
    check_profile(a.toolchain, profile)

    # review round 2 N2: a package built with a gate relaxed does not look
    # like a release: its name says so, and expected.json records the flags
    ungated = [f for f, on in (('--allow-placeholders', a.allow_placeholders),
                                ('--skip-prerelease', a.skip_prerelease)) if on]
    # review 3 R3-1: never the release name here.  tools/gate.py renames the
    # candidate (drops CANDIDATE_SUFFIX) only after its last step passed.
    name = f'STILLBLEED-v{a.version}-Windows-x64' + ('-UNGATED' if ungated else '') + CANDIDATE_SUFFIX
    if own_gate:   # gated by the game's own gate, not renamed afterwards
        name = release_zip_name(PKG, a.version) + ('-UNGATED' if ungated else '')
        ungated = ungated + ['own-gate']
    commit = subprocess.run(['git', '-C', ROOT, 'rev-parse', 'HEAD'], capture_output=True, text=True,
                            check=True).stdout.strip()
    stage = os.path.join(work, 'package')
    pkg = os.path.join(stage, PKG['dir'])   # the folder in the zip (the updater's game_zip_dir)
    if os.path.isdir(stage):
        shutil.rmtree(stage)
    setup = os.path.join(pkg, 'setup')
    os.makedirs(setup)

    # 1. runtime + installer exes
    bdir = os.path.join(work, 'build-rt')
    build_runtime(a, bdir, os.path.join(setup, 'runtime'), profile, commit)
    shutil.copy2(os.path.join(bdir, PKG['stub_exe']), pkg)
    shutil.copy2(os.path.join(bdir, PKG['setup_exe']), setup)

    # 2. translator (tracked files only), Python, profile, defaults, documents.
    # The translator is the runtime's (dc-runtime/recomp, a submodule since the
    # runtime split) or this repository's own recomp/; the config is the
    # game's: config/*.txt (Illbleed) or config/<game>/*.txt
    tr = os.path.join(setup, 'translator')
    tracked = []
    rt_root = os.path.join(ROOT, 'dc-runtime')
    for base_dir, paths in ((ROOT, ['recomp', 'config']), (rt_root, ['recomp'])):
        if not os.path.isdir(os.path.join(base_dir, paths[0])) and paths == ['recomp']:
            continue
        out = subprocess.run(['git', '-C', base_dir, 'ls-files', '-z', '--'] + paths, capture_output=True,
                             check=True).stdout.decode('utf-8').split('\0')
        tracked += [(base_dir, t) for t in out if t]
    cfg_sub = PKG['config']
    for src_root, rel in sorted(tracked, key=lambda x: x[1]):
        base = os.path.basename(rel)
        if rel.startswith('recomp/') and base in ('explore.py', 'find_code_pointers.py'):
            continue
        if rel.startswith('config/'):
            sub = rel[len('config/'):]
            want = (cfg_sub + '/' + base) if cfg_sub else base
            if not base.endswith('.txt') or sub != want:
                continue
        dst = os.path.join(tr, *rel.split('/'))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(os.path.join(src_root, *rel.split('/')), dst)
    with open(os.path.join(setup, 'bootcheck.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(bootcheck_script())
    with zipfile.ZipFile(python_zip(a, work)) as z:
        z.extractall(os.path.join(setup, 'python'))
    shutil.copy2(profile, os.path.join(setup, 'game.profdata'))
    os.makedirs(os.path.join(setup, 'defaults'))
    with open(os.path.join(setup, 'defaults', PKG['ini_name']), 'w', newline='\r\n') as f:
        f.write(DEFAULT_INI.format(name=PKG['name']))
    own_docs = {'README.md': PKG.get('readme'), 'DISCLAIMER.md': PKG.get('disclaimer'),
                'THIRD_PARTY_NOTICES.md': PKG.get('notices')}
    for f in ('LICENSE', 'THIRD_PARTY_NOTICES.md', 'DISCLAIMER.md', 'README.md', 'CHANGELOG.md'):
        # the package's own README and DISCLAIMER (the descriptor's "readme" and
        # "disclaimer", D2: config/d2/; setup's first screen shows DISCLAIMER.md)
        src = os.path.join(ROOT, *own_docs[f].split('/')) if own_docs.get(f) else os.path.join(ROOT, f)
        if f == 'CHANGELOG.md' and PKG.get('changelog') == 'trim':
            # the game's own history only (tools/package_changelog.py; the
            # repository's CHANGELOG.md stays as written)
            with open(os.path.join(pkg, f), 'w', encoding='utf-8', newline='\n') as fh:
                fh.write(shipped_changelog())
            continue
        shutil.copy2(src, os.path.join(pkg, f))
    with open(os.path.join(pkg, 'recomplauncher.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(launcher_manifest(a), f, indent=2)
        f.write('\n')

    # 3. expected.json: the disc manifest, then the reference build
    setup_exe = os.path.join(setup, PKG['setup_exe'])
    want_id = (PKG['disc']['product'], PKG['disc']['version'])
    if multi:
        set_man = find_set(setup_exe, discs_given, want_id, int(PKG['discs']))
        a.disc = set_man[1][0]
        man = set_man[1][1]
    else:
        man = json.loads(subprocess.run([setup_exe, '--make-manifest', a.disc],
                                        capture_output=True, check=True).stdout)
    if (man['disc']['product'], man['disc']['version']) != want_id:
        sys.exit(f"--disc is {man['disc']}, not {PKG['game']} {PKG['disc_desc']}")
    expected = {
        'format': 1,
        'version': a.version,
        'commit': commit,   # review 3 R3-5: a moved tag cannot give two packages one identity
        'disc': {k: man['disc'][k] for k in ('product', 'version', 'date', 'title')},
        'toolchain': {'id': TOOLCHAIN_ID, 'sha256': TOOLCHAIN_SHA256},
        'exe_sha256': {},
        'boot_check': {'vblank': BOOT_VBLANK, 'script': 'bootcheck.txt'},
        'release_gate': {'ungated': ungated, 'fast_gated': not a.no_fast},
        'files': man['files'],
    }
    if PKG['game_id']:
        expected['game'] = PKG['game']
        if PKG['config']:
            expected['config'] = PKG['config']
        if PKG['sound_driver']:
            expected['sound_driver'] = PKG['sound_driver']
        expected['boot_check'].update(PKG.get('boot_check') or {})
        # the golden route's settings (tools/golden.py GAMES): the scene fast-forward off
        expected['boot_check'].setdefault('env', {'ILLBLEED_CUTSCENE_FAST_FORWARD': '0'})
    if multi:
        expected['disc']['device'] = man['disc']['device'][man['disc']['device'].find('GD-ROM'):]
        expected['set'] = [{'number': n, 'device': set_man[n][1]['disc']['device'][set_man[n][1]['disc']['device'].find('GD-ROM'):],
                            'files': set_man[n][1]['files']} for n in range(2, int(PKG['discs']) + 1)]
    exp_path = os.path.join(setup, 'expected.json')

    def write_expected():
        with open(exp_path, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(expected, f, indent=1)
            f.write('\n')
    write_expected()
    ref_cache = os.path.join(work, 'ref-cache')
    # the compiler comes over HTTP into an empty cache, as on a player's PC
    shutil.rmtree(os.path.join(ref_cache, 'toolchain'), ignore_errors=True)
    server = ZipServer(a.toolchain_zip)
    display_test = os.path.join(bdir, 'test_display.exe')
    needles = private_needles(work, [set_man[n][0] for n in sorted(set_man)] + list(discs_given) if multi else a.disc)
    try:
        for mode in (['lto'] if a.no_fast else ['lto', 'fast']):
            ref_out = os.path.join(work, 'ref-game-' + mode)
            if os.path.isdir(ref_out):
                shutil.rmtree(ref_out)
            cmd = [setup_exe] + [x for n in sorted(set_man if multi else {1: (a.disc,)})
                                 for x in ('--disc', (set_man[n][0] if multi else a.disc))] + ['--out', ref_out, '--cache',
                   ref_cache, '--toolchain-url', server.url, '--record-reference', '--jobs', str(a.jobs),
                   # the fast build reuses the cache; never a question (stdout is this console)
                   '--keep-cache'] + \
                (['--fast'] if mode == 'fast' else []) + \
                (['--disc-in-place'] if mode == 'fast' else ['--install-data'])
            # Both ways the player's game reads its disc are gated here: the
            # lto reference build boots from the installed game data (the
            # default), the fast one from the image read in place, and their
            # boot-check hashes must be equal (below).  With --no-fast only
            # the default runs; tools/gate.py's own install covers it too.
            run(cmd)
            b = json.load(open(os.path.join(ref_out, 'build.json'), encoding='utf-8'))
            if mode == 'lto' and 'downloading ' + server.url not in open(os.path.join(ref_out, 'logs', 'setup.log'),
                                                                         encoding='utf-8', errors='replace').read():
                sys.exit('the reference install did not download the compiler: the download path was not tested')
            expected['exe_sha256'][f'{TOOLCHAIN_ID}/{mode}'] = b['exe_sha256']
            if 'hash' in expected['boot_check'] and expected['boot_check']['hash'] != b['boot_check']:
                sys.exit(f"the {mode} build's boot hash differs from the lto build's: {b['boot_check']}")
            expected['boot_check']['hash'] = b['boot_check']
            write_expected()
            # B4: the binary players get must pass the goldens (and, for the
            # default build, the prerelease check) before it becomes the reference
            if not own_gate:   # the game's own gate checks its builds (D2: d2_playtest_gate.py)
                check_reference(os.path.join(ref_out, PKG['game_exe']), work,
                                None if (mode != 'lto' or a.skip_prerelease or a.prerelease_in_gate) else display_test,
                                mode)
            # N6: the archives' bitcode hides string constants from a byte
            # scan, so the linked game (what every player's exe holds) is
            # scanned for this machine's paths and the placeholders too
            exe_bytes = open(os.path.join(ref_out, PKG['game_exe']), 'rb').read()
            scan_bytes(g, f'reference {PKG["game_exe"]} ({mode})', exe_bytes, needles)
            # review 4 A-8: the version line of every bug report names the commit
            if not commit_in_exe(exe_bytes, commit):
                sys.exit(f'the reference illbleed.exe ({mode}) does not hold "commit {commit[:10]}": the build '
                         'does not record the commit it was made from')
            # the game's icon, made from the disc by setup (the player's
            # build gets it the same way; the package never holds it)
            rtypes = pe_resource_types(exe_bytes)
            if own_gate and not {RT_ICON, RT_GROUP_ICON} <= rtypes:
                # D2: setup's icon finder (vmuicon.c) knows Illbleed's save
                # icon only; the game sets D2's own at start-up from the boot file
                print(f'NOTE  reference {PKG["game_exe"]} ({mode}): no embedded icon (the game sets its own at start)')
            elif not {RT_ICON, RT_GROUP_ICON} <= rtypes:
                sys.exit(f'the reference illbleed.exe ({mode}) has no icon resource (resource types {sorted(rtypes)}): '
                         'setup did not embed the game\'s icon from the disc (see its logs\\setup.log, "icon:")')
            print(f'reference illbleed.exe ({mode}): the game\'s icon is embedded (RT_GROUP_ICON)')
            # every player's build must give these very bytes (setup and
            # tools/gate.py compare): no function name twice in the exe
            twins = function_twins(exe_bytes)
            if twins is None:
                sys.exit(f'the reference illbleed.exe ({mode}) has no symbol table: the reproducibility check '
                         '(no two functions with one name) cannot run')
            if twins:
                sys.exit(f'the reference illbleed.exe ({mode}) has functions that share a name: '
                         + ', '.join(f'{n} x{c}' for n, c in twins.items())
                         + '. ld.lld 23 then places them by heap address and players\' builds differ from the '
                         'official SHA-256: give each a unique name (docs/DEVELOPING.md "Reproducible builds")')
            print(f'reference illbleed.exe ({mode}): SHA-256 {b["exe_sha256"]}, no function name twice '
                  '(reproducible)')
            shutil.rmtree(ref_out)
    finally:
        server.close()

    # the release's own top-level names (review 8 F-1): STILLBLEED.exe's
    # installer copies, lists, swaps and uninstalls only these, never a
    # player's file kept beside them (tools/setup/install.h INST_PKG_LIST)
    top = sorted(os.listdir(pkg))
    if set(top) & {'game', 'update', 'cache', PKG['install_manifest']}:
        sys.exit(f'the package has a name setup makes in an install folder: {top}')
    with open(os.path.join(setup, 'package-files.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# {PKG["name"]}: the release\'s top-level files and folders (the installer\'s list)\n')
        f.write(''.join(n + '\n' for n in top))

    # 4. deny-list scan
    disc_hashes = {}
    for f in man['files'] + [x for s in expected.get('set', []) for x in s['files']]:
        disc_hashes.setdefault(f['size'], set()).add(f['sha256'])
    bad = deny_scan(pkg, disc_hashes)
    if bad:
        for rel, why in bad:
            print(f'DENY {rel}: {why}')
        sys.exit(f'{len(bad)} game-derived file(s) in the package: not packaged')
    print('deny-list scan: clean')
    # the game's icon (its raw VMU bytes from the disc's boot file, and the
    # .ico the reference install made): in no packaged file, in no file of
    # the repository
    def read_or_none(p):
        try:
            return open(p, 'rb').read()
        except OSError:
            return None
    ineedles = icon_needles(read_or_none(os.path.join(ref_cache, 'work', '1ST_READ.BIN')),
                            read_or_none(os.path.join(ref_cache, 'work', 'icon', 'illbleed.ico')))
    if len(ineedles) < 4 and own_gate:
        print('NOTE  icon scan: no game icon to look for (setup made none for this game); the deny-list scan stands')
    elif len(ineedles) < 4:
        sys.exit('the icon scan has nothing to look for: the reference install\'s work\\1ST_READ.BIN or '
                 'work\\icon\\illbleed.ico is missing or has no icon')
    bad = icon_scan(package_files(pkg), ineedles) + [('repository: ' + r, w) for r, w in
                                                     icon_scan(tracked_files(), ineedles)]
    if bad:
        for rel, why in bad:
            print(f'DENY {rel}: {why}')
        sys.exit(f'{len(bad)} file(s) with the game\'s icon in the package or the repository: not packaged')
    print(f'icon scan: clean (package and repository; {len(ineedles)} forms of the icon)')
    gate_package(g, pkg, needles)
    g.report('package')
    if a.skip_prerelease:
        print('WARN  --skip-prerelease: the reference build was not prerelease-checked; not a release')
    elif a.prerelease_in_gate:
        print('NOTE  --prerelease-in-gate: the prerelease check runs in tools/gate.py on its install, which must be '
              'byte-identical to this reference build')
    if ungated:
        print(f'WARN  ungated package ({", ".join(ungated)}): named {name}.zip; not a release')

    # 5. zip, sums, notes
    clean_release_dir(rel_dir)
    os.makedirs(rel_dir, exist_ok=True)
    zpath = os.path.join(rel_dir, name + '.zip')
    files = []
    for dp, dns, fns in os.walk(pkg):
        dns.sort()
        for f in sorted(fns):
            files.append(os.path.join(dp, f))
    sums = []
    with zipfile.ZipFile(zpath + '.part', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in files:
            arc = os.path.relpath(p, stage).replace('\\', '/')
            zi = zipfile.ZipInfo(arc, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            with open(p, 'rb') as fh:
                z.writestr(zi, fh.read())
            sums.append((sha256(p), arc))
    os.replace(zpath + '.part', zpath)
    with open(os.path.join(rel_dir, name + '.files.sha256'), 'w', newline='\n') as f:
        for h, arc in sums:
            f.write(f'{h}  {arc}\n')
    shutil.copy2(os.path.join(pkg, 'recomplauncher.json'), rel_dir)
    with open(os.path.join(rel_dir, 'release-notes.md'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(release_notes(a.version))
        # the reproducible build: what setup builds from the player's disc
        lto = expected['exe_sha256'].get(f'{TOOLCHAIN_ID}/lto')
        if lto:
            f.write(f'\n### The game setup builds\n\nInstalled from a verified disc, `game\\{PKG["game_exe"]}` is byte-identical '
                    'on every PC. Setup checks it and says "Your build matches the official build exactly".\n\n'
                    f'- SHA-256 (default setup): `{lto}`\n')
            fast = expected['exe_sha256'].get(f'{TOOLCHAIN_ID}/fast')
            if fast:
                f.write(f'- SHA-256 (Fast setup): `{fast}`\n')
    assets = sorted(x for x in os.listdir(rel_dir) if x != 'SHA256SUMS.txt')
    with open(os.path.join(rel_dir, 'SHA256SUMS.txt'), 'w', newline='\n') as f:
        for x in assets:
            f.write(f'{sha256(os.path.join(rel_dir, x))}  {x}\n')
    size = os.path.getsize(zpath)
    unpacked = sum(os.path.getsize(p) for p in files)
    print(f'{zpath}: {size / 1e6:.1f} MB ({unpacked / 1e6:.1f} MB unpacked, {len(files)} files) in {time.time() - t0:.0f} s')
    print('exe SHA-256:', json.dumps(expected['exe_sha256']))
    print('boot check:', expected['boot_check'].get('hash'))
    if not a.keep_work:
        for d in ('ref-cache', 'package'):
            shutil.rmtree(os.path.join(work, d), ignore_errors=True)


if __name__ == '__main__':
    main()
