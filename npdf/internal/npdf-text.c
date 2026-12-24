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
    char* _Nullable _Unchecked text;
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
/* Returns the (possibly reallocated) buffer, or NULL on failure. The caller
 * assigns it back, which keeps the pointer typed at the call site instead of
 * passing a void** out parameter. */
__unsafe static void *_Nullable grow(void *_Nullable data, size_t *cap,
                                      size_t count, size_t elem) {
  if (count < *cap) return data;
  size_t next = *cap ? *cap * 2 : 64;
  if (next < *cap || next > SIZE_MAX / elem) return NULL;
  void *p = realloc(data, next * elem);
  if (!p) return NULL;
  *cap = next;
  return p;
}

static int npdf_tag_eq(const char *_Nullable __null_terminated opv, size_t len,
                              const char *__null_terminated lit, size_t litlen) {
  if (!opv || len != litlen) return 0;
  const char *__bidi_indexable op = __null_terminated_to_indexable(opv);
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t i = 0; i < len; ++i) if (op[i] != l[i]) return 0;
  return 1;
}

__unsafe static char *__bidi_indexable npdf_buf_data(npdf_buffer *b) {
  return NPDF_VIEW(char *, b->data, b->capacity ? b->capacity : 1);
}

__unsafe static npdf_value *__bidi_indexable npdf_array_items(npdf_value *v) {
  return NPDF_VIEW(npdf_value *, v->array.items,
                                       v->array.capacity ? v->array.capacity : 1);
}

__unsafe static npdf_content_element *__bidi_indexable npdf_ctok_elements(
    npdf_content_token *t) {
  return NPDF_VIEW(npdf_content_element *, t->elements,
                                       t->elem_cap ? t->elem_cap : 1);
}

__unsafe static npdf_text_glyph *__bidi_indexable npdf_glyphs(
    npdf_text_page_data *d) {
  return NPDF_VIEW(npdf_text_glyph *, d->glyphs,
                                       d->capacity ? d->capacity : 1);
}
__unsafe static npdf_rule *__bidi_indexable npdf_rules_view(npdf_rule *p,
                                                            size_t n) {
  return NPDF_VIEW(npdf_rule *, p, n ? n : 1);
}

__unsafe static npdf_rule *__bidi_indexable npdf_rules(npdf_text_page_data *d) {
  return NPDF_VIEW(npdf_rule *, d->rules,
                                       d->rule_capacity ? d->rule_capacity : 1);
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
    uint32_t code = 0;
    char scratch[64];
    const char* _Nullable _Unchecked text = NULL;
    int unmapped = 0;
    size_t text_len = 0;
    size_t consumed = npdf_font_decode(c->gs.font, s + i, n - i, &code, &text,
                                       scratch, &unmapped, &text_len);
    if (!consumed) return 0;
    i += consumed;
    const int space = consumed == 1 && s[i - 1] == 32;
    double width = npdf_font_width(c->gs.font, code) / 1000 * c->gs.size;
    double advance = (width + c->gs.spacing +
                      (space ? c->gs.word : 0)) *
                     c->gs.hscale;
    double down_x = 0, down_y = 0; /* from the pen to the origin of a glyph in a column */
    if (c->gs.font->vertical) {
      double vx, vy, w1;
      npdf_font_vertical_metrics(c->gs.font, code, &vx, &vy, &w1);
      down_x = -vx / 1000 * c->gs.size * c->gs.hscale;
      down_y = -vy / 1000 * c->gs.size;
      advance = w1 / 1000 * c->gs.size + c->gs.spacing +
                (space ? c->gs.word : 0);
    }
    if (c->hidden_from) {
      shift_text(c, advance);
      continue;
    }
    if (c->out->count >= 4000000 ||
        !(c->out->glyphs = (npdf_text_glyph *)grow(
              c->out->glyphs, &c->out->capacity, c->out->count,
              sizeof(npdf_text_glyph))))
      return 0;
    npdf_text_glyph* g = &npdf_glyphs(c->out)[c->out->count];
    npdf_memset_bytes(g, 0, sizeof(*g));
    size_t z = text_len;
    g->text = malloc(z + 1);
    if (!g->text) return 0;
    npdf_memcpy_bytes(NPDF_VIEW(char *, g->text, z + 1),
                      NPDF_VIEW(const char *, text, z + 1), z + 1);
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
    g->unmapped = unmapped;
    g->advance_x = advance * (g->vertical ? m[2] : m[0]);
    g->advance_y = advance * (g->vertical ? m[3] : m[1]);
    c->out->unmapped += (uint32_t)unmapped;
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
  if (c->out->rule_count >= 1000000 ||
      !(c->out->rules = (npdf_rule *)grow(
            c->out->rules, &c->out->rule_capacity, c->out->rule_count,
            sizeof(npdf_rule))))
    return 0;
  npdf_rules(c->out)[c->out->rule_count++] = (npdf_rule){x0, y0, x1, y1};
  return 1;
}
__unsafe static void end_marked(text_context* c) {
  if (!c->marked_count) return;
  if (c->hidden_from == c->marked_count) c->hidden_from = 0;
  size_t index = --c->marked_count, first = c->marked[index].first;
  char* text = c->marked[index].text;
  if (text && first < c->out->count) {
    npdf_text_glyph* g = &npdf_glyphs(c->out)[first];
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (size_t i = first; i < c->out->count; i++) {
      for (int k = 0; k < 4; k++) {
        double x = npdf_glyphs(c->out)[i].quad[k * 2],
               y = npdf_glyphs(c->out)[i].quad[k * 2 + 1];
        x0 = fmin(x0, x);
        y0 = fmin(y0, y);
        x1 = fmax(x1, x);
        y1 = fmax(y1, y);
      }
      free(npdf_glyphs(c->out)[i].text);
    }
    const npdf_text_glyph* end = &npdf_glyphs(c->out)[c->out->count - 1];
    const double end_x = end->x + end->advance_x, end_y = end->y + end->advance_y;
    g->advance_x = end_x - g->x;
    g->advance_y = end_y - g->y;
    g->text = text;
    text = NULL;
    double q[8] = {x0, y0, x1, y0, x1, y1, x0, y1};
    npdf_memcpy_bytes(g->quad, q, sizeof(q));
    c->out->count = first + 1;
  }
  free(text);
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
      NPDF_VIEW(const uint8_t *, data, size ? size : 1);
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
  npdf_rule* path = NULL;
  size_t path_count = 0, path_cap = 0;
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
      const uint8_t *__bidi_indexable dict_view = NPDF_VIEW(
          const uint8_t *, t.dict_data, t.dict_size ? t.dict_size : 1);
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
          char *__null_terminated actual = NULL;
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
                NPDF_VIEW(const uint8_t *, v->str.data,
                          v->str.size ? v->str.size : 1),
                v->str.size);
          c->marked[c->marked_count].first = c->out->count;
          {
            char *__single _Nullable _Unchecked _ta = NULL;
            __unsafe {
              _ta = actual ? __unsafe_forge_single(char *, actual) : NULL;
            }
            c->marked[c->marked_count++].text = _ta;
          }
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
          if (!(path = (npdf_rule *)grow(path, &path_cap, path_count, sizeof(npdf_rule))))
            ok = 0;
          else
            npdf_rules_view(path, path_cap)[path_count++] =
                (npdf_rule){px, py, x, y};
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
          if (!(path = (npdf_rule *)grow(path, &path_cap, path_count, sizeof(npdf_rule)))) {
            ok = 0;
            break;
          }
          npdf_rules_view(path, path_cap)[path_count++] =
              (npdf_rule){x0, y0, x1, y1};
        }
      } else if (OP("S") || OP("s") || OP("B") || OP("B*") || OP("b") ||
                 OP("b*") || OP("f") || OP("f*") || OP("F")) {
        if (OP("f") || OP("f*") || OP("F")) {
          double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
          npdf_rule *__bidi_indexable pv = npdf_rules_view(path, path_cap);
          for (size_t j = 0; j < path_count; j++) {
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
          npdf_rule *__bidi_indexable pv2 = npdf_rules_view(path, path_cap);
          for (size_t j = 0; j < path_count && ok; j++)
            ok = add_rule(c, pv2[j].x0, pv2[j].y0, pv2[j].x1, pv2[j].y1);
        }
        path_count = 0;
        have_path = 0;
      } else if (OP("n")) {
        path_count = 0;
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
  free(path);
  free(c->lost_fonts);
  c->lost_fonts = outer_lost;
  c->content = outer;
  c->content_size = outer_size;
  npdf_content_token_destroy(&pending);
  npdf_value_destroy(&props);
  return ok;
}
__unsafe void npdf_text_page_data_destroy(npdf_text_page_data* d) {
  if (!d) return;
  for (size_t i = 0; i < d->count; i++) free(npdf_glyphs(d)[i].text);
  free(d->glyphs);
  free(d->rules);
  npdf_memset_bytes(d, 0, sizeof(*d));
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
  *out = NULL;
  *len = 0;
  npdf_text_page_data d;
  if (!npdf_text_collect(doc, page, &d)) return 0;
  npdf_buffer b = {0};
  for (size_t i = 0; i < d.count; i++) {
    npdf_text_glyph* g = &npdf_glyphs(&d)[i];
    if (i) {
      npdf_text_glyph* p = &npdf_glyphs(&d)[i - 1];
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
__unsafe int npdf_document_extract_page_text(npdf_document* doc, uint32_t index,
                                    char *_Owned _Nullable *out, size_t* len) {
  if (!out || !len) return 0;
  *out = NULL;
  *len = 0;
  npdf_value p;
  npdf_value_init(&p);
  if (!npdf_document_get_page(doc, index, &p)) return 0;
  int ok = npdf_page_extract_text(doc, &p, out, len);
  npdf_value_destroy(&p);
  return ok;
}
__unsafe void npdf_text_run_destroy(npdf_text_run* r) {
  if (r) {
    free(r->text);
    npdf_memset_bytes(r, 0, sizeof(*r));
  }
}
__unsafe int npdf_page_extract_text_runs(npdf_document* doc, const npdf_value* page,
                                npdf_text_run* _Owned _Nullable *out, uint32_t* count) {
  if (!out || !count) return 0;
  *out = NULL;
  *count = 0;
  npdf_text_page_data d;
  if (!npdf_text_collect(doc, page, &d)) return 0;
  npdf_text_run* r = calloc(d.count ? d.count : 1, sizeof(*r));
  if (!r) {
    npdf_text_page_data_destroy(&d);
    return 0;
  }
  for (size_t i = 0; i < d.count; i++) {
    r[i].text = npdf_glyphs(&d)[i].text;
    npdf_glyphs(&d)[i].text = NULL;
    r[i].x = npdf_glyphs(&d)[i].x;
    r[i].y = npdf_glyphs(&d)[i].y;
    r[i].size = npdf_glyphs(&d)[i].size;
    r[i].writing_mode = npdf_glyphs(&d)[i].vertical ? NPDF_TEXT_WRITING_VERTICAL
                                             : NPDF_TEXT_WRITING_HORIZONTAL;
  }
  *count = (uint32_t)d.count;
  *out = r;
  npdf_text_page_data_destroy(&d);
  return 1;
}
