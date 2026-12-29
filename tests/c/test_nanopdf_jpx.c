/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_jpx.c — JPXDecode (JPEG 2000) through the nanopdf-c image
 * pipeline.
 *
 * Fixture (scripts/gen-jpx-fixtures.sh, made with OpenJPEG): five 40x24
 * JPXDecode images. Im1 gray J2K with no /ColorSpace or /BitsPerComponent
 * (gray inferred from the codestream); Im2 RGB JP2 file; Im3 RGB with 16x16
 * tiles and no /ColorSpace; Im4 irreversible 9/7 + ICT; Im5 truncated, must be
 * dropped. Lossless images must match the source exactly; the lossy one must
 * match OpenJPEG's own decode within +-1.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-image.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

__unsafe static npdf_image *__bidi_indexable image_view(npdf_image *p,
                                                        size_t n) {
  return NPDF_VIEW(npdf_image *, p, n ? n : 1);
}
__unsafe static void destroy_images(npdf_image *_Owned _Nullable imgs,
                                    size_t n) {
  if (!imgs) return;
  npdf_image *__bidi_indexable v = image_view(imgs, n);
  for (size_t i = 0; i < n; i++) {
    if (v[i].pixels) free(v[i].pixels);
  }
  free(imgs);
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
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}


/* Compare an RGB image with reference samples (gray: 1 channel replicated). */
static void check_samples(const npdf_image *im, const uint8_t *__counted_by(ref_size) ref,
                          size_t ref_size,
                          int ref_channels, int tolerance, const char *what) {
  size_t px = (size_t)40 * 24;
  CHECK(im->width == 40 && im->height == 24);
  CHECK(im->pixel_size == px * 3u);
  CHECK(ref_size == px * (size_t)ref_channels);
  if (im->pixel_size != px * 3u || !im->pixels || ref_size != px * (size_t)ref_channels) return;
  for (size_t i = 0; i < px; i++) {
    for (int c = 0; c < 3; c++) {
      int want = ref[i * (size_t)ref_channels + (size_t)(ref_channels == 1 ? 0 : c)];
      int got = im->pixels[i * 3 + (size_t)c];
      int diff = got > want ? got - want : want - got;
      if (diff > tolerance) {
        CHECK(diff <= tolerance);
        fprintf(stderr, "  %s: sample %zu.%d = %d, want %d\n", what, i, c, got, want);
        return;
      }
    }
  }
}

static int read_ref(const char *dir, const char *name, uint8_t *_Owned _Nullable *out,
                    size_t *out_size) {
  char path[512];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  return read_file(path, out, out_size);
}

static void check_alpha(const char *dir) {
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  CHECK(read_ref(dir, "alpha.pdf", &data, &size));
  if (!data) return;
  npdf_document_out opened = {0};
  CHECK(npdf_document_open(npdf_bytes_view(data, size), size, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    npdf_value page = {0};
    CHECK(npdf_document_get_page(doc, 0, &page));
    uint8_t *__single _Owned _Nullable rgb = NULL;
    uint32_t w = 0, h = 0;
    size_t bytes = 0;
    CHECK(npdf_page_render(doc, &page, 1, &rgb, &w, &h, &bytes));
    CHECK(w == 12 && h == 8 && bytes == 288);
    if (rgb && bytes == 288) {
      const uint8_t *__bidi_indexable px = npdf_bytes_view(rgb, bytes);
      for (size_t y = 0; y < 8; y++) {
        for (size_t x = 0; x < 12; x++) {
          size_t at = (y * 12 + x) * 3;
          int bg = x < 4 ? 255 : x < 8 ? 127 : 0;
          CHECK(px[at] == 255 && px[at + 1] == bg && px[at + 2] == bg);
        }
      }
    }
    free(rgb);
    uint32_t count = 0;
    npdf_image *__single _Owned _Nullable list = npdf_page_collect_images(doc, &page, &count);
    CHECK(count == 2);
    if (list && count == 2) {
      npdf_image *__bidi_indexable images = image_view(list, count);
      for (size_t i = 0; i < 2; i++) {
        CHECK(!strcmp(images[i].colorspace, "DeviceRGB"));
        CHECK(images[i].pixels && images[i].pixel_size == 144 && images[i].pixels[18] == 255);
      }
    }
    destroy_images(list, count);
    npdf_value_destroy(&page);
    npdf_document_close(doc);
  }
  free(data);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "tests/fixtures/jpx";
  check_alpha(dir);
  char pdf_path[512];
  snprintf(pdf_path, sizeof(pdf_path), "%s/jpx.pdf", dir);
  uint8_t *__single _Owned _Nullable data = NULL;
  uint8_t *__single _Owned _Nullable gray = NULL;
  uint8_t *__single _Owned _Nullable rgb = NULL;
  uint8_t *__single _Owned _Nullable lossy = NULL;
  size_t size = 0, gray_size = 0, rgb_size = 0, lossy_size = 0;
  int ok = read_file(pdf_path, &data, &size);
  ok = read_ref(dir, "gray.raw", &gray, &gray_size) && ok;
  ok = read_ref(dir, "rgb.raw", &rgb, &rgb_size) && ok;
  ok = read_ref(dir, "rgb_lossy.raw", &lossy, &lossy_size) && ok;
  if (!ok || !data || !gray || !rgb || !lossy) {
    fprintf(stderr, "cannot read fixtures in %s\n", dir);
    if (data) free(_Take(data));
    if (gray) free(_Take(gray));
    if (rgb) free(_Take(rgb));
    if (lossy) free(_Take(lossy));
    return 1;
  }
  if (!data) {
    if (gray) free(_Take(gray));
    if (rgb) free(_Take(rgb));
    if (lossy) free(_Take(lossy));
    return 1;
  }
  npdf_document_out _doc_out = {0};
  npdf_document *__single _Owned _Nullable doc = NULL;
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  CHECK(npdf_document_open(data_v, size, &_doc_out));
  doc = _Take(_doc_out.doc);
  if (!doc) {
    free(data);
    free(gray);
    free(rgb);
    free(lossy);
    return 1;
  }
  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  uint32_t n = 0;
  npdf_image *__single _Owned _Nullable imgs = npdf_page_collect_images(doc, &page, &n);
  CHECK(imgs != NULL);
  /* Im1-Im4 decode; Im5 (truncated) is dropped. */
  CHECK(n == 4);
  const uint8_t *__bidi_indexable gray_v = NULL;
  const uint8_t *__bidi_indexable rgb_v = NULL;
  const uint8_t *__bidi_indexable lossy_v = NULL;
  if (gray) gray_v = npdf_bytes_view(gray, gray_size);
  if (rgb) rgb_v = npdf_bytes_view(rgb, rgb_size);
  if (lossy) lossy_v = npdf_bytes_view(lossy, lossy_size);
  if (imgs) {
    npdf_image *__bidi_indexable imgs_v = image_view(imgs, n ? n : 1);
    if (n >= 4 && gray_v && rgb_v && lossy_v) {
      check_samples(&imgs_v[0], gray_v, gray_size, 1, 0, "Im1 gray j2k");
      CHECK(strcmp(imgs_v[0].colorspace, "DeviceGray") == 0);
      CHECK(imgs_v[0].bits_per_component == 8);
      check_samples(&imgs_v[1], rgb_v, rgb_size, 3, 0, "Im2 rgb jp2");
      check_samples(&imgs_v[2], rgb_v, rgb_size, 3, 0, "Im3 rgb tiled");
      CHECK(strcmp(imgs_v[2].colorspace, "DeviceRGB") == 0);
      check_samples(&imgs_v[3], lossy_v, lossy_size, 3, 1, "Im4 rgb lossy");
    }
    destroy_images(_Take(imgs), n);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(data);
  free(gray);
  free(rgb);
  free(lossy);

  printf("jpx: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
