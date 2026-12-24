/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign-pkcs12.h — sign a PDF with a certificate file (.p12, .pfx)
 *
 * In the library nanopdf-c-sign, so that nanopdf-c itself needs no RSA code.
 */
#ifndef NPDF_SIGN_PKCS12_H_
#define NPDF_SIGN_PKCS12_H_

#include "npdf-sign.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  NPDF_SIGN_OK = 0,
  /* Wrong password, no RSA, P-256 or P-384 key with its certificate, or an
   * unusual encryption: AES, 3DES and RC2 can be read. */
  NPDF_SIGN_BAD_CERTIFICATE_FILE,
  /* The options do not fit the document, see npdf_writer_prepare_signature_ex,
   * or signing_time is not in UTC. */
  NPDF_SIGN_BAD_OPTIONS,
} npdf_sign_status;

/* Sign the writer's loaded document (RSA or ECDSA). Options left empty get
 * defaults: the signer's name from the certificate, the current time, and
 * enough room for the signature. Neither the certificate's validity period nor
 * its issuer is checked. To add a trusted timestamp to the signature, set
 * timestamp_capacity and go on with npdf_signature_timestamp_request
 * (npdf-timestamp.h). On success *out holds the signed PDF; caller frees. */
npdf_sign_status npdf_writer_sign_pkcs12(npdf_writer *w, const npdf_signature_options *options,
                                         const uint8_t *__counted_by(p12_size) p12,
                                         size_t p12_size,
                                         const char *__null_terminated _Noescape password,
                                         uint8_t *_Owned _Nullable *out, size_t *out_size);

/* The signer's name in a certificate file, as UTF-8: what the signature will show. Tells
 * whether its visible text needs a font, see npdf_signature_options. */
npdf_sign_status npdf_pkcs12_signer_name(const uint8_t *__counted_by(p12_size) p12,
                                         size_t p12_size,
                                         const char *__null_terminated _Noescape password,
                                         char name[256]);

/* The /ByteRange of the signature that was added last to `pdf`: the one that covers it to
 * its end. Returns 0 if there is none. */
int npdf_signature_last_range(const uint8_t *__counted_by(size) pdf, size_t size,
                              size_t byte_range[4]);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_SIGN_PKCS12_H_ */
