/*
 * stroke_icon_data.c — stroke-geometry tables for the built-in icon set
 *
 * Each icon is a flat array of (x, y) pairs in a normalized 0..100 box.
 * A pair with x < 0 ends the current stroke; the next pair starts a new
 * one.  Closed shapes repeat their first point.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <internal/lui_stroke_icon_geom.h>

static const int icon_chevron_right[] = { 35,25, 60,50, 35,75 };
static const int icon_chevron_left[]  = { 65,25, 40,50, 65,75 };
static const int icon_chevron_down[]  = { 25,38, 50,63, 75,38 };
static const int icon_chevron_up[]    = { 25,62, 50,37, 75,62 };
static const int icon_check[]         = { 18,52, 40,74, 82,30 };
static const int icon_cross[] = {
    25,25, 75,75, -1,0,
    75,25, 25,75,
};
static const int icon_plus[] = {
    50,20, 50,80, -1,0,
    20,50, 80,50,
};
static const int icon_minus[]         = { 20,50, 80,50 };
static const int icon_arrow_right[] = {
    15,50, 80,50, -1,0,
    55,25, 80,50, 55,75,
};
static const int icon_search[] = {
    68,42, 65,55, 55,65, 42,68, 29,65, 19,55,
    16,42, 19,29, 29,19, 42,16, 55,19, 65,29, 68,42, -1,0,
    62,62, 85,85,
};
static const int icon_gear[] = {
    68,50, 63,63, 50,68, 37,63, 32,50, 37,37, 50,32, 63,37, 68,50, -1,0,
    68,50, 80,50, -1,0,
    63,63, 71,71, -1,0,
    50,68, 50,80, -1,0,
    37,63, 29,71, -1,0,
    32,50, 20,50, -1,0,
    37,37, 29,29, -1,0,
    50,32, 50,20, -1,0,
    63,37, 71,29,
};
static const int icon_folder[] = {
    15,25, 40,25, 48,33, 85,33, 85,75, 15,75, 15,25,
};
static const int icon_file[] = {
    25,15, 60,15, 75,30, 75,85, 25,85, 25,15, -1,0,
    60,15, 60,30, 75,30,
};
static const int icon_trash[] = {
    20,25, 80,25, -1,0,
    28,25, 28,80, 72,80, 72,25, -1,0,
    42,25, 42,17, 58,17, 58,25, -1,0,
    42,40, 42,65, -1,0,
    58,40, 58,65,
};
static const int icon_copy[] = {
    35,15, 80,15, 80,60, -1,0,
    20,30, 60,30, 60,80, 20,80, 20,30,
};
static const int icon_eye[] = {
    10,50, 28,32, 50,26, 72,32, 90,50, 72,68, 50,74, 28,68, 10,50, -1,0,
    62,50, 59,59, 50,62, 41,59, 38,50, 41,41, 50,38, 59,41, 62,50,
};
static const int icon_star[] = {
    50,12, 60,40, 90,41, 66,59, 75,88,
    50,71, 25,88, 34,59, 10,41, 40,40, 50,12,
};
static const int icon_heart[] = {
    50,80, 30,62, 15,44, 15,30, 25,22, 38,24, 50,38,
    62,24, 75,22, 85,30, 85,44, 70,62, 50,80,
};
static const int icon_menu[] = {
    20,30, 80,30, -1,0,
    20,50, 80,50, -1,0,
    20,70, 80,70,
};
static const int icon_calendar[] = {
    15,25, 85,25, 85,80, 15,80, 15,25, -1,0,
    30,15, 30,32, -1,0,
    70,15, 70,32, -1,0,
    15,42, 85,42,
};
static const int icon_clock[] = {
    82,50, 78,66, 66,78, 50,82, 34,78, 22,66,
    18,50, 22,34, 34,22, 50,18, 66,22, 78,34, 82,50, -1,0,
    50,50, 50,28, -1,0,
    50,50, 64,58,
};
static const int icon_user[] = {
    64,32, 60,42, 50,46, 40,42, 36,32, 40,22, 50,18, 60,22, 64,32, -1,0,
    22,80, 28,62, 40,53, 60,53, 72,62, 78,80,
};
static const int icon_home[] = {
    12,50, 50,18, 88,50, -1,0,
    25,44, 25,80, 75,80, 75,44, -1,0,
    43,80, 43,62, 57,62, 57,80,
};
static const int icon_info[] = {
    82,50, 78,66, 66,78, 50,82, 34,78, 22,66,
    18,50, 22,34, 34,22, 50,18, 66,22, 78,34, 82,50, -1,0,
    50,33, -1,0,
    50,46, 50,70,
};
static const int icon_warning[] = {
    50,15, 88,80, 12,80, 50,15, -1,0,
    50,42, 50,58, -1,0,
    50,68,
};

const int *lui__stroke_icon_geom(int icon_id, int *out_len)
{
    static const struct {
        const int *pts;
        int        len;   /* number of pair values (not points) */
    } table[LUI_STROKE_ICON_COUNT] = {
        /* LUI_STROKE_ICON_NONE */    { NULL, 0 },
        /* LUI_STROKE_ICON_CHEVRON_RIGHT */  { icon_chevron_right, (int)(sizeof(icon_chevron_right) / sizeof(int)) },
        /* LUI_STROKE_ICON_CHEVRON_LEFT */   { icon_chevron_left,  (int)(sizeof(icon_chevron_left)  / sizeof(int)) },
        /* LUI_STROKE_ICON_CHEVRON_DOWN */   { icon_chevron_down,  (int)(sizeof(icon_chevron_down)  / sizeof(int)) },
        /* LUI_STROKE_ICON_CHEVRON_UP */     { icon_chevron_up,    (int)(sizeof(icon_chevron_up)    / sizeof(int)) },
        /* LUI_STROKE_ICON_CHECK */          { icon_check,         (int)(sizeof(icon_check)         / sizeof(int)) },
        /* LUI_STROKE_ICON_CROSS */          { icon_cross,         (int)(sizeof(icon_cross)         / sizeof(int)) },
        /* LUI_STROKE_ICON_PLUS */           { icon_plus,          (int)(sizeof(icon_plus)          / sizeof(int)) },
        /* LUI_STROKE_ICON_MINUS */          { icon_minus,         (int)(sizeof(icon_minus)         / sizeof(int)) },
        /* LUI_STROKE_ICON_ARROW_RIGHT */    { icon_arrow_right,   (int)(sizeof(icon_arrow_right)   / sizeof(int)) },
        /* LUI_STROKE_ICON_SEARCH */         { icon_search,        (int)(sizeof(icon_search)        / sizeof(int)) },
        /* LUI_STROKE_ICON_GEAR */           { icon_gear,          (int)(sizeof(icon_gear)          / sizeof(int)) },
        /* LUI_STROKE_ICON_FOLDER */         { icon_folder,        (int)(sizeof(icon_folder)        / sizeof(int)) },
        /* LUI_STROKE_ICON_FILE */           { icon_file,          (int)(sizeof(icon_file)          / sizeof(int)) },
        /* LUI_STROKE_ICON_TRASH */          { icon_trash,         (int)(sizeof(icon_trash)         / sizeof(int)) },
        /* LUI_STROKE_ICON_COPY */           { icon_copy,          (int)(sizeof(icon_copy)          / sizeof(int)) },
        /* LUI_STROKE_ICON_EYE */            { icon_eye,           (int)(sizeof(icon_eye)           / sizeof(int)) },
        /* LUI_STROKE_ICON_STAR */           { icon_star,          (int)(sizeof(icon_star)          / sizeof(int)) },
        /* LUI_STROKE_ICON_HEART */          { icon_heart,         (int)(sizeof(icon_heart)         / sizeof(int)) },
        /* LUI_STROKE_ICON_MENU */           { icon_menu,          (int)(sizeof(icon_menu)          / sizeof(int)) },
        /* LUI_STROKE_ICON_CALENDAR */       { icon_calendar,      (int)(sizeof(icon_calendar)      / sizeof(int)) },
        /* LUI_STROKE_ICON_CLOCK */          { icon_clock,         (int)(sizeof(icon_clock)         / sizeof(int)) },
        /* LUI_STROKE_ICON_USER */           { icon_user,          (int)(sizeof(icon_user)          / sizeof(int)) },
        /* LUI_STROKE_ICON_HOME */           { icon_home,          (int)(sizeof(icon_home)          / sizeof(int)) },
        /* LUI_STROKE_ICON_INFO */           { icon_info,          (int)(sizeof(icon_info)          / sizeof(int)) },
        /* LUI_STROKE_ICON_WARNING */        { icon_warning,       (int)(sizeof(icon_warning)       / sizeof(int)) },
    };

    if (out_len) *out_len = 0;
    if (icon_id <= LUI_STROKE_ICON_NONE || icon_id >= LUI_STROKE_ICON_COUNT) return NULL;
    if (out_len) *out_len = table[icon_id].len;
    return table[icon_id].pts;
}
