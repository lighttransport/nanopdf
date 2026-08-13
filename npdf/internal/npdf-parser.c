/* SPDX-License-Identifier: Apache-2.0
 * npdf-parser — Pure C11 PDF lexer/parser (ported from src/nanopdf.cc)
 */
#include "npdf-parser.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

static int npdf_parse_object_impl(npdf_parser *p, npdf_value *out);

static int npdf_is_whitespace_char(uint8_t c) {
  return c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f' ||
         c == '\0';
}

static int npdf_is_delimiter_char(uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
         c == '{' || c == '}' || c == '/' || c == '%' || c == '\r' ||
         c == '\n' || c == '\t' || c == '\f' || c == ' ';
}

static int npdf_hex_value(uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  return -1;
}

void npdf_parser_init(npdf_parser *p, const uint8_t *data, size_t size) {
  p->data = data;
  p->size = size;
  p->pos = 0;
  p->depth = 0;
}

int npdf_parser_read(npdf_parser *p, uint8_t *ch) {
  if (p->pos >= p->size) {
    return 0;
  }
  *ch = p->data[p->pos++];
  return 1;
}

int npdf_parser_peek(npdf_parser *p, uint8_t *ch) {
  if (p->pos >= p->size) {
    return 0;
  }
  *ch = p->data[p->pos];
  return 1;
}

void npdf_parser_unread(npdf_parser *p, size_t n) {
  if (n > p->pos) {
    p->pos = 0;
  } else {
    p->pos -= n;
  }
}

int npdf_parser_eof(npdf_parser *p) { return p->pos >= p->size; }

int npdf_parser_read_uint32_ws(npdf_parser *p, uint32_t *out) {
  *out = 0;
  int has_digit = 0;
  for (;;) {
    uint8_t raw;
    if (!npdf_parser_read(p, &raw)) {
      return has_digit;
    }
    if (npdf_is_whitespace_char(raw)) {
      if (has_digit) {
        return 1;
      }
      continue;
    }
    if (!(raw >= '0' && raw <= '9')) {
      if (!has_digit) {
        return 0;
      }
      npdf_parser_unread(p, 1);
      return 1;
    }
    has_digit = 1;
    *out = (*out * 10) + (uint32_t)(raw - '0');
  }
}

int npdf_parser_skip_until_newline(npdf_parser *p) {
  while (!npdf_parser_eof(p)) {
    uint8_t ch;
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch == '\n') {
      return 1;
    }
    if (ch == '\r') {
      uint8_t next;
      if (npdf_parser_read(p, &next) && next != '\n') {
        npdf_parser_unread(p, 1);
      }
      return 1;
    }
  }
  return 1;
}

int npdf_parser_skip_whitespace(npdf_parser *p) {
  for (;;) {
    uint8_t c;
    if (!npdf_parser_peek(p, &c)) {
      return 1;
    }
    if (c == '%') {
      p->pos++;
      if (!npdf_parser_skip_until_newline(p)) {
        return 0;
      }
      continue;
    }
    if (npdf_is_whitespace_char(c)) {
      p->pos++;
      continue;
    }
    break;
  }
  return 1;
}

int npdf_parser_consume_keyword(npdf_parser *p, const char *keyword) {
  for (const char *k = keyword; *k != '\0'; ++k) {
    if (npdf_parser_eof(p)) {
      return 0;
    }
    if (p->data[p->pos++] != (uint8_t)*k) {
      return 0;
    }
  }
  return 1;
}

int npdf_parse_name(npdf_parser *p, char **out) {
  if (!out) {
    return 0;
  }
  *out = NULL;

  /* Growable byte buffer for the decoded name. */
  size_t cap = 32;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) {
    return 0;
  }

  for (;;) {
    uint8_t raw;
    if (!npdf_parser_read(p, &raw)) {
      break;
    }
    if (npdf_is_delimiter_char(raw) || npdf_is_whitespace_char(raw)) {
      npdf_parser_unread(p, 1);
      break;
    }
    if (raw == '#') {
      uint8_t h1, h2;
      if (!npdf_parser_read(p, &h1) || !npdf_parser_read(p, &h2)) {
        free(buf);
        return 0;
      }
      int hi = npdf_hex_value(h1);
      int lo = npdf_hex_value(h2);
      if (hi < 0 || lo < 0) {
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
      buf[len++] = (char)((hi << 4) | lo);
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
    buf[len++] = (char)raw;
  }

  buf[len] = '\0';
  *out = buf;
  return 1;
}

int npdf_parse_string(npdf_parser *p, npdf_value *out) {
  uint8_t first_ch;
  if (!npdf_parser_read(p, &first_ch)) {
    return 0;
  }

  if (first_ch == '(') {
    /* Literal string with nested parens and escapes. */
    size_t cap = 32;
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
          /* Line continuation. If CR followed by LF consume both. */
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
        switch (esc) {
          case 'n':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = '\n';
            break;
          case 'r':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = '\r';
            break;
          case 't':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = '\t';
            break;
          case 'b':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = '\b';
            break;
          case 'f':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = '\f';
            break;
          case '(':
          case ')':
          case '\\':
            if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
            buf[len++] = esc;
            break;
          default:
            if (esc >= '0' && esc <= '7') {
              int octal = esc - '0';
              for (int i = 0; i < 2; ++i) {
                uint8_t next;
                if (!npdf_parser_read(p, &next)) {
                  break;
                }
                if (next >= '0' && next <= '7') {
                  octal = (octal << 3) + (next - '0');
                } else {
                  npdf_parser_unread(p, 1);
                  break;
                }
              }
              if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
              buf[len++] = (uint8_t)(octal & 0xFF);
            } else {
              if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
              buf[len++] = esc;
            }
            break;
        }
        continue;
      }

      if (raw == '(') {
        depth++;
        if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
        buf[len++] = raw;
      } else if (raw == ')') {
        depth--;
        if (depth == 0) {
          break;
        }
        if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
        buf[len++] = raw;
      } else {
        if (len + 1 >= cap) { cap *= 2; buf = (uint8_t*)realloc(buf, cap); if (!buf) return 0; }
        buf[len++] = raw;
      }
    }

    if (!npdf_value_set_string(out, buf, len)) {
      free(buf);
      return 0;
    }
    free(buf);
    return 1;
  }

  if (first_ch == '<') {
    /* Hex string. */
    size_t hex_cap = 32;
    size_t hex_len = 0;
    uint8_t *hex_buffer = (uint8_t *)malloc(hex_cap);
    if (!hex_buffer) {
      return 0;
    }

    for (;;) {
      uint8_t raw;
      if (!npdf_parser_read(p, &raw)) {
        free(hex_buffer);
        return 0;
      }
      if (raw == '>') {
        break;
      }
      if (npdf_is_whitespace_char(raw)) {
        continue;
      }
      int hv = npdf_hex_value(raw);
      if (hv < 0) {
        free(hex_buffer);
        return 0;
      }
      if (hex_len + 1 >= hex_cap) {
        hex_cap *= 2;
        uint8_t *tmp = (uint8_t *)realloc(hex_buffer, hex_cap);
        if (!tmp) {
          free(hex_buffer);
          return 0;
        }
        hex_buffer = tmp;
      }
      hex_buffer[hex_len++] = (uint8_t)hv;
    }

    if (hex_len % 2 == 1) {
      if (hex_len + 1 >= hex_cap) {
        hex_cap *= 2;
        uint8_t *tmp = (uint8_t *)realloc(hex_buffer, hex_cap);
        if (!tmp) {
          free(hex_buffer);
          return 0;
        }
        hex_buffer = tmp;
      }
      hex_buffer[hex_len++] = 0; /* Pad with zero nibble per PDF spec */
    }

    size_t bytes_len = hex_len / 2;
    uint8_t *bytes = (uint8_t *)malloc(bytes_len > 0 ? bytes_len : 1);
    if (!bytes) {
      free(hex_buffer);
      return 0;
    }
    for (size_t i = 0; i < bytes_len; ++i) {
      bytes[i] = (uint8_t)((hex_buffer[i * 2] << 4) | hex_buffer[i * 2 + 1]);
    }
    free(hex_buffer);

    int rc = npdf_value_set_string(out, bytes, bytes_len);
    free(bytes);
    return rc;
  }

  return 0;
}

int npdf_parse_number(npdf_parser *p, npdf_value *out) {
  char token[128];
  size_t token_len = 0;
  int has_digit = 0;

  for (;;) {
    uint8_t raw;
    if (!npdf_parser_read(p, &raw)) {
      break;
    }
    if (npdf_is_delimiter_char(raw)) {
      npdf_parser_unread(p, 1);
      break;
    }
    if (!npdf_is_whitespace_char(raw)) {
      if (token_len + 1 >= sizeof(token)) {
        return 0; /* absurdly long number token */
      }
      token[token_len++] = (char)raw;
      if (raw >= '0' && raw <= '9') {
        has_digit = 1;
      }
    } else {
      break;
    }
  }

  if (token_len == 0 || !has_digit) {
    return 0;
  }
  token[token_len] = '\0';

  /* Detect integer tokens (no '.', 'e' or 'E') so they round-trip exactly. */
  int is_integer = 1;
  for (size_t i = 0; i < token_len; ++i) {
    if (token[i] == '.' || token[i] == 'e' || token[i] == 'E') {
      is_integer = 0;
      break;
    }
  }

  double value = strtod(token, NULL);
  if (is_integer) {
    int64_t iv;
    if (!npdf_double_to_int64(value, &iv)) {
      /* Out-of-range integer token: saturate instead of invoking UB
       * float->int conversion (traps in WASM). */
      iv = (value < 0.0) ? INT64_MIN : INT64_MAX;
    }
    npdf_value_set_integer(out, iv);
  } else {
    npdf_value_set_real(out, value);
  }
  return 1;
}

int npdf_parse_reference(npdf_parser *p, npdf_value *out) {
  char buf[32];
  size_t i = 0;
  uint8_t ch;

  /* Object number: skip leading whitespace, then digits. */
  i = 0;
  for (;;) {
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
      if (i > 0) {
        break;
      }
      continue;
    }
    if (!(ch >= '0' && ch <= '9')) {
      return 0;
    }
    if (i + 1 >= sizeof(buf)) {
      return 0;
    }
    buf[i++] = (char)ch;
  }
  if (i == 0) {
    return 0;
  }
  buf[i] = '\0';
  uint32_t object_number = (uint32_t)strtoul(buf, NULL, 10);

  /* Generation number. */
  i = 0;
  for (;;) {
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') {
      if (i > 0) {
        break;
      }
      continue;
    }
    if (!(ch >= '0' && ch <= '9')) {
      return 0;
    }
    if (i + 1 >= sizeof(buf)) {
      return 0;
    }
    buf[i++] = (char)ch;
  }
  if (i == 0) {
    return 0;
  }
  buf[i] = '\0';
  uint32_t generation = (uint32_t)strtoul(buf, NULL, 10);

  /* Skip whitespace; must be followed by 'R'. */
  for (;;) {
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch != ' ' && ch != '\r' && ch != '\n' && ch != '\t') {
      break;
    }
  }
  if (ch != 'R') {
    return 0;
  }

  npdf_value_set_reference(out, object_number, (uint16_t)generation);
  return 1;
}

int npdf_parse_array(npdf_parser *p, npdf_value *out) {
  if (!out || out->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }

  for (;;) {
    if (!npdf_parser_skip_whitespace(p)) {
      return 0;
    }
    uint8_t ch;
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch == ']') {
      return 1;
    }
    if (ch == '%') {
      if (!npdf_parser_skip_until_newline(p)) {
        return 0;
      }
      continue;
    }
    npdf_parser_unread(p, 1);
    npdf_value value;
    npdf_value_init(&value);
    if (!npdf_parse_object(p, &value)) {
      npdf_value_destroy(&value);
      return 0;
    }
    if (!npdf_value_array_push(out, &value)) {
      npdf_value_destroy(&value);
      return 0;
    }
  }
}

int npdf_parse_dictionary(npdf_parser *p, npdf_value *out) {
  if (!out || out->kind != NPDF_VALUE_DICT) {
    return 0;
  }

  for (;;) {
    if (!npdf_parser_skip_whitespace(p)) {
      return 0;
    }
    uint8_t ch;
    if (!npdf_parser_read(p, &ch)) {
      return 0;
    }
    if (ch == '>') {
      uint8_t next;
      if (!npdf_parser_read(p, &next)) {
        return 0;
      }
      if (next != '>') {
        return 0;
      }
      return 1;
    }
    if (ch == '%') {
      if (!npdf_parser_skip_until_newline(p)) {
        return 0;
      }
      continue;
    }
    if (ch != '/') {
      return 0;
    }

    char *key = NULL;
    if (!npdf_parse_name(p, &key)) {
      return 0;
    }

    npdf_value val;
    npdf_value_init(&val);
    if (!npdf_parse_object(p, &val)) {
      free(key);
      npdf_value_destroy(&val);
      return 0;
    }
    if (!npdf_value_dict_set(out, key, &val)) {
      free(key);
      npdf_value_destroy(&val);
      return 0;
    }
    free(key);
  }
}

int npdf_parse_stream(npdf_parser *p, npdf_value *out) {
  if (!out || out->kind != NPDF_VALUE_DICT) {
    return 0;
  }

  if (!npdf_parser_consume_keyword(p, "stream")) {
    return 0;
  }

  /* Expect CR+LF, just LF, or just CR. */
  uint8_t c;
  if (!npdf_parser_read(p, &c)) {
    return 0;
  }
  if (c == '\r') {
    uint8_t next;
    if (npdf_parser_read(p, &next)) {
      if (next != '\n') {
        npdf_parser_unread(p, 1);
      }
    }
  } else if (c != '\n') {
    return 0;
  }

  /* Get stream length from the dictionary. */
  npdf_value *length_val = npdf_value_dict_get(out, "Length");
  if (!length_val) {
    return 0;
  }

  size_t length = 0;
  if (length_val->kind == NPDF_VALUE_NUMBER) {
    if (!npdf_double_to_size_t(npdf_value_as_real(length_val), &length)) {
      /* Negative, NaN, Inf, or beyond size_t: reject. */
      return 0;
    }
  } else if (length_val->kind == NPDF_VALUE_REFERENCE) {
    /* Indirect Length: scan forward for "endstream" to find the real size.
     * Bound the scan so a pathological number of indirect-length streams
     * cannot cause quadratic CPU work. */
    size_t stream_start = p->pos;
    size_t remaining = p->size - stream_start;
    const char *endstream_kw = "endstream";
    const size_t endstream_len = 9;
    const size_t max_scan = (remaining < (64u << 20)) ? remaining : (64u << 20);

    for (size_t i = 0; i + endstream_len <= max_scan; ++i) {
      if (memcmp(p->data + stream_start + i, endstream_kw, endstream_len) == 0) {
        if (i > 0) {
          uint8_t before = p->data[stream_start + i - 1];
          if (before == '\n' || before == '\r') {
            length = i - 1;
            if (length > 0 &&
                p->data[stream_start + length - 1] == '\r' && before == '\n') {
              length--;
            }
            break;
          }
        }
      }
    }
    if (length == 0) {
      return 0;
    }
  } else {
    return 0;
  }

  /* Move the dict out, read the raw bytes, then rebuild as a stream. */
  npdf_value dict_val;
  npdf_value_init(&dict_val);
  npdf_value_move(&dict_val, out);

  if (length > p->size - p->pos) {
    npdf_value_destroy(&dict_val);
    return 0;
  }
  uint8_t *data = (uint8_t *)malloc(length > 0 ? length : 1);
  if (!data) {
    npdf_value_destroy(&dict_val);
    return 0;
  }
  if (length > 0) {
    memcpy(data, p->data + p->pos, length);
    p->pos += length;
  }

  npdf_value_set_stream(out, &dict_val, data, length);

  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }
  if (!npdf_parser_consume_keyword(p, "endstream")) {
    return 0;
  }
  return 1;
}

int npdf_parse_object(npdf_parser *p, npdf_value *out) {
  if (!out) {
    return 0;
  }
  if (p->depth >= NPDF_MAX_PARSE_DEPTH) {
    /* Deeply nested attacker input must fail instead of exhausting the stack. */
    return 0;
  }
  p->depth++;
  int rc = npdf_parse_object_impl(p, out);
  p->depth--;
  return rc;
}

static int npdf_parse_object_impl(npdf_parser *p, npdf_value *out) {
  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }

  uint8_t ch;
  if (!npdf_parser_read(p, &ch)) {
    return 0;
  }

  if (ch == '<') {
    uint8_t peek;
    if (!npdf_parser_read(p, &peek)) {
      return 0;
    }
    if (peek == '<') {
      npdf_value_set_dict(out);
      if (!npdf_parse_dictionary(p, out)) {
        return 0;
      }
      size_t pos_after_dict = p->pos;
      if (!npdf_parser_skip_whitespace(p)) {
        return 0;
      }
      size_t stream_pos = p->pos;
      int is_stream = 0;
      if (p->size - stream_pos >= 6) {
        is_stream = memcmp(p->data + stream_pos, "stream", 6) == 0;
      }
      p->pos = stream_pos;
      if (is_stream) {
        return npdf_parse_stream(p, out);
      }
      p->pos = pos_after_dict;
      return 1;
    } else {
      npdf_parser_unread(p, 2);
      return npdf_parse_string(p, out);
    }
  } else if (ch == '(') {
    npdf_parser_unread(p, 1);
    return npdf_parse_string(p, out);
  } else if (ch == '[') {
    npdf_value_set_array(out);
    return npdf_parse_array(p, out);
  } else if (ch == '/') {
    char *name = NULL;
    if (!npdf_parse_name(p, &name)) {
      return 0;
    }
    int rc = npdf_value_set_name(out, name);
    free(name);
    return rc;
  } else if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
    npdf_parser_unread(p, 1);
    size_t saved_pos = p->pos;
    if (npdf_parse_reference(p, out)) {
      return 1;
    }
    p->pos = saved_pos;
    return npdf_parse_number(p, out);
  } else if (ch == 't') {
    if (!npdf_parser_consume_keyword(p, "rue")) {
      return 0;
    }
    /* Ensure token delimiter. */
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) {
      return 0;
    }
    npdf_value_set_bool(out, 1);
    return 1;
  } else if (ch == 'f') {
    if (!npdf_parser_consume_keyword(p, "alse")) {
      return 0;
    }
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) {
      return 0;
    }
    npdf_value_set_bool(out, 0);
    return 1;
  } else if (ch == 'n') {
    if (!npdf_parser_consume_keyword(p, "ull")) {
      return 0;
    }
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) {
      return 0;
    }
    npdf_value_set_null(out);
    return 1;
  }

  return 0;
}

int npdf_parse_indirect_object(npdf_parser *p, npdf_value *out) {
  if (!out) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }

  uint32_t obj_num = 0;
  if (!npdf_parser_read_uint32_ws(p, &obj_num)) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }
  uint32_t gen_num = 0;
  if (!npdf_parser_read_uint32_ws(p, &gen_num)) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }
  if (!npdf_parser_consume_keyword(p, "obj")) {
    return 0;
  }

  npdf_value value;
  npdf_value_init(&value);
  if (!npdf_parse_object(p, &value)) {
    npdf_value_destroy(&value);
    return 0;
  }
  if (!npdf_parser_skip_whitespace(p)) {
    npdf_value_destroy(&value);
    return 0;
  }
  if (!npdf_parser_consume_keyword(p, "endobj")) {
    npdf_value_destroy(&value);
    return 0;
  }

  npdf_value_move(out, &value);
  out->object_number = obj_num;
  out->generation = (uint16_t)gen_num;
  return 1;
}
