/*
 * cs_cheats.c - freeze list, cheat list, cheat file, GoldHEN .json export
 */
#include "cs_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* freeze list                                                         */
/* ------------------------------------------------------------------ */
void cs_freezer_init(cs_freezer *f)
{
    if (f) memset(f, 0, sizeof(*f));
}

int cs_freezer_count(const cs_freezer *f)
{
    int n = 0;
    if (!f) return 0;
    for (int i = 0; i < CS_MAX_FREEZE; i++)
        if (f->item[i].used) n++;
    return n;
}

int cs_freeze_add(cs_freezer *f, uint64_t addr, int w, uint32_t value)
{
    if (!f || !cs_width_ok(w)) return CS_ERR_ARG;
    int spare = -1;
    for (int i = 0; i < CS_MAX_FREEZE; i++) {
        if (f->item[i].used) {
            if (f->item[i].addr == addr) {
                f->item[i].width = (uint8_t)w;
                f->item[i].value = value & cs_mask(w);
                return CS_OK;
            }
        } else if (spare < 0) {
            spare = i;
        }
    }
    if (spare < 0) return CS_ERR_FULL;
    f->item[spare].addr = addr;
    f->item[spare].width = (uint8_t)w;
    f->item[spare].value = value & cs_mask(w);
    f->item[spare].used = true;
    return CS_OK;
}

int cs_freeze_remove(cs_freezer *f, uint64_t addr)
{
    if (!f) return CS_ERR_ARG;
    for (int i = 0; i < CS_MAX_FREEZE; i++) {
        if (f->item[i].used && f->item[i].addr == addr) {
            f->item[i].used = false;
            return CS_OK;
        }
    }
    return CS_ERR_NOTFOUND;
}

void cs_freeze_clear(cs_freezer *f)
{
    if (f) memset(f, 0, sizeof(*f));
}

const cs_freeze *cs_freeze_get(const cs_freezer *f, int index)
{
    if (!f || index < 0) return NULL;
    int k = 0;
    for (int i = 0; i < CS_MAX_FREEZE; i++) {
        if (!f->item[i].used) continue;
        if (k == index) return &f->item[i];
        k++;
    }
    return NULL;
}

void cs_freeze_tick(const cs_freezer *f, const cs_mem_ops *m)
{
    if (!f || !m) return;
    for (int i = 0; i < CS_MAX_FREEZE; i++) {
        const cs_freeze *it = &f->item[i];
        if (!it->used) continue;
        uint32_t cur;
        if (cs_peek(m, it->addr, it->width, &cur) == CS_OK && cur != it->value) (void)cs_poke(m, it->addr, it->width, it->value);
    }
}

/* ------------------------------------------------------------------ */
/* cheat list                                                          */
/* ------------------------------------------------------------------ */
static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

void cs_db_init(cs_db *db, const char *titleid, const char *version, uint64_t module_base, uint64_t module_size)
{
    memset(db, 0, sizeof(*db));
    copy_str(db->titleid, sizeof(db->titleid), titleid);
    copy_str(db->version, sizeof(db->version), version);
    db->module_base = module_base;
    db->module_size = module_size;
}

void cs_sanitize_name(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t o = 0;
    bool lead = true;
    for (const char *p = src ? src : ""; *p && o + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F) continue; /* drop control characters, line breaks */
        if (c >= 0x80) c = '?';
        if (lead && c == ' ') continue;
        lead = false;
        dst[o++] = (char)c;
    }
    while (o && dst[o - 1] == ' ') o--;
    dst[o] = 0;
    if (o == 0) copy_str(dst, cap, "Cheat");
}

uint64_t cs_entry_addr(const cs_db *db, const cs_entry *e)
{
    return e->mod_off >= 0 ? db->module_base + (uint64_t)e->mod_off : e->addr;
}

static bool idx_ok(const cs_db *db, int idx) { return db && idx >= 0 && idx < db->n; }

int cs_db_add(cs_db *db, const char *name)
{
    if (!db) return CS_ERR_ARG;
    if (db->n >= CS_MAX_CHEATS) return CS_ERR_FULL;
    cs_cheat *c = &db->cheat[db->n];
    memset(c, 0, sizeof(*c));
    cs_sanitize_name(c->name, sizeof(c->name), name);
    db->dirty = true;
    return db->n++;
}

int cs_db_rename(cs_db *db, int idx, const char *name)
{
    if (!idx_ok(db, idx)) return CS_ERR_ARG;
    cs_sanitize_name(db->cheat[idx].name, sizeof(db->cheat[idx].name), name);
    db->dirty = true;
    return CS_OK;
}

int cs_db_delete(cs_db *db, int idx)
{
    if (!idx_ok(db, idx)) return CS_ERR_ARG;
    memmove(&db->cheat[idx], &db->cheat[idx + 1], (size_t)(db->n - idx - 1) * sizeof(cs_cheat));
    memset(&db->cheat[db->n - 1], 0, sizeof(cs_cheat));
    db->n--;
    db->dirty = true;
    return CS_OK;
}

static int64_t module_offset(const cs_db *db, uint64_t addr, int w)
{
    if (db->module_size == 0) return -1;
    if (addr < db->module_base) return -1;
    uint64_t off = addr - db->module_base;
    if (off + (uint64_t)w > db->module_size) return -1;
    return (int64_t)off;
}

int cs_db_add_entry(cs_db *db, int idx, uint64_t addr, int w, uint32_t on, uint32_t off)
{
    if (!idx_ok(db, idx) || !cs_width_ok(w)) return CS_ERR_ARG;
    cs_cheat *c = &db->cheat[idx];
    for (int i = 0; i < c->n; i++) {
        if (cs_entry_addr(db, &c->e[i]) == addr) { /* same place again: change the value */
            c->e[i].on = on & cs_mask(w);
            c->e[i].width = (uint8_t)w;
            db->dirty = true;
            return i;
        }
    }
    if (c->n >= CS_MAX_ENTRIES) return CS_ERR_FULL;
    cs_entry *e = &c->e[c->n];
    e->addr = addr;
    e->mod_off = module_offset(db, addr, w);
    e->on = on & cs_mask(w);
    e->off = off & cs_mask(w);
    e->width = (uint8_t)w;
    db->dirty = true;
    return c->n++;
}

int cs_db_remove_entry(cs_db *db, int idx, int entry)
{
    if (!idx_ok(db, idx)) return CS_ERR_ARG;
    cs_cheat *c = &db->cheat[idx];
    if (entry < 0 || entry >= c->n) return CS_ERR_ARG;
    memmove(&c->e[entry], &c->e[entry + 1], (size_t)(c->n - entry - 1) * sizeof(cs_entry));
    c->n--;
    memset(&c->e[c->n], 0, sizeof(cs_entry));
    db->dirty = true;
    return CS_OK;
}

int cs_db_set_on_value(cs_db *db, int idx, int entry, uint32_t on)
{
    if (!idx_ok(db, idx)) return CS_ERR_ARG;
    cs_cheat *c = &db->cheat[idx];
    if (entry < 0 || entry >= c->n) return CS_ERR_ARG;
    c->e[entry].on = on & cs_mask(c->e[entry].width);
    db->dirty = true;
    return CS_OK;
}

int cs_db_set_enabled(cs_db *db, const cs_mem_ops *m, int idx, bool enabled)
{
    if (!idx_ok(db, idx) || !m) return CS_ERR_ARG;
    cs_cheat *c = &db->cheat[idx];
    int rc = CS_OK;
    for (int i = 0; i < c->n; i++) {
        const cs_entry *e = &c->e[i];
        int r = cs_poke(m, cs_entry_addr(db, e), e->width, enabled ? e->on : e->off);
        if (r != CS_OK && rc == CS_OK) rc = r;
    }
    c->enabled = enabled;
    if (enabled) db->armed = true; /* the user is using the menu: the game is up */
    db->dirty = true;
    return rc;
}

void cs_db_tick(cs_db *db, const cs_mem_ops *m)
{
    if (!db || !m || !db->armed) return;
    for (int ci = 0; ci < db->n; ci++) {
        const cs_cheat *c = &db->cheat[ci];
        if (!c->enabled) continue;
        for (int i = 0; i < c->n; i++) {
            const cs_entry *e = &c->e[i];
            uint64_t a = cs_entry_addr(db, e);
            uint32_t cur;
            if (cs_peek(m, a, e->width, &cur) == CS_OK && cur != e->on) (void)cs_poke(m, a, e->width, e->on);
        }
    }
}

/* ------------------------------------------------------------------ */
/* cheat file (own text format)                                        */
/*                                                                     */
/*   CHEATSEARCH 1                                                     */
/*   GAME CUSA12345 01.00                                              */
/*   CHEAT 1 Infinite health                                           */
/*   E 4 M 00F4A2C0 000003E7 00000064     (M = offset in main module)  */
/*   E 2 A 0000000123456780 0063 0032     (A = absolute address)       */
/* ------------------------------------------------------------------ */
static int copy_file_atomic_write(const char *path, const void *data, size_t n)
{
    char tmp[300];
    if (strlen(path) + 5 >= sizeof(tmp)) return CS_ERR_ARG;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return CS_ERR_IO;
    size_t w = n ? fwrite(data, 1, n, f) : 0;
    int cl = fclose(f);
    if (w != n || cl != 0) {
        cs_file_remove(tmp);
        return CS_ERR_IO;
    }
    if (cs_file_rename(tmp, path) != 0) {
        cs_file_remove(path);
        if (cs_file_rename(tmp, path) != 0) {
            cs_file_remove(tmp);
            return CS_ERR_IO;
        }
    }
    return CS_OK;
}

int cs_db_save(const cs_db *db, const char *path)
{
    if (!db || !path) return CS_ERR_ARG;
    char tmp[300];
    if (strlen(path) + 5 >= sizeof(tmp)) return CS_ERR_ARG;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return CS_ERR_IO;
    fprintf(f, "CHEATSEARCH 1\nGAME %s %s\n", db->titleid, db->version);
    for (int ci = 0; ci < db->n; ci++) {
        const cs_cheat *c = &db->cheat[ci];
        fprintf(f, "CHEAT %d %s\n", c->enabled ? 1 : 0, c->name);
        for (int i = 0; i < c->n; i++) {
            const cs_entry *e = &c->e[i];
            if (e->mod_off >= 0)
                fprintf(f, "E %d M %llX %X %X\n", e->width, (unsigned long long)e->mod_off, (unsigned)e->on, (unsigned)e->off);
            else
                fprintf(f, "E %d A %llX %X %X\n", e->width, (unsigned long long)e->addr, (unsigned)e->on, (unsigned)e->off);
        }
    }
    bool bad = ferror(f) != 0;
    if (fclose(f) != 0) bad = true;
    if (bad) {
        cs_file_remove(tmp);
        return CS_ERR_IO;
    }
    if (cs_file_rename(tmp, path) != 0) {
        cs_file_remove(path);
        if (cs_file_rename(tmp, path) != 0) {
            cs_file_remove(tmp);
            return CS_ERR_IO;
        }
    }
    return CS_OK;
}

static bool parse_hex64(const char *s, const char **end, uint64_t *out)
{
    while (*s == ' ') s++;
    const char *p = s;
    uint64_t v = 0;
    int digits = 0;
    for (;; p++) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else break;
        if (++digits > 16) return false;
        v = (v << 4) | (uint64_t)d;
    }
    if (digits == 0) return false;
    *end = p;
    *out = v;
    return true;
}

int cs_db_load(cs_db *db, const char *path)
{
    if (!db || !path) return CS_ERR_ARG;
    FILE *f = fopen(path, "rb");
    if (!f) return CS_ERR_IO;

    char line[256];
    bool header = false;
    int cur = -1;
    db->n = 0;
    memset(db->cheat, 0, sizeof(db->cheat));
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        if (n == sizeof(line) - 1 && line[n - 1] != '\n') { /* over-long line: skip it */
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {
            }
            continue;
        }
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!header) {
            if (strcmp(line, "CHEATSEARCH 1") != 0) {
                fclose(f);
                return CS_ERR_PARSE;
            }
            header = true;
            continue;
        }
        if (strncmp(line, "CHEAT ", 6) == 0) {
            if (db->n >= CS_MAX_CHEATS) {
                cur = -1;
                continue;
            }
            const char *p = line + 6;
            bool en = (*p == '1');
            while (*p && *p != ' ') p++;
            if (*p == ' ') p++;
            cur = cs_db_add(db, p);
            if (cur >= 0) db->cheat[cur].enabled = en;
        } else if (strncmp(line, "E ", 2) == 0 && cur >= 0) {
            cs_cheat *c = &db->cheat[cur];
            if (c->n >= CS_MAX_ENTRIES) continue;
            char *p = line + 2;
            int w = 0;
            while (*p == ' ') p++;
            if (*p >= '1' && *p <= '4') w = *p - '0';
            if (!cs_width_ok(w)) continue;
            p++;
            while (*p == ' ') p++;
            char kind = *p;
            if (kind != 'M' && kind != 'A') continue;
            p++;
            uint64_t a, on, off;
            const char *e1;
            if (!parse_hex64(p, &e1, &a)) continue;
            if (!parse_hex64(e1, &e1, &on)) continue;
            if (!parse_hex64(e1, &e1, &off)) continue;
            cs_entry *e = &c->e[c->n];
            e->width = (uint8_t)w;
            e->on = (uint32_t)on & cs_mask(w);
            e->off = (uint32_t)off & cs_mask(w);
            if (kind == 'M') {
                if (a > (uint64_t)INT64_MAX) continue;
                e->mod_off = (int64_t)a;
                e->addr = db->module_base + a;
            } else {
                e->mod_off = -1;
                e->addr = a;
            }
            c->n++;
        }
    }
    fclose(f);
    if (!header) return CS_ERR_PARSE;

    /* Safety: a cheat that points at game memory by absolute address may be stale
     * after a restart, so only cheats made of module offsets start out ON. */
    for (int ci = 0; ci < db->n; ci++) {
        cs_cheat *c = &db->cheat[ci];
        for (int i = 0; i < c->n; i++)
            if (c->e[i].mod_off < 0) c->enabled = false;
        if (c->n == 0) c->enabled = false;
    }
    db->dirty = false;
    db->armed = false;
    return CS_OK;
}

/* ------------------------------------------------------------------ */
/* GoldHEN cheat menu .json                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    char *p;
    size_t n, cap;
    bool oom;
} sb_t;

static void sb_init(sb_t *b)
{
    b->p = NULL;
    b->n = b->cap = 0;
    b->oom = false;
}

static void sb_reserve(sb_t *b, size_t extra)
{
    if (b->oom) return;
    if (b->n + extra + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->n + extra + 1) nc *= 2;
    char *np = (char *)realloc(b->p, nc);
    if (!np) {
        b->oom = true;
        return;
    }
    b->p = np;
    b->cap = nc;
}

static void sb_putn(sb_t *b, const char *s, size_t n)
{
    sb_reserve(b, n);
    if (b->oom) return;
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void sb_puts(sb_t *b, const char *s) { sb_putn(b, s, strlen(s)); }

#if defined(__GNUC__) || defined(__clang__)
#define CS_PRINTF_LIKE(fmt_arg, first_arg) __attribute__((format(printf, fmt_arg, first_arg)))
#else
#define CS_PRINTF_LIKE(fmt_arg, first_arg)
#endif

static void sb_printf(sb_t *b, const char *fmt, ...) CS_PRINTF_LIKE(2, 3);
static void sb_printf(sb_t *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        b->oom = true; /* never happens with the fixed formats used below */
        return;
    }
    sb_putn(b, tmp, (size_t)n);
}

static void sb_json_string(sb_t *b, const char *s)
{
    static const char hexd[] = "0123456789abcdef";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') sb_puts(b, "\\\"");
        else if (c == '\\') sb_puts(b, "\\\\");
        else if (c < 0x20 || c == 0x7F) {
            char u[7] = {'\\', 'u', '0', '0', hexd[c >> 4], hexd[c & 15], 0};
            sb_puts(b, u);
        } else sb_putn(b, (const char *)&c, 1);
    }
}

static char *sb_take(sb_t *b)
{
    if (b->oom) {
        free(b->p);
        b->p = NULL;
        return NULL;
    }
    if (!b->p) {
        b->p = (char *)malloc(1);
        if (b->p) b->p[0] = 0;
    }
    char *r = b->p;
    b->p = NULL;
    return r;
}

void cs_json_mods_free(cs_json_mods *m)
{
    if (!m) return;
    for (int i = 0; i < m->n; i++) free(m->text[i]);
    free(m->text);
    m->text = NULL;
    m->n = 0;
}

int cs_json_build_mods(const cs_db *db, cs_json_mods *out, int *exported, int *skipped)
{
    if (!db || !out) return CS_ERR_ARG;
    out->text = NULL;
    out->n = 0;
    int ex = 0, sk = 0;
    char **arr = (char **)calloc((size_t)(db->n ? db->n : 1), sizeof(char *));
    if (!arr) return CS_ERR_NOMEM;

    for (int ci = 0; ci < db->n; ci++) {
        const cs_cheat *c = &db->cheat[ci];
        int rel = 0;
        for (int i = 0; i < c->n; i++)
            if (c->e[i].mod_off >= 0) rel++;
        if (rel == 0) {
            sk++;
            continue;
        }
        sb_t b;
        sb_init(&b);
        sb_puts(&b, "    {\n      \"name\": \"");
        sb_json_string(&b, c->name);
        sb_puts(&b, "\",\n      \"type\": \"checkbox\",\n      \"memory\": [\n");
        bool first = true;
        for (int i = 0; i < c->n; i++) {
            const cs_entry *e = &c->e[i];
            if (e->mod_off < 0) continue;
            char on[16], off[16];
            cs_format_le_bytes(on, sizeof(on), e->on, e->width);
            cs_format_le_bytes(off, sizeof(off), e->off, e->width);
            if (!first) sb_puts(&b, ",\n");
            first = false;
            sb_printf(&b, "        {\n          \"offset\": \"%llX\",\n          \"on\": \"%s\",\n          \"off\": \"%s\"\n        }",
                      (unsigned long long)e->mod_off, on, off);
        }
        sb_puts(&b, "\n      ]\n    }");
        char *t = sb_take(&b);
        if (!t) {
            for (int k = 0; k < out->n; k++) free(arr[k]);
            free(arr);
            return CS_ERR_NOMEM;
        }
        arr[out->n++] = t;
        ex++;
    }
    out->text = arr;
    if (exported) *exported = ex;
    if (skipped) *skipped = sk;
    return CS_OK;
}

static const char *find_sub(const char *h, size_t hn, const char *nd, size_t nn)
{
    if (nn == 0 || nn > hn) return NULL;
    for (size_t i = 0; i + nn <= hn; i++)
        if (h[i] == nd[0] && memcmp(h + i, nd, nn) == 0) return h + i;
    return NULL;
}

static bool js_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/*
 * Walk through the whole text once. It must be one object whose brackets and
 * strings are balanced (the text is not checked any further than that). On
 * success *open is the index of the '[' of the top level "mods" array and
 * *close the index of its ']'.
 */
#define JSON_MAX_DEPTH 64

static int find_mods_array(const char *t, size_t n, size_t *open, size_t *close)
{
    size_t k = 0;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) k = 3;
    while (k < n && js_space(t[k])) k++;
    if (k >= n || t[k] != '{') return CS_ERR_PARSE;

    char stack[JSON_MAX_DEPTH];
    int depth = 0;
    bool found = false, want_close = false;
    size_t mods_open = 0, mods_close = 0;

    while (k < n) {
        char c = t[k];
        if (c == '"') {
            size_t s = k + 1, e = s;
            while (e < n && t[e] != '"') {
                if (t[e] == '\\') e++;
                e++;
            }
            if (e >= n) return CS_ERR_PARSE; /* string is not closed */
            if (depth == 1 && !found && !want_close && e - s == 4 && memcmp(t + s, "mods", 4) == 0) {
                size_t j = e + 1;
                while (j < n && js_space(t[j])) j++;
                if (j < n && t[j] == ':') { /* it is a key */
                    j++;
                    while (j < n && js_space(t[j])) j++;
                    if (j >= n || t[j] != '[') return CS_ERR_PARSE;
                    mods_open = j;
                    want_close = true;
                    k = j; /* the '[' is handled by the next round */
                    continue;
                }
            }
            k = e + 1;
            continue;
        }
        if (c == '{' || c == '[') {
            if (depth >= JSON_MAX_DEPTH) return CS_ERR_PARSE;
            stack[depth++] = c;
            k++;
            continue;
        }
        if (c == '}' || c == ']') {
            if (depth == 0 || (c == '}') != (stack[depth - 1] == '{')) return CS_ERR_PARSE;
            depth--;
            if (want_close && depth == 1 && c == ']') {
                mods_close = k;
                found = true;
                want_close = false;
            }
            k++;
            if (depth == 0) { /* the object is complete: only blanks may follow */
                while (k < n && js_space(t[k])) k++;
                if (k != n || !found) return CS_ERR_PARSE;
                *open = mods_open;
                *close = mods_close;
                return CS_OK;
            }
            continue;
        }
        k++;
    }
    return CS_ERR_PARSE; /* ended before the object was closed */
}

int cs_json_merge(const char *text, size_t len, const cs_json_mods *mods, char **out, size_t *out_len, int *added)
{
    if (!text || !mods || !out || !out_len) return CS_ERR_ARG;
    *out = NULL;
    *out_len = 0;
    if (added) *added = 0;

    size_t open, close;
    int rc = find_mods_array(text, len, &open, &close);
    if (rc != CS_OK) return rc;

    /* which of our mods are not in the file yet? */
    sb_t body;
    sb_init(&body);
    int fresh = 0;
    for (int i = 0; i < mods->n; i++) {
        size_t ml = strlen(mods->text[i]);
        if (find_sub(text, len, mods->text[i], ml)) continue;
        if (fresh) sb_puts(&body, ",\n");
        sb_putn(&body, mods->text[i], ml);
        fresh++;
    }
    if (body.oom) {
        free(body.p);
        return CS_ERR_NOMEM;
    }
    if (fresh == 0) {
        free(body.p);
        return CS_OK; /* nothing to do */
    }

    /* is the array empty? */
    size_t last = open; /* index of last non-space character after '[' */
    bool empty = true;
    for (size_t i = open + 1; i < close; i++) {
        if (!js_space(text[i])) {
            empty = false;
            last = i;
        }
    }

    sb_t o;
    sb_init(&o);
    if (!empty) {
        sb_putn(&o, text, last + 1);
        sb_puts(&o, ",\n");
        sb_putn(&o, body.p, body.n);
        sb_putn(&o, text + last + 1, len - (last + 1));
    } else {
        sb_putn(&o, text, open + 1);
        sb_puts(&o, "\n");
        sb_putn(&o, body.p, body.n);
        sb_puts(&o, "\n  ");
        sb_putn(&o, text + close, len - close);
    }
    free(body.p);
    size_t olen = o.n;
    char *res = sb_take(&o);
    if (!res) return CS_ERR_NOMEM;
    *out = res;
    *out_len = olen;
    if (added) *added = fresh;
    return CS_OK;
}

int cs_json_new_file(const cs_db *db, const char *game_name, const char *process, const cs_json_mods *mods,
                     char **out, size_t *out_len)
{
    if (!db || !mods || !out || !out_len) return CS_ERR_ARG;
    sb_t b;
    sb_init(&b);
    sb_puts(&b, "{\n  \"name\": \"");
    sb_json_string(&b, game_name && *game_name ? game_name : db->titleid);
    sb_puts(&b, "\",\n  \"id\": \"");
    sb_json_string(&b, db->titleid);
    sb_puts(&b, "\",\n  \"version\": \"");
    sb_json_string(&b, db->version);
    sb_puts(&b, "\",\n  \"process\": \"");
    sb_json_string(&b, process && *process ? process : "eboot.bin");
    sb_puts(&b, "\",\n  \"mods\": [\n");
    for (int i = 0; i < mods->n; i++) {
        if (i) sb_puts(&b, ",\n");
        sb_puts(&b, mods->text[i]);
    }
    sb_puts(&b, "\n  ],\n  \"credits\": [\n    \"Cheat Search plugin\"\n  ]\n}\n");
    size_t n = b.n;
    char *res = sb_take(&b);
    if (!res) return CS_ERR_NOMEM;
    *out = res;
    *out_len = n;
    return CS_OK;
}

#define JSON_MAX_FILE (8u << 20)

static int read_whole_file(const char *path, char **buf, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return CS_ERR_NOTFOUND;
    size_t cap = 4096, len = 0;
    char *p = (char *)malloc(cap);
    if (!p) {
        fclose(f);
        return CS_ERR_NOMEM;
    }
    for (;;) {
        if (len == cap) {
            if (cap >= JSON_MAX_FILE) {
                free(p);
                fclose(f);
                return CS_ERR_RANGE;
            }
            char *np = (char *)realloc(p, cap * 2);
            if (!np) {
                free(p);
                fclose(f);
                return CS_ERR_NOMEM;
            }
            p = np;
            cap *= 2;
        }
        size_t r = fread(p + len, 1, cap - len, f);
        if (r == 0) break;
        len += r;
    }
    bool bad = ferror(f) != 0;
    fclose(f);
    if (bad) {
        free(p);
        return CS_ERR_IO;
    }
    *buf = p;
    *n = len;
    return CS_OK;
}

int cs_export_json(const cs_db *db, const char *game_name, const char *process, const char *path,
                   int *exported, int *skipped, int *added)
{
    if (!db || !path) return CS_ERR_ARG;
    cs_json_mods mods;
    int ex = 0, sk = 0, ad = 0;
    int rc = cs_json_build_mods(db, &mods, &ex, &sk);
    if (rc != CS_OK) return rc;
    if (exported) *exported = ex;
    if (skipped) *skipped = sk;
    if (added) *added = 0;
    if (mods.n == 0) {
        cs_json_mods_free(&mods);
        return CS_ERR_NOTFOUND; /* nothing that can be exported */
    }

    char *old = NULL;
    size_t old_n = 0;
    rc = read_whole_file(path, &old, &old_n);
    char *res = NULL;
    size_t res_n = 0;

    if (rc == CS_ERR_NOTFOUND) {
        rc = cs_json_new_file(db, game_name, process, &mods, &res, &res_n);
        ad = mods.n;
    } else if (rc == CS_OK) {
        rc = cs_json_merge(old, old_n, &mods, &res, &res_n, &ad);
        if (rc == CS_OK && res) {
            /* keep the very first version of the file as a backup */
            char bak[300];
            if (strlen(path) + 5 < sizeof(bak)) {
                snprintf(bak, sizeof(bak), "%s.bak", path);
                FILE *probe = fopen(bak, "rb");
                if (probe) fclose(probe);
                else rc = copy_file_atomic_write(bak, old, old_n);
            }
        }
    }
    free(old);
    cs_json_mods_free(&mods);
    if (rc != CS_OK) {
        free(res);
        return rc;
    }
    if (res) rc = copy_file_atomic_write(path, res, res_n);
    free(res);
    if (added) *added = ad;
    return rc;
}
