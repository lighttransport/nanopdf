/* SPDX-License-Identifier: Apache-2.0
 * npdf-dss.h — what a PDF holds for checking its signatures later: the Document
 * Security Store (ISO 32000-2 12.8.4.3).
 */
#ifndef NPDF_DSS_H_
#define NPDF_DSS_H_

#include "npdf-document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  size_t capacity;
  uint8_t *_Nullable _Owned __counted_by_or_null(capacity) data;
  size_t size;
} npdf_validation_data;

/* The certificates, OCSP responses and revocation lists of the /DSS, as DER elements
 * one after the other, for npdf_signature_check_trust. `out` must be zeroed; free its
 * data. Returns how many there are. Nothing about them has been checked. */
size_t npdf_document_validation_data(npdf_document *doc, npdf_validation_data *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_DSS_H_ */
