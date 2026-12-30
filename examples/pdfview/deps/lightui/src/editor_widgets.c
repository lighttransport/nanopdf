/* SPDX-License-Identifier: Apache-2.0 */
#include <lightui/editor_widgets.h>
#include <lightui/style.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>
#include <limits.h>
void lui_editor_text(lvg_canvas_t *c, lui_font_t *font, const char *text, lvg_rect_t r,
                     lvg_color_t color)
{
    if (!font || !text || lvg_rect_is_empty(&r))
        return;
    lvg_rect_t old = c->_clip;
    c->_clip = lvg_rect_intersect(&old, &r);
    int y = r.y + (r.height - lui_font_line_height(font)) / 2 + lui_font_ascent(font);
    lui_canvas_draw_text(c, r.x, y, text, -1, font, color);
    c->_clip = old;
}
static void line(lvg_canvas_t *c, float x, float y, float x2, float y2, lvg_color_t color)
{
    lvg_canvas_draw_line(c, x, y, x2, y2, color, 1.5f);
}
void lui_icon_draw(lvg_canvas_t *c, lui_icon_t icon, lvg_rect_t r, lvg_color_t color)
{
    int x = r.x + r.width / 2, y = r.y + r.height / 2;
    if (icon == LUI_ICON_PLAY) {
        lvg_point_t p[3] = {{x - 4, y - 6}, {x + 6, y}, {x - 4, y + 6}};
        lvg_canvas_fill_polygon(c, p, 3, color);
    } else if (icon == LUI_ICON_PAUSE) {
        lvg_canvas_fill_rect(c, x - 5, y - 6, 3, 12, color);
        lvg_canvas_fill_rect(c, x + 2, y - 6, 3, 12, color);
    } else if (icon == LUI_ICON_STOP)
        lvg_canvas_fill_rect(c, x - 5, y - 5, 10, 10, color);
    else if (icon == LUI_ICON_PLUS) {
        line(c, x - 5, y, x + 5, y, color);
        line(c, x, y - 5, x, y + 5, color);
    } else if (icon == LUI_ICON_SEARCH) {
        lvg_canvas_stroke_circle(c, x - 2, y - 2, 5, color, 1.5f);
        line(c, x + 2, y + 2, x + 7, y + 7, color);
    } else if (icon == LUI_ICON_CHEVRON) {
        line(c, x - 3, y - 5, x + 2, y, color);
        line(c, x + 2, y, x - 3, y + 5, color);
    } else if (icon == LUI_ICON_CUBE) {
        line(c, x, y - 7, x + 7, y - 3, color);
        line(c, x + 7, y - 3, x + 7, y + 5, color);
        line(c, x + 7, y + 5, x, y + 9, color);
        line(c, x, y + 9, x - 7, y + 5, color);
        line(c, x - 7, y + 5, x - 7, y - 3, color);
        line(c, x - 7, y - 3, x, y - 7, color);
        line(c, x - 7, y - 3, x, y + 1, color);
        line(c, x, y + 1, x + 7, y - 3, color);
        line(c, x, y + 1, x, y + 9, color);
    } else if (icon == LUI_ICON_AUDIO) {
        for (int i = -3; i <= 3; i++) {
            int h = (i * i + 3) % 7 + 3;
            line(c, x + i * 2, y - h, x + i * 2, y + h, color);
        }
    } else if (icon == LUI_ICON_IMAGE || icon == LUI_ICON_VIDEO) {
        lvg_canvas_stroke_rounded_rect(c, x - 8, y - 6, 16, 12, 2, color, 1);
        if (icon == LUI_ICON_VIDEO) {
            lvg_point_t p[3] = {{x - 2, y - 3}, {x + 4, y}, {x - 2, y + 3}};
            lvg_canvas_fill_polygon(c, p, 3, color);
        } else {
            line(c, x - 6, y + 4, x - 1, y - 1, color);
            line(c, x - 1, y - 1, x + 3, y + 4, color);
            lvg_canvas_fill_circle(c, x + 4, y - 3, 1.5f, color);
        }
    } else if (icon == LUI_ICON_SETTINGS) {
        for (int i = -1; i <= 1; i++) {
            line(c, x - 7, y + i * 5, x + 7, y + i * 5, color);
            lvg_canvas_fill_circle(c, x + (i == 0 ? 3 : -3), y + i * 5, 2.5f, color);
        }
    }
}
static float editor_scale(float value)
{
    return isfinite(value) && value > 0 && value <= 16 ? value : 1;
}
static void action_draw(lui_widget_t *w, lvg_canvas_t *c)
{
    lui_action_button_t *b = (lui_action_button_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w);
    lvg_color_t bg = b->pressed                        ? LUI_STYLE_SELECTION
                     : b->active                       ? LUI_STYLE_SELECTION
                     : (w->flags & LUI_WIDGET_HOVERED) ? LUI_STYLE_HOVER
                                                       : b->theme.button_style.face;
    lvg_color_t fg = b->enabled ? b->theme.text : LUI_STYLE_DISABLED;
    lvg_canvas_fill_rounded_rect(c, r.x, r.y, r.width, r.height, 4, bg);
    if (w->flags & LUI_WIDGET_FOCUSED)
        lvg_canvas_stroke_rounded_rect(c, r.x, r.y, r.width, r.height, 4, b->theme.accent, 1);
    float scale = editor_scale(b->scale);
    int inset = (int)(10 * scale);
    if (b->icon) {
        lui_icon_draw(c, b->icon,
                      lvg_rect_make(r.x + (int)(6 * scale), r.y, (int)(24 * scale), r.height), fg);
        inset = (int)(34 * scale);
    }
    if (b->label)
        lui_editor_text(
            c, b->font, b->label,
            lvg_rect_make(r.x + inset, r.y, r.width - inset - (int)(6 * scale), r.height), fg);
}
static int action_event(lui_widget_t *w, const lui_event_t *e)
{
    lui_action_button_t *b = (lui_action_button_t *)w;
    if (!b->enabled)
        return 0;
    if (e->type == LUI_EVENT_WINDOW_FOCUS_OUT) {
        b->pressed = false;
        return 0;
    }
    if (e->type == LUI_EVENT_KEY_DOWN &&
        (e->data.key.key == ' ' || e->data.key.key == LUI_KEY_RETURN)) {
        if (!e->data.key.repeat && b->on_click)
            b->on_click(b->user);
        return 1;
    }
    if (e->type == LUI_EVENT_MOUSE_DOWN && e->data.mouse_button.button == LUI_MOUSE_LEFT) {
        b->pressed = true;
        return 1;
    }
    if (e->type == LUI_EVENT_MOUSE_UP && e->data.mouse_button.button == LUI_MOUSE_LEFT &&
        b->pressed) {
        b->pressed = false;
        lvg_rect_t r = lui_widget_absolute_rect(w);
        if (lvg_rect_contains_point(&r, e->data.mouse_button.x, e->data.mouse_button.y) &&
            b->on_click)
            b->on_click(b->user);
        return 1;
    }
    return 0;
}
void lui_action_button_init(lui_action_button_t *b, const char *label, lui_icon_t icon,
                            lui_font_t *font)
{
    if (!b)
        return;
    memset(b, 0, sizeof(*b));
    lui_widget_init(&b->widget);
    lui_theme_flat(&b->theme);
    b->widget.draw = action_draw;
    b->widget.on_event = action_event;
    b->widget.flags |= LUI_WIDGET_FOCUSABLE;
    b->widget.width = lvg_size_fixed(100);
    b->widget.height = lvg_size_fixed(30);
    b->scale = 1;
    b->enabled = true;
    b->label = label;
    b->icon = icon;
    b->font = font;
}
static bool matches(const char *text, const char *filter)
{
    if (!filter[0])
        return true;
    if (!text)
        return false;
    for (; *text; text++) {
        const char *a = text, *b = filter;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*b)
            return true;
    }
    return false;
}
static int asset_px(lui_asset_browser_t *b, int n)
{
    return (int)(n * (editor_scale(b->scale)) + .5f);
}
static void asset_draw(lui_widget_t *w, lvg_canvas_t *c)
{
    lui_asset_browser_t *b = (lui_asset_browser_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w), old = c->_clip;
    c->_clip = lvg_rect_intersect(&old, &r);
    lvg_canvas_fill_rect(c, r.x, r.y, r.width, r.height, b->theme.panel_bg);
    int y = r.y + asset_px(b, 8) - b->scroll;
    for (int i = 0; i < b->count; i++) {
        const lui_asset_t *a = &b->items[i];
        if (!matches(a->name, b->filter))
            continue;
        lvg_color_t bg = a->id == b->selected_id ? LUI_STYLE_SELECTION : LUI_STYLE_SURFACE;
        lvg_canvas_fill_rounded_rect(c, r.x + asset_px(b, 8), y, r.width - asset_px(b, 16),
                                     asset_px(b, 76), asset_px(b, 4), bg);
        lvg_rect_t thumb = lvg_rect_make(r.x + asset_px(b, 16), y + asset_px(b, 10),
                                         asset_px(b, 60), asset_px(b, 56));
        if (a->thumbnail) {
            const lvg_surface_view_t thumbnail = lvg_surface_as_view(a->thumbnail);
            lvg_canvas_draw_image(c, thumb.x, thumb.y, thumb.width, thumb.height, &thumbnail,
                                  NULL, LVG_IMAGE_FILTER_BILINEAR);
        } else {
            lvg_canvas_fill_rounded_rect(c, thumb.x, thumb.y, thumb.width, thumb.height,
                                         asset_px(b, 3), a->color);
            lui_icon_draw(c, a->icon, thumb, LUI_STYLE_TEXT);
        }
        lui_editor_text(c, b->font, a->name,
                        lvg_rect_make(r.x + asset_px(b, 86), y + asset_px(b, 13),
                                      r.width - asset_px(b, 102), asset_px(b, 24)),
                        b->theme.text);
        lui_editor_text(c, b->font, a->detail,
                        lvg_rect_make(r.x + asset_px(b, 86), y + asset_px(b, 38),
                                      r.width - asset_px(b, 102), asset_px(b, 22)),
                        b->theme.text_dim);
        y += asset_px(b, 84);
    }
    c->_clip = old;
}
static int asset_event(lui_widget_t *w, const lui_event_t *e)
{
    lui_asset_browser_t *b = (lui_asset_browser_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w);
    if (e->type == LUI_EVENT_SCROLL) {
        int count = 0;
        for (int i = 0; i < b->count; i++)
            if (matches(b->items[i].name, b->filter))
                count++;
        int64_t total = (int64_t)count * asset_px(b, 84) + asset_px(b, 16) - r.height;
        int max = total > INT_MAX ? INT_MAX : total > 0 ? (int)total : 0;
        if (max < 0)
            max = 0;
        double next = (double)b->scroll + (double)e->data.scroll.delta_y * asset_px(b, 32);
        if (!isfinite(next)) return 1;
        b->scroll = next < 0 ? 0 : next > max ? max : (int)next;
        if (b->scroll < 0)
            b->scroll = 0;
        if (b->scroll > max)
            b->scroll = max;
        return 1;
    }
    if (e->type == LUI_EVENT_MOUSE_DOWN && e->data.mouse_button.button == LUI_MOUSE_LEFT) {
        int y = r.y + asset_px(b, 8) - b->scroll;
        for (int i = 0; i < b->count; i++) {
            if (!matches(b->items[i].name, b->filter))
                continue;
            if (e->data.mouse_button.y >= y && e->data.mouse_button.y < y + asset_px(b, 76)) {
                b->selected_id = b->items[i].id;
                if (b->on_select)
                    b->on_select(b->selected_id, b->user);
                return 1;
            }
            y += asset_px(b, 84);
        }
    }
    if (e->type == LUI_EVENT_KEY_DOWN &&
        (e->data.key.key == LUI_KEY_DOWN || e->data.key.key == LUI_KEY_UP)) {
        int current = -1;
        for (int i = 0; i < b->count; i++)
            if (b->items[i].id == b->selected_id)
                current = i;
        int step = e->data.key.key == LUI_KEY_DOWN ? 1 : -1;
        for (int i = current + step; i >= 0 && i < b->count; i += step)
            if (matches(b->items[i].name, b->filter)) {
                b->selected_id = b->items[i].id;
                if (b->on_select)
                    b->on_select(b->selected_id, b->user);
                return 1;
            }
        return 1;
    }
    return 0;
}
void lui_asset_browser_init(lui_asset_browser_t *b, lui_font_t *font)
{
    if (!b)
        return;
    memset(b, 0, sizeof(*b));
    lui_widget_init(&b->widget);
    lui_theme_flat(&b->theme);
    b->widget.draw = asset_draw;
    b->widget.on_event = asset_event;
    b->widget.flags |= LUI_WIDGET_FOCUSABLE;
    b->font = font;
    b->scale = 1;
    b->selected_id = -1;
}
void lui_asset_browser_set_items(lui_asset_browser_t *b, const lui_asset_t *items, int count)
{
    if (!b)
        return;
    b->items = items;
    b->count = items && count > 0 ? count : 0;
    b->selected_id = -1;
    b->scroll = 0;
}
void lui_asset_browser_set_filter(lui_asset_browser_t *b, const char *filter)
{
    if (!b)
        return;
    snprintf(b->filter, sizeof(b->filter), "%s", filter ? filter : "");
    b->scroll = 0;
}
