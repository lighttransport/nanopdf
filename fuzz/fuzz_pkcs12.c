/* SPDX-License-Identifier: Apache-2.0
 * Certificate files: read, and signed with, as in npdf_writer_sign_pkcs12. The first byte
 * chooses the password. */
#include <stdint.h>

#include "ncrypto/nc_pkcs12_sign.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  static uint8_t out[32768];
  static const uint8_t content[1] = {0};
  char cn[256];
  if (size < 1 || size > 65536) return 0;
  nc_pkcs12_sign(data + 1, size - 1, data[0] & 1 ? "" : "test", content, 0, "261224120000Z", out,
                 sizeof(out), cn, sizeof(cn));
  return 0;
}
