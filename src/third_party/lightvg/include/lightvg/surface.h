/*
 * lightvg/surface.h — Pixel-buffer surface
 *
 * A surface is a plain 32-bit ARGB pixel buffer (0xAARRGGBB per pixel).
 * On HiDPI displays the physical buffer is larger than the logical size;
 * dpi_scale reflects the ratio (e.g. 2.0 for Apple Retina).
 *
 * Portability notes
 * -----------------
 * Memory comes from calloc/free, or from the macros LVG_CALLOC(count, size)
 * and LVG_FREE(ptr) when the module is compiled with both defined. Pixels that
 * live elsewhere are drawn through a view, see lvg_surface_wrap().
 *
 * The PPM writer needs no libc. The PNG/JPEG writers and the ones that take a
 * path are in surface_export.c; `LVG_NO_STDIO` drops the latter.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTVG_SURFACE_H
#define LIGHTVG_SURFACE_H

#include <stddef.h>
#include <stdint.h>
#include "safec_compat.h"
#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * lvg_surface_t — a pixel buffer that owns its pixels.
 *
 * Layout: row-major, top-to-bottom.
 * pixels[y * stride + x] is the pixel at logical coordinate (x, y).
 * stride >= width (in uint32_t units, not bytes).
 * Code that fills in the struct itself must set pixel_count too.
 */
typedef struct {
    uint32_t *LVG_OWNED LVG_NULLABLE LVG_COUNTED(pixel_count) pixels;
                            /* pixel data: ARGB packed as 0xAARRGGBB  */
    int        width;       /* logical width  (columns)                */
    int        height;      /* logical height (rows)                   */
    int        stride;      /* row stride in uint32_t units            */
    float      dpi_scale;   /* HiDPI backing-store scale (1.0 = 1x)   */
    /* Cached whole-surface opacity: 0 = unknown, 1 = all alpha == 255,
     * 2 = contains non-opaque pixels. Reset when a canvas is started on the
     * surface; see lvg_surface_update_opacity(). */
    uint8_t    _opaque;
    size_t     pixel_count; /* elements in pixels, >= height * stride  */
} lvg_surface_t;

/**
 * lvg_surface_view_t — borrowed pixels: of a surface, or of any buffer.
 *
 * Keep one only while the pixels stay alive and in place: a surface that is
 * resized or destroyed leaves its views dangling. Safe C checks this.
 */
typedef struct LVG_VIEW {
    uint32_t *LVG_NULLABLE LVG_COUNTED(pixel_count) pixels;
    int        width;
    int        height;
    int        stride;
    float      dpi_scale;
    uint8_t    _opaque;     /* as in lvg_surface_t */
    size_t     pixel_count;
} lvg_surface_view_t;

/** Validate geometry against the storage the view says it has. */
static inline bool lvg_surface_view_valid(const lvg_surface_view_t *LVG_NULLABLE v)
{
    return v && v->pixels && v->width > 0 && v->height > 0 &&
           v->stride >= v->width &&
           (size_t)v->height <= SIZE_MAX / sizeof(uint32_t) / (size_t)v->stride &&
           (size_t)(v->height - 1) * (size_t)v->stride + (size_t)v->width <= v->pixel_count;
}

/* -------------------------------------------------------------------------
 * Writer callback
 * ------------------------------------------------------------------------- */

/** Byte-stream writer: called with each chunk emitted by PPM/PNG encoders.
 *  Return value: number of bytes actually consumed (usually `len`); any
 *  short-write is treated as an error and aborts encoding. */
typedef size_t (*lvg_write_fn)(void *LVG_NULLABLE userdata,
                               const unsigned char *LVG_COUNTED(len) data,
                               size_t len);

/* -------------------------------------------------------------------------
 * Surface lifecycle
 * ------------------------------------------------------------------------- */

/**
 * Allocate a new surface of the given dimensions.
 * Pixels are zero-initialised (fully transparent black).
 * Returns NULL on allocation failure or invalid dimensions.
 */
lvg_surface_t *LVG_OWNED LVG_NULLABLE lvg_surface_create(int width, int height);

/**
 * Destroy a surface allocated with lvg_surface_create().
 * Passing NULL is a no-op.
 */
void lvg_surface_destroy(lvg_surface_t *LVG_OWNED LVG_NULLABLE surface);

/**
 * View an existing buffer of @pixel_count pixels — no ownership is taken.
 * Drawing does nothing when the count is too small for the geometry.
 */
lvg_surface_view_t lvg_surface_wrap(uint32_t *LVG_NULLABLE LVG_COUNTED(pixel_count) pixels,
                                    size_t pixel_count,
                                    int width, int height, int stride);

/**
 * Declare whether every pixel in @surface is opaque (alpha == 255).
 *
 * Image drawing scans the source for transparency to choose a fast opaque
 * resampler.  That scan is O(source area) on every draw; call this, or
 * lvg_surface_update_opacity(), after filling an image to skip it.  Only
 * lvg_canvas_begin() forgets the answer: a canvas does not know its surface.
 * So call it when you are done with the canvas, not between two draws on it;
 * direct writes to `surface->pixels` should be followed by
 * lvg_surface_invalidate_opacity() when alpha may have changed.
 */
void lvg_surface_set_opaque(lvg_surface_t *LVG_NULLABLE surface, bool opaque);

/** Look at every pixel and remember whether all are opaque. */
void lvg_surface_update_opacity(lvg_surface_t *LVG_NULLABLE surface);

/** Forget any cached opacity hint (after writing pixels directly). */
void lvg_surface_invalidate_opacity(lvg_surface_t *LVG_NULLABLE surface);

/**
 * View the surface's pixels. The view is valid for as long as the surface's
 * buffer is. Returns a zero-initialised view when `surface` is NULL.
 */
static inline lvg_surface_view_t lvg_surface_as_view(const lvg_surface_t *LVG_NULLABLE surface)
{
    if (!surface || !surface->pixels) {
        lvg_surface_view_t none = { 0, 0, 0, 0, 0.0f, 0, 0 };
        return none;
    }
    lvg_surface_view_t v = { surface->pixels, surface->width, surface->height,
                             surface->stride, surface->dpi_scale,
                             surface->_opaque, surface->pixel_count };
    return v;
}

/**
 * Resize a surface (re-allocates the pixel buffer). An unchanged size is a no-op. Pixel contents after a size change
 * are undefined.
 * Returns false on allocation failure; the surface is not modified.
 */
bool lvg_surface_resize(lvg_surface_t *LVG_NULLABLE surface, int new_width, int new_height);

/* -------------------------------------------------------------------------
 * Writers — callback flavor (no stdio dependency)
 * ------------------------------------------------------------------------- */

/**
 * Encode the surface as binary PPM (P6, RGB, no alpha) and stream it through
 * `write_cb`. Returns 0 on success, -1 on I/O (short-write) or argument error.
 */
int lvg_surface_write_ppm(const lvg_surface_view_t *LVG_NULLABLE surface,
                          lvg_write_fn LVG_NULLABLE write_cb,
                          void *LVG_NULLABLE userdata);

/**
 * Encode the surface as PNG (RGBA) and stream it through `write_cb`.
 * Requires the optional PNG backend (compile with LVG_ENABLE_PNG).
 * Returns 0 on success, -1 on error. When PNG support is disabled at
 * compile time this always returns -1.
 */
int lvg_surface_write_png(const lvg_surface_view_t *LVG_NULLABLE surface,
                          lvg_write_fn LVG_NULLABLE write_cb,
                          void *LVG_NULLABLE userdata);

/**
 * Encode the surface as JPEG and stream it through `write_cb`.
 * Alpha is discarded (JPEG does not support an alpha channel).
 * `quality` is clamped to [1, 100]; higher = better quality / larger file.
 * Typical values: 75 (web default), 90 (visually lossless).
 * Requires the optional JPEG backend (compile with LVG_ENABLE_JPEG).
 * Returns 0 on success, -1 on error. When JPEG support is disabled at
 * compile time this always returns -1.
 */
int lvg_surface_write_jpeg(const lvg_surface_view_t *LVG_NULLABLE surface,
                           lvg_write_fn LVG_NULLABLE write_cb,
                          void *LVG_NULLABLE userdata,
                           int quality);

/* -------------------------------------------------------------------------
 * Writers — file path flavor (uses stdio; compiled when LVG_NO_STDIO
 * is NOT defined)
 * ------------------------------------------------------------------------- */

#ifndef LVG_NO_STDIO
/**
 * Save surface to a PPM file (binary P6 format, no alpha).
 * Returns 0 on success, -1 on error.
 */
int lvg_surface_save_ppm(const lvg_surface_view_t *LVG_NULLABLE surface, const char *path);

/**
 * Save surface to a PNG file (RGBA, lossless).
 * Requires LVG_ENABLE_PNG at compile time.
 * Returns 0 on success, -1 on error.
 */
int lvg_surface_save_png(const lvg_surface_view_t *LVG_NULLABLE surface, const char *path);

/**
 * Save surface to a JPEG file (RGB, lossy). `quality` is clamped to [1, 100].
 * Requires LVG_ENABLE_JPEG at compile time.
 * Returns 0 on success, -1 on error.
 */
int lvg_surface_save_jpeg(const lvg_surface_view_t *LVG_NULLABLE surface, const char *path,
                          int quality);

/**
 * Save surface to a file, choosing format by extension
 * (.png, .ppm, .jpg, .jpeg). JPEG uses a default quality of 90; use
 * lvg_surface_save_jpeg() directly to control it. Unknown extensions fall
 * back to PPM.
 * Returns 0 on success, -1 on error.
 */
int lvg_surface_save(const lvg_surface_view_t *LVG_NULLABLE surface, const char *path);
#endif /* LVG_NO_STDIO */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTVG_SURFACE_H */
