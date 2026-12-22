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
    size_t bytes = len / 2;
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
