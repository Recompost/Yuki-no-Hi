/* Where a game on several discs finds its other discs: the one rule the game
 * (hle.c discset_build) and the installer (tools/setup/setup.c set_find,
 * set_reachable) share, so setup never accepts a set the game will not find
 * (code review D2-2 N1, D2-2b point 3).
 *
 * The discs are looked for in the folder of the first image (disc 1's, or its
 * installed game data) and in the folders beside that folder: every folder
 * in its parent whose name does not start with '.' (".", "..", and hidden
 * folders such as ".git" or ".trash" are never looked in). */
#ifndef DISCSET_H
#define DISCSET_H

#include <wchar.h>

/* 1 when a folder of this name, beside the first image's folder, is looked in */
static inline int discset_dir_scanned(const char *name) { return name && name[0] && name[0] != '.'; }
static inline int discset_dir_scanned_w(const wchar_t *name) { return name && name[0] && name[0] != L'.'; }

#endif
