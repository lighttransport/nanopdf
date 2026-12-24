/* SPDX-License-Identifier: Apache-2.0
 * fuzz_marks.c - libFuzzer harness for adding marks to a page: the updated file must be
 * sound, and the page must have the marks. The last bytes choose places and texts.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-object.h"
#include "npdf-render.h"
#include "npdf-text-util.h"

__unsafe static size_t annotations(npdf_document *doc) {
  npdf_value page, list;
  npdf_value_init(&page);
  npdf_value_init(&list);
  size_t n = 0;
  const npdf_value *a = npdf_document_get_page(doc, 0, &page)
                            ? npdf_value_dict_get_const(&page, "Annots") : NULL;
  if (a && npdf_resolve_copy(doc, a, &list) && list.kind == NPDF_VALUE_ARRAY)
    n = npdf_value_array_length(&list);
  npdf_value_destroy(&list);
  npdf_value_destroy(&page);
  return n;
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
__unsafe int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  enum { TAIL = 64, KINDS = NPDF_MARK_LINK + 1 };
  if (size < TAIL) return 0;
  uint8_t tail[TAIL + 1] = {0};
  memcpy(tail, data + size - TAIL, TAIL);
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t n = 0, missing = 0;
  npdf_writer *w = npdf_writer_create();
  if (!w) return 0;
  double points[8];
  for (int i = 0; i < 8; ++i) points[i] = (tail[i] * 256 + tail[i + 8]) / 64.0 - 100;
  npdf_mark marks[KINDS] = {0};
  for (int k = 0; k < KINDS; ++k) {
    npdf_mark *m = &marks[k];
    m->kind = (npdf_mark_kind)k;
    for (int i = 0; i < 4; ++i) m->rect[i] = points[(i + k) % 8];
    if (k >= NPDF_MARK_LINE && k <= NPDF_MARK_STRIKEOUT) {
      const size_t count = k <= NPDF_MARK_ARROW ? 2 : 4;
      m->point_count = count;
      m->points = NPDF_VIEW(const double *, points, 2 * count);
    }
    m->color[k % 3] = tail[16] / 100.0;
    m->filled = tail[17] & 1;
    m->width = tail[18] / 8.0;
    m->dash[0] = tail[19] / 16.0;
    m->dash[1] = tail[20] / 16.0;
    m->opacity = tail[21] / 200.0;
    m->font_size = tail[22];
    m->text = __unsafe_forge_null_terminated(const char *, (const char *)tail + 24);
    if (k == NPDF_MARK_IMAGE) {
      m->image_width = 2;
      m->image_height = 3;
      m->image_size = 24;
      m->image = NPDF_VIEW(const uint8_t *, tail, 24);
    }
  }
  const int loaded = npdf_writer_load_existing(w, data, size);
  if (loaded && npdf_writer_add_marks(w, NPDF_VIEW(const npdf_mark *, marks, KINDS), KINDS, &missing)) {
    if (!npdf_writer_write_incremental(w, &out, &n)) abort();
    npdf_document_out d = {0};
    if (!npdf_document_open(npdf_bytes_view(out, n), n, &d) || !d.doc) abort();
    if (annotations(d.doc) < KINDS) abort();
    npdf_value page;
    npdf_value_init(&page);
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t pw = 0, ph = 0;
    size_t pn = 0;
    npdf_page_view v = {0};
    if (npdf_document_page_view(d.doc, 0, &v) && v.width < 2000 && v.height < 2000 &&
        npdf_document_get_page(d.doc, 0, &page))
      npdf_page_render(d.doc, &page, 0.25, &px, &pw, &ph, &pn);
    free(px);
    npdf_value_destroy(&page);
    npdf_document_close(d.doc);
  }
  free(out);
  npdf_writer_destroy(w);
  return 0;
}
