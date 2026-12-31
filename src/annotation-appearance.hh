// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#pragma once

#include <memory>

#include "nanopdf.hh"

namespace nanopdf {

// What annotations look like that bring no /AP, worked out from their other
// properties: form fields, shapes, markup and added text. One for each page
// drawn; the document is read again only if there is such an annotation.
class AnnotationAppearances {
 public:
  explicit AnnotationAppearances(const Pdf& pdf);
  ~AnnotationAppearances();

  // Whether it is drawn at all: neither hidden nor on a layer that is off.
  bool is_shown(const Annotation& annotation) const;

  // The form to draw, whose /BBox is the annotation's /Rect. Not a stream if
  // there is nothing to draw.
  Value make(const Annotation& annotation);

 private:
  struct Opened;
  const Pdf& pdf_;
  std::unique_ptr<Opened> opened_;
};

}  // namespace nanopdf
