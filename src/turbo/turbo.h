#pragma once
#include <windows.h>
#include <stdint.h>

#define THISCALL __attribute__((thiscall))

typedef struct {
    int enabled;
    int dxvk;
    int log_frames;
    int loop_marks;
    int limiter_pace;
    int fps;
    int fps_catchup;

    int fps_slip;

    int fps_interp;
    int fps_particles;
    int fps_log;
    int profile_hz;
    int profile_depth;
    int dxlock_fix;
    int fast_mutex;
    int crc_log;
    int fixed_seed;
    int null_draw_mode;
    int profile_gate;
    int profile_ticks[32];
    int profile_ticks_n;
    int crc_dump[16];
    int crc_dump_n;
    int sap_stats;
    int pair_table;
    int pair_slots;

    int pair_bits;
    int sap_prefetch;
    int pair_defer;
    int collide_memo;

    int fast_math;
    int fast_crt;
    int fix_lod_test;
    int fix_exit_crash;
    int smooth_limiter;
    int fix_batch_limit;
    int radar_batch;
    int fast_cell;
    int fast_grid;
    int module_cache;
    int path_memo;
    int search_memo;

    int fast_heap;

    int d3d_hooks;
    int anim_stats;
    int anim_table;
    int const_diff;
    int d3d_state;
    int shot_frames[16];
    int shot_n;
    char zones[4096];
    int coverage;
    int coverage_from, coverage_to;
    int modprof;
    int split5;
    int fxprobe;
    int no_markers;
    int fast_sort;
    int fast_aabb;
    int fast_lighteq;
    int fast_anim;
    int fast_list;
    int anim_threads;
    int anim_workers;
    int d3d_thread;

    int test_crash;

    int test_attack_fallback;

    volatile int null_draw;
    volatile int profile_on;
} TurboConfig;
extern TurboConfig g_cfg;
extern char g_dir[MAX_PATH];
extern char g_home[MAX_PATH];

extern char g_ini[MAX_PATH];

void tlog(const char *fmt, ...);
void tlog_open(void);

enum { PH_IDLE = 0, PH_FRAME = 1, PH_CLI = 3, PH_CLI_TICK = 4, PH_LOGIC0 = 10 };
extern volatile LONG g_phase;
extern volatile uint32_t g_game_frame;
extern volatile DWORD g_main_tid;
extern HANDLE g_main_thread;
extern volatile uintptr_t g_main_stack_base;
int timing_install(void);
void timing_shutdown(void);
void timing_idle_update(void);

int pace_install(void);
void pace_iter(void);
void pace_draw(void);
void pace_phase(int phase);
void pace_report(int frames);

int fps_install(void);
void fps_frame(void);
int fps_limit(int limit);
void fps_report(double secs);

void d3d_device_ready(void);
void shot_flag_request(void);
void d3dstate_install(void *dev);
void d3dstate_present(void);
void d3dstate_report(int frames);
void constdiff_report(int frames);
void shot_logic_frame(uint32_t frame);
void shot_present(void *dev);
int fastmutex_install(void);
int fastmutex_count(void);
extern volatile LONG g_dxlock_acquires;

void crashlog_install(void);
void exitlog_install(void);

int collision_install(int slots, int bits);
void collision_stats(void);
void collision_report(void);
int sap_prefetch_install(void);
void sap_prepass_c(uint8_t *sap);
void sap_prefetch_report(void);
int pair_defer_install(void);
void pair_defer_report(void);

#define VA_OBJ_ONCOLLIDE 0x0068eec3u
int collide_memo_install(int mode);
void collide_walk_enter(void);
void collide_walk_leave(void);
void collide_memo_phase(void);
void collide_obj(void *iface, void *other, void *p, void *q);
void collide_memo_report(void);

int crctrace_install(void);
void crctrace_begin(uint32_t frame);
void crctrace_end(uint32_t frame, uint32_t crc);

void sampler_start(void);
void sampler_stop(void);
int retmap_init(void);
int is_ret_site(uintptr_t a);

int hook_create(uintptr_t target, void *detour, void **orig);
int hook_enable_all(void);
void *iat_patch(const char *dll, const char *func, void *repl);
int arena_dinput8_loaded(void);

int anim_install(void);
void anim_reset(void);
void anim_report(int frames);
int fastanim_install(int mode);
void fastanim_report(int frames);

int zones_install(const char *list);
void zones_report(HANDLE csv, double t_ms);
void zones_device(void *dev);
void zones_effect(void **vt);
int zones_row(float *out, int max);
const char *zones_name(int i);
int zones_count(void);
extern volatile LONG g_zone_frames;

int coverage_install(int from, int to);
void cov_logic(int phase, uint32_t frame);
void cov_frame(int inside);
void cov_report(void);

int fxprobe_install(void);

int d3dthread_startup(void);
int cpu_cores(void);
void d3dthread_effect(void *fx);
void d3dthread_device(void *dev);
void d3dthread_report(int frames);
void d3dthread_exit(void);

int split5_install(void);
int split5_resume(void *self, double *ms);
void split5_begin(int phase);
void split5_account(int phase, double ms);
void split5_stats(void);

int modprof_install(void);
void modprof_report(double t_ms, int frames);

int radar_install(void);
void radar_stats(unsigned long *passes, unsigned long *pixels);

int fastmath_install(void);
int fastcrt_install(int mode);
void fastcrt_report(void);
int fastcell_install(void);
int fastgrid_install(void);
void fastgrid_report(void);
int fastaabb_install(void);
void fastaabb_report(void);
int fastlighteq_install(void);
void fastlighteq_report(void);
int modules_install(int key_cache);
void modules_stats(unsigned long *hits, unsigned long *calls);
void modules_memo_stats(unsigned long *hits, unsigned long *misses, unsigned long *bad);

extern volatile LONG g_pm_depth;
extern DWORD g_pm_tid;
extern uint32_t g_pm_gen;
static inline DWORD cur_tid(void)
{
    DWORD t;
    __asm__("movl %%fs:0x24, %0" : "=r"(t));
    return t;
}
static inline int pm_active(void) { return g_pm_depth > 0 && cur_tid() == g_pm_tid; }
static inline uint32_t pm_hash(uint32_t a, uint32_t b) { return ((a ^ (b * 0x9e3779b1u)) * 0x85ebca6bu) >> 20; }
int pathmemo_install(void);
int test_attack_fallback_install(void);
void pathmemo_phase(void);
void pathmemo_report(void);

int searchmemo_install(void);
void searchmemo_phase(void);
void searchmemo_report(void);
int fastheap_install(void);
void fastheap_report(void);
void fixes_install(void);
void fixes_device_ready(void);
int batchfix_install(void);
void batchfix_report(void);
void markers_install(void);
int fastsort_install(void);
void fastsort_report(void);
int fastlist_install(int mode);
void fastlist_report(void);
int animthread_install(void);
void animthread_frame_end(void);
void animthread_report(int frames);

static inline uint64_t qpc(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (uint64_t)t.QuadPart; }
extern double g_qpc_ms;
