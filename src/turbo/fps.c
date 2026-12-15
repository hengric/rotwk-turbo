#include "turbo.h"
#include <stdio.h>
#include <string.h>

#define VA_ENGINE       0x00de4324u
#define VA_THE_LOGIC    0x00de412cu
#define VA_SCHED        0x00632601u
#define VA_NEWTICK      0x0063252fu
#define VA_PRE_FN       0x006251a3u
#define VA_INTERP_FN    0x0063256fu
#define VA_LIMITER_ON   0x00de4320u
#define VA_FRAME_MS     0x00dc7a8cu
#define VA_SETMS        0x0044bf5cu
#define VA_SYNC_ADD     0x0044b8ddu
#define VA_SYNC_MOV     0x0044b911u
#define VA_SCROLL_SLOT  0x00bdd4ecu
#define VA_SCROLL_FN    0x0048c774u
#define VA_STORE_JE     0x0082298fu
#define VA_STORE_JMP    0x00823277u
#define VA_STORE_UPDATE 0x00822e43u
#define VA_SWAY         0x00673494u
#define VA_XFORM_WIN    0x006716ddu
#define ENG_COUNTER 0x34
#define ENG_INTERP  0x3c
#define ENG_DISPATCH (0x98 / 4)

int g_fps;
uint8_t g_fps_seen;
int g_fps_sync_ms = 33;
int g_fps_client = 30;
int g_fps_window = 6;
float g_fps_scroll = 1.0f;
float g_fps_scroll_tmp[2];
void *g_fps_scroll_orig = (void *)VA_SCROLL_FN;

static int g_live;
static int g_max_steps = 2;
static double g_slip = 1.10;
static volatile LONG n_slip;
static double g_stock_ms = 33.0, g_slot_ms = 33.0, g_tick_ms = 165.0;
static double g_t0;
static int g_t0_ok, g_pend;
static double g_draw_t, g_prev_draw_t, g_dt = 33.0;
static double g_last_dt = 33.0;
static volatile LONG n_pfx, n_pfx_skip;
static double g_base;
static int g_base_ok;
static int g_req_ms = 33;
static double g_sync_acc, g_lim_acc;
static unsigned long g_calls, g_calls_seen;
static volatile LONG n_ticks, n_self, n_idle, n_held, n_resync, n_frames, n_sync_ms;

static inline double ms_now(void) { return (double)qpc() * g_qpc_ms; }
static inline int limiter_on(void) { return *(volatile uint8_t *)VA_LIMITER_ON != 0; }

static int nominal_ms(void)
{
    int ms = (g_req_ms * 30 + g_fps / 2) / g_fps;
    return ms < 1 ? 1 : ms;
}

static void run_step(uint8_t *eng, int n)
{
    uint8_t *logic = *(uint8_t **)VA_THE_LOGIC;
    if (!logic)
        return;
    *(int *)(eng + ENG_COUNTER) = n;
    uint32_t frame = *(uint32_t *)(logic + 0x40);
    ((void(__cdecl *)(uint32_t))VA_PRE_FN)(frame * 10 + (uint32_t)n - 1);
    ((void(THISCALL *)(uint8_t *))VA_INTERP_FN)(eng);
    ((void(THISCALL *)(uint8_t *, int))(*(void ***)eng)[ENG_DISPATCH])(eng, n);
}

int __cdecl fps_sched(uint8_t *eng)
{
    int c = *(int *)(eng + ENG_COUNTER);
    g_calls++;
    if (c == 2)
        g_fps_seen = 1;
    if (!limiter_on() || c < 2) {
        g_live = 0;
        g_t0_ok = 0;
        g_pend = 0;
        if (c >= 6 || c < 2)
            g_fps_seen = 0;
        return 1;
    }
    double now = ms_now();
    g_live = 1;
    if (!g_t0_ok) {
        g_t0 = now - (c >= 6 ? g_tick_ms : (c - 1) * g_slot_ms);
        g_t0_ok = 1;
        g_pend = 0;
    }
    double lead = 0.5 * (g_dt < g_slot_ms ? g_dt : g_slot_ms);
    double t = now - g_t0 + lead;

    int slip = g_dt <= g_slot_ms * g_slip;
    if (c >= 6) {
        int held = g_pend && c > 6;
        if (held) {
            g_t0 -= g_tick_ms;
            t += g_tick_ms;
            n_held++;
        }
        g_pend = 0;
        if (t < g_tick_ms) {
            n_idle++;
            timing_idle_update();
            return 0;
        }
        double late = t - g_tick_ms;
        g_t0 += g_tick_ms;
        if (held)
            g_t0 = now;
        else if (late > 2 * g_tick_ms) {
            g_t0 = now;
            n_resync++;
        } else if (slip && late >= g_slot_ms) {
            g_t0 = now;
            n_slip++;
        }
        g_pend = 1;
        g_fps_seen = 0;
        return 1;
    }
    g_pend = 0;
    int due = c;
    while (due < 6 && t >= (due - 1) * g_slot_ms)
        due++;
    if (due == c) {
        n_idle++;
        timing_idle_update();
        return 0;
    }
    if (due > c + 1 && slip) {
        due = c + 1;
        g_t0 = now - (due - 2) * g_slot_ms;
        n_slip++;
    }
    if (due > c + g_max_steps)
        due = c + g_max_steps;
    for (int n = c + 1; n < due; n++) {
        run_step(eng, n);
        n_self++;
    }
    return 1;
}

int fps_limit(int limit)
{
    if (limit < 2)
        return limit;
    g_stock_ms = g_slot_ms = limit;
    g_tick_ms = 5.0 * limit;
    g_lim_acc += (double)limit * 30.0 / g_fps;
    int ms = (int)g_lim_acc;
    g_lim_acc -= ms;
    return ms < 1 ? 1 : ms;
}

typedef struct {
    double t;
    float dt, s;
    uint8_t c, flags;
    uint16_t sync;
} FpsRec;
#define FPS_RING 16384
static FpsRec *g_rec;
static volatile LONG g_rec_w;
static LONG g_rec_r;

static void rec(double now, double dt, int c, double s, int flags)
{
    if (!g_rec)
        return;
    LONG w = g_rec_w;
    FpsRec *r = &g_rec[w & (FPS_RING - 1)];
    r->t = now;
    r->dt = (float)dt;
    r->s = (float)s;
    r->c = (uint8_t)c;
    r->flags = (uint8_t)flags;
    r->sync = (uint16_t)g_fps_sync_ms;
    InterlockedExchange(&g_rec_w, w + 1);
}

void fps_frame(void)
{
    double now = ms_now();
    double raw = g_draw_t != 0.0 ? now - g_draw_t : g_stock_ms, dt = raw;
    g_prev_draw_t = g_draw_t;
    g_draw_t = now;
    int ran = g_calls != g_calls_seen;
    g_calls_seen = g_calls;
    if (dt < 1.0)
        dt = 1.0;
    if (dt > 100.0)
        dt = 100.0;
    g_dt += 0.2 * (dt - g_dt);
    g_last_dt = dt;
    n_frames++;
    uint8_t *eng = *(uint8_t **)VA_ENGINE;
    int c = eng ? *(int *)(eng + ENG_COUNTER) : 0, flags = (g_live ? 1 : 0) | (ran ? 2 : 0);
    if (!limiter_on()) {
        *(int *)VA_FRAME_MS = g_req_ms;
        g_fps_sync_ms = g_req_ms;
        g_fps_scroll = 1.0f;
        g_fps_client = 30;
        g_fps_window = 6;
        g_base_ok = 0;
        n_sync_ms += g_req_ms;
        rec(now, raw, c, -1.0, 0);
        return;
    }
    g_sync_acc += dt * g_req_ms / g_stock_ms;
    int ms = (int)g_sync_acc;
    g_sync_acc -= ms;
    g_fps_sync_ms = ms;
    n_sync_ms += ms;
    *(int *)VA_FRAME_MS = nominal_ms();
    g_fps_scroll = (float)(dt / g_stock_ms);
    g_fps_client = g_fps;
    g_fps_window = (6 * g_fps + 15) / 30;
    double s = -1.0;
    if (!eng)
        ;
    else if (!ran) {
        if (g_base_ok)
            g_base += raw;
    } else if (!g_live)
        g_base_ok = 0;
    else {
        if (g_pend && c == 2) {
            g_base = g_prev_draw_t > 0.0 ? g_prev_draw_t : now - g_stock_ms;
            g_base_ok = 1;
            n_ticks++;
            flags |= 4;
        }
        if (g_base_ok && g_cfg.fps_interp) {
            s = (now - g_base) / g_tick_ms;
            s = s < 0.0 ? 0.0 : s > 1.0 ? 1.0 : s;
            *(float *)(eng + ENG_INTERP) = (float)s;
        } else if (eng)
            s = *(float *)(eng + ENG_INTERP);
    }
    rec(now, raw, c, s, flags);
}

static void rec_flush(void)
{
    static HANDLE file = INVALID_HANDLE_VALUE;
    static char buf[32 * 1024];
    if (!g_rec)
        return;
    if (file == INVALID_HANDLE_VALUE) {
        char path[MAX_PATH];
        lstrcpyA(path, g_dir);
        lstrcatA(path, "turbo_fps.csv");
        file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE)
            return;
        DWORD wr;
        static const char head[] = "t_ms,dt_ms,interp,counter,flags,sync_ms\r\n";
        WriteFile(file, head, sizeof head - 1, &wr, NULL);
    }
    LONG w = g_rec_w;
    if (w - g_rec_r > FPS_RING)
        g_rec_r = w - FPS_RING;
    int len = 0;
    DWORD wr;
    while (g_rec_r != w) {
        FpsRec r = g_rec[g_rec_r++ & (FPS_RING - 1)];
        static double first;
        if (first == 0.0)
            first = r.t;
        len += snprintf(buf + len, sizeof buf - len, "%.3f,%.3f,%.4f,%d,%d,%d\r\n", r.t - first, r.dt, r.s, r.c,
                        r.flags, r.sync);
        if (len > (int)sizeof buf - 128) {
            WriteFile(file, buf, len, &wr, NULL);
            len = 0;
        }
    }
    if (len)
        WriteFile(file, buf, len, &wr, NULL);
}

#define VA_PFX_UPDATE 0x005f5123u
static void(THISCALL *orig_pfx)(void *self);
static double g_pfx_acc;

static void THISCALL hk_pfx(void *self)
{
    if (g_cfg.fps_particles && limiter_on()) {
        g_pfx_acc += g_last_dt;
        if (g_pfx_acc < g_stock_ms - 1.0) {
            n_pfx_skip++;
            return;
        }
        g_pfx_acc -= g_stock_ms;
        if (g_pfx_acc > g_stock_ms)
            g_pfx_acc = g_stock_ms;
        if (g_pfx_acc < 0)
            g_pfx_acc = 0;
    }
    n_pfx++;
    orig_pfx(self);
}

void __cdecl fps_set_ms(int req)
{
    g_req_ms = req < 1 ? 1 : req;
    *(int *)VA_FRAME_MS = limiter_on() ? nominal_ms() : g_req_ms;
}

int __cdecl fps_store_due(void)
{
    static DWORD last;
    DWORD now = timeGetTime();
    if (now - last < 33)
        return 0;
    last = now;
    return 1;
}

__asm__(".intel_syntax noprefix\n"
        ".globl _fps_sched_stub\n"
        "_fps_sched_stub:\n"
        "  push esi\n"
        "  call _fps_sched\n"
        "  add esp, 4\n"
        "  test eax, eax\n"
        "  jz 1f\n"
        "  mov ecx, dword ptr [esi+0x34]\n"
        "  cmp ecx, 6\n"
        "  ret\n"
        "1:\n"
        "  add esp, 4\n"
        "  push edi\n"
        "  push 0x6326f6\n"
        "  ret\n"
        ".globl _fps_newtick_stub\n"
        "_fps_newtick_stub:\n"
        "  xor eax, eax\n"
        "  cmp dword ptr [ecx+0x34], 2\n"
        "  jne 1f\n"
        "  cmp byte ptr [_g_fps_seen], 0\n"
        "  jne 1f\n"
        "  inc eax\n"
        "1:\n"
        "  mov edx, eax\n"
        "  ret\n"
        ".globl _fps_setms_stub\n"
        "_fps_setms_stub:\n"
        "  push ecx\n"
        "  push edx\n"
        "  cvttss2si eax, dword ptr [esp+12]\n"
        "  push eax\n"
        "  call _fps_set_ms\n"
        "  add esp, 4\n"
        "  mov eax, dword ptr [0xdc7a8c]\n"
        "  pop edx\n"
        "  pop ecx\n"
        "  ret 4\n"
        ".globl _fps_scroll_stub\n"
        "_fps_scroll_stub:\n"
        "  mov eax, dword ptr [esp+4]\n"
        "  movss xmm0, dword ptr [eax]\n"
        "  mulss xmm0, dword ptr [_g_fps_scroll]\n"
        "  movss dword ptr [_g_fps_scroll_tmp], xmm0\n"
        "  movss xmm0, dword ptr [eax+4]\n"
        "  mulss xmm0, dword ptr [_g_fps_scroll]\n"
        "  movss dword ptr [_g_fps_scroll_tmp+4], xmm0\n"
        "  mov dword ptr [esp+4], offset _g_fps_scroll_tmp\n"
        "  jmp dword ptr [_g_fps_scroll_orig]\n"
        ".globl _fps_fpt_xmm0\n"
        "_fps_fpt_xmm0:\n"
        "  cvtsi2ss xmm0, dword ptr [_g_fps_window]\n"
        "  ret\n"
        ".globl _fps_fpt_xmm1\n"
        "_fps_fpt_xmm1:\n"
        "  cvtsi2ss xmm1, dword ptr [_g_fps_window]\n"
        "  ret\n"
        ".globl _fps_fpt_xmm2\n"
        "_fps_fpt_xmm2:\n"
        "  cvtsi2ss xmm2, dword ptr [_g_fps_window]\n"
        "  ret\n"
        ".globl _fps_store_stub\n"
        "_fps_store_stub:\n"
        "  push ecx\n"
        "  call _fps_store_due\n"
        "  pop ecx\n"
        "  test eax, eax\n"
        "  jz 1f\n"
        "  mov eax, 0x822e43\n"
        "  jmp eax\n"
        "1:\n"
        "  ret\n"
        ".att_syntax\n");
void fps_sched_stub(void);
void fps_newtick_stub(void);
void fps_setms_stub(void);
void fps_scroll_stub(void);
void fps_store_stub(void);
void fps_fpt_xmm0(void);
void fps_fpt_xmm1(void);
void fps_fpt_xmm2(void);

static int same(uintptr_t va, const uint8_t *expect, int n)
{
    return memcmp((const void *)va, expect, n) == 0;
}

static int put(uintptr_t va, const uint8_t *bytes, int n)
{
    DWORD old;
    if (!VirtualProtect((void *)va, n, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    memcpy((void *)va, bytes, n);
    VirtualProtect((void *)va, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)va, n);
    return 1;
}

static int put_branch(uintptr_t va, uint8_t op, void *to, int n)
{
    uint8_t b[8] = {op, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    int32_t rel = (int32_t)((uintptr_t)to - (va + 5));
    memcpy(b + 1, &rel, 4);
    return put(va, b, n);
}

static int put_ptr(uintptr_t va, const void *p)
{
    return put(va, (const uint8_t *)&p, 4);
}

int fps_install(void)
{
    static const uint8_t sched[6] = {0x8b, 0x4e, 0x34, 0x83, 0xf9, 0x06};
    static const uint8_t exit6[6] = {0x8b, 0x0d, 0xc0, 0x62, 0xdc, 0x00};
    static const uint8_t newtick[11] = {0xa1, 0x0c, 0xf6, 0xd9, 0x00, 0x99, 0xf7, 0x3d, 0x00, 0xa4, 0xec};
    static const uint8_t setms[14] = {0xf3, 0x0f, 0x2c, 0x44, 0x24, 0x04, 0xa3, 0x8c, 0x7a, 0xdc, 0x00, 0xc2, 0x04, 0x00};
    static const uint8_t sync_add[6] = {0x03, 0x05, 0x8c, 0x7a, 0xdc, 0x00};
    static const uint8_t sync_mov[5] = {0xa1, 0x8c, 0x7a, 0xdc, 0x00};
    static const uint8_t store_je[2] = {0x74, 0x10};
    static const uint8_t store_jmp[5] = {0xe9, 0xc7, 0xfb, 0xff, 0xff};
    static const uint8_t sway[8] = {0xf3, 0x0f, 0x2a, 0x0d, 0x0c, 0xf6, 0xd9, 0x00};
    static const uint8_t win[8] = {0xa1, 0x24, 0x43, 0xde, 0x00, 0xdb, 0x40, 0x38};
    int fps = g_cfg.fps;
    if (fps == 1) {
        DEVMODEA dm;
        memset(&dm, 0, sizeof dm);
        dm.dmSize = sizeof dm;
        int hz = EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm) ? (int)dm.dmDisplayFrequency : 0;
        fps = 60;
        if (hz >= 50 && hz <= 480)
            fps = (hz + (hz + 81) / 82 / 2) / ((hz + 81) / 82);
        tlog("fps: the screen runs at %d Hz - %d frames a second", hz, fps);
    }
    if (fps < 30 || fps > 240) {
        tlog("fps: Fps=%d is outside 30..240 - off", fps);
        return 0;
    }

    if (!same(VA_SCHED, sched, 6) || !same(0x006326f6u, exit6, 6) || !same(VA_NEWTICK, newtick, 11) ||
        !same(VA_SETMS, setms, 14) || !same(VA_SYNC_ADD, sync_add, 6) || !same(VA_SYNC_MOV, sync_mov, 5)) {
        tlog("fps: unexpected code - off");
        return 0;
    }
    g_fps = fps;
    g_fps_sync_ms = g_req_ms = *(int *)VA_FRAME_MS > 0 ? *(int *)VA_FRAME_MS : 33;
    if (!put_ptr(VA_SYNC_ADD + 2, &g_fps_sync_ms) || !put_ptr(VA_SYNC_MOV + 1, &g_fps_sync_ms) ||
        !put_branch(VA_SETMS, 0xe9, (void *)fps_setms_stub, 5) ||
        !put_branch(VA_NEWTICK, 0xe9, (void *)fps_newtick_stub, 5) ||
        !put_branch(VA_SCHED, 0xe8, (void *)fps_sched_stub, 6)) {
        tlog("fps: patch failed - the game may be unstable");
        return 0;
    }

    int n = 0;
    if (*(uint32_t *)VA_SCROLL_SLOT == VA_SCROLL_FN && put_ptr(VA_SCROLL_SLOT, (void *)fps_scroll_stub))
        n++;
    else
        tlog("fps: camera scroll not rescaled (unexpected vtable slot)");
    if (same(VA_SWAY, sway, 8) && put_ptr(VA_SWAY + 4, &g_fps_client))
        n++;
    else
        tlog("fps: vehicle spring not rescaled (unexpected code)");

    static const struct {
        uintptr_t va;
        uint8_t reg;
        const char *what;
    } fpt[] = {
        {VA_XFORM_WIN, 0xff, "transform blend window"},
        {0x0069dbc4u, 0xff, "floating text"},
        {0x0069dcd0u, 2, "floating text"},
        {0x004cc4beu, 1, "model step"},
        {0x004e5f40u, 0, "display step"},
        {0x004e648fu, 0, "display step"},
    };
    void *const xmm_stub[3] = {(void *)fps_fpt_xmm0, (void *)fps_fpt_xmm1, (void *)fps_fpt_xmm2};
    g_fps_window = (6 * fps + 15) / 30;
    for (unsigned i = 0; i < sizeof fpt / sizeof *fpt; i++) {
        int ok;
        if (fpt[i].reg == 0xff) {
            uint8_t b[8] = {0xdb, 0x05, 0, 0, 0, 0, 0x90, 0x90};
            void *p = &g_fps_window;
            memcpy(b + 2, &p, 4);
            ok = same(fpt[i].va, win, 8) && put(fpt[i].va, b, 8);
        } else {
            uint8_t want[5] = {0xf3, 0x0f, 0x2a, (uint8_t)(0x40 | fpt[i].reg << 3), 0x38};
            ok = same(fpt[i].va, want, 5) && put_branch(fpt[i].va, 0xe8, xmm_stub[fpt[i].reg], 5);
        }
        if (ok)
            n++;
        else
            tlog("fps: %s at %08lx not rescaled (unexpected code)", fpt[i].what, (unsigned long)fpt[i].va);
    }
    if (fps > 30) {
        static const uint8_t pfx[6] = {0xb8, 0x89, 0xf6, 0xb7, 0x00, 0xe8};
        if (same(VA_STORE_JE, store_je, 2) && same(VA_STORE_JMP, store_jmp, 5)) {
            static const uint8_t jmp = 0xeb;
            n += put(VA_STORE_JE, &jmp, 1) && put_branch(VA_STORE_JMP, 0xe9, (void *)fps_store_stub, 5);
        } else
            tlog("fps: spell store not adjusted (unexpected code)");
        if (same(VA_PFX_UPDATE, pfx, 6) && hook_create(VA_PFX_UPDATE, (void *)hk_pfx, (void **)&orig_pfx))
            n++;
        else
            tlog("fps: particle effects not kept at the game's rate (unexpected code)");
    }
    if (g_cfg.fps_log)
        g_rec = VirtualAlloc(NULL, sizeof(FpsRec) * FPS_RING, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_max_steps = g_cfg.fps_catchup < 1 ? 1 : g_cfg.fps_catchup > 4 ? 4 : g_cfg.fps_catchup;
    g_slip = 1.0 + (g_cfg.fps_slip < 0 ? 0 : g_cfg.fps_slip > 100 ? 100 : g_cfg.fps_slip) / 100.0;
    tlog("fps: %d frames a second, the game's speed by the clock (%d client fixes; up to %d logic steps per update "
         "once frames are %d %% longer than a step, drawn interpolation %s)", fps, n, g_max_steps,
         (int)((g_slip - 1.0) * 100 + 0.5), g_cfg.fps_interp ? "by the clock" : "the game's");
    return 1;
}

void fps_report(double secs)
{
    LONG ticks = InterlockedExchange(&n_ticks, 0), self = InterlockedExchange(&n_self, 0);
    LONG idle = InterlockedExchange(&n_idle, 0), held = InterlockedExchange(&n_held, 0);
    LONG res = InterlockedExchange(&n_resync, 0), fr = InterlockedExchange(&n_frames, 0);
    LONG sm = InterlockedExchange(&n_sync_ms, 0), px = InterlockedExchange(&n_pfx, 0);
    LONG sl = InterlockedExchange(&n_slip, 0);
    InterlockedExchange(&n_pfx_skip, 0);
    tlog("fps: %.2f ticks/s by the clock (tick %.0f ms), %ld steps caught up, %ld let go, %ld updates without a step, "
         "%ld held, %ld resyncs | frame %.1f ms, animation clock %.0f ms/s, particle steps %.1f/s%s",
         secs > 0 ? ticks / secs : 0.0, g_tick_ms, self, sl, idle, held, res, g_dt, secs > 0 ? sm / secs : 0.0,
         secs > 0 ? px / secs : 0.0, g_live ? "" : " | the game's own pace");
    (void)fr;
    rec_flush();
}
