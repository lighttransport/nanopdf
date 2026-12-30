/**
 * Streams in encrypted documents, decoded without naming their object, and
 * page import from and to encrypted documents.
 *
 * Fixtures were made with qpdf (empty user password). The page draws a form
 * with a red square and an image with an /Indexed palette.
 */

#include <string>
#include <vector>

#include "nanotest.hh"
#include "nanopdf.hh"
#include "pdf-writer.hh"
#include "test_helpers.hh"

using namespace nanopdf;

namespace {

// "v4rc4" is RC4 through a V4 crypt filter.
const char* const kFixtures[] = {"v4rc4", "rc4", "aes128", "aes256"};

const std::string kForm = "1 0 0 rg 10 10 40 40 re f";
const std::string kPalette("\x00\xff\x00\xff\xff\x00", 6);

std::vector<uint8_t> read_fixture(const std::string& name) {
  std::string dir = __FILE__;
  dir = dir.substr(0, dir.find_last_of("/\\"));
  std::vector<uint8_t> data;
  test::read_file(dir + "/../../fixtures/encryption/encrypted_streams_" + name +
                      ".pdf",
                  data);
  return data;
}

// Whether some object is the form, and some image has the palette.
void check_content(const Pdf& pdf) {
  bool form = false;
  bool palette = false;
  for (uint32_t num = 1; num < 40; ++num) {
    ResolvedObject obj = resolve_reference(pdf, num, 0);
    if (!obj.success || obj.value.type != Value::STREAM) continue;
    DecodedStream decoded = decode_stream(pdf, obj.value);
    if (decoded.success &&
        std::string(decoded.data.begin(), decoded.data.end()) == kForm) {
      form = true;
    }
    auto space = obj.value.stream.dict.find("ColorSpace");
    if (space != obj.value.stream.dict.end() &&
        space->second.array.size() == 4 &&
        space->second.array[3].str == kPalette) {
      palette = true;
    }
  }
  CHECK(form);
  CHECK(palette);
}

}  // namespace

TEST_SUITE("EncryptedStreams") {
  TEST_CASE("Loaded streams are decrypted without an object number") {
    for (const char* name : kFixtures) {
      std::vector<uint8_t> data = read_fixture(name);
      Pdf pdf;
      REQUIRE(parse_from_memory(data.data(), data.size(), &pdf));
      check_content(pdf);
    }
  }

  TEST_CASE("Imported pages are readable in plain and encrypted output") {
    for (const char* name : kFixtures) {
      std::vector<uint8_t> data = read_fixture(name);
      Pdf source;
      REQUIRE(parse_from_memory(data.data(), data.size(), &source));
      for (bool encrypt : {false, true}) {
        PdfWriter writer;
        if (encrypt) {
          EncryptionConfig config;
          config.owner_password = "owner";
          config.algorithm = EncryptionAlgorithm::AES_128;
          writer.set_encryption(config);
        }
        CHECK_EQ(writer.import_pages_from(source), 1);
        std::vector<uint8_t> out;
        REQUIRE(writer.write_to_memory(out).success);
        Pdf copy;
        REQUIRE(parse_from_memory(out.data(), out.size(), &copy));
        CHECK_EQ(copy.encrypt != 0, encrypt);
        check_content(copy);
      }
    }
  }

  TEST_CASE("Every cipher opens with the empty password, locked files do not") {
    std::string dir = __FILE__;
    dir = dir.substr(0, dir.find_last_of("/\\")) + "/../../fixtures/encryption/";
    for (const char* name :
         {"rc4-40-r2", "rc4-128-r3", "rc4-128-r4", "aes-128-r4",
          "aes-128-r4-clear-metadata", "aes-256-r5", "aes-256-r6",
          "aes-256-r6-clear-metadata"}) {
      std::vector<uint8_t> data;
      REQUIRE(test::read_file(dir + name + ".pdf", data));
      Pdf pdf;
      REQUIRE(parse_from_memory(data.data(), data.size(), &pdf));
      REQUIRE_EQ(pdf.catalog.pages.size(), size_t(1));
      PageContent content = pdf.catalog.pages[0].load_contents(pdf);
      const std::string text(content.data.begin(), content.data.end());
      CHECK(text.find("10 10 30 30 re") != std::string::npos);
      CHECK_FALSE(pdf.catalog.xmp_metadata.raw_xml.empty());
    }
    for (const char* name : {"locked-rc4-40-r2", "locked-rc4-128-r3",
                             "locked-aes-128-r4", "locked-aes-256-r5",
                             "locked-r6"}) {
      std::vector<uint8_t> data;
      REQUIRE(test::read_file(dir + name + ".pdf", data));
      Pdf pdf;
      parse_from_memory(data.data(), data.size(), &pdf);
      CHECK_FALSE(pdf.security.authenticated);
    }
  }

  TEST_CASE("Ciphertext that is not whole blocks is left alone") {
    SecurityHandler handler;
    handler.algorithm = EncryptionAlgorithm::AES_256;
    handler.authenticated = true;
    handler.encryption_key.assign(32, 1);
    for (size_t size : {0, 15, 16, 31, 37}) {
      const std::vector<uint8_t> data(size, 2);
      CHECK(handler.decrypt_stream(data, 1, 0) == data);
      CHECK(handler.decrypt_string(std::string(data.begin(), data.end()), 1,
                                   0) == data);
    }
  }

  TEST_CASE("Locked files open with the user or the owner password") {
    std::string dir = __FILE__;
    dir = dir.substr(0, dir.find_last_of("/\\")) + "/../../fixtures/encryption/";
    for (const char* name : {"locked-rc4-40-r2", "locked-rc4-128-r3",
                             "locked-aes-128-r4", "locked-aes-256-r5",
                             "locked-r6"}) {
      std::vector<uint8_t> data;
      REQUIRE(test::read_file(dir + name + ".pdf", data));
      for (const char* password : {"usr", "own"}) {
        Pdf pdf;
        pdf.password = password;
        REQUIRE(parse_from_memory(data.data(), data.size(), &pdf));
        CHECK_EQ(pdf.security.is_owner, password[0] == 'o');
        REQUIRE_EQ(pdf.catalog.pages.size(), size_t(1));
        PageContent content = pdf.catalog.pages[0].load_contents(pdf);
        const std::string text(content.data.begin(), content.data.end());
        CHECK(text.find("10 10 30 30 re") != std::string::npos);

        // An edited copy still opens with the same password.
        PdfWriter writer;
        std::string error;
        REQUIRE(writer.load_existing(data, &error, password));
        CHECK(writer.add_text_annotation_to_existing_page(0, 1, 1, 9, 9, "hi"));
        std::vector<uint8_t> out;
        REQUIRE(writer.write_incremental(out).success);
        Pdf copy;
        copy.password = password;
        REQUIRE(parse_from_memory(out.data(), out.size(), &copy));
        REQUIRE_EQ(copy.catalog.pages.size(), size_t(1));
        REQUIRE_EQ(copy.catalog.pages[0].annotations.size(), size_t(1));
        CHECK_EQ(copy.catalog.pages[0].annotations[0]->contents,
                 std::string("hi"));
      }
      Pdf wrong;
      wrong.password = "nope";
      CHECK(parse_pdf(data.data(), data.size(), &wrong).kind ==
            ErrorKind::Encrypted);
      std::string error;
      PdfWriter writer;
      CHECK_FALSE(writer.load_existing(data, &error));
    }
  }

  TEST_CASE("Extracted and redacted copies keep the protection") {
    std::string dir = __FILE__;
    dir = dir.substr(0, dir.find_last_of("/\\")) + "/../../fixtures/encryption/";
    for (const char* name :
         {"locked-rc4-40-r2", "locked-rc4-128-r3", "locked-aes-128-r4",
          "locked-aes-256-r5", "locked-r6", "rc4-128-r4",
          "aes-128-r4-clear-metadata", "aes-256-r6-clear-metadata"}) {
      const bool locked = std::string(name).find("locked") == 0;
      std::vector<uint8_t> data;
      REQUIRE(test::read_file(dir + name + ".pdf", data));
      Pdf source;
      if (locked) source.password = "usr";
      REQUIRE(parse_from_memory(data.data(), data.size(), &source));

      std::vector<uint8_t> split, redacted;
      REQUIRE(PdfWriter::split_pages(source, {0}, split).success);
      RedactionAnnotation mark;
      mark.rect = {10, 10, 20, 20};
      source.catalog.pages[0].redaction_annotations.push_back(mark);
      REQUIRE(PdfWriter::apply_redactions(source, redacted).success);

      for (const auto* out : {&split, &redacted}) {
        const std::string bytes(out->begin(), out->end());
        CHECK(bytes.find("10 10 30 30 re") == std::string::npos);
        Pdf refused;
        const bool opened =
            parse_from_memory(out->data(), out->size(), &refused);
        CHECK_EQ(opened, !locked);
        for (const char* password : {"usr", "own"}) {
          Pdf copy;
          if (locked) copy.password = password;
          REQUIRE(parse_from_memory(out->data(), out->size(), &copy));
          CHECK(copy.encrypt != 0);
          CHECK_EQ(copy.security.encrypt_dict.p, source.security.encrypt_dict.p);
          bool found = false;
          for (uint32_t num = 1; num < 40; ++num) {
            ResolvedObject obj = resolve_reference(copy, num, 0);
            if (!obj.success || obj.value.type != Value::STREAM) continue;
            DecodedStream s = decode_stream(copy, obj.value);
            found |= std::string(s.data.begin(), s.data.end())
                         .find("10 10 30 30 re") != std::string::npos;
          }
          CHECK(found);
        }
      }
    }
  }

  TEST_CASE("Empty streams load") {
    for (const char* length : {"0", "2 0 R"}) {
      const std::string first = std::string("1 0 obj\n<< /Length ") + length +
                                " >>\nstream\n\nendstream\nendobj\n";
      const std::string file = "%PDF-1.7\n" + first +
                               "2 0 obj\n0\nendobj\n"
                               "3 0 obj\n<< /Type /Catalog >>\nendobj\n"
                               "trailer\n<< /Root 3 0 R /Size 4 >>\n%%EOF\n";
      Pdf pdf;
      parse_from_memory(reinterpret_cast<const uint8_t*>(file.data()),
                        file.size(), &pdf);
      ResolvedObject obj = resolve_reference(pdf, 1, 0);
      REQUIRE(obj.success);
      CHECK(obj.value.type == Value::STREAM);
      CHECK(obj.value.stream.data.empty());
    }
  }
}
