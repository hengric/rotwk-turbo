#include "turbo.h"
#define VA_LIMITER_CALL 0x0044b9c6u
#define VA_LIMITER_LAST 0x00dc7700u
#define LIMITER_MS      29
static int patch(uintptr_t va, const uint8_t *expect, const uint8_t *repl, size_t n, const char *what)
{
    uint8_t *p = (uint8_t *)va;
    if (memcmp(p, expect, n) != 0) {
        tlog("fix %s: unexpected code at %08lx - not applied", what, (unsigned long)va);
        return 0;
    }
    DWORD old;
    VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(p, repl, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return 1;
}
static void fix_lod_test(void)
{
    static const struct {
        uintptr_t va;
        uint8_t from[6], to[6];
    } sites[] = {
        {0x00acac87u, {0x81, 0xc3, 0x64, 0x9f, 0x00, 0x00}, {0xbb, 0x64, 0x9f, 0x00, 0x00, 0x90}},
        {0x00acba57u, {0x81, 0xc7, 0x64, 0x9f, 0x00, 0x00}, {0xbf, 0x64, 0x9f, 0x00, 0x00, 0x90}},
        {0x00acc988u, {0x81, 0xc3, 0x64, 0x9f, 0x00, 0x00}, {0xbb, 0x64, 0x9f, 0x00, 0x00, 0x90}},
        {0x00acca3au, {0x81, 0xc3, 0x64, 0x9f, 0x00, 0x00}, {0xbb, 0x64, 0x9f, 0x00, 0x00, 0x90}},
    };
    int ok = 0;
    for (unsigned i = 0; i < sizeof sites / sizeof *sites; i++)
        ok += patch(sites[i].va, sites[i].from, sites[i].to, 6, "lod test");
    tlog("fix lod test: %d/4 loops patched", ok);
}
static DWORD WINAPI limiter_time(void)
{
    static int period;
    if (!period) {
        period = 1;
        timeBeginPeriod(1);
    }
    DWORD now = timeGetTime();
    int left = LIMITER_MS - (int)(now - *(volatile DWORD *)VA_LIMITER_LAST);
    if (left > 1) {
        Sleep((DWORD)left - 1);
        now = timeGetTime();
    }
    return now;
}
static void fix_limiter(void)
{
    uint8_t call[6] = {0xe8, 0, 0, 0, 0, 0x90};
    static const uint8_t orig[6] = {0xff, 0x15, 0x20, 0x09, 0xbd, 0x00};
    int32_t rel = (int32_t)((uintptr_t)limiter_time - (VA_LIMITER_CALL + 5));
    memcpy(call + 1, &rel, 4);
    if (*(void **)0x00bd0920u != (void *)GetProcAddress(GetModuleHandleA("winmm.dll"), "timeGetTime")) {
        tlog("fix limiter: 0xbd0920 is not timeGetTime - not applied");
        return;
    }
    if (patch(VA_LIMITER_CALL, orig, call, 6, "limiter"))
        tlog("fix limiter: sleeping frame limiter (%d ms)", LIMITER_MS);
}
void fixes_install(void)
{
    if (g_cfg.fix_lod_test)
        fix_lod_test();
    if (g_cfg.smooth_limiter)
        fix_limiter();
}
#define VA_B2D_ADD   0x0051b720u
#define VA_B2D_FLUSH 0x005199e0u
#define B2D_MAX      0xffffu
static void *(THISCALL *orig_b2d_add)(uint8_t *self, uint32_t nv, uint32_t ni, void **pidx, uint32_t *pbase);
static uint32_t g_b2d_maxv, g_b2d_maxi, g_b2d_over, g_b2d_early, g_b2d_early_total;
static void *THISCALL b2d_add(uint8_t *self, uint32_t nv, uint32_t ni, void **pidx, uint32_t *pbase)
{
    uint32_t v = *(uint32_t *)(self + 0x1c), i = *(uint32_t *)(self + 0x2c);
    if (g_cfg.fix_batch_limit && v && nv < 0x80000000u && ni < 0x80000000u &&
        (v + nv > B2D_MAX || i + ni > B2D_MAX)) {
        if (!g_b2d_early_total && !g_b2d_early)
            tlog("fix batch limit: 2D batch at %lu vertices, %lu indices - drawn before %lu more (first time)",
                 (unsigned long)v, (unsigned long)i, (unsigned long)ni);
        g_b2d_early++;
        ((void(THISCALL *)(uint8_t *))VA_B2D_FLUSH)(self);
    }
    void *r = orig_b2d_add(self, nv, ni, pidx, pbase);
    v = *(uint32_t *)(self + 0x1c);
    i = *(uint32_t *)(self + 0x2c);
    if (v > g_b2d_maxv)
        g_b2d_maxv = v;
    if (i > g_b2d_maxi)
        g_b2d_maxi = i;
    if ((v > B2D_MAX && v - nv <= B2D_MAX) || (i > B2D_MAX && i - ni <= B2D_MAX)) {
        if (g_b2d_over++ < 4)
            tlog("2d batch: %lu vertices, %lu indices in one batch - its draw locks %lu vertices, %lu indices "
                 "(16 bits) and copies them all: the engine writes past its buffer locks", (unsigned long)v,
                 (unsigned long)i, (unsigned long)(v & 0xffff), (unsigned long)(i & 0xffff));
    }
    return r;
}

int batchfix_install(void)
{
    static const uint8_t add[] = {0x6a, 0xff, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x54, 0x24, 0x14, 0x68, 0x08,
                                  0x8f, 0xb7, 0x00, 0x50, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x81, 0xec, 0x80,
                                  0x00, 0x00, 0x00, 0x53};
    static const uint8_t flush[] = {0x6a, 0xff, 0x68, 0xb6, 0x90, 0xb7, 0x00, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x50,
                                    0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x81, 0xec, 0xec, 0x00, 0x00, 0x00, 0x55,
                                    0x57, 0x8b, 0xf9, 0x8b};
    static const uint8_t ib_count[] = {0x66, 0x8b, 0x4c, 0x24, 0x0c, 0x66, 0x89, 0x4e, 0x04};
    static const uint8_t vb_count[] = {0x66, 0x8b, 0x44, 0x24, 0x10, 0x89, 0x4e, 0x04};
    if (memcmp((const void *)VA_B2D_ADD, add, sizeof add) != 0 ||
        memcmp((const void *)VA_B2D_FLUSH, flush, sizeof flush) != 0 ||
        memcmp((const void *)0x00538d2bu, ib_count, sizeof ib_count) != 0 ||
        memcmp((const void *)0x0053ab40u, vb_count, sizeof vb_count) != 0) {
        tlog("fix batch limit: unexpected code - off");
        g_cfg.fix_batch_limit = 0;
        return 0;
    }
    if (!hook_create(VA_B2D_ADD, (void *)b2d_add, (void **)&orig_b2d_add)) {
        g_cfg.fix_batch_limit = 0;
        return 0;
    }
    tlog("fix batch limit: %s", g_cfg.fix_batch_limit ? "2D batch drawn early at 65535 vertices or indices"
                                                       : "off, 2D batch sizes watched");
    return 1;
}
void batchfix_report(void)
{
    static uint32_t over_logged;
    g_b2d_early_total += g_b2d_early;
    if (g_b2d_maxi >= 8192 || g_b2d_maxv >= 8192 || g_b2d_early || g_b2d_over != over_logged)
        tlog("2d batch: largest %lu vertices, %lu indices; %lu drawn early (%lu total), %lu over the 16-bit limit"
             "%s", (unsigned long)g_b2d_maxv, (unsigned long)g_b2d_maxi, (unsigned long)g_b2d_early,
             (unsigned long)g_b2d_early_total, (unsigned long)g_b2d_over,
             g_b2d_over ? " (total; the engine's draw writes past its index/vertex buffer lock)" : "");
    over_logged = g_b2d_over;
    g_b2d_maxv = g_b2d_maxi = g_b2d_early = 0;
}
void fixes_device_ready(void)
{
    HMODULE h;
    if (g_cfg.fix_exit_crash &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN, "d3d9.dll", &h))
        tlog("fix exit crash: d3d9.dll pinned");
}
