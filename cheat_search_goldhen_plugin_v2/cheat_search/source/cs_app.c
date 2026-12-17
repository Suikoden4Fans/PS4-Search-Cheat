/*
 * cs_app.c - the menus
 *
 * Everything the user sees goes through cs_ui_ops, so this file runs the same
 * on the console (system dialogs) and in the tests (a script).
 */
#include "cs_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MENU_MAX 80
#define MENU_LINE 112
#define HDR_MAX 1200
#define PAGE_RESULTS 10
#define HEX_ROWS 8
#define HEX_PAGE (HEX_ROWS * CS_HEX_COLS)

typedef unsigned long long ull;

/* what a menu line does; lines that stand for a list entry use ACT_ITEM0 + index */
enum {
    ACT_BACK = 1,
    ACT_CLOSE,
    ACT_SEARCH,
    ACT_CHEATS,
    ACT_FROZEN,
    ACT_HEX,
    ACT_SAVE_EXPORT,
    ACT_SETTINGS,

    ACT_NEW_KNOWN,
    ACT_NEW_UNKNOWN,
    ACT_EQUAL,
    ACT_INC,
    ACT_DEC,
    ACT_CHANGED,
    ACT_UNCHANGED,
    ACT_VIEW,
    ACT_RESET,
    ACT_NEXT_PAGE,
    ACT_PREV_PAGE,

    ACT_S_WIDTH,
    ACT_S_BASE,
    ACT_S_SIGNED,
    ACT_S_ALIGNED,
    ACT_S_RANGE,
    ACT_S_AUTOSAVE,
    ACT_S_PAUSE,

    ACT_A_CHANGE,
    ACT_A_FREEZE,
    ACT_A_FREEZE_NEW,
    ACT_A_UNFREEZE,
    ACT_A_CHEAT,
    ACT_A_HEX,

    ACT_C_EDIT,
    ACT_C_NEW,
    ACT_C_RENAME,
    ACT_C_ENTRIES,
    ACT_C_ADD,
    ACT_C_DELETE,
    ACT_E_ON,
    ACT_E_OFF,
    ACT_E_REMOVE,

    ACT_F_CLEAR,

    ACT_H_NEXT,
    ACT_H_PREV,
    ACT_H_GOTO,
    ACT_H_BYTES,
    ACT_H_NUMBER,
    ACT_H_REFRESH,

    ACT_X_SAVE,
    ACT_X_EXPORT,

    ACT_W1,
    ACT_W2,
    ACT_W4,
    ACT_NEWCHEAT,

    ACT_ITEM0 = 100
};

struct cs_app {
    cs_mem_ops mem;
    cs_ui_ops ui;
    cs_game game;
    cs_config cfg;
    cs_options opt; /* search settings; applied to the session when no search is active */
    cs_session *sess;
    cs_db db;
    cs_freezer fz;
    char path[300];
    char json_path[300];
    int last_pct;
    uint64_t hex_addr;

    /* scratch for the menu that is on screen */
    int act[MENU_MAX];
    char ml[MENU_MAX][MENU_LINE];
    const char *mp[MENU_MAX];
    char hdr[HDR_MAX];
};

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */
static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

#if defined(__GNUC__) || defined(__clang__)
#define CS_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define CS_PRINTF(a, b)
#endif

static void say(cs_app *a, const char *fmt, ...) CS_PRINTF(2, 3);
static int yes(cs_app *a, const char *fmt, ...) CS_PRINTF(2, 3);
static void item(cs_app *a, int *n, int act, const char *fmt, ...) CS_PRINTF(4, 5);

static void say(cs_app *a, const char *fmt, ...)
{
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    a->ui.message(a->ui.ctx, buf);
}

static int yes(cs_app *a, const char *fmt, ...)
{
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return a->ui.confirm(a->ui.ctx, buf) == 1;
}

static void item(cs_app *a, int *n, int act, const char *fmt, ...)
{
    if (*n >= MENU_MAX) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->ml[*n], MENU_LINE, fmt, ap);
    va_end(ap);
    a->act[*n] = act;
    (*n)++;
}

/* Show a.ml[0..n) with a.hdr as the header. Returns the action of the chosen line, or -1. */
static int pick(cs_app *a, const char *title, int n, int *cursor)
{
    if (n <= 0) return -1;
    if (*cursor >= n) *cursor = n - 1;
    if (*cursor < 0) *cursor = 0;
    int r = a->ui.menu(a->ui.ctx, title, a->hdr, a->mp, n, cursor);
    if (r < 0 || r >= n) return -1;
    return a->act[r];
}

static const char *fv(const cs_app *a, char *buf, size_t cap, uint32_t v, int w)
{
    cs_format_value(buf, cap, v, w, a->cfg.hex_input, a->opt.is_signed);
    return buf;
}

static void entry_where(const cs_entry *e, char *buf, size_t cap)
{
    if (e->mod_off >= 0)
        snprintf(buf, cap, "Game+0x%llX", (ull)e->mod_off);
    else
        snprintf(buf, cap, "0x%llX", (ull)e->addr);
}

static bool is_frozen(const cs_app *a, uint64_t addr)
{
    for (int i = 0;; i++) {
        const cs_freeze *f = cs_freeze_get(&a->fz, i);
        if (!f) return false;
        if (f->addr == addr) return true;
    }
}

/* ---- saving ---- */
static void ensure_dirs(cs_app *a)
{
    if (!a->game.mkdirs) return;
    if (a->game.data_dir[0]) a->game.mkdirs(a->game.data_dir);
    if (a->game.json_dir[0]) a->game.mkdirs(a->game.json_dir);
}

static int save_now(cs_app *a)
{
    ensure_dirs(a);
    int rc = cs_db_save(&a->db, a->path);
    if (rc == CS_OK) a->db.dirty = false;
    return rc;
}

/* called after every change to the cheat list */
static void changed(cs_app *a)
{
    if (!a->cfg.autosave || !a->db.dirty) return;
    int rc = save_now(a);
    if (rc != CS_OK) say(a, "Could not save your cheats: %s", cs_strerror(rc));
}

/* ---- asking ---- */
/* 0 = got a value, 1 = cancelled */
static int ask_value(cs_app *a, const char *title, uint32_t initial, int w, uint32_t *out)
{
    char init[40], text[48], t[120];
    cs_format_value(init, sizeof(init), initial, w, a->cfg.hex_input, a->opt.is_signed);
    snprintf(t, sizeof(t), "%s (%s, %d-bit)", title, a->cfg.hex_input ? "hex" : "decimal", w * 8);
    for (;;) {
        text[0] = 0;
        if (a->ui.input(a->ui.ctx, t, init, text, sizeof(text), !a->cfg.hex_input) != 0) return 1;
        int rc = cs_parse_value(text, a->cfg.hex_input, w, out);
        if (rc == CS_OK) return 0;
        if (rc == CS_ERR_RANGE)
            say(a, "That number does not fit in %d bits.", w * 8);
        else
            say(a, "That is not a valid number.");
        copy_str(init, sizeof(init), text);
    }
}

static int ask_addr(cs_app *a, const char *title, uint64_t initial, uint64_t *out)
{
    char init[24], text[40];
    snprintf(init, sizeof(init), "%llX", (ull)initial);
    for (;;) {
        text[0] = 0;
        if (a->ui.input(a->ui.ctx, title, init, text, sizeof(text), false) != 0) return 1;
        int rc = cs_parse_addr(text, out);
        if (rc == CS_OK) return 0;
        say(a, "That is not a valid hex address.");
        copy_str(init, sizeof(init), text);
    }
}

static int ask_text(cs_app *a, const char *title, const char *initial, char *out, size_t cap)
{
    char text[CS_NAME_MAX + 16];
    text[0] = 0;
    if (a->ui.input(a->ui.ctx, title, initial, text, sizeof(text), false) != 0) return 1;
    cs_sanitize_name(out, cap, text);
    return 0;
}

/* returns 1, 2 or 4, or 0 if the user backed out */
static int ask_width(cs_app *a, int cur_w)
{
    int n = 0, cur = (cur_w == 1) ? 0 : (cur_w == 2 ? 1 : 2);
    item(a, &n, ACT_W1, "8-bit  (1 byte)");
    item(a, &n, ACT_W2, "16-bit (2 bytes)");
    item(a, &n, ACT_W4, "32-bit (4 bytes)");
    item(a, &n, ACT_BACK, "Back");
    snprintf(a->hdr, HDR_MAX, "How big is the value?");
    int act = pick(a, "Value size", n, &cur);
    return act == ACT_W1 ? 1 : (act == ACT_W2 ? 2 : (act == ACT_W4 ? 4 : 0));
}

/* ------------------------------------------------------------------ */
/* creating and ending the app                                         */
/* ------------------------------------------------------------------ */
static void apply_options(cs_app *a)
{
    int rc = cs_set_options(a->sess, &a->opt);
    if (rc != CS_OK) say(a, "Could not change the search settings: %s", cs_strerror(rc));
}

cs_app *cs_app_new(const cs_mem_ops *mem, const cs_ui_ops *ui, const cs_game *game, const cs_config *cfg)
{
    if (!mem || !ui || !game || !cfg) return NULL;
    if (!ui->menu || !ui->input || !ui->message || !ui->confirm) return NULL;
    cs_app *a = (cs_app *)cs_big_alloc(sizeof(*a));
    if (!a) return NULL;
    a->mem = *mem;
    a->ui = *ui;
    a->game = *game;
    a->cfg = *cfg;
    if (!cs_width_ok(a->cfg.width)) a->cfg.width = 4;

    a->opt = cs_default_options();
    a->opt.width = a->cfg.width;
    a->opt.is_signed = a->cfg.is_signed;
    a->opt.aligned = a->cfg.aligned;
    if (a->cfg.max_results) a->opt.max_results = a->cfg.max_results;
    if (a->cfg.max_snapshot_mb) a->opt.max_snapshot = (size_t)a->cfg.max_snapshot_mb << 20;

    a->sess = cs_new(&a->mem);
    if (!a->sess || cs_set_options(a->sess, &a->opt) != CS_OK) {
        cs_free(a->sess);
        cs_big_free(a, sizeof(*a));
        return NULL;
    }
    cs_db_init(&a->db, game->titleid, game->version, game->module_base, game->module_size);
    cs_freezer_init(&a->fz);
    for (int i = 0; i < MENU_MAX; i++) a->mp[i] = a->ml[i];

    snprintf(a->path, sizeof(a->path), "%s/%s_%s.cs", game->data_dir, game->titleid, game->version);
    snprintf(a->json_path, sizeof(a->json_path), "%s/%s_%s.json", game->json_dir, game->titleid, game->version);
    a->hex_addr = game->module_base;
    return a;
}

void cs_app_free(cs_app *a)
{
    if (!a) return;
    cs_free(a->sess);
    cs_big_free(a, sizeof(*a));
}

int cs_app_load(cs_app *a)
{
    if (!a) return CS_ERR_ARG;
    FILE *f = fopen(a->path, "rb");
    if (!f) return CS_ERR_NOTFOUND;
    fclose(f);
    return cs_db_load(&a->db, a->path);
}

void cs_app_arm(cs_app *a)
{
    if (a) a->db.armed = true;
}

void cs_app_tick(cs_app *a)
{
    if (!a) return;
    cs_freeze_tick(&a->fz, &a->mem);
    cs_db_tick(&a->db, &a->mem);
}

void cs_app_path(const cs_app *a, char *out, size_t cap)
{
    if (a) copy_str(out, cap, a->path);
}

cs_config *cs_app_config(cs_app *a) { return a ? &a->cfg : NULL; }
cs_session *cs_app_session(cs_app *a) { return a ? a->sess : NULL; }
cs_db *cs_app_db(cs_app *a) { return a ? &a->db : NULL; }
cs_freezer *cs_app_freezer(cs_app *a) { return a ? &a->fz : NULL; }

/* ------------------------------------------------------------------ */
/* hex viewer                                                          */
/* ------------------------------------------------------------------ */
static void hex_edit_bytes(cs_app *a, uint64_t base)
{
    uint64_t addr;
    char text[100];
    uint8_t bytes[32];
    size_t n = 0;
    if (ask_addr(a, "Address to change (hex)", base, &addr)) return;
    text[0] = 0;
    if (a->ui.input(a->ui.ctx, "Bytes to write (hex, e.g. DE AD BE EF)", "", text, sizeof(text), false) != 0) return;
    int rc = cs_parse_bytes(text, bytes, sizeof(bytes), &n);
    if (rc == CS_ERR_RANGE) {
        say(a, "That is too many bytes (at most %d).", (int)sizeof(bytes));
        return;
    }
    if (rc != CS_OK) {
        say(a, "Type the bytes as hex pairs, for example DE AD BE EF.");
        return;
    }
    if (a->mem.write && a->mem.write(a->mem.ctx, addr, bytes, n) == 0)
        say(a, "Wrote %d byte(s) at 0x%llX.", (int)n, (ull)addr);
    else
        say(a, "Could not write there. The game does not allow it.");
}

static void hex_edit_number(cs_app *a, uint64_t base)
{
    uint64_t addr;
    if (ask_addr(a, "Address to change (hex)", base, &addr)) return;
    int w = ask_width(a, a->opt.width);
    if (!w) return;
    uint32_t cur = 0, v;
    if (cs_peek(&a->mem, addr, w, &cur) != CS_OK) cur = 0;
    if (ask_value(a, "New value", cur, w, &v)) return;
    if (cs_poke(&a->mem, addr, w, v) == CS_OK)
        say(a, "Done.");
    else
        say(a, "Could not write there. The game does not allow it.");
}

static void hex_menu(cs_app *a, uint64_t addr)
{
    uint64_t base = addr & ~(uint64_t)(CS_HEX_COLS - 1);
    int cur = 0;
    for (;;) {
        uint8_t buf[HEX_PAGE], ok[HEX_PAGE];
        a->hex_addr = base;
        cs_hex_read(&a->mem, base, buf, ok, HEX_PAGE);
        size_t o = 0;
        a->hdr[0] = 0;
        for (int r = 0; r < HEX_ROWS; r++) {
            char row[96];
            cs_hex_row(row, sizeof(row), base + (uint64_t)r * CS_HEX_COLS, buf + r * CS_HEX_COLS, ok + r * CS_HEX_COLS,
                       CS_HEX_COLS);
            int w = snprintf(a->hdr + o, HDR_MAX - o, "%s\n", row);
            if (w < 0 || (size_t)w >= HDR_MAX - o) break;
            o += (size_t)w;
        }
        int n = 0;
        item(a, &n, ACT_H_NEXT, "Next page");
        item(a, &n, ACT_H_PREV, "Previous page");
        item(a, &n, ACT_H_GOTO, "Go to address...");
        item(a, &n, ACT_H_BYTES, "Edit bytes...");
        item(a, &n, ACT_H_NUMBER, "Edit a number...");
        item(a, &n, ACT_H_REFRESH, "Refresh");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Memory Viewer", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        switch (act) {
        case ACT_H_NEXT: base += HEX_PAGE; break;
        case ACT_H_PREV: base = base >= HEX_PAGE ? base - HEX_PAGE : 0; break;
        case ACT_H_GOTO: {
            uint64_t v;
            if (ask_addr(a, "Go to address (hex)", base, &v) == 0) base = v & ~(uint64_t)(CS_HEX_COLS - 1);
            break;
        }
        case ACT_H_BYTES: hex_edit_bytes(a, base); break;
        case ACT_H_NUMBER: hex_edit_number(a, base); break;
        default: break; /* refresh: just draw again */
        }
    }
}

/* ------------------------------------------------------------------ */
/* putting an address into a cheat                                     */
/* ------------------------------------------------------------------ */
/* Choose an existing cheat or make a new one. Returns the index or -1; *created tells if it is new. */
static int choose_cheat(cs_app *a, const char *new_name, bool *created)
{
    int cur = 0;
    *created = false;
    int n = 0;
    item(a, &n, ACT_NEWCHEAT, "New cheat...");
    for (int i = 0; i < a->db.n && n < MENU_MAX - 2; i++) item(a, &n, ACT_ITEM0 + i, "%s", a->db.cheat[i].name);
    item(a, &n, ACT_BACK, "Back");
    snprintf(a->hdr, HDR_MAX, "Put this address into which cheat?");
    int act = pick(a, "Add to a cheat", n, &cur);
    if (act < 0 || act == ACT_BACK) return -1;
    if (act >= ACT_ITEM0) return act - ACT_ITEM0;

    char name[CS_NAME_MAX];
    if (ask_text(a, "Name of the new cheat", new_name, name, sizeof(name))) return -1;
    int idx = cs_db_add(&a->db, name);
    if (idx < 0) {
        say(a, "The cheat list is full (%d cheats). Delete one first.", CS_MAX_CHEATS);
        return -1;
    }
    *created = true;
    return idx;
}

/* tell the user what was stored, and offer to turn it on */
static void after_add(cs_app *a, int idx, int entry)
{
    const cs_entry *e = &a->db.cheat[idx].e[entry];
    char where[40];
    entry_where(e, where, sizeof(where));
    if (e->mod_off >= 0)
        say(a, "Added %s to \"%s\".\nIt is saved by its place in the game program, so it should still work after you restart the game.\n"
               "When you turn the cheat off, the value is left as it is.",
            where, a->db.cheat[idx].name);
    else
        say(a, "Added %s to \"%s\".\nThis memory is not part of the game program and can move when the game restarts. "
               "After a restart this cheat starts out OFF and may point at the wrong place - check it before you use it.\n"
               "When you turn the cheat off, the value is left as it is.",
            where, a->db.cheat[idx].name);
    if (!a->db.cheat[idx].enabled && yes(a, "Turn \"%s\" ON now?", a->db.cheat[idx].name)) {
        int rc = cs_db_set_enabled(&a->db, &a->mem, idx, true);
        if (rc != CS_OK) say(a, "It is on, but the value could not be written yet: %s", cs_strerror(rc));
    }
    changed(a);
}

/* Add an address that is already known (from the results or the freeze list). */
static void add_to_cheat(cs_app *a, uint64_t addr, int w)
{
    uint32_t cur = 0, on;
    if (cs_peek(&a->mem, addr, w, &cur) != CS_OK) {
        say(a, "That address cannot be read right now.");
        return;
    }
    bool created;
    int idx = choose_cheat(a, "New cheat", &created);
    if (idx < 0) return;
    if (ask_value(a, "Value to keep while the cheat is ON", cur, w, &on)) {
        if (created) cs_db_delete(&a->db, idx);
        return;
    }
    int entry = cs_db_add_entry(&a->db, idx, addr, w, on, on);
    if (entry < 0) {
        if (created) cs_db_delete(&a->db, idx);
        if (entry == CS_ERR_FULL)
            say(a, "That cheat already has %d addresses.", CS_MAX_ENTRIES);
        else
            say(a, "Could not add it: %s", cs_strerror(entry));
        return;
    }
    after_add(a, idx, entry);
}

/* Type an address by hand. Returns true if an address was added. */
static bool manual_entry(cs_app *a, int idx)
{
    uint64_t addr;
    uint32_t cur = 0, on;
    if (ask_addr(a, "Address (hex)", a->hex_addr, &addr)) return false;
    int w = ask_width(a, a->opt.width);
    if (!w) return false;
    if (cs_peek(&a->mem, addr, w, &cur) != CS_OK) {
        say(a, "That address cannot be read. Check the address and try again.");
        return false;
    }
    if (ask_value(a, "Value to keep while the cheat is ON", cur, w, &on)) return false;
    int entry = cs_db_add_entry(&a->db, idx, addr, w, on, on);
    if (entry < 0) {
        if (entry == CS_ERR_FULL)
            say(a, "That cheat already has %d addresses.", CS_MAX_ENTRIES);
        else
            say(a, "Could not add it: %s", cs_strerror(entry));
        return false;
    }
    after_add(a, idx, entry);
    return true;
}

/* ------------------------------------------------------------------ */
/* one address: change, freeze, cheat, hex                             */
/* ------------------------------------------------------------------ */
static void address_menu(cs_app *a, uint64_t addr, int w)
{
    int cur = 0;
    for (;;) {
        uint32_t v = 0;
        char vb[40];
        bool ok = cs_peek(&a->mem, addr, w, &v) == CS_OK;
        bool fz = is_frozen(a, addr);
        snprintf(a->hdr, HDR_MAX, "Address 0x%llX (%d-bit)\nValue now: %s%s", (ull)addr, w * 8,
                 ok ? fv(a, vb, sizeof(vb), v, w) : "(cannot read)", fz ? "   [frozen]" : "");
        int n = 0;
        item(a, &n, ACT_A_CHANGE, "Change value");
        item(a, &n, ACT_A_FREEZE, "Freeze at current value");
        item(a, &n, ACT_A_FREEZE_NEW, "Freeze at a new value");
        if (fz) item(a, &n, ACT_A_UNFREEZE, "Unfreeze");
        item(a, &n, ACT_A_CHEAT, "Add to a cheat");
        item(a, &n, ACT_A_HEX, "Open in hex viewer");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Address", n, &cur);
        if (act < 0 || act == ACT_BACK) return;

        uint32_t nv;
        switch (act) {
        case ACT_A_CHANGE:
            if (ask_value(a, "New value", ok ? v : 0, w, &nv)) break;
            if (cs_poke(&a->mem, addr, w, nv) != CS_OK) {
                say(a, "Could not write there. The game does not allow it.");
                break;
            }
            if (fz) cs_freeze_add(&a->fz, addr, w, nv); /* keep it frozen at the new value */
            break;
        case ACT_A_FREEZE:
            if (!ok) {
                say(a, "That address cannot be read right now.");
                break;
            }
            if (cs_freeze_add(&a->fz, addr, w, v) == CS_ERR_FULL) say(a, "The freeze list is full (%d). Unfreeze something first.", CS_MAX_FREEZE);
            break;
        case ACT_A_FREEZE_NEW:
            if (ask_value(a, "Value to freeze at", ok ? v : 0, w, &nv)) break;
            if (cs_freeze_add(&a->fz, addr, w, nv) == CS_ERR_FULL) {
                say(a, "The freeze list is full (%d). Unfreeze something first.", CS_MAX_FREEZE);
                break;
            }
            if (cs_poke(&a->mem, addr, w, nv) != CS_OK) say(a, "It is frozen, but the value could not be written yet.");
            break;
        case ACT_A_UNFREEZE: cs_freeze_remove(&a->fz, addr); break;
        case ACT_A_CHEAT: add_to_cheat(a, addr, w); break;
        case ACT_A_HEX: hex_menu(a, addr); break;
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* search                                                              */
/* ------------------------------------------------------------------ */
static int prog_adapter(void *u, uint64_t done, uint64_t total)
{
    cs_app *a = (cs_app *)u;
    if (!a->ui.progress) return 0;
    int pct = total ? (int)(done * 100 / total) : 100;
    if (pct > 100) pct = 100;
    if (pct == a->last_pct) return 0;
    a->last_pct = pct;
    return a->ui.progress(a->ui.ctx, pct);
}

enum { SCAN_KNOWN, SCAN_UNKNOWN, SCAN_NEXT };

static void do_scan(cs_app *a, int kind, cs_cmp cmp, uint32_t value)
{
    int rc;
    a->last_pct = -1;
    if (a->ui.progress_begin) a->ui.progress_begin(a->ui.ctx, kind == SCAN_NEXT ? "Searching..." : "Searching game memory...");
    cs_set_progress(a->sess, prog_adapter, a);
    if (kind == SCAN_KNOWN)
        rc = cs_first_scan_value(a->sess, value);
    else if (kind == SCAN_UNKNOWN)
        rc = cs_first_scan_unknown(a->sess);
    else
        rc = cs_next_scan(a->sess, cmp, value);
    cs_set_progress(a->sess, NULL, NULL);
    if (a->ui.progress_end) a->ui.progress_end(a->ui.ctx);

    switch (rc) {
    case CS_OK: {
        ull n = (ull)cs_count(a->sess);
        if (kind == SCAN_UNKNOWN)
            say(a, "Game memory saved.\nNow let the game change the value (take damage, spend money, ...), then open Search Cheat "
                   "again and pick Increased, Decreased, Changed or Unchanged.");
        else if (n == 0) {
            cs_reset(a->sess);
            say(a, "Nothing found. The search was cleared - start a new one.");
        } else if (!cs_have_list(a->sess))
            say(a, "%llu places match. That is too many to list yet - keep narrowing the search.", n);
        else if (n == 1)
            say(a, "Found 1 result.");
        else
            say(a, "Found %llu results.", n);
        break;
    }
    case CS_ERR_CANCEL:
        if (kind != SCAN_NEXT)
            say(a, "Search cancelled.");
        else
            say(a, "Search cancelled. The results are now a mix of old and new - start a new search if you are not sure.");
        break;
    case CS_ERR_TOO_BIG:
        say(a, "That is too much memory to search at once. Use a known-value search, or limit the memory range in Settings.");
        break;
    case CS_ERR_TOO_MANY:
        say(a, "Too many places match that value. Try the unknown-value search, or a less common value.");
        break;
    default: say(a, "The search failed: %s", cs_strerror(rc)); break;
    }
}

static void results_menu(cs_app *a)
{
    if (!cs_have_list(a->sess)) {
        say(a, "There are %llu places left - too many to list. Narrow the search first (Increased, Decreased, Changed, Unchanged or Equal).",
            (ull)cs_count(a->sess));
        return;
    }
    size_t page = 0;
    int cur = 0;
    for (;;) {
        size_t total = (size_t)cs_count(a->sess);
        if (total == 0) return;
        if (page * PAGE_RESULTS >= total) page = 0;
        size_t first = page * PAGE_RESULTS;
        size_t last = first + PAGE_RESULTS < total ? first + PAGE_RESULTS : total;
        const int w = a->opt.width;

        snprintf(a->hdr, HDR_MAX, "Results %llu-%llu of %llu  (%d-bit)%s", (ull)first + 1, (ull)last, (ull)total, w * 8,
                 total > 50 ? "\nNarrow the search to get fewer results." : "");
        int n = 0;
        for (size_t i = first; i < last; i++) {
            cs_hit h;
            if (cs_result(a->sess, i, &h) != CS_OK) break;
            uint32_t v;
            char now[40], was[40];
            if (cs_peek(&a->mem, h.addr, w, &v) == CS_OK)
                fv(a, now, sizeof(now), v, w);
            else
                copy_str(now, sizeof(now), "??");
            fv(a, was, sizeof(was), h.prev, w);
            item(a, &n, ACT_ITEM0 + (int)(i - first), "0x%llX = %s  (was %s)%s", (ull)h.addr, now, was, is_frozen(a, h.addr) ? " [frozen]" : "");
        }
        if (last < total) item(a, &n, ACT_NEXT_PAGE, "More results...");
        if (page > 0) item(a, &n, ACT_PREV_PAGE, "Previous results");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Results", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act == ACT_NEXT_PAGE) {
            page++;
            cur = 0;
        } else if (act == ACT_PREV_PAGE) {
            page--;
            cur = 0;
        } else if (act >= ACT_ITEM0) {
            cs_hit h;
            if (cs_result(a->sess, first + (size_t)(act - ACT_ITEM0), &h) == CS_OK) address_menu(a, h.addr, w);
        }
    }
}

static void search_menu(cs_app *a)
{
    int cur = 0;
    bool want_view = false;
    for (;;) {
        bool active = cs_active(a->sess);
        ull cnt = (ull)cs_count(a->sess);
        int n = 0, view_at = -1;
        const cs_options *o = &a->opt;

        if (!active) {
            snprintf(a->hdr, HDR_MAX, "Find a value in the game's memory: health, ammo, money...\nValue size: %d-bit   Numbers: %s",
                     o->width * 8, a->cfg.hex_input ? "hex" : "decimal");
            item(a, &n, ACT_NEW_KNOWN, "New search - known value");
            item(a, &n, ACT_NEW_UNKNOWN, "New search - unknown value");
            item(a, &n, ACT_S_WIDTH, "Value size: %d-bit", o->width * 8);
            item(a, &n, ACT_S_BASE, "Numbers: %s", a->cfg.hex_input ? "Hexadecimal" : "Decimal");
        } else {
            snprintf(a->hdr, HDR_MAX, "Results: %llu%s\nValue size: %d-bit   Numbers: %s", cnt, cs_have_list(a->sess) ? "" : " (too many to list yet)",
                     o->width * 8, a->cfg.hex_input ? "hex" : "decimal");
            item(a, &n, ACT_EQUAL, "Equal to a value...");
            item(a, &n, ACT_INC, "Increased");
            item(a, &n, ACT_DEC, "Decreased");
            item(a, &n, ACT_CHANGED, "Changed");
            item(a, &n, ACT_UNCHANGED, "Unchanged");
            view_at = n;
            item(a, &n, ACT_VIEW, "View results (%llu)", cnt);
            item(a, &n, ACT_S_BASE, "Numbers: %s", a->cfg.hex_input ? "Hexadecimal" : "Decimal");
            item(a, &n, ACT_RESET, "Start a new search");
        }
        item(a, &n, ACT_BACK, "Back");
        if (want_view && view_at >= 0) cur = view_at;
        want_view = false;

        int act = pick(a, "Search Cheat", n, &cur);
        if (act < 0 || act == ACT_BACK) return;

        uint32_t v = 0;
        switch (act) {
        case ACT_NEW_KNOWN:
            if (ask_value(a, "Value to find", 0, o->width, &v)) break;
            do_scan(a, SCAN_KNOWN, CS_CMP_EQ, v);
            want_view = cs_active(a->sess) && cs_have_list(a->sess) && cs_count(a->sess) <= 100;
            break;
        case ACT_NEW_UNKNOWN:
            do_scan(a, SCAN_UNKNOWN, CS_CMP_EQ, 0);
            break;
        case ACT_EQUAL:
            if (ask_value(a, "Value to find", 0, o->width, &v)) break;
            do_scan(a, SCAN_NEXT, CS_CMP_EQ, v);
            want_view = cs_active(a->sess) && cs_have_list(a->sess) && cs_count(a->sess) <= 100;
            break;
        case ACT_INC:
        case ACT_DEC:
        case ACT_CHANGED:
        case ACT_UNCHANGED:
            do_scan(a, SCAN_NEXT, act == ACT_INC ? CS_CMP_INC : act == ACT_DEC ? CS_CMP_DEC : act == ACT_CHANGED ? CS_CMP_CHANGED : CS_CMP_UNCHANGED, 0);
            want_view = cs_active(a->sess) && cs_have_list(a->sess) && cs_count(a->sess) <= 100;
            break;
        case ACT_VIEW: results_menu(a); break;
        case ACT_RESET:
            if (yes(a, "Forget the current results and start over?")) cs_reset(a->sess);
            cur = 0;
            break;
        case ACT_S_WIDTH:
            a->opt.width = a->opt.width == 1 ? 2 : (a->opt.width == 2 ? 4 : 1);
            apply_options(a);
            break;
        case ACT_S_BASE: a->cfg.hex_input = !a->cfg.hex_input; break;
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* cheat list                                                          */
/* ------------------------------------------------------------------ */
static void entry_menu(cs_app *a, int idx, int k)
{
    int cur = 0;
    for (;;) {
        if (idx >= a->db.n || k >= a->db.cheat[idx].n) return;
        cs_entry *e = &a->db.cheat[idx].e[k];
        char where[40], nowb[40], onb[40], offb[40];
        uint32_t now;
        entry_where(e, where, sizeof(where));
        snprintf(a->hdr, HDR_MAX, "%s  (%d-bit)\nValue now: %s\nON value: %s   OFF value: %s", where, e->width * 8,
                 cs_peek(&a->mem, cs_entry_addr(&a->db, e), e->width, &now) == CS_OK ? fv(a, nowb, sizeof(nowb), now, e->width) : "(cannot read)",
                 fv(a, onb, sizeof(onb), e->on, e->width), fv(a, offb, sizeof(offb), e->off, e->width));
        int n = 0;
        item(a, &n, ACT_E_ON, "Change ON value");
        item(a, &n, ACT_E_OFF, "Change OFF value");
        item(a, &n, ACT_E_REMOVE, "Remove this address");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Cheat address", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        uint32_t v;
        if (act == ACT_E_ON) {
            if (ask_value(a, "Value while the cheat is ON", e->on, e->width, &v)) continue;
            cs_db_set_on_value(&a->db, idx, k, v);
            changed(a);
        } else if (act == ACT_E_OFF) {
            if (ask_value(a, "Value written when the cheat is turned OFF", e->off, e->width, &v)) continue;
            e->off = v & cs_mask(e->width);
            a->db.dirty = true;
            changed(a);
        } else if (act == ACT_E_REMOVE) {
            if (!yes(a, "Remove this address from the cheat?")) continue;
            cs_db_remove_entry(&a->db, idx, k);
            changed(a);
            return;
        }
    }
}

static void entries_menu(cs_app *a, int idx)
{
    int cur = 0;
    for (;;) {
        if (idx >= a->db.n) return;
        cs_cheat *c = &a->db.cheat[idx];
        snprintf(a->hdr, HDR_MAX, "%s\nSelect an address to change it.", c->name);
        int n = 0;
        for (int k = 0; k < c->n; k++) {
            char where[40], onb[40], offb[40];
            entry_where(&c->e[k], where, sizeof(where));
            item(a, &n, ACT_ITEM0 + k, "%s  %d-bit  ON=%s  OFF=%s", where, c->e[k].width * 8, fv(a, onb, sizeof(onb), c->e[k].on, c->e[k].width),
                 fv(a, offb, sizeof(offb), c->e[k].off, c->e[k].width));
        }
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Cheat addresses", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act >= ACT_ITEM0) entry_menu(a, idx, act - ACT_ITEM0);
    }
}

static void edit_cheat(cs_app *a, int idx)
{
    int cur = 0;
    for (;;) {
        if (idx >= a->db.n) return;
        cs_cheat *c = &a->db.cheat[idx];
        snprintf(a->hdr, HDR_MAX, "%s\nState: %s   Addresses: %d of %d", c->name, c->enabled ? "ON" : "off", c->n, CS_MAX_ENTRIES);
        int n = 0;
        item(a, &n, ACT_C_RENAME, "Rename");
        item(a, &n, ACT_C_ENTRIES, "Addresses (%d)...", c->n);
        item(a, &n, ACT_C_ADD, "Add an address (type it)");
        item(a, &n, ACT_C_DELETE, "Delete this cheat");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Edit cheat", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        char name[CS_NAME_MAX];
        switch (act) {
        case ACT_C_RENAME:
            if (ask_text(a, "New name", c->name, name, sizeof(name))) break;
            cs_db_rename(&a->db, idx, name);
            changed(a);
            break;
        case ACT_C_ENTRIES: entries_menu(a, idx); break;
        case ACT_C_ADD: manual_entry(a, idx); break;
        case ACT_C_DELETE:
            if (!yes(a, "Delete the cheat \"%s\"?", c->name)) break;
            cs_db_delete(&a->db, idx);
            changed(a);
            return;
        default: break;
        }
    }
}

static void edit_cheat_pick(cs_app *a)
{
    int cur = 0;
    for (;;) {
        snprintf(a->hdr, HDR_MAX, "Which cheat do you want to edit?");
        int n = 0;
        for (int i = 0; i < a->db.n && n < MENU_MAX - 2; i++) item(a, &n, ACT_ITEM0 + i, "%s", a->db.cheat[i].name);
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Edit a cheat", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act >= ACT_ITEM0) edit_cheat(a, act - ACT_ITEM0);
        if (a->db.n == 0) return;
    }
}

static void new_manual_cheat(cs_app *a)
{
    char name[CS_NAME_MAX];
    if (ask_text(a, "Name of the new cheat", "New cheat", name, sizeof(name))) return;
    int idx = cs_db_add(&a->db, name);
    if (idx < 0) {
        say(a, "The cheat list is full (%d cheats). Delete one first.", CS_MAX_CHEATS);
        return;
    }
    if (!manual_entry(a, idx)) cs_db_delete(&a->db, idx); /* nothing was added: do not keep an empty cheat */
    changed(a);
}

static void cheat_list_menu(cs_app *a)
{
    int cur = 0;
    for (;;) {
        int n = 0, on = 0;
        for (int i = 0; i < a->db.n; i++) {
            const cs_cheat *c = &a->db.cheat[i];
            if (c->enabled) on++;
            item(a, &n, ACT_ITEM0 + i, "%s %s", c->enabled ? "[ON ]" : "[off]", c->name);
        }
        if (a->db.n > 0) item(a, &n, ACT_C_EDIT, "Edit, rename or delete a cheat...");
        item(a, &n, ACT_C_NEW, "New cheat (type an address)");
        item(a, &n, ACT_BACK, "Back");
        if (a->db.n == 0)
            snprintf(a->hdr, HDR_MAX, "No cheats yet. Use Search Cheat to find one.");
        else
            snprintf(a->hdr, HDR_MAX, "%d cheats, %d on.\nSelect a cheat to turn it ON or off.%s", a->db.n, on,
                     (!a->db.armed && on) ? "\nSaved cheats start a few seconds after the game starts." : "");
        int act = pick(a, "Cheat List", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act == ACT_C_EDIT)
            edit_cheat_pick(a);
        else if (act == ACT_C_NEW)
            new_manual_cheat(a);
        else if (act >= ACT_ITEM0 && act - ACT_ITEM0 < a->db.n) {
            int idx = act - ACT_ITEM0;
            bool want = !a->db.cheat[idx].enabled;
            if (want && a->db.cheat[idx].n == 0) {
                say(a, "This cheat has no addresses yet. Open Edit and add one.");
                continue;
            }
            int rc = cs_db_set_enabled(&a->db, &a->mem, idx, want);
            if (rc != CS_OK) say(a, "Turned %s, but some values could not be written: %s", want ? "ON" : "off", cs_strerror(rc));
            changed(a);
        }
    }
}

/* ------------------------------------------------------------------ */
/* frozen values                                                       */
/* ------------------------------------------------------------------ */
static void frozen_menu(cs_app *a)
{
    int cur = 0;
    for (;;) {
        int cnt = cs_freezer_count(&a->fz);
        int n = 0;
        for (int i = 0; i < cnt && n < MENU_MAX - 3; i++) {
            const cs_freeze *f = cs_freeze_get(&a->fz, i);
            if (!f) break;
            uint32_t now;
            char fb[40], nb[40];
            fv(a, fb, sizeof(fb), f->value, f->width);
            if (cs_peek(&a->mem, f->addr, f->width, &now) == CS_OK)
                fv(a, nb, sizeof(nb), now, f->width);
            else
                copy_str(nb, sizeof(nb), "??");
            item(a, &n, ACT_ITEM0 + i, "0x%llX  %d-bit  held at %s  (now %s)", (ull)f->addr, f->width * 8, fb, nb);
        }
        if (cnt > 0) item(a, &n, ACT_F_CLEAR, "Unfreeze all");
        item(a, &n, ACT_BACK, "Back");
        if (cnt == 0)
            snprintf(a->hdr, HDR_MAX, "Nothing is frozen.\nFreeze an address from the search results.");
        else
            snprintf(a->hdr, HDR_MAX, "%d frozen. These are put back every moment while the game runs.", cnt);
        int act = pick(a, "Frozen Values", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act == ACT_F_CLEAR) {
            if (yes(a, "Unfreeze everything?")) cs_freeze_clear(&a->fz);
        } else if (act >= ACT_ITEM0) {
            const cs_freeze *f = cs_freeze_get(&a->fz, act - ACT_ITEM0);
            if (f) address_menu(a, f->addr, f->width);
        }
    }
}

/* ------------------------------------------------------------------ */
/* save and export                                                     */
/* ------------------------------------------------------------------ */
static void export_json(cs_app *a)
{
    int ex = 0, sk = 0, ad = 0;
    if (a->db.n == 0) {
        say(a, "There are no cheats to export yet.");
        return;
    }
    ensure_dirs(a);
    int rc = cs_export_json(&a->db, a->game.game_name, a->game.process, a->json_path, &ex, &sk, &ad);
    if (rc == CS_ERR_NOTFOUND) {
        say(a, "Nothing can be exported. GoldHEN's cheat menu needs addresses that are inside the game program, "
               "and these cheats point at other memory (%d cheat(s)).",
            sk);
        return;
    }
    if (rc == CS_ERR_PARSE || rc == CS_ERR_RANGE) {
        say(a, "GoldHEN's cheat file for this game could not be read, so I left it alone.\nFile: %s", a->json_path);
        return;
    }
    if (rc != CS_OK) {
        say(a, "Export failed: %s\nFile: %s", cs_strerror(rc), a->json_path);
        return;
    }
    char extra[200] = "";
    if (sk > 0) snprintf(extra, sizeof(extra), "\n%d cheat(s) were left out because their addresses are not inside the game program.", sk);
    if (ad == 0)
        say(a, "Already up to date: %d cheat(s) are in GoldHEN's cheat file.%s", ex, extra);
    else
        say(a, "Added %d cheat(s) to GoldHEN's cheat file.\nOpen GoldHEN's cheat menu (hold the Share button) to use them. "
               "If they are not listed, restart the game so GoldHEN reads the file again.%s",
            ad, extra);
}

static void save_export_menu(cs_app *a)
{
    int cur = 0;
    for (;;) {
        snprintf(a->hdr, HDR_MAX, "Autosave is %s.\n%s", a->cfg.autosave ? "on" : "off", a->db.dirty ? "There are unsaved changes." : "Everything is saved.");
        int n = 0;
        item(a, &n, ACT_X_SAVE, "Save cheats now");
        item(a, &n, ACT_X_EXPORT, "Export to GoldHEN cheat menu");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Save and Export", n, &cur);
        if (act < 0 || act == ACT_BACK) return;
        if (act == ACT_X_SAVE) {
            int rc = save_now(a);
            if (rc == CS_OK)
                say(a, "Saved %d cheat(s).", a->db.n);
            else
                say(a, "Could not save: %s\nFile: %s", cs_strerror(rc), a->path);
        } else if (act == ACT_X_EXPORT) {
            export_json(a);
        }
    }
}

/* ------------------------------------------------------------------ */
/* settings                                                            */
/* ------------------------------------------------------------------ */
/* -1 cancelled, 0 empty, 1 got a value */
static int ask_range_addr(cs_app *a, const char *title, uint64_t *out)
{
    char text[40];
    for (;;) {
        text[0] = 0;
        if (a->ui.input(a->ui.ctx, title, "", text, sizeof(text), false) != 0) return -1;
        bool blank = true;
        for (const char *p = text; *p; p++)
            if (*p != ' ') blank = false;
        if (blank) return 0;
        if (cs_parse_addr(text, out) == CS_OK) return 1;
        say(a, "That is not a valid hex address.");
    }
}

static void settings_menu(cs_app *a)
{
    int cur = 0;
    for (;;) {
        char range[64];
        if (a->opt.range_lo == 0 && a->opt.range_hi == 0)
            copy_str(range, sizeof(range), "whole game");
        else
            snprintf(range, sizeof(range), "0x%llX - 0x%llX", (ull)a->opt.range_lo, (ull)a->opt.range_hi);
        snprintf(a->hdr, HDR_MAX, "These settings last until the game closes.\nTo keep them, edit cheat_search.ini.");
        int n = 0;
        item(a, &n, ACT_S_WIDTH, "Value size: %d-bit", a->opt.width * 8);
        item(a, &n, ACT_S_BASE, "Numbers: %s", a->cfg.hex_input ? "Hexadecimal" : "Decimal");
        item(a, &n, ACT_S_SIGNED, "Signed compare: %s", a->opt.is_signed ? "Yes" : "No");
        item(a, &n, ACT_S_ALIGNED, "Aligned search: %s", a->opt.aligned ? "Yes" : "No");
        item(a, &n, ACT_S_RANGE, "Search range: %s", range);
        item(a, &n, ACT_S_AUTOSAVE, "Autosave: %s", a->cfg.autosave ? "On" : "Off");
        item(a, &n, ACT_S_PAUSE, "Pause game while menu is open: %s", a->cfg.pause_game ? "Yes" : "No");
        item(a, &n, ACT_BACK, "Back");
        int act = pick(a, "Settings", n, &cur);
        if (act < 0 || act == ACT_BACK) return;

        bool search_setting = act == ACT_S_WIDTH || act == ACT_S_SIGNED || act == ACT_S_ALIGNED || act == ACT_S_RANGE;
        if (search_setting && cs_active(a->sess)) {
            say(a, "A search is in progress. Open Search Cheat and pick Start a new search first.");
            continue;
        }
        switch (act) {
        case ACT_S_WIDTH:
            a->opt.width = a->opt.width == 1 ? 2 : (a->opt.width == 2 ? 4 : 1);
            apply_options(a);
            break;
        case ACT_S_BASE: a->cfg.hex_input = !a->cfg.hex_input; break;
        case ACT_S_SIGNED:
            a->opt.is_signed = !a->opt.is_signed;
            apply_options(a);
            break;
        case ACT_S_ALIGNED:
            a->opt.aligned = !a->opt.aligned;
            apply_options(a);
            break;
        case ACT_S_RANGE: {
            uint64_t lo = 0, hi = 0;
            int r1 = ask_range_addr(a, "Search from address (hex, empty = from the start)", &lo);
            if (r1 < 0) break;
            if (r1 == 0) lo = 0;
            int r2 = ask_range_addr(a, "Search up to address (hex, empty = to the end)", &hi);
            if (r2 < 0) break;
            if (r2 == 0) hi = 0;
            if (hi != 0 && hi <= lo) {
                say(a, "The end address must be larger than the start address.");
                break;
            }
            a->opt.range_lo = lo;
            a->opt.range_hi = hi;
            apply_options(a);
            break;
        }
        case ACT_S_AUTOSAVE:
            a->cfg.autosave = !a->cfg.autosave;
            changed(a);
            break;
        case ACT_S_PAUSE: a->cfg.pause_game = !a->cfg.pause_game; break;
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* main menu                                                           */
/* ------------------------------------------------------------------ */
static void leave(cs_app *a)
{
    if (!a->db.dirty) return;
    if (a->cfg.autosave || yes(a, "Save your cheats before closing?")) {
        int rc = save_now(a);
        if (rc != CS_OK) say(a, "Could not save your cheats: %s", cs_strerror(rc));
    }
}

void cs_app_run(cs_app *a)
{
    if (!a) return;
    int cur = 0;
    for (;;) {
        int on = 0;
        for (int i = 0; i < a->db.n; i++)
            if (a->db.cheat[i].enabled) on++;
        const char *name = a->game.game_name[0] ? a->game.game_name : a->game.titleid;
        snprintf(a->hdr, HDR_MAX, "%s  (%s %s)\nCheats: %d (%d on)   Frozen: %d   Results: %llu", name, a->game.titleid, a->game.version, a->db.n, on,
                 cs_freezer_count(&a->fz), (ull)cs_count(a->sess));
        int n = 0;
        item(a, &n, ACT_SEARCH, "Search Cheat");
        item(a, &n, ACT_CHEATS, "Cheat List");
        item(a, &n, ACT_FROZEN, "Frozen Values");
        item(a, &n, ACT_HEX, "Memory Viewer / Hex Editor");
        item(a, &n, ACT_SAVE_EXPORT, "Save and Export");
        item(a, &n, ACT_SETTINGS, "Settings");
        item(a, &n, ACT_CLOSE, "Close Menu (resume game)");
        int act = pick(a, "Cheat Search", n, &cur);
        if (act < 0 || act == ACT_CLOSE) break;
        switch (act) {
        case ACT_SEARCH: search_menu(a); break;
        case ACT_CHEATS: cheat_list_menu(a); break;
        case ACT_FROZEN: frozen_menu(a); break;
        case ACT_HEX: {
            uint64_t addr;
            if (ask_addr(a, "Go to address (hex)", a->hex_addr, &addr) == 0) hex_menu(a, addr);
            break;
        }
        case ACT_SAVE_EXPORT: save_export_menu(a); break;
        case ACT_SETTINGS: settings_menu(a); break;
        default: break;
        }
    }
    leave(a);
}
