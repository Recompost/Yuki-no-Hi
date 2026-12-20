/* Scripted / recorded controller input, timed in guest vblanks.  See
 * input_script.h for the format.  No host dependencies (unit-tested by
 * runtime/tests/test_input_script.c); maple_input.c wires it to the pad. */
#include "input_script.h"
#include "kbm.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *name; uint32_t bit; } k_buttons[] = {
    {"A", INS_A}, {"B", INS_B}, {"X", INS_X}, {"Y", INS_Y}, {"C", INS_C}, {"Z", INS_Z},
    {"D", INS_D}, {"START", INS_START}, {"UP", INS_UP}, {"DOWN", INS_DOWN},
    {"LEFT", INS_LEFT}, {"RIGHT", INS_RIGHT}, {"BACK", INS_BACK}, {"RS", INS_RS}, {"LB", INS_LB}, {"RB", INS_RB},
};

void ins_pad_idle(ins_pad *p) {
    memset(p, 0, sizeof *p);
    p->x = p->y = 0x80;
}

static int pad_is_idle(const ins_pad *p) {
    return !p->buttons && !p->lt && !p->rt && p->x == 0x80 && p->y == 0x80;
}

static int pad_eq(const ins_pad *a, const ins_pad *b) {
    return a->buttons == b->buttons && a->lt == b->lt && a->rt == b->rt && a->x == b->x &&
           a->y == b->y;
}

static uint8_t axis_byte(double v) {   /* -1..1 -> 0..255: 128 + 128 v, clamped */
    double a = 128.0 + v * 128.0;
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return (uint8_t)lround(a);
}

static void script_seterr(char *err, size_t cap, int line, const char *fmt, ...) {
    if (!err || !cap) return;
    int n = snprintf(err, cap, "line %d: ", line);
    if (n < 0 || (size_t)n >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err + n, cap - (size_t)n, fmt, ap);
    va_end(ap);
}

static int parse_u64(const char *t, uint64_t *out) {
    char *end;
    if (!*t || *t == '-') return -1;
    unsigned long long v = strtoull(t, &end, 0);
    if (*end) return -1;
    *out = v;
    return 0;
}

static int parse_buttons(char *t, uint32_t *out) {
    *out = 0;
    if (!strcmp(t, "-") || !strcmp(t, "none") || !strcmp(t, "NONE")) return 0;
    for (char *tok = t; tok && *tok;) {
        char *plus = strchr(tok, '+');
        if (plus) *plus = 0;
        for (char *p = tok; *p; p++) *p = (char)toupper((unsigned char)*p);
        size_t i;
        for (i = 0; i < sizeof k_buttons / sizeof k_buttons[0]; i++)
            if (!strcmp(tok, k_buttons[i].name)) { *out |= k_buttons[i].bit; break; }
        if (i == sizeof k_buttons / sizeof k_buttons[0]) {
            if (!strcmp(tok, "L")) *out |= 1u << 30;        /* triggers: resolved by caller */
            else if (!strcmp(tok, "R")) *out |= 1u << 31;
            else return -1;
        }
        tok = plus ? plus + 1 : NULL;
    }
    return 0;
}

static ins_item *push(ins_script *s) {
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 32;
        ins_item *ni = (ins_item *)realloc(s->items, nc * sizeof *ni);
        if (!ni) return NULL;
        s->items = ni;
        s->cap = nc;
    }
    ins_item *it = &s->items[s->n++];
    memset(it, 0, sizeof *it);
    return it;
}

#define MAX_TOK 16

static int parse_line(ins_script *s, char *line, int lineno, char *err, size_t errcap) {
    char *hash = strchr(line, '#');
    if (hash) *hash = 0;
    /* `log` keeps the rest of the line verbatim */
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (!strncmp(p, "log", 3) && (p[3] == ' ' || p[3] == '\t' || !p[3])) {
        ins_item *it = push(s);
        if (!it) return -1;
        it->kind = INS_LOG;
        it->line = lineno;
        char *t = p + 3;
        while (*t == ' ' || *t == '\t') t++;
        size_t n = strlen(t);
        while (n && (t[n - 1] == ' ' || t[n - 1] == '\t' || t[n - 1] == '\r')) n--;
        it->text = (char *)malloc(n + 1);
        if (!it->text) return -1;
        memcpy(it->text, t, n);
        it->text[n] = 0;
        return 0;
    }
    char *tok[MAX_TOK];
    int nt = 0;
    for (char *q = strtok(p, " \t\r"); q; q = strtok(NULL, " \t\r")) {
        if (nt == MAX_TOK) { script_seterr(err, errcap, lineno, "too many fields"); return -1; }
        tok[nt++] = q;
    }
    if (!nt) return 0;

    ins_item *it = push(s);
    if (!it) return -1;
    it->line = lineno;
    if (!strcmp(tok[0], "wait")) {
        it->kind = INS_WAIT;
        if (nt != 2 || parse_u64(tok[1], &it->time)) {
            script_seterr(err, errcap, lineno, "usage: wait <vblanks>");
            return -1;
        }
        return 0;
    }
    if (!strcmp(tok[0], "walk-to")) {
        /* walk-to <x> <z> [radius] [timeout] [speed=<0..1>] [push] */
        it->kind = INS_WALK_TO;
        it->radius = 3.f;
        it->speed = 1.f;
        char *e1, *e2;
        /* `walk-to @<addr>` takes no z: two tokens are enough (review round 2 N13) */
        if (nt < 2 || (nt < 3 && tok[1][0] != '@')) {
            script_seterr(err, errcap, lineno, "usage: walk-to <x> <z> | @<addr> [radius] [timeout] [speed=s] [push]");
            return -1;
        }
        int first = 3;
        if (tok[1][0] == '@') {   /* walk-to @<addr>: follow the x, z floats at addr, addr + 8 (an object) */
            unsigned long a = strtoul(tok[1] + 1, &e1, 16);
            if (*e1 || !a) { script_seterr(err, errcap, lineno, "walk-to: bad @address"); return -1; }
            it->follow = (uint32_t)a;
            first = 2;
        } else {
            it->tx = strtof(tok[1], &e1);
            it->tz = strtof(tok[2], &e2);
            if (*e1 || *e2) { script_seterr(err, errcap, lineno, "walk-to: bad coordinates"); return -1; }
        }
        int pos = 0;
        for (int i = first; i < nt; i++) {
            char *end;
            if (!strcmp(tok[i], "push")) {
                it->every = 1;   /* reused: a timeout ends the walk without failing */
            } else if (!strncmp(tok[i], "speed=", 6)) {
                it->speed = strtof(tok[i] + 6, &end);
                if (*end || !(it->speed > 0.f && it->speed <= 1.f)) { script_seterr(err, errcap, lineno, "speed must be 0..1"); return -1; }
            } else if (pos == 0) {
                it->radius = strtof(tok[i], &end);
                if (*end || !(it->radius > 0.f)) { script_seterr(err, errcap, lineno, "walk-to: bad radius"); return -1; }
                pos++;
            } else if (pos == 1) {
                if (parse_u64(tok[i], &it->timeout)) { script_seterr(err, errcap, lineno, "walk-to: bad timeout"); return -1; }
                pos++;
            } else {
                script_seterr(err, errcap, lineno, "usage: walk-to <x> <z> [radius] [timeout] [speed=s] [push]");
                return -1;
            }
        }
        ins_pad_idle(&it->pad);
        return 0;
    }
    if (!strncmp(tok[0], "wait-mem", 8)) {
        it->kind = INS_WAIT_MEM;
        const char *sz = tok[0] + 8;
        it->isfloat = !strcmp(sz, "f");
        it->size = !strcmp(sz, "8") ? 1 : !strcmp(sz, "16") ? 2 : (!strcmp(sz, "32") || !*sz || it->isfloat) ? 4 : 0;
        uint64_t a, v = 0;
        static const char *const ops[] = {"==", "!=", "<", "<=", ">", ">=", "&"};
        int opok = 0;
        if (nt >= 4)
            for (size_t i = 0; i < sizeof ops / sizeof ops[0] - (it->isfloat ? 1 : 0); i++)
                if (!strcmp(tok[2], ops[i])) opok = 1;
        static const char usage[] =
            "usage: wait-mem<8|16|32|f> <addr> <op> <value> [timeout] [press=<buttons> every=<n> frames=<n> x=<f> y=<f>]";
        int badv = 0;
        if (it->isfloat && nt >= 4) {
            char *end;
            float f = (float)strtod(tok[3], &end);
            uint32_t bits;
            memcpy(&bits, &f, 4);
            v = bits;
            badv = *end || !*tok[3];
        } else if (nt >= 4) {
            badv = parse_u64(tok[3], &v);
        }
        if (!it->size || nt < 4 || parse_u64(tok[1], &a) || !opok || badv) {
            script_seterr(err, errcap, lineno, usage);
            return -1;
        }
        it->addr = (uint32_t)a;
        it->value = (uint32_t)v;
        strcpy(it->op, tok[2]);
        ins_pad_idle(&it->pad);
        it->frames = INS_DEFAULT_FRAMES;
        int have_press = 0;
        for (int i = 4; i < nt; i++) {
            char *eq = strchr(tok[i], '=');
            uint64_t n;
            if (!eq) {
                if (i != 4 || parse_u64(tok[i], &it->timeout)) { script_seterr(err, errcap, lineno, usage); return -1; }
                continue;
            }
            *eq = 0;
            if (!strcmp(tok[i], "press")) {
                uint32_t b;
                if (parse_buttons(eq + 1, &b)) { script_seterr(err, errcap, lineno, "bad buttons '%s'", eq + 1); return -1; }
                if (b & (1u << 30)) it->pad.lt = 255;
                if (b & (1u << 31)) it->pad.rt = 255;
                it->pad.buttons = b & (0xFFFFu | INS_HOST);
                have_press = 1;
            } else if (!strcmp(tok[i], "every") && !parse_u64(eq + 1, &n) && n > 0 && n < 0xFFFFFFFFu) {
                it->every = n;
            } else if (!strcmp(tok[i], "frames") && !parse_u64(eq + 1, &n) && n > 0 && n < 0xFFFFFFFFu) {
                it->frames = (uint32_t)n;
            } else if (!strcmp(tok[i], "x") || !strcmp(tok[i], "y")) {
                char *end;
                double d = strtod(eq + 1, &end);
                if (*end || !eq[1] || d < -1.01 || d > 1.01) {
                    script_seterr(err, errcap, lineno, "%s must be -1..1", tok[i]);
                    return -1;
                }
                if (tok[i][0] == 'x') { it->pad.x = axis_byte(d); it->has_x = 1; }
                else { it->pad.y = axis_byte(d); it->has_y = 1; }
            } else {
                script_seterr(err, errcap, lineno, usage);
                return -1;
            }
        }
        if ((it->has_x || it->has_y) && !have_press) {
            script_seterr(err, errcap, lineno, "x= and y= need press= (press=- for the stick alone)");
            return -1;
        }
        if (have_press != (it->every != 0)) {
            script_seterr(err, errcap, lineno, "press= and every= go together");
            return -1;
        }
        return 0;
    }
    if (!strncmp(tok[0], "poke", 4)) {
        it->kind = INS_POKE;
        const char *sz = tok[0] + 4;
        it->isfloat = !strcmp(sz, "f");
        it->size = !strcmp(sz, "8") ? 1 : !strcmp(sz, "16") ? 2 : (!strcmp(sz, "32") || it->isfloat) ? 4 : 0;
        uint64_t a, v = 0;
        int badv = nt != 3;
        if (!badv && it->isfloat) {
            char *end;
            float f = (float)strtod(tok[2], &end);
            uint32_t bits;
            memcpy(&bits, &f, 4);
            v = bits;
            badv = *end || !*tok[2];
        } else if (!badv) {
            badv = parse_u64(tok[2], &v);
        }
        if (!it->size || badv || parse_u64(tok[1], &a)) {
            script_seterr(err, errcap, lineno, "usage: poke<8|16|32|f> <addr> <value>");
            return -1;
        }
        it->addr = (uint32_t)a;
        it->value = (uint32_t)v;
        return 0;
    }
    if (!strcmp(tok[0], "bugreport")) {
        it->kind = INS_BUGREPORT;
        if (nt != 1) { script_seterr(err, errcap, lineno, "usage: bugreport"); return -1; }
        return 0;
    }
    if (!strcmp(tok[0], "tray-open") || !strcmp(tok[0], "disc")) {
        it->kind = INS_DISC;
        int open = tok[0][0] == 't';
        if (open ? nt != 1 : nt != 2 || atoi(tok[1]) < 1) {
            script_seterr(err, errcap, lineno, open ? "usage: tray-open" : "usage: disc <n> (1, 2, ...)");
            return -1;
        }
        it->code = open ? 0 : atoi(tok[1]);
        return 0;
    }
    if (!strcmp(tok[0], "exit")) {
        it->kind = INS_EXIT;
        if (nt > 2) { script_seterr(err, errcap, lineno, "usage: exit [code]"); return -1; }
        it->code = nt == 2 ? atoi(tok[1]) : 0;
        return 0;
    }
    if (!strcmp(tok[0], "dump-ram") || !strcmp(tok[0], "hash") || !strcmp(tok[0], "savestate") ||
        !strcmp(tok[0], "loadstate")) {
        int is_hash = tok[0][0] == 'h';
        it->kind = is_hash ? INS_HASH : tok[0][0] == 'd' ? INS_DUMP_RAM : tok[0][0] == 's' ? INS_SAVESTATE : INS_LOADSTATE;
        if (nt != 2) {
            script_seterr(err, errcap, lineno, "usage: %s <%s>", tok[0], is_hash ? "label" : "file");
            return -1;
        }
        it->text = (char *)malloc(strlen(tok[1]) + 1);
        if (!it->text) return -1;
        strcpy(it->text, tok[1]);
        return 0;
    }

    /* a press */
    it->kind = INS_PRESS;
    const char *t = tok[0];
    if (*t == '+') { it->relative = 1; t++; }
    if (parse_u64(t, &it->time)) {
        script_seterr(err, errcap, lineno, "unknown item '%s'", tok[0]);
        return -1;
    }
    if (nt < 2) { script_seterr(err, errcap, lineno, "missing buttons (use '-' for none)"); return -1; }
    ins_pad_idle(&it->pad);
    uint32_t b;
    if (parse_buttons(tok[1], &b)) { script_seterr(err, errcap, lineno, "bad buttons '%s'", tok[1]); return -1; }
    if (b & (1u << 30)) it->pad.lt = 255;
    if (b & (1u << 31)) it->pad.rt = 255;
    it->pad.buttons = b & (0xFFFFu | INS_HOST);
    it->frames = INS_DEFAULT_FRAMES;
    for (int i = 2; i < nt; i++) {
        char *eq = strchr(tok[i], '=');
        if (!eq) {
            uint64_t f;
            if (i != 2 || parse_u64(tok[i], &f) || f == 0 || f > 0xFFFFFFFFu) {
                script_seterr(err, errcap, lineno, "bad frame count '%s'", tok[i]);
                return -1;
            }
            it->frames = (uint32_t)f;
            continue;
        }
        *eq = 0;
        char *val = eq + 1, *end;
        if (!strcmp(tok[i], "x") || !strcmp(tok[i], "y")) {
            double d = strtod(val, &end);
            if (*end || !*val || d < -1.01 || d > 1.01) {
                script_seterr(err, errcap, lineno, "%s must be -1..1", tok[i]);
                return -1;
            }
            if (tok[i][0] == 'x') { it->pad.x = axis_byte(d); it->has_x = 1; }
            else { it->pad.y = axis_byte(d); it->has_y = 1; }
        } else if (!strcmp(tok[i], "lt") || !strcmp(tok[i], "rt")) {
            long n = strtol(val, &end, 0);
            if (*end || !*val || n < 0 || n > 255) {
                script_seterr(err, errcap, lineno, "%s must be 0..255", tok[i]);
                return -1;
            }
            if (tok[i][0] == 'l') it->pad.lt = (uint8_t)n;
            else it->pad.rt = (uint8_t)n;
        } else if (!strcmp(tok[i], "keys")) {
            for (char *k = val; k && *k;) {
                char *plus = strchr(k, '+');
                if (plus) *plus = 0;
                int vk = kbm_key_parse(k);
                if (vk <= 0 || it->nkeys >= (int)sizeof it->keys) {
                    script_seterr(err, errcap, lineno, "bad key '%s' (kbm.h names, at most 6)", k);
                    return -1;
                }
                it->keys[it->nkeys++] = (uint8_t)vk;
                k = plus ? plus + 1 : NULL;
            }
        } else if (!strcmp(tok[i], "wheel")) {
            it->wheel = strtof(val, &end);
            if (*end || end == val) { script_seterr(err, errcap, lineno, "usage: wheel=<notches per vblank>"); return -1; }
        } else if (!strcmp(tok[i], "rstick")) {
            char *e2;
            it->rsx = strtof(val, &end);
            if (*end != ',' || end == val) { script_seterr(err, errcap, lineno, "usage: rstick=<x>,<y>"); return -1; }
            it->rsy = strtof(end + 1, &e2);
            if (*e2 || e2 == end + 1 || it->rsx < -1.01f || it->rsx > 1.01f || it->rsy < -1.01f || it->rsy > 1.01f) {
                script_seterr(err, errcap, lineno, "usage: rstick=<x>,<y> (each -1..1)");
                return -1;
            }
            it->has_rs = 1;
        } else if (!strcmp(tok[i], "mouse")) {
            char *e2;
            it->mx = strtof(val, &end);
            if (*end != ',' || end == val) { script_seterr(err, errcap, lineno, "usage: mouse=<dx>,<dy>"); return -1; }
            it->my = strtof(end + 1, &e2);
            if (*e2 || e2 == end + 1) { script_seterr(err, errcap, lineno, "usage: mouse=<dx>,<dy>"); return -1; }
        } else {
            script_seterr(err, errcap, lineno, "unknown option '%s'", tok[i]);
            return -1;
        }
    }
    return 0;
}

int ins_parse(ins_script *s, const char *text, char *err, size_t errcap) {
    memset(s, 0, sizeof *s);
    s->log = stderr;
    if (err && errcap) err[0] = 0;
    int lineno = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char *buf = (char *)malloc(n + 1);
        if (!buf) { ins_free(s); return -1; }
        memcpy(buf, p, n);
        buf[n] = 0;
        lineno++;
        int r = parse_line(s, buf, lineno, err, errcap);
        free(buf);
        if (r) { ins_free(s); return -1; }
        p += n;
        if (*p) p++;
    }
    return 0;
}

typedef struct { char *p; size_t n, cap; int oom; } sbuf;

static void sb_add(sbuf *b, const char *s, size_t n) {
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (b->n + n + 1 > nc) nc *= 2;
        char *np = (char *)realloc(b->p, nc);
        if (!np) { b->oom = 1; return; }
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

/* appends the file's text to b with `include <file>` lines (paths relative
 * to the including file) replaced by that file's text */
static int load_expand(sbuf *b, const char *path, int depth, char *err, size_t errcap) {
    if (depth > 8) { snprintf(err, errcap, "%s: includes nested too deeply", path); return -1; }
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errcap, "cannot open %s", path); return -1; }
    sbuf t = {0};
    char chunk[4096];
    for (size_t r; (r = fread(chunk, 1, sizeof chunk, f)) > 0;) sb_add(&t, chunk, r);
    fclose(f);
    if (t.oom) { free(t.p); snprintf(err, errcap, "out of memory"); return -1; }
    int rc = 0;
    for (const char *p = t.p ? t.p : ""; *p && !rc;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) + 1 : strlen(p);
        const char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "include", 7) && (q[7] == ' ' || q[7] == '\t')) {
            char name[512], full[1024];
            const char *a = q + 7;
            while (*a == ' ' || *a == '\t') a++;
            size_t m = 0;
            while (a[m] && a[m] != '\n' && a[m] != '\r' && a[m] != '#' && m < sizeof name - 1) {
                name[m] = a[m];
                m++;
            }
            while (m && (name[m - 1] == ' ' || name[m - 1] == '\t')) m--;
            name[m] = 0;
            const char *slash = strrchr(path, '/'), *bs = strrchr(path, '\\');
            if (bs && (!slash || bs > slash)) slash = bs;
            int absolute = name[0] == '/' || name[0] == '\\' || (name[0] && name[1] == ':');
            if (slash && !absolute)
                snprintf(full, sizeof full, "%.*s%s", (int)(slash - path + 1), path, name);
            else
                snprintf(full, sizeof full, "%s", name);
            rc = load_expand(b, full, depth + 1, err, errcap);
            sb_add(b, "\n", 1);
        } else {
            sb_add(b, p, n);
        }
        p += n;
    }
    free(t.p);
    if (!rc && b->n && b->p[b->n - 1] != '\n') sb_add(b, "\n", 1);
    if (b->oom && !rc) { snprintf(err, errcap, "out of memory"); rc = -1; }
    return rc;
}

int ins_load(ins_script *s, const char *path, char *err, size_t errcap) {
    sbuf b = {0};
    memset(s, 0, sizeof *s);
    if (load_expand(&b, path, 0, err, errcap)) { free(b.p); return -1; }
    int r = ins_parse(s, b.p ? b.p : "", err, errcap);
    free(b.p);
    return r;
}

void ins_free(ins_script *s) {
    for (size_t i = 0; i < s->n; i++) free(s->items[i].text);
    free(s->items);
    memset(s, 0, sizeof *s);
}

static int compare(const char *op, uint32_t a, uint32_t b) {
    if (!strcmp(op, "==")) return a == b;
    if (!strcmp(op, "!=")) return a != b;
    if (!strcmp(op, "<")) return a < b;
    if (!strcmp(op, "<=")) return a <= b;
    if (!strcmp(op, ">")) return a > b;
    if (!strcmp(op, ">=")) return a >= b;
    return (a & b) != 0;   /* & */
}

static int compare_f(const char *op, uint32_t a, uint32_t b) {
    float x, y;
    memcpy(&x, &a, 4);
    memcpy(&y, &b, 4);
    if (!strcmp(op, "==")) return x == y;
    if (!strcmp(op, "!=")) return x != y;
    if (!strcmp(op, "<")) return x < y;
    if (!strcmp(op, "<=")) return x <= y;
    if (!strcmp(op, ">")) return x > y;
    return x >= y;
}

static double as_float(uint32_t a) {
    float x;
    memcpy(&x, &a, 4);
    return x;
}

static void activate(ins_script *s, uint64_t end, const ins_item *it) {
    if (s->nact == (int)(sizeof s->act / sizeof s->act[0])) {   /* drop the oldest */
        memmove(&s->act[0], &s->act[1], sizeof s->act[0] * (size_t)(s->nact - 1));
        s->nact--;
    }
    ins_active *a = &s->act[s->nact++];
    a->end = end;
    a->pad = it->pad;
    a->has_x = it->has_x;
    a->has_y = it->has_y;
    s->last_end = end;
    if (it->kind == INS_PRESS && (it->nkeys || it->mx != 0.f || it->my != 0.f || it->wheel != 0.f || it->has_rs)) {
        int n = (int)(sizeof s->kact / sizeof s->kact[0]);
        if (s->nkact == n) {
            memmove(&s->kact[0], &s->kact[1], sizeof s->kact[0] * (size_t)(n - 1));
            s->nkact--;
        }
        s->kact[s->nkact].end = end;
        memcpy(s->kact[s->nkact].keys, it->keys, sizeof it->keys);
        s->kact[s->nkact].nkeys = it->nkeys;
        s->kact[s->nkact].mx = it->mx;
        s->kact[s->nkact].my = it->my;
        s->kact[s->nkact].wheel = it->wheel;
        s->kact[s->nkact].rx = it->rsx;
        s->kact[s->nkact].ry = it->rsy;
        s->nkact++;
    }
}

int ins_step(ins_script *s, uint64_t v, ins_read_fn rd, void *user, ins_pad *out) {
    if (s->done) return 0;
    if (!s->started) {
        s->started = 1;
        s->base = s->last_end = 0;
    }
    /* issue every item whose time has come */
    while (s->next < s->n) {
        ins_item *it = &s->items[s->next];
        /* a `wait <n>` holds up every later item, not only presses (an
         * `exit` or `dump-ram` after it used to run at once) */
        if (it->kind != INS_PRESS && it->kind != INS_WAIT && s->base > v) break;
        if (it->kind == INS_PRESS) {
            uint64_t t = it->relative ? s->last_end + it->time : s->base + it->time;
            if (t > v) break;
            activate(s, t + it->frames, it);
        } else if (it->kind == INS_WAIT) {
            s->base = s->last_end = s->last_end + it->time;
        } else if (it->kind == INS_WAIT_MEM) {
            uint32_t val = rd ? rd(user, it->addr, it->size) : 0;
            if (!(it->isfloat ? compare_f(it->op, val, it->value) : compare(it->op, val, it->value))) {
                if (!s->wait_since) {
                    s->wait_since = v + 1;   /* +1: 0 means unset */
                    s->wait_next_press = v;
                }
                if (it->every && v >= s->wait_next_press) {
                    activate(s, v + it->frames, it);
                    s->wait_next_press = v + it->every;
                }
                if (it->timeout && v + 1 - s->wait_since >= it->timeout) {
                    if (s->log && it->isfloat)
                        fprintf(s->log, "[input] vblank %llu: line %d: wait-memf 0x%08X %s %g timed out (value %g); script stopped\n",
                                (unsigned long long)v, it->line, it->addr, it->op, as_float(it->value), as_float(val));
                    else if (s->log)
                        fprintf(s->log, "[input] vblank %llu: line %d: wait-mem 0x%08X %s 0x%X timed out (value 0x%X); script stopped\n",
                                (unsigned long long)v, it->line, it->addr, it->op, it->value, val);
                    s->failed = 1;
                    s->done = 1;
                    s->nact = 0;
                    return 0;
                }
                break;
            }
            if (s->log && it->isfloat)
                fprintf(s->log, "[input] vblank %llu: line %d: wait-memf 0x%08X %s %g satisfied (%g)\n",
                        (unsigned long long)v, it->line, it->addr, it->op, as_float(it->value), as_float(val));
            else if (s->log)
                fprintf(s->log, "[input] vblank %llu: line %d: wait-mem 0x%08X %s 0x%X satisfied (0x%X)\n",
                        (unsigned long long)v, it->line, it->addr, it->op, it->value, val);
            s->wait_since = 0;
            s->base = s->last_end = v;
        } else if (it->kind == INS_WALK_TO) {
            /* steer the stick toward (tx, tz): the stick is camera-relative
             * (up = from the eye toward the target, findings skill) */
            float p[2], cam[6];
            uint32_t w;
            w = rd ? rd(user, INS_PLAYER_X, 4) : 0; memcpy(&p[0], &w, 4);
            w = rd ? rd(user, INS_PLAYER_X + 8, 4) : 0; memcpy(&p[1], &w, 4);
            for (int k = 0; k < 6; k++) { w = rd ? rd(user, INS_CAM_EYE + 4u * (uint32_t)k, 4) : 0; memcpy(&cam[k], &w, 4); }
            if (it->follow && rd) {   /* the target moves: read it every vblank */
                w = rd(user, it->follow, 4); memcpy(&it->tx, &w, 4);
                w = rd(user, it->follow + 8, 4); memcpy(&it->tz, &w, 4);
            }
            float dx = it->tx - p[0], dz = it->tz - p[1], d = sqrtf(dx * dx + dz * dz);
            if (!s->wait_since) s->wait_since = v + 1;
            if (d <= it->radius) {
                if (s->log)
                    fprintf(s->log, "[input] vblank %llu: line %d: walk-to %g %g reached (%.1f %.1f)\n", (unsigned long long)v,
                            it->line, it->tx, it->tz, p[0], p[1]);
                s->wait_since = 0;
                s->base = s->last_end = v;
            } else if (it->timeout && v + 1 - s->wait_since >= it->timeout && it->every) {
                /* `push`: walking into something on purpose (to face it) */
                if (s->log)
                    fprintf(s->log, "[input] vblank %llu: line %d: walk-to %g %g pushed to (%.1f %.1f)\n", (unsigned long long)v,
                            it->line, it->tx, it->tz, p[0], p[1]);
                s->wait_since = 0;
                s->base = s->last_end = v;
            } else if (it->timeout && v + 1 - s->wait_since >= it->timeout) {
                if (s->log)
                    fprintf(s->log, "[input] vblank %llu: line %d: walk-to %g %g timed out at (%.1f %.1f); script stopped\n",
                            (unsigned long long)v, it->line, it->tx, it->tz, p[0], p[1]);
                s->failed = 1;
                s->done = 1;
                s->nact = 0;
                return 0;
            } else {
                float fx = cam[3] - cam[0], fz = cam[5] - cam[2], fl = sqrtf(fx * fx + fz * fz);
                ins_item st = *it;
                ins_pad_idle(&st.pad);
                if (fl > 1e-4f && d > 0.f) {
                    fx /= fl; fz /= fl;
                    dx /= d; dz /= d;
                    float sx = dx * -fz + dz * fx, sy = -(dx * fx + dz * fz);   /* right = (-fz, fx) */
                    float m = fabsf(sx) > fabsf(sy) ? fabsf(sx) : fabsf(sy);
                    if (m > 0.f) { sx /= m; sy /= m; }   /* full tilt on the major axis */
                    sx *= it->speed; sy *= it->speed;
                    st.pad.x = axis_byte(sx);
                    st.pad.y = axis_byte(sy);
                    st.has_x = st.has_y = 1;
                }
                activate(s, v + 1, &st);
                break;
            }
        } else if (it->kind == INS_LOG) {
            if (s->log) fprintf(s->log, "[input] vblank %llu: %s\n", (unsigned long long)v, it->text);
        } else if (it->kind == INS_DUMP_RAM) {
            if (s->dump_ram) {
                s->dump_ram(s->dump_user, it->text);
                if (s->log) fprintf(s->log, "[input] vblank %llu: RAM -> %s\n", (unsigned long long)v, it->text);
            }
        } else if (it->kind == INS_POKE) {
            if (s->poke) s->poke(s->dump_user, it->addr, it->size, it->value);
            if (s->log) fprintf(s->log, "[input] vblank %llu: line %d: poke 0x%08X = 0x%X\n", (unsigned long long)v,
                                it->line, it->addr, it->value);
        } else if (it->kind == INS_HASH) {
            if (s->hash) s->hash(s->dump_user, it->text, v);
        } else if (it->kind == INS_BUGREPORT) {
            if (s->log) fprintf(s->log, "[input] vblank %llu: bug report\n", (unsigned long long)v);
            if (s->report) s->report(s->dump_user);
        } else if (it->kind == INS_DISC) {
            if (s->log) {
                if (it->code) fprintf(s->log, "[input] vblank %llu: disc %d in, tray closed\n", (unsigned long long)v, it->code);
                else fprintf(s->log, "[input] vblank %llu: tray open\n", (unsigned long long)v);
            }
            if (s->disc) s->disc(s->dump_user, it->code);
        } else if (it->kind == INS_SAVESTATE || it->kind == INS_LOADSTATE) {
            int load = it->kind == INS_LOADSTATE;
            if (s->state) s->state(s->dump_user, load, it->text, v);
            if (load) { s->next++; break; }   /* the rest runs after the load */
        } else if (it->kind == INS_EXIT) {
            if (s->log) fprintf(s->log, "[input] vblank %llu: exit %d\n", (unsigned long long)v, it->code);
            s->exit_requested = 1;
            s->exit_code = it->code;
        }
        s->next++;
    }
    /* drop finished presses */
    int k = 0;
    for (int i = 0; i < s->nact; i++)
        if (s->act[i].end > v) s->act[k++] = s->act[i];
    s->nact = k;

    ins_pad_idle(out);
    for (int i = 0; i < s->nact; i++) {
        const ins_active *a = &s->act[i];
        out->buttons |= a->pad.buttons;
        if (a->pad.lt > out->lt) out->lt = a->pad.lt;
        if (a->pad.rt > out->rt) out->rt = a->pad.rt;
        if (a->has_x) out->x = a->pad.x;
        if (a->has_y) out->y = a->pad.y;
    }
    k = 0;
    s->kb_nkeys = 0;
    s->kb_mx = s->kb_my = s->kb_wheel = 0.f;
    s->kb_rx = s->kb_ry = 0.f;
    for (int i = 0; i < s->nkact; i++) {
        if (s->kact[i].end <= v) continue;
        s->kact[k] = s->kact[i];
        for (int j = 0; j < s->kact[k].nkeys && s->kb_nkeys < (int)sizeof s->kb_keys; j++)
            s->kb_keys[s->kb_nkeys++] = s->kact[k].keys[j];
        s->kb_mx += s->kact[k].mx;
        s->kb_my += s->kact[k].my;
        s->kb_wheel += s->kact[k].wheel;
        if (s->kact[k].rx != 0.f || s->kact[k].ry != 0.f) {   /* the later press wins, as for x= / y= */
            s->kb_rx = s->kact[k].rx;
            s->kb_ry = s->kact[k].ry;
        }
        k++;
    }
    s->nkact = k;
    if (s->next >= s->n && !s->nact) {
        s->done = 1;
        if (s->log) fprintf(s->log, "[input] vblank %llu: script finished\n", (unsigned long long)v);
    }
    return 1;
}

/* ---- recorder ---- */
static void axis_text(char *out, size_t cap, const char *name, uint8_t b) {
    double d = ((double)b - 128.0) / 128.0;
    snprintf(out, cap, " %s=%.4f", name, d);
}

void ins_format(char *out, size_t cap, uint64_t start, uint64_t frames, const ins_pad *p) {
    char b[160] = "";
    size_t n = 0;
    for (size_t i = 0; i < sizeof k_buttons / sizeof k_buttons[0]; i++)
        if (p->buttons & k_buttons[i].bit)
            n += (size_t)snprintf(b + n, sizeof b - n, "%s%s", n ? "+" : "", k_buttons[i].name);
    if (!n) snprintf(b, sizeof b, "-");
    char extra[96] = "", t[32];
    if (p->x != 0x80) { axis_text(t, sizeof t, "x", p->x); strcat(extra, t); }
    if (p->y != 0x80) { axis_text(t, sizeof t, "y", p->y); strcat(extra, t); }
    if (p->lt) { snprintf(t, sizeof t, " lt=%u", p->lt); strcat(extra, t); }
    if (p->rt) { snprintf(t, sizeof t, " rt=%u", p->rt); strcat(extra, t); }
    snprintf(out, cap, "%llu %s %llu%s", (unsigned long long)start, b, (unsigned long long)frames, extra);
}

void ins_rec_open(ins_recorder *r, FILE *f) {
    memset(r, 0, sizeof *r);
    r->f = f;
    if (f) fprintf(f, "# recorded by ILLBLEED_INPUT_RECORD: <vblank> <buttons> <frames> [x= y= lt= rt=]\n");
}

static void rec_emit(ins_recorder *r, uint64_t end) {
    if (!r->f || !r->have || pad_is_idle(&r->cur) || end <= r->start) return;
    char line[256];
    ins_format(line, sizeof line, r->start, end - r->start, &r->cur);
    fprintf(r->f, "%s\n", line);
    fflush(r->f);
}

void ins_rec_feed(ins_recorder *r, uint64_t v, const ins_pad *p) {
    if (!r->f) return;
    if (r->have && pad_eq(&r->cur, p)) { r->last = v; return; }
    /* several polls in one vblank: the state that vblank ends with wins */
    if (r->have && v == r->start) { r->cur = *p; r->last = v; return; }
    if (r->have) rec_emit(r, v);
    r->cur = *p;
    r->start = r->last = v;
    r->have = 1;
}

void ins_rec_close(ins_recorder *r, uint64_t v) {
    if (!r->f) return;
    if (r->have) rec_emit(r, v > r->last ? v : r->last + 1);
    r->have = 0;
}
