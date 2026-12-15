#include "turbo.h"
#include <psapi.h>

#define TEXT_LO 0x00401000u
#define TEXT_HI 0x00bd0000u
#define STACK_COPY (32 * 1024)

static uint8_t *g_retmap;
static HANDLE g_thread, g_out;
static volatile LONG g_stop;

int is_ret_site(uintptr_t a)
{
    if (a < TEXT_LO + 8 || a >= TEXT_HI)
        return 0;
    uintptr_t i = a - TEXT_LO;
    return (g_retmap[i >> 3] >> (i & 7)) & 1;
}

int retmap_init(void)
{
    if (g_retmap)
        return 1;
    size_t n = TEXT_HI - TEXT_LO;
    g_retmap = (uint8_t *)VirtualAlloc(NULL, n / 8 + 1, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_retmap)
        return 0;
    const uint8_t *t = (const uint8_t *)TEXT_LO;
    for (size_t i = 0; i + 7 < n; i++) {
        size_t end = 0;
        if (t[i] == 0xE8) {
            int32_t rel = *(const int32_t *)(t + i + 1);
            uintptr_t dst = TEXT_LO + i + 5 + rel;
            if (dst >= TEXT_LO && dst < TEXT_HI)
                end = i + 5;
        } else if (t[i] == 0xFF && ((t[i + 1] >> 3) & 7) == 2) {
            uint8_t modrm = t[i + 1], mod = modrm >> 6, rm = modrm & 7;
            size_t len = 2;
            if (mod != 3 && rm == 4)
                len++;
            if (mod == 1)
                len += 1;
            else if (mod == 2 || (mod == 0 && rm == 5))
                len += 4;
            else if (mod == 0 && rm == 4 && (t[i + 2] & 7) == 5)
                len += 4;
            end = i + len;
        }
        if (end && end < n)
            g_retmap[end >> 3] |= (uint8_t)(1u << (end & 7));
    }
    return 1;
}

static void dump_modules(void)
{
    HMODULE mods[512];
    DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need))
        return;
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, "turbo_modules.txt");
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; i++) {
        MODULEINFO mi;
        char name[MAX_PATH], line[MAX_PATH + 40];
        if (!GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi))
            continue;
        GetModuleFileNameA(mods[i], name, MAX_PATH);
        int n = wsprintfA(line, "%08lx %08lx %s\r\n", (unsigned long)(uintptr_t)mi.lpBaseOfDll,
                          (unsigned long)mi.SizeOfImage, name);
        DWORD wr;
        WriteFile(f, line, n, &wr, NULL);
    }
    CloseHandle(f);
}

#pragma pack(push, 1)
typedef struct {
    uint32_t eip;
    uint16_t phase;
    uint16_t n;
} SampleHead;
#pragma pack(pop)
#define MARK_EIP 0xffffffffu
#define MARK_PHASE 0xffffu

static int in_ticks(uint32_t frame)
{
    for (int i = 0; i < g_cfg.profile_ticks_n; i++)
        if ((int)frame >= g_cfg.profile_ticks[2 * i] && (int)frame <= g_cfg.profile_ticks[2 * i + 1])
            return 1;
    return 0;
}

static DWORD WINAPI sampler(LPVOID unused)
{
    (void)unused;
    static uint8_t stack[STACK_COPY];
    static uint32_t rets[64];
    static uint8_t out[256 * 1024];
    size_t olen = 0;
    int depth = g_cfg.profile_depth;
    DWORD period_us = 1000000u / (DWORD)g_cfg.profile_hz;
    uint64_t next = qpc();
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    uint64_t step = (uint64_t)fq.QuadPart * period_us / 1000000u;
    unsigned long samples = 0;
    uint32_t marked = 0xffffffffu;

    timeBeginPeriod(1);
    while (!g_stop) {
        next += step;
        uint64_t now = qpc();
        if (now < next) {
            DWORD ms = (DWORD)((double)(next - now) * g_qpc_ms);
            Sleep(ms ? ms : 0);
        } else if (now > next + 20 * step) {
            next = now;
        }
        HANDLE h = g_main_thread;
        if (!h || !g_cfg.profile_on)
            continue;
        uint32_t frame = g_game_frame;
        if (g_cfg.profile_ticks_n && !in_ticks(frame))
            continue;
        if (olen > sizeof out - (2 * sizeof(SampleHead) + 65 * 4)) {
            DWORD wr;
            WriteFile(g_out, out, (DWORD)olen, &wr, NULL);
            olen = 0;
        }
        if (frame != marked) {
            SampleHead mh = {MARK_EIP, MARK_PHASE, 1};
            memcpy(out + olen, &mh, sizeof mh);
            memcpy(out + olen + sizeof mh, &frame, 4);
            olen += sizeof mh + 4;
            marked = frame;
        }
        LONG phase = g_phase;
        if (SuspendThread(h) == (DWORD)-1)
            continue;
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        BOOL ok = GetThreadContext(h, &c);
        size_t copy = 0;
        if (ok) {
            uintptr_t sp = c.Esp, base = g_main_stack_base;
            if (sp && base > sp) {
                size_t want = base - sp;
                if (want > STACK_COPY)
                    want = STACK_COPY;
                uintptr_t cur = sp, lim = sp + want;
                while (cur < lim) {
                    MEMORY_BASIC_INFORMATION mbi;
                    if (!VirtualQuery((const void *)cur, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
                        (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                        PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0)
                        break;
                    uintptr_t r_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
                    if (r_end <= cur)
                        break;
                    cur = r_end < lim ? r_end : lim;
                }
                copy = cur - sp;
                if (copy)
                    memcpy(stack, (void *)sp, copy);
            }
        }
        ResumeThread(h);
        if (!ok)
            continue;
        uint16_t n = 0;
        for (size_t off = 0; off + 4 <= copy && n < depth; off += 4) {
            uint32_t v = *(uint32_t *)(stack + off);
            if (is_ret_site(v))
                rets[n++] = v;
        }
        SampleHead sh = {(uint32_t)c.Eip, (uint16_t)phase, n};
        memcpy(out + olen, &sh, sizeof sh);
        olen += sizeof sh;
        memcpy(out + olen, rets, n * 4u);
        olen += n * 4u;

        if (olen > sizeof out - (2 * sizeof sh + 65 * 4) || (samples & 511) == 511) {
            DWORD wr;
            WriteFile(g_out, out, (DWORD)olen, &wr, NULL);
            olen = 0;
            if ((samples & 8191) == 8191)
                dump_modules();
        }
        samples++;
    }
    if (olen) {
        DWORD wr;
        WriteFile(g_out, out, (DWORD)olen, &wr, NULL);
    }
    FlushFileBuffers(g_out);
    timeEndPeriod(1);
    tlog("profiler: %lu samples", samples);
    return 0;
}

void sampler_start(void)
{
    char path[MAX_PATH];
    lstrcpyA(path, g_dir);
    lstrcatA(path, "turbo_prof.bin");
    g_out = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_out == INVALID_HANDLE_VALUE || !retmap_init())
        return;
    g_thread = CreateThread(NULL, 0, sampler, NULL, 0, NULL);
    tlog("profiler: %d Hz, depth %d%s", g_cfg.profile_hz, g_cfg.profile_depth,
         g_cfg.profile_ticks_n ? ", only in ProfileTicks" : "");
}

void sampler_stop(void)
{
    g_stop = 1;
}
