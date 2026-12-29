/* SPDX-License-Identifier: Apache-2.0
 * C11 content interpretation for Unicode extraction and geometric analysis.
 * No rasterizer or font-program dependency: advances come from PDF metrics.
 */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "npdf-analysis.h"
#include "npdf-content.h"
#include "npdf-font.h"
#include "npdf-layers.h"
#include "npdf-lost-font.h"

typedef struct {
  double ctm[6], size, spacing, word, hscale, leading, rise;
  npdf_font* _Nullable _Unchecked font;
} text_graphics;
typedef struct {
  npdf_font font;
  uint32_t id;
  uint16_t gen;
  uint64_t scope;
  char name[64];
} font_slot;
typedef struct {
  npdf_document* _Unchecked doc;
  npdf_text_page_data* _Unchecked out;
  text_graphics gs, stack[64];
  unsigned stack_count;
  double tm[6], tlm[6];
  font_slot* _Unchecked fonts[256];
  size_t font_count;
  /* Fonts by the names used last, which saves looking them up in the file. */
  struct {
    uint64_t scope;
    char name[64];
    font_slot* _Nullable _Unchecked slot;
  } recent[16];
  size_t next_recent;
  uint64_t scope, next_scope;
  struct {
    size_t first;
    char *_Owned _Nullable __null_terminated text;
  } marked[64];
  size_t marked_count;
  size_t hidden_from; /* the marked_count at which a layer that is off began */
  size_t operations;
  int failed;
  /* The content stream that runs, and what it shows with each font: looked at only if
   * a font is missing. */
  const uint8_t* _Nullable _Unchecked content;
  size_t content_size;
  npdf_lost_fonts* _Nullable _Unchecked lost_fonts;
} text_context;
typedef struct {
  npdf_rule *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t count, cap;
} rule_vec;
static npdf_rule *_Nullable rule_push(rule_vec *v) {
  if (v->count >= v->cap) {
    size_t next = v->cap ? v->cap * 2 : 64;
    if (next < v->cap || next > SIZE_MAX / sizeof(npdf_rule)) return NULL;
    npdf_rule *old = _Take(v->items);
    const size_t old_cap = v->cap;
    npdf_rule *p = (npdf_rule *)malloc(next * sizeof(*p));
    if (!p) {
      v->cap = old_cap;
      v->items = old;
      return NULL;
    }
    if (v->count) npdf_memcpy_bytes(p, old, v->count * sizeof(*p));
    free(old);
    v->cap = next;
    v->items = p;
  }
  npdf_rule *items = v->items;
  if (!items) return NULL;
  return &items[v->count++];
}
static npdf_rule *__bidi_indexable rules_of(rule_vec *v) {
  if (!v->items) abort();
  return v->items;
}

static int npdf_tag_eq(const char *_Nullable __null_terminated opv, size_t len,
                              const char *__null_terminated lit, size_t litlen) {
  if (!opv || len != litlen) return 0;
  const char *__bidi_indexable op = __null_terminated_to_indexable(opv);
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t i = 0; i < len; ++i) if (op[i] != l[i]) return 0;
  return 1;
}

static char *__bidi_indexable npdf_buf_data(npdf_buffer *b) {
  if (!b->data) abort();
  return b->data;
}

static npdf_value *_Nullable __bidi_indexable npdf_array_items(npdf_value *v) {
  return v->array.items;
}

static npdf_content_element *_Nullable __bidi_indexable npdf_ctok_elements(
    npdf_content_token *t) {
  return t->elements;
}


/* What `v` is or refers to, in `copy` if it had to be loaded. NULL if there is none. */
__unsafe static const npdf_value* _Nullable resolved(text_context* c, const npdf_value* _Nullable v,
                                                     npdf_value* copy) {
  if (!v || v->kind != NPDF_VALUE_REFERENCE) return v;
  return npdf_resolve_copy(c->doc, v, copy) ? copy : NULL;
}
__unsafe static npdf_font* remember(text_context* c, const char* name, font_slot* slot) {
  const size_t i = c->next_recent++ % 16;
  c->recent[i].scope = c->scope;
  snprintf(c->recent[i].name, sizeof(c->recent[i].name), "%.63s", name);
  c->recent[i].slot = slot;
  return &slot->font;
}
__unsafe static npdf_font* font_for(text_context* c, const npdf_value* res,
                           const char* name) {
  for (size_t i = 0; i < 16; i++)
    if (c->recent[i].slot && c->recent[i].scope == c->scope && !strcmp(c->recent[i].name, name))
      return &c->recent[i].slot->font;
  npdf_value fs;
  npdf_value_init(&fs);
  const npdf_value* found = resolved(c, npdf_value_dict_get_const(res, "Font"), &fs);
  const npdf_value* v = found ? npdf_value_dict_get_const(found, name) : NULL;
  uint32_t id =
      v && v->kind == NPDF_VALUE_REFERENCE ? v->ref.object_number : 0;
  uint16_t gen =
      v && v->kind == NPDF_VALUE_REFERENCE ? v->ref.generation : 0;
  for (size_t i = 0; i < c->font_count; i++) {
    font_slot* s = c->fonts[i];
    if ((id && s->id == id && s->gen == gen) ||
        (!id && !s->id && s->scope == c->scope && !strcmp(s->name, name))) {
      npdf_value_destroy(&fs);
      return remember(c, name, s);
    }
  }
  npdf_value_destroy(&fs);
  if (c->font_count == 256) {
    c->failed = 1;
    return NULL;
  }
  font_slot* s = calloc(1, sizeof(*s));
  if (!s) {
    c->failed = 1;
    return NULL;
  }
  if (!npdf_font_load(c->doc, res, name, &s->font)) {
    free(s);
    c->failed = 1;
    return NULL;
  }
  if (s->font.dictionary.kind != NPDF_VALUE_DICT) { /* missing: show what can be told */
    if (!c->lost_fonts && c->content) {
      c->lost_fonts = malloc(sizeof(*c->lost_fonts));
      if (c->lost_fonts)
        npdf_lost_fonts_scan(c->lost_fonts, npdf_bytes_view(c->content, c->content_size),
                             c->content_size);
    }
    npdf_lost_font_prepare(&s->font, c->lost_fonts && npdf_lost_font_is_ascii(c->lost_fonts, name));
  }
  s->id = id;
  s->gen = gen;
  s->scope = c->scope;
  snprintf(s->name, sizeof(s->name), "%.63s", name);
  c->fonts[c->font_count++] = s;
  return remember(c, name, s);
}
static void shift_text(text_context* c, double distance) {
  int vertical = 0;
  __unsafe { vertical = c->gs.font && c->gs.font->vertical; }
  if (vertical) {
    c->tm[4] += c->tm[2] * distance;
    c->tm[5] += c->tm[3] * distance;
  } else {
    c->tm[4] += c->tm[0] * distance;
    c->tm[5] += c->tm[1] * distance;
  }
}
static void next_line(text_context* c, double tx, double ty) {
  c->tlm[4] += c->tlm[0] * tx + c->tlm[2] * ty;
  c->tlm[5] += c->tlm[1] * tx + c->tlm[3] * ty;
  npdf_memcpy_bytes(c->tm, c->tlm, sizeof(c->tm));
}
__unsafe static int show(text_context* c, const uint8_t* __counted_by(n) s, size_t n) {
  if (!c->gs.font) return 1;
  for (size_t i = 0; i < n;) {
    char scratch[64];
    npdf_decoded_char d = npdf_font_decode_view(c->gs.font, s + i, n - i, scratch);
    if (!d.used) return 0;
    i += d.used;
    const int space = d.used == 1 && s[i - 1] == 32;
    double width = npdf_font_width(c->gs.font, d.code) / 1000 * c->gs.size;
    double advance = (width + c->gs.spacing +
                      (space ? c->gs.word : 0)) *
                     c->gs.hscale;
    double down_x = 0, down_y = 0; /* from the pen to the origin of a glyph in a column */
    if (c->gs.font->vertical) {
      double vx, vy, w1;
      npdf_font_vertical_metrics(c->gs.font, d.code, &vx, &vy, &w1);
      down_x = -vx / 1000 * c->gs.size * c->gs.hscale;
      down_y = -vy / 1000 * c->gs.size;
      advance = w1 / 1000 * c->gs.size + c->gs.spacing +
                (space ? c->gs.word : 0);
    }
    if (c->hidden_from) {
      shift_text(c, advance);
      continue;
    }
    if (c->out->count >= 4000000) return 0;
    if (c->out->count >= c->out->capacity) {
      size_t next = c->out->capacity ? c->out->capacity * 2 : 64;
      if (next < c->out->capacity || next > SIZE_MAX / sizeof(npdf_text_glyph))
        return 0;
      npdf_text_glyph *grown =
          (npdf_text_glyph *)realloc(c->out->glyphs, next * sizeof(*grown));
      if (!grown) return 0;
      c->out->capacity = next;
      c->out->glyphs = grown;
    }
    if (!c->out->glyphs) return 0;
    npdf_text_glyph* g = &c->out->glyphs[c->out->count];
    npdf_memset_bytes(g, 0, sizeof(*g));
    size_t z = d.text_len;
    char *text = (char *)malloc(z + 1);
    if (!text) return 0;
    char* _Nullable text_buf = npdf_mut_chars_view(text, z + 1);
    if (z) {
      npdf_memcpy_bytes(text_buf, npdf_bytes_view(d.text, z), z);
    }
    text_buf[z] = 0;
    g->text = text;
    double m[6];
    npdf_memcpy_bytes(m, c->gs.ctm, sizeof(m));
    npdf_matrix_concat(m, c->tm);
    npdf_matrix_point(m, 0, c->gs.rise, &g->x, &g->y);
    double asc = c->gs.font->ascent / 1000 * c->gs.size,
           desc = c->gs.font->descent / 1000 * c->gs.size;
    if (asc <= desc) {
      asc = .8 * c->gs.size;
      desc = -.2 * c->gs.size;
    }
    double x[4] = {0, width * c->gs.hscale, width * c->gs.hscale, 0};
    double y[4] = {desc + c->gs.rise, desc + c->gs.rise, asc + c->gs.rise,
                   asc + c->gs.rise};
    for (int j = 0; j < 4; j++)
      npdf_matrix_point(m, x[j] + down_x, y[j] + down_y, &g->quad[j * 2], &g->quad[j * 2 + 1]);
    g->size = fabs(c->gs.size) * hypot(m[2], m[3]);
    g->font_id = c->gs.font->object_number;
    g->source_index = (uint32_t)c->out->count;
    g->vertical = c->gs.font->vertical;
    g->unmapped = d.unmapped;
    g->advance_x = advance * (g->vertical ? m[2] : m[0]);
    g->advance_y = advance * (g->vertical ? m[3] : m[1]);
    c->out->unmapped += (uint32_t)d.unmapped;
    c->out->count++;
    shift_text(c, advance);
  }
  return 1;
}
__unsafe static int add_rule(text_context* c, double x0, double y0, double x1,
                    double y1) {
  if (c->hidden_from) return 1;
  if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1))
    return 1;
  if (hypot(x1 - x0, y1 - y0) < 2) return 1;
  if (fabs(x0 - x1) > .5 && fabs(y0 - y1) > .5) return 1;
  if (c->out->rule_count >= 1000000) return 0;
  if (c->out->rule_count >= c->out->rule_capacity) {
    size_t next = c->out->rule_capacity ? c->out->rule_capacity * 2 : 64;
    if (next < c->out->rule_capacity || next > SIZE_MAX / sizeof(npdf_rule))
      return 0;
    npdf_rule *grown = (npdf_rule *)realloc(c->out->rules, next * sizeof(*grown));
    if (!grown) return 0;
    c->out->rule_capacity = next;
    c->out->rules = grown;
  }
  if (!c->out->rules) return 0;
  c->out->rules[c->out->rule_count++] = (npdf_rule){x0, y0, x1, y1};
  return 1;
}
__unsafe static void end_marked(text_context* c) {
  if (!c->marked_count) return;
  if (c->hidden_from == c->marked_count) c->hidden_from = 0;
  size_t index = --c->marked_count, first = c->marked[index].first;
  char *_Nullable text = _Take(c->marked[index].text);
  if (text && first < c->out->count) {
    if (!c->out->glyphs) {
      free(_Take(text));
      return;
    }
    npdf_text_glyph* g = &c->out->glyphs[first];
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (size_t i = first; i < c->out->count; i++) {
      for (int k = 0; k < 4; k++) {
        double x = c->out->glyphs[i].quad[k * 2],
               y = c->out->glyphs[i].quad[k * 2 + 1];
        x0 = fmin(x0, x);
        y0 = fmin(y0, y);
        x1 = fmax(x1, x);
        y1 = fmax(y1, y);
      }
      free(_Take(c->out->glyphs[i].text));
    }
    const npdf_text_glyph* end = &c->out->glyphs[c->out->count - 1];
    const double end_x = end->x + end->advance_x, end_y = end->y + end->advance_y;
    g->advance_x = end_x - g->x;
    g->advance_y = end_y - g->y;
    g->text = _Take(text);
    double q[8] = {x0, y0, x1, y0, x1, y1, x0, y1};
    npdf_memcpy_bytes(g->quad, q, sizeof(q));
    c->out->count = first + 1;
  }
  free(_Take(text));
}
static int process(text_context*, const uint8_t *_Nullable __counted_by(size), size_t size,
                   const npdf_value*,
                   unsigned);
__unsafe static int form(text_context* c, const npdf_value* res, const char* name,
                unsigned depth) {
  if (depth >= 32) {
    c->out->warnings++;
    return 1;
  }
  if (c->hidden_from) return 1;
  npdf_value xs, xo, rs;
  npdf_value_init(&xs);
  npdf_value_init(&xo);
  npdf_value_init(&rs);
  int ok = 1;
  npdf_decoded_stream d = {0};
  text_graphics saved = c->gs;
  uint64_t saved_scope = c->scope;
  double tm[6], tlm[6];
  const npdf_value *dict;
  const npdf_value *sub;
  const npdf_value *xobjects = resolved(c, npdf_value_dict_get_const(res, "XObject"), &xs);
  if (!xobjects ||
      !npdf_resolve_copy(c->doc, npdf_value_dict_get_const(xobjects, name), &xo) ||
      xo.kind != NPDF_VALUE_STREAM)
    goto done;
  dict = npdf_value_stream_dict(&xo);
  sub = npdf_value_dict_get_const(dict, "Subtype");
  if (!sub || sub->kind != NPDF_VALUE_NAME || strcmp(sub->name, "Form"))
    goto done;
  if (npdf_value_dict_get_const(dict, "OC") &&
      !npdf_layers_visible(c->doc, npdf_value_dict_get_const(dict, "OC")))
    goto done;
  npdf_memcpy_bytes(tm, c->tm, sizeof(tm));
  npdf_memcpy_bytes(tlm, c->tlm, sizeof(tlm));
  unsigned stack = c->stack_count;
  size_t marked = c->marked_count;
  const npdf_value* m = npdf_value_dict_get_const(dict, "Matrix");
  if (m && m->kind == NPDF_VALUE_ARRAY && m->array.count == 6) {
    double a[6];
    for (int j = 0; j < 6; j++)
      a[j] = npdf_value_as_real(&npdf_array_items((npdf_value *)m)[j]);
    npdf_matrix_concat(c->gs.ctm, a);
  }
  const npdf_value* resources = res;
  const npdf_value* own = resolved(c, npdf_value_dict_get_const(dict, "Resources"), &rs);
  if (own && own->kind == NPDF_VALUE_DICT) {
    resources = own;
    c->scope = xo.object_number ? xo.object_number
                                : ((UINT64_C(1) << 32) | ++c->next_scope);
  }
  npdf_document_decode_stream(c->doc, &xo, xo.object_number, xo.generation, &d);
  if (d.success)
    ok = process(c, d.data, d.size, resources, depth + 1);
  else
    c->out->warnings++;
  npdf_decoded_stream_destroy(&d);
  while (c->marked_count > marked) end_marked(c);
  c->gs = saved;
  c->scope = saved_scope;
  npdf_memcpy_bytes(c->tm, tm, sizeof(tm));
  npdf_memcpy_bytes(c->tlm, tlm, sizeof(tlm));
  c->stack_count = stack;
done:
  npdf_value_destroy(&xs);
  npdf_value_destroy(&xo);
  npdf_value_destroy(&rs);
  return ok;
}
__unsafe static int process(text_context* c, const uint8_t *_Nullable __counted_by(size) data, size_t size,
                   const npdf_value* res, unsigned depth) {
  npdf_parser p;
  const uint8_t *__bidi_indexable data_view =
      npdf_bytes_view(data, size ? size : 1);
  npdf_parser_init(&p, data_view, size);
  double args[8] = {0};
  size_t argc = 0;
  char name[64] = "", tag[64] = ""; /* the last two names */
  npdf_content_token pending = {0};
  npdf_value props;
  npdf_value_init(&props);
  const uint8_t* outer = c->content;
  const size_t outer_size = c->content_size;
  npdf_lost_fonts* outer_lost = c->lost_fonts;
  c->content = data;
  c->content_size = size;
  c->lost_fonts = NULL;
  rule_vec path = {0};
  double px = 0, py = 0, sx = 0, sy = 0;
  int have_path = 0, ok = 1;
  unsigned stack_base = c->stack_count;
  for (;;) {
    npdf_content_token t = {0};
    if (!npdf_content_next(&p, &t)) {
      c->out->warnings++;
      break;
    }
    if (t.kind == NPDF_CTOK_EOF) break;
    if (++c->operations > 10000000) {
      npdf_content_token_destroy(&t);
      ok = 0;
      break;
    }
    if (t.kind == NPDF_CTOK_NUMBER) {
      if (argc < 8) args[argc++] = t.number;
    } else if (t.kind == NPDF_CTOK_NAME) {
      npdf_memcpy_bytes(tag, name, sizeof(tag));
      strncpy(name, t.name, 63);
      name[63] = 0;
    } else if (t.kind == NPDF_CTOK_DICT) {
      npdf_parser q;
      const uint8_t *__bidi_indexable dict_view =
          npdf_bytes_view(t.dict_data, t.dict_size ? t.dict_size : 1);
      npdf_parser_init(&q, dict_view, t.dict_size);
      npdf_value_destroy(&props);
      npdf_parse_object(&q, &props);
    } else if (t.kind == NPDF_CTOK_STRING || t.kind == NPDF_CTOK_ARRAY) {
      npdf_content_token_destroy(&pending);
      pending = t;
      npdf_memset_bytes(&t, 0, sizeof(t));
    } else if (t.kind == NPDF_CTOK_OPERATOR) {
#define OP(s) (t.op_len == sizeof(s) - 1 && npdf_tag_eq(t.op, sizeof(s) - 1, s, sizeof(s) - 1))
      if (OP("BI")) { /* step over the data */
        npdf_value skipped;
        npdf_content_inline_image(&p, &skipped);
        npdf_value_destroy(&skipped);
      } else if (OP("BT")) {
        npdf_matrix_identity(c->tm);
        npdf_matrix_identity(c->tlm);
      } else if (OP("Tf") && argc) {
        c->gs.size = args[argc - 1];
        c->gs.font = font_for(c, res, name);
      } else if (OP("Tm") && argc == 6) {
        npdf_memcpy_bytes(c->tm, args, sizeof(c->tm));
        npdf_memcpy_bytes(c->tlm, args, sizeof(c->tlm));
      } else if ((OP("Td") || OP("TD")) && argc >= 2) {
        if (OP("TD")) c->gs.leading = -args[1];
        next_line(c, args[0], args[1]);
      } else if (OP("T*"))
        next_line(c, 0, -c->gs.leading);
      else if (OP("Tc") && argc)
        c->gs.spacing = args[0];
      else if (OP("Tw") && argc)
        c->gs.word = args[0];
      else if (OP("Tz") && argc)
        c->gs.hscale = args[0] / 100;
      else if (OP("TL") && argc)
        c->gs.leading = args[0];
      else if (OP("Ts") && argc)
        c->gs.rise = args[0];
      else if (OP("Tj") || OP("'") || OP("\"")) {
        if (OP("\"") && argc >= 2) {
          c->gs.word = args[0];
          c->gs.spacing = args[1];
        }
        if (OP("'") || OP("\"")) next_line(c, 0, -c->gs.leading);
        if (pending.kind == NPDF_CTOK_STRING && pending.str)
          ok = show(c, pending.str, pending.str_len);
      } else if (OP("TJ") && pending.kind == NPDF_CTOK_ARRAY) {
        for (size_t i = 0; i < pending.elem_count && ok; i++) {
          npdf_content_element* e = &npdf_ctok_elements(&pending)[i];
          if (e->kind == NPDF_CTOK_STRING && e->str)
            ok = show(c, e->str, e->str_len);
          else if (e->kind == NPDF_CTOK_NUMBER)
            shift_text(
                c, -e->number / 1000 * c->gs.size *
                       (c->gs.font && c->gs.font->vertical ? 1 : c->gs.hscale));
        }
      } else if (OP("q")) {
        if (c->stack_count < 64)
          c->stack[c->stack_count++] = c->gs;
        else
          ok = 0;
      } else if (OP("Q")) {
        if (c->stack_count > stack_base) c->gs = c->stack[--c->stack_count];
      } else if (OP("cm") && argc == 6)
        npdf_matrix_concat(c->gs.ctm, args);
      else if (OP("Do"))
        ok = form(c, res, name, depth);
      else if (OP("BDC") || OP("BMC")) {
        if (c->marked_count == 64) {
          ok = 0;
        } else {
          char *_Nullable __null_terminated actual = NULL;
          npdf_value named, properties;
          npdf_value_init(&named);
          npdf_value_init(&properties);
          if (props.kind != NPDF_VALUE_DICT && OP("BDC")) {
            npdf_resolve_copy(c->doc,
                              npdf_value_dict_get_const(res, "Properties"),
                              &properties);
            npdf_resolve_copy(
                c->doc, npdf_value_dict_get_const(&properties, name), &named);
          }
          const npdf_value* v = npdf_value_dict_get_const(
              props.kind == NPDF_VALUE_DICT ? &props : &named, "ActualText");
          if (v && v->kind == NPDF_VALUE_STRING)
            actual = npdf_pdf_string(
                npdf_bytes_view(v->str.data, v->str.size ? v->str.size : 1),
                v->str.size);
          c->marked[c->marked_count].first = c->out->count;
          c->marked[c->marked_count++].text = _Take(actual);
          if (!c->hidden_from && OP("BDC") && strcmp(tag, "OC") == 0 &&
              !npdf_layers_named_visible(c->doc, res, name))
            c->hidden_from = c->marked_count;
          npdf_value_destroy(&named);
          npdf_value_destroy(&properties);
        }
      } else if (OP("EMC"))
        end_marked(c);
      else if (OP("m") && argc >= 2) {
        npdf_matrix_point(c->gs.ctm, args[0], args[1], &px, &py);
        sx = px;
        sy = py;
        have_path = 1;
      } else if ((OP("l") && argc >= 2) || OP("h")) {
        double x = sx, y = sy;
        if (OP("l")) npdf_matrix_point(c->gs.ctm, args[0], args[1], &x, &y);
        if (have_path) {
          npdf_rule *r = rule_push(&path);
          if (!r) ok = 0;
          else *r = (npdf_rule){px, py, x, y};
        }
        px = x;
        py = y;
      } else if (OP("re") && argc >= 4) {
        double x[4] = {args[0], args[0] + args[2], args[0] + args[2], args[0]},
               y[4] = {args[1], args[1], args[1] + args[3], args[1] + args[3]};
        for (int j = 0; j < 4; j++) {
          double x0, y0, x1, y1;
          npdf_matrix_point(c->gs.ctm, x[j], y[j], &x0, &y0);
          npdf_matrix_point(c->gs.ctm, x[(j + 1) % 4], y[(j + 1) % 4], &x1,
                            &y1);
          npdf_rule *r = rule_push(&path);
          if (!r) {
            ok = 0;
            break;
          }
          *r = (npdf_rule){x0, y0, x1, y1};
        }
      } else if (OP("S") || OP("s") || OP("B") || OP("B*") || OP("b") ||
                 OP("b*") || OP("f") || OP("f*") || OP("F")) {
        if (path.count) {
          if (OP("f") || OP("f*") || OP("F")) {
            double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
            npdf_rule *__bidi_indexable pv = rules_of(&path);
            for (size_t j = 0; j < path.count; j++) {
              x0 = fmin(x0, fmin(pv[j].x0, pv[j].x1));
              x1 = fmax(x1, fmax(pv[j].x0, pv[j].x1));
              y0 = fmin(y0, fmin(pv[j].y0, pv[j].y1));
              y1 = fmax(y1, fmax(pv[j].y0, pv[j].y1));
            }
            if (y1 - y0 <= 3)
              ok = add_rule(c, x0, (y0 + y1) / 2, x1, (y0 + y1) / 2);
            else if (x1 - x0 <= 3)
              ok = add_rule(c, (x0 + x1) / 2, y0, (x0 + x1) / 2, y1);
          } else {
            npdf_rule *__bidi_indexable pv2 = rules_of(&path);
            for (size_t j = 0; j < path.count && ok; j++)
              ok = add_rule(c, pv2[j].x0, pv2[j].y0, pv2[j].x1, pv2[j].y1);
          }
        }
        path.count = 0;
        have_path = 0;
      } else if (OP("n")) {
        path.count = 0;
        have_path = 0;
      }
      argc = 0;
      tag[0] = name[0] = 0;
      npdf_content_token_destroy(&pending);
      npdf_value_destroy(&props);
#undef OP
    }
    npdf_content_token_destroy(&t);
    if (!ok || c->failed) {
      ok = 0;
      break;
    }
  }
  free(_Take(path.items));
  path.cap = 0;
  path.items = NULL;
  free(c->lost_fonts);
  c->lost_fonts = outer_lost;
  c->content = outer;
  c->content_size = outer_size;
  npdf_content_token_destroy(&pending);
  npdf_value_destroy(&props);
  return ok;
}
/* The caller has already released every glyph string. */
__unsafe static void free_empty_glyphs(npdf_text_glyph *_Owned _Nullable glyphs) {
  free(glyphs);
}

void npdf_text_page_data_destroy(npdf_text_page_data* _Empties d) {
  if (d->glyphs)
    for (size_t i = 0; i < d->count; i++) free(_Take(d->glyphs[i].text));
  free_empty_glyphs(_Take(d->glyphs));
  free(_Take(d->rules));
  _Set(d->glyphs, d->capacity, NULL, 0);
  _Set(d->rules, d->rule_capacity, NULL, 0);
  d->count = d->rule_count = 0;
  d->unmapped = d->warnings = 0;
}
__unsafe static int contents(text_context* c, const npdf_value* page,
                             const npdf_value* res) {
  npdf_decoded_stream d;
  uint32_t failed = 0;
  int ok = 1;
  if (npdf_page_decode_contents(c->doc, page, &d, &failed))
    ok = process(c, d.data, d.size, res, 0);
  c->out->warnings += failed;
  npdf_decoded_stream_destroy(&d);
  return ok;
}
__unsafe int npdf_text_collect(npdf_document* doc, const npdf_value* page,
                      npdf_text_page_data* out) {
  if (!out) return 0;
  npdf_memset_bytes(out, 0, sizeof(*out));
  if (!doc || !page || page->kind != NPDF_VALUE_DICT) return 0;
  text_context* c = calloc(1, sizeof(*c));
  if (!c) return 0;
  c->doc = doc;
  c->out = out;
  c->gs.size = 12;
  c->gs.hscale = 1;
  npdf_matrix_identity(c->gs.ctm);
  npdf_matrix_identity(c->tm);
  npdf_matrix_identity(c->tlm);
  npdf_value res;
  npdf_value_init(&res);
  npdf_resolve_copy(doc, npdf_value_dict_get_const(page, "Resources"), &res);
  int ok = contents(c, page, &res);
  while (c->marked_count) end_marked(c);
  for (size_t i = 0; i < c->font_count; i++) {
    npdf_font_destroy(&c->fonts[i]->font);
    free(c->fonts[i]);
  }
  free(c);
  npdf_value_destroy(&res);
  if (!ok) npdf_text_page_data_destroy(out);
  return ok;
}
__unsafe int npdf_page_extract_text(npdf_document* doc, const npdf_value* page,
                           char *_Owned _Nullable *out, size_t* len) {
  if (!out || !len) return 0;
  free(_Take(*out));
  *len = 0;
  npdf_text_page_data d;
  if (!npdf_text_collect(doc, page, &d)) return 0;
  npdf_buffer b = {0};
  for (size_t i = 0; d.glyphs && i < d.count; i++) {
    npdf_text_glyph* g = &d.glyphs[i];
    if (i) {
      npdf_text_glyph* p = &d.glyphs[i - 1];
      double threshold = fmax(.5, fmin(g->size, p->size) * .35);
      double dx = g->x - p->x, dy = g->y - p->y;
      double adv = hypot(p->advance_x, p->advance_y);
      double cross = adv > 1e-8
                         ? fabs(dx * p->advance_y - dy * p->advance_x) / adv
                         : fabs(dy);
      if (cross > threshold)
        npdf_buffer_puts(&b, "\n");
      else {
        double gap = adv > 1e-8
                         ? (dx * p->advance_x + dy * p->advance_y) / adv - adv
                         : dx;
        if (gap > fmax(.5, g->size * .12) && b.size &&
            npdf_buf_data(&b)[b.size - 1] != ' ' && g->text[0] != ' ') {
          /* A column beside a line; but not the upright figures within a column. */
          if (g->vertical != p->vertical && gap > fmax(g->size, p->size))
            npdf_buffer_puts(&b, "\n");
          else
            npdf_buffer_puts(&b, " ");
        }
      }
    }
    npdf_buffer_puts(&b, g->text);
  }
  npdf_text_page_data_destroy(&d);
  *len = b.size;
  /* bounds include the NUL so an empty page ("") is still one element */
  *out = __unsafe_null_terminated_to_indexable(npdf_buffer_take(&b));
  return *out != NULL;
}
int npdf_document_extract_page_text(npdf_document* doc, uint32_t index,
                                    char *_Owned _Nullable *out, size_t* len) {
  if (!out || !len) return 0;
  free(_Take(*out));
  *len = 0;
  npdf_value p = {0};
  npdf_value_init(&p);
  if (!npdf_document_get_page(doc, index, &p)) {
    npdf_value_destroy(&p);
    return 0;
  }
  int ok = npdf_page_extract_text(doc, &p, out, len);
  npdf_value_destroy(&p);
  return ok;
}
void npdf_text_run_destroy(npdf_text_run *_Nullable r) {
  if (!r) return;
  free(_Take(r->text));
  r->x = r->y = r->size = 0;
  r->writing_mode = NPDF_TEXT_WRITING_HORIZONTAL;
}

/* The flat C API returns the allocation and its element count separately. */
__unsafe void npdf_text_runs_destroy(npdf_text_run *_Owned _Nullable runs,
                            uint32_t count) {
  if (!runs) return;
  npdf_text_run *__bidi_indexable items = NPDF_VIEW(npdf_text_run *, runs, count);
  for (uint32_t i = 0; i < count; i++) npdf_text_run_destroy(&items[i]);
  free(runs);
}

__unsafe int npdf_page_extract_text_runs(npdf_document* doc, const npdf_value* page,
                                npdf_text_run* _Owned _Nullable *out, uint32_t* count) {
  if (!out || !count) return 0;
  if (*out) npdf_text_runs_destroy(_Take(*out), *count);
  *count = 0;
  npdf_text_page_data d;
  if (!npdf_text_collect(doc, page, &d)) return 0;
  npdf_text_run* r = calloc(d.count ? d.count : 1, sizeof(*r));
  if (!r) {
    npdf_text_page_data_destroy(&d);
    return 0;
  }
  for (size_t i = 0; d.glyphs && i < d.count; i++) {
    r[i].text = _Take(d.glyphs[i].text);
    r[i].x = d.glyphs[i].x;
    r[i].y = d.glyphs[i].y;
    r[i].size = d.glyphs[i].size;
    r[i].writing_mode = d.glyphs[i].vertical ? NPDF_TEXT_WRITING_VERTICAL
                                             : NPDF_TEXT_WRITING_HORIZONTAL;
  }
  *count = (uint32_t)d.count;
  *out = r;
  npdf_text_page_data_destroy(&d);
  return 1;
}
