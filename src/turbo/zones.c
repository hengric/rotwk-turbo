#include "turbo.h"
#include "MinHook.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ZONES 256
#define MAX_DEPTH 256

typedef struct {
    uintptr_t va;
    int dev_slot;
    int obj;
    uintptr_t gaddr;
    char name[24];
    void *orig;
    volatile uint32_t calls;
    volatile int64_t incl, excl;
    uint32_t active;
    uint32_t last_calls;
    int64_t last_incl, last_excl;
} Zone;

typedef struct {
    uintptr_t ret;
    uintptr_t slot;
    uint32_t zone;
    int64_t t0, child;
} Frame;

static Zone g_zones[MAX_ZONES];
static int g_nzones;
static int64_t g_pc_t[MAX_ZONES + 1][MAX_ZONES], g_pc_last[MAX_ZONES + 1][MAX_ZONES];
static uint32_t g_pc_n[MAX_ZONES + 1][MAX_ZONES], g_pc_nlast[MAX_ZONES + 1][MAX_ZONES];
static Frame g_stack[MAX_DEPTH];
static int g_depth;
static uint8_t *g_thunks;
volatile LONG g_zone_frames;

void zone_ret(void);
void zone_enter(void);

uintptr_t __cdecl zone_enter_c(uint32_t z, uintptr_t *slot)
{
    Zone *zn = &g_zones[z];
    if (GetCurrentThreadId() != g_main_tid || g_depth >= MAX_DEPTH)
        return (uintptr_t)zn->orig;
    Frame *f = &g_stack[g_depth++];
    f->ret = *slot;
    f->slot = (uintptr_t)slot;
    f->zone = z;
    f->child = 0;
    zn->active++;
    *slot = (uintptr_t)zone_ret;
    f->t0 = (int64_t)qpc();
    return (uintptr_t)zn->orig;
}

uintptr_t __cdecl zone_exit_c(uintptr_t esp)
{
    int64_t now = (int64_t)qpc();
    while (g_depth > 1 && g_stack[g_depth - 1].slot + 260 < esp) {
        g_zones[g_stack[g_depth - 1].zone].active--;
        g_depth--;
    }
    Frame *f = &g_stack[--g_depth];
    Zone *zn = &g_zones[f->zone];
    int64_t dur = now - f->t0;
    zn->calls++;
    zn->excl += dur - f->child;
    if (--zn->active == 0)
        zn->incl += dur;
    int parent = g_depth ? (int)g_stack[g_depth - 1].zone : MAX_ZONES;
    g_pc_t[parent][f->zone] += dur;
    g_pc_n[parent][f->zone]++;
    if (g_depth)
        g_stack[g_depth - 1].child += dur;
    return f->ret;
}

__asm__(".intel_syntax noprefix\n"
        ".globl _zone_enter\n"
        "_zone_enter:\n"
        "  push eax\n"
        "  push ecx\n"
        "  push edx\n"
        "  sub esp, 128\n"
        "  movdqu [esp+0], xmm0\n"
        "  movdqu [esp+16], xmm1\n"
        "  movdqu [esp+32], xmm2\n"
        "  movdqu [esp+48], xmm3\n"
        "  movdqu [esp+64], xmm4\n"
        "  movdqu [esp+80], xmm5\n"
        "  movdqu [esp+96], xmm6\n"
        "  movdqu [esp+112], xmm7\n"
        "  lea eax, [esp+144]\n"
        "  push eax\n"
        "  push dword ptr [esp+144]\n"
        "  call _zone_enter_c\n"
        "  add esp, 8\n"
        "  mov [esp+140], eax\n"
        "  movdqu xmm0, [esp+0]\n"
        "  movdqu xmm1, [esp+16]\n"
        "  movdqu xmm2, [esp+32]\n"
        "  movdqu xmm3, [esp+48]\n"
        "  movdqu xmm4, [esp+64]\n"
        "  movdqu xmm5, [esp+80]\n"
        "  movdqu xmm6, [esp+96]\n"
        "  movdqu xmm7, [esp+112]\n"
        "  add esp, 128\n"
        "  pop edx\n"
        "  pop ecx\n"
        "  pop eax\n"
        "  ret\n"
        ".globl _zone_ret\n"
        "_zone_ret:\n"
        "  push eax\n"
        "  push eax\n"
        "  push ecx\n"
        "  push edx\n"
        "  sub esp, 128\n"
        "  movdqu [esp+0], xmm0\n"
        "  movdqu [esp+16], xmm1\n"
        "  movdqu [esp+32], xmm2\n"
        "  movdqu [esp+48], xmm3\n"
        "  movdqu [esp+64], xmm4\n"
        "  movdqu [esp+80], xmm5\n"
        "  movdqu [esp+96], xmm6\n"
        "  movdqu [esp+112], xmm7\n"
        "  lea eax, [esp+144]\n"
        "  push eax\n"
        "  call _zone_exit_c\n"
        "  add esp, 4\n"
        "  mov [esp+140], eax\n"
        "  movdqu xmm0, [esp+0]\n"
        "  movdqu xmm1, [esp+16]\n"
        "  movdqu xmm2, [esp+32]\n"
        "  movdqu xmm3, [esp+48]\n"
        "  movdqu xmm4, [esp+64]\n"
        "  movdqu xmm5, [esp+80]\n"
        "  movdqu xmm6, [esp+96]\n"
        "  movdqu xmm7, [esp+112]\n"
        "  add esp, 128\n"
        "  pop edx\n"
        "  pop ecx\n"
        "  pop eax\n"
        "  ret\n"
        ".att_syntax\n");

static void parse(const char *list)
{
    const char *p = list;
    while (*p && g_nzones < MAX_ZONES) {
        while (*p == ',' || *p == ' ')
            p++;
        if (!*p)
            break;
        char *end;
        Zone *z = &g_zones[g_nzones];
        z->dev_slot = -1;
        unsigned long va = 0;
        static const char *const pre[] = {"dev:", "vb:", "ib:", "vbd:", "ibd:", "tex:", "surf:", "", "", "sb:", "q:",
                                          "cube:", "vol:", "sc:"};
        int k = 0, plen = 0;
        for (; k < 14; k++) {
            if (!pre[k][0])
                continue;
            plen = lstrlenA(pre[k]);
            if (strncmp(p, pre[k], plen) == 0)
                break;
        }
        if (strncmp(p, "fx:", 3) == 0) {
            z->obj = 8;
            z->dev_slot = (int)strtoul(p + 3, &end, 10);
            if (end == p + 3)
                break;
        } else if (strncmp(p, "gv:", 3) == 0) {
            z->obj = 7;
            z->gaddr = strtoul(p + 3, &end, 16);
            if (end == p + 3 || *end != '.')
                break;
            const char *s = end + 1;
            z->dev_slot = (int)strtoul(s, &end, 10);
            if (end == s)
                break;
        } else if (k < 14) {
            z->obj = k;
            z->dev_slot = (int)strtoul(p + plen, &end, 10);
            if (end == p + plen)
                break;
        } else {
            va = strtoul(p, &end, 16);
            if (end == p)
                break;
        }
        z->va = va;
        p = end;
        int n = 0;
        if (*p == ':')
            for (p++; *p && *p != ',' && n < (int)sizeof z->name - 1; p++)
                z->name[n++] = *p;
        while (*p && *p != ',')
            p++;
        if (!n && z->obj == 7)
            wsprintfA(z->name, "gv%lx.%d", (unsigned long)z->gaddr, z->dev_slot);
        else if (!n && z->obj == 8)
            wsprintfA(z->name, "fx%d", z->dev_slot);
        else if (!n && z->dev_slot >= 0)
            wsprintfA(z->name, "%s%d", (const char *[]){"dev", "vb", "ib", "vbd", "ibd", "tex", "surf", "", "", "sb",
                                                         "q", "cube", "vol", "sc"}[z->obj], z->dev_slot);
        else if (!n)
            wsprintfA(z->name, "%06lx", va);
        g_nzones++;
    }
}

int zones_install(const char *list)
{
    parse(list);
    if (!g_nzones)
        return 0;
    g_thunks = (uint8_t *)VirtualAlloc(NULL, 16 * MAX_ZONES, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_thunks)
        return 0;
    int ok = 0, need_fx = 0;
    for (int i = 0; i < g_nzones; i++) {
        uint8_t *t = g_thunks + 16 * i;
        t[0] = 0x68;
        *(uint32_t *)(t + 1) = (uint32_t)i;
        t[5] = 0xe9;
        *(int32_t *)(t + 6) = (int32_t)((uintptr_t)zone_enter - (uintptr_t)(t + 10));
        if (g_zones[i].obj == 8)
            need_fx = 1;
        if (g_zones[i].dev_slot >= 0)
            continue;
        if (hook_create(g_zones[i].va, t, &g_zones[i].orig))
            ok++;
        else
            g_zones[i].va = 0;
    }
    if (need_fx)
        fxprobe_install();
    tlog("zones: %d/%d functions timed", ok, g_nzones);
    return g_nzones;
}

typedef HRESULT(WINAPI *CreateVB_t)(void *, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);
typedef HRESULT(WINAPI *CreateTex_t)(void *, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);
typedef HRESULT(WINAPI *GetSurf_t)(void *, UINT, void **);
typedef HRESULT(WINAPI *CreateCube_t)(void *, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);
typedef HRESULT(WINAPI *CreateVol_t)(void *, UINT, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);

void zones_device(void *dev)
{
    void **dvt = *(void ***)dev;
    void *obj[14] = {dev};
    ((CreateVB_t)dvt[26])(dev, 64, 0, 0, 1 , &obj[1], NULL);
    ((CreateVB_t)dvt[27])(dev, 64, 0, 101 , 1, &obj[2], NULL);
    ((CreateVB_t)dvt[26])(dev, 64, 0x208 , 0, 0 , &obj[3], NULL);
    ((CreateVB_t)dvt[27])(dev, 64, 0x208, 101, 0, &obj[4], NULL);
    ((CreateTex_t)dvt[23])(dev, 4, 4, 1, 0, 21 , 1, &obj[5], NULL);
    if (obj[5])
        ((GetSurf_t)(*(void ***)obj[5])[18])(obj[5], 0, &obj[6]);
    ((HRESULT(WINAPI *)(void *, DWORD, void **))dvt[59])(dev, 1 , &obj[9]);
    ((HRESULT(WINAPI *)(void *, DWORD, void **))dvt[118])(dev, 8 , &obj[10]);
    ((CreateCube_t)dvt[25])(dev, 4, 1, 0, 21, 1, &obj[11], NULL);
    ((CreateVol_t)dvt[24])(dev, 4, 4, 4, 1, 0, 21, 1, &obj[12], NULL);
    ((HRESULT(WINAPI *)(void *, UINT, void **))dvt[14])(dev, 0, &obj[13]);
    for (int i = 0; i < g_nzones; i++) {
        Zone *z = &g_zones[i];
        if (z->obj == 8)
            continue;
        void *o = z->obj == 7 ? *(void **)z->gaddr : z->dev_slot >= 0 ? obj[z->obj] : NULL;
        if (z->dev_slot < 0 || z->dev_slot > 118 || !o) {
            if (z->obj == 7)
                tlog("zones: %s - no object yet", z->name);
            continue;
        }
        void **vt = *(void ***)o;
        z->va = (uintptr_t)vt[z->dev_slot];
        if (!hook_create(z->va, g_thunks + 16 * i, &z->orig) || MH_EnableHook((void *)z->va) != MH_OK) {
            tlog("zones: %s (%08lx) not hooked", z->name, (unsigned long)z->va);
            z->va = 0;
        } else if (z->obj == 7)
            tlog("zones: %s = %08lx", z->name, (unsigned long)z->va);
    }
    for (int k = 1; k < 7; k++)
        if (obj[7 - k])
            ((ULONG(WINAPI *)(void *))(*(void ***)obj[7 - k])[2])(obj[7 - k]);
    for (int k = 9; k < 14; k++)
        if (obj[k])
            ((ULONG(WINAPI *)(void *))(*(void ***)obj[k])[2])(obj[k]);
}

void zones_effect(void **vt)
{
    static int done;
    if (done || !g_thunks)
        return;
    done = 1;
    for (int i = 0; i < g_nzones; i++) {
        Zone *z = &g_zones[i];
        if (z->obj != 8 || z->dev_slot < 0 || z->dev_slot > 90)
            continue;
        z->va = (uintptr_t)vt[z->dev_slot];
        if (!hook_create(z->va, g_thunks + 16 * i, &z->orig) || MH_EnableHook((void *)z->va) != MH_OK) {
            tlog("zones: %s (%08lx) not hooked", z->name, (unsigned long)z->va);
            z->va = 0;
        }
    }
}

static int64_t rd64(volatile int64_t *v)
{
    return InterlockedCompareExchange64((volatile LONG64 *)v, 0, 0);
}

void zones_report(HANDLE csv, double t_ms)
{
    static LONG last_frames;
    LONG fr = g_zone_frames;
    int frames = fr - last_frames;
    last_frames = fr;
    if (frames <= 0)
        return;
    char line[160];
    for (int i = 0; i < g_nzones; i++) {
        Zone *z = &g_zones[i];
        if (!z->va)
            continue;
        uint32_t calls = z->calls;
        int64_t incl = rd64(&z->incl), excl = rd64(&z->excl);
        double c = (double)(calls - z->last_calls) / frames;
        double in = (double)(incl - z->last_incl) * g_qpc_ms / frames;
        double ex = (double)(excl - z->last_excl) * g_qpc_ms / frames;
        z->last_calls = calls;
        z->last_incl = incl;
        z->last_excl = excl;
        if (csv != INVALID_HANDLE_VALUE) {
            int n = snprintf(line, sizeof line, "%.0f,%s,%d,%.2f,%.4f,%.4f\r\n", t_ms, z->name, frames, c, in, ex);
            DWORD wr;
            WriteFile(csv, line, n, &wr, NULL);
        }
        if (c > 0)
            tlog("  zone %-22s %8.1f calls/frame  incl %7.3f ms  excl %7.3f ms", z->name, c, in, ex);
    }
    for (int a = 0; a <= MAX_ZONES; a++)
        for (int b = 0; b < g_nzones; b++) {
            int64_t t = rd64(&g_pc_t[a][b]);
            uint32_t n = g_pc_n[a][b];
            if (n == g_pc_nlast[a][b])
                continue;
            double c = (double)(n - g_pc_nlast[a][b]) / frames;
            double in = (double)(t - g_pc_last[a][b]) * g_qpc_ms / frames;
            g_pc_nlast[a][b] = n;
            g_pc_last[a][b] = t;
            if (csv != INVALID_HANDLE_VALUE) {
                int n2 = snprintf(line, sizeof line, "%.0f,%s>%s,%d,%.2f,%.4f,\r\n", t_ms,
                                  a < MAX_ZONES ? g_zones[a].name : "-", g_zones[b].name, frames, c, in);
                DWORD wr;
                WriteFile(csv, line, n2, &wr, NULL);
            }
        }
}

int zones_row(float *out, int max)
{
    static int64_t last[64];
    int n = g_nzones < max ? g_nzones : max;
    for (int i = 0; i < n && i < 64; i++) {
        int64_t v = g_zones[i].incl;
        out[i] = (float)((double)(v - last[i]) * g_qpc_ms);
        last[i] = v;
    }
    return n;
}

const char *zones_name(int i)
{
    return i < g_nzones ? g_zones[i].name : "";
}

int zones_count(void)
{
    return g_nzones;
}
