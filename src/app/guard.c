#include "app.h"
#include <shlobj.h>
#include <tlhelp32.h>

static const WCHAR RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR RUN_NAME[] = L"RotWK Turbo guard";
static const WCHAR GUARD_MUTEX[] = L"Local\\RotWKTurboGuard";
static const WCHAR GUARD_QUIT[] = L"Local\\RotWKTurboGuardQuit";
static const WCHAR ARENA_EXE[] = L"BfmeFoundationProject_OnlineArena.exe";

int home_dir(WCHAR *out)
{
    WCHAR b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ROTWK_TURBO_HOME", out, MAX_PATH - 40);
    if (n && n < MAX_PATH - 40) {
        while (n > 3 && (out[n - 1] == L'\\' || out[n - 1] == L'/'))
            out[--n] = 0;
        return 1;
    }

    n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH - 40);
    if ((!n || n >= MAX_PATH - 40) && FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, b))) {
        out[0] = 0;
        return 0;
    }
    path_join(out, b, L"RotWK Turbo");
    return 1;
}

DWORD home_make(void)
{
    static const WCHAR *const SUB[] = {L"", L"dxvk", L"backup"};
    WCHAR h[MAX_PATH], p[MAX_PATH];
    if (!home_dir(h))
        return ERROR_PATH_NOT_FOUND;
    for (int i = 0; i < 3; i++) {
        if (SUB[i][0])
            path_join(p, h, SUB[i]);
        else
            lstrcpyW(p, h);
        if (!CreateDirectoryW(p, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
            return GetLastError();
    }
    return 0;
}

static int appdata_sub(const WCHAR *name, WCHAR *out)
{
    WCHAR b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", b, MAX_PATH - 64);
    if ((!n || n >= MAX_PATH - 64) && FAILED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, b)))
        return 0;
    path_join(out, b, name);
    return 1;
}

int bfme_launcher_present(void)
{
    static const WCHAR *const DIRS[] = {L"BFME All In One Launcher", L"BFME Workshop", L"BFME Competetive Arena"};
    WCHAR p[MAX_PATH];
    for (int i = 0; i < 3; i++)
        if (appdata_sub(DIRS[i], p) && dir_exists(p))
            return 1;
    return 0;
}

int guard_running(void)
{
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, GUARD_MUTEX);
    if (!m)
        return 0;
    CloseHandle(m);
    return 1;
}

int guard_registered(void)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return 0;
    int r = RegQueryValueExW(k, RUN_NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
    RegCloseKey(k);
    return r;
}

void guard_stop(void)
{
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, GUARD_QUIT);
    if (!ev)
        return;
    SetEvent(ev);
    CloseHandle(ev);
    for (int i = 0; i < 50 && guard_running(); i++)
        Sleep(100);
}

DWORD guard_enable(const WCHAR *dir, int on)
{
    WCHAR home[MAX_PATH], exe[MAX_PATH], self[MAX_PATH], cmd[MAX_PATH + 32];
    HKEY k;
    guard_stop();
    if (!on) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            RegDeleteValueW(k, RUN_NAME);
            RegCloseKey(k);
        }
        cfg_set(L"GuardDir", L"");
        return 0;
    }
    if (!home_dir(home))
        return ERROR_PATH_NOT_FOUND;
    path_join(exe, home, L"RotWK_Turbo.exe");
    GetModuleFileNameW(NULL, self, MAX_PATH);
    if (lstrcmpiW(self, exe) != 0 && !CopyFileW(self, exe, FALSE))
        return GetLastError();
    cfg_set(L"GuardDir", dir);
    w_fmt(cmd, MAX_PATH + 32, L"\"%s\" /guard", exe);
    DWORD e = RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    if (e)
        return e;
    e = RegSetValueExW(k, RUN_NAME, 0, REG_SZ, (const BYTE *)cmd, (DWORD)(lstrlenW(cmd) + 1) * sizeof(WCHAR));
    RegCloseKey(k);
    if (e)
        return e;
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, home, &si, &pi))
        return GetLastError();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

static WCHAR g_home[MAX_PATH];

static void glog(const WCHAR *fmt, ...)
{
    WCHAR msg[700], line[800], p[MAX_PATH], old[MAX_PATH];
    char u[2400];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfW(msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wsprintfW(line, L"%04u-%02u-%02u %02u:%02u:%02u  %s\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
              st.wSecond, msg);
    path_join(p, g_home, L"guard.log");
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(p, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 256 * 1024) {
        path_join(old, g_home, L"guard.old.log");
        MoveFileExW(p, old, MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE h = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    int m = WideCharToMultiByte(CP_UTF8, 0, line, -1, u, sizeof u, NULL, NULL);
    DWORD wr;
    if (m > 1)
        WriteFile(h, u, (DWORD)m - 1, &wr, NULL);
    CloseHandle(h);
}

static int process_running(const WCHAR *exe)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    int run = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !run; ok = Process32NextW(snap, &pe))
        run = lstrcmpiW(pe.szExeFile, exe) == 0;
    CloseHandle(snap);
    return run;
}

static int sync_running(void)
{
    WCHAR cfg[MAX_PATH], pat[MAX_PATH];
    if (!appdata_sub(L"BFME Workshop\\Config", cfg))
        return 0;
    path_join(pat, cfg, L"*.syncing");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULONGLONG t = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
    int fresh = 0;
    do {
        ULONGLONG w = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        if (t < w + 10ull * 60 * 10000000)
            fresh = 1;
    } while (!fresh && FindNextFileW(h, &fd));
    FindClose(h);
    return fresh;
}

static int is_arena_addon(const WCHAR *path)
{
    DWORD n;
    BYTE *d = file_read(path, &n);
    int r = d && a_find((const char *)d, (int)n, "BfmeFoundationProject_BfmeInterface") != NULL;
    mem_free(d);
    return r;
}

static void guard_check(const WCHAR *dir)
{
    WCHAR gd[MAX_PATH], src[MAX_PATH], dst[MAX_PATH], tmp[MAX_PATH + 16];
    path_join(gd, dir, L"game.dat");
    if (pe_stamp(gd) != GAME_STAMP)
        return;
    path_join(src, g_home, L"dinput8.dll");
    path_join(dst, dir, L"dinput8.dll");
    DWORD n;
    BYTE *d = file_read(src, &n);
    if (!d)
        return;
    int replace = file_exists(dst);

    if (process_running(ARENA_EXE) || game_running(dir) ||
        (replace ? file_equals(dst, d, n) || !is_arena_addon(dst) : sync_running())) {
        mem_free(d);
        return;
    }

    lstrcpyW(tmp, dst);
    lstrcatW(tmp, L".turbo-guard");
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wr = 0, e = 0;
    if (h == INVALID_HANDLE_VALUE) {
        e = GetLastError();
    } else {
        if (!WriteFile(h, d, n, &wr, NULL) || wr != n)
            e = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
        CloseHandle(h);
        if (!e && !MoveFileExW(tmp, dst, replace ? MOVEFILE_REPLACE_EXISTING : 0))
            e = GetLastError();
        if (e)
            DeleteFileW(tmp);
    }
    mem_free(d);
    if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS)
        glog(L"dinput8.dll appeared meanwhile - left as it is");
    else if (e)
        glog(L"could not put dinput8.dll back into %s: error %lu", dir, (unsigned long)e);
    else
        glog(replace ? L"the Arena's dinput8.dll left behind replaced with RotWK Turbo's (%s)"
                     : L"dinput8.dll put back into %s", dir);
}

int guard_main(const WCHAR *dir_arg)
{
    WCHAR dir[MAX_PATH], m[MAX_PATH];
    if (dir_arg && dir_arg[0])
        dir_normalize(dir_arg, dir);
    else
        cfg_get(L"GuardDir", dir, MAX_PATH);
    if (!dir[0] || !home_dir(g_home))
        return 1;
    HANDLE mx = CreateMutexW(NULL, FALSE, GUARD_MUTEX);
    if (!mx || GetLastError() == ERROR_ALREADY_EXISTS)
        return 0;
    HANDLE quit = CreateEventW(NULL, TRUE, FALSE, GUARD_QUIT);
    if (!quit)
        return 1;
    ResetEvent(quit);
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
    glog(L"guard %s started for %s", TURBO_VER_WSTR, dir);
    HANDLE ch = INVALID_HANDLE_VALUE;
    path_join(m, g_home, L"dinput8.dll");
    for (;;) {
        if (ch == INVALID_HANDLE_VALUE)
            ch = FindFirstChangeNotificationW(dir, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
        guard_check(dir);
        HANDLE w[2] = {quit, ch};
        DWORD r = WaitForMultipleObjects(ch != INVALID_HANDLE_VALUE ? 2 : 1, w, FALSE, 60000);

        for (int i = 0; r == WAIT_OBJECT_0 + 1 && i < 15; i++) {
            if (!FindNextChangeNotification(ch)) {
                FindCloseChangeNotification(ch);
                ch = INVALID_HANDLE_VALUE;
                r = WaitForSingleObject(quit, 5000);
                break;
            }
            r = WaitForMultipleObjects(2, w, FALSE, 2000);
        }
        if (r == WAIT_OBJECT_0)
            break;
        if (r == WAIT_OBJECT_0 + 1)
            FindNextChangeNotification(ch);
        else if (r == WAIT_FAILED)
            Sleep(5000);
        if (!file_exists(m))
            break;
    }
    glog(L"guard stopped");
    if (ch != INVALID_HANDLE_VALUE)
        FindCloseChangeNotification(ch);
    CloseHandle(quit);
    CloseHandle(mx);
    return 0;
}
