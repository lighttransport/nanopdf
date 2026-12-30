/*
 * lightvg/src/surface_export.c — PNG/JPEG encoders and saving to a path
 *
 * Apart from surface.c because it needs stb_image_write, libm and stdio,
 * which the freestanding Safe C build leaves out.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightvg/surface.h>

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * PNG / JPEG writers (optional; pull in stb_image_write + its libm usage)
 * ------------------------------------------------------------------------- */

#if defined(LVG_ENABLE_PNG) || defined(LVG_ENABLE_JPEG)

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../third_party/stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

typedef struct {
    lvg_write_fn cb;
    void *ud;
    int failed;
} lvg__stbi_ctx;

static void lvg__stbi_write_thunk(void *context, void *data, int size) {
    lvg__stbi_ctx *c = (lvg__stbi_ctx *)context;
    if (c->failed) return;
    if (c->cb(c->ud, (const unsigned char *)data, (size_t)size) != (size_t)size) c->failed = 1;
}

/* Convert ARGB32 surface → packed RGBA (4 bytes/pixel) in a fresh buffer. */
static unsigned char *lvg__surface_to_rgba(const lvg_surface_view_t *surface)
{
    int w = surface->width, h = surface->height;
    if (w <= 0 || h <= 0) return NULL;
    if ((uint64_t)w * (uint64_t)h > (uint64_t)(SIZE_MAX / 4)) return NULL;
    unsigned char *rgba = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    if (!rgba) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t px = surface->pixels[(size_t)y * surface->stride + x];
            size_t off = ((size_t)y * w + x) * 4;
            rgba[off + 0] = (unsigned char)((px >> 16) & 0xFF);
            rgba[off + 1] = (unsigned char)((px >>  8) & 0xFF);
            rgba[off + 2] = (unsigned char)( px        & 0xFF);
            rgba[off + 3] = (unsigned char)((px >> 24) & 0xFF);
        }
    }
    return rgba;
}

/* Convert ARGB32 surface → packed RGB (3 bytes/pixel) — for JPEG which
 * doesn't support alpha. Alpha is flattened against opaque black. */
static unsigned char *lvg__surface_to_rgb(const lvg_surface_view_t *surface)
{
    int w = surface->width, h = surface->height;
    if (w <= 0 || h <= 0) return NULL;
    if ((uint64_t)w * (uint64_t)h > (uint64_t)(SIZE_MAX / 3)) return NULL;
    unsigned char *rgb = (unsigned char *)malloc((size_t)w * (size_t)h * 3);
    if (!rgb) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t px = surface->pixels[(size_t)y * surface->stride + x];
            size_t off = ((size_t)y * w + x) * 3;
            rgb[off + 0] = (unsigned char)((px >> 16) & 0xFF);
            rgb[off + 1] = (unsigned char)((px >>  8) & 0xFF);
            rgb[off + 2] = (unsigned char)( px        & 0xFF);
        }
    }
    return rgb;
}

#endif /* stb backend enabled */

#ifdef LVG_ENABLE_PNG
int lvg_surface_write_png(const lvg_surface_view_t *surface,
                          lvg_write_fn write_cb, void *userdata)
{
    if (!lvg_surface_view_valid(surface) || !write_cb) return -1;
    /* stb uses signed int offsets/row byte counts internally. */
    if ((uint64_t)surface->width * surface->height > INT_MAX / 4) return -1;
    unsigned char *rgba = lvg__surface_to_rgba(surface);
    if (!rgba) return -1;
    lvg__stbi_ctx ctx = { write_cb, userdata, 0 };
    int ok = stbi_write_png_to_func(lvg__stbi_write_thunk, &ctx,
                                    surface->width, surface->height,
                                    4, rgba, surface->width * 4);
    free(rgba);
    return (ok && !ctx.failed) ? 0 : -1;
}
#else
int lvg_surface_write_png(const lvg_surface_view_t *surface,
                          lvg_write_fn write_cb, void *userdata)
{
    (void)surface; (void)write_cb; (void)userdata;
    return -1;
}
#endif /* LVG_ENABLE_PNG */

#ifdef LVG_ENABLE_JPEG
int lvg_surface_write_jpeg(const lvg_surface_view_t *surface,
                           lvg_write_fn write_cb, void *userdata,
                           int quality)
{
    if (!lvg_surface_view_valid(surface) || !write_cb) return -1;
    if (quality < 1)   quality = 1;
    if (quality > 100) quality = 100;
    if ((uint64_t)surface->width * surface->height > INT_MAX / 3) return -1;
    unsigned char *rgb = lvg__surface_to_rgb(surface);
    if (!rgb) return -1;
    lvg__stbi_ctx ctx = { write_cb, userdata, 0 };
    int ok = stbi_write_jpg_to_func(lvg__stbi_write_thunk, &ctx,
                                    surface->width, surface->height,
                                    3, rgb, quality);
    free(rgb);
    return (ok && !ctx.failed) ? 0 : -1;
}
#else
int lvg_surface_write_jpeg(const lvg_surface_view_t *surface,
                           lvg_write_fn write_cb, void *userdata,
                           int quality)
{
    (void)surface; (void)write_cb; (void)userdata; (void)quality;
    return -1;
}
#endif /* LVG_ENABLE_JPEG */

/* -------------------------------------------------------------------------
 * Path-based save helpers (stdio)
 * ------------------------------------------------------------------------- */

#ifndef LVG_NO_STDIO
#include <stdio.h>

static size_t lvg__stdio_write(void *ud, const unsigned char *data, size_t len) {
    return fwrite(data, 1, len, (FILE *)ud);
}

int lvg_surface_save_ppm(const lvg_surface_view_t *surface, const char *path)
{
    if (!surface || !path) return -1;
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int rc = lvg_surface_write_ppm(surface, lvg__stdio_write, fp);
    if (fclose(fp) != 0) rc = -1;
    return rc;
}

int lvg_surface_save_png(const lvg_surface_view_t *surface, const char *path)
{
    if (!surface || !path) return -1;
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int rc = lvg_surface_write_png(surface, lvg__stdio_write, fp);
    if (fclose(fp) != 0) rc = -1;
    return rc;
}

int lvg_surface_save_jpeg(const lvg_surface_view_t *surface, const char *path,
                          int quality)
{
    if (!surface || !path) return -1;
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int rc = lvg_surface_write_jpeg(surface, lvg__stdio_write, fp, quality);
    if (fclose(fp) != 0) rc = -1;
    return rc;
}

static int lvg__ext_eq(const char *path, size_t len, const char *ext, size_t elen) {
    if (len < elen) return 0;
    const char *s = path + len - elen;
    for (size_t i = 0; i < elen; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        if (c != ext[i]) return 0;
    }
    return 1;
}

int lvg_surface_save(const lvg_surface_view_t *surface, const char *path)
{
    if (!surface || !path) return -1;
    size_t len = strlen(path);
    if (lvg__ext_eq(path, len, ".png",  4)) return lvg_surface_save_png(surface, path);
    if (lvg__ext_eq(path, len, ".ppm",  4)) return lvg_surface_save_ppm(surface, path);
    if (lvg__ext_eq(path, len, ".jpg",  4)) return lvg_surface_save_jpeg(surface, path, 90);
    if (lvg__ext_eq(path, len, ".jpeg", 5)) return lvg_surface_save_jpeg(surface, path, 90);
    return lvg_surface_save_ppm(surface, path);
}

#endif /* !LVG_NO_STDIO */
