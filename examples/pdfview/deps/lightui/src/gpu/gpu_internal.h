/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LUI_GPU_INTERNAL_H
#define LUI_GPU_INTERNAL_H
#include <lightui/gpu_canvas.h>
#include "../platform/platform_internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct {
    int kind; /* 1=X11, 2=Wayland, 3=Win32 */
    void *display, *surface;
    uintptr_t window;
} lui_gpu_native_t;
typedef struct {
    lvg_rect_t rect, clip;
    uint32_t *pixels;
    int stride;
    uint32_t *storage;
    size_t storage_bytes;
    lui_gpu_canvas_t *canvas;
} lui_gpu_layer_t;
typedef struct lui_gpu_state lui_gpu_state_t;
typedef struct {
    bool (*begin)(lui_gpu_state_t *);
    bool (*canvas)(lui_gpu_state_t *, lui_gpu_canvas_t *, int, int);
    bool (*end)(lui_gpu_state_t *);
    void (*release_canvas)(lui_gpu_state_t *, lui_gpu_canvas_t *);
    void (*destroy)(lui_gpu_state_t *);
} lui_gpu_ops_t;
struct lui_gpu_state {
    lui_window_t *window;
    lui_gpu_native_t native;
    lui_gpu_caps_t caps;
    lui_gpu_error_t error;
    lui_gpu_ops_t ops;
    void *backend;
    lui_gpu_layer_t *layers;
    size_t layer_count, layer_capacity;
    bool drawing;
    lui_gpu_frame_t frame;
};
void *lui_gpu_dlopen(const char *name);
void lui_gpu_dlclose(void *lib);
void lui_gpu_runtime_shutdown(void);
lui_gpu_proc_t lui_gpu_dlsym(void *lib, const char *name);
bool lui_gpu_fail(lui_gpu_state_t *, lui_gpu_result_t, const char *);
bool lui_gpu_gl_create(lui_gpu_state_t *);
bool lui_gpu_vk_create(lui_gpu_state_t *);
void lui_gpu_window_destroy(lui_window_t *);
bool lui_gpu_callbacks(lui_gpu_state_t *, lui_gpu_canvas_t *, int, int);
void lui_gpu_callback_destroy(lui_gpu_state_t *, lui_gpu_canvas_t *);
#endif
