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

static int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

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

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "tests/fixtures/visual/test_winding.pdf";
  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }
  npdf_document *doc = NULL;
  CHECK(npdf_document_open(data, size, &doc));
  if (!doc) { free(data); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  uint8_t *px = NULL;
  uint32_t w = 0, h = 0;
  size_t px_size = 0;
  CHECK(npdf_page_render(doc, &page, 0.5, &px, &w, &h, &px_size));
  printf("rendered %ux%u (%zu bytes)\n", w, h, px_size);
  if (px) {
    CHECK(px_size == (size_t)w * h * 3, "pixel buffer size mismatch");
    CHECK(w > 0 && h > 0, "empty render");
    if (px_size == (size_t)w * h * 3 && w > 0 && h > 0) {
      /* The synthetic winding fixture has stable dark vector coverage. */
      size_t dark = 0;
      for (size_t i = 0; i < px_size; i += 3) {
        if (px[i] < 128) dark++;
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
          int dark = px[((size_t)y * w + x) * 3] < 128;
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

    uint8_t *rgba = NULL;
    uint32_t rgba_w = 0, rgba_h = 0;
    size_t rgba_size = 0;
    CHECK(npdf_page_render_ex(doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA,
                              &rgba, &rgba_w, &rgba_h, &rgba_size));
    CHECK(rgba_w == w && rgba_h == h, "RGBA dimensions differ from RGB");
    CHECK(rgba_size == (size_t)rgba_w * rgba_h * 4,
          "RGBA pixel buffer size mismatch");
    if (rgba && rgba_w == w && rgba_h == h &&
        rgba_size == (size_t)w * h * 4) {
      for (size_t i = 0; i < (size_t)w * h; ++i) {
        CHECK(rgba[i * 4] == px[i * 3] &&
              rgba[i * 4 + 1] == px[i * 3 + 1] &&
              rgba[i * 4 + 2] == px[i * 3 + 2],
              "RGBA color differs from RGB");
        CHECK(rgba[i * 4 + 3] == 255, "RGBA alpha must be opaque");
      }

      uint8_t *reused_storage = (uint8_t *)malloc(rgba_size);
      uint8_t *reused_out = NULL;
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
        CHECK(memcmp(reused_storage, rgba, rgba_size) == 0,
              "reused framebuffer pixels differ");
        free(reused_storage);
      }
    }
    free(rgba);
    free(px);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(data);

  printf(failures == 0 ? "render smoke: OK\n" : "render smoke: %d failure(s)\n",
         failures);
  return failures == 0 ? 0 : 1;
}
