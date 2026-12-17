/*
 * cs_util.c - values, hex helpers, settings file, controller combo
 */
#include "cs_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* allocator for big buffers                                           */
/* ------------------------------------------------------------------ */
static cs_allocator g_alloc; /* all NULL = malloc and free */

void cs_set_allocator(const cs_allocator *a)
{
    if (a && a->alloc && a->release)
        g_alloc = *a;
    else
        memset(&g_alloc, 0, sizeof(g_alloc));
}

void *cs_big_alloc(size_t n)
{
    if (n == 0) n = 1;
    void *p = g_alloc.alloc ? g_alloc.alloc(n) : malloc(n);
    if (p) memset(p, 0, n);
    return p;
}

void cs_big_free(void *p, size_t n)
{
    if (!p) return;
    if (n == 0) n = 1;
    if (g_alloc.release)
        g_alloc.release(p, n);
    else
        free(p);
}

/* ------------------------------------------------------------------ */
/* small helpers (no locale dependent <ctype.h>)                       */
/* ------------------------------------------------------------------ */
static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static bool ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (lower(*a) != lower(*b)) return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

/* Trim in place; returns pointer into s. */
static char *trim(char *s)
{
    while (is_space(*s)) s++;
    size_t n = strlen(s);
    while (n && is_space(s[n - 1])) s[--n] = 0;
    return s;
}

const char *cs_strerror(int err)
{
    switch (err) {
    case CS_OK: return "OK";
    case CS_ERR_ARG: return "Bad argument";
    case CS_ERR_NOMEM: return "Out of memory";
    case CS_ERR_TOO_MANY: return "Too many matches to keep";
    case CS_ERR_TOO_BIG: return "Too much memory to search";
    case CS_ERR_STATE: return "Not possible right now";
    case CS_ERR_MEM: return "Game memory could not be accessed";
    case CS_ERR_RANGE: return "Number does not fit";
    case CS_ERR_IO: return "File error";
    case CS_ERR_PARSE: return "Could not understand the text";
    case CS_ERR_FULL: return "List is full";
    case CS_ERR_CANCEL: return "Cancelled";
    case CS_ERR_NOTFOUND: return "Not found";
    default: return "Unknown error";
    }
}

/* ------------------------------------------------------------------ */
/* parsing and printing                                                */
/* ------------------------------------------------------------------ */
int cs_parse_value(const char *s, bool hex, int w, uint32_t *out)
{
    if (!s || !out || !cs_width_ok(w)) return CS_ERR_ARG;
    while (is_space(*s)) s++;
    size_t len = strlen(s);
    while (len && is_space(s[len - 1])) len--;
    if (len == 0) return CS_ERR_PARSE;

    const char *p = s, *e = s + len;
    bool neg = false, force_hex = false;
    if (e - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        force_hex = true;
    } else if (!hex && (*p == '-' || *p == '+')) {
        neg = (*p == '-');
        p++;
    }
    if (p == e) return CS_ERR_PARSE;

    uint64_t v = 0;
    if (hex || force_hex) {
        for (; p < e; p++) {
            int d = hexval(*p);
            if (d < 0) return CS_ERR_PARSE;
            if (v >> 60) return CS_ERR_RANGE;
            v = (v << 4) | (uint64_t)d;
        }
        if (v > cs_mask(w)) return CS_ERR_RANGE;
        *out = (uint32_t)v;
        return CS_OK;
    }

    for (; p < e; p++) {
        if (*p < '0' || *p > '9') return CS_ERR_PARSE;
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10) return CS_ERR_RANGE;
        v = v * 10 + d;
    }
    if (neg) {
        uint64_t lim = (uint64_t)1 << (8 * w - 1);
        if (v > lim) return CS_ERR_RANGE;
        *out = (uint32_t)(0 - (uint32_t)v) & cs_mask(w);
    } else {
        if (v > cs_mask(w)) return CS_ERR_RANGE;
        *out = (uint32_t)v;
    }
    return CS_OK;
}

int cs_parse_addr(const char *s, uint64_t *out)
{
    if (!s || !out) return CS_ERR_ARG;
    while (is_space(*s)) s++;
    size_t len = strlen(s);
    while (len && is_space(s[len - 1])) len--;
    const char *p = s, *e = s + len;
    if (e - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    if (p == e) return CS_ERR_PARSE;
    if (e - p > 16) return CS_ERR_RANGE;
    uint64_t v = 0;
    for (; p < e; p++) {
        int d = hexval(*p);
        if (d < 0) return CS_ERR_PARSE;
        v = (v << 4) | (uint64_t)d;
    }
    *out = v;
    return CS_OK;
}

int cs_parse_bytes(const char *s, uint8_t *out, size_t cap, size_t *n)
{
    if (!s || !out || !n) return CS_ERR_ARG;
    while (is_space(*s)) s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    size_t digits = 0, count = 0;
    int hi = 0;
    for (; *s; s++) {
        if (is_space(*s) || *s == ',') continue;
        int d = hexval(*s);
        if (d < 0) return CS_ERR_PARSE;
        if (digits % 2 == 0) {
            hi = d;
        } else {
            if (count >= cap) return CS_ERR_RANGE;
            out[count++] = (uint8_t)((hi << 4) | d);
        }
        digits++;
    }
    if (digits == 0 || digits % 2 != 0) return CS_ERR_PARSE;
    *n = count;
    return CS_OK;
}

void cs_format_value(char *buf, size_t cap, uint32_t v, int w, bool hex, bool is_signed)
{
    if (!buf || cap == 0) return;
    if (!cs_width_ok(w)) w = 4;
    v &= cs_mask(w);
    if (hex)
        snprintf(buf, cap, "%0*X", w * 2, (unsigned)v);
    else if (is_signed)
        snprintf(buf, cap, "%lld", (long long)cs_sext(v, w));
    else
        snprintf(buf, cap, "%u", (unsigned)v);
}

void cs_format_le_bytes(char *buf, size_t cap, uint32_t v, int w)
{
    static const char hexd[] = "0123456789ABCDEF";
    if (!buf || cap == 0) return;
    if (!cs_width_ok(w)) w = 4;
    size_t o = 0;
    for (int i = 0; i < w && o + 2 < cap; i++) {
        uint8_t b = (uint8_t)(v >> (8 * i));
        buf[o++] = hexd[b >> 4];
        buf[o++] = hexd[b & 15];
    }
    buf[o] = 0;
}

/* ------------------------------------------------------------------ */
/* memory helpers                                                      */
/* ------------------------------------------------------------------ */
int cs_peek(const cs_mem_ops *m, uint64_t addr, int w, uint32_t *out)
{
    uint8_t b[4];
    if (!m || !m->read || !out || !cs_width_ok(w)) return CS_ERR_ARG;
    if (m->read(m->ctx, addr, b, (size_t)w) != 0) return CS_ERR_MEM;
    *out = cs_load(b, w);
    return CS_OK;
}

int cs_poke(const cs_mem_ops *m, uint64_t addr, int w, uint32_t v)
{
    uint8_t b[4];
    if (!m || !m->write || !cs_width_ok(w)) return CS_ERR_ARG;
    cs_store(b, w, v);
    return m->write(m->ctx, addr, b, (size_t)w) == 0 ? CS_OK : CS_ERR_MEM;
}

size_t cs_hex_read(const cs_mem_ops *m, uint64_t addr, uint8_t *buf, uint8_t *ok, size_t n)
{
    if (!m || !m->read || !buf || !ok || n == 0) return 0;
    if (m->read(m->ctx, addr, buf, n) == 0) {
        memset(ok, 1, n);
        return n;
    }
    size_t good = 0;
    for (size_t i = 0; i < n; i++) {
        if (m->read(m->ctx, addr + i, buf + i, 1) == 0) {
            ok[i] = 1;
            good++;
        } else {
            ok[i] = 0;
            buf[i] = 0;
        }
    }
    return good;
}

void cs_hex_row(char *out, size_t cap, uint64_t addr, const uint8_t *b, const uint8_t *ok, int n)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    size_t o = 0;
    int w = snprintf(out, cap, "%08llX: ", (unsigned long long)addr);
    if (w < 0) return;
    o = (size_t)w;
    for (int i = 0; i < CS_HEX_COLS; i++) {
        if (o + 4 >= cap) break;
        if (i < n && ok[i])
            w = snprintf(out + o, cap - o, "%02X ", b[i]);
        else if (i < n)
            w = snprintf(out + o, cap - o, "?? ");
        else
            w = snprintf(out + o, cap - o, "   ");
        if (w < 0) break;
        o += (size_t)w;
    }
    if (o + 3 < cap) {
        out[o++] = ' ';
        out[o++] = '|';
    }
    for (int i = 0; i < CS_HEX_COLS && o + 2 < cap; i++) {
        char c = ' ';
        if (i < n) c = (ok[i] && b[i] >= 0x20 && b[i] < 0x7F) ? (char)b[i] : '.';
        out[o++] = c;
    }
    if (o + 1 < cap) out[o++] = '|';
    out[o < cap ? o : cap - 1] = 0;
}

/* ------------------------------------------------------------------ */
/* settings file                                                       */
/* ------------------------------------------------------------------ */
const char *cs_config_default_text(void)
{
    return "; Cheat Search settings. Lines that start with ; or # are comments.\n"
           "; The plugin reads this file when the game starts.\n"
           "\n"
           "; Buttons that are held together to open the menu, and for how many milliseconds (200 - 10000).\n"
           "; Names: L1 R1 L2 R2 L3 R3 OPTIONS TOUCHPAD UP DOWN LEFT RIGHT CROSS CIRCLE SQUARE TRIANGLE\n"
           "; (The Share button cannot be used: games do not get it, and GoldHEN uses it for its own menu.)\n"
           "combo=TOUCHPAD+OPTIONS\n"
           "hold_ms=2000\n"
           "\n"
           "; Save the cheat list after every change (1) or only when asked (0).\n"
           "autosave=1\n"
           "; Type numbers as hex by default (1) or decimal (0).\n"
           "hex=0\n"
           "; Size of the values to search for: 8, 16 or 32 (bits).\n"
           "width=32\n"
           "; Treat numbers as signed when comparing (Increased / Decreased).\n"
           "signed=0\n"
           "; Only look at addresses that are a multiple of the size. Faster, fewer false hits.\n"
           "aligned=1\n"
           "; Most results kept as a list (1000 - 5000000).\n"
           "max_results=500000\n"
           "; Most memory that may be copied for unknown value searches, in MB (1 - 2048).\n"
           "; Lower this if a game runs out of memory during a search.\n"
           "max_snapshot_mb=128\n"
           "; Seconds after the game starts before saved cheats are switched on (0 - 600).\n"
           "apply_delay_s=20\n"
           "; Also search memory the game cannot write to (1) or only normal game memory (0).\n"
           "scan_all=0\n"
           "; Hold the game still while the menu is open (1) or let it go on running (0).\n"
           "pause=1\n";
}

void cs_config_defaults(cs_config *c)
{
    memset(c, 0, sizeof(*c));
    c->combo = CS_PAD_TOUCHPAD | CS_PAD_OPTIONS;
    c->hold_ms = 2000;
    c->autosave = true;
    c->hex_input = false;
    c->width = 4;
    c->is_signed = false;
    c->aligned = true;
    c->max_results = 500000;
    c->max_snapshot_mb = 128;
    c->apply_delay_s = 20;
    c->scan_all = false;
    c->pause_game = true;
}

/* Button names. The first entry of a bit is the one shown to the user; later ones are aliases. */
static const struct {
    const char *name; /* what is typed (any case) */
    const char *shown; /* what is displayed, NULL for an alias */
    uint32_t bit;
} g_pad_names[] = {
    {"L1", "L1", CS_PAD_L1},
    {"R1", "R1", CS_PAD_R1},
    {"L2", "L2", CS_PAD_L2},
    {"R2", "R2", CS_PAD_R2},
    {"L3", "L3", CS_PAD_L3},
    {"R3", "R3", CS_PAD_R3},
    {"OPTIONS", "Options", CS_PAD_OPTIONS},
    {"TOUCHPAD", "Touchpad", CS_PAD_TOUCHPAD},
    {"TOUCH", NULL, CS_PAD_TOUCHPAD},
    {"UP", "Up", CS_PAD_UP},
    {"DOWN", "Down", CS_PAD_DOWN},
    {"LEFT", "Left", CS_PAD_LEFT},
    {"RIGHT", "Right", CS_PAD_RIGHT},
    {"CROSS", "Cross", CS_PAD_CROSS},
    {"X", NULL, CS_PAD_CROSS},
    {"CIRCLE", "Circle", CS_PAD_CIRCLE},
    {"O", NULL, CS_PAD_CIRCLE},
    {"SQUARE", "Square", CS_PAD_SQUARE},
    {"TRIANGLE", "Triangle", CS_PAD_TRIANGLE},
};
#define N_PAD_NAMES (sizeof(g_pad_names) / sizeof(g_pad_names[0]))

void cs_combo_text(char *out, size_t cap, uint32_t mask)
{
    if (!out || cap == 0) return;
    size_t k = 0;
    out[0] = 0;
    for (size_t i = 0; i < N_PAD_NAMES; i++) {
        if (!g_pad_names[i].shown || !(mask & g_pad_names[i].bit)) continue;
        const char *sep = k ? " + " : "";
        const size_t need = strlen(sep) + strlen(g_pad_names[i].shown);
        if (k + need + 1 > cap) break; /* does not fit: leave out the rest */
        memcpy(out + k, sep, strlen(sep));
        k += strlen(sep);
        memcpy(out + k, g_pad_names[i].shown, strlen(g_pad_names[i].shown));
        k += strlen(g_pad_names[i].shown);
        out[k] = 0;
    }
}

int cs_parse_combo(const char *s, uint32_t *mask)
{
    if (!s || !mask) return CS_ERR_ARG;
    char buf[160]; /* the text of all 16 buttons is 112 characters */
    if (strlen(s) >= sizeof(buf)) return CS_ERR_PARSE;
    strcpy(buf, s);
    uint32_t m = 0;
    int tokens = 0;
    char *p = buf;
    while (*p) {
        while (*p == '+' || *p == ',' || is_space(*p)) p++;
        if (!*p) break;
        char *t = p;
        while (*p && *p != '+' && *p != ',' && !is_space(*p)) p++;
        char save = *p;
        *p = 0;
        bool found = false;
        for (size_t i = 0; i < N_PAD_NAMES; i++) {
            if (ieq(t, g_pad_names[i].name)) {
                m |= g_pad_names[i].bit;
                found = true;
                break;
            }
        }
        if (!found) return CS_ERR_PARSE;
        tokens++;
        *p = save;
    }
    if (tokens == 0) return CS_ERR_PARSE;
    *mask = m;
    return CS_OK;
}

static int parse_bool(const char *v, bool *out)
{
    if (ieq(v, "1") || ieq(v, "true") || ieq(v, "yes") || ieq(v, "on")) {
        *out = true;
        return CS_OK;
    }
    if (ieq(v, "0") || ieq(v, "false") || ieq(v, "no") || ieq(v, "off")) {
        *out = false;
        return CS_OK;
    }
    return CS_ERR_PARSE;
}

static int parse_uint(const char *v, uint32_t lo, uint32_t hi, uint32_t *out)
{
    if (!*v) return CS_ERR_PARSE;
    uint64_t n = 0;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return CS_ERR_PARSE;
        n = n * 10 + (uint64_t)(*p - '0');
        if (n > 0xFFFFFFFFull) return CS_ERR_RANGE;
    }
    if (n < lo || n > hi) return CS_ERR_RANGE;
    *out = (uint32_t)n;
    return CS_OK;
}

int cs_config_parse_line(cs_config *c, const char *line)
{
    char buf[256];
    if (!c || !line) return CS_ERR_ARG;
    if (strlen(line) >= sizeof(buf)) return CS_ERR_PARSE;
    strcpy(buf, line);
    char *s = trim(buf);
    if (!*s || *s == '#' || *s == ';' || *s == '[') return CS_OK;
    char *eq = strchr(s, '=');
    if (!eq) return CS_ERR_PARSE;
    *eq = 0;
    char *key = trim(s);
    char *val = trim(eq + 1);
    uint32_t u = 0;
    bool b = false;
    int rc;

    if (ieq(key, "combo")) return cs_parse_combo(val, &c->combo);
    if (ieq(key, "hold_ms")) {
        if ((rc = parse_uint(val, 200, 10000, &u)) != CS_OK) return rc;
        c->hold_ms = u;
        return CS_OK;
    }
    if (ieq(key, "autosave")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->autosave = b;
        return CS_OK;
    }
    if (ieq(key, "hex")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->hex_input = b;
        return CS_OK;
    }
    if (ieq(key, "width")) {
        if ((rc = parse_uint(val, 8, 32, &u)) != CS_OK) return rc;
        if (u != 8 && u != 16 && u != 32) return CS_ERR_RANGE;
        c->width = (int)(u / 8);
        return CS_OK;
    }
    if (ieq(key, "signed")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->is_signed = b;
        return CS_OK;
    }
    if (ieq(key, "aligned")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->aligned = b;
        return CS_OK;
    }
    if (ieq(key, "max_results")) {
        if ((rc = parse_uint(val, 1000, 5000000, &u)) != CS_OK) return rc;
        c->max_results = u;
        return CS_OK;
    }
    if (ieq(key, "max_snapshot_mb")) {
        if ((rc = parse_uint(val, 1, 2048, &u)) != CS_OK) return rc;
        c->max_snapshot_mb = u;
        return CS_OK;
    }
    if (ieq(key, "apply_delay_s")) {
        if ((rc = parse_uint(val, 0, 600, &u)) != CS_OK) return rc;
        c->apply_delay_s = u;
        return CS_OK;
    }
    if (ieq(key, "scan_all")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->scan_all = b;
        return CS_OK;
    }
    if (ieq(key, "pause")) {
        if ((rc = parse_bool(val, &b)) != CS_OK) return rc;
        c->pause_game = b;
        return CS_OK;
    }
    return CS_ERR_NOTFOUND;
}

int cs_config_load(cs_config *c, const char *path)
{
    if (!c || !path) return CS_ERR_ARG;
    FILE *f = fopen(path, "r");
    if (!f) return CS_ERR_IO;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        if (n == sizeof(line) - 1 && line[n - 1] != '\n') {
            /* over-long line: skip the rest of it */
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {
            }
            continue;
        }
        (void)cs_config_parse_line(c, line); /* bad lines keep the defaults */
    }
    fclose(f);
    return CS_OK;
}

/* ------------------------------------------------------------------ */
/* controller combo                                                    */
/* ------------------------------------------------------------------ */
void cs_combo_init(cs_combo *c, uint32_t mask, uint32_t hold_ms)
{
    memset(c, 0, sizeof(*c));
    c->mask = mask;
    c->hold_ms = hold_ms;
}

bool cs_combo_update(cs_combo *c, uint32_t buttons, uint64_t now_ms)
{
    bool down = c->mask != 0 && (buttons & c->mask) == c->mask;
    if (!down) {
        c->holding = false;
        c->fired = false;
        return false;
    }
    if (!c->holding) {
        c->holding = true;
        c->since = now_ms;
        c->fired = false;
    }
    if (!c->fired && now_ms - c->since >= c->hold_ms) {
        c->fired = true;
        return true;
    }
    return false;
}
