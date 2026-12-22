/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_visual.c — visual-regression gate for the pure-C renderer
 * (C11 migration W7).
 *
 * Renders page 1 of each fixture in tests/fixtures/visual at 150 DPI and
 * compares it with a poppler reference (`pdftoppm -r 150 -singlefile`, binary
 * PPM) that CMake generates into the build tree. Metric and per-file limits
 * are those of the C++ LightVG gate (src/test-visual-regression.cc): a pixel
 * "differs" when any channel is off by more than `threshold`, and at most
 * `max_diff_pct` percent of pixels may differ.
 *
 * Usage: nanopdf_c11_visual <fixture_dir> <ref_dir> [name...]
 * A case whose reference is missing is skipped (exit 0 when all are skipped
 * would hide a broken setup, so at least one case must run).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-render.h"

typedef struct {
  const char *_Static __null_terminated name; /* without .pdf, a literal */
  int threshold;
  double max_diff_pct;
} visual_case;


static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  if (sz <= 0) {
    fclose(f);
    return 0;
  }
  uint8_t *b = (uint8_t *)malloc((size_t)sz);
  if (!b) {
    fclose(f);
    return 0;
  }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = got;
  return got == (size_t)sz;
}

/* Parse a binary PPM (P6, maxval 255) header; returns the pixel offset. */
static size_t ppm_header(const uint8_t *__counted_by(size) p, size_t size, int *w,
                         int *h) {
  size_t i = 2;
  int vals[3] = {0, 0, 0};
  if (size < 2 || p[0] != 'P' || p[1] != '6') return 0;
  for (int k = 0; k < 3; k++) {
    while (i < size && (p[i] == ' ' || p[i] == '\n' || p[i] == '\r' || p[i] == '\t' ||
                        p[i] == '#')) {
      if (p[i] == '#') {
        while (i < size && p[i] != '\n') i++;
      } else {
        i++;
      }
    }
    int v = 0;
    int digits = 0;
    while (i < size && p[i] >= '0' && p[i] <= '9' && digits < 9) {
      v = v * 10 + (p[i] - '0');
      i++;
      digits++;
    }
    if (digits == 0) return 0;
    vals[k] = v;
  }
  if (i >= size || vals[2] != 255 || vals[0] <= 0 || vals[1] <= 0) return 0;
  i++; /* single whitespace before the raster */
  if ((size - i) / 3u / (size_t)vals[0] < (size_t)vals[1]) return 0;
  *w = vals[0];
  *h = vals[1];
  return i;
}

/* Returns 1 pass, 0 fail, -1 skipped (no reference). */
__unsafe static int run_case(const char *fixture_dir, const char *ref_dir,
                             const visual_case *tc) {
  char path[1024];
  uint8_t *__single _Owned _Nullable pdf = NULL;
  uint8_t *__single _Owned _Nullable ref = NULL;
  size_t pdf_size = 0, ref_size = 0;

  snprintf(path, sizeof(path), "%s/%s.ppm", ref_dir, tc->name);
  if (!read_file(path, &ref, &ref_size) || !ref) {
    if (ref) free(_Take(ref));
    printf("SKIP %-22s (no reference %s)\n", tc->name, path);
    return -1;
  }
  snprintf(path, sizeof(path), "%s/%s.pdf", fixture_dir, tc->name);
  if (!read_file(path, &pdf, &pdf_size) || !pdf) {
    if (pdf) free(_Take(pdf));
    free(_Take(ref));
    printf("FAIL %-22s cannot read %s\n", tc->name, path);
    return 0;
  }
  const uint8_t *__bidi_indexable ref_v = NPDF_VIEW(const uint8_t *, ref, ref_size);
  int rw = 0, rh = 0;
  size_t off = ppm_header(ref_v, ref_size, &rw, &rh);

  int result = 0;
  npdf_document_out opened = {0};
  const uint8_t *__bidi_indexable pdf_v = NPDF_VIEW(const uint8_t *, pdf, pdf_size);
  int ok = npdf_document_open(pdf_v, pdf_size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  npdf_value page;
  npdf_value_init(&page);
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t aw = 0, ah = 0;
  size_t px_size = 0;
  if (off == 0) {
    printf("FAIL %-22s bad reference PPM\n", tc->name);
  } else if (!doc || !ok || !npdf_document_get_page(doc, 0, &page)) {
    printf("FAIL %-22s cannot open page 1\n", tc->name);
  } else if (!npdf_page_render(doc, &page, 150.0 / 72.0, &px, &aw, &ah, &px_size) ||
             !px || px_size < (size_t)aw * ah * 3u) {
    printf("FAIL %-22s render failed\n", tc->name);
  } else {
    int dw = (int)aw - rw, dh = (int)ah - rh;
    if (dw < -2 || dw > 2 || dh < -2 || dh > 2) {
      printf("FAIL %-22s size %ux%u vs reference %dx%d\n", tc->name, aw, ah, rw, rh);
    } else {
      int cw = (int)aw < rw ? (int)aw : rw;
      int ch = (int)ah < rh ? (int)ah : rh;
      const uint8_t *__bidi_indexable a = NPDF_VIEW(const uint8_t *, px, px_size);
      const uint8_t *__bidi_indexable r = ref_v + off;
      size_t exceeding = 0;
      int max_diff = 0;
      double sum_sq = 0.0;
      for (int y = 0; y < ch; y++) {
        for (int x = 0; x < cw; x++) {
          const uint8_t *__bidi_indexable ap = a + ((size_t)y * aw + (size_t)x) * 3u;
          const uint8_t *__bidi_indexable rp = r + ((size_t)y * (size_t)rw + (size_t)x) * 3u;
          int pmax = 0;
          for (int c = 0; c < 3; c++) {
            int d = (int)ap[c] - (int)rp[c];
            if (d < 0) d = -d;
            sum_sq += (double)d * d;
            if (d > pmax) pmax = d;
          }
          if (pmax > max_diff) max_diff = pmax;
          if (pmax > tc->threshold) exceeding++;
        }
      }
      double total = (double)cw * (double)ch;
      double pct = 100.0 * (double)exceeding / total;
      double rmse = total > 0 ? __builtin_sqrt(sum_sq / (total * 3.0)) : 0.0;
      result = pct <= tc->max_diff_pct;
      printf("%s %-22s diff %6.2f%% (limit %5.1f%%, >%d)  rmse %6.2f  max %3d\n",
             result ? "PASS" : "FAIL", tc->name, pct, tc->max_diff_pct, tc->threshold,
             rmse, max_diff);
    }
  }
  if (px) free(_Take(px));
  npdf_value_destroy(&page);
  if (doc) npdf_document_close(_Take(doc));
  free(_Take(pdf));
  free(_Take(ref));
  return result;
}

int main(int argc, char **argv) {
  const char *fixture_dir = argc > 1 ? argv[1] : "tests/fixtures/visual";
  const char *ref_dir = argc > 2 ? argv[2] : "visual-refs";
  /* Thresholds are the C++ gate's; the percentage limits are tighter than its
   * 5-15% (about twice what the C renderer measured when the gate was added,
   * 0.6-1.9%), so a regression shows up. test_cmyk is left out, as in the C++
   * gate (no colour-management baseline). */
  const visual_case kCases[] = {
      {"blank", 2, 0.5},
      {"test_linestyles", 5, 3.5},
      {"test_curves", 5, 2.0},
      {"test_winding", 5, 3.0},
      {"test_transforms", 5, 1.5},
      {"test_image_transform", 8, 2.0},
      {"test_blendmodes", 8, 2.5},
      {"test_softmask", 8, 3.5},
      /* All 16 blend modes (scripts/gen-blend-fixture.py). Flat areas match
       * poppler within +-1 in every mode; the 7.9% measured is edge
       * anti-aliasing. Before the separable/non-separable modes were added it
       * was 33%. */
      {"test_blendmodes_all", 8, 12.0},
      /* Every shading type, sh + pattern fill (scripts/gen-shading-fixture.py);
       * 0.75% measured, all on shape edges. Before: only the function-based
       * cell drew (wrongly); sh, pattern fills and meshes drew nothing. */
      {"test_shadings", 8, 1.5},
      /* Transparency groups painted as a unit (scripts/gen-group-fixture.py):
       * 3.75% measured (edges; flat areas within +-1); inline drawing scored
       * 10.3%. */
      {"test_groups", 8, 6.0},
  };
  int failures = 0, ran = 0;
  for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
    if (argc > 3) {
      int wanted = 0;
      for (int k = 3; k < argc; k++) {
        if (strcmp(argv[k], kCases[i].name) == 0) wanted = 1;
      }
      if (!wanted) continue;
    }
    int r = run_case(fixture_dir, ref_dir, &kCases[i]);
    if (r >= 0) ran++;
    if (r == 0) failures++;
  }
  if (ran == 0) {
    fprintf(stderr, "visual: no case ran (references missing in %s)\n", ref_dir);
    return 1;
  }
  printf("visual: %d/%d passed\n", ran - failures, ran);
  return failures == 0 ? 0 : 1;
}
