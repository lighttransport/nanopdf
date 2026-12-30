/*
 * src/fonts/rasterize.c — Analytic-area scanline glyph rasterizer
 *
 * Non-zero winding rule. Handles quadratic (TrueType) and cubic (CFF)
 * Bezier curves. Cubic curves are flattened via de Casteljau subdivision.
 *
 * Algorithm:
 *   1. Scale outline points to pixel coordinates
 *   2. Walk contours, decompose curves into monotone edges
 *   3. Convert edges once to 1/256 sub-pixel fixed point
 *   4. For each scanline, accumulate AGG-style cover/area cells with an
 *      incremental (Bresenham) column walk — no per-column divides
 *   5. Sweep the running cover to get 0-255 coverage values
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lighttype/rasterize.h>

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Edge representation
 * ========================================================================= */

typedef struct {
    float x0, y0, x1, y1;  /* directed edge: y0 < y1 always */
    int   dir;              /* +1 upward (in font coords), -1 downward */
} rast_edge_t;

typedef struct {
    rast_edge_t *edges;
    int          count, cap;
} edge_list_t;

static void edge_list_init(edge_list_t *el)
{
    memset(el, 0, sizeof(*el));
}

static void edge_list_free(edge_list_t *el)
{
    free(el->edges);
}

static void edge_list_add(edge_list_t *el, float x0, float y0,
                           float x1, float y1)
{
    if (y0 == y1) return; /* horizontal — no coverage contribution */

    if (el->count >= el->cap) {
        int nc = el->cap ? el->cap * 2 : 128;
        rast_edge_t *ne = (rast_edge_t *)realloc(el->edges,
                                                   (size_t)nc * sizeof(*ne));
        if (!ne) return;
        el->edges = ne;
        el->cap = nc;
    }

    rast_edge_t *e = &el->edges[el->count++];
    if (y0 < y1) {
        e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1;
        e->dir = 1;
    } else {
        e->x0 = x1; e->y0 = y1; e->x1 = x0; e->y1 = y0;
        e->dir = -1;
    }
}

/* =========================================================================
 * Curve flattening — de Casteljau subdivision
 * ========================================================================= */

#define FLATTEN_TOLERANCE 0.25f

/* Flatten a quadratic Bezier into line segments and add edges */
static void flatten_quad(edge_list_t *el,
                          float x0, float y0,
                          float x1, float y1,
                          float x2, float y2,
                          int depth)
{
    if (depth > 16) {
        edge_list_add(el, x0, y0, x2, y2);
        return;
    }

    /* Midpoint flatness test */
    float mx = (x0 + 2.0f * x1 + x2) * 0.25f;
    float my = (y0 + 2.0f * y1 + y2) * 0.25f;
    float ax = (x0 + x2) * 0.5f;
    float ay = (y0 + y2) * 0.5f;
    float dx = mx - ax;
    float dy = my - ay;
    if (dx * dx + dy * dy <= FLATTEN_TOLERANCE * FLATTEN_TOLERANCE) {
        edge_list_add(el, x0, y0, x2, y2);
        return;
    }

    /* de Casteljau split */
    float x01 = (x0 + x1) * 0.5f;
    float y01 = (y0 + y1) * 0.5f;
    float x12 = (x1 + x2) * 0.5f;
    float y12 = (y1 + y2) * 0.5f;
    float xm  = (x01 + x12) * 0.5f;
    float ym  = (y01 + y12) * 0.5f;

    flatten_quad(el, x0, y0, x01, y01, xm, ym, depth + 1);
    flatten_quad(el, xm, ym, x12, y12, x2, y2, depth + 1);
}

/* Flatten a cubic Bezier into line segments and add edges */
static void flatten_cubic(edge_list_t *el,
                           float x0, float y0,
                           float x1, float y1,
                           float x2, float y2,
                           float x3, float y3,
                           int depth)
{
    if (depth > 16) {
        edge_list_add(el, x0, y0, x3, y3);
        return;
    }

    /* Flatness test: max distance of control points from the chord */
    float dx = x3 - x0, dy = y3 - y0;
    float d2 = fabsf((x1 - x3) * dy - (y1 - y3) * dx);
    float d3 = fabsf((x2 - x3) * dy - (y2 - y3) * dx);
    float d = d2 + d3;
    float chord = dx * dx + dy * dy;

    if (d * d <= FLATTEN_TOLERANCE * FLATTEN_TOLERANCE * chord) {
        edge_list_add(el, x0, y0, x3, y3);
        return;
    }

    /* de Casteljau split */
    float x01  = (x0 + x1) * 0.5f;
    float y01  = (y0 + y1) * 0.5f;
    float x12  = (x1 + x2) * 0.5f;
    float y12  = (y1 + y2) * 0.5f;
    float x23  = (x2 + x3) * 0.5f;
    float y23  = (y2 + y3) * 0.5f;
    float x012 = (x01 + x12) * 0.5f;
    float y012 = (y01 + y12) * 0.5f;
    float x123 = (x12 + x23) * 0.5f;
    float y123 = (y12 + y23) * 0.5f;
    float xm   = (x012 + x123) * 0.5f;
    float ym   = (y012 + y123) * 0.5f;

    flatten_cubic(el, x0, y0, x01, y01, x012, y012, xm, ym, depth + 1);
    flatten_cubic(el, xm, ym, x123, y123, x23, y23, x3, y3, depth + 1);
}

/* =========================================================================
 * Outline decomposition — walk contours and emit edges
 * ========================================================================= */

static void decompose_outline(const ttf_outline_t *outline, float scale,
                                float off_x, float off_y, edge_list_t *el)
{
    int pt_idx = 0;
    for (int c = 0; c < outline->num_contours; c++) {
        int end = outline->contour_ends[c];
        int start = pt_idx;
        int npts = end - start + 1;

        if (npts < 2) {
            pt_idx = end + 1;
            continue;
        }

        /* Scaled points for this contour */
        float first_x = 0, first_y = 0;
        float cur_x = 0, cur_y = 0;
        int have_first = 0;

        /* Walk the contour points, emitting line/curve segments.
         * For TrueType outlines (on_curve = 0/1):
         *   - on-curve(1): endpoint
         *   - off-curve(0): quadratic control point
         *   - Two consecutive off-curve: implied on-curve midpoint
         *
         * For CFF outlines (on_curve = 1/2):
         *   - on-curve(1): endpoint
         *   - cubic control(2): cubic Bezier control point
         *   - Cubics always come in pairs followed by on-curve
         */

        /* Helper: get scaled point */
        #define SP_X(i) (outline->points[i].x * scale + off_x)
        #define SP_Y(i) (-(outline->points[i].y * scale) + off_y)
        #define SP_ON(i) (outline->points[i].on_curve)

        /* For TrueType: if first point is off-curve, we need special handling */
        if (SP_ON(start) == 1) {
            first_x = cur_x = SP_X(start);
            first_y = cur_y = SP_Y(start);
            have_first = 1;
            pt_idx = start + 1;
        } else if (SP_ON(start) == 2) {
            /* CFF: cubic control — shouldn't start here but handle gracefully */
            first_x = cur_x = SP_X(start);
            first_y = cur_y = SP_Y(start);
            have_first = 1;
            pt_idx = start + 1;
        } else {
            /* TrueType: first point is off-curve.
             * If last point is on-curve, start from there.
             * If both are off-curve, start from their midpoint. */
            if (SP_ON(end) == 1) {
                first_x = cur_x = SP_X(end);
                first_y = cur_y = SP_Y(end);
                have_first = 1;
                pt_idx = start;
                /* Don't skip the first off-curve point */
            } else {
                first_x = cur_x = (SP_X(start) + SP_X(end)) * 0.5f;
                first_y = cur_y = (SP_Y(start) + SP_Y(end)) * 0.5f;
                have_first = 1;
                pt_idx = start;
            }
        }

        if (!have_first) {
            pt_idx = end + 1;
            continue;
        }

        while (pt_idx <= end) {
            int on = SP_ON(pt_idx);
            if (on == 1) {
                /* On-curve point: straight line from current */
                float px = SP_X(pt_idx);
                float py = SP_Y(pt_idx);
                edge_list_add(el, cur_x, cur_y, px, py);
                cur_x = px;
                cur_y = py;
                pt_idx++;
            } else if (on == 0) {
                /* Quadratic control point */
                float cx = SP_X(pt_idx);
                float cy = SP_Y(pt_idx);
                float nx, ny;

                /* Check next point (wrap to start if past end) */
                int next = pt_idx + 1;
                int wrapped = (next > end);
                if (wrapped) next = start;

                if (SP_ON(next) == 1) {
                    /* Next is on-curve: simple quad */
                    nx = SP_X(next);
                    ny = SP_Y(next);
                    flatten_quad(el, cur_x, cur_y, cx, cy, nx, ny, 0);
                    cur_x = nx;
                    cur_y = ny;
                    /* If we wrapped around, we're done with this contour */
                    pt_idx = wrapped ? end + 1 : next + 1;
                } else {
                    /* Next is also off-curve: implied midpoint */
                    nx = (cx + SP_X(next)) * 0.5f;
                    ny = (cy + SP_Y(next)) * 0.5f;
                    flatten_quad(el, cur_x, cur_y, cx, cy, nx, ny, 0);
                    cur_x = nx;
                    cur_y = ny;
                    /* If we wrapped around, we still consumed our last point */
                    if (wrapped)
                        pt_idx = end + 1;
                    else
                        pt_idx++;
                }
            } else if (on == 2) {
                /* Cubic control point (CFF) — expect two cubics then on-curve */
                float c1x = SP_X(pt_idx);
                float c1y = SP_Y(pt_idx);
                int n1 = pt_idx + 1;
                int n2 = pt_idx + 2;
                if (n1 > end) n1 = start + (n1 - end - 1);
                if (n2 > end) n2 = start + (n2 - end - 1);

                float c2x = SP_X(n1);
                float c2y = SP_Y(n1);
                float ex = SP_X(n2);
                float ey = SP_Y(n2);

                flatten_cubic(el, cur_x, cur_y, c1x, c1y, c2x, c2y, ex, ey, 0);
                cur_x = ex;
                cur_y = ey;
                pt_idx += 3;
                /* If we went past end, we're done */
                if (pt_idx > end + 1) pt_idx = end + 1;
            } else {
                pt_idx++;
            }
        }

        /* Close the contour */
        if (cur_x != first_x || cur_y != first_y)
            edge_list_add(el, cur_x, cur_y, first_x, first_y);

        #undef SP_X
        #undef SP_Y
        #undef SP_ON

        pt_idx = end + 1;
    }
}

/* =========================================================================
 * Fixed-point scanline rasterization — coverage accumulation
 *
 * Edges are converted once to 1/256 sub-pixel fixed point. Each scanline
 * clips the edge to the row, computes the two endpoints with a pre-computed
 * slope (no per-column divides), then walks the pixel columns incrementally
 * with an integer Bresenham step (one initial p/dx, then adds/subtracts).
 * Coverage is accumulated into AGG-style cover/area cells (same math as
 * lightvg's dense fill path) and the row sweep derives per-pixel 0-255 alpha
 * from the running cover. Only the written cell range is reset each row
 * (dirty-range memset), replacing the old full-width float deltas memset.
 * ========================================================================= */

#define RAST_FIX_SHIFT 8
#define RAST_FIX_1     (1 << RAST_FIX_SHIFT)

typedef struct {
    int     ymin_sub, ymax_sub;  /* sub-pixel y span (ymin < ymax)      */
    int     x_at_ymin;           /* sub-pixel x at ymin                 */
    int     dx;                  /* sub-pixel x span                    */
    int     winding;             /* +1 if y1 > y0, -1 else              */
    double  dx_per_dy;           /* slope for endpoint interpolation    */
} rast_fixed_edge_t;

static int fixed_edge_cmp_y(const void *a, const void *b)
{
    const rast_fixed_edge_t *ea = (const rast_fixed_edge_t *)a;
    const rast_fixed_edge_t *eb = (const rast_fixed_edge_t *)b;
    if (ea->ymin_sub < eb->ymin_sub) return -1;
    if (ea->ymin_sub > eb->ymin_sub) return  1;
    return 0;
}

/* Accumulate one edge's contribution within row [row_y_lo, row_y_lo+256)
 * (sub-pixel y) into cover_arr/area_arr. Cells left of the bitmap seed
 * row_pre_cover (full winding to column 0); cells right of the bitmap are
 * dropped. Mirrors lightvg's lvg__dense_emit_edge_row. */
static void rast_emit_edge_row(const rast_fixed_edge_t *e, int row_y_lo,
                               int *cover_arr, int *area_arr,
                               int w, int *dirty_lo, int *dirty_hi,
                               int *row_pre_cover)
{
    int row_y_hi = row_y_lo + RAST_FIX_1;
    int y_top = e->ymin_sub > row_y_lo ? e->ymin_sub : row_y_lo;
    int y_bot = e->ymax_sub < row_y_hi ? e->ymax_sub : row_y_hi;
    if (y_top >= y_bot) return;

    int x_top, x_bot;
    if (y_top == e->ymin_sub) {
        x_top = e->x_at_ymin;
    } else {
        x_top = e->x_at_ymin
              + (int)((double)(y_top - e->ymin_sub) * e->dx_per_dy);
    }
    if (y_bot == e->ymax_sub) {
        x_bot = e->x_at_ymin + e->dx;
    } else {
        x_bot = e->x_at_ymin
              + (int)((double)(y_bot - e->ymin_sub) * e->dx_per_dy);
    }

    int y1 = y_top - row_y_lo;
    int y2 = y_bot - row_y_lo;
    int sign = e->winding;
    int sdy = sign * (y2 - y1);  /* signed dy contribution (cover unit) */

    int ex1 = x_top >> RAST_FIX_SHIFT;
    int ex2 = x_bot >> RAST_FIX_SHIFT;
    int fx1 = x_top & (RAST_FIX_1 - 1);
    int fx2 = x_bot & (RAST_FIX_1 - 1);

/* Cells with x left of the bitmap accumulate to row_pre_cover (used as
 * the starting running-cover during the sweep); cells right of it are
 * dropped — they contribute no coverage to any bitmap pixel. */
#define RAST_EMIT(EX, COVER, AREA) do {                                 \
    int _xx = (EX);                                                     \
    if (_xx < 0) {                                                      \
        *row_pre_cover += (COVER);                                      \
    } else if (_xx < w) {                                               \
        cover_arr[_xx] += (COVER);                                      \
        area_arr[_xx]  += (AREA);                                       \
        if (_xx < *dirty_lo) *dirty_lo = _xx;                           \
        if (_xx > *dirty_hi) *dirty_hi = _xx;                           \
    }                                                                   \
} while (0)

    if (y1 == y2) return;

    if (ex1 == ex2) {
        RAST_EMIT(ex1, sdy, sign * (fx1 + fx2) * (y2 - y1));
        return;
    }

    /* Multi-cell walk — same fixed-point step as the AGG dense rasterizer:
     * the slope's division is done once up front, then each column exit
     * is an integer add/subtract of a single lifted delta. */
    int p, first, dx, incr, lift, mod, rem, delta;

    p = (RAST_FIX_1 - fx1) * (y2 - y1);
    first = RAST_FIX_1;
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
    RAST_EMIT(ex1, sign * delta, sign * (fx1 + first) * delta);

    ex1 += incr;
    int y = y1 + delta;

    if (ex1 != ex2) {
        p = RAST_FIX_1 * (y2 - y + delta);
        lift = p / dx;
        rem = p % dx;
        if (rem < 0) { lift--; rem += dx; }
        mod -= dx;

        while (ex1 != ex2) {
            delta = lift;
            mod += rem;
            if (mod >= 0) { mod -= dx; delta++; }
            if (delta) {
                RAST_EMIT(ex1, sign * delta, sign * RAST_FIX_1 * delta);
                y += delta;
            }
            ex1 += incr;
        }
    }

    /* Last cell. */
    delta = y2 - y;
    if (delta) {
        RAST_EMIT(ex1, sign * delta, sign * (fx2 + RAST_FIX_1 - first) * delta);
    }

#undef RAST_EMIT
}

static void rasterize_edges(const edge_list_t *el, int w, int h,
                              uint8_t *pixels)
{
    if (el->count == 0) return;

    /* Convert edges once to fixed-point, then sort by y_min. Conversion is
     * order-independent, so the float edge array is not copied. */
    rast_fixed_edge_t *fedges = (rast_fixed_edge_t *)malloc(
        (size_t)el->count * sizeof(rast_fixed_edge_t));
    if (!fedges) return;
    for (int i = 0; i < el->count; i++) {
        const rast_edge_t *e = &el->edges[i];
        rast_fixed_edge_t *fe = &fedges[i];
        int x0s = (int)lrintf(e->x0 * (float)RAST_FIX_1);
        int y0s = (int)lrintf(e->y0 * (float)RAST_FIX_1);
        int x1s = (int)lrintf(e->x1 * (float)RAST_FIX_1);
        int y1s = (int)lrintf(e->y1 * (float)RAST_FIX_1);
        fe->ymin_sub = y0s;
        fe->ymax_sub = y1s;
        if (fe->ymax_sub <= fe->ymin_sub)  /* degenerate sliver after rounding */
            fe->ymax_sub = fe->ymin_sub + 1;
        fe->x_at_ymin = x0s;
        fe->dx = x1s - x0s;
        fe->winding = e->dir;
        fe->dx_per_dy = (double)fe->dx / (double)(fe->ymax_sub - fe->ymin_sub);
    }
    qsort(fedges, (size_t)el->count, sizeof(rast_fixed_edge_t), fixed_edge_cmp_y);

    int *cover = (int *)calloc((size_t)w, sizeof(int));
    int *area  = (int *)calloc((size_t)w, sizeof(int));
    if (!cover || !area) {
        free(cover); free(area); free(fedges);
        return;
    }

    int fei = 0;  /* first edge that might still be active */

    int dirty_lo = INT_MAX, dirty_hi = INT_MIN;
    int row_pre_cover = 0;

    for (int y = 0; y < h; y++) {
        int row_y_lo = y << RAST_FIX_SHIFT;

        /* Reset only the previous row's written range, not the whole row. */
        if (dirty_hi >= dirty_lo) {
            size_t span = (size_t)(dirty_hi - dirty_lo + 1) * sizeof(int);
            memset(&cover[dirty_lo], 0, span);
            memset(&area[dirty_lo],  0, span);
            dirty_lo = INT_MAX; dirty_hi = INT_MIN;
        }
        row_pre_cover = 0;

        for (int e = fei; e < el->count; e++) {
            const rast_fixed_edge_t *fe = &fedges[e];

            /* Advance start pointer past finished edges */
            if (fe->ymax_sub <= row_y_lo) {
                if (e == fei) fei++;
                continue;
            }
            /* Edges are sorted by ymin; all remaining start after this row */
            if (fe->ymin_sub >= row_y_lo + RAST_FIX_1) break;

            rast_emit_edge_row(fe, row_y_lo, cover, area, w,
                               &dirty_lo, &dirty_hi, &row_pre_cover);
        }

        /* Sweep the running cover branchlessly: empty cells have area 0, so
         * |((cover << 9) - area) >> 9| is the uniform span alpha for
         * interiors and 0 for the untouched exterior. (Gap-skipping with
         * memset only pays off for very wide bitmaps and was slower for the
         * small bitmaps typical of UI text.) */
        int run = row_pre_cover;
        uint8_t *row = pixels + y * w;
        for (int x = 0; x < w; x++) {
            run += cover[x];
            /* Winding coverage may be negative; shifting it is undefined C. */
            int64_t area_value = (int64_t)run * 512 - area[x];
            int64_t v = area_value >> 9;
            if (v < 0) v = -v;
            if (v > 255) v = 255;
            row[x] = (uint8_t)v;
        }
    }

    free(area);
    free(cover);
    free(fedges);
}

/* =========================================================================
 * Public API
 * ========================================================================= */

int rast_glyph(const ttf_outline_t *outline, float scale, rast_bitmap_t *bm)
{
    if (!outline || outline->num_points == 0 || outline->num_contours == 0) {
        memset(bm, 0, sizeof(*bm));
        return -1;
    }

    /* Compute scaled bounding box.
     * No extra padding needed (matching FreeType's tight bbox). */
    float x_min = (float)outline->x_min * scale;
    float y_min = -(float)outline->y_max * scale;  /* flip Y */
    float x_max = (float)outline->x_max * scale;
    float y_max = -(float)outline->y_min * scale;  /* flip Y */

    int ix0 = (int)floorf(x_min);
    int iy0 = (int)floorf(y_min);
    int ix1 = (int)ceilf(x_max);
    int iy1 = (int)ceilf(y_max);

    int w = ix1 - ix0;
    int h = iy1 - iy0;
    if (w <= 0 || h <= 0) {
        memset(bm, 0, sizeof(*bm));
        return -1;
    }

    /* Decompose outline into edges */
    edge_list_t el;
    edge_list_init(&el);
    decompose_outline(outline, scale, -(float)ix0, -(float)iy0, &el);

    if (el.count == 0) {
        edge_list_free(&el);
        memset(bm, 0, sizeof(*bm));
        return -1;
    }

    /* Allocate pixel buffer */
    bm->pixels = (uint8_t *)calloc((size_t)w * (size_t)h, 1);
    if (!bm->pixels) {
        edge_list_free(&el);
        memset(bm, 0, sizeof(*bm));
        return -1;
    }

    bm->width     = w;
    bm->height    = h;
    bm->bearing_x = ix0;
    bm->bearing_y = -iy0; /* positive = above baseline */

    /* Rasterize */
    rasterize_edges(&el, w, h, bm->pixels);

    edge_list_free(&el);
    return 0;
}
