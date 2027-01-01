/* SPDX-License-Identifier: Apache-2.0
 * FDF export and import, and signing with a certificate file, visibly and into
 * a form's own signature field.
 *
 * Fixtures: tests/fixtures/forms/fields.pdf (scripts/gen-forms-fixture.py) and
 * signer.p12, a throwaway key and certificate with the password "test".
 * With an argument, saves the PDFs there for a look in other viewers.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"
#include "npdf-sign-pkcs12.h"
#include "sign_cms_helper.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                 \
  } while (0)

static int read_file(const char *path, npdf_font_blob *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long end = ftell(f);
  rewind(f);
  size_t size = end > 0 ? (size_t)end : 0;
  uint8_t *b = (uint8_t *)malloc(size ? size : 1);
  size_t got = b ? fread(b, 1, size, f) : 0;
  fclose(f);
  if (!b || got != size || !size) {
    free(b);
    return 0;
  }
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

static void save(const char *_Nullable dir, const char *__null_terminated _Noescape name,
                 const uint8_t *__counted_by(size) data, size_t size) {
  if (!dir) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.pdf", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(data, 1, size, f);
  fclose(f);
}

static int has(const char *_Nullable text, const char *want) {
  int found = text && strstr(text, want) != NULL;
  if (!found) fprintf(stderr, "missing: %s\n", want);
  return found;
}

static int value_is(npdf_document *doc, const char *name, const char *want) {
  for (uint32_t i = 0; i < npdf_document_form_field_count(doc); ++i) {
    npdf_form_field_info f;
    if (!npdf_document_get_form_field(doc, i, &f) || strcmp(f.name, name)) continue;
    if (!strcmp(f.value, want)) return 1;
    fprintf(stderr, "%s = \"%s\"\n", name, f.value);
    return 0;
  }
  return 0;
}

static const char kFdf[] =
    "%FDF-1.2\n"
    "4 0 obj (indirect \\(value\\)) endobj\n"
    "1 0 obj <</FDF <</Fields [2 0 R <</T(agree)/V/Off>> <</T(list)/V[(two)(three)]>>\n"
    "  <</T(note)/V<FEFF65E5672C>>> <</T(nobody)/V(x)>> <</T(push)/V(x)>>\n"
    "  <</T(sign here)/V(x)>> ]>>>> endobj\n"
    "2 0 obj <</T(name)/V 4 0 R>> endobj\n"
    "trailer <</Root 1 0 R>>\n%%EOF\n";

static void check_fdf(void) {
  npdf_font_blob pdf = {0};
  if (!read_file("tests/fixtures/forms/fields.pdf", &pdf) || !pdf.data) {
    CHECK(!"fixture");
    free(_Take(pdf.data));
    return;
  }
  char *_Owned _Nullable __null_terminated fdf = NULL;
  npdf_document_out opened = {0};
  CHECK(npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    fdf = npdf_document_export_fdf(doc, "fields.pdf");
    npdf_document_close(doc);
  }
  CHECK(has(fdf, "/F <6669656C64732E706466>"));
  CHECK(has(fdf, "/T <6E616D65> /V <61202862")); /* name: a (b... */
  CHECK(has(fdf, "/V <73747265616D2074657874>")); /* a stream */
  CHECK(has(fdf, "/V [<6F6E65> <7468726565>]"));
  CHECK(has(fdf, "/V /Yes"));
  CHECK(fdf && !strstr(fdf, "/V /X") && !strstr(fdf, "736563726574")); /* push, secret */

  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    uint32_t filled = 9, skipped = 9;
    CHECK(npdf_writer_load_existing(w, pdf.data, pdf.size));
    CHECK(!npdf_writer_import_fdf(w, (const uint8_t *)"%PDF-1.4", 8, &filled, &skipped));
    CHECK(filled == 0 && skipped == 0);
    static const char endless[] =
        "%FDF-1.2\n1 0 obj <</FDF <</Fields [2 0 R]>>>> endobj\n"
        "2 0 obj <</T(name)/V(x)/Kids [2 0 R 2 0 R]>> endobj\ntrailer <</Root 1 0 R>>\n";
    CHECK(!npdf_writer_import_fdf(w, (const uint8_t *)endless, sizeof(endless) - 1, &filled,
                                  &skipped));
    CHECK(filled == 0 && skipped == 0);
    CHECK(npdf_writer_import_fdf(w, (const uint8_t *)kFdf, sizeof(kFdf) - 1, &filled,
                                 &skipped));
    CHECK(filled == 4 && skipped == 3);
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t size = 0;
    CHECK(npdf_writer_write_incremental(w, &out, &size));
    npdf_writer_destroy(w);
    if (out) {
      npdf_document_out reopened = {0};
      CHECK(npdf_document_open(npdf_bytes_view(out, size), size, &reopened));
      npdf_document *_Owned _Nullable after = _Take(reopened.doc);
      if (after) {
        CHECK(value_is(after, "name", "indirect (value)"));
        CHECK(value_is(after, "note", "\xe6\x97\xa5\xe6\x9c\xac"));
        CHECK(value_is(after, "agree", "Off"));
        CHECK(value_is(after, "secret", "not exported"));
        char *_Owned _Nullable __null_terminated again = npdf_document_export_fdf(after, NULL);
        CHECK(has(again, "/V [<74776F> <7468726565>]"));
        free(again);
        npdf_document_close(after);
      }
    }
    free(out);
  }
  /* What was exported fills the same form again. */
  npdf_writer *_Owned _Nullable back = npdf_writer_create();
  if (back && fdf) {
    uint32_t filled = 0, skipped = 9;
    size_t n = strlen(fdf);
    const uint8_t *__bidi_indexable bytes = npdf_bytes_view(__null_terminated_to_indexable(fdf), n);
    CHECK(npdf_writer_load_existing(back, pdf.data, pdf.size));
    CHECK(npdf_writer_import_fdf(back, bytes, n, &filled, &skipped));
    CHECK(filled == 4 && skipped == 0);
  }
  if (back) npdf_writer_destroy(back);
  free(fdf);
  free(_Take(pdf.data));
}

static const char kXfdf[] =
    "\xEF\xBB\xBF<?xml version='1.0'?><xfdf xmlns='http://ns.adobe.com/xfdf/' xml:space='preserve'>"
    "<annots/><fields><field name='name'><value>a &lt;b&gt;\n c</value></field>"
    "<field name='agree'><value>Off</value></field>"
    "<field name='list'><value>two</value><value>three</value></field>"
    "<field name='note'><value>\xe6\x97\xa5\xe6\x9c\xac</value></field>"
    "<field name='no'><field name='body'><value>x</value></field></field>"
    "<field name='push'><value>x</value></field></fields></xfdf>";

static void check_xfdf(void) {
  npdf_font_blob pdf = {0};
  if (!read_file("tests/fixtures/forms/fields.pdf", &pdf) || !pdf.data) {
    CHECK(!"fixture");
    free(_Take(pdf.data));
    return;
  }
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    uint32_t filled = 9, skipped = 9;
    CHECK(npdf_writer_load_existing(w, pdf.data, pdf.size));
    static const char other[] = "<fdf><fields><field name='name'><value>x</value></field></fields></fdf>";
    CHECK(!npdf_writer_import_fdf(w, (const uint8_t *)other, sizeof(other) - 1, &filled, &skipped));
    CHECK(filled == 0 && skipped == 0);
    CHECK(npdf_writer_import_fdf(w, (const uint8_t *)kXfdf, sizeof(kXfdf) - 1, &filled, &skipped));
    CHECK(filled == 4 && skipped == 2);
    CHECK(npdf_writer_write_incremental(w, &out, &size));
    npdf_writer_destroy(w);
  }
  char *_Owned _Nullable __null_terminated xfdf = NULL;
  if (out) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, size), size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      CHECK(value_is(doc, "name", "a <b>\n c"));
      CHECK(value_is(doc, "note", "\xe6\x97\xa5\xe6\x9c\xac"));
      CHECK(value_is(doc, "agree", "Off"));
      xfdf = npdf_document_export_xfdf(doc, "a \"b\" & c.pdf");
      npdf_document_close(doc);
    }
  }
  free(out);
  CHECK(has(xfdf, "<f href=\"a &quot;b&quot; &amp; c.pdf\"/>"));
  CHECK(has(xfdf, "<field name=\"name\"><value>a &lt;b&gt;\n c</value></field>"));
  CHECK(has(xfdf, "<value>two</value><value>three</value></field>"));
  CHECK(xfdf && !strstr(xfdf, "secret"));
  npdf_writer *_Owned _Nullable back = npdf_writer_create();
  if (back && xfdf) {
    uint32_t filled = 0, skipped = 9;
    size_t n = strlen(xfdf);
    CHECK(npdf_writer_load_existing(back, pdf.data, pdf.size));
    CHECK(npdf_writer_import_fdf(back, npdf_bytes_view(__null_terminated_to_indexable(xfdf), n), n,
                                 &filled, &skipped));
    CHECK(filled == 4 && skipped == 0);
  }
  if (back) npdf_writer_destroy(back);
  free(xfdf);
  free(_Take(pdf.data));
}

/* Fields inside other fields are nested in XFDF. */
static void check_xfdf_nesting(void) {
  static const char form[] =
      "%PDF-1.4\n1 0 obj <</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[3 0 R 6 0 R 7 0 R]>>>> endobj\n"
      "2 0 obj <</Type/Pages/Kids[]/Count 0>> endobj\n"
      "3 0 obj <</T(a)/FT/Tx/Kids[4 0 R 5 0 R]>> endobj\n"
      "4 0 obj <</T(b)/Parent 3 0 R/V(one)>> endobj\n"
      "5 0 obj <</T(c)/Parent 3 0 R/V(two)>> endobj\n"
      "6 0 obj <</T(ab)/FT/Tx/V(three)>> endobj\n"
      "7 0 obj <</T(d)/FT/Btn/V/On>> endobj\n"
      "trailer <</Root 1 0 R/Size 8>>\n%%EOF\n";
  npdf_document_out opened = {0};
  CHECK(npdf_document_open((const uint8_t *)form, sizeof(form) - 1, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return;
  char *_Owned _Nullable __null_terminated xfdf = npdf_document_export_xfdf(doc, NULL);
  CHECK(has(xfdf, "<fields>\n<field name=\"a\"><field name=\"b\"><value>one</value></field>\n"
                  "<field name=\"c\"><value>two</value></field></field>\n"
                  "<field name=\"ab\"><value>three</value></field>\n"
                  "<field name=\"d\"><value>On</value></field>\n</fields>\n</xfdf>\n"));
  free(xfdf);
  npdf_document_close(doc);
}

/* Pixels that are not white in a rectangle of the first page, given in points
 * from the bottom left of the 300 x 300 page. */
static size_t ink(npdf_document *doc, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  npdf_render_context *ctx = npdf_render_context_create(doc, 8u << 20);
  if (!ctx) return 0;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0, count = 0;
  npdf_render_context_page(ctx, 0, 1.0, 0, NPDF_PIXEL_FORMAT_RGB, &px, &w, &h, &size);
  if (px && w == 300 && h == 300) {
    const uint8_t *__bidi_indexable v = npdf_bytes_view(px, size);
    for (uint32_t y = 300 - y1; y < 300 - y0; ++y)
      for (uint32_t x = x0; x < x1; ++x) count += v[((size_t)y * w + x) * 3] < 128;
  }
  free(px);
  npdf_render_context_destroy(ctx);
  return count;
}

/* The four numbers of the last /ByteRange. */
static int byte_range(const uint8_t *__counted_by(size) pdf, size_t size,
                      size_t *__counted_by(4) br) {
  size_t at = 0;
  for (size_t i = 0; i + 12 < size; ++i)
    if (npdf_memcmp_bytes(pdf + i, "/ByteRange [", 12) == 0) at = i + 12;
  for (size_t k = 0; at && k < 4; ++k) {
    while (at < size && pdf[at] == ' ') ++at;
    for (br[k] = 0; at < size && pdf[at] >= '0' && pdf[at] <= '9'; ++at)
      br[k] = br[k] * 10 + (size_t)(pdf[at] - '0');
  }
  return at != 0;
}

/* The helper is plain C. */
__unsafe static int verifies(const uint8_t *__counted_by(size) pdf, size_t size,
                             const size_t *__counted_by(4) br) {
  sign_helper_expect_signer("\xe5\xb1\xb1\xe7\x94\xb0 \xe5\xa4\xaa\xe9\x83\x8e");
  return sign_helper_verify_pdf(pdf, size, br);
}

static void check_sign(const char *_Nullable dir) {
  npdf_font_blob pdf = {0}, p12 = {0}, font = {0};
  if (!read_file("tests/fixtures/forms/fields.pdf", &pdf) || !pdf.data ||
      !read_file("tests/fixtures/forms/signer.p12", &p12) || !p12.data ||
      !read_file("fonts/noto-sans-jp/NotoSansJP-Regular.otf", &font) || !font.data) {
    CHECK(!"fixture");
    free(_Take(pdf.data));
    free(_Take(p12.data));
    free(_Take(font.data));
    return;
  }
  /* 0: the form's field, 1: its field with a separate widget, 2: a new place on
   * the page, 3: invisible */
  static const char *const names[4] = {"sign here", "split", "new", "hidden"};
  static const char *const files[4] = {"signed-field", "signed-split", "signed-new",
                                       "signed-hidden"};
  static const uint32_t boxes[4][4] = {
      {10, 60, 210, 120}, {10, 10, 110, 50}, {170, 200, 290, 260}, {170, 200, 290, 260}};
  for (int k = 0; k < 4; ++k) {
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (!w) break;
    CHECK(npdf_writer_load_existing(w, pdf.data, pdf.size));
    npdf_signature_options o = {0};
    o.field_name = names[k];
    o.reason = "Approved";
    o.location = k == 0 ? "\xe6\x9d\xb1\xe4\xba\xac" : "Tokyo";
    o.signing_time = "D:20260102030405Z";
    if (k == 0) o.font = npdf_writer_add_unicode_font(w, "NotoSansJP", font.data, font.size);
    if (k == 1) o.text = "Signed\nby hand";
    if (k == 2)
      for (int i = 0; i < 4; ++i) o.rect[i] = boxes[k][i];
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t size = 0;
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) ==
          NPDF_SIGN_OK);
    npdf_writer_destroy(w);
    if (!out) continue;
    CHECK(size < pdf.size + 60000);
    save(dir, files[k], npdf_bytes_view(out, size), size);
    size_t br[4] = {0, 0, 0, 0};
    CHECK(byte_range(npdf_bytes_view(out, size), size, br) && br[2] + br[3] == size);
    int valid = verifies(npdf_bytes_view(out, size), size, br);
    CHECK(valid);
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, size), size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      CHECK(npdf_document_form_field_count(doc) == (k < 2 ? 8u : 9u));
      size_t dark = ink(doc, boxes[k][0], boxes[k][1], boxes[k][2], boxes[k][3]);
      printf("%s: %zu bytes, ink %zu\n", files[k], size, dark);
      CHECK(k == 3 ? dark == 0 : dark > 40);
      npdf_document_close(doc);
    }
    /* A signed field is not signed again; another one can be. */
    npdf_writer *_Owned _Nullable second = npdf_writer_create();
    if (second) {
      CHECK(npdf_writer_load_existing(second, npdf_bytes_view(out, size), size));
      uint8_t *__single _Owned _Nullable twice = NULL;
      size_t twice_size = 0;
      CHECK(npdf_writer_sign_pkcs12(second, &o, p12.data, p12.size, "test", &twice,
                                    &twice_size) == NPDF_SIGN_BAD_OPTIONS);
      o.field_name = "second";
      o.font = 0;
      CHECK(npdf_writer_sign_pkcs12(second, &o, p12.data, p12.size, "test", &twice,
                                    &twice_size) == NPDF_SIGN_OK);
      if (twice) {
        /* The first signature still covers its part of the file. */
        valid = verifies(npdf_bytes_view(twice, twice_size), size, br);
        CHECK(valid);
        if (k == 0) save(dir, "signed-twice", npdf_bytes_view(twice, twice_size), twice_size);
      }
      free(twice);
      npdf_writer_destroy(second);
    }
    free(out);
  }

  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    CHECK(npdf_writer_load_existing(w, pdf.data, pdf.size));
    npdf_signature_options o = {0};
    o.field_name = "name"; /* a text field */
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t size = 0;
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) ==
          NPDF_SIGN_BAD_OPTIONS);
    o.field_name = "ok";
    o.signing_time = "yesterday";
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) ==
          NPDF_SIGN_BAD_OPTIONS);
    o.signing_time = NULL;
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "wrong", &out, &size) ==
          NPDF_SIGN_BAD_CERTIFICATE_FILE);
    CHECK(npdf_writer_sign_pkcs12(w, &o, pdf.data, pdf.size, "test", &out, &size) ==
          NPDF_SIGN_BAD_CERTIFICATE_FILE);
    CHECK(!out && size == 0);
    char name[256] = {0};
    CHECK(npdf_pkcs12_signer_name(p12.data, p12.size, "test", name) == NPDF_SIGN_OK);
    CHECK(memcmp(name, "\xe5\xb1\xb1\xe7\x94\xb0 \xe5\xa4\xaa\xe9\x83\x8e", 14) == 0);
    CHECK(npdf_pkcs12_signer_name(p12.data, p12.size, "wrong", name) ==
          NPDF_SIGN_BAD_CERTIFICATE_FILE);
    CHECK(!name[0]);
    /* The failures left the writer usable. */
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) ==
          NPDF_SIGN_OK);
    free(out);
    npdf_writer_destroy(w);
  }
  free(_Take(pdf.data));
  free(_Take(p12.data));
  free(_Take(font.data));
}

/* The same box on pages that are turned or cropped looks the same everywhere. */
static void check_page_geometry(const char *_Nullable dir) {
  npdf_font_blob pdf = {0}, p12 = {0};
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  if (!read_file("tests/fixtures/forms/page-geometry.pdf", &pdf) || !pdf.data ||
      !read_file("tests/fixtures/forms/signer.p12", &p12) || !p12.data) {
    CHECK(!"fixture");
    free(_Take(pdf.data));
    free(_Take(p12.data));
    return;
  }
  uint8_t *__single _Owned _Nullable first = NULL;
  size_t first_size = 0;
  for (uint32_t k = 0; k < 9; ++k) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(pdf.data, pdf.size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (!doc || !w) {
      if (doc) npdf_document_close(doc);
      if (w) npdf_writer_destroy(w);
      break;
    }
    npdf_page_view view = {0};
    CHECK(npdf_document_page_view(doc, k, &view));
    CHECK(!npdf_document_page_view(doc, 9, &(npdf_page_view){0}));
    npdf_document_close(doc);
    CHECK(view.width == 300 && view.height == 200);
    CHECK(view.rotation == (k < 8 ? (int)(k / 2) * 90 : 0));
    npdf_signature_options o = {0};
    o.field_name = "s";
    o.page_index = k;
    o.reason = "Approved";
    o.signing_time = "D:20260102030405Z";
    const double shown[4] = {20, 30, 170, 80};
    for (int i = 0; i < 4; i += 2) {
      const double *m = view.to_page;
      o.rect[i] = m[0] * shown[i] + m[2] * shown[i + 1] + m[4];
      o.rect[i + 1] = m[1] * shown[i] + m[3] * shown[i + 1] + m[5];
    }
    CHECK(npdf_writer_load_existing(w, pdf.data, pdf.size));
    CHECK(npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) ==
          NPDF_SIGN_OK);
    npdf_writer_destroy(w);
    if (!out) continue;
    char file[32];
    snprintf(file, sizeof(file), "geometry-%u", (unsigned)k);
    save(dir, file, npdf_bytes_view(out, size), size);
    npdf_document_out signed_out = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, size), size, &signed_out));
    npdf_document *_Owned _Nullable signed_doc = _Take(signed_out.doc);
    npdf_render_context *_Owned _Nullable c = NULL;
    if (signed_doc) c = npdf_render_context_create(signed_doc, 0);
    if (c) {
      uint8_t *__single _Owned _Nullable pixels = NULL;
      uint32_t pw = 0, ph = 0;
      size_t n = 0;
      CHECK(npdf_render_context_page(c, k, 1, 1000, NPDF_PIXEL_FORMAT_RGB, &pixels, &pw, &ph,
                                     &n));
      CHECK(pw == 300 && ph == 200 && n == 180000);
      if (pixels && n == 180000) {
        const uint8_t *__bidi_indexable v = npdf_bytes_view(pixels, n);
        size_t inside = 0, outside = 0, other = 0;
        for (size_t y = 0; y < 200; ++y)
          for (size_t x = 0; x < 300; ++x)
            if (v[(y * 300 + x) * 3] < 128) {
              if (x >= 20 && x < 170 && y >= 30 && y < 80) ++inside;
              else ++outside;
            }
        CHECK(inside > 200 && outside == 0);
        if (first && first_size == n) {
          const uint8_t *__bidi_indexable f = npdf_bytes_view(first, n);
          for (size_t i = 0; i < n; ++i)
            if (abs((int)v[i] - (int)f[i]) > 96) ++other;
          /* the last page has units of its own, and so smaller text */
          if (k < 8 && other > 60) {
            fprintf(stderr, "page %u: %zu samples differ\n", (unsigned)k, other);
            CHECK(!"looks the same");
          }
        }
      }
      if (k == 0) {
        free(first);
        first = NULL;
        if (pixels) first = _Take(pixels);
        first_size = n;
      }
      free(pixels);
      npdf_render_context_destroy(c);
    }
    if (signed_doc) npdf_document_close(signed_doc);
  }
  free(out);
  free(first);
  free(_Take(pdf.data));
  free(_Take(p12.data));
}

int main(int argc, char **argv) {
  check_fdf();
  check_xfdf();
  check_xfdf_nesting();
  check_page_geometry(argc > 1 ? argv[1] : NULL);
  check_sign(argc > 1 ? argv[1] : NULL);
  if (failures) fprintf(stderr, "%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
