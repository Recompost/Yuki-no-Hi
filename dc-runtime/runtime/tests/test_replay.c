/* The bug report's replay tape (runtime/include/replay.h): recorded values
 * come back in the same order from the base on, several calls per vblank
 * included; the text round-trips; a base too old or a full ring gives no
 * tape. */
#include "replay.h"
#include "../src/maple_internal.h"   /* maple_card_out */
#include "pvr.h"   /* pvr_set_wide_factor: the aspect at the base */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)

static void test_roundtrip(void) {
    replay_test_reset();
    /* before the base: not on the tape, but the values at the base are */
    replay_tape(RP_PAD, 0x1111);
    replay_tape(RP_KEY, 1);
    float a = 1.5f, b = -2.f;
    replay_tape_f2(RP_MOUSE, &a, &b);
    replay_base_saved("C:\\x\\quick.ilbstate", 100, 12345);
    /* after it: three polls of the pad in one "vblank", some repeats */
    static const uint64_t pads[] = {0x1111, 0x2222, 0x2222, 0x3333, 0x1111, 0x1111, 0x4444};
    for (size_t i = 0; i < sizeof pads / sizeof pads[0]; i++) replay_tape(RP_PAD, pads[i]);
    replay_tape(RP_KEY, 1);
    replay_tape(RP_KEY, 0);
    a = 0.25f; b = 0.f;
    replay_tape_f2(RP_MOUSE, &a, &b);
    replay_tape(RP_RTC, 0xABCDEF);
    char why[200];
    replay_snap *s = replay_snap_take(400, why, sizeof why);
    CHECK(s != NULL);
    if (!s) { fprintf(stderr, "  why: %s\n", why); return; }
    uint64_t bv = 0, bc = 0;
    CHECK(!strcmp(replay_snap_base(s, &bv, &bc), "C:\\x\\quick.ilbstate"));
    CHECK(bv == 100 && bc == 12345);
    CHECK(replay_snap_changes(s) == 7);   /* pad 2222 3333 1111 4444, key 0, mouse, rtc; key 1 is no change */
    char *t = replay_snap_text(s, "TEST");
    replay_snap_free(s);
    CHECK(t && strstr(t, "base 100 12345\nend 400\n"));
    CHECK(t && strstr(t, "init pad 1111\n") && strstr(t, "init key 1\n"));
    CHECK(t && strstr(t, "\npad 1 0 2222\n") && strstr(t, "\npad 3 0 3333\n") && strstr(t, "\npad 6 0 4444\n"));
    /* play it: the live values are ignored */
    replay_test_reset();
    char err[200] = "";
    CHECK(replay_test_load(t, err, sizeof err) == 0);
    if (err[0]) fprintf(stderr, "  err: %s\n", err);
    CHECK(replay_playing());
    for (size_t i = 0; i < sizeof pads / sizeof pads[0]; i++) CHECK(replay_tape(RP_PAD, 0x9999) == pads[i]);
    CHECK(replay_tape(RP_PAD, 0x9999) == 0x4444);   /* past the tape: the last value */
    CHECK(replay_tape(RP_KEY, 0) == 1);
    CHECK(replay_tape(RP_KEY, 1) == 0);
    a = b = 9.f;
    replay_tape_f2(RP_MOUSE, &a, &b);
    CHECK(a == 0.25f && b == 0.f);
    CHECK(replay_tape(RP_RTC, 0) == 0xABCDEF);
    CHECK(replay_tape(RP_WHEEL, 7) == 0);   /* never recorded: 0 */
    free(t);
    /* a bad tape */
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\npad 5 0 1\npad 4 0 2\n", err, sizeof err) != 0);
    CHECK(strstr(err, "not increasing") != NULL);
    CHECK(replay_test_load("version 2\n", err, sizeof err) != 0);
    CHECK(replay_test_load("nonsense 1 2 3\nbase 1 2\nend 3\n", err, sizeof err) != 0);
}

/* a base while memory cards are out (the DMAs after a quick load) */
static void test_card_out(void) {
    char why[200], err[200] = "";
    for (int left = 60; left >= 0; left -= 30) {   /* at the load, some DMAs later (a state saved then), after it */
        replay_test_reset();
        maple_card_out(0, (uint32_t)left);
        maple_card_out(1, left ? 7 : 0);
        if (left == 60) replay_base_loaded("s.state", 10, 20);
        else replay_base_saved("s.state", 10, 20);
        maple_card_out(0, 5);                      /* what is left at the report does not count */
        replay_tape(RP_PAD, 1);
        replay_snap *s = replay_snap_take(50, why, sizeof why);
        CHECK(s != NULL);
        char *t = s ? replay_snap_text(s, "TEST") : NULL;
        replay_snap_free(s);
        char want[40];
        snprintf(want, sizeof want, "\n# card_out %d 7 0 0\n", left);
        CHECK(t && (left ? strstr(t, want) != NULL : strstr(t, "card_out") == NULL));
        replay_test_reset();
        for (int p = 0; p < 4; p++) maple_card_out(p, 33);   /* of before the load: gone */
        CHECK(t && replay_test_load(t, err, sizeof err) == 0);
        CHECK(maple_card_out_left(0) == (uint32_t)left && maple_card_out_left(1) == (left ? 7u : 0u));
        CHECK(maple_card_out_left(2) == 0 && maple_card_out_left(3) == 0);
        free(t);
    }
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\n# card_out 61 4000000000 -1 60\n", err, sizeof err) == 0);
    for (int p = 0; p < 4; p++) CHECK(maple_card_out_left(p) == 60);
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\n", err, sizeof err) == 0);   /* an older tape */
    for (int p = 0; p < 4; p++) CHECK(maple_card_out_left(p) == 0);
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\n# card_out 1 2\n# card_out of the first card\n", err, sizeof err) == 0);
    for (int p = 0; p < 4; p++) CHECK(maple_card_out_left(p) == 0);   /* a comment like any other */
}

static void test_limits(void) {
    char why[200];
    replay_test_reset();
    CHECK(replay_snap_take(10, why, sizeof why) == NULL);
    CHECK(strstr(why, "no save state") != NULL);
    replay_base_loaded("s.ilbstate", 1000, 1);
    CHECK(replay_snap_take(1000 + 10 * 3600 + 1, why, sizeof why) == NULL);
    CHECK(strstr(why, "minutes before the report") != NULL);
    replay_snap *s = replay_snap_take(1000 + 10 * 3600, why, sizeof why);
    CHECK(s != NULL);
    replay_snap_free(s);
    for (uint32_t i = 0; i <= RP_RING; i++) replay_tape(RP_PAD, i + 1);
    CHECK(replay_snap_take(2000, why, sizeof why) == NULL);
    CHECK(strstr(why, "more input") != NULL);
    replay_base_saved("t.ilbstate", 1500, 2);   /* a new base: the ring reaches it again */
    replay_tape(RP_PAD, 5);
    s = replay_snap_take(2000, why, sizeof why);
    CHECK(s != NULL && replay_snap_changes(s) == 1);
    replay_snap_free(s);
}

/* the picture's aspect travels with the tape (a replay is independent of the
 * display it runs on: report 100613 went out of step headless when a remote
 * session's display was 1512x950) */
static void test_aspect(void) {
    char s[40];
    replay_aspect_spec(1.f, s, sizeof s);
    CHECK(!strcmp(s, "4:3"));
    replay_aspect_spec((16.f / 9.f) / (4.f / 3.f), s, sizeof s);
    CHECK(!strcmp(s, "16:9"));
    replay_aspect_spec((21.f / 9.f) / (4.f / 3.f), s, sizeof s);
    CHECK(!strcmp(s, "21:9"));
    const float odd = (float)(1512.0 / 950.0 / (4.0 / 3.0));   /* a window's own ratio */
    replay_aspect_spec(odd, s, sizeof s);
    CHECK(s[0] == 'x' && strtof(s + 1, NULL) == odd);   /* the factor exactly */
    /* older reports: system.txt's Renderer line */
    CHECK(replay_aspect_from_system("OS: x\nRenderer:    Vulkan (GPU), internal resolution 3x (auto), anti-aliasing "
                                    "MSAA 4x, aspect 1.7778\nDisplays:\n", s, sizeof s) == 1 && !strcmp(s, "16:9"));
    CHECK(replay_aspect_from_system("Renderer: Vulkan, aspect 1.3333\n", s, sizeof s) == 1 && !strcmp(s, "4:3"));
    CHECK(replay_aspect_from_system("Renderer: Vulkan, aspect 1.5916\n", s, sizeof s) == 1 && s[0] == 'x');
    CHECK(replay_aspect_from_system("Renderer: Vulkan\nOther: aspect 1.7778\n", s, sizeof s) == 0);
    CHECK(replay_aspect_from_system(NULL, s, sizeof s) == 0);
    /* the tape: written at the report (the factor then: 4:3 here, ILLBLEED_ASPECT unset), read back */
    replay_test_reset();
    replay_base_saved("b.ilbstate", 10, 20);
    replay_tape(RP_PAD, 1);
    char why[200];
    replay_snap *sn = replay_snap_take(50, why, sizeof why);
    CHECK(sn != NULL);
    char *t = sn ? replay_snap_text(sn, "TEST") : NULL;
    replay_snap_free(sn);
    CHECK(t && strstr(t, "\nend 50\naspect 4:3\n"));
    char err[200] = "";
    replay_test_reset();
    CHECK(t && replay_test_load(t, err, sizeof err) == 0 && !strcmp(replay_tape_aspect(), "4:3"));
    free(t);
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\naspect x1.19373655\n", err, sizeof err) == 0 &&
          !strcmp(replay_tape_aspect(), "x1.19373655"));
    replay_test_reset();
    CHECK(replay_test_load("version 1\nbase 1 2\nend 3\n", err, sizeof err) == 0 && replay_tape_aspect()[0] == 0);
    /* code review D2-3 #4: the aspect at the base, not at the report (a window
     * resized with aspect Auto after the base): the change is said, not taped */
    replay_test_reset();
    const float w169 = (16.f / 9.f) / (4.f / 3.f);
    pvr_set_wide_factor(w169);
    replay_base_saved("b.ilbstate", 10, 20);
    replay_poll(NULL, 11);
    replay_tape(RP_PAD, 1);
    pvr_set_wide_factor(odd);
    replay_poll(NULL, 30);
    replay_poll(NULL, 31);
    sn = replay_snap_take(50, why, sizeof why);
    CHECK(sn != NULL);
    t = sn ? replay_snap_text(sn, "TEST") : NULL;
    replay_snap_free(sn);
    CHECK(t && strstr(t, "\nend 50\naspect 16:9\n"));
    CHECK(t && strstr(t, "# warning: the aspect changed 1 time(s)") && strstr(t, "vblank 30"));
    free(t);
    /* unchanged since the base: no warning; a change before the base does not count */
    replay_test_reset();
    pvr_set_wide_factor(1.f);
    replay_poll(NULL, 5);
    pvr_set_wide_factor(w169);
    replay_poll(NULL, 6);
    replay_base_saved("b.ilbstate", 10, 20);
    replay_tape(RP_PAD, 1);
    replay_poll(NULL, 20);
    sn = replay_snap_take(50, why, sizeof why);
    t = sn ? replay_snap_text(sn, "TEST") : NULL;
    replay_snap_free(sn);
    CHECK(t && strstr(t, "\naspect 16:9\n") && !strstr(t, "warning"));
    free(t);
    /* changed after the last poll, right before the report: counted too */
    replay_test_reset();
    replay_base_saved("b.ilbstate", 10, 20);
    replay_poll(NULL, 20);
    pvr_set_wide_factor(1.f);
    sn = replay_snap_take(50, why, sizeof why);
    t = sn ? replay_snap_text(sn, "TEST") : NULL;
    replay_snap_free(sn);
    CHECK(t && strstr(t, "\naspect 16:9\n") && strstr(t, "changed 1 time(s)"));
    free(t);
    pvr_set_wide_factor(1.f);
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* --bench: the recording cost per read (the emulation thread's cost) */
static void bench(void) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    const int n = 20000000;
    replay_test_reset();
    volatile uint64_t sink = 0;
    QueryPerformanceCounter(&a);
    for (int i = 0; i < n; i++) sink += replay_tape(RP_PAD, 0x8080);   /* unchanged: a compare */
    QueryPerformanceCounter(&b);
    double same = (double)(b.QuadPart - a.QuadPart) * 1e9 / (double)f.QuadPart / n;
    replay_test_reset();
    QueryPerformanceCounter(&a);
    for (int i = 0; i < n; i++) sink += replay_tape(RP_PAD, (uint64_t)i);   /* a change every read: a ring entry */
    QueryPerformanceCounter(&b);
    double chg = (double)(b.QuadPart - a.QuadPart) * 1e9 / (double)f.QuadPart / n;
    printf("replay_tape: %.2f ns per unchanged read, %.2f ns per changed read (ring entry)\n", same, chg);
    /* F12's copy on the emulation thread: a full ring and a typical stretch */
    static const uint32_t sizes[] = {120, 36000, RP_RING - 1};
    for (int k = 0; k < 3; k++) {
        replay_test_reset();
        replay_base_saved("b", 0, 0);
        for (uint32_t i = 0; i < sizes[k]; i++) replay_tape(RP_PAD, i + 1);
        char why[200];
        QueryPerformanceCounter(&a);
        replay_snap *s = replay_snap_take(100, why, sizeof why);
        QueryPerformanceCounter(&b);
        printf("replay_snap_take: %u changes copied in %.3f ms\n", sizes[k], (double)(b.QuadPart - a.QuadPart) * 1e3 / (double)f.QuadPart);
        QueryPerformanceCounter(&a);
        char *txt = replay_snap_text(s, "B");
        QueryPerformanceCounter(&b);
        printf("  (worker) replay_snap_text: %.3f ms, %zu bytes\n", (double)(b.QuadPart - a.QuadPart) * 1e3 / (double)f.QuadPart, txt ? strlen(txt) : 0);
        free(txt);
        replay_snap_free(s);
    }
    replay_test_reset();
}
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    if (argc > 1 && !strcmp(argv[1], "--bench")) { bench(); return 0; }
#endif
    (void)argc; (void)argv;
    test_roundtrip();
    test_card_out();
    test_limits();
    test_aspect();
    replay_test_reset();
    if (fails) { fprintf(stderr, "test_replay: %d failure(s)\n", fails); return 1; }
    printf("test_replay: all passed\n");
    return 0;
}
