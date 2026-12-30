/* GPU viewport widget. SPDX-License-Identifier: Apache-2.0 */
#ifndef LIGHTUI_GPU_CANVAS_H
#define LIGHTUI_GPU_CANVAS_H
#include "gpu.h"
#include "gpu_gl.h"
#include "gpu_vk.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    lui_gpu_caps_t caps;
    int width, height;
    unsigned frame_index;
    const lui_gl_api_t *gl;
    unsigned gl_framebuffer;
    const lui_vk_api_t *vk;
    lui_VkPhysicalDevice physical_device;
    lui_VkDevice device;
    lui_VkCommandBuffer command_buffer;
    lui_VkRenderPass render_pass;
    lui_VkFramebuffer framebuffer;
} lui_gpu_frame_t;
/* All callbacks run on the window thread. init/resize/prepare run outside a
 * render pass; render runs with the canvas framebuffer/render pass active.
 * Do not submit, present, end the command buffer, or destroy borrowed handles.
 * Frame resources may be reused when their frame_index next arrives. */
typedef struct {
    bool (*init)(const lui_gpu_frame_t *, void *);
    bool (*resize)(const lui_gpu_frame_t *, void *);
    bool (*prepare)(const lui_gpu_frame_t *, void *);
    bool (*render)(const lui_gpu_frame_t *, void *);
    void (*destroy)(const lui_gpu_frame_t *, void *);
    int (*event)(const lui_event_t *, void *);
    void (*software)(lvg_canvas_t *, lvg_rect_t, void *);
} lui_gpu_canvas_callbacks_t;
typedef struct lui_gpu_canvas {
    lui_widget_t widget;
    lui_window_t *window;
    lui_gpu_canvas_callbacks_t callbacks;
    void *user;
    lvg_color_t clear_color;
    void *_target;
    struct lui_gpu_canvas *_next;
    bool _initialized;
    int _width, _height;
} lui_gpu_canvas_t;
bool lui_gpu_canvas_init(lui_gpu_canvas_t *, lui_window_t *, const lui_gpu_canvas_callbacks_t *,
                         void *);
bool lui_gl_canvas_init(lui_gpu_canvas_t *, lui_window_t *, const lui_gpu_canvas_callbacks_t *,
                        void *);
bool lui_vk_canvas_init(lui_gpu_canvas_t *, lui_window_t *, const lui_gpu_canvas_callbacks_t *,
                        void *);
/* Detach from the widget tree before destruction. Windows also detach and
 * release all registered GPU resources before destroying their device. */
void lui_gpu_canvas_destroy(lui_gpu_canvas_t *);
#ifdef __cplusplus
}
#endif
#endif
