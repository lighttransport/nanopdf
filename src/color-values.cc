// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "color-values.hh"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "pdf-function.hh"

namespace nanopdf {

int color_component_count(const ColorSpace* space) {
  if (!space) return 3;
  switch (space->type) {
    case ColorSpaceType::DeviceGray:
    case ColorSpaceType::CalGray:
    case ColorSpaceType::Separation:
    case ColorSpaceType::Indexed:
      return 1;
    case ColorSpaceType::DeviceCMYK:
      return 4;
    case ColorSpaceType::DeviceN:
      return static_cast<int>(space->colorant_names.size());
    case ColorSpaceType::ICCBased:
      return space->num_components > 0 ? space->num_components : 3;
    default:
      return 3;
  }
}

std::shared_ptr<const color::IccProfileInfo> load_icc_profile(const Pdf& pdf, const Value& stream,
                                                              int components) {
  if (stream.type != Value::STREAM) return nullptr;
  const DecodedStream decoded = decode_stream(pdf, stream);
  if (!decoded.success || decoded.data.empty()) return nullptr;

  // Pages mostly name the same few profiles again and again.
  using Known = std::pair<uint64_t, std::shared_ptr<const color::IccProfileInfo>>;
  static std::mutex mutex;
  static std::vector<Known> known;
  uint64_t key = 0xcbf29ce484222325ull ^ static_cast<uint64_t>(components);
  for (uint8_t byte : decoded.data) key = (key ^ byte) * 0x100000001b3ull;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const Known& one : known) {
      if (one.first == key) return one.second;
    }
  }

  auto profile = std::make_shared<color::IccProfileInfo>(
      color::parse_icc_profile(decoded.data.data(), decoded.data.size()));
  bool used = profile->valid && profile->num_components == components &&
              (profile->has_clut || profile->is_matrix_profile);
  if (used && components != 4) {
    float most = 0;
    const int steps = components == 1 ? 17 : 5;
    const int total = components == 1 ? steps : steps * steps * steps;
    for (int i = 0; i < total; ++i) {
      const float scale = 1.0f / static_cast<float>(steps - 1);
      const float in[3] = {(i % steps) * scale, (i / steps % steps) * scale,
                           (i / steps / steps) * scale};
      const color::RGB out = color::iccbased_to_rgb(in, components, *profile);
      const color::RGB plain = components == 1 ? color::gray_to_rgb(in[0])
                                               : color::RGB(in[0], in[1], in[2]);
      most = std::max({most, std::abs(out.r - plain.r), std::abs(out.g - plain.g),
                       std::abs(out.b - plain.b)});
    }
    used = most > 3.0f / 255.0f;
  }
  std::shared_ptr<const color::IccProfileInfo> result;
  if (used) result = std::move(profile);
  std::lock_guard<std::mutex> lock(mutex);
  if (known.size() >= 16) known.erase(known.begin());
  known.emplace_back(key, result);
  return result;
}

color::RGB color_to_rgb(const Pdf& pdf, const ColorSpace* space,
                        const std::vector<double>& values, int depth) {
  auto at = [&](size_t i) { return i < values.size() ? static_cast<float>(values[i]) : 0.0f; };
  const ColorSpaceType type = space ? space->type : ColorSpaceType::DeviceRGB;
  switch (type) {
    case ColorSpaceType::CalGray:
      return color::calgray_to_rgb(at(0), space->white_point, space->black_point, space->gamma);
    case ColorSpaceType::CalRGB:
      return color::calrgb_to_rgb(at(0), at(1), at(2), space->white_point, space->black_point,
                                  space->gamma, space->matrix);
    case ColorSpaceType::Lab: {
      color::Lab lab;
      lab.L = at(0), lab.a = at(1), lab.b = at(2);
      return color::lab_to_rgb(lab, space->white_point);
    }
    case ColorSpaceType::Separation:
    case ColorSpaceType::DeviceN: {
      std::vector<double> out;
      if (depth < 4 && space->base_color_space &&
          pdfunc::evaluate(pdf, space->tint_function, values, out)) {
        return color_to_rgb(pdf, space->base_color_space.get(), out, depth + 1);
      }
      return color::gray_to_rgb(1.0f - at(0));
    }
    case ColorSpaceType::ICCBased: {
      if (!space->icc) break;
      const float in[4] = {at(0), at(1), at(2), at(3)};
      return color::iccbased_to_rgb(in, space->num_components, *space->icc);
    }
    case ColorSpaceType::Indexed: {
      const ColorSpace* base = space->base_color_space.get();
      const size_t count = static_cast<size_t>(color_component_count(base));
      const double most = std::max(space->hival, 0);
      const size_t start = static_cast<size_t>(std::clamp(values.empty() ? 0.0 : values[0], 0.0, most)) * count;
      if (depth >= 4 || start + count > space->lookup_table.size()) return color::RGB(0, 0, 0);
      std::vector<double> entry(count);
      for (size_t i = 0; i < count; ++i) entry[i] = space->lookup_table[start + i] / 255.0;
      if (base && base->type == ColorSpaceType::Lab) {
        entry[0] *= 100, entry[1] = entry[1] * 200 - 100, entry[2] = entry[2] * 200 - 100;
      }
      return color_to_rgb(pdf, base, entry, depth + 1);
    }
    default:
      break;
  }
  switch (color_component_count(space)) {
    case 1:
      return color::gray_to_rgb(at(0));
    case 4:
      return color::cmyk_to_rgb(at(0), at(1), at(2), at(3));
    default:
      return color::RGB(at(0), at(1), at(2));
  }
}

// Resolved and decoded once rather than each time that it is evaluated.
Value prepare_function(const Pdf& pdf, const Value& given) {
  Value function = given;
  if (function.type == Value::REFERENCE) {
    auto resolved =
        resolve_reference(pdf, function.ref_object_number, function.ref_generation_number);
    if (!resolved.success) return Value();
    function = resolved.value;
  }
  if (function.type == Value::ARRAY) {
    for (Value& one : function.array) {
      if (one.type != Value::ARRAY) one = prepare_function(pdf, one);
    }
  } else if (function.type == Value::STREAM) {
    auto decoded = decode_stream(pdf, function);
    if (!decoded.success) return Value();
    function.stream.data = std::move(decoded.data);
    function.stream.dict.erase("Filter");
    function.stream.dict.erase("DecodeParms");
    function.stream.object_number = 0;  // Decrypted as well.
  }
  return function;
}

std::shared_ptr<const ColorSpace> load_color_space(const Pdf& pdf, const std::string& name,
                                                   const Value* entry) {
  Value value;
  if (entry) {
    value = *entry;
    if (value.type == Value::REFERENCE) {
      auto resolved = resolve_reference(pdf, value.ref_object_number, value.ref_generation_number);
      if (!resolved.success) return nullptr;
      value = resolved.value;
    }
  } else {
    value.type = Value::NAME;
    value.name = name;
  }
  if (value.type == Value::NAME && value.name == "Pattern") return nullptr;
  if (value.type == Value::ARRAY && !value.array.empty() && value.array[0].type == Value::NAME &&
      value.array[0].name == "Pattern") {
    if (value.array.size() < 2) return nullptr;
    const Value below = value.array[1];
    value = below;
  }
  auto space = std::make_shared<ColorSpace>(parse_color_space(pdf, value));
  for (ColorSpace* one = space.get(); one; one = one->base_color_space.get()) {
    if (one->type == ColorSpaceType::Separation || one->type == ColorSpaceType::DeviceN) {
      one->tint_function = prepare_function(pdf, one->tint_function);
    }
  }
  return space;
}

namespace {

// A gray image of 8 bits as a stream that needs no decoding.
Value gray_stream(int width, int height, std::vector<uint8_t> samples) {
  auto number = [](double v) {
    Value value;
    value.type = Value::NUMBER;
    value.number = v;
    return value;
  };
  Value stream;
  stream.type = Value::STREAM;
  stream.stream.dict["Width"] = number(width);
  stream.stream.dict["Height"] = number(height);
  stream.stream.dict["BitsPerComponent"] = number(8);
  Value gray;
  gray.type = Value::NAME;
  gray.name = "DeviceGray";
  stream.stream.dict["ColorSpace"] = gray;
  stream.stream.data = std::move(samples);
  return stream;
}

bool is_set(const Value& value) {
  return value.type != Value::UNDEFINED && value.type != Value::NULL_OBJ;
}

}  // namespace

void normalize_image(const Pdf& pdf, ImageXObject& image) {
  if (image.image_mask || image.width <= 0 || image.height <= 0 || image.data.empty()) return;
  const size_t width = image.width, height = image.height;

  Value mask = image.mask;
  if (mask.type == Value::REFERENCE) {
    auto resolved = resolve_reference(pdf, mask.ref_object_number, mask.ref_generation_number);
    mask = resolved.success ? resolved.value : Value();
  }
  if (mask.type == Value::STREAM && !is_set(image.soft_mask)) {
    const ImageXObject stencil = parse_image_xobject(pdf, mask, image.mask.ref_object_number,
                                                     image.mask.ref_generation_number);
    if (stencil.image_mask && stencil.width > 0 && stencil.height > 0) {
      const size_t w = stencil.width, h = stencil.height, stride = (w + 7) / 8;
      if (stencil.data.size() / stride >= h) {
        const bool inverted = stencil.decode.size() >= 2 && stencil.decode[0] > stencil.decode[1];
        std::vector<uint8_t> alpha(w * h);
        for (size_t y = 0; y < h; ++y) {
          for (size_t x = 0; x < w; ++x) {
            const bool bit = stencil.data[y * stride + x / 8] >> (7 - x % 8) & 1;
            alpha[y * w + x] = bit == inverted ? 255 : 0;
          }
        }
        image.soft_mask = gray_stream(stencil.width, stencil.height, std::move(alpha));
      }
    }
  }

  const ColorSpace& space = image.color_space;
  const size_t count = static_cast<size_t>(std::max(color_component_count(&space), 1));
  const int bits = image.bits_per_component;
  if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16) return;
  const size_t stride = (width * count * bits + 7) / 8;
  // Of a JPEG the decoder may have changed the number of components.
  if (image.filter == "DCTDecode" && image.data.size() != stride * height) return;

  const bool indexed = space.type == ColorSpaceType::Indexed;
  const bool lab = space.type == ColorSpaceType::Lab;
  const double most = static_cast<double>((1u << bits) - 1);
  std::vector<double> low(count, 0.0), high(count, indexed ? most : 1.0);
  if (lab) {
    low = {0, -100, -100}, high = {100, 100, 100};
  }
  bool decoded = false;
  if (image.decode.size() >= 2 * count) {
    for (size_t i = 0; i < count; ++i) {
      if (image.decode[2 * i] != low[i] || image.decode[2 * i + 1] != high[i]) decoded = true;
      low[i] = image.decode[2 * i], high[i] = image.decode[2 * i + 1];
    }
  }
  const bool keyed = mask.type == Value::ARRAY && mask.array.size() >= 2 * count &&
                     !is_set(image.soft_mask);
  const bool one_gray =
      space.type == ColorSpaceType::DeviceGray || space.type == ColorSpaceType::CalGray;
  const bool other = indexed || lab || space.type == ColorSpaceType::Separation ||
                     space.type == ColorSpaceType::DeviceN || (space.icc != nullptr);
  const bool convert = decoded || other || !(bits == 8 || (bits == 1 && one_gray));
  if (!convert && !keyed) return;

  ColorSpace prepared = space;
  for (ColorSpace* one = &prepared; one; one = one->base_color_space.get()) {
    if (one->type == ColorSpaceType::Separation || one->type == ColorSpaceType::DeviceN) {
      one->tint_function = prepare_function(pdf, one->tint_function);
    }
  }
  const size_t out_count = one_gray ? 1 : 3;
  std::vector<uint8_t> out(convert ? width * height * out_count : 0);
  std::vector<uint8_t> alpha(keyed ? width * height : 0);
  auto level = [](double v) {
    return static_cast<uint8_t>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5);
  };
  // Images have few colors or many neighbors of the same: each is worked out once.
  std::unordered_map<uint64_t, uint32_t> known;
  std::vector<uint32_t> sample(count);
  std::vector<double> values(count);
  uint64_t last_key = ~0ull;
  uint32_t last_color = 0;
  for (size_t y = 0; y < height; ++y) {
    if ((y + 1) * stride > image.data.size()) break;
    const uint8_t* row = image.data.data() + y * stride;
    for (size_t x = 0; x < width; ++x) {
      uint64_t key = 0;
      for (size_t i = 0; i < count; ++i) {
        const size_t at = x * count + i;
        uint32_t v;
        if (bits == 8) {
          v = row[at];
        } else if (bits == 16) {
          v = static_cast<uint32_t>(row[2 * at]) << 8 | row[2 * at + 1];
        } else {
          v = row[at * bits / 8] >> (8 - bits - at * bits % 8) & ((1u << bits) - 1);
        }
        sample[i] = v;
        key = key * 257 + (bits == 16 ? v >> 8 : v);
      }
      if (keyed) {
        bool out_of_range = false;
        for (size_t i = 0; i < count; ++i) {
          if (sample[i] < mask.array[2 * i].number || sample[i] > mask.array[2 * i + 1].number) {
            out_of_range = true;
          }
        }
        alpha[y * width + x] = out_of_range ? 255 : 0;
      }
      if (!convert) continue;
      const bool keep = count <= 7;
      if (!keep || key != last_key) {
        const auto found = keep ? known.find(key) : known.end();
        if (found != known.end()) {
          last_color = found->second;
        } else {
          for (size_t i = 0; i < count; ++i) {
            values[i] = low[i] + sample[i] * (high[i] - low[i]) / most;
          }
          if (one_gray) {
            last_color = level(values[0]);
          } else {
            const color::RGB rgb = color_to_rgb(pdf, &prepared, values);
            last_color = static_cast<uint32_t>(level(rgb.r)) << 16 |
                         static_cast<uint32_t>(level(rgb.g)) << 8 | level(rgb.b);
          }
          if (keep && known.size() < 200000) known.emplace(key, last_color);
        }
        last_key = key;
      }
      uint8_t* to = out.data() + (y * width + x) * out_count;
      if (one_gray) {
        to[0] = static_cast<uint8_t>(last_color);
      } else {
        to[0] = static_cast<uint8_t>(last_color >> 16);
        to[1] = static_cast<uint8_t>(last_color >> 8);
        to[2] = static_cast<uint8_t>(last_color);
      }
    }
  }
  if (keyed) image.soft_mask = gray_stream(image.width, image.height, std::move(alpha));
  if (convert) {
    image.data = std::move(out);
    image.bits_per_component = 8;
    image.color_space =
        ColorSpace(one_gray ? ColorSpaceType::DeviceGray : ColorSpaceType::DeviceRGB);
    image.decode.clear();
  }
}

namespace {

bool is_space(char c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}

// The few kinds of objects that the dictionary of an inline image has.
class InlineReader {
 public:
  InlineReader(std::string_view text, size_t pos) : text_(text), pos_(pos) {}

  size_t pos() const { return pos_; }
  void skip_space() {
    while (pos_ < text_.size() && is_space(text_[pos_])) ++pos_;
  }
  bool at(std::string_view what) const { return text_.substr(pos_, what.size()) == what; }
  void skip(size_t n) { pos_ = std::min(pos_ + n, text_.size()); }
  bool done() const { return pos_ >= text_.size(); }

  Value read(int depth = 0) {
    Value value;
    skip_space();
    if (done()) return value;
    const char c = text_[pos_];
    if (c == '/') {
      ++pos_;
      value.type = Value::NAME;
      std::string word = regular();
      for (size_t i = 0; i < word.size(); ++i) {
        if (word[i] == '#' && i + 2 < word.size() &&
            std::isxdigit(static_cast<unsigned char>(word[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(word[i + 2]))) {
          value.name += static_cast<char>(std::strtol(word.substr(i + 1, 2).c_str(), nullptr, 16));
          i += 2;
        } else {
          value.name += word[i];
        }
      }
    } else if (at("<<")) {
      pos_ += 2;
      value.type = Value::DICTIONARY;
      while (depth < 8) {
        skip_space();
        if (done() || text_[pos_] != '/') break;
        const std::string key = read(depth + 1).name;
        value.dict[key] = read(depth + 1);
      }
      if (at(">>")) pos_ += 2;
    } else if (c == '[') {
      ++pos_;
      value.type = Value::ARRAY;
      while (depth < 8) {
        skip_space();
        if (done() || text_[pos_] == ']') break;
        const size_t before = pos_;
        value.array.push_back(read(depth + 1));
        if (pos_ == before) break;
      }
      if (at("]")) ++pos_;
    } else if (c == '<') {
      ++pos_;
      value.type = Value::STRING;
      std::string digits;
      while (!done() && text_[pos_] != '>') {
        if (std::isxdigit(static_cast<unsigned char>(text_[pos_]))) digits += text_[pos_];
        ++pos_;
      }
      if (!done()) ++pos_;
      if (digits.size() % 2) digits += '0';
      for (size_t i = 0; i < digits.size(); i += 2) {
        value.str += static_cast<char>(std::strtol(digits.substr(i, 2).c_str(), nullptr, 16));
      }
    } else if (c == '(') {
      value.type = Value::STRING;
      value.str = literal();
    } else {
      const std::string word = regular();
      if (word.empty()) {
        ++pos_;
      } else if (word == "true" || word == "false") {
        value.type = Value::BOOLEAN;
        value.boolean = word == "true";
      } else {
        value.type = Value::NUMBER;
        value.number = std::strtod(word.c_str(), nullptr);
      }
    }
    return value;
  }

 private:
  std::string regular() {
    const size_t start = pos_;
    while (!done() && !is_space(text_[pos_]) &&
           std::string_view("/[]<>()%{}").find(text_[pos_]) == std::string_view::npos) {
      ++pos_;
    }
    return std::string(text_.substr(start, pos_ - start));
  }

  std::string literal() {
    std::string out;
    int open = 1;
    ++pos_;
    for (; !done(); ++pos_) {
      char c = text_[pos_];
      if (c == '\\' && pos_ + 1 < text_.size()) {
        c = text_[++pos_];
        if (c >= '0' && c <= '7') {
          int code = 0;
          size_t n = 0;
          while (n < 3 && pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '7') {
            code = code * 8 + (text_[pos_++] - '0');
            ++n;
          }
          --pos_;
          out += static_cast<char>(code);
          continue;
        }
        if (c == '\n') continue;
        const char* from = "nrtbf";
        const char* to = "\n\r\t\b\f";
        for (int i = 0; i < 5; ++i) {
          if (c == from[i]) {
            c = to[i];
            break;
          }
        }
        out += c;
        continue;
      }
      if (c == '(') ++open;
      if (c == ')' && --open == 0) {
        ++pos_;
        break;
      }
      out += c;
    }
    return out;
  }

  std::string_view text_;
  size_t pos_;
};

std::string full_name(const std::string& name, const char* const (*table)[2], size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (name == table[i][0]) return table[i][1];
  }
  return name;
}

}  // namespace

ImageXObject read_inline_image(
    const Pdf& pdf, std::string_view content, size_t& pos,
    const std::function<const Value*(const std::string&)>& color_space) {
  static const char* const kKeys[][2] = {
      {"W", "Width"},       {"H", "Height"}, {"BPC", "BitsPerComponent"}, {"CS", "ColorSpace"},
      {"F", "Filter"},      {"DP", "DecodeParms"}, {"D", "Decode"}, {"IM", "ImageMask"},
      {"I", "Interpolate"}};
  static const char* const kFilters[][2] = {
      {"AHx", "ASCIIHexDecode"}, {"A85", "ASCII85Decode"}, {"LZW", "LZWDecode"},
      {"Fl", "FlateDecode"},     {"RL", "RunLengthDecode"}, {"CCF", "CCITTFaxDecode"},
      {"DCT", "DCTDecode"}};
  static const char* const kSpaces[][2] = {
      {"G", "DeviceGray"}, {"RGB", "DeviceRGB"}, {"CMYK", "DeviceCMYK"}, {"I", "Indexed"}};

  Value stream;
  stream.type = Value::STREAM;
  Dictionary& dict = stream.stream.dict;
  InlineReader reader(content, pos);
  while (true) {
    reader.skip_space();
    if (reader.done()) break;
    if (reader.at("ID")) {
      reader.skip(2);
      if (reader.at("\r\n")) {
        reader.skip(2);
      } else if (!reader.done() && is_space(content[reader.pos()])) {
        reader.skip(1);
      }
      break;
    }
    const Value key = reader.read();
    if (key.type != Value::NAME) continue;
    dict[full_name(key.name, kKeys, 9)] = reader.read();
  }

  auto filter = dict.find("Filter");
  if (filter != dict.end()) {
    if (filter->second.type == Value::ARRAY && filter->second.array.empty()) {
      dict.erase(filter);
      filter = dict.end();
    } else if (filter->second.type == Value::ARRAY) {
      for (Value& one : filter->second.array) one.name = full_name(one.name, kFilters, 7);
    } else {
      filter->second.name = full_name(filter->second.name, kFilters, 7);
    }
  }
  auto space = dict.find("ColorSpace");
  if (space != dict.end()) {
    if (space->second.type == Value::NAME) {
      const std::string full = full_name(space->second.name, kSpaces, 4);
      const Value* found = full == space->second.name ? color_space(full) : nullptr;
      if (found) {
        const Value copy = *found;
        space->second = copy;
      } else {
        space->second.name = full;
      }
    } else if (space->second.type == Value::ARRAY) {
      for (Value& one : space->second.array) {
        if (one.type == Value::NAME) one.name = full_name(one.name, kSpaces, 4);
      }
    }
  }

  const bool filtered = dict.count("Filter") != 0;
  auto number = [&](const char* key, double otherwise) {
    const auto it = dict.find(key);
    return it != dict.end() && it->second.type == Value::NUMBER ? it->second.number : otherwise;
  };
  const double width = number("Width", 0), height = number("Height", 0);
  const auto stencil = dict.find("ImageMask");
  const bool is_stencil = stencil != dict.end() && stencil->second.boolean;
  if (is_stencil) {
    Value one;
    one.type = Value::NUMBER;
    one.number = 1;
    dict["BitsPerComponent"] = one;
  }

  // Without a filter the length is known, and may hold "EI" itself.
  const size_t start = reader.pos();
  size_t end = start;
  if (!filtered && width >= 1 && height >= 1 && width < 1e6 && height < 1e6) {
    size_t count = 1;
    space = dict.find("ColorSpace");
    if (!is_stencil && space != dict.end()) {
      const ColorSpace parsed = parse_color_space(pdf, space->second);
      count = static_cast<size_t>(std::max(color_component_count(&parsed), 1));
    }
    const double bits = width * static_cast<double>(count) * number("BitsPerComponent", 8);
    const double size = std::ceil(bits / 8) * height;
    if (size > 0 && size <= static_cast<double>(content.size() - start)) {
      end = start + static_cast<size_t>(size);
    }
  }
  size_t data_end = content.size();
  pos = content.size();
  for (size_t i = end; i + 1 < content.size(); ++i) {
    if (content[i] != 'E' || content[i + 1] != 'I') continue;
    if (i > start && i != end && !is_space(content[i - 1])) continue;
    if (i + 2 < content.size() && !is_space(content[i + 2])) continue;
    data_end = i;
    pos = i + 2;
    break;
  }
  if (width < 1 || height < 1) return ImageXObject();
  stream.stream.data.assign(content.begin() + static_cast<std::ptrdiff_t>(start),
                            content.begin() + static_cast<std::ptrdiff_t>(data_end));
  ImageXObject image = parse_image_xobject(pdf, stream);
  normalize_image(pdf, image);
  return image;
}

}  // namespace nanopdf
