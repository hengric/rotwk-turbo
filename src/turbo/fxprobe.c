#include "turbo.h"

typedef HRESULT(WINAPI *Mem_t)(void *, const void *, UINT, const void *, void *, DWORD, void *, void **, void **);
typedef HRESULT(WINAPI *MemEx_t)(void *, const void *, UINT, const void *, void *, const char *, DWORD, void *,
                                 void **, void **);
typedef HRESULT(WINAPI *File_t)(void *, const char *, const void *, void *, DWORD, void *, void **, void **);
typedef HRESULT(WINAPI *FileEx_t)(void *, const char *, const void *, void *, const char *, DWORD, void *, void **,
                                  void **);
typedef HRESULT(WINAPI *Res_t)(void *, HMODULE, const char *, const void *, void *, DWORD, void *, void **, void **);

static Mem_t o_mem;
static MemEx_t o_memex;
static File_t o_file;
static FileEx_t o_fileex;
static Res_t o_res;
static volatile LONG g_n;

static void report(const char *api, const char *name, const void *data, UINT len, DWORD flags, void *pool,
                   HRESULT hr, void **out)
{
    void *vt = (SUCCEEDED(hr) && out && *out) ? **(void ***)out : NULL;
    if (vt && g_cfg.zones[0])
        zones_effect((void **)vt);
    if (vt && g_cfg.d3d_thread)
        d3dthread_effect(*out);
    if (!g_cfg.fxprobe)
        return;
    LONG n = InterlockedIncrement(&g_n);
    if (n > 400)
        return;
    const uint8_t *d = (const uint8_t *)data;
    const char *kind = !d ? "-" : (len >= 4 && d[0] == 0x01 && d[1] == 0x09 && d[2] == 0xff && d[3] == 0xfe)
                                      ? "compiled fx_2_0" : "text?";
    tlog("fx %ld: %s %s len %u %s flags %08lx pool %p -> %08lx effect vtable %p", (long)n, api,
         name ? name : "(memory)", len, kind, (unsigned long)flags, pool, (unsigned long)hr, vt);
}

static HRESULT WINAPI h_mem(void *dev, const void *src, UINT len, const void *def, void *inc, DWORD fl, void *pool,
                            void **fx, void **err)
{
    HRESULT hr = o_mem(dev, src, len, def, inc, fl, pool, fx, err);
    report("D3DXCreateEffect", NULL, src, len, fl, pool, hr, fx);
    return hr;
}

static HRESULT WINAPI h_memex(void *dev, const void *src, UINT len, const void *def, void *inc, const char *skip,
                              DWORD fl, void *pool, void **fx, void **err)
{
    HRESULT hr = o_memex(dev, src, len, def, inc, skip, fl, pool, fx, err);
    report("D3DXCreateEffectEx", NULL, src, len, fl, pool, hr, fx);
    return hr;
}

static HRESULT WINAPI h_file(void *dev, const char *file, const void *def, void *inc, DWORD fl, void *pool,
                             void **fx, void **err)
{
    HRESULT hr = o_file(dev, file, def, inc, fl, pool, fx, err);
    report("D3DXCreateEffectFromFileA", file, NULL, 0, fl, pool, hr, fx);
    return hr;
}

static HRESULT WINAPI h_fileex(void *dev, const char *file, const void *def, void *inc, const char *skip, DWORD fl,
                               void *pool, void **fx, void **err)
{
    HRESULT hr = o_fileex(dev, file, def, inc, skip, fl, pool, fx, err);
    report("D3DXCreateEffectFromFileExA", file, NULL, 0, fl, pool, hr, fx);
    return hr;
}

static HRESULT WINAPI h_res(void *dev, HMODULE m, const char *res, const void *def, void *inc, DWORD fl, void *pool,
                            void **fx, void **err)
{
    HRESULT hr = o_res(dev, m, res, def, inc, fl, pool, fx, err);
    report("D3DXCreateEffectFromResourceA", IS_INTRESOURCE(res) ? "#id" : res, NULL, 0, fl, pool, hr, fx);
    return hr;
}

int fxprobe_install(void)
{
    static int done, hooked;
    if (done)
        return hooked;
    done = 1;
    HMODULE m = GetModuleHandleA("d3dx9_27.dll");
    if (!m) {
        tlog("fxprobe: d3dx9_27.dll not loaded");
        return 0;
    }
    static const struct { const char *name; void *hook; void **orig; } h[] = {
        {"D3DXCreateEffect", (void *)h_mem, (void **)&o_mem},
        {"D3DXCreateEffectEx", (void *)h_memex, (void **)&o_memex},
        {"D3DXCreateEffectFromFileA", (void *)h_file, (void **)&o_file},
        {"D3DXCreateEffectFromFileExA", (void *)h_fileex, (void **)&o_fileex},
        {"D3DXCreateEffectFromResourceA", (void *)h_res, (void **)&o_res},
    };
    int ok = 0;
    for (unsigned i = 0; i < sizeof h / sizeof h[0]; i++) {
        void *p = (void *)GetProcAddress(m, h[i].name);
        if (p && hook_create((uintptr_t)p, h[i].hook, h[i].orig))
            ok++;
    }
    hooked = ok;
    tlog("fxprobe: %d D3DXCreateEffect* functions hooked", ok);
    return ok;
}
