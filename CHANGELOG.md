# Changelog

Yuki no Hi's releases, newest first.

## v1.0.3

- Fixed memory card saves being lost after a quick load. If you saved on the memory
  card after making a quick save (F5) and then loaded that quick save (F9), the game
  showed the newer card save as an empty file, and its next save on the card could
  remove it. The game now reads the memory card again after every quick load, and
  your saves stay. Quick saves made with earlier versions still load, and are
  covered too.
- A quick save made while the game is saving to the memory card now waits until that
  save is finished.
- If the file list was open when you made the quick save, open it again before you
  save: until then it can show a file as empty that is not.
- If an earlier version lost a card save and you have a quick save made after it: load
  that quick save in this version and save on the card again.
- Fixed holding Start not fast-forwarding in part of the ending after Start had been
  pressed there.

## v1.0.2

- Fixed a console window opening beside the game when RecompLauncher starts it.
  Closing that window also closed the game.
- The log file `saves\log.txt` is now also written when the game is started from
  RecompLauncher.
- Fixed cutscenes that start outdoors, such as the ones outside the first cabin:
  they could not be fast-forwarded, and the setting that zooms cutscenes to fill
  the screen did nothing in them.
- The mouse now aims the hunting rifle's scope. The mouse wheel zooms, forward in
  and back out, and so do W and S.
- Fixed holding Start in some cutscenes fast-forwarding behind the game's pause
  screen.
- Through the hunting rifle's scope, LB and RB zoom out and in, and clicking the
  right stick (R3) jumps all the way in or back out (Enhanced).

## v1.0.1

- Fixed setup through RecompLauncher stopping with code 2 when the discs are .gdi
  or .cue images. Nothing in the game itself has changed.

## v1.0.0

The first public release. *D2* (Dreamcast, USA) runs natively on Windows, built
on your PC from your own four discs. It has been played through in its entirety,
from the opening to the ending, across all four discs.

Choose **Original** for the game as on the Dreamcast, or **Enhanced** for the
features below. Each one can also be switched on or off by itself in Settings.

### Cutscenes and discs
- **Fast-forward cutscenes:** most of the story is played live by the game, not
  recorded as video. These scenes cannot be skipped, but holding Start runs them at
  about twice the speed. Nothing is left out.
- **Skip recorded movies:** the pre-recorded videos, such as the opening, can be
  skipped by holding Start for a second.
- **Automatic disc swaps:** when the game asks for another disc, it gets it. A new
  game started while a later disc is in loads disc 1 by itself.
- **Fast loading:** disc reads finish almost at once.

### Picture
- **Widescreen** up to 32:9, with the 3D view wider instead of stretched.
- **Higher resolutions** up to 8 times the Dreamcast's, with anti-aliasing and
  sharp text and menus.
- **Smoother busy scenes:** the game keeps its 30 frames a second in places where
  the Dreamcast dropped to 20 to 26.

### Controls
- **Direct aiming** in fights with the mouse or the left stick: the sight stays where
  you leave it. The handgun still aims by itself until you take over.
- **Turn to the next target** with LB / RB, A / D, the mouse wheel, or by pushing the
  mouse past the edge of the screen.
- **A camera on the right stick or the mouse,** on foot outdoors and in first person.
- **Modern movement** outdoors: Laura walks where you point the stick.
- **Keyboard and mouse** throughout, with every key rebindable.
- **A light rumble** for footsteps in the snow.

### Saves and assists
- **Quick saves** anywhere, with a picture of each and five older ones kept.
- **Assists,** all off until you switch them on: no random encounters, invincibility,
  one-hit kills and infinite ammo.

### Setup
- Setup checks every file of all four discs, builds the game on your PC and
  installs it. The disc images are not needed afterwards.
- It supports the **USA release** only (MK-51036, V1.000). No game data is
  included or downloaded.
