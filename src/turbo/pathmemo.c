#include "turbo.h"
#include <emmintrin.h>
#include <string.h>
#define VA_QUEUE    0x006f2364u
#define VA_ADJUST   0x006fe456u
#define VA_C2W      0x006e8e19u
#define C2W_SLOTS   4096
volatile LONG g_pm_depth;
DWORD g_pm_tid;
uint32_t g_pm_gen;
static uint16_t g_cw;
static uint32_t g_csr;
static unsigned long g_queue_calls, g_adjust_calls, g_leaks;
static void(THISCALL *orig_queue)(void *pf);
static uint32_t(THISCALL *orig_adjust)(void *pf, void *obj, void *loco, float *dest, const float *group);
static float *(__cdecl *orig_c2w)(float *out, int centre, int cx, int cy, int layer);
typedef struct {
    uint32_t gen;
    uint32_t cell;
    int32_t layer;
    float h;
} C2wEnt;
static C2wEnt g_c2w[C2W_SLOTS] __attribute__((aligned(64)));
static unsigned long g_c_hits, g_c_miss, g_c_bypass, g_c_bad;
static inline int scope_enter(void)
{
    DWORD t = cur_tid();
    if (g_pm_depth > 0) {
        if (t != g_pm_tid)
            return 0;
        g_pm_depth++;
        return 1;
    }
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    g_cw = cw;
    g_csr = _mm_getcsr() & 0xffc0u;
    g_pm_tid = t;
    g_pm_gen++;
    g_pm_depth = 1;
    return 1;
}

static void THISCALL hk_queue(void *pf)
{
    g_queue_calls++;
    int mine = scope_enter();
    orig_queue(pf);
    if (mine)
        g_pm_depth--;
}
static uint32_t THISCALL hk_adjust(void *pf, void *obj, void *loco, float *dest, const float *group)
{
    g_adjust_calls++;
    int mine = scope_enter();
    uint32_t r = orig_adjust(pf, obj, loco, dest, group);
    if (mine)
        g_pm_depth--;
    return r;
}

static inline int fpenv_same(void)
{
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return cw == g_cw && (_mm_getcsr() & 0xffc0u) == g_csr;
}
static inline int c2w_reads_result(uintptr_t ra)
{
    return ra == 0x006e901fu || ra == 0x006e9102u || ra == 0x006e938du || ra == 0x006f419au || ra == 0x006f4268u ||
           ra == 0x006f4353u;
}
static unsigned long g_c_result, g_c_result_out;
#ifdef TURBO_TEST_OLD_C2W
static void __cdecl hk_c2w_old(float *out, int centre, int cx, int cy, int layer)
{
    if (!pm_active() || (unsigned)cx >= 0x8000u || (unsigned)cy >= 0x8000u || !fpenv_same()) {
        if (g_pm_depth > 0)
            g_c_bypass++;
        orig_c2w(out, centre, cx, cy, layer);
        return;
    }
    if (c2w_reads_result((uintptr_t)__builtin_return_address(0)))
        g_c_result++;
    uint32_t c = (uint8_t)centre != 0;
    uint32_t cell = (uint32_t)cx | (uint32_t)cy << 15 | c << 30;
    C2wEnt *e = &g_c2w[pm_hash(cell, (uint32_t)layer) & (C2W_SLOTS - 1)];
    if (e->gen == g_pm_gen && e->cell == cell && e->layer == layer) {
        g_c_hits++;
        __m128 off = _mm_load_ss((const float *)(c ? 0x00bd869cu : 0x00bdd760u));
        __m128 sc = _mm_load_ss((const float *)0x00bd83d8u);
        out[0] = _mm_cvtss_f32(_mm_mul_ss(_mm_add_ss(_mm_cvtsi32_ss(_mm_setzero_ps(), cx), off), sc));
        out[1] = _mm_cvtss_f32(_mm_mul_ss(_mm_add_ss(_mm_cvtsi32_ss(_mm_setzero_ps(), cy), off), sc));
        out[2] = e->h;
        return;
    }
    g_c_miss++;
    orig_c2w(out, centre, cx, cy, layer);
    e->gen = g_pm_gen;
    e->cell = cell;
    e->layer = layer;
    e->h = out[2];
}
#endif
static float *__cdecl hk_c2w(float *out, int centre, int cx, int cy, int layer)
{
    if (!pm_active() || (unsigned)cx >= 0x8000u || (unsigned)cy >= 0x8000u || !fpenv_same()) {
        if (g_pm_depth > 0)
            g_c_bypass++;
        if (c2w_reads_result((uintptr_t)__builtin_return_address(0)))
            g_c_result_out++;
        return orig_c2w(out, centre, cx, cy, layer);
    }
    if (c2w_reads_result((uintptr_t)__builtin_return_address(0)))
        g_c_result++;
    uint32_t c = (uint8_t)centre != 0;
    uint32_t cell = (uint32_t)cx | (uint32_t)cy << 15 | c << 30;
    C2wEnt *e = &g_c2w[pm_hash(cell, (uint32_t)layer) & (C2W_SLOTS - 1)];
    if (e->gen == g_pm_gen && e->cell == cell && e->layer == layer) {
        g_c_hits++;
        __m128 off = _mm_load_ss((const float *)(c ? 0x00bd869cu : 0x00bdd760u));
        __m128 sc = _mm_load_ss((const float *)0x00bd83d8u);
        float x = _mm_cvtss_f32(_mm_mul_ss(_mm_add_ss(_mm_cvtsi32_ss(_mm_setzero_ps(), cx), off), sc));
        float y = _mm_cvtss_f32(_mm_mul_ss(_mm_add_ss(_mm_cvtsi32_ss(_mm_setzero_ps(), cy), off), sc));
        if (g_cfg.path_memo != 2) {
            out[0] = x;
            out[1] = y;
            out[2] = e->h;
            return out;
        }
        float memo[3] = {x, y, e->h};
        float *g = orig_c2w(out, centre, cx, cy, layer);
        if ((memcmp(memo, out, sizeof memo) || g != out) && g_c_bad++ < 8)
            tlog("path memo: cell->world MISMATCH cell %d,%d centre %lu layer %d: remembered %08lx %08lx %08lx, "
                 "game %08lx %08lx %08lx (returned %p, out %p)", cx, cy, (unsigned long)c, layer,
                 *(unsigned long *)&memo[0], *(unsigned long *)&memo[1], *(unsigned long *)&memo[2],
                 *(unsigned long *)&out[0], *(unsigned long *)&out[1], *(unsigned long *)&out[2], (void *)g,
                 (void *)out);
        return g;
    }
    g_c_miss++;
    float *g = orig_c2w(out, centre, cx, cy, layer);
    e->gen = g_pm_gen;
    e->cell = cell;
    e->layer = layer;
    e->h = out[2];
    return g;
}
#define VA_REL      0x0068d7abu
#define VA_CRUSH    0x00663f48u
#define VA_SPEED    0x005e3f49u
#define VA_PARITY   0x006ecfc5u
#define PAIR_SLOTS  4096
#define OBJ_SLOTS   2048
typedef struct {
    uint32_t gen, a, b, v;
} Ent;
static Ent g_rel[PAIR_SLOTS] __attribute__((aligned(64)));
static Ent g_speed[OBJ_SLOTS] __attribute__((aligned(64)));
static Ent g_crush[OBJ_SLOTS] __attribute__((aligned(64)));
static Ent g_par[OBJ_SLOTS] __attribute__((aligned(64)));
typedef struct {
    unsigned long hits, miss, bad;
} Count;
static Count g_n_rel, g_n_speed, g_n_crush, g_n_par;
typedef int(THISCALL *RelFn)(void *self, const void *that);
typedef int(THISCALL *CrushFn)(void *ai, uint32_t unused);
typedef float(THISCALL *SpeedFn)(void *loco, void *obj);
typedef uint32_t(__cdecl *ParFn)(const void *obj);
static inline Ent *find(Ent *t, unsigned slots, uint32_t a, uint32_t b, int *hit)
{
    Ent *e = &t[pm_hash(a, b) & (slots - 1)];
    *hit = e->gen == g_pm_gen && e->a == a && e->b == b;
    return e;
}
static inline void put(Ent *e, uint32_t a, uint32_t b, uint32_t v)
{
    e->gen = g_pm_gen;
    e->a = a;
    e->b = b;
    e->v = v;
}
static void mismatch(Count *n, const char *what, uint32_t a, uint32_t b, uint32_t memo, uint32_t game)
{
    if (n->bad++ < 8)
        tlog("path memo: %s MISMATCH %08lx %08lx: remembered %08lx, game %08lx", what, (unsigned long)a,
             (unsigned long)b, (unsigned long)memo, (unsigned long)game);
}
static int THISCALL m_rel(void *self, const void *that)
{
    if (!pm_active() || !fpenv_same())
        return ((RelFn)VA_REL)(self, that);
    int hit;
    uint32_t a = (uint32_t)(uintptr_t)self, b = (uint32_t)(uintptr_t)that;
    Ent *e = find(g_rel, PAIR_SLOTS, a, b, &hit);
    if (hit) {
        g_n_rel.hits++;
        if (g_cfg.path_memo != 2)
            return (int)e->v;
        int g = ((RelFn)VA_REL)(self, that);
        if ((uint32_t)g != e->v)
            mismatch(&g_n_rel, "relationship", a, b, e->v, (uint32_t)g);
        return g;
    }
    g_n_rel.miss++;
    int r = ((RelFn)VA_REL)(self, that);
    put(e, a, b, (uint32_t)r);
    return r;
}
static int THISCALL m_crush(void *ai, uint32_t unused)
{
    if (!pm_active() || !fpenv_same())
        return ((CrushFn)VA_CRUSH)(ai, unused);
    int hit;
    uint32_t a = (uint32_t)(uintptr_t)ai;
    Ent *e = find(g_crush, OBJ_SLOTS, a, 0, &hit);
    if (hit) {
        g_n_crush.hits++;
        if (g_cfg.path_memo != 2)
            return (int)e->v;
        int g = ((CrushFn)VA_CRUSH)(ai, unused);
        if ((uint32_t)g != e->v)
            mismatch(&g_n_crush, "crusher weight", a, 0, e->v, (uint32_t)g);
        return g;
    }
    g_n_crush.miss++;
    int r = ((CrushFn)VA_CRUSH)(ai, unused);
    put(e, a, 0, (uint32_t)r);
    return r;
}
static float THISCALL m_speed(void *loco, void *obj)
{
    if (!pm_active() || !fpenv_same())
        return ((SpeedFn)VA_SPEED)(loco, obj);
    int hit;
    uint32_t a = (uint32_t)(uintptr_t)loco, b = (uint32_t)(uintptr_t)obj;
    Ent *e = find(g_speed, OBJ_SLOTS, a, b, &hit);
    float r;
    if (hit) {
        g_n_speed.hits++;
        memcpy(&r, &e->v, 4);
        if (g_cfg.path_memo != 2)
            return r;
        float g = ((SpeedFn)VA_SPEED)(loco, obj);
        uint32_t gb;
        memcpy(&gb, &g, 4);
        if (gb != e->v)
            mismatch(&g_n_speed, "speed", a, b, e->v, gb);
        return g;
    }
    g_n_speed.miss++;
    r = ((SpeedFn)VA_SPEED)(loco, obj);
    uint32_t rb;
    memcpy(&rb, &r, 4);
    put(e, a, b, rb);
    return r;
}
static uint32_t __cdecl m_parity(const void *obj)
{
    if (!pm_active() || !fpenv_same())
        return ((ParFn)VA_PARITY)(obj);
    int hit;
    uint32_t a = (uint32_t)(uintptr_t)obj;
    Ent *e = find(g_par, OBJ_SLOTS, a, 0, &hit);
    if (hit) {
        g_n_par.hits++;
        if (g_cfg.path_memo != 2)
            return e->v;
        uint32_t g = ((ParFn)VA_PARITY)(obj);
        if (g != e->v)
            mismatch(&g_n_par, "footprint parity", a, 0, e->v, g);
        return g;
    }
    g_n_par.miss++;
    uint32_t r = ((ParFn)VA_PARITY)(obj);
    put(e, a, 0, r);
    return r;
}
static int call_site_ok(uintptr_t site, uintptr_t expect)
{
    const uint8_t *p = (const uint8_t *)site;
    return p[0] == 0xe8 && site + 5 + (uintptr_t)(intptr_t) * (const int32_t *)(p + 1) == expect;
}
static void call_site_set(uintptr_t site, void *fn)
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
} g_sites[] = {
    {0x006ed2ecu, VA_REL, (void *)m_rel},
    {0x006ed325u, VA_CRUSH, (void *)m_crush},
    {0x006ed332u, VA_CRUSH, (void *)m_crush},
    {0x006ed3d1u, VA_SPEED, (void *)m_speed},
    {0x006ed414u, VA_SPEED, (void *)m_speed},
    {0x006ed05au, VA_PARITY, (void *)m_parity},
    {0x006ed032u, VA_PARITY, (void *)m_parity},
};
#define VA_ATTACK_PATH 0x006668cau
void test_attack_fail(void);
__asm__(".globl _test_attack_fail\n"
        "_test_attack_fail:\n"
        "  xorl %eax, %eax\n"
        "  ret $0xc\n");
int test_attack_fallback_install(void)
{
    static const uint8_t head[5] = {0xb8, 0xd4, 0x71, 0xb8, 0x00};
    void *unused;
    if (memcmp((const void *)VA_ATTACK_PATH, head, sizeof head) ||
        !hook_create(VA_ATTACK_PATH, (void *)test_attack_fail, &unused)) {
        tlog("test attack fallback: unexpected code - off");
        return 0;
    }
    tlog("test attack fallback: computeAttackPath always fails (a test - the logic is not the game's)");
    return 1;
}
void pathmemo_phase(void)
{
    if (g_pm_depth) {
        if (g_leaks++ < 4)
            tlog("path memo: query depth %ld at a logic phase start - reset", (long)g_pm_depth);
        g_pm_depth = 0;
    }
}
int pathmemo_install(void)
{
    static const uint8_t qhead[13] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x4c, 0x53, 0x8b, 0xd9, 0x80, 0x7b, 0x08, 0x00};
    static const uint8_t ahead[16] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x9c, 0x00, 0x00, 0x00, 0x80, 0x3d, 0x85, 0x91,
                                      0xde, 0x00, 0x00};
    static const uint8_t chead[18] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x0c, 0x80, 0x7d, 0x0c, 0x00, 0xf3, 0x0f, 0x10,
                                      0x0d, 0xd8, 0x83, 0xbd, 0x00};
    if (memcmp((const void *)VA_QUEUE, qhead, sizeof qhead) || memcmp((const void *)VA_ADJUST, ahead, sizeof ahead) ||
        memcmp((const void *)VA_C2W, chead, sizeof chead)) {
        tlog("path memo: unexpected code - off");
        return 0;
    }
#ifdef TURBO_TEST_OLD_C2W
    void *c2w = (void *)hk_c2w_old;
    tlog("path memo: TEST BUILD - the cell->world replacement of 1.6.4");
#else
    void *c2w = (void *)hk_c2w;
#endif
    if (!hook_create(VA_QUEUE, (void *)hk_queue, (void **)&orig_queue) ||
        !hook_create(VA_ADJUST, (void *)hk_adjust, (void **)&orig_adjust) ||
        !hook_create(VA_C2W, c2w, (void **)&orig_c2w))
        return 0;
    unsigned i, n = sizeof g_sites / sizeof g_sites[0];
    for (i = 0; i < n && call_site_ok(g_sites[i].site, g_sites[i].target); i++)
        ;
    if (i < n) {
        tlog("path memo: unexpected call at %08lx - crowd check pairs not remembered", (unsigned long)g_sites[i].site);
        return 1;
    }
    for (i = 0; i < n; i++)
        call_site_set(g_sites[i].site, g_sites[i].fn);
    return 1;
}
void pathmemo_report(void)
{
    unsigned long mh, mm, mb;
    modules_memo_stats(&mh, &mm, &mb);
    int bad = mb || g_c_bad || g_n_rel.bad || g_n_crush.bad || g_n_speed.bad || g_n_par.bad;
    tlog("path memo: %lu queue passes, %lu adjustDestination; remembered / computed: findModule %lu / %lu, "
         "cell->world %lu / %lu (%lu bypassed; callers of the result: %lu in a query, %lu outside), "
         "relationship %lu / %lu, crusher %lu / %lu, speed %lu / %lu, parity %lu / %lu (total)%s",
         g_queue_calls, g_adjust_calls, mh, mm, g_c_hits, g_c_miss, g_c_bypass, g_c_result, g_c_result_out, g_n_rel.hits,
         g_n_rel.miss, g_n_crush.hits, g_n_crush.miss, g_n_speed.hits, g_n_speed.miss, g_n_par.hits, g_n_par.miss,
         g_cfg.path_memo == 2 ? (bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}
