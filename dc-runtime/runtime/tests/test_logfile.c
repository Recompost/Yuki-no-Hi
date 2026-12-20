/* The session log's tee (logfile.c) with an original output that never
 * reads (review M7: a console stuck in a text selection, a launcher that
 * stopped reading its pipe).  The test runs itself as a child whose stderr
 * is a pipe nobody reads; the child writes far more than the pipe holds.
 * Before the fix the tee thread blocked on that pipe, the log file stopped
 * and every later fprintf(stderr) blocked: the child hung.  Now the child
 * must finish quickly and its log file must hold every line. */
#include "sh4rt.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINES 12000   /* ~1 MB: past the 64 KiB pipe and the console's 256 KiB queue */
#define LINE_FMT "[test] line %06d of the log, padded to be a little longer than usual\n"

static int child(void) {
    sh4rt_log_init();
    if (!sh4rt_log_path()) { fprintf(stdout, "child: no log file\n"); return 3; }
    ULONGLONG t0 = GetTickCount64();
    for (int i = 0; i < LINES; i++) fprintf(stderr, LINE_FMT, i);
    ULONGLONG t1 = GetTickCount64();
    sh4rt_log_flush();
    fprintf(stdout, "child: %d lines written in %llu ms, log flushed in %llu ms\n", LINES,
            (unsigned long long)(t1 - t0), (unsigned long long)(GetTickCount64() - t1));
    return 0;
}

/* the size cap and the repeated-line limit (logfile.c): 60 lines of one shape
 * (50 kept, then a count), then about 2 MB of lines of distinct shapes into a
 * 512 KB log, then a last line */
static int child_cap(void) {
    sh4rt_log_init();
    if (!sh4rt_log_path()) { fprintf(stdout, "child: no log file\n"); return 3; }
    for (int i = 0; i < 60; i++) fprintf(stderr, "[rep] repeated line %d\n", i);
    for (int i = 0; i < 20000; i++) {
        char s[5] = {(char)('a' + i / 17576 % 26), (char)('a' + i / 676 % 26), (char)('a' + i / 26 % 26), (char)('a' + i % 26), 0};
        fprintf(stderr, "[fill-%s] a line of a shape of its own, padded to about a hundred bytes long......\n", s);
    }
    fprintf(stderr, "[end] last line\n");
    sh4rt_log_flush();
    return 0;
}

static int run_child(const char *mode, int *code) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 20)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    char exe[MAX_PATH], cmd[MAX_PATH + 32];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" %s", exe, mode);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return 0;
    CloseHandle(wr);
    static char sink[1 << 16];   /* the original output is read here (this child's console copy) */
    DWORD n;
    while (ReadFile(rd, sink, sizeof sink, &n, NULL) && n) {}
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD c = 1;
    GetExitCodeProcess(pi.hProcess, &c);
    *code = (int)c;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    return 1;
}

static int test_cap(const char *tmp) {
    char log[MAX_PATH + 64];
    snprintf(log, sizeof log, "%sstillbleed_test_logcap_%lu.txt", tmp, (unsigned long)GetCurrentProcessId());
    DeleteFileA(log);
    SetEnvironmentVariableA("ILLBLEED_LOG", log);
    SetEnvironmentVariableA("ILLBLEED_LOG_LIMIT", NULL);
    SetEnvironmentVariableA("ILLBLEED_LOG_MAX_KB", "512");
    int code = -1, fail = 0;
    if (!run_child("child_cap", &code) || code != 0) { fprintf(stderr, "FAIL: cap child (exit %d)\n", code); return 1; }
    SetEnvironmentVariableA("ILLBLEED_LOG_MAX_KB", NULL);
    FILE *f = fopen(log, "rb");
    if (!f) { fprintf(stderr, "FAIL: no log file %s\n", log); return 1; }
    static char text[4 << 20];
    size_t len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[len] = 0;
    DeleteFileA(log);
    char prev[MAX_PATH + 64];
    snprintf(prev, sizeof prev, "%sstillbleed_test_logcap_%lu.prev.txt", tmp, (unsigned long)GetCurrentProcessId());
    DeleteFileA(prev);
    struct { const char *what; int want; } checks[] = {
        {"[rep] repeated line 0\n", 1}, {"[rep] repeated line 49\n", 1}, {"[rep] repeated line 50\n", 0},
        {"[log] 10 more lines like this one in that minute were not written to the log: [rep] repeated line 59\n", 1},
        {"[fill-aaaa]", 1}, {"[log] the log has reached", 1}, {"MB of the log left out here so far", 1},
        {"[fill-aouq]", 0},   /* line 10000: in the part left out */
        {"[fill-bdpf]", 1},   /* line 19999: the latest part */
    };
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++)
        if ((strstr(text, checks[i].what) != NULL) != checks[i].want) {
            fprintf(stderr, "FAIL: the capped log %s \"%s\"\n", checks[i].want ? "lacks" : "has", checks[i].what);
            fail = 1;
        }
    if (len > (512u << 10) + 4096) { fprintf(stderr, "FAIL: the capped log is %zu bytes (cap 512 KB)\n", len); fail = 1; }
    /* the last line near the end (only the counts still open come after it) */
    if (len < 300 || !strstr(text + len - 300, "[end] last line\n")) { fprintf(stderr, "FAIL: the capped log does not end with the last line\n"); fail = 1; }
    printf("test_logfile: cap %s (%zu bytes)\n", fail ? "FAILED" : "passed", len);
    return fail;
}

/* the [test] lines of a file: how many are in order, -1 if it is missing */
static int count_lines(const char *path, int *bad) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[256], want[256];
    int next = 0;
    *bad = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "[test] ", 7)) continue;
        snprintf(want, sizeof want, LINE_FMT, next);
        if (strcmp(line, want)) ++*bad;
        next++;
    }
    fclose(f);
    return next;
}

/* the child with its error output going to the file `out` (a launcher that
 * captures the output into a file, or tools/play.ps1), no ILLBLEED_LOG and
 * ILLBLEED_SAVESTATE_DIR=dir (the saves folder, where log.txt goes) */
static int run_to_file(const char *dir, const char *out) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE h = CreateFileA(out, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", out); return 2; }
    SetEnvironmentVariableA("ILLBLEED_LOG", NULL);
    SetEnvironmentVariableA("ILLBLEED_SAVESTATE_DIR", dir);
    char exe[MAX_PATH], cmd[MAX_PATH + 16];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" child", exe);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = h;
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) { CloseHandle(h); return 2; }
    CloseHandle(h);
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, 30000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 9);
    WaitForSingleObject(pi.hProcess, 5000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    SetEnvironmentVariableA("ILLBLEED_SAVESTATE_DIR", NULL);
    return (int)code;
}

/* 1.0.x: with the error output captured into a file of a launcher's own,
 * saves\log.txt was not written (that file was taken as the log) */
static int test_file_output(const char *tmp) {
    char dir[MAX_PATH], out[MAX_PATH + 32], log[MAX_PATH + 32], prev[MAX_PATH + 32];
    snprintf(dir, sizeof dir, "%sdcrt_test_logfile_dir_%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(dir, NULL);
    snprintf(out, sizeof out, "%s\\launcher.txt", dir);
    snprintf(log, sizeof log, "%s\\log.txt", dir);
    snprintf(prev, sizeof prev, "%s\\log.prev.txt", dir);
    int fail = 0, bad = 0, n;
    /* another file: both it and log.txt get every line */
    int code = run_to_file(dir, out);
    if (code != 0) { fprintf(stderr, "FAIL: child (output to a file) exit code %d\n", code); fail = 1; }
    if ((n = count_lines(log, &bad)) != LINES || bad) {
        fprintf(stderr, "FAIL: output to another file: log.txt has %d of %d lines (%d wrong)\n", n, LINES, bad);
        fail = 1;
    }
    if ((n = count_lines(out, &bad)) != LINES || bad) {
        fprintf(stderr, "FAIL: output to another file: that file has %d of %d lines (%d wrong)\n", n, LINES, bad);
        fail = 1;
    }
    /* the output going to log.txt itself (tools/play.ps1): that is the log,
     * each line once, and it is not moved to log.prev.txt under the writer */
    DeleteFileA(prev);
    code = run_to_file(dir, log);
    if (code != 0) { fprintf(stderr, "FAIL: child (output to log.txt) exit code %d\n", code); fail = 1; }
    if ((n = count_lines(log, &bad)) != LINES || bad) {
        fprintf(stderr, "FAIL: output to log.txt itself: it has %d of %d lines (%d wrong)\n", n, LINES, bad);
        fail = 1;
    }
    if (GetFileAttributesA(prev) != INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, "FAIL: output to log.txt itself: log.prev.txt was made\n");
        fail = 1;
    }
    DeleteFileA(out);
    DeleteFileA(log);
    DeleteFileA(prev);
    RemoveDirectoryA(dir);
    return fail;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "child")) return child();
    if (argc > 1 && !strcmp(argv[1], "child_cap")) return child_cap();

    char log[MAX_PATH + 64], tmp[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(log, sizeof log, "%sstillbleed_test_logfile_%lu.txt", tmp, (unsigned long)GetCurrentProcessId());
    DeleteFileA(log);
    SetEnvironmentVariableA("ILLBLEED_LOG", log);
    SetEnvironmentVariableA("ILLBLEED_LOG_LIMIT", "0");   /* every line of one shape: the limit off */

    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 4096)) { fprintf(stderr, "CreatePipe failed\n"); return 2; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);   /* the read end stays here, never read */

    char exe[MAX_PATH], cmd[MAX_PATH + 16];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" child", exe);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "CreateProcess failed (%lu)\n", GetLastError());
        return 2;
    }
    CloseHandle(wr);
    int fail = 0;
    DWORD r = WaitForSingleObject(pi.hProcess, 30000);
    if (r != WAIT_OBJECT_0) {
        fprintf(stderr, "FAIL: the child hangs writing to stderr (the stalled output blocks it)\n");
        TerminateProcess(pi.hProcess, 9);
        WaitForSingleObject(pi.hProcess, 5000);
        fail = 1;
    } else {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        if (code != 0) { fprintf(stderr, "FAIL: child exit code %lu\n", code); fail = 1; }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);

    /* every line in the file, in order */
    FILE *f = fopen(log, "rb");
    if (!f) { fprintf(stderr, "FAIL: no log file %s\n", log); return 1; }
    char line[256], want[256];
    int next = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "[test] ", 7)) continue;
        snprintf(want, sizeof want, LINE_FMT, next);
        if (strcmp(line, want)) { bad++; if (bad < 4) fprintf(stderr, "unexpected: %s", line); }
        next++;
    }
    fclose(f);
    DeleteFileA(log);
    char prev[MAX_PATH + 64];
    snprintf(prev, sizeof prev, "%sstillbleed_test_logfile_%lu.prev.txt", tmp, (unsigned long)GetCurrentProcessId());
    DeleteFileA(prev);
    if (next != LINES || bad) {
        fprintf(stderr, "FAIL: the log file has %d of %d lines (%d wrong)\n", next, LINES, bad);
        fail = 1;
    }
    if (test_file_output(tmp)) fail = 1;
    printf("test_logfile: %s (%d lines in the file)\n", fail ? "FAILED" : "passed", next);
    fail |= test_cap(tmp);
    return fail;
}
