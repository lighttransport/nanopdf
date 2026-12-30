/*
 * lightvg/src/surface.c — Pixel-buffer surface implementation
 *
 * Safe C checks this file (see README). surface_export.c has the writers that
 * need libm or stdio.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightvg/surface.h>

#include <stdint.h>
#include <string.h>

#if !defined(LVG_CALLOC) || !defined(LVG_FREE)
#  include <stdlib.h>
#endif
#ifndef LVG_CALLOC
#  define LVG_CALLOC(count, size) calloc(count, size)
#endif
#ifndef LVG_FREE
#  define LVG_FREE(p) free(p)
#endif

/* -------------------------------------------------------------------------
 * Lifecycle
 * ------------------------------------------------------------------------- */

/* Pixels of a w x h surface, or 0 if that is empty or too large. Matters on
 * 32-bit hosts; on 64-bit the guard is effectively free. */
static size_t lvg__pixel_count(int width, int height)
{
    if (width <= 0 || height <= 0) return 0;
    if ((uint64_t)width * (uint64_t)height > (uint64_t)(SIZE_MAX / sizeof(uint32_t)))
        return 0;
    return (size_t)width * (size_t)height;
}

lvg_surface_t *LVG_OWNED LVG_NULLABLE lvg_surface_create(int width, int height)
{
    size_t count = lvg__pixel_count(width, height);
    if (count == 0) return NULL;

    lvg_surface_t *LVG_OWNED LVG_NULLABLE s = LVG_CALLOC(1, sizeof(lvg_surface_t));
    if (!s) return NULL;
    uint32_t *LVG_OWNED LVG_NULLABLE px = LVG_CALLOC(count, sizeof(uint32_t));
    if (!px) {
        LVG_FREE(s);
        return NULL;
    }

    LVG_SET(s->pixels, s->pixel_count, px, count);
    s->width     = width;
    s->height    = height;
    s->stride    = width;
    s->dpi_scale = 1.0f;
    s->_opaque   = 0;   /* unknown: callers may fill pixels directly */
    return s;
}

void lvg_surface_destroy(lvg_surface_t *LVG_OWNED LVG_NULLABLE surface)
{
    if (!surface) return;
    LVG_FREE(LVG_TAKE(surface->pixels));
    LVG_FREE(surface);
}

void lvg_surface_set_opaque(lvg_surface_t *LVG_NULLABLE surface, bool opaque)
{
    if (surface) surface->_opaque = opaque ? 1 : 2;
}

void lvg_surface_update_opacity(lvg_surface_t *LVG_NULLABLE surface)
{
    if (!surface) return;
    surface->_opaque = 0;
    const lvg_surface_view_t v = lvg_surface_as_view(surface);
    if (!lvg_surface_view_valid(&v) || !v.pixels) return;
    uint32_t all = 0xFFFFFFFFu;
    for (int y = 0; y < v.height && (all >> 24) == 0xFFu; y++) {
        size_t row = (size_t)y * (size_t)v.stride;
        for (int x = 0; x < v.width; x++) all &= v.pixels[row + (size_t)x];
    }
    surface->_opaque = (all >> 24) == 0xFFu ? 1 : 2;
}

void lvg_surface_invalidate_opacity(lvg_surface_t *LVG_NULLABLE surface)
{
    if (surface) surface->_opaque = 0;
}

lvg_surface_view_t lvg_surface_wrap(uint32_t *LVG_NULLABLE LVG_COUNTED(pixel_count) pixels,
                                    size_t pixel_count,
                                    int width, int height, int stride)
{
    lvg_surface_view_t v = { pixels, width, height, stride, 1.0f,
                             0 /* opacity unknown */, pixel_count };
    return v;
}

bool lvg_surface_resize(lvg_surface_t *LVG_NULLABLE surface, int new_width, int new_height)
{
    size_t count = lvg__pixel_count(new_width, new_height);
    if (!surface || count == 0) return false;

    if (surface->pixels && surface->width == new_width && surface->height == new_height &&
        surface->stride == new_width) return true;

    uint32_t *LVG_OWNED LVG_NULLABLE px = LVG_CALLOC(count, sizeof(uint32_t));
    if (!px) return false;

    LVG_FREE(LVG_TAKE(surface->pixels));
    LVG_SET(surface->pixels, surface->pixel_count, px, count);
    surface->width  = new_width;
    surface->height = new_height;
    surface->stride = new_width;
    surface->_opaque = 0;   /* unknown: callers may fill pixels directly */
    return true;
}

/* -------------------------------------------------------------------------
 * PPM writer (callback-based, no stdio)
 * ------------------------------------------------------------------------- */

static int lvg__emit(lvg_write_fn cb, void *LVG_NULLABLE ud,
                     const unsigned char *LVG_COUNTED(n) buf, size_t n)
{
    return (cb(ud, buf, n) == n) ? 0 : -1;
}

/* Unsigned int as decimal ASCII and one more character. */
static int lvg__emit_uint(lvg_write_fn cb, void *LVG_NULLABLE ud, unsigned v,
                          unsigned char end)
{
    unsigned char buf[16];
    size_t at = sizeof(buf);
    buf[--at] = end;
    do {
        buf[--at] = (unsigned char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    return lvg__emit(cb, ud, &buf[at], sizeof(buf) - at);
}

int lvg_surface_write_ppm(const lvg_surface_view_t *LVG_NULLABLE surface,
                          lvg_write_fn LVG_NULLABLE write_cb,
                          void *LVG_NULLABLE userdata)
{
    if (!surface || !lvg_surface_view_valid(surface) || !write_cb) return -1;
    if (!surface->pixels) return -1;
    int w = surface->width, h = surface->height;

    /* Header: "P6\n<w> <h>\n255\n" */
    static const unsigned char magic[3] = { 'P', '6', '\n' };
    if (lvg__emit(write_cb, userdata, magic, sizeof(magic)) != 0) return -1;
    if (lvg__emit_uint(write_cb, userdata, (unsigned)w, ' ') != 0) return -1;
    if (lvg__emit_uint(write_cb, userdata, (unsigned)h, '\n') != 0) return -1;
    if (lvg__emit_uint(write_cb, userdata, 255u, '\n') != 0) return -1;

    /* Chunked conversion keeps the stack buffer small (~3 KB) so this works
     * on constrained targets regardless of image width. */
    enum { CHUNK = 1024 };
    unsigned char rowbuf[CHUNK * 3];
    for (int y = 0; y < h; y++) {
        size_t row = (size_t)y * (size_t)surface->stride;
        int x = 0;
        while (x < w) {
            int n = (w - x) < CHUNK ? (w - x) : CHUNK;
            for (int i = 0; i < n; i++) {
                uint32_t px = surface->pixels[row + (size_t)x + (size_t)i];
                rowbuf[i * 3 + 0] = (unsigned char)((px >> 16) & 0xFF);
                rowbuf[i * 3 + 1] = (unsigned char)((px >>  8) & 0xFF);
                rowbuf[i * 3 + 2] = (unsigned char)( px        & 0xFF);
            }
            if (lvg__emit(write_cb, userdata, rowbuf, (size_t)n * 3) != 0)
                return -1;
            x += n;
        }
    }
    return 0;
}
