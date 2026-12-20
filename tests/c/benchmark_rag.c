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
__unsafe static int number_order(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return x < y ? -1 : x > y;
}
static int render(npdf_render_context* ctx, uint32_t page,
                  uint8_t *_Owned _Nullable *pixels, uint32_t* w,
                  uint32_t* h, size_t* size) {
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
  npdf_document *__single _Owned _Nullable doc = NULL;
  int result = 1;
  if (!npdf_document_open(bytes, (size_t)n, &_doc_out)) {
    npdf_document *_Owned _Nullable stale = _Take(_doc_out.doc);
    if (stale) npdf_document_close(stale);
    free(bytes);
    return 1;
  }
  doc = _Take(_doc_out.doc);
  if (!doc) {
    free(bytes);
    return 1;
  }
  uint32_t* pages = calloc((size_t)argc - 2, sizeof(*pages));
  if (!pages) goto done;
  for (int i = 2; i < argc; i++) {
    const char *arg = argv[i];
    if (!arg) goto done;
    size_t alen = strlen(arg);
    if (alen == 0) goto done;
    const char *__bidi_indexable av = __null_terminated_to_indexable(arg);
    unsigned long value = 0;
    for (size_t k = 0; k < alen; k++) {
      char c = av[k];
      if (c < '0' || c > '9') goto done;
      if (value > 100000000ul) goto done;
      value = value * 10ul + (unsigned long)(c - '0');
    }
    if (value < 1 || value > npdf_document_page_count(doc)) goto done;
    pages[i - 2] = (uint32_t)value - 1;
  }
  npdf_render_context *__single _Owned _Nullable cached =
      npdf_render_context_create(doc, 32u * 1024u * 1024u);
  npdf_render_context *__single _Owned _Nullable uncached =
      npdf_render_context_create(doc, 0);
  if (!cached || !uncached) {
    if (cached) npdf_render_context_destroy(cached);
    if (uncached) npdf_render_context_destroy(uncached);
    goto done;
  }
  int verified = 1;
  for (int repeat = 0; repeat < 2 && verified; repeat++)
    for (int i = 0; i < argc - 2 && verified; i++) {
      uint8_t *__single _Owned _Nullable a = NULL;
      uint8_t *__single _Owned _Nullable b = NULL;
      uint32_t aw = 0, ah = 0, bw = 0, bh = 0;
      size_t an = 0, bn = 0;
      int ra = render(cached, pages[i], &a, &aw, &ah, &an);
      int rb = render(uncached, pages[i], &b, &bw, &bh, &bn);
      if (a) {
        if (b) {
          verified = ra && rb && aw == bw && ah == bh && an == bn &&
                     !npdf_memcmp_bytes(a, b, an);
        } else {
          verified = 0;
        }
      } else {
        verified = 0;
      }
      if (a) free(_Take(a));
      if (b) free(_Take(b));
    }
  if (cached) {
    npdf_render_context_destroy(cached);
    cached = NULL;
  }
  if (uncached) {
    npdf_render_context_destroy(uncached);
    uncached = NULL;
  }
  if (!verified) {
    fprintf(stderr, "cache pixel mismatch or render failure\n");
    goto done;
  }
  double times[2][TRIALS];
  size_t retained[2] = {0};
  for (int trial = 0; trial < TRIALS; trial++)
    for (int order = 0; order < 2; order++) {
      int mode = (trial + order) % 2;
      npdf_render_context* __single _Owned _Nullable ctx =
          npdf_render_context_create(doc, mode ? 32u * 1024u * 1024u : 0);
      if (!ctx) goto done;
      double start = seconds();
      int ok = 1;
      for (int repeat = 0; repeat < 3 && ok; repeat++)
        for (int i = 0; i < argc - 2 && ok; i++) {
          uint8_t* __single _Owned _Nullable pixels = NULL;
          uint32_t w = 0, h = 0;
          size_t size = 0;
          ok = render(ctx, pages[i], &pixels, &w, &h, &size);
          if (pixels) free(_Take(pixels));
        }
      times[mode][trial] = seconds() - start;
      retained[mode] = npdf_render_context_cache_bytes(ctx);
      npdf_render_context_destroy(ctx);
      ctx = NULL;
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
  if (doc) npdf_document_close(doc);
  free(bytes);
  return result;
}
