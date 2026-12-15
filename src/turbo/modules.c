#include "turbo.h"
#include <emmintrin.h>
#define VA_FIND_MODULE  0x0068bda5u
#define VA_EH_PROLOG    0x00a3cef0u
#define OFS_BEHAVIORS   0x24c
#define SLOTS           2048
#define MEMO_SLOTS      4096
typedef uint32_t(THISCALL *KeyFn)(void *module);
static uint64_t g_cache[SLOTS] __attribute__((aligned(64)));
static void *(THISCALL *orig_find)(void *obj, uint32_t key);
static unsigned long g_finds, g_calls;
static int g_key_cache;
typedef struct {
    uint32_t gen;
    void *obj;
    uint32_t key;
    void *mod;
} MemoEnt;
static MemoEnt g_memo[MEMO_SLOTS] __attribute__((aligned(64)));
static unsigned long g_m_hits, g_m_miss, g_m_bad;
static int is_static_key_getter(const uint8_t *f)
{
    if (f[0] != 0xb8 || f[5] != 0xe8)
        return 0;
    uintptr_t target = (uintptr_t)f + 10 + *(const int32_t *)(f + 6);
    return target == VA_EH_PROLOG && f[10] == 0xf6 && f[11] == 0x05 && f[16] == 0x01;
}
static __attribute__((noinline)) uint32_t module_key_slow(void *m, void **vt, uint64_t *e)
{
    g_calls++;
    uint32_t k = ((KeyFn)vt[4])(m);
    uint32_t tag = (uint32_t)(uintptr_t)vt | (is_static_key_getter((const uint8_t *)vt[4]) ? 0 : 1);
    _mm_storel_epi64((__m128i *)e, _mm_set_epi32(0, 0, (int)k, (int)tag));
    return k;
}
static inline uint32_t module_key(void *m)
{
    void **vt = *(void ***)m;
    if (!g_key_cache)
        return ((KeyFn)vt[4])(m);
    uint64_t *e = &g_cache[((uintptr_t)vt >> 3) & (SLOTS - 1)];
    __m128i v = _mm_loadl_epi64((const __m128i *)e);
    if ((uint32_t)_mm_cvtsi128_si32(v) == (uint32_t)(uintptr_t)vt)
        return (uint32_t)_mm_cvtsi128_si32(_mm_srli_epi64(v, 32));
    return module_key_slow(m, vt, e);
}
static inline void *walk(void *obj, uint32_t key)
{
    for (void **b = *(void ***)((uint8_t *)obj + OFS_BEHAVIORS); *b; b++)
        if (module_key(*b) == key)
            return *b;
    return NULL;
}

static __attribute__((noinline)) void *memo_find(void *obj, uint32_t key)
{
    MemoEnt *e = &g_memo[pm_hash((uint32_t)(uintptr_t)obj, key) & (MEMO_SLOTS - 1)];
    if (e->gen == g_pm_gen && e->obj == obj && e->key == key) {
        g_m_hits++;
        if (g_cfg.path_memo != 2)
            return e->mod;
        void *m = walk(obj, key);
        if (m != e->mod && g_m_bad++ < 8)
            tlog("path memo: findModule MISMATCH object %p key %08lx: remembered %p, walk %p", obj,
                 (unsigned long)key, e->mod, m);
        return m;
    }
    g_m_miss++;
    void *m = walk(obj, key);
    e->gen = g_pm_gen;
    e->obj = obj;
    e->key = key;
    e->mod = m;
    return m;
}
static void *THISCALL hk_find(void *obj, uint32_t key)
{
    g_finds++;
    if (pm_active())
        return memo_find(obj, key);
    return walk(obj, key);
}
int modules_install(int key_cache)
{
    g_key_cache = key_cache;
    return hook_create(VA_FIND_MODULE, (void *)hk_find, (void **)&orig_find);
}
void modules_stats(unsigned long *finds, unsigned long *calls)
{
    *finds = g_finds;
    *calls = g_calls;
}

void modules_memo_stats(unsigned long *hits, unsigned long *misses, unsigned long *bad)
{
    *hits = g_m_hits;
    *misses = g_m_miss;
    *bad = g_m_bad;
}
