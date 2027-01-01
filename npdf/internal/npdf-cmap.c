/* SPDX-License-Identifier: Apache-2.0
 * npdf-cmap.c - encodings of composite fonts, see npdf-cmap.h.
 *
 * kCmapData has zlib streams. That of an encoding is a list of ranges, each as three
 * numbers of 7 bits a byte, the lowest first: (codes - 1) << 3 | bytes of a code; the first
 * code minus the one after the last range; the CID minus the one after the last range, as
 * 2n or -2n - 1. An encoding can be based on another one, of which it states the changes.
 * That of a collection has the number of glyphs and that of texts, with 16 bits; the low and
 * then the high bytes of the characters, each minus the one before; and where each text of
 * several characters starts in the UTF-8 that follows. A character 0xd800 + n is text n.
 */
#include "npdf-cmap.h"

#include <stdlib.h>
#include <string.h>

#ifndef NPDF_NO_CMAP_COLLECTIONS
#include "npdf-cmap-data.h"
#endif
#include "npdf-content.h"
#include "npdf-flate.h"
#include "npdf-text-util.h"

enum { MAX_RANGES = 1 << 20 };

static int reserve(npdf_cmap *m, size_t used, size_t more) {
  if (more > MAX_RANGES || used > MAX_RANGES - more) return 0;
  if (used + more <= m->range_cap) return 1;
  const size_t cap = used + more > 2 * m->range_cap ? used + more : 2 * m->range_cap;
  npdf_cmap_range *_Owned _Nullable grown = calloc(cap, sizeof(*grown));
  if (!grown) return 0;
  const npdf_cmap_range *_Nullable __bidi_indexable old = m->ranges;
  if (old) npdf_memcpy_bytes(grown, old, used * sizeof(*grown));
  if (m->ranges) free(_Take(m->ranges));
  m->range_cap = cap;
  m->ranges = grown;
  return 1;
}

static size_t ranges_of(const npdf_cmap *m) {
  return m->layer_count ? m->layer_end[m->layer_count - 1] : 0;
}

void npdf_cmap_destroy(npdf_cmap *_Empties m) {
  if (m->ranges) free(_Take(m->ranges));
  m->range_cap = 0;
  m->ranges = NULL;
  m->layer_count = m->space_count = 0;
  m->identity = m->vertical = m->collection = 0;
}

#ifndef NPDF_NO_CMAP_COLLECTIONS
static uint32_t take_number(const uint8_t *__counted_by(size) p, size_t size, size_t *at) {
  uint32_t n = 0;
  for (int shift = 0; shift < 32 && *at < size; shift += 7) {
    const uint8_t b = p[(*at)++];
    n |= (uint32_t)(b & 127) << shift;
    if (b < 128) break;
  }
  return n;
}

static int inflate_entry(uint32_t at, uint32_t size, uint32_t full, npdf_flate_out *out) {
  const uint8_t *__bidi_indexable data = kCmapData;
  return npdf_flate_inflate_with_context_hint(NULL, data + at, size, full, out) &&
         out->size == full;
}
#endif

#ifndef NPDF_NO_CMAP_COLLECTIONS
/* Add encoding `which`, on top of the ones that it is based on. */
static int add_layers(npdf_cmap *m, int which) {
  int chain[NPDF_CMAP_LAYERS];
  int depth = 0;
  for (int i = which; i >= 0 && depth < NPDF_CMAP_LAYERS; i = kCmaps[i].base) chain[depth++] = i;
  while (depth > 0) {
    const npdf_cmap_entry *e = &kCmaps[chain[--depth]];
    npdf_flate_out raw = {0};
    const size_t used = ranges_of(m);
    int ok = inflate_entry(e->at, e->size, e->full, &raw) && reserve(m, used, e->ranges);
    const uint8_t *_Nullable __bidi_indexable p = raw.data;
    npdf_cmap_range *_Nullable __bidi_indexable to = m->ranges;
    ok = ok && p && to;
    if (ok) {
      size_t at = 0;
      uint32_t len = 0, next = 0, cid = 0;
      for (uint32_t i = 0; i < e->ranges; ++i) {
        const uint32_t head = take_number(p, raw.size, &at);
        if ((head & 7) != len) next = 0;
        len = head & 7;
        const uint32_t lo = next + take_number(p, raw.size, &at);
        const uint32_t step = take_number(p, raw.size, &at);
        cid += step & 1 ? 0u - (step >> 1) - 1 : step >> 1;
        npdf_cmap_range *r = &to[used + i];
        r->lo = lo;
        r->hi = lo + (head >> 3);
        r->cid = cid;
        r->len = len;
        next = r->hi + 1;
        cid += (head >> 3) + 1;
      }
      m->layer_end[m->layer_count++] = used + e->ranges;
    }
    if (raw.data) free(_Take(raw.data));
    if (!ok) return 0;
  }
  return 1;
}
#else
static int add_layers(npdf_cmap *m, int which) {
  (void)m;
  (void)which;
  return 0;
}
#endif

int npdf_cmap_predefined(const char *__null_terminated _Noescape name, npdf_cmap *m) {
  npdf_cmap_destroy(m);
  const int down = strcmp(name, "Identity-V") == 0;
  if (down || strcmp(name, "Identity-H") == 0) {
    m->identity = 1;
    m->vertical = down;
    m->spaces[0].lo = 0;
    m->spaces[0].hi = 0xffff;
    m->spaces[0].len = 2;
    m->space_count = 1;
    return 1;
  }
  const size_t length = strlen(name);
  if (!length) return 0;
#ifdef NPDF_NO_CMAP_COLLECTIONS
  (void)length;
  return 0;
#else
  const char *__bidi_indexable wanted = __null_terminated_to_indexable(name);
  for (int i = 0; i < (int)(sizeof(kCmaps) / sizeof(kCmaps[0])); ++i) {
    const npdf_cmap_entry *e = &kCmaps[i];
    const char *__bidi_indexable has = e->name;
    if (length >= sizeof(e->name) || npdf_memcmp_bytes(has, wanted, length) || has[length]) continue;
    if (!add_layers(m, i)) {
      npdf_cmap_destroy(m);
      return 0;
    }
    for (size_t k = 0; k < e->spaces && k < NPDF_CMAP_SPACES; ++k) {
      m->spaces[k].len = kCmapSpaces[e->space + k][0];
      m->spaces[k].lo = kCmapSpaces[e->space + k][1];
      m->spaces[k].hi = kCmapSpaces[e->space + k][2];
      m->space_count = k + 1;
    }
    m->collection = e->collection + 1;
    m->vertical = has[length - 1] == 'V';
    return 1;
  }
  return 0;
#endif
}

static uint32_t value_of(const uint8_t *__counted_by(n) s, size_t n) {
  uint32_t v = 0;
  for (size_t i = 0; i < n; ++i) v = v << 8 | s[i];
  return v;
}

/* Each byte of a code has to be between those of the ends. */
static int in_space(const npdf_codespace *s, const uint8_t *__counted_by(n) p, size_t n) {
  if (s->len == 0 || s->len > n) return 0;
  for (unsigned i = 0; i < s->len; ++i) {
    const unsigned shift = 8 * (s->len - 1 - i);
    if (p[i] < (s->lo >> shift & 255) || p[i] > (s->hi >> shift & 255)) return 0;
  }
  return 1;
}

size_t npdf_cmap_next(const npdf_cmap *m, const uint8_t *__counted_by(n) s, size_t n,
                      uint32_t *code, uint32_t *cid) {
  size_t len = 0, least = 4;
  for (size_t i = 0; i < m->space_count && !len; ++i)
    if (in_space(&m->spaces[i], s, n)) len = m->spaces[i].len;
  if (!len) {
    /* Not a code: skip as many bytes as the shortest code that begins like this has, or
     * else as the shortest one. */
    size_t begins = 5;
    for (size_t i = 0; i < m->space_count; ++i) {
      const npdf_codespace *p = &m->spaces[i];
      const unsigned shift = 8 * (p->len - 1);
      if (p->len < least) least = p->len;
      if (s[0] >= (p->lo >> shift & 255) && s[0] <= (p->hi >> shift & 255) && p->len < begins)
        begins = p->len;
    }
    len = begins < 5 ? begins : m->space_count ? least : 2;
    if (len > n) len = n;
    *code = value_of(s, len);
    *cid = 0;
    return len;
  }
  const uint32_t v = value_of(s, len);
  *code = v;
  const npdf_cmap_range *_Nullable __bidi_indexable all = m->ranges;
  for (size_t layer = m->layer_count; all && layer-- > 0;) {
    const size_t first = layer ? m->layer_end[layer - 1] : 0;
    size_t lo = first, hi = m->layer_end[layer];
    while (lo < hi) { /* to the first range that begins after the code */
      const size_t mid = lo + (hi - lo) / 2;
      if (all[mid].len < len || (all[mid].len == len && all[mid].lo <= v))
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo > first && all[lo - 1].len == len && v <= all[lo - 1].hi) {
      const npdf_cmap_range *r = &all[lo - 1];
      /* CID 0 takes away what the encoding below has. */
      *cid = r->cid ? r->cid + (v - r->lo) : 0;
      return len;
    }
  }
  *cid = m->identity ? v : 0;
  return len;
}

/* ---- embedded encodings ---- */

/* The name is held in `s`, which outlives its use as a string. */
static int load_named(const char *__counted_by(64) s, npdf_cmap *m) {
  char buf[65] = {0};
  for (size_t i = 0; i < 64 && s[i]; ++i) buf[i] = s[i];
  return npdf_cmap_predefined(buf, m);
}

static int is_op(const npdf_content_token *t, const char *__null_terminated _Noescape word) {
  const size_t n = strlen(word);
  return t->kind == NPDF_CTOK_OPERATOR && (size_t)t->op_len == n && t->op &&
         npdf_memcmp_bytes(__null_terminated_to_indexable(t->op),
                           __null_terminated_to_indexable(word), n) == 0;
}

static int code_of(const npdf_content_token *t, uint32_t *v, uint32_t *len) {
  const uint8_t *_Nullable __bidi_indexable s = t->str;
  if (t->kind != NPDF_CTOK_STRING || !s || t->str_len < 1 || t->str_len > 4) return 0;
  *len = (uint32_t)t->str_len;
  *v = value_of(s, t->str_len);
  return 1;
}

/* `to` is empty, and `from` is afterwards. */
static void move_cmap(npdf_cmap *to, npdf_cmap *_Empties from) {
  npdf_cmap_range *_Owned _Nullable ranges = _Take(from->ranges);
  free(_Take(to->ranges));
  _Set(to->ranges, to->range_cap, ranges, from->range_cap);
  free(_Take(from->ranges));
  _Set(from->ranges, from->range_cap, NULL, 0);
  for (size_t i = 0; i < NPDF_CMAP_LAYERS; ++i) to->layer_end[i] = from->layer_end[i];
  to->layer_count = from->layer_count;
  for (size_t i = 0; i < NPDF_CMAP_SPACES; ++i) to->spaces[i] = from->spaces[i];
  to->space_count = from->space_count;
  to->identity = from->identity;
  to->vertical = from->vertical;
  to->collection = from->collection;
  from->layer_count = from->space_count = 0;
  from->identity = from->vertical = from->collection = 0;
}

static void sort_ranges(npdf_cmap_range *__counted_by(n) r, size_t n) {
  for (size_t gap = n / 2; gap > 0; gap /= 2)
    for (size_t i = gap; i < n; ++i) {
      const npdf_cmap_range v = r[i];
      size_t j = i;
      while (j >= gap && (r[j - gap].len > v.len ||
                          (r[j - gap].len == v.len && r[j - gap].lo > v.lo))) {
        r[j] = r[j - gap];
        j -= gap;
      }
      r[j] = v;
    }
}

static int cmap_parse_impl(const uint8_t *__counted_by(size) data, size_t size,
                           npdf_cmap *m, int allow_usecmap) {
  enum { NOTHING, SPACES, RANGES, CHARS } mode = NOTHING;
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  size_t used = ranges_of(m);
  const size_t first = used;
  int ok = 1, based = m->space_count > 0;
  char name[64] = {0};
  npdf_content_token a = {0}, b = {0}, c = {0};
  while (ok && npdf_content_next(&p, &a) && a.kind != NPDF_CTOK_EOF) {
    uint32_t lo = 0, hi = 0, len = 0, hi_len = 0;
    if (a.kind == NPDF_CTOK_OPERATOR) {
      if (is_op(&a, "usecmap") && allow_usecmap && !based && used == first &&
          !m->space_count) {
        npdf_cmap other = {0};
        if (load_named(name, &other)) {
          other.vertical |= m->vertical;
          npdf_cmap_destroy(m);
          move_cmap(m, &other);
          npdf_content_token_destroy(&a);
          return cmap_parse_impl(data, size, m, 0);
        }
        npdf_cmap_destroy(&other);
      }
      mode = is_op(&a, "begincodespacerange") ? SPACES : is_op(&a, "begincidrange") ? RANGES
             : is_op(&a, "begincidchar") ? CHARS : NOTHING;
    } else if (a.kind == NPDF_CTOK_NAME) {
      name[0] = 0;
      if (a.name) {
        const size_t n = strlen(a.name);
        if (n < sizeof(name)) {
          const char *__bidi_indexable nm = __null_terminated_to_indexable(a.name);
          for (size_t i = 0; i < n; ++i) name[i] = nm[i];
          name[n] = 0;
        }
      }
      if (!npdf_memcmp_bytes(name, "WMode", 6)) {
        if (npdf_content_next(&p, &b) && b.kind == NPDF_CTOK_NUMBER) m->vertical = b.number == 1;
        npdf_content_token_destroy(&b);
      }
    } else if (mode && code_of(&a, &lo, &len)) {
      hi = lo;
      hi_len = len;
      int good = npdf_content_next(&p, &b) != 0;
      if (mode != CHARS) good = good && code_of(&b, &hi, &hi_len) && hi_len == len;
      if (mode == SPACES) {
        if (good && m->space_count < NPDF_CMAP_SPACES) {
          npdf_codespace *s = &m->spaces[m->space_count++];
          s->lo = lo;
          s->hi = hi;
          s->len = len;
        }
      } else {
        if (mode == RANGES) good = npdf_content_next(&p, &c) && good;
        const int is_number = mode == RANGES ? c.kind == NPDF_CTOK_NUMBER : b.kind == NPDF_CTOK_NUMBER;
        const double cid = mode == RANGES ? c.number : b.number;
        if (good && is_number && cid >= 0 && cid < 0x1000000 && hi >= lo) {
          ok = reserve(m, used, 1);
          npdf_cmap_range *_Nullable __bidi_indexable to = m->ranges;
          if (ok && to) {
            npdf_cmap_range *r = &to[used++];
            r->lo = lo;
            r->hi = hi;
            r->cid = (uint32_t)cid;
            r->len = len;
          }
        }
        npdf_content_token_destroy(&c);
      }
      npdf_content_token_destroy(&b);
    }
    npdf_content_token_destroy(&a);
  }
  npdf_content_token_destroy(&a);
  if (!m->space_count && used > first) { /* codes have two bytes, if nothing is said */
    m->spaces[0].lo = 0;
    m->spaces[0].hi = 0xffff;
    m->spaces[0].len = 2;
    m->space_count = 1;
  }
  npdf_cmap_range *_Nullable __bidi_indexable to = m->ranges;
  if (to && used > first && m->layer_count < NPDF_CMAP_LAYERS) {
    sort_ranges(to + first, used - first);
    m->layer_end[m->layer_count++] = used;
  }
  return ok;
}

int npdf_cmap_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_cmap *m) {
  return cmap_parse_impl(data, size, m, 1);
}

/* ---- characters ---- */

int npdf_collection_find(const uint8_t *__counted_by(n) ordering, size_t n) {
  if (!n) return 0;
#ifdef NPDF_NO_CMAP_COLLECTIONS
  (void)ordering;
  (void)n;
  return 0;
#else
  for (int i = 0; i < (int)(sizeof(kCollections) / sizeof(kCollections[0])); ++i) {
    const char *__bidi_indexable has = kCollections[i].name;
    if (n < sizeof(kCollections[i].name) && !npdf_memcmp_bytes(has, ordering, n) && !has[n])
      return i + 1;
  }
  return 0;
#endif
}

int npdf_collection_load(int collection, npdf_collection_text *out) {
  if (out->data) free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
#ifdef NPDF_NO_CMAP_COLLECTIONS
  (void)collection;
  (void)out;
  return 0;
#else
  if (collection < 1 || collection > (int)(sizeof(kCollections) / sizeof(kCollections[0]))) return 0;
  const npdf_collection_entry *e = &kCollections[collection - 1];
  npdf_flate_out raw = {0};
  const int ok = inflate_entry(e->at, e->size, e->full, &raw) && raw.data;
  if (!ok) {
    if (raw.data) free(_Take(raw.data));
    return 0;
  }
  const size_t size = raw.size;
  uint8_t *_Owned _Nullable data = _Take(raw.data);
  uint8_t *_Nullable __bidi_indexable p = data;
  /* From steps to characters. */
  const size_t count = p && size >= 4 ? (size_t)p[0] | (size_t)p[1] << 8 : 0;
  unsigned v = 0;
  for (size_t i = 0; p && i < count && 4 + count + i < size; ++i) {
    v += p[4 + i] | (unsigned)p[4 + count + i] << 8;
    p[4 + i] = (uint8_t)v;
    p[4 + count + i] = (uint8_t)(v >> 8);
  }
  out->size = size;
  out->data = data;
  return 1;
#endif
}

size_t npdf_collection_get(const npdf_collection_text *t, uint32_t cid, char out[64]) {
  const uint8_t *_Nullable __bidi_indexable p = t->data;
  const size_t size = t->size;
  out[0] = 0;
  if (!p || size < 4) return 0;
  const size_t count = (size_t)p[0] | (size_t)p[1] << 8, texts = (size_t)p[2] | (size_t)p[3] << 8;
  if (cid >= count || 4 + 2 * count + 2 * texts > size) return 0;
  const uint32_t c = p[4 + cid] | (uint32_t)p[4 + count + cid] << 8;
  if (c < 0xd800 || c > 0xdfff) {
    if (c == 0xfffd || c == 0) return 0;
    char utf8[4];
    const size_t n = npdf_utf8_encode(c, utf8);
    for (size_t i = 0; i < n; ++i) out[i] = utf8[i];
    out[n] = 0;
    return n;
  }
  if (c - 0xd800 >= texts) return 0;
  const size_t starts = 4 + 2 * count, entry = starts + 2 * (c - 0xd800);
  size_t at = starts + 2 * texts + (p[entry] | (size_t)p[entry + 1] << 8), n = 0;
  while (at < size && p[at] && n < 63) out[n++] = (char)p[at++];
  out[n] = 0;
  return n;
}
