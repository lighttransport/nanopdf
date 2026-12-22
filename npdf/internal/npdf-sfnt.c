/* SPDX-License-Identifier: Apache-2.0
 * npdf-sfnt.c — make embedded TrueType fonts loadable by stb_truetype
 */
#include "npdf-sfnt.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-encodings.h"

#define TAG_CMAP 0x636d6170u

typedef struct {
  uint32_t code, gid;
} cmap_pair;

static uint32_t get16(const uint8_t *__counted_by(2) p) {
  return (uint32_t)p[0] << 8 | p[1];
}
static uint32_t get32(const uint8_t *__counted_by(4) p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void put16(uint8_t *__counted_by(2) p, uint32_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}
static void put32(uint8_t *__counted_by(4) p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v & 0xffff);
}

/* Look a code up in a format 0, 4, 6, 12 or 13 subtable. `n` is what remains of
 * the data from the subtable on. */
static uint32_t lookup(const uint8_t *__counted_by(n) t, size_t n, uint32_t code) {
  if (n < 10) return 0;
  uint32_t format = get16(t);
  if (format == 0) return code < 256 && 6 + (size_t)code < n ? t[6 + code] : 0;
  if (format == 6) {
    uint32_t first = get16(t + 6), count = get16(t + 8);
    if (code < first || code - first >= count) return 0;
    size_t at = 10 + (size_t)(code - first) * 2;
    return at + 2 <= n ? get16(t + at) : 0;
  }
  if (format == 12 || format == 13) {
    if (n < 16) return 0;
    size_t lo = 0, hi = get32(t + 12);
    if (hi > (n - 16) / 12) hi = (n - 16) / 12;
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      const uint8_t *__bidi_indexable group = t + 16 + mid * 12;
      uint32_t start = get32(group);
      if (code < start)
        hi = mid;
      else if (code > get32(group + 4))
        lo = mid + 1;
      else
        return get32(group + 8) + (format == 12 ? code - start : 0);
    }
    return 0;
  }
  if (format != 4 || code > 0xffff) return 0;
  size_t segs = get16(t + 6) / 2;
  if (16 + segs * 8 > n) return 0;
  for (size_t i = 0; i < segs; ++i) {
    if (code > get16(t + 14 + i * 2)) continue;
    uint32_t start = get16(t + 16 + segs * 2 + i * 2);
    if (code < start) return 0;
    uint32_t delta = get16(t + 16 + segs * 4 + i * 2);
    size_t range_at = 16 + segs * 6 + i * 2;
    uint32_t range = get16(t + range_at);
    if (!range) return (code + delta) & 0xffff;
    size_t at = range_at + range + (size_t)(code - start) * 2;
    uint32_t gid = at + 2 <= n ? get16(t + at) : 0;
    return gid ? (gid + delta) & 0xffff : 0;
  }
  return 0;
}

static size_t add_pair(cmap_pair *__counted_by(512) pairs, size_t count,
                       uint32_t code, uint32_t gid) {
  if (!gid || count >= 512) return count;
  size_t i = count;
  while (i > 0 && pairs[i - 1].code > code) --i;
  if (i > 0 && pairs[i - 1].code == code) return count;
  for (size_t j = count; j > i; --j) pairs[j] = pairs[j - 1];
  pairs[i].code = code;
  pairs[i].gid = gid;
  return count + 1;
}

/* Collect the characters of the (3,0) and (1,0) subtables, sorted by code. */
static size_t read_cmap(const uint8_t *__counted_by(n) t, size_t n,
                        cmap_pair *__counted_by(512) pairs) {
  if (n < 4) return 0;
  size_t tables = get16(t + 2), symbol = 0, mac = 0, count = 0;
  for (size_t i = 0; i < tables && 4 + (i + 1) * 8 <= n; ++i) {
    const uint8_t *__bidi_indexable rec = t + 4 + i * 8;
    size_t off = get32(rec + 4);
    if (off >= n) continue;
    if (get16(rec) == 3 && get16(rec + 2) == 0) symbol = off;
    if (get16(rec) == 1 && get16(rec + 2) == 0) mac = off;
  }
  for (uint32_t c = 0; c < 256; ++c) {
    uint32_t gid = 0;
    /* (3,0) codes usually sit at 0xf000, sometimes at 0xf100, 0xf200 or 0 */
    static const uint32_t bases[] = {0xf000, 0, 0xf100, 0xf200};
    for (size_t b = 0; symbol && !gid && b < 4; ++b)
      gid = lookup(t + symbol, n - symbol, bases[b] + c);
    uint32_t mac_gid = mac ? lookup(t + mac, n - mac, c) : 0;
    count = add_pair(pairs, count, NPDF_SFNT_RAW_CODE_BASE + c,
                     gid ? gid : mac_gid);
    if (c >= 32)
      count = add_pair(pairs, count, c < 128 ? c : npdf_enc_mac_roman_high[c - 128],
                       mac_gid);
  }
  return count;
}

int npdf_sfnt_add_cmap(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_sfnt_blob *out) {
  if (size < 12) return 0;
  uint32_t version = get32(data);
  if (version != 0x00010000u && version != 0x74727565u /* true */ &&
      version != 0x4f54544fu /* OTTO */)
    return 0;
  size_t tables = get16(data + 4), dir_end = 12 + tables * 16;
  if (!tables || tables == 0xffff || dir_end > size || size > 0x7fffffffu)
    return 0;
  cmap_pair pairs[512] = {{0, 0}};
  size_t count = 0;
  for (size_t i = 0; i < tables; ++i) {
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    size_t off = get32(rec + 8), len = get32(rec + 12);
    if (off > size || len > size - off || (len && off < dir_end)) return 0;
    if (get32(rec) == TAG_CMAP && !count) count = read_cmap(data + off, len, pairs);
  }
  if (!count) count = 1; /* U+0000 to .notdef: a cmap may not be empty here */

  /* One more directory entry moves every table by 16 bytes. */
  size_t cmap_at = (size + 16 + 3) & ~(size_t)3;
  size_t cmap_len = 28 + count * 12;
  size_t total = cmap_at + cmap_len;
  uint8_t *font = (uint8_t *)calloc(total, 1);
  if (!font) return 0;
  npdf_memcpy_bytes(font, data, 12);
  put16(font + 4, (uint32_t)tables + 1);
  /* First, so that it is found before a cmap the font already has. */
  put32(font + 12, TAG_CMAP);
  put32(font + 20, (uint32_t)cmap_at);
  put32(font + 24, (uint32_t)cmap_len);
  for (size_t i = 0; i < tables; ++i) {
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    uint8_t *__bidi_indexable to = font + 28 + i * 16;
    npdf_memcpy_bytes(to, rec, 16);
    put32(to + 8, get32(rec + 8) + 16);
  }
  if (size > dir_end)
    npdf_memcpy_bytes(font + dir_end + 16, data + dir_end, size - dir_end);

  uint8_t *__bidi_indexable t = font + cmap_at;
  put16(t + 2, 1);        /* one subtable */
  put16(t + 4, 3);        /* Windows, */
  put16(t + 6, 10);       /* full Unicode */
  put32(t + 8, 12);
  put16(t + 12, 12);      /* format 12 */
  put32(t + 16, (uint32_t)(16 + count * 12));
  put32(t + 24, (uint32_t)count);
  for (size_t i = 0; i < count; ++i) {
    put32(t + 28 + i * 12, pairs[i].code);
    put32(t + 32 + i * 12, pairs[i].code);
    put32(t + 36 + i * 12, pairs[i].gid);
  }
  free(_Take(out->data));
  out->size = total;
  out->data = font;
  return 1;
}

/* Offset of a table's data, 0 if it is missing. Like stb_truetype, take the
 * first entry with the tag. */
static size_t find_table(const uint8_t *__counted_by(size) data, size_t size,
                         uint32_t tag) {
  if (size < 12) return 0;
  size_t tables = get16(data + 4);
  for (size_t i = 0; i < tables && 12 + (i + 1) * 16 <= size; ++i) {
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    if (get32(rec) == tag) return get32(rec + 8);
  }
  return 0;
}

/* Offset of the Unicode cmap subtable stb_truetype would pick, 0 if none. */
static size_t unicode_subtable(const uint8_t *__counted_by(size) data,
                               size_t size) {
  size_t cmap = find_table(data, size, TAG_CMAP), found = 0;
  if (!cmap || cmap > size || size - cmap < 4) return 0;
  size_t tables = get16(data + cmap + 2);
  if (tables > (size - cmap - 4) / 8) return 0;
  for (size_t i = 0; i < tables; ++i) {
    const uint8_t *__bidi_indexable rec = data + cmap + 4 + i * 8;
    uint32_t platform = get16(rec), encoding = get16(rec + 2);
    if (platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10)))
      found = cmap + get32(rec + 4);
  }
  return found < size ? found : 0;
}

int npdf_sfnt_prepare(uint8_t *__counted_by(size) data, size_t size) {
  if (size < 12 || size > 0x7fffffffu) return 0;
  uint32_t version = get32(data);
  if (version != 0x00010000u && version != 0x74727565u &&
      version != 0x4f54544fu)
    return 0;
  if ((size_t)get16(data + 4) * 16 > size - 12) return 0;
  size_t head = find_table(data, size, 0x68656164u);
  size_t hhea = find_table(data, size, 0x68686561u);
  size_t hmtx = find_table(data, size, 0x686d7478u);
  size_t maxp = find_table(data, size, 0x6d617870u);
  size_t loca = find_table(data, size, 0x6c6f6361u);
  size_t glyf = find_table(data, size, 0x676c7966u);
  if (!head || head > size || size - head < 54 || !hhea || hhea > size ||
      size - hhea < 36 || !hmtx || hmtx > size || size - hmtx < 4 || !maxp ||
      maxp > size || size - maxp < 6 || !unicode_subtable(data, size))
    return 0;
  size_t glyphs = get16(data + maxp + 4);
  if (glyf) {
    uint32_t format = get16(data + head + 50);
    if (glyf >= size || !loca || loca >= size || format > 1) return 0;
    size_t entries = (size - loca) / (format ? 4 : 2);
    if (entries < 2) return 0;
    if (glyphs > entries - 1) glyphs = entries - 1;
  }
  /* A glyph past the long metrics has only a 2-byte side bearing. */
  size_t room = size - hmtx, metrics = get16(data + hhea + 34);
  if (metrics > room / 4) metrics = room / 4;
  if (!metrics) return 0;
  size_t bearings = (room - metrics * 4) / 2;
  if (glyphs > metrics + bearings) glyphs = metrics + bearings;
  put16(data + hhea + 34, (uint32_t)metrics);
  put16(data + maxp + 4, (uint32_t)glyphs);
  return 1;
}

int npdf_sfnt_glyph_index(const uint8_t *__counted_by(size) data, size_t size,
                          uint32_t code) {
  size_t at = unicode_subtable(data, size);
  uint32_t gid = at ? lookup(data + at, size - at, code) : 0;
  return gid <= 0xffff ? (int)gid : 0;
}

typedef struct {
  size_t loca, glyf;
  uint32_t glyphs, format;
  int budget; /* components left to visit: limits nested composites */
} outline_walk;

static int outline_ok(const uint8_t *__counted_by(size) data, size_t size,
                      outline_walk *w, uint32_t glyph, int depth) {
  if (glyph >= w->glyphs) return 1; /* stb_truetype draws nothing */
  if (depth > 8 || --w->budget < 0) return 0;
  size_t start, end;
  if (w->format) {
    start = get32(data + w->loca + (size_t)glyph * 4);
    end = get32(data + w->loca + (size_t)glyph * 4 + 4);
  } else {
    start = (size_t)get16(data + w->loca + (size_t)glyph * 2) * 2;
    end = (size_t)get16(data + w->loca + (size_t)glyph * 2 + 2) * 2;
  }
  if (start == end) return 1;
  size_t p = w->glyf + start;
  if (p > size || size - p < 10) return 0;
  uint32_t contours = get16(data + p);
  p += 10;
  if (contours == 0) return 1;
  if (contours < 0x8000) {
    if (size - p < (size_t)contours * 2 + 2) return 0;
    uint32_t points = 0, last_start = 0;
    for (uint32_t i = 0; i < contours; ++i, p += 2) {
      uint32_t last = get16(data + p);
      if (last < points) return 0; /* contour ends must increase */
      last_start = points;
      points = last + 1;
    }
    size_t instructions = get16(data + p);
    p += 2;
    if (size - p < instructions) return 0;
    p += instructions;
    size_t coords = 0;
    for (uint32_t i = 0; i < points;) {
      if (p >= size) return 0;
      uint8_t flag = data[p++];
      uint32_t repeat = 1;
      if (flag & 8) {
        if (p >= size) return 0;
        repeat += data[p++];
      }
      if (repeat > points - i) repeat = points - i;
      size_t bytes = (flag & 2 ? 1u : flag & 16 ? 0u : 2u) +
                     (flag & 4 ? 1u : flag & 32 ? 0u : 2u);
      coords += bytes * repeat;
      i += repeat;
      /* stb_truetype reads the point after an off-curve contour start */
      if (i == points && last_start + 1 == points && !(flag & 1)) return 0;
    }
    return size - p >= coords;
  }
  uint32_t flags;
  do {
    if (size - p < 4) return 0;
    flags = get16(data + p);
    uint32_t part = get16(data + p + 2);
    p += 4;
    size_t args = (flags & 1 ? 4u : 2u) +
                  (flags & 8 ? 2u : flags & 0x40 ? 4u : flags & 0x80 ? 8u : 0u);
    if (!(flags & 2)) return 0; /* point matching: stb_truetype asserts */
    if (part & 0x8000) return 0; /* stb_truetype reads it as negative */
    if (size - p < args) return 0;
    p += args;
    if (!outline_ok(data, size, w, part, depth + 1)) return 0;
  } while (flags & 0x20);
  return 1;
}

int npdf_sfnt_glyph_ok(const uint8_t *__counted_by(size) data, size_t size,
                       int glyph) {
  outline_walk w = {0, 0, 0, 0, 256};
  size_t head = find_table(data, size, 0x68656164u);
  size_t maxp = find_table(data, size, 0x6d617870u);
  w.loca = find_table(data, size, 0x6c6f6361u);
  w.glyf = find_table(data, size, 0x676c7966u);
  if (glyph < 0) return 0;
  if (!w.glyf) return 1; /* CFF outlines */
  w.format = get16(data + head + 50);
  w.glyphs = get16(data + maxp + 4);
  return outline_ok(data, size, &w, (uint32_t)glyph, 0);
}
