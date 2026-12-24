/* SPDX-License-Identifier: Apache-2.0
 * npdf-content — Pure C11 PDF content stream tokenizer
 */
#include "npdf-content.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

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

__unsafe void npdf_content_token_destroy(npdf_content_token *_Empties t) {
  if (!t) {
    return;
  }
  if (t->kind == NPDF_CTOK_NAME) {
    if (t->name_owned) free(t->name);
  } else if (t->kind == NPDF_CTOK_STRING) {
    free(t->str);
  } else if (t->kind == NPDF_CTOK_ARRAY) {
    npdf_content_element *elems = npdf_ctok_elements(t);
    for (size_t i = 0; i < t->elem_count; ++i) {
      free(elems[i].str);
    }
    free(t->elements);
  }
  /* The next tokenizer call initializes the payload selected by `kind`.
   * Resetting the whole, relatively large token for every numeric operand and
   * operator was a measurable content-stream hot path. */
  t->kind = NPDF_CTOK_EOF;
}

/* Takes ownership of `str`, also on failure. */
__unsafe static int npdf_array_push_elem(npdf_content_token *t, npdf_ctok_kind kind,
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
    npdf_content_element *grown =
        (npdf_content_element *)calloc(new_cap, sizeof(npdf_content_element));
    if (!grown) {
      free(str);
      return 0;
    }
    if (t->elements && t->elem_count > 0) {
      npdf_memcpy_bytes(grown, t->elements, t->elem_count * sizeof(npdf_content_element));
    }
    free(t->elements);
    t->elem_cap = new_cap;
    t->elements = grown;
  }
  npdf_content_element *elems = npdf_ctok_elements(t);
  size_t i = t->elem_count++;
  elems[i].kind = kind;
  elems[i].number = num;
  elems[i].str_len = str_len;
  elems[i].str = str;
  return 1;
}

/* Read a name token starting at '/'. */
__unsafe static int npdf_ctok_name(npdf_parser *p, npdf_content_token *t) {
  t->name_owned = 0;
  size_t cap = sizeof(t->name_inline);
  size_t len = 0;
  char *buf = t->name_inline;
  for (;;) {
    uint8_t c;
    if (!npdf_parser_read(p, &c)) {
      break;
    }
    if (npdf_ctok_is_ws(c) || npdf_ctok_is_delim(c)) {
      npdf_parser_unread(p, 1);
      break;
    }
    if (c == '#') {
      uint8_t h1, h2;
      if (!npdf_parser_read(p, &h1) || !npdf_parser_read(p, &h2)) {
        if (t->name_owned) free(buf);
        return 0;
      }
      int hv1 = (h1 >= '0' && h1 <= '9') ? h1 - '0'
                 : (h1 >= 'A' && h1 <= 'F') ? h1 - 'A' + 10
                 : (h1 >= 'a' && h1 <= 'f') ? h1 - 'a' + 10 : -1;
      int hv2 = (h2 >= '0' && h2 <= '9') ? h2 - '0'
                 : (h2 >= 'A' && h2 <= 'F') ? h2 - 'A' + 10
                 : (h2 >= 'a' && h2 <= 'f') ? h2 - 'a' + 10 : -1;
      if (hv1 < 0 || hv2 < 0) {
        if (t->name_owned) free(buf);
        return 0;
      }
      if (len + 1 >= cap) {
        if (cap > SIZE_MAX / 2) {
          if (t->name_owned) free(buf);
          return 0;
        }
        size_t new_cap = cap * 2;
        char *tmp = (char *)malloc(new_cap);
        if (!tmp) {
          if (t->name_owned) free(buf);
          return 0;
        }
        npdf_memcpy_bytes(tmp, buf, len);
        if (t->name_owned) free(buf);
        buf = tmp;
        cap = new_cap;
        t->name_owned = 1;
      }
      buf[len++] = (char)((hv1 << 4) | hv2);
      continue;
    }
    if (len + 1 >= cap) {
      if (cap > SIZE_MAX / 2) {
        if (t->name_owned) free(buf);
        return 0;
      }
      size_t new_cap = cap * 2;
      char *tmp = (char *)malloc(new_cap);
      if (!tmp) {
        if (t->name_owned) free(buf);
        return 0;
      }
      npdf_memcpy_bytes(tmp, buf, len);
      if (t->name_owned) free(buf);
      buf = tmp;
      cap = new_cap;
      t->name_owned = 1;
    }
    buf[len++] = (char)c;
  }
  buf[len] = '\0';
  t->kind = NPDF_CTOK_NAME;
  t->name = buf;
  return 1;
}

/* Read a string token starting at '(' (literal) or '<' (hex). */
__unsafe static int npdf_ctok_string(npdf_parser *p, npdf_content_token *t) {
  uint8_t first;
  if (!npdf_parser_read(p, &first)) {
    return 0;
  }
  npdf_value sv;
  npdf_value_init(&sv);
  if (first == '<') {
    /* hex string: parse until '>' */
    size_t cap = 16;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
      return 0;
    }
    for (;;) {
      uint8_t c;
      if (!npdf_parser_read(p, &c)) {
        free(buf);
        return 0;
      }
      if (c == '>') {
        break;
      }
      if (npdf_ctok_is_ws(c)) {
        continue;
      }
      int hv = (c >= '0' && c <= '9') ? c - '0'
               : (c >= 'A' && c <= 'F') ? c - 'A' + 10
               : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
      if (hv < 0) {
        free(buf);
        return 0;
      }
      if (len + 1 >= cap) {
        cap *= 2;
        uint8_t *tmp = (uint8_t *)realloc(buf, cap);
        if (!tmp) {
          free(buf);
          return 0;
        }
        buf = tmp;
      }
      buf[len++] = (uint8_t)hv;
    }
    size_t bytes = (len + 1) / 2; /* a missing last digit is 0 (7.3.4.3) */
    uint8_t *out = (uint8_t *)malloc(bytes > 0 ? bytes : 1);
    if (!out) {
      free(buf);
      return 0;
    }
    for (size_t i = 0; i < bytes; ++i) {
      uint8_t hi = buf[i * 2];
      uint8_t lo = (i * 2 + 1 < len) ? buf[i * 2 + 1] : 0;
      out[i] = (uint8_t)((hi << 4) | lo);
    }
    free(buf);
    t->kind = NPDF_CTOK_STRING;
    t->str_len = bytes;
    t->str = out;
    return 1;
  } else {
    /* literal string with escapes, ported from the object string parser */
    size_t cap = 16;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
      return 0;
    }
    int depth = 1;
    for (;;) {
      uint8_t raw;
      if (!npdf_parser_read(p, &raw)) {
        free(buf);
        return 0;
      }
      if (raw == '\\') {
        uint8_t esc;
        if (!npdf_parser_read(p, &esc)) {
          free(buf);
          return 0;
        }
        if (esc == '\r' || esc == '\n') {
          if (esc == '\r') {
            uint8_t next;
            if (npdf_parser_read(p, &next)) {
              if (next != '\n') {
                npdf_parser_unread(p, 1);
              }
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
        if (len + 1 >= cap) {
          cap *= 2;
          uint8_t *tmp = (uint8_t *)realloc(buf, cap);
          if (!tmp) {
            free(buf);
            return 0;
          }
          buf = tmp;
        }
        buf[len++] = out;
        continue;
      }
      if (raw == '(') {
        depth++;
        if (len + 1 >= cap) {
          cap *= 2;
          uint8_t *tmp = (uint8_t *)realloc(buf, cap);
          if (!tmp) {
            free(buf);
            return 0;
          }
          buf = tmp;
        }
        buf[len++] = raw;
        continue;
      }
      if (raw == ')') {
        depth--;
        if (depth == 0) {
          break;
        }
        if (len + 1 >= cap) {
          cap *= 2;
          uint8_t *tmp = (uint8_t *)realloc(buf, cap);
          if (!tmp) {
            free(buf);
            return 0;
          }
          buf = tmp;
        }
        buf[len++] = raw;
        continue;
      }
      if (len + 1 >= cap) {
        cap *= 2;
        uint8_t *tmp = (uint8_t *)realloc(buf, cap);
        if (!tmp) {
          free(buf);
          return 0;
        }
        buf = tmp;
      }
      buf[len++] = raw;
    }
    (void)sv;
    t->kind = NPDF_CTOK_STRING;
    t->str_len = len;
    t->str = buf;
    return 1;
  }
}

/* Content operators consume all numeric operands as doubles.  Keep their
 * overwhelmingly common short integer/fixed-point form on a single-pass path;
 * the general object parser also tracks exact int64 overflow and therefore
 * does substantially more work per coordinate. */
__unsafe static int npdf_ctok_number(npdf_parser *p, double *out_value,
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

  while (p->pos < p->size) {
    const uint8_t *pd = NPDF_VIEW(const uint8_t *, p->data, p->size);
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

__unsafe static int npdf_ctok_array(npdf_parser *p, npdf_content_token *t) {
  t->kind = NPDF_CTOK_ARRAY;
  t->elem_count = 0;
  t->elem_cap = 0;
  t->elements = NULL;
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
      npdf_content_token sub;
      npdf_memset_bytes(&sub, 0, sizeof(sub));
      if (!npdf_ctok_string(p, &sub)) {
        npdf_content_token_destroy(&sub);
        goto fail;
      }
      if (!npdf_array_push_elem(t, NPDF_CTOK_STRING, 0, _Take(sub.str),
                                sub.str_len)) {
        goto fail;
      }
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
    npdf_content_token skip;
    npdf_memset_bytes(&skip, 0, sizeof(skip));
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
  t->elem_cap = 0;
  t->elements = NULL;
  return 0;
}

__unsafe int npdf_content_next(npdf_parser *p, npdf_content_token *out) {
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
      const uint8_t *pd2 = NPDF_VIEW(const uint8_t *, p->data, p->size);
      out->dict_data = pd2 + dict_start;
      out->dict_size = p->pos - dict_start;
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
  out->kind = NPDF_CTOK_OPERATOR;
  const uint8_t *pd3 = NPDF_VIEW(const uint8_t *, p->data, p->size);
  out->op = (const char *)(pd3 + start);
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

/* Copy `size` bytes into a stream value that takes over `dict`. */
__unsafe static int npdf_inline_make_stream(const uint8_t *__counted_by(size) d,
                                            size_t size, npdf_value *dict,
                                            npdf_value *out) {
  uint8_t *copy = (uint8_t *)malloc(size ? size : 1);
  if (!copy) return 0;
  if (size) npdf_memcpy_bytes(copy, d, size);
  npdf_value_set_stream(out, dict, copy, size);
  return out->kind == NPDF_VALUE_STREAM;
}

__unsafe int npdf_content_inline_image(npdf_parser *p, npdf_value *out) {
  const uint8_t *__bidi_indexable d =
      NPDF_VIEW(const uint8_t *, p->data, p->size);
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
    if (parsed) {
      const char *full = npdf_expand(NPDF_INLINE_KEY, key.name);
      if (!full) full = key.name;
      if (strcmp(full, "ColorSpace") == 0)
        npdf_expand_value(&value, NPDF_INLINE_SPACE);
      else if (strcmp(full, "Filter") == 0)
        npdf_expand_value(&value, NPDF_INLINE_FILTER);
      parsed = npdf_value_dict_set(&dict, full, &value);
    }
    free(key.name);
    npdf_value_destroy(&value);
    if (!parsed) break;
  }
  if (ok) {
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
    ok = npdf_inline_make_stream(d + start, end - start, &dict, out);
  }
  npdf_value_destroy(&dict);
  return ok;
}
