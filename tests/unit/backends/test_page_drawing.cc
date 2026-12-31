// Draws small pages and looks at some pixels, with each backend there is.
#include "nanotest.hh"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "nanopdf.hh"
#include "pdf-writer.hh"
#ifdef NANOPDF_USE_LIGHTVG
#include "lightvg-backend.hh"
#endif
#ifdef NANOPDF_USE_THORVG
#include "thorvg-backend.hh"
#endif
#ifdef NANOPDF_USE_BLEND2D
#include "blend2d-backend.hh"
#endif

namespace {

std::string stream(const std::string& dict, const std::string& data) {
  return "<<" + dict + "/Length " + std::to_string(data.size()) + ">>\nstream\n" + data +
         "\nendstream";
}

// A page of 100 x 100; @objects are numbered from 5. @page and @catalog go into
// those dictionaries.
std::string make_pdf(const std::string& resources, const std::string& content,
                     const std::vector<std::string>& objects, const std::string& page = "",
                     const std::string& catalog = "") {
  std::vector<std::string> all = {
      "<</Type/Catalog/Pages 2 0 R" + catalog + ">>", "<</Type/Pages/Kids[3 0 R]/Count 1>>",
      std::string("<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]") +
          (page.find("/Contents") == std::string::npos ? "/Contents 4 0 R" : "") + page +
          "/Resources<<" + resources + ">>>>",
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
#ifdef NANOPDF_USE_BLEND2D
  draw_with<nanopdf::Blend2DBackend, nanopdf::Blend2DRenderOptions>("Blend2D", pdf, out);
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

TEST_CASE("dashes without length are dots") {
  const std::string pdf = make_pdf("", "1 J 20 w [0 40] 0 d 1 0 0 RG 10 50 m 95 50 l S", {});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(10, 50, 255, 0, 0));
    CHECK(d.is(50, 50, 255, 0, 0));
    CHECK(d.is(50, 57, 255, 0, 0));
    CHECK(d.is(30, 50, 255, 255, 255));
  }
}

TEST_CASE("lines and dashes begin where the pattern says") {
  // The phase of 45 is in the second round of [30], which starts with a gap; and
  // without length, only round caps show.
  const std::string pdf = make_pdf(
      "", "10 w [30] 45 d 0 0 1 RG 0 80 m 100 80 l S [] 0 d 2 J 50 30 m 50 30 l S", {});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(7, 80, 255, 255, 255));
    CHECK(d.is(30, 80, 0, 0, 255));
    CHECK(d.is(60, 80, 255, 255, 255));
    CHECK(d.is(50, 30, 255, 255, 255));
  }
}

TEST_CASE("blend modes and clips by a path") {
  const std::string pdf =
      make_pdf("/ExtGState<</M<</BM/Multiply>>/L<</BM/Luminosity>>>>",
               "1 1 0 rg 0 0 100 100 re f q 0 0 m 100 0 l 0 100 l h W n "
               "/M gs 0 1 1 rg 0 0 100 100 re f Q q /L gs 0 g 60 60 30 30 re f Q", {});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(20, 20, 0, 255, 0));
    CHECK(d.is(70, 50, 255, 255, 0));
    CHECK(d.is(75, 75, 0, 0, 0));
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

TEST_CASE("the cells of a pattern lie on its own grid") {
  // Every 20: red at 0 to 10 across and up, whatever is filled with it.
  const std::string cell = "/PatternType 1/TilingType 1/BBox[0 0 10 10]/XStep 20/YStep 20/Resources<<>>";
  const std::string pdf = make_pdf(
      "/Pattern<</P 5 0 R/U 6 0 R>>/ColorSpace<</C[/Pattern/DeviceRGB]>>",
      "/Pattern cs /P scn 5 5 40 90 re f /C cs 0 0 1 /U scn 50 0 30 100 re f "
      "/Pattern CS /P SCN 10 w 90 0 m 90 100 l S",
      {stream(cell + "/PaintType 1", "1 0 0 rg 0 0 10 10 re f"),
       stream(cell + "/PaintType 2/Matrix[1 0 0 1 10 0]", "0 0 10 10 re f")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(7, 7, 255, 0, 0));
    CHECK(d.is(2, 7, 255, 255, 255));  // Beside the rectangle
    CHECK(d.is(15, 25, 255, 255, 255));
    CHECK(d.is(25, 45, 255, 0, 0));
    CHECK(d.is(55, 5, 0, 0, 255));
    CHECK(d.is(65, 5, 255, 255, 255));
    CHECK(d.is(87, 5, 255, 0, 0));
    CHECK(d.is(87, 15, 255, 255, 255));
    CHECK(d.is(97, 5, 255, 255, 255));
  }
}

TEST_CASE("gradients end where they are not extended") {
  const std::string function = "/Function<</FunctionType 2/Domain[0 1]/N 1/C0[1 0 0]/C1[0 0 1]>>";
  const std::string pdf = make_pdf(
      "/Shading<</A<</ShadingType 2/ColorSpace/DeviceRGB/Coords[20 0 80 0]" + function +
          "/Extend[false true]>>/R<</ShadingType 3/ColorSpace/DeviceRGB/Coords[50 25 10 50 25 20]" +
          function + ">>>>",
      "q 0 50 100 50 re W n /A sh Q q 0 0 100 50 re W n /R sh Q", {});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(10, 75, 255, 255, 255));
    CHECK(d.is(50, 75, 128, 0, 128));
    CHECK(d.is(90, 75, 0, 0, 255));
    CHECK(d.is(50, 25, 255, 255, 255));
    CHECK(d.is(65, 25, 115, 0, 140));  // 15.5 from the center
    CHECK(d.is(75, 25, 255, 255, 255));
  }
}

TEST_CASE("a mesh is painted") {
  // One triangle, 8 bits each: flag, x, y, red, green, blue.
  const std::string pdf = make_pdf(
      "/Shading<</M 5 0 R>>", "/M sh",
      {stream("/ShadingType 4/ColorSpace/DeviceRGB/BitsPerCoordinate 8/BitsPerComponent 8"
              "/BitsPerFlag 8/Decode[0 100 0 100 0 1 0 1 0 1]/Filter/ASCIIHexDecode",
              "00000000FF00 00FF0000FF00 0000FF00FF00>")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(20, 20, 0, 255, 0));
    CHECK(d.is(80, 80, 255, 255, 255));
  }
}

TEST_CASE("layers that are off do not show") {
  const std::string pdf = make_pdf(
      "/Properties<</On 5 0 R/Off 6 0 R/Not 7 0 R>>/XObject<</F 8 0 R>>",
      "/OC /On BDC 1 0 0 rg 0 0 20 100 re f EMC /OC /Off BDC 20 0 20 100 re f "
      "/Span BMC 40 0 10 100 re f EMC EMC /OC /Not BDC 50 0 20 100 re f EMC /F Do "
      "0 0 1 rg 90 0 10 100 re f",
      {"<</Type/OCG/Name(on)>>", "<</Type/OCG/Name(off)>>",
       "<</Type/OCMD/OCGs[5 0 R 6 0 R]/P/AllOn>>",
       stream("/Type/XObject/Subtype/Form/BBox[0 0 100 100]/OC 6 0 R", "70 0 20 100 re f")},
      "", "/OCProperties<</OCGs[5 0 R 6 0 R]/D<</OFF[6 0 R]>>>>");
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(10, 50, 255, 0, 0));
    for (int x : {30, 45, 60, 80}) CHECK(d.is(x, 50, 255, 255, 255));
    CHECK(d.is(95, 50, 0, 0, 255));
  }
}

TEST_CASE("colors follow their color space") {
  const std::string pdf = make_pdf(
      "/ColorSpace<</Spot[/Separation/Ink/DeviceRGB<</FunctionType 2/Domain[0 1]/N 1"
      "/C0[1 1 1]/C1[1 0 0]>>]>>",
      "/Spot cs 0 0 20 100 re f 0.5 scn 20 0 20 100 re f "
      "/DeviceCMYK cs 1 0 0 0 scn 40 0 20 100 re f /DeviceGray cs 0.5 sc 60 0 20 100 re f", {});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(10, 50, 255, 0, 0));
    CHECK(d.is(30, 50, 255, 128, 128));
    CHECK(d.is(50, 50, 0, 173, 239));
    CHECK(d.is(70, 50, 128, 128, 128));
  }
}

TEST_CASE("images are read in any depth, with their range and mask") {
  const std::string pdf = make_pdf(
      "/XObject<</A 5 0 R/B 6 0 R/C 7 0 R>>",
      // Two pixels, of 2 bits; the first is red by its table.
      "q 40 0 0 20 0 0 cm /A Do Q "
      "q 40 0 0 20 0 20 cm /B Do Q q 40 0 0 20 0 40 cm /C Do Q "
      // A stencil whose data holds what looks like its end.
      "0 0 1 rg q 40 0 0 20 0 60 cm BI /W 8 /H 5 /IM true /D[1 0] ID \xF0 EI\xF0 EI Q "
      "1 0 0 rg 60 0 40 100 re f",
      {stream("/Type/XObject/Subtype/Image/Width 2/Height 1/BitsPerComponent 2/ColorSpace"
              "[/Indexed/DeviceRGB 2<0000FFFFFFFFFF0000>]/Filter/ASCIIHexDecode", "80>"),
       stream("/Type/XObject/Subtype/Image/Width 2/Height 1/BitsPerComponent 8/ColorSpace"
              "/DeviceGray/Decode[1 0]/Filter/ASCIIHexDecode", "00FF>"),
       stream("/Type/XObject/Subtype/Image/Width 2/Height 1/BitsPerComponent 8/ColorSpace"
              "/DeviceRGB/Mask[0 10 0 10 250 255]/Filter/ASCIIHexDecode", "0000FF00FF00>")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(10, 10, 255, 0, 0));
    CHECK(d.is(30, 10, 0, 0, 255));
    CHECK(d.is(10, 30, 255, 255, 255));
    CHECK(d.is(30, 30, 0, 0, 0));
    CHECK(d.is(10, 50, 255, 255, 255));
    CHECK(d.is(30, 50, 0, 255, 0));
    CHECK(d.is(10, 78, 0, 0, 255));
    CHECK(d.is(30, 78, 255, 255, 255));
    CHECK(d.is(80, 50, 255, 0, 0));
  }
}

TEST_CASE("a large image does not change the order of the colors") {
  const std::string pdf = make_pdf(
      "/XObject<</I 5 0 R>>", "q 50 0 0 100 0 0 cm /I Do Q 0 0 1 rg 50 0 50 100 re f",
      {stream("/Type/XObject/Subtype/Image/Width 2104/Height 2104/BitsPerComponent 1/ColorSpace"
              "[/Indexed/DeviceRGB 1<FF000000FF00>]", std::string(263 * 2104, '\0'))});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 50, 255, 0, 0));
    CHECK(d.is(75, 50, 0, 0, 255));
  }
}

TEST_CASE("the content may be split anywhere, its list be an object") {
  const std::string pdf =
      make_pdf("", "", {"[6 0 R 7 0 R]", stream("", "1 0 0 rg 0 0"), stream("", "50 100 re f")},
               "/Contents 5 0 R");
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 50, 255, 0, 0));
    CHECK(d.is(75, 50, 255, 255, 255));
  }
}

TEST_CASE("annotations without an appearance are drawn, hidden ones are not") {
  const std::string square = "<</Type/Annot/Subtype/Square/C[1 0 0]/IC[1 0 0]/Rect";
  const std::string pdf = make_pdf(
      "", "",
      {"[6 0 R 7 0 R 8 0 R]", square + "[0 0 40 40]/F 4>>", square + "[60 0 100 40]/F 2>>",
       "<</Type/Annot/Subtype/Widget/FT/Sig/T(s)/Rect[0 60 100 100]/F 4>>"},
      "/Annots 5 0 R", "/AcroForm<</Fields[8 0 R]>>");
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(20, 20, 255, 0, 0));
    CHECK(d.is(80, 20, 255, 255, 255));
    CHECK(d.is(50, 80, 255, 255, 255));  // Not signed yet: no box
  }
}

TEST_CASE("a profile in an object of its own tells the number of components") {
  const std::string pdf =
      make_pdf("/ColorSpace<</G[/ICCBased 5 0 R]/K[/ICCBased 6 0 R]>>",
               "/G cs 0.5 scn 0 0 50 100 re f /K cs 0 1 0 0 scn 50 0 50 100 re f",
               {stream("/N 1", "unknown"), stream("/N 4", "unknown")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 50, 128, 128, 128));
    CHECK(d.is(75, 50, 236, 0, 140));
  }
}

// Full magenta and yellow, stored inverted as most programs do.
const char kInkJpeg[] =
    "FFD8FFEE000E41646F626500640000000002FFDB0043000D090A0B0A080D0B0A0B0E0E0D0F132015131212"
    "13271C1E17202E2931302E292D2C333A4A3E333646372C2D405741464C4E525352323E5A615A50604A5152"
    "4FFFDB0043010E0E0E131113261515264F352D354F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F"
    "4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4FFFC00014080008000804012200021101"
    "031101042200FFC400160001010100000000000000000000000000000507FFC40014100100000000000000"
    "000000000000000000FFC4001501010100000000000000000000000000000507FFC4001411010000000000"
    "0000000000000000000000FFDA000E040100021103110400003F00BE0194D9A700FFD9";

TEST_CASE("a CMYK JPEG is inverted only if the file says so") {
  const std::string jpeg = kInkJpeg;
  const std::string image =
      "/Type/XObject/Subtype/Image/Width 8/Height 8/BitsPerComponent 8/ColorSpace/DeviceCMYK"
      "/Filter[/ASCIIHexDecode/DCTDecode]";
  const std::string pdf = make_pdf(
      "/XObject<</A 5 0 R/B 6 0 R>>",
      "q 50 0 0 100 0 0 cm /A Do Q q 50 0 0 100 50 0 cm /B Do Q",
      {stream(image, jpeg + ">"), stream(image + "/Decode[1 0 1 0 1 0 1 0]", jpeg + ">")});
  for (const Drawn& d : draw(pdf)) {
    CHECK(d.is(25, 50, 0, 15, 36));
    CHECK(d.is(75, 50, 237, 28, 36));
  }
}

TEST_CASE("part of a CMYK JPEG is redacted") {
  using namespace nanopdf;
  const std::string file = make_pdf(
      "/XObject<</A 5 0 R>>", "q 100 0 0 100 0 0 cm /A Do Q",
      {stream("/Type/XObject/Subtype/Image/Width 8/Height 8/BitsPerComponent 8/ColorSpace"
              "/DeviceCMYK/Filter[/ASCIIHexDecode/DCTDecode]/Decode[1 0 1 0 1 0 1 0]",
              std::string(kInkJpeg) + ">")},
      "/Annots[<</Type/Annot/Subtype/Redact/Rect[0 0 50 100]/IC[0 0 1]>>]");
  Pdf pdf;
  REQUIRE(parse_from_memory(reinterpret_cast<const uint8_t*>(file.data()), file.size(), &pdf));
  REQUIRE(pdf.load_document_structure());
  RedactionOptions options;
  options.allow_pictures = false;
  std::vector<uint8_t> out;
  const WriteResult result = PdfWriter::apply_redactions(pdf, out, options);
  REQUIRE(result.success);
  for (const Drawn& d : draw(std::string(out.begin(), out.end()))) {
    CHECK(d.is(25, 50, 0, 0, 255));
    CHECK(d.is(80, 50, 237, 28, 36));
  }
}

}  // TEST_SUITE
