/**
 * Strings in encrypted documents: decrypted on load, encrypted again when the
 * writer rewrites an object.
 *
 * Fixtures were made with qpdf (empty user password): an outline item titled
 * "Chapter one" and a text field "name" with value "before".
 */

#include <string>
#include <vector>

#include "nanotest.hh"
#include "nanopdf.hh"
#include "pdf-writer.hh"
#include "test_helpers.hh"

using namespace nanopdf;

namespace {

const char* const kFixtures[] = {"rc4_40", "rc4_128", "aes128", "aes256",
                                 "objstm"};

std::vector<uint8_t> read_fixture(const std::string& name) {
  std::string dir = __FILE__;
  dir = dir.substr(0, dir.find_last_of("/\\"));
  std::vector<uint8_t> data;
  test::read_file(dir + "/../../fixtures/encryption/encrypted_strings_" + name +
                      ".pdf",
                  data);
  return data;
}

// The string under `key` in the dictionary of object `num`, or "".
std::string string_in_object(const Pdf& pdf, uint32_t num, const char* key) {
  ResolvedObject obj = resolve_reference(pdf, num, 0);
  if (!obj.success || obj.value.type != Value::DICTIONARY) return "";
  auto it = obj.value.dict.find(key);
  if (it == obj.value.dict.end() || it->second.type != Value::STRING) return "";
  return it->second.str;
}

// Object number of the text field; qpdf renumbers objects.
uint32_t field_object(const Pdf& pdf) {
  for (uint32_t num = 1; num < 20; ++num) {
    if (!string_in_object(pdf, num, "T").empty()) return num;
  }
  return 0;
}

}  // namespace

TEST_SUITE("EncryptedStrings") {
  TEST_CASE("Outline titles and dictionary strings are decrypted") {
    for (const char* name : kFixtures) {
      std::vector<uint8_t> data = read_fixture(name);
      REQUIRE(!data.empty());
      Pdf pdf;
      REQUIRE(parse_from_memory(data.data(), data.size(), &pdf));
      pdf.ensure_outline_loaded();
      REQUIRE(pdf.catalog.outline_root != nullptr);
      CHECK_EQ(pdf.catalog.outline_root->title, std::string("Chapter one"));

      uint32_t field = field_object(pdf);
      CHECK_EQ(string_in_object(pdf, field, "T"), std::string("name"));
      CHECK_EQ(string_in_object(pdf, field, "TU"), std::string("Your name"));
    }
  }

  TEST_CASE("Form fill keeps the rewritten field readable") {
    for (const char* name : kFixtures) {
      std::vector<uint8_t> data = read_fixture(name);
      PdfWriter writer;
      std::string error;
      REQUIRE(writer.load_existing(data, &error));
      REQUIRE(writer.set_field_value("name", "after"));
      std::vector<uint8_t> out;
      REQUIRE(writer.write_incremental(out).success);

      // The new value must not be in the file as plain text.
      std::string appended(out.begin() + data.size(), out.end());
      CHECK(appended.find("(after)") == std::string::npos);
      CHECK(appended.find("(Your name)") == std::string::npos);

      Pdf pdf;
      REQUIRE(parse_from_memory(out.data(), out.size(), &pdf));
      uint32_t field = field_object(pdf);
      CHECK_EQ(string_in_object(pdf, field, "V"), std::string("after"));
      CHECK_EQ(string_in_object(pdf, field, "TU"), std::string("Your name"));
    }
  }
}

TEST_SUITE("OutlineTargets") {
  TEST_CASE("Indirect actions and destinations reach their page") {
    std::string dir = __FILE__;
    dir = dir.substr(0, dir.find_last_of("/\\"));
    std::vector<uint8_t> data;
    REQUIRE(test::read_file(
        dir + "/../../fixtures/encryption/outline-indirect.pdf", data));
    Pdf pdf;
    REQUIRE(parse_from_memory(data.data(), data.size(), &pdf));
    pdf.ensure_outline_loaded();
    REQUIRE(pdf.catalog.outline_root != nullptr);

    // The first top-level item is the root; its siblings are its children.
    const OutlineItem& first = *pdf.catalog.outline_root;
    CHECK_EQ(first.dest_page, 1u);
    REQUIRE_EQ(first.children.size(), size_t(1));
    CHECK_EQ(first.children[0]->dest_page, 1u);
  }
}
