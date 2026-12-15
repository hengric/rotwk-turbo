#include "turbo.h"
#include <emmintrin.h>
#include <string.h>
#define VA_SEARCH    0x006fd06fu
#define SITE_SEARCH  0x006feab2u
#define VA_REGION    0x0093ad93u
#define SITE_REGION1 0x006f9db4u
#define SITE_REGION2 0x006fda7bu
#define REGION_SLOTS 1024
typedef int(THISCALL *SearchFn)(void *pf, void *a, void *b, void *c, void *d, void *e, void *f);
typedef int(THISCALL *RegionFn)(void *map, const int *xy);
static volatile LONG g_sm_depth;
static DWORD g_sm_tid;
static uint32_t g_sm_gen;
static uint16_t g_sm_cw;
static uint32_t g_sm_csr;
static unsigned long g_searches, g_leaks;
typedef struct {
    uint32_t gen, map, block;
    int32_t v;
} RegionEnt;
static RegionEnt g_region[REGION_SLOTS] __attribute__((aligned(64)));
static unsigned long g_r_hits, g_r_miss, g_r_bypass, g_r_bad;
static inline int sm_active(void)
{
    if (g_sm_depth <= 0 || cur_tid() != g_sm_tid)
        return 0;
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return cw == g_sm_cw && (_mm_getcsr() & 0xffc0u) == g_sm_csr;
}
static int THISCALL sm_search(void *pf, void *a, void *b, void *c, void *d, void *e, void *f)
{
    DWORD t = cur_tid();
    if (g_sm_depth > 0 && t != g_sm_tid)
        return ((SearchFn)VA_SEARCH)(pf, a, b, c, d, e, f);
    g_searches++;
    if (g_sm_depth == 0) {
        unsigned short cw;
        __asm__ volatile("fnstcw %0" : "=m"(cw));
        g_sm_cw = cw;
        g_sm_csr = _mm_getcsr() & 0xffc0u;
        g_sm_tid = t;
    }
    g_sm_gen++;
    g_sm_depth++;
    int r = ((SearchFn)VA_SEARCH)(pf, a, b, c, d, e, f);
    g_sm_depth--;
    g_sm_gen++;
    return r;
}
static int THISCALL sm_region(void *map, const int *xy)
{
    int bx = xy[0] / 16, by = xy[1] / 16;
    if (!sm_active() || bx < -0x8000 || bx > 0x7fff || by < -0x8000 || by > 0x7fff) {
        if (g_sm_depth > 0)
            g_r_bypass++;
        return ((RegionFn)VA_REGION)(map, xy);
    }
    uint32_t m = (uint32_t)(uintptr_t)map, block = ((uint32_t)bx & 0xffffu) | (uint32_t)by << 16;
    RegionEnt *e = &g_region[pm_hash(m, block) & (REGION_SLOTS - 1)];
    if (e->gen == g_sm_gen && e->map == m && e->block == block) {
        g_r_hits++;
        if (g_cfg.search_memo != 2)
            return e->v;
        int g = ((RegionFn)VA_REGION)(map, xy);
        if (g != e->v && g_r_bad++ < 8)
            tlog("search memo: region MISMATCH map %p block %d,%d: remembered %d, game %d", map, bx, by, e->v, g);
        return g;
    }
    g_r_miss++;
    int r = ((RegionFn)VA_REGION)(map, xy);
    e->gen = g_sm_gen;
    e->map = m;
    e->block = block;
    e->v = r;
    return r;
}
#define VA_ADJUST_HEAP 0x006ecf65u
typedef void *(__cdecl *AdjustHeapFn)(void **first, int hole, int len, void *value, int comp);
static AdjustHeapFn orig_adjust_heap;
static unsigned long g_h_calls, g_h_bad;
static inline unsigned heap_key(void *cell) { return *(const uint16_t *)(*(uint8_t *const *)cell + 0x10); }
static inline void heap_ahead(void **first, int c, int len)
{
    int n = 2 * c + 1;
    if (n < len)
        _mm_prefetch(*(const char *const *)first[n] + 0x10, _MM_HINT_T0);
    if (n + 1 < len)
        _mm_prefetch(*(const char *const *)first[n + 1] + 0x10, _MM_HINT_T0);
    int g = 2 * n + 1;
    for (int k = 0; k < 4 && g + k < len; k++)
        _mm_prefetch((const char *)first[g + k], _MM_HINT_T0);
}
static void *heap_adjust_fast(void **first, int hole, int len, void *value)
{
    int top = hole, c = 2 * hole + 2;
    while (c < len) {
        c -= heap_key(first[c]) > heap_key(first[c - 1]);
        heap_ahead(first, c, len);
        first[hole] = first[c];
        hole = c;
        c = 2 * c + 2;
    }
    if (c == len) {
        first[hole] = first[c - 1];
        hole = c - 1;
    }
    unsigned kv = heap_key(value);
    while (hole > top) {
        int parent = (hole - 1) / 2;
        if (heap_key(first[parent]) <= kv)
            break;
        first[hole] = first[parent];
        hole = parent;
    }
    first[hole] = value;
    return value;
}
static void *__cdecl hk_adjust_heap(void **first, int hole, int len, void *value, int comp)
{
    g_h_calls++;
    if (g_cfg.fast_heap != 2 || len > 65536)
        return g_cfg.fast_heap == 2 ? orig_adjust_heap(first, hole, len, value, comp)
                                    : heap_adjust_fast(first, hole, len, value);
    static void *copy[65536];
    memcpy(copy, first, (size_t)len * sizeof *first);
    void *mine = heap_adjust_fast(copy, hole, len, value);
    void *game = orig_adjust_heap(first, hole, len, value, comp);
    if ((mine != game || memcmp(copy, first, (size_t)len * sizeof *first)) && g_h_bad++ < 8)
        tlog("fast heap: MISMATCH hole %d len %d", hole, len);
    return game;
}
int fastheap_install(void)
{
    static const uint8_t head[16] = {0x55, 0x8b, 0xec, 0x8b, 0x55, 0x0c, 0x8b, 0x4d, 0x08, 0x56, 0x8d, 0x44, 0x12,
                                     0x02, 0x3b, 0x45};
    if (memcmp((const void *)VA_ADJUST_HEAP, head, sizeof head) ||
        !hook_create(VA_ADJUST_HEAP, (void *)hk_adjust_heap, (void **)&orig_adjust_heap)) {
        tlog("fast heap: unexpected code - off");
        return 0;
    }
    tlog("fast heap: on%s", g_cfg.fast_heap == 2 ? " (verify)" : "");
    return 1;
}
void fastheap_report(void)
{
    tlog("fast heap: %lu pops (total)%s", g_h_calls,
         g_cfg.fast_heap == 2 ? (g_h_bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}
static int site_ok(uintptr_t site, uintptr_t expect)
{
    const uint8_t *p = (const uint8_t *)site;
    return p[0] == 0xe8 && site + 5 + (uintptr_t)(intptr_t) * (const int32_t *)(p + 1) == expect;
}
static void site_set(uintptr_t site, void *fn)
{
    DWORD old;
    VirtualProtect((void *)(site + 1), 4, PAGE_EXECUTE_READWRITE, &old);
    *(int32_t *)(site + 1) = (int32_t)((uintptr_t)fn - (site + 5));
    VirtualProtect((void *)(site + 1), 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)site, 5);
}
static const struct {
    uintptr_t site, target;
    void *fn;
} g_sm_sites[] = {
    {SITE_SEARCH, VA_SEARCH, (void *)sm_search},
    {SITE_REGION1, VA_REGION, (void *)sm_region},
    {SITE_REGION2, VA_REGION, (void *)sm_region},
};
int searchmemo_install(void)
{
    unsigned i, n = sizeof g_sm_sites / sizeof g_sm_sites[0];
    for (i = 0; i < n; i++)
        if (!site_ok(g_sm_sites[i].site, g_sm_sites[i].target)) {
            tlog("search memo: unexpected call at %08lx - off", (unsigned long)g_sm_sites[i].site);
            return 0;
        }
    for (i = 0; i < n; i++)
        site_set(g_sm_sites[i].site, g_sm_sites[i].fn);
    tlog("search memo: on%s", g_cfg.search_memo == 2 ? " (verify)" : "");
    return 1;
}

void searchmemo_phase(void)
{
    if (g_sm_depth) {
        if (g_leaks++ < 4)
            tlog("search memo: search depth %ld at a logic phase start - reset", (long)g_sm_depth);
        g_sm_depth = 0;
        g_sm_gen++;
    }
}
void searchmemo_report(void)
{
    tlog("search memo: %lu searches; block region remembered / computed %lu / %lu (%lu bypassed) (total)%s",
         g_searches, g_r_hits, g_r_miss, g_r_bypass,
         g_cfg.search_memo == 2 ? (g_r_bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}
