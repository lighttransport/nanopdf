/* SPDX-License-Identifier: Apache-2.0
 * npdf-xml — a small XML reader with namespaces
 */
#include "npdf-xml.h"

#include <stdlib.h>
#include <string.h>

#define XML_MAX_NODES 200000u
#define XML_MAX_DEPTH 100
#define XML_MAX_BINDINGS 256

/* A namespace prefix in scope. */
typedef struct {
  uint32_t prefix, uri;
  int depth;
} xml_binding;

typedef struct {
  size_t pos;
  uint32_t current; /* the open element */
  int depth;
  int binding_count;
  xml_binding bindings[XML_MAX_BINDINGS];
} xml_reader;

static int xml_string_grow(npdf_xml *x) {
  if (x->string_count < x->string_cap) return 1;
  size_t cap = x->string_cap ? x->string_cap * 2 : 64;
  if (cap > UINT32_MAX) return 0;
  char *_Owned _Nullable __null_terminated *_Owned _Nullable grown = calloc(cap, sizeof(*grown));
  if (!grown) return 0;
  if (x->strings) {
    for (size_t i = 0; i < x->string_count; i++) grown[i] = _Take(x->strings[i]);
    free(_Take(x->strings));
  }
  _Set(x->strings, x->string_cap, grown, cap);
  return 1;
}

static const char xml_empty[1] = {0};

static int xml_append_slice(npdf_buffer *b, const char *__bidi_indexable p,
                            size_t off, size_t len) {
  if (!len) return npdf_buffer_append(b, xml_empty, 0);
  return npdf_buffer_append(b, npdf_bytes_view(p + off, len), len);
}

static uint32_t xml_push_string(npdf_xml *x, char *_Owned _Nullable __null_terminated s) {
  if (!s || x->string_count > UINT32_MAX / 2 || !xml_string_grow(x) || !x->strings) {
    free(s);
    return 0;
  }
  uint32_t id = (uint32_t)x->string_count;
  x->strings[x->string_count++] = _Take(s);
  return id;
}

static uint32_t xml_add_string(npdf_xml *x, const uint8_t *__counted_by(n) s, size_t n) {
  if (x->string_count > UINT32_MAX / 2 || n > UINT32_MAX / 2) return 0;
  npdf_buffer tmp = {0};
  if (!npdf_buffer_append(&tmp, s, n)) {
    npdf_buffer_destroy(&tmp);
    return 0;
  }
  return xml_push_string(x, npdf_buffer_take(&tmp));
}

const char *__null_terminated npdf_xml_text(const npdf_xml *xml, uint32_t string) {
  if (!xml || !xml->strings || string >= xml->string_count) return "";
  const char *_Nullable __null_terminated s = xml->strings[string];
  return s ? s : "";
}

void npdf_xml_destroy(npdf_xml *_Empties xml) {
  if (xml->strings) {
    for (size_t i = 0; i < xml->string_count; i++) free(_Take(xml->strings[i]));
    free(_Take(xml->strings));
  }
  free(_Take(xml->nodes));
}

npdf_xml_node npdf_xml_at(const npdf_xml *xml, uint32_t index) {
  npdf_xml_node none = {0};
  none.parent = none.next = none.child = none.last = NPDF_XML_NONE;
  if (!xml->nodes || index >= xml->count) return none;
  return xml->nodes[index];
}

int npdf_xml_is(const npdf_xml *xml, uint32_t index, const char *__null_terminated _Noescape ns,
                const char *__null_terminated _Noescape name) {
  if (index >= xml->count) return 0;
  npdf_xml_node n = npdf_xml_at(xml, index);
  return strcmp(npdf_xml_text(xml, n.name), name) == 0 &&
         strcmp(npdf_xml_text(xml, n.ns), ns) == 0;
}

uint32_t npdf_xml_find(const npdf_xml *xml, uint32_t parent,
                       const char *__null_terminated _Noescape ns,
                       const char *__null_terminated _Noescape name) {
  uint32_t i = npdf_xml_at(xml, parent).child;
  while (i != NPDF_XML_NONE && !npdf_xml_is(xml, i, ns, name)) i = npdf_xml_at(xml, i).next;
  return i;
}

static int xml_grow(npdf_xml *x) {
  if (x->count < x->capacity) return 1;
  size_t cap = x->capacity ? x->capacity * 2 : 64;
  npdf_xml_node *_Owned _Nullable nodes = calloc(cap, sizeof(*nodes));
  if (!nodes) return 0;
  if (x->nodes)
    for (size_t i = 0; i < x->count; i++) nodes[i] = x->nodes[i];
  free(_Take(x->nodes));
  _Set(x->nodes, x->capacity, nodes, cap);
  return 1;
}

static uint32_t xml_add_node(npdf_xml *x, uint32_t parent, uint32_t name, int attribute) {
  if (x->count >= XML_MAX_NODES || !xml_grow(x) || !x->nodes) return NPDF_XML_NONE;
  uint32_t index = (uint32_t)x->count;
  npdf_xml_node n = {0};
  n.parent = parent;
  n.next = n.child = n.last = NPDF_XML_NONE;
  n.name = name;
  n.attribute = attribute;
  x->nodes[index] = n;
  x->count++;
  if (parent != NPDF_XML_NONE) {
    uint32_t last = x->nodes[parent].last;
    if (last == NPDF_XML_NONE)
      x->nodes[parent].child = index;
    else
      x->nodes[last].next = index;
    x->nodes[parent].last = index;
  }
  return index;
}

static int xml_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static int xml_name_char(uint8_t c) {
  return c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
}

static int xml_at(const uint8_t *__counted_by(size) d, size_t size, size_t pos,
                  const char *__null_terminated _Noescape text) {
  size_t n = strlen(text);
  const char *__bidi_indexable t = __null_terminated_to_indexable(text);
  if (pos > size || size - pos < n) return 0;
  for (size_t i = 0; i < n; ++i)
    if (d[pos + i] != (uint8_t)t[i]) return 0;
  return 1;
}

/* Move `pos` behind the next `text`. */
static int xml_skip_past(const uint8_t *__counted_by(size) d, size_t size, size_t *pos,
                         const char *__null_terminated _Noescape text) {
  for (; *pos < size; ++*pos)
    if (xml_at(d, size, *pos, text)) {
      *pos += strlen(text);
      return 1;
    }
  return 0;
}

/* Append `d` with its entities replaced. */
static int xml_decode(const uint8_t *__counted_by(n) d, size_t n, npdf_buffer *out) {
  static const char *const names[5] = {"&amp;", "&lt;", "&gt;", "&quot;", "&apos;"};
  static const char *const values[5] = {"&", "<", ">", "\"", "'"};
  size_t i = 0;
  while (i < n) {
    size_t run = i;
    while (run < n && d[run] != '&') ++run;
    if (run > i && !npdf_buffer_append(out, d + i, run - i)) return 0;
    i = run;
    if (i >= n) break;
    if (i + 2 < n && d[i + 1] == '#') {
      int hex = d[i + 2] == 'x';
      uint32_t code = 0;
      size_t digits = 0;
      for (i += hex ? 3 : 2; i < n && d[i] != ';'; ++i, ++digits) {
        uint8_t c = d[i];
        uint32_t v = c >= '0' && c <= '9'          ? (uint32_t)(c - '0')
                     : hex && c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a') + 10
                     : hex && c >= 'A' && c <= 'F' ? (uint32_t)(c - 'A') + 10
                                                   : 99;
        if (v == 99) return 0;
        code = code * (hex ? 16 : 10) + v;
        if (code > 0x10FFFF) return 0;
      }
      if (i >= n || !digits || !code || (code >= 0xD800 && code < 0xE000)) return 0;
      ++i;
      char utf8[4];
      size_t len = npdf_utf8_encode(code, utf8);
      if (!npdf_buffer_append(out, utf8, len)) return 0;
      continue;
    }
    int k = 0;
    while (k < 5 && !xml_at(d, n, i, names[k])) ++k;
    if (k == 5 || !npdf_buffer_puts(out, values[k])) return 0;
    i += strlen(names[k]);
  }
  return 1;
}

static uint32_t xml_add_decoded(npdf_xml *x, const uint8_t *__counted_by(n) d, size_t n) {
  if (x->string_count > UINT32_MAX / 2 || n > UINT32_MAX / 2) return 0;
  npdf_buffer tmp = {0};
  if (!xml_decode(d, n, &tmp)) {
    npdf_buffer_destroy(&tmp);
    return 0;
  }
  return xml_push_string(x, npdf_buffer_take(&tmp));
}

/* Add text to the open element, as long as that has no child elements. */
static int xml_add_text(npdf_xml *x, uint32_t element, const uint8_t *__counted_by(n) d,
                        size_t n, int raw) {
  if (element == NPDF_XML_NONE) {
    for (size_t i = 0; i < n; ++i)
      if (!xml_space(d[i])) return 0;
    return 1;
  }
  if (!x->nodes || element >= x->count) return 0;
  uint32_t last = x->nodes[element].last;
  if (last != NPDF_XML_NONE && !x->nodes[last].attribute) return 1;
  uint32_t text = raw ? xml_add_string(x, d, n) : xml_add_decoded(x, d, n);
  if (!text) return 0;
  uint32_t before = x->nodes[element].text;
  if (before) { /* a comment or CDATA section came between */
    npdf_buffer joined = {0};
    npdf_buffer_puts(&joined, npdf_xml_text(x, before));
    npdf_buffer_puts(&joined, npdf_xml_text(x, text));
    uint32_t merged = joined.failed || !joined.data
                          ? before
                          : xml_add_string(x, npdf_bytes_view(joined.data, joined.size),
                                           joined.size);
    npdf_buffer_destroy(&joined);
    if (!merged) return 0;
    text = merged;
  }
  x->nodes[element].text = text;
  return 1;
}

/* Split "prefix:name" of a node and look the prefix up. */
static int xml_resolve(npdf_xml *x, const xml_reader *r, uint32_t index) {
  if (!x->nodes || index >= x->count) return 0;
  npdf_xml_node node = npdf_xml_at(x, index);
  uint32_t name = node.name;
  const char *whole = npdf_xml_text(x, name);
  const char *colon = strchr(whole, ':');
  size_t n = colon ? (size_t)(colon - whole) : 0;
  if (!colon && node.attribute) return 1; /* in no namespace */
  size_t whole_len = strlen(whole);
  const char *__bidi_indexable wi = __null_terminated_to_indexable(whole);
  if (colon && n == 3 && strncmp(whole, "xml", 3) == 0) {
    npdf_buffer suffix = {0};
    if (!xml_append_slice(&suffix, wi, 4, whole_len - 4)) {
      npdf_buffer_destroy(&suffix);
      return 0;
    }
    uint32_t stripped = xml_add_string(x, npdf_bytes_view(suffix.data, suffix.size),
                                       suffix.size);
    npdf_buffer_destroy(&suffix);
    if (!stripped) return 0;
    x->nodes[index].name = stripped;
    uint32_t uri = xml_add_string(
        x, npdf_bytes_view("http://www.w3.org/XML/1998/namespace", 36), 36);
    x->nodes[index].ns = uri;
    return uri != 0;
  }
  for (int i = r->binding_count - 1; i >= 0; --i) {
    const char *prefix = npdf_xml_text(x, r->bindings[i].prefix);
    if (strlen(prefix) != n || strncmp(prefix, whole, n) != 0) continue;
    x->nodes[index].ns = r->bindings[i].uri;
    if (colon) {
      npdf_buffer suffix = {0};
      if (!xml_append_slice(&suffix, wi, n + 1, whole_len - n - 1)) {
        npdf_buffer_destroy(&suffix);
        return 0;
      }
      uint32_t stripped = xml_add_string(x, npdf_bytes_view(suffix.data, suffix.size),
                                         suffix.size);
      npdf_buffer_destroy(&suffix);
      if (!stripped) return 0;
      x->nodes[index].name = stripped;
    }
    return 1;
  }
  return !colon;
}

/* "xmlns" or "xmlns:p" declare a namespace. */
static int xml_bind(npdf_xml *x, xml_reader *r, uint32_t name, uint32_t uri) {
  const char *s = npdf_xml_text(x, name);
  int prefixed = strncmp(s, "xmlns:", 6) == 0;
  if (!prefixed && strcmp(s, "xmlns") != 0) return 0;
  if (r->binding_count >= XML_MAX_BINDINGS) return -1;
  size_t off = prefixed ? 6 : 5;
  size_t slen = strlen(s);
  if (slen < off) return 0;
  size_t len = slen - off;
  const char *__bidi_indexable si = __null_terminated_to_indexable(s);
  npdf_buffer tmp = {0};
  if (!xml_append_slice(&tmp, si, off, len)) {
    npdf_buffer_destroy(&tmp);
    return 0;
  }
  uint32_t prefix = xml_add_string(x, npdf_bytes_view(tmp.data, tmp.size), tmp.size);
  npdf_buffer_destroy(&tmp);
  if (!prefix) return 0;
  r->bindings[r->binding_count].prefix = prefix;
  r->bindings[r->binding_count].uri = uri;
  r->bindings[r->binding_count].depth = r->depth;
  r->binding_count++;
  return 1;
}

static size_t xml_name_end(const uint8_t *__counted_by(size) d, size_t size, size_t pos) {
  while (pos < size && xml_name_char(d[pos])) ++pos;
  return pos;
}

/* An element's tag, from behind its "<". */
static int xml_open_tag(const uint8_t *__counted_by(size) d, size_t size, xml_reader *r,
                        npdf_xml *x) {
  size_t end = xml_name_end(d, size, r->pos);
  if (end == r->pos || r->depth >= XML_MAX_DEPTH) return 0;
  if (r->current == NPDF_XML_NONE && x->count) return 0; /* a second root */
  uint32_t name = xml_add_string(x, d + r->pos, end - r->pos);
  uint32_t element = name ? xml_add_node(x, r->current, name, 0) : NPDF_XML_NONE;
  if (element == NPDF_XML_NONE) return 0;
  r->pos = end;
  r->depth++;
  for (;;) {
    size_t before = r->pos;
    while (r->pos < size && xml_space(d[r->pos])) ++r->pos;
    if (r->pos >= size) return 0;
    if (d[r->pos] == '>' || d[r->pos] == '/') break;
    end = xml_name_end(d, size, r->pos);
    if (end == r->pos || before == r->pos) return 0;
    name = xml_add_string(x, d + r->pos, end - r->pos);
    r->pos = end;
    while (r->pos < size && xml_space(d[r->pos])) ++r->pos;
    if (!name || r->pos >= size || d[r->pos] != '=') return 0;
    ++r->pos;
    while (r->pos < size && xml_space(d[r->pos])) ++r->pos;
    if (r->pos >= size || (d[r->pos] != '"' && d[r->pos] != '\'')) return 0;
    uint8_t quote = d[r->pos++];
    end = r->pos;
    while (end < size && d[end] != quote && d[end] != '<') ++end;
    if (end >= size || d[end] != quote) return 0;
    uint32_t value = xml_add_decoded(x, d + r->pos, end - r->pos);
    r->pos = end + 1;
    if (!value) return 0;
    int bound = xml_bind(x, r, name, value);
    if (bound < 0) return 0;
    if (bound) continue;
    uint32_t attribute = xml_add_node(x, element, name, 1);
    if (attribute == NPDF_XML_NONE || !x->nodes) return 0;
    x->nodes[attribute].text = value;
  }
  if (!xml_resolve(x, r, element)) return 0;
  for (uint32_t a = element + 1; a < x->count; ++a)
    if (!xml_resolve(x, r, a)) return 0;
  r->current = element;
  return 1;
}

static void xml_close(npdf_xml *x, xml_reader *r) {
  while (r->binding_count > 0 && r->bindings[r->binding_count - 1].depth >= r->depth)
    r->binding_count--;
  r->depth--;
  r->current = npdf_xml_at(x, r->current).parent;
}

static int xml_parse_utf8(const uint8_t *__counted_by(size) d, size_t size, npdf_xml *x) {
  xml_reader r = {0};
  r.current = NPDF_XML_NONE;
  xml_add_string(x, d, 0); /* string 0 is empty */
  if (xml_at(d, size, 0, "\xEF\xBB\xBF")) r.pos = 3;
  while (r.pos < size) {
    if (d[r.pos] != '<') {
      size_t end = r.pos;
      while (end < size && d[end] != '<') ++end;
      /* some writers pad packets with zeros */
      size_t used = end;
      while (r.current == NPDF_XML_NONE && used > r.pos && d[used - 1] == 0) --used;
      if (!xml_add_text(x, r.current, d + r.pos, used - r.pos, 0)) return 0;
      r.pos = end;
    } else if (xml_at(d, size, r.pos, "<?")) {
      if (!xml_skip_past(d, size, &r.pos, "?>")) return 0;
    } else if (xml_at(d, size, r.pos, "<!--")) {
      if (!xml_skip_past(d, size, &r.pos, "-->")) return 0;
    } else if (xml_at(d, size, r.pos, "<![CDATA[")) {
      size_t start = r.pos + 9;
      if (!xml_skip_past(d, size, &r.pos, "]]>") ||
          !xml_add_text(x, r.current, d + start, r.pos - 3 - start, 1))
        return 0;
    } else if (xml_at(d, size, r.pos, "</")) {
      r.pos += 2;
      size_t end = xml_name_end(d, size, r.pos);
      if (r.current == NPDF_XML_NONE) return 0;
      /* The prefix is cut off the stored name; compare what is left. */
      const char *__null_terminated name = npdf_xml_text(x, npdf_xml_at(x, r.current).name);
      size_t n = strlen(name);
      if (end - r.pos < n || !xml_at(d, size, end - n, name)) return 0;
      if (end - n > r.pos && d[end - n - 1] != ':') return 0;
      r.pos = end;
      while (r.pos < size && xml_space(d[r.pos])) ++r.pos;
      if (r.pos >= size || d[r.pos] != '>') return 0;
      ++r.pos;
      xml_close(x, &r);
    } else if (xml_at(d, size, r.pos, "<!")) {
      return 0;
    } else {
      ++r.pos;
      if (!xml_open_tag(d, size, &r, x)) return 0;
      if (d[r.pos] == '/') {
        ++r.pos;
        if (r.pos >= size || d[r.pos] != '>') return 0;
        xml_close(x, &r);
      }
      ++r.pos;
    }
  }
  return r.current == NPDF_XML_NONE && x->count > 0;
}

/* UTF-32 text as UTF-8, NULL if there is none. */
static char *_Nullable _Owned __null_terminated xml_from_utf32(
    const uint8_t *__counted_by(size) d, size_t size, int little) {
  npdf_buffer b = {0};
  for (size_t i = 0; i + 4 <= size; i += 4) {
    uint32_t c = little ? d[i] | (uint32_t)d[i + 1] << 8 | (uint32_t)d[i + 2] << 16 |
                              (uint32_t)d[i + 3] << 24
                        : d[i + 3] | (uint32_t)d[i + 2] << 8 | (uint32_t)d[i + 1] << 16 |
                              (uint32_t)d[i] << 24;
    char utf8[5] = {0};
    if (!c || c > 0x10FFFF) continue;
    size_t len = npdf_utf8_encode(c, utf8);
    utf8[len < 4 ? len : 4] = 0;
    npdf_buffer_puts(&b, utf8);
  }
  return npdf_buffer_take(&b);
}

/* The encoding shows in the zeros around the first character, with a byte
 * order mark or without: 4 and 2 are UTF-32 and UTF-16, 1 is UTF-8. */
static int xml_unit(const uint8_t *__counted_by(size) d, size_t size, int *little) {
  *little = 0;
  if (size < 4) return 1;
  if (!d[0] && !d[1] && (d[2] || d[3])) return 4;
  int marked = d[0] == 0xFF && d[1] == 0xFE;
  if (marked || (d[0] && !d[1])) {
    *little = 1;
    return !d[2] && !d[3] ? 4 : 2;
  }
  return (d[0] == 0xFE && d[1] == 0xFF) || (!d[0] && d[1]) ? 2 : 1;
}

int npdf_xml_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_xml *out) {
  int little = 0;
  int unit = xml_unit(data, size, &little);
  if (unit == 1) return xml_parse_utf8(data, size, out);
  char *_Owned _Nullable __null_terminated text = NULL;
  if (unit == 4) {
    text = xml_from_utf32(data, size, little);
  } else {
    size_t skip = data[0] == 0xFF || data[0] == 0xFE ? 2 : 0;
    text = npdf_utf16(data + skip, size - skip, little);
  }
  if (!text) return 0;
  size_t n = strlen(text);
  int ok = n && xml_parse_utf8(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, out);
  free(text);
  return ok;
}
