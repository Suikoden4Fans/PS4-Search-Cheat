/*
 * cs_scan.c - the search session
 *
 * Two ways of remembering candidates:
 *   list   an array of (address, last value). Used whenever the number of
 *          candidates fits in max_results.
 *   slabs  a copy of the searched memory plus one bit per candidate. Used for
 *          "unknown value" searches and when a known value matches too many
 *          places for the list. Turns into a list as soon as the number of
 *          candidates is small enough.
 */
#include "cs_internal.h"

#include <stdlib.h>
#include <string.h>

#define CHUNK_BYTES (1u << 20)
#define PAGE_BYTES 4096u

typedef struct {
    uint64_t base;   /* address of snap[0]           */
    uint64_t first;  /* address of slot 0            */
    uint64_t len;    /* bytes in snap                */
    uint64_t nslots; /* candidate positions          */
    uint64_t ncand;  /* bits set                     */
    uint8_t *snap;
    uint8_t *bits;
} slab;

typedef struct {
    uint64_t lo, hi; /* [lo, hi) */
} span;

enum { MODE_NONE = 0, MODE_LIST = 1, MODE_SLABS = 2 };

struct cs_session {
    cs_mem_ops ops;
    cs_options opt;
    int mode;

    cs_hit *hits;
    size_t nhits, caphits;

    slab *slabs;
    size_t nslabs;
    uint64_t ncand;

    cs_progress_fn prog;
    void *prog_user;
    uint8_t *tmp;
    uint64_t done, total;
};

/* ------------------------------------------------------------------ */
/* setup                                                               */
/* ------------------------------------------------------------------ */
cs_options cs_default_options(void)
{
    cs_options o;
    memset(&o, 0, sizeof(o));
    o.width = 4;
    o.aligned = true;
    o.max_results = 500000;
    o.max_snapshot = (size_t)128 << 20;
    return o;
}

cs_session *cs_new(const cs_mem_ops *ops)
{
    if (!ops || !ops->next_region || !ops->read) return NULL;
    cs_session *s = (cs_session *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->ops = *ops;
    s->opt = cs_default_options();
    return s;
}

static size_t bits_bytes(const slab *sl) { return (size_t)((sl->nslots + 7) / 8); }

static void free_slabs(cs_session *s)
{
    for (size_t i = 0; i < s->nslabs; i++) {
        cs_big_free(s->slabs[i].snap, (size_t)s->slabs[i].len);
        cs_big_free(s->slabs[i].bits, bits_bytes(&s->slabs[i]));
    }
    free(s->slabs);
    s->slabs = NULL;
    s->nslabs = 0;
    s->ncand = 0;
}

static void free_results(cs_session *s)
{
    cs_big_free(s->hits, s->caphits * sizeof(*s->hits));
    s->hits = NULL;
    s->nhits = s->caphits = 0;
    free_slabs(s);
    s->mode = MODE_NONE;
}

void cs_reset(cs_session *s)
{
    if (s) free_results(s);
}

void cs_free(cs_session *s)
{
    if (!s) return;
    free_results(s);
    cs_big_free(s->tmp, CHUNK_BYTES + 8);
    free(s);
}

void cs_set_progress(cs_session *s, cs_progress_fn fn, void *user)
{
    if (!s) return;
    s->prog = fn;
    s->prog_user = user;
}

int cs_set_options(cs_session *s, const cs_options *o)
{
    if (!s || !o) return CS_ERR_ARG;
    if (s->mode != MODE_NONE) return CS_ERR_STATE;
    if (!cs_width_ok(o->width) || o->max_results == 0 || o->max_snapshot == 0) return CS_ERR_ARG;
    if (o->range_hi != 0 && o->range_hi <= o->range_lo) return CS_ERR_RANGE;
    s->opt = *o;
    return CS_OK;
}

const cs_options *cs_get_options(const cs_session *s) { return s ? &s->opt : NULL; }
bool cs_active(const cs_session *s) { return s && s->mode != MODE_NONE; }
bool cs_have_list(const cs_session *s) { return s && s->mode == MODE_LIST; }

uint64_t cs_count(const cs_session *s)
{
    if (!s) return 0;
    if (s->mode == MODE_LIST) return s->nhits;
    if (s->mode == MODE_SLABS) return s->ncand;
    return 0;
}

int cs_result(const cs_session *s, size_t index, cs_hit *out)
{
    if (!s || !out) return CS_ERR_ARG;
    if (s->mode != MODE_LIST) return CS_ERR_STATE;
    if (index >= s->nhits) return CS_ERR_NOTFOUND;
    *out = s->hits[index];
    return CS_OK;
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static uint64_t step_of(const cs_session *s) { return s->opt.aligned ? (uint64_t)s->opt.width : 1u; }

static bool cmp_pass(cs_cmp cmp, uint32_t cur, uint32_t prev, uint32_t value, int w, bool sgn)
{
    switch (cmp) {
    case CS_CMP_EQ: return cur == value;
    case CS_CMP_INC: return sgn ? cs_sext(cur, w) > cs_sext(prev, w) : cur > prev;
    case CS_CMP_DEC: return sgn ? cs_sext(cur, w) < cs_sext(prev, w) : cur < prev;
    case CS_CMP_CHANGED: return cur != prev;
    case CS_CMP_UNCHANGED: return cur == prev;
    }
    return false;
}

static int report(cs_session *s)
{
    if (s->prog && s->prog(s->prog_user, s->done, s->total)) return CS_ERR_CANCEL;
    return CS_OK;
}

/*
 * Next region of interest at or after *cursor, clipped to the range from the
 * options and aligned. Returns 0 and fills *out, or 1 when there are no more.
 */
static int next_span(cs_session *s, uint64_t *cursor, span *out)
{
    const uint64_t step = step_of(s);
    const uint64_t rlo = s->opt.range_lo;
    const uint64_t rhi = s->opt.range_hi ? s->opt.range_hi : UINT64_MAX;

    for (;;) {
        cs_region r;
        if (s->ops.next_region(s->ops.ctx, *cursor, &r) != 0) return 1;
        if (r.size == 0) return 1;
        uint64_t end = r.base + r.size;
        if (end < r.base) end = UINT64_MAX;
        if (end <= *cursor) return 1; /* backend does not move forward: stop */
        uint64_t lo = r.base > *cursor ? r.base : *cursor;
        *cursor = end;
        if (!(r.flags & CS_REG_R)) continue;
        if (lo < rlo) lo = rlo;
        if (end > rhi) end = rhi;
        if (end <= lo) {
            if (*cursor >= rhi) return 1;
            continue;
        }
        lo = (lo + step - 1) / step * step;
        if (lo >= end || end - lo < (uint64_t)s->opt.width) continue;
        out->lo = lo;
        out->hi = end;
        return 0;
    }
}

static uint64_t spans_total(cs_session *s)
{
    uint64_t cur = 0, tot = 0;
    span sp;
    while (next_span(s, &cur, &sp) == 0) tot += sp.hi - sp.lo;
    return tot;
}

static int scan_begin(cs_session *s)
{
    if (!s->tmp) {
        s->tmp = (uint8_t *)cs_big_alloc(CHUNK_BYTES + 8);
        if (!s->tmp) return CS_ERR_NOMEM;
    }
    if (s->ops.begin) s->ops.begin(s->ops.ctx);
    s->done = 0;
    s->total = 0;
    return CS_OK;
}

static void scan_end(cs_session *s)
{
    if (s->ops.end) s->ops.end(s->ops.ctx);
    cs_big_free(s->tmp, CHUNK_BYTES + 8);
    s->tmp = NULL;
}

/*
 * Read [sp.lo, sp.hi) piece by piece. cb is called with a buffer that holds
 * bytes starting at address a; it must look at the positions p (multiples of
 * the step) with a <= p < limit and p + width <= a + n. A piece that cannot be
 * read is skipped (page by page).
 */
typedef int (*piece_cb)(void *u, uint64_t a, const uint8_t *buf, size_t n, uint64_t limit, bool final_piece);

static int for_each_piece(cs_session *s, span sp, piece_cb cb, void *u)
{
    const int w = s->opt.width;
    const uint64_t step = step_of(s);
    const uint64_t last = sp.hi - (uint64_t)w;
    const uint64_t maxpos = CHUNK_BYTES / step;
    uint64_t pos = sp.lo;

    while (pos <= last) {
        uint64_t npos = (last - pos) / step + 1;
        if (npos > maxpos) npos = maxpos;
        const uint64_t limit = pos + npos * step;
        const size_t n = (size_t)((npos - 1) * step + (uint64_t)w);
        const bool final_chunk = limit > last;
        int rc = CS_OK;

        if (s->ops.read(s->ops.ctx, pos, s->tmp, n) == 0) {
            rc = cb(u, pos, s->tmp, n, limit, final_chunk);
        } else {
            uint64_t p = pos;
            while (p < limit && rc == CS_OK) {
                uint64_t pe = (p / PAGE_BYTES + 1) * PAGE_BYTES;
                if (pe > limit) pe = limit;
                size_t body = (size_t)(pe - p);
                size_t nb = body + (size_t)(w - 1);
                if (p + nb > sp.hi) nb = (size_t)(sp.hi - p);
                int r = nb >= (size_t)w ? s->ops.read(s->ops.ctx, p, s->tmp, nb) : -1;
                if (r != 0 && nb > body) {
                    nb = body;
                    r = nb >= (size_t)w ? s->ops.read(s->ops.ctx, p, s->tmp, nb) : -1;
                }
                if (r == 0) rc = cb(u, p, s->tmp, nb, pe, pe == limit && final_chunk);
                p = pe;
            }
        }
        if (rc != CS_OK) return rc;
        s->done += limit - pos;
        if (report(s) != CS_OK) return CS_ERR_CANCEL;
        pos = limit;
    }
    return CS_OK;
}

/* ------------------------------------------------------------------ */
/* list mode                                                           */
/* ------------------------------------------------------------------ */
static int push_hit(cs_session *s, uint64_t addr, uint32_t prev)
{
    if (s->nhits >= s->opt.max_results) return CS_ERR_TOO_MANY;
    if (s->nhits == s->caphits) {
        size_t nc = s->caphits ? s->caphits * 2 : 1024;
        if (nc > s->opt.max_results) nc = s->opt.max_results;
        cs_hit *nh = (cs_hit *)cs_big_alloc(nc * sizeof(*nh));
        if (!nh) return CS_ERR_NOMEM;
        if (s->nhits) memcpy(nh, s->hits, s->nhits * sizeof(*nh));
        cs_big_free(s->hits, s->caphits * sizeof(*nh));
        s->hits = nh;
        s->caphits = nc;
    }
    s->hits[s->nhits].addr = addr;
    s->hits[s->nhits].prev = prev;
    s->hits[s->nhits].pad_ = 0;
    s->nhits++;
    return CS_OK;
}

typedef struct {
    cs_session *s;
    uint32_t value;
} list_ctx;

static int cb_list_known(void *u, uint64_t a, const uint8_t *buf, size_t n, uint64_t limit, bool fin)
{
    list_ctx *c = (list_ctx *)u;
    cs_session *s = c->s;
    const int w = s->opt.width;
    const uint64_t step = step_of(s);
    (void)fin;
    for (uint64_t p = a; p < limit && p + (uint64_t)w <= a + n; p += step) {
        if (cs_load(buf + (p - a), w) == c->value) {
            int rc = push_hit(s, p, c->value);
            if (rc != CS_OK) return rc;
        }
    }
    return CS_OK;
}

static int first_known_list(cs_session *s, uint32_t value)
{
    list_ctx c = {s, value};
    uint64_t cur = 0;
    span sp;
    s->total = spans_total(s);
    while (next_span(s, &cur, &sp) == 0) {
        int rc = for_each_piece(s, sp, cb_list_known, &c);
        if (rc != CS_OK) return rc;
    }
    s->mode = MODE_LIST;
    return CS_OK;
}

static int next_list(cs_session *s, cs_cmp cmp, uint32_t value)
{
    const int w = s->opt.width;
    size_t k = 0, i = 0;
    uint8_t b[4];

    s->total = s->nhits;
    for (; i < s->nhits; i++) {
        if (i != 0 && (i & 0xFFF) == 0) {
            s->done = i;
            if (report(s) != CS_OK) {
                /* keep what is done and what is still to do */
                memmove(s->hits + k, s->hits + i, (s->nhits - i) * sizeof(cs_hit));
                s->nhits = k + (s->nhits - i);
                return CS_ERR_CANCEL;
            }
        }
        cs_hit h = s->hits[i];
        if (s->ops.read(s->ops.ctx, h.addr, b, (size_t)w) != 0) continue;
        uint32_t cur = cs_load(b, w);
        if (cmp_pass(cmp, cur, h.prev, value, w, s->opt.is_signed)) {
            h.prev = cur;
            s->hits[k++] = h;
        }
    }
    s->nhits = k;
    return CS_OK;
}

/* ------------------------------------------------------------------ */
/* slab mode                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    slab *sl;
    bool filter;
    uint32_t value;
    int w;
    uint64_t step;
    uint64_t count;
} build_ctx;

static int cb_slab_build(void *u, uint64_t a, const uint8_t *buf, size_t n, uint64_t limit, bool fin)
{
    build_ctx *c = (build_ctx *)u;
    slab *sl = c->sl;
    size_t copy = fin ? n : (size_t)(limit - a);
    if (copy > n) copy = n;
    memcpy(sl->snap + (a - sl->base), buf, copy);
    for (uint64_t p = a; p < limit && p + (uint64_t)c->w <= a + n; p += c->step) {
        if (!c->filter || cs_load(buf + (p - a), c->w) == c->value) {
            uint64_t i = (p - sl->first) / c->step;
            sl->bits[i >> 3] |= (uint8_t)(1u << (i & 7));
            c->count++;
        }
    }
    return CS_OK;
}

typedef struct {
    slab *sl;
    uint8_t *newbits;
    cs_cmp cmp;
    uint32_t value;
    int w;
    uint64_t step;
    bool sgn;
    uint64_t count;
} next_ctx;

static int cb_slab_next(void *u, uint64_t a, const uint8_t *buf, size_t n, uint64_t limit, bool fin)
{
    next_ctx *c = (next_ctx *)u;
    slab *sl = c->sl;
    for (uint64_t p = a; p < limit && p + (uint64_t)c->w <= a + n; p += c->step) {
        uint64_t i = (p - sl->first) / c->step;
        if (!(sl->bits[i >> 3] & (1u << (i & 7)))) continue;
        uint32_t cur = cs_load(buf + (p - a), c->w);
        uint32_t prev = cs_load(sl->snap + (p - sl->base), c->w);
        if (cmp_pass(c->cmp, cur, prev, c->value, c->w, c->sgn)) {
            c->newbits[i >> 3] |= (uint8_t)(1u << (i & 7));
            c->count++;
        }
    }
    size_t copy = fin ? n : (size_t)(limit - a);
    if (copy > n) copy = n;
    memcpy(sl->snap + (a - sl->base), buf, copy);
    return CS_OK;
}

static int slabs_to_list(cs_session *s)
{
    const uint64_t step = step_of(s);
    const int w = s->opt.width;
    size_t cap = s->ncand ? (size_t)s->ncand : 1;
    cs_hit *h = (cs_hit *)cs_big_alloc(cap * sizeof(*h));
    if (!h) return CS_ERR_NOMEM;
    size_t k = 0;
    for (size_t si = 0; si < s->nslabs; si++) {
        const slab *sl = &s->slabs[si];
        if (!sl->bits) continue;
        size_t nbytes = (size_t)((sl->nslots + 7) / 8);
        for (size_t bi = 0; bi < nbytes; bi++) {
            uint8_t byte = sl->bits[bi];
            if (!byte) continue;
            for (int bit = 0; bit < 8; bit++) {
                if (!(byte & (1u << bit))) continue;
                uint64_t i = (uint64_t)bi * 8 + (uint64_t)bit;
                if (i >= sl->nslots || k >= cap) continue;
                uint64_t addr = sl->first + i * step;
                h[k].addr = addr;
                h[k].prev = cs_load(sl->snap + (addr - sl->base), w);
                h[k].pad_ = 0;
                k++;
            }
        }
    }
    free_slabs(s);
    cs_big_free(s->hits, s->caphits * sizeof(*h));
    s->hits = h;
    s->nhits = k;
    s->caphits = cap;
    s->mode = MODE_LIST;
    return CS_OK;
}

static int build_slabs(cs_session *s, bool filter, uint32_t value)
{
    const int w = s->opt.width;
    const uint64_t step = step_of(s);
    uint64_t cur = 0, tot = 0;
    size_t nsp = 0;
    span sp;

    while (next_span(s, &cur, &sp) == 0) {
        tot += sp.hi - sp.lo;
        nsp++;
    }
    if (tot > (uint64_t)s->opt.max_snapshot) return CS_ERR_TOO_BIG;
    if (nsp == 0) {
        s->mode = MODE_LIST;
        return CS_OK;
    }
    s->slabs = (slab *)calloc(nsp, sizeof(slab));
    if (!s->slabs) return CS_ERR_NOMEM;
    s->done = 0;
    s->total = tot;

    uint64_t count = 0;
    cur = 0;
    while (next_span(s, &cur, &sp) == 0 && s->nslabs < nsp) {
        slab *sl = &s->slabs[s->nslabs];
        sl->base = sl->first = sp.lo;
        sl->len = sp.hi - sp.lo;
        sl->nslots = (sl->len - (uint64_t)w) / step + 1;
        sl->snap = (uint8_t *)cs_big_alloc((size_t)sl->len);
        sl->bits = (uint8_t *)cs_big_alloc(bits_bytes(sl));
        s->nslabs++; /* counted now so that cleanup frees it */
        if (!sl->snap || !sl->bits) return CS_ERR_NOMEM;
        build_ctx bc = {sl, filter, value, w, step, 0};
        int rc = for_each_piece(s, sp, cb_slab_build, &bc);
        if (rc != CS_OK) return rc;
        sl->ncand = bc.count;
        count += bc.count;
        if (bc.count == 0) { /* nothing here: give the memory back */
            cs_big_free(sl->snap, (size_t)sl->len);
            cs_big_free(sl->bits, bits_bytes(sl));
            sl->snap = NULL;
            sl->bits = NULL;
        }
    }
    s->ncand = count;
    s->mode = MODE_SLABS;
    if (count <= (uint64_t)s->opt.max_results) return slabs_to_list(s);
    return CS_OK;
}

static uint64_t recount(const cs_session *s)
{
    uint64_t n = 0;
    for (size_t i = 0; i < s->nslabs; i++) n += s->slabs[i].ncand;
    return n;
}

static int next_slabs(cs_session *s, cs_cmp cmp, uint32_t value)
{
    const int w = s->opt.width;
    const uint64_t step = step_of(s);
    int rc = CS_OK;

    s->total = 0;
    for (size_t i = 0; i < s->nslabs; i++)
        if (s->slabs[i].ncand) s->total += s->slabs[i].len;
    s->done = 0;

    for (size_t i = 0; i < s->nslabs && rc == CS_OK; i++) {
        slab *sl = &s->slabs[i];
        if (!sl->ncand) continue;
        size_t nbytes = (size_t)((sl->nslots + 7) / 8);
        uint8_t *nb = (uint8_t *)cs_big_alloc(nbytes);
        if (!nb) {
            rc = CS_ERR_NOMEM;
            break;
        }
        next_ctx nc = {sl, nb, cmp, value, w, step, s->opt.is_signed, 0};
        span sp = {sl->first, sl->base + sl->len};
        rc = for_each_piece(s, sp, cb_slab_next, &nc);
        if (rc != CS_OK) {
            cs_big_free(nb, nbytes); /* this slab keeps its old state */
            break;
        }
        cs_big_free(sl->bits, nbytes);
        sl->bits = nb;
        sl->ncand = nc.count;
        if (nc.count == 0) { /* nothing left here: give the memory back */
            cs_big_free(sl->snap, (size_t)sl->len);
            cs_big_free(sl->bits, nbytes);
            sl->snap = NULL;
            sl->bits = NULL;
        }
    }
    s->ncand = recount(s);
    if (rc == CS_OK && s->ncand <= (uint64_t)s->opt.max_results) return slabs_to_list(s);
    return rc;
}

/* ------------------------------------------------------------------ */
/* public search calls                                                 */
/* ------------------------------------------------------------------ */
int cs_first_scan_value(cs_session *s, uint32_t value)
{
    if (!s) return CS_ERR_ARG;
    free_results(s);
    value &= cs_mask(s->opt.width);
    int rc = scan_begin(s);
    if (rc != CS_OK) return rc;
    rc = first_known_list(s, value);
    if (rc == CS_ERR_TOO_MANY) {
        /* too many matches for the list: keep a copy of memory instead */
        free_results(s);
        rc = build_slabs(s, true, value);
        if (rc == CS_ERR_TOO_BIG) rc = CS_ERR_TOO_MANY;
    }
    scan_end(s);
    if (rc != CS_OK) free_results(s);
    return rc;
}

int cs_first_scan_unknown(cs_session *s)
{
    if (!s) return CS_ERR_ARG;
    free_results(s);
    int rc = scan_begin(s);
    if (rc != CS_OK) return rc;
    rc = build_slabs(s, false, 0);
    scan_end(s);
    if (rc != CS_OK) free_results(s);
    return rc;
}

int cs_next_scan(cs_session *s, cs_cmp cmp, uint32_t value)
{
    if (!s) return CS_ERR_ARG;
    if (s->mode == MODE_NONE) return CS_ERR_STATE;
    if (cmp < CS_CMP_EQ || cmp > CS_CMP_UNCHANGED) return CS_ERR_ARG;
    value &= cs_mask(s->opt.width);
    int rc = scan_begin(s);
    if (rc != CS_OK) return rc;
    rc = (s->mode == MODE_LIST) ? next_list(s, cmp, value) : next_slabs(s, cmp, value);
    scan_end(s);
    return rc;
}
