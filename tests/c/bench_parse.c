/* SPDX-License-Identifier: Apache-2.0
 * bench_parse.c — parse-throughput benchmark: pure-C11 core (npdf) vs.
 * the C++ core (nanopdf-capi).
 *
 * For each input PDF this times "open + resolve root + count pages" with both
 * implementations and prints per-file and aggregate timings.
 */
#define _POSIX_C_SOURCE 199309L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "npdf.h"
#include "nanopdf_c.h"
#include "nanopdf_parse.h"

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  fread(b, 1, (size_t)sz, f);
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

static int c11_count_pages(npdf_document *doc, npdf_value *node, uint32_t *count,
                           int depth) {
  if (depth > 24) return 0;
  const npdf_value *t = npdf_value_dict_get_const(node, "Type");
  if (t && t->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(t), "Page") == 0) {
    (*count)++;
    return 1;
  }
  const npdf_value *kids = npdf_value_dict_get_const(node, "Kids");
  if (!kids || kids->kind != NPDF_VALUE_ARRAY) return 0;
  size_t n = npdf_value_array_length(kids);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *k = npdf_value_array_get_const(kids, i);
    if (!k || k->kind != NPDF_VALUE_REFERENCE) continue;
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, k->ref.object_number, k->ref.generation, &ro);
    if (!ro.success) { npdf_resolved_object_destroy(&ro); continue; }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      c11_count_pages(doc, &ro.value, count, depth + 1);
    }
    npdf_resolved_object_destroy(&ro);
  }
  return 1;
}

static int c11_run(const uint8_t *data, size_t size, uint32_t *pages) {
  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &_doc_out)) return 0;
  doc = _doc_out.doc;
  uint32_t root = npdf_document_root_object(doc);
  npdf_resolved_object root_obj;
  npdf_document_load_object(doc, root, 0, &root_obj);
  if (!root_obj.success || root_obj.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root_obj);
    npdf_document_close(doc);
    return 0;
  }
  const npdf_value *pv = npdf_value_dict_get_const(&root_obj.value, "Pages");
  if (pv && pv->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object pages_obj;
    npdf_document_load_object(doc, pv->ref.object_number, 0, &pages_obj);
    if (pages_obj.success && pages_obj.value.kind == NPDF_VALUE_DICT) {
      *pages = 0;
      c11_count_pages(doc, &pages_obj.value, pages, 0);
    }
    npdf_resolved_object_destroy(&pages_obj);
  }
  npdf_resolved_object_destroy(&root_obj);
  npdf_document_close(doc);
  return 1;
}

static int cpp_run(const uint8_t *data, size_t size, uint32_t *pages) {
  nanopdf_context_options co;
  nanopdf_parse_options po;
  nanopdf_default_context_options(&co);
  nanopdf_default_parse_options(&po);
  nanopdf_context *ctx = NULL;
  nanopdf_document *doc = NULL;
  if (nanopdf_context_create(&co, &ctx) != NANOPDF_STATUS_OK) return 0;
  if (nanopdf_document_open_memory(ctx, data, size, &po, &doc) !=
      NANOPDF_STATUS_OK) {
    nanopdf_context_destroy(ctx);
    return 0;
  }
  *pages = nanopdf_document_page_count(doc);
  nanopdf_document_close(doc);
  nanopdf_context_destroy(ctx);
  return 1;
}

int main(int argc, char **argv) {
  double c11_total = 0, cpp_total = 0;
  uint64_t c11_bytes = 0, cpp_bytes = 0;
  int n = 0;

  for (int a = 1; a < argc; ++a) {
    uint8_t *data = NULL;
    size_t size = 0;
    if (!read_file(argv[a], &data, &size)) {
      fprintf(stderr, "cannot open %s\n", argv[a]);
      continue;
    }

    /* warm + time C11 */
    uint32_t p1 = 0, p2 = 0;
    double t0 = now_ms();
    for (int i = 0; i < 3; ++i) c11_run(data, size, &p1);
    double t1 = now_ms();
    c11_total += t1 - t0;
    c11_bytes += size;

    double t2 = now_ms();
    for (int i = 0; i < 3; ++i) cpp_run(data, size, &p2);
    double t3 = now_ms();
    cpp_total += t3 - t2;
    cpp_bytes += size;

    printf("%-40s %8.1f KB  c11 %7.2f ms (p=%u)  cpp %7.2f ms (p=%u)\n",
           argv[a], size / 1024.0, (t1 - t0) / 3, p1, (t3 - t2) / 3, p2);
    n++;
    free(data);
  }

  if (n == 0) {
    fprintf(stderr, "usage: %s <pdf>...\n", argv[0]);
    return 1;
  }
  double c11_mbps = c11_bytes / 1e6 / (c11_total / 1000.0);
  double cpp_mbps = cpp_bytes / 1e6 / (cpp_total / 1000.0);
  printf("\naggregate (%d files):\n", n);
  printf("  c11: %8.2f ms total, %.2f MB/s\n", c11_total, c11_mbps);
  printf("  cpp: %8.2f ms total, %.2f MB/s\n", cpp_total, cpp_mbps);
  printf("  speedup: %.2fx\n", cpp_total / c11_total);
  return 0;
}
