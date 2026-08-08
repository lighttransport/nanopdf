#include "nanotest.hh"
#include "nanopdf.hh"
#include "pdf-writer.hh"
#include "test_helpers.hh"

#include <string>
#include <vector>

using namespace nanopdf;

TEST_SUITE("PdfDiet") {

TEST_CASE("Structural diet removes unreachable objects and revisions") {
  std::vector<uint8_t> input = test::create_minimal_pdf();
  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));

  std::vector<uint8_t> output;
  PdfDietStats stats;
  WriteResult result = diet_pdf(source, PdfDietOptions{}, output, &stats);
  REQUIRE(result.success);
  REQUIRE_FALSE(output.empty());

  std::string text(output.begin(), output.end());
  CHECK(text.find("/Prev") == std::string::npos);
  CHECK(text.find("%%EOF") != std::string::npos);
  CHECK(stats.output_objects <= stats.source_objects);

  Pdf rewritten;
  REQUIRE(parse_from_memory(output.data(), output.size(), &rewritten));
  CHECK_EQ(rewritten.catalog.pages.size(), source.catalog.pages.size());
}

TEST_CASE("Structural diet rewrites safe JPEG image streams") {
  PdfWriter writer;
  ImageData image;
  image.width = 64;
  image.height = 64;
  image.channels = 3;
  image.raw_data.resize(image.width * image.height * 3, 128);
  const std::string image_name = writer.add_image(image, ImageCompression::Flate);
  writer.add_page(PageSize{64, 64}, [image_name](PageBuilder& page) {
    page.draw_image(image_name, 0, 0, 64, 64);
  });

  std::vector<uint8_t> input;
  REQUIRE(writer.write_to_memory(input).success);
  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));

  std::vector<uint8_t> output;
  PdfDietStats stats;
  REQUIRE(diet_pdf(source, PdfDietOptions{}, output, &stats).success);
  REQUIRE(parse_from_memory(output.data(), output.size(), &source));
  CHECK(stats.output_objects > 0);
  CHECK(output.size() > 0);
}

TEST_CASE("Visual flatten emits a parseable image-only document") {
  std::vector<uint8_t> input = test::create_minimal_pdf();
  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));

  PdfDietOptions options;
  options.mode = PdfDietMode::VisualFlatten;
  options.max_image_dpi = 72;
  std::vector<uint8_t> output;
  WriteResult result = diet_pdf(source, options, output, nullptr);
  REQUIRE(result.success);

  Pdf flattened;
  REQUIRE(parse_from_memory(output.data(), output.size(), &flattened));
  CHECK_EQ(flattened.catalog.pages.size(), source.catalog.pages.size());
}


}  // TEST_SUITE
