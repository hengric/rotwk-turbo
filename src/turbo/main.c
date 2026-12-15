#include "turbo.h"
#include "MinHook.h"
#include "version.h"

TurboConfig g_cfg;
char g_dir[MAX_PATH];
char g_home[MAX_PATH];
char g_ini[MAX_PATH];
double g_qpc_ms;

typedef HRESULT(WINAPI *PFN_DI8Create)(HINSTANCE, DWORD, const IID *, LPVOID *, LPUNKNOWN);
static PFN_DI8Create real_DI8Create;

__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, const IID *riid, LPVOID *out,
                                                        LPUNKNOWN outer)
{
    if (!real_DI8Create) {
        char path[MAX_PATH];
        UINT n = GetSystemDirectoryA(path, MAX_PATH - 16);
        lstrcpyA(path + n, "\\dinput8.dll");
        HMODULE m = LoadLibraryA(path);
        if (m)
            real_DI8Create = (PFN_DI8Create)(void *)GetProcAddress(m, "DirectInput8Create");
        if (!real_DI8Create) {
            tlog("FATAL: system dinput8.dll not found (%s)", path);
            return E_FAIL;
        }
    }
    return real_DI8Create(inst, ver, riid, out, outer);
}

static int game_is_supported(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    if ((uintptr_t)base != 0x400000 || nt->FileHeader.TimeDateStamp != 0x460da09e) {
        tlog("unsupported executable: base %p stamp %08lx — patches disabled", base,
             (unsigned long)nt->FileHeader.TimeDateStamp);
        return 0;
    }
    return 1;
}

static void parse_list(const char *ini, const char *key, int *out, int *n)
{
    char list[256];
    GetPrivateProfileStringA("turbo", key, "", list, sizeof list, ini);
    for (char *p = list; *p && *n < 16;) {
        while (*p == ',' || *p == ' ')
            p++;
        if (*p < '0' || *p > '9')
            break;
        int v = 0;
        while (*p >= '0' && *p <= '9')
            v = v * 10 + (*p++ - '0');
        out[(*n)++] = v;
    }
}

static void parse_ranges(const char *ini, const char *key, int *out, int *n)
{
    char list[256];
    GetPrivateProfileStringA("turbo", key, "", list, sizeof list, ini);
    for (char *p = list; *p && *n < 16;) {
        while (*p == ',' || *p == ' ')
            p++;
        if (*p < '0' || *p > '9')
            break;
        int lo = 0, hi;
        while (*p >= '0' && *p <= '9')
            lo = lo * 10 + (*p++ - '0');
        hi = lo;
        if (*p == '-') {
            p++;
            hi = 0;
            while (*p >= '0' && *p <= '9')
                hi = hi * 10 + (*p++ - '0');
        }
        out[2 * *n] = lo;
        out[2 * *n + 1] = hi;
        (*n)++;
    }
}

static void find_home(void)
{
    DWORD n = GetEnvironmentVariableA("ROTWK_TURBO_HOME", g_home, MAX_PATH - 40);
    if (!n || n >= MAX_PATH - 40) {
        n = GetEnvironmentVariableA("LOCALAPPDATA", g_home, MAX_PATH - 40);
        if (!n || n >= MAX_PATH - 40) {
            g_home[0] = 0;
            return;
        }
        lstrcatA(g_home, "\\RotWK Turbo");
        n = lstrlenA(g_home);
    }
    if (g_home[n - 1] != '\\' && g_home[n - 1] != '/')
        lstrcatA(g_home, "\\");
}
static int file_there(const char *path)
{
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}
static void load_config(void)
{
    const char *ini = g_ini;
    lstrcpyA(g_ini, g_dir);
    lstrcatA(g_ini, "rotwk_turbo.ini");
    if (!file_there(g_ini) && g_home[0]) {
        lstrcpyA(g_ini, g_home);
        lstrcatA(g_ini, "rotwk_turbo.ini");
    }
    g_cfg.dxvk = GetPrivateProfileIntA("turbo", "Dxvk", 0, ini);
    g_cfg.log_frames = GetPrivateProfileIntA("turbo", "LogFrames", 0, ini);
    g_cfg.loop_marks = GetPrivateProfileIntA("turbo", "LoopMarks", 0, ini);
    g_cfg.limiter_pace = GetPrivateProfileIntA("turbo", "LimiterPace", 0, ini);
    g_cfg.fps = GetPrivateProfileIntA("turbo", "Fps", 0, ini);
    g_cfg.fps_catchup = GetPrivateProfileIntA("turbo", "FpsCatchUp", 2, ini);
    g_cfg.fps_slip = GetPrivateProfileIntA("turbo", "FpsSlip", 10, ini);
    g_cfg.fps_interp = GetPrivateProfileIntA("turbo", "FpsInterp", 1, ini);
    g_cfg.fps_particles = GetPrivateProfileIntA("turbo", "FpsParticles", 1, ini);
    g_cfg.fps_log = GetPrivateProfileIntA("turbo", "FpsLog", 0, ini);
    g_cfg.profile_hz = GetPrivateProfileIntA("turbo", "ProfileHz", 0, ini);
    g_cfg.profile_depth = GetPrivateProfileIntA("turbo", "ProfileDepth", 48, ini);
    g_cfg.dxlock_fix = GetPrivateProfileIntA("turbo", "DxLockFix", 1, ini);
    g_cfg.fast_mutex = GetPrivateProfileIntA("turbo", "FastMutex", 0, ini);
    g_cfg.crc_log = GetPrivateProfileIntA("turbo", "CrcLog", 0, ini);
    g_cfg.fixed_seed = GetPrivateProfileIntA("turbo", "FixedSeed", -1, ini);
    g_cfg.null_draw_mode = GetPrivateProfileIntA("turbo", "NullDraw", 0, ini);
    g_cfg.null_draw = g_cfg.null_draw_mode == 1;
    g_cfg.profile_gate = GetPrivateProfileIntA("turbo", "ProfileGate", 0, ini);
    g_cfg.profile_on = !g_cfg.profile_gate;
    g_cfg.sap_stats = GetPrivateProfileIntA("turbo", "SapStats", 0, ini);
    g_cfg.pair_table = GetPrivateProfileIntA("turbo", "PairTable", 0, ini);
    g_cfg.pair_slots = GetPrivateProfileIntA("turbo", "PairSlots", 0, ini);
    g_cfg.sap_prefetch = GetPrivateProfileIntA("turbo", "SapPrefetch", 0, ini);
    g_cfg.pair_defer = GetPrivateProfileIntA("turbo", "PairDefer", 0, ini);
    g_cfg.collide_memo = GetPrivateProfileIntA("turbo", "CollideMemo", 0, ini);
    g_cfg.pair_bits = GetPrivateProfileIntA("turbo", "PairBits", 18, ini);
    g_cfg.fast_math = GetPrivateProfileIntA("turbo", "FastMath", 0, ini);
    g_cfg.fast_crt = GetPrivateProfileIntA("turbo", "FastCrt", 0, ini);
    g_cfg.fix_lod_test = GetPrivateProfileIntA("turbo", "FixLodTest", 1, ini);
    g_cfg.fix_exit_crash = GetPrivateProfileIntA("turbo", "FixExitCrash", 1, ini);
    g_cfg.smooth_limiter = GetPrivateProfileIntA("turbo", "SmoothLimiter", 1, ini);
    g_cfg.fix_batch_limit = GetPrivateProfileIntA("turbo", "FixBatchLimit", 1, ini);
    g_cfg.radar_batch = GetPrivateProfileIntA("turbo", "RadarBatch", 0, ini);
    g_cfg.fast_cell = GetPrivateProfileIntA("turbo", "FastCell", 0, ini);
    g_cfg.fast_grid = GetPrivateProfileIntA("turbo", "FastGrid", 0, ini);
    g_cfg.module_cache = GetPrivateProfileIntA("turbo", "ModuleCache", 0, ini);
    g_cfg.path_memo = GetPrivateProfileIntA("turbo", "PathMemo", 0, ini);
    g_cfg.search_memo = GetPrivateProfileIntA("turbo", "SearchMemo", 0, ini);
    g_cfg.fast_heap = GetPrivateProfileIntA("turbo", "FastHeap", 0, ini);
    g_cfg.d3d_hooks = GetPrivateProfileIntA("turbo", "D3dHooks", 1, ini);
    g_cfg.d3d_state = GetPrivateProfileIntA("turbo", "D3dState", 0, ini);
    g_cfg.anim_stats = GetPrivateProfileIntA("turbo", "AnimStats", 0, ini);
    g_cfg.anim_table = GetPrivateProfileIntA("turbo", "AnimTable", 0, ini);
    g_cfg.const_diff = GetPrivateProfileIntA("turbo", "ConstDiff", 0, ini);
    g_cfg.split5 = GetPrivateProfileIntA("turbo", "Split5", 0, ini);
    g_cfg.no_markers = GetPrivateProfileIntA("turbo", "NoMarkers", 0, ini);
    g_cfg.fast_sort = GetPrivateProfileIntA("turbo", "FastSort", 0, ini);
    g_cfg.fast_aabb = GetPrivateProfileIntA("turbo", "FastAabb", 0, ini);
    g_cfg.fast_anim = GetPrivateProfileIntA("turbo", "FastAnim", 0, ini);
    g_cfg.fast_list = GetPrivateProfileIntA("turbo", "FastList", 0, ini);
    g_cfg.anim_threads = GetPrivateProfileIntA("turbo", "AnimThreads", 0, ini);
    g_cfg.anim_workers = GetPrivateProfileIntA("turbo", "AnimWorkers", 0, ini);
    g_cfg.enabled = GetPrivateProfileIntA("turbo", "Enabled", 1, ini);
    if (!g_cfg.enabled) {
        g_cfg.dxlock_fix = g_cfg.fast_mutex = g_cfg.pair_table = g_cfg.fast_math = g_cfg.fast_cell = 0;
        g_cfg.fast_crt = g_cfg.fast_grid = g_cfg.path_memo = g_cfg.pair_slots = g_cfg.sap_prefetch = 0;
        g_cfg.pair_defer = g_cfg.collide_memo = g_cfg.search_memo = g_cfg.fast_heap = 0;
        g_cfg.module_cache = g_cfg.radar_batch = g_cfg.anim_table = g_cfg.const_diff = g_cfg.split5 = 0;
        g_cfg.no_markers = g_cfg.fast_sort = g_cfg.fast_aabb = g_cfg.fast_anim = g_cfg.fast_list = 0;
        g_cfg.anim_threads = g_cfg.limiter_pace = g_cfg.fps = 0;
        g_cfg.fix_lod_test = g_cfg.fix_exit_crash = g_cfg.smooth_limiter = g_cfg.fix_batch_limit = 0;
    }
    if (g_cfg.profile_depth > 64)
        g_cfg.profile_depth = 64;
    parse_list(ini, "CrcDumpFrames", g_cfg.crc_dump, &g_cfg.crc_dump_n);
    parse_list(ini, "ShotFrames", g_cfg.shot_frames, &g_cfg.shot_n);
    parse_ranges(ini, "ProfileTicks", g_cfg.profile_ticks, &g_cfg.profile_ticks_n);
    GetPrivateProfileStringA("turbo", "Zones", "", g_cfg.zones, sizeof g_cfg.zones, ini);
    g_cfg.coverage = GetPrivateProfileIntA("turbo", "Coverage", 0, ini);
    g_cfg.coverage_from = GetPrivateProfileIntA("turbo", "CoverageFrom", 22, ini);
    g_cfg.coverage_to = GetPrivateProfileIntA("turbo", "CoverageTo", 0, ini);
    g_cfg.modprof = GetPrivateProfileIntA("turbo", "ModProf", 0, ini);
    g_cfg.fxprobe = GetPrivateProfileIntA("turbo", "FxProbe", 0, ini);
    g_cfg.test_crash = GetPrivateProfileIntA("turbo", "TestCrash", 0, ini);
    g_cfg.test_attack_fallback = GetPrivateProfileIntA("turbo", "TestAttackFallback", 0, ini);
    g_cfg.d3d_thread = g_cfg.enabled ? GetPrivateProfileIntA("turbo", "D3dThread", 0, ini) : 0;
}

static char g_dxvk_dll[MAX_PATH];
static HMODULE(WINAPI *o_loadlib_a)(LPCSTR);
static HMODULE WINAPI h_loadlib_a(LPCSTR name)
{
    if (name && g_dxvk_dll[0] && !lstrcmpiA(name, "d3d9.dll")) {
        HMODULE m = LoadLibraryA(g_dxvk_dll);
        DWORD e = GetLastError();
        if (m) {
            tlog("dxvk: %s", g_dxvk_dll);
            return m;
        }
        tlog("dxvk: %s failed to load (error %lu) - the system's Direct3D 9", g_dxvk_dll, (unsigned long)e);
    }
    return o_loadlib_a(name);
}
static void dxvk_home_install(void)
{
    char p[MAX_PATH], conf[MAX_PATH];
    if (!g_cfg.dxvk || !g_home[0])
        return;
    lstrcpyA(p, g_dir);
    lstrcatA(p, "d3d9.dll");
    if (file_there(p)) {
        tlog("dxvk: the d3d9.dll next to the game is used");
        return;
    }
    lstrcpyA(g_dxvk_dll, g_home);
    lstrcatA(g_dxvk_dll, "dxvk\\d3d9.dll");
    if (!file_there(g_dxvk_dll)) {
        tlog("dxvk: %s missing - the system's Direct3D 9", g_dxvk_dll);
        g_dxvk_dll[0] = 0;
        return;
    }
    lstrcpyA(conf, g_home);
    lstrcatA(conf, "dxvk\\dxvk.conf");
    if (!GetEnvironmentVariableA("DXVK_CONFIG_FILE", p, MAX_PATH) && file_there(conf))
        SetEnvironmentVariableA("DXVK_CONFIG_FILE", conf);
    o_loadlib_a = (HMODULE(WINAPI *)(LPCSTR))iat_patch("kernel32.dll", "LoadLibraryA", (void *)h_loadlib_a);
    if (!o_loadlib_a) {
        tlog("dxvk: the game's LoadLibraryA import not found - the system's Direct3D 9");
        g_dxvk_dll[0] = 0;
    }
}
static int g_active;
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        DWORD n = GetModuleFileNameA(inst, g_dir, MAX_PATH);
        while (n && g_dir[n - 1] != '\\' && g_dir[n - 1] != '/')
            n--;
        g_dir[n] = 0;
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpc_ms = 1000.0 / (double)f.QuadPart;
        find_home();
        load_config();
        tlog_open();
        tlog("RotWK Turbo %s loaded from %s%s", TURBO_VER_STR, g_dir,
             g_cfg.enabled ? "" : " (Enabled=0: speed-ups and fixes off)");
        tlog("settings: %s%s", g_ini, file_there(g_ini) ? "" : " (missing: defaults)");
        dxvk_home_install();
        if (!game_is_supported())
            return TRUE;
        crashlog_install();
        if (g_cfg.dxlock_fix || g_cfg.fast_mutex)
            fastmutex_install();
        if (g_cfg.fast_math)
            fastmath_install();
        if (g_cfg.fast_crt && !fastcrt_install(g_cfg.fast_crt))
            g_cfg.fast_crt = 0;
        fixes_install();
        if ((g_cfg.limiter_pace || g_cfg.fps) && !pace_install())
            g_cfg.limiter_pace = g_cfg.fps = 0;
        if (g_cfg.no_markers)
            markers_install();
        if (MH_Initialize() != MH_OK) {
            tlog("MH_Initialize failed");
            return TRUE;
        }
        exitlog_install();
        batchfix_install();
        if (g_cfg.fps && !fps_install())
            g_cfg.fps = 0;
        if (g_cfg.pair_table || g_cfg.pair_slots) {
            int m = collision_install(g_cfg.pair_slots, g_cfg.pair_bits);
            if (m < 0)
                tlog("pair table: install failed");
            g_cfg.pair_slots = m > 0 ? m : 0;
            if (g_cfg.pair_defer && (m != 0 || !pair_defer_install())) {
                tlog("pair defer: needs PairTable=1 without PairSlots - off");
                g_cfg.pair_defer = 0;
            }
        } else
            g_cfg.pair_defer = 0;
        if (g_cfg.sap_prefetch && !sap_prefetch_install()) {
            tlog("sap prefetch: install failed");
            g_cfg.sap_prefetch = 0;
        }
        if (g_cfg.collide_memo && !g_cfg.sap_prefetch) {
            tlog("collide memo: needs SapPrefetch=1 - off");
            g_cfg.collide_memo = 0;
        }
        if (g_cfg.collide_memo && !collide_memo_install(g_cfg.collide_memo))
            g_cfg.collide_memo = 0;
        if (g_cfg.radar_batch && !radar_install())
            tlog("radar batch: install failed");
        if (g_cfg.fast_cell && !fastcell_install())
            tlog("fast cell: install failed");
        if (g_cfg.fast_grid && !fastgrid_install())
            g_cfg.fast_grid = 0;
        if (g_cfg.path_memo && !pathmemo_install())
            g_cfg.path_memo = 0;
        if (g_cfg.search_memo && !searchmemo_install())
            g_cfg.search_memo = 0;
        if (g_cfg.fast_heap && !fastheap_install())
            g_cfg.fast_heap = 0;
        if (g_cfg.test_attack_fallback)
            test_attack_fallback_install();
        if ((g_cfg.module_cache || g_cfg.path_memo) && !modules_install(g_cfg.module_cache))
            tlog("module cache: install failed");
        if (g_cfg.fast_sort && !fastsort_install())
            g_cfg.fast_sort = 0;
        if (g_cfg.fast_aabb && !fastaabb_install())
            g_cfg.fast_aabb = 0;
        if (g_cfg.fast_list && !fastlist_install(g_cfg.fast_list))
            g_cfg.fast_list = 0;
        if (g_cfg.crc_dump_n && !crctrace_install()) {
            tlog("crc trace: install failed");
            g_cfg.crc_dump_n = 0;
        }
        if ((g_cfg.anim_stats || g_cfg.anim_table) && !anim_install()) {
            tlog("anim: install failed");
            g_cfg.anim_stats = g_cfg.anim_table = 0;
        }
        if (g_cfg.fast_anim && !g_cfg.anim_table) {
            tlog("fast anim: needs AnimTable - off");
            g_cfg.fast_anim = 0;
        }
        if (g_cfg.fast_anim && !fastanim_install(g_cfg.fast_anim))
            g_cfg.fast_anim = 0;
        if (g_cfg.anim_threads && !animthread_install())
            g_cfg.anim_threads = 0;
        if (g_cfg.zones[0] && !zones_install(g_cfg.zones))
            g_cfg.zones[0] = 0;
        if (g_cfg.coverage && !coverage_install(g_cfg.coverage_from, g_cfg.coverage_to))
            g_cfg.coverage = 0;
        if (g_cfg.modprof && !modprof_install())
            g_cfg.modprof = 0;
        if (g_cfg.fxprobe)
            fxprobe_install();
        if (g_cfg.d3d_thread)
            d3dthread_startup();
        if (g_cfg.split5 && !split5_install()) {
            tlog("split5: unexpected code - off");
            g_cfg.split5 = 0;
        }
        if (timing_install() && hook_enable_all()) {
            g_active = 1;
            tlog("hooks active");
        }
        if (g_active && g_cfg.profile_hz > 0)
            sampler_start();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_active) {
            sampler_stop();
            timing_shutdown();
        }
        tlog("unloaded");
    }
    return TRUE;
}
void *iat_patch(const char *dll, const char *func, void *repl)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    HMODULE mod = GetModuleHandleA(dll);
    DWORD want = mod ? (DWORD)(uintptr_t)GetProcAddress(mod, func) : 0;
    if (!want)
        return NULL;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dd->VirtualAddress);
    for (; imp->Name; imp++) {
        if (lstrcmpiA((const char *)(base + imp->Name), dll) != 0)
            continue;
        for (IMAGE_THUNK_DATA32 *slot = (IMAGE_THUNK_DATA32 *)(base + imp->FirstThunk); slot->u1.Function; slot++) {
            if (slot->u1.Function != want)
                continue;
            DWORD old;
            VirtualProtect(&slot->u1.Function, 4, PAGE_READWRITE, &old);
            slot->u1.Function = (DWORD)(uintptr_t)repl;
            VirtualProtect(&slot->u1.Function, 4, old, &old);
            return (void *)(uintptr_t)want;
        }
    }
    return NULL;
}
int hook_create(uintptr_t target, void *detour, void **orig)
{
    MH_STATUS s = MH_CreateHook((LPVOID)target, detour, orig);
    if (s != MH_OK) {
        tlog("MH_CreateHook(%08lx) failed: %s", (unsigned long)target, MH_StatusToString(s));
        return 0;
    }
    return 1;
}
int hook_enable_all(void)
{
    MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
    if (s != MH_OK) {
        tlog("MH_EnableHook failed: %s", MH_StatusToString(s));
        return 0;
    }
    return 1;
}
