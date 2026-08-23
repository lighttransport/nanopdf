/* SPDX-License-Identifier: Apache-2.0
 * npdf-dct.h — Pure C11 DCTDecode (JPEG) decoder via stb_image
 */
#ifndef NANOPDF_DCT_H_
#define NANOPDF_DCT_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decode a JPEG (DCTDecode) stream into raw pixels (RGB or grayscale,
 * matching the JPEG's natural channel count). `out` is malloc'd (free() it).
 * `width`/`height`/`channels` are optional outputs. Returns 1 on success. */
int npdf_dct_decode(const uint8_t *data, size_t size, uint8_t **out,
                    size_t *out_size, int *width, int *height, int *channels);

/* Decode using JPEG's DCT-domain power-of-two reduction. `reduction` accepts
 * 1, 2, 4, or 8. Reduced decoding avoids allocating full-resolution component
 * planes for images that will immediately be downsampled by the renderer. */
int npdf_dct_decode_reduced(const uint8_t *data, size_t size, int reduction,
                            uint8_t **out, size_t *out_size, int *width,
                            int *height, int *channels);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_DCT_H_ */
