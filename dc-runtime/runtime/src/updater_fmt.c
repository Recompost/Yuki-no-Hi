/* The updater's parsing and checks (updater.h): versions, SHA256SUMS.txt,
 * GitHub's release JSON, release notes as plain text, zip entry names and
 * the URLs it may contact.  Only the C library: unit-tested in test_updater. */
#include "updater.h"
#include "gamedesc.h"   /* game_zip_prefix, game_zip_dir */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ versions */

static int upd_ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 1;
}

static int upd_num(const char **p, int *out) {
    const char *s = *p;
    if (!isdigit((unsigned char)*s)) return 0;
    long v = 0;
    int nd = 0;
    while (isdigit((unsigned char)*s)) {
        if (++nd > 9) return 0;
        v = v * 10 + (*s - '0');
        s++;
    }
    *out = (int)v;
    *p = s;
    return 1;
}

/* "<n>-g<hex>" (git describe's suffix after a tag), optionally "-dirty" */
static int upd_describe_tail(const char *s, size_t n) {
    size_t i = 0;
    if (n >= 6 && !memcmp(s + n - 6, "-dirty", 6)) n -= 6;
    if (i >= n || !isdigit((unsigned char)s[i])) return 0;
    while (i < n && isdigit((unsigned char)s[i])) i++;
    if (i + 2 >= n || s[i] != '-' || s[i + 1] != 'g') return 0;
    i += 2;
    size_t h = i;
    while (i < n && isxdigit((unsigned char)s[i])) i++;
    return i == n && i - h >= 4;
}

int upd_ver_parse(const char *s, upd_ver *v) {
    memset(v, 0, sizeof *v);
    if (!s) return 0;
    while (*s == ' ') s++;
    if (*s == 'v' || *s == 'V') s++;
    if (!upd_num(&s, &v->major) || *s++ != '.' || !upd_num(&s, &v->minor) || *s++ != '.' || !upd_num(&s, &v->patch))
        return 0;
    if (*s == '-') {
        s++;
        size_t n = strcspn(s, "+ ");
        if (!n) return 0;
        for (size_t i = 0; i < n; i++)
            if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '.') return 0;
        /* what is left after git describe's tail and -dirty is the pre-release */
        size_t pre = n;
        if (n == 5 && !memcmp(s, "dirty", 5)) {
            v->dev = 1;
            pre = 0;
        } else if (upd_describe_tail(s, n)) {
            v->dev = 1;
            pre = 0;
        } else {
            for (size_t k = 1; k < n; k++)   /* "<pre>-<n>-g<hex>[-dirty]" */
                if (s[k] == '-' && upd_describe_tail(s + k + 1, n - k - 1)) {
                    v->dev = 1;
                    pre = k;
                    break;
                }
            if (!v->dev && pre >= 6 && !memcmp(s + pre - 6, "-dirty", 6)) {
                v->dev = 1;
                pre -= 6;
            }
        }
        if (pre >= sizeof v->pre) return 0;
        memcpy(v->pre, s, pre);
        v->pre[pre] = 0;
        s += n;
    }
    if (*s == '+') s += strcspn(s, " ");
    return *s == 0 || *s == ' ';
}

static int upd_pre_cmp(const char *a, const char *b) {
    if (!*a && !*b) return 0;
    if (!*a) return 1;    /* a release is above its pre-releases */
    if (!*b) return -1;
    while (*a || *b) {
        if (!*a) return -1;
        if (!*b) return 1;
        size_t na = strcspn(a, "."), nb = strcspn(b, ".");
        int da = 1, db = 1;
        for (size_t i = 0; i < na; i++) da &= isdigit((unsigned char)a[i]) != 0;
        for (size_t i = 0; i < nb; i++) db &= isdigit((unsigned char)b[i]) != 0;
        int c;
        if (da && db) {
            c = na != nb ? (na < nb ? -1 : 1) : memcmp(a, b, na);
        } else if (da != db) {
            c = da ? -1 : 1;   /* numeric identifiers are below alphanumeric ones */
        } else {
            size_t m = na < nb ? na : nb;
            c = memcmp(a, b, m);
            if (!c && na != nb) c = na < nb ? -1 : 1;
        }
        if (c) return c < 0 ? -1 : 1;
        a += na;
        b += nb;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

int upd_ver_cmp(const upd_ver *a, const upd_ver *b) {
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    int c = upd_pre_cmp(a->pre, b->pre);
    if (c) return c;
    if (a->dev != b->dev) return a->dev ? 1 : -1;
    return 0;
}

int upd_is_newer(const char *latest, const char *current) {
    upd_ver l, c;
    if (!upd_ver_parse(latest, &l) || !upd_ver_parse(current, &c)) return -1;
    return upd_ver_cmp(&l, &c) > 0;
}

/* ------------------------------------------------------------ SHA256SUMS.txt */

int upd_sums_find(const char *text, size_t n, const char *name, char hex_out[65]) {
    int found = 0;
    size_t i = 0, nl = strlen(name);
    hex_out[0] = 0;
    while (i < n) {
        size_t e = i;
        while (e < n && text[e] != '\n') e++;
        size_t end = e;
        while (end > i && (text[end - 1] == '\r' || text[end - 1] == ' ' || text[end - 1] == '\t')) end--;
        const char *l = text + i;
        size_t len = end - i;
        i = e + 1;
        if (!len || l[0] == '#') continue;
        if (len < 66) return -1;
        for (int k = 0; k < 64; k++)
            if (!isxdigit((unsigned char)l[k])) return -1;
        size_t p = 64;
        if (l[p] != ' ') return -1;
        p++;
        if (p < len && (l[p] == ' ' || l[p] == '*')) p++;
        if (p >= len) return -1;
        for (size_t k = 0; k < 64; k++)
            if ((unsigned char)l[k] >= 0x80) return -1;
        if (len - p == nl && !memcmp(l + p, name, nl)) {
            char h[65];
            for (int k = 0; k < 64; k++) h[k] = (char)tolower((unsigned char)l[k]);
            h[64] = 0;
            if (found && strcmp(h, hex_out)) return -1;   /* listed twice, two hashes */
            memcpy(hex_out, h, 65);
            found = 1;
        }
    }
    return found;
}

/* ------------------------------------------------------------ JSON (a small DOM) */

enum { UJ_NULL, UJ_BOOL, UJ_NUM, UJ_STR, UJ_ARR, UJ_OBJ };
typedef struct uj uj;
struct uj {
    int t, b;
    double num;
    char *s, *key;
    uj *kids;
    int n;
};

typedef struct {
    const char *p, *end;
    int depth, bad;
} ujp;

static void uj_free_kids(uj *v) {
    if (!v) return;
    for (int i = 0; i < v->n; i++) {
        uj_free_kids(&v->kids[i]);
        free(v->kids[i].key);
    }
    free(v->kids);
    free(v->s);
    v->kids = NULL;
    v->s = NULL;
    v->n = 0;
}

static void ujp_ws(ujp *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int ujp_hex4(ujp *j, unsigned *out) {
    if (j->end - j->p < 4) return 0;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexv((unsigned char)j->p[i]);
        if (h < 0) return 0;
        v = v * 16 + (unsigned)h;
    }
    j->p += 4;
    *out = v;
    return 1;
}

static char *ujp_string(ujp *j) {
    if (j->p >= j->end || *j->p != '"') return NULL;
    j->p++;
    size_t cap = 64, n = 0;
    char *o = (char *)malloc(cap);
    if (!o) return NULL;
    while (j->p < j->end && *j->p != '"') {
        unsigned c = (unsigned char)*j->p++;
        char tmp[4];
        size_t k = 0;
        if (c < 0x20) { free(o); return NULL; }
        if (c == '\\') {
            if (j->p >= j->end) { free(o); return NULL; }
            char e = *j->p++;
            unsigned u = 0;
            switch (e) {
            case '"': tmp[k++] = '"'; break;
            case '\\': tmp[k++] = '\\'; break;
            case '/': tmp[k++] = '/'; break;
            case 'b': tmp[k++] = '\b'; break;
            case 'f': tmp[k++] = '\f'; break;
            case 'n': tmp[k++] = '\n'; break;
            case 'r': tmp[k++] = '\r'; break;
            case 't': tmp[k++] = '\t'; break;
            case 'u':
                if (!ujp_hex4(j, &u)) { free(o); return NULL; }
                if (u >= 0xD800 && u < 0xDC00) {
                    unsigned lo;
                    if (j->end - j->p < 6 || j->p[0] != '\\' || j->p[1] != 'u') { free(o); return NULL; }
                    j->p += 2;
                    if (!ujp_hex4(j, &lo) || lo < 0xDC00 || lo >= 0xE000) { free(o); return NULL; }
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                } else if (u >= 0xDC00 && u < 0xE000) {
                    free(o);
                    return NULL;
                }
                if (u < 0x80) tmp[k++] = (char)u;
                else if (u < 0x800) { tmp[k++] = (char)(0xC0 | (u >> 6)); tmp[k++] = (char)(0x80 | (u & 63)); }
                else if (u < 0x10000) {
                    tmp[k++] = (char)(0xE0 | (u >> 12));
                    tmp[k++] = (char)(0x80 | ((u >> 6) & 63));
                    tmp[k++] = (char)(0x80 | (u & 63));
                } else {
                    tmp[k++] = (char)(0xF0 | (u >> 18));
                    tmp[k++] = (char)(0x80 | ((u >> 12) & 63));
                    tmp[k++] = (char)(0x80 | ((u >> 6) & 63));
                    tmp[k++] = (char)(0x80 | (u & 63));
                }
                break;
            default: free(o); return NULL;
            }
        } else {
            tmp[k++] = (char)c;
        }
        if (n + k + 1 > cap) {
            cap = cap * 2 + k;
            char *g = (char *)realloc(o, cap);
            if (!g) { free(o); return NULL; }
            o = g;
        }
        memcpy(o + n, tmp, k);
        n += k;
    }
    if (j->p >= j->end) { free(o); return NULL; }
    j->p++;
    o[n] = 0;
    return o;
}

static int ujp_value(ujp *j, uj *v);

static int ujp_push(uj *v, int *cap) {
    if (v->n == *cap) {
        int nc = *cap ? *cap * 2 : 8;
        uj *g = (uj *)realloc(v->kids, (size_t)nc * sizeof(uj));
        if (!g) return 0;
        v->kids = g;
        *cap = nc;
    }
    memset(&v->kids[v->n], 0, sizeof(uj));
    v->n++;
    return 1;
}

static int ujp_value(ujp *j, uj *v) {
    memset(v, 0, sizeof *v);
    ujp_ws(j);
    if (j->p >= j->end) return 0;
    char c = *j->p;
    if (c == '{' || c == '[') {
        if (++j->depth > 32) return 0;
        int obj = c == '{', cap = 0;
        v->t = obj ? UJ_OBJ : UJ_ARR;
        j->p++;
        ujp_ws(j);
        if (j->p < j->end && *j->p == (obj ? '}' : ']')) { j->p++; j->depth--; return 1; }
        for (;;) {
            if (v->n >= 100000 || !ujp_push(v, &cap)) return 0;
            uj *k = &v->kids[v->n - 1];
            if (obj) {
                ujp_ws(j);
                char *key = ujp_string(j);
                if (!key) return 0;
                ujp_ws(j);
                if (j->p >= j->end || *j->p != ':') { free(key); return 0; }
                j->p++;
                if (!ujp_value(j, k)) { free(key); return 0; }
                k->key = key;
            } else if (!ujp_value(j, k)) {
                return 0;
            }
            ujp_ws(j);
            if (j->p >= j->end) return 0;
            if (*j->p == ',') { j->p++; continue; }
            if (*j->p == (obj ? '}' : ']')) { j->p++; break; }
            return 0;
        }
        j->depth--;
        return 1;
    }
    if (c == '"') {
        v->t = UJ_STR;
        v->s = ujp_string(j);
        return v->s != NULL;
    }
    if (j->end - j->p >= 4 && !memcmp(j->p, "true", 4)) { v->t = UJ_BOOL; v->b = 1; j->p += 4; return 1; }
    if (j->end - j->p >= 5 && !memcmp(j->p, "false", 5)) { v->t = UJ_BOOL; j->p += 5; return 1; }
    if (j->end - j->p >= 4 && !memcmp(j->p, "null", 4)) { v->t = UJ_NULL; j->p += 4; return 1; }
    if (c == '-' || isdigit((unsigned char)c)) {
        char buf[64];
        size_t n = 0;
        while (j->p < j->end && n < sizeof buf - 1 && strchr("+-0123456789.eE", *j->p)) buf[n++] = *j->p++;
        buf[n] = 0;
        char *e;
        v->t = UJ_NUM;
        v->num = strtod(buf, &e);
        return *e == 0 && n > 0;
    }
    return 0;
}

static const uj *uj_get(const uj *o, const char *key) {
    if (!o || o->t != UJ_OBJ) return NULL;
    for (int i = 0; i < o->n; i++)
        if (o->kids[i].key && !strcmp(o->kids[i].key, key)) return &o->kids[i];
    return NULL;
}
static const char *uj_str(const uj *o, const char *key) {
    const uj *v = uj_get(o, key);
    return v && v->t == UJ_STR ? v->s : NULL;
}

static int upd_copy_s(char *dst, size_t cap, const char *src) {
    if (!src || strlen(src) >= cap) return 0;
    memcpy(dst, src, strlen(src) + 1);
    return 1;
}

static int upd_json_top(const char *json, size_t n, const char *key, uj *root, const uj **hit) {
    ujp j = {json, json ? json + n : NULL, 0, 0};
    *hit = NULL;
    memset(root, 0, sizeof *root);
    if (!json || !n) return -1;
    int ok = ujp_value(&j, root);
    ujp_ws(&j);
    if (!ok || j.p != j.end || root->t != UJ_OBJ) return -1;
    *hit = uj_get(root, key);
    return 0;
}

int upd_json_str(const char *json, size_t n, const char *key, char *out, size_t cap) {
    uj root;
    const uj *v;
    int r = upd_json_top(json, n, key, &root, &v);
    if (!r) r = v && v->t == UJ_STR && upd_copy_s(out, cap, v->s);
    uj_free_kids(&root);
    return r;
}

int upd_json_bool(const char *json, size_t n, const char *key, int *out) {
    uj root;
    const uj *v;
    int r = upd_json_top(json, n, key, &root, &v);
    if (!r && v && v->t == UJ_BOOL) {
        *out = v->b;
        r = 1;
    }
    uj_free_kids(&root);
    return r;
}

/* ------------------------------------------------------------ release notes */

void upd_plain_notes(const char *md, char *out, size_t cap) {
    if (!cap) return;
    size_t n = 0;
    int bol = 1;
    const char *p = md ? md : "";
    int cut = 0;
    while (*p) {
        if (bol) {   /* heading marks at the start of a line */
            const char *q = p;
            while (*q == '#') q++;
            if (q > p && (*q == ' ' || *q == '\t')) p = q + 1;
            else if (q > p && (*q == '\n' || *q == '\r' || !*q)) p = q;
            bol = 0;
            continue;
        }
        unsigned char c = (unsigned char)*p;
        const char *emit = NULL;
        size_t elen = 0;
        if (c == '\r') { p++; continue; }
        if (c == '\n') { emit = "\n"; elen = 1; bol = 1; p++; }
        else if (c == '`') { p++; continue; }
        else if ((c == '*' && p[1] == '*') || (c == '_' && p[1] == '_')) { p += 2; continue; }
        else if (c == '[') {   /* [text](url) -> text */
            const char *close = strchr(p + 1, ']');
            const char *nl = strchr(p + 1, '\n');
            if (close && (!nl || close < nl) && close[1] == '(' && strchr(close + 2, ')')) {
                const char *rp = strchr(close + 2, ')');
                const char *nl2 = strchr(close + 2, '\n');
                if (!nl2 || rp < nl2) {
                    emit = p + 1;
                    elen = (size_t)(close - p - 1);
                    p = rp + 1;
                }
            }
            if (!emit) { emit = p; elen = 1; p++; }
        } else if (c < 0x20 && c != '\t') { p++; continue; }
        else if (c == 0x7f) { p++; continue; }
        else { emit = p; elen = 1; p++; }
        for (size_t k = 0; k < elen; k++) {
            unsigned char b = (unsigned char)emit[k];
            if (b < 0x20 && b != '\n' && b != '\t') continue;
            if (n + 1 >= cap) { cut = 1; break; }
            out[n++] = (char)b;
        }
        if (cut) break;
    }
    if (cut) {
        /* back to a UTF-8 boundary, leaving room for "..." */
        size_t m = cap > 4 ? cap - 4 : 0;
        if (n > m) n = m;
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;
        if (cap > 4) {
            memcpy(out + n, "...", 3);
            n += 3;
        }
    }
    /* trailing blank lines go */
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' ')) n--;
    out[n] = 0;
}

/* ------------------------------------------------------------ the release */

static int upd_copy(char *dst, size_t cap, const char *src) {
    if (!src || strlen(src) >= cap) return 0;
    memcpy(dst, src, strlen(src) + 1);
    return 1;
}

static int upd_asset_get(const uj *assets, const char *name, const char *base_dl, const char *tag, int64_t max,
                         upd_asset *a, char *err, size_t cap) {
    const uj *hit = NULL;
    for (int i = 0; assets && assets->t == UJ_ARR && i < assets->n; i++) {
        const char *nm = uj_str(&assets->kids[i], "name");
        if (nm && !strcmp(nm, name)) {
            if (hit) { snprintf(err, cap, "the release lists %s twice", name); return -1; }
            hit = &assets->kids[i];
        }
    }
    if (!hit) { snprintf(err, cap, "the release has no %s", name); return -1; }
    const char *url = uj_str(hit, "browser_download_url");
    const uj *sz = uj_get(hit, "size");
    if (!url || !sz || sz->t != UJ_NUM || sz->num < 1 || sz->num > (double)max) {
        snprintf(err, cap, "%s: no download address or an unexpected size", name);
        return -1;
    }
    /* exactly <base_dl><tag>/<name> (the owner's spelling may differ in case) */
    size_t bl = strlen(base_dl), tl = strlen(tag), nl = strlen(name);
    if (strlen(url) != bl + tl + 1 + nl || !upd_ieq_n(url, base_dl, bl) || memcmp(url + bl, tag, tl) ||
        url[bl + tl] != '/' || memcmp(url + bl + tl + 1, name, nl)) {
        snprintf(err, cap, "%s is not offered from the release's own download address", name);
        return -1;
    }
    if (!upd_copy(a->name, sizeof a->name, name) || !upd_copy(a->url, sizeof a->url, url)) {
        snprintf(err, cap, "%s: the address is too long", name);
        return -1;
    }
    a->size = (int64_t)sz->num;
    return 0;
}

int upd_release_parse(const char *json, size_t n, const char *base_dl, upd_release *r, char *err, size_t cap) {
    memset(r, 0, sizeof *r);
    if (!json || n == 0 || n > UPD_JSON_MAX) {
        snprintf(err, cap, "the release information is empty or too large");
        return -1;
    }
    ujp j = {json, json + n, 0, 0};
    uj root;
    int ok = ujp_value(&j, &root);
    ujp_ws(&j);
    if (!ok || j.p != j.end || root.t != UJ_OBJ) {
        uj_free_kids(&root);
        snprintf(err, cap, "the release information could not be read (not the JSON GitHub sends)");
        return -1;
    }
    int rc = -1;
    const char *tag = uj_str(&root, "tag_name");
    const uj *draft = uj_get(&root, "draft"), *pre = uj_get(&root, "prerelease");
    upd_ver v;
    if (!tag || !upd_copy(r->tag, sizeof r->tag, tag)) {
        snprintf(err, cap, "the release has no tag");
        goto out;
    }
    if ((draft && draft->t == UJ_BOOL && draft->b) || (pre && pre->t == UJ_BOOL && pre->b) || !draft || !pre) {
        snprintf(err, cap, "the newest release is a draft or a pre-release (not offered)");
        goto out;
    }
    if (!upd_ver_parse(tag, &v) || v.pre[0] || v.dev || strchr(tag, ' ') || strchr(tag, '+')) {
        snprintf(err, cap, "the release's tag %s is not a version", tag);
        goto out;
    }
    snprintf(r->version, sizeof r->version, "%s", tag + (tag[0] == 'v' || tag[0] == 'V'));
    {
        const char *t = uj_str(&root, "name");
        snprintf(r->title, sizeof r->title, "%s", t && *t ? t : r->tag);
        const char *h = uj_str(&root, "html_url");
        if (h && !strncmp(h, "https://github.com/", 19)) snprintf(r->html_url, sizeof r->html_url, "%s", h);
        upd_plain_notes(uj_str(&root, "body"), r->notes, sizeof r->notes);
    }
    {
        char zname[128];
        snprintf(zname, sizeof zname, "%s-v%s-Windows-x64.zip", game_zip_prefix(), r->version);
        const uj *assets = uj_get(&root, "assets");
        if (upd_asset_get(assets, zname, base_dl, tag, UPD_ZIP_MAX, &r->zip, err, cap)) goto out;
        if (upd_asset_get(assets, "SHA256SUMS.txt", base_dl, tag, UPD_SUMS_MAX, &r->sums, err, cap)) goto out;
    }
    rc = 0;
out:
    uj_free_kids(&root);
    return rc;
}

/* ------------------------------------------------------------ zip names and URLs */

int upd_zip_name_ok(const char *name) {
    size_t n = name ? strlen(name) : 0;
    const char *root = game_zip_dir();
    size_t rl = strlen(root);
    if (n == 0 || n > 200 || strncmp(name, root, rl) || name[rl] != '/') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || strchr("\\:*?\"<>|", c)) return 0;
    }
    const char *p = name;
    while (*p) {
        size_t k = strcspn(p, "/");
        int last = p[k] == 0;
        if (k == 0) return 0;   /* "//" */
        if ((k == 1 && p[0] == '.') || (k == 2 && p[0] == '.' && p[1] == '.')) return 0;
        if (p[k - 1] == '.' || p[k - 1] == ' ' || p[0] == ' ') return 0;
        /* a device name, with or without an extension */
        size_t b = strcspn(p, "./");
        static const char *const dev[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", NULL};
        for (int d = 0; dev[d]; d++)
            if (b == strlen(dev[d]) && upd_ieq_n(p, dev[d], b)) return 0;
        if (b == 4 && (upd_ieq_n(p, "COM", 3) || upd_ieq_n(p, "LPT", 3)) && p[3] >= '0' && p[3] <= '9') return 0;
        p += k;
        if (last) break;
        p++;   /* the '/'; a trailing one (a directory entry) ends the name */
    }
    return 1;
}

int upd_test_base_ok(const char *base) {
    const char *p;
    if (!base) return 0;
    if (!strncmp(base, "http://127.0.0.1:", 17)) p = base + 17;
    else if (!strncmp(base, "http://localhost:", 17)) p = base + 17;
    else return 0;
    size_t d = 0;
    while (isdigit((unsigned char)p[d])) d++;
    return d >= 1 && d <= 5 && p[d] == 0 && atoi(p) > 0 && atoi(p) < 65536;
}

int upd_url_allowed(const char *url, const char *test_base) {
    if (!url) return 0;
    for (const char *c = url; *c; c++)
        if ((unsigned char)*c <= 0x20 || (unsigned char)*c >= 0x7f || *c == '\\') return 0;
    if (test_base) {
        size_t n = strlen(test_base);
        return !strncmp(url, test_base, n) && url[n] == '/';
    }
    if (strncmp(url, "https://", 8)) return 0;
    const char *h = url + 8;
    size_t hl = strcspn(h, "/?#");
    if (!hl || memchr(h, '@', hl) || memchr(h, ':', hl)) return 0;   /* no user info, no port */
    if (h[hl] != '/') return 0;
    static const char *const hosts[] = {"api.github.com", "github.com", "objects.githubusercontent.com",
                                        "release-assets.githubusercontent.com", NULL};
    for (int i = 0; hosts[i]; i++)
        if (hl == strlen(hosts[i]) && upd_ieq_n(h, hosts[i], hl)) return 1;
    return 0;
}
