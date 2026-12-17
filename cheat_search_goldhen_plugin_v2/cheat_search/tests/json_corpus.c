/*
 * json_corpus - run the .json merge over many real cheat files.
 *
 *   json_corpus <outdir> <file>...            merge two cheats into every file
 *   json_corpus --fuzz <seed> <n> <file>...   damaged copies must never crash the merge
 *
 * For every input file i the first mode writes
 *   <outdir>/i.src   the file as it was
 *   <outdir>/i.json  the merged text (only if the merge worked)
 *   <outdir>/i.rc    the return code of the merge, "added", and "idempotent" (merge again adds nothing)
 * verify_json.py then checks the results with a real JSON parser.
 */
#define _POSIX_C_SOURCE 200809L
#include "cs_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 16, len = 0;
    char *p = (char *)malloc(cap + 1);
    for (;;) {
        if (len == cap) {
            cap *= 2;
            p = (char *)realloc(p, cap + 1);
        }
        size_t r = fread(p + len, 1, cap - len, f);
        if (!r) break;
        len += r;
    }
    fclose(f);
    p[len] = 0;
    *n = len;
    return p;
}

static void spit(const char *path, const char *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
    if (n) fwrite(data, 1, n, f);
    fclose(f);
}

static void make_mods(cs_json_mods *mods)
{
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x2000000);
    int a = cs_db_add(&db, "Corpus test A");
    cs_db_add_entry(&db, a, 0x400000 + 0x1EE0898, 4, 999999, 100);
    int b = cs_db_add(&db, "Corpus test \"B\"");
    cs_db_add_entry(&db, b, 0x400010, 1, 0xFF, 0);
    cs_db_add_entry(&db, b, 0x400020, 2, 0x1234, 0);
    if (cs_json_build_mods(&db, mods, NULL, NULL) != CS_OK || mods->n != 2) {
        fprintf(stderr, "cannot build the test cheats\n");
        exit(2);
    }
}

static int run_merge(const char *outdir, int argc, char **argv)
{
    cs_json_mods mods;
    make_mods(&mods);
    int ok = 0, refused = 0, bad = 0;
    for (int i = 0; i < argc; i++) {
        size_t n;
        char *src = slurp(argv[i], &n);
        if (!src) {
            fprintf(stderr, "cannot read %s\n", argv[i]);
            bad++;
            continue;
        }
        char p[400];
        snprintf(p, sizeof(p), "%s/%d.src", outdir, i);
        spit(p, src, n);

        char *out = NULL;
        size_t on = 0;
        int added = -1;
        int rc = cs_json_merge(src, n, &mods, &out, &on, &added);
        int idem = -1;
        if (rc == CS_OK && out) {
            snprintf(p, sizeof(p), "%s/%d.json", outdir, i);
            spit(p, out, on);
            char *again = NULL;
            size_t an = 0;
            int ad2 = -1;
            int rc2 = cs_json_merge(out, on, &mods, &again, &an, &ad2);
            idem = (rc2 == CS_OK && ad2 == 0 && again == NULL) ? 1 : 0;
            free(again);
            ok++;
        } else if (rc == CS_OK) {
            bad++; /* nothing was added to a corpus file: cannot be */
            fprintf(stderr, "unexpected: nothing added to %s\n", argv[i]);
        } else {
            refused++;
        }
        snprintf(p, sizeof(p), "%s/%d.rc", outdir, i);
        char line[80];
        int ln = snprintf(line, sizeof(line), "%d %d %d\n", rc, added, idem);
        spit(p, line, (size_t)ln);
        free(out);
        free(src);
    }
    cs_json_mods_free(&mods);
    printf("merged %d file(s), refused %d, problems %d\n", ok, refused, bad);
    return bad ? 1 : 0;
}

/* ------------------------------------------------------------------ */
static uint64_t rs;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)(rs >> 16);
}

static int run_fuzz(uint64_t seed, int iterations, int argc, char **argv)
{
    cs_json_mods mods;
    make_mods(&mods);
    rs = seed * 0x9E3779B97F4A7C15ull + 88172645463325252ull;
    char **texts = (char **)calloc((size_t)argc, sizeof(char *));
    size_t *lens = (size_t *)calloc((size_t)argc, sizeof(size_t));
    for (int i = 0; i < argc; i++) texts[i] = slurp(argv[i], &lens[i]);

    static const char junk[] = "{}[]\",:\\ \n\tmods0123456789";
    long merged = 0, refused = 0;
    for (int it = 0; it < iterations; it++) {
        char *buf;
        size_t len;
        if (it % 5 == 4) { /* pure noise made of the characters that matter */
            len = rnd() % 200;
            buf = (char *)malloc(len + 80);
            for (size_t k = 0; k < len; k++) buf[k] = junk[rnd() % (sizeof(junk) - 1)];
        } else {
            int f = (int)(rnd() % (uint32_t)argc);
            if (!texts[f]) continue;
            len = lens[f];
            buf = (char *)malloc(len + 80);
            memcpy(buf, texts[f], len);
            int edits = 1 + (int)(rnd() % 4);
            for (int e = 0; e < edits && len; e++) {
                size_t pos = rnd() % len;
                switch (rnd() % 6) {
                case 0: buf[pos] = (char)rnd(); break;
                case 1: len = pos; break;                                                       /* cut off */
                case 2: if (pos + 1 < len) { memmove(buf + pos, buf + pos + 1, len - pos - 1); len--; } break;
                case 3: memmove(buf + pos + 1, buf + pos, len - pos); buf[pos] = junk[rnd() % (sizeof(junk) - 1)]; len++; break;
                case 4: buf[pos] = '"'; break;
                default: buf[pos] = (rnd() & 1) ? ']' : '['; break;
                }
            }
        }
        char *out = NULL;
        size_t on = 0;
        int added = 0;
        int rc = cs_json_merge(buf, len, &mods, &out, &on, &added);
        if (rc == CS_OK) {
            merged++;
            if (out && out[on] != 0) {
                fprintf(stderr, "result is not terminated\n");
                return 1;
            }
        } else {
            refused++;
            if (out) {
                fprintf(stderr, "an error left a result behind\n");
                return 1;
            }
        }
        free(out);
        free(buf);
    }
    for (int i = 0; i < argc; i++) free(texts[i]);
    free(texts);
    free(lens);
    cs_json_mods_free(&mods);
    printf("fuzz: %d texts, %ld merged, %ld refused, no crash\n", iterations, merged, refused);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 5 && strcmp(argv[1], "--fuzz") == 0)
        return run_fuzz((uint64_t)strtoull(argv[2], NULL, 10), atoi(argv[3]), argc - 4, argv + 4);
    if (argc >= 3) return run_merge(argv[1], argc - 2, argv + 2);
    fprintf(stderr, "usage: json_corpus <outdir> <file>...\n       json_corpus --fuzz <seed> <n> <file>...\n");
    return 2;
}
