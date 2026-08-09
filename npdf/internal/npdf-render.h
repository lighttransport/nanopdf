/* SPDX-License-Identifier: Apache-2.0
 * npdf-render.h — Pure C11 page rasterizer (Phase 4)
 *
 * Interprets page content streams and rasterizes vector graphics (paths,
 * fills, strokes, colors, transforms, graphics-state stack) into an 8-bit
 * RGB framebuffer. Text, images, clipping and blends are not handled yet.
 */
#ifndef NANOPDF_RENDER_H_
#define NANOPDF_RENDER_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Rasterize a page into an 8-bit RGB framebuffer (width*height*3 bytes).
 * Renders at the page's MediaBox size scaled to `scale` (1.0 = 1 pixel per
 * point; 1.5 gives a 150%-sized image). `out` is malloc'd (free() it). */
int npdf_page_render(npdf_document *doc, const npdf_value *page_dict,
                     double scale, uint8_t **out, uint32_t *out_width,
                     uint32_t *out_height, size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_RENDER_H_ */
