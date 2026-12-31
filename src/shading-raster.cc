// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "shading-raster.hh"

#include <algorithm>
#include <array>
#include <cmath>

#include "color-values.hh"
#include "pdf-function.hh"

namespace nanopdf {

namespace {

constexpr int kMaxComponents = 32;
constexpr size_t kMaxVertices = 1000000;

uint32_t pack(const color::RGB& rgb) {
  auto level = [](float v) -> uint32_t {
    return v > 0.0f ? static_cast<uint32_t>(std::min(v, 1.0f) * 255.0f + 0.5f) : 0;
  };
  return 0xFF000000u | level(rgb.r) << 16 | level(rgb.g) << 8 | level(rgb.b);
}

struct Target {
  int width, height;
  int x0, y0, x1, y1;  // Of the window
  std::vector<uint32_t>& pixels;
};

bool rasterize_function(const Pdf& pdf, const Shading& shading, const double to_pixels[6],
                        const Target& target) {
  double m[6] = {1, 0, 0, 1, 0, 0};
  if (shading.matrix.size() >= 6) std::copy_n(shading.matrix.begin(), 6, m);
  const double* p = to_pixels;
  const double a = m[0] * p[0] + m[1] * p[2], b = m[0] * p[1] + m[1] * p[3];
  const double c = m[2] * p[0] + m[3] * p[2], d = m[2] * p[1] + m[3] * p[3];
  const double e = m[4] * p[0] + m[5] * p[2] + p[4], f = m[4] * p[1] + m[5] * p[3] + p[5];
  const double det = a * d - b * c;
  if (!(std::abs(det) > 1e-12)) return false;
  double domain[4] = {0, 1, 0, 1};
  if (shading.domain.size() >= 4) std::copy_n(shading.domain.begin(), 4, domain);

  const Value function = prepare_function(pdf, shading.function);
  std::vector<double> inputs(2), outputs;
  for (int py = target.y0; py < target.y1; ++py) {
    for (int px = target.x0; px < target.x1; ++px) {
      const double x = px + 0.5 - e, y = py + 0.5 - f;
      inputs[0] = (d * x - c * y) / det;
      inputs[1] = (a * y - b * x) / det;
      if (inputs[0] < domain[0] || inputs[0] > domain[1] || inputs[1] < domain[2] ||
          inputs[1] > domain[3]) {
        continue;
      }
      outputs.clear();
      if (!pdfunc::evaluate(pdf, function, inputs, outputs)) return false;
      target.pixels[static_cast<size_t>(py) * target.width + px] =
          pack(color_to_rgb(pdf, shading.color_space.get(), outputs));
    }
  }
  return true;
}

// Axial (type 2) and radial (type 3), exact at the ends: nothing is painted
// beyond an end that is not extended.
bool rasterize_gradient(const Pdf& pdf, const Shading& shading, const double to_pixels[6],
                        const Target& target) {
  const double* p = to_pixels;
  const double det = p[0] * p[3] - p[1] * p[2];
  if (!(std::abs(det) > 1e-12)) return false;
  const bool radial = shading.type == ShadingType::Radial;
  const auto& c = shading.coords;
  if (c.size() < (radial ? 6u : 4u)) return false;
  double domain[2] = {0, 1};
  if (shading.domain.size() >= 2) std::copy_n(shading.domain.begin(), 2, domain);
  const bool before = shading.extend.size() > 0 && shading.extend[0];
  const bool after = shading.extend.size() > 1 && shading.extend[1];

  constexpr int kSteps = 1024;
  std::vector<uint32_t> ramp(kSteps + 1);
  const Value function = prepare_function(pdf, shading.function);
  std::vector<double> input(1), color;
  for (int i = 0; i <= kSteps; ++i) {
    input[0] = domain[0] + (domain[1] - domain[0]) * i / kSteps;
    color.clear();
    if (!pdfunc::evaluate(pdf, function, input, color)) return false;
    ramp[i] = pack(color_to_rgb(pdf, shading.color_space.get(), color));
  }

  const double x0 = c[0], y0 = c[1], r0 = radial ? c[2] : 0.0;
  const double dx = (radial ? c[3] : c[2]) - x0, dy = (radial ? c[4] : c[3]) - y0;
  const double dr = radial ? c[5] - r0 : 0.0;
  const double qa = dx * dx + dy * dy - dr * dr;
  const bool boxed = shading.bbox.size() >= 4;
  for (int py = target.y0; py < target.y1; ++py) {
    for (int px = target.x0; px < target.x1; ++px) {
      const double ux = px + 0.5 - p[4], uy = py + 0.5 - p[5];
      const double x = (p[3] * ux - p[2] * uy) / det, y = (p[0] * uy - p[1] * ux) / det;
      if (boxed && (x < shading.bbox[0] || x > shading.bbox[2] || y < shading.bbox[1] ||
                    y > shading.bbox[3])) {
        continue;
      }
      double s = 0;
      bool found = false;
      auto consider = [&](double t) {
        if (found || !std::isfinite(t) || (t < 0 && !before) || (t > 1 && !after)) return;
        if (radial && r0 + t * dr < 0) return;
        s = t, found = true;
      };
      const double wx = x - x0, wy = y - y0;
      if (!radial) {
        if (!(qa > 0)) return true;
        consider((wx * dx + wy * dy) / qa);
      } else {
        // The circles through the point; of two the later one is on top.
        const double qb = wx * dx + wy * dy + r0 * dr, qc = wx * wx + wy * wy - r0 * r0;
        if (std::abs(qa) < 1e-9) {
          if (std::abs(qb) > 1e-12) consider(qc / (2 * qb));
        } else {
          const double root = qb * qb - qa * qc;
          if (root >= 0) {
            const double one = (qb + std::sqrt(root)) / qa, two = (qb - std::sqrt(root)) / qa;
            consider(std::max(one, two));
            consider(std::min(one, two));
          }
        }
      }
      if (!found) continue;
      target.pixels[static_cast<size_t>(py) * target.width + px] =
          ramp[static_cast<int>(std::clamp(s, 0.0, 1.0) * kSteps + 0.5)];
    }
  }
  return true;
}

struct Vertex {
  double x = 0, y = 0;
  // The color, or with a function its input in the first.
  std::array<double, 3> color = {0, 0, 0};
};

// p[i][j] is p_ij of the specification; the colors are those of c00, c03, c33, c30.
struct Patch {
  double x[4][4] = {}, y[4][4] = {};
  std::array<double, 3> color[4] = {};
};

class MeshPainter {
 public:
  MeshPainter(const Pdf& pdf, const Shading& shading, const double to_pixels[6],
              const Target& target)
      : pdf_(pdf), shading_(shading), to_pixels_(to_pixels), target_(target) {}

  bool paint();

 private:
  bool read(int bits, uint32_t& out) {
    if (bit_ + static_cast<size_t>(bits) > data_.size() * 8) return false;
    uint64_t v = 0;
    for (int i = 0; i < bits; ++i, ++bit_) v = v << 1 | (data_[bit_ >> 3] >> (7 - (bit_ & 7)) & 1);
    out = static_cast<uint32_t>(v);
    return true;
  }
  void align() { bit_ = (bit_ + 7) & ~static_cast<size_t>(7); }
  bool read_point(double& x, double& y);
  bool read_color(std::array<double, 3>& color);
  uint32_t pixel(const double color[3]) const;
  void triangle(const Vertex& a, const Vertex& b, const Vertex& c);
  void patch(Patch& p);
  void free_form();
  void lattice();
  void patches(bool tensor);

  const Pdf& pdf_;
  const Shading& shading_;
  const double* to_pixels_;
  Target target_;
  std::vector<uint8_t> data_;
  size_t bit_ = 0;
  int coordinate_bits_ = 0, component_bits_ = 0, flag_bits_ = 0, per_row_ = 0;
  int components_ = 0;
  std::vector<double> decode_;
  std::vector<uint32_t> ramp_;  // Of the function, over its range in decode_
  double left_ = 0;             // Damaged meshes can cover the page thousands of times.
};

bool MeshPainter::read_point(double& x, double& y) {
  uint32_t rx, ry;
  if (!read(coordinate_bits_, rx) || !read(coordinate_bits_, ry)) return false;
  const double most = std::pow(2.0, coordinate_bits_) - 1.0;
  const double ux = decode_[0] + rx * (decode_[1] - decode_[0]) / most;
  const double uy = decode_[2] + ry * (decode_[3] - decode_[2]) / most;
  x = to_pixels_[0] * ux + to_pixels_[2] * uy + to_pixels_[4];
  y = to_pixels_[1] * ux + to_pixels_[3] * uy + to_pixels_[5];
  return true;
}

bool MeshPainter::read_color(std::array<double, 3>& color) {
  const double most = std::pow(2.0, component_bits_) - 1.0;
  std::vector<double> values(static_cast<size_t>(components_));
  for (int i = 0; i < components_; ++i) {
    uint32_t raw;
    if (!read(component_bits_, raw)) return false;
    const double low = decode_[4 + 2 * i], high = decode_[5 + 2 * i];
    // For the ramp only how far it is matters.
    values[i] = ramp_.empty() ? low + raw * (high - low) / most : raw / most;
  }
  if (!ramp_.empty()) {
    color = {values[0], 0, 0};
  } else {
    const color::RGB rgb = color_to_rgb(pdf_, shading_.color_space.get(), values);
    color = {rgb.r, rgb.g, rgb.b};
  }
  return true;
}

uint32_t MeshPainter::pixel(const double color[3]) const {
  if (ramp_.empty()) {
    return pack(color::RGB(static_cast<float>(color[0]), static_cast<float>(color[1]),
                           static_cast<float>(color[2])));
  }
  const double t = std::clamp(color[0], 0.0, 1.0);
  return ramp_[static_cast<size_t>(t * (ramp_.size() - 1) + 0.5)];
}

void MeshPainter::triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
  left_ -= 1;
  const double area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
  if (!(std::abs(area) > 1e-12)) return;
  const double min_x = std::min({a.x, b.x, c.x}), max_x = std::max({a.x, b.x, c.x});
  const double min_y = std::min({a.y, b.y, c.y}), max_y = std::max({a.y, b.y, c.y});
  if (!(max_x > target_.x0 && min_x < target_.x1 && max_y > target_.y0 && min_y < target_.y1)) {
    return;
  }
  const int x0 = static_cast<int>(std::floor(std::max<double>(min_x, target_.x0)));
  const int x1 = static_cast<int>(std::ceil(std::min<double>(max_x, target_.x1)));
  const int y0 = static_cast<int>(std::floor(std::max<double>(min_y, target_.y0)));
  const int y1 = static_cast<int>(std::ceil(std::min<double>(max_y, target_.y1)));
  left_ -= static_cast<double>(x1 - x0) * (y1 - y0);
  if (left_ < 0) return;
  constexpr double kEdge = -1e-9;  // No gaps between neighbors
  for (int py = y0; py < y1; ++py) {
    const double y = py + 0.5;
    for (int px = x0; px < x1; ++px) {
      const double x = px + 0.5;
      const double wa = ((b.x - x) * (c.y - y) - (c.x - x) * (b.y - y)) / area;
      const double wb = ((c.x - x) * (a.y - y) - (a.x - x) * (c.y - y)) / area;
      const double wc = 1.0 - wa - wb;
      if (wa < kEdge || wb < kEdge || wc < kEdge) continue;
      double color[3];
      for (int i = 0; i < 3; ++i) color[i] = wa * a.color[i] + wb * b.color[i] + wc * c.color[i];
      target_.pixels[static_cast<size_t>(py) * target_.width + px] = pixel(color);
    }
  }
}

void MeshPainter::patch(Patch& p) {
  double min_x = p.x[0][0], max_x = min_x, min_y = p.y[0][0], max_y = min_y;
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      min_x = std::min(min_x, p.x[i][j]), max_x = std::max(max_x, p.x[i][j]);
      min_y = std::min(min_y, p.y[i][j]), max_y = std::max(max_y, p.y[i][j]);
    }
  }
  // Cells of a few pixels
  const double cells = std::ceil(std::max(max_x - min_x, max_y - min_y) / 3.0);
  const int n = !(cells >= 2.0) ? 2 : cells > 64.0 ? 64 : static_cast<int>(cells);
  auto weights = [](double t) {
    const double s = 1.0 - t;
    return std::array<double, 4>{s * s * s, 3 * t * s * s, 3 * t * t * s, t * t * t};
  };
  std::vector<Vertex> before, row(static_cast<size_t>(n) + 1);
  for (int iu = 0; iu <= n; ++iu) {
    const double u = static_cast<double>(iu) / n;
    const auto wu = weights(u);
    for (int iv = 0; iv <= n; ++iv) {
      const double v = static_cast<double>(iv) / n;
      const auto wv = weights(v);
      Vertex vertex;
      for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
          vertex.x += wu[i] * wv[j] * p.x[i][j];
          vertex.y += wu[i] * wv[j] * p.y[i][j];
        }
      }
      for (int k = 0; k < 3; ++k) {
        vertex.color[k] = (1 - u) * ((1 - v) * p.color[0][k] + v * p.color[1][k]) +
                          u * (v * p.color[2][k] + (1 - v) * p.color[3][k]);
      }
      row[iv] = vertex;
    }
    for (int iv = 0; iu > 0 && iv < n; ++iv) {
      triangle(before[iv], row[iv], row[iv + 1]);
      triangle(before[iv], row[iv + 1], before[iv + 1]);
    }
    before = row;
  }
}

void MeshPainter::free_form() {
  Vertex t[3];
  int have = 0;
  for (size_t count = 0; count < kMaxVertices && left_ > 0; ++count) {
    uint32_t flag;
    Vertex v;
    if (!read(flag_bits_, flag) || !read_point(v.x, v.y) || !read_color(v.color)) return;
    align();
    flag &= 3;
    if (have < 3 || flag == 0) {  // The flags of the 2nd and 3rd do not matter.
      if (have == 3) have = 0;
      t[have++] = v;
      if (have < 3) continue;
    } else {
      if (flag == 3) return;
      if (flag == 1) t[0] = t[1];
      t[1] = t[2];
      t[2] = v;
    }
    triangle(t[0], t[1], t[2]);
  }
}

void MeshPainter::lattice() {
  std::vector<Vertex> before, row(static_cast<size_t>(per_row_));
  for (size_t count = 0; count < kMaxVertices && left_ > 0; count += row.size()) {
    for (Vertex& v : row) {
      if (!read_point(v.x, v.y) || !read_color(v.color)) return;
      align();
    }
    for (size_t i = 0; !before.empty() && i + 1 < row.size(); ++i) {
      triangle(before[i], before[i + 1], row[i]);
      triangle(before[i + 1], row[i + 1], row[i]);
    }
    before = row;
  }
}

void MeshPainter::patches(bool tensor) {
  static const int kOrder[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 3}, {2, 3},
                                    {3, 3}, {3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 0},
                                    {1, 1}, {1, 2}, {2, 2}, {2, 1}};
  // The edge of the patch before that the new one starts with, by the flag.
  static const int kEdge[3][4][2] = {{{0, 3}, {1, 3}, {2, 3}, {3, 3}},
                                     {{3, 3}, {3, 2}, {3, 1}, {3, 0}},
                                     {{3, 0}, {2, 0}, {1, 0}, {0, 0}}};
  Patch before;
  for (size_t count = 0; count < kMaxVertices / 16 && left_ > 0; ++count) {
    uint32_t flag;
    if (!read(flag_bits_, flag)) return;
    flag &= 3;
    Patch p;
    if (flag != 0) {
      if (count == 0) return;
      for (int k = 0; k < 4; ++k) {
        const int* from = kEdge[flag - 1][k];
        p.x[0][k] = before.x[from[0]][from[1]];
        p.y[0][k] = before.y[from[0]][from[1]];
      }
      p.color[0] = before.color[flag];
      p.color[1] = before.color[(flag + 1) % 4];
    }
    for (int k = flag ? 4 : 0; k < (tensor ? 16 : 12); ++k) {
      if (!read_point(p.x[kOrder[k][0]][kOrder[k][1]], p.y[kOrder[k][0]][kOrder[k][1]])) return;
    }
    for (int k = flag ? 2 : 0; k < 4; ++k) {
      if (!read_color(p.color[k])) return;
    }
    align();
    if (!tensor) {
      // Where the inner points of a Coons patch are
      for (auto* q : {p.x, p.y}) {
        q[1][1] = (-4 * q[0][0] + 6 * (q[0][1] + q[1][0]) - 2 * (q[0][3] + q[3][0]) +
                   3 * (q[3][1] + q[1][3]) - q[3][3]) / 9.0;
        q[1][2] = (-4 * q[0][3] + 6 * (q[0][2] + q[1][3]) - 2 * (q[0][0] + q[3][3]) +
                   3 * (q[3][2] + q[1][0]) - q[3][0]) / 9.0;
        q[2][1] = (-4 * q[3][0] + 6 * (q[3][1] + q[2][0]) - 2 * (q[3][3] + q[0][0]) +
                   3 * (q[0][1] + q[2][3]) - q[0][3]) / 9.0;
        q[2][2] = (-4 * q[3][3] + 6 * (q[3][2] + q[2][3]) - 2 * (q[3][0] + q[0][3]) +
                   3 * (q[0][2] + q[2][0]) - q[0][0]) / 9.0;
      }
    }
    patch(p);
    before = p;
  }
}

bool MeshPainter::paint() {
  if (shading_.stream.type != Value::STREAM) return false;
  const Dictionary& dict = shading_.stream.stream.dict;
  auto entry = [&](const char* name) -> Value {
    const auto it = dict.find(name);
    if (it == dict.end()) return Value();
    if (it->second.type != Value::REFERENCE) return it->second;
    auto resolved = resolve_reference(pdf_, it->second.ref_object_number,
                                      it->second.ref_generation_number);
    return resolved.success ? resolved.value : Value();
  };
  auto number = [&](const char* name) {
    const Value v = entry(name);
    return v.type == Value::NUMBER && v.number >= 0 && v.number < 1e6 ? static_cast<int>(v.number)
                                                                       : 0;
  };
  coordinate_bits_ = number("BitsPerCoordinate");
  component_bits_ = number("BitsPerComponent");
  flag_bits_ = number("BitsPerFlag");
  per_row_ = number("VerticesPerRow");
  const bool lattice_form = shading_.type == ShadingType::LatticeFormTriangleMesh;
  if (coordinate_bits_ < 1 || coordinate_bits_ > 32 || component_bits_ < 1 ||
      component_bits_ > 16 ||
      (lattice_form ? per_row_ < 2 : flag_bits_ < 2 || flag_bits_ > 8)) {
    return false;
  }

  const Value given = entry("Function");
  const bool by_function = given.type != Value::UNDEFINED && given.type != Value::NULL_OBJ;
  components_ = by_function ? 1 : color_component_count(shading_.color_space.get());
  if (components_ < 1 || components_ > kMaxComponents) return false;
  const Value ranges = entry("Decode");
  if (ranges.type != Value::ARRAY || ranges.array.size() < 4 + 2 * static_cast<size_t>(components_)) {
    return false;
  }
  for (const Value& v : ranges.array) {
    decode_.push_back(v.type == Value::NUMBER ? v.number : 0.0);
  }
  if (by_function) {
    const Value function = prepare_function(pdf_, given);
    constexpr int kSteps = 1024;
    for (int i = 0; i < kSteps; ++i) {
      std::vector<double> out;
      const double t = decode_[4] + (decode_[5] - decode_[4]) * i / (kSteps - 1);
      if (!pdfunc::evaluate(pdf_, function, {t}, out)) return false;
      ramp_.push_back(pack(color_to_rgb(pdf_, shading_.color_space.get(), out)));
    }
  }

  auto decoded = decode_stream(pdf_, shading_.stream);
  if (!decoded.success) return false;
  data_ = std::move(decoded.data);
  left_ = 5e6 + 20.0 * target_.width * target_.height;
  if (lattice_form) {
    lattice();
  } else if (shading_.type == ShadingType::FreeFormTriangleMesh) {
    free_form();
  } else {
    patches(shading_.type == ShadingType::TensorProductPatchMesh);
  }
  return true;
}

}  // namespace

bool rasterize_shading(const Pdf& pdf, const Shading& shading, const double to_pixels[6],
                       int width, int height, const float window[4],
                       std::vector<uint32_t>& pixels) {
  if (width <= 0 || height <= 0) return false;
  pixels.assign(static_cast<size_t>(width) * height, 0);
  auto bound = [](float v, int most) {
    return v > 0.0f ? static_cast<int>(std::min(v, static_cast<float>(most))) : 0;
  };
  const Target target = {width,
                         height,
                         bound(std::floor(window[0]), width),
                         bound(std::floor(window[1]), height),
                         bound(std::ceil(window[2]), width),
                         bound(std::ceil(window[3]), height),
                         pixels};
  if (shading.type == ShadingType::FunctionBased) {
    return rasterize_function(pdf, shading, to_pixels, target);
  }
  if (shading.type == ShadingType::Axial || shading.type == ShadingType::Radial) {
    return rasterize_gradient(pdf, shading, to_pixels, target);
  }
  return MeshPainter(pdf, shading, to_pixels, target).paint();
}

bool tile_pattern(const PatternCell& cell, const double to_pixels[6], int width, int height,
                  std::vector<uint32_t>& pixels) {
  const double* p = to_pixels;
  const double det = p[0] * p[3] - p[1] * p[2];
  if (width <= 0 || height <= 0 || cell.width <= 0 || cell.height <= 0 || !(cell.scale > 0) ||
      !(std::abs(det) > 1e-12)) {
    return false;
  }
  const double* box = cell.bbox;
  const double step_x = cell.x_step != 0 ? std::abs(cell.x_step) : box[2] - box[0];
  const double step_y = cell.y_step != 0 ? std::abs(cell.y_step) : box[3] - box[1];
  if (!(step_x > 0) || !(step_y > 0)) return false;
  pixels.assign(static_cast<size_t>(width) * height, 0);

  // Bilinear, premultiplied, the edges repeated.
  auto sample = [&](double u, double v, float out[4]) {
    u -= 0.5, v -= 0.5;
    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
    const float fu = static_cast<float>(u - iu), fv = static_cast<float>(v - iv);
    for (int k = 0; k < 4; ++k) out[k] = 0.0f;
    for (int n = 0; n < 4; ++n) {
      const float weight = (n & 1 ? fu : 1.0f - fu) * (n & 2 ? fv : 1.0f - fv);
      if (weight <= 0.0f) continue;
      const int cx = std::clamp(iu + (n & 1), 0, cell.width - 1);
      const int cy = std::clamp(iv + (n >> 1), 0, cell.height - 1);
      const uint32_t from = cell.pixels[static_cast<size_t>(cy) * cell.width + cx];
      for (int k = 0; k < 4; ++k) out[k] += weight * static_cast<float>(from >> (8 * k) & 0xFF);
    }
  };

  // Cells that overlap are painted one after the other.
  constexpr double kMostOver = 8;
  for (int py = 0; py < height; ++py) {
    for (int px = 0; px < width; ++px) {
      const double ux = px + 0.5 - p[4], uy = py + 0.5 - p[5];
      const double x = (p[3] * ux - p[2] * uy) / det, y = (p[0] * uy - p[1] * ux) / det;
      const double last_i = std::floor((x - box[0]) / step_x);
      const double last_j = std::floor((y - box[1]) / step_y);
      const double first_i =
          std::max(std::floor((x - box[2]) / step_x) + 1, last_i - kMostOver);
      const double first_j =
          std::max(std::floor((y - box[3]) / step_y) + 1, last_j - kMostOver);
      float sum[4] = {0, 0, 0, 0};
      for (double j = first_j; j <= last_j; ++j) {
        for (double i = first_i; i <= last_i; ++i) {
          float over[4];
          sample((x - i * step_x - box[0]) * cell.scale, (box[3] - (y - j * step_y)) * cell.scale,
                 over);
          const float left = 1.0f - over[3] / 255.0f;
          for (int k = 0; k < 4; ++k) sum[k] = over[k] + sum[k] * left;
        }
      }
      uint32_t packed = 0;
      for (int k = 0; k < 4; ++k) {
        packed |= static_cast<uint32_t>(std::min(sum[k], 255.0f) + 0.5f) << (8 * k);
      }
      pixels[static_cast<size_t>(py) * width + px] = packed;
    }
  }
  return true;
}

}  // namespace nanopdf
