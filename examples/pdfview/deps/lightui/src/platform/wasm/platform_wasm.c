/*
 * platform_wasm.c — WebAssembly / Emscripten platform backend
 *
 * Renders into an HTML5 <canvas> element via emscripten_set_canvas_element_size
 * and copies the pixel buffer using EM_ASM / emscripten_run_script patterns.
 *
 * Build with emcc:
 *   emcc -DLUI_PLATFORM_WASM -I../../include \
 *        platform_wasm.c ../../surface.c ../../canvas.c ../../lightui.c \
 *        -s WASM=1 -s USE_SDL=0 -o out.html
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifdef LUI_PLATFORM_WASM

#include "../platform_internal.h"

#include <emscripten.h>
#include <emscripten/html5.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Keep JavaScript out of EM_ASM so the project can retain strict C99. */
EM_JS(void, lui_wasm_set_title_js, (const char *title), { document.title = UTF8ToString(title); });

EM_JS(void, lui_wasm_prepare_canvas_js, (const char *selector, int css_w, int css_h), {
    var canvas = document.querySelector(UTF8ToString(selector));
    if (!canvas)
        return;
    if (!canvas.style.width)
        canvas.style.width = css_w + 'px';
    if (!canvas.style.height)
        canvas.style.height = css_h + 'px';
    canvas.tabIndex = canvas.tabIndex >= 0 ? canvas.tabIndex : 0;
    canvas.focus();
});

EM_JS(void, lui_wasm_present_js,
      (const char *selector, const uint32_t *pixels, int width, int height, int stride, int x,
       int y, int dirty_w, int dirty_h),
      {
          var canvas = document.querySelector(UTF8ToString(selector));
          if (!canvas || !pixels || width <= 0 || height <= 0)
              return;
          var ctx = canvas.getContext('2d', {alpha : true});
          if (!ctx)
              return;

          var cache = canvas.__lightui_present;
          if (!cache || cache.width !== width || cache.height !== height) {
              cache = canvas.__lightui_present = {
                  width : width,
                  height : height,
                  image : ctx.createImageData(width, height)
              };
          }

          x = Math.max(0, Math.min(width, x));
          y = Math.max(0, Math.min(height, y));
          dirty_w = Math.max(0, Math.min(width - x, dirty_w));
          dirty_h = Math.max(0, Math.min(height - y, dirty_h));
          var src = HEAPU32;
          var dst = new Uint32Array(cache.image.data.buffer);
          var base = pixels >>> 2;
          for (var row = y; row < y + dirty_h; ++row) {
              var si = base + row * stride + x;
              var di = row * width + x;
              for (var col = 0; col < dirty_w; ++col) {
                  var px = src[si + col] >>> 0;
                  dst[di + col] = (((px & 0xff) << 16) | (px & 0xff00) | ((px >>> 16) & 0xff) |
                                   (px & 0xff000000)) >>>
                                  0;
              }
          }
          ctx.putImageData(cache.image, 0, 0, x, y, dirty_w, dirty_h);
          canvas.dataset.lightuiReady = 'true';
      });

/* -------------------------------------------------------------------------
 * Platform-specific window struct
 * ------------------------------------------------------------------------- */
typedef struct {
    lui_window_t base;     /* MUST be first */
    const char *canvas_id; /* CSS selector, e.g. "#canvas"       */
    double device_pixel_ratio;

#define WASM_EVT_QUEUE_SIZE 128
    lui_event_t event_queue[WASM_EVT_QUEUE_SIZE];
    int evt_head;
    int evt_tail;
    int last_mouse_x;
    int last_mouse_y;
} lui_window_wasm_t;

static lui_window_wasm_t *g_window = NULL; /* single-window model for WASM */

static int wasm_key_code(const EmscriptenKeyboardEvent *ke) {
    if (!strcmp(ke->key, "Backspace"))
        return LUI_KEY_BACKSPACE;
    if (!strcmp(ke->key, "Tab"))
        return LUI_KEY_TAB;
    if (!strcmp(ke->key, "Enter"))
        return LUI_KEY_RETURN;
    if (!strcmp(ke->key, "Escape"))
        return LUI_KEY_ESCAPE;
    if (!strcmp(ke->key, "Home"))
        return LUI_KEY_HOME;
    if (!strcmp(ke->key, "ArrowLeft"))
        return LUI_KEY_LEFT;
    if (!strcmp(ke->key, "ArrowUp"))
        return LUI_KEY_UP;
    if (!strcmp(ke->key, "ArrowRight"))
        return LUI_KEY_RIGHT;
    if (!strcmp(ke->key, "ArrowDown"))
        return LUI_KEY_DOWN;
    if (!strcmp(ke->key, "PageUp"))
        return LUI_KEY_PAGE_UP;
    if (!strcmp(ke->key, "PageDown"))
        return LUI_KEY_PAGE_DOWN;
    if (!strcmp(ke->key, "End"))
        return LUI_KEY_END;
    if (!strcmp(ke->key, "Insert"))
        return LUI_KEY_INSERT;
    if (!strcmp(ke->key, "Delete"))
        return LUI_KEY_DELETE;
    if (ke->key[0] && !ke->key[1])
        return (unsigned char)ke->key[0];
    return (int)ke->keyCode;
}

static void wasm_push_event(lui_window_wasm_t *ww, const lui_event_t *ev) {
    int next = (ww->evt_tail + 1) % WASM_EVT_QUEUE_SIZE;
    if (next == ww->evt_head) {
        /* Preserve discrete input; high-rate state events may replace the
         * newest queued event of the same kind. */
        int last = (ww->evt_tail + WASM_EVT_QUEUE_SIZE - 1) % WASM_EVT_QUEUE_SIZE;
        if ((ev->type == LUI_EVENT_MOUSE_MOVE || ev->type == LUI_EVENT_WINDOW_RESIZE) &&
            ww->event_queue[last].type == ev->type) {
            ww->event_queue[last] = *ev;
        }
        return;
    }
    ww->event_queue[ww->evt_tail] = *ev;
    ww->evt_tail = next;
}

static EM_BOOL wasm_focus_callback(int eventType, const EmscriptenFocusEvent *focus,
                                   void *userData) {
    (void)focus;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = eventType == EMSCRIPTEN_EVENT_FOCUS ? LUI_EVENT_WINDOW_FOCUS_IN
                                                  : LUI_EVENT_WINDOW_FOCUS_OUT;
    wasm_push_event((lui_window_wasm_t *)userData, &ev);
    return EM_FALSE;
}

/* -------------------------------------------------------------------------
 * Emscripten HTML5 callbacks
 * ------------------------------------------------------------------------- */

static EM_BOOL wasm_key_callback(int eventType, const EmscriptenKeyboardEvent *ke, void *userData) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (eventType == EMSCRIPTEN_EVENT_KEYDOWN) ? LUI_EVENT_KEY_DOWN : LUI_EVENT_KEY_UP;
    ev.data.key.key = wasm_key_code(ke);
    ev.data.key.scancode = (uint32_t)ke->location;
    ev.data.key.repeat = ke->repeat;
    if (ke->shiftKey)
        ev.data.key.mods |= LUI_MOD_SHIFT;
    if (ke->ctrlKey)
        ev.data.key.mods |= LUI_MOD_CTRL;
    if (ke->altKey)
        ev.data.key.mods |= LUI_MOD_ALT;
    if (ke->metaKey)
        ev.data.key.mods |= LUI_MOD_SUPER;
    wasm_push_event(ww, &ev);
    return EM_FALSE; /* allow browser default */
}

static EM_BOOL wasm_keypress_callback(int eventType, const EmscriptenKeyboardEvent *ke,
                                      void *userData) {
    (void)eventType;
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    if (!ww || !ke->key[0] || ke->ctrlKey || ke->altKey || ke->metaKey)
        return EM_FALSE;
    /* DOM key strings contain one complete UTF-8 scalar for printable input. */
    size_t n = strlen(ke->key);
    if (n >= sizeof(((lui_event_t *)0)->data.text.text))
        return EM_FALSE;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LUI_EVENT_TEXT_INPUT;
    memcpy(ev.data.text.text, ke->key, n + 1);
    wasm_push_event(ww, &ev);
    return EM_FALSE;
}

static EM_BOOL wasm_mouse_move_callback(int eventType, const EmscriptenMouseEvent *me,
                                        void *userData) {
    (void)eventType;
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    /*
     * Emscripten reports CSS (logical) coords; scale to physical pixels
     * to match the surface/layout coordinate system.
     */
    float s = ww->base.dpi_scale;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LUI_EVENT_MOUSE_MOVE;
    ev.data.mouse_move.x = (int)(me->targetX * s);
    ev.data.mouse_move.y = (int)(me->targetY * s);
    ev.data.mouse_move.dx = (int)(me->movementX * s);
    ev.data.mouse_move.dy = (int)(me->movementY * s);
    ww->last_mouse_x = ev.data.mouse_move.x;
    ww->last_mouse_y = ev.data.mouse_move.y;
    wasm_push_event(ww, &ev);
    return EM_FALSE;
}

/* Map Emscripten mouse modifier flags to lui_mod_flags_t. */
static uint32_t wasm_mods(const EmscriptenMouseEvent *me) {
    uint32_t mods = 0;
    if (me->shiftKey) mods |= LUI_MOD_SHIFT;
    if (me->ctrlKey)  mods |= LUI_MOD_CTRL;
    if (me->altKey)   mods |= LUI_MOD_ALT;
    if (me->metaKey)  mods |= LUI_MOD_SUPER;
    return mods;
}

static EM_BOOL wasm_mouse_button_callback(int eventType, const EmscriptenMouseEvent *me,
                                          void *userData) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    float s = ww->base.dpi_scale;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (eventType == EMSCRIPTEN_EVENT_MOUSEDOWN) ? LUI_EVENT_MOUSE_DOWN : LUI_EVENT_MOUSE_UP;
    ev.data.mouse_button.x = (int)(me->targetX * s);
    ev.data.mouse_button.y = (int)(me->targetY * s);
    ev.data.mouse_button.button = (me->button == 0)   ? LUI_MOUSE_LEFT
                                  : (me->button == 1) ? LUI_MOUSE_MIDDLE
                                                      : LUI_MOUSE_RIGHT;
    ev.data.mouse_button.clicks = 1;
    ev.data.mouse_button.mods   = wasm_mods(me);
    wasm_push_event(ww, &ev);
    return EM_FALSE;
}

static EM_BOOL wasm_wheel_callback(int eventType, const EmscriptenWheelEvent *we, void *userData) {
    (void)eventType;
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LUI_EVENT_SCROLL;
    ev.data.scroll.x = ww->last_mouse_x;
    ev.data.scroll.y = ww->last_mouse_y;
    ev.data.scroll.delta_x = (float)we->deltaX;
    ev.data.scroll.delta_y = (float)we->deltaY;
    ev.data.scroll.mods    = wasm_mods(&we->mouse);
    wasm_push_event(ww, &ev);
    return EM_TRUE; /* prevent page scroll */
}

static EM_BOOL wasm_resize_callback(int eventType, const EmscriptenUiEvent *ue, void *userData) {
    (void)eventType;
    (void)ue;
    lui_window_wasm_t *ww = (lui_window_wasm_t *)userData;
    if (!ww)
        return EM_FALSE;

    double dpr = emscripten_get_device_pixel_ratio();
    double css_w_d = 0.0, css_h_d = 0.0;
    emscripten_get_element_css_size(ww->canvas_id, &css_w_d, &css_h_d);
    int css_w = (int)(css_w_d + 0.5);
    int css_h = (int)(css_h_d + 0.5);
    if (css_w <= 0 || css_h <= 0)
        return EM_FALSE;

    int phys_w = (int)(css_w * dpr);
    int phys_h = (int)(css_h * dpr);
    if (phys_w == ww->base.surface.width && phys_h == ww->base.surface.height &&
        dpr == ww->device_pixel_ratio)
        return EM_FALSE;
    if (!lvg_surface_resize(&ww->base.surface, phys_w, phys_h))
        return EM_FALSE;
    emscripten_set_canvas_element_size(ww->canvas_id, phys_w, phys_h);

    ww->base.logical_w = css_w;
    ww->base.logical_h = css_h;
    ww->base.dpi_scale = (float)dpr;
    ww->device_pixel_ratio = dpr;
    ww->base.surface.dpi_scale = (float)dpr;

    lui_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LUI_EVENT_WINDOW_RESIZE;
    ev.data.resize.width = css_w;
    ev.data.resize.height = css_h;
    ev.data.resize.dpi_scale = (float)dpr;
    wasm_push_event(ww, &ev);
    return EM_FALSE;
}

/* -------------------------------------------------------------------------
 * Platform ops implementation
 * ------------------------------------------------------------------------- */

static bool wasm_init(void) { return true; }

static void wasm_shutdown(void) { g_window = NULL; }

static lui_window_t *wasm_window_create(const char *title, int w, int h, uint32_t flags) {
    (void)title;
    (void)flags;

    lui_window_wasm_t *ww = (lui_window_wasm_t *)calloc(1, sizeof(lui_window_wasm_t));
    if (!ww)
        return NULL;

    /* Default canvas selector; caller may override via canvas_id later */
    ww->canvas_id = "#canvas";

    double dpr = emscripten_get_device_pixel_ratio();
    ww->device_pixel_ratio = dpr;
    ww->base.logical_w = w;
    ww->base.logical_h = h;
    ww->base.dpi_scale = (float)dpr;
    ww->base.should_close = false;

    lui_wasm_prepare_canvas_js(ww->canvas_id, w, h);

    int phys_w = (int)(w * dpr);
    int phys_h = (int)(h * dpr);

    emscripten_set_canvas_element_size(ww->canvas_id, phys_w, phys_h);
    if (!lvg_surface_resize(&ww->base.surface, phys_w, phys_h)) {
        free(ww);
        return NULL;
    }
    ww->base.surface.dpi_scale = (float)dpr;

    /* Register HTML5 event callbacks */
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, ww, EM_FALSE,
                                    wasm_key_callback);
    emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, ww, EM_FALSE, wasm_key_callback);
    emscripten_set_keypress_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, ww, EM_FALSE,
                                     wasm_keypress_callback);
    emscripten_set_mousemove_callback(ww->canvas_id, ww, EM_FALSE, wasm_mouse_move_callback);
    emscripten_set_mousedown_callback(ww->canvas_id, ww, EM_FALSE, wasm_mouse_button_callback);
    emscripten_set_mouseup_callback(ww->canvas_id, ww, EM_FALSE, wasm_mouse_button_callback);
    emscripten_set_wheel_callback(ww->canvas_id, ww, EM_FALSE, wasm_wheel_callback);
    emscripten_set_focus_callback(ww->canvas_id, ww, EM_FALSE, wasm_focus_callback);
    emscripten_set_blur_callback(ww->canvas_id, ww, EM_FALSE, wasm_focus_callback);
    emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, ww, EM_FALSE,
                                   wasm_resize_callback);

    g_window = ww;
    return (lui_window_t *)ww;
}

static void wasm_window_destroy(lui_window_t *win) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)win;
    if (!ww)
        return;
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, EM_FALSE, NULL);
    emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, EM_FALSE, NULL);
    emscripten_set_keypress_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, EM_FALSE, NULL);
    emscripten_set_mousemove_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_mousedown_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_mouseup_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_wheel_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_focus_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_blur_callback(ww->canvas_id, NULL, EM_FALSE, NULL);
    emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, EM_FALSE, NULL);
    free(ww->base.surface.pixels);
    ww->base.surface.pixels = NULL;
    ww->base.surface.pixel_count = 0;
    if (g_window == ww)
        g_window = NULL;
    free(ww);
}

static void wasm_window_show(lui_window_t *win) { (void)win; }
static void wasm_window_hide(lui_window_t *win) { (void)win; }
static void wasm_window_set_title(lui_window_t *win, const char *title) {
    (void)win;
    if (title)
        lui_wasm_set_title_js(title);
}

static void wasm_window_get_size(const lui_window_t *win, int *w, int *h) {
    if (w)
        *w = win->logical_w;
    if (h)
        *h = win->logical_h;
}

static void wasm_window_get_physical_size(const lui_window_t *win, int *w, int *h) {
    if (w)
        *w = win->surface.width;
    if (h)
        *h = win->surface.height;
}

static lvg_surface_t *wasm_window_get_surface(lui_window_t *win) { return &win->surface; }

static void wasm_window_present(lui_window_t *win) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)win;
    lvg_surface_t *s = &ww->base.surface;
    lui_wasm_present_js(ww->canvas_id, s->pixels, s->width, s->height, s->stride, 0, 0, s->width,
                        s->height);
}

static void wasm_window_present_rect(lui_window_t *win, const lvg_rect_t *dirty) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)win;
    lvg_surface_t *s = &ww->base.surface;
    if (!dirty) {
        wasm_window_present(win);
        return;
    }
    lui_wasm_present_js(ww->canvas_id, s->pixels, s->width, s->height, s->stride, dirty->x,
                        dirty->y, dirty->width, dirty->height);
}

static void wasm_window_present_rects(lui_window_t *win,
                                       const lvg_rect_t *rects, int count) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)win;
    lvg_surface_t *s = &ww->base.surface;
    if (!rects || count <= 0) {
        wasm_window_present(win);
        return;
    }
    for (int i = 0; i < count; i++) {
        const lvg_rect_t *d = &rects[i];
        if (d->width <= 0 || d->height <= 0)
            continue;
        lui_wasm_present_js(ww->canvas_id, s->pixels, s->width, s->height,
                            s->stride, d->x, d->y, d->width, d->height);
    }
}

static bool wasm_window_poll_event(lui_window_t *win, lui_event_t *ev) {
    lui_window_wasm_t *ww = (lui_window_wasm_t *)win;
    if (ww->evt_head == ww->evt_tail)
        return false;
    *ev = ww->event_queue[ww->evt_head];
    ww->evt_head = (ww->evt_head + 1) % WASM_EVT_QUEUE_SIZE;
    return true;
}

static bool wasm_window_wait_event(lui_window_t *win, lui_event_t *ev) {
    /* Browser main threads cannot block without Asyncify. */
    return wasm_window_poll_event(win, ev);
}

/* -------------------------------------------------------------------------
 * Platform ops table
 * ------------------------------------------------------------------------- */
const lui_platform_ops_t lui_platform_ops = {
    .init = wasm_init,
    .shutdown = wasm_shutdown,
    .window_create = wasm_window_create,
    .window_destroy = wasm_window_destroy,
    .window_show = wasm_window_show,
    .window_hide = wasm_window_hide,
    .window_set_title = wasm_window_set_title,
    .window_get_size = wasm_window_get_size,
    .window_get_physical_size = wasm_window_get_physical_size,
    .window_get_surface = wasm_window_get_surface,
    .window_present = wasm_window_present,
    .window_present_rect = wasm_window_present_rect,
    .window_present_rects = wasm_window_present_rects,
    .window_poll_event = wasm_window_poll_event,
    .window_wait_event = wasm_window_wait_event,
};

#endif /* LUI_PLATFORM_WASM */
