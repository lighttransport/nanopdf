/* SPDX-License-Identifier: Apache-2.0 AND MIT
 * npdf-dct — Pure C11 DCTDecode (JPEG) decoder via stb_image
 *
 * stb_image is MIT-licensed (public domain dedication by Sean Barrett).
 * Only the JPEG decoder is compiled in (STBI_ONLY_JPEG).
 */
#include "npdf-dct.h"

#include <stdlib.h>
#include <string.h>

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_JPEG
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "stb_image.h"

int npdf_dct_decode(const uint8_t *data, size_t size, uint8_t **out,
                    size_t *out_size, int *width, int *height, int *channels) {
  *out = NULL;
  *out_size = 0;
  if (width) *width = 0;
  if (height) *height = 0;
  if (channels) *channels = 0;

  if (!data || size == 0 || size > 0x7FFFFFFF) {
    return 0;
  }

  int w = 0, h = 0, c = 0;
  unsigned char *pixels = stbi_load_from_memory(data, (int)size, &w, &h, &c, 0);
  if (!pixels || w <= 0 || h <= 0 || c <= 0) {
    if (pixels) stbi_image_free(pixels);
    return 0;
  }

  size_t decoded_size = (size_t)w * (size_t)h * (size_t)c;
  uint8_t *out_buf = (uint8_t *)malloc(decoded_size > 0 ? decoded_size : 1);
  if (!out_buf) {
    stbi_image_free(pixels);
    return 0;
  }
  memcpy(out_buf, pixels, decoded_size);
  stbi_image_free(pixels);

  *out = out_buf;
  *out_size = decoded_size;
  if (width) *width = w;
  if (height) *height = h;
  if (channels) *channels = c;
  return 1;
}
