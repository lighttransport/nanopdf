/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_annot_write.c — add/remove annotations through an incremental
 * update (npdf-annot-write.h).
 *
 * Fixtures (scripts/gen-forms-fixture.py):
 *   tests/fixtures/forms/form.pdf   page /Annots is a direct array (5 entries)
 *   tests/fixtures/forms/annots.pdf page /Annots is an indirect array (1)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-object.h"
#include "npdf-text-util.h"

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

/* Page 0's /Annots, resolved, into `out` (an array). */
static int page_annots(npdf_document *doc, npdf_value *out) {
  npdf_value page;
  npdf_value_init(&page);
  int ok = npdf_document_get_page(doc, 0, &page) && page.kind == NPDF_VALUE_DICT;
  if (ok) {
    const npdf_value *a = npdf_value_dict_get_const(&page, "Annots");
    ok = a && npdf_resolve_copy(doc, a, out) && out->kind == NPDF_VALUE_ARRAY;
  }
  npdf_value_destroy(&page);
  return ok;
}

/* Subtype name of annotation `i` in `annots`, checked against `want`. */
static int subtype_is(npdf_document *doc, const npdf_value *annots, size_t i,
                      const char *__null_terminated want, npdf_value *dict_out) {
  const npdf_value *ref = npdf_value_array_get_const(annots, i);
  if (!ref || !npdf_resolve_copy(doc, ref, dict_out) || dict_out->kind != NPDF_VALUE_DICT)
    return 0;
  const npdf_value *st = npdf_value_dict_get_const(dict_out, "Subtype");
  const char *_Nullable __null_terminated n = NULL;
  if (st && st->kind == NPDF_VALUE_NAME) n = npdf_value_name(st);
  return n && strcmp(n, want) == 0;
}

static size_t array_len(const npdf_value *dict, const char *__null_terminated key) {
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  return v && v->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(v) : 0;
}

/* Edit `path` with `edit` and reopen the result with `check`. */
static void run_case(const char *__null_terminated path, int indirect) {
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  int ok_read = read_file(path, &data, &size);
  if (!data) {
    fprintf(stderr, "cannot open %s\n", path);
    failures++;
    return;
  }
  CHECK(ok_read);
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) {
    free(data);
    return;
  }
  CHECK(npdf_writer_load_existing(w, data_v, size));
  const double rect[4] = {100, 120, 20, 100}; /* corners in either order */
  const double rgb[3] = {1, 0.8, 0};
  uint32_t hl = npdf_writer_add_annotation(w, 0, "Highlight", rect, rgb,
                                           "Pr\xc3\xbc" "fen");
  CHECK(hl != 0);
  uint32_t note = npdf_writer_add_annotation(w, 0, "Text", rect, NULL, NULL);
  CHECK(note != 0 && note != hl);
  CHECK(npdf_writer_add_annotation(w, 0, "Link", rect, NULL, NULL) == 0); /* unsupported */
  CHECK(npdf_writer_add_annotation(w, 7, "Square", rect, NULL, NULL) == 0); /* no page */
  CHECK(npdf_writer_remove_annotation(w, 0, 0)); /* drop the first original entry */
  CHECK(!npdf_writer_remove_annotation(w, 0, 99));

  uint8_t *__single _Owned _Nullable upd = NULL;
  size_t upd_size = 0;
  CHECK(npdf_writer_write_incremental(w, &upd, &upd_size));
  npdf_writer_destroy(w);
  size_t original = indirect ? 1 : 5;
  if (upd) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(upd, upd_size), upd_size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      npdf_value annots, hd, td;
      npdf_value_init(&annots);
      npdf_value_init(&hd);
      npdf_value_init(&td);
      CHECK(page_annots(doc, &annots));
      size_t n = npdf_value_array_length(&annots);
      CHECK(n == original - 1 + 2);
      if (n == original + 1) {
        CHECK(subtype_is(doc, &annots, n - 2, "Highlight", &hd));
        CHECK(subtype_is(doc, &annots, n - 1, "Text", &td));
        CHECK(array_len(&hd, "QuadPoints") == 8);
        CHECK(array_len(&hd, "C") == 3);
        CHECK(array_len(&hd, "Rect") == 4);
        const npdf_value *rv = npdf_value_dict_get_const(&hd, "Rect");
        const npdf_value *r0 = NULL;
        if (rv) r0 = npdf_value_array_get_const(rv, 0);
        CHECK(r0 && npdf_value_as_real(r0) == 20); /* normalized x0 */
        const npdf_value *c = npdf_value_dict_get_const(&hd, "Contents");
        CHECK(c && c->kind == NPDF_VALUE_STRING && npdf_value_string_size(c) == 2 + 2 * 6);
        CHECK(array_len(&td, "QuadPoints") == 0);
        CHECK(npdf_value_dict_get_const(&td, "Contents") == NULL);
      }
      /* An indirect /Annots stays indirect (its object was replaced). */
      if (indirect) {
        npdf_value page;
        npdf_value_init(&page);
        CHECK(npdf_document_get_page(doc, 0, &page));
        const npdf_value *a = npdf_value_dict_get_const(&page, "Annots");
        CHECK(a && a->kind == NPDF_VALUE_REFERENCE && a->ref.object_number == 4);
        npdf_value_destroy(&page);
      }
      npdf_value_destroy(&td);
      npdf_value_destroy(&hd);
      npdf_value_destroy(&annots);
      npdf_document_close(doc);
    }
    free(_Take(upd));
  }
  free(data);
}

int main(void) {
  run_case("tests/fixtures/forms/form.pdf", 0);
  run_case("tests/fixtures/forms/annots.pdf", 1);
  printf("annot_write: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
