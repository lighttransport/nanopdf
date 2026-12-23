/* SPDX-License-Identifier: Apache-2.0
 * npdf-dss.h — what a PDF holds for checking its signatures later: the Document
 * Security Store (ISO 32000-2 12.8.4.3).
 */
#ifndef NPDF_DSS_H_
#define NPDF_DSS_H_

#include "npdf-document.h"
#include "npdf-writer.h"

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

/* Append one certificate, OCSP response or revocation list (DER, not PEM), for example a
 * downloaded one. Returns 0 if it is something else, such as an OCSP response that only
 * reports an error, or out of memory. Its signature is not checked. A PKCS#7 bundle (.p7c)
 * is taken apart, and all its certificates and lists are added. */
int npdf_validation_data_add(npdf_validation_data *to, const uint8_t *__counted_by(size) der,
                             size_t size);

/* Store validation data in the /DSS of the loaded document, next to what is there; what
 * it has already is left out. Call npdf_writer_write_incremental then: signatures stay
 * valid, as the update comes after what they cover. `added`, if given, receives the number
 * of new entries. Returns 1 on success, also if there is nothing new. */
int npdf_writer_add_validation_data(npdf_writer *w, const uint8_t *__counted_by(size) data,
                                    size_t size, size_t *_Nullable added);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_DSS_H_ */
