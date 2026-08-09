/* SPDX-License-Identifier: Apache-2.0
 * npdf-extract-text.c — extract text from a PDF with the pure-C11 core.
 *
 * Usage: npdf-extract-text <file.pdf> [page ...]
 * With no page arguments all pages are printed (separated by a page marker).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-text.h"

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return 0; }
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <file.pdf> [page ...]\n", argv[0]);
    return 2;
  }
  const char *path = argv[1];

  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }

  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &doc)) {
    fprintf(stderr, "failed to open %s: %s\n", path,
            npdf_document_last_error((const npdf_document *)doc) ? npdf_document_last_error((const npdf_document *)doc) : "unknown");
    free(data);
    return 1;
  }

  if (npdf_document_is_encrypted(doc)) {
    fprintf(stderr, "%s is encrypted and requires decryption that is not "
                    "available\n", path);
    npdf_document_close(doc);
    free(data);
    return 1;
  }

  uint32_t page_count = npdf_document_page_count(doc);

  int rc = 0;
  if (argc > 2) {
    /* explicit page numbers (1-based) */
    for (int i = 2; i < argc; ++i) {
      int p = atoi(argv[i]);
      if (p < 1 || (uint32_t)p > page_count) {
        fprintf(stderr, "page %d out of range (1..%u)\n", p, page_count);
        rc = 1;
        continue;
      }
      char *text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, (uint32_t)(p - 1), &text, &len)) {
        fprintf(stderr, "failed to extract text from page %d\n", p);
        rc = 1;
        continue;
      }
      printf("--- page %d ---\n", p);
      fwrite(text ? text : "", 1, len, stdout);
      printf("\n");
      free(text);
    }
  } else {
    for (uint32_t p = 0; p < page_count; ++p) {
      char *text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, p, &text, &len)) {
        continue;
      }
      printf("--- page %u ---\n", p + 1);
      fwrite(text ? text : "", 1, len, stdout);
      printf("\n");
      free(text);
    }
  }

  npdf_document_close(doc);
  free(data);
  return rc;
}
