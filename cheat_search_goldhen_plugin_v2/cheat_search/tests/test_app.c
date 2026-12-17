/*
 * End to end tests of the menus. A script plays the user (see harness.h); the
 * game is a fake memory with a "game program" (module) and a "heap".
 */
#include "harness.h"

#include <sys/stat.h>
#include <unistd.h>

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define HEAP 0x2000000ull

static char g_tmp[64];
static char g_out[200];

/* ------------------------------------------------------------------ */
/* the world                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    fmem *m;
    cs_mem_ops ops;
    script sc;
    cs_app *app;
    cs_config cfg;
    cs_game game;
    uint64_t base;
    char name[40];
} env;

static env *g_env; /* the script callbacks reach the world through this */

static int test_mkdirs(const char *path)
{
    char buf[300];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(buf, 0777);
            *p = '/';
        }
    }
    return mkdir(buf, 0777);
}

static void populate(fmem *m, uint64_t base)
{
    fm_put(m, base + 0x100, 4, 100);   /* the real health */
    fm_put(m, base + 0x400, 4, 100);   /* look-alikes */
    fm_put(m, HEAP + 0x800, 4, 100);
    fm_put(m, HEAP + 0x900, 4, 100);
    fm_put(m, base + 0x200, 4, 5);
    fm_put(m, base + 0x210, 4, 9);
    fm_put(m, base + 0x300, 4, 4242);
    fm_put(m, HEAP + 0x10, 4, 7777);
}

static void env_init(env *e, const char *name, const step *steps, int n, uint64_t base, void (*tune)(cs_config *))
{
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->base = base;
    e->m = fm_new();
    fm_add(e->m, base, 0x10000, CS_REG_R | CS_REG_W);
    fm_add(e->m, HEAP, 0x10000, CS_REG_R | CS_REG_W);
    populate(e->m, base);
    e->ops = fm_ops(e->m);
    script_init(&e->sc, name, steps, n);
    cs_ui_ops ui = script_ui(&e->sc);

    cs_config_defaults(&e->cfg);
    if (tune) tune(&e->cfg);
    memset(&e->game, 0, sizeof(e->game));
    snprintf(e->game.titleid, sizeof(e->game.titleid), "CUSA00001");
    snprintf(e->game.version, sizeof(e->game.version), "01.00");
    snprintf(e->game.game_name, sizeof(e->game.game_name), "Test Game");
    snprintf(e->game.process, sizeof(e->game.process), "eboot.bin");
    e->game.module_base = base;
    e->game.module_size = 0x10000;
    snprintf(e->game.data_dir, sizeof(e->game.data_dir), "%s/%s/data", g_tmp, name);
    snprintf(e->game.json_dir, sizeof(e->game.json_dir), "%s/%s/json", g_tmp, name);
    e->game.mkdirs = test_mkdirs;
    e->app = cs_app_new(&e->ops, &ui, &e->game, &e->cfg);
    CHECK(e->app != NULL);
    g_env = e;
}

static void env_run(env *e)
{
    g_env = e;
    cs_app_run(e->app);
    CHECK(script_done(&e->sc));
    if (!script_done(&e->sc))
        printf("   (scenario '%s' stopped at step %d of %d)\n", e->name, e->sc.pos, e->sc.n);
}

static void env_free(env *e)
{
    cs_app_free(e->app);
    fm_free(e->m);
}

static void copy_to_out(const char *src, const char *name)
{
    FILE *f = fopen(src, "rb");
    if (!f) return;
    char buf[65536];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    char p[300];
    snprintf(p, sizeof(p), "%s/%s", g_out, name);
    FILE *o = fopen(p, "wb");
    if (o) {
        fwrite(buf, 1, n, o);
        fclose(o);
    }
}

static bool file_has(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}

/* ---- things the "game" does while the menu is closed ---- */
static void game_hurt(void *u)
{
    (void)u;
    fm_put(g_env->m, g_env->base + 0x100, 4, 85);
}

static void game_changes_ab(void *u)
{
    (void)u;
    fm_put(g_env->m, g_env->base + 0x200, 4, 6); /* up */
    fm_put(g_env->m, g_env->base + 0x210, 4, 3); /* down */
}

static void game_resets_value(void *u)
{
    (void)u;
    fm_put(g_env->m, g_env->base + 0x300, 4, 1);
}

typedef struct {
    const char *needle;
} header_check;

static void expect_header(void *u)
{
    const header_check *h = (const header_check *)u;
    g_checks++;
    if (!strstr(g_env->sc.last_header, h->needle)) {
        g_fail++;
        printf("FAIL scenario '%s': header does not contain \"%s\":\n---\n%s\n---\n", g_env->name, h->needle, g_env->sc.last_header);
    }
}

#define HEADER(var, text) static header_check var = {text}

/* ------------------------------------------------------------------ */
/* scenarios                                                           */
/* ------------------------------------------------------------------ */

/* Find the health, make an infinite health cheat, switch it, save, export, restart the game. */
static void scenario_health(void)
{
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("100"), MSG("Found 4 results."),
        DO(game_hurt, NULL),
        MENU("Equal to a value..."), INPUT("85"), MSG("Found 1 result."),
        MENU("View results (1)"),
        MENU("0x400100 = 85"),
        MENU("Add to a cheat"),
        MENU("New cheat..."), INPUT("Infinite HP"), INPUT("999"),
        MSG("Added Game+0x100"),
        CONFIRM("Turn \"Infinite HP\" ON now?", 1),
        MENU("<back>"), /* address */
        MENU("<back>"), /* results */
        MENU("<back>"), /* search */
        MENU("Cheat List"),
        MENU("[ON ] Infinite HP"),
        MENU("[off] Infinite HP"),
        MENU("<back>"),
        MENU("Save and Export"),
        MENU("Export to GoldHEN cheat menu"), MSG("Added 1 cheat(s)"),
        MENU("Export to GoldHEN cheat menu"), MSG("Already up to date"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "health", steps, N(steps), 0x400000, NULL);
    env_run(&e);

    CHECK_INT(fm_get(e.m, 0x400100, 4), 999);
    cs_db *db = cs_app_db(e.app);
    CHECK_INT(db->n, 1);
    CHECK_STR(db->cheat[0].name, "Infinite HP");
    CHECK(db->cheat[0].enabled);
    CHECK_INT(db->cheat[0].n, 1);
    CHECK_INT(db->cheat[0].e[0].mod_off, 0x100);
    CHECK_INT(db->cheat[0].e[0].on, 999);
    CHECK(!db->dirty); /* autosave */

    char path[300], json[300];
    cs_app_path(e.app, path, sizeof(path));
    CHECK(file_has(path, "CHEAT 1 Infinite HP\nE 4 M 100 3E7 3E7\n"));
    snprintf(json, sizeof(json), "%s/CUSA00001_01.00.json", e.game.json_dir);
    CHECK(file_has(json, "\"Infinite HP\""));
    CHECK(file_has(json, "\"offset\": \"100\""));
    CHECK(file_has(json, "\"on\": \"E7030000\""));
    copy_to_out(json, "app_export.json");

    /* the game is started again: the program sits at another address */
    env r;
    static const step none[] = {MENU("<back>")};
    env_init(&r, "health_restart", none, 0, 0x500000, NULL);
    snprintf(r.game.data_dir, sizeof(r.game.data_dir), "%s", e.game.data_dir);
    cs_ui_ops ui = script_ui(&r.sc);
    cs_app_free(r.app);
    r.game.module_base = 0x500000;
    r.app = cs_app_new(&r.ops, &ui, &r.game, &r.cfg);
    CHECK_INT(cs_app_load(r.app), CS_OK);
    db = cs_app_db(r.app);
    CHECK_INT(db->n, 1);
    CHECK(db->cheat[0].enabled);
    fm_put(r.m, 0x500100, 4, 50);
    cs_app_tick(r.app); /* too early: the game is still starting */
    CHECK_INT(fm_get(r.m, 0x500100, 4), 50);
    cs_app_arm(r.app);
    cs_app_tick(r.app);
    CHECK_INT(fm_get(r.m, 0x500100, 4), 999);
    fm_put(r.m, 0x500100, 4, 12); /* the game lowers it, the cheat puts it back */
    cs_app_tick(r.app);
    CHECK_INT(fm_get(r.m, 0x500100, 4), 999);
    env_free(&r);
    env_free(&e);
}

/* A value on the heap can be used now, but is not exported and does not come back on. */
static void scenario_heap(void)
{
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("7777"), MSG("Found 1 result."),
        MENU("View results (1)"),
        MENU("0x2000010 = 7777"),
        MENU("Add to a cheat"),
        MENU("New cheat..."), INPUT("Heap cheat"), INPUT("9999"),
        MSG("not part of the game program"),
        CONFIRM("Turn \"Heap cheat\" ON now?", 1),
        MENU("<back>"), MENU("<back>"), MENU("<back>"),
        MENU("Save and Export"),
        MENU("Export to GoldHEN cheat menu"), MSG("Nothing can be exported"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "heap", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(fm_get(e.m, HEAP + 0x10, 4), 9999);
    cs_db *db = cs_app_db(e.app);
    CHECK_INT(db->cheat[0].e[0].mod_off, -1);
    char json[300];
    snprintf(json, sizeof(json), "%s/CUSA00001_01.00.json", e.game.json_dir);
    CHECK(access(json, F_OK) != 0);

    /* after a restart it comes back switched off */
    static const step none[] = {MENU("<back>")};
    env r;
    env_init(&r, "heap_restart", none, 0, 0x400000, NULL);
    cs_ui_ops ui = script_ui(&r.sc);
    cs_app_free(r.app);
    snprintf(r.game.data_dir, sizeof(r.game.data_dir), "%s", e.game.data_dir);
    r.app = cs_app_new(&r.ops, &ui, &r.game, &r.cfg);
    CHECK_INT(cs_app_load(r.app), CS_OK);
    CHECK(!cs_app_db(r.app)->cheat[0].enabled);
    cs_app_arm(r.app);
    cs_app_tick(r.app);
    CHECK_INT(fm_get(r.m, HEAP + 0x10, 4), 7777); /* nothing was forced */
    env_free(&r);
    env_free(&e);
}

static void scenario_unknown(void)
{
    HEADER(h_changed, "Results: 1");
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - unknown value"), MSG("Game memory saved."),
        DO(game_changes_ab, NULL),
        MENU("Increased"), MSG("Found 1 result."),
        DO(expect_header, &h_changed),
        MENU("View results (1)"),
        MENU("0x400200 = 6"),
        MENU("Change value"), INPUT("50"),
        MENU("<back>"), MENU("<back>"),
        MENU("Start a new search"),
        CONFIRM("Forget", 1),
        MENU("New search - known value"), INPUT("50"), MSG("Found 1 result."),
        MENU("Start a new search"), CONFIRM("Forget", 0),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "unknown", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(fm_get(e.m, 0x400200, 4), 50);
    CHECK(cs_active(cs_app_session(e.app)));
    CHECK_INT(cs_count(cs_app_session(e.app)), 1);
    CHECK(e.sc.progress_calls > 0); /* the progress bar was driven */
    env_free(&e);
}

static void scenario_freeze(void)
{
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("4242"), MSG("Found 1 result."),
        MENU("View results (1)"),
        MENU("0x400300 = 4242"),
        MENU("Freeze at current value"),
        MENU("<back>"), MENU("<back>"), MENU("<back>"),
        DO(game_resets_value, NULL),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "freeze", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    cs_freezer *fz = cs_app_freezer(e.app);
    CHECK_INT(cs_freezer_count(fz), 1);
    CHECK_INT(fm_get(e.m, 0x400300, 4), 1); /* the game changed it while the menu was closed */
    cs_app_tick(e.app);                     /* ... and the freezer puts it back */
    CHECK_INT(fm_get(e.m, 0x400300, 4), 4242);
    env_free(&e);

    static const step steps2[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("4242"), MSG("Found 1 result."),
        MENU("View results (1)"),
        MENU("0x400300 = 4242"),
        MENU("Freeze at a new value"), INPUT("9"),
        MENU("<back>"), MENU("<back>"), MENU("<back>"),
        MENU("Frozen Values"),
        MENU("0x400300  32-bit  held at 9"),
        MENU("Change value"), INPUT("77"),
        MENU("Unfreeze"),
        MENU("<back>"),
        MENU("<back>"),
        MENU("Frozen Values"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env_init(&e, "freeze2", steps2, N(steps2), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(cs_freezer_count(cs_app_freezer(e.app)), 0);
    CHECK_INT(fm_get(e.m, 0x400300, 4), 77);
    env_free(&e);

    static const step steps3[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("4242"), MSG("Found 1 result."),
        MENU("View results (1)"), MENU("0x400300 = 4242"), MENU("Freeze at current value"),
        MENU("<back>"), MENU("<back>"), MENU("<back>"),
        MENU("Frozen Values"),
        MENU("Unfreeze all"), CONFIRM("Unfreeze everything", 0),
        MENU("Unfreeze all"), CONFIRM("Unfreeze everything", 1),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env_init(&e, "freeze3", steps3, N(steps3), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(cs_freezer_count(cs_app_freezer(e.app)), 0);
    env_free(&e);
}

static void scenario_hex(void)
{
    HEADER(h_row, "00400100: 64 00 00 00");
    HEADER(h_edit, "00400100: DE AD BE EF");
    HEADER(h_next, "00400140:");
    static const step steps[] = {
        MENU("Memory Viewer / Hex Editor"), INPUT("400100"),
        DO(expect_header, &h_row),
        MENU("Edit bytes..."), INPUT("400100"), INPUT("DE AD BE EF"), MSG("Wrote 4 byte(s)"),
        DO(expect_header, &h_edit),
        MENU("Next page"),
        DO(expect_header, &h_next),
        MENU("Previous page"),
        MENU("Edit a number..."), INPUT("400100"), MENU("16-bit"), INPUT("513"), MSG("Done."),
        MENU("Edit bytes..."), INPUT("400100"), INPUT("DE AD BE"), MSG("Wrote 3 byte(s)"),
        MENU("Edit bytes..."), INPUT("400100"), INPUT("DE A"), MSG("hex pairs"),
        MENU("Edit bytes..."), INPUT("zzzz"), MSG("not a valid hex address"), CANCEL_INPUT(),
        MENU("Edit bytes..."), INPUT("5"), INPUT("00"), MSG("Could not write"),
        MENU("Go to address..."), INPUT("2000000"),
        MENU("Refresh"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "hex", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(fm_get(e.m, 0x400100, 1), 0xDE);
    CHECK_INT(fm_get(e.m, 0x400101, 1), 0xAD);
    CHECK_INT(fm_get(e.m, 0x400102, 1), 0xBE);
    env_free(&e);
}

static void scenario_cheat_editing(void)
{
    static const step steps[] = {
        MENU("Cheat List"),
        MENU("New cheat (type an address)"), INPUT("Manual HP"), INPUT("400100"), MENU("32-bit"), INPUT("500"),
        MSG("Added Game+0x100"), CONFIRM("Turn \"Manual HP\" ON now?", 0),
        MENU("[off] Manual HP"), /* turn on */
        MENU("Edit, rename or delete a cheat..."),
        MENU("Manual HP"),
        MENU("Rename"), INPUT("Renamed HP"),
        MENU("Addresses (1)..."),
        MENU("Game+0x100  32-bit  ON=500  OFF=500"),
        MENU("Change ON value"), INPUT("750"),
        MENU("Change OFF value"), INPUT("60"),
        MENU("<back>"),
        MENU("<back>"),
        MENU("Add an address (type it)"), INPUT("2000010"), MENU("16-bit"), INPUT("12"),
        MSG("Added 0x2000010"),
        MENU("Addresses (2)..."),
        MENU("0x2000010  16-bit"),
        MENU("Remove this address"), CONFIRM("Remove", 1),
        MENU("<back>"),
        MENU("Delete this cheat"), CONFIRM("Delete the cheat", 0),
        MENU("Delete this cheat"), CONFIRM("Delete the cheat", 1),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "editing", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    cs_db *db = cs_app_db(e.app);
    CHECK_INT(db->n, 0);
    CHECK_INT(fm_get(e.m, 0x400100, 4), 500); /* it was on for a while: the first ON value was written */
    env_free(&e);

    /* editing values of a cheat that stays */
    static const step steps2[] = {
        MENU("Cheat List"),
        MENU("New cheat (type an address)"), INPUT("Manual HP"), INPUT("400100"), MENU("32-bit"), INPUT("500"),
        MSG("Added Game+0x100"), CONFIRM("Turn", 0),
        MENU("Edit, rename or delete a cheat..."),
        MENU("Manual HP"),
        MENU("Addresses (1)..."),
        MENU("Game+0x100"),
        MENU("Change ON value"), INPUT("750"),
        MENU("Change OFF value"), INPUT("60"),
        MENU("<back>"), MENU("<back>"), MENU("<back>"), MENU("<back>"), MENU("<back>"),
        MENU("Close Menu"),
    };
    env_init(&e, "editing2", steps2, N(steps2), 0x400000, NULL);
    env_run(&e);
    db = cs_app_db(e.app);
    CHECK_INT(db->n, 1);
    CHECK_INT(db->cheat[0].e[0].on, 750);
    CHECK_INT(db->cheat[0].e[0].off, 60);
    CHECK(!db->dirty);
    env_free(&e);

    /* a manual cheat that cannot be built leaves nothing behind */
    static const step steps3[] = {
        MENU("Cheat List"),
        MENU("New cheat (type an address)"), INPUT("Nothing"), INPUT("1234"), MENU("32-bit"), MSG("cannot be read"),
        MENU("New cheat (type an address)"), INPUT("Nothing"), CANCEL_INPUT(),
        MENU("New cheat (type an address)"), CANCEL_INPUT(),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env_init(&e, "editing3", steps3, N(steps3), 0x400000, NULL);
    env_run(&e);
    CHECK_INT(cs_app_db(e.app)->n, 0);
    env_free(&e);
}

static void tune_autosave_off(cs_config *c) { c->autosave = false; }

static void scenario_settings(void)
{
    static const step steps[] = {
        MENU("Settings"),
        MENU("Numbers: Decimal"),                       /* -> hexadecimal */
        MENU("Value size: 32-bit"),                     /* -> 8-bit */
        MENU("Signed compare: No"),                     /* -> yes */
        MENU("Aligned search: Yes"),                    /* -> no */
        MENU("Search range: whole game"), INPUT("400000"), INPUT("401000"),
        MENU("Search range: 0x400000 - 0x401000"), INPUT("zz"), MSG("not a valid hex address"), INPUT("401000"), INPUT("400000"),
        MSG("must be larger"),
        MENU("Autosave: Off"),                          /* -> on */
        MENU("Autosave: On"),                           /* -> off */
        MENU("Pause game while menu is open: Yes"),     /* -> no */
        MENU("<back>"),
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("zz"), MSG("not a valid number"), INPUT("1FF"), MSG("does not fit in 8 bits"), INPUT("64"),
        MSG("Found 2 results."),
        MENU("<back>"),
        MENU("Settings"),
        MENU("Value size"), MSG("search is in progress"),
        MENU("<back>"),
        MENU("Cheat List"),
        MENU("New cheat (type an address)"), INPUT("Late"), INPUT("400100"), MENU("8-bit"), INPUT("1F"),
        MSG("Added Game+0x100"), CONFIRM("Turn", 0),
        MENU("<back>"),
        MENU("Close Menu"), CONFIRM("Save your cheats before closing?", 1),
    };
    env e;
    env_init(&e, "settings", steps, N(steps), 0x400000, tune_autosave_off);
    env_run(&e);
    cs_config *cfg = cs_app_config(e.app);
    CHECK(cfg->hex_input);
    CHECK(!cfg->autosave);
    CHECK(!cfg->pause_game);
    char path[300];
    cs_app_path(e.app, path, sizeof(path));
    CHECK(file_has(path, "CHEAT 0 Late\nE 1 M 100 1F 1F\n")); /* saved because the user said yes on closing */
    CHECK(!cs_app_db(e.app)->dirty);
    const cs_options *o = cs_get_options(cs_app_session(e.app));
    CHECK_INT(o->width, 1);
    CHECK(o->is_signed);
    CHECK(!o->aligned);
    CHECK_INT(o->range_lo, 0x400000);
    CHECK_INT(o->range_hi, 0x401000);
    env_free(&e);

    /* closing without saving leaves no file */
    static const step steps2[] = {
        MENU("Cheat List"),
        MENU("New cheat (type an address)"), INPUT("Unsaved"), INPUT("400100"), MENU("32-bit"), INPUT("1"),
        MSG("Added Game+0x100"), CONFIRM("Turn", 0),
        MENU("<back>"),
        MENU("Close Menu"), CONFIRM("Save your cheats before closing?", 0),
    };
    env_init(&e, "settings2", steps2, N(steps2), 0x400000, tune_autosave_off);
    env_run(&e);
    cs_app_path(e.app, path, sizeof(path));
    CHECK(access(path, F_OK) != 0);
    env_free(&e);
}

static void scenario_cancel_and_empty(void)
{
    /* cancel while searching */
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("100"), MSG("Search cancelled."),
        MENU("New search - known value"), INPUT("100"), MSG("Search cancelled."),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "cancel", steps, N(steps), 0x400000, NULL);
    e.sc.cancel_at = 1;
    env_run(&e);
    CHECK(!cs_active(cs_app_session(e.app)));
    env_free(&e);

    /* nothing found clears the search */
    static const step steps2[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("100"), MSG("Found 4 results."),
        MENU("Equal to a value..."), INPUT("5555"), MSG("Nothing found"),
        MENU("New search - known value"), INPUT("31337"), MSG("Nothing found"),
        MENU("New search - unknown value"), MSG("Game memory saved."),
        MENU("Unchanged"), MSG("Found"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env_init(&e, "empty", steps2, N(steps2), 0x400000, NULL);
    env_run(&e);
    env_free(&e);
}

static void tune_few_results(cs_config *c) { c->max_results = 50; }

static void zeros_become_100(void *u)
{
    (void)u;
    for (int i = 0; i < 4; i++) fm_put(g_env->m, g_env->base + 0x800 + (uint64_t)i * 4, 4, 100);
}

static void scenario_too_many(void)
{
    static const step steps[] = {
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("0"), MSG("places match"),
        MENU("View results"), MSG("too many to list"),
        DO(zeros_become_100, NULL),
        MENU("Equal to a value..."), INPUT("100"), MSG("Found 4 results."),
        MENU("View results (4)"),
        MENU("<back>"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "toomany", steps, N(steps), 0x400000, tune_few_results);
    env_run(&e);
    CHECK_INT(cs_count(cs_app_session(e.app)), 4);
    env_free(&e);
}

static void many_values(void *u)
{
    (void)u;
    for (int i = 0; i < 25; i++) fm_put(g_env->m, g_env->base + 0x1000 + (uint64_t)i * 8, 4, 31337);
}

static void scenario_paging(void)
{
    HEADER(h1, "Results 1-10 of 25");
    HEADER(h2, "Results 11-20 of 25");
    HEADER(h3, "Results 21-25 of 25");
    static const step steps[] = {
        DO(many_values, NULL),
        MENU("Search Cheat"),
        MENU("New search - known value"), INPUT("31337"), MSG("Found 25 results."),
        MENU("View results (25)"),
        DO(expect_header, &h1),
        MENU("More results..."),
        DO(expect_header, &h2),
        MENU("More results..."),
        DO(expect_header, &h3),
        MENU("0x4010B0 = 31337"),
        MENU("<back>"),
        MENU("Previous results"),
        DO(expect_header, &h2),
        MENU("<back>"),
        MENU("<back>"),
        MENU("Close Menu"),
    };
    env e;
    env_init(&e, "paging", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    env_free(&e);
}

static void scenario_misc(void)
{
    /* the menu is closed with the back button of the main menu too */
    static const step steps[] = {MENU("<back>")};
    env e;
    env_init(&e, "back_out", steps, N(steps), 0x400000, NULL);
    env_run(&e);
    env_free(&e);

    /* bad construction */
    cs_ui_ops ui;
    memset(&ui, 0, sizeof(ui));
    cs_config cfg;
    cs_config_defaults(&cfg);
    cs_game game;
    memset(&game, 0, sizeof(game));
    fmem *m = fm_new();
    cs_mem_ops ops = fm_ops(m);
    CHECK(cs_app_new(&ops, &ui, &game, &cfg) == NULL);
    CHECK(cs_app_new(NULL, &ui, &game, &cfg) == NULL);
    CHECK_INT(cs_app_load(NULL), CS_ERR_ARG);
    cs_app_tick(NULL);
    cs_app_arm(NULL);
    cs_app_run(NULL);
    cs_app_free(NULL);
    fm_free(m);

    /* out of memory while the app is created: NULL, and nothing is left behind */
    {
        script sc;
        script_init(&sc, "oom_app", NULL, 0);
        cs_ui_ops ui2 = script_ui(&sc);
        cs_game g2;
        memset(&g2, 0, sizeof(g2));
        snprintf(g2.titleid, sizeof(g2.titleid), "CUSA00001");
        snprintf(g2.version, sizeof(g2.version), "01.00");
        snprintf(g2.data_dir, sizeof(g2.data_dir), "%s", g_tmp);
        snprintf(g2.json_dir, sizeof(g2.json_dir), "%s", g_tmp);
        fmem *m2 = fm_new();
        cs_mem_ops ops2 = fm_ops(m2);
        g_al.fail_after = 0;
        CHECK(cs_app_new(&ops2, &ui2, &g2, &cfg) == NULL);
        g_al.fail_after = -1;
        CHECK_INT(g_al.live, 0);
        cs_app *ok = cs_app_new(&ops2, &ui2, &g2, &cfg);
        CHECK(ok != NULL);
        cs_app_free(ok);
        CHECK_INT(g_al.live, 0);
        fm_free(m2);
    }

    /* a cheat file that does not exist is not an error for the plugin to worry about */
    static const step none[] = {MENU("<back>")};
    env_init(&e, "noload", none, 0, 0x400000, NULL);
    CHECK_INT(cs_app_load(e.app), CS_ERR_NOTFOUND);
    env_free(&e);
}

void test_app(void)
{
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/cs_app_XXXXXX");
    if (!mkdtemp(g_tmp)) {
        printf("cannot make a temporary folder\n");
        exit(2);
    }
    const char *o = getenv("CS_TEST_OUT");
    snprintf(g_out, sizeof(g_out), "%s", o && *o ? o : "/tmp/cs_test_out");
    mkdir(g_out, 0777);

    scenario_health();
    scenario_heap();
    scenario_unknown();
    scenario_freeze();
    scenario_hex();
    scenario_cheat_editing();
    scenario_settings();
    scenario_cancel_and_empty();
    scenario_too_many();
    scenario_paging();
    scenario_misc();
}
