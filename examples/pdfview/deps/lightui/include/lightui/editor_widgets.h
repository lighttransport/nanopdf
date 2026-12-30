/* Reusable flat editor controls. SPDX-License-Identifier: Apache-2.0 */
#ifndef LIGHTUI_EDITOR_WIDGETS_H
#define LIGHTUI_EDITOR_WIDGETS_H
#include "layout.h"
#include "font.h"
#include "theme.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    LUI_ICON_NONE,
    LUI_ICON_PLAY,
    LUI_ICON_PAUSE,
    LUI_ICON_STOP,
    LUI_ICON_CUBE,
    LUI_ICON_IMAGE,
    LUI_ICON_VIDEO,
    LUI_ICON_AUDIO,
    LUI_ICON_PLUS,
    LUI_ICON_SEARCH,
    LUI_ICON_CHEVRON,
    LUI_ICON_SETTINGS
} lui_icon_t;
void lui_icon_draw(lvg_canvas_t *, lui_icon_t, lvg_rect_t, lvg_color_t);
/* Text is clipped to rect; font and text are borrowed. */
void lui_editor_text(lvg_canvas_t *, lui_font_t *, const char *, lvg_rect_t, lvg_color_t);
typedef struct {
    lui_widget_t widget;
    lui_font_t *font;
    float scale; /* physical pixels per design unit; default 1 */
    const char *label;
    lui_icon_t icon;
    bool enabled, active, pressed;
    lui_theme_t theme;
    void (*on_click)(void *);
    void *user;
} lui_action_button_t;
void lui_action_button_init(lui_action_button_t *, const char *, lui_icon_t, lui_font_t *);
typedef struct {
    int id;
    const char *name, *detail;
    lui_icon_t icon;
    const lvg_surface_t *thumbnail;
    lvg_color_t color;
} lui_asset_t;
typedef struct {
    lui_widget_t widget;
    lui_font_t *font;
    float scale;              /* physical pixels per design unit; default 1 */
    const lui_asset_t *items; /* borrowed array and strings */
    int count, selected_id, scroll;
    char filter[128];
    lui_theme_t theme;
    void (*on_select)(int, void *);
    void *user;
} lui_asset_browser_t;
void lui_asset_browser_init(lui_asset_browser_t *, lui_font_t *);
void lui_asset_browser_set_items(lui_asset_browser_t *, const lui_asset_t *, int);
void lui_asset_browser_set_filter(lui_asset_browser_t *, const char *);
#ifdef __cplusplus
}
#endif
#endif
