/*
 * Tests for the search engine.
 *
 * The main test compares the engine with a slow, obviously correct reference on
 * random memory: random widths, aligned or not, signed or not, unreadable pages,
 * several regions, ranges, small and large result limits (so that both the list
 * and the snapshot mode are used), and many narrowing steps.
 */
#include "harness.h"

/* ------------------------------------------------------------------ */
/* random numbers (so a failure can be repeated)                       */
/* ------------------------------------------------------------------ */
static uint64_t rng_state;
static uint32_t rnd(void)
{
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return (uint32_t)(x >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* ------------------------------------------------------------------ */
/* reference                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    uint64_t addr;
    uint32_t prev;
} rhit;
typedef struct {
    rhit *a;
    size_t n, cap;
} rlist;

static void rpush(rlist *l, uint64_t addr, uint32_t prev)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->a = (rhit *)realloc(l->a, l->cap * sizeof(rhit));
    }
    l->a[l->n].addr = addr;
    l->a[l->n].prev = prev;
    l->n++;
}

static void ref_first(fmem *m, const cs_options *o, bool known, uint32_t value, rlist *out)
{
    const int w = o->width;
    const uint64_t stp = o->aligned ? (uint64_t)w : 1;
    out->n = 0;
    for (int i = 0; i < m->n; i++) {
        const fregion *r = &m->r[i];
        if (!(r->flags & CS_REG_R)) continue;
        uint64_t lo = r->base, hi = r->base + r->size;
        if (o->range_lo > lo) lo = o->range_lo;
        if (o->range_hi && o->range_hi < hi) hi = o->range_hi;
        if (hi <= lo) continue;
        for (uint64_t p = (lo + stp - 1) / stp * stp; p + (uint64_t)w <= hi; p += stp) {
            if (!fm_readable(m, p, (size_t)w)) continue;
            uint32_t v = fm_get(m, p, w);
            if (!known || v == value) rpush(out, p, v);
        }
    }
}

static bool ref_pass(cs_cmp c, uint32_t cur, uint32_t prev, uint32_t value, int w, bool sgn)
{
    if (c == CS_CMP_EQ) return cur == value;
    if (c == CS_CMP_CHANGED) return cur != prev;
    if (c == CS_CMP_UNCHANGED) return cur == prev;
    int64_t a = sgn ? cs_sext(cur, w) : (int64_t)cur;
    int64_t b = sgn ? cs_sext(prev, w) : (int64_t)prev;
    return c == CS_CMP_INC ? a > b : a < b;
}

static void ref_next(fmem *m, const cs_options *o, cs_cmp c, uint32_t value, rlist *l)
{
    size_t k = 0;
    for (size_t i = 0; i < l->n; i++) {
        if (!fm_readable(m, l->a[i].addr, (size_t)o->width)) continue;
        uint32_t cur = fm_get(m, l->a[i].addr, o->width);
        if (!ref_pass(c, cur, l->a[i].prev, value, o->width, o->is_signed)) continue;
        l->a[k] = l->a[i];
        l->a[k].prev = cur;
        k++;
    }
    l->n = k;
}

/* Does the engine hold the same candidates as the reference? */
static bool same(const cs_session *s, const rlist *r, char *why, size_t cap)
{
    if (cs_count(s) != r->n) {
        snprintf(why, cap, "count %llu, reference %llu", (unsigned long long)cs_count(s), (unsigned long long)r->n);
        return false;
    }
    if (!cs_have_list(s)) return true; /* snapshot mode: only the count can be compared */
    uint64_t last = 0;
    for (size_t i = 0; i < r->n; i++) {
        cs_hit h;
        if (cs_result(s, i, &h) != CS_OK) {
            snprintf(why, cap, "cs_result(%zu) failed", i);
            return false;
        }
        if (i && h.addr <= last) {
            snprintf(why, cap, "results are not in ascending order at %zu", i);
            return false;
        }
        last = h.addr;
        if (h.addr != r->a[i].addr || h.prev != r->a[i].prev) {
            snprintf(why, cap, "result %zu: addr %llx prev %x, reference addr %llx prev %x", i, (unsigned long long)h.addr, h.prev,
                     (unsigned long long)r->a[i].addr, r->a[i].prev);
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* progress callback                                                   */
/* ------------------------------------------------------------------ */
typedef struct {
    int calls;
    uint64_t last_done;
    bool bad;
    int cancel_after;
    bool restart_ok; /* a known value search that outgrows the list starts over once */
} prog;

static int on_progress(void *u, uint64_t done, uint64_t total)
{
    prog *p = (prog *)u;
    p->calls++;
    if ((done < p->last_done && !p->restart_ok) || done > total) p->bad = true;
    p->last_done = done;
    return p->cancel_after && p->calls >= p->cancel_after;
}

static void prog_reset(prog *p, bool restart_ok)
{
    p->calls = 0;
    p->last_done = 0;
    p->bad = false;
    p->restart_ok = restart_ok;
}

/* ------------------------------------------------------------------ */
/* random memory layouts                                               */
/* ------------------------------------------------------------------ */
static void fill_random(fmem *m, int region, uint32_t zero_percent)
{
    fregion *r = &m->r[region];
    for (uint64_t i = 0; i < r->size; i++) {
        uint32_t x = rnd();
        r->data[i] = (x % 100 < zero_percent) ? 0 : (uint8_t)(x >> 8) % 6;
    }
}

static fmem *make_layout(int kind)
{
    fmem *m = fm_new();
    if (kind == 0) { /* small: several regions, one read-only, two adjacent, bad pages */
        int a = fm_add(m, 0x10000, 0x10000, CS_REG_R | CS_REG_W);
        int b = fm_add(m, 0x40000, 0x8000, CS_REG_R | CS_REG_W);
        fm_add(m, 0x80000, 0x4000, CS_REG_R);              /* read only: still searchable */
        fm_add(m, 0x84000, 0x4000, CS_REG_R | CS_REG_W);   /* directly behind it */
        fm_add(m, 0x90000, 0x2000, CS_REG_W);              /* not readable: must be skipped */
        fm_bad_page(m, a, 3);
        fm_bad_page(m, b, 0);
        fm_bad_page(m, b, 5);
    } else if (kind == 1) { /* big: crosses the 1 MB read chunks, bad pages at the chunk borders */
        int a = fm_add(m, 0x1000000, 0x280000, CS_REG_R | CS_REG_W); /* 2.5 MB */
        fm_add(m, 0x2000000, 0x3000, CS_REG_R | CS_REG_W);
        fm_bad_page(m, a, 255); /* just below 1 MB */
        fm_bad_page(m, a, 256); /* just above 1 MB */
        fm_bad_page(m, a, 511); /* just below 2 MB */
    } else { /* tiny */
        fm_add(m, 0x5000, 0x1000, CS_REG_R | CS_REG_W);
    }
    for (int i = 0; i < m->n; i++) fill_random(m, i, kind == 1 ? 40 : 60);
    return m;
}

static void mutate(fmem *m, const cs_options *o, const rlist *cands)
{
    const int w = o->width;
    uint32_t k = 1 + rnd_n(10);
    for (uint32_t i = 0; i < k; i++) {
        uint64_t addr;
        if (cands->n && rnd_n(100) < 70) {
            addr = cands->a[rnd_n((uint32_t)cands->n)].addr;
        } else {
            const fregion *r = &m->r[rnd_n((uint32_t)m->n)];
            addr = r->base + rnd_n((uint32_t)(r->size - 4));
        }
        uint32_t cur = fm_get(m, addr, w), nv;
        switch (rnd_n(5)) {
        case 0: nv = cur + 1 + rnd_n(5); break;
        case 1: nv = cur - 1 - rnd_n(5); break;
        case 2: nv = cur; break;
        case 3: nv = rnd_n(8); break;
        default: nv = rnd(); break;
        }
        fm_put(m, addr, w, nv & cs_mask(w));
    }
}

static void run_case(int kind, uint32_t seed, int *failures)
{
    rng_state = 0x9E3779B97F4A7C15ull ^ ((uint64_t)seed * 0x100000001B3ull) ^ 0x1234567;
    for (int i = 0; i < 5; i++) rnd();

    fmem *m = make_layout(kind);
    cs_mem_ops ops = fm_ops(m);
    cs_session *s = cs_new(&ops);
    CHECK(s != NULL);
    if (!s) return;

    cs_options o = cs_default_options();
    static const int widths[3] = {1, 2, 4};
    o.width = widths[rnd_n(3)];
    o.aligned = rnd_n(3) != 0;
    o.is_signed = rnd_n(2) != 0;
    static const size_t limits[4] = {40, 600, 5000, 1000000};
    o.max_results = limits[rnd_n(4)];
    if (rnd_n(3) == 0) {
        const fregion *r = &m->r[rnd_n((uint32_t)(m->n > 1 ? 2 : 1))];
        o.range_lo = r->base + rnd_n((uint32_t)(r->size / 2));
        o.range_hi = rnd_n(2) ? o.range_lo + 1 + rnd_n((uint32_t)(r->size)) : 0;
    }
    CHECK_INT(cs_set_options(s, &o), CS_OK);

    prog pg = {0, 0, false, 0, false};
    cs_set_progress(s, on_progress, &pg);

    rlist ref = {0, 0, 0};
    char why[200];
    bool known = rnd_n(2) != 0;
    uint32_t value = 0;
    int rc;
    if (known) {
        const fregion *r = &m->r[0];
        value = fm_get(m, r->base + rnd_n((uint32_t)(r->size - 8)), o.width); /* a value that exists somewhere */
        if (rnd_n(4) == 0) value = rnd_n(3); /* or a very common one */
        prog_reset(&pg, true);
        rc = cs_first_scan_value(s, value);
    } else {
        prog_reset(&pg, false);
        rc = cs_first_scan_unknown(s);
    }
    ref_first(m, &o, known, value, &ref);

    /* a known search with too many matches may legitimately be refused only when the snapshot cannot hold it */
    if (rc != CS_OK) {
        printf("  case kind=%d seed=%u: first scan returned %d (%s)\n", kind, seed, rc, cs_strerror(rc));
        (*failures)++;
        g_fail++;
        g_checks++;
        goto done;
    }
    g_checks++;
    if (!same(s, &ref, why, sizeof(why))) {
        printf("FAIL kind=%d seed=%u width=%d aligned=%d signed=%d max=%zu known=%d: first scan: %s\n", kind, seed, o.width, o.aligned,
               o.is_signed, o.max_results, known, why);
        (*failures)++;
        g_fail++;
        goto done;
    }
    CHECK(m->begins == m->ends);
    CHECK(!pg.bad);

    int steps = 3 + (int)rnd_n(4);
    for (int st = 0; st < steps && ref.n > 0; st++) {
        mutate(m, &o, &ref);
        cs_cmp c = (cs_cmp)rnd_n(5);
        uint32_t v = 0;
        if (c == CS_CMP_EQ) {
            if (ref.n && rnd_n(100) < 75)
                v = fm_get(m, ref.a[rnd_n((uint32_t)ref.n)].addr, o.width);
            else
                v = rnd_n(8);
        }
        prog_reset(&pg, false);
        rc = cs_next_scan(s, c, v);
        ref_next(m, &o, c, v, &ref);
        g_checks++;
        if (rc != CS_OK) {
            printf("FAIL kind=%d seed=%u step=%d: next scan returned %d\n", kind, seed, st, rc);
            (*failures)++;
            g_fail++;
            break;
        }
        if (!same(s, &ref, why, sizeof(why))) {
            printf("FAIL kind=%d seed=%u width=%d aligned=%d signed=%d max=%zu known=%d step=%d cmp=%d value=%u: %s\n", kind, seed, o.width,
                   o.aligned, o.is_signed, o.max_results, known, st, (int)c, v, why);
            (*failures)++;
            g_fail++;
            break;
        }
        CHECK(m->begins == m->ends);
        CHECK(!pg.bad);
    }
done:
    free(ref.a);
    cs_free(s);
    fm_free(m);
}

/* ------------------------------------------------------------------ */
/* readable, hand made checks                                          */
/* ------------------------------------------------------------------ */
static void test_hp_story(void)
{
    /* The classic use: find health, lose some, narrow down. */
    fmem *m = fm_new();
    fm_add(m, 0x100000, 0x4000, CS_REG_R | CS_REG_W);
    const uint64_t HP = 0x100200, DECOY1 = 0x100800, DECOY2 = 0x101000, OTHER = 0x102000;
    fm_put(m, HP, 4, 100);
    fm_put(m, DECOY1, 4, 100);
    fm_put(m, DECOY2, 4, 100);
    fm_put(m, OTHER, 4, 7);
    cs_mem_ops ops = fm_ops(m);
    cs_session *s = cs_new(&ops);

    CHECK_INT(cs_first_scan_value(s, 100), CS_OK);
    CHECK(cs_active(s));
    CHECK_INT(cs_count(s), 3);
    CHECK(cs_have_list(s));
    cs_hit h;
    CHECK_INT(cs_result(s, 0, &h), CS_OK); CHECK_INT(h.addr, HP); CHECK_INT(h.prev, 100);
    CHECK_INT(cs_result(s, 3, &h), CS_ERR_NOTFOUND);

    fm_put(m, HP, 4, 85); /* took damage; decoys stay */
    CHECK_INT(cs_next_scan(s, CS_CMP_DEC, 0), CS_OK);
    CHECK_INT(cs_count(s), 1);
    CHECK_INT(cs_result(s, 0, &h), CS_OK); CHECK_INT(h.addr, HP); CHECK_INT(h.prev, 85);

    fm_put(m, HP, 4, 60);
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK); /* it changed: no longer unchanged */
    CHECK_INT(cs_count(s), 0);
    CHECK(cs_active(s)); /* still a search, just empty */
    cs_free(s);

    /* again, narrowing with Equal */
    s = cs_new(&ops);
    fm_put(m, HP, 4, 100);
    CHECK_INT(cs_first_scan_value(s, 100), CS_OK);
    CHECK_INT(cs_count(s), 3);
    fm_put(m, HP, 4, 73);
    CHECK_INT(cs_next_scan(s, CS_CMP_EQ, 73), CS_OK);
    CHECK_INT(cs_count(s), 1);
    CHECK_INT(cs_next_scan(s, CS_CMP_CHANGED, 0), CS_OK); /* nothing changed since the last search */
    CHECK_INT(cs_count(s), 0);
    cs_reset(s);
    CHECK(!cs_active(s));
    CHECK_INT(cs_count(s), 0);
    CHECK_INT(cs_next_scan(s, CS_CMP_EQ, 1), CS_ERR_STATE);

    /* unknown value: everything is a candidate first */
    CHECK_INT(cs_first_scan_unknown(s), CS_OK);
    CHECK_INT(cs_count(s), 0x4000 / 4);
    CHECK(cs_have_list(s) == (cs_count(s) <= cs_get_options(s)->max_results));
    fm_put(m, HP, 4, 50);
    CHECK_INT(cs_next_scan(s, CS_CMP_CHANGED, 0), CS_OK);
    CHECK_INT(cs_count(s), 1);
    cs_free(s);
    fm_free(m);
}

static void test_signed(void)
{
    fmem *m = fm_new();
    fm_add(m, 0x1000, 0x1000, CS_REG_R | CS_REG_W);
    fm_put(m, 0x1000, 1, 250); /* 0xFA = -6 when signed */
    cs_mem_ops ops = fm_ops(m);
    cs_options o = cs_default_options();
    o.width = 1;
    o.aligned = false;
    for (int sgn = 0; sgn < 2; sgn++) {
        o.is_signed = sgn != 0;
        cs_session *s = cs_new(&ops);
        CHECK_INT(cs_set_options(s, &o), CS_OK);
        CHECK_INT(cs_first_scan_value(s, 250), CS_OK);
        CHECK_INT(cs_count(s), 1);
        fm_put(m, 0x1000, 1, 5);
        CHECK_INT(cs_next_scan(s, CS_CMP_INC, 0), CS_OK);
        CHECK_INT(cs_count(s), sgn ? 1 : 0); /* 5 is larger than -6, smaller than 250 */
        cs_free(s);
        fm_put(m, 0x1000, 1, 250);
    }
    fm_free(m);
}

static void test_limits_and_errors(void)
{
    /* no regions at all */
    fmem *m0 = fm_new();
    cs_mem_ops ops0 = fm_ops(m0);
    cs_session *s = cs_new(&ops0);
    CHECK_INT(cs_first_scan_value(s, 1), CS_OK);
    CHECK_INT(cs_count(s), 0);
    CHECK_INT(cs_first_scan_unknown(s), CS_OK);
    CHECK_INT(cs_count(s), 0);
    cs_free(s);
    fm_free(m0);

    fmem *m = fm_new();
    fm_add(m, 0x10000, 0x10000, CS_REG_R | CS_REG_W); /* 64 KB of zeros: 16384 equal 32-bit values */
    cs_mem_ops ops = fm_ops(m);
    s = cs_new(&ops);
    cs_options o = cs_default_options();
    o.max_results = 100;
    CHECK_INT(cs_set_options(s, &o), CS_OK);

    /* too many matches for the list: falls back to a snapshot, can still be narrowed */
    CHECK_INT(cs_first_scan_value(s, 0), CS_OK);
    CHECK_INT(cs_count(s), 0x10000 / 4);
    CHECK(!cs_have_list(s));
    cs_hit h;
    CHECK_INT(cs_result(s, 0, &h), CS_ERR_STATE);
    for (int i = 0; i < 40; i++) fm_put(m, 0x10000 + (uint64_t)i * 64, 4, 9);
    CHECK_INT(cs_next_scan(s, CS_CMP_CHANGED, 0), CS_OK);
    CHECK_INT(cs_count(s), 40);
    CHECK(cs_have_list(s)); /* few enough: the list is back */
    CHECK_INT(cs_result(s, 39, &h), CS_OK);
    CHECK_INT(h.addr, 0x10000 + 39 * 64); CHECK_INT(h.prev, 9);

    /* options cannot change in the middle of a search */
    CHECK_INT(cs_set_options(s, &o), CS_ERR_STATE);
    cs_reset(s);
    CHECK_INT(cs_set_options(s, &o), CS_OK);
    cs_options bad = o;
    bad.width = 3;
    CHECK_INT(cs_set_options(s, &bad), CS_ERR_ARG);
    bad = o; bad.max_results = 0;
    CHECK_INT(cs_set_options(s, &bad), CS_ERR_ARG);
    bad = o; bad.range_lo = 100; bad.range_hi = 50;
    CHECK_INT(cs_set_options(s, &bad), CS_ERR_RANGE);

    /* snapshot limit smaller than the memory: unknown search refuses; known search with too many matches too */
    o.max_snapshot = 1000;
    CHECK_INT(cs_set_options(s, &o), CS_OK);
    CHECK_INT(cs_first_scan_unknown(s), CS_ERR_TOO_BIG);
    CHECK(!cs_active(s));
    CHECK_INT(cs_first_scan_value(s, 0), CS_ERR_TOO_MANY);
    CHECK(!cs_active(s));
    CHECK_INT(cs_first_scan_value(s, 9), CS_OK); /* a rare value works */
    CHECK_INT(cs_count(s), 40);
    cs_free(s);

    /* cancelling */
    s = cs_new(&ops);
    prog pg = {0, 0, false, 1, true};
    cs_set_progress(s, on_progress, &pg);
    CHECK_INT(cs_first_scan_value(s, 9), CS_ERR_CANCEL);
    CHECK(!cs_active(s));
    CHECK_INT(m->begins, m->ends);
    pg.cancel_after = 0;
    CHECK_INT(cs_first_scan_value(s, 9), CS_OK);
    CHECK_INT(cs_count(s), 40);
    pg.cancel_after = 1; pg.calls = 0;
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK); /* tiny list: no progress call is made */
    CHECK_INT(cs_count(s), 40);
    cs_free(s);

    /* cancelling a snapshot search leaves it usable */
    s = cs_new(&ops);
    CHECK_INT(cs_first_scan_unknown(s), CS_OK);
    uint64_t before = cs_count(s);
    pg = (prog){0, 0, false, 1, false};
    cs_set_progress(s, on_progress, &pg);
    int rc = cs_next_scan(s, CS_CMP_UNCHANGED, 0);
    CHECK_INT(rc, CS_ERR_CANCEL);
    CHECK(cs_count(s) <= before);
    CHECK(cs_active(s));
    pg.cancel_after = 0;
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK);
    cs_free(s);
    fm_free(m);

    /* null and bad arguments */
    CHECK(cs_new(NULL) == NULL);
    CHECK_INT(cs_first_scan_value(NULL, 1), CS_ERR_ARG);
    CHECK_INT(cs_first_scan_unknown(NULL), CS_ERR_ARG);
    CHECK_INT(cs_next_scan(NULL, CS_CMP_EQ, 1), CS_ERR_ARG);
    CHECK_INT(cs_count(NULL), 0);
    CHECK(!cs_active(NULL));
    cs_free(NULL);
    cs_reset(NULL);
}


/* Memory that disappears between two searches must drop out of the results. */
static void test_vanishing_memory(void)
{
    for (int mode = 0; mode < 2; mode++) {
        fmem *m = fm_new();
        fm_add(m, 0x100000, 0x4000, CS_REG_R | CS_REG_W);
        const uint64_t A = 0x100000, B = 0x101000, C = 0x102000;
        fm_put(m, A, 4, 100);
        fm_put(m, B, 4, 100);
        fm_put(m, C, 4, 100);
        cs_mem_ops ops = fm_ops(m);
        cs_session *s = cs_new(&ops);
        cs_options o = cs_default_options();
        o.max_results = mode == 0 ? 1000 : 1; /* list mode, then snapshot mode */
        CHECK_INT(cs_set_options(s, &o), CS_OK);
        CHECK_INT(cs_first_scan_value(s, 100), CS_OK);
        CHECK_INT(cs_count(s), 3);
        CHECK(cs_have_list(s) == (mode == 0));

        fm_bad_page(m, 0, 1); /* B's page can no longer be read */
        fm_put(m, A, 4, 101);
        fm_put(m, C, 4, 102);
        fm_put(m, B, 4, 103); /* changed too, but nobody can see it */
        CHECK_INT(cs_next_scan(s, CS_CMP_CHANGED, 0), CS_OK);
        CHECK_INT(cs_count(s), 2);
        if (cs_have_list(s)) {
            cs_hit h;
            CHECK_INT(cs_result(s, 0, &h), CS_OK); CHECK_INT(h.addr, A); CHECK_INT(h.prev, 101);
            CHECK_INT(cs_result(s, 1, &h), CS_OK); CHECK_INT(h.addr, C); CHECK_INT(h.prev, 102);
        }
        /* once gone it stays gone, even if the page comes back */
        m->r[0].bad[1] = 0;
        fm_put(m, A, 4, 7);
        fm_put(m, B, 4, 8);
        CHECK_INT(cs_next_scan(s, CS_CMP_CHANGED, 0), CS_OK);
        CHECK_INT(cs_count(s), 1);
        cs_free(s);
        fm_free(m);
    }
}


/* One region runs out of candidates while another still has many: the first gives its memory back. */
static void test_slab_runs_dry(void)
{
    fmem *m = fm_new();
    fm_add(m, 0x10000, 0x10000, CS_REG_R | CS_REG_W); /* A */
    fm_add(m, 0x40000, 0x10000, CS_REG_R | CS_REG_W); /* B */
    cs_mem_ops ops = fm_ops(m);
    cs_session *s = cs_new(&ops);
    cs_options o = cs_default_options();
    o.max_results = 100;
    CHECK_INT(cs_set_options(s, &o), CS_OK);
    CHECK_INT(cs_first_scan_unknown(s), CS_OK);
    CHECK_INT(cs_count(s), 2 * 0x10000 / 4);
    CHECK(!cs_have_list(s));

    for (uint64_t a = 0x10000; a < 0x20000; a += 4) fm_put(m, a, 4, 1); /* everything in A changes */
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK);
    CHECK_INT(cs_count(s), 0x10000 / 4); /* B is left */
    CHECK(!cs_have_list(s));

    for (uint64_t a = 0x40000; a < 0x50000; a += 4)
        if (a >= 0x40000 + 50 * 4) fm_put(m, a, 4, 2); /* all but the first 50 words of B change */
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK);
    CHECK_INT(cs_count(s), 50);
    CHECK(cs_have_list(s));
    cs_hit h;
    CHECK_INT(cs_result(s, 0, &h), CS_OK); CHECK_INT(h.addr, 0x40000);
    CHECK_INT(cs_result(s, 49, &h), CS_OK); CHECK_INT(h.addr, 0x40000 + 49 * 4);
    cs_free(s);

    /* same, but the search is cut short in the middle: the counts must stay in step */
    s = cs_new(&ops);
    CHECK_INT(cs_set_options(s, &o), CS_OK);
    for (uint64_t a = 0x10000; a < 0x20000; a += 4) fm_put(m, a, 4, 0);
    CHECK_INT(cs_first_scan_unknown(s), CS_OK);
    prog pg = {0, 0, false, 2, false}; /* stop in the second slab */
    cs_set_progress(s, on_progress, &pg);
    for (uint64_t a = 0x10000; a < 0x20000; a += 4) fm_put(m, a, 4, 3);
    int rc = cs_next_scan(s, CS_CMP_CHANGED, 0);
    CHECK_INT(rc, CS_ERR_CANCEL);
    CHECK(cs_active(s));
    uint64_t left = cs_count(s);
    CHECK(left >= 0x10000 / 4 && left <= 2 * 0x10000 / 4);
    pg.cancel_after = 0;
    CHECK_INT(cs_next_scan(s, CS_CMP_UNCHANGED, 0), CS_OK); /* usable afterwards */
    cs_free(s);
    fm_free(m);
}

/* A backend that keeps returning the same region must not hang the engine. */
static int stuck_next(void *ctx, uint64_t addr, cs_region *out)
{
    (void)ctx; (void)addr;
    out->base = 0x1000;
    out->size = 0x1000;
    out->flags = CS_REG_R;
    return 0;
}
static int stuck_read(void *ctx, uint64_t addr, void *dst, size_t len)
{
    (void)ctx; (void)addr;
    memset(dst, 0, len);
    return 0;
}

static void test_bad_backend(void)
{
    cs_mem_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.next_region = stuck_next;
    ops.read = stuck_read;
    cs_session *s = cs_new(&ops);
    CHECK(s != NULL);
    CHECK_INT(cs_first_scan_value(s, 0), CS_OK);
    CHECK_INT(cs_count(s), 0x1000 / 4); /* the region is seen once */
    cs_free(s);

    memset(&ops, 0, sizeof(ops));
    CHECK(cs_new(&ops) == NULL); /* missing functions */
}

/* ------------------------------------------------------------------ */
/* running out of memory                                               */
/* ------------------------------------------------------------------ */

/*
 * Plays a search story while the allocator runs dry after fail_after calls
 * (-1 = never). The engine may answer CS_ERR_NOMEM, and nothing else. The
 * result is the number of matches at the end, or -1 if memory ran out on the
 * way. Either way the session must still be usable once memory is back, and
 * nothing may be left behind.
 *
 *   which 0: a long result list (the list grows several times)
 *   which 1: too many matches for the list, so memory is copied; later the
 *            number of matches shrinks and the copy turns into a list
 *   which 2: unknown first value over two regions
 */
static bool oom_ok(int rc, bool *ran_out)
{
    if (rc == CS_OK) return true;
    if (rc == CS_ERR_NOMEM) {
        *ran_out = true;
        return true;
    }
    return false;
}

static long long oom_story(int which, long fail_after)
{
    const uint64_t A = 0x100000, B = 0x140000;
    const uint64_t size = which == 2 ? 0x8000 : 0x10000;
    fmem *m = fm_new();
    fm_add(m, A, size, CS_REG_R | CS_REG_W);
    if (which == 2) fm_add(m, B, size, CS_REG_R | CS_REG_W);
    for (uint64_t a = A; a < A + size; a += 4) fm_put(m, a, 4, 5);
    if (which == 2)
        for (uint64_t a = B; a < B + size; a += 4) fm_put(m, a, 4, 9);

    cs_mem_ops ops = fm_ops(m);
    g_al.fail_after = fail_after;
    cs_session *s = cs_new(&ops);
    CHECK(s != NULL);
    cs_options o = cs_default_options();
    o.max_results = which == 0 ? 100000 : 100;
    CHECK_INT(cs_set_options(s, &o), CS_OK);

    bool ran_out = false;
    long long result = -1;
    int rc;
    if (which == 0) {
        rc = cs_first_scan_value(s, 5);
        CHECK(oom_ok(rc, &ran_out));
        if (!ran_out) {
            for (uint64_t a = A; a < A + size; a += 8) fm_put(m, a, 4, 6);
            rc = cs_next_scan(s, CS_CMP_EQ, 6);
            CHECK(oom_ok(rc, &ran_out));
        }
        if (!ran_out) {
            rc = cs_next_scan(s, CS_CMP_UNCHANGED, 0);
            CHECK(oom_ok(rc, &ran_out));
        }
    } else if (which == 1) {
        rc = cs_first_scan_value(s, 5);
        CHECK(oom_ok(rc, &ran_out));
        if (!ran_out) {
            CHECK(!cs_have_list(s));
            for (uint64_t a = A; a < A + size; a += 8) fm_put(m, a, 4, 6);
            rc = cs_next_scan(s, CS_CMP_EQ, 6);
            CHECK(oom_ok(rc, &ran_out));
        }
        if (!ran_out) {
            for (uint64_t a = A, i = 0; a < A + size; a += 4, i++)
                if (!(i < 100 && i % 2 == 0)) fm_put(m, a, 4, 7);
            rc = cs_next_scan(s, CS_CMP_EQ, 6);
            CHECK(oom_ok(rc, &ran_out));
        }
    } else {
        rc = cs_first_scan_unknown(s);
        CHECK(oom_ok(rc, &ran_out));
        if (!ran_out) {
            for (uint64_t a = A; a < A + 60 * 4; a += 4) fm_put(m, a, 4, 6);
            rc = cs_next_scan(s, CS_CMP_CHANGED, 0);
            CHECK(oom_ok(rc, &ran_out));
        }
        if (!ran_out) {
            rc = cs_next_scan(s, CS_CMP_UNCHANGED, 0);
            CHECK(oom_ok(rc, &ran_out));
        }
    }
    if (!ran_out) result = (long long)cs_count(s);

    /* memory is back: the session starts over without trouble */
    g_al.fail_after = -1;
    cs_reset(s);
    CHECK(!cs_active(s));
    CHECK_INT(cs_count(s), 0);
    CHECK_INT(which == 2 ? cs_first_scan_unknown(s) : cs_first_scan_value(s, 7), CS_OK);
    CHECK(cs_active(s));

    cs_free(s);
    fm_free(m);
    CHECK_INT(g_al.live, 0);
    CHECK_INT(g_al.bad, 0);
    return result;
}

static void test_out_of_memory(void)
{
    for (int which = 0; which < 3; which++) {
        long long want = oom_story(which, -1);
        CHECK(want > 0);
        bool saw_nomem = false, saw_done = false;
        for (long n = 0; n < 400 && !saw_done; n++) {
            long long got = oom_story(which, n);
            if (got < 0) {
                saw_nomem = true;
            } else {
                CHECK_INT(got, want); /* enough memory: the same answer */
                saw_done = true;
            }
        }
        CHECK(saw_nomem);
        CHECK(saw_done);
    }
    CHECK_INT(oom_story(0, -1), 8192);
    CHECK_INT(oom_story(1, -1), 50);
    CHECK_INT(oom_story(2, -1), 60);
}

void test_scan(void)
{
    test_hp_story();
    test_signed();
    test_limits_and_errors();
    test_vanishing_memory();
    test_slab_runs_dry();
    test_bad_backend();
    test_out_of_memory();

    int failures = 0;
    int cases = 0;
    for (uint32_t seed = 1; seed <= 250 && failures < 5; seed++) {
        run_case(0, seed, &failures);
        cases++;
    }
    for (uint32_t seed = 1; seed <= 40 && failures < 5; seed++) {
        run_case(2, seed, &failures);
        cases++;
    }
    for (uint32_t seed = 1; seed <= 24 && failures < 5; seed++) {
        run_case(1, seed, &failures);
        cases++;
    }
    printf("  scan: %d random cases compared with the reference, %d failure(s)\n", cases, failures);
}
