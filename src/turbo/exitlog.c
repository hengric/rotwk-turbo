#include "turbo.h"
#define TEXT_LO 0x00401000u
#define TEXT_HI 0x00bd0000u
static int after_call(uint32_t a)
{
    if (a < TEXT_LO + 8 || a >= TEXT_HI)
        return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    if (p[-5] == 0xE8)
        return 1;
    for (int len = 2; len <= 7; len++)
        if (p[-len] == 0xFF && ((p[-len + 1] >> 3) & 7) == 2)
            return 1;
    return 0;
}
static void log_stack(const char *what, uint32_t arg)
{
    uint32_t *sp = (uint32_t *)__builtin_frame_address(0);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    uint32_t *top = (uint32_t *)tib->StackBase;
    char line[512];
    int len = 0, shown = 0;
    for (; sp < top && shown < 40; sp++) {
        if (!after_call(*sp))
            continue;
        len += wsprintfA(line + len, " %08lx", (unsigned long)*sp);
        shown++;
    }
    tlog("%s(%lu) tid %lu stack:%s", what, (unsigned long)arg, (unsigned long)GetCurrentThreadId(), line);
}
static void(WINAPI *orig_PostQuitMessage)(int);
static void(WINAPI *orig_ExitProcess)(UINT);
static BOOL(WINAPI *orig_TerminateProcess)(HANDLE, UINT);
static void(__cdecl *orig_exit)(int);
static void WINAPI hk_PostQuitMessage(int code) { log_stack("PostQuitMessage", (uint32_t)code); orig_PostQuitMessage(code); }
static void WINAPI hk_ExitProcess(UINT code)
{
    log_stack("ExitProcess", code);
#ifndef TURBO_TEST_NO_EXIT_FIX
    d3dthread_exit();
#endif
    orig_ExitProcess(code);
}
static BOOL WINAPI hk_TerminateProcess(HANDLE h, UINT code)
{
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId())
        log_stack("TerminateProcess", code);
    return orig_TerminateProcess(h, code);
}
static void __cdecl hk_exit(int code)
{
    log_stack("exit", (uint32_t)code);
#ifndef TURBO_TEST_NO_EXIT_FIX
    d3dthread_exit();
#endif
    orig_exit(code);
}
void exitlog_install(void)
{
    HMODULE u32 = GetModuleHandleA("user32.dll"), k32 = GetModuleHandleA("kernel32.dll");
    HMODULE crt = GetModuleHandleA("msvcr71.dll");
    if (u32)
        hook_create((uintptr_t)GetProcAddress(u32, "PostQuitMessage"), (void *)hk_PostQuitMessage,
                    (void **)&orig_PostQuitMessage);
    if (k32) {
        hook_create((uintptr_t)GetProcAddress(k32, "ExitProcess"), (void *)hk_ExitProcess, (void **)&orig_ExitProcess);
        hook_create((uintptr_t)GetProcAddress(k32, "TerminateProcess"), (void *)hk_TerminateProcess,
                    (void **)&orig_TerminateProcess);
    }
    if (crt)
        hook_create((uintptr_t)GetProcAddress(crt, "exit"), (void *)hk_exit, (void **)&orig_exit);
}
