#!/usr/bin/env python3
"""Profile-guided + ThinLTO build of the game, with clang-cl or llvm-mingw.

  python -I tools/pgo_build.py --gen <generated C dir> [--out build-pgo] [--work build-pgo-train]
                               [--toolchain clang-cl|mingw] [--mingw <llvm-mingw dir>]
                               [--profile <file.profdata>] [--no-lto] [--seconds 30] [--jobs 6]
                               [--train-disc <installed data\illbleed.sbd> [--train-state <state>]...]
  python -I tools/pgo_build.py --game d2 --gen <D2's generated C> --toolchain mingw --mingw <llvm-mingw dir>
                               --train-card <a VMU image with a D2 save> [--out build-d2-pgo] [--work build-d2-pgo-train]
                               [--train-aspect 16:9] [--profile <d2.profdata>]
                               [--train-replay <report folder>]... [--train-state <state>[,SECONDS]]...
                               [--train-swap-state <state>]

--game d2 (D2's release build): configures with GAME=d2 and the D2 sound
driver (extracted/files/DOLPHIN.DRV), and trains on the play-test gate's
routes: tools/d2_playtest_gate.py runs the instrumented exe (golden route,
card load, outdoor fight, cutscene fast-forward, movie skip; real time,
headless, null audio, --train-aspect, default 16:9 as most players play),
its verdict ignored (the instrumented exe is slower) but every run must have
written a profile.  The card (--train-card, or D2_GATE_CARD) is only read.
The gate is all disc 1; discs 2-4 come from --train-replay (a player's bug
report replayed in real time with its settings), --train-state (steady play
at 16:9 x3) and --train-swap-state (the disc change 1 -> 2, unpaced), each a
copy, each run required to finish (train_d2_extra; docs/DEVELOPING.md lists
the release profile's routes).
The merged profile is <work>/d2.profdata.  Profiles come from running the
game: like the generated C they stay out of git (.gitignore *.profdata,
*.profraw; keep them beside your build folders).

clang-cl: run from a Visual Studio x64 developer environment with the LLVM
tools (clang-cl, lld-link, llvm-profdata) on PATH.  mingw: --mingw names an
llvm-mingw directory (or $LLVM_MINGW); the build then sees only that
toolchain, CMake, Ninja and Python (no Visual Studio, no Windows SDK).

1. Configures <work> with ILLBLEED_PGO=GEN and builds an instrumented exe.
2. Trains it: the golden boot_to_gameplay route (FAST), then each
   tools/perf_check.py scene in real time (steady play at 16:9 x3), every
   run writing a raw profile (LLVM_PROFILE_FILE).  With --train-disc, also
   the player's path: that image (an installed game's .sbd: the data file
   and its CRC) with the Enhanced options (fast loading, sharp HUD, ...),
   headless in real time: boot to attraction 1, then --seconds of steady
   play from each --train-state.  Retrain when hot runtime code changes
   (the disc path, pacing, the display's per-vblank work).
3. Merges them with llvm-profdata into <work>/illbleed.profdata, leaving
   out the records in DROP_RECORDS.
4. Configures <out> with ILLBLEED_PGO=<profdata> (and ILLBLEED_LTO=ON unless
   --no-lto) and builds it.
--profile <file> skips 1-3 and builds with an existing merged profile (for
example one shipped with a release: profiles name functions, not addresses,
so one from either toolchain fits the same generated C).

The optimiser only changes code layout, inlining and register use; the FP
flags stay as for every build, so guest state must match an ordinary build
(check with tools/golden.py and tools/perf_check.py on the result).
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
JOBS = 6
# Profile records left out of the merge (regexes for --no-function).  With
# pvr_ta.c:ta_f32's record the Queen Worm fight ran 0.43 ms slower (work p50)
# than with no record for it (v0.7.29 retrain; see timing.md).
DROP_RECORDS = [r'pvr_ta\.c:ta_f32']


def run(cmd, **kw):
    print('+', ' '.join(cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


class Toolchain:
    """compiler options for CMake, the build environment, llvm-profdata"""

    def __init__(self, kind, mingw_dir):
        self.kind = kind
        if kind == 'clang-cl':
            self.env = dict(os.environ)
            self.cmake = ['-DCMAKE_C_COMPILER=clang-cl']
            self.lto = ['-DILLBLEED_LTO=ON', '-DCMAKE_LINKER=lld-link']
            self.profdata = shutil.which('llvm-profdata') or 'llvm-profdata'
            return
        if not mingw_dir or not os.path.isdir(os.path.join(mingw_dir, 'bin')):
            sys.exit('--toolchain mingw needs --mingw <llvm-mingw directory> (or LLVM_MINGW)')
        bindir = os.path.join(os.path.abspath(mingw_dir), 'bin')
        # only the portable toolchain: no Visual Studio / Windows SDK environment
        env = {k: v for k, v in os.environ.items()
               if k.upper() not in ('INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR', 'WINDOWSSDKDIR', 'CC', 'CXX')}
        sysroot = os.environ.get('SystemRoot', r'C:\Windows')
        tools = [os.path.dirname(p) for p in (shutil.which('cmake'), shutil.which('ninja'), sys.executable) if p]
        env['PATH'] = os.pathsep.join([bindir] + tools + [os.path.join(sysroot, 'System32'), sysroot])
        self.env = env
        exe = '.exe' if os.name == 'nt' else ''
        self.cmake = ['-DCMAKE_C_COMPILER=' + os.path.join(bindir, 'x86_64-w64-mingw32-clang' + exe).replace('\\', '/'),
                      '-DCMAKE_CXX_COMPILER=' + os.path.join(bindir, 'x86_64-w64-mingw32-clang++' + exe).replace('\\', '/'),
                      '-DCMAKE_RC_COMPILER=' + os.path.join(bindir, 'x86_64-w64-mingw32-windres' + exe).replace('\\', '/'),
                      '-DILLBLEED_PYTHON=' + sys.executable.replace('\\', '/')]
        self.lto = ['-DILLBLEED_LTO=ON']
        self.profdata = os.path.join(bindir, 'llvm-profdata' + exe)


def configure_build(tc, bdir, gen, extra):
    if not os.path.exists(os.path.join(bdir, 'build.ninja')):
        run(['cmake', '-S', ROOT, '-B', bdir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DGEN_DIR=' + gen]
            + tc.cmake + extra, env=tc.env)
    else:
        run(['cmake', bdir] + extra, env=tc.env)
    run(['cmake', '--build', bdir, '-j%d' % JOBS, '--target', 'illbleed'], env=tc.env)


# The Enhanced preset's options (settings.c k_presets) at a fixed scale, as
# most players run: --train-disc / --train-state runs use them, so fast
# loading, the sharp HUD, the right-stick camera, the item list's heading
# jump and the spot hints are in the profile too.  The aspect is fixed at
# 16:9, not the preset's Auto (since v0.7.27): headless, Auto takes the
# primary display's mode (pvr_display.c display_aspect_auto_now), so the
# training would differ from machine to machine; on the usual 16:9 monitor
# Auto resolves to 16:9 anyway and runs the same widescreen code.
ENHANCED_INI = '''aspect = 16:9
scale = 3
aa = msaa4
texture_filter = game
hud_filter = sharp
smooth_textures = 1
fast_loading = 1
freecam = 1
freecam_mode = hold
freecam_speed = 100
freecam_follow_delay = 0
cam3p_invert_x = 0
cam3p_invert_y = 0
cam1p_invert_x = 0
cam1p_invert_y = 1
cam1p_freelook = 1
run_full_tilt = 1
menu_heading_jump = 1
spot_hints = subtle
'''

# steady play from a state: the stick round a square, turning the camera
STATE_WALK = ('+0 - 120 y=-1\n+0 - 90 x=1 mouse=12,0\n+0 - 120 y=1\n+0 - 90 x=-1 mouse=-12,0\n'
              '+0 - 60 x=0.7 y=-0.7\n+0 - 60 x=-0.7 y=0.7\n')


def train_player(exe, env, work, disc, states, seconds):
    """Training on the player's path: the disc as installed (.sbd: the data
    file and its CRC) with the Enhanced options, headless, real time: boot
    to attraction 1 (the attraction load with fast loading), then steady play
    from each state for `seconds`."""
    pw = os.path.join(work, 'player')
    shutil.rmtree(pw, ignore_errors=True)
    os.makedirs(pw)
    ini = os.path.join(pw, 'train.ini')
    with open(ini, 'w') as f:
        f.write(ENHANCED_INI)
    base = {k: v for k, v in env.items() if not k.startswith('ILLBLEED_')}
    base.update({'ILLBLEED_WINDOW': '0', 'ILLBLEED_AUDIO': 'null', 'ILLBLEED_RTC': '1000000000',
                 'ILLBLEED_GDI': os.path.abspath(disc), 'ILLBLEED_VMU': os.path.join(pw, 'vmu.bin')})
    game = os.path.join('extracted', 'files', '1ST_READ.BIN')
    runs = [('boot', os.path.join(ROOT, 'tools', 'input_scripts', 'boot_to_attraction1.txt'), None, 900)]
    runs += [(f'state{i}', None, os.path.abspath(s), 3 * seconds + 120) for i, s in enumerate(states)]
    for name, route, state, timeout in runs:
        script = os.path.join(pw, name + '.txt')
        e = dict(base, ILLBLEED_INI=shutil.copy(ini, os.path.join(pw, name + '.ini')), ILLBLEED_INPUT_SCRIPT=script)
        with open(script, 'w') as f:
            if state:
                e['ILLBLEED_LOADSTATE'] = state
                e['ILLBLEED_EXIT_AFTER_VBLANKS'] = str(int(60 + seconds * 59.94))
                f.write('+0 - 1\n' + STATE_WALK * (int(seconds * 59.94) // 540 + 2))
            else:
                f.write(f'include {route}\n+60 - 1\nwait 60\nexit\n')
        print(f'+ train {name}: {exe} ({disc}{", " + state if state else ""})', flush=True)
        with open(os.path.join(pw, name + '.log'), 'w') as err:
            try:
                rc = subprocess.run([exe, game], cwd=ROOT, env=e, stdout=subprocess.DEVNULL, stderr=err,
                                    timeout=timeout).returncode
            except subprocess.TimeoutExpired:
                sys.exit(f'training run {name} timed out ({timeout} s): see {err.name}')
        if rc != 0:
            sys.exit(f'training run {name} failed (exit {rc}): see {err.name}')
        with open(err.name, errors='replace') as f:
            log = f.read()
        if state and '[savestate] loaded:' not in log:
            sys.exit(f'training run {name}: the state did not load into this build: see {err.name}')
        if 'script failed' in log or 'script stopped' in log:
            sys.exit(f'training run {name}: the input script failed: see {err.name}')


def game_args(game):
    """CMake arguments for the game (D2: GAME=d2 and its sound driver)"""
    if game != 'd2':
        return []
    drv = os.path.join(ROOT, 'extracted', 'files', 'DOLPHIN.DRV').replace('\\', '/')
    return ['-DGAME=d2', '-DARM7_DRIVER=' + drv]


def d2_headless(env, wd, ini_text=''):
    """a D2 training run's environment: headless, null audio, a scratch ini and
    card in its own folder"""
    ini = os.path.join(wd, 'scratch.ini')
    with open(ini, 'w') as f:
        f.write(ini_text)
    e = {k: v for k, v in env.items() if not k.startswith('ILLBLEED_') or k == 'ILLBLEED_GDI'}
    if 'ILLBLEED_GDI' not in e:
        # the disc set as the other D2 tools find it (extracted/disc_image.txt)
        txt = os.path.join(ROOT, 'extracted', 'disc_image.txt')
        if os.path.exists(txt):
            with open(txt, encoding='utf-8-sig') as f:
                line = f.readline().strip()
            if line:
                e['ILLBLEED_GDI'] = line if os.path.isabs(line) else os.path.join(ROOT, 'extracted', line)
    e.update({'ILLBLEED_WINDOW': '0', 'ILLBLEED_AUDIO': 'null', 'ILLBLEED_HOST_INPUT': '0', 'ILLBLEED_INI': ini,
              'ILLBLEED_LOG_LIMIT': '0', 'ILLBLEED_SAVESTATE_DIR': wd, 'ILLBLEED_VMU': os.path.join(wd, 'vmu.bin'),
              'ILLBLEED_BUGREPORT_DIR': os.path.join(wd, 'reports')})
    return e


def d2_run(exe, name, e, wd, timeout):
    with open(os.path.join(wd, name + '.log'), 'w', encoding='utf-8', errors='replace') as err:
        try:
            rc = subprocess.run([exe, os.path.join(ROOT, 'extracted', 'files', '1ST_READ.BIN')], cwd=wd, env=e,
                                stdout=subprocess.DEVNULL, stderr=err, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            sys.exit(f'training run {name} timed out ({timeout} s): see {err.name}')
    with open(err.name, encoding='utf-8', errors='replace') as f:
        return rc, f.read()


def train_d2_extra(exe, env, work, replays, states, swap_state, default_seconds):
    """D2 beyond disc 1 (the gate's routes are all on disc 1): real-time replays
    of bug-report folders (a COPY of replay-base.ilbstate, replay.txt,
    settings.txt and system.txt; the player's input, settings and aspect; each
    must reach the report in step), steady play from save
    states (16:9 x3, the stick round a square), and the story's disc change
    1 -> 2 (tools/input_scripts/d2_disc_change_12.txt from swap_state, the
    state of test d2_disc_change_12, unpaced).  Every input is only read."""
    ew = os.path.join(work, 'extra')
    shutil.rmtree(ew, ignore_errors=True)
    os.makedirs(ew)
    n = 0
    for i, rep in enumerate(replays):
        name = f'replay{i}-{os.path.basename(os.path.normpath(rep))}'
        wd = os.path.join(ew, name)
        rd = os.path.join(wd, 'report')
        os.makedirs(rd)
        base = next((f for f in ('replay-base.ynhstate', 'replay-base.ilbstate')   # D2's name, its earlier one
                     if os.path.isfile(os.path.join(rep, f))), 'replay-base.ilbstate')
        for f in (base, 'replay.txt', 'settings.txt'):
            shutil.copyfile(os.path.join(rep, f), os.path.join(rd, f))
        # system.txt: an older tape's aspect (one without an "aspect" line;
        # replay.c), else it replays at this display's (code review D2-3 #7)
        if os.path.isfile(os.path.join(rep, 'system.txt')):
            shutil.copyfile(os.path.join(rep, 'system.txt'), os.path.join(rd, 'system.txt'))
        e = d2_headless(env, wd)
        e.update({'ILLBLEED_REPLAY': rd, 'ILLBLEED_REPLAY_EXIT': '1'})
        print(f'+ train {name}: {exe} ({rep})', flush=True)
        rc, log = d2_run(exe, name, e, wd, 1800)
        if "[replay] reached the report's vblank" not in log:
            sys.exit(f'training run {name} did not reach the report (exit {rc}): see {wd}')
        if rc != 0 or 'in step to the end' not in log:
            # out of step (exit 4): the game took another path than the player's,
            # so the profile would train on play nobody had
            sys.exit(f'training run {name} reached the report out of step (exit {rc}): see {wd}')
        n += 1
    for i, spec in enumerate(states):
        # STATE or STATE,SECONDS
        st, _, sec = spec.rpartition(',') if spec.rpartition(',')[2].isdigit() else (spec, '', '')
        seconds = int(sec) if sec else default_seconds
        name = f'state{i}-{os.path.splitext(os.path.basename(st))[0]}'
        wd = os.path.join(ew, name)
        os.makedirs(wd)
        sp = shutil.copyfile(st, os.path.join(wd, 'start.ilbstate'))
        script = os.path.join(wd, 'walk.txt')
        with open(script, 'w') as f:
            f.write('+0 - 1\n' + STATE_WALK * (int(seconds * 59.94) // 540 + 2))
        e = d2_headless(env, wd, 'aspect = 16:9\nscale = 3\n')
        e.update({'ILLBLEED_LOADSTATE': sp, 'ILLBLEED_INPUT_SCRIPT': script, 'ILLBLEED_RTC': '1000000000',
                  'ILLBLEED_EXIT_AFTER_VBLANKS': str(int(60 + seconds * 59.94))})
        print(f'+ train {name}: {exe} ({st})', flush=True)
        rc, log = d2_run(exe, name, e, wd, 4 * seconds + 300)
        if rc != 0 or '[savestate] loaded:' not in log or 'script failed' in log:
            sys.exit(f'training run {name} failed (exit {rc}) or its state did not load: see {wd}')
        n += 1
    if swap_state:
        wd = os.path.join(ew, 'disc_change_12')
        e = dict(env, D2_PGO_SWAP_STATE=os.path.abspath(swap_state))
        cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'd2_route_check.py'), '--exe', exe,
               '--script', os.path.join(ROOT, 'tools', 'input_scripts', 'd2_disc_change_12.txt'),
               '--state-env', 'D2_PGO_SWAP_STATE', '--keep', wd, '--timeout', '2400',
               '--expect', 'tray closed with disc 2', '--expect', 'control on disc 2']
        print('+', ' '.join(cmd), flush=True)
        if subprocess.run(cmd, env=e, cwd=ROOT).returncode != 0:
            sys.exit(f'training run disc_change_12 failed: see {wd}')
        n += 1
    return n


def train_d2(tc, gen, work, card, aspect, replays=(), states=(), swap_state=None, seconds=45):
    """D2: the play-test gate's routes on the instrumented exe (tools/d2_playtest_gate.py),
    then the routes on discs 2-4 (train_d2_extra)"""
    configure_build(tc, work, gen, ['-DILLBLEED_PGO=GEN'] + game_args('d2'))
    exe = os.path.join(work, 'illbleed.exe')
    raw = os.path.join(work, 'profraw')
    shutil.rmtree(raw, ignore_errors=True)
    os.makedirs(raw)
    env = dict(os.environ, LLVM_PROFILE_FILE=os.path.join(raw, 'run-%p.profraw'))
    gw = os.path.join(work, 'gate')
    shutil.rmtree(gw, ignore_errors=True)
    cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'd2_playtest_gate.py'), '--exe', exe, '--card', card,
           '--audio', 'null', '--work', gw]
    if aspect:
        cmd += ['--aspect', aspect]
    print('+', ' '.join(cmd), flush=True)
    # the gate's verdict does not matter here (the instrumented exe is slower:
    # its F12 and fast-forward speed checks may fail); a run that did not
    # happen (77) trained nothing
    rc = subprocess.run(cmd, env=env, cwd=ROOT).returncode
    if rc not in (0, 1):
        sys.exit(f'the play-test gate did not run (exit {rc}): no profile')
    try:
        with open(os.path.join(gw, 'gate_result.json'), encoding='utf-8') as f:
            runs = json.load(f).get('runs', {})
    except (OSError, ValueError):
        runs = {}
    bad = [k for k, v in runs.items() if v.get('exit') != 0]
    if len(runs) < 5 or bad:
        sys.exit(f'training: the gate ran {sorted(runs)}, not all five runs to the end {bad}: see {gw}')
    want = 5 + train_d2_extra(exe, env, work, replays, states, swap_state, seconds)
    files = glob.glob(os.path.join(raw, '*.profraw'))
    if len(files) < want:
        sys.exit(f'only {len(files)} raw profile(s) written (want {want}, one per run): training incomplete')
    prof = os.path.join(work, 'd2.profdata')
    run([tc.profdata, 'merge', '-o', prof] + [f'--no-function={p}' for p in DROP_RECORDS] + files)
    return prof


def train(tc, gen, work, seconds, disc=None, states=()):
    configure_build(tc, work, gen, ['-DILLBLEED_PGO=GEN'])
    exe = os.path.join(work, 'illbleed.exe')
    raw = os.path.join(work, 'profraw')
    shutil.rmtree(raw, ignore_errors=True)
    os.makedirs(raw)
    env = dict(os.environ, LLVM_PROFILE_FILE=os.path.join(raw, 'run-%p.profraw'))
    run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'golden.py'), '--exe', exe], env=env, cwd=ROOT)
    for scene in ('graveyard', 'attraction'):
        cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'perf_check.py'), '--exe', exe, '--scene', scene,
               '--seconds', str(seconds)]
        print('+', ' '.join(cmd), flush=True)
        # the instrumented exe is slower, so a speed verdict (exit 1) does not
        # matter; a run that failed (2) or was skipped (77) trained nothing
        rc = subprocess.run(cmd, env=env, cwd=ROOT).returncode
        if rc not in (0, 1):
            sys.exit(f'training run {scene} failed (exit {rc}): no profile')
    want = 3 + (1 + len(states) if disc else 0)
    if disc:
        train_player(exe, env, work, disc, states, seconds)
    files = glob.glob(os.path.join(raw, '*.profraw'))
    # golden (1 run) and each scene (a state-making run, the timed run),
    # then the --train-disc boot and one run per --train-state
    if len(files) < want:
        sys.exit(f'only {len(files)} raw profile(s) written (want {want}): training incomplete')
    prof = os.path.join(work, 'illbleed.profdata')
    run([tc.profdata, 'merge', '-o', prof]
        + [f'--no-function={p}' for p in DROP_RECORDS] + files)
    return prof


def main():
    # paths may be non-ASCII (an install folder): never die printing them
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--game', choices=('illbleed', 'd2'), default='illbleed')
    ap.add_argument('--out', help='the optimised build (default build-pgo, D2 build-d2-pgo)')
    ap.add_argument('--work', help='the training build (default build-pgo-train, D2 build-d2-pgo-train)')
    ap.add_argument('--train-card', default=os.environ.get('D2_GATE_CARD', ''),
                    help='--game d2: a VMU image with a D2 save (the gate\'s card runs; only read)')
    ap.add_argument('--train-aspect', default='16:9', help='--game d2: the gate runs at this aspect (default 16:9)')
    ap.add_argument('--toolchain', choices=('clang-cl', 'mingw'), default='clang-cl')
    ap.add_argument('--mingw', default=os.environ.get('LLVM_MINGW', ''), help='llvm-mingw directory (--toolchain mingw)')
    ap.add_argument('--profile', help='use this merged .profdata instead of training')
    ap.add_argument('--no-lto', action='store_true')
    ap.add_argument('--seconds', type=int, default=30)
    ap.add_argument('--jobs', type=int, default=6, help='parallel compile jobs (default 6)')
    ap.add_argument('--train-disc', help="also train on this image (an installed game's data\\illbleed.sbd) with the "
                    'Enhanced options: boot to attraction 1 with fast loading')
    ap.add_argument('--train-state', action='append', default=[],
                    help='with --train-disc: also train --seconds of steady play from this save state (repeatable); '
                    '--game d2: STATE[,SECONDS] (default --seconds) at 16:9 x3 after the gate')
    ap.add_argument('--train-replay', action='append', default=[],
                    help='--game d2: also train on this bug-report folder\'s replay in real time (a copy; repeatable)')
    ap.add_argument('--train-swap-state', help='--game d2: also train on the story\'s disc change 1 -> 2 '
                    '(tools/input_scripts/d2_disc_change_12.txt from this state, as test d2_disc_change_12)')
    a = ap.parse_args()
    d2 = a.game == 'd2'
    if a.train_state and not a.train_disc and not d2:
        ap.error('--train-state needs --train-disc')
    if d2 and a.train_disc:
        ap.error('--train-disc is Illbleed\'s; D2 trains on the gate routes (--train-card)')
    if not d2 and (a.train_replay or a.train_swap_state):
        ap.error('--train-replay / --train-swap-state are D2\'s')
    if d2 and not a.profile and not (a.train_card and os.path.isfile(a.train_card)):
        ap.error('--game d2 trains on the play-test gate, which needs --train-card <a VMU image with a D2 save>')
    a.out = a.out or os.path.join(ROOT, 'build-d2-pgo' if d2 else 'build-pgo')
    a.work = a.work or os.path.join(ROOT, 'build-d2-pgo-train' if d2 else 'build-pgo-train')
    global JOBS
    JOBS = a.jobs
    tc = Toolchain(a.toolchain, a.mingw)
    gen, work, out = (os.path.abspath(p) for p in (a.gen, a.work, a.out))

    if a.profile:
        prof = os.path.abspath(a.profile)
    elif d2:
        prof = train_d2(tc, gen, work, os.path.abspath(a.train_card), a.train_aspect,
                        [os.path.abspath(r) for r in a.train_replay], a.train_state,
                        a.train_swap_state, a.seconds)
    else:
        prof = train(tc, gen, work, a.seconds, a.train_disc, a.train_state)

    # from scratch: the profile is not a build dependency, so objects built
    # with an older one would be kept (and ThinLTO refuses to mix them)
    shutil.rmtree(out, ignore_errors=True)
    extra = ['-DILLBLEED_PGO=' + prof.replace('\\', '/')] + game_args(a.game)
    if not a.no_lto:
        extra += tc.lto
    configure_build(tc, out, gen, extra)
    print('PGO build:', os.path.join(out, 'illbleed.exe'))


if __name__ == '__main__':
    main()
