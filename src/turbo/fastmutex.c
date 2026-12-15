#include "turbo.h"

#define VA_DX_MUTEX 0x00dd1fd8u
#define SLOTS       256

typedef struct {
    volatile HANDLE h;
    volatile LONG live;
    DWORD owner;
    LONG depth;
    CRITICAL_SECTION cs;
} FastMutex;

static FastMutex g_mx[SLOTS];
static CRITICAL_SECTION g_reg;
static FastMutex g_dx;
static LONG g_used;
volatile LONG g_dxlock_acquires;

static DWORD(WINAPI *real_WaitForSingleObject)(HANDLE, DWORD);
static BOOL(WINAPI *real_ReleaseMutex)(HANDLE);
static HANDLE(WINAPI *real_CreateMutexA)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
static BOOL(WINAPI *real_CloseHandle)(HANDLE);
static DWORD(WINAPI *real_WaitForMultipleObjects)(DWORD, const HANDLE *, BOOL, DWORD);

static unsigned slot_of(HANDLE h) { return (unsigned)((uintptr_t)h >> 2) & (SLOTS - 1); }

static FastMutex *find(HANDLE h)
{
    if (!h)
        return NULL;
    if (!g_cfg.fast_mutex)
        return h == *(HANDLE *)VA_DX_MUTEX ? &g_dx : NULL;
    for (unsigned i = slot_of(h), n = 0; n < SLOTS; n++, i = (i + 1) & (SLOTS - 1)) {
        if (g_mx[i].h == h)
            return g_mx[i].live ? &g_mx[i] : NULL;
        if (!g_mx[i].h)
            return NULL;
    }
    return NULL;
}

static void register_mutex(HANDLE h)
{
    EnterCriticalSection(&g_reg);
    for (unsigned i = slot_of(h), n = 0; n < SLOTS; n++, i = (i + 1) & (SLOTS - 1)) {
        FastMutex *m = &g_mx[i];
        if (m->h && m->h != h)
            continue;
        if (!m->h) {
            InitializeCriticalSectionAndSpinCount(&m->cs, 4000);
            g_used++;
        }
        m->owner = 0;
        m->depth = 0;
        MemoryBarrier();
        m->h = h;
        m->live = 1;
        LeaveCriticalSection(&g_reg);
        return;
    }
    LeaveCriticalSection(&g_reg);
    tlog("fastmutex: table full, mutex %p stays a kernel mutex", (void *)h);
}

static HANDLE WINAPI my_CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCSTR name)
{
    HANDLE h = real_CreateMutexA(sa, owned, name);
    if (h && !owned && !name) {
        DWORD err = GetLastError();
        register_mutex(h);
        SetLastError(err);
    }
    return h;
}

static BOOL WINAPI my_CloseHandle(HANDLE h)
{
    FastMutex *m = find(h);
    if (m && m != &g_dx)
        m->live = 0;
    return real_CloseHandle(h);
}

static DWORD WINAPI my_WaitForSingleObject(HANDLE h, DWORD ms)
{
    FastMutex *m = find(h);
    if (!m)
        return real_WaitForSingleObject(h, ms);
    if (h == *(HANDLE *)VA_DX_MUTEX)
        InterlockedIncrement(&g_dxlock_acquires);
    if (ms == INFINITE) {
        EnterCriticalSection(&m->cs);
    } else if (!TryEnterCriticalSection(&m->cs)) {
        DWORD t0 = GetTickCount();
        do {
            if (GetTickCount() - t0 >= ms)
                return WAIT_TIMEOUT;
            Sleep(ms ? 1 : 0);
        } while (!TryEnterCriticalSection(&m->cs));
    }
    m->owner = GetCurrentThreadId();
    m->depth++;
    return WAIT_OBJECT_0;
}

static BOOL WINAPI my_ReleaseMutex(HANDLE h)
{
    FastMutex *m = find(h);
    if (!m)
        return real_ReleaseMutex(h);
    if (m->owner != GetCurrentThreadId() || m->depth <= 0) {
        SetLastError(ERROR_NOT_OWNER);
        return FALSE;
    }
    if (--m->depth == 0)
        m->owner = 0;
    LeaveCriticalSection(&m->cs);
    return TRUE;
}

static DWORD WINAPI my_WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms)
{
    static LONG warned;
    for (DWORD i = 0; i < n && hs; i++)
        if (find(hs[i]) && !InterlockedExchange(&warned, 1))
            tlog("fastmutex: WARNING WaitForMultipleObjects on fast mutex %p from %p - not synchronized",
                 (void *)hs[i], __builtin_return_address(0));
    return real_WaitForMultipleObjects(n, hs, all, ms);
}

#define PATCH(dll, name, var, fn) (*(void **)&(var) = iat_patch(dll, name, (void *)(fn)))

int fastmutex_install(void)
{
    InitializeCriticalSection(&g_reg);
    InitializeCriticalSectionAndSpinCount(&g_dx.cs, 4000);
    if (!PATCH("kernel32.dll", "WaitForSingleObject", real_WaitForSingleObject, my_WaitForSingleObject) ||
        !PATCH("kernel32.dll", "ReleaseMutex", real_ReleaseMutex, my_ReleaseMutex)) {
        tlog("fastmutex: imports not found (wait %p, release %p) - not active", (void *)real_WaitForSingleObject,
             (void *)real_ReleaseMutex);
        return 0;
    }
    if (g_cfg.fast_mutex) {
        if (!PATCH("kernel32.dll", "CreateMutexA", real_CreateMutexA, my_CreateMutexA) ||
            !PATCH("kernel32.dll", "CloseHandle", real_CloseHandle, my_CloseHandle)) {
            tlog("fastmutex: CreateMutexA/CloseHandle imports not found - DirectX mutex only");
            g_cfg.fast_mutex = 0;
        } else {
            PATCH("kernel32.dll", "WaitForMultipleObjects", real_WaitForMultipleObjects, my_WaitForMultipleObjects);

            HANDLE dxh = *(HANDLE *)VA_DX_MUTEX;
            if (dxh && *(volatile uint32_t *)0x00dd34ccu == 0)
                register_mutex(dxh);
        }
    }
    tlog("fastmutex: %s", g_cfg.fast_mutex ? "unnamed game mutexes -> critical sections"
                                           : "DirectX mutex -> critical section");
    return 1;
}

int fastmutex_count(void) { return (int)g_used; }
