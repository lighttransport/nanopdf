/*
 * scroll.c — Scrollable container widget
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightui/scroll.h>

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static inline int lui__s_max(int a, int b) { return a > b ? a : b; }
static inline int lui__s_min(int a, int b) { return a < b ? a : b; }

static void lui__scroll_clamp(lui_scroll_t *s)
{
    int max_x = lui__s_max(0, s->content_width  - s->widget.computed.width);
    int max_y = lui__s_max(0, s->content_height - s->widget.computed.height);

    if (s->scroll_x < 0) s->scroll_x = 0;
    if (s->scroll_x > max_x) s->scroll_x = max_x;
    if (s->scroll_y < 0) s->scroll_y = 0;
    if (s->scroll_y > max_y) s->scroll_y = max_y;
}

/* -------------------------------------------------------------------------
 * Draw callback
 *
 * Clips to viewport, offsets content by scroll, draws children, then
 * renders scrollbar overlays.
 * ------------------------------------------------------------------------- */

static void lui__draw_subtree_offset(lui_widget_t *w, lvg_canvas_t *canvas,
                                      int ox, int oy)
{
    if (!w) return;

    /* Temporarily adjust only this subtree root. Descendant absolute
     * positions already include their parent position, so applying the same
     * offset recursively would double-shift nested widgets. */
    w->computed.x += ox;
    w->computed.y += oy;

    /* Cull against the active clip.  The scroll viewport can be much taller
     * than the dirty band being repainted; without this test every off-screen
     * list item still runs its draw callback. */
    lvg_rect_t abs = lui_widget_absolute_rect(w);
    if (lvg_rect_overlaps(&abs, &canvas->_clip) && w->draw)
        w->draw(w, canvas);

    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__draw_subtree_offset(c, canvas, 0, 0);

    /* Restore */
    w->computed.x -= ox;
    w->computed.y -= oy;
}

/* Thumb rect for a given scroll position (screen coordinates).  Shared by
 * the draw path and the scroll-blit damage path so the two never disagree. */
static lvg_rect_t scroll_vthumb_rect(const lui_scroll_t *s,
                                     const lvg_rect_t *vp, int scroll_y)
{
    if (s->content_height <= vp->height || s->scrollbar_width <= 0)
        return lvg_rect_make(0, 0, 0, 0);

    int sbw = s->scrollbar_width;
    int track_x = vp->x + vp->width - sbw;
    int track_h = vp->height;
    int thumb_h = lui__s_max(16,
        (int)((long long)vp->height * vp->height / s->content_height));
    thumb_h = lui__s_min(thumb_h, track_h);
    int max_scroll = s->content_height - vp->height;
    int thumb_y = vp->y;
    if (max_scroll > 0)
        thumb_y += (int)((long long)scroll_y * (track_h - thumb_h) / max_scroll);
    return lvg_rect_make(track_x + 1, thumb_y,
                         lui__s_max(1, sbw - 2), thumb_h);
}

static lvg_rect_t scroll_hthumb_rect(const lui_scroll_t *s,
                                     const lvg_rect_t *vp, int scroll_x)
{
    if (s->content_width <= vp->width || s->scrollbar_width <= 0)
        return lvg_rect_make(0, 0, 0, 0);

    int sbw = s->scrollbar_width;
    int track_y = vp->y + vp->height - sbw;
    int track_w = vp->width;
    if (s->content_height > vp->height)
        track_w -= sbw;  /* avoid overlap with vertical */
    if (track_w <= 0)
        return lvg_rect_make(0, 0, 0, 0);

    int thumb_w = lui__s_max(16,
        (int)((long long)vp->width * track_w / s->content_width));
    thumb_w = lui__s_min(thumb_w, track_w);
    int max_scroll = s->content_width - vp->width;
    int thumb_x = vp->x;
    if (max_scroll > 0)
        thumb_x += (int)((long long)scroll_x * (track_w - thumb_w) / max_scroll);
    return lvg_rect_make(thumb_x, track_y + 1, thumb_w,
                         lui__s_max(1, sbw - 2));
}

static void scroll_draw(lui_widget_t *w, lvg_canvas_t *canvas)
{
    lui_scroll_t *s = (lui_scroll_t *)w;
    lvg_rect_t vp = lui_widget_absolute_rect(w);

    /* Background */
    if (LVG_COLOR_A(s->bg) > 0)
        lvg_canvas_fill_rect(canvas, vp.x, vp.y, vp.width, vp.height, s->bg);

    /* Clip to the viewport WITHOUT widening an existing dirty clip.  The
     * caller may have set a small damage rect; replacing it with the whole
     * viewport turns every partial redraw into a full-viewport one. */
    lvg_rect_t old_clip = canvas->_clip;
    lvg_rect_t clip = lvg_rect_intersect(&vp, &old_clip);
    if (!lvg_rect_is_empty(&clip))
        lvg_canvas_set_clip(canvas, &clip);

    /* Draw content children with scroll offset */
    int ox = vp.x - s->scroll_x;
    int oy = vp.y - s->scroll_y;

    if (!lvg_rect_is_empty(&clip)) {
        for (lui_widget_t *c = s->content.first_child; c; c = c->next_sibling)
            lui__draw_subtree_offset(c, canvas, ox, oy);
        lvg_canvas_set_clip(canvas, &old_clip);
    }

    /* Draw vertical scrollbar if content overflows */
    if (s->content_height > vp.height && s->scrollbar_width > 0) {
        int track_x = vp.x + vp.width - s->scrollbar_width;

        /* Track background */
        lvg_canvas_fill_rect(canvas, track_x, vp.y,
                              s->scrollbar_width, vp.height,
                              LVG_COLOR_ARGB(0x30, 0xFF, 0xFF, 0xFF));

        /* Thumb */
        lvg_rect_t thumb = scroll_vthumb_rect(s, &vp, s->scroll_y);
        lvg_canvas_fill_rounded_rect(canvas, thumb.x, thumb.y,
                                      thumb.width, thumb.height,
                                      lui__s_max(1, s->scrollbar_width - 2) / 2,
                                      s->scrollbar_color);
    }

    /* Draw horizontal scrollbar if content overflows */
    if (s->content_width > vp.width && s->scrollbar_width > 0) {
        int track_y = vp.y + vp.height - s->scrollbar_width;
        int track_w = vp.width;
        if (s->content_height > vp.height)
            track_w -= s->scrollbar_width;  /* avoid overlap with vertical */

        lvg_canvas_fill_rect(canvas, vp.x, track_y,
                              track_w, s->scrollbar_width,
                              LVG_COLOR_ARGB(0x30, 0xFF, 0xFF, 0xFF));

        lvg_rect_t thumb = scroll_hthumb_rect(s, &vp, s->scroll_x);
        lvg_canvas_fill_rounded_rect(canvas, thumb.x, thumb.y,
                                      thumb.width, thumb.height,
                                      lui__s_max(1, s->scrollbar_width - 2) / 2,
                                      s->scrollbar_color);
    }

    /* The viewport now reflects the current scroll offset. */
    s->blit_from_x = s->scroll_x;
    s->blit_from_y = s->scroll_y;
}

/* -------------------------------------------------------------------------
 * Event callback — handle scroll wheel
 * ------------------------------------------------------------------------- */

static int scroll_event(lui_widget_t *w, const lui_event_t *event)
{
    lui_scroll_t *s = (lui_scroll_t *)w;

    if (event->type == LUI_EVENT_SCROLL) {
        int dx = (int)(event->data.scroll.delta_x * s->scroll_speed);
        int dy = (int)(event->data.scroll.delta_y * s->scroll_speed);
        int old_x = s->scroll_x;
        int old_y = s->scroll_y;
        lui_scroll_by(s, dx, dy);
        /* Consume only if scroll position actually changed */
        return (s->scroll_x != old_x || s->scroll_y != old_y) ? 1 : 0;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void lui_scroll_init(lui_scroll_t *s)
{
    if (!s) return;

    lui_widget_init(&s->widget);
    s->widget.width  = lvg_size_fill(1);
    s->widget.height = lvg_size_fill(1);
    s->widget.draw     = scroll_draw;
    s->widget.on_event = scroll_event;
    s->widget.flags    = LUI_WIDGET_DRAWS_CHILDREN;

    /* The content pane is a child of the viewport widget.
     * It uses HUG so it grows to fit its children. */
    lui_widget_init(&s->content);
    s->content.direction = LUI_LAYOUT_COLUMN;
    s->content.width  = lvg_size_hug(0);
    s->content.height = lvg_size_hug(0);
    lui_widget_add_child(&s->widget, &s->content);

    s->scroll_x = 0;
    s->scroll_y = 0;
    s->blit_from_x = 0;
    s->blit_from_y = 0;
    s->content_width  = 0;
    s->content_height = 0;
    s->scroll_speed   = 32;
    s->bg             = LVG_COLOR_TRANSPARENT;
    s->scrollbar_color = LVG_COLOR_ARGB(0x80, 0xA0, 0xA0, 0xA0);
    s->scrollbar_width = 8;
}

void lui_scroll_update(lui_scroll_t *s)
{
    if (!s) return;

    /* Content dimensions = the content widget's desired size (before clamp) */
    s->content_width  = s->content._desired_w;
    s->content_height = s->content._desired_h;

    lui__scroll_clamp(s);
}

void lui_scroll_set(lui_scroll_t *s, int x, int y)
{
    if (!s) return;
    s->scroll_x = x;
    s->scroll_y = y;
    lui__scroll_clamp(s);
    lui_widget_invalidate(&s->widget);
}

void lui_scroll_by(lui_scroll_t *s, int dx, int dy)
{
    if (!s) return;
    s->scroll_x += dx;
    s->scroll_y += dy;
    lui__scroll_clamp(s);
}

static void scroll_damage_rect(lvg_dirty_t *damage, lvg_rect_t r)
{
    if (damage && !lvg_rect_is_empty(&r))
        lvg_dirty_add(damage, &r);
}

bool lui_scroll_take_blit(lui_scroll_t *s, lvg_canvas_t *canvas,
                          lvg_dirty_t *damage)
{
    if (!s || !canvas) return false;

    int dx = s->scroll_x - s->blit_from_x;
    int dy = s->scroll_y - s->blit_from_y;
    if (dx == 0 && dy == 0)
        return false;

    const lvg_surface_view_t surface = lvg_canvas_view(canvas);
    if (!surface.pixels) {
        s->blit_from_x = s->scroll_x;
        s->blit_from_y = s->scroll_y;
        return false;
    }

    lvg_rect_t vp = lui_widget_absolute_rect(&s->widget);
    lvg_rect_t surface_rect = lvg_rect_make(0, 0, surface.width, surface.height);
    vp = lvg_rect_intersect(&vp, &surface_rect);
    if (lvg_rect_is_empty(&vp)) {
        s->blit_from_x = s->scroll_x;
        s->blit_from_y = s->scroll_y;
        return false;
    }

    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    bool blitted = false;

    if (adx < vp.width && ady < vp.height) {
        /* Copy the still-visible pixels: new(x,y) = old(x+dx, y+dy). */
        lvg_rect_t saved = lvg_canvas_get_clip(canvas);
        lvg_rect_t blit_clip = lvg_rect_intersect(&vp, &saved);
        if (!lvg_rect_is_empty(&blit_clip)) {
            int dst_x = vp.x + (dx < 0 ? -dx : 0);
            int dst_y = vp.y + (dy < 0 ? -dy : 0);
            lvg_rect_t src = lvg_rect_make(vp.x + (dx > 0 ? dx : 0),
                                            vp.y + (dy > 0 ? dy : 0),
                                            vp.width - adx,
                                            vp.height - ady);
            lvg_canvas_set_clip(canvas, &blit_clip);
            lvg_canvas_blit(canvas, dst_x, dst_y, &surface, &src);
            lvg_canvas_set_clip(canvas, &saved);
            blitted = true;
        }
    }

    if (!blitted && !damage) {
        /* Cannot represent the fallback without a damage set; leave the
         * bookkeeping untouched so a later call can repaint it. */
        return false;
    }

    if (!blitted) {
        /* Delta too large (or the viewport was clipped away): repaint it. */
        scroll_damage_rect(damage, vp);
    } else {
        /* Newly exposed strips.  Adding both full-length bands also covers
         * the corner when scrolling diagonally. */
        if (dy > 0)
            scroll_damage_rect(damage,
                lvg_rect_make(vp.x, vp.y + vp.height - dy, vp.width, dy));
        else if (dy < 0)
            scroll_damage_rect(damage,
                lvg_rect_make(vp.x, vp.y, vp.width, -dy));

        if (dx > 0)
            scroll_damage_rect(damage,
                lvg_rect_make(vp.x + vp.width - dx, vp.y, dx, vp.height));
        else if (dx < 0)
            scroll_damage_rect(damage,
                lvg_rect_make(vp.x, vp.y, -dx, vp.height));

        /* The blit moved the old scrollbar pixels along with the content.
         * Damaging the translated old thumb and the new thumb removes the
         * smear and repaints them at the correct place. */
        lvg_rect_t old_v = scroll_vthumb_rect(s, &vp, s->blit_from_y);
        lvg_rect_t new_v = scroll_vthumb_rect(s, &vp, s->scroll_y);
        lvg_rect_t old_h = scroll_hthumb_rect(s, &vp, s->blit_from_x);
        lvg_rect_t new_h = scroll_hthumb_rect(s, &vp, s->scroll_x);

        old_v.x -= dx; old_v.y -= dy;
        old_h.x -= dx; old_h.y -= dy;

        scroll_damage_rect(damage, old_v);
        scroll_damage_rect(damage, new_v);
        scroll_damage_rect(damage, old_h);
        scroll_damage_rect(damage, new_h);
    }

    s->blit_from_x = s->scroll_x;
    s->blit_from_y = s->scroll_y;
    return true;
}
