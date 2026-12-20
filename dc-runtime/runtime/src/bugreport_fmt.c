/* Bug reports: the parts without host calls (bugreport.h; bugrep_names_from_env
 * only reads the environment), so the unit test
 * (runtime/tests/test_bugreport.c) runs them anywhere: path redaction, the
 * small formatters of system.txt, percentiles, and a PNG encoder (RGB, zlib
 * stream of one fixed-Huffman block with a hash-chain LZ77; no dependency). */
#include "bugreport.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* bugrep_names_from_env only: environment reads */
#endif

/* ------------------------------------------------------------------------
 * Redaction
 * ---------------------------------------------------------------------- */
static int is_sep(char c) { return c == '\\' || c == '/'; }

/* a character that can continue a folder name (the end of a match must not
 * be followed by one: C:\Users\Sam must not match C:\Users\Sam2) */
static int name_char(char c) {
    return c && !is_sep(c) && c != '"' && c != '\'' && c != '<' && c != '>' && c != '|' && c != '?' && c != '*' &&
           c != ':' && c != '\r' && c != '\n' && c != '\t' && c != ' ' && c != ',' && c != ';' && c != ')' && c != ']';
}

/* in starts with pat (case-insensitive, / and \ equal); returns its length or 0 */
static size_t starts_path(const char *in, const char *pat) {
    size_t k = 0;
    for (; pat[k]; k++) {
        char a = in[k], b = pat[k];
        if (!a) return 0;
        if (is_sep(a) && is_sep(b)) continue;
        if (tolower((unsigned char)a) != tolower((unsigned char)b)) return 0;
    }
    return k;
}

/* a drive's root: C:\ (or C:/), and the MSYS / Cygwin / WSL forms /c/,
 * /cygdrive/c/, /mnt/c/; its length, or 0 */
static size_t drive_root(const char *in) {
    if (isalpha((unsigned char)in[0]) && in[1] == ':' && is_sep(in[2])) return 3;
    if (in[0] != '/') return 0;
    size_t k = 1;
    size_t p = starts_path(in + 1, "mnt/");
    if (!p) p = starts_path(in + 1, "cygdrive/");
    k += p;
    if (isalpha((unsigned char)in[k]) && in[k + 1] == '/') return k + 2;
    return 0;
}

/* the end of a profile folder's name that starts at in[k]: up to the next
 * separator when one follows (spaces included: "Jane Q\"), else up to the
 * first character that cannot continue a name (a path ending in the name,
 * "...\jdoe is missing"); k itself if no name starts there */
static size_t name_end(const char *in, size_t k) {
    if (!name_char(in[k])) return k;
    size_t e = k;
    while (name_char(in[e]) || in[e] == ' ') e++;
    if (is_sep(in[e])) return e;
    e = k;
    while (name_char(in[e])) e++;
    return e;
}

/* <root><folder>\<name> (Users on a drive, home on a drive for Wine's Z:\home,
 * or a POSIX /home): the length of the match, or 0 */
static size_t folder_path(const char *in, const char *folder, int posix_root) {
    size_t k = drive_root(in);
    if (!k && posix_root && in[0] == '/') k = 1;
    if (!k) return 0;
    while (is_sep(in[k])) k++;
    size_t u = starts_path(in + k, folder);
    if (!u || !is_sep(in[k + u])) return 0;
    k += u;
    while (is_sep(in[k])) k++;
    size_t e = name_end(in, k);
    return e > k ? e : 0;
}

/* a path can start at in[i]: at the start of the text, after any character
 * that is not a letter, digit, '.' or '_' (a space, a separator, "(", "=",
 * a quote: "(D:\x)", "KEY=D:\x", "\\?\C:\x"), or after a one-letter
 * command-line option glued to it ("-ID:\x", "/LD:\x", "-I/home/x"). Review
 * round 2 N1: the rooted-path rule used to accept only a space, so a path
 * glued to "(" or "=" kept the user name. */
static int path_start(const char *in, size_t i) {
    if (i == 0) return 1;
    unsigned char c = (unsigned char)in[i - 1];
    if (!isalnum(c) && c != '.' && c != '_') return 1;
    return isalpha(c) && i >= 2 && (in[i - 2] == '-' || in[i - 2] == '/') &&
           (i == 2 || !isalnum((unsigned char)in[i - 3]));
}

/* in[i] is inside a rooted path: walking back over the path (spaces and the
 * drive colon included) reaches a root (C:\, \\server, /x) where a path can
 * start; a relative "game\saves" or "..\saves" is not */
static int in_rooted_path(const char *in, size_t i) {
    size_t s = i;
    while (s > 0 && (name_char(in[s - 1]) || is_sep(in[s - 1]) || in[s - 1] == ' ' || in[s - 1] == ':')) s--;
    for (size_t p = s; p < i; p++)
        if ((p == s || path_start(in, p)) && (drive_root(in + p) || (is_sep(in[p]) && (p == s || in[p - 1] != ':'))))
            return 1;
    return 0;
}

void bugrep_names_init(bugrep_names *nm) { memset(nm, 0, sizeof *nm); }

void bugrep_names_add_user(bugrep_names *nm, const char *user) {
    if (!user) return;
    size_t len = strlen(user);
    if (len < 2 || len >= sizeof nm->user[0]) return;   /* one letter would match too much */
    for (int i = 0; i < nm->nuser; i++)
        if (!strcmp(nm->user[i], user)) return;
    if (nm->nuser >= BUGREP_MAX_USERS) return;
    memcpy(nm->user[nm->nuser++], user, len + 1);
}

void bugrep_names_add_profile(bugrep_names *nm, const char *profile) {
    if (!profile) return;
    size_t plen = strlen(profile);
    while (plen && is_sep(profile[plen - 1])) plen--;   /* "C:\Users\x\" */
    if (plen < 4 || plen >= sizeof nm->profile[0]) return;   /* "C:\" or empty: nothing sensible to look for */
    char prof[sizeof nm->profile[0]];
    memcpy(prof, profile, plen);
    prof[plen] = 0;
    int have = 0;
    for (int i = 0; i < nm->nprofile; i++) have |= !strcmp(nm->profile[i], prof);
    if (!have && nm->nprofile < BUGREP_MAX_PROFILES) memcpy(nm->profile[nm->nprofile++], prof, plen + 1);
    /* the leaf, and the leaf without a domain suffix ("jdoe.CORP" -> "jdoe") */
    char user[256];
    bugrep_profile_user(prof, user, sizeof user);
    bugrep_names_add_user(nm, user);
    char *dot = strchr(user, '.');
    if (dot && dot > user) {
        *dot = 0;
        bugrep_names_add_user(nm, user);
    }
}

size_t bugrep_redact_names(const char *in, const bugrep_names *nm, char *out, size_t cap) {
    static const char rep[] = "%USERPROFILE%", urep[] = "%USERNAME%";
    size_t n = 0;
    if (!cap) return 0;
    for (size_t i = 0; in[i];) {
        size_t m = 0;
        /* the profile itself (each form), then any Users\<name> or home\<name>
         * (also POSIX: macOS /Users/<name>, HOME=/home/<name>), wherever a
         * path can start */
        int start = path_start(in, i);
        for (int p = 0; p < nm->nprofile && !m && start; p++)
            if ((m = starts_path(in + i, nm->profile[p])) && name_char(in[i + m])) m = 0;
        /* a POSIX root needs a start that is not a separator or a drive colon */
        int posix = start && (i == 0 || (!is_sep(in[i - 1]) && in[i - 1] != ':'));
        if (!m && start) m = folder_path(in + i, "users", posix);
        if (!m && start) m = folder_path(in + i, "home", posix);
        if (m) {
            for (const char *r = rep; *r && n + 1 < cap; r++) out[n++] = *r;
            i += m;
            continue;
        }
        /* a user name as a whole folder of a rooted path (D:\<name>\Games) */
        if (i > 0 && is_sep(in[i - 1])) {
            for (int u = 0; u < nm->nuser && !m; u++)
                if ((m = starts_path(in + i, nm->user[u])) && name_char(in[i + m])) m = 0;
            if (m && in_rooted_path(in, i)) {
                for (const char *r = urep; *r && n + 1 < cap; r++) out[n++] = *r;
                i += m;
                continue;
            }
        }
        if (n + 1 < cap) out[n++] = in[i];
        i++;
    }
    out[n] = 0;
    return n;
}

size_t bugrep_redact(const char *in, const char *profile, char *out, size_t cap) {
    static bugrep_names nm;   /* (not reentrant; the report writer is one thread) */
    bugrep_names_init(&nm);
    bugrep_names_add_profile(&nm, profile);
    return bugrep_redact_names(in, &nm, out, cap);
}

#ifdef _WIN32
/* one environment variable in the ANSI code page and in UTF-8 */
static void env_both(const char *name, const wchar_t *wname, char *ansi, char *utf8, size_t cap) {
    ansi[0] = utf8[0] = 0;
    DWORD n = GetEnvironmentVariableA(name, ansi, (DWORD)cap);
    if (n == 0 || n >= cap) ansi[0] = 0;
    wchar_t w[1024];
    n = GetEnvironmentVariableW(wname, w, 1024);
    if (n == 0 || n >= 1024 || WideCharToMultiByte(CP_UTF8, 0, w, -1, utf8, (int)cap, NULL, NULL) <= 0) utf8[0] = 0;
}

void bugrep_names_from_env(bugrep_names *nm) {
    char a[1024], u[1024];
    bugrep_names_init(nm);
    env_both("USERPROFILE", L"USERPROFILE", a, u, sizeof a);
    bugrep_names_add_profile(nm, a);
    bugrep_names_add_profile(nm, u);
    env_both("USERNAME", L"USERNAME", a, u, sizeof a);
    bugrep_names_add_user(nm, a);
    bugrep_names_add_user(nm, u);
}
#endif

const char *bugrep_profile_user(const char *profile, char *out, size_t cap) {
    if (!cap) return out;
    out[0] = 0;
    if (!profile) return out;
    size_t e = strlen(profile);
    while (e && is_sep(profile[e - 1])) e--;
    size_t b = e;
    while (b && !is_sep(profile[b - 1])) b--;
    if (b == 0 || e == b) return out;
    snprintf(out, cap, "%.*s", (int)(e - b), profile + b);
    return out;
}

/* ------------------------------------------------------------------------
 * Small formatters
 * ---------------------------------------------------------------------- */
void bugrep_bytes(uint64_t n, char *out, size_t cap) {
    const double k = 1024.0;
    if (n >= (uint64_t)1 << 30) snprintf(out, cap, "%.1f GiB", (double)n / (k * k * k));
    else if (n >= (uint64_t)1 << 20) snprintf(out, cap, "%.0f MiB", (double)n / (k * k));
    else if (n >= 1024) snprintf(out, cap, "%.1f KiB", (double)n / k);
    else snprintf(out, cap, "%llu bytes", (unsigned long long)n);
}

void bugrep_vk_driver_version(uint32_t vendor_id, uint32_t v, char *out, size_t cap) {
    if (vendor_id == 0x10DE) snprintf(out, cap, "%u.%02u", (v >> 22) & 0x3FF, (v >> 14) & 0xFF);   /* NVIDIA */
    else if (vendor_id == 0x8086) snprintf(out, cap, "%u.%u", v >> 14, v & 0x3FFF);                 /* Intel, Windows */
    else snprintf(out, cap, "%u.%u.%u", v >> 22, (v >> 12) & 0x3FF, v & 0xFFF);                      /* AMD and others: VK_MAKE_VERSION */
}

void bugrep_windows_name(const char *product, uint32_t build, char *out, size_t cap) {
    const char *p = product && *product ? product : "Windows";
    const char *w10 = strstr(p, "Windows 10");
    if (build >= 22000 && w10)
        snprintf(out, cap, "%.*sWindows 11%s", (int)(w10 - p), p, w10 + 10);
    else
        snprintf(out, cap, "%s", p);
}

float bugrep_pct(const float *sorted, size_t n, double p) {
    if (!n) return 0.f;
    size_t i = (size_t)(p * (double)(n - 1) + 0.5);
    return sorted[i < n ? i : n - 1];
}

void bugrep_folder_name(int y, int mo, int d, int h, int mi, int s, char *out, size_t cap) {
    snprintf(out, cap, "STILLBLEED-report-%04d%02d%02d-%02d%02d%02d", y, mo, d, h, mi, s);
}

void bugrep_report_request(int tracker, const char *name, char *out, size_t cap) {
    if (tracker)   /* STILLBLEED's words, as released */
        snprintf(out, cap,
                 "Please answer the three questions below (here, or in the GitHub issue form:\n"
                 "Settings (F1) > Help > \"Open a bug report on GitHub\"), then send %s.zip\n"
                 "(see \"Reporting bugs\" in README.md).\n\n",
                 name);
    else
        snprintf(out, cap,
                 "Please answer the three questions below, then send %s.zip\n"
                 "to whoever gave you this build (see \"Reporting bugs\" in README.md).\n\n",
                 name);
}

/* ------------------------------------------------------------------------
 * PNG
 * ---------------------------------------------------------------------- */
static uint32_t g_crc_tab[256];
static void crc_init(void) {
    if (g_crc_tab[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc_tab[i] = c;
    }
}
static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = g_crc_tab[(c ^ p[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static uint32_t adler32_of(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521u;
        b %= 65521u;
    }
    return b << 16 | a;
}

typedef struct { uint8_t *p; size_t n, cap; uint32_t bits; int nb; int over; } bitw;
static void bw_put(bitw *b, uint32_t v, int n) {
    b->bits |= v << b->nb;
    b->nb += n;
    while (b->nb >= 8) {
        if (b->n < b->cap) b->p[b->n++] = (uint8_t)b->bits;
        else b->over = 1;
        b->bits >>= 8;
        b->nb -= 8;
    }
}
static uint32_t rev(uint32_t c, int n) {
    uint32_t r = 0;
    for (int i = 0; i < n; i++) { r = r << 1 | (c & 1); c >>= 1; }
    return r;
}
static void put_sym(bitw *b, int c) {   /* fixed Huffman literal/length alphabet */
    if (c < 144) bw_put(b, rev(0x30u + (uint32_t)c, 8), 8);
    else if (c < 256) bw_put(b, rev(0x190u + (uint32_t)(c - 144), 9), 9);
    else if (c < 280) bw_put(b, rev((uint32_t)(c - 256), 7), 7);
    else bw_put(b, rev(0xC0u + (uint32_t)(c - 280), 8), 8);
}
static const uint16_t k_lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t k_lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t k_dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                     2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t k_dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static void put_match(bitw *b, int len, int dist) {
    int i = 28;
    while (k_lbase[i] > len) i--;
    put_sym(b, 257 + i);
    if (k_lext[i]) bw_put(b, (uint32_t)(len - k_lbase[i]), k_lext[i]);
    int j = 29;
    while (k_dbase[j] > dist) j--;
    bw_put(b, rev((uint32_t)j, 5), 5);
    if (k_dext[j]) bw_put(b, (uint32_t)(dist - k_dbase[j]), k_dext[j]);
}

#define LZ_WIN   32768
#define LZ_HBITS 15
#define LZ_CHAIN 24
static uint32_t hash3(const uint8_t *p) {
    return ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]) * 2654435761u >> (32 - LZ_HBITS);
}

/* deflate data (one final fixed-Huffman block) of src[0..n) into b; zlib:
 * with the zlib header and Adler-32 (PNG), else raw (zip) */
static int deflate_fixed(const uint8_t *src, size_t n, bitw *b, int zlib) {
    int32_t *head = (int32_t *)malloc(sizeof(int32_t) << LZ_HBITS);
    int32_t *prev = (int32_t *)malloc(sizeof(int32_t) * LZ_WIN);
    if (!head || !prev) { free(head); free(prev); return 0; }
    memset(head, 0xFF, sizeof(int32_t) << LZ_HBITS);
    if (zlib) {
        bw_put(b, 0x78, 8);
        bw_put(b, 0x01, 8);
    }
    bw_put(b, 1, 1);   /* BFINAL */
    bw_put(b, 1, 2);   /* BTYPE 01: fixed Huffman */
    size_t i = 0;
#define INSERT(pos) do { if ((pos) + 2 < n) { uint32_t h_ = hash3(src + (pos)); prev[(pos) & (LZ_WIN - 1)] = head[h_]; head[h_] = (int32_t)(pos); } } while (0)
    while (i < n && !b->over) {
        int best = 0;
        size_t bd = 0;
        if (i + 2 < n) {
            int32_t cand = head[hash3(src + i)];
            size_t maxl = n - i < 258 ? n - i : 258;
            for (int chain = LZ_CHAIN; cand >= 0 && chain > 0; chain--) {
                size_t c = (size_t)cand;
                if (c >= i || i - c > LZ_WIN) break;
                if (src[c + (size_t)best] == src[i + (size_t)best] || best == 0) {
                    size_t l = 0;
                    while (l < maxl && src[c + l] == src[i + l]) l++;
                    if ((int)l > best) { best = (int)l; bd = i - c; if (l == maxl) break; }
                }
                int32_t nx = prev[c & (LZ_WIN - 1)];
                if (nx >= cand) break;   /* overwritten by a newer position */
                cand = nx;
            }
        }
        if (best >= 3) {
            put_match(b, best, (int)bd);
            for (size_t k = 0; k < (size_t)best; k++) INSERT(i + k);
            i += (size_t)best;
        } else {
            put_sym(b, src[i]);
            INSERT(i);
            i++;
        }
    }
#undef INSERT
    put_sym(b, 256);   /* end of block */
    if (b->nb) bw_put(b, 0, 8 - b->nb);
    if (zlib) {
        uint32_t ad = adler32_of(src, n);
        bw_put(b, ad >> 24, 8);
        bw_put(b, (ad >> 16) & 255, 8);
        bw_put(b, (ad >> 8) & 255, 8);
        bw_put(b, ad & 255, 8);
    }
    free(head);
    free(prev);
    return !b->over;
}

static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

uint8_t *bugrep_png(const uint32_t *argb, int w, int h, size_t *out_n) {
    if (!argb || w <= 0 || h <= 0 || w > 32768 || h > 32768) return NULL;
    crc_init();
    size_t row = (size_t)w * 3, raw_n = (size_t)h * (row + 1);
    uint8_t *raw = (uint8_t *)malloc(raw_n), *cur = (uint8_t *)malloc(row), *up = (uint8_t *)calloc(1, row);
    uint8_t *cand = (uint8_t *)malloc(row * 4);
    if (!raw || !cur || !up || !cand) { free(raw); free(cur); free(up); free(cand); return NULL; }
    /* per row the filter with the smallest sum of |signed bytes| (PNG's usual heuristic) */
    for (int y = 0; y < h; y++) {
        const uint32_t *s = argb + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            cur[x * 3] = (uint8_t)(s[x] >> 16);
            cur[x * 3 + 1] = (uint8_t)(s[x] >> 8);
            cur[x * 3 + 2] = (uint8_t)s[x];
        }
        uint64_t best_sum = ~0ull;
        int best = 0;
        for (int f = 0; f < 4; f++) {   /* 0 None, 1 Sub, 2 Up, 4 Paeth (slot 3) */
            uint8_t *o = cand + (size_t)f * row;
            uint64_t sum = 0;
            for (size_t k = 0; k < row; k++) {
                int a = k >= 3 ? cur[k - 3] : 0, b = up[k], c = k >= 3 ? up[k - 3] : 0, v;
                switch (f) {
                case 0: v = cur[k]; break;
                case 1: v = cur[k] - a; break;
                case 2: v = cur[k] - b; break;
                default: v = cur[k] - paeth(a, b, c); break;
                }
                o[k] = (uint8_t)v;
                sum += (uint64_t)abs((int)(int8_t)o[k]);
            }
            if (sum < best_sum) { best_sum = sum; best = f; }
        }
        uint8_t *dst = raw + (size_t)y * (row + 1);
        dst[0] = (uint8_t)(best == 3 ? 4 : best);
        memcpy(dst + 1, cand + (size_t)best * row, row);
        uint8_t *t = up; up = cur; cur = t;
    }
    free(cur);
    free(up);
    free(cand);
    size_t zcap = raw_n + raw_n / 8 + 1024;   /* fixed Huffman: at most 9 bits per byte */
    size_t total_cap = 8 + 25 + 12 + zcap + 12;
    uint8_t *png = (uint8_t *)malloc(total_cap);
    if (!png) { free(raw); return NULL; }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    memcpy(png, sig, 8);
    size_t at = 8;
    /* IHDR */
    put_be32(png + at, 13);
    memcpy(png + at + 4, "IHDR", 4);
    put_be32(png + at + 8, (uint32_t)w);
    put_be32(png + at + 12, (uint32_t)h);
    png[at + 16] = 8;   /* bit depth */
    png[at + 17] = 2;   /* RGB */
    png[at + 18] = png[at + 19] = png[at + 20] = 0;
    put_be32(png + at + 21, crc32_of(png + at + 4, 17));
    at += 25;
    /* IDAT */
    bitw b;
    memset(&b, 0, sizeof b);
    b.p = png + at + 8;
    b.cap = zcap;
    int ok = deflate_fixed(raw, raw_n, &b, 1);
    free(raw);
    if (!ok) { free(png); return NULL; }
    put_be32(png + at, (uint32_t)b.n);
    memcpy(png + at + 4, "IDAT", 4);
    put_be32(png + at + 8 + b.n, crc32_of(png + at + 4, b.n + 4));
    at += 12 + b.n;
    /* IEND */
    put_be32(png + at, 0);
    memcpy(png + at + 4, "IEND", 4);
    put_be32(png + at + 8, crc32_of(png + at + 4, 4));
    at += 12;
    *out_n = at;
    return png;
}

/* ------------------------------------------------------------------------
 * Zip (PKZIP 2.0: stored or deflated entries, UTF-8 names, no zip64)
 * ---------------------------------------------------------------------- */
static void put_le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

uint8_t *bugrep_zip(const bugrep_zip_entry *e, int n, int year, int mon, int day, int hour, int min, int sec, size_t *out_n) {
    crc_init();
    if (n <= 0 || n > 64) return NULL;
    uint32_t dtime = (uint32_t)(hour << 11 | min << 5 | sec / 2);
    uint32_t ddate = (uint32_t)((year < 1980 ? 0 : year - 1980) << 9 | mon << 5 | day);
    uint8_t *body[64];
    size_t bn[64];
    uint32_t crc[64];
    int method[64];
    size_t total = 22;
    for (int i = 0; i < n; i++) {
        size_t nl = strlen(e[i].name);
        if (e[i].size > 0xFFFFFFF0u || nl > 255) { while (i--) if (method[i] == 8) free(body[i]); return NULL; }
        crc[i] = crc32_of((const uint8_t *)e[i].data, e[i].size);
        body[i] = (uint8_t *)e[i].data;
        bn[i] = e[i].size;
        method[i] = 0;
        if (e[i].deflate && e[i].size > 64) {
            bitw b;
            memset(&b, 0, sizeof b);
            b.cap = e[i].size + e[i].size / 8 + 64;
            b.p = (uint8_t *)malloc(b.cap);
            if (b.p && deflate_fixed((const uint8_t *)e[i].data, e[i].size, &b, 0) && b.n < e[i].size) {
                body[i] = b.p;
                bn[i] = b.n;
                method[i] = 8;
            } else {
                free(b.p);
            }
        }
        total += 30 + nl + bn[i] + 46 + nl;
    }
    uint8_t *z = total < 0xFFFFFFF0u ? (uint8_t *)malloc(total) : NULL;
    size_t at = 0, offs[64];
    for (int i = 0; z && i < n; i++) {
        size_t nl = strlen(e[i].name);
        offs[i] = at;
        uint8_t *h = z + at;
        put_le32(h, 0x04034B50u);
        put_le16(h + 4, 20);
        put_le16(h + 6, 0x0800);   /* UTF-8 names */
        put_le16(h + 8, (uint32_t)method[i]);
        put_le16(h + 10, dtime);
        put_le16(h + 12, ddate);
        put_le32(h + 14, crc[i]);
        put_le32(h + 18, (uint32_t)bn[i]);
        put_le32(h + 22, (uint32_t)e[i].size);
        put_le16(h + 26, (uint32_t)nl);
        put_le16(h + 28, 0);
        memcpy(h + 30, e[i].name, nl);
        if (bn[i]) memcpy(h + 30 + nl, body[i], bn[i]);
        at += 30 + nl + bn[i];
    }
    size_t cd = at;
    for (int i = 0; z && i < n; i++) {
        size_t nl = strlen(e[i].name);
        uint8_t *h = z + at;
        put_le32(h, 0x02014B50u);
        put_le16(h + 4, 20);
        put_le16(h + 6, 20);
        put_le16(h + 8, 0x0800);
        put_le16(h + 10, (uint32_t)method[i]);
        put_le16(h + 12, dtime);
        put_le16(h + 14, ddate);
        put_le32(h + 16, crc[i]);
        put_le32(h + 20, (uint32_t)bn[i]);
        put_le32(h + 24, (uint32_t)e[i].size);
        put_le16(h + 28, (uint32_t)nl);
        memset(h + 30, 0, 12);   /* extra, comment, disk, internal and external attributes */
        put_le32(h + 42, (uint32_t)offs[i]);
        memcpy(h + 46, e[i].name, nl);
        at += 46 + nl;
    }
    if (z) {
        uint8_t *h = z + at;
        put_le32(h, 0x06054B50u);
        put_le16(h + 4, 0);
        put_le16(h + 6, 0);
        put_le16(h + 8, (uint32_t)n);
        put_le16(h + 10, (uint32_t)n);
        put_le32(h + 12, (uint32_t)(at - cd));
        put_le32(h + 16, (uint32_t)cd);
        put_le16(h + 20, 0);
        at += 22;
        *out_n = at;
    }
    for (int i = 0; i < n; i++)
        if (method[i] == 8) free(body[i]);
    return z;
}

/* ------------------------------------------------------------------------
 * The prefilled GitHub issue
 * ---------------------------------------------------------------------- */
int bugrep_repo_set(const char *repo) {
    const char *s = repo ? strchr(repo, '/') : NULL;
    if (!s || s == repo || !s[1]) return 0;
    return !((size_t)(s - repo) == 5 && !strncmp(repo, "OWNER", 5));
}

static size_t pct_encode(const char *v, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
        int plain = isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~';
        if (n + (plain ? 1 : 3) >= cap) return (size_t)-1;
        if (plain) out[n++] = (char)*p;
        else { out[n++] = '%'; out[n++] = hex[*p >> 4]; out[n++] = hex[*p & 15]; }
    }
    out[n] = 0;
    return n;
}

size_t bugrep_issue_url(const char *repo, const bugrep_kv *kv, int n, char *out, size_t cap) {
    if (!cap) return 0;
    out[0] = 0;
    if (!bugrep_repo_set(repo)) return 0;
    size_t lim = cap - 1 < BUGREP_URL_MAX ? cap - 1 : BUGREP_URL_MAX;
    int k = snprintf(out, cap, "https://github.com/%s/issues/new?template=bug_report.yml", repo);
    if (k < 0 || (size_t)k > lim) { out[0] = 0; return 0; }
    size_t len = (size_t)k;
    static char enc[BUGREP_URL_MAX + 16];
    for (int i = 0; i < n; i++) {
        if (!kv[i].key || !kv[i].value || !kv[i].value[0]) continue;
        size_t kl = strlen(kv[i].key);
        size_t el = pct_encode(kv[i].value, enc, sizeof enc);
        if (el == (size_t)-1 || len + 2 + kl + el > lim) continue;   /* does not fit: left out */
        out[len++] = '&';
        memcpy(out + len, kv[i].key, kl);
        len += kl;
        out[len++] = '=';
        memcpy(out + len, enc, el);
        len += el;
        out[len] = 0;
    }
    return len;
}