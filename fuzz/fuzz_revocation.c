/* SPDX-License-Identifier: Apache-2.0
 * fuzz_revocation.c - libFuzzer harness for revocation lists and OCSP responses: the
 * input is an authority's certificate, one that it issued, and then what is said about it.
 */
#include <stdint.h>

#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_revocation.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  nc_x509_cert issuer, cert;
  nc_revocation_info info;
  nc_der_reader r;
  const uint8_t* second;
  int budget = 8;
  nc_der_reader_init(&r, data, size);
  nc_der_read(&r, NULL, NULL);
  if (!r.ok || nc_x509_parse(&issuer, data, (size_t)(r.p - data)) != 0) return 0;
  second = r.p;
  nc_der_read(&r, NULL, NULL);
  if (!r.ok || nc_x509_parse(&cert, second, (size_t)(r.p - second)) != 0) return 0;
  nc_check_revocation(&cert, &issuer, r.p, (size_t)(r.end - r.p), INT64_C(1861920000), &budget,
                      &info);
  return 0;
}
