#include "nanotest.hh"
#include "nanopdf.hh"
#include "pdf-writer.hh"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace nanopdf;

namespace {

std::vector<uint8_t> load_comp_test() {
#ifdef NANOPDF_PROJECT_DIR
  const std::string path = std::string(NANOPDF_PROJECT_DIR) + "/data/comp-test.pdf";
#else
  const std::string path = "../data/comp-test.pdf";
#endif
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
}

}  // namespace

TEST_SUITE("PdfDietIntegration") {

TEST_CASE("comp-test.pdf remains valid after structural diet") {
  std::vector<uint8_t> input = load_comp_test();
  SKIP_IF(input.empty(), "data/comp-test.pdf not found");

  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));
  PdfDietOptions options;
  options.max_image_dpi = 150;
  options.jpeg_quality = 75;
  std::vector<uint8_t> output;
  PdfDietStats stats;
  REQUIRE(diet_pdf(source, options, output, &stats).success);
  REQUIRE_FALSE(output.empty());
  CHECK(output.size() < input.size());
  std::cout << "PDF diet structural: " << input.size() << " -> "
            << output.size() << " bytes, objects " << stats.source_objects
            << " -> " << stats.output_objects << ", images rewritten "
            << stats.rewritten_images << ", images preserved "
            << stats.preserved_images << ", fonts subset "
            << stats.subset_fonts << "\n";
  CHECK_EQ(stats.output_objects, stats.source_objects - stats.removed_objects);
  CHECK(std::string(output.begin(), output.end()).find("/Prev") == std::string::npos);

  Pdf rewritten;
  REQUIRE(parse_from_memory(output.data(), output.size(), &rewritten));
  CHECK_EQ(rewritten.catalog.pages.size(), source.catalog.pages.size());
  if (!source.catalog.pages.empty() && !rewritten.catalog.pages.empty()) {
    CHECK_EQ(extract_text_from_page(source, source.catalog.pages[0]),
             extract_text_from_page(rewritten, rewritten.catalog.pages[0]));
  }
}

TEST_CASE("comp-test.pdf visual flatten is compact") {
  std::vector<uint8_t> input = load_comp_test();
  SKIP_IF(input.empty(), "data/comp-test.pdf not found");

  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));
  PdfDietOptions options;
  options.mode = PdfDietMode::VisualFlatten;
  options.max_image_dpi = 150;
  options.jpeg_quality = 75;
  std::vector<uint8_t> output;
  REQUIRE(diet_pdf(source, options, output, nullptr).success);
  std::cout << "PDF diet flatten: " << input.size() << " -> " << output.size()
            << " bytes\n";
  const std::string flattened_text(output.begin(), output.end());
  CHECK(flattened_text.find("/FontFile") == std::string::npos);
  CHECK(flattened_text.find("/Subtype /Image") != std::string::npos);
  CHECK(output.size() < input.size());
  Pdf rewritten;
  REQUIRE(parse_from_memory(output.data(), output.size(), &rewritten));
  CHECK_EQ(rewritten.catalog.pages.size(), source.catalog.pages.size());
}

}  // TEST_SUITE
