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

void npdf_image_destroy(npdf_image *_Empties img);

void npdf_images_destroy(npdf_image *_Owned _Nullable images,
                         uint32_t count);

/* Decode inline images and image XObjects in drawing order, including
 * nested forms. Returns NULL for no images. Release the returned array
 * with npdf_images_destroy(images, count). */
npdf_image *_Owned _Nullable npdf_page_collect_images(npdf_document *doc,
                                                      const npdf_value *page_dict,
                                                      uint32_t *count);

/* Source compatibility for the former four-argument call. A valid page
 * with no images succeeds and returns NULL and count zero. */
int npdf_page_collect_images_into(npdf_document *doc, const npdf_value *page_dict,
                                  npdf_image *_Owned _Nullable *out, uint32_t *count);
#define NPDF_IMAGE_CALL(_1, _2, _3, _4, FN, ...) FN
#define npdf_page_collect_images(...) \
  NPDF_IMAGE_CALL(__VA_ARGS__, npdf_page_collect_images_into, \
                  npdf_page_collect_images, unused)(__VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_IMAGE_H_ */
