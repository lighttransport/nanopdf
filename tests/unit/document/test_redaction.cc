// Redacted content must be gone from the file, not only covered.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "nanopdf.hh"
#include "nanotest.hh"
#include "pdf-writer.hh"
#include "text-layout.hh"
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

  TEST_CASE("Data that is no font is refused") {
    const std::string page = "\n\n<!DOCTYPE html><html lang=\"en\"></html>";
    const auto* data = reinterpret_cast<const uint8_t*>(page.data());
    CHECK(!FontData::FromMemory(data, page.size()).is_valid());
    CHECK(!FontData::FromMemory(data, 3).is_valid());
  }

  // Runs from the top of the source tree.
  TEST_CASE("Paragraphs in a font with 2048 units") {
    const FontData arimo = FontData::FromFile("fonts/arimo/Arimo-Regular.ttf");
    if (arimo.is_valid()) {
      PdfWriter writer;
      PageBuilder page(&writer);
      TextLayout layout;
      TextStyle style;
      style.font_name = writer.add_truetype_font(arimo);
      layout.set_style(style);
      layout.set_width(60);  // two words have 57
      layout.add_text("aaaa aaaa aaaa aaaa");
      writer.draw_text_layout(page, layout, 0, 0);
      CHECK_EQ(layout.get_line_count(), 2);
    }
  }

  TEST_CASE("Added text in several lines") {
    const std::string file = make_pdf("", "");
    for (bool broken : {false, true}) {
      PdfWriter writer;
      std::string error;
      REQUIRE(writer.load_existing(std::vector<uint8_t>(file.begin(), file.end()), &error, ""));
      FreeTextConfig note;
      note.font_size = 10;
      note.text = broken ? "one two" : "one\ntwo";
      if (broken) note.lines = {"one ", "two"};
      CHECK(writer.add_free_text_to_existing_page(0, note));
      std::vector<uint8_t> out;
      REQUIRE(writer.write_incremental(out).success);
      const std::string bytes(out.begin(), out.end());
      CHECK(has(bytes, "12 TL"));
      CHECK(has(bytes, broken ? "<6F6E6520> Tj\nT*\n" : "<6F6E65> Tj\nT*\n"));
      CHECK(has(bytes, "<74776F> Tj\nT*\n"));
      Pdf pdf;
      REQUIRE(parse(bytes, &pdf));
      CHECK_EQ(pdf.catalog.pages[0].annotations[0]->contents, note.text);
    }
  }

  // Runs from the top of the source tree, or without the fonts.
  TEST_CASE("Added text beyond ASCII") {
    const std::vector<std::string> fonts = {
        "fonts/arimo/Arimo-Regular.ttf", "fonts/noto-sans-jp/NotoSansJP-Regular.otf"};
    const bool have = std::ifstream(fonts[0]).good() && std::ifstream(fonts[1]).good();
    const std::string file = make_pdf("", "");
    PdfWriter writer;
    std::string error;
    REQUIRE(writer.load_existing(std::vector<uint8_t>(file.begin(), file.end()), &error, ""));
    FreeTextConfig note;
    note.x = 10;
    note.y = 50;
    note.width = 280;
    // Helvetica, TrueType, CFF, and one that no font has.
    note.text = "caf\u00e9 \u0416 \u65e5\u672c\u8a9e \U0010FFFD";
    if (have) note.font_files = fonts;
    CHECK(writer.add_free_text_to_existing_page(0, note));
    CHECK(writer.add_free_text_to_existing_page(1, note));
    std::vector<uint8_t> out;
    REQUIRE(writer.write_incremental(out).success);
    CHECK(out.size() < file.size() + 60000);  // only what is used of the fonts

    Pdf pdf;
    REQUIRE(parse_from_memory(out.data(), out.size(), &pdf));
    pdf.load_document_structure();
    for (auto& page : pdf.catalog.pages) {
      REQUIRE(page.annotations.size() == 1);
      CHECK_EQ(page.annotations[0]->contents, note.text);
    }
    const std::string bytes(out.begin(), out.end());
    CHECK(bytes.find(have ? "<636166E920> Tj" : "<636166E9203F203F3F3F203F> Tj") !=
          std::string::npos);
    size_t files = 0;
    for (size_t at = 0; (at = bytes.find("/FontFile", at)) != std::string::npos; ++at) ++files;
    CHECK_EQ(files, have ? size_t{2} : size_t{0});
  }

  TEST_CASE("Standard fonts without /Widths have their own widths") {
    struct { const char* font; double width; } cases[] = {
        {"Helvetica", 0.556 + 0.222 + 0.833},
        {"Times-Bold", 0.500 + 0.278 + 0.833},
        {"Courier", 3 * 0.600},
        {"Symbol", 0.631 + 0.329 + 0.576}};
    for (const auto& c : cases) {
      std::string file = make_pdf("BT /F1 100 Tf 10 50 Td (aim) Tj ET", "");
      // Same length, so that the offsets stay right.
      std::string name = std::string("/") + c.font;
      name.resize(10, ' ');
      if (std::string(c.font).size() > 9) name = std::string("/") + c.font;
      file.replace(file.find("/Helvetica"), 10, name);
      Pdf pdf;
      REQUIRE(parse(file, &pdf));
      auto text = extract_text_layout(pdf, pdf.catalog.pages[1]);
      REQUIRE(text != nullptr);
      TextSelectionResult all = text->select_text_range(0, name == "/Symbol   " ? 6 : 3);
      if (name != "/Symbol   ") CHECK_EQ(all.text, std::string("aim"));
      CHECK(std::abs(all.bounds.width - 100 * c.width) < 0.5);
    }
  }

  TEST_CASE("Text is found where the page shows it") {
    // Transformed, in arrays, in a form's graphics state, after stray brackets,
    // with gaps for spaces, drawn twice, and going up.
    const std::string file = make_pdf(
        "1 0 0 rg ) q 2 0 0 2 20 30 cm BT /F1 10 Tf 5 40 Td "
        "[(big) -400 (gap)] TJ 0.3 0 Td [(big) -400 (gap)] TJ ET Q % ( comment\n"
        "q 1 0 0 -1 0 200 cm BT /F1 10 Tf 1 0 0 -1 200 50 Tm (down) Tj ET Q "
        "BT /F1 10 Tf 0 1 -1 0 280 20 Tm (go up) Tj ET", "");
    Pdf pdf;
    REQUIRE(parse(file, &pdf));
    auto text = extract_text_layout(pdf, pdf.catalog.pages[1]);
    REQUIRE(text != nullptr);
    auto box = [&](const std::string& what) {
      const std::vector<int> at = text->find_text(what);
      CHECK_EQ(at.size(), size_t{1});
      return at.empty() ? TextQuad()
                        : text->select_text_range(static_cast<size_t>(at[0]), what.size()).bounds;
    };
    const TextQuad big = box("big gap");
    CHECK(std::abs(big.x - 30) < 1 && std::abs(big.y - 110) < 1);
    CHECK(std::abs(big.height - 20) < 1);
    const TextQuad down = box("down");
    CHECK(std::abs(down.x - 200) < 1 && std::abs(down.y - 150) < 1);
    const TextQuad up = box("go up");
    CHECK(std::abs(up.x - 270) < 1 && std::abs(up.y - 20) < 1);
    CHECK(up.height > 20 && up.width < 11);
  }

  TEST_CASE("Fonts with predefined CJK encodings that are not embedded") {
    struct {
      const char *encoding, *ordering, *codes, *text;
    } cases[] = {
        // The last of each has one byte.
        {"90ms-RKSJ-H", "Japan1", "93FA967B8CEA41", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e" "A"},
        {"GBK-EUC-H", "GB1", "D6D0CEC441", "\xe4\xb8\xad\xe6\x96\x87" "A"},
        {"ETen-B5-H", "CNS1", "A4A4A4E541", "\xe4\xb8\xad\xe6\x96\x87" "A"},
        {"KSCms-UHC-H", "Korea1", "C7D1B1B941", "\xed\x95\x9c\xea\xb5\xad" "A"},
    };
    for (const auto& c : cases) {
      std::string file = make_pdf(std::string("BT /F1 10 Tf 10 50 Td <") + c.codes + "> Tj ET", "");
      size_t at = file.rfind("<<", file.find("/Helvetica"));
      REQUIRE(at != std::string::npos);
      file.replace(at, file.find(">>", at) + 2 - at,
                   std::string("<< /Type /Font /Subtype /Type0 /BaseFont /None /Encoding /") +
                       c.encoding +
                       " /DescendantFonts [<< /Type /Font /Subtype /CIDFontType0 /BaseFont /None "
                       "/CIDSystemInfo << /Registry (Adobe) /Ordering (" +
                       c.ordering + ") /Supplement 0 >> >>] >>");
      Pdf pdf;
      REQUIRE(parse(file, &pdf));
      auto text = extract_text_layout(pdf, pdf.catalog.pages[1]);
      REQUIRE(text != nullptr);
      CHECK_EQ(text->get_text(), std::string(c.text) + "\n");
    }
  }

  TEST_CASE("Search takes look-alikes as the same") {
    std::vector<TextChar> chars;
    double x = 0;
    // O ffi(ligature) C E, a compatibility form of U+7406, full-width A
    for (uint32_t c : {0x4Fu, 0xFB03u, 0x43u, 0x45u, 0xF9E4u, 0xFF21u}) {
      TextChar ch;
      ch.unicode = c;
      ch.x = x;
      ch.width = ch.height = ch.font_size = 10;
      x += 10;
      chars.push_back(ch);
    }
    auto text = extract_text_layout_with_collector(chars, 300, 200, TextLayoutOptions());
    auto width = [&](const char* what, bool match_case) {
      const std::vector<TextMatch> found = text->find_matches(what, match_case);
      return found.size() != 1
                 ? 0.0
                 : text->select_text_range(found[0].start, found[0].length).bounds.width;
    };
    CHECK_EQ(width("office", false), 40.0);
    CHECK_EQ(width("office", true), 0.0);
    CHECK_EQ(width("OffiCE", true), 40.0);
    CHECK_EQ(width("\xe7\x90\x86" "a", false), 20.0);
    CHECK_EQ(width("", false), 0.0);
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
  // Annotations are drawn in place and upright, also on turned pages and in
  // encrypted files.
  TEST_CASE("Added annotations show up") {
    for (const char* rotate : {"", "/Rotate 90 ", "/Rotate 180 ", "/Rotate 270 "}) {
      for (bool locked : {false, true}) {
        // Importing for encryption turns the content instead.
        if (locked && *rotate) continue;
        const int turn = *rotate ? std::atoi(rotate + 8) : 0;
        const bool swap = turn % 180 != 0;
        std::string file = make_pdf("", "");
        const std::string type = "<< /Type /Page ";
        for (size_t at = 0; (at = file.find(type, at)) != std::string::npos; ++at) {
          file.replace(at, type.size(), type + rotate);
        }
        std::vector<uint8_t> in(file.begin(), file.end());
        Pdf plain;
        REQUIRE(parse_from_memory(in.data(), in.size(), &plain));
        if (locked) {
          PdfWriter lock;
          EncryptionConfig config;
          config.algorithm = EncryptionAlgorithm::AES_256;
          config.user_password = "usr";
          config.owner_password = "own";
          lock.set_encryption(config);
          REQUIRE(lock.import_pages_from(plain) == 2);
          std::vector<uint8_t> out;
          REQUIRE(lock.write_to_memory(out).success);
          in = out;
        }
        PdfWriter writer;
        std::string error;
        REQUIRE(writer.load_existing(in, &error, locked ? "usr" : ""));
        // Upright: red above blue, twice as wide as high.
        ImageStampConfig stamp;
        stamp.x = 100;
        stamp.y = 50;
        stamp.width = swap ? 40 : 80;
        stamp.height = swap ? 80 : 40;
        stamp.image_width = 1;
        stamp.image_height = 2;
        stamp.rgba = {255, 0, 0, 255, 0, 0, 255, 255};
        stamp.page_rotation = turn;
        CHECK(writer.add_image_stamp_to_existing_page(0, stamp));
        stamp.image_width = 3;
        CHECK(!writer.add_image_stamp_to_existing_page(0, stamp));
        CircleConfig oval;
        oval.cx = 250;
        oval.cy = 100;
        oval.rx = oval.ry = 20;
        oval.fill_r = 0;
        oval.fill_g = 1;
        oval.fill_b = 0;
        oval.fill_alpha = 1;
        CHECK(writer.add_circle_to_existing_page(0, oval));
        // Thin boxes: these must not be cut off, nor the arrow's head.
        LineConfig line;
        line.x1 = 200;
        line.x2 = 280;
        line.y1 = line.y2 = 170;
        line.line_width = 6;
        CHECK(writer.add_line_to_existing_page(0, line));
        line.y1 = line.y2 = 30;
        line.arrow = true;
        CHECK(writer.add_line_to_existing_page(0, line));
        SquareConfig square;
        square.x = 20;
        square.y = 20;
        square.width = square.height = 30;
        square.line_width = 8;
        square.fill_r = square.fill_g = 0;
        square.fill_b = 1;
        square.fill_alpha = 0.1;
        CHECK(writer.add_square_to_existing_page(0, square));
        TextMarkupConfig mark;  // a light tint, over nothing and over the line
        mark.quads = {quad_from_rect(200, 140, 40, 60)};
        mark.r = mark.g = 0;
        mark.b = 1;
        mark.alpha = 0.2;
        CHECK(writer.add_text_markup_to_existing_page(0, mark));
        std::vector<uint8_t> out;
        REQUIRE(writer.write_incremental(out).success);

        Pdf pdf;
        if (locked) pdf.password = "usr";
        REQUIRE(parse_from_memory(out.data(), out.size(), &pdf));
        pdf.load_document_structure();
        LightVGBackend backend;
        REQUIRE(backend.initialize(300, 200));
        const auto pixels = backend.render_page(pdf, pdf.catalog.pages[0]).pixels;
        REQUIRE(pixels.size() == size_t{300 * 200 * 4});
        auto color = [&](double x, double y) {
          const uint8_t* p =
              &pixels[(static_cast<size_t>(199 - y) * 300 + static_cast<size_t>(x)) * 4];
          return (p[0] > 200 ? 4 : 0) + (p[1] > 200 ? 2 : 0) + (p[2] > 200 ? 1 : 0);
        };
        const double cx = stamp.x + stamp.width / 2, cy = stamp.y + stamp.height / 2;
        // Upwards as shown, in the coordinates of the page.
        const double ux = turn == 90 ? -10 : turn == 270 ? 10 : 0;
        const double uy = turn == 0 ? 10 : turn == 180 ? -10 : 0;
        CHECK_EQ(color(cx + ux, cy + uy), 4);
        CHECK_EQ(color(cx - ux, cy - uy), 1);
        CHECK_EQ(color(250, 100), 2);
        CHECK_EQ(color(238, 90), 2);
        CHECK_EQ(color(262, 110), 2);
        CHECK_EQ(color(220, 190), 7);
        CHECK(pixels[(size_t{199 - 190} * 300 + 220) * 4] < 215);
        CHECK_EQ(color(250, 172), 4);
        CHECK_EQ(color(250, 167), 4);
        CHECK_EQ(color(250, 175), 7);
        CHECK_EQ(color(210, 32), 4);
        CHECK_EQ(color(258, 38), 4);
        CHECK_EQ(color(276, 38), 7);
        CHECK_EQ(color(17, 35), 4);   // outer half of the outline
        CHECK_EQ(color(23, 35), 4);   // inner half
        CHECK_EQ(color(35, 35), 7);   // a light tint, not solid
      }
    }
  }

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
