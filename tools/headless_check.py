"""Headless guarantee: with ILLBLEED_WINDOW=0 the game opens no window, changes
no display mode and plays no sound, even when the settings ask for exclusive
fullscreen at another resolution (ctest headless_no_window).

  python -I tools/headless_check.py <illbleed.exe> <1ST_READ.BIN>

Runs the game for ~120 vblanks with ILLBLEED_WINDOW=0, ILLBLEED_AUDIO=null,
ILLBLEED_DISPLAY_MODE=exclusive, ILLBLEED_FULLSCREEN_RESOLUTION=640x480 and
checks: no visible top-level window of the process ever exists (polled with
EnumWindows), the log has no window or display-mode lines, the audio device
is the null one, the real pad and keyboard are not read (the log says host
input is off: a test's guest never sees the person at the machine), no
code runs in the interpreter (untranslated: "[interp] no translated function"), and the
primary display's mode (EnumDisplaySettings) is the same before, during and
after.  Exit 0 = PASS, 77 = skipped (no game file).
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import tempfile
import time


class DEVMODEW(ctypes.Structure):
    _fields_ = [('dmDeviceName', ctypes.c_wchar * 32), ('dmSpecVersion', wt.WORD), ('dmDriverVersion', wt.WORD),
                ('dmSize', wt.WORD), ('dmDriverExtra', wt.WORD), ('dmFields', wt.DWORD), ('dmPosX', ctypes.c_long),
                ('dmPosY', ctypes.c_long), ('dmDisplayOrientation', wt.DWORD), ('dmDisplayFixedOutput', wt.DWORD),
                ('dmColor', ctypes.c_short), ('dmDuplex', ctypes.c_short), ('dmYResolution', ctypes.c_short),
                ('dmTTOption', ctypes.c_short), ('dmCollate', ctypes.c_short), ('dmFormName', ctypes.c_wchar * 32),
                ('dmLogPixels', wt.WORD), ('dmBitsPerPel', wt.DWORD), ('dmPelsWidth', wt.DWORD),
                ('dmPelsHeight', wt.DWORD), ('dmDisplayFlags', wt.DWORD), ('dmDisplayFrequency', wt.DWORD),
                ('rest', ctypes.c_byte * 64)]


def display_mode():
    d = DEVMODEW()
    d.dmSize = ctypes.sizeof(DEVMODEW) - 64
    if not ctypes.windll.user32.EnumDisplaySettingsW(None, -1, ctypes.byref(d)):   # ENUM_CURRENT_SETTINGS
        return None
    return (d.dmPelsWidth, d.dmPelsHeight, d.dmDisplayFrequency)


def windows_of(pid):
    found = []
    proto = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        p = wt.DWORD()
        ctypes.windll.user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and ctypes.windll.user32.IsWindowVisible(h):   # not the hidden IME/message windows
            found.append(h)
        return True
    ctypes.windll.user32.EnumWindows(proto(cb), 0)
    return found


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    exe, binf = argv[1], argv[2]
    if not os.path.exists(binf):
        print('headless_check: SKIP (no %s)' % binf)
        return 77
    tmp = tempfile.mkdtemp(prefix='ilb_headless_')
    script = os.path.join(tmp, 'run.txt')
    with open(script, 'w') as f:
        f.write('120 - 1\nexit 0\n')
    env = dict(os.environ)
    env.update({'ILLBLEED_WINDOW': '0', 'ILLBLEED_AUDIO': 'null', 'ILLBLEED_INI': 'none', 'ILLBLEED_FAST': '1',
                'ILLBLEED_RTC': '1700000000', 'ILLBLEED_INPUT_SCRIPT': script,
                'ILLBLEED_VMU': os.path.join(tmp, 'vmu.bin'), 'ILLBLEED_DISPLAY_MODE': 'exclusive',
                'ILLBLEED_FULLSCREEN_RESOLUTION': '640x480', 'ILLBLEED_FULLSCREEN_REFRESH': '60',
                'ILLBLEED_AA': 'msaa4', 'ILLBLEED_SCALE': 'auto',
                'ILLBLEED_INTERP_LOG': os.path.join(tmp, 'interp_entries.txt')})
    before = display_mode()
    log = os.path.join(tmp, 'stderr.log')
    with open(log, 'w') as err:
        p = subprocess.Popen([exe, binf], env=env, stdout=subprocess.DEVNULL, stderr=err,
                             creationflags=0x00004000)   # BELOW_NORMAL_PRIORITY_CLASS
        seen, modes = 0, set()
        while p.poll() is None:
            seen += len(windows_of(p.pid))
            m = display_mode()
            if m:
                modes.add(m)
            time.sleep(0.05)
            if seen:   # a window appeared: stop at once
                p.kill()
                break
        try:
            rc = p.wait(timeout=300)
        except subprocess.TimeoutExpired:
            p.kill()
            rc = -1
    after = display_mode()
    text = open(log, errors='replace').read()
    fails = []
    if rc != 0 and not seen:
        fails.append('exit code %s' % rc)
    if seen:
        fails.append('the process had a top-level window')
    if 'window created' in text or '[display]' in text or 'exclusive fullscreen' in text:
        fails.append('window / display-mode lines in the log')
    if 'null device (ILLBLEED_AUDIO=null)' not in text:
        fails.append('audio device is not the null one')
    if '[maple] host input off' not in text:
        fails.append('host input (the real pad / keyboard) not turned off')
    if '[interp] no translated function' in text:
        # untranslated code during the boot (add it to the game's extra_functions.txt)
        fails.append('interpreter fallbacks (untranslated code)')
    if before != after or len(modes - {before}) > 0:
        fails.append('display mode changed: %s -> %s (%s)' % (before, after, sorted(modes)))
    if fails:
        print('headless_check: FAIL: ' + '; '.join(fails) + ' (log %s)' % log)
        return 1
    print('headless_check: PASS (no window, display %s unchanged, null audio, no host input)' % (before,))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
