/* SPDX-License-Identifier: BSD-3-Clause AND Apache-2.0
 * npdf-ccitt.h — Pure C11 CCITT Fax (Group 3/4) decoder
 *
 * Ported from src/ccitt-decoder.hh (PDFium-derived, BSD-3-Clause, Foxit) and
 * used under the nanopdf Apache-2.0 umbrella. Decodes CCITTFaxDecode streams
 * into 1-bit packed scanlines (white=1, black=0, MSB-first), `pitch = ceil(
 * width/8)` bytes per row.
 */
#ifndef NANOPDF_CCITT_H_
#define NANOPDF_CCITT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* K < 0 = Group 4 (T.6), K == 0 = Group 3 1D (T.4), K > 0 = Group 3 2D. */
/* Returns a malloc'd 1-bpp bitmap (caller frees) of *out_size bytes, or NULL. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_ccitt_decode(const uint8_t *__counted_by(src_size) src_data, size_t src_size,
                  int width, int height, int k, int end_of_line,
                  int encoded_byte_align, int black_is_1, size_t *out_size);

/* Allocator-aware variant; the returned bitmap is owned by `allocator` when
 * non-NULL and must be released with its free hook. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_ccitt_decode_alloc(const npdf_codec_allocator *_Nullable allocator,
                        const uint8_t *__counted_by(src_size) src_data, size_t src_size,
                        int width, int height, int k, int end_of_line,
                        int encoded_byte_align, int black_is_1, size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_CCITT_H_ */
