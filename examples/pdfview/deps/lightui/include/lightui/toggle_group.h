/*
 * lightui/toggle_group.h — Segmented toggle group widget
 *
 * A horizontal row of toggle segments (segmented control).  Single-select
 * mode keeps exactly one active segment; multi-select mode toggles each
 * segment independently.  Selection is reported through a result bitmask
 * (for lui_toggle_group_handle_event) and through the on_change callback.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTUI_TOGGLE_GROUP_H
#define LIGHTUI_TOGGLE_GROUP_H

#include "layout.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Limits ------------------------------------------------------------- */

#define LUI_TOGGLE_GROUP_MAX_SEGMENTS 16
#define LUI_TOGGLE_GROUP_MAX_LABEL    31  /* excl. NUL */

/* ---- Results ------------------------------------------------------------- */

typedef enum {
    LUI_TOGGLE_GROUP_RESULT_NONE    = 0,
    LUI_TOGGLE_GROUP_RESULT_REDRAW  = 1 << 0,
    LUI_TOGGLE_GROUP_RESULT_CHANGED = 1 << 1,
} lui_toggle_group_result_t;

typedef void (*lui_toggle_group_change_fn)(int selected, void *user);

typedef struct {
    lui_widget_t widget;

    /* Segments */
    char labels[LUI_TOGGLE_GROUP_MAX_SEGMENTS]
               [LUI_TOGGLE_GROUP_MAX_LABEL + 1];
    int  count;

    /* Selection: single mode uses `selected` (index, -1 = none); multi mode
     * uses `selected_bits` (one bit per segment). */
    bool     multi;
    int      selected;
    unsigned selected_bits;

    /* Appearance */
    int         segment_width;  /* per-segment width for measuring (72)   */
    int         height;         /* control height (default 28)            */
    lvg_color_t bg;             /* track background                       */
    lvg_color_t segment_bg;     /* unselected segment fill                */
    lvg_color_t selected_bg;    /* selected segment pill                  */
    lvg_color_t text_color;     /* unselected label colour                */
    lvg_color_t selected_text;  /* selected label colour                  */
    lvg_color_t border;         /* track outline                          */

    /* Callback */
    lui_toggle_group_change_fn on_change;
    void                      *on_change_user;
} lui_toggle_group_t;

/** Initialise an empty single-select toggle group. */
void lui_toggle_group_init(lui_toggle_group_t *tg);

/** Append a segment.  Returns its index (>= 0) or -1 when full. */
int lui_toggle_group_add_segment(lui_toggle_group_t *tg, const char *label);

/** Select one segment (single mode).  Pass -1 for no selection. */
void lui_toggle_group_set_selected(lui_toggle_group_t *tg, int index);

/** Set the multi-mode selection bitmask directly. */
void lui_toggle_group_set_selected_bits(lui_toggle_group_t *tg, unsigned bits);

/** Currently selected segment (single mode, -1 if none). */
int lui_toggle_group_get_selected(const lui_toggle_group_t *tg);

/**
 * Feed one input event into the group.
 * Returns a bitmask of lui_toggle_group_result_t values; invalidate/redraw
 * when LUI_TOGGLE_GROUP_RESULT_REDRAW is set.
 */
lui_toggle_group_result_t lui_toggle_group_handle_event(
    lui_toggle_group_t *tg, const lui_event_t *event);

/** Get the widget node. */
static inline lui_widget_t *lui_toggle_group_widget(lui_toggle_group_t *tg) {
    return &tg->widget;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTUI_TOGGLE_GROUP_H */
