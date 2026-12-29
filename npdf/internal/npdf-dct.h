/* SPDX-License-Identifier: Apache-2.0
 * npdf-dct.h — Pure C11 DCTDecode (JPEG) decoder (npdf-jpeg.c)
 */
#ifndef NANOPDF_DCT_H_
#define NANOPDF_DCT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decode a JPEG (DCTDecode) stream into raw pixels (RGB or grayscale,
 * matching the JPEG's natural channel count). `out` is malloc'd (free() it).
 * `width`/`height`/`channels` are optional outputs. Returns 1 on success. */
int npdf_dct_decode(const uint8_t *__counted_by(size) data, size_t size, uint8_t *_Owned _Nullable *out,
                    size_t *out_size, int *width, int *height, int *channels);

/* Decode using JPEG's DCT-domain power-of-two reduction. `reduction` accepts
 * 1, 2, 4, or 8. Reduced decoding avoids allocating full-resolution component
 * planes for images that will immediately be downsampled by the renderer. */
int npdf_dct_decode_reduced(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                            uint8_t *_Owned _Nullable *out, size_t *out_size, int *width,
                            int *height, int *channels);
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_dct_decode_reduced_counted(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                                size_t *out_size, int *width, int *height,
                                int *channels);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_DCT_H_ */
