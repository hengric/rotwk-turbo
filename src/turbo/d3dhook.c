#include "turbo.h"
#include "MinHook.h"

#define VA_D3D_DEVICE 0x00dd3474u

enum { VT_PRESENT = 17, VT_DRAWPRIM = 81, VT_DRAWIDX = 82, VT_DRAWPRIMUP = 83, VT_DRAWIDXUP = 84 };

extern volatile LONG g_draws;
extern volatile LONG64 g_present_ticks;

typedef HRESULT(WINAPI *Present_t)(void *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT(WINAPI *DrawPrim_t)(void *, int, UINT, UINT);
typedef HRESULT(WINAPI *DrawIdx_t)(void *, int, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI *DrawPrimUP_t)(void *, int, UINT, const void *, UINT);
typedef HRESULT(WINAPI *DrawIdxUP_t)(void *, int, UINT, UINT, UINT, const void *, int, const void *, UINT);

static Present_t o_present;
static DrawPrim_t o_drawprim;
static DrawIdx_t o_drawidx;
static DrawPrimUP_t o_drawprimup;
static DrawIdxUP_t o_drawidxup;

static HRESULT WINAPI h_present(void *d, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    shot_present(d);
    d3dstate_present();
    uint64_t t = qpc();
    HRESULT hr = o_present(d, a, b, w, r);
    InterlockedExchangeAdd64(&g_present_ticks, (LONG64)(qpc() - t));
    d3dstate_present();
    return hr;
}

static HRESULT WINAPI h_drawprim(void *d, int pt, UINT sv, UINT pc)
{
    InterlockedIncrement(&g_draws);
    return g_cfg.null_draw ? 0 : o_drawprim(d, pt, sv, pc);
}

static HRESULT WINAPI h_drawidx(void *d, int pt, INT bvi, UINT mvi, UINT nv, UINT si, UINT pc)
{
    InterlockedIncrement(&g_draws);
    return g_cfg.null_draw ? 0 : o_drawidx(d, pt, bvi, mvi, nv, si, pc);
}

static HRESULT WINAPI h_drawprimup(void *d, int pt, UINT pc, const void *v, UINT s)
{
    InterlockedIncrement(&g_draws);
    return g_cfg.null_draw ? 0 : o_drawprimup(d, pt, pc, v, s);
}

static HRESULT WINAPI h_drawidxup(void *d, int pt, UINT mvi, UINT nv, UINT pc, const void *i, int f, const void *v,
                                  UINT s)
{
    InterlockedIncrement(&g_draws);
    return g_cfg.null_draw ? 0 : o_drawidxup(d, pt, mvi, nv, pc, i, f, v, s);
}

static int g_done;

static void d3dhook_install(void *dev)
{
    void **vt = *(void ***)dev;
    struct {
        int slot;
        void *det;
        void **orig;
    } h[] = {
        {VT_PRESENT, (void *)h_present, (void **)&o_present},
        {VT_DRAWPRIM, (void *)h_drawprim, (void **)&o_drawprim},
        {VT_DRAWIDX, (void *)h_drawidx, (void **)&o_drawidx},
        {VT_DRAWPRIMUP, (void *)h_drawprimup, (void **)&o_drawprimup},
        {VT_DRAWIDXUP, (void *)h_drawidxup, (void **)&o_drawidxup},
    };
    for (unsigned i = 0; i < sizeof h / sizeof h[0]; i++) {
        if (hook_create((uintptr_t)vt[h[i].slot], h[i].det, h[i].orig))
            MH_EnableHook(vt[h[i].slot]);
    }
    tlog("d3dhook: device %p, null draw %d", dev, g_cfg.null_draw);
}

void d3d_device_ready(void)
{
    if (g_done)
        return;
    void *dev = *(void **)VA_D3D_DEVICE;
    if (!dev) {
        tlog("d3dhook: no device yet");
        return;
    }
    g_done = 1;
    if (g_cfg.d3d_hooks)
        d3dhook_install(dev);
    if (g_cfg.d3d_state || g_cfg.const_diff)
        d3dstate_install(dev);
    if (g_cfg.zones[0])
        zones_device(dev);
    if (g_cfg.d3d_thread)
        d3dthread_device(dev);
}
