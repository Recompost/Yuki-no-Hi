/* test_padthreads: the pad's reader and motor threads (maple_input.c) over
 * fake XInput functions (maple_input_test_xinput), so no real pad is read
 * or driven.
 *
 *   1. reads: a connected pad's state comes through the reader thread
 *   2. reconnect (review 4 A-6): the pad is lost while the motors run, a
 *      stop made while it is away is dropped, the pad comes back; the next
 *      request at the same strength as before is sent (it was not)
 *   3. exit (A-6): the motor thread has taken a non-zero request and is in
 *      its write when the exit path writes 0; the last write the pad gets
 *      is 0 (it was the thread's non-zero one)
 *
 * The A-5 handshake (done signalled before busy is cleared) needs a
 * preemption in a window of about 100 ns and is not tested here. */
#include "sh4rt.h"
#include "hostopt.h"
#include "../src/maple_internal.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_fail, g_pass;
#define CHECK(c, ...)                                                            \
    do {                                                                         \
        if (c) g_pass++;                                                         \
        else { g_fail++; printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)

typedef struct { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } fake_state;
typedef struct { WORD left, right; } fake_vib;

static volatile LONG g_connected = 1;    /* user 0 answers */
static volatile LONG g_writes;            /* XInputSetState calls */
static volatile LONG g_last;              /* the last value written, left << 16 | right */
static volatile LONG g_block_value = -1;  /* a write of this value waits for g_release */
static HANDLE g_entered, g_release;

static DWORD WINAPI fake_get(DWORD user, fake_state *st) {
    if (user != 0 || !g_connected) return ERROR_DEVICE_NOT_CONNECTED;
    memset(st, 0, sizeof *st);
    st->buttons = 0x1000;   /* A */
    st->lx = 1234;
    return ERROR_SUCCESS;
}

static DWORD WINAPI fake_set(DWORD user, fake_vib *v) {
    (void)user;
    LONG val = (LONG)((uint32_t)v->left << 16 | v->right);
    if (val == g_block_value) {
        SetEvent(g_entered);
        WaitForSingleObject(g_release, 5000);
    }
    InterlockedExchange(&g_last, val);
    InterlockedIncrement(&g_writes);
    return ERROR_SUCCESS;
}

/* waits up to ms for the write count to pass n */
static int wait_writes(LONG n, int ms) {
    for (int i = 0; i < ms / 5; i++) {
        if (g_writes > n) return 1;
        Sleep(5);
    }
    return g_writes > n;
}

int main(void) {
    g_entered = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_release = CreateEventW(NULL, TRUE, FALSE, NULL);
    maple_input_test_xinput((void *)fake_get, (void *)fake_set);

    /* 1. a read through the reader thread */
    host_pad p;
    int ok = 0;
    for (int i = 0; i < 50 && !ok; i++) {
        ok = maple_input_xinput(&p) && p.buttons == 0x1000 && p.lx == 1234;
        Sleep(2);
    }
    CHECK(ok, "the fake pad's state comes through the reader thread");

    /* 2. lost and found */
    LONG w = g_writes;
    maple_input_aux_motors(100, 100);
    CHECK(wait_writes(w, 1000) && g_last == (100 << 16 | 100), "a motor request is written (last %08lX)",
          (unsigned long)g_last);
    InterlockedExchange(&g_connected, 0);
    for (int i = 0; i < 20; i++) { maple_input_xinput(&p); Sleep(5); }   /* the reader sees it go */
    CHECK(!maple_input_xinput(&p), "the pad is gone");
    w = g_writes;
    maple_input_aux_motors(0, 0);   /* dropped: no pad */
    Sleep(50);
    CHECK(g_writes == w, "no write while the pad is away");
    InterlockedExchange(&g_connected, 1);
    ok = 0;
    for (int i = 0; i < 300 && !ok; i++) {   /* empty slots are rescanned once a second */
        ok = maple_input_xinput(&p);
        Sleep(5);
    }
    CHECK(ok, "the pad is found again");
    w = g_writes;
    maple_input_aux_motors(100, 100);   /* the same strength as before the loss */
    CHECK(wait_writes(w, 1000) && g_last == (100 << 16 | 100),
          "after a reconnect the same request is sent again (writes %ld -> %ld)", (long)w, (long)g_writes);

    /* 3. exit while the thread is in a non-zero write */
    InterlockedExchange(&g_block_value, 200 << 16 | 200);
    maple_input_aux_motors(200, 200);
    CHECK(WaitForSingleObject(g_entered, 2000) == WAIT_OBJECT_0, "the motor thread is in its write of 200");
    w = g_writes;
    maple_input_shutdown();   /* the exit path: motors off, synchronously */
    CHECK(g_writes == w + 1 && g_last == 0, "the exit path wrote 0 (last %08lX)", (unsigned long)g_last);
    SetEvent(g_release);      /* the thread's write of 200 lands after the exit's 0 */
    Sleep(200);
    CHECK(g_last == 0, "the last write the pad got is 0, not the thread's 200 (last %08lX, %ld writes)",
          (unsigned long)g_last, (long)g_writes);
    w = g_writes;
    maple_input_aux_motors(300, 300);
    Sleep(100);
    CHECK(g_writes == w && g_last == 0, "after the exit nothing is written");

    printf("%s: %d passed, %d failed\n", g_fail ? "FAIL" : "OK", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
#else
int main(void) {
    printf("SKIP: Windows only\n");
    return 77;
}
#endif
