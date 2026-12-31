/* SPDX-License-Identifier: Apache-2.0
 * Certificate files: read, and signed with, as in npdf_writer_sign_pkcs12. The first byte
 * chooses the password. */
#include <stdint.h>
#include <string.h>

#include "ncrypto/nc_pkcs12_sign.h"
#include "nc_rsa_legacy.h"
#include "npdf-safec.h"

/* nc_pkcs12_sign is host-compiled; state its bounds in one place. */
__unsafe static size_t sign_p12(const uint8_t *__counted_by(p12_size) p12, size_t p12_size,
                                const char *__null_terminated _Noescape password,
                                const uint8_t *__counted_by(size) content, size_t size,
                                uint8_t *__counted_by(cap) out, size_t cap,
                                char *__counted_by(256) cn) {
  return nc_pkcs12_sign(p12, p12_size, password, content, size,
                        "261224120000Z", out, cap, cn, 256);
}

__unsafe static int parse_pem_key(const char *__null_terminated _Noescape pem,
                                  const char *__null_terminated _Noescape password) {
  nc_rsa_privkey key = {0};
  return nc_rsa_parse_privkey_pem(&key, pem, password);
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  static _Thread_local uint8_t out[32768];
  static const uint8_t content[1] = {0};
  char cn[256];
  if (size < 1 || size > 65536) return 0;
  if (data[0] & 0x40) {
    char pem[65537];
    size_t n = size - 1;
    memcpy(pem, data + 1, n);
    pem[n] = '\0';
    parse_pem_key(pem, (data[0] & 1) ? "" : "test");
    return 0;
  }
  sign_p12(data + 1, size - 1, data[0] & 1 ? "" : "test", content, 0, out, sizeof(out), cn);
  return 0;
}
