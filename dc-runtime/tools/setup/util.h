/* Shared helpers for the installer (stillbleed-setup.exe) and the stub
 * (STILLBLEED.exe): UTF-8 paths over the wide Win32 API, SHA-256 (BCrypt),
 * a small JSON reader/writer, child processes.  Windows only. */
#ifndef STILLBLEED_SETUP_UTIL_H
#define STILLBLEED_SETUP_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The plain notice on setup's first screen (STILLBLEED.exe's window, the
 * console) and in the game's Settings > Help > About; the same words as the
 * README's opening note and DISCLAIMER.md (keep runtime/src/overlay.cpp's
 * copy the same). */
#include "product.h"   /* the product's names (STILLBLEED's by default) */
#define STILLBLEED_NOTICE PRODUCT_NOTICE

/* ---- strings ---- */
typedef struct { char *s; size_t len, cap; } sbuf;
void sb_add(sbuf *b, const char *s);
void sb_addn(sbuf *b, const char *s, size_t n);
void sb_printf(sbuf *b, const char *fmt, ...);
void sb_free(sbuf *b);
char *xstrdup(const char *s);
char *xprintf(const char *fmt, ...);        /* malloc'd */

/* ---- paths and files (UTF-8) ---- */
wchar_t *u2w(const char *s);                /* malloc'd */
char *w2u(const wchar_t *s);                /* malloc'd */
char *path_join(const char *a, const char *b);   /* malloc'd, '\\' */
char *path_dir(const char *p);              /* malloc'd parent, "" if none */
char *path_abs(const char *p);              /* malloc'd full path */
char *exe_dir(void);                        /* malloc'd folder of this .exe */
int path_exists(const char *p);
int path_is_dir(const char *p);
int mkdir_p(const char *p);                 /* 0 ok */
int rm_rf(const char *p);                   /* 0 ok (missing is ok) */
FILE *ufopen(const char *p, const char *mode);
int64_t file_size_u(const char *p);         /* -1 if missing */
int64_t file_mtime_u(const char *p);        /* FILETIME as int64, -1 if missing */
uint8_t *read_all(const char *p, size_t *len);   /* malloc'd, NUL-terminated */
int write_all(const char *p, const void *d, size_t n);
/* write to <p>.tmp, then rename over p, retrying while a scanner holds it */
int write_atomic(const char *p, const void *d, size_t n);
int copy_file_u(const char *from, const char *to);
int move_replace(const char *from, const char *to, int retries);   /* 0 ok */

/* ---- SHA-256 ---- */
typedef struct { void *alg, *hash; } sha256_ctx;
int sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *d, size_t n);
void sha256_final(sha256_ctx *c, char hex[65]);
int sha256_file(const char *p, char hex[65]);    /* 0 ok */
void sha256_mem(const void *d, size_t n, char hex[65]);

/* ---- JSON (read: a small DOM; write: sbuf helpers) ---- */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;
typedef struct jval jval;
struct jval {
    jtype t;
    double num;
    int b;
    char *str;           /* J_STR */
    char *key;           /* member name inside an object */
    jval *kids;          /* J_ARR/J_OBJ: array of n */
    int n;
};
jval *json_parse(const char *text, char *err, size_t errcap);
void json_free(jval *v);
const jval *json_get(const jval *obj, const char *key);         /* NULL if absent */
const char *json_str(const jval *obj, const char *key);         /* NULL if absent/not a string */
double json_num(const jval *obj, const char *key, double dflt);
void json_esc(sbuf *b, const char *s);       /* "quoted, escaped" */

/* ---- processes ---- */
typedef struct {
    void *proc;          /* HANDLE */
    void *out_read;      /* HANDLE: pipe of stdout+stderr, or NULL */
    int id;
} child;
/* env_extra: "K=V\0K=V\0\0" added (or replacing); path_prepend: put in front of PATH;
 * clean: drop the developer variables (INCLUDE, LIB, ...).  out_file: stdout+stderr
 * appended there (NULL: a pipe in c->out_read, or inherit when pipe = 0). */
int child_start(child *c, const char *cmdline, const char *cwd, const char *env_extra,
                const char *path_prepend, int clean, const char *out_file, int pipe);
/* child_start with a stdout pipe, but outside the kill-on-close job: it
 * outlives this process (STILLBLEED.exe's --apply-update, which must finish
 * or roll back on its own) */
int child_start_nojob(child *c, const char *cmdline, const char *cwd);
int child_wait(child *c, unsigned timeout_ms, unsigned long *code);   /* 0 done, 1 timeout */
void child_kill(child *c);
void child_close(child *c);
/* quote one argument for CreateProcess's command line */
void arg_add(sbuf *cmd, const char *a);
/* kill every child we start when this process dies */
void job_init(void);
void job_kill_all(void);

#endif
