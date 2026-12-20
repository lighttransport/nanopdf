/* SPDX-License-Identifier: Apache-2.0
 * Local corpus benchmark; usage: benchmark_rag file.pdf page [page ...].
 * Pixel verification is outside timed trials. Both modes use the same warmed
 * document and cold render context, alternating order across seven trials. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "npdf.h"
#define TRIALS 7
static double seconds(void) { return (double)clock() / CLOCKS_PER_SEC; }
static int number_order(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return x < y ? -1 : x > y;
}
static int render(npdf_render_context* ctx, uint32_t page, uint8_t** pixels,
                  uint32_t* w, uint32_t* h, size_t* size) {
  return npdf_render_context_page(ctx, page, 1.5, 1536, NPDF_PIXEL_FORMAT_RGB,
                                  pixels, w, h, size);
}
int main(int argc, char** argv) {
  if (argc < 3) return 2;
  FILE* f = fopen(argv[1], "rb");
  if (!f) return 2;
  if (fseek(f, 0, SEEK_END)) {
    fclose(f);
    return 2;
  }
  long n = ftell(f);
  if (n <= 0) {
    fclose(f);
    return 2;
  }
  rewind(f);
  uint8_t* bytes = malloc((size_t)n);
  if (!bytes) {
    fclose(f);
    return 2;
  }
  if (fread(bytes, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    free(bytes);
    return 2;
  }
  fclose(f);
  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  int result = 1;
  if (!npdf_document_open(bytes, (size_t)n, &_doc_out)) {
  doc = _doc_out.doc;
    free(bytes);
    return 1;
  }
  uint32_t* pages = calloc((size_t)argc - 2, sizeof(*pages));
  if (!pages) goto done;
  for (int i = 2; i < argc; i++) {
    char* end;
    unsigned long value = strtoul(argv[i], &end, 10);
    if (!argv[i][0] || *end || value < 1 ||
        value > npdf_document_page_count(doc))
      goto done;
    pages[i - 2] = (uint32_t)value - 1;
  }
  npdf_render_context *cached =
                          npdf_render_context_create(doc, 32u * 1024u * 1024u),
                      *uncached = npdf_render_context_create(doc, 0);
  if (!cached || !uncached) {
    npdf_render_context_destroy(cached);
    npdf_render_context_destroy(uncached);
    goto done;
  }
  int verified = 1;
  for (int repeat = 0; repeat < 2 && verified; repeat++)
    for (int i = 0; i < argc - 2 && verified; i++) {
      uint8_t *a = NULL, *b = NULL;
      uint32_t aw = 0, ah = 0, bw = 0, bh = 0;
      size_t an = 0, bn = 0;
      verified = render(cached, pages[i], &a, &aw, &ah, &an) &&
                 render(uncached, pages[i], &b, &bw, &bh, &bn) && aw == bw &&
                 ah == bh && an == bn && !npdf_memcmp_bytes(a, b, an);
      free(a);
      free(b);
    }
  npdf_render_context_destroy(cached);
  npdf_render_context_destroy(uncached);
  if (!verified) {
    fprintf(stderr, "cache pixel mismatch or render failure\n");
    goto done;
  }
  double times[2][TRIALS];
  size_t retained[2] = {0};
  for (int trial = 0; trial < TRIALS; trial++)
    for (int order = 0; order < 2; order++) {
      int mode = (trial + order) % 2;
      npdf_render_context* ctx =
          npdf_render_context_create(doc, mode ? 32u * 1024u * 1024u : 0);
      if (!ctx) goto done;
      double start = seconds();
      int ok = 1;
      for (int repeat = 0; repeat < 3 && ok; repeat++)
        for (int i = 0; i < argc - 2 && ok; i++) {
          uint8_t* pixels = NULL;
          uint32_t w, h;
          size_t size;
          ok = render(ctx, pages[i], &pixels, &w, &h, &size);
          free(pixels);
        }
      times[mode][trial] = seconds() - start;
      retained[mode] = npdf_render_context_cache_bytes(ctx);
      npdf_render_context_destroy(ctx);
      if (!ok) goto done;
    }
  for (int mode = 0; mode < 2; mode++) {
    qsort(times[mode], TRIALS, sizeof(double), number_order);
    printf("%s median %.6f s (min %.6f, max %.6f), retained %zu bytes\n",
           mode ? "cached" : "uncached", times[mode][TRIALS / 2],
           times[mode][0], times[mode][TRIALS - 1], retained[mode]);
  }
  printf("median speedup %.2f%%; pixels identical\n",
         100 * (1 - times[1][TRIALS / 2] / times[0][TRIALS / 2]));
  result = 0;
done:
  free(pages);
  npdf_document_close(doc);
  free(bytes);
  return result;
}
