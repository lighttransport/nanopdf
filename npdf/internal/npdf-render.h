/* SPDX-License-Identifier: Apache-2.0
 * npdf-render.h — Pure C11 page rasterizer (Phase 4)
 *
 * Interprets page content streams and rasterizes vector graphics (paths,
 * fills, strokes, colors, transforms, graphics-state stack) into an 8-bit
 * RGB/RGBA framebuffer, including embedded fonts, images and clipping.
 * Annotations and form fields are drawn on top (npdf-annot-appearance.h),
 * except hidden ones and pop-ups.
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

typedef enum {
  NPDF_PIXEL_FORMAT_RGB = 3,
  NPDF_PIXEL_FORMAT_RGBA = 4
} npdf_pixel_format;

/* A document-scoped, bounded glyph bitmap cache for page batches. The document
 * is borrowed and must outlive the context. A zero budget disables retention.
 */
typedef struct npdf_render_context npdf_render_context;
npdf_render_context* _Nullable _Owned npdf_render_context_create(
    npdf_document* doc, size_t cache_bytes);
void npdf_render_context_destroy(npdf_render_context* _Owned context);
size_t npdf_render_context_cache_bytes(const npdf_render_context* context);
int npdf_render_context_page(npdf_render_context* context, uint32_t page_index,
                             double scale, uint32_t max_dimension,
                             npdf_pixel_format format, uint8_t *_Owned _Nullable *out,
                             uint32_t* width, uint32_t* height, size_t* size);

int npdf_render_context_into(npdf_render_context* context,
                             const npdf_value* page, double scale,
                             npdf_pixel_format format, uint8_t* storage,
                             size_t capacity, uint8_t*_Unchecked _Nullable *out, uint32_t* width,
                             uint32_t* height, size_t* size);

/* Crop coordinates are displayed page points (top-left), after rotation and
 * UserUnit. The crop is intersected with the visible page before rendering. */
int npdf_render_context_region(npdf_render_context* context,
                               uint32_t page_index,
                               const double* _Nullable __counted_by_or_null(4) crop_xywh,
                               double scale, uint32_t max_dimension,
                               npdf_pixel_format format, uint8_t *_Owned _Nullable *out,
                               uint32_t* width, uint32_t* height, size_t* size);

/* A page as it is shown: cropped, turned by /Rotate and scaled by /UserUnit. */
typedef struct {
  double width, height; /* in points */
  int rotation;         /* clockwise: 0, 90, 180 or 270 */
  /* From shown points, measured from the top left corner, to the page's own
   * coordinates: x' = m[0] x + m[2] y + m[4], y' = m[1] x + m[3] y + m[5]. */
  double to_page[6];
} npdf_page_view;
/* Returns 0 if there is no such page or it has no area. */
int npdf_document_page_view(npdf_document* doc, uint32_t page_index, npdf_page_view* view);

/* Rasterize a page into an 8-bit RGB framebuffer (width*height*3 bytes).
 * Renders at the page's CropBox (falling back to MediaBox) scaled to `scale`
 * (1.0 = 1 pixel per point; 1.5 gives a 150%-sized image). `out` is malloc'd
 * (free() it). */
int npdf_page_render(npdf_document* doc, const npdf_value* page_dict,
                     double scale, uint8_t *_Owned _Nullable *out, uint32_t* out_width,
                     uint32_t* out_height, size_t* out_size);

/* Format-selectable renderer. RGBA output is straight-alpha with an opaque
 * white page background and is laid out exactly as HTML ImageData expects.
 * This avoids a full-frame RGB-to-RGBA conversion in WebAssembly callers. */
int npdf_page_render_ex(npdf_document* doc, const npdf_value* page_dict,
                        double scale, npdf_pixel_format format, uint8_t *_Owned _Nullable *out,
                        uint32_t* out_width, uint32_t* out_height,
                        size_t* out_size);

/* Render into caller-owned storage. `buffer_capacity` must be large enough for
 * width*height*channels bytes. On success `out` points at `buffer`; ownership
 * remains with the caller. This is useful for interactive renderers that want
 * to reuse a bounded framebuffer instead of allocating one for every paint. */
int npdf_page_render_into_ex(npdf_document* doc, const npdf_value* page_dict,
                             double scale, npdf_pixel_format format,
                             uint8_t* buffer, size_t buffer_capacity,
                             uint8_t*_Unchecked _Nullable *out, uint32_t* out_width,
                             uint32_t* out_height, size_t* out_size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_RENDER_H_ */
