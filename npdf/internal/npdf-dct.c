/* SPDX-License-Identifier: Apache-2.0 AND MIT
 * npdf-dct — Pure C11 DCTDecode (JPEG) decoder via stb_image
 *
 * stb_image is MIT-licensed (public domain dedication by Sean Barrett).
 * Only the JPEG decoder is compiled in (STBI_ONLY_JPEG).
 */
#include "npdf-dct.h"

#include "npdf-safec.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_JPEG
#define STBI_JPEG_REDUCED
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "stb_image.h"

__unsafe static unsigned char *npdf_stbi_load_jpeg_reduced(const uint8_t *data,
                                                   int size, int reduction,
                                                   int *width, int *height,
                                                   int *channels) {
  stbi__context context;
  stbi__jpeg *jpeg = (stbi__jpeg *)stbi__malloc(sizeof(stbi__jpeg));
  if (!jpeg) return NULL;
  npdf_memset_bytes(jpeg, 0, sizeof(*jpeg));
  stbi__start_mem(&context, data, size);
  jpeg->s = &context;
  stbi__setup_jpeg(jpeg);
  stbi__jpeg_set_reduce(jpeg, reduction);
  unsigned char *result =
      load_jpeg_image(jpeg, width, height, channels, 0);
  STBI_FREE(jpeg);
  return result;
}

__unsafe uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_dct_decode_reduced_counted(const uint8_t *data, size_t size, int reduction,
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
  if (reduction != 2 && reduction != 4 && reduction != 8) reduction = 1;
  unsigned char *_Owned _Nullable pixels = reduction == 1
                              ? stbi_load_from_memory(data, (int)size, &w, &h,
                                                      &c, 0)
                              : npdf_stbi_load_jpeg_reduced(
                                    data, (int)size, reduction, &w, &h, &c);
  if (!pixels || w <= 0 || h <= 0 || c <= 0) {
    if (pixels) stbi_image_free(pixels);
    return NULL;
  }

  size_t decoded_size = 0;
  if (!npdf_size_mul3((size_t)w, (size_t)h, (size_t)c, &decoded_size) ||
      decoded_size == 0) {
    stbi_image_free(pixels);
    return NULL;
  }

  uint8_t *_Owned _Nullable copy = (uint8_t *)malloc(decoded_size);
  if (!copy) {
    stbi_image_free(pixels);
    return NULL;
  }
  npdf_memcpy_bytes(copy, pixels, decoded_size);
  stbi_image_free(pixels);

  *out_size = decoded_size;
  if (width) *width = w;
  if (height) *height = h;
  if (channels) *channels = c;
  return copy;
}

__unsafe int npdf_dct_decode_reduced(const uint8_t *data, size_t size, int reduction,
                            uint8_t *_Owned _Nullable *out, size_t *out_size, int *width,
                            int *height, int *channels) {
  *out = NULL;
  uint8_t *_Owned _Nullable p =
      npdf_dct_decode_reduced_counted(data, size, reduction, out_size, width,
                                      height, channels);
  if (!p) return 0;
  *out = p;
  return 1;
}

__unsafe int npdf_dct_decode(const uint8_t *data, size_t size, uint8_t *_Nullable _Unchecked *out,
                    size_t *out_size, int *width, int *height, int *channels) {
  return npdf_dct_decode_reduced(data, size, 1, out, out_size, width, height,
                                 channels);
}
