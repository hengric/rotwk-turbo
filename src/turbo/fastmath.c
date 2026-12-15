#include "turbo.h"

typedef union {
    double d;
    uint64_t u;
} Bits;

static inline int is_zero_bits(uint64_t u)
{
    uint32_t lo = (uint32_t)u, hi = (uint32_t)(u >> 32) & 0x7fffffffu;
    __asm__("" : "+r"(lo), "+r"(hi));
    return (lo | hi) == 0;
}

static double __cdecl exact_floor(double x)
{
    Bits v = {x};
    int e = (int)((v.u >> 52) & 0x7ff) - 1023;
    if (e >= 52)
        return x;
    if (e < 0) {
        if (is_zero_bits(v.u))
            return x;
        return (v.u >> 63) ? -1.0 : 0.0;
    }
    uint64_t frac = 0x000fffffffffffffull >> e;
    if (!(v.u & frac))
        return x;
    if (v.u >> 63)
        v.u += frac;
    v.u &= ~frac;
    return v.d;
}

static double __cdecl exact_ceil(double x)
{
    Bits v = {x};
    int e = (int)((v.u >> 52) & 0x7ff) - 1023;
    if (e >= 52)
        return x;
    if (e < 0) {
        if (is_zero_bits(v.u))
            return x;
        return (v.u >> 63) ? -0.0 : 1.0;
    }
    uint64_t frac = 0x000fffffffffffffull >> e;
    if (!(v.u & frac))
        return x;
    if (!(v.u >> 63))
        v.u += frac;
    v.u &= ~frac;
    return v.d;
}

int fastmath_install(void)
{
    void *f = iat_patch("msvcr71.dll", "floor", (void *)exact_floor);
    void *c = iat_patch("msvcr71.dll", "ceil", (void *)exact_ceil);
    tlog("fastmath: floor %s, ceil %s", f ? "replaced" : "not imported", c ? "replaced" : "not imported");
    return f || c;
}

#include <emmintrin.h>
#include <string.h>

#define VA_TO_CELL 0x006e8ce6u
static int *(__cdecl *orig_to_cell)(int *out, int exact, const float *pos);

static inline int cell_of(float t)
{
    if (!(t > -2147483648.0f && t < 2147483648.0f))
        return (int)0x80000000;
    int i = _mm_cvttss_si32(_mm_set_ss(t));
    if ((float)i > t)
        i--;
    return i;
}

static int *__cdecl fast_to_cell(int *out, int exact, const float *pos)
{
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    if ((cw & 0x0f00) != 0 || (_mm_getcsr() & 0xffc0) != 0x1f80)
        return orig_to_cell(out, exact, pos);
    __m128 scale = _mm_load_ss((const float *)0x00bd83d4u), half = _mm_load_ss((const float *)0x00bd869cu);
    __m128 x = _mm_mul_ss(_mm_load_ss(pos), scale), y = _mm_mul_ss(_mm_load_ss(pos + 1), scale);
    if (!(exact & 0xff)) {
        x = _mm_add_ss(x, half);
        y = _mm_add_ss(y, half);
    }
    out[0] = cell_of(_mm_cvtss_f32(x));
    out[1] = cell_of(_mm_cvtss_f32(y));
    return out;
}

int fastcell_install(void)
{
    return hook_create(VA_TO_CELL, (void *)fast_to_cell, (void **)&orig_to_cell);
}

#define VA_AABB 0x00b26e70u
static void(THISCALL *orig_aabb)(const float *m, const float *c, const float *e, float *co, float *eo);
static long g_aabb_calls, g_aabb_slow, g_aabb_bad;

static inline int overlap(const float *a, int na, const float *b, int nb)
{
    return a < b + nb && b < a + na;
}

static inline void aabb_core(const float *m, const float *c, const float *e, float *co, float *eo)
{
    const __m128 abs = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    __m128 c0 = _mm_load_ss(c), c1 = _mm_load_ss(c + 1), c2 = _mm_load_ss(c + 2);
    __m128 e0 = _mm_load_ss(e), e1 = _mm_load_ss(e + 1), e2 = _mm_load_ss(e + 2);
    for (int i = 0; i < 3; i++, m += 4) {
        __m128 m0 = _mm_load_ss(m), m1 = _mm_load_ss(m + 1), m2 = _mm_load_ss(m + 2);
        __m128 s = _mm_load_ss(m + 3), t = _mm_setzero_ps();
        s = _mm_add_ss(_mm_mul_ss(c0, m0), s);
        t = _mm_add_ss(_mm_and_ps(_mm_mul_ss(m0, e0), abs), t);
        s = _mm_add_ss(_mm_mul_ss(m1, c1), s);
        t = _mm_add_ss(_mm_and_ps(_mm_mul_ss(m1, e1), abs), t);
        s = _mm_add_ss(_mm_mul_ss(c2, m2), s);
        t = _mm_add_ss(_mm_and_ps(_mm_mul_ss(e2, m2), abs), t);
        _mm_store_ss(co + i, s);
        _mm_store_ss(eo + i, t);
    }
}

static inline int has_nan(const float *m, const float *c, const float *e)
{
    __m128 a = _mm_loadu_ps(m), b = _mm_loadu_ps(m + 4), d = _mm_loadu_ps(m + 8);
    __m128 v = _mm_setr_ps(c[0], c[1], c[2], e[0]), w = _mm_setr_ps(e[1], e[2], 0.0f, 0.0f);
    __m128 n = _mm_or_ps(_mm_or_ps(_mm_cmpunord_ps(a, a), _mm_cmpunord_ps(b, b)),
                         _mm_or_ps(_mm_cmpunord_ps(d, d), _mm_or_ps(_mm_cmpunord_ps(v, v), _mm_cmpunord_ps(w, w))));
    return _mm_movemask_ps(n) != 0;
}

static void THISCALL fast_aabb(const float *m, const float *c, const float *e, float *co, float *eo)
{
    g_aabb_calls++;
    if (overlap(co, 3, c, 3) || overlap(co, 3, e, 3) || overlap(co, 3, m, 12) || overlap(eo, 3, c, 3) ||
        overlap(eo, 3, e, 3) || overlap(eo, 3, m, 12) || overlap(co, 3, eo, 3) || has_nan(m, c, e)) {
        g_aabb_slow++;
        orig_aabb(m, c, e, co, eo);
        return;
    }
    if (g_cfg.fast_aabb != 2) {
        aabb_core(m, c, e, co, eo);
        return;
    }
    float a[3], b[3];
    aabb_core(m, c, e, a, b);
    orig_aabb(m, c, e, co, eo);
    if (memcmp(a, co, sizeof a) || memcmp(b, eo, sizeof b)) {
        if (g_aabb_bad++ < 4)
            tlog("fast aabb: MISMATCH c %08lx %08lx %08lx -> ours %08lx %08lx %08lx / %08lx %08lx %08lx, game %08lx "
                 "%08lx %08lx / %08lx %08lx %08lx", ((unsigned long *)c)[0], ((unsigned long *)c)[1],
                 ((unsigned long *)c)[2], ((unsigned long *)a)[0], ((unsigned long *)a)[1], ((unsigned long *)a)[2],
                 ((unsigned long *)b)[0], ((unsigned long *)b)[1], ((unsigned long *)b)[2], ((unsigned long *)co)[0],
                 ((unsigned long *)co)[1], ((unsigned long *)co)[2], ((unsigned long *)eo)[0], ((unsigned long *)eo)[1],
                 ((unsigned long *)eo)[2]);
    }
}

int fastaabb_install(void)
{
    static const uint8_t head[6] = {0x8b, 0x44, 0x24, 0x10, 0x0f, 0x57};
    if (memcmp((const void *)VA_AABB, head, sizeof head) != 0) {
        tlog("fast aabb: unexpected code at %08lx - off", (unsigned long)VA_AABB);
        return 0;
    }
    return hook_create(VA_AABB, (void *)fast_aabb, (void **)&orig_aabb);
}

void fastaabb_report(void)
{
    tlog("fast aabb: %ld calls, %ld to the game's code (total)", g_aabb_calls, g_aabb_slow);
    if (g_cfg.fast_aabb == 2)
        tlog("fast aabb verify: %ld mismatches", g_aabb_bad);
}

#define VA_HEIGHT 0x0046a575u
static float(THISCALL *orig_height)(void *self, float x, float y, float *normal);
static long g_h_calls, g_h_slow, g_h_bad;

static inline float floor_small(float v)
{
    if (v == 0.0f)
        return v;
    int i = _mm_cvttss_si32(_mm_set_ss(v));
    if ((float)i > v)
        i--;
    return (float)i;
}

static inline int height_core(void *self, float x, float y, float *out)
{
    const uint8_t *map = *(uint8_t *const *)((uint8_t *)self + 0x37c0);
    if (!map)
        return 0;
    __m128 s = _mm_load_ss((const float *)0x00bd83d4u);
    float xs = _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(x), s)), ys = _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(y), s));
    if (!(xs > -8388608.0f && xs < 8388608.0f && ys > -8388608.0f && ys < 8388608.0f))
        return 0;
    float fx = floor_small(xs), fy = floor_small(ys);
    __m128 tx = _mm_sub_ss(_mm_set_ss(xs), _mm_set_ss(fx)), ty = _mm_sub_ss(_mm_set_ss(ys), _mm_set_ss(fy));
    int border = *(const int *)(map + 0x10), w = *(const int *)(map + 8);
    int cx = border + (int)fx, cy = border + (int)fy;
    if (cx > w - 3 || cy > *(const int *)(map + 0xc) - 3 || cy < 1 || cx < 1)
        return 0;
    const uint16_t *h = *(const uint16_t *const *)(map + 0x24);
    int idx = w * cy + cx;
    const uint16_t *p0 = h + idx, *p1 = h + idx + w;
    __m128 h00 = _mm_cvtsi32_ss(_mm_setzero_ps(), p0[0]), h11 = _mm_cvtsi32_ss(_mm_setzero_ps(), p1[1]);
    __m128 one = _mm_load_ss((const float *)0x00bd1908u), a, t, c;
    if (_mm_cvtss_f32(ty) <= _mm_cvtss_f32(tx)) {
        a = _mm_cvtsi32_ss(_mm_setzero_ps(), p0[1]);
        c = _mm_mul_ss(_mm_sub_ss(h11, a), ty);
        t = _mm_sub_ss(one, tx);
    } else {
        a = _mm_cvtsi32_ss(_mm_setzero_ps(), p1[0]);
        c = _mm_mul_ss(_mm_sub_ss(h11, a), tx);
        t = _mm_sub_ss(one, ty);
    }
    __m128 r = _mm_mul_ss(_mm_sub_ss(h00, a), t);
    r = _mm_add_ss(_mm_add_ss(r, c), a);
    r = _mm_mul_ss(r, _mm_load_ss((const float *)0x00bdb8ecu));
    _mm_store_ss(out, r);
    return 1;
}

static float THISCALL fast_height(void *self, float x, float y, float *normal)
{
    float r;
    g_h_calls++;
    if (normal || !height_core(self, x, y, &r)) {
        g_h_slow++;
        return orig_height(self, x, y, normal);
    }
    if (g_cfg.fast_grid == 2) {
        float g = orig_height(self, x, y, normal);
        if (memcmp(&g, &r, 4) && g_h_bad++ < 8)
            tlog("fast height: MISMATCH (%08lx, %08lx): ours %08lx, game %08lx", *(unsigned long *)&x,
                 *(unsigned long *)&y, *(unsigned long *)&r, *(unsigned long *)&g);
        return g;
    }
    return r;
}

#define VA_RADIUS 0x006eaf79u
static int(__cdecl *orig_radius)(const uint8_t *obj);
static long g_r_calls, g_r_slow, g_r_bad;

static inline int radius_core(const uint8_t *obj, int *out)
{
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    if ((cw & 0x0f00) != 0 || (_mm_getcsr() & 0xffc0) != 0x1f80)
        return 0;
    const uint8_t *t = *(const uint8_t *const *)(obj + 4);
    int n = (t[0x109] & 4) || (t[0x115] & 0x20) || (t[0x11f] & 0x80) ? 4 : 2;
    float r = _mm_cvtss_f32(_mm_mul_ss(_mm_load_ss((const float *)(obj + 0xb8)), _mm_load_ss((const float *)0x00bd889cu)));
    if (r > *(const float *)0x00bd83d8u && *(const float *)0x00bdbc6cu > r)
        r = *(const float *)0x00bdbc6cu;
    float o = *(const float *)(t + 0x53c);
    if (o > *(const float *)0x00c1b594u)
        r = o;
    __m128 v = _mm_mul_ss(_mm_set_ss(r), _mm_load_ss((const float *)0x00bd83d4u));
    float vf = _mm_cvtss_f32(_mm_add_ss(v, _mm_load_ss((const float *)0x00be29d4u)));
    if (!(vf > -8388608.0f && vf < 8388608.0f))
        return 0;
    int i = (int)floor_small(vf);
    *out = i == 0 ? 1 : i > 2 * n ? 2 * n + 1 : i;
    return 1;
}

static int __cdecl fast_radius(const uint8_t *obj)
{
    int r;
    g_r_calls++;
    if (!radius_core(obj, &r)) {
        g_r_slow++;
        return orig_radius(obj);
    }
    if (g_cfg.fast_grid == 2) {
        int g = orig_radius(obj);
        if (g != r && g_r_bad++ < 8)
            tlog("fast radius: MISMATCH object %p (radius %08lx): ours %d, game %d", (const void *)obj,
                 *(const unsigned long *)(obj + 0xb8), r, g);
        return g;
    }
    return r;
}

int fastgrid_install(void)
{
    static const uint8_t head[13] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x2c, 0x56, 0x8b, 0xf1, 0x83, 0xbe, 0xc0, 0x37};
    static const uint8_t rhead[12] = {0x55, 0x8b, 0xec, 0x51, 0x8b, 0x4d, 0x08, 0x8b, 0x41, 0x04, 0xf6, 0x80};
    int ok = 0;
    if (memcmp((const void *)VA_HEIGHT, head, sizeof head) != 0)
        tlog("fast grid: unexpected code at %08lx - height off", (unsigned long)VA_HEIGHT);
    else
        ok |= hook_create(VA_HEIGHT, (void *)fast_height, (void **)&orig_height);
    if (memcmp((const void *)VA_RADIUS, rhead, sizeof rhead) != 0)
        tlog("fast grid: unexpected code at %08lx - radius off", (unsigned long)VA_RADIUS);
    else
        ok |= hook_create(VA_RADIUS, (void *)fast_radius, (void **)&orig_radius);
    return ok;
}

void fastgrid_report(void)
{
    tlog("fast grid: height %ld calls, %ld to the game's code; radius %ld calls, %ld to the game's code (total)%s",
         g_h_calls, g_h_slow, g_r_calls, g_r_slow,
         g_cfg.fast_grid == 2 ? (g_h_bad || g_r_bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}

#define VA_LIGHT_EQ 0x0053f3b0u
static uint8_t(THISCALL *orig_lighteq)(const uint8_t *a, const uint8_t *b);
static unsigned long g_leq_calls, g_leq_bad;

static inline int feq3_at(const uint8_t *a, const uint8_t *b, uint32_t off)
{
    const float *fa = (const float *)(a + off), *fb = (const float *)(b + off);
    return fa[0] == fb[0] && fa[1] == fb[1] && fa[2] == fb[2];
}

static uint8_t lighteq_core(const uint8_t *a, const uint8_t *b)
{
    if (a == b)
        return 1;
    if (!feq3_at(a, b, 0x164))
        return 0;
    int32_t raw_a = *(const int32_t *)(a + 4), raw_b = *(const int32_t *)(b + 4);
    int32_t ca = raw_a > 0 ? raw_a : 0, cb = raw_b > 0 ? raw_b : 0;
    if (ca != cb)
        return 0;
    int32_t da = 0, db = 0;
    for (int32_t i = 0; i < ca; i++) {
        da += a[0x39 + i * 0x54] == 0;
        db += b[0x39 + i * 0x54] == 0;
    }
    if (da != db)
        return 0;
    const uint8_t *pa = a, *pb = b;
    for (int32_t i = 0; i < ca; i++, pa += 0x54, pb += 0x54) {
        if (pa[0x39] != 0) {
            if (!feq3_at(pa, pb, 0x5c) || !feq3_at(pa, pb, 0x3c) ||
                *(const float *)(pa + 0x4c) != *(const float *)(pb + 0x4c))
                return 0;
        } else {
            if (!feq3_at(pa, pb, 0x2c) || !feq3_at(pa, pb, 0x14))
                return 0;
        }
    }
    return 1;
}

static uint8_t THISCALL fast_lighteq(const uint8_t *a, const uint8_t *b)
{
    g_leq_calls++;
    uint8_t r = lighteq_core(a, b);
    if (g_cfg.fast_lighteq == 2) {
        uint8_t g = orig_lighteq(a, b) ? 1 : 0;
        if (r != g && g_leq_bad++ < 8)
            tlog("fast lighteq: MISMATCH (%p, %p) count (%d, %d): ours %u, game %u", (const void *)a, (const void *)b,
                 *(const int *)(a + 4), *(const int *)(b + 4), (unsigned)r, (unsigned)g);
        return g;
    }
    return r;
}

int fastlighteq_install(void)
{
    static const uint8_t head[12] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c, 0x8b, 0xf1, 0x3b, 0xf7, 0x75, 0x07};
    if (memcmp((const void *)VA_LIGHT_EQ, head, sizeof head) != 0) {
        tlog("fast lighteq: unexpected code at %08lx - off", (unsigned long)VA_LIGHT_EQ);
        return 0;
    }
    return hook_create(VA_LIGHT_EQ, (void *)fast_lighteq, (void **)&orig_lighteq);
}

void fastlighteq_report(void)
{
    tlog("fast lighteq: %lu calls (total)%s", g_leq_calls,
         g_cfg.fast_lighteq == 2 ? (g_leq_bad ? " - verify: MISMATCHES" : " - verify: 0 mismatches") : "");
}
