/*
 * lightui/vlist.h — Virtualized list widget
 *
 * A scrollable list that realizes only the visible rows.  Row content is
 * produced by a draw callback invoked once per visible row, so the widget
 * holds no per-row state and handles millions of rows with constant memory.
 *
 * Usage:
 *   lui_vlist_t list;
 *   lui_vlist_init(&list);
 *   list.widget.width  = lvg_size_fill(1);
 *   list.widget.height = lvg_size_fill(1);
 *   lui_vlist_set_rows(&list, 100000);
 *   lui_vlist_set_row_callback(&list, draw_row, user);
 *   lui_widget_add_child(&parent, &list.widget);
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTUI_VLIST_H
#define LIGHTUI_VLIST_H

#include <stddef.h>
#include "layout.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Row draw callback.  Invoked once per visible row during drawing, in
 * increasing row order.  @row_rect is in absolute (surface) coordinates and
 * spans the viewport width (the scrollbar is drawn on top of the last
 * `scrollbar_width` pixels).
 */
typedef void (*lui_vlist_draw_row_fn)(lvg_canvas_t *canvas, size_t row,
                                      lvg_rect_t row_rect, void *user);

typedef struct {
    lui_widget_t          widget;          /* add to tree                     */
    size_t                row_count;       /* logical row count               */
    int                   row_height;      /* pixels per row (default 28)     */
    int                   scroll_y;        /* current vertical offset         */
    int                   scroll_speed;    /* pixels per scroll tick (def 32) */
    lvg_color_t           bg;              /* background colour               */
    lvg_color_t           scrollbar_color; /* scrollbar thumb colour          */
    int                   scrollbar_width; /* thumb track width (default 8)   */
    lui_vlist_draw_row_fn draw_row;        /* per-row draw callback           */
    void                 *draw_row_user;
} lui_vlist_t;

/** Initialise a virtual list: FILL sizing, 0 rows, default row height. */
void lui_vlist_init(lui_vlist_t *v);

/** Set the logical row count.  Clamps the scroll offset and invalidates. */
void lui_vlist_set_rows(lui_vlist_t *v, size_t count);

/** Set (or replace) the per-row draw callback.  NULL clears it. */
void lui_vlist_set_row_callback(lui_vlist_t *v, lui_vlist_draw_row_fn fn,
                                void *user);

/** Set the scroll offset in pixels (clamped to the valid range). */
void lui_vlist_set_scroll(lui_vlist_t *v, int y);

/** Scroll by a delta in pixels (positive = down). */
void lui_vlist_scroll_by(lui_vlist_t *v, int dy);

/** Total content height in pixels (@row_count * @row_height). */
long long lui_vlist_content_height(const lui_vlist_t *v);

/**
 * Visible row range for the current scroll offset and viewport.
 * Writes [first, last) — @last is exclusive, never greater than row_count.
 * Either output pointer may be NULL.
 */
void lui_vlist_visible_range(const lui_vlist_t *v, int viewport_height,
                             size_t *first, size_t *last);

/** Get the widget node. */
static inline lui_widget_t *lui_vlist_widget(lui_vlist_t *v) {
    return &v->widget;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTUI_VLIST_H */
