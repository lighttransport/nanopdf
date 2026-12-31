// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Draws shadings (ISO 32000-1 8.7.4.5) and repeats the cells of tiling patterns
// (8.7.3) pixel by pixel.

#pragma once

#include <cstdint>
#include <vector>

#include "nanopdf.hh"

namespace nanopdf {

// Whether rasterize_shading() is for it: all but the gradients that the vector
// libraries draw the same, those that go on beyond both ends.
inline bool is_raster_shading(const Shading& shading) {
  if (shading.type == ShadingType::Axial || shading.type == ShadingType::Radial) {
    const bool radial = shading.type == ShadingType::Radial;
    const auto& c = shading.coords;
    if (c.size() < (radial ? 6u : 4u)) return false;
    if (radial && (c[2] != 0 || c[0] != c[3] || c[1] != c[4])) return true;
    return shading.extend.size() < 2 || !shading.extend[0] || !shading.extend[1];
  }
  return true;
}

// Draws @shading into @pixels, @width x @height of them, as 0xAARRGGBB: opaque
// or, where there is nothing, 0. @to_pixels [a b c d e f] leads from the space
// that the shading is painted in to pixels, y downwards. Only what is in
// @window [x0 y0 x1 y1] is needed. False if it cannot be drawn.
bool rasterize_shading(const Pdf& pdf, const Shading& shading, const double to_pixels[6],
                       int width, int height, const float window[4],
                       std::vector<uint32_t>& pixels);

// The cell of a tiling pattern as drawn, the top of its box first, @scale pixels
// to the unit of pattern space; 0xAARRGGBB with the colors premultiplied.
struct PatternCell {
  std::vector<uint32_t> pixels;
  int width = 0, height = 0;
  double scale = 1;
  double bbox[4] = {0, 0, 0, 0};  // Ordered
  double x_step = 0, y_step = 0;
};

// Fills @width x @height @pixels with it. @to_pixels leads from pattern space to
// them, y downwards.
bool tile_pattern(const PatternCell& cell, const double to_pixels[6], int width, int height,
                  std::vector<uint32_t>& pixels);

}  // namespace nanopdf
