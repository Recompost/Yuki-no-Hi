# Yuki no Hi

**Yuki no Hi** runs *D2* (Dreamcast, 2000, WARP / SEGA) natively on Windows. It
is a static recompilation: the game's own SH-4 program is translated to C and
compiled for your PC, and the Dreamcast hardware around it (graphics, sound,
controllers, memory card) is reproduced by a native runtime. It is not an
emulator running a disc image, and it is not a remake: it is the original game,
with optional widescreen, higher resolution, modern controls and assists that
you can switch on or leave off. It has been played through in its entirety, from
the opening to the ending, across all four discs. A controller is recommended.

"Yuki no Hi" is Japanese for "snowy day", a nod to the first game's Japanese
title, "D no Shokutaku".

> **Unofficial fan project.** Yuki no Hi is not affiliated with or endorsed by
> WARP, SEGA or any other rights holder of *D2*. **No game data is included**:
> you need your own legally owned copy of *D2* (USA, four discs). "D2", "SEGA",
> "Dreamcast" and all other trademarks belong to their owners. It is provided
> **as is, without warranty of any kind: use it at your own risk**. See
> [DISCLAIMER.md](DISCLAIMER.md).

Changes in each version: [CHANGELOG.md](CHANGELOG.md).

**Machine-crafted, human-tuned.** Yuki no Hi was built with AI doing the
translation and the engineering, and a person playing and testing it on PC.
Where documentation and emulators disagree, its timing and sound follow
measurements from a real Dreamcast.

## Original or Enhanced

The first time you start the game it asks how you want to play. You can change
it at any time in Settings (F1), and change each option on its own (the mode
then reads Custom).

- **Original** is the game as on the Dreamcast: 4:3, its own camera, controls,
  loading times and slowdowns, its movies and cutscenes in full, and saving only
  where the game lets you.
- **Enhanced** switches on the features below, except the assists.

### Quality-of-life features

| Feature | What it does | Original | Enhanced |
|---|---|---|---|
| Fast-forward cutscenes | For the scenes the game plays live, which is most of the story. They cannot be skipped. Hold **Start** for a moment, or press R3, Esc or Enter. The scene runs about twice as fast until you press Start again or the game hands control back to you. Nothing is left out: the game still plays every step of it. | off | on |
| Skip recorded movies | For the pre-recorded videos only, such as the opening. Hold **Start** for a second, or press Esc or Enter | off | on |
| Widescreen | 16:10, 16:9, 21:9 and 32:9, or your screen's own shape. The 3D view gets wider; it is not stretched. | 4:3 | your screen's |
| Higher resolution | Up to 8 times the Dreamcast's, with anti-aliasing, smoother textures, and sharp text and menus | 2x | picked for your screen |
| Mouse and stick aiming | The sight goes where you move it and stays there, instead of springing back to the middle | off (stick) | on |
| Right-stick camera | Look around with the right stick or the mouse, on foot outdoors and in first person | off | on |
| Modern movement | Outdoors the left stick walks Laura where you point it, instead of turning her on the spot | off | on |
| Shoulder buttons | LB opens the map; in a fight LB / RB turn to the next target | L / R triggers | on |
| Smooth out slowdowns | Keeps the game at its 30 frames a second in the places where the Dreamcast dropped to 20 to 26 | off | on |
| Fast loading | Disc reads finish almost at once | off | on |
| Quick saves | F5 saves and F9 loads, anywhere, with five older saves kept | off | on |
| Automatic disc swaps | When the game asks for the next disc, it gets it | on | on |
| Rumble for footsteps | A light pulse for each step in the snow | off | on |
| Assists | No random encounters, invincibility, one-hit kills, infinite ammo. Off until you switch them on. | off | off |

Keyboard and mouse work throughout, with every key rebindable.

## System requirements

Tested on one PC: an Intel Core i7-6700K (4 cores / 8 threads, 2015) with an
NVIDIA GeForce RTX 3070, on Windows 11. *D2* was played from start to finish
there. **Everything else in this list is an estimate, not a test.**

- **Windows 10 or 11, 64-bit.** Only Windows 11 has been tested.
- **Graphics:** a GPU with **Vulkan 1.3** and a current driver. Estimate: NVIDIA
  GeForce GTX 750 or GTX 900 series, AMD Radeon RX 400 series, or Intel graphics
  of a 6th-generation Core processor, or newer.
- **Processor:** estimate: a 4-core CPU of about 3 GHz from 2015 or later. On
  the i7-6700K, steady play outdoors took about 5 ms of work a frame (16:9, 3x
  resolution).
- **Your discs, all four:** *D2* for Dreamcast, **USA release**, GD-ROM 1/4 to
  4/4 (product MK-51036, version V1.000, dated 2000-07-07 in the disc headers;
  Redump's "D2 (USA) (Disc 1)" to "D2 (USA) (Disc 4)"), as disc images made from
  your own copy: `.gdi`, `.cue`/`.bin` or `.chd`. The Japanese release and other
  versions are not supported: setup checks the product, the version and every
  file of every disc, and refuses anything else.
- **Disk space:** about 4.8 GB for the game data from your four discs, about
  435 MB for the compiler and build files (setup offers to delete them
  afterwards), and under 100 MB for the rest.
- **Internet, once:** the first setup downloads a compiler (86 MB).
- **A controller is recommended:** any Xbox-compatible (XInput) one.

If the game slows down or the sound crackles, lower the internal resolution and
the anti-aliasing first (Settings > Display). Without a Vulkan 1.3 GPU the game
starts with a software renderer, which is too slow to play with.

## Installing from your own discs

You need images of all four discs of the **USA release** of *D2* (MK-51036,
V1.000, dated 2000-07-07), as `.gdi`, `.cue`/`.bin` or `.chd`, one per disc. No
other release works, the Japanese one included: setup refuses it. Put them in one folder, or one folder per disc side by side
(as `D2 (USA) (Disc 1)` ... `D2 (USA) (Disc 4)`).

1. Unpack `Yuki-no-Hi-v<version>-Windows-x64.zip` anywhere and start `YukiNoHi.exe`, the one at the top of the
   unpacked folder. (`yuki-no-hi-setup.exe` in the `setup` folder is a helper it
   uses; started with a double-click it only opens `YukiNoHi.exe`.)
2. Choose the image of disc 1. Setup finds the other three discs next to it.
3. Setup checks every file of every disc against the original, installs the
   four discs as game data (about 4.8 GB in `game\data`), translates and
   compiles the game, and starts it once without a window to check it.

After that, `YukiNoHi.exe` starts the game. The disc images are no longer
needed. When the game asks for another disc, the swap happens by itself.

If setup refuses the image of one disc that it found next to disc 1 (a bad
copy, say), choose a good image of that disc with **Browse** as well: in the
setup window a second image is added to disc 1's (the box then shows each
image in quotes), and setup uses it for its disc. To start again, empty the
box.

Running setup again over an install checks the game data of discs 2 to 4
quickly (its length, time and header as setup recorded them) and reads it in
full only when it changed. When the game says its data is damaged, start
`YukiNoHi.exe --setup`: that run checks every disc's data in full and repairs
what is damaged.

Without a window: `YukiNoHi.exe --headless --disc "<disc 1 image>"` builds the
game in the unpacked folder (no shortcuts, no Installed apps entry); add
`--install-dir <folder>` to install it elsewhere (`--portable`: there too
without shortcuts or an entry). `YukiNoHi.exe --uninstall` removes an install.

### Windows SmartScreen and antivirus warnings

Yuki no Hi is a free fan project, and its programs are not code-signed, like most
PC recomps. The first time you start `YukiNoHi.exe`, Windows may say "Windows
protected your PC". Click **More info**, then **Run anyway**. Setup also runs a
compiler on your PC on purpose (that is how the game is built from your
discs), which some antivirus programs treat as suspicious.

- Check that your download is genuine: compare its SHA-256 with the
  `SHA256SUMS.txt` of the release (`Get-FileHash <the zip>` in PowerShell).
- Check the game setup built: every install of a release gives a
  byte-identical `game\YukiNoHi.exe`. Setup compares it with the official SHA-256
  and says **Your build matches the official build exactly** (also in
  `game\logs\setup.log`).

### RecompLauncher and Quiver

`recomplauncher.json` describes the package for RecompLauncher: one input per
disc (Disc 1 to Disc 4), and setup builds the game with `--launcher`. Quiver
unpacks the release zip; `YukiNoHi.exe` at its top level builds the game on its
first start.

## Updating

**Settings > Help > Check for updates** asks GitHub for the newest release,
shows its notes, and installs it if you say so. The download must match the
release's published SHA-256, the game is rebuilt from your installed game data,
and your saves, settings and bug reports are kept. If any step fails, the
version you had stays.

Nothing goes online unless you ask. The game only checks by itself if you tick
**Automatically check for updates** (off by default), and then at most once a
day. A check sends nothing about you or your PC.

You can also start a newer release's `YukiNoHi.exe` yourself: setup finds the
installed copy and offers to update it. If a launcher installed the game, the
launcher updates it.

## Controls

A controller is recommended: any Xbox-compatible (XInput) one. Keyboard and
mouse work too, and pad and keyboard work side by side. Both can be changed
under Settings > Controls.

The game's own button prompts show the Dreamcast's buttons. In a fight they
are **X** (a target to your left) and **B** (a target to your right): press that
button on the controller, or LB / RB; on the keyboard press A / D, or turn the
mouse wheel, or push the mouse past the left or right edge of the screen. A
prompt shows only while there is a target on that side. After a turn the sight
is back in the middle.

The handgun aims at a target by itself. Move the sight with the stick or the
mouse and it is yours, until you press X or B (or the other controls above);
then the handgun aims by itself again. In Original the stick or the D-pad, left
or right, chooses its next target instead, as on the Dreamcast.

### Controller

This is the Enhanced preset. What Original does differently is below the table.

| Where | Control | What it does |
|---|---|---|
| On foot | Left stick | walk; full tilt runs |
| | Right stick | the camera; clicked in (R3), the game's camera again |
| | A | examine, take, talk, get on the snowmobile |
| | B | back |
| | Y or RB | first-person look, on and off |
| | LB | the map |
| | LT / RT | the items / the weapons |
| Cabin (first person) | Left stick or D-pad | move and turn |
| | Right stick, after Y | look around |
| Fights | Left stick | move the sight; it stays where you leave it |
| | A | fire |
| | X or LB | turn to the next target on the left |
| | B or RB | turn to the next target on the right |
| | LT / RT | the items / the weapons |
| Rifle scope | Left stick | aim |
| | RT / LT, or RB / LB (Enhanced) | zoom in / out |
| | R3 (Enhanced) | zoom all the way in, or back out |
| | A | fire |
| Items and weapons open | LB / RB, D-pad or left stick | the previous / the next one |
| | A | use or equip it |
| | B | close |
| Snowmobile | RT | throttle |
| | LT or LB | brake |
| | Left stick | steer |
| | A | get off, once stopped |
| Anywhere | Start | the status screen; held: fast-forward a cutscene, or skip a recorded movie |
| | Back (View) | the quick menu |

Original keeps the Dreamcast's controls: LB / RB are its L / R triggers
everywhere (the items and the weapons), Y is held to look, and the right stick
does nothing. In a fight the sight goes back to the middle when you let go of the
stick. Combat aiming under Settings > Controls switches between the two, and
Combat stick sensitivity sets how fast the sight moves.

### Keyboard and mouse

In fullscreen the game takes the mouse as soon as you use it; in a window,
click in the game first. Esc (a window) or opening a menu lets it go. Under
Settings > Controls, fights and the rifle's scope have a mouse sensitivity of their own, and Turn at
the screen's edge can be switched off.

| Where | Key or button | What it does |
|---|---|---|
| On foot | W A S D | walk and run (Left Shift held: walk) |
| | Mouse | the camera |
| | E, Enter or left click | examine, take, talk, get on the snowmobile |
| | Q or Backspace | back |
| | Tab or M | first-person look, on and off |
| | F or middle click | the items |
| | R, V or right click | the weapons |
| Cabin (first person) | W A S D | move and turn |
| | Mouse | look around; E or left click examines what is in front of Laura |
| Fights | Mouse, or the arrow keys | move the sight |
| | Mouse, pushed past the left or right edge | turn to the target on that side |
| | E or left click | fire |
| | A or Space, or the wheel up | turn to the next target on the left |
| | D or Q, or the wheel down | turn to the next target on the right |
| | F or middle click | the items |
| | R, V or right click | the weapons |
| Rifle scope | Mouse, A / D or the arrow keys | aim |
| | Wheel, or W / S | zoom in (forward, W) and out (back, S) |
| | E or left click | fire |
| Items and weapons open | A / D, or the wheel | the previous / the next one |
| | E or left click | use or equip it |
| | Q or right click | close |
| Snowmobile | W or left click | throttle |
| | S or right click | brake |
| | A / D | steer |
| | E | get off, once stopped |
| Anywhere | P | Start: the status screen |
| | Esc | the quick menu; fast-forward a cutscene, or skip a recorded movie |

| Key | What it does |
|---|---|
| F1 | Settings |
| F5 / F9 | quick save / quick load (with quick saves on) |
| Shift+F9 | load an older quick save |
| F12 | bug report |
| Alt+Enter | window or fullscreen |

## Settings notes

**Infinite ammo** (Settings > Assists; off in every preset). Laura never runs
out of ammo. Guns still reload: the magazine empties as usual, but reloading
uses up no spare ammo.

**Smooth out the original's slowdowns** (Settings > Gameplay > FRAME RATE; on
in Enhanced, off in Original). In a few busy places the Dreamcast could not
finish a frame in time, and the game dropped from 30 to about 20-26 frames a
second. With this on, a frame that is about to run late does the rest of its
work faster (at most 4x, and only for that frame), so the game keeps its 30.
Frames that finish in time are untouched. The game's own rules are unchanged.
Replays and save states record the setting.

The installed shortcuts and the game's `.exe` use D2's own memory card
icon, which setup takes from your Disc 1 at install time.

## Reporting bugs

1. When something goes wrong, press **F12** right away (or open Settings with
   **F1** and use **Help > Create bug report**). The game keeps running; after
   a moment a message shows where the report went.
2. The report is a folder, `Yuki-no-Hi-report-<date>-<time>`, and a zip of it,
   in `game\bugreports`. It holds a screenshot, the log, your system, your
   settings and your recent controller input; your user name is removed from
   paths, and nothing is sent anywhere.
3. **Settings > Help > Open a bug report on GitHub** opens the
   [issue form](https://github.com/Recompost/Yuki-no-Hi/issues) with your version and system filled in. Say what
   happened and what you expected, and attach the zip.

A save state of the moment is in the zip only if you tick **Include a save
state in the zip** (Settings > Help). It holds the game's memory, so never attach
such a zip to a public issue.

## Where the files are

Everything stays in the install folder's `game` folder: the settings
(`yukinohi.ini`), the memory cards and quick saves (`saves`), bug reports
(`bugreports`) and the setup log (`logs\setup.log`).

## Credits

- *D2*: © WARP 1999, 2000 (the copyright line on the game's title screen);
  published by SEGA (the discs name SEGA ENTERPRISES, LTD.). All rights to the
  game belong to its owners.
- DCRecomp's open-source Dreamcast recompilations (MIT): parts of the sound
  emulation, the graphics renderer and the Vulkan backend were ported from
  them; THIRD_PARTY_NOTICES.md names them and every other third-party part.

## Licence

The code is MIT licensed (LICENSE); third-party code is listed in
THIRD_PARTY_NOTICES.md.
