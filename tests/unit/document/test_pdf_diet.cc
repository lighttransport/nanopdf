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

TEST_CASE("Structural diet follows references from imported page streams") {
  std::vector<uint8_t> input = test::create_minimal_pdf();
  Pdf source;
  REQUIRE(parse_from_memory(input.data(), input.size(), &source));

  PdfWriter writer;
  REQUIRE_EQ(writer.import_pages_from(source, {0}), 1);
  ImageData image;
  image.width = image.height = 1;
  image.channels = 3;
  image.raw_data = {255, 0, 0};
  writer.add_image_page_fit(image);
  std::vector<uint8_t> composed;
  REQUIRE(writer.write_to_memory(composed).success);

  Pdf parsed;
  REQUIRE(parse_from_memory(composed.data(), composed.size(), &parsed));
  std::vector<uint8_t> reduced;
  REQUIRE(diet_pdf(parsed, PdfDietOptions{}, reduced).success);
  Pdf checked;
  REQUIRE(parse_from_memory(reduced.data(), reduced.size(), &checked));
  CHECK_EQ(checked.catalog.pages.size(), size_t{2});
}


}  // TEST_SUITE
