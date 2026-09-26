// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 Light Transport Entertainment Inc.

#include "nanopdf.hh"
#include "pdf-writer.hh"
#include "font-subsetter.hh"
#include "render-backend.hh"
#include "ccitt-encoder.hh"
#include "cff-wrapper.hh"
#include "stb_image_write.h"

#ifdef NANOPDF_USE_MINIZ
#include "miniz.h"
#undef compress
#else
#include <zlib.h>
#endif

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace nanopdf {
namespace {

struct DietObject {
  int id = 0;
  bool stream = false;
  std::string body;
  Dictionary dict;
  std::vector<uint8_t> data;
};

static std::string diet_escape_string(const std::string& value) {
  bool binary = false;
  for (unsigned char c : value) {
    if (c < 32 && c != '\n' && c != '\r' && c != '\t') {
      binary = true;
      break;
    }
  }
  if (binary) {
    std::string out = "<";
    static const char kHex[] = "0123456789ABCDEF";
    for (unsigned char c : value) {
      out += kHex[c >> 4];
      out += kHex[c & 15];
    }
    out += ">";
    return out;
  }

  std::string out = "(";
  for (char c : value) {
    switch (c) {
      case '(':
      case ')':
      case '\\': out += '\\'; break;
      case '\n': out += "\\n"; continue;
      case '\r': out += "\\r"; continue;
      case '\t': out += "\\t"; continue;
      default: break;
    }
    out += c;
  }
  out += ')';
  return out;
}

static std::string diet_name(const std::string& name) {
  return "/" + name;
}

static bool diet_encode_jpeg(const uint8_t* pixels, int width, int height,
                             int channels, int quality,
                             std::vector<uint8_t>* output) {
  if (!pixels || width <= 0 || height <= 0 ||
      (channels != 1 && channels != 3) || !output) {
    return false;
  }
  output->clear();
  auto callback = [](void* context, void* data, int size) {
    auto* bytes = static_cast<std::vector<uint8_t>*>(context);
    const auto* begin = static_cast<const uint8_t*>(data);
    bytes->insert(bytes->end(), begin, begin + size);
  };
  return stbi_write_jpg_to_func(callback, output, width, height, channels,
                                pixels, std::max(1, std::min(100, quality))) != 0;
}

static bool diet_flate(const std::vector<uint8_t>& input,
                       std::vector<uint8_t>* output) {
  if (input.empty() || !output) return false;
#ifdef NANOPDF_USE_MINIZ
  mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(input.size()));
  output->resize(static_cast<size_t>(bound));
  mz_ulong size = bound;
  int status = mz_compress2(output->data(), &size, input.data(),
                            static_cast<mz_ulong>(input.size()), MZ_BEST_COMPRESSION);
#else
  uLongf bound = compressBound(static_cast<uLong>(input.size()));
  output->resize(static_cast<size_t>(bound));
  uLongf size = bound;
  int status = compress2(output->data(), &size, input.data(),
                         static_cast<uLong>(input.size()), Z_BEST_COMPRESSION);
#endif
  if (status != Z_OK) {
    output->clear();
    return false;
  }
  output->resize(static_cast<size_t>(size));
  return true;
}

static bool diet_default_decode(const ImageXObject& image) {
  if (image.decode.empty()) return true;
  if (image.color_space.type == ColorSpaceType::DeviceGray ||
      (image.color_space.type == ColorSpaceType::ICCBased &&
       image.color_space.num_components == 1)) {
    return image.decode.size() == 2 && image.decode[0] == 0.0 &&
           image.decode[1] == 1.0;
  }
  if (image.color_space.type == ColorSpaceType::DeviceRGB ||
      (image.color_space.type == ColorSpaceType::ICCBased &&
       image.color_space.num_components == 3)) {
    return image.decode.size() == 6 && image.decode[0] == 0.0 &&
           image.decode[1] == 1.0 && image.decode[2] == 0.0 &&
           image.decode[3] == 1.0 && image.decode[4] == 0.0 &&
           image.decode[5] == 1.0;
  }
  return false;
}

struct DietCffIndex {
  size_t begin = 0;
  size_t end = 0;
  std::vector<std::pair<size_t, size_t>> items;
};

static uint16_t diet_be16(const std::vector<uint8_t>& data, size_t pos) {
  return static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) |
                               data[pos + 1]);
}

static uint32_t diet_be_offset(const std::vector<uint8_t>& data, size_t pos,
                               uint8_t width) {
  uint32_t value = 0;
  for (uint8_t i = 0; i < width; ++i) value = (value << 8) | data[pos + i];
  return value;
}

static bool diet_read_cff_index(const std::vector<uint8_t>& data, size_t pos,
                                DietCffIndex* out) {
  if (!out || pos + 2 > data.size()) return false;
  const uint16_t count = diet_be16(data, pos);
  out->begin = pos;
  out->items.clear();
  if (count == 0) {
    out->end = pos + 2;
    return true;
  }
  if (pos + 3 > data.size()) return false;
  const uint8_t off_size = data[pos + 2];
  if (off_size < 1 || off_size > 4) return false;
  const size_t offsets = pos + 3;
  const size_t data_start = offsets + static_cast<size_t>(count + 1) * off_size;
  if (data_start > data.size()) return false;
  std::vector<uint32_t> values(count + 1);
  for (size_t i = 0; i <= count; ++i) {
    values[i] = diet_be_offset(data, offsets + i * off_size, off_size);
    if (values[i] == 0) return false;
  }
  for (size_t i = 0; i < count; ++i) {
    if (values[i + 1] < values[i]) return false;
    const size_t start = data_start + values[i] - 1;
    const size_t end = data_start + values[i + 1] - 1;
    if (end > data.size() || start > end) return false;
    out->items.push_back({start, end});
  }
  out->end = data_start + values[count] - 1;
  return out->end <= data.size();
}

static uint8_t diet_cff_offset_size(size_t end_offset) {
  if (end_offset <= 0xff) return 1;
  if (end_offset <= 0xffff) return 2;
  if (end_offset <= 0xffffff) return 3;
  return 4;
}

static std::vector<uint8_t> diet_write_cff_index(
    const std::vector<std::vector<uint8_t>>& items) {
  if (items.empty()) return {0, 0};
  size_t data_size = 0;
  for (const auto& item : items) data_size += item.size();
  const uint8_t off_size = diet_cff_offset_size(data_size + 1);
  std::vector<uint8_t> out;
  out.push_back(static_cast<uint8_t>(items.size() >> 8));
  out.push_back(static_cast<uint8_t>(items.size()));
  out.push_back(off_size);
  size_t offset = 1;
  auto append_offset = [&](size_t value) {
    for (int i = off_size - 1; i >= 0; --i) {
      out.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
  };
  append_offset(offset);
  for (const auto& item : items) {
    offset += item.size();
    append_offset(offset);
  }
  for (const auto& item : items) out.insert(out.end(), item.begin(), item.end());
  return out;
}

static bool diet_read_cff_number(const std::vector<uint8_t>& data, size_t* pos,
                                 int64_t* value, size_t* begin,
                                 size_t* end) {
  if (!pos || !value || *pos >= data.size()) return false;
  const size_t start = *pos;
  const uint8_t b0 = data[(*pos)++];
  if (b0 >= 32 && b0 <= 246) {
    *value = static_cast<int64_t>(b0) - 139;
  } else if (b0 >= 247 && b0 <= 250) {
    if (*pos >= data.size()) return false;
    *value = (static_cast<int64_t>(b0) - 247) * 256 + data[(*pos)++] + 108;
  } else if (b0 >= 251 && b0 <= 254) {
    if (*pos >= data.size()) return false;
    *value = -(static_cast<int64_t>(b0) - 251) * 256 - data[(*pos)++] - 108;
  } else if (b0 == 28) {
    if (*pos + 1 >= data.size()) return false;
    *value = static_cast<int16_t>((data[*pos] << 8) | data[*pos + 1]);
    *pos += 2;
  } else if (b0 == 29) {
    if (*pos + 3 >= data.size()) return false;
    *value = static_cast<int32_t>(
        (static_cast<uint32_t>(data[*pos]) << 24) |
        (static_cast<uint32_t>(data[*pos + 1]) << 16) |
        (static_cast<uint32_t>(data[*pos + 2]) << 8) | data[*pos + 3]);
    *pos += 4;
  } else if (b0 == 30) {
    // Real operands are never used for the offsets we patch. Skip their BCD
    // representation so dictionary scanning can continue safely.
    while (*pos < data.size()) {
      const uint8_t byte = data[(*pos)++];
      if ((byte & 0x0f) == 0x0f || (byte >> 4) == 0x0f) break;
    }
    *value = 0;
  } else {
    return false;
  }
  if (begin) *begin = start;
  if (end) *end = *pos;
  return true;
}

static bool diet_write_cff_number_fixed(int64_t value, size_t width,
                                        std::vector<uint8_t>* data,
                                        size_t pos) {
  if (!data || pos + width > data->size()) return false;
  std::vector<uint8_t> encoded;
  if (width == 1 && value >= -107 && value <= 107) {
    encoded.push_back(static_cast<uint8_t>(value + 139));
  } else if (width == 2 && value >= 108 && value <= 1131) {
    const int64_t n = value - 108;
    encoded = {static_cast<uint8_t>(247 + n / 256),
               static_cast<uint8_t>(n % 256)};
  } else if (width == 2 && value <= -108 && value >= -1131) {
    const int64_t n = -value - 108;
    encoded = {static_cast<uint8_t>(251 + n / 256),
               static_cast<uint8_t>(n % 256)};
  } else if (width == 3 && value >= -32768 && value <= 32767) {
    encoded = {28, static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  } else if (width == 5 && value >= INT32_MIN && value <= INT32_MAX) {
    const uint32_t n = static_cast<uint32_t>(static_cast<int32_t>(value));
    encoded = {29, static_cast<uint8_t>(n >> 24), static_cast<uint8_t>(n >> 16),
               static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
  } else {
    return false;
  }
  if (encoded.size() != width) return false;
  std::copy(encoded.begin(), encoded.end(), data->begin() + pos);
  return true;
}

static bool diet_patch_cff_dict(std::vector<uint8_t>* data, size_t begin,
                                size_t end,
                                const std::map<int64_t, int64_t>& offsets,
                                int target_operator) {
  if (!data || begin > end || end > data->size()) return false;
  size_t pos = begin;
  std::vector<std::pair<int64_t, std::pair<size_t, size_t>>> operands;
  while (pos < end) {
    if (data->at(pos) >= 32 || data->at(pos) == 28 || data->at(pos) == 29 ||
        data->at(pos) == 30) {
      int64_t value = 0;
      size_t operand_begin = 0, operand_end = 0;
      if (!diet_read_cff_number(*data, &pos, &value, &operand_begin,
                                &operand_end) || pos > end) return false;
      operands.push_back({value, {operand_begin, operand_end}});
      continue;
    }
    int op = data->at(pos++);
    if (op == 12) {
      if (pos >= end) return false;
      op = 0x0c00 | data->at(pos++);
    }
    if (op == target_operator) {
      if (!operands.empty()) {
        auto found = offsets.find(operands.back().first);
        if (found != offsets.end()) {
          const auto span = operands.back().second;
          if (!diet_write_cff_number_fixed(found->second,
                                           span.second - span.first, data,
                                           span.first)) {
            return false;
          }
        }
      }
    }
    operands.clear();
  }
  return true;
}

static size_t diet_cff_charset_end(const std::vector<uint8_t>& data,
                                   size_t pos, size_t glyph_count) {
  if (pos >= data.size() || glyph_count == 0) return 0;
  const uint8_t format = data[pos++];
  size_t glyphs = 1;
  if (format == 0) return pos + 2 * (glyph_count - 1) <= data.size()
                         ? pos + 2 * (glyph_count - 1) : 0;
  const size_t range_size = format == 1 ? 3 : (format == 2 ? 4 : 0);
  if (!range_size) return 0;
  while (glyphs < glyph_count) {
    if (pos + range_size > data.size()) return 0;
    const uint16_t n_left = format == 1 ? data[pos + 2] : diet_be16(data, pos + 2);
    glyphs += static_cast<size_t>(n_left) + 1;
    pos += range_size;
  }
  return pos;
}

static bool diet_extract_cff(const std::vector<uint8_t>& opentype,
                             std::vector<uint8_t>* cff) {
  if (!cff || opentype.size() < 12 ||
      std::memcmp(opentype.data(), "OTTO", 4) != 0) return false;
  const uint16_t tables = static_cast<uint16_t>((opentype[4] << 8) | opentype[5]);
  if (12 + static_cast<size_t>(tables) * 16 > opentype.size()) return false;
  for (uint16_t i = 0; i < tables; ++i) {
    const size_t pos = 12 + static_cast<size_t>(i) * 16;
    if (std::memcmp(opentype.data() + pos, "CFF ", 4) != 0) continue;
    const uint32_t offset = (static_cast<uint32_t>(opentype[pos + 8]) << 24) |
                            (static_cast<uint32_t>(opentype[pos + 9]) << 16) |
                            (static_cast<uint32_t>(opentype[pos + 10]) << 8) |
                            opentype[pos + 11];
    const uint32_t length = (static_cast<uint32_t>(opentype[pos + 12]) << 24) |
                            (static_cast<uint32_t>(opentype[pos + 13]) << 16) |
                            (static_cast<uint32_t>(opentype[pos + 14]) << 8) |
                            opentype[pos + 15];
    if (static_cast<uint64_t>(offset) + length > opentype.size()) return false;
    cff->assign(opentype.begin() + offset, opentype.begin() + offset + length);
    return true;
  }
  return false;
}

static bool diet_subset_cff(const std::vector<uint8_t>& opentype,
                            const std::set<uint16_t>& used_cids,
                            std::vector<uint8_t>* output) {
  std::vector<uint8_t> cff;
  if (!diet_extract_cff(opentype, &cff) || cff.size() < 4 ||
      cff[0] != 1 || cff[1] != 0 || used_cids.empty()) return false;

  const size_t header_size = cff[2];
  if (header_size < 4 || header_size > cff.size()) return false;
  DietCffIndex name, top, strings, global_subrs;
  if (!diet_read_cff_index(cff, header_size, &name) ||
      !diet_read_cff_index(cff, name.end, &top) ||
      !diet_read_cff_index(cff, top.end, &strings) ||
      !diet_read_cff_index(cff, strings.end, &global_subrs) ||
      top.items.empty()) return false;

  std::map<int, int64_t> top_offsets;
  // Collect the absolute locations needed to rebuild a CID-keyed font.
  size_t pos = top.items[0].first;
  std::vector<std::pair<int64_t, std::pair<size_t, size_t>>> operands;
  while (pos < top.items[0].second) {
    if (cff[pos] >= 32 || cff[pos] == 28 || cff[pos] == 29 || cff[pos] == 30) {
      int64_t value = 0;
      size_t b = 0, e = 0;
      if (!diet_read_cff_number(cff, &pos, &value, &b, &e)) return false;
      operands.push_back({value, {b, e}});
      continue;
    }
    int op = cff[pos++];
    if (op == 12) {
      if (pos >= top.items[0].second) return false;
      op = 0x0c00 | cff[pos++];
    }
    if (!operands.empty()) {
      if (op == 15) top_offsets[15] = operands.back().first;
      if (op == 17) top_offsets[17] = operands.back().first;
      if (op == 0x0c24) top_offsets[0x0c24] = operands.back().first;
      if (op == 0x0c25) top_offsets[0x0c25] = operands.back().first;
    }
    operands.clear();
  }
  if (!top_offsets.count(15) || !top_offsets.count(17) ||
      top_offsets[15] <= 2 || top_offsets[17] <= 0) return false;

  const size_t charset_pos = static_cast<size_t>(top_offsets[15]);
  const size_t charstrings_pos = static_cast<size_t>(top_offsets[17]);
  if (charset_pos >= charstrings_pos || charstrings_pos >= cff.size()) return false;
  DietCffIndex charstrings;
  if (!diet_read_cff_index(cff, charstrings_pos, &charstrings) ||
      charstrings.items.size() < 2) return false;
  const size_t old_charset_end =
      diet_cff_charset_end(cff, charset_pos, charstrings.items.size());
  if (!old_charset_end || old_charset_end > charstrings_pos) return false;

  const std::vector<uint16_t> cid_to_gid =
      cff_wrapper::build_cid_to_gid_map(cff.data(), cff.size());
  if (cid_to_gid.empty()) return false;
  std::map<uint16_t, uint16_t> gid_to_cid;
  for (uint16_t cid = 0; cid < cid_to_gid.size(); ++cid) {
    gid_to_cid[cid_to_gid[cid]] = cid;
  }
  std::vector<uint16_t> selected_gids{0};
  for (uint16_t gid = 1; gid < charstrings.items.size(); ++gid) {
    auto cid_it = gid_to_cid.find(gid);
    if (cid_it != gid_to_cid.end() && used_cids.count(cid_it->second)) {
      selected_gids.push_back(gid);
    }
  }
  if (selected_gids.size() >= charstrings.items.size()) return false;

  std::vector<uint8_t> new_charset{0};
  for (size_t i = 1; i < selected_gids.size(); ++i) {
    const uint16_t cid = gid_to_cid[selected_gids[i]];
    new_charset.push_back(static_cast<uint8_t>(cid >> 8));
    new_charset.push_back(static_cast<uint8_t>(cid));
  }
  std::vector<std::vector<uint8_t>> selected_charstrings;
  for (uint16_t gid : selected_gids) {
    const auto range = charstrings.items[gid];
    selected_charstrings.emplace_back(cff.begin() + range.first,
                                      cff.begin() + range.second);
  }
  const std::vector<uint8_t> new_charstrings =
      diet_write_cff_index(selected_charstrings);
  const ptrdiff_t charset_delta =
      static_cast<ptrdiff_t>(new_charset.size()) -
      static_cast<ptrdiff_t>(old_charset_end - charset_pos);
  const ptrdiff_t charstrings_delta =
      static_cast<ptrdiff_t>(new_charstrings.size()) -
      static_cast<ptrdiff_t>(charstrings.end - charstrings.begin);
  std::vector<uint8_t> subset;
  subset.insert(subset.end(), cff.begin(), cff.begin() + charset_pos);
  subset.insert(subset.end(), new_charset.begin(), new_charset.end());
  subset.insert(subset.end(), cff.begin() + old_charset_end,
                cff.begin() + charstrings_pos);
  subset.insert(subset.end(), new_charstrings.begin(), new_charstrings.end());
  subset.insert(subset.end(), cff.begin() + charstrings.end, cff.end());

  auto relocated = [&](int64_t old_offset) -> int64_t {
    int64_t value = old_offset;
    if (old_offset >= static_cast<int64_t>(old_charset_end)) value += charset_delta;
    if (old_offset >= static_cast<int64_t>(charstrings.end)) value += charstrings_delta;
    return value;
  };
  std::map<int64_t, int64_t> offset_map;
  for (const auto& entry : top_offsets) offset_map[entry.second] = relocated(entry.second);
  offset_map[static_cast<int64_t>(charset_pos)] = charset_pos;
  offset_map[static_cast<int64_t>(charstrings_pos)] =
      static_cast<int64_t>(charstrings_pos) + charset_delta;
  for (int op : {15, 16, 17, 18, 0x0c24, 0x0c25}) {
    if (!diet_patch_cff_dict(&subset, top.items[0].first, top.items[0].second,
                             offset_map, op)) return false;
  }

  // FDArray dictionaries contain absolute Private offsets. Relocate them as
  // well; all relative Subrs offsets remain valid because their private
  // dictionaries move by the same amount.
  auto fd_it = top_offsets.find(0x0c24);
  if (fd_it != top_offsets.end()) {
    const size_t new_fd_pos = static_cast<size_t>(relocated(fd_it->second));
    DietCffIndex fd_array;
    if (new_fd_pos >= subset.size() ||
        !diet_read_cff_index(subset, new_fd_pos, &fd_array)) return false;
    for (const auto& item : fd_array.items) {
      if (!diet_patch_cff_dict(&subset, item.first, item.second, offset_map, 18)) {
        return false;
      }
    }
  }

  *output = cff_wrapper::wrap_cff_in_opentype(subset);
  return !output->empty() && output->size() < opentype.size();
}

class DietSerializer {
 public:
  DietSerializer(const Pdf& source, const PdfDietOptions& options,
                 PdfDietStats* stats)
      : source_(source), options_(options), stats_(stats) {
    collect_page_image_targets();
    collect_used_cids();
  }

  int copy_reference(uint32_t object, uint16_t generation) {
    const uint64_t key = (static_cast<uint64_t>(object) << 16) | generation;
    auto found = object_map_.find(key);
    if (found != object_map_.end()) return found->second;

    const int id = static_cast<int>(objects_.size()) + 1;
    object_map_[key] = id;
    objects_.push_back(DietObject{});  // Reserve before following cycles.
    objects_.back().id = id;

    ResolvedObject resolved = resolve_reference(source_, object, generation);
    if (!resolved.success) {
      objects_[id - 1].body = "null";
      return id;
    }

    const Value& value = resolved.value;
    if (value.type == Value::STREAM) {
      DietObject& target = objects_[id - 1];
      target.stream = true;
      target.dict = value.stream.dict;
      target.dict.erase("Length");
      target.data = value.stream.data;
      if (options_.optimize_images && is_image(target.dict)) {
        optimize_image(value, object, generation, &target);
      } else {
        subset_font_stream(&target);
        compress_unfiltered_stream(&target);
      }
      return id;
    }

    objects_[id - 1].body = serialize_value(value);
    return id;
  }

  int copy_root() {
    auto it = source_.trailer.find("Root");
    if (it != source_.trailer.end() && it->second.type == Value::REFERENCE) {
      return copy_reference(it->second.ref_object_number,
                            it->second.ref_generation_number);
    }
    return source_.root ? copy_reference(source_.root, 0) : 0;
  }

  int copy_info() {
    auto it = source_.trailer.find("Info");
    if (it != source_.trailer.end() && it->second.type == Value::REFERENCE) {
      return copy_reference(it->second.ref_object_number,
                            it->second.ref_generation_number);
    }
    return source_.info ? copy_reference(source_.info, 0) : 0;
  }

  const std::vector<DietObject>& objects() const { return objects_; }

  std::string serialize_value(const Value& value) {
    switch (value.type) {
      case Value::UNDEFINED:
      case Value::NULL_OBJ: return "null";
      case Value::BOOLEAN: return value.boolean ? "true" : "false";
      case Value::NUMBER: {
        if (value.number == static_cast<int64_t>(value.number) &&
            std::abs(value.number) < 1e15) {
          return std::to_string(static_cast<int64_t>(value.number));
        }
        std::ostringstream out;
        out << value.number;
        return out.str();
      }
      case Value::STRING: return diet_escape_string(value.str);
      case Value::NAME: return diet_name(value.name);
      case Value::REFERENCE:
        return std::to_string(copy_reference(value.ref_object_number,
                                              value.ref_generation_number)) +
               " 0 R";
      case Value::ARRAY: {
        std::string out = "[";
        for (size_t i = 0; i < value.array.size(); ++i) {
          if (i) out += " ";
          out += serialize_value(value.array[i]);
        }
        return out + "]";
      }
      case Value::DICTIONARY: {
        std::string out = "<<\n";
        for (const auto& entry : value.dict) {
          out += diet_name(entry.first) + " " + serialize_value(entry.second) +
                 "\n";
        }
        return out + ">>";
      }
      case Value::STREAM: return "null";  // Indirect streams are handled above.
    }
    return "null";
  }

 private:
  static bool is_image(const Dictionary& dict) {
    auto type = dict.find("Subtype");
    return type != dict.end() && type->second.type == Value::NAME &&
           type->second.name == "Image";
  }

  void compress_unfiltered_stream(DietObject* target) {
    if (!target || target->data.size() < 128 ||
        target->dict.find("Filter") != target->dict.end()) {
      return;
    }
    std::vector<uint8_t> compressed;
    if (!diet_flate(target->data, &compressed) ||
        compressed.size() >= target->data.size()) {
      return;
    }
    target->data = std::move(compressed);
    target->dict["Filter"] = Value(Value::NAME);
    target->dict["Filter"].name = "FlateDecode";
  }

  static bool is_font_program(const Dictionary& dict) {
    auto subtype = dict.find("Subtype");
    return subtype != dict.end() && subtype->second.type == Value::NAME &&
           (subtype->second.name == "OpenType" || subtype->second.name == "Type1C" ||
            subtype->second.name == "CIDFontType0C");
  }

  void subset_font_stream(DietObject* target) {
    if (!target || used_cids_.empty()) return;
    std::set<uint16_t> used_glyphs(used_cids_.begin(), used_cids_.end());
    std::vector<uint8_t> subset;
    if (subset_truetype_glyf(target->data, used_glyphs, &subset)) {
      target->data = std::move(subset);
      auto length1 = target->dict.find("Length1");
      if (length1 != target->dict.end() && length1->second.type == Value::NUMBER)
        length1->second.number = static_cast<double>(target->data.size());
      if (stats_) ++stats_->subset_fonts;
      return;
    }
    if (!is_font_program(target->dict)) return;
    if (!diet_subset_cff(target->data, used_cids_, &subset) ||
        subset.size() >= target->data.size()) {
      return;
    }
    target->data = std::move(subset);
    auto length1 = target->dict.find("Length1");
    if (length1 != target->dict.end() && length1->second.type == Value::NUMBER) {
      length1->second.number = static_cast<double>(target->data.size());
    }
    if (stats_) ++stats_->subset_fonts;
  }

  static void collect_hex_cids(const std::vector<uint8_t>& data,
                               std::set<uint16_t>* cids) {
    if (!cids) return;
    for (size_t i = 0; i < data.size(); ++i) {
      if (data[i] != '<' || (i + 1 < data.size() && data[i + 1] == '<')) continue;
      ++i;
      std::vector<uint8_t> bytes;
      while (i < data.size() && data[i] != '>') {
        if (std::isxdigit(data[i])) {
          const int high = std::isdigit(data[i]) ? data[i] - '0'
                                                  : std::tolower(data[i]) - 'a' + 10;
          ++i;
          while (i < data.size() && std::isspace(data[i])) ++i;
          if (i < data.size() && std::isxdigit(data[i])) {
            const int low = std::isdigit(data[i]) ? data[i] - '0'
                                                   : std::tolower(data[i]) - 'a' + 10;
            bytes.push_back(static_cast<uint8_t>((high << 4) | low));
          }
        }
        ++i;
      }
      for (size_t p = 0; p + 1 < bytes.size(); p += 2) {
        cids->insert(static_cast<uint16_t>((bytes[p] << 8) | bytes[p + 1]));
      }
    }
  }

  void collect_content_value(const Value& value, std::set<uint64_t>* visited) {
    Value resolved = value;
    if (value.type == Value::REFERENCE) {
      const uint64_t key = (static_cast<uint64_t>(value.ref_object_number) << 16) |
                           value.ref_generation_number;
      if (!visited->insert(key).second) return;
      ResolvedObject object = resolve_reference(source_, value.ref_object_number,
                                                value.ref_generation_number);
      if (!object.success) return;
      resolved = std::move(object.value);
    }
    if (resolved.type != Value::STREAM) return;
    auto subtype = resolved.stream.dict.find("Subtype");
    if (subtype != resolved.stream.dict.end() && subtype->second.type == Value::NAME &&
        (subtype->second.name == "Image" || subtype->second.name == "OpenType")) {
      return;
    }
    collect_hex_cids(resolved.stream.data, &used_cids_);
    auto resources = resolved.stream.dict.find("Resources");
    if (resources != resolved.stream.dict.end() && resources->second.type == Value::DICTIONARY) {
      auto xobjects = resources->second.dict.find("XObject");
      if (xobjects != resources->second.dict.end() &&
          xobjects->second.type == Value::DICTIONARY) {
        for (const auto& entry : xobjects->second.dict) {
          if (entry.second.type == Value::REFERENCE) {
            collect_content_value(entry.second, visited);
          }
        }
      }
    }
  }

  void collect_used_cids() {
    used_cids_.insert(0);
    std::set<uint64_t> visited;
    for (const Page& page : source_.catalog.pages) {
      if (page.contents.empty()) {
        PageContent content = page.load_contents(source_);
        if (content.success) collect_hex_cids(content.data, &used_cids_);
      } else {
        for (const Value& content : page.contents) {
          collect_content_value(content, &visited);
        }
      }
      for (const auto& annotation : page.annotations) {
        if (!annotation) continue;
        for (const auto& appearance : annotation->appearance_streams) {
          collect_content_value(appearance.second, &visited);
        }
      }
    }
  }

  void optimize_image(const Value& source_value, uint32_t object,
                      uint16_t generation, DietObject* target) {
    auto preserve = [&]() {
      if (stats_) ++stats_->preserved_images;
    };

    ImageParseOptions parse_options;
    // The serializer already owns the encoded stream. Avoid another encoded
    // copy and avoid retaining every decoded image in the source PDF cache.
    parse_options.keep_raw_data = false;
    parse_options.cache_decoded_stream = false;
    ImageXObject image = parse_image_xobject(source_, source_value, object,
                                             generation, parse_options);
    if (image.width <= 0 || image.height <= 0 || image.bits_per_component != 8 ||
        image.image_mask || !diet_default_decode(image)) {
      // A soft mask, unusual decode array, or non-8-bit image needs its
      // original semantics retained.
      preserve();
      return;
    }

    if (image.soft_mask.type != Value::UNDEFINED &&
        image.soft_mask.type != Value::NULL_OBJ) {
      preserve();
      return;
    }

    const bool gray = image.color_space.type == ColorSpaceType::DeviceGray ||
                      (image.color_space.type == ColorSpaceType::ICCBased &&
                       image.color_space.num_components == 1);
    const bool rgb = image.color_space.type == ColorSpaceType::DeviceRGB ||
                     (image.color_space.type == ColorSpaceType::ICCBased &&
                      image.color_space.num_components == 3);
    const int channels = gray ? 1 : (rgb ? 3 : 0);
    if (channels == 0 || image.data.size() !=
                              static_cast<size_t>(image.width) * image.height * channels) {
      preserve();
      return;
    }

    int output_width = image.width;
    int output_height = image.height;
    auto target_it = image_targets_.find(object);
    if (target_it != image_targets_.end()) {
      output_width = target_it->second.first;
      output_height = target_it->second.second;
    }

    // Keep the decoded source in place. Only allocate a second pixel buffer
    // when the image really needs downsampling; large scanned pages otherwise
    // doubled peak memory for no benefit.
    std::vector<uint8_t> resized_pixels;
    const uint8_t* pixels = image.data.data();
    if (output_width < image.width || output_height < image.height) {
      resized_pixels.resize(static_cast<size_t>(output_width) * output_height * channels);
      for (int y = 0; y < output_height; ++y) {
        const int source_y = std::min(image.height - 1,
                                      y * image.height / output_height);
        for (int x = 0; x < output_width; ++x) {
          const int source_x = std::min(image.width - 1,
                                        x * image.width / output_width);
          const size_t source_offset =
              (static_cast<size_t>(source_y) * image.width + source_x) * channels;
          const size_t target_offset =
              (static_cast<size_t>(y) * output_width + x) * channels;
          std::copy_n(image.data.data() + source_offset, channels,
                      resized_pixels.data() + target_offset);
        }
      }
      pixels = resized_pixels.data();
    }

    std::vector<uint8_t> encoded;
    if (!diet_encode_jpeg(pixels, output_width, output_height,
                          channels, options_.jpeg_quality, &encoded) ||
        encoded.empty() || encoded.size() >= target->data.size()) {
      preserve();
      return;
    }

    target->data = std::move(encoded);
    target->dict["Width"] = Value(Value::NUMBER);
    target->dict["Width"].number = output_width;
    target->dict["Height"] = Value(Value::NUMBER);
    target->dict["Height"].number = output_height;
    target->dict.erase("Filter");
    target->dict.erase("DecodeParms");
    target->dict.erase("Decode");
    target->dict["Filter"] = Value(Value::NAME);
    target->dict["Filter"].name = "DCTDecode";
    if (gray && image.color_space.type == ColorSpaceType::DeviceGray) {
      target->dict["ColorSpace"] = Value(Value::NAME);
      target->dict["ColorSpace"].name = "DeviceGray";
    } else if (rgb && image.color_space.type == ColorSpaceType::DeviceRGB) {
      target->dict["ColorSpace"] = Value(Value::NAME);
      target->dict["ColorSpace"].name = "DeviceRGB";
    }
    if (stats_) ++stats_->rewritten_images;
  }

  void collect_page_image_targets() {
    if (!options_.optimize_images || options_.max_image_dpi == 0) return;
    for (const Page& page : source_.catalog.pages) {
      double width = 0.0;
      double height = 0.0;
      if (page.crop_box.size() >= 4) {
        width = page.crop_box[2] - page.crop_box[0];
        height = page.crop_box[3] - page.crop_box[1];
      } else if (page.media_box.size() >= 4) {
        width = page.media_box[2] - page.media_box[0];
        height = page.media_box[3] - page.media_box[1];
      }
      if (width <= 0.0 || height <= 0.0) continue;
      auto xobject_it = page.resources.find("XObject");
      if (xobject_it == page.resources.end() ||
          xobject_it->second.type != Value::DICTIONARY) continue;
      for (const auto& entry : xobject_it->second.dict) {
        if (entry.second.type != Value::REFERENCE) continue;
        ResolvedObject resolved = resolve_reference(
            source_, entry.second.ref_object_number,
            entry.second.ref_generation_number);
        if (!resolved.success || resolved.value.type != Value::STREAM ||
            !is_image(resolved.value.stream.dict)) continue;
        auto width_it = resolved.value.stream.dict.find("Width");
        auto height_it = resolved.value.stream.dict.find("Height");
        if (width_it == resolved.value.stream.dict.end() ||
            height_it == resolved.value.stream.dict.end() ||
            width_it->second.type != Value::NUMBER ||
            height_it->second.type != Value::NUMBER) continue;
        const int image_width = static_cast<int>(width_it->second.number);
        const int image_height = static_cast<int>(height_it->second.number);
        if (image_width < width * 0.75 || image_height < height * 0.75) continue;
        const int target_width = static_cast<int>(std::ceil(width * options_.max_image_dpi / 72.0));
        const int target_height = static_cast<int>(std::ceil(height * options_.max_image_dpi / 72.0));
        const double scale = std::min({1.0,
            static_cast<double>(target_width) / image_width,
            static_cast<double>(target_height) / image_height});
        const std::pair<int, int> target = {
            std::max(1, static_cast<int>(std::round(image_width * scale))),
            std::max(1, static_cast<int>(std::round(image_height * scale)))};
        auto& stored = image_targets_[entry.second.ref_object_number];
        stored.first = std::max(stored.first, target.first);
        stored.second = std::max(stored.second, target.second);
      }
    }
  }

  const Pdf& source_;
  const PdfDietOptions& options_;
  PdfDietStats* stats_ = nullptr;
  std::map<uint64_t, int> object_map_;
  std::map<uint32_t, std::pair<int, int>> image_targets_;
  std::set<uint16_t> used_cids_;
  std::vector<DietObject> objects_;
};

static std::string diet_stream_dictionary(DietSerializer* serializer,
                                           const Dictionary& dict,
                                           size_t length) {
  std::string out = "<<\n";
  for (const auto& entry : dict) {
    if (entry.first == "Length") continue;
    out += diet_name(entry.first) + " " + serializer->serialize_value(entry.second) +
           "\n";
  }
  out += "/Length " + std::to_string(length) + "\n>>";
  return out;
}

static bool diet_is_signed(const Pdf& pdf) {
  for (const auto& signature : pdf.catalog.signature_fields) {
    if (signature.signature_present || signature.is_signed ||
        signature.byte_range_valid) {
      return true;
    }
  }
  return false;
}

static WriteResult diet_structural(const Pdf& source,
                                   const PdfDietOptions& options,
                                   std::vector<uint8_t>& output,
                                   PdfDietStats* stats) {
  WriteResult result;
  DietSerializer serializer(source, options, stats);
  const int root = serializer.copy_root();
  const int info = serializer.copy_info();
  if (root == 0) {
    result.error = "PDF has no document catalog";
    result.kind = ErrorKind::Malformed;
    return result;
  }

  // Serialization can discover references inside stream dictionaries and
  // trailer entries. Traverse those before sizing the xref table or iterating
  // the object vector; appending objects during that iteration invalidates
  // references and leaves the xref too short.
  std::vector<std::pair<std::string, std::string>> trailer_entries;
  for (const auto& entry : source.trailer) {
    if (entry.first == "Size" || entry.first == "Root" || entry.first == "Info" ||
        entry.first == "Prev" || entry.first == "Encrypt") continue;
    trailer_entries.emplace_back(diet_name(entry.first),
                                 serializer.serialize_value(entry.second));
  }
  std::vector<std::string> stream_dicts;
  for (size_t i = 0; i < serializer.objects().size(); ++i) {
    stream_dicts.emplace_back();
    if (serializer.objects()[i].stream) {
      const Dictionary dict = serializer.objects()[i].dict;
      const size_t length = serializer.objects()[i].data.size();
      stream_dicts[i] = diet_stream_dictionary(&serializer, dict, length);
    }
  }

  std::ostringstream out;
  int major = source.version_major > 0 ? source.version_major : 1;
  int minor = source.version_minor >= 0 ? source.version_minor : 4;
  out << "%PDF-" << major << "." << minor << "\n%\xE2\xE3\xCF\xD3\n";

  std::vector<size_t> offsets(serializer.objects().size() + 1, 0);
  for (const auto& object : serializer.objects()) {
    offsets[object.id] = static_cast<size_t>(out.tellp());
    out << object.id << " 0 obj\n";
    if (object.stream) {
      out << stream_dicts[object.id - 1] << "\nstream\n";
      out.write(reinterpret_cast<const char*>(object.data.data()),
                static_cast<std::streamsize>(object.data.size()));
      out << "\nendstream\n";
    } else {
      out << object.body << "\n";
    }
    out << "endobj\n";
  }

  const size_t xref_offset = static_cast<size_t>(out.tellp());
  out << "xref\n0 " << offsets.size() << "\n0000000000 65535 f \n";
  for (size_t i = 1; i < offsets.size(); ++i) {
    char line[32];
    snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[i]);
    out << line;
  }
  out << "trailer\n<<\n/Size " << offsets.size() << "\n/Root " << root
      << " 0 R\n";
  if (info) out << "/Info " << info << " 0 R\n";
  for (const auto& entry : trailer_entries) {
    out << entry.first << " " << entry.second << "\n";
  }
  out << ">>\nstartxref\n" << xref_offset << "\n%%EOF\n";

  const std::string bytes = out.str();
  output.assign(bytes.begin(), bytes.end());
  result.success = true;
  result.bytes_written = output.size();
  if (stats) {
    stats->output_bytes = output.size();
    stats->output_objects = serializer.objects().size();
    stats->removed_objects = stats->source_objects > stats->output_objects
                                 ? stats->source_objects - stats->output_objects
                                 : 0;
  }
  return result;
}

static bool diet_is_image_xobject(const Dictionary& dict) {
  auto type = dict.find("Subtype");
  return type != dict.end() && type->second.type == Value::NAME &&
         type->second.name == "Image";
}

static float diet_page_dpi(const Pdf& source, const Page& page,
                           uint32_t requested_dpi) {
  double width = 0.0;
  double height = 0.0;
  if (page.crop_box.size() >= 4) {
    width = page.crop_box[2] - page.crop_box[0];
    height = page.crop_box[3] - page.crop_box[1];
  } else if (page.media_box.size() >= 4) {
    width = page.media_box[2] - page.media_box[0];
    height = page.media_box[3] - page.media_box[1];
  }
  if (width <= 0.0 || height <= 0.0) return static_cast<float>(requested_dpi);

  // Do not upscale a raster page that is already below the requested output
  // resolution. This is common for scanned PDFs whose page image is placed at
  // approximately 72 DPI.
  // Read image dimensions directly from the XObject stream dictionaries without
  // decoding pixel data -- render_page will decode the images in parallel later,
  // so decoding them here would be pure waste on image-heavy pages.
  auto xobject_it = page.resources.find("XObject");
  if (xobject_it != page.resources.end() &&
      xobject_it->second.type == Value::DICTIONARY) {
    for (const auto& entry : xobject_it->second.dict) {
      // Resolve reference if needed (mirrors parse_xobject_resources, which
      // accepts both references and directly-embedded stream values).
      const Value& xobj_value = entry.second;
      ResolvedObject resolved;
      const Dictionary* stream_dict = nullptr;
      if (xobj_value.type == Value::REFERENCE) {
        resolved = resolve_reference(
            source, xobj_value.ref_object_number,
            xobj_value.ref_generation_number);
        if (resolved.success && resolved.value.type == Value::STREAM &&
            diet_is_image_xobject(resolved.value.stream.dict)) {
          stream_dict = &resolved.value.stream.dict;
        }
      } else if (xobj_value.type == Value::STREAM &&
                 diet_is_image_xobject(xobj_value.stream.dict)) {
        stream_dict = &xobj_value.stream.dict;
      }
      if (!stream_dict) continue;
      auto wi = stream_dict->find("Width");
      auto hi = stream_dict->find("Height");
      if (wi == stream_dict->end() || hi == stream_dict->end() ||
          wi->second.type != Value::NUMBER ||
          hi->second.type != Value::NUMBER) continue;
      const double image_width = wi->second.number;
      const double image_height = hi->second.number;
      const double coverage = std::min(
          image_width / std::max(1.0, width),
          image_height / std::max(1.0, height));
      if (coverage >= 0.75) {
        const double current_dpi =
            std::min(image_width / std::max(1.0, width / 72.0),
                     image_height / std::max(1.0, height / 72.0));
        if (current_dpi > 0.0 && current_dpi < requested_dpi) {
          return static_cast<float>(std::max(36.0, current_dpi));
        }
      }
    }
  }
  return static_cast<float>(requested_dpi);
}

static WriteResult diet_flatten(const Pdf& source, const PdfDietOptions& options,
                                std::vector<uint8_t>& output,
                                PdfDietStats* stats) {
  WriteResult result;
  std::unique_ptr<RenderBackend> backend = make_backend(BackendKind::LightVG);
  if (!backend) {
    result.error = "No rendering backend is available for visual flattening";
    result.kind = ErrorKind::Unsupported;
    return result;
  }

  PdfWriter writer;
  for (const Page& page : source.catalog.pages) {
    RenderOptions render_options;
    render_options.dpi = diet_page_dpi(source, page, options.max_image_dpi);
    render_options.format = RenderOptions::Format::JPEG;
    render_options.jpeg_quality = options.jpeg_quality;
    RenderResult rendered = backend->render_page(source, page, render_options);
    if (!rendered.success || rendered.pixels.empty()) {
      result.error = rendered.error.empty() ? "Failed to render page" : rendered.error;
      result.kind = ErrorKind::Internal;
      return result;
    }

    ImageData image;
    image.width = static_cast<int>(rendered.width);
    image.height = static_cast<int>(rendered.height);
    image.channels = 3;
    image.raw_data.resize(static_cast<size_t>(image.width) * image.height * 3);
    for (size_t i = 0, p = 0; i < image.raw_data.size(); i += 3, p += 4) {
      image.raw_data[i] = rendered.pixels[p];
      image.raw_data[i + 1] = rendered.pixels[p + 1];
      image.raw_data[i + 2] = rendered.pixels[p + 2];
    }
    std::vector<uint8_t> jpeg;
    if (!diet_encode_jpeg(image.raw_data.data(), image.width, image.height, 3,
                          options.jpeg_quality, &jpeg)) {
      result.error = "Failed to encode flattened page";
      result.kind = ErrorKind::Internal;
      return result;
    }
    image.encoded_data = std::move(jpeg);
    image.is_jpeg = true;
    const std::string image_name = writer.add_image(image, ImageCompression::DCT);

    double width = 0.0;
    double height = 0.0;
    if (page.crop_box.size() >= 4) {
      width = page.crop_box[2] - page.crop_box[0];
      height = page.crop_box[3] - page.crop_box[1];
    } else if (page.media_box.size() >= 4) {
      width = page.media_box[2] - page.media_box[0];
      height = page.media_box[3] - page.media_box[1];
    }
    if (width <= 0.0 || height <= 0.0) {
      width = image.width * 72.0 / render_options.dpi;
      height = image.height * 72.0 / render_options.dpi;
    }
    PageSize page_size{width, height};
    writer.add_page(page_size, [image_name, width, height](PageBuilder& builder) {
      builder.draw_image(image_name, 0, 0, width, height);
    });
    if (stats) ++stats->rewritten_images;
  }
  result = writer.write_to_memory(output);
  if (stats) stats->output_bytes = output.size();
  return result;
}

}  // namespace

WriteResult diet_pdf(const Pdf& source_pdf, const PdfDietOptions& options,
                     std::vector<uint8_t>& output, PdfDietStats* stats) {
  output.clear();
  if (stats) {
    *stats = PdfDietStats{};
    stats->input_bytes = source_pdf.data_size;
    stats->source_objects = source_pdf.size;
  }
  if (source_pdf.encrypt != 0 || !source_pdf.security.encryption_key.empty()) {
    WriteResult result;
    result.error = "Dieting encrypted PDFs is unsupported";
    result.kind = ErrorKind::Encrypted;
    return result;
  }
  if (diet_is_signed(source_pdf)) {
    WriteResult result;
    result.error = "Dieting signed PDFs is unsupported";
    result.kind = ErrorKind::Unsupported;
    return result;
  }
  if (options.mode == PdfDietMode::VisualFlatten) {
    return diet_flatten(source_pdf, options, output, stats);
  }
  return diet_structural(source_pdf, options, output, stats);
}

}  // namespace nanopdf
