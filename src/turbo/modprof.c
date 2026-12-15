#include "turbo.h"
#include <stdio.h>
#include <string.h>
#define VA_SITE  0x0062ea97u
#define SLOTS    1024
#define RDATA_LO 0x00bd0000u
#define RDATA_HI 0x00d90000u
typedef struct {
    uintptr_t vt;
    int phase;
    void *module_vt;
    volatile LONG calls;
    volatile LONG64 ticks;
    LONG last_calls;
    LONG64 last_ticks;
    char name[40];
} Cls;
static Cls g_cls[SLOTS];
static volatile LONG g_ncls;
static HANDLE g_csv = INVALID_HANDLE_VALUE;
uint32_t __cdecl modprof_c(void *iface, void *module)
{
    void **vt = *(void ***)iface;
    uint64_t t0 = qpc();
    uint32_t r = ((uint32_t(THISCALL *)(void *))vt[0])(iface);
    uint64_t dt = qpc() - t0;
    int phase = (int)g_phase - PH_LOGIC0;
    uint32_t h = (((uint32_t)(uintptr_t)vt >> 2) * 2654435761u + (uint32_t)phase * 40503u) & (SLOTS - 1);
    for (int n = 0; n < SLOTS; n++, h = (h + 1) & (SLOTS - 1)) {
        Cls *c = &g_cls[h];
        if (!c->vt) {
            c->phase = phase;
            c->module_vt = *(void **)module;
            c->vt = (uintptr_t)vt;
            g_ncls++;
        }
        if (c->vt == (uintptr_t)vt && c->phase == phase) {
            c->calls++;
            InterlockedExchangeAdd64(&c->ticks, (LONG64)dt);
            break;
        }
    }
    return r;
}
__asm__(".intel_syntax noprefix\n"
        ".globl _modprof_site\n"
        "_modprof_site:\n"
        "  lea ecx, [ebx+0x10]\n"
        "  push ebx\n"
        "  push ecx\n"
        "  call _modprof_c\n"
        "  add esp, 8\n"
        "  ret\n"
        ".att_syntax\n");
void modprof_site(void);
static int printable(const char *s)
{
    int n = 0;
    for (; n < 39 && s[n]; n++)
        if (s[n] < 0x20 || s[n] > 0x7e)
            return 0;
    return n >= 3 && !s[n];
}
static void class_name(Cls *c)
{
    if (c->name[0])
        return;
    const uint8_t *f = c->module_vt ? ((const uint8_t **)c->module_vt)[4] : NULL;
    lstrcpyA(c->name, "?");
    if (!f || (uintptr_t)f < 0x401000 || (uintptr_t)f >= RDATA_LO)
        return;
    for (int i = 0; i < 96; i++)
        if (f[i] == 0x68) {
            uintptr_t s = *(const uint32_t *)(f + i + 1);
            if (s >= RDATA_LO && s < RDATA_HI && printable((const char *)s)) {
                lstrcpynA(c->name, (const char *)s, sizeof c->name);
                return;
            }
        }
}
void modprof_report(double t_ms, int frames)
{
    if (frames <= 0)
        return;
    if (g_csv == INVALID_HANDLE_VALUE) {
        char path[MAX_PATH];
        lstrcpyA(path, g_dir);
        lstrcatA(path, "turbo_modprof.csv");
        g_csv = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        const char *head = "t_ms,phase,vt,name,frames,calls,ms\r\n";
        DWORD wr;
        WriteFile(g_csv, head, lstrlenA(head), &wr, NULL);
    }
    static Cls *top[SLOTS];
    static double tms[SLOTS];
    int n = 0;
    char line[160];
    DWORD wr;
    for (int i = 0; i < SLOTS; i++) {
        Cls *c = &g_cls[i];
        if (!c->vt)
            continue;
        LONG calls = c->calls;
        LONG64 ticks = InterlockedCompareExchange64((volatile LONG64 *)&c->ticks, 0, 0);
        LONG dc = calls - c->last_calls;
        double ms = (double)(ticks - c->last_ticks) * g_qpc_ms;
        c->last_calls = calls;
        c->last_ticks = ticks;
        if (!dc)
            continue;
        class_name(c);
        int len = snprintf(line, sizeof line, "%.0f,%d,%08lx,%s,%d,%ld,%.3f\r\n", t_ms, c->phase,
                           (unsigned long)c->vt, c->name, frames, (long)dc, ms);
        if (g_csv != INVALID_HANDLE_VALUE)
            WriteFile(g_csv, line, len, &wr, NULL);
        top[n] = c;
        tms[n++] = ms;
    }
    for (int k = 0; k < 12 && k < n; k++) {
        int b = k;
        for (int j = k + 1; j < n; j++)
            if (tms[j] > tms[b])
                b = j;
        Cls *tc = top[b];
        double tm = tms[b];
        top[b] = top[k];
        tms[b] = tms[k];
        top[k] = tc;
        tms[k] = tm;
        tlog("  modprof phase %d %-32s %6.2f ms/frame", tc->phase, tc->name, tm / frames);
    }
}
int modprof_install(void)
{
    static const uint8_t want[7] = {0x8d, 0x4b, 0x10, 0x8b, 0x01, 0xff, 0x10};
    uint8_t *p = (uint8_t *)VA_SITE;
    if (memcmp(p, want, 7) != 0) {
        tlog("modprof: unexpected code at %08lx", (unsigned long)VA_SITE);
        return 0;
    }
    DWORD old;
    if (!VirtualProtect(p, 7, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    p[0] = 0xe8;
    *(int32_t *)(p + 1) = (int32_t)((uintptr_t)modprof_site - (uintptr_t)(p + 5));
    p[5] = p[6] = 0x90;
    VirtualProtect(p, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 7);
    tlog("modprof: module updates timed per class");
    return 1;
}
