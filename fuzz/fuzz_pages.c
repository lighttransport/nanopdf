/* SPDX-License-Identifier: Apache-2.0
 * fuzz_pages.c - libFuzzer harness for copying pages into a new file, which must be
 * sound, have the pages asked for, and be good for copying again. Also draws the form
 * fields of the input that have no picture.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-pages.h"
#include "npdf-writer.h"

#define MOST 24

__unsafe static int copy(const uint8_t *__counted_by(size) data, size_t size, int again,
                         uint8_t *_Owned _Nullable *out, size_t *n) {
  npdf_document_out d = {0};
  if (!npdf_document_open(data, size, &d) || !d.doc) {
    if (again) abort();
    return 0;
  }
  if (again && npdf_document_is_repaired(d.doc)) abort();
  uint32_t pages = npdf_document_page_count(d.doc);
  if (again && pages != (uint32_t)again) abort();
  npdf_page_pick picks[MOST] = {0};
  size_t count = 0;
  /* some or all pages, backwards for some inputs, and the first one again */
  uint32_t step = size % 3 == 0 && !again ? 2 : 1;
  for (uint32_t i = 0; i < pages && count < MOST - 1; i += step, ++count) {
    picks[count].doc = d.doc;
    picks[count].page = size & 1 ? pages - 1 - i : i;
    picks[count].turn = size % 5 == 0 ? 90 : 0;
  }
  if (count && size % 7 < 3) {
    picks[count].doc = d.doc;
    picks[count].page = picks[0].page;
    picks[count].cropped = 1;
    picks[count].crop[2] = picks[count].crop[3] = 100;
    ++count;
  }
  int ok = count && npdf_copy_pages(picks, count, NULL, out, n, NULL);
  npdf_document_close(d.doc);
  return ok ? (int)count : 0;
}

static void draw(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) return;
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t n = 0;
  uint32_t drawn = 0;
  if (npdf_writer_load_existing(w, data, size) && npdf_writer_draw_fields(w, &drawn) && drawn)
    npdf_writer_write_incremental(w, &out, &n);
  npdf_writer_destroy(w);
  if (out) free(_Take(out));
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
__unsafe int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  uint8_t *__single _Owned _Nullable once = NULL;
  uint8_t *__single _Owned _Nullable twice = NULL;
  size_t n = 0, m = 0;
  int count = copy(data, size, 0, &once, &n);
  if (count) copy(npdf_bytes_view(once, n), n, count, &twice, &m);
  draw(data, size);
  free(once);
  free(twice);
  return 0;
}
