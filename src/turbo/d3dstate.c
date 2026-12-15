#include "turbo.h"
#include "MinHook.h"
#include <stdio.h>
#include <emmintrin.h>
#include <string.h>

#define D3D_OK S_OK

enum {
    VT_RELEASE = 2, VT_RESET = 16, VT_SETTRANSFORM = 44, VT_SETRENDERSTATE = 57, VT_GETRENDERSTATE = 58,
    VT_CREATESB = 59, VT_BEGINSB = 60, VT_ENDSB = 61, VT_GETTEXTURE = 64, VT_SETTEXTURE = 65, VT_GETTSS = 66,
    VT_SETTSS = 67, VT_GETSAMPLER = 68, VT_SETSAMPLER = 69, VT_SETDECL = 87, VT_GETDECL = 88, VT_SETFVF = 89,
    VT_GETFVF = 90, VT_SETVS = 92, VT_GETVS = 93, VT_SETVSF = 94, VT_GETVSF = 95, VT_SETSTREAM = 100,
    VT_GETSTREAM = 101, VT_SETINDICES = 104, VT_GETINDICES = 105, VT_SETPS = 107, VT_GETPS = 108,
    VT_SETPSF = 109, VT_GETPSF = 110
};
enum { SB_APPLY = 5, D3DSBT_ALL = 1 };

enum { K_RS, K_SS, K_TSS, K_TEX, K_VSF, K_PSF, K_SHADER, K_DECL, K_STREAM, K_IB, K_XFORM, K_APPLY, K_RESET, K_N };
static const char *const kname[K_N] = {"rs", "samp", "tss", "tex", "vsconst", "psconst", "shader", "decl",
                                      "stream", "ib", "xform", "sb.apply", "reset"};
typedef struct {
    uint32_t calls, same, bad;
} Count;
static Count g_n[K_N];

#define NSAMP 21
static struct {
    DWORD rs[256];
    uint8_t rs_ok[256];
    DWORD ss[NSAMP][14];
    uint8_t ss_ok[NSAMP][14];
    DWORD tss[8][33];
    uint8_t tss_ok[8][33];
    void *tex[NSAMP];
    uint8_t tex_ok[NSAMP];
    float vsf[256][4];
    uint8_t vsf_ok[256];
    float psf[224][4];
    uint8_t psf_ok[224];
    void *vs, *ps, *decl;
    DWORD fvf;
    uint8_t vs_ok, ps_ok, decl_ok, fvf_ok;
    void *vb[16];
    UINT vb_off[16], vb_stride[16];
    uint8_t vb_ok[16];
    void *ib;
    uint8_t ib_ok;
} S;
static int g_recording;
static int g_mode;
static void **g_vt;

static void forget_all(void)
{
    memset(S.rs_ok, 0, sizeof S.rs_ok);
    memset(S.ss_ok, 0, sizeof S.ss_ok);
    memset(S.tss_ok, 0, sizeof S.tss_ok);
    memset(S.tex_ok, 0, sizeof S.tex_ok);
    memset(S.vsf_ok, 0, sizeof S.vsf_ok);
    memset(S.psf_ok, 0, sizeof S.psf_ok);
    S.vs_ok = S.ps_ok = S.decl_ok = S.fvf_ok = S.ib_ok = 0;
    memset(S.vb_ok, 0, sizeof S.vb_ok);
}

static int samp_index(DWORD s)
{
    if (s < 16)
        return (int)s;
    if (s >= 256 && s <= 260)
        return 16 + (int)(s - 256);
    return -1;
}

typedef HRESULT(WINAPI *Get1_t)(void *, DWORD, DWORD *);
typedef HRESULT(WINAPI *Get2_t)(void *, DWORD, DWORD, DWORD *);
typedef HRESULT(WINAPI *GetP_t)(void *, void **);
typedef HRESULT(WINAPI *GetPI_t)(void *, DWORD, void **);
typedef HRESULT(WINAPI *GetC_t)(void *, UINT, float *, UINT);
typedef HRESULT(WINAPI *GetS_t)(void *, UINT, void **, UINT *, UINT *);

static void release(void *p)
{
    if (p)
        ((ULONG(WINAPI *)(void *))(*(void ***)p)[VT_RELEASE])(p);
}

static int dev_ptr(void *d, int slot, void *want)
{
    void *p = NULL;
    if (FAILED(((GetP_t)g_vt[slot])(d, &p)))
        return 1;
    release(p);
    return p == want;
}

static void mismatch(int kind, unsigned a, unsigned b, unsigned want, unsigned have)
{
    if (g_n[kind].bad++ < 20)
        tlog("d3d state MISMATCH %s [%u][%u]: shadow %08x, device %08x", kname[kind], a, b, want, have);
}

static int chk_rs(void *d, DWORD st, DWORD v)
{
    DWORD h = v;
    ((Get1_t)g_vt[VT_GETRENDERSTATE])(d, st, &h);
    if (h != v)
        mismatch(K_RS, st, 0, v, h);
    return h == v;
}

static int chk_ss(void *d, DWORD s, DWORD t, DWORD v)
{
    DWORD h = v;
    ((Get2_t)g_vt[VT_GETSAMPLER])(d, s, t, &h);
    if (h != v)
        mismatch(K_SS, s, t, v, h);
    return h == v;
}

static int chk_tss(void *d, DWORD s, DWORD t, DWORD v)
{
    DWORD h = v;
    ((Get2_t)g_vt[VT_GETTSS])(d, s, t, &h);
    if (h != v)
        mismatch(K_TSS, s, t, v, h);
    return h == v;
}

static int chk_tex(void *d, DWORD s, void *t)
{
    void *p = NULL;
    if (FAILED(((GetPI_t)g_vt[VT_GETTEXTURE])(d, s, &p)))
        return 1;
    release(p);
    if (p != t)
        mismatch(K_TEX, s, 0, (unsigned)(uintptr_t)t, (unsigned)(uintptr_t)p);
    return p == t;
}

static int chk_ptr(void *d, int kind, int slot, void *want)
{
    int ok = dev_ptr(d, slot, want);
    if (!ok)
        mismatch(kind, (unsigned)slot, 0, (unsigned)(uintptr_t)want, 0);
    return ok;
}

static int chk_fvf(void *d, DWORD f)
{
    DWORD h = f;
    ((HRESULT(WINAPI *)(void *, DWORD *))g_vt[VT_GETFVF])(d, &h);
    if (h != f)
        mismatch(K_DECL, 0, 0, f, h);
    return h == f;
}

static int chk_stream(void *d, UINT n, void *vb, UINT off, UINT stride)
{
    void *p = NULL;
    UINT o = 0, s = 0;
    if (FAILED(((GetS_t)g_vt[VT_GETSTREAM])(d, n, &p, &o, &s)))
        return 1;
    release(p);
    int ok = p == vb && o == off && s == stride;
    if (!ok)
        mismatch(K_STREAM, n, 0, (unsigned)(uintptr_t)vb, (unsigned)(uintptr_t)p);
    return ok;
}

static int chk_consts(void *d, int kind, int slot, UINT start, const float *v, UINT count)
{
    float h[4 * 32];
    for (UINT r = 0; r < count; r += 32) {
        UINT n = count - r < 32 ? count - r : 32;
        if (FAILED(((GetC_t)g_vt[slot])(d, start + r, h, n)))
            return 1;
        if (memcmp(h, v + 4 * r, 16 * n) != 0) {
            mismatch(kind, start + r, n, 0, 0);
            return 0;
        }
    }
    return 1;
}

typedef HRESULT(WINAPI *RS_t)(void *, DWORD, DWORD);
typedef HRESULT(WINAPI *SS_t)(void *, DWORD, DWORD, DWORD);
typedef HRESULT(WINAPI *TEX_t)(void *, DWORD, void *);
typedef HRESULT(WINAPI *CF_t)(void *, UINT, const float *, UINT);
typedef HRESULT(WINAPI *PTR_t)(void *, void *);
typedef HRESULT(WINAPI *FVF_t)(void *, DWORD);
typedef HRESULT(WINAPI *STREAM_t)(void *, UINT, void *, UINT, UINT);
typedef HRESULT(WINAPI *XF_t)(void *, DWORD, const void *);
typedef HRESULT(WINAPI *RESET_t)(void *, void *);
typedef HRESULT(WINAPI *PRESENT_t)(void *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT(WINAPI *CREATESB_t)(void *, DWORD, void **);
typedef HRESULT(WINAPI *BEGINSB_t)(void *);
typedef HRESULT(WINAPI *ENDSB_t)(void *, void **);
typedef HRESULT(WINAPI *APPLY_t)(void *);

static RS_t o_rs;
static SS_t o_ss, o_tss;
static TEX_t o_tex;
static CF_t o_vsf, o_psf;
static PTR_t o_vs, o_ps, o_decl, o_ib;
static FVF_t o_fvf;
static STREAM_t o_stream;
static XF_t o_xf;
static RESET_t o_reset;
static PRESENT_t o_st_present;
static CREATESB_t o_createsb;
static BEGINSB_t o_beginsb;
static ENDSB_t o_endsb;
static APPLY_t o_apply;

#define SAME_OR_SET(kind, okv, cur, val, check)                                                             \
    do {                                                                                                     \
        g_n[kind].calls++;                                                                                   \
        if (g_recording)                                                                                     \
            break;                                                                                           \
        if ((okv) && (cur) == (val)) {                                                                       \
            g_n[kind].same++;                                                                                \
            if (g_mode == 2)                                                                                 \
                return D3D_OK;                                                                               \
            if (g_mode == 3)                                                                                 \
                (void)(check);                                                                               \
        }                                                                                                    \
        (okv) = 1;                                                                                           \
        (cur) = (val);                                                                                       \
    } while (0)

static HRESULT WINAPI h_rs(void *d, DWORD st, DWORD v)
{
    if (st < 256)
        SAME_OR_SET(K_RS, S.rs_ok[st], S.rs[st], v, chk_rs(d, st, v));
    return o_rs(d, st, v);
}

static HRESULT WINAPI h_ss(void *d, DWORD s, DWORD t, DWORD v)
{
    int i = samp_index(s);
    if (i >= 0 && t < 14)
        SAME_OR_SET(K_SS, S.ss_ok[i][t], S.ss[i][t], v, chk_ss(d, s, t, v));
    return o_ss(d, s, t, v);
}

static HRESULT WINAPI h_tss(void *d, DWORD s, DWORD t, DWORD v)
{
    if (s < 8 && t < 33)
        SAME_OR_SET(K_TSS, S.tss_ok[s][t], S.tss[s][t], v, chk_tss(d, s, t, v));
    return o_tss(d, s, t, v);
}

static HRESULT WINAPI h_tex(void *d, DWORD s, void *t)
{
    int i = samp_index(s);
    if (i >= 0)
        SAME_OR_SET(K_TEX, S.tex_ok[i], S.tex[i], t, chk_tex(d, s, t));
    return o_tex(d, s, t);
}

static HRESULT WINAPI h_vs(void *d, void *p)
{
    SAME_OR_SET(K_SHADER, S.vs_ok, S.vs, p, chk_ptr(d, K_SHADER, VT_GETVS, p));
    return o_vs(d, p);
}

static HRESULT WINAPI h_ps(void *d, void *p)
{
    SAME_OR_SET(K_SHADER, S.ps_ok, S.ps, p, chk_ptr(d, K_SHADER, VT_GETPS, p));
    return o_ps(d, p);
}

static HRESULT WINAPI h_decl(void *d, void *p)
{
    if (!g_recording)
        S.fvf_ok = 0;
    SAME_OR_SET(K_DECL, S.decl_ok, S.decl, p, chk_ptr(d, K_DECL, VT_GETDECL, p));
    return o_decl(d, p);
}

static HRESULT WINAPI h_fvf(void *d, DWORD f)
{
    if (!g_recording)
        S.decl_ok = 0;
    SAME_OR_SET(K_DECL, S.fvf_ok, S.fvf, f, chk_fvf(d, f));
    return o_fvf(d, f);
}

static HRESULT WINAPI h_ib(void *d, void *p)
{
    SAME_OR_SET(K_IB, S.ib_ok, S.ib, p, chk_ptr(d, K_IB, VT_GETINDICES, p));
    return o_ib(d, p);
}

static HRESULT WINAPI h_stream(void *d, UINT n, void *vb, UINT off, UINT stride)
{
    g_n[K_STREAM].calls++;
    if (n < 16 && !g_recording) {
        if (vb && S.vb_ok[n] && S.vb[n] == vb && S.vb_off[n] == off && S.vb_stride[n] == stride) {
            g_n[K_STREAM].same++;
            if (g_mode == 2)
                return D3D_OK;
            if (g_mode == 3)
                chk_stream(d, n, vb, off, stride);
        }
        S.vb_ok[n] = 1;
        S.vb[n] = vb;
        S.vb_off[n] = off;
        S.vb_stride[n] = stride;
    }
    return o_stream(d, n, vb, off, stride);
}

static volatile uint32_t g_vs_regs, g_vs_changed;
static struct {
    uint16_t start, count;
    uint32_t n;
} g_ranges[64];

static void range_seen(UINT start, UINT count)
{
    for (int i = 0; i < 64; i++) {
        if (g_ranges[i].n && (g_ranges[i].start != start || g_ranges[i].count != count))
            continue;
        g_ranges[i].start = (uint16_t)start;
        g_ranges[i].count = (uint16_t)count;
        g_ranges[i].n++;
        return;
    }
}

static int consts_same(float (*cache)[4], uint8_t *ok, UINT nreg, UINT start, const float *v, UINT count)
{
    if (!v || start + count > nreg)
        return -1;
    int same = 1;
    for (UINT r = 0; r < count; r++)
        if (!ok[start + r] || memcmp(cache[start + r], v + 4 * r, 16) != 0) {
            same = 0;
            if (cache == S.vsf)
                g_vs_changed++;
            else
                break;
        }
    if (!same) {
        memcpy(cache[start], v, 16 * count);
        memset(ok + start, 1, count);
    }
    return same;
}

static HRESULT WINAPI h_vsf(void *d, UINT start, const float *v, UINT count)
{
    g_n[K_VSF].calls++;
    g_vs_regs += count;
    range_seen(start, count);
    if (!g_recording && consts_same(S.vsf, S.vsf_ok, 256, start, v, count) > 0) {
        g_n[K_VSF].same++;
        if (g_mode == 2)
            return D3D_OK;
        if (g_mode == 3)
            chk_consts(d, K_VSF, VT_GETVSF, start, v, count);
    }
    return o_vsf(d, start, v, count);
}

#define CD_GAP 8
static volatile uint32_t g_cd_calls, g_cd_regs, g_cd_sent, g_cd_uploads, g_cd_bad;

static HRESULT WINAPI h_vsf_diff(void *d, UINT start, const float *v, UINT count)
{
    if (g_recording || !v || !count || start >= 256 || start + count > 256) {
        if (!g_recording && start < 256)
            memset(S.vsf_ok + start, 0, (start + count > 256 ? 256 : start + count) - start);
        return o_vsf(d, start, v, count);
    }
    g_cd_calls++;
    g_cd_regs += count;
    uint8_t dirty[256];
    UINT ndirty = 0;
    for (UINT i = 0; i < count; i++) {
        UINT reg = start + i;
        __m128i a = _mm_loadu_si128((const __m128i *)(v + 4 * i));
        __m128i b = _mm_loadu_si128((const __m128i *)S.vsf[reg]);
        dirty[i] = !S.vsf_ok[reg] || _mm_movemask_epi8(_mm_cmpeq_epi32(a, b)) != 0xFFFF;
        ndirty += dirty[i];
    }
    HRESULT hr = D3D_OK;
    for (UINT i = 0; ndirty && i < count;) {
        if (!dirty[i]) {
            i++;
            continue;
        }
        UINT a = i, b = i + 1, j = b;
        while (j < count && j - b < CD_GAP) {
            if (dirty[j])
                b = j + 1;
            j++;
        }
        HRESULT h = o_vsf(d, start + a, v + 4 * a, b - a);
        if (SUCCEEDED(h)) {
            memcpy(S.vsf[start + a], v + 4 * a, 16 * (b - a));
            memset(S.vsf_ok + start + a, 1, b - a);
        } else {
            memset(S.vsf_ok + start + a, 0, b - a);
            hr = h;
        }
        g_cd_sent += b - a;
        g_cd_uploads++;
        i = b;
    }
    if (g_cfg.const_diff >= 3) {
        float back[4 * 256];
        if (SUCCEEDED(((GetC_t)g_vt[VT_GETVSF])(d, start, back, count)))
            for (UINT r = 0; r < count; r++)
                if (memcmp(back + 4 * r, v + 4 * r, 16) != 0 && g_cd_bad++ < 20)
                    tlog("const diff MISMATCH c%u", start + r);
    }
    return hr;
}

static HRESULT WINAPI h_psf(void *d, UINT start, const float *v, UINT count)
{
    g_n[K_PSF].calls++;
    if (!g_recording && consts_same(S.psf, S.psf_ok, 224, start, v, count) > 0) {
        g_n[K_PSF].same++;
        if (g_mode == 2)
            return D3D_OK;
        if (g_mode == 3)
            chk_consts(d, K_PSF, VT_GETPSF, start, v, count);
    }
    return o_psf(d, start, v, count);
}

static HRESULT WINAPI h_xf(void *d, DWORD st, const void *m)
{
    g_n[K_XFORM].calls++;
    return o_xf(d, st, m);
}

static HRESULT WINAPI h_apply(void *sb)
{
    g_n[K_APPLY].calls++;
    HRESULT hr = o_apply(sb);
    forget_all();
    return hr;
}

static void hook_apply(void *sb)
{
    if (o_apply || !sb)
        return;
    void *fn = (*(void ***)sb)[SB_APPLY];
    if (hook_create((uintptr_t)fn, (void *)h_apply, (void **)&o_apply))
        MH_EnableHook(fn);
}

static HRESULT WINAPI h_createsb(void *d, DWORD type, void **out)
{
    HRESULT hr = o_createsb(d, type, out);
    if (SUCCEEDED(hr) && out)
        hook_apply(*out);
    return hr;
}

static HRESULT WINAPI h_beginsb(void *d)
{
    g_recording = 1;
    return o_beginsb(d);
}

static HRESULT WINAPI h_endsb(void *d, void **out)
{
    HRESULT hr = o_endsb(d, out);
    g_recording = 0;
    if (SUCCEEDED(hr) && out)
        hook_apply(*out);
    return hr;
}

static HRESULT WINAPI h_reset(void *d, void *pp)
{
    g_n[K_RESET].calls++;
    HRESULT hr = o_reset(d, pp);
    forget_all();
    g_recording = 0;
    return hr;
}

void d3dstate_present(void)
{
    if (g_vt)
        forget_all();
}

static HRESULT WINAPI h_st_present(void *d, const RECT *a, const RECT *b, HWND w, const RGNDATA *r)
{
    forget_all();
    HRESULT hr = o_st_present(d, a, b, w, r);
    forget_all();
    return hr;
}

static int d3d9_is_wrapper(void)
{
    char dll[MAX_PATH], sys[MAX_PATH];
    HMODULE m = GetModuleHandleA("d3d9.dll");
    if (!m || !GetModuleFileNameA(m, dll, MAX_PATH))
        return 0;
    char *a = strrchr(dll, '\\');
    if (!a)
        return 0;
    *a = 0;
    tlog("d3d9.dll from %s", dll);
    UINT n = GetSystemWow64DirectoryA(sys, MAX_PATH);
    if (n && n < MAX_PATH && !lstrcmpiA(dll, sys))
        return 0;
    n = GetSystemDirectoryA(sys, MAX_PATH);
    return !(n && n < MAX_PATH && !lstrcmpiA(dll, sys));
}

void d3dstate_install(void *dev)
{
    void **vt = *(void ***)dev;
    g_vt = vt;
    g_mode = g_cfg.d3d_state;
    if (g_cfg.const_diff == 1 && d3d9_is_wrapper()) {
        tlog("const diff: d3d9.dll is a wrapper - off (ConstDiff=2 forces it)");
        g_cfg.const_diff = 0;
        if (!g_mode)
            return;
    }
    void *sb = NULL;
    if (SUCCEEDED(((CREATESB_t)vt[VT_CREATESB])(dev, D3DSBT_ALL, &sb)) && sb) {
        hook_apply(sb);
        release(sb);
    }
    if (!o_apply) {
        tlog("d3d state: IDirect3DStateBlock9::Apply not hooked - disabled");
        return;
    }
    struct {
        int slot;
        void *det;
        void **orig;
    } h[] = {
        {VT_RESET, (void *)h_reset, (void **)&o_reset},
        {VT_SETTRANSFORM, (void *)h_xf, (void **)&o_xf},
        {VT_SETRENDERSTATE, (void *)h_rs, (void **)&o_rs},
        {VT_CREATESB, (void *)h_createsb, (void **)&o_createsb},
        {VT_BEGINSB, (void *)h_beginsb, (void **)&o_beginsb},
        {VT_ENDSB, (void *)h_endsb, (void **)&o_endsb},
        {VT_SETTEXTURE, (void *)h_tex, (void **)&o_tex},
        {VT_SETTSS, (void *)h_tss, (void **)&o_tss},
        {VT_SETSAMPLER, (void *)h_ss, (void **)&o_ss},
        {VT_SETDECL, (void *)h_decl, (void **)&o_decl},
        {VT_SETFVF, (void *)h_fvf, (void **)&o_fvf},
        {VT_SETVS, (void *)h_vs, (void **)&o_vs},
        {VT_SETVSF, (void *)h_vsf, (void **)&o_vsf},
        {VT_SETSTREAM, (void *)h_stream, (void **)&o_stream},
        {VT_SETINDICES, (void *)h_ib, (void **)&o_ib},
        {VT_SETPS, (void *)h_ps, (void **)&o_ps},
        {VT_SETPSF, (void *)h_psf, (void **)&o_psf},
    };
    if (g_cfg.const_diff)
        h[12].det = (void *)h_vsf_diff;
    if (!g_cfg.d3d_hooks && hook_create((uintptr_t)vt[17], (void *)h_st_present, (void **)&o_st_present))
        MH_EnableHook(vt[17]);
    int ok = 0, want = 0;
    for (unsigned i = 0; i < sizeof h / sizeof h[0]; i++) {
        int slot = h[i].slot;
        if (!g_mode && slot != VT_SETVSF && slot != VT_RESET && slot != VT_CREATESB && slot != VT_BEGINSB &&
            slot != VT_ENDSB)
            continue;
        want++;
        if (hook_create((uintptr_t)vt[slot], h[i].det, h[i].orig) && MH_EnableHook(vt[slot]) == MH_OK)
            ok++;
    }
    tlog("d3d state: %d/%d device methods hooked, mode %d (%s)%s", ok, want, g_mode,
         g_mode == 2 ? "redundant calls dropped" : g_mode == 3 ? "verify against the device" : "statistics",
         g_cfg.const_diff ? ", vertex shader constants sent as changed runs" : "");
}

void constdiff_report(int frames)
{
    static uint32_t lc, lr, ls, lu, lb;
    uint32_t c = g_cd_calls - lc, r = g_cd_regs - lr, s = g_cd_sent - ls, u = g_cd_uploads - lu, b = g_cd_bad - lb;
    lc += c;
    lr += r;
    ls += s;
    lu += u;
    lb += b;
    if (c && frames > 0)
        tlog("const diff: %.0f calls/frame, %.0f registers -> %.0f sent in %.0f uploads%s", (double)c / frames,
             (double)r / frames, (double)s / frames, (double)u / frames, b ? " MISMATCH" : "");
}

void d3dstate_report(int frames)
{
    static Count last[K_N];
    if (frames <= 0)
        return;
    char buf[640];
    int n = 0;
    for (int k = 0; k < K_N; k++) {
        uint32_t c = g_n[k].calls - last[k].calls, s = g_n[k].same - last[k].same, b = g_n[k].bad - last[k].bad;
        last[k].calls += c;
        last[k].same += s;
        last[k].bad += b;
        if (c)
            n += snprintf(buf + n, sizeof buf - n, " %s %.0f(%.0f%%)%s", kname[k], (double)c / frames,
                          100.0 * s / c, b ? " BAD" : "");
        if (b)
            n += snprintf(buf + n, sizeof buf - n, "=%u", b);
    }
    tlog("d3d calls/frame (same value %%):%s", buf);
    static uint32_t lr, lc;
    uint32_t r = g_vs_regs - lr, c = g_vs_changed - lc;
    lr += r;
    lc += c;
    n = 0;
    for (int i = 0; i < 64 && g_ranges[i].n; i++)
        if (g_ranges[i].n > (uint32_t)frames)
            n += snprintf(buf + n, sizeof buf - n, " c%u+%u:%.0f", g_ranges[i].start, g_ranges[i].count,
                          (double)g_ranges[i].n / frames);
    memset(g_ranges, 0, sizeof g_ranges);
    tlog("vs constants: %.0f registers/frame, %.0f changed; ranges/frame:%s", (double)r / frames,
         (double)c / frames, buf);
}
