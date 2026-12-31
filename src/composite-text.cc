// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "composite-text.hh"

#include <algorithm>
#include <map>
#include <mutex>

#include "font-unicode-map.hh"

extern "C" {
#include "npdf-cmap.h"
}

namespace nanopdf {

namespace {

const npdf_collection_text* load_collection(int number) {
  static std::mutex mutex;
  // Kept until the program ends: there are few.
  static auto& loaded = *new std::map<int, npdf_collection_text>();
  if (number <= 0) return nullptr;
  std::lock_guard<std::mutex> lock(mutex);
  const auto known = loaded.find(number);
  if (known != loaded.end()) return known->second.data ? &known->second : nullptr;
  npdf_collection_text& text = loaded[number];
  if (!npdf_collection_load(number, &text)) text = npdf_collection_text();
  return text.data ? &text : nullptr;
}

std::vector<uint32_t> from_utf8(const char* text) {
  std::vector<uint32_t> characters;
  for (; *text; ++text) {
    const unsigned char c = static_cast<unsigned char>(*text);
    if ((c & 0xC0) == 0x80 && !characters.empty()) {
      characters.back() = characters.back() << 6 | (c & 0x3F);
    } else {
      characters.push_back(c >= 0xF0 ? c & 7 : c >= 0xE0 ? c & 15 : c >= 0xC0 ? c & 31 : c);
    }
  }
  return characters;
}

}  // namespace

struct CompositeEncoding::Impl {
  npdf_cmap map = npdf_cmap();
  ~Impl() { npdf_cmap_destroy(&map); }
};

CompositeEncoding::CompositeEncoding() : impl_(new Impl()) {}
CompositeEncoding::~CompositeEncoding() = default;

bool CompositeEncoding::load_predefined(const std::string& name) {
  std::unique_ptr<Impl> impl(new Impl());
  if (!npdf_cmap_predefined(name.c_str() + (!name.empty() && name[0] == '/'), &impl->map)) {
    return false;
  }
  impl_ = std::move(impl);
  return true;
}

void CompositeEncoding::add_embedded(const uint8_t* data, size_t size) {
  npdf_cmap_parse(data, size, &impl_->map);
}

void CompositeEncoding::set_collection(const std::string& ordering) {
  int number = impl_->map.collection;
  if (!number) {
    number = npdf_collection_find(reinterpret_cast<const uint8_t*>(ordering.data()),
                                  ordering.size());
  }
  characters_ = load_collection(number);
}

void CompositeEncoding::set_vertical(bool vertical) { impl_->map.vertical = vertical; }

bool CompositeEncoding::valid() const {
  return impl_->map.layer_count > 0 || impl_->map.identity;
}

bool CompositeEncoding::vertical() const { return impl_->map.vertical != 0; }

CompositeCode CompositeCode::at(const Type0Font& font, const std::string& text, size_t at) {
  CompositeCode out;
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.data()) + at;
  const size_t left = text.size() - at;
  if (font.composite) {
    out.length = npdf_cmap_next(&font.composite->impl_->map, bytes, left, &out.code, &out.cid);
    out.length = std::min(std::max<size_t>(out.length, 1), left);
    return out;
  }
  out.length = left > 1 ? 2 : 1;
  out.code = left > 1 ? static_cast<uint32_t>(bytes[0]) << 8 | bytes[1] : bytes[0];
  out.cid = out.code;
  return out;
}

std::vector<uint32_t> CompositeCode::characters(const Type0Font& font) const {
  const std::vector<uint32_t>* sequence = nullptr;
  if (try_map_tounicode_sequence(code, &font, &sequence)) return *sequence;
  uint32_t unicode = 0;
  if (try_map_tounicode(code, &font, &unicode)) return {unicode};
  char text[64];
  if (font.composite && font.composite->characters_ &&
      npdf_collection_get(static_cast<const npdf_collection_text*>(font.composite->characters_),
                          cid, text)) {
    return from_utf8(text);
  }
  return {};
}

}  // namespace nanopdf
