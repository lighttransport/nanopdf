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
 */
#ifndef NPDF_INTERNAL_SIGN_H_
#define NPDF_INTERNAL_SIGN_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Largest accepted CMS placeholder, in bytes (the hex string is twice it). */
#define NPDF_SIGN_MAX_CONTENTS (256u * 1024u)

/* Prepare a signature in field `field_name` (must not exist yet) on page
 * `page_index` (invisible widget). `reason`, `location`, `signer_name` and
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
