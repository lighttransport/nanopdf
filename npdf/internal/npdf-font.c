/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-font.h"
#include "npdf-fallback-font.h"
#include "npdf-std-widths.h"
#include "npdf-encodings.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "npdf-content.h"
#include "npdf-glyphnames.h"
static npdf_content_element *_Nullable __bidi_indexable npdf_ctok_elements(
    npdf_content_token *t) {
  return t->elements;
}

static uint8_t *_Nullable __bidi_indexable npdf_ctok_str(npdf_content_token *t) {
  return t->str;
}

static npdf_value *_Nullable __bidi_indexable npdf_array_items(npdf_value *v) {
  return v->array.items;
}

static int npdf_tag_eq(const char *_Nullable opv, size_t len,
                              const char *__null_terminated lit, size_t litlen) {
  if (!opv || len != litlen) return 0;
  const char *__bidi_indexable op = __null_terminated_to_indexable(opv);
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t i = 0; i < len; ++i) {
    if (op[i] != (unsigned char)l[i]) return 0;
  }
  return 1;
}

/* Token operator/name text lives in _Unchecked storage; compare via helpers. */
static int npdf_tok_op_eq(const npdf_content_token *t,
                          const char *__null_terminated lit,
                          size_t litlen) {
  return npdf_tag_eq(t->op, (size_t)t->op_len, lit, litlen);
}

static int npdf_tok_name_eq(const npdf_content_token *t,
                            const char *__null_terminated lit) {
  return t->name && strcmp(t->name, lit) == 0;
}

static npdf_unicode_entry *_Nullable __bidi_indexable npdf_font_map(const npdf_font *f) {
  return f->map;
}

static uint32_t be(const uint8_t* __counted_by(n) s, size_t n) {
  uint32_t v = 0;
  for (size_t i = 0; i < n; i++) v = (v << 8) | s[i];
  return v;
}
__unsafe static int add_map(npdf_font* f, uint32_t code, unsigned len, const uint8_t* __counted_by(n) s,
                   size_t n) {
  if (f->map_count >= 1048576) return 0;
  if (f->map_count == f->map_cap) {
    size_t cap = f->map_cap ? f->map_cap * 2 : 64;
    npdf_unicode_entry *tmp = (npdf_unicode_entry *)calloc(cap, sizeof(npdf_unicode_entry));
    if (!tmp) return 0;
    npdf_unicode_entry *_Nullable __bidi_indexable old = npdf_font_map(f);
    if (old && f->map_count > 0) {
      for (size_t i = 0; i < f->map_count; ++i) {
        tmp[i].code = old[i].code;
        tmp[i].len = old[i].len;
        tmp[i].text = _Take(old[i].text);
      }
    }
    free(_Take(f->map));
    f->map_cap = cap;
    f->map = tmp;
  }
  char* text = npdf_utf16(s, n, 0);
  if (!text) return 0;
  npdf_unicode_entry *_Nullable __bidi_indexable mp = npdf_font_map(f);
  if (!mp || f->map_count >= f->map_cap) {
    free(text);
    return 0;
  }
  {
    npdf_unicode_entry *slot = &mp[f->map_count++];
    slot->code = code;
    slot->len = len;
    slot->text = _Take(text);
  }
  return 1;
}
static int map_cmp_values(unsigned len_a, uint32_t code_a,
                          unsigned len_b, uint32_t code_b) {
  if (len_a != len_b) return len_a < len_b ? -1 : 1;
  return code_a < code_b ? -1 : code_a > code_b;
}
static void map_sort(npdf_unicode_entry *__bidi_indexable map, size_t n) {
  for (size_t i = 1; i < n; i++) {
    size_t j = i;
    while (j > 0) {
      if (map_cmp_values(map[j - 1].len, map[j - 1].code,
                         map[j].len, map[j].code) <= 0)
        break;
      uint32_t tc = map[j].code;
      unsigned tl = map[j].len;
      char *_Nullable _Owned __null_terminated tt = _Take(map[j].text);
      map[j].code = map[j - 1].code;
      map[j].len = map[j - 1].len;
      map[j].text = _Take(map[j - 1].text);
      map[j - 1].code = tc;
      map[j - 1].len = tl;
      map[j - 1].text = _Take(tt);
      j--;
    }
  }
}
static size_t map_find_index(const npdf_font *f, uint32_t code, unsigned len) {
  const npdf_unicode_entry *_Nullable __bidi_indexable map = f->map;
  if (!map) return SIZE_MAX;
  size_t lo = 0, hi = f->map_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int cmp = map_cmp_values(len, code, map[mid].len, map[mid].code);
    if (cmp == 0) return mid;
    if (cmp < 0) hi = mid;
    else lo = mid + 1;
  }
  return SIZE_MAX;
}
static int cmap(npdf_font* f, const uint8_t* __counted_by(size) data, size_t size) {
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  int mode = 0, ok = 1;
  npdf_content_token a = {0}, b = {0}, c = {0};
  while (npdf_content_next(&p, &a) && a.kind != NPDF_CTOK_EOF) {
    if (a.kind == NPDF_CTOK_OPERATOR) {
      if (a.op_len == 11 && npdf_tag_eq(a.op, 11, "beginbfchar", 11))
        mode = 1;
      else if (a.op_len == 12 && npdf_tag_eq(a.op, 12, "beginbfrange", 12))
        mode = 2;
      else if (a.op_len == 19 && npdf_tag_eq(a.op, 19, "begincodespacerange", 19))
        mode = 3;
      else
        mode = 0;
    } else if (a.kind == NPDF_CTOK_NAME && a.name && !strcmp(a.name, "WMode")) {
      if (npdf_content_next(&p, &b) && b.kind == NPDF_CTOK_NUMBER)
        f->vertical = b.number == 1;
      npdf_content_token_destroy(&b);
    } else if (mode && a.kind == NPDF_CTOK_STRING && a.str_len > 0 &&
               a.str_len <= 4) {
      if (!npdf_content_next(&p, &b) || b.kind != NPDF_CTOK_STRING) {
        ok = 0;
        break;
      }
      const uint8_t *_Nullable __bidi_indexable asv = npdf_ctok_str(&a);
      const uint8_t *_Nullable __bidi_indexable bsv = npdf_ctok_str(&b);
      if (!asv || !bsv) {
        ok = 0;
        break;
      }
      uint32_t lo = be(asv, a.str_len), hi = be(bsv, b.str_len);
      if (mode == 1)
        ok = add_map(f, lo, (unsigned)a.str_len, bsv, b.str_len);
      else if (mode == 3) {
        if (b.str_len == a.str_len && f->space_count < 64)
          f->spaces[f->space_count++] =
              (npdf_codespace){lo, hi, (unsigned)a.str_len};
      } else {
        if (!npdf_content_next(&p, &c)) {
          ok = 0;
          break;
        }
        if (b.str_len == a.str_len && hi >= lo && (uint64_t)hi - lo < 65536) {
          if (c.kind == NPDF_CTOK_ARRAY) {
            npdf_content_element *_Nullable __bidi_indexable elems = npdf_ctok_elements(&c);
            if (!elems) {
              ok = 0;
              break;
            }
            for (uint64_t code = lo; code <= hi && code - lo < c.elem_count;
                 code++) {
              npdf_content_element* e = &elems[code - lo];
              const uint8_t *_Nullable __bidi_indexable ev = e->str;
              if (e->kind == NPDF_CTOK_STRING && ev &&
                  !add_map(f, (uint32_t)code, (unsigned)a.str_len, ev,
                           e->str_len)) {
                ok = 0;
                break;
              }
            }
          } else if (c.kind == NPDF_CTOK_STRING && c.str_len) {
            uint8_t *_Nullable __bidi_indexable csv = npdf_ctok_str(&c);
            for (uint64_t code = lo; csv && code <= hi; code++) {
              if (!add_map(f, (uint32_t)code, (unsigned)a.str_len, csv,
                           c.str_len)) {
                ok = 0;
                break;
              }
              for (size_t j = c.str_len; j > 0; j--) {
                if (++csv[j - 1]) break;
              }
            }
          }
        }
      }
      npdf_content_token_destroy(&b);
      npdf_content_token_destroy(&c);
      if (!ok) break;
    }
    npdf_content_token_destroy(&a);
  }
  npdf_content_token_destroy(&a);
  npdf_content_token_destroy(&b);
  npdf_content_token_destroy(&c);
  npdf_unicode_entry *_Nullable __bidi_indexable sorted = npdf_font_map(f);
  if (f->map_count && sorted) map_sort(sorted, f->map_count);
  return ok;
}
static uint32_t glyph_unicode(const char* name) {
  char base[128];
  size_t length = strcspn(name, ".");
  if (length >= sizeof(base)) return 0xfffd;
  npdf_memcpy_bytes(base, __null_terminated_to_indexable(name), length);
  base[length] = 0;
  for (size_t i = 0;
       i < sizeof(npdf_glyph_name_table) / sizeof(*npdf_glyph_name_table); i++)
    if (!strcmp(base, npdf_glyph_name_table[i].name))
      return npdf_glyph_name_table[i].unicode;
  static const struct {
    const char* _Static name;
    uint32_t cp;
  } aliases[] = {{"parenleftbig", 0x28},      {"parenrightbig", 0x29},
                 {"parenleftBig", 0x28},      {"parenrightBig", 0x29},
                 {"parenleftbigg", 0x28},     {"parenrightbigg", 0x29},
                 {"parenleftBigg", 0x28},     {"parenrightBigg", 0x29},
                 {"bardblex", 0x2225},        {"summationtext", 0x2211},
                 {"summationdisplay", 0x2211}};
  for (size_t i = 0; i < sizeof(aliases) / sizeof(*aliases); i++)
    if (!strcmp(base, aliases[i].name)) return aliases[i].cp;
  const char* hex = NULL;
  if (!strncmp(base, "uni", 3) && length == 7)
    hex = base + 3;
  else if (base[0] == 'u' && length >= 5 && length <= 7)
    hex = base + 1;
  if (hex) {
    uint32_t cp = 0;
    for (const char* p = hex; *p; p++) {
      unsigned digit = *p >= '0' && *p <= '9'   ? (unsigned)(*p - '0')
                       : *p >= 'a' && *p <= 'f' ? (unsigned)(*p - 'a' + 10)
                       : *p >= 'A' && *p <= 'F' ? (unsigned)(*p - 'A' + 10)
                                                : 16;
      if (digit > 15) return 0xfffd;
      cp = cp * 16 + digit;
    }
    if (cp && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff)) return cp;
  }
  return 0xfffd;
}
/* Read only the cleartext Type 1 Encoding declaration. Never execute PostScript
 * or pull the rasterizer/charstring interpreter into the extraction profile. */
static void builtin_type1_encoding(npdf_document* doc,
                                   const npdf_value* descriptor, npdf_font* f) {
  npdf_value program;
  npdf_value_init(&program);
  const npdf_value *font_file = npdf_value_dict_get_const(descriptor, "FontFile");
  if (!font_file || !npdf_resolve_copy(doc, font_file, &program) ||
      program.kind != NPDF_VALUE_STREAM) {
    npdf_value_destroy(&program);
    return;
  }
  npdf_decoded_stream d;
  npdf_document_decode_stream(
      doc, &program, program.object_number, program.generation, &d);
  if (d.success && d.data != NULL) {
    size_t size = d.size;
    const npdf_value *program_dict = npdf_value_stream_dict(&program);
    double clear = program_dict ? npdf_dict_number(program_dict, "Length1", 0) : 0;
    if (clear > 0 && clear < (double)size) size = (size_t)clear;
    if (size > 1024 * 1024) size = 1024 * 1024;
    npdf_parser parser;
    npdf_parser_init(&parser, d.data, size);
    npdf_content_token t = {0};
    int encoding = 0, state = 0, code = -1;
    uint32_t cp = 0xfffd;
    while (npdf_content_next(&parser, &t) && t.kind != NPDF_CTOK_EOF) {
      if (t.kind == NPDF_CTOK_OPERATOR && t.op_len == 5 &&
          npdf_tok_op_eq(&t, "eexec", 5))
        break;
      if (t.kind == NPDF_CTOK_NAME && npdf_tok_name_eq(&t, "Encoding")) {
        encoding = 1;
        state = 0;
      } else if (encoding) {
        if (t.kind == NPDF_CTOK_OPERATOR &&
            ((t.op_len == 3 && npdf_tok_op_eq(&t, "def", 3)) ||
             (t.op_len == 8 && npdf_tok_op_eq(&t, "readonly", 8))))
          break;
        if (t.kind == NPDF_CTOK_OPERATOR && t.op_len == 3 &&
            npdf_tok_op_eq(&t, "dup", 3))
          state = 1;
        else if (state == 1 && t.kind == NPDF_CTOK_NUMBER && t.is_integer &&
                 t.integer >= 0 && t.integer < 256) {
          code = (int)t.integer;
          state = 2;
        } else if (state == 2 && t.kind == NPDF_CTOK_NAME) {
          const char *_Nullable __null_terminated nm = t.name;
          cp = nm ? glyph_unicode(nm) : 0xfffd;
          state = 3;
        } else if (state == 3 && t.kind == NPDF_CTOK_OPERATOR &&
                   t.op_len == 3 && npdf_tok_op_eq(&t, "put", 3)) {
          f->encoding[code] = cp;
          f->encoding_known[code] = cp != 0xfffd;
          state = 0;
        } else
          state = 0;
      }
      npdf_content_token_destroy(&t);
    }
    npdf_content_token_destroy(&t);
  }
  npdf_decoded_stream_destroy(&d);
  npdf_value_destroy(&program);
}
__unsafe void npdf_font_destroy(npdf_font *_Empties f) {
  {
    npdf_unicode_entry *_Nullable __bidi_indexable mp = npdf_font_map(f);
    if (mp)
      for (size_t i = 0; i < f->map_count; i++) free(mp[i].text);
  }
  free(_Take(f->map));
  f->map_cap = 0;
  f->map = NULL;
  npdf_cmap_destroy(&f->cmap);
  free(_Take(f->characters.data));
  f->characters.size = 0;
  f->characters.data = NULL;
  npdf_value_destroy(&f->dictionary);
  npdf_value_destroy(&f->widths);
  npdf_value_destroy(&f->vertical_widths);
  npdf_memset_bytes(f, 0, sizeof(*f));
}
/* Base encoding of a simple font: `name` is /Encoding or its /BaseEncoding. */
static void base_encoding(npdf_font* f, const char *_Nullable __null_terminated name,
                          int embedded) {
  const npdf_value* bf = npdf_value_dict_get_const(&f->dictionary, "BaseFont");
  const npdf_value* sub = npdf_value_dict_get_const(&f->dictionary, "Subtype");
  const uint16_t *_Nullable __bidi_indexable own = NULL;
  const char *_Nullable __null_terminated base = NULL;
  const char *_Nullable __null_terminated kind = NULL;
  if (bf && bf->kind == NPDF_VALUE_NAME) base = npdf_value_name(bf);
  if (sub && sub->kind == NPDF_VALUE_NAME) kind = npdf_value_name(sub);
  if (base) {
    const char *__bidi_indexable bi = __null_terminated_to_indexable(base);
    size_t len = strlen(base), i = 0;
    while (i < len && bi[i] != '+') ++i;
    i = i < len ? i + 1 : 0; /* after the tag of a subset, if it has one */
    size_t rem = len - i;
    char suffix[64] = {0};
    if (rem < sizeof(suffix)) {
      for (size_t k = 0; k < rem; ++k) suffix[k] = bi[i + k];
    }
    if (!strcmp(suffix, "Symbol") || !strcmp(suffix, "SymbolMT"))
      own = npdf_enc_symbol;
    else if (!strcmp(suffix, "ZapfDingbats"))
      own = npdf_enc_zapf_dingbats;
  }
  if (own) { /* these fonts keep their built-in encoding */
    for (int i = 32; i < 256; i++) {
      uint16_t u = own[i - 32];
      f->encoding[i] = u ? u : 0xfffd;
    }
    return;
  }
  int type1 = kind && !strcmp(kind, "Type1");
  if (name && !strcmp(name, "MacRomanEncoding")) {
    for (int i = 128; i < 256; i++)
      f->encoding[i] = npdf_enc_mac_roman_high[i - 128];
  } else if ((name && !strcmp(name, "StandardEncoding")) ||
             (!name && type1 && !embedded)) {
    f->encoding[0x27] = 0x2019;
    f->encoding[0x60] = 0x2018;
    for (int i = 128; i < 256; i++) {
      uint16_t u = npdf_enc_standard_high[i - 128];
      f->encoding[i] = u ? u : 0xfffd;
    }
  }
}

/* The widths of a font that the reader has to know, as far as a substitute has them. */
static void standard_widths(npdf_font* f, const npdf_value* descriptor) {
  const npdf_value* base = npdf_value_dict_get_const(&f->dictionary, "BaseFont");
  int face = NPDF_FACE_SANS;
  const char *_Nullable __null_terminated base_name =
      base && base->kind == NPDF_VALUE_NAME ? base->name : NULL;
  const char *__null_terminated name = base_name ? base_name : "";
  face = npdf_fallback_font_match(name, (uint32_t)npdf_dict_number(descriptor, "Flags", 0),
                                  (int)npdf_dict_number(descriptor, "FontWeight", 0), 0);
  if (face >= NPDF_FACE_MONO && face < NPDF_FACE_SYMBOL) {
    for (int i = 0; i < 256; ++i) f->simple_widths[i] = 600;
    return;
  }
  if (face == NPDF_FACE_SYMBOL || face == NPDF_FACE_DINGBATS) {
    for (int i = 0; i < 256; ++i) {
      const int width = kSymbolWidths[face - NPDF_FACE_SYMBOL][i];
      if (width) f->simple_widths[i] = width;
    }
    return;
  }
  if (face >= NPDF_FACE_SYMBOL) return;
  /* The columns of the table: slanted sans is as wide as upright. */
  const int column = 1 + (face >= NPDF_FACE_SERIF ? 2 + (face - NPDF_FACE_SERIF) : face % 2);
  const size_t count = sizeof(kStdWidths) / sizeof(kStdWidths[0]);
  for (int i = 0; i < 256; ++i) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
      const size_t mid = (lo + hi) / 2;
      if (kStdWidths[mid][0] < f->encoding[i])
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo < count && kStdWidths[lo][0] == f->encoding[i])
      f->simple_widths[i] = kStdWidths[lo][column];
  }
}
/* The collection that a CIDFont takes its glyph numbers from, or 0. */
static int collection_of(npdf_document* doc, const npdf_value* cid) {
  npdf_value info, ordering;
  npdf_value_init(&info);
  npdf_value_init(&ordering);
  int which = 0;
  const npdf_value *_Nullable csi = npdf_value_dict_get_const(cid, "CIDSystemInfo");
  if (csi && npdf_resolve_copy(doc, csi, &info)) {
    const npdf_value *_Nullable ord = npdf_value_dict_get_const(&info, "Ordering");
    if (ord && npdf_resolve_copy(doc, ord, &ordering) &&
        ordering.kind == NPDF_VALUE_STRING) {
      const size_t n = npdf_value_string_size(&ordering);
      which = npdf_collection_find(npdf_bytes_view(npdf_value_string_data(&ordering), n), n);
    }
  }
  npdf_value_destroy(&ordering);
  npdf_value_destroy(&info);
  return which;
}
/* Read an encoding that is a stream, and what it is based on, into f->cmap. */
static void embedded_cmap(npdf_document* doc, const npdf_value* stream, npdf_font* f,
                          int depth) {
  (void)depth;
  npdf_value chain[4];
  int count = 0;
  for (int i = 0; i < 4; ++i) npdf_value_init(&chain[i]);
  if (!stream || stream->kind != NPDF_VALUE_STREAM ||
      !npdf_value_copy(&chain[0], stream))
    return;
  count = 1;
  for (int i = 0; i < 4 && i < count; ++i) {
    const npdf_value* dict = npdf_value_stream_dict_const(&chain[i]);
    if (!dict) continue;
    const npdf_value* use = npdf_value_dict_get_const(dict, "UseCMap");
    if (!use) break;
    npdf_value base;
    npdf_value_init(&base);
    if (!npdf_resolve_copy(doc, use, &base)) {
      npdf_value_destroy(&base);
      break;
    }
    if (base.kind == NPDF_VALUE_NAME) {
      const char *_Nullable __null_terminated name = npdf_value_name(&base);
      if (name) npdf_cmap_predefined(name, &f->cmap);
      npdf_value_destroy(&base);
      break;
    }
    if (base.kind == NPDF_VALUE_STREAM && count < 4) {
      npdf_value_move(&chain[count++], &base);
      continue;
    }
    npdf_value_destroy(&base);
    break;
  }
  for (int i = count - 1; i >= 0; --i) {
    npdf_value *s = &chain[i];
    npdf_decoded_stream d;
    npdf_document_decode_stream(doc, s, s->object_number, s->generation, &d);
    if (d.success && d.data) npdf_cmap_parse(d.data, d.size, &f->cmap);
    npdf_decoded_stream_destroy(&d);
    const npdf_value* dict = npdf_value_stream_dict_const(s);
    if (dict) {
      const double mode = npdf_dict_number(dict, "WMode", -1);
      if (mode >= 0) f->cmap.vertical = mode == 1;
    }
  }
  for (int i = 0; i < count; ++i) npdf_value_destroy(&chain[i]);
  f->vertical = f->cmap.vertical;
  f->has_cmap = f->cmap.layer_count > 0 || (f->cmap.identity && f->cmap.space_count > 0);
}
__unsafe int npdf_font_load(npdf_document* doc, const npdf_value* resources,
                   const char* name, npdf_font* f) {
  npdf_memset_bytes(f, 0, sizeof(*f));
  f->default_width = 500;
  f->vertical_y = 880;
  f->vertical_advance = -1000;
  f->ascent = 800;
  f->descent = -200;
  static const uint16_t win[32] = {
      0x20ac, 0xfffd, 0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021,
      0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0xfffd, 0x17d,  0xfffd,
      0xfffd, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
      0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0xfffd, 0x17e,  0x178};
  for (int i = 0; i < 256; i++) {
    f->encoding[i] = (uint32_t)i;
    f->simple_widths[i] = 500;
  }
  f->simple_widths[32] = 250;
  npdf_value fonts, enc, desc, cid, children, tu;
  npdf_value_init(&fonts);
  npdf_value_init(&enc);
  npdf_value_init(&desc);
  npdf_value_init(&cid);
  npdf_value_init(&children);
  npdf_value_init(&tu);
  int ok = 1;
  if (!npdf_resolve_copy(doc, npdf_value_dict_get_const(resources, "Font"),
                         &fonts) ||
      !npdf_resolve_copy(doc, npdf_value_dict_get_const(&fonts, name),
                         &f->dictionary))
    goto done;
  f->object_number = f->dictionary.object_number;
  f->generation = f->dictionary.generation;
  const npdf_value* sub = npdf_value_dict_get_const(&f->dictionary, "Subtype");
  f->composite =
      sub && sub->kind == NPDF_VALUE_NAME && !strcmp(sub->name, "Type0");
  const npdf_value* metrics = &f->dictionary;
  if (f->composite) {
    f->default_width = 1000;
    npdf_resolve_copy(
        doc, npdf_value_dict_get_const(metrics, "DescendantFonts"), &children);
    if (children.kind == NPDF_VALUE_ARRAY && children.array.count &&
        npdf_resolve_copy(doc, &npdf_array_items((npdf_value *)&children)[0], &cid))
      metrics = &cid;
    f->no_metrics = cid.kind != NPDF_VALUE_DICT;
    f->default_width = npdf_dict_number(metrics, "DW", 1000);
    npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "W"), &f->widths);
    npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "W2"), &f->vertical_widths);
    npdf_value dw2;
    npdf_value_init(&dw2);
    npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "DW2"), &dw2);
    if (dw2.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&dw2) >= 2) {
      f->vertical_y = npdf_value_as_real(npdf_value_array_get_const(&dw2, 0));
      f->vertical_advance = npdf_value_as_real(npdf_value_array_get_const(&dw2, 1));
    }
    npdf_value_destroy(&dw2);
  } else {
    npdf_value w;
    npdf_value_init(&w);
    npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "Widths"), &w);
    /* Type 3 widths are in the font's own glyph space (9.6.5): convert them to
     * thousandths of text space like all others. */
    double unit = 1.0;
    int type3 = sub && sub->kind == NPDF_VALUE_NAME && !strcmp(sub->name, "Type3");
    if (type3) {
      npdf_value m;
      npdf_value_init(&m);
      npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "FontMatrix"), &m);
      const npdf_value* xx =
          m.kind == NPDF_VALUE_ARRAY ? npdf_value_array_get_const(&m, 0) : NULL;
      if (xx && xx->kind == NPDF_VALUE_NUMBER)
        unit = npdf_value_as_real(xx) * 1000.0;
      if (!isfinite(unit)) unit = 1.0;
      npdf_value_destroy(&m);
      for (int i = 0; i < 256; i++) f->simple_widths[i] = 0;
    }
    double first_value = npdf_dict_number(metrics, "FirstChar", 0);
    int first = first_value >= 0 && first_value <= 255 ? (int)first_value : 0;
    if (w.kind == NPDF_VALUE_ARRAY) {
      f->has_widths = 1;
      for (size_t i = 0; i < w.array.count && i < 256; i++) {
        int code = first + (int)i;
        if (code >= 0 && code < 256)
          f->simple_widths[code] = npdf_value_as_real(&npdf_array_items((npdf_value *)&w)[i]) * unit;
      }
    }
    npdf_value_destroy(&w);
  }
  npdf_resolve_copy(doc, npdf_value_dict_get_const(metrics, "FontDescriptor"),
                    &desc);
  f->ascent = npdf_dict_number(&desc, "Ascent", 800);
  f->descent = npdf_dict_number(&desc, "Descent", -200);
  if (!f->composite)
    f->default_width = npdf_dict_number(&desc, "MissingWidth", 500);
  npdf_resolve_copy(doc, npdf_value_dict_get_const(&f->dictionary, "Encoding"),
                    &enc);
  const char *__null_terminated encoding = enc.kind == NPDF_VALUE_NAME ? enc.name : NULL;
  if (enc.kind == NPDF_VALUE_DICT) {
    const npdf_value* base = npdf_value_dict_get_const(&enc, "BaseEncoding");
    if (base && base->kind == NPDF_VALUE_NAME) encoding = base->name;
  }
  if (!encoding || !strcmp(encoding, "WinAnsiEncoding")) {
    for (int i = 0; i < 32; i++) f->encoding[i + 128] = win[i];
  }
  if (encoding) {
    size_t n = strlen(encoding);
    const char *__bidi_indexable ev = __null_terminated_to_indexable(encoding);
    f->vertical = n >= 2 && ev[n - 2] == '-' && ev[n - 1] == 'V';
    f->code_is_unicode = f->composite && !strncmp(encoding, "Uni", 3) &&
                         (strstr(encoding, "UCS2") || strstr(encoding, "UTF16"));
    if (f->composite && strncmp(encoding, "Identity", 8))
      f->has_cmap = npdf_cmap_predefined(encoding, &f->cmap);
  }
  if (f->composite && enc.kind == NPDF_VALUE_STREAM) embedded_cmap(doc, &enc, f, 0);
  if (f->composite)
    npdf_collection_load(f->cmap.collection ? f->cmap.collection : collection_of(doc, &cid),
                         &f->characters);
  if (!f->composite)
    base_encoding(f, encoding,
                  npdf_value_dict_get_const(&desc, "FontFile") ||
                      npdf_value_dict_get_const(&desc, "FontFile2") ||
                      npdf_value_dict_get_const(&desc, "FontFile3"));
  if (!f->composite &&
      (enc.kind == NPDF_VALUE_NULL || enc.kind == NPDF_VALUE_UNDEFINED))
    builtin_type1_encoding(doc, &desc, f);
  if (enc.kind == NPDF_VALUE_DICT) {
    const npdf_value* d = npdf_value_dict_get_const(&enc, "Differences");
    int code = -1;
    if (d && d->kind == NPDF_VALUE_ARRAY)
      for (size_t i = 0; i < d->array.count; i++) {
        const npdf_value* v = &npdf_array_items((npdf_value *)d)[i];
        if (v->kind == NPDF_VALUE_NUMBER) {
          int64_t value = npdf_value_as_integer(v);
          code = value >= 0 && value <= 255 ? (int)value : -1;
        } else if (v->kind == NPDF_VALUE_NAME && code >= 0 && code < 256) {
          f->encoding[code] = glyph_unicode(v->name);
          f->encoding_known[code] = f->encoding[code] != 0xfffd;
          code++;
        }
      }
  }
  const int type3_font = sub && sub->kind == NPDF_VALUE_NAME && !strcmp(sub->name, "Type3");
  if (!f->composite && !f->has_widths && !type3_font &&
      f->dictionary.kind == NPDF_VALUE_DICT &&
      !npdf_value_dict_get_const(&desc, "FontFile") &&
      !npdf_value_dict_get_const(&desc, "FontFile2") &&
      !npdf_value_dict_get_const(&desc, "FontFile3"))
    standard_widths(f, &desc);
  if (npdf_resolve_copy(
          doc, npdf_value_dict_get_const(&f->dictionary, "ToUnicode"), &tu) &&
      tu.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d;
    npdf_document_decode_stream(doc, &tu, tu.object_number, tu.generation, &d);
    if (d.success) ok = cmap(f, d.data, d.size);
    npdf_decoded_stream_destroy(&d);
  }
done:
  npdf_value_destroy(&fonts);
  npdf_value_destroy(&enc);
  npdf_value_destroy(&desc);
  npdf_value_destroy(&cid);
  npdf_value_destroy(&children);
  npdf_value_destroy(&tu);
  if (!ok) npdf_font_destroy(f);
  return ok;
}
__unsafe npdf_decoded_char npdf_font_decode_view(const npdf_font* f,
                                                 const uint8_t* __counted_by(n) s, size_t n,
                                                 char scratch[64]) {
  npdf_decoded_char out = {0, 0, 0, NULL, 0};
  if (!n) return out;
  unsigned len = f->composite && n >= 2 ? 2 : 1;
  uint32_t raw = 0, cid = 0;
  if (f->has_cmap) len = (unsigned)npdf_cmap_next(&f->cmap, s, n, &raw, &cid);
  for (unsigned j = f->has_cmap ? len : 1; j <= 4 && j <= n; j++) {
    uint32_t v = be(s, j);
    int valid = f->has_cmap;
    for (size_t k = 0; k < f->space_count; k++)
      if (f->spaces[k].len == j && v >= f->spaces[k].lo && v <= f->spaces[k].hi)
        valid = 1;
    size_t mi = f->map_count ? map_find_index(f, v, j) : SIZE_MAX;
    if (mi != SIZE_MAX) {
      npdf_unicode_entry *_Nullable __bidi_indexable map = npdf_font_map(f);
      if (!map) return out;
      size_t z = map[mi].text ? strlen(map[mi].text) : 0;
      const char* _Nullable t = z ? NPDF_VIEW(const char*, map[mi].text, z) : NULL;
      out.code = f->has_cmap ? cid : v;
      out.text = t;
      out.text_len = z;
      out.used = j;
      return out;
    }
    if (valid) {
      len = j;
      break;
    }
  }
  if (!f->has_cmap) raw = cid = be(s, len);
  out.code = cid;
  uint32_t cp = f->composite ? 0xfffd : f->encoding[cid & 255];
  if (f->map_count && (f->composite || !f->encoding_known[cid & 255])) cp = 0xfffd;
  if (f->code_is_unicode) {
    if (!(raw >= 0xd800 && raw <= 0xdfff) && raw < 0x10000)
      cp = raw;
    else if (len == 4 && (raw >> 26) == 0x36 && (raw >> 10 & 63) == 0x37)
      cp = 0x10000 + ((raw >> 16 & 0x3ff) << 10) + (raw & 0x3ff);
  }
  if (cp == 0xfffd && f->composite) {
    const size_t z = npdf_collection_get(&f->characters, cid, scratch);
    if (z) {
      const char* t = npdf_chars_view(scratch, z);
      out.text = t;
      out.text_len = z;
      out.used = len;
      return out;
    }
  }
  out.unmapped = cp == 0xfffd || cp == 0;
  size_t z = npdf_utf8_encode(cp ? cp : 0xfffd, scratch);
  scratch[z] = 0;
  const char* t = npdf_chars_view(scratch, z);
  out.text = t;
  out.text_len = z;
  out.used = len;
  return out;
}

double npdf_font_width(const npdf_font* f, uint32_t code) {
  if (!f->composite)
    return code < 256 ? f->simple_widths[code] : f->default_width;
  const npdf_value* w = &f->widths;
  if (w->kind == NPDF_VALUE_ARRAY) {
    size_t count = npdf_value_array_length(w);
    for (size_t i = 0; i + 1 < count;) {
      const npdf_value *lo_v = npdf_value_array_get_const(w, i++);
      const npdf_value *v = npdf_value_array_get_const(w, i++);
      if (!lo_v || !v) break;
      uint32_t lo = (uint32_t)npdf_value_as_integer(lo_v);
      if (v->kind == NPDF_VALUE_ARRAY) {
        size_t n = npdf_value_array_length(v);
        if (code >= lo && (uint64_t)code - lo < n) {
          const npdf_value *width_v = npdf_value_array_get_const(v, code - lo);
          return width_v ? npdf_value_as_real(width_v) : f->default_width;
        }
      } else if (i < count) {
        uint32_t hi = (uint32_t)npdf_value_as_integer(v);
        const npdf_value *width_v = npdf_value_array_get_const(w, i++);
        double width = width_v ? npdf_value_as_real(width_v) : 0.0;
        if (code >= lo && code <= hi) return width;
      }
    }
  }
  return f->default_width;
}
void npdf_font_vertical_metrics(const npdf_font* f, uint32_t code, double* x, double* y,
                                double* advance) {
  *x = npdf_font_width(f, code) / 2;
  *y = f->vertical_y;
  *advance = f->vertical_advance;
  const npdf_value* w = &f->vertical_widths;
  const size_t count = w->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(w) : 0;
  for (size_t i = 0; i + 1 < count;) {
    const npdf_value *first = npdf_value_array_get_const(w, i),
                     *second = npdf_value_array_get_const(w, i + 1);
    if (!first || !second) return;
    const int64_t lo = npdf_value_as_integer(first);
    const npdf_value* from = NULL; /* the array with the three numbers, */
    size_t at = 0;                 /* and where they are in it */
    if (second->kind == NPDF_VALUE_ARRAY) {
      if (code >= lo && (uint64_t)(code - lo) < npdf_value_array_length(second) / 3) {
        from = second;
        at = (size_t)(code - lo) * 3;
      }
      i += 2;
    } else {
      if (i + 4 >= count) return;
      if (code >= lo && code <= npdf_value_as_integer(second)) {
        from = w;
        at = i + 2;
      }
      i += 5;
    }
    if (!from) continue;
    const npdf_value *a = npdf_value_array_get_const(from, at),
                     *b = npdf_value_array_get_const(from, at + 1),
                     *c = npdf_value_array_get_const(from, at + 2);
    if (a && b && c) {
      *advance = npdf_value_as_real(a);
      *x = npdf_value_as_real(b);
      *y = npdf_value_as_real(c);
    }
    return;
  }
}
