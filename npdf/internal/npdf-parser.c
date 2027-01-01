/* SPDX-License-Identifier: Apache-2.0
 * npdf-parser — Pure C11 PDF lexer/parser (ported from src/nanopdf.cc)
 */
#include "npdf-parser.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "npdf-text-util.h"

static const uint8_t *__bidi_indexable npdf_parser_data(const npdf_parser *p) {
  __unsafe { return p->data; }
}

const uint8_t *__bidi_indexable npdf_parser_bytes(const npdf_parser *p) {
  return npdf_parser_data(p);
}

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

void npdf_parser_init(npdf_parser *p, const uint8_t *__counted_by(size) data, size_t size) {
  /* An empty buffer is stored as NULL: a zero-length counted pointer cannot
   * become an (element-pointing) unchecked pointer. size 0 keeps it unread. */
  p->size = size;
  p->data = p->data;
  p->data = size ? data : NULL;
  p->size = p->size;
  p->pos = 0;
  p->depth = 0;
  p->borrow_stream_data = 0;
  p->stream_start = 0;
}

int npdf_parser_read(npdf_parser *p, uint8_t *ch) {
  if (p->pos >= p->size) {
    return 0;
  }
  *ch = npdf_parser_data(p)[p->pos++];
  return 1;
}

int npdf_parser_peek(npdf_parser *p, uint8_t *ch) {
  if (p->pos >= p->size) {
    return 0;
  }
  *ch = npdf_parser_data(p)[p->pos];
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
    if (npdf_parser_data(p)[p->pos++] != (uint8_t)*k) {
      return 0;
    }
  }
  return 1;
}

int npdf_parse_name(npdf_parser *p, npdf_name_out *out) {
  if (!out) {
    return 0;
  }
  free(_Take(out->name));
  size_t start = p->pos;
  size_t cursor = start;
  size_t decoded_len = 0;

  /* First validate and measure directly in the input. Names become retained
   * dictionary keys/values, so allocating their exact size avoids preserving
   * geometric-buffer slack for the document lifetime. */
  while (cursor < p->size) {
    uint8_t raw = npdf_parser_data(p)[cursor];
    if (npdf_is_delimiter_char(raw) || npdf_is_whitespace_char(raw)) break;
    if (raw == '#') {
      if (p->size - cursor < 3 ||
          npdf_hex_value(npdf_parser_data(p)[cursor + 1]) < 0 ||
          npdf_hex_value(npdf_parser_data(p)[cursor + 2]) < 0) {
        return 0;
      }
      cursor += 3;
    } else {
      ++cursor;
    }
    if (decoded_len == SIZE_MAX) return 0;
    ++decoded_len;
  }
  if (decoded_len == SIZE_MAX) return 0;
  npdf_buffer buf = {0};
  size_t src = start;
  while (src < cursor) {
    uint8_t raw = npdf_parser_data(p)[src++];
    char ch;
    if (raw == '#') {
      int hi = npdf_hex_value(npdf_parser_data(p)[src++]);
      int lo = npdf_hex_value(npdf_parser_data(p)[src++]);
      ch = (char)((hi << 4) | lo);
    } else {
      ch = (char)raw;
    }
    if (!npdf_buffer_append(&buf, &ch, 1)) {
      npdf_buffer_destroy(&buf);
      return 0;
    }
  }
  p->pos = cursor;
  out->name = npdf_buffer_take(&buf);
  return out->name != NULL;
}

int npdf_parse_string(npdf_parser *p, npdf_value *out) {
  uint8_t first_ch;
  if (!npdf_parser_read(p, &first_ch)) {
    return 0;
  }

  if (first_ch == '(') {
    /* Literal string with nested parens and escapes. */
    npdf_buffer buf = {0};
    int depth = 1;
    for (;;) {
      uint8_t raw;
      if (!npdf_parser_read(p, &raw)) {
        npdf_buffer_destroy(&buf);
        return 0;
      }
      if (raw == '\\') {
        uint8_t esc;
        if (!npdf_parser_read(p, &esc)) {
          npdf_buffer_destroy(&buf);
          return 0;
        }
        if (esc == '\r' || esc == '\n') {
          if (esc == '\r') {
            uint8_t next;
            if (npdf_parser_read(p, &next) && next != '\n') {
              npdf_parser_unread(p, 1);
            }
          }
          continue;
        }
        uint8_t ch = esc;
        switch (esc) {
          case 'n': ch = '\n'; break;
          case 'r': ch = '\r'; break;
          case 't': ch = '\t'; break;
          case 'b': ch = '\b'; break;
          case 'f': ch = '\f'; break;
          case '(':
          case ')':
          case '\\':
            ch = esc;
            break;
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
              ch = (uint8_t)(octal & 0xFF);
            }
            break;
        }
        if (!npdf_buffer_append(&buf, &ch, 1)) {
          npdf_buffer_destroy(&buf);
          return 0;
        }
        continue;
      }
      if (raw == '(') {
        depth++;
      } else if (raw == ')') {
        depth--;
        if (depth == 0) break;
      }
      if (!npdf_buffer_append(&buf, &raw, 1)) {
        npdf_buffer_destroy(&buf);
        return 0;
      }
    }
    const uint8_t *data = npdf_bytes_view(buf.data, buf.size);
    int rc = npdf_value_set_string(out, data, buf.size);
    npdf_buffer_destroy(&buf);
    return rc;
  }

  if (first_ch == '<') {
    /* Hex string; an odd final nibble is padded with zero. */
    npdf_buffer buf = {0};
    int have_nibble = 0;
    uint8_t nibble = 0;
    for (;;) {
      uint8_t raw;
      if (!npdf_parser_read(p, &raw)) {
        npdf_buffer_destroy(&buf);
        return 0;
      }
      if (raw == '>') break;
      if (npdf_is_whitespace_char(raw)) continue;
      int hv = npdf_hex_value(raw);
      if (hv < 0) {
        npdf_buffer_destroy(&buf);
        return 0;
      }
      if (!have_nibble) {
        nibble = (uint8_t)hv;
        have_nibble = 1;
      } else {
        uint8_t byte = (uint8_t)((nibble << 4) | hv);
        if (!npdf_buffer_append(&buf, &byte, 1)) {
          npdf_buffer_destroy(&buf);
          return 0;
        }
        have_nibble = 0;
      }
    }
    if (have_nibble) {
      uint8_t byte = (uint8_t)(nibble << 4);
      if (!npdf_buffer_append(&buf, &byte, 1)) {
        npdf_buffer_destroy(&buf);
        return 0;
      }
    }
    const uint8_t *data = npdf_bytes_view(buf.data, buf.size);
    int rc = npdf_value_set_string(out, data, buf.size);
    npdf_buffer_destroy(&buf);
    return rc;
  }

  return 0;
}

int npdf_parse_number_scalar(npdf_parser *p, double *out_value,
                             int *out_is_integer, int64_t *out_integer) {
  if (!p || !out_value || !out_is_integer || !out_integer) return 0;
  char token[128];
  size_t token_len = 0;
  int has_digit = 0;

  while (p->pos < p->size) {
    uint8_t raw = npdf_parser_data(p)[p->pos];
    if (npdf_is_delimiter_char(raw)) {
      break;
    }
    ++p->pos;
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

  if (is_integer) {
    size_t i = 0;
    int negative = 0;
    uint64_t magnitude = 0;
    int valid = 1;
    if (token[i] == '+' || token[i] == '-') {
      negative = token[i] == '-';
      ++i;
    }
    if (i == token_len) valid = 0;
    for (; valid && i < token_len; ++i) {
      unsigned digit = (unsigned)(token[i] - '0');
      if (digit > 9 || magnitude > (UINT64_MAX - digit) / 10) {
        valid = 0;
        break;
      }
      magnitude = magnitude * 10 + digit;
    }
    if (valid) {
      uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1u : 0u);
      if (magnitude <= limit) {
        int64_t iv;
        if (negative) {
          iv = magnitude == (uint64_t)INT64_MAX + 1u
                   ? INT64_MIN
                   : -(int64_t)magnitude;
        } else {
          iv = (int64_t)magnitude;
        }
        *out_value = (double)iv;
        *out_is_integer = 1;
        *out_integer = iv;
        return 1;
      }
    }
    double value = strtod(token, NULL);
    int64_t iv;
    if (!npdf_double_to_int64(value, &iv)) {
      iv = value < 0.0 ? INT64_MIN : INT64_MAX;
    }
    *out_value = (double)iv;
    *out_is_integer = 1;
    *out_integer = iv;
    return 1;
  }

  /* PDF real numbers are normally short fixed-point decimals. With at most
   * 15 digits, both the numerator and decimal scale are exact doubles, so one
   * division produces the correctly rounded result without locale machinery. */
  size_t i = 0;
  int negative = 0;
  if (token[i] == '+' || token[i] == '-') {
    negative = token[i] == '-';
    ++i;
  }
  uint64_t magnitude = 0;
  unsigned digit_count = 0;
  unsigned fractional_digits = 0;
  int saw_dot = 0;
  int valid_decimal = i < token_len;
  for (; valid_decimal && i < token_len; ++i) {
    if (token[i] == '.' && !saw_dot) {
      saw_dot = 1;
      continue;
    }
    unsigned digit = (unsigned)(token[i] - '0');
    if (digit > 9 || digit_count >= 15) {
      valid_decimal = 0;
      break;
    }
    magnitude = magnitude * 10 + digit;
    ++digit_count;
    if (saw_dot) ++fractional_digits;
  }
  if (valid_decimal && saw_dot && digit_count > 0) {
    uint64_t scale = 1;
    for (unsigned n = 0; n < fractional_digits; ++n) scale *= 10;
    double value = (double)magnitude / (double)scale;
    value = negative ? -value : value;
    *out_value = value;
    *out_is_integer = 0;
    if (!npdf_double_to_int64(value, out_integer))
      *out_integer = value < 0.0 ? INT64_MIN : INT64_MAX;
    return 1;
  }

  *out_value = strtod(token, NULL);
  *out_is_integer = 0;
  if (!npdf_double_to_int64(*out_value, out_integer))
    *out_integer = *out_value < 0.0 ? INT64_MIN : INT64_MAX;
  return 1;
}

int npdf_parse_number(npdf_parser *p, npdf_value *out) {
  double value;
  int is_integer;
  int64_t integer;
  if (!out ||
      !npdf_parse_number_scalar(p, &value, &is_integer, &integer)) return 0;
  if (is_integer)
    npdf_value_set_integer(out, integer);
  else
    npdf_value_set_real(out, value);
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

#define NPDF_PARSE_DICT_INDEX_THRESHOLD 64u

static uint32_t npdf_parse_dict_key_hash(const char *__null_terminated key) {
  uint32_t hash = 2166136261u;
  const unsigned char *cursor = (const unsigned char *)key;
  while (*cursor) {
    hash ^= *cursor++;
    hash *= 16777619u;
  }
  return hash;
}

typedef struct {
  uint32_t *_Nullable _Owned __counted_by_or_null(capacity) slots;
  size_t capacity;
} npdf_dict_index;

static int npdf_parse_dict_index_rebuild(npdf_dict_index *idx,
                                         const npdf_value *dict,
                                         size_t minimum_capacity) {
  size_t capacity = 128;
  size_t count = npdf_value_dict_length(dict);
  const npdf_dict_entry *__bidi_indexable entries = npdf_value_dict_entries(dict);
  if (!entries) return count == 0;
  while (capacity < minimum_capacity) {
    if (capacity > SIZE_MAX / 2) return 0;
    capacity *= 2;
  }
  if (count >= UINT32_MAX || capacity > SIZE_MAX / sizeof(uint32_t)) return 0;
  uint32_t *slots = (uint32_t *)calloc(capacity, sizeof(uint32_t));
  if (!slots) return 0;
  for (size_t i = 0; i < count; ++i) {
    size_t slot = (size_t)entries[i].key_hash & (capacity - 1);
    while (slots[slot]) slot = (slot + 1) & (capacity - 1);
    slots[slot] = (uint32_t)i + 1u;
  }
  free(_Take(idx->slots));
  idx->capacity = capacity;
  idx->slots = slots;
  return 1;
}

static size_t npdf_parse_dict_index_find(
    const uint32_t *__counted_by(capacity) slots, size_t capacity,
    const npdf_value *dict, const char *__null_terminated key, uint32_t hash) {
  const npdf_dict_entry *__bidi_indexable entries = npdf_value_dict_entries(dict);
  if (!entries) return SIZE_MAX;
  size_t slot = (size_t)hash & (capacity - 1);
  for (size_t probes = 0; probes < capacity; ++probes) {
    uint32_t indexed = slots[slot];
    if (!indexed) return SIZE_MAX;
    size_t ei = (size_t)indexed - 1u;
    const npdf_dict_entry *e = &entries[ei];
    if (e->key_hash == hash) {
      const char *_Nullable __null_terminated entry_key = e->key;
      if (entry_key && strcmp(entry_key, key) == 0) {
        return ei;
      }
    }
    slot = (slot + 1) & (capacity - 1);
  }
  return SIZE_MAX;
}

static void npdf_parse_dict_index_insert(
    uint32_t *__counted_by(capacity) slots, size_t capacity, uint32_t hash,
    size_t entry_index) {
  size_t slot = (size_t)hash & (capacity - 1);
  while (slots[slot]) slot = (slot + 1) & (capacity - 1);
  slots[slot] = (uint32_t)entry_index + 1u;
}

int npdf_parse_dictionary(npdf_parser *p, npdf_value *out) {
  npdf_dict_index idx = {0};
  if (!out || out->kind != NPDF_VALUE_DICT) {
    return 0;
  }

  for (;;) {
    if (!npdf_parser_skip_whitespace(p)) {
      free(_Take(idx.slots));
      return 0;
    }
    uint8_t ch;
    if (!npdf_parser_read(p, &ch)) {
      free(_Take(idx.slots));
      return 0;
    }
    if (ch == '>') {
      uint8_t next;
      if (!npdf_parser_read(p, &next)) {
        free(_Take(idx.slots));
        return 0;
      }
      if (next != '>') {
        free(_Take(idx.slots));
        return 0;
      }
      free(_Take(idx.slots));
      return 1;
    }
    if (ch == '%') {
      if (!npdf_parser_skip_until_newline(p)) {
        free(_Take(idx.slots));
        return 0;
      }
      continue;
    }
    if (ch != '/') {
      free(_Take(idx.slots));
      return 0;
    }

    npdf_name_out key_out = {0};
    if (!npdf_parse_name(p, &key_out)) {
      free(_Take(key_out.name));
      free(_Take(idx.slots));
      return 0;
    }
    if (!key_out.name) {
      free(_Take(key_out.name));
      free(_Take(idx.slots));
      return 0;
    }
    char *_Owned _Nullable __null_terminated key = _Take(key_out.name);
    if (!key) {
      free(_Take(idx.slots));
      return 0;
    }

    npdf_value val;
    npdf_value_init(&val);
    if (!npdf_parse_object(p, &val)) {
      free(_Take(key));
      npdf_value_destroy(&val);
      free(_Take(idx.slots));
      return 0;
    }

    size_t count = npdf_value_dict_length(out);
    if (!idx.slots && count >= NPDF_PARSE_DICT_INDEX_THRESHOLD) {
      size_t desired = count <= SIZE_MAX / 2 ? count * 2 : SIZE_MAX;
      (void)npdf_parse_dict_index_rebuild(&idx, out, desired);
    }
    if (idx.slots) {
      uint32_t hash = npdf_parse_dict_key_hash(key);
      size_t existing = npdf_parse_dict_index_find(
          idx.slots, idx.capacity, out, key, hash);
      if (existing != SIZE_MAX) {
        if (!out->dict.entries) {
          free(_Take(key));
          npdf_value_destroy(&val);
          continue;
        }
        npdf_value_destroy(&out->dict.entries[existing].value);
        npdf_value_move(&out->dict.entries[existing].value, &val);
        free(_Take(key));
        continue;
      }
      if (count + 1 > idx.capacity - idx.capacity / 4) {
        size_t grown_capacity = idx.capacity <= SIZE_MAX / 2
                                    ? idx.capacity * 2
                                    : SIZE_MAX;
        if (grown_capacity == SIZE_MAX ||
            !npdf_parse_dict_index_rebuild(&idx, out, grown_capacity)) {
          free(_Take(idx.slots));
          idx.capacity = 0;
          idx.slots = NULL;
        }
      }
      if (idx.slots) {
        if (!npdf_value_dict_append_owned(out, key, &val)) {
          npdf_value_destroy(&val);
          free(_Take(idx.slots));
          return 0;
        }
        npdf_parse_dict_index_insert(idx.slots, idx.capacity, hash, count);
        continue;
      }
    }
    if (!npdf_value_dict_set_owned(out, key, &val)) {
      npdf_value_destroy(&val);
      free(_Take(idx.slots));
      return 0;
    }
  }
}

/* Whether a stream whose data starts here can be `length` bytes long. */
static int npdf_stream_ends_after(const npdf_parser *p, size_t length) {
  if (length > p->size - p->pos) return 0;
  npdf_parser q;
  npdf_parser_init(&q, npdf_parser_data(p), p->size);
  q.pos = p->pos + length;
  if (!npdf_parser_skip_whitespace(&q)) return 0;
  const size_t at = q.pos;
  if (npdf_parser_consume_keyword(&q, "endstream")) return 1;
  q.pos = at;
  return npdf_parser_consume_keyword(&q, "endobj");
}

/* Find the length of the stream data that starts here by the next "endstream" on a
 * new line. If there is none at all the file is cut off, and so is the stream. The search is bounded, so that many such streams stay affordable. */
static int npdf_find_stream_end(const npdf_parser *p, size_t *length) {
  const uint8_t *__bidi_indexable d = npdf_parser_data(p) + p->pos;
  const size_t left = p->size - p->pos, most = (size_t)64 << 20;
  const size_t n = left < most ? left : most;
  int any = 0;
  for (size_t i = 0; i + 9 <= n; ++i) {
    if (d[i] != 'e' || npdf_memcmp_bytes(d + i, "endstream", 9) != 0) continue;
    any = 1;
    if (i > 0 && d[i - 1] != '\n' && d[i - 1] != '\r') continue;
    size_t end = i > 0 ? i - 1 : 0;
    if (end > 0 && d[end] == '\n' && d[end - 1] == '\r') --end;
    *length = end;
    return 1;
  }
  *length = left;
  return !any && n == left;
}

__unsafe int npdf_parse_stream(npdf_parser *p, npdf_value *out) {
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

  /* An indirect length is left to the caller; one that is wrong or missing is of no
   * use. In both cases look for the end. */
  const npdf_value *length_val = npdf_value_dict_get(out, "Length");
  size_t length = 0;
  if (!(length_val && length_val->kind == NPDF_VALUE_NUMBER &&
        npdf_double_to_size_t(npdf_value_as_real(length_val), &length) &&
        npdf_stream_ends_after(p, length)) &&
      !npdf_find_stream_end(p, &length))
    return 0;

  /* Move the dict out, read the raw bytes, then rebuild as a stream. */
  npdf_value dict_val;
  npdf_value_init(&dict_val);
  npdf_value_move(&dict_val, out);

  if (length > p->size - p->pos) {
    npdf_value_destroy(&dict_val);
    return 0;
  }
  p->stream_start = p->pos;
  uint8_t *data;
  if (p->borrow_stream_data) {
    __unsafe { data = npdf_mut_bytes_view((void * _Unchecked)(npdf_parser_data(p) + p->pos), length); }
  } else {
    data = (uint8_t *)malloc(length > 0 ? length : 1);
    if (!data) {
      npdf_value_destroy(&dict_val);
      return 0;
    }
    if (length > 0) npdf_memcpy_bytes(data, npdf_parser_data(p) + p->pos, length);
  }
  p->pos += length;

  npdf_value_set_stream(out, &dict_val, data, length);
  if (p->borrow_stream_data)
    out->flags |= NPDF_VALUE_FLAG_BORROWED_STREAM_DATA;

  if (!npdf_parser_skip_whitespace(p)) {
    return 0;
  }
  /* Only "endobj", or the end of a cut-off file, can follow instead. */
  const size_t after = p->pos;
  if (!npdf_parser_consume_keyword(p, "endstream")) p->pos = after;
  return 1;
}

/* One scalar object. Called only by the iterative loop below. */
static int npdf_parse_scalar(npdf_parser *p, uint8_t ch, npdf_value *out) {
  if (ch == '<') {
    uint8_t peek;
    if (!npdf_parser_read(p, &peek)) return 0;
    if (peek != '<') {
      npdf_parser_unread(p, 2);
      return npdf_parse_string(p, out);
    }
    /* Both '<' bytes are consumed; the caller opens a dictionary frame. */
    return -1;
  } else if (ch == '(') {
    npdf_parser_unread(p, 1);
    return npdf_parse_string(p, out);
  } else if (ch == '/') {
    npdf_name_out name_out = {0};
    if (!npdf_parse_name(p, &name_out)) {
      { char *_Owned _Nullable tmp = _Take(name_out.name); free(tmp); }
      return 0;
    }
    char *_Owned _Nullable __null_terminated name = _Take(name_out.name);
    return npdf_value_set_name_owned(out, name);
  } else if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
    npdf_parser_unread(p, 1);
    size_t saved_pos = p->pos;
    if (npdf_parse_reference(p, out)) return 1;
    p->pos = saved_pos;
    return npdf_parse_number(p, out);
  } else if (ch == 't') {
    if (!npdf_parser_consume_keyword(p, "rue")) return 0;
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) return 0;
    npdf_value_set_bool(out, 1);
    return 1;
  } else if (ch == 'f') {
    if (!npdf_parser_consume_keyword(p, "alse")) return 0;
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) return 0;
    npdf_value_set_bool(out, 0);
    return 1;
  } else if (ch == 'n') {
    if (!npdf_parser_consume_keyword(p, "ull")) return 0;
    uint8_t d;
    if (npdf_parser_peek(p, &d) && !npdf_is_delimiter_char(d)) return 0;
    npdf_value_set_null(out);
    return 1;
  }
  return 0;
}

typedef struct {
  npdf_value value;
  char *_Nullable _Owned __null_terminated key;
  npdf_dict_index idx;
  int is_dict;
  int expect_key;
} npdf_parse_frame;

static void npdf_parse_frame_clear(npdf_parse_frame *_Empties f) {
  npdf_value_destroy(&f->value);
  free(_Take(f->key));
  free(_Take(f->idx.slots));
  _Set(f->idx.slots, f->idx.capacity, NULL, 0);
  f->is_dict = 0;
  f->expect_key = 0;
}

/* Parse one complete object without recursion. Containers are held in a
 * heap frame stack; the same grammar and stream handling as before. */
int npdf_parse_object(npdf_parser *p, npdf_value *out) {
  if (!p || !out) return 0;
  if (p->depth >= NPDF_MAX_PARSE_DEPTH) return 0;
  size_t depth_cap = NPDF_MAX_PARSE_DEPTH - p->depth;
  size_t frame_bytes = depth_cap * sizeof(npdf_parse_frame);
  uint8_t *_Owned _Nullable frame_raw = (uint8_t *)calloc(1, frame_bytes);
  if (!frame_raw) return 0;
  npdf_parse_frame *__bidi_indexable frames = NULL;
  __unsafe {
    frames = NPDF_VIEW(npdf_parse_frame *, frame_raw, depth_cap);
  }
  size_t nf = 0;
  npdf_value result;
  npdf_value_init(&result);
  int have_result = 0;
  int want_value = 0;
  int ok = 1;

  for (;;) {
    int need_value =
        !have_result &&
        (nf == 0 || want_value ||
         (frames[nf - 1].is_dict && !frames[nf - 1].expect_key));
    if (ok && need_value) {
      want_value = 0;
      if (!npdf_parser_skip_whitespace(p)) {
        ok = 0;
      } else {
        uint8_t ch = 0;
        if (!npdf_parser_read(p, &ch)) {
          ok = 0;
        } else if (ch == '[') {
          if (nf >= depth_cap) {
            ok = 0;
          } else {
            npdf_parse_frame *f = &frames[nf++];
            f->is_dict = 0;
            f->expect_key = 0;
            npdf_value_init(&f->value);
            npdf_value_set_array(&f->value);
            have_result = 0;
          }
        } else {
          int rc = npdf_parse_scalar(p, ch, &result);
          if (rc < 0) {
            /* "<<" starts a dictionary frame. */
            if (nf >= depth_cap) {
              ok = 0;
            } else {
              npdf_parse_frame *f = &frames[nf++];
            f->is_dict = 1;
            f->expect_key = 1;
              npdf_value_init(&f->value);
              npdf_value_set_dict(&f->value);
            }
          } else if (rc == 0) {
            ok = 0;
          } else {
            have_result = 1;
          }
        }
      }
    }

    if (!ok) break;

    if (have_result) {
      if (nf == 0) {
        npdf_value_move(out, &result);
        ok = 1;
        break;
      }
      npdf_parse_frame *f = &frames[nf - 1];
      if (!f->is_dict) {
        if (!npdf_value_array_push(&f->value, &result)) {
          ok = 0;
          break;
        }
        have_result = 0;
      } else {
        if (!f->key) {
          ok = 0;
          break;
        }
        /* Fast dictionary insert with a collision index, matching the
         * recursive parser's duplicate handling. */
        size_t count = npdf_value_dict_length(&f->value);
        if (!f->idx.slots && count >= NPDF_PARSE_DICT_INDEX_THRESHOLD) {
          size_t desired = count <= SIZE_MAX / 2 ? count * 2 : SIZE_MAX;
          (void)npdf_parse_dict_index_rebuild(&f->idx, &f->value, desired);
        }
        char *_Owned _Nullable __null_terminated key = _Take(f->key);
        if (!key) {
          ok = 0;
          break;
        }
        if (f->idx.slots) {
          uint32_t hash = npdf_parse_dict_key_hash(key);
          size_t existing = npdf_parse_dict_index_find(
              f->idx.slots, f->idx.capacity, &f->value, key, hash);
          if (existing != SIZE_MAX) {
            if (!f->value.dict.entries) {
              free(key);
              npdf_value_destroy(&result);
              have_result = 0;
              continue;
            }
            npdf_value_destroy(&f->value.dict.entries[existing].value);
            npdf_value_move(&f->value.dict.entries[existing].value, &result);
            free(key);
            f->expect_key = 1;
            have_result = 0;
            continue;
          }
          if (count + 1 > f->idx.capacity - f->idx.capacity / 4) {
            size_t grown_capacity =
                f->idx.capacity <= SIZE_MAX / 2 ? f->idx.capacity * 2 : SIZE_MAX;
            if (grown_capacity == SIZE_MAX ||
                !npdf_parse_dict_index_rebuild(&f->idx, &f->value, grown_capacity)) {
              free(_Take(f->idx.slots));
              _Set(f->idx.slots, f->idx.capacity, NULL, 0);
            }
          }
          if (f->idx.slots) {
            if (!npdf_value_dict_append_owned(&f->value, key, &result)) {
              npdf_value_destroy(&result);
              ok = 0;
              break;
            }
            npdf_parse_dict_index_insert(f->idx.slots, f->idx.capacity, hash, count);
            f->expect_key = 1;
            have_result = 0;
            continue;
          }
        }
        if (!npdf_value_dict_set_owned(&f->value, key, &result)) {
          npdf_value_destroy(&result);
          ok = 0;
          break;
        }
        f->expect_key = 1;
        have_result = 0;
      }
      continue;
    }

    /* No result yet: advance the top container. */
    if (nf == 0) {
      /* initial state: parse a value */
      continue;
    }
    npdf_parse_frame *f = &frames[nf - 1];
    if (!f->is_dict) {
      if (!npdf_parser_skip_whitespace(p)) {
        ok = 0;
        break;
      }
      uint8_t ch = 0;
      if (!npdf_parser_read(p, &ch)) {
        ok = 0;
        break;
      }
      if (ch == ']') {
        npdf_value_move(&result, &f->value);
        npdf_parse_frame_clear(f);
        have_result = 1;
        nf--;
      } else if (ch == '%') {
        if (!npdf_parser_skip_until_newline(p)) {
          ok = 0;
          break;
        }
      } else {
        npdf_parser_unread(p, 1);
        want_value = 1;
      }
      continue;
    }
    /* dictionary */
    if (f->expect_key) {
      if (!npdf_parser_skip_whitespace(p)) {
        ok = 0;
        break;
      }
      uint8_t ch = 0;
      if (!npdf_parser_read(p, &ch)) {
        ok = 0;
        break;
      }
      if (ch == '>') {
        uint8_t next = 0;
        if (!npdf_parser_read(p, &next) || next != '>') {
          ok = 0;
          break;
        }
        free(_Take(f->idx.slots));
        npdf_value_move(&result, &f->value);
        npdf_parse_frame_clear(f);
        nf--;
        /* A dictionary value may be followed by stream data. */
        size_t pos_after_dict = p->pos;
        if (!npdf_parser_skip_whitespace(p)) {
          ok = 0;
          break;
        }
        size_t stream_pos = p->pos;
        int is_stream = 0;
        if (p->size - stream_pos >= 6 &&
            npdf_memcmp_bytes(npdf_parser_data(p) + stream_pos, "stream", 6) == 0) {
          is_stream = 1;
        }
        p->pos = stream_pos;
        if (is_stream) {
          if (!npdf_parse_stream(p, &result)) {
            ok = 0;
            break;
          }
        } else {
          p->pos = pos_after_dict;
        }
        have_result = 1;
      } else if (ch == '%') {
        if (!npdf_parser_skip_until_newline(p)) {
          ok = 0;
          break;
        }
      } else if (ch == '/') {
        npdf_name_out key_out = {0};
        if (!npdf_parse_name(p, &key_out) || !key_out.name) {
          free(_Take(key_out.name));
          ok = 0;
          break;
        }
        free(_Take(f->key));
        f->key = _Take(key_out.name);
        f->expect_key = 0;
      } else {
        ok = 0;
        break;
      }
      continue;
    }
    /* expect a dictionary value */
    {
      if (!npdf_parser_skip_whitespace(p)) {
        ok = 0;
        break;
      }
      uint8_t ch = 0;
      if (!npdf_parser_read(p, &ch)) {
        ok = 0;
        break;
      }
      if (ch == '[') {
        if (nf >= depth_cap) {
          ok = 0;
        } else {
          npdf_parse_frame *g = &frames[nf++];
            g->is_dict = 0;
            g->expect_key = 0;
          npdf_value_init(&g->value);
          npdf_value_set_array(&g->value);
        }
      } else {
        int rc = npdf_parse_scalar(p, ch, &result);
        if (rc < 0) {
          if (nf >= depth_cap) {
            ok = 0;
          } else {
            npdf_parse_frame *g = &frames[nf++];
            g->is_dict = 1;
            g->expect_key = 1;
            npdf_value_init(&g->value);
            npdf_value_set_dict(&g->value);
          }
        } else if (rc == 0) {
          ok = 0;
        } else {
          have_result = 1;
          f->expect_key = 1;
        }
      }
    }
  }

  for (size_t i = 0; i < depth_cap; ++i) {
    npdf_parse_frame_clear(&frames[i]);
  }
  npdf_value_destroy(&result);
  free(_Take(frame_raw));
  return ok;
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
