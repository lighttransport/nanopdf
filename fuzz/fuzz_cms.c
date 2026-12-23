/* SPDX-License-Identifier: Apache-2.0
 * fuzz_cms.c - libFuzzer harness for checking signatures: the input is the CMS
 * signature of a small file. Its certificates are not signed, so with a good
 * signature (seeds good-*) changes in them also reach the check for trust, where the
 * signer's certificate is the trusted one (in good-authority it issued itself), and the
 * input doubles as revocation data.
 */
#include <stdint.h>
#include <stdlib.h>

#include "ncrypto/nc_cms_verify.h"
#include "npdf-dss.h"
#include "npdf-sign-verify.h"
#include "npdf-timestamp.h"

/* Add something to the input as its timestamp, and to the result once more. */
__unsafe static void add_timestamp(const uint8_t *__counted_by(size) data, size_t size,
                                   uint8_t *__counted_by(cap) out, size_t cap) {
  static const uint8_t kToken[] = {0x30, 3, 2, 1, 1};
  const size_t n = nc_cms_add_timestamp(data, size, kToken, sizeof(kToken), out, cap);
  if (n && n <= cap && nc_cms_add_timestamp(out, n, kToken, sizeof(kToken), out, 0)) abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size > 65536) return 0;
  npdf_validation_data parts = {0}; /* the input as a download (seeds bundle*) */
  npdf_validation_data_add(&parts, data, size);
  free(_Take(parts.data));
  const size_t total = 2 * size + 6;
  uint8_t *__bidi_indexable file = (uint8_t *)malloc(total);
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  npdf_signature_trust *trust = (npdf_signature_trust *)malloc(sizeof(*trust));
  if (file && check && trust) {
    static const char kHex[] = "0123456789abcdef";
    file[0] = file[1] = 'a';
    file[2] = '<';
    for (size_t i = 0; i < size; ++i) {
      file[3 + 2 * i] = (uint8_t)kHex[data[i] >> 4];
      file[4 + 2 * i] = (uint8_t)kHex[data[i] & 15];
    }
    file[total - 3] = '>';
    file[total - 2] = file[total - 1] = 'b';
    const size_t range[4] = {0, 2, total - 2, 2};
    npdf_signature_verify(file, total, range, check);
    npdf_signature_check_trust(file, total, range, NULL, 0, check->certificate,
                               check->certificate_size, data, size, INT64_C(1900000000), trust);
    npdf_signature_fetch fetches[4];
    npdf_signature_fetches(file, total, range, NULL, 0, check->certificate,
                           check->certificate_size, data, size, INT64_C(1900000000), fetches, 4);
    /* The input as the answer of a timestamp authority (seed timestamp-response). */
    for (size_t i = 3; i < total - 3; ++i) file[i] = '0';
    if (npdf_timestamp_embed(file, total, range, data, size, 5) != NPDF_TIMESTAMP_OK)
      npdf_timestamp_embed(file, total, range, data, size, 0);
  }
  if (file) add_timestamp(data, size, file, total);
  free(file);
  free(check);
  free(trust);
  return 0;
}
