/* SPDX-License-Identifier: Apache-2.0
 * fuzz_export.c — libFuzzer harness: page 0 as SVG and as a canvas script. The
 * size limit keeps pages that repeat a lot from filling the memory.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-export.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_document_out opened = {0};
  int ok = npdf_document_open(data, size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return 0;
  if (ok) {
    npdf_export_options options = {0};
    npdf_flate_out out = {0};
    options.max_size = (size_t)16 << 20;
    /* One of them, so that inputs run twice as fast. */
    options.format = size % 2 ? NPDF_EXPORT_CANVAS_JS : NPDF_EXPORT_SVG;
    npdf_export_page(doc, 0, &options, &out);
    free(_Take(out.data));
  }
  npdf_document_close(doc);
  return 0;
}
