/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-text.h"

static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *file = fopen(path, "rb");
  long length;
  if (!file) return 0;
  if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
      fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return 0;
  }
  uint8_t *data = (uint8_t *)malloc(length > 0 ? (size_t)length : 1u);
  if (!data) {
    fclose(file);
    return 0;
  }
  if (fread(data, 1, (size_t)length, file) != (size_t)length) {
    free(data);
    fclose(file);
    return 0;
  }
  fclose(file);
  free(_Take(*out));
  *out = data;
  *out_size = (size_t)length;
  return 1;
}

__unsafe static void count_runs(npdf_text_run *runs, uint32_t count,
                                uint32_t *vertical, uint32_t *horizontal) {
  npdf_text_run *__bidi_indexable rv = NPDF_VIEW(
      npdf_text_run *, runs, count ? count : 1);
  for (uint32_t i = 0; i < count; ++i) {
    if (rv[i].writing_mode == NPDF_TEXT_WRITING_VERTICAL) {
      ++*vertical;
    } else {
      ++*horizontal;
    }
  }
}

__unsafe static void destroy_runs(npdf_text_run *_Owned _Nullable runs,
                                  uint32_t count) {
  if (runs) {
    npdf_text_run *__bidi_indexable rv = NPDF_VIEW(
        npdf_text_run *, runs, count ? count : 1);
    for (uint32_t i = 0; i < count; ++i) {
      npdf_text_run_destroy(&rv[i]);
    }
  }
  free(runs);
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1]
      : "tests/fixtures/visual/synthetic_text_search_selection.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  npdf_document_out _doc_out = {0};
  npdf_document *_Owned _Nullable doc = NULL;
  npdf_value page;
  npdf_text_run *__single _Owned _Nullable runs = NULL;
  uint32_t count = 0;
  uint32_t vertical_count = 0;
  uint32_t horizontal_count = 0;
  uint32_t i;
  int ok = 0;

  npdf_value_init(&page);
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "failed to extract C11 text runs from %s\n", path);
    goto cleanup;
  }
  if (!data) {
    fprintf(stderr, "failed to extract C11 text runs from %s\n", path);
    goto cleanup;
  }
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(data, size), size, &_doc_out);
  doc = _Take(_doc_out.doc);
  if (!opened || !doc) {
    fprintf(stderr, "failed to extract C11 text runs from %s\n", path);
    goto cleanup;
  }
  if (!npdf_document_get_page(doc, 0, &page) ||
      !npdf_page_extract_text_runs(doc, &page, &runs, &count)) {
    fprintf(stderr, "failed to extract C11 text runs from %s\n", path);
    goto cleanup;
  }
  if (runs) {
    count_runs(runs, count, &vertical_count, &horizontal_count);
    i = count;
  }
  if (vertical_count == 0 || horizontal_count == 0) {
    fprintf(stderr, "expected mixed writing modes, got horizontal=%u vertical=%u\n",
            horizontal_count, vertical_count);
    goto cleanup;
  }
  printf("C11 text runs: horizontal=%u vertical=%u\n",
         horizontal_count, vertical_count);
  ok = 1;

cleanup:
  if (runs) {
    destroy_runs(_Take(runs), count);
  } else {
    free(_Take(runs));
  }
  npdf_value_destroy(&page);
  if (doc) {
    npdf_document *_Owned _Nullable closable = _Take(doc);
    if (closable) {
      npdf_document_close(closable);
    }
  }
  free(_Take(data));
  return ok ? 0 : 1;
}
