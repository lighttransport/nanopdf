/* SPDX-License-Identifier: Apache-2.0
 * Making PDFs smaller: what goes, what stays, and what is refused.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-cff.h"
#include "npdf-content.h"
#include "npdf-document.h"
#include "npdf-jpeg-write.h"
#include "npdf-jpeg.h"
#include "npdf-render.h"
#include "npdf-shrink.h"
#include "npdf-text-util.h"
#include "npdf-type1.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

/* --- a small PDF, built by hand --- */

#define MAX_OBJECTS 32
typedef struct {
  npdf_buffer b;
  size_t offsets[MAX_OBJECTS];
  int count;
} file;

static void text(file *f, const char *__null_terminated _Noescape s) { npdf_buffer_puts(&f->b, s); }

static void number(file *f, long n) {
  char s[24];
  snprintf(s, sizeof(s), "%ld", n);
  npdf_buffer_puts(&f->b, s);
}

static void begin(file *f) {
  if (f->count == 0) text(f, "%PDF-1.4\n");
  f->offsets[f->count++] = f->b.size;
  number(f, f->count);
  text(f, " 0 obj\n");
}

static void object(file *f, const char *__null_terminated _Noescape body) {
  begin(f);
  text(f, body);
  text(f, "\nendobj\n");
}

/* `dict` without the brackets and /Length */
static void stream(file *f, const char *__null_terminated _Noescape dict,
                   const uint8_t *__counted_by(n) data, size_t n) {
  begin(f);
  text(f, "<<");
  text(f, dict);
  text(f, "/Length ");
  number(f, (long)n);
  text(f, ">>\nstream\n");
  npdf_buffer_append(&f->b, data, n);
  text(f, "\nendstream\nendobj\n");
}

static void content(file *f, const char *__null_terminated s) {
  size_t n = strlen(s);
  stream(f, "", npdf_bytes_view(__null_terminated_to_indexable(s), n), n);
}

static void finish(file *f, const char *__null_terminated _Noescape trailer) {
  size_t at = f->b.size;
  text(f, "xref\n0 ");
  number(f, f->count + 1);
  text(f, "\n0000000000 65535 f \n");
  for (int i = 0; i < f->count; ++i) {
    char line[32];
    snprintf(line, sizeof(line), "%010zu 00000 n \n", f->offsets[i]);
    text(f, line);
  }
  text(f, "trailer\n<</Size ");
  number(f, f->count + 1);
  text(f, trailer);
  text(f, ">>\nstartxref\n");
  number(f, (long)at);
  text(f, "\n%%EOF\n");
}

typedef struct {
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
  npdf_shrink_report report;
  int ok;
} result;

__unsafe static void shrink_bytes(const void *_Nullable data, size_t size,
                                  const npdf_shrink_options *_Nullable opt, result *r) {
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t n = 0;
  npdf_memset_bytes(r, 0, sizeof(*r));
  r->ok = npdf_shrink(npdf_bytes_view(data, size), size, opt, &out, &n, &r->report);
  r->size = n;
  r->data = NPDF_VIEW(uint8_t *, out, n);
}

__unsafe static void release(result *r) {
  free(r->data);
  r->size = 0;
  r->data = NULL;
}

__unsafe static void release_file(file *f) { free(f->b.data); }

__unsafe static int contains(const void *_Nullable data, size_t size,
                             const char *__null_terminated _Noescape s) {
  size_t n = strlen(s);
  const uint8_t *__bidi_indexable d = npdf_bytes_view(data, size);
  for (size_t i = 0; i + n <= size; ++i)
    if (memcmp(d + i, NPDF_VIEW(const char *, s, n), n) == 0) return 1;
  return 0;
}

__unsafe static uint64_t page_hash(const void *_Nullable data, size_t size) {
  npdf_document_out d = {0};
  uint64_t hash = 0;
  if (!npdf_document_open(npdf_bytes_view(data, size), size, &d) || !d.doc) return 0;
  uint8_t *__single _Owned _Nullable pixels = NULL;
  uint32_t w = 0, h = 0;
  size_t n = 0;
  npdf_render_context *_Owned _Nullable c = npdf_render_context_create(d.doc, 1u << 20);
  if (c && npdf_render_context_page(c, 0, 1.0, 0, NPDF_PIXEL_FORMAT_RGB, &pixels, &w, &h, &n)) {
    hash = 14695981039346656037ull;
    const uint8_t *__bidi_indexable p = npdf_bytes_view(pixels, n);
    for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 1099511628211ull;
  }
  free(pixels);
  if (c) npdf_render_context_destroy(c);
  npdf_document_close(d.doc);
  return hash;
}

/* The width of the only image of page 1, and whether it is a JPEG. */
__unsafe static int image_width(const result *r, int *jpeg) {
  npdf_document_out d = {0};
  int width = 0;
  *jpeg = 0;
  if (!npdf_document_open(npdf_bytes_view(r->data, r->size), r->size, &d) || !d.doc) return 0;
  npdf_object_list list = {0};
  npdf_document_objects(d.doc, &list);
  for (size_t i = 0; i < list.count; ++i) {
    npdf_resolved_object o;
    if (npdf_document_load_object(d.doc, (uint32_t)(list.keys[i] >> 32), 0, &o) &&
        o.value.kind == NPDF_VALUE_STREAM) {
      const npdf_value *dict = npdf_value_stream_dict_const(&o.value);
      const npdf_value *w = npdf_value_dict_get_const(dict, "Width");
      const npdf_value *filter = npdf_value_dict_get_const(dict, "Filter");
      if (w) {
        width = (int)npdf_value_as_integer(w);
        *jpeg = filter && npdf_value_name(filter) &&
                strcmp(npdf_value_name(filter), "DCTDecode") == 0;
      }
    }
    npdf_resolved_object_destroy(&o);
  }
  free(list.keys);
  npdf_document_close(d.doc);
  return width;
}

/* --- lossless --- */

#define PAGE                                                                        \
  "<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 4 0 R/Resources<<"      \
  "/XObject<</A 5 0 R/B 6 0 R>>/ExtGState<</G 9 0 R/H 10 0 R>>>>>>"

__unsafe static void check_lossless(void) {
  uint8_t pixels[40 * 40 * 3];
  for (int i = 0; i < 40 * 40 * 3; ++i) pixels[i] = (uint8_t)(i / 7 + i % 3 * 50);
  static const char kImage[] =
      "/Type/XObject/Subtype/Image/Width 40/Height 40/BitsPerComponent 8/ColorSpace/DeviceRGB";
  file f = {0};
  object(&f, "<</Type/Catalog/Pages 2 0 R/Metadata 8 0 R/Gone 99 0 R>>");
  object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  object(&f, PAGE);
  content(&f, "q 40 0 0 40 5 5 cm /A Do Q /G gs q 40 0 0 40 50 50 cm /B Do Q /H gs 0 0 9 9 re f");
  stream(&f, kImage, pixels, sizeof(pixels));
  stream(&f, kImage, pixels, sizeof(pixels)); /* the same again */
  object(&f, "(not used by anything)");
  content(&f, "<x:xmpmeta readable='yes'/>");
  object(&f, "<</Type/ExtGState/ca .5>>");
  object(&f, "<</Type/ExtGState/ca .5>>");
  object(&f, "<</Title(a \\(b\\) \\\\ \\r c)/X 0.123456789/Y -.5>>");
  finish(&f, "/Root 1 0 R/Info 11 0 R/ID[(first)(second)]");
  uint64_t before = page_hash(f.b.data, f.b.size);
  CHECK(before != 0);

  for (int classic = 0; classic < 2; ++classic) {
    npdf_shrink_options opt = {0};
    opt.classic = classic;
    result r;
    shrink_bytes(f.b.data, f.b.size, &opt, &r);
    CHECK(r.ok && !r.report.error && !r.report.unchanged);
    CHECK(r.size * 4 < f.b.size);
    CHECK(r.report.objects_in == 11);
    CHECK(r.report.merged == 2);
    CHECK(r.report.objects_out == 8);
    CHECK(page_hash(r.data, r.size) == before);
    CHECK(contains(r.data, r.size, "/ObjStm") == !classic);
    CHECK(contains(r.data, r.size, classic ? "%PDF-1.4" : "%PDF-1.5"));
    CHECK(contains(r.data, r.size, "readable='yes'"));
    CHECK(contains(r.data, r.size, "/ID[(first)("));
    CHECK(!contains(r.data, r.size, "(second)"));
    CHECK(!contains(r.data, r.size, "not used"));

    npdf_document_out d = {0};
    npdf_value info;
    npdf_value_init(&info);
    CHECK(npdf_document_open(npdf_bytes_view(r.data, r.size), r.size, &d) && d.doc);
    if (d.doc && npdf_document_get_info(d.doc, &info)) {
      const npdf_value *title = npdf_value_dict_get_const(&info, "Title");
      CHECK(title && npdf_value_string_size(title) == 11 &&
            memcmp(npdf_bytes_view(npdf_value_string_data(title), 11), "a (b) \\ \r c", 11) == 0);
      CHECK(npdf_dict_number(&info, "X", 0) == 0.123456789);
      CHECK(npdf_dict_number(&info, "Y", 0) == -0.5);
    } else {
      CHECK(!"no /Info");
    }
    npdf_value_destroy(&info);
    if (d.doc) npdf_document_close(d.doc);

    /* a second time there is nothing left to do */
    result again;
    shrink_bytes(r.data, r.size, &opt, &again);
    CHECK(again.ok && again.size <= r.size && again.report.merged == 0);
    release(&again);
    release(&r);
  }
  release_file(&f);
}

/* Streams with nothing in them, packed and not. */
__unsafe static void check_empty(void) {
  static const uint8_t kNothing[] = {0x78, 0x9C, 0x03, 0, 0, 0, 0, 1};
  file f = {0};
  object(&f, "<</Type/Catalog/Pages 2 0 R/A 5 0 R/B 6 0 R>>");
  object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  object(&f, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 9 9]/Contents 4 0 R>>");
  stream(&f, "/Filter/FlateDecode", kNothing, sizeof(kNothing));
  stream(&f, "/Subtype/Form/Filter/ASCIIHexDecode", npdf_bytes_view(">", 1), 1);
  stream(&f, "", kNothing, 0);
  finish(&f, "/Root 1 0 R");
  for (int dpi = 0; dpi < 2; ++dpi) {
    npdf_shrink_options opt = {0};
    opt.image_dpi = dpi;
    result r;
    shrink_bytes(f.b.data, f.b.size, &opt, &r);
    CHECK(r.ok && r.report.objects_out == 6);
    CHECK(page_hash(r.data, r.size) == page_hash(f.b.data, f.b.size));
    release(&r);
  }
  release_file(&f);
}

/* --- images --- */

/* A square image that a form draws at `drawn` points. A photo has smooth colors
 * with a little noise; otherwise it is a sharp pattern. An annotation, if asked
 * for, draws the image too. */
static void image_file(file *f, int side, int photo, int drawn, int annotation,
                                const char *__null_terminated _Noescape extra) {
  size_t n = (size_t)side * (size_t)side * 3;
  uint8_t *data = (uint8_t *)malloc(n);
  if (!data) return;
  uint8_t *__bidi_indexable p = npdf_mut_bytes_view(data, n);
  uint32_t seed = 1;
  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x)
      for (int c = 0; c < 3; ++c) {
        seed = seed * 1103515245u + 12345u;
        double v = photo ? 128 + 90 * sin(x * 0.02 + c) * cos(y * 0.03) + (double)(seed >> 28)
                         : (x / 16 + y / 16) % 2 * 255;
        p[((size_t)y * (size_t)side + (size_t)x) * 3 + (size_t)c] = (uint8_t)v;
      }
  char line[400];
  object(f, "<</Type/Catalog/Pages 2 0 R>>");
  object(f, "<</Type/Pages/Kids[3 0 R]/Count 1/Resources<</XObject<</Fm 6 0 R>>>>>>");
  object(f, annotation ? "<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 4 0 R/Annots["
                         "<</Type/Annot/Subtype/Stamp/Rect[0 0 9 9]/AP<</N 7 0 R>>>>]>>"
                       : "<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 4 0 R>>");
  content(f, "q 1 0 0 1 5 5 cm q 9 0 0 9 0 0 cm Q /Fm Do Q");
  snprintf(line, sizeof(line),
           "/Type/XObject/Subtype/Image/Width %d/Height %d/BitsPerComponent 8/ColorSpace/DeviceRGB",
           side, side);
  begin(f);
  text(f, "<<");
  text(f, line);
  text(f, extra);
  text(f, "/Length ");
  number(f, (long)n);
  text(f, ">>\nstream\n");
  npdf_buffer_append(&f->b, p, n);
  text(f, "\nendstream\nendobj\n");
  /* the form's matrix doubles the size */
  begin(f);
  snprintf(line, sizeof(line), "%3d 0 0 %3d 0 0 cm /Im Do", drawn / 2, drawn / 2);
  text(f, "<</Type/XObject/Subtype/Form/BBox[0 0 99 99]/Matrix[2 0 0 2 0 0]"
          "/Resources<</XObject<</Im 5 0 R>>>>/Length ");
  number(f, (long)strlen(line));
  text(f, ">>\nstream\n");
  text(f, line);
  text(f, "\nendstream\nendobj\n");
  static const char kDraw[] = "9 0 0 9 0 0 cm /Im Do";
  stream(f, "/Type/XObject/Subtype/Form/BBox[0 0 9 9]/Resources<</XObject<</Im 5 0 R>>>>",
         npdf_bytes_view(kDraw, sizeof(kDraw) - 1), sizeof(kDraw) - 1);
  finish(f, "/Root 1 0 R");
  free(data);
}

/* The image's width after shrinking to 144 dpi, that is 2 pixels per point. */
__unsafe static int width_after(int side, int photo, int drawn, int annotation,
                                const char *__null_terminated _Noescape extra, int *jpeg) {
  file f = {0};
  result r;
  npdf_shrink_options opt = {0};
  opt.image_dpi = 144;
  image_file(&f, side, photo, drawn, annotation, extra);
  shrink_bytes(f.b.data, f.b.size, &opt, &r);
  CHECK(r.ok);
  int width = image_width(&r, jpeg);
  CHECK(r.report.images_reduced == (size_t)(width != side || *jpeg));
  CHECK(page_hash(r.data, r.size) != 0);
  release(&r);
  release_file(&f);
  return width;
}

__unsafe static void check_images(void) {
  int jpeg = 0;
  /* drawn at 50 points: 100 pixels are enough */
  CHECK(width_after(300, 1, 50, 0, "", &jpeg) == 100 && jpeg);
  /* sharp patterns stay free of JPEG's artifacts */
  CHECK(width_after(320, 0, 80, 0, "", &jpeg) == 160 && !jpeg);
  /* no more pixels than needed, but a photo */
  CHECK(width_after(100, 1, 50, 0, "", &jpeg) == 100 && jpeg);
  /* only a little more than needed */
  CHECK(width_after(120, 0, 50, 0, "", &jpeg) == 120 && !jpeg);
  /* drawn by an annotation as well, at a size not looked into */
  CHECK(width_after(300, 1, 50, 1, "", &jpeg) == 300 && !jpeg);
  /* a range of colors is transparent */
  CHECK(width_after(300, 1, 50, 0, "/Mask[0 9 0 9 0 9]", &jpeg) == 300 && !jpeg);
  CHECK(width_after(300, 1, 50, 0, "/Decode[1 0 1 0 1 0]", &jpeg) == 300 && !jpeg);

  /* the encoder on its own: sizes that do not fill the last block */
  static uint8_t pixels[37 * 21 * 3];
  for (int channels = 1; channels <= 3; channels += 2)
    for (int half = 0; half < 2; ++half) {
      size_t n = (size_t)(37 * 21 * channels), size = 0;
      for (size_t i = 0; i < n; ++i) pixels[i] = (uint8_t)(i / (size_t)channels % 37 * 5 + i / 111);
      npdf_flate_out out = {0};
      CHECK(npdf_jpeg_encode(pixels, n, 37, 21, channels, 95, half, &out));
      int w = 0, h = 0, c = 0;
      uint8_t *__single _Owned _Nullable back =
          npdf_jpeg_decode(npdf_bytes_view(out.data, out.size), out.size, 1, &size, &w, &h, &c);
      CHECK(back && w == 37 && h == 21 && c == channels && size == n);
      const uint8_t *__bidi_indexable b = npdf_bytes_view(back, size);
      int worst = 0;
      for (size_t i = 0; back && i < n; ++i) worst = abs(b[i] - pixels[i]) > worst ? abs(b[i] - pixels[i]) : worst;
      CHECK(worst < 24);
      free(back);
      free(out.data);
      npdf_flate_out bad = {0};
      CHECK(!npdf_jpeg_encode(pixels, n - 1, 37, 21, channels, 95, half, &bad));
    }
}

/* --- what is refused, and data that is easy to damage --- */

__unsafe static void check_refused(const char *__null_terminated _Noescape body,
                                   const char *__null_terminated _Noescape trailer,
                                   const char *__null_terminated _Noescape reason) {
  file f = {0};
  result r;
  object(&f, "<</Type/Catalog/Pages 2 0 R/Extra 5 0 R>>");
  object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  object(&f, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 9 9]/Contents 4 0 R>>");
  content(&f, "0 0 5 5 re f");
  object(&f, body);
  finish(&f, trailer);
  shrink_bytes(f.b.data, f.b.size, NULL, &r);
  CHECK(!r.ok && !r.data && r.report.error && strcmp(r.report.error, reason) == 0);
  release(&r);
  release_file(&f);
}

/* A damaged file whose trailer points to no catalog: the pages must stay all the same. */
__unsafe static void check_wrong_root(void) {
  file f = {0};
  result r;
  object(&f, "<</Type/Catalog/Pages 2 0 R>>");
  object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  object(&f, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 9 9]/Contents 4 0 R>>");
  content(&f, "0 0 5 5 re f                                                                      ");
  object(&f, "<</Title(Not the catalog)>>");
  finish(&f, "/Root 0 0 R/Info 5 0 R");
  /* Lose the xref table too: only then does the loader look for a catalog. */
  uint8_t *__bidi_indexable d = npdf_mut_bytes_view(f.b.data, f.b.size);
  for (size_t i = f.b.size - 1; i > 0 && d[i] != 'f'; --i)
    if (d[i] >= '0' && d[i] <= '9') d[i] = '1';
  uint64_t before = page_hash(f.b.data, f.b.size);
  shrink_bytes(f.b.data, f.b.size, NULL, &r);
  CHECK(before && r.ok && page_hash(r.data, r.size) == before);
  release(&r);
  release_file(&f);
}

__unsafe static void check_edges(void) {
  check_refused("<</Type/Sig/ByteRange[0 1 2 3]>>", "/Root 1 0 R", "the file is signed");
  check_refused("<</Open", "/Root 1 0 R", "an object cannot be read");
  check_refused("null", "/Root 1 0 R/Encrypt<</Filter/Standard/V 9>>", "the encryption is not supported");
  result r;
  shrink_bytes("nothing", 7, NULL, &r);
  CHECK(!r.ok && r.report.error);
  release(&r);

  /* Streams with an indirect /Length: data ending in a line break, data with
   * the keyword in it, no data. */
  static const char *const kData[] = {"abc\r", "abc\n", "a\nendstream\nb", "", "abc"};
  static const char *const kLength[] = {"4", "4", "13", "0", "2000"};
  for (int i = 0; i < 5; ++i) {
    file f = {0};
    begin(&f);
    text(&f, "<</Length 2 0 R>>\nstream\n");
    text(&f, kData[i]);
    text(&f, "\nendstream\nendobj\n");
    object(&f, kLength[i]);
    object(&f, "<</Type/Catalog/Pages 4 0 R/Data 1 0 R>>");
    object(&f, "<</Type/Pages/Kids[5 0 R]/Count 1>>");
    object(&f, "<</Type/Page/Parent 4 0 R/MediaBox[0 0 9 9]>>");
    finish(&f, "/Root 3 0 R");
    npdf_document_out d = {0};
    npdf_resolved_object o;
    CHECK(npdf_document_open(npdf_bytes_view(f.b.data, f.b.size), f.b.size, &d) && d.doc);
    if (d.doc) {
      CHECK(npdf_document_load_object(d.doc, 1, 0, &o));
      size_t n = strlen(kData[i]);
      CHECK(npdf_value_stream_size(&o.value) == n);
      if (n && npdf_value_stream_size(&o.value) == n)
        CHECK(memcmp(npdf_bytes_view(npdf_value_stream_data(&o.value), n),
                     NPDF_VIEW(const char *, kData[i], n), n) == 0);
      npdf_resolved_object_destroy(&o);
      npdf_document_close(d.doc);
    }
    release_file(&f);
  }
}

/* --- fonts --- */

__unsafe static int font_program(file *f, const char *__null_terminated path,
                                 const char *__null_terminated _Noescape dict) {
  FILE *in = fopen(path, "rb");
  if (!in) return 0;
  fseek(in, 0, SEEK_END);
  long n = ftell(in);
  rewind(in);
  uint8_t *data = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
  int ok = data && fread(npdf_mut_bytes_view(data, (size_t)n), 1, (size_t)n, in) == (size_t)n;
  fclose(in);
  if (ok) stream(f, dict, npdf_bytes_view(data, (size_t)n), (size_t)n);
  free(data);
  return ok;
}

enum { SIMPLE, COMPOSITE, CFF };

/* A page that shows `shown`, with an appearance that shows `note`, in a whole
 * font. `resources` adds to those of the page and `catalog` to the catalog. */
static void font_file(file *f, int kind, const char *__null_terminated _Noescape shown,
                               const char *__null_terminated _Noescape note,
                               const char *__null_terminated _Noescape resources,
                               const char *__null_terminated _Noescape catalog) {
  char s[512];
  snprintf(s, sizeof(s), "<</Type/Catalog/Pages 2 0 R%s>>", catalog);
  object(f, s);
  object(f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  snprintf(s, sizeof(s),
           "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R/Annots[9 0 R]"
           "/Resources<</Font<</F 5 0 R>>%s>>>>", resources);
  object(f, s);
  snprintf(s, sizeof(s), "BT /F 30 Tf 10 50 Td %s Tj ET", shown);
  stream(f, "", npdf_bytes_view(s, strlen(s)), strlen(s));
  object(f, kind == SIMPLE ? "<</Type/Font/Subtype/TrueType/BaseFont/Whole"
                             "/Encoding/WinAnsiEncoding/FontDescriptor 7 0 R>>"
                           : "<</Type/Font/Subtype/Type0/BaseFont/Whole/Encoding/Identity-H"
                             "/DescendantFonts[6 0 R]>>");
  object(f, kind == CFF ? "<</Type/Font/Subtype/CIDFontType0/BaseFont/Whole/FontDescriptor 7 0 R"
                          "/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>>>"
                        : "<</Type/Font/Subtype/CIDFontType2/BaseFont/Whole/FontDescriptor 7 0 R"
                          "/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>"
                          "/CIDToGIDMap/Identity>>");
  object(f, kind == CFF ? "<</Type/FontDescriptor/FontName/Whole/Flags 4/FontFile3 8 0 R>>"
                        : "<</Type/FontDescriptor/FontName/Whole/Flags 32/FontFile2 8 0 R>>");
  CHECK(kind == CFF ? font_program(f, "fonts/stix/STIXTwoMath-Regular.otf", "/Subtype/OpenType")
                    : font_program(f, "fonts/arimo/Arimo-Regular.ttf", "/Length1 1"));
  object(f, "<</Type/Annot/Subtype/Stamp/F 4/Rect[100 0 200 40]/AP<</N 10 0 R>>>>");
  snprintf(s, sizeof(s), "BT /F 30 Tf 5 10 Td %s Tj ET", note);
  stream(f, "/Type/XObject/Subtype/Form/BBox[0 0 100 40]/Resources<</Font<</F 5 0 R>>>>",
         npdf_bytes_view(s, strlen(s)), strlen(s));
  object(f, "<</Type/ExtGState/Font[5 0 R 12]>>");
  finish(f, "/Root 1 0 R");
}

/* Whether the font was cut down; pages must look the same in any case. */
__unsafe static int reduced(int kind, const char *__null_terminated _Noescape shown,
                            const char *__null_terminated _Noescape resources,
                            const char *__null_terminated _Noescape catalog, int keep) {
  file f = {0};
  result r;
  npdf_shrink_options opt = {0};
  opt.keep_fonts = keep;
  opt.classic = 1; /* names can be looked for */
  font_file(&f, kind, shown, kind == SIMPLE ? "(Z\\344)" : "<00500051>", resources, catalog);
  shrink_bytes(f.b.data, f.b.size, &opt, &r);
  CHECK(r.ok);
  CHECK(page_hash(f.b.data, f.b.size) == page_hash(r.data, r.size));
  int count = (int)r.report.fonts_reduced;
  CHECK(contains(r.data, r.size, "+Whole") == count);
  CHECK(!count || r.size < 60000);
  CHECK(count || r.size > 150000);
  CHECK(contains(r.data, r.size, "CIDFontType0C") == (kind == CFF && count));
  release(&r);
  release_file(&f);
  return count;
}

/* A Type 1 font with an accented letter made of parts, and subroutines. */
typedef struct {
  size_t size;
  uint8_t data[24000];
} bytes;

static void add(bytes *b, uint8_t c) {
  CHECK(b->size < sizeof(b->data));
  if (b->size < sizeof(b->data)) b->data[b->size++] = c;
}

static void encrypted(bytes *b, const uint8_t *__counted_by(n) p, size_t n, uint32_t key) {
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)(p[i] ^ (key >> 8));
    key = ((c + key) * 52845u + 22719u) & 0xffff;
    add(b, c);
  }
}

static void type1_text(bytes *b, const char *__null_terminated _Noescape s) {
  const size_t n = strlen(s);
  const char *__bidi_indexable p = __null_terminated_to_indexable(s);
  for (size_t i = 0; i < n; ++i) add(b, (uint8_t)p[i]);
}

static void type1_string(bytes *b, const char *__null_terminated _Noescape before,
                         const uint8_t *__counted_by(n) code, size_t n,
                         const char *__null_terminated _Noescape after) {
  char head[80];
  uint8_t plain[64] = {0};
  CHECK(n + 4 <= sizeof(plain));
  snprintf(head, sizeof(head), "%s %d RD ", before, (int)n + 4);
  type1_text(b, head);
  for (size_t i = 0; i < n; ++i) plain[i + 4] = code[i];
  encrypted(b, plain, n + 4, 4330);
  type1_text(b, after);
}

static void type1_font(file *f, int hex) {
  static const bytes empty = {0};
  bytes all = empty, body = empty;
  type1_text(&all, "%!PS-AdobeFont-1.0: Whole\n/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n"
                     "/Encoding StandardEncoding def\ncurrentfile eexec\n");
  type1_text(&body, "0000dup /Private 8 dict dup begin\n/lenIV 4 def\n/Subrs 30 array\n");
  static const uint8_t back[] = {11};
  /* 0 100 rlineto, return */
  static const uint8_t up[] = {139, 239, 5, 11};
  for (int i = 0; i < 30; ++i) {
    char name[24];
    snprintf(name, sizeof(name), "dup %d", i);
    if (i == 7) type1_string(&body, name, up, sizeof(up), " NP\n");
    else if (i < 4) type1_string(&body, name, back, sizeof(back), " NP\n");
    else {
      const uint8_t filler[40] = {[39] = 11};
      type1_string(&body, name, filler, sizeof(filler), " NP\n");
    }
  }
  type1_text(&body, "ND\n2 index /CharStrings 60 dict dup begin\n");
  static const uint8_t none[] = {139, 247, 200, 13, 14};
  /* 0 600 hsbw, 0 0 rmoveto, 100 0 rlineto, subroutine 7, closepath, endchar */
  static const uint8_t box[] = {139, 248, 236, 13, 139, 139, 21, 239, 139, 5, 146, 10, 9, 14};
  static const uint8_t mark[] = {139, 248, 236, 13, 189, 247, 192, 21, 189, 139, 5, 146, 10, 9, 14};
  /* seac of A (65) and acute (194) */
  static const uint8_t both[] = {139, 248, 236, 13, 139, 139, 139, 204, 247, 86, 12, 6};
  type1_string(&body, "/.notdef", none, sizeof(none), " ND\n");
  type1_string(&body, "/A", box, sizeof(box), " ND\n");
  type1_string(&body, "/acute", mark, sizeof(mark), " ND\n");
  type1_string(&body, "/breve", box, sizeof(box), " ND\n");
  type1_string(&body, "/Aacute", both, sizeof(both), " ND\n");
  for (int i = 0; i < 50; ++i) {
    char name[24];
    snprintf(name, sizeof(name), "/own%d", i);
    type1_string(&body, name, mark, sizeof(mark), " ND\n");
  }
  type1_text(&body, "end\nend\nreadonly put\nput\ndup/FontName get exch definefont pop\n"
                    "mark currentfile closefile\n");
  const size_t length1 = all.size;
  if (hex) {
    bytes cipher = empty;
    encrypted(&cipher, body.data, body.size, 55665);
    for (size_t i = 0; i < cipher.size; ++i) {
      char two[4];
      snprintf(two, sizeof(two), "%02x", cipher.data[i]);
      type1_text(&all, two);
      if (i % 32 == 31) type1_text(&all, "\n");
    }
  } else {
    encrypted(&all, body.data, body.size, 55665);
  }
  char dict[80];
  snprintf(dict, sizeof(dict), "/Length1 %d/Length2 %d/Length3 0", (int)length1,
           (int)(all.size - length1));
  stream(f, dict, all.data, all.size);
}

enum { TYPE1, TYPE1_HEX, OPENTYPE };

/* As above for fonts with glyph names. Returns the number of fonts cut down. */
__unsafe static int reduced_named(int kind, const char *__null_terminated _Noescape shown,
                         const char *__null_terminated _Noescape encoding,
                         const char *__null_terminated _Noescape list) {
  file f = {0};
  result r;
  npdf_shrink_options opt = {0};
  opt.classic = 1;
  object(&f, "<</Type/Catalog/Pages 2 0 R>>");
  object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
  object(&f, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R"
             "/Resources<</Font<</F 5 0 R>>>>>>");
  char s[400];
  snprintf(s, sizeof(s), "BT /F 40 Tf 10 30 Td %s Tj ET", shown);
  stream(&f, "", npdf_bytes_view(s, strlen(s)), strlen(s));
  snprintf(s, sizeof(s), "<</Type/Font/Subtype/Type1/BaseFont/Whole%s/FontDescriptor 6 0 R>>",
           encoding);
  object(&f, s);
  object(&f, kind == OPENTYPE
                 ? "<</Type/FontDescriptor/FontName/Whole/Flags 4/CharSet(/old)/FontFile3 7 0 R>>"
                 : "<</Type/FontDescriptor/FontName/Whole/Flags 4/CharSet(/old)/FontFile 7 0 R>>");
  if (kind == OPENTYPE)
    CHECK(font_program(&f, "fonts/stix/STIXTwoMath-Regular.otf", "/Subtype/OpenType"));
  else
    type1_font(&f, kind == TYPE1_HEX);
  finish(&f, "/Root 1 0 R");
  shrink_bytes(f.b.data, f.b.size, &opt, &r);
  CHECK(r.ok);
  CHECK(page_hash(f.b.data, f.b.size) == page_hash(r.data, r.size));
  int count = (int)r.report.fonts_reduced;
  CHECK(contains(r.data, r.size, "+Whole") == count);
  if (count) {
    CHECK(contains(r.data, r.size, list) == 1);
    CHECK(contains(r.data, r.size, "/Type1C") == (kind == OPENTYPE));
    CHECK(r.size < 20000);
  }
  release(&r);
  release_file(&f);
  return count;
}

/* The scale of a font, 1/2048 here, and a byte that means nothing. */
static void check_cff_numbers(void) {
  static const uint8_t font[] = {
      1, 0, 4, 1, 0, 1, 1, 1, 2, 'A', 0, 1, 1, 1, 26,
      0x1e, 0x0a, 0x00, 0x04, 0x88, 0x28, 0x12, 0x5f, 139, 139,  /* 0.00048828125 */
      0x1e, 0x4a, 0x88, 0x28, 0x12, 0x5c, 0x4f, 139, 139, 12, 7, /* 4.8828125E-4 */
      139, 139, 31, 15, 0, 0, 0, 0};
  npdf_cff_info info;
  npdf_cff_info_init(&info);
  npdf_cff_parse(font, sizeof(font), &info);
  CHECK(info.font_matrix_count == 6);
  CHECK(fabs(info.font_matrix[0] * 2048 - 1) < 1e-9);
  CHECK(fabs(info.font_matrix[3] * 2048 - 1) < 1e-9);
  npdf_cff_info_destroy(&info);
}

static void check_named_fonts(void) {
  const char *n = npdf_type1_standard_name(251);
  CHECK(n && strcmp(n, "germandbls") == 0);
  CHECK(npdf_cff_glyph_name_to_unicode("infinity") == 0x221e);
  /* the letter is made of A and acute, code 194 in StandardEncoding */
  const char *letter = "/Encoding<</Differences[1/Aacute]>>";
  CHECK(reduced_named(TYPE1, "<01>", letter, "(/A/acute/Aacute)") == 1);
  CHECK(reduced_named(TYPE1_HEX, "<01>", letter, "(/A/acute/Aacute)") == 1);
  CHECK(reduced_named(TYPE1, "(A)", "", "(/A)") == 1);
  CHECK(reduced_named(TYPE1, "<C1>", "/Encoding/WinAnsiEncoding", "(/A/acute/Aacute)") == 1);
  CHECK(reduced_named(TYPE1, "<0102>", "/Encoding<</Differences[1/own3/own41]>>",
                      "(/own3/own41)") == 1);
  /* no such glyph */
  CHECK(reduced_named(TYPE1, "<01>", "/Encoding<</Differences[1/B]>>", "") == 0);
  CHECK(reduced_named(TYPE1, "(B)", "", "") == 0);
  CHECK(reduced_named(OPENTYPE, "(Ag)", "/Encoding/WinAnsiEncoding/FirstChar 65/Widths[700]",
                      "(/A/g)") == 1);
  /* widths only in the font */
  CHECK(reduced_named(OPENTYPE, "(Ag)", "/Encoding/WinAnsiEncoding", "") == 0);
  CHECK(reduced_named(OPENTYPE, "<0141>",
                      "/Encoding<</BaseEncoding/WinAnsiEncoding/Differences[1/infinity]>>"
                      "/FirstChar 1/Widths[900]",
                      "infinity") == 1);
}

static void check_fonts(void) {
  /* accents are made of other glyphs */
  CHECK(reduced(SIMPLE, "(Ag\\351 fi)", "", "", 0) == 1);
  CHECK(reduced(COMPOSITE, "<00240045012300F0>", "", "", 0) == 1);
  CHECK(reduced(CFF, "<00240045012304F0>", "", "", 0) == 1);
  CHECK(reduced(SIMPLE, "(Ag)", "", "", 1) == 0);
  /* a font for filling in forms */
  CHECK(reduced(SIMPLE, "(Ag)", "", "/AcroForm<</Fields[]/DR<</Font<</F 5 0 R>>>>>>", 0) == 0);
  /* a graphics state may set the font: do not guess */
  CHECK(reduced(SIMPLE, "/G gs (Ag)", "/ExtGState<</G 11 0 R>>", "", 0) == 0);
}

/* --- reading files --- */

/* The page is in an object stream, and a second revision has it in another one;
 * a third has it outside of any. */
__unsafe static void check_revisions(void) {
  for (int revisions = 1; revisions <= 3; ++revisions) {
    file f = {0};
    long previous = 0;
    object(&f, "<</Type/Catalog/Pages 2 0 R>>");
    object(&f, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
    size_t page_at = 0;
    f.count = 3;
    for (int i = 0; i < revisions; ++i) {
      char s[160];
      snprintf(s, sizeof(s), "<</Type/Page/Parent 2 0 R/MediaBox[0 0 %d 50]>>", 100 + i);
      const int number_of_stream = f.count + 1;
      if (i < 2) {
        char whole[200];
        snprintf(whole, sizeof(whole), "3 0 %s", s);
        stream(&f, "/Type/ObjStm/N 1/First 4", npdf_bytes_view(whole, strlen(whole)),
               strlen(whole));
      } else {
        page_at = f.b.size;
        text(&f, "3 0 obj\n");
        npdf_buffer_append(&f.b, npdf_bytes_view(s, strlen(s)), strlen(s));
        text(&f, "\nendobj\n");
      }
      /* objects 1 to 3 and the object stream; one entry has four bytes */
      uint8_t table[16] = {0};
      for (int k = 0; k < 4; ++k) {
        size_t at = k < 2 ? f.offsets[k] : k == 2 ? page_at : i < 2 ? f.offsets[f.count - 1] : 0;
        const int packed = k == 2 && i < 2;
        table[k * 4] = packed ? 2 : k == 3 && i == 2 ? 0 : 1;
        if (packed) at = (size_t)number_of_stream;
        table[k * 4 + 1] = (uint8_t)(at >> 8);
        table[k * 4 + 2] = (uint8_t)at;
      }
      char dict[200], before[32] = "";
      if (previous) snprintf(before, sizeof(before), "/Prev %ld", previous);
      snprintf(dict, sizeof(dict), "/Type/XRef/Root 1 0 R/Size %d/W[1 2 1]/Index[1 3 %d 1]%s",
               f.count + 2, number_of_stream, before);
      previous = (long)f.b.size;
      stream(&f, __unsafe_forge_null_terminated(const char *, dict), table, sizeof(table));
      text(&f, "startxref\n");
      number(&f, previous);
      text(&f, "\n%%EOF\n");
    }
    npdf_document_out d = {0};
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_open(npdf_bytes_view(f.b.data, f.b.size), f.b.size, &d) && d.doc);
    if (d.doc && npdf_document_get_page(d.doc, 0, &page)) {
      const npdf_value *box = npdf_value_dict_get_const(&page, "MediaBox");
      const npdf_value *width = box ? npdf_value_array_get_const(box, 2) : NULL;
      CHECK(width && npdf_value_as_integer(width) == 99 + revisions);
    } else {
      CHECK(!"no page");
    }
    npdf_value_destroy(&page);
    if (d.doc) npdf_document_close(d.doc);
    release_file(&f);
  }
}

/* A missing last digit of a hexadecimal string in content is 0. */
static void check_hex(void) {
  static const uint8_t bytes[] = {'<', '4', '8', '5', '>'};
  npdf_parser p;
  npdf_parser_init(&p, bytes, sizeof(bytes));
  npdf_content_token t = {0};
  CHECK(npdf_content_next(&p, &t) && t.kind == NPDF_CTOK_STRING && t.str_len == 2 && t.str);
  if (t.str && t.str_len == 2) CHECK(t.str[0] == 0x48 && t.str[1] == 0x50);
  npdf_content_token_destroy(&t);
}

int main(void) {
  check_fonts();
  check_named_fonts();
  check_cff_numbers();
  check_revisions();
  check_hex();
  check_lossless();
  check_empty();
  check_images();
  check_edges();
  check_wrong_root();
  if (failures) fprintf(stderr, "%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
