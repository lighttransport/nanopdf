/* SPDX-License-Identifier: Apache-2.0
 * fuzz_redact.c - libFuzzer harness for removing what is in an area of the first page: the
 * result must be sound and have as many pages, and a second time there must be no
 * character left to remove there.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-redact.h"

__unsafe static uint32_t pages_of(const uint8_t *__counted_by(size) data, size_t size, int check) {
  npdf_document_out d = {0};
  if (!npdf_document_open(data, size, &d) || !d.doc) {
    if (check) abort();
    return 0;
  }
  if (check && npdf_document_is_repaired(d.doc)) abort();
  uint32_t n = npdf_document_page_count(d.doc);
  npdf_document_close(d.doc);
  return n;
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
__unsafe int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  uint8_t *__single _Owned _Nullable once = NULL;
  uint8_t *__single _Owned _Nullable twice = NULL;
  size_t n = 0, m = 0;
  const uint32_t pages = pages_of(data, size, 0);
  npdf_redact_report r = {0};
  npdf_redact_area a[2] = {{0, {100, 100, 400, 500}, 1, {0, 0, 0}, 0},
                           {0, {20, 520, 300, 560}, 0, {0, 0, 0}, 0}};
  if (pages && npdf_redact(data, size, "", a, 2, size & 1, &once, &n, &r)) {
    if (pages_of(npdf_bytes_view(once, n), n, 1) != pages) abort();
    if (!r.refused) {
      /* A little less, as numbers are rounded. */
      for (int i = 0; i < 2; ++i) {
        a[i].rect[0] += 1;
        a[i].rect[1] += 1;
        a[i].rect[2] -= 1;
        a[i].rect[3] -= 1;
      }
      if (npdf_redact(npdf_bytes_view(once, n), n, "", a, 2, 0, &twice, &m, &r) &&
          (r.glyphs || r.annotations))
        abort();
    }
  }
  free(once);
  free(twice);
  return 0;
}
