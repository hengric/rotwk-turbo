#include "app.h"
#include <stdarg.h>

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

void *memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n)
{
    volatile unsigned char *dp = d;
    const unsigned char *sp = s;
    if (dp <= sp || dp >= sp + n)
        return memcpy(d, s, n);
    while (n--)
        dp[n] = sp[n];
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const volatile unsigned char *p = a, *q = b;
    for (size_t i = 0; i < n; i++)
        if (p[i] != q[i])
            return p[i] < q[i] ? -1 : 1;
    return 0;
}

void *mem_alloc(size_t n)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1);
}

void mem_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

void buf_add(Buf *b, const void *s, int n)
{
    if (b->n + n + 1 > b->cap) {
        int cap = (b->n + n + 1) * 2 + 256;
        char *p = mem_alloc(cap);
        if (b->p) {
            memcpy(p, b->p, b->n);
            mem_free(b->p);
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

void buf_str(Buf *b, const char *s)
{
    buf_add(b, s, a_len(s));
}

void buf_free(Buf *b)
{
    mem_free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

int a_len(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static char a_low(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

int a_ieq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a_low(a[i]) != a_low(b[i]))
            return 0;
    return 1;
}

const char *a_find(const char *hay, int n, const char *needle)
{
    int m = a_len(needle);
    for (int i = 0; i + m <= n; i++)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, m) == 0)
            return hay + i;
    return NULL;
}

int a_atoi(const char *s)
{
    int neg = 0, v = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

double a_atof(const char *s)
{
    double v = 0, f = 0.1;
    while (*s == ' ')
        s++;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    if (*s == '.')
        for (s++; *s >= '0' && *s <= '9'; s++, f *= 0.1)
            v += (*s - '0') * f;
    return v;
}

int w_fmt(WCHAR *out, int cap, const WCHAR *fmt, ...)
{
    WCHAR tmp[1100];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfW(tmp, fmt, ap);
    va_end(ap);
    lstrcpynW(out, tmp, cap);
    return n < cap ? n : cap - 1;
}

void w_cat(WCHAR *out, int cap, const WCHAR *s)
{
    int n = lstrlenW(out);
    if (n < cap - 1)
        lstrcpynW(out + n, s, cap - n);
}

void w_num1(WCHAR *out, double v)
{
    int t = (int)(v * 10.0 + 0.5);
    if (t < 0)
        t = 0;
    wsprintfW(out, L"%d.%d", t / 10, t % 10);
}

void path_join(WCHAR *out, const WCHAR *dir, const WCHAR *name)
{
    lstrcpynW(out, dir, MAX_PATH);
    int n = lstrlenW(out);
    if (n && out[n - 1] != L'\\' && n < MAX_PATH - 1)
        out[n++] = L'\\', out[n] = 0;
    lstrcpynW(out + n, name, MAX_PATH - n);
}

BYTE *file_read(const WCHAR *path, DWORD *size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD n = GetFileSize(h, NULL), got = 0;
    BYTE *d = n < 0x8000000 ? mem_alloc(n + 2) : NULL;
    if (d && n && (!ReadFile(h, d, n, &got, NULL) || got != n)) {
        mem_free(d);
        d = NULL;
    }
    CloseHandle(h);
    if (d && size)
        *size = n;
    return d;
}

DWORD file_write(const WCHAR *path, const void *data, DWORD size)
{
    WCHAR tmp[MAX_PATH + 16];
    lstrcpynW(tmp, path, MAX_PATH);
    lstrcatW(tmp, L".turbo-tmp");
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError();
    DWORD wr = 0, e = 0;
    if (!WriteFile(h, data, size, &wr, NULL) || wr != size)
        e = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!e) {
        DWORD at = GetFileAttributesW(path);
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_READONLY))
            SetFileAttributesW(path, at & ~FILE_ATTRIBUTE_READONLY);
        if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            e = GetLastError();
    }
    if (e)
        DeleteFileW(tmp);
    return e;
}

int file_exists(const WCHAR *path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

int dir_exists(const WCHAR *path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

int file_equals(const WCHAR *path, const void *data, DWORD size)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa) || fa.nFileSizeHigh || fa.nFileSizeLow != size)
        return 0;
    DWORD n;
    BYTE *d = file_read(path, &n);
    int eq = d && n == size && memcmp(d, data, size) == 0;
    mem_free(d);
    return eq;
}

static const WCHAR *exe_dir(void)
{
    static WCHAR dir[MAX_PATH];
    if (!dir[0]) {
        WCHAR *last = NULL, *s;
        GetModuleFileNameW(NULL, dir, MAX_PATH);
        for (s = dir; *s; s++)
            if (*s == L'\\')
                last = s;
        if (last)
            *last = 0;
        else
            lstrcpyW(dir, L".");
    }
    return dir;
}

const BYTE *res_get(int id, DWORD *size)
{
    static const struct {
        int id;
        const WCHAR *rel;
    } MAP[] = {
        {RES_DINPUT8, L"files\\dinput8.dll"},     {RES_D3D9, L"files\\d3d9.dll"},
        {RES_DXVKCONF, L"files\\dxvk.conf"},       {RES_INI, L"files\\rotwk_turbo.ini"},
        {RES_MAP, L"maps\\zz bench 80\\zz bench 80.map"}, {RES_LIC_DXVK, L"licenses\\DXVK_LICENSE.txt"},
        {RES_LIC_MH, L"licenses\\MinHook_LICENSE.txt"},
    };
    static struct {
        int id;
        BYTE *data;
        DWORD size;
    } cache[8];
    static int ncache;
    for (int i = 0; i < ncache; i++)
        if (cache[i].id == id) {
            *size = cache[i].size;
            return cache[i].data;
        }
    *size = 0;
    const WCHAR *rel = NULL;
    for (int i = 0; i < (int)(sizeof MAP / sizeof MAP[0]); i++)
        if (MAP[i].id == id)
            rel = MAP[i].rel;
    if (!rel)
        return NULL;
    WCHAR p[MAX_PATH];
    path_join(p, exe_dir(), rel);
    DWORD n = 0;
    BYTE *d = file_read(p, &n);
    if (!d)
        return NULL;
    if (ncache < (int)(sizeof cache / sizeof cache[0])) {
        cache[ncache].id = id;
        cache[ncache].data = d;
        cache[ncache].size = n;
        ncache++;
    }
    *size = n;
    return d;
}
int kit_files_present(void)
{
    static const WCHAR *const need[] = {L"files\\dinput8.dll", L"files\\d3d9.dll", L"files\\dxvk.conf",
                                        L"files\\rotwk_turbo.ini"};
    for (int i = 0; i < (int)(sizeof need / sizeof need[0]); i++) {
        WCHAR p[MAX_PATH];
        path_join(p, exe_dir(), need[i]);
        if (!file_exists(p))
            return 0;
    }
    return 1;
}
void err_text(DWORD e, WCHAR *out, int cap)
{
    int id = e == ERR_RUNNING ? T_E_RUNNING : e == ERR_NOGAME ? T_E_NOGAME : e == ERR_NOTINST ? T_E_NOTINST
           : e == ERR_UCRT ? T_E_UCRT : -1;
    if (id >= 0) {
        lstrcpynW(out, T(id), cap);
        return;
    }
    WCHAR msg[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, msg, 256, NULL);
    while (n && (msg[n - 1] == L'\r' || msg[n - 1] == L'\n' || msg[n - 1] == L'.' || msg[n - 1] == L' '))
        msg[--n] = 0;
    w_fmt(out, cap, n ? L"%s (%lu)" : L"%s%lu", n ? msg : L"Windows error ", (unsigned long)e);
}
