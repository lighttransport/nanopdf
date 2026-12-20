/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_render_clip.c — clipping + blend-mode smoke tests.
 *
 * Builds tiny PDFs with the writer (pure C core), renders them, and checks
 * that the clip path (W/W* then fills/strokes/text) and the graphics-state
 * blend modes (/BM in ExtGState) affect the pixels as specified.
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"
#include "npdf-writer.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

static int render_content(const char *__null_terminated content, double width,
                          double height, uint8_t *_Owned _Nullable *out_px,
                          uint32_t *out_w, uint32_t *out_h) {
  npdf_writer *__single _Owned _Nullable w = npdf_writer_create();
  if (!w) return 0;
  size_t clen = strlen(content);
  const char *__bidi_indexable cv_char =
      __null_terminated_to_indexable(content);
  const uint8_t *__bidi_indexable cv =
      npdf_bytes_view(cv_char, clen);
  npdf_writer_add_page(w, width, height, cv, clen);
  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t sz = 0;
  if (!npdf_writer_write(w, &pdf, &sz)) {
    if (pdf) free(_Take(pdf));
    npdf_writer_destroy(w);
    return 0;
  }
  npdf_writer_destroy(w);
  npdf_document_out _doc_out = {0};
  npdf_document *__single _Owned _Nullable doc = NULL;
  if (!pdf) return 0;
  const uint8_t *pview = npdf_bytes_view(pdf, sz);
  if (!npdf_document_open(pview, sz, &_doc_out)) {
    npdf_document *_Owned _Nullable stale = _Take(_doc_out.doc);
    if (stale) npdf_document_close(stale);
    free(_Take(pdf));
    return 0;
  }
  doc = _Take(_doc_out.doc);
  if (!doc) {
    free(_Take(pdf));
    return 0;
  }
  npdf_value page;
  npdf_value_init(&page);
  npdf_document_get_page(doc, 0, &page);
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t pw = 0, ph = 0;
  size_t psz = 0;
  if (!npdf_page_render(doc, &page, 1.0, &px, &pw, &ph, &psz)) {
    if (px) free(_Take(px));
    npdf_value_destroy(&page);
    npdf_document_close(doc);
    free(_Take(pdf));
    return 0;
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(_Take(pdf));
  if (px) {
    if (*out_px) free(_Take(*out_px));
    *out_px = _Take(px);
    *out_w = pw;
    *out_h = ph;
    return 1;
  }
  return 0;
}

__unsafe static uint32_t pixel(const uint8_t *px, uint32_t w, uint32_t x,
                               uint32_t y) {
  size_t off = ((size_t)y * w + x) * 3;
  const uint8_t *__bidi_indexable v =
      NPDF_VIEW(const uint8_t *, px, off + 3);
  return ((uint32_t)v[off] << 16) | ((uint32_t)v[off + 1] << 8) | v[off + 2];
}

static int rgb_near(uint32_t c, int r, int g, int b, int tol) {
  int cr = (c >> 16) & 0xff, cg = (c >> 8) & 0xff, cb = c & 0xff;
  return cr >= r - tol && cr <= r + tol && cg >= g - tol && cg <= g + tol &&
         cb >= b - tol && cb <= b + tol;
}

static void test_clip_rect(void) {
  /* 500x500 page. Clip to left half (0,0,250,500) with W, then fill the whole
   * page black. Only x < 250 should be black; x >= 250 stays white. */
  const char *__null_terminated content = "0 0 0 rg 0 0 250 500 re W n 0 0 500 500 re f\n";
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  CHECK(render_content(content, 500, 500, &px, &w, &h));
  CHECK(px && w == 500 && h == 500, "clip render size");
  if (px && w == 500 && h == 500) {
    uint32_t left = pixel(px, w, 100, 250);
    uint32_t right = pixel(px, w, 400, 250);
    CHECK(rgb_near(left, 0, 0, 0, 5), "clipped region black");
    CHECK(rgb_near(right, 255, 255, 255, 5), "outside clip stays white");
    /* boundary: x below 250 black, x > 250 white */
    CHECK(rgb_near(pixel(px, w, 249, 250), 0, 0, 0, 5), "clip edge left");
    CHECK(rgb_near(pixel(px, w, 251, 250), 255, 255, 255, 5), "clip edge right");
  }
  if (px) free(_Take(px));
}

static void test_clip_intersect(void) {
  /* Two nested clips: left half (0..250) then bottom half (0..250 in user y,
   * which is the top half in framebuffer y). Intersection is the bottom-left
   * quadrant; fill whole page black only colors that quadrant. */
  const char *__null_terminated content =
      "0 0 0 rg 0 0 250 500 re W n 0 0 500 250 re W n 0 0 500 500 re f\n";
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  CHECK(render_content(content, 500, 500, &px, &w, &h));
  CHECK(px && w == 500 && h == 500, "clip intersect render size");
  if (px && w == 500 && h == 500) {
    /* user (100,100) -> fb x=100,y=400 : inside both clips */
    uint32_t in = pixel(px, w, 100, 400);
    /* user (400,400) -> fb x=400,y=100 : outside left clip */
    uint32_t out_left = pixel(px, w, 400, 100);
    /* user (100,400) -> fb x=100,y=100 : outside bottom clip */
    uint32_t out_bottom = pixel(px, w, 100, 100);
    CHECK(rgb_near(in, 0, 0, 0, 5), "intersection black");
    CHECK(rgb_near(out_left, 255, 255, 255, 5), "right of clip white");
    CHECK(rgb_near(out_bottom, 255, 255, 255, 5), "above clip white");
  }
  if (px) free(_Take(px));
}

static void test_clip_q_restore(void) {
  /* The child clip intersects the parent's left-half clip with the lower
   * half. Q must restore the shared parent snapshot before the red upper-half
   * fill; right-half pixels remain outside both scopes. */
  const char *__null_terminated content =
      "0 0 250 500 re W n "
      "q 0 0 500 250 re W n 0 g 0 0 500 500 re f Q "
      "1 0 0 rg 0 250 500 250 re f\n";
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  CHECK(render_content(content, 500, 500, &px, &w, &h));
  CHECK(px && w == 500 && h == 500, "q/Q clip render size");
  if (px && w == 500 && h == 500) {
    CHECK(rgb_near(pixel(px, w, 100, 400), 0, 0, 0, 5),
          "nested lower-left clip is black");
    CHECK(rgb_near(pixel(px, w, 100, 100), 255, 0, 0, 5),
          "Q restores parent clip for upper-left red");
    CHECK(rgb_near(pixel(px, w, 400, 100), 255, 255, 255, 5),
          "restored parent clip still excludes right half");
  }
  if (px) free(_Take(px));
}

static void test_clip_wstar(void) {
  /* W* (even-odd) with an overlapping self-intersecting region. Two rects
   * overlap in the middle; even-odd clip keeps the union except the overlap.
   * Draw two 200x200 rects overlapping 100px. Clip region = union minus
   * overlap. Then fill whole page red. */
  const char *__null_terminated content =
      "1 0 0 rg 0 0 200 200 re 100 0 200 200 re W* n 0 0 500 500 re f\n";
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  CHECK(render_content(content, 500, 500, &px, &w, &h));
  CHECK(px && w == 500 && h == 500, "W* render size");
  if (px && w == 500 && h == 500) {
    /* union area, non-overlap: user (50,50) -> fb x=50,y=450 */
    CHECK(rgb_near(pixel(px, w, 50, 450), 255, 0, 0, 5), "W* union red");
    /* overlap area: user (150,50) -> fb x=150,y=450 (both rects) */
    CHECK(rgb_near(pixel(px, w, 150, 450), 255, 255, 255, 5),
          "W* overlap clipped out");
    /* outside union stays white */
    CHECK(rgb_near(pixel(px, w, 450, 450), 255, 255, 255, 5),
          "W* outside white");
  }
  if (px) free(_Take(px));
}

/* A minimal PDF with /GS1 { /Type /ExtGState /BM /Multiply } in the page
 * resources and the content stream:
 *   0.5 0.5 0.5 rg 0 0 100 100 re f
 *   /GS1 gs
 *   1 0 0 rg 50 50 100 100 re f
 * i.e. gray rect (0..100) then red rect (50..150) blended with Multiply. */
static const unsigned char blend_pdf[] = {
  0x25,0x50,0x44,0x46,0x2d,0x31,0x2e,0x34,0x0a,0x31,0x20,0x30,
  0x20,0x6f,0x62,0x6a,0x0a,0x3c,0x3c,0x20,0x2f,0x54,0x79,0x70,
  0x65,0x20,0x2f,0x43,0x61,0x74,0x61,0x6c,0x6f,0x67,0x20,0x2f,
  0x50,0x61,0x67,0x65,0x73,0x20,0x32,0x20,0x30,0x20,0x52,0x20,
  0x3e,0x3e,0x0a,0x65,0x6e,0x64,0x6f,0x62,0x6a,0x0a,0x32,0x20,
  0x30,0x20,0x6f,0x62,0x6a,0x0a,0x3c,0x3c,0x20,0x2f,0x54,0x79,
  0x70,0x65,0x20,0x2f,0x50,0x61,0x67,0x65,0x73,0x20,0x2f,0x4b,
  0x69,0x64,0x73,0x20,0x5b,0x33,0x20,0x30,0x20,0x52,0x5d,0x20,
  0x2f,0x43,0x6f,0x75,0x6e,0x74,0x20,0x31,0x20,0x3e,0x3e,0x0a,
  0x65,0x6e,0x64,0x6f,0x62,0x6a,0x0a,0x33,0x20,0x30,0x20,0x6f,
  0x62,0x6a,0x0a,0x3c,0x3c,0x20,0x2f,0x54,0x79,0x70,0x65,0x20,
  0x2f,0x50,0x61,0x67,0x65,0x20,0x2f,0x50,0x61,0x72,0x65,0x6e,
  0x74,0x20,0x32,0x20,0x30,0x20,0x52,0x20,0x2f,0x4d,0x65,0x64,
  0x69,0x61,0x42,0x6f,0x78,0x20,0x5b,0x30,0x20,0x30,0x20,0x32,
  0x30,0x30,0x20,0x32,0x30,0x30,0x5d,0x20,0x2f,0x52,0x65,0x73,
  0x6f,0x75,0x72,0x63,0x65,0x73,0x20,0x3c,0x3c,0x20,0x2f,0x45,
  0x78,0x74,0x47,0x53,0x74,0x61,0x74,0x65,0x20,0x3c,0x3c,0x20,
  0x2f,0x47,0x53,0x31,0x20,0x3c,0x3c,0x20,0x2f,0x54,0x79,0x70,
  0x65,0x20,0x2f,0x45,0x78,0x74,0x47,0x53,0x74,0x61,0x74,0x65,
  0x20,0x2f,0x42,0x4d,0x20,0x2f,0x4d,0x75,0x6c,0x74,0x69,0x70,
  0x6c,0x79,0x20,0x3e,0x3e,0x20,0x3e,0x3e,0x20,0x3e,0x3e,0x20,
  0x2f,0x43,0x6f,0x6e,0x74,0x65,0x6e,0x74,0x73,0x20,0x34,0x20,
  0x30,0x20,0x52,0x20,0x3e,0x3e,0x0a,0x65,0x6e,0x64,0x6f,0x62,
  0x6a,0x0a,0x34,0x20,0x30,0x20,0x6f,0x62,0x6a,0x0a,0x3c,0x3c,
  0x20,0x2f,0x4c,0x65,0x6e,0x67,0x74,0x68,0x20,0x34,0x37,0x20,
  0x2f,0x46,0x69,0x6c,0x74,0x65,0x72,0x20,0x2f,0x46,0x6c,0x61,
  0x74,0x65,0x44,0x65,0x63,0x6f,0x64,0x65,0x20,0x3e,0x3e,0x0a,
  0x73,0x74,0x72,0x65,0x61,0x6d,0x0a,0x78,0x9c,0x33,0xd0,0x33,
  0x55,0x30,0x80,0xe2,0xa2,0x74,0x05,0x03,0x20,0x34,0x34,0x80,
  0xe0,0xa2,0x54,0x85,0x34,0x2e,0x7d,0xf7,0x60,0x43,0x85,0xf4,
  0x62,0x2e,0x43,0xb0,0x14,0x50,0x85,0xa9,0x01,0x08,0xa1,0xa8,
  0x01,0x00,0xe1,0x9b,0x0e,0x37,0x0a,0x65,0x6e,0x64,0x73,0x74,
  0x72,0x65,0x61,0x6d,0x0a,0x65,0x6e,0x64,0x6f,0x62,0x6a,0x0a,
  0x78,0x72,0x65,0x66,0x0a,0x30,0x20,0x35,0x0a,0x30,0x30,0x30,
  0x30,0x30,0x30,0x30,0x30,0x30,0x30,0x20,0x36,0x35,0x35,0x33,
  0x35,0x20,0x66,0x20,0x0a,0x30,0x30,0x30,0x30,0x30,0x30,0x30,
  0x30,0x30,0x39,0x20,0x30,0x30,0x30,0x30,0x30,0x20,0x6e,0x20,
  0x0a,0x30,0x30,0x30,0x30,0x30,0x30,0x30,0x30,0x35,0x38,0x20,
  0x30,0x30,0x30,0x30,0x30,0x20,0x6e,0x20,0x0a,0x30,0x30,0x30,
  0x30,0x30,0x30,0x30,0x31,0x31,0x35,0x20,0x30,0x30,0x30,0x30,
  0x30,0x20,0x6e,0x20,0x0a,0x30,0x30,0x30,0x30,0x30,0x30,0x30,
  0x32,0x37,0x38,0x20,0x30,0x30,0x30,0x30,0x30,0x20,0x6e,0x20,
  0x0a,0x74,0x72,0x61,0x69,0x6c,0x65,0x72,0x0a,0x3c,0x3c,0x20,
  0x2f,0x53,0x69,0x7a,0x65,0x20,0x35,0x20,0x2f,0x52,0x6f,0x6f,
  0x74,0x20,0x31,0x20,0x30,0x20,0x52,0x20,0x3e,0x3e,0x0a,0x73,
  0x74,0x61,0x72,0x74,0x78,0x72,0x65,0x66,0x0a,0x33,0x39,0x36,
  0x0a,0x25,0x25,0x45,0x4f,0x46,0x0a,
};
static const size_t blend_pdf_size = 559;

static int render_pdf_data(const uint8_t *__counted_by(sz) pdf, size_t sz,
                           uint8_t *_Owned _Nullable *out_px, uint32_t *out_w,
                           uint32_t *out_h) {
  npdf_document_out _doc_out = {0};
  npdf_document *__single _Owned _Nullable doc = NULL;
  if (!npdf_document_open(pdf, sz, &_doc_out)) {
    npdf_document *_Owned _Nullable stale = _Take(_doc_out.doc);
    if (stale) npdf_document_close(stale);
    return 0;
  }
  doc = _Take(_doc_out.doc);
  if (!doc) return 0;
  npdf_value page;
  npdf_value_init(&page);
  npdf_document_get_page(doc, 0, &page);
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t psz = 0;
  if (!npdf_page_render(doc, &page, 1.0, &px, &w, &h, &psz)) {
    if (px) free(_Take(px));
    npdf_value_destroy(&page);
    npdf_document_close(doc);
    return 0;
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  if (px) {
    if (*out_px) free(_Take(*out_px));
    *out_px = _Take(px);
    *out_w = w;
    *out_h = h;
    return 1;
  }
  return 0;
}

static void test_blend_multiply(void) {
  /* Gray rect (127) in 0..100, then red (255,0,0) in 50..150 with /Multiply.
   * Overlap -> (127,0,0). User (75,75) -> fb x=75, y=200-75=125. */
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  const uint8_t *__bidi_indexable blend_v =
      npdf_bytes_view(blend_pdf, blend_pdf_size);
  CHECK(render_pdf_data(blend_v, blend_pdf_size, &px, &w, &h));
  CHECK(px && w == 200 && h == 200, "blend render size");
  if (px && w == 200 && h == 200) {
    uint32_t overlap = pixel(px, w, 75, 125);
    CHECK(rgb_near(overlap, 127, 0, 0, 6), "multiply overlap = gray*red");
    uint32_t gray_only = pixel(px, w, 25, 175);
    CHECK(rgb_near(gray_only, 127, 127, 127, 6), "gray-only unchanged");
    uint32_t red_only = pixel(px, w, 125, 75);
    CHECK(rgb_near(red_only, 255, 0, 0, 6), "red-only unchanged");
  }
  if (px) free(_Take(px));
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
__unsafe static int pdf_appendf(uint8_t *__counted_by(cap) buf, size_t cap,
                                size_t *len, const char *format, ...) {
  if (!buf || !len || *len >= cap) return 0;
  va_list args;
  va_start(args, format);
  int count = vsnprintf((char *)buf + *len, cap - *len, format, args);
  va_end(args);
  if (count < 0 || (size_t)count >= cap - *len) return 0;
  *len += (size_t)count;
  return 1;
}

static int pdf_append_bytes(uint8_t *__counted_by(cap) buf,
                                     size_t cap, size_t *len,
                                     const uint8_t *bytes, size_t count) {
  if (!buf || !len || !bytes || count > cap - *len) return 0;
  npdf_memcpy_bytes(buf + *len, bytes, count);
  *len += count;
  return 1;
}

static size_t build_affine_image_pdf(
    uint8_t *__counted_by(capacity) pdf, size_t capacity) {
  const char content[] = "q 40 20 -20 40 40 20 cm /Im1 Do Q\n";
  static const uint8_t image[] = {
      255, 0,   0,   0,   255, 0, /* red, green */
      0,   0,   255, 255, 255, 255 /* blue, white */
  };
  size_t len = 0;
  size_t offset[6] = {0};
  if (!pdf_appendf(pdf, capacity, &len, "%%PDF-1.4\n")) return 0;
  offset[1] = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"))
    return 0;
  offset[2] = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\n"
                   "endobj\n"))
    return 0;
  offset[3] = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "3 0 obj\n<< /Type /Page /Parent 2 0 R "
                   "/MediaBox [0 0 100 100] "
                   "/Resources << /XObject << /Im1 5 0 R >> >> "
                   "/Contents 4 0 R >>\nendobj\n"))
    return 0;
  offset[4] = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "4 0 obj\n<< /Length %zu >>\nstream\n",
                   strlen(content)) ||
      !pdf_append_bytes(pdf, capacity, &len,
                        (const uint8_t *)content, strlen(content)) ||
      !pdf_appendf(pdf, capacity, &len, "endstream\nendobj\n"))
    return 0;
  offset[5] = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "5 0 obj\n<< /Type /XObject /Subtype /Image /Width 2 "
                   "/Height 2 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
                   "/Length %zu >>\nstream\n",
                   sizeof(image)) ||
      !pdf_append_bytes(pdf, capacity, &len, image, sizeof(image)) ||
      !pdf_appendf(pdf, capacity, &len, "\nendstream\nendobj\n"))
    return 0;

  size_t xref = len;
  if (!pdf_appendf(pdf, capacity, &len,
                   "xref\n0 6\n0000000000 65535 f \n"))
    return 0;
  for (size_t i = 1; i < 6; ++i) {
    if (!pdf_appendf(pdf, capacity, &len, "%010zu 00000 n \n", offset[i]))
      return 0;
  }
  if (!pdf_appendf(pdf, capacity, &len,
                   "trailer\n<< /Size 6 /Root 1 0 R >>\n"
                   "startxref\n%zu\n%%%%EOF\n",
                   xref))
    return 0;
  return len;
}

static void test_affine_image(void) {
  /* A 2x2 RGB image is transformed into a rotated/sheared parallelogram.
   * Sampling the center of each source quadrant checks inverse mapping in
   * both axes; an outside point catches accidental bbox-only painting. */
  uint8_t pdf[2048];
  size_t pdf_size = build_affine_image_pdf(pdf, sizeof(pdf));
  CHECK(pdf_size > 0, "build affine image PDF");
  if (pdf_size == 0) return;

  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  const uint8_t *__bidi_indexable pdf_v = npdf_bytes_view(pdf, pdf_size);
  CHECK(render_pdf_data(pdf_v, pdf_size, &px, &w, &h));
  CHECK(px && w == 100 && h == 100, "affine image render size");
  if (px && w == 100 && h == 100) {
    CHECK(rgb_near(pixel(px, w, 35, 45), 255, 0, 0, 5),
          "affine top-left red");
    CHECK(rgb_near(pixel(px, w, 55, 35), 0, 255, 0, 5),
          "affine top-right green");
    CHECK(rgb_near(pixel(px, w, 45, 65), 0, 0, 255, 5),
          "affine bottom-left blue");
    CHECK(rgb_near(pixel(px, w, 65, 55), 255, 255, 255, 5),
          "affine bottom-right white");
    CHECK(rgb_near(pixel(px, w, 10, 10), 255, 255, 255, 5),
          "outside affine image stays white");
  }
  if (px) free(_Take(px));
}

int main(void) {
  test_clip_rect();
  test_clip_intersect();
  test_clip_q_restore();
  test_clip_wstar();
  test_blend_multiply();
  test_affine_image();

  if (failures == 0) {
    printf("render clip smoke: OK\n");
  } else {
    printf("render clip smoke: %d failure(s)\n", failures);
  }
  return failures == 0 ? 0 : 1;
}
