#include "harness.h"

static uint32_t pv(const char *s, bool hex, int w, int *rc)
{
    uint32_t v = 0xDEADBEEF;
    *rc = cs_parse_value(s, hex, w, &v);
    return v;
}

/* The settings file the plugin writes must say what the code really uses, and the combo text must read back. */
static void test_default_text_and_combo_text(void)
{
    const char *txt = cs_config_default_text();
    CHECK(txt != NULL && strlen(txt) > 200);
    if (!txt) return;

    cs_config want;
    cs_config_defaults(&want);

    /* start from values that are all different from the defaults, so a line that is missing or ignored shows up */
    cs_config got;
    memset(&got, 0, sizeof(got));
    got.combo = CS_PAD_L1;
    got.hold_ms = 777;
    got.autosave = false;
    got.hex_input = true;
    got.width = 1;
    got.is_signed = true;
    got.aligned = false;
    got.max_results = 1234;
    got.max_snapshot_mb = 7;
    got.apply_delay_s = 99;
    got.scan_all = true;
    got.pause_game = false;

    char path[] = "/tmp/cs_test_deftext_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) {
        FILE *f = fdopen(fd, "w");
        fputs(txt, f);
        fclose(f);
        CHECK_INT(cs_config_load(&got, path), CS_OK);
        remove(path);
    }
    CHECK_INT(got.combo, want.combo);
    CHECK_INT(got.hold_ms, want.hold_ms);
    CHECK_INT(got.autosave, want.autosave);
    CHECK_INT(got.hex_input, want.hex_input);
    CHECK_INT(got.width, want.width);
    CHECK_INT(got.is_signed, want.is_signed);
    CHECK_INT(got.aligned, want.aligned);
    CHECK_INT(got.max_results, want.max_results);
    CHECK_INT(got.max_snapshot_mb, want.max_snapshot_mb);
    CHECK_INT(got.apply_delay_s, want.apply_delay_s);
    CHECK_INT(got.scan_all, want.scan_all);
    CHECK_INT(got.pause_game, want.pause_game);

    /* every line is a comment, empty, or a setting the parser accepts; each known setting appears exactly once */
    static const char *const keys[] = {"combo",   "hold_ms",         "autosave",      "hex",      "width",    "signed",
                                       "aligned", "max_results",     "max_snapshot_mb", "apply_delay_s", "scan_all", "pause"};
    int seen[sizeof(keys) / sizeof(keys[0])] = {0};
    int settings = 0;
    const char *p = txt;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[256];
        CHECK(n < sizeof(line));
        if (n >= sizeof(line)) break;
        memcpy(line, p, n);
        line[n] = 0;
        cs_config scratch = want;
        CHECK_INT(cs_config_parse_line(&scratch, line), CS_OK);
        if (n > 0 && line[0] != ';' && line[0] != '#') {
            settings++;
            for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
                size_t kl = strlen(keys[k]);
                if (strncmp(line, keys[k], kl) == 0 && line[kl] == '=') seen[k]++;
            }
        }
        p = e ? e + 1 : p + n;
    }
    CHECK_INT(settings, (int)(sizeof(keys) / sizeof(keys[0])));
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) CHECK_INT(seen[k], 1);
    CHECK(txt[strlen(txt) - 1] == '\n');

    /* the button names the file lists are the ones the parser knows */
    static const char *const names[] = {"L1", "R1", "L2", "R2", "L3", "R3", "OPTIONS", "TOUCHPAD",
                                        "UP", "DOWN", "LEFT", "RIGHT", "CROSS", "CIRCLE", "SQUARE", "TRIANGLE"};
    uint32_t all = 0;
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        uint32_t m = 0;
        CHECK(strstr(txt, names[k]) != NULL);
        CHECK_INT(cs_parse_combo(names[k], &m), CS_OK);
        CHECK(m != 0 && (m & (m - 1)) == 0); /* exactly one button */
        CHECK((all & m) == 0);               /* no two names for the same button */
        all |= m;
    }

    /* ---- combo text: shown to the user, and read back by the same parser ---- */
    char out[96];
    cs_combo_text(out, sizeof(out), CS_PAD_TOUCHPAD | CS_PAD_OPTIONS);
    CHECK_STR(out, "Options + Touchpad");
    cs_combo_text(out, sizeof(out), CS_PAD_L1);
    CHECK_STR(out, "L1");
    cs_combo_text(out, sizeof(out), 0);
    CHECK_STR(out, "");
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        uint32_t m = 0, back = 0;
        CHECK_INT(cs_parse_combo(names[k], &m), CS_OK);
        cs_combo_text(out, sizeof(out), m);
        CHECK_INT(cs_parse_combo(out, &back), CS_OK);
        CHECK_INT(back, m);
    }
    char big[160];
    cs_combo_text(big, sizeof(big), all); /* every button at once: the longest text there can be */
    uint32_t back = 0;
    CHECK_INT(cs_parse_combo(big, &back), CS_OK);
    CHECK_INT(back, all);
    CHECK(strlen(big) == 112);
    CHECK(strstr(big, "Triangle") != NULL);
    cs_combo_text(out, sizeof(out), all); /* too long for 96 bytes: cut after a whole name, still terminated */
    CHECK(strlen(out) < sizeof(out) && strlen(out) > 60);
    CHECK(strncmp(big, out, strlen(out)) == 0);
    CHECK(out[strlen(out) - 1] != ' ' && out[strlen(out) - 1] != '+');
    /* bits that are not buttons are ignored */
    cs_combo_text(out, sizeof(out), CS_PAD_CROSS | 0x80000000u);
    CHECK_STR(out, "Cross");

    /* random combinations read back, and a small buffer is never overrun */
    uint32_t seed = 12345;
    for (int it = 0; it < 500; it++) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t m = 0;
        for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
            uint32_t one = 0;
            cs_parse_combo(names[k], &one);
            if ((seed >> (k + 3)) & 1u) m |= one;
        }
        cs_combo_text(out, sizeof(out), m);
        uint32_t rb = 0;
        if (m) {
            CHECK_INT(cs_parse_combo(out, &rb), CS_OK);
            CHECK_INT(rb, m);
        } else {
            CHECK_STR(out, "");
        }
        for (size_t cap = 1; cap < 30; cap += 3) {
            char guard[64];
            memset(guard, 'Z', sizeof(guard));
            cs_combo_text(guard, cap, m);
            CHECK(memchr(guard, 0, cap) != NULL);          /* terminated inside the buffer */
            CHECK(guard[cap] == 'Z' && guard[cap + 7] == 'Z'); /* nothing written past it */
        }
    }
    cs_combo_text(NULL, 10, CS_PAD_L1); /* must not crash */
    cs_combo_text(out, 0, CS_PAD_L1);
}

void test_values(void)
{
    int rc;
    uint32_t v;

    /* decimal */
    v = pv("100", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 100);
    v = pv("  42  ", false, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 42);
    v = pv("255", false, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 255);
    pv("256", false, 1, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    v = pv("65535", false, 2, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 65535);
    pv("65536", false, 2, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    v = pv("4294967295", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFFFFFFFFu);
    pv("4294967296", false, 4, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    pv("99999999999999999999999", false, 4, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    /* negative becomes two's complement */
    v = pv("-1", false, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFF);
    v = pv("-1", false, 2, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFFFF);
    v = pv("-1", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFFFFFFFFu);
    v = pv("-128", false, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0x80);
    pv("-129", false, 1, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    v = pv("-2147483648", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0x80000000u);
    pv("-2147483649", false, 4, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    v = pv("+7", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 7);
    v = pv("-0", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0);
    /* junk */
    pv("", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("   ", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("-", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("12a", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("1 2", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("0x", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("1.5", false, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    /* hex */
    v = pv("FF", true, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFF);
    v = pv("0xff", true, 1, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xFF);
    pv("100", true, 1, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    v = pv("DEADBEEF", true, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 0xDEADBEEFu);
    pv("1DEADBEEF", true, 4, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    pv("FFFFFFFFFFFFFFFFFFFF", true, 4, &rc); CHECK_INT(rc, CS_ERR_RANGE);
    pv("-1", true, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    pv("G1", true, 4, &rc); CHECK_INT(rc, CS_ERR_PARSE);
    /* 0x always means hex, even in decimal mode */
    v = pv("0x10", false, 4, &rc); CHECK_INT(rc, CS_OK); CHECK_INT(v, 16);
    /* bad arguments */
    CHECK_INT(cs_parse_value(NULL, false, 4, &v), CS_ERR_ARG);
    CHECK_INT(cs_parse_value("1", false, 3, &v), CS_ERR_ARG);
    CHECK_INT(cs_parse_value("1", false, 4, NULL), CS_ERR_ARG);

    /* addresses */
    uint64_t a;
    CHECK_INT(cs_parse_addr("0x2345678", &a), CS_OK); CHECK_INT(a, 0x2345678);
    CHECK_INT(cs_parse_addr("  abcdef12345678 ", &a), CS_OK); CHECK_INT(a, 0xABCDEF12345678ull);
    CHECK_INT(cs_parse_addr("FFFFFFFFFFFFFFFF", &a), CS_OK); CHECK((uint64_t)a == UINT64_MAX);
    CHECK_INT(cs_parse_addr("10000000000000000", &a), CS_ERR_RANGE);
    CHECK_INT(cs_parse_addr("", &a), CS_ERR_PARSE);
    CHECK_INT(cs_parse_addr("0x", &a), CS_ERR_PARSE);
    CHECK_INT(cs_parse_addr("12G", &a), CS_ERR_PARSE);

    /* byte strings */
    uint8_t b[8];
    size_t n = 99;
    CHECK_INT(cs_parse_bytes("DE AD be ef", b, sizeof(b), &n), CS_OK);
    CHECK_INT(n, 4); CHECK(b[0] == 0xDE && b[1] == 0xAD && b[2] == 0xBE && b[3] == 0xEF);
    CHECK_INT(cs_parse_bytes("0x01020304", b, sizeof(b), &n), CS_OK); CHECK_INT(n, 4); CHECK(b[3] == 4);
    CHECK_INT(cs_parse_bytes("1,2,3", b, sizeof(b), &n), CS_ERR_PARSE); /* odd count of digits */
    CHECK_INT(cs_parse_bytes("123", b, sizeof(b), &n), CS_ERR_PARSE);
    CHECK_INT(cs_parse_bytes("", b, sizeof(b), &n), CS_ERR_PARSE);
    CHECK_INT(cs_parse_bytes("ZZ", b, sizeof(b), &n), CS_ERR_PARSE);
    CHECK_INT(cs_parse_bytes("00 11 22 33 44", b, 4, &n), CS_ERR_RANGE);
    CHECK_INT(cs_parse_bytes("00 11 22 33", b, 4, &n), CS_OK);

    /* printing */
    char buf[32];
    cs_format_value(buf, sizeof(buf), 100, 4, false, false); CHECK_STR(buf, "100");
    cs_format_value(buf, sizeof(buf), 0xFFFFFFFFu, 4, false, true); CHECK_STR(buf, "-1");
    cs_format_value(buf, sizeof(buf), 0xFFFFFFFFu, 4, false, false); CHECK_STR(buf, "4294967295");
    cs_format_value(buf, sizeof(buf), 0x80, 1, false, true); CHECK_STR(buf, "-128");
    cs_format_value(buf, sizeof(buf), 0xFF, 1, true, false); CHECK_STR(buf, "FF");
    cs_format_value(buf, sizeof(buf), 0x1F, 4, true, false); CHECK_STR(buf, "0000001F");
    cs_format_value(buf, sizeof(buf), 0x1FFFF, 2, true, false); CHECK_STR(buf, "FFFF"); /* masked to the width */
    cs_format_value(buf, sizeof(buf), 5, 4, false, false); /* tiny buffer must not overflow */
    char tiny[3];
    cs_format_value(tiny, sizeof(tiny), 123456, 4, false, false); CHECK_STR(tiny, "12");
    cs_format_le_bytes(buf, sizeof(buf), 0x000F423Fu, 4); CHECK_STR(buf, "3F420F00"); /* 999999 */
    cs_format_le_bytes(buf, sizeof(buf), 0x1234, 2); CHECK_STR(buf, "3412");
    cs_format_le_bytes(buf, sizeof(buf), 0xAB, 1); CHECK_STR(buf, "AB");

    /* parse then print is stable for every width */
    for (int w = 1; w <= 4; w *= 2) {
        const char *samples[] = {"0", "1", "-1", "127", "-128", "100"};
        for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
            uint32_t x;
            if (cs_parse_value(samples[i], false, w, &x) != CS_OK) continue;
            char t[32];
            cs_format_value(t, sizeof(t), x, w, false, true);
            uint32_t y;
            CHECK_INT(cs_parse_value(t, false, w, &y), CS_OK);
            CHECK_INT(x, y);
        }
    }

    /* little endian helpers */
    uint8_t m[4] = {0x78, 0x56, 0x34, 0x12};
    CHECK_INT(cs_load(m, 4), 0x12345678);
    CHECK_INT(cs_load(m, 2), 0x5678);
    CHECK_INT(cs_load(m, 1), 0x78);
    cs_store(m, 2, 0xAABB); CHECK(m[0] == 0xBB && m[1] == 0xAA && m[2] == 0x34);
    CHECK_INT(cs_sext(0xFF, 1), -1);
    CHECK_INT(cs_sext(0x8000, 2), -32768);
    CHECK_INT(cs_sext(0x80000000u, 4), -2147483648LL);

    /* ---- peek / poke / hex rows on the fake memory ---- */
    fmem *fm = fm_new();
    fm_add(fm, 0x10000, 0x2000, CS_REG_R | CS_REG_W);
    fm_add(fm, 0x20000, 0x1000, CS_REG_R); /* read only */
    fm_bad_page(fm, 0, 1);                 /* second page of the first region cannot be read */
    cs_mem_ops ops = fm_ops(fm);
    CHECK_INT(cs_poke(&ops, 0x10010, 4, 0xCAFEBABE), CS_OK);
    CHECK_INT(cs_peek(&ops, 0x10010, 4, &v), CS_OK); CHECK_INT(v, 0xCAFEBABEu);
    CHECK_INT(cs_peek(&ops, 0x10010, 2, &v), CS_OK); CHECK_INT(v, 0xBABE);
    CHECK_INT(cs_peek(&ops, 0x10010, 1, &v), CS_OK); CHECK_INT(v, 0xBE);
    CHECK_INT(cs_peek(&ops, 0x11000, 4, &v), CS_ERR_MEM);   /* bad page */
    CHECK_INT(cs_peek(&ops, 0x10FFE, 4, &v), CS_ERR_MEM);   /* straddles into the bad page */
    CHECK_INT(cs_peek(&ops, 0x5, 4, &v), CS_ERR_MEM);       /* nothing there */
    CHECK_INT(cs_poke(&ops, 0x20000, 4, 1), CS_ERR_MEM);    /* read only */
    CHECK_INT(cs_poke(&ops, 0x11000, 4, 1), CS_ERR_MEM);
    CHECK_INT(cs_peek(&ops, 0x10010, 3, &v), CS_ERR_ARG);

    for (int i = 0; i < 16; i++) fm_put(fm, 0x10100 + (uint64_t)i, 1, (uint32_t)(0x41 + i));
    uint8_t hb[16], ok[16];
    size_t got = cs_hex_read(&ops, 0x10100, hb, ok, 16);
    CHECK_INT(got, 16); CHECK(ok[0] && ok[15]); CHECK(hb[0] == 0x41 && hb[15] == 0x50);
    char row[96];
    cs_hex_row(row, sizeof(row), 0x10100, hb, ok, 8);
    CHECK_STR(row, "00010100: 41 42 43 44 45 46 47 48  |ABCDEFGH|");
    /* a read that runs into the bad page returns the readable part */
    got = cs_hex_read(&ops, 0x10FF8, hb, ok, 16);
    CHECK_INT(got, 8);
    for (int i = 0; i < 8; i++) CHECK(ok[i]);
    for (int i = 8; i < 16; i++) CHECK(!ok[i]);
    cs_hex_row(row, sizeof(row), 0x10FF8, hb + 8, ok + 8, 8);
    CHECK(strstr(row, "?? ?? ?? ?? ?? ?? ?? ??") != NULL);
    /* short last row */
    fm_put(fm, 0x10200, 1, 0x00); fm_put(fm, 0x10201, 1, 0x7F);
    got = cs_hex_read(&ops, 0x10200, hb, ok, 2);
    cs_hex_row(row, sizeof(row), 0x10200, hb, ok, 2);
    CHECK(strstr(row, "00 7F") != NULL);
    CHECK(strstr(row, "|..") != NULL); /* 0x00 and 0x7F show as dots */
    /* tiny output buffer must stay terminated */
    char small[10];
    cs_hex_row(small, sizeof(small), 0x10100, hb, ok, 8);
    CHECK(strlen(small) < sizeof(small));
    fm_free(fm);

    /* ---- settings file ---- */
    cs_config c;
    cs_config_defaults(&c);
    CHECK_INT(c.combo, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS);
    CHECK_INT(c.hold_ms, 2000);
    CHECK_INT(c.width, 4);
    CHECK(c.autosave && c.aligned && !c.hex_input && !c.is_signed && c.pause_game);

    CHECK_INT(cs_config_parse_line(&c, "# comment"), CS_OK);
    CHECK_INT(cs_config_parse_line(&c, "[section]"), CS_OK);
    CHECK_INT(cs_config_parse_line(&c, ""), CS_OK);
    CHECK_INT(cs_config_parse_line(&c, "  hold_ms = 3000  "), CS_OK); CHECK_INT(c.hold_ms, 3000);
    CHECK_INT(cs_config_parse_line(&c, "hold_ms=50"), CS_ERR_RANGE); CHECK_INT(c.hold_ms, 3000);
    CHECK_INT(cs_config_parse_line(&c, "hold_ms=abc"), CS_ERR_PARSE);
    CHECK_INT(cs_config_parse_line(&c, "combo = L1 + R1"), CS_OK); CHECK_INT(c.combo, CS_PAD_L1 | CS_PAD_R1);
    CHECK_INT(cs_config_parse_line(&c, "combo=banana"), CS_ERR_PARSE); CHECK_INT(c.combo, CS_PAD_L1 | CS_PAD_R1);
    CHECK_INT(cs_config_parse_line(&c, "width=16"), CS_OK); CHECK_INT(c.width, 2);
    CHECK_INT(cs_config_parse_line(&c, "width=8"), CS_OK); CHECK_INT(c.width, 1);
    CHECK_INT(cs_config_parse_line(&c, "width=24"), CS_ERR_RANGE);
    CHECK_INT(cs_config_parse_line(&c, "width=32"), CS_OK); CHECK_INT(c.width, 4);
    CHECK_INT(cs_config_parse_line(&c, "autosave=off"), CS_OK); CHECK(!c.autosave);
    CHECK_INT(cs_config_parse_line(&c, "autosave=YES"), CS_OK); CHECK(c.autosave);
    CHECK_INT(cs_config_parse_line(&c, "hex=1"), CS_OK); CHECK(c.hex_input);
    CHECK_INT(cs_config_parse_line(&c, "signed=true"), CS_OK); CHECK(c.is_signed);
    CHECK_INT(cs_config_parse_line(&c, "aligned=0"), CS_OK); CHECK(!c.aligned);
    CHECK_INT(cs_config_parse_line(&c, "pause=no"), CS_OK); CHECK(!c.pause_game);
    CHECK_INT(cs_config_parse_line(&c, "scan_all=1"), CS_OK); CHECK(c.scan_all);
    CHECK_INT(cs_config_parse_line(&c, "max_results=2000"), CS_OK); CHECK_INT(c.max_results, 2000);
    CHECK_INT(cs_config_parse_line(&c, "max_results=5"), CS_ERR_RANGE);
    CHECK_INT(cs_config_parse_line(&c, "max_snapshot_mb=64"), CS_OK); CHECK_INT(c.max_snapshot_mb, 64);
    CHECK_INT(cs_config_parse_line(&c, "apply_delay_s=5"), CS_OK); CHECK_INT(c.apply_delay_s, 5);
    CHECK_INT(cs_config_parse_line(&c, "nonsense=1"), CS_ERR_NOTFOUND);
    CHECK_INT(cs_config_parse_line(&c, "no equals sign"), CS_ERR_PARSE);

    uint32_t mask;
    CHECK_INT(cs_parse_combo("touchpad+options", &mask), CS_OK); CHECK_INT(mask, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS);
    CHECK_INT(cs_parse_combo("L2, R2 , square", &mask), CS_OK); CHECK_INT(mask, CS_PAD_L2 | CS_PAD_R2 | CS_PAD_SQUARE);
    CHECK_INT(cs_parse_combo("+", &mask), CS_ERR_PARSE);
    CHECK_INT(cs_parse_combo("", &mask), CS_ERR_PARSE);
    CHECK_INT(cs_parse_combo("L1+share", &mask), CS_ERR_PARSE);

    /* a whole file, including an over-long line and an unknown key */
    char path[] = "/tmp/cs_test_cfg_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) {
        FILE *f = fdopen(fd, "w");
        fprintf(f, "hold_ms=2500\n");
        for (int i = 0; i < 400; i++) fputc('x', f);
        fprintf(f, "\nwidth=16\nbogus\nautosave=0\n");
        fclose(f);
        cs_config_defaults(&c);
        CHECK_INT(cs_config_load(&c, path), CS_OK);
        CHECK_INT(c.hold_ms, 2500); CHECK_INT(c.width, 2); CHECK(!c.autosave);
        remove(path);
    }
    CHECK_INT(cs_config_load(&c, "/tmp/cs_no_such_file_123"), CS_ERR_IO);

    /* ---- combo: held long enough, once per hold ---- */
    cs_combo cb;
    cs_combo_init(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 2000);
    CHECK(!cs_combo_update(&cb, 0, 0));
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD, 100));                 /* only one of the two */
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 200)); /* starts now */
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 1500));
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 2199));
    CHECK(cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS | CS_PAD_CROSS, 2200)); /* extra buttons are fine */
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 5000));               /* only once */
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD, 5100));                                /* let go */
    CHECK(!cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 5200));
    CHECK(cs_combo_update(&cb, CS_PAD_TOUCHPAD | CS_PAD_OPTIONS, 7200));                /* and again */
    /* releasing for one frame restarts the timer */
    cs_combo_init(&cb, CS_PAD_L1, 1000);
    CHECK(!cs_combo_update(&cb, CS_PAD_L1, 0));
    CHECK(!cs_combo_update(&cb, 0, 900));
    CHECK(!cs_combo_update(&cb, CS_PAD_L1, 950));
    CHECK(!cs_combo_update(&cb, CS_PAD_L1, 1900));
    CHECK(cs_combo_update(&cb, CS_PAD_L1, 1950));
    /* an empty combo never fires */
    cs_combo_init(&cb, 0, 0);
    CHECK(!cs_combo_update(&cb, 0xFFFFFFFFu, 100));

    CHECK(cs_strerror(CS_OK) != NULL && cs_strerror(-999) != NULL);

    test_default_text_and_combo_text();
}
