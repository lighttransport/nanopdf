// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Draws the paints of lvg-compat.hh with Blend2D.

#pragma once

#if defined(NANOPDF_USE_LIGHTVG) && defined(NANOPDF_USE_BLEND2D)

#include <vector>

#include "lvg-compat.hh"

namespace lvg {

// Draw `paints` in order onto the 0xAARRGGBB pixels (alpha not premultiplied).
// False if Blend2D cannot use the surface; nothing is drawn then.
bool draw_with_blend2d(const std::vector<Paint*>& paints, const lvg_surface_view_t& surface);

}  // namespace lvg

#endif
