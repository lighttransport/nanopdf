/* SPDX-License-Identifier: Apache-2.0
 * npdf-dct — DCTDecode (JPEG) entry points over the owned decoder in
 * npdf-jpeg.c (bounds-checked under Safe-C; replaced stb_image).
 */
#include "npdf-dct.h"

#include "npdf-safec.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-jpeg.h"
#include "npdf-safemath.h"

uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_dct_decode_reduced_counted(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                                size_t *out_size, int *width, int *height,
                                int *channels) {
  *out_size = 0;
  if (width) *width = 0;
  if (height) *height = 0;
  if (channels) *channels = 0;

  if (!data || size == 0 || size > 0x7FFFFFFF) {
    return NULL;
  }

  int w = 0, h = 0, c = 0;
  size_t decoded_size = 0;
  uint8_t *_Owned _Nullable copy =
      npdf_jpeg_decode(data, size, reduction, &decoded_size, &w, &h, &c);
  if (!copy) return NULL;

  *out_size = decoded_size;
  if (width) *width = w;
  if (height) *height = h;
  if (channels) *channels = c;
  return copy;
}

int npdf_dct_decode_reduced(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                            uint8_t *_Owned _Nullable *out, size_t *out_size, int *width,
                            int *height, int *channels) {
  free(_Take(*out));
  uint8_t *_Owned _Nullable p =
      npdf_dct_decode_reduced_counted(data, size, reduction, out_size, width,
                                      height, channels);
  if (!p) return 0;
  *out = p;
  return 1;
}

int npdf_dct_decode(const uint8_t *__counted_by(size) data, size_t size, uint8_t *_Owned _Nullable *out,
                    size_t *out_size, int *width, int *height, int *channels) {
  return npdf_dct_decode_reduced(data, size, 1, out, out_size, width, height,
                                 channels);
}
