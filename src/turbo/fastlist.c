#include "turbo.h"
#define VA_ADD    0x0057430du
#define VA_RESIZE 0x005742eau
typedef struct {
    uint8_t *begin, *end, *cap;
} Vec;
static void(THISCALL *orig_add)(uint8_t *self, uint8_t *m, uint8_t ***passes);
#define GAME_RESIZE ((void(THISCALL *)(Vec *, uint32_t))VA_RESIZE)
static long g_fl_calls, g_fl_grow, g_fl_bad;
static inline void ref_release(uint8_t *o)
{
    if (--*(int32_t *)(o + 4) == 0)
        ((void(THISCALL *)(void *))(*(void ***)o)[0])(o);
}

static inline void ref_assign(uint8_t **dst, uint8_t *const *src)
{
    if (dst == src)
        return;
    uint8_t *p = *src;
    if (p)
        ++*(int32_t *)(p + 4);
    uint8_t *old = *dst;
    if (old)
        ref_release(old);
    *dst = *src;
}
static inline Vec *pick(uint8_t *self, uint8_t *m)
{
    uint8_t *mat = *(uint8_t **)(m + 0xc4);
    if (!(mat[0x19] & 4))
        return (Vec *)self;
    return **(uint8_t **)(mat + 0xbc) ? (Vec *)(self + 0xc) : (Vec *)(self + 0x18);
}
static void THISCALL fl_add(uint8_t *self, uint8_t *m, uint8_t ***pv)
{
    g_fl_calls++;
    if ((uint32_t)((pv[1] - pv[0])) <= 6) {
        Vec *v = pick(self, m);
        if (v->end != v->cap) {
            memset(v->end, 0, 32);
            v->end += 32;
        } else {
            g_fl_grow++;
            GAME_RESIZE(v, (uint32_t)((v->end - v->begin) >> 5) + 1);
        }
        uint8_t **e = (uint8_t **)(v->end - 32);
        ref_assign(e, &m);
        ((uint32_t *)e)[1] = (uint32_t)(pv[1] - pv[0]);
        for (uint32_t i = 0; i < (uint32_t)(pv[1] - pv[0]); i++)
            ref_assign(e + 2 + i, pv[0] + i);
        ref_release(m);
        return;
    }
    if (m)
        ref_release(m);
}
static void THISCALL fl_add_verify(uint8_t *self, uint8_t *m, uint8_t ***pv)
{
    g_fl_calls++;
    uint32_t n = (uint32_t)(pv[1] - pv[0]);
    if (n > 6) {
        orig_add(self, m, pv);
        return;
    }
    Vec *v = pick(self, m);
    uint32_t size0 = (uint32_t)(v->end - v->begin);
    if (v->end == v->cap)
        g_fl_grow++;
    uint8_t *want[8] = {m, (uint8_t *)(uintptr_t)n, 0, 0, 0, 0, 0, 0}, *p[6];
    int32_t r_m = *(int32_t *)(m + 4), r_p[6];
    for (uint32_t i = 0; i < n; i++) {
        want[2 + i] = p[i] = pv[0][i];
        r_p[i] = p[i] ? *(int32_t *)(p[i] + 4) : 0;
    }
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t j = 0; j < n; j++)
            r_p[i] += p[j] == p[i];
    orig_add(self, m, pv);
    int bad = (uint32_t)(v->end - v->begin) != size0 + 32 || memcmp(v->end - 32, want, 32) != 0 ||
              *(int32_t *)(m + 4) != r_m;
    for (uint32_t i = 0; i < n; i++)
        if (p[i] && *(int32_t *)(p[i] + 4) != r_p[i])
            bad = 1;
    if (bad && g_fl_bad++ < 10)
        tlog("fast list: MISMATCH list %p size %lu -> %lu, mesh %p ref %ld -> %ld, %lu passes", v,
             (unsigned long)size0 / 32, (unsigned long)(v->end - v->begin) / 32, m, (long)r_m, (long)*(int32_t *)(m + 4),
             (unsigned long)n);
}
int fastlist_install(int mode)
{
    static const uint8_t head[] = {0xb8, 0xeb, 0xbf, 0xb7, 0x00, 0xe8, 0xd9, 0x8b, 0x4c, 0x00, 0x53, 0x56, 0x57, 0x8b,
                                   0xf9, 0x8b, 0x75, 0x0c, 0x8b, 0x46, 0x04, 0x2b, 0x06};
    static const uint8_t tail[] = {0x8d, 0x45, 0x08, 0x83, 0xc7, 0xe0, 0x50, 0x8b, 0xcf, 0xe8, 0x02, 0xc9, 0xf6, 0xff};
    static const uint8_t asg[] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c, 0x8b, 0xf1, 0x3b, 0xf7, 0x74, 0x1c, 0x8b, 0x07,
                                  0x85, 0xc0, 0x74, 0x03, 0xff, 0x40, 0x04, 0x8b, 0x0e, 0x85, 0xc9, 0x74, 0x09, 0xff,
                                  0x49, 0x04, 0x75, 0x04, 0x8b, 0x01, 0xff, 0x10, 0x8b, 0x07, 0x89, 0x06};
    if (memcmp((const void *)VA_ADD, head, sizeof head) != 0 || memcmp((const void *)0x005743a0u, tail, sizeof tail) ||
        memcmp((const void *)0x004e0cb0u, asg, sizeof asg) != 0 || *(const uint8_t *)VA_RESIZE != 0x55) {
        tlog("fast list: unexpected code - off");
        return 0;
    }
    return hook_create(VA_ADD, (void *)(mode == 2 ? fl_add_verify : fl_add), (void **)&orig_add);
}
void fastlist_report(void)
{
    tlog("fast list: %ld adds, %ld through the game's resize (total)%s", g_fl_calls, g_fl_grow,
         g_cfg.fast_list == 2 ? (g_fl_bad ? " - verify: MISMATCH" : " - verify: 0 mismatches") : "");
}
