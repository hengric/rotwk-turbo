#include "turbo.h"
#define VA_XFERCRC_IMPL 0x00a211dfu
#define VA_XFER_SNAP    0x00a205dau
#define MAX_STORE       4096
#define BUF_SIZE        (8 * 1024 * 1024)
#pragma pack(push, 1)
typedef struct {
    uint8_t kind, depth;
    uint16_t n;
    uint32_t a, ret0, ret1, size;
} TraceRec;
#pragma pack(pop)
static void(THISCALL *orig_impl)(void *self, uint32_t tag, const void *data, uint32_t size);
static void *(THISCALL *orig_snap)(void *self, void *snapshot);

static volatile DWORD g_trace_tid;
static int g_depth;
static uint8_t *g_buf;
static size_t g_len;
static HANDLE g_file = INVALID_HANDLE_VALUE;
static unsigned long g_values;
static void flush(void)
{
    DWORD wr;
    if (g_len && g_file != INVALID_HANDLE_VALUE)
        WriteFile(g_file, g_buf, (DWORD)g_len, &wr, NULL);
    g_len = 0;
}
static void put(uint8_t kind, uint32_t a, uint32_t ret0, uint32_t ret1, uint32_t size, const void *data, uint32_t n)
{
    if (g_len + sizeof(TraceRec) + n > BUF_SIZE)
        flush();
    TraceRec r = {kind, (uint8_t)g_depth, (uint16_t)n, a, ret0, ret1, size};
    memcpy(g_buf + g_len, &r, sizeof r);
    g_len += sizeof r;
    if (n) {
        memcpy(g_buf + g_len, data, n);
        g_len += n;
    }
}
static uint32_t caller_above(const uint32_t *args_end)
{
    for (int i = 0; i < 24; i++)
        if (is_ret_site(args_end[i]))
            return args_end[i];
    return 0;
}
static void THISCALL hk_impl(void *self, uint32_t tag, const void *data, uint32_t size)
{
    if (g_trace_tid == GetCurrentThreadId()) {
        uint32_t n = data ? (size < MAX_STORE ? size : MAX_STORE) : 0;
        put('V', tag, (uint32_t)(uintptr_t)__builtin_return_address(0), caller_above((const uint32_t *)&tag + 3),
            size, data, n);
        g_values++;
    }
    orig_impl(self, tag, data, size);
}

static void *THISCALL hk_snap(void *self, void *snapshot)
{
    if (g_trace_tid != GetCurrentThreadId())
        return orig_snap(self, snapshot);
    put('S', snapshot ? *(uint32_t *)snapshot : 0, (uint32_t)(uintptr_t)__builtin_return_address(0),
        caller_above((const uint32_t *)&snapshot + 1), (uint32_t)(uintptr_t)snapshot, NULL, 0);
    g_depth++;
    void *r = orig_snap(self, snapshot);
    g_depth--;
    put('E', 0, 0, 0, 0, NULL, 0);
    return r;
}
int crctrace_install(void)
{
    if (!retmap_init())
        return 0;
    g_buf = (uint8_t *)VirtualAlloc(NULL, BUF_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_buf)
        return 0;
    return hook_create(VA_XFERCRC_IMPL, (void *)hk_impl, (void **)&orig_impl) &&
           hook_create(VA_XFER_SNAP, (void *)hk_snap, (void **)&orig_snap);
}

void crctrace_begin(uint32_t frame)
{
    char path[MAX_PATH];
    wsprintfA(path, "%sturbo_crcdump_%lu.bin", g_dir, (unsigned long)frame);
    g_file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    g_len = 0;
    g_depth = 0;
    g_values = 0;
    g_trace_tid = GetCurrentThreadId();
}

void crctrace_end(uint32_t frame, uint32_t crc)
{
    g_trace_tid = 0;
    put('Z', crc, 0, 0, frame, NULL, 0);
    flush();
    if (g_file != INVALID_HANDLE_VALUE)
        CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    tlog("crc dump: frame %lu, crc %08lx, %lu values", (unsigned long)frame, (unsigned long)crc, g_values);
}
