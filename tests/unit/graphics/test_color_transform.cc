// Color space transformation unit tests
#include <string>
#include "nanotest.hh"
#include "color-transform.hh"

#include <cmath>
#include <vector>

using namespace nanopdf::color;

namespace {
bool float_equal(float a, float b, float epsilon = 0.001f) {
  return std::fabs(a - b) < epsilon;
}
} // namespace

TEST_SUITE("ColorTransform") {

TEST_CASE("gray_to_rgb black") {
  RGB black = gray_to_rgb(0.0f);
  CHECK(float_equal(black.r, 0.0f));
  CHECK(float_equal(black.g, 0.0f));
  CHECK(float_equal(black.b, 0.0f));
}

TEST_CASE("gray_to_rgb white") {
  RGB white = gray_to_rgb(1.0f);
  CHECK(float_equal(white.r, 1.0f));
  CHECK(float_equal(white.g, 1.0f));
  CHECK(float_equal(white.b, 1.0f));
}

TEST_CASE("gray_to_rgb 50% gray") {
  RGB gray = gray_to_rgb(0.5f);
  CHECK(float_equal(gray.r, 0.5f));
  CHECK(float_equal(gray.g, 0.5f));
  CHECK(float_equal(gray.b, 0.5f));
}

TEST_CASE("cmyk_to_rgb gives the colors of printed ink") {
  auto is = [](const RGB& color, int r, int g, int b) {
    return std::abs(color.r * 255 - r) < 1 && std::abs(color.g * 255 - g) < 1 &&
           std::abs(color.b * 255 - b) < 1;
  };
  CHECK(is(cmyk_to_rgb(0, 0, 0, 0), 255, 255, 255));
  CHECK(is(cmyk_to_rgb(0, 0, 0, 1), 35, 31, 32));
  CHECK(is(cmyk_to_rgb(1, 1, 1, 1), 0, 0, 0));
  CHECK(is(cmyk_to_rgb(1, 0, 0, 0), 0, 173, 239));
  CHECK(is(cmyk_to_rgb(0, 1, 0, 0), 236, 0, 140));
  CHECK(is(cmyk_to_rgb(0, 0, 1, 0), 255, 242, 0));
  CHECK(is(cmyk_to_rgb(0, 0, 0, 0.5f), 145, 143, 144));
}

TEST_CASE("a CMYK profile is read by its table") {
  std::string icc(128, '\0');
  auto u32 = [](uint32_t v) {
    return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
  };
  icc.replace(12, 12, "prtrCMYKLab ");
  icc += u32(1) + "A2B0" + u32(144);
  std::string table = "mft1" + u32(0) + std::string{4, 3, 2, 0} + std::string(36, '\0');
  auto straight = [&] { for (int i = 0; i < 256; ++i) table += char(i); };
  for (int i = 0; i < 4; ++i) straight();
  // Lightness by the inks, the first of which varies slowest: C 50, K 20.
  for (int node = 0; node < 16; ++node) {
    const int l = node == 0 ? 255 : node == 8 ? 128 : node == 1 ? 51 : 0;
    table += std::string{char(l), char(128), char(128)};
  }
  for (int i = 0; i < 3; ++i) straight();
  icc += u32(static_cast<uint32_t>(table.size())) + table;
  icc.replace(0, 4, u32(static_cast<uint32_t>(icc.size())));

  auto read = [](const std::string& data) {
    return parse_icc_profile(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  };
  const IccProfileInfo profile = read(icc);
  REQUIRE(profile.has_clut);
  auto gray = [&](float c, float k) {
    const float ink[4] = {c, 0, 0, k};
    const RGB color = iccbased_to_rgb(ink, 4, profile);
    CHECK(std::abs(color.r - color.g) < 0.01f);
    CHECK(std::abs(color.b - color.g) < 0.01f);
    return color.g * 255;
  };
  CHECK(std::abs(gray(0, 0) - 255) < 1);
  CHECK(std::abs(gray(1, 0) - 119) < 2);
  CHECK(std::abs(gray(0, 1) - 48) < 2);

  // Cut off anywhere, or with offsets that wrap around.
  for (size_t n = 0; n < icc.size(); n += 7) {
    std::string cut = icc.substr(0, n);
    if (n >= 4) cut.replace(0, 4, u32(0));
    CHECK(!read(cut).has_clut);
  }
  icc.replace(136, 8, u32(0xffffff00u) + u32(0x100u + 144u));
  CHECK(!read(icc).has_clut);
}

TEST_CASE("lab_to_xyz D65 white") {
  Lab white_lab(100.0f, 0.0f, 0.0f);
  std::vector<double> white_point;
  XYZ white_xyz = lab_to_xyz(white_lab, white_point);
  CHECK(float_equal(white_xyz.x, 0.9505f, 0.01f));
  CHECK(float_equal(white_xyz.y, 1.0f, 0.01f));
  CHECK(float_equal(white_xyz.z, 1.0889f, 0.01f));
}

TEST_CASE("xyz_to_rgb D65 white") {
  XYZ white_xyz(0.9505f, 1.0f, 1.0889f);
  RGB white_rgb = xyz_to_rgb(white_xyz);
  CHECK(float_equal(white_rgb.r, 1.0f, 0.01f));
  CHECK(float_equal(white_rgb.g, 1.0f, 0.01f));
  CHECK(float_equal(white_rgb.b, 1.0f, 0.01f));
}

TEST_CASE("lab_to_rgb white") {
  Lab white_lab(100.0f, 0.0f, 0.0f);
  std::vector<double> white_point;
  RGB white_rgb = lab_to_rgb(white_lab, white_point);
  CHECK(float_equal(white_rgb.r, 1.0f, 0.01f));
  CHECK(float_equal(white_rgb.g, 1.0f, 0.01f));
  CHECK(float_equal(white_rgb.b, 1.0f, 0.01f));
}

TEST_CASE("lab_to_rgb black") {
  Lab black_lab(0.0f, 0.0f, 0.0f);
  std::vector<double> white_point;
  RGB black_rgb = lab_to_rgb(black_lab, white_point);
  CHECK(float_equal(black_rgb.r, 0.0f, 0.01f));
  CHECK(float_equal(black_rgb.g, 0.0f, 0.01f));
  CHECK(float_equal(black_rgb.b, 0.0f, 0.01f));
}

TEST_CASE("ICC profile header parsing") {
  uint8_t header[128] = {0};
  header[0] = 0x00; header[1] = 0x00; header[2] = 0x00; header[3] = 0x80;
  header[16] = 0x52; header[17] = 0x47; header[18] = 0x42; header[19] = 0x20;

  IccProfileInfo info = parse_icc_profile_header(header, sizeof(header));
  REQUIRE(info.valid);
  CHECK_EQ(info.profile_size, uint32_t(128));
  CHECK_EQ(info.color_space, uint32_t(0x52474220));
  CHECK_EQ(info.num_components, 3);
}

TEST_CASE("ICC parametric curve avoids NaN for negative pow base") {
  IccParametricCurve curve;
  curve.type = 3;
  curve.g = 2.2f;
  curve.a = -2.0f;
  curve.b = 0.1f;
  curve.c = 0.5f;
  curve.d = 0.0f;

  float value = curve.apply(1.0f);
  CHECK(std::isfinite(value));
  CHECK_EQ(value, 0.0f);
}

TEST_CASE("ICC parametric type 4 falls back when pow base is negative") {
  IccParametricCurve curve;
  curve.type = 4;
  curve.g = 2.4f;
  curve.a = -1.5f;
  curve.b = 0.1f;
  curve.c = 0.25f;
  curve.d = 0.0f;
  curve.e = 0.2f;
  curve.f = 0.1f;

  float value = curve.apply(1.0f);
  CHECK(std::isfinite(value));
  CHECK_EQ(value, 0.2f);
}

} // TEST_SUITE
