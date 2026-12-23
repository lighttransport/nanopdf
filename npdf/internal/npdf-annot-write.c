/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-write.c — annotation add/remove (see npdf-annot-write.h).
 */
#include "npdf-annot-write.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-object.h"
#include "npdf-text-util.h"

/* 1 for text-markup subtypes, which need /QuadPoints. */
static int annot_is_markup(const char *__null_terminated _Noescape s) {
  return strcmp(s, "Highlight") == 0 || strcmp(s, "Underline") == 0 ||
         strcmp(s, "StrikeOut") == 0 || strcmp(s, "Squiggly") == 0;
}

static int annot_subtype_ok(const char *__null_terminated _Noescape s) {
  return annot_is_markup(s) || strcmp(s, "Text") == 0 || strcmp(s, "Square") == 0 ||
         strcmp(s, "Circle") == 0 || strcmp(s, "FreeText") == 0;
}

static int set_number_array(npdf_value *dict, const char *__null_terminated key,
                            const double *__counted_by(n) v, size_t n) {
  npdf_value arr;
  npdf_value_init(&arr);
  npdf_value_set_array(&arr);
  for (size_t i = 0; i < n; i++) {
    npdf_value num;
    npdf_value_init(&num);
    npdf_value_set_real(&num, v[i]);
    if (!npdf_value_array_push(&arr, &num)) {
      npdf_value_destroy(&num);
      npdf_value_destroy(&arr);
      return 0;
    }
    npdf_value_destroy(&num); /* moved: no-op */
  }
  int ok = npdf_value_dict_set(dict, key, &arr);
  npdf_value_destroy(&arr);
  return ok;
}

static int set_name(npdf_value *dict, const char *__null_terminated key,
                    const char *__null_terminated _Noescape name) {
  npdf_value n;
  npdf_value_init(&n);
  if (!npdf_value_set_name(&n, name)) {
    npdf_value_destroy(&n);
    return 0;
  }
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

/* Open the writer's current document (loaded bytes + pending update). The
 * caller closes the document, then frees *bytes. */
static int annot_open(npdf_writer *w, uint8_t *_Owned _Nullable *bytes,
                      npdf_document *_Owned _Nullable *doc) {
  size_t size = 0;
  int got = npdf_writer_current_bytes(w, bytes, &size);
  if (!*bytes) return 0;
  if (!got) return 0;
  const uint8_t *b = *bytes;
  npdf_document_out opened = {0};
  int ok = npdf_writer_open_revision(w, npdf_bytes_view(b, size), size, &opened);
  npdf_document *_Owned _Nullable d = _Take(opened.doc);
  if (!d) return 0;
  if (!ok) {
    npdf_document_close(d);
    return 0;
  }
  npdf_document *_Owned _Nullable old = _Take(*doc);
  if (old) npdf_document_close(old);
  *doc = d;
  return 1;
}

/* Load page `index`'s dict and its /Annots array (resolved copy). Sets
 * *annots_num when /Annots is an indirect array. */
static int annot_page(npdf_document *doc, uint32_t index, npdf_value *page,
                      npdf_value *annots, uint32_t *annots_num) {
  *annots_num = 0;
  if (!npdf_document_get_page(doc, index, page) || page->kind != NPDF_VALUE_DICT ||
      page->object_number == 0)
    return 0;
  const npdf_value *a = npdf_value_dict_get_const(page, "Annots");
  if (a && a->kind == NPDF_VALUE_REFERENCE) *annots_num = a->ref.object_number;
  if (!a || !npdf_resolve_copy(doc, a, annots) || annots->kind != NPDF_VALUE_ARRAY) {
    npdf_value_destroy(annots);
    npdf_value_init(annots);
    npdf_value_set_array(annots);
  }
  return 1;
}

/* Store the edited /Annots: into its own object, or into the page. */
static int annot_store(npdf_writer *w, npdf_value *page, npdf_value *annots,
                       uint32_t annots_num) {
  if (annots_num) return npdf_writer_replace_value(w, annots_num, annots);
  uint32_t page_num = page->object_number;
  if (!npdf_value_dict_set(page, "Annots", annots)) return 0;
  return npdf_writer_replace_value(w, page_num, page);
}

static int annot_build(npdf_value *annot, const npdf_value *page,
                       const char *__null_terminated _Noescape subtype,
                       const double *__counted_by(4) rect, const double *_Nullable __counted_by_or_null(3) rgb,
                       const char *_Nullable __null_terminated _Noescape contents);

static uint32_t annot_add(npdf_writer *w, npdf_document *doc, uint32_t page_index,
                          const char *__null_terminated _Noescape subtype,
                          const double *__counted_by(4) rect, const double *_Nullable __counted_by_or_null(3) rgb,
                          const char *_Nullable __null_terminated _Noescape contents) {
  npdf_value page, annots, annot;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  npdf_value_init(&annot);
  uint32_t annots_num = 0, num = 0;
  if (annot_page(doc, page_index, &page, &annots, &annots_num) &&
      annot_build(&annot, &page, subtype, rect, rgb, contents)) {
    num = npdf_writer_add_value(w, &annot);
    if (num) {
      npdf_value ref;
      npdf_value_init(&ref);
      npdf_value_set_reference(&ref, num, 0);
      if (!npdf_value_array_push(&annots, &ref) || !annot_store(w, &page, &annots, annots_num))
        num = 0;
      npdf_value_destroy(&ref);
    }
  }
  npdf_value_destroy(&annot);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return num;
}

/* Fill `annot` (a fresh value) for page `page`. Returns 1 on success. */
static int annot_build(npdf_value *annot, const npdf_value *page,
                       const char *__null_terminated _Noescape subtype,
                       const double *__counted_by(4) rect, const double *_Nullable __counted_by_or_null(3) rgb,
                       const char *_Nullable __null_terminated _Noescape contents) {
  double r[4] = {rect[0] < rect[2] ? rect[0] : rect[2], rect[1] < rect[3] ? rect[1] : rect[3],
                 rect[0] < rect[2] ? rect[2] : rect[0], rect[1] < rect[3] ? rect[3] : rect[1]};
  npdf_value_set_dict(annot);
  npdf_value pref, flags;
  npdf_value_init(&pref);
  npdf_value_init(&flags);
  npdf_value_set_reference(&pref, page->object_number, page->generation);
  npdf_value_set_integer(&flags, 4);
  int ok = set_name(annot, "Type", "Annot") && set_name(annot, "Subtype", subtype) &&
           set_number_array(annot, "Rect", r, 4) && npdf_value_dict_set(annot, "P", &pref) &&
           npdf_value_dict_set(annot, "F", &flags);
  npdf_value_destroy(&pref);
  npdf_value_destroy(&flags);
  if (ok && rgb) {
    double c[3] = {rgb[0], rgb[1], rgb[2]};
    for (int i = 0; i < 3; i++) c[i] = c[i] < 0 ? 0 : c[i] > 1 ? 1 : c[i];
    ok = set_number_array(annot, "C", c, 3);
  }
  if (ok && contents && contents[0]) ok = npdf_dict_set_text(annot, "Contents", contents);
  if (ok && annot_is_markup(subtype)) {
    double q[8] = {r[0], r[3], r[2], r[3], r[0], r[1], r[2], r[1]};
    ok = set_number_array(annot, "QuadPoints", q, 8);
  }
  if (ok && strcmp(subtype, "Text") == 0) ok = set_name(annot, "Name", "Note");
  if (ok && strcmp(subtype, "FreeText") == 0) {
    npdf_value da;
    npdf_value_init(&da);
    ok = npdf_value_set_string_literal(&da, "/Helv 12 Tf 0 g") &&
         npdf_value_dict_set(annot, "DA", &da);
    npdf_value_destroy(&da);
  }
  return ok;
}

int npdf_writer_append_page_annot(npdf_writer *w, npdf_document *doc, uint32_t page_index,
                                  uint32_t annot_num) {
  if (!w || !doc || annot_num == 0) return 0;
  npdf_value page, annots, ref;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  npdf_value_init(&ref);
  uint32_t annots_num = 0;
  npdf_value_set_reference(&ref, annot_num, 0);
  int ok = annot_page(doc, page_index, &page, &annots, &annots_num) &&
           npdf_value_array_push(&annots, &ref) && annot_store(w, &page, &annots, annots_num);
  npdf_value_destroy(&ref);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return ok;
}

uint32_t npdf_writer_add_annotation(npdf_writer *w, uint32_t page_index,
                                    const char *__null_terminated _Noescape subtype,
                                    const double rect[4], const double *_Nullable __counted_by_or_null(3) rgb,
                                    const char *_Nullable __null_terminated _Noescape contents) {
  if (!w || !rect || !annot_subtype_ok(subtype)) return 0;
  uint8_t *__single _Owned _Nullable bytes = NULL;
  npdf_document *_Owned _Nullable doc = NULL;
  uint32_t num = 0;
  int opened = annot_open(w, &bytes, &doc);
  if (doc) {
    if (opened) num = annot_add(w, doc, page_index, subtype, rect, rgb, contents);
  }
  if (doc) npdf_document_close(doc);
  if (bytes) free(_Take(bytes));
  return num;
}

static int annot_remove(npdf_writer *w, npdf_document *doc, uint32_t page_index,
                        uint32_t annot_index) {
  npdf_value page, annots, kept;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  npdf_value_init(&kept);
  uint32_t annots_num = 0;
  int ok = annot_page(doc, page_index, &page, &annots, &annots_num) &&
           annot_index < npdf_value_array_length(&annots);
  if (ok) {
    npdf_value_set_array(&kept);
    size_t n = npdf_value_array_length(&annots);
    for (size_t i = 0; i < n && ok; i++) {
      if (i == annot_index) continue;
      const npdf_value *item = npdf_value_array_get_const(&annots, i);
      npdf_value copy;
      npdf_value_init(&copy);
      ok = item && npdf_value_copy(&copy, item) && npdf_value_array_push(&kept, &copy);
      npdf_value_destroy(&copy);
    }
    if (ok) ok = annot_store(w, &page, &kept, annots_num);
  }
  npdf_value_destroy(&kept);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return ok;
}

int npdf_writer_remove_annotation(npdf_writer *w, uint32_t page_index, uint32_t annot_index) {
  if (!w) return 0;
  uint8_t *__single _Owned _Nullable bytes = NULL;
  npdf_document *_Owned _Nullable doc = NULL;
  int ok = 0;
  int opened = annot_open(w, &bytes, &doc);
  if (doc) {
    if (opened) ok = annot_remove(w, doc, page_index, annot_index);
  }
  if (doc) npdf_document_close(doc);
  if (bytes) free(_Take(bytes));
  return ok;
}
