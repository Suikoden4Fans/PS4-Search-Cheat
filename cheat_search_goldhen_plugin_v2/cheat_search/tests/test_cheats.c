/*
 * Tests for the freeze list, the cheat list, the cheat file and the GoldHEN
 * .json export. Files written to $CS_TEST_OUT (default /tmp/cs_test_out) are
 * checked afterwards by verify_json.py with a real JSON parser.
 */
#include "harness.h"

#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* file helpers                                                        */
/* ------------------------------------------------------------------ */
static char g_tmp[64];
static char g_out[200];

static void setup_dirs(void)
{
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/cs_test_XXXXXX");
    if (!mkdtemp(g_tmp)) {
        printf("cannot make a temporary folder\n");
        exit(2);
    }
    const char *o = getenv("CS_TEST_OUT");
    snprintf(g_out, sizeof(g_out), "%s", o && *o ? o : "/tmp/cs_test_out");
    mkdir(g_out, 0777);
}

static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        printf("cannot write %s\n", path);
        exit(2);
    }
    if (n) fwrite(data, 1, n, f);
    fclose(f);
}

static char *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, len = 0;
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
    if (n) *n = len;
    return p;
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static void emit(const char *name, const char *text, size_t n)
{
    char p[300];
    snprintf(p, sizeof(p), "%s/%s", g_out, name);
    write_file(p, text, n);
}

/* ------------------------------------------------------------------ */
/* freeze list                                                         */
/* ------------------------------------------------------------------ */
static void test_freezer(void)
{
    fmem *m = fm_new();
    fm_add(m, 0x1000, 0x1000, CS_REG_R | CS_REG_W);
    cs_mem_ops ops = fm_ops(m);
    cs_freezer f;
    cs_freezer_init(&f);
    CHECK_INT(cs_freezer_count(&f), 0);
    CHECK(cs_freeze_get(&f, 0) == NULL);

    CHECK_INT(cs_freeze_add(&f, 0x1010, 4, 999), CS_OK);
    CHECK_INT(cs_freeze_add(&f, 0x1020, 2, 0x12345), CS_OK); /* cut to 16 bit */
    CHECK_INT(cs_freezer_count(&f), 2);
    const cs_freeze *it = cs_freeze_get(&f, 1);
    CHECK(it != NULL);
    if (it) { CHECK_INT(it->addr, 0x1020); CHECK_INT(it->value, 0x2345); CHECK_INT(it->width, 2); }
    CHECK(cs_freeze_get(&f, 2) == NULL);
    CHECK(cs_freeze_get(&f, -1) == NULL);

    CHECK_INT(cs_freeze_add(&f, 0x1010, 4, 5), CS_OK); /* same address: updated */
    CHECK_INT(cs_freezer_count(&f), 2);
    CHECK_INT(cs_freeze_get(&f, 0)->value, 5);

    /* tick puts the value back, and only writes when it must */
    fm_put(m, 0x1010, 4, 77);
    fm_put(m, 0x1020, 2, 0x2345);
    long w0 = m->writes;
    cs_freeze_tick(&f, &ops);
    CHECK_INT(fm_get(m, 0x1010, 4), 5);
    CHECK_INT(m->writes - w0, 1);
    w0 = m->writes;
    cs_freeze_tick(&f, &ops);
    CHECK_INT(m->writes - w0, 0);

    CHECK_INT(cs_freeze_remove(&f, 0x1010), CS_OK);
    CHECK_INT(cs_freeze_remove(&f, 0x1010), CS_ERR_NOTFOUND);
    CHECK_INT(cs_freezer_count(&f), 1);
    CHECK_INT(cs_freeze_get(&f, 0)->addr, 0x1020);
    fm_put(m, 0x1010, 4, 1234);
    cs_freeze_tick(&f, &ops);
    CHECK_INT(fm_get(m, 0x1010, 4), 1234); /* no longer frozen */

    /* full list */
    cs_freeze_clear(&f);
    for (int i = 0; i < CS_MAX_FREEZE; i++) CHECK_INT(cs_freeze_add(&f, 0x1100 + (uint64_t)i * 4, 4, (uint32_t)i), CS_OK);
    CHECK_INT(cs_freeze_add(&f, 0x1800, 4, 1), CS_ERR_FULL);
    CHECK_INT(cs_freeze_add(&f, 0x1100, 4, 42), CS_OK); /* updating still works */
    CHECK_INT(cs_freezer_count(&f), CS_MAX_FREEZE);
    CHECK_INT(cs_freeze_remove(&f, 0x1104), CS_OK);
    CHECK_INT(cs_freeze_add(&f, 0x1800, 4, 1), CS_OK); /* the free slot is used again */
    int seen = 0;
    for (int i = 0; cs_freeze_get(&f, i); i++) seen++;
    CHECK_INT(seen, CS_MAX_FREEZE);

    /* memory that cannot be read or written is skipped quietly */
    cs_freeze_clear(&f);
    cs_freeze_add(&f, 0xDEAD0000, 4, 1);
    cs_freeze_add(&f, 0x1010, 4, 9);
    m->write_fail = 1;
    cs_freeze_tick(&f, &ops);
    m->write_fail = 0;
    cs_freeze_tick(&f, &ops);
    CHECK_INT(fm_get(m, 0x1010, 4), 9);
    cs_freeze_tick(NULL, &ops);
    cs_freeze_tick(&f, NULL);
    CHECK_INT(cs_freeze_add(NULL, 0, 4, 0), CS_ERR_ARG);
    CHECK_INT(cs_freeze_add(&f, 0, 3, 0), CS_ERR_ARG);
    cs_freeze_clear(&f);
    CHECK_INT(cs_freezer_count(&f), 0);
    fm_free(m);
}

/* ------------------------------------------------------------------ */
/* cheat list                                                          */
/* ------------------------------------------------------------------ */
static void test_names(void)
{
    char nm[CS_NAME_MAX];
    cs_sanitize_name(nm, sizeof(nm), "  Infinite\tHP\n  "); CHECK_STR(nm, "InfiniteHP");
    cs_sanitize_name(nm, sizeof(nm), "Max  Money"); CHECK_STR(nm, "Max  Money");
    cs_sanitize_name(nm, sizeof(nm), ""); CHECK_STR(nm, "Cheat");
    cs_sanitize_name(nm, sizeof(nm), "   "); CHECK_STR(nm, "Cheat");
    cs_sanitize_name(nm, sizeof(nm), "\n\r\t"); CHECK_STR(nm, "Cheat");
    cs_sanitize_name(nm, sizeof(nm), NULL); CHECK_STR(nm, "Cheat");
    cs_sanitize_name(nm, sizeof(nm), "Caf\xC3\xA9"); CHECK_STR(nm, "Caf??"); /* only plain characters are kept */
    char big[200];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    cs_sanitize_name(nm, sizeof(nm), big);
    CHECK_INT(strlen(nm), CS_NAME_MAX - 1);
    char one[1];
    cs_sanitize_name(one, sizeof(one), "abc"); CHECK_STR(one, "");
    cs_sanitize_name(NULL, 0, "abc"); /* must not crash */
}

static void test_db_basics(void)
{
    test_names();
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x2000000);
    CHECK_STR(db.titleid, "CUSA00001");
    CHECK_STR(db.version, "01.00");
    CHECK_INT(db.n, 0);
    CHECK(!db.dirty && !db.armed);

    CHECK_INT(cs_db_add(&db, "Infinite HP"), 0);
    CHECK_INT(cs_db_add(&db, "Max Money"), 1);
    CHECK(db.dirty);
    CHECK_INT(cs_db_rename(&db, 0, "Unlimited \"HP\""), CS_OK);
    CHECK_STR(db.cheat[0].name, "Unlimited \"HP\"");
    CHECK_INT(cs_db_rename(&db, 5, "x"), CS_ERR_ARG);
    CHECK_INT(cs_db_rename(&db, -1, "x"), CS_ERR_ARG);

    /* module relative or not */
    int e = cs_db_add_entry(&db, 0, 0x400000 + 0x1EE0898, 4, 999999, 100);
    CHECK_INT(e, 0);
    CHECK_INT(db.cheat[0].e[0].mod_off, 0x1EE0898);
    CHECK_INT(db.cheat[0].e[0].on, 999999);
    CHECK_INT(db.cheat[0].e[0].off, 100);
    CHECK_INT(cs_entry_addr(&db, &db.cheat[0].e[0]), 0x400000 + 0x1EE0898);

    e = cs_db_add_entry(&db, 0, 0x2A0000000ull, 4, 1, 1); /* heap */
    CHECK_INT(e, 1);
    CHECK_INT(db.cheat[0].e[1].mod_off, -1);
    CHECK_INT(cs_entry_addr(&db, &db.cheat[0].e[1]), 0x2A0000000ull);

    CHECK_INT(db.cheat[0].n, 2);
    e = cs_db_add_entry(&db, 1, 0x400000 + 0x2000000 - 4, 4, 1, 1); /* last 4 bytes of the module */
    CHECK_INT(db.cheat[1].e[e].mod_off, 0x2000000 - 4);
    e = cs_db_add_entry(&db, 1, 0x400000 + 0x2000000 - 2, 4, 1, 1); /* sticks out at the end */
    CHECK_INT(db.cheat[1].e[e].mod_off, -1);
    e = cs_db_add_entry(&db, 1, 0x400000 - 4, 4, 1, 1);             /* just below */
    CHECK_INT(db.cheat[1].e[e].mod_off, -1);
    e = cs_db_add_entry(&db, 1, 0x400000, 1, 1, 1);                 /* first byte */
    CHECK_INT(db.cheat[1].e[e].mod_off, 0);

    /* the same address again changes the value instead of adding a line */
    int n_before = db.cheat[1].n;
    e = cs_db_add_entry(&db, 1, 0x400000, 1, 0x1FF, 3);
    CHECK_INT(db.cheat[1].n, n_before);
    CHECK_INT(db.cheat[1].e[e].on, 0xFF); /* cut to the width */

    CHECK_INT(cs_db_set_on_value(&db, 1, e, 0x12345), CS_OK);
    CHECK_INT(db.cheat[1].e[e].on, 0x45);
    CHECK_INT(cs_db_set_on_value(&db, 1, 99, 1), CS_ERR_ARG);
    CHECK_INT(cs_db_set_on_value(&db, 9, 0, 1), CS_ERR_ARG);

    /* fill up the entries */
    int idx = cs_db_add(&db, "Many");
    for (int i = 0; i < CS_MAX_ENTRIES; i++) CHECK_INT(cs_db_add_entry(&db, idx, 0x400100 + (uint64_t)i * 4, 4, 1, 0), i);
    CHECK_INT(cs_db_add_entry(&db, idx, 0x400200, 4, 1, 0), CS_ERR_FULL);
    CHECK_INT(cs_db_add_entry(&db, idx, 0x400100, 4, 5, 0), 0); /* existing address still works when full */
    CHECK_INT(cs_db_remove_entry(&db, idx, 0), CS_OK);
    CHECK_INT(db.cheat[idx].n, CS_MAX_ENTRIES - 1);
    CHECK_INT(db.cheat[idx].e[0].mod_off, 0x104); /* the others moved up */
    CHECK_INT(cs_db_remove_entry(&db, idx, 50), CS_ERR_ARG);
    CHECK_INT(cs_db_add_entry(&db, 99, 0, 4, 0, 0), CS_ERR_ARG);
    CHECK_INT(cs_db_add_entry(&db, idx, 0, 3, 0, 0), CS_ERR_ARG);

    /* deleting keeps the order of the rest */
    int total = db.n;
    CHECK_INT(cs_db_delete(&db, 1), CS_OK);
    CHECK_INT(db.n, total - 1);
    CHECK_STR(db.cheat[0].name, "Unlimited \"HP\"");
    CHECK_STR(db.cheat[1].name, "Many");
    CHECK_INT(cs_db_delete(&db, db.n), CS_ERR_ARG);

    /* the list is limited */
    cs_db big;
    cs_db_init(&big, "CUSA00002", "01.00", 0, 0);
    for (int i = 0; i < CS_MAX_CHEATS; i++) CHECK_INT(cs_db_add(&big, "c"), i);
    CHECK_INT(cs_db_add(&big, "one too many"), CS_ERR_FULL);
    CHECK_INT(big.n, CS_MAX_CHEATS);

    /* unknown module: everything is "absolute" */
    CHECK_INT(cs_db_add_entry(&big, 0, 0x400100, 4, 1, 1), 0);
    CHECK_INT(big.cheat[0].e[0].mod_off, -1);
}

static void test_enable_tick(void)
{
    fmem *m = fm_new();
    fm_add(m, 0x400000, 0x10000, CS_REG_R | CS_REG_W); /* "the game program" */
    fm_add(m, 0x2000000, 0x1000, CS_REG_R | CS_REG_W); /* heap */
    cs_mem_ops ops = fm_ops(m);
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x10000);
    int c = cs_db_add(&db, "HP");
    int d = cs_db_add(&db, "Other");
    cs_db_add_entry(&db, c, 0x400100, 4, 999, 50);
    cs_db_add_entry(&db, c, 0x2000010, 2, 77, 66);
    cs_db_add_entry(&db, d, 0x400200, 1, 9, 8);
    fm_put(m, 0x400100, 4, 10);
    fm_put(m, 0x2000010, 2, 11);
    fm_put(m, 0x400200, 1, 12);
    db.dirty = false;

    /* a cheat that is saved as ON does nothing until the plugin arms the list */
    db.cheat[c].enabled = true;
    cs_db_tick(&db, &ops);
    CHECK_INT(fm_get(m, 0x400100, 4), 10);
    db.armed = true;
    cs_db_tick(&db, &ops);
    CHECK_INT(fm_get(m, 0x400100, 4), 999);
    CHECK_INT(fm_get(m, 0x2000010, 2), 77);
    CHECK_INT(fm_get(m, 0x400200, 1), 12); /* the other cheat is off */

    /* only writes when the game changed the value */
    long w = m->writes;
    cs_db_tick(&db, &ops);
    CHECK_INT(m->writes - w, 0);
    fm_put(m, 0x400100, 4, 3);
    cs_db_tick(&db, &ops);
    CHECK_INT(fm_get(m, 0x400100, 4), 999);

    /* turning off writes the OFF values and stops applying */
    CHECK_INT(cs_db_set_enabled(&db, &ops, c, false), CS_OK);
    CHECK_INT(fm_get(m, 0x400100, 4), 50);
    CHECK_INT(fm_get(m, 0x2000010, 2), 66);
    CHECK(!db.cheat[c].enabled);
    fm_put(m, 0x400100, 4, 1);
    cs_db_tick(&db, &ops);
    CHECK_INT(fm_get(m, 0x400100, 4), 1);

    /* turning on arms the list by itself (the user is in the menu: the game is running) */
    db.armed = false;
    CHECK_INT(cs_db_set_enabled(&db, &ops, d, true), CS_OK);
    CHECK(db.armed && db.dirty);
    CHECK_INT(fm_get(m, 0x400200, 1), 9);

    /* a failing write is reported, but the cheat is still switched on */
    m->write_fail = 1;
    CHECK_INT(cs_db_set_enabled(&db, &ops, c, true), CS_ERR_MEM);
    CHECK(db.cheat[c].enabled);
    m->write_fail = 0;
    cs_db_tick(&db, &ops); /* and applied a moment later */
    CHECK_INT(fm_get(m, 0x400100, 4), 999);

    CHECK_INT(cs_db_set_enabled(&db, &ops, 7, true), CS_ERR_ARG);
    CHECK_INT(cs_db_set_enabled(&db, NULL, 0, true), CS_ERR_ARG);
    cs_db_tick(NULL, &ops);
    cs_db_tick(&db, NULL);
    fm_free(m);
}

/* ------------------------------------------------------------------ */
/* cheat file                                                          */
/* ------------------------------------------------------------------ */
static void build_sample(cs_db *db, uint64_t base)
{
    cs_db_init(db, "CUSA00001", "01.00", base, 0x10000);
    int a = cs_db_add(db, "Infinite HP");
    cs_db_add_entry(db, a, base + 0x100, 4, 999, 100);
    cs_db_add_entry(db, a, base + 0x200, 2, 50, 40);
    db->cheat[a].enabled = true;
    int b = cs_db_add(db, "Heap thing");
    cs_db_add_entry(db, b, 0x2A0001234ull, 1, 255, 0);
    db->cheat[b].enabled = true;
    int c = cs_db_add(db, "Empty cheat");
    db->cheat[c].enabled = true;
    int d = cs_db_add(db, "Name  with   spaces / symbols #1 (x)");
    cs_db_add_entry(db, d, base + 0x300, 1, 7, 7);
}

static void test_save_load(void)
{
    char path[200], tmp[220];
    snprintf(path, sizeof(path), "%s/CUSA00001_01.00.cs", g_tmp);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    cs_db a;
    build_sample(&a, 0x400000);
    CHECK_INT(cs_db_save(&a, path), CS_OK);
    CHECK(!exists(tmp));
    CHECK_INT(cs_db_save(&a, path), CS_OK); /* overwriting works */

    size_t n;
    char *text = read_file(path, &n);
    CHECK(text && strncmp(text, "CHEATSEARCH 1\nGAME CUSA00001 01.00\n", 35) == 0);
    CHECK(text && strstr(text, "E 4 M 100 3E7 64\n") != NULL);
    CHECK(text && strstr(text, "E 1 A 2A0001234 FF 0\n") != NULL);
    free(text);

    /* load with a different base address (the game program moves between launches) */
    cs_db b;
    cs_db_init(&b, "CUSA00001", "01.00", 0x500000, 0x10000);
    CHECK_INT(cs_db_load(&b, path), CS_OK);
    CHECK_INT(b.n, 4);
    CHECK(!b.dirty && !b.armed);
    CHECK_STR(b.cheat[0].name, "Infinite HP");
    CHECK_STR(b.cheat[3].name, "Name  with   spaces / symbols #1 (x)");
    CHECK_INT(b.cheat[0].n, 2);
    CHECK_INT(b.cheat[0].e[0].mod_off, 0x100);
    CHECK_INT(cs_entry_addr(&b, &b.cheat[0].e[0]), 0x500100);
    CHECK_INT(b.cheat[0].e[0].on, 999);
    CHECK_INT(b.cheat[0].e[0].off, 100);
    CHECK_INT(b.cheat[0].e[1].width, 2);
    CHECK_INT(b.cheat[0].e[1].on, 50);
    CHECK(b.cheat[0].enabled);   /* made of module offsets: stays on */
    CHECK(!b.cheat[1].enabled);  /* points at heap memory: comes back off */
    CHECK_INT(b.cheat[1].e[0].mod_off, -1);
    CHECK_INT(b.cheat[1].e[0].addr, 0x2A0001234ull);
    CHECK(!b.cheat[2].enabled);  /* nothing in it */
    CHECK(!b.cheat[3].enabled);

    CHECK_INT(cs_db_load(&b, "/tmp/cs_no_such_file_987"), CS_ERR_IO);
    CHECK_INT(cs_db_save(&a, "/tmp/cs_no_such_folder_987/x.cs"), CS_ERR_IO);
    CHECK_INT(cs_db_save(NULL, path), CS_ERR_ARG);
}

static void load_text(const char *text, size_t n, cs_db *db, int *rc)
{
    char path[200];
    snprintf(path, sizeof(path), "%s/garbage.cs", g_tmp);
    write_file(path, text, n);
    cs_db_init(db, "CUSA00001", "01.00", 0x400000, 0x10000);
    *rc = cs_db_load(db, path);
}

static void test_load_garbage(void)
{
    cs_db db;
    int rc;
    const char *H = "CHEATSEARCH 1\nGAME CUSA00001 01.00\n";
    char buf[8192];

    load_text("", 0, &db, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    load_text("hello\n", 6, &db, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    load_text("CHEATSEARCH 2\n", 14, &db, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    load_text(H, strlen(H), &db, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(db.n, 0);

    snprintf(buf, sizeof(buf), "%sE 4 M 10 1 1\n", H); /* an entry before any cheat */
    load_text(buf, strlen(buf), &db, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(db.n, 0);

    snprintf(buf, sizeof(buf), "%sCHEAT 1 \nE 4 M 10 1 1\n", H); /* empty name */
    load_text(buf, strlen(buf), &db, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(db.n, 1); CHECK_STR(db.cheat[0].name, "Cheat");

    /* bad entry lines are skipped, good ones kept */
    snprintf(buf, sizeof(buf), "%sCHEAT 0 x\nE 3 M 10 1 1\nE 4 X 10 1 1\nE 4 M zz 1 1\nE 4 M 10 1\nE 4 M FFFFFFFFFFFFFFFF 1 1\nE 4 M 20 1 1\nE 4 A FFFFFFFFFFFFFFFF 2 2\n", H);
    load_text(buf, strlen(buf), &db, &rc);
    CHECK_INT(rc, CS_OK); CHECK_INT(db.n, 1); CHECK_INT(db.cheat[0].n, 2);
    CHECK_INT(db.cheat[0].e[0].mod_off, 0x20);
    CHECK(db.cheat[0].e[1].addr == UINT64_MAX);

    /* too many cheats / entries: the extra ones are ignored */
    size_t o = (size_t)snprintf(buf, sizeof(buf), "%s", H);
    for (int i = 0; i < 70; i++) o += (size_t)snprintf(buf + o, sizeof(buf) - o, "CHEAT 0 c%d\nE 1 M %X 1 1\n", i, i);
    load_text(buf, o, &db, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(db.n, CS_MAX_CHEATS);
    o = (size_t)snprintf(buf, sizeof(buf), "%sCHEAT 0 many\n", H);
    for (int i = 0; i < 12; i++) o += (size_t)snprintf(buf + o, sizeof(buf) - o, "E 1 M %X 1 1\n", i);
    load_text(buf, o, &db, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(db.cheat[0].n, CS_MAX_ENTRIES);

    /* a line that is far too long, then a good one; and Windows line ends */
    o = (size_t)snprintf(buf, sizeof(buf), "%sCHEAT 0 ", H);
    memset(buf + o, 'a', 3000);
    o += 3000;
    o += (size_t)snprintf(buf + o, sizeof(buf) - o, "\nCHEAT 0 after\r\nE 2 M 10 1 1\r\n");
    load_text(buf, o, &db, &rc);
    CHECK_INT(rc, CS_OK); CHECK_INT(db.n, 1); CHECK_STR(db.cheat[0].name, "after"); CHECK_INT(db.cheat[0].n, 1);

    /* a name with control characters or a quote comes back cleaned */
    snprintf(buf, sizeof(buf), "%sCHEAT 0 a\"b\\c\n", H);
    load_text(buf, strlen(buf), &db, &rc); CHECK_INT(rc, CS_OK); CHECK_STR(db.cheat[0].name, "a\"b\\c");

    /* damaged copies of a real file: nothing may crash */
    cs_db a;
    build_sample(&a, 0x400000);
    char path[200];
    snprintf(path, sizeof(path), "%s/fuzz.cs", g_tmp);
    cs_db_save(&a, path);
    size_t n;
    char *good = read_file(path, &n);
    uint64_t seed = 99;
    for (int it = 0; it < 400; it++) {
        char *copy = (char *)malloc(n + 64);
        memcpy(copy, good, n);
        size_t len = n;
        for (int k = 0; k < 1 + it % 6; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            size_t pos = (size_t)(seed >> 33) % (len ? len : 1);
            switch ((seed >> 20) % 4) {
            case 0: copy[pos] = (char)(seed >> 40); break;
            case 1: len = pos; break;
            case 2: memmove(copy + pos + 1, copy + pos, len - pos); copy[pos] = (char)(seed >> 44); len++; break;
            default: if (len) { memmove(copy + pos, copy + pos + 1, len - pos - 1); len--; } break;
            }
        }
        load_text(copy, len, &db, &rc);
        CHECK(rc == CS_OK || rc == CS_ERR_PARSE);
        CHECK(db.n >= 0 && db.n <= CS_MAX_CHEATS);
        for (int i = 0; i < db.n; i++) {
            CHECK(db.cheat[i].n >= 0 && db.cheat[i].n <= CS_MAX_ENTRIES);
            CHECK(strlen(db.cheat[i].name) < CS_NAME_MAX);
        }
        free(copy);
    }
    free(good);
}

/* ------------------------------------------------------------------ */
/* GoldHEN json                                                        */
/* ------------------------------------------------------------------ */
static const char *OLD_FILE =
    "{\n"
    "  \"name\": \"Test Game\",\n"
    "  \"id\": \"CUSA00001\",\n"
    "  \"version\": \"01.00\",\n"
    "  \"process\": \"eboot.bin\",\n"
    "  \"mods\": [\n"
    "    {\n"
    "      \"name\": \"Old cheat\",\n"
    "      \"type\": \"checkbox\",\n"
    "      \"memory\": [{\"offset\": \"10\", \"on\": \"01\", \"off\": \"00\"}]\n"
    "    }\n"
    "  ],\n"
    "  \"credits\": [\"somebody\"]\n"
    "}\n";

static void make_mods(cs_json_mods *mods, int *ex, int *sk)
{
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x2000000);
    int a = cs_db_add(&db, "Infinite HP");
    cs_db_add_entry(&db, a, 0x400000 + 0x1EE0898, 4, 999999, 100);
    int b = cs_db_add(&db, "Quote \"x\" and back\\slash");
    cs_db_add_entry(&db, b, 0x400010, 1, 0xFF, 0);
    cs_db_add_entry(&db, b, 0x400020, 2, 0x1234, 0);
    cs_db_add_entry(&db, b, 0x2A0000000ull, 4, 5, 5); /* heap: left out of the file */
    int c = cs_db_add(&db, "Heap only");
    cs_db_add_entry(&db, c, 0x2A0000010ull, 4, 5, 5);
    cs_db_add(&db, "No entries");
    CHECK_INT(cs_json_build_mods(&db, mods, ex, sk), CS_OK);
}

static void test_json_build(void)
{
    cs_json_mods mods;
    int ex, sk;
    make_mods(&mods, &ex, &sk);
    CHECK_INT(ex, 2);
    CHECK_INT(sk, 2);
    CHECK_INT(mods.n, 2);
    CHECK_STR(mods.text[0],
              "    {\n"
              "      \"name\": \"Infinite HP\",\n"
              "      \"type\": \"checkbox\",\n"
              "      \"memory\": [\n"
              "        {\n"
              "          \"offset\": \"1EE0898\",\n"
              "          \"on\": \"3F420F00\",\n"
              "          \"off\": \"64000000\"\n"
              "        }\n"
              "      ]\n"
              "    }");
    CHECK(strstr(mods.text[1], "\"name\": \"Quote \\\"x\\\" and back\\\\slash\"") != NULL);
    CHECK(strstr(mods.text[1], "\"offset\": \"10\"") != NULL);
    CHECK(strstr(mods.text[1], "\"on\": \"FF\"") != NULL);
    CHECK(strstr(mods.text[1], "\"offset\": \"20\"") != NULL);
    CHECK(strstr(mods.text[1], "\"on\": \"3412\"") != NULL); /* 0x1234 in memory order */
    CHECK(strstr(mods.text[1], "2A0000000") == NULL);       /* the heap entry is not in it */
    cs_json_mods_free(&mods);
    CHECK(mods.text == NULL && mods.n == 0);

    /* a whole new file */
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x2000000);
    int a = cs_db_add(&db, "Infinite HP");
    cs_db_add_entry(&db, a, 0x400100, 4, 1, 0);
    CHECK_INT(cs_json_build_mods(&db, &mods, NULL, NULL), CS_OK);
    char *file;
    size_t fn;
    CHECK_INT(cs_json_new_file(&db, "My \"Game\"", "eboot.bin", &mods, &file, &fn), CS_OK);
    CHECK(strstr(file, "\"name\": \"My \\\"Game\\\"\"") != NULL);
    CHECK(strstr(file, "\"id\": \"CUSA00001\"") != NULL);
    CHECK(strstr(file, "\"version\": \"01.00\"") != NULL);
    CHECK(strstr(file, "\"process\": \"eboot.bin\"") != NULL);
    CHECK_INT(strlen(file), fn);
    emit("new_file.json", file, fn);
    free(file);
    CHECK_INT(cs_json_new_file(&db, "", NULL, &mods, &file, &fn), CS_OK);
    CHECK(strstr(file, "\"name\": \"CUSA00001\"") != NULL); /* falls back to the title id */
    CHECK(strstr(file, "\"process\": \"eboot.bin\"") != NULL);
    free(file);
    cs_json_mods_free(&mods);

    /* no cheats at all gives a valid file with an empty list */
    cs_db empty;
    cs_db_init(&empty, "CUSA00003", "01.00", 0, 0);
    CHECK_INT(cs_json_build_mods(&empty, &mods, &ex, &sk), CS_OK);
    CHECK_INT(mods.n, 0);
    CHECK_INT(cs_json_new_file(&empty, "E", "eboot.bin", &mods, &file, &fn), CS_OK);
    emit("new_file_empty.json", file, fn);
    free(file);
    cs_json_mods_free(&mods);
}

static void merge_case(const char *name, const char *src, int expect_added, int expect_rc)
{
    cs_json_mods mods;
    int ex, sk;
    make_mods(&mods, &ex, &sk);
    char *out = NULL;
    size_t on = 0;
    int added = -1;
    int rc = cs_json_merge(src, strlen(src), &mods, &out, &on, &added);
    g_checks++;
    if (rc != expect_rc) {
        g_fail++;
        printf("FAIL merge '%s': rc %d, expected %d\n", name, rc, expect_rc);
    }
    if (rc == CS_OK) {
        CHECK_INT(added, expect_added);
        if (expect_added > 0) {
            CHECK(out != NULL);
            if (out) {
                CHECK_INT(strlen(out), on);
                CHECK(strstr(out, "Infinite HP") != NULL);
                char fname[100];
                snprintf(fname, sizeof(fname), "merge_%s.json", name);
                emit(fname, out, on);
                /* merging the result again changes nothing */
                char *again = NULL;
                size_t an = 0;
                int ad2 = -1;
                CHECK_INT(cs_json_merge(out, on, &mods, &again, &an, &ad2), CS_OK);
                CHECK_INT(ad2, 0);
                CHECK(again == NULL);
                free(again);
            }
        } else {
            CHECK(out == NULL);
        }
    } else {
        CHECK(out == NULL);
    }
    free(out);
    cs_json_mods_free(&mods);
}

static void test_json_merge(void)
{
    merge_case("basic", OLD_FILE, 2, CS_OK);
    {
        char *out = NULL;
        size_t on;
        int added;
        cs_json_mods mods;
        int ex, sk;
        make_mods(&mods, &ex, &sk);
        CHECK_INT(cs_json_merge(OLD_FILE, strlen(OLD_FILE), &mods, &out, &on, &added), CS_OK);
        /* the old text is kept as it was, new items go in behind the last old one */
        const char *tail = strstr(OLD_FILE, "\n  ],\n  \"credits\"");
        size_t head_len = (size_t)(tail - OLD_FILE);
        CHECK(out && strncmp(out, OLD_FILE, head_len) == 0);
        const char *expect = ",\n    {\n      \"name\": \"Infinite HP\"";
        CHECK(out && strncmp(out + head_len, expect, strlen(expect)) == 0);
        CHECK(out && strstr(out, "\n  ],\n  \"credits\": [\"somebody\"]\n}\n") != NULL);
        free(out);
        cs_json_mods_free(&mods);
    }
    merge_case("empty_a", "{\"name\":\"x\",\"mods\":[]}", 2, CS_OK);
    merge_case("empty_b", "{\"name\":\"x\",\"mods\": [ ]}", 2, CS_OK);
    merge_case("empty_c", "{\n  \"mods\": [\n  ],\n  \"credits\": []\n}", 2, CS_OK);
    merge_case("last_key", "{\"id\":\"a\",\"mods\":[{\"name\":\"o\",\"type\":\"button\",\"memory\":[]}]}", 2, CS_OK);
    merge_case("nested_first", "{\"extra\":{\"mods\":[1,2]},\"mods\":[]}", 2, CS_OK);
    merge_case("string_mentions_mods", "{\"name\":\"say \\\"mods\\\": [ please\",\"mods\":[]}", 2, CS_OK);
    merge_case("brackets_in_strings", "{\"mods\":[{\"name\":\"a ] b [ c\",\"description\":\"see [1] and ]]\",\"memory\":[]}],\"x\":1}", 2, CS_OK);
    merge_case("escaped_quote_before_bracket", "{\"mods\":[{\"name\":\"q\\\\\",\"memory\":[]}]}", 2, CS_OK);
    merge_case("crlf", "{\r\n  \"mods\": [\r\n    {\"name\":\"o\",\"memory\":[]}\r\n  ]\r\n}\r\n", 2, CS_OK);
    merge_case("bom", "\xEF\xBB\xBF{\"mods\":[]}", 2, CS_OK);
    merge_case("leading_space", "\n\n   {\"mods\":[]}", 2, CS_OK);

    /* things that are not usable */
    merge_case("no_mods", "{\"name\":\"x\"}", 0, CS_ERR_PARSE);
    merge_case("mods_not_array", "{\"mods\":{}}", 0, CS_ERR_PARSE);
    merge_case("mods_string", "{\"mods\":\"x\"}", 0, CS_ERR_PARSE);
    merge_case("empty_text", "", 0, CS_ERR_PARSE);
    merge_case("top_array", "[{\"mods\":[]}]", 0, CS_ERR_PARSE);
    merge_case("null", "null", 0, CS_ERR_PARSE);
    merge_case("unterminated_mods", "{\"mods\":[{\"a\":1}", 0, CS_ERR_PARSE);
    merge_case("unterminated_string", "{\"mods\":[\"abc", 0, CS_ERR_PARSE);
    merge_case("unterminated_object", "{\"mods\":[]", 0, CS_ERR_PARSE);
    merge_case("unbalanced_close", "{\"mods\":[]}}", 0, CS_ERR_PARSE);
    merge_case("mismatched", "{\"mods\":[}]}", 0, CS_ERR_PARSE);
    merge_case("trailing_text", "{\"mods\":[]} x", 0, CS_ERR_PARSE);
    merge_case("trailing_blanks", "{\"mods\":[]} \n\t ", 2, CS_OK);
    for (int depth = 30; depth <= 70; depth += 40) { /* 30 levels are fine, 70 are refused */
        char deep[400];
        size_t o = (size_t)snprintf(deep, sizeof(deep), "{\"mods\":[],\"x\":");
        for (int i = 0; i < depth; i++) deep[o++] = '[';
        deep[o++] = '1';
        for (int i = 0; i < depth; i++) deep[o++] = ']';
        deep[o++] = '}';
        deep[o] = 0;
        merge_case(depth == 30 ? "deep_ok" : "deep_refused", deep, depth == 30 ? 2 : 0, depth == 30 ? CS_OK : CS_ERR_PARSE);
    }
    merge_case("nested_only", "{\"extra\":{\"mods\":[]}}", 0, CS_ERR_PARSE);

    /* one of the two is already there: only the other is added */
    {
        cs_json_mods mods;
        int ex, sk;
        make_mods(&mods, &ex, &sk);
        char *one = NULL;
        size_t on = 0;
        int added;
        char *src = (char *)malloc(strlen(mods.text[0]) + 64);
        sprintf(src, "{\"mods\":[\n%s\n]}", mods.text[0]);
        CHECK_INT(cs_json_merge(src, strlen(src), &mods, &one, &on, &added), CS_OK);
        CHECK_INT(added, 1);
        CHECK(one != NULL);
        if (one) {
            emit("merge_partial.json", one, on);
            const char *first = strstr(one, "Infinite HP");
            CHECK(first && strstr(first + 1, "Infinite HP") == NULL); /* not twice */
        }
        free(one);
        free(src);
        cs_json_mods_free(&mods);
    }

    /* a big file */
    {
        size_t cap = 1 << 20;
        char *src = (char *)malloc(cap);
        size_t o = (size_t)snprintf(src, cap, "{\"mods\":[");
        for (int i = 0; i < 4000; i++)
            o += (size_t)snprintf(src + o, cap - o, "%s{\"name\":\"m%d\",\"type\":\"checkbox\",\"memory\":[{\"offset\":\"%X\",\"on\":\"01\",\"off\":\"00\"}]}", i ? "," : "", i, i);
        o += (size_t)snprintf(src + o, cap - o, "]}");
        merge_case("big", src, 2, CS_OK);
        free(src);
    }

    /* bad arguments */
    cs_json_mods mods;
    int ex, sk;
    make_mods(&mods, &ex, &sk);
    char *out;
    size_t on;
    CHECK_INT(cs_json_merge(NULL, 0, &mods, &out, &on, NULL), CS_ERR_ARG);
    CHECK_INT(cs_json_merge("{}", 2, NULL, &out, &on, NULL), CS_ERR_ARG);
    cs_json_mods_free(&mods);
}

static void test_export_files(void)
{
    cs_db db;
    cs_db_init(&db, "CUSA00001", "01.00", 0x400000, 0x2000000);
    int a = cs_db_add(&db, "Infinite HP");
    cs_db_add_entry(&db, a, 0x400000 + 0x1EE0898, 4, 999999, 100);

    char path[240], bak[260];
    snprintf(path, sizeof(path), "%s/CUSA00001_01.00.json", g_tmp);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    int ex, sk, ad;

    /* no file yet: a new one is made */
    CHECK_INT(cs_export_json(&db, "Test Game", "eboot.bin", path, &ex, &sk, &ad), CS_OK);
    CHECK_INT(ex, 1); CHECK_INT(sk, 0); CHECK_INT(ad, 1);
    CHECK(exists(path));
    CHECK(!exists(bak));
    size_t n;
    char *text = read_file(path, &n);
    CHECK(text && strstr(text, "\"Infinite HP\"") != NULL);
    if (text) emit("export_new.json", text, n);
    free(text);

    /* again: nothing new */
    char *before = read_file(path, &n);
    CHECK_INT(cs_export_json(&db, "Test Game", "eboot.bin", path, &ex, &sk, &ad), CS_OK);
    CHECK_INT(ad, 0);
    char *after = read_file(path, &n);
    CHECK(before && after && strcmp(before, after) == 0);
    free(before);
    free(after);

    /* a second cheat is merged into the same file */
    int b = cs_db_add(&db, "Max Money");
    cs_db_add_entry(&db, b, 0x400000 + 0x100, 4, 99999, 0);
    CHECK_INT(cs_export_json(&db, "Test Game", "eboot.bin", path, &ex, &sk, &ad), CS_OK);
    CHECK_INT(ex, 2); CHECK_INT(ad, 1);
    text = read_file(path, &n);
    CHECK(text && strstr(text, "Infinite HP") && strstr(text, "Max Money"));
    if (text) emit("export_merged.json", text, n);
    free(text);
    CHECK(exists(bak)); /* the first version is kept */
    char *bk = read_file(bak, &n);
    CHECK(bk && strstr(bk, "Infinite HP") && !strstr(bk, "Max Money"));
    free(bk);

    /* a file made by somebody else: merged, the backup is the original */
    snprintf(path, sizeof(path), "%s/other.json", g_tmp);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    write_file(path, OLD_FILE, strlen(OLD_FILE));
    CHECK_INT(cs_export_json(&db, "Test Game", "eboot.bin", path, &ex, &sk, &ad), CS_OK);
    CHECK_INT(ad, 2);
    char *orig = read_file(bak, &n);
    CHECK(orig && strcmp(orig, OLD_FILE) == 0);
    free(orig);
    text = read_file(path, &n);
    CHECK(text && strstr(text, "Old cheat") && strstr(text, "Infinite HP") && strstr(text, "somebody"));
    if (text) emit("export_into_foreign.json", text, n);
    free(text);

    /* a file that is not usable is left alone */
    snprintf(path, sizeof(path), "%s/broken.json", g_tmp);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    const char *junk = "this is not json at all";
    write_file(path, junk, strlen(junk));
    CHECK_INT(cs_export_json(&db, "Test Game", "eboot.bin", path, &ex, &sk, &ad), CS_ERR_PARSE);
    text = read_file(path, &n);
    CHECK(text && strcmp(text, junk) == 0);
    free(text);
    CHECK(!exists(bak));

    /* nothing exportable: no file is made */
    cs_db heap;
    cs_db_init(&heap, "CUSA00001", "01.00", 0x400000, 0x2000000);
    int h = cs_db_add(&heap, "Heap only");
    cs_db_add_entry(&heap, h, 0x2A0000000ull, 4, 1, 1);
    snprintf(path, sizeof(path), "%s/none.json", g_tmp);
    CHECK_INT(cs_export_json(&heap, "G", "eboot.bin", path, &ex, &sk, &ad), CS_ERR_NOTFOUND);
    CHECK_INT(sk, 1);
    CHECK(!exists(path));

    /* a folder that is not there */
    CHECK_INT(cs_export_json(&db, "G", "eboot.bin", "/tmp/cs_no_such_folder_987/x.json", &ex, &sk, &ad), CS_ERR_IO);
    CHECK_INT(cs_export_json(NULL, "G", "eboot.bin", path, &ex, &sk, &ad), CS_ERR_ARG);
}

void test_cheats(void)
{
    setup_dirs();
    test_freezer();
    test_db_basics();
    test_enable_tick();
    test_save_load();
    test_load_garbage();
    test_json_build();
    test_json_merge();
    test_export_files();
}
