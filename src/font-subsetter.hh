// SPDX-License-Identifier: Apache-2.0
#ifndef NANOPDF_FONT_SUBSETTER_HH
#define NANOPDF_FONT_SUBSETTER_HH

#include <cstdint>
#include <set>
#include <vector>

namespace nanopdf {

// Make a sparse TrueType subset. Glyph IDs are intentionally preserved so
// existing PDF Identity-H content streams remain valid. Composite glyph
// components are retained recursively. Returns false for CFF, variable, or
// malformed fonts; callers should then embed the original font.
bool subset_truetype_glyf(const std::vector<uint8_t>& font,
                          const std::set<uint16_t>& used_glyphs,
                          std::vector<uint8_t>* subset);

}  // namespace nanopdf

#endif
