#include "turbo.h"
#include <string.h>
static char *__cdecl nm_str(char *dst, const char *src)
{
    (void)src;
    return dst;
}
static int __cdecl nm_sprintf(char *dst, const char *fmt, ...)
{
    (void)dst;
    (void)fmt;
    return 0;
}
static void *volatile g_sprintf_stub = (void *)nm_sprintf;
static int same(uintptr_t va, const uint8_t *expect, size_t n)
{
    return memcmp((const void *)va, expect, n) == 0;
}
static void put(uintptr_t va, const uint8_t *bytes, size_t n)
{
    DWORD old;
    VirtualProtect((void *)va, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void *)va, bytes, n);
    VirtualProtect((void *)va, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)va, n);
}
static void call_rel(uint8_t *out, uintptr_t site, void *target)
{
    int32_t rel = (int32_t)((uintptr_t)target - (site + 5));
    out[0] = 0xe8;
    memcpy(out + 1, &rel, 4);
}
void markers_install(void)
{
    static const uint8_t begin_orig[4] = {0x8b, 0x44, 0x24, 0x04};
    static const uint8_t end_orig[5] = {0xa1, 0x20, 0x36, 0xdd, 0x00};
    static const uint8_t cpy_orig[5] = {0xe8, 0xcb, 0x91, 0x4c, 0x00};
    static const uint8_t cat_orig[5] = {0xe8, 0x7d, 0x98, 0x4c, 0x00};
    static const uint8_t spf_orig[6] = {0xff, 0x15, 0xc0, 0x06, 0xbd, 0x00};
    if (!same(0x517690u, begin_orig, 4) || !same(0x51ed60u, end_orig, 5) || !same(0x573d46u, cpy_orig, 5) ||
        !same(0x573d7au, cat_orig, 5) || !same(0x573dfbu, spf_orig, 6)) {
        tlog("no markers: unexpected code - off");
        return;
    }
    static const uint8_t ret0c[3] = {0xc2, 0x0c, 0x00}, ret[1] = {0xc3};
    uint8_t c[6];
    call_rel(c, 0x573d46u, (void *)nm_str);
    put(0x573d46u, c, 5);
    call_rel(c, 0x573d7au, (void *)nm_str);
    put(0x573d7au, c, 5);
    uint32_t slot = (uint32_t)(uintptr_t)&g_sprintf_stub;
    c[0] = 0xff, c[1] = 0x15;
    memcpy(c + 2, &slot, 4);
    put(0x573dfbu, c, 6);
    put(0x517690u, ret0c, 3);
    put(0x51ed60u, ret, 1);
    tlog("no markers: D3DPERF event labels off (0x517690, 0x51ed60, 3 string calls of 0x573beb)");
}
