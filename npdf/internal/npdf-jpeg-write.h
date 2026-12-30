/* SPDX-License-Identifier: Apache-2.0
 * npdf-jpeg-write.h — baseline JPEG encoder
 */
#ifndef NPDF_JPEG_WRITE_H_
#define NPDF_JPEG_WRITE_H_

#include "npdf-flate.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Encode 8-bit gray (channels 1) or RGB (3) pixels, rows from the top without
 * padding. `quality` is 1 to 100; `half_color` stores color at half the
 * resolution, as photos usually do. Returns 1 on success; the caller frees
 * out->data. */
int npdf_jpeg_encode(const uint8_t *__counted_by(size) pixels, size_t size, int width, int height,
                     int channels, int quality, int half_color, npdf_flate_out *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_JPEG_WRITE_H_ */
