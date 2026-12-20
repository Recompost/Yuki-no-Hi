/* Bug reports (bugreport_fmt.c, settings.c): path redaction, the small
 * formatters of system.txt and report.txt, the options-in-effect text, and
 * the PNG encoder (decoded again here with a minimal inflate). */
#include "bugreport.h"
#include "hostopt.h"
#include "picstrip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_STR(got, want) do { \
    const char *g_ = (got), *w_ = (want); \
    if (!strcmp(g_, w_)) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: \"%s\", expected \"%s\"\n", __FILE__, __LINE__, g_, w_); } \
} while (0)

static void env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

static const char *red(const char *in, const char *profile) {
    static char out[1024];
    bugrep_redact(in, profile, out, sizeof out);
    return out;
}

static void test_redact(void) {
    const char *P = "C:\\Users\\Alice";
    CHECK_STR(red("loaded C:\\Users\\Alice\\repos\\x\\1ST_READ.BIN: 1 bytes", P), "loaded %USERPROFILE%\\repos\\x\\1ST_READ.BIN: 1 bytes");
    CHECK_STR(red("c:/users/ALICE/repos", P), "%USERPROFILE%/repos");                    /* case, forward slashes */
    CHECK_STR(red("C:\\Users\\Alice", P), "%USERPROFILE%");                               /* the profile itself */
    CHECK_STR(red("\"C:\\Users\\Alice\\a b\\c.ini\"", P), "\"%USERPROFILE%\\a b\\c.ini\"");
    CHECK_STR(red("\\\\?\\C:\\Users\\Alice\\x", P), "\\\\?\\%USERPROFILE%\\x");             /* GetFinalPathName form */
    CHECK_STR(red("C:\\Users\\Alice2\\x", P), "%USERPROFILE%\\x");                         /* another user: generic rule */
    CHECK_STR(red("D:\\Users\\someone\\x and E:/Users/other/y", ""), "%USERPROFILE%\\x and %USERPROFILE%/y");
    CHECK_STR(red("C:\\Program Files\\x C:\\Users\\ end", P), "C:\\Program Files\\x C:\\Users\\ end");   /* no name: kept */
    CHECK_STR(red("no paths here, Users and C: alone", P), "no paths here, Users and C: alone");
    CHECK_STR(red("XC:\\Users\\Alice\\x", ""), "XC:\\Users\\Alice\\x");                    /* not a path start */
    /* a profile elsewhere, with a space in the name */
    CHECK_STR(red("D:\\Profiles\\John Smith\\Desktop\\f.txt", "D:\\Profiles\\John Smith\\"), "%USERPROFILE%\\Desktop\\f.txt");
    CHECK_STR(red("D:\\Profiles\\John Smithers\\f", "D:\\Profiles\\John Smith"), "D:\\Profiles\\John Smithers\\f");
    /* MSYS / Cygwin / WSL forms */
    CHECK_STR(red("/c/Users/Alice/repos and /mnt/d/Users/x/y", P), "%USERPROFILE%/repos and %USERPROFILE%/y");
    CHECK_STR(red("/cygdrive/c/Users/Alice/a", ""), "%USERPROFILE%/a");
    CHECK_STR(red("/usr/bin and /c/Program Files", P), "/usr/bin and /c/Program Files");
    /* the user name as a folder outside the profile (exe, VMU, environment values) */
    CHECK_STR(red("exe D:\\Alice\\Games\\illbleed.exe", P), "exe D:\\%USERNAME%\\Games\\illbleed.exe");
    CHECK_STR(red("vmu E:/alice/saves; F:\\Alice", P), "vmu E:/%USERNAME%/saves; F:\\%USERNAME%");
    CHECK_STR(red("D:\\Alicex\\a D:\\xAlice\\b Alice\\c", P), "D:\\Alicex\\a D:\\xAlice\\b Alice\\c");   /* only whole folders */
    CHECK_STR(red("D:\\John Smith\\f", "D:\\Profiles\\John Smith"), "D:\\%USERNAME%\\f");
    /* truncation */
    char small[8];
    size_t n = bugrep_redact("C:\\Users\\Alice\\x", P, small, sizeof small);
    CHECK(n == 7 && strlen(small) == 7);
    char name[64];
    CHECK_STR(bugrep_profile_user("C:\\Users\\Alice", name, sizeof name), "Alice");
    CHECK_STR(bugrep_profile_user("C:\\Users\\Alice\\", name, sizeof name), "Alice");
    CHECK_STR(bugrep_profile_user("", name, sizeof name), "");
    /* the real profile of this machine (whatever it is) is never left in */
    const char *up = getenv("USERPROFILE");
    if (up && *up) {
        char line[1200], user[256];
        snprintf(line, sizeof line, "exe %s\\repos\\illbleed.exe ok", up);
        const char *r = red(line, up);
        bugrep_profile_user(up, user, sizeof user);
        CHECK(!strstr(r, up) && (!user[0] || !strstr(r, user)) && strstr(r, "%USERPROFILE%\\repos"));
    }
}

/* review M3: every form of the user's names (fake names only) */
static const char *red_names(const char *in, const bugrep_names *nm) {
    static char out[1024];
    bugrep_redact_names(in, nm, out, sizeof out);
    return out;
}

static void test_redact_names(void) {
    bugrep_names nm;
    /* a name with a space: the generic Users rule runs to the separator */
    bugrep_names_init(&nm);
    CHECK_STR(red_names("disc C:\\Users\\Jane Q\\Games\\ib.chd ok", &nm), "disc %USERPROFILE%\\Games\\ib.chd ok");
    CHECK_STR(red_names("E:/Users/Jane Q Public/x", &nm), "%USERPROFILE%/x");
    CHECK_STR(red_names("cannot open C:\\Users\\jdoe is missing", &nm), "cannot open %USERPROFILE% is missing");
    CHECK_STR(red_names("C:\\Users\\Jane Q", &nm), "%USERPROFILE% Q");   /* no separator after: the old rule */
    /* the same profile in two encodings: "Jos\xc3\xa9 Q" (UTF-8) and "Jos\xe9 Q" (ANSI) */
    bugrep_names_init(&nm);
    bugrep_names_add_profile(&nm, "D:\\Profiles\\Jos\xe9 Q");
    bugrep_names_add_profile(&nm, "D:\\Profiles\\Jos\xc3\xa9 Q");
    CHECK_STR(red_names("a D:\\Profiles\\Jos\xc3\xa9 Q\\x b D:\\Profiles\\Jos\xe9 Q\\y", &nm),
              "a %USERPROFILE%\\x b %USERPROFILE%\\y");
    CHECK_STR(red_names("F:\\Jos\xc3\xa9 Q\\Games and G:\\Jos\xe9 Q\\z", &nm), "F:\\%USERNAME%\\Games and G:\\%USERNAME%\\z");
    /* a profile leaf with a domain suffix, and the account name as given */
    bugrep_names_init(&nm);
    bugrep_names_add_profile(&nm, "C:\\Users\\jdoe.CORP");
    CHECK_STR(red_names("D:\\jdoe\\STILLBLEED\\game\\illbleed.exe", &nm), "D:\\%USERNAME%\\STILLBLEED\\game\\illbleed.exe");
    CHECK_STR(red_names("D:\\jdoe.CORP\\x", &nm), "D:\\%USERNAME%\\x");
    CHECK_STR(red_names("D:\\jdoex\\x D:\\x.jdoe\\y", &nm), "D:\\jdoex\\x D:\\x.jdoe\\y");   /* whole folders only */
    bugrep_names_init(&nm);
    bugrep_names_add_user(&nm, "qsmith");
    CHECK_STR(red_names("E:\\Games\\qsmith\\saves\\log.txt", &nm), "E:\\Games\\%USERNAME%\\saves\\log.txt");
    bugrep_names_add_user(&nm, "q");   /* one letter: ignored */
    CHECK_STR(red_names("E:\\q\\x", &nm), "E:\\q\\x");
    /* Proton / Wine: the Linux home */
    bugrep_names_init(&nm);
    CHECK_STR(red_names("disc Z:\\home\\jdoe\\Games\\ib.gdi", &nm), "disc %USERPROFILE%\\Games\\ib.gdi");
    CHECK_STR(red_names("\\\\?\\Z:\\home\\jdoe\\x", &nm), "\\\\?\\%USERPROFILE%\\x");
    CHECK_STR(red_names("cwd /home/jdoe/.steam/x and z:/home/jdoe", &nm), "cwd %USERPROFILE%/.steam/x and %USERPROFILE%");
    CHECK_STR(red_names("game/home/jdoe and D:\\x\\home\\y", &nm), "game/home/jdoe and D:\\x\\home\\y");   /* not at a root */
    /* a user named like an ordinary folder: only inside rooted paths */
    bugrep_names_init(&nm);
    bugrep_names_add_profile(&nm, "C:\\Users\\data");
    bugrep_names_add_user(&nm, "saves");
    CHECK_STR(red_names("[gdfs] read data\\AMAZON\\x and saves\\log.txt", &nm), "[gdfs] read data\\AMAZON\\x and saves\\log.txt");
    CHECK_STR(red_names("[gdfs] game\\data\\x, game\\saves\\y", &nm), "[gdfs] game\\data\\x, game\\saves\\y");
    CHECK_STR(red_names("vmu D:\\data\\x; E:\\STILLBLEED\\saves\\vmu.bin", &nm),
              "vmu D:\\%USERNAME%\\x; E:\\STILLBLEED\\%USERNAME%\\vmu.bin");
    CHECK_STR(red_names("\\\\server\\saves\\x", &nm), "\\\\server\\%USERNAME%\\x");
    CHECK_STR(red_names("..\\saves\\x and .\\saves\\y", &nm), "..\\saves\\x and .\\saves\\y");   /* relative */
    /* review round 2 N1: a path glued to "(", "=" or a one-letter option */
    bugrep_names_init(&nm);
    bugrep_names_add_user(&nm, "jdoe");
    CHECK_STR(red_names("[maple] VMU (D:\\jdoe\\x)", &nm), "[maple] VMU (D:\\%USERNAME%\\x)");
    CHECK_STR(red_names("ILLBLEED_VMU=D:\\jdoe\\x", &nm), "ILLBLEED_VMU=D:\\%USERNAME%\\x");
    CHECK_STR(red_names("clang -ID:\\jdoe\\x -c a.c", &nm), "clang -ID:\\%USERNAME%\\x -c a.c");
    CHECK_STR(red_names("-fprofile-instr-use=D:\\jdoe\\x.profdata", &nm), "-fprofile-instr-use=D:\\%USERNAME%\\x.profdata");
    CHECK_STR(red_names("cl /ID:\\jdoe\\x and -I/srv/jdoe/y and '/srv/jdoe/z'", &nm),
              "cl /ID:\\%USERNAME%\\x and -I/srv/%USERNAME%/y and '/srv/%USERNAME%/z'");
    CHECK_STR(red_names("x=\"D:\\jdoe\\\" (E:/jdoe) f(D:\\jdoe)", &nm), "x=\"D:\\%USERNAME%\\\" (E:/%USERNAME%) f(D:\\%USERNAME%)");
    CHECK_STR(red_names("abcD:\\jdoe\\x and my\\jdoe\\y and -IXD:\\jdoe", &nm), "abcD:\\jdoe\\x and my\\jdoe\\y and -IXD:\\jdoe");   /* not a path start */
    /* the profile and Users / home rules after "(", "=" and an option, and POSIX homes (N10) */
    bugrep_names_init(&nm);
    bugrep_names_add_profile(&nm, "C:\\Users\\jdoe");
    CHECK_STR(red_names("(C:\\Users\\jdoe\\x) KEY=C:\\Users\\jdoe\\y -IC:\\Users\\jdoe\\z", &nm),
              "(%USERPROFILE%\\x) KEY=%USERPROFILE%\\y -I%USERPROFILE%\\z");
    bugrep_names_init(&nm);
    CHECK_STR(red_names("HOME=/home/jdoe\nand /Users/jdoe/Library (/home/jdoe/x)", &nm),
              "HOME=%USERPROFILE%\nand %USERPROFILE%/Library (%USERPROFILE%/x)");
    CHECK_STR(red_names("srv/Users/jdoe and a_/home/jdoe", &nm), "srv/Users/jdoe and a_/home/jdoe");
    /* the wrapper keeps its behaviour with a fake profile */
    CHECK_STR(red("exe D:\\jdoe\\x.exe", "C:\\Users\\jdoe.CORP"), "exe D:\\%USERNAME%\\x.exe");
#ifdef _WIN32
    /* this machine's names, from the environment, never left in */
    bugrep_names_from_env(&nm);
    const char *up = getenv("USERPROFILE"), *un = getenv("USERNAME");
    if (up && *up && un && strlen(un) >= 2) {
        char line[1200];
        snprintf(line, sizeof line, "exe %s\\x and D:\\%s\\y", up, un);
        const char *r = red_names(line, &nm);
        CHECK(!strstr(r, up) && !strstr(r, un));
    }
#endif
}

static void test_format(void) {
    char b[64];
    bugrep_bytes(17179869184ull, b, sizeof b);
    CHECK_STR(b, "16.0 GiB");
    bugrep_bytes(536870912ull, b, sizeof b);
    CHECK_STR(b, "512 MiB");
    bugrep_bytes(1536, b, sizeof b);
    CHECK_STR(b, "1.5 KiB");
    bugrep_bytes(12, b, sizeof b);
    CHECK_STR(b, "12 bytes");
    bugrep_vk_driver_version(0x10DE, (566u << 22) | (36u << 14), b, sizeof b);
    CHECK_STR(b, "566.36");
    bugrep_vk_driver_version(0x10DE, (560u << 22) | (94u << 14) | 5u, b, sizeof b);
    CHECK_STR(b, "560.94");
    bugrep_vk_driver_version(0x8086, (101u << 14) | 6079u, b, sizeof b);
    CHECK_STR(b, "101.6079");
    bugrep_vk_driver_version(0x1002, (2u << 22) | (0u << 12) | 302u, b, sizeof b);
    CHECK_STR(b, "2.0.302");
    bugrep_windows_name("Windows 10 Pro", 26100, b, sizeof b);
    CHECK_STR(b, "Windows 11 Pro");
    bugrep_windows_name("Windows 10 Home", 19045, b, sizeof b);
    CHECK_STR(b, "Windows 10 Home");
    bugrep_windows_name("", 22631, b, sizeof b);
    CHECK_STR(b, "Windows");
    bugrep_folder_name(2026, 12, 8, 9, 5, 7, b, sizeof b);
    CHECK_STR(b, "STILLBLEED-report-20261208-090507");
    {   /* report.txt's request: STILLBLEED's as released with a tracker; none of GitHub without one */
        char r[600];
        bugrep_report_request(1, "STILLBLEED-report-20261208-090507", r, sizeof r);
        CHECK_STR(r, "Please answer the three questions below (here, or in the GitHub issue form:\n"
                     "Settings (F1) > Help > \"Open a bug report on GitHub\"), then send "
                     "STILLBLEED-report-20261208-090507.zip\n(see \"Reporting bugs\" in README.md).\n\n");
        bugrep_report_request(0, "Yuki no Hi-report-20261208-090507", r, sizeof r);
        CHECK(strstr(r, "send Yuki no Hi-report-20261208-090507.zip\nto whoever gave you this build") != NULL);
        CHECK(strstr(r, "\"Reporting bugs\" in README.md") != NULL);
        CHECK(!strstr(r, "GitHub") && !strstr(r, "issue") && !strstr(r, "STILLBLEED"));
    }
    float v[5] = {1, 2, 3, 4, 10};
    CHECK(bugrep_pct(v, 5, 0.5) == 3.f && bugrep_pct(v, 5, 1.0) == 10.f && bugrep_pct(v, 5, 0.0) == 1.f);
    CHECK(bugrep_pct(v, 0, 0.5) == 0.f);
    CHECK(stillbleed_version[0] != 0 && stillbleed_build_info[0] != 0);
}

/* the options in effect (settings.txt): every key once, the preset first,
 * a variable-set option marked */
static void test_active(void) {
    env("ILLBLEED_INI", "none");
    env("ILLBLEED_VOLUME", "55");
    hostopt_reload();
    static char t[16384];
    size_t n = hostopt_format_active(t, sizeof t);
    CHECK(n == strlen(t) && n > 200);
    CHECK(!strncmp(t, "preset = ", 9));
    CHECK(strstr(t, "\nvolume = 55    # set by ILLBLEED_VOLUME\n") != NULL);
    CHECK(strstr(t, "\naspect = 4:3\n") != NULL);
    CHECK(strstr(t, "trap_rumble") == NULL);   /* the old alias is not listed */
    char small[40];
    n = hostopt_format_active(small, sizeof small);
    CHECK(n < sizeof small && strlen(small) == n);   /* whole lines only */
    env("ILLBLEED_VOLUME", NULL);
    hostopt_reload();
}

/* ---- PNG: a minimal inflate (stored + fixed Huffman blocks, what the
 * encoder writes) to check the pixels come back ---- */
typedef struct { const uint8_t *p; size_t n, pos; uint32_t bit; } br;
static int getbit(br *b) {
    if (b->pos >= b->n) return -1;
    int v = (b->p[b->pos] >> b->bit) & 1;
    if (++b->bit == 8) { b->bit = 0; b->pos++; }
    return v;
}
static int getbits(br *b, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) { int x = getbit(b); if (x < 0) return -1; v |= x << i; }
    return v;
}
static int fixed_sym(br *b) {   /* Huffman codes are read MSB first */
    int code = 0;
    for (int len = 1; len <= 9; len++) {
        int x = getbit(b);
        if (x < 0) return -1;
        code = code << 1 | x;
        if (len == 7 && code <= 0x17) return 256 + code;
        if (len == 8 && code >= 0x30 && code <= 0xBF) return code - 0x30;
        if (len == 8 && code >= 0xC0 && code <= 0xC7) return 280 + code - 0xC0;
        if (len == 9 && code >= 0x190) return 144 + code - 0x190;
    }
    return -1;
}
static size_t inflate_any(const uint8_t *z, size_t zn, uint8_t *out, size_t cap, int zlib) {
    static const int lb[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int le[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int db[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const int de[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    if (zlib && (zn < 6 || (z[0] & 15) != 8 || ((z[0] << 8) | z[1]) % 31)) return 0;
    br b = {z + (zlib ? 2 : 0), zn - (zlib ? 2 : 0), 0, 0};
    size_t n = 0;
    for (;;) {
        int final = getbit(&b), type = getbits(&b, 2);
        if (final < 0 || type < 0) return 0;
        if (type == 0) {
            if (b.bit) { b.bit = 0; b.pos++; }
            if (b.pos + 4 > b.n) return 0;
            size_t len = b.p[b.pos] | b.p[b.pos + 1] << 8;
            b.pos += 4;
            if (b.pos + len > b.n || n + len > cap) return 0;
            memcpy(out + n, b.p + b.pos, len);
            n += len;
            b.pos += len;
        } else if (type == 1) {
            for (;;) {
                int s = fixed_sym(&b);
                if (s < 0) return 0;
                if (s < 256) { if (n >= cap) return 0; out[n++] = (uint8_t)s; continue; }
                if (s == 256) break;
                s -= 257;
                if (s >= 29) return 0;
                int len = lb[s] + getbits(&b, le[s]);
                int dc = 0;
                for (int i = 0; i < 5; i++) dc = dc << 1 | getbit(&b);
                if (dc >= 30) return 0;
                int dist = db[dc] + getbits(&b, de[dc]);
                if ((size_t)dist > n || n + (size_t)len > cap) return 0;
                for (int i = 0; i < len; i++, n++) out[n] = out[n - (size_t)dist];
            }
        } else {
            return 0;
        }
        if (final) break;
    }
    return n;
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t crc(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}
static int pa(int a, int b, int c) {
    int p = a + b - c, x = abs(p - a), y = abs(p - b), z = abs(p - c);
    return x <= y && x <= z ? a : y <= z ? b : c;
}

static void png_roundtrip(int w, int h, unsigned seed, int kind) {
    uint32_t *px = (uint32_t *)malloc((size_t)w * h * 4);
    unsigned s = seed;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            s = s * 1103515245u + 12345u;
            uint32_t c = kind == 0 ? (uint32_t)((x * 255 / (w > 1 ? w - 1 : 1)) << 16 | (y * 7 & 255) << 8 | ((x ^ y) & 255))
                       : kind == 1 ? (s >> 8) : (x / 8 % 2 ? 0x00FF2010u : 0x00102030u);
            px[(size_t)y * w + x] = 0xFF000000u | c;
        }
    size_t n = 0;
    uint8_t *png = bugrep_png(px, w, h, &n);
    CHECK(png && n > 57);
    if (!png) { free(px); return; }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    CHECK(!memcmp(png, sig, 8));
    size_t at = 8, zn = 0;
    uint8_t *z = (uint8_t *)malloc(n);
    int seen_ihdr = 0, seen_iend = 0, crc_ok = 1;
    while (at + 12 <= n) {
        uint32_t len = be32(png + at);
        if (at + 12 + len > n) { crc_ok = 0; break; }
        if (crc(png + at + 4, len + 4) != be32(png + at + 8 + len)) crc_ok = 0;
        if (!memcmp(png + at + 4, "IHDR", 4)) {
            seen_ihdr = be32(png + at + 8) == (uint32_t)w && be32(png + at + 12) == (uint32_t)h && png[at + 16] == 8 &&
                        png[at + 17] == 2;
        } else if (!memcmp(png + at + 4, "IDAT", 4)) {
            memcpy(z + zn, png + at + 8, len);
            zn += len;
        } else if (!memcmp(png + at + 4, "IEND", 4)) {
            seen_iend = 1;
        }
        at += 12 + len;
    }
    CHECK(crc_ok && seen_ihdr && seen_iend && at == n);
    size_t row = (size_t)w * 3, rn = (size_t)h * (row + 1);
    uint8_t *raw = (uint8_t *)malloc(rn + 1);
    size_t got = inflate_any(z, zn, raw, rn + 1, 1);
    CHECK(got == rn);
    /* adler-32 at the end of the zlib stream */
    uint32_t a = 1, bb = 0;
    for (size_t i = 0; i < got; i++) { a = (a + raw[i]) % 65521u; bb = (bb + a) % 65521u; }
    CHECK(zn >= 4 && be32(z + zn - 4) == (bb << 16 | a));
    int pix_ok = got == rn;
    uint8_t *prev = (uint8_t *)calloc(1, row), *cur = (uint8_t *)malloc(row);
    for (int y = 0; y < h && pix_ok; y++) {
        const uint8_t *r = raw + (size_t)y * (row + 1);
        int f = r[0];
        for (size_t k = 0; k < row; k++) {
            int left = k >= 3 ? cur[k - 3] : 0, up = prev[k], ul = k >= 3 ? prev[k - 3] : 0, v = r[1 + k];
            if (f == 1) v += left;
            else if (f == 2) v += up;
            else if (f == 3) v += (left + up) / 2;
            else if (f == 4) v += pa(left, up, ul);
            else if (f != 0) pix_ok = 0;
            cur[k] = (uint8_t)v;
        }
        for (int x = 0; x < w; x++) {
            uint32_t c = px[(size_t)y * w + x];
            if (cur[x * 3] != (uint8_t)(c >> 16) || cur[x * 3 + 1] != (uint8_t)(c >> 8) || cur[x * 3 + 2] != (uint8_t)c) pix_ok = 0;
        }
        uint8_t *t = prev; prev = cur; cur = t;
    }
    CHECK(pix_ok);
    if (kind == 2) CHECK(n < (size_t)w * h);   /* flat stripes compress well */
    free(prev);
    free(cur);
    free(raw);
    free(z);
    free(png);
    free(px);
}

static void test_png(void) {
    png_roundtrip(1, 1, 1, 0);
    png_roundtrip(37, 23, 7, 0);
    png_roundtrip(64, 40, 9, 1);       /* noise: mostly literals */
    png_roundtrip(640, 480, 3, 2);     /* long matches */
    png_roundtrip(301, 7, 11, 0);
    size_t n;
    CHECK(bugrep_png(NULL, 4, 4, &n) == NULL);
    uint32_t one = 0;
    CHECK(bugrep_png(&one, 0, 1, &n) == NULL);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void test_zip(void) {
    /* text that deflates, a short entry stored, a binary blob that does not shrink */
    size_t tn = 20000, bn = 3000;
    char *text = (char *)malloc(tn + 1);
    for (size_t i = 0; i < tn; i++) text[i] = "[bugreport] the quick brown fox 0123456789\n"[i % 43];
    text[tn] = 0;
    uint8_t *blob = (uint8_t *)malloc(bn);
    unsigned s = 5;
    for (size_t i = 0; i < bn; i++) { s = s * 1103515245u + 12345u; blob[i] = (uint8_t)(s >> 16); }
    bugrep_zip_entry e[3] = {{"R/report.txt", text, tn, 1}, {"R/short.txt", "hi", 2, 1}, {"R/screenshot.png", blob, bn, 1}};
    size_t zn = 0;
    uint8_t *z = bugrep_zip(e, 3, 2026, 12, 8, 14, 3, 22, &zn);
    CHECK(z != NULL && zn > 22);
    if (!z) { free(text); free(blob); return; }
    const uint8_t *eo = z + zn - 22;
    CHECK(le32(eo) == 0x06054B50u && le16(eo + 8) == 3 && le16(eo + 10) == 3);
    uint32_t cd = le32(eo + 16), cds = le32(eo + 12);
    CHECK(cd + cds + 22 == zn);
    size_t at = cd;
    int ok = 1;
    for (int i = 0; i < 3 && ok; i++) {
        const uint8_t *c = z + at;
        ok &= le32(c) == 0x02014B50u;
        int method = le16(c + 10);
        uint32_t crc_ = le32(c + 16), csz = le32(c + 20), usz = le32(c + 24), nl = le16(c + 28), off = le32(c + 42);
        ok &= nl == strlen(e[i].name) && !memcmp(c + 46, e[i].name, nl) && usz == e[i].size;
        ok &= le16(c + 12) == (14 << 11 | 3 << 5 | 11) && le16(c + 14) == ((2026 - 1980) << 9 | 12 << 5 | 8);
        const uint8_t *l = z + off;
        ok &= le32(l) == 0x04034B50u && le32(l + 14) == crc_ && le32(l + 18) == csz && le16(l + 26) == nl;
        const uint8_t *data = l + 30 + nl;
        uint8_t *out = (uint8_t *)malloc(usz + 1);
        size_t got = method == 8 ? inflate_any(data, csz, out, usz + 1, 0) : (method == 0 && csz == usz ? (memcpy(out, data, usz), usz) : 0);
        ok &= got == usz && !memcmp(out, e[i].data, usz) && crc(out, usz) == crc_;
        if (i == 0) ok &= method == 8 && csz < usz / 4;   /* repetitive text deflates */
        if (i == 1) ok &= method == 0;                    /* too short to bother */
        if (i == 2) ok &= method == 0;                    /* noise: stored */
        free(out);
        at += 46 + nl;
    }
    CHECK(ok);
    free(z);
    free(text);
    free(blob);
    CHECK(bugrep_zip(e, 0, 2026, 1, 1, 0, 0, 0, &zn) == NULL);
}

static void test_url(void) {
    static char u[BUGREP_URL_MAX + 64];
    const bugrep_kv kv[] = {{"version", "v0.7.9"}, {"launcher", ""}, {"os", "Windows 11 Pro 24H2 (build 26100.1)"},
                            {"gpu", "NVIDIA GeForce RTX 3080, driver 566.36 & co/=?#"}};
    /* the placeholder owner: no URL */
    CHECK(!bugrep_repo_set("OWNER/STILLBLEED") && !bugrep_repo_set("") && !bugrep_repo_set(NULL) && !bugrep_repo_set("x/"));
    CHECK(bugrep_repo_set("someone/STILLBLEED") && bugrep_repo_set("OWNERX/STILLBLEED"));
    CHECK(bugrep_issue_url("OWNER/STILLBLEED", kv, 4, u, sizeof u) == 0 && u[0] == 0);
    CHECK(bugrep_issue_url(STILLBLEED_GITHUB_REPO, kv, 4, u, sizeof u) == (bugrep_repo_set(STILLBLEED_GITHUB_REPO) ? strlen(u) : 0));
    size_t n = bugrep_issue_url("someone/STILLBLEED", kv, 4, u, sizeof u);
    CHECK_STR(u, "https://github.com/someone/STILLBLEED/issues/new?template=bug_report.yml&version=v0.7.9"
                 "&os=Windows%2011%20Pro%2024H2%20%28build%2026100.1%29"
                 "&gpu=NVIDIA%20GeForce%20RTX%203080%2C%20driver%20566.36%20%26%20co%2F%3D%3F%23");
    CHECK(n == strlen(u));
    /* UTF-8 is encoded byte by byte */
    const bugrep_kv utf[] = {{"cpu", "Caf\xC3\xA9"}};
    bugrep_issue_url("a/b", utf, 1, u, sizeof u);
    CHECK(strstr(u, "&cpu=Caf%C3%A9") != NULL);
    /* the length cap: a field that does not fit is left out, the rest stays */
    static char big[9000];
    memset(big, 'x', sizeof big - 1);
    const bugrep_kv kb[] = {{"version", "v1"}, {"performance", big}, {"ram", "16.0 GiB"}};
    n = bugrep_issue_url("a/b", kb, 3, u, sizeof u);
    CHECK(n <= BUGREP_URL_MAX && strstr(u, "&version=v1&ram=16.0%20GiB") && !strstr(u, "performance"));
    big[7900] = 0;   /* fits alone, but not with what came before: still capped */
    n = bugrep_issue_url("a/b", kb, 3, u, sizeof u);
    CHECK(n <= BUGREP_URL_MAX && n == strlen(u));
    char small[80];
    n = bugrep_issue_url("a/b", kv, 4, small, sizeof small);   /* a small buffer: only what fits */
    CHECK(n < sizeof small && n == strlen(small) && !strncmp(small, "https://github.com/a/b/issues/new?template=bug_report.yml", 57));
}

/* the picture strip (picstrip.c): sampling to the frame size, the ring's
 * order across a wrap, the freeze (writers skip), the sheet's tiles and the
 * index text */
static void test_strip(void) {
    int w, h;
    picstrip_fit(4.f / 3.f, &w, &h);
    CHECK(w == 320 && h == 240);
    picstrip_fit(16.f / 9.f, &w, &h);
    CHECK(w == 320 && h == 180);
    picstrip_fit(0.5f, &w, &h);   /* tall: limited by the height */
    CHECK(w == 120 && h == 240);
    picstrip_test_reset(8, 1);
    picstrip_snap s;
    CHECK(picstrip_freeze() == 0 && !picstrip_snapshot(&s));
    picstrip_thaw();
    /* 11 frames into a ring of 8: frames 3..10 kept, oldest first */
    static uint32_t pic[640 * 480];
    for (int f = 0; f < 11; f++) {
        for (int i = 0; i < 640 * 480; i++) pic[i] = 0xFF000000u | (uint32_t)f << 16 | (uint32_t)(i % 640 < 320 ? 0x00 : 0xFF);
        picstrip_meta m;
        memset(&m, 0, sizeof m);
        m.vblank = 1000 + (uint64_t)f;
        m.render = 500 + (uint64_t)f / 2;
        m.seq = (uint64_t)f + 1;
        m.host_ms = 10000.0 + f * 16.7;
        m.slot = f & 1;
        m.src = 'P';
        picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &m);
    }
    CHECK(picstrip_bytes() == (size_t)8 * 320 * 240 * 4);
    CHECK(picstrip_freeze() == 8);
    picstrip_meta late;
    memset(&late, 0, sizeof late);
    late.vblank = 9999;
    picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);   /* frozen: skipped */
    CHECK(picstrip_snapshot(&s) == 8 && s.n == 8);
    int order = 1;
    for (int i = 0; i < 8; i++) order &= s.meta[i].vblank == 1003 + (uint64_t)i && s.meta[i].w == 320 && s.meta[i].h == 240;
    CHECK(order);
    /* frame 0 of the snapshot is picture 3: red 3, left half 0x00, right 0xFF (sampled at pixel centres) */
    CHECK(s.px[0] == 0xFF030000u && s.px[319] == 0xFF0300FFu && s.px[159] == 0xFF030000u && s.px[160] == 0xFF0300FFu);
    const uint32_t *f7 = s.px + (size_t)7 * 320 * 240;
    CHECK(f7[239 * 320] == 0xFF0A0000u);
    int sw, sh;
    uint32_t *sheet = picstrip_sheet(&s, 3, &sw, &sh);   /* 3 across: 3 rows (8 frames) */
    CHECK(sheet && sw == 3 * 322 - 2 && sh == 3 * 242 - 2);
    if (sheet) {
        CHECK(sheet[0] == 0xFF030000u);                       /* tile 0 at the top left */
        CHECK(sheet[320] == 0xFF202020u);                     /* the gap */
        CHECK(sheet[(size_t)242 * sw + 322] == 0xFF070000u);  /* tile 4: row 1, column 1 = picture 7 */
        CHECK(sheet[(size_t)(sh - 1) * sw + (sw - 1)] == 0xFF202020u);   /* no tile 8 */
        free(sheet);
    }
    char *t = picstrip_index_text(&s, 3, "TEST", 1011, 10000.0 + 11 * 16.7);
    CHECK(t && strstr(t, "the last 8 pictures") && strstr(t, "made at guest vblank 1011") &&
          strstr(t, "the picture handed to the presenter"));
    /* tile 0: row 0 col 0, picture 3: vblank 1003, render 501, seq 4 */
    CHECK(t && strstr(t, "\n     0   0   0    -133.6       1003        501          4       0    1  P  320x240\n"));
    free(t);
    picstrip_thaw();
    /* thawed: writing again */
    picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    CHECK(picstrip_freeze() == 8 && picstrip_snapshot(&s) == 8 && s.meta[7].vblank == 9999);
    picstrip_thaw();
    /* paused (Settings, the quick menu): the paused pictures take one tile,
     * the newest one, so the pictures from before the pause stay (0.5.4: 2 s
     * of one paused frame) */
    picstrip_test_reset(8, 1);
    for (int f = 0; f < 5; f++) {   /* before the pause: vblanks 100..104 */
        late.vblank = 100 + (uint64_t)f;
        picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    }
    picstrip_set_paused(1);
    for (int f = 0; f < 40; f++) {   /* paused: 40 pictures of the paused frame with the menu */
        late.vblank = 105;
        late.seq = 1000 + (uint64_t)f;
        picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    }
    CHECK(picstrip_freeze() == 6 && picstrip_snapshot(&s) == 6);
    CHECK(s.meta[0].vblank == 100 && s.meta[4].vblank == 104 && s.meta[4].paused == 0);
    CHECK(s.meta[5].vblank == 105 && s.meta[5].seq == 1039 && s.meta[5].paused == 40);   /* the newest paused one */
    t = picstrip_index_text(&s, 10, "TEST", 105, 0);
    CHECK(t && strstr(t, "  paused 40\n") && strstr(t, "pictures from before the pause stay"));
    free(t);
    picstrip_thaw();
    picstrip_set_paused(0);
    for (int f = 0; f < 2; f++) {   /* resumed: new tiles again */
        late.vblank = 106 + (uint64_t)f;
        late.seq = 0;
        picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    }
    CHECK(picstrip_freeze() == 8 && picstrip_snapshot(&s) == 8);
    CHECK(s.meta[0].vblank == 100 && s.meta[5].paused == 40 && s.meta[6].vblank == 106 && s.meta[6].paused == 0 &&
          s.meta[7].vblank == 107);
    picstrip_thaw();
    /* a second pause starts a tile of its own */
    picstrip_set_paused(1);
    late.vblank = 200;
    picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    CHECK(picstrip_freeze() == 8 && picstrip_snapshot(&s) == 8 && s.meta[7].vblank == 200 && s.meta[7].paused == 2 &&
          s.meta[6].vblank == 107);
    picstrip_thaw();
    picstrip_set_paused(0);
    /* turned off: no frames, memory freed */
    picstrip_test_reset(8, 0);
    picstrip_put_argb_scaled(pic, 640, 480, 4.f / 3.f, &late);
    CHECK(picstrip_bytes() == 0 && picstrip_freeze() == 0);
    picstrip_thaw();
    t = picstrip_index_text(NULL, 10, "TEST", 0, 0);
    CHECK(t && strstr(t, "no picture strip"));
    free(t);
    picstrip_test_reset(0, -1);
}

int main(void) {
    test_strip();
    test_zip();
    test_url();
    test_redact();
    test_redact_names();
    test_format();
    test_active();
    test_png();
    printf("test_bugreport: %d passed, %d failed\n", g_pass, g_fail);
    if (!g_fail) printf("test_bugreport: OK\n");
    return g_fail ? 1 : 0;
}
