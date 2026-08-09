/* SPDX-License-Identifier: Apache-2.0
 * npdf-text.h — Pure C11 PDF text extraction
 *
 * Extracts Unicode text from page content streams. Supports the common text
 * operators (BT/ET, Tf, Td/TD/Tm, Tj/TJ/'/"), the ToUnicode CMap path, the
 * WinAnsi / Standard encodings with /Differences, and an identity fallback.
 */
#ifndef NANOPDF_TEXT_H_
#define NANOPDF_TEXT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Extract the text of a page into a malloc'd UTF-8 string.
 * `page_dict` is the resolved /Type /Page dictionary. Returns 1 on success
 * (the string may be empty). On failure returns 0. */
int npdf_page_extract_text(npdf_document *doc, const npdf_value *page_dict,
                           char **out_text, size_t *out_len);

/* Convenience: extract the text of page `index` (0-based) of the document.
 * Walks the page tree internally. Returns 1 on success. */
int npdf_document_extract_page_text(npdf_document *doc, uint32_t index,
                                    char **out_text, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_TEXT_H_ */
