#include "turbo.h"
#include <emmintrin.h>
#include <string.h>
void *g_crt_orig_sqrt, *g_crt_orig_fabs;
static int(__cdecl *orig_memcmp)(const void *, const void *, size_t);
static void *(__cdecl *orig_memcpy)(void *, const void *, size_t);
static volatile LONG g_bad, g_checked;
double __cdecl crt_sqrt(double x);
double __cdecl crt_fabs(double x);
double __cdecl crt_sqrt_verify(double x);
double __cdecl crt_fabs_verify(double x);
__asm__(".intel_syntax noprefix\n"
        ".globl _crt_sqrt\n"
        "_crt_sqrt:\n"
        "  sub esp, 4\n"
        "  fnstcw word ptr [esp]\n"
        "  movzx eax, word ptr [esp]\n"
        "  lea esp, [esp+4]\n"
        "  and eax, 0x0c3f\n"
        "  cmp eax, 0x003f\n"
        "  jne 1f\n"
        "  cmp dword ptr [esp+8], 0x7ff00000\n"
        "  jae 1f\n"
        "  fld qword ptr [esp+4]\n"
        "  fsqrt\n"
        "  ret\n"
        "1:\n"
        "  jmp dword ptr [_g_crt_orig_sqrt]\n"
        ".globl _crt_fabs\n"
        "_crt_fabs:\n"
        "  mov eax, dword ptr [esp+8]\n"
        "  and eax, 0x7ff00000\n"
        "  cmp eax, 0x7ff00000\n"
        "  je 2f\n"
        "  fld qword ptr [esp+4]\n"
        "  fabs\n"
        "  ret\n"
        "2:\n"
        "  jmp dword ptr [_g_crt_orig_fabs]\n"
        ".att_syntax\n");
void __cdecl crt_check(int which, const uint32_t *x, const uint8_t *ours, const uint8_t *game)
{
    InterlockedIncrement(&g_checked);
    if (memcmp(ours, game, 10) == 0)
        return;
    if (InterlockedIncrement(&g_bad) <= 8)
        tlog("fast crt: MISMATCH %s(%08lx%08lx): ours %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x, msvcr71 "
             "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x", which ? "fabs" : "sqrt", (unsigned long)x[1],
             (unsigned long)x[0], ours[9], ours[8], ours[7], ours[6], ours[5], ours[4], ours[3], ours[2], ours[1],
             ours[0], game[9], game[8], game[7], game[6], game[5], game[4], game[3], game[2], game[1], game[0]);
}
#define VERIFY_FN(name, fast, orig, which)                                                                     \
    __asm__(".intel_syntax noprefix\n"                                                                         \
            ".globl _" #name "\n"                                                                              \
            "_" #name ":\n"                                                                                    \
            "  sub esp, 24\n"                         \
            "  push dword ptr [esp+32]\n"                                                                      \
            "  push dword ptr [esp+32]\n"                                                                      \
            "  call dword ptr [" orig "]\n"                                                                    \
            "  add esp, 8\n"                                                                                   \
            "  fstp tbyte ptr [esp]\n"                                                                         \
            "  push dword ptr [esp+32]\n"                                                                      \
            "  push dword ptr [esp+32]\n"                                                                      \
            "  call " fast "\n"                                                                                \
            "  add esp, 8\n"                                                                                   \
            "  fstp tbyte ptr [esp+12]\n"                                                                      \
            "  mov eax, esp\n"                                                                                 \
            "  push eax\n"                                                                            \
            "  lea eax, [eax+12]\n"                                                                            \
            "  push eax\n"                                                                            \
            "  lea eax, [eax+16]\n"                                                                            \
            "  push eax\n"                                                                  \
            "  push " #which "\n"                                                                              \
            "  call _crt_check\n"                                                                              \
            "  add esp, 16\n"                                                                                  \
            "  fld tbyte ptr [esp]\n"                                                                          \
            "  add esp, 24\n"                                                                                  \
            "  ret\n"                                                                                          \
            ".att_syntax\n")
VERIFY_FN(crt_sqrt_verify, "_crt_sqrt", "_g_crt_orig_sqrt", 0);
VERIFY_FN(crt_fabs_verify, "_crt_fabs", "_g_crt_orig_fabs", 1);
static inline unsigned first_diff16(const uint8_t *p, const uint8_t *q)
{
    __m128i a = _mm_loadu_si128((const __m128i *)p), b = _mm_loadu_si128((const __m128i *)q);
    return (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(a, b)) ^ 0xffffu;
}
static int __cdecl crt_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a, *q = b;
    if (n > 128)
        return orig_memcmp(a, b, n);
    if (n >= 16) {
        size_t i = 0;
        for (; i + 16 <= n; i += 16) {
            unsigned m = first_diff16(p + i, q + i);
            if (m) {
                size_t k = i + (size_t)__builtin_ctz(m);
                return p[k] < q[k] ? -1 : 1;
            }
        }
        if (i < n) {
            unsigned m = first_diff16(p + n - 16, q + n - 16);
            if (m) {
                size_t k = n - 16 + (size_t)__builtin_ctz(m);
                return p[k] < q[k] ? -1 : 1;
            }
        }
        return 0;
    }
    for (size_t i = 0; i < n; i++)
        if (p[i] != q[i])
            return p[i] < q[i] ? -1 : 1;
    return 0;
}
#define LD(o) _mm_loadu_si128((const __m128i *)(s + (o)))
#define ST(o, v) _mm_storeu_si128((__m128i *)(d + (o)), v)
static void *__cdecl crt_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (n > 128)
        return orig_memcpy(dst, src, n);
    if (n > 64) {
        __m128i a = LD(0), b = LD(16), c = LD(32), e = LD(48);
        __m128i f = LD(n - 64), g = LD(n - 48), h = LD(n - 32), i = LD(n - 16);
        ST(0, a), ST(16, b), ST(32, c), ST(48, e), ST(n - 64, f), ST(n - 48, g), ST(n - 32, h), ST(n - 16, i);
    } else if (n > 32) {
        __m128i a = LD(0), b = LD(16), c = LD(n - 32), e = LD(n - 16);
        ST(0, a), ST(16, b), ST(n - 32, c), ST(n - 16, e);
    } else if (n > 16) {
        __m128i a = LD(0), b = LD(n - 16);
        ST(0, a), ST(n - 16, b);
    } else if (n >= 8) {
        uint64_t a, b;
        memcpy(&a, s, 8), memcpy(&b, s + n - 8, 8);
        memcpy(d, &a, 8), memcpy(d + n - 8, &b, 8);
    } else if (n >= 4) {
        uint32_t a, b;
        memcpy(&a, s, 4), memcpy(&b, s + n - 4, 4);
        memcpy(d, &a, 4), memcpy(d + n - 4, &b, 4);
    } else if (n >= 2) {
        uint16_t a, b;
        memcpy(&a, s, 2), memcpy(&b, s + n - 2, 2);
        memcpy(d, &a, 2), memcpy(d + n - 2, &b, 2);
    } else if (n) {
        *d = *s;
    }
    return dst;
}
static void mismatch(const char *what, size_t n, long r1, long r2)
{
    if (InterlockedIncrement(&g_bad) <= 8)
        tlog("fast crt: MISMATCH %s of %lu bytes: ours %ld, msvcr71 %ld", what, (unsigned long)n, r1, r2);
}
static int __cdecl crt_memcmp_verify(const void *a, const void *b, size_t n)
{
    int r = orig_memcmp(a, b, n), o = crt_memcmp(a, b, n);
    InterlockedIncrement(&g_checked);
    if (r != o)
        mismatch("memcmp", n, o, r);
    return r;
}
static void *__cdecl crt_memcpy_verify(void *dst, const void *src, size_t n)
{
    if (n > 128 || !n)
        return orig_memcpy(dst, src, n);
    uint8_t d0[128], s0[128], ours[128];
    uint8_t *d = dst;
    const uint8_t *s = src;
    int overlap = d < s + n && s < d + n;
    for (size_t i = 0; i < n; i++)
        d0[i] = d[i], s0[i] = s[i];
    void *r = crt_memcpy(dst, src, n);
    for (size_t i = 0; i < n; i++)
        ours[i] = d[i];
    if (overlap)
        for (size_t i = 0; i < n; i++)
            ((uint8_t *)s)[i] = s0[i];
    for (size_t i = 0; i < n; i++)
        d[i] = d0[i];
    void *r2 = orig_memcpy(dst, src, n);
    InterlockedIncrement(&g_checked);
    size_t k = 0;
    while (k < n && ours[k] == ((uint8_t *)dst)[k])
        k++;
    if (k < n || r != r2)
        mismatch("memcpy", n, (long)k, (long)n);
    return r2;
}
int fastcrt_install(int mode)
{
    int v = mode == 2;
    void *sq = iat_patch("msvcr71.dll", "sqrt", v ? (void *)crt_sqrt_verify : (void *)crt_sqrt);
    if (sq)
        g_crt_orig_sqrt = sq;
    void *fa = iat_patch("msvcr71.dll", "fabs", v ? (void *)crt_fabs_verify : (void *)crt_fabs);
    if (fa)
        g_crt_orig_fabs = fa;
    void *mc = iat_patch("msvcr71.dll", "memcmp", v ? (void *)crt_memcmp_verify : (void *)crt_memcmp);
    if (mc)
        orig_memcmp = mc;
    void *mp = iat_patch("msvcr71.dll", "memcpy", v ? (void *)crt_memcpy_verify : (void *)crt_memcpy);
    if (mp)
        orig_memcpy = mp;
    tlog("fast crt: sqrt %s, fabs %s, memcmp %s, memcpy %s%s", sq ? "replaced" : "not imported",
         fa ? "replaced" : "not imported", mc ? "replaced" : "not imported", mp ? "replaced" : "not imported",
         v ? " (verify)" : "");
    return sq || fa || mc || mp;
}
void fastcrt_report(void)
{
    if (g_cfg.fast_crt == 2)
        tlog("fast crt verify: %ld calls checked, %ld mismatches (total)", g_checked, g_bad);
}
