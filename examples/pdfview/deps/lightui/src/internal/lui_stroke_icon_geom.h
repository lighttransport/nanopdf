/*
 * lightui/internal/lui_stroke_icon_geom.h — icon stroke-geometry tables
 *
 * Internal interface shared by stroke_icon_data.c (tables) and
 * stroke_icon.c (drawing).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTUI_INTERNAL_STROKE_ICON_GEOM_H
#define LIGHTUI_INTERNAL_STROKE_ICON_GEOM_H

#include <lightui/stroke_icon.h>

/**
 * Stroke polyline table for @icon_id in a normalized 0..100 coordinate box.
 *
 * The table is an array of (@x, @y) pairs.  A pair with @x < 0 ends the
 * current stroke; the next pair starts a new one.  Closed shapes repeat
 * their first point.  *out_len receives the pair count (not point count).
 * Returns NULL for unknown ids.
 */
const int *lui__stroke_icon_geom(int icon_id, int *out_len);

#endif /* LIGHTUI_INTERNAL_STROKE_ICON_GEOM_H */
