/* Optional runtime graphics. No graphics SDK headers or link libraries needed.
 * SPDX-License-Identifier: Apache-2.0 */
#ifndef LIGHTUI_GPU_H
#define LIGHTUI_GPU_H
#include "window.h"
#include "layout.h"
#ifdef __cplusplus
extern "C" {
#endif
#if defined(_WIN32)
#define LUI_GPU_CALL __stdcall
#else
#define LUI_GPU_CALL
#endif
typedef void(LUI_GPU_CALL *lui_gpu_proc_t)(void);
typedef enum { LUI_GPU_SOFTWARE, LUI_GPU_OPENGL, LUI_GPU_VULKAN, LUI_GPU_AUTO } lui_gpu_backend_t;
typedef enum {
    LUI_GPU_OK,
    LUI_GPU_UNSUPPORTED,
    LUI_GPU_UNAVAILABLE,
    LUI_GPU_INVALID,
    LUI_GPU_OUT_OF_MEMORY,
    LUI_GPU_DRIVER_ERROR,
    LUI_GPU_DEVICE_LOST
} lui_gpu_result_t;
typedef struct {
    lui_gpu_result_t code;
    char message[256];
} lui_gpu_error_t;
typedef struct {
    const char *title;
    int width, height;
    uint32_t flags;
    lui_gpu_backend_t backend;
} lui_window_desc_t;
typedef struct {
    lui_gpu_backend_t backend;
    int major, minor;
    bool compute;
    char device[256];
} lui_gpu_caps_t;
/* Explicit requests fail without fallback. AUTO tries Vulkan, GL, software. */
lui_window_t *lui_window_create_ex(const lui_window_desc_t *desc, lui_gpu_error_t *error);
bool lui_window_gpu_caps(const lui_window_t *window, lui_gpu_caps_t *caps);
/* Explicit, synchronous capture of the next draw_widgets frame. The destination
 * must match the physical window size and remain alive until drawing completes.
 * Ordinary rendering never reads GPU pixels back. Pass NULL to cancel. */
bool lui_window_request_capture(lui_window_t *window, lvg_surface_t *destination);
const char *lui_gpu_backend_name(lui_gpu_backend_t backend);
/* Draw and present the complete tree, preserving CPU/GPU painter order.
 * UI coordinates match the backing canvas; GPU targets use physical pixels.
 * Call on the window thread. Do not call ordinary present after this function. */
lui_gpu_result_t lui_window_draw_widgets(lui_window_t *window, lui_widget_t *root,
                                         lvg_color_t background, lui_gpu_error_t *error);
#ifdef __cplusplus
}
#endif
#endif
