// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#pragma once

#if defined(NANOPDF_USE_BLEND2D) && defined(NANOPDF_USE_LIGHTVG)

#include "lightvg-backend.hh"

namespace nanopdf {

using Blend2DRenderResult = RenderResult;
using Blend2DRenderOptions = RenderOptions;

// Reads pages as LightVGBackend does, and draws them with Blend2D (see
// blend2d-painter.hh).
class Blend2DBackend : public LightVGBackend {
 public:
  // Not inline: the library is built without RTTI, and its users may not be.
  Blend2DBackend();
  ~Blend2DBackend() override;
  BackendKind kind() const override;
};

}  // namespace nanopdf

#endif
