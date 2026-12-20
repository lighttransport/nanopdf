/* SPDX-License-Identifier: Apache-2.0
 * npdf-image.h — Pure C11 image XObject extraction
 *
 * Resolves image XObjects from a page's resources, decodes their streams
 * through the filter chain (Flate/DCT/CCITT/...), applies the /Decode array
 * and converts common color spaces (DeviceGray/DeviceRGB/DeviceCMYK/Indexed)
 * to 8-bit RGB pixels.
 */
#ifndef NANOPDF_IMAGE_H_
#define NANOPDF_IMAGE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-document.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t width;
  uint32_t height;
  int bits_per_component;
  char colorspace[32]; /* DeviceGray / DeviceRGB / DeviceCMYK / Indexed */
  uint8_t *_Nullable _Owned __counted_by(pixel_size) pixels; /* owned: 8-bit RGB */
  size_t pixel_size;
} npdf_image;

__unsafe void npdf_image_destroy(npdf_image *_Empties img);

/* Collect all image XObjects reachable from the page (including inside Form
 * XObjects), decoding each to 8-bit RGB. `out` receives a malloc'd array of
 * npdf_image (caller destroys each and frees the array); `count` receives the
 * number collected. Returns 1 on success. */
int npdf_page_collect_images(npdf_document *doc, const npdf_value *page_dict,
                             npdf_image *_Owned _Nullable *out, uint32_t *count);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_IMAGE_H_ */
