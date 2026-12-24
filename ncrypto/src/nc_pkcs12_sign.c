/* SPDX-License-Identifier: Apache-2.0 */
#include "ncrypto/nc_pkcs12_sign.h"

#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_cms.h"
#include "ncrypto/nc_pkcs12.h"

/* memset that is not optimized away. */
static void wipe(void* p, size_t n) {
  volatile uint8_t* b = (volatile uint8_t*)p;
  while (n--) *b++ = 0;
}

static int build(nc_buf* cms, const uint8_t* content, size_t content_len,
                 const nc_pkcs12_bundle* b, const char* time_utc) {
  const uint8_t* const* chain = (const uint8_t* const*)(b->certs + 1);
  if (b->ec.valid)
    return nc_cms_build_signed_data_ec(cms, content, content_len, b->certs[0],
                                       b->cert_lens[0], chain, b->cert_lens + 1,
                                       b->cert_count - 1, &b->ec, time_utc, NULL, NULL);
  return nc_cms_build_signed_data(cms, content, content_len, b->certs[0], b->cert_lens[0],
                                  chain, b->cert_lens + 1, b->cert_count - 1, &b->key,
                                  time_utc, NULL, NULL);
}

size_t nc_pkcs12_sign(const uint8_t* p12, size_t p12_len, const char* password,
                      const uint8_t* content, size_t content_len,
                      const char* time_utc, uint8_t* out, size_t out_cap,
                      char* cn, size_t cn_cap) {
  nc_pkcs12_bundle* bundle;
  nc_cms_verify_info info;
  nc_buf cms;
  size_t len = 0;

  if (cn && cn_cap) cn[0] = '\0';
  bundle = (nc_pkcs12_bundle*)malloc(sizeof(*bundle));
  if (!bundle) return 0;
  nc_buf_init(&cms);
  if (nc_pkcs12_parse(bundle, p12, p12_len, password ? password : "") == 0 &&
      bundle->cert_count > 0 &&
      build(&cms, content, content_len, bundle, time_utc) == 0 &&
      !cms.err && cms.len <= out_cap &&
      nc_cms_verify_signed_data(&info, cms.data, cms.len, content,
                                content_len) == 0 &&
      info.signature_valid && info.digest_valid) {
    len = cms.len;
    memcpy(out, cms.data, len);
    if (cn && cn_cap) {
      size_t n = strlen(info.signer_cn);
      if (n >= cn_cap) n = cn_cap - 1;
      memcpy(cn, info.signer_cn, n);
      cn[n] = '\0';
    }
  }
  nc_buf_free(&cms);
  nc_pkcs12_bundle_free(bundle);
  wipe(bundle, sizeof(*bundle));
  free(bundle);
  return len;
}
