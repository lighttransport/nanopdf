/**
 * Where outline items lead: explicit, indirect and named destinations, and
 * page labels. Each document is built here so the objects are easy to read.
 */

#include <string>
#include <vector>

#include "nanotest.hh"
#include "nanopdf.hh"

using namespace nanopdf;

namespace {

// Objects 1..N of a two-page document. Object 1 is the catalog, 2 the page
// tree, 3 and 4 the pages.
std::string build_pdf(const std::string& catalog,
                      const std::vector<std::string>& more) {
  std::vector<std::string> objects = {
      "<< /Type /Catalog /Pages 2 0 R " + catalog + " >>",
      "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>"};
  objects.insert(objects.end(), more.begin(), more.end());

  std::string file = "%PDF-1.7\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); ++i) {
    offsets.push_back(file.size());
    file += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t start = file.size();
  const std::string size = std::to_string(objects.size() + 1);
  file += "xref\n0 " + size + "\n0000000000 65535 f \n";
  for (size_t offset : offsets) {
    const std::string digits = std::to_string(offset);
    file += std::string(10 - digits.size(), '0') + digits + " 00000 n \n";
  }
  file += "trailer\n<< /Size " + size + " /Root 1 0 R >>\nstartxref\n" +
          std::to_string(start) + "\n%%EOF\n";
  return file;
}

bool parse(const std::string& file, Pdf* pdf) {
  return parse_from_memory(reinterpret_cast<const uint8_t*>(file.data()),
                           file.size(), pdf);
}

}  // namespace

TEST_SUITE("Destinations") {
  TEST_CASE("Outline items follow names, indirect objects and arrays") {
    // Named destinations in a name tree with a kid node, and in the PDF 1.1
    // /Dests dictionary. All lead to the second page.
    const std::string file = build_pdf(
        "/Outlines 5 0 R /Names << /Dests 10 0 R >> /Dests 12 0 R",
        {"<< /Type /Outlines /First 6 0 R >>",
         "<< /Title (tree) /Next 7 0 R /Dest (in-tree) >>",
         "<< /Title (action) /Next 8 0 R /A 13 0 R >>",
         "<< /Title (legacy) /Next 9 0 R /Dest /legacy >>",
         "<< /Title (unknown) /Dest (nowhere) >>",
         "<< /Kids [11 0 R] >>",
         "<< /Names [(in-tree) << /D [4 0 R /XYZ 1 2 0] >>] >>",
         "<< /legacy [4 0 R /Fit] >>",
         "<< /S /GoTo /D (in-tree) >>"});
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    pdf.ensure_outline_loaded();

    CHECK_EQ(pdf.catalog.named_destinations.size(), size_t(2));
    CHECK_EQ(pdf.catalog.named_destinations["in-tree"].page_number, 1u);
    CHECK_EQ(pdf.catalog.named_destinations["legacy"].fit_type,
             std::string("Fit"));

    REQUIRE(pdf.catalog.outline_root != nullptr);
    const OutlineItem& first = *pdf.catalog.outline_root;
    CHECK_EQ(first.dest_page, 1u);
    CHECK_FALSE(first.top_level_sibling);
    REQUIRE_EQ(first.children.size(), size_t(3));
    CHECK_EQ(first.children[0]->dest_page, 1u);
    CHECK_EQ(first.children[1]->dest_page, 1u);
    CHECK_EQ(first.children[2]->dest_page, 0u);
    for (const auto& sibling : first.children) {
      CHECK(sibling->top_level_sibling);
    }
  }

  TEST_CASE("A name tree that loops is read once") {
    const std::string file =
        build_pdf("/Names << /Dests 5 0 R >>",
                  {"<< /Kids [5 0 R 6 0 R] >>",
                   "<< /Names [(a) [4 0 R /Fit]] >>"});
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    pdf.ensure_named_destinations_loaded();
    CHECK_EQ(pdf.catalog.named_destinations.size(), size_t(1));
  }

  TEST_CASE("Page labels are read from the catalog") {
    const std::string file = build_pdf(
        "/PageLabels 5 0 R",
        {"<< /Nums [0 << /S /r >> 1 6 0 R] >>",
         "<< /S /D /P (A-) /St 7 >>"});
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    pdf.ensure_page_labels_loaded();
    CHECK_EQ(pdf.catalog.page_labels.get_label(0), std::string("i"));
    CHECK_EQ(pdf.catalog.page_labels.get_label(1), std::string("A-7"));
  }
}
