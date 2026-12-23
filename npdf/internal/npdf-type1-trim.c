/* SPDX-License-Identifier: Apache-2.0
 * npdf-type1-trim.c — remove unused glyphs from a Type 1 font program
 *
 * The program is a clear part up to "eexec" and an encrypted one, which holds
 * the subroutines and glyphs as individually encrypted strings. What stays is
 * copied as it is; unused subroutines keep their number and just return.
 */
#include "npdf-font-subset.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-type1.h"

#define EEXEC_KEY 55665u
#define CHAR_KEY 4330u
#define MAX_ENTRIES 65535

/* A subroutine or glyph in the decrypted part. */
typedef struct {
  size_t start, end;           /* of a glyph's whole entry */
  size_t count_at, count_end;  /* the number that tells the length */
  size_t data, len;
} t1_entry;

typedef struct {
  size_t at, end; /* "/Subrs" or "/CharStrings", and past the last entry */
  size_t count_at, count_end;
  size_t count;
} t1_list;

typedef struct {
  size_t size, cap;
  int failed;
  uint8_t *_Owned _Nullable __counted_by_or_null(cap) data;
} t1_out;

static void put(t1_out *o, const uint8_t *__counted_by(n) p, size_t n) {
  if (o->failed || !o->data || n > o->cap - o->size) {
    o->failed = 1;
    return;
  }
  if (n) npdf_memcpy_bytes(o->data + o->size, p, n);
  o->size += n;
}

static void put_byte(t1_out *o, uint32_t v) {
  const uint8_t one[1] = {(uint8_t)v};
  put(o, one, 1);
}

static void put_number(t1_out *o, size_t v) {
  uint8_t digits[20];
  size_t n = 0;
  do {
    digits[19 - n++] = (uint8_t)('0' + v % 10);
    v /= 10;
  } while (v && n < 20);
  put(o, digits + (20 - n), n);
}

static uint8_t decrypt(uint8_t cipher, uint32_t *key) {
  uint8_t plain = (uint8_t)(cipher ^ (*key >> 8));
  *key = ((cipher + *key) * 52845u + 22719u) & 0xffff;
  return plain;
}
static uint8_t encrypt(uint8_t plain, uint32_t *key) {
  uint8_t cipher = (uint8_t)(plain ^ (*key >> 8));
  *key = ((cipher + *key) * 52845u + 22719u) & 0xffff;
  return cipher;
}

/* ---- reading PostScript ---- */

static int is_space(uint32_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == 0;
}
static int is_delimiter(uint32_t c) {
  return c == '/' || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
         c == '{' || c == '}' || c == '%';
}
static int hex_digit(uint32_t c) {
  return c >= '0' && c <= '9' ? (int)c - '0'
         : c >= 'a' && c <= 'f' ? (int)c - 'a' + 10
         : c >= 'A' && c <= 'F' ? (int)c - 'A' + 10 : -1;
}

/* The next token: a name with its slash, a word, or one delimiter. */
static int next_token(const uint8_t *__counted_by(n) t, size_t n, size_t *pos, size_t *at,
                      size_t *len) {
  size_t p = *pos;
  while (p < n && is_space(t[p])) ++p;
  if (p >= n) return 0;
  *at = p++;
  if (t[*at] == '/' || !is_delimiter(t[*at]))
    while (p < n && !is_space(t[p]) && !is_delimiter(t[p])) ++p;
  *len = p - *at;
  *pos = p;
  return 1;
}

static int is_word(const uint8_t *__counted_by(n) t, size_t n, size_t at, size_t len,
                   const char *__null_terminated word) {
  size_t k = strlen(word);
  if (k != len || at > n || len > n - at) return 0;
  const char *__bidi_indexable w = __null_terminated_to_indexable(word);
  for (size_t i = 0; i < k; ++i)
    if (t[at + i] != (uint8_t)w[i]) return 0;
  return 1;
}

/* Reads one token as a number that is not negative. */
static int next_number(const uint8_t *__counted_by(n) t, size_t n, size_t *pos, size_t *at,
                       size_t *end, size_t *value) {
  size_t len = 0;
  if (!next_token(t, n, pos, at, &len) || len > 9) return 0;
  *value = 0;
  for (size_t i = *at; i < *at + len; ++i) {
    if (t[i] < '0' || t[i] > '9') return 0;
    *value = *value * 10 + (size_t)(t[i] - '0');
  }
  *end = *at + len;
  return 1;
}

/* Where a word starts at or after `from`, or n. */
static size_t find_word(const uint8_t *__counted_by(n) t, size_t n, size_t from,
                        const char *__null_terminated word) {
  size_t k = strlen(word);
  for (size_t i = from; i < n && k <= n - i; ++i) {
    if (!is_word(t, n, i, k, word)) continue;
    if (i + k < n && !is_space(t[i + k]) && !is_delimiter(t[i + k])) continue;
    if (i && t[i] != '/' && !is_space(t[i - 1])) continue;
    return i;
  }
  return n;
}

/* "<length> RD <bytes>", with one space before the bytes. */
static int read_data(const uint8_t *__counted_by(n) t, size_t n, size_t *pos, t1_entry *e) {
  size_t at = 0, len = 0;
  if (!next_number(t, n, pos, &e->count_at, &e->count_end, &e->len) ||
      !next_token(t, n, pos, &at, &len) || is_delimiter(t[at]) || *pos >= n ||
      !is_space(t[*pos]))
    return 0;
  e->data = *pos + 1;
  if (e->len > n - e->data) return 0;
  *pos = e->data + e->len;
  return 1;
}

/* "ND", "|-", "NP", "|", or "noaccess def", "noaccess put" and the like. */
static int skip_closing(const uint8_t *__counted_by(n) t, size_t n, size_t *pos) {
  size_t at = 0, len = 0;
  if (!next_token(t, n, pos, &at, &len) || is_delimiter(t[at])) return 0;
  if (is_word(t, n, at, len, "noaccess") || is_word(t, n, at, len, "readonly") ||
      is_word(t, n, at, len, "executeonly"))
    return next_token(t, n, pos, &at, &len) && !is_delimiter(t[at]);
  return 1;
}

/* "/Subrs <count> array", then "dup <number> <length> RD <bytes> NP" each. */
static int read_subrs(const uint8_t *__counted_by(n) t, size_t n, t1_list *l,
                      t1_entry *__counted_by(MAX_ENTRIES) e) {
  size_t pos = l->at + 6, at = 0, len = 0;
  if (!next_number(t, n, &pos, &l->count_at, &l->count_end, &l->count) ||
      l->count > MAX_ENTRIES || !next_token(t, n, &pos, &at, &len) ||
      !is_word(t, n, at, len, "array"))
    return 0;
  for (;;) {
    size_t before = pos, number = 0, end = 0;
    if (!next_token(t, n, &pos, &at, &len)) return 0;
    if (!is_word(t, n, at, len, "dup")) {
      l->end = before;
      return 1;
    }
    if (!next_number(t, n, &pos, &at, &end, &number) || number >= l->count || e[number].data ||
        !read_data(t, n, &pos, &e[number]) || !skip_closing(t, n, &pos))
      return 0;
  }
}

/* "/CharStrings <count> dict dup begin", "/<name> <length> RD <bytes> ND" each,
 * and "end". Puts .notdef first. */
static int read_glyphs(const uint8_t *__counted_by(n) t, size_t n, t1_list *l,
                       t1_entry *__counted_by(MAX_ENTRIES) e,
                       npdf_glyph_name *__counted_by(MAX_ENTRIES) names) {
  size_t pos = l->at + 12, at = 0, len = 0, count = 1;
  if (!next_number(t, n, &pos, &l->count_at, &l->count_end, &l->count)) return 0;
  do {
    if (!next_token(t, n, &pos, &at, &len)) return 0;
  } while (!is_word(t, n, at, len, "begin") && t[at] != '/');
  if (t[at] != '/' && !next_token(t, n, &pos, &at, &len)) return 0;
  while (t[at] == '/') {
    size_t i = is_word(t, n, at, len, "/.notdef") ? 0 : count++;
    if (i >= MAX_ENTRIES || e[i].data || len < 2 || len > NPDF_GLYPH_NAME) return 0;
    for (size_t k = 1; k < len; ++k) {
      if (t[at + k] <= 32 || t[at + k] >= 127) return 0;
      names[i].text[k - 1] = (char)t[at + k];
    }
    e[i].start = at;
    if (!read_data(t, n, &pos, &e[i]) || !skip_closing(t, n, &pos) ||
        !next_token(t, n, &pos, &at, &len))
      return 0;
    e[i].end = at;
  }
  l->end = at;
  l->count = count;
  return is_word(t, n, at, len, "end") && e[0].data;
}

/* The font's own encoding: "dup <code> /<name> put", or StandardEncoding. */
static int read_encoding(const uint8_t *__counted_by(n) t, size_t n,
                         const npdf_glyph_name *__counted_by(count) names, size_t count,
                         int builtin[256]) {
  size_t pos = find_word(t, n, 0, "/Encoding"), at = 0, len = 0;
  if (pos == n) return 0;
  pos += 9;
  if (!next_token(t, n, &pos, &at, &len)) return 0;
  if (is_word(t, n, at, len, "StandardEncoding")) {
    for (int code = 0; code < 256; ++code) {
      const char *name = npdf_type1_standard_name(code);
      size_t glyph = name ? npdf_font_find_name(names, count, name) : count;
      if (glyph < count) builtin[code] = (int)glyph;
    }
    return 1;
  }
  int listed = t[at] == '[';
  size_t code = 0;
  while (next_token(t, n, &pos, &at, &len)) {
    if (listed ? t[at] == ']'
               : is_word(t, n, at, len, "def") || is_word(t, n, at, len, "readonly"))
      return 1;
    if (!listed) {
      size_t end = 0;
      if (!is_word(t, n, at, len, "dup")) continue;
      if (!next_number(t, n, &pos, &at, &end, &code) || !next_token(t, n, &pos, &at, &len))
        return 0;
    }
    if (t[at] != '/' || code > 255 || len > NPDF_GLYPH_NAME) return 0;
    char name[NPDF_GLYPH_NAME] = {0};
    for (size_t k = 1; k < len; ++k) name[k - 1] = (char)t[at + k];
    size_t glyph = npdf_font_find_name(names, count, name);
    builtin[code++] = glyph < count ? (int)glyph : -1;
  }
  return 0;
}

/* ---- charstrings ---- */

typedef struct {
  double value[48];
  uint8_t known[48];
  size_t count;
} t1_stack;

typedef struct {
  t1_stack stack, given; /* operands, and what "pop" returns */
  int budget, lead;      /* lead: random bytes before each string */
  int all;               /* could not tell which subroutines it calls */
  int parts[2];          /* of an accented letter, or -1 */
} t1_walk;

static void push(t1_stack *s, double v, int known) {
  if (s->count >= 48) return;
  s->value[s->count] = v;
  s->known[s->count++] = (uint8_t)known;
}
/* Returns -1 for anything but a number we know and can use. */
static int pop(t1_stack *s) {
  if (!s->count) return -1;
  --s->count;
  double v = s->value[s->count];
  return s->known[s->count] && v >= 0 && v <= MAX_ENTRIES ? (int)v : -1;
}

/* Marks the subroutines a string calls. Returns 1 when the glyph has ended. */
static int walk(t1_walk *w, const uint8_t *__counted_by(n) t, size_t n, const t1_entry *string,
                const t1_entry *__counted_by(count) subrs,
                uint8_t *__counted_by(count) used, size_t count, int depth) {
  size_t p = string->data, end = string->data + string->len;
  uint32_t key = CHAR_KEY;
  if (string->len > n || string->data > n - string->len) return 1;
  for (int i = 0; i < w->lead; ++i)
    if (p < end) decrypt(t[p++], &key);
  while (p < end) {
    if (--w->budget < 0) {
      w->all = 1;
      return 1;
    }
    uint32_t op = w->lead < 0 ? t[p] : decrypt(t[p], &key);
    ++p;
    if (op >= 32) {
      size_t more = op < 247 ? 0 : op < 255 ? 1 : 4;
      uint32_t v = 0;
      for (size_t k = 0; k < more && p < end; ++k, ++p)
        v = v << 8 | (w->lead < 0 ? t[p] : decrypt(t[p], &key));
      push(&w->stack,
           op == 255 ? (double)(int32_t)v
           : op < 247 ? (double)op - 139
           : op < 251 ? ((double)op - 247) * 256 + v + 108
                      : -((double)op - 251) * 256 - v - 108, 1);
      continue;
    }
    if (op == 10) { /* callsubr */
      int number = pop(&w->stack);
      if (number < 0 || (size_t)number >= count || !subrs[number].data || depth >= 10) {
        w->all = 1;
        return 1;
      }
      used[number] = 1;
      if (walk(w, t, n, &subrs[number], subrs, used, count, depth + 1)) return 1;
      continue;
    }
    if (op == 11) return 0; /* return */
    if (op == 14) return 1; /* endchar */
    if (op == 12 && p < end) {
      op = w->lead < 0 ? t[p] : decrypt(t[p], &key);
      ++p;
      if (op == 6) { /* seac */
        w->parts[1] = pop(&w->stack);
        w->parts[0] = pop(&w->stack);
        if (w->parts[0] < 0 || w->parts[1] < 0) w->all = -1;
        return 1;
      }
      if (op == 12) { /* div */
        pop(&w->stack);
        pop(&w->stack);
        push(&w->stack, 0, 0);
        continue;
      }
      if (op == 16) { /* callothersubr */
        int other = pop(&w->stack), args = pop(&w->stack);
        if (args < 0) {
          w->all = 1;
          return 1;
        }
        w->given.count = 0;
        for (int i = 0; i < args; ++i) {
          /* 3 replaces hints and gives back the subroutine to call */
          int v = pop(&w->stack);
          push(&w->given, v, other == 3 && v >= 0);
        }
        continue;
      }
      if (op == 17) { /* pop */
        int v = pop(&w->given);
        push(&w->stack, v, v >= 0);
        continue;
      }
    }
    w->stack.count = 0;
  }
  return 0;
}

/* ---- the whole ---- */

static int trim_text(const uint8_t *__counted_by(n) t, size_t n,
                     const uint8_t *__counted_by(clear) head, size_t clear,
                     const npdf_simple_text *__counted_by(text_count) texts, size_t text_count,
                     t1_entry *__counted_by(MAX_ENTRIES) subrs,
                     t1_entry *__counted_by(MAX_ENTRIES) glyphs,
                     npdf_glyph_name *__counted_by(MAX_ENTRIES) names,
                     uint8_t *__counted_by(MAX_ENTRIES) used,
                     uint8_t *__counted_by(MAX_ENTRIES) keep, npdf_sfnt_blob *list,
                     t1_out *o) {
  t1_list s = {0, 0, 0, 0, 0}, g = {0, 0, 0, 0, 0};
  /* Either may come first; each may be there once. */
  s.at = find_word(t, n, 0, "/Subrs");
  g.at = find_word(t, n, 0, "/CharStrings");
  int subrs_first = s.at < g.at;
  if (subrs_first) {
    if (!read_subrs(t, n, &s, subrs)) return 0;
    g.at = find_word(t, n, s.end, "/CharStrings");
  }
  if (g.at >= n || !read_glyphs(t, n, &g, glyphs, names)) return 0;
  if (!subrs_first) {
    s.at = find_word(t, n, g.end, "/Subrs");
    if (s.at < n && !read_subrs(t, n, &s, subrs)) return 0;
  }
  size_t after = s.end > g.end ? s.end : g.end;
  size_t end = find_word(t, n, after, "closefile");
  if (end == n || find_word(t, end, after, "/Subrs") < end ||
      find_word(t, end, after, "/CharStrings") < end)
    return 0;
  end += 9;
  if (end < n && is_space(t[end])) ++end;

  size_t private_end = subrs_first ? s.at : g.at, value = 0, at = 0, stop = 0;
  size_t pos = find_word(t, private_end, 0, "/lenIV");
  t1_walk w = {{{0}, {0}, 0}, {{0}, {0}, 0}, 0, 4, 0, {-1, -1}};
  if (pos < private_end) {
    pos += 6;
    size_t sign = pos;
    while (sign < private_end && is_space(t[sign])) ++sign;
    if (is_word(t, private_end, sign, 2, "-1"))
      w.lead = -1;
    else if (next_number(t, private_end, &pos, &at, &stop, &value) && value <= 16)
      w.lead = (int)value;
    else
      return 0;
  }

  int builtin[256];
  for (size_t i = 0; i < 256; ++i) builtin[i] = -1;
  if (!read_encoding(head, clear, names, g.count, builtin) ||
      !npdf_font_mark_names(texts, text_count, names, g.count, builtin, 1, keep))
    return 0;
  for (int again = 1; again;) {
    again = 0;
    for (size_t i = 0; i < g.count; ++i) {
      if (keep[i] != 1) continue;
      keep[i] = 2;
      w.budget = 200000;
      w.stack.count = w.given.count = 0;
      w.parts[0] = w.parts[1] = -1;
      walk(&w, t, n, &glyphs[i], subrs, used, s.count, 0);
      if (w.all < 0) return 0;
      for (size_t k = 0; k < 2; ++k) {
        if (w.parts[k] < 0) continue;
        const char *part = npdf_type1_standard_name(w.parts[k]);
        size_t which = part ? npdf_font_find_name(names, g.count, part) : g.count;
        if (which >= g.count) return 0;
        if (keep[which]) continue;
        keep[which] = 1;
        again = 1;
      }
    }
  }
  size_t left = 0;
  for (size_t i = 0; i < g.count; ++i) left += keep[i] != 0;

  size_t cur = 0;
  for (int part = 0; part < 2; ++part) {
    if ((part == 0) == subrs_first) {
      /* The first four belong to flex and hint replacement. */
      const size_t stub = (size_t)(w.lead < 0 ? 0 : w.lead) + 1;
      for (size_t i = 4; i < s.count && !w.all; ++i) {
        const t1_entry *e = &subrs[i];
        if (!e->data || used[i] || e->len <= stub) continue;
        if (e->count_at < cur) return 0; /* not in order */
        put(o, t + cur, e->count_at - cur);
        put_number(o, stub);
        put(o, t + e->count_end, e->data - e->count_end);
        uint32_t key = CHAR_KEY;
        for (size_t k = 1; k < stub; ++k) put_byte(o, encrypt(0, &key));
        put_byte(o, w.lead < 0 ? 11 : encrypt(11, &key));
        cur = e->data + e->len;
      }
      continue;
    }
    put(o, t + cur, g.count_at - cur);
    put_number(o, left);
    cur = g.count_end;
    size_t from = g.end;
    for (size_t i = 0; i < g.count; ++i)
      if (glyphs[i].start < from) from = glyphs[i].start;
    put(o, t + cur, from - cur);
    for (size_t i = 0; i < g.count; ++i)
      if (keep[i]) put(o, t + glyphs[i].start, glyphs[i].end - glyphs[i].start);
    cur = g.end;
  }
  put(o, t + cur, end - cur);
  return !o->failed && npdf_font_list_names(names, keep, g.count, list);
}

/* Joins the segments of a PFB file; other data stays the same. */
static size_t join_segments(const uint8_t *__counted_by(size) data, size_t size,
                            uint8_t *__counted_by(size) out) {
  if (size < 6 || data[0] != 0x80) {
    npdf_memcpy_bytes(out, data, size);
    return size;
  }
  size_t n = 0, p = 0;
  while (size - p >= 6 && data[p] == 0x80 && (data[p + 1] == 1 || data[p + 1] == 2)) {
    size_t len = data[p + 2] | (size_t)data[p + 3] << 8 | (size_t)data[p + 4] << 16 |
                 (size_t)data[p + 5] << 24;
    p += 6;
    if (len > size - p) len = size - p;
    if (len) npdf_memcpy_bytes(out + n, data + p, len);
    n += len;
    p += len;
  }
  return n;
}

/* Decrypts what follows "eexec" in place. Returns its length. */
static size_t open_eexec(uint8_t *__counted_by(n) f, size_t n) {
  int hex = n >= 4;
  for (size_t i = 0; i < 4 && hex; ++i) hex = hex_digit(f[i]) >= 0;
  size_t len = 0;
  uint32_t key = EEXEC_KEY;
  if (!hex) {
    for (; len < n; ++len) f[len] = decrypt(f[len], &key);
    return n;
  }
  int high = -1;
  for (size_t i = 0; i < n; ++i) {
    int digit = hex_digit(f[i]);
    if (digit < 0 && is_space(f[i])) continue;
    if (digit < 0) break;
    if (high < 0) {
      high = digit;
      continue;
    }
    f[len++] = decrypt((uint8_t)(high << 4 | digit), &key);
    high = -1;
  }
  return len;
}

/* Encrypts the text from `from` on in place; its first four bytes are free to
 * choose, and must neither look like hex digits nor start with a space. */
static void close_eexec(uint8_t *__counted_by(n) f, size_t n, size_t from) {
  for (uint32_t k = 0; k < 256; ++k) {
    uint32_t key = EEXEC_KEY;
    int hex = 1, space = 0;
    for (size_t i = 0; i < 4; ++i) {
      uint8_t cipher = encrypt((uint8_t)k, &key);
      if (i == 0) space = is_space(cipher);
      hex = hex && hex_digit(cipher) >= 0;
    }
    if (hex || space) continue;
    for (size_t i = 0; i < 4 && from + i < n; ++i) f[from + i] = (uint8_t)k;
    break;
  }
  uint32_t key = EEXEC_KEY;
  for (size_t i = from; i < n; ++i) f[i] = encrypt(f[i], &key);
}

int npdf_type1_trim(const uint8_t *__counted_by(size) data, size_t size,
                    const npdf_simple_text *__counted_by(text_count) texts, size_t text_count,
                    npdf_sfnt_blob *out, npdf_sfnt_blob *list, size_t lengths[3]) {
  free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
  if (size < 32 || size > 0x3fffffff) return 0;
  uint8_t *font = (uint8_t *)malloc(size);
  t1_entry *subrs = (t1_entry *)calloc(MAX_ENTRIES, sizeof(t1_entry));
  t1_entry *glyphs = (t1_entry *)calloc(MAX_ENTRIES, sizeof(t1_entry));
  npdf_glyph_name *names = (npdf_glyph_name *)calloc(MAX_ENTRIES, sizeof(npdf_glyph_name));
  uint8_t *used = (uint8_t *)calloc(MAX_ENTRIES, 1);
  uint8_t *keep = (uint8_t *)calloc(MAX_ENTRIES, 1);
  t1_out o = {0};
  size_t room = size + 1024;
  uint8_t *_Owned _Nullable space = (uint8_t *)malloc(room);
  if (space) {
    o.cap = room;
    o.data = space;
  }
  int ok = 0;
  if (font && subrs && glyphs && names && used && keep && o.data) {
    size_t n = join_segments(data, size, font);
    size_t clear = find_word(font, n, 0, "eexec");
    if (clear < n) {
      clear += 5;
      size_t from = clear;
      while (from < n && is_space(font[from])) ++from;
      size_t len = open_eexec(font + from, n - from);
      put(&o, font, clear);
      put_byte(&o, '\n');
      lengths[0] = o.size;
      static const uint8_t lead[4] = {0, 0, 0, 0};
      put(&o, lead, 4);
      if (len > 4)
        ok = trim_text(font + from + 4, len - 4, font, clear, texts, text_count, subrs, glyphs,
                       names, used, keep, list, &o);
      lengths[1] = o.size - lengths[0];
      if (ok && o.data) close_eexec(o.data, o.size, lengths[0]);
      /* PDF does not need the zeros at the end; keep them if they were there. */
      const int zeros = find_word(data, size, size > 1024 ? size - 1024 : 0, "cleartomark") < size;
      for (int i = 0; zeros && i < 512; ++i) {
        put_byte(&o, '0');
        if (i % 64 == 63) put_byte(&o, '\n');
      }
      static const uint8_t mark[] = {'c', 'l', 'e', 'a', 'r', 't', 'o', 'm', 'a', 'r', 'k', '\n'};
      if (zeros) put(&o, mark, sizeof(mark));
      lengths[2] = o.size - lengths[0] - lengths[1];
      ok = ok && !o.failed;
    }
  }
  free(font);
  free(subrs);
  free(glyphs);
  free(names);
  free(used);
  free(keep);
  if (ok && o.data) {
    size_t total = o.size;
    uint8_t *_Owned _Nullable done = _Take(o.data);
    out->size = total;
    out->data = done;
    return 1;
  }
  free(_Take(o.data));
  return 0;
}
