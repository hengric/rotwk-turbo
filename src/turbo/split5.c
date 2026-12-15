#include "turbo.h"
#define VA_END5        0x0062e9b2u
#define VA_BLOCK5      0x0062eb63u
#define VA_AFTER5      0x0062ec10u
#define VA_NOT5        0x0062eb74u
#define VA_THE_LOGIC   0x00de412cu
#define VA_ANY_DIS     0x009325b4u
#define VA_INTERSECT   0x006252e4u
#define VA_PUSH_DEAD   0x0090be00u
#define VA_SET_FPMODE  0x00440809u
#define VA_DEPTH_INC   0x00401158u
#define VA_629DA6      0x00629da6u
#define VA_62A2C9      0x0062a2c9u
#define VA_80F4D3      0x0080f4d3u
#define SLEEP_FOREVER  0x3fffffffu
typedef struct { uint8_t **begin, **end, **cap; } Vec;
typedef void(THISCALL *Void_t)(void *);
typedef uint8_t(THISCALL *Bool_t)(void *);
typedef void *(THISCALL *Ptr1_t)(void *, void *);
typedef uint8_t(THISCALL *Bool1_t)(void *, void *);
typedef int(THISCALL *Int_t)(void *);
static volatile int g_pending;
static uint8_t *g_gl;
static uint32_t g_index, g_frame;
static double g_budget_ms = 12.0, g_tail_ms = 4.0;
static double g_tick_ms[4] = {-1, -1, -1, -1};
static uint64_t g_call_t0;
static unsigned long g_splits, g_whole;
static uint32_t logic_frame(void)
{
    return *(uint32_t *)(*(uint8_t **)VA_THE_LOGIC + 0x40);
}

static Vec *list(uint8_t *gl, int k)
{
    return (Vec *)(gl + 0xc8 + k * 0xc);
}
static void update_module(uint8_t *gl, uint8_t *m)
{
    if (!m || *(uint32_t *)(m + 0x14) > logic_frame())
        return;
    uint8_t *obj = *(uint8_t **)(m + 8);
    void *iface = m + 0x10;
    uint32_t sleep = 1;
    void *dis = obj + 0x1c8;
    int run = 1;
    if (((Bool_t)VA_ANY_DIS)(dis)) {
        uint8_t tmp[32];
        void *which = ((Ptr1_t)(*(void ***)iface)[1])(iface, tmp);
        run = ((Bool1_t)VA_INTERSECT)(which, dis) != 0;
    }
    if (run) {
        *(uint8_t **)(gl + 0x104) = m;
        if (obj[0x94] & 1)
            sleep = SLEEP_FOREVER;
        else {
            int s = ((Int_t)(*(void ***)iface)[0])(iface);
            sleep = s < 1 ? 1 : (uint32_t)s;
        }
        *(uint8_t **)(gl + 0x104) = NULL;
    }
    uint32_t next = logic_frame() + sleep;
    *(uint32_t *)(m + 0x14) = next > SLEEP_FOREVER ? SLEEP_FOREVER : next;
}
static void remove_sleepers(uint8_t *gl, int k)
{
    Vec *v = list(gl, k);
    uint32_t n = (uint32_t)(v->end - v->begin);
    while (n) {
        n--;
        uint8_t *m = v->begin[n];
        if (!m || *(uint32_t *)(m + 0x14) < SLEEP_FOREVER)
            continue;
        if (n < (uint32_t)(v->end - v->begin) - 1) {
            uint8_t *last = v->end[-1];
            v->begin[n] = last;
            *(int *)(last + 0x1c) = k;
            *(uint32_t *)(last + 0x18) = n;
        }
        v->end--;
        Vec *dead = (Vec *)(gl + 0xf8);
        *(int *)(m + 0x1c) = -1;
        *(uint32_t *)(m + 0x18) = (uint32_t)(dead->end - dead->begin);
        uint8_t *local = m;
        ((Ptr1_t)VA_PUSH_DEAD)(dead, &local);
    }
}
static void call_slot10(uint32_t global)
{
    void *o = *(void **)global;
    ((Void_t)(*(void ***)o)[10])(o);
}
static void tail(uint8_t *gl)
{
    call_slot10(0x00de4b40);
    ((Void_t)VA_629DA6)(gl);
    call_slot10(0x00de4358);
    call_slot10(0x00de435c);
    call_slot10(0x00de8200);
    call_slot10(0x00de3be8);
    ((Void_t)VA_62A2C9)(gl);
    call_slot10(0x00de4a1c);
    call_slot10(0x00de369c);
    call_slot10(0x00de89ac);
    call_slot10(0x00de8ac0);
    ((Void_t)VA_80F4D3)(gl + 0x184);
    call_slot10(0x00de4938);
    call_slot10(0x00de7924);
    call_slot10(0x00de8304);
}
static int run_list2(uint8_t *gl, uint64_t limit)
{
    Vec *v = list(gl, 2);
    while (g_index < (uint32_t)(v->end - v->begin)) {
        update_module(gl, v->begin[g_index++]);
        if (limit && qpc() >= limit && g_index < (uint32_t)(v->end - v->begin))
            return 0;
    }
    remove_sleepers(gl, 2);
    return 1;
}

static void run_tail(uint8_t *gl)
{
    uint64_t a = qpc();
    tail(gl);
    g_tail_ms = 0.8 * g_tail_ms + 0.2 * (double)(qpc() - a) * g_qpc_ms;
}
void __cdecl split5_phase5(uint8_t *gl)
{
    if (g_pending) {
        tlog("split5: phase 5 with a pending split (frame %lu)", (unsigned long)logic_frame());
        if (g_pending == 1)
            run_list2(g_gl, 0);
        run_tail(g_gl);
        g_pending = 0;
    }
    Vec *v = list(gl, 1);
    for (uint32_t i = 0; i < (uint32_t)(v->end - v->begin); i++)
        update_module(gl, v->begin[i]);
    remove_sleepers(gl, 1);
    g_index = 0;
    uint64_t limit = g_call_t0 + (uint64_t)(g_budget_ms / g_qpc_ms);
    if (!run_list2(gl, limit))
        g_pending = 1;
    else {
        uint64_t now = qpc();
        if (now < limit && (double)(limit - now) * g_qpc_ms >= 1.25 * g_tail_ms) {
            run_tail(gl);
            g_whole++;
            return;
        }
        g_pending = 2;
    }
    g_gl = gl;
    g_frame = logic_frame();
    g_splits++;
}
__asm__(".intel_syntax noprefix\n"
        ".globl _split5_stub\n"
        "_split5_stub:\n"
        "  cmp dword ptr [ebp+8], 5\n"
        "  jne 1f\n"
        "  push esi\n"
        "  call _split5_phase5\n"
        "  add esp, 4\n"
        "  push 0x62ec10\n"
        "  ret\n"
        "1:\n"
        "  push 0x62eb74\n"
        "  ret\n"
        ".att_syntax\n");
void split5_stub(void);
int split5_resume(void *self, double *ms)
{
    int was = g_pending;
    if (!was)
        return 0;
    g_pending = 0;
    uint8_t *gl = g_gl;
    if (gl != (uint8_t *)self || logic_frame() != g_frame) {
        tlog("split5: pending rest of phase 5 dropped (new game?)");
        return 0;
    }
    uint64_t a = qpc();
    ((void (*)(void))VA_SET_FPMODE)();
    uint8_t *the = *(uint8_t **)VA_THE_LOGIC;
    if (the)
        ((Void_t)VA_DEPTH_INC)(the);
    uint8_t latch = gl[0x70];
    gl[0x70] = 1;
    if (was == 1)
        run_list2(gl, 0);
    run_tail(gl);
    gl[0x70] = latch;
    the = *(uint8_t **)VA_THE_LOGIC;
    if (the)
        (*(int *)(the + 0x1b4))--;
    *ms = (double)(qpc() - a) * g_qpc_ms;
    return 1;
}
void split5_begin(int phase)
{
    g_call_t0 = qpc();
    if (phase != 5)
        return;
    double *t = g_tick_ms;
    g_budget_ms = t[0] >= 0 && t[1] >= 0 && t[2] >= 0 ? (t[0] + t[1] + t[2]) / 3 : 12.0;
    if (g_budget_ms < 4)
        g_budget_ms = 4;
    if (g_budget_ms > 30)
        g_budget_ms = 30;
}

void split5_account(int phase, double ms)
{
    if (phase == 1) {
        g_tick_ms[0] = ms;
        g_tick_ms[1] = g_tick_ms[2] = -1;
    } else if (phase == 2 && g_tick_ms[0] >= 0)
        g_tick_ms[0] += ms;
    else if (phase == 3 || phase == 4)
        g_tick_ms[phase - 2] = ms;
}
void split5_stats(void)
{
    tlog("split5: %lu ticks split, %lu whole, budget %.1f ms, tail %.1f ms", g_splits, g_whole, g_budget_ms,
         g_tail_ms);
}
int split5_install(void)
{
    uint8_t *e = (uint8_t *)VA_END5, *b = (uint8_t *)VA_BLOCK5;
    static const uint8_t want_e[3] = {0x89, 0x4d, 0xe0}, want_b[6] = {0x83, 0x7d, 0x08, 0x05, 0x75, 0x0b};
    for (int i = 0; i < 3; i++)
        if (e[i] != want_e[i])
            return 0;
    for (int i = 0; i < 6; i++)
        if (b[i] != want_b[i])
            return 0;
    DWORD old;
    if (!VirtualProtect(e, 0x200, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    e[1] = 0x7d;
    b[0] = 0xe9;
    *(int32_t *)(b + 1) = (int32_t)((uintptr_t)split5_stub - (uintptr_t)(b + 5));
    b[5] = 0x90;
    VirtualProtect(e, 0x200, old, &old);
    FlushInstructionCache(GetCurrentProcess(), e, 0x200);
    tlog("split5: phase 5 spread over two frames");
    return 1;
}
