// Draws small pages and looks at some pixels, with each backend there is.
#include "nanotest.hh"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "nanopdf.hh"
#ifdef NANOPDF_USE_LIGHTVG
#include "lightvg-backend.hh"
#endif
#ifdef NANOPDF_USE_THORVG
#include "thorvg-backend.hh"
#endif

namespace {

std::string stream(const std::string& dict, const std::string& data) {
  return "<<" + dict + "/Length " + std::to_string(data.size()) + ">>\nstream\n" + data +
         "\nendstream";
}

// A page of 100 x 100; @objects are numbered from 5.
std::string make_pdf(const std::string& resources, const std::string& content,
                     const std::vector<std::string>& objects) {
  std::vector<std::string> all = {
      "<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Kids[3 0 R]/Count 1>>",
      "<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 4 0 R/Resources<<" + resources +
          ">>>>",
      stream("", content)};
  all.insert(all.end(), objects.begin(), objects.end());
  std::string out = "%PDF-1.4\n", xref;
  for (size_t i = 0; i < all.size(); ++i) {
    char line[32];
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", out.size());
    xref += line;
    out += std::to_string(i + 1) + " 0 obj\n" + all[i] + "\nendobj\n";
  }
  const std::string size = std::to_string(all.size() + 1);
  const std::string at = std::to_string(out.size());
  return out + "xref\n0 " + size + "\n0000000000 65535 f \n" + xref + "trailer\n<</Size " + size +
         "/Root 1 0 R>>\nstartxref\n" + at + "\n%%EOF\n";
}

struct Drawn {
  std::string backend;
  uint32_t width = 0;
  std::vector<uint8_t> pixels;

  // The color at a point of the page, from its lower left corner.
  bool is(int x, int y, int r, int g, int b) const {
    const size_t at = 4 * (static_cast<size_t>(99 - y) * width + x);
    if (width != 100 || at + 3 > pixels.size()) return false;
    const bool same = std::abs(pixels[at] - r) < 12 && std::abs(pixels[at + 1] - g) < 12 &&
                      std::abs(pixels[at + 2] - b) < 12;
    if (!same) {
      std::printf("%s at %d,%d: %d %d %d\n", backend.c_str(), x, y, pixels[at], pixels[at + 1],
                  pixels[at + 2]);
    }
    return same;
  }
};

template <class Backend, class Options>
void draw_with(const char* name, const std::string& pdf, std::vector<Drawn>& out) {
  nanopdf::Pdf doc;
  REQUIRE(nanopdf::parse_from_memory(reinterpret_cast<const uint8_t*>(pdf.data()), pdf.size(),
                                     &doc));
  REQUIRE(doc.load_document_structure());
  REQUIRE_EQ(doc.catalog.pages.size(), size_t(1));
  Backend backend;
  REQUIRE(backend.initialize(100, 100));
  Options options;
  options.dpi = 72;
  auto result = backend.render_page(doc, doc.catalog.pages[0], options);
  Drawn drawn;
  drawn.backend = name;
  drawn.width = result.width;
  drawn.pixels.assign(result.pixels.begin(), result.pixels.end());
  out.push_back(std::move(drawn));
}

std::vector<Drawn> draw(const std::string& pdf) {
  std::vector<Drawn> out;
  (void)pdf;
#ifdef NANOPDF_USE_LIGHTVG
  draw_with<nanopdf::LightVGBackend, nanopdf::LightVGRenderOptions>("LightVG", pdf, out);
#endif
#ifdef NANOPDF_USE_THORVG
  draw_with<nanopdf::ThorVGBackend, nanopdf::ThorVGRenderOptions>("ThorVG", pdf, out);
#endif
  return out;
}

std::string image(const char* dict, const char* hex) {
  return stream(std::string("/Type/XObject/Subtype/Image/BitsPerComponent 8/ColorSpace/DeviceRGB"
                            "/Filter/ASCIIHexDecode") + dict, hex);
}

}  // namespace

TEST_SUITE("Page drawing") {

TEST_CASE("the images of one document do not show in the next") {
  for (int blue = 0; blue < 2; ++blue) {
    const std::string pdf =
        make_pdf("/XObject<</I 5 0 R>>", "q 100 0 0 100 0 0 cm /I Do Q",
                 {image("/Width 1/Height 1", blue ? "0000FF>" : "FF0000>")});
    for (const Drawn& d : draw(pdf)) CHECK(d.is(50, 50, blue ? 0 : 255, 0, blue ? 255 : 0));
  }
}

TEST_CASE("images turn with the page") {
  // Red on the left and green on the right, turned a quarter to the left.
  const std::string pdf = make_pdf("/XObject<</I 5 0 R>>", "q 0 80 -80 0 90 10 cm /I Do Q",
                                   {image("/Width 2/Height 1", "FF000000FF00>")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(50, 25, 255, 0, 0));
    CHECK(d.is(50, 75, 0, 255, 0));
    CHECK(d.is(50, 5, 255, 255, 255));
  }
}

TEST_CASE("a soft mask hides what it is dark over") {
  const std::string group = stream(
      "/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Group<</S/Transparency/CS/DeviceGray>>",
      "1 g 0 0 50 100 re f 0.5 g 50 0 25 100 re f");
  const std::string pdf =
      make_pdf("/ExtGState<</G 6 0 R/N<</SMask/None>>>>",
               "q /G gs 1 0 0 rg 0 50 100 50 re f Q 0 0 1 rg 0 0 100 40 re f",
               {group, "<</SMask<</S/Luminosity/G 5 0 R>>>>"});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 75, 255, 0, 0));
    CHECK(d.is(62, 75, 255, 128, 128));
    CHECK(d.is(90, 75, 255, 255, 255));
    CHECK(d.is(90, 20, 0, 0, 255));
  }
}

TEST_CASE("a shading by a function stays where it belongs") {
  // Red grows to the right and blue upwards, over [40 80] each way.
  const std::string pdf =
      make_pdf("/Shading<</S 5 0 R>>", "q 0 0 100 70 re W n 1 0 0 1 40 40 cm /S sh Q",
               {"<</ShadingType 1/ColorSpace/DeviceRGB/Matrix[40 0 0 40 0 0]/Function 6 0 R>>",
                stream("/FunctionType 4/Domain[0 1 0 1]/Range[0 1 0 1 0 1]",
                       "{ 0 3 1 roll exch 3 1 roll }")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(42, 42, 16, 0, 16));
    CHECK(d.is(78, 42, 245, 0, 16));
    CHECK(d.is(42, 66, 16, 0, 169));
    CHECK(d.is(60, 75, 255, 255, 255));  // Clipped
    CHECK(d.is(20, 20, 255, 255, 255));
  }
}

TEST_CASE("the alpha of a group applies to all in it") {
  const std::string group =
      stream("/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Group<</S/Transparency>>"
             "/Resources<</ExtGState<</O<</ca 1>>>>>>",
             "/O gs 0 0 1 rg 0 0 50 100 re f");
  const std::string pdf = make_pdf("/ExtGState<</H<</ca 0.5>>>>/XObject<</F 5 0 R>>",
                                   "/H gs /F Do", {group});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 50, 128, 128, 255));
    CHECK(d.is(75, 50, 255, 255, 255));
  }
}

}  // TEST_SUITE
