#include "turbo.h"
#define VA_DRAWPIXEL     0x005165e0u
#define VA_RADAR_UNITS   0x0044f9dau
#define VA_PIXEL_SIZE    0x00515f10u
typedef struct {
    UINT format, type, usage, pool, ms_type, ms_quality, width, height;
} SurfDesc;
typedef struct {
    INT pitch;
    void *bits;
} LockedRect;
typedef ULONG(WINAPI *AddRef_t)(void *);
typedef ULONG(WINAPI *Release_t)(void *);
typedef HRESULT(WINAPI *GetDesc_t)(void *, SurfDesc *);
typedef HRESULT(WINAPI *LockRect_t)(void *, LockedRect *, const RECT *, DWORD);
typedef HRESULT(WINAPI *UnlockRect_t)(void *);
#define VT(s, i) ((*(void ***)(s))[i])

static void(THISCALL *orig_drawpixel)(void **self, int x, int y, uint32_t color);
static void(THISCALL *orig_radar_units)(void *self, void *a, void *b, void *c);
static int g_depth;
static void *g_surf;
static uint8_t *g_bits;
static int g_pitch, g_bpp, g_w, g_h;
static unsigned long g_pixels, g_passes;
static void flush(void)
{
    if (!g_surf)
        return;
    ((UnlockRect_t)VT(g_surf, 14))(g_surf);
    ((Release_t)VT(g_surf, 2))(g_surf);
    g_surf = NULL;
}
static int lock_whole(void *s)
{
    SurfDesc d;
    if (((GetDesc_t)VT(s, 12))(s, &d) != 0)
        return 0;
    int bpp = ((int(THISCALL *)(SurfDesc *))VA_PIXEL_SIZE)(&d);
    if (bpp != 1 && bpp != 2 && bpp != 4)
        return 0;
    LockedRect lr;
    if (((LockRect_t)VT(s, 13))(s, &lr, NULL, 0) != 0)
        return 0;
    ((AddRef_t)VT(s, 1))(s);
    g_surf = s;
    g_bits = (uint8_t *)lr.bits;
    g_pitch = lr.pitch;
    g_bpp = bpp;
    g_w = (int)d.width;
    g_h = (int)d.height;
    return 1;
}
static void THISCALL hk_drawpixel(void **self, int x, int y, uint32_t color)
{
    void *s = *self;
    if (!g_depth || !s || x < 0 || y < 0) {
        orig_drawpixel(self, x, y, color);
        return;
    }
    if (s != g_surf) {
        flush();
        if (!lock_whole(s)) {
            orig_drawpixel(self, x, y, color);
            return;
        }
    }
    if (x >= g_w || y >= g_h) {
        flush();
        orig_drawpixel(self, x, y, color);
        return;
    }
    uint8_t *p = g_bits + y * g_pitch + x * g_bpp;
    if (g_bpp == 4)
        *(uint32_t *)p = color;
    else if (g_bpp == 2)
        *(uint16_t *)p = (uint16_t)color;
    else
        *p = (uint8_t)color;
    g_pixels++;
}
static const uintptr_t SURF_LOCKS[5] = {0x00516030u, 0x00516090u, 0x00516130u, 0x00516340u, 0x005166c0u};
void *o_slock[5];
void radar_preflush(void)
{
    if (g_surf)
        flush();
}
void radar_pre0(void);
void radar_pre1(void);
void radar_pre2(void);
void radar_pre3(void);
void radar_pre4(void);
#define PRE(n, off) ".globl _radar_pre" #n "\n_radar_pre" #n ":\n  push eax\n  push ecx\n  push edx\n" \
                    "  call _radar_preflush\n  pop edx\n  pop ecx\n  pop eax\n  jmp dword ptr [_o_slock+" #off "]\n"
__asm__(".intel_syntax noprefix\n" PRE(0, 0) PRE(1, 4) PRE(2, 8) PRE(3, 12) PRE(4, 16) ".att_syntax\n");
static void THISCALL hk_radar_units(void *self, void *a, void *b, void *c)
{
    g_depth++;
    orig_radar_units(self, a, b, c);
    if (--g_depth == 0) {
        flush();
        g_passes++;
    }
}
int radar_install(void)
{
    static void (*const pre[5])(void) = {radar_pre0, radar_pre1, radar_pre2, radar_pre3, radar_pre4};
    for (int i = 0; i < 5; i++)
        if (!hook_create(SURF_LOCKS[i], (void *)pre[i], &o_slock[i]))
            return 0;
    return hook_create(VA_DRAWPIXEL, (void *)hk_drawpixel, (void **)&orig_drawpixel) &&
           hook_create(VA_RADAR_UNITS, (void *)hk_radar_units, (void **)&orig_radar_units);
}
void radar_stats(unsigned long *passes, unsigned long *pixels)
{
    *passes = g_passes;
    *pixels = g_pixels;
}
