#include "turbo.h"
#include <emmintrin.h>

#define VA_SCENE_PASS 0x0046fe84u
#define VA_SINGLE     0x005a3f70u
#define VA_HTREE      0x00562440u
#define VA_ADVANCE    0x005a4a70u
#define VA_BLENDOBJ   0x005a3fe0u
#define VA_BLEND      0x00563e40u

#define HDR   0x34u
#define PIV   0x58u
#define OUT0  0x30u
#define OUTN  0x28u
#define MAXC  8192
#define HBITS 14
#define HN    (1 << HBITS)
#define SETN  16384
#define ARENA (24u << 20)

enum { Q = 0, RUN = 1, DONE = 2, FAIL = 3, TAKEN = 4 };

typedef struct {
    uint8_t *obj, *htree, *anim, *rec;
    volatile LONG state;
    uint32_t frame, n, rb, sb, mode, anim2, frame2, blend;
    uint8_t *h0, *h1, *p1, *r0, *r1, *s0;

    float root[12];
} Cand;

typedef void(THISCALL *Upd_t)(uint8_t *self, const float *root, uint8_t *anim, float frame);
typedef void(THISCALL *Bl_t)(uint8_t *self, const float *root, uint8_t *a1, float f1, uint8_t *a2, float f2, float bl);
typedef void(THISCALL *Pass_t)(uint8_t *scene, void *info);
static Upd_t o_single, o_htree;
static Bl_t o_blendobj, o_blend;
static Pass_t o_pass;

static Cand *g_c;
static volatile LONG g_nc, g_next, g_running;
static uint16_t g_oidx[HN];
static volatile LONGLONG g_hmap[HN];
#define MAIN 0xffffu
static uint8_t *g_arena;
static volatile LONG g_aused;
static int g_workers;
static volatile LONG g_gen, g_quit;
static HANDLE g_ev[8];
static uint16_t g_cw;
static uint32_t g_mx;
static LONG g_frame_done = -1;
static int g_window;
static uint8_t *g_cur;

static struct { uint8_t *p; LONG f, alive; } g_set[SETN];
static uint8_t *g_order[2][MAXC];
static uint32_t g_norder[2];

static uint32_t s_cand, s_commit, s_nocand, s_queued, s_failed, s_diff, s_bad, s_seen, s_undo, s_qpos[4];
static uint32_t s_back, s_lead;
static LONG g_last;
static volatile LONG s_wfail, s_why[8];
static uint64_t s_wait, s_tcommit, s_tgame, s_tout;
static uint32_t s_out;

static inline uint32_t hptr(const void *p)
{
    return (uint32_t)(((uintptr_t)p >> 3) * 2654435761u) >> (32 - HBITS);
}

static void set_add(uint8_t *p, LONG f)
{
    uint32_t i = hptr(p);
    for (int k = 0; k < 64; k++, i = (i + 1) & (SETN - 1)) {
        if (g_set[i].f != f) {
            g_set[i].p = p;
            g_set[i].f = f;
            g_set[i].alive = 0;
            if (g_norder[f & 1] < MAXC)
                g_order[f & 1][g_norder[f & 1]++] = p;
            return;
        }
        if (g_set[i].p == p)
            return;
    }
}

static int set_find(uint8_t *p, LONG f)
{
    uint32_t i = hptr(p);
    for (int k = 0; k < 64; k++, i = (i + 1) & (SETN - 1)) {
        if (g_set[i].f != f)
            return -1;
        if (g_set[i].p == p)
            return (int)i;
    }
    return -1;
}

static Cand *find_obj(uint8_t *obj)
{
    for (uint32_t i = hptr(obj);; i = (i + 1) & (HN - 1)) {
        uint16_t k = g_oidx[i];
        if (!k)
            return NULL;
        if (g_c[k - 1].obj == obj)
            return &g_c[k - 1];
    }
}

static uint32_t htree_claim(uint8_t *h, uint32_t k)
{
    LONGLONG want = (LONGLONG)(uintptr_t)h | (LONGLONG)k << 32;
    for (uint32_t i = hptr(h), n = 0; n < HN; i = (i + 1) & (HN - 1), n++) {
        LONGLONG cur = InterlockedCompareExchange64(&g_hmap[i], want, 0);
        if (!cur)
            return 0;
        if ((uint32_t)cur == (uint32_t)(uintptr_t)h)
            return (uint32_t)(cur >> 32);
    }
    return MAIN;
}

static int records_fit(uint8_t *anim, uint32_t cap)
{
    uint8_t *tab = *(uint8_t **)(anim + 0x58);
    int np = ((int(THISCALL *)(void *))(*(void ***)anim)[0x34 / 4])(anim) - 1;
    uint32_t size = 0;
    for (int p = 0; p < np; p++) {
        tab += 0x18;
        for (int k = 0; k < 5; k++) {
            uint8_t *ch = *(uint8_t **)(tab + k * 4);
            if (ch)
                size += ((uint32_t(THISCALL *)(void *))(*(void ***)ch)[2])(ch);
        }
    }
    return size <= cap;
}

static void stream_copy(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i = 0;
    for (; i + 16 <= n; i += 16)
        _mm_stream_si128((__m128i *)(dst + i), _mm_loadu_si128((const __m128i *)(src + i)));
    if (i < n)
        memcpy(dst + i, src + i, n - i);
    _mm_sfence();
}

static uint8_t *arena(uint32_t n)
{
    n = (n + 63) & ~63u;
    LONG at = InterlockedExchangeAdd(&g_aused, (LONG)n);
    return (uint32_t)at + n <= ARENA ? g_arena + at : NULL;
}

static int prepare(Cand *c, uint16_t k)
{
    uint8_t *o = c->obj;
    uint32_t mode = *(uint32_t *)(o + 0x100);
    if (mode != 2 && mode != 3)
        return InterlockedIncrement(&s_why[0]), 0;
    uint8_t *h = *(uint8_t **)(o + 0xf8), *anim = *(uint8_t **)(o + 0x104);
    if (!h || !anim || (mode == 3 && !*(void **)(o + 0x108)))
        return InterlockedIncrement(&s_why[1]), 0;
    if (!*(void **)(anim + 0x58) || ((int(THISCALL *)(void *))(*(void ***)anim)[0x54 / 4])(anim) != 1)
        return InterlockedIncrement(&s_why[3]), 0;
    if (*(uint8_t **)(h + 0x28) != anim && !records_fit(anim, *(uint32_t *)(h + 0x30)))
        return InterlockedIncrement(&s_why[2]), 0;
    int32_t n = *(int32_t *)(h + 0x10);
    uint8_t *piv = *(uint8_t **)(h + 0x14), *rec = *(uint8_t **)(h + 0x2c);
    uint32_t rb = *(uint32_t *)(h + 0x30);
    uint8_t *sp0 = *(uint8_t **)(h + 0x1c), *sp1 = *(uint8_t **)(h + 0x20);
    if (n < 1 || n > 512 || !piv || (rb && !rec) || rb > 32768 || sp1 < sp0 || (uint32_t)(sp1 - sp0) > 36 * 64)
        return InterlockedIncrement(&s_why[4]), 0;
    uint32_t sb = (uint32_t)(sp1 - sp0), pb = (uint32_t)n * PIV, pb64 = (pb + 63) & ~63u, rb64 = (rb + 63) & ~63u;
    uint32_t r1b = g_cfg.anim_threads == 2 ? rb64 : 0;
    uint8_t *m = arena(2 * 64 + pb64 + rb64 + r1b + sb);
    if (!m)
        return InterlockedIncrement(&s_why[5]), 0;
    if (htree_claim(h, k))
        return InterlockedIncrement(&s_why[6]), 0;

    c->mode = mode;
    if (mode == 2) {
        uint8_t scratch[0x120];
        memcpy(scratch + 0xf0, o + 0xf0, 0x30);
        if (*(int32_t *)(o + 0x110)) {
            ((void(THISCALL *)(void *))VA_ADVANCE)(scratch);
            ((void(THISCALL *)(void *))VA_ADVANCE)(scratch);
        }
        c->frame = *(uint32_t *)(scratch + 0x108);
    } else {
        c->frame = *(uint32_t *)(o + 0x10c);
        c->anim2 = *(uint32_t *)(o + 0x108);
        c->frame2 = *(uint32_t *)(o + 0x110);
        c->blend = *(uint32_t *)(o + 0x114);
    }
    uint8_t *h0 = m, *h1 = m + 64, *p1 = m + 128, *r0 = p1 + pb64, *r1 = r0 + rb64, *s0 = r1 + r1b;
    memcpy(h0, h, HDR);
    memcpy(h1, h, HDR);
    memcpy(p1, piv, pb);
    for (int32_t i = 0; i < n; i++) {
        uintptr_t *par = (uintptr_t *)(p1 + i * PIV + 0x10);
        if (!*par)
            continue;
        uintptr_t off = *par - (uintptr_t)piv;
        if (off >= pb || off % PIV)
            return InterlockedIncrement(&s_why[7]), 0;
        *par = (uintptr_t)p1 + off;
    }
    stream_copy(r0, rec, rb);
    memcpy(s0, sp0, sb);
    memcpy(c->root, o + 0x18, 48);
    *(uint8_t **)(h1 + 0x14) = p1;
    c->htree = h;
    c->anim = anim;
    c->rec = rec;
    c->n = (uint32_t)n;
    c->rb = rb;
    c->sb = sb;
    c->h0 = h0;
    c->h1 = h1;
    c->p1 = p1;
    c->r0 = r0;
    c->r1 = r1;
    c->s0 = s0;
    float fr, f2, bl;
    memcpy(&fr, &c->frame, 4);
    memcpy(&f2, &c->frame2, 4);
    memcpy(&bl, &c->blend, 4);
    if (mode == 2)
        o_htree(h1, c->root, anim, fr);
    else
        o_blend(h1, c->root, anim, fr, (uint8_t *)(uintptr_t)c->anim2, f2, bl);
    if (g_cfg.anim_threads == 2)
        memcpy(r1, rec, rb);
    return 2;
}

static DWORD WINAPI worker(void *arg)
{
    int me = (int)(uintptr_t)arg;
    LONG seen = 0;
    for (;;) {
        while (g_gen == seen && !g_quit)
            WaitForSingleObject(g_ev[me], 50);
        if (g_quit)
            return 0;
        seen = g_gen;
        uint16_t cw = g_cw;
        __asm__ volatile("fldcw %0" : : "m"(cw));
        _mm_setcsr(g_mx);
        for (;;) {
            InterlockedIncrement(&g_running);
            LONG i = InterlockedIncrement(&g_next) - 1;
            if (i >= g_nc) {
                InterlockedDecrement(&g_running);
                break;
            }
            Cand *c = &g_c[i];
            if (InterlockedCompareExchange(&c->state, RUN, Q) == Q) {
                int ok = prepare(c, (uint16_t)(i + 1));
                if (!ok)
                    InterlockedIncrement(&s_wfail);
                InterlockedExchange(&c->state, ok ? DONE : FAIL);
            }
            InterlockedDecrement(&g_running);
        }
    }
}

static void dispatch(uint8_t *scene)
{
    LONG f = g_zone_frames;
    g_nc = 0;
    g_next = 0;
    g_aused = 0;
    memset(g_oidx, 0, sizeof g_oidx);
    memset((void *)g_hmap, 0, sizeof g_hmap);

    uint8_t *head = scene + 0xf0;
    uint32_t walk = 0;
    for (uint8_t **node = *(uint8_t ***)(scene + 0xf4); (uint8_t *)node != head && walk < 65536;
         node = (uint8_t **)node[1], walk++) {
        int i = node[3] ? set_find(node[3] - 8, f - 1) : -1;
        if (i >= 0)
            g_set[i].alive = f;
    }
    uint32_t nc = 0, no = g_norder[(f - 1) & 1];
    uint8_t **ord = g_order[(f - 1) & 1];
    g_norder[f & 1] = 0;
    for (uint32_t j = 0; j < no && nc < MAXC; j++) {
        uint8_t *obj = ord[j];
        int si = set_find(obj, f - 1);
        if (si < 0 || g_set[si].alive != f)
            continue;
        Cand *c = &g_c[nc];
        c->obj = obj;
        c->htree = NULL;
        c->state = Q;
        uint32_t i = hptr(obj);
        while (g_oidx[i])
            i = (i + 1) & (HN - 1);
        g_oidx[i] = (uint16_t)(nc + 1);
        nc++;
    }
    s_cand += nc;
    if (!nc)
        return;
    __asm__ volatile("fnstcw %0" : "=m"(g_cw));
    g_mx = _mm_getcsr();
    g_last = 0;
    InterlockedExchange(&g_nc, (LONG)nc);
    InterlockedIncrement(&g_gen);
    for (int k = 0; k < g_workers; k++)
        SetEvent(g_ev[k]);
}

static inline void undo(Cand *c)
{
    memcpy(c->rec, c->r0, c->rb);
    s_undo++;
}

void animthread_frame_end(void)
{
    if (!g_window)
        return;
    g_window = 0;
    InterlockedExchange(&g_next, MAXC + 1);
    for (LONG i = 0; i < g_nc; i++)
        InterlockedCompareExchange(&g_c[i].state, TAKEN, Q);
    while (g_running)
        _mm_pause();
    for (LONG i = 0; i < g_nc; i++)
        if (g_c[i].state == DONE) {
            undo(&g_c[i]);
            g_c[i].state = TAKEN;
        }
    g_nc = 0;
}

static void THISCALL h_pass(uint8_t *scene, void *info)
{
    if (g_frame_done != g_zone_frames && g_cfg.anim_threads != 3 && GetCurrentThreadId() == g_main_tid) {
        g_frame_done = g_zone_frames;
        g_window = 1;
        dispatch(scene);
    }
    o_pass(scene, info);
}

static void THISCALL h_single(uint8_t *obj, const float *root, uint8_t *anim, float frame)
{
    if (!g_window || GetCurrentThreadId() != g_main_tid) {
        o_single(obj, root, anim, frame);
        return;
    }
    set_add(obj, g_zone_frames);
    uint8_t *prev = g_cur;
    g_cur = obj;
    o_single(obj, root, anim, frame);
    g_cur = prev;
}

static void THISCALL h_blendobj(uint8_t *obj, const float *root, uint8_t *a1, float f1, uint8_t *a2, float f2, float bl)
{
    if (!g_window || GetCurrentThreadId() != g_main_tid) {
        o_blendobj(obj, root, a1, f1, a2, f2, bl);
        return;
    }
    set_add(obj, g_zone_frames);
    uint8_t *prev = g_cur;
    g_cur = obj;
    o_blendobj(obj, root, a1, f1, a2, f2, bl);
    g_cur = prev;
}

static LONG take(Cand *c)
{
    LONG st = InterlockedCompareExchange(&c->state, TAKEN, Q);
    if (st == RUN) {
        uint64_t t = qpc();
        while ((st = c->state) == RUN)
            _mm_pause();
        s_wait += qpc() - t;
    }
    return st;
}

typedef struct {
    uint32_t mode;
    const float *root;
    uint8_t *a1, *a2;
    float f1, f2, bl;
} Args;

static void game_call(uint8_t *h, const Args *a)
{
    uint64_t t = qpc();
    if (a->mode == 2)
        o_htree(h, a->root, a->a1, a->f1);
    else
        o_blend(h, a->root, a->a1, a->f1, a->a2, a->f2, a->bl);
    s_tgame += qpc() - t;
}

static void verify(Cand *c, uint8_t *h, const Args *a)
{
    undo(c);
    game_call(h, a);
    uint8_t *piv = *(uint8_t **)(h + 0x14);
    int bad = *(uint32_t *)(h + 0x28) != *(uint32_t *)(c->h1 + 0x28) || memcmp(c->rec, c->r1, c->rb) != 0;
    for (uint32_t i = 0; i < c->n && !bad; i++)
        bad = memcmp(piv + i * PIV + OUT0, c->p1 + i * PIV + OUT0, OUTN) != 0;
    if (bad && s_bad++ < 10)
        tlog("anim threads: MISMATCH mode %lu obj %p htree %p anim %p frame %08lx pivots %lu records %lu",
             (unsigned long)a->mode, c->obj, h, a->a1, (unsigned long)c->frame, (unsigned long)c->n,
             (unsigned long)c->rb);
}

static int same_args(const Cand *c, const Args *a)
{
    if (c->mode != a->mode || c->anim != a->a1 || memcmp(&c->frame, &a->f1, 4) != 0)
        return 0;
    if (a->mode == 3 && (c->anim2 != (uint32_t)(uintptr_t)a->a2 || memcmp(&c->frame2, &a->f2, 4) != 0 ||
                         memcmp(&c->blend, &a->bl, 4) != 0))
        return 0;
    return 1;
}

static void htree_update(uint8_t *h, const Args *a)
{
    if (!g_window || GetCurrentThreadId() != g_main_tid) {
        uint64_t t = qpc();
        if (a->mode == 2)
            o_htree(h, a->root, a->a1, a->f1);
        else
            o_blend(h, a->root, a->a1, a->f1, a->a2, a->f2, a->bl);
        if (GetCurrentThreadId() == g_main_tid && g_phase != PH_FRAME) {
            s_out++;
            s_tout += qpc() - t;
        }
        return;
    }
    uint64_t t = qpc();
    s_seen++;
    Cand *c = g_cur ? find_obj(g_cur) : NULL;
    if (c) {
        LONG ci = (LONG)(c - g_c);
        s_back += ci < g_last;
        g_last = ci;
    }
    LONG st = c ? take(c) : TAKEN;
    if (st == Q)
        s_lead += (uint32_t)(g_next < g_nc ? g_next : g_nc) - (uint32_t)(c - g_c) + 100000u;
    if (st == DONE && c->htree == h) {
        c->state = TAKEN;
        if (!same_args(c, a) || memcmp(a->root, c->root, 48) != 0 || memcmp(h, c->h0, HDR) != 0 ||
            memcmp(*(uint8_t **)(h + 0x1c), c->s0, c->sb) != 0) {
            s_diff++;
            undo(c);
            s_tcommit += qpc() - t;
            game_call(h, a);
            return;
        }
        if (g_cfg.anim_threads == 2)
            verify(c, h, a);
        else {
            uint8_t *piv = *(uint8_t **)(h + 0x14), *p1 = c->p1;
            for (uint32_t i = 0; i < c->n; i++)
                memcpy(piv + i * PIV + OUT0, p1 + i * PIV + OUT0, OUTN);
            *(uint32_t *)(h + 0x28) = *(uint32_t *)(c->h1 + 0x28);
        }
        s_commit++;
        s_tcommit += qpc() - t;
        return;
    }

    s_queued += st == Q;
    if (st == Q)
        s_qpos[(uint32_t)(c - g_c) * 4 / (uint32_t)g_nc]++;
    s_failed += st == FAIL;
    s_nocand += !c;
    if (c && st == DONE)
        undo(c);
    if (c)
        c->state = TAKEN;
    uint32_t who = htree_claim(h, MAIN);
    if (who && who != MAIN) {
        Cand *e = &g_c[who - 1];
        if (e != c && take(e) == DONE)
            undo(e);
        e->state = TAKEN;
    }
    s_tcommit += qpc() - t;
    game_call(h, a);
}

static void THISCALL h_htree(uint8_t *h, const float *root, uint8_t *anim, float frame)
{
    Args a = {2, root, anim, NULL, frame, 0.0f, 0.0f};
    htree_update(h, &a);
}

static void THISCALL h_blend(uint8_t *h, const float *root, uint8_t *a1, float f1, uint8_t *a2, float f2, float bl)
{
    Args a = {3, root, a1, a2, f1, f2, bl};
    htree_update(h, &a);
}

int animthread_install(void)
{
    int cores = cpu_cores();
    g_workers = cores - 2 < 4 ? cores - 2 : 4;
    if (g_cfg.anim_workers > 0 && g_cfg.anim_workers < g_workers)
        g_workers = g_cfg.anim_workers;
    if (g_workers < 1) {
        tlog("anim threads: %d CPU cores - off", cores);
        return 0;
    }
    static const uint8_t ht[] = {0x83, 0xec, 0x58, 0x53, 0x8b, 0x5c, 0x24, 0x64};
    static const uint8_t sg[] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x10, 0x85, 0xff, 0x8b, 0xf1};
    static const uint8_t ad[] = {0x56, 0x8b, 0xf1, 0x83, 0xbe, 0x00, 0x01, 0x00, 0x00, 0x02};
    static const uint8_t ps[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x0c};
    static const uint8_t bo[] = {0x56, 0x8b, 0xf1, 0x8b, 0x8e, 0xf8, 0x00, 0x00, 0x00};
    static const uint8_t bh[] = {0x81, 0xec, 0xa0, 0x00, 0x00, 0x00, 0x53, 0x55, 0x8b, 0xac, 0x24, 0xb0};
    if (memcmp((const void *)VA_HTREE, ht, sizeof ht) != 0 || memcmp((const void *)VA_SINGLE, sg, sizeof sg) != 0 ||
        memcmp((const void *)VA_ADVANCE, ad, sizeof ad) != 0 || memcmp((const void *)VA_SCENE_PASS, ps, sizeof ps) ||
        memcmp((const void *)VA_BLENDOBJ, bo, sizeof bo) != 0 || memcmp((const void *)VA_BLEND, bh, sizeof bh) != 0) {
        tlog("anim threads: unexpected code - off");
        return 0;
    }
    g_c = (Cand *)VirtualAlloc(NULL, sizeof(Cand) * MAXC, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_arena = (uint8_t *)VirtualAlloc(NULL, ARENA, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_c || !g_arena)
        return 0;
    for (int k = 0; k < g_workers; k++) {
        g_ev[k] = CreateEventA(NULL, FALSE, FALSE, NULL);
        HANDLE t = CreateThread(NULL, 256 << 10, worker, (void *)(uintptr_t)k, 0, NULL);
        if (!t)
            return 0;
        CloseHandle(t);
    }
    if (!hook_create(VA_SCENE_PASS, (void *)h_pass, (void **)&o_pass) ||
        !hook_create(VA_SINGLE, (void *)h_single, (void **)&o_single) ||
        !hook_create(VA_HTREE, (void *)h_htree, (void **)&o_htree) ||
        !hook_create(VA_BLENDOBJ, (void *)h_blendobj, (void **)&o_blendobj) ||
        !hook_create(VA_BLEND, (void *)h_blend, (void **)&o_blend))
        return 0;
    tlog("anim threads: %d workers%s", g_workers, g_cfg.anim_threads == 2 ? " (verify)" : "");
    return 1;
}

void animthread_report(int frames)
{
    static uint32_t l[9];
    static LONG lw;
    static uint64_t lt[3];
    uint32_t v[9] = {s_cand, s_commit, s_nocand, s_queued, s_failed, s_diff, s_seen, s_bad, s_undo};
    uint32_t d[9];
    for (int k = 0; k < 9; k++) {
        d[k] = v[k] - l[k];
        l[k] = v[k];
    }
    LONG wf = s_wfail - lw;
    lw = s_wfail;
    static LONG lwhy[8];
    LONG why[8];
    for (int k = 0; k < 8; k++) {
        why[k] = s_why[k] - lwhy[k];
        lwhy[k] = s_why[k];
    }
    uint64_t tv[4] = {s_wait, s_tcommit, s_tgame, s_tout};
    double td[4];
    static uint64_t lt3;
    static uint32_t lo;
    uint32_t dout = s_out - lo;
    lo = s_out;
    td[3] = (double)(s_tout - lt3) * g_qpc_ms / (frames > 0 ? frames : 1);
    lt3 = s_tout;
    for (int k = 0; k < 3; k++) {
        td[k] = (double)(tv[k] - lt[k]) * g_qpc_ms / (frames > 0 ? frames : 1);
        lt[k] = tv[k];
    }
    if (frames <= 0 || !(d[0] | d[6] | dout))
        return;
    static uint32_t lq[4], lb2, ll2;
    uint32_t q[4];
    for (int k = 0; k < 4; k++) {
        q[k] = s_qpos[k] - lq[k];
        lq[k] = s_qpos[k];
    }
    tlog("anim threads: per frame %.0f queued, %.0f HTree updates: %.0f taken, %.0f not queued, %.0f not started, %.0f "
         "skipped by workers (%ld: %ld %ld %ld %ld %ld %ld %ld %ld), %.0f inputs changed, %.0f undone; wait %.3f ms, "
         "ours %.3f ms, game's %.3f ms; not started by quarter %lu %lu %lu %lu, back %lu, lead %ld; outside the render "
         "%.0f updates %.3f ms%s",
         (double)d[0] / frames, (double)d[6] / frames, (double)d[1] / frames, (double)d[2] / frames,
         (double)d[3] / frames, (double)d[4] / frames, wf, why[0], why[1], why[2], why[3], why[4], why[5], why[6],
         why[7], (double)d[5] / frames, (double)d[8] / frames, td[0], td[1], td[2], (unsigned long)q[0],
         (unsigned long)q[1], (unsigned long)q[2], (unsigned long)q[3], (unsigned long)(s_back - lb2),
         d[3] ? (long)((s_lead - ll2) / d[3]) - 100000 : 0L, (double)dout / frames, td[3],
         g_cfg.anim_threads == 2 ? (s_bad ? " - verify: MISMATCH" : " - verify: 0 mismatches") : "");
    lb2 = s_back;
    ll2 = s_lead;
}
