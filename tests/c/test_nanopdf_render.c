/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_render.c — page rasterizer smoke test.
 *
 * Renders the tracked synthetic winding-rule fixture and verifies that vector
 * fills reach the RGB and RGBA raster paths with stable coverage.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

__unsafe static uint8_t *__bidi_indexable bytes_view(uint8_t *p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}

static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (got != (size_t)sz) { free(b); return 0; }
  free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "tests/fixtures/visual/test_winding.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    free(_Take(data));
    return 1;
  }
  if (!data) {
    free(_Take(data));
    return 1;
  }
  npdf_document_out _doc_out = {0};
  npdf_document *_Owned doc = NULL;
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(data, size), size, &_doc_out);
  CHECK(opened);
  doc = _Take(_doc_out.doc);
  if (!doc) { free(_Take(data)); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t px_size = 0;
  CHECK(npdf_page_render(doc, &page, 0.5, &px, &w, &h, &px_size));
  printf("rendered %ux%u (%zu bytes)\n", w, h, px_size);
  if (px) {
    uint8_t *__bidi_indexable pv = bytes_view(px, px_size);
    CHECK(px_size == (size_t)w * h * 3, "pixel buffer size mismatch");
    CHECK(w > 0 && h > 0, "empty render");
    if (px_size == (size_t)w * h * 3 && w > 0 && h > 0) {
      /* The synthetic winding fixture has stable dark vector coverage. */
      size_t dark = 0;
      for (size_t i = 0; i < px_size; i += 3) {
        if (pv[i] < 128) dark++;
      }
      double frac = (double)dark / ((size_t)w * h);
      printf("dark fraction: %.3f\n", frac);
      CHECK(frac > 0.07 && frac < 0.11, "unexpected vector-fill coverage");
      /* Sample a coarse grid and require both filled and empty cells with
       * enough transitions to reject a blank or solid render. */
      unsigned gw = 20, gh = 20;
      if (w < 20) gw = w;
      if (h < 20) gh = h;
      unsigned dark_cells = 0;
      unsigned alternations = 0;
      for (unsigned gy = 0; gy < gh; ++gy) {
        uint32_t y = (uint32_t)((uint64_t)gy * h / gh);
        int prev_dark = -1;
        for (unsigned gx = 0; gx < gw; ++gx) {
          uint32_t x = (uint32_t)((uint64_t)gx * w / gw);
          int dark = pv[((size_t)y * w + x) * 3] < 128;
          if (dark) dark_cells++;
          if (prev_dark >= 0 && dark != prev_dark) alternations++;
          prev_dark = dark;
        }
      }
      printf("grid %ux%u: dark_cells=%u alternations=%u\n", gw, gh, dark_cells,
             alternations);
      CHECK(dark_cells > 0 && dark_cells < gw * gh,
            "expected both dark and light cells");
      CHECK(alternations >= gw * gh / 10,
            "expected vector-edge transitions");
    }

    uint8_t *__single _Owned _Nullable rgba = NULL;
    uint32_t rgba_w = 0, rgba_h = 0;
    size_t rgba_size = 0;
    CHECK(npdf_page_render_ex(doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA,
                              &rgba, &rgba_w, &rgba_h, &rgba_size));
    CHECK(rgba_w == w && rgba_h == h, "RGBA dimensions differ from RGB");
    CHECK(rgba_size == (size_t)rgba_w * rgba_h * 4,
          "RGBA pixel buffer size mismatch");
    if (rgba) {
      if (rgba_w == w && rgba_h == h && rgba_size == (size_t)w * h * 4) {
        uint8_t *__bidi_indexable rv = bytes_view(rgba, rgba_size);
      for (size_t i = 0; i < (size_t)w * h; ++i) {
        CHECK(rv[i * 4] == pv[i * 3] &&
              rv[i * 4 + 1] == pv[i * 3 + 1] &&
              rv[i * 4 + 2] == pv[i * 3 + 2],
              "RGBA color differs from RGB");
        CHECK(rv[i * 4 + 3] == 255, "RGBA alpha must be opaque");
      }
      {
      uint8_t *reused_storage = (uint8_t *)malloc(rgba_size);
      uint8_t *__single _Unchecked _Nullable reused_out = NULL;
      uint32_t reused_w = 0, reused_h = 0;
      size_t reused_size = 0;
      CHECK(reused_storage != NULL, "caller-owned framebuffer allocation");
      if (reused_storage) {
        CHECK(npdf_page_render_into_ex(
                  doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA, reused_storage,
                  rgba_size, &reused_out, &reused_w, &reused_h, &reused_size),
              "render into caller-owned framebuffer");
        CHECK(reused_out == reused_storage,
              "renderer must return the caller-owned framebuffer");
        CHECK(reused_w == rgba_w && reused_h == rgba_h &&
                  reused_size == rgba_size,
              "reused framebuffer dimensions differ");
        uint8_t *__bidi_indexable rsv = bytes_view(reused_storage, reused_size);
        int same = 1;
        for (size_t i = 0; i < rgba_size; ++i) {
          if (rsv[i] != rv[i]) same = 0;
        }
        CHECK(same, "reused framebuffer pixels differ");
        free(reused_storage);
      }
      }
      }
    }
    free(_Take(rgba));
    free(_Take(px));
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(_Take(data));

  if (failures == 0) {
    printf("render smoke: OK\n");
  } else {
    printf("render smoke: %d failure(s)\n", (int)failures);
  }
  return failures == 0 ? 0 : 1;
}
