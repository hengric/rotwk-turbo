#include "turbo.h"
#include <psapi.h>
#include <stdio.h>

#define VA_ENGINE_FRAME  0x0044b788u
#define VA_LOGIC_UPDATE  0x0062e4e8u

#define VA_W32_UPDATE    0x0044181fu
#define VA_ENGINE_UPDATE 0x006325a0u
#define VA_ENGINE_SUBSYS 0x00632409u
#define VA_PHASE_DISPATCH 0x006329b0u
#define VA_CLIENT_UPDATE 0x0064849eu
#define VA_LOGIC_GETCRC  0x00625886u
#define VA_CRC_FULL      0x00de87c7u
#define OFS_LOGIC_FRAME  0x40
#define VA_GLOBALDATA    0x00de4364u
#define OFS_FIXED_SEED   0x1228
#define OFS_CLIENT_FLAG  0x11bc

volatile LONG g_phase;
volatile uint32_t g_game_frame;
volatile DWORD g_main_tid;
HANDLE g_main_thread;
volatile uintptr_t g_main_stack_base;
volatile LONG g_draws;
volatile LONG64 g_present_ticks;

typedef struct {
    double t_ms;
    float ms;
    float present_ms;
    uint32_t draws;
    uint32_t tid;
} Rec;

#define RING 8192
typedef struct {
    Rec r[RING];
    volatile LONG w;
    LONG rd;
} Ring;
static Ring g_frames, g_logic, g_crc;

static uint64_t g_t0;

static void(THISCALL *orig_frame)(void *self);
static void(THISCALL *orig_logic)(void *self, int arg);

static void push(Ring *ring, uint64_t a, uint64_t b, float present_ms, uint32_t draws)
{
    LONG w = ring->w;
    Rec *r = &ring->r[w & (RING - 1)];
    r->t_ms = (double)(a - g_t0) * g_qpc_ms;
    r->ms = (float)((double)(b - a) * g_qpc_ms);
    r->present_ms = present_ms;
    r->draws = draws;
    r->tid = GetCurrentThreadId();
    InterlockedExchange(&ring->w, w + 1);
}

enum { LS_GAP, LS_PUMP, LS_PRE, LS_SUB, LS_DISP, LS_POST, LS_CLI, LS_DRAW, LS_LOGIC, LS_N };
#define LS_HEAD "gap,pump,eng_pre,subsys,dispatch,eng_post,client,draw,logic"
static int g_ls = LS_GAP;
static uint64_t g_ls_t;
static uint64_t g_ls_acc[LS_N];
static int g_ls_logic;
static float g_fx[RING][LS_N];
static Rec g_pend;
static int g_pend_ok;
#define ZROW 12
static float (*g_zx)[ZROW];
static int g_nz;

#define OFS_ENG_PHASES 0x34
static void *g_engine;
static unsigned long g_cli_ticks, g_cli_calls;

static void(THISCALL *orig_w32)(void *self);
static void(THISCALL *orig_eng)(void *self);
static void(THISCALL *orig_sub)(void *self);
static void(THISCALL *orig_disp)(void *self, int phase);
static void(THISCALL *orig_cli)(void *self);

static inline int ls_on(void) { return g_cfg.loop_marks && g_main_tid && cur_tid() == g_main_tid; }

static int ls_switch(int s)
{
    uint64_t t = qpc();
    if (g_ls_t)
        g_ls_acc[g_ls] += t - g_ls_t;
    g_ls_t = t;
    int prev = g_ls;
    g_ls = s;
    return prev;
}

static void ls_back(int prev)
{
    ls_switch(prev == LS_PRE && g_ls_logic ? LS_POST : prev);
}

static void ls_row(void)
{
    if (g_pend_ok) {
        LONG w = g_frames.w;
        g_frames.r[w & (RING - 1)] = g_pend;
        for (int k = 0; k < LS_N; k++)
            g_fx[w & (RING - 1)][k] = (float)((double)g_ls_acc[k] * g_qpc_ms);
        if (g_nz)
            zones_row(g_zx[w & (RING - 1)], g_nz);
        InterlockedExchange(&g_frames.w, w + 1);
    } else if (g_nz) {
        float skip[ZROW];
        zones_row(skip, g_nz);
    }
    memset(g_ls_acc, 0, sizeof g_ls_acc);
}

static void THISCALL hk_w32(void *self)
{
    if (g_cfg.limiter_pace)
        pace_iter();
    if (!ls_on()) {
        orig_w32(self);
        return;
    }
    int prev = ls_switch(LS_PUMP);
    orig_w32(self);
    ls_back(prev);
}

static void THISCALL hk_eng(void *self)
{
    if (!ls_on()) {
        orig_eng(self);
        return;
    }
    g_ls_logic = 0;
    g_engine = self;
    int prev = ls_switch(LS_PRE);
    orig_eng(self);
    g_ls_logic = 0;
    ls_back(prev);
}

static void THISCALL hk_sub(void *self)
{
    if (!ls_on()) {
        orig_sub(self);
        return;
    }
    int prev = ls_switch(LS_SUB);
    orig_sub(self);
    ls_back(prev);
}

static void THISCALL hk_disp(void *self, int phase)
{
    if (!ls_on()) {
        orig_disp(self, phase);
        return;
    }
    int prev = ls_switch(LS_DISP);
    orig_disp(self, phase);
    ls_back(prev);
}

static void THISCALL hk_cli(void *self)
{
    if (!ls_on()) {
        orig_cli(self);
        return;
    }
    int prev = ls_switch(LS_CLI);

    int tick = g_engine && *(int *)((uint8_t *)g_engine + OFS_ENG_PHASES) == 2;
    g_cli_ticks += tick;
    g_cli_calls++;
    LONG ph = InterlockedExchange(&g_phase, tick ? PH_CLI_TICK : PH_CLI);
    orig_cli(self);
    InterlockedExchange(&g_phase, ph);
    ls_back(prev);
}

static void first_call_setup(void)
{
    g_main_tid = GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    g_main_stack_base = (uintptr_t)tib->StackBase;
    g_t0 = qpc();
    tlog("main thread %lu, stack base %08lx", (unsigned long)g_main_tid, (unsigned long)g_main_stack_base);
    d3d_device_ready();
    fixes_device_ready();

    HMODULE self_pin = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (LPCSTR)(uintptr_t)first_call_setup, &self_pin);

    uint8_t *gd = *(uint8_t **)VA_GLOBALDATA;
    if (g_cfg.fixed_seed >= 0 && gd) {
        *(int *)(gd + OFS_FIXED_SEED) = g_cfg.fixed_seed;
        tlog("fixed random seed %d", g_cfg.fixed_seed);
    }
}

static void log_crc(void *self)
{
    typedef uint32_t(THISCALL * GetCRC_t)(void *, void *);
    volatile uint8_t *full = (volatile uint8_t *)VA_CRC_FULL;
    uint32_t frame = *(uint32_t *)((uint8_t *)self + OFS_LOGIC_FRAME);
    int dump = 0;
    for (int i = 0; i < g_cfg.crc_dump_n; i++)
        if (g_cfg.crc_dump[i] == (int)frame) {
            g_cfg.crc_dump[i] = -1;
            dump = 1;
        }
    uint8_t saved = *full;
    uint64_t a = qpc();
    *full = 1;
    if (dump)
        crctrace_begin(frame);
    uint32_t crc = ((GetCRC_t)VA_LOGIC_GETCRC)(self, NULL);
    if (dump)
        crctrace_end(frame, crc);
    *full = saved;
    LONG w = g_crc.w;
    Rec *r = &g_crc.r[w & (RING - 1)];
    r->t_ms = (double)(a - g_t0) * g_qpc_ms;
    r->ms = (float)((double)(qpc() - a) * g_qpc_ms);
    r->present_ms = 0.0f;
    r->draws = frame;
    r->tid = crc;
    InterlockedExchange(&g_crc.w, w + 1);
}

static void bench_inputs(void)
{
    uint8_t *gd = *(uint8_t **)VA_GLOBALDATA;
    if (gd)
        gd[OFS_CLIENT_FLAG] = 0;
}

static void THISCALL hk_logic(void *self, int arg)
{
    if (!g_main_tid)
        first_call_setup();
    int ls = ls_on(), ls_prev = 0;
    if (ls) {
        ls_prev = ls_switch(LS_LOGIC);
        g_ls_logic = 1;
    }
    if (g_cfg.limiter_pace)
        pace_phase(arg);
    if (g_cfg.split5) {
        double rest;
        uint64_t r0 = qpc();
        LONG prev = InterlockedExchange(&g_phase, PH_LOGIC0 + 5);
        int done = split5_resume(self, &rest);
        InterlockedExchange(&g_phase, prev);
        if (done)
            push(&g_logic, r0, qpc(), (float)*(uint32_t *)((uint8_t *)self + OFS_LOGIC_FRAME), 5);
        split5_begin(arg);
    }
    if (g_cfg.path_memo)
        pathmemo_phase();
    if (g_cfg.search_memo)
        searchmemo_phase();
    if (g_cfg.collide_memo)
        collide_memo_phase();
    if (arg == 1 && g_cfg.fixed_seed >= 0)
        bench_inputs();
    if (arg == 1 && g_cfg.crc_log)
        log_crc(self);
    uint32_t frame = *(uint32_t *)((uint8_t *)self + OFS_LOGIC_FRAME);
    static uint32_t last_frame;
    if (frame < last_frame && g_cfg.anim_table)
        anim_reset();
    last_frame = frame;
    g_game_frame = frame;
    if (arg == 1 && g_cfg.test_crash > 0 && frame == (uint32_t)g_cfg.test_crash) {
        tlog("test crash: reading address 1 at logic frame %lu (TestCrash)", (unsigned long)frame);
        (void)*(volatile uint32_t *)(uintptr_t)1;
    }
    if (arg == 1 && g_cfg.shot_n)
        shot_logic_frame(frame);
    if (g_cfg.coverage)
        cov_logic(arg, frame);
    uint64_t a = qpc();
    LONG prev = InterlockedExchange(&g_phase, PH_LOGIC0 + arg);
    orig_logic(self, arg);
    InterlockedExchange(&g_phase, prev);
    if (g_cfg.coverage)
        cov_logic(0, frame);
    uint64_t b = qpc();
    push(&g_logic, a, b, (float)frame, (uint32_t)arg);
    if (g_cfg.split5)
        split5_account(arg, (double)(b - a) * g_qpc_ms);
    if (ls)
        ls_back(ls_prev);
}

void timing_idle_update(void)
{
    void *gl = *(void **)0x00de412cu;
    if (!g_cfg.split5 || !gl || !g_main_tid)
        return;
    double rest;
    uint64_t r0 = qpc();
    LONG prev = InterlockedExchange(&g_phase, PH_LOGIC0 + 5);
    int done = split5_resume(gl, &rest);
    InterlockedExchange(&g_phase, prev);
    if (done)
        push(&g_logic, r0, qpc(), (float)*(uint32_t *)((uint8_t *)gl + OFS_LOGIC_FRAME), 5);
}

static void THISCALL hk_frame(void *self)
{
    if (!g_main_tid)
        first_call_setup();
    static int seen;
    if (!seen) {
        seen = 1;
        tlog("display object %p vtable %p", self, *(void **)self);
    }
    g_zone_frames++;
    if (g_cfg.fps)
        fps_frame();
    if (g_cfg.limiter_pace)
        pace_draw();
    int ls = ls_on(), ls_prev = 0;
    if (ls) {
        ls_prev = ls_switch(LS_DRAW);
        ls_row();
    }
    uint64_t a = qpc();
    LONG draws0 = g_draws;
    LONG64 pres0 = g_present_ticks;
    LONG prev = InterlockedExchange(&g_phase, PH_FRAME);
    if (g_cfg.coverage)
        cov_frame(1);
    orig_frame(self);
    if (g_cfg.anim_threads)
        animthread_frame_end();
    if (g_cfg.coverage)
        cov_frame(0);
    InterlockedExchange(&g_phase, prev);
    float pres_ms = (float)((double)(g_present_ticks - pres0) * g_qpc_ms);
    if (ls) {
        uint64_t b = qpc();
        g_pend.t_ms = (double)(a - g_t0) * g_qpc_ms;
        g_pend.ms = (float)((double)(b - a) * g_qpc_ms);
        g_pend.present_ms = pres_ms;
        g_pend.draws = (uint32_t)(g_draws - draws0);
        g_pend.tid = GetCurrentThreadId();
        g_pend_ok = 1;
        ls_back(ls_prev);
    } else {
        if (g_cfg.loop_marks)
            memset(g_fx[g_frames.w & (RING - 1)], 0, sizeof g_fx[0]);
        if (g_nz)
            memset(g_zx[g_frames.w & (RING - 1)], 0, sizeof g_zx[0]);
        push(&g_frames, a, qpc(), pres_ms, (uint32_t)(g_draws - draws0));
    }
    static DWORD last_stats;
    if (g_cfg.sap_stats && GetTickCount() - last_stats >= 5000) {
        last_stats = GetTickCount();
        collision_stats();
    }
}

static HANDLE g_flush_thread;
static volatile LONG g_stop;

typedef struct {
    double start, sum, max, pres;
    unsigned n;
    uint64_t draws;
} Win;

static HANDLE open_csv(const char *name, const char *head)
{
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, name);
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wr;
    WriteFile(h, head, lstrlenA(head), &wr, NULL);
    return h;
}

static void drain(Ring *ring, HANDLE csv, Win *win, char *buf, int cap, float (*ext)[LS_N], double *ext_sum)
{
    LONG w = ring->w;
    int len = 0;
    while (ring->rd != w) {
        Rec r = ring->r[ring->rd & (RING - 1)];
        const float *x = ext ? ext[ring->rd & (RING - 1)] : NULL;
        const float *z = x && g_nz ? g_zx[ring->rd & (RING - 1)] : NULL;
        ring->rd++;
        if (x)
            for (int k = 0; k < LS_N; k++)
                ext_sum[k] += x[k];
        if (csv != INVALID_HANDLE_VALUE) {
            len += snprintf(buf + len, cap - len, "%.3f,%.3f,%.3f,%u,%u", r.t_ms, r.ms, r.present_ms, r.draws, r.tid);
            for (int k = 0; x && k < LS_N; k++)
                len += snprintf(buf + len, cap - len, ",%.3f", x[k]);
            for (int k = 0; z && k < g_nz; k++)
                len += snprintf(buf + len, cap - len, ",%.3f", z[k]);
            len += snprintf(buf + len, cap - len, "\r\n");
            if (len > cap - 128) {
                DWORD wr;
                WriteFile(csv, buf, len, &wr, NULL);
                len = 0;
            }
        }
        if (win->n == 0)
            win->start = r.t_ms;
        win->n++;
        win->sum += r.ms;
        win->pres += r.present_ms;
        win->draws += r.draws;
        if (r.ms > win->max)
            win->max = r.ms;
    }
    if (len && csv != INVALID_HANDLE_VALUE) {
        DWORD wr;
        WriteFile(csv, buf, len, &wr, NULL);
    }
}

static int flag_file(const char *name)
{
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, name);
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static void poll_flags(void)
{
    if (g_cfg.null_draw_mode == 2)
        g_cfg.null_draw = flag_file("turbo_nulldraw.flag");
    if (g_cfg.profile_gate)
        g_cfg.profile_on = flag_file("turbo_prof.flag");
    if (flag_file("turbo_shot.flag"))
        shot_flag_request();
}

static void mem_report(void)
{
    PROCESS_MEMORY_COUNTERS_EX pm;
    pm.cb = sizeof pm;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm))
        return;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t a = (uintptr_t)si.lpMinimumApplicationAddress, top = (uintptr_t)si.lpMaximumApplicationAddress;
    uint64_t free_b = 0, big = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (int n = 0; a < top && n < 100000 && VirtualQuery((void *)a, &mbi, sizeof mbi); n++) {
        if (mbi.State == MEM_FREE) {
            free_b += mbi.RegionSize;
            if (mbi.RegionSize > big)
                big = mbi.RegionSize;
        }
        a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (a < (uintptr_t)mbi.BaseAddress)
            break;
    }
    static uint64_t least = ~0ull;
    if (big < least)
        least = big;
    double mb = 1048576.0;
    tlog("memory: private %.0f MB, working set %.0f MB (peak %.0f) | address space %.0f of %.0f MB used, largest "
         "free block %.0f MB (least %.0f)", pm.PrivateUsage / mb, pm.WorkingSetSize / mb, pm.PeakWorkingSetSize / mb,
         (double)(top + 1 - (uintptr_t)si.lpMinimumApplicationAddress - free_b) / mb,
         (double)(top + 1 - (uintptr_t)si.lpMinimumApplicationAddress) / mb, big / mb, least / mb);
}

static DWORD WINAPI flusher(LPVOID unused)
{
    (void)unused;
    HANDLE fcsv = INVALID_HANDLE_VALUE, lcsv = INVALID_HANDLE_VALUE, ccsv = INVALID_HANDLE_VALUE;
    if (g_cfg.log_frames) {
        char head[1024];
        lstrcpyA(head, g_cfg.loop_marks ? "t_ms,ms,present_ms,draws,tid," LS_HEAD : "t_ms,ms,present_ms,draws,tid");
        for (int k = 0; k < g_nz; k++) {
            lstrcatA(head, ",z_");
            lstrcatA(head, zones_name(k));
        }
        lstrcatA(head, "\r\n");
        fcsv = open_csv("turbo_frames.csv", head);
        lcsv = open_csv("turbo_logic.csv", "t_ms,ms,frame,arg,tid\r\n");
    }
    if (g_cfg.crc_log)
        ccsv = open_csv("turbo_crc.csv", "t_ms,crc_ms,unused,frame,crc\r\n");
    HANDLE zcsv = g_cfg.zones[0] ? open_csv("turbo_zones.csv", "t_ms,zone,frames,calls,incl_ms,excl_ms\r\n")
                                 : INVALID_HANDLE_VALUE;
    static char buf[64 * 1024];
    Win wf = {0}, wl = {0}, wc = {0};
    double ls_sum[LS_N] = {0};
    unsigned mem_tick = 0;
    DWORD last = GetTickCount();
    while (!g_stop) {
        Sleep(250);
        poll_flags();
        drain(&g_frames, fcsv, &wf, buf, sizeof buf, g_cfg.loop_marks ? g_fx : NULL, ls_sum);
        drain(&g_logic, lcsv, &wl, buf, sizeof buf, NULL, NULL);
        drain(&g_crc, ccsv, &wc, buf, sizeof buf, NULL, NULL);
        DWORD now = GetTickCount();
        if (now - last >= 5000) {
            double secs = (now - last) / 1000.0;
            last = now;
            LONG locks = InterlockedExchange(&g_dxlock_acquires, 0);

            static uint64_t cpu_last;
            uint64_t cpu = 0;
            FILETIME c0, e0, k0, u0;
            if (g_main_thread && GetThreadTimes(g_main_thread, &c0, &e0, &k0, &u0))
                cpu = ((uint64_t)k0.dwHighDateTime << 32 | k0.dwLowDateTime) +
                      ((uint64_t)u0.dwHighDateTime << 32 | u0.dwLowDateTime);
            double main_pct = cpu_last && cpu >= cpu_last ? (double)(cpu - cpu_last) / (secs * 1e5) : 0.0;
            cpu_last = cpu;

            static int d3d9_logged;
            HMODULE d3d9 = d3d9_logged ? NULL : GetModuleHandleA("d3d9.dll");
            char d3d9_path[MAX_PATH];
            if (d3d9 && GetModuleFileNameA(d3d9, d3d9_path, MAX_PATH)) {
                d3d9_logged = 1;
                tlog("renderer: %s", d3d9_path);
            }

            if (wf.n || wl.n)
                tlog("5s: %.1f fps (frame avg %.1f max %.1f ms, present %.1f ms, %.0f draws, %.0f dxlocks) | "
                     "logic %.1f/s avg %.2f max %.2f ms | main thread %.0f%% cpu | game frame %lu",
                     wf.n / secs, wf.n ? wf.sum / wf.n : 0.0, wf.max, wf.n ? wf.pres / wf.n : 0.0,
                     wf.n ? (double)wf.draws / wf.n : 0.0, wf.n ? (double)locks / wf.n : 0.0, wl.n / secs,
                     wl.n ? wl.sum / wl.n : 0.0, wl.max, main_pct, (unsigned long)g_game_frame);
            if (g_cfg.limiter_pace && wf.n)
                pace_report((int)wf.n);
            if (g_cfg.fps && (wf.n || wl.n))
                fps_report(secs);
            if (g_cfg.loop_marks && wf.n)
                tlog("loop ms/frame: gap %.2f pump %.2f eng_pre %.2f subsys %.2f dispatch %.2f eng_post %.2f client "
                     "%.2f draw %.2f logic %.2f | client updates %lu, of a new tick %lu (total)", ls_sum[LS_GAP] / wf.n,
                     ls_sum[LS_PUMP] / wf.n, ls_sum[LS_PRE] / wf.n, ls_sum[LS_SUB] / wf.n, ls_sum[LS_DISP] / wf.n,
                     ls_sum[LS_POST] / wf.n, ls_sum[LS_CLI] / wf.n, ls_sum[LS_DRAW] / wf.n, ls_sum[LS_LOGIC] / wf.n,
                     g_cli_calls, g_cli_ticks);
            memset(ls_sum, 0, sizeof ls_sum);
            if ((g_cfg.anim_stats || g_cfg.anim_table) && wf.n)
                anim_report((int)wf.n);
            if (g_cfg.fast_anim && wf.n)
                fastanim_report((int)wf.n);
            if (g_cfg.anim_threads && wf.n)
                animthread_report((int)wf.n);
            if (g_cfg.d3d_state && wf.n)
                d3dstate_report((int)wf.n);
            if (g_cfg.const_diff && wf.n)
                constdiff_report((int)wf.n);
            if (g_cfg.d3d_thread && wf.n)
                d3dthread_report((int)wf.n);
            if (g_cfg.zones[0] && wf.n)
                zones_report(zcsv, (double)(qpc() - g_t0) * g_qpc_ms);
            if (g_cfg.coverage)
                cov_report();
            if (g_cfg.split5 && (wf.n || wl.n))
                split5_stats();
            if (g_cfg.modprof && wf.n)
                modprof_report((double)(qpc() - g_t0) * g_qpc_ms, (int)wf.n);
            if (g_cfg.module_cache && (wf.n || wl.n)) {
                unsigned long finds, calls;
                modules_stats(&finds, &calls);
                tlog("module keys: %lu lookups, %lu getter calls (total)", finds, calls);
            }
            if (g_cfg.fast_sort && wf.n)
                fastsort_report();
            if (g_cfg.fast_aabb && wf.n)
                fastaabb_report();
            if (g_cfg.fast_lighteq && wf.n)
                fastlighteq_report();
            if (g_cfg.fast_list && wf.n)
                fastlist_report();
            if (g_cfg.fast_crt == 2 && (wf.n || wl.n))
                fastcrt_report();
            if (g_cfg.fast_grid && (wf.n || wl.n))
                fastgrid_report();
            if (g_cfg.path_memo && (wf.n || wl.n))
                pathmemo_report();
            if (g_cfg.search_memo && (wf.n || wl.n))
                searchmemo_report();
            if (g_cfg.fast_heap && (wf.n || wl.n))
                fastheap_report();
            if (g_cfg.pair_slots && (wf.n || wl.n))
                collision_report();
            if (g_cfg.sap_prefetch && (wf.n || wl.n))
                sap_prefetch_report();
            if (g_cfg.pair_defer && (wf.n || wl.n))
                pair_defer_report();
            if (g_cfg.collide_memo && (wf.n || wl.n))
                collide_memo_report();
            if (wf.n)
                batchfix_report();
            if (wf.n && ++mem_tick % 6 == 1)
                mem_report();
            if (g_cfg.radar_batch && (wf.n || wl.n)) {
                unsigned long passes, pixels;
                radar_stats(&passes, &pixels);
                tlog("radar: %lu unit passes, %lu pixels batched (total), %d fast mutexes", passes, pixels,
                     fastmutex_count());
            }
            memset(&wf, 0, sizeof wf);
            memset(&wl, 0, sizeof wl);
        }
    }
    if (fcsv != INVALID_HANDLE_VALUE)
        CloseHandle(fcsv);
    if (lcsv != INVALID_HANDLE_VALUE)
        CloseHandle(lcsv);
    if (ccsv != INVALID_HANDLE_VALUE)
        CloseHandle(ccsv);
    if (zcsv != INVALID_HANDLE_VALUE)
        CloseHandle(zcsv);
    return 0;
}

int timing_install(void)
{
    if (!hook_create(VA_ENGINE_FRAME, (void *)hk_frame, (void **)&orig_frame) ||
        !hook_create(VA_LOGIC_UPDATE, (void *)hk_logic, (void **)&orig_logic))
        return 0;

    if ((g_cfg.loop_marks || g_cfg.limiter_pace) && !hook_create(VA_W32_UPDATE, (void *)hk_w32, (void **)&orig_w32)) {
        tlog("engine loop hook failed - LoopMarks and LimiterPace's evening off");
        g_cfg.loop_marks = 0;
        if (g_cfg.limiter_pace)
            g_cfg.limiter_pace = 2;
    }
    if (g_cfg.loop_marks && !(g_cfg.log_frames && hook_create(VA_ENGINE_UPDATE, (void *)hk_eng, (void **)&orig_eng) &&
                              hook_create(VA_ENGINE_SUBSYS, (void *)hk_sub, (void **)&orig_sub) &&
                              hook_create(VA_PHASE_DISPATCH, (void *)hk_disp, (void **)&orig_disp) &&
                              hook_create(VA_CLIENT_UPDATE, (void *)hk_cli, (void **)&orig_cli))) {
        tlog("loop marks: need LogFrames=1 and the engine loop hooks - off");
        g_cfg.loop_marks = 0;
    }
    if (g_cfg.loop_marks && g_cfg.zones[0] && zones_count() > 0) {
        g_zx = VirtualAlloc(NULL, sizeof(*g_zx) * RING, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (g_zx)
            g_nz = zones_count() < ZROW ? zones_count() : ZROW;
    }
    g_flush_thread = CreateThread(NULL, 0, flusher, NULL, 0, NULL);
    return 1;
}

void timing_shutdown(void)
{
    g_stop = 1;
}
