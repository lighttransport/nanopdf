/* SPDX-License-Identifier: Apache-2.0
 * fuzz_shrink.c - libFuzzer harness for making PDFs smaller. The result must be
 * a sound file, no larger unless the input is damaged, and keep its pages; going over
 * it again must work too.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-shrink.h"

__unsafe static uint32_t pages(const uint8_t *__counted_by(size) data, size_t size, int *repaired) {
  npdf_document_out d = {0};
  *repaired = 0;
  if (!npdf_document_open(data, size, &d) || !d.doc) return 0;
  uint32_t n = npdf_document_page_count(d.doc);
  *repaired = npdf_document_is_repaired(d.doc);
  npdf_document_close(d.doc);
  return n;
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
__unsafe int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_shrink_options opt = {0};
  opt.classic = size & 1;
  opt.image_dpi = size & 2 ? 20 : 0;
  opt.keep_streams = size % 5 == 0;
  opt.remove_encryption = size % 3 == 0;
  opt.allow_signed = size % 7 != 0;
  uint8_t *__single _Owned _Nullable once = NULL;
  uint8_t *__single _Owned _Nullable twice = NULL;
  size_t n = 0, m = 0;
  if (npdf_shrink(data, size, &opt, &once, &n, NULL)) {
    int damaged = 0, still = 0;
    const uint32_t count = pages(data, size, &damaged);
    if (pages(npdf_bytes_view(once, n), n, &still) != count || still) abort();
    if (n > size && !damaged && !opt.remove_encryption) abort();
    if (!npdf_shrink(npdf_bytes_view(once, n), n, &opt, &twice, &m, NULL)) abort();
  }
  free(once);
  free(twice);
  return 0;
}
