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

  TEST_CASE("Uncertain content fails without output") {
    RedactionAnnotation mark;
    mark.rect = {10, 140, 150, 175};
    std::vector<uint8_t> out(1);
    {
      const std::string file = make_pdf("BT /None 18 Tf 20 150 Td (SECRET) Tj ET", "");
      Pdf pdf;
      REQUIRE(parse(file, &pdf));
      pdf.catalog.pages[1].redaction_annotations.push_back(mark);
      WriteResult r = PdfWriter::apply_redactions(pdf, out);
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
