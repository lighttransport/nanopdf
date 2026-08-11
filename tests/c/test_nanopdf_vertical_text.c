/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-text.h"

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *file = fopen(path, "rb");
  long length;
  uint8_t *data;
  if (!file) return 0;
  if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
      fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return 0;
  }
  data = (uint8_t *)malloc(length > 0 ? (size_t)length : 1u);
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
  *out = data;
  *out_size = (size_t)length;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1]
      : "tests/fixtures/visual/synthetic_text_search_selection.pdf";
  uint8_t *data = NULL;
  size_t size = 0;
  npdf_document *doc = NULL;
  npdf_value page;
  npdf_text_run *runs = NULL;
  uint32_t count = 0;
  uint32_t vertical_count = 0;
  uint32_t horizontal_count = 0;
  uint32_t i;
  int ok = 0;

  npdf_value_init(&page);
  if (!read_file(path, &data, &size) ||
      !npdf_document_open(data, size, &doc) ||
      !npdf_document_get_page(doc, 0, &page) ||
      !npdf_page_extract_text_runs(doc, &page, &runs, &count)) {
    fprintf(stderr, "failed to extract C11 text runs from %s\n", path);
    goto cleanup;
  }
  for (i = 0; i < count; ++i) {
    if (runs[i].writing_mode == NPDF_TEXT_WRITING_VERTICAL) {
      ++vertical_count;
    } else {
      ++horizontal_count;
    }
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
  for (i = 0; i < count; ++i) npdf_text_run_destroy(&runs[i]);
  free(runs);
  npdf_value_destroy(&page);
  if (doc) npdf_document_close(doc);
  free(data);
  return ok ? 0 : 1;
}
