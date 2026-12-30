/*
 * lightui/stroke_icon.h — Built-in stroke-geometry icons
 *
 * A small set of stroke-geometry icons drawn through the canvas polyline
 * primitives (no font, no texture).  Geometry lives in a normalized 0..100
 * coordinate box and scales to any pixel size.  Distinct from the
 * editor-scoped lui_icon_t media icons in editor_widgets.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTUI_STROKE_ICON_H
#define LIGHTUI_STROKE_ICON_H

#include "layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LUI_STROKE_ICON_NONE = 0,
    LUI_STROKE_ICON_CHEVRON_RIGHT,
    LUI_STROKE_ICON_CHEVRON_LEFT,
    LUI_STROKE_ICON_CHEVRON_DOWN,
    LUI_STROKE_ICON_CHEVRON_UP,
    LUI_STROKE_ICON_CHECK,
    LUI_STROKE_ICON_CROSS,
    LUI_STROKE_ICON_PLUS,
    LUI_STROKE_ICON_MINUS,
    LUI_STROKE_ICON_ARROW_RIGHT,
    LUI_STROKE_ICON_SEARCH,
    LUI_STROKE_ICON_GEAR,
    LUI_STROKE_ICON_FOLDER,
    LUI_STROKE_ICON_FILE,
    LUI_STROKE_ICON_TRASH,
    LUI_STROKE_ICON_COPY,
    LUI_STROKE_ICON_EYE,
    LUI_STROKE_ICON_STAR,
    LUI_STROKE_ICON_HEART,
    LUI_STROKE_ICON_MENU,
    LUI_STROKE_ICON_CALENDAR,
    LUI_STROKE_ICON_CLOCK,
    LUI_STROKE_ICON_USER,
    LUI_STROKE_ICON_HOME,
    LUI_STROKE_ICON_INFO,
    LUI_STROKE_ICON_WARNING,
    LUI_STROKE_ICON_COUNT
} lui_stroke_icon_id_t;

/**
 * Draw an icon with its 0,0 corner at (@x, @y), @size pixels square.
 * Stroke width scales with @size.  Unknown ids draw nothing.
 *
 * Drawing goes through a small coverage-mask cache (see
 * lui_stroke_icon_cache_enable) so repeated (icon, size) pairs cost one
 * tinted blit after the first frame.
 */
void lui_stroke_icon_draw(lvg_canvas_t *canvas, lui_stroke_icon_id_t id,
                          int x, int y, int size, lvg_color_t color);

/**
 * Enable or disable the coverage-mask cache (default: enabled).  Disabling
 * flushes it; every draw then rasterizes the strokes directly.  Not
 * thread-safe — call from the render thread.
 */
void lui_stroke_icon_cache_enable(bool on);

/** Drop all cached icon masks.  Not thread-safe. */
void lui_stroke_icon_cache_flush(void);

/** Number of (icon, size) masks currently cached. */
int lui_stroke_icon_cache_count(void);

typedef struct {
    lui_widget_t  widget;   /* add to tree                              */
    lui_stroke_icon_id_t icon;     /* which glyph to draw                      */
    int           size;     /* square size in pixels (default 16)       */
    lvg_color_t   color;    /* stroke colour                            */
} lui_stroke_icon_t;

/** Initialise an icon widget (HUG sizing, measures to @size). */
void lui_stroke_icon_init(lui_stroke_icon_t *ic, lui_stroke_icon_id_t icon,
                          int size);

/** Get the widget node. */
static inline lui_widget_t *lui_stroke_icon_widget(lui_stroke_icon_t *ic) {
    return &ic->widget;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTUI_STROKE_ICON_H */
