#include "turbo.h"
#include <stdio.h>
#define TEXT_LO   0x00401000u
#define TEXT_HI   0x00bd0000u
#define VA_RENDER 0x00449cf8u
enum { C_L1, C_L2, C_L3, C_L4, C_L5, C_L6, C_N, NCLASS };
#define B_RENDER (1u << 8)
#define B_FRAME  (1u << 9)
#define B_MAIN   (1u << 10)
#define B_OTHER  (1u << 11)
#define ALL_MAIN ((1u << NCLASS) - 1)
#define MAX_OTHER_REARMS 40
typedef struct {
    uint32_t va;
    uint16_t seen;
    uint8_t orig, armed, in_p, other_rearms, pad[2];
    uint32_t traps;
    uint32_t caller[NCLASS + 1];
} Fn;
static Fn *g_fn;
static int g_nfn, *g_p, g_np;
static volatile LONG g_lock;
static volatile int g_class = -1;
static volatile int g_sub = B_MAIN;
static int g_from, g_to, g_done;
static uint32_t(THISCALL *orig_render)(void *self, uint32_t arg);
static void lock(void)
{
    while (InterlockedExchange(&g_lock, 1))
        YieldProcessor();
}
static void unlock(void)
{
    InterlockedExchange(&g_lock, 0);
}
static int find(uint32_t va)
{
    int lo = 0, hi = g_nfn - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (g_fn[m].va == va)
            return m;
        if (g_fn[m].va < va)
            lo = m + 1;
        else
            hi = m - 1;
    }
    return -1;
}
static void set_armed(Fn *f, int on)
{
    if (f->armed == on)
        return;
    *(volatile uint8_t *)(uintptr_t)f->va = on ? 0xCC : f->orig;
    f->armed = (uint8_t)on;
}
static LONG CALLBACK cov_veh(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT)
        return EXCEPTION_CONTINUE_SEARCH;
    uint32_t a = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    if (a < TEXT_LO || a >= TEXT_HI)
        return EXCEPTION_CONTINUE_SEARCH;
    int i = find(a);
    if (i < 0 && (i = find(a - 1)) < 0)
        return EXCEPTION_CONTINUE_SEARCH;
    lock();
    Fn *f = &g_fn[i];
    set_armed(f, 0);
    int cls;
    unsigned bit;
    if (GetCurrentThreadId() == g_main_tid) {
        cls = g_class >= 0 ? g_class : C_N;
        bit = 1u << cls;
        if (cls == C_N)
            bit |= (unsigned)g_sub;
    } else {
        cls = NCLASS;
        bit = B_OTHER;
        f->other_rearms++;
    }
    if (!f->in_p) {
        f->in_p = 1;
        g_p[g_np++] = i;
    }
    f->seen |= (uint16_t)bit;
    f->traps++;
    if (!f->caller[cls])
        f->caller[cls] = *(uint32_t *)(uintptr_t)ep->ContextRecord->Esp;
    unlock();
    ep->ContextRecord->Eip = f->va;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void start(void)
{
    DWORD old;
    if (!VirtualProtect((void *)TEXT_LO, TEXT_HI - TEXT_LO, PAGE_EXECUTE_READWRITE, &old)) {
        tlog("coverage: .text not writable (%lu)", (unsigned long)GetLastError());
        g_done = 1;
        return;
    }
    int armed = 0;
    for (int i = 0; i < g_nfn; i++) {
        Fn *f = &g_fn[i];
        f->orig = *(uint8_t *)(uintptr_t)f->va;
        if (f->orig == 0xE9 || f->orig == 0xEB || f->orig == 0xCC)
            continue;
        set_armed(f, 1);
        armed++;
    }
    tlog("coverage: %d of %d function entries armed", armed, g_nfn);
}
static void stop(void)
{
    lock();
    for (int i = 0; i < g_nfn; i++)
        set_armed(&g_fn[i], 0);
    g_class = -1;
    g_done = 1;
    unlock();
    tlog("coverage: stopped");
}
void cov_logic(int phase, uint32_t frame)
{
    if (g_done || !g_fn)
        return;
    if (g_class < 0) {
        if (!phase || (int)frame < g_from)
            return;
        start();
        if (g_done)
            return;
    } else if (g_to && phase == 1 && (int)frame > g_to) {
        stop();
        return;
    }
    int cls = phase >= 1 && phase <= 6 ? phase - 1 : C_N;
    lock();
    g_class = cls;
    for (int k = 0; k < g_np;) {
        Fn *f = &g_fn[g_p[k]];
        if ((f->seen & ALL_MAIN) == ALL_MAIN) {
            set_armed(f, 0);
            f->in_p = 0;
            g_p[k] = g_p[--g_np];
            continue;
        }
        int want = !(f->seen & (1u << cls));
        if (!(f->seen & ALL_MAIN) && f->other_rearms > MAX_OTHER_REARMS)
            want = 0;
        set_armed(f, want);
        k++;
    }
    unlock();
}
void cov_frame(int inside)
{
    g_sub = inside ? B_FRAME : B_MAIN;
}
static uint32_t THISCALL hk_render(void *self, uint32_t arg)
{
    int prev = g_sub;
    g_sub = B_RENDER;
    uint32_t r = orig_render(self, arg);
    g_sub = prev;
    return r;
}
void cov_report(void)
{
    if (!g_fn || g_class < 0)
        return;
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, "turbo_cov.csv");
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    static char buf[64 * 1024];
    int len = snprintf(buf, sizeof buf, "entry,seen,traps,c1,c2,c3,c4,c5,c6,cn,cother\r\n");
    DWORD wr;
    for (int i = 0; i < g_nfn; i++) {
        Fn *f = &g_fn[i];
        if (!f->seen)
            continue;
        len += snprintf(buf + len, sizeof buf - len, "%08lx,%04x,%lu", (unsigned long)f->va, f->seen,
                        (unsigned long)f->traps);
        for (int c = 0; c <= NCLASS; c++)
            len += snprintf(buf + len, sizeof buf - len, ",%lx", (unsigned long)f->caller[c]);
        len += snprintf(buf + len, sizeof buf - len, "\r\n");
        if (len > (int)sizeof buf - 512) {
            WriteFile(h, buf, len, &wr, NULL);
            len = 0;
        }
    }
    WriteFile(h, buf, len, &wr, NULL);
    CloseHandle(h);
}
int coverage_install(int from, int to)
{
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, "turbo_funcs.bin");
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        tlog("coverage: %s missing", path);
        return 0;
    }
    DWORD n = 0, rd;
    ReadFile(h, &n, 4, &rd, NULL);
    uint32_t *va = n && n < 200000 ? (uint32_t *)VirtualAlloc(NULL, n * 4, MEM_COMMIT, PAGE_READWRITE) : NULL;
    if (!va || !ReadFile(h, va, n * 4, &rd, NULL) || rd != n * 4) {
        CloseHandle(h);
        return 0;
    }
    CloseHandle(h);
    g_fn = (Fn *)VirtualAlloc(NULL, n * sizeof(Fn), MEM_COMMIT, PAGE_READWRITE);
    g_p = (int *)VirtualAlloc(NULL, n * sizeof(int), MEM_COMMIT, PAGE_READWRITE);
    if (!g_fn || !g_p)
        return 0;
    for (DWORD i = 0; i < n; i++)
        if (va[i] >= TEXT_LO && va[i] < TEXT_HI && (!g_nfn || va[i] > g_fn[g_nfn - 1].va))
            g_fn[g_nfn++].va = va[i];
    VirtualFree(va, 0, MEM_RELEASE);
    g_from = from;
    g_to = to;
    if (!hook_create(VA_RENDER, (void *)hk_render, (void **)&orig_render))
        return 0;
    AddVectoredExceptionHandler(1, cov_veh);
    tlog("coverage: %d functions, from logic frame %d to %d", g_nfn, from, to);
    return 1;
}
