#include "turbo.h"
#include <emmintrin.h>
#define VA_DEC_SCALAR 0x005b19c0u
#define VA_DEC_QUAT   0x005b1c00u
#define CH_FRAMES  0x0c
#define CH_VECLEN  0x10
#define CH_SCALE   0x14
#define CH_INIT    0x18
#define CH_DATA    0x28
#define TABLE_BUDGET (24u << 20)
typedef void(THISCALL *Dec_t)(void *ch, float *src, uint32_t s, uint32_t f, float *o0, float *o1);
static Dec_t o_scalar, o_quat;

static volatile uint32_t g_calls[2], g_restarts[2], g_steps[2], g_far[2], g_fast[2], g_bad;
static void count(int k, uint32_t s, uint32_t f)
{
    g_calls[k]++;
    if (f < s) {
        g_restarts[k]++;
        s = 0;
    }
    g_steps[k] += f + 1 - s;
    if (f + 1 - s > 16)
        g_far[k]++;
}

typedef struct {
    uintptr_t data;
    uint32_t n, vl;
    float scale, init[4];
    float v[];
} Tab;
typedef struct {
    void *ch;
    Tab *t;
} Slot;

static Slot *g_map;
static uint32_t g_cap, g_used;
static HANDLE g_heap;
static uint32_t g_tables, g_table_bytes;
static uint32_t hash(void *p)
{
    return (uint32_t)(((uintptr_t)p >> 3) * 2654435761u);
}
static int same_channel(const Tab *t, const uint8_t *ch, uint32_t vl)
{
    return t->data == *(const uintptr_t *)(ch + CH_DATA) && t->n == *(const uint32_t *)(ch + CH_FRAMES) &&
           t->vl == vl && memcmp(&t->scale, ch + CH_SCALE, 4) == 0 && memcmp(t->init, ch + CH_INIT, 4 * vl) == 0;
}
static Tab *build(uint8_t *ch, uint32_t vl, Dec_t dec)
{
    uint32_t n = *(uint32_t *)(ch + CH_FRAMES);
    if (n < 2 || n > 100000 || *(uint32_t *)(ch + CH_VECLEN) != vl || !*(uintptr_t *)(ch + CH_DATA))
        return NULL;
    SIZE_T bytes = sizeof(Tab) + (SIZE_T)n * vl * 4;
    if (g_table_bytes + bytes > TABLE_BUDGET)
        return NULL;
    Tab *t = (Tab *)HeapAlloc(g_heap, 0, bytes);
    if (!t)
        return NULL;
    t->data = *(uintptr_t *)(ch + CH_DATA);
    t->n = n;
    t->vl = vl;
    memcpy(&t->scale, ch + CH_SCALE, 4);
    memset(t->init, 0, sizeof t->init);
    memcpy(t->init, ch + CH_INIT, 4 * vl);
    memcpy(t->v, ch + CH_INIT, 4 * vl);
    float next[4];
    for (uint32_t k = 0; k + 1 < n; k++)
        dec(ch, t->v + k * vl, k, k + 1, t->v + (k + 1) * vl, next);
    g_tables++;
    g_table_bytes += (uint32_t)bytes;
    return t;
}
static void grow(void)
{
    uint32_t cap = g_cap ? g_cap * 2 : 8192;
    Slot *m = (Slot *)HeapAlloc(g_heap, HEAP_ZERO_MEMORY, cap * sizeof(Slot));
    if (!m)
        return;
    for (uint32_t i = 0; i < g_cap; i++)
        if (g_map[i].ch) {
            uint32_t j = hash(g_map[i].ch) & (cap - 1);
            while (m[j].ch)
                j = (j + 1) & (cap - 1);
            m[j] = g_map[i];
        }
    if (g_map)
        HeapFree(g_heap, 0, g_map);
    g_map = m;
    g_cap = cap;
}
void anim_dm_clear(void);
static Tab *table(void *ch, uint32_t vl, Dec_t dec)
{
    if (g_used * 10 >= g_cap * 7)
        grow();
    if (!g_cap)
        return NULL;
    uint32_t j = hash(ch) & (g_cap - 1);
    while (g_map[j].ch && g_map[j].ch != ch)
        j = (j + 1) & (g_cap - 1);
    Slot *s = &g_map[j];
    if (s->ch && s->t && same_channel(s->t, (uint8_t *)ch, vl))
        return s->t;
    if (s->t) {
        if (!g_cfg.anim_threads) {
            g_table_bytes -= (uint32_t)(sizeof(Tab) + (SIZE_T)s->t->n * s->t->vl * 4);
            g_tables--;
            HeapFree(g_heap, 0, s->t);
        }
        s->t = NULL;
    }
    if (!s->ch) {
        s->ch = ch;
        g_used++;
    }
    s->t = build((uint8_t *)ch, vl, dec);
    return s->t;
}
void anim_reset(void)
{
    if (!g_heap)
        return;
    HeapDestroy(g_heap);
    g_heap = HeapCreate(HEAP_NO_SERIALIZE, 1 << 20, 0);
    g_map = NULL;
    g_cap = g_used = g_tables = g_table_bytes = 0;
    anim_dm_clear();
}

static int lookup(void *ch, uint32_t vl, Dec_t dec, const float *src, uint32_t s, uint32_t f, float *o0, float *o1)
{
    if (GetCurrentThreadId() != g_main_tid)
        return 0;
    Tab *t = table(ch, vl, dec);
    if (!t || f >= t->n - 1)
        return 0;
    if (f >= s && (s >= t->n || memcmp(src, t->v + s * vl, 4 * vl) != 0))
        return 0;
    memcpy(o0, t->v + f * vl, 4 * vl);
    memcpy(o1, t->v + (f + 1) * vl, 4 * vl);
    return 1;
}
static void decode(int k, uint32_t vl, Dec_t dec, void *ch, float *src, uint32_t s, uint32_t f, float *o0,
                   float *o1)
{
    if (g_cfg.anim_stats)
        count(k, s, f);
    if (g_cfg.anim_table == 2) {
        float in[4], a0[4], a1[4];
        memcpy(in, src, 4 * vl);
        int fast = lookup(ch, vl, dec, in, s, f, a0, a1);
        dec(ch, src, s, f, o0, o1);
        if (fast && (memcmp(a0, o0, 4 * vl) != 0 || memcmp(a1, o1, 4 * vl) != 0) && g_bad++ < 20)
            tlog("anim table MISMATCH channel %p vl %u s %u f %u", ch, vl, s, f);
        g_fast[k] += fast;
        return;
    }
    if (g_cfg.anim_table && lookup(ch, vl, dec, src, s, f, o0, o1)) {
        g_fast[k]++;
        return;
    }
    dec(ch, src, s, f, o0, o1);
}
#define DM 16384
typedef struct {
    void *ch;
    Tab *t;
} Dm;
static Dm g_dm[DM] __attribute__((aligned(8)));
static inline uint32_t tid_now(void)
{
    uint32_t t;
    __asm__("movl %%fs:0x24, %0" : "=r"(t));
    return t;
}
static inline Tab *table_fast(uint8_t *ch, uint32_t vl, Dec_t dec)
{
    uint32_t i = ((uintptr_t)ch >> 4) & (DM - 1);
    Tab *t = g_dm[i].t;
    if (g_dm[i].ch == ch && t && t->data == *(uintptr_t *)(ch + CH_DATA) &&
        t->n == *(uint32_t *)(ch + CH_FRAMES) && *(uint32_t *)&t->scale == *(uint32_t *)(ch + CH_SCALE) &&
        *(uint32_t *)t->init == *(uint32_t *)(ch + CH_INIT))
        return t;
    t = table(ch, vl, dec);
    _mm_storel_epi64((__m128i *)&g_dm[i], _mm_set_epi32(0, 0, (int)(uintptr_t)t, (int)(uintptr_t)ch));
    return t;
}

static inline Tab *table_peek(uint8_t *ch)
{
    __m128i e = _mm_loadl_epi64((const __m128i *)&g_dm[((uintptr_t)ch >> 4) & (DM - 1)]);
    Tab *t = (Tab *)(uintptr_t)(uint32_t)_mm_cvtsi128_si32(_mm_srli_epi64(e, 32));
    if ((uint8_t *)(uintptr_t)(uint32_t)_mm_cvtsi128_si32(e) == ch && t && t->data == *(uintptr_t *)(ch + CH_DATA) &&
        t->n == *(uint32_t *)(ch + CH_FRAMES) && *(uint32_t *)&t->scale == *(uint32_t *)(ch + CH_SCALE) &&
        *(uint32_t *)t->init == *(uint32_t *)(ch + CH_INIT))
        return t;
    return NULL;
}
void anim_dm_clear(void)
{
    memset(g_dm, 0, sizeof g_dm);
}
static void THISCALL h_scalar(void *ch, float *src, uint32_t s, uint32_t f, float *o0, float *o1)
{
    if (g_cfg.anim_table == 1 && !g_cfg.anim_stats) {
        Tab *t = tid_now() == g_main_tid ? table_fast((uint8_t *)ch, 1, o_scalar) : table_peek((uint8_t *)ch);
        if (t && t->vl == 1 && f < t->n - 1) {
            const uint32_t *v = (const uint32_t *)t->v;
            if (f < s || (s < t->n && *(const uint32_t *)src == v[s])) {
                uint32_t a = v[f], b = v[f + 1];
                *(uint32_t *)o0 = a;
                *(uint32_t *)o1 = b;
                return;
            }
        }
        o_scalar(ch, src, s, f, o0, o1);
        return;
    }
    decode(0, 1, o_scalar, ch, src, s, f, o0, o1);
}
static void THISCALL h_quat(void *ch, float *src, uint32_t s, uint32_t f, float *o0, float *o1)
{
    if (g_cfg.anim_table == 1 && !g_cfg.anim_stats) {
        Tab *t = tid_now() == g_main_tid ? table_fast((uint8_t *)ch, 4, o_quat) : table_peek((uint8_t *)ch);
        if (t && t->vl == 4 && f < t->n - 1) {
            __m128i want = _mm_loadu_si128((const __m128i *)src);
            if (f < s || (s < t->n && _mm_movemask_epi8(_mm_cmpeq_epi32(
                                          want, _mm_loadu_si128((const __m128i *)(t->v + 4 * s)))) == 0xFFFF)) {
                __m128i a = _mm_loadu_si128((const __m128i *)(t->v + 4 * f));
                __m128i b = _mm_loadu_si128((const __m128i *)(t->v + 4 * f + 4));
                _mm_storeu_si128((__m128i *)o0, a);
                _mm_storeu_si128((__m128i *)o1, b);
                return;
            }
        }
        o_quat(ch, src, s, f, o0, o1);
        return;
    }
    decode(1, 4, o_quat, ch, src, s, f, o0, o1);
}
int anim_install(void)
{
    g_heap = HeapCreate(HEAP_NO_SERIALIZE, 1 << 20, 0);
    if (!g_heap)
        return 0;
    return hook_create(VA_DEC_SCALAR, (void *)h_scalar, (void **)&o_scalar) &&
           hook_create(VA_DEC_QUAT, (void *)h_quat, (void **)&o_quat);
}
#include "animmath.h"
#define VT_GET_SCALAR 0x00becd4cu
#define VT_GET_QUAT   0x00becd54u
#define VA_GET_SCALAR 0x005b20aau
#define VA_GET_QUAT   0x005b226eu
#define VA_NLERP      0x00b2b720u
typedef void(THISCALL *Get_t)(void *ch, float frame, float *out, uint8_t **cursor);
typedef void(__cdecl *Nlerp_t)(float *out, const float *q0, const float *q1, float a);
#define GAME_GET_SCALAR ((Get_t)VA_GET_SCALAR)
#define GAME_GET_QUAT   ((Get_t)VA_GET_QUAT)
#define GAME_NLERP      ((Nlerp_t)VA_NLERP)
static volatile uint32_t g_fa_fast[2], g_fa_slow[2], g_fa_nslow, g_fa_bad;
static inline int eq16(const void *a, const void *b)
{
    return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)a),
                                             _mm_loadu_si128((const __m128i *)b))) == 0xffff;
}
static inline const float *fa_values(uint8_t *ch, uint32_t vl, Dec_t dec, uint32_t s, const float *src, uint32_t f,
                                     int main)
{
    if (*(uint32_t *)(ch + CH_VECLEN) != vl)
        return NULL;
    Tab *t = main ? table_fast(ch, vl, dec) : table_peek(ch);
    if (!t || t->vl != vl || f >= t->n - 1)
        return NULL;
    if (f >= s && (s >= t->n || (vl == 1 ? *(const uint32_t *)src != *(const uint32_t *)(t->v + s)
                                         : !eq16(src, t->v + 4 * s))))
        return NULL;
    return t->v + f * vl;
}
static inline __m128 fa_split(float frame, int *fi)
{
    __m128 fr = _mm_set_ss(frame);
    *fi = _mm_cvttss_si32(fr);
    return _mm_sub_ss(fr, _mm_cvtsi32_ss(_mm_setzero_ps(), *fi));
}
static inline int fa_overlap(const void *out, uint32_t n, const uint8_t *rec, uint32_t m)
{
    return (const uint8_t *)out < rec + m && rec < (const uint8_t *)out + n;
}
static void THISCALL fa_scalar(uint8_t *ch, float frame, float *out, uint8_t **cursor)
{
    int fi, main = tid_now() == g_main_tid;
    __m128 a = fa_split(frame, &fi);
    {
        uint8_t *rec = cursor ? *cursor : NULL;
        const float *v = fa_values(ch, 1, o_scalar, rec ? *(uint32_t *)rec : 0,
                                   rec ? (const float *)(rec + 4) : (const float *)(ch + CH_INIT), (uint32_t)fi, main);
        if (v && !(rec && fa_overlap(out, 4, rec, 12))) {
            if (!rec) {
                if (am_lerp(out, v, a)) {
                    g_fa_fast[0] += main;
                    return;
                }
            } else {
                float tmp[2];
                memcpy(tmp, v, 8);
                if (am_lerp(out, tmp, a)) {
                    memcpy(rec + 4, tmp, 8);
                    *(uint32_t *)rec = (uint32_t)fi;
                    *cursor = rec + 12;
                    g_fa_fast[0] += main;
                    return;
                }
            }
        }
    }
    g_fa_slow[0] += main;
    GAME_GET_SCALAR(ch, frame, out, cursor);
}
static void THISCALL fa_quat(uint8_t *ch, float frame, float *out, uint8_t **cursor)
{
    int fi, main = tid_now() == g_main_tid;
    __m128 a = fa_split(frame, &fi);
    {
        uint8_t *rec = cursor ? *cursor : NULL;
        const float *v = fa_values(ch, 4, o_quat, rec ? *(uint32_t *)rec : 0,
                                   rec ? (const float *)(rec + 4) : (const float *)(ch + CH_INIT), (uint32_t)fi, main);
        if (v && !(rec && fa_overlap(out, 16, rec, 36))) {
            const float *q = v;
            if (rec) {
                _mm_storeu_ps((float *)(rec + 4), _mm_loadu_ps(v));
                _mm_storeu_ps((float *)(rec + 20), _mm_loadu_ps(v + 4));
                *(uint32_t *)rec = (uint32_t)fi;
                *cursor = rec + 36;
                q = (const float *)(rec + 4);
            }
            if (!(am_fpu_ok() && am_nlerp(out, q, q + 4, a))) {
                g_fa_nslow += main;
                GAME_NLERP(out, q, q + 4, _mm_cvtss_f32(a));
            }
            g_fa_fast[1] += main;
            return;
        }
    }
    g_fa_slow[1] += main;
    GAME_GET_QUAT(ch, frame, out, cursor);
}
static void fa_mismatch(int k, uint8_t *ch, float frame, uint8_t *rec, uint32_t pf, const float *pr, const float *po,
                        const float *out)
{
    if (g_fa_bad++ >= 20)
        return;
    uint32_t vl = k ? 4 : 1;
    const uint32_t *P = (const uint32_t *)pr, *O = (const uint32_t *)po, *G = (const uint32_t *)out;
    tlog("fast anim MISMATCH %s channel %p frame %08lx: rec %p frame %lu/%lu v0 %08lx/%08lx v1 %08lx/%08lx, out "
         "%08lx %08lx %08lx %08lx / game %08lx %08lx %08lx %08lx", k ? "quat" : "scalar", ch,
         (unsigned long)*(uint32_t *)&frame, rec, (unsigned long)pf, rec ? (unsigned long)*(uint32_t *)rec : 0ul,
         (unsigned long)P[0], rec ? (unsigned long)*(uint32_t *)(rec + 4) : 0ul, (unsigned long)P[vl],
         rec ? (unsigned long)*(uint32_t *)(rec + 4 + 4 * vl) : 0ul, (unsigned long)O[0],
         (unsigned long)(k ? O[1] : 0), (unsigned long)(k ? O[2] : 0), (unsigned long)(k ? O[3] : 0),
         (unsigned long)G[0], (unsigned long)(k ? G[1] : 0), (unsigned long)(k ? G[2] : 0),
         (unsigned long)(k ? G[3] : 0));
}
static void fa_verify(int k, uint8_t *ch, float frame, float *out, uint8_t **cursor)
{
    uint32_t vl = k ? 4 : 1, rs = 4 + 8 * vl;
    float pr[8], po[4];
    int fi, ok = 0, nl = 0;
    __m128 a = fa_split(frame, &fi);
    uint8_t *rec = cursor ? *cursor : NULL;
    if (tid_now() == g_main_tid) {
        const float *v = fa_values(ch, vl, k ? o_quat : o_scalar, rec ? *(uint32_t *)rec : 0,
                                   rec ? (const float *)(rec + 4) : (const float *)(ch + CH_INIT), (uint32_t)fi, 1);
        if (v && !(rec && fa_overlap(out, 4 * vl, rec, rs))) {
            memcpy(pr, v, 8 * vl);
            ok = 1;
            if (k) {
                if (!(am_fpu_ok() && am_nlerp(po, pr, pr + 4, a))) {
                    nl = 1;
                    GAME_NLERP(po, pr, pr + 4, _mm_cvtss_f32(a));
                }
            } else if (!am_lerp(po, pr, a))
                ok = 0;
        }
    }
    (k ? GAME_GET_QUAT : GAME_GET_SCALAR)(ch, frame, out, cursor);
    if (!ok) {
        g_fa_slow[k]++;
        return;
    }
    g_fa_fast[k]++;
    g_fa_nslow += nl;
    int bad = memcmp(po, out, 4 * vl) != 0;
    if (rec)
        bad |= *(uint32_t *)rec != (uint32_t)fi || memcmp(rec + 4, pr, 8 * vl) != 0 || *cursor != rec + rs;
    if (bad)
        fa_mismatch(k, ch, frame, rec, (uint32_t)fi, pr, po, out);
}
static void THISCALL fa_scalar_v(uint8_t *ch, float frame, float *out, uint8_t **cursor)
{
    fa_verify(0, ch, frame, out, cursor);
}
static void THISCALL fa_quat_v(uint8_t *ch, float frame, float *out, uint8_t **cursor)
{
    fa_verify(1, ch, frame, out, cursor);
}
static int fa_slot(uintptr_t slot, uintptr_t want, void *fn)
{
    DWORD old;
    if (*(uintptr_t *)slot != want || !VirtualProtect((void *)slot, 4, PAGE_READWRITE, &old))
        return 0;
    *(void **)slot = fn;
    VirtualProtect((void *)slot, 4, old, &old);
    return 1;
}
int fastanim_install(int mode)
{
    static const uint8_t gs[] = {0x55, 0x8b, 0xec, 0x51, 0x51, 0xf3, 0x0f, 0x10, 0x45, 0x08};
    static const uint8_t gq[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x28, 0xf3, 0x0f, 0x10, 0x45, 0x08};
    static const uint8_t nlerp[] = {0x8b, 0x44, 0x24, 0x08, 0x8b, 0x4c, 0x24, 0x0c, 0xf3, 0x0f, 0x10, 0x10};
    if (!o_scalar || !o_quat || memcmp((const void *)VA_GET_SCALAR, gs, sizeof gs) != 0 ||
        memcmp((const void *)VA_GET_QUAT, gq, sizeof gq) != 0 || memcmp((const void *)VA_NLERP, nlerp, sizeof nlerp) ||
        *(const uint32_t *)0x005b20e7u != 0xfffff8d5u || *(const uint32_t *)0x005b22a9u != 0xfffff953u ||
        *(const uint32_t *)0x005b22c2u != 0x0057945au || *(const uint32_t *)0x00bd1908u != 0x3f800000u) {
        tlog("fast anim: unexpected code - off");
        return 0;
    }
    if (!fa_slot(VT_GET_SCALAR, VA_GET_SCALAR, (void *)(mode == 2 ? fa_scalar_v : fa_scalar)) ||
        !fa_slot(VT_GET_QUAT, VA_GET_QUAT, (void *)(mode == 2 ? fa_quat_v : fa_quat))) {
        tlog("fast anim: vtable slots not as expected - off");
        return 0;
    }
    tlog("fast anim: channel getters replaced%s", mode == 2 ? " (verify)" : "");
    return 1;
}
void fastanim_report(int frames)
{
    static uint32_t lf[2], ls[2], ln, lb;
    uint32_t f0 = g_fa_fast[0] - lf[0], f1 = g_fa_fast[1] - lf[1], s0 = g_fa_slow[0] - ls[0],
             s1 = g_fa_slow[1] - ls[1], n = g_fa_nslow - ln, b = g_fa_bad - lb;
    lf[0] += f0;
    lf[1] += f1;
    ls[0] += s0;
    ls[1] += s1;
    ln += n;
    lb += b;
    if (frames > 0 && (f0 | f1 | s0 | s1))
        tlog("fast anim: scalar %.0f + %.0f game's, quat %.0f + %.0f game's per frame, %.0f game's nlerp%s",
             (double)f0 / frames, (double)s0 / frames, (double)f1 / frames, (double)s1 / frames, (double)n / frames,
             b ? " - MISMATCH" : "");
}
void anim_report(int frames)
{
    static uint32_t lc[2], lr[2], ls[2], lf[2], lq[2], lb;
    if (frames <= 0)
        return;
    for (int k = 0; k < 2; k++) {
        uint32_t c = g_calls[k] - lc[k], r = g_restarts[k] - lr[k], s = g_steps[k] - ls[k], f = g_far[k] - lf[k],
                 q = g_fast[k] - lq[k];
        lc[k] += c;
        lr[k] += r;
        ls[k] += s;
        lf[k] += f;
        lq[k] += q;
        if (c)
            tlog("anim %s: %.0f calls/frame, %.1f%% restart, %.1f steps/call, %.1f%% over 16 steps",
                 k ? "quat" : "scalar", (double)c / frames, 100.0 * r / c, (double)s / c, 100.0 * f / c);
        if (q)
            tlog("anim %s: %.0f table lookups/frame", k ? "quat" : "scalar", (double)q / frames);
    }
    uint32_t b = g_bad - lb;
    lb += b;
    if (g_cfg.anim_table)
        tlog("anim tables: %u channels, %u KB%s", g_tables, g_table_bytes >> 10, b ? " - MISMATCH" : "");
}
