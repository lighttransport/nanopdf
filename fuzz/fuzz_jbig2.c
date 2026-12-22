/* SPDX-License-Identifier: Apache-2.0
 * fuzz_jbig2.c — libFuzzer harness for the JBIG2 decoder (embedded/PDF
 * profile). Input layout: [u16 BE globals_len][globals][page stream].
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-jbig2-api.h"

__unsafe static void fuzz_jbig2_once(const uint8_t *__counted_by(size) data,
                                     size_t size) {
  size_t glen = ((size_t)data[0] << 8) | data[1];
  if (glen > size - 2) glen = size - 2;
  const uint8_t *_Unchecked base = data;
  const uint8_t *_Unchecked globals = base + 2;
  const uint8_t *__bidi_indexable page =
      NPDF_VIEW(const uint8_t *, base + 2 + glen, size - 2 - glen);
  size_t page_size = size - 2 - glen;
  if (page_size == 0) return;
  size_t out_size = 0;
  uint32_t w = 0, h = 0;
  uint8_t *_Owned _Nullable bits = npdf_jbig2_decode_pdf(
      page, page_size, glen ? globals : NULL, glen, &out_size, &w, &h);
  free(bits);
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size < 3) return 0;
  fuzz_jbig2_once(data, size);
  return 0;
}
