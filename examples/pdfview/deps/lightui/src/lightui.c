/*
 * lightui.c — Library lifecycle; thin dispatch to the platform backend
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightui/lightui.h>
#include "platform/platform_internal.h"

#include <stddef.h>
#include "gpu/gpu_internal.h"

/* ---- Lifecycle ---------------------------------------------------------- */

bool lui_init(void)
{
    return lui_platform_ops.init();
}

void lui_shutdown(void)
{
    lui_platform_ops.shutdown();
    lui_gpu_runtime_shutdown();
}

const char *lui_version(void)
{
    return LIGHTUI_VERSION_STRING;
}

/* lui_log_set_handler / lui_log__emit live in src/internal/lui_log.c so
 * they can be linked into headless test binaries without dragging in the
 * platform layer. */

/* ---- Window ------------------------------------------------------------- */

lui_window_t *lui_window_create(const char *title,
                                 int width, int height,
                                 uint32_t flags)
{
    return lui_platform_ops.window_create(title, width, height, flags);
}

void lui_window_destroy(lui_window_t *window)
{
    if (window) {
        lui_gpu_window_destroy(window);
        lui_platform_ops.window_destroy(window);
    }
}

void lui_window_show(lui_window_t *window)
{
    if (window)
        lui_platform_ops.window_show(window);
}

void lui_window_hide(lui_window_t *window)
{
    if (window)
        lui_platform_ops.window_hide(window);
}

void lui_window_set_title(lui_window_t *window, const char *title)
{
    if (window)
        lui_platform_ops.window_set_title(window, title);
}

void lui_window_get_size(const lui_window_t *window, int *width, int *height)
{
    if (window)
        lui_platform_ops.window_get_size(window, width, height);
}

void lui_window_get_physical_size(const lui_window_t *window,
                                   int *width, int *height)
{
    if (window)
        lui_platform_ops.window_get_physical_size(window, width, height);
}

lvg_surface_t *lui_window_get_surface(lui_window_t *window)
{
    if (!window) return NULL;
    return lui_platform_ops.window_get_surface(window);
}

uintptr_t lui_window_native_handle(const lui_window_t *window, lui_native_kind_t *kind)
{
    if (kind) *kind = LUI_NATIVE_NONE;
    if (!window) return 0;
    if (kind) *kind = (lui_native_kind_t)window->native_kind;
    return window->native_window;
}

void lui_window_set_external_render(lui_window_t *window, bool enabled)
{
    if (window) window->external_render = enabled;
}

void lui_window_present(lui_window_t *window)
{
    if (window && !window->gpu && !window->external_render)
        lui_platform_ops.window_present(window);
}

void lui_window_present_rect(lui_window_t *window, const lvg_rect_t *dirty)
{
    if (!window || window->gpu || window->external_render) return;
    /* Use the partial-present path when the backend provides one and the
     * caller gave a non-empty rect; otherwise fall back to a full present. */
    if (dirty && !lvg_rect_is_empty(dirty) &&
        lui_platform_ops.window_present_rect) {
        lui_platform_ops.window_present_rect(window, dirty);
    } else {
        lui_platform_ops.window_present(window);
    }
}

/* Maximum number of rects handed to a backend in one present call.  Larger
 * sets are collapsed to their bounding box: at that point the per-request
 * overhead outweighs the saved pixels. */
#define LUI_PRESENT_MAX_RECTS 64

static int64_t lui__present_area(const lvg_rect_t *r)
{
    return (int64_t)r->width * (int64_t)r->height;
}

static lvg_rect_t lui__present_union(const lvg_rect_t *a, const lvg_rect_t *b)
{
    int x0 = a->x < b->x ? a->x : b->x;
    int y0 = a->y < b->y ? a->y : b->y;
    int ax1 = a->x + a->width,  bx1 = b->x + b->width;
    int ay1 = a->y + a->height, by1 = b->y + b->height;
    int x1 = ax1 > bx1 ? ax1 : bx1;
    int y1 = ay1 > by1 ? ay1 : by1;
    return lvg_rect_make(x0, y0, x1 - x0, y1 - y0);
}

void lui_window_present_rects(lui_window_t *window,
                               const lvg_rect_t *rects, int count)
{
    if (!window || window->gpu || window->external_render) return;
    if (!rects || count <= 0) {
        lui_window_present(window);
        return;
    }

    int sw = 0, sh = 0;
    if (lui_platform_ops.window_get_physical_size)
        lui_platform_ops.window_get_physical_size(window, &sw, &sh);
    if (sw <= 0 || sh <= 0) {
        lui_window_present(window);
        return;
    }
    lvg_rect_t screen = lvg_rect_make(0, 0, sw, sh);

    lvg_rect_t norm[LUI_PRESENT_MAX_RECTS];
    int n = 0;
    int64_t sum_area = 0;

    for (int i = 0; i < count; i++) {
        lvg_rect_t r = lvg_rect_intersect(&screen, &rects[i]);
        if (lvg_rect_is_empty(&r)) continue;

        /* Drop rects already covered by an earlier one (common when a parent
         * and child both report damage). */
        bool covered = false;
        for (int k = 0; k < n; k++) {
            const lvg_rect_t *e = &norm[k];
            if (r.x >= e->x && r.y >= e->y &&
                r.x + r.width  <= e->x + e->width &&
                r.y + r.height <= e->y + e->height) {
                covered = true;
                break;
            }
        }
        if (covered) continue;

        if (n >= LUI_PRESENT_MAX_RECTS) {
            /* Too fragmented: one bounding-box present is cheaper. */
            lvg_rect_t bbox = norm[0];
            for (int k = 0; k < count; k++) {
                lvg_rect_t q = lvg_rect_intersect(&screen, &rects[k]);
                if (!lvg_rect_is_empty(&q))
                    bbox = lui__present_union(&bbox, &q);
            }
            lui_window_present_rect(window, &bbox);
            return;
        }

        norm[n++] = r;
        sum_area += lui__present_area(&r);
    }

    if (n == 0) return;
    if (n == 1) {
        lui_window_present_rect(window, &norm[0]);
        return;
    }

    lvg_rect_t bbox = norm[0];
    for (int i = 1; i < n; i++)
        bbox = lui__present_union(&bbox, &norm[i]);

    /* When the rects already cover most of their bounding box, a single
     * request is cheaper than many small ones. */
    int64_t bbox_area = lui__present_area(&bbox);
    if (bbox_area <= 0 || sum_area * 4 >= bbox_area * 3) {
        lui_window_present_rect(window, &bbox);
        return;
    }

    if (lui_platform_ops.window_present_rects)
        lui_platform_ops.window_present_rects(window, norm, n);
    else
        lui_window_present_rect(window, &bbox);
}

bool lui_window_clipboard_set_text(lui_window_t *window, const char *text)
{
    if (!window || !lui_platform_ops.window_clipboard_set_text)
        return false;
    return lui_platform_ops.window_clipboard_set_text(window, text);
}

char *lui_window_clipboard_get_text(lui_window_t *window)
{
    if (!window || !lui_platform_ops.window_clipboard_get_text)
        return NULL;
    return lui_platform_ops.window_clipboard_get_text(window);
}

bool lui_window_poll_event(lui_window_t *window, lui_event_t *event)
{
    if (!window || !event) return false;
    return lui_platform_ops.window_poll_event(window, event);
}

void lui_window_set_file_drop(lui_window_t *window, bool enabled)
{
    if (window && lui_platform_ops.window_set_file_drop)
        lui_platform_ops.window_set_file_drop(window, enabled);
}

char *lui_window_take_dropped_file(lui_window_t *window)
{
    if (!window || !lui_platform_ops.window_take_dropped_file)
        return NULL;
    return lui_platform_ops.window_take_dropped_file(window);
}

bool lui_window_wait_event(lui_window_t *window, lui_event_t *event)
{
    if (!window || !event) return false;
    return lui_platform_ops.window_wait_event(window, event);
}
