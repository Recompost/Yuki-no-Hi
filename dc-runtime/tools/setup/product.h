/* The product the installer builds: every name the release's installer
 * (setup.exe, the stub, the install folder's checks, the uninstall) shows or
 * writes.  The defaults are STILLBLEED's, as released (1.0-1.1): built with
 * nothing else, every name and every file is what it was.
 *
 * Another game's build defines PRODUCT_GAME_HEADER and puts its own
 * "product_game.h" on the include path (the game repository's CMakeLists.txt
 * writes it from the game's package descriptor, config/<game>/package.json);
 * that header #defines any of the names below, and the rest keep their
 * defaults.  Wide strings take the narrow names by concatenation
 * (L"Install " PRODUCT_NAME is wide, C11 6.4.5). */
#ifndef DC_SETUP_PRODUCT_H
#define DC_SETUP_PRODUCT_H

#ifdef PRODUCT_GAME_HEADER
#include "product_game.h"
#endif

/* the product's public name: window titles, messages, the Installed apps entry */
#ifndef PRODUCT_NAME
#define PRODUCT_NAME "STILLBLEED"
#endif
/* the game it is built from, in "your <game> disc" */
#ifndef PRODUCT_GAME
#define PRODUCT_GAME "Illbleed"
#endif
/* the disc it needs, in brackets after the game's name */
#ifndef PRODUCT_DISC_DESC
#define PRODUCT_DISC_DESC "USA, T-46001N V1.002"
#endif
/* how many discs the game has (more than one: setup takes the set) */
#ifndef PRODUCT_DISCS
#define PRODUCT_DISCS 1
#endif
/* the release's top-level stub (the first-run setup window, then the game) */
#ifndef PRODUCT_STUB_EXE
#define PRODUCT_STUB_EXE "STILLBLEED.exe"
#endif
/* the builder in setup\ */
#ifndef PRODUCT_SETUP_EXE
#define PRODUCT_SETUP_EXE "stillbleed-setup.exe"
#endif
/* the builder's name in messages and the usage ("<it> --clear-cache-only") */
#ifndef PRODUCT_SETUP_CMD
#define PRODUCT_SETUP_CMD "stillbleed-setup"
#endif
/* the built game in game\ */
#ifndef PRODUCT_GAME_EXE
#define PRODUCT_GAME_EXE "illbleed.exe"
#endif
#ifndef PRODUCT_PUBLISHER
#define PRODUCT_PUBLISHER "Recompost"
#endif
/* the Installed apps entry's support link; "": none (a game with no public
 * page: the entry then has no URLInfoAbout) */
#ifndef PRODUCT_URL
#define PRODUCT_URL "https://github.com/Recompost/STILLBLEED"
#endif
/* folder names: the default install folder (%LOCALAPPDATA%\Programs\<it>),
 * the build cache (%LOCALAPPDATA%\<it>) and the Installed apps key */
#ifndef PRODUCT_DIR
#define PRODUCT_DIR "STILLBLEED"
#endif
/* the install folder's list of the release's names */
#ifndef PRODUCT_INSTALL_MANIFEST
#define PRODUCT_INSTALL_MANIFEST ".stillbleed-install"
#endif
/* the window classes of the stub's windows */
#ifndef PRODUCT_WCLASS
#define PRODUCT_WCLASS "Stillbleed"
#endif
/* the plain notice (setup's first screen, the console); the same words as
 * the game's README and DISCLAIMER */
#ifndef PRODUCT_NOTICE
/* "disc", or "discs" for a set (D2's notice, as its README and game_text say) */
#if PRODUCT_DISCS > 1
#define PRODUCT_DISC_WORD "discs"
#else
#define PRODUCT_DISC_WORD "disc"
#endif
#define PRODUCT_NOTICE                                                                                              \
    PRODUCT_NAME " is an unofficial fan project, provided as is, without warranty of any kind. Use it at your own " \
    "risk. It is not affiliated with or endorsed by the rights holders of " PRODUCT_GAME ". You need your own "      \
    "copy of the game " PRODUCT_DISC_WORD "."
#endif
/* the installed game data in game\data (discdata.h): disc 1's (the one
 * disc_image.txt names), and disc n's of a set (a printf format, n >= 2; the
 * game finds the set's other discs in that folder by their IP.BIN) */
#ifndef PRODUCT_DATA_NAME
#define PRODUCT_DATA_NAME "illbleed.sbd"
#endif
#ifndef PRODUCT_DATA_EXTRA
#define PRODUCT_DATA_EXTRA "disc%d.sbd"
#endif

/* where setup finds the game's VMU save icon in its boot file (vmuicon.h):
 * PRODUCT_ICON_VMS 0, in front of the save file name PRODUCT_SAVE_NAME
 * (Illbleed); 1, from the save code's VMS header descriptions (D2: its icon
 * sits beside no save name) */
#ifndef PRODUCT_SAVE_NAME
#define PRODUCT_SAVE_NAME "ILLBLEED.SAV"
#endif
#ifndef PRODUCT_ICON_VMS
#define PRODUCT_ICON_VMS 0
#endif

/* 1: the game checks for updates from inside (the setup window's "update
 * check" box, the console's "Automatically check for updates?"); 0: a game
 * with no update repository (its game_text update_repo ""): neither is shown
 * and no update_check is written */
#ifndef PRODUCT_UPDATES
#define PRODUCT_UPDATES 1
#endif

/* the game's settings file and pipeline cache in game\ (gamedesc.h ini_name,
 * pipelines_name) */
#ifndef PRODUCT_INI
#define PRODUCT_INI "illbleed.ini"
#endif
#ifndef PRODUCT_PIPELINES
#define PRODUCT_PIPELINES "illbleed_pipelines.bin"
#endif
/* the runtime's first names for them: a game with names of its own takes
 * over files with these (a copy; the old file stays) */
#define PRODUCT_FIRST_INI "illbleed.ini"
#define PRODUCT_FIRST_PIPELINES "illbleed_pipelines.bin"

/* the GitHub owner/name whose release TOOLCHAIN_ID (setup.c) serves the
 * compiler zip */
#ifndef PRODUCT_TOOLCHAIN_REPO
#define PRODUCT_TOOLCHAIN_REPO "Recompost/stillbleed-toolchain"
#endif

/* a product that had other names before ("": it had none): an install with
 * them is found and upgraded in place, and its exes, list, shortcuts and
 * Installed apps entry are replaced (install.h inst_old_*) */
#ifndef PRODUCT_OLD_DIR
#define PRODUCT_OLD_NAME ""
#define PRODUCT_OLD_DIR ""
#define PRODUCT_OLD_STUB_EXE ""
#define PRODUCT_OLD_SETUP_EXE ""
#define PRODUCT_OLD_GAME_EXE ""
#define PRODUCT_OLD_INSTALL_MANIFEST ""
#endif

/* the wide forms */
#define PRODUCT_W2(s) L##s
#define PRODUCT_W(s) PRODUCT_W2(s)

#endif
