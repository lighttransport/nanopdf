/*
 * vlist.c — Virtualized list widget
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightui/vlist.h>
#include <limits.h>

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static inline int lui__v_max(int a, int b) { return a > b ? a : b; }
static inline int lui__v_min(int a, int b) { return a < b ? a : b; }

static int lui__v_row_height(const lui_vlist_t *v)
{
    return v->row_height > 0 ? v->row_height : 1;
}

static void lui__v_clamp(lui_vlist_t *v)
{
    long long max_y = lui_vlist_content_height(v) -
                      (long long)v->widget.computed.height;
    if (max_y < 0) max_y = 0;
    if (max_y > (long long)INT_MAX) max_y = INT_MAX;

    if (v->scroll_y < 0) v->scroll_y = 0;
    if (v->scroll_y > (int)max_y) v->scroll_y = (int)max_y;
}

/* Thumb rect for a given scroll position (screen coordinates).  Shared by
 * the draw path and any future damage path so the two never disagree. */
static lvg_rect_t vlist_vthumb_rect(const lui_vlist_t *v, const lvg_rect_t *vp,
                                    int scroll_y)
{
    long long content = lui_vlist_content_height(v);
    if (content <= vp->height || v->scrollbar_width <= 0)
        return lvg_rect_make(0, 0, 0, 0);

    int sbw = v->scrollbar_width;
    int track_x = vp->x + vp->width - sbw;
    int track_h = vp->height;
    int thumb_h = lui__v_max(16,
        (int)((long long)vp->height * vp->height / content));
    thumb_h = lui__v_min(thumb_h, track_h);
    long long max_scroll = content - vp->height;
    int thumb_y = vp->y;
    if (max_scroll > 0)
        thumb_y += (int)((long long)scroll_y * (track_h - thumb_h) / max_scroll);
    return lvg_rect_make(track_x + 1, thumb_y,
                         lui__v_max(1, sbw - 2), thumb_h);
}

/* -------------------------------------------------------------------------
 * Callbacks
 * ------------------------------------------------------------------------- */

static void vlist_draw(lui_widget_t *w, lvg_canvas_t *canvas)
{
    lui_vlist_t *v = (lui_vlist_t *)w;
    lvg_rect_t vp = lui_widget_absolute_rect(w);
    if (lvg_rect_is_empty(&vp)) return;

    /* Background */
    if (LVG_COLOR_A(v->bg) > 0)
        lvg_canvas_fill_rect(canvas, vp.x, vp.y, vp.width, vp.height, v->bg);

    /* Clip to the viewport WITHOUT widening an existing dirty clip, matching
     * scroll.c — the caller may have set a small damage rect. */
    lvg_rect_t old_clip = canvas->_clip;
    lvg_rect_t clip = lvg_rect_intersect(&vp, &old_clip);

    if (!lvg_rect_is_empty(&clip) && v->draw_row) {
        lvg_canvas_set_clip(canvas, &clip);

        size_t first, last;
        lui_vlist_visible_range(v, vp.height, &first, &last);

        int rh = lui__v_row_height(v);
        long long y = (long long)vp.y + (long long)first * rh - v->scroll_y;
        for (size_t row = first; row < last; row++) {
            lvg_rect_t row_rect = lvg_rect_make(vp.x, (int)y, vp.width, rh);
            v->draw_row(canvas, row, row_rect, v->draw_row_user);
            y += rh;
        }

        lvg_canvas_set_clip(canvas, &old_clip);
    }

    /* Vertical scrollbar if the rows overflow the viewport */
    if (lui_vlist_content_height(v) > vp.height && v->scrollbar_width > 0) {
        int track_x = vp.x + vp.width - v->scrollbar_width;

        lvg_canvas_fill_rect(canvas, track_x, vp.y,
                             v->scrollbar_width, vp.height,
                             LVG_COLOR_ARGB(0x30, 0xFF, 0xFF, 0xFF));

        lvg_rect_t thumb = vlist_vthumb_rect(v, &vp, v->scroll_y);
        lvg_canvas_fill_rounded_rect(canvas, thumb.x, thumb.y,
                                     thumb.width, thumb.height,
                                     lui__v_max(1, v->scrollbar_width - 2) / 2,
                                     v->scrollbar_color);
    }
}

static int vlist_event(lui_widget_t *w, const lui_event_t *event)
{
    lui_vlist_t *v = (lui_vlist_t *)w;

    if (event->type == LUI_EVENT_SCROLL) {
        int old_y = v->scroll_y;
        lui_vlist_scroll_by(v, (int)(event->data.scroll.delta_y * v->scroll_speed));
        /* Consume only if the scroll position actually changed */
        return v->scroll_y != old_y ? 1 : 0;
    }

    if (event->type == LUI_EVENT_KEY_DOWN) {
        int old_y = v->scroll_y;
        int rh = lui__v_row_height(v);
        int page = lui__v_max(1, w->computed.height / rh) * rh;

        switch (event->data.key.key) {
        case LUI_KEY_UP:         lui_vlist_scroll_by(v, -rh);  break;
        case LUI_KEY_DOWN:       lui_vlist_scroll_by(v, rh);   break;
        case LUI_KEY_PAGE_UP:    lui_vlist_scroll_by(v, -page); break;
        case LUI_KEY_PAGE_DOWN:  lui_vlist_scroll_by(v, page); break;
        case LUI_KEY_HOME:       lui_vlist_set_scroll(v, 0);   break;
        case LUI_KEY_END:        lui_vlist_set_scroll(v, INT_MAX); break;
        default: return 0;
        }
        return v->scroll_y != old_y ? 1 : 0;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void lui_vlist_init(lui_vlist_t *v)
{
    if (!v) return;

    lui_widget_init(&v->widget);
    v->widget.width  = lvg_size_fill(1);
    v->widget.height = lvg_size_fill(1);
    v->widget.draw    = vlist_draw;
    v->widget.on_event = vlist_event;
    v->widget.flags   = LUI_WIDGET_DRAWS_CHILDREN;

    v->row_count       = 0;
    v->row_height      = 28;
    v->scroll_y        = 0;
    v->scroll_speed    = 32;
    v->bg              = LVG_COLOR_TRANSPARENT;
    v->scrollbar_color = LVG_COLOR_ARGB(0x80, 0xA0, 0xA0, 0xA0);
    v->scrollbar_width = 8;
    v->draw_row        = NULL;
    v->draw_row_user   = NULL;
}

void lui_vlist_set_rows(lui_vlist_t *v, size_t count)
{
    if (!v) return;
    v->row_count = count;
    lui__v_clamp(v);
    lui_widget_invalidate(&v->widget);
}

void lui_vlist_set_row_callback(lui_vlist_t *v, lui_vlist_draw_row_fn fn,
                                void *user)
{
    if (!v) return;
    v->draw_row = fn;
    v->draw_row_user = user;
    lui_widget_invalidate(&v->widget);
}

void lui_vlist_set_scroll(lui_vlist_t *v, int y)
{
    if (!v) return;
    v->scroll_y = y;
    lui__v_clamp(v);
    lui_widget_invalidate(&v->widget);
}

void lui_vlist_scroll_by(lui_vlist_t *v, int dy)
{
    if (!v) return;
    v->scroll_y += dy;
    lui__v_clamp(v);
    lui_widget_invalidate(&v->widget);
}

long long lui_vlist_content_height(const lui_vlist_t *v)
{
    if (!v) return 0;
    return (long long)v->row_count * (long long)lui__v_row_height(v);
}

void lui_vlist_visible_range(const lui_vlist_t *v, int viewport_height,
                             size_t *first, size_t *last)
{
    if (first) *first = 0;
    if (last)  *last = 0;
    if (!v || viewport_height <= 0) return;

    int rh = lui__v_row_height(v);
    size_t f = (size_t)(v->scroll_y < 0 ? 0 : v->scroll_y / rh);
    if (f > v->row_count) f = v->row_count;

    size_t span = (size_t)((viewport_height + rh - 1) / rh) + 1;
    size_t l = f + span;
    if (l > v->row_count) l = v->row_count;

    if (first) *first = f;
    if (last)  *last = l;
}
