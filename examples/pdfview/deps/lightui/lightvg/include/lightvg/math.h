/*
 * lightvg/math.h — libm-free math routines for the VG rasterizer.
 *
 * Provides sqrtf / sinf / cosf / atan2f / fmodf / floorf / ceilf / roundf /
 * lroundf / fabsf (and double sin / sqrt / floor) replacements that do NOT
 * call libm. sqrtf, floorf, ceilf, roundf, fmodf are exact (correctly
 * rounded); sin / cos / atan2 have proved error bounds
 * (lightvg/formal/LightVG/LibmFree.lean, LibmAtan.lean), checked by
 * lightvg/formal/tools/libm_check.c.
 *
 * Override any single routine before including this header:
 *
 *     #define LVG_SQRTF(x) my_fast_sqrt(x)
 *     #include <lightvg/math.h>
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTVG_MATH_H
#define LIGHTVG_MATH_H

#include <stdint.h>
/* Hardware square root: IEEE-754 requires it to be correctly rounded. Safe C
 * refuses the intrinsics that move a scalar into a vector, but its compiler
 * is clang, whose builtin is the same instruction on these two targets; without
 * -fno-math-errno it may call libm instead. */
#if defined(__SAFE_C__)
#  if defined(__NO_MATH_ERRNO__) && (defined(__SSE2__) || defined(__aarch64__))
#    define LVG__HW_SQRT 3
#  endif
#elif defined(__SSE2__) || defined(_M_X64)
#  include <emmintrin.h>
#  define LVG__HW_SQRT 1
#elif defined(__aarch64__)
#  include <arm_neon.h>
#  define LVG__HW_SQRT 2
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef LVG_PI
#  define LVG_PI       3.14159265358979323846f
#endif
#ifndef LVG_TAU
#  define LVG_TAU      6.28318530717958647692f
#endif
#ifndef LVG_PI_OVER_2
#  define LVG_PI_OVER_2 1.57079632679489661923f
#endif

/* ---- fabsf ---- */
static inline float lvg__fabsf(float x) {
    union { float f; uint32_t u; } b; b.f = x;
    b.u &= 0x7FFFFFFFu;
    return b.f;
}
#ifndef LVG_FABSF
#  define LVG_FABSF(x) lvg__fabsf(x)
#endif

/* ---- floorf / ceilf / truncf / roundf -------------------------------------
 * Exact for every float: |x| >= 2^23 (and inf, NaN) is already integral and
 * returned as is; below, the int32 truncation is exact. roundf rounds half
 * away from zero like C99 roundf (x - trunc(x) is exact, so 0.49999997f
 * rounds to 0, not to 1 as floor(x + 0.5f) would). Checked bit-exact against
 * libm over all 2^32 floats (formal/tools/libm_check.c). */
static inline float lvg__truncf(float x) {
    if (!(lvg__fabsf(x) < 8388608.0f)) return x;
    float t = (float)(int32_t)x;
    return (t == 0.0f) ? x * 0.0f : t;      /* keep the sign of a zero */
}
static inline float lvg__floorf(float x) {
    float t = lvg__truncf(x);
    return (x < t) ? (t - 1.0f) : t;       /* x in (0,1): +0; -0: -0 */
}
static inline float lvg__ceilf(float x) {
    float t = lvg__truncf(x);
    return (x > t) ? (t + 1.0f) : t;
}
static inline float lvg__roundf(float x) {
    float t = lvg__truncf(x);
    float d = x - t;                       /* exact */
    if (d >= 0.5f) return t + 1.0f;
    if (d <= -0.5f) return t - 1.0f;
    return t;                              /* carries x's sign when zero */
}
/* lroundf for the int range; outside it (and NaN) clamped. */
static inline long lvg__lroundf(float x) {
    float r = lvg__roundf(x);
    if (!(r > -2147483648.0f)) return (r == r) ? -2147483647L - 1L : 0L;
    if (!(r < 2147483648.0f)) return 2147483647L;
    return (long)(int32_t)r;
}
#ifndef LVG_FLOORF
#  define LVG_FLOORF(x) lvg__floorf(x)
#endif
#ifndef LVG_CEILF
#  define LVG_CEILF(x)  lvg__ceilf(x)
#endif
#ifndef LVG_ROUNDF
#  define LVG_ROUNDF(x) lvg__roundf(x)
#endif
#ifndef LVG_LROUNDF
#  define LVG_LROUNDF(x) lvg__lroundf(x)
#endif

static inline double lvg__fabs_d(double x) {
    union { double f; uint64_t u; } b; b.f = x;
    b.u &= 0x7FFFFFFFFFFFFFFFull;
    return b.f;
}
static inline int lvg__signbit_d(double x) {
    union { double f; uint64_t u; } b; b.f = x;
    return (int)(b.u >> 63);
}
/* floor for |x| < 2^52; larger (and inf, NaN) is integral already. */
static inline double lvg__floor_d(double x) {
    if (!(lvg__fabs_d(x) < 4503599627370496.0)) return x;
    double t = (double)(int64_t)x;
    return (x < t) ? (t - 1.0) : t;
}

/* ---- sqrt ------------------------------------------------------------------
 * The hardware instruction on x86-64 and AArch64; elsewhere the software
 * versions (lvg__sqrt_soft_d, lvg__sqrtf_soft).
 * Software fallback for either precision: normalize the significand,
 * make the exponent even and take the integer root of m << fraction_bits.
 * Feed high pairs first, followed by zero pairs. After each digit the
 * remainder is prefix - root² and lies in [0,2*root]. The trial subtraction
 * fits in 55 bits even for binary64. Round up iff remainder > root:
 * the midpoint square has fractional part 1/4, so a tie is impossible. */
static inline uint64_t lvg__sqrt_digits(uint64_t m, int bits) {
    uint64_t root = 0, rem = 0;
    for (int i = bits; i >= 0; --i) {
        int shift = 2*i - bits;
        uint64_t digit = shift >= 0 ? m >> shift : (shift == -1 ? m << 1 : 0);
        rem = (rem << 2) | (digit & 3);
        uint64_t trial = (root << 2) | 1;
        root <<= 1;
        if (rem >= trial) { rem -= trial; ++root; }
    }
    return root + (rem > root);
}

static inline double lvg__sqrt_soft_d(double x) {
    union { double f; uint64_t u; } b;
    b.f = x;
    int exp = (int)((b.u >> 52) & 2047);
    if (exp == 2047 || !(x > 0.0)) return x < 0.0 ? 0.0 : x;
    const uint64_t one = (uint64_t)1 << 52;
    uint64_t m = b.u & (one - 1);
    if (exp) m |= one;
    else {
        exp = 1;
        while (m < one) { m <<= 1; --exp; }
    }
    exp -= 1023;
    if (exp % 2) { m <<= 1; --exp; }
    /* Addition also carries a rounded-up significand into the exponent. */
    b.u = ((uint64_t)(exp / 2 + 1022) << 52) + lvg__sqrt_digits(m, 52);
    return b.f;
}

static inline float lvg__sqrtf_soft(float x) {
    union { float f; uint32_t u; } b;
    b.f = x;
    int exp = (int)((b.u >> 23) & 255);
    if (exp == 255 || !(x > 0.0f)) return x < 0.0f ? 0.0f : x;
    const uint32_t one = 1u << 23;
    uint32_t m = b.u & (one - 1);
    if (exp) m |= one;
    else {
        exp = 1;
        while (m < one) { m <<= 1; --exp; }
    }
    exp -= 127;
    if (exp % 2) { m <<= 1; --exp; }
    b.u = ((uint32_t)(exp / 2 + 126) << 23) + (uint32_t)lvg__sqrt_digits(m, 23);
    return b.f;
}
/* Negative inputs give 0 in every version; +-0, +inf, NaN pass through. */
static inline float lvg__sqrtf(float x) {
#if LVG__HW_SQRT == 1
    return (x < 0.0f) ? 0.0f : _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#elif LVG__HW_SQRT == 2
    return (x < 0.0f) ? 0.0f : vget_lane_f32(vsqrt_f32(vdup_n_f32(x)), 0);
#elif LVG__HW_SQRT == 3
    return (x < 0.0f) ? 0.0f : __builtin_sqrtf(x);
#else
    return lvg__sqrtf_soft(x);
#endif
}
static inline double lvg__sqrt_d(double x) {
#if LVG__HW_SQRT == 1
    __m128d v = _mm_set_sd(x);
    return (x < 0.0) ? 0.0 : _mm_cvtsd_f64(_mm_sqrt_sd(v, v));
#elif LVG__HW_SQRT == 2
    return (x < 0.0) ? 0.0 : vget_lane_f64(vsqrt_f64(vdup_n_f64(x)), 0);
#elif LVG__HW_SQRT == 3
    return (x < 0.0) ? 0.0 : __builtin_sqrt(x);
#else
    return lvg__sqrt_soft_d(x);
#endif
}
#ifndef LVG_SQRTF
#  define LVG_SQRTF(x) lvg__sqrtf(x)
#endif

/* ---- sin / cos -------------------------------------------------------------
 * In double. x = k (pi/2) + r, k = floor(x (2/pi) + 1/2), |r| <= pi/4 (+ a
 * rounding term); sin r and cos r by their Taylor polynomials of degree 15
 * and 16, whose truncation errors are at most |r|^17/17! and |r|^18/18!
 * (alternating series, |r| <= 1); the quadrant k mod 4 picks +-sin r or
 * +-cos r. Error bound, every rounding (with or without FMA contraction)
 * included: formal/LightVG/LibmFree.lean (sinD_cosD_err, sinF_cosF_err; for
 * |x| <= 2^20). sinf / cosf round that double to float. */
#define LVG__PIO2_D  1.5707963267948966      /* nearest double to pi/2 */
#define LVG__2OPI_D  0.6366197723675814      /* nearest double to 2/pi */
#define LVG__PI_D    3.141592653589793       /* nearest double to pi */
#define LVG__PIO4_D  0.7853981633974483      /* nearest double to pi/4 */
static inline double lvg__sin_kern(double r) {
    double z = r * r;
    double h = -1.0 / 1307674368000.0;      /* -1/15! */
    h = 1.0 / 6227020800.0 + z * h;         /*  1/13! */
    h = -1.0 / 39916800.0 + z * h;          /* -1/11! */
    h = 1.0 / 362880.0 + z * h;             /*  1/9!  */
    h = -1.0 / 5040.0 + z * h;              /* -1/7!  */
    h = 1.0 / 120.0 + z * h;                /*  1/5!  */
    h = -1.0 / 6.0 + z * h;                 /* -1/3!  */
    h = 1.0 + z * h;
    return r * h;
}
static inline double lvg__cos_kern(double r) {
    double z = r * r;
    double h = 1.0 / 20922789888000.0;      /*  1/16! */
    h = -1.0 / 87178291200.0 + z * h;       /* -1/14! */
    h = 1.0 / 479001600.0 + z * h;          /*  1/12! */
    h = -1.0 / 3628800.0 + z * h;           /* -1/10! */
    h = 1.0 / 40320.0 + z * h;              /*  1/8!  */
    h = -1.0 / 720.0 + z * h;               /* -1/6!  */
    h = 1.0 / 24.0 + z * h;                 /*  1/4!  */
    h = -1.0 / 2.0 + z * h;                 /* -1/2!  */
    h = 1.0 + z * h;
    return h;
}
/* x = k pi/2 + r; returns k mod 4. Needs |x| < 2^52. */
static inline int lvg__reduce_pio2(double x, double *r) {
    double k = lvg__floor_d(x * LVG__2OPI_D + 0.5);
    *r = x - k * LVG__PIO2_D;
    return (int)((uint64_t)(int64_t)k & 3u);
}
static inline double lvg__sin_d(double x) {
    if (!(lvg__fabs_d(x) < 1.0e15)) return x - x;   /* NaN for inf/NaN */
    double r;
    switch (lvg__reduce_pio2(x, &r)) {
    case 0:  return  lvg__sin_kern(r);
    case 1:  return  lvg__cos_kern(r);
    case 2:  return -lvg__sin_kern(r);
    default: return -lvg__cos_kern(r);
    }
}
static inline double lvg__cos_d(double x) {
    if (!(lvg__fabs_d(x) < 1.0e15)) return x - x;
    double r;
    switch (lvg__reduce_pio2(x, &r)) {
    case 0:  return  lvg__cos_kern(r);
    case 1:  return -lvg__sin_kern(r);
    case 2:  return -lvg__cos_kern(r);
    default: return  lvg__sin_kern(r);
    }
}
static inline float lvg__sinf(float x) { return (float)lvg__sin_d((double)x); }
static inline float lvg__cosf(float x) { return (float)lvg__cos_d((double)x); }
#ifndef LVG_SINF
#  define LVG_SINF(x) lvg__sinf(x)
#endif
#ifndef LVG_COSF
#  define LVG_COSF(x) lvg__cosf(x)
#endif

/* ---- atan2 -----------------------------------------------------------------
 * In double. t = min/max of |y|, |x| in [0, 1]; for t > tan(pi/8) use
 * atan t = pi/4 + atan((t - 1)/(t + 1)), so the kernel sees |t'| <=
 * tan(pi/8); the kernel is the arctan series to degree 23 (truncation
 * <= |t'|^25/25 < 1.2e-11). Then the octant and quadrant identities. Error
 * bound: LibmAtan.lean (atan2R_spec, atan2C_err, atan2F_err). */
#define LVG__TANPI8_D 0.41421356237309503    /* sqrt(2) - 1 */
static inline double lvg__atan_kern(double t) {
    double z = t * t;
    double h = -1.0 / 23.0;
    h = 1.0 / 21.0 + z * h;
    h = -1.0 / 19.0 + z * h;
    h = 1.0 / 17.0 + z * h;
    h = -1.0 / 15.0 + z * h;
    h = 1.0 / 13.0 + z * h;
    h = -1.0 / 11.0 + z * h;
    h = 1.0 / 9.0 + z * h;
    h = -1.0 / 7.0 + z * h;
    h = 1.0 / 5.0 + z * h;
    h = -1.0 / 3.0 + z * h;
    h = 1.0 + z * h;
    return t * h;
}
static inline double lvg__atan01(double t) {        /* t in [0, 1] */
    if (t > LVG__TANPI8_D) return LVG__PIO4_D + lvg__atan_kern((t - 1.0) / (t + 1.0));
    return lvg__atan_kern(t);
}
static inline double lvg__atan2_d(double y, double x) {
    if (y != y || x != x) return x + y;
    double ax = lvg__fabs_d(x), ay = lvg__fabs_d(y);
    double a;
    if (ax == 0.0 && ay == 0.0) a = 0.0;
    else if (ay > ax) {
        double t = ax / ay;
        if (t != t) t = 1.0;                         /* inf / inf */
        a = LVG__PIO2_D - lvg__atan01(t);
    } else {
        double t = ay / ax;
        if (t != t) t = 1.0;
        a = lvg__atan01(t);
    }
    if (lvg__signbit_d(x)) a = LVG__PI_D - a;
    return lvg__signbit_d(y) ? -a : a;
}
static inline float lvg__atan2f(float y, float x) {
    return (float)lvg__atan2_d((double)y, (double)x);
}
#ifndef LVG_ATAN2F
#  define LVG_ATAN2F(y, x) lvg__atan2f(y, x)
#endif

/* ---- fmodf -----------------------------------------------------------------
 * Exact, by binary long division in float: yy runs down from the largest
 * |y| 2^k <= |x| to |y|, and |x| -= yy whenever |x| >= yy. The invariant
 * |x| < 2 yy holds throughout, so each subtraction has yy <= |x| < 2 yy and
 * is exact (Sterbenz); halving yy is exact. The result keeps the sign of x
 * (bit-exact against libm, libm_check.c). */
static inline float lvg__fmodf(float x, float y) {
    union { float f; uint32_t u; } nan_; nan_.u = 0x7FC00000u;
    float ax = lvg__fabsf(x), ay = lvg__fabsf(y);
    if (x != x || y != y || ay == 0.0f || !(ax <= 3.4028235e38f)) return nan_.f;
    if (ax < ay) return x;
    float yy = ay;
    while (yy <= ax * 0.5f) yy *= 2.0f;     /* largest ay 2^k <= ax */
    for (;;) {
        if (ax >= yy) ax -= yy;
        if (yy == ay) break;
        yy *= 0.5f;
    }
    return (x < 0.0f) ? -ax : ax;
}
#ifndef LVG_FMODF
#  define LVG_FMODF(x, y) lvg__fmodf(x, y)
#endif

/* ---- Double sin and sqrt helpers (Lanczos resampling, curve code). ---- */
#ifndef LVG_SIN
#  define LVG_SIN(x)   lvg__sin_d(x)
#endif
#ifndef LVG_SQRT
#  define LVG_SQRT(x)  lvg__sqrt_d(x)
#endif
#ifndef LVG_FLOOR
#  define LVG_FLOOR(x) lvg__floor_d(x)
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTVG_MATH_H */
