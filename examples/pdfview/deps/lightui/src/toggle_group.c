/*
 * toggle_group.c — Segmented toggle group widget
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightui/style.h>
#include <lightui/toggle_group.h>

#include <string.h>

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

/* Draw text as character rectangles: 5x10 px glyphs, 7 px advance
 * (same no-font label rendering the table widget uses). */
static void draw_label(lvg_canvas_t *canvas, int cx, int cy,
                       const char *text, int max_width, lvg_color_t color)
{
    int tw = (int)strlen(text) * 7;
    int x = cx - tw / 2;
    int y = cy - 5;

    int start = 0;
    if (x < cx - max_width / 2) {
        start = (int)((cx - max_width / 2 - x) / 7);
        x += start * 7;
    }
    for (int i = start; text[i] != '\0'; i++) {
        if (x + 5 > cx + max_width / 2) break;
        if (text[i] != ' ')
            lvg_canvas_fill_rect(canvas, x, y, 5, 10, color);
        x += 7;
    }
}

static bool segment_selected(const lui_toggle_group_t *tg, int idx)
{
    return tg->multi ? (tg->selected_bits & (1u << idx)) != 0
                     : tg->selected == idx;
}

static lui_toggle_group_result_t select_index(lui_toggle_group_t *tg, int idx)
{
    lui_toggle_group_result_t result = LUI_TOGGLE_GROUP_RESULT_REDRAW;

    if (tg->multi) {
        unsigned bit = 1u << idx;
        if (!(tg->selected_bits & bit))
            result |= LUI_TOGGLE_GROUP_RESULT_CHANGED;
        tg->selected_bits ^= bit;
        if (tg->on_change)
            tg->on_change(idx, tg->on_change_user);
    } else {
        if (tg->selected != idx) {
            result |= LUI_TOGGLE_GROUP_RESULT_CHANGED;
            tg->selected = idx;
            if (tg->on_change)
                tg->on_change(idx, tg->on_change_user);
        }
    }
    return result;
}

/* -------------------------------------------------------------------------
 * Callbacks
 * ------------------------------------------------------------------------- */

static int toggle_group_measure(const lui_widget_t *w, int *out_w, int *out_h,
                                void *user)
{
    const lui_toggle_group_t *tg = (const lui_toggle_group_t *)w;
    (void)user;
    *out_w = tg->count * (tg->segment_width > 0 ? tg->segment_width : 72);
    *out_h = tg->height;
    return 0;
}

static void toggle_group_draw(lui_widget_t *w, lvg_canvas_t *canvas)
{
    lui_toggle_group_t *tg = (lui_toggle_group_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w);
    if (lvg_rect_is_empty(&r) || tg->count <= 0) return;

    int radius = tg->height / 2;
    if (radius > r.height / 2) radius = r.height / 2;

    /* Track */
    lvg_canvas_fill_rounded_rect(canvas, r.x, r.y, r.width, r.height,
                                 radius, tg->bg);
    lvg_canvas_stroke_rounded_rect(canvas, r.x, r.y, r.width, r.height,
                                   radius, tg->border, 1);

    /* Segments (equal split of the track, inset 2px) */
    int seg_w = r.width / tg->count;
    if (seg_w <= 0) return;

    for (int i = 0; i < tg->count; i++) {
        int sx = r.x + i * seg_w;
        int sw = (i == tg->count - 1) ? (r.x + r.width - sx) : seg_w;

        if (segment_selected(tg, i)) {
            int pad = 2;
            lvg_canvas_fill_rounded_rect(canvas, sx + pad, r.y + pad,
                                         sw - 2 * pad, r.height - 2 * pad,
                                         radius - pad > 0 ? radius - pad : 1,
                                         tg->selected_bg);
        }

        int cx = sx + sw / 2;
        int cy = r.y + r.height / 2;
        draw_label(canvas, cx, cy, tg->labels[i], sw - 8,
                   segment_selected(tg, i) ? tg->selected_text
                                           : tg->text_color);
    }
}

lui_toggle_group_result_t lui_toggle_group_handle_event(
    lui_toggle_group_t *tg, const lui_event_t *event)
{
    if (!tg || tg->count <= 0) return LUI_TOGGLE_GROUP_RESULT_NONE;

    if (event->type == LUI_EVENT_MOUSE_DOWN &&
        event->data.mouse_button.button == LUI_MOUSE_LEFT) {
        lvg_rect_t r = lui_widget_absolute_rect(&tg->widget);
        if (!lvg_rect_contains_point(&r, event->data.mouse_button.x,
                                     event->data.mouse_button.y))
            return LUI_TOGGLE_GROUP_RESULT_NONE;

        int seg_w = r.width / tg->count;
        if (seg_w <= 0) return LUI_TOGGLE_GROUP_RESULT_NONE;

        int idx = (event->data.mouse_button.x - r.x) / seg_w;
        if (idx >= tg->count) idx = tg->count - 1;
        return select_index(tg, idx);
    }

    if (event->type == LUI_EVENT_KEY_DOWN && !tg->multi) {
        switch (event->data.key.key) {
        case LUI_KEY_LEFT:
        case LUI_KEY_UP:
            if (tg->selected > 0)
                return select_index(tg, tg->selected - 1);
            if (tg->selected < 0 && tg->count > 0)
                return select_index(tg, 0);
            break;
        case LUI_KEY_RIGHT:
        case LUI_KEY_DOWN:
            if (tg->selected >= 0 && tg->selected + 1 < tg->count)
                return select_index(tg, tg->selected + 1);
            if (tg->selected < 0 && tg->count > 0)
                return select_index(tg, 0);
            break;
        case LUI_KEY_HOME:
            return select_index(tg, 0);
        case LUI_KEY_END:
            return select_index(tg, tg->count - 1);
        default:
            break;
        }
        return LUI_TOGGLE_GROUP_RESULT_NONE;
    }

    return LUI_TOGGLE_GROUP_RESULT_NONE;
}

static int toggle_group_event(lui_widget_t *w, const lui_event_t *event)
{
    lui_toggle_group_t *tg = (lui_toggle_group_t *)w;
    lui_toggle_group_result_t result = lui_toggle_group_handle_event(tg, event);
    return result != LUI_TOGGLE_GROUP_RESULT_NONE ? 1 : 0;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void lui_toggle_group_init(lui_toggle_group_t *tg)
{
    if (!tg) return;

    lui_widget_init(&tg->widget);
    tg->widget.width    = lvg_size_hug(0);
    tg->widget.height   = lvg_size_hug(0);
    tg->widget.measure  = toggle_group_measure;
    tg->widget.draw     = toggle_group_draw;
    tg->widget.on_event = toggle_group_event;

    memset(tg->labels, 0, sizeof(tg->labels));
    tg->count          = 0;
    tg->multi          = false;
    tg->selected       = -1;
    tg->selected_bits  = 0;

    tg->segment_width = 72;
    tg->height        = 28;
    tg->bg            = LUI_STYLE_SURFACE;
    tg->segment_bg    = LUI_STYLE_HOVER;
    tg->selected_bg   = LUI_STYLE_ACCENT;
    tg->text_color    = LUI_STYLE_MUTED;
    tg->selected_text = LVG_COLOR_RGB(0x14, 0x10, 0x24);
    tg->border        = LUI_STYLE_BORDER;

    tg->on_change      = NULL;
    tg->on_change_user = NULL;
}

int lui_toggle_group_add_segment(lui_toggle_group_t *tg, const char *label)
{
    if (!tg || !label || tg->count >= LUI_TOGGLE_GROUP_MAX_SEGMENTS)
        return -1;

    int idx = tg->count;
    int len = (int)strlen(label);
    if (len > LUI_TOGGLE_GROUP_MAX_LABEL) len = LUI_TOGGLE_GROUP_MAX_LABEL;
    memcpy(tg->labels[idx], label, (size_t)len);
    tg->labels[idx][len] = '\0';
    tg->count++;
    return idx;
}

void lui_toggle_group_set_selected(lui_toggle_group_t *tg, int index)
{
    if (!tg || tg->multi) return;
    if (index >= tg->count) index = tg->count - 1;
    if (tg->selected == index) return;
    tg->selected = index;
    if (tg->on_change)
        tg->on_change(tg->selected, tg->on_change_user);
    lui_widget_invalidate(&tg->widget);
}

void lui_toggle_group_set_selected_bits(lui_toggle_group_t *tg, unsigned bits)
{
    if (!tg || !tg->multi) return;
    tg->selected_bits = bits;
    lui_widget_invalidate(&tg->widget);
}

int lui_toggle_group_get_selected(const lui_toggle_group_t *tg)
{
    if (!tg) return -1;
    return tg->selected;
}
