/* SPDX-License-Identifier: Apache-2.0
 * Removing content for good: nothing of it may be left in any object of the new file, and
 * the rest must be as before. The fixture is made by scripts/gen-redact-fixture.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-redact.h"
#include "npdf-render.h"
#include "npdf-text-util.h"
#include "npdf-text.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

typedef struct {
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
  npdf_document *_Nullable _Owned doc;
} file;

__unsafe static void open_file(file *f) {
  npdf_document_out d = {0};
  if (f->data && npdf_document_open(npdf_bytes_view(f->data, f->size), f->size, &d)) f->doc = d.doc;
}
__unsafe static void read_file(const char *__null_terminated path, file *f) {
  npdf_memset_bytes(f, 0, sizeof(*f));
  FILE *in = fopen(path, "rb");
  if (!in) return;
  fseek(in, 0, SEEK_END);
  long n = ftell(in);
  rewind(in);
  uint8_t *data = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
  if (data && fread(data, 1, (size_t)n, in) == (size_t)n) {
    f->size = (size_t)n;
    f->data = NPDF_VIEW(uint8_t *, data, n);
  } else {
    free(data);
  }
  fclose(in);
  open_file(f);
}
__unsafe static void close_file(file *_Empties f) {
  if (f->doc) npdf_document_close(f->doc);
  free(f->data);
  npdf_memset_bytes(f, 0, sizeof(*f));
}
__unsafe static int redact(const file *in, npdf_redact_area *__counted_by(count) areas, size_t count,
                           int allow_refusal, file *out, npdf_redact_report *r) {
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t n = 0;
  npdf_memset_bytes(out, 0, sizeof(*out));
  int ok = npdf_redact(npdf_bytes_view(in->data, in->size), in->size, "", areas, count, allow_refusal,
                       &data, &n, r);
  out->size = n;
  out->data = NPDF_VIEW(uint8_t *, data, n);
  open_file(out);
  return ok;
}

static int has(const uint8_t *_Nullable __counted_by(n) p, size_t n,
                        const char *__null_terminated what) {
  size_t len = strlen(what);
  const char *__bidi_indexable w = __null_terminated_to_indexable(what);
  for (size_t i = 0; p && i + len <= n; ++i)
    if (!memcmp(p + i, w, len)) return 1;
  return 0;
}

/* How many objects have `what`, as it is or in hex, also in packed data. */
__unsafe static int count_objects(npdf_document *_Nullable doc, const char *__null_terminated what,
                                  const char *__null_terminated hex) {
  npdf_object_list all = {0};
  int n = 0;
  if (!doc || !npdf_document_objects(doc, &all)) return -1;
  for (size_t i = 0; i < all.count; ++i) {
    npdf_resolved_object ro = {0};
    npdf_buffer b = {0};
    npdf_decoded_stream d = {0};
    npdf_document_load_object(doc, (uint32_t)(all.keys[i] >> 32), (uint16_t)all.keys[i], &ro);
    const npdf_value *dict = npdf_value_stream_dict_const(&ro.value);
    /* What is in an object stream is an object too. */
    const npdf_value *type = dict ? npdf_value_dict_get_const(dict, "Type") : NULL;
    const char *_Nullable __null_terminated name = type ? npdf_value_name(type) : NULL;
    if (name && !strcmp(name, "ObjStm")) {
      npdf_resolved_object_destroy(&ro);
      continue;
    }
    if (dict) npdf_document_decode_stream(doc, &ro.value, (uint32_t)(all.keys[i] >> 32), 0, &d);
    npdf_value_serialize(dict ? dict : &ro.value, &b);
    const uint8_t *__bidi_indexable text = npdf_bytes_view(b.data, b.size);
    const uint8_t *__bidi_indexable data = npdf_bytes_view(d.data, d.size);
    n += has(text, b.size, what) || has(text, b.size, hex) || has(data, d.size, what) ||
         has(data, d.size, hex);
    free(b.data);
    npdf_decoded_stream_destroy(&d);
    npdf_resolved_object_destroy(&ro);
  }
  free(all.keys);
  return n;
}

__unsafe static int text_is(npdf_document *_Nullable doc, uint32_t page,
                            const char *__null_terminated expected) {
  char *__single _Owned _Nullable text = NULL;
  size_t n = 0;
  if (!doc || !npdf_document_extract_page_text(doc, page, &text, &n) || !text) return 0;
  /* Only the characters, not how they are laid out. */
  char got[512];
  size_t used = 0;
  const char *__bidi_indexable t = NPDF_VIEW(const char *, text, n);
  for (size_t i = 0; i < n && used + 1 < sizeof(got); ++i)
    if (t[i] > ' ') got[used++] = t[i];
  got[used] = 0;
  int same = strcmp(__unsafe_forge_null_terminated(const char *, got), expected) == 0;
  if (!same) fprintf(stderr, "page %u has %s\n", (unsigned)page + 1, got);
  free(text);
  return same;
}

/* The color at a point of a page, as RRGGBB. */
__unsafe static unsigned color(npdf_document *_Nullable doc, uint32_t page, double x, double y) {
  npdf_value v;
  npdf_value_init(&v);
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t n = 0;
  unsigned c = 1;
  if (doc && npdf_document_get_page(doc, page, &v) && npdf_page_render(doc, &v, 1, &px, &w, &h, &n) &&
      px && w == 300 && h == 300) {
    const uint8_t *__bidi_indexable p = npdf_bytes_view(px, n) + 3 * ((299 - (size_t)y) * w + (size_t)x);
    c = (unsigned)p[0] << 16 | (unsigned)p[1] << 8 | p[2];
  }
  free(px);
  npdf_value_destroy(&v);
  return c;
}

__unsafe static void test_text(const file *in) {
  npdf_redact_area a[] = {{0, {200, 200, 100, 100}, 1, {0, 0, 0}, 0}};
  file out;
  npdf_redact_report r = {0};
  CHECK(count_objects(in->doc, "SECRET", "534543524554") > 10);
  CHECK(redact(in, a, 1, 0, &out, &r));
  CHECK(r.glyphs > 30 && r.annotations == 5 && !r.refused && !r.error);
  CHECK(text_is(out.doc, 0, "onetwoonetwoonetwoonetwokeptFORMafter"));
  /* On page 4, on page 5, and with the form, which is also shown elsewhere. */
  CHECK(count_objects(out.doc, "SECRET", "534543524554") == 3);
  CHECK(count_objects(out.doc, "both", "626F7468") == 1);
  CHECK(count_objects(out.doc, "checks", "636865636B73") == 1);
  CHECK(count_objects(out.doc, "kept", "6B657074") >= 1);
  CHECK(count_objects(out.doc, "MCID 4", "MCID 4") == 1);
  close_file(&out);
}

__unsafe static void test_images(const file *in) {
  npdf_redact_area a[] = {{1, {100, 100, 200, 200}, 1, {0, 0, 0}, 0}};
  file out;
  npdf_redact_report r = {0};
  CHECK(redact(in, a, 1, 0, &out, &r));
  CHECK(r.images == 4);
  CHECK(color(in->doc, 1, 160, 110) != 0xffffff && color(out.doc, 1, 160, 110) == 0xffffff);
  CHECK(color(in->doc, 1, 150, 151) != 0xffffff && color(out.doc, 1, 150, 151) == 0xffffff);
  CHECK(color(out.doc, 1, 20, 151) == color(in->doc, 1, 20, 151));
  CHECK(color(out.doc, 1, 250, 151) == color(in->doc, 1, 250, 151));
  for (int i = 0; i < 60; i += 3) {
    CHECK(color(out.doc, 1, 105 + i, 190) == 0xffffff);
    CHECK(color(out.doc, 1, 208 + i * 0.5, 60 + i) == color(in->doc, 1, 208 + i * 0.5, 60 + i));
    CHECK(color(out.doc, 1, 81 + i * 0.25, 215) == color(in->doc, 1, 81 + i * 0.25, 215));
  }
  CHECK(color(out.doc, 1, 30, 30) == color(in->doc, 1, 30, 30));
  close_file(&out);
}

__unsafe static void test_paths(const file *in) {
  npdf_redact_area a[] = {{2, {100, 100, 200, 200}, 1, {0, 0, 0}, 0}};
  file out;
  npdf_redact_report r = {0};
  CHECK(redact(in, a, 1, 0, &out, &r));
  CHECK(r.shapes >= 4);
  for (int y = 104; y < 197; y += 4)
    for (int x = 104; x < 197; x += 4) CHECK(color(out.doc, 2, x, y) == 0xffffff);
  static const int same[][2] = {{60, 150}, {240, 150}, {90, 150}, {210, 95}, {65, 65}, {130, 80},
                                {70, 130}, {210, 215}, {180, 230}, {230, 60}, {180, 90}, {15, 15}};
  for (size_t i = 0; i < sizeof(same) / sizeof(same[0]); ++i) {
    unsigned was = color(in->doc, 2, same[i][0], same[i][1]);
    CHECK(was != 0xffffff && color(out.doc, 2, same[i][0], same[i][1]) == was);
  }
  close_file(&out);
}

__unsafe static void test_rules(const file *in) {
  file out;
  npdf_redact_report r = {0};
  npdf_redact_area a[] = {{3, {100, 100, 200, 200}, 0, {0, 0, 0}, 0},
                          {0, {100, 100, 200, 200}, 0, {0, 0.5, 1}, 0},
                          {4, {100, 100, 200, 200}, 0, {0, 0, 0}, 0}};
  CHECK(!redact(in, a, 3, 0, &out, &r) && !out.doc && r.error);
  close_file(&out);
  CHECK(redact(in, a, 3, 1, &out, &r));
  CHECK(r.refused == 2 && a[0].refused && !a[1].refused && a[2].refused);
  CHECK(color(out.doc, 0, 150, 150) == 0x0080ff || color(out.doc, 0, 150, 150) == 0x007fff);
  CHECK(color(out.doc, 3, 150, 107) == color(in->doc, 3, 150, 107));
  close_file(&out);
  a[0].page = 9;
  CHECK(!redact(in, a, 1, 1, &out, &r) && r.error);
  close_file(&out);
  a[0].page = 0;
  a[0].rect[0] = 0.0 / 0.0;
  CHECK(!redact(in, a, 1, 0, &out, &r));
  close_file(&out);
  /* Even without any area the output has only what the document uses. */
  CHECK(redact(in, a, 0, 0, &out, &r));
  CHECK(count_objects(out.doc, "revision", "7265766973696F6E") == 0);
  close_file(&out);
}

int main(void) {
  file in;
  read_file("tests/fixtures/forms/redact.pdf", &in);
  CHECK(in.doc);
  if (in.doc) {
    test_text(&in);
    test_images(&in);
    test_paths(&in);
    test_rules(&in);
  }
  close_file(&in);
  if (failures) return 1;
  printf("ok\n");
  return 0;
}
