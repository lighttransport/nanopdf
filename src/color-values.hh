// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Colors and images as a PDF gives them, made into what the drawing backends
// take: in any color space, any depth, with /Decode and /Mask.

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "color-transform.hh"
#include "nanopdf.hh"

namespace nanopdf {

// The profile in @stream, or null if it is not known or changes nothing much.
std::shared_ptr<const color::IccProfileInfo> load_icc_profile(const Pdf& pdf, const Value& stream,
                                                              int components);

// How many values a color in @space has. None (null) counts as RGB.
int color_component_count(const ColorSpace* space);

color::RGB color_to_rgb(const Pdf& pdf, const ColorSpace* space,
                        const std::vector<double>& values, int depth = 0);

// @function resolved and decoded, so that evaluating it often is cheap.
Value prepare_function(const Pdf& pdf, const Value& function);

// The space that `cs` and `CS` set: @name, or what @entry of the resources says
// (may be null). For a pattern space the one below it, null if there is none.
std::shared_ptr<const ColorSpace> load_color_space(const Pdf& pdf, const std::string& name,
                                                   const Value* entry);

// Makes what the backends do not read themselves plain: samples of other than
// 8 bits (1 bit gray is left), /Decode, and colors by table or tint become 8 bit
// gray or RGB; /Mask becomes a soft mask. Stencil masks are left alone.
void normalize_image(const Pdf& pdf, ImageXObject& image);

// Reads the inline image whose dictionary starts at @pos of @content, just after
// BI, and moves @pos behind its EI. @color_space looks a name up in the
// resources (null if it is not there). The width is 0 if it cannot be used.
ImageXObject read_inline_image(
    const Pdf& pdf, std::string_view content, size_t& pos,
    const std::function<const Value*(const std::string&)>& color_space);

}  // namespace nanopdf
