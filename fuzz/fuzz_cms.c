/* SPDX-License-Identifier: Apache-2.0
 * fuzz_cms.c - libFuzzer harness for checking signatures: the input is the CMS
 * signature of a small file.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-sign-verify.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size > 65536) return 0;
  const size_t total = 2 * size + 6;
  uint8_t *__bidi_indexable file = (uint8_t *)malloc(total);
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  if (file && check) {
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
  }
  free(file);
  free(check);
  return 0;
}
