#include "app.h"
#include <tlhelp32.h>
#define COBJMACROS
#include <initguid.h>
#include <dxgi.h>

static const WCHAR CFG_KEY[] = L"Software\\RotWK Turbo";

void cfg_get(const WCHAR *name, WCHAR *out, int cap)
{
    HKEY k;
    out[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CFG_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return;
    DWORD type, sz = (DWORD)(cap - 1) * sizeof(WCHAR);
    if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)out, &sz) == ERROR_SUCCESS && type == REG_SZ)
        out[sz / sizeof(WCHAR)] = 0;
    else
        out[0] = 0;
    RegCloseKey(k);
}

void cfg_set(const WCHAR *name, const WCHAR *val)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, CFG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val, (DWORD)(lstrlenW(val) + 1) * sizeof(WCHAR));
    RegCloseKey(k);
}

int dir_normalize(const WCHAR *in, WCHAR *out)
{
    WCHAR full[MAX_PATH];
    DWORD n = GetFullPathNameW(in, MAX_PATH, full, NULL);
    if (!n || n >= MAX_PATH)
        return 0;
    while (n > 3 && (full[n - 1] == L'\\' || full[n - 1] == L'/'))
        full[--n] = 0;
    lstrcpynW(out, full, MAX_PATH);
    return 1;
}

static int has_game(const WCHAR *dir)
{
    WCHAR p[MAX_PATH];
    path_join(p, dir, L"game.dat");
    return file_exists(p);
}

static int try_dir(const WCHAR *cand, WCHAR *out)
{
    WCHAR d[MAX_PATH];
    if (!cand[0] || !dir_normalize(cand, d) || !has_game(d))
        return 0;
    lstrcpynW(out, d, MAX_PATH);
    return 1;
}

static int ea_dir(HKEY root, REGSAM view, WCHAR *out)
{
    static const WCHAR KEY[] = L"SOFTWARE\\Electronic Arts\\Electronic Arts\\"
                               L"The Lord of the Rings, The Rise of the Witch-king";
    HKEY k;
    if (RegOpenKeyExW(root, KEY, 0, KEY_READ | view, &k) != ERROR_SUCCESS)
        return 0;
    WCHAR v[MAX_PATH];
    DWORD type, sz = sizeof v - sizeof(WCHAR);
    LONG r = RegQueryValueExW(k, L"InstallPath", NULL, &type, (BYTE *)v, &sz);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
        return 0;
    v[sz / sizeof(WCHAR)] = 0;
    return try_dir(v, out);
}

int find_game_dir(WCHAR *out)
{
    WCHAR v[MAX_PATH];
    cfg_get(L"GameDir", v, MAX_PATH);
    if (try_dir(v, out) || ea_dir(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, out) ||
        ea_dir(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, out) || ea_dir(HKEY_CURRENT_USER, 0, out))
        return 1;
    GetModuleFileNameW(NULL, v, MAX_PATH);
    for (int up = 0; up < 3; up++) {
        WCHAR *s = v + lstrlenW(v);
        while (s > v && *s != L'\\')
            s--;
        *s = 0;
        if (try_dir(v, out))
            return 1;
    }
    out[0] = 0;
    return 0;
}

DWORD pe_stamp(const WCHAR *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    BYTE hd[4096];
    DWORD got = 0, stamp = 0;
    if (ReadFile(h, hd, sizeof hd, &got, NULL) && got >= 0x40) {
        DWORD pe = *(DWORD *)(hd + 0x3c);
        if (pe + 12 <= got && hd[pe] == 'P' && hd[pe + 1] == 'E')
            stamp = *(DWORD *)(hd + pe + 8);
    }
    CloseHandle(h);
    return stamp;
}

int dll_info(const WCHAR *path, WCHAR *ver, DWORD *vernum, int *same, WCHAR *date)
{
    ver[0] = date[0] = 0;
    *vernum = 0;
    *same = 0;
    DWORD n;
    BYTE *d = file_read(path, &n);
    if (!d)
        return 0;
    int ours = a_find((const char *)d, (int)n, "RotWK Turbo") != NULL;
    DWORD rn;
    const BYTE *rd = res_get(RES_DINPUT8, &rn);
    *same = rd && n == rn && memcmp(d, rd, n) == 0;
    for (DWORD i = 0; ours && i + 16 <= n; i++) {
        DWORD *ff = (DWORD *)(d + i);
        if (ff[0] == 0xFEEF04BDu && ff[1] == 0x00010000u) {
            DWORD a = HIWORD(ff[2]), b = LOWORD(ff[2]), c = HIWORD(ff[3]);
            *vernum = (a << 16) | (b << 8) | c;
            wsprintfW(ver, L"%lu.%lu.%lu", (unsigned long)a, (unsigned long)b, (unsigned long)c);
            break;
        }
    }
    mem_free(d);
    if (!ours)
        return 2;
    if (!*vernum) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        SYSTEMTIME st;
        FILETIME lt;
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) && FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt) &&
            FileTimeToSystemTime(&lt, &st))
            wsprintfW(date, L"%02u.%02u.%04u", st.wDay, st.wMonth, st.wYear);
    }
    return 1;
}

int plugin_info(const WCHAR *dir, WCHAR *ver, DWORD *vernum, int *same, WCHAR *date)
{
    static const WCHAR *const REL[2] = {L"mss\\rotwk_turbo.asi", L"dsound.dll"};
    WCHAR p[MAX_PATH];
    for (int i = 0; i < 2; i++) {
        path_join(p, dir, REL[i]);
        if (dll_info(p, ver, vernum, same, date) == 1)
            return i + 1;
    }
    ver[0] = date[0] = 0;
    *vernum = 0;
    *same = 0;
    return 0;
}

static int same_dir_of(const WCHAR *exe, const WCHAR *dir)
{
    WCHAR d[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    lstrcpynW(d, exe, MAX_PATH);
    WCHAR *s = d + lstrlenW(d);
    while (s > d && *s != L'\\')
        s--;
    *s = 0;
    if (!GetLongPathNameW(d, a, MAX_PATH))
        lstrcpynW(a, d, MAX_PATH);
    if (!GetLongPathNameW(dir, b, MAX_PATH))
        lstrcpynW(b, dir, MAX_PATH);
    return lstrcmpiW(a, b) == 0;
}

int game_running(const WCHAR *dir)
{
    static const WCHAR *const NAMES[] = {L"game.dat", L"lotrbfme2ep1.exe", L"worldbuilder.exe"};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    int run = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !run; ok = Process32NextW(snap, &pe)) {
        int k = -1;
        for (int i = 0; i < 3; i++)
            if (lstrcmpiW(pe.szExeFile, NAMES[i]) == 0)
                k = i;
        if (k < 0)
            continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        WCHAR path[MAX_PATH];
        DWORD n = MAX_PATH, code = STILL_ACTIVE;
        if (h && GetExitCodeProcess(h, &code) && code != STILL_ACTIVE)
            run = 0;
        else if (h && QueryFullProcessImageNameW(h, 0, path, &n))
            run = same_dir_of(path, dir);
        else
            run = k == 0;
        if (h)
            CloseHandle(h);
    }
    CloseHandle(snap);
    return run;
}

int dir_writable(const WCHAR *dir)
{
    WCHAR p[MAX_PATH];
    path_join(p, dir, L"_turbo_write_test.tmp");
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE,
                           NULL);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() != ERROR_ACCESS_DENIED;
    CloseHandle(h);
    return 1;
}

int is_elevated(void)
{
    HANDLE tok;
    TOKEN_ELEVATION el = {0};
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok))
        return 0;
    int r = GetTokenInformation(tok, TokenElevation, &el, sizeof el, &n) && el.TokenIsElevated;
    CloseHandle(tok);
    return r;
}

const char *wine_version(void)
{
    typedef const char *(CDECL * PFN)(void);
    PFN f = (PFN)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version");
    return f ? f() : NULL;
}

DWORD windows_build(void)
{
    typedef LONG(WINAPI * PFN)(OSVERSIONINFOW *);
    PFN f = (PFN)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = {sizeof v};
    if (!f || f(&v) != 0)
        return 0;
    return v.dwMajorVersion >= 10 ? v.dwBuildNumber : 0;
}

void wine_override(const WCHAR *dll, int on)
{
    static const WCHAR KEY[] = L"Software\\Wine\\AppDefaults\\game.dat\\DllOverrides";
    HKEY k;
    if (!on) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, KEY, 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS)
            return;
        DWORD values = 1, subkeys = 1;
        RegDeleteValueW(k, dll);
        RegQueryInfoKeyW(k, NULL, NULL, NULL, &subkeys, NULL, NULL, &values, NULL, NULL, NULL, NULL);
        RegCloseKey(k);
        if (!values && !subkeys)
            RegDeleteKeyW(HKEY_CURRENT_USER, KEY);
        return;
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    static const WCHAR NB[] = L"native,builtin";
    RegSetValueExW(k, dll, 0, REG_SZ, (const BYTE *)NB, sizeof NB);
    RegCloseKey(k);
}

int ucrt_present(void)
{
    HMODULE m = LoadLibraryW(L"api-ms-win-crt-runtime-l1-1-0.dll");
    if (m)
        FreeLibrary(m);
    return m != NULL;
}

typedef void *VkInstance;
typedef void *VkPhysicalDevice;
typedef int32_t VkResult;
typedef void(WINAPI *PFN_void)(void);
typedef struct {
    uint32_t sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;
typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;
typedef PFN_void(WINAPI *PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult(WINAPI *PFN_vkEnumerateInstanceVersion)(uint32_t *);
typedef VkResult(WINAPI *PFN_vkCreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
typedef void(WINAPI *PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult(WINAPI *PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void(WINAPI *PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, void *);

#define VK_CPU 4

static void put(HANDLE out, const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(line, fmt, ap);
    va_end(ap);
    DWORD wr;
    if (out && out != INVALID_HANDLE_VALUE && n > 0)
        WriteFile(out, line, (DWORD)n, &wr, NULL);
}

int vk_check_main(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
    if (!vk) {
        put(out, "RESULT 2\n");
        return 2;
    }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk, "vkGetInstanceProcAddr");
    if (!gipa) {
        put(out, "RESULT 2\n");
        return 2;
    }
    PFN_vkEnumerateInstanceVersion eiv = (PFN_vkEnumerateInstanceVersion)(void *)gipa(NULL,
                                                                                      "vkEnumerateInstanceVersion");
    uint32_t loader = 1u << 22;
    if (eiv)
        eiv(&loader);
    put(out, "LOADER %u\n", loader);
    if (loader < VK_13) {
        put(out, "RESULT 1\n");
        return 1;
    }
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)(void *)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {0, NULL, "RotWK Turbo", 1, "RotWK Turbo", 1, VK_13};
    VkInstanceCreateInfo info = {1, NULL, 0, &app, 0, NULL, 0, NULL};
    VkInstance inst = NULL;
    if (!ci || ci(&info, NULL, &inst) != 0 || !inst) {
        put(out, "RESULT 2\n");
        return 2;
    }
    PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)(void *)gipa(inst,
                                                                                      "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties gpp = (PFN_vkGetPhysicalDeviceProperties)(void *)gipa(
        inst, "vkGetPhysicalDeviceProperties");
    PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)(void *)gipa(inst, "vkDestroyInstance");
    VkPhysicalDevice dev[8];
    uint32_t n = 8;
    int best = 2;
    if (epd && gpp && epd(inst, &n, dev) >= 0) {
        for (uint32_t i = 0; i < n && i < 8; i++) {
            static uint8_t props[4096];
            memset(props, 0, sizeof props);
            gpp(dev[i], props);
            uint32_t api = *(uint32_t *)props, type = *(uint32_t *)(props + 16);
            props[20 + 255] = 0;
            put(out, "GPU %u %u %u %u %s\n", *(uint32_t *)(props + 8), *(uint32_t *)(props + 12), type, api,
                (const char *)(props + 20));
            if (api >= VK_13 && type != VK_CPU)
                best = 0;
            else if (best == 2)
                best = 1;
        }
    }
    if (di)
        di(inst, NULL);
    put(out, "RESULT %d\n", best);
    return best;
}

static const char *next_tok(const char *s, const char **tok, int *len)
{
    while (*s == ' ')
        s++;
    *tok = s;
    while (*s && *s != ' ' && *s != '\n' && *s != '\r')
        s++;
    *len = (int)(s - *tok);
    return s;
}

void vk_run(VkInfo *vi)
{
    static char buf[16384];
    WCHAR exe[MAX_PATH], cmd[MAX_PATH + 32];
    vi->n = 0;
    vi->result = -1;
    vi->err[0] = 0;
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    w_fmt(cmd, MAX_PATH + 32, L"\"%s\" /vkcheck", exe);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 65536)) {
        err_text(GetLastError(), vi->err, 64);
        InterlockedExchange(&vi->done, 1);
        return;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        err_text(GetLastError(), vi->err, 64);
        CloseHandle(rd);
        CloseHandle(wr);
        InterlockedExchange(&vi->done, 1);
        return;
    }
    CloseHandle(wr);
    if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 9);
        lstrcpyW(vi->err, L"timeout 20 s");
    }
    DWORD total = 0, got, code = 0;
    while (total < sizeof buf - 1 && ReadFile(rd, buf + total, sizeof buf - 1 - total, &got, NULL) && got)
        total += got;
    buf[total] = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
    for (const char *s = buf; *s;) {
        const char *t;
        int len;
        s = next_tok(s, &t, &len);
        if (len == 6 && a_ieq(t, "LOADER", 6)) {
            vi->loader = (DWORD)a_atoi(s);
        } else if (len == 3 && a_ieq(t, "GPU", 3) && vi->n < 8) {
            VkGpu *g = &vi->gpu[vi->n++];
            const char *v;
            int vl;
            s = next_tok(s, &v, &vl), g->vendor = (DWORD)a_atoi(v);
            s = next_tok(s, &v, &vl), g->device = (DWORD)a_atoi(v);
            s = next_tok(s, &v, &vl), g->type = (DWORD)a_atoi(v);
            s = next_tok(s, &v, &vl), g->api = (DWORD)a_atoi(v);
            while (*s == ' ')
                s++;
            const char *e = s;
            while (*e && *e != '\n' && *e != '\r')
                e++;
            int m = MultiByteToWideChar(CP_UTF8, 0, s, (int)(e - s), g->name, 127);
            g->name[m > 0 ? m : 0] = 0;
            s = e;
        } else if (len == 6 && a_ieq(t, "RESULT", 6)) {
            vi->result = a_atoi(s);
        }
        while (*s && *s != '\n')
            s++;
        if (*s)
            s++;
    }
    if (vi->result < 0 && !vi->err[0])
        wsprintfW(vi->err, L"code %08lX", (unsigned long)code);
    InterlockedExchange(&vi->done, 1);
}

int hw_gpus(HwGpu *out, int max)
{
    HMODULE m = LoadLibraryW(L"dxgi.dll");
    typedef HRESULT(WINAPI * PFN)(REFIID, void **);
    PFN create = m ? (PFN)(void *)GetProcAddress(m, "CreateDXGIFactory1") : NULL;
    IDXGIFactory1 *f = NULL;
    if (!create || FAILED(create(&IID_IDXGIFactory1, (void **)&f)) || !f)
        return 0;
    int n = 0;
    IDXGIAdapter1 *a;
    for (UINT i = 0; n < max && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            !(d.VendorId == 0x1414 && d.DeviceId == 0x8c)) {
            lstrcpynW(out[n].name, d.Description, 128);
            out[n].vendor = d.VendorId;
            out[n].device = d.DeviceId;
            n++;
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    return n;
}

static const WCHAR GPU_KEY[] = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";

static void gpu_read(const WCHAR *exe, WCHAR *val, int cap)
{
    HKEY k;
    val[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, GPU_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return;
    DWORD type, sz = (DWORD)(cap - 1) * sizeof(WCHAR);
    if (RegQueryValueExW(k, exe, NULL, &type, (BYTE *)val, &sz) == ERROR_SUCCESS && type == REG_SZ)
        val[sz / sizeof(WCHAR)] = 0;
    else
        val[0] = 0;
    RegCloseKey(k);
}

static WCHAR *gpu_field(WCHAR *val)
{
    for (WCHAR *s = val; *s; s++)
        if ((s == val || s[-1] == L';') && CompareStringW(LOCALE_INVARIANT, NORM_IGNORECASE, s, 14,
                                                           L"GpuPreference=", 14) == CSTR_EQUAL)
            return s;
    return NULL;
}

int gpupref_get(const WCHAR *dir)
{
    WCHAR exe[MAX_PATH], val[512];
    path_join(exe, dir, L"game.dat");
    gpu_read(exe, val, 512);
    WCHAR *f = gpu_field(val);
    return f ? (int)(f[14] - L'0') : -1;
}

DWORD gpupref_set(const WCHAR *dir, int pref)
{
    WCHAR exe[MAX_PATH], val[512], out[600];
    path_join(exe, dir, L"game.dat");
    gpu_read(exe, val, 512);
    WCHAR *f = gpu_field(val);
    if (f) {
        WCHAR *e = f;
        while (*e && *e != L';')
            e++;
        if (*e)
            e++;
        memmove(f, e, (lstrlenW(e) + 1) * sizeof(WCHAR));
    }
    lstrcpynW(out, val, 512);
    if (pref)
        w_fmt(out + lstrlenW(out), 64, L"GpuPreference=%d;", pref);
    HKEY k;
    DWORD e = (DWORD)RegCreateKeyExW(HKEY_CURRENT_USER, GPU_KEY, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &k, NULL);
    if (e)
        return e;
    if (out[0])
        e = (DWORD)RegSetValueExW(k, exe, 0, REG_SZ, (const BYTE *)out, (DWORD)(lstrlenW(out) + 1) * sizeof(WCHAR));
    else {
        e = (DWORD)RegDeleteValueW(k, exe);
        if (e == ERROR_FILE_NOT_FOUND)
            e = 0;
    }
    RegCloseKey(k);
    return e;
}
