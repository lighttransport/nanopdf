/* SPDX-License-Identifier: Apache-2.0
 * npdf-timestamp.h — timestamps for a whole document (ISO 32000-2 12.8.5)
 *
 * They prove that the document existed at a time, with its signatures and the data stored
 * by npdf_writer_add_validation_data, so that these can still be checked when their
 * certificates have ended. Add another one before that of the last timestamp ends.
 *
 *   1. npdf_writer_prepare_timestamp (npdf-sign.h) makes the PDF with room for it.
 *   2. npdf_timestamp_request makes what the app sends to a timestamp authority, with
 *      HTTP POST as application/timestamp-query. Only a digest leaves the machine.
 *   3. npdf_timestamp_embed checks the answer and puts it into the PDF.
 *
 * In the library nanopdf-c-sign.
 */
#ifndef NPDF_TIMESTAMP_H_
#define NPDF_TIMESTAMP_H_

#include "npdf-sign.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Write the request to `out`; 128 bytes are enough. `nonce` should be a random number, so
 * that an old answer cannot be passed off as a new one; 0 sends none. Returns its size, 0
 * on failure. */
size_t npdf_timestamp_request(const uint8_t *__counted_by(size) pdf, size_t size,
                              const size_t byte_range[4], uint64_t nonce,
                              uint8_t *__counted_by(cap) out, size_t cap);

typedef enum {
  NPDF_TIMESTAMP_OK = 0,
  NPDF_TIMESTAMP_REFUSED,   /* the authority declined */
  NPDF_TIMESTAMP_BAD,       /* not a valid timestamp for this document and nonce */
  NPDF_TIMESTAMP_TOO_LARGE, /* prepare again with a larger contents_capacity */
  NPDF_TIMESTAMP_ERROR,     /* out of memory, or the PDF is not prepared */
} npdf_timestamp_status;

/* Put the authority's `response` into the prepared `pdf`, if it is good; otherwise the PDF
 * stays as it was. Whether the authority can be trusted is not checked: see
 * npdf_signature_check_trust. */
npdf_timestamp_status npdf_timestamp_embed(uint8_t *__counted_by(size) pdf, size_t size,
                                           const size_t byte_range[4],
                                           const uint8_t *__counted_by(response_size) response,
                                           size_t response_size, uint64_t nonce);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_TIMESTAMP_H_ */
