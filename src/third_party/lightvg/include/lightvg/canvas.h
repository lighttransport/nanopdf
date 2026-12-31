/*
 * lightvg/canvas.h — 2D software-rendering drawing API
 *
 * A canvas is a lightweight drawing context backed by a lvg_surface_t.
 * All operations are clipped to the current clip rectangle and alpha-blended
 * using the Porter-Duff SRC_OVER operator.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTVG_CANVAS_H
#define LIGHTVG_CANVAS_H

#include "dirty.h"
#include "surface.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * lvg_canvas_t — drawing context.
 *
 * Get one on the stack from lvg_canvas_begin().  No heap allocation is
 * needed; the canvas borrows the pixels, so start a new one after the surface
 * is resized.
 */
/* Forward declaration of the pluggable-backend vtable. The full definition
 * lives in the internal header lightvg/src/canvas_ops.h and is not part of the
 * public ABI. Callers treat @ops as an opaque pointer; NULL means "use the
 * built-in software rasterizer". */
struct lvg_canvas_ops;
typedef struct lvg_canvas_ops lvg_canvas_ops_t;

/*
 * Fields prefixed with an underscore are private implementation details —
 * treat them as opaque. Use lvg_canvas_view() / lvg_canvas_get_clip()
 * for read access; the drawing API mutates them internally.
 */
/* Software-backend AA algorithm. Affects polygon fills (incl. stroke-as-fill).
 * NORMAL = sub-scanline analytic AA (8 sub-rows; fast, good quality).
 * AGG    = AGG-style cell-based exact analytic AA (slower, higher quality at
 *          extreme zoom; matches blend2d/AGG output for thin strokes).
 * Backend-driven canvases (blend2d/thorvg) ignore this setting and use their
 * own rasterisers. */
typedef enum {
    LVG_CANVAS_AA_NORMAL = 0,
    LVG_CANVAS_AA_AGG    = 1,
} lvg_canvas_aa_mode_t;

typedef struct LVG_VIEW {
    uint32_t *LVG_NULLABLE LVG_COUNTED(pixel_count) pixels; /* target (not owned) */
    size_t         pixel_count;       /* elements in pixels                  */
    int            width, height;     /* size of the target                  */
    int            stride;            /* row stride in uint32_t units        */
    float          dpi_scale;         /* as in lvg_surface_t                 */
    lvg_rect_t     _clip;             /* current clip rect in surface coords */
    int            _aa_mode;          /* lvg_canvas_aa_mode_t (software path) */
#if LVG_HAVE_BACKENDS
    const lvg_canvas_ops_t *_ops;     /* backend dispatch table (NULL=software) */
    void          *_backend_state;    /* backend-owned state (BLContext, …) */
#endif
} lvg_canvas_t;

/**
 * The canvas's target pixels as they are now, for reading. Drawing that a
 * backend or a polygon batch still holds back is not in them yet; see
 * lvg_canvas_prepare_write().
 */
static inline lvg_surface_view_t lvg_canvas_view(const lvg_canvas_t *LVG_NULLABLE canvas)
{
    if (!canvas || !canvas->pixels) {
        lvg_surface_view_t none = { 0, 0, 0, 0, 0.0f, 0, 0 };
        return none;
    }
    lvg_surface_view_t v = { canvas->pixels, canvas->width, canvas->height,
                             canvas->stride, canvas->dpi_scale,
                             0 /* opacity unknown */, canvas->pixel_count };
    return v;
}

/** Current clip rectangle. */
static inline lvg_rect_t lvg_canvas_get_clip(const lvg_canvas_t *LVG_NULLABLE canvas)
{
    if (!canvas) { lvg_rect_t r = {0, 0, 0, 0}; return r; }
    return canvas->_clip;
}

typedef enum {
    LVG_IMAGE_FILTER_NEAREST  = 0,
    LVG_IMAGE_FILTER_BILINEAR = 1,
    LVG_IMAGE_FILTER_LANCZOS3 = 2,
} lvg_image_filter_t;

/* Selectable drawing backend for lvg_canvas_init_backend().
 * BACKEND_SOFTWARE is always available. Others require the corresponding
 * library to be linked in; see lvg_canvas_backend_available(). */
typedef enum {
    LVG_CANVAS_BACKEND_SOFTWARE = 0,
    LVG_CANVAS_BACKEND_BLEND2D  = 1,
    LVG_CANVAS_BACKEND_THORVG   = 2,
    LVG_CANVAS_BACKEND_SKIA     = 3,
    LVG_CANVAS_BACKEND_CANVAS2D = 4,
} lvg_canvas_backend_t;

/* ---- Context ------------------------------------------------------------ */

/**
 * Start a canvas on @surface.
 * The initial clip is the full surface bounds.
 * Uses the built-in software rasterizer.
 *
 * NULL, or a surface whose geometry does not fit its pixel_count, gives a
 * canvas of size 0 on which drawing does nothing.
 *
 * The canvas keeps the pixel pointer. After the surface is resized (a window's
 * surface is, on LUI_EVENT_WINDOW_RESIZE) or destroyed, start a new one.
 */
lvg_canvas_t lvg_canvas_begin(lvg_surface_t *LVG_NULLABLE surface);

/** Start a canvas on borrowed pixels, see lvg_surface_wrap(). */
lvg_canvas_t lvg_canvas_begin_view(const lvg_surface_view_t *LVG_NULLABLE view);

/**
 * Software-backend AA mode getter/setter. No effect on canvases backed by
 * a non-software backend (blend2d/thorvg own their AA). Default: NORMAL.
 */
void lvg_canvas_set_aa_mode(lvg_canvas_t *canvas, lvg_canvas_aa_mode_t mode);
lvg_canvas_aa_mode_t lvg_canvas_get_aa_mode(const lvg_canvas_t *LVG_NULLABLE canvas);

#if LVG_HAVE_BACKENDS
/**
 * Initialise a canvas backed by @surface using the requested drawing backend.
 *
 * Returns true if the backend was initialised successfully. Returns false if
 * the backend was not compiled in or failed to initialise; in that case the
 * canvas is left initialised with the software backend as a fallback, so the
 * caller can proceed unconditionally.
 *
 * Must be paired with lvg_canvas_destroy() when done.
 */
bool lvg_canvas_init_backend(lvg_canvas_t *canvas, lvg_surface_t *surface,
                             lvg_canvas_backend_t backend);

/**
 * Returns true if @backend is compiled into this build of LightVG.
 */
bool lvg_canvas_backend_available(lvg_canvas_backend_t backend);

/**
 * Human-readable name for @backend (including "software" and "canvas2d").
 */
const char *lvg_canvas_backend_name(lvg_canvas_backend_t backend);
#endif /* LVG_HAVE_BACKENDS */

/** Finish drawing held back so far, before writing to the pixels directly.
 * Then get them from lvg_canvas_view(). */
void lvg_canvas_prepare_write(lvg_canvas_t *canvas);

/**
 * Flush any pending draw commands to the surface. Required by retained-mode
 * backends (thorvg) and software polygon batches.
 */
void lvg_canvas_flush(lvg_canvas_t *canvas);

/* Release idle CPU raster storage for this thread and the shared workers.
 * Pending polygon batches are preserved. Flush first to release their arenas. */
void lvg_canvas_trim_raster_cache(void);

/* Release the raster storage of the calling thread only. A thread that drew
 * must call this before it ends, after a flush, or the storage is lost. */
void lvg_canvas_release_thread_cache(void);

/**
 * Tear down any backend-owned state held by @canvas. Safe to call on a
 * software-backed canvas. After this call the canvas must not be used.
 */
void lvg_canvas_destroy(lvg_canvas_t *canvas);

/**
 * Set the clip rectangle.  It is intersected with the surface bounds.
 * Passing NULL resets the clip to the full surface.
 */
void lvg_canvas_set_clip(lvg_canvas_t *canvas, const lvg_rect_t *LVG_NULLABLE clip);

/** Reset the clip to the full surface bounds. */
void lvg_canvas_reset_clip(lvg_canvas_t *canvas);

/* ---- Fill ---------------------------------------------------------------- */

/** Fill the entire surface (respecting clip) with a solid colour. */
void lvg_canvas_clear(lvg_canvas_t *canvas, lvg_color_t color);

/**
 * Clear each dirty rectangle in @dirty (intersected with @bounds) to @color.
 *
 * This is the damage-aware counterpart to lvg_canvas_clear(): it leaves
 * pixels outside the dirty set untouched, so a partial redraw never erases
 * clean regions between distant dirty rects.  @bounds is normally the full
 * surface rect; pass NULL to use the surface bounds.  The canvas clip is
 * restored before returning.
 *
 * If @dirty->all is set, the whole @bounds rect is cleared.
 */
void lvg_canvas_clear_dirty(lvg_canvas_t *canvas, const lvg_dirty_t *dirty,
                            const lvg_rect_t *LVG_NULLABLE bounds, lvg_color_t color);

/**
 * Fill an axis-aligned rectangle with @color (alpha-blended over existing
 * pixels using SRC_OVER).
 */
void lvg_canvas_fill_rect(lvg_canvas_t *canvas,
                           int x, int y, int w, int h,
                           lvg_color_t color);

/**
 * Draw the outline of a rectangle with line thickness @stroke_width pixels.
 */
void lvg_canvas_stroke_rect(lvg_canvas_t *canvas,
                              int x, int y, int w, int h,
                              lvg_color_t color, int stroke_width);

/**
 * Fill a circle centred at (@cx, @cy) with radius @r.
 */
void lvg_canvas_fill_circle(lvg_canvas_t *canvas,
                              int cx, int cy, int r,
                              lvg_color_t color);

/**
 * Draw a straight line from (@x0,@y0) to (@x1,@y1) with the given colour and
 * stroke width (>= 1).
 */
void lvg_canvas_draw_line(lvg_canvas_t *canvas,
                           int x0, int y0, int x1, int y1,
                           lvg_color_t color, int stroke_width);

/**
 * Draw connected line segments through @count points.
 * Requires @count >= 2.
 */
void lvg_canvas_draw_polyline(lvg_canvas_t *canvas,
                               const lvg_point_t *LVG_COUNTED(count) points, int count,
                               lvg_color_t color, int stroke_width);

/* ---- Circles & Ellipses ------------------------------------------------- */

/**
 * Draw the outline of a circle centred at (@cx, @cy) with radius @r.
 */
void lvg_canvas_stroke_circle(lvg_canvas_t *canvas,
                                int cx, int cy, int r,
                                lvg_color_t color, int stroke_width);

/**
 * Fill an axis-aligned ellipse centred at (@cx, @cy) with radii @rx, @ry.
 */
void lvg_canvas_fill_ellipse(lvg_canvas_t *canvas,
                               int cx, int cy, int rx, int ry,
                               lvg_color_t color);

/**
 * Draw the outline of an axis-aligned ellipse.
 */
void lvg_canvas_stroke_ellipse(lvg_canvas_t *canvas,
                                 int cx, int cy, int rx, int ry,
                                 lvg_color_t color, int stroke_width);

/* ---- Rounded rectangles ------------------------------------------------- */

/**
 * Fill a rectangle with rounded corners. @radius is the corner radius.
 */
void lvg_canvas_fill_rounded_rect(lvg_canvas_t *canvas,
                                    int x, int y, int w, int h,
                                    int radius, lvg_color_t color);

/**
 * Draw the outline of a rounded rectangle.
 */
void lvg_canvas_stroke_rounded_rect(lvg_canvas_t *canvas,
                                      int x, int y, int w, int h,
                                      int radius, lvg_color_t color,
                                      int stroke_width);

/* ---- Triangles & Polygons ----------------------------------------------- */

/**
 * Fill a triangle defined by three vertices.
 */
void lvg_canvas_fill_triangle(lvg_canvas_t *canvas,
                                int x0, int y0,
                                int x1, int y1,
                                int x2, int y2,
                                lvg_color_t color);

/**
 * Fill a convex polygon defined by @count vertices (>= 3).
 * Results are undefined for concave polygons.
 */
void lvg_canvas_fill_polygon(lvg_canvas_t *canvas,
                               const lvg_point_t *LVG_COUNTED(count) points, int count,
                               lvg_color_t color);

/* ---- Stroke polygon ----------------------------------------------------- */

/**
 * Draw the outline of a polygon (closed path) defined by @count vertices.
 * The last vertex is automatically connected back to the first.
 */
void lvg_canvas_stroke_polygon(lvg_canvas_t *canvas,
                                 const lvg_point_t *LVG_COUNTED(count) points, int count,
                                 lvg_color_t color, int stroke_width);

/* ---- Dashed / dotted lines ---------------------------------------------- */

/**
 * Dash pattern for dashed/dotted lines.
 * Alternating on/off lengths in pixels.  E.g. {6, 3} = 6px on, 3px off.
 */
typedef struct LVG_VIEW {
    const int *LVG_COUNTED(count) pattern;   /* array of on/off lengths               */
    int        count;     /* number of entries in pattern (even)    */
    int        offset;    /* starting offset into the pattern       */
} lvg_dash_t;

/** Pre-built dash patterns. */
extern const int lvg_dash_solid[1];      /* no dashes (empty) */
extern const int lvg_dash_dashed[2];     /* 6 on, 4 off      */
extern const int lvg_dash_dotted[2];     /* 2 on, 3 off      */
extern const int lvg_dash_dashdot[4];    /* 6 on, 3 off, 2 on, 3 off */

/**
 * Draw a dashed line from (x0,y0) to (x1,y1).
 * @dash  Dash pattern.  Pass NULL for a solid line.
 */
void lvg_canvas_draw_line_dashed(lvg_canvas_t *canvas,
                                   int x0, int y0, int x1, int y1,
                                   lvg_color_t color, int stroke_width,
                                   const lvg_dash_t *LVG_NULLABLE dash);

/**
 * Draw connected dashed line segments through @count points.
 */
void lvg_canvas_draw_polyline_dashed(lvg_canvas_t *canvas,
                                       const lvg_point_t *LVG_COUNTED(count) points, int count,
                                       lvg_color_t color, int stroke_width,
                                       const lvg_dash_t *LVG_NULLABLE dash);

/* ---- Anti-aliased lines (Xiaolin Wu) ------------------------------------ */

/**
 * Draw an anti-aliased line using Xiaolin Wu's algorithm.
 * Produces smooth sub-pixel blended edges.  stroke_width is always 1.
 */
void lvg_canvas_draw_line_aa(lvg_canvas_t *canvas,
                               float x0, float y0, float x1, float y1,
                               lvg_color_t color);

/**
 * Draw connected anti-aliased line segments (sub-pixel positions).
 */
void lvg_canvas_draw_polyline_aa(lvg_canvas_t *canvas,
                                   const float *LVG_COUNTED(point_count * 2) xy_pairs, int point_count,
                                   lvg_color_t color);

/* ---- Float-coordinate thick polyline ------------------------------------ */

/**
 * A 2D float point for sub-pixel coordinate drawing.
 */
typedef struct {
    float x, y;
} lvg_pointf_t;

/**
 * Draw a thick polyline with constant pixel width at sub-pixel float coords.
 *
 * This is the key primitive for map/vector rendering: the line width stays
 * constant in screen pixels regardless of the world-to-screen transform,
 * so borders and wireframes don't scale with zoom.
 *
 * Joins between segments use miter joins (clamped to avoid spikes).
 * End caps are flat (butt caps).
 *
 * @points       Array of float (x,y) vertices.
 * @count        Number of vertices (>= 2).
 * @color        Line colour.
 * @width        Line width in pixels (float, >= 0.5).
 * @closed       If true, connect last vertex back to first.
 */
void lvg_canvas_draw_thick_polyline(lvg_canvas_t *canvas,
                                      const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                      lvg_color_t color, float width,
                                      bool closed);

/* ---- Arrow heads -------------------------------------------------------- */

typedef enum {
    LVG_ARROW_NONE     = 0,
    LVG_ARROW_FILLED   = 1,  /* solid filled triangle             */
    LVG_ARROW_OPEN     = 2,  /* open V-shape                      */
    LVG_ARROW_DIAMOND  = 3,  /* filled diamond                    */
} lvg_arrow_style_t;

/**
 * Draw an arrow along a line from (x0,y0) to (x1,y1).
 *
 * @head_style  Arrow style at the (x1,y1) end.
 * @tail_style  Arrow style at the (x0,y0) end.
 * @head_size   Arrow head size in pixels (length from tip to base).
 */
void lvg_canvas_draw_arrow(lvg_canvas_t *canvas,
                             int x0, int y0, int x1, int y1,
                             lvg_color_t color, int stroke_width,
                             lvg_arrow_style_t head_style,
                             lvg_arrow_style_t tail_style,
                             int head_size);

/* ---- Pattern / hatch fill ----------------------------------------------- */

typedef enum {
    LVG_HATCH_HORIZONTAL   = 0,  /* horizontal lines      */
    LVG_HATCH_VERTICAL     = 1,  /* vertical lines        */
    LVG_HATCH_FORWARD_DIAG = 2,  /* lines going /         */
    LVG_HATCH_BACK_DIAG    = 3,  /* lines going \         */
    LVG_HATCH_CROSS        = 4,  /* + grid                */
    LVG_HATCH_DIAG_CROSS   = 5,  /* x diagonal grid       */
} lvg_hatch_style_t;

/**
 * Fill a rectangle with a hatching pattern.
 *
 * @bg_color   Background fill (use LVG_COLOR_TRANSPARENT for none).
 * @fg_color   Hatch line colour.
 * @style      Hatch style.
 * @spacing    Distance between hatch lines in pixels.
 * @line_width Width of each hatch line.
 */
void lvg_canvas_fill_rect_hatched(lvg_canvas_t *canvas,
                                    int x, int y, int w, int h,
                                    lvg_color_t bg_color,
                                    lvg_color_t fg_color,
                                    lvg_hatch_style_t style,
                                    int spacing, int line_width);

/**
 * Fill a convex polygon with a hatching pattern.
 */
void lvg_canvas_fill_polygon_hatched(lvg_canvas_t *canvas,
                                       const lvg_point_t *LVG_COUNTED(count) points, int count,
                                       lvg_color_t bg_color,
                                       lvg_color_t fg_color,
                                       lvg_hatch_style_t style,
                                       int spacing, int line_width);

/* ---- Bezier curves ------------------------------------------------------ */

/**
 * Draw a cubic Bezier curve from (x0,y0) to (x3,y3) with control points
 * (x1,y1) and (x2,y2).  Uses De Casteljau subdivision for flattening.
 */
void lvg_canvas_draw_bezier_cubic(lvg_canvas_t *canvas,
                                     float x0, float y0,
                                     float x1, float y1,
                                     float x2, float y2,
                                     float x3, float y3,
                                     lvg_color_t color, int stroke_width);

/**
 * Draw a quadratic Bezier curve from (x0,y0) to (x2,y2) with control
 * point (x1,y1).
 */
void lvg_canvas_draw_bezier_quad(lvg_canvas_t *canvas,
                                    float x0, float y0,
                                    float x1, float y1,
                                    float x2, float y2,
                                    lvg_color_t color, int stroke_width);

/**
 * Fill a closed cubic Bezier shape.  Draws two cubic curves (top and bottom
 * halves) and fills between them using scanline rasterization.
 */
void lvg_canvas_fill_bezier_cubic(lvg_canvas_t *canvas,
                                     float x0, float y0,
                                     float x1, float y1,
                                     float x2, float y2,
                                     float x3, float y3,
                                     lvg_color_t color);

/* ---- Line cap & join styles --------------------------------------------- */

typedef enum {
    LVG_LINE_CAP_BUTT   = 0,
    LVG_LINE_CAP_ROUND  = 1,
    LVG_LINE_CAP_SQUARE = 2,
} lvg_line_cap_t;

typedef enum {
    LVG_LINE_JOIN_MITER = 0,
    LVG_LINE_JOIN_ROUND = 1,
    LVG_LINE_JOIN_BEVEL = 2,
} lvg_line_join_t;

/* ---- Arcs --------------------------------------------------------------- */

/**
 * Draw a circular arc outline.
 *
 * @cx, @cy       Centre of the arc.
 * @radius        Arc radius.
 * @start_angle   Start angle in radians (0 = right, positive = counter-clockwise).
 * @sweep_angle   Sweep angle in radians (positive = counter-clockwise).
 * @color         Line colour.
 * @stroke_width  Line width in pixels.
 * @cap           Endpoint cap style.
 */
void lvg_canvas_draw_arc(lvg_canvas_t *canvas,
                            float cx, float cy, float radius,
                            float start_angle, float sweep_angle,
                            lvg_color_t color, int stroke_width,
                            lvg_line_cap_t cap);

/**
 * Fill a pie (closed sector).
 * The sector is formed by two radii and the arc between them.
 */
void lvg_canvas_fill_pie(lvg_canvas_t *canvas,
                            float cx, float cy, float radius,
                            float start_angle, float sweep_angle,
                            lvg_color_t color);

/* ---- Gradient fills ----------------------------------------------------- */

/** Maximum number of colour stops in a canvas gradient. */
#define LVG_CANVAS_GRADIENT_MAX_STOPS  16

typedef enum {
    LVG_CANVAS_GRADIENT_LINEAR = 0,
    LVG_CANVAS_GRADIENT_RADIAL = 1,
} lvg_canvas_gradient_type_t;

typedef struct {
    float      position;   /* 0.0 to 1.0 */
    lvg_color_t color;
} lvg_canvas_gradient_stop_t;

typedef struct {
    lvg_canvas_gradient_type_t type;
    int                 stop_count;
    lvg_canvas_gradient_stop_t stops[LVG_CANVAS_GRADIENT_MAX_STOPS];

    /* Linear: (x0,y0) → (x1,y1) */
    /* Radial: centre (cx,cy), radius r */
    float x0, y0, x1, y1;
    float cx, cy, r;
} lvg_canvas_gradient_t;

/** Fill a rectangle with a gradient. */
void lvg_canvas_fill_rect_gradient(lvg_canvas_t *canvas,
                                      int x, int y, int w, int h,
                                      const lvg_canvas_gradient_t *grad);

/** Fill a circle with a gradient. */
void lvg_canvas_fill_circle_gradient(lvg_canvas_t *canvas,
                                        int cx, int cy, int r,
                                        const lvg_canvas_gradient_t *grad);

/* ---- Blend / composite modes -------------------------------------------- */

typedef enum {
    LVG_CANVAS_BLEND_SRC_OVER   = 0,   /* default Porter-Duff SRC_OVER         */
    LVG_CANVAS_BLEND_MULTIPLY   = 1,   /* result = src * dst                    */
    LVG_CANVAS_BLEND_SCREEN     = 2,   /* result = src + dst - src*dst          */
    LVG_CANVAS_BLEND_OVERLAY    = 3,   /* multiply or screen depending on dst   */
    LVG_CANVAS_BLEND_DARKEN     = 4,   /* min(src, dst)                         */
    LVG_CANVAS_BLEND_LIGHTEN    = 5,   /* max(src, dst)                         */
    LVG_CANVAS_BLEND_DIFFERENCE = 6,   /* |src - dst|                           */
    LVG_CANVAS_BLEND_EXCLUSION  = 7,   /* src + dst - 2*src*dst                 */
    LVG_CANVAS_BLEND_PLUS       = 8,   /* saturating add                        */
} lvg_canvas_blend_mode_t;

/**
 * Fill a rectangle using a specified blend mode instead of default SRC_OVER.
 */
void lvg_canvas_fill_rect_blended(lvg_canvas_t *canvas,
                                     int x, int y, int w, int h,
                                     lvg_color_t color,
                                     lvg_canvas_blend_mode_t mode);

/**
 * Draw a thick polyline with configurable cap and join styles.
 */
void lvg_canvas_draw_styled_polyline(lvg_canvas_t *canvas,
                                        const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                        lvg_color_t color, float width,
                                        bool closed,
                                        lvg_line_cap_t cap,
                                        lvg_line_join_t join);

/* ---- Fill rules --------------------------------------------------------- */

typedef enum {
    LVG_FILL_RULE_NONZERO = 0,
    LVG_FILL_RULE_EVENODD = 1,
} lvg_fill_rule_t;

/**
 * Fill an arbitrary (possibly concave/self-intersecting) polygon using
 * the specified fill rule.
 *
 * @points  Array of vertices.
 * @count   Number of vertices (>= 3).
 * @color   Fill colour.
 * @rule    Fill rule (winding or even-odd).
 */
void lvg_canvas_fill_polygon_ex(lvg_canvas_t *canvas,
                                   const lvg_point_t *LVG_COUNTED(count) points, int count,
                                   lvg_color_t color,
                                   lvg_fill_rule_t rule);

/**
 * Float-precision analogue of lvg_canvas_fill_polygon_ex().
 * Software polygon coordinates must be finite with magnitude below 2^22
 * pixels. The software renderer ignores fills outside that domain.
 * The software rasteriser uses sub-scanline analytic-coverage AA (smooth edges; matches
 * blend2d/thorvg quality). Backends that only expose an integer-input
 * fill receive the polygon rounded to int.
 */
void lvg_canvas_fill_polygonf_ex(lvg_canvas_t *canvas,
                                    const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                    lvg_color_t color,
                                    lvg_fill_rule_t rule);

/**
 * Fill multiple closed sub-contours packed back-to-back in @points
 * (@contour_lengths[k] vertices each, summing to @count) as a SINGLE shape:
 * every contour's edges feed one rasteriser pass so the fill rule is applied
 * across all of them. This is what carves out holes (glyph counters, donut
 * shapes); filling each contour separately would fill the holes solid.
 *
 * @points           Concatenated vertices of all contours.
 * @count            Total vertex count (>= 3).
 * @contour_lengths  Per-contour vertex counts (summing to @count). NULL = one
 *                   contour spanning all @count points.
 * @n_contours       Number of entries in @contour_lengths.
 */
void lvg_canvas_fill_polygonsf_ex(lvg_canvas_t *canvas,
                                     const lvg_pointf_t *LVG_COUNTED(count) points, int count,
                                     const int *LVG_NULLABLE LVG_COUNTED(n_contours) contour_lengths,
                                     int n_contours,
                                     lvg_color_t color,
                                     lvg_fill_rule_t rule);

/* ---- Blit / composite --------------------------------------------------- */

/**
 * Copy pixels from @src into this canvas (no blending — destination alpha is
 * overwritten).
 *
 * @src_rect  Region of @src to copy; pass NULL for the full @src surface.
 * @dst_x/@dst_y  Top-left destination in canvas coordinates.
 */
void lvg_canvas_blit(lvg_canvas_t *canvas, int dst_x, int dst_y,
                      const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect);

/**
 * Blend @src into this canvas using per-pixel SRC_OVER alpha compositing.
 *
 * @src_rect  Region of @src to blend; pass NULL for the full @src surface.
 * @dst_x/@dst_y  Top-left destination in canvas coordinates.
 */
void lvg_canvas_blend(lvg_canvas_t *canvas, int dst_x, int dst_y,
                       const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect);

/**
 * Blend an 8-bit coverage mask tinted with a single colour, using SRC_OVER.
 *
 * This is the primitive a glyph/icon cache composites with: @mask holds one
 * coverage byte (0–255) per pixel; each destination pixel is blended with
 * @colour at effective alpha `mask * alpha(colour) / 255`.  Zero-coverage
 * pixels are skipped.  The mask rectangle is clipped against the canvas
 * bounds and current clip, like lvg_canvas_blend().
 *
 * @mask         Coverage bytes, row-major.
 * @mask_size    Number of bytes in @mask. Too few for the size: no drawing.
 * @mask_w/@mask_h  Mask dimensions in pixels.
 * @mask_stride  Bytes between mask rows (>= @mask_w).
 * @dst_x/@dst_y Top-left destination in canvas coordinates.
 */
void lvg_canvas_blend_mask8(lvg_canvas_t *canvas, int dst_x, int dst_y,
                            const uint8_t *LVG_COUNTED(mask_size) mask, size_t mask_size,
                            int mask_w, int mask_h, int mask_stride, lvg_color_t colour);

/**
 * Draw and optionally scale an image into the canvas using SRC_OVER.
 *
 * @dst_w/@dst_h  Destination size in canvas coordinates.
 * @src_rect      Source region within @src; pass NULL for the full image.
 * @filter        Sampling filter used when scaling.
 */
void lvg_canvas_draw_image(lvg_canvas_t *canvas,
                            int dst_x, int dst_y, int dst_w, int dst_h,
                            const lvg_surface_view_t *src,
                      const lvg_rect_t *LVG_NULLABLE src_rect,
                            lvg_image_filter_t filter);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTVG_CANVAS_H */
