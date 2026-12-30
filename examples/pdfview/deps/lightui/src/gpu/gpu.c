/* SPDX-License-Identifier: Apache-2.0 */
#include "gpu_internal.h"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#endif
/* Xlib retains GLX extension close-display hooks. Keep drivers loaded until
 * after the platform closes its displays, even after the last GPU window. */
static struct {
    const char *name;
    void *handle;
} runtime_libraries[16];
static unsigned runtime_library_count;
void *lui_gpu_dlopen(const char *name)
{
    for (unsigned i = 0; i < runtime_library_count; i++)
        if (!strcmp(runtime_libraries[i].name, name))
            return runtime_libraries[i].handle;
    if (runtime_library_count == 16)
        return NULL;
    void *lib = NULL;
#if defined(_WIN32)
    lib = (void *)LoadLibraryExA(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#elif !defined(__EMSCRIPTEN__)
    lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
    if (lib) {
        runtime_libraries[runtime_library_count].name = name;
        runtime_libraries[runtime_library_count++].handle = lib;
    }
    return lib;
}
void lui_gpu_dlclose(void *lib) { (void)lib; }
void lui_gpu_runtime_shutdown(void)
{
    while (runtime_library_count) {
        void *lib = runtime_libraries[--runtime_library_count].handle;
#if defined(_WIN32)
        FreeLibrary((HMODULE)lib);
#elif !defined(__EMSCRIPTEN__)
        dlclose(lib);
#else
        (void)lib;
#endif
    }
}
lui_gpu_proc_t lui_gpu_dlsym(void *lib, const char *name)
{
    lui_gpu_proc_t fn = NULL;
    if (!lib)
        return NULL;
#if defined(_WIN32)
    fn = (lui_gpu_proc_t)GetProcAddress((HMODULE)lib, name);
#elif !defined(__EMSCRIPTEN__)
    void *p = dlsym(lib, name);
    memcpy(&fn, &p, sizeof(fn));
#else
    (void)name;
#endif
    return fn;
}
bool lui_gpu_fail(lui_gpu_state_t *g, lui_gpu_result_t code, const char *message)
{
    g->error.code = code;
    snprintf(g->error.message, sizeof(g->error.message), "%s", message);
    return false;
}
static bool surface_valid(const lvg_surface_t *s)
{
    const lvg_surface_view_t view = lvg_surface_as_view(s);
    return lvg_surface_view_valid(&view);
}
bool lui_window_request_capture(lui_window_t *w, lvg_surface_t *destination)
{
    if (!w)
        return false;
    if (destination && (!surface_valid(destination) || destination->width != w->surface.width ||
                        destination->height != w->surface.height))
        return false;
    w->capture = destination;
    return true;
}
const char *lui_gpu_backend_name(lui_gpu_backend_t backend)
{
    switch (backend) {
    case LUI_GPU_OPENGL:
        return "OpenGL";
    case LUI_GPU_VULKAN:
        return "Vulkan";
    case LUI_GPU_AUTO:
        return "Automatic";
    default:
        return "Software";
    }
}
lui_window_t *lui_window_create_ex(const lui_window_desc_t *d, lui_gpu_error_t *error)
{
    lui_gpu_error_t e = {LUI_GPU_INVALID, "Invalid window descriptor"};
    if (error)
        *error = e;
    if (!d || d->width <= 0 || d->height <= 0 || d->backend < LUI_GPU_SOFTWARE ||
        d->backend > LUI_GPU_AUTO)
        return NULL;
    lui_gpu_backend_t choices[3] = {LUI_GPU_VULKAN, LUI_GPU_OPENGL, LUI_GPU_SOFTWARE};
    int count = d->backend == LUI_GPU_AUTO ? 3 : 1;
    if (count == 1)
        choices[0] = d->backend;
    for (int i = 0; i < count; ++i) {
        lui_window_t *w =
            lui_window_create(d->title, d->width, d->height, d->flags | LUI_WINDOW_HIDDEN);
        if (!w) {
            e.code = LUI_GPU_UNAVAILABLE;
            snprintf(e.message, sizeof(e.message), "Native window creation failed");
            break;
        }
        if (choices[i] != LUI_GPU_SOFTWARE) {
            lui_gpu_state_t *g = calloc(1, sizeof(*g));
            if (!g) {
                lui_window_destroy(w);
                e.code = LUI_GPU_OUT_OF_MEMORY;
                snprintf(e.message, sizeof(e.message), "GPU state allocation failed");
                break;
            }
            g->window = w;
            g->native.kind = w->native_kind;
            g->native.display = w->native_display;
            g->native.surface = w->native_surface;
            g->native.window = w->native_window;
            w->gpu = g;
            bool ok = choices[i] == LUI_GPU_OPENGL ? lui_gpu_gl_create(g) : lui_gpu_vk_create(g);
            if (!ok) {
                e = g->error;
                lui_window_destroy(w);
                continue;
            }
        }
        if (!(d->flags & LUI_WINDOW_HIDDEN))
            lui_window_show(w);
        if (error) {
            error->code = LUI_GPU_OK;
            error->message[0] = 0;
        }
        return w;
    }
    if (error)
        *error = e;
    return NULL;
}
bool lui_window_gpu_caps(const lui_window_t *w, lui_gpu_caps_t *caps)
{
    if (!w || !caps)
        return false;
    memset(caps, 0, sizeof(*caps));
    if (w->gpu)
        *caps = w->gpu->caps;
    else
        snprintf(caps->device, sizeof(caps->device), "LightVG software rasterizer");
    return true;
}
static void trim_layers(lui_gpu_state_t *g, size_t used)
{
    for (size_t i = used; i < g->layer_capacity; ++i) {
        free(g->layers[i].storage);
        memset(&g->layers[i], 0, sizeof(g->layers[i]));
    }
}
static void clear_layers(lui_gpu_state_t *g)
{
    /* The last raster layer borrowed the window buffer until end() consumed it.
     * Clear it before the next frame, including transparent-background frames.
     * Use current storage: a native resize may have replaced the old pointer. */
    lvg_surface_t *s = &g->window->surface;
    lvg_rect_t bounds = lvg_rect_make(0, 0, s->width, s->height);
    for (size_t i = 0; i < g->layer_count; i++) {
        lui_gpu_layer_t *l = &g->layers[i];
        if (l->canvas || l->storage || !l->pixels)
            continue;
        lvg_rect_t r = lvg_rect_intersect(&l->rect, &bounds);
        for (int y = 0; y < r.height; y++)
            memset(s->pixels + (size_t)(r.y + y) * s->stride + r.x, 0, (size_t)r.width * 4);
    }
    g->layer_count = 0;
}
static lui_gpu_layer_t *append_layer(lui_gpu_state_t *g)
{
    if (g->layer_count == g->layer_capacity) {
        if (g->layer_capacity > SIZE_MAX / 2 / sizeof(*g->layers)) {
            lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Too many compositor layers");
            return NULL;
        }
        size_t cap = g->layer_capacity ? g->layer_capacity * 2 : 8;
        void *p = realloc(g->layers, cap * sizeof(*g->layers));
        if (!p) {
            lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Layer allocation failed");
            return NULL;
        }
        g->layers = p;
        memset(g->layers + g->layer_capacity, 0, (cap - g->layer_capacity) * sizeof(*g->layers));
        g->layer_capacity = cap;
    }
    lui_gpu_layer_t *l = &g->layers[g->layer_count++];
    uint32_t *storage = l->storage;
    size_t bytes = l->storage_bytes;
    memset(l, 0, sizeof(*l));
    l->storage = storage;
    l->storage_bytes = bytes;
    return l;
}
/* Row reduction is vectorizable. Once the top/bottom rows are known, only
 * pixels outside the horizontal bounds found so far can expand the rectangle. */
static bool raster_row_visible(const uint32_t *row, int width)
{
    uint32_t any = 0;
    for (int x = 0; x < width; x++)
        any |= row[x];
    return (any >> 24) != 0;
}
static lvg_rect_t raster_bounds(const lvg_surface_view_t *s)
{
    int top = 0, bottom = s->height;
    while (top < bottom && !raster_row_visible(s->pixels + (size_t)top * s->stride, s->width))
        top++;
    if (top == bottom)
        return lvg_rect_make(0, 0, 0, 0);
    while (bottom > top + 1 &&
           !raster_row_visible(s->pixels + (size_t)(bottom - 1) * s->stride, s->width))
        bottom--;
    int left = s->width, right = 0;
    for (int y = top; y < bottom && (left || right < s->width); y++) {
        const uint32_t *row = s->pixels + (size_t)y * s->stride;
        if (left && raster_row_visible(row, left))
            for (int x = 0; x < left; x++) {
                if (row[x] >> 24) {
                    left = x;
                    break;
                }
            }
        if (right < s->width && raster_row_visible(row + right, s->width - right))
            for (int x = s->width; x > right; x--) {
                if (row[x - 1] >> 24) {
                    right = x;
                    break;
                }
            }
    }
    return lvg_rect_make(left, top, right - left, bottom - top);
}
static bool raster_layer(lui_gpu_state_t *g, lvg_canvas_t *c, bool final)
{
    const lvg_surface_view_t view = lvg_canvas_view(c), *s = &view;
    if (!lvg_surface_view_valid(s))
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Invalid raster layer storage");
    /* Finish deferred AGG polygons before capturing or handing off their pixels. */
    lvg_canvas_flush(c);
    lvg_rect_t r = g->layer_count ? raster_bounds(s) : lvg_rect_make(0, 0, s->width, s->height);
    if (lvg_rect_is_empty(&r))
        return true;
    lui_gpu_layer_t *l = append_layer(g);
    if (!l)
        return false;
    l->rect = l->clip = r;
    if (final) {
        /* end() consumes the last layer synchronously: no snapshot is needed. */
        free(l->storage);
        l->storage = NULL;
        l->storage_bytes = 0;
        l->pixels = s->pixels + (size_t)r.y * s->stride + r.x;
        l->stride = s->stride;
        return true;
    }
    size_t bytes = (size_t)r.width * r.height * sizeof(uint32_t);
    /* Keep steady-size snapshots; trim oversized storage after layout shrinks. */
    if (l->storage_bytes < bytes || l->storage_bytes / 2 > bytes) {
        uint32_t *storage = realloc(l->storage, bytes);
        if (!storage)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Raster layer allocation failed");
        l->storage = storage;
        l->storage_bytes = bytes;
    }
    l->pixels = l->storage;
    l->stride = r.width;
    for (int y = 0; y < r.height; y++) {
        uint32_t *row = s->pixels + (size_t)(r.y + y) * s->stride + r.x;
        memcpy(l->pixels + (size_t)y * r.width, row, (size_t)r.width * 4);
        /* Clear storage, not SRC_OVER with transparent black. Preserve clip. */
        memset(row, 0, (size_t)r.width * 4);
    }
    return true;
}
static void canvas_draw(lui_widget_t *w, lvg_canvas_t *c)
{
    lui_gpu_canvas_t *v = (lui_gpu_canvas_t *)w;
    lvg_rect_t r = lui_widget_absolute_rect(w);
    lvg_rect_t clip = lvg_rect_intersect(&r, &c->_clip);
    if (lvg_rect_is_empty(&clip))
        return;
    lui_gpu_state_t *g = v->window ? v->window->gpu : NULL;
    if (!g || !g->drawing) {
        if (v->callbacks.software)
            v->callbacks.software(c, r, v->user);
        else
            lvg_canvas_fill_rect(c, r.x, r.y, r.width, r.height, LUI_STYLE_WINDOW);
        return;
    }
    if (g->error.code || !raster_layer(g, c, false))
        return;
    if (!g->ops.canvas(g, v, r.width, r.height)) {
        if (!g->error.code)
            lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "Canvas callback failed");
        return;
    }
    lui_gpu_layer_t *l = append_layer(g);
    if (l) {
        free(l->storage);
        l->storage = NULL;
        l->storage_bytes = 0;
        l->rect = r;
        l->clip = clip;
        l->canvas = v;
    }
}
static int canvas_event(lui_widget_t *w, const lui_event_t *e)
{
    lui_gpu_canvas_t *v = (lui_gpu_canvas_t *)w;
    return v->callbacks.event ? v->callbacks.event(e, v->user) : 0;
}
bool lui_gpu_canvas_init(lui_gpu_canvas_t *v, lui_window_t *w, const lui_gpu_canvas_callbacks_t *cb,
                         void *user)
{
    if (!v || !w || !cb)
        return false;
    /* Reinitializing a registered canvas would corrupt the intrusive list. */
    for (lui_gpu_canvas_t *entry = w->gpu_canvases; entry; entry = entry->_next)
        if (entry == v)
            return false;
    memset(v, 0, sizeof(*v));
    lui_widget_init(&v->widget);
    v->widget.draw = canvas_draw;
    v->widget.on_event = canvas_event;
    v->widget.flags |= LUI_WIDGET_FOCUSABLE;
    v->window = w;
    v->callbacks = *cb;
    v->user = user;
    v->clear_color = LUI_STYLE_WINDOW;
    v->_next = w->gpu_canvases;
    w->gpu_canvases = v;
    return true;
}
bool lui_gl_canvas_init(lui_gpu_canvas_t *v, lui_window_t *w, const lui_gpu_canvas_callbacks_t *cb,
                        void *user)
{
    return w && w->gpu && w->gpu->caps.backend == LUI_GPU_OPENGL &&
           lui_gpu_canvas_init(v, w, cb, user);
}
bool lui_vk_canvas_init(lui_gpu_canvas_t *v, lui_window_t *w, const lui_gpu_canvas_callbacks_t *cb,
                        void *user)
{
    return w && w->gpu && w->gpu->caps.backend == LUI_GPU_VULKAN &&
           lui_gpu_canvas_init(v, w, cb, user);
}
bool lui_gpu_callbacks(lui_gpu_state_t *g, lui_gpu_canvas_t *v, int width, int height)
{
    g->frame.width = width;
    g->frame.height = height;
    g->frame.caps = g->caps;
    if (!v->_initialized) {
        /* Mark before init so partially initialized application resources can be released. */
        v->_initialized = true;
        if (v->callbacks.init && !v->callbacks.init(&g->frame, v->user))
            return false;
    }
    if (v->_width != width || v->_height != height) {
        if (v->callbacks.resize && !v->callbacks.resize(&g->frame, v->user))
            return false;
        v->_width = width;
        v->_height = height;
    }
    return !v->callbacks.prepare || v->callbacks.prepare(&g->frame, v->user);
}
void lui_gpu_callback_destroy(lui_gpu_state_t *g, lui_gpu_canvas_t *v)
{
    g->frame.width = v->_width;
    g->frame.height = v->_height;
    if (v->_initialized && v->callbacks.destroy)
        v->callbacks.destroy(&g->frame, v->user);
    v->_initialized = false;
}
void lui_gpu_canvas_destroy(lui_gpu_canvas_t *v)
{
    if (!v)
        return;
    lui_gpu_state_t *g = v->window ? v->window->gpu : NULL;
    if (g) {
        if (g->ops.release_canvas)
            g->ops.release_canvas(g, v);
    }
    if (v->window) {
        lui_gpu_canvas_t **p = &v->window->gpu_canvases;
        while (*p && *p != v)
            p = &(*p)->_next;
        if (*p)
            *p = v->_next;
    }
    v->window = NULL;
    v->_target = NULL;
    v->_next = NULL;
}
void lui_gpu_window_destroy(lui_window_t *w)
{
    lui_gpu_state_t *g = w->gpu;
    while (w->gpu_canvases)
        lui_gpu_canvas_destroy(w->gpu_canvases);
    if (!g)
        return;
    if (g->ops.destroy)
        g->ops.destroy(g);
    trim_layers(g, 0);
    free(g->layers);
    free(g);
    w->gpu = NULL;
}
lui_gpu_result_t lui_window_draw_widgets(lui_window_t *w, lui_widget_t *root, lvg_color_t bg,
                                         lui_gpu_error_t *error)
{
    if (error)
        memset(error, 0, sizeof(*error));
    if (!w || !root) {
        if (error) {
            error->code = LUI_GPU_INVALID;
            snprintf(error->message, sizeof(error->message), "Window and root widget are required");
        }
        return LUI_GPU_INVALID;
    }
    lvg_surface_t *s = lui_window_get_surface(w);
    if (!s || s->width <= 0 || s->height <= 0 || w->minimized) {
        w->capture = NULL;
        return LUI_GPU_OK;
    }
    if (!surface_valid(s)) {
        w->capture = NULL;
        if (error) {
            error->code = LUI_GPU_INVALID;
            snprintf(error->message, sizeof(error->message), "Invalid window surface storage");
        }
        return LUI_GPU_INVALID;
    }
    if (w->capture && (!surface_valid(w->capture) || w->capture->width != s->width ||
                       w->capture->height != s->height)) {
        w->capture = NULL;
        if (error) {
            error->code = LUI_GPU_INVALID;
            snprintf(error->message, sizeof(error->message), "Capture size changed before drawing");
        }
        return LUI_GPU_INVALID;
    }
    lvg_canvas_t c;
    c = lvg_canvas_begin(s);
    lui_gpu_state_t *g = w->gpu;
    if (!g) {
        lvg_canvas_clear(&c, bg);
        lui_widget_draw_tree(root, &c);
        if (w->capture) {
            for (int y = 0; y < s->height; y++)
                memcpy(w->capture->pixels + (size_t)y * w->capture->stride,
                       s->pixels + (size_t)y * s->stride, (size_t)s->width * 4);
            w->capture = NULL;
        }
        lui_window_present(w);
        return LUI_GPU_OK;
    }
    clear_layers(g);
    if (g->error.code || !g->ops.begin(g))
        goto done;
    g->drawing = true;
    lvg_canvas_clear(&c, bg);
    lui_widget_draw_tree(root, &c);
    if (!g->error.code && raster_layer(g, &c, true))
        g->ops.end(g);
    g->drawing = false;
done:
    trim_layers(g, g->layer_count);
    w->capture = NULL;
    if (error)
        *error = g->error;
    return g->error.code;
}
