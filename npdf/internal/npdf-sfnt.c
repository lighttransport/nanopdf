/* SPDX-License-Identifier: Apache-2.0
 * npdf-sfnt.c — make embedded TrueType fonts loadable by stb_truetype
 */
#include "npdf-sfnt.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-encodings.h"

#define TAG_CMAP 0x636d6170u
#define TAG_CFF 0x43464620u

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

/* ---- CFF ----
 * stb_truetype takes a CFF table to be 512 MB long. The functions below follow
 * its parser step by step, with the real length `n` of the data at `c`, and
 * refuse whatever would leave the data or fail one of its assertions. */

typedef struct {
  size_t at, len;
} cff_span;

typedef struct {
  cff_span charstrings, gsubrs, subrs, fontdicts;
  size_t fdselect; /* 0 = not a CID font */
} cff_font;

static uint32_t cff_uint(const uint8_t *__counted_by(size) p, size_t size) {
  uint32_t v = 0;
  for (size_t i = 0; i < size; ++i) v = v << 8 | p[i];
  return v;
}

/* The INDEX at `at`. */
static int cff_index(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                     cff_span *out) {
  if (at > n || n - at < 2) return 0;
  size_t count = get16(c + at);
  out->at = at;
  out->len = 2;
  if (!count) return 1;
  if (n - at < 3) return 0;
  size_t width = c[at + 2];
  if (width < 1 || width > 4) return 0;
  size_t last = at + 3 + count * width;
  if (last > n || n - last < width) return 0;
  size_t bytes = cff_uint(c + last, width);
  if (!bytes || bytes - 1 > n - last - width) return 0;
  out->len = last + width + bytes - 1 - at;
  return 1;
}

static size_t cff_count(const uint8_t *__counted_by(n) c, size_t n,
                        cff_span index) {
  return index.len >= 2 && index.at + 2 <= n ? get16(c + index.at) : 0;
}

/* Element i of an INDEX that cff_index accepted; empty if it is damaged. The
 * 32-bit wraparound is stb_truetype's. */
static cff_span cff_element(const uint8_t *__counted_by(n) c, size_t n,
                            cff_span index, size_t i) {
  cff_span none = {0, 0}, found;
  size_t count = cff_count(c, n, index);
  if (i >= count) return none;
  size_t width = c[index.at + 2], entry = index.at + 3 + i * width;
  uint32_t start = cff_uint(c + entry, width);
  uint32_t len = cff_uint(c + entry + width, width) - start;
  uint32_t at = (uint32_t)(2 + (count + 1) * width) + start;
  if (at > index.len || len > index.len - at) return none;
  found.at = index.at + at;
  found.len = len;
  return found;
}

/* Read up to `count` integer operands of a DICT operator; the others keep their
 * value. Returns 0 on data stb_truetype asserts on. */
static int cff_dict_ints(const uint8_t *__counted_by(n) c, size_t n,
                         cff_span dict, uint32_t key, size_t count,
                         uint32_t *__counted_by(count) out) {
  size_t p = dict.at, end = dict.at + dict.len;
  if (end > n) return 0;
  while (p < end) {
    size_t start = p;
    while (p < end && c[p] >= 28) {
      uint32_t b = c[p];
      if (b == 31 || b == 255) return 0;
      if (b == 30) { /* real number: nibbles up to 0xf */
        for (++p; p < end;) {
          uint32_t v = c[p++];
          if ((v & 15) == 15 || v >> 4 == 15) break;
        }
      } else {
        size_t size = b == 28 ? 3 : b == 29 ? 5 : b < 247 ? 1 : 2;
        p = size < end - p ? p + size : end;
      }
    }
    size_t stop = p;
    uint32_t op = p < end ? c[p++] : 0;
    if (op == 12) op = 0x100 | (p < end ? c[p++] : 0u);
    if (op != key) continue;
    p = start;
    for (size_t i = 0; i < count && p < stop; ++i) {
      uint32_t b = c[p++], v = 0;
      if (b == 30) return 0;
      size_t more = b == 28 ? 2 : b == 29 ? 4 : b < 247 ? 0 : 1;
      for (size_t k = 0; k < more; ++k) v = v << 8 | (p < stop ? c[p++] : 0u);
      if (b >= 32 && b <= 246) v = b - 139;
      if (b >= 247 && b <= 250) v = (b - 247) * 256 + v + 108;
      if (b >= 251) v = 0u - (b - 251) * 256 - v - 108;
      out[i] = v;
    }
    return 1;
  }
  return 1;
}

/* The local subroutines a Top or Font DICT leads to; empty if none. */
static int cff_subrs(const uint8_t *__counted_by(n) c, size_t n, cff_span dict,
                     cff_span *out) {
  uint32_t loc[2] = {0, 0}, offset[1] = {0};
  out->at = out->len = 0;
  if (!cff_dict_ints(c, n, dict, 18, 2, loc)) return 0;
  if (!loc[0] || !loc[1]) return 1;
  if (loc[1] > n || loc[0] > n - loc[1]) return 0;
  cff_span private_dict = {loc[1], loc[0]};
  if (!cff_dict_ints(c, n, private_dict, 19, 1, offset)) return 0;
  return !offset[0] || cff_index(c, n, (uint32_t)(loc[1] + offset[0]), out);
}

static int cff_open(const uint8_t *__counted_by(n) c, size_t n, cff_font *f) {
  cff_span names, tops, strings;
  if (n < 4 || !cff_index(c, n, c[2], &names) ||
      !cff_index(c, n, names.at + names.len, &tops) || !cff_count(c, n, tops) ||
      !cff_index(c, n, tops.at + tops.len, &strings) ||
      !cff_index(c, n, strings.at + strings.len, &f->gsubrs))
    return 0;
  cff_span top = cff_element(c, n, tops, 0);
  uint32_t charstrings[1] = {0}, type[1] = {2}, fdarray[1] = {0};
  uint32_t fdselect[1] = {0};
  if (!cff_dict_ints(c, n, top, 17, 1, charstrings) ||
      !cff_dict_ints(c, n, top, 0x106, 1, type) ||
      !cff_dict_ints(c, n, top, 0x124, 1, fdarray) ||
      !cff_dict_ints(c, n, top, 0x125, 1, fdselect) ||
      !cff_subrs(c, n, top, &f->subrs) || type[0] != 2 || !charstrings[0])
    return 0;
  f->fdselect = 0;
  f->fontdicts.at = f->fontdicts.len = 0;
  if (fdarray[0]) {
    if (!fdselect[0] || fdselect[0] >= n ||
        !cff_index(c, n, fdarray[0], &f->fontdicts))
      return 0;
    f->fdselect = fdselect[0];
  }
  return cff_index(c, n, charstrings[0], &f->charstrings) &&
         cff_count(c, n, f->charstrings) > 0;
}

/* The Font DICT number of a glyph of a CID font, -1 if it has none. */
static int cff_fd(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                  uint32_t glyph) {
  if (at >= n) return -1;
  uint32_t format = c[at++];
  if (format == 0) return n - at > glyph ? c[at + glyph] : -1;
  if (format != 3 || n - at < 4) return -1;
  uint32_t ranges = get16(c + at), start = get16(c + at + 2);
  at += 4;
  for (uint32_t i = 0; i < ranges && n - at >= 3; ++i, at += 3) {
    uint32_t end = get16(c + at + 1);
    if (glyph >= start && glyph < end) return c[at];
    start = end;
  }
  return -1;
}

/* Run a charstring without drawing. Where stb_truetype gives up by itself, the
 * glyph is fine. The operator limit stops subroutines that multiply. */
static int cff_glyph_ok(const uint8_t *__counted_by(n) c, size_t n,
                        uint32_t glyph) {
  cff_font f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  if (!cff_open(c, n, &f) || glyph >= cff_count(c, n, f.charstrings)) return 0;
  if (f.fdselect) {
    int fd = cff_fd(c, n, f.fdselect, glyph);
    if (fd < 0 || (size_t)fd >= cff_count(c, n, f.fontdicts) ||
        !cff_subrs(c, n, cff_element(c, n, f.fontdicts, (size_t)fd), &f.subrs))
      return 0;
  }
  float stack[48];
  size_t sp = 0, hints = 0, depth = 0, return_at[10], return_end[10];
  int in_header = 1;
  cff_span code = cff_element(c, n, f.charstrings, glyph);
  size_t p = code.at, end = code.at + code.len;
  for (int budget = 200000; p < end; --budget) {
    if (budget == 0) return 0;
    uint32_t op = c[p++];
    if (op == 28 || op >= 32) {
      size_t more = op == 28 ? 2 : op < 247 ? 0 : op < 255 ? 1 : 4;
      uint32_t v = 0;
      for (size_t k = 0; k < more; ++k) v = v << 8 | (p < end ? c[p++] : 0u);
      if (sp >= 48) return 1;
      if (op == 255)
        stack[sp++] = (float)(int32_t)v / 65536.0f;
      else if (op == 28)
        stack[sp++] = (float)(int16_t)v;
      else if (op < 247)
        stack[sp++] = (float)((int)op - 139);
      else if (op < 251)
        stack[sp++] = (float)((int)(op - 247) * 256 + (int)v + 108);
      else
        stack[sp++] = (float)(-(int)(op - 251) * 256 - (int)v - 108);
      continue;
    }
    switch (op) {
      case 0x13: /* hintmask, cntrmask */
      case 0x14:
        if (in_header) hints += sp / 2;
        in_header = 0;
        if ((hints + 7) / 8 > end - p) return 0;
        p += (hints + 7) / 8;
        break;
      case 0x01: /* hstem, vstem, hstemhm, vstemhm */
      case 0x03:
      case 0x12:
      case 0x17:
        hints += sp / 2;
        break;
      case 0x04: /* vmoveto, rmoveto, hmoveto */
      case 0x15:
      case 0x16:
        in_header = 0;
        break;
      case 0x0a: /* callsubr, callgsubr */
      case 0x1d: {
        if (sp < 1 || depth >= 10) return 1;
        cff_span index = op == 0x0a ? f.subrs : f.gsubrs;
        size_t count = cff_count(c, n, index);
        int number = (int)stack[--sp] +
                     (count >= 33900 ? 32768 : count >= 1240 ? 1131 : 107);
        if (number < 0 || (size_t)number >= count) return 1;
        return_at[depth] = p;
        return_end[depth++] = end;
        code = cff_element(c, n, index, (size_t)number);
        p = code.at;
        end = code.at + code.len;
        if (p == end) return 1;
        continue;
      }
      case 0x0b: /* return */
        if (!depth) return 1;
        p = return_at[--depth];
        end = return_end[depth];
        continue;
      case 0x0e: /* endchar */
        return 1;
      case 0x0c: /* flex operators */
        if (p < end) ++p;
        break;
      default:
        break; /* path operators */
    }
    sp = 0;
  }
  return 1;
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
  } else {
    size_t cff = find_table(data, size, TAG_CFF);
    cff_font f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
    if (!cff || cff >= size || !cff_open(data + cff, size - cff, &f)) return 0;
    size_t count = cff_count(data + cff, size - cff, f.charstrings);
    if (glyphs > count) glyphs = count;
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
  if (!w.glyf) {
    size_t cff = find_table(data, size, TAG_CFF);
    return cff && cff < size &&
           cff_glyph_ok(data + cff, size - cff, (uint32_t)glyph);
  }
  w.format = get16(data + head + 50);
  w.glyphs = get16(data + maxp + 4);
  return outline_ok(data, size, &w, (uint32_t)glyph, 0);
}
