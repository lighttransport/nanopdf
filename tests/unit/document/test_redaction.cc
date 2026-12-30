// Redacted content must be gone from the file, not only covered.
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "nanopdf.hh"
#include "nanotest.hh"
#include "pdf-writer.hh"
#ifdef NANOPDF_USE_LIGHTVG
#include "lightvg-backend.hh"
#endif

using namespace nanopdf;

namespace {

std::string make_pdf(const std::string& content, const std::string& annots) {
  std::string out = "%PDF-1.7\n";
  std::vector<size_t> at;
  auto add = [&](const std::string& body) {
    at.push_back(out.size());
    out += std::to_string(at.size()) + " 0 obj\n" + body + "\nendobj\n";
  };
  add("<< /Type /Catalog /Pages 2 0 R >>");
  add("<< /Type /Pages /Kids [4 0 R 3 0 R] /Count 2 >>");
  const std::string page =
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << "
      "/Font << /F1 6 0 R >> >> /Contents 5 0 R ";
  add(page + "/Annots [" + annots + "] >>");
  add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] >>");
  add("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" +
      content + "\nendstream");
  add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
  const size_t xref = out.size();
  out += "xref\n0 7\n0000000000 65535 f \n";
  for (size_t offset : at) {
    std::string digits = std::to_string(offset);
    out += std::string(10 - digits.size(), '0') + digits + " 00000 n \n";
  }
  return out + "trailer\n<< /Size 7 /Root 1 0 R >>\nstartxref\n" +
         std::to_string(xref) + "\n%%EOF\n";
}

bool parse(const std::string& file, Pdf* pdf) {
  return parse_from_memory(reinterpret_cast<const uint8_t*>(file.data()),
                           file.size(), pdf) &&
         pdf->load_document_structure();
}

// All decoded streams, and the file as it is.
std::string everything(const std::vector<uint8_t>& file) {
  std::string all(file.begin(), file.end());
  Pdf pdf;
  if (!parse_from_memory(file.data(), file.size(), &pdf)) return "";
  for (uint32_t num = 1; num < 40; ++num) {
    ResolvedObject obj = resolve_reference(pdf, num, 0);
    if (!obj.success || obj.value.type != Value::STREAM) continue;
    DecodedStream s = decode_stream(pdf, obj.value);
    all.append(s.data.begin(), s.data.end());
  }
  return all;
}

bool has(const std::string& all, const char* what) {
  return all.find(what) != std::string::npos;
}

const char kContent[] =
    "BT /F1 18 Tf 20 150 Td (SECRET) Tj 0 -50 Td (PUBLIC) Tj ET "
    "200 140 20 20 re f";

}  // namespace

TEST_SUITE("Redaction") {
  TEST_CASE("Redacted text is removed from the file") {
    const std::string file = make_pdf(
        kContent, "<< /Type /Annot /Subtype /Redact /Rect [10 140 150 175] >>");
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    std::vector<uint8_t> out;
    WriteResult r = PdfWriter::apply_redactions(pdf, out);
    REQUIRE(r.success);
    const std::string all = everything(out);
    CHECK(has(all, "PUBLIC"));
    CHECK(!has(all, "SECRET"));
    CHECK(!has(all, "534543524554"));
    CHECK(!has(all, "/Redact"));
    Pdf copy;
    REQUIRE(parse_from_memory(out.data(), out.size(), &copy));
    CHECK_EQ(copy.catalog.pages.size(), size_t{2});
  }

  TEST_CASE("QuadPoints and marks added in memory") {
    const std::string file = make_pdf(kContent, "");
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    REQUIRE(pdf.catalog.pages.size() == 2);
    RedactionAnnotation mark;
    mark.rect = {0, 0, 300, 200};
    mark.quad_points = {{10, 125, 150, 125, 10, 90, 150, 90}};
    pdf.catalog.pages[1].redaction_annotations.push_back(mark);
    std::vector<uint8_t> out;
    REQUIRE(PdfWriter::apply_redactions(pdf, out).success);
    const std::string all = everything(out);
    CHECK(has(all, "SECRET"));
    CHECK(!has(all, "PUBLIC"));
  }

  // A tiling pattern with text in it, which is not cut.
  TEST_CASE("A page with uncertain content becomes a picture") {
    const std::string cell = "BT ET 0 0 0 rg 0 0 5 5 re f /X Do";
    std::string content =
        "/Pattern cs /P1 scn 0 0 300 200 re f 1 0 0 rg 20 140 60 20 re f "
        "0 0 1 rg 200 20 40 40 re f";
    std::string file = make_pdf(content,
        "<< /Type /Annot /Subtype /Text /Rect [30 145 40 155] "
        "/Contents (HIDDENNOTE) >> << /Type /Annot /Subtype /Text "
        "/Rect [250 10 260 20] /Contents (OPENNOTE) >>");
    // Object 6 is the font; use it as the pattern.
    const std::string font = "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>";
    file.replace(file.find(font), font.size(),
                 "<< /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 9 9] "
                 "/XStep 9 /YStep 9 /Resources << >> /Length " +
                     std::to_string(cell.size()) + " >>\nstream\n" + cell +
                     "\nendstream");
    for (size_t at; (at = file.find("/Font << /F1")) != std::string::npos;) {
      file.replace(at, 12, "/Pattern << /P1");
    }
    file.replace(file.find("/Type /Catalog"), 14,
                 "/Type /Catalog /StructTreeRoot << /K << /S /P /ActualText "
                 "(TAGGEDTEXT) >> >>");
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    RedactionAnnotation mark;
    mark.rect = {20, 140, 80, 160};
    pdf.catalog.pages[1].redaction_annotations.push_back(mark);
    std::vector<uint8_t> out;
    RedactionOptions options;
    std::vector<uint32_t> pictures;
    options.picture_pages = &pictures;
    options.allow_pictures = false;
    CHECK(!PdfWriter::apply_redactions(pdf, out, options).success);
    CHECK(out.empty());
    options.allow_pictures = true;
    WriteResult r = PdfWriter::apply_redactions(pdf, out, options);
    CHECK_EQ(r.error, std::string());
    REQUIRE(r.success);
    REQUIRE(pictures.size() == 1);
    CHECK_EQ(pictures[0], 2u);
    const std::string all = everything(out);
    CHECK(!has(all, "scn"));
    CHECK(!has(all, "HIDDENNOTE"));
    CHECK(has(all, "OPENNOTE"));
    CHECK(!has(all, "TAGGEDTEXT"));
    // The red box is nowhere in the picture; the blue one is.
    size_t red = 0, blue = 0;
    Pdf copy;
    REQUIRE(parse_from_memory(out.data(), out.size(), &copy));
    CHECK_EQ(copy.catalog.pages.size(), size_t{2});
    for (uint32_t num = 1; num < 20; ++num) {
      ResolvedObject obj = resolve_reference(copy, num, 0);
      if (!obj.success || obj.value.type != Value::STREAM) continue;
      if (obj.value.stream.dict["Subtype"].name != "Image") continue;
      const std::vector<uint8_t> d = decode_stream(copy, obj.value).data;
      for (size_t i = 0; i + 2 < d.size(); i += 3) {
        red += d[i] > 100 && d[i + 1] < 100 && d[i + 2] < 100;
        blue += d[i] < 100 && d[i + 1] < 100 && d[i + 2] > 200;
      }
    }
    CHECK_EQ(red, size_t{0});
    CHECK(blue > 5000);
  }

  TEST_CASE("Uncertain content fails without output") {
    RedactionAnnotation mark;
    mark.rect = {10, 140, 150, 175};
    std::vector<uint8_t> out(1);
    {
      const std::string file = make_pdf("BT /None 18 Tf 20 150 Td (SECRET) Tj ET", "");
      Pdf pdf;
      REQUIRE(parse(file, &pdf));
      pdf.catalog.pages[1].redaction_annotations.push_back(mark);
      RedactionOptions strict;
      strict.allow_pictures = false;
      WriteResult r = PdfWriter::apply_redactions(pdf, out, strict);
      CHECK(!r.success);
      CHECK(!r.error.empty());
      CHECK(out.empty());
    }
    const std::string file = make_pdf(kContent, "");
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    CHECK(!PdfWriter::apply_redactions(pdf, out).success);
    mark.rect = {10, 140};
    pdf.catalog.pages[1].redaction_annotations.push_back(mark);
    CHECK(!PdfWriter::apply_redactions(pdf, out).success);
  }

#ifdef NANOPDF_USE_LIGHTVG
  // Marks are placed on what is drawn, so it must be where the page has it.
  TEST_CASE("A page box that does not start at 0 is drawn in place") {
    auto draw = [](const std::string& content, const char* box) {
      std::string file = make_pdf(content, "");
      const std::string old = "[0 0 300 200]";
      for (size_t at = 0; (at = file.find(old, at)) != std::string::npos; ++at) {
        file.replace(at, old.size(), box);
      }
      Pdf pdf;
      LightVGBackend backend;
      if (!parse(file, &pdf) || !backend.initialize(300, 200)) {
        return std::vector<uint8_t>();
      }
      return backend.render_page(pdf, pdf.catalog.pages[1]).pixels;
    };
    const auto at_zero = draw("20 140 20 20 re f", "[0 0 300 200]");
    const auto moved = draw("120 340 20 20 re f", "[100 200 400 400]");
    REQUIRE(at_zero.size() == size_t{300 * 200 * 4});
    CHECK(std::count(at_zero.begin(), at_zero.end(), 0) >= 1200);
    CHECK(at_zero == moved);
  }
#endif
}
