// Copyright 2026 nanopdf Authors
// SPDX-License-Identifier: MIT

#include "text-layout.hh"
#include "nanopdf.hh"
#include "string-parse.hh"
#include "font-unicode-map.hh"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <cstring>
#include <limits>
#include <memory>
#include <set>

#include "composite-text.hh"
#include "npdf-fallback-font.h"
#include "npdf-std-widths.h"
#include "search-fold.inc"

namespace nanopdf {

namespace {

// Calculate rotation angle from transformation matrix
double calculate_rotation(const double* matrix) {
  // Extract rotation from matrix [a b c d e f]
  double a = matrix[0];
  double b = matrix[1];
  double angle = std::atan2(b, a) * 180.0 / M_PI;
  return angle;
}

// Calculate distance between two points
double distance(double x1, double y1, double x2, double y2) {
  double dx = x2 - x1;
  double dy = y2 - y1;
  return std::sqrt(dx * dx + dy * dy);
}

// Check if two values are approximately equal
bool approx_equal(double a, double b, double tolerance) {
  return std::abs(a - b) <= tolerance;
}

TextQuad make_quad(double x, double y, double width, double height) {
  TextQuad q;
  q.x = x;
  q.y = y;
  q.width = std::max(0.0, width);
  q.height = std::max(0.0, height);
  q.x1 = q.x;
  q.y1 = q.y;
  q.x2 = q.x + q.width;
  q.y2 = q.y;
  q.x3 = q.x + q.width;
  q.y3 = q.y + q.height;
  q.x4 = q.x;
  q.y4 = q.y + q.height;
  return q;
}

TextQuad make_transformed_quad(double origin_x, double origin_y,
                               double local_x, double local_y,
                               double width, double height,
                               const double* matrix) {
  TextQuad q;
  const double xs[4] = {local_x, local_x + width,
                        local_x + width, local_x};
  const double ys[4] = {local_y, local_y,
                        local_y + height, local_y + height};
  double* qx[4] = {&q.x1, &q.x2, &q.x3, &q.x4};
  double* qy[4] = {&q.y1, &q.y2, &q.y3, &q.y4};
  double min_x = std::numeric_limits<double>::infinity();
  double min_y = std::numeric_limits<double>::infinity();
  double max_x = -std::numeric_limits<double>::infinity();
  double max_y = -std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < 4; ++i) {
    *qx[i] = origin_x + xs[i] * matrix[0] + ys[i] * matrix[2];
    *qy[i] = origin_y + xs[i] * matrix[1] + ys[i] * matrix[3];
    min_x = std::min(min_x, *qx[i]);
    min_y = std::min(min_y, *qy[i]);
    max_x = std::max(max_x, *qx[i]);
    max_y = std::max(max_y, *qy[i]);
  }
  q.x = min_x;
  q.y = min_y;
  q.width = std::max(0.0, max_x - min_x);
  q.height = std::max(0.0, max_y - min_y);
  return q;
}

bool point_in_quad(const TextQuad& q, double x, double y) {
  const double xs[4] = {q.x1, q.x2, q.x3, q.x4};
  const double ys[4] = {q.y1, q.y2, q.y3, q.y4};
  bool inside = false;
  for (size_t i = 0, j = 3; i < 4; j = i++) {
    const bool crosses = ((ys[i] > y) != (ys[j] > y)) &&
        (x < (xs[j] - xs[i]) * (y - ys[i]) /
                     ((ys[j] - ys[i]) == 0.0 ? 1.0 : (ys[j] - ys[i])) + xs[i]);
    if (crosses) inside = !inside;
  }
  return inside;
}

TextQuad merge_quads(const TextQuad& a, const TextQuad& b) {
  if (a.width <= 0.0 && a.height <= 0.0) return b;
  if (b.width <= 0.0 && b.height <= 0.0) return a;

  const double x1 = std::min(a.x, b.x);
  const double y1 = std::min(a.y, b.y);
  const double x2 = std::max(a.x + a.width, b.x + b.width);
  const double y2 = std::max(a.y + a.height, b.y + b.height);
  return make_quad(x1, y1, x2 - x1, y2 - y1);
}

bool quad_intersects_rect(const TextQuad& q, double x1, double y1, double x2, double y2) {
  return q.x < x2 && (q.x + q.width) > x1 &&
         q.y < y2 && (q.y + q.height) > y1;
}

std::string char_to_utf8(uint32_t unicode) {
  std::string result;
  if (unicode < 0x80) {
    result += static_cast<char>(unicode);
  } else if (unicode < 0x800) {
    result += static_cast<char>(0xC0 | (unicode >> 6));
    result += static_cast<char>(0x80 | (unicode & 0x3F));
  } else if (unicode < 0x10000) {
    result += static_cast<char>(0xE0 | (unicode >> 12));
    result += static_cast<char>(0x80 | ((unicode >> 6) & 0x3F));
    result += static_cast<char>(0x80 | (unicode & 0x3F));
  } else {
    result += static_cast<char>(0xF0 | (unicode >> 18));
    result += static_cast<char>(0x80 | ((unicode >> 12) & 0x3F));
    result += static_cast<char>(0x80 | ((unicode >> 6) & 0x3F));
    result += static_cast<char>(0x80 | (unicode & 0x3F));
  }
  return result;
}

void apply_word_bounds(TextWord* word) {
  if (!word || word->chars.empty()) return;

  TextQuad bounds;
  for (const auto& ch : word->chars) {
    bounds = merge_quads(bounds, ch.quad);
  }
  word->x = bounds.x;
  word->y = bounds.y;
  word->width = bounds.width;
  word->height = bounds.height;
}

// Sort characters by geometric position (top-to-bottom, left-to-right)
void sort_chars_geometric(std::vector<TextChar>& chars) {
  std::sort(chars.begin(), chars.end(), [](const TextChar& a, const TextChar& b) {
    if (a.writing_mode == TextWritingMode::Vertical &&
        b.writing_mode == TextWritingMode::Vertical) {
      if (!approx_equal(a.x, b.x, 2.0)) {
        return a.x > b.x;  // CJK vertical columns usually read right to left.
      }
      return a.y > b.y;
    }

    // First by Y (top to bottom - note PDF coords have Y increasing upward)
    if (!approx_equal(a.y, b.y, 2.0)) {
      return a.y > b.y;  // Higher Y comes first (top of page)
    }
    // Then by X (left to right)
    return a.x < b.x;
  });
}

// Group characters into lines based on baseline alignment and horizontal proximity
std::vector<std::vector<int>> group_into_lines(
    const std::vector<TextChar>& chars,
    const TextLayoutOptions& options) {

  std::vector<std::vector<int>> lines;
  if (chars.empty()) return lines;

  std::vector<bool> assigned(chars.size(), false);

  // Process characters in geometric order
  for (size_t i = 0; i < chars.size(); ++i) {
    if (assigned[i]) continue;

    // Start a new line with this character
    std::vector<int> line;
    line.push_back(i);
    assigned[i] = true;

    const TextChar& seed = chars[i];
    double baseline = seed.writing_mode == TextWritingMode::Vertical ? seed.x : seed.y;
    double rotation = seed.rotation;
    TextWritingMode writing_mode = seed.writing_mode;

    // Calculate maximum horizontal gap (use char width as reference)
    double max_gap = std::max(seed.width, seed.height) * 10.0;

    // Find all horizontally adjacent characters on the same baseline
    bool changed = true;
    while (changed) {
      changed = false;

      for (size_t j = i + 1; j < chars.size(); ++j) {
        if (assigned[j]) continue;

        const TextChar& candidate = chars[j];

        if (candidate.writing_mode != writing_mode) {
          continue;
        }

        // Check baseline/column alignment (within tolerance)
        double candidate_baseline =
            writing_mode == TextWritingMode::Vertical ? candidate.x : candidate.y;
        if (!approx_equal(candidate_baseline, baseline, options.baseline_tolerance)) {
          continue;
        }

        // Check rotation matches (for rotated text)
        if (!approx_equal(candidate.rotation, rotation, 5.0)) {
          continue;
        }

        // Check horizontal proximity to any existing character in the line
        bool is_adjacent = false;
        for (int idx : line) {
          const TextChar& existing = chars[idx];
          double forward_gap = 0.0;
          double reverse_gap = 0.0;
          if (writing_mode == TextWritingMode::Vertical) {
            forward_gap = std::abs(candidate.y - (existing.y - candidate.height));
            reverse_gap = std::abs(existing.y - (candidate.y - existing.height));
          } else {
            forward_gap = std::abs(candidate.x - (existing.x + existing.width));
            reverse_gap = std::abs(existing.x - (candidate.x + candidate.width));
          }
          double min_gap = std::min(forward_gap, reverse_gap);

          if (min_gap < max_gap) {
            is_adjacent = true;
            break;
          }
        }

        if (is_adjacent) {
          line.push_back(j);
          assigned[j] = true;
          changed = true;
        }
      }
    }

    // Sort line characters in reading order.
    std::sort(line.begin(), line.end(), [&chars](int a, int b) {
      if (chars[a].writing_mode == TextWritingMode::Vertical &&
          chars[b].writing_mode == TextWritingMode::Vertical) {
        return chars[a].y > chars[b].y;
      }
      return chars[a].x < chars[b].x;
    });

    lines.push_back(line);
  }

  return lines;
}

// In how many quarter turns, counterclockwise, the text of @ch goes.
int quarter_turns(const TextChar& ch) {
  if (ch.writing_mode == TextWritingMode::Vertical) return 0;
  return static_cast<int>(std::lround(ch.rotation / 90.0)) & 3;
}

// @ch with its box turned back by @turn quarter turns.
TextChar turned_upright(TextChar ch, int turn) {
  const double x = ch.x, y = ch.y, w = ch.width, h = ch.height;
  if (turn == 1) {
    ch.x = y;
    ch.y = -(x + w);
  } else if (turn == 2) {
    ch.x = -(x + w);
    ch.y = -(y + h);
  } else if (turn == 3) {
    ch.x = -(y + h);
    ch.y = x;
  }
  if (turn % 2) std::swap(ch.width, ch.height);
  return ch;
}

// The space that fills the @gap behind @ch.
TextChar space_after(TextChar ch, int turn, double gap) {
  if (turn == 0) ch.x += ch.width;
  if (turn == 1) ch.y += ch.height;
  if (turn == 2) ch.x -= gap;
  if (turn == 3) ch.y -= gap;
  (turn % 2 ? ch.height : ch.width) = gap;
  ch.quad = make_quad(ch.x, ch.y, ch.width, ch.height);
  ch.unicode = ' ';
  ch.generated = true;
  return ch;
}

// A piece of a line without a gap as wide as one between columns. The box is
// turned so that text goes to the right and the next line is below.
struct Fragment {
  double x, y, width, height;
  int group;               // The line it is from
  std::vector<int> chars;  // In order
  int block = -1;          // Pieces of a line in the same block are one line
  size_t first = 0, last = 0;  // When the page draws it, see TextChar::char_index
  size_t letters = 0;
};

// Puts fragments in the order they are read in: columns of running text one
// after the other, anything else, such as tables, by rows.
class ReadingOrder {
 public:
  ReadingOrder(std::vector<Fragment>& fragments, const TextLayoutOptions& options)
      : fragments_(fragments), options_(options) {}

  std::vector<int> run() {
    std::vector<int> all(fragments_.size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    std::sort(all.begin(), all.end(), [&](int a, int b) {
      const Fragment &p = fragments_[a], &q = fragments_[b];
      return p.y != q.y ? p.y > q.y : p.x < q.x;
    });
    num_columns_ = read(all, 0);
    return std::move(order_);
  }

  int num_columns() const { return num_columns_; }

 private:
  struct Band {
    std::vector<int> crossing, left, right;  // The crossing ones are above
  };

  // The parts of @region, which goes down, between what crosses @gutter and
  // between blanks over the whole width, as for a figure.
  std::vector<Band> bands(const std::vector<int>& region, double gutter, double width) const {
    // A page number under the gutter ends the columns, but not a mark in it.
    auto crosses = [&](int i) {
      const Fragment& f = fragments_[i];
      return f.x < gutter && f.x + f.width > gutter - width;
    };
    auto is_short = [&](int i) { return fragments_[i].width < 2 * fragments_[i].height; };
    size_t first = 0, last = region.size();
    while (first < last && crosses(region[first])) ++first;
    while (last > first && crosses(region[last - 1])) --last;
    std::vector<Band> out(1);
    double bottom = fragments_[region[0]].y;
    for (size_t n = 0; n < region.size(); ++n) {
      const int i = region[n];
      const Fragment& f = fragments_[i];
      const bool blank = bottom - (f.y + f.height) > 3 * f.height;
      bottom = f.y;
      if (blank && (!out.back().left.empty() || !out.back().right.empty())) out.emplace_back();
      if (crosses(i) && (n < first || n >= last || !is_short(i))) {
        if (!out.back().left.empty() || !out.back().right.empty()) out.emplace_back();
        out.back().crossing.push_back(i);
      } else {
        (f.x + f.width / 2 < gutter - width / 2 ? out.back().left : out.back().right).push_back(i);
      }
    }
    return out;
  }

  // Whether @side has lines of running text, and not the cells of a table.
  bool is_prose(const std::vector<int>& side, size_t least) const {
    size_t wide = 0;
    for (int i : side) wide += fragments_[i].width >= 7 * fragments_[i].height;
    return wide >= least && wide * 5 >= side.size() * 2;
  }

  // With less than three lines, only if there are more columns at the gutter.
  bool has_columns(const Band& band, size_t least = 3) const {
    return is_prose(band.left, least) && is_prose(band.right, least);
  }

  // Whether @side, which goes down, looks like one box of text: lines close to
  // each other, in one piece, on a common edge or center, and mostly of letters.
  bool is_box(const std::vector<int>& side) const {
    if (side.size() < 2) return false;
    size_t letters = 0, others = 0;
    const Fragment& top = fragments_[side[0]];
    bool left = true, center = true;
    for (size_t n = 0; n < side.size(); ++n) {
      const Fragment& f = fragments_[side[n]];
      letters += f.letters;
      others += f.chars.size() - f.letters;
      left = left && std::fabs(f.x - top.x) <= 0.3 * top.height;
      center = center && std::fabs(f.x + f.width / 2 - top.x - top.width / 2) <= 0.3 * top.height;
      if (n == 0) continue;
      const double down = fragments_[side[n - 1]].y - f.y;
      if (down <= options_.baseline_tolerance || down > 2 * std::max(f.height, top.height)) {
        return false;
      }
    }
    return (left || center) && letters > 2 * others;
  }

  // Whether there are short boxes of text side by side, such as two addresses,
  // the first of them on the left. The page draws one after the other, and not
  // row by row. Lines that are level may still be names and values, unless they
  // are long.
  bool has_boxes(const Band& band) const {
    if (band.right.size() < 2 || band.right.size() > 60 || !is_box(band.left)) return false;
    auto drawn = [&](const std::vector<int>& side) {
      std::pair<size_t, size_t> range(fragments_[side[0]].first, fragments_[side[0]].last);
      for (int i : side) {
        range.first = std::min(range.first, fragments_[i].first);
        range.second = std::max(range.second, fragments_[i].last);
      }
      return range;
    };
    const auto left = drawn(band.left), right = drawn(band.right);
    if (left.second > right.first && right.second > left.first) return false;
    if (!is_prose(band.left, 2) || !is_prose(band.right, 2)) {
      size_t level = 0;
      for (int i : band.left) {
        level += std::any_of(band.right.begin(), band.right.end(), [&](int k) {
          return std::fabs(fragments_[i].y - fragments_[k].y) <= options_.baseline_tolerance;
        });
      }
      if (level * 2 > std::min(band.left.size(), band.right.size())) return false;
    }
    if (is_box(band.right)) return true;

    // There may be more than one on the right.
    for (int start : band.right) {
      Band rest;
      const double x = fragments_[start].x;
      for (int i : band.right) {
        const Fragment& f = fragments_[i];
        if (f.x + f.width <= x) rest.left.push_back(i);
        else if (f.x >= x - 0.3 * f.height) rest.right.push_back(i);
      }
      if (rest.left.size() + rest.right.size() == band.right.size() && has_boxes(rest)) return true;
    }
    return false;
  }

  // Returns the number of columns.
  int read(const std::vector<int>& region, int depth) {
    if (options_.detect_columns && depth < 8 && region.size() >= 4) {
      std::vector<double> heights;
      for (int i : region) heights.push_back(fragments_[i].height);
      std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
      const double width =
          std::max(options_.column_gap_threshold, 0.7 * heights[heights.size() / 2]);

      // Columns start where several lines do.
      std::map<long, std::pair<int, double>> starts;
      for (int i : region) {
        const double x = fragments_[i].x;
        auto& start = starts.emplace(std::lround(x), std::make_pair(0, x)).first->second;
        ++start.first;
        start.second = std::min(start.second, x);
      }
      std::vector<std::pair<int, double>> candidates;
      for (const auto& start : starts) {
        if (start.second.first >= 2) candidates.push_back(start.second);
      }
      std::sort(candidates.rbegin(), candidates.rend());
      if (candidates.size() > 40) candidates.resize(40);

      size_t best = 0;
      double gutter = 0;
      for (const auto& candidate : candidates) {
        size_t score = 0;
        for (const Band& band : bands(region, candidate.second, width)) {
          if (has_columns(band) || has_boxes(band)) score += band.left.size() + band.right.size();
        }
        if (score > best) {
          best = score;
          gutter = candidate.second;
        }
      }
      if (best) {
        int columns = 1;
        std::vector<int> rows;  // Not in columns, from one or more bands
        for (const Band& band : bands(region, gutter, width)) {
          rows.insert(rows.end(), band.crossing.begin(), band.crossing.end());
          if (has_columns(band, 1) || has_boxes(band)) {
            if (!rows.empty()) columns = std::max(columns, read(rows, depth + 1));
            rows.clear();
            const int left = read(band.left, depth + 1);
            columns = std::max(columns, left + read(band.right, depth + 1));
          } else {
            std::vector<int> rest(band.left);
            rest.insert(rest.end(), band.right.begin(), band.right.end());
            std::sort(rest.begin(), rest.end(), [&](int a, int b) {
              const Fragment &p = fragments_[a], &q = fragments_[b];
              return p.y != q.y ? p.y > q.y : p.x < q.x;
            });
            rows.insert(rows.end(), rest.begin(), rest.end());
          }
        }
        if (!rows.empty()) columns = std::max(columns, read(rows, depth + 1));
        return columns;
      }
    }
    // By rows, which may be uneven.
    const int block = blocks_++;
    for (size_t from = 0; from < region.size();) {
      size_t to = from + 1;
      while (to < region.size() && fragments_[region[from]].y - fragments_[region[to]].y <=
                                       options_.baseline_tolerance) {
        ++to;
      }
      const size_t row = order_.size();
      order_.insert(order_.end(), region.begin() + from, region.begin() + to);
      std::stable_sort(order_.begin() + row, order_.end(),
                       [&](int a, int b) { return fragments_[a].x < fragments_[b].x; });
      from = to;
    }
    for (int i : region) fragments_[i].block = block;
    return 1;
  }

  std::vector<Fragment>& fragments_;
  const TextLayoutOptions& options_;
  std::vector<int> order_;
  int blocks_ = 0;
  int num_columns_ = 1;
};

// Segment lines into words based on spacing
std::vector<TextWord> segment_into_words(
    const std::vector<TextLine>& lines,
    const TextLayoutOptions& options) {

  std::vector<TextWord> words;

  for (size_t line_idx = 0; line_idx < lines.size(); ++line_idx) {
    const TextLine& line = lines[line_idx];
    if (line.chars.empty()) continue;

    // Calculate average character spacing for this line
    double total_spacing = 0.0;
    int spacing_count = 0;

    for (size_t i = 1; i < line.chars.size(); ++i) {
      double gap = line.writing_mode == TextWritingMode::Vertical
                       ? (line.chars[i - 1].y - (line.chars[i].y + line.chars[i].height))
                       : (line.chars[i].x - (line.chars[i-1].x + line.chars[i-1].width));
      if (gap >= 0) {  // Only count positive gaps
        total_spacing += gap;
        spacing_count++;
      }
    }

    double avg_spacing = spacing_count > 0 ? total_spacing / spacing_count : 2.0;
    double word_threshold = avg_spacing * options.word_spacing_threshold;

    // Segment into words
    TextWord current_word;
    current_word.line_index = static_cast<int>(line_idx);
    current_word.writing_mode = line.writing_mode;

    for (size_t i = 0; i < line.chars.size(); ++i) {
      const TextChar& ch = line.chars[i];

      // Check if we should start a new word
      if (!current_word.chars.empty()) {
        const TextChar& prev = current_word.chars.back();
        double gap = line.writing_mode == TextWritingMode::Vertical
                         ? (prev.y - (ch.y + ch.height))
                         : (ch.x - (prev.x + prev.width));

        if (gap > word_threshold || ch.unicode == ' ') {
          // Finish current word
          if (!current_word.chars.empty()) {
            apply_word_bounds(&current_word);
            words.push_back(current_word);
          }

          // Start new word
          current_word = TextWord();
          current_word.line_index = static_cast<int>(line_idx);
          current_word.writing_mode = line.writing_mode;

          // Skip spaces
          if (ch.unicode == ' ') {
            continue;
          }
        }
      }

      current_word.chars.push_back(ch);
    }

    // Add final word
    if (!current_word.chars.empty()) {
      apply_word_bounds(&current_word);
      words.push_back(current_word);
    }
  }

  return words;
}

}  // anonymous namespace

// TextLine methods
std::string TextLine::get_text() const {
  std::string result;
  for (const auto& ch : chars) {
    if (ch.unicode < 0x80) {
      result += static_cast<char>(ch.unicode);
    } else {
      // Simple UTF-8 encoding for basic multilingual plane
      if (ch.unicode < 0x800) {
        result += static_cast<char>(0xC0 | (ch.unicode >> 6));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      } else if (ch.unicode < 0x10000) {
        result += static_cast<char>(0xE0 | (ch.unicode >> 12));
        result += static_cast<char>(0x80 | ((ch.unicode >> 6) & 0x3F));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      } else {
        result += static_cast<char>(0xF0 | (ch.unicode >> 18));
        result += static_cast<char>(0x80 | ((ch.unicode >> 12) & 0x3F));
        result += static_cast<char>(0x80 | ((ch.unicode >> 6) & 0x3F));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      }
    }
  }
  return result;
}

bool TextLine::contains_char(double char_x, double char_y, double tolerance) const {
  return char_x >= (x - tolerance) && char_x <= (x + width + tolerance) &&
         char_y >= (y - tolerance) && char_y <= (y + height + tolerance);
}

// TextWord methods
std::string TextWord::get_text() const {
  std::string result;
  for (const auto& ch : chars) {
    if (ch.unicode < 0x80) {
      result += static_cast<char>(ch.unicode);
    } else {
      // Simple UTF-8 encoding
      if (ch.unicode < 0x800) {
        result += static_cast<char>(0xC0 | (ch.unicode >> 6));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      } else if (ch.unicode < 0x10000) {
        result += static_cast<char>(0xE0 | (ch.unicode >> 12));
        result += static_cast<char>(0x80 | ((ch.unicode >> 6) & 0x3F));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      } else {
        result += static_cast<char>(0xF0 | (ch.unicode >> 18));
        result += static_cast<char>(0x80 | ((ch.unicode >> 12) & 0x3F));
        result += static_cast<char>(0x80 | ((ch.unicode >> 6) & 0x3F));
        result += static_cast<char>(0x80 | (ch.unicode & 0x3F));
      }
    }
  }
  return result;
}

// TextPage methods
std::string TextPage::get_text() const {
  std::string result;

  // Sort lines by reading order
  std::vector<const TextLine*> sorted_lines;
  for (const auto& line : lines) {
    sorted_lines.push_back(&line);
  }
  std::sort(sorted_lines.begin(), sorted_lines.end(),
            [](const TextLine* a, const TextLine* b) {
              return a->reading_order < b->reading_order;
            });

  // Concatenate line text
  for (const auto* line : sorted_lines) {
    result += line->get_text();
    result += '\n';
  }

  return result;
}

std::string TextPage::to_markdown() const {
  if (lines.empty()) return "";

  // Sort lines by reading order
  std::vector<const TextLine*> sorted_lines;
  for (const auto& line : lines) {
    sorted_lines.push_back(&line);
  }
  std::sort(sorted_lines.begin(), sorted_lines.end(),
            [](const TextLine* a, const TextLine* b) {
              return a->reading_order < b->reading_order;
            });

  // Compute body font size as the mode (most common) font size
  std::map<int, int> size_counts;
  for (const auto& ch : chars) {
    if (ch.font_size > 0) {
      int size_key = static_cast<int>(ch.font_size * 10 + 0.5);  // 0.1pt resolution
      size_counts[size_key]++;
    }
  }
  double body_font_size = 12.0;
  int max_count = 0;
  for (const auto& sc : size_counts) {
    if (sc.second > max_count) {
      max_count = sc.second;
      body_font_size = sc.first / 10.0;
    }
  }

  // Compute average line height for paragraph break detection
  double avg_line_height = 0.0;
  int line_height_count = 0;
  for (size_t i = 1; i < sorted_lines.size(); ++i) {
    double gap = std::abs(sorted_lines[i - 1]->y - sorted_lines[i]->y);
    if (gap > 0.1 && gap < body_font_size * 5) {
      avg_line_height += gap;
      line_height_count++;
    }
  }
  if (line_height_count > 0) avg_line_height /= line_height_count;
  if (avg_line_height < 1.0) avg_line_height = body_font_size * 1.2;

  std::string result;
  bool prev_was_blank = false;

  for (size_t i = 0; i < sorted_lines.size(); ++i) {
    const TextLine* line = sorted_lines[i];
    std::string text = line->get_text();

    // Trim trailing whitespace
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
      text.pop_back();
    if (text.empty()) {
      if (!prev_was_blank) result += "\n";
      prev_was_blank = true;
      continue;
    }
    prev_was_blank = false;

    // Determine dominant font size for this line
    double line_font_size = body_font_size;
    if (!line->chars.empty()) {
      // Use the font size of the first non-space character
      for (const auto& ch : line->chars) {
        if (ch.font_size > 0 && ch.unicode > 32) {
          line_font_size = ch.font_size;
          break;
        }
      }
    }

    // Heading detection: font size ratio relative to body
    double ratio = line_font_size / body_font_size;
    if (ratio >= 1.8) {
      result += "# " + text + "\n\n";
      continue;
    } else if (ratio >= 1.4) {
      result += "## " + text + "\n\n";
      continue;
    } else if (ratio >= 1.15) {
      result += "### " + text + "\n\n";
      continue;
    }

    // List detection: check for bullet or number patterns
    bool is_list = false;
    if (text.size() >= 2) {
      // Bullet patterns: "- ", "* ", "o ", bullet char
      char first = text[0];
      if ((first == '-' || first == '*') && text[1] == ' ') {
        is_list = true;
      }
      // Number patterns: "1. ", "2) ", "(a) "
      if (!is_list && std::isdigit(static_cast<unsigned char>(first))) {
        size_t j = 1;
        while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j]))) ++j;
        if (j < text.size() && (text[j] == '.' || text[j] == ')') &&
            j + 1 < text.size() && text[j + 1] == ' ') {
          is_list = true;
        }
      }
      // Unicode bullet (U+2022 = 0xE2 0x80 0xA2 in UTF-8)
      if (!is_list && text.size() >= 3 &&
          static_cast<uint8_t>(text[0]) == 0xE2 &&
          static_cast<uint8_t>(text[1]) == 0x80 &&
          static_cast<uint8_t>(text[2]) == 0xA2) {
        is_list = true;
        text = "- " + text.substr(3);
        // Trim leading space
        while (text.size() > 2 && text[2] == ' ') text.erase(2, 1);
      }
    }

    if (is_list) {
      result += text + "\n";
      continue;
    }

    // Paragraph break detection: gap > 1.5x average line height
    if (i > 0) {
      double gap = std::abs(sorted_lines[i - 1]->y - line->y);
      if (gap > avg_line_height * 1.5) {
        // Ensure previous content ends with double newline
        if (!result.empty() && result.back() != '\n') {
          result += "\n";
        }
        if (result.size() >= 2 && result[result.size() - 2] != '\n') {
          result += "\n";
        }
      }
    }

    // Regular text line - join words with space
    result += text + "\n";
  }

  return result;
}

std::string TextPage::get_text_in_rect(double x1, double y1, double x2, double y2) const {
  return select_text_in_rect(x1, y1, x2, y2).text;
}

namespace {

// Text as search compares it, and which bytes of the original each byte is from.
struct FoldedText {
  std::string text;
  std::vector<size_t> start, end;
};

uint32_t look_up(const uint32_t (*first)[2], const uint32_t (*last)[2], uint32_t c) {
  const auto* found = std::lower_bound(
      first, last, c, [](const uint32_t(&row)[2], uint32_t value) { return row[0] < value; });
  return found != last && (*found)[0] == c ? (*found)[1] : c;
}

// Stands for a hyphen at the end of a line, and the line break.
constexpr char kLineEndHyphen = '\x01';

// Whether spaces next to @c say nothing: these scripts don't put them between
// words, but titles may be spaced out, and lines end anywhere.
bool is_unspaced(uint32_t c) {
  return (c >= 0x2E80 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) ||
         (c >= 0x20000 && c < 0x40000);
}

FoldedText fold_text(const std::string& text, bool match_case) {
  static const char* const kLigatures[] = {"ff", "fi", "fl", "ffi", "ffl", "st", "st"};
  FoldedText out;
  auto add = [&out](const std::string& folded, size_t start, size_t end) {
    out.text += folded;
    out.start.resize(out.text.size(), start);
    out.end.resize(out.text.size(), end);
  };
  uint32_t before = 0;                // The last character that is not a space
  size_t space = 0, space_end = 0;    // Not yet added; none if they are the same
  bool line_break = false;            // One of these is a line break
  auto add_space = [&](uint32_t next) {
    if (space == space_end) return;
    if (before == '-' && line_break && next && out.text.size() > 1 &&
        out.text[out.text.size() - 2] != ' ') {
      out.text.back() = kLineEndHyphen;
    } else if (!is_unspaced(before) && !is_unspaced(next)) {
      add(" ", space, space_end);
    }
    space = space_end = 0;
    line_break = false;
  };
  for (size_t at = 0; at < text.size();) {
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    size_t size = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    size = std::min(size, text.size() - at);
    uint32_t c = size == 1 ? lead : lead & (0x7Fu >> size);
    for (size_t i = 1; i < size; ++i) {
      c = c << 6 | (static_cast<unsigned char>(text[at + i]) & 0x3F);
    }
    const size_t start = at;
    at += size;
    if (c == 0xAD) {  // a soft hyphen: only matters at the end of a line
      if (at < text.size() && text[at] == '\n') ++at;
      continue;
    }
    c = look_up(std::begin(kSearchSame), std::end(kSearchSame), c);
    if (c <= ' ') {
      if (space == space_end) space = start;
      space_end = at;
      line_break |= c == '\n';
      continue;
    }
    add_space(c);
    before = c;
    if (c >= 0xFB00 && c <= 0xFB06) {
      add(kLigatures[c - 0xFB00], start, at);
    } else {
      if (!match_case) c = look_up(std::begin(kSearchLower), std::end(kSearchLower), c);
      add(char_to_utf8(c), start, at);
    }
  }
  add_space(0);
  return out;
}

}  // namespace

std::vector<TextMatch> TextPage::find_matches(const std::string& search_term,
                                              bool match_case) const {
  std::vector<TextMatch> matches;
  const std::string term = fold_text(search_term, match_case).text;
  if (term.empty()) return matches;
  const FoldedText page = fold_text(get_text(), match_case);
  const std::string& text = page.text;
  for (size_t from = 0; (from = text.find(term[0], from)) != std::string::npos;) {
    size_t at = from, matched = 0;
    while (matched < term.size() && at < text.size()) {
      if (text[at] == term[matched]) {
        ++matched;
        ++at;
      } else if (text[at] == kLineEndHyphen) {
        // It may be part of the word, or only there for the line break.
        matched += term[matched] == '-';
        ++at;
      } else {
        break;
      }
    }
    if (matched < term.size()) {
      ++from;
      continue;
    }
    matches.push_back({page.start[from], page.end[at - 1] - page.start[from]});
    from = at;
  }
  return matches;
}

std::vector<int> TextPage::find_text(const std::string& search_term) const {
  std::vector<int> results;

  std::string page_text = get_text();

  // Simple substring search
  size_t pos = 0;
  while ((pos = page_text.find(search_term, pos)) != std::string::npos) {
    results.push_back(static_cast<int>(pos));
    pos++;
  }

  return results;
}
TextSelectionResult TextPage::select_text_range(size_t start, size_t length) const {
  TextSelectionResult selection;
  selection.start = start;
  selection.length = length;
  if (length == 0) {
    return selection;
  }

  const size_t end = start + length;
  TextSelectionSegment current;
  bool have_current = false;

  std::vector<const TextLine*> sorted_lines;
  for (const auto& line : lines) sorted_lines.push_back(&line);
  std::sort(sorted_lines.begin(), sorted_lines.end(), [](const TextLine* a, const TextLine* b) {
    return a->reading_order < b->reading_order;
  });

  for (const auto* line_ptr : sorted_lines) {
    const TextLine& line = *line_ptr;
    for (const auto& ch : line.chars) {
      const std::string utf8 = char_to_utf8(ch.unicode);
      const size_t char_start = ch.char_index;
      const size_t char_end = ch.char_index + utf8.size();
      if (char_end <= start || char_start >= end) {
        continue;
      }

      selection.text += utf8;
      selection.bounds = merge_quads(selection.bounds, ch.quad);

      const bool same_segment =
          have_current &&
          current.line_index == ch.line_index &&
          current.writing_mode == ch.writing_mode;
      if (!same_segment) {
        if (have_current) {
          selection.segments.push_back(current);
        }
        current = TextSelectionSegment();
        current.start = char_start;
        current.line_index = ch.line_index;
        current.writing_mode = ch.writing_mode;
        current.quad = ch.quad;
        have_current = true;
      } else {
        current.quad = merge_quads(current.quad, ch.quad);
      }

      current.length = (char_end > current.start) ? (char_end - current.start) : current.length;
      current.text += utf8;
    }

    if (have_current && !current.text.empty()) {
      selection.segments.push_back(current);
      current = TextSelectionSegment();
      have_current = false;
    }
  }

  if (have_current) {
    selection.segments.push_back(current);
  }
  return selection;
}

TextSelectionResult TextPage::select_text_in_rect(double x1, double y1, double x2, double y2) const {
  if (x1 > x2) std::swap(x1, x2);
  if (y1 > y2) std::swap(y1, y2);

  TextSelectionResult selection;
  bool started = false;
  size_t last_end = 0;

  std::vector<const TextLine*> sorted_lines;
  for (const auto& line : lines) sorted_lines.push_back(&line);
  std::sort(sorted_lines.begin(), sorted_lines.end(), [](const TextLine* a, const TextLine* b) {
    return a->reading_order < b->reading_order;
  });

  for (const auto* line_ptr : sorted_lines) {
    const TextLine& line = *line_ptr;
    TextSelectionSegment segment;
    bool have_segment = false;

    for (const auto& ch : line.chars) {
      if (!quad_intersects_rect(ch.quad, x1, y1, x2, y2)) {
        continue;
      }

      const std::string utf8 = char_to_utf8(ch.unicode);
      if (!started) {
        selection.start = ch.char_index;
        started = true;
      }
      last_end = ch.char_index + utf8.size();
      selection.text += utf8;
      selection.bounds = merge_quads(selection.bounds, ch.quad);

      if (!have_segment) {
        segment.start = ch.char_index;
        segment.line_index = ch.line_index;
        segment.writing_mode = ch.writing_mode;
        segment.quad = ch.quad;
        have_segment = true;
      } else {
        segment.quad = merge_quads(segment.quad, ch.quad);
      }
      segment.length = last_end - segment.start;
      segment.text += utf8;
    }

    if (have_segment) {
      selection.segments.push_back(segment);
      selection.text += '\n';
      last_end += 1;
    }
  }

  if (!selection.text.empty() && selection.text.back() == '\n') {
    selection.text.pop_back();
  }
  if (started && last_end > selection.start) {
    selection.length = last_end - selection.start;
  }
  return selection;
}

const TextChar* TextPage::hit_test(double x, double y) const {
  const TextChar* closest = nullptr;
  double closest_distance = std::numeric_limits<double>::infinity();
  for (const auto& ch : chars) {
    if (point_in_quad(ch.quad, x, y)) return &ch;
    const double dx = std::max({ch.quad.x - x, 0.0,
                                x - (ch.quad.x + ch.quad.width)});
    const double dy = std::max({ch.quad.y - y, 0.0,
                                y - (ch.quad.y + ch.quad.height)});
    const double d = std::sqrt(dx * dx + dy * dy);
    const double tolerance = std::max(4.0, ch.font_size * 0.5);
    if (d <= tolerance && d < closest_distance) {
      closest = &ch;
      closest_distance = d;
    }
  }
  return closest;
}

// Main API implementation
std::unique_ptr<TextPage> extract_text_layout_with_collector(
    const std::vector<TextChar>& input_chars,
    double page_width,
    double page_height,
    const TextLayoutOptions& options) {

  auto page = std::unique_ptr<TextPage>(new TextPage());
  page->chars = input_chars;
  page->page_width = page_width;
  page->page_height = page_height;

  for (auto& ch : page->chars) {
    if (ch.quad.width <= 0.0 && ch.quad.height <= 0.0) {
      ch.quad = make_quad(ch.x, ch.y, ch.width, ch.height);
    }
  }

  if (page->chars.empty()) {
    return page;
  }

  // Step 1: Take the text of each direction on its own, turned so that it goes
  // to the right. That with the most characters is read first.
  struct Direction {
    int turn;
    bool vertical;
    std::vector<size_t> chars;
  };
  std::vector<Direction> directions;
  for (int turn = 0; turn < 4; ++turn) directions.push_back({turn, false, {}});
  directions.push_back({0, true, {}});
  for (size_t i = 0; i < page->chars.size(); ++i) {
    const TextChar& ch = page->chars[i];
    const bool vertical = ch.writing_mode == TextWritingMode::Vertical;
    directions[vertical ? 4 : quarter_turns(ch)].chars.push_back(i);
  }
  std::stable_sort(directions.begin(), directions.end(),
                   [](const Direction& a, const Direction& b) {
                     return a.chars.size() > b.chars.size();
                   });

  page->num_columns = 1;
  for (const Direction& direction : directions) {
    if (direction.chars.empty()) continue;
    std::vector<TextChar> upright, sorted_chars;
    for (size_t i : direction.chars) {
      upright.push_back(turned_upright(page->chars[i], direction.turn));
      upright.back().char_index = i;
    }
    sort_chars_geometric(upright);
    for (const TextChar& ch : upright) sorted_chars.push_back(page->chars[ch.char_index]);

    // Step 2: Group into lines, and split those where there may be columns.
    std::vector<Fragment> fragments;
    int group_number = 0;
    for (const auto& group : group_into_lines(upright, options)) {
      const TextChar& seed = upright[group.front()];
      double end = 0;
      bool open = false;
      for (int idx : group) {
        const TextChar& ch = upright[idx];
        // A vertical line starts at its top, and the next is to its left.
        const double x = direction.vertical ? -(ch.y + ch.height) : ch.x;
        const double width = direction.vertical ? ch.height : ch.width;
        const double height = direction.vertical ? ch.width : ch.height;
        const bool blank = ch.unicode == ' ' || ch.unicode == 0x3000;
        if (blank && open) {
          fragments.back().chars.push_back(idx);
          continue;
        }
        if (!open || x - end >= options.column_gap_threshold) {
          fragments.push_back({x, direction.vertical ? seed.x : seed.y, 0, 0, group_number, {}});
          end = x;
        }
        open = true;
        Fragment& fragment = fragments.back();
        fragment.first = fragment.chars.empty() ? ch.char_index
                                                : std::min<size_t>(fragment.first, ch.char_index);
        fragment.letters += ch.unicode >= 0x80 || std::isalpha(static_cast<int>(ch.unicode));
        fragment.last = std::max<size_t>(fragment.last, ch.char_index);
        fragment.chars.push_back(idx);
        end = std::max(end, x + width);
        fragment.width = end - fragment.x;
        fragment.height = std::max(fragment.height, height);
      }
      ++group_number;
    }

    // Step 3: Find the reading order.
    ReadingOrder reading_order(fragments, options);
    const std::vector<int> order = reading_order.run();
    page->num_columns = std::max(page->num_columns, reading_order.num_columns());

    // Step 4: Create TextLine objects
    for (size_t at = 0; at < order.size();) {
      const Fragment& start = fragments[order[at]];
      std::vector<int> members;
      while (at < order.size() && fragments[order[at]].group == start.group &&
             fragments[order[at]].block == start.block) {
        const std::vector<int>& more = fragments[order[at++]].chars;
        members.insert(members.end(), more.begin(), more.end());
      }

    TextLine line;

    int last = -1;
    for (int idx : members) {
      const TextChar& ch = upright[idx];
      if (last >= 0 && ch.writing_mode == TextWritingMode::Horizontal) {
        const TextChar& before = upright[last];
        // Bold may be made by drawing the same twice, slightly apart.
        if (ch.unicode == before.unicode && ch.unicode != ' ' &&
            std::fabs(ch.x - before.x) < 0.2 * ch.width) {
          continue;
        }
        // A gap of this size is a space, even if none was drawn.
        const double end = before.x + before.width;
        const double gap = ch.x - end;
        if (gap > 0.15 * std::min(ch.height, before.height) && ch.unicode != ' ' &&
            before.unicode != ' ' && ch.unicode != 0x3000 && before.unicode != 0x3000) {
          line.chars.push_back(space_after(sorted_chars[last], quarter_turns(ch), gap));
        }
      }
      line.chars.push_back(sorted_chars[idx]);
      last = idx;
    }

    if (!line.chars.empty()) {
      // Calculate line bounds
      TextQuad bounds;
      for (const auto& ch : line.chars) {
        bounds = merge_quads(bounds, ch.quad);
      }
      line.x = bounds.x;
      line.y = bounds.y;
      line.baseline = line.chars.front().writing_mode == TextWritingMode::Vertical
                          ? line.chars.front().x
                          : line.chars.front().y;
      line.rotation = line.chars.front().rotation;
      line.writing_mode = line.chars.front().writing_mode;
      line.width = bounds.width;
      line.height = bounds.height;

      line.reading_order = static_cast<int>(page->lines.size());
      page->lines.push_back(line);
      }
    }
  }

  // Step 5: Segment into words
  page->words = segment_into_words(page->lines, options);

  // Step 6: Update char indices with line assignments.
  for (size_t line_idx = 0; line_idx < page->lines.size(); ++line_idx) {
    for (auto& ch : page->lines[line_idx].chars) {
      ch.line_index = static_cast<int>(line_idx);
    }
  }

  size_t text_index = 0;
  std::vector<size_t> line_order(page->lines.size());
  for (size_t i = 0; i < line_order.size(); ++i) {
    line_order[i] = i;
  }
  std::sort(line_order.begin(), line_order.end(), [&](size_t a, size_t b) {
    return page->lines[a].reading_order < page->lines[b].reading_order;
  });

  std::vector<TextChar> reading_chars;
  for (size_t li : line_order) {
    for (auto& ch : page->lines[li].chars) {
      ch.char_index = text_index;
      text_index += char_to_utf8(ch.unicode).size();
      reading_chars.push_back(ch);
    }
    text_index += 1;  // newline inserted by get_text()
  }
  page->chars = std::move(reading_chars);

  return page;
}

// Character collector for extracting positioned characters from content streams
class CharacterCollector {
public:
  CharacterCollector(const Pdf& pdf, const Page& page)
      : pdf_(pdf), page_(page) {}

  std::vector<TextChar> collect_characters() {
    PageContent content = page_.load_contents(pdf_);
    if (!content.success) {
      return chars_;
    }

    text_state_.reset();
    process_content_stream(content.data, page_);
    return chars_;
  }

private:
  const Pdf& pdf_;
  const Page& page_;
  TextState text_state_;
  std::vector<TextChar> chars_;

  // The transformation from user space to the page, and what q saves.
  double ctm_[6] = {1, 0, 0, 1, 0, 0};
  struct SavedState {
    double ctm[6];
    TextState text;
  };
  std::vector<SavedState> saved_;
  // Whose resources names refer to: the page or a form in it.
  const Page* scope_ = nullptr;
  std::map<uint32_t, std::unique_ptr<Page>> forms_;
  std::vector<std::unique_ptr<Page>> direct_forms_;
  int depth_ = 0;
  int forms_drawn_ = 0;

  // @out = @first, then @then.
  static void concat(const double* first, const double* then, double* out) {
    const double m[6] = {first[0] * then[0] + first[1] * then[2],
                         first[0] * then[1] + first[1] * then[3],
                         first[2] * then[0] + first[3] * then[2],
                         first[2] * then[1] + first[3] * then[3],
                         first[4] * then[0] + first[5] * then[2] + then[4],
                         first[4] * then[1] + first[5] * then[3] + then[5]};
    std::copy(m, m + 6, out);
  }

  void process_content_stream(const std::vector<uint8_t>& data, const Page& scope) {
    const Page* outer = scope_;
    scope_ = &scope;
    ++depth_;
    std::string content(data.begin(), data.end());
    std::vector<std::string> tokens = tokenize_content(content);
    std::vector<std::string> operand_stack;

    for (const auto& token : tokens) {
      if (is_operator(token)) {
        execute_operator(token, operand_stack);
        operand_stack.clear();
      } else {
        operand_stack.push_back(token);
      }
    }
    --depth_;
    scope_ = outer;
  }

  Value resolved(const Value& value) const {
    if (value.type != Value::REFERENCE) return value;
    ResolvedObject object =
        resolve_reference(pdf_, value.ref_object_number, value.ref_generation_number);
    return object.success ? object.value : Value();
  }

  // The text of a form drawn with Do.
  void draw_form(const std::string& name) {
    if (depth_ > 12 || ++forms_drawn_ > 5000) return;
    const auto xobjects = scope_->resources.find("XObject");
    if (xobjects == scope_->resources.end()) return;
    const Value names = resolved(xobjects->second);
    const auto entry = names.dict.find(name);
    if (names.type != Value::DICTIONARY || entry == names.dict.end()) return;
    const Value form = resolved(entry->second);
    if (form.type != Value::STREAM) return;
    const Dictionary& dict = form.stream.dict;
    const auto subtype = dict.find("Subtype");
    if (subtype == dict.end() || subtype->second.name != "Form") return;
    const DecodedStream content = decode_stream(pdf_, form);
    if (!content.success) return;

    const Page* scope = nullptr;
    const auto resources = dict.find("Resources");
    if (resources == dict.end()) {
      scope = scope_;
    } else {
      std::unique_ptr<Page> own;
      const uint32_t number =
          entry->second.type == Value::REFERENCE ? entry->second.ref_object_number : 0;
      const auto known = forms_.find(number);
      if (number && known != forms_.end()) {
        scope = known->second.get();
      } else {
        own.reset(new Page());
        own->resources = resolved(resources->second).dict;
        scope = own.get();
        if (number) {
          forms_[number] = std::move(own);
        } else {
          direct_forms_.push_back(std::move(own));
        }
      }
    }

    const SavedState before = save_state();
    const size_t saved = saved_.size();
    const auto matrix = dict.find("Matrix");
    if (matrix != dict.end()) {
      const Value values = resolved(matrix->second);
      if (values.type == Value::ARRAY && values.array.size() >= 6) {
        double m[6];
        for (int i = 0; i < 6; ++i) m[i] = resolved(values.array[i]).number;
        concat(m, ctm_, ctm_);
      }
    }
    process_content_stream(content.data, *scope);
    saved_.resize(std::min(saved, saved_.size()));
    restore_state(before);
  }

  SavedState save_state() const {
    SavedState state;
    std::copy(ctm_, ctm_ + 6, state.ctm);
    state.text = text_state_;
    return state;
  }

  void restore_state(const SavedState& state) {
    std::copy(state.ctm, state.ctm + 6, ctm_);
    text_state_ = state.text;
  }

  std::vector<std::string> tokenize_content(const std::string& content) {
    std::vector<std::string> tokens;
    size_t pos = 0;

    while (pos < content.size()) {
      while (pos < content.size() && is_space(content[pos])) {
        pos++;
      }
      if (pos >= content.size()) break;

      if (content[pos] == '%') {
        while (pos < content.size() && content[pos] != '\r' && content[pos] != '\n') pos++;
      } else if (content[pos] == '(') {
        std::string str = "(";
        pos++;
        int paren_depth = 1;
        while (pos < content.size() && paren_depth > 0) {
          if (content[pos] == '\\' && pos + 1 < content.size()) {
            str += content[pos++];
            str += content[pos++];
          } else if (content[pos] == '(') {
            paren_depth++;
            str += content[pos++];
          } else if (content[pos] == ')') {
            paren_depth--;
            str += content[pos++];
          } else {
            str += content[pos++];
          }
        }
        tokens.push_back(str);
      } else if (content[pos] == '<' && pos + 1 < content.size() && content[pos + 1] == '<') {
        tokens.push_back("<<");
        pos += 2;
      } else if (content[pos] == '>' && pos + 1 < content.size() && content[pos + 1] == '>') {
        tokens.push_back(">>");
        pos += 2;
      } else if (content[pos] == '<') {
        std::string hex = "<";
        pos++;
        while (pos < content.size() && content[pos] != '>') {
          hex += content[pos++];
        }
        if (pos < content.size()) {
          hex += content[pos++];
        }
        tokens.push_back(hex);
      } else if (content[pos] == '[') {
        const size_t start = pos;
        skip_array(content, &pos);
        tokens.push_back(content.substr(start, pos - start));
      } else if (content[pos] == '/') {
        std::string name = "/";
        pos++;
        while (pos < content.size() && is_regular(content[pos])) {
          name += content[pos++];
        }
        tokens.push_back(name);
      } else if (is_regular(content[pos])) {
        std::string token;
        while (pos < content.size() && is_regular(content[pos])) {
          token += content[pos++];
        }
        tokens.push_back(token);
        if (token == "ID") {
          // The data of an inline image, up to an EI between spaces.
          while ((pos = content.find("EI", pos)) != std::string::npos &&
                 !(is_space(content[pos - 1]) &&
                   (pos + 2 >= content.size() || is_space(content[pos + 2])))) {
            pos += 2;
          }
          if (pos == std::string::npos) break;
          pos += 2;
        }
      } else {
        pos++;  // a stray delimiter
      }
    }
    return tokens;
  }

  static bool is_space(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
  }

  static bool is_regular(char c) {
    return !is_space(c) && std::strchr("()<>[]{}/%", c) == nullptr;
  }

  // Move past the array that starts at @pos.
  static void skip_array(const std::string& content, size_t* pos) {
    int depth = 0;
    size_t at = *pos;
    while (at < content.size()) {
      const char c = content[at++];
      if (c == '[') {
        ++depth;
      } else if (c == ']') {
        if (--depth == 0) break;
      } else if (c == '(') {
        for (int parens = 1; at < content.size() && parens > 0; ++at) {
          if (content[at] == '\\') {
            ++at;
          } else if (content[at] == '(') {
            ++parens;
          } else if (content[at] == ')') {
            --parens;
          }
        }
      }
    }
    *pos = std::min(at, content.size());
  }

  bool is_operator(const std::string& token) {
    const char c = token[0];
    return c != '/' && c != '(' && c != '<' && c != '>' && c != '[' && c != '+' &&
           c != '-' && c != '.' && !(c >= '0' && c <= '9') && token != "true" &&
           token != "false" && token != "null";
  }

  void execute_operator(const std::string& op, const std::vector<std::string>& operands) {
    if (op == "q") {
      if (saved_.size() < 10000) saved_.push_back(save_state());
    } else if (op == "Q") {
      if (!saved_.empty()) {
        restore_state(saved_.back());
        saved_.pop_back();
      }
    } else if (op == "cm" && operands.size() >= 6) {
      double m[6];
      for (int i = 0; i < 6; i++) m[i] = parse_number(operands[i]);
      concat(m, ctm_, ctm_);
    } else if (op == "Do" && operands.size() >= 1 && operands[0][0] == '/') {
      draw_form(operands[0].substr(1));
    } else if (op == "BT") {
      const double identity[6] = {1, 0, 0, 1, 0, 0};
      std::copy(identity, identity + 6, text_state_.text_matrix);
      std::copy(identity, identity + 6, text_state_.line_matrix);
    } else if (op == "ET") {
      // End text block
    } else if (op == "Td" && operands.size() >= 2) {
      double tx = parse_number(operands[0]);
      double ty = parse_number(operands[1]);
      text_state_.line_matrix[4] += tx * text_state_.line_matrix[0] + ty * text_state_.line_matrix[2];
      text_state_.line_matrix[5] += tx * text_state_.line_matrix[1] + ty * text_state_.line_matrix[3];
      std::copy(text_state_.line_matrix, text_state_.line_matrix + 6, text_state_.text_matrix);
    } else if (op == "TD" && operands.size() >= 2) {
      double tx = parse_number(operands[0]);
      double ty = parse_number(operands[1]);
      text_state_.leading = -ty;
      text_state_.line_matrix[4] += tx * text_state_.line_matrix[0] + ty * text_state_.line_matrix[2];
      text_state_.line_matrix[5] += tx * text_state_.line_matrix[1] + ty * text_state_.line_matrix[3];
      std::copy(text_state_.line_matrix, text_state_.line_matrix + 6, text_state_.text_matrix);
    } else if (op == "Tm" && operands.size() >= 6) {
      for (int i = 0; i < 6; i++) {
        text_state_.text_matrix[i] = parse_number(operands[i]);
      }
      std::copy(text_state_.text_matrix, text_state_.text_matrix + 6, text_state_.line_matrix);
    } else if (op == "T*") {
      text_state_.line_matrix[4] -= text_state_.leading * text_state_.line_matrix[2];
      text_state_.line_matrix[5] -= text_state_.leading * text_state_.line_matrix[3];
      std::copy(text_state_.line_matrix, text_state_.line_matrix + 6, text_state_.text_matrix);
    } else if (op == "Tj" && operands.size() >= 1) {
      extract_characters_from_string(operands[0]);
    } else if (op == "TJ" && operands.size() >= 1) {
      extract_characters_from_array(operands[0]);
    } else if (op == "'" && operands.size() >= 1) {
      execute_operator("T*", {});
      execute_operator("Tj", operands);
    } else if (op == "\"" && operands.size() >= 3) {
      text_state_.word_spacing = parse_number(operands[0]);
      text_state_.char_spacing = parse_number(operands[1]);
      execute_operator("T*", {});
      execute_operator("Tj", {operands[2]});
    } else if (op == "Tc" && operands.size() >= 1) {
      text_state_.char_spacing = parse_number(operands[0]);
    } else if (op == "Tw" && operands.size() >= 1) {
      text_state_.word_spacing = parse_number(operands[0]);
    } else if (op == "Tz" && operands.size() >= 1) {
      text_state_.horizontal_scaling = parse_number(operands[0]);
    } else if (op == "TL" && operands.size() >= 1) {
      text_state_.leading = parse_number(operands[0]);
    } else if (op == "Tf" && operands.size() >= 2) {
      text_state_.font_name = operands[0];
      text_state_.font_size = parse_number(operands[1]);
      std::string font_name = text_state_.font_name.substr(1);
      text_state_.current_font = scope_->get_font(font_name, pdf_);
    } else if (op == "Tr" && operands.size() >= 1) {
      int mode = static_cast<int>(parse_number(operands[0]));
      if (mode >= 0 && mode <= 7) {
        text_state_.render_mode = static_cast<TextRenderingMode>(mode);
      }
    } else if (op == "Ts" && operands.size() >= 1) {
      text_state_.text_rise = parse_number(operands[0]);
    }
  }

  // The characters that the /ToUnicode of a simple font gives for a code.
  std::vector<uint32_t> known_characters(uint32_t code) const {
    const std::vector<uint32_t>* sequence = nullptr;
    if (try_map_tounicode_sequence(code, text_state_.current_font, &sequence)) return *sequence;
    uint32_t unicode = 0;
    if (try_map_tounicode(code, text_state_.current_font, &unicode)) return {unicode};
    return {};
  }

  void extract_characters_from_string(const std::string& str) {
    std::string raw = decode_pdf_string_raw(str);

    const Type0Font* composite = as_type0_font(text_state_.current_font);
    for (size_t i = 0; i < raw.size(); ) {
      // Extract character code (single or multi-byte)
      uint32_t char_code = static_cast<uint8_t>(raw[i]);
      size_t code_len = 1;
      std::vector<uint32_t> characters;

      if (composite) {
        const CompositeCode code = CompositeCode::at(*composite, raw, i);
        code_len = code.length;
        characters = code.characters(*composite);
        if (characters.empty()) characters.push_back(map_to_unicode(code.code));
        char_code = code.cid;  // The widths and the rest go by glyph.
      } else {
        characters = known_characters(char_code);
        if (characters.empty()) characters.push_back(map_to_unicode(char_code));
      }

      const uint32_t unicode = characters[0];
      const Type0Font* type0_font = as_type0_font(text_state_.current_font);
      const bool is_vertical = type0_font && type0_font->is_vertical;

      // Create TextChar
      TextChar ch;
      ch.unicode = unicode;
      double to_page[6];
      concat(text_state_.text_matrix, ctm_, to_page);
      ch.font_size = text_state_.font_size *
                     std::sqrt(std::fabs(ctm_[0] * ctm_[3] - ctm_[1] * ctm_[2]));
      ch.font_name = text_state_.font_name.empty() ? "Unknown" : text_state_.font_name.substr(1);
      ch.char_spacing = text_state_.char_spacing;
      ch.word_spacing = text_state_.word_spacing;
      std::copy(to_page, to_page + 6, ch.matrix);
      ch.rotation = calculate_rotation(ch.matrix);
      ch.writing_mode = is_vertical ? TextWritingMode::Vertical : TextWritingMode::Horizontal;

      // Get character width from font
      double char_width = get_char_width(char_code);
      if (is_vertical) {
        double v_x = 0.0;
        double v_y = type0_font ? type0_font->default_v_y : 880.0;
        double w1_y = type0_font ? type0_font->default_w1_y : -1000.0;
        if (type0_font) {
          auto vm_it = type0_font->cid_vertical_metrics.find(char_code);
          if (vm_it != type0_font->cid_vertical_metrics.end()) {
            w1_y = vm_it->second.w1_y;
            v_x = vm_it->second.v_x;
            v_y = vm_it->second.v_y;
          }
        }

        const double glyph_w = text_state_.font_size;
        const double glyph_h = std::max(text_state_.font_size,
                                        std::abs(w1_y) * text_state_.font_size * 0.001);
        const double local_x = v_x * text_state_.font_size * 0.001 - glyph_w * 0.5;
        const double local_y = v_y * text_state_.font_size * 0.001 - glyph_h;
        ch.quad = make_transformed_quad(to_page[4], to_page[5],
                                        local_x, local_y + text_state_.text_rise,
                                        glyph_w, glyph_h, to_page);
        ch.x = ch.quad.x;
        ch.y = ch.quad.y;
        ch.width = ch.quad.width;
        ch.height = ch.quad.height;
      } else {
        const double glyph_width = char_width * text_state_.font_size * 0.001;

        // Apply horizontal scaling
        const double scaled_width = glyph_width * text_state_.horizontal_scaling / 100.0;
        ch.quad = make_transformed_quad(to_page[4], to_page[5],
                                        0.0, text_state_.text_rise, scaled_width,
                                        text_state_.font_size, to_page);
        ch.x = ch.quad.x;
        ch.y = ch.quad.y;
        ch.width = ch.quad.width;
        ch.height = ch.quad.height;
      }

      // One glyph may stand for several characters, which share its box.
      const size_t parts = is_vertical ? 1 : characters.size();
      for (size_t part = 0; part < parts; ++part) {
        TextChar one = ch;
        one.unicode = characters[part];
        if (parts > 1) {
          const double width = char_width * text_state_.font_size * 0.001 *
                               text_state_.horizontal_scaling / 100.0 / parts;
          one.quad = make_transformed_quad(to_page[4], to_page[5], width * part,
                                           text_state_.text_rise, width,
                                           text_state_.font_size, to_page);
          one.x = one.quad.x;
          one.y = one.quad.y;
          one.width = one.quad.width;
          one.height = one.quad.height;
        }
        chars_.push_back(one);
      }

      // Advance text matrix
      if (is_vertical) {
        double w1_y = type0_font ? type0_font->default_w1_y : -1000.0;
        if (type0_font) {
          auto vm_it = type0_font->cid_vertical_metrics.find(char_code);
          if (vm_it != type0_font->cid_vertical_metrics.end()) {
            w1_y = vm_it->second.w1_y;
          }
        }
        double ty = w1_y * text_state_.font_size * 0.001 - text_state_.char_spacing;
        text_state_.text_matrix[4] += ty * text_state_.text_matrix[2];
        text_state_.text_matrix[5] += ty * text_state_.text_matrix[3];
      } else {
        double tx = char_width * text_state_.font_size * 0.001 + text_state_.char_spacing;
        if (code_len == 1 && char_code == 32) {
          tx += text_state_.word_spacing;
        }
        tx *= text_state_.horizontal_scaling / 100.0;
        text_state_.text_matrix[4] += tx * text_state_.text_matrix[0];
        text_state_.text_matrix[5] += tx * text_state_.text_matrix[1];
      }

      i += code_len;
    }
  }

  void extract_characters_from_array(const std::string& array_str) {
    if (array_str.front() != '[' || array_str.back() != ']') return;

    std::string content = array_str.substr(1, array_str.size() - 2);
    std::vector<std::string> elements = parse_array_elements(content);

    for (const auto& elem : elements) {
      if (elem.front() == '(' || elem.front() == '<') {
        extract_characters_from_string(elem);
      } else {
        // Numeric adjustment - adjust text matrix
        double adjustment = parse_number(elem);
        const Type0Font* type0_font = as_type0_font(text_state_.current_font);
        if (type0_font && type0_font->is_vertical) {
          double ty = -adjustment * text_state_.font_size / 1000.0;
          text_state_.text_matrix[4] += ty * text_state_.text_matrix[2];
          text_state_.text_matrix[5] += ty * text_state_.text_matrix[3];
        } else {
          double tx = -adjustment * text_state_.font_size * text_state_.horizontal_scaling / 100000.0;
          text_state_.text_matrix[4] += tx * text_state_.text_matrix[0];
          text_state_.text_matrix[5] += tx * text_state_.text_matrix[1];
        }
      }
    }
  }

  std::vector<std::string> parse_array_elements(const std::string& content) {
    std::vector<std::string> elements;
    size_t pos = 0;

    while (pos < content.size()) {
      while (pos < content.size() && is_space(content[pos])) pos++;
      if (pos >= content.size()) break;

      if (content[pos] == '(') {
        size_t start = pos++;
        int depth = 1;
        while (pos < content.size() && depth > 0) {
          if (content[pos] == '\\' && pos + 1 < content.size()) {
            pos += 2;
          } else if (content[pos] == '(') {
            depth++;
            pos++;
          } else if (content[pos] == ')') {
            depth--;
            pos++;
          } else {
            pos++;
          }
        }
        elements.push_back(content.substr(start, pos - start));
      } else if (content[pos] == '<') {
        size_t start = pos++;
        while (pos < content.size() && content[pos] != '>') pos++;
        if (pos < content.size()) pos++;
        elements.push_back(content.substr(start, pos - start));
      } else {
        size_t start = pos;
        while (pos < content.size() && is_regular(content[pos])) pos++;
        if (pos == start) {
          pos++;  // a stray delimiter
          continue;
        }
        elements.push_back(content.substr(start, pos - start));
      }
    }
    return elements;
  }

  uint32_t map_to_unicode(uint32_t char_code) {
    if (!text_state_.current_font) {
      return char_code < 128 ? char_code : '?';
    }
    // Full PDF code->Unicode resolution (ToUnicode CMap, Adobe-Japan1 CID,
    // /Encoding /Differences glyph names, WinAnsi/MacRoman/Symbol bases),
    // shared with the rendering backends for consistent extraction.
    return map_char_to_unicode(text_state_.current_font, char_code);
  }

  // The width in the standard font that stands in for one without /Widths.
  double standard_width(const BaseFont& font, uint32_t char_code) {
    const uint32_t flags =
        font.descriptor ? static_cast<uint32_t>(font.descriptor->flags) : 0;
    const int face = npdf_fallback_font_match(font.base_font.c_str(), flags, 0, 0);
    if (face >= NPDF_FACE_SYMBOL) return 500.0;
    if (face >= NPDF_FACE_MONO) return 600.0;
    // Slanted sans is as wide as upright.
    const int column =
        1 + (face >= NPDF_FACE_SERIF ? 2 + (face - NPDF_FACE_SERIF) : face % 2);
    const uint32_t unicode = map_to_unicode(char_code);
    const auto* end = std::end(kStdWidths);
    const auto* row = std::lower_bound(
        std::begin(kStdWidths), end, unicode,
        [](const uint16_t(&r)[7], uint32_t value) { return r[0] < value; });
    return row != end && (*row)[0] == unicode ? (*row)[column] : 500.0;
  }

  double get_char_width(uint32_t char_code) {
    if (!text_state_.current_font) {
      return 500.0;  // Default width
    }

    const BaseFont* font = text_state_.current_font;

    // For Type0 fonts, check CID widths
    if (font->subtype == "Type0") {
      const Type0Font* type0 = as_type0_font(font);
      if (type0) {
        auto it = type0->cid_widths.find(char_code);
        if (it != type0->cid_widths.end()) {
          return static_cast<double>(it->second);
        }
        return static_cast<double>(type0->default_width);
      }
    }

    // Check widths array for simple fonts
    if (!font->widths.empty() && char_code >= font->first_char) {
      size_t index = char_code - font->first_char;
      if (index < font->widths.size()) {
        const Type3Font* type3 = as_type3_font(font);
        const double unit =
            type3 && !type3->font_matrix.empty() ? type3->font_matrix[0] * 1000.0 : 1.0;
        return font->widths[index] * unit;
      }
    }

    if (font->widths.empty() && font->subtype != "Type0" &&
        font->subtype != "Type3") {
      return standard_width(*font, char_code);
    }
    return 500.0;  // Fallback
  }

  std::string decode_pdf_string_raw(const std::string& str) {
    if (str.empty()) return "";

    if (str[0] == '(') {
      std::string result = str.substr(1, str.size() - 2);
      size_t pos = 0;
      while ((pos = result.find("\\", pos)) != std::string::npos) {
        if (pos + 1 < result.size()) {
          char next = result[pos + 1];
          if (next == 'n') {
            result.replace(pos, 2, "\n");
          } else if (next == 'r') {
            result.replace(pos, 2, "\r");
          } else if (next == 't') {
            result.replace(pos, 2, "\t");
          } else if (next == '\\' || next == '(' || next == ')') {
            result.erase(pos, 1);
          } else if (next >= '0' && next <= '7') {
            std::string octal;
            size_t i = pos + 1;
            while (i < result.size() && i < pos + 4 && result[i] >= '0' && result[i] <= '7') {
              octal += result[i++];
            }
            int value = nanopdf::stou_base_or(octal, 8);
            result.replace(pos, i - pos, 1, static_cast<char>(value));
          } else {
            pos++;
          }
        } else {
          pos++;
        }
      }
      return result;
    } else if (str[0] == '<') {
      std::string hex;
      for (char c : str) {
        if (std::isxdigit(static_cast<unsigned char>(c))) hex += c;
      }
      std::string result;
      for (size_t i = 0; i < hex.size(); i += 2) {
        std::string byte = hex.substr(i, 2);
        if (byte.size() == 1) byte += "0";
        result += static_cast<char>(nanopdf::stou_base_or(byte, 16));
      }
      return result;
    }
    return str;
  }

  double parse_number(const std::string& str) {
    return nanopdf::stod_or(str);
  }
};

std::unique_ptr<TextPage> extract_text_layout(
    const Pdf& pdf,
    const Page& page,
    const TextLayoutOptions& options) {

  // Get page dimensions
  double width = 612.0;  // Default US Letter
  double height = 792.0;

  if (page.media_box.size() >= 4) {
    width = page.media_box[2] - page.media_box[0];
    height = page.media_box[3] - page.media_box[1];
  }

  // Collect characters from content streams
  CharacterCollector collector(pdf, page);
  std::vector<TextChar> chars = collector.collect_characters();

  return extract_text_layout_with_collector(chars, width, height, options);
}

}  // namespace nanopdf
