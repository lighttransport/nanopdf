/* SPDX-License-Identifier: Apache-2.0
 * npdf-content — Pure C11 PDF content stream tokenizer
 */
#include "npdf-content.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "npdf-text-util.h"

static npdf_content_element *_Nullable __bidi_indexable npdf_ctok_elements(
    npdf_content_token *t) {
  return t->elements;
}

static int npdf_ctok_is_ws(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int npdf_ctok_is_delim(uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
         c == '{' || c == '}' || c == '/' || c == '%';
}

/* Release an array of parsed elements (each owns an optional string). */
__unsafe static void npdf_content_elements_free(
    npdf_content_element *_Owned _Nullable __counted_by_or_null(n) elems,
    size_t n) {
  if (!elems) return;
  for (size_t i = 0; i < n; ++i) free(elems[i].str);
  free(elems);
}

void npdf_content_token_destroy(npdf_content_token *_Empties t) {
  free(_Take(t->name));
  free(_Take(t->op));
  if (t->elements) {
    npdf_content_elements_free(_Take(t->elements), t->elem_cap);
    _Set(t->elements, t->elem_cap, NULL, 0);
  }
  free(_Take(t->str));
  free(_Take(t->dict_data));
  _Set(t->elements, t->elem_cap, NULL, 0);
  _Set(t->str, t->str_len, NULL, 0);
  t->op_len = 0;
  _Set(t->dict_data, t->dict_size, NULL, 0);
  t->kind = NPDF_CTOK_EOF;
}

/* Takes ownership of `str`, also on failure. */
static int npdf_array_push_elem(npdf_content_token *t, npdf_ctok_kind kind,
                                double num,
                                uint8_t *_Owned _Nullable __counted_by_or_null(str_len) str,
                                size_t str_len) {
  if (t->elem_count >= t->elem_cap) {
    size_t new_cap = t->elem_cap ? t->elem_cap * 2 : 8;
    size_t bytes;
    if (new_cap < t->elem_cap ||
        !npdf_size_mul(new_cap, sizeof(npdf_content_element), &bytes)) {
      free(str);
      return 0;
    }
    npdf_content_element *_Owned _Nullable grown =
        (npdf_content_element *)calloc(new_cap, sizeof(npdf_content_element));
    if (!grown) {
      free(str);
      return 0;
    }
    if (t->elements && t->elem_count > 0) {
      for (size_t i = 0; i < t->elem_cap; ++i) {
        npdf_content_element *old = &t->elements[i];
        npdf_content_element *dst = &grown[i];
        dst->kind = old->kind;
        dst->number = old->number;
        uint8_t *_Owned _Nullable moved = _Take(old->str);
        free(_Take(dst->str));
        _Set(dst->str, dst->str_len, moved, old->str_len);
      }
    }
    npdf_content_elements_free(_Take(t->elements), t->elem_cap);
    npdf_content_element *_Owned _Nullable ng = _Take(grown);
    _Set(t->elements, t->elem_cap, ng, new_cap);
  }
  npdf_content_element *elems = npdf_ctok_elements(t);
  if (!elems) {
    free(str);
    return 0;
  }
  size_t i = t->elem_count++;
  npdf_content_element *dst = &elems[i];
  dst->kind = kind;
  dst->number = num;
  uint8_t *_Owned _Nullable moved = _Take(str);
  free(_Take(dst->str));
  _Set(dst->str, dst->str_len, moved, str_len);
  return 1;
}

/* Read a name token starting at '/'. */
static int npdf_ctok_name(npdf_parser *p, npdf_content_token *t) {
  npdf_buffer b = {0};
  for (;;) {
    uint8_t c;
    if (!npdf_parser_read(p, &c)) {
      break;
    }
    if (npdf_ctok_is_ws(c) || npdf_ctok_is_delim(c)) {
      npdf_parser_unread(p, 1);
      break;
    }
    char ch;
    if (c == '#') {
      uint8_t h1, h2;
      if (!npdf_parser_read(p, &h1) || !npdf_parser_read(p, &h2)) {
        npdf_buffer_destroy(&b);
        return 0;
      }
      int hv1 = (h1 >= '0' && h1 <= '9') ? h1 - '0'
                 : (h1 >= 'A' && h1 <= 'F') ? h1 - 'A' + 10
                 : (h1 >= 'a' && h1 <= 'f') ? h1 - 'a' + 10 : -1;
      int hv2 = (h2 >= '0' && h2 <= '9') ? h2 - '0'
                 : (h2 >= 'A' && h2 <= 'F') ? h2 - 'A' + 10
                 : (h2 >= 'a' && h2 <= 'f') ? h2 - 'a' + 10 : -1;
      if (hv1 < 0 || hv2 < 0) {
        npdf_buffer_destroy(&b);
        return 0;
      }
      ch = (char)((hv1 << 4) | hv2);
    } else {
      ch = (char)c;
    }
    if (!npdf_buffer_append(&b, &ch, 1)) {
      npdf_buffer_destroy(&b);
      return 0;
    }
  }
  char *_Owned _Nullable __null_terminated name = npdf_buffer_take(&b);
  if (!name) {
    npdf_buffer_destroy(&b);
    return 0;
  }
  free(_Take(t->name));
  t->kind = NPDF_CTOK_NAME;
  t->name = _Take(name);
  return 1;
}

/* Read a string token starting at '(' (literal) or '<' (hex). */
static int npdf_ctok_string(npdf_parser *p, npdf_content_token *t) {
  uint8_t first;
  if (!npdf_parser_read(p, &first)) return 0;
  npdf_buffer b = {0};
  if (first == '<') {
    int nibble = -1;
    for (;;) {
      uint8_t c;
      if (!npdf_parser_read(p, &c)) {
        npdf_buffer_destroy(&b);
        return 0;
      }
      if (c == '>') break;
      if (npdf_ctok_is_ws(c)) continue;
      int hv = (c >= '0' && c <= '9') ? c - '0'
               : (c >= 'A' && c <= 'F') ? c - 'A' + 10
               : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
      if (hv < 0) {
        npdf_buffer_destroy(&b);
        return 0;
      }
      if (nibble < 0) {
        nibble = hv;
      } else {
        uint8_t byte = (uint8_t)((nibble << 4) | hv);
        if (!npdf_buffer_append(&b, &byte, 1)) {
          npdf_buffer_destroy(&b);
          return 0;
        }
        nibble = -1;
      }
    }
    if (nibble >= 0) {
      uint8_t byte = (uint8_t)(nibble << 4);
      if (!npdf_buffer_append(&b, &byte, 1)) {
        npdf_buffer_destroy(&b);
        return 0;
      }
    }
  } else {
    int depth = 1;
    for (;;) {
      uint8_t raw;
      if (!npdf_parser_read(p, &raw)) {
        npdf_buffer_destroy(&b);
        return 0;
      }
      if (raw == '\\') {
        uint8_t esc;
        if (!npdf_parser_read(p, &esc)) {
          npdf_buffer_destroy(&b);
          return 0;
        }
        if (esc == '\r' || esc == '\n') {
          if (esc == '\r') {
            uint8_t next;
            if (npdf_parser_read(p, &next)) {
              if (next != '\n') npdf_parser_unread(p, 1);
            }
          }
          continue;
        }
        uint8_t out = esc;
        switch (esc) {
          case 'n': out = '\n'; break;
          case 'r': out = '\r'; break;
          case 't': out = '\t'; break;
          case 'b': out = '\b'; break;
          case 'f': out = '\f'; break;
          default:
            if (esc >= '0' && esc <= '7') {
              int octal = esc - '0';
              for (int i = 0; i < 2; ++i) {
                uint8_t next;
                if (!npdf_parser_read(p, &next)) break;
                if (next >= '0' && next <= '7') {
                  octal = (octal << 3) + (next - '0');
                } else {
                  npdf_parser_unread(p, 1);
                  break;
                }
              }
              out = (uint8_t)(octal & 0xFF);
            } else {
              out = esc;
            }
            break;
        }
        if (!npdf_buffer_append(&b, &out, 1)) {
          npdf_buffer_destroy(&b);
          return 0;
        }
        continue;
      }
      if (raw == '(') {
        depth++;
        if (!npdf_buffer_append(&b, &raw, 1)) {
          npdf_buffer_destroy(&b);
          return 0;
        }
        continue;
      }
      if (raw == ')') {
        depth--;
        if (depth == 0) break;
        if (!npdf_buffer_append(&b, &raw, 1)) {
          npdf_buffer_destroy(&b);
          return 0;
        }
        continue;
      }
      if (!npdf_buffer_append(&b, &raw, 1)) {
        npdf_buffer_destroy(&b);
        return 0;
      }
    }
  }
  size_t len = b.size;
  uint8_t *_Owned _Nullable out = malloc(len ? len : 1);
  if (!out) {
    npdf_buffer_destroy(&b);
    return 0;
  }
  if (len) {
    const uint8_t *__bidi_indexable src = npdf_bytes_view(b.data, len);
    uint8_t *__bidi_indexable dst = npdf_mut_bytes_view(out, len);
    npdf_memcpy_bytes(dst, src, len);
  }
  npdf_buffer_destroy(&b);
  free(_Take(t->str));
  t->kind = NPDF_CTOK_STRING;
  _Set(t->str, t->str_len, _Take(out), len);
  return 1;
}

/* Content operators consume all numeric operands as doubles.  Keep their
 * overwhelmingly common short integer/fixed-point form on a single-pass path;
 * the general object parser also tracks exact int64 overflow and therefore
 * does substantially more work per coordinate. */
static int npdf_ctok_number(npdf_parser *p, double *out_value,
                            int *out_is_integer, int64_t *out_integer) {
  size_t start = p->pos;
  size_t len = 0;
  uint64_t magnitude = 0;
  unsigned digit_count = 0;
  unsigned fractional_digits = 0;
  int has_digit = 0;
  int negative = 0;
  int saw_dot = 0;
  int simple = 1;

  const uint8_t *__bidi_indexable pd = npdf_parser_bytes(p);
  while (p->pos < p->size) {
    uint8_t c = pd[p->pos];
    if (npdf_ctok_is_ws(c) || npdf_ctok_is_delim(c)) break;
    ++p->pos;
    size_t index = len++;
    if (len >= 128) return 0;
    if (c >= '0' && c <= '9') {
      has_digit = 1;
      if (digit_count >= 15) {
        simple = 0;
      } else {
        magnitude = magnitude * 10 + (unsigned)(c - '0');
        ++digit_count;
        if (saw_dot) ++fractional_digits;
      }
    } else if ((c == '+' || c == '-') && index == 0) {
      negative = c == '-';
    } else if (c == '.' && !saw_dot) {
      saw_dot = 1;
    } else {
      simple = 0;
    }
  }

  if (!has_digit || len == 0) return 0;
  if (simple) {
    uint64_t scale = 1;
    for (unsigned i = 0; i < fractional_digits; ++i) scale *= 10;
    double value = fractional_digits
                       ? (double)magnitude / (double)scale
                       : (double)magnitude;
    if (negative) value = -value;
    *out_value = value;
    *out_is_integer = !saw_dot;
    *out_integer = (int64_t)value; /* at most 15 digits on this path */
    return 1;
  }

  p->pos = start;
  return npdf_parse_number_scalar(p, out_value, out_is_integer, out_integer);
}

static int npdf_ctok_array(npdf_parser *p, npdf_content_token *t) {
  npdf_content_token_destroy(t);
  t->kind = NPDF_CTOK_ARRAY;
  t->elem_count = 0;
  for (;;) {
    /* skip whitespace */
    for (;;) {
      uint8_t c;
      if (!npdf_parser_peek(p, &c)) {
        return 1; /* unterminated array; tolerate */
      }
      if (npdf_ctok_is_ws(c) || c == '%') {
        if (c == '%') {
          while (!npdf_parser_eof(p)) {
            uint8_t x;
            if (!npdf_parser_read(p, &x)) break;
            if (x == '\n' || x == '\r') break;
          }
        } else {
          p->pos++;
        }
      } else {
        break;
      }
    }
    uint8_t ch;
    if (!npdf_parser_read(p, &ch)) {
      return 1;
    }
    if (ch == ']') {
      return 1;
    }
    if (ch == '(' || ch == '<') {
      npdf_parser_unread(p, 1);
      npdf_content_token sub = {0};
      if (!npdf_ctok_string(p, &sub)) {
        npdf_content_token_destroy(&sub);
        goto fail;
      }
      if (!npdf_array_push_elem(t, NPDF_CTOK_STRING, 0, _Take(sub.str),
                                sub.str_len)) {
        npdf_content_token_destroy(&sub);
        goto fail;
      }
      npdf_content_token_destroy(&sub);
      continue;
    }
    if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
      npdf_parser_unread(p, 1);
      double number;
      int is_integer;
      int64_t integer;
      if (!npdf_ctok_number(p, &number, &is_integer, &integer))
        goto fail;
      (void)is_integer;
      (void)integer;
      if (!npdf_array_push_elem(t, NPDF_CTOK_NUMBER, number, NULL, 0))
        goto fail;
      continue;
    }
    /* Unknown element: skip to keep the array well-formed. */
    npdf_parser_unread(p, 1);
    npdf_content_token skip = {0};
    if (!npdf_content_next(p, &skip)) {
      npdf_content_token_destroy(&skip);
      return 1;
    }
    npdf_content_token_destroy(&skip);
    if (skip.kind == NPDF_CTOK_EOF) {
      return 1;
    }
  }
fail:
  /* Free the elements parsed so far: callers drop the token on failure. */
  npdf_content_token_destroy(t);
  t->elem_count = 0;
  _Set(t->elements, t->elem_cap, NULL, 0);
  return 0;
}

int npdf_content_next(npdf_parser *p, npdf_content_token *out) {
  out->kind = NPDF_CTOK_EOF;

  /* skip whitespace and comments */
  for (;;) {
    uint8_t c;
    if (!npdf_parser_peek(p, &c)) {
      out->kind = NPDF_CTOK_EOF;
      return 1;
    }
    if (npdf_ctok_is_ws(c)) {
      p->pos++;
      continue;
    }
    if (c == '%') {
      while (!npdf_parser_eof(p)) {
        uint8_t x;
        if (!npdf_parser_read(p, &x)) break;
        if (x == '\n' || x == '\r') break;
      }
      continue;
    }
    break;
  }

  uint8_t ch;
  if (!npdf_parser_read(p, &ch)) {
    out->kind = NPDF_CTOK_EOF;
    return 1;
  }

  if (ch == '/') {
    return npdf_ctok_name(p, out);
  }
  if (ch == '<') {
    /* "<<" dictionary or "<" hex string. */
    uint8_t next;
    if (npdf_parser_peek(p, &next) && next == '<') {
      size_t dict_start = p->pos - 1;
      p->pos++;
      /* consume the balanced dictionary (handling nested <<>> and strings). */
      int depth = 1;
      while (depth > 0) {
        uint8_t c;
        if (!npdf_parser_read(p, &c)) {
          break;
        }
        if (c == '(') {
          /* skip a literal string so ')' or '>>' inside it don't confuse us */
          int paren = 1;
          while (paren > 0) {
            uint8_t s;
            if (!npdf_parser_read(p, &s)) break;
            if (s == '\\') {
              if (!npdf_parser_read(p, &s)) break;
            } else if (s == '(') {
              paren++;
            } else if (s == ')') {
              paren--;
            }
          }
        } else if (c == '<' && npdf_parser_peek(p, &next) && next == '<') {
          p->pos++;
          depth++;
        } else if (c == '>' && npdf_parser_peek(p, &next) && next == '>') {
          p->pos++;
          depth--;
        }
      }
      out->kind = NPDF_CTOK_DICT;
      if (depth == 0) {
        size_t ds = p->pos - dict_start;
        uint8_t *_Owned _Nullable copy = malloc(ds);
        if (!copy) {
          npdf_content_token_destroy(out);
          return 0;
        }
        const uint8_t *__bidi_indexable pd2 = npdf_parser_bytes(p);
        npdf_memcpy_bytes(copy, npdf_bytes_view(pd2 + dict_start, ds), ds);
        free(_Take(out->dict_data));
        uint8_t *_Owned _Nullable moved = _Take(copy);
        _Set(out->dict_data, out->dict_size, moved, ds);
      }
      return depth == 0;
    }
    npdf_parser_unread(p, 1);
    return npdf_ctok_string(p, out);
  }
  if (ch == '(') {
    npdf_parser_unread(p, 1);
    return npdf_ctok_string(p, out);
  }
  if (ch == '[') {
    return npdf_ctok_array(p, out);
  }
  if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
    npdf_parser_unread(p, 1);
    out->kind = NPDF_CTOK_NUMBER;
    return npdf_ctok_number(p, &out->number, &out->is_integer,
                            &out->integer);
  }

  /* Operator: run of non-whitespace, non-delimiter characters. */
  size_t start = p->pos - 1;
  size_t len = 1;
  for (;;) {
    uint8_t c;
    if (!npdf_parser_peek(p, &c)) {
      break;
    }
    if (npdf_ctok_is_ws(c) || npdf_ctok_is_delim(c)) {
      break;
    }
    p->pos++;
    len++;
  }
  npdf_buffer ob = {0};
  const uint8_t *__bidi_indexable pd3 = npdf_parser_bytes(p);
  if (!npdf_buffer_append(&ob, npdf_bytes_view(pd3 + start, len), len)) {
    npdf_buffer_destroy(&ob);
    return 0;
  }
  char *_Owned _Nullable __null_terminated op = npdf_buffer_take(&ob);
  if (!op) {
    npdf_buffer_destroy(&ob);
    return 0;
  }
  free(_Take(out->op));
  out->kind = NPDF_CTOK_OPERATOR;
  out->op = _Take(op);
  out->op_len = len;
  return 1;
}

/* ------------------------------------------------------------------ */
/* inline images (ISO 32000-1 8.9.7)                                   */
/* ------------------------------------------------------------------ */

/* Which entry a name belongs to. */
typedef enum { NPDF_INLINE_KEY, NPDF_INLINE_SPACE, NPDF_INLINE_FILTER } npdf_inline_names;

/* The full form of an abbreviated name, or NULL. */
static const char *_Nullable _Static __null_terminated npdf_expand(
    npdf_inline_names names, const char *__null_terminated name) {
  static const char *const _Static keys[][2] = {
      {"BPC", "BitsPerComponent"}, {"CS", "ColorSpace"}, {"D", "Decode"},
      {"DP", "DecodeParms"},       {"F", "Filter"},      {"H", "Height"},
      {"IM", "ImageMask"},         {"I", "Interpolate"}, {"W", "Width"},
      {"L", "Length"}};
  static const char *const _Static spaces[][2] = {{"G", "DeviceGray"},
                                                  {"RGB", "DeviceRGB"},
                                                  {"CMYK", "DeviceCMYK"},
                                                  {"I", "Indexed"}};
  static const char *const _Static filters[][2] = {
      {"AHx", "ASCIIHexDecode"}, {"A85", "ASCII85Decode"},
      {"LZW", "LZWDecode"},      {"Fl", "FlateDecode"},
      {"RL", "RunLengthDecode"}, {"CCF", "CCITTFaxDecode"},
      {"DCT", "DCTDecode"}};
  if (names == NPDF_INLINE_KEY) {
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i)
      if (strcmp(keys[i][0], name) == 0) return keys[i][1];
  } else if (names == NPDF_INLINE_SPACE) {
    for (size_t i = 0; i < sizeof(spaces) / sizeof(*spaces); ++i)
      if (strcmp(spaces[i][0], name) == 0) return spaces[i][1];
  } else {
    for (size_t i = 0; i < sizeof(filters) / sizeof(*filters); ++i)
      if (strcmp(filters[i][0], name) == 0) return filters[i][1];
  }
  return NULL;
}

/* Spell out a name, or the names in an array. */
static void npdf_expand_value(npdf_value *v, npdf_inline_names names) {
  size_t count = v->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(v) : 1;
  for (size_t i = 0; i < count; ++i) {
    npdf_value *_Nullable item =
        v->kind == NPDF_VALUE_ARRAY ? npdf_value_array_get(v, i) : v;
    if (!item || item->kind != NPDF_VALUE_NAME) continue;
    const char *_Nullable __null_terminated name = npdf_value_name(item);
    if (!name) continue;
    const char *_Nullable __null_terminated full = npdf_expand(names, name);
    if (!full) continue;
    npdf_value fresh;
    npdf_value_init(&fresh);
    if (npdf_value_set_name(&fresh, full)) {
      npdf_value_destroy(item);
      npdf_value_move(item, &fresh);
    }
    npdf_value_destroy(&fresh);
  }
}

static int npdf_inline_dimension(const npdf_value *dict,
                                 const char *__null_terminated key,
                                 size_t *out) {
  const npdf_value *_Nullable v = npdf_value_dict_get_const(dict, key);
  return v && v->kind == NPDF_VALUE_NUMBER &&
         npdf_double_to_size_t(npdf_value_as_real(v), out) && *out > 0;
}

/* Byte count of unfiltered image data, or 0 when the dictionary does not tell
 * (a filter, or a color space from the resources). */
static size_t npdf_inline_raw_size(const npdf_value *dict) {
  size_t w = 0, h = 0, bpc = 1, n = 1, bits = 0, padded = 0, total = 0;
  const npdf_value *_Nullable mask = npdf_value_dict_get_const(dict, "ImageMask");
  const npdf_value *_Nullable cs = npdf_value_dict_get_const(dict, "ColorSpace");
  const npdf_value *_Nullable filter = npdf_value_dict_get_const(dict, "Filter");
  if (filter && (filter->kind != NPDF_VALUE_ARRAY ||
                 npdf_value_array_length(filter) > 0))
    return 0;
  if (!npdf_inline_dimension(dict, "Width", &w) ||
      !npdf_inline_dimension(dict, "Height", &h))
    return 0;
  if (!(mask && mask->kind == NPDF_VALUE_BOOL && mask->boolean)) {
    if (!cs || !npdf_inline_dimension(dict, "BitsPerComponent", &bpc)) return 0;
    if (cs->kind == NPDF_VALUE_NAME) {
      const char *_Nullable __null_terminated name = npdf_value_name(cs);
      if (!name) return 0;
      if (strcmp(name, "DeviceRGB") == 0)
        n = 3;
      else if (strcmp(name, "DeviceCMYK") == 0)
        n = 4;
      else if (strcmp(name, "DeviceGray") != 0)
        return 0;
    } else if (cs->kind != NPDF_VALUE_ARRAY) {
      return 0;
    } /* the only array allowed is Indexed: one component */
  }
  if (!npdf_size_mul3(w, n, bpc, &bits) || !npdf_size_add(bits, 7, &padded) ||
      !npdf_size_mul(padded / 8, h, &total))
    return 0;
  return total;
}

/* Whether EI, as an operator of its own, starts at `at`. */
static int npdf_is_ei(const uint8_t *__counted_by(size) d, size_t size,
                      size_t at) {
  if (at > size || size - at < 2 || d[at] != 'E' || d[at + 1] != 'I') return 0;
  if (at + 2 == size) return 1;
  if (!npdf_ctok_is_ws(d[at + 2]) && d[at + 2] != 0) return 0;
  /* Compressed data can hold these bytes too: text has to follow. */
  for (size_t i = at + 3; i < size && i < at + 13; ++i)
    if (d[i] >= 0x7f || (d[i] < 32 && d[i] != 0 && !npdf_ctok_is_ws(d[i])))
      return 0;
  return 1;
}

/* Find the end of the data at `start`; `*next` is the position after EI. */
static size_t npdf_inline_data_end(const uint8_t *__counted_by(size) d,
                                   size_t size, size_t start, size_t raw,
                                   size_t *next) {
  if (raw && raw <= size - start) {
    size_t at = start + raw;
    while (at < size && at < start + raw + 4 && npdf_ctok_is_ws(d[at])) ++at;
    if (npdf_is_ei(d, size, at)) {
      *next = at + 2;
      return start + raw;
    }
  }
  for (size_t at = start; at < size; ++at) {
    if (d[at] != 'E') continue;
    if (at > start && !npdf_ctok_is_ws(d[at - 1]) && d[at - 1] != '>') continue;
    if (!npdf_is_ei(d, size, at)) continue;
    *next = at + 2;
    return at > start && npdf_ctok_is_ws(d[at - 1]) ? at - 1 : at;
  }
  *next = size;
  return size;
}


int npdf_content_inline_image(npdf_parser *p, npdf_value *out) {
  npdf_value dict;
  npdf_value_init(out);
  npdf_value_init(&dict);
  npdf_value_set_dict(&dict);
  int ok = 0;
  for (;;) {
    uint8_t c;
    if (!npdf_parser_skip_whitespace(p) || !npdf_parser_read(p, &c)) break;
    if (c == 'I' && npdf_parser_peek(p, &c) && c == 'D') {
      p->pos++;
      ok = 1;
      break;
    }
    if (c != '/') break;
    npdf_name_out key = {0};
    npdf_value value;
    npdf_value_init(&value);
    int parsed = npdf_parse_name(p, &key) && key.name &&
                 npdf_parser_skip_whitespace(p) && npdf_parse_object(p, &value);
    if (parsed && key.name) {
      const char *full = npdf_expand(NPDF_INLINE_KEY, key.name);
      if (!full) full = key.name;
      if (strcmp(full, "ColorSpace") == 0)
        npdf_expand_value(&value, NPDF_INLINE_SPACE);
      else if (strcmp(full, "Filter") == 0)
        npdf_expand_value(&value, NPDF_INLINE_FILTER);
      parsed = npdf_value_dict_set(&dict, full, &value);
    }
    free(_Take(key.name));
    npdf_value_destroy(&value);
    if (!parsed) break;
  }
  if (ok) {
    const uint8_t *__bidi_indexable d = npdf_parser_bytes(p);
    size_t start = p->pos;
    if (start < p->size && npdf_ctok_is_ws(d[start])) {
      start++;
      if (d[start - 1] == '\r' && start < p->size && d[start] == '\n') start++;
    }
    size_t next = p->size;
    size_t raw = npdf_inline_raw_size(&dict);
    if (!raw) npdf_inline_dimension(&dict, "Length", &raw); /* since PDF 2.0 */
    size_t end = npdf_inline_data_end(d, p->size, start, raw, &next);
    p->pos = next;
    size_t len = end - start;
    uint8_t *_Owned _Nullable copy = malloc(len ? len : 1);
    if (!copy) {
      ok = 0;
    } else {
      if (len) {
        const uint8_t *__bidi_indexable src = npdf_bytes_view(d + start, len);
        uint8_t *__bidi_indexable dst = npdf_mut_bytes_view(copy, len);
        npdf_memcpy_bytes(dst, src, len);
      }
      npdf_value_set_stream(out, &dict, _Take(copy), len);
      ok = out->kind == NPDF_VALUE_STREAM;
    }
  }
  npdf_value_destroy(&dict);
  return ok;
}
