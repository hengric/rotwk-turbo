#include "turbo.h"
#include "MinHook.h"
#include "version.h"

TurboConfig g_cfg;
char g_dir[MAX_PATH];
char g_home[MAX_PATH];
char g_ini[MAX_PATH];
double g_qpc_ms;
static HINSTANCE g_self_inst;
static int g_primary;

static void pin_self(void)
{
    static volatile LONG pinned;
    if (!InterlockedCompareExchange(&pinned, 1, 0)) {
        HMODULE m = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCSTR)(uintptr_t)pin_self, &m);
    }
}

typedef HRESULT(WINAPI *PFN_DI8Create)(HINSTANCE, DWORD, const IID *, LPVOID *, LPUNKNOWN);
static PFN_DI8Create real_DI8Create;

HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, const IID *riid, LPVOID *out, LPUNKNOWN outer)
{
    pin_self();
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

int WINAPI RIB_Main(uint32_t provider, uint32_t up_down)
{
    (void)provider;
    if (!g_primary)
        return 0;
    if (up_down)
        pin_self();
    return 1;
}

static HMODULE dsound_sys(void)
{
    static HMODULE mod;
    pin_self();
    if (!mod) {
        char path[MAX_PATH];
        UINT n = GetSystemDirectoryA(path, MAX_PATH - 16);
        lstrcpyA(path + n, "\\dsound.dll");
        HMODULE m = LoadLibraryA(path);
        if (m)
            InterlockedCompareExchangePointer((PVOID *)&mod, m, NULL);
    }
    return mod;
}

#define DS_FWD(ret, err, name, proto, args)                                        \
    ret WINAPI name proto                                                          \
    {                                                                              \
        typedef ret(WINAPI *Fn_t) proto;                                           \
        static Fn_t fn;                                                            \
        if (!fn) {                                                                 \
            HMODULE m = dsound_sys();                                              \
            if (m)                                                                 \
                fn = (Fn_t)(void *)GetProcAddress(m, #name);                       \
            if (!fn)                                                               \
                return err;                                                        \
        }                                                                          \
        return fn args;                                                            \
    }

DS_FWD(HRESULT, E_FAIL, DirectSoundCreate, (LPCGUID g, LPVOID *ds, LPUNKNOWN u), (g, ds, u))
DS_FWD(HRESULT, E_FAIL, DirectSoundCreate8, (LPCGUID g, LPVOID *ds, LPUNKNOWN u), (g, ds, u))
DS_FWD(HRESULT, E_FAIL, DirectSoundEnumerateA, (LPVOID cb, LPVOID ctx), (cb, ctx))
DS_FWD(HRESULT, E_FAIL, DirectSoundEnumerateW, (LPVOID cb, LPVOID ctx), (cb, ctx))
DS_FWD(HRESULT, E_FAIL, DirectSoundCaptureCreate, (LPCGUID g, LPVOID *dsc, LPUNKNOWN u), (g, dsc, u))
DS_FWD(HRESULT, E_FAIL, DirectSoundCaptureCreate8, (LPCGUID g, LPVOID *dsc, LPUNKNOWN u), (g, dsc, u))
DS_FWD(HRESULT, E_FAIL, DirectSoundCaptureEnumerateA, (LPVOID cb, LPVOID ctx), (cb, ctx))
DS_FWD(HRESULT, E_FAIL, DirectSoundCaptureEnumerateW, (LPVOID cb, LPVOID ctx), (cb, ctx))
DS_FWD(HRESULT, E_FAIL, GetDeviceID, (LPCGUID src, LPGUID dst), (src, dst))
DS_FWD(HRESULT, E_FAIL, DirectSoundFullDuplexCreate,
       (LPCGUID pc, LPCGUID pr, LPCVOID dsc, LPCVOID ds, HWND w, DWORD l, LPVOID *fd, LPVOID *cb8, LPVOID *rb8,
        LPUNKNOWN u),
       (pc, pr, dsc, ds, w, l, fd, cb8, rb8, u))
DS_FWD(HRESULT, S_FALSE, DllCanUnloadNow, (void), ())
DS_FWD(HRESULT, CLASS_E_CLASSNOTAVAILABLE, DllGetClassObject, (REFCLSID c, REFIID r, LPVOID *v), (c, r, v))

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
    int has_ini = file_there(g_ini);
    int def = has_ini ? 0 : 1;
    g_cfg.dxvk = GetPrivateProfileIntA("turbo", "Dxvk", 0, ini);
    g_cfg.log_frames = GetPrivateProfileIntA("turbo", "LogFrames", def, ini);
    g_cfg.loop_marks = GetPrivateProfileIntA("turbo", "LoopMarks", 0, ini);
    g_cfg.limiter_pace = GetPrivateProfileIntA("turbo", "LimiterPace", def, ini);
    g_cfg.fps = GetPrivateProfileIntA("turbo", "Fps", 0, ini);
    g_cfg.fps_catchup = GetPrivateProfileIntA("turbo", "FpsCatchUp", 2, ini);
    g_cfg.fps_slip = GetPrivateProfileIntA("turbo", "FpsSlip", 10, ini);
    g_cfg.fps_interp = GetPrivateProfileIntA("turbo", "FpsInterp", 1, ini);
    g_cfg.fps_particles = GetPrivateProfileIntA("turbo", "FpsParticles", 1, ini);
    g_cfg.fps_log = GetPrivateProfileIntA("turbo", "FpsLog", 0, ini);
    g_cfg.profile_hz = GetPrivateProfileIntA("turbo", "ProfileHz", 0, ini);
    g_cfg.profile_depth = GetPrivateProfileIntA("turbo", "ProfileDepth", 48, ini);
    g_cfg.dxlock_fix = GetPrivateProfileIntA("turbo", "DxLockFix", 1, ini);
    g_cfg.fast_mutex = GetPrivateProfileIntA("turbo", "FastMutex", def, ini);
    g_cfg.crc_log = GetPrivateProfileIntA("turbo", "CrcLog", 0, ini);
    g_cfg.fixed_seed = GetPrivateProfileIntA("turbo", "FixedSeed", -1, ini);
    g_cfg.null_draw_mode = GetPrivateProfileIntA("turbo", "NullDraw", 0, ini);
    g_cfg.null_draw = g_cfg.null_draw_mode == 1;
    g_cfg.profile_gate = GetPrivateProfileIntA("turbo", "ProfileGate", 0, ini);
    g_cfg.profile_on = !g_cfg.profile_gate;
    g_cfg.sap_stats = GetPrivateProfileIntA("turbo", "SapStats", 0, ini);
    g_cfg.pair_table = GetPrivateProfileIntA("turbo", "PairTable", def, ini);
    g_cfg.pair_slots = GetPrivateProfileIntA("turbo", "PairSlots", 0, ini);
    g_cfg.sap_prefetch = GetPrivateProfileIntA("turbo", "SapPrefetch", def, ini);
    g_cfg.pair_defer = GetPrivateProfileIntA("turbo", "PairDefer", def, ini);
    g_cfg.collide_memo = GetPrivateProfileIntA("turbo", "CollideMemo", def, ini);
    g_cfg.pair_bits = GetPrivateProfileIntA("turbo", "PairBits", has_ini ? 18 : 20, ini);
    g_cfg.fast_math = GetPrivateProfileIntA("turbo", "FastMath", def, ini);
    g_cfg.fast_crt = GetPrivateProfileIntA("turbo", "FastCrt", def, ini);
    g_cfg.fix_lod_test = GetPrivateProfileIntA("turbo", "FixLodTest", 1, ini);
    g_cfg.fix_exit_crash = GetPrivateProfileIntA("turbo", "FixExitCrash", 1, ini);
    g_cfg.smooth_limiter = GetPrivateProfileIntA("turbo", "SmoothLimiter", 1, ini);
    g_cfg.fix_batch_limit = GetPrivateProfileIntA("turbo", "FixBatchLimit", 1, ini);
    g_cfg.radar_batch = GetPrivateProfileIntA("turbo", "RadarBatch", def, ini);
    g_cfg.fast_cell = GetPrivateProfileIntA("turbo", "FastCell", def, ini);
    g_cfg.fast_grid = GetPrivateProfileIntA("turbo", "FastGrid", def, ini);
    g_cfg.module_cache = GetPrivateProfileIntA("turbo", "ModuleCache", def, ini);
    g_cfg.path_memo = GetPrivateProfileIntA("turbo", "PathMemo", def, ini);
    g_cfg.search_memo = GetPrivateProfileIntA("turbo", "SearchMemo", def, ini);
    g_cfg.fast_heap = GetPrivateProfileIntA("turbo", "FastHeap", def, ini);
    g_cfg.d3d_hooks = GetPrivateProfileIntA("turbo", "D3dHooks", 1, ini);
    g_cfg.d3d_state = GetPrivateProfileIntA("turbo", "D3dState", 0, ini);
    g_cfg.anim_stats = GetPrivateProfileIntA("turbo", "AnimStats", 0, ini);
    g_cfg.anim_table = GetPrivateProfileIntA("turbo", "AnimTable", def, ini);
    g_cfg.const_diff = GetPrivateProfileIntA("turbo", "ConstDiff", def, ini);
    g_cfg.split5 = GetPrivateProfileIntA("turbo", "Split5", def, ini);
    g_cfg.no_markers = GetPrivateProfileIntA("turbo", "NoMarkers", def, ini);
    g_cfg.fast_sort = GetPrivateProfileIntA("turbo", "FastSort", def, ini);
    g_cfg.fast_aabb = GetPrivateProfileIntA("turbo", "FastAabb", def, ini);
    g_cfg.fast_lighteq = GetPrivateProfileIntA("turbo", "FastLightEq", def, ini);
    g_cfg.fast_anim = GetPrivateProfileIntA("turbo", "FastAnim", def, ini);
    g_cfg.fast_list = GetPrivateProfileIntA("turbo", "FastList", def, ini);
    g_cfg.anim_threads = GetPrivateProfileIntA("turbo", "AnimThreads", def, ini);
    g_cfg.anim_workers = GetPrivateProfileIntA("turbo", "AnimWorkers", 0, ini);

    g_cfg.enabled = GetPrivateProfileIntA("turbo", "Enabled", 1, ini);
    if (!g_cfg.enabled) {
        g_cfg.dxlock_fix = g_cfg.fast_mutex = g_cfg.pair_table = g_cfg.fast_math = g_cfg.fast_cell = 0;
        g_cfg.fast_crt = g_cfg.fast_grid = g_cfg.path_memo = g_cfg.pair_slots = g_cfg.sap_prefetch = 0;
        g_cfg.pair_defer = g_cfg.collide_memo = g_cfg.search_memo = g_cfg.fast_heap = 0;
        g_cfg.module_cache = g_cfg.radar_batch = g_cfg.anim_table = g_cfg.const_diff = g_cfg.split5 = 0;
        g_cfg.no_markers = g_cfg.fast_sort = g_cfg.fast_aabb = g_cfg.fast_lighteq = g_cfg.fast_anim = g_cfg.fast_list = 0;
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
    g_cfg.d3d_thread = g_cfg.enabled ? GetPrivateProfileIntA("turbo", "D3dThread", def, ini) : 0;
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

static int mem_contains(const uint8_t *hay, size_t n, const char *needle)
{
    size_t m = lstrlenA(needle);
    if (!m || n < m)
        return 0;
    for (size_t i = 0; i + m <= n; i++)
        if (hay[i] == (uint8_t)needle[0] && memcmp(hay + i, needle, m) == 0)
            return 1;
    return 0;
}

#define PAGE_READ_MASK                                                                                                 \
    (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |                    \
     PAGE_EXECUTE_WRITECOPY)

static int mem_readable(const void *addr, size_t len)
{
    uintptr_t cur = (uintptr_t)addr, end = cur + len;
    if (end < cur)
        return 0;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((const void *)cur, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 || (mbi.Protect & PAGE_READ_MASK) == 0)
            return 0;
        uintptr_t r_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (r_end <= cur)
            return 0;
        cur = r_end;
    }
    return 1;
}

static int has_arena_str(const uint8_t *p, size_t n)
{
    return mem_contains(p, n, "BfmeFoundationProject") || mem_contains(p, n, "arena_api_interface.conf") ||
           mem_contains(p, n, "bfme_api_interface_");
}

int arena_dinput8_loaded(void)
{
    HMODULE di = GetModuleHandleA("dinput8.dll");
    if (!di || di == g_self_inst)
        return 0;
    const uint8_t *b = (const uint8_t *)di;
    if (!mem_readable(b, 0x40) || b[0] != 'M' || b[1] != 'Z')
        return 0;
    uint32_t pe = *(const uint32_t *)(b + 0x3c);
    if (pe < 0x40 || pe > 4096 - 84 || !mem_readable(b + pe, 84) || memcmp(b + pe, "PE\0\0", 4) != 0)
        return 0;
    uint16_t ns = *(const uint16_t *)(b + pe + 6);
    uint16_t opt = *(const uint16_t *)(b + pe + 20);
    if (opt < 60 || opt > 1024 || ns == 0 || ns > 64)
        return 0;
    uint32_t img_sz = *(const uint32_t *)(b + pe + 80);
    uint32_t sec_off = pe + 24u + (uint32_t)opt;
    uint32_t sec_end = sec_off + (uint32_t)ns * 40u;
    if (img_sz < sec_end || img_sz > (128u << 20) || !mem_readable(b + sec_off, (size_t)ns * 40u))
        return 0;
    for (uint16_t i = 0; i < ns && i < 32; i++) {
        const uint8_t *sec = b + sec_off + (uint32_t)i * 40u;
        uint32_t vsz = *(const uint32_t *)(sec + 8);
        uint32_t vad = *(const uint32_t *)(sec + 12);
        uint32_t rsz = *(const uint32_t *)(sec + 16);
        uint32_t ch = *(const uint32_t *)(sec + 36);
        uint32_t sz = vsz ? vsz : rsz;
        if (!sz || vad >= img_sz || (ch & 0x40000000u) == 0)
            continue;
        if (sz > img_sz - vad)
            sz = img_sz - vad;
        if (sz > (16u << 20))
            sz = (16u << 20);
        uintptr_t cur = (uintptr_t)(b + vad), end = cur + sz, run = 0;
        while (cur < end) {
            MEMORY_BASIC_INFORMATION mbi;
            uintptr_t next = end;
            int ok = 0;
            if (VirtualQuery((const void *)cur, &mbi, sizeof mbi)) {
                uintptr_t r_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
                if (r_end > cur && r_end < next)
                    next = r_end;
                ok = mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
                     (mbi.Protect & PAGE_READ_MASK) != 0;
            }
            if (ok) {
                if (!run)
                    run = cur;
            } else if (run) {
                if (has_arena_str((const uint8_t *)run, cur - run))
                    return 1;
                run = 0;
            }
            if (!ok && next <= cur)
                break;
            cur = next;
        }
        if (run && has_arena_str((const uint8_t *)run, end - run))
            return 1;
    }
    return 0;
}

static void dxvk_home_install(void)
{
    char p[MAX_PATH], conf[MAX_PATH];
    if (!g_cfg.dxvk || !g_home[0])
        return;
    if (arena_dinput8_loaded()) {
        tlog("dxvk: BFME Arena active in dinput8.dll - keeping native Direct3D 9 for Arena overlay");
        return;
    }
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
static HANDLE g_inst_mutex;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        char self_path[MAX_PATH] = "", mname[64];
        g_self_inst = inst;
        DisableThreadLibraryCalls(inst);

        wsprintfA(mname, "Local\\RotWK_Turbo_Active_%lu", (unsigned long)GetCurrentProcessId());
        HANDLE mx = CreateMutexA(NULL, FALSE, mname);
        if (mx && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mx);
            return TRUE;
        }
        g_inst_mutex = mx;
        g_primary = 1;
        GetModuleFileNameA(inst, self_path, MAX_PATH);

        DWORD n = GetModuleFileNameA(NULL, g_dir, MAX_PATH);
        if (!n || n >= MAX_PATH)
            n = GetModuleFileNameA(inst, g_dir, MAX_PATH);
        while (n && g_dir[n - 1] != '\\' && g_dir[n - 1] != '/')
            n--;
        g_dir[n] = 0;
        const char *via = self_path;
        if (n && lstrlenA(self_path) > (int)n && memcmp(self_path, g_dir, n) == 0)
            via = self_path + n;
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpc_ms = 1000.0 / (double)f.QuadPart;
        find_home();
        load_config();
        tlog_open();
        tlog("RotWK Turbo %s loaded from %s (%s)%s", TURBO_VER_STR, g_dir, via[0] ? via : "dll",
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
        if (g_cfg.fast_lighteq && !fastlighteq_install())
            g_cfg.fast_lighteq = 0;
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
        if (g_cfg.d3d_thread && arena_dinput8_loaded()) {
            tlog("d3d thread: BFME Arena active in dinput8.dll - off");
            g_cfg.d3d_thread = 0;
        }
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
        if (g_inst_mutex) {
            tlog("unloaded");
            CloseHandle(g_inst_mutex);
            g_inst_mutex = NULL;
        }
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
