#include "harness.h"

int g_fail = 0, g_checks = 0;

/* ------------------------------------------------------------------ */
/* fake memory                                                         */
/* ------------------------------------------------------------------ */
fmem *fm_new(void) { return (fmem *)calloc(1, sizeof(fmem)); }

void fm_free(fmem *m)
{
    if (!m) return;
    for (int i = 0; i < m->n; i++) {
        free(m->r[i].data);
        free(m->r[i].bad);
    }
    free(m);
}

int fm_add(fmem *m, uint64_t base, uint64_t size, uint32_t flags)
{
    if (m->n >= FM_MAX_REGIONS) return -1;
    fregion *r = &m->r[m->n];
    r->base = base;
    r->size = size;
    r->flags = flags;
    r->data = (uint8_t *)calloc(1, (size_t)size);
    r->bad = (uint8_t *)calloc(1, (size_t)(size / FM_PAGE + 1));
    return m->n++;
}

void fm_bad_page(fmem *m, int region, uint64_t page) { m->r[region].bad[page] = 1; }

static fregion *find_region(fmem *m, uint64_t addr, size_t len)
{
    for (int i = 0; i < m->n; i++) {
        fregion *r = &m->r[i];
        if (addr >= r->base && addr + len <= r->base + r->size && addr + len >= addr) return r;
    }
    return NULL;
}

static bool pages_ok(const fregion *r, uint64_t addr, size_t len)
{
    if (len == 0) return true;
    uint64_t first = (addr - r->base) / FM_PAGE, last = (addr - r->base + len - 1) / FM_PAGE;
    for (uint64_t p = first; p <= last; p++)
        if (r->bad[p]) return false;
    return true;
}

bool fm_readable(const fmem *m, uint64_t addr, size_t len)
{
    fregion *r = find_region((fmem *)m, addr, len);
    return r && (r->flags & CS_REG_R) && pages_ok(r, addr, len);
}

static int fm_next_region(void *ctx, uint64_t addr, cs_region *out)
{
    fmem *m = (fmem *)ctx;
    for (int i = 0; i < m->n; i++) {
        if (m->r[i].base + m->r[i].size > addr) {
            out->base = m->r[i].base;
            out->size = m->r[i].size;
            out->flags = m->r[i].flags;
            return 0;
        }
    }
    return 1;
}

static int fm_read(void *ctx, uint64_t addr, void *dst, size_t len)
{
    fmem *m = (fmem *)ctx;
    m->reads++;
    fregion *r = find_region(m, addr, len);
    if (!r || !(r->flags & CS_REG_R) || !pages_ok(r, addr, len)) return -1;
    memcpy(dst, r->data + (addr - r->base), len);
    return 0;
}

static int fm_write(void *ctx, uint64_t addr, const void *src, size_t len)
{
    fmem *m = (fmem *)ctx;
    m->writes++;
    if (m->write_fail) return -1;
    fregion *r = find_region(m, addr, len);
    if (!r || !(r->flags & CS_REG_W) || !pages_ok(r, addr, len)) return -1;
    memcpy(r->data + (addr - r->base), src, len);
    return 0;
}

static void fm_begin(void *ctx) { ((fmem *)ctx)->begins++; }
static void fm_end(void *ctx) { ((fmem *)ctx)->ends++; }

cs_mem_ops fm_ops(fmem *m)
{
    cs_mem_ops o;
    o.ctx = m;
    o.next_region = fm_next_region;
    o.read = fm_read;
    o.write = fm_write;
    o.begin = fm_begin;
    o.end = fm_end;
    return o;
}

uint32_t fm_get(fmem *m, uint64_t addr, int w)
{
    fregion *r = find_region(m, addr, (size_t)w);
    return r ? cs_load(r->data + (addr - r->base), w) : 0;
}

void fm_put(fmem *m, uint64_t addr, int w, uint32_t v)
{
    fregion *r = find_region(m, addr, (size_t)w);
    if (r) cs_store(r->data + (addr - r->base), w, v);
}

/* ------------------------------------------------------------------ */
/* watching allocator                                                  */
/* ------------------------------------------------------------------ */
alloc_stats g_al = {0, 0, 0, 0, -1};

typedef struct {
    void *p;
    size_t n;
} ablock;
static ablock *g_ab;
static size_t g_nab, g_cab;

static void *al_alloc(size_t n)
{
    if (g_al.fail_after == 0) return NULL; /* stays out of memory */
    if (g_al.fail_after > 0) g_al.fail_after--;
    if (g_nab == g_cab) {
        size_t nc = g_cab ? g_cab * 2 : 64;
        ablock *nb = (ablock *)realloc(g_ab, nc * sizeof(*nb));
        if (!nb) return NULL;
        g_ab = nb;
        g_cab = nc;
    }
    void *p = malloc(n);
    if (!p) return NULL;
    memset(p, 0xA5, n); /* the engine must not count on what is in a new block */
    g_ab[g_nab].p = p;
    g_ab[g_nab].n = n;
    g_nab++;
    g_al.allocs++;
    g_al.live++;
    return p;
}

static void al_release(void *p, size_t n)
{
    for (size_t i = 0; i < g_nab; i++) {
        if (g_ab[i].p != p) continue;
        if (g_ab[i].n != n) g_al.bad++;
        memset(p, 0xDD, g_ab[i].n); /* a block that is still used shows up quickly */
        free(p);
        g_ab[i] = g_ab[--g_nab];
        g_al.frees++;
        g_al.live--;
        return;
    }
    g_al.bad++;
}

void al_install(void)
{
    static const cs_allocator a = {al_alloc, al_release};
    cs_set_allocator(&a);
}

void al_uninstall(void) { cs_set_allocator(NULL); }

/* ------------------------------------------------------------------ */
/* scripted UI                                                         */
/* ------------------------------------------------------------------ */
void script_init(script *s, const char *name, const step *steps, int n)
{
    memset(s, 0, sizeof(*s));
    s->steps = steps;
    s->n = n;
    snprintf(s->name, sizeof(s->name), "%s", name);
}

static void run_do_steps(script *s)
{
    while (s->pos < s->n && s->steps[s->pos].kind == S_DO) {
        const step *st = &s->steps[s->pos++];
        st->fn(st->fn_arg);
    }
}

static const step *next_step(script *s, step_kind want, const char *what)
{
    run_do_steps(s);
    if (s->pos >= s->n) {
        s->errors++;
        g_fail++;
        g_checks++;
        printf("FAIL script '%s': ran out of steps, the app asked for %s\n", s->name, what);
        return NULL;
    }
    const step *st = &s->steps[s->pos];
    if (st->kind != want) {
        s->errors++;
        g_fail++;
        g_checks++;
        printf("FAIL script '%s' step %d: expected kind %d but the app showed %s\n  last title: %s\n  last header: %s\n", s->name,
               s->pos, (int)st->kind, what, s->last_title, s->last_header);
        for (int i = 0; i < s->nlines; i++) printf("    [%d] %s\n", i, s->lines[i]);
        return NULL;
    }
    s->pos++;
    g_checks++;
    return st;
}

static int ui_menu(void *ctx, const char *title, const char *header, const char *const *items, int n, int *cursor)
{
    script *s = (script *)ctx;
    snprintf(s->last_title, sizeof(s->last_title), "%s", title);
    snprintf(s->last_header, sizeof(s->last_header), "%s", header ? header : "");
    s->nlines = n < 40 ? n : 40;
    for (int i = 0; i < s->nlines; i++) snprintf(s->lines[i], sizeof(s->lines[i]), "%s", items[i]);

    const step *st = next_step(s, S_MENU, "a menu");
    if (!st) return -1;
    if (strcmp(st->arg, "<back>") == 0) return -1;
    size_t L = strlen(st->arg);
    for (int i = 0; i < n; i++) {
        if (strncmp(items[i], st->arg, L) == 0) {
            *cursor = i;
            return i;
        }
    }
    s->errors++;
    g_fail++;
    printf("FAIL script '%s' step %d: no menu line starts with \"%s\"\n  title: %s\n  header: %s\n", s->name, s->pos - 1, st->arg,
           title, s->last_header);
    for (int i = 0; i < n; i++) printf("    [%d] %s\n", i, items[i]);
    return -1;
}

static int ui_input(void *ctx, const char *title, const char *initial, char *out, size_t cap, bool numeric)
{
    script *s = (script *)ctx;
    (void)initial;
    (void)numeric;
    snprintf(s->last_title, sizeof(s->last_title), "%s", title);
    const step *st = next_step(s, S_INPUT, "an input box");
    if (!st || !st->arg) return 1;
    snprintf(out, cap, "%s", st->arg);
    return 0;
}

static void ui_message(void *ctx, const char *text)
{
    script *s = (script *)ctx;
    snprintf(s->last_msg, sizeof(s->last_msg), "%s", text);
    const step *st = next_step(s, S_MSG, "a message");
    if (!st) return;
    if (strstr(text, st->arg) == NULL) {
        s->errors++;
        g_fail++;
        printf("FAIL script '%s' step %d: message does not contain \"%s\":\n  %s\n", s->name, s->pos - 1, st->arg, text);
    }
}

static int ui_confirm(void *ctx, const char *text)
{
    script *s = (script *)ctx;
    snprintf(s->last_msg, sizeof(s->last_msg), "%s", text);
    const step *st = next_step(s, S_CONFIRM, "a question");
    if (!st) return 0;
    if (strstr(text, st->arg) == NULL) {
        s->errors++;
        g_fail++;
        printf("FAIL script '%s' step %d: question does not contain \"%s\":\n  %s\n", s->name, s->pos - 1, st->arg, text);
    }
    return st->yes;
}

static void ui_progress_begin(void *ctx, const char *text)
{
    (void)text;
    ((script *)ctx)->progress_calls = 0;
}

static int ui_progress(void *ctx, int percent)
{
    script *s = (script *)ctx;
    (void)percent;
    s->progress_calls++;
    return s->cancel_at && s->progress_calls >= s->cancel_at;
}

static void ui_progress_end(void *ctx) { (void)ctx; }

cs_ui_ops script_ui(script *s)
{
    cs_ui_ops u;
    memset(&u, 0, sizeof(u));
    u.ctx = s;
    u.menu = ui_menu;
    u.input = ui_input;
    u.message = ui_message;
    u.confirm = ui_confirm;
    u.progress_begin = ui_progress_begin;
    u.progress = ui_progress;
    u.progress_end = ui_progress_end;
    return u;
}

bool script_done(const script *s)
{
    int pos = s->pos;
    return s->errors == 0 && pos == s->n;
}
