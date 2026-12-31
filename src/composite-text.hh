// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// The codes in strings of composite (Type0) fonts, with the predefined
// encodings and the Chinese, Japanese and Korean glyph collections.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nanopdf.hh"

namespace nanopdf {

// What a composite font's /Encoding says.
class CompositeEncoding {
 public:
  CompositeEncoding();
  ~CompositeEncoding();
  CompositeEncoding(const CompositeEncoding&) = delete;
  CompositeEncoding& operator=(const CompositeEncoding&) = delete;

  // Starts with the predefined encoding @name. False if there is none.
  bool load_predefined(const std::string& name);
  // Adds an embedded one to what there is.
  void add_embedded(const uint8_t* data, size_t size);
  // Sets the glyph collection, such as "Japan1", if the encoding has none.
  void set_collection(const std::string& ordering);
  void set_vertical(bool vertical);

  bool valid() const;     // Has any codes
  bool vertical() const;
  bool has_collection() const { return characters_ != nullptr; }

 private:
  friend struct CompositeCode;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  const void* characters_ = nullptr;
};

struct CompositeCode {
  uint32_t code = 0;  // For /ToUnicode
  uint32_t cid = 0;   // For widths and glyphs
  size_t length = 0;  // In bytes

  // The code at @at, which must be in @text.
  static CompositeCode at(const Type0Font& font, const std::string& text, size_t at);

  // What it stands for, by /ToUnicode or else by the glyph collection. Empty if
  // neither knows.
  std::vector<uint32_t> characters(const Type0Font& font) const;
};

}  // namespace nanopdf
