/*
 * stroke_icon.c — Built-in stroke-geometry icons
 *
 * Icons are vector stroke geometry re-rasterized on every draw, which gets
 * expensive when the same glyph appears many times per frame (toolbars,
 * lists, icon grids).  Drawing therefore goes through a small coverage-mask
 * cache — the same structure as a font glyph cache:
 *
 *   1. The first draw of an (icon, size) pair rasterizes the strokes in
 *      white into an offscreen surface and keeps the 8-bit coverage mask.
 *   2. Every draw — including the first — composites the mask tinted with
 *      the requested colour via lvg_canvas_blend_mask8().
 *
 * The mask is keyed by (icon id, size) only; colour is applied at blit
 * time, so any number of colours costs one blit.  The tinted blit is
 * pixel-identical to the direct stroke path for opaque colours and differs
 * only inside stroke overlaps of translucent colours.
 *
 * The cache is not thread-safe; draw from the render thread (like the
 * LightType blend-table cache).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <internal/lui_stroke_icon_geom.h>
#include <lightui/stroke_icon.h>
#include <lightui/style.h>
#include <lightvg/surface.h>

#include <stdlib.h>

/* -------------------------------------------------------------------------
 * Stroke rasterization (shared by the cache and the fallback path)
 * ------------------------------------------------------------------------- */

/* Longest stroke in the table is a 13-point closed circle; +1 slack. */
#define LUI__ICON_MAX_STROKE 16

static void lui__stroke_flush(lvg_canvas_t *canvas,
                              const lvg_pointf_t *stroke, int n,
                              float width, lvg_color_t color)
{
    if (n >= 2) {
        lvg_canvas_draw_styled_polyline(canvas, stroke, n, color,
                                        width, false,
                                        LVG_LINE_CAP_ROUND,
                                        LVG_LINE_JOIN_ROUND);
    } else if (n == 1) {
        /* Single point = dot (round cap of a zero-length stroke) */
        int r = (int)(width / 2.0f + 0.5f);
        if (r < 1) r = 1;
        lvg_canvas_fill_circle(canvas,
                               (int)(stroke[0].x + 0.5f),
                               (int)(stroke[0].y + 0.5f),
                               r, color);
    }
}

static void lui__draw_strokes(lvg_canvas_t *canvas, int icon_id,
                              int x, int y, int size, lvg_color_t color)
{
    int len = 0;
    const int *pts = lui__stroke_icon_geom(icon_id, &len);
    if (!pts || len < 2) return;

    float scale = (float)size / 100.0f;
    float width = (float)size * 8.0f / 100.0f;
    if (width < 1.0f) width = 1.0f;

    lvg_pointf_t stroke[LUI__ICON_MAX_STROKE];
    int n = 0;
    for (int i = 0; i + 1 < len; i += 2) {
        if (pts[i] < 0) {
            /* Stroke break */
            lui__stroke_flush(canvas, stroke, n, width, color);
            n = 0;
            continue;
        }
        if (n < LUI__ICON_MAX_STROKE) {
            stroke[n].x = (float)x + (float)pts[i]     * scale;
            stroke[n].y = (float)y + (float)pts[i + 1] * scale;
            n++;
        }
    }
    lui__stroke_flush(canvas, stroke, n, width, color);
}

/* -------------------------------------------------------------------------
 * Coverage-mask cache
 * ------------------------------------------------------------------------- */

#define LUI__ICON_CACHE_ENTRIES 48
#define LUI__ICON_CACHE_MAX_SIZE 128  /* larger glyphs bypass the cache */
#define LUI__ICON_MASK_PAD 1          /* AA fringe around the glyph box */

typedef struct {
    lui_stroke_icon_id_t id;
    int      size;
    uint32_t stamp;                /* LRU clock */
    uint8_t *mask;                 /* (dim * dim) coverage bytes; NULL = free */
    int      dim;
} icon_cache_entry_t;

static icon_cache_entry_t g_icon_cache[LUI__ICON_CACHE_ENTRIES];
static uint32_t g_icon_cache_clock;
static int g_icon_cache_enabled = 1;

void lui_stroke_icon_cache_enable(bool on)
{
    g_icon_cache_enabled = on ? 1 : 0;
    if (!on) lui_stroke_icon_cache_flush();
}

void lui_stroke_icon_cache_flush(void)
{
    for (int i = 0; i < LUI__ICON_CACHE_ENTRIES; i++) {
        free(g_icon_cache[i].mask);
        g_icon_cache[i].mask = NULL;
        g_icon_cache[i].id = LUI_STROKE_ICON_NONE;
        g_icon_cache[i].size = 0;
    }
}

int lui_stroke_icon_cache_count(void)
{
    int n = 0;
    for (int i = 0; i < LUI__ICON_CACHE_ENTRIES; i++)
        if (g_icon_cache[i].mask) n++;
    return n;
}

/* Rasterize @icon_id at @size into an 8-bit coverage mask (white strokes on
 * a transparent surface; the alpha channel is the coverage). */
static uint8_t *lui__icon_render_mask(lui_stroke_icon_id_t id, int size,
                                      int dim)
{
    lvg_surface_t *surf = lvg_surface_create(dim, dim);
    if (!surf) return NULL;

    lvg_canvas_t cv;
    cv = lvg_canvas_begin(surf);
    lui__draw_strokes(&cv, (int)id, LUI__ICON_MASK_PAD, LUI__ICON_MASK_PAD,
                      size, 0xFFFFFFFFu);

    size_t bytes = (size_t)dim * (size_t)dim;
    uint8_t *mask = (uint8_t *)malloc(bytes);
    if (mask) {
        for (int row = 0; row < dim; row++) {
            const uint32_t *src = &surf->pixels[(size_t)row * surf->stride];
            uint8_t *dst = mask + (size_t)row * dim;
            for (int col = 0; col < dim; col++)
                dst[col] = (uint8_t)(src[col] >> 24);
        }
    }
    lvg_surface_destroy(surf);
    return mask;
}

static icon_cache_entry_t *lui__icon_cache_lookup(lui_stroke_icon_id_t id,
                                                  int size)
{
    /* Prefer a live match; otherwise evict the oldest entry. */
    icon_cache_entry_t *free_entry = NULL;
    icon_cache_entry_t *oldest = &g_icon_cache[0];

    for (int i = 0; i < LUI__ICON_CACHE_ENTRIES; i++) {
        icon_cache_entry_t *e = &g_icon_cache[i];
        if (e->mask && e->id == id && e->size == size) {
            e->stamp = ++g_icon_cache_clock;
            return e;
        }
        if (!e->mask && !free_entry) free_entry = e;
        if (e->stamp < oldest->stamp) oldest = e;
    }

    icon_cache_entry_t *e = free_entry ? free_entry : oldest;
    if (!free_entry) {
        free(e->mask);          /* drop the evicted mask */
        e->mask = NULL;
    }

    e->dim = size + 2 * LUI__ICON_MASK_PAD;
    e->mask = lui__icon_render_mask(id, size, e->dim);
    if (!e->mask) return NULL;
    e->id = id;
    e->size = size;
    e->stamp = ++g_icon_cache_clock;
    return e;
}

/* -------------------------------------------------------------------------
 * Public drawing
 * ------------------------------------------------------------------------- */

void lui_stroke_icon_draw(lvg_canvas_t *canvas, lui_stroke_icon_id_t id,
                          int x, int y, int size, lvg_color_t color)
{
    if (!canvas || size <= 0) return;
    if (id <= LUI_STROKE_ICON_NONE || id >= LUI_STROKE_ICON_COUNT) return;

    if (g_icon_cache_enabled && size <= LUI__ICON_CACHE_MAX_SIZE) {
        icon_cache_entry_t *e = lui__icon_cache_lookup(id, size);
        if (e && e->mask) {
            lvg_canvas_blend_mask8(canvas,
                                   x - LUI__ICON_MASK_PAD,
                                   y - LUI__ICON_MASK_PAD,
                                   e->mask, (size_t)e->dim * e->dim,
                                   e->dim, e->dim, e->dim, color);
            return;
        }
    }

    /* Fallback: rasterize the strokes directly (cache off, oversized glyph,
     * or mask allocation failed). */
    lui__draw_strokes(canvas, (int)id, x, y, size, color);
}

/* -------------------------------------------------------------------------
 * Widget wrapper
 * ------------------------------------------------------------------------- */

static int icon_measure(const lui_widget_t *w, int *out_w, int *out_h,
                        void *user)
{
    const lui_stroke_icon_t *ic = (const lui_stroke_icon_t *)w;
    (void)user;
    *out_w = ic->size;
    *out_h = ic->size;
    return 0;
}

static void icon_draw(lui_widget_t *w, lvg_canvas_t *canvas)
{
    lui_stroke_icon_t *ic = (lui_stroke_icon_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w);
    if (lvg_rect_is_empty(&r)) return;

    /* Centre the glyph inside the widget bounds */
    int gx = r.x + (r.width  - ic->size) / 2;
    int gy = r.y + (r.height - ic->size) / 2;
    lui_stroke_icon_draw(canvas, ic->icon, gx, gy, ic->size, ic->color);
}

void lui_stroke_icon_init(lui_stroke_icon_t *ic, lui_stroke_icon_id_t icon,
                          int size)
{
    if (!ic) return;

    lui_widget_init(&ic->widget);
    ic->widget.width   = lvg_size_hug(0);
    ic->widget.height  = lvg_size_hug(0);
    ic->widget.measure = icon_measure;
    ic->widget.draw    = icon_draw;

    ic->icon  = icon;
    ic->size  = size > 0 ? size : 16;
    ic->color = LUI_STYLE_TEXT;
}
