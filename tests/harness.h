/*
 * harness.h - tiny test helpers: checks, a fake game memory, a scripted user interface
 */
#ifndef HARNESS_H
#define HARNESS_H

#include "cs_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int g_fail, g_checks;

#define CHECK(c)                                                              \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);               \
        }                                                                     \
    } while (0)

#define CHECK_INT(a, b)                                                                                   \
    do {                                                                                                  \
        long long va_ = (long long)(a), vb_ = (long long)(b);                                             \
        g_checks++;                                                                                       \
        if (va_ != vb_) {                                                                                 \
            g_fail++;                                                                                     \
            printf("FAIL %s:%d: %s == %s  (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va_, vb_);       \
        }                                                                                                 \
    } while (0)

#define CHECK_STR(a, b)                                                                                   \
    do {                                                                                                  \
        const char *sa_ = (a), *sb_ = (b);                                                                \
        g_checks++;                                                                                       \
        if (strcmp(sa_, sb_) != 0) {                                                                      \
            g_fail++;                                                                                     \
            printf("FAIL %s:%d: %s == %s  (\"%s\" vs \"%s\")\n", __FILE__, __LINE__, #a, #b, sa_, sb_);   \
        }                                                                                                 \
    } while (0)

/* ------------------------------------------------------------------ */
/* fake game memory                                                    */
/* ------------------------------------------------------------------ */
#define FM_MAX_REGIONS 8
#define FM_PAGE 4096u

typedef struct {
    uint64_t base, size;
    uint32_t flags;
    uint8_t *data;
    uint8_t *bad; /* one byte per page: 1 = reads and writes fail */
} fregion;

typedef struct {
    fregion r[FM_MAX_REGIONS];
    int n;
    long reads, writes, begins, ends;
    int write_fail; /* make every write fail */
} fmem;

fmem *fm_new(void);
void fm_free(fmem *m);
/* regions must be added in ascending order; base and size multiples of 4096 */
int fm_add(fmem *m, uint64_t base, uint64_t size, uint32_t flags);
void fm_bad_page(fmem *m, int region, uint64_t page);
cs_mem_ops fm_ops(fmem *m);
uint32_t fm_get(fmem *m, uint64_t addr, int w);        /* direct access, no checks */
void fm_put(fmem *m, uint64_t addr, int w, uint32_t v); /* direct access, no checks */
bool fm_readable(const fmem *m, uint64_t addr, size_t len);

/* ------------------------------------------------------------------ */
/* allocator that watches the engine's big buffers                     */
/* ------------------------------------------------------------------ */
typedef struct {
    long allocs, frees; /* calls                                                      */
    long live;          /* blocks handed out and not yet given back                   */
    long bad;           /* a block given back twice, unknown, or with a wrong size    */
    long fail_after;    /* -1 = never fail; otherwise this many calls still succeed   */
} alloc_stats;

extern alloc_stats g_al;
void al_install(void);   /* the engine takes its big buffers from the watching allocator */
void al_uninstall(void); /* back to malloc                                              */

/* ------------------------------------------------------------------ */
/* scripted user interface                                             */
/* ------------------------------------------------------------------ */
typedef enum { S_MENU, S_INPUT, S_MSG, S_CONFIRM, S_DO } step_kind;

typedef struct {
    step_kind kind;
    const char *arg; /* MENU: start of the line to choose ("<back>" = back out)
                        INPUT: text to type (NULL = cancel)
                        MSG/CONFIRM: text that must be part of the message ("" = anything) */
    int yes;         /* CONFIRM answer */
    void (*fn)(void *); /* DO: run this */
    void *fn_arg;
} step;

#define MENU(s) {S_MENU, s, 0, NULL, NULL}
#define INPUT(s) {S_INPUT, s, 0, NULL, NULL}
#define CANCEL_INPUT() {S_INPUT, NULL, 0, NULL, NULL}
#define MSG(s) {S_MSG, s, 0, NULL, NULL}
#define CONFIRM(s, y) {S_CONFIRM, s, y, NULL, NULL}
#define DO(f, a) {S_DO, NULL, 0, f, a}

typedef struct {
    const step *steps;
    int n, pos;
    int errors;
    int progress_calls;
    int cancel_at; /* progress call number that answers "cancel", 0 = never */
    char last_msg[700];
    char last_header[1300];
    char last_title[80];
    char lines[40][160]; /* items of the last menu */
    int nlines;
    char name[48];
} script;

void script_init(script *s, const char *name, const step *steps, int n);
cs_ui_ops script_ui(script *s);
bool script_done(const script *s); /* every step used and no errors */

/* test groups */
void test_values(void);
void test_scan(void);
void test_cheats(void);
void test_app(void);

#endif
