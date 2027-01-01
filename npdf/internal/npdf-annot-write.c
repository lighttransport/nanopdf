/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-write.c — annotation add/remove (see npdf-annot-write.h).
 */
#include "npdf-annot-write.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-appearance.h"
#include "npdf-document.h"
#include "npdf-flate.h"
#include "npdf-forms.h"
#include "npdf-jpeg-write.h"
#include "npdf-object.h"
#include "npdf-render.h"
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
  if (!a || !npdf_resolve_copy(doc, a, annots) || annots->kind != NPDF_VALUE_ARRAY) {
    /* A new list, in the page: a wrong reference may name any object, even the page tree. */
    npdf_value_destroy(annots);
    npdf_value_init(annots);
    npdf_value_set_array(annots);
  } else if (a->kind == NPDF_VALUE_REFERENCE) {
    *annots_num = a->ref.object_number;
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

/* --- marks --- */

static int put(npdf_value *dict, const char *__null_terminated _Noescape key,
               npdf_value *_Empties v) {
  int ok = npdf_value_dict_set(dict, key, v);
  npdf_value_destroy(v);
  npdf_value_init(v);
  return ok;
}
static int put_number(npdf_value *dict, const char *__null_terminated _Noescape key, double n) {
  npdf_value v;
  npdf_value_init(&v);
  if (n == floor(n) && fabs(n) < 1e9) npdf_value_set_integer(&v, (int64_t)n);
  else npdf_value_set_real(&v, n);
  return put(dict, key, &v);
}
static int put_reference(npdf_value *dict, const char *__null_terminated _Noescape key,
                         uint32_t number) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_reference(&v, number, 0);
  return put(dict, key, &v);
}

/* Add a stream with `dict`, which gets its /Length. Returns its number, or 0. */
static uint32_t add_stream(npdf_writer *w, npdf_value *dict,
                                    const uint8_t *_Nullable __counted_by(size) data, size_t size) {
  npdf_buffer b = {0};
  uint32_t number = 0;
  if (put_number(dict, "Length", (double)size) && npdf_value_serialize(dict, &b)) {
    npdf_buffer_puts(&b, "\nstream\n");
    if (size && data) npdf_buffer_append(&b, data, size);
    npdf_buffer_puts(&b, "\nendstream");
    if (!b.failed) number = npdf_writer_add_object(w, npdf_bytes_view(b.data, b.size), b.size);
  }
  npdf_buffer_destroy(&b);
  return number;
}

/* Add 8-bit pixels: as JPEG if `quality`, or without loss. `mask` is the number of the opacity,
 * or 0. */
static uint32_t add_image(npdf_writer *w, const uint8_t *__counted_by(size) pixels,
                                   size_t size, uint32_t width, uint32_t height, int channels,
                                   int quality, uint32_t mask) {
  npdf_flate_out out = {0};
  npdf_value dict;
  npdf_value_init(&dict);
  npdf_value_set_dict(&dict);
  uint32_t number = 0;
  int ok = quality ? npdf_jpeg_encode(pixels, size, (int)width, (int)height, channels, quality, 0, &out)
                   : npdf_flate_deflate(pixels, size, &out);
  ok = ok && set_name(&dict, "Type", "XObject") && set_name(&dict, "Subtype", "Image") &&
       put_number(&dict, "Width", width) && put_number(&dict, "Height", height) &&
       set_name(&dict, "ColorSpace", channels == 3 ? "DeviceRGB" : "DeviceGray") &&
       put_number(&dict, "BitsPerComponent", 8) &&
       set_name(&dict, "Filter", quality ? "DCTDecode" : "FlateDecode") &&
       (!mask || put_reference(&dict, "SMask", mask));
  if (ok) number = add_stream(w, &dict, npdf_bytes_view(out.data, out.size), out.size);
  free(_Take(out.data));
  npdf_value_destroy(&dict);
  return number;
}

/* Size and number of components in a JPEG file. `adobe`: whether CMYK values are inverted. */
static int jpeg_header(const uint8_t *__counted_by(size) d, size_t size, uint32_t *width,
                       uint32_t *height, int *components, int *adobe) {
  size_t at = 2;
  if (size < 4 || d[0] != 0xFF || d[1] != 0xD8) return 0;
  while (at + 4 <= size) {
    if (d[at] != 0xFF) return 0;
    const uint8_t type = d[at + 1];
    if (type == 0xFF) { /* padding */
      ++at;
      continue;
    }
    const size_t length = (size_t)d[at + 2] << 8 | d[at + 3];
    if (length < 2 || length > size - at - 2) return 0;
    if (type == 0xEE && length >= 14 && d[at + 4] == 'A' && d[at + 5] == 'd' && d[at + 6] == 'o')
      *adobe = 1;
    if (type >= 0xC0 && type <= 0xCF && type != 0xC4 && type != 0xC8 && type != 0xCC) {
      if (length < 8 || type > 0xC2 || d[at + 4] != 8) return 0; /* others are not for PDF */
      *height = (uint32_t)d[at + 5] << 8 | d[at + 6];
      *width = (uint32_t)d[at + 7] << 8 | d[at + 8];
      *components = d[at + 9];
      return *width && *height && (*components == 1 || *components == 3 || *components == 4);
    }
    if (type == 0xDA) return 0;
    at += 2 + length;
  }
  return 0;
}

int npdf_jpeg_size(const uint8_t *__counted_by(size) data, size_t size, uint32_t *width,
                   uint32_t *height) {
  int components = 0, adobe = 0;
  return jpeg_header(data, size, width, height, &components, &adobe);
}

static uint32_t add_jpeg(npdf_writer *w, const npdf_mark *m) {
  const uint8_t *_Nullable __bidi_indexable jpeg = m->jpeg;
  uint32_t width = 0, height = 0, number = 0;
  int components = 0, adobe = 0;
  if (!jpeg || !jpeg_header(jpeg, m->jpeg_size, &width, &height, &components, &adobe)) return 0;
  npdf_value dict;
  npdf_value_init(&dict);
  npdf_value_set_dict(&dict);
  static const double inverted[8] = {1, 0, 1, 0, 1, 0, 1, 0};
  if (set_name(&dict, "Type", "XObject") && set_name(&dict, "Subtype", "Image") &&
      put_number(&dict, "Width", width) && put_number(&dict, "Height", height) &&
      set_name(&dict, "ColorSpace",
               components == 1 ? "DeviceGray" : components == 3 ? "DeviceRGB" : "DeviceCMYK") &&
      put_number(&dict, "BitsPerComponent", 8) && set_name(&dict, "Filter", "DCTDecode") &&
      (components != 4 || !adobe || set_number_array(&dict, "Decode", inverted, 8)))
    number = add_stream(w, &dict, jpeg, m->jpeg_size);
  npdf_value_destroy(&dict);
  return number;
}

/* The picture of a stamp. Few colors are a drawing or a signature: these are kept exactly. */
static uint32_t add_rgba(npdf_writer *w, const npdf_mark *m) {
  const size_t n = (size_t)m->image_width * m->image_height;
  if (!m->image || !n || m->image_width > 30000 || m->image_height > 30000 || m->image_size != 4 * n)
    return 0;
  uint8_t *rgb = malloc(3 * n), *alpha = malloc(n);
  uint32_t number = 0;
  if (rgb && alpha) {
    const uint8_t *__bidi_indexable from = npdf_bytes_view(m->image, m->image_size);
    int clear = 0;
    size_t steps = 0; /* pixels that differ from the one before */
    for (size_t i = 0; i < n; ++i) {
      for (int k = 0; k < 3; ++k) rgb[3 * i + k] = from[4 * i + k];
      alpha[i] = from[4 * i + 3];
      clear |= alpha[i] != 255;
      steps += i && memcmp(rgb + 3 * i, rgb + 3 * i - 3, 3) != 0;
    }
    uint32_t mask = clear ? add_image(w, npdf_bytes_view(alpha, n), n, m->image_width,
                                      m->image_height, 1, 0, 0) : 0;
    if (!clear || mask)
      number = add_image(w, npdf_bytes_view(rgb, 3 * n), 3 * n, m->image_width, m->image_height, 3,
                         steps > n / 4 ? 90 : 0, mask);
  }
  free(rgb);
  free(alpha);
  return number;
}

static int is_text_markup(npdf_mark_kind k) {
  return k == NPDF_MARK_HIGHLIGHT || k == NPDF_MARK_UNDERLINE || k == NPDF_MARK_SQUIGGLY ||
         k == NPDF_MARK_STRIKEOUT;
}

/* The place of a mark: x0, y0, x1, y1. Returns 0 if it has none. */
static int mark_rect(const npdf_mark *m, double r[4]) {
  const int line = m->kind == NPDF_MARK_LINE || m->kind == NPDF_MARK_ARROW;
  const int drawn = line || m->kind == NPDF_MARK_INK || (is_text_markup(m->kind) && m->point_count);
  if (drawn) {
    const double *_Nullable __bidi_indexable p = m->points;
    const size_t n = m->point_count;
    if (!p || n > 1000000 || (line ? n != 2 : is_text_markup(m->kind) ? n % 4 != 0 : n < 2)) return 0;
    r[0] = r[1] = INFINITY;
    r[2] = r[3] = -INFINITY;
    for (size_t i = 0; i < n; ++i) {
      if (!isfinite(p[2 * i]) || !isfinite(p[2 * i + 1])) return 0;
      r[0] = fmin(r[0], p[2 * i]);
      r[1] = fmin(r[1], p[2 * i + 1]);
      r[2] = fmax(r[2], p[2 * i]);
      r[3] = fmax(r[3], p[2 * i + 1]);
    }
    if (!is_text_markup(m->kind)) {
      /* Room for the pen, and for the head of an arrow. */
      const double width = m->width > 0 ? m->width : 1;
      const double room = m->kind == NPDF_MARK_ARROW ? 6 + 4 * width : width;
      r[0] -= room;
      r[1] -= room;
      r[2] += room;
      r[3] += room;
    }
  } else {
    r[0] = fmin(m->rect[0], m->rect[2]);
    r[1] = fmin(m->rect[1], m->rect[3]);
    r[2] = fmax(m->rect[0], m->rect[2]);
    r[3] = fmax(m->rect[1], m->rect[3]);
  }
  return isfinite(r[0]) && isfinite(r[1]) && isfinite(r[2]) && isfinite(r[3]) &&
         fabs(r[0]) < 1e7 && fabs(r[1]) < 1e7 && fabs(r[2]) < 1e7 && fabs(r[3]) < 1e7 &&
         r[2] > r[0] && r[3] > r[1];
}

static const char *_Static __null_terminated subtype_of(npdf_mark_kind k) {
  switch (k) {
    case NPDF_MARK_SQUARE: return "Square";
    case NPDF_MARK_CIRCLE: return "Circle";
    case NPDF_MARK_LINE:
    case NPDF_MARK_ARROW: return "Line";
    case NPDF_MARK_INK: return "Ink";
    case NPDF_MARK_HIGHLIGHT: return "Highlight";
    case NPDF_MARK_UNDERLINE: return "Underline";
    case NPDF_MARK_SQUIGGLY: return "Squiggly";
    case NPDF_MARK_STRIKEOUT: return "StrikeOut";
    case NPDF_MARK_TEXT: return "FreeText";
    case NPDF_MARK_NOTE: return "Text";
    case NPDF_MARK_IMAGE: return "Stamp";
    case NPDF_MARK_LINK: return "Link";
  }
  return "Square";
}

/* What a mark of its kind needs. */
static int describe(const npdf_mark *m, npdf_document *doc, npdf_value *annot) {
  const double *_Nullable __bidi_indexable p = m->points;
  const size_t numbers = 2 * m->point_count;
  double c[3];
  for (int i = 0; i < 3; ++i) c[i] = fmin(1, fmax(0, m->color[i]));
  int ok = 1;
  if (m->kind == NPDF_MARK_LINK) {
    npdf_value target, dest, fit;
    npdf_value_init(&target);
    npdf_value_init(&dest);
    npdf_value_init(&fit);
    const uint32_t number = npdf_document_object_of_page(doc, m->target);
    static const double none[3] = {0, 0, 0};
    npdf_value_set_array(&dest);
    npdf_value_set_reference(&target, number, 0);
    ok = number && npdf_value_set_name(&fit, "Fit") && npdf_value_array_push(&dest, &target) &&
         npdf_value_array_push(&dest, &fit) && put(annot, "Dest", &dest) &&
         set_number_array(annot, "Border", none, 3);
    npdf_value_destroy(&target);
    npdf_value_destroy(&dest);
    npdf_value_destroy(&fit);
    return ok;
  }
  if (m->opacity > 0 && m->opacity < 1) ok = put_number(annot, "CA", m->opacity);
  if (m->kind == NPDF_MARK_IMAGE) return ok;
  if (m->kind == NPDF_MARK_TEXT) {
    char da[128];
    const double size = m->font_size > 0 && m->font_size < 1000 ? m->font_size : 12;
    snprintf(da, sizeof(da), "%.3f %.3f %.3f rg /Helv %.2f Tf", c[0], c[1], c[2], size);
    npdf_value v;
    npdf_value_init(&v);
    ok = ok && npdf_value_set_string_literal(&v, da) && put(annot, "DA", &v);
    npdf_value_destroy(&v);
    return ok;
  }
  ok = ok && set_number_array(annot, "C", c, 3);
  if (m->kind == NPDF_MARK_NOTE) return ok && set_name(annot, "Name", "Note");
  if (is_text_markup(m->kind)) return ok && (!p || set_number_array(annot, "QuadPoints", p, numbers));
  if (m->filled) ok = ok && set_number_array(annot, "IC", c, 3);
  if (m->kind == NPDF_MARK_LINE || m->kind == NPDF_MARK_ARROW)
    ok = ok && p && set_number_array(annot, "L", p, 4);
  if (m->kind == NPDF_MARK_ARROW) {
    npdf_value ends, end;
    npdf_value_init(&ends);
    npdf_value_init(&end);
    npdf_value_set_array(&ends);
    ok = ok && npdf_value_set_name(&end, "None") && npdf_value_array_push(&ends, &end) &&
         npdf_value_set_name(&end, "OpenArrow") && npdf_value_array_push(&ends, &end) &&
         put(annot, "LE", &ends);
    npdf_value_destroy(&end);
    npdf_value_destroy(&ends);
  }
  if (m->kind == NPDF_MARK_INK) {
    npdf_value holder;
    npdf_value_init(&holder);
    npdf_value_set_dict(&holder);
    ok = ok && p && set_number_array(&holder, "InkList", p, numbers);
    npdf_value strokes, stroke;
    npdf_value_init(&strokes);
    npdf_value_init(&stroke);
    npdf_value_set_array(&strokes);
    const npdf_value *points = npdf_value_dict_get_const(&holder, "InkList");
    ok = ok && points && npdf_value_copy(&stroke, points) && npdf_value_array_push(&strokes, &stroke) &&
         put(annot, "InkList", &strokes);
    npdf_value_destroy(&stroke);
    npdf_value_destroy(&strokes);
    npdf_value_destroy(&holder);
  }
  npdf_value style;
  npdf_value_init(&style);
  npdf_value_set_dict(&style);
  const int dashed = m->dash[0] > 0 && m->dash[1] >= 0;
  const double dash[2] = {m->dash[0], m->dash[1]};
  ok = ok && put_number(&style, "W", m->width > 0 ? m->width : 1) &&
       set_name(&style, "S", dashed ? "D" : "S") &&
       (!dashed || set_number_array(&style, "D", dash, 2)) && put(annot, "BS", &style);
  npdf_value_destroy(&style);
  return ok;
}

/* Store the picture of a mark. */
static int draw_mark(npdf_writer *w, npdf_document *doc, const npdf_mark *m,
                              npdf_value *annot, const double r[4], int rotation, size_t *missing) {
  const int upright = m->kind == NPDF_MARK_TEXT || m->kind == NPDF_MARK_IMAGE;
  double box[4] = {r[0], r[1], r[2], r[3]};
  npdf_buffer content = {0};
  npdf_value resources, form, acroform, ap;
  npdf_value_init(&resources);
  npdf_value_init(&form);
  npdf_value_init(&acroform);
  npdf_value_init(&ap);
  npdf_value_set_dict(&form);
  npdf_value_set_dict(&ap);
  int ok = set_name(&form, "Type", "XObject") && set_name(&form, "Subtype", "Form");
  if (upright) {
    /* It is drawn lying at the origin, and turned as the page is. */
    static const double turns[4][6] = {
        {1, 0, 0, 1, 0, 0}, {0, 1, -1, 0, 0, 0}, {-1, 0, 0, -1, 0, 0}, {0, -1, 1, 0, 0, 0}};
    const int across = rotation == 90 || rotation == 270;
    box[2] = across ? r[3] - r[1] : r[2] - r[0];
    box[3] = across ? r[2] - r[0] : r[3] - r[1];
    box[0] = box[1] = 0;
    if (rotation) ok = ok && set_number_array(&form, "Matrix", turns[rotation / 90 % 4], 6);
  }
  if (m->kind == NPDF_MARK_IMAGE) {
    npdf_value list;
    npdf_value_init(&list);
    npdf_value_set_dict(&list);
    npdf_value_set_dict(&resources);
    const uint32_t image = m->jpeg ? add_jpeg(w, m) : add_rgba(w, m);
    ok = ok && image && put_reference(&list, "I", image) && put(&resources, "XObject", &list);
    npdf_value_destroy(&list);
    npdf_buffer_printf(&content, "%.3f 0 0 %.3f 0 0 cm /I Do", box[2], box[3]);
  } else if (ok) {
    npdf_value shown;
    size_t lost = 0;
    npdf_value_init(&shown);
    npdf_annot_acroform(doc, &acroform);
    ok = npdf_value_copy(&shown, annot) && set_number_array(&shown, "Rect", box, 4) &&
         npdf_annot_stored_appearance(doc, w, &shown, &acroform, &content, &resources, &lost);
    *missing += lost;
    npdf_value_destroy(&shown);
  }
  ok = ok && !content.failed && set_number_array(&form, "BBox", box, 4) &&
       put(&form, "Resources", &resources);
  const uint32_t number =
      ok ? add_stream(w, &form, npdf_bytes_view(content.data, content.size), content.size) : 0;
  ok = number && put_reference(&ap, "N", number) && put(annot, "AP", &ap);
  npdf_buffer_destroy(&content);
  npdf_value_destroy(&ap);
  npdf_value_destroy(&acroform);
  npdf_value_destroy(&form);
  npdf_value_destroy(&resources);
  return ok;
}

/* Append to `content` what draws the picture of an annotation, with `form` as the name of that:
 * its box, turned by its matrix, fills the rectangle (ISO 32000-1, 12.5.5). */
static void show_form(npdf_buffer *content, const npdf_mark *m, const double r[4],
                      int rotation, uint32_t form) {
  double x = 0, y = 0;
  if (m->kind == NPDF_MARK_TEXT || m->kind == NPDF_MARK_IMAGE) {
    /* It lies at the origin, turned: see draw_mark(). */
    x = rotation == 90 || rotation == 180 ? r[2] : r[0];
    y = rotation == 180 || rotation == 270 ? r[3] : r[1];
  }
  npdf_buffer_printf(content, "q 1 0 0 1 %.4f %.4f cm /NpdfMark%u Do Q\n", x, y, form);
}

/* Draw `content` over what is on the page already, with `forms` as resources. */
static int draw_over(npdf_writer *w, npdf_document *doc, npdf_value *page,
                              const npdf_buffer *content, const npdf_value *forms) {
  npdf_value dict, resources, xobjects, contents, list, ref;
  npdf_value_init(&dict);
  npdf_value_init(&resources);
  npdf_value_init(&xobjects);
  npdf_value_init(&contents);
  npdf_value_init(&list);
  npdf_value_init(&ref);
  const npdf_value *v = npdf_value_dict_get_const(page, "Resources");
  int ok = !v || npdf_resolve_copy(doc, v, &resources);
  if (resources.kind != NPDF_VALUE_DICT) npdf_value_set_dict(&resources);
  v = npdf_value_dict_get_const(&resources, "XObject");
  ok = ok && (!v || npdf_resolve_copy(doc, v, &xobjects));
  if (xobjects.kind != NPDF_VALUE_DICT) npdf_value_set_dict(&xobjects);
  const size_t n = npdf_value_dict_length(forms);
  const npdf_dict_entry *_Nullable __bidi_indexable e = npdf_value_dict_entries(forms);
  for (size_t i = 0; ok && e && i < n; ++i) {
    ok = e[i].key && npdf_value_copy(&ref, &e[i].value) &&
         npdf_value_dict_set(&xobjects, e[i].key, &ref);
    npdf_value_destroy(&ref);
    npdf_value_init(&ref);
  }
  ok = ok && put(&resources, "XObject", &xobjects) && put(page, "Resources", &resources);

  /* What the page's own content leaves behind must not matter. */
  static const uint8_t save[] = {'q', '\n'};
  npdf_value_set_dict(&dict);
  const uint32_t before = ok ? add_stream(w, &dict, save, sizeof(save)) : 0;
  npdf_buffer over = {0};
  npdf_buffer_puts(&over, "\nQ\n");
  if (content->size) npdf_buffer_append(&over, npdf_bytes_view(content->data, content->size), content->size);
  const uint32_t after = ok && !over.failed
      ? add_stream(w, &dict, npdf_bytes_view(over.data, over.size), over.size) : 0;
  npdf_buffer_destroy(&over);
  ok = before && after;
  npdf_value_set_array(&list);
  npdf_value_set_reference(&ref, before, 0);
  ok = ok && npdf_value_array_push(&list, &ref);
  v = npdf_value_dict_get_const(page, "Contents");
  if (ok && v) {
    ok = npdf_resolve_copy(doc, v, &contents);
    if (contents.kind == NPDF_VALUE_ARRAY) {
      for (size_t i = 0; ok && i < npdf_value_array_length(&contents); ++i) {
        const npdf_value *part = npdf_value_array_get_const(&contents, i);
        npdf_value_destroy(&ref);
        npdf_value_init(&ref);
        ok = part && npdf_value_copy(&ref, part) && npdf_value_array_push(&list, &ref);
      }
    } else if (v->kind == NPDF_VALUE_REFERENCE && contents.kind == NPDF_VALUE_STREAM) {
      npdf_value_destroy(&ref);
      npdf_value_init(&ref);
      ok = npdf_value_copy(&ref, v) && npdf_value_array_push(&list, &ref);
    }
  }
  npdf_value_destroy(&ref);
  npdf_value_init(&ref);
  npdf_value_set_reference(&ref, after, 0);
  ok = ok && npdf_value_array_push(&list, &ref) && put(page, "Contents", &list);
  npdf_value_destroy(&ref);
  npdf_value_destroy(&list);
  npdf_value_destroy(&contents);
  npdf_value_destroy(&xobjects);
  npdf_value_destroy(&resources);
  npdf_value_destroy(&dict);
  return ok;
}

/* Add the marks of the page of marks[first] that follow. */
static int add_page_marks(npdf_writer *w, npdf_document *doc,
                                   const npdf_mark *__counted_by(count) marks, size_t first,
                                   size_t count, int flat, size_t *missing) {
  npdf_value page, annots, annot, ref, forms;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  npdf_value_init(&forms);
  npdf_value_set_dict(&forms);
  npdf_buffer content = {0};
  uint32_t annots_num = 0;
  const uint32_t index = marks[first].page;
  npdf_page_view view = {0};
  int ok = annot_page(doc, index, &page, &annots, &annots_num);
  const int rotation = npdf_document_page_view(doc, index, &view) ? view.rotation : 0;
  for (size_t i = first; ok && i < count; ++i) {
    if (marks[i].page != index) continue;
    double r[4];
    npdf_value_init(&annot);
    npdf_value_init(&ref);
    ok = mark_rect(&marks[i], r) &&
         annot_build(&annot, &page, subtype_of(marks[i].kind), r, NULL, marks[i].text) &&
         describe(&marks[i], doc, &annot) &&
         (marks[i].kind == NPDF_MARK_LINK ||
          draw_mark(w, doc, &marks[i], &annot, r, rotation, missing));
    if (flat && marks[i].kind != NPDF_MARK_LINK && marks[i].kind != NPDF_MARK_NOTE) {
      const npdf_value *ap = ok ? npdf_value_dict_get_const(&annot, "AP") : NULL;
      const npdf_value *form = ap ? npdf_value_dict_get_const(ap, "N") : NULL;
      ok = form && form->kind == NPDF_VALUE_REFERENCE;
      if (ok) {
        char name[32];
        snprintf(name, sizeof(name), "NpdfMark%u", form->ref.object_number);
        show_form(&content, &marks[i], r, rotation, form->ref.object_number);
        ok = put_reference(&forms, name, form->ref.object_number);
      }
    } else {
      const uint32_t number = ok ? npdf_writer_add_value(w, &annot) : 0;
      npdf_value_set_reference(&ref, number, 0);
      ok = number && npdf_value_array_push(&annots, &ref);
    }
    npdf_value_destroy(&ref);
    npdf_value_destroy(&annot);
  }
  ok = ok && !content.failed && (!content.size || draw_over(w, doc, &page, &content, &forms)) &&
       annot_store(w, &page, &annots, annots_num);
  npdf_buffer_destroy(&content);
  npdf_value_destroy(&forms);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return ok;
}

static int place_marks(npdf_writer *w, const npdf_mark *__counted_by(count) marks, size_t count,
                       int flat, size_t *_Nullable missing) {
  size_t lost = 0;
  if (missing) *missing = 0;
  if (!w || !marks) return 0;
  if (!count) return 1;
  uint8_t *__single _Owned _Nullable bytes = NULL;
  npdf_document *_Owned _Nullable doc = NULL;
  int ok = annot_open(w, &bytes, &doc);
  if (doc) {
    for (size_t i = 0; ok && i < count; ++i) {
      double r[4];
      ok = mark_rect(&marks[i], r) && marks[i].page < npdf_document_page_count(doc) &&
           (marks[i].kind != NPDF_MARK_LINK || marks[i].target < npdf_document_page_count(doc));
    }
    for (size_t i = 0; ok && i < count; ++i) {
      size_t before = 0;
      while (before < i && marks[before].page != marks[i].page) ++before;
      if (before == i) ok = add_page_marks(w, doc, marks, i, count, flat, &lost);
    }
    npdf_document_close(doc);
  }
  if (bytes) free(_Take(bytes));
  if (missing) *missing = lost;
  return ok;
}

int npdf_writer_add_marks(npdf_writer *w, const npdf_mark *__counted_by(count) marks, size_t count,
                          size_t *_Nullable missing) {
  return place_marks(w, marks, count, 0, missing);
}

int npdf_writer_draw_marks(npdf_writer *w, const npdf_mark *__counted_by(count) marks,
                           size_t count, size_t *_Nullable missing) {
  return place_marks(w, marks, count, 1, missing);
}
