// SPDX-License-Identifier: Apache-2.0
#include "font-subsetter.hh"

#include <algorithm>
#include <cstring>
#include <map>

namespace nanopdf {
namespace {

uint16_t u16(const std::vector<uint8_t>& b, size_t p) {
  return static_cast<uint16_t>((b[p] << 8) | b[p + 1]);
}
uint32_t u32(const std::vector<uint8_t>& b, size_t p) {
  return (static_cast<uint32_t>(b[p]) << 24) |
         (static_cast<uint32_t>(b[p + 1]) << 16) |
         (static_cast<uint32_t>(b[p + 2]) << 8) | b[p + 3];
}
void put16(std::vector<uint8_t>* b, size_t p, uint16_t v) {
  (*b)[p] = static_cast<uint8_t>(v >> 8);
  (*b)[p + 1] = static_cast<uint8_t>(v);
}
void put32(std::vector<uint8_t>* b, size_t p, uint32_t v) {
  (*b)[p] = static_cast<uint8_t>(v >> 24);
  (*b)[p + 1] = static_cast<uint8_t>(v >> 16);
  (*b)[p + 2] = static_cast<uint8_t>(v >> 8);
  (*b)[p + 3] = static_cast<uint8_t>(v);
}
uint32_t checksum(const std::vector<uint8_t>& b) {
  uint64_t sum = 0;
  for (size_t p = 0; p < b.size(); p += 4) {
    uint32_t word = 0;
    for (size_t i = 0; i < 4 && p + i < b.size(); ++i)
      word = (word << 8) | b[p + i];
    for (size_t i = b.size() - p; i < 4; ++i) word <<= 8;
    sum = (sum + word) & 0xffffffffu;
  }
  return static_cast<uint32_t>(sum);
}
struct Table { uint32_t tag, checksum; std::vector<uint8_t> data; };

bool subset_impl(const std::vector<uint8_t>& font,
                 const std::set<uint16_t>& requested,
                 std::vector<uint8_t>* output) {
  if (font.size() < 12 || u32(font, 0) != 0x00010000u) return false;
  const uint16_t n = u16(font, 4);
  if (!n || font.size() < 12u + 16u * n) return false;
  std::map<uint32_t, Table> tables;
  for (uint16_t i = 0; i < n; ++i) {
    const size_t p = 12u + 16u * i;
    const uint32_t tag = u32(font, p);
    const uint32_t off = u32(font, p + 8), len = u32(font, p + 12);
    if (off > font.size() || len > font.size() - off) return false;
    tables[tag] = Table{tag, u32(font, p + 4),
                        std::vector<uint8_t>(font.begin() + off,
                                             font.begin() + off + len)};
  }
  auto find = [&](uint32_t tag) -> Table* {
    auto it = tables.find(tag); return it == tables.end() ? nullptr : &it->second;
  };
  Table *head = find(0x68656164u), *maxp = find(0x6d617870u),
        *loca = find(0x6c6f6361u), *glyf = find(0x676c7966u);
  if (!head || !maxp || !loca || !glyf || head->data.size() < 54 ||
      maxp->data.size() < 6) return false;
  const uint16_t glyph_count = u16(maxp->data, 4);
  const int loca_format = static_cast<int16_t>(u16(head->data, 50));
  if (!glyph_count || (loca_format != 0 && loca_format != 1)) return false;
  const size_t loca_count = loca_format == 0 ? 2u * (glyph_count + 1)
                                             : 4u * (glyph_count + 1);
  if (loca->data.size() < loca_count) return false;
  auto glyph_offset = [&](uint16_t gid) -> uint32_t {
    return loca_format == 0 ? 2u * u16(loca->data, 2u * gid)
                             : u32(loca->data, 4u * gid);
  };
  for (uint16_t gid = 0; gid < glyph_count; ++gid)
    if (glyph_offset(gid) > glyph_offset(gid + 1) ||
        glyph_offset(gid + 1) > glyf->data.size()) return false;

  std::set<uint16_t> keep{0};
  for (uint16_t gid : requested) if (gid < glyph_count) keep.insert(gid);
  // Composite glyphs refer to original glyph IDs. Keep all components so the
  // sparse, non-remapped subset remains valid in every PDF viewer.
  for (auto it = keep.begin(); it != keep.end(); ++it) {
    const uint16_t gid = *it;
    const uint32_t begin = glyph_offset(gid), end = glyph_offset(gid + 1);
    if (end - begin < 10) continue;
    const int16_t contours = static_cast<int16_t>(u16(glyf->data, begin));
    if (contours >= 0) continue;
    size_t p = begin + 10;
    uint16_t flags = 0;
    do {
      if (p + 4 > end) return false;
      flags = u16(glyf->data, p);
      const uint16_t component = u16(glyf->data, p + 2);
      if (component >= glyph_count) return false;
      keep.insert(component);
      p += 4;
      p += (flags & 1) ? 4 : 2;
      if (flags & 8) p += 2;
      else if (flags & 0x40) p += 4;
      else if (flags & 0x80) p += 8;
      if (p > end) return false;
    } while (flags & 0x20);
  }

  std::vector<uint8_t> new_glyf;
  std::vector<uint8_t> new_loca(4u * (glyph_count + 1), 0);
  for (uint16_t gid = 0; gid < glyph_count; ++gid) {
    put32(&new_loca, 4u * gid, static_cast<uint32_t>(new_glyf.size()));
    if (keep.count(gid)) {
      const uint32_t begin = glyph_offset(gid), end = glyph_offset(gid + 1);
      new_glyf.insert(new_glyf.end(), glyf->data.begin() + begin,
                      glyf->data.begin() + end);
      while (new_glyf.size() & 3u) new_glyf.push_back(0);
    }
  }
  put32(&new_loca, 4u * glyph_count, static_cast<uint32_t>(new_glyf.size()));
  head->data[50] = 0; head->data[51] = 1;  // long loca format
  loca->data = std::move(new_loca);
  glyf->data = std::move(new_glyf);

  // Rebuild the sfnt directory and retain all non-outline tables (including
  // layout/color tables) so hinting and shaping metadata remain available.
  std::vector<Table*> ordered;
  ordered.reserve(tables.size());
  for (auto& kv : tables) ordered.push_back(&kv.second);
  std::sort(ordered.begin(), ordered.end(), [](const Table* a, const Table* b) {
    return a->tag < b->tag;
  });
  std::vector<uint8_t> out(12u + 16u * ordered.size(), 0);
  put32(&out, 0, 0x00010000u); put16(&out, 4, static_cast<uint16_t>(ordered.size()));
  uint16_t pow2 = 1; uint16_t log2 = 0;
  while (static_cast<uint16_t>(pow2 << 1) <= ordered.size()) { pow2 <<= 1; ++log2; }
  put16(&out, 6, pow2 * 16); put16(&out, 8, log2); put16(&out, 10,
                                                         ordered.size() * 16 - pow2 * 16);
  for (size_t i = 0; i < ordered.size(); ++i) {
    Table* table = ordered[i];
    while (out.size() & 3u) out.push_back(0);
    const uint32_t off = static_cast<uint32_t>(out.size());
    std::vector<uint8_t> table_data = table->data;
    if (table->tag == 0x68656164u && table_data.size() >= 12)
      put32(&table_data, 8, 0);  // checksumAdjustment is excluded from head sum
    const uint32_t sum = checksum(table_data);
    const size_t dir = 12u + 16u * i;
    put32(&out, dir, table->tag); put32(&out, dir + 4, sum);
    put32(&out, dir + 8, off); put32(&out, dir + 12, table_data.size());
    out.insert(out.end(), table_data.begin(), table_data.end());
  }
  // Fill checksumAdjustment after all table offsets and padding are known.
  auto head_dir = std::find_if(ordered.begin(), ordered.end(), [](const Table* t) {
    return t->tag == 0x68656164u;
  });
  if (head_dir == ordered.end()) return false;
  const size_t head_dir_index = static_cast<size_t>(head_dir - ordered.begin());
  const size_t head_offset = u32(out, 12u + 16u * head_dir_index + 8);
  const uint32_t adjustment = 0xB1B0AFBAu - checksum(out);
  if (head_offset + 12 > out.size()) return false;
  put32(&out, head_offset + 8, adjustment);
  *output = std::move(out);
  return output->size() < font.size();
}

}  // namespace

bool subset_truetype_glyf(const std::vector<uint8_t>& font,
                          const std::set<uint16_t>& used_glyphs,
                          std::vector<uint8_t>* subset) {
  if (!subset) return false;
  subset->clear();
  return subset_impl(font, used_glyphs, subset);
}

}  // namespace nanopdf
