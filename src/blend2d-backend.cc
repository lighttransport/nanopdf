// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "blend2d-backend.hh"

#if defined(NANOPDF_USE_BLEND2D) && defined(NANOPDF_USE_LIGHTVG)

namespace nanopdf {

Blend2DBackend::Blend2DBackend() : LightVGBackend(lvg::Engine::Blend2D) {}

Blend2DBackend::~Blend2DBackend() = default;

BackendKind Blend2DBackend::kind() const { return BackendKind::Blend2D; }

}  // namespace nanopdf

#endif
