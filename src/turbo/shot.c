#define COBJMACROS
#include <d3d9.h>
#include "turbo.h"
static volatile LONG g_flag_req;
static volatile LONG g_frame_req = -1;
void shot_flag_request(void)
{
    InterlockedCompareExchange(&g_flag_req, 1, 0);
}
void shot_logic_frame(uint32_t frame)
{
    for (int i = 0; i < g_cfg.shot_n; i++)
        if (g_cfg.shot_frames[i] == (int)frame) {
            g_cfg.shot_frames[i] = -1;
            InterlockedExchange(&g_frame_req, (LONG)frame);
        }
}
static uint32_t px(const uint8_t *row, int x, D3DFORMAT f)
{
    if (f == D3DFMT_R5G6B5) {
        uint16_t v = ((const uint16_t *)row)[x];
        return (uint32_t)((v >> 11) * 255 / 31) << 16 | (uint32_t)(((v >> 5) & 63) * 255 / 63) << 8 |
               (uint32_t)((v & 31) * 255 / 31);
    }
    if (f == D3DFMT_X1R5G5B5 || f == D3DFMT_A1R5G5B5) {
        uint16_t v = ((const uint16_t *)row)[x];
        return (uint32_t)(((v >> 10) & 31) * 255 / 31) << 16 | (uint32_t)(((v >> 5) & 31) * 255 / 31) << 8 |
               (uint32_t)((v & 31) * 255 / 31);
    }
    return ((const uint32_t *)row)[x];
}
static int write_bmp(const char *name, const D3DLOCKED_RECT *lr, int w, int h, D3DFORMAT f)
{
    char tmp[MAX_PATH], path[MAX_PATH];
    lstrcpyA(tmp, g_dir);
    lstrcatA(tmp, "turbo_shot.tmp");
    lstrcpyA(path, g_dir);
    lstrcatA(path, name);
    HANDLE fh = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE)
        return 0;
    int stride = (w * 3 + 3) & ~3;
    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)stride * h);
    if (!buf) {
        CloseHandle(fh);
        return 0;
    }
    for (int y = 0; y < h; y++) {
        const uint8_t *src = (const uint8_t *)lr->pBits + (size_t)y * lr->Pitch;
        uint8_t *dst = buf + (size_t)(h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            uint32_t v = px(src, x, f);
            dst[x * 3] = (uint8_t)v;
            dst[x * 3 + 1] = (uint8_t)(v >> 8);
            dst[x * 3 + 2] = (uint8_t)(v >> 16);
        }
        for (int x = w * 3; x < stride; x++)
            dst[x] = 0;
    }
    BITMAPFILEHEADER bf = {0};
    BITMAPINFOHEADER bi = {0};
    bf.bfType = 0x4d42;
    bf.bfOffBits = sizeof bf + sizeof bi;
    bf.bfSize = bf.bfOffBits + (DWORD)stride * h;
    bi.biSize = sizeof bi;
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biSizeImage = (DWORD)stride * h;
    DWORD wr;
    WriteFile(fh, &bf, sizeof bf, &wr, NULL);
    WriteFile(fh, &bi, sizeof bi, &wr, NULL);
    WriteFile(fh, buf, (DWORD)stride * h, &wr, NULL);
    CloseHandle(fh);
    HeapFree(GetProcessHeap(), 0, buf);
    return MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}
static int capture(IDirect3DDevice9 *dev, const char *name)
{
    IDirect3DSurface9 *bb = NULL, *rt = NULL, *sys = NULL;
    D3DSURFACE_DESC d;
    int ok = 0;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)))
        return 0;
    IDirect3DSurface9_GetDesc(bb, &d);
    IDirect3DSurface9 *src = bb;
    if (d.MultiSampleType != D3DMULTISAMPLE_NONE) {
        if (FAILED(IDirect3DDevice9_CreateRenderTarget(dev, d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0,
                                                       FALSE, &rt, NULL)) ||
            FAILED(IDirect3DDevice9_StretchRect(dev, bb, NULL, rt, NULL, D3DTEXF_NONE)))
            goto done;
        src = rt;
    }
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM,
                                                             &sys, NULL)) ||
        FAILED(IDirect3DDevice9_GetRenderTargetData(dev, src, sys)))
        goto done;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
        ok = write_bmp(name, &lr, (int)d.Width, (int)d.Height, d.Format);
        IDirect3DSurface9_UnlockRect(sys);
    }
done:
    if (!ok)
        tlog("shot %s failed (back buffer %ux%u format %d, msaa %d)", name, d.Width, d.Height, (int)d.Format,
             (int)d.MultiSampleType);
    if (sys)
        IDirect3DSurface9_Release(sys);
    if (rt)
        IDirect3DSurface9_Release(rt);
    IDirect3DSurface9_Release(bb);
    return ok;
}
void shot_present(void *dev)
{
    LONG frame = g_frame_req;
    if (frame >= 0) {
        char name[48];
        wsprintfA(name, "turbo_shot_%ld.bmp", frame);
        InterlockedExchange(&g_frame_req, -1);
        if (capture((IDirect3DDevice9 *)dev, name))
            tlog("shot: logic frame %ld -> %s", frame, name);
    }
    if (g_flag_req) {
        capture((IDirect3DDevice9 *)dev, "turbo_shot.bmp");
        char flag[MAX_PATH];
        lstrcpyA(flag, g_dir);
        lstrcatA(flag, "turbo_shot.flag");
        DeleteFileA(flag);
        InterlockedExchange(&g_flag_req, 0);
    }
}
