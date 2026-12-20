/* The game's installer texts (product_game.h, written by CMakeLists.txt from
 * config/<game>/package.json; dc-runtime tools/setup/product.h): the notice on
 * setup's first screen and in its console names the game and this build, not
 * STILLBLEED or Illbleed, says "discs" for a set, and a placeholder repository
 * (OWNER/...) gives the Installed apps entry no support link. */
#include "product.h"

#include <stdio.h>
#include <string.h>

static int g_fail, g_pass;
#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static int has_ci(const char *s, const char *w) {   /* case-insensitive strstr */
    size_t n = strlen(w);
    for (; *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && (s[i] | 32) == (w[i] | 32)) i++;
        if (i == n) return 1;
    }
    return 0;
}

int main(void) {
    static const char *const texts[] = {PRODUCT_NAME, PRODUCT_GAME, PRODUCT_NOTICE, PRODUCT_STUB_EXE, PRODUCT_SETUP_EXE,
                                        PRODUCT_GAME_EXE, PRODUCT_DIR, PRODUCT_DATA_NAME, PRODUCT_URL};
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
        CHECK(!has_ci(texts[i], "stillbleed"));
        CHECK(!has_ci(texts[i], "illbleed"));
    }
    CHECK(strstr(PRODUCT_NOTICE, PRODUCT_NAME " is an unofficial fan project") == PRODUCT_NOTICE);
    if (PRODUCT_DISCS > 1) CHECK(strstr(PRODUCT_NOTICE, "copy of the game discs.") != NULL);
    else CHECK(strstr(PRODUCT_NOTICE, "copy of the game disc.") != NULL);
    CHECK(!strstr(PRODUCT_URL, "OWNER/"));
    CHECK(!has_ci(PRODUCT_INI, "illbleed") && !has_ci(PRODUCT_PIPELINES, "illbleed"));
    CHECK(strstr(PRODUCT_URL, PRODUCT_TOOLCHAIN_REPO) != NULL);
    /* the earlier names: all of them, and none that is also a new one */
    static const char *const old[] = {PRODUCT_OLD_NAME, PRODUCT_OLD_DIR, PRODUCT_OLD_STUB_EXE, PRODUCT_OLD_SETUP_EXE,
                                      PRODUCT_OLD_GAME_EXE, PRODUCT_OLD_INSTALL_MANIFEST};
    static const char *const now[] = {PRODUCT_NAME, PRODUCT_DIR, PRODUCT_STUB_EXE, PRODUCT_SETUP_EXE, PRODUCT_GAME_EXE,
                                      PRODUCT_INSTALL_MANIFEST};
    for (size_t i = 0; i < sizeof old / sizeof old[0]; i++) CHECK(strlen(old[i]) > 0 && strcmp(old[i], now[i]));
    printf("test_game_product: %s: %d passed, %d failed\n", PRODUCT_NAME, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
