/* test_setup_fakegame: stands in for the built game in tests/setup/test_setup_flow.py.
 *
 *   test_setup_fakegame <boot file> <disc>
 *
 * Setup's boot check starts the game it built headless and reads guest-state
 * hashes from ILLBLEED_HASH_OUT.  This stand-in checks what the real game
 * would need (the headless environment, the boot file and the disc it was
 * given exist) and writes one fixed checkpoint, so the setup flows that end
 * in a boot check run without a compiler, the translator or game data.
 *
 * With no arguments it is the release's top-level stub as setup opens it on a
 * double-click: it writes its folder to TEST_FAKESTUB_OUT. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>

static int exists(const char *p) {
    FILE *f = p ? fopen(p, "rb") : NULL;
    if (!f) return 0;
    fclose(f);
    return 1;
}

int main(int argc, char **argv) {
    const char *win = getenv("ILLBLEED_WINDOW"), *out = getenv("ILLBLEED_HASH_OUT");
    const char *stub = getenv("TEST_FAKESTUB_OUT");
    if (argc == 1 && stub) {
        char cwd[1024];
        FILE *f = fopen(stub, "wb");
        if (!f || !_getcwd(cwd, sizeof cwd)) return 6;
        fputs(cwd, f);
        fclose(f);
        return 0;
    }
    if (argc < 3 || !win || strcmp(win, "0") || !out) {
        fprintf(stderr, "fakegame: not started like setup's boot check\n");
        return 3;
    }
    if (!exists(argv[1]) || !exists(argv[2])) {
        fprintf(stderr, "fakegame: boot file or disc missing (%s, %s)\n", argv[1], argv[2]);
        return 4;
    }
    FILE *f = fopen(out, "wb");
    if (!f) return 5;
    fprintf(f, "[hash] title v=360 cyc=1 ram=00 fb=ff\n");
    fclose(f);
    printf("fakegame: disc %s\n", argv[2]);
    return 0;
}
