/*
 * canvas.c — 2D software rasterizer
 *
 * All drawing operations are clipped to canvas->_clip and alpha-composited
 * using the Porter-Duff SRC_OVER operator.
 *
 * Pixel format: 0xAARRGGBB (non-premultiplied alpha), stored as uint32_t
 * in row-major order.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightvg/canvas.h>
#include <lightvg/math.h>

#if defined(_MSC_VER) && !defined(__clang__)
/* No multiply-add fusion (see __FAST_MATH__ below). Before VS2022 17.0
 * /fp:precise fused on ARM64. GCC and clang need -ffp-contract=off. */
#pragma fp_contract(off)
#endif

#include <limits.h>
#if __STDC_HOSTED__
#include <math.h>
#endif
#include <stdlib.h>
#include <string.h>

#include "internal/pixel_blend.h"
#if LVG_HAVE_BACKENDS
#include "canvas_ops.h"
#include <lightvg/canvas_backend.h>
#endif

#if defined(__FAST_MATH__)
/* The rasterizer's proofs (lightvg/formal, SPEC §13) assume IEEE binary64
 * round-to-nearest for the slope offset and exact float<->int conversions;
 * -ffast-math may contract or reassociate them. */
#warning "lightvg canvas.c built with -ffast-math: the rasterizer's formal guarantees assume IEEE arithmetic"
#endif

/*
 * Optional SIMD. Default is portable scalar SWAR; define at compile time
 * (-DLVG_USE_SSE2=1 or -DLVG_USE_NEON=1) to enable the platform
 * SIMD fast paths. Only one may be enabled at a time.
 */
#ifndef LVG_USE_SSE2
#define LVG_USE_SSE2 0
#endif
#ifndef LVG_USE_NEON
#define LVG_USE_NEON 0
#endif

#if LVG_USE_SSE2 && LVG_USE_NEON
#error "LVG_USE_SSE2 and LVG_USE_NEON are mutually exclusive"
#endif

#if LVG_USE_SSE2
#if !defined(__SSE2__) && !defined(_M_X64)
#error "LVG_USE_SSE2 requires an SSE2-capable target (compile with -msse2)"
#endif
#include <emmintrin.h>
#endif

#if defined(__SAFE_C__) && (LVG_USE_SSE2 || LVG_USE_NEON || LVG_HAVE_PTHREADS)
#error "the Safe C build is scalar and single-threaded: Safe C has no rules for intrinsics and refuses pthreads' untyped jobs"
#endif

#if LVG_USE_NEON
#if !defined(__ARM_NEON) && !defined(__ARM_NEON__)
#error "LVG_USE_NEON requires an ARM target with NEON"
#endif
#include <arm_neon.h>
#endif

/* Round-to-nearest float->int, one rule on every ISA:
 *
 *   round to nearest, ties to even (IEEE-754's default rounding mode),
 *   total: NaN -> 0, and saturated to [INT_MIN, INT_MAX] instead of the
 *   hardware's "integer indefinite" value.
 *
 * The rule is fixed so all targets agree: x86 cvtss2si and (int)nearbyintf
 * both round half to even, and the same rule is what GPUs expose as
 * roundEven. Formalised in lightvg/formal (LightVGCore.Quantize); the spec is
 * LightVG.quantize. Ties only matter for exact .5 subpixel inputs. */
static inline int lvg__roundf_to_int(float v)
{
    if (!(v == v)) return 0;                  /* NaN: total */
    if (v >= 2147483648.0f) return INT_MAX;   /* 2^31: saturate */
    if (v <= -2147483648.0f) return INT_MIN;
#if LVG_USE_SSE2
    return _mm_cvtss_si32(_mm_set_ss(v));
#elif __STDC_HOSTED__
    return (int)nearbyintf(v);
#else
    /* v - floor(v) is exact, and 0 from 2^23 on. */
    int i = (int)LVG_FLOORF(v);
    float frac = v - (float)i;
    return i + (frac > 0.5f || (frac == 0.5f && (i & 1)));
#endif
}

/* Round half up, total: floor(v + 0.5) with NaN -> 0 and saturation to
 * [INT_MIN, INT_MAX]. Bit-identical to the legacy (int)(v + 0.5f) for every
 * v >= 0 (ties included, unlike lvg__roundf_to_int's ties-to-even), but
 * correct for negative v, where the truncating cast rounded toward zero. */
static inline int lvg__round_half_up(float v)
{
    float f = LVG_FLOORF(v + 0.5f);
    if (!(f == f)) return 0;
    if (f >= 2147483648.0f) return INT_MAX;
    if (f <= -2147483648.0f) return INT_MIN;
    return (int)f;
}

/* Float step count rounded half up and clamped to [lo, hi] before the
 * cast (NaN -> lo). */
static inline int lvg__steps_clamp(float v, int lo, int hi)
{
    if (!(v >= (float)lo)) return lo;
    if (v >= (float)hi) return hi;
    return (int)(v + 0.5f); /* v in [lo, hi): result in [lo, hi] */
}

/*
 * Pluggable-backend dispatch.
 *
 * Every public lvg_canvas_* primitive below starts with LVG_DISPATCH, which
 * forwards to the corresponding ops slot if one is installed. A NULL slot
 * (the default, and the entire software path) falls through to the software
 * body that follows — zero-cost in the common case (one NULL check).
 */
/* Drawing on a NULL canvas does nothing. Safe C has no NULL for a view that a
 * function changes: there the compiler refuses the call instead. */
#ifdef __SAFE_C__
#define LVG__NO_CANVAS(cv) 0
#else
#define LVG__NO_CANVAS(cv) (!(cv))
#endif

#if LVG_HAVE_BACKENDS
#define LVG_DISPATCH(name, ...) \
    do { \
        if (LVG__NO_CANVAS(canvas)) return; \
        if (canvas->_ops && canvas->_ops->name) { \
            canvas->_ops->name(canvas, __VA_ARGS__); \
            return; \
        } else if (canvas->_ops && canvas->_ops->prepare_software) { \
            canvas->_ops->prepare_software(canvas); \
        } \
    } while (0)
#define LVG_PREPARE_SOFTWARE(cv) \
    do { \
        if ((cv) && (cv)->_ops && (cv)->_ops->prepare_software) \
            (cv)->_ops->prepare_software((cv)); \
    } while (0)
#define LVG__SOFTWARE(cv) (!(cv)->_ops)
#else
#define LVG_DISPATCH(name, ...)  do { if (LVG__NO_CANVAS(canvas)) return; } while (0)
#define LVG_PREPARE_SOFTWARE(cv) ((void)0)
#define LVG__SOFTWARE(cv)        1
#endif

/* Forward decls for the AGG-mode polygon batch (defined later). */
static void lvg__flush_polygon_batch(lvg_canvas_t *cv);
static void lvg__discard_polygon_batch(void);

/* Backend init hooks — provided by linked-in backend translation units. */
#ifdef LVG_HAVE_BLEND2D
extern bool lvg_canvas_blend2d_init(lvg_canvas_t *canvas);
#endif
#ifdef LVG_HAVE_THORVG
extern bool lvg_canvas_thorvg_init(lvg_canvas_t *canvas);
#endif
#ifdef LVG_HAVE_SKIA
extern bool lvg_canvas_skia_init(lvg_canvas_t *canvas);
#endif
#ifdef LVG_HAVE_CANVAS2D
extern bool lvg_canvas_canvas2d_init(lvg_canvas_t *canvas);
#endif

/* Alias libm names to our libm-free replacements. The rasterizer is written
 * against the standard names; these macros redirect to lightvg/math.h so the
 * compiled TU has no libm dependency. Override any of LVG_SQRTF etc.
 * before including lightvg/math.h to swap in a project-specific implementation. */
#define sqrtf(x)   LVG_SQRTF(x)
#define sinf(x)    LVG_SINF(x)
#define cosf(x)    LVG_COSF(x)
#define fabsf(x)   LVG_FABSF(x)
#define floorf(x)  LVG_FLOORF(x)
#define ceilf(x)   LVG_CEILF(x)
#define roundf(x)  LVG_ROUNDF(x)
#define sqrt(x)    LVG_SQRT(x)
#define sin(x)     LVG_SIN(x)
#define floor(x)   LVG_FLOOR(x)
#define atan2f(y, x) LVG_ATAN2F(y, x)
#define fmodf(x, y)  LVG_FMODF(x, y)
#define lroundf(x)   LVG_LROUNDF(x)

/* Chord angle for a circle of radius R whose chords keep sagitta <= e R:
 * 2 sqrt(2 e) (1 - 2^-10) <= 2 acos(1 - e), since cos y >= 1 - y^2/2; the
 * factor absorbs the float roundings (formal/LightVG/LibmFree.lean,
 * chord_step_le_acos). e is clamped to [0, 2]. No inverse trig needed. */
static inline float lvg__chord_step(float e)
{
    if (!(e > 0.0f)) e = 0.0f;
    if (e > 2.0f) e = 2.0f;
    return 2.0f * sqrtf(2.0f * e) * 0.9990234375f;
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* -------------------------------------------------------------------------
 * Internal helpers
 * ------------------------------------------------------------------------- */

static inline int lvg__abs(int v) { return v < 0 ? -v : v; }

/* Integer square root (Newton-Raphson, non-negative input), 64-bit so
 * r*r products for huge radii cannot overflow. */
static int64_t lvg__isqrt64(int64_t n)
{
    if (n <= 0) return 0;
    int64_t x = n;
    int64_t y = (x + 1) / 2;
    while (y < x) {
        x = y;
        y = (x + n / x) / 2;
    }
    return x;
}

/* dy range [*lo, *hi] of a radius-r circle centred at cy whose rows
 * intersect the clip; returns 0 if empty. Avoids 2r+1 iterations for huge r. */
static int lvg__circle_rows(const lvg_rect_t *clip, int cy, int r,
                            int *lo, int *hi)
{
    int64_t a = (int64_t)cy - r, b = (int64_t)cy + r;
    int64_t c0 = clip->y, c1 = (int64_t)clip->y + clip->height - 1;
    if (a < c0) a = c0;
    if (b > c1) b = c1;
    if (a > b) return 0;
    *lo = (int)(a - cy);
    *hi = (int)(b - cy);
    return 1;
}

/* Clamp a 64-bit x coordinate to just outside the clip so the narrowing
 * cast cannot wrap; the caller's own clip test still applies. */
static inline int lvg__clamp_x64(const lvg_rect_t *clip, int64_t x)
{
    int64_t lo = (int64_t)clip->x - 1, hi = (int64_t)clip->x + clip->width + 1;
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return (int)x;
}

/* Dash pattern entry, negatives counted as 0. */
static float lvg__dash_entry(const lvg_dash_t *d, int i)
{
    int v = d->pattern[i];
    return v > 0 ? (float)v : 0.0f;
}

static float lvg__dash_total(const lvg_dash_t *d)
{
    float t = 0.0f;
    for (int i = 0; i < d->count; i++) t += lvg__dash_entry(d, i);
    return t;
}

/* Apply dash->offset, reduced modulo the pattern length so this is O(count).
 * Requires total > 0. */
static void lvg__dash_start(const lvg_dash_t *d, float total,
                            int *idx, float *rem)
{
    int i = 0;
    float r = lvg__dash_entry(d, 0);
    float off = fmodf((float)d->offset, total);
    if (off < 0.0f) off += total;
    while (off > 0.0f) {
        if (off >= r) {
            off -= r;
            i = (i + 1) % d->count;
            r = lvg__dash_entry(d, i);
        } else {
            r -= off;
            off = 0.0f;
        }
    }
    *idx = i;
    *rem = r;
}

/*
 * SRC_OVER primitives (lvg_px_blend_over, lvg_px_div255, LVG_RB_{MASK,HALF})
 * live in src/internal/pixel_blend.h so the scene compositor and glyph
 * blender share the same formulas.
 */

/*
 * Write a single pixel at (x, y) after clip and alpha-blend checks.
 * Inlined here; callers that do their own clip/bounds checks bypass this.
 */
static inline void lvg__set_pixel(lvg_canvas_t *c, int x, int y, uint32_t col)
{
    const lvg_rect_t *clip = &c->_clip;
    if (x < clip->x || y < clip->y ||
        x >= clip->x + clip->width ||
        y >= clip->y + clip->height)
        return;
    uint32_t *px = c->pixels;
    if (!px) return;
    uint32_t *p = &px[(size_t)y * c->stride + x];
    *p = lvg_px_blend_over(*p, col);
}

static inline int lvg__clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Fill a clipped horizontal span [x0, x1) on row y without the per-call
 * backend dispatch / argument shuffling of lvg_canvas_fill_rect. Used by
 * the scanline shape primitives (circle/ellipse/rounded-rect) which emit
 * one span per row. */
static inline void lvg__fill_hspan(lvg_canvas_t *cv, int y, int x0, int x1,
                                   uint32_t color)
{
    const lvg_rect_t *clip = &cv->_clip;
    if (y < clip->y || y >= clip->y + clip->height) return;
    if (x0 < clip->x) x0 = clip->x;
    if (x1 > clip->x + clip->width) x1 = clip->x + clip->width;
    int n = x1 - x0;
    if (n <= 0) return;
    uint32_t sa = (color >> 24) & 0xFFu;
    if (sa == 0) return;
    uint32_t *px = cv->pixels;
    if (!px) return;
    uint32_t *p = &px[(size_t)y * cv->stride + x0];
    if (sa == 255u) {
        for (int i = 0; i < n; i++) p[i] = color;
    } else {
        lvg_px_blend_over_constant_row(p, color, n);
    }
}

/* -------------------------------------------------------------------------
 * Large opaque fills
 *
 * On big canvases (2K/4K/5K) a full-surface clear is memory-bandwidth bound.
 * Plain stores first read the destination line into cache (read-for-
 * ownership), roughly doubling the write traffic.  For large fills we stream
 * the colour with non-temporal stores instead, which skip the cache fill and
 * measured ~3x faster for a 4K surface.  Small fills stay on the regular
 * path: streaming stores would evict the freshly written pixels immediately.
 * ------------------------------------------------------------------------- */

#ifndef LVG_NT_FILL_THRESHOLD_BYTES
#define LVG_NT_FILL_THRESHOLD_BYTES ((size_t)8u * 1024u * 1024u)
#endif

/* Fill @n pixels with an opaque colour using regular stores. */
static inline void lvg__fill_span_opaque(uint32_t *LVG_SPAN dst, size_t n, uint32_t color)
{
    for (size_t i = 0; i < n; i++) dst[i] = color;
}

/* Fill @n pixels with an opaque colour using streaming stores.  The caller
 * must issue a single lvg__fill_fence() once the whole rectangle is done. */
static void lvg__fill_span_opaque_nt(uint32_t *LVG_SPAN dst, size_t n, uint32_t color)
{
#if LVG_USE_SSE2
    size_t i = 0;
    /* _mm_stream_si128 requires a 16-byte aligned address. */
    while (i < n && ((uintptr_t)&dst[i] & 15u) != 0u)
        dst[i++] = color;
    __m128i v = _mm_set1_epi32((int)color);
    for (; i + 4 <= n; i += 4)
        _mm_stream_si128((__m128i *)(void *)(dst + i), v);
    for (; i < n; i++) dst[i] = color;
#elif LVG_USE_NEON
    size_t i = 0;
    uint32x4_t v = vdupq_n_u32(color);
    for (; i + 4 <= n; i += 4)
        vst1q_u32(dst + i, v);
    for (; i < n; i++) dst[i] = color;
#else
    lvg__fill_span_opaque(dst, n, color);
#endif
}

static inline void lvg__fill_fence(void)
{
#if LVG_USE_SSE2
    _mm_sfence();
#endif
}

static inline bool lvg__fill_use_nt(size_t bytes)
{
    return bytes >= LVG_NT_FILL_THRESHOLD_BYTES;
}

static inline double lvg__clamp_double(double v, double lo, double hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline uint32_t lvg__pack_sample(double pr, double pg, double pb, double pa)
{
    double r, g, b;

    if (pa <= 0.0) return 0;
    if (pa > 1.0) pa = 1.0;

    r = pr / pa;
    g = pg / pa;
    b = pb / pa;

    if (r < 0.0) r = 0.0; else if (r > 255.0) r = 255.0;
    if (g < 0.0) g = 0.0; else if (g > 255.0) g = 255.0;
    if (b < 0.0) b = 0.0; else if (b > 255.0) b = 255.0;

    return ((uint32_t)(pa * 255.0 + 0.5) << 24) |
           ((uint32_t)(r + 0.5) << 16) |
           ((uint32_t)(g + 0.5) <<  8) |
            (uint32_t)(b + 0.5);
}

/* What the image row functions share. Destination rows are disjoint and the
 * source and tables are read-only, so workers need no locks. */
#define LVG__LANCZOS_PHASES 256
typedef struct LVG_VIEW {
    const uint32_t *LVG_COUNTED(src_count) src;
    size_t               src_count;
    int                  src_stride;
    uint32_t *LVG_COUNTED(dst_count) dst;
    size_t               dst_count;
    int                  dst_stride;
    int                  x0, copy_w;
    int                  dst_x, dst_y;
    int                  sx, sy, sw, sh;
    double               scale_x, scale_y;
    lvg_image_filter_t   filter;
    /* Lanczos weights, six for each phase; only for that filter. */
    const double *LVG_NULLABLE LVG_COUNTED(n_lanczos) lanczos;
    size_t               n_lanczos;
    /* Tables of the opaque paths, per destination column. */
    const int *LVG_NULLABLE LVG_COUNTED(n_cols) cols;  /* source columns   */
    size_t               n_cols;
    const unsigned short *LVG_NULLABLE LVG_COUNTED(n_w8) w8;    /* bilinear */
    size_t               n_w8;
    const double *LVG_NULLABLE LVG_COUNTED(n_w) w;     /* Lanczos          */
    size_t               n_w;
} lvg__image_job_t;

static inline void lvg__sample_accumulate(const lvg__image_job_t *src, int x, int y,
                                          double weight,
                                          double *sum_pr, double *sum_pg,
                                          double *sum_pb, double *sum_pa,
                                          double *sum_w)
{
    uint32_t p = src->src[(size_t)y * src->src_stride + x];
    double a = (double)LVG_COLOR_A(p) / 255.0;

    *sum_pr += weight * (double)LVG_COLOR_R(p) * a;
    *sum_pg += weight * (double)LVG_COLOR_G(p) * a;
    *sum_pb += weight * (double)LVG_COLOR_B(p) * a;
    *sum_pa += weight * a;
    *sum_w  += weight;
}

static uint32_t lvg__sample_nearest(const lvg__image_job_t *src,
                                    int sx, int sy, int sw, int sh,
                                    double u, double v)
{
    int x, y;

    if (sw <= 0 || sh <= 0) return 0;

    x = lvg__clamp_int((int)floor(u + 0.5), sx, sx + sw - 1);
    y = lvg__clamp_int((int)floor(v + 0.5), sy, sy + sh - 1);
    return src->src[(size_t)y * src->src_stride + x];
}

static uint32_t lvg__sample_bilinear(const lvg__image_job_t *src,
                                     int sx, int sy, int sw, int sh,
                                     double u, double v)
{
    double sum_pr = 0.0, sum_pg = 0.0, sum_pb = 0.0, sum_pa = 0.0, sum_w = 0.0;
    int x0, x1, y0, y1;
    double tx, ty;

    if (sw <= 0 || sh <= 0) return 0;

    u = lvg__clamp_double(u, (double)sx, (double)(sx + sw - 1));
    v = lvg__clamp_double(v, (double)sy, (double)(sy + sh - 1));

    x0 = (int)floor(u);
    y0 = (int)floor(v);
    x1 = x0 + 1;
    y1 = y0 + 1;
    if (x1 >= sx + sw) x1 = sx + sw - 1;
    if (y1 >= sy + sh) y1 = sy + sh - 1;

    tx = u - (double)x0;
    ty = v - (double)y0;

    lvg__sample_accumulate(src, x0, y0, (1.0 - tx) * (1.0 - ty),
                           &sum_pr, &sum_pg, &sum_pb, &sum_pa, &sum_w);
    lvg__sample_accumulate(src, x1, y0, tx * (1.0 - ty),
                           &sum_pr, &sum_pg, &sum_pb, &sum_pa, &sum_w);
    lvg__sample_accumulate(src, x0, y1, (1.0 - tx) * ty,
                           &sum_pr, &sum_pg, &sum_pb, &sum_pa, &sum_w);
    lvg__sample_accumulate(src, x1, y1, tx * ty,
                           &sum_pr, &sum_pg, &sum_pb, &sum_pa, &sum_w);

    if (sum_w > 0.0) {
        sum_pr /= sum_w;
        sum_pg /= sum_w;
        sum_pb /= sum_w;
        sum_pa /= sum_w;
    }

    return lvg__pack_sample(sum_pr, sum_pg, sum_pb, sum_pa);
}

static double lvg__sinc(double x)
{
    if (x == 0.0) return 1.0;
    x *= M_PI;
    return sin(x) / x;
}

static double lvg__lanczos3(double x)
{
    if (x <= -3.0 || x >= 3.0) return 0.0;
    return lvg__sinc(x) * lvg__sinc(x / 3.0);
}

/* Lanczos3 taps depend only on the fractional source position, so tabulate
 * their six weights once (256 phases). Avoids 12 sin() evaluations per
 * output pixel in lvg__sample_lanczos3. */
#define LVG__LANCZOS_WEIGHTS (LVG__LANCZOS_PHASES * 6)

static void lvg__lanczos_build(double *LVG_SPAN w)
{
    for (int p = 0; p < LVG__LANCZOS_PHASES; p++) {
        double frac = ((double)p + 0.5) / (double)LVG__LANCZOS_PHASES;
        for (int k = 0; k < 6; k++)
            w[p * 6 + k] = lvg__lanczos3(frac + (double)(2 - k));
    }
}

/* Normal builds make the table once. The Safe C build has no shared mutable
 * state and makes it for each Lanczos draw (see lvg_canvas_draw_image). */
#ifndef __SAFE_C__
static double lvg__lanczos_w[LVG__LANCZOS_WEIGHTS];
#if LVG_HAVE_PTHREADS
#include <pthread.h>
static pthread_once_t lvg__lanczos_once = PTHREAD_ONCE_INIT;
static void lvg__lanczos_build_shared(void) { lvg__lanczos_build(lvg__lanczos_w); }
#else
static int lvg__lanczos_w_ready;
#endif

static const double *lvg__lanczos_table(void)
{
#if LVG_HAVE_PTHREADS
    pthread_once(&lvg__lanczos_once, lvg__lanczos_build_shared);
#else
    if (!lvg__lanczos_w_ready) lvg__lanczos_build(lvg__lanczos_w);
    lvg__lanczos_w_ready = 1;
#endif
    return lvg__lanczos_w;
}
#endif

static uint32_t lvg__sample_lanczos3(const lvg__image_job_t *src,
                                     int sx, int sy, int sw, int sh,
                                     double u, double v)
{
    double sum_pr = 0.0, sum_pg = 0.0, sum_pb = 0.0, sum_pa = 0.0, sum_w = 0.0;

    const double *weights = src->lanczos;
    if (sw <= 0 || sh <= 0 || !weights) return 0;

    /* Clamp the sample position to the source rectangle, as the opaque
     * fast path (lvg__lanczos_opaque_rows) and the bilinear sampler do, so
     * edge pixels do not depend on whether the image has any alpha. */
    if (u < (double)sx) u = (double)sx;
    if (u > (double)(sx + sw - 1)) u = (double)(sx + sw - 1);
    if (v < (double)sy) v = (double)sy;
    if (v > (double)(sy + sh - 1)) v = (double)(sy + sh - 1);

    int iy0 = (int)floor(v);
    int ix0 = (int)floor(u);
    int px = (int)((u - (double)ix0) * (double)LVG__LANCZOS_PHASES);
    int py = (int)((v - (double)iy0) * (double)LVG__LANCZOS_PHASES);
    if (px < 0) px = 0; else if (px >= LVG__LANCZOS_PHASES) px = LVG__LANCZOS_PHASES - 1;
    if (py < 0) py = 0; else if (py >= LVG__LANCZOS_PHASES) py = LVG__LANCZOS_PHASES - 1;

    /* The six x-weights depend only on the fractional source x. */
    double wx[6];
    int    cxv[6];
    int    nx = 0;
    for (int k = 0; k < 6; k++) {
        double w = weights[px * 6 + k];
        if (w == 0.0) continue;
        wx[nx]  = w;
        cxv[nx] = lvg__clamp_int(ix0 - 2 + k, sx, sx + sw - 1);
        nx++;
    }

    for (int k = 0; k < 6; k++) {
        int iy = iy0 - 2 + k;
        double wy = weights[py * 6 + k];
        int cy;
        if (wy == 0.0) continue;
        cy = lvg__clamp_int(iy, sy, sy + sh - 1);

        for (int t = 0; t < nx; t++) {
            lvg__sample_accumulate(src, cxv[t], cy, wx[t] * wy,
                                   &sum_pr, &sum_pg, &sum_pb, &sum_pa, &sum_w);
        }
    }

    if (sum_w == 0.0) return 0;

    sum_pr /= sum_w;
    sum_pg /= sum_w;
    sum_pb /= sum_w;
    sum_pa /= sum_w;

    return lvg__pack_sample(sum_pr, sum_pg, sum_pb, sum_pa);
}

/* -------------------------------------------------------------------------
 * Context
 * ------------------------------------------------------------------------- */

lvg_canvas_t lvg_canvas_begin_view(const lvg_surface_view_t *LVG_NULLABLE view)
{
    lvg_canvas_t canvas = { 0 };
    if (!view || !lvg_surface_view_valid(view)) return canvas;
    lvg_canvas_t c = {
        .pixels = view->pixels, .pixel_count = view->pixel_count,
        .width = view->width, .height = view->height, .stride = view->stride,
        .dpi_scale = view->dpi_scale,
        ._clip = { 0, 0, view->width, view->height },
        ._aa_mode = LVG_CANVAS_AA_NORMAL,
    };
    return c;
}

lvg_canvas_t lvg_canvas_begin(lvg_surface_t *LVG_NULLABLE surface)
{
    lvg_surface_invalidate_opacity(surface);   /* the target will change */
    const lvg_surface_view_t view = lvg_surface_as_view(surface);
    return lvg_canvas_begin_view(&view);
}

void lvg_canvas_set_aa_mode(lvg_canvas_t *canvas, lvg_canvas_aa_mode_t mode)
{
    if (LVG__NO_CANVAS(canvas)) return;
    canvas->_aa_mode = (int)mode;
}

lvg_canvas_aa_mode_t lvg_canvas_get_aa_mode(const lvg_canvas_t *LVG_NULLABLE canvas)
{
    if (!canvas) return LVG_CANVAS_AA_NORMAL;
    return (lvg_canvas_aa_mode_t)canvas->_aa_mode;
}

#if LVG_HAVE_BACKENDS
bool lvg_canvas_backend_available(lvg_canvas_backend_t backend)
{
#ifdef LUI_CPU_DRAW
    /* CPU-only mode disables the built-in library/GPU backends. Custom slots
     * are still looked up in the registry. */
    if ((int)backend >= LVG_CANVAS_BACKEND_BLEND2D &&
        (int)backend <= LVG_CANVAS_BACKEND_CANVAS2D)
        return false;
#endif
    switch ((int)backend) {
    case LVG_CANVAS_BACKEND_SOFTWARE: return true;
    case LVG_CANVAS_BACKEND_BLEND2D:
#ifdef LVG_HAVE_BLEND2D
        return true;
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_THORVG:
#ifdef LVG_HAVE_THORVG
        return true;
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_SKIA:
#ifdef LVG_HAVE_SKIA
        return true;
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_CANVAS2D:
#ifdef LVG_HAVE_CANVAS2D
        return true;
#else
        return false;
#endif
    }
    /* Custom slot? Available iff a descriptor is registered there. */
    return lvg_canvas_backend_describe((int)backend) != NULL;
}

const char *lvg_canvas_backend_name(lvg_canvas_backend_t backend)
{
    switch ((int)backend) {
    case LVG_CANVAS_BACKEND_SOFTWARE: return "software";
    case LVG_CANVAS_BACKEND_BLEND2D:  return "blend2d";
    case LVG_CANVAS_BACKEND_THORVG:   return "thorvg";
    case LVG_CANVAS_BACKEND_SKIA:     return "skia";
    case LVG_CANVAS_BACKEND_CANVAS2D: return "canvas2d";
    }
    const lvg_canvas_backend_desc_t *desc = lvg_canvas_backend_describe((int)backend);
    return desc ? desc->name : "unknown";
}

bool lvg_canvas_init_backend(lvg_canvas_t *canvas, lvg_surface_t *surface,
                             lvg_canvas_backend_t backend)
{
#ifdef LUI_CPU_DRAW
    /* CPU-only mode draws built-in library/GPU backends in software. */
    if ((int)backend >= LVG_CANVAS_BACKEND_BLEND2D &&
        (int)backend <= LVG_CANVAS_BACKEND_CANVAS2D)
        backend = LVG_CANVAS_BACKEND_SOFTWARE;
#endif
    *canvas = lvg_canvas_begin(surface);
    switch ((int)backend) {
    case LVG_CANVAS_BACKEND_SOFTWARE:
        return true;
    case LVG_CANVAS_BACKEND_BLEND2D:
#ifdef LVG_HAVE_BLEND2D
        return lvg_canvas_blend2d_init(canvas);
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_THORVG:
#ifdef LVG_HAVE_THORVG
        return lvg_canvas_thorvg_init(canvas);
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_SKIA:
#ifdef LVG_HAVE_SKIA
        return lvg_canvas_skia_init(canvas);
#else
        return false;
#endif
    case LVG_CANVAS_BACKEND_CANVAS2D:
#ifdef LVG_HAVE_CANVAS2D
        return lvg_canvas_canvas2d_init(canvas);
#else
        return false;
#endif
    }
    /* Custom slot — dispatch through the registry. */
    const lvg_canvas_backend_desc_t *desc = lvg_canvas_backend_describe((int)backend);
    return desc ? desc->init(canvas) : false;
}

#endif /* LVG_HAVE_BACKENDS */

void lvg_canvas_prepare_write(lvg_canvas_t *canvas)
{
    if (LVG__NO_CANVAS(canvas)) return;
#if LVG_HAVE_BACKENDS
    if (canvas->_ops && canvas->_ops->prepare_software) {
        canvas->_ops->prepare_software(canvas);
        return;
    }
#endif
    lvg__flush_polygon_batch(canvas);
}

void lvg_canvas_flush(lvg_canvas_t *canvas)
{
    if (LVG__NO_CANVAS(canvas)) return;
#if LVG_HAVE_BACKENDS
    if (canvas->_ops && canvas->_ops->flush) {
        canvas->_ops->flush(canvas);
        return;
    }
#endif
    lvg__flush_polygon_batch(canvas);
}

void lvg_canvas_destroy(lvg_canvas_t *canvas)
{
    if (LVG__NO_CANVAS(canvas)) return;
#if LVG_HAVE_BACKENDS
    if (canvas->_ops && canvas->_ops->destroy)
        canvas->_ops->destroy(canvas);
    else
        lvg__flush_polygon_batch(canvas);
    canvas->_ops = NULL;
    canvas->_backend_state = NULL;
#else
    lvg__flush_polygon_batch(canvas);
#endif
}

void lvg_canvas_set_clip(lvg_canvas_t *canvas, const lvg_rect_t *LVG_NULLABLE clip)
{
    if (LVG__NO_CANVAS(canvas)) return;
    /* Drain any pending fills under the previous clip first. */
    if (LVG__SOFTWARE(canvas)) lvg__flush_polygon_batch(canvas);
    lvg_rect_t surf = lvg_rect_make(0, 0, canvas->width, canvas->height);
    if (!clip) {
        canvas->_clip = surf;
    } else {
        canvas->_clip = lvg_rect_intersect(&surf, clip);
    }
#if LVG_HAVE_BACKENDS
    if (canvas->_ops && canvas->_ops->set_clip)
        canvas->_ops->set_clip(canvas, clip);
#endif
}

void lvg_canvas_reset_clip(lvg_canvas_t *canvas)
{
    lvg_canvas_set_clip(canvas, NULL);
}

/* -------------------------------------------------------------------------
 * Fill
 * ------------------------------------------------------------------------- */

void lvg_canvas_clear(lvg_canvas_t *canvas, lvg_color_t color)
{
    LVG_DISPATCH(clear, color);
    /* Pending batched polygons would be overwritten by clear anyway —
     * drop them rather than rasterize. */
    if (LVG__SOFTWARE(canvas)) lvg__discard_polygon_batch();
    lvg_canvas_fill_rect(canvas, 0, 0, canvas->width, canvas->height, color);
}

void lvg_canvas_fill_rect(lvg_canvas_t *canvas,
                           int x, int y, int w, int h,
                           lvg_color_t color)
{
    LVG_DISPATCH(fill_rect, x, y, w, h, color);
    if (w <= 0 || h <= 0) return;

    /* Clip to canvas clip rect */
    const lvg_rect_t *clip = &canvas->_clip;
    int x0 = x < clip->x ? clip->x : x;
    int y0 = y < clip->y ? clip->y : y;
    int x1 = (x + w) > (clip->x + clip->width)  ? (clip->x + clip->width)  : (x + w);
    int y1 = (y + h) > (clip->y + clip->height) ? (clip->y + clip->height) : (y + h);
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t *pixels = canvas->pixels;
    if (!pixels) return;
    const size_t stride = (size_t)canvas->stride;
    uint32_t sa = (color >> 24) & 0xFF;

    if (sa == 255) {
        /* Fast path: opaque fill — no blending needed */
        const int span = x1 - x0;
        const int rows = y1 - y0;
        const size_t bytes = (size_t)span * (size_t)rows * sizeof(uint32_t);
        if (x0 == 0 && span == canvas->width && canvas->stride == canvas->width) {
            /* Full-width rows are contiguous: one flat fill (this is the
             * whole-surface clear path). */
            uint32_t *p = &pixels[(size_t)y0 * stride];
            size_t n = (size_t)rows * (size_t)canvas->width;
            if (lvg__fill_use_nt(bytes)) {
                lvg__fill_span_opaque_nt(p, n, color);
                lvg__fill_fence();
            } else {
                lvg__fill_span_opaque(p, n, color);
            }
        } else if (lvg__fill_use_nt(bytes) && span >= 16) {
            /* Large multi-row fill: stream each row, one fence at the end.
             * Per-row *_nt handles alignment independently. */
            for (int row = y0; row < y1; row++) {
                uint32_t *p = &pixels[(size_t)row * stride + x0];
                lvg__fill_span_opaque_nt(p, (size_t)span, color);
            }
            lvg__fill_fence();
        } else {
            for (int row = y0; row < y1; row++) {
                uint32_t *p = &pixels[(size_t)row * stride + x0];
                lvg__fill_span_opaque(p, (size_t)span, color);
            }
        }
    } else if (sa > 0) {
        /* Translucent fill delegates to the shared row blender. */
        const int span = x1 - x0;
        for (int row = y0; row < y1; row++) {
            lvg_px_blend_over_constant_row(&pixels[(size_t)row * stride + x0],
                                            color, span);
        }
    }
    /* sa == 0: fully transparent — no-op */
}

void lvg_canvas_clear_dirty(lvg_canvas_t *canvas, const lvg_dirty_t *dirty,
                            const lvg_rect_t *LVG_NULLABLE bounds, lvg_color_t color)
{
    if (LVG__NO_CANVAS(canvas) || !dirty || (!dirty->all && dirty->count <= 0)) return;

    lvg_rect_t surf = lvg_rect_make(0, 0, canvas->width, canvas->height);
    lvg_rect_t area = bounds ? lvg_rect_intersect(&surf, bounds) : surf;
    if (lvg_rect_is_empty(&area)) return;

    lvg_rect_t saved = canvas->_clip;

    if (dirty->all) {
        lvg_canvas_set_clip(canvas, &area);
        lvg_canvas_fill_rect(canvas, area.x, area.y,
                             area.width, area.height, color);
    } else {
        for (int i = 0; i < dirty->count; i++) {
            lvg_rect_t r = lvg_rect_intersect(&area, &dirty->rects[i]);
            if (lvg_rect_is_empty(&r)) continue;
            lvg_canvas_set_clip(canvas, &r);
            lvg_canvas_fill_rect(canvas, r.x, r.y, r.width, r.height, color);
        }
    }

    lvg_canvas_set_clip(canvas, &saved);
}

void lvg_canvas_stroke_rect(lvg_canvas_t *canvas,
                              int x, int y, int w, int h,
                              lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(stroke_rect, x, y, w, h, color, stroke_width);
    if (w <= 0 || h <= 0 || stroke_width <= 0) return;
    int sw = stroke_width;

    /* Top edge */
    lvg_canvas_fill_rect(canvas, x, y, w, sw, color);
    /* Bottom edge */
    lvg_canvas_fill_rect(canvas, x, y + h - sw, w, sw, color);
    /* Left edge (avoiding overlap with top/bottom) */
    lvg_canvas_fill_rect(canvas, x, y + sw, sw, h - 2 * sw, color);
    /* Right edge */
    lvg_canvas_fill_rect(canvas, x + w - sw, y + sw, sw, h - 2 * sw, color);
}

void lvg_canvas_fill_circle(lvg_canvas_t *canvas,
                              int cx, int cy, int r,
                              lvg_color_t color)
{
    LVG_DISPATCH(fill_circle, cx, cy, r, color);
    if (r <= 0) return;
    /* Scanline fill using integer square root (64-bit: r*r overflows int
     * for r > 46340). Only rows intersecting the clip are visited. */
    int dy_lo, dy_hi;
    if (!lvg__circle_rows(&canvas->_clip, cy, r, &dy_lo, &dy_hi)) return;
    const int64_t r2 = (int64_t)r * r;
    for (int dy = dy_lo; dy <= dy_hi; dy++) {
        int64_t dx = lvg__isqrt64(r2 - (int64_t)dy * dy);
        lvg__fill_hspan(canvas, cy + dy,
                        lvg__clamp_x64(&canvas->_clip, (int64_t)cx - dx),
                        lvg__clamp_x64(&canvas->_clip, (int64_t)cx + dx + 1),
                        color);
    }
}

void lvg_canvas_draw_line(lvg_canvas_t *canvas,
                           int x0, int y0, int x1, int y1,
                           lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(draw_line, x0, y0, x1, y1, color, stroke_width);
    if (stroke_width <= 0) stroke_width = 1;

    if (stroke_width == 1) {
        /* Hairline: single-pixel Bresenham. If the whole segment lies
         * inside the clip and the colour is opaque, write straight to the
         * surface and skip the per-pixel clip test in lvg__set_pixel. */
        uint32_t *pixels = canvas->pixels;
        if (!pixels) return;
        const lvg_rect_t *clip = &canvas->_clip;
        int cw = clip->x + clip->width, ch = clip->y + clip->height;
        int bx0 = x0 < x1 ? x0 : x1, bx1 = x0 > x1 ? x0 : x1;
        int by0 = y0 < y1 ? y0 : y1, by1 = y0 > y1 ? y0 : y1;
        int direct = ((color >> 24) == 0xFFu) &&
                     bx0 >= clip->x && bx1 < cw &&
                     by0 >= clip->y && by1 < ch;

        int dx  =  lvg__abs(x1 - x0);
        int dy  = -lvg__abs(y1 - y0);
        int sx  = x0 < x1 ? 1 : -1;
        int sy  = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        for (;;) {
            if (direct)
                pixels[(size_t)y0 * canvas->stride + x0] = color;
            else
                lvg__set_pixel(canvas, x0, y0, color);
            if (x0 == x1 && y0 == y1) break;
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
        return;
    }

    /* Axis-aligned fast paths keep integer pixel counts exact. */
    int half = stroke_width / 2;
    if (y0 == y1) {
        int x_start = x0 < x1 ? x0 : x1;
        int len_x = lvg__abs(x1 - x0);
        if (len_x == 0) len_x = stroke_width;
        lvg_canvas_fill_rect(canvas, x_start, y0 - half,
                              len_x, stroke_width, color);
        return;
    }
    if (x0 == x1) {
        int y_start = y0 < y1 ? y0 : y1;
        int len_y = lvg__abs(y1 - y0);
        if (len_y == 0) len_y = stroke_width;
        lvg_canvas_fill_rect(canvas, x0 - half, y_start,
                              stroke_width, len_y, color);
        return;
    }

    /* Diagonal thick line: expand perpendicular to the line direction into
     * a quad, then fill with two triangles. The previous implementation
     * stamped an axis-aligned square at each Bresenham step, which
     * produced ~W·cos θ perpendicular thickness for diagonal lines —
     * visibly thinner than horizontals of the same stroke width, and
     * visible on every line-based primitive that composes short segments
     * (beziers, arcs, diagonal hatches). */
    float fx0 = (float)x0, fy0 = (float)y0;
    float fx1 = (float)x1, fy1 = (float)y1;
    float lx = fx1 - fx0, ly = fy1 - fy0;
    float len = sqrtf(lx * lx + ly * ly);
    float half_w = (float)stroke_width * 0.5f;
    float nx = -ly / len, ny = lx / len;
    float ox = nx * half_w, oy = ny * half_w;

    int ax = lvg__round_half_up(fx0 + ox), ay = lvg__round_half_up(fy0 + oy);
    int bx = lvg__round_half_up(fx1 + ox), by = lvg__round_half_up(fy1 + oy);
    int cx = lvg__round_half_up(fx1 - ox), cy = lvg__round_half_up(fy1 - oy);
    int dx = lvg__round_half_up(fx0 - ox), dy = lvg__round_half_up(fy0 - oy);

    lvg_canvas_fill_triangle(canvas, ax, ay, bx, by, cx, cy, color);
    lvg_canvas_fill_triangle(canvas, ax, ay, cx, cy, dx, dy, color);
}

void lvg_canvas_draw_polyline(lvg_canvas_t *canvas,
                               const lvg_point_t *LVG_COUNTED(count) points, int count,
                               lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(draw_polyline, points, count, color, stroke_width);
    if (!points || count < 2) return;
    for (int i = 0; i < count - 1; i++) {
        lvg_canvas_draw_line(canvas,
                              points[i].x, points[i].y,
                              points[i + 1].x, points[i + 1].y,
                              color, stroke_width);
    }
}

/* -------------------------------------------------------------------------
 * Circles & Ellipses
 * ------------------------------------------------------------------------- */

void lvg_canvas_stroke_circle(lvg_canvas_t *canvas,
                                int cx, int cy, int r,
                                lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(stroke_circle, cx, cy, r, color, stroke_width);
    if (r <= 0 || stroke_width <= 0) return;
    /* No inner hole: the ring below would still exclude the radius-0
     * inner disk, i.e. leave the centre pixel unfilled. */
    if (stroke_width >= r) { lvg_canvas_fill_circle(canvas, cx, cy, r, color); return; }

    int outer = r;
    int inner = r - stroke_width;
    if (inner < 0) inner = 0;

    /* int64 so huge radii cannot overflow r*r; rows limited to the clip. */
    const int64_t outer2 = (int64_t)outer * outer;
    const int64_t inner2 = (int64_t)inner * inner;
    const lvg_rect_t *clip = &canvas->_clip;
    int dy_lo, dy_hi;
    if (!lvg__circle_rows(clip, cy, outer, &dy_lo, &dy_hi)) return;

    for (int dy = dy_lo; dy <= dy_hi; dy++) {
        int64_t dy2 = (int64_t)dy * dy;
        int64_t dx_outer = lvg__isqrt64(outer2 - dy2);
        if (dy2 <= inner2) {
            int64_t dx_inner = lvg__isqrt64(inner2 - dy2);
            /* Left arc */
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx - dx_outer),
                            lvg__clamp_x64(clip, (int64_t)cx - dx_inner), color);
            /* Right arc */
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx + dx_inner + 1),
                            lvg__clamp_x64(clip, (int64_t)cx + dx_outer + 1), color);
        } else {
            /* Full span (near top/bottom of circle) */
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx - dx_outer),
                            lvg__clamp_x64(clip, (int64_t)cx + dx_outer + 1), color);
        }
    }
}

void lvg_canvas_fill_ellipse(lvg_canvas_t *canvas,
                               int cx, int cy, int rx, int ry,
                               lvg_color_t color)
{
    LVG_DISPATCH(fill_ellipse, cx, cy, rx, ry, color);
    if (rx <= 0 || ry <= 0) return;

    const double inv_ry2 = 1.0 / ((double)ry * (double)ry);
    const lvg_rect_t *clip = &canvas->_clip;
    int dy_lo, dy_hi;
    if (!lvg__circle_rows(clip, cy, ry, &dy_lo, &dy_hi)) return;
    for (int dy = dy_lo; dy <= dy_hi; dy++) {
        /* x^2/rx^2 + y^2/ry^2 <= 1  =>  x <= rx * sqrt(1 - y^2/ry^2) */
        int64_t dx = (int64_t)((double)rx *
                       sqrt(1.0 - (double)dy * (double)dy * inv_ry2));
        lvg__fill_hspan(canvas, cy + dy, lvg__clamp_x64(clip, (int64_t)cx - dx),
                        lvg__clamp_x64(clip, (int64_t)cx + dx + 1), color);
    }
}

void lvg_canvas_stroke_ellipse(lvg_canvas_t *canvas,
                                 int cx, int cy, int rx, int ry,
                                 lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(stroke_ellipse, cx, cy, rx, ry, color, stroke_width);
    if (rx <= 0 || ry <= 0 || stroke_width <= 0) return;

    int orx = rx, ory = ry;
    int irx = rx - stroke_width;
    int iry = ry - stroke_width;
    if (irx < 0) irx = 0;
    if (iry < 0) iry = 0;

    int max_y = ory;
    const double inv_ory2 = 1.0 / ((double)ory * (double)ory);
    const double inv_iry2 = iry > 0 ? 1.0 / ((double)iry * (double)iry) : 0.0;
    const lvg_rect_t *clip = &canvas->_clip;
    int dy_lo, dy_hi;
    if (!lvg__circle_rows(clip, cy, max_y, &dy_lo, &dy_hi)) return;
    for (int dy = dy_lo; dy <= dy_hi; dy++) {
        double fy2 = (double)dy * (double)dy;
        int64_t dx_outer = (int64_t)((double)orx * sqrt(1.0 - fy2 * inv_ory2));

        if (irx > 0 && iry > 0 && lvg__abs(dy) <= iry) {
            int64_t dx_inner = (int64_t)((double)irx * sqrt(1.0 - fy2 * inv_iry2));
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx - dx_outer),
                            lvg__clamp_x64(clip, (int64_t)cx - dx_inner), color);
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx + dx_inner + 1),
                            lvg__clamp_x64(clip, (int64_t)cx + dx_outer + 1), color);
        } else {
            lvg__fill_hspan(canvas, cy + dy,
                            lvg__clamp_x64(clip, (int64_t)cx - dx_outer),
                            lvg__clamp_x64(clip, (int64_t)cx + dx_outer + 1), color);
        }
    }
}

/* -------------------------------------------------------------------------
 * Rounded rectangles
 * ------------------------------------------------------------------------- */

void lvg_canvas_fill_rounded_rect(lvg_canvas_t *canvas,
                                    int x, int y, int w, int h,
                                    int radius, lvg_color_t color)
{
    LVG_DISPATCH(fill_rounded_rect, x, y, w, h, radius, color);
    if (w <= 0 || h <= 0) return;
    if (radius <= 0) {
        lvg_canvas_fill_rect(canvas, x, y, w, h, color);
        return;
    }

    lvg_rect_t bounds = lvg_rect_make(x, y, w, h);
    lvg_rect_t visible = lvg_rect_intersect(&bounds, &canvas->_clip);
    if (lvg_rect_is_empty(&visible) || !(color >> 24)) return;

    /* Clamp radius to half the smallest dimension */
    int max_r = (w < h ? w : h) / 2;
    if (radius > max_r) radius = max_r;

    const int64_t r2 = (int64_t)radius * radius;
    const lvg_rect_t *clip = &canvas->_clip;

    /* Top rounded region */
    int top_start = visible.y > y ? visible.y - y : 0;
    int top_end = visible.y + visible.height - y;
    if (top_end > radius) top_end = radius;
    for (int dy = top_start; dy < top_end; dy++) {
        int64_t t = (int64_t)radius - dy;
        int64_t dx = lvg__isqrt64(r2 - t * t);
        int left  = lvg__clamp_x64(clip, (int64_t)x + radius - dx);
        int right = lvg__clamp_x64(clip, (int64_t)x + w - radius + dx);
        lvg__fill_hspan(canvas, y + dy, left, right, color);
    }

    /* Middle rectangular region */
    if (h - 2 * radius > 0)
        lvg_canvas_fill_rect(canvas, x, y + radius, w, h - 2 * radius, color);

    /* Bottom rounded region.
     * Bottom-left corner center is at (x+r, y+h-r-1); each loop row
     * (y+h-r+dy) is (dy+1) pixels below the center, so the horizontal
     * extent is sqrt(r^2 - (dy+1)^2). The row closest to the middle
     * (dy=0) is WIDEST, the bottommost row (dy=r-1) is NARROWEST.
     * The previous formula reused (radius-dy)^2 from the top-arc loop,
     * which inverted the arc and produced a visible "crack" mid-rect. */
    int bottom_y = y + h - radius;
    int bottom_start = visible.y > bottom_y ? visible.y - bottom_y : 0;
    int bottom_end = visible.y + visible.height - bottom_y;
    if (bottom_end > radius) bottom_end = radius;
    for (int dy = bottom_start; dy < bottom_end; dy++) {
        int64_t d = (int64_t)dy + 1;
        int64_t dx = lvg__isqrt64(r2 - d * d);
        int left  = lvg__clamp_x64(clip, (int64_t)x + radius - dx);
        int right = lvg__clamp_x64(clip, (int64_t)x + w - radius + dx);
        lvg__fill_hspan(canvas, y + h - radius + dy, left, right, color);
    }
}

static bool lvg__rounded_rect_span(float x, float y, float w, float h,
                                   float radius, int py, int *x0, int *x1)
{
    if (w <= 0.0f || h <= 0.0f) return false;

    float cy = (float)py + 0.5f;
    if (cy < y || cy >= y + h) return false;

    float max_r = (w < h ? w : h) * 0.5f;
    if (radius < 0.0f) radius = 0.0f;
    if (radius > max_r) radius = max_r;

    float inset = 0.0f;
    if (radius > 0.0f && cy < y + radius) {
        float dy = (y + radius) - cy;
        inset = radius - sqrtf(radius * radius - dy * dy);
    } else if (radius > 0.0f && cy >= y + h - radius) {
        float dy = cy - (y + h - radius);
        inset = radius - sqrtf(radius * radius - dy * dy);
    }

    int lo = (int)ceilf(x + inset);
    int hi = (int)floorf(x + w - inset);
    if (hi <= lo) return false;

    *x0 = lo;
    *x1 = hi;
    return true;
}

void lvg_canvas_stroke_rounded_rect(lvg_canvas_t *canvas,
                                      int x, int y, int w, int h,
                                      int radius, lvg_color_t color,
                                      int stroke_width)
{
    LVG_DISPATCH(stroke_rounded_rect, x, y, w, h, radius, color, stroke_width);
    if (w <= 0 || h <= 0 || stroke_width <= 0) return;
    if (radius <= 0) {
        lvg_canvas_stroke_rect(canvas, x, y, w, h, color, stroke_width);
        return;
    }

    int max_r = (w < h ? w : h) / 2;
    if (radius > max_r) radius = max_r;

    int sw = stroke_width;
    float half = (float)sw * 0.5f;
    float outer_r = (float)radius + half;
    float inner_r = (float)radius - half;
    if (inner_r < 0.0f) inner_r = 0.0f;

    float ix = (float)x + (float)sw;
    float iy = (float)y + (float)sw;
    float iw = (float)w - 2.0f * (float)sw;
    float ih = (float)h - 2.0f * (float)sw;
    bool has_inner = iw > 0.0f && ih > 0.0f;

    if (!has_inner) {
        lvg_canvas_fill_rect(canvas, x, y, w, h, color);
        return;
    }

    lvg_rect_t bounds = lvg_rect_make(x, y, w, h);
    lvg_rect_t visible = lvg_rect_intersect(&bounds, &canvas->_clip);
    if (lvg_rect_is_empty(&visible) || !(color >> 24)) return;
    for (int py = visible.y; py < visible.y + visible.height; py++) {
        int ox0, ox1;
        if (!lvg__rounded_rect_span((float)x, (float)y, (float)w, (float)h,
                                    outer_r, py, &ox0, &ox1))
            continue;

        int ix0, ix1;
        if (!lvg__rounded_rect_span(ix, iy, iw, ih, inner_r, py, &ix0, &ix1)) {
            lvg_canvas_fill_rect(canvas, ox0, py, ox1 - ox0, 1, color);
            continue;
        }

        if (ix0 > ox0)
            lvg_canvas_fill_rect(canvas, ox0, py, ix0 - ox0, 1, color);
        if (ox1 > ix1)
            lvg_canvas_fill_rect(canvas, ix1, py, ox1 - ix1, 1, color);
    }
}

/* -------------------------------------------------------------------------
 * Triangles & Polygons
 * ------------------------------------------------------------------------- */

/* dx * t / dy truncated toward zero, as the int expression it replaces.
 * |t| < 2^33 here (rows are clipped), so the int64 product is exact while
 * |dx| < 2^30; larger dx (only from saturated vertices) falls back to
 * double, whose result is clamped by the caller anyway. */
static inline int64_t lvg__edge_dx(int64_t dx, int64_t t, int64_t dy)
{
    if ((dx < 0 ? -dx : dx) < ((int64_t)1 << 30)) return dx * t / dy;
    return (int64_t)((double)dx * (double)t / (double)dy);
}

void lvg_canvas_fill_triangle(lvg_canvas_t *canvas,
                                int x0, int y0,
                                int x1, int y1,
                                int x2, int y2,
                                lvg_color_t color)
{
    LVG_DISPATCH(fill_triangle, x0, y0, x1, y1, x2, y2, color);
    /* Sort vertices by y-coordinate: y0 <= y1 <= y2 */
    if (y0 > y1) { int t; t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    if (y0 > y2) { int t; t = x0; x0 = x2; x2 = t; t = y0; y0 = y2; y2 = t; }
    if (y1 > y2) { int t; t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }

    if (y0 == y2) return; /* degenerate */

    /* Rows limited to the clip (finite loop for saturated vertices); the
     * edge maths is int64 so extreme coordinates cannot overflow. */
    const lvg_rect_t *clip = &canvas->_clip;
    int ys = y0 > clip->y ? y0 : clip->y;
    int ye = y2;
    if ((int64_t)ye > (int64_t)clip->y + clip->height - 1)
        ye = clip->y + clip->height - 1;

    for (int y = ys; y <= ye; y++) {
        /* Edge 0→2 is always active; second edge switches at y1 */
        int xa = lvg__clamp_x64(clip, x0 + lvg__edge_dx((int64_t)x2 - x0,
                                (int64_t)y - y0, (int64_t)y2 - y0));
        int xb;
        if (y < y1) {
            if (y1 == y0)
                xb = lvg__clamp_x64(clip, x0);
            else
                xb = lvg__clamp_x64(clip, x0 + lvg__edge_dx((int64_t)x1 - x0,
                                    (int64_t)y - y0, (int64_t)y1 - y0));
        } else {
            if (y2 == y1)
                xb = lvg__clamp_x64(clip, x1);
            else
                xb = lvg__clamp_x64(clip, x1 + lvg__edge_dx((int64_t)x2 - x1,
                                    (int64_t)y - y1, (int64_t)y2 - y1));
        }

        if (xa > xb) { int t = xa; xa = xb; xb = t; }
        lvg__fill_hspan(canvas, y, xa, xb + 1, color);
    }
}

enum { LVG__FP_MAXE = 128 };
typedef struct {
    int ylo, yhi;   /* clipped vertical span [ylo, yhi)          */
    int64_t yi, dy; /* anchor y and signed dy = yj - yi          */
    int64_t xi, dx; /* anchor x and dx = xj - xi                 */
} lvg__fp_edge_t;

/* Scanline fill of rows y_min..y_max using edge intersection (int64:
 * coordinate differences of extreme vertices overflow int). edges is scratch
 * for one edge per point. */
static void lvg__fill_polygon_rows(lvg_canvas_t *canvas,
                                   const lvg_point_t *LVG_COUNTED(count) points, int count,
                                   lvg_color_t color, int y_min, int y_max,
                                   lvg__fp_edge_t *LVG_COUNTED(cap) edges, int cap)
{
    (void)cap;
    int n_edges = 0;
    for (int i = 0; i < count; i++) {
        int j = (i + 1) % count;
        int yi = points[i].y, yj = points[j].y;
        if (yi == yj) continue;                 /* horizontal */
        edges[n_edges].ylo = yi < yj ? yi : yj;
        edges[n_edges].yhi = yi > yj ? yi : yj;
        edges[n_edges].yi  = yi;
        edges[n_edges].dy  = (int64_t)yj - yi;
        edges[n_edges].xi  = points[i].x;
        edges[n_edges].dx  = (int64_t)points[j].x - points[i].x;
        n_edges++;
    }

    /* Sort by ylo so the per-row scan can stop once an edge starts below
     * the current row (all later edges start even lower). */
    for (int i = 1; i < n_edges; i++) {
        lvg__fp_edge_t key = edges[i];
        int k = i - 1;
        while (k >= 0 && edges[k].ylo > key.ylo) {
            edges[k + 1] = edges[k];
            k--;
        }
        edges[k + 1] = key;
    }

    for (int y = y_min; y <= y_max; y++) {
        /* Collect x-intersections with the (pre-built) edge list. The
         * per-edge formula matches the original exactly. */
        int xs[LVG__FP_MAXE];
        int nx = 0;

        for (int k = 0; k < n_edges && nx < LVG__FP_MAXE; k++) {
            const lvg__fp_edge_t *e = &edges[k];
            if (e->ylo > y) break;
            if (y >= e->yhi) continue;
            xs[nx++] = lvg__clamp_x64(&canvas->_clip,
                                      e->xi + lvg__edge_dx(e->dx, (int64_t)y - e->yi, e->dy));
        }

        /* Sort intersections */
        for (int i = 0; i < nx - 1; i++)
            for (int j = i + 1; j < nx; j++)
                if (xs[i] > xs[j]) { int t = xs[i]; xs[i] = xs[j]; xs[j] = t; }

        /* Fill between pairs */
        for (int i = 0; i + 1 < nx; i += 2)
            lvg__fill_hspan(canvas, y, xs[i], xs[i + 1] + 1, color);
    }
}

void lvg_canvas_fill_polygon(lvg_canvas_t *canvas,
                               const lvg_point_t *LVG_COUNTED(count) points, int count,
                               lvg_color_t color)
{
    LVG_DISPATCH(fill_polygon, points, count, color);
    if (!points || count < 3) return;

    /* Find y range */
    int y_min = points[0].y, y_max = points[0].y;
    for (int i = 1; i < count; i++) {
        if (points[i].y < y_min) y_min = points[i].y;
        if (points[i].y > y_max) y_max = points[i].y;
    }
    /* Only rows inside the clip can produce pixels; this also keeps the row
     * loop finite for saturated (INT_MIN/INT_MAX) vertices. */
    {
        const lvg_rect_t *clip = &canvas->_clip;
        if (y_min < clip->y) y_min = clip->y;
        if ((int64_t)y_max > (int64_t)clip->y + clip->height - 1)
            y_max = clip->y + clip->height - 1;
        if (y_min > y_max) return;
    }

    if (count > LVG__FP_MAXE) {
        lvg__fp_edge_t *LVG_OWNED LVG_NULLABLE heap = calloc((size_t)count, sizeof(lvg__fp_edge_t));
        if (!heap) return;
        lvg__fill_polygon_rows(canvas, points, count, color, y_min, y_max, heap, count);
        free(heap);
    } else {
        lvg__fp_edge_t stack[LVG__FP_MAXE];
        lvg__fill_polygon_rows(canvas, points, count, color, y_min, y_max, stack, LVG__FP_MAXE);
    }
}

/* -------------------------------------------------------------------------
 * Stroke polygon
 * ------------------------------------------------------------------------- */

void lvg_canvas_stroke_polygon(lvg_canvas_t *canvas,
                                 const lvg_point_t *LVG_COUNTED(count) points, int count,
                                 lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(stroke_polygon, points, count, color, stroke_width);
    if (!points || count < 2) return;
    for (int i = 0; i < count; i++) {
        int j = (i + 1) % count;
        lvg_canvas_draw_line(canvas,
                              points[i].x, points[i].y,
                              points[j].x, points[j].y,
                              color, stroke_width);
    }
}

/* -------------------------------------------------------------------------
 * Dashed / dotted lines
 * ------------------------------------------------------------------------- */

const int lvg_dash_solid[1]   = {0};
const int lvg_dash_dashed[2]  = {6, 4};
const int lvg_dash_dotted[2]  = {2, 3};
const int lvg_dash_dashdot[4] = {6, 3, 2, 3};

void lvg_canvas_draw_line_dashed(lvg_canvas_t *canvas,
                                   int x0, int y0, int x1, int y1,
                                   lvg_color_t color, int stroke_width,
                                   const lvg_dash_t *LVG_NULLABLE dash)
{
    LVG_DISPATCH(draw_line_dashed, x0, y0, x1, y1, color, stroke_width, dash);
    /* Fallback: solid line */
    /* Fallback: also when the pattern has no positive length (would hang). */
    float dash_total = (dash && dash->pattern && dash->count >= 2)
                       ? lvg__dash_total(dash) : 0.0f;
    if (!dash || !(dash_total > 0.0f)) {
        lvg_canvas_draw_line(canvas, x0, y0, x1, y1, color, stroke_width);
        return;
    }

    float dx = (float)((int64_t)x1 - x0);
    float dy = (float)((int64_t)y1 - y0);
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) return;

    float ux = dx / len;
    float uy = dy / len;

    float pos = 0.0f;
    int pat_idx;
    float pat_remaining;
    lvg__dash_start(dash, dash_total, &pat_idx, &pat_remaining);

    while (pos < len) {
        float seg = pat_remaining;
        if (pos + seg > len) seg = len - pos;

        /* Even indices = draw, odd = skip */
        if ((pat_idx & 1) == 0) {
            int sx = x0 + lvg__round_half_up(pos * ux);
            int sy = y0 + lvg__round_half_up(pos * uy);
            int ex = x0 + lvg__round_half_up((pos + seg) * ux);
            int ey = y0 + lvg__round_half_up((pos + seg) * uy);
            lvg_canvas_draw_line(canvas, sx, sy, ex, ey, color, stroke_width);
        }

        pos += seg;
        pat_remaining -= seg;
        if (pat_remaining <= 0.0f) {
            pat_idx = (pat_idx + 1) % dash->count;
            pat_remaining = lvg__dash_entry(dash, pat_idx);
        }
    }
}

void lvg_canvas_draw_polyline_dashed(lvg_canvas_t *canvas,
                                       const lvg_point_t *LVG_COUNTED(count) points, int count,
                                       lvg_color_t color, int stroke_width,
                                       const lvg_dash_t *LVG_NULLABLE dash)
{
    LVG_DISPATCH(draw_polyline_dashed, points, count, color, stroke_width, dash);
    if (!points || count < 2) return;

    /* For polyline dashing, we need continuous dash state across segments */
    float dash_total = (dash && dash->pattern && dash->count >= 2)
                       ? lvg__dash_total(dash) : 0.0f;
    if (!dash || !(dash_total > 0.0f)) {
        lvg_canvas_draw_polyline(canvas, points, count, color, stroke_width);
        return;
    }

    int pat_idx;
    float pat_remaining;
    lvg__dash_start(dash, dash_total, &pat_idx, &pat_remaining);

    for (int i = 0; i < count - 1; i++) {
        float sx = (float)points[i].x;
        float sy = (float)points[i].y;
        float ex = (float)points[i + 1].x;
        float ey = (float)points[i + 1].y;
        float dx = ex - sx;
        float dy = ey - sy;
        float seg_len = sqrtf(dx * dx + dy * dy);
        if (seg_len < 0.5f) continue;

        float ux = dx / seg_len;
        float uy = dy / seg_len;
        float pos = 0.0f;

        while (pos < seg_len) {
            float seg = pat_remaining;
            if (pos + seg > seg_len) seg = seg_len - pos;

            if ((pat_idx & 1) == 0) {
                int lx0 = lvg__round_half_up(sx + pos * ux);
                int ly0 = lvg__round_half_up(sy + pos * uy);
                int lx1 = lvg__round_half_up(sx + (pos + seg) * ux);
                int ly1 = lvg__round_half_up(sy + (pos + seg) * uy);
                lvg_canvas_draw_line(canvas, lx0, ly0, lx1, ly1,
                                      color, stroke_width);
            }

            pos += seg;
            pat_remaining -= seg;
            if (pat_remaining <= 0.0f) {
                pat_idx = (pat_idx + 1) % dash->count;
                pat_remaining = lvg__dash_entry(dash, pat_idx);
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * Anti-aliased lines (Xiaolin Wu)
 * ------------------------------------------------------------------------- */

static inline float lvg__fpart(float x) { return x - floorf(x); }
static inline float lvg__rfpart(float x) { return 1.0f - lvg__fpart(x); }

static inline void lvg__aa_pixel(lvg_canvas_t *c, int x, int y,
                                  lvg_color_t color, float brightness)
{
    if (brightness <= 0.0f) return;
    if (brightness > 1.0f) brightness = 1.0f;

    uint32_t a = LVG_COLOR_A(color);
    a = (uint32_t)(a * brightness + 0.5f);
    uint32_t blended = LVG_COLOR_ARGB(a, LVG_COLOR_R(color),
                                       LVG_COLOR_G(color),
                                       LVG_COLOR_B(color));
    lvg__set_pixel(c, x, y, blended);
}

/*
 * Analytic anti-aliased polygon fill (sub-scanline area coverage).
 *
 * Generalised to N independent quad contours: @quads holds 4*nquad
 * points, with quads[4i .. 4i+3] forming each individual quad. We
 * accumulate ALL contours into a single coverage buffer and composite
 * once per pixel — so where adjacent stroke quads overlap at a vertex,
 * the union is filled exactly via non-zero winding, with no
 * double-blending and no offset-polygon spikes from miter clamping.
 *
 * For each output pixel row [y, y+1), we step LVG__AA_SUB sub-scanlines
 * uniformly across the row. At each sub-scanline we compute exact
 * fractional x-positions where every edge crosses, sort by x, walk with
 * a running winding counter (non-zero rule), and accumulate each
 * non-zero span's intersection with each pixel column. The final
 * coverage is `accumulated / LVG__AA_SUB` ∈ [0, 1] — the same approach
 * blend2d/thorvg use for stroke fills.
 */
/* 8 sub-scanlines per row: ~1/8-pixel effective vertical AA resolution.
 * Closer match to blend2d/AGG output at high zoom (4x). The per-row
 * crossings recompute is the main cost — each sub-row only does a single
 * multiply-add per active edge plus an insertion sort, both small. */
#define LVG__AA_SUB 8

/* Strip rasterization parameters shared with the atomic AA path. The
 * default AA fill is parallelized the same way as the dense AGG path:
 * the canvas is split into horizontal strips (disjoint surface rows, so
 * no cross-thread synchronisation is needed) and each worker keeps a
 * private scratch buffer. Fills shorter than
 * LVG__AA_PARALLEL_MIN_ROWS stay serial — pool dispatch overhead
 * exceeds the rasterization cost for small polygons. */
#define LVG__AA_STRIP_H           32
#define LVG__AA_PARALLEL_MIN_ROWS 256

/* An edge's part in one row: y1 < y2 in [0, 256], as the emitter clips it. */
typedef struct {
    int     x1, y1, x2, y2;
    int     c0, c1;     /* first and last pixel column                  */
    int     w;          /* winding of the edge                          */
    int     run_w;      /* winding of the piece being collected, 0: none */
    int     run_y;      /* its first y                                  */
    int     xa, xb;     /* x at the current band's top and bottom       */
    int     xe;         /* x at the end of the current stretch of bands  */
    int     run_x;      /* x at the start of the current run             */
} lvg__res_seg_t;

/* One workspace per worker per dispatch, shared across strips. */
typedef struct {
    lvg__res_seg_t *LVG_OWNED LVG_NULLABLE LVG_COUNTED(capacity) seg;
    int capacity;
    int *LVG_OWNED LVG_NULLABLE LVG_COUNTED(ord_capacity) ord;
    int ord_capacity;      /* same as capacity */
} lvg__res_workspace_t;

/* Both immediate and batched strips use the dense rasterizer. Scratch
 * starts zeroed and persists per calling thread or pool worker. */
typedef struct {
    int *LVG_OWNED LVG_NULLABLE LVG_COUNTED(xy_cap) cover;
    int xy_cap;    /* capacity of each cell array */
    int *LVG_OWNED LVG_NULLABLE LVG_COUNTED(area_cap) area;
    int area_cap;  /* same as xy_cap */
    int *LVG_OWNED LVG_NULLABLE LVG_COUNTED(edge_cap) active;
    int edge_cap;  /* capacity of the active edge index array */
    lvg__res_workspace_t resolver;
} lvg__pool_scratch_t;

/* Capacity for need > 0 elements: doubled from cap, or from start. */
static int lvg__grown_cap(int cap, int start, int need)
{
    int nc = cap > 0 ? cap : start;
    while (nc < need) {
        if (nc > INT_MAX / 2) return need;
        nc *= 2;
    }
    return nc;
}

/* The arrays hold nothing between fills (cells are all 0), so growing means a
 * fresh zeroed array. Release first to bound peak storage. An array that
 * cannot be had is left NULL with capacity 0. */
static void lvg__scratch_grow(lvg__pool_scratch_t *s, int need_w, int need_e)
{
    if (need_w > s->xy_cap || !s->area) {
        int nc = lvg__grown_cap(s->xy_cap, 256, need_w);
        free(LVG_TAKE(s->cover));
        free(LVG_TAKE(s->area));
        int *LVG_OWNED LVG_NULLABLE cover = calloc((size_t)nc, sizeof(int));
        int *LVG_OWNED LVG_NULLABLE area = calloc((size_t)nc, sizeof(int));
        if (cover && area) {
            LVG_SET(s->cover, s->xy_cap, cover, nc);
            LVG_SET(s->area, s->area_cap, area, nc);
        } else {
            free(cover);
            free(area);
            LVG_SET(s->cover, s->xy_cap, NULL, 0);
            LVG_SET(s->area, s->area_cap, NULL, 0);
        }
    }
    if (need_e > s->edge_cap) {
        int nc = lvg__grown_cap(s->edge_cap, 64, need_e);
        free(LVG_TAKE(s->active));
        int *LVG_OWNED LVG_NULLABLE active = calloc((size_t)nc, sizeof(int));
        if (active) {
            LVG_SET(s->active, s->edge_cap, active, nc);
        } else {
            LVG_SET(s->active, s->edge_cap, NULL, 0);
        }
    }
}

static void lvg__free_resolver(lvg__res_workspace_t *LVG_EMPTIES w)
{
    free(LVG_TAKE(w->seg));
    LVG_SET(w->seg, w->capacity, NULL, 0);
    free(LVG_TAKE(w->ord));
    LVG_SET(w->ord, w->ord_capacity, NULL, 0);
}

static void lvg__free_scratch(lvg__pool_scratch_t *LVG_EMPTIES s)
{
    lvg__free_resolver(&s->resolver);
    free(LVG_TAKE(s->cover));
    LVG_SET(s->cover, s->xy_cap, NULL, 0);
    free(LVG_TAKE(s->area));
    LVG_SET(s->area, s->area_cap, NULL, 0);
    free(LVG_TAKE(s->active));
    LVG_SET(s->active, s->edge_cap, NULL, 0);
}

#ifdef __SAFE_C__
/* No state outlives a fill here: scratch is allocated for each one, polygons
 * are not batched, and the map of touched columns, which only speeds up wide
 * rows, is never on. The names below let the shared code compile; the
 * compiler drops what they guard. */
#define lvg__track    0
#define lvg__bits     ((uint64_t[1]){ 0 })
#define lvg__res_wrote ((int){ 0 })
#else
#if defined(_MSC_VER)
#define LVG__TLS __declspec(thread)
#else
#define LVG__TLS __thread
#endif

/* Both serial fallbacks finish and clear their cells synchronously. */
static LVG__TLS lvg__pool_scratch_t lvg__serial_scratch = {0};
static LVG__TLS uint64_t      *lvg__bits;
static LVG__TLS int            lvg__bits_cap;
static LVG__TLS int            lvg__track;
static LVG__TLS int            lvg__res_wrote;

/* Limits apply to idle capacity, never to storage needed for a live draw. */
#define LVG__RASTER_CACHE_BYTES (128u * 1024u)
#define LVG__BATCH_CACHE_BYTES  (256u * 1024u)

static void lvg__trim_scratch(lvg__pool_scratch_t *s, size_t limit)
{
    /* Release the transient resolver before testing the idle cache limit.
     * No segment or ordering data is needed after its row. */
    lvg__free_resolver(&s->resolver);
    uint64_t bytes = (2ull * s->xy_cap + s->edge_cap) * sizeof(int)
                   + (uint64_t)lvg__bits_cap * sizeof(uint64_t);
    if (bytes <= limit) return;
    lvg__free_scratch(s);
    free(lvg__bits);
    lvg__bits = NULL;
    lvg__bits_cap = 0;
    lvg__track = 0;
}
#endif

#if LVG_HAVE_PTHREADS
static int lvg__pool_dispatch(lvg_canvas_t *cv,
                              void (*strip_fn)(lvg_canvas_t *, const void *,
                                               int, int, lvg__pool_scratch_t *),
                              const void *job,
                              int gy_min, int gy_max, int strip_h,
                              int need_width, int need_edges, int total_strips);
#endif

/* Job + per-strip rasterizer for the analytic-AA default fill path. The
 * per-row math is bit-identical to the original single-threaded loop; a
 * strip differs only in how the AET is primed (edges straddling strip_y0
 * are pre-added via a linear add_cursor walk). Strips
 * cover disjoint surface rows, so concurrent execution needs no locks. */
typedef struct lvg__dense_edge_s {
    int    ymin_sub;    /* subpixel y of upper endpoint                  */
    int    ymax_sub;    /* subpixel y of lower endpoint                  */
    int    x_at_ymin;   /* subpixel x at ymin_sub                        */
    int    dx;          /* signed subpixel dx (x2 - x1 with y1 < y2)      */
    int    dy;          /* positive subpixel dy = ymax_sub - ymin_sub     */
    double dx_per_dy;   /* (double)dx / dy — pre-computed for fast x(y)  */
    int8_t winding;     /* +1 if drawn down, -1 if up                     */
} lvg__dense_edge_t;

typedef struct {
    int             edge_offset;
    int             edge_count;
    lvg_color_t     color;
    lvg_fill_rule_t rule;
    lvg_rect_t      clip;
    int             row_min;
    int             row_max;
    int             xbb_min;
    int             xbb_max;
} lvg__poly_cmd_t;

/* Exact (cover/area) per-strip rasterizer, defined with the dense path
 * below; shared with the immediate AA path. */
static void lvg__rasterize_cmd_strip(lvg_canvas_t *cv,
                                     const lvg__poly_cmd_t *cmd,
                                     const lvg__dense_edge_t *LVG_SPAN edges_base,
                                     int strip_y0, int strip_y1,
                                     int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr,
                                     int *LVG_SPAN active, lvg__res_workspace_t *workspace);

/* Counting sort of src into dst by one byte of the biased key; stable. */
static void lvg__radix_pass(lvg__dense_edge_t *LVG_COUNTED(n) dst,
                            const lvg__dense_edge_t *LVG_COUNTED(n) src,
                            int n, int shift)
{
    int cnt[256];
    memset(cnt, 0, sizeof(cnt));
    for (int i = 0; i < n; i++) {
        uint32_t k = (uint32_t)src[i].ymin_sub ^ 0x80000000u;
        cnt[(k >> shift) & 255]++;
    }
    int pos[256], sum = 0;
    for (int d = 0; d < 256; d++) { pos[d] = sum; sum += cnt[d]; }
    for (int i = 0; i < n; i++) {
        uint32_t k = (uint32_t)src[i].ymin_sub ^ 0x80000000u;
        dst[pos[(k >> shift) & 255]++] = src[i];
    }
}

static void lvg__insertion_sort_ymin(lvg__dense_edge_t *LVG_COUNTED(n) edges, int n)
{
    for (int i = 1; i < n; i++) {
        lvg__dense_edge_t key = edges[i];
        int k = i - 1;
        while (k >= 0 && edges[k].ymin_sub > key.ymin_sub) {
            edges[k + 1] = edges[k]; k--;
        }
        edges[k + 1] = key;
    }
}

static void lvg__sort_edges_ymin(lvg__dense_edge_t *LVG_COUNTED(n) edges, int n)
{
    if (n <= 32) {
        lvg__insertion_sort_ymin(edges, n);
        return;
    }
    lvg__dense_edge_t stack_tmp[128];
    lvg__dense_edge_t *LVG_OWNED LVG_NULLABLE heap_tmp = NULL;
    if (n > 128) {
        heap_tmp = calloc((size_t)n, sizeof(lvg__dense_edge_t));
        if (!heap_tmp) {   /* out of memory: slow, but the same order */
            lvg__insertion_sort_ymin(edges, n);
            return;
        }
    }
    lvg__dense_edge_t *tmp = heap_tmp ? heap_tmp : stack_tmp;
    for (int shift = 0; shift < 32; shift += 16) {
        lvg__radix_pass(tmp, edges, n, shift);
        lvg__radix_pass(edges, tmp, n, shift + 8);
    }
    free(heap_tmp);
}

/* Immediate analytic/exact-AA strip job: one polygon's fixed-point edges
 * plus the rasterizer command. */
typedef struct LVG_VIEW {
    const lvg__dense_edge_t *LVG_COUNTED(n_edges) edges;
    int                      n_edges;
    lvg__poly_cmd_t          cmd;
} lvg__aa_job_t;

static void lvg__aa_rasterize_strip(lvg_canvas_t *cv, const lvg__aa_job_t *job,
                                    int strip_y0, int strip_y1,
                                    lvg__pool_scratch_t *scr)
{
    if (!scr->cover || !scr->area || !scr->active) return;
    lvg__rasterize_cmd_strip(cv, &job->cmd, job->edges,
                             strip_y0, strip_y1,
                             scr->cover, scr->area, scr->active, &scr->resolver);
}

#if LVG_HAVE_PTHREADS
static void lvg__aa_strip_thunk(lvg_canvas_t *cv, const void *job, int strip_y0,
                                int strip_y1, lvg__pool_scratch_t *scr)
{
    lvg__aa_rasterize_strip(cv, (const lvg__aa_job_t *)job, strip_y0, strip_y1, scr);
}
#endif

/* Rasterize one polygon's sorted edges. */
static void lvg__draw_edges(lvg_canvas_t *cv,
                            const lvg__dense_edge_t *LVG_COUNTED(n_edges) edges, int n_edges,
                            const lvg__poly_cmd_t *cmd)
{
    const int row_min = cmd->row_min, row_max = cmd->row_max;
    const int bbox_w = cmd->xbb_max - cmd->xbb_min;
    const lvg__aa_job_t job = { edges, n_edges, *cmd };

#if LVG_HAVE_PTHREADS
    /* Parallel strip dispatch for fills big enough to amortise the pool. */
    /* A thin clipped sliver with few edges costs less than waking the
     * pool. Keep tall or crossing-heavy narrow shapes parallel. */
    if ((row_max - row_min) >= LVG__AA_PARALLEL_MIN_ROWS &&
        (bbox_w >= 16 || n_edges > 8 || row_max - row_min >= 512)) {
        /* At 256..511 rows, 32-row strips give an eight-worker pool
         * only one or two claims each. Split these fills more finely to
         * balance uneven row costs. Keep the larger strips on tall paths
         * to limit how often we rebuild the active edge list. */
        int rows = row_max - row_min;
        int strip_h = rows < 512 ? 8 : LVG__AA_STRIP_H;
        int total_strips = (rows + strip_h - 1) / strip_h;
        if (lvg__pool_dispatch(cv, lvg__aa_strip_thunk, &job,
                               row_min, row_max, strip_h,
                               bbox_w, n_edges, total_strips)) {
            return;
        }
    }
#endif

    /* Serial fallback on the main thread's scratch. */
    {
#ifdef __SAFE_C__
        lvg__pool_scratch_t scratch = {0}, *scr = &scratch;
#else
        lvg__pool_scratch_t *scr = &lvg__serial_scratch;
#endif
        lvg__scratch_grow(scr, bbox_w, n_edges);
        lvg__aa_rasterize_strip(cv, &job, row_min, row_max, scr);
#ifdef __SAFE_C__
        lvg__free_scratch(&scratch);
#else
        lvg__trim_scratch(scr, LVG__RASTER_CACHE_BYTES);
#endif
    }
}

/* Build one fixed-point edge table spanning every contour so winding is
 * summed across contours (required for holes), and rasterize it. edges is
 * scratch for one edge per point. */
static void lvg__fill_contours(lvg_canvas_t *cv,
                               const lvg_pointf_t *LVG_COUNTED(count) pts, int count,
                               const int *LVG_NULLABLE LVG_COUNTED(nclen) clens, int nclen,
                               const lvg__poly_cmd_t *shape,
                               lvg__dense_edge_t *LVG_COUNTED(cap) edges, int cap)
{
    (void)cap;
    lvg__poly_cmd_t cmd = *shape;
    const int row_min = cmd.row_min, row_max = cmd.row_max;
    int n_edges = 0;
    int row_min_sub = row_min << 8;
    int row_max_sub = row_max << 8;
    int n_contours = (clens && nclen > 0) ? nclen : 1;
    int cbase = 0;
    for (int ci = 0; ci < n_contours; ci++) {
        int clen = (clens && nclen > 0) ? clens[ci] : count;
        for (int k = 0; k < clen; k++) {
            int i = cbase + k;
            int j = cbase + ((k + 1) == clen ? 0 : k + 1);
            int x1 = lvg__roundf_to_int(pts[i].x * 256.0f);
            int y1 = lvg__roundf_to_int(pts[i].y * 256.0f);
            int x2 = lvg__roundf_to_int(pts[j].x * 256.0f);
            int y2 = lvg__roundf_to_int(pts[j].y * 256.0f);
            if (y1 == y2) continue;              /* horizontal */
            lvg__dense_edge_t *e = &edges[n_edges];
            if (y1 < y2) {
                e->ymin_sub = y1; e->ymax_sub = y2;
                e->x_at_ymin = x1; e->dx = x2 - x1;
                e->dy = y2 - y1; e->winding = 1;
            } else {
                e->ymin_sub = y2; e->ymax_sub = y1;
                e->x_at_ymin = x2; e->dx = x1 - x2;
                e->dy = y1 - y2; e->winding = -1;
            }
            if (e->ymax_sub <= row_min_sub) continue;
            if (e->ymin_sub >= row_max_sub) continue;
            e->dx_per_dy = (double)e->dx / (double)e->dy;
            n_edges++;
        }
        cbase += clen;
    }
    if (n_edges == 0) return;

    lvg__sort_edges_ymin(edges, n_edges);

    cmd.edge_count = n_edges;
    lvg__draw_edges(cv, edges, n_edges, &cmd);
}

static void lvg__fill_polygon_aa(lvg_canvas_t *cv,
                                  const lvg_pointf_t *LVG_COUNTED(count) pts, int count,
                                  lvg_color_t color,
                                  lvg_fill_rule_t rule,
                                  const int *LVG_NULLABLE LVG_COUNTED(nclen) clens, int nclen)
{
    if (LVG__NO_CANVAS(cv) || !pts || count < 3) return;

    /* Bounding box (float). */
    float fxmin = pts[0].x, fxmax = pts[0].x;
    float fymin = pts[0].y, fymax = pts[0].y;
    for (int i = 0; i < count; i++) {
        /* Validate before bbox casts and signed edge differences. */
        if (!(fabsf(pts[i].x) < 4194304.f && fabsf(pts[i].y) < 4194304.f)) return;
        if (pts[i].x < fxmin) fxmin = pts[i].x;
        if (pts[i].x > fxmax) fxmax = pts[i].x;
        if (pts[i].y < fymin) fymin = pts[i].y;
        if (pts[i].y > fymax) fymax = pts[i].y;
    }

    const lvg_rect_t *clip = &cv->_clip;
    int cx0 = clip->x, cy0 = clip->y;
    int cx1 = clip->x + clip->width;
    int cy1 = clip->y + clip->height;
    if (cx1 <= cx0 || cy1 <= cy0) return;

    int row_min = (int)floorf(fymin);
    int row_max = (int)floorf(fymax) + 1;
    if (row_min < cy0) row_min = cy0;
    if (row_max > cy1) row_max = cy1;
    if (row_max <= row_min) return;

    int xbb_min = (int)floorf(fxmin) - 1;
    int xbb_max = (int)floorf(fxmax) + 2;
    if (xbb_min < cx0) xbb_min = cx0;
    if (xbb_max > cx1) xbb_max = cx1;
    if (xbb_max <= xbb_min) return;

    lvg__poly_cmd_t cmd;
    cmd.edge_offset = 0;
    cmd.edge_count  = 0;   /* once built */
    cmd.color       = color;
    cmd.rule        = rule;
    cmd.clip        = *clip;
    cmd.row_min     = row_min;
    cmd.row_max     = row_max;
    cmd.xbb_min     = xbb_min;
    cmd.xbb_max     = xbb_max;

    /* Small shapes (icons, most glyph outlines) use a stack buffer to avoid
     * an allocation per fill. */
    enum { LVG__AA_EDGE_STACK = 128 };
    if (count > LVG__AA_EDGE_STACK) {
        lvg__dense_edge_t *LVG_OWNED LVG_NULLABLE heap =
            calloc((size_t)count, sizeof(lvg__dense_edge_t));
        if (!heap) return;
        lvg__fill_contours(cv, pts, count, clens, nclen, &cmd, heap, count);
        free(heap);
    } else {
        lvg__dense_edge_t stack[LVG__AA_EDGE_STACK];
        lvg__fill_contours(cv, pts, count, clens, nclen, &cmd, stack, LVG__AA_EDGE_STACK);
    }
}

static int lvg__agg_alpha(int64_t area_value, lvg_fill_rule_t rule)
{
    /* The nearest level to |area_value| / 512, half up. Taking the magnitude
     * first gives both winding directions the same alpha. Unsigned, so that
     * every int64_t is defined (SPEC.md §5). */
    uint64_t u = area_value < 0 ? 0 - (uint64_t)area_value : (uint64_t)area_value;
    int64_t v = (int64_t)((u + 256) >> 9);
    if (rule == LVG_FILL_RULE_EVENODD) {
        v &= 511;
        if (v > 256) v = 512 - v;
        if (v > 255) v = 255;
    } else {
        if (v > 255) v = 255;
    }
    return v;
}

/* =========================================================================
 * Dense per-row rasterizer (replacement for the cell-based AGG path).
 *
 * The cell-based path emits one cell per (row, pixel-column) the edge
 * crosses, then sorts cells per row before sweeping. At zoom (long
 * edges → many cells per row) the per-cell flush, allocation, and
 * insertion sort all cost real time even after the per-row bucket
 * restructuring.
 *
 * This rasterizer drops the cell intermediate. For each output pixel
 * row we walk the active edge table once, accumulating each edge's
 * (cover, area) contribution directly into per-pixel arrays indexed
 * by x. Sweep walks those arrays left-to-right, computes alpha from
 * the running winding cover, and composites — uniform spans go to
 * the SSE2 constant-row blender; partial-coverage cell pixels go
 * through the scalar SRC_OVER blender.
 *
 * Key simplifications vs cells:
 *   - No cell allocation, no per-cell flush, no per-row sort.
 *   - Multiple edges hitting the same (row, x) just += into the same
 *     array slots — no merge step, no duplicate cells.
 *   - cover_arr and area_arr are reused across rows; only the
 *     [dirty_lo, dirty_hi] range needs zeroing between rows.
 * ========================================================================= */

/* =========================================================================
 * Cross-polygon batched / strip-based rasterizer (AGG mode only).
 *
 * fill_polygon_dense calls in AGG mode enqueue an edge list + colour into
 * a thread-local batch. canvas_flush / canvas_clear / canvas_set_clip /
 * canvas_set_aa_mode / canvas_destroy drain the batch by walking the
 * canvas clip in 64-row horizontal strips: for each strip, every cmd
 * whose y-range overlaps the strip is rasterized in submission order,
 * sharing a single cover/area buffer sized to the clip width. The
 * shared buffer + surface strip stay hot in L1/L2 across all cmds in
 * the strip — this is the win over rasterizing each polygon
 * end-to-end.
 *
 * Caveat: in AGG mode, mixing fill_polygon_ex with other software
 * primitives (text, lines, blits, …) without a manual flush in between
 * can change z-order. The bench/SVG path issues only fills then
 * flushes, which is the supported pattern.
 * ========================================================================= */

#ifndef __SAFE_C__
static LVG__TLS lvg__poly_cmd_t   *lvg__batch_cmds      = NULL;
static LVG__TLS int                lvg__batch_cmd_n     = 0;
static LVG__TLS int                lvg__batch_cmd_cap   = 0;
static LVG__TLS lvg__dense_edge_t *lvg__batch_edges     = NULL;
static LVG__TLS int                lvg__batch_edge_n    = 0;
static LVG__TLS int                lvg__batch_edge_cap  = 0;

static void lvg__trim_batch(size_t limit)
{
    if (lvg__batch_cmd_n || lvg__batch_edge_n) return;
    uint64_t bytes = (uint64_t)lvg__batch_cmd_cap * sizeof(*lvg__batch_cmds)
                   + (uint64_t)lvg__batch_edge_cap * sizeof(*lvg__batch_edges);
    if (bytes <= limit) return;
    free(lvg__batch_cmds);
    free(lvg__batch_edges);
    lvg__batch_cmds = NULL;
    lvg__batch_edges = NULL;
    lvg__batch_cmd_cap = lvg__batch_edge_cap = 0;
}

static void lvg__discard_polygon_batch(void)
{
    lvg__batch_cmd_n  = 0;
    lvg__batch_edge_n = 0;
    lvg__trim_batch(LVG__BATCH_CACHE_BYTES);
}
#endif

/* floor(v + 0.5): the nearest subpixel to an edge's x offset at a row line.
 * |v| <= 2^31, and the result stays between 0 and the edge's dx
 * (RowSplit.cOff_between). */
static inline int lvg__round_off(double v)
{
    v += 0.5;
#if LVG_USE_NEON && defined(__aarch64__)
    return (int)vcvtmd_s64_f64(v);   /* floor, one instruction */
#else
    int i = (int)v;
    return i - (i > v);
#endif
}

/* The x of edge e at y. Its offset has dx's sign: only an edge going left can
 * need the step down of lvg__round_off. */
static inline __attribute__((always_inline)) int lvg__edge_x(const lvg__dense_edge_t *e, int y)
{
    double v = (double)(y - e->ymin_sub) * e->dx_per_dy + 0.5;
#if LVG_USE_NEON && defined(__aarch64__)
    return e->x_at_ymin + (int)vcvtmd_s64_f64(v);   /* floor, one instruction */
#else
    int i = (int)v;
    if (e->dx < 0) i -= i > v;
    return e->x_at_ymin + i;
#endif
}

/* Accumulate one edge's contribution within the pixel row [row_y_lo,
 * row_y_lo+256] (subpixel) into cover_arr / area_arr. The pattern is the
 * same render_hline math as the cell-based path, but writes go directly
 * to arrays indexed by (pixel x - xbb_min). */
static inline __attribute__((always_inline)) void lvg__dense_clip_edge(
    const lvg__dense_edge_t *e, int row_y_lo,
    int *py1, int *py2, int *px1, int *px2)
{
    int row_y_hi = row_y_lo + 256;
    int y_top = e->ymin_sub > row_y_lo ? e->ymin_sub : row_y_lo;
    int y_bot = e->ymax_sub < row_y_hi ? e->ymax_sub : row_y_hi;
    if (y_top >= y_bot) { *py1 = *py2 = 0; *px1 = *px2 = 0; return; }
    int x_top, x_bot;
    if (y_top == e->ymin_sub) {
        x_top = e->x_at_ymin;
    } else {
        x_top = lvg__edge_x(e, y_top);
    }
    if (y_bot == e->ymax_sub) {
        x_bot = e->x_at_ymin + e->dx;
    } else {
        x_bot = lvg__edge_x(e, y_bot);
    }
    *py1 = y_top - row_y_lo;
    *py2 = y_bot - row_y_lo;
    *px1 = x_top;
    *px2 = x_bot;
}

static inline __attribute__((always_inline)) void lvg__dense_emit_span(
    const lvg__dense_edge_t *e, int x_top, int x_bot, int y1, int y2,
    int row_y_lo,
    int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr,
    int xbb_min, int bbox_w,
    int *dirty_lo, int *dirty_hi,
    int *row_pre_cover)
{
    (void)row_y_lo;
    int sign = e->winding;
    int sdy = sign * (y2 - y1);  /* signed dy contribution (cover unit) */

    int ex1 = x_top >> 8;
    int ex2 = x_bot >> 8;
    int fx1 = x_top & 255;
    int fx2 = x_bot & 255;

/* Cells with x left of the bbox accumulate to row_pre_cover (used
 * as the starting running-cover during sweep so polygons extending
 * past the clip still close their winding). Cells with x right of
 * bbox are dropped — they don't affect any in-clip pixel coverage. */
#define LVG__DENSE_EMIT(EX, COVER, AREA) do {                               \
    int _xx = (EX) - xbb_min;                                               \
    if (_xx < 0) {                                                          \
        *row_pre_cover += (COVER);                                          \
    } else if (_xx < bbox_w) {                                              \
        if (lvg__track)                                                     \
            lvg__bits[_xx >> 6] |= (uint64_t)1 << (_xx & 63);               \
        cover_arr[_xx] += (COVER);                                          \
        area_arr[_xx]  += (AREA);                                           \
        if (_xx < *dirty_lo) *dirty_lo = _xx;                               \
        if (_xx > *dirty_hi) *dirty_hi = _xx;                               \
    }                                                                       \
} while (0)

    if (y1 == y2) return;

    if (ex1 == ex2) {
        LVG__DENSE_EMIT(ex1, sdy, sign * (fx1 + fx2) * (y2 - y1));
        return;
    }

    /* Multi-cell walk — port of render_hline's fixed-point step but
     * writing directly to dense arrays with the edge's winding sign. */
    int p, first, dx, incr, lift, mod, rem, delta;

    p = (256 - fx1) * (y2 - y1);
    first = 256;
    incr = 1;
    dx = x_bot - x_top;
    if (dx < 0) {
        p = fx1 * (y2 - y1);
        first = 0;
        incr = -1;
        dx = -dx;
    }

    delta = p / dx;
    mod = p % dx;
    if (mod < 0) { delta--; mod += dx; }

    /* First cell. */
    LVG__DENSE_EMIT(ex1, sign * delta, sign * (fx1 + first) * delta);

    ex1 += incr;
    int y = y1 + delta;

    if (ex1 != ex2) {
        p = 256 * (y2 - y + delta);
        lift = p / dx;
        rem = p % dx;
        if (rem < 0) { lift--; rem += dx; }
        mod -= dx;

        while (ex1 != ex2) {
            delta = lift;
            mod += rem;
            if (mod >= 0) { mod -= dx; delta++; }
            if (delta) {
                LVG__DENSE_EMIT(ex1, sign * delta, sign * 256 * delta);
                y += delta;
            }
            ex1 += incr;
        }
    }

    /* Last cell. */
    delta = y2 - y;
    if (delta) {
        LVG__DENSE_EMIT(ex1, sign * delta, sign * (fx2 + 256 - first) * delta);
    }

#undef LVG__DENSE_EMIT
}

static inline __attribute__((always_inline)) void lvg__dense_emit_edge_row(
    const lvg__dense_edge_t *e, int row_y_lo,
    int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr,
    int xbb_min, int bbox_w,
    int *dirty_lo, int *dirty_hi,
    int *row_pre_cover)
{
    int y1, y2, x_top, x_bot;
    lvg__dense_clip_edge(e, row_y_lo, &y1, &y2, &x_top, &x_bot);
    if (y1 == y2) return;
    lvg__dense_emit_span(e, x_top, x_bot, y1, y2, row_y_lo,
                         cover_arr, area_arr, xbb_min, bbox_w,
                         dirty_lo, dirty_hi, row_pre_cover);
}

/* -------------------------------------------------------------------------
 * Overlap resolution, per row (formal/LightVG/Resolve.lean).
 *
 * The sweep turns the summed signed area of a pixel into alpha. That is its
 * coverage if the winding number takes only two neighbouring values in the
 * pixel (or, nonzero rule, none is 0). Where a path overlaps or crosses
 * itself inside a pixel, partial coverages add up or cancel instead.
 *
 * After the edges of a row are emitted, lvg__row_resolve groups them into
 * clusters that share no pixel column. A cluster whose winding can take other
 * values is emitted again as the pieces of its edges that separate inside
 * from outside (+1 entering, -1 leaving); those never overlap. The cover the
 * cluster passes on to its right is kept, so the emitter, the sweep and
 * every other pixel are unaffected. The columns between two clusters are
 * corrected the same way where segments end inside the row.
 * ------------------------------------------------------------------------- */
/* One line left of the other in all of the row, or of the edges. */
static inline bool lvg__res_sep2(const lvg__dense_edge_t *LVG_SPAN edges, const int *LVG_SPAN active,
                                 int row_y_lo)
{
    const lvg__dense_edge_t *a = &edges[active[0]], *b = &edges[active[1]];
    const int y1 = row_y_lo, y2 = row_y_lo + 256;
    if (a->winding != b->winding &&
        a->ymin_sub <= y1 && b->ymin_sub <= y1 && a->ymax_sub >= y2 && b->ymax_sub >= y2) {
        const int a0 = a->dx < 0 ? a->x_at_ymin + a->dx : a->x_at_ymin;
        const int a1 = a->dx < 0 ? a->x_at_ymin : a->x_at_ymin + a->dx;
        const int b0 = b->dx < 0 ? b->x_at_ymin + b->dx : b->x_at_ymin;
        const int b1 = b->dx < 0 ? b->x_at_ymin : b->x_at_ymin + b->dx;
        if (a1 <= b0 || b1 <= a0) return true;
    }
    return false;
}


enum {
    LVG__RES_SMALL = 32,    /* active edges handled in a small stack frame */
    LVG__RES_STACK = 256,   /* active edges handled without malloc         */
    LVG__RES_CELLS = 4      /* columns of a piece lvg__res_restore corrects */
};

/* x at y in [y1, y2], to the nearest subpixel. Depends on the row's own part of
 * the edge only, so cutting a polygon at row lines changes nothing. */
static inline int lvg__res_x(const lvg__res_seg_t *s, int y)
{
    int h = s->y2 - s->y1;
    int d = 2 * h;
    int dx = s->x2 - s->x1;
    int64_t num = ((int64_t)dx * 2) * (y - s->y1) + h;
    /* exact floor(num / (2h)), proved equal to the binary64 quotient in
     * LightVG.Resolve.res_x_floor_rnd64 (|num| < 2^42, 2h <= 512) */
    int64_t q = num / d;
    if (num % d < 0) q--;
    return s->x1 + (int)q;
}

/* Load the segments of seg[0..n) spanning [ya, yb] into ord, ordered by x at
 * ya, then at yb; returns how many. Of segments lying on each other the first
 * is kept, and lvg__res_restore tells their edges apart. So they go by first
 * column, then by edge, not by the order left by earlier rows, which depends
 * on where a strip starts. */
static int lvg__res_band(const int *LVG_SPAN active, lvg__res_seg_t *LVG_SPAN seg, int n,
                         int ya, int yb, int *LVG_SPAN ord)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        lvg__res_seg_t *s = &seg[i];
        if (s->y1 > ya || s->y2 < yb) continue;
        /* An edge already active in the previous outer band left its
         * bottom x (at this band's top) in s->xb. */
        s->xa = (s->y1 < ya) ? s->xb : s->x1;
        s->xb = s->y2 == yb ? s->x2 : lvg__res_x(s, yb);
        int k = m++ - 1;
        while (k >= 0) {
            const lvg__res_seg_t *t = &seg[ord[k]];
            if (t->xa < s->xa) break;
            if (t->xa == s->xa &&
                (t->xb < s->xb ||
                 (t->xb == s->xb &&
                  (t->c0 < s->c0 || active[ord[k]] < active[i])))) break;
            ord[k + 1] = ord[k]; k--;
        }
        ord[k + 1] = i;
    }
    return m;
}

/* Can the winding take values in the cluster for which the area sum is not the
 * coverage? In a band the order changes only where segments cross. */
/* Zero skips correction, -1 requests a fresh walk. A positive count
 * reuses the first band's stable top order and endpoints. Only the first
 * pass of band zero can return before any of those values are changed. */
static int lvg__res_needed(const int *LVG_SPAN active, lvg__res_seg_t *LVG_SPAN seg, int n,
                            const int *LVG_SPAN ys, int ny, const int *LVG_SPAN dw,
                            lvg_fill_rule_t rule, int *LVG_SPAN ord)
{
    int lo = INT_MAX, hi = INT_MIN;
    int w0 = 0, win_t = 0;
    for (int b = 0; b + 1 < ny; b++) {
        int ya = ys[b];
        while (win_t <= ya) { w0 += dw[win_t]; win_t++; }
        int m = lvg__res_band(active, seg, n, ys[b], ys[b + 1], ord);
        for (int pass = 0; pass < 2; pass++) {
            int w = w0;
            if (w < lo) lo = w;
            if (w > hi) hi = w;
            for (int i = 0; i < m; i++) {
                const lvg__res_seg_t *s = &seg[ord[i]];
                w += s->w;
                /* no region between segments lying on each other */
                if (i + 1 < m && s->xa == seg[ord[i + 1]].xa &&
                    s->xb == seg[ord[i + 1]].xb) continue;
                if (w < lo) lo = w;
                if (w > hi) hi = w;
            }
            /* The range can only expand. */
            if (hi > lo + 1 && (rule == LVG_FILL_RULE_EVENODD || (lo < 1 && hi > -1)))
                return b == 0 && pass == 0 && m ? m : -1;
            if (pass) break;
            /* reorder by x at the bottom; opposite segments that cross open
             * a region one lower or higher than those at the ends */
            for (int i = 1; i < m; i++) {
                int o = ord[i];
                if (seg[ord[i - 1]].xb <= seg[o].xb) continue;
                int k = i - 1;
                do {
                    if (seg[ord[k]].w != seg[o].w) { lo--; hi++; }
                    ord[k + 1] = ord[k]; k--;
                } while (k >= 0 && seg[ord[k]].xb > seg[o].xb);
                ord[k + 1] = o;
            }
        }
    }
    return 0;
}

/* The emitter placed a piece of edge e from (xa, ya) to (xb, yb) with rounded
 * x. Where many edges share a pixel those roundings add up. Move the area of
 * the piece's cells, which resolves 1/512 of a level, back to the edge's own
 * line. The cover does not change. Pieces of more than LVG__RES_CELLS columns
 * have little cover in each and are left alone. */
static inline void lvg__res_restore(const lvg__dense_edge_t *e, int w, int row_y_lo,
                                    int ya, int xa, int yb, int xb,
                                    int *LVG_SPAN area_arr, int xbb_min, int bbox_w)
{
    int c = xa >> 8, c1 = xb >> 8;
    int64_t sy = 2 * ((int64_t)row_y_lo - e->ymin_sub) + ya + yb;
    int64_t sx = (int64_t)xa + xb - 2 * (int64_t)e->x_at_ymin;
    /* what rounding took from xa + xb, with the winding's sign */
    double lost = w * ((double)sy * e->dx_per_dy - (double)sx);
    if (c == c1) {
        if (c >= xbb_min && c < xbb_min + bbox_w)
            area_arr[c - xbb_min] += lvg__round_off(lost * (yb - ya));
        return;
    }
    int step = c1 < c ? -1 : 1;
    if (step * ((int64_t)c1 - c) >= LVG__RES_CELLS) return;
    int dx = step * (xb - xa);                            /* < 256 LVG__RES_CELLS */
    int reach = step < 0 ? xa & 255 : 256 - (xa & 255);   /* to the next column */
    for (int done = 0; ; c += step, reach += 256) {
        /* the cover of the emitter's cell: its walk is this quotient */
        int upto = c == c1 ? yb - ya : reach * (yb - ya) / dx;
        if (c >= xbb_min && c < xbb_min + bbox_w)
            area_arr[c - xbb_min] += lvg__round_off(lost * (upto - done));
        if (c == c1) return;
        done = upto;
    }
}

/* Emit the boundary pieces of the cluster's filled region. Returns the filled
 * height just left of the cluster (0..256). */
static int lvg__res_emit(const lvg__dense_edge_t *LVG_SPAN edges, const int *LVG_SPAN active,
                         lvg__res_seg_t *LVG_SPAN seg, int n,
                         const int *LVG_SPAN ys, int ny, const int *LVG_SPAN dw,
                         lvg_fill_rule_t rule, int *LVG_SPAN ord, int first_count, int row_y_lo,
                         int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
                         int *pre)
{
    int dlo = INT_MAX, dhi = INT_MIN;
    int left = 0;
    for (int i = 0; i < n; i++) seg[i].run_w = 0;
    int w0 = 0, win_t = 0;
    for (int b = 0; b + 1 < ny; b++) {
        int ya = ys[b];
        while (win_t <= ya) { w0 += dw[win_t]; win_t++; }
        int in0 = rule == LVG_FILL_RULE_EVENODD ? (w0 & 1) : (w0 != 0);
        left += in0 * (ys[b + 1] - ya);
        int m = b == 0 && first_count > 0 ? first_count :
                lvg__res_band(active, seg, n, ya, ys[b + 1], ord);
        /* An empty band contributes only the left fill above. There is no
         * first segment, and ord[0] need not have been initialized. */
        if (m == 0) continue;
        for (int i = 0; i < m; i++) seg[ord[i]].xe = seg[ord[i]].xb;
        while (ya < ys[b + 1]) {
            int yb = ys[b + 1];
            /* Stop at the first crossing. Lines cross first next to each
             * other, so neighbours are enough. */
            int yc = yb;
            bool inverted = false;
            const lvg__res_seg_t *p = &seg[ord[0]];
            for (int i = 0; i + 1 < m; i++) {
                const lvg__res_seg_t *q = &seg[ord[i + 1]];
                if (p->xb > q->xb) {
                    inverted = true;
                    int64_t da = (int64_t)q->xa - p->xa, db = (int64_t)p->xb - q->xb;
                    int y = ya + (int)((int64_t)(yb - ya) * da / (da + db));
                    if (y <= ya) y = ya + 1;     /* crosses in this subrow */
                    if (y < yc) yc = y;
                    if (yc == ya + 1) break;  /* smallest possible cut */
                }
                p = q;
            }
            if (yc < yb) {
                for (int i = 0; i < m; i++) seg[ord[i]].xb = lvg__res_x(&seg[ord[i]], yc);
                yb = yc;
            }
            /* With both endpoint sequences ordered there was no cut,
             * and their sums are already in stable midpoint order. */
            if (inverted) {
                int psum = seg[ord[0]].xa + seg[ord[0]].xb;
                for (int i = 1; i < m; i++) {
                    int o = ord[i];
                    int sum = seg[o].xa + seg[o].xb;
                    if (psum <= sum) {
                        psum = sum;
                        continue;
                    }
                    int prev_sum = psum;
                    int k = i - 1;
                    do {
                        int q = ord[k];
                        ord[k + 1] = q;
                        k--;
                        if (k >= 0) {
                            psum = seg[ord[k]].xa + seg[ord[k]].xb;
                        }
                    } while (k >= 0 && psum > sum);
                    ord[k + 1] = o;
                    psum = prev_sum;
                }
            }
            /* Keep the segments where inside and outside change; segments
             * lying on each other count as one. A piece ends where the
             * segment is kept no longer, turns over or ends. */
            int w = w0, in = in0;
            int i = 0;
            const int even = rule == LVG_FILL_RULE_EVENODD;
            while (i < m) {
                lvg__res_seg_t *first = &seg[ord[i]];
                int j = i + 1, wsum = first->w;
                if (j < m) {
                    const lvg__res_seg_t *t = &seg[ord[j]];
                    if (t->xa == first->xa && t->xb == first->xb) {
                        do {
                            wsum += t->w;
                            j++;
                            if (j >= m) break;
                            t = &seg[ord[j]];
                        } while (t->xa == first->xa && t->xb == first->xb);
                    }
                }
                int w2 = w + wsum;
                int now = even ? (w2 & 1) : (w2 != 0);
                int keep = now - in;
                if (j == i + 1 && first->run_w == keep && first->y2 != yb) {
                    w = w2;
                    in = now;
                    i = j;
                    continue;
                }
                /* leader: its keep is the change of inside/outside */
                {
                    lvg__res_seg_t *s = first;
                    if (s->run_w != keep) {
                        if (s->run_w) {
                            lvg__dense_edge_t e;
                            int xs = s->run_x;
                            e.ymin_sub  = row_y_lo + s->run_y;
                            e.ymax_sub  = row_y_lo + ya;
                            e.x_at_ymin = xs;
                            e.dx        = s->xa - xs;
                            e.dy        = ya - s->run_y;
                            e.dx_per_dy = 0.0;
                            e.winding   = (int8_t)s->run_w;
                            lvg__dense_emit_edge_row(&e, row_y_lo, cover_arr, area_arr,
                                                     xbb_min, bbox_w, &dlo, &dhi, pre);
                            lvg__res_restore(&edges[active[ord[i]]], s->run_w, row_y_lo, s->run_y, xs,
                                             ya, s->xa, area_arr, xbb_min, bbox_w);
                        }
                        s->run_w = keep;
                        s->run_y = ya;
                        if (keep) s->run_x = s->xa;
                    }
                    if (s->y2 == yb) {
                        if (s->run_w) {
                            lvg__dense_edge_t e;
                            int xs = s->run_x;
                            e.ymin_sub  = row_y_lo + s->run_y;
                            e.ymax_sub  = row_y_lo + yb;
                            e.x_at_ymin = xs;
                            e.dx        = s->xb - xs;
                            e.dy        = yb - s->run_y;
                            e.dx_per_dy = 0.0;
                            e.winding   = (int8_t)s->run_w;
                            lvg__dense_emit_edge_row(&e, row_y_lo, cover_arr, area_arr,
                                                     xbb_min, bbox_w, &dlo, &dhi, pre);
                            lvg__res_restore(&edges[active[ord[i]]], s->run_w, row_y_lo, s->run_y, xs,
                                             yb, s->xb, area_arr, xbb_min, bbox_w);
                        }
                        s->run_w = 0;
                        s->run_y = yb;
                    }
                }
                /* followers: keep 0; only an active run has to end */
                for (int k = i + 1; k < j; k++) {
                    lvg__res_seg_t *s = &seg[ord[k]];
                    if (!s->run_w) continue;
                    lvg__dense_edge_t e;
                    int xs = s->run_x;
                    e.ymin_sub  = row_y_lo + s->run_y;
                    e.ymax_sub  = row_y_lo + ya;
                    e.x_at_ymin = xs;
                    e.dx        = s->xa - xs;
                    e.dy        = ya - s->run_y;
                    e.dx_per_dy = 0.0;
                    e.winding   = (int8_t)s->run_w;
                    lvg__dense_emit_edge_row(&e, row_y_lo, cover_arr, area_arr,
                                             xbb_min, bbox_w, &dlo, &dhi, pre);
                    lvg__res_restore(&edges[active[ord[k]]], s->run_w, row_y_lo, s->run_y, xs,
                                     ya, s->xa, area_arr, xbb_min, bbox_w);
                    s->run_w = 0;
                }
                w = w2;
                in = now;
                i = j;
            }
            ya = yb;
            if (ya == ys[b + 1]) break;
            /* the next band starts where this one ended */
            for (int i = 0; i < m; i++) {
                int o = ord[i];
                seg[o].xa = seg[o].xb;
                seg[o].xb = seg[o].xe;
                if (i && (seg[ord[i - 1]].xa < seg[o].xa ||
                          (seg[ord[i - 1]].xa == seg[o].xa &&
                           seg[ord[i - 1]].xb <= seg[o].xb))) continue;
                int k = i - 1;
                while (k >= 0 && (seg[ord[k]].xa > seg[o].xa ||
                                  (seg[ord[k]].xa == seg[o].xa && seg[ord[k]].xb > seg[o].xb))) {
                    ord[k + 1] = ord[k]; k--;
                }
                ord[k + 1] = o;
            }
        }
    }
    return left;
}

/* Emit before sorting so the cell updates retain active-edge order.
 * Every active edge intersects this row, hence y1 < y2. */
static inline __attribute__((always_inline)) void lvg__res_load(const lvg__dense_edge_t *LVG_SPAN edges, const int *LVG_SPAN active,
                                 int n_active, int row_y_lo, lvg__res_seg_t *LVG_SPAN seg,
                                 int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
                                 int *dirty_lo, int *dirty_hi, int *row_pre_cover)
{
    for (int ai = 0; ai < n_active; ai++) {
        const lvg__dense_edge_t *e = &edges[active[ai]];
        int x1, x2, y1, y2;
        lvg__dense_clip_edge(e, row_y_lo, &y1, &y2, &x1, &x2);
        lvg__res_seg_t *sg = &seg[ai];
        sg->x1 = x1; sg->y1 = y1; sg->x2 = x2; sg->y2 = y2;
        sg->c0 = (x1 < x2 ? x1 : x2) >> 8;
        sg->c1 = (x1 < x2 ? x2 : x1) >> 8;
        sg->w = e->winding;
        lvg__dense_emit_span(e, x1, x2, y1, y2, row_y_lo,
                             cover_arr, area_arr, xbb_min, bbox_w,
                             dirty_lo, dirty_hi, row_pre_cover);
    }
}

/* Stable by first column. Carry the permutation into the next row. */
static inline __attribute__((always_inline)) void lvg__res_sort(lvg__res_seg_t *LVG_SPAN seg, int *LVG_SPAN active, int n_active)
{
    for (int i = 1; i < n_active; i++) {
        if (seg[i - 1].c0 <= seg[i].c0) continue;
        lvg__res_seg_t cur = seg[i];
        int cai = active[i], c0 = cur.c0, k = i;
        while (k > 0 && seg[k - 1].c0 > c0) {
            seg[k] = seg[k - 1];
            active[k] = active[k - 1];
            k--;
        }
        seg[k] = cur;
        active[k] = cai;
    }
}

/* The common row: every cluster is one line from top to bottom (perhaps in
 * several pieces) or two opposite segments of the same height that do not
 * cross. Then the winding takes two neighbouring values in every pixel. */
static inline bool lvg__res_plain(const lvg__res_seg_t *LVG_SPAN seg, int n_active)
{
    for (int i = 0; i < n_active; ) {
        const lvg__res_seg_t *p = &seg[i];
        int j = i + 1, c1 = p->c1;
        if (p->y1 == 0 && p->y2 == 256 && (j == n_active || seg[j].c0 > c1)) {
            i = j;
            continue;
        }
        while (j < n_active && seg[j].c0 <= c1) {
            if (seg[j].c1 > c1) c1 = seg[j].c1;
            j++;
        }
        const lvg__res_seg_t *q = &seg[j - 1];
        if (j == i + 2 && p->w != q->w) {
            if (p->y1 != q->y1 || p->y2 != q->y2 ||
                !((p->x1 <= q->x1 && p->x2 <= q->x2) ||
                  (p->x1 >= q->x1 && p->x2 >= q->x2))) return false;
        } else {
            int y = 0;
            for (int k = i; k < j; k++) {     /* follow the pieces down */
                int t = i;
                while (t < j && seg[t].y1 != y) t++;
                if (t == j || seg[t].w != p->w) return false;
                y = seg[t].y2;
            }
            if (y != 256) return false;
        }
        i = j;
    }
    return true;
}

/* Correct the clusters of a row that overlap themselves. */
static void lvg__res_row(const lvg__dense_edge_t *LVG_SPAN edges, const int *LVG_SPAN active,
                         lvg__res_seg_t *LVG_SPAN row, int *LVG_SPAN ord,
                         int n_active, int row_y_lo, lvg_fill_rule_t rule,
                         int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
                         int *dirty_lo, int *dirty_hi, int row_pre_cover)
{
    int dw[257];          /* winding change per height; loose: how many of   */
    int loose = 0;        /* are not 0 (then the winding left of a cluster   */
    int cover = 0;        /* depends on y)                                   */
    memset(dw, 0, sizeof(dw));

    for (int i = 0; i < n_active; ) {
        int c0 = row[i].c0, c1 = row[i].c1;
        int j = i + 1, same = 1, height = row[i].y2 - row[i].y1;
        int sum_w = row[i].w;
        while (j < n_active && row[j].c0 <= c1) {
            const lvg__res_seg_t *s = &row[j];
            if (s->c1 > c1) c1 = s->c1;
            same &= s->w == row[i].w;
            height += s->y2 - s->y1;
            sum_w += s->w;
            j++;
        }
        lvg__res_seg_t *seg = &row[i];
        int n = j - i, loose0 = loose;
        int dw0[257];
        /* Every segment has height at most one row. With no interior
         * winding changes, full-height segments need only one band.
         * Keep dw intact for the walk and apply both endpoint deltas
         * together afterwards. */
        const bool full = !loose && height == (int64_t)n * 256;
        int net = 0;
        bool saved = false;
        /* Two values only, whatever they are: one segment; */
        bool simple = !loose && n == 1;
        /* two opposite ones over the same height that do not cross. */
        if (!loose && n == 2 && !same) {
            const lvg__res_seg_t *p = &seg[0], *q = &seg[1];
            simple = p->y1 == q->y1 && p->y2 == q->y2 &&
                     ((p->x1 <= q->x1 && p->x2 <= q->x2) ||
                      (p->x1 >= q->x1 && p->x2 >= q->x2));
        }
        if (full) {
            saved = !simple;
            net = sum_w * 256;
        } else {
            if (!simple && !(same && height <= 256 && !loose)) {
                memcpy(dw0, dw, sizeof(dw));
                saved = true;
            }
            for (int k = 0; k < n; k++) {
                const lvg__res_seg_t *s = &seg[k];
                net += s->w * (s->y2 - s->y1);
                for (int end = 0; end < 2; end++) {
                    int y = end ? s->y2 : s->y1;
                    if (y > 0 && y < 256) loose -= dw[y] != 0;
                    dw[y] += end ? -s->w : s->w;
                    if (y > 0 && y < 256) loose += dw[y] != 0;
                }
            }
            /* or equal ones following each other from top to bottom: nothing
             * loose left or right, so their number does not depend on y. */
            if (!saved && !simple && (loose || height != 256)) {
                memcpy(dw0, dw, sizeof(dw));
                for (int k = 0; k < n; k++) {
                    dw0[seg[k].y1] -= seg[k].w;
                    dw0[seg[k].y2] += seg[k].w;
                }
                saved = true;
            }
        }
        int lo = c0 - xbb_min, hi = c1 - xbb_min;
        if (lo < 0) lo = 0;
        if (hi >= bbox_w) hi = bbox_w - 1;
        if (saved && lo <= hi) {
            int ys[257], ny = 0;
            if (full) {
                ys[ny++] = 0; ys[ny++] = 256;
            } else if (loose0 || n > 64) {
                uint8_t mark[257];
                memset(mark, 0, sizeof(mark));
                mark[0] = mark[256] = 1;
                for (int y = 1; y < 256; y++) mark[y] = dw0[y] != 0;
                for (int k = 0; k < n; k++) mark[seg[k].y1] = mark[seg[k].y2] = 1;
                for (int y = 0; y <= 256; y++) if (mark[y]) ys[ny++] = y;
            } else {
                ys[ny++] = 0; ys[ny++] = 256;
                for (int k = 0; k < 2 * n; k++) {
                    int y = (k & 1) ? seg[k >> 1].y2 : seg[k >> 1].y1;
                    int t = ny;
                    while (ys[t - 1] > y) t--;
                    if (ys[t - 1] == y) continue;
                    for (int u = ny; u > t; u--) ys[u] = ys[u - 1];
                    ys[t] = y;
                    ny++;
                }
            }
            /* The winding changes from before this cluster: dw, or dw0. */
            int first_count = full
                ? lvg__res_needed(active + i, seg, n, ys, ny, dw, rule, ord)
                : lvg__res_needed(active + i, seg, n, ys, ny, dw0, rule, ord);
            if (first_count) {
                lvg__res_wrote = 1;
                /* Only this cluster wrote to columns lo..hi. Write the pieces
                 * there instead, shifted so that the running cover, which
                 * keeps its value left and right of the cluster, gives their
                 * area. */
                int was = 0, now = 0, pre = 0;
                for (int x = lo; x <= hi; x++) {
                    was += cover_arr[x];
                    cover_arr[x] = 0;
                    area_arr[x] = 0;
                }
                int left = full
                    ? lvg__res_emit(edges, active + i, seg, n, ys, ny, dw, rule, ord, first_count,
                                    row_y_lo, cover_arr, area_arr, xbb_min, bbox_w, &pre)
                    : lvg__res_emit(edges, active + i, seg, n, ys, ny, dw0, rule, ord, first_count,
                                    row_y_lo, cover_arr, area_arr, xbb_min, bbox_w, &pre);
                int shift = (c0 < xbb_min ? row_pre_cover : cover) - (left + pre);
                for (int x = lo; x <= hi; x++) {
                    now += cover_arr[x];
                    area_arr[x] += shift * 512;
                }
                cover_arr[hi] += was - now;
                area_arr[hi]  += (was - now) * 512;
                if (lo < *dirty_lo) *dirty_lo = lo;
                if (hi > *dirty_hi) *dirty_hi = hi;
            } else {
                for (int k = 0; k < n; k++)
                    lvg__res_restore(&edges[active[i + k]], seg[k].w, row_y_lo,
                                     seg[k].y1, seg[k].x1, seg[k].y2, seg[k].x2,
                                     area_arr, xbb_min, bbox_w);
            }
        }
        if (full) {
            dw[0] += sum_w;
            dw[256] -= sum_w;
        }
        cover += net;
        if (loose) {
            /* Segments end inside the row: in the columns up to the next
             * cluster the winding depends on y alone, and the sum is wrong if
             * it takes other values than two neighbours. */
            int w = 0, wlo = INT_MAX, whi = INT_MIN, filled = 0;
            for (int y = 0; y < 256; y++) {
                w += dw[y];
                if (w < wlo) wlo = w;
                if (w > whi) whi = w;
                filled += rule == LVG_FILL_RULE_EVENODD ? (w & 1) : (w != 0);
            }
            lo = c1 + 1 - xbb_min;
            hi = j < n_active ? row[j].c0 - 1 - xbb_min : bbox_w - 1;
            if (lo < 0) lo = 0;
            if (hi >= bbox_w) hi = bbox_w - 1;
            if (whi > wlo + 1 && (rule == LVG_FILL_RULE_EVENODD || (wlo < 1 && whi > -1)) &&
                lo <= hi) {
                lvg__res_wrote = 1;
                for (int x = lo; x <= hi; x++) area_arr[x] = (cover - filled) * 512;
                if (lo < *dirty_lo) *dirty_lo = lo;
                if (hi > *dirty_hi) *dirty_hi = hi;
            }
        }
        i = j;
    }
}

static void lvg__res_reserve(lvg__res_workspace_t *workspace, int n_active)
{
    if (n_active <= workspace->capacity) return;
    /* No data survives a row. Release before growing to bound peak
     * storage and leave an empty, retryable workspace on failure. */
    lvg__free_resolver(workspace);
    lvg__res_seg_t *LVG_OWNED LVG_NULLABLE seg = calloc((size_t)n_active, sizeof(lvg__res_seg_t));
    int *LVG_OWNED LVG_NULLABLE ord = calloc((size_t)n_active, sizeof(int));
    if (seg && ord) {
        LVG_SET(workspace->seg, workspace->capacity, seg, n_active);
        LVG_SET(workspace->ord, workspace->ord_capacity, ord, n_active);
    } else {
        free(seg);
        free(ord);
    }
}

static inline __attribute__((always_inline)) void lvg__res_accumulate(
    const lvg__dense_edge_t *LVG_SPAN edges, int *LVG_SPAN active, int n_active, int row_y_lo,
    lvg_fill_rule_t rule, int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
    int *dirty_lo, int *dirty_hi, int *row_pre_cover,
    lvg__res_seg_t *LVG_NULLABLE LVG_SPAN seg, int *LVG_NULLABLE LVG_SPAN ord)
{
    /* A failed reserve leaves just the summed areas, as before. */
    if (!seg || !ord || n_active < 2 || (n_active == 2 && lvg__res_sep2(edges, active, row_y_lo))) {
        for (int i = 0; i < n_active; i++)
            lvg__dense_emit_edge_row(&edges[active[i]], row_y_lo, cover_arr, area_arr,
                                     xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover);
        return;
    }
    lvg__res_load(edges, active, n_active, row_y_lo, seg, cover_arr, area_arr,
                  xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover);
    lvg__res_sort(seg, active, n_active);
    if (!lvg__res_plain(seg, n_active))
        lvg__res_row(edges, active, seg, ord, n_active, row_y_lo, rule,
                     cover_arr, area_arr, xbb_min, bbox_w,
                     dirty_lo, dirty_hi, *row_pre_cover);
}

#if defined(__GNUC__)
__attribute__((noinline))       /* keeps the large frame off the common path */
#endif
static void lvg__res_many(const lvg__dense_edge_t *LVG_SPAN edges, int *LVG_SPAN active,
                          int n_active, int row_y_lo, lvg_fill_rule_t rule,
                          int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
                          int *dirty_lo, int *dirty_hi, int *row_pre_cover,
                          lvg__res_workspace_t *workspace)
{
    if (n_active > LVG__RES_STACK) {
        lvg__res_reserve(workspace, n_active);
        lvg__res_accumulate(edges, active, n_active, row_y_lo, rule, cover_arr, area_arr,
                            xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover,
                            workspace->seg, workspace->ord);
        return;
    }
    lvg__res_seg_t seg[LVG__RES_STACK];
    int ord[LVG__RES_STACK];
    lvg__res_accumulate(edges, active, n_active, row_y_lo, rule, cover_arr, area_arr,
                        xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover, seg, ord);
}

/* Emit the row and resolve overlaps. Reorders active by first column. */
static inline __attribute__((always_inline)) void lvg__row_resolve(const lvg__dense_edge_t *LVG_SPAN edges, int *LVG_SPAN active,
                                    int n_active, int row_y_lo, lvg_fill_rule_t rule,
                                    int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr, int xbb_min, int bbox_w,
                                    int *dirty_lo, int *dirty_hi, int *row_pre_cover,
                                    lvg__res_workspace_t *workspace)
{
    if (n_active > LVG__RES_SMALL) {
        lvg__res_many(edges, active, n_active, row_y_lo, rule, cover_arr, area_arr,
                      xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover, workspace);
        return;
    }
    lvg__res_seg_t seg[LVG__RES_SMALL];
    int ord[LVG__RES_SMALL];
    lvg__res_accumulate(edges, active, n_active, row_y_lo, rule, cover_arr, area_arr,
                        xbb_min, bbox_w, dirty_lo, dirty_hi, row_pre_cover, seg, ord);
}

/* Compute only the coverages used. This avoids filling a 257-entry
 * table on every strip, especially for short paths and small glyphs. */
static inline uint32_t lvg__scale_alpha(uint32_t a, int coverage)
{
    return (a * (uint32_t)coverage + 127u) / 255u;
}

/* Per-strip rasterize: process rows [strip_y0, strip_y1) of one cmd,
 * writing into the shared cover/area buffer (sized to clip width but
 * indexed by abs_x - cmd->xbb_min, so different cmds in the same strip
 * use overlapping but per-cmd-bounded slots that are kept zeroed by
 * the sweep clearing every nonzero cell).
 *
 * `edges_base` is passed explicitly (rather than read from
 * lvg__batch_edges TLS) so worker threads can rasterize using the
 * batch built on the main thread. */
static void lvg__rasterize_cmd_strip(lvg_canvas_t *cv,
                                      const lvg__poly_cmd_t *cmd,
                                      const lvg__dense_edge_t *LVG_SPAN edges_base,
                                      int strip_y0, int strip_y1,
                                      int *LVG_SPAN cover_arr, int *LVG_SPAN area_arr,
                                      int *LVG_SPAN active, lvg__res_workspace_t *workspace)
{
    int row_min = cmd->row_min;
    int row_max = cmd->row_max;
    if (strip_y0 > row_min) row_min = strip_y0;
    if (strip_y1 < row_max) row_max = strip_y1;
    if (row_max <= row_min) return;

    const lvg__dense_edge_t *edges = &edges_base[cmd->edge_offset];
    int n_edges = cmd->edge_count;
    int xbb_min = cmd->xbb_min;
    int xbb_max = cmd->xbb_max;
    int bbox_w  = xbb_max - xbb_min;
    int cx0 = cmd->clip.x;
    int cx1 = cmd->clip.x + cmd->clip.width;
    lvg_color_t      color = cmd->color;
    lvg_fill_rule_t  rule  = cmd->rule;

    uint32_t a_full = LVG_COLOR_A(color);
    uint32_t r_col  = LVG_COLOR_R(color);
    uint32_t g_col  = LVG_COLOR_G(color);
    uint32_t b_col  = LVG_COLOR_B(color);
    const uint32_t rgb_base = (r_col << 16) | (g_col << 8) | b_col;

    int row_start_sub = row_min << 8;

    /* Pre-populate AET with edges that straddle row_start (their ymin
     * is before this strip's first row). add_cursor advances past
     * those; subsequent additions happen inside the row loop. */
    int n_active = 0;
    int add_cursor = 0;
    /* Strict <: edges with ymin_sub == row_start_sub are added by the
     * per-row "add new" loop below (matching the < row_y_hi test).
     * Adding them here too would double-insert them into active. */
    while (add_cursor < n_edges
           && edges[add_cursor].ymin_sub < row_start_sub) {
        if (edges[add_cursor].ymax_sub > row_start_sub) {
            active[n_active++] = add_cursor;
        }
        add_cursor++;
    }

    int dirty_lo = INT_MAX, dirty_hi = INT_MIN;

#ifndef __SAFE_C__
    int need_words = (bbox_w + 63) >> 6;
    if (bbox_w >= 32 && need_words > lvg__bits_cap) {
        int nc = lvg__bits_cap ? lvg__bits_cap : 8;
        while (nc < need_words) nc *= 2;
        uint64_t *nb = (uint64_t *)realloc(lvg__bits, (size_t)nc * sizeof(uint64_t));
        if (nb) {
            memset(nb + lvg__bits_cap, 0, (size_t)(nc - lvg__bits_cap) * sizeof(uint64_t));
            lvg__bits = nb; lvg__bits_cap = nc;
        }
    }
    lvg__track = lvg__bits && need_words <= lvg__bits_cap && bbox_w >= 32;
    if (lvg__track)
        memset(lvg__bits, 0, (size_t)need_words * sizeof(uint64_t));
#endif
    uint32_t *pixels = cv->pixels;
    if (!pixels) return;
    lvg__res_wrote = 0;

    for (int row = row_min; row < row_max; row++) {
        int row_y_lo = row << 8;
        int row_y_hi = row_y_lo + 256;

        /* Drop expired edges. */
        int w = 0;
        for (int i = 0; i < n_active; i++) {
            if (edges[active[i]].ymax_sub > row_y_lo) active[w++] = active[i];
        }
        n_active = w;

        /* Add edges entering this row. */
        while (add_cursor < n_edges
               && edges[add_cursor].ymin_sub < row_y_hi) {
            if (edges[add_cursor].ymax_sub > row_y_lo)
                active[n_active++] = add_cursor;
            add_cursor++;
        }
        if (n_active == 0) continue;

        /* Cover left of xbb_min seeds the running cover at sweep start. */
        int row_pre_cover = 0;
        lvg__row_resolve(edges, active, n_active, row_y_lo, rule,
                         cover_arr, area_arr, xbb_min, bbox_w,
                         &dirty_lo, &dirty_hi, &row_pre_cover, workspace);

        uint32_t *dst_row = &pixels[(size_t)row * cv->stride];

        /* If row_pre_cover yields a non-empty alpha, the row gets a
         * left-side gap fill from cx0 to the first cell. */
        if (dirty_hi < dirty_lo) {
            /* No in-bbox cells. If pre-cover yields a non-zero alpha,
             * the entire row is filled. */
            int span_alpha = lvg__agg_alpha((int64_t)row_pre_cover * 512, rule);
            if (span_alpha) {
                uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                if (a) {
                    uint32_t src = (a << 24) | rgb_base;
                    lvg_px_blend_over_constant_row(&dst_row[cx0], src,
                                                    cx1 - cx0);
                }
            }
            continue;
        }

        /* Sweep dirty range, composite into dst[row]. */
        int cover = row_pre_cover;
        /* Left-side gap from cx0 to the first dirty cell, with the
         * running cover seeded by row_pre_cover. */
        if (dirty_lo > 0) {
            int span_alpha = lvg__agg_alpha((int64_t)cover * 512, rule);
            if (span_alpha) {
                int xa = cx0;
                int xb = xbb_min + dirty_lo;
                if (xb > cx1) xb = cx1;
                if (xb > xa) {
                    uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                    if (a) {
                        uint32_t src = (a << 24) | rgb_base;
                        lvg_px_blend_over_constant_row(&dst_row[xa],
                                                        src, xb - xa);
                    }
                }
            }
        }
        int x = dirty_lo;
        int used_sparse = 0;
        /* Wide rows: walk only the columns the emitter touched (bitmap set in
         * LVG__DENSE_EMIT), filling the gaps between them. Narrow rows and
         * rows rewritten by the resolver use the dense sweep below. */
        if (lvg__track && !lvg__res_wrote && dirty_hi - dirty_lo + 1 >= 24) {
            used_sparse = 1;
            int w0 = dirty_lo >> 6, w1 = dirty_hi >> 6;
            for (int wi = w0; wi <= w1; wi++) {
                uint64_t mask = lvg__bits[wi];
                lvg__bits[wi] = 0;
                while (mask) {
                    int bit = __builtin_ctzll(mask);
                    mask &= mask - 1;
                    int tx = (wi << 6) + bit;
                    if (tx < dirty_lo || tx > dirty_hi) continue;
                    if (tx > x) {
                        int xa = xbb_min + x, xb = xbb_min + tx;
                        if (xa < cx0) xa = cx0;
                        if (xb > cx1) xb = cx1;
                        if (xb > xa) {
                            int span_alpha = lvg__agg_alpha((int64_t)cover * 512, rule);
                            if (span_alpha) {
                                uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                                if (a) {
                                    uint32_t src = (a << 24) | rgb_base;
                                    lvg_px_blend_over_constant_row(&dst_row[xa], src, xb - xa);
                                }
                            }
                        }
                        x = tx;
                    }
                    int cell_cover = cover_arr[tx];
                    int cell_area  = area_arr[tx];
                    cover += cell_cover;
                    if (cell_area || cell_cover) {
                        int abs_x = xbb_min + tx;
                        int alpha = lvg__agg_alpha(((int64_t)cover * 512) - cell_area, rule);
                        if (alpha && abs_x >= cx0 && abs_x < cx1) {
                            uint32_t a = lvg__scale_alpha(a_full, alpha);
                            if (a) {
                                uint32_t src = (a << 24) | rgb_base;
                                dst_row[abs_x] = lvg_px_blend_over(dst_row[abs_x], src);
                            }
                        }
                        x = tx + 1;
                    }
                    cover_arr[tx] = 0;
                    area_arr[tx] = 0;
                }
            }
            if (x <= dirty_hi) {
                int xa = xbb_min + x, xb = xbb_min + dirty_hi + 1;
                if (xa < cx0) xa = cx0;
                if (xb > cx1) xb = cx1;
                if (xb > xa) {
                    int span_alpha = lvg__agg_alpha((int64_t)cover * 512, rule);
                    if (span_alpha) {
                        uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                        if (a) {
                            uint32_t src = (a << 24) | rgb_base;
                            lvg_px_blend_over_constant_row(&dst_row[xa], src, xb - xa);
                        }
                    }
                }
            }
        } else {
        while (x <= dirty_hi) {
            int cell_cover = cover_arr[x];
            int cell_area  = area_arr[x];
            cover += cell_cover;

            int abs_x = xbb_min + x;
            if (cell_area || cell_cover) {
                /* The gap scan only skips zero pairs. Clear each nonzero
                 * pair as we consume it, before advancing past the cell. */
                cover_arr[x] = area_arr[x] = 0;
                /* Pixel cell with both cover and area: emit as a
                 * cell-style partial-coverage pixel. */
                int alpha = lvg__agg_alpha(((int64_t)cover * 512) - cell_area, rule);
                if (alpha && abs_x >= cx0 && abs_x < cx1) {
                    uint32_t a = lvg__scale_alpha(a_full, alpha);
                    if (a) {
                        uint32_t src = (a << 24) | rgb_base;
                        dst_row[abs_x] = lvg_px_blend_over(
                            dst_row[abs_x], src);
                    }
                }
                x++;
            }
            /* An empty cell (cover and area both 0, e.g. a zero first
             * cell of a walk, or two edges cancelling) falls through to
             * the gap fill below, which paints it with the running cover.
             * Skipping it left a 1-pixel hole when the running cover was
             * non-zero (found by tools/cbmc). */

            /* Find run of empty cells (gap span) until next non-empty.
             * Polygon interiors are dominated by uniform cover spans,
             * so the SIMD path that checks 8 lanes per iteration cuts
             * sweep time substantially at zoom. */
            int j = x;
#if LVG_USE_SSE2
            const __m128i zero128 = _mm_setzero_si128();
            if (j <= dirty_hi && (cover_arr[j] != 0 || area_arr[j] != 0))
                goto lvg__gap_done;
            while (j + 8 <= dirty_hi + 1) {
                __m128i c0 = _mm_loadu_si128((const __m128i *)&cover_arr[j]);
                __m128i c1 = _mm_loadu_si128((const __m128i *)&cover_arr[j + 4]);
                __m128i a0 = _mm_loadu_si128((const __m128i *)&area_arr[j]);
                __m128i a1 = _mm_loadu_si128((const __m128i *)&area_arr[j + 4]);
                __m128i any = _mm_or_si128(_mm_or_si128(c0, c1),
                                            _mm_or_si128(a0, a1));
                __m128i eq0 = _mm_cmpeq_epi32(any, zero128);
                if (_mm_movemask_epi8(eq0) != 0xFFFF) break;
                j += 8;
            }
#endif
            while (j <= dirty_hi && cover_arr[j] == 0 && area_arr[j] == 0)
                j++;
#if LVG_USE_SSE2
lvg__gap_done:
#endif
            if (j > x) {
                int span_alpha = lvg__agg_alpha((int64_t)cover * 512, rule);
                if (span_alpha) {
                    int xa = xbb_min + x;
                    int xb = xbb_min + j;
                    if (xa < cx0) xa = cx0;
                    if (xb > cx1) xb = cx1;
                    if (xb > xa) {
                        uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                        if (a) {
                            uint32_t src = (a << 24) | rgb_base;
                            lvg_px_blend_over_constant_row(&dst_row[xa],
                                                            src, xb - xa);
                        }
                    }
                }
                x = j;
            }
        }

        }

        /* Right-side gap. After the last dirty cell, running cover may
         * still be non-zero — that's the contribution from edges
         * extending right of bbox (whose cells we dropped). Fill the
         * remainder of the row using the final running cover. */
        if (cover != 0) {
            int span_alpha = lvg__agg_alpha((int64_t)cover * 512, rule);
            if (span_alpha) {
                int xa = xbb_min + dirty_hi + 1;
                int xb = cx1;
                if (xa < cx0) xa = cx0;
                if (xb > xa) {
                    uint32_t a = lvg__scale_alpha(a_full, span_alpha);
                    if (a) {
                        uint32_t src = (a << 24) | rgb_base;
                        lvg_px_blend_over_constant_row(&dst_row[xa], src,
                                                        xb - xa);
                    }
                }
            }
        }
        /* Sparse traversal already cleared its bitmap words. */
        if (lvg__track && !used_sparse) {
            int w0 = dirty_lo >> 6, w1 = dirty_hi >> 6;
            for (int wi = w0; wi <= w1; wi++) lvg__bits[wi] = 0;
        }
        lvg__res_wrote = 0;
        dirty_lo = INT_MAX; dirty_hi = INT_MIN;
    }
}

#ifdef __SAFE_C__
/* Nothing is held back: the immediate path draws the same pixels. */
static void lvg__fill_polygon_dense(lvg_canvas_t *cv,
                                     const lvg_pointf_t *LVG_COUNTED(count) pts, int count,
                                     lvg_color_t color,
                                     lvg_fill_rule_t rule)
{
    lvg__fill_polygon_aa(cv, pts, count, color, rule, NULL, 0);
}
static void lvg__flush_polygon_batch(lvg_canvas_t *cv) { (void)cv; }
static void lvg__discard_polygon_batch(void) { }
void lvg_canvas_trim_raster_cache(void) { }
#else
/* Enqueue: build edges, sort, append cmd to the batch. The actual
 * rasterization happens during flush. */
static void lvg__fill_polygon_dense(lvg_canvas_t *cv,
                                     const lvg_pointf_t *LVG_COUNTED(count) pts, int count,
                                     lvg_color_t color,
                                     lvg_fill_rule_t rule)
{
    if (LVG__NO_CANVAS(cv) || !pts || count < 3) return;
    const lvg_rect_t *clip = &cv->_clip;
    int cx0 = clip->x, cy0 = clip->y;
    int cx1 = clip->x + clip->width;
    int cy1 = clip->y + clip->height;
    if (cx1 <= cx0 || cy1 <= cy0) return;

    /* Polygon bbox. */
    float fxmin = pts[0].x, fxmax = pts[0].x;
    float fymin = pts[0].y, fymax = pts[0].y;
    for (int i = 0; i < count; i++) {
        /* Validate before bbox casts and signed edge differences. */
        if (!(fabsf(pts[i].x) < 4194304.f && fabsf(pts[i].y) < 4194304.f)) return;
        if (pts[i].x < fxmin) fxmin = pts[i].x;
        if (pts[i].x > fxmax) fxmax = pts[i].x;
        if (pts[i].y < fymin) fymin = pts[i].y;
        if (pts[i].y > fymax) fymax = pts[i].y;
    }

    int row_min = (int)floorf(fymin);
    int row_max = (int)floorf(fymax) + 1;
    if (row_min < cy0) row_min = cy0;
    if (row_max > cy1) row_max = cy1;
    if (row_max <= row_min) return;

    int xbb_min = (int)floorf(fxmin) - 1;
    int xbb_max = (int)floorf(fxmax) + 2;
    if (xbb_min < cx0) xbb_min = cx0;
    if (xbb_max > cx1) xbb_max = cx1;
    if (xbb_max <= xbb_min) return;

    /* Grow edge arena to hold up to `count` more edges. */
    if (lvg__batch_edge_n + count > lvg__batch_edge_cap) {
        int new_cap = lvg__batch_edge_cap ? lvg__batch_edge_cap : 256;
        while (lvg__batch_edge_n + count > new_cap) new_cap *= 2;
        lvg__dense_edge_t *p = (lvg__dense_edge_t *)realloc(
            lvg__batch_edges, (size_t)new_cap * sizeof(*p));
        if (!p) return;
        lvg__batch_edges = p;
        lvg__batch_edge_cap = new_cap;
    }
    lvg__dense_edge_t *edges = &lvg__batch_edges[lvg__batch_edge_n];

    int n_edges = 0;
    int row_min_sub = row_min << 8;
    int row_max_sub = row_max << 8;
    for (int i = 0; i < count; i++) {
        int j = (i + 1) == count ? 0 : i + 1;
        int x1 = lvg__roundf_to_int(pts[i].x * 256.0f);
        int y1 = lvg__roundf_to_int(pts[i].y * 256.0f);
        int x2 = lvg__roundf_to_int(pts[j].x * 256.0f);
        int y2 = lvg__roundf_to_int(pts[j].y * 256.0f);
        if (y1 == y2) continue;
        lvg__dense_edge_t *e = &edges[n_edges];
        if (y1 < y2) {
            e->ymin_sub = y1; e->ymax_sub = y2;
            e->x_at_ymin = x1; e->dx = x2 - x1;
            e->dy = y2 - y1; e->winding = 1;
        } else {
            e->ymin_sub = y2; e->ymax_sub = y1;
            e->x_at_ymin = x2; e->dx = x1 - x2;
            e->dy = y1 - y2; e->winding = -1;
        }
        if (e->ymax_sub <= row_min_sub) continue;
        if (e->ymin_sub >= row_max_sub) continue;
        e->dx_per_dy = (double)e->dx / (double)e->dy;
        n_edges++;
    }
    if (n_edges == 0) return;

    /* Sort edges by ymin_sub. */
    lvg__sort_edges_ymin(edges, n_edges);

    /* Grow cmd buffer. */
    if (lvg__batch_cmd_n >= lvg__batch_cmd_cap) {
        int new_cap = lvg__batch_cmd_cap ? lvg__batch_cmd_cap * 2 : 64;
        lvg__poly_cmd_t *p = (lvg__poly_cmd_t *)realloc(
            lvg__batch_cmds, (size_t)new_cap * sizeof(*p));
        if (!p) return;
        lvg__batch_cmds = p;
        lvg__batch_cmd_cap = new_cap;
    }

    lvg__poly_cmd_t *cmd = &lvg__batch_cmds[lvg__batch_cmd_n++];
    cmd->edge_offset = lvg__batch_edge_n;
    cmd->edge_count  = n_edges;
    cmd->color       = color;
    cmd->rule        = rule;
    cmd->clip        = *clip;
    cmd->row_min     = row_min;
    cmd->row_max     = row_max;
    cmd->xbb_min     = xbb_min;
    cmd->xbb_max     = xbb_max;
    lvg__batch_edge_n += n_edges;
}

/* =========================================================================
 * Persistent worker pool for parallel strip rasterization.
 *
 * Created lazily on first multi-strip flush; workers spin on a condvar.
 * Per dispatch: main fills shared work descriptor + bumps a generation
 * counter, signals one worker per available strip up to the pool size,
 * then waits on cv_done. Workers claim
 * strips via an atomic counter (work-stealing), each rasterizing every
 * cmd whose y range overlaps that strip into its own per-thread
 * cover/area/active scratch (TLS, persisted across dispatches by the
 * worker thread).
 *
 * Strip outputs are disjoint surface row ranges, so no synchronisation
 * is needed during rasterization itself.
 * ========================================================================= */
#if LVG_HAVE_PTHREADS
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

#define LVG__POOL_MAX 16

typedef struct {
    pthread_t                thread;
    pthread_cond_t           work;
} lvg__pool_worker_t;

static struct {
    pthread_mutex_t          mu;
    int                      participants;
    pthread_cond_t           cv_done;
    int                      n_workers;
    int                      quit;
    uint64_t                 gen_avail;
    int                      n_done;
    /* Shared work descriptor (read-only for workers during a dispatch). */
    lvg_canvas_t            *cv;
    void                   (*strip_fn)(lvg_canvas_t *, const void *,
                                       int, int, lvg__pool_scratch_t *);
    /* Generic row-range job mode (used by image resampling). */
    void                   (*row_fn)(const void *, int, int);
    const void              *job;
    int                      gy_min;
    int                      gy_max;
    int                      strip_h;
    int                      need_width;   /* cap for cover/area          */
    int                      need_edges;   /* cap for active              */
    /* Atomic strip claim counter, reset to 0 each dispatch. */
    atomic_int               next_strip;
    int                      total_strips;
    lvg__pool_worker_t       workers[LVG__POOL_MAX];
} lvg__pool;

/* mu is released during cv_done waits. Keep the descriptor exclusive
 * across that wait, including simultaneous submissions from other canvases. */
static pthread_mutex_t lvg__submit = PTHREAD_MUTEX_INITIALIZER;
static atomic_int lvg__pool_inited;
static pthread_once_t lvg__pool_once_init = PTHREAD_ONCE_INIT;

static void *lvg__pool_worker_main(void *arg)
{
    int wid = (int)(intptr_t)arg;
    /* Per-worker scratch — zero-initialised on thread start, so the grow
     * path sees caps == 0 and reallocs from NULL. Persists across
     * dispatches (and across AA/dense fill modes). */
    lvg__pool_scratch_t scr = {0};
    uint64_t gen_done = 0;

    pthread_mutex_lock(&lvg__pool.mu);
    while (1) {
        while (!lvg__pool.quit && (gen_done == lvg__pool.gen_avail ||
               wid >= lvg__pool.participants))
            pthread_cond_wait(&lvg__pool.workers[wid].work, &lvg__pool.mu);
        if (lvg__pool.quit) break;
        uint64_t my_gen = lvg__pool.gen_avail;
        int need_width = lvg__pool.need_width;
        int need_edges = lvg__pool.need_edges;
        void (*row_fn)(const void *, int, int) = lvg__pool.row_fn;
        pthread_mutex_unlock(&lvg__pool.mu);

        if (!lvg__pool.total_strips) {
            lvg__trim_scratch(&scr, 0);
        } else if (row_fn) {
            /* Generic row-range job: no scratch needed. */
            for (;;) {
                int si = atomic_fetch_add_explicit(&lvg__pool.next_strip, 1,
                                                    memory_order_relaxed);
                if (si >= lvg__pool.total_strips) break;
                int strip_y0 = lvg__pool.gy_min + si * lvg__pool.strip_h;
                int strip_y1 = strip_y0 + lvg__pool.strip_h;
                if (strip_y1 > lvg__pool.gy_max) strip_y1 = lvg__pool.gy_max;
                row_fn(lvg__pool.job, strip_y0, strip_y1);
            }
        } else if (atomic_load_explicit(&lvg__pool.next_strip, memory_order_relaxed) <
                       lvg__pool.total_strips) {
            /* At most one candidate per strip needs scratch. The counter
             * check avoids growing it after faster workers drained the job. */
            lvg__scratch_grow(&scr, need_width, need_edges);

            /* Work-steal strips. A worker without scratch (realloc OOM)
             * claims nothing; one that claims keeps claiming until the
             * strips run out, so either every strip is drawn or, if no
             * worker had scratch, none was claimed and lvg__pool_dispatch
             * returns 0 for the caller's serial fallback. */
            if (scr.cover && scr.area && scr.active) {
                for (;;) {
                    int si = atomic_fetch_add_explicit(&lvg__pool.next_strip, 1,
                                                        memory_order_relaxed);
                    if (si >= lvg__pool.total_strips) break;
                    int strip_y0 = lvg__pool.gy_min + si * lvg__pool.strip_h;
                    int strip_y1 = strip_y0 + lvg__pool.strip_h;
                    if (strip_y1 > lvg__pool.gy_max) strip_y1 = lvg__pool.gy_max;
                    lvg__pool.strip_fn(lvg__pool.cv, lvg__pool.job,
                                       strip_y0, strip_y1, &scr);
                }
            }
            lvg__trim_scratch(&scr, LVG__RASTER_CACHE_BYTES);
        }

        gen_done = my_gen;
        pthread_mutex_lock(&lvg__pool.mu);
        lvg__pool.n_done++;
        if (lvg__pool.n_done == lvg__pool.participants)
            pthread_cond_signal(&lvg__pool.cv_done);
    }
    pthread_mutex_unlock(&lvg__pool.mu);

    lvg__trim_scratch(&scr, 0);
    return NULL;
}

static void lvg__pool_init(void)
{
    int hw = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (hw < 1) hw = 1;
    if (hw > LVG__POOL_MAX) hw = LVG__POOL_MAX;
    /* Override via env for benchmarking. */
    const char *env = getenv("LVG_RASTER_THREADS");
    if (env) {
        int v = atoi(env);
        if (v >= 1 && v <= LVG__POOL_MAX) hw = v;
    }
    pthread_mutex_init(&lvg__pool.mu, NULL);
    pthread_cond_init(&lvg__pool.cv_done, NULL);
    lvg__pool.gen_avail = 0;
    lvg__pool.n_done = 0;
    lvg__pool.quit = 0;
    atomic_init(&lvg__pool.next_strip, 0);
    int created = 0;
    for (int i = 0; hw > 1 && i < hw; i++) {
        if (pthread_cond_init(&lvg__pool.workers[i].work, NULL)) break;
        if (pthread_create(&lvg__pool.workers[i].thread, NULL,
                           lvg__pool_worker_main, (void *)(intptr_t)i) != 0) {
            pthread_cond_destroy(&lvg__pool.workers[i].work);
            break;
        }
        created++;
    }
    /* Only live workers may participate in a dispatch. */
    lvg__pool.n_workers = created;
    lvg__pool_inited = 1;
}

static void lvg__pool_ensure(void)
{
    pthread_once(&lvg__pool_once_init, lvg__pool_init);
}

/* Both locks held. Zero is a maintenance request to every live worker. */
static void lvg__run_pool(int strips)
{
    int n = lvg__pool.n_workers;
    if (strips && strips < n) n = strips;
    lvg__pool.total_strips = strips;
    lvg__pool.participants = n;
    atomic_store_explicit(&lvg__pool.next_strip, 0, memory_order_relaxed);
    lvg__pool.n_done = 0;
    lvg__pool.gen_avail++;
    for (int i = 0; i < n; ++i)
        pthread_cond_signal(&lvg__pool.workers[i].work);
    while (lvg__pool.n_done < n)
        pthread_cond_wait(&lvg__pool.cv_done, &lvg__pool.mu);
}

/* Returns 1 if the dispatch ran (workers handled the strips), 0 if the
 * caller should fall back to serial. */
static int lvg__pool_dispatch(lvg_canvas_t *cv,
                               void (*strip_fn)(lvg_canvas_t *, const void *,
                                                int, int, lvg__pool_scratch_t *),
                               const void *job,
                               int gy_min, int gy_max, int strip_h,
                               int need_width, int need_edges,
                               int total_strips)
{
    lvg__pool_ensure();
    if (!lvg__pool_inited || lvg__pool.n_workers <= 1) return 0;

    pthread_mutex_lock(&lvg__submit);
    pthread_mutex_lock(&lvg__pool.mu);
    lvg__pool.cv = cv;
    lvg__pool.strip_fn = strip_fn;
    lvg__pool.row_fn = NULL;
    lvg__pool.job = job;
    lvg__pool.gy_min = gy_min;
    lvg__pool.gy_max = gy_max;
    lvg__pool.strip_h = strip_h;
    lvg__pool.need_width = need_width;
    lvg__pool.need_edges = need_edges;
    lvg__run_pool(total_strips);
    /* No strip claimed: every worker lacked scratch (OOM) and nothing was
     * drawn. Report it so the caller rasterizes serially instead of
     * silently dropping the fill. (Any claim means all strips were drawn.) */
    int claimed = atomic_load_explicit(&lvg__pool.next_strip, memory_order_relaxed);
    pthread_mutex_unlock(&lvg__pool.mu);
    pthread_mutex_unlock(&lvg__submit);
    return claimed > 0;
}

/* Parallel-for over a row range.  The callback must write only rows
 * [y0, y1) and treat the job as read-only.  Returns 0 when the caller
 * should run the range serially (no pool / single CPU). */
static int lvg__pool_dispatch_rows(void (*row_fn)(const void *, int, int),
                                    const void *job,
                                    int y0, int y1, int strip_h)
{
    if (!row_fn || y1 <= y0 || strip_h <= 0) return 0;
    lvg__pool_ensure();
    if (!lvg__pool_inited || lvg__pool.n_workers <= 1) return 0;

    int total = (y1 - y0 + strip_h - 1) / strip_h;
    if (total <= 1) return 0;

    pthread_mutex_lock(&lvg__submit);
    pthread_mutex_lock(&lvg__pool.mu);
    lvg__pool.cv = NULL;
    lvg__pool.strip_fn = NULL;
    lvg__pool.row_fn = row_fn;
    lvg__pool.job = job;
    lvg__pool.gy_min = y0;
    lvg__pool.gy_max = y1;
    lvg__pool.strip_h = strip_h;
    lvg__pool.need_width = 0;
    lvg__pool.need_edges = 0;
    lvg__run_pool(total);
    pthread_mutex_unlock(&lvg__pool.mu);
    pthread_mutex_unlock(&lvg__submit);
    return 1;
}
#endif /* LVG_HAVE_PTHREADS */

void lvg_canvas_release_thread_cache(void)
{
    lvg__trim_scratch(&lvg__serial_scratch, 0);
    lvg__trim_batch(0);
}

void lvg_canvas_trim_raster_cache(void)
{
    lvg__trim_scratch(&lvg__serial_scratch, 0);
    lvg__trim_batch(0);
#if LVG_HAVE_PTHREADS
    if (!lvg__pool_inited || lvg__pool.n_workers <= 1) return;
    pthread_mutex_lock(&lvg__submit);
    pthread_mutex_lock(&lvg__pool.mu);
    lvg__run_pool(0);
    pthread_mutex_unlock(&lvg__pool.mu);
    pthread_mutex_unlock(&lvg__submit);
#endif
}

/* Dense (AGG-style) strip job + rasterizer: rasterize every batched cmd
 * whose y range overlaps [strip_y0, strip_y1). Workers and the serial
 * fallback share this. */
typedef struct {
    lvg__poly_cmd_t         *cmds;
    int                      n_cmds;
    const lvg__dense_edge_t *edges;
} lvg__dense_job_t;

static void lvg__dense_strip_all(lvg_canvas_t *cv, const void *vjob,
                                 int strip_y0, int strip_y1,
                                 lvg__pool_scratch_t *scr)
{
    const lvg__dense_job_t *job = (const lvg__dense_job_t *)vjob;
    for (int i = 0; i < job->n_cmds; i++) {
        const lvg__poly_cmd_t *c = &job->cmds[i];
        if (c->row_max <= strip_y0) continue;
        if (c->row_min >= strip_y1) continue;
        lvg__rasterize_cmd_strip(cv, c, job->edges,
                                 strip_y0, strip_y1,
                                 scr->cover, scr->area, scr->active, &scr->resolver);
    }
}

/* Strip-based flush: walk the canvas in 64-row horizontal strips; for
 * each strip rasterize every cmd whose y range overlaps. The shared
 * cover/area buffers stay hot in L1 across all cmds in the strip, and
 * the surface strip stays hot in L2. */
static void lvg__flush_polygon_batch(lvg_canvas_t *cv)
{
    if (LVG__NO_CANVAS(cv)) return;
    if (lvg__batch_cmd_n == 0) {
        lvg__trim_batch(LVG__BATCH_CACHE_BYTES);
        return;
    }

    int n_cmds = lvg__batch_cmd_n;
    lvg__poly_cmd_t *cmds = lvg__batch_cmds;

    /* Global y range (for strip iteration) and max bbox_w (for buffer
     * sizing — we share cover/area across cmds). */
    int gy_min = INT_MAX, gy_max = INT_MIN;
    int max_bbox_w = 0;
    int max_edges = 0;
    for (int i = 0; i < n_cmds; i++) {
        const lvg__poly_cmd_t *c = &cmds[i];
        if (c->row_min < gy_min) gy_min = c->row_min;
        if (c->row_max > gy_max) gy_max = c->row_max;
        int bw = c->xbb_max - c->xbb_min;
        if (bw > max_bbox_w) max_bbox_w = bw;
        if (c->edge_count > max_edges) max_edges = c->edge_count;
    }
    if (gy_max <= gy_min || max_bbox_w == 0) {
        lvg__discard_polygon_batch();
        return;
    }

    /* STRIP_H trades per-cmd-per-strip overhead (smaller strips: more
     * AET re-builds for cmds spanning multiple strips) against cache
     * pressure (larger: exceeds L2). 64 rows works well in parallel:
     * gives enough strips to feed N workers, surface strip stays in
     * L2, and cmds that span multiple strips re-build AET cheaply. */
    const int STRIP_H = 64;
    lvg__dense_job_t job = { cmds, n_cmds, lvg__batch_edges };
#if LVG_HAVE_PTHREADS
    int total_strips = (gy_max - gy_min + STRIP_H - 1) / STRIP_H;
#endif

#if LVG_HAVE_PTHREADS
    /* Parallel dispatch via the persistent worker pool — work-stealing
     * over strips. Strip outputs are disjoint surface row ranges, so
     * no cross-thread synchronisation is needed during rasterization. */
    if (total_strips >= 2 && lvg__pool_dispatch(cv, lvg__dense_strip_all,
                                                 &job,
                                                 gy_min, gy_max, STRIP_H,
                                                 max_bbox_w, max_edges,
                                                 total_strips)) {
        lvg__discard_polygon_batch();
        return;
    }
#endif

    /* Grow shared cover/area/active scratch to hold max_bbox_w / max_edges;
     * tail is zeroed on growth. The sweep clearing each cell keeps the
     * live prefix zero between cmds. */
    lvg__pool_scratch_t *scr = &lvg__serial_scratch;
    lvg__scratch_grow(scr, max_bbox_w, max_edges);
    if (!scr->cover || !scr->area || !scr->active) {
        lvg__trim_scratch(scr, LVG__RASTER_CACHE_BYTES);
        lvg__discard_polygon_batch();
        return;
    }

    /* Serial fallback. */
    for (int strip_y0 = gy_min; strip_y0 < gy_max; strip_y0 += STRIP_H) {
        int strip_y1 = strip_y0 + STRIP_H;
        if (strip_y1 > gy_max) strip_y1 = gy_max;
        lvg__dense_strip_all(cv, &job, strip_y0, strip_y1, scr);
    }

    lvg__trim_scratch(scr, LVG__RASTER_CACHE_BYTES);
    lvg__discard_polygon_batch();
}
#endif /* !__SAFE_C__ */


void lvg_canvas_draw_line_aa(lvg_canvas_t *canvas,
                               float x0, float y0, float x1, float y1,
                               lvg_color_t color)
{
    LVG_DISPATCH(draw_line_aa, x0, y0, x1, y1, color);
    if (LVG__NO_CANVAS(canvas)) return;

    float dx = x1 - x0;
    float dy = y1 - y0;
    int steep = fabsf(dy) > fabsf(dx);

    if (steep) {
        float t;
        t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
    }
    if (x0 > x1) {
        float t;
        t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }

    dx = x1 - x0;
    dy = y1 - y0;
    float gradient = (dx == 0.0f) ? 1.0f : dy / dx;

    /* First endpoint */
    float xend = roundf(x0);
    float yend = y0 + gradient * (xend - x0);
    float xgap = lvg__rfpart(x0 + 0.5f);
    int xpxl1 = (int)xend;
    int ypxl1 = (int)floorf(yend);

    if (steep) {
        lvg__aa_pixel(canvas, ypxl1,     xpxl1, color, lvg__rfpart(yend) * xgap);
        lvg__aa_pixel(canvas, ypxl1 + 1, xpxl1, color, lvg__fpart(yend) * xgap);
    } else {
        lvg__aa_pixel(canvas, xpxl1, ypxl1,     color, lvg__rfpart(yend) * xgap);
        lvg__aa_pixel(canvas, xpxl1, ypxl1 + 1, color, lvg__fpart(yend) * xgap);
    }

    float intery = yend + gradient;

    /* Second endpoint */
    xend = roundf(x1);
    yend = y1 + gradient * (xend - x1);
    xgap = lvg__fpart(x1 + 0.5f);
    int xpxl2 = (int)xend;
    int ypxl2 = (int)floorf(yend);

    if (steep) {
        lvg__aa_pixel(canvas, ypxl2,     xpxl2, color, lvg__rfpart(yend) * xgap);
        lvg__aa_pixel(canvas, ypxl2 + 1, xpxl2, color, lvg__fpart(yend) * xgap);
    } else {
        lvg__aa_pixel(canvas, xpxl2, ypxl2,     color, lvg__rfpart(yend) * xgap);
        lvg__aa_pixel(canvas, xpxl2, ypxl2 + 1, color, lvg__fpart(yend) * xgap);
    }

    /* Main loop */
    for (int x = xpxl1 + 1; x < xpxl2; x++) {
        int iy = (int)floorf(intery);
        float frac = lvg__fpart(intery);
        if (steep) {
            lvg__aa_pixel(canvas, iy,     x, color, 1.0f - frac);
            lvg__aa_pixel(canvas, iy + 1, x, color, frac);
        } else {
            lvg__aa_pixel(canvas, x, iy,     color, 1.0f - frac);
            lvg__aa_pixel(canvas, x, iy + 1, color, frac);
        }
        intery += gradient;
    }
}

void lvg_canvas_draw_polyline_aa(lvg_canvas_t *canvas,
                                   const float *LVG_COUNTED(point_count * 2) xy_pairs, int point_count,
                                   lvg_color_t color)
{
    if (!xy_pairs || point_count < 2) return;
    for (int i = 0; i < point_count - 1; i++) {
        lvg_canvas_draw_line_aa(canvas,
                                 xy_pairs[i * 2], xy_pairs[i * 2 + 1],
                                 xy_pairs[(i + 1) * 2], xy_pairs[(i + 1) * 2 + 1],
                                 color);
    }
}

/* -------------------------------------------------------------------------
 * Float-coordinate thick polyline (constant pixel width)
 * ------------------------------------------------------------------------- */

/*
 * For each pair of consecutive segments, compute the miter offset at the join.
 * The polyline is expanded into a quad strip and filled with triangles.
 * This gives constant pixel width regardless of world-to-screen zoom.
 */

static void lvg__thick_segment(lvg_canvas_t *canvas,
                                float x0, float y0, float x1, float y1,
                                float nx0, float ny0, float nx1, float ny1,
                                lvg_color_t color)
{
    /* Quad: (x0±n0, y0±n0) to (x1±n1, y1±n1) */
    int ax = lvg__round_half_up(x0 + nx0), ay = lvg__round_half_up(y0 + ny0);
    int bx = lvg__round_half_up(x1 + nx1), by = lvg__round_half_up(y1 + ny1);
    int cx = lvg__round_half_up(x1 - nx1), cy = lvg__round_half_up(y1 - ny1);
    int dx = lvg__round_half_up(x0 - nx0), dy = lvg__round_half_up(y0 - ny0);

    lvg_canvas_fill_triangle(canvas, ax, ay, bx, by, cx, cy, color);
    lvg_canvas_fill_triangle(canvas, ax, ay, cx, cy, dx, dy, color);
}

/* nx, ny: scratch for the normal at each vertex. */
static void lvg__thick_polyline(lvg_canvas_t *canvas,
                                const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                lvg_color_t color, float width, float half_w, bool closed,
                                float *LVG_COUNTED(count) nx, float *LVG_COUNTED(count) ny)
{
    /* Maximum miter length (prevent spikes at sharp angles) */
    float miter_limit = width * 2.0f;

    for (int i = 0; i < count; i++) {
        /* Compute tangent directions of adjacent segments */
        int prev_i, next_i;
        if (closed) {
            prev_i = (i - 1 + count) % count;
            next_i = (i + 1) % count;
        } else {
            prev_i = i > 0 ? i - 1 : i;
            next_i = i < count - 1 ? i + 1 : i;
        }

        float dx1 = points[i].x - points[prev_i].x;
        float dy1 = points[i].y - points[prev_i].y;
        float dx2 = points[next_i].x - points[i].x;
        float dy2 = points[next_i].y - points[i].y;

        float len1 = sqrtf(dx1 * dx1 + dy1 * dy1);
        float len2 = sqrtf(dx2 * dx2 + dy2 * dy2);

        /* Normals perpendicular to each segment (rotate 90 degrees) */
        float n1x = 0, n1y = 0, n2x = 0, n2y = 0;
        if (len1 > 0.0001f) { n1x = -dy1 / len1; n1y = dx1 / len1; }
        if (len2 > 0.0001f) { n2x = -dy2 / len2; n2y = dx2 / len2; }

        /* Average normal for miter join */
        float mnx, mny;
        if (i == prev_i || len1 < 0.0001f) {
            mnx = n2x; mny = n2y;
        } else if (i == next_i || len2 < 0.0001f) {
            mnx = n1x; mny = n1y;
        } else {
            mnx = (n1x + n2x) * 0.5f;
            mny = (n1y + n2y) * 0.5f;
            float ml = sqrtf(mnx * mnx + mny * mny);
            if (ml > 0.0001f) {
                /* Scale to produce correct width at the miter */
                float dot = mnx * n1x + mny * n1y;
                if (dot > 0.0001f) {
                    float scale = 1.0f / dot;
                    /* Clamp miter */
                    if (scale * ml * half_w > miter_limit) {
                        mnx = n1x; mny = n1y;
                    } else {
                        mnx *= scale;
                        mny *= scale;
                    }
                }
            } else {
                mnx = n1x; mny = n1y;
            }
        }

        nx[i] = mnx * half_w;
        ny[i] = mny * half_w;
    }

    /* Draw segments as quad strips */
    int seg_count = closed ? count : count - 1;
    for (int i = 0; i < seg_count; i++) {
        int j = (i + 1) % count;
        lvg__thick_segment(canvas,
                           points[i].x, points[i].y,
                           points[j].x, points[j].y,
                           nx[i], ny[i], nx[j], ny[j],
                           color);
    }
}

void lvg_canvas_draw_thick_polyline(lvg_canvas_t *canvas,
                                      const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                      lvg_color_t color, float width,
                                      bool closed)
{
    LVG_DISPATCH(draw_thick_polyline, points, count, color, width, closed);
    if (LVG__NO_CANVAS(canvas) || !points || count < 2) return;
    if (width < 0.5f) width = 0.5f;
    float half_w = width * 0.5f;


    /* Per-vertex normals. Stack-allocate for the common small case; spill
     * to the heap for long subpaths (a complex SVG <path> can flatten to
     * thousands of points after Bézier subdivision, especially when
     * zoomed in — silently truncating creates broken-stroke artifacts). */
    enum { LVG__POLYLINE_STACK = 512 };
    if (count > LVG__POLYLINE_STACK) {
        float *LVG_OWNED LVG_NULLABLE heap = calloc((size_t)count * 2, sizeof(float));
        if (!heap) return; /* never draw a truncated (wrongly closed) stroke */
        lvg__thick_polyline(canvas, points, count, color, width, half_w, closed,
                            heap, &heap[count]);
        free(heap);
    } else {
        float nx[LVG__POLYLINE_STACK], ny[LVG__POLYLINE_STACK];
        lvg__thick_polyline(canvas, points, count, color, width, half_w, closed, nx, ny);
    }
}

/* -------------------------------------------------------------------------
 * Arrow heads
 * ------------------------------------------------------------------------- */

static void lvg__draw_arrowhead(lvg_canvas_t *canvas,
                                 int tip_x, int tip_y,
                                 float dx, float dy, float len,
                                 lvg_color_t color, int stroke_width,
                                 lvg_arrow_style_t style, int size)
{
    if (style == LVG_ARROW_NONE || len < 0.5f) return;
    float ux = dx / len;
    float uy = dy / len;
    /* Perpendicular */
    float px = -uy;
    float py =  ux;

    float half = (float)size * 0.4f;

    if (style == LVG_ARROW_FILLED) {
        int bx = tip_x - (int)(ux * size);
        int by = tip_y - (int)(uy * size);
        int lx = bx + (int)(px * half);
        int ly = by + (int)(py * half);
        int rx = bx - (int)(px * half);
        int ry = by - (int)(py * half);
        lvg_canvas_fill_triangle(canvas, tip_x, tip_y, lx, ly, rx, ry, color);
    } else if (style == LVG_ARROW_OPEN) {
        int lx = tip_x - (int)(ux * size) + (int)(px * half);
        int ly = tip_y - (int)(uy * size) + (int)(py * half);
        int rx = tip_x - (int)(ux * size) - (int)(px * half);
        int ry = tip_y - (int)(uy * size) - (int)(py * half);
        lvg_canvas_draw_line(canvas, lx, ly, tip_x, tip_y, color, stroke_width);
        lvg_canvas_draw_line(canvas, rx, ry, tip_x, tip_y, color, stroke_width);
    } else if (style == LVG_ARROW_DIAMOND) {
        int fwd  = size / 2;
        int back = size / 2;
        int mx  = tip_x - (int)(ux * fwd);
        int my  = tip_y - (int)(uy * fwd);
        int far_x = tip_x - (int)(ux * (fwd + back));
        int far_y = tip_y - (int)(uy * (fwd + back));
        int lx = mx + (int)(px * half);
        int ly = my + (int)(py * half);
        int rx = mx - (int)(px * half);
        int ry = my - (int)(py * half);
        lvg_canvas_fill_triangle(canvas, tip_x, tip_y, lx, ly, rx, ry, color);
        lvg_canvas_fill_triangle(canvas, far_x, far_y, lx, ly, rx, ry, color);
    }
}

void lvg_canvas_draw_arrow(lvg_canvas_t *canvas,
                             int x0, int y0, int x1, int y1,
                             lvg_color_t color, int stroke_width,
                             lvg_arrow_style_t head_style,
                             lvg_arrow_style_t tail_style,
                             int head_size)
{
    LVG_DISPATCH(draw_arrow, x0, y0, x1, y1, color, stroke_width,
                 head_style, tail_style, head_size);
    if (LVG__NO_CANVAS(canvas)) return;
    if (head_size <= 0) head_size = 10;

    float dx = (float)(x1 - x0);
    float dy = (float)(y1 - y0);
    float len = sqrtf(dx * dx + dy * dy);

    /* Draw shaft */
    lvg_canvas_draw_line(canvas, x0, y0, x1, y1, color, stroke_width);

    /* Head at (x1, y1): direction is (dx, dy) */
    lvg__draw_arrowhead(canvas, x1, y1, dx, dy, len,
                         color, stroke_width, head_style, head_size);

    /* Tail at (x0, y0): direction is (-dx, -dy) */
    lvg__draw_arrowhead(canvas, x0, y0, -dx, -dy, len,
                         color, stroke_width, tail_style, head_size);
}

/* -------------------------------------------------------------------------
 * Pattern / hatch fill
 * ------------------------------------------------------------------------- */

void lvg_canvas_fill_rect_hatched(lvg_canvas_t *canvas,
                                    int x, int y, int w, int h,
                                    lvg_color_t bg_color,
                                    lvg_color_t fg_color,
                                    lvg_hatch_style_t style,
                                    int spacing, int line_width)
{
    LVG_DISPATCH(fill_rect_hatched, x, y, w, h, bg_color, fg_color,
                 style, spacing, line_width);
    if (LVG__NO_CANVAS(canvas) || w <= 0 || h <= 0) return;
    if (spacing < 2) spacing = 6;
    if (line_width < 1) line_width = 1;

    /* Background fill */
    if (LVG_COLOR_A(bg_color) > 0)
        lvg_canvas_fill_rect(canvas, x, y, w, h, bg_color);

    /* Save clip */
    lvg_rect_t saved_clip = canvas->_clip;
    lvg_rect_t hatch_clip = lvg_rect_make(x, y, w, h);
    hatch_clip = lvg_rect_intersect(&hatch_clip, &saved_clip);
    lvg_canvas_set_clip(canvas, &hatch_clip);

    switch (style) {
    case LVG_HATCH_HORIZONTAL:
        for (int hy = y; hy < y + h; hy += spacing)
            lvg_canvas_fill_rect(canvas, x, hy, w, line_width, fg_color);
        break;

    case LVG_HATCH_VERTICAL:
        for (int hx = x; hx < x + w; hx += spacing)
            lvg_canvas_fill_rect(canvas, hx, y, line_width, h, fg_color);
        break;

    case LVG_HATCH_FORWARD_DIAG: /* / */
        for (int d = -(h); d < w + h; d += spacing)
            lvg_canvas_draw_line(canvas, x + d, y + h, x + d + h, y,
                                  fg_color, line_width);
        break;

    case LVG_HATCH_BACK_DIAG: /* \ */
        for (int d = -(h); d < w + h; d += spacing)
            lvg_canvas_draw_line(canvas, x + d, y, x + d + h, y + h,
                                  fg_color, line_width);
        break;

    case LVG_HATCH_CROSS:
        for (int hy = y; hy < y + h; hy += spacing)
            lvg_canvas_fill_rect(canvas, x, hy, w, line_width, fg_color);
        for (int hx = x; hx < x + w; hx += spacing)
            lvg_canvas_fill_rect(canvas, hx, y, line_width, h, fg_color);
        break;

    case LVG_HATCH_DIAG_CROSS:
        for (int d = -(h); d < w + h; d += spacing) {
            lvg_canvas_draw_line(canvas, x + d, y + h, x + d + h, y,
                                  fg_color, line_width);
            lvg_canvas_draw_line(canvas, x + d, y, x + d + h, y + h,
                                  fg_color, line_width);
        }
        break;
    }

    /* Restore clip — must go through lvg_canvas_set_clip so that pluggable
     * backends (blend2d, thorvg, …) get the notification. A direct struct
     * write would leave the backend's private clip stuck on hatch_clip. */
    lvg_canvas_set_clip(canvas, &saved_clip);
}

void lvg_canvas_fill_polygon_hatched(lvg_canvas_t *canvas,
                                       const lvg_point_t *LVG_COUNTED(count) points, int count,
                                       lvg_color_t bg_color,
                                       lvg_color_t fg_color,
                                       lvg_hatch_style_t style,
                                       int spacing, int line_width)
{
    if (LVG__NO_CANVAS(canvas) || !points || count < 3) return;

    /* Fill background polygon */
    if (LVG_COLOR_A(bg_color) > 0)
        lvg_canvas_fill_polygon(canvas, points, count, bg_color);

    /* Find bounding box */
    int xmin = points[0].x, xmax = points[0].x;
    int ymin = points[0].y, ymax = points[0].y;
    for (int i = 1; i < count; i++) {
        if (points[i].x < xmin) xmin = points[i].x;
        if (points[i].x > xmax) xmax = points[i].x;
        if (points[i].y < ymin) ymin = points[i].y;
        if (points[i].y > ymax) ymax = points[i].y;
    }

    /*
     * For each hatch line, clip it against the polygon edges using scanline
     * intersection.  For simplicity, draw the hatch as rect then re-fill the
     * polygon to mask the outside.  A proper implementation would clip each
     * hatch line against polygon edges.
     *
     * Since we have the polygon fill, we use a stencil approach:
     * 1. Draw hatch in the bounding box
     * 2. Clear outside with transparent (not possible with blending)
     *
     * Instead, we scanline-clip each hatch line row-by-row against the polygon.
     */
    if (spacing < 2) spacing = 6;
    if (line_width < 1) line_width = 1;

    /* Helper: for a given y, find x-intersections with polygon and fill
       only inside those spans. We reuse the polygon scanline intersection. */
    for (int y = ymin; y <= ymax; y++) {
        /* Collect x-intersections */
        int xs[64];
        int nx = 0;
        for (int i = 0; i < count && nx < 64; i++) {
            int j = (i + 1) % count;
            int yi = points[i].y, yj = points[j].y;
            if (yi == yj) continue;
            int y_lo = yi < yj ? yi : yj;
            int y_hi = yi > yj ? yi : yj;
            if (y < y_lo || y >= y_hi) continue;
            int xi = points[i].x, xj = points[j].x;
            xs[nx++] = xi + (xj - xi) * (y - yi) / (yj - yi);
        }
        /* Sort */
        for (int i = 0; i < nx - 1; i++)
            for (int j = i + 1; j < nx; j++)
                if (xs[i] > xs[j]) { int t = xs[i]; xs[i] = xs[j]; xs[j] = t; }

        /* Check if this row has a hatch line */
        int should_draw = 0;
        switch (style) {
        case LVG_HATCH_HORIZONTAL:
            should_draw = ((y - ymin) % spacing) < line_width;
            break;
        case LVG_HATCH_VERTICAL:
            /* Handled per-pixel below */
            should_draw = 1;
            break;
        case LVG_HATCH_CROSS:
            should_draw = 1;
            break;
        default:
            should_draw = 1;
            break;
        }

        if (!should_draw) continue;

        /* Draw inside polygon spans */
        for (int s = 0; s + 1 < nx; s += 2) {
            int x_start = xs[s];
            int x_end   = xs[s + 1];

            switch (style) {
            case LVG_HATCH_HORIZONTAL:
                lvg_canvas_fill_rect(canvas, x_start, y,
                                      x_end - x_start + 1, 1, fg_color);
                break;
            case LVG_HATCH_VERTICAL:
                for (int hx = x_start; hx <= x_end; hx++) {
                    if (((hx - xmin) % spacing) < line_width)
                        lvg__set_pixel(canvas, hx, y, fg_color);
                }
                break;
            case LVG_HATCH_CROSS:
                for (int hx = x_start; hx <= x_end; hx++) {
                    int is_h = ((y - ymin) % spacing) < line_width;
                    int is_v = ((hx - xmin) % spacing) < line_width;
                    if (is_h || is_v)
                        lvg__set_pixel(canvas, hx, y, fg_color);
                }
                break;
            case LVG_HATCH_FORWARD_DIAG:
                for (int hx = x_start; hx <= x_end; hx++) {
                    if ((((hx - xmin) + (y - ymin)) % spacing) < line_width)
                        lvg__set_pixel(canvas, hx, y, fg_color);
                }
                break;
            case LVG_HATCH_BACK_DIAG:
                for (int hx = x_start; hx <= x_end; hx++) {
                    if ((((hx - xmin) - (y - ymin) + spacing * 1000) % spacing) < line_width)
                        lvg__set_pixel(canvas, hx, y, fg_color);
                }
                break;
            case LVG_HATCH_DIAG_CROSS:
                for (int hx = x_start; hx <= x_end; hx++) {
                    int d1 = ((hx - xmin) + (y - ymin)) % spacing;
                    int d2 = ((hx - xmin) - (y - ymin) + spacing * 1000) % spacing;
                    if (d1 < line_width || d2 < line_width)
                        lvg__set_pixel(canvas, hx, y, fg_color);
                }
                break;
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * Blit / composite
 * ------------------------------------------------------------------------- */

/* Clip both source and destination while preserving the requested mapping.
 * Wide intermediates also make extreme caller coordinates harmless. */
static bool lvg__copy_region(const lvg_canvas_t *canvas, int dx, int dy,
                             const lvg_surface_view_t *src,
                             const lvg_rect_t *LVG_NULLABLE region,
                             int *sx, int *sy, int *x, int *y, int *w, int *h)
{
    if (LVG__NO_CANVAS(canvas) || !canvas->pixels || !lvg_surface_view_valid(src))
        return false;
    int64_t rx = region ? region->x : 0, ry = region ? region->y : 0;
    int64_t rw = region ? region->width : src->width;
    int64_t rh = region ? region->height : src->height;
    if (rw <= 0 || rh <= 0) return false;
    int64_t left = 0, top = 0, right = rw, bottom = rh;
#define COPY_MAX(a, b) do { if ((a) < (b)) (a) = (b); } while (0)
#define COPY_MIN(a, b) do { if ((a) > (b)) (a) = (b); } while (0)
    COPY_MAX(left, -rx); COPY_MAX(top, -ry);
    COPY_MIN(right, (int64_t)src->width - rx);
    COPY_MIN(bottom, (int64_t)src->height - ry);
    COPY_MAX(left, -(int64_t)dx); COPY_MAX(top, -(int64_t)dy);
    COPY_MIN(right, (int64_t)canvas->width - dx);
    COPY_MIN(bottom, (int64_t)canvas->height - dy);
    COPY_MAX(left, (int64_t)canvas->_clip.x - dx);
    COPY_MAX(top, (int64_t)canvas->_clip.y - dy);
    COPY_MIN(right, (int64_t)canvas->_clip.x + canvas->_clip.width - dx);
    COPY_MIN(bottom, (int64_t)canvas->_clip.y + canvas->_clip.height - dy);
#undef COPY_MAX
#undef COPY_MIN
    if (left >= right || top >= bottom) return false;
    *sx = (int)(rx + left); *sy = (int)(ry + top);
    *x = (int)(dx + left); *y = (int)(dy + top);
    *w = (int)(right - left); *h = (int)(bottom - top);
    return true;
}

void lvg_canvas_blit(lvg_canvas_t *canvas, int dst_x, int dst_y,
                      const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect)
{
    if (LVG__NO_CANVAS(canvas)) return;
    LVG_PREPARE_SOFTWARE(canvas);
    int sx, sy, cx0, cy0, copy_w, copy_h;
    if (!lvg__copy_region(canvas, dst_x, dst_y, src, src_rect,
                          &sx, &sy, &cx0, &cy0, &copy_w, &copy_h)) return;

    const uint32_t *src_px = src->pixels;
    uint32_t *dst_px = canvas->pixels;
    if (!src_px || !dst_px) return;
    if (src_px != dst_px || src->stride != canvas->stride) {
        /* Distinct surfaces: copy whole rows via libc (vectorised memcpy). */
        size_t row_bytes = (size_t)copy_w * sizeof(uint32_t);
        for (int row = 0; row < copy_h; row++) {
            const uint32_t *s = &src_px[(size_t)(sy + row) * src->stride + sx];
            uint32_t       *d = &dst_px[(size_t)(cy0 + row) * canvas->stride + cx0];
            memcpy(d, s, row_bytes);
        }
    } else {
        /* memmove semantics for overlapping rows and columns. */
        for (int i = 0; i < copy_h; i++) {
            int row = cy0 > sy ? copy_h - 1 - i : i;
            const uint32_t *s = &src_px[(size_t)(sy + row) * src->stride + sx];
            uint32_t *d = &dst_px[(size_t)(cy0 + row) * canvas->stride + cx0];
            memmove(d, s, (size_t)copy_w * sizeof(uint32_t));
        }
    }
}

void lvg_canvas_blend(lvg_canvas_t *canvas, int dst_x, int dst_y,
                       const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect)
{
    if (LVG__NO_CANVAS(canvas)) return;
    LVG_PREPARE_SOFTWARE(canvas);
    int sx, sy, cx0, cy0, copy_w, copy_h;
    if (!lvg__copy_region(canvas, dst_x, dst_y, src, src_rect,
                          &sx, &sy, &cx0, &cy0, &copy_w, &copy_h)) return;

    const uint32_t *src_px = src->pixels;
    uint32_t *dst_px = canvas->pixels;
    if (!src_px || !dst_px) return;
    for (int row = 0; row < copy_h; row++) {
        const uint32_t *sp = &src_px[(size_t)(sy + row) * src->stride + sx];
        uint32_t       *dp = &dst_px[(size_t)(cy0 + row) * canvas->stride + cx0];
        int col = 0;
#if LVG_USE_NEON && defined(__aarch64__)
        col = lvg_px_neon_blend_row(dp, sp, copy_w);
        dp += col; sp += col;
#endif
        for (int k = 0; col < copy_w; col++, k++)
            dp[k] = lvg_px_blend_over(dp[k], sp[k]);
    }
}

void lvg_canvas_blend_mask8(lvg_canvas_t *canvas, int dst_x, int dst_y,
                            const uint8_t *LVG_COUNTED(mask_size) mask, size_t mask_size,
                            int mask_w, int mask_h, int mask_stride,
                            lvg_color_t colour)
{
    if (LVG__NO_CANVAS(canvas) || !mask || mask_w <= 0 || mask_h <= 0 || mask_stride < mask_w)
        return;
    if ((uint64_t)(mask_h - 1) * (uint64_t)mask_stride + (uint64_t)mask_w > mask_size)
        return;
    LVG_PREPARE_SOFTWARE(canvas);

    /* Intersect the mask rectangle with the surface bounds and clip,
     * preserving the destination mapping (same contract as
     * lvg__copy_region). */
    uint32_t *pixels = canvas->pixels;
    if (!pixels) return;
    int64_t left = 0, top = 0, right = mask_w, bottom = mask_h;
#define MASK_MAX(a, b) do { if ((a) < (b)) (a) = (b); } while (0)
#define MASK_MIN(a, b) do { if ((a) > (b)) (a) = (b); } while (0)
    MASK_MAX(left, (int64_t)-dst_x);            MASK_MAX(top, (int64_t)-dst_y);
    MASK_MIN(right,  (int64_t)canvas->width  - dst_x);
    MASK_MIN(bottom, (int64_t)canvas->height - dst_y);
    MASK_MAX(left, (int64_t)canvas->_clip.x - dst_x);
    MASK_MAX(top,  (int64_t)canvas->_clip.y - dst_y);
    MASK_MIN(right,  (int64_t)canvas->_clip.x + canvas->_clip.width  - dst_x);
    MASK_MIN(bottom, (int64_t)canvas->_clip.y + canvas->_clip.height - dst_y);
#undef MASK_MAX
#undef MASK_MIN
    if (left >= right || top >= bottom) return;

    const uint32_t ca  = (uint32_t)colour >> 24;
    const uint32_t rgb = (uint32_t)colour & 0x00FFFFFFu;
    if (ca == 0) return;

    for (int64_t row = top; row < bottom; row++) {
        const uint8_t *mp = &mask[(size_t)row * (size_t)mask_stride + (size_t)left];
        uint32_t *dp = &pixels[(size_t)(dst_y + row) * canvas->stride
                               + (size_t)(dst_x + left)];
        const int n = (int)(right - left);
        int i = 0;
#if LVG_USE_NEON && defined(__aarch64__)
        i = lvg_px_neon_mask_row(dp, mp, (uint32_t)colour, n);
#endif
        for (; i < n; i++) {
            uint32_t m = mp[i];
            if (!m) continue;
            uint32_t eff = lvg_px_div255(m * ca);
            if (!eff) continue;
            dp[i] = lvg_px_blend_over(dp[i], (eff << 24) | rgb);
        }
    }
}

static int lvg__surface_rect_opaque(const lvg_surface_view_t *s,
                                    int sx, int sy, int sw, int sh)
{
    if (s->_opaque == 1) return 1;
    if (s->_opaque == 2) return 0;

    const uint32_t *pixels = s->pixels;
    if (!pixels) return 0;
    bool opaque = true;

    for (int y = 0; y < sh && opaque; y++) {
        const uint32_t *row = &pixels[(size_t)(sy + y) * s->stride + sx];
        int x = 0;
#if LVG_USE_SSE2
        /* Only the alpha byte matters.  Four pixels per compare: a mismatch
         * in any alpha byte clears one of the four movemask bits. */
        const __m128i alpha_mask = _mm_set1_epi32((int)0xFF000000u);
        for (; x + 4 <= sw; x += 4) {
            __m128i px = _mm_loadu_si128((const __m128i *)(const void *)(row + x));
            __m128i a  = _mm_and_si128(px, alpha_mask);
            if (_mm_movemask_epi8(_mm_cmpeq_epi8(a, alpha_mask)) != 0xFFFF) {
                opaque = false;
                break;
            }
        }
#elif LVG_USE_NEON && defined(__aarch64__)
        /* Sixteen pixels per test: the smallest is below 0xFF000000 iff some
         * alpha byte is not 0xFF. */
        for (; x + 16 <= sw; x += 16) {
            uint32x4_t a = vminq_u32(vld1q_u32(row + x), vld1q_u32(row + x + 4));
            uint32x4_t b = vminq_u32(vld1q_u32(row + x + 8), vld1q_u32(row + x + 12));
            if (vminvq_u32(vminq_u32(a, b)) < 0xFF000000u) {
                opaque = false;
                break;
            }
        }
#endif
        for (; x < sw; x++) {
            if ((row[x] >> 24) != 0xFFu) {
                opaque = false;
                break;
            }
        }
    }

    return opaque;
}

static void lvg__bilinear_opaque_rows(const lvg__image_job_t *job, int ys, int ye)
{
    const int *cols = job->cols;
    const unsigned short *w8 = job->w8;
    if (!cols || !w8) return;
    for (int y = ys; y < ye; y++) {
        double v = (double)job->sy +
                   (((double)(y - job->dst_y) + 0.5) * job->scale_y - 0.5);
        if (v < (double)job->sy) v = (double)job->sy;
        if (v > (double)(job->sy + job->sh - 1))
            v = (double)(job->sy + job->sh - 1);
        int yi = (int)floor(v);
        int yi1 = yi + 1;
        if (yi1 >= job->sy + job->sh) yi1 = job->sy + job->sh - 1;
        unsigned wy1 = (unsigned)((v - (double)yi) * 256.0 + 0.5);
        unsigned wy0 = 256u - wy1;
        const uint32_t *r0 = &job->src[(size_t)yi * job->src_stride];
        const uint32_t *r1 = &job->src[(size_t)yi1 * job->src_stride];
        uint32_t *dp = &job->dst[(size_t)y * job->dst_stride + job->x0];

        for (int jx = 0; jx < job->copy_w; jx++) {
            uint32_t p00 = r0[cols[2 * jx]], p10 = r0[cols[2 * jx + 1]];
            uint32_t p01 = r1[cols[2 * jx]], p11 = r1[cols[2 * jx + 1]];
            unsigned wx1 = w8[jx], wx0 = 256u - wx1;
            unsigned tR = ((p00 >> 16) & 0xFFu) * wx0 + ((p10 >> 16) & 0xFFu) * wx1;
            unsigned bR = ((p01 >> 16) & 0xFFu) * wx0 + ((p11 >> 16) & 0xFFu) * wx1;
            unsigned tG = ((p00 >>  8) & 0xFFu) * wx0 + ((p10 >>  8) & 0xFFu) * wx1;
            unsigned bG = ((p01 >>  8) & 0xFFu) * wx0 + ((p11 >>  8) & 0xFFu) * wx1;
            unsigned tB = ( p00        & 0xFFu) * wx0 + ( p10        & 0xFFu) * wx1;
            unsigned bB = ( p01        & 0xFFu) * wx0 + ( p11        & 0xFFu) * wx1;
            unsigned R = (tR * wy0 + bR * wy1) >> 16;
            unsigned G = (tG * wy0 + bG * wy1) >> 16;
            unsigned B = (tB * wy0 + bB * wy1) >> 16;
            dp[jx] = 0xFF000000u | (R << 16) | (G << 8) | B;
        }
    }
}

static void lvg__nearest_opaque_rows(const lvg__image_job_t *job, int ys, int ye)
{
    const int *cols = job->cols;
    if (!cols) return;
    for (int y = ys; y < ye; y++) {
        double v = (double)job->sy +
                   (((double)(y - job->dst_y) + 0.5) * job->scale_y - 0.5);
        int yy = lvg__clamp_int((int)floor(v + 0.5),
                                job->sy, job->sy + job->sh - 1);
        const uint32_t *srow = &job->src[(size_t)yy * job->src_stride];
        uint32_t *dp = &job->dst[(size_t)y * job->dst_stride + job->x0];
        for (int jx = 0; jx < job->copy_w; jx++)
            dp[jx] = srow[cols[jx]];
    }
}

static void lvg__lanczos_opaque_rows(const lvg__image_job_t *job, int ys, int ye)
{
    const int *cols = job->cols;
    const double *w6 = job->w, *weights = job->lanczos;
    if (!cols || !w6 || !weights) return;
    int cyv[6];
    double wyv[6];

    for (int y = ys; y < ye; y++) {
        double v = (double)job->sy +
                   (((double)(y - job->dst_y) + 0.5) * job->scale_y - 0.5);
        if (v < (double)job->sy) v = (double)job->sy;
        if (v > (double)(job->sy + job->sh - 1))
            v = (double)(job->sy + job->sh - 1);
        int iy0 = (int)floor(v);
        int py = (int)((v - (double)iy0) * (double)LVG__LANCZOS_PHASES);
        if (py < 0) py = 0;
        else if (py >= LVG__LANCZOS_PHASES) py = LVG__LANCZOS_PHASES - 1;
        for (int k = 0; k < 6; k++) {
            cyv[k] = lvg__clamp_int(iy0 - 2 + k,
                                    job->sy, job->sy + job->sh - 1);
            wyv[k] = weights[py * 6 + k];
        }
        uint32_t *dp = &job->dst[(size_t)y * job->dst_stride + job->x0];
        for (int jx = 0; jx < job->copy_w; jx++) {
            double sr = 0.0, sg = 0.0, sb = 0.0, sw_ = 0.0;
            const int *cx6j = &cols[jx * 6];
            const double *wx6j = &w6[jx * 6];
            for (int ky = 0; ky < 6; ky++) {
                double wy = wyv[ky];
                if (wy == 0.0) continue;
                const uint32_t *r = &job->src[(size_t)cyv[ky] *
                                                       job->src_stride];
                for (int kx = 0; kx < 6; kx++) {
                    double wx = wx6j[kx];
                    if (wx == 0.0) continue;
                    double w = wx * wy;
                    uint32_t p = r[cx6j[kx]];
                    sr += w * (double)((p >> 16) & 0xFFu);
                    sg += w * (double)((p >>  8) & 0xFFu);
                    sb += w * (double)( p        & 0xFFu);
                    sw_ += w;
                }
            }
            if (sw_ <= 0.0) { dp[jx] = 0xFF000000u; continue; }
            double rr = sr / sw_, gg = sg / sw_, bb = sb / sw_;
            if (rr < 0.0) rr = 0.0; else if (rr > 255.0) rr = 255.0;
            if (gg < 0.0) gg = 0.0; else if (gg > 255.0) gg = 255.0;
            if (bb < 0.0) bb = 0.0; else if (bb > 255.0) bb = 255.0;
            unsigned R = (unsigned)(rr + 0.5);
            unsigned G = (unsigned)(gg + 0.5);
            unsigned B = (unsigned)(bb + 0.5);
            dp[jx] = 0xFF000000u | (R << 16) | (G << 8) | B;
        }
    }
}

static void lvg__copy_rows(const lvg__image_job_t *job, int ys, int ye)
{
    size_t row_bytes = (size_t)job->copy_w * sizeof(uint32_t);
    for (int y = ys; y < ye; y++) {
        /* 1:1, so the source row and column follow from the mapping. */
        const uint32_t *s = &job->src[(size_t)(job->sy + (y - job->dst_y)) * job->src_stride
                                      + (job->sx + (job->x0 - job->dst_x))];
        uint32_t *d = &job->dst[(size_t)y * job->dst_stride + job->x0];
        memcpy(d, s, row_bytes);
    }
}

/* Source x of a column @rel to the right of the destination's left side. */
static inline double lvg__image_u(int sx, int rel, double scale_x)
{
    return (double)sx + (((double)rel + 0.5) * scale_x - 0.5);
}

static void lvg__general_image_rows(const lvg__image_job_t *job, int ys, int ye)
{
    /* Locals: for all the compiler knows, a pixel write changes the job. */
    const int sx = job->sx, sy = job->sy, sw = job->sw, sh = job->sh;
    const int rel = job->x0 - job->dst_x, copy_w = job->copy_w;
    const double scale_x = job->scale_x;
    for (int y = ys; y < ye; y++) {
        double v = (double)job->sy +
                   (((double)(y - job->dst_y) + 0.5) * job->scale_y - 0.5);
        uint32_t *dp = &job->dst[(size_t)y * job->dst_stride + job->x0];

        if (job->filter == LVG_IMAGE_FILTER_NEAREST) {
            for (int jx = 0; jx < copy_w; jx++) {
                double u = lvg__image_u(sx, rel + jx, scale_x);
                dp[jx] = lvg_px_blend_over(
                    dp[jx],
                    lvg__sample_nearest(job, sx, sy, sw, sh, u, v));
            }
        } else if (job->filter == LVG_IMAGE_FILTER_LANCZOS3) {
            for (int jx = 0; jx < copy_w; jx++) {
                double u = lvg__image_u(sx, rel + jx, scale_x);
                dp[jx] = lvg_px_blend_over(
                    dp[jx],
                    lvg__sample_lanczos3(job, sx, sy, sw, sh, u, v));
            }
        } else {
            for (int jx = 0; jx < copy_w; jx++) {
                double u = lvg__image_u(sx, rel + jx, scale_x);
                dp[jx] = lvg_px_blend_over(
                    dp[jx],
                    lvg__sample_bilinear(job, sx, sy, sw, sh, u, v));
            }
        }
    }
}

typedef enum {
    LVG__ROWS_GENERAL, LVG__ROWS_COPY, LVG__ROWS_NEAREST, LVG__ROWS_BILINEAR,
    LVG__ROWS_LANCZOS
} lvg__image_rows_t;

static void lvg__image_row_range(const lvg__image_job_t *job, lvg__image_rows_t rows,
                                 int ys, int ye)
{
    switch (rows) {
    case LVG__ROWS_COPY:     lvg__copy_rows(job, ys, ye); break;
    case LVG__ROWS_NEAREST:  lvg__nearest_opaque_rows(job, ys, ye); break;
    case LVG__ROWS_BILINEAR: lvg__bilinear_opaque_rows(job, ys, ye); break;
    case LVG__ROWS_LANCZOS:  lvg__lanczos_opaque_rows(job, ys, ye); break;
    case LVG__ROWS_GENERAL:  lvg__general_image_rows(job, ys, ye); break;
    }
}

#if LVG_HAVE_PTHREADS
typedef struct {
    const lvg__image_job_t *job;
    lvg__image_rows_t       rows;
} lvg__image_task_t;

static void lvg__image_rows_thunk(const void *vtask, int ys, int ye)
{
    const lvg__image_task_t *task = (const lvg__image_task_t *)vtask;
    lvg__image_row_range(task->job, task->rows, ys, ye);
}
#endif

/* Large images: split the row range across the raster thread pool. Small ones
 * stay serial to avoid wakeup overhead. A scaled self-draw has overlapping
 * reads and writes, so it does too. */
static void lvg__image_rows(const lvg__image_job_t *job, lvg__image_rows_t rows,
                            int y0, int y1)
{
#if LVG_HAVE_PTHREADS
    int copy_h = y1 - y0;
    lvg__image_task_t task = { job, rows };
    if (job->src != job->dst && copy_h >= 32 && (int64_t)job->copy_w * copy_h >= 65536 &&
        lvg__pool_dispatch_rows(lvg__image_rows_thunk, &task, y0, y1, 32)) return;
#endif
    lvg__image_row_range(job, rows, y0, y1);
}

void lvg_canvas_draw_image(lvg_canvas_t *canvas,
                            int dst_x, int dst_y, int dst_w, int dst_h,
                            const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect,
                            lvg_image_filter_t filter)
{
    LVG_PREPARE_SOFTWARE(canvas);
    int sx = 0, sy = 0;
    int sw, sh;

    if (LVG__NO_CANVAS(canvas) || !lvg_surface_view_valid(src)) return;
    const uint32_t *src_px = src->pixels;
    uint32_t *dst_px = canvas->pixels;
    if (!src_px || !dst_px) return;
    if (dst_w <= 0 || dst_h <= 0) return;

    if (src_rect) {
        lvg_rect_t bounds = lvg_rect_make(0, 0, src->width, src->height);
        lvg_rect_t clipped = lvg_rect_intersect(&bounds, src_rect);
        if (lvg_rect_is_empty(&clipped)) return;
        sx = clipped.x;
        sy = clipped.y;
        sw = clipped.width;
        sh = clipped.height;
    } else {
        sw = src->width;
        sh = src->height;
    }
    if (sw <= 0 || sh <= 0) return;

    lvg_rect_t bounds = lvg_rect_make(0, 0, canvas->width, canvas->height);
    lvg_rect_t destination = lvg_rect_make(dst_x, dst_y, dst_w, dst_h);
    lvg_rect_t clip = lvg_rect_intersect(&bounds, &canvas->_clip);
    clip = lvg_rect_intersect(&clip, &destination);
    if (lvg_rect_is_empty(&clip)) return;

    const int x0 = clip.x, y0 = clip.y;
    const int y1 = y0 + clip.height;
    const int copy_w = clip.width, copy_h = clip.height;
    const double scale_x = (double)sw / (double)dst_w;
    const double scale_y = (double)sh / (double)dst_h;
    const bool one_to_one = dst_w == sw && dst_h == sh;
    const bool opaque = lvg__surface_rect_opaque(src, sx, sy, sw, sh);

    /* 1:1 mapping of an opaque image onto its own pixels: overlapping rows. */
    if (opaque && one_to_one && src_px == dst_px && src->stride == canvas->stride) {
        int src_x = sx + (x0 - dst_x);
        int src_y = sy + (y0 - dst_y);
        size_t row_bytes = (size_t)copy_w * sizeof(uint32_t);
        for (int i = 0; i < copy_h; i++) {
            int row = (dst_y > src_y) ? copy_h - 1 - i : i;
            const uint32_t *s = &src_px[(size_t)(src_y + row) * src->stride + src_x];
            uint32_t *d = &dst_px[(size_t)(y0 + row) * canvas->stride + x0];
            memmove(d, s, row_bytes);
        }
        return;
    }

    /* Translucent 1:1 images: no resampling is needed, just SRC_OVER.
     * Skip self-overlap, where row ordering would matter. */
    if (!opaque && one_to_one && src_px != dst_px) {
        lvg_canvas_blend(canvas, dst_x, dst_y, src, src_rect);
        return;
    }

    /* The shared Lanczos weights must be ready before any worker reads them. */
    const bool lanczos = filter == LVG_IMAGE_FILTER_LANCZOS3 && !(opaque && one_to_one);
#ifdef __SAFE_C__
    double weights[LVG__LANCZOS_WEIGHTS];
    if (lanczos) lvg__lanczos_build(weights);
    else memset(weights, 0, sizeof(weights));
#else
    const double *weights = lanczos ? lvg__lanczos_table() : NULL;
#endif

    /* Opaque source: the sample replaces the destination, so use integer
     * kernels and skip the alpha blend entirely. This is the common case
     * (icons, photos) and is far cheaper than the general premultiplied
     * resampler. Its kernels read these per-column tables; without memory for
     * them the general one draws the image. */
    int *LVG_OWNED LVG_NULLABLE cols = NULL;
    unsigned short *LVG_OWNED LVG_NULLABLE w8 = NULL;
    double *LVG_OWNED LVG_NULLABLE w = NULL;
    size_t n_cols = 0, n_w8 = 0, n_w = 0;
    lvg__image_rows_t rows = LVG__ROWS_GENERAL;
    if (opaque && one_to_one) {
        /* Every filter reduces to a straight pixel copy (the bilinear/Lanczos
         * weights are zero off-centre at integer coordinates). */
        rows = LVG__ROWS_COPY;
    } else if (opaque && filter == LVG_IMAGE_FILTER_NEAREST) {
        n_cols = (size_t)copy_w;
        cols = calloc(n_cols, sizeof(int));
        if (cols) {
            for (int j = 0; j < copy_w; j++) {
                double u = (double)sx +
                           (((double)(x0 + j - dst_x) + 0.5) * scale_x - 0.5);
                cols[j] = lvg__clamp_int((int)floor(u + 0.5), sx, sx + sw - 1);
            }
            rows = LVG__ROWS_NEAREST;
        }
    } else if (opaque && filter == LVG_IMAGE_FILTER_BILINEAR) {
        n_cols = (size_t)copy_w * 2;
        n_w8 = (size_t)copy_w;
        cols = calloc(n_cols, sizeof(int));
        w8 = calloc(n_w8, sizeof(unsigned short));
        if (cols && w8) {
            for (int j = 0; j < copy_w; j++) {
                double u = (double)sx +
                           (((double)(x0 + j - dst_x) + 0.5) * scale_x - 0.5);
                if (u < (double)sx) u = (double)sx;
                if (u > (double)(sx + sw - 1)) u = (double)(sx + sw - 1);
                int xi = (int)floor(u);
                int xi1 = xi + 1;
                if (xi1 >= sx + sw) xi1 = sx + sw - 1;
                cols[2 * j] = xi;
                cols[2 * j + 1] = xi1;
                w8[j] = (unsigned short)((u - (double)xi) * 256.0 + 0.5);
            }
            rows = LVG__ROWS_BILINEAR;
        }
    } else if (opaque && lanczos) {
        /* Accumulate RGB directly (no premultiply, no per-tap divide). */
        n_cols = n_w = (size_t)copy_w * 6;
        cols = calloc(n_cols, sizeof(int));
        w = calloc(n_w, sizeof(double));
        if (cols && w) {
            for (int j = 0; j < copy_w; j++) {
                double u = (double)sx +
                           (((double)(x0 + j - dst_x) + 0.5) * scale_x - 0.5);
                if (u < (double)sx) u = (double)sx;
                if (u > (double)(sx + sw - 1)) u = (double)(sx + sw - 1);
                int ix0 = (int)floor(u);
                int px = (int)((u - (double)ix0) * (double)LVG__LANCZOS_PHASES);
                if (px < 0) px = 0;
                else if (px >= LVG__LANCZOS_PHASES) px = LVG__LANCZOS_PHASES - 1;
                for (int k = 0; k < 6; k++) {
                    cols[j * 6 + k] = lvg__clamp_int(ix0 - 2 + k, sx, sx + sw - 1);
                    w[j * 6 + k] = weights[px * 6 + k];
                }
            }
            rows = LVG__ROWS_LANCZOS;
        }
    }

    const lvg__image_job_t job = {
        .src = src_px, .src_count = src->pixel_count, .src_stride = src->stride,
        .dst = dst_px, .dst_count = canvas->pixel_count, .dst_stride = canvas->stride,
        .x0 = x0, .copy_w = copy_w, .dst_x = dst_x, .dst_y = dst_y,
        .sx = sx, .sy = sy, .sw = sw, .sh = sh,
        .scale_x = scale_x, .scale_y = scale_y, .filter = filter,
        .lanczos = weights, .n_lanczos = LVG__LANCZOS_WEIGHTS,
        .cols = cols, .n_cols = cols ? n_cols : 0,
        .w8 = w8, .n_w8 = w8 ? n_w8 : 0,
        .w = w, .n_w = w ? n_w : 0,
    };
    lvg__image_rows(&job, rows, y0, y1);
    free(cols);
    free(w8);
    free(w);
}

/* =========================================================================
 * Bezier curves
 * ========================================================================= */

/* Cubic flattening, specified by LightVG.Flatten (lightvg/formal):
 *
 *   cbound(c) = max(|Q1|, |Q2|),  Q1 = P1 - (2P0+P3)/3,  Q2 = P2 - (P0+2P3)/3
 *
 * bezier3_chord_bound: the curve is within 3/4*cbound of its chord.
 * cbound_subPath_le:   each de Casteljau halving at least halves cbound.
 * flatten_depth_sufficient: if 3/4*cbound <= tol*2^n, every depth-n piece is
 *   within tol of its chord.
 *
 * So a piece stops as soon as 3/4*cbound <= tol (sound: the emitted chord is
 * within tol of the curve), and the depth guard n computed up front from the
 * whole curve (lvg__cubic_depth, LightVG.FlattenDepth) is never what stops a
 * piece in exact arithmetic -- it only
 * bounds float rounding and NaN/inf input. The previous test measured the
 * distance of P1/P2 to the chord's *line*, which accepts collinear control
 * points beyond the endpoints (the curve overshoots the segment), and capped
 * depth at 10 with no error bound. */
#define LVG__BEZIER_MAX_DEPTH 16
#define LVG__BEZIER_TOL_DRAW  0.25f    /* device px, stroked lines     */
#define LVG__BEZIER_TOL_FILL  0.125f   /* device px, AA polygon fill   */

/* (3/4 * cbound)^2 of the cubic. */
static inline float lvg__cubic_bound2(float x0, float y0, float x1, float y1,
                                      float x2, float y2, float x3, float y3)
{
    float q1x = x1 - (2.0f * x0 + x3) * (1.0f / 3.0f);
    float q1y = y1 - (2.0f * y0 + y3) * (1.0f / 3.0f);
    float q2x = x2 - (x0 + 2.0f * x3) * (1.0f / 3.0f);
    float q2y = y2 - (y0 + 2.0f * y3) * (1.0f / 3.0f);
    float m1 = q1x * q1x + q1y * q1y;
    float m2 = q2x * q2x + q2y * q2y;
    return 0.5625f * (m1 > m2 ? m1 : m2);
}

/* Guard depth, LightVG.FlattenDepth: dbound = max(|D1|,|D2|) with
 * D1 = P0-2P1+P2, D2 = P1-2P2+P3 (cbound_le_dbound: cbound <= dbound) is
 * quartered by every halving (dbound_subPath_le), so n = least n with
 * 3/4*dbound <= tol * 4^n (= ceil(log4(3/4*dbound/tol)), depth4) is a depth
 * at which every piece passes the stop test (flatten_depth4_closed). The
 * clamp LVG__BEZIER_MAX_DEPTH never binds for |coords| <= 2^24 and
 * tol >= 1/8 (depth4_le_cap); it only bounds NaN/inf/huge input. The old
 * guard (3/4*cbound <= tol*2^n) used the half-rate bound and hit the clamp
 * once 3/4*cbound > tol*2^16 (~8k px for fills), outside what was proved. */
static int lvg__cubic_depth(float x0, float y0, float x1, float y1,
                            float x2, float y2, float x3, float y3, float tol)
{
    double d1x = (double)x0 - 2.0 * x1 + x2, d1y = (double)y0 - 2.0 * y1 + y2;
    double d2x = (double)x1 - 2.0 * x2 + x3, d2y = (double)y1 - 2.0 * y2 + y3;
    double m1 = d1x * d1x + d1y * d1y, m2 = d2x * d2x + d2y * d2y;
    double b = 0.75 * sqrt(m1 > m2 ? m1 : m2);
    int n = 0;
    while (b > (double)tol && n < LVG__BEZIER_MAX_DEPTH) { b *= 0.25; n++; }
    return n;
}

/* Where the flattened segments go: lines on the canvas, or points. */
typedef struct { lvg_color_t color; int sw; } lvg__cubic_line_t;
typedef struct LVG_VIEW {
    lvg_pointf_t *LVG_COUNTED(cap) pts;
    int cap, count;
} lvg__cubic_pts_t;

/* The control points of a cubic. */
typedef struct { float x0, y0, x1, y1, x2, y2, x3, y3; } lvg__cubic_t;

static inline bool lvg__cubic_flat(const lvg__cubic_t *c, float tol2, int depth_left)
{
    return depth_left <= 0 ||
        !(lvg__cubic_bound2(c->x0, c->y0, c->x1, c->y1, c->x2, c->y2, c->x3, c->y3) > tol2);
}

static inline void lvg__cubic_split(const lvg__cubic_t *c, lvg__cubic_t *a, lvg__cubic_t *b)
{
    const float x0 = c->x0, y0 = c->y0, x1 = c->x1, y1 = c->y1;
    const float x2 = c->x2, y2 = c->y2, x3 = c->x3, y3 = c->y3;
    float m01x = (x0+x1)*0.5f, m01y = (y0+y1)*0.5f;
    float m12x = (x1+x2)*0.5f, m12y = (y1+y2)*0.5f;
    float m23x = (x2+x3)*0.5f, m23y = (y2+y3)*0.5f;
    float m012x = (m01x+m12x)*0.5f, m012y = (m01y+m12y)*0.5f;
    float m123x = (m12x+m23x)*0.5f, m123y = (m12y+m23y)*0.5f;
    float mx = (m012x+m123x)*0.5f, my = (m012y+m123y)*0.5f;
    *a = (lvg__cubic_t){ x0, y0, m01x, m01y, m012x, m012y, mx, my };
    *b = (lvg__cubic_t){ mx, my, m123x, m123y, m23x, m23y, x3, y3 };
}

static void lvg__cubic_lines(lvg_canvas_t *cv, const lvg__cubic_t *c, float tol2,
                             int depth_left, const lvg__cubic_line_t *line)
{
    if (lvg__cubic_flat(c, tol2, depth_left)) {
        lvg_canvas_draw_line(cv, lvg__round_half_up(c->x0), lvg__round_half_up(c->y0),
                             lvg__round_half_up(c->x3), lvg__round_half_up(c->y3),
                             line->color, line->sw);
        return;
    }
    lvg__cubic_t a, b;
    lvg__cubic_split(c, &a, &b);
    lvg__cubic_lines(cv, &a, tol2, depth_left - 1, line);
    lvg__cubic_lines(cv, &b, tol2, depth_left - 1, line);
}

static void lvg__cubic_points(lvg__cubic_pts_t *out, const lvg__cubic_t *c, float tol2,
                              int depth_left)
{
    if (lvg__cubic_flat(c, tol2, depth_left)) {
        if (out->count < out->cap) {   /* cap = 2^n + 1: never reached */
            out->pts[out->count].x = c->x3;
            out->pts[out->count].y = c->y3;
            out->count++;
        }
        return;
    }
    lvg__cubic_t a, b;
    lvg__cubic_split(c, &a, &b);
    lvg__cubic_points(out, &a, tol2, depth_left - 1);
    lvg__cubic_points(out, &b, tol2, depth_left - 1);
}

void lvg_canvas_draw_bezier_cubic(lvg_canvas_t *canvas,
                                     float x0, float y0,
                                     float x1, float y1,
                                     float x2, float y2,
                                     float x3, float y3,
                                     lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(draw_bezier_cubic, x0, y0, x1, y1, x2, y2, x3, y3,
                 color, stroke_width);
    if (LVG__NO_CANVAS(canvas)) return;
    const float tol = LVG__BEZIER_TOL_DRAW;
    int n = lvg__cubic_depth(x0, y0, x1, y1, x2, y2, x3, y3, tol);
    const lvg__cubic_t c = { x0, y0, x1, y1, x2, y2, x3, y3 };
    const lvg__cubic_line_t line = { color, stroke_width };
    lvg__cubic_lines(canvas, &c, tol * tol, n, &line);
}

void lvg_canvas_draw_bezier_quad(lvg_canvas_t *canvas,
                                    float x0, float y0,
                                    float x1, float y1,
                                    float x2, float y2,
                                    lvg_color_t color, int stroke_width)
{
    LVG_DISPATCH(draw_bezier_quad, x0, y0, x1, y1, x2, y2, color, stroke_width);
    if (LVG__NO_CANVAS(canvas)) return;
    /* Convert quadratic to cubic: CP1 = P0 + 2/3*(P1-P0), CP2 = P2 + 2/3*(P1-P2) */
    float cx1 = x0 + (2.0f / 3.0f) * (x1 - x0);
    float cy1 = y0 + (2.0f / 3.0f) * (y1 - y0);
    float cx2 = x2 + (2.0f / 3.0f) * (x1 - x2);
    float cy2 = y2 + (2.0f / 3.0f) * (y1 - y2);
    lvg_canvas_draw_bezier_cubic(canvas, x0, y0, cx1, cy1, cx2, cy2, x2, y2,
                                  color, stroke_width);
}

/* pts has room for the 2^n + 1 points of c flattened to depth n. */
static void lvg__fill_cubic(lvg_canvas_t *canvas, lvg_pointf_t *LVG_COUNTED(cap) pts, int cap,
                            const lvg__cubic_t *c, float tol2, int n, lvg_color_t color)
{
    pts[0].x = c->x0;
    pts[0].y = c->y0;
    lvg__cubic_pts_t out = { pts, cap, 1 };
    lvg__cubic_points(&out, c, tol2, n);
    if (out.count >= 3)
        lvg_canvas_fill_polygonf_ex(canvas, pts, out.count, color,
                                    LVG_FILL_RULE_NONZERO);
}

/* Fill the region bounded by the cubic and its closing chord P3->P0, with
 * sub-pixel float vertices through the analytic-AA polygon fill. At most
 * 2^n segments are emitted, so the buffer is sized exactly (no truncation:
 * the old fixed pts[256] silently dropped the tail past depth 8). */
void lvg_canvas_fill_bezier_cubic(lvg_canvas_t *canvas,
                                     float x0, float y0,
                                     float x1, float y1,
                                     float x2, float y2,
                                     float x3, float y3,
                                     lvg_color_t color)
{
    if (LVG__NO_CANVAS(canvas)) return;
    const float tol = LVG__BEZIER_TOL_FILL;
    int n = lvg__cubic_depth(x0, y0, x1, y1, x2, y2, x3, y3, tol);
    int cap = (1 << n) + 1;
    enum { LVG__BEZ_STACK = 257 };
    const lvg__cubic_t c = { x0, y0, x1, y1, x2, y2, x3, y3 };
    if (cap > LVG__BEZ_STACK) {
        lvg_pointf_t *LVG_OWNED LVG_NULLABLE heap = calloc((size_t)cap, sizeof(lvg_pointf_t));
        if (!heap) return;
        lvg__fill_cubic(canvas, heap, cap, &c, tol * tol, n, color);
        free(heap);
    } else {
        lvg_pointf_t stack[LVG__BEZ_STACK];
        lvg__fill_cubic(canvas, stack, LVG__BEZ_STACK, &c, tol * tol, n, color);
    }
}

/* =========================================================================
 * Arcs
 * ========================================================================= */

enum { LVG__ARC_MAX = 1024, LVG__ARC_CAP_MAX = 512 };
/* Sagitta of an arc's chords in px. The area lost along the edges is
 * proportional to it. */
#define LVG__ARC_TOL 0.0625f

/* The stroke of an arc, half width half_w, as one polygon: the outer arc, the
 * end cap, the inner arc back, the start cap. The ends are cut along the exact
 * radial lines, so a thick stroke does not spill behind them, as the chords'
 * rectangles of a stroked polyline do.
 *
 * With half_w > radius the stroke reaches through the centre: inner_r < 0, and
 * the inner arc bounds a second sector, opposite the first. Walked backwards it
 * would wind the other way and cancel the first sector or a cap where they
 * overlap. So the outline goes through the centre and walks it forwards:
 * outer arc, end cap, centre, inner arc, centre, start cap.
 * formal/LightVG/SectorFill.lean, SectorAny.lean, SectorWide.lean. */
static void lvg__fill_arc_sector(lvg_canvas_t *canvas, float cx, float cy,
                                 float radius, float half_w, float start,
                                 float sweep, int steps, lvg_color_t color,
                                 lvg_line_cap_t cap)
{
    const float outer_r = radius + half_w, inner_r = radius - half_w;
    const float dt = sweep / (float)steps;
    const float side = sweep > 0.0f ? 1.0f : -1.0f;

    /* Points of a cap between the outer and the inner corner. */
    int m = 0;                             /* round: pieces of a half circle */
    int cap_n = 0;
    if (cap == LVG_LINE_CAP_SQUARE) {
        cap_n = 2;
    } else if (cap == LVG_LINE_CAP_ROUND) {
        float fm = ceilf((float)M_PI / lvg__chord_step(LVG__ARC_TOL / half_w));
        m = !(fm < (float)LVG__ARC_CAP_MAX) ? LVG__ARC_CAP_MAX
                                            : (fm < 4.0f ? 4 : (int)fm);
        cap_n = m - 1;
    }

    lvg_pointf_t pts[2 * (LVG__ARC_MAX + 1) + 2 * LVG__ARC_CAP_MAX + 4];
    const bool wide = half_w > radius;
    lvg_pointf_t *end_cap = pts + steps + 1;
    lvg_pointf_t *inner = end_cap + cap_n;  /* from the end back; see wide */
    lvg_pointf_t *start_cap = inner + steps + (wide ? 5 : 1);
    for (int i = 0; i <= steps; i++) {
        float t = start + dt * (float)i;
        float c = cosf(t), s = sinf(t);
        pts[i].x = cx + outer_r * c;
        pts[i].y = cy + outer_r * s;
        lvg_pointf_t *in = inner + (wide ? 2 + i : steps - i);
        in->x = cx + inner_r * c;
        in->y = cy + inner_r * s;
    }
    if (wide) {
        inner[0] = inner[2 + steps];
        inner[1].x = inner[3 + steps].x = cx;
        inner[1].y = inner[3 + steps].y = cy;
        inner[4 + steps] = inner[2];
    }
    for (int e = 0; cap_n && e < 2; e++) {
        /* e = 0: the start cap, inner to outer corner, leaving backwards.
         * e = 1: the end cap, outer to inner corner, leaving forwards. */
        lvg_pointf_t *q = e ? end_cap : start_cap;
        float t = e ? start + dt * (float)steps : start;
        float c = cosf(t), s = sinf(t);
        if (cap == LVG_LINE_CAP_SQUARE) {
            float h = e ? side * half_w : -side * half_w;
            float r0 = e ? outer_r : inner_r, r1 = e ? inner_r : outer_r;
            q[0].x = cx + r0 * c - h * s;
            q[0].y = cy + r0 * s + h * c;
            q[1].x = cx + r1 * c - h * s;
            q[1].y = cy + r1 * s + h * c;
        } else {
            float mx = cx + radius * c, my = cy + radius * s;
            float h = e ? half_w : -half_w;
            for (int k = 1; k < m; k++) {
                float a = t + side * ((float)M_PI * (float)k / (float)m);
                q[k - 1].x = mx + h * cosf(a);
                q[k - 1].y = my + h * sinf(a);
            }
        }
    }
    const int count = (steps + 1) + cap_n + steps + (wide ? 5 : 1) + cap_n;
    lvg_canvas_fill_polygonf_ex(canvas, pts, count,
                                color, LVG_FILL_RULE_NONZERO);
}

void lvg_canvas_draw_arc(lvg_canvas_t *canvas,
                           float cx, float cy, float radius,
                           float start_angle, float sweep_angle,
                           lvg_color_t color, int stroke_width,
                           lvg_line_cap_t cap)
{
    LVG_DISPATCH(draw_arc, cx, cy, radius, start_angle, sweep_angle,
                 color, stroke_width, cap);
    if (LVG__NO_CANVAS(canvas) || radius <= 0.0f || sweep_angle == 0.0f) return;
    if (stroke_width <= 0) stroke_width = 1;

    /* Chords: sagitta <= LVG__ARC_TOL at the outer radius. A full ring is the
     * same outline without caps; its two cuts coincide and cancel. */
    float half_w = (float)stroke_width * 0.5f;
    float outer_r = radius + half_w;
    float step = lvg__chord_step(LVG__ARC_TOL / outer_r);
    if (!(step > 1e-4f)) step = 1e-4f;
    const bool full = fabsf(sweep_angle) >= 2.0f * (float)M_PI;
    float sweep = full ? (sweep_angle > 0.0f ? 2.0f : -2.0f) * (float)M_PI : sweep_angle;
    float fs = ceilf(fabsf(sweep) / step);
    int steps = !(fs < (float)LVG__ARC_MAX) ? LVG__ARC_MAX : (fs < 4.0f ? 4 : (int)fs);

    lvg__fill_arc_sector(canvas, cx, cy, radius, half_w, start_angle, sweep,
                         steps, color, full ? LVG_LINE_CAP_BUTT : cap);
}

void lvg_canvas_fill_pie(lvg_canvas_t *canvas,
                            float cx, float cy, float radius,
                            float start_angle, float sweep_angle,
                            lvg_color_t color)
{
    LVG_DISPATCH(fill_pie, cx, cy, radius, start_angle, sweep_angle, color);
    if (LVG__NO_CANVAS(canvas) || radius <= 0.0f || sweep_angle == 0.0f) return;

    /* Float vertices (no rounding to the pixel grid); chords with sagitta
     * <= LVG__ARC_TOL. A sweep of a full turn or more is the whole disc. */
    enum { LVG__PIE_MAX = 1024 };
    float step = lvg__chord_step(LVG__ARC_TOL / radius);
    if (!(step > 1e-4f)) step = 1e-4f;
    const bool full = fabsf(sweep_angle) >= 2.0f * (float)M_PI;
    float sweep = full ? (sweep_angle > 0.0f ? 2.0f : -2.0f) * (float)M_PI : sweep_angle;
    float fs = ceilf(fabsf(sweep) / step);
    int steps = !(fs < (float)LVG__PIE_MAX) ? LVG__PIE_MAX : (fs < 4.0f ? 4 : (int)fs);

    lvg_pointf_t pts[LVG__PIE_MAX + 2];
    int n = 0;
    if (!full) { pts[n].x = cx; pts[n].y = cy; n++; }
    float dt = sweep / (float)steps;
    int last = full ? steps - 1 : steps;
    for (int i = 0; i <= last; i++) {
        float t = start_angle + dt * (float)i;
        pts[n].x = cx + radius * cosf(t);
        pts[n].y = cy + radius * sinf(t);
        n++;
    }
    lvg_canvas_fill_polygonf_ex(canvas, pts, n, color, LVG_FILL_RULE_NONZERO);
}

/* =========================================================================
 * Gradient fills
 * ========================================================================= */

/* stop_count clamped to [0, LVG_CANVAS_GRADIENT_MAX_STOPS]. */
static inline int lvg__gradient_nstops(const lvg_canvas_gradient_t *g)
{
    int n = g->stop_count;
    if (n < 0) return 0;
    if (n > LVG_CANVAS_GRADIENT_MAX_STOPS) return LVG_CANVAS_GRADIENT_MAX_STOPS;
    return n;
}

/* Callers return early when lvg__gradient_nstops(g) < 1. */
static lvg_color_t lvg__gradient_sample(const lvg_canvas_gradient_t *g, float t)
{
    const int n = lvg__gradient_nstops(g);
    if (n < 1) return 0;
    /* Before the first stop: its colour (t in [0, p0) would otherwise
     * extrapolate, f < 0, and overflow a channel into its neighbour). */
    if (t <= 0.0f || t <= g->stops[0].position) return g->stops[0].color;
    if (t >= 1.0f || n < 2) return g->stops[n - 1].color;

    /* Find the two stops surrounding t */
    int i;
    for (i = 0; i < n - 1; i++) {
        if (t < g->stops[i + 1].position) break;
    }
    if (i >= n - 1) return g->stops[n - 1].color;

    float p0 = g->stops[i].position;
    float p1 = g->stops[i + 1].position;
    float f = (p1 > p0) ? (t - p0) / (p1 - p0) : 0.0f;
    /* Unsorted stops: keep f in [0, 1] so every channel stays in [0, 255]. */
    if (!(f >= 0.0f)) f = 0.0f;
    if (f > 1.0f) f = 1.0f;

    uint32_t c0 = g->stops[i].color;
    uint32_t c1 = g->stops[i + 1].color;

    uint32_t a = (uint32_t)(((c0 >> 24) & 0xFF) * (1.0f - f) + ((c1 >> 24) & 0xFF) * f + 0.5f);
    uint32_t r = (uint32_t)(((c0 >> 16) & 0xFF) * (1.0f - f) + ((c1 >> 16) & 0xFF) * f + 0.5f);
    uint32_t g2 = (uint32_t)(((c0 >> 8) & 0xFF) * (1.0f - f) + ((c1 >> 8) & 0xFF) * f + 0.5f);
    uint32_t b = (uint32_t)((c0 & 0xFF) * (1.0f - f) + (c1 & 0xFF) * f + 0.5f);

    return (a << 24) | (r << 16) | (g2 << 8) | b;
}

/*
 * Build a 256-entry LUT covering t in [0, 1] so per-pixel gradient
 * sampling collapses to one indexed load. The stop-count + linear-search
 * cost is paid once per fill_* call instead of once per pixel, which for
 * large fills (scale 2x: >1 Mpx per fill) is effectively free.
 */
#define LVG_GRADIENT_LUT_SIZE 256
static void lvg__gradient_build_lut(const lvg_canvas_gradient_t *g,
                                    lvg_color_t *LVG_SPAN lut)
{
    for (int i = 0; i < LVG_GRADIENT_LUT_SIZE; i++) {
        float t = (float)i * (1.0f / (float)(LVG_GRADIENT_LUT_SIZE - 1));
        lut[i] = lvg__gradient_sample(g, t);
    }
}

static inline lvg_color_t lvg__gradient_lut_sample(const lvg_color_t *LVG_SPAN lut, float t)
{
    /* `!(t > 0)` rather than `t <= 0` so NaN takes this branch too: NaN fails
     * both comparisons below and would otherwise index the LUT with
     * (int)(NaN), which is INT_MIN on x86 -- an out-of-bounds read. SPEC.md §8
     * requires the sampler to be total. */
    if (!(t > 0.0f)) return lut[0];
    if (t >= 1.0f) return lut[LVG_GRADIENT_LUT_SIZE - 1];
    int idx = (int)(t * (float)(LVG_GRADIENT_LUT_SIZE - 1) + 0.5f);
    return lut[idx];
}

void lvg_canvas_fill_rect_gradient(lvg_canvas_t *canvas,
                                      int x, int y, int w, int h,
                                      const lvg_canvas_gradient_t *grad)
{
    LVG_DISPATCH(fill_rect_gradient, x, y, w, h, grad);
    if (LVG__NO_CANVAS(canvas) || !grad || w <= 0 || h <= 0 || lvg__gradient_nstops(grad) < 1) return;

    lvg_rect_t r = lvg_rect_make(x, y, w, h);
    r = lvg_rect_intersect(&r, &canvas->_clip);
    if (lvg_rect_is_empty(&r)) return;

    uint32_t *pixels = canvas->pixels;
    if (!pixels) return;
    int x0 = r.x, y0 = r.y;
    int x1 = r.x + r.width, y1 = r.y + r.height;

    lvg_color_t lut[LVG_GRADIENT_LUT_SIZE];
    lvg__gradient_build_lut(grad, lut);

    if (grad->type == LVG_CANVAS_GRADIENT_LINEAR) {
        /* Precompute per-pixel step so t becomes a running add instead of
         * a MAD+div per pixel. */
        float gdx = grad->x1 - grad->x0;
        float gdy = grad->y1 - grad->y0;
        float len2 = gdx * gdx + gdy * gdy;
        float inv_len2 = (len2 < 0.0001f) ? 0.0f : 1.0f / len2;
        float dt_dx = gdx * inv_len2;
        float dt_dy = gdy * inv_len2;
        float t_row = ((x0 - grad->x0) * gdx + (y0 - grad->y0) * gdy) * inv_len2;
        for (int py = y0; py < y1; py++, t_row += dt_dy) {
            uint32_t *row = &pixels[(size_t)py * canvas->stride];
            float t = t_row;
            for (int px = x0; px < x1; px++, t += dt_dx) {
                lvg_color_t c = lvg__gradient_lut_sample(lut, t);
                row[px] = lvg_px_blend_over(row[px], c);
            }
        }
    } else {
        float inv_r = (grad->r > 0.0f) ? 1.0f / grad->r : 0.0f;
        for (int py = y0; py < y1; py++) {
            uint32_t *row = &pixels[(size_t)py * canvas->stride];
            float dy = (float)py - grad->cy;
            float dy2 = dy * dy;
            for (int px = x0; px < x1; px++) {
                float dx = (float)px - grad->cx;
                float t = sqrtf(dx * dx + dy2) * inv_r;
                lvg_color_t c = lvg__gradient_lut_sample(lut, t);
                row[px] = lvg_px_blend_over(row[px], c);
            }
        }
    }
}

void lvg_canvas_fill_circle_gradient(lvg_canvas_t *canvas,
                                        int cx, int cy, int r,
                                        const lvg_canvas_gradient_t *grad)
{
    LVG_DISPATCH(fill_circle_gradient, cx, cy, r, grad);
    if (LVG__NO_CANVAS(canvas) || !grad || r <= 0 || lvg__gradient_nstops(grad) < 1) return;
    int dy_lo, dy_hi;
    if (!lvg__circle_rows(&canvas->_clip, cy, r, &dy_lo, &dy_hi)) return;

    /* Hoist loop-invariant gradient geometry out of the per-pixel hot loop. */
    const bool is_linear = (grad->type == LVG_CANVAS_GRADIENT_LINEAR);
    float gdx = 0.0f, gdy = 0.0f, inv_len2 = 0.0f;
    float dt_dx = 0.0f;
    float inv_r = 0.0f;
    if (is_linear) {
        gdx = grad->x1 - grad->x0;
        gdy = grad->y1 - grad->y0;
        float len2 = gdx * gdx + gdy * gdy;
        inv_len2 = (len2 < 0.0001f) ? 0.0f : 1.0f / len2;
        dt_dx = gdx * inv_len2;
    } else {
        inv_r = (grad->r > 0.0f) ? 1.0f / grad->r : 0.0f;
    }

    lvg_color_t lut[LVG_GRADIENT_LUT_SIZE];
    lvg__gradient_build_lut(grad, lut);

    const int64_t r2 = (int64_t)r * r;
    for (int dy = dy_lo; dy <= dy_hi; dy++) {
        int64_t dx_range = lvg__isqrt64(r2 - (int64_t)dy * dy);
        int row_y = cy + dy;
        /* Clamped to just outside the clip; lvg__set_pixel rejects the
         * excess and t is derived from px, so visible output is unchanged. */
        int px_lo = lvg__clamp_x64(&canvas->_clip, (int64_t)cx - dx_range);
        int px_hi = lvg__clamp_x64(&canvas->_clip, (int64_t)cx + dx_range);

        if (is_linear) {
            float t = ((px_lo - grad->x0) * gdx + (row_y - grad->y0) * gdy) * inv_len2;
            for (int px = px_lo; px <= px_hi; px++, t += dt_dx) {
                lvg_color_t c = lvg__gradient_lut_sample(lut, t);
                lvg__set_pixel(canvas, px, row_y, c);
            }
        } else {
            float ddy = (float)row_y - grad->cy;
            float ddy2 = ddy * ddy;
            for (int px = px_lo; px <= px_hi; px++) {
                float ddx = (float)px - grad->cx;
                float t = sqrtf(ddx * ddx + ddy2) * inv_r;
                lvg_color_t c = lvg__gradient_lut_sample(lut, t);
                lvg__set_pixel(canvas, px, row_y, c);
            }
        }
    }
}

/* =========================================================================
 * Blend / composite modes
 * ========================================================================= */

static inline uint32_t lvg__clamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : (uint32_t)v); }

static inline uint32_t lvg__blend_mode(uint32_t dst, uint32_t src, lvg_canvas_blend_mode_t mode)
{
    uint32_t sa = (src >> 24) & 0xFF;
    if (sa == 0) return dst;

    uint32_t sr = (src >> 16) & 0xFF, sg = (src >> 8) & 0xFF, sb = src & 0xFF;
    uint32_t dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;
    uint32_t da = (dst >> 24) & 0xFF;

    uint32_t rr, rg, rb;

    switch (mode) {
    case LVG_CANVAS_BLEND_SRC_OVER:
        return lvg_px_blend_over(dst, src);

    case LVG_CANVAS_BLEND_MULTIPLY:
        rr = (sr * dr + 127) / 255;
        rg = (sg * dg + 127) / 255;
        rb = (sb * db + 127) / 255;
        break;

    case LVG_CANVAS_BLEND_SCREEN:
        rr = sr + dr - (sr * dr + 127) / 255;
        rg = sg + dg - (sg * dg + 127) / 255;
        rb = sb + db - (sb * db + 127) / 255;
        break;

    case LVG_CANVAS_BLEND_OVERLAY:
        rr = (dr < 128) ? (2 * sr * dr + 127) / 255 : 255 - (2 * (255-sr) * (255-dr) + 127) / 255;
        rg = (dg < 128) ? (2 * sg * dg + 127) / 255 : 255 - (2 * (255-sg) * (255-dg) + 127) / 255;
        rb = (db < 128) ? (2 * sb * db + 127) / 255 : 255 - (2 * (255-sb) * (255-db) + 127) / 255;
        break;

    case LVG_CANVAS_BLEND_DARKEN:
        rr = sr < dr ? sr : dr;
        rg = sg < dg ? sg : dg;
        rb = sb < db ? sb : db;
        break;

    case LVG_CANVAS_BLEND_LIGHTEN:
        rr = sr > dr ? sr : dr;
        rg = sg > dg ? sg : dg;
        rb = sb > db ? sb : db;
        break;

    case LVG_CANVAS_BLEND_DIFFERENCE:
        rr = (uint32_t)lvg__abs((int)sr - (int)dr);
        rg = (uint32_t)lvg__abs((int)sg - (int)dg);
        rb = (uint32_t)lvg__abs((int)sb - (int)db);
        break;

    case LVG_CANVAS_BLEND_EXCLUSION:
        rr = sr + dr - (2 * sr * dr + 127) / 255;
        rg = sg + dg - (2 * sg * dg + 127) / 255;
        rb = sb + db - (2 * sb * db + 127) / 255;
        break;

    case LVG_CANVAS_BLEND_PLUS:
        rr = lvg__clamp8((int)sr + (int)dr);
        rg = lvg__clamp8((int)sg + (int)dg);
        rb = lvg__clamp8((int)sb + (int)db);
        break;

    default:
        return lvg_px_blend_over(dst, src);
    }

    /* Apply source alpha */
    uint32_t inv_sa = 255 - sa;
    uint32_t out_r = (rr * sa + dr * inv_sa + 127) / 255;
    uint32_t out_g = (rg * sa + dg * inv_sa + 127) / 255;
    uint32_t out_b = (rb * sa + db * inv_sa + 127) / 255;
    uint32_t out_a = sa + (da * inv_sa + 127) / 255;

    return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

void lvg_canvas_fill_rect_blended(lvg_canvas_t *canvas,
                                     int x, int y, int w, int h,
                                     lvg_color_t color,
                                     lvg_canvas_blend_mode_t mode)
{
    LVG_DISPATCH(fill_rect_blended, x, y, w, h, color, mode);
    if (LVG__NO_CANVAS(canvas) || w <= 0 || h <= 0) return;
    if (mode == LVG_CANVAS_BLEND_SRC_OVER) {
        lvg_canvas_fill_rect(canvas, x, y, w, h, color);
        return;
    }

    lvg_rect_t r = lvg_rect_make(x, y, w, h);
    r = lvg_rect_intersect(&r, &canvas->_clip);
    if (lvg_rect_is_empty(&r)) return;

    uint32_t *pixels = canvas->pixels;
    if (!pixels) return;
    int x0 = r.x, y0 = r.y;
    int x1 = r.x + r.width, y1 = r.y + r.height;

    for (int py = y0; py < y1; py++) {
        uint32_t *row = &pixels[(size_t)py * canvas->stride];
        for (int px = x0; px < x1; px++) {
            row[px] = lvg__blend_mode(row[px], color, mode);
        }
    }
}

/* =========================================================================
 * Line cap & join styles
 * ========================================================================= */

/* May the inner side of a join turn at M, the crossing of the two inner
 * edges, instead of through the vertex? Both segments cover the kite between
 * vertex, end corner, M and start corner; leaving it out of one of them keeps
 * the rasteriser from adding their partial coverage up in the pixels at the
 * corner. Sound while both segments contain the kite (else it would cut a
 * hole): it reaches s = half_w |sin turn| (the corners) and s / denom (M)
 * along each. `avail` is the usable share of a segment: all of it, or half
 * when closed, so that two kites never meet all the way round. 0.99 absorbs
 * the float roundings (formal/LightVG/StrokeInner.lean). */
static inline bool lvg__inner_corner_ok(float ax, float ay, float bx, float by,
                                        float inv_hw2, float half_w, float denom,
                                        float len2_a, float len2_b, float avail)
{
    float s = fabsf(ax * by - ay * bx) * inv_hw2 * half_w;
    float lim = 0.99f * avail * (denom < 1.0f ? denom : 1.0f);
    return denom > 0.02f && s > 0.0f &&
           s * s <= lim * lim * len2_a && s * s <= lim * lim * len2_b;
}

/* What the outline of a styled stroke depends on besides its points. */
typedef struct {
    lvg_color_t    color;
    lvg_line_cap_t cap;
    bool           closed, caps, round_join, miter_join;
    float          half_w, miter_thresh, arc_step;
    int            arc_max, seg_count, cap_f, cap_l;
} lvg__stroke_t;

/* Scratch: ox, oy hold the perpendicular offset of each segment, scaled to
 * half_w; outline the polygon to fill. */
static void lvg__fill_stroke(lvg_canvas_t *canvas,
                             const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                             const lvg__stroke_t *st,
                             float *LVG_COUNTED(offs_cap) ox, float *LVG_COUNTED(offs_cap) oy,
                             int offs_cap,
                             lvg_pointf_t *LVG_COUNTED(outline_cap) outline, size_t outline_cap)
{
    (void)offs_cap; (void)outline_cap;
    const lvg_color_t color = st->color;
    const lvg_line_cap_t cap = st->cap;
    const bool closed = st->closed, caps = st->caps;
    const bool round_join = st->round_join, miter_join = st->miter_join;
    const float half_w = st->half_w, miter_thresh = st->miter_thresh, arc_step = st->arc_step;
    const int arc_max = st->arc_max, seg_count = st->seg_count;
    const int cap_f = st->cap_f, cap_l = st->cap_l;

    for (int i = 0; i < seg_count; i++) {
        int j = (i + 1) % count;
        float sdx = points[j].x - points[i].x;
        float sdy = points[j].y - points[i].y;
        float slen = sqrtf(sdx * sdx + sdy * sdy);
        if (slen > 1e-4f) {
            ox[i] = -sdy / slen * half_w;
            oy[i] =  sdx / slen * half_w;
        } else {
            ox[i] = oy[i] = 0.0f;
        }
    }

    const float inv_hw2 = 1.0f / (half_w * half_w);
    const float avail = closed ? 0.5f : 1.0f;
    int oi = 0;

    /* Emit interior points of the arc around (cx,cy) from offset (ax,ay)
     * to offset (bx,by) (both of length half_w), excluding endpoints. */
#define LVG__EMIT_ARC(cx, cy, ax, ay, bx, by) do {                          \
        /* A zero offset (segment shorter than 1e-4) has no direction: no   \
         * arc. atan2f(+-0, -0) would be +-pi, a half turn on the wrong side \
         * (Stroke.lean's angle is arg 0 = 0). */                           \
        bool zero_ = ((ax) == 0.0f && (ay) == 0.0f) ||                      \
                     ((bx) == 0.0f && (by) == 0.0f);                        \
        float ang_ = zero_ ? 0.0f : atan2f((ax) * (by) - (ay) * (bx),       \
                                           (ax) * (bx) + (ay) * (by));      \
        int n_ = (int)ceilf(fabsf(ang_) / arc_step);                        \
        if (n_ > arc_max) n_ = arc_max;                                     \
        for (int t_ = 1; t_ < n_; t_++) {                                   \
            float a_ = ang_ * (float)t_ / (float)n_;                        \
            float ca_ = cosf(a_), sa_ = sinf(a_);                           \
            outline[oi].x = (cx) + (ax) * ca_ - (ay) * sa_;                 \
            outline[oi].y = (cy) + (ax) * sa_ + (ay) * ca_;                 \
            oi++;                                                           \
        }                                                                   \
    } while (0)

    /* Forward chain (+ offset). For each segment emit its START corner
     * (or the shared miter point), then its END corner, or the miter
     * point shared with the next segment's start. */
    bool prev_was_miter = false;
    float miter_x = 0.0f, miter_y = 0.0f;
    for (int i = 0; i < seg_count; i++) {
        int j = (i + 1) % count;
        if (prev_was_miter) {
            outline[oi].x = miter_x;
            outline[oi].y = miter_y;
            prev_was_miter = false;
        } else {
            outline[oi].x = points[i].x + ox[i];
            outline[oi].y = points[i].y + oy[i];
        }
        oi++;

        bool has_next = (i + 1 < seg_count);   /* wrap join: below */
        if (!has_next) {
            outline[oi].x = points[j].x + ox[i];
            outline[oi].y = points[j].y + oy[i];
            oi++;
            continue;
        }
        int k = i + 1;
        int kj = (k + 1) % count;
        float sdx_i = points[j].x  - points[i].x;
        float sdy_i = points[j].y  - points[i].y;
        float sdx_k = points[kj].x - points[k].x;
        float sdy_k = points[kj].y - points[k].y;
        /* + chain is OUTER when the turn is CCW in y-down (cross < 0). */
        float cross = sdx_i * sdy_k - sdy_i * sdx_k;
        bool plus_is_outer = (cross < 0.0f);
        float denom = 1.0f + (ox[i] * ox[k] + oy[i] * oy[k]) * inv_hw2;
        bool to_miter = plus_is_outer
            ? miter_join && denom > miter_thresh
            : lvg__inner_corner_ok(ox[i], oy[i], ox[k], oy[k], inv_hw2, half_w, denom,
                                   sdx_i * sdx_i + sdy_i * sdy_i,
                                   sdx_k * sdx_k + sdy_k * sdy_k, avail);
        if (to_miter) {
            miter_x = points[j].x + (ox[i] + ox[k]) / denom;
            miter_y = points[j].y + (oy[i] + oy[k]) / denom;
            outline[oi].x = miter_x;
            outline[oi].y = miter_y;
            oi++;
            prev_was_miter = true;
        } else {
            outline[oi].x = points[j].x + ox[i];
            outline[oi].y = points[j].y + oy[i];
            oi++;
            if (plus_is_outer && round_join)
                LVG__EMIT_ARC(points[j].x, points[j].y,
                              ox[i], oy[i], ox[k], oy[k]);
            if (!plus_is_outer) {
                /* Inner side: turn through the vertex. Going straight to the
                 * next start corner would wind the inner corner -1 and cancel
                 * a segment's +1 where the other segment is too short to
                 * cover it, leaving a hole under nonzero fill. */
                outline[oi] = points[j];
                oi++;
            }
        }
    }

    /* A cap around (cx,cy) from offset u to -u, turning through the outward
     * direction r(u) = (u.y, -u.x): square = the two outer corners, round
     * = the half circle in arc_max-bounded steps of -pi/n. Inserted between
     * the end corners of a segment, it is one more clockwise piece of the
     * outline (formal/LightVG/Stroke.lean, outlineCaps_decomp). */
#define LVG__EMIT_CAP(cx, cy, ux, uy) do {                                  \
        outline[oi].x = (cx) + (ux); outline[oi].y = (cy) + (uy); oi++;     \
        if (cap == LVG_LINE_CAP_SQUARE) {                                   \
            outline[oi].x = (cx) + (ux) + (uy);                             \
            outline[oi].y = (cy) + (uy) - (ux); oi++;                       \
            outline[oi].x = (cx) - (ux) + (uy);                             \
            outline[oi].y = (cy) - (uy) - (ux); oi++;                       \
        } else {                                                            \
            int n_ = (int)ceilf((float)M_PI / arc_step);                    \
            if (n_ > arc_max) n_ = arc_max;                                 \
            if (n_ < 1) n_ = 1;                                             \
            for (int t_ = 1; t_ < n_; t_++) {                               \
                float a_ = -(float)M_PI * (float)t_ / (float)n_;            \
                float ca_ = cosf(a_), sa_ = sinf(a_);                       \
                outline[oi].x = (cx) + (ux) * ca_ - (uy) * sa_;             \
                outline[oi].y = (cy) + (ux) * sa_ + (uy) * ca_;             \
                oi++;                                                       \
            }                                                               \
        }                                                                   \
        outline[oi].x = (cx) - (ux); outline[oi].y = (cy) - (uy); oi++;     \
    } while (0)

    if (caps)
        LVG__EMIT_CAP(points[count - 1].x, points[count - 1].y,
                      cap_l >= 0 ? ox[cap_l] : 0.0f, cap_l >= 0 ? oy[cap_l] : half_w);

    /* Backward chain (- offset), mirror of the forward chain. */
    prev_was_miter = false;
    for (int i = seg_count - 1; i >= 0; i--) {
        int j = (i + 1) % count;
        if (prev_was_miter) {
            outline[oi].x = miter_x;
            outline[oi].y = miter_y;
            prev_was_miter = false;
        } else {
            outline[oi].x = points[j].x - ox[i];
            outline[oi].y = points[j].y - oy[i];
        }
        oi++;

        bool has_next = (i > 0);
        if (!has_next) {
            outline[oi].x = points[i].x - ox[i];
            outline[oi].y = points[i].y - oy[i];
            oi++;
            continue;
        }
        int k = i - 1;
        int kp = (k + 1) % count;
        float sdx_k = points[kp].x - points[k].x;
        float sdy_k = points[kp].y - points[k].y;
        float sdx_i = points[j].x - points[i].x;
        float sdy_i = points[j].y - points[i].y;
        /* - chain is OUTER when the turn is CW in y-down (cross > 0). */
        float cross = sdx_k * sdy_i - sdy_k * sdx_i;
        bool minus_is_outer = (cross > 0.0f);
        float denom = 1.0f + (ox[i] * ox[k] + oy[i] * oy[k]) * inv_hw2;
        bool to_miter = minus_is_outer
            ? miter_join && denom > miter_thresh
            : lvg__inner_corner_ok(ox[k], oy[k], ox[i], oy[i], inv_hw2, half_w, denom,
                                   sdx_k * sdx_k + sdy_k * sdy_k,
                                   sdx_i * sdx_i + sdy_i * sdy_i, avail);
        if (to_miter) {
            miter_x = points[i].x - (ox[i] + ox[k]) / denom;
            miter_y = points[i].y - (oy[i] + oy[k]) / denom;
            outline[oi].x = miter_x;
            outline[oi].y = miter_y;
            oi++;
            prev_was_miter = true;
        } else {
            outline[oi].x = points[i].x - ox[i];
            outline[oi].y = points[i].y - oy[i];
            oi++;
            if (minus_is_outer && round_join)
                LVG__EMIT_ARC(points[i].x, points[i].y,
                              -ox[i], -oy[i], -ox[k], -oy[k]);
            if (!minus_is_outer) {
                outline[oi] = points[i];   /* inner side: through the vertex */
                oi++;
            }
        }
    }
    if (caps)
        LVG__EMIT_CAP(points[0].x, points[0].y,
                      cap_f >= 0 ? -ox[cap_f] : 0.0f, cap_f >= 0 ? -oy[cap_f] : -half_w);
#undef LVG__EMIT_CAP

    /* Closed polyline: the chains above are the open outline through
     * P0..P(n-1), P0. The join at P0 is appended as its two pieces, each
     * entered and left through P0: P0, +end corner, join points, +start
     * corner, P0, -start corner, join points, -end corner, P0. The edges
     * through P0 cancel (out and back, or collinear with the open outline's
     * closing edge), so the winding is the open outline's plus the two
     * pieces' (formal/LightVG/Stroke.lean, closed_decomp). */
    if (closed) {
        int e = seg_count - 1, l = 0;          /* earlier, later segment */
        float px0 = points[0].x, py0 = points[0].y;
        float sdx_e = points[0].x - points[e].x, sdy_e = points[0].y - points[e].y;
        float sdx_l = points[1].x - points[0].x, sdy_l = points[1].y - points[0].y;
        float cross = sdx_e * sdy_l - sdy_e * sdx_l;
        float denom = 1.0f + (ox[e] * ox[l] + oy[e] * oy[l]) * inv_hw2;
        bool miter_ok = miter_join && denom > miter_thresh;
        /* The inner side's middle point: the crossing or the vertex. */
        bool inner_ok = lvg__inner_corner_ok(ox[e], oy[e], ox[l], oy[l], inv_hw2, half_w,
                                             denom, sdx_e * sdx_e + sdy_e * sdy_e,
                                             sdx_l * sdx_l + sdy_l * sdy_l, avail);
        float in_x = inner_ok ? (ox[e] + ox[l]) / denom : 0.0f;
        float in_y = inner_ok ? (oy[e] + oy[l]) / denom : 0.0f;
        outline[oi].x = px0; outline[oi].y = py0; oi++;
        outline[oi].x = px0 + ox[e]; outline[oi].y = py0 + oy[e]; oi++;
        if (cross < 0.0f) {                    /* + side outer */
            if (miter_ok) {
                outline[oi].x = px0 + (ox[e] + ox[l]) / denom;
                outline[oi].y = py0 + (oy[e] + oy[l]) / denom;
                oi++;
            } else if (round_join) {
                LVG__EMIT_ARC(px0, py0, ox[e], oy[e], ox[l], oy[l]);
            }
        } else {
            outline[oi].x = px0 + in_x; outline[oi].y = py0 + in_y; oi++;
        }
        outline[oi].x = px0 + ox[l]; outline[oi].y = py0 + oy[l]; oi++;
        outline[oi].x = px0; outline[oi].y = py0; oi++;
        outline[oi].x = px0 - ox[l]; outline[oi].y = py0 - oy[l]; oi++;
        if (cross > 0.0f) {                    /* - side outer */
            if (miter_ok) {
                outline[oi].x = px0 - (ox[e] + ox[l]) / denom;
                outline[oi].y = py0 - (oy[e] + oy[l]) / denom;
                oi++;
            } else if (round_join) {
                LVG__EMIT_ARC(px0, py0, -ox[l], -oy[l], -ox[e], -oy[e]);
            }
        } else {
            outline[oi].x = px0 - in_x; outline[oi].y = py0 - in_y; oi++;
        }
        outline[oi].x = px0 - ox[e]; outline[oi].y = py0 - oy[e]; oi++;
        outline[oi].x = px0; outline[oi].y = py0; oi++;
    }
#undef LVG__EMIT_ARC

    if (canvas->_aa_mode == LVG_CANVAS_AA_AGG)
        lvg__fill_polygon_dense(canvas, outline, oi, color,
                              LVG_FILL_RULE_NONZERO);
    else
        lvg__fill_polygon_aa(canvas, outline, oi, color,
                             LVG_FILL_RULE_NONZERO, NULL, 0);
}

void lvg_canvas_draw_styled_polyline(lvg_canvas_t *canvas,
                                        const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                        lvg_color_t color, float width,
                                        bool closed,
                                        lvg_line_cap_t cap,
                                        lvg_line_join_t join)
{
    LVG_DISPATCH(draw_styled_polyline, points, count, color, width, closed,
                 cap, join);
    if (LVG__NO_CANVAS(canvas) || !points || count < 2) return;
    if (width < 0.5f) width = 0.5f;
    float half_w = width * 0.5f;

    /* The stroke is rendered as a SINGLE closed offset polygon (stroke =
     * nonzero fill of the offset outline, as in blend2d / cairo / AGG) fed
     * to the analytic-AA rasteriser. The outer side of each interior join
     * follows `join`; the inner side turns where the two inner edges cross,
     * or, next to a segment too short for that, runs end corner -> vertex ->
     * next start corner, so the inner corner winds 0 and the stroke's winding is the sum
     * of the segment rectangles and outer join pieces, all of one sign
     * (proved in formal/LightVG/Stroke.lean and StrokeInner.lean).
     *
     * MITER: outer offsets meet at the miter point while
     *   miter_length / half_w <= LIMIT, else bevel (SVG semantics).
     *   With unit normals n_i, n_k and d = n_i·n_k, the miter offset is
     *   (n_i + n_k)·half_w / (1 + d), whose length² is 2·half_w²/(1 + d),
     *   so the test is (1 + d) > 2 / LIMIT². LIMIT = 10 (thresh 0.02) is
     *   wider than SVG's default 4: it approximates blend2d's MITER_CLIP
     *   so sharp line-art tips keep their apex (angles >= ~11.5 deg).
     * BEVEL: straight edge between the two outer offset corners.
     * ROUND: arc of radius half_w around the vertex between the corners. */
    const float miter_thresh = 0.02f; /* = 2 / 10² */
    const bool round_join = (join == LVG_LINE_JOIN_ROUND);
    const bool miter_join = (join == LVG_LINE_JOIN_MITER);

    int seg_count = closed ? count : (count - 1);
    if (seg_count <= 0) return;

    /* Caps are part of the outline (open polylines). f, l: the first and
     * last segment longer than 1e-4, which give the caps their direction;
     * with none (a dot) the two caps point along +x and -x, making a disc
     * of diameter width (round) or a width x width square. */
    const bool caps = !closed && cap != LVG_LINE_CAP_BUTT;
    int cap_f = -1, cap_l = -1;
    if (caps) {
        for (int i = 0; i + 1 < count; i++) {
            float dx = points[i + 1].x - points[i].x;
            float dy = points[i + 1].y - points[i].y;
            if (sqrtf(dx * dx + dy * dy) > 1e-4f) {
                if (cap_f < 0) cap_f = i;
                cap_l = i;
            }
        }
    }

    /* Arc subdivision for round joins and caps: chord sagitta <= LVG__ARC_TOL
     * up to half_w ~ 11800, where the floor takes over. The floor also keeps
     * arc_max <= 484, below LVG__ARC_CAP_MAX. */
    float arc_step = 0.0f;
    int arc_max = 0;
    if (round_join || (caps && cap == LVG_LINE_CAP_ROUND)) {
        arc_step = lvg__chord_step(LVG__ARC_TOL / half_w);
        if (!(arc_step > 0.0065f)) arc_step = 0.0065f;
        arc_max = (int)ceilf((float)M_PI / arc_step);
        if (arc_max > LVG__ARC_CAP_MAX) arc_max = LVG__ARC_CAP_MAX;
        if (arc_max < 1) arc_max = 1;
    }

    /* Upper bound: 2 points per segment per side, plus per join either the
     * pivot on the inner side and up to arc_max - 1 arc points on the outer
     * side, or (collinear turn) the pivot on both sides. */
    const size_t join_max = (size_t)(arc_max > 2 ? arc_max : 2);
    size_t max_outline = (size_t)seg_count * (4 + join_max)
                         + 8 + join_max                       /* closed: wrap pieces */
                         + 2 * ((size_t)arc_max + 4);         /* open: two caps */

    const lvg__stroke_t st = {
        .color = color, .cap = cap, .closed = closed, .caps = caps,
        .round_join = round_join, .miter_join = miter_join,
        .half_w = half_w, .miter_thresh = miter_thresh, .arc_step = arc_step,
        .arc_max = arc_max, .seg_count = seg_count, .cap_f = cap_f, .cap_l = cap_l,
    };
    enum { LVG__OUTLINE_STACK = 1024 };   /* more points than segments */
    if (max_outline > LVG__OUTLINE_STACK) {
        float *LVG_OWNED LVG_NULLABLE offs = calloc((size_t)seg_count * 2, sizeof(float));
        lvg_pointf_t *LVG_OWNED LVG_NULLABLE outline = calloc(max_outline, sizeof(lvg_pointf_t));
        if (offs && outline)
            lvg__fill_stroke(canvas, points, count, &st, offs, &offs[seg_count], seg_count,
                             outline, max_outline);
        free(offs);
        free(outline);
    } else {
        float ox[LVG__OUTLINE_STACK / 6], oy[LVG__OUTLINE_STACK / 6];
        lvg_pointf_t outline[LVG__OUTLINE_STACK];
        lvg__fill_stroke(canvas, points, count, &st, ox, oy, LVG__OUTLINE_STACK / 6,
                         outline, LVG__OUTLINE_STACK);
    }
}

/* =========================================================================
 * Fill rules (even-odd and non-zero winding for arbitrary polygons)
 * ========================================================================= */

void lvg_canvas_fill_polygonf_ex(lvg_canvas_t *canvas,
                                    const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                    lvg_color_t color,
                                    lvg_fill_rule_t rule)
{
    if (LVG__NO_CANVAS(canvas) || !points || count < 3) return;
#if LVG_HAVE_BACKENDS
    /* Backend present: prefer the float entry point (blend2d, thorvg,
     * skia), which keeps sub-pixel precision. Only int-only backends (the
     * wasm canvas2d one) reach the lroundf fallback below, which loses it. */
    if (canvas->_ops && canvas->_ops->fill_polygonf_ex) {
        canvas->_ops->fill_polygonf_ex(canvas, points, count, color, rule);
        return;
    }
    if (canvas->_ops && canvas->_ops->fill_polygon_ex) {
        enum { LVG__POLYF_STACK = 256 };
        lvg_point_t ipts_stack[LVG__POLYF_STACK];
        lvg_point_t *ipts = ipts_stack;
        lvg_point_t *ipts_heap = NULL;
        if (count > LVG__POLYF_STACK) {
            ipts_heap = calloc((size_t)count, sizeof(lvg_point_t));
            if (!ipts_heap) return;
            ipts = ipts_heap;
        }
        for (int i = 0; i < count; i++) {
            ipts[i].x = (int)lroundf(points[i].x);
            ipts[i].y = (int)lroundf(points[i].y);
        }
        canvas->_ops->fill_polygon_ex(canvas, ipts, count, color, rule);
        free(ipts_heap);
        return;
    }
#endif
    /* Software path: dispatch by AA mode. */
    if (canvas->_aa_mode == LVG_CANVAS_AA_AGG)
        lvg__fill_polygon_dense(canvas, points, count, color, rule);
    else
        lvg__fill_polygon_aa(canvas, points, count, color, rule, NULL, 0);
}

void lvg_canvas_fill_polygonsf_ex(lvg_canvas_t *canvas,
                                     const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                     const int *LVG_NULLABLE LVG_COUNTED(n_contours) contour_lengths,
                                     int n_contours,
                                     lvg_color_t color,
                                     lvg_fill_rule_t rule)
{
    if (LVG__NO_CANVAS(canvas) || !points || count < 3) return;
    /* Validate the contour partition: lengths must be positive and sum to
     * exactly `count`, otherwise the edge builder would read past `points`.
     * On any mismatch fall back to treating the whole array as one contour. */
    if (contour_lengths && n_contours > 0) {
        long total = 0;
        int valid = 1;
        for (int i = 0; i < n_contours; i++) {
            if (contour_lengths[i] <= 0) { valid = 0; break; }
            total += contour_lengths[i];
        }
        if (!valid || total != count) {
            contour_lengths = NULL;
            n_contours = 0;
        }
    }
#if LVG_HAVE_BACKENDS
    /* Backend with a multi-contour op: hand it every contour as one path so
     * holes / winding are evaluated by the backend under `rule`. */
    if (canvas->_ops && canvas->_ops->fill_polygonsf_ex) {
        int one_len = count;
        if (!contour_lengths || n_contours <= 0) {
            contour_lengths = &one_len;
            n_contours = 1;
        }
        canvas->_ops->fill_polygonsf_ex(canvas, points, count,
                                        contour_lengths, n_contours,
                                        color, rule);
        return;
    }
    /* Otherwise use the analytic-AA software rasteriser so a single edge
     * table spans every contour (required for correct hole/winding
     * evaluation; per-contour backend dispatch would fill holes solid).
     * A backend without the op may still have queued drawing (e.g. a
     * deferred clear) that would repaint over the software pixels on its
     * next flush, so sync it into the surface first. */
    if (canvas->_ops) {
        if (canvas->_ops->prepare_software)
            canvas->_ops->prepare_software(canvas);
        else if (canvas->_ops->flush)
            canvas->_ops->flush(canvas);
    }
#endif
    lvg__fill_polygon_aa(canvas, points, count, color, rule,
                         contour_lengths, n_contours);
}

/* Scanline rasterization of rows ymin..ymax. x_buf, w_buf: scratch for the
 * crossings of a row. */
static void lvg__fill_polygon_ex_rows(lvg_canvas_t *canvas,
                                      const lvg_point_t *LVG_COUNTED(count) points, int count,
                                      lvg_color_t color, lvg_fill_rule_t rule,
                                      int ymin, int ymax,
                                      int *LVG_COUNTED(x_cap) x_buf,
                                      int *LVG_COUNTED(x_cap) w_buf, int x_cap)
{
    for (int y = ymin; y <= ymax; y++) {
        int x_count = 0;

        for (int i = 0; i < count && x_count < x_cap; i++) {
            int j = (i + 1) % count;
            int y0 = points[i].y, y1 = points[j].y;
            if (y0 == y1) continue;

            int x0 = points[i].x, x1 = points[j].x;

            /* Check if scanline intersects this edge */
            if ((y0 <= y && y < y1) || (y1 <= y && y < y0)) {
                int ix = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
                x_buf[x_count] = ix;
                w_buf[x_count] = (y0 < y1) ? 1 : -1;
                x_count++;
            }
        }

        /* Sort x intersections (insertion sort for small count) */
        for (int i = 1; i < x_count; i++) {
            int key = x_buf[i], kw = w_buf[i];
            int j = i - 1;
            while (j >= 0 && x_buf[j] > key) {
                x_buf[j + 1] = x_buf[j];
                w_buf[j + 1] = w_buf[j];
                j--;
            }
            x_buf[j + 1] = key;
            w_buf[j + 1] = kw;
        }

        /* Fill spans based on fill rule */
        if (rule == LVG_FILL_RULE_EVENODD) {
            /* Fill between pairs of crossings */
            for (int i = 0; i + 1 < x_count; i += 2) {
                lvg_canvas_fill_rect(canvas, x_buf[i], y,
                                      x_buf[i + 1] - x_buf[i] + 1, 1, color);
            }
        } else {
            /* Non-zero winding rule */
            int winding = 0;
            int span_start = 0;
            for (int i = 0; i < x_count; i++) {
                int prev_winding = winding;
                winding += w_buf[i];
                if (prev_winding == 0 && winding != 0) {
                    /* Entering filled region */
                    span_start = x_buf[i];
                } else if (prev_winding != 0 && winding == 0) {
                    /* Leaving filled region — fill from entry to here */
                    lvg_canvas_fill_rect(canvas, span_start, y,
                                          x_buf[i] - span_start + 1, 1, color);
                }
            }
        }
    }
}

void lvg_canvas_fill_polygon_ex(lvg_canvas_t *canvas,
                                   const lvg_point_t *LVG_COUNTED(count) points, int count,
                                   lvg_color_t color,
                                   lvg_fill_rule_t rule)
{
    LVG_DISPATCH(fill_polygon_ex, points, count, color, rule);
    if (LVG__NO_CANVAS(canvas) || !points || count < 3) return;

    /* Find y range */
    int ymin = points[0].y, ymax = points[0].y;
    for (int i = 1; i < count; i++) {
        if (points[i].y < ymin) ymin = points[i].y;
        if (points[i].y > ymax) ymax = points[i].y;
    }

    /* Per-scanline crossing buffers. A scanline can cross at most every
     * polygon edge once, so size for `count`. Stack for small polys, heap
     * for huge ones (silent truncation at 256 used to corrupt complex
     * SVG fills). */
    enum { LVG__FILL_POLY_STACK = 256 };
    if (count > LVG__FILL_POLY_STACK) {
        int *LVG_OWNED LVG_NULLABLE heap = calloc((size_t)count * 2, sizeof(int));
        if (heap) {
            lvg__fill_polygon_ex_rows(canvas, points, count, color, rule, ymin, ymax,
                                      heap, &heap[count], count);
            free(heap);
            return;
        }
    }
    int x_buf[LVG__FILL_POLY_STACK], w_buf[LVG__FILL_POLY_STACK];
    lvg__fill_polygon_ex_rows(canvas, points, count, color, rule, ymin, ymax,
                              x_buf, w_buf, LVG__FILL_POLY_STACK);
}
