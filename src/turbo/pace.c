#include "turbo.h"
#include <string.h>
#define VA_LIM_FTOL  0x0063a1adu
#define VA_FTOL      0x00a3cfa4u
#define VA_LIM_TGT   0x0063a1e3u
#define VA_TGT_SLOT  0x00bd0920u
#define VA_LIM_PREV  0x00de4318u
static uint64_t g_iter_t;
static double g_pre = -1;
static int g_ran2, g_prev_ran2;
static double g_ema[2] = {1.5, 1.5};
static int g_credit;
static volatile LONG g_n_short, g_n_long, g_ms_short, g_ms_long, g_ms_slept;
void pace_iter(void)
{
    g_iter_t = qpc();
    g_pre = -1;
    g_prev_ran2 = g_ran2;
    g_ran2 = 0;
}

void pace_draw(void)
{
    if (g_pre < 0 && g_iter_t)
        g_pre = (double)(qpc() - g_iter_t) * g_qpc_ms;
}
void pace_phase(int phase)
{
    if (phase == 2)
        g_ran2 = 1;
}
int __cdecl pace_limit(int limit)
{
    if (g_cfg.fps)
        return fps_limit(limit);
    if (g_pre < 0 || limit <= 8) {
        g_credit = 0;
        return limit;
    }
    int now_kind = g_prev_ran2, next_kind = g_ran2;
    g_ema[now_kind] = 0.9 * g_ema[now_kind] + 0.1 * g_pre;
    double adj = g_pre - g_ema[next_kind];
    if (adj <= -0.5) {
        int a = (int)(-adj + 0.5);
        if (a > 4)
            a = 4;
        int room = limit - (int)(timeGetTime() - *(volatile DWORD *)VA_LIM_PREV);
        g_credit = room <= 0 ? 0 : room < a ? room : a;
        if (g_credit) {
            g_n_short++;
            g_ms_short += g_credit;
        }
        return limit - a;
    }
    int a = adj >= 0.5 ? (int)(adj + 0.5) : 0;
    if (a > g_credit)
        a = g_credit;
    g_credit = 0;
    if (a) {
        g_n_long++;
        g_ms_long += a;
    }
    return limit + a;
}
DWORD __cdecl pace_wait(DWORD limit)
{
    DWORD now = timeGetTime();
    int left = (int)limit - (int)(now - *(volatile DWORD *)VA_LIM_PREV);
    if (left > 2) {
        Sleep((DWORD)(left - 2));
        g_ms_slept += left - 2;
        now = timeGetTime();
    }
    return now;
}
__asm__(".intel_syntax noprefix\n"
        ".globl _pace_ftol\n"
        "_pace_ftol:\n"
        "  mov eax, 0xa3cfa4\n"
        "  call eax\n"
        "  push eax\n"
        "  call _pace_limit\n"
        "  add esp, 4\n"
        "  ret\n"
        ".globl _pace_tgt\n"
        "_pace_tgt:\n"
        "  push esi\n"
        "  call _pace_wait\n"
        "  add esp, 4\n"
        "  ret\n"
        ".att_syntax\n");
void pace_ftol(void);
void pace_tgt(void);
static int patch_call(uintptr_t va, const uint8_t *expect, int n, void *to)
{
    uint8_t *p = (uint8_t *)va, repl[6] = {0xe8, 0, 0, 0, 0, 0x90};
    if (memcmp(p, expect, n) != 0)
        return 0;
    int32_t rel = (int32_t)((uintptr_t)to - (va + 5));
    memcpy(repl + 1, &rel, 4);
    DWORD old;
    if (!VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    memcpy(p, repl, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return 1;
}
int pace_install(void)
{
    static const uint8_t ftol_call[5] = {0xe8, 0xf2, 0x2d, 0x40, 0x00};
    static const uint8_t tgt_call[6] = {0xff, 0x15, 0x20, 0x09, 0xbd, 0x00};
    if (*(void **)VA_TGT_SLOT != (void *)GetProcAddress(GetModuleHandleA("winmm.dll"), "timeGetTime") ||
        memcmp((void *)VA_LIM_FTOL, ftol_call, 5) || memcmp((void *)VA_LIM_TGT, tgt_call, 6)) {
        tlog("limiter pace: unexpected code - off");
        return 0;
    }
    timeBeginPeriod(1);
    if (!patch_call(VA_LIM_FTOL, ftol_call, 5, (void *)pace_ftol) || !patch_call(VA_LIM_TGT, tgt_call, 6, (void *)pace_tgt)) {
        tlog("limiter pace: patch failed - off");
        return 0;
    }
    tlog(g_cfg.fps ? "limiter pace: the wait sleeps (frame length by Fps)"
                   : "limiter pace: frame starts evened out, the wait sleeps");
    return 1;
}
void pace_report(int frames)
{
    LONG ns = InterlockedExchange(&g_n_short, 0), nl = InterlockedExchange(&g_n_long, 0);
    LONG ms = InterlockedExchange(&g_ms_short, 0), ml = InterlockedExchange(&g_ms_long, 0);
    LONG sl = InterlockedExchange(&g_ms_slept, 0);
    tlog("limiter pace: %ld shortened (%ld ms), %ld lengthened (%ld ms), slept %.2f ms/frame | pre-draw %.2f / after "
         "1+2 %.2f ms", ns, ms, nl, ml, frames ? (double)sl / frames : 0.0, g_ema[0], g_ema[1]);
}
