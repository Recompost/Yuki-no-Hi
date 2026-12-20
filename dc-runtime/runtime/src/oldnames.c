/* Files with the runtime's first names (illbleed.ini, illbleed_pipelines.bin,
 * *.ilbstate) for a game that has names of its own (gamedesc.h game_text
 * ini_name ...): a player's install from before the game had its name keeps
 * its settings and quick saves.  They are copied, never moved: the old file
 * stays as it was, so an earlier version still starts with it. */
#include "gamedesc.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int oldname_copy(const char *dst, const char *src) {
    if (GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) return 0;
    DWORD a = GetFileAttributesA(src);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    char tmp[1200];
    if (snprintf(tmp, sizeof tmp, "%s.copying", dst) >= (int)sizeof tmp) return 0;
    /* whole or not at all; MoveFileEx without MOVEFILE_REPLACE_EXISTING never
     * writes over a file made meanwhile */
    if (!CopyFileA(src, tmp, FALSE) || !MoveFileExA(tmp, dst, MOVEFILE_WRITE_THROUGH)) {
        fprintf(stderr, "[names] %s could not be copied to %s (error %lu)\n", src, dst, (unsigned long)GetLastError());
        DeleteFileA(tmp);
        return 0;
    }
    fprintf(stderr, "[names] %s copied to %s (the old file stays)\n", src, dst);
    return 1;
}

int oldname_states(const char *dir) {
    const char *ext = game_state_ext();
    if (!strcmp(ext, GAME_FIRST_STATE_EXT)) return 0;
    char mark[1200], pat[1200];
    snprintf(mark, sizeof mark, "%s\\old-quick-saves.txt", dir);
    if (GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES) return 0;
    snprintf(pat, sizeof pat, "%s\\*" GAME_FIRST_STATE_EXT "*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0, left = 0, old = 0;
    do {
        char *e = strstr(fd.cFileName, GAME_FIRST_STATE_EXT);
        if (!e || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const char *rest = e + strlen(GAME_FIRST_STATE_EXT);
        if (*rest && strcmp(rest, ".thumb")) continue;   /* not a .tmp */
        char src[1200], dst[1200];
        snprintf(src, sizeof src, "%s\\%s", dir, fd.cFileName);
        snprintf(dst, sizeof dst, "%s\\%.*s%s%s", dir, (int)(e - fd.cFileName), fd.cFileName, ext, rest);
        old++;
        if (oldname_copy(dst, src)) n++;
        else if (GetFileAttributesA(dst) == INVALID_FILE_ATTRIBUTES) left++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    /* the note ends it: a save the player makes later takes over the new
     * names, and the old ones must not come back */
    if (old && !left) {
        FILE *f = fopen(mark, "wb");
        if (f) {
            fprintf(f, "The quick saves named *" GAME_FIRST_STATE_EXT " in this folder are from an earlier version of %s.\r\n"
                       "Each was copied once to a file named *%s, which the game uses now.\r\n"
                       "You can delete the *" GAME_FIRST_STATE_EXT " files. Keep this note: it stops them being copied again.\r\n",
                    game_product(), ext);
            fclose(f);
        }
    }
    return n;
}
#else
int oldname_copy(const char *dst, const char *src) { (void)dst; (void)src; return 0; }
int oldname_states(const char *dir) { (void)dir; return 0; }
#endif
