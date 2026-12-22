/* SPDX-License-Identifier: Apache-2.0
 * npdf-jpx-api.h — Safe-C-annotated entry point of the JPX (JPEG 2000)
 * decoder.
 *
 * Safe-C callers include only this header; the full codec (npdf-jpx.h/.c) is
 * compiled with the host compiler until it is ported.
 */
#ifndef NPDF_JPX_API_H_
#define NPDF_JPX_API_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

/* Defined in a host-compiled TU: declare as legacy so checked callers do not
 * reference Safe-C cross-TU type-tag symbols (see npdf-ncrypto-legacy.h). */
#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Decode a PDF JPXDecode stream (JP2 file or raw J2K codestream) to 8-bit
 * interleaved samples, width * height * channels bytes, with the DC level
 * shift applied and any multi-component transform undone. *out_size and the
 * optional geometry outputs are set on success. Returns NULL on failure.
 * Caller frees. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jpx_decode_pdf(const uint8_t *__counted_by(size) data, size_t size,
                    size_t *out_size, int *_Nullable out_width,
                    int *_Nullable out_height, int *_Nullable out_channels);

#ifdef __cplusplus
}
#endif
#endif /* NPDF_JPX_API_H_ */
