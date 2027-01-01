/* SPDX-License-Identifier: Apache-2.0
 * npdf-redact.c — remove what is in parts of pages, for good
 *
 * Runs the content of a page, keeping track of positions as the text extraction does, and
 * writes it again. Operators that show nothing in an area are copied byte for byte. The
 * others are replaced: text by the characters outside, with the gap as a movement; images
 * by copies with blank pixels; lines and shapes by their parts outside. Forms are copied
 * if anything in them changes. The changes are an update of the file, which is then
 * rewritten without the replaced objects.
 */
#include "npdf-redact.h"
#include "npdf-worklist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-color.h"
#include "npdf-content.h"
#include "npdf-document.h"
#include "npdf-flate.h"
#include "npdf-font.h"
#include "npdf-forms.h"
#include "npdf-imap.h"
#include "npdf-jpeg-write.h"
#include "npdf-shrink.h"
#include "npdf-text-util.h"
#include "npdf-writer.h"

#define MAX_DEPTH 28
#define MAX_STATES 512
#define MAX_FONTS 1024
#define MAX_MARKS 128
#define MAX_OPERATIONS 20000000
#define MAX_POINTS 4000000
#define MAX_IMAGE_BYTES ((size_t)1 << 30)

typedef struct {
  double x0, y0, x1, y1;
} box;

typedef struct {
  double ctm[6], size, spacing, word, hscale, leading, rise;
  npdf_font *_Nullable _Unchecked font;
} state;

typedef struct {
  npdf_font font;
  uint32_t number;
  uint64_t scope;
  char name[64];
} font_slot;

/* A step of a path, in page coordinates. 'c' uses all points, 'h' none. */
typedef struct {
  double x[3], y[3];
  char op;
} step;

typedef struct {
  step *_Owned _Nullable __counted_by_or_null(cap) at;
  size_t count, cap;
} path;

/* A marked part of the content with a text that stands for it. */
typedef struct {
  size_t from, to; /* its operator in the output */
  size_t removed;  /* c->removed at its beginning */
  int has_text;
  int64_t id; /* /MCID, or -1 */
  uint32_t properties; /* object number, or 0 */
  char tag[64];
} mark;

typedef struct {
  npdf_document *_Unchecked doc;
  npdf_writer *_Unchecked writer;
  box *_Owned _Nullable __counted_by_or_null(area_cap) areas; /* of the page */
  size_t area_count, area_cap;
  font_slot *_Nullable _Unchecked fonts[MAX_FONTS];
  size_t font_count;
  state gs;
  state states[MAX_STATES];
  size_t state_count;
  double tm[6], tlm[6];
  mark marks[MAX_MARKS];
  size_t mark_count;
  uint64_t scope, next_scope;
  npdf_imap checked; /* patterns that are fine */
  npdf_imap pages;   /* numbers of the pages that were changed */
  npdf_imap replaced; /* images and forms that have a copy without what was removed */
  npdf_imap texts;    /* properties whose replacement text is for something that was removed */
  npdf_imap gone;    /* annotations that were removed */
  npdf_imap fields;  /* fields that lost a widget */
  size_t removed;    /* things taken out so far */
  size_t operations;
  uint32_t next_name;
  const char *_Nullable _Unchecked __null_terminated error;
  npdf_redact_report report;
} redactor;

/* A content stream that is written anew. */
typedef struct {
  npdf_buffer out;
  npdf_value resources;
  int changed;
} target;

static npdf_document *doc_of(const redactor *c) {
  __unsafe { return c->doc; }
}
static npdf_writer *writer_of(const redactor *c) {
  __unsafe { return c->writer; }
}
static npdf_font *state_font_of(const state *s) {
  __unsafe { return s->font; }
}
static box *__bidi_indexable areas_of(const redactor *c) {
  if (!c->areas) abort();
  return c->areas;
}
static step *__bidi_indexable steps_of(const path *p) {
  if (!p->at) abort();
  return p->at;
}
static state *__bidi_indexable states_of(redactor *c) {
  return c->states;
}
static int grow_areas(redactor *c) {
  if (c->area_count < c->area_cap) return 1;
  size_t n = c->area_cap ? c->area_cap * 2 : 32;
  if (n > SIZE_MAX / sizeof(box)) return 0;
  box *old = _Take(c->areas);
  const size_t old_cap = c->area_cap;
  box *p = (box *)malloc(n * sizeof(*p));
  if (!p) {
    c->area_cap = old_cap;
    c->areas = old;
    return 0;
  }
  if (c->area_count)
    npdf_memcpy_bytes(p, old, c->area_count * sizeof(*p));
  free(old);
  c->area_cap = n;
  c->areas = p;
  return 1;
}
static int grow_path(path *p) {
  if (p->count < p->cap) return 1;
  size_t n = p->cap ? p->cap * 2 : 32;
  if (n > SIZE_MAX / sizeof(step)) return 0;
  step *old = _Take(p->at);
  const size_t old_cap = p->cap;
  step *next = (step *)malloc(n * sizeof(*next));
  if (!next) {
    p->cap = old_cap;
    p->at = old;
    return 0;
  }
  if (p->count) npdf_memcpy_bytes(next, old, p->count * sizeof(*next));
  free(old);
  p->cap = n;
  p->at = next;
  return 1;
}
static void drop_path(path *_Empties p) {
  free(_Take(p->at));
  p->cap = p->count = 0;
  p->at = NULL;
}
static void drop_buffer(npdf_buffer *_Empties b) {
  npdf_buffer_destroy(b);
}
static int append(npdf_buffer *to, const npdf_buffer *from) {
  if (from->failed) to->failed = 1;
  if (from->size) npdf_buffer_append(to, npdf_bytes_view(from->data, from->size), from->size);
  return !to->failed;
}

static int fail(redactor *c, const char *__null_terminated why) {
  if (!c->error) c->error = why;
  return 0;
}

/* --- the file --- */

static int resolve(redactor *c, const npdf_value *v, npdf_value *out) {
  return npdf_resolve_copy(doc_of(c), v, out);
}
static void load(redactor *c, uint32_t number, uint16_t generation,
                 npdf_resolved_object *out) {
  npdf_document_load_object(doc_of(c), number, generation, out);
}
static int decode_data(redactor *c, const npdf_value *stream, uint32_t number,
                       uint16_t generation, npdf_decoded_stream *out) {
  return npdf_document_decode_stream(doc_of(c), stream, number, generation, out);
}
static int replace_object(redactor *c, uint32_t number, const npdf_value *v) {
  return npdf_writer_replace_value(writer_of(c), number, v);
}

/* --- values --- */

static int is_name(const npdf_value *_Nullable v, const char *__null_terminated _Noescape name) {
  const char *_Nullable __null_terminated n =
      v && v->kind == NPDF_VALUE_NAME ? npdf_value_name(v) : NULL;
  return n && strcmp(n, name) == 0;
}
static int put(npdf_value *dict, const char *__null_terminated _Noescape key,
               npdf_value *_Empties v) {
  int ok = npdf_value_dict_set(dict, key, v);
  npdf_value_destroy(v);
  npdf_value_init(v);
  return ok;
}
static int put_name(npdf_value *dict, const char *__null_terminated _Noescape key,
                    const char *__null_terminated _Noescape name) {
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_name(&v, name);
  ok = put(dict, key, &v) && ok;
  return ok;
}
static int put_integer(npdf_value *dict, const char *__null_terminated _Noescape key, int64_t n) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_integer(&v, n);
  return put(dict, key, &v);
}
static int put_reference(npdf_value *dict, const char *__null_terminated _Noescape key,
                         uint32_t number) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_reference(&v, number, 0);
  return put(dict, key, &v);
}
/* A null value counts as absent. */
static int take_out(npdf_value *dict, const char *__null_terminated _Noescape key) {
  if (!npdf_value_dict_get_const(dict, key)) return 1;
  npdf_value none;
  npdf_value_init(&none);
  npdf_value_set_null(&none);
  return put(dict, key, &none);
}
static int refers_to(const npdf_value *dict, const char *__null_terminated _Noescape key,
                     const npdf_imap *set) {
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  return v && v->kind == NPDF_VALUE_REFERENCE && npdf_imap_contains(set, v->ref.object_number);
}
/* A copy of what dict[key] is or refers to; null if there is none. */
static int get(redactor *c, const npdf_value *dict,
                        const char *__null_terminated _Noescape key, npdf_value *out) {
  npdf_value_init(out);
  const npdf_value *v =
      dict->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(dict, key) : NULL;
  return v && resolve(c, v, out);
}
static int64_t integer_of(redactor *c, const npdf_value *dict,
                          const char *__null_terminated _Noescape key, int64_t fallback) {
  npdf_value v;
  int64_t n = get(c, dict, key, &v) && v.kind == NPDF_VALUE_NUMBER ? npdf_value_as_integer(&v)
                                                                 : fallback;
  npdf_value_destroy(&v);
  return n;
}
static size_t numbers_of(redactor *c, const npdf_value *dict,
                         const char *__null_terminated _Noescape key,
                         double *__counted_by(max) out, size_t max) {
  npdf_value list, item;
  size_t n = 0;
  if (get(c, dict, key, &list) && list.kind == NPDF_VALUE_ARRAY) {
    for (; n < max && n < npdf_value_array_length(&list); ++n) {
      const npdf_value *v = npdf_value_array_get_const(&list, n);
      npdf_value_init(&item);
      int ok = 0;
      ok = v && resolve(c, v, &item);
      ok = ok && item.kind == NPDF_VALUE_NUMBER;
      if (ok) out[n] = npdf_value_as_real(&item);
      npdf_value_destroy(&item);
      if (!ok) break;
    }
  }
  npdf_value_destroy(&list);
  return n;
}

/* Add a stream, or replace object `number`; `dict` loses what described the old data. Returns
 * its number, or 0. */
static uint32_t add_stream(redactor *c, uint32_t number, npdf_value *dict, const uint8_t *__counted_by(size) data,
                                    size_t size) {
  npdf_buffer b = {0};
  uint32_t done = 0;
  if (put_integer(dict, "Length", (int64_t)size) && take_out(dict, "F") &&
      npdf_value_serialize(dict, &b)) {
    npdf_buffer_puts(&b, "\nstream\n");
    if (size) npdf_buffer_append(&b, data, size);
    npdf_buffer_puts(&b, "\nendstream");
    const uint8_t *__bidi_indexable all = npdf_bytes_view(b.data, b.size);
    if (b.failed) done = 0;
    else {
      if (!number) done = npdf_writer_add_object(writer_of(c), all, b.size);
      else if (npdf_writer_replace_object(writer_of(c), number, 0, all, b.size)) done = number;
    }
  }
  npdf_buffer_destroy(&b);
  return done;
}

static uint32_t add_packed(redactor *c, uint32_t number, npdf_value *dict,
                                    const npdf_buffer *content) {
  npdf_flate_out z = {0};
  uint32_t done = 0;
  if (!content->failed && content->size &&
      npdf_flate_deflate(npdf_bytes_view(content->data, content->size), content->size, &z) &&
      put_name(dict, "Filter", "FlateDecode") && take_out(dict, "DecodeParms"))
    done = add_stream(c, number, dict, npdf_bytes_view(z.data, z.size), z.size);
  else if (!content->failed && !content->size && take_out(dict, "Filter") &&
           take_out(dict, "DecodeParms"))
    done = add_stream(c, number, dict, (const uint8_t *)" ", 1);
  free(_Take(z.data));
  return done;
}

/* An entry of a kind of resources, by name, as it is in the file. */
static int resource(redactor *c, const npdf_value *resources, const char *__null_terminated kind,
                    const char *__null_terminated _Noescape name, npdf_value *out) {
  npdf_value list;
  npdf_value_init(out);
  int found = 0;
  if (get(c, resources, kind, &list) && list.kind == NPDF_VALUE_DICT) {
    const npdf_value *v = npdf_value_dict_get_const(&list, name);
    found = v && npdf_value_copy(out, v);
  }
  npdf_value_destroy(&list);
  return found;
}

/* Add an object to the resources under a new name. */
static int add_resource(redactor *c, target *t, const char *__null_terminated kind,
                        npdf_value *v, char name[32]) {
  npdf_value list;
  get(c, &t->resources, kind, &list);
  if (list.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&list);
    npdf_value_set_dict(&list);
  }
  char fresh[32];
  do {
    snprintf(fresh, sizeof(fresh), "Rd%u", (unsigned)++c->next_name);
  } while (npdf_value_dict_get_const(&list, fresh));
  npdf_memcpy_bytes(name, fresh, sizeof(fresh));
  int ok = put(&list, fresh, v) &&
           put(&t->resources, kind, &list);
  npdf_value_destroy(&list);
  return ok || fail(c, "out of memory");
}

/* --- geometry --- */

static box bounds(const double *__counted_by(2 * n) points, size_t n) {
  box b = {INFINITY, INFINITY, -INFINITY, -INFINITY};
  for (size_t i = 0; i < n; ++i) {
    b.x0 = fmin(b.x0, points[2 * i]);
    b.y0 = fmin(b.y0, points[2 * i + 1]);
    b.x1 = fmax(b.x1, points[2 * i]);
    b.y1 = fmax(b.y1, points[2 * i + 1]);
  }
  return b;
}
static int meet(box a, box b) {
  return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}
/* The rectangle `r`, given in the coordinates of `m`. */
static box placed(const double m[6], const double r[4]) {
  double p[8];
  npdf_matrix_point(m, r[0], r[1], &p[0], &p[1]);
  npdf_matrix_point(m, r[2], r[1], &p[2], &p[3]);
  npdf_matrix_point(m, r[2], r[3], &p[4], &p[5]);
  npdf_matrix_point(m, r[0], r[3], &p[6], &p[7]);
  return bounds(p, 4);
}
static int invert(const double m[6], double out[6]) {
  double d = m[0] * m[3] - m[1] * m[2];
  if (!isfinite(d) || fabs(d) < 1e-300) return 0;
  out[0] = m[3] / d;
  out[1] = -m[1] / d;
  out[2] = -m[2] / d;
  out[3] = m[0] / d;
  out[4] = (m[2] * m[5] - m[3] * m[4]) / d;
  out[5] = (m[1] * m[4] - m[0] * m[5]) / d;
  for (int i = 0; i < 6; ++i)
    if (!isfinite(out[i])) return 0;
  return 1;
}
static int any_area(const redactor *c, box b) {
  const box *__bidi_indexable a = areas_of(c);
  for (size_t i = 0; i < c->area_count; ++i)
    if (meet(a[i], b)) return 1;
  return 0;
}
/* Whether enough of something with these bounds is in an area: more than a part of its width
 * and height, or half of an area that is thinner. What the area cuts only at its edge can
 * still be seen, and a character of the next line may reach into it. */
static int is_hit(const redactor *c, box b, double part_x, double part_y) {
  const box *__bidi_indexable a = areas_of(c);
  for (size_t i = 0; i < c->area_count; ++i) {
    double w = fmin(a[i].x1, b.x1) - fmax(a[i].x0, b.x0);
    double h = fmin(a[i].y1, b.y1) - fmax(a[i].y0, b.y0);
    if (w > fmin(part_x * (b.x1 - b.x0), 0.5 * (a[i].x1 - a[i].x0)) &&
        h > fmin(part_y * (b.y1 - b.y0), 0.5 * (a[i].y1 - a[i].y0)))
      return 1;
  }
  return 0;
}

/* The part of a line inside a box, from t0 to t1 of its length. */
static int inside(box a, double x0, double y0, double x1, double y1, double *t0, double *t1) {
  const double d[4] = {x0 - x1, x1 - x0, y0 - y1, y1 - y0};
  const double q[4] = {x0 - a.x0, a.x1 - x0, y0 - a.y0, a.y1 - y0};
  double from = 0, to = 1;
  for (int i = 0; i < 4; ++i) {
    if (d[i] == 0) {
      if (q[i] <= 0) return 0;
    } else if (d[i] < 0) {
      from = fmax(from, q[i] / d[i]);
    } else {
      to = fmin(to, q[i] / d[i]);
    }
  }
  *t0 = from;
  *t1 = to;
  return from < to;
}

/* --- writing numbers and strings --- */

static void put_number(npdf_buffer *b, double v) {
  char s[400];
  if (!isfinite(v) || fabs(v) > 1e30) v = 0;
  int n = fabs(v) < 0.01 ? snprintf(s, sizeof(s), "%.9f", v) : snprintf(s, sizeof(s), "%.5f", v);
  while (n > 1 && s[n - 1] == '0') s[--n] = 0;
  if (n > 1 && s[n - 1] == '.') s[--n] = 0;
  npdf_buffer_puts(b, s);
  npdf_buffer_puts(b, " ");
}
static void put_hex(npdf_buffer *b, uint8_t byte) {
  static const char digits[] = "0123456789ABCDEF";
  const uint8_t two[2] = {(uint8_t)digits[byte >> 4], (uint8_t)digits[byte & 15]};
  npdf_buffer_append(b, two, 2);
}

/* --- text --- */

__unsafe static int select_font(redactor *c, const npdf_value *resources, const char *name) {
  npdf_value ref;
  uint32_t number = 0;
  c->gs.font = NULL;
  if (resource(c, resources, "Font", name, &ref) && ref.kind == NPDF_VALUE_REFERENCE)
    number = ref.ref.object_number;
  npdf_value_destroy(&ref);
  for (size_t i = 0; i < c->font_count; ++i) {
    font_slot *s = c->fonts[i];
    if (number ? s->number == number : !s->number && s->scope == c->scope && !strcmp(s->name, name)) {
      c->gs.font = &s->font;
      return 1;
    }
  }
  if (c->font_count == MAX_FONTS) return fail(c, "too many fonts");
  font_slot *s = calloc(1, sizeof(*s));
  if (!s || !npdf_font_load(c->doc, resources, name, &s->font)) {
    free(s);
    return fail(c, "a font cannot be read");
  }
  s->number = number;
  s->scope = c->scope;
  snprintf(s->name, sizeof(s->name), "%.63s", name);
  c->fonts[c->font_count++] = s;
  c->gs.font = &s->font;
  return 1;
}

/* Bytes of the next character, 0 if there is none; its code goes to `code`. */
static size_t next_code(const npdf_font *f, const uint8_t *__counted_by(n) s, size_t n,
                        uint32_t *code) {
  char scratch[64];
  npdf_decoded_char d = npdf_font_decode_view(f, s, n, scratch);
  *code = d.code;
  return d.used;
}

static void move_pen(redactor *c, double distance, int down) {
  c->tm[4] += c->tm[down ? 2 : 0] * distance;
  c->tm[5] += c->tm[down ? 3 : 1] * distance;
}
static void next_line(redactor *c, double tx, double ty) {
  c->tlm[4] += c->tlm[0] * tx + c->tlm[2] * ty;
  c->tlm[5] += c->tlm[1] * tx + c->tlm[3] * ty;
  npdf_memcpy_bytes(c->tm, c->tlm, sizeof(c->tm));
}

/* Show a string: append what is outside of the areas to `tj`, the inside of an array for
 * TJ, and count what is not in `hits`. */
static int show(redactor *c, const uint8_t *__counted_by(n) s, size_t n, npdf_buffer *tj,
                         size_t *hits) {
  const npdf_font *_Nullable f = state_font_of(&c->gs);
  if (!n) return 1;
  if (!f) return fail(c, "text without a font");
  if (f->dictionary.kind != NPDF_VALUE_DICT || f->no_metrics)
    return fail(c, "the widths of a font are not known");
  int open = 0;
  for (size_t i = 0; i < n;) {
    f = state_font_of(&c->gs);
    if (!f) return fail(c, "text without a font");
    uint32_t code = 0;
    size_t used = next_code(f, s + i, n - i, &code);
    if (!used || used > n - i) return fail(c, "text cannot be read");
    const double size = c->gs.size;
    const double extra = c->gs.spacing + (s[i] == 32 && used == 1 ? c->gs.word : 0);
    double width = npdf_font_width(f, code) / 1000 * size;
    double advance = (width + extra) * c->gs.hscale, dx = 0, dy = 0;
    if (f->vertical) {
      double vx, vy, w1;
      npdf_font_vertical_metrics(f, code, &vx, &vy, &w1);
      dx = -vx / 1000 * size * c->gs.hscale;
      dy = -vy / 1000 * size;
      advance = w1 / 1000 * size + extra;
    }
    double up = f->ascent / 1000 * size, low = f->descent / 1000 * size;
    if (f->ascent <= f->descent) {
      up = 0.8 * size;
      low = -0.2 * size;
    }
    /* Some fonts leave much space, in which the next line would be. */
    if (size > 0) {
      up = fmin(up, 0.95 * size);
      low = fmax(low, -0.25 * size);
    } else {
      up = fmax(up, 0.95 * size);
      low = fmin(low, -0.25 * size);
    }
    /* Accents may have no width: they are drawn around the pen. */
    double left = 0, right = width * c->gs.hscale;
    if (fabs(right) < 0.05 * fabs(size)) {
      left = -0.3 * size;
      right = 0.3 * size;
    }
    double m[6];
    npdf_memcpy_bytes(m, c->gs.ctm, sizeof(m));
    npdf_matrix_concat(m, c->tm);
    const double r[4] = {left + dx, low + c->gs.rise + dy, right + dx, up + c->gs.rise + dy};
    box b = placed(m, r);
    if (!isfinite(b.x0) || !isfinite(b.y0) || !isfinite(b.x1) || !isfinite(b.y1))
      return fail(c, "the place of a text is not known");
    const int upright = fabs(m[0]) + fabs(m[3]) >= fabs(m[1]) + fabs(m[2]);
    if (is_hit(c, b, upright ? 0.1 : 0.25, upright ? 0.25 : 0.1)) {
      if (open) npdf_buffer_puts(tj, ">");
      open = 0;
      double unit = size * (f->vertical ? 1 : c->gs.hscale);
      if (unit != 0) put_number(tj, -advance / unit * 1000);
      ++*hits;
    } else {
      if (!open) npdf_buffer_puts(tj, "<");
      open = 1;
      for (size_t k = 0; k < used; ++k) put_hex(tj, s[i + k]);
    }
    move_pen(c, advance, f->vertical);
    i += used;
  }
  if (open) npdf_buffer_puts(tj, ">");
  return 1;
}

/* --- paths --- */

/* Add a step whose points go through `m`. */
static int add_through(redactor *c, path *p, char op, const double m[6],
                       const double *__counted_by(2 * n) points, size_t n) {
  if (p->count >= MAX_POINTS) return fail(c, "a path is too long");
  int ok = grow_path(p);
  if (!ok) return fail(c, "out of memory");
  if (p->count && op != 'm' && op != 'h' && steps_of(p)[p->count - 1].op == 'h') {
    /* It goes on from where the closed part began. */
    size_t i = p->count - 1;
    while (i > 0 && steps_of(p)[i].op != 'm') --i;
    step again = steps_of(p)[i];
    again.op = 'm';
    steps_of(p)[p->count++] = again;
    ok = grow_path(p);
    if (!ok) return fail(c, "out of memory");
  }
  step s = {{0}, {0}, 0};
  s.op = op;
  for (size_t i = 0; i < n && i < 3; ++i) {
    npdf_matrix_point(m, points[2 * i], points[2 * i + 1], &s.x[i], &s.y[i]);
    if (!isfinite(s.x[i]) || !isfinite(s.y[i])) return fail(c, "a path is out of range");
  }
  steps_of(p)[p->count++] = s;
  return 1;
}

/* A step of the content. */
static int add_step(redactor *c, path *p, char op, const double *__counted_by(2 * n) points,
                    size_t n) {
  double m[6];
  npdf_memcpy_bytes(m, c->gs.ctm, sizeof(m));
  return add_through(c, p, op, m, points, n);
}
/* A point of a polygon, in page coordinates. */
static int add_corner(redactor *c, path *p, double x, double y) {
  static const double same[6] = {1, 0, 0, 1, 0, 0};
  const double q[2] = {x, y};
  return add_through(c, p, p->count ? 'l' : 'm', same, q, 1);
}

/* 0 after the end. */
static char op_char(const npdf_content_token *t, size_t i) {
  if (i >= t->op_len || !t->op) return 0;
  const char *__bidi_indexable opv = npdf_chars_view(__null_terminated_to_indexable(t->op), t->op_len);
  return opv[i];
}

/* The end of the subpath that begins at `from`. */
static size_t subpath_end(const path *p, size_t from) {
  const step *__bidi_indexable s = steps_of(p);
  size_t i = from + 1;
  while (i < p->count && s[i].op != 'm' && s[i - 1].op != 'h') ++i;
  return i;
}

/* Whether any part of the outline is in an area. Around a whole area the shape is the same
 * in all of it, which tells nothing. */
static int crosses(const redactor *c, const path *p, size_t from, size_t to, int filled) {
  const step *__bidi_indexable s = steps_of(p);
  const box *__bidi_indexable a = areas_of(c);
  double x = 0, y = 0, sx = 0, sy = 0;
  for (size_t i = from; i <= to; ++i) {
    char op = i < to ? s[i].op : 'h';
    if (i == to && !filled) break;
    double nx = op == 'h' ? sx : s[i].x[op == 'c' ? 2 : 0];
    double ny = op == 'h' ? sy : s[i].y[op == 'c' ? 2 : 0];
    if (op == 'm' || i == from) {
      if (op == 'h') return 0;
      sx = nx;
      sy = ny;
    } else {
      for (size_t k = 0; k < c->area_count; ++k) {
        double t0, t1;
        if (op == 'c') {
          const double q[8] = {x, y, s[i].x[0], s[i].y[0], s[i].x[1], s[i].y[1], nx, ny};
          box b = bounds(q, 4);
          b.x1 = fmax(b.x1, b.x0 + 1e-9);
          b.y1 = fmax(b.y1, b.y0 + 1e-9);
          if (meet(a[k], b)) return 1;
        } else if (x == nx && y == ny) {
          if (x > a[k].x0 && x < a[k].x1 && y > a[k].y0 && y < a[k].y1) return 1;
        } else if (inside(a[k], x, y, nx, ny, &t0, &t1)) {
          return 1;
        }
      }
    }
    x = nx;
    y = ny;
  }
  return 0;
}

/* Add a subpath with its curves as lines, and its end. */
static int flatten(redactor *c, const path *p, size_t from, size_t to, path *out, int close) {
  double x = 0, y = 0, sx = 0, sy = 0;
  int ok = 1, closed = 0;
  for (size_t i = from; ok && i < to; ++i) {
    const step s = steps_of(p)[i];
    if (s.op == 'c') {
      double length = hypot(s.x[0] - x, s.y[0] - y) + hypot(s.x[1] - s.x[0], s.y[1] - s.y[0]) +
                      hypot(s.x[2] - s.x[1], s.y[2] - s.y[1]);
      int n = (int)fmin(64, fmax(4, ceil(sqrt(length) * 2)));
      for (int k = 1; ok && k <= n; ++k) {
        double t = (double)k / n, u = 1 - t;
        ok = add_corner(
            c, out,
            u * u * u * x + 3 * u * u * t * s.x[0] + 3 * u * t * t * s.x[1] + t * t * t * s.x[2],
            u * u * u * y + 3 * u * u * t * s.y[0] + 3 * u * t * t * s.y[1] + t * t * t * s.y[2]);
      }
      x = s.x[2];
      y = s.y[2];
    } else if (s.op == 'h') {
      closed = 1;
    } else {
      x = s.x[0];
      y = s.y[0];
      ok = add_corner(c, out, x, y);
      if (i == from) {
        sx = x;
        sy = y;
      }
    }
  }
  if (ok && (closed || close)) ok = add_corner(c, out, sx, sy);
  return ok;
}

/* Write points of the page in the coordinates of the content. */
static void put_point(npdf_buffer *b, const double back[6], double x, double y,
                      const char *__null_terminated op) {
  double u, v;
  npdf_matrix_point(back, x, y, &u, &v);
  put_number(b, u);
  put_number(b, v);
  npdf_buffer_puts(b, op);
}
static void put_subpath(npdf_buffer *b, const double back[6], const path *p, size_t from,
                        size_t to) {
  const step *__bidi_indexable s = steps_of(p);
  for (size_t i = from; i < to; ++i) {
    if (s[i].op == 'h') {
      npdf_buffer_puts(b, "h ");
    } else if (s[i].op == 'c') {
      put_point(b, back, s[i].x[0], s[i].y[0], "");
      put_point(b, back, s[i].x[1], s[i].y[1], "");
      put_point(b, back, s[i].x[2], s[i].y[2], "c ");
    } else {
      put_point(b, back, s[i].x[0], s[i].y[0], s[i].op == 'm' ? "m " : "l ");
    }
  }
}

/* Keep the part of a polygon on one side: axis 0 is x; `less` keeps smaller values. */
static int cut(redactor *c, const path *in, path *out, int axis, double at, int less) {
  out->count = 0;
  const size_t n = in->count;
  for (size_t i = 0; i < n; ++i) {
    const step a = steps_of(in)[i ? i - 1 : n - 1], b = steps_of(in)[i];
    const double pa = axis ? a.y[0] : a.x[0], pb = axis ? b.y[0] : b.x[0];
    const int in_a = less ? pa <= at : pa >= at, in_b = less ? pb <= at : pb >= at;
    if (in_a != in_b) {
      const double t = (at - pa) / (pb - pa);
      if (!add_corner(c, out, axis ? a.x[0] + (b.x[0] - a.x[0]) * t : at,
                      axis ? at : a.y[0] + (b.y[0] - a.y[0]) * t))
        return 0;
    }
    if (in_b && !add_corner(c, out, b.x[0], b.y[0])) return 0;
  }
  return 1;
}

/* Write a polygon without its parts in the areas from `first` on: what is left of an area,
 * right of it, below and above. The pieces are one path, so no seams show. */
typedef struct {
  path p;
  size_t first;
} npdf_poly_task;

__unsafe static int npdf_poly_push(npdf_worklist *stack, path *p, size_t first) {
  npdf_poly_task *task = (npdf_poly_task *)calloc(1, sizeof(*task));
  if (!task) return 0;
  task->p = *p;
  p->count = 0;
  p->cap = 0;
  p->at = NULL;
  task->first = first;
  if (!npdf_worklist_push(stack, (uintptr_t)task)) {
    drop_path(&task->p);
    free(task);
    return 0;
  }
  return 1;
}

__unsafe static int put_polygon(redactor *c, npdf_buffer *b, const double back[6], const path *p,
                                size_t first) {
  if (p->count < 3) return 1;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  path root = {0};
  const step *__bidi_indexable src = steps_of(p);
  for (size_t i = 0; i < p->count; ++i) {
    if (!add_corner(c, &root, src[i].x[0], src[i].y[0])) {
      drop_path(&root);
      npdf_worklist_destroy(&stack);
      return fail(c, "out of memory");
    }
  }
  if (!npdf_poly_push(&stack, &root, first)) {
    drop_path(&root);
    npdf_worklist_destroy(&stack);
    return fail(c, "out of memory");
  }
  int ok = 1;
  while (stack.count && ok) {
    npdf_poly_task *task =
        __unsafe_forge_single(npdf_poly_task *, (void *)npdf_worklist_pop(&stack));
    path cur = task->p;
    size_t k = task->first;
    free(task);
    if (cur.count < 3) {
      drop_path(&cur);
      continue;
    }
    box a = {0, 0, 0, 0}, all = {INFINITY, INFINITY, -INFINITY, -INFINITY};
    const step *__bidi_indexable cs = steps_of(&cur);
    for (size_t i = 0; i < cur.count; ++i) {
      all.x0 = fmin(all.x0, cs[i].x[0]);
      all.x1 = fmax(all.x1, cs[i].x[0]);
      all.y0 = fmin(all.y0, cs[i].y[0]);
      all.y1 = fmax(all.y1, cs[i].y[0]);
    }
    for (; k < c->area_count; ++k) {
      a = areas_of(c)[k];
      if (meet(a, all)) break;
    }
    if (k == c->area_count) {
      const step *__bidi_indexable cs2 = steps_of(&cur);
      for (size_t i = 0; i < cur.count; ++i)
        put_point(b, back, cs2[i].x[0], cs2[i].y[0], i ? "l " : "m ");
      npdf_buffer_puts(b, "h ");
      if (!(!b->failed || fail(c, "out of memory"))) ok = 0;
      drop_path(&cur);
      continue;
    }
    path leftA = {0}, leftB = {0}, left = {0}, middle = {0}, low = {0}, high = {0};
    int step_ok = cut(c, &cur, &leftA, 0, a.x0, 1) &&
                  cut(c, &cur, &leftB, 0, a.x1, 0) &&
                  cut(c, &cur, &left, 0, a.x0, 0) &&
                  cut(c, &left, &middle, 0, a.x1, 1) &&
                  cut(c, &middle, &low, 1, a.y0, 1) &&
                  cut(c, &middle, &high, 1, a.y1, 0);
    if (step_ok) {
      /* Reverse push order so the stack pops leftA, leftB, low, high. */
      step_ok = npdf_poly_push(&stack, &high, k + 1) &&
                npdf_poly_push(&stack, &low, k + 1) &&
                npdf_poly_push(&stack, &leftB, k + 1) &&
                npdf_poly_push(&stack, &leftA, k + 1);
    }
    if (!step_ok) ok = 0;
    drop_path(&cur);
    drop_path(&leftA);
    drop_path(&leftB);
    drop_path(&left);
    drop_path(&middle);
    drop_path(&low);
    drop_path(&high);
  }
  while (stack.count) {
    npdf_poly_task *task =
        __unsafe_forge_single(npdf_poly_task *, (void *)npdf_worklist_pop(&stack));
    drop_path(&task->p);
    free(task);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

/* The area that a path encloses, without the areas. */
static int put_filled(redactor *c, npdf_buffer *b, const double back[6], const path *p) {
  int ok = 1;
  for (size_t i = 0, end; ok && i < p->count; i = end) {
    end = subpath_end(p, i);
    if (!crosses(c, p, i, end, 1)) {
      put_subpath(b, back, p, i, end);
      continue;
    }
    path flat = {0};
    ok = flatten(c, p, i, end, &flat, 0) && put_polygon(c, b, back, &flat, 0);
    drop_path(&flat);
  }
  return ok;
}

typedef struct {
  double x, y;
  int down; /* the pen is at x, y */
} pen;

/* Write a line without its parts in the areas from `k` on. */
typedef struct {
  double x0, y0, x1, y1;
  size_t k;
  int action; /* 0 segment, 1 reset pen */
} npdf_line_task;

__unsafe static void put_line(redactor *c, npdf_buffer *b, const double back[6], pen *at,
                              double x0, double y0, double x1, double y1, size_t k) {
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  npdf_line_task *first = (npdf_line_task *)malloc(sizeof(*first));
  if (!first) {
    npdf_worklist_destroy(&stack);
    return;
  }
  first->x0 = x0; first->y0 = y0; first->x1 = x1; first->y1 = y1;
  first->k = k;
  first->action = 0;
  if (!npdf_worklist_push(&stack, (uintptr_t)first)) {
    free(first);
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count) {
    npdf_line_task *task =
        __unsafe_forge_single(npdf_line_task *, (void *)npdf_worklist_pop(&stack));
    double ax0 = task->x0, ay0 = task->y0, ax1 = task->x1, ay1 = task->y1;
    size_t kk = task->k;
    int action = task->action;
    free(task);
    if (action == 1) {
      at->down = 0;
      continue;
    }
    double t0 = 0, t1 = 0;
    for (; kk < c->area_count; ++kk)
      if (inside(areas_of(c)[kk], ax0, ay0, ax1, ay1, &t0, &t1)) break;
    if (kk == c->area_count) {
      if (!at->down || at->x != ax0 || at->y != ay0) put_point(b, back, ax0, ay0, "m ");
      put_point(b, back, ax1, ay1, "l ");
      at->x = ax1;
      at->y = ay1;
      at->down = 1;
      continue;
    }
    const double dx = ax1 - ax0, dy = ay1 - ay0;
    if (t1 < 1) {
      npdf_line_task *right = (npdf_line_task *)malloc(sizeof(*right));
      if (right) {
        right->x0 = ax0 + dx * t1; right->y0 = ay0 + dy * t1;
        right->x1 = ax1; right->y1 = ay1;
        right->k = kk + 1;
        right->action = 0;
        if (!npdf_worklist_push(&stack, (uintptr_t)right)) free(right);
      }
    }
    npdf_line_task *rst = (npdf_line_task *)malloc(sizeof(*rst));
    if (rst) {
      rst->x0 = rst->y0 = rst->x1 = rst->y1 = 0;
      rst->k = 0;
      rst->action = 1;
      if (!npdf_worklist_push(&stack, (uintptr_t)rst)) free(rst);
    }
    if (t0 > 0) {
      npdf_line_task *left = (npdf_line_task *)malloc(sizeof(*left));
      if (left) {
        left->x0 = ax0; left->y0 = ay0;
        left->x1 = ax0 + dx * t0; left->y1 = ay0 + dy * t0;
        left->k = kk + 1;
        left->action = 0;
        if (!npdf_worklist_push(&stack, (uintptr_t)left)) free(left);
      }
    }
  }
  npdf_worklist_destroy(&stack);
}

/* An edge that runs through an area, by the number of its end, and a point of it there. 0 if
 * there is none. */
static size_t cut_edge(const redactor *c, const path *flat, double *x, double *y) {
  const step *__bidi_indexable s = steps_of(flat);
  const box *__bidi_indexable a = areas_of(c);
  double t0 = 0, t1 = 0;
  for (size_t i = 1; i < flat->count; ++i)
    for (size_t k = 0; k < c->area_count; ++k)
      if (inside(a[k], s[i - 1].x[0], s[i - 1].y[0], s[i].x[0], s[i].y[0], &t0, &t1)) {
        *x = s[i - 1].x[0] + (s[i].x[0] - s[i - 1].x[0]) * (t0 + t1) / 2;
        *y = s[i - 1].y[0] + (s[i].y[0] - s[i - 1].y[0]) * (t0 + t1) / 2;
        return i;
      }
  return 0;
}

/* The outline itself, without its parts in the areas. */
static int put_stroked(redactor *c, npdf_buffer *b, const double back[6], const path *p,
                       int close) {
  int ok = 1;
  for (size_t i = 0, end; ok && i < p->count; i = end) {
    end = subpath_end(p, i);
    if (!crosses(c, p, i, end, close && end == p->count)) {
      put_subpath(b, back, p, i, end);
      if (close && end == p->count) npdf_buffer_puts(b, "h ");
      continue;
    }
    path flat = {0};
    ok = flatten(c, p, i, end, &flat, close && end == p->count);
    pen at = {0, 0, 0};
    const int closed = steps_of(p)[end - 1].op == 'h' || (close && end == p->count);
    double mx = 0, my = 0;
    size_t first = closed ? cut_edge(c, &flat, &mx, &my) : 0;
    if (ok && first) {
      /* Begin inside of an area, so that no corner is left open. The last point is the first. */
      const size_t n = flat.count - 1;
      double x = mx, y = my;
      for (size_t k = 0; k < n; ++k) {
        const step e = steps_of(&flat)[(first + k) % n];
        put_line(c, b, back, &at, x, y, e.x[0], e.y[0], 0);
        x = e.x[0];
        y = e.y[0];
      }
      put_line(c, b, back, &at, x, y, mx, my, 0);
    } else {
      for (size_t k = 1; ok && k < flat.count; ++k) {
        const step s = steps_of(&flat)[k - 1], e = steps_of(&flat)[k];
        put_line(c, b, back, &at, s.x[0], s.y[0], e.x[0], e.y[0], 0);
      }
    }
    drop_path(&flat);
  }
  return ok;
}

typedef struct {
  path steps;
  npdf_buffer raw; /* the operators as they are */
  int clip;        /* 1 for W, 2 for W* */
  int moved;       /* the coordinates changed in between */
} pending_path;

/* Paint: `op` is the operator, without the star of the even-odd rule. */
static int paint(redactor *c, target *t, pending_path *p, char op, int even_odd) {
  const int close = op == 's' || op == 'b';
  const int stroke = op == 'S' || op == 's' || op == 'B' || op == 'b';
  const int fill = op == 'f' || op == 'F' || op == 'B' || op == 'b';
  int touched = 0, ok = 1;
  if (stroke || fill || p->clip)
    for (size_t i = 0, end; !touched && i < p->steps.count; i = end) {
      end = subpath_end(&p->steps, i);
      touched = crosses(c, &p->steps, i, end, fill || p->clip || close);
    }
  if (!touched && !p->moved) {
    ok = append(&t->out, &p->raw);
    if (p->clip) npdf_buffer_puts(&t->out, p->clip == 2 ? "W* " : "W ");
    const uint8_t same[3] = {(uint8_t)op, even_odd ? '*' : '\n', '\n'};
    npdf_buffer_append(&t->out, same, even_odd ? 3 : 2);
  } else {
    double back[6];
    if (invert(c->gs.ctm, back)) {
      if (fill) {
        ok = put_filled(c, &t->out, back, &p->steps);
        npdf_buffer_puts(&t->out, even_odd ? "f*\n" : "f\n");
      }
      if (ok && stroke) {
        ok = put_stroked(c, &t->out, back, &p->steps, close);
        npdf_buffer_puts(&t->out, "S\n");
      }
      if (ok && p->clip) {
        size_t before = t->out.size;
        ok = put_filled(c, &t->out, back, &p->steps);
        if (t->out.size == before) npdf_buffer_puts(&t->out, "0 0 0 0 re "); /* clip all */
        npdf_buffer_puts(&t->out, p->clip == 2 ? "W* n\n" : "W n\n");
      }
    } else if (p->clip) { /* everything is on one line */
      npdf_buffer_puts(&t->out, "0 0 0 0 re W n\n");
    }
    t->changed = 1;
    if (touched && (stroke || fill)) {
      ++c->report.shapes;
      ++c->removed;
    }
  }
  p->steps.count = 0;
  drop_buffer(&p->raw);
  p->clip = p->moved = 0;
  return ok;
}

/* --- images --- */

static int last_filter_is(redactor *c, const npdf_value *dict,
                          const char *__null_terminated _Noescape name) {
  npdf_value f;
  get(c, dict, "Filter", &f);
  const npdf_value *last = &f;
  if (f.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&f))
    last = npdf_value_array_get_const(&f, npdf_value_array_length(&f) - 1);
  int is = is_name(last, name);
  npdf_value_destroy(&f);
  return is;
}

/* How many colors a pixel has, 0 if that is not known. `mixed` is whether they are light. */
static int color_count(redactor *c, npdf_value *dict, const npdf_value *resources, int *mixed) {
  npdf_value space, named;
  npdf_value_init(&named);
  int n = 0;
  if (get(c, dict, "ColorSpace", &space)) {
    npdf_color_space *_Owned _Nullable cs = NULL;
    cs = npdf_color_resolve(doc_of(c), &space, resources);
    if (cs) {
      n = cs->n_comps;
      *mixed = cs->kind != NPDF_CS_INDEXED && cs->kind != NPDF_CS_SEPARATION &&
               cs->kind != NPDF_CS_DEVICEN;
      npdf_color_space_destroy(cs);
    }
    /* An inline image can use a name, which an object cannot. */
    const char *_Nullable __null_terminated name =
        space.kind == NPDF_VALUE_NAME ? npdf_value_name(&space) : NULL;
    if (name && resource(c, resources, "ColorSpace", name, &named) &&
        !put(dict, "ColorSpace", &named))
      n = 0;
  }
  npdf_value_destroy(&named);
  npdf_value_destroy(&space);
  return n;
}

/* Whether a pixel with these bounds is to be blanked. The color of one that is much larger
 * than an area can be seen beside it, as in a line made of a single stretched pixel. */
static int is_pixel_hit(const redactor *c, box b, int large) {
  const box *__bidi_indexable a = areas_of(c);
  double covered = 0;
  for (size_t k = 0; k < c->area_count; ++k) {
    if (!meet(a[k], b)) continue;
    if (!large) return 1;
    covered += (fmin(a[k].x1, b.x1) - fmax(a[k].x0, b.x0)) *
               (fmin(a[k].y1, b.y1) - fmax(a[k].y0, b.y0));
  }
  return large && covered > 0 && covered >= 0.9 * (b.x1 - b.x0) * (b.y1 - b.y0);
}

/* Blank the pixels in the areas. Returns how many are left. */
static size_t blank(const redactor *c, uint8_t *__counted_by(row * h) data, size_t row,
                             uint32_t w, uint32_t h, size_t bits, const double m[6],
                    uint8_t fill) {
  size_t left = 0;
  /* Half a pixel. */
  const double ex = (fabs(m[0]) / w + fabs(m[2]) / h) / 2;
  const double ey = (fabs(m[1]) / w + fabs(m[3]) / h) / 2;
  const int large = ex > 1 || ey > 1;
  for (uint32_t y = 0; y < h; ++y) {
    const double v = 1 - (y + 0.5) / h;
    const double x0 = m[2] * v + m[4], y0 = m[3] * v + m[5];
    uint8_t *__bidi_indexable line = data + row * y;
    for (uint32_t x = 0; x < w; ++x) {
      const double px = x0 + m[0] * ((x + 0.5) / w), py = y0 + m[1] * ((x + 0.5) / w);
      const box pixel = {px - ex, py - ey, px + ex, py + ey};
      if (!is_pixel_hit(c, pixel, large)) {
        ++left;
      } else if (bits % 8 == 0) {
        npdf_memset_bytes(line + x * (bits / 8), fill, bits / 8);
      } else {
        for (size_t i = x * bits; i < (x + 1) * bits; ++i) {
          const uint8_t bit = (uint8_t)(0x80 >> (i & 7));
          line[i >> 3] = (uint8_t)((line[i >> 3] & ~bit) | (fill & bit));
        }
      }
    }
  }
  return left;
}

static uint32_t copy_image(redactor *c, npdf_value *image, uint32_t number, uint16_t gen,
                                    const double m[6], const npdf_value *resources, size_t *left,
                                    int is_mask);

/* The same for the mask of an image. */
static int copy_mask(redactor *c, npdf_value *dict, const char *__null_terminated key,
                              const double m[6], const npdf_value *resources) {
  npdf_value ref, mask;
  npdf_value_init(&ref);
  npdf_value_init(&mask);
  int ok = 1;
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  if (v && npdf_value_copy(&ref, v) && resolve(c, &ref, &mask) &&
      mask.kind == NPDF_VALUE_STREAM) {
    size_t left = 0;
    uint32_t n = copy_image(c, &mask, ref.kind == NPDF_VALUE_REFERENCE ? ref.ref.object_number : 0,
                            ref.kind == NPDF_VALUE_REFERENCE ? ref.ref.generation : 0, m, resources,
                            &left, 1);
    ok = n && put_reference(dict, key, n);
  }
  npdf_value_destroy(&mask);
  npdf_value_destroy(&ref);
  return ok;
}

/* Add a copy of an image without the pixels in the areas. Returns its number, 0 if that
 * failed. `left` receives how many pixels stay. */
static uint32_t copy_image(redactor *c, npdf_value *image, uint32_t number, uint16_t gen,
                                    const double m[6], const npdf_value *resources, size_t *left,
                                    int is_mask) {
  npdf_value *dict = npdf_value_stream_dict(image);
  npdf_value stencil_value;
  npdf_decoded_stream d = {0};
  npdf_flate_out packed = {0}, rows = {0};
  uint8_t *_Owned _Nullable data = NULL;
  uint32_t result = 0;
  const char *__null_terminated why = "an image cannot be decoded";
  if (!dict) return 0;
  int stencil = get(c, dict, "ImageMask", &stencil_value) &&
                stencil_value.kind == NPDF_VALUE_BOOL && stencil_value.boolean;
  npdf_value_destroy(&stencil_value);
  const int64_t w = integer_of(c, dict, "Width", 0), h = integer_of(c, dict, "Height", 0);
  int64_t bits = stencil ? 1 : integer_of(c, dict, "BitsPerComponent", 8);
  const int jpeg = last_filter_is(c, dict, "DCTDecode"), jpx = last_filter_is(c, dict, "JPXDecode");
  if (w <= 0 || h <= 0 || w > 1 << 20 || h > 1 << 20 || (size_t)w * (size_t)h > MAX_IMAGE_BYTES / 8)
    goto done;
  if (!decode_data(c, image, number, gen, &d) || !d.size) goto done;
  const size_t pixels = (size_t)w * (size_t)h;
  int mixed = 1;
  int colors = stencil ? 1 : color_count(c, dict, resources, &mixed);
  if (jpeg || jpx) {
    /* What is in the data counts, not what the dictionary says. */
    if (d.size % pixels != 0 || d.size / pixels > 4 || d.size / pixels == 2) goto done;
    const int found = (int)(d.size / pixels);
    if (colors && colors != found) goto done;
    if (!colors && !put_name(dict, "ColorSpace", found == 1 ? "DeviceGray" : found == 3 ? "DeviceRGB"
                                                                                       : "DeviceCMYK"))
      goto done;
    colors = found;
    bits = 8;
    if (!put_integer(dict, "BitsPerComponent", 8)) goto done;
  }
  if (colors < 1 || colors > 32 || (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16))
    goto done;
  const size_t bpp = (size_t)colors * (size_t)bits, row = ((size_t)w * bpp + 7) / 8;
  if (row > MAX_IMAGE_BYTES / (size_t)h) goto done;
  why = "out of memory";
  data = calloc(row * (size_t)h, 1); /* data that is too short ends in zeros */
  if (!data) goto done;
  if (d.data)
    npdf_memcpy_bytes(data, d.data, d.size < row * (size_t)h ? d.size : row * (size_t)h);
  /* Nothing for masks, and white for images if that is easy. */
  uint8_t fill = !is_mask && mixed && (colors == 1 || colors == 3) ? 0xff : 0;
  if (stencil) {
    double decode[2] = {0, 1};
    numbers_of(c, dict, "Decode", decode, 2);
    fill = decode[0] < 0.5 ? 0xff : 0;
  }
  *left = blank(c, npdf_mut_bytes_view(data, row * (size_t)h), row, (uint32_t)w, (uint32_t)h, bpp, m, fill);
  static const char *const __null_terminated old[] = {
      "Alternates", "Metadata", "OPI", "SMaskInData", "PieceInfo", "DecodeParms", "Measure", "PtData"};
  for (size_t i = 0; i < sizeof(old) / sizeof(old[0]); ++i)
    if (!take_out(dict, old[i])) goto done;
  if (!is_mask && (!copy_mask(c, dict, "SMask", m, resources) ||
                   !copy_mask(c, dict, "Mask", m, resources))) {
    why = "the mask of an image cannot be decoded";
    goto done;
  }
  const uint8_t *__bidi_indexable bytes = npdf_bytes_view(data, row * (size_t)h);
  int ok = 0;
  if (jpeg && (colors == 1 || colors == 3)) {
    ok = npdf_jpeg_encode(bytes, row * (size_t)h, (int)w, (int)h, colors, 92, 0, &packed) &&
         put_name(dict, "Filter", "DCTDecode");
  } else if (bits == 8 && colors <= 4) {
    npdf_value parms;
    npdf_value_init(&parms);
    npdf_value_set_dict(&parms);
    ok = npdf_png_filter(bytes, row, (size_t)h, (size_t)colors, &rows) &&
         npdf_flate_deflate(npdf_bytes_view(rows.data, rows.size), rows.size, &packed) &&
         put_name(dict, "Filter", "FlateDecode") && put_integer(&parms, "Predictor", 15) &&
         put_integer(&parms, "Colors", colors) && put_integer(&parms, "Columns", w) &&
         put(dict, "DecodeParms", &parms);
    npdf_value_destroy(&parms);
  } else {
    ok = npdf_flate_deflate(bytes, row * (size_t)h, &packed) && put_name(dict, "Filter", "FlateDecode");
  }
  ok = ok && put_name(dict, "Type", "XObject") && put_name(dict, "Subtype", "Image");
  if (ok) result = add_stream(c, 0, dict, npdf_bytes_view(packed.data, packed.size), packed.size);
done:
  if (!result) fail(c, why);
  free(_Take(data));
  free(_Take(packed.data));
  free(_Take(rows.data));
  npdf_decoded_stream_destroy(&d);
  return result;
}

/* Draw an image. Returns 1 if it can stay as it is, 2 if it was dealt with, 0 on failure. */
static int draw_image(redactor *c, target *t, npdf_value *image, uint32_t number,
                      uint16_t gen) {
  const double unit[4] = {0, 0, 1, 1};
  if (!any_area(c, placed(c->gs.ctm, unit))) return 1;
  size_t left = 0;
  double m[6];
  npdf_memcpy_bytes(m, c->gs.ctm, sizeof(m));
  uint32_t copy = copy_image(c, image, number, gen, m, &t->resources, &left, 0);
  if (!copy) return 0;
  if (number && !npdf_imap_set(&c->replaced, number, 0, 0)) return fail(c, "out of memory");
  t->changed = 1;
  ++c->report.images;
  ++c->removed;
  if (!left) return 2;
  char name[32];
  npdf_value ref;
  npdf_value_init(&ref);
  npdf_value_set_reference(&ref, copy, 0);
  int added = add_resource(c, t, "XObject", &ref, name);
  npdf_value_destroy(&ref);
  if (!added) return 0;
  /* Large pixels reach into the areas, so cut these out of the image as well. */
  double back[6];
  path square = {0};
  npdf_buffer clip = {0};
  int ok = 1;
  if (invert(c->gs.ctm, back)) {
    static const double corners[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    for (int i = 0; ok && i < 4; ++i)
      ok = add_step(c, &square, i ? 'l' : 'm', corners + 2 * i, 1);
    ok = ok && put_polygon(c, &clip, back, &square, 0);
  }
  if (ok && clip.size) {
    npdf_buffer_puts(&t->out, "q ");
    append(&t->out, &clip);
    npdf_buffer_printf(&t->out, "W n /%s Do Q\n", name);
  }
  drop_path(&square);
  drop_buffer(&clip);
  return ok ? 2 : 0;
}

/* --- forms --- */

static int process(redactor *c, const uint8_t *_Nullable __counted_by(size) data, size_t size,
                   target *t, unsigned depth);

static int tidy_resources(redactor *c, target *t);

/* What a form cannot change for what comes after it. */
typedef struct {
  state gs;
  double tm[6], tlm[6];
  uint64_t scope;
  size_t states, marks;
} surroundings;

static void copy_state(state *dst, const state *src) {
  for (size_t i = 0; i < 6; i++) dst->ctm[i] = src->ctm[i];
  dst->size = src->size;
  dst->spacing = src->spacing;
  dst->word = src->word;
  dst->hscale = src->hscale;
  dst->leading = src->leading;
  dst->rise = src->rise;
  dst->font = src->font;
}

static void keep(const redactor *c, surroundings *to) {
  copy_state(&to->gs, &c->gs);
  npdf_memcpy_bytes(to->tm, c->tm, sizeof(to->tm));
  npdf_memcpy_bytes(to->tlm, c->tlm, sizeof(to->tlm));
  to->scope = c->scope;
  to->states = c->state_count;
  to->marks = c->mark_count;
}
static void restore(redactor *c, const surroundings *from) {
  copy_state(&c->gs, &from->gs);
  npdf_memcpy_bytes(c->tm, from->tm, sizeof(c->tm));
  npdf_memcpy_bytes(c->tlm, from->tlm, sizeof(c->tlm));
  c->scope = from->scope;
  c->state_count = from->states;
  c->mark_count = from->marks;
}

/* Copy the form `ref` if anything in it is in an area. `copy` receives its new number, or 0
 * if it can stay as it is. */
static int copy_form(redactor *c, const npdf_value *ref, const npdf_value *resources,
                              unsigned depth, uint32_t *copy) {
  *copy = 0;
  if (depth >= MAX_DEPTH) return fail(c, "forms are nested too deep");
  npdf_value form;
  npdf_value_init(&form);
  npdf_decoded_stream d = {0};
  target t = {0};
  int ok = 1;
  if (!resolve(c, ref, &form) || form.kind != NPDF_VALUE_STREAM) {
    npdf_value_destroy(&form);
    return 1; /* nothing is drawn */
  }
  npdf_value *dict = npdf_value_stream_dict(&form);
  if (!dict) {
    npdf_value_destroy(&form);
    return fail(c, "a form cannot be read");
  }
  surroundings around = {0};
  keep(c, &around);
  double m[6], r[4];
  if (numbers_of(c, dict, "Matrix", m, 6) == 6) npdf_matrix_concat(c->gs.ctm, m);
  if (numbers_of(c, dict, "BBox", r, 4) != 4 || any_area(c, placed(c->gs.ctm, r))) {
    if (get(c, dict, "Resources", &t.resources) && t.resources.kind == NPDF_VALUE_DICT) {
      c->scope = form.object_number ? form.object_number : (UINT64_C(1) << 32) | ++c->next_scope;
    } else {
      npdf_value_destroy(&t.resources);
      ok = npdf_value_copy(&t.resources, resources);
    }
    if (decode_data(c, &form, form.object_number, form.generation, &d))
      ok = ok && process(c, npdf_bytes_view(d.data, d.size), d.size, &t, depth + 1);
    else
      ok = fail(c, "a form cannot be read");
    if (ok && t.changed) {
      static const char *const __null_terminated old[] = {"PieceInfo", "Metadata", "LastModified",
                                                          "OPI", "Ref"};
      for (size_t i = 0; ok && i < sizeof(old) / sizeof(old[0]); ++i) ok = take_out(dict, old[i]);
      ok = ok && tidy_resources(c, &t) && put(dict, "Resources", &t.resources) &&
           (!form.object_number || npdf_imap_set(&c->replaced, form.object_number, 0, 0)) &&
           (*copy = add_packed(c, 0, dict, &t.out)) != 0;
      if (!ok) fail(c, "out of memory");
    }
  }
  restore(c, &around);
  npdf_decoded_stream_destroy(&d);
  drop_buffer(&t.out);
  npdf_value_destroy(&t.resources);
  npdf_value_destroy(&form);
  return ok;
}

/* --- names in use --- */

static void note(npdf_buffer *names, char kind, const char *__null_terminated _Noescape name) {
  const uint8_t k[1] = {(uint8_t)kind};
  npdf_buffer_append(names, k, 1);
  npdf_buffer_puts(names, name);
  npdf_buffer_puts(names, " ");
}
static int is_noted(const npdf_buffer *names, char kind,
                    const char *__null_terminated _Noescape name) {
  const size_t n = strlen(name);
  if (names->failed) return 1;
  const uint8_t *__bidi_indexable at = npdf_bytes_view(names->data, names->size);
  for (size_t i = 0; i + n + 2 <= names->size; ++i)
    if (at[i] == (uint8_t)kind && (!i || at[i - 1] == ' ') && at[i + n + 1] == ' ' &&
        !memcmp(at + i + 1, __null_terminated_to_indexable(name), n))
      return 1;
  return 0;
}

/* Note the objects 'X', states 'G' and properties 'P' that a content uses. */
static void find_names(redactor *c, const uint8_t *_Nullable __counted_by(size) data,
                                size_t size, const npdf_value *resources, npdf_buffer *names,
                                unsigned depth) {
  npdf_parser p;
  char name[128] = "";
  npdf_parser_init(&p, npdf_bytes_view(data, size), size);
  for (;;) {
    npdf_content_token k = {0};
    if (!npdf_content_next(&p, &k) || k.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&k);
      return;
    }
    if (k.kind == NPDF_CTOK_NAME) {
      snprintf(name, sizeof(name), "%s", k.name ? k.name : "");
    }
    if (k.kind == NPDF_CTOK_OPERATOR) {
      const char a = op_char(&k, 0), b = op_char(&k, 1);
      const int draws = a == 'D' && b == 'o' && k.op_len == 2;
      const char kind = draws ? 'X' : a == 'g' && b == 's' ? 'G' : (a == 'B' || a == 'D') && b ? 'P' : 0;
      if (kind && name[0] && !is_noted(names, kind, name)) {
        note(names, kind, name);
        /* A form without resources of its own uses these. */
        npdf_value ref, form;
        npdf_decoded_stream d = {0};
        npdf_value_init(&form);
        npdf_value_init(&ref);
        if (draws && depth < MAX_DEPTH && resource(c, resources, "XObject", name, &ref) &&
            resolve(c, &ref, &form) && form.kind == NPDF_VALUE_STREAM) {
          const npdf_value *dict = npdf_value_stream_dict_const(&form);
          if (dict && is_name(npdf_value_dict_get_const(dict, "Subtype"), "Form") &&
              !npdf_value_dict_get_const(dict, "Resources") &&
              decode_data(c, &form, form.object_number, form.generation, &d))
            find_names(c, npdf_bytes_view(d.data, d.size), d.size, resources, names, depth + 1);
        }
        npdf_decoded_stream_destroy(&d);
        npdf_value_destroy(&form);
        npdf_value_destroy(&ref);
      }
      if (a == 'B' && b == 'I' && k.op_len == 2) {
        npdf_value image;
        npdf_content_inline_image(&p, &image);
        npdf_value_destroy(&image);
      }
      name[0] = 0;
    }
    npdf_content_token_destroy(&k);
  }
}

/* Whether `v`, an entry of resources, leads to something that was replaced. */
static int is_replaced(redactor *c, const npdf_value *v) {
  if (v->kind == NPDF_VALUE_REFERENCE && npdf_imap_contains(&c->replaced, v->ref.object_number))
    return 1;
  npdf_value state, mask;
  npdf_value_init(&state);
  npdf_value_init(&mask);
  int is = resolve(c, v, &state) && get(c, &state, "SMask", &mask) &&
           mask.kind == NPDF_VALUE_DICT && refers_to(&mask, "G", &c->replaced);
  npdf_value_destroy(&mask);
  npdf_value_destroy(&state);
  return is;
}

/* Take out what the content does not use: all of that, or only what was replaced. The old
 * object would stay in the file for it. Returns how many were taken out, or would be if
 * `names` is NULL, and -1 on failure. */
static int prune(redactor *c, npdf_value *resources, const npdf_buffer *_Nullable names,
                          int all) {
  static const char *const kinds[] = {"XObject", "ExtGState", "Properties"};
  int count = 0;
  for (int i = 0; i < 3; ++i) {
    npdf_value list;
    if (get(c, resources, kinds[i], &list) && list.kind == NPDF_VALUE_DICT) {
      int here = 0;
      for (size_t k = 0; k < npdf_value_dict_length(&list); ++k) {
        const npdf_dict_entry *_Nullable e = npdf_value_dict_entries(&list);
        if (!e) break;
        e += k;
        const char *_Nullable __null_terminated key = e->key;
        if (!key) continue;
        if (e->value.kind == NPDF_VALUE_NULL || (!all && (i == 2 || !is_replaced(c, &e->value))))
          continue;
        if (names && is_noted(names, "XGP"[i], key)) continue;
        ++here;
        if (names) {
          char *_Nullable _Owned __null_terminated kdup = npdf_strdup(key);
          int removed = kdup && take_out(&list, kdup);
          free(_Take(kdup));
          if (!removed) here = -1000000;
        }
      }
      count += here;
      if (names && here > 0 && !put(resources, kinds[i], &list)) count = -1000000;
    }
    npdf_value_destroy(&list);
  }
  return count < 0 ? -1 : count;
}

/* Leave only what a new content uses. */
static int tidy_resources(redactor *c, target *t) {
  npdf_buffer names = {0};
  find_names(c, npdf_bytes_view(t->out.data, t->out.size), t->out.size, &t->resources, &names, 0);
  int ok = !names.failed && prune(c, &t->resources, &names, 1) >= 0;
  npdf_buffer_destroy(&names);
  return ok;
}

/* The Do operator. Returns 1 if it can stay as it is, 2 if it was dealt with, 0 on failure. */
static int draw_object(redactor *c, target *t, const char *name, unsigned depth) {
  npdf_value ref, object;
  npdf_value_init(&object);
  int done = 1;
  if (resource(c, &t->resources, "XObject", name, &ref) &&
      resolve(c, &ref, &object) && object.kind == NPDF_VALUE_STREAM) {
    const npdf_value *dict = npdf_value_stream_dict_const(&object);
    const npdf_value *sub = dict ? npdf_value_dict_get_const(dict, "Subtype") : NULL;
    if (is_name(sub, "Image")) {
      done = draw_image(c, t, &object, object.object_number, object.generation);
    } else if (is_name(sub, "Form")) {
      uint32_t copy = 0;
      done = copy_form(c, &ref, &t->resources, depth, &copy);
      if (done && copy) {
        char fresh[32];
        npdf_value v;
        npdf_value_init(&v);
        npdf_value_set_reference(&v, copy, 0);
        done = add_resource(c, t, "XObject", &v, fresh) ? 2 : 0;
        npdf_value_destroy(&v);
        npdf_buffer_printf(&t->out, "/%s Do\n", fresh);
        t->changed = 1;
      }
    }
  }
  npdf_value_destroy(&object);
  npdf_value_destroy(&ref);
  return done;
}

/* The gs operator: a soft mask is a form too. Results as above. */
static int set_state(redactor *c, target *t, const char *__null_terminated name, unsigned depth) {
  npdf_value ref, entry, mask, font;
  npdf_value_init(&entry);
  npdf_value_init(&mask);
  npdf_value_init(&font);
  int done = 1;
  if (resource(c, &t->resources, "ExtGState", name, &ref)) {
    resolve(c, &ref, &entry);
    /* It can select a font as well, which has no name then. */
    if (get(c, &entry, "Font", &font) && font.kind == NPDF_VALUE_ARRAY)
      done = fail(c, "a font is set in a way that is not supported");
    if (done && get(c, &entry, "SMask", &mask) && mask.kind == NPDF_VALUE_DICT) {
      const npdf_value *g = npdf_value_dict_get_const(&mask, "G");
      uint32_t copy = 0;
      if (g) done = copy_form(c, g, &t->resources, depth, &copy);
      if (done && copy) {
        char fresh[32];
        done = put_reference(&mask, "G", copy) && put(&entry, "SMask", &mask) &&
                       add_resource(c, t, "ExtGState", &entry, fresh)
                   ? 2 : fail(c, "out of memory");
        npdf_buffer_puts(&t->out, "/");
        npdf_buffer_puts(&t->out, fresh);
        npdf_buffer_puts(&t->out, " gs\n");
        t->changed = 1;
      }
    }
  }
  npdf_value_destroy(&font);
  npdf_value_destroy(&mask);
  npdf_value_destroy(&entry);
  npdf_value_destroy(&ref);
  return done;
}

/* Patterns are not cut. One that shows text or pictures could hold what is to be removed. */
static int check_pattern(redactor *c, const npdf_value *resources, const char *name) {
  npdf_value ref, pattern;
  npdf_value_init(&pattern);
  int ok = 1;
  if (resource(c, resources, "Pattern", name, &ref) &&
      !(ref.kind == NPDF_VALUE_REFERENCE && npdf_imap_contains(&c->checked, ref.ref.object_number)) &&
      resolve(c, &ref, &pattern) && pattern.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d = {0};
    npdf_parser p;
    ok = decode_data(c, &pattern, pattern.object_number, pattern.generation, &d);
    npdf_parser_init(&p, npdf_bytes_view(d.data, d.size), d.size);
    while (ok) {
      npdf_content_token k = {0};
      if (!npdf_content_next(&p, &k) || k.kind == NPDF_CTOK_EOF) {
        npdf_content_token_destroy(&k);
        break;
      }
      if (k.kind == NPDF_CTOK_OPERATOR && k.op_len <= 2) {
        const char a = op_char(&k, 0), b = op_char(&k, 1);
        ok = !((a == 'T' && (b == 'j' || b == 'J')) || (a == 'D' && b == 'o') ||
               (a == 'B' && b == 'I') || (!b && (a == '\'' || a == '"')));
      }
      npdf_content_token_destroy(&k);
    }
    npdf_decoded_stream_destroy(&d);
    if (!ok) fail(c, "a pattern shows text or pictures");
    else if (ref.kind == NPDF_VALUE_REFERENCE)
      npdf_imap_set(&c->checked, ref.ref.object_number, 0, 0);
  }
  npdf_value_destroy(&pattern);
  npdf_value_destroy(&ref);
  return ok;
}

static int check_shading(redactor *c, const npdf_value *resources,
                         const char *__null_terminated name) {
  npdf_value ref, shading;
  npdf_value_init(&shading);
  int64_t type = 0;
  if (resource(c, resources, "Shading", name, &ref)) {
    resolve(c, &ref, &shading);
    /* Meshes are streams, and the others are not. */
    const npdf_value *dict = npdf_value_stream_dict_const(&shading);
    if (dict) type = integer_of(c, dict, "ShadingType", 4);
  }
  npdf_value_destroy(&shading);
  npdf_value_destroy(&ref);
  return type < 4 || fail(c, "a mesh of colors cannot be cut");
}

/* --- marked content --- */

static int has_replacement(const npdf_value *dict) {
  return dict->kind == NPDF_VALUE_DICT && (npdf_value_dict_get_const(dict, "ActualText") ||
                                           npdf_value_dict_get_const(dict, "Alt") ||
                                           npdf_value_dict_get_const(dict, "E"));
}

/* The end of marked content: if something in it was removed, its replacement text goes. */
static int end_mark(redactor *c, target *t) {
  if (!c->mark_count) return 1;
  const mark *m = &c->marks[--c->mark_count];
  if (!m->has_text || m->removed == c->removed) return 1;
  if (m->properties && !npdf_imap_set(&c->texts, m->properties, 0, 0)) return fail(c, "out of memory");
  npdf_buffer b;
  _Set(b.data, b.capacity, NULL, 0);
  b.size = 0;
  b.failed = 0;
  npdf_value tag;
  npdf_value_init(&tag);
  char tag_name[65];
  npdf_memcpy_bytes(tag_name, m->tag, 64);
  tag_name[64] = 0;
  int ok = m->from <= m->to && m->to <= t->out.size && npdf_value_set_name(&tag, tag_name);
  if (ok) {
    npdf_buffer_append(&b, npdf_bytes_view(t->out.data, t->out.size), m->from);
    npdf_value_serialize(&tag, &b);
    if (m->id >= 0) npdf_buffer_printf(&b, " <</MCID %lld>> BDC\n", (long long)m->id);
    else npdf_buffer_puts(&b, " BMC\n");
    if (t->out.size > m->to)
      npdf_buffer_append(&b, npdf_bytes_view(t->out.data, t->out.size) + m->to, t->out.size - m->to);
  }
  npdf_value_destroy(&tag);
  if (!ok || b.failed) {
    npdf_buffer_destroy(&b);
    return fail(c, "out of memory");
  }
  npdf_buffer_destroy(&t->out);
  {
    char *_Owned _Nullable moved = _Take(b.data);
    size_t cap = b.capacity;
    _Set(t->out.data, t->out.capacity, _Take(moved), cap);
    t->out.size = b.size;
    t->out.failed = b.failed;
    _Set(b.data, b.capacity, NULL, 0);
    b.size = 0;
    b.failed = 0;
  }
  t->changed = 1;
  return 1;
}

/* --- the content --- */

static int op_is(const npdf_content_token *t, const char *__null_terminated _Noescape name) {
  size_t n = strlen(name);
  if (!t->op || t->op_len != n) return 0;
  const char *__bidi_indexable opv =
      npdf_chars_view(__null_terminated_to_indexable(t->op), t->op_len);
  const char *__bidi_indexable nm = __null_terminated_to_indexable(name);
  for (size_t i = 0; i < n; ++i)
    if (opv[i] != nm[i]) return 0;
  return 1;
}

__unsafe static int process(redactor *c, const uint8_t *_Nullable __counted_by(size) data, size_t size,
                            target *t, unsigned depth) {
  npdf_parser p;
  const uint8_t *__bidi_indexable view = npdf_bytes_view(data, size);
  npdf_parser_init(&p, view, size);
  double args[8] = {0};
  size_t argc = 0;
  char name[128] = "", tag[128] = ""; /* the last two names */
  npdf_content_token pending = {0};
  npdf_value props;
  npdf_value_init(&props);
  pending_path shape = {0};
  const size_t base = c->state_count, base_marks = c->mark_count;
  int ok = 1, in_text = 0;
  npdf_parser_skip_whitespace(&p);
  size_t start = p.pos;
  while (ok) {
    npdf_content_token k = {0};
    if (!npdf_content_next(&p, &k)) {
      if (!npdf_parser_eof(&p)) ok = fail(c, "the content is damaged");
      break;
    }
    if (k.kind == NPDF_CTOK_EOF) break;
    if (++c->operations > MAX_OPERATIONS) {
      npdf_content_token_destroy(&k);
      ok = fail(c, "the page has too much content");
      break;
    }
    if (k.kind == NPDF_CTOK_NUMBER) {
      if (argc < 8) args[argc++] = k.number;
    } else if (k.kind == NPDF_CTOK_NAME) {
      npdf_memcpy_bytes(tag, name, sizeof(tag));
      snprintf(name, sizeof(name), "%s", k.name ? k.name : "");
    } else if (k.kind == NPDF_CTOK_DICT) {
      npdf_parser q;
      npdf_parser_init(&q, npdf_bytes_view(k.dict_data, k.dict_size), k.dict_size);
      npdf_value_destroy(&props);
      npdf_parse_object(&q, &props);
    } else if (k.kind == NPDF_CTOK_STRING || k.kind == NPDF_CTOK_ARRAY) {
      npdf_content_token_destroy(&pending);
      pending = k;
      npdf_memset_bytes(&k, 0, sizeof(k));
    } else if (k.kind == NPDF_CTOK_OPERATOR) {
#define OP(s) op_is(&k, s)
      int copy = 1; /* the operator as it is */
      if (OP("BI")) {
        npdf_value image;
        if (npdf_content_inline_image(&p, &image)) {
          int done = draw_image(c, t, &image, 0, 0);
          ok = done != 0;
          copy = done == 1;
        } else {
          ok = fail(c, "an image cannot be read");
        }
        npdf_value_destroy(&image);
      } else if (OP("BT")) {
        npdf_matrix_identity(c->tm);
        npdf_matrix_identity(c->tlm);
        in_text = 1;
      } else if (OP("ET")) {
        in_text = 0;
      } else if (OP("Tf") && argc) {
        c->gs.size = args[argc - 1];
        ok = select_font(c, &t->resources, name);
      } else if (OP("Tm") && argc >= 6) {
        npdf_memcpy_bytes(c->tm, args, sizeof(c->tm));
        npdf_memcpy_bytes(c->tlm, args, sizeof(c->tlm));
      } else if ((OP("Td") || OP("TD")) && argc >= 2) {
        if (OP("TD")) c->gs.leading = -args[1];
        next_line(c, args[0], args[1]);
      } else if (OP("T*")) {
        next_line(c, 0, -c->gs.leading);
      } else if (OP("Tc") && argc) {
        c->gs.spacing = args[0];
      } else if (OP("Tw") && argc) {
        c->gs.word = args[0];
      } else if (OP("Tz") && argc) {
        c->gs.hscale = args[0] / 100;
      } else if (OP("TL") && argc) {
        c->gs.leading = args[0];
      } else if (OP("Ts") && argc) {
        c->gs.rise = args[0];
      } else if (OP("Tj") || OP("'") || OP("\"") || OP("TJ")) {
        npdf_buffer tj = {0};
        size_t hits = 0;
        const int spaced = OP("\"") && argc >= 2, line = OP("'") || OP("\"");
        if (spaced) {
          c->gs.word = args[0];
          c->gs.spacing = args[1];
        }
        if (line) next_line(c, 0, -c->gs.leading);
        if (OP("TJ") && pending.kind == NPDF_CTOK_ARRAY) {
          const npdf_content_element *__bidi_indexable e = pending.elements;
          const int down = c->gs.font && c->gs.font->vertical;
          for (size_t i = 0; ok && i < pending.elem_count; ++i) {
            if (e[i].kind == NPDF_CTOK_STRING && e[i].str) {
              ok = show(c, npdf_bytes_view(e[i].str, e[i].str_len), e[i].str_len, &tj, &hits);
            } else if (e[i].kind == NPDF_CTOK_NUMBER) {
              put_number(&tj, e[i].number);
              move_pen(c, -e[i].number / 1000 * c->gs.size * (down ? 1 : c->gs.hscale), down);
            }
          }
        } else if (!OP("TJ") && pending.kind == NPDF_CTOK_STRING && pending.str) {
          ok = show(c, npdf_bytes_view(pending.str, pending.str_len), pending.str_len, &tj, &hits);
        }
        if (ok && hits) {
          if (spaced) {
            put_number(&t->out, args[0]);
            npdf_buffer_puts(&t->out, "Tw ");
            put_number(&t->out, args[1]);
            npdf_buffer_puts(&t->out, "Tc ");
          }
          if (line) npdf_buffer_puts(&t->out, "T* ");
          npdf_buffer_puts(&t->out, "[");
          append(&t->out, &tj);
          npdf_buffer_puts(&t->out, "] TJ\n");
          copy = 0;
          t->changed = 1;
          c->report.glyphs += hits;
          c->removed += hits;
        }
        npdf_buffer_destroy(&tj);
      } else if (OP("q")) {
        shape.moved |= shape.steps.count > 0;
        if (c->state_count < MAX_STATES) states_of(c)[c->state_count++] = c->gs;
        else ok = fail(c, "too many saved states");
      } else if (OP("Q")) {
        shape.moved |= shape.steps.count > 0;
        if (c->state_count > base) c->gs = states_of(c)[--c->state_count];
        else copy = 0; /* it would undo what comes before */
      } else if (OP("cm") && argc >= 6) {
        shape.moved |= shape.steps.count > 0;
        npdf_matrix_concat(c->gs.ctm, args);
      } else if (OP("Do")) {
        int done = draw_object(c, t, name, depth);
        ok = done != 0;
        copy = done == 1;
      } else if (OP("gs")) {
        int done = set_state(c, t, name, depth);
        ok = done != 0;
        copy = done == 1;
      } else if ((OP("scn") || OP("SCN")) && name[0]) {
        ok = check_pattern(c, &t->resources, name);
      } else if (OP("sh")) {
        ok = check_shading(c, &t->resources, name);
      } else if (OP("BDC") || OP("BMC")) {
        npdf_value named, list;
        npdf_value_init(&named);
        npdf_value_init(&list);
        if (OP("BDC") && props.kind != NPDF_VALUE_DICT &&
            resource(c, &t->resources, "Properties", name, &list))
          resolve(c, &list, &named);
        const int direct = props.kind == NPDF_VALUE_DICT;
        const npdf_value *d = direct ? &props : &named;
        if (c->mark_count < MAX_MARKS) {
          mark *m = &c->marks[c->mark_count++];
          m->has_text = has_replacement(d);
          m->removed = c->removed;
          m->properties = !direct && list.kind == NPDF_VALUE_REFERENCE ? list.ref.object_number : 0;
          m->id = d->kind == NPDF_VALUE_DICT ? integer_of(c, d, "MCID", -1) : -1;
          snprintf(m->tag, sizeof(m->tag), "%.63s", direct || OP("BMC") ? name : tag);
          m->from = t->out.size;
          npdf_buffer_append(&t->out, view + start, p.pos - start);
          npdf_buffer_puts(&t->out, "\n");
          m->to = t->out.size;
          copy = 0;
        } else {
          ok = fail(c, "marked content is nested too deep");
        }
        npdf_value_destroy(&list);
        npdf_value_destroy(&named);
      } else if (OP("EMC")) {
        if (c->mark_count > base_marks) ok = end_mark(c, t);
        else copy = 0;
      } else if ((OP("m") || OP("l")) && argc >= 2) {
        ok = add_step(c, &shape.steps, shape.steps.count || OP("m") ? op_char(&k, 0) : 'm', args, 1);
        copy = -1;
      } else if (OP("c") && argc >= 6) {
        ok = add_step(c, &shape.steps, 'c', args, 3);
        copy = -1;
      } else if ((OP("v") || OP("y")) && argc >= 4) {
        double q[6] = {args[0], args[1], args[2], args[3], args[2], args[3]};
        ok = add_step(c, &shape.steps, 'c', q, 3);
        if (ok && OP("v") && shape.steps.count > 1) { /* the first point is where the pen is */
          step *s = &steps_of(&shape.steps)[shape.steps.count - 1];
          const step *before = s - 1;
          s->x[1] = s->x[0];
          s->y[1] = s->y[0];
          s->x[0] = before->x[before->op == 'c' ? 2 : 0];
          s->y[0] = before->y[before->op == 'c' ? 2 : 0];
        }
        copy = -1;
      } else if (OP("h")) {
        if (shape.steps.count) ok = add_step(c, &shape.steps, 'h', NULL, 0);
        copy = -1;
      } else if (OP("re") && argc >= 4) {
        const double x = args[0], y = args[1], w = args[2], h = args[3];
        const double q[4][2] = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
        for (int i = 0; ok && i < 4; ++i) ok = add_step(c, &shape.steps, i ? 'l' : 'm', q[i], 1);
        ok = ok && add_step(c, &shape.steps, 'h', NULL, 0);
        copy = -1;
      } else if (OP("W") || OP("W*")) {
        shape.clip = OP("W*") ? 2 : 1;
        copy = 0;
      } else if (OP("n") || OP("S") || OP("s") || OP("f") || OP("F") || OP("f*") || OP("B") ||
                 OP("B*") || OP("b") || OP("b*")) {
        ok = paint(c, t, &shape, op_char(&k, 0), op_char(&k, 1) == '*');
        copy = 0;
      }
      if (copy) {
        npdf_buffer *to = copy > 0 ? &t->out : &shape.raw;
        npdf_buffer_append(to, view + start, p.pos - start);
        npdf_buffer_puts(to, "\n");
      }
      argc = 0;
      tag[0] = name[0] = 0;
      npdf_content_token_destroy(&pending);
      npdf_value_destroy(&props);
      npdf_parser_skip_whitespace(&p);
      start = p.pos;
#undef OP
    }
    npdf_content_token_destroy(&k);
  }
  if (in_text) npdf_buffer_puts(&t->out, "ET\n");
  while (ok && c->mark_count > base_marks) {
    ok = end_mark(c, t);
    npdf_buffer_puts(&t->out, "EMC\n");
  }
  while (ok && c->state_count > base) {
    --c->state_count;
    npdf_buffer_puts(&t->out, "Q\n");
  }
  drop_path(&shape.steps);
  drop_buffer(&shape.raw);
  npdf_content_token_destroy(&pending);
  npdf_value_destroy(&props);
  if (ok && t->out.failed) ok = fail(c, "out of memory");
  return ok;
}

/* --- annotations --- */

/* Leave only what makes `dict` a field without a value, or an empty dictionary. */
static int empty_field(redactor *c, uint32_t number, const npdf_value *dict) {
  static const char *const __null_terminated keep[] = {"FT", "Ff", "T", "Parent", "Kids"};
  npdf_value v, item;
  npdf_value_init(&v);
  npdf_value_set_dict(&v);
  int ok = 1;
  for (size_t i = 0; ok && i < sizeof(keep) / sizeof(keep[0]); ++i) {
    const npdf_value *old = npdf_value_dict_get_const(dict, keep[i]);
    npdf_value_init(&item);
    if (old) ok = npdf_value_copy(&item, old) && put(&v, keep[i], &item);
    npdf_value_destroy(&item);
  }
  ok = ok && replace_object(c, number, &v);
  npdf_value_destroy(&v);
  return ok;
}

/* Take the widgets that are gone out of field `number`; without any its value goes too. */
__unsafe static int leave_out_kids(redactor *c, uint32_t number) {
  npdf_resolved_object ro = {0};
  npdf_value kids, left;
  npdf_value_init(&left);
  npdf_value_set_array(&left);
  load(c, number, 0, &ro);
  int ok = 1;
  if (ro.success && get(c, &ro.value, "Kids", &kids) && kids.kind == NPDF_VALUE_ARRAY) {
    for (size_t i = 0; ok && i < npdf_value_array_length(&kids); ++i) {
      const npdf_value *kid = npdf_value_array_get_const(&kids, i);
      if (kid->kind == NPDF_VALUE_REFERENCE && npdf_imap_contains(&c->gone, kid->ref.object_number))
        continue;
      npdf_value v;
      npdf_value_init(&v);
      ok = npdf_value_copy(&v, kid) && npdf_value_array_push(&left, &v);
      npdf_value_destroy(&v);
    }
    const int none = npdf_value_array_length(&left) == 0;
    ok = ok && put(&ro.value, "Kids", &left) &&
         (none ? empty_field(c, number, &ro.value)
               : replace_object(c, number, &ro.value));
    npdf_value_destroy(&kids);
  }
  npdf_value_destroy(&left);
  npdf_resolved_object_destroy(&ro);
  return ok;
}

/* Whether an annotation is in an area. Its text may be anywhere in it, so a point is enough:
 * links of the next line only touch. */
static int is_annotation_hit(const redactor *c, box b) {
  const box *__bidi_indexable a = areas_of(c);
  for (size_t i = 0; i < c->area_count; ++i) {
    const double w = fmin(a[i].x1, b.x1) - fmax(a[i].x0, b.x0);
    const double h = fmin(a[i].y1, b.y1) - fmax(a[i].y0, b.y0);
    if (w > fmin(1, 0.1 * (b.x1 - b.x0)) && h > fmin(1, 0.1 * (b.y1 - b.y0))) return 1;
  }
  return is_hit(c, b, 0.1, 0.1);
}

/* Take annotations in the areas off the page. */
static int redact_annotations(redactor *c, npdf_value *page) {
  npdf_value list, left;
  npdf_value_init(&left);
  npdf_value_set_array(&left);
  if (!get(c, page, "Annots", &list) || list.kind != NPDF_VALUE_ARRAY) {
    npdf_value_destroy(&list);
    npdf_value_destroy(&left);
    return 1;
  }
  const size_t n = npdf_value_array_length(&list);
  uint8_t *_Owned _Nullable out = calloc(n + 1, 1);
  if (!out) {
    npdf_value_destroy(&list);
    npdf_value_destroy(&left);
    return fail(c, "out of memory");
  }
  int ok = 1, again = 1;
  size_t count = 0;
  /* Popups and answers go with what they belong to, which may come later in the list. */
  for (int pass = 0; ok && again && pass < 16; ++pass) {
    again = 0;
    for (size_t i = 0; ok && i < n; ++i) {
      if (out[i]) continue;
      const npdf_value *ref = npdf_value_array_get_const(&list, i);
      if (!ref) continue;
      npdf_value a;
      npdf_value_init(&a);
      double r[4];
      if (resolve(c, ref, &a) && a.kind == NPDF_VALUE_DICT) {
        int hit = refers_to(&a, "IRT", &c->gone) ||
                  (is_name(npdf_value_dict_get_const(&a, "Subtype"), "Popup") &&
                   refers_to(&a, "Parent", &c->gone));
        if (!pass && !hit && numbers_of(c, &a, "Rect", r, 4) == 4) {
          box b = bounds(r, 2);
          b.x1 = fmax(b.x1, b.x0 + 0.01);
          b.y1 = fmax(b.y1, b.y0 + 0.01);
          hit = is_annotation_hit(c, b);
        }
        if (hit) {
          out[i] = 1;
          ++count;
          again = 1;
          const uint32_t number = ref->kind == NPDF_VALUE_REFERENCE ? ref->ref.object_number : 0;
          if (number) ok = npdf_imap_set(&c->gone, number, 0, 0);
          if (ok && is_name(npdf_value_dict_get_const(&a, "Subtype"), "Widget")) {
            c->removed += 1;
            const npdf_value *up = npdf_value_dict_get_const(&a, "Parent");
            if (up && up->kind == NPDF_VALUE_REFERENCE && !npdf_value_dict_get_const(&a, "T"))
              ok = npdf_imap_set(&c->fields, up->ref.object_number, 0, 0);
          }
          if (ok && number) ok = empty_field(c, number, &a); /* others may refer to it */
        }
      }
      npdf_value_destroy(&a);
    }
  }
  for (size_t i = 0; ok && count && i < n; ++i) {
    if (out[i]) continue;
    const npdf_value *old = npdf_value_array_get_const(&list, i);
    npdf_value v;
    npdf_value_init(&v);
    ok = old && npdf_value_copy(&v, old) && npdf_value_array_push(&left, &v);
    npdf_value_destroy(&v);
  }
  if (ok && count) ok = put(page, "Annots", &left);
  c->report.annotations += count;
  free(out);
  npdf_value_destroy(&left);
  npdf_value_destroy(&list);
  return ok || fail(c, "out of memory");
}

/* --- the document --- */

/* Take what was replaced off the parts of a structure element. Returns whether there was any. */
__unsafe static int drop_parts(redactor *c, npdf_value *v, int depth) {
  (void)depth;
  if (!v) return 0;
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 18);
  if (!npdf_worklist_push(&work, (uintptr_t)v)) {
    npdf_worklist_destroy(&work);
    return 0;
  }
  int found = 0;
  while (work.count) {
    npdf_value *cur =
        __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&work));
    if (cur->kind == NPDF_VALUE_ARRAY) {
      for (size_t i = npdf_value_array_length(cur); i > 0; --i) {
        npdf_value *item = npdf_value_array_get(cur, i - 1);
        if (item) (void)npdf_worklist_push(&work, (uintptr_t)item);
      }
    } else if (cur->kind == NPDF_VALUE_DICT) {
      if (refers_to(cur, "Obj", &c->replaced)) found |= take_out(cur, "Obj");
      npdf_value *k = npdf_value_dict_get(cur, "K");
      if (k) (void)npdf_worklist_push(&work, (uintptr_t)k);
    }
  }
  npdf_worklist_destroy(&work);
  return found;
}

/* Clean an object that is not one of the changed pages: replacement texts for screen readers
 * on these pages, or without a page, and resources that are not used. */
static int tidy_object(redactor *c, uint32_t number, npdf_value *v) {
  npdf_value *dict = v->kind == NPDF_VALUE_STREAM ? npdf_value_stream_dict(v) : v;
  npdf_value resources;
  npdf_decoded_stream d = {0};
  int ok = 1, changed = 0;
  if (!dict || dict->kind != NPDF_VALUE_DICT) return 1;
  const npdf_value *pg = npdf_value_dict_get_const(dict, "Pg");
  const int element =
      npdf_value_dict_get_const(dict, "S") && npdf_value_dict_get_const(dict, "P") &&
      (!pg || (pg->kind == NPDF_VALUE_REFERENCE && npdf_imap_contains(&c->pages, pg->ref.object_number)));
  if (has_replacement(dict) && (element || npdf_imap_contains(&c->texts, number))) {
    ok = take_out(dict, "ActualText") && take_out(dict, "Alt") && take_out(dict, "E");
    if (ok && element) ok = take_out(dict, "T");
    changed = 1;
  }
  if (npdf_imap_count(&c->replaced)) {
    changed |= drop_parts(c, dict, 0);
    if (get(c, dict, "Resources", &resources) && prune(c, &resources, NULL, 0) > 0) {
      npdf_buffer names = {0};
      if (v->kind == NPDF_VALUE_STREAM && decode_data(c, v, number, v->generation, &d))
        find_names(c, npdf_bytes_view(d.data, d.size), d.size, &resources, &names, 0);
      ok = ok && prune(c, &resources, &names, 0) >= 0 && put(dict, "Resources", &resources);
      changed = 1;
      npdf_buffer_destroy(&names);
    }
    npdf_value_destroy(&resources);
  }
  if (ok && changed) {
    if (v->kind == NPDF_VALUE_STREAM) {
      npdf_buffer content = {0};
      if (!d.data) ok = decode_data(c, v, number, v->generation, &d);
      if (d.size) npdf_buffer_append(&content, npdf_bytes_view(d.data, d.size), d.size);
      ok = ok && add_packed(c, number, dict, &content);
      npdf_buffer_destroy(&content);
    } else {
      ok = replace_object(c, number, v);
    }
  }
  npdf_decoded_stream_destroy(&d);
  return ok;
}

/* Pages with resources in common: give each its own, without what only others use. */
static int tidy_page(redactor *c, uint32_t index, uint32_t number) {
  npdf_value page, resources;
  npdf_resolved_object ro = {0};
  npdf_decoded_stream d = {0};
  int ok = 1;
  npdf_value_init(&page);
  npdf_value_init(&resources);
  if (npdf_document_get_page(doc_of(c), index, &page) && get(c, &page, "Resources", &resources) &&
      prune(c, &resources, NULL, 0) > 0) {
    npdf_buffer names = {0};
    uint32_t failed = 0;
    if (npdf_page_decode_contents(doc_of(c), &page, &d, &failed))
      find_names(c, npdf_bytes_view(d.data, d.size), d.size, &resources, &names, 0);
    load(c, number, 0, &ro);
    ok = prune(c, &resources, &names, 0) >= 0 && ro.success && ro.value.kind == NPDF_VALUE_DICT &&
         put(&ro.value, "Resources", &resources) && replace_object(c, number, &ro.value);
    npdf_buffer_destroy(&names);
  }
  npdf_decoded_stream_destroy(&d);
  npdf_resolved_object_destroy(&ro);
  npdf_value_destroy(&resources);
  npdf_value_destroy(&page);
  return ok;
}

/* Go through the rest of the document for what still holds something that was removed. */
static int tidy(redactor *c) {
  npdf_object_list all = {0};
  npdf_imap pages = {0};
  int ok = 1;
  const uint32_t count = npdf_document_page_count(doc_of(c));
  for (uint32_t i = 0; ok && i < count; ++i) {
    const uint32_t number = npdf_document_object_of_page(doc_of(c), i);
    if (!number || npdf_imap_contains(&pages, number)) continue;
    ok = npdf_imap_set(&pages, number, 0, 0);
    if (ok && npdf_imap_count(&c->replaced) && !npdf_imap_contains(&c->pages, number))
      ok = tidy_page(c, i, number);
  }
  ok = ok && npdf_document_objects(doc_of(c), &all);
  for (size_t i = 0; ok && all.keys && i < all.count; ++i) {
    const uint32_t number = (uint32_t)(all.keys[i] >> 32);
    npdf_resolved_object ro = {0};
    if (npdf_imap_contains(&pages, number) || npdf_imap_contains(&c->gone, number)) continue;
    load(c, number, (uint16_t)all.keys[i], &ro);
    if (ro.success) ok = tidy_object(c, number, &ro.value);
    npdf_resolved_object_destroy(&ro);
  }
  free(_Take(all.keys));
  npdf_imap_destroy(&pages);
  return ok || fail(c, "out of memory");
}

/* The same data as in the fields may be in the form's XML. */
static int drop_xfa(redactor *c) {
  npdf_resolved_object root = {0};
  npdf_value form;
  npdf_value_init(&form);
  uint32_t number = npdf_document_root_object(doc_of(c));
  load(c, number, 0, &root);
  int ok = 1;
  if (root.success && get(c, &root.value, "AcroForm", &form) && form.kind == NPDF_VALUE_DICT &&
      npdf_value_dict_get_const(&form, "XFA")) {
    const npdf_value *ref = npdf_value_dict_get_const(&root.value, "AcroForm");
    ok = take_out(&form, "XFA");
    if (ok && ref && ref->kind == NPDF_VALUE_REFERENCE)
      ok = replace_object(c, ref->ref.object_number, &form);
    else
      ok = ok && put(&root.value, "AcroForm", &form) &&
           replace_object(c, number, &root.value);
  }
  npdf_value_destroy(&form);
  npdf_resolved_object_destroy(&root);
  return ok || fail(c, "out of memory");
}

static int same_page(const npdf_redact_area *a, uint32_t page) { return a->page == page; }

/* Replace a page. Nothing is written if that is refused. */
static int redact_page(redactor *c, uint32_t index,
                                const npdf_redact_area *__counted_by(count) areas, size_t count) {
  npdf_value page, contents;
  npdf_resolved_object ro = {0};
  npdf_decoded_stream d = {0};
  target t = {0};
  npdf_value_init(&page);
  npdf_value_init(&contents);
  const uint32_t number = npdf_document_object_of_page(doc_of(c), index);
  uint32_t failed = 0;
  int ok = 1;
  c->area_count = c->state_count = c->mark_count = 0;
  c->error = NULL;
  c->scope = (UINT64_C(1) << 32) | ++c->next_scope;
  {
    const state fresh = {0};
    copy_state(&c->gs, &fresh);
  }
  npdf_matrix_identity(c->gs.ctm);
  c->gs.hscale = 1;
  for (size_t i = 0; ok && i < count; ++i) {
    if (!same_page(&areas[i], index)) continue;
    ok = grow_areas(c);
    box b = bounds(areas[i].rect, 2);
    if (ok && isfinite(areas[i].rect[0]) && isfinite(areas[i].rect[1]) &&
        isfinite(areas[i].rect[2]) && isfinite(areas[i].rect[3]))
      areas_of(c)[c->area_count++] = b;
    else ok = fail(c, "an area is out of range");
  }
  if (ok && !number) ok = fail(c, "the page is not an object of its own");
  if (ok) {
    npdf_document_get_page(doc_of(c), index, &page); /* with what it inherits */
    load(c, number, 0, &ro);
    ok = ro.success && ro.value.kind == NPDF_VALUE_DICT;
    if (!ok) fail(c, "the page cannot be read");
  }
  if (ok) {
    if (!get(c, &page, "Resources", &t.resources) || t.resources.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&t.resources);
      npdf_value_set_dict(&t.resources);
    }
    npdf_buffer_puts(&t.out, "q\n");
    if (npdf_page_decode_contents(doc_of(c), &page, &d, &failed) && !failed)
      ok = process(c, npdf_bytes_view(d.data, d.size), d.size, &t, 0);
    else if (failed)
      ok = fail(c, "the content cannot be read");
    npdf_buffer_puts(&t.out, "Q\n");
  }
  for (size_t i = 0; ok && i < count; ++i) {
    if (!same_page(&areas[i], index) || areas[i].no_box) continue;
    const box b = bounds(areas[i].rect, 2);
    npdf_buffer_puts(&t.out, "q ");
    for (int k = 0; k < 3; ++k) put_number(&t.out, fmin(1, fmax(0, areas[i].color[k])));
    npdf_buffer_puts(&t.out, "rg ");
    put_number(&t.out, b.x0);
    put_number(&t.out, b.y0);
    put_number(&t.out, b.x1 - b.x0);
    put_number(&t.out, b.y1 - b.y0);
    npdf_buffer_puts(&t.out, "re f Q\n");
  }
  if (ok) {
    npdf_value dict;
    npdf_value_init(&dict);
    npdf_value_set_dict(&dict);
    const uint32_t content = t.out.failed ? 0 : add_packed(c, 0, &dict, &t.out);
    npdf_value_destroy(&dict);
    static const char *const __null_terminated old[] = {"Thumb", "PieceInfo", "Metadata",
                                                        "LastModified"};
    ok = content && tidy_resources(c, &t) && put_reference(&ro.value, "Contents", content) &&
         put(&ro.value, "Resources", &t.resources);
    for (size_t i = 0; ok && i < sizeof(old) / sizeof(old[0]); ++i) ok = take_out(&ro.value, old[i]);
    if (!ok) fail(c, "out of memory");
    ok = ok && redact_annotations(c, &ro.value) &&
         replace_object(c, number, &ro.value) &&
         npdf_imap_set(&c->pages, number, 0, 0);
    if (!ok) fail(c, "out of memory");
  }
  npdf_decoded_stream_destroy(&d);
  npdf_resolved_object_destroy(&ro);
  drop_buffer(&t.out);
  npdf_value_destroy(&t.resources);
  npdf_value_destroy(&page);
  npdf_value_destroy(&contents);
  return ok;
}

/* What concerns the document as a whole, once all pages are done. */
static int finish(redactor *c) {
  size_t slot = 0;
  int ok = 1;
  for (int more = npdf_imap_first(&c->fields, &slot); ok && more;
       ++slot, more = npdf_imap_next(&c->fields, &slot)) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&c->fields, slot);
    if (e) ok = leave_out_kids(c, (uint32_t)e->key);
  }
  return (ok || fail(c, "out of memory")) && tidy(c) &&
         (!npdf_imap_count(&c->gone) || drop_xfa(c));
}

static int run(redactor *c, npdf_redact_area *__counted_by(count) areas, size_t count,
                        int allow_refusal) {
  uint32_t pages = npdf_document_page_count(doc_of(c));
  npdf_imap done = {0};
  int ok = 1;
  for (size_t i = 0; ok && i < count; ++i) {
    areas[i].refused = 0;
    if (areas[i].page >= pages) ok = fail(c, "there is no such page");
  }
  for (size_t i = 0; ok && i < count; ++i) {
    const uint32_t page = areas[i].page;
    if (npdf_imap_contains(&done, page)) continue;
    if (!npdf_imap_set(&done, page, 0, 0)) {
      ok = fail(c, "out of memory");
    } else {
      const size_t glyphs = c->report.glyphs, images = c->report.images;
      const size_t shapes = c->report.shapes, annotations = c->report.annotations;
      if (redact_page(c, page, areas, count)) continue;
      ok = allow_refusal;
      c->report.glyphs = glyphs;
      c->report.images = images;
      c->report.shapes = shapes;
      c->report.annotations = annotations;
      ++c->report.refused;
      for (size_t k = i; k < count; ++k)
        if (areas[k].page == page) areas[k].refused = 1;
    }
  }
  npdf_imap_destroy(&done);
  return ok && (!npdf_imap_count(&c->pages) || finish(c));
}

__unsafe int npdf_redact(const uint8_t *__counted_by(size) data, size_t size,
                         const char *__null_terminated password,
                         npdf_redact_area *__counted_by(count) areas, size_t count,
                         int allow_refusal, uint8_t *_Owned _Nullable *out, size_t *out_size,
                         npdf_redact_report *_Nullable report) {
  *out = NULL;
  *out_size = 0;
  redactor *c = calloc(1, sizeof(*c));
  uint8_t *__single _Owned _Nullable update = NULL;
  size_t update_size = 0;
  int ok = 0, nothing = 0;
  const char *_Nullable __null_terminated error = "out of memory";
  if (c) {
    c->writer = npdf_writer_create();
    npdf_document_out opened = {0};
    size_t base_size = 0;
    if (c->writer) {
      error = "the file cannot be opened";
      /* A damaged file has other numbers in the writer, so read what that has. */
      if (npdf_writer_load_existing_password(c->writer, data, size, password)) {
        const uint8_t *base = npdf_writer_existing_data(c->writer, &base_size);
        if (base && npdf_writer_open_revision(c->writer, base, base_size, &opened)) c->doc = opened.doc;
      }
      if (c->doc) {
        ok = run(c, areas, count, allow_refusal);
        error = c->error;
        nothing = !npdf_imap_count(&c->pages);
        if (ok && !nothing && (!npdf_writer_write_incremental(c->writer, &update, &update_size) || !update)) {
          ok = 0;
          error = "the changes cannot be written";
        }
      }
    }
    for (size_t i = 0; i < c->font_count; ++i) {
      npdf_font_destroy(&c->fonts[i]->font);
      free(c->fonts[i]);
    }
    npdf_document_close(opened.doc);
    npdf_writer_destroy(c->writer);
    npdf_imap_destroy(&c->checked);
    npdf_imap_destroy(&c->pages);
    npdf_imap_destroy(&c->gone);
    npdf_imap_destroy(&c->replaced);
    npdf_imap_destroy(&c->texts);
    npdf_imap_destroy(&c->fields);
    free(_Take(c->areas));
    c->area_cap = 0;
    c->areas = NULL;
  }
  if (ok) {
    /* The update still has all that was replaced: write the file without it. */
    npdf_shrink_options opt = {0};
    npdf_shrink_report written = {0};
    opt.allow_signed = 1;
    opt.always_rewrite = 1;
    ok = npdf_shrink_password(nothing ? data : npdf_bytes_view(update, update_size),
                              nothing ? size : update_size, password, &opt, out, out_size, &written);
    if (!ok) error = written.error;
  }
  if (report) {
    *report = c ? c->report : (npdf_redact_report){0};
    report->error = ok ? NULL : error;
  }
  free(update);
  free(c);
  return ok;
}
