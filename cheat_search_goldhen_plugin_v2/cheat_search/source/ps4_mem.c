/*
 * ps4_mem.c - lets the engine read and change the memory of the running game
 *
 * The plugin is loaded into the game's own process, so game memory can be
 * reached with ordinary pointers. The only job here is to make sure that a
 * pointer is never followed to an address that is not mapped, because that
 * would crash the game:
 *
 *   - A copy of the game's memory map (sceKernelVirtualQuery) is kept. Only
 *     addresses inside readable ranges of that map are ever touched. The map
 *     is renewed at the start of every search and at least once a second.
 *   - The engine's own big buffers are given out by ps4_alloc() below and are
 *     cut out of the map, so a search never finds the plugin's own copies.
 *     The plugin's own module is cut out in the same way.
 *   - Searches only look at ordinary writable game memory (see wanted_for_scan)
 *     unless "scan_all" is on. The hex viewer and "change value" work on any
 *     readable address.
 *
 * Nothing in this file has been run on a console yet.
 *
 * License: MIT
 */
#include "ps4_glue.h"

#include <Common.h>
#include <stdlib.h>
#include <string.h>

#include "plugin_common.h"

#define VQ_FIND_NEXT 1 /* sceKernelVirtualQuery flag: the first range at or after the address */

#define MAX_REGIONS 8192 /* ranges kept in the map                        */
#define MAX_EXCL 4096    /* ranges that are never read or written         */
#define PAGE16 0x4000ull /* page size of the PS4                          */

#define REFRESH_MS 1000u      /* renew the map at least this often        */
#define MISS_REFRESH_MS 200u  /* after an unknown address, but not more often than this */

#define REG_SCAN 0x100u /* flag inside reg_t.flags: part of a normal search */

typedef struct {
    uint64_t lo, hi; /* [lo, hi) */
} excl_t;

typedef struct {
    uint64_t base, end; /* [base, end)                                      */
    uint32_t flags;     /* CS_REG_* and REG_SCAN                            */
    int32_t prot;       /* protection as the kernel reported it             */
} reg_t;

static reg_t *g_reg;       /* the map, sorted, no overlaps (allocated with ps4_alloc) */
static int g_nreg;
static uint64_t g_reg_ms;  /* when the map was made */
static bool g_scan_all;
static bool g_overflow_logged;
static unsigned g_calls;

static excl_t g_ex[MAX_EXCL]; /* sorted by address, no overlaps */
static uint8_t g_ex_mapped[MAX_EXCL]; /* 1: block came from sceKernelMmap, 0: from malloc, 2: fixed (module) */
static int g_nex;

/* ------------------------------------------------------------------ */
/* time                                                                */
/* ------------------------------------------------------------------ */
uint64_t ps4_now_ms(void)
{
    static uint64_t freq;
    if (!freq) {
        freq = sceKernelGetProcessTimeCounterFrequency();
        if (!freq) freq = 1000000000ull;
    }
    const uint64_t c = sceKernelGetProcessTimeCounter();
    return (c / freq) * 1000u + ((c % freq) * 1000u) / freq;
}

/* ------------------------------------------------------------------ */
/* ranges that are left alone                                          */
/* ------------------------------------------------------------------ */

/* index of the first entry that ends after addr */
static int ex_find(uint64_t addr)
{
    int lo = 0, hi = g_nex;
    while (lo < hi) {
        const int mid = (lo + hi) >> 1;
        if (g_ex[mid].hi > addr)
            hi = mid;
        else
            lo = mid + 1;
    }
    return lo;
}

static bool ex_overlaps(uint64_t lo, uint64_t hi)
{
    const int i = ex_find(lo);
    return i < g_nex && g_ex[i].lo < hi;
}

static int ex_add(uint64_t lo, uint64_t hi, int kind)
{
    if (hi <= lo || g_nex >= MAX_EXCL) return -1;
    const int i = ex_find(lo);
    if (i < g_nex && g_ex[i].lo < hi) return -1; /* overlaps an entry that is already there */
    memmove(&g_ex[i + 1], &g_ex[i], (size_t)(g_nex - i) * sizeof(g_ex[0]));
    memmove(&g_ex_mapped[i + 1], &g_ex_mapped[i], (size_t)(g_nex - i));
    g_ex[i].lo = lo;
    g_ex[i].hi = hi;
    g_ex_mapped[i] = (uint8_t)kind;
    g_nex++;
    return 0;
}

static void ex_remove_at(int i)
{
    memmove(&g_ex[i], &g_ex[i + 1], (size_t)(g_nex - i - 1) * sizeof(g_ex[0]));
    memmove(&g_ex_mapped[i], &g_ex_mapped[i + 1], (size_t)(g_nex - i - 1));
    g_nex--;
}

/* ------------------------------------------------------------------ */
/* allocator for the engine's big buffers                              */
/* ------------------------------------------------------------------ */
static void *ps4_alloc(size_t n)
{
    if (n == 0) n = 1;
    if (g_nex >= MAX_EXCL) return NULL;
    size_t len = (n + (size_t)PAGE16 - 1) & ~((size_t)PAGE16 - 1);
    void *p = NULL;
    int kind = 1;
    if (sceKernelMmap(NULL, len, ORBIS_KERNEL_PROT_CPU_RW, 0x1000 /* MAP_ANON */ | 0x2 /* MAP_PRIVATE */, -1, 0, &p) != 0 ||
        !p || p == (void *)-1) {
        /* no anonymous memory left: try the normal heap */
        p = malloc(n);
        if (!p) return NULL;
        len = n;
        kind = 0;
    }
    if (ex_add((uint64_t)(uintptr_t)p, (uint64_t)(uintptr_t)p + len, kind) != 0) {
        if (kind)
            sceKernelMunmap(p, len);
        else
            free(p);
        return NULL;
    }
    return p;
}

static void ps4_release(void *p, size_t n)
{
    (void)n;
    if (!p) return;
    const uint64_t a = (uint64_t)(uintptr_t)p;
    const int i = ex_find(a);
    if (i >= g_nex || g_ex[i].lo != a) return; /* not ours: leave it alone */
    const int kind = g_ex_mapped[i];
    const size_t len = (size_t)(g_ex[i].hi - g_ex[i].lo);
    if (kind == 2) return; /* fixed range, never given back */
    ex_remove_at(i);
    if (kind == 1)
        sceKernelMunmap(p, len);
    else
        free(p);
}

/* ------------------------------------------------------------------ */
/* modules                                                             */
/* ------------------------------------------------------------------ */
#define MAX_MODULES 256

/* lowest address and end of all segments of a module; false if it has none */
static bool module_extent(const OrbisKernelModuleInfo *mi, uint64_t *lo, uint64_t *hi)
{
    uint64_t l = ~0ull, h = 0;
    uint32_t count = mi->segmentCount;
    if (count > 4) count = 4;
    for (uint32_t i = 0; i < count; i++) {
        const uint64_t a = (uint64_t)(uintptr_t)mi->segmentInfo[i].address;
        const uint64_t s = mi->segmentInfo[i].size;
        if (!a || !s) continue;
        if (a < l) l = a;
        if (a + s > h) h = a + s;
    }
    if (h <= l) return false;
    *lo = l;
    *hi = h;
    return true;
}

static int list_modules(OrbisKernelModule *handles, size_t cap)
{
    size_t n = 0;
    /* The size is given in bytes, the way plugin_loader (a plugin that is known to work) calls it. */
    if (sceKernelGetModuleList(handles, cap * sizeof(handles[0]), &n) != 0) return 0;
    return n > cap ? (int)cap : (int)n;
}

uint64_t ps4_module_size_at(uint64_t base)
{
    OrbisKernelModule handles[MAX_MODULES];
    const int n = list_modules(handles, MAX_MODULES);
    for (int i = 0; i < n; i++) {
        OrbisKernelModuleInfo mi;
        memset(&mi, 0, sizeof(mi));
        mi.size = sizeof(mi);
        if (sceKernelGetModuleInfo(handles[i], &mi) != 0) continue;
        uint64_t lo, hi;
        if (!module_extent(&mi, &lo, &hi)) continue;
        if (base >= lo && base < hi) return hi - base;
    }
    return 0;
}

/* The plugin's own variables are not game memory either. */
static void exclude_own_module(void)
{
    const uint64_t mine = (uint64_t)(uintptr_t)&g_nex;
    OrbisKernelModule handles[MAX_MODULES];
    const int n = list_modules(handles, MAX_MODULES);
    for (int i = 0; i < n; i++) {
        OrbisKernelModuleInfo mi;
        memset(&mi, 0, sizeof(mi));
        mi.size = sizeof(mi);
        if (sceKernelGetModuleInfo(handles[i], &mi) != 0) continue;
        uint64_t lo, hi;
        if (!module_extent(&mi, &lo, &hi) || mine < lo || mine >= hi) continue;
        uint32_t count = mi.segmentCount > 4 ? 4 : mi.segmentCount;
        for (uint32_t s = 0; s < count; s++) {
            const uint64_t a = (uint64_t)(uintptr_t)mi.segmentInfo[s].address;
            const uint64_t z = mi.segmentInfo[s].size;
            if (a && z) (void)ex_add(a, a + z, 2);
        }
        final_printf("[cheat_search] own module %s 0x%lx-0x%lx left out of searches\n", mi.name, lo, hi);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* memory map                                                          */
/* ------------------------------------------------------------------ */

/* Can the plugin read this range without risk? */
static bool readable(const OrbisKernelVirtualQueryInfo *q)
{
    if (!(q->prot & ORBIS_KERNEL_PROT_CPU_READ)) return false;
    /* only ordinary cached memory; GPU memory that is write combined (and other odd types) is never touched */
    return q->mtype == ORBIS_KERNEL_WB_ONION || q->mtype == ORBIS_KERNEL_WB_GARLIC;
}

/* Is this range part of a normal search? */
static bool wanted_for_scan(const OrbisKernelVirtualQueryInfo *q)
{
    if (g_scan_all) return true;
    if (q->mtype != ORBIS_KERNEL_WB_ONION) return false;          /* GPU side memory           */
    if (!(q->prot & ORBIS_KERNEL_PROT_CPU_WRITE)) return false;   /* the game cannot change it */
    if (q->isStack) return false;                                 /* thread stacks             */
    return true;
}

static void push_region(uint64_t lo, uint64_t hi, uint32_t flags, int32_t prot)
{
    if (hi <= lo) return;
    if (g_nreg > 0) {
        reg_t *t = &g_reg[g_nreg - 1];
        if (t->end == lo && t->flags == flags && t->prot == prot) { /* continues the one before */
            t->end = hi;
            return;
        }
    }
    if (g_nreg >= MAX_REGIONS) {
        if (!g_overflow_logged) {
            g_overflow_logged = true;
            final_printf("[cheat_search] memory map is full (%d ranges); the rest is ignored\n", MAX_REGIONS);
        }
        return;
    }
    g_reg[g_nreg].base = lo;
    g_reg[g_nreg].end = hi;
    g_reg[g_nreg].flags = flags;
    g_reg[g_nreg].prot = prot;
    g_nreg++;
}

/* adds [lo, hi) minus the ranges that are left alone */
static void add_region(uint64_t lo, uint64_t hi, uint32_t flags, int32_t prot)
{
    int i = ex_find(lo);
    while (lo < hi) {
        if (i >= g_nex || g_ex[i].lo >= hi) {
            push_region(lo, hi, flags, prot);
            return;
        }
        if (g_ex[i].lo > lo) push_region(lo, g_ex[i].lo, flags, prot);
        lo = g_ex[i].hi;
        i++;
    }
}

static void refresh(void)
{
    if (!g_reg) return;
    g_nreg = 0;
    uint64_t addr = 0;
    uint64_t last_end = 0;
    for (int guard = 0; guard < 40000; guard++) {
        OrbisKernelVirtualQueryInfo q;
        memset(&q, 0, sizeof(q));
        if (sceKernelVirtualQuery((const void *)(uintptr_t)addr, VQ_FIND_NEXT, &q, sizeof(q)) < 0) break;
        uint64_t s = (uint64_t)(uintptr_t)q.start_addr;
        const uint64_t e = (uint64_t)(uintptr_t)q.end_addr;
        if (e <= s || e <= addr) break; /* no progress: stop rather than loop */
        if (s < last_end) s = last_end;
        if (readable(&q) && e > s) {
            uint32_t flags = CS_REG_R;
            if (q.prot & ORBIS_KERNEL_PROT_CPU_WRITE) flags |= CS_REG_W;
            if (q.prot & ORBIS_KERNEL_PROT_CPU_EXEC) flags |= CS_REG_X;
            if (wanted_for_scan(&q)) flags |= REG_SCAN;
            add_region(s, e, flags, q.prot);
        }
        last_end = e;
        addr = e;
    }
    g_reg_ms = ps4_now_ms();
}

static const reg_t *find_reg(uint64_t addr)
{
    int lo = 0, hi = g_nreg;
    while (lo < hi) {
        const int mid = (lo + hi) >> 1;
        if (g_reg[mid].end > addr)
            hi = mid;
        else
            lo = mid + 1;
    }
    return (lo < g_nreg && g_reg[lo].base <= addr) ? &g_reg[lo] : NULL;
}

/* the map entry for addr; renews the map once if it is not in there (but not too often) */
static const reg_t *lookup(uint64_t addr)
{
    const reg_t *r = find_reg(addr);
    if (r) return r;
    if (ps4_now_ms() - g_reg_ms >= MISS_REFRESH_MS) {
        refresh();
        return find_reg(addr);
    }
    return NULL;
}

static void age_check(void)
{
    if (ps4_now_ms() - g_reg_ms >= REFRESH_MS) refresh();
}

/* ------------------------------------------------------------------ */
/* cs_mem_ops                                                          */
/* ------------------------------------------------------------------ */
static int mem_next_region(void *ctx, uint64_t addr, cs_region *out)
{
    (void)ctx;
    int lo = 0, hi = g_nreg;
    while (lo < hi) {
        const int mid = (lo + hi) >> 1;
        if (g_reg[mid].end > addr)
            hi = mid;
        else
            lo = mid + 1;
    }
    for (int i = lo; i < g_nreg; i++) {
        if (!(g_reg[i].flags & REG_SCAN)) continue;
        out->base = g_reg[i].base;
        out->size = g_reg[i].end - g_reg[i].base;
        out->flags = g_reg[i].flags & 7u;
        return 0;
    }
    return 1;
}

/* every byte of [addr, end) is inside the map */
static bool covered(uint64_t addr, uint64_t end)
{
    for (uint64_t p = addr; p < end;) {
        const reg_t *r = lookup(p);
        if (!r) return false;
        p = r->end;
    }
    return true;
}

static int mem_read(void *ctx, uint64_t addr, void *dst, size_t len)
{
    (void)ctx;
    if (len == 0) return 0;
    const uint64_t end = addr + len;
    if (end < addr) return -1;
    if ((++g_calls & 127u) == 0) age_check();
    if (ex_overlaps(addr, end)) return -1;
    if (!covered(addr, end)) return -1;
    memcpy(dst, (const void *)(uintptr_t)addr, len);
    return 0;
}

static int write_piece(const reg_t *r, uint64_t p, const uint8_t *src, size_t n)
{
    if (r->flags & CS_REG_W) {
        memcpy((void *)(uintptr_t)p, src, n);
        return 0;
    }
    /* read-only memory: open it for a moment */
    uint64_t a0 = p & ~(PAGE16 - 1);
    uint64_t a1 = (p + n + PAGE16 - 1) & ~(PAGE16 - 1);
    if (a0 < r->base) a0 = r->base;
    if (a1 > r->end) a1 = r->end;
    if (sceKernelMprotect((const void *)(uintptr_t)a0, (size_t)(a1 - a0), r->prot | ORBIS_KERNEL_PROT_CPU_WRITE) == 0) {
        memcpy((void *)(uintptr_t)p, src, n);
        sceKernelMprotect((const void *)(uintptr_t)a0, (size_t)(a1 - a0), r->prot);
        return 0;
    }
    /* last resort: let GoldHEN do the write (same call the plugin_loader uses to patch libc) */
    struct proc_rw rw;
    memset(&rw, 0, sizeof(rw));
    rw.address = p;
    rw.data = (void *)(uintptr_t)src;
    rw.length = n;
    rw.write_flags = 1;
    sys_sdk_proc_rw(&rw);
    return memcmp((const void *)(uintptr_t)p, src, n) == 0 ? 0 : -1;
}

static int mem_write(void *ctx, uint64_t addr, const void *src, size_t len)
{
    (void)ctx;
    if (len == 0) return 0;
    const uint64_t end = addr + len;
    if (end < addr) return -1;
    age_check();
    if (ex_overlaps(addr, end)) return -1;
    if (!covered(addr, end)) return -1; /* check everything first, so a write is never half done */
    for (uint64_t p = addr; p < end;) {
        const reg_t *r = lookup(p);
        if (!r) return -1;
        const uint64_t stop = r->end < end ? r->end : end;
        if (write_piece(r, p, (const uint8_t *)src + (p - addr), (size_t)(stop - p)) != 0) return -1;
        p = stop;
    }
    return 0;
}

static void mem_begin(void *ctx)
{
    (void)ctx;
    refresh();
    final_printf("[cheat_search] search starts: %d memory ranges, %d left out\n", g_nreg, g_nex);
}

static void mem_end(void *ctx) { (void)ctx; }

static cs_mem_ops g_ops = {NULL, mem_next_region, mem_read, mem_write, mem_begin, mem_end};

const cs_mem_ops *ps4_mem_get_ops(void) { return &g_ops; }

void ps4_mem_set_scan_all(bool on)
{
    if (g_scan_all == on) return;
    g_scan_all = on;
    refresh();
}

int ps4_mem_init(void)
{
    static const cs_allocator alloc = {ps4_alloc, ps4_release};
    g_nex = 0;
    g_nreg = 0;
    exclude_own_module();
    g_reg = (reg_t *)ps4_alloc(MAX_REGIONS * sizeof(reg_t));
    if (!g_reg) {
        final_printf("[cheat_search] no memory for the memory map\n");
        return -1;
    }
    memset(g_reg, 0, MAX_REGIONS * sizeof(reg_t));
    cs_set_allocator(&alloc);
    refresh();
    final_printf("[cheat_search] memory map: %d ranges, %d left out\n", g_nreg, g_nex);
    return g_nreg > 0 ? 0 : -1;
}
