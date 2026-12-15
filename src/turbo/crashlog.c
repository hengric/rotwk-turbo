#include "turbo.h"

#define TEXT_LO 0x00401000u
#define TEXT_HI 0x00bd0000u

static volatile LONG g_logged;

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

static LONG CALLBACK veh(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *c = ep->ContextRecord;
    DWORD code = er->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    if (c->Eip < TEXT_LO || c->Eip >= TEXT_HI)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&g_logged) > 20)
        return EXCEPTION_CONTINUE_SEARCH;
    tlog("EXCEPTION %08lx at %08lx (tid %lu) info %08lx %08lx", (unsigned long)code, (unsigned long)c->Eip,
         (unsigned long)GetCurrentThreadId(), (unsigned long)er->ExceptionInformation[0],
         (unsigned long)er->ExceptionInformation[1]);
    tlog("  eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx ebp %08lx esp %08lx",
         (unsigned long)c->Eax, (unsigned long)c->Ebx, (unsigned long)c->Ecx, (unsigned long)c->Edx,
         (unsigned long)c->Esi, (unsigned long)c->Edi, (unsigned long)c->Ebp, (unsigned long)c->Esp);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    uintptr_t sp_a = (uintptr_t)c->Esp & ~(uintptr_t)3u;
    uintptr_t bot_a = (uintptr_t)tib->StackLimit;
    uintptr_t top_a = (uintptr_t)tib->StackBase;
    char line[256];
    int n = 0, len = 0, shown = 0;
    if (sp_a >= bot_a && top_a >= sizeof(uint32_t) && sp_a <= top_a - sizeof(uint32_t)) {
        uint32_t *sp = (uint32_t *)sp_a;
        uint32_t *top = (uint32_t *)top_a;
        for (; sp < top && n < 4096 && shown < 32; sp++, n++) {
            uint32_t v = *sp;
            if (!after_call(v))
                continue;
            len += wsprintfA(line + len, " %08lx", (unsigned long)v);
            shown++;
            if (len > 200) {
                tlog("  stack:%s", line);
                len = 0;
            }
        }
    }
    if (len)
        tlog("  stack:%s", line);
    return EXCEPTION_CONTINUE_SEARCH;
}

void crashlog_install(void)
{
    AddVectoredExceptionHandler(1, veh);
}
