/* SPDX-License-Identifier: Apache-2.0
 * npdf-content — Pure C11 PDF content stream tokenizer
 */
#include "npdf-content.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

static int npdf_ctok_is_ws(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int npdf_ctok_is_delim(uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
         c == '{' || c == '}' || c == '/' || c == '%';
}

void npdf_content_token_destroy(npdf_content_token *t) {
  if (!t) {
    return;
  }
  free(t->name);
  free(t->str);
  for (size_t i = 0; i < t->elem_count; ++i) {
    free(t->elem_str[i]);
  }
  free(t->elem_kind);
  free(t->elem_num);
  free(t->elem_str);
  free(t->elem_str_len);
  memset(t, 0, sizeof(*t));
}

static int npdf_array_push_elem(npdf_content_token *t, npdf_ctok_kind kind,
                                double num, uint8_t *str, size_t str_len) {
  if (t->elem_count >= t->elem_cap) {
    size_t new_cap = t->elem_cap ? t->elem_cap * 2 : 8;
    size_t kb, nb, sb, lb;
    if (new_cap < t->elem_cap ||
        !npdf_size_mul(new_cap, sizeof(npdf_ctok_kind), &kb) ||
        !npdf_size_mul(new_cap, sizeof(double), &nb) ||
        !npdf_size_mul(new_cap, sizeof(uint8_t *), &sb) ||
        !npdf_size_mul(new_cap, sizeof(size_t), &lb)) {
      return 0;
    }
    /* Allocate all four before touching the token so a partial OOM leaves the
     * token untouched (realloc would free old blocks before we know all four
     * succeeded, leaving dangling pointers). */
    npdf_ctok_kind *nk = (npdf_ctok_kind *)malloc(kb);
    double *nn = (double *)malloc(nb);
    uint8_t **ns = (uint8_t **)malloc(sb);
    size_t *nl = (size_t *)malloc(lb);
    if (!nk || !nn || !ns || !nl) {
      free(nk);
      free(nn);
      free(ns);
      free(nl);
      return 0;
    }
    memcpy(nk, t->elem_kind, t->elem_count * sizeof(npdf_ctok_kind));
    memcpy(nn, t->elem_num, t->elem_count * sizeof(double));
    memcpy(ns, t->elem_str, t->elem_count * sizeof(uint8_t *));
    memcpy(nl, t->elem_str_len, t->elem_count * sizeof(size_t));
    free(t->elem_kind);
    free(t->elem_num);
    free(t->elem_str);
    free(t->elem_str_len);
    t->elem_kind = nk;
    t->elem_num = nn;
    t->elem_str = ns;
    t->elem_str_len = nl;
    t->elem_cap = new_cap;
  }
  size_t i = t->elem_count++;
  t->elem_kind[i] = kind;
  t->elem_num[i] = num;
  t->elem_str[i] = str;
  t->elem_str_len[i] = str_len;
  return 1;
}

/* Read a name token starting at '/'. */
static int npdf_ctok_name(npdf_parser *p, npdf_content_token *t) {
  size_t cap = 16;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) {
    return 0;
  }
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
        free(buf);
        return 0;
      }
      int hv1 = (h1 >= '0' && h1 <= '9') ? h1 - '0'
                 : (h1 >= 'A' && h1 <= 'F') ? h1 - 'A' + 10
                 : (h1 >= 'a' && h1 <= 'f') ? h1 - 'a' + 10 : -1;
      int hv2 = (h2 >= '0' && h2 <= '9') ? h2 - '0'
                 : (h2 >= 'A' && h2 <= 'F') ? h2 - 'A' + 10
                 : (h2 >= 'a' && h2 <= 'f') ? h2 - 'a' + 10 : -1;
      if (hv1 < 0 || hv2 < 0) {
        free(buf);
        return 0;
      }
      if (len + 1 >= cap) {
        cap *= 2;
        char *tmp = (char *)realloc(buf, cap);
        if (!tmp) {
          free(buf);
          return 0;
        }
        buf = tmp;
      }
      buf[len++] = (char)((hv1 << 4) | hv2);
      continue;
    }
    if (len + 1 >= cap) {
      cap *= 2;
      char *tmp = (char *)realloc(buf, cap);
      if (!tmp) {
        free(buf);
        return 0;
      }
      buf = tmp;
    }
    buf[len++] = (char)c;
  }
  buf[len] = '\0';
  t->kind = NPDF_CTOK_NAME;
  t->name = buf;
  return 1;
}

/* Read a string token starting at '(' (literal) or '<' (hex). */
static int npdf_ctok_string(npdf_parser *p, npdf_content_token *t) {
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
    t->str = out;
    t->str_len = bytes;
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
    t->str = buf;
    t->str_len = len;
    return 1;
  }
}

static int npdf_ctok_array(npdf_parser *p, npdf_content_token *t) {
  t->kind = NPDF_CTOK_ARRAY;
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
      memset(&sub, 0, sizeof(sub));
      if (!npdf_ctok_string(p, &sub)) {
        npdf_content_token_destroy(&sub);
        return 0;
      }
      if (!npdf_array_push_elem(t, NPDF_CTOK_STRING, 0, sub.str,
                                sub.str_len)) {
        free(sub.str);
        return 0;
      }
      sub.str = NULL;
      continue;
    }
    if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
      npdf_parser_unread(p, 1);
      npdf_value num;
      npdf_value_init(&num);
      if (!npdf_parse_number(p, &num)) {
        npdf_value_destroy(&num);
        return 0;
      }
      npdf_array_push_elem(t, NPDF_CTOK_NUMBER, npdf_value_as_real(&num),
                           NULL, 0);
      npdf_value_destroy(&num);
      continue;
    }
    /* Unknown element: skip to keep the array well-formed. */
    npdf_parser_unread(p, 1);
    npdf_content_token skip;
    memset(&skip, 0, sizeof(skip));
    if (!npdf_content_next(p, &skip)) {
      npdf_content_token_destroy(&skip);
      return 1;
    }
    npdf_content_token_destroy(&skip);
    if (skip.kind == NPDF_CTOK_EOF) {
      return 1;
    }
  }
}

int npdf_content_next(npdf_parser *p, npdf_content_token *out) {
  memset(out, 0, sizeof(*out));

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
      return 1;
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
    npdf_value num;
    npdf_value_init(&num);
    if (!npdf_parse_number(p, &num)) {
      npdf_value_destroy(&num);
      return 0;
    }
    out->kind = NPDF_CTOK_NUMBER;
    out->number = npdf_value_as_real(&num);
    out->is_integer = num.is_integer;
    if (num.is_integer) {
      out->integer = num.as.integer;
    } else {
      int64_t iv;
      if (!npdf_double_to_int64(num.as.real, &iv)) {
        iv = (num.as.real < 0.0) ? INT64_MIN : INT64_MAX;
      }
      out->integer = iv;
    }
    npdf_value_destroy(&num);
    return 1;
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
  out->op = (const char *)(p->data + start);
  out->op_len = len;
  return 1;
}
