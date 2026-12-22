/* SPDX-License-Identifier: Apache-2.0
 * npdf-jbig2-api.h — Safe-C-annotated entry point of the JBIG2 decoder.
 *
 * Safe-C callers include only this header; the full codec (npdf-jbig2.h/.c,
 * PDFium-derived) is compiled with the host compiler until it is ported.
 */
#ifndef NPDF_JBIG2_API_H_
#define NPDF_JBIG2_API_H_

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

/* Decode a PDF JBIG2Decode stream (embedded/PDF-profile, one page) plus the
 * optional /JBIG2Globals segment stream. Returns a malloc'd 1-bpp packed
 * bitmap in PDF image polarity (0 = black, 1 = white; JBIG2's native 1 = black
 * is inverted), rows padded to whole bytes. *out_size, *out_width and
 * *out_height are set on success. Returns NULL on failure. Caller frees. */
uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jbig2_decode_pdf(const uint8_t *__counted_by(size) data, size_t size,
                      const uint8_t *_Nullable _Unchecked globals,
                      size_t globals_size, size_t *out_size,
                      uint32_t *_Nullable out_width,
                      uint32_t *_Nullable out_height);

#ifdef __cplusplus
}
#endif
#endif /* NPDF_JBIG2_API_H_ */
