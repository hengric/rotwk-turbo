#include "turbo.h"
#include "MinHook.h"
#include <emmintrin.h>
#include <string.h>
#include <stdio.h>

#define NOINL __attribute__((noinline))
#define D3D_OK 0
#define E_CALL ((HRESULT)0x8876086cL)
#define E_NOTFOUND ((HRESULT)0x88760866L)
#define LOCK_READONLY 0x10
#define LOCK_NOOVERWRITE 0x1000
#define LOCK_DISCARD 0x2000
#define USAGE_DYNAMIC 0x200
#define CREATE_MULTITHREADED 0x4
#define VA_RELEASE_DEVICE 0x00521140u

typedef struct { DWORD X, Y, Width, Height; float MinZ, MaxZ; } Viewport;
typedef struct { DWORD Format, Type, Usage, Pool, MSType, MSQuality, Width, Height; } SurfDesc;
typedef struct { DWORD Format, Type, Usage, Pool, Size, FVF; } BufDesc;
typedef struct { const char *Name; UINT Passes, Annotations; } TechDesc;
typedef ULONG(WINAPI *Ref_t)(void *);

static inline DWORD tid_now(void)
{
    DWORD t;
    __asm__ volatile("movl %%fs:0x24, %0" : "=r"(t));
    return t;
}

enum { T_DEV, T_VB, T_IB, T_TEX, T_CUBE, T_VOLTEX, T_SURF, T_VOL, T_SB, T_QUERY, T_SC, T_FX, T_N };
static const char *const TNAME[T_N] = {"dev", "vb", "ib", "tex", "cube", "voltex", "surf", "vol", "sb", "query",
                                       "sc", "fx"};
static const int NSLOT[T_N] = {119, 14, 14, 22, 22, 22, 17, 11, 6, 8, 10, 79};

static volatile int g_on;
static int g_armed, g_verify;
static DWORD g_tid;
static void *g_dev;
static void *volatile g_mtdev;
static void **g_fxvt;
static volatile int g_fx_other;
static void *g_dorig[119], *g_forig[79];
static volatile const char *g_off_req;
static int g_nlocked;

static uintptr_t g_rt_lo, g_rt_size;
static int g_in_rt;

#define FROM_RT(ret) ((uintptr_t)(ret) - g_rt_lo < g_rt_size)
#define ON_MAIN() (g_on && !g_in_rt && tid_now() == g_tid && !FROM_RT(__builtin_return_address(0)))
#define RT_REENTRY() (g_on && tid_now() == g_tid)
#define INL static inline __attribute__((always_inline))

enum { R_THUNK, R_LOCK, R_PDESC, R_PASSES, R_TECH, R_GET, R_PRESENT, R_RESET, R_ARG, R_FXREL, R_SB, R_VERIFY,
       R_OFF, R_N };
static const char *const RNAME[R_N] = {"method", "lock", "pdesc", "passes", "tech", "get", "present", "reset",
                                       "arg", "fxrel", "sblock", "verify", "off"};
static uint32_t g_nsync[R_N], g_ncmd, g_nfilt, g_nup, g_npin, g_nwake, g_nfull, g_nover;
static uint64_t g_bytes, g_upbytes, g_canbytes, g_sync_ticks;
static volatile uint64_t g_work_ticks;
static volatile uint32_t g_nfail, g_fail_id, g_bad_passes, g_bad_pdesc, g_bad_get, g_bad_stream;
static volatile HRESULT g_fail_hr;

static inline void ok_(HRESULT hr, uint32_t id)
{
    if (hr < 0) {
        g_nfail++;
        g_fail_id = id;
        g_fail_hr = hr;
    }
}

typedef BOOL(WINAPI *WaitAddr_t)(volatile void *, void *, SIZE_T, DWORD);
typedef void(WINAPI *WakeAddr_t)(void *);
static WaitAddr_t p_wait;
static WakeAddr_t p_wake;
static HANDLE g_ev_work, g_ev_main;
static volatile LONG g_wsleep, g_mwait;
static uint64_t g_spin_ticks, g_stuck_ticks, g_exit_ticks;
static volatile LONG g_exiting;

typedef uint8_t *(*Exec)(uint8_t *);
#define RING_BYTES (4u << 20)
#define PUB_BYTES 8192u
#define GAP 64u
static uint8_t *g_ring, *g_rend;
static uint8_t *g_w, *g_wlim, *g_wpub;
static uint8_t *volatile g_pub;
static uint8_t *volatile g_rd;
static volatile LONG g_quit;

#define DATA_BYTES (16u << 20)
#define GUARD_BYTES (4u << 20)
#define DQ_N 8192u
typedef struct { uint8_t *start, *end; volatile uint32_t done; } DBlk;
static DBlk g_dq[DQ_N];
static uint32_t g_dq_w;
static volatile uint32_t g_dq_pub, g_dq_rel;
static uint8_t *g_data, *g_dend, *g_dw;
static uint8_t *volatile g_drel;
static volatile uintptr_t g_guard_top, g_guard_eip;
static volatile LONG g_guard_hits;

static void wake_worker(void)
{
    g_nwake++;
    if (p_wake)
        p_wake((void *)&g_pub);
    else
        SetEvent(g_ev_work);
}

static void q_publish(void)
{
    g_wpub = g_w;
    g_dq_pub = g_dq_w;
    InterlockedExchangePointer((void *volatile *)&g_pub, g_w);
    if (g_wsleep)
        wake_worker();
}

static void dt_dump_stuck(void);
static volatile int g_sync_why = -1, g_sync_idx = -1;
static HANDLE g_worker;

static int worker_gone(void)
{
    return g_worker && WaitForSingleObject(g_worker, 0) == WAIT_OBJECT_0;
}

static NOINL void dt_abandon(const char *why)
{
    g_on = 0;
    InterlockedExchange(&g_quit, 1);
    InterlockedExchangePointer((void *volatile *)&g_rd, g_w);
    tlog("d3d thread: off - the queue dropped (%s)", why);
}

static NOINL void wait_rd(uint8_t *from, uint8_t *want)
{
    uint64_t t0 = qpc(), spin_end = t0 + g_spin_ticks;
    static int stuck_logged;
    for (;;) {
        uint8_t *cur = g_rd;
        if (want ? cur == want : cur != from)
            return;
        if (qpc() < spin_end) {
            for (int k = 0; k < 16; k++)
                _mm_pause();
            continue;
        }
        InterlockedExchange(&g_mwait, 1);
        if (g_rd == cur) {
            if (p_wait)
                p_wait((volatile void *)&g_rd, &cur, sizeof cur, 5);
            else
                WaitForSingleObject(g_ev_main, 5);
        }
        InterlockedExchange(&g_mwait, 0);
        if (g_rd != cur)
            continue;
#ifndef TURBO_TEST_NO_EXIT_FIX
        if (worker_gone()) {
            dt_abandon("the worker thread has ended");
            return;
        }
        if (g_exiting && qpc() - t0 > g_exit_ticks) {
            dt_abandon("the process exits, the worker did not finish in time");
            return;
        }
#endif
        if (!stuck_logged && qpc() - t0 > g_stuck_ticks) {
            stuck_logged = 1;
            tlog("d3d thread: waiting for the worker for 5 s (at %p, want %p)", (void *)g_rd, (void *)want);
            dt_dump_stuck();
        }
    }
}

static uint8_t *x_wrap(uint8_t *c)
{
    (void)c;
    return g_ring;
}

static NOINL uint8_t *ring_room(uint32_t n)
{
    for (;;) {
        uint8_t *rd = g_rd, *w = g_w;
        if (w >= rd) {
            if ((uint32_t)(g_rend - w) >= n + 4) {
                g_wlim = g_rend - 4;
                return w;
            }
            if ((uint32_t)(rd - g_ring) > n + GAP) {
                *(Exec *)w = x_wrap;
                g_wlim = rd - GAP;
                return g_ring;
            }
        } else if ((uint32_t)(rd - w) > n + GAP) {
            g_wlim = rd - GAP;
            return w;
        }
        g_nfull++;
        q_publish();
        wait_rd(rd, NULL);
    }
}

static inline void *q_alloc(uint32_t n)
{
    uint8_t *p = g_w;
    if ((uint32_t)(g_wlim - p) < n)
        p = ring_room(n);
    g_w = p + n;
    g_ncmd++;
    g_bytes += n;
    return p;
}

static inline void q_end(void)
{
    if ((uint32_t)(g_w - g_wpub) >= PUB_BYTES)
        q_publish();
}

static NOINL void q_sync(int why)
{
    g_nsync[why]++;
    g_sync_why = why;
    uint8_t *want = g_w;
    q_publish();
    if (g_rd != want) {
        uint64_t t = qpc();
        wait_rd(NULL, want);
        g_sync_ticks += qpc() - t;
    }
}

static void data_release(void)
{
    uint32_t n = g_dq_rel, lim = g_dq_pub;
    if (n == lim)
        return;
    while (n != lim && g_dq[n & (DQ_N - 1)].done)
        n++;

    g_drel = n != lim ? g_dq[n & (DQ_N - 1)].start : g_dq[(n - 1) & (DQ_N - 1)].end;
    g_dq_rel = n;
}

static uint8_t *data_alloc(uint32_t len, uint32_t *slot)
{
    uint32_t need = (len + 15) & ~15u;
    if (need > DATA_BYTES / 4)
        return NULL;
    for (;;) {
        uint8_t *rel = g_drel, *w = g_dw, *rd = g_rd;
        if (g_dq_w - g_dq_rel < DQ_N) {
            if (w >= rel) {
                if ((uint32_t)(g_dend - w) >= need + 16)
                    break;
                if ((uint32_t)(rel - g_data) > need + 16) {
                    g_dw = g_data;
                    continue;
                }
            } else if ((uint32_t)(rel - w) > need + 16)
                break;
        }
        if (g_drel != rel)
            continue;
        if (rd == g_w && g_pub == g_w)
            return NULL;
        q_publish();
        wait_rd(rd, NULL);
    }
    DBlk *b = &g_dq[g_dq_w & (DQ_N - 1)];
    b->start = g_dw;
    b->end = g_dw + need;
    b->done = 0;
    *slot = g_dq_w++;
    g_dw += need;
    return b->start;
}

static LONG CALLBACK dt_guard(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2 || !g_dend)
        return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t a = er->ExceptionInformation[1];
    if (a - (uintptr_t)g_dend >= GUARD_BYTES ||
        !VirtualAlloc((void *)(a & ~(uintptr_t)4095), 4096, MEM_COMMIT, PAGE_READWRITE))
        return EXCEPTION_CONTINUE_SEARCH;
    if (a + 1 > g_guard_top)
        g_guard_top = a + 1;
    g_guard_eip = ep->ContextRecord->Eip;
    InterlockedIncrement(&g_guard_hits);
    if (!g_off_req)
        g_off_req = "the engine wrote past the end of the data arena";
    return EXCEPTION_CONTINUE_EXECUTION;
}

static uint16_t g_fcw = 0xffff;
static uint32_t g_fmx = 0xffffffff;
typedef struct { Exec fn; uint32_t cw, mx; } CFpu;

static uint8_t *x_fpu(uint8_t *p)
{
    CFpu *c = (CFpu *)p;
    uint16_t cw = (uint16_t)c->cw;
    __asm__ volatile("fldcw %0" : : "m"(cw));
    _mm_setcsr(c->mx);
    return p + sizeof *c;
}

static NOINL void fpu_rec(uint16_t cw, uint32_t mx)
{
    g_fcw = cw;
    g_fmx = mx;
    CFpu *c = q_alloc(sizeof *c);
    c->fn = x_fpu;
    c->cw = cw;
    c->mx = mx;
}

static inline void fpu_track(void)
{
    uint16_t cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    uint32_t mx = _mm_getcsr() & ~0x3fu;
    if (cw != g_fcw || mx != g_fmx)
        fpu_rec(cw, mx);
}

#define PIN_BITS 13
#define PIN_N (1u << PIN_BITS)
#define PIN_MAX (PIN_N / 2)
static struct { void *p; uint32_t ep; } g_pin[PIN_N];
static uint32_t g_ep = 1, g_pn;
static void *g_plist[PIN_MAX];
typedef struct { Exec fn; uint32_t n; void *o[]; } CUnpin;

static uint8_t *x_unpin(uint8_t *p)
{
    CUnpin *c = (CUnpin *)p;
    for (uint32_t i = 0; i < c->n; i++)
        ((Ref_t)(*(void ***)c->o[i])[2])(c->o[i]);
    return p + sizeof *c + 4 * c->n;
}

static NOINL void pin_flush(void)
{
    CUnpin *c = q_alloc(sizeof *c + 4 * g_pn);
    c->fn = x_unpin;
    c->n = g_pn;
    memcpy(c->o, g_plist, 4 * g_pn);
    g_pn = 0;
    g_ep++;
    q_end();
}

static void pin_release_now(void)
{
    for (uint32_t i = 0; i < g_pn; i++)
        ((Ref_t)(*(void ***)g_plist[i])[2])(g_plist[i]);
    g_pn = 0;
    g_ep++;
}

static inline void pin(void *o)
{
    if (!o)
        return;
    uint32_t h = ((uint32_t)(uintptr_t)o * 2654435761u) >> (32 - PIN_BITS);
    while (g_pin[h].ep == g_ep) {
        if (g_pin[h].p == o)
            return;
        h = (h + 1) & (PIN_N - 1);
    }
    g_pin[h].p = o;
    g_pin[h].ep = g_ep;
    ((Ref_t)(*(void ***)o)[1])(o);
    g_plist[g_pn++] = o;
    g_npin++;
    if (g_pn >= PIN_MAX)
        pin_flush();
}

typedef struct { void **vt; int type; void *orig[119], *hook[119]; } Vt;
#define VT_MAX 64
static Vt g_vts[VT_MAX];
static volatile LONG g_nvts;
static CRITICAL_SECTION g_vtcs;

static Vt *vt_find(void **vt)
{
    int n = g_nvts;
    for (int i = 0; i < n; i++)
        if (g_vts[i].vt == vt)
            return &g_vts[i];
    return NULL;
}

static void *vt_orig(void *o, int slot)
{
    void **vt = *(void ***)o;
    Vt *v = vt_find(vt);
    return v ? v->orig[slot] : vt[slot];
}

typedef struct { void *orig; uint32_t n; uint8_t type, slot; } SyncEnt;
#define SYNC_MAX 2048
static SyncEnt g_se[SYNC_MAX];
static int g_nse;
static uint8_t *g_thunks;
void dt_sync_entry(void);

uintptr_t __cdecl dt_sync_c(uint32_t i, uintptr_t ret)
{
    SyncEnt *e = &g_se[i];
    if (g_on && !g_in_rt && tid_now() == g_tid && !FROM_RT(ret)) {
        e->n++;
        g_sync_idx = (int)i;
        q_sync(R_THUNK);
        g_sync_idx = -1;
    }
    return (uintptr_t)e->orig;
}

__asm__(".intel_syntax noprefix\n"
        ".globl _dt_sync_entry\n"
        "_dt_sync_entry:\n"
        "  push eax\n"
        "  push ecx\n"
        "  push edx\n"
        "  push dword ptr [esp+16]\n"
        "  push dword ptr [esp+16]\n"
        "  call _dt_sync_c\n"
        "  add esp, 8\n"
        "  mov [esp+12], eax\n"
        "  pop edx\n"
        "  pop ecx\n"
        "  pop eax\n"
        "  ret\n"
        ".att_syntax\n");

static void *sync_thunk(void *orig, int type, int slot)
{
    if (g_nse >= SYNC_MAX)
        return NULL;
    int i = g_nse++;
    g_se[i].orig = orig;
    g_se[i].type = (uint8_t)type;
    g_se[i].slot = (uint8_t)slot;
    uint8_t *t = g_thunks + 16 * i;
    t[0] = 0x68;
    *(uint32_t *)(t + 1) = (uint32_t)i;
    t[5] = 0xe9;
    *(int32_t *)(t + 6) = (int32_t)((uintptr_t)dt_sync_entry - (uintptr_t)(t + 10));
    return t;
}

static void *const *const HOOKS[T_N];
#define S_ ((void *)1)

static int vt_patch(void **vt, int type)
{
    EnterCriticalSection(&g_vtcs);
    Vt *v = vt_find(vt);
    int ok = v != NULL;
    if (!v && g_nvts < VT_MAX) {
        v = &g_vts[g_nvts];
        v->vt = vt;
        v->type = type;
        int n = NSLOT[type];
        memcpy(v->orig, vt, sizeof(void *) * n);
        InterlockedIncrement(&g_nvts);
        DWORD old;
        if (VirtualProtect(vt, sizeof(void *) * n, PAGE_EXECUTE_READWRITE, &old)) {
            for (int s = 0; s < n; s++) {
                void *h = HOOKS[type][s];
                if (h == S_)
                    h = sync_thunk(v->orig[s], type, s);
                v->hook[s] = h;
                if (h)
                    InterlockedExchangePointer(&vt[s], h);
            }
            VirtualProtect(vt, sizeof(void *) * n, old, &old);
            ok = 1;
            tlog("d3d thread: %s vtable %p patched", TNAME[type], (void *)vt);
        } else
            tlog("d3d thread: %s vtable %p not writable", TNAME[type], (void *)vt);
    }
    LeaveCriticalSection(&g_vtcs);
    return ok;
}

static inline void seen(void *o, int type)
{
    if (o && !vt_find(*(void ***)o))
        vt_patch(*(void ***)o, type);
}

static void release(void *o)
{
    if (o)
        ((Ref_t)(*(void ***)o)[2])(o);
}

static struct { void *vb; UINT off, st; int ok; } g_ss[16];
static void *g_ibs;
static int g_ib_ok, g_sbrec;
static void *g_rt[4], *g_ds;
static int g_rt_ok;
static Viewport g_vp;
static RECT g_sc;
static int g_vp_ok, g_sc_ok;

static void shadows_lost(void)
{
    for (int i = 0; i < 16; i++)
        g_ss[i].ok = 0;
    g_ib_ok = g_vp_ok = g_sc_ok = 0;
}

static void shadows_unknown(void)
{
    shadows_lost();
    g_rt_ok = 0;
}

static void rt_refresh(void)
{
    typedef HRESULT(WINAPI *G1)(void *, DWORD, void **);
    typedef HRESULT(WINAPI *G0)(void *, void **);
    for (int i = 0; i < 4; i++) {
        void *s = NULL;
        g_rt[i] = NULL;
        if (((G1)g_dorig[38])(g_dev, i, &s) == D3D_OK && s) {
            seen(s, T_SURF);
            release(s);
            g_rt[i] = s;
        }
    }
    void *s = NULL;
    g_ds = NULL;
    if (((G0)g_dorig[40])(g_dev, &s) == D3D_OK && s) {
        seen(s, T_SURF);
        release(s);
        g_ds = s;
    }
    g_rt_ok = 1;
}

static void shadows_init(void)
{
    rt_refresh();
    shadows_lost();
    g_vp_ok = ((HRESULT(WINAPI *)(void *, Viewport *))g_dorig[48])(g_dev, &g_vp) == D3D_OK;
    g_sc_ok = ((HRESULT(WINAPI *)(void *, RECT *))g_dorig[76])(g_dev, &g_sc) == D3D_OK;
    g_sbrec = 0;
}

static void dt_off_now(const char *why)
{
    if (!g_on)
        return;
    q_sync(R_OFF);
    pin_release_now();
    g_on = 0;
    tlog("d3d thread: off (%s)", why);
    if (g_guard_hits)
        tlog("d3d thread: %ld faults in the guard after the data arena %p..%p: written up to %lu bytes past its end "
             "(eip %08lx) - into the guard, not into the game's memory", (long)g_guard_hits, (void *)g_data,
             (void *)g_dend, (unsigned long)(g_guard_top - (uintptr_t)g_dend), (unsigned long)g_guard_eip);
}

static void dt_off_req(const char *why)
{
    if (!g_off_req)
        g_off_req = why;
}

static int vt_intact(void)
{
    int n = g_nvts;
    for (int i = 0; i < n; i++) {
        Vt *v = &g_vts[i];
        for (int s = 0; s < NSLOT[v->type]; s++)
            if (v->hook[s] && v->vt[s] != v->hook[s]) {
                tlog("d3d thread: %s vtable %p slot %d was rewritten (%p)", TNAME[v->type], (void *)v->vt, s,
                     v->vt[s]);
                return 0;
            }
    }
    return 1;
}

typedef struct { Exec fn; uint32_t slot; DWORD a[6]; } CD;
typedef HRESULT(WINAPI *D0)(void *);
typedef HRESULT(WINAPI *D1)(void *, DWORD);
typedef HRESULT(WINAPI *D2)(void *, DWORD, DWORD);
typedef HRESULT(WINAPI *D3)(void *, DWORD, DWORD, DWORD);
typedef HRESULT(WINAPI *D4)(void *, DWORD, DWORD, DWORD, DWORD);
typedef HRESULT(WINAPI *D6)(void *, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);

static uint8_t *x_d0(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D0)g_dorig[c->slot])(g_dev), c->slot);
    return p + 8;
}
static uint8_t *x_d1(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D1)g_dorig[c->slot])(g_dev, c->a[0]), c->slot);
    return p + 12;
}
static uint8_t *x_d2(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D2)g_dorig[c->slot])(g_dev, c->a[0], c->a[1]), c->slot);
    return p + 16;
}
static uint8_t *x_d3(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D3)g_dorig[c->slot])(g_dev, c->a[0], c->a[1], c->a[2]), c->slot);
    return p + 20;
}
static uint8_t *x_d4(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D4)g_dorig[c->slot])(g_dev, c->a[0], c->a[1], c->a[2], c->a[3]), c->slot);
    return p + 24;
}
static uint8_t *x_d6(uint8_t *p)
{
    CD *c = (CD *)p;
    ok_(((D6)g_dorig[c->slot])(g_dev, c->a[0], c->a[1], c->a[2], c->a[3], c->a[4], c->a[5]), c->slot);
    return p + 32;
}

static inline void rd0(uint32_t s)
{
    CD *c = q_alloc(8);
    c->fn = x_d0;
    c->slot = s;
    q_end();
}
static inline void rd1(uint32_t s, DWORD a)
{
    CD *c = q_alloc(12);
    c->fn = x_d1;
    c->slot = s;
    c->a[0] = a;
    q_end();
}
static inline void rd2(uint32_t s, DWORD a, DWORD b)
{
    CD *c = q_alloc(16);
    c->fn = x_d2;
    c->slot = s;
    c->a[0] = a;
    c->a[1] = b;
    q_end();
}
static inline void rd3(uint32_t s, DWORD a, DWORD b, DWORD d)
{
    CD *c = q_alloc(20);
    c->fn = x_d3;
    c->slot = s;
    c->a[0] = a;
    c->a[1] = b;
    c->a[2] = d;
    q_end();
}
static inline void rd4(uint32_t s, DWORD a, DWORD b, DWORD d, DWORD e)
{
    CD *c = q_alloc(24);
    c->fn = x_d4;
    c->slot = s;
    c->a[0] = a;
    c->a[1] = b;
    c->a[2] = d;
    c->a[3] = e;
    q_end();
}

typedef struct { Exec fn; uint32_t slot; DWORD a; uint32_t n; uint32_t d[]; } CDp;
static uint8_t *x_dp0(uint8_t *p)
{
    CDp *c = (CDp *)p;
    ok_(((HRESULT(WINAPI *)(void *, const void *))g_dorig[c->slot])(g_dev, c->d), c->slot);
    return p + sizeof *c + c->n;
}
static uint8_t *x_dp1(uint8_t *p)
{
    CDp *c = (CDp *)p;
    ok_(((HRESULT(WINAPI *)(void *, DWORD, const void *))g_dorig[c->slot])(g_dev, c->a, c->d), c->slot);
    return p + sizeof *c + c->n;
}
static inline void rdp(Exec fn, uint32_t s, DWORD a, const void *src, uint32_t n)
{
    CDp *c = q_alloc(sizeof *c + n);
    c->fn = fn;
    c->slot = s;
    c->a = a;
    c->n = n;
    memcpy(c->d, src, n);
    q_end();
}

typedef struct { Exec fn; uint32_t slot, start, count, n; uint32_t d[]; } CDc;
static uint8_t *x_dc(uint8_t *p)
{
    CDc *c = (CDc *)p;
    ok_(((HRESULT(WINAPI *)(void *, UINT, const void *, UINT))g_dorig[c->slot])(g_dev, c->start, c->d, c->count),
        c->slot);
    return p + sizeof *c + c->n;
}

INL HRESULT consts(void *d, uint32_t slot, UINT start, const void *v, UINT count, uint32_t esize)
{
    typedef HRESULT(WINAPI *F)(void *, UINT, const void *, UINT);
    if (!ON_MAIN())
        return ((F)g_dorig[slot])(d, start, v, count);
    uint32_t n = esize * count;
    if (!v || n > 65536) {
        q_sync(R_ARG);
        return ((F)g_dorig[slot])(d, start, v, count);
    }
    CDc *c = q_alloc(sizeof *c + n);
    c->fn = x_dc;
    c->slot = slot;
    c->start = start;
    c->count = count;
    c->n = n;
    memcpy(c->d, v, n);
    q_end();
    return D3D_OK;
}

static HRESULT WINAPI h_vsf(void *d, UINT s, const void *v, UINT n) { return consts(d, 94, s, v, n, 16); }
static HRESULT WINAPI h_vsi(void *d, UINT s, const void *v, UINT n) { return consts(d, 96, s, v, n, 16); }
static HRESULT WINAPI h_vsb(void *d, UINT s, const void *v, UINT n) { return consts(d, 98, s, v, n, 4); }
static HRESULT WINAPI h_psf(void *d, UINT s, const void *v, UINT n) { return consts(d, 109, s, v, n, 16); }
static HRESULT WINAPI h_psi(void *d, UINT s, const void *v, UINT n) { return consts(d, 111, s, v, n, 16); }
static HRESULT WINAPI h_psb(void *d, UINT s, const void *v, UINT n) { return consts(d, 113, s, v, n, 4); }

#define DPASS0(slot) if (!ON_MAIN()) return ((D0)g_dorig[slot])(d)
#define DPASS1(slot, a) if (!ON_MAIN()) return ((D1)g_dorig[slot])(d, (DWORD)(a))
#define DPASS2(slot, a, b) if (!ON_MAIN()) return ((D2)g_dorig[slot])(d, (DWORD)(a), (DWORD)(b))
#define DPASS3(slot, a, b, c) if (!ON_MAIN()) return ((D3)g_dorig[slot])(d, (DWORD)(a), (DWORD)(b), (DWORD)(c))

static HRESULT WINAPI h_beginscene(void *d)
{
    DPASS0(41);
    rd0(41);
    return D3D_OK;
}
static HRESULT WINAPI h_endscene(void *d)
{
    DPASS0(42);
    rd0(42);
    return D3D_OK;
}
static HRESULT WINAPI h_rs(void *d, DWORD s, DWORD v)
{
    DPASS2(57, s, v);
    rd2(57, s, v);
    return D3D_OK;
}
static HRESULT WINAPI h_tss(void *d, DWORD st, DWORD t, DWORD v)
{
    DPASS3(67, st, t, v);
    rd3(67, st, t, v);
    return D3D_OK;
}
static HRESULT WINAPI h_ss(void *d, DWORD st, DWORD t, DWORD v)
{
    DPASS3(69, st, t, v);
    rd3(69, st, t, v);
    return D3D_OK;
}
static HRESULT WINAPI h_tex(void *d, DWORD st, void *t)
{
    DPASS2(65, st, t);
    pin(t);
    rd2(65, st, (DWORD)(uintptr_t)t);
    return D3D_OK;
}
static HRESULT WINAPI h_decl(void *d, void *v)
{
    DPASS1(87, v);
    pin(v);
    rd1(87, (DWORD)(uintptr_t)v);
    return D3D_OK;
}
static HRESULT WINAPI h_fvf(void *d, DWORD f)
{
    DPASS1(89, f);
    rd1(89, f);
    return D3D_OK;
}
static HRESULT WINAPI h_vs(void *d, void *s)
{
    DPASS1(92, s);
    pin(s);
    rd1(92, (DWORD)(uintptr_t)s);
    return D3D_OK;
}
static HRESULT WINAPI h_ps(void *d, void *s)
{
    DPASS1(107, s);
    pin(s);
    rd1(107, (DWORD)(uintptr_t)s);
    return D3D_OK;
}
static HRESULT WINAPI h_lighten(void *d, DWORD i, BOOL e)
{
    DPASS2(53, i, e);
    rd2(53, i, (DWORD)e);
    return D3D_OK;
}
static HRESULT WINAPI h_setpal(void *d, UINT n)
{
    DPASS1(73, n);
    rd1(73, n);
    return D3D_OK;
}
static HRESULT WINAPI h_npatch(void *d, float f)
{
    DWORD v;
    memcpy(&v, &f, 4);
    DPASS1(79, v);
    rd1(79, v);
    return D3D_OK;
}
static HRESULT WINAPI h_freq(void *d, UINT n, UINT div)
{
    DPASS2(102, n, div);
    rd2(102, n, div);
    return D3D_OK;
}
static HRESULT WINAPI h_dp(void *d, DWORD t, UINT s, UINT n)
{
    DPASS3(81, t, s, n);
    fpu_track();
    rd3(81, t, s, n);
    return D3D_OK;
}
static HRESULT WINAPI h_dip(void *d, DWORD t, INT b, UINT mi, UINT nv, UINT si, UINT pc)
{
    if (!ON_MAIN())
        return ((D6)g_dorig[82])(d, t, (DWORD)b, mi, nv, si, pc);
    fpu_track();
    CD *c = q_alloc(32);
    c->fn = x_d6;
    c->slot = 82;
    c->a[0] = t;
    c->a[1] = (DWORD)b;
    c->a[2] = mi;
    c->a[3] = nv;
    c->a[4] = si;
    c->a[5] = pc;
    q_end();
    return D3D_OK;
}

typedef struct { Exec fn; uint32_t n; void *o; UINT off, st; } CChk;
static uint8_t *x_chkstream(uint8_t *p)
{
    CChk *c = (CChk *)p;
    void *vb = NULL;
    UINT off = 0, st = 0;
    if (((HRESULT(WINAPI *)(void *, UINT, void **, UINT *, UINT *))g_dorig[101])(g_dev, c->n, &vb, &off, &st) ==
        D3D_OK) {
        release(vb);
        if (vb != c->o || off != c->off || st != c->st)
            g_bad_stream++;
    }
    return p + sizeof *c;
}
static uint8_t *x_chkib(uint8_t *p)
{
    CChk *c = (CChk *)p;
    void *ib = NULL;
    if (((HRESULT(WINAPI *)(void *, void **))g_dorig[105])(g_dev, &ib) == D3D_OK) {
        release(ib);
        if (ib != c->o)
            g_bad_stream++;
    }
    return p + sizeof *c;
}
static void rec_chk(Exec fn, UINT n, void *o, UINT off, UINT st)
{
    CChk *c = q_alloc(sizeof *c);
    c->fn = fn;
    c->n = n;
    c->o = o;
    c->off = off;
    c->st = st;
    q_end();
}

static HRESULT WINAPI h_stream(void *d, UINT n, void *vb, UINT off, UINT st)
{
    if (!ON_MAIN()) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((D4)g_dorig[100])(d, n, (DWORD)(uintptr_t)vb, off, st);
    }
    if (n < 16 && !g_sbrec) {
        if (vb && g_ss[n].ok && g_ss[n].vb == vb && g_ss[n].off == off && g_ss[n].st == st) {
            g_nfilt++;
            if (g_verify)
                rec_chk(x_chkstream, n, vb, off, st);
            return D3D_OK;
        }
        g_ss[n].vb = vb;
        g_ss[n].off = off;
        g_ss[n].st = st;
        g_ss[n].ok = 1;
    }
    pin(vb);
    rd4(100, n, (DWORD)(uintptr_t)vb, off, st);
    return D3D_OK;
}

static HRESULT WINAPI h_ib(void *d, void *ib)
{
    if (!ON_MAIN()) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((D1)g_dorig[104])(d, (DWORD)(uintptr_t)ib);
    }
    if (!g_sbrec) {
        if (ib && g_ib_ok && g_ibs == ib) {
            g_nfilt++;
            if (g_verify)
                rec_chk(x_chkib, 0, ib, 0, 0);
            return D3D_OK;
        }
        g_ibs = ib;
        g_ib_ok = 1;
    }
    pin(ib);
    rd1(104, (DWORD)(uintptr_t)ib);
    return D3D_OK;
}

static HRESULT WINAPI h_setxf(void *d, DWORD st, const void *m)
{
    if (!ON_MAIN() || !m)
        return ((HRESULT(WINAPI *)(void *, DWORD, const void *))g_dorig[44])(d, st, m);
    rdp(x_dp1, 44, st, m, 64);
    return D3D_OK;
}
static HRESULT WINAPI h_mulxf(void *d, DWORD st, const void *m)
{
    if (!ON_MAIN() || !m)
        return ((HRESULT(WINAPI *)(void *, DWORD, const void *))g_dorig[46])(d, st, m);
    fpu_track();
    rdp(x_dp1, 46, st, m, 64);
    return D3D_OK;
}
static HRESULT WINAPI h_setmat(void *d, const void *m)
{
    if (!ON_MAIN() || !m)
        return ((HRESULT(WINAPI *)(void *, const void *))g_dorig[49])(d, m);
    rdp(x_dp0, 49, 0, m, 68);
    return D3D_OK;
}
static HRESULT WINAPI h_setlight(void *d, DWORD i, const void *l)
{
    if (!ON_MAIN() || !l)
        return ((HRESULT(WINAPI *)(void *, DWORD, const void *))g_dorig[51])(d, i, l);
    rdp(x_dp1, 51, i, l, 104);
    return D3D_OK;
}
static HRESULT WINAPI h_setclip(void *d, DWORD i, const void *pl)
{
    if (!ON_MAIN() || !pl)
        return ((HRESULT(WINAPI *)(void *, DWORD, const void *))g_dorig[55])(d, i, pl);
    rdp(x_dp1, 55, i, pl, 16);
    return D3D_OK;
}
static HRESULT WINAPI h_setclipst(void *d, const void *cs)
{
    if (!ON_MAIN() || !cs)
        return ((HRESULT(WINAPI *)(void *, const void *))g_dorig[62])(d, cs);
    rdp(x_dp0, 62, 0, cs, 8);
    return D3D_OK;
}
static HRESULT WINAPI h_setvp(void *d, const Viewport *vp)
{
    if (!ON_MAIN() || !vp) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((HRESULT(WINAPI *)(void *, const void *))g_dorig[47])(d, vp);
    }
    rdp(x_dp0, 47, 0, vp, sizeof *vp);
    if (!g_sbrec) {
        g_vp = *vp;
        g_vp_ok = 1;
    }
    return D3D_OK;
}
static HRESULT WINAPI h_setsc(void *d, const RECT *r)
{
    if (!ON_MAIN() || !r) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((HRESULT(WINAPI *)(void *, const void *))g_dorig[75])(d, r);
    }
    rdp(x_dp0, 75, 0, r, sizeof *r);
    if (!g_sbrec) {
        g_sc = *r;
        g_sc_ok = 1;
    }
    return D3D_OK;
}

typedef struct { Exec fn; DWORD count, flags, color; float z; DWORD stencil; uint32_t d[]; } CClear;
typedef HRESULT(WINAPI *Clear_t)(void *, DWORD, const void *, DWORD, DWORD, float, DWORD);
static uint8_t *x_clear(uint8_t *p)
{
    CClear *c = (CClear *)p;
    ok_(((Clear_t)g_dorig[43])(g_dev, c->count, c->count ? (const void *)c->d : NULL, c->flags, c->color, c->z,
                               c->stencil),
        43);
    return p + sizeof *c + 16 * c->count;
}
static HRESULT WINAPI h_clear(void *d, DWORD count, const void *rects, DWORD flags, DWORD color, float z, DWORD st)
{
    if (!ON_MAIN())
        return ((Clear_t)g_dorig[43])(d, count, rects, flags, color, z, st);
    if ((count && !rects) || count > 1024) {
        q_sync(R_ARG);
        return ((Clear_t)g_dorig[43])(d, count, rects, flags, color, z, st);
    }
    fpu_track();
    CClear *c = q_alloc(sizeof *c + 16 * count);
    c->fn = x_clear;
    c->count = count;
    c->flags = flags;
    c->color = color;
    c->z = z;
    c->stencil = st;
    if (count)
        memcpy(c->d, rects, 16 * count);
    q_end();
    return D3D_OK;
}

static UINT prim_verts(DWORD type, UINT n)
{
    switch (type) {
    case 1: return n;
    case 2: return 2 * n;
    case 3: return n + 1;
    case 4: return 3 * n;
    case 5: case 6: return n + 2;
    }
    return 0;
}

typedef struct { Exec fn; DWORD type, count, stride, n; uint32_t d[]; } CUp1;
typedef HRESULT(WINAPI *DPUP_t)(void *, DWORD, UINT, const void *, UINT);
static uint8_t *x_dpup(uint8_t *p)
{
    CUp1 *c = (CUp1 *)p;
    ok_(((DPUP_t)g_dorig[83])(g_dev, c->type, c->count, c->d, c->stride), 83);
    return p + sizeof *c + c->n;
}
static HRESULT WINAPI h_dpup(void *d, DWORD type, UINT count, const void *v, UINT stride)
{
    if (!ON_MAIN())
        return ((DPUP_t)g_dorig[83])(d, type, count, v, stride);
    uint32_t n = prim_verts(type, count) * stride;
    g_ss[0].ok = 0;
    if (!v || !n || n > (256u << 10)) {
        q_sync(R_ARG);
        return ((DPUP_t)g_dorig[83])(d, type, count, v, stride);
    }
    fpu_track();
    uint32_t n4 = (n + 3) & ~3u;
    CUp1 *c = q_alloc(sizeof *c + n4);
    c->fn = x_dpup;
    c->type = type;
    c->count = count;
    c->stride = stride;
    c->n = n4;
    memcpy(c->d, v, n);
    q_end();
    return D3D_OK;
}

typedef struct { Exec fn; DWORD type, minidx, nverts, count, ifmt, stride, ioff, n; uint32_t d[]; } CUp2;
typedef HRESULT(WINAPI *DIPUP_t)(void *, DWORD, UINT, UINT, UINT, const void *, DWORD, const void *, UINT);
static uint8_t *x_dipup(uint8_t *p)
{
    CUp2 *c = (CUp2 *)p;
    ok_(((DIPUP_t)g_dorig[84])(g_dev, c->type, c->minidx, c->nverts, c->count, c->d, c->ifmt,
                               (const uint8_t *)c->d + c->ioff, c->stride),
        84);
    return p + sizeof *c + c->n;
}
static HRESULT WINAPI h_dipup(void *d, DWORD type, UINT minidx, UINT nverts, UINT count, const void *idx,
                              DWORD ifmt, const void *v, UINT stride)
{
    if (!ON_MAIN())
        return ((DIPUP_t)g_dorig[84])(d, type, minidx, nverts, count, idx, ifmt, v, stride);
    uint32_t ni = prim_verts(type, count) * (ifmt == 101 ? 2 : 4), nv = (minidx + nverts) * stride;
    g_ss[0].ok = 0;
    g_ib_ok = 0;
    if (!idx || !v || !ni || !nv || ni + nv > (256u << 10)) {
        q_sync(R_ARG);
        return ((DIPUP_t)g_dorig[84])(d, type, minidx, nverts, count, idx, ifmt, v, stride);
    }
    fpu_track();
    uint32_t ni4 = (ni + 3) & ~3u, n = ni4 + ((nv + 3) & ~3u);
    CUp2 *c = q_alloc(sizeof *c + n);
    c->fn = x_dipup;
    c->type = type;
    c->minidx = minidx;
    c->nverts = nverts;
    c->count = count;
    c->ifmt = ifmt;
    c->stride = stride;
    c->ioff = ni4;
    c->n = n;
    memcpy(c->d, idx, ni);
    memcpy((uint8_t *)c->d + ni4, v, nv);
    q_end();
    return D3D_OK;
}

typedef struct { Exec fn; void *src, *dst; DWORD filter, has; RECT sr, dr; } CStretch;
typedef HRESULT(WINAPI *Stretch_t)(void *, void *, const RECT *, void *, const RECT *, DWORD);
static uint8_t *x_stretch(uint8_t *p)
{
    CStretch *c = (CStretch *)p;
    ok_(((Stretch_t)g_dorig[34])(g_dev, c->src, c->has & 1 ? &c->sr : NULL, c->dst, c->has & 2 ? &c->dr : NULL,
                                 c->filter),
        34);
    return p + sizeof *c;
}
static HRESULT WINAPI h_stretch(void *d, void *src, const RECT *sr, void *dst, const RECT *dr, DWORD filter)
{
    if (!ON_MAIN())
        return ((Stretch_t)g_dorig[34])(d, src, sr, dst, dr, filter);
    pin(src);
    pin(dst);
    CStretch *c = q_alloc(sizeof *c);
    c->fn = x_stretch;
    c->src = src;
    c->dst = dst;
    c->filter = filter;
    c->has = (sr ? 1 : 0) | (dr ? 2 : 0);
    if (sr)
        c->sr = *sr;
    if (dr)
        c->dr = *dr;
    q_end();
    return D3D_OK;
}

typedef struct { Exec fn; void *s; DWORD has, color; RECT r; } CFill;
typedef HRESULT(WINAPI *Fill_t)(void *, void *, const RECT *, DWORD);
static uint8_t *x_fill(uint8_t *p)
{
    CFill *c = (CFill *)p;
    ok_(((Fill_t)g_dorig[35])(g_dev, c->s, c->has ? &c->r : NULL, c->color), 35);
    return p + sizeof *c;
}
static HRESULT WINAPI h_colorfill(void *d, void *s, const RECT *r, DWORD color)
{
    if (!ON_MAIN())
        return ((Fill_t)g_dorig[35])(d, s, r, color);
    pin(s);
    CFill *c = q_alloc(sizeof *c);
    c->fn = x_fill;
    c->s = s;
    c->has = r != NULL;
    c->color = color;
    if (r)
        c->r = *r;
    q_end();
    return D3D_OK;
}

static HRESULT WINAPI h_setrt(void *d, DWORD i, void *s)
{
    if (!ON_MAIN()) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((D2)g_dorig[37])(d, i, (DWORD)(uintptr_t)s);
    }
    if (i >= 4 || (!i && !s)) {
        q_sync(R_ARG);
        return ((D2)g_dorig[37])(d, i, (DWORD)(uintptr_t)s);
    }
    seen(s, T_SURF);
    pin(s);
    rd2(37, i, (DWORD)(uintptr_t)s);
    g_rt[i] = s;
    if (!i) {
        SurfDesc sd;
        g_vp_ok = 0;
        if (((HRESULT(WINAPI *)(void *, SurfDesc *))(*(void ***)s)[12])(s, &sd) == D3D_OK) {
            g_vp.X = g_vp.Y = 0;
            g_vp.Width = sd.Width;
            g_vp.Height = sd.Height;
            g_vp.MinZ = 0.0f;
            g_vp.MaxZ = 1.0f;
            g_vp_ok = 1;
        }
        g_sc_ok = 0;
    }
    return D3D_OK;
}

static HRESULT WINAPI h_setds(void *d, void *s)
{
    if (!ON_MAIN()) {
        if (RT_REENTRY())
            shadows_unknown();
        return ((D1)g_dorig[39])(d, (DWORD)(uintptr_t)s);
    }
    seen(s, T_SURF);
    pin(s);
    rd1(39, (DWORD)(uintptr_t)s);
    g_ds = s;
    return D3D_OK;
}

static HRESULT WINAPI h_getrt(void *d, DWORD i, void **pp)
{
    typedef HRESULT(WINAPI *G)(void *, DWORD, void **);
    if (!ON_MAIN())
        return ((G)g_dorig[38])(d, i, pp);
    if (i >= 4 || !pp || g_verify || !g_rt_ok) {
        q_sync(g_verify ? R_VERIFY : R_GET);
        HRESULT hr = ((G)g_dorig[38])(d, i, pp);
        if (g_verify && g_rt_ok && i < 4 && pp && (hr == D3D_OK ? *pp : NULL) != g_rt[i])
            g_bad_get++;
        if (!g_rt_ok)
            rt_refresh();
        return hr;
    }
    void *s = g_rt[i];
    *pp = s;
    if (!s)
        return E_NOTFOUND;
    ((Ref_t)(*(void ***)s)[1])(s);
    return D3D_OK;
}

static HRESULT WINAPI h_getds(void *d, void **pp)
{
    typedef HRESULT(WINAPI *G)(void *, void **);
    if (!ON_MAIN())
        return ((G)g_dorig[40])(d, pp);
    if (!pp || g_verify || !g_rt_ok) {
        q_sync(g_verify ? R_VERIFY : R_GET);
        HRESULT hr = ((G)g_dorig[40])(d, pp);
        if (g_verify && g_rt_ok && pp && (hr == D3D_OK ? *pp : NULL) != g_ds)
            g_bad_get++;
        if (!g_rt_ok)
            rt_refresh();
        return hr;
    }
    void *s = g_ds;
    *pp = s;
    if (!s)
        return E_NOTFOUND;
    ((Ref_t)(*(void ***)s)[1])(s);
    return D3D_OK;
}

static HRESULT WINAPI h_getvp(void *d, Viewport *vp)
{
    typedef HRESULT(WINAPI *G)(void *, Viewport *);
    if (!ON_MAIN())
        return ((G)g_dorig[48])(d, vp);
    if (vp && g_vp_ok && !g_verify) {
        *vp = g_vp;
        return D3D_OK;
    }
    q_sync(g_verify ? R_VERIFY : R_GET);
    HRESULT hr = ((G)g_dorig[48])(d, vp);
    if (hr == D3D_OK && vp) {
        if (g_verify && g_vp_ok && memcmp(vp, &g_vp, sizeof g_vp))
            g_bad_get++;
        g_vp = *vp;
        g_vp_ok = 1;
    }
    return hr;
}

static HRESULT WINAPI h_getsc(void *d, RECT *r)
{
    typedef HRESULT(WINAPI *G)(void *, RECT *);
    if (!ON_MAIN())
        return ((G)g_dorig[76])(d, r);
    if (r && g_sc_ok && !g_verify) {
        *r = g_sc;
        return D3D_OK;
    }
    q_sync(g_verify ? R_VERIFY : R_GET);
    HRESULT hr = ((G)g_dorig[76])(d, r);
    if (hr == D3D_OK && r) {
        if (g_verify && g_sc_ok && memcmp(r, &g_sc, sizeof g_sc))
            g_bad_get++;
        g_sc = *r;
        g_sc_ok = 1;
    }
    return hr;
}

typedef HRESULT(WINAPI *Present_t)(void *, const RECT *, const RECT *, HWND, const void *);
static HRESULT WINAPI h_present(void *d, const RECT *a, const RECT *b, HWND w, const void *r)
{
    if (!ON_MAIN())
        return ((Present_t)g_dorig[17])(d, a, b, w, r);
    q_sync(R_PRESENT);
    pin_release_now();
    if (!g_off_req && !vt_intact())
        dt_off_req("a patched method slot was rewritten");
    if (g_off_req && !g_nlocked)
        dt_off_now((const char *)g_off_req);
    g_in_rt++;
    HRESULT hr = ((Present_t)g_dorig[17])(d, a, b, w, r);
    g_in_rt--;
    return hr;
}

static HRESULT WINAPI h_reset(void *d, void *pp)
{
    typedef HRESULT(WINAPI *R)(void *, void *);
    if (!ON_MAIN())
        return ((R)g_dorig[16])(d, pp);
    q_sync(R_RESET);
    pin_release_now();
    g_in_rt++;
    HRESULT hr = ((R)g_dorig[16])(d, pp);
    g_in_rt--;
    q_sync(R_RESET);
    shadows_init();
    return hr;
}

static HRESULT WINAPI h_createsb(void *d, DWORD type, void **pp)
{
    typedef HRESULT(WINAPI *C)(void *, DWORD, void **);
    if (ON_MAIN())
        q_sync(R_SB);
    HRESULT hr = ((C)g_dorig[59])(d, type, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SB);
    return hr;
}
static HRESULT WINAPI h_beginsb(void *d)
{
    if (!ON_MAIN())
        return ((D0)g_dorig[60])(d);
    q_sync(R_SB);
    HRESULT hr = ((D0)g_dorig[60])(d);
    if (hr == D3D_OK)
        g_sbrec = 1;
    return hr;
}
static HRESULT WINAPI h_endsb(void *d, void **pp)
{
    typedef HRESULT(WINAPI *E)(void *, void **);
    if (!ON_MAIN())
        return ((E)g_dorig[61])(d, pp);
    q_sync(R_SB);
    HRESULT hr = ((E)g_dorig[61])(d, pp);
    g_sbrec = 0;
    if (hr == D3D_OK && pp)
        seen(*pp, T_SB);
    return hr;
}

typedef struct {
    void *b;
    UINT size;
    int dyn, locked, ib, full, sync;
    UINT off, len, used;
    DWORD fl;
    uint32_t can, slot;
    uint8_t *blk;
} Dyn;
#define SLACK_VB (4u << 10)
#define SLACK_IB (64u << 10)
#define CAN_HEAD 256u
#define CAN_TAIL 64u
#define FULL_MAX (256u << 10)
#define DYN_N 1024
static Dyn g_dyn[DYN_N];
static CRITICAL_SECTION g_dyncs;

static Dyn *dyn_slot(void *b, int add)
{
    uint32_t h = ((uint32_t)(uintptr_t)b * 2654435761u) >> 22;
    for (int i = 0; i < DYN_N / 2; i++, h = (h + 1) & (DYN_N - 1)) {
        if (g_dyn[h].b == b)
            return &g_dyn[h];
        if (!g_dyn[h].b)
            return add ? &g_dyn[h] : NULL;
    }
    return NULL;
}

static void dyn_created(void *b, UINT size, DWORD usage, int ib)
{
    static int logged;
    EnterCriticalSection(&g_dyncs);
    Dyn *e = dyn_slot(b, usage & USAGE_DYNAMIC);
    if (e) {
        e->b = b;
        e->size = size;
        e->dyn = (usage & USAGE_DYNAMIC) != 0;
        e->locked = 0;
        e->ib = ib;
        e->full = 0;
        e->sync = 0;
        if (e->dyn && logged++ < 16)
            tlog("d3d thread: dynamic %s %p, %u bytes", ib ? "index buffer" : "vertex buffer", b, size);
    }
    LeaveCriticalSection(&g_dyncs);
}

static Dyn *dyn_get(void *b)
{
    Dyn *e = dyn_slot(b, 0);
    if (e)
        return e->dyn ? e : NULL;
    BufDesc bd;
    if (((HRESULT(WINAPI *)(void *, BufDesc *))(*(void ***)b)[13])(b, &bd) != D3D_OK || !(bd.Usage & USAGE_DYNAMIC))
        return NULL;
    dyn_created(b, bd.Size, bd.Usage, bd.Type == 7  );
    return dyn_slot(b, 0);
}

static HRESULT WINAPI h_createtex(void *d, UINT w, UINT h, UINT l, DWORD u, DWORD f, DWORD pool, void **pp,
                                  HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[23])(
        d, w, h, l, u, f, pool, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_TEX);
    return hr;
}
static HRESULT WINAPI h_createvoltex(void *d, UINT w, UINT h, UINT dp, UINT l, DWORD u, DWORD f, DWORD pool,
                                     void **pp, HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))
                      g_dorig[24])(d, w, h, dp, l, u, f, pool, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_VOLTEX);
    return hr;
}
static HRESULT WINAPI h_createcube(void *d, UINT e, UINT l, DWORD u, DWORD f, DWORD pool, void **pp, HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[25])(
        d, e, l, u, f, pool, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_CUBE);
    return hr;
}
static HRESULT WINAPI h_createvb(void *d, UINT len, DWORD u, DWORD fvf, DWORD pool, void **pp, HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[26])(
        d, len, u, fvf, pool, pp, sh);
    if (hr == D3D_OK && pp && *pp) {
        seen(*pp, T_VB);
        dyn_created(*pp, len, u, 0);
    }
    return hr;
}
static HRESULT WINAPI h_createib(void *d, UINT len, DWORD u, DWORD fmt, DWORD pool, void **pp, HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[27])(
        d, len, u, fmt, pool, pp, sh);
    if (hr == D3D_OK && pp && *pp) {
        seen(*pp, T_IB);
        dyn_created(*pp, len, u, 1);
    }
    return hr;
}
static HRESULT WINAPI h_creatert(void *d, UINT w, UINT h, DWORD f, DWORD ms, DWORD q, BOOL lk, void **pp,
                                 HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, BOOL, void **, HANDLE *))g_dorig[28])(
        d, w, h, f, ms, q, lk, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_createds(void *d, UINT w, UINT h, DWORD f, DWORD ms, DWORD q, BOOL dc, void **pp,
                                 HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, BOOL, void **, HANDLE *))g_dorig[29])(
        d, w, h, f, ms, q, dc, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_createoff(void *d, UINT w, UINT h, DWORD f, DWORD pool, void **pp, HANDLE *sh)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, void **, HANDLE *))g_dorig[36])(
        d, w, h, f, pool, pp, sh);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_createquery(void *d, DWORD type, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, DWORD, void **))g_dorig[118])(d, type, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_QUERY);
    return hr;
}
static HRESULT WINAPI h_createsc(void *d, void *params, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, void *, void **))g_dorig[13])(d, params, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SC);
    return hr;
}
static HRESULT WINAPI h_getsc_(void *d, UINT i, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, void **))g_dorig[14])(d, i, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SC);
    return hr;
}
static HRESULT WINAPI h_getbb(void *d, UINT sc, UINT i, DWORD type, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, void **))g_dorig[18])(d, sc, i, type, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}

typedef HRESULT(WINAPI *Lock_t)(void *, UINT, UINT, void **, DWORD);
typedef HRESULT(WINAPI *Unlock_t)(void *);
typedef struct {
    Exec fn;
    void *b;
    Lock_t lock;
    Unlock_t unlock;
    UINT off, len;
    DWORD fl;
    uint8_t *blk;
    uint32_t slot;
} CUp;

static uint8_t *x_up(uint8_t *p)
{
    CUp *c = (CUp *)p;
    void *dst = NULL;
    HRESULT hr = c->lock(c->b, c->off, c->len, &dst, c->fl);
    if (hr == D3D_OK && dst)
        memcpy(dst, c->blk, c->len);
    else
        ok_(hr < 0 ? hr : E_CALL, T_VB << 8 | 11);
    c->unlock(c->b);
    g_dq[c->slot & (DQ_N - 1)].done = 1;
    data_release();
    return p + sizeof *c;
}

static void canary_fill(uint8_t *b, UINT from, UINT n, uint32_t can)
{
    UINT i = from, end = from + n;
    for (; i < end && (i & 3); i++)
        b[i] = (uint8_t)(can >> 8 * (i & 3));
    for (; i + 4 <= end; i += 4)
        *(uint32_t *)(b + i) = can;
    for (; i < end; i++)
        b[i] = (uint8_t)(can >> 8 * (i & 3));
}

static UINT slack_written(const uint8_t *b, UINT from, UINT n, uint32_t can)
{
    UINT i = from + n;
    for (; i > from && (i & 3); i--)
        if (b[i - 1] != (uint8_t)(can >> 8 * ((i - 1) & 3)))
            return i - from;
    for (; i >= from + 4 && *(const uint32_t *)(b + i - 4) == can; i -= 4)
        ;
    for (; i > from; i--)
        if (b[i - 1] != (uint8_t)(can >> 8 * ((i - 1) & 3)))
            break;
    return i - from;
}

static inline UINT can_head(const Dyn *e)
{
    return e->used < CAN_HEAD ? e->used : CAN_HEAD;
}
static inline UINT can_tail(const Dyn *e)
{
    UINT rest = e->used - can_head(e);
    return rest < CAN_TAIL ? rest : CAN_TAIL;
}

static void dyn_overrun(Dyn *e, UINT head, int at_end)
{
    g_nover++;
    UINT tail = e->size - e->off - e->len;
    int past = at_end && e->used < tail;
    if (g_nover <= 8)
        tlog("d3d thread: dynamic %s %p (%u bytes): written past a %u-byte lock at %u - %s (slack %u, block %p)",
             e->ib ? "index buffer" : "vertex buffer", e->b, e->size, e->len, e->off,
             at_end ? "to the slack's end at least" : head ? "into the slack" : "into the slack, past its first bytes",
             e->used, (void *)e->blk);
    if (past)
        dt_off_req("a dynamic buffer was written past its lock and the slack");
    if (e->size <= FULL_MAX)
        e->full = 1;
    else
        e->sync = 1;
}

INL HRESULT buf_lock(void *b, UINT off, UINT size, void **pp, DWORD fl)
{
    Lock_t o = (Lock_t)vt_orig(b, 11);
    if (!ON_MAIN())
        return o(b, off, size, pp, fl);
    if ((fl & (LOCK_DISCARD | LOCK_NOOVERWRITE)) && !(fl & LOCK_READONLY) && pp) {
        Dyn *e = dyn_get(b);
        if (e && !e->locked && !e->sync && off < e->size) {
            UINT len = size ? size : e->size - off;
            if (len <= e->size - off) {
                UINT tail = e->size - off - len, want = e->ib ? SLACK_IB : SLACK_VB;
                UINT slack = e->full || tail < want ? tail : want;
                uint32_t slot;
                uint8_t *blk = data_alloc(len + slack, &slot);
                if (blk) {
                    e->can = (g_nup * 2654435761u) ^ 0x5ac3962du;
                    e->used = slack;
                    UINT h = can_head(e), t = can_tail(e);
                    if (h)
                        canary_fill(blk, len, h, e->can);
                    if (t)
                        canary_fill(blk, len + slack - t, t, e->can);
                    g_canbytes += h + t;
                    e->slot = slot;
                    e->locked = 1;
                    e->off = off;
                    e->len = len;
                    e->fl = fl;
                    e->blk = blk;
                    g_nlocked++;
                    g_nup++;
                    g_upbytes += len;
                    *pp = blk;
                    return D3D_OK;
                }
            }
        }
    }
    q_sync(R_LOCK);
    return o(b, off, size, pp, fl);
}

INL HRESULT buf_unlock(void *b)
{
    Unlock_t o = (Unlock_t)vt_orig(b, 12);
    if (!ON_MAIN())
        return o(b);
    Dyn *e = dyn_slot(b, 0);
    if (e && e->locked) {
        UINT ext = 0, h = can_head(e), t = can_tail(e);
        UINT head = h ? slack_written(e->blk, e->len, h, e->can) : 0;
        int at_end = t && slack_written(e->blk, e->len + e->used - t, t, e->can) != 0;
        if (head || at_end) {
            dyn_overrun(e, head, at_end);
            ext = e->used;
        } else if (e->used && e->slot == g_dq_w - 1) {
            DBlk *d = &g_dq[e->slot & (DQ_N - 1)];
            uint8_t *end = e->blk + ((e->len + 15) & ~15u);
            if (d->end == g_dw && end < g_dw)
                d->end = g_dw = end;
        }
        e->locked = 0;
        g_nlocked--;
        pin(b);
        CUp *c = q_alloc(sizeof *c);
        c->fn = x_up;
        c->b = b;
        c->lock = (Lock_t)vt_orig(b, 11);
        c->unlock = o;
        c->off = e->off;
        c->len = e->len + ext;
        c->fl = e->fl;
        c->blk = e->blk;
        c->slot = e->slot;
        q_end();
        return D3D_OK;
    }
    return o(b);
}

static HRESULT WINAPI h_vblock(void *b, UINT off, UINT size, void **pp, DWORD fl) { return buf_lock(b, off, size, pp, fl); }
static HRESULT WINAPI h_vbunlock(void *b) { return buf_unlock(b); }
static HRESULT WINAPI h_iblock(void *b, UINT off, UINT size, void **pp, DWORD fl) { return buf_lock(b, off, size, pp, fl); }
static HRESULT WINAPI h_ibunlock(void *b) { return buf_unlock(b); }

static HRESULT WINAPI h_texsurf(void *t, UINT l, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, void **))vt_orig(t, 18))(t, l, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_cubesurf(void *t, DWORD face, UINT l, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, DWORD, UINT, void **))vt_orig(t, 18))(t, face, l, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_vollevel(void *t, UINT l, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, void **))vt_orig(t, 18))(t, l, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_VOL);
    return hr;
}
static HRESULT WINAPI h_scbb(void *sc, UINT i, DWORD type, void **pp)
{
    HRESULT hr = ((HRESULT(WINAPI *)(void *, UINT, DWORD, void **))vt_orig(sc, 5))(sc, i, type, pp);
    if (hr == D3D_OK && pp)
        seen(*pp, T_SURF);
    return hr;
}
static HRESULT WINAPI h_scpresent(void *sc, const RECT *a, const RECT *b, HWND w, const void *r, DWORD fl)
{
    typedef HRESULT(WINAPI *P)(void *, const RECT *, const RECT *, HWND, const void *, DWORD);
    P o = (P)vt_orig(sc, 3);
    if (!ON_MAIN())
        return o(sc, a, b, w, r, fl);
    q_sync(R_PRESENT);
    pin_release_now();
    g_in_rt++;
    HRESULT hr = o(sc, a, b, w, r, fl);
    g_in_rt--;
    return hr;
}

typedef struct { Exec fn; void *o; void *f; DWORD a; uint32_t id; } CObj;
static uint8_t *x_obj0(uint8_t *p)
{
    CObj *c = (CObj *)p;
    ok_(((HRESULT(WINAPI *)(void *))c->f)(c->o), c->id);
    return p + sizeof *c;
}
static uint8_t *x_obj1(uint8_t *p)
{
    CObj *c = (CObj *)p;
    ok_(((HRESULT(WINAPI *)(void *, DWORD))c->f)(c->o, c->a), c->id);
    return p + sizeof *c;
}
static void rec_obj(Exec fn, void *o, void *f, DWORD a, uint32_t id)
{
    pin(o);
    CObj *c = q_alloc(sizeof *c);
    c->fn = fn;
    c->o = o;
    c->f = f;
    c->a = a;
    c->id = id;
    q_end();
}
static HRESULT WINAPI h_sbapply(void *sb)
{
    void *f = vt_orig(sb, 5);
    if (!ON_MAIN())
        return ((HRESULT(WINAPI *)(void *))f)(sb);
    rec_obj(x_obj0, sb, f, 0, T_SB << 8 | 5);
    shadows_lost();
    return D3D_OK;
}
static HRESULT WINAPI h_sbcapture(void *sb)
{
    void *f = vt_orig(sb, 4);
    if (!ON_MAIN())
        return ((HRESULT(WINAPI *)(void *))f)(sb);
    rec_obj(x_obj0, sb, f, 0, T_SB << 8 | 4);
    return D3D_OK;
}
static HRESULT WINAPI h_qissue(void *q, DWORD fl)
{
    void *f = vt_orig(q, 6);
    if (!ON_MAIN())
        return ((HRESULT(WINAPI *)(void *, DWORD))f)(q, fl);
    rec_obj(x_obj1, q, f, fl, T_QUERY << 8 | 6);
    return D3D_OK;
}

typedef struct { Exec fn; uint32_t slot; void *fx; DWORD a, b, c; } CF;
typedef HRESULT(WINAPI *F0)(void *);
typedef HRESULT(WINAPI *F1)(void *, DWORD);
typedef HRESULT(WINAPI *F2)(void *, DWORD, DWORD);
typedef HRESULT(WINAPI *F3)(void *, DWORD, DWORD, DWORD);
#define FID(slot) (T_FX << 8 | (slot))

static uint8_t *x_f0(uint8_t *p)
{
    CF *c = (CF *)p;
    ok_(((F0)g_forig[c->slot])(c->fx), FID(c->slot));
    return p + 12;
}
static uint8_t *x_f1(uint8_t *p)
{
    CF *c = (CF *)p;
    ok_(((F1)g_forig[c->slot])(c->fx, c->a), FID(c->slot));
    return p + 16;
}
static uint8_t *x_f2(uint8_t *p)
{
    CF *c = (CF *)p;
    ok_(((F2)g_forig[c->slot])(c->fx, c->a, c->b), FID(c->slot));
    return p + 20;
}
static uint8_t *x_f3(uint8_t *p)
{
    CF *c = (CF *)p;
    ok_(((F3)g_forig[c->slot])(c->fx, c->a, c->b, c->c), FID(c->slot));
    return p + 24;
}
static inline void rf(Exec fn, uint32_t n, uint32_t slot, void *fx, DWORD a, DWORD b, DWORD d)
{
    CF *c = q_alloc(n);
    c->fn = fn;
    c->slot = slot;
    c->fx = fx;
    if (n > 12)
        c->a = a;
    if (n > 16)
        c->b = b;
    if (n > 20)
        c->c = d;
    q_end();
}

typedef struct { Exec fn; uint32_t slot; void *fx; DWORD h, cnt, n, n4; uint32_t d[]; } CFd;
static uint8_t *x_fp(uint8_t *p)
{
    CFd *c = (CFd *)p;
    ok_(((HRESULT(WINAPI *)(void *, DWORD, const void *))g_forig[c->slot])(c->fx, c->h, c->d), FID(c->slot));
    return p + sizeof *c + c->n4;
}
static uint8_t *x_fa(uint8_t *p)
{
    CFd *c = (CFd *)p;
    ok_(((HRESULT(WINAPI *)(void *, DWORD, const void *, UINT))g_forig[c->slot])(c->fx, c->h, c->d, c->cnt),
        FID(c->slot));
    return p + sizeof *c + c->n4;
}
static uint8_t *x_fpa(uint8_t *p)
{
    CFd *c = (CFd *)p;
    const void *ptr[256];
    for (uint32_t i = 0; i < c->cnt; i++)
        ptr[i] = (const uint8_t *)c->d + 64 * i;
    ok_(((HRESULT(WINAPI *)(void *, DWORD, const void **, UINT))g_forig[c->slot])(c->fx, c->h, ptr, c->cnt),
        FID(c->slot));
    return p + sizeof *c + c->n4;
}
static uint8_t *x_fraw(uint8_t *p)
{
    CFd *c = (CFd *)p;
    ok_(((HRESULT(WINAPI *)(void *, DWORD, const void *, UINT, UINT))g_forig[c->slot])(c->fx, c->h, c->d, c->cnt,
                                                                                       c->n),
        FID(c->slot));
    return p + sizeof *c + c->n4;
}

static inline CFd *rfd(Exec fn, uint32_t slot, void *fx, DWORD h, DWORD cnt, uint32_t n)
{
    uint32_t n4 = (n + 3) & ~3u;
    CFd *c = q_alloc(sizeof *c + n4);
    c->fn = fn;
    c->slot = slot;
    c->fx = fx;
    c->h = h;
    c->cnt = cnt;
    c->n = n;
    c->n4 = n4;
    return c;
}

INL HRESULT fx_ptr(uint32_t slot, void *fx, DWORD h, const void *v, uint32_t n)
{
    typedef HRESULT(WINAPI *F)(void *, DWORD, const void *);
    if (!ON_MAIN())
        return ((F)g_forig[slot])(fx, h, v);
    if (!v) {
        q_sync(R_ARG);
        return ((F)g_forig[slot])(fx, h, v);
    }
    CFd *c = rfd(x_fp, slot, fx, h, 0, n);
    memcpy(c->d, v, n);
    q_end();
    return D3D_OK;
}

INL HRESULT fx_arr(uint32_t slot, void *fx, DWORD h, const void *v, UINT cnt, uint32_t esize)
{
    typedef HRESULT(WINAPI *F)(void *, DWORD, const void *, UINT);
    if (!ON_MAIN())
        return ((F)g_forig[slot])(fx, h, v, cnt);
    uint32_t n = esize * cnt;
    if (!v || n > 65536) {
        q_sync(R_ARG);
        return ((F)g_forig[slot])(fx, h, v, cnt);
    }
    CFd *c = rfd(x_fa, slot, fx, h, cnt, n);
    memcpy(c->d, v, n);
    q_end();
    return D3D_OK;
}

INL HRESULT fx_parr(uint32_t slot, void *fx, DWORD h, const void **v, UINT cnt)
{
    typedef HRESULT(WINAPI *F)(void *, DWORD, const void **, UINT);
    if (!ON_MAIN())
        return ((F)g_forig[slot])(fx, h, v, cnt);
    if (!v || cnt > 256) {
        q_sync(R_ARG);
        return ((F)g_forig[slot])(fx, h, v, cnt);
    }
    for (UINT i = 0; i < cnt; i++)
        if (!v[i]) {
            q_sync(R_ARG);
            return ((F)g_forig[slot])(fx, h, v, cnt);
        }
    CFd *c = rfd(x_fpa, slot, fx, h, cnt, 64 * cnt);
    for (UINT i = 0; i < cnt; i++)
        memcpy((uint8_t *)c->d + 64 * i, v[i], 64);
    q_end();
    return D3D_OK;
}

static HRESULT WINAPI e_vec(void *fx, DWORD h, const void *v) { return fx_ptr(34, fx, h, v, 16); }
static HRESULT WINAPI e_mtx(void *fx, DWORD h, const void *m) { return fx_ptr(38, fx, h, m, 64); }
static HRESULT WINAPI e_mtxT(void *fx, DWORD h, const void *m) { return fx_ptr(44, fx, h, m, 64); }
static HRESULT WINAPI e_string(void *fx, DWORD h, const char *s)
{
    return fx_ptr(50, fx, h, s, s ? (uint32_t)lstrlenA(s) + 1 : 0);
}
static HRESULT WINAPI e_value(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(20, fx, h, v, n, 1); }
static HRESULT WINAPI e_barr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(24, fx, h, v, n, 4); }
static HRESULT WINAPI e_iarr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(28, fx, h, v, n, 4); }
static HRESULT WINAPI e_farr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(32, fx, h, v, n, 4); }
static HRESULT WINAPI e_varr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(36, fx, h, v, n, 16); }
static HRESULT WINAPI e_marr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(40, fx, h, v, n, 64); }
static HRESULT WINAPI e_mTarr(void *fx, DWORD h, const void *v, UINT n) { return fx_arr(46, fx, h, v, n, 64); }
static HRESULT WINAPI e_mparr(void *fx, DWORD h, const void **v, UINT n) { return fx_parr(42, fx, h, v, n); }
static HRESULT WINAPI e_mTparr(void *fx, DWORD h, const void **v, UINT n) { return fx_parr(48, fx, h, v, n); }

static int g_raw;
#define E_NOTIMPL_ ((HRESULT)0x80004001L)
static HRESULT WINAPI e_raw(void *fx, DWORD h, const void *v, UINT off, UINT n)
{
    typedef HRESULT(WINAPI *F)(void *, DWORD, const void *, UINT, UINT);
    if (!ON_MAIN())
        return ((F)g_forig[78])(fx, h, v, off, n);
    if (g_raw == 2)
        return E_NOTIMPL_;
    if (!v || n > 65536 || !g_raw) {
        q_sync(R_ARG);
        HRESULT hr = ((F)g_forig[78])(fx, h, v, off, n);
        if (!g_raw && v && n) {
            g_raw = hr == E_NOTIMPL_ ? 2 : hr == D3D_OK ? 1 : 0;
            if (g_raw == 2)
                tlog("d3d thread: ID3DXEffect::SetRawValue is a stub (E_NOTIMPL) - answered without the queue");
        }
        return hr;
    }
    CFd *c = rfd(x_fraw, 78, fx, h, off, n);
    memcpy(c->d, v, n);
    q_end();
    return D3D_OK;
}

static HRESULT WINAPI e_bool(void *fx, DWORD h, BOOL v)
{
    if (!ON_MAIN())
        return ((F2)g_forig[22])(fx, h, (DWORD)v);
    rf(x_f2, 20, 22, fx, h, (DWORD)v, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_int(void *fx, DWORD h, INT v)
{
    if (!ON_MAIN())
        return ((F2)g_forig[26])(fx, h, (DWORD)v);
    rf(x_f2, 20, 26, fx, h, (DWORD)v, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_float(void *fx, DWORD h, float v)
{
    DWORD b;
    memcpy(&b, &v, 4);
    if (!ON_MAIN())
        return ((F2)g_forig[30])(fx, h, b);
    rf(x_f2, 20, 30, fx, h, b, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_tex(void *fx, DWORD h, void *t)
{
    if (!ON_MAIN())
        return ((F2)g_forig[52])(fx, h, (DWORD)(uintptr_t)t);
    pin(t);
    rf(x_f2, 20, 52, fx, h, (DWORD)(uintptr_t)t, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_range(void *fx, DWORD h, UINT a, UINT b)
{
    if (!ON_MAIN())
        return ((F3)g_forig[56])(fx, h, a, b);
    rf(x_f3, 24, 56, fx, h, a, b);
    return D3D_OK;
}

typedef struct { void *fx; DWORD tech; int tech_ok; } FxI;
#define FX_MAX 64
static FxI g_fxi[FX_MAX];
static int g_nfxi;
typedef struct { void *fx; DWORD tech; UINT passes; } PassC;
#define PC_MAX 256
static PassC g_pc[PC_MAX];
static int g_npc;

static FxI *fx_get(void *fx)
{
    static FxI *last;
    if (last && last->fx == fx)
        return last;
    for (int i = 0; i < g_nfxi; i++)
        if (g_fxi[i].fx == fx)
            return last = &g_fxi[i];
    if (g_nfxi >= FX_MAX)
        return NULL;
    FxI *f = &g_fxi[g_nfxi++];
    f->fx = fx;
    f->tech_ok = 0;
    return last = f;
}

static int passes_of(void *fx, DWORD tech)
{
    for (int i = 0; i < g_npc; i++)
        if (g_pc[i].fx == fx && g_pc[i].tech == tech)
            return (int)g_pc[i].passes;
    q_sync(R_PASSES);
    TechDesc td;
    if (((HRESULT(WINAPI *)(void *, DWORD, TechDesc *))g_forig[5])(fx, tech, &td) != D3D_OK)
        return -1;
    if (g_npc < PC_MAX) {
        g_pc[g_npc].fx = fx;
        g_pc[g_npc].tech = tech;
        g_pc[g_npc].passes = td.Passes;
        g_npc++;
    }
    return (int)td.Passes;
}

static HRESULT WINAPI e_tech(void *fx, DWORD h)
{
    if (!ON_MAIN())
        return ((F1)g_forig[58])(fx, h);
    rf(x_f1, 16, 58, fx, h, 0, 0);
    FxI *f = fx_get(fx);
    if (f) {
        f->tech = h;
        f->tech_ok = 1;
    }
    return D3D_OK;
}

typedef struct { Exec fn; void *fx; DWORD flags; UINT passes; } CBegin;
typedef HRESULT(WINAPI *Begin_t)(void *, UINT *, DWORD);
static uint8_t *x_begin(uint8_t *p)
{
    CBegin *c = (CBegin *)p;
    UINT n = 0;
    ok_(((Begin_t)g_forig[63])(c->fx, &n, c->flags), FID(63));
    if (n != c->passes)
        g_bad_passes++;
    return p + sizeof *c;
}
static HRESULT WINAPI e_begin(void *fx, UINT *pp, DWORD flags)
{
    if (!ON_MAIN())
        return ((Begin_t)g_forig[63])(fx, pp, flags);
    FxI *f = fx_get(fx);
    int n = -1;
    if (f) {
        if (!f->tech_ok) {
            q_sync(R_TECH);
            f->tech = ((DWORD(WINAPI *)(void *))g_forig[59])(fx);
            f->tech_ok = 1;
        }
        n = passes_of(fx, f->tech);
    }
    if (n < 0) {
        q_sync(R_ARG);
        return ((Begin_t)g_forig[63])(fx, pp, flags);
    }
    fpu_track();
    CBegin *c = q_alloc(sizeof *c);
    c->fn = x_begin;
    c->fx = fx;
    c->flags = flags;
    c->passes = (UINT)n;
    q_end();
    if (pp)
        *pp = (UINT)n;
    return D3D_OK;
}
static HRESULT WINAPI e_beginpass(void *fx, UINT pass)
{
    if (!ON_MAIN())
        return ((F1)g_forig[64])(fx, pass);
    fpu_track();
    rf(x_f1, 16, 64, fx, pass, 0, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_commit(void *fx)
{
    if (!ON_MAIN())
        return ((F0)g_forig[65])(fx);
    fpu_track();
    rf(x_f0, 12, 65, fx, 0, 0, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_endpass(void *fx)
{
    if (!ON_MAIN())
        return ((F0)g_forig[66])(fx);
    fpu_track();
    rf(x_f0, 12, 66, fx, 0, 0, 0);
    return D3D_OK;
}
static HRESULT WINAPI e_end(void *fx)
{
    if (!ON_MAIN())
        return ((F0)g_forig[67])(fx);
    fpu_track();
    rf(x_f0, 12, 67, fx, 0, 0, 0);
    shadows_lost();
    return D3D_OK;
}
static HRESULT WINAPI e_applyblk(void *fx, DWORD h)
{
    if (!ON_MAIN())
        return ((F1)g_forig[75])(fx, h);
    fpu_track();
    rf(x_f1, 16, 75, fx, h, 0, 0);
    return D3D_OK;
}

static HRESULT WINAPI e_setsm(void *fx, void *mgr)
{
    if (!ON_MAIN())
        return ((F1)g_forig[71])(fx, (DWORD)(uintptr_t)mgr);
    q_sync(R_ARG);
    HRESULT hr = ((F1)g_forig[71])(fx, (DWORD)(uintptr_t)mgr);
    if (mgr)
        dt_off_req("ID3DXEffectStateManager");
    return hr;
}

#define PD_BITS 12
#define PD_N (1u << PD_BITS)
typedef struct { void *fx; DWORD h; uint32_t d[11]; } PD;
static PD g_pd[PD_N];
static uint32_t g_npd;

static HRESULT WINAPI e_pdesc(void *fx, DWORD h, uint32_t *out)
{
    typedef HRESULT(WINAPI *G)(void *, DWORD, uint32_t *);
    if (!ON_MAIN() || !out)
        return ((G)g_forig[4])(fx, h, out);
    uint32_t k = (((uint32_t)(uintptr_t)fx ^ (h * 2654435761u)) * 2654435761u) >> (32 - PD_BITS);
    for (;; k = (k + 1) & (PD_N - 1)) {
        PD *e = &g_pd[k];
        if (e->fx == fx && e->h == h) {
            if (!g_verify) {
                memcpy(out, e->d, 44);
                return D3D_OK;
            }
            q_sync(R_VERIFY);
            HRESULT hr = ((G)g_forig[4])(fx, h, out);
            if (hr != D3D_OK || memcmp(out, e->d, 44))
                g_bad_pdesc++;
            return hr;
        }
        if (!e->fx)
            break;
    }
    q_sync(R_PDESC);
    HRESULT hr = ((G)g_forig[4])(fx, h, out);
    if (hr == D3D_OK && g_npd < PD_N / 2) {
        g_pd[k].fx = fx;
        g_pd[k].h = h;
        memcpy(g_pd[k].d, out, 44);
        g_npd++;
    }
    return hr;
}

static void fx_forget(void *fx)
{
    static PD keep[PD_N / 2];
    uint32_t n = 0;
    for (uint32_t i = 0; i < PD_N; i++)
        if (g_pd[i].fx && g_pd[i].fx != fx)
            keep[n++] = g_pd[i];
    memset(g_pd, 0, sizeof g_pd);
    g_npd = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (((uint32_t)(uintptr_t)keep[i].fx ^ (keep[i].h * 2654435761u)) * 2654435761u) >> (32 - PD_BITS);
        while (g_pd[k].fx)
            k = (k + 1) & (PD_N - 1);
        g_pd[k] = keep[i];
        g_npd++;
    }
    int j = 0;
    for (int i = 0; i < g_npc; i++)
        if (g_pc[i].fx != fx)
            g_pc[j++] = g_pc[i];
    g_npc = j;
    for (int i = 0; i < g_nfxi; i++)
        if (g_fxi[i].fx == fx)
            g_fxi[i].fx = NULL, g_fxi[i].tech_ok = 0;
}

static ULONG WINAPI e_release(void *fx)
{
    if (!ON_MAIN())
        return ((Ref_t)g_forig[2])(fx);
    ULONG c = ((Ref_t)g_forig[1])(fx);
    if (c <= 2)
        q_sync(R_FXREL);
    ((Ref_t)g_forig[2])(fx);
    ULONG n = ((Ref_t)g_forig[2])(fx);
    if (!n)
        fx_forget(fx);
    return n;
}

static void *const DEV_HOOK[119] = {
      0, 0, 0, 0, 0, S_, 0, 0, 0, 0,
      S_, 0, 0, (void *)h_createsc, (void *)h_getsc_, 0, (void *)h_reset, (void *)h_present, (void *)h_getbb, 0,
      S_, S_, S_, (void *)h_createtex, (void *)h_createvoltex, (void *)h_createcube, (void *)h_createvb,
    (void *)h_createib, (void *)h_creatert, (void *)h_createds,
      S_, S_, S_, S_, (void *)h_stretch, (void *)h_colorfill, (void *)h_createoff, (void *)h_setrt,
    (void *)h_getrt, (void *)h_setds,
      (void *)h_getds, (void *)h_beginscene, (void *)h_endscene, (void *)h_clear, (void *)h_setxf, S_,
    (void *)h_mulxf, (void *)h_setvp, (void *)h_getvp, (void *)h_setmat,
      S_, (void *)h_setlight, S_, (void *)h_lighten, S_, (void *)h_setclip, S_, (void *)h_rs, S_,
    (void *)h_createsb,
      (void *)h_beginsb, (void *)h_endsb, (void *)h_setclipst, S_, S_, (void *)h_tex, S_, (void *)h_tss, S_,
    (void *)h_ss,
      S_, S_, S_, (void *)h_setpal, S_, (void *)h_setsc, (void *)h_getsc, S_, S_, (void *)h_npatch,
      S_, (void *)h_dp, (void *)h_dip, (void *)h_dpup, (void *)h_dipup, S_, 0, (void *)h_decl, S_,
    (void *)h_fvf,
      S_, 0, (void *)h_vs, S_, (void *)h_vsf, S_, (void *)h_vsi, S_, (void *)h_vsb, S_,
      (void *)h_stream, S_, (void *)h_freq, S_, (void *)h_ib, S_, 0, (void *)h_ps, S_, (void *)h_psf,
      S_, (void *)h_psi, S_, (void *)h_psb, S_, S_, S_, S_, (void *)h_createquery};
static void *const VB_HOOK[14] = {[11] = (void *)h_vblock, [12] = (void *)h_vbunlock};
static void *const IB_HOOK[14] = {[11] = (void *)h_iblock, [12] = (void *)h_ibunlock};

static void *const TEX_HOOK[22] = {[11] = S_, [16] = S_, [18] = (void *)h_texsurf, [19] = S_, [21] = S_};
static void *const CUBE_HOOK[22] = {[11] = S_, [16] = S_, [18] = (void *)h_cubesurf, [19] = S_, [21] = S_};
static void *const VOLTEX_HOOK[22] = {[11] = S_, [16] = S_, [18] = (void *)h_vollevel, [19] = S_, [21] = S_};
static void *const SURF_HOOK[17] = {[13] = S_, [15] = S_};
static void *const VOL_HOOK[11] = {[9] = S_};
static void *const SB_HOOK[6] = {[4] = (void *)h_sbcapture, [5] = (void *)h_sbapply};
static void *const Q_HOOK[8] = {[6] = (void *)h_qissue, [7] = S_};
static void *const SC_HOOK[10] = {[3] = (void *)h_scpresent, [4] = S_, [5] = (void *)h_scbb};
static void *const FX_HOOK[79] = {
      0, 0, (void *)e_release, S_, (void *)e_pdesc, S_, S_, S_, S_, S_,
      S_, S_, S_, S_, S_, S_, S_, S_, S_, S_,
      (void *)e_value, S_, (void *)e_bool, S_, (void *)e_barr, S_, (void *)e_int, S_, (void *)e_iarr, S_,
      (void *)e_float, S_, (void *)e_farr, S_, (void *)e_vec, S_, (void *)e_varr, S_, (void *)e_mtx, S_,
      (void *)e_marr, S_, (void *)e_mparr, S_, (void *)e_mtxT, S_, (void *)e_mTarr, S_, (void *)e_mTparr, S_,
      (void *)e_string, S_, (void *)e_tex, S_, S_, S_, (void *)e_range, S_, (void *)e_tech, S_,
      S_, S_, S_, (void *)e_begin, (void *)e_beginpass, (void *)e_commit, (void *)e_endpass, (void *)e_end, 0,
    S_,
      S_, (void *)e_setsm, S_, S_, S_, (void *)e_applyblk, S_, S_, (void *)e_raw};
static void *const *const HOOKS[T_N] = {DEV_HOOK, VB_HOOK,  IB_HOOK, TEX_HOOK, CUBE_HOOK, VOLTEX_HOOK,
                                        SURF_HOOK, VOL_HOOK, SB_HOOK, Q_HOOK,   SC_HOOK,   FX_HOOK};

static void worker_idle(uint8_t *rd)
{
    uint64_t end = qpc() + g_spin_ticks;
    while (g_pub == rd && qpc() < end)
        for (int k = 0; k < 16; k++)
            _mm_pause();
    if (g_pub != rd)
        return;
    InterlockedExchange(&g_wsleep, 1);
    if (g_pub == rd && !g_quit) {
        if (p_wait) {
            uint8_t *cmp = rd;
            p_wait((volatile void *)&g_pub, &cmp, sizeof cmp, 100);
        } else
            WaitForSingleObject(g_ev_work, 100);
    }
    InterlockedExchange(&g_wsleep, 0);
}

static DWORD WINAPI worker(LPVOID unused)
{
    (void)unused;
    uint8_t *rd = g_ring;
    while (!g_quit) {
        uint8_t *pub = g_pub;
        if (rd == pub) {
            worker_idle(rd);
            continue;
        }
        uint64_t t0 = qpc();
        while (rd != pub)
            rd = (*(Exec *)rd)(rd);
        InterlockedExchangePointer((void *volatile *)&g_rd, rd);
        if (g_mwait) {
            if (p_wake)
                p_wake((void *)&g_rd);
            else
                SetEvent(g_ev_main);
        }
        g_work_ticks += qpc() - t0;
    }
    return 0;
}

typedef void *(WINAPI *Create9_t)(UINT);
typedef HRESULT(WINAPI *CreateDev_t)(void *, UINT, DWORD, HWND, DWORD, void *, void **);
static FARPROC(WINAPI *o_gpa)(HMODULE, LPCSTR);
static Create9_t o_create9;
static CreateDev_t o_createdev;

static HRESULT WINAPI h_createdev(void *d3d, UINT ad, DWORD type, HWND w, DWORD fl, void *pp, void **out)
{
    HRESULT hr = o_createdev(d3d, ad, type, w, fl | CREATE_MULTITHREADED, pp, out);
    if (hr == D3D_OK && out) {
        g_mtdev = *out;
        tlog("d3d thread: device %p created multithreaded (game flags %lx)", *out, (unsigned long)fl);
    }
    return hr;
}

static void *WINAPI h_create9(UINT sdk)
{
    void *d3d = o_create9(sdk);
    if (d3d && !o_createdev) {
        void *f = (*(void ***)d3d)[16];
        if (hook_create((uintptr_t)f, (void *)h_createdev, (void **)&o_createdev) && MH_EnableHook(f) == MH_OK)
            tlog("d3d thread: IDirect3D9::CreateDevice hooked");
    }
    return d3d;
}

static int system_runtime(HMODULE m)
{
    char path[MAX_PATH], sys[MAX_PATH];
    if (GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version"))
        return 0;
    if (!GetModuleFileNameA(m, path, MAX_PATH))
        return 1;
    char *b = path;
    for (char *q = path; *q; q++)
        if (*q == '\\' || *q == '/')
            b = q;
    *b = 0;
    UINT n = GetSystemWow64DirectoryA(sys, MAX_PATH);
    if (n && n < MAX_PATH && !lstrcmpiA(path, sys))
        return 1;
    n = GetSystemDirectoryA(sys, MAX_PATH);
    return n && n < MAX_PATH && !lstrcmpiA(path, sys);
}

static FARPROC WINAPI h_gpa(HMODULE m, LPCSTR name)
{
    FARPROC p = o_gpa(m, name);
    if (p && !IS_INTRESOURCE(name) && !lstrcmpA(name, "Direct3DCreate9") && g_armed) {
        if (arena_dinput8_loaded()) {
            g_armed = 0;
            tlog("d3d thread: BFME Arena active in dinput8.dll - off");
            return p;
        }
        if (system_runtime(m)) {
            g_armed = 0;
            tlog("d3d thread: Windows' own Direct3D 9 runtime (method table inside the device) - off");
            return p;
        }
        o_create9 = (Create9_t)(void *)p;
        return (FARPROC)(void *)h_create9;
    }
    return p;
}

void dt_reldev_c(void)
{
    if (g_on && tid_now() == g_tid)
        dt_off_now("device released");
}

void d3dthread_exit(void)
{
    if (!g_on)
        return;
    InterlockedExchange(&g_exiting, 1);
    if (tid_now() != g_tid)
        return;
    uint8_t *want = g_pub;
    if (g_rd != want)
        wait_rd(NULL, want);
    if (!g_on)
        return;
    g_on = 0;
    InterlockedExchange(&g_quit, 1);
    if (p_wake)
        p_wake((void *)&g_pub);
    else if (g_ev_work)
        SetEvent(g_ev_work);
    tlog("d3d thread: off (the process exits)");
}

void *o_reldev;
void dt_reldev_hook(void);
__asm__(".intel_syntax noprefix\n"
        ".globl _dt_reldev_hook\n"
        "_dt_reldev_hook:\n"
        "  push ecx\n"
        "  push edx\n"
        "  call _dt_reldev_c\n"
        "  pop edx\n"
        "  pop ecx\n"
        "  jmp dword ptr [_o_reldev]\n"
        ".att_syntax\n");

int cpu_cores(void)
{
    typedef BOOL(WINAPI *GLPI)(SYSTEM_LOGICAL_PROCESSOR_INFORMATION *, DWORD *);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    GLPI f = (GLPI)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetLogicalProcessorInformation");
    DWORD len = 0;
    if (!f || f(NULL, &len) || GetLastError() != ERROR_INSUFFICIENT_BUFFER || !len)
        return (int)si.dwNumberOfProcessors;
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *b = HeapAlloc(GetProcessHeap(), 0, len);
    int n = 0;
    if (b && f(b, &len))
        for (DWORD i = 0; i < len / sizeof *b; i++)
            n += b[i].Relationship == RelationProcessorCore;
    if (b)
        HeapFree(GetProcessHeap(), 0, b);
    if (!n)
        n = (int)si.dwNumberOfProcessors;

    DWORD_PTR pm, sm;
    if (GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm) && pm) {
        int k = __builtin_popcount((unsigned)pm);
        if (k < n)
            n = k;
    }
    return n;
}

int d3dthread_startup(void)
{
    int cores = cpu_cores();
    if (cores < 3) {
        tlog("d3d thread: %d CPU cores - off", cores);
        g_cfg.d3d_thread = 0;
        return 0;
    }
    g_verify = g_cfg.d3d_thread == 2;
    o_gpa = (FARPROC(WINAPI *)(HMODULE, LPCSTR))iat_patch("kernel32.dll", "GetProcAddress", (void *)h_gpa);
    if (!o_gpa) {
        tlog("d3d thread: GetProcAddress import not found - off");
        g_cfg.d3d_thread = 0;
        return 0;
    }
    if (!hook_create(VA_RELEASE_DEVICE, (void *)dt_reldev_hook, &o_reldev))
        tlog("d3d thread: device release not hooked");
    fxprobe_install();
    InitializeCriticalSection(&g_vtcs);
    InitializeCriticalSection(&g_dyncs);
    g_armed = 1;
    tlog("d3d thread: armed (%d cores%s)", cores, g_verify ? ", verify" : "");
    return 1;
}

void d3dthread_effect(void *fx)
{
    if (!g_armed || !fx)
        return;
    void **vt = *(void ***)fx;
    if (!g_fxvt) {
        g_fxvt = vt;
        memcpy(g_forig, vt, sizeof g_forig);
    } else if (vt != g_fxvt && !vt_find(vt)) {
        g_fx_other = 1;
        if (g_on)
            dt_off_req("a second ID3DXEffect vtable");
    }
}

static int in_module(void *p, HMODULE m)
{
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery(p, &mbi, sizeof mbi) && (HMODULE)mbi.AllocationBase == m;
}

static void discover(void)
{
    typedef HRESULT(WINAPI *CB)(void *, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);
    typedef HRESULT(WINAPI *CT)(void *, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *);
    static const DWORD buf[][2] = {{0, 1}, {8, 1}, {0, 0}, {8, 0}, {0x208, 0}, {0, 2}};
    static const DWORD tex[][2] = {{0, 1}, {0, 0}, {1, 0}, {0x200, 0}, {0, 2}, {0, 3}};
    void *o, *s;
    for (unsigned i = 0; i < 6; i++) {
        o = NULL;
        if (((CB)g_dorig[26])(g_dev, 256, buf[i][0], 0, buf[i][1], &o, NULL) == D3D_OK && o) {
            seen(o, T_VB);
            release(o);
        }
        o = NULL;
        if (((CB)g_dorig[27])(g_dev, 256, buf[i][0], 101, buf[i][1], &o, NULL) == D3D_OK && o) {
            seen(o, T_IB);
            release(o);
        }
    }
    for (unsigned i = 0; i < 6; i++) {
        o = s = NULL;
        if (((CT)g_dorig[23])(g_dev, 4, 4, 1, tex[i][0], 21, tex[i][1], &o, NULL) == D3D_OK && o) {
            seen(o, T_TEX);
            if (((HRESULT(WINAPI *)(void *, UINT, void **))vt_orig(o, 18))(o, 0, &s) == D3D_OK && s) {
                seen(s, T_SURF);
                release(s);
            }
            release(o);
        }
    }
    o = s = NULL;
    if (((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[25])(
            g_dev, 4, 1, 0, 21, 1, &o, NULL) == D3D_OK && o) {
        seen(o, T_CUBE);
        if (((HRESULT(WINAPI *)(void *, DWORD, UINT, void **))vt_orig(o, 18))(o, 0, 0, &s) == D3D_OK && s) {
            seen(s, T_SURF);
            release(s);
        }
        release(o);
    }
    o = s = NULL;
    if (((HRESULT(WINAPI *)(void *, UINT, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **, HANDLE *))g_dorig[24])(
            g_dev, 4, 4, 4, 1, 0, 21, 1, &o, NULL) == D3D_OK && o) {
        seen(o, T_VOLTEX);
        if (((HRESULT(WINAPI *)(void *, UINT, void **))vt_orig(o, 18))(o, 0, &s) == D3D_OK && s) {
            seen(s, T_VOL);
            release(s);
        }
        release(o);
    }
    for (DWORD pool = 0; pool <= 2; pool += 2) {
        s = NULL;
        if (((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, void **, HANDLE *))g_dorig[36])(
                g_dev, 4, 4, 21, pool, &s, NULL) == D3D_OK && s) {
            seen(s, T_SURF);
            release(s);
        }
    }
    s = NULL;
    if (((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, BOOL, void **, HANDLE *))g_dorig[28])(
            g_dev, 4, 4, 21, 0, 0, FALSE, &s, NULL) == D3D_OK && s) {
        seen(s, T_SURF);
        release(s);
    }
    static const DWORD dsf[] = {75, 80};
    for (unsigned i = 0; i < 2; i++) {
        s = NULL;
        if (((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, DWORD, DWORD, BOOL, void **, HANDLE *))g_dorig[29])(
                g_dev, 4, 4, dsf[i], 0, 0, TRUE, &s, NULL) == D3D_OK && s) {
            seen(s, T_SURF);
            release(s);
            break;
        }
    }
    o = NULL;
    if (((HRESULT(WINAPI *)(void *, DWORD, void **))g_dorig[59])(g_dev, 1, &o) == D3D_OK && o) {
        seen(o, T_SB);
        release(o);
    }
    o = NULL;
    if (((HRESULT(WINAPI *)(void *, DWORD, void **))g_dorig[118])(g_dev, 8, &o) == D3D_OK && o) {
        seen(o, T_QUERY);
        release(o);
    }
    o = s = NULL;
    if (((HRESULT(WINAPI *)(void *, UINT, void **))g_dorig[14])(g_dev, 0, &o) == D3D_OK && o) {
        seen(o, T_SC);
        if (((HRESULT(WINAPI *)(void *, UINT, DWORD, void **))vt_orig(o, 5))(o, 0, 0, &s) == D3D_OK && s) {
            seen(s, T_SURF);
            release(s);
        }
        release(o);
    }
    s = NULL;
    if (((HRESULT(WINAPI *)(void *, UINT, UINT, DWORD, void **))g_dorig[18])(g_dev, 0, 0, 0, &s) == D3D_OK && s) {
        seen(s, T_SURF);
        release(s);
    }
}

void d3dthread_device(void *dev)
{
    if (!g_armed || g_on)
        return;
    g_armed = 0;
    if (!dev || dev != g_mtdev) {
        tlog("d3d thread: the device %p was not created multithreaded - off", dev);
        return;
    }
    HMODULE fxm = GetModuleHandleA("d3dx9_27.dll");
    if (!g_fxvt || g_fx_other || !fxm || !in_module(g_forig[65], fxm) || !in_module(g_forig[4], fxm)) {
        tlog("d3d thread: no usable ID3DXEffect vtable (%p) - off", (void *)g_fxvt);
        return;
    }
    g_ring = VirtualAlloc(NULL, RING_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_data = VirtualAlloc(NULL, DATA_BYTES + GUARD_BYTES, MEM_RESERVE, PAGE_NOACCESS);
    if (g_data && !VirtualAlloc(g_data, DATA_BYTES, MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(g_data, 0, MEM_RELEASE);
        g_data = NULL;
    }
    g_thunks = VirtualAlloc(NULL, 16 * SYNC_MAX, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_ring || !g_data || !g_thunks || !AddVectoredExceptionHandler(1, dt_guard)) {
        tlog("d3d thread: out of memory - off");
        return;
    }
    g_rend = g_ring + RING_BYTES;
    g_w = g_wpub = g_pub = g_rd = g_ring;
    g_wlim = g_rend - 4;
    g_dw = g_drel = g_data;
    g_dend = g_data + DATA_BYTES;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_spin_ticks = (uint64_t)f.QuadPart / 33000;
    g_stuck_ticks = (uint64_t)f.QuadPart * 5;
    g_exit_ticks = (uint64_t)f.QuadPart * 2;
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    if (kb) {
        p_wait = (WaitAddr_t)(void *)GetProcAddress(kb, "WaitOnAddress");
        p_wake = (WakeAddr_t)(void *)GetProcAddress(kb, "WakeByAddressSingle");
    }
    if (!p_wait || !p_wake) {
        p_wait = NULL;
        p_wake = NULL;
        g_ev_work = CreateEventA(NULL, FALSE, FALSE, NULL);
        g_ev_main = CreateEventA(NULL, FALSE, FALSE, NULL);
    }
    g_dev = dev;
    g_tid = g_main_tid ? g_main_tid : GetCurrentThreadId();
    memcpy(g_dorig, *(void ***)dev, sizeof g_dorig);
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(g_dorig[17], &mbi, sizeof mbi) && mbi.Type == MEM_IMAGE) {
        uint8_t *b = (uint8_t *)mbi.AllocationBase;
        IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
        g_rt_lo = (uintptr_t)b;
        g_rt_size = nt->OptionalHeader.SizeOfImage;
    }
    if (!g_rt_size) {
        tlog("d3d thread: the runtime module of the device is unknown - off");
        return;
    }
    if (!VirtualQuery(*(void ***)dev, &mbi, sizeof mbi) || mbi.Type != MEM_IMAGE ||
        (uintptr_t)mbi.AllocationBase != g_rt_lo) {
        tlog("d3d thread: the device's method table %p is not in the runtime image - off", *(void **)dev);
        return;
    }
    discover();
    if (!vt_patch(*(void ***)dev, T_DEV) || !vt_patch(g_fxvt, T_FX)) {
        tlog("d3d thread: vtables not patched - off");
        return;
    }
    shadows_init();
    g_worker = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!g_worker) {
        tlog("d3d thread: no worker thread - off");
        return;
    }
    SetThreadPriority(g_worker, THREAD_PRIORITY_ABOVE_NORMAL);
    MemoryBarrier();
    g_on = 1;
    tlog("d3d thread: on - device %p (runtime %08lx+%lx), effect vtable %p, %d vtables, %d synchronous slots, %s",
         dev, (unsigned long)g_rt_lo, (unsigned long)g_rt_size, (void *)g_fxvt, (int)g_nvts, g_nse,
         p_wait ? "WaitOnAddress" : "events");
}

void d3dthread_report(int frames)
{
    if (!g_on || frames <= 0)
        return;
    static uint32_t l_cmd, l_filt, l_up, l_pin, l_wake, l_full, l_over, l_sync[R_N], l_fail, l_bp;
    static uint64_t l_bytes, l_upb, l_canb, l_st, l_wt;
    double fr = frames;
    char buf[400];
    int n = 0;
    uint32_t ns = 0;
    for (int r = 0; r < R_N; r++) {
        uint32_t v = g_nsync[r] - l_sync[r];
        l_sync[r] += v;
        ns += v;
        if (v && n < (int)sizeof buf - 40)
            n += snprintf(buf + n, sizeof buf - n, " %s %.1f", RNAME[r], v / fr);
    }
    buf[n] = 0;
    uint64_t bytes = g_bytes, upb = g_upbytes, canb = g_canbytes, st = g_sync_ticks, wt = g_work_ticks;
    tlog("d3d thread: %.0f cmds/frame (%.0f KB), %.0f dropped, %.0f uploads (%.0f KB, canary %.1f KB), %.0f pins | "
         "syncs %.1f/frame (%s ) wait %.2f ms | worker %.2f ms, %.0f wakes, %.1f ring full, %u overruns",
         (g_ncmd - l_cmd) / fr, (bytes - l_bytes) / 1024.0 / fr, (g_nfilt - l_filt) / fr, (g_nup - l_up) / fr,
         (upb - l_upb) / 1024.0 / fr, (canb - l_canb) / 1024.0 / fr, (g_npin - l_pin) / fr, ns / fr, buf,
         (double)(st - l_st) * g_qpc_ms / fr, (double)(wt - l_wt) * g_qpc_ms / fr, (g_nwake - l_wake) / fr,
         (g_nfull - l_full) / fr, g_nover - l_over);
    l_canb = canb;
    l_full = g_nfull;
    l_over = g_nover;
    l_cmd = g_ncmd;
    l_filt = g_nfilt;
    l_up = g_nup;
    l_pin = g_npin;
    l_wake = g_nwake;
    l_bytes = bytes;
    l_upb = upb;
    l_st = st;
    l_wt = wt;

    n = 0;
    static uint32_t l_se[SYNC_MAX];
    for (int i = 0; i < g_nse && n < (int)sizeof buf - 40; i++) {
        uint32_t v = g_se[i].n - l_se[i];
        l_se[i] += v;
        if (v * 10 >= (uint32_t)frames)
            n += snprintf(buf + n, sizeof buf - n, " %s:%d %.1f", TNAME[g_se[i].type], g_se[i].slot, v / fr);
    }
    if (n) {
        buf[n] = 0;
        tlog("d3d thread: synchronous methods/frame:%s", buf);
    }
    if (g_nfail != l_fail) {
        tlog("d3d thread: %u failed replayed calls (last %s:%u hr %08lx)", g_nfail - l_fail,
             TNAME[(g_fail_id >> 8) % T_N], g_fail_id & 0xff, (unsigned long)g_fail_hr);
        l_fail = g_nfail;
    }
    if (g_verify)
        tlog("d3d thread verify: passes %u, param desc %u, getters %u, dropped stream/index %u mismatches (total)",
             g_bad_passes, g_bad_pdesc, g_bad_get, g_bad_stream);
    else if (g_bad_passes != l_bp)
        tlog("d3d thread: Begin pass count MISMATCH x%u (total)", g_bad_passes);
    l_bp = g_bad_passes;
}

static const struct { void *f; const char *n; } XNAME[] = {
    {(void *)x_wrap, "wrap"}, {(void *)x_fpu, "fpu"}, {(void *)x_unpin, "unpin"}, {(void *)x_d0, "dev0"},
    {(void *)x_d1, "dev1"}, {(void *)x_d2, "dev2"}, {(void *)x_d3, "dev3"}, {(void *)x_d4, "dev4"},
    {(void *)x_d6, "dev6"}, {(void *)x_dp0, "devp0"}, {(void *)x_dp1, "devp1"}, {(void *)x_dc, "consts"},
    {(void *)x_chkstream, "chkstream"}, {(void *)x_chkib, "chkib"}, {(void *)x_clear, "clear"},
    {(void *)x_dpup, "dpup"}, {(void *)x_dipup, "dipup"}, {(void *)x_stretch, "stretch"}, {(void *)x_fill, "fill"},
    {(void *)x_up, "upload"}, {(void *)x_obj0, "obj0"}, {(void *)x_obj1, "obj1"}, {(void *)x_f0, "fx0"},
    {(void *)x_f1, "fx1"}, {(void *)x_f2, "fx2"}, {(void *)x_f3, "fx3"}, {(void *)x_fp, "fxp"}, {(void *)x_fa, "fxa"},
    {(void *)x_fpa, "fxpa"}, {(void *)x_fraw, "fxraw"}, {(void *)x_begin, "begin"},
};

static int code_name(uintptr_t a, char *out, int cap)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (a < 0x10000 || !VirtualQuery((void *)a, &mbi, sizeof mbi) || mbi.Type != MEM_IMAGE ||
        !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return 0;
    char path[MAX_PATH];
    HMODULE m = (HMODULE)mbi.AllocationBase;
    if (!GetModuleFileNameA(m, path, MAX_PATH))
        return 0;
    const char *b = path;
    for (const char *q = path; *q; q++)
        if (*q == '\\' || *q == '/')
            b = q + 1;
    snprintf(out, cap, "%s+%lx", b, (unsigned long)(a - (uintptr_t)m));
    return 1;
}

static void scan_stack(const char *who, uintptr_t eip, uintptr_t esp, int words)
{
    char line[900], nm[96];
    int n = snprintf(line, sizeof line, "d3d thread stuck: %s eip ", who);
    if (!code_name(eip, nm, sizeof nm))
        snprintf(nm, sizeof nm, "%08lx", (unsigned long)eip);
    n += snprintf(line + n, sizeof line - n, "%s, stack:", nm);
    int found = 0;
    uintptr_t reg_lo = 0, reg_hi = 0;
    for (int i = 0; i < words && found < 24 && n < (int)sizeof line - 100; i++) {
        uintptr_t v;
        uintptr_t at = esp + 4 * (uintptr_t)i;
        if (at < reg_lo || at + sizeof(uintptr_t) > reg_hi) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((const void *)at, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
                (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0)
                break;
            reg_lo = (uintptr_t)mbi.BaseAddress;
            reg_hi = reg_lo + mbi.RegionSize;
            if (at + sizeof(uintptr_t) > reg_hi)
                break;
        }
        v = *(volatile uintptr_t *)at;
        if (code_name(v, nm, sizeof nm)) {
            n += snprintf(line + n, sizeof line - n, " %s", nm);
            found++;
        }
    }
    tlog("%s", line);
}

static void dt_dump_stuck(void)
{
    uint8_t *c = g_rd;
    const char *name = "?";
    for (unsigned i = 0; i < sizeof XNAME / sizeof XNAME[0]; i++)
        if (*(void **)c == XNAME[i].f)
            name = XNAME[i].n;
    const uint32_t *w = (const uint32_t *)c;
    tlog("d3d thread stuck: command %s (%08lx) args %08lx %08lx %08lx %08lx; main waits: %s, thunk %d (%s:%d)", name,
         (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3], (unsigned long)w[4],
         g_sync_why >= 0 && g_sync_why < R_N ? RNAME[g_sync_why] : "-", g_sync_idx,
         g_sync_idx >= 0 ? TNAME[g_se[g_sync_idx].type % T_N] : "-", g_sync_idx >= 0 ? g_se[g_sync_idx].slot : -1);
    uintptr_t esp;
    __asm__ volatile("movl %%esp, %0" : "=r"(esp));
    scan_stack("main", (uintptr_t)dt_dump_stuck, esp, 4096);
    if (g_worker && SuspendThread(g_worker) != (DWORD)-1) {
        CONTEXT ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(g_worker, &ctx))
            scan_stack("worker", ctx.Eip, ctx.Esp, 4096);
        ResumeThread(g_worker);
    }
}
