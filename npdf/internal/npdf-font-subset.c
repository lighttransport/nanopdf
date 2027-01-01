/* SPDX-License-Identifier: Apache-2.0
 * npdf-font-subset.c — cut a font down to the glyphs a PDF uses
 */
#include "npdf-font-subset.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-cff.h"
#include "npdf-encodings.h"
#include "npdf-sfnt-internal.h"
#include "npdf-type1.h"

#define TAG_CFF 0x43464620u
#define TAG_OS2 0x4f532f32u
#define TAG_CMAP 0x636d6170u
#define TAG_CVT 0x63767420u
#define TAG_FPGM 0x6670676du
#define TAG_GASP 0x67617370u
#define TAG_GLYF 0x676c7966u
#define TAG_HEAD 0x68656164u
#define TAG_HHEA 0x68686561u
#define TAG_HMTX 0x686d7478u
#define TAG_LOCA 0x6c6f6361u
#define TAG_MAXP 0x6d617870u
#define TAG_NAME 0x6e616d65u
#define TAG_POST 0x706f7374u
#define TAG_PREP 0x70726570u

static uint32_t get16(const uint8_t *__counted_by(2) p) {
  return (uint32_t)p[0] << 8 | p[1];
}
static uint32_t get32(const uint8_t *__counted_by(4) p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static int get16s(const uint8_t *__counted_by(2) p) {
  return (int16_t)get16(p);
}

/* ---- output ---- */

typedef struct {
  size_t size, cap;
  int failed;
  uint8_t *_Owned _Nullable __counted_by_or_null(cap) data;
} out_buf;

static int out_reserve(out_buf *b, size_t extra) {
  if (b->failed || extra > 0x7fffffffu - b->size) {
    b->failed = 1;
    return 0;
  }
  size_t need = b->size + extra;
  if (b->data && need <= b->cap) return 1;
  size_t cap = b->cap * 2 > need ? b->cap * 2 : need + 1024;
  uint8_t *_Owned _Nullable grown = (uint8_t *)malloc(cap);
  if (!grown) {
    b->failed = 1;
    return 0;
  }
  if (b->data && b->size) npdf_memcpy_bytes(grown, b->data, b->size);
  free(_Take(b->data));
  b->cap = cap;
  b->data = grown;
  return 1;
}
static void out_add(out_buf *b, const uint8_t *__counted_by(n) p, size_t n) {
  if (!n || !out_reserve(b, n) || !b->data) return;
  npdf_memcpy_bytes(b->data + b->size, p, n);
  b->size += n;
}
/* The low `bytes` bytes of v, big-endian. */
static void out_int(out_buf *b, uint32_t v, size_t bytes) {
  if (!out_reserve(b, bytes) || !b->data) return;
  for (size_t i = 0; i < bytes; ++i)
    b->data[b->size + i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
  b->size += bytes;
}
static void out_patch(out_buf *b, size_t at, uint32_t v, size_t bytes) {
  if (b->failed || !b->data || at + bytes > b->size) return;
  for (size_t i = 0; i < bytes; ++i)
    b->data[at + i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
}
static void out_append(out_buf *b, const out_buf *from) {
  if (from->failed) b->failed = 1;
  if (from->data) out_add(b, from->data, from->size);
}

/* ---- reading ---- */

/* A table, cut to what the data holds; empty if missing. */
static npdf_sfnt_span table_span(const uint8_t *__counted_by(size) data,
                                 size_t size, uint32_t tag) {
  npdf_sfnt_span s = {0, 0};
  if (size < 12) return s;
  size_t tables = get16(data + 4);
  for (size_t i = 0; i < tables && 12 + (i + 1) * 16 <= size; ++i) {
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    if (get32(rec) != tag) continue;
    size_t at = get32(rec + 8), len = get32(rec + 12);
    if (at >= size) return s;
    s.at = at;
    s.len = len < size - at ? len : size - at;
    return s;
  }
  return s;
}

/* Offset of a glyph's entry in hmtx: 4 bytes for one of the long metrics,
 * otherwise 2 bytes with only the side bearing. */
static int glyph_metrics(const uint8_t *__counted_by(size) data, size_t size,
                         uint32_t glyph, uint32_t *advance, uint32_t *bearing) {
  size_t hhea = npdf_sfnt_table(data, size, TAG_HHEA);
  size_t hmtx = npdf_sfnt_table(data, size, TAG_HMTX);
  *advance = *bearing = 0;
  if (!hhea || hhea > size || size - hhea < 36 || !hmtx || hmtx > size)
    return 0;
  size_t longs = get16(data + hhea + 34), room = size - hmtx;
  if (!longs || longs * 4 > room) return 0;
  size_t entry = glyph < longs ? glyph : longs - 1;
  *advance = get16(data + hmtx + entry * 4);
  size_t at = glyph < longs ? entry * 4 + 2 : longs * 4 + (glyph - longs) * 2;
  if (at + 2 <= room) *bearing = get16(data + hmtx + at);
  return 1;
}

int npdf_font_advance(const uint8_t *__counted_by(size) data, size_t size,
                      uint32_t glyph) {
  uint32_t advance = 0, bearing = 0;
  glyph_metrics(data, size, glyph, &advance, &bearing);
  return (int)advance;
}

int npdf_font_read_metrics(const uint8_t *__counted_by(size) data, size_t size,
                           npdf_font_metrics *out) {
  npdf_sfnt_span head = table_span(data, size, TAG_HEAD);
  npdf_sfnt_span hhea = table_span(data, size, TAG_HHEA);
  npdf_sfnt_span os2 = table_span(data, size, TAG_OS2);
  npdf_sfnt_span post = table_span(data, size, TAG_POST);
  if (head.len < 54 || hhea.len < 36) return 0;
  /* Refuse a truncated file. */
  for (size_t i = 0; i < get16(data + 4); ++i) {
    if (12 + (i + 1) * 16 > size) return 0;
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    if (get32(rec + 8) > size || get32(rec + 12) > size - get32(rec + 8)) return 0;
  }
  int upem = (int)get16(data + head.at + 18);
  if (upem < 16) return 0;
  out->units_per_em = upem;
  out->is_cff = npdf_sfnt_table(data, size, TAG_GLYF) == 0;
  for (size_t i = 0; i < 4; ++i)
    out->bbox[i] = get16s(data + head.at + 36 + i * 2) * 1000 / upem;
  out->ascent = get16s(data + hhea.at + 4) * 1000 / upem;
  out->descent = get16s(data + hhea.at + 6) * 1000 / upem;
  out->cap_height = out->ascent;
  if (os2.len >= 90 && get16(data + os2.at) >= 2)
    out->cap_height = get16s(data + os2.at + 88) * 1000 / upem;
  out->italic_angle =
      post.len >= 8 ? (int32_t)get32(data + post.at + 4) / 65536.0 : 0;
  return 1;
}

/* ---- TrueType ---- */

typedef struct {
  npdf_sfnt_span glyf, loca;
  uint32_t glyphs, long_loca;
} tt_source;

/* Where a glyph's outline is; empty for one without an outline. */
static int tt_glyph(const uint8_t *__counted_by(size) data, size_t size,
                    const tt_source *t, uint32_t glyph, npdf_sfnt_span *out) {
  out->at = out->len = 0;
  if (glyph >= t->glyphs) return 1;
  size_t start, end, entry = t->loca.at + (size_t)glyph * (t->long_loca ? 4 : 2);
  if (entry > size || size - entry < (t->long_loca ? 8u : 4u)) return 0;
  if (t->long_loca) {
    start = get32(data + entry);
    end = get32(data + entry + 4);
  } else {
    start = (size_t)get16(data + entry) * 2;
    end = (size_t)get16(data + entry + 2) * 2;
  }
  if (start > end || end > size - t->glyf.at) return 0;
  out->at = t->glyf.at + start;
  out->len = end - start;
  return 1;
}

typedef struct {
  size_t total;
  uint16_t *_Owned _Nullable __counted_by_or_null(65536) order;  /* new -> old */
  uint16_t *_Owned _Nullable __counted_by_or_null(65536) number; /* old -> new */
} tt_numbers;

/* Give the parts of the composite glyph that was just added to `glyf` their
 * new numbers, appending parts not seen before. */
static int tt_renumber(out_buf *glyf, size_t at, size_t len, tt_numbers *m) {
  if (!glyf->data || !m->order || !m->number) return 0;
  uint32_t flags;
  size_t p = 10;
  do {
    if (p + 4 > len) return 0;
    flags = get16(glyf->data + at + p);
    uint32_t part = get16(glyf->data + at + p + 2);
    if (part && !m->number[part]) {
      if (m->total >= 65535) return 0;
      m->number[part] = (uint16_t)m->total;
      m->order[m->total++] = (uint16_t)part;
    }
    out_patch(glyf, at + p + 2, m->number[part], 2);
    p += 4 + (flags & 1 ? 4u : 2u) +
         (flags & 8 ? 2u : flags & 0x40 ? 4u : flags & 0x80 ? 8u : 0u);
  } while (flags & 0x20);
  return 1;
}

static uint32_t checksum(const out_buf *b, size_t from, size_t to) {
  uint32_t sum = 0;
  if (!b->data) return 0;
  for (size_t p = from; p + 4 <= to; p += 4) sum += get32(b->data + p);
  return sum;
}

/* Finish the table that starts at `start`: pad it and fill its directory entry. */
static void tt_table(out_buf *b, size_t *entry, uint32_t tag, size_t start) {
  size_t len = b->size - start;
  while (b->size & 3 && !b->failed) out_int(b, 0, 1);
  out_patch(b, *entry, tag, 4);
  out_patch(b, *entry + 4, checksum(b, start, b->size), 4);
  out_patch(b, *entry + 8, (uint32_t)start, 4);
  out_patch(b, *entry + 12, (uint32_t)len, 4);
  *entry += 16;
}

/* A (3,1) format 4 cmap with a segment for each character. */
static void tt_cmap(out_buf *b, const uint16_t *__counted_by(count) chars,
                    size_t count) {
  size_t used = 0;
  for (size_t i = 0; i < count; ++i) used += chars[i] != 0;
  if (used > 8000) used = 8000; /* a 16-bit length */
  uint32_t segs = (uint32_t)used + 1, power = 1, log = 0;
  while (power * 2 <= segs) {
    power *= 2;
    ++log;
  }
  out_int(b, 0, 2);
  out_int(b, 1, 2);
  out_int(b, 3, 2);
  out_int(b, 1, 2);
  out_int(b, 12, 4);
  out_int(b, 4, 2);
  out_int(b, 16 + segs * 8, 2);
  out_int(b, 0, 2);
  out_int(b, segs * 2, 2);
  out_int(b, power * 2, 2);
  out_int(b, log, 2);
  out_int(b, (segs - power) * 2, 2);
  /* end codes, padding, start codes, deltas, range offsets */
  for (int part = 0; part < 4; ++part) {
    size_t done = 0;
    for (size_t i = 0; i < count && done < used; ++i) {
      if (!chars[i]) continue;
      ++done;
      out_int(b, part < 2 ? chars[i] : part == 2 ? (uint32_t)i - chars[i] : 0, 2);
    }
    out_int(b, part < 2 ? 0xffff : part == 2 ? 1 : 0, 2);
    if (part == 0) out_int(b, 0, 2);
  }
}

/* The font directory with room for `tables` entries. */
static void tt_directory(out_buf *b, uint32_t tables) {
  uint32_t power = 1, log = 0;
  while (power * 2 <= tables) {
    power *= 2;
    ++log;
  }
  out_int(b, 0x00010000u, 4);
  out_int(b, tables, 2);
  out_int(b, power * 16, 2);
  out_int(b, log, 2);
  out_int(b, (tables - power) * 16, 2);
  for (uint32_t i = 0; i < tables * 4; ++i) out_int(b, 0, 4);
}

static int tt_subset(const uint8_t *__counted_by(size) data, size_t size,
                     const uint16_t *__counted_by(count) glyphs,
                     const uint16_t *_Nullable __counted_by_or_null(count) chars,
                     size_t count, tt_numbers *m, out_buf *glyf, out_buf *loca,
                     out_buf *b) {
  npdf_sfnt_span head = table_span(data, size, TAG_HEAD);
  npdf_sfnt_span hhea = table_span(data, size, TAG_HHEA);
  npdf_sfnt_span maxp = table_span(data, size, TAG_MAXP);
  tt_source t = {table_span(data, size, TAG_GLYF),
                 table_span(data, size, TAG_LOCA), 0, 0};
  if (head.len < 54 || hhea.len < 36 || maxp.len < 6 || !t.glyf.len ||
      !t.loca.len || !m->order || !m->number)
    return 0;
  t.glyphs = get16(data + maxp.at + 4);
  t.long_loca = get16(data + head.at + 50);
  for (size_t i = 0; i < count; ++i) {
    m->order[i] = glyphs[i];
    if (glyphs[i] && !m->number[glyphs[i]]) m->number[glyphs[i]] = (uint16_t)i;
  }
  m->total = count;
  for (size_t i = 0; i < m->total; ++i) {
    npdf_sfnt_span outline;
    if (!tt_glyph(data, size, &t, m->order[i], &outline)) return 0;
    size_t at = glyf->size;
    out_int(loca, (uint32_t)at, 4);
    out_add(glyf, data + outline.at, outline.len);
    if (glyf->failed) return 0;
    if (outline.len >= 10 && get16s(data + outline.at) < 0 &&
        !tt_renumber(glyf, at, outline.len, m))
      return 0;
    while (glyf->size & 3 && !glyf->failed) out_int(glyf, 0, 1);
  }
  out_int(loca, (uint32_t)glyf->size, 4);

  static const uint32_t hinting[3] = {TAG_CVT, TAG_FPGM, TAG_PREP};
  uint32_t tables = 6;
  if (chars) ++tables;
  for (size_t i = 0; i < 3; ++i)
    if (table_span(data, size, hinting[i]).len) ++tables;
  tt_directory(b, tables);

  /* tables in the order of their tags */
  size_t entry = 12, start = b->size;
  if (chars) {
    tt_cmap(b, chars, count);
    tt_table(b, &entry, TAG_CMAP, start);
  }
  for (size_t i = 0; i < 2; ++i) {
    npdf_sfnt_span s = table_span(data, size, hinting[i]);
    if (!s.len) continue;
    start = b->size;
    out_add(b, data + s.at, s.len);
    tt_table(b, &entry, hinting[i], start);
  }
  start = b->size;
  out_append(b, glyf);
  tt_table(b, &entry, TAG_GLYF, start);
  size_t head_at = start = b->size;
  out_add(b, data + head.at, 54);
  out_patch(b, start + 8, 0, 4); /* checksum adjustment, set below */
  out_patch(b, start + 50, 1, 2);
  tt_table(b, &entry, TAG_HEAD, start);
  start = b->size;
  out_add(b, data + hhea.at, 36);
  out_patch(b, start + 34, (uint32_t)m->total, 2);
  tt_table(b, &entry, TAG_HHEA, start);
  start = b->size;
  for (size_t i = 0; i < m->total; ++i) {
    uint32_t advance, bearing;
    glyph_metrics(data, size, m->order[i], &advance, &bearing);
    out_int(b, advance, 2);
    out_int(b, bearing, 2);
  }
  tt_table(b, &entry, TAG_HMTX, start);
  start = b->size;
  out_append(b, loca);
  tt_table(b, &entry, TAG_LOCA, start);
  start = b->size;
  out_add(b, data + maxp.at, maxp.len);
  out_patch(b, start + 4, (uint32_t)m->total, 2);
  tt_table(b, &entry, TAG_MAXP, start);
  npdf_sfnt_span prep = table_span(data, size, TAG_PREP);
  if (prep.len) {
    start = b->size;
    out_add(b, data + prep.at, prep.len);
    tt_table(b, &entry, TAG_PREP, start);
  }
  out_patch(b, head_at + 8, 0xb1b0afbau - checksum(b, 0, b->size), 4);
  return !b->failed;
}

/* Mark the parts of marked composite glyphs too. */
static int tt_close(const uint8_t *__counted_by(size) data, size_t size,
                    const tt_source *t, uint8_t *__counted_by(NPDF_FONT_MARKS) keep) {
  /* Parts may come before the glyph that uses them. */
  for (int more = 1, pass = 0; more; ++pass) {
    more = 0;
    if (pass > 16) return 0;
    for (uint32_t g = 0; g < t->glyphs; ++g) {
      npdf_sfnt_span o;
      if (keep[g] != 1) continue;
      keep[g] = 2; /* looked at */
      if (!tt_glyph(data, size, t, g, &o)) return 0;
      if (o.len < 10 || get16s(data + o.at) >= 0) continue;
      const uint8_t *__bidi_indexable p = data + o.at;
      uint32_t flags;
      size_t at = 10;
      do {
        if (at + 4 > o.len) return 0;
        flags = get16(p + at);
        uint32_t part = get16(p + at + 2);
        if (part < t->glyphs && !keep[part]) {
          keep[part] = 1;
          more = 1;
        }
        at += 4 + (flags & 1 ? 4u : 2u) +
              (flags & 8 ? 2u : flags & 0x40 ? 4u : flags & 0x80 ? 8u : 0u);
      } while (flags & 0x20);
    }
  }
  return 1;
}

/* Whether all tables are inside the data and none share any of it. Readers
 * make different things of fonts where that is not so. */
static int sound_directory(const uint8_t *__counted_by(size) data, size_t size) {
  if (size < 12) return 0;
  size_t tables = get16(data + 4), end = 12 + tables * 16;
  if (!tables || tables > 256 || end > size) return 0;
  for (size_t i = 0; i < tables; ++i) {
    const uint8_t *__bidi_indexable a = data + 12 + i * 16;
    size_t at = get32(a + 8), len = get32(a + 12);
    if (!len) continue;
    if (at < end || at > size || len > size - at) return 0;
    for (size_t k = 0; k < i; ++k) {
      const uint8_t *__bidi_indexable b = data + 12 + k * 16;
      size_t from = get32(b + 8), n = get32(b + 12);
      if (n && at < from + n && from < at + len) return 0;
    }
  }
  return 1;
}

static int tt_trim(const uint8_t *__counted_by(size) data, size_t size,
                   uint8_t *__counted_by(NPDF_FONT_MARKS) keep, int cmap,
                   out_buf *glyf, out_buf *loca, out_buf *b) {
  /* in the order of their tags */
  static const uint32_t tags[] = {TAG_OS2,  TAG_CMAP, TAG_CVT,  TAG_FPGM, TAG_GASP,
                                  TAG_GLYF, TAG_HEAD, TAG_HHEA, TAG_HMTX, TAG_LOCA,
                                  TAG_MAXP, TAG_NAME, TAG_POST, TAG_PREP};
  const size_t tag_count = sizeof(tags) / sizeof(tags[0]);
  npdf_sfnt_span head = table_span(data, size, TAG_HEAD);
  npdf_sfnt_span hhea = table_span(data, size, TAG_HHEA);
  npdf_sfnt_span maxp = table_span(data, size, TAG_MAXP);
  tt_source t = {table_span(data, size, TAG_GLYF),
                 table_span(data, size, TAG_LOCA), 0, 0};
  if (head.len < 54 || hhea.len < 36 || maxp.len < 6 || !t.glyf.len ||
      !t.loca.len)
    return 0;
  t.glyphs = get16(data + maxp.at + 4);
  t.long_loca = get16(data + head.at + 50);
  const uint32_t longs = get16(data + hhea.at + 34);
  if (!sound_directory(data, size) || !t.glyphs || !tt_close(data, size, &t, keep)) return 0;
  for (uint32_t g = 0; g < t.glyphs; ++g) {
    npdf_sfnt_span outline = {0, 0};
    if (keep[g] && !tt_glyph(data, size, &t, g, &outline)) return 0;
    out_int(loca, (uint32_t)glyf->size, 4);
    if (outline.len) out_add(glyf, data + outline.at, outline.len);
    while (glyf->size & 3 && !glyf->failed) out_int(glyf, 0, 1);
  }
  out_int(loca, (uint32_t)glyf->size, 4);
  /* A font may not be without outlines. */
  if (!glyf->size) out_int(glyf, 0, 4);

  uint32_t tables = 0;
  for (size_t i = 0; i < tag_count; ++i)
    if (table_span(data, size, tags[i]).len &&
        (cmap || (tags[i] != TAG_CMAP && tags[i] != TAG_POST)))
      ++tables;
  tt_directory(b, tables);
  size_t entry = 12, head_at = 0;
  for (size_t i = 0; i < tag_count; ++i) {
    const uint32_t tag = tags[i];
    npdf_sfnt_span s = table_span(data, size, tag);
    if (!s.len || (!cmap && (tag == TAG_CMAP || tag == TAG_POST))) continue;
    size_t start = b->size;
    if (tag == TAG_GLYF) {
      out_append(b, glyf);
    } else if (tag == TAG_LOCA) {
      out_append(b, loca);
    } else {
      out_add(b, data + s.at, s.len);
    }
    if (tag == TAG_HEAD) {
      head_at = start;
      out_patch(b, start + 8, 0, 4); /* checksum adjustment, set below */
      out_patch(b, start + 50, 1, 2);
    }
    /* Metrics of emptied glyphs, but the last long one serves others too. */
    for (uint32_t g = 0; tag == TAG_HMTX && g < t.glyphs; ++g) {
      const size_t at = g < longs ? (size_t)g * 4
                                  : (size_t)longs * 4 + (size_t)(g - longs) * 2;
      if (keep[g] || g + 1 == longs || at + (g < longs ? 4 : 2) > s.len) continue;
      out_patch(b, start + at, 0, g < longs ? 4 : 2);
    }
    tt_table(b, &entry, tag, start);
  }
  out_patch(b, head_at + 8, 0xb1b0afbau - checksum(b, 0, b->size), 4);
  return !b->failed;
}

size_t npdf_font_mark_code(const uint8_t *__counted_by(size) data, size_t size,
                           uint32_t code, uint32_t unicode,
                           uint8_t *__counted_by(NPDF_FONT_MARKS) used) {
  npdf_sfnt_span s = table_span(data, size, TAG_CMAP);
  size_t found = 0;
  if (s.len < 4) return 0;
  const uint8_t *__bidi_indexable t = data + s.at;
  const uint32_t codes[] = {code, 0xf000 + code, 0xf100 + code, 0xf200 + code, unicode};
  size_t tables = get16(t + 2);
  for (size_t i = 0; i < tables && 4 + (i + 1) * 8 <= s.len; ++i) {
    size_t off = get32(t + 8 + i * 8);
    if (off >= s.len) continue;
    for (size_t k = 0; k < sizeof(codes) / sizeof(codes[0]) + 128; ++k) {
      uint32_t c;
      if (k < sizeof(codes) / sizeof(codes[0])) {
        c = codes[k];
      } else { /* the character in the Mac OS Roman encoding */
        const size_t high = k - sizeof(codes) / sizeof(codes[0]);
        if (npdf_enc_mac_roman_high[high] != unicode) continue;
        c = 128 + (uint32_t)high;
      }
      uint32_t gid = npdf_sfnt_cmap_lookup(t + off, s.len - off, c);
      if (!gid || gid >= NPDF_FONT_MARKS) continue;
      used[gid] = 1;
      ++found;
    }
  }
  return found;
}

/* ---- CFF ---- */

/* The next operator of a DICT, `item` covering its operands too. */
static int dict_next(const uint8_t *__counted_by(n) c, size_t n, size_t *pos,
                     size_t end, npdf_sfnt_span *item, uint32_t *op) {
  size_t p = *pos;
  if (end > n) return 0;
  item->at = p;
  while (p < end && c[p] >= 28) {
    uint32_t b = c[p++];
    if (b == 30) {
      while (p < end) {
        uint32_t v = c[p++];
        if ((v & 15) == 15 || v >> 4 == 15) break;
      }
    } else {
      size_t more = b == 28 ? 2 : b == 29 ? 4 : b < 247 ? 0 : 1;
      p = more < end - p ? p + more : end;
    }
  }
  if (p >= end) return 0;
  *op = c[p++];
  if (*op == 12) {
    if (p >= end) return 0;
    *op = 0x100 | c[p++];
  }
  item->len = p - item->at;
  *pos = p;
  return 1;
}

static void copy_operator(out_buf *b, const uint8_t *__counted_by(n) c, size_t n,
                          npdf_sfnt_span dict, uint32_t key) {
  npdf_sfnt_span item;
  size_t p = dict.at;
  uint32_t op = 0;
  while (dict_next(c, n, &p, dict.at + dict.len, &item, &op)) {
    if (op != key) continue;
    out_add(b, c + item.at, item.len);
    return;
  }
}

/* A five-byte integer operand; returns where its value is, for patching. */
static size_t dict_int(out_buf *b, uint32_t v) {
  out_int(b, 29, 1);
  out_int(b, v, 4);
  return b->size - 4;
}

/* An INDEX of pieces of `c`. */
static void write_index(out_buf *b, const uint8_t *__counted_by(n) c, size_t n,
                        const npdf_sfnt_span *__counted_by(count) pieces,
                        size_t count) {
  out_int(b, (uint32_t)count, 2);
  if (!count) return;
  size_t total = 1;
  for (size_t i = 0; i < count; ++i) total += pieces[i].len;
  size_t width = total < 0x100 ? 1 : total < 0x10000 ? 2 : total < 0x1000000 ? 3 : 4;
  out_int(b, (uint32_t)width, 1);
  size_t offset = 1;
  out_int(b, 1, width);
  for (size_t i = 0; i < count; ++i) {
    offset += pieces[i].len;
    out_int(b, (uint32_t)offset, width);
  }
  for (size_t i = 0; i < count; ++i) {
    if (pieces[i].len && pieces[i].at <= n && pieces[i].len <= n - pieces[i].at)
      out_add(b, c + pieces[i].at, pieces[i].len);
    else if (pieces[i].len)
      b->failed = 1;
  }
}

/* Subroutines keep their numbers; unused ones become empty. */
static void write_subrs(out_buf *b, const uint8_t *__counted_by(n) c, size_t n,
                        npdf_sfnt_span index,
                        const uint8_t *__counted_by(65536) used,
                        npdf_sfnt_span *__counted_by(65536) pieces) {
  size_t count = npdf_sfnt_cff_count(c, n, index);
  for (size_t i = 0; i < count && i < 65536; ++i) {
    npdf_sfnt_span none = {0, 0};
    pieces[i] = used[i] ? npdf_sfnt_cff_element(c, n, index, i) : none;
  }
  write_index(b, c, n, pieces, count);
}

/* The Private DICT that a DICT refers to, with its subroutines behind it. */
static int write_private(out_buf *b, const uint8_t *__counted_by(n) c, size_t n,
                         npdf_sfnt_span dict, const uint8_t *__counted_by(65536) used,
                         npdf_sfnt_span *__counted_by(65536) pieces, size_t *length) {
  npdf_sfnt_span subrs = {0, 0}, item;
  uint32_t loc[2] = {0, 0}, op = 0;
  if (!npdf_sfnt_cff_dict_ints(c, n, dict, 18, 2, loc) ||
      !npdf_sfnt_cff_subrs(c, n, dict, &subrs) || loc[1] > n || loc[0] > n - loc[1])
    return 0;
  size_t at = b->size, p = loc[1];
  while (dict_next(c, n, &p, (size_t)loc[1] + loc[0], &item, &op))
    if (op != 19) out_add(b, c + item.at, item.len);
  *length = b->size - at;
  if (npdf_sfnt_cff_count(c, n, subrs)) {
    *length += 6;
    dict_int(b, (uint32_t)*length);
    out_int(b, 19, 1);
    write_subrs(b, c, n, subrs, used, pieces);
  }
  return 1;
}

/* With `used`, only marked glyphs keep their outline. With `cids`, those are
 * the CIDs of the glyphs and the font stays in its character collection. */
static int cff_subset(const uint8_t *__counted_by(n) c, size_t n,
                      const uint16_t *__counted_by(count) glyphs, size_t count,
                      const uint8_t *_Nullable __counted_by_or_null(NPDF_FONT_MARKS) used,
                      const uint16_t *_Nullable __counted_by_or_null(count) cids,
                      uint8_t *__counted_by(NPDF_SFNT_MARKS) marks,
                      npdf_sfnt_span *__counted_by(65536) pieces,
                      out_buf *dicts, out_buf *b) {
  npdf_sfnt_cff f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  if (!npdf_sfnt_cff_open(c, n, &f)) return 0;

  /* Number the Font DICTs in use and find the global subroutines. */
  int fd_number[256];
  uint8_t fd_used[256];
  size_t fds = 0;
  for (size_t i = 0; i < 256; ++i) {
    fd_number[i] = -1;
    fd_used[i] = 0;
  }
  npdf_memset_bytes(marks, 0, NPDF_SFNT_MARKS);
  for (size_t i = 0; i < count; ++i) {
    if (used && !used[glyphs[i]]) continue;
    int fd = f.fdselect ? npdf_sfnt_cff_fd(c, n, f.fdselect, glyphs[i]) : 0;
    if (fd < 0 || fd > 255 ||
        !npdf_sfnt_cff_walk(c, n, glyphs[i], marks, NPDF_SFNT_MARKS))
      return 0;
    if (fd_number[fd] < 0) {
      fd_used[fds] = (uint8_t)fd;
      fd_number[fd] = (int)fds++;
    }
  }

  /* header, Name INDEX, Top DICT INDEX, String INDEX, global subroutines */
  static const uint8_t header[] = {1, 0, 4, 4, 0, 1, 1, 1, 7,
                                   'S', 'u', 'b', 's', 'e', 't'};
  static const uint8_t strings[] = {0,   2,   1,   1,   6,   14,  'A', 'd', 'o',
                                    'b', 'e', 'I', 'd', 'e', 'n', 't', 'i', 't',
                                    'y'};
  static const uint8_t ros[] = {248, 27, 248, 28, 139, 12, 30}; /* 391 392 0 */
  out_add(b, header, sizeof(header));
  out_int(b, 1, 2);
  out_int(b, 2, 1);
  out_int(b, 1, 2);
  size_t top_end = b->size;
  out_int(b, 0, 2);
  size_t top = b->size;
  uint32_t cid_count = (uint32_t)count;
  if (cids) {
    copy_operator(b, c, n, f.top, 0x11e);
    for (size_t i = 0; i < count; ++i)
      if (cids[i] >= cid_count) cid_count = (uint32_t)cids[i] + 1;
  } else {
    out_add(b, ros, sizeof(ros));
  }
  copy_operator(b, c, n, f.top, 0x107); /* FontMatrix */
  copy_operator(b, c, n, f.top, 5);     /* FontBBox */
  dict_int(b, cid_count);
  out_int(b, 0x0c22, 2); /* CIDCount */
  size_t charset = dict_int(b, 0);
  out_int(b, 15, 1);
  size_t charstrings = dict_int(b, 0);
  out_int(b, 17, 1);
  size_t fdselect = dict_int(b, 0);
  out_int(b, 0x0c25, 2);
  size_t fdarray = dict_int(b, 0);
  out_int(b, 0x0c24, 2);
  if (b->size - top + 1 > 0xffff) return 0;
  out_patch(b, top_end, (uint32_t)(b->size - top + 1), 2);
  if (cids) {
    npdf_sfnt_span own;
    if (!npdf_sfnt_cff_index(c, n, f.top.at + f.top.len, &own)) return 0;
    out_add(b, c + own.at, own.len);
  } else {
    out_add(b, strings, sizeof(strings));
  }
  write_subrs(b, c, n, f.gsubrs, marks, pieces);

  /* CID = glyph number */
  out_patch(b, charset, (uint32_t)b->size, 4);
  if (count > 1 && cids) {
    out_int(b, 2, 1);
    for (size_t i = 1, next; i < count; i = next) {
      next = i + 1;
      while (next < count && cids[next] == cids[i] + (next - i)) ++next;
      out_int(b, cids[i], 2);
      out_int(b, (uint32_t)(next - i - 1), 2);
    }
  } else if (count > 1) {
    out_int(b, 2, 1);
    out_int(b, 1, 2);
    out_int(b, (uint32_t)count - 2, 2);
  } else {
    out_int(b, 0, 1);
  }

  out_patch(b, fdselect, (uint32_t)b->size, 4);
  out_int(b, 3, 1);
  size_t ranges_at = b->size, ranges = 0;
  int last = -1;
  out_int(b, 0, 2);
  for (size_t i = 0; i < count; ++i) {
    if (used && !used[glyphs[i]] && i) continue;
    int fd = f.fdselect ? npdf_sfnt_cff_fd(c, n, f.fdselect, glyphs[i]) : 0;
    if (fd < 0 || fd > 255 || fd_number[fd] < 0) return 0;
    if (fd_number[fd] == last) continue;
    last = fd_number[fd];
    out_int(b, (uint32_t)i, 2);
    out_int(b, (uint32_t)last, 1);
    ++ranges;
  }
  out_int(b, (uint32_t)count, 2);
  out_patch(b, ranges_at, (uint32_t)ranges, 2);

  out_patch(b, charstrings, (uint32_t)b->size, 4);
  npdf_sfnt_span empty = {0, 1}; /* any byte that says endchar */
  while (used && empty.at < n && c[empty.at] != 14) ++empty.at;
  if (empty.at >= n) return 0;
  for (size_t i = 0; i < count; ++i)
    pieces[i] = used && !used[glyphs[i]]
                    ? empty
                    : npdf_sfnt_cff_element(c, n, f.charstrings, glyphs[i]);
  write_index(b, c, n, pieces, count);

  /* Private DICTs with their subroutines, and the Font DICTs */
  npdf_sfnt_span *dict_at = (npdf_sfnt_span *)calloc(256, sizeof(npdf_sfnt_span));
  if (!dict_at) return 0;
  for (size_t k = 0; k < fds && k < 256; ++k) {
    npdf_sfnt_span dict = f.fdselect ? npdf_sfnt_cff_element(
                                           c, n, f.fontdicts, fd_used[k])
                                     : f.top;
    npdf_memset_bytes(marks + 65536, 0, 65536);
    for (size_t i = 0; i < count; ++i) {
      if (used && !used[glyphs[i]]) continue;
      if (f.fdselect && npdf_sfnt_cff_fd(c, n, f.fdselect, glyphs[i]) != fd_used[k]) continue;
      if (!npdf_sfnt_cff_walk(c, n, glyphs[i], marks, NPDF_SFNT_MARKS)) {
        free(dict_at);
        return 0;
      }
    }
    size_t private_at = b->size, private_len = 0;
    if (!write_private(b, c, n, dict, marks + 65536, pieces, &private_len)) {
      free(dict_at);
      return 0;
    }
    dict_at[k].at = dicts->size;
    if (f.fdselect) copy_operator(dicts, c, n, dict, 0x107);
    dict_int(dicts, (uint32_t)private_len);
    dict_int(dicts, (uint32_t)private_at);
    out_int(dicts, 18, 1);
    dict_at[k].len = dicts->size - dict_at[k].at;
  }
  if (dicts->failed || !dicts->data) {
    free(dict_at);
    return 0;
  }
  out_patch(b, fdarray, (uint32_t)b->size, 4);
  write_index(b, dicts->data, dicts->size, dict_at, fds);
  free(dict_at);
  return !b->failed;
}

/* ---- both ---- */

int npdf_font_can_subset(const uint8_t *__counted_by(size) data, size_t size,
                         uint32_t glyph) {
  npdf_sfnt_span maxp = table_span(data, size, TAG_MAXP);
  if (maxp.len < 6 || glyph >= get16(data + maxp.at + 4) ||
      !npdf_sfnt_glyph_ok(data, size, (int)glyph))
    return 0;
  npdf_sfnt_span cff = table_span(data, size, TAG_CFF);
  if (npdf_sfnt_table(data, size, TAG_GLYF)) {
    npdf_sfnt_span head = table_span(data, size, TAG_HEAD), outline;
    tt_source t = {table_span(data, size, TAG_GLYF),
                   table_span(data, size, TAG_LOCA), 0, 0};
    if (head.len < 54) return 0;
    t.glyphs = glyph + 1;
    t.long_loca = get16(data + head.at + 50);
    return tt_glyph(data, size, &t, glyph, &outline);
  }
  if (!cff.len) return 0;
  uint8_t *marks = (uint8_t *)calloc(NPDF_SFNT_MARKS, 1);
  if (!marks) return 0;
  int ok = npdf_sfnt_cff_walk(data + cff.at, cff.len, glyph, marks,
                              NPDF_SFNT_MARKS);
  free(marks);
  return ok;
}

int npdf_font_subset(const uint8_t *__counted_by(size) data, size_t size,
                     const uint16_t *__counted_by(count) glyphs,
                     const uint16_t *_Nullable __counted_by_or_null(count) chars,
                     size_t count, npdf_sfnt_blob *out) {
  free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
  if (!count || count > 65535) return 0;
  out_buf b = {0}, x = {0}, y = {0};
  int ok = 0;
  if (npdf_sfnt_table(data, size, TAG_GLYF)) {
    tt_numbers m = {0};
    m.order = (uint16_t *)calloc(65536, sizeof(uint16_t));
    m.number = (uint16_t *)calloc(65536, sizeof(uint16_t));
    ok = m.order && m.number &&
         tt_subset(data, size, glyphs, chars, count, &m, &x, &y, &b);
    free(_Take(m.order));
    free(_Take(m.number));
  } else {
    npdf_sfnt_span cff = table_span(data, size, TAG_CFF);
    uint8_t *marks = (uint8_t *)malloc(NPDF_SFNT_MARKS);
    npdf_sfnt_span *pieces =
        (npdf_sfnt_span *)malloc(65536 * sizeof(npdf_sfnt_span));
    if (cff.len && marks && pieces)
      ok = cff_subset(data + cff.at, cff.len, glyphs, count, NULL, NULL, marks, pieces, &x, &b);
    free(marks);
    free(pieces);
  }
  free(_Take(x.data));
  free(_Take(y.data));
  if (ok && b.data) {
    uint8_t *_Owned _Nullable done = _Take(b.data);
    out->size = b.size;
    out->data = done;
    return 1;
  }
  free(_Take(b.data));
  return 0;
}

/* The CID of each glyph of a CID-keyed font. */
static int cff_cids(const uint8_t *__counted_by(n) c, size_t n,
                    const npdf_cff_info *info,
                    uint16_t *__counted_by(count) cids, size_t count) {
  size_t size = npdf_cff_cid_to_gid(c, n, info, NULL, 0);
  if (!size) return 0;
  uint8_t *map = (uint8_t *)malloc(size);
  if (!map) return 0;
  int ok = npdf_cff_cid_to_gid(c, n, info, map, size) == size;
  size_t found = 0;
  for (size_t cid = 1; ok && cid * 2 + 2 <= size; ++cid) {
    uint32_t gid = get16(map + cid * 2);
    if (!gid || gid >= count) continue;
    cids[gid] = (uint16_t)cid;
    ++found;
  }
  free(map);
  return ok && found + 1 == count; /* each has one of its own */
}

static int cff_trim(const uint8_t *__counted_by(size) data, size_t size,
                    const uint8_t *__counted_by(NPDF_FONT_MARKS) keep,
                    out_buf *dicts, out_buf *b) {
  int ok = 0;
  npdf_sfnt_span cff = {0, size};
  if (!npdf_cff_is_raw_cff(data, size)) cff = table_span(data, size, TAG_CFF);
  npdf_sfnt_cff f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  const uint8_t *__bidi_indexable c = data + cff.at;
  npdf_cff_info info;
  npdf_cff_info_init(&info);
  if (cff.len && npdf_sfnt_cff_open(c, cff.len, &f) &&
      npdf_cff_parse(c, cff.len, &info)) {
    size_t count = npdf_sfnt_cff_count(c, cff.len, f.charstrings);
    uint8_t *marks = (uint8_t *)malloc(NPDF_SFNT_MARKS);
    npdf_sfnt_span *pieces =
        (npdf_sfnt_span *)malloc(65536 * sizeof(npdf_sfnt_span));
    uint16_t *glyphs = (uint16_t *)calloc(count, sizeof(uint16_t));
    uint16_t *cids = (uint16_t *)calloc(count, sizeof(uint16_t));
    ok = marks && pieces && glyphs && cids && count <= 65535 &&
         (!info.is_cid == !f.fdselect);
    for (size_t i = 0; ok && i < count; ++i) glyphs[i] = (uint16_t)i;
    if (ok && info.is_cid) ok = cff_cids(c, cff.len, &info, cids, count);
    if (ok && marks && pieces && glyphs)
      ok = cff_subset(c, cff.len, glyphs, count, keep, info.is_cid ? cids : NULL,
                      marks, pieces, dicts, b);
    free(marks);
    free(pieces);
    free(glyphs);
    free(cids);
  }
  npdf_cff_info_destroy(&info);
  return ok;
}

int npdf_font_trim(const uint8_t *__counted_by(size) data, size_t size,
                   const uint8_t *__counted_by(NPDF_FONT_MARKS) used, int cmap,
                   npdf_sfnt_blob *out) {
  free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
  uint8_t *keep = (uint8_t *)malloc(NPDF_FONT_MARKS);
  if (!keep) return 0;
  for (size_t i = 0; i < NPDF_FONT_MARKS; ++i) keep[i] = i == 0 || used[i];
  out_buf b = {0}, x = {0}, y = {0};
  int ok = 0;
  if (npdf_sfnt_table(data, size, TAG_GLYF)) {
    ok = tt_trim(data, size, keep, cmap, &x, &y, &b);
  } else {
    ok = cff_trim(data, size, keep, &x, &b);
  }
  free(keep);
  free(_Take(x.data));
  free(_Take(y.data));
  if (ok && b.data) {
    uint8_t *_Owned _Nullable done = _Take(b.data);
    out->size = b.size;
    out->data = done;
    return 1;
  }
  free(_Take(b.data));
  return 0;
}

/* ---- fonts with glyph names ---- */

static int same_text(const npdf_glyph_name *a, const npdf_glyph_name *b) {
  for (size_t i = 0; i < NPDF_GLYPH_NAME; ++i) {
    if (a->text[i] != b->text[i]) return 0;
    if (!a->text[i]) return 1;
  }
  return 1;
}

/* Returns 0 if the name is too long or not one. */
static int copy_text(npdf_glyph_name *to, const uint8_t *__counted_by(n) from, size_t n) {
  if (!n || n >= NPDF_GLYPH_NAME) return 0;
  for (size_t i = 0; i < n; ++i) {
    if (from[i] <= 32 || from[i] >= 127) return 0;
    to->text[i] = (char)from[i];
  }
  to->text[n] = 0;
  return 1;
}

int npdf_glyph_name_set(npdf_glyph_name *to, const char *__null_terminated _Noescape from) {
  size_t n = strlen(from);
  to->text[0] = 0;
  if (n >= NPDF_GLYPH_NAME) return 0;
  const char *__bidi_indexable f = __null_terminated_to_indexable(from);
  for (size_t i = 0; i < n; ++i) to->text[i] = f[i];
  to->text[n] = 0;
  return 1;
}

static uint32_t name_char(const npdf_glyph_name *name) {
  char text[NPDF_GLYPH_NAME];
  for (size_t i = 0; i < NPDF_GLYPH_NAME; ++i) text[i] = name->text[i];
  text[NPDF_GLYPH_NAME - 1] = 0;
  return npdf_cff_glyph_name_to_unicode(text);
}

size_t npdf_font_find_name(const npdf_glyph_name *__counted_by(count) glyphs,
                           size_t count,
                           const char *__null_terminated _Noescape name) {
  npdf_glyph_name wanted = {{0}};
  if (!npdf_glyph_name_set(&wanted, name)) return count;
  for (size_t i = 0; i < count; ++i)
    if (same_text(&glyphs[i], &wanted)) return i;
  return count;
}

int npdf_font_mark_names(const npdf_simple_text *__counted_by(text_count) texts,
                         size_t text_count,
                         const npdf_glyph_name *__counted_by(count) glyphs,
                         size_t count, const int builtin[256], int sure,
                         uint8_t *__counted_by(count) keep) {
  static const npdf_glyph_name notdef = {".notdef"};
  if (!count) return 0;
  uint32_t *chars = (uint32_t *)calloc(count, sizeof(uint32_t));
  if (!chars) return 0;
  for (size_t i = 0; i < count; ++i) chars[i] = name_char(&glyphs[i]);
  int ok = 1;
  for (size_t t = 0; ok && t < text_count; ++t) {
    const npdf_simple_text *text = &texts[t];
    for (size_t code = 0; ok && code < 256; ++code) {
      if (!text->shown[code]) continue;
      const npdf_glyph_name *name = &text->names[code];
      /* spaces may have no glyph */
      int found = code == 32 || same_text(name, &notdef);
      for (size_t k = 0; k < NPDF_CODE_CHARS; ++k)
        found |= text->chars[code][k] == 32 || text->chars[code][k] == 0xa0;
      int own = builtin[code];
      if (own > 0 && (size_t)own < count) {
        keep[own] = 1;
        found |= sure && !name->text[0];
      }
      for (size_t i = 0; i < count; ++i) {
        int hit = name->text[0] && same_text(name, &glyphs[i]) ? 2 : 0;
        for (size_t k = 0; k < NPDF_CODE_CHARS && !hit; ++k)
          if (chars[i] && chars[i] == text->chars[code][k]) hit = k < 2 ? 2 : 1;
        if (hit) keep[i] = 1;
        found |= hit == 2;
      }
      ok = found;
    }
  }
  free(chars);
  keep[0] = 1;
  return ok;
}

int npdf_font_list_names(const npdf_glyph_name *__counted_by(count) glyphs,
                         const uint8_t *__counted_by(count) keep, size_t count,
                         npdf_sfnt_blob *list) {
  free(_Take(list->data));
  list->size = 0;
  list->data = NULL;
  size_t room = 1;
  for (size_t i = 1; i < count; ++i)
    if (keep[i]) room += NPDF_GLYPH_NAME;
  uint8_t *_Owned _Nullable text = (uint8_t *)malloc(room);
  if (!text) return 0;
  size_t n = 0;
  for (size_t i = 1; i < count; ++i) {
    if (!keep[i] || glyphs[i].text[0] == '.') continue;
    text[n++] = '/';
    for (size_t k = 0; k < NPDF_GLYPH_NAME - 1 && glyphs[i].text[k]; ++k)
      text[n++] = (uint8_t)glyphs[i].text[k];
  }
  list->size = n;
  list->data = text;
  return 1;
}

typedef struct {
  npdf_sfnt_span strings;
  size_t count;
  uint16_t number[65536]; /* new number of each own string, 0 = not used */
  uint16_t order[65536];
  size_t used;
} cff_strings;

/* The new number of a string; the ones in use move up. */
static uint32_t string_number(cff_strings *t, uint32_t sid) {
  if (sid < 391) return sid;
  size_t i = sid - 391;
  if (i >= t->count) return 0;
  if (!t->number[i]) {
    t->order[t->used++] = (uint16_t)i;
    t->number[i] = (uint16_t)(390 + t->used);
  }
  return t->number[i];
}

/* String numbers of the glyphs' names. */
static int cff_charset(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                       uint16_t *__counted_by(count) sids, size_t count) {
  if (at <= 2) {
    for (size_t i = 0; i < count; ++i) {
      int sid = npdf_cff_predefined_sid(at, i);
      if (sid < 0) return 0;
      sids[i] = (uint16_t)sid;
    }
    return 1;
  }
  if (at >= n) return 0;
  uint32_t format = c[at++];
  size_t width = format == 0 ? 2 : format == 1 ? 3 : 4;
  if (format > 2) return 0;
  sids[0] = 0;
  for (size_t i = 1; i < count;) {
    if (n - at < width) return 0;
    uint32_t sid = get16(c + at);
    uint32_t more = format == 0 ? 0 : format == 1 ? c[at + 2] : get16(c + at + 2);
    at += width;
    for (uint32_t k = 0; k <= more && i < count; ++k) {
      if (sid + k > 0xffff) return 0;
      sids[i++] = (uint16_t)(sid + k);
    }
  }
  return 1;
}

/* Glyph of each code in the font's own encoding. */
static int cff_encoding(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                        const uint16_t *__counted_by(count) sids,
                        const npdf_glyph_name *__counted_by(count) names,
                        size_t count, int builtin[256]) {
  if (at == 0) {
    for (int code = 0; code < 256; ++code) {
      const char *name = npdf_type1_standard_name(code);
      size_t glyph = name ? npdf_font_find_name(names, count, name) : count;
      if (glyph < count) builtin[code] = (int)glyph;
    }
    return 1;
  }
  if (at == 1) return 1; /* for experts; only /Differences help then */
  if (at >= n || n - at < 2) return 0;
  uint32_t format = c[at], entries = c[at + 1];
  at += 2;
  size_t glyph = 1, width = (format & 127) ? 2 : 1;
  if ((format & 127) > 1) return 0;
  for (uint32_t i = 0; i < entries; ++i) {
    if (n - at < width) return 0;
    uint32_t code = c[at], more = width == 2 ? c[at + 1] : 0;
    at += width;
    for (uint32_t k = 0; k <= more; ++k, ++glyph)
      if (code + k < 256 && glyph < count) builtin[code + k] = (int)glyph;
  }
  if (!(format & 128)) return 1;
  if (at >= n) return 0;
  entries = c[at++];
  for (uint32_t i = 0; i < entries; ++i, at += 3) {
    if (n - at < 3) return 0;
    uint32_t sid = get16(c + at + 1);
    for (size_t g = 1; g < count; ++g)
      if (sids[g] == sid) builtin[c[at]] = (int)g;
  }
  return 1;
}

/* Names of all glyphs, their string numbers, and the font's own encoding. */
static int cff_names(const uint8_t *__counted_by(n) c, size_t n, const npdf_sfnt_cff *f,
                     uint16_t *__counted_by(count) sids,
                     npdf_glyph_name *__counted_by(count) names, size_t count,
                     int builtin[256]) {
  npdf_sfnt_span strings;
  uint32_t charset_at[1] = {0}, encoding_at[1] = {0};
  for (size_t i = 0; i < 256; ++i) builtin[i] = -1;
  if (!npdf_sfnt_cff_index(c, n, f->top.at + f->top.len, &strings) ||
      !npdf_sfnt_cff_dict_ints(c, n, f->top, 15, 1, charset_at) ||
      !npdf_sfnt_cff_dict_ints(c, n, f->top, 16, 1, encoding_at) ||
      !cff_charset(c, n, charset_at[0], sids, count))
    return 0;
  size_t own = npdf_sfnt_cff_count(c, n, strings);
  for (size_t i = 0; i < count; ++i) {
    const char *standard = npdf_cff_standard_string(sids[i]);
    if (standard) {
      if (!npdf_glyph_name_set(&names[i], standard)) return 0;
      continue;
    }
    size_t k = (size_t)sids[i] - 391;
    if (k >= own) return 0;
    npdf_sfnt_span s = npdf_sfnt_cff_element(c, n, strings, k);
    if (s.at > n || s.len > n - s.at || !copy_text(&names[i], c + s.at, s.len)) return 0;
  }
  return cff_encoding(c, n, encoding_at[0], sids, names, count, builtin);
}

int npdf_font_map_codes(const uint8_t *__counted_by(size) data, size_t size,
                        const npdf_glyph_name wanted[256], int own,
                        uint8_t map[512]) {
  npdf_sfnt_cff f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  npdf_memset_bytes(map, 0, 512);
  if (!npdf_sfnt_cff_open(data, size, &f) || f.fdselect) return 0;
  size_t count = npdf_sfnt_cff_count(data, size, f.charstrings);
  if (!count || count > NPDF_GLYPH_UNSURE) return 0;
  uint16_t *sids = (uint16_t *)calloc(count, sizeof(uint16_t));
  npdf_glyph_name *names = (npdf_glyph_name *)calloc(count, sizeof(npdf_glyph_name));
  int builtin[256], ok = 0;
  if (sids && names) ok = cff_names(data, size, &f, sids, names, count, builtin);
  for (size_t code = 0; ok && names && code < 256; ++code) {
    size_t glyph = builtin[code] > 0 ? (size_t)builtin[code] : 0;
    if (glyph && !own) glyph |= NPDF_GLYPH_UNSURE;
    if (wanted[code].text[0]) {
      glyph = 0;
      for (size_t i = 1; i < count && !glyph; ++i)
        if (same_text(&names[i], &wanted[code])) glyph = i;
    }
    map[code * 2] = (uint8_t)(glyph >> 8);
    map[code * 2 + 1] = (uint8_t)glyph;
  }
  free(sids);
  free(names);
  return ok;
}

/* Glyphs that are left, those with a code first, as an Encoding needs them. */
static size_t cff_order(const uint8_t *__counted_by(count) keep, size_t count,
                        const int builtin[256], uint16_t *__counted_by(count) order,
                        uint8_t first[256], size_t *coded) {
  size_t n = 0;
  order[n++] = 0;
  *coded = 0;
  for (size_t code = 0; code < 256; ++code) {
    int g = builtin[code];
    if (g <= 0 || (size_t)g >= count || !keep[g]) continue;
    int seen = 0;
    for (size_t k = 1; k < n; ++k) seen |= order[k] == g;
    if (seen || n > 255 || n >= count) continue;
    first[*coded] = (uint8_t)code;
    ++*coded;
    order[n++] = (uint16_t)g;
  }
  size_t with_code = n;
  for (size_t g = 1; g < count && n < count; ++g) {
    int seen = !keep[g];
    for (size_t k = 1; k < with_code && !seen; ++k) seen = order[k] == g;
    if (!seen) order[n++] = (uint16_t)g;
  }
  return n;
}

/* `bare`: not in an OpenType font, whose cmap readers may use instead. */
static int cff_trim_names(const uint8_t *__counted_by(n) c, size_t n, int bare,
                          const npdf_simple_text *__counted_by(text_count) texts,
                          size_t text_count, uint16_t *__counted_by(count) sids,
                          uint16_t *__counted_by(count) order,
                          npdf_glyph_name *__counted_by(count) names,
                          uint8_t *__counted_by(count) keep, size_t count,
                          uint8_t *__counted_by(NPDF_SFNT_MARKS + 2) marks,
                          npdf_sfnt_span *__counted_by(65536) pieces,
                          cff_strings *strings, out_buf *b) {
  npdf_sfnt_cff f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  npdf_sfnt_span name;
  uint32_t encoding_at[1] = {0};
  int builtin[256];
  if (!npdf_sfnt_cff_open(c, n, &f) || f.fdselect || n < 4 ||
      !npdf_sfnt_cff_index(c, n, c[2], &name) ||
      !npdf_sfnt_cff_index(c, n, f.top.at + f.top.len, &strings->strings) ||
      !npdf_sfnt_cff_dict_ints(c, n, f.top, 16, 1, encoding_at) ||
      !cff_names(c, n, &f, sids, names, count, builtin) ||
      !npdf_font_mark_names(texts, text_count, names, count, builtin, bare, keep))
    return 0;
  strings->count = npdf_sfnt_cff_count(c, n, strings->strings);
  if (strings->count > 65535 - 391) return 0;

  /* subroutines in use, and the parts of accented letters */
  npdf_memset_bytes(marks, 0, NPDF_SFNT_MARKS + 2);
  for (int again = 1; again;) {
    again = 0;
    for (size_t i = 0; i < count; ++i) {
      if (keep[i] != 1) continue;
      keep[i] = 2;
      marks[NPDF_SFNT_MARKS] = marks[NPDF_SFNT_MARKS + 1] = 0;
      if (!npdf_sfnt_cff_walk(c, n, (uint32_t)i, marks, NPDF_SFNT_MARKS + 2)) return 0;
      for (size_t k = 0; k < 2; ++k) {
        int code = marks[NPDF_SFNT_MARKS + k];
        if (!code) continue;
        const char *part = npdf_type1_standard_name(code);
        size_t g = part ? npdf_font_find_name(names, count, part) : count;
        if (g >= count) return 0;
        if (keep[g]) continue;
        keep[g] = 1;
        again = 1;
      }
    }
  }
  uint8_t first[256];
  size_t coded = 0, left = cff_order(keep, count, builtin, order, first, &coded);

  /* header, Name INDEX, Top DICT INDEX, String INDEX, global subroutines */
  static const uint8_t header[] = {1, 0, 4, 4};
  out_add(b, header, sizeof(header));
  out_add(b, c + name.at, name.len);
  out_int(b, 1, 2);
  out_int(b, 2, 1);
  out_int(b, 1, 2);
  size_t top_end = b->size;
  out_int(b, 0, 2);
  size_t top = b->size, p = f.top.at;
  npdf_sfnt_span item;
  uint32_t op = 0;
  while (dict_next(c, n, &p, f.top.at + f.top.len, &item, &op)) {
    if ((op >= 13 && op <= 18)) continue; /* offsets, and IDs of the whole font */
    if (op == 0x114 || op == 0x11e) return 0;
    if (op <= 4 || op == 0x100 || op == 0x115 || op == 0x116) {
      uint32_t sid[1] = {0};
      if (!npdf_sfnt_cff_dict_ints(c, n, f.top, op, 1, sid)) return 0;
      dict_int(b, string_number(strings, sid[0]));
      out_int(b, op < 0x100 ? op : 0x0c00 | (op & 255), op < 0x100 ? 1 : 2);
    } else {
      out_add(b, c + item.at, item.len);
    }
  }
  size_t charset = dict_int(b, 0);
  out_int(b, 15, 1);
  size_t encoding = dict_int(b, encoding_at[0]);
  out_int(b, 16, 1);
  size_t charstrings = dict_int(b, 0);
  out_int(b, 17, 1);
  size_t private_size = dict_int(b, 0), private_offset = dict_int(b, 0);
  out_int(b, 18, 1);
  if (b->size - top + 1 > 0xffff) return 0;
  out_patch(b, top_end, (uint32_t)(b->size - top + 1), 2);
  for (size_t i = 0; i < left; ++i) sids[order[i]] = (uint16_t)string_number(strings, sids[order[i]]);
  for (size_t i = 0; i < strings->used; ++i)
    pieces[i] = npdf_sfnt_cff_element(c, n, strings->strings, strings->order[i]);
  write_index(b, c, n, pieces, strings->used);
  write_subrs(b, c, n, f.gsubrs, marks, pieces);

  out_patch(b, charset, (uint32_t)b->size, 4);
  size_t runs = 0;
  for (size_t i = 1; i < left; ++i)
    runs += i == 1 || sids[order[i]] != sids[order[i - 1]] + 1;
  int ranges = runs * 4 < (left - 1) * 2;
  out_int(b, ranges ? 2 : 0, 1);
  for (size_t i = 1, next; i < left; i = next) {
    next = i + 1;
    while (ranges && next < left && sids[order[next]] == sids[order[i]] + (next - i)) ++next;
    out_int(b, sids[order[i]], 2);
    if (ranges) out_int(b, (uint32_t)(next - i - 1), 2);
  }

  if (encoding_at[0] > 1) {
    out_patch(b, encoding, (uint32_t)b->size, 4);
    size_t at = b->size, more = 0;
    out_int(b, 0, 1);
    out_int(b, (uint32_t)coded, 1);
    out_add(b, first, coded);
    size_t more_at = b->size;
    out_int(b, 0, 1);
    for (size_t code = 0; code < 256; ++code) {
      int g = builtin[code];
      if (g <= 0 || (size_t)g >= count || !keep[g]) continue;
      int is_first = 0;
      for (size_t k = 0; k < coded; ++k) is_first |= first[k] == code;
      if (is_first) continue;
      if (more == 255) return 0;
      out_int(b, (uint32_t)code, 1);
      out_int(b, sids[g], 2);
      ++more;
    }
    out_patch(b, at, more ? 128 : 0, 1);
    out_patch(b, more_at, (uint32_t)more, 1);
  }

  out_patch(b, charstrings, (uint32_t)b->size, 4);
  for (size_t i = 0; i < left; ++i)
    pieces[i] = npdf_sfnt_cff_element(c, n, f.charstrings, order[i]);
  write_index(b, c, n, pieces, left);

  size_t private_len = 0;
  out_patch(b, private_offset, (uint32_t)b->size, 4);
  if (!write_private(b, c, n, f.top, marks + 65536, pieces, &private_len)) return 0;
  out_patch(b, private_size, (uint32_t)private_len, 4);
  return !b->failed;
}

int npdf_font_trim_names(const uint8_t *__counted_by(size) data, size_t size,
                         const npdf_simple_text *__counted_by(text_count) texts,
                         size_t text_count, npdf_sfnt_blob *out,
                         npdf_sfnt_blob *list, size_t lengths[3]) {
  free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
  for (size_t i = 0; i < 3; ++i) lengths[i] = 0;
  npdf_sfnt_span cff = {0, size};
  if (!npdf_cff_is_raw_cff(data, size)) {
    if (size < 4 || get32(data) != 0x4f54544fu)
      return npdf_type1_trim(data, size, texts, text_count, out, list, lengths);
    cff = table_span(data, size, TAG_CFF);
  }
  npdf_sfnt_cff f = {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, 0};
  const uint8_t *__bidi_indexable c = data + cff.at;
  if (!cff.len || !npdf_sfnt_cff_open(c, cff.len, &f)) return 0;
  size_t count = npdf_sfnt_cff_count(c, cff.len, f.charstrings);
  if (!count || count > 65535) return 0;
  uint16_t *sids = (uint16_t *)calloc(count, sizeof(uint16_t));
  uint16_t *order = (uint16_t *)calloc(count, sizeof(uint16_t));
  npdf_glyph_name *names = (npdf_glyph_name *)calloc(count, sizeof(npdf_glyph_name));
  uint8_t *keep = (uint8_t *)calloc(count, 1);
  uint8_t *marks = (uint8_t *)malloc(NPDF_SFNT_MARKS + 2);
  npdf_sfnt_span *pieces = (npdf_sfnt_span *)malloc(65536 * sizeof(npdf_sfnt_span));
  cff_strings *strings = (cff_strings *)calloc(1, sizeof(cff_strings));
  out_buf b = {0};
  int ok = 0;
  if (sids && order && names && keep && marks && pieces && strings)
    ok = cff_trim_names(c, cff.len, cff.len == size, texts, text_count, sids, order, names, keep, count,
                        marks, pieces, strings, &b) &&
         npdf_font_list_names(names, keep, count, list);
  free(sids);
  free(order);
  free(names);
  free(keep);
  free(marks);
  free(pieces);
  free(strings);
  if (ok && b.data) {
    uint8_t *_Owned _Nullable done = _Take(b.data);
    out->size = b.size;
    out->data = done;
    return 1;
  }
  free(_Take(b.data));
  return 0;
}
