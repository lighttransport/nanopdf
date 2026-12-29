/* SPDX-License-Identifier: Apache-2.0
 * npdf-flate.h — FlateDecode (zlib) decompression glue (miniz)
 */
#ifndef NANOPDF_FLATE_H_
#define NANOPDF_FLATE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_flate_context npdf_flate_context;

typedef struct {
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
  size_t size;
} npdf_flate_out;

/* Reusable decoder state. A context is single-threaded and may be NULL; the
 * inflate function then creates temporary state for compatibility. */
npdf_flate_context *_Nullable _Owned npdf_flate_context_create(void);
void npdf_flate_context_destroy(npdf_flate_context *_Nullable _Owned context);

int npdf_flate_inflate_with_context(npdf_flate_context *_Nullable context,
                                    const uint8_t *__counted_by(size) data, size_t size,
                                    npdf_flate_out *out);
int npdf_flate_inflate_with_context_hint(npdf_flate_context *_Nullable context,
                                         const uint8_t *__counted_by(size) data, size_t size,
                                         size_t expected_output_size,
                                         npdf_flate_out *out);

/**
 * Decompress zlib (FlateDecode) data using miniz.
 *
 * @param data     Compressed input (must not be NULL).
 * @param size     Size of the input.
 * @param out      Receives malloc'd buffer + size (caller frees out->data). Zeroed on failure.
 * @return 1 on success, 0 on failure.
 */
int npdf_flate_inflate(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_flate_out *out);

/* Compress to zlib (FlateDecode) data. `level` is 1 (fast) to 9 (small); the
 * first form uses 6. Returns 1 on success. */
#if defined(NPDF_USE_SYSTEM_ZLIB)
#define NPDF_FLATE_SMALLEST 9
#else
#define NPDF_FLATE_SMALLEST 10 /* miniz has one more */
#endif
int npdf_flate_deflate_level(const uint8_t *__counted_by(size) data, size_t size, int level,
                             npdf_flate_out *out);
int npdf_flate_deflate(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_flate_out *out);

/* Store each row as differences to its neighbors, the way PNG does and
 * /Predictor 15 undoes: photos and gradients compress better. `step` is the
 * bytes per pixel, at least 1. */
int npdf_png_filter(const uint8_t *__counted_by(row * rows) pixels, size_t row, size_t rows,
                    size_t step, npdf_flate_out *out);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_FLATE_H_ */
