/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_forms.c — AcroForm read + fill through an incremental update
 * (npdf-forms.h) and the value serializer.
 *
 * Fixture: tests/fixtures/forms/form.pdf (scripts/gen-forms-fixture.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-forms.h"
#include "npdf-render.h"
#include "npdf-object.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *__null_terminated path, uint8_t *_Owned _Nullable *out,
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

/* Field `index`'s name/type/value. */
static int field_is(npdf_document *doc, uint32_t index, const char *__null_terminated name,
                    const char *__null_terminated type, const char *__null_terminated value) {
  npdf_form_field_info f;
  if (!npdf_document_get_form_field(doc, index, &f)) return 0;
  int ok = strcmp(f.name, name) == 0 && strcmp(f.type, type) == 0 &&
           strcmp(f.value, value) == 0;
  if (!ok)
    fprintf(stderr, "field %u: name=%s type=%s value=%s\n", index, f.name, f.type, f.value);
  return ok;
}

/* /AS of object `num`, as a name. */
static int as_is(npdf_document *doc, uint32_t num, const char *__null_terminated want) {
  npdf_resolved_object ro;
  npdf_document_load_object(doc, num, 0, &ro);
  int ok = 0;
  if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *as = npdf_value_dict_get_const(&ro.value, "AS");
    const char *_Nullable __null_terminated n = NULL;
    if (as && as->kind == NPDF_VALUE_NAME) n = npdf_value_name(as);
    ok = n && strcmp(n, want) == 0;
  }
  npdf_resolved_object_destroy(&ro);
  return ok;
}

static int need_appearances(npdf_document *doc) {
  npdf_resolved_object root;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &root);
  int ok = 0;
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *af = npdf_value_dict_get_const(&root.value, "AcroForm");
    const npdf_value *na = af && af->kind == NPDF_VALUE_DICT
                               ? npdf_value_dict_get_const(af, "NeedAppearances")
                               : NULL;
    ok = na && na->kind == NPDF_VALUE_BOOL && na->boolean;
  }
  npdf_resolved_object_destroy(&root);
  return ok;
}

static void test_serialize(void) {
  npdf_value d;
  npdf_value_init(&d);
  npdf_value_set_dict(&d);
  npdf_value n, r, s, a, i;
  npdf_value_init(&n);
  npdf_value_init(&r);
  npdf_value_init(&s);
  npdf_value_init(&a);
  npdf_value_init(&i);
  npdf_value_set_name(&n, "a b#");
  npdf_value_set_real(&r, 1.5);
  npdf_value_set_string_literal(&s, "x)");
  npdf_value_set_array(&a);
  npdf_value_set_integer(&i, -3);
  npdf_value_array_push(&a, &i);
  npdf_value_dict_set(&d, "N", &n);
  npdf_value_dict_set(&d, "R", &r);
  npdf_value_dict_set(&d, "S", &s);
  npdf_value_dict_set(&d, "A", &a);
  npdf_buffer b = {0};
  CHECK(npdf_value_serialize(&d, &b));
  char *_Nullable _Owned __null_terminated out = npdf_buffer_take(&b);
  CHECK(out && strcmp(out, "<</N /a#20b#23 /R 1.5 /S <7829> /A [-3]>>") == 0);
  if (out) free(out);
  npdf_value_destroy(&n);
  npdf_value_destroy(&r);
  npdf_value_destroy(&s);
  npdf_value_destroy(&a);
  npdf_value_destroy(&i);
  npdf_value_destroy(&d);
}

/* Open `data` and run the read-side checks. */
static void check_doc(const uint8_t *__counted_by(size) data, size_t size, int filled) {
  npdf_document_out opened = {0};
  CHECK(npdf_document_open(data, size, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return;
  CHECK(npdf_document_form_field_count(doc) == 4);
  if (!filled) {
    CHECK(field_is(doc, 0, "name", "Tx", "old"));
    CHECK(field_is(doc, 1, "addr.city", "Tx", ""));
    CHECK(field_is(doc, 2, "agree", "Btn", "Off"));
    CHECK(field_is(doc, 3, "color", "Btn", "Off"));
    CHECK(!need_appearances(doc));
  } else {
    CHECK(field_is(doc, 0, "name", "Tx", "J\xc3\xbcrgen \xf0\x9f\x99\x82"));
    CHECK(field_is(doc, 1, "addr.city", "Tx", "Tokyo"));
    CHECK(field_is(doc, 2, "agree", "Btn", "Yes"));
    CHECK(field_is(doc, 3, "color", "Btn", "Blue"));
    CHECK(as_is(doc, 7, "Yes"));
    CHECK(as_is(doc, 9, "Off"));
    CHECK(as_is(doc, 10, "Blue"));
    CHECK(need_appearances(doc));
    CHECK(npdf_document_page_count(doc) == 1);
  }
  npdf_document_close(doc);
}

/* Whether the content of the widget's picture has `text`. */
static int picture_has(npdf_document *doc, uint32_t num, const char *__null_terminated text) {
  npdf_resolved_object ro, stream;
  npdf_document_load_object(doc, num, 0, &ro);
  const npdf_value *ap = ro.success ? npdf_value_dict_get_const(&ro.value, "AP") : NULL;
  const npdf_value *n = ap && ap->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(ap, "N") : NULL;
  int ok = 0;
  if (n && n->kind == NPDF_VALUE_REFERENCE) {
    npdf_document_load_object(doc, n->ref.object_number, 0, &stream);
    npdf_decoded_stream d = {0};
    if (stream.success && npdf_document_decode_stream(doc, &stream.value, n->ref.object_number, 0, &d)) {
      npdf_buffer b = {0};
      npdf_buffer_append(&b, npdf_bytes_view(d.data, d.size), d.size);
      char *_Nullable _Owned __null_terminated all = npdf_buffer_take(&b);
      ok = all && strstr(all, text) != NULL;
      free(all);
    }
    npdf_decoded_stream_destroy(&d);
    npdf_resolved_object_destroy(&stream);
  }
  npdf_resolved_object_destroy(&ro);
  return ok;
}

/* Filled text fields get a picture; viewers have to draw their own only if a font is missing. */
static void test_pictures(const uint8_t *__counted_by(size) data, size_t size,
                          const char *__null_terminated value, int with_font, int redraw,
                          const char *__null_terminated shown) {
  uint8_t *__single _Owned _Nullable font = NULL, *__single _Owned _Nullable out = NULL;
  size_t font_size = 0, out_size = 0;
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) return;
  CHECK(npdf_writer_load_existing(w, data, size));
  CHECK(!npdf_writer_set_form_font(w, 1));
  if (with_font) {
    CHECK(read_file("fonts/noto-sans-jp/NotoSansJP-Regular.otf", &font, &font_size));
    if (font)
      CHECK(npdf_writer_set_form_font(
          w, npdf_writer_add_unicode_font(w, "Form", npdf_bytes_view(font, font_size), font_size)));
  }
  CHECK(npdf_writer_set_field_value(w, "name", value));
  /* a second change starts from the first */
  CHECK(npdf_writer_set_field_value(w, "addr.city", value));
  CHECK(npdf_writer_write_incremental(w, &out, &out_size));
  npdf_writer_destroy(w);
  if (out) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, out_size), out_size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      CHECK(field_is(doc, 0, "name", "Tx", value));
      CHECK(need_appearances(doc) == redraw);
      CHECK(picture_has(doc, 4, shown));
      CHECK(picture_has(doc, 6, shown));
      npdf_document_close(doc);
    }
  }
  if (out) free(_Take(out));
  if (font) free(_Take(font));
}

/* How many dark pixels are in this part of the first page, drawn at twice its size. */
static size_t dark_pixels(npdf_document *doc, double x0, double y0, double x1, double y1) {
  npdf_value page;
  npdf_value_init(&page);
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0, n = 0;
  int ok = npdf_document_get_page(doc, 0, &page) &&
           npdf_page_render(doc, &page, 2, &px, &w, &h, &size);
  if (px) {
    const uint8_t *__bidi_indexable p = npdf_bytes_view(px, size);
    for (uint32_t y = !ok ? h : (uint32_t)(h - y1 * 2); y < h - y0 * 2; ++y)
      for (uint32_t x = (uint32_t)(x0 * 2); x < x1 * 2; ++x) n += p[((size_t)y * w + x) * 3] < 128;
  }
  if (px) free(_Take(px));
  npdf_value_destroy(&page);
  return n;
}

static void test_draw_fields(void) {
  uint8_t *__single _Owned _Nullable data = NULL, *__single _Owned _Nullable out = NULL;
  size_t size = 0, out_size = 0;
  uint32_t drawn = 0;
  CHECK(read_file("tests/fixtures/forms/bare-fields.pdf", &data, &size));
  if (!data) return;
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    CHECK(npdf_writer_load_existing(w, npdf_bytes_view(data, size), size));
    CHECK(npdf_writer_draw_fields(w, &drawn));
    CHECK(drawn == 8);
    /* The second radio button can be chosen now that its state has a name. */
    CHECK(npdf_writer_set_field_value(w, "radio", "1"));
    CHECK(npdf_writer_draw_fields(w, &drawn));
    CHECK(drawn == 0);
    CHECK(npdf_writer_write_incremental(w, &out, &out_size));
    npdf_writer_destroy(w);
  }
  if (out) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, out_size), out_size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      CHECK(!need_appearances(doc));
      CHECK(field_is(doc, 0, "on", "Btn", "Ja"));
      CHECK(dark_pixels(doc, 22, 252, 38, 268) > 100);     /* on */
      CHECK(dark_pixels(doc, 62, 252, 78, 268) == 0);      /* off */
      CHECK(dark_pixels(doc, 60, 250, 80, 270) > 50);      /* but with its border */
      CHECK(dark_pixels(doc, 102, 252, 118, 268) > 100);   /* had an empty picture */
      CHECK(dark_pixels(doc, 26, 206, 34, 214) == 0);      /* first radio button */
      CHECK(dark_pixels(doc, 63, 203, 77, 217) > 100);     /* second */
      CHECK(dark_pixels(doc, 25, 152, 95, 173) > 50);      /* caption */
      CHECK(dark_pixels(doc, 22, 102, 98, 118) > 50);      /* choice */
      CHECK(dark_pixels(doc, 22, 22, 148, 38) > 50);       /* not an object of its own */
      npdf_document_close(doc);
    }
    free(_Take(out));
  }
  free(_Take(data));
}

int main(void) {
  test_serialize();
  test_draw_fields();
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  int ok_read = read_file("tests/fixtures/forms/form.pdf", &data, &size);
  if (!data) {
    fprintf(stderr, "cannot open fixture\n");
    return 1;
  }
  CHECK(ok_read);
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  check_doc(data_v, size, 0);
  test_pictures(data_v, size, "Tokyo", 0, 0, "<546F6B796F> Tj");
  test_pictures(data_v, size, "", 0, 0, "W n");
  test_pictures(data_v, size, "a\xe6\x9d\xb1", 0, 1, "<6771> Tj");
  test_pictures(data_v, size, "a\xe6\x9d\xb1\xe4\xba\xac", 1, 0, "<00010002> Tj");
  test_pictures(data_v, size, "\xf0\x9f\x99\x82", 1, 1, "Tj");

  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    CHECK(npdf_writer_load_existing(w, data_v, size));
    CHECK(npdf_writer_set_field_value(w, "name", "J\xc3\xbcrgen \xf0\x9f\x99\x82"));
    CHECK(npdf_writer_set_field_value(w, "addr.city", "Tokyo"));
    CHECK(npdf_writer_set_field_value(w, "agree", "Yes"));
    CHECK(npdf_writer_set_field_value(w, "color", "Blue"));
    CHECK(!npdf_writer_set_field_value(w, "missing", "x"));
    CHECK(!npdf_writer_set_field_value(w, "addr", "x")); /* not terminal */
    uint8_t *__single _Owned _Nullable upd = NULL;
    size_t upd_size = 0;
    CHECK(npdf_writer_write_incremental(w, &upd, &upd_size));
    if (upd) {
      const uint8_t *__bidi_indexable upd_v = npdf_bytes_view(upd, upd_size);
      int prefix = upd_size > size;
      for (size_t i = 0; prefix && i < size; i++) prefix = upd_v[i] == data_v[i];
      CHECK(prefix); /* the update only appends */
      check_doc(upd_v, upd_size, 1);
      free(_Take(upd));
    }
    npdf_writer_destroy(w);
  }
  free(data);
  printf("forms: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
