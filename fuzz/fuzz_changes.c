/* SPDX-License-Identifier: Apache-2.0
 * What was changed after signing: the file up to some %%EOF, compared to all of it. */
#include <stdint.h>
#include <string.h>

#include "npdf-changes.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size < 16) return 0;
  /* Each place where a revision can end. */
  int tried = 0;
  for (size_t i = 5; i <= size && tried < 4; ++i) {
    if (memcmp(data + i - 5, "%%EOF", 5) != 0) continue;
    ++tried;
    const size_t range[4] = {0, 4, 8, i - 8};
    if (i < 8) continue;
    npdf_signature_changes r;
    npdf_signature_check_changes(data, size, "", range, &r);
  }
  return 0;
}
