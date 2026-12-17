/*
 * cs_core.h - platform independent cheat search engine
 *
 * This is the part of the "Cheat Search" plugin that does not depend on the
 * PS4. It can be built and tested on any computer (see tests/).
 *
 * Contents
 *   1. error codes
 *   2. values (8/16/32 bit, decimal/hex parsing and printing)
 *   3. memory backend interface (the plugin gives the engine one of these)
 *   4. search session (known/unknown value, equal/increased/decreased/
 *      changed/unchanged, repeated narrowing)
 *   5. hex viewer helpers
 *   6. freeze list, cheat list, save/load, GoldHEN .json export
 *   7. settings file and controller combo
 *   8. menu application (runs on top of an abstract user interface)
 *
 * License: MIT
 */
#ifndef CS_CORE_H
#define CS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* 1. error codes                                                      */
/* ------------------------------------------------------------------ */
enum {
    CS_OK = 0,
    CS_ERR_ARG = -1,       /* bad argument                                   */
    CS_ERR_NOMEM = -2,     /* out of memory                                  */
    CS_ERR_TOO_MANY = -3,  /* more matches than can be kept                  */
    CS_ERR_TOO_BIG = -4,   /* memory to snapshot is bigger than the limit    */
    CS_ERR_STATE = -5,     /* not allowed in the current state               */
    CS_ERR_MEM = -6,       /* game memory could not be read or written       */
    CS_ERR_RANGE = -7,     /* number does not fit / bad range                */
    CS_ERR_IO = -8,        /* file error                                     */
    CS_ERR_PARSE = -9,     /* could not understand the text                  */
    CS_ERR_FULL = -10,     /* a fixed size list is full                      */
    CS_ERR_CANCEL = -11,   /* cancelled by the user                          */
    CS_ERR_NOTFOUND = -12  /* no such item                                   */
};

const char *cs_strerror(int err);

/* ------------------------------------------------------------------ */
/* 2. values                                                           */
/* ------------------------------------------------------------------ */

/* Widths are given in bytes: 1, 2 or 4. Memory is little endian (x86-64). */

static inline bool cs_width_ok(int w) { return w == 1 || w == 2 || w == 4; }

static inline uint32_t cs_mask(int w)
{
    return w == 1 ? 0xFFu : (w == 2 ? 0xFFFFu : 0xFFFFFFFFu);
}

static inline uint32_t cs_load(const uint8_t *p, int w)
{
    uint32_t v = p[0];
    if (w >= 2) v |= (uint32_t)p[1] << 8;
    if (w >= 4) v |= (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return v;
}

static inline void cs_store(uint8_t *p, int w, uint32_t v)
{
    p[0] = (uint8_t)v;
    if (w >= 2) p[1] = (uint8_t)(v >> 8);
    if (w >= 4) {
        p[2] = (uint8_t)(v >> 16);
        p[3] = (uint8_t)(v >> 24);
    }
}

/* Sign extend a w byte value. */
static inline int64_t cs_sext(uint32_t v, int w)
{
    if (w == 1) return (int8_t)(uint8_t)v;
    if (w == 2) return (int16_t)(uint16_t)v;
    return (int32_t)v;
}

/*
 * Parse a number typed by the user.
 *   hex == false: decimal ("123", "-5", "+7"). A "0x" prefix is still taken as hex.
 *   hex == true : hexadecimal with or without "0x".
 * The result is the bit pattern that is stored in memory (negative decimal
 * numbers become two's complement). Returns CS_OK, CS_ERR_PARSE or
 * CS_ERR_RANGE (does not fit in w bytes).
 */
int cs_parse_value(const char *s, bool hex, int w, uint32_t *out);

/* Parse a hex address ("0x2345678", "2345678"). Up to 16 digits. */
int cs_parse_addr(const char *s, uint64_t *out);

/* Parse a hex byte string ("DE AD BE EF" or "DEADBEEF"). */
int cs_parse_bytes(const char *s, uint8_t *out, size_t cap, size_t *n);

/* Print a value the way the user wants to see it. */
void cs_format_value(char *buf, size_t cap, uint32_t v, int w, bool hex, bool is_signed);

/* Print the w bytes of a value in memory order as hex ("3F420F00"). */
void cs_format_le_bytes(char *buf, size_t cap, uint32_t v, int w);

/* ------------------------------------------------------------------ */
/* 3. memory backend                                                   */
/* ------------------------------------------------------------------ */

#define CS_REG_R 1u
#define CS_REG_W 2u
#define CS_REG_X 4u

typedef struct {
    uint64_t base;
    uint64_t size;
    uint32_t flags; /* CS_REG_* */
} cs_region;

/*
 * The plugin (or a test) provides these functions.
 *
 *   next_region  Return the first region that ends after addr (it may start
 *                before addr). Only regions that are worth scanning are
 *                returned. Return 0 on success, non-zero when there is none.
 *   read/write   Access game memory. Return 0 only if all len bytes were
 *                accessed. They must never crash, whatever the address.
 *   begin/end    Optional. Called around a scan so the backend can refresh a
 *                cached copy of the memory map.
 */
typedef struct cs_mem_ops {
    void *ctx;
    int (*next_region)(void *ctx, uint64_t addr, cs_region *out);
    int (*read)(void *ctx, uint64_t addr, void *dst, size_t len);
    int (*write)(void *ctx, uint64_t addr, const void *src, size_t len);
    void (*begin)(void *ctx);
    void (*end)(void *ctx);
} cs_mem_ops;

int cs_peek(const cs_mem_ops *m, uint64_t addr, int w, uint32_t *out);
int cs_poke(const cs_mem_ops *m, uint64_t addr, int w, uint32_t v);

/*
 * Where the engine keeps its big buffers (scan copy, result list, snapshots).
 *
 * On a game console the engine runs inside the game, so a buffer from malloc
 * is part of the memory that is being searched. The engine would find its own
 * copies of the value and report them as hits. The plugin therefore gives the
 * engine an allocator whose memory it can leave out of the search.
 *
 *   alloc    return n bytes (any content) or NULL when out of memory
 *   release  give back a block; n is the size that was given to alloc
 *
 * cs_set_allocator(NULL) goes back to malloc/free. Call it once, before any
 * session or app is created, and never while blocks are still in use.
 */
typedef struct cs_allocator {
    void *(*alloc)(size_t n);
    void (*release)(void *p, size_t n);
} cs_allocator;

void cs_set_allocator(const cs_allocator *a);

/* ------------------------------------------------------------------ */
/* 4. search session                                                   */
/* ------------------------------------------------------------------ */

typedef enum {
    CS_CMP_EQ = 0,    /* equal to a typed value                       */
    CS_CMP_INC,       /* larger than at the previous search           */
    CS_CMP_DEC,       /* smaller than at the previous search          */
    CS_CMP_CHANGED,   /* different from the previous search           */
    CS_CMP_UNCHANGED  /* same as at the previous search               */
} cs_cmp;

typedef struct {
    int width;            /* 1, 2 or 4 bytes                                  */
    bool is_signed;       /* Increased/Decreased compare as signed numbers    */
    bool aligned;         /* only addresses that are a multiple of the width  */
    uint64_t range_lo;    /* first address to look at (0 = from the start)    */
    uint64_t range_hi;    /* end address, exclusive (0 = to the end)          */
    size_t max_results;   /* length of the result list                        */
    size_t max_snapshot;  /* bytes of memory that may be copied               */
} cs_options;

typedef struct {
    uint64_t addr;
    uint32_t prev;  /* value at the last search */
    uint32_t pad_;
} cs_hit;

typedef struct cs_session cs_session;

/* Return non-zero to cancel the search. */
typedef int (*cs_progress_fn)(void *user, uint64_t done, uint64_t total);

cs_options cs_default_options(void);
cs_session *cs_new(const cs_mem_ops *ops);
void cs_free(cs_session *s);
void cs_set_progress(cs_session *s, cs_progress_fn fn, void *user);

int cs_set_options(cs_session *s, const cs_options *o); /* only when no search is active */
const cs_options *cs_get_options(const cs_session *s);

bool cs_active(const cs_session *s);   /* a first search has been done        */
void cs_reset(cs_session *s);          /* forget all results                  */
uint64_t cs_count(const cs_session *s);
bool cs_have_list(const cs_session *s);/* results can be listed one by one    */

int cs_first_scan_value(cs_session *s, uint32_t value); /* known value        */
int cs_first_scan_unknown(cs_session *s);               /* unknown value      */
int cs_next_scan(cs_session *s, cs_cmp cmp, uint32_t value);
int cs_result(const cs_session *s, size_t index, cs_hit *out);

/* ------------------------------------------------------------------ */
/* 5. hex viewer helpers                                               */
/* ------------------------------------------------------------------ */

#define CS_HEX_COLS 8

/* Read n bytes; ok[i] is 1 where the byte could be read. Returns how many. */
size_t cs_hex_read(const cs_mem_ops *m, uint64_t addr, uint8_t *buf, uint8_t *ok, size_t n);

/* "12345678: DE AD .. 00  |..a.....|"  (n <= CS_HEX_COLS, address has at least 8 digits) */
void cs_hex_row(char *out, size_t cap, uint64_t addr, const uint8_t *b, const uint8_t *ok, int n);

/* ------------------------------------------------------------------ */
/* 6. freeze list, cheat list, files                                   */
/* ------------------------------------------------------------------ */

#define CS_NAME_MAX 48
#define CS_MAX_FREEZE 32
#define CS_MAX_CHEATS 64
#define CS_MAX_ENTRIES 8

typedef struct {
    uint64_t addr;
    uint32_t value;
    uint8_t width;
    bool used;
} cs_freeze;

typedef struct {
    cs_freeze item[CS_MAX_FREEZE];
} cs_freezer;

void cs_freezer_init(cs_freezer *f);
int cs_freezer_count(const cs_freezer *f);
int cs_freeze_add(cs_freezer *f, uint64_t addr, int w, uint32_t value); /* adds or updates */
int cs_freeze_remove(cs_freezer *f, uint64_t addr);
void cs_freeze_clear(cs_freezer *f);
const cs_freeze *cs_freeze_get(const cs_freezer *f, int index); /* index among used items */
void cs_freeze_tick(const cs_freezer *f, const cs_mem_ops *m);

typedef struct {
    uint64_t addr;    /* address in the running game (valid when mod_off < 0)  */
    int64_t mod_off;  /* offset from the game's main module, or -1 if not in it */
    uint32_t on;      /* value written while the cheat is on                   */
    uint32_t off;     /* value restored when the cheat is turned off           */
    uint8_t width;
} cs_entry;

typedef struct {
    char name[CS_NAME_MAX];
    bool enabled;
    int n;
    cs_entry e[CS_MAX_ENTRIES];
} cs_cheat;

typedef struct {
    char titleid[16];
    char version[8];
    uint64_t module_base;
    uint64_t module_size;
    int n;
    cs_cheat cheat[CS_MAX_CHEATS];
    bool dirty;
    bool armed; /* enabled cheats are only written while armed */
} cs_db;

void cs_db_init(cs_db *db, const char *titleid, const char *version, uint64_t module_base, uint64_t module_size);
void cs_sanitize_name(char *dst, size_t cap, const char *src);
uint64_t cs_entry_addr(const cs_db *db, const cs_entry *e); /* resolves module offsets */

int cs_db_add(cs_db *db, const char *name);                       /* returns the index */
int cs_db_rename(cs_db *db, int idx, const char *name);
int cs_db_delete(cs_db *db, int idx);
int cs_db_add_entry(cs_db *db, int idx, uint64_t addr, int w, uint32_t on, uint32_t off);
int cs_db_remove_entry(cs_db *db, int idx, int entry);
int cs_db_set_on_value(cs_db *db, int idx, int entry, uint32_t on);
int cs_db_set_enabled(cs_db *db, const cs_mem_ops *m, int idx, bool enabled);
void cs_db_tick(cs_db *db, const cs_mem_ops *m);  /* keeps enabled cheats applied */

/* Own text format. */
int cs_db_save(const cs_db *db, const char *path);
int cs_db_load(cs_db *db, const char *path);

/*
 * GoldHEN cheat menu format (.json). Only entries inside the game's main
 * module can be exported, because the file stores offsets from the module.
 *   cs_json_build_mods   one text per exportable cheat (a complete "mods" item)
 *   cs_json_merge        insert mods into the text of an existing file
 *   cs_json_new_file     complete new file
 *   cs_export_json       does the whole job on disk (creates or merges)
 */
typedef struct {
    char **text;
    int n;
} cs_json_mods;

int cs_json_build_mods(const cs_db *db, cs_json_mods *out, int *exported, int *skipped);
void cs_json_mods_free(cs_json_mods *m);
int cs_json_merge(const char *text, size_t len, const cs_json_mods *mods, char **out, size_t *out_len, int *added);
int cs_json_new_file(const cs_db *db, const char *game_name, const char *process, const cs_json_mods *mods,
                     char **out, size_t *out_len);
int cs_export_json(const cs_db *db, const char *game_name, const char *process, const char *path,
                   int *exported, int *skipped, int *added);

/* ------------------------------------------------------------------ */
/* 7. settings file and controller combo                               */
/* ------------------------------------------------------------------ */

#define CS_PAD_L3 0x00000002u
#define CS_PAD_R3 0x00000004u
#define CS_PAD_OPTIONS 0x00000008u
#define CS_PAD_UP 0x00000010u
#define CS_PAD_RIGHT 0x00000020u
#define CS_PAD_DOWN 0x00000040u
#define CS_PAD_LEFT 0x00000080u
#define CS_PAD_L2 0x00000100u
#define CS_PAD_R2 0x00000200u
#define CS_PAD_L1 0x00000400u
#define CS_PAD_R1 0x00000800u
#define CS_PAD_TRIANGLE 0x00001000u
#define CS_PAD_CIRCLE 0x00002000u
#define CS_PAD_CROSS 0x00004000u
#define CS_PAD_SQUARE 0x00008000u
#define CS_PAD_TOUCHPAD 0x00100000u

typedef struct {
    uint32_t combo;        /* buttons held together to open the menu            */
    uint32_t hold_ms;      /* ... for this long                                 */
    bool autosave;         /* save the cheat file after every change            */
    bool hex_input;        /* type values in hex by default                     */
    int width;             /* default search width in bytes                     */
    bool is_signed;
    bool aligned;
    uint32_t max_results;
    uint32_t max_snapshot_mb;
    uint32_t apply_delay_s; /* wait before saved cheats are applied after launch */
    bool scan_all;          /* also search memory the game cannot write to      */
    bool pause_game;        /* hold the game still while the menu is open        */
} cs_config;

void cs_config_defaults(cs_config *c);
const char *cs_config_default_text(void); /* a commented settings file holding the defaults */
int cs_config_parse_line(cs_config *c, const char *line);
int cs_config_load(cs_config *c, const char *path);
int cs_parse_combo(const char *s, uint32_t *mask);
void cs_combo_text(char *out, size_t cap, uint32_t mask); /* "Options + Touchpad"; cs_parse_combo reads it back */

typedef struct {
    uint32_t mask;
    uint32_t hold_ms;
    uint64_t since;
    bool holding;
    bool fired;
} cs_combo;

void cs_combo_init(cs_combo *c, uint32_t mask, uint32_t hold_ms);
/* Returns true once each time the combo has been held long enough. */
bool cs_combo_update(cs_combo *c, uint32_t buttons, uint64_t now_ms);

/* ------------------------------------------------------------------ */
/* 8. menu application                                                 */
/* ------------------------------------------------------------------ */

/*
 * The application never talks to the screen or the controller directly. The
 * plugin supplies these functions (system dialogs on the PS4, a script in the
 * tests).
 *
 *   menu     Show a list and let the user pick one. Returns the index, or -1
 *            if the user backed out. *cursor keeps the highlighted line.
 *   input    Ask for text or a number. Returns 0 if the user confirmed.
 *   message  Show a text with an OK button.
 *   confirm  Yes/No question. Returns 1 for yes.
 *   progress_* are optional (may be NULL). progress returns non-zero when the
 *            user pressed cancel.
 */
typedef struct cs_ui_ops {
    void *ctx;
    int (*menu)(void *ctx, const char *title, const char *header, const char *const *items, int n, int *cursor);
    int (*input)(void *ctx, const char *title, const char *initial, char *out, size_t cap, bool numeric);
    void (*message)(void *ctx, const char *text);
    int (*confirm)(void *ctx, const char *text);
    void (*progress_begin)(void *ctx, const char *text);
    int (*progress)(void *ctx, int percent);
    void (*progress_end)(void *ctx);
} cs_ui_ops;

typedef struct {
    char titleid[16];
    char version[8];
    char game_name[64];
    char process[32];   /* name of the game's main module, e.g. "eboot.bin" */
    uint64_t module_base;
    uint64_t module_size;
    char data_dir[160]; /* where our own files go   */
    char json_dir[160]; /* GoldHEN cheat menu folder */
    int (*mkdirs)(const char *dir); /* optional: create a folder (and parents) */
} cs_game;

typedef struct cs_app cs_app;

cs_app *cs_app_new(const cs_mem_ops *mem, const cs_ui_ops *ui, const cs_game *game, const cs_config *cfg);
void cs_app_free(cs_app *a);
int cs_app_load(cs_app *a);   /* read the saved cheat file for this game */
void cs_app_arm(cs_app *a);   /* start applying cheats that are saved as ON */
void cs_app_tick(cs_app *a);  /* call about 60 times a second            */
void cs_app_run(cs_app *a);   /* show the main menu until the user closes it */
void cs_app_path(const cs_app *a, char *out, size_t cap); /* path of the cheat file */

/* access for the plugin and for tests */
cs_config *cs_app_config(cs_app *a); /* settings changed in the menu show up here */
cs_session *cs_app_session(cs_app *a);
cs_db *cs_app_db(cs_app *a);
cs_freezer *cs_app_freezer(cs_app *a);

#ifdef __cplusplus
}
#endif

#endif /* CS_CORE_H */
