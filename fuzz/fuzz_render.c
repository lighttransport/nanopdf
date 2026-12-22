/* SPDX-License-Identifier: Apache-2.0
 * fuzz_render.c — libFuzzer harness: rasterize page 0 at a small scale
 * (content interpreter, paths, clipping, fonts, images, shadings).
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-render.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_document_out opened = {0};
  int ok = npdf_document_open(data, size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return 0;
  if (!ok) {
    npdf_document_close(doc);
    return 0;
  }
  npdf_value page;
  npdf_value_init(&page);
  if (npdf_document_page_count(doc) > 0 && npdf_document_get_page(doc, 0, &page)) {
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t w = 0, h = 0;
    size_t px_size = 0;
    /* 0.1 px/pt keeps even A0-sized pages small; huge MediaBoxes are the
     * renderer's job to bound. */
    npdf_page_render(doc, &page, 0.1, &px, &w, &h, &px_size);
    free(_Take(px));
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  return 0;
}
