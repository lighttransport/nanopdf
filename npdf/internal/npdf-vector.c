/* SPDX-License-Identifier: Apache-2.0
 * npdf-vector — writes what the renderer draws as SVG or canvas JavaScript
 */
#include "npdf-vector.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIZE_DEFAULT ((size_t)256 << 20)

/* --- text output --- */

static void put(npdf_buffer *b, const char *__null_terminated s) { npdf_buffer_puts(b, s); }

__unsafe static void put_buffer(npdf_buffer *b, const npdf_buffer *from) {
  if (from->failed) b->failed = 1;
  if (from->size) npdf_buffer_append(b, NPDF_VIEW(const char *, from->data, from->size), from->size);
}

static void put_uint(npdf_buffer *b, uint64_t n) {
  char digits[24] = {0};
  size_t at = sizeof(digits) - 1;
  do {
    digits[--at] = (char)('0' + n % 10);
    n /= 10;
  } while (n);
  const char *__bidi_indexable p = digits;
  npdf_buffer_append(b, p + at, sizeof(digits) - 1 - at);
}

/* Independent of the locale, without trailing zeros. */
static void put_num(npdf_buffer *b, double x, int decimals) {
  static const double power[9] = {1, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8};
  if (!isfinite(x)) x = 0;
  x = fmax(-1e9, fmin(1e9, x));
  uint64_t n = (uint64_t)(fabs(x) * power[decimals] + 0.5);
  uint64_t unit = (uint64_t)power[decimals];
  if (n && x < 0) put(b, "-");
  uint64_t rest = n % unit;
  if (n / unit || !rest) put_uint(b, n / unit);
  if (!rest) return;
  char digits[10] = {'.'};
  size_t len = (size_t)decimals + 1;
  for (size_t i = len - 1; i > 0; --i) {
    digits[i] = (char)('0' + rest % 10);
    rest /= 10;
  }
  while (digits[len - 1] == '0') --len;
  npdf_buffer_append(b, digits, len);
}

#define COORD 3   /* decimals of points and lengths */
#define PRECISE 8 /* of matrices */

static void put_list(npdf_buffer *b, const double *__counted_by(n) x, size_t n, int decimals,
                     const char *__null_terminated between) {
  for (size_t i = 0; i < n; ++i) {
    if (i) put(b, between);
    put_num(b, x[i], decimals);
  }
}

/* Entries that multiply keep their digits, offsets are plain coordinates. */
static void put_matrix(npdf_buffer *b, const double m[6]) {
  put_list(b, m, 4, PRECISE, ",");
  put(b, ",");
  put_num(b, m[4], COORD);
  put(b, ",");
  put_num(b, m[5], COORD);
}

static void put_color(npdf_buffer *b, const uint8_t rgb[3]) {
  static const char hex[17] = "0123456789abcdef";
  char s[7] = {'#'};
  for (size_t i = 0; i < 3; ++i) {
    s[1 + 2 * i] = hex[rgb[i] >> 4];
    s[2 + 2 * i] = hex[rgb[i] & 15];
  }
  npdf_buffer_append(b, s, 7);
}

static void put_base64(npdf_buffer *b, const uint8_t *__counted_by(size) data, size_t size) {
  static const char code[65] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char chunk[1024];
  size_t n = 0;
  for (size_t i = 0; i < size; i += 3) {
    uint32_t v = (uint32_t)data[i] << 16;
    if (i + 1 < size) v |= (uint32_t)data[i + 1] << 8;
    if (i + 2 < size) v |= data[i + 2];
    chunk[n++] = code[v >> 18];
    chunk[n++] = code[v >> 12 & 63];
    chunk[n++] = i + 1 < size ? code[v >> 6 & 63] : '=';
    chunk[n++] = i + 2 < size ? code[v & 63] : '=';
    if (n == sizeof(chunk)) {
      npdf_buffer_append(b, chunk, n);
      n = 0;
    }
  }
  if (n) npdf_buffer_append(b, chunk, n);
}

__unsafe static void buffer_free(npdf_buffer *b) {
  free(b->data);
  npdf_memset_bytes(b, 0, sizeof(*b));
}

__unsafe static void put_name(npdf_buffer *b, npdf_vector_name name) {
  put(b, __unsafe_forge_null_terminated(const char *, name.s));
}

static int is_svg(const npdf_vector *v) { return v->format == NPDF_EXPORT_SVG; }

static void check_size(npdf_vector *v) {
  if (v->defs.failed || v->body.failed || v->text.failed || v->line.failed ||
      v->defs.size > v->max_size || v->body.size > v->max_size - v->defs.size ||
      v->text.size > v->max_size - v->defs.size - v->body.size)
    v->failed = 1;
}

static void put_id(npdf_buffer *b, npdf_vector_name prefix, uint32_t id) {
  put_name(b, prefix);
  put_uint(b, id);
}

/* ` attribute="url(#id)"` */
static void put_url(npdf_buffer *b, npdf_vector_name prefix,
                    const char *__null_terminated attribute, uint32_t id) {
  put(b, " ");
  put(b, attribute);
  put(b, "=\"url(#");
  put_id(b, prefix, id);
  put(b, ")\"");
}

/* --- things defined once and used by number --- */

static const uint8_t *__bidi_indexable buffer_bytes(const npdf_buffer *b) {
  __unsafe { return npdf_bytes_view(b->data, b->size); }
}

static uint64_t hash_buffer(const npdf_buffer *b) {
  uint64_t h = 1469598103934665603u;
  if (!b->size) return h;
  const uint8_t *__bidi_indexable p = buffer_bytes(b);
  size_t i = 0;
  for (; i + 8 <= b->size; i += 8) {
    uint64_t w = 0;
    for (size_t k = 0; k < 8; ++k) w |= (uint64_t)p[i + k] << (8 * k);
    h = (h ^ w) * 0x9E3779B97F4A7C15u;
    h ^= h >> 29;
  }
  for (; i < b->size; ++i) h = (h ^ p[i]) * 1099511628211u;
  return h ^ h >> 32;
}

static int same_def(const npdf_vector *v, const npdf_vector_def *d, uint64_t hash,
                             const npdf_buffer *rest) {
  if (d->hash != hash || d->size != rest->size || !d->size || v->defs.failed) return 0;
  const uint8_t *__bidi_indexable defs = buffer_bytes(&v->defs);
  return npdf_memcmp_bytes(defs + d->offset, buffer_bytes(rest), d->size) == 0;
}

static int table_grow(npdf_vector *v) {
  if (v->table && v->table_used * 2 < v->table_size) return 1;
  size_t size = v->table ? v->table_size * 2 : 256;
  npdf_vector_def *_Owned _Nullable grown = calloc(size, sizeof(npdf_vector_def));
  if (!grown) return 0;
  for (size_t i = 0; v->table && i < v->table_size; ++i) {
    if (!v->table[i].id) continue;
    size_t at = v->table[i].hash & (size - 1);
    while (grown[at].id) at = (at + 1) & (size - 1);
    grown[at] = v->table[i];
  }
  free(_Take(v->table));
  v->table_size = size;
  v->table = grown;
  return 1;
}

/* Define `start` id `rest`, or find that done already. */
static uint32_t define(npdf_vector *v, const char *__null_terminated start,
                       const npdf_buffer *rest) {
  if (v->failed || rest->failed || !table_grow(v) || !v->table) {
    v->failed = 1;
    return 0;
  }
  uint64_t hash = hash_buffer(rest);
  size_t at = hash & (v->table_size - 1);
  while (v->table[at].id) {
    npdf_vector_def d = v->table[at];
    if (same_def(v, &d, hash, rest)) return d.id;
    at = (at + 1) & (v->table_size - 1);
  }
  uint32_t id = ++v->last_id;
  put(&v->defs, start);
  put_id(&v->defs, v->prefix, id);
  npdf_vector_def d = {hash, v->defs.size, rest->size, id};
  put_buffer(&v->defs, rest);
  v->table[at] = d;
  v->table_used++;
  check_size(v);
  return id;
}

/* --- paths --- */

static npdf_pt mapped(npdf_pt p, const double *_Nullable __counted_by_or_null(6) m) {
  if (!m) return p;
  npdf_pt q = {m[0] * p.x + m[2] * p.y + m[4], m[1] * p.x + m[3] * p.y + m[5]};
  return q;
}

void npdf_vector_path(npdf_buffer *d, const npdf_pt *__counted_by(n) pts, size_t n, int closed,
                      const double *_Nullable __counted_by_or_null(6) m, int decimals) {
  int control = 0; /* points of a curve still to come */
  for (size_t i = 0; i < n; ++i) {
    if (isnan(pts[i].x)) {
      control = 3;
      continue;
    }
    npdf_pt p = mapped(pts[i], m);
    put(d, i == 0 ? "M" : control == 3 ? "C" : control ? " " : "L");
    put_num(d, p.x, decimals);
    put(d, " ");
    put_num(d, p.y, decimals);
    if (control) --control;
  }
  if (closed && n) put(d, "Z");
}

uint32_t npdf_vector_clip(npdf_vector *v, const npdf_buffer *d, int even_odd, uint32_t parent) {
  uint32_t id = ++v->last_id;
  if (is_svg(v)) {
    put(&v->body, "<clipPath id=\"");
    put_id(&v->body, v->prefix, id);
    put(&v->body, "\"");
    if (parent) put_url(&v->body, v->prefix, "clip-path", parent);
    put(&v->body, "><path d=\"");
    put_buffer(&v->body, d);
    put(&v->body, even_odd ? "\" clip-rule=\"evenodd\"/></clipPath>\n" : "\"/></clipPath>\n");
  } else {
    put(&v->body, "C(");
    put_uint(&v->body, id);
    put(&v->body, ",");
    put_uint(&v->body, parent);
    put(&v->body, ",\"");
    put_buffer(&v->body, d);
    put(&v->body, even_odd ? "\",\"evenodd\");\n" : "\",\"nonzero\");\n");
  }
  check_size(v);
  return id;
}

uint32_t npdf_vector_clip_box(npdf_vector *v, const double box[4], uint32_t parent) {
  if (!is_svg(v)) {
    uint32_t id = ++v->last_id;
    put(&v->body, "C(");
    put_uint(&v->body, id);
    put(&v->body, ",");
    put_uint(&v->body, parent);
    put(&v->body, ",[");
    put_list(&v->body, box, 4, COORD, ",");
    put(&v->body, "]);\n");
    check_size(v);
    return id;
  }
  npdf_buffer d = {0};
  put(&d, "M");
  put_list(&d, box, 2, COORD, " ");
  put(&d, "H");
  put_num(&d, box[2], COORD);
  put(&d, "V");
  put_num(&d, box[3], COORD);
  put(&d, "H");
  put_num(&d, box[0], COORD);
  put(&d, "Z");
  uint32_t id = npdf_vector_clip(v, &d, 0, parent);
  buffer_free(&d);
  return id;
}

/* --- objects --- */

static const char *__null_terminated blend_name(int blend, const char *__null_terminated normal) {
  switch (blend) {
    case 1: return "multiply";
    case 2: return "screen";
    case 3: return "overlay";
    case 4: return "darken";
    case 5: return "lighten";
    case 6: return "color-dodge";
    case 7: return "color-burn";
    case 8: return "hard-light";
    case 9: return "soft-light";
    case 10: return "difference";
    case 11: return "exclusion";
    case 12: return "hue";
    case 13: return "saturation";
    case 14: return "color";
    case 15: return "luminosity";
    default: return normal;
  }
}

/* In SVG, close the shared clip. */
static void leave_state(npdf_vector *v) {
  if (is_svg(v) && v->have_state) put(&v->body, "</g>\n");
  v->have_state = 0;
}

static void enter_scope(npdf_vector *v, npdf_vector_scope *outside) {
  outside->state = v->state;
  outside->have_state = v->have_state;
  outside->wrapped = v->wrapped;
  outside->width = v->width;
  outside->height = v->height;
  v->have_state = 0;
  v->wrapped = 0;
}

static void leave_scope(npdf_vector *v, const npdf_vector_scope *outside) {
  leave_state(v);
  v->state = outside->state;
  v->have_state = outside->have_state;
  v->wrapped = outside->wrapped;
  v->width = outside->width;
  v->height = outside->height;
}

static void begin_svg(npdf_vector *v, const npdf_vector_paint *p, int group) {
  if (!group && !p->mask && !p->blend) {
    v->wrapped = 0;
    if (v->have_state && v->state.clip != p->clip) leave_state(v);
    if (p->clip && !v->have_state) {
      put(&v->body, "<g");
      put_url(&v->body, v->prefix, "clip-path", p->clip);
      put(&v->body, ">\n");
      v->have_state = 1;
    }
    v->state = *p;
    return;
  }
  /* Blending and masks need a <g> outside of the shared one, which would be
   * composited on its own first. */
  leave_state(v);
  put(&v->body, "<g");
  if (p->clip) put_url(&v->body, v->prefix, "clip-path", p->clip);
  if (p->mask) put_url(&v->body, v->prefix, "mask", p->mask);
  if (p->opacity < 1) {
    put(&v->body, " opacity=\"");
    put_num(&v->body, p->opacity, COORD);
    put(&v->body, "\"");
  }
  if (p->blend || group) {
    put(&v->body, " style=\"");
    if (p->blend) {
      put(&v->body, "mix-blend-mode:");
      put(&v->body, blend_name(p->blend, "normal"));
      put(&v->body, ";");
    }
    put(&v->body, "isolation:isolate\"");
  }
  put(&v->body, ">\n");
  v->wrapped = 1;
}

void npdf_vector_begin(npdf_vector *v, const npdf_vector_paint *paint, int group,
                       npdf_vector_scope *outside) {
  npdf_vector_paint p = *paint;
  p.opacity = p.opacity > 0 ? fmin(1, p.opacity) : 0;
  if (is_svg(v)) {
    begin_svg(v, &p, group);
    if (group) enter_scope(v, outside);
    return;
  }
  const int layer = group || p.mask;
  v->wrapped = layer;
  if (!layer && v->have_state && v->state.clip == p.clip && v->state.blend == p.blend &&
      fabs(v->state.opacity - p.opacity) < 1e-9)
    return;
  put(&v->body, "b(");
  put_uint(&v->body, p.clip);
  put(&v->body, ",");
  put_num(&v->body, p.opacity, COORD);
  put(&v->body, ",\"");
  put(&v->body, blend_name(p.blend, "source-over"));
  put(&v->body, "\"");
  if (layer) {
    put(&v->body, ",1,");
    put_uint(&v->body, p.mask);
  }
  put(&v->body, ");\n");
  v->state = p;
  v->have_state = !layer;
  if (group) enter_scope(v, outside);
}

void npdf_vector_end(npdf_vector *v, int group, const npdf_vector_scope *outside) {
  if (group) leave_scope(v, outside);
  if (v->wrapped) {
    put(&v->body, is_svg(v) ? "</g>\n" : "e();\n");
    v->have_state = 0;
  }
  v->wrapped = 0;
  check_size(v);
}

/* The opacity of an SVG element that has no <g> of its own. */
static void put_opacity(npdf_vector *v) {
  if (v->wrapped || v->state.opacity >= 1) return;
  put(&v->body, " opacity=\"");
  put_num(&v->body, v->state.opacity, COORD);
  put(&v->body, "\"");
}

static void put_fill(npdf_vector *v, const uint8_t rgb[3]) {
  if (rgb[0] | rgb[1] | rgb[2]) {
    put(&v->body, " fill=\"");
    put_color(&v->body, rgb);
    put(&v->body, "\"");
  }
  put_opacity(v);
}

static void put_transform(npdf_buffer *b, const char *__null_terminated attribute,
                          const double m[6]) {
  put(b, " ");
  put(b, attribute);
  put(b, "=\"matrix(");
  put_matrix(b, m);
  put(b, ")\"");
}

void npdf_vector_fill(npdf_vector *v, const npdf_buffer *d, int even_odd, const uint8_t rgb[3]) {
  if (is_svg(v)) {
    put(&v->body, "<path");
    put_fill(v, rgb);
    if (even_odd) put(&v->body, " fill-rule=\"evenodd\"");
    put(&v->body, " d=\"");
    put_buffer(&v->body, d);
    put(&v->body, "\"/>\n");
  } else {
    put(&v->body, "F(\"");
    put_color(&v->body, rgb);
    put(&v->body, "\",\"");
    put_buffer(&v->body, d);
    put(&v->body, even_odd ? "\",\"evenodd\");\n" : "\",\"nonzero\");\n");
  }
  check_size(v);
}

void npdf_vector_fill_box(npdf_vector *v, const double box[4], const uint8_t rgb[3]) {
  if (is_svg(v)) {
    /* Zero is too thin to show at all, but does in a PDF. */
    const double w = fmax(box[2] - box[0], 0.1), h = fmax(box[3] - box[1], 0.1);
    put(&v->body, "<rect");
    put_fill(v, rgb);
    put(&v->body, " x=\"");
    put_num(&v->body, box[0], COORD);
    put(&v->body, "\" y=\"");
    put_num(&v->body, box[1], COORD);
    put(&v->body, "\" width=\"");
    put_num(&v->body, w, COORD);
    put(&v->body, "\" height=\"");
    put_num(&v->body, h, COORD);
    /* No seams between boxes that touch; but thin ones could vanish. */
    put(&v->body, w >= 1 && h >= 1 ? "\" shape-rendering=\"crispEdges\"/>\n" : "\"/>\n");
  } else {
    put(&v->body, "R(\"");
    put_color(&v->body, rgb);
    put(&v->body, "\",");
    put_list(&v->body, box, 4, COORD, ",");
    put(&v->body, ");\n");
  }
  check_size(v);
}

void npdf_vector_stroke(npdf_vector *v, const npdf_buffer *d, const npdf_pen *pen, double width,
                        const double *_Nullable __counted_by_or_null(6) m, const uint8_t rgb[3]) {
  static const char *__null_terminated const caps[3] = {"butt", "round", "square"};
  static const char *__null_terminated const joins[3] = {"miter", "round", "bevel"};
  const size_t cap = pen->cap > 0 && pen->cap < 3 ? (size_t)pen->cap : 0;
  const size_t join = pen->join > 0 && pen->join < 3 ? (size_t)pen->join : 0;
  const size_t dashes =
      pen->dash_count > 0 && pen->dash_count <= NPDF_DASH_MAX ? (size_t)pen->dash_count : 0;
  /* Dashes are given in user space; without a matrix, `width` is scaled. */
  const double k = m || !(pen->width > 0) ? 1 : width / pen->width;
  double dash[NPDF_DASH_MAX] = {0};
  for (size_t i = 0; i < dashes; ++i) dash[i] = pen->dash[i] * k;
  if (!is_svg(v)) {
    put(&v->body, "S(\"");
    put_color(&v->body, rgb);
    put(&v->body, "\",\"");
    put_buffer(&v->body, d);
    put(&v->body, "\",");
    put_num(&v->body, width, PRECISE);
    if (cap || join || dashes || m || fabs(pen->miter_limit - 10) > 1e-9) {
      put(&v->body, ",\"");
      put(&v->body, caps[cap]);
      put(&v->body, "\",\"");
      put(&v->body, joins[join]);
      put(&v->body, "\",");
      put_num(&v->body, pen->miter_limit, COORD);
      put(&v->body, ",[");
      put_list(&v->body, dash, dashes, PRECISE, ",");
      put(&v->body, "],");
      put_num(&v->body, pen->dash_phase * k, PRECISE);
      if (m) {
        put(&v->body, ",[");
        put_matrix(&v->body, m);
        put(&v->body, "]");
      }
    }
    put(&v->body, ");\n");
    check_size(v);
    return;
  }
  put(&v->body, "<path fill=\"none\" stroke=\"");
  put_color(&v->body, rgb);
  put(&v->body, "\"");
  put_opacity(v);
  if (width > 0) {
    put(&v->body, " stroke-width=\"");
    put_num(&v->body, width, PRECISE);
    put(&v->body, "\"");
  } else { /* as thin as possible */
    put(&v->body, " stroke-width=\".5\" vector-effect=\"non-scaling-stroke\"");
  }
  if (cap) {
    put(&v->body, " stroke-linecap=\"");
    put(&v->body, caps[cap]);
    put(&v->body, "\"");
  }
  if (join) {
    put(&v->body, " stroke-linejoin=\"");
    put(&v->body, joins[join]);
    put(&v->body, "\"");
  } else {
    put(&v->body, " stroke-miterlimit=\"");
    put_num(&v->body, fmax(1, pen->miter_limit), COORD);
    put(&v->body, "\"");
  }
  if (dashes) {
    put(&v->body, " stroke-dasharray=\"");
    put_list(&v->body, dash, dashes, PRECISE, " ");
    put(&v->body, "\" stroke-dashoffset=\"");
    put_num(&v->body, pen->dash_phase * k, PRECISE);
    put(&v->body, "\"");
  }
  if (m) put_transform(&v->body, "transform", m);
  put(&v->body, " d=\"");
  put_buffer(&v->body, d);
  put(&v->body, "\"/>\n");
  check_size(v);
}

/* --- glyphs --- */

uint32_t npdf_vector_glyph(npdf_vector *v, const npdf_buffer *d) {
  npdf_buffer rest = {0};
  put(&rest, is_svg(v) ? "\" d=\"" : ",\"");
  put_buffer(&rest, d);
  put(&rest, is_svg(v) ? "\"/>\n" : "\");\n");
  uint32_t id = define(v, is_svg(v) ? "<path id=\"" : "P(", &rest);
  buffer_free(&rest);
  return id;
}

int npdf_vector_run_add(npdf_vector_run *run, uint32_t glyph, const double m[6]) {
  double x = 0, y = 0;
  if (run->count) {
    for (size_t i = 0; i < 4; ++i)
      if (fabs(m[i] - run->m[i]) > 1e-9 * (1 + fabs(m[i]))) return 0;
    const double det = m[0] * m[3] - m[1] * m[2];
    const double dx = m[4] - run->m[4], dy = m[5] - run->m[5];
    if (!(fabs(det) > 0)) return 0;
    x = (m[3] * dx - m[2] * dy) / det;
    y = (m[0] * dy - m[1] * dx) / det;
  } else {
    for (size_t i = 0; i < 6; ++i) run->m[i] = m[i];
  }
  /* As id, x, y; the writer turns it into elements. */
  if (run->count++) put(&run->glyphs, ",");
  put_uint(&run->glyphs, glyph);
  put(&run->glyphs, ",");
  put_num(&run->glyphs, x, 1);
  put(&run->glyphs, ",");
  put_num(&run->glyphs, y, 1);
  return 1;
}

/* "id,x,y,id,x,y" as <use> elements. */
__unsafe static void put_uses(npdf_vector *v, const npdf_buffer *glyphs) {
  const char *__bidi_indexable p = NPDF_VIEW(const char *, glyphs->data, glyphs->size);
  static const char *__null_terminated const before[3] = {"<use href=\"#", "\" x=\"", "\" y=\""};
  size_t field = 0;
  for (size_t i = 0; i < glyphs->size;) {
    size_t end = i;
    while (end < glyphs->size && p[end] != ',') ++end;
    if (field == 0 || end != i + 1 || p[i] != '0') { /* 0 is the default */
      put(&v->body, before[field]);
      if (field == 0) put_name(&v->body, v->name);
      npdf_buffer_append(&v->body, p + i, end - i);
    }
    if (++field == 3) {
      put(&v->body, "\"/>");
      field = 0;
    }
    i = end + 1;
  }
}

void npdf_vector_run_flush(npdf_vector *v, npdf_vector_run *run, const uint8_t rgb[3]) {
  if (run->glyphs.failed) v->failed = 1;
  if (run->count && !run->glyphs.failed) {
    if (is_svg(v)) {
      put(&v->body, "<g");
      put_fill(v, rgb);
      put_transform(&v->body, "transform", run->m);
      put(&v->body, ">");
      put_uses(v, &run->glyphs);
      put(&v->body, "</g>\n");
    } else {
      put(&v->body, "N(\"");
      put_color(&v->body, rgb);
      put(&v->body, "\",[");
      put_matrix(&v->body, run->m);
      put(&v->body, "],[");
      put_buffer(&v->body, &run->glyphs);
      put(&v->body, "]);\n");
    }
  }
  buffer_free(&run->glyphs);
  run->count = 0;
  check_size(v);
}

/* --- images --- */

static void put_extent(npdf_buffer *b, uint32_t width, uint32_t height) {
  put(b, " width=\"");
  put_uint(b, width);
  put(b, "\" height=\"");
  put_uint(b, height);
  put(b, "\"");
}

uint32_t npdf_vector_image(npdf_vector *v, const uint8_t *__counted_by(size) data, size_t size,
                           int jpeg, uint32_t width, uint32_t height, uint32_t mask) {
  if (size / 3 > v->max_size / 4) {
    v->failed = 1;
    return 0;
  }
  npdf_buffer rest = {0};
  if (is_svg(v)) {
    uint32_t veil = 0;
    if (mask) {
      put(&rest, "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\"");
      put_extent(&rest, width, height);
      put(&rest, " style=\"mask-type:luminance\"><use href=\"#");
      put_id(&rest, v->prefix, mask);
      put(&rest, "\"/></mask>\n");
      veil = define(v, "<mask id=\"", &rest);
      buffer_free(&rest);
    }
    put(&rest, "\"");
    put_extent(&rest, width, height);
    if (veil) put_url(&rest, v->prefix, "mask", veil);
    put(&rest, " preserveAspectRatio=\"none\" href=\"");
  } else {
    put(&rest, ",\"");
  }
  put(&rest, jpeg ? "data:image/jpeg;base64," : "data:image/png;base64,");
  put_base64(&rest, data, size);
  put(&rest, is_svg(v) ? "\"/>\n" : "\"");
  if (!is_svg(v)) {
    if (mask) {
      put(&rest, ",");
      put_uint(&rest, mask);
    }
    put(&rest, ");\n");
  }
  uint32_t id = define(v, is_svg(v) ? "<image id=\"" : "I(", &rest);
  buffer_free(&rest);
  return id;
}

void npdf_vector_draw_image(npdf_vector *v, uint32_t image, uint32_t width, uint32_t height,
                            const double m[6], int blocks) {
  if (!image) return;
  if (is_svg(v)) {
    put(&v->body, "<use href=\"#");
    put_id(&v->body, v->prefix, image);
    put(&v->body, "\"");
    put_opacity(v);
    put_transform(&v->body, "transform", m);
    if (blocks) put(&v->body, " style=\"image-rendering:pixelated\"");
    put(&v->body, "/>\n");
  } else {
    put(&v->body, "X(");
    put_uint(&v->body, image);
    put(&v->body, ",");
    put_uint(&v->body, width);
    put(&v->body, ",");
    put_uint(&v->body, height);
    put(&v->body, ",[");
    put_matrix(&v->body, m);
    put(&v->body, blocks ? "],1);\n" : "]);\n");
  }
  check_size(v);
}

int npdf_vector_recall(const npdf_vector *v, uint32_t object, uint32_t color,
                       npdf_vector_picture *out) {
  for (size_t i = 0; object && v->known && i < v->known_count; ++i) {
    if (v->known[i].object != object || v->known[i].picture.color != color) continue;
    *out = v->known[i].picture;
    return 1;
  }
  return 0;
}

void npdf_vector_remember(npdf_vector *v, uint32_t object, const npdf_vector_picture *picture) {
  if (!object || !picture->id) return;
  if (!v->known || v->known_count == v->known_size) {
    size_t size = v->known ? v->known_size * 2 : 32;
    npdf_vector_known *_Owned _Nullable grown = calloc(size, sizeof(npdf_vector_known));
    if (!grown) return;
    for (size_t i = 0; v->known && i < v->known_count; ++i) grown[i] = v->known[i];
    free(_Take(v->known));
    v->known_size = size;
    v->known = grown;
  }
  npdf_vector_known k = {object, *picture};
  v->known[v->known_count++] = k;
}

static uint32_t crc_bytes(uint32_t crc, const uint8_t *__counted_by(size) data, size_t size) {
  /* Four bits at a time */
  static const uint32_t table[16] = {
      0,          0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
      0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
      0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    crc = crc >> 4 ^ table[crc & 15];
    crc = crc >> 4 ^ table[crc & 15];
  }
  return crc;
}

static void put_be32(npdf_buffer *b, uint32_t n) {
  const uint8_t bytes[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
  npdf_buffer_append(b, bytes, 4);
}

static void png_chunk(npdf_buffer *b, const uint8_t type[4], const uint8_t *__counted_by(size) data,
                      size_t size) {
  put_be32(b, (uint32_t)size);
  npdf_buffer_append(b, type, 4);
  if (size) npdf_buffer_append(b, data, size);
  put_be32(b, ~crc_bytes(crc_bytes(0xffffffffu, type, 4), data, size));
}

/* Hand over the bytes of a buffer. */
__unsafe static int buffer_to_out(npdf_buffer *b, npdf_flate_out *out) {
  if (b->failed || !b->data) {
    buffer_free(b);
    return 0;
  }
  size_t size = b->size;
  uint8_t *__bidi_indexable data = npdf_mut_bytes_view(b->data, size);
  npdf_memset_bytes(b, 0, sizeof(*b));
  free(_Take(out->data));
  out->size = size;
  out->data = data;
  return 1;
}

int npdf_vector_png_wrap(const uint8_t *__counted_by(size) packed, size_t size, uint32_t width,
                         uint32_t height, int channels, const uint8_t rgb[3],
                         npdf_flate_out *out) {
  static const uint8_t ihdr[4] = {'I', 'H', 'D', 'R'}, plte[4] = {'P', 'L', 'T', 'E'},
                       trns[4] = {'t', 'R', 'N', 'S'}, idat[4] = {'I', 'D', 'A', 'T'},
                       iend[4] = {'I', 'E', 'N', 'D'};
  static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  if (!width || !height || size >= INT32_MAX) return 0;
  npdf_buffer b = {0};
  uint8_t header[13] = {0};
  for (size_t i = 0; i < 4; ++i) {
    header[i] = (uint8_t)(width >> (24 - 8 * i));
    header[4 + i] = (uint8_t)(height >> (24 - 8 * i));
  }
  header[8] = 8;
  header[9] = channels == 4 ? 6 : channels == 1 ? 0 : 2;
  const uint8_t palette[6] = {rgb[0], rgb[1], rgb[2], rgb[0], rgb[1], rgb[2]};
  const uint8_t clear[1] = {0};
  if (!channels) {
    header[8] = 1;
    header[9] = 3;
  }
  npdf_buffer_append(&b, signature, 8);
  png_chunk(&b, ihdr, header, 13);
  if (!channels) {
    png_chunk(&b, plte, palette, 6);
    png_chunk(&b, trns, clear, 1);
  }
  png_chunk(&b, idat, packed, size);
  png_chunk(&b, iend, clear, 0);
  return buffer_to_out(&b, out);
}

int npdf_vector_png(const uint8_t *__counted_by(size) pixels, size_t size, uint32_t width,
                    uint32_t height, int channels, const uint8_t rgb[3], npdf_flate_out *out) {
  const size_t row = channels ? (size_t)width * (size_t)channels : ((size_t)width + 7) / 8;
  if (!width || !height || size / row < height) return 0;
  npdf_flate_out rows = {0}, packed = {0};
  const uint8_t *__bidi_indexable all = pixels;
  const int ok = npdf_png_filter(all, row, height, channels ? (size_t)channels : 1, &rows) &&
                 rows.data && npdf_flate_deflate_level(rows.data, rows.size, 4, &packed) &&
                 packed.data &&
                 npdf_vector_png_wrap(packed.data, packed.size, width, height, channels, rgb, out);
  free(_Take(rows.data));
  free(_Take(packed.data));
  return ok;
}

/* --- gradients and patterns --- */

/* Cover the surface with a paint server. */
static void cover(npdf_vector *v, uint32_t id) {
  put(&v->body, "<rect");
  put_opacity(v);
  put(&v->body, " width=\"");
  put_num(&v->body, v->width, COORD);
  put(&v->body, "\" height=\"");
  put_num(&v->body, v->height, COORD);
  put(&v->body, "\"");
  put_url(&v->body, v->prefix, "fill", id);
  put(&v->body, "/>\n");
}

static void put_stop(npdf_buffer *b, int svg, double offset, const uint8_t rgb[3],
                     int clear) {
  if (svg) {
    put(b, "<stop offset=\"");
    put_num(b, offset, 5);
    put(b, "\" stop-color=\"");
    put_color(b, rgb);
    put(b, clear ? "\" stop-opacity=\"0\"/>" : "\"/>");
  } else {
    put(b, ",");
    put_num(b, offset, 5);
    put(b, ",\"");
    put_color(b, rgb);
    put(b, clear ? "00\"" : "\"");
  }
}

/* The stops needed to come within a step of every sample. Beyond an end that
 * is not extended nothing is painted: a clear stop at the same place. */
static void put_stops(npdf_buffer *b, int svg, const uint8_t rgb[257 * 3],
                      int extend_start, int extend_end) {
  const uint8_t *__bidi_indexable c = rgb;
  if (!extend_start) put_stop(b, svg, 0, c, 1);
  put_stop(b, svg, 0, c, 0);
  for (size_t from = 0; from < 256;) {
    size_t to = from + 1;
    for (size_t next = to + 1; next <= 256; ++next) {
      int close = 1;
      for (size_t i = from + 1; i < next && close; ++i) {
        const double t = (double)(i - from) / (double)(next - from);
        for (size_t k = 0; k < 3; ++k)
          if (fabs(c[from * 3 + k] * (1 - t) + c[next * 3 + k] * t - c[i * 3 + k]) > 1) close = 0;
      }
      if (!close) break;
      to = next;
    }
    put_stop(b, svg, (double)to / 256, c + to * 3, 0);
    from = to;
  }
  if (!extend_end) put_stop(b, svg, 1, c + 256 * 3, 1);
}

void npdf_vector_gradient(npdf_vector *v, int radial, const double coords[6], const double m[6],
                          const uint8_t rgb[257 * 3], int extend_start, int extend_end) {
  double c[6] = {coords[0], coords[1], coords[2], coords[3], coords[4], coords[5]};
  uint8_t turned[257 * 3];
  for (size_t i = 0; i < 257; ++i) {
    /* SVG wants the inner circle first. */
    const size_t from = radial && coords[2] > coords[5] ? 256 - i : i;
    for (size_t k = 0; k < 3; ++k) turned[i * 3 + k] = rgb[from * 3 + k];
  }
  if (radial && coords[2] > coords[5]) {
    for (size_t i = 0; i < 6; ++i) c[i] = coords[(i + 3) % 6];
    int swap = extend_start;
    extend_start = extend_end;
    extend_end = swap;
  }
  if (!is_svg(v)) {
    put(&v->body, "G([");
    put_list(&v->body, c, radial ? 6 : 4, PRECISE, ",");
    put(&v->body, "],[");
    put_matrix(&v->body, m);
    put(&v->body, "]");
    put_stops(&v->body, 0, turned, extend_start, extend_end);
    put(&v->body, ");\n");
    check_size(v);
    return;
  }
  static const char *__null_terminated const axial[4] = {"x1", "y1", "x2", "y2"};
  static const char *__null_terminated const round[6] = {"fx", "fy", "fr", "cx", "cy", "r"};
  npdf_buffer d = {0};
  put(&d, "\" gradientUnits=\"userSpaceOnUse\"");
  for (size_t i = 0; i < (radial ? 6u : 4u); ++i) {
    put(&d, " ");
    put(&d, radial ? round[i] : axial[i]);
    put(&d, "=\"");
    put_num(&d, c[i], PRECISE);
    put(&d, "\"");
  }
  put_transform(&d, "gradientTransform", m);
  put(&d, ">");
  put_stops(&d, 1, turned, extend_start, extend_end);
  put(&d, radial ? "</radialGradient>\n" : "</linearGradient>\n");
  uint32_t id = define(v, radial ? "<radialGradient id=\"" : "<linearGradient id=\"", &d);
  buffer_free(&d);
  if (id) cover(v, id);
  check_size(v);
}

uint32_t npdf_vector_pattern_begin(npdf_vector *v, const double m[6], double width, double height,
                                   npdf_vector_scope *outside) {
  uint32_t id = ++v->last_id;
  if (is_svg(v)) {
    put(&v->body, "<pattern id=\"");
    put_id(&v->body, v->prefix, id);
    put(&v->body, "\" patternUnits=\"userSpaceOnUse\" width=\"");
    put_num(&v->body, width, PRECISE);
    put(&v->body, "\" height=\"");
    put_num(&v->body, height, PRECISE);
    put(&v->body, "\"");
    put_transform(&v->body, "patternTransform", m);
    put(&v->body, ">\n");
  } else {
    put(&v->body, "T([");
    put_matrix(&v->body, m);
    put(&v->body, "],");
    put_num(&v->body, width, PRECISE);
    put(&v->body, ",");
    put_num(&v->body, height, PRECISE);
    put(&v->body, ",()=>{\n");
  }
  enter_scope(v, outside);
  v->width = width;
  v->height = height;
  v->no_text++;
  return id;
}

void npdf_vector_pattern_end(npdf_vector *v, uint32_t id, const npdf_vector_scope *outside) {
  v->no_text--;
  leave_scope(v, outside);
  put(&v->body, is_svg(v) ? "</pattern>\n" : "});\n");
  if (is_svg(v)) cover(v, id);
  check_size(v);
}

/* --- masks --- */

/* As a filter in SVG: the function's values at 33 places. */
static void put_mask_filter(npdf_vector *v, uint32_t id, int luminosity,
                            const uint8_t *__counted_by(256) table) {
  put(&v->body, "<filter id=\"");
  put_id(&v->body, v->prefix, id);
  put(&v->body, "\" filterUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"");
  put_num(&v->body, v->width, COORD);
  put(&v->body, "\" height=\"");
  put_num(&v->body, v->height, COORD);
  put(&v->body, "\" color-interpolation-filters=\"sRGB\">");
  if (luminosity)
    put(&v->body, "<feColorMatrix values=\".3 .59 .11 0 0 .3 .59 .11 0 0 .3 .59 .11 0 0 0 0 0 1 0\"/>");
  put(&v->body, "<feComponentTransfer>");
  static const char *__null_terminated const channel[4] = {"<feFuncR", "<feFuncG", "<feFuncB",
                                                           "<feFuncA"};
  for (size_t k = luminosity ? 0 : 3; k < (luminosity ? 3u : 4u); ++k) {
    put(&v->body, channel[k]);
    put(&v->body, " type=\"table\" tableValues=\"");
    for (size_t i = 0; i <= 32; ++i) {
      const size_t at = i * 255 / 32;
      if (i) put(&v->body, " ");
      put_num(&v->body, table[at] / 255.0, COORD);
    }
    put(&v->body, "\"/>");
  }
  put(&v->body, "</feComponentTransfer></filter>\n");
}

uint32_t npdf_vector_mask_begin(npdf_vector *v, int luminosity, const uint8_t back[3],
                                const uint8_t *_Nullable __counted_by_or_null(256) table,
                                npdf_vector_scope *outside) {
  uint32_t filter = 0;
  if (is_svg(v) && table) {
    filter = ++v->last_id;
    put_mask_filter(v, filter, luminosity, table);
  }
  uint32_t id = ++v->last_id;
  if (is_svg(v)) {
    put(&v->body, "<mask id=\"");
    put_id(&v->body, v->prefix, id);
    put(&v->body, "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"");
    put_num(&v->body, v->width, COORD);
    put(&v->body, "\" height=\"");
    put_num(&v->body, v->height, COORD);
    put(&v->body, luminosity ? "\" style=\"mask-type:luminance\"><g" : "\" style=\"mask-type:alpha\"><g");
    if (filter) put_url(&v->body, v->prefix, "filter", filter);
    put(&v->body, ">\n");
    if (luminosity || filter) { /* something for the filter to work on */
      put(&v->body, "<rect width=\"");
      put_num(&v->body, v->width, COORD);
      put(&v->body, "\" height=\"");
      put_num(&v->body, v->height, COORD);
      put(&v->body, "\" fill=\"");
      put_color(&v->body, back);
      put(&v->body, luminosity ? "\"/>\n" : "\" fill-opacity=\"0\"/>\n");
    }
  } else {
    put(&v->body, "M(");
    put_uint(&v->body, id);
    put(&v->body, ",");
    if (luminosity) {
      put(&v->body, "\"");
      put_color(&v->body, back);
      put(&v->body, "\"");
    } else {
      put(&v->body, "0");
    }
    put(&v->body, ",");
    if (table) {
      put(&v->body, "[");
      for (size_t i = 0; i < 256; ++i) {
        if (i) put(&v->body, ",");
        put_uint(&v->body, table[i]);
      }
      put(&v->body, "]");
    } else {
      put(&v->body, "0");
    }
    put(&v->body, ",()=>{\n");
  }
  enter_scope(v, outside);
  v->no_text++;
  return id;
}

void npdf_vector_mask_end(npdf_vector *v, const npdf_vector_scope *outside) {
  v->no_text--;
  leave_scope(v, outside);
  put(&v->body, is_svg(v) ? "</g></mask>\n" : "});\n");
  check_size(v);
}

/* --- selectable text --- */

__unsafe static void flush_line(npdf_vector *v) {
  npdf_buffer *line = &v->line;
  size_t shown = 0;
  const char *__bidi_indexable p = NPDF_VIEW(const char *, line->data, line->size);
  for (size_t i = 0; i < line->size; ++i) shown += p[i] != ' ';
  const double size = hypot(v->line_up[0], v->line_up[1]);
  const double unit = hypot(v->line_dir[0], v->line_dir[1]);
  if (shown && !line->failed && size > 1e-3 && unit > 1e-9) {
    const double m[6] = {v->line_dir[0] / unit, v->line_dir[1] / unit, -v->line_up[0] / size,
                         -v->line_up[1] / size, v->line_x, v->line_y};
    const double length = hypot(v->line_end_x - v->line_x, v->line_end_y - v->line_y);
    put(&v->text, "<text");
    put_transform(&v->text, "transform", m);
    put(&v->text, " font-size=\"");
    put_num(&v->text, size, COORD);
    if (length > 0.01) {
      put(&v->text, "\" textLength=\"");
      put_num(&v->text, length, COORD);
      put(&v->text, "\" lengthAdjust=\"spacingAndGlyphs");
    }
    put(&v->text, "\">");
    put_buffer(&v->text, line);
    put(&v->text, "</text>\n");
  }
  line->size = 0;
  check_size(v);
}

/* Whether text at (x, y) continues the line; 2 if after a space. */
static int continues(const npdf_vector *v, double x, double y, const double dir[2],
                     const double up[2]) {
  const double size = hypot(up[0], up[1]), unit = hypot(dir[0], dir[1]);
  if (!v->line.size || !(size > 0) || !(unit > 0)) return 0;
  for (size_t i = 0; i < 2; ++i)
    if (fabs(dir[i] - v->line_dir[i]) > 0.01 * unit || fabs(up[i] - v->line_up[i]) > 0.01 * size)
      return 0;
  const double dx = x - v->line_end_x, dy = y - v->line_end_y;
  const double along = (dx * dir[0] + dy * dir[1]) / unit;
  const double across = (dx * dir[1] - dy * dir[0]) / unit;
  if (fabs(across) > 0.1 * size || along < -0.3 * size || along > 1.2 * size) return 0;
  return along > 0.2 * size ? 2 : 1;
}

void npdf_vector_text(npdf_vector *v, const uint8_t *__counted_by(size) utf8, size_t size, double x,
                      double y, const double dir[2], const double up[2], double advance) {
  if (v->no_text || !is_svg(v) || v->failed || !size || !isfinite(x + y + advance) ||
      !isfinite(dir[0] + dir[1] + up[0] + up[1]))
    return;
  int joined = continues(v, x, y, dir, up);
  if (!joined) {
    flush_line(v);
    v->line_x = x;
    v->line_y = y;
    for (size_t i = 0; i < 2; ++i) {
      v->line_dir[i] = dir[i];
      v->line_up[i] = up[i];
    }
  } else if (joined == 2) {
    put(&v->line, " ");
  }
  v->line_end_x = x + advance * dir[0];
  v->line_end_y = y + advance * dir[1];
  size_t pos = 0;
  while (pos < size) {
    uint32_t c = npdf_utf8_next(utf8, size, &pos);
    if (c == '&') {
      put(&v->line, "&amp;");
    } else if (c == '<') {
      put(&v->line, "&lt;");
    } else if (c == '>') {
      put(&v->line, "&gt;");
    } else if (c < 32 || c == 0xA0) {
      put(&v->line, " ");
    } else if (c != 0xFFFD && c != 0xFFFE && c != 0xFFFF) {
      char out[4] = {0};
      npdf_buffer_append(&v->line, out, npdf_utf8_encode(c, out));
    }
  }
}

/* --- the whole --- */

static int set_name(npdf_vector *v, const char *__null_terminated name) {
  size_t n = 0;
  for (; *name; ++name) {
    const char c = *name;
    const int letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if (n + 1 >= sizeof(v->name.s) || (!letter && (n == 0 || c < '0' || c > '9'))) return 0;
    v->name.s[n++] = c;
  }
  v->name.s[n] = 0;
  return n > 0;
}

__unsafe int npdf_vector_init(npdf_vector *v, const npdf_export_options *_Nullable options,
                              double width, double height) {
  npdf_memset_bytes(v, 0, sizeof(*v));
  const char *_Nullable __null_terminated name = NULL;
  v->max_size = MAX_SIZE_DEFAULT;
  v->width = width;
  v->height = height;
  if (options) {
    v->format = options->format;
    v->no_text = options->no_text != 0;
    if (options->max_size) v->max_size = options->max_size;
    name = options->name;
  }
  if (v->format != NPDF_EXPORT_SVG && v->format != NPDF_EXPORT_CANVAS_JS &&
      v->format != NPDF_EXPORT_CANVAS_HTML)
    return 0;
  if (!set_name(v, name ? name : is_svg(v) ? "n" : "drawPage")) return 0;
  if (is_svg(v)) v->prefix = v->name;
  return 1;
}

void npdf_vector_destroy(npdf_vector *v) {
  buffer_free(&v->defs);
  buffer_free(&v->body);
  buffer_free(&v->text);
  buffer_free(&v->line);
  free(_Take(v->table));
  v->table_size = 0;
  v->table = NULL;
  free(_Take(v->known));
  v->known_size = 0;
  v->known = NULL;
}

/* What the calls in the script do:
 *   D  clips, masks, glyphs and images by number; L the surface drawn on: its
 *      context, matrix, size, and current clip; Z the surfaces around it
 *   b  start an object: clip, opacity, blending, and on a surface of its own if
 *      it is a group or has a mask; e ends that. The surface is as large as the
 *      boxes among the clips, at `at` on the page of W by H pixels
 *   I  an image, maybe with a gray one for its opacity (K: those to combine)
 * Upright boxes take whole pixels, like in the renderer, so that those that
 * touch show no seam. */
static void put_script(npdf_vector *v, npdf_buffer *b) {
  put(b, "async function ");
  put_name(b, v->name);
  put(b, "(canvas, scale = 1) {\nconst W=");
  put_num(b, v->width, COORD);
  put(b, ",H=");
  put_num(b, v->height, COORD);
  put(b, ",D=[],J=[],K=[],Z=[];let L;\n"
      "const P=(i,d)=>{D[i]=new Path2D(d)};\n"
      "const I=(i,s,m)=>{if(m)K.push([i,m]);J.push(new Promise((ok,no)=>{const e=new Image();"
      "e.onload=()=>{D[i]=e;ok()};e.onerror=()=>no(new Error(\"image \"+i));e.src=s}))};\n");
  put(b,
      "const home=()=>L.x.setTransform(...L.B);\n"
      "const on=(c,B,w,h)=>{const x=c.getContext(\"2d\");x.imageSmoothingQuality=\"high\";"
      "x.save();L={x,B,w,h,c:0,W:c.width,H:c.height};home()};\n"
      "const enter=(cw,ch,B,w,h)=>{const c=document.createElement(\"canvas\");c.width=cw;"
      "c.height=ch;Z.push(L);on(c,B,w,h)};\n"
      "const leave=()=>{const c=L.x.canvas;L=Z.pop();return c};\n"
      "const box=(q,f)=>{const B=L.B;return[f(q[0]*B[0]+B[4]),f(q[1]*B[3]+B[5]),"
      "f(q[2]*B[0]+B[4]),f(q[3]*B[3]+B[5])]};\n"
      "const again=i=>{const{B,w,h,W,H}=L;let a=0,b=0,u=W,v=H;"
      "for(let c=D[i];c;c=D[c.up])if(c.q){const q=c.q;a=Math.max(a,Math.floor(q[0]*B[0]));"
      "b=Math.max(b,Math.floor(q[1]*B[3]));u=Math.min(u,Math.ceil(q[2]*B[0]));"
      "v=Math.min(v,Math.ceil(q[3]*B[3]))}"
      "enter(Math.max(1,u-a),Math.max(1,v-b),[B[0],0,0,B[3],-a,-b],w,h);L.W=W;L.H=H;"
      "L.x.canvas.at=[a,b]};\n"
      "const use=i=>{if(L.c===i)return;const x=L.x;x.restore();x.save();home();"
      "for(let c=D[i];c;c=D[c.up]){if(c.q){const q=box(c.q,v=>Math.ceil(v-.5));"
      "x.setTransform(1,0,0,1,0,0);x.beginPath();x.rect(q[0],q[1],q[2]-q[0],q[3]-q[1]);x.clip();"
      "home()}else x.clip(c.p,c.r)}home();L.c=i};\n");
  put(b,
      "const C=(i,up,d,r)=>{D[i]=typeof d===\"string\"?{up,p:new Path2D(d),r}:{up,q:d}};\n"
      "const set=(c,a,o)=>{use(c);L.x.globalAlpha=a;L.x.globalCompositeOperation=o};\n"
      "const b=(c,a,o,own,m)=>{if(own){again(c);L.after=[c,a,o,m]}else set(c,a,o)};\n"
      "const lay=c=>{L.x.setTransform(1,0,0,1,L.B[4],L.B[5]);L.x.drawImage(c,...c.at);home()};\n"
      "const e=()=>{const[c,a,o,m]=L.after;if(m){set(0,1,\"destination-in\");lay(D[m])}"
      "const top=leave();set(c,a,o);lay(top)};\n"
      "const F=(c,d,r)=>{L.x.fillStyle=c;L.x.fill(new Path2D(d),r)};\n"
      "const R=(c,...q)=>{const p=box(q,Math.round),x=L.x;for(const k of[0,1])"
      "if(p[k+2]<=p[k]){p[k]=Math.floor(q[k]*L.B[k*3]+L.B[4+k]);p[k+2]=p[k]+1}x.fillStyle=c;"
      "x.setTransform(1,0,0,1,0,0);x.fillRect(p[0],p[1],p[2]-p[0],p[3]-p[1]);home()};\n");
  put(b,
      "const S=(c,d,w,cap,join,limit,dash,phase,m)=>{const x=L.x;if(m)x.transform(...m);"
      "const t=x.getTransform();x.strokeStyle=c;"
      "x.lineWidth=Math.max(w,1/Math.sqrt(Math.abs(t.a*t.d-t.b*t.c)));x.lineCap=cap||\"butt\";"
      "x.lineJoin=join||\"miter\";x.miterLimit=limit||10;x.setLineDash(dash||[]);"
      "x.lineDashOffset=phase||0;x.stroke(new Path2D(d));home()};\n"
      "const N=(c,m,g)=>{const x=L.x;x.fillStyle=c;for(let i=0;i<g.length;i+=3){"
      "x.transform(...m);x.translate(g[i+1],g[i+2]);x.fill(D[g[i]]);home()}};\n"
      "const X=(i,w,h,m,blocks)=>{L.x.imageSmoothingEnabled=!blocks;L.x.transform(...m);"
      "L.x.drawImage(D[i],0,0,w,h);home()};\n"
      "const G=(q,m,...s)=>{const x=L.x,g=q.length>4?x.createRadialGradient(...q):"
      "x.createLinearGradient(...q);for(let i=0;i<s.length;i+=2)g.addColorStop(s[i],s[i+1]);"
      "const n=new DOMMatrix(m).inverse();x.transform(...m);x.fillStyle=g;x.beginPath();"
      "for(const[u,v]of[[0,0],[L.w,0],[L.w,L.h],[0,L.h]]){const p=n.transformPoint({x:u,y:v});"
      "x.lineTo(p.x,p.y)}x.fill();home()};\n");
  put(b,
      "const T=(m,w,h,f)=>{const t=new DOMMatrix(L.B).multiply(new DOMMatrix(m));"
      "const px=(n,a,b)=>Math.min(2048,Math.max(1,Math.round(n*Math.hypot(a,b))));"
      "const cw=px(w,t.a,t.b),ch=px(h,t.c,t.d);enter(cw,ch,[cw/w,0,0,ch/h,0,0],w,h);f();"
      "const p=L.x.createPattern(leave(),\"repeat\");"
      "p.setTransform(new DOMMatrix(m).scale(w/cw,h/ch));L.x.fillStyle=p;"
      "L.x.fillRect(0,0,L.w,L.h)};\n"
      "const M=(i,back,t,f)=>{again(0);if(back){L.x.fillStyle=back;L.x.fillRect(0,0,L.w,L.h)}f();"
      "const c=leave();D[i]=c;if(!back&&!t)return;const x=c.getContext(\"2d\");"
      "const g=x.getImageData(0,0,c.width,c.height),p=g.data;for(let k=0;k<p.length;k+=4){"
      "const v=back?Math.round(.3*p[k]+.59*p[k+1]+.11*p[k+2]):p[k+3];p[k+3]=t?t[v]:v}"
      "x.putImageData(g,0,0)};\n");
  put_buffer(b, &v->defs);
  put(b, "await Promise.all(J);\n"
      "for(const[i,m]of K){const w=Math.max(D[i].width,D[m].width),"
      "h=Math.max(D[i].height,D[m].height),f=e=>{const c=document.createElement(\"canvas\");"
      "c.width=w;c.height=h;const x=c.getContext(\"2d\");x.drawImage(e,0,0,w,h);"
      "return[c,x,x.getImageData(0,0,w,h)]},[c,x,p]=f(D[i]),q=f(D[m])[2].data;"
      "for(let k=0;k<q.length;k+=4)p.data[k+3]=q[k];x.putImageData(p,0,0);D[i]=c}\n"
      "canvas.width=Math.ceil(W*scale);canvas.height=Math.ceil(H*scale);\n"
      "on(canvas,[scale,0,0,scale,0,0],W,H);\n"
      "L.x.fillStyle=\"#fff\";L.x.fillRect(0,0,W+1,H+1);\n");
  put_buffer(b, &v->body);
  put(b, "L.x.restore();\n}\n");
}

static void put_svg(npdf_vector *v, npdf_buffer *b) {
  put(b, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"");
  put_num(b, v->width, COORD);
  put(b, "\" height=\"");
  put_num(b, v->height, COORD);
  put(b, "\" viewBox=\"0 0 ");
  put_num(b, v->width, COORD);
  put(b, " ");
  put_num(b, v->height, COORD);
  put(b, "\">\n<defs>\n");
  put_buffer(b, &v->defs);
  put(b, "</defs>\n<rect width=\"100%\" height=\"100%\" fill=\"#fff\"/>\n");
  put_buffer(b, &v->body);
  if (v->text.size) {
    put(b, "<g fill-opacity=\"0\" font-family=\"sans-serif\" xml:space=\"preserve\">\n");
    put_buffer(b, &v->text);
    put(b, "</g>\n");
  }
  put(b, "</svg>\n");
}

int npdf_vector_finish(npdf_vector *v, npdf_flate_out *out) {
  leave_state(v);
  flush_line(v);
  check_size(v);
  if (v->failed) return 0;
  npdf_buffer b = {0};
  if (is_svg(v)) {
    put_svg(v, &b);
  } else if (v->format == NPDF_EXPORT_CANVAS_JS) {
    put_script(v, &b);
  } else {
    put(&b, "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>PDF page</title></head>\n"
        "<body style=\"margin:0\"><canvas id=\"page\" style=\"width:");
    put_num(&b, v->width, COORD);
    put(&b, "px;height:");
    put_num(&b, v->height, COORD);
    put(&b, "px\"></canvas>\n<script>\n");
    put_script(v, &b);
    put_name(&b, v->name);
    put(&b, "(document.getElementById(\"page\"),window.devicePixelRatio||1);\n"
        "</script></body></html>\n");
  }
  return buffer_to_out(&b, out);
}
