/* SPDX-License-Identifier: Apache-2.0
 * npdf-jpeg.h — owned baseline + progressive JPEG decoder (see npdf-jpeg.c).
 */
#ifndef NPDF_JPEG_H_
#define NPDF_JPEG_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decode a JPEG to interleaved 8-bit pixels: 1 channel (grayscale) or 3
 * (RGB) or 4 (CMYK/YCCK: the inks as they are stored, which a PDF file may
 * invert with /Decode). `reduction` 2, 4 or 8 decodes
 * baseline images at 1/2, 1/4 or 1/8 size in the DCT domain (progressive
 * images decode at full size); anything else means 1. The result is
 * malloc'd; width/height/channels report its geometry. NULL on failure. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    npdf_jpeg_decode(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                     size_t *out_size, int *width, int *height, int *channels);

/* Allocator-aware variant. With NULL allocator this behaves like
 * npdf_jpeg_decode (libc). With a custom allocator, the returned pixel buffer
 * is owned by that allocator and must be released with its free hook. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    npdf_jpeg_decode_alloc(const npdf_codec_allocator *_Nullable allocator,
                           const uint8_t *__counted_by(size) data, size_t size, int reduction,
                           size_t *out_size, int *width, int *height, int *channels);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_JPEG_H_ */
