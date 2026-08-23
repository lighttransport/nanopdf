/* SPDX-License-Identifier: Apache-2.0
 * npdf-flate.h — FlateDecode (zlib) decompression glue (miniz)
 */
#ifndef NANOPDF_FLATE_H_
#define NANOPDF_FLATE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_flate_context npdf_flate_context;

/* Reusable decoder state. A context is single-threaded and may be NULL; the
 * inflate function then creates temporary state for compatibility. */
npdf_flate_context *npdf_flate_context_create(void);
void npdf_flate_context_destroy(npdf_flate_context *context);
int npdf_flate_inflate_with_context(npdf_flate_context *context,
                                    const uint8_t *data, size_t size,
                                    uint8_t **out, size_t *out_size);
int npdf_flate_inflate_with_context_hint(npdf_flate_context *context,
                                         const uint8_t *data, size_t size,
                                         size_t expected_output_size,
                                         uint8_t **out, size_t *out_size);

/**
 * Decompress zlib (FlateDecode) data using miniz.
 *
 * @param data     Compressed input (must not be NULL).
 * @param size     Size of the input.
 * @param out      Receives a malloc'd buffer with the decompressed bytes
 *                 (caller frees). Set to NULL on failure.
 * @param out_size Receives the number of decompressed bytes.
 * @return 1 on success, 0 on failure.
 */
int npdf_flate_inflate(const uint8_t *data, size_t size, uint8_t **out,
                       size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_FLATE_H_ */
