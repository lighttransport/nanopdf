// Text layout analysis unit tests
#include "nanotest.hh"
#include "text-layout.hh"

#include <cmath>
#include <vector>

using namespace nanopdf;

namespace {

TextChar make_char(char c, double x, double y, double font_size = 12.0) {
  TextChar ch;
  ch.unicode = static_cast<uint32_t>(c);
  ch.x = x;
  ch.y = y;
  ch.width = font_size * 0.6;
  ch.height = font_size;
  ch.font_size = font_size;
  ch.font_name = "Helvetica";
  ch.rotation = 0.0;
  ch.matrix[0] = 1; ch.matrix[1] = 0;
  ch.matrix[2] = 0; ch.matrix[3] = 1;
  ch.matrix[4] = x; ch.matrix[5] = y;
  return ch;
}

std::vector<TextChar> make_text_at(const char* text, double x, double y) {
  std::vector<TextChar> chars;
  for (size_t i = 0; text[i]; ++i) {
    chars.push_back(make_char(text[i], x, y));
    x += 7.2;
  }
  return chars;
}

std::vector<TextChar> make_vertical_text_at(const char* text, double x, double y) {
  std::vector<TextChar> chars;
  for (size_t i = 0; text[i]; ++i) {
    TextChar ch = make_char(text[i], x, y);
    ch.writing_mode = TextWritingMode::Vertical;
    ch.width = 12.0;
    ch.height = 12.0;
    chars.push_back(ch);
    y -= 12.0;
  }
  return chars;
}

} // namespace

TEST_SUITE("TextLayout") {

TEST_CASE("Single line text") {
  auto chars = make_text_at("Hello World", 100.0, 700.0);
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(1));
  CHECK_EQ(page->lines[0].chars.size(), size_t(11));
  CHECK_EQ(page->lines[0].get_text(), std::string("Hello World"));
}

TEST_CASE("Multi-line text") {
  std::vector<TextChar> chars;
  auto l1 = make_text_at("First line", 100.0, 700.0);
  auto l2 = make_text_at("Second line", 100.0, 680.0);
  auto l3 = make_text_at("Third line", 100.0, 660.0);
  chars.insert(chars.end(), l1.begin(), l1.end());
  chars.insert(chars.end(), l2.begin(), l2.end());
  chars.insert(chars.end(), l3.begin(), l3.end());

  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(3));
  CHECK_EQ(page->lines[0].reading_order, 0);
  CHECK_EQ(page->lines[1].reading_order, 1);
  CHECK_EQ(page->lines[2].reading_order, 2);
}

TEST_CASE("Word segmentation") {
  std::vector<TextChar> chars;
  const char* text = "Hello World Test";
  double x = 100.0;
  for (size_t i = 0; text[i]; ++i) {
    chars.push_back(make_char(text[i], x, 700.0));
    x += (text[i] == ' ') ? 14.4 : 7.2;
  }

  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(1));
  CHECK(page->words.size() >= size_t(1));
}

TEST_CASE("Two-column layout") {
  std::vector<TextChar> chars;
  auto l1 = make_text_at("Left column", 100.0, 700.0);
  auto l2 = make_text_at("Line two", 100.0, 680.0);
  auto r1 = make_text_at("Right column", 350.0, 700.0);
  auto r2 = make_text_at("Line four", 350.0, 680.0);
  chars.insert(chars.end(), l1.begin(), l1.end());
  chars.insert(chars.end(), l2.begin(), l2.end());
  chars.insert(chars.end(), r1.begin(), r1.end());
  chars.insert(chars.end(), r2.begin(), r2.end());

  TextLayoutOptions options;
  options.column_gap_threshold = 200.0;
  options.detect_columns = true;

  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0, options);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(4));
}

TEST_CASE("Columns of text are read one after the other, tables by rows") {
  auto add = [](std::vector<TextChar>* chars, const char* text, double x, double y) {
    auto more = make_text_at(text, x, y);
    chars->insert(chars->end(), more.begin(), more.end());
  };
  // Lines are 26 letters of 7.2 wide, with 15 between the columns.
  std::vector<TextChar> chars;
  add(&chars, "a title above both of the two columns", 150.0, 730.0);
  add(&chars, "first line of the left col", 100.0, 700.0);
  add(&chars, "second one ends in a repre", 100.0, 688.0);
  add(&chars, "sentation and it goes over", 100.0, 676.0);
  add(&chars, "to the right column's text", 302.0, 700.0);
  add(&chars, "which is read after all of", 302.0, 688.0);
  add(&chars, "the left one, not between.", 302.0, 676.0);
  add(&chars, "below a figure, first left", 100.0, 580.0);
  add(&chars, "and then what is on right.", 302.0, 580.0);
  add(&chars, "7", 293.0, 540.0);
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);
  REQUIRE(page != nullptr);
  CHECK_EQ(page->num_columns, 2);
  CHECK_EQ(page->get_text(), std::string("a title above both of the two columns\n"
                                         "first line of the left col\n"
                                         "second one ends in a repre\n"
                                         "sentation and it goes over\n"
                                         "to the right column's text\n"
                                         "which is read after all of\n"
                                         "the left one, not between.\n"
                                         "below a figure, first left\n"
                                         "and then what is on right.\n7\n"));
  // Over the end of a column, in two boxes.
  const auto found = page->find_matches("goes over to the right");
  REQUIRE(found.size() == 1);
  CHECK_EQ(page->select_text_range(found[0].start, found[0].length).segments.size(), size_t(2));

  chars.clear();
  for (int row = 0; row < 5; ++row) {
    add(&chars, "name", 100.0, 700.0 - 12 * row);
    add(&chars, "12.5", 200.0, 700.0 - 12 * row);
    add(&chars, "99", 260.0, 700.0 - 12 * row);
  }
  page = extract_text_layout_with_collector(chars, 612.0, 792.0);
  CHECK_EQ(page->num_columns, 1);
  CHECK_EQ(page->lines.size(), size_t(5));
  CHECK_EQ(page->lines[0].get_text(), std::string("name 12.5 99"));
}

TEST_CASE("Short boxes side by side are read one after the other") {
  struct Line { const char* text; double x, y; };
  auto read = [](const std::vector<Line>& lines) {
    std::vector<TextChar> chars;
    for (const Line& line : lines) {
      const auto more = make_text_at(line.text, line.x, line.y);
      chars.insert(chars.end(), more.begin(), more.end());
    }
    return extract_text_layout_with_collector(chars, 612.0, 792.0)->get_text();
  };
  // Not level, below a title and above more text.
  CHECK_EQ(read({{"Invoice for the work done in the month of May", 100, 740},
                 {"From", 100, 700}, {"Ann Lee", 100, 686}, {"Kyoto", 100, 672},
                 {"To", 300, 695}, {"Bo Chan", 300, 681}, {"Osaka", 300, 667},
                 {"Please pay this within the next thirty days.", 100, 620}}),
           std::string("Invoice for the work done in the month of May\n"
                       "From\nAnn Lee\nKyoto\nTo\nBo Chan\nOsaka\n"
                       "Please pay this within the next thirty days.\n"));
  // Level, but two long lines each.
  CHECK_EQ(read({{"Department of Physics", 100, 700}, {"University of Kyoto", 100, 688},
                 {"Institute of Geology", 300, 700}, {"University of Osaka", 300, 688}}),
           std::string("Department of Physics\nUniversity of Kyoto\n"
                       "Institute of Geology\nUniversity of Osaka\n"));
  // Three of them.
  CHECK_EQ(read({{"Department of Physics", 60, 700}, {"University of Kyoto", 60, 688},
                 {"Institute of Geology", 230, 700}, {"University of Osaka", 230, 688},
                 {"School of Medicine", 400, 700}, {"University of Tokyo", 400, 688}}),
           std::string("Department of Physics\nUniversity of Kyoto\n"
                       "Institute of Geology\nUniversity of Osaka\n"
                       "School of Medicine\nUniversity of Tokyo\n"));
  // Names and values, even if drawn by columns.
  CHECK_EQ(read({{"Name", 100, 700}, {"City", 100, 688}, {"Phone", 100, 676},
                 {"Ann Lee", 200, 700}, {"Kyoto", 200, 688}, {"none", 200, 676}}),
           std::string("Name Ann Lee\nCity Kyoto\nPhone none\n"));
  // The same as the two long ones, but a table, as it is drawn by rows.
  CHECK_EQ(read({{"Department of Physics", 100, 700}, {"Institute of Geology", 300, 700},
                 {"University of Kyoto", 100, 688}, {"University of Osaka", 300, 688}}),
           std::string("Department of Physics Institute of Geology\n"
                       "University of Kyoto University of Osaka\n"));
}

TEST_CASE("Search goes on over line breaks") {
  std::vector<TextChar> chars;
  auto add = [&](const std::vector<uint32_t>& text, double y) {
    double x = 100.0;
    for (uint32_t c : text) {
      TextChar ch = make_char('x', x, y);
      ch.unicode = c;
      chars.push_back(ch);
      x += 7.2;
    }
  };
  auto ascii = [](const char* text) {
    return std::vector<uint32_t>(text, text + std::char_traits<char>::length(text));
  };
  add(ascii("a repre-"), 700.0);
  add(ascii("sentation of non-"), 688.0);
  add(ascii("linear  parts - or"), 676.0);
  add({0x6C7A, ' ', 0x7B97, ' ', 0x5831}, 664.0);
  add({0x544A, 0x66F8}, 652.0);
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);
  REQUIRE(page != nullptr);
  auto count = [&](const char* what) { return page->find_matches(what).size(); };
  CHECK_EQ(count("representation of"), size_t(1));
  CHECK_EQ(count("non-linear parts"), size_t(1));
  CHECK_EQ(count("nonlinear"), size_t(1));
  CHECK_EQ(count("sentation"), size_t(1));
  CHECK_EQ(count("parts - or"), size_t(1));
  CHECK_EQ(count("partsor"), size_t(0));
  CHECK_EQ(count("ofnon"), size_t(0));
  CHECK_EQ(count("\xe6\xb1\xba\xe7\xae\x97\xe5\xa0\xb1\xe5\x91\x8a\xe6\x9b\xb8"), size_t(1));
  CHECK_EQ(count("\xe6\xb1\xba \xe7\xae\x97"), size_t(1));
}

TEST_CASE("Baseline alignment tolerance") {
  std::vector<TextChar> chars;
  const char* text = "Baseline";
  double x = 100.0;
  for (size_t i = 0; text[i]; ++i) {
    double y = 700.0 + (i % 2 ? 0.5 : -0.5);
    chars.push_back(make_char(text[i], x, y));
    x += 7.2;
  }

  TextLayoutOptions options;
  options.baseline_tolerance = 2.0;

  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0, options);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(1));
  CHECK_EQ(page->lines[0].get_text(), std::string("Baseline"));
}

TEST_CASE("Empty page") {
  std::vector<TextChar> chars;
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  CHECK(page->lines.empty());
  CHECK(page->words.empty());
  CHECK(page->get_text().empty());
}

TEST_CASE("Spatial query") {
  auto chars = make_text_at("Test", 100.0, 700.0);
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  std::string found = page->get_text_in_rect(90.0, 690.0, 150.0, 710.0);
  CHECK_FALSE(found.empty());

  std::string not_found = page->get_text_in_rect(500.0, 500.0, 600.0, 600.0);
  CHECK(not_found.empty());
}

TEST_CASE("Vertical text groups top-to-bottom and columns right-to-left") {
  std::vector<TextChar> chars;
  auto right = make_vertical_text_at("ABC", 400.0, 700.0);
  auto left = make_vertical_text_at("DEF", 360.0, 700.0);
  chars.insert(chars.end(), left.begin(), left.end());
  chars.insert(chars.end(), right.begin(), right.end());

  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  CHECK_EQ(page->lines.size(), size_t(2));
  CHECK_EQ(page->get_text(), std::string("ABC\nDEF\n"));
  CHECK_EQ(static_cast<int>(page->lines[0].writing_mode),
           static_cast<int>(TextWritingMode::Vertical));
}

TEST_CASE("Selection range and rectangle return text and quads") {
  auto chars = make_text_at("Select me", 100.0, 700.0);
  auto page = extract_text_layout_with_collector(chars, 612.0, 792.0);

  REQUIRE(page != nullptr);
  auto range = page->select_text_range(0, 6);
  CHECK_EQ(range.text, std::string("Select"));
  CHECK_FALSE(range.segments.empty());
  CHECK(range.bounds.width > 0.0);

  auto rect = page->select_text_in_rect(95.0, 695.0, 145.0, 720.0);
  CHECK(rect.text.find("Select") != std::string::npos);
  CHECK_FALSE(rect.segments.empty());
}

} // TEST_SUITE
