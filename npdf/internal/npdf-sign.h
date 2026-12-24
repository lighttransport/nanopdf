/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign.h — PDF digital signatures (ISO 32000-1 12.8) in two steps, so
 * the core needs no crypto and no callbacks:
 *
 *   1. npdf_writer_prepare_signature appends an incremental update with a
 *      signature field, its widget, and a /Sig dictionary whose /ByteRange
 *      is filled in and whose /Contents is a zeroed placeholder. It returns
 *      the PDF bytes and the byte range to digest.
 *   2. The caller builds a detached CMS SignedData (adbe.pkcs7.detached)
 *      over bytes [r0, r0+r1) and [r2, r2+r3) of that PDF, e.g. with
 *      ncrypto's nc_cms_build_signed_data, and calls npdf_signature_embed.
 *
 * npdf-sign-pkcs12.h does both with a certificate file.
 */
#ifndef NPDF_INTERNAL_SIGN_H_
#define NPDF_INTERNAL_SIGN_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-changes.h"
#include "npdf-safec.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Largest accepted CMS placeholder, in bytes (the hex string is twice it). */
#define NPDF_SIGN_MAX_CONTENTS (256u * 1024u)

/* What to sign with and where to show it. Unused entries stay 0 or NULL. */
typedef struct {
  /* A new field, or an empty signature field of the form (its place on the page
   * is then used instead of page_index and rect). */
  const char *_Nullable _Unchecked __null_terminated field_name;
  uint32_t page_index;
  /* x0, y0, x1, y1 on the page; empty = invisible. In the page's own coordinates,
   * see npdf_document_page_view; the text is upright on a rotated page. */
  double rect[4];
  /* Font from npdf_writer_add_unicode_font for the visible text. 0 =
   * Helvetica, not embedded, which only has Latin-1 characters. */
  int font;
  /* Lines to show instead of the signer, date, reason and location. */
  const char *_Nullable _Unchecked __null_terminated text;
  const char *_Nullable _Unchecked __null_terminated reason;
  const char *_Nullable _Unchecked __null_terminated location;
  const char *_Nullable _Unchecked __null_terminated signer_name;
  const char *_Nullable _Unchecked __null_terminated signing_time; /* "D:YYYYMMDDHHmmSSZ" */
  size_t contents_capacity; /* CMS size to reserve, e.g. 8192 */
  /* Further room for a timestamp in the signature, e.g. 16384; it can be added after
   * signing, see npdf_signature_timestamp_request. */
  size_t timestamp_capacity;
  /* Certify the document: which changes stay allowed. Only the first signature of a
   * document can do this. */
  npdf_certification certify;
  int timestamp; /* room for a timestamp instead, see npdf_writer_prepare_timestamp */
} npdf_signature_options;

/* Prepare a signature. On success, *out holds the PDF (caller frees) and
 * byte_range the four /ByteRange numbers. Fails if the field exists and is
 * signed already or not a signature field, if the document was certified with
 * NPDF_CERTIFY_NO_CHANGES, or if it is to be certified and has a signature. Returns 1 on success. */
int npdf_writer_prepare_signature_ex(npdf_writer *w, const npdf_signature_options *options,
                                     uint8_t *_Owned _Nullable *out, size_t *out_size,
                                     size_t byte_range[4]);

/* The same for an invisible signature in field `field_name` on page
 * `page_index`. `reason`, `location`, `signer_name` and
 * `signing_time` ("D:YYYYMMDDHHmmSSZ"; omitted when NULL) are optional.
 * `contents_capacity` is the CMS size to reserve (e.g. 8192). On success,
 * *out holds the PDF (caller frees) and byte_range the four /ByteRange
 * numbers. Returns 1 on success. */
int npdf_writer_prepare_signature(
    npdf_writer *w, const char *__null_terminated _Noescape field_name, uint32_t page_index,
    const char *_Nullable __null_terminated _Noescape reason,
    const char *_Nullable __null_terminated _Noescape location,
    const char *_Nullable __null_terminated _Noescape signer_name,
    const char *_Nullable __null_terminated _Noescape signing_time, size_t contents_capacity,
    uint8_t *_Owned _Nullable *out, size_t *out_size, size_t byte_range[4]);

/* Prepare for a timestamp of the whole document as it is now, in a new invisible field;
 * see npdf-timestamp.h for the rest. `contents_capacity` 0 reserves 16 KiB, enough for
 * most authorities. *out and byte_range are as above. Returns 1 on success. */
int npdf_writer_prepare_timestamp(npdf_writer *w, size_t contents_capacity,
                                  uint8_t *_Owned _Nullable *out, size_t *out_size,
                                  size_t byte_range[4]);

/* Write `cms` as hex into the /Contents placeholder of a prepared PDF (in
 * place). Fails when it does not fit or byte_range does not describe a
 * placeholder in `pdf`. Returns 1 on success. */
int npdf_signature_embed(uint8_t *__counted_by(size) pdf, size_t size,
                         const size_t byte_range[4], const uint8_t *__counted_by(cms_len) cms,
                         size_t cms_len);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_SIGN_H_ */
