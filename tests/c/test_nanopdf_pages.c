/* SPDX-License-Identifier: Apache-2.0
 * Copying pages into a new file: what comes along, what is adapted and what stays out.
 * The fixtures are made by scripts/gen-page-copy-fixtures.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-layers.h"
#include "npdf-pages.h"
#include "npdf-render.h"
#include "npdf-text-util.h"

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

__unsafe static int copy(const npdf_page_pick *__counted_by(count) picks, size_t count, file *f,
                         npdf_copy_pages_report *r) {
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t n = 0;
  npdf_memset_bytes(f, 0, sizeof(*f));
  int ok = npdf_copy_pages(picks, count, NULL, &out, &n, r);
  f->size = n;
  f->data = NPDF_VIEW(uint8_t *, out, n);
  open_file(f);
  return ok && f->doc;
}

__unsafe static void pick(const file *f, uint32_t page, npdf_page_pick *p) {
  npdf_memset_bytes(p, 0, sizeof(*p));
  p->doc = f->doc;
  p->page = page;
}

/* Everything in a file as text: all objects, and all streams decoded. */
__unsafe static int contains(const file *f, const char *__null_terminated what) {
  npdf_buffer b = {0};
  npdf_imap none; /* references do not matter */
  npdf_imap_init(&none);
  for (uint32_t i = 1; i < npdf_document_size(f->doc); ++i) {
    npdf_resolved_object r;
    if (npdf_document_load_object(f->doc, i, 0, &r) && r.success) {
      if (r.value.kind == NPDF_VALUE_STREAM) {
        npdf_decoded_stream d = {0};
        const npdf_value *dict = npdf_value_stream_dict_const(&r.value);
        if (dict) npdf_value_serialize_renumbered(dict, &none, &b);
        if (npdf_document_decode_stream(f->doc, &r.value, i, 0, &d) && d.size)
          npdf_buffer_append(&b, npdf_bytes_view(d.data, d.size), d.size);
        npdf_decoded_stream_destroy(&d);
      } else {
        npdf_value_serialize_renumbered(&r.value, &none, &b);
      }
      npdf_buffer_puts(&b, "\n");
    }
    npdf_resolved_object_destroy(&r);
  }
  npdf_imap_destroy(&none);
  size_t n = strlen(what);
  int found = 0;
  const char *__bidi_indexable t = NPDF_VIEW(const char *, b.data, b.size);
  const char *__bidi_indexable w = __null_terminated_to_indexable(what);
  for (size_t i = 0; !found && i + n <= b.size; ++i) found = memcmp(t + i, w, n) == 0;
  free(b.data);
  return found;
}

/* The value of a field, "?" if there is none of that name. */
__unsafe static int field_is(const file *f, const char *__null_terminated name,
                    const char *__null_terminated value) {
  int is = 0;
  for (uint32_t i = 0; i < npdf_document_form_field_count(f->doc); ++i) {
    npdf_form_field_info info;
    if (npdf_document_get_form_field(f->doc, i, &info) && strcmp(info.name, name) == 0)
      is = strcmp(info.value, value) == 0;
  }
  return is;
}

/* dict[key] or, for an array, item `key` as a number, as a copy. */
__unsafe static void get(const file *f, npdf_value *v, const char *__null_terminated path) {
  /* path: keys and indices separated by '/' */
  char part[64];
  while (*path) {
    size_t n = 0;
    while (*path && *path != '/') {
      if (n + 1 < sizeof(part)) part[n++] = *path;
      ++path;
    }
    if (*path) ++path;
    part[n] = '\0';
    const char *__null_terminated key = __unsafe_forge_null_terminated(const char *, part);
    if (v->kind == NPDF_VALUE_STREAM) {
      npdf_value dict;
      npdf_value_init(&dict);
      npdf_value_copy(&dict, npdf_value_stream_dict_const(v));
      npdf_value_destroy(v);
      npdf_value_move(v, &dict);
    }
    const npdf_value *item = v->kind == NPDF_VALUE_ARRAY
                                 ? npdf_value_array_get_const(v, (size_t)atoi(key))
                             : v->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(v, key) : NULL;
    npdf_value next;
    npdf_value_init(&next);
    if (item) npdf_resolve_copy(f->doc, item, &next);
    npdf_value_destroy(v);
    npdf_value_move(v, &next);
  }
}

/* A part of a page, or of the catalog, as text. */
__unsafe static int part_is(const file *f, int page, const char *__null_terminated path,
                            const char *__null_terminated text) {
  npdf_value v;
  if (page >= 0) {
    npdf_document_get_page(f->doc, (uint32_t)page, &v);
  } else {
    npdf_resolved_object r;
    npdf_document_load_object(f->doc, npdf_document_root_object(f->doc), 0, &r);
    npdf_value_init(&v);
    npdf_value_move(&v, &r.value);
    npdf_resolved_object_destroy(&r);
  }
  get(f, &v, path);
  npdf_buffer b = {0};
  if (v.kind == NPDF_VALUE_STRING)
    npdf_buffer_append(&b, npdf_bytes_view(npdf_value_string_data(&v), npdf_value_string_size(&v)),
                       npdf_value_string_size(&v));
  else if (v.kind == NPDF_VALUE_UNDEFINED || v.kind == NPDF_VALUE_NULL)
    npdf_buffer_puts(&b, "-");
  else
    npdf_value_serialize(&v, &b);
  npdf_buffer_append(&b, "", 1);
  int is = b.data && strcmp(__unsafe_forge_null_terminated(const char *, b.data), text) == 0;
  if (!is && b.data) fprintf(stderr, "page %d %s: %s\n", page, path, b.data);
  free(b.data);
  npdf_value_destroy(&v);
  return is;
}

__unsafe static uint32_t leads_to(const file *f, int page, const char *__null_terminated path) {
  npdf_value v;
  uint32_t to = UINT32_MAX;
  npdf_document_get_page(f->doc, (uint32_t)page, &v);
  get(f, &v, path);
  const npdf_value *first = npdf_value_array_get_const(&v, 0);
  if (first && first->kind == NPDF_VALUE_REFERENCE)
    to = npdf_document_page_index_of_object(f->doc, first->ref.object_number);
  npdf_value_destroy(&v);
  return to;
}

__unsafe static int bookmark_is(const file *f, uint32_t i, const char *__null_terminated title,
                       uint32_t depth, uint32_t page) {
  npdf_outline_item item = {0};
  int is = npdf_document_get_outline(f->doc, i, &item) && item.title &&
           strcmp((const char *)item.title, title) == 0 && item.depth == depth &&
           item.dest_page == page;
  npdf_outline_item_destroy(&item);
  return is;
}

/* Pages as they were, in another file: the same pixels. */
__unsafe static int looks_like(const file *a, uint32_t p, const file *b, uint32_t q) {
  npdf_value x, y;
  uint8_t *__single _Owned _Nullable s = NULL;
  uint8_t *__single _Owned _Nullable t = NULL;
  uint32_t w = 0, h = 0, w2 = 0, h2 = 0;
  size_t n = 0, m = 0;
  npdf_document_get_page(a->doc, p, &x);
  npdf_document_get_page(b->doc, q, &y);
  int same = npdf_page_render(a->doc, &x, 0.5, &s, &w, &h, &n) &&
             npdf_page_render(b->doc, &y, 0.5, &t, &w2, &h2, &m) && w == w2 && h == h2 && n == m &&
             memcmp(npdf_bytes_view(s, n), npdf_bytes_view(t, n), n) == 0;
  free(s);
  free(t);
  npdf_value_destroy(&x);
  npdf_value_destroy(&y);
  return same;
}

/* One page of a form, the page its links lead to, and nothing else. */
__unsafe static void test_extract(const file *form) {
  npdf_page_pick picks[2];
  pick(form, 1, &picks[0]);
  pick(form, 0, &picks[1]);
  npdf_copy_pages_report r = {0};
  file f;
  CHECK(copy(picks, 2, &f, &r));
  if (!f.doc) return;
  CHECK(!npdf_document_is_repaired(f.doc) && npdf_document_page_count(f.doc) == 2);
  CHECK(r.pages == 2 && r.fields == 3 && r.renamed_fields == 0 && r.dropped_links == 2);
  CHECK(r.losses == (NPDF_PAGES_NO_STRUCTURE | NPDF_PAGES_NO_SCRIPTS) && r.unreadable == 0);
  CHECK(looks_like(form, 1, &f, 0) && looks_like(form, 0, &f, 1));

  CHECK(field_is(&f, "address.street", "Main St") && field_is(&f, "own", "abc"));
  CHECK(!field_is(&f, "address.secret", "Hidden value"));
  CHECK(!contains(&f, "Secret page") && !contains(&f, "Hidden value"));
  CHECK(!contains(&f, "No widget") && !contains(&f, "StructTreeRoot"));
  CHECK(!contains(&f, "Unused layer") && contains(&f, "Hidden layer"));

  /* the first of three radio buttons is gone, so the others move up */
  CHECK(field_is(&f, "pick", "0"));
  CHECK(part_is(&f, 1, "Annots/1/AS", "/0") && part_is(&f, 1, "Annots/2/AS", "/Off"));
  CHECK(part_is(&f, 1, "Annots/1/Parent/Opt", "[<6F6E65> <74776F>]"));
  CHECK(part_is(&f, 1, "Annots/2/AP/N/1/Subtype", "/Form"));
  CHECK(part_is(&f, 1, "Annots/2/AP/N/2", "-"));

  /* what the form had set for all fields */
  CHECK(part_is(&f, 1, "Annots/0/Parent/DA", "/Helv 12 Tf 0 g"));
  CHECK(part_is(&f, 1, "Annots/3/Q", "1") && part_is(&f, 1, "Annots/3/DA", "/Own 9 Tf 0 g"));
  CHECK(part_is(&f, -1, "AcroForm/DR/Font/Own/BaseFont", "/Courier"));
  CHECK(part_is(&f, -1, "AcroForm/CO/0/T", "street") && part_is(&f, -1, "AcroForm/CO/1", "-"));

  /* a link by name, a web address, a note with its popup, a square */
  CHECK(leads_to(&f, 0, "Annots/0/Dest") == 1);
  CHECK(part_is(&f, 0, "Annots/1/A/URI", "https://example.com/"));
  CHECK(part_is(&f, 0, "Annots/2/Popup/Parent/Contents", "A note"));
  CHECK(part_is(&f, 0, "Annots/4/Subtype", "/Square") && part_is(&f, 0, "Annots/5", "-"));

  CHECK(r.bookmarks == 4 && npdf_document_outline_count(f.doc) == 4);
  CHECK(bookmark_is(&f, 0, "Part", 0, UINT32_MAX));
  CHECK(bookmark_is(&f, 1, "Form chapter", 1, 1));
  CHECK(bookmark_is(&f, 2, "Secret chapter", 1, UINT32_MAX));
  CHECK(bookmark_is(&f, 3, "Links", 2, 0));

  CHECK(npdf_document_layer_count(f.doc) == 3); /* one is the heading */
  CHECK(part_is(&f, -1, "OCProperties/D/OFF/0/Name", "Hidden layer"));
  CHECK(part_is(&f, -1, "PageLabels/Nums/1/St", "2") && part_is(&f, -1, "PageLabels/Nums/3/S", "/r"));
  CHECK(part_is(&f, -1, "Lang", "en"));
  npdf_value info;
  CHECK(npdf_document_get_info(f.doc, &info) && npdf_value_dict_get_const(&info, "Title"));
  npdf_value_destroy(&info);
  close_file(&f);
}

/* Two files whose fields and fonts have the same names, and a page twice. */
__unsafe static void test_merge(const file *form, const file *other) {
  npdf_page_pick picks[4];
  pick(form, 0, &picks[0]);
  pick(other, 0, &picks[1]);
  pick(form, 0, &picks[2]);
  pick(form, 3, &picks[3]);
  npdf_copy_pages_report r = {0};
  file f;
  picks[3].turn = -180;
  CHECK(copy(picks, 4, &f, &r));
  if (!f.doc) return;
  CHECK(r.fields == 9 && r.renamed_fields == 4);
  CHECK((r.losses & NPDF_PAGES_NO_SIGNATURES) != 0);
  CHECK(field_is(&f, "own", "abc") && field_is(&f, "own_2", "xyz") && field_is(&f, "own_3", "abc"));
  CHECK(field_is(&f, "address.street", "Main St") && field_is(&f, "address_2.street", "Main St"));
  CHECK(field_is(&f, "direct", "here") && field_is(&f, "signed", ""));
  CHECK(part_is(&f, 1, "Annots/1/AP", "-") && !contains(&f, "ByteRange"));
  CHECK(part_is(&f, 1, "Annots/0/DA", "/Own_2 8 Tf 1 0 0 rg"));
  CHECK(part_is(&f, -1, "AcroForm/DR/Font/Own_2/BaseFont", "/Times-Roman"));
  CHECK(part_is(&f, -1, "AcroForm/DR/Font/Helv_2", "-"));
  CHECK(part_is(&f, -1, "AcroForm/NeedAppearances", "true"));
  CHECK(part_is(&f, 3, "Rotate", "270") && part_is(&f, 0, "Rotate", "-"));
  CHECK(looks_like(form, 0, &f, 2));

  /* the copies are filled in one by one */
  file filled;
  npdf_memset_bytes(&filled, 0, sizeof(filled));
  npdf_writer *w = npdf_writer_create();
  if (w && npdf_writer_load_existing(w, npdf_bytes_view(f.data, f.size), f.size) &&
      npdf_writer_set_field_value(w, "address_2.street", "Elsewhere")) {
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t n = 0;
    if (npdf_writer_write_incremental(w, &out, &n)) {
      filled.size = n;
      filled.data = NPDF_VIEW(uint8_t *, out, n);
      open_file(&filled);
    }
  }
  if (w) npdf_writer_destroy(w);
  CHECK(filled.doc != NULL);
  if (filled.doc)
    CHECK(field_is(&filled, "address.street", "Main St") &&
          field_is(&filled, "address_2.street", "Elsewhere"));
  close_file(&filled);
  close_file(&f);
}

static void test_crop_and_errors(const file *form) {
  npdf_page_pick p;
  pick(form, 0, &p);
  npdf_copy_pages_report r = {0};
  file f;
  p.cropped = 1;
  p.crop[0] = -50;
  p.crop[1] = 400;
  p.crop[2] = 300;
  p.crop[3] = 5000;
  CHECK(copy(&p, 1, &f, &r) && part_is(&f, 0, "CropBox", "[0 400 300 800]"));
  close_file(&f);
  p.crop[0] = 700;
  p.crop[2] = 900;
  CHECK(!copy(&p, 1, &f, &r) && r.error);
  close_file(&f);
  pick(form, 0, &p);
  p.turn = 45;
  CHECK(!copy(&p, 1, &f, &r) && r.error);
  close_file(&f);
  pick(form, 4, &p);
  CHECK(!copy(&p, 1, &f, &r) && r.error);
  close_file(&f);
  CHECK(!copy(&p, 0, &f, &r) && r.error);
  close_file(&f);
}

/* All pages of an encrypted file, locked in the same way again. */
__unsafe static void test_encrypted(void) {
  file f;
  read_file("tests/fixtures/encryption/form-aes-256-r6.pdf", &f);
  npdf_page_pick locked_page;
  pick(&f, 0, &locked_page);
  file none;
  npdf_copy_pages_report why = {0};
  CHECK(!copy(&locked_page, 1, &none, &why) && why.error); /* needs a password */
  close_file(&none);
  if (f.doc) npdf_document_close(f.doc);
  f.doc = NULL;
  npdf_document_out d = {0};
  if (npdf_document_open_password(npdf_bytes_view(f.data, f.size), f.size, "usr", &d)) f.doc = d.doc;
  CHECK(f.doc != NULL);
  if (!f.doc) return;
  npdf_page_pick p;
  pick(&f, 0, &p);
  npdf_copy_pages_options opt = {0};
  npdf_copy_pages_report r = {0};
  for (int locked = 0; locked < 2; ++locked) {
    file g;
    npdf_memset_bytes(&g, 0, sizeof(g));
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t n = 0;
    opt.encrypt_like = locked ? f.doc : NULL;
    CHECK(npdf_copy_pages(&p, 1, &opt, &out, &n, &r));
    g.size = n;
    g.data = NPDF_VIEW(uint8_t *, out, n);
    npdf_document_out o = {0};
    if (npdf_document_open_password(npdf_bytes_view(g.data, g.size), g.size, locked ? "usr" : "", &o))
      g.doc = o.doc;
    CHECK(g.doc && npdf_document_has_encryption(g.doc) == locked);
    CHECK(g.doc && looks_like(&f, 0, &g, 0));
    CHECK(g.doc && npdf_document_form_field_count(g.doc) == npdf_document_form_field_count(f.doc));
    close_file(&g);
  }
  close_file(&f);
}

int main(void) {
  file form, other;
  read_file("tests/fixtures/forms/copy-form.pdf", &form);
  read_file("tests/fixtures/forms/copy-other.pdf", &other);
  CHECK(form.doc && other.doc);
  if (form.doc && other.doc) {
    test_extract(&form);
    test_merge(&form, &other);
    test_crop_and_errors(&form);
  }
  close_file(&form);
  close_file(&other);
  test_encrypted();
  if (failures) return 1;
  puts("page copying: all tests passed");
  return 0;
}
