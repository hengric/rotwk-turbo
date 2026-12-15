#pragma once
#include <emmintrin.h>
#include <stdint.h>
#define AM_RSQ_LO 0x21800000u
#define AM_RSQ_HI 0x5d800000u
static inline __m128 am_f(uint32_t u)
{
    return _mm_castsi128_ps(_mm_cvtsi32_si128((int)u));
}
static inline uint32_t am_u(__m128 v)
{
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v));
}
static inline __m128 am_rsqrt(uint32_t xi)
{
    const __m128 h15 = am_f(0x3fc00000u);
    __m128 y0 = am_f((0xbe6eb508u - xi) >> 1), xh = am_f(xi - 0x800000u);
    __m128 b = _mm_mul_ss(_mm_mul_ss(y0, y0), xh);
    __m128 t0 = _mm_sub_ss(h15, b);
    __m128 d = _mm_mul_ss(_mm_mul_ss(b, t0), t0);
    __m128 y1 = _mm_mul_ss(y0, t0);
    __m128 t1 = _mm_sub_ss(h15, d);
    __m128 g = _mm_mul_ss(_mm_mul_ss(d, t1), t1);
    __m128 y2 = _mm_mul_ss(y1, t1);
    __m128 t2 = _mm_sub_ss(h15, g);
    return _mm_mul_ss(y2, t2);
}
static inline int am_fpu_ok(void)
{
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return (cw & 0x0f3f) == 0x003f && (_mm_getcsr() & 0xffc0) == 0x1f80;
}

static inline int am_nlerp(float *out, const float *q0, const float *q1, __m128 a)
{
    __m128 A = _mm_loadu_ps(q0), B = _mm_loadu_ps(q1);
    if (_mm_movemask_ps(_mm_cmpunord_ps(A, B)) | (_mm_movemask_ps(_mm_cmpunord_ss(a, a)) & 1))
        return 0;
    __m128 P = _mm_mul_ps(A, B);
    __m128 dot = _mm_add_ss(_mm_add_ss(_mm_add_ss(P, _mm_shuffle_ps(P, P, 2)), _mm_shuffle_ps(P, P, 1)),
                            _mm_shuffle_ps(P, P, 3));
    __m128 b = _mm_sub_ss(am_f(0x3f800000u), a);
    __m128 L0 = _mm_mul_ps(A, _mm_shuffle_ps(b, b, 0)), L1 = _mm_mul_ps(B, _mm_shuffle_ps(a, a, 0));
    __m128 O = _mm_comilt_ss(dot, _mm_setzero_ps()) ? _mm_sub_ps(L0, L1) : _mm_add_ps(L0, L1);
    __m128 S = _mm_mul_ps(O, O);
    __m128 len2 = _mm_add_ss(_mm_add_ss(_mm_add_ss(S, _mm_shuffle_ps(S, S, 1)), _mm_shuffle_ps(S, S, 2)),
                             _mm_shuffle_ps(S, S, 3));
    uint32_t li = am_u(len2);
    if (li == 0) {
        _mm_storeu_ps(out, O);
        return 1;
    }
    if (li - AM_RSQ_LO > AM_RSQ_HI - AM_RSQ_LO)
        return 0;
    __m128 y = am_rsqrt(li);
    __m128 R = _mm_mul_ps(O, _mm_shuffle_ps(y, y, 0));
    __m128 absR = _mm_and_ps(R, _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
    __m128 tiny = _mm_andnot_ps(_mm_cmpeq_ps(O, _mm_setzero_ps()),
                                _mm_cmplt_ps(absR, _mm_castsi128_ps(_mm_set1_epi32(0x01000000))));
    if (_mm_movemask_ps(tiny))
        return 0;
    _mm_storeu_ps(out, R);
    return 1;
}
static inline int am_lerp(float *out, const float *v, __m128 a)
{
    __m128 v0 = _mm_load_ss(v), v1 = _mm_load_ss(v + 1);
    if (_mm_movemask_ps(_mm_or_ps(_mm_cmpunord_ss(v0, v1), _mm_cmpunord_ss(a, a))) & 1)
        return 0;
    _mm_store_ss(out, _mm_add_ss(_mm_mul_ss(_mm_sub_ss(v1, v0), a), v0));
    return 1;
}
