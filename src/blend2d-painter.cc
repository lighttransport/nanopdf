// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// See blend2d-painter.hh. Paths, strokes and gradients are Blend2D's. Pictures
// are scaled by lightvg, which averages where Blend2D would skip.

#include "blend2d-painter.hh"

#if defined(NANOPDF_USE_LIGHTVG) && defined(NANOPDF_USE_BLEND2D)

#include <blend2d/blend2d.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace lvg {

namespace {

struct Box {
  int x0, y0, x1, y1;
  bool empty() const { return x0 >= x1 || y0 >= y1; }
  int width() const { return x1 - x0; }
  int height() const { return y1 - y0; }
  size_t area() const { return static_cast<size_t>(width()) * static_cast<size_t>(height()); }
};

Box cut(const Box& a, const Box& b) {
  return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
}

// The pixels that a rectangle touches.
Box touched(float x, float y, float w, float h, int margin = 0) {
  auto whole = [](double v) {
    return static_cast<int>(std::min(std::max(v, -1.0e8), 1.0e8));  // also for infinities
  };
  if (std::isnan(x + y + w + h)) return {0, 0, 0, 0};
  return {whole(std::floor(x)) - margin, whole(std::floor(y)) - margin,
          whole(std::ceil(x + w)) + margin, whole(std::ceil(y + h)) + margin};
}

uint32_t premultiplied(uint32_t c) {
  const uint32_t a = c >> 24;
  if (a == 255) return c;
  auto one = [&](int shift) { return ((c >> shift & 255) * a + 127) / 255 << shift; };
  return a << 24 | one(16) | one(8) | one(0);
}

uint32_t straight(uint32_t c) {
  const uint32_t a = c >> 24;
  if (a == 255 || a == 0) return a ? c : 0;
  auto one = [&](int shift) {
    return std::min<uint32_t>(((c >> shift & 255) * 255 + a / 2) / a, 255) << shift;
  };
  return a << 24 | one(16) | one(8) | one(0);
}

uint32_t mixed(uint32_t from, uint32_t to, uint32_t share) {
  uint32_t out = 0;
  for (int shift = 0; shift < 32; shift += 8) {
    out |= ((from >> shift & 255) * (255 - share) + (to >> shift & 255) * share + 127) / 255
           << shift;
  }
  return out;
}

BLPath to_path(const std::vector<PathCommand>& cmds, const std::vector<Point>& pts) {
  BLPath path;
  size_t at = 0;
  for (PathCommand c : cmds) {
    const size_t needed = c == PathCommand::Close ? 0 : c == PathCommand::CubicTo ? 3 : 1;
    if (at + needed > pts.size()) break;
    const Point* p = pts.data() + at;
    at += needed;
    if (c == PathCommand::Close) {
      path.close();
    } else if (c == PathCommand::MoveTo) {
      path.move_to(p[0].x, p[0].y);
    } else if (c == PathCommand::LineTo) {
      path.line_to(p[0].x, p[0].y);
    } else {
      path.cubic_to(p[0].x, p[0].y, p[1].x, p[1].y, p[2].x, p[2].y);
    }
  }
  return path;
}

// A line without length, of which only the caps show. Blend2D draws nothing for
// it, so it gets a length that cannot be seen.
bool is_dot(const std::vector<Point>& line) {
  for (const Point& p : line) {
    if (std::fabs(p.x - line[0].x) > 1e-3f || std::fabs(p.y - line[0].y) > 1e-3f) return false;
  }
  return !line.empty();
}

void add_dot(const Point& p, BLPath* path) {
  path->move_to(p.x - 0.01, p.y);
  path->line_to(p.x + 0.01, p.y);
}

BLExtendMode extend(FillSpread s) {
  return s == FillSpread::Repeat    ? BL_EXTEND_MODE_REPEAT
         : s == FillSpread::Reflect ? BL_EXTEND_MODE_REFLECT
                                    : BL_EXTEND_MODE_PAD;
}

BLResult wrap(BLImage* image, BLFormat format, void* pixels, int width, int height, int stride) {
  return image->create_from_data(width, height, format, pixels, stride,
                                 BL_DATA_ACCESS_MODE_RW);
}

}  // namespace

class Blend2DPainter {
 public:
  // The pixels are premultiplied; the first of them is at `x`, `y`.
  Blend2DPainter(uint32_t* pixels, int x, int y, int width, int height, int stride)
      : pixels_(pixels), stride_(stride), all_{x, y, x + width, y + height}, clip_(all_) {
    ok_ = wrap(&image_, BL_FORMAT_PRGB32, pixels, width, height, stride * 4) == BL_SUCCESS &&
          ctx_.begin(image_) == BL_SUCCESS;
    if (ok_) ctx_.translate(-x, -y);
  }
  ~Blend2DPainter() { finish(); }
  void finish() {
    if (ok_) ctx_.end();
    ok_ = false;
  }
  bool ok() const { return ok_; }

  void draw(Paint* paint) {
    float x = 0, y = 0, w = 0, h = 0;
    Box area = clip_;
    if (paint->kind() == Paint::kShape) {
      static_cast<Shape*>(paint)->compute_bbox(&x, &y, &w, &h);
      area = cut(area, touched(x, y, w, h, 2));
    } else if (paint->kind() == Paint::kPicture) {
      static_cast<Picture*>(paint)->compute_bbox(&x, &y, &w, &h);
      area = cut(area, touched(x, y, w, h, 1));
    } else if (paint->kind() != Paint::kScene) {
      return;
    }
    const Shape* clipper = paint->clipper_;
    bool by_path = false;
    if (clipper) {
      if (!path_is_rect(clipper->cmds_, clipper->pts_, &x, &y, &w, &h)) {
        clipper->compute_bbox(&x, &y, &w, &h);
        by_path = true;
      }
      area = cut(area, touched(x, y, w, h));
    }
    if (area.empty()) return;

    const Box before = clip_;
    // Strokes may reach further than the box of their shape.
    if (clipper) clip_ = area;
    if (!by_path && !paint->soft_mask_) {
      draw_inside(paint);
    } else {
      clip_ = area;
      std::vector<uint8_t> share(area.area(), 255);
      if (by_path) cover(*clipper, area, &share);
      if (paint->soft_mask_) mask(*paint->soft_mask_, area, &share);
      ctx_.flush(BL_CONTEXT_FLUSH_SYNC);
      std::vector<uint32_t> old(area.area());
      for (int row = area.y0; row < area.y1; ++row)
        std::copy_n(at(area.x0, row), area.width(), &old[index(area, area.x0, row)]);
      draw_inside(paint);
      ctx_.flush(BL_CONTEXT_FLUSH_SYNC);
      for (int row = area.y0; row < area.y1; ++row) {
        uint32_t* out = at(area.x0, row);
        const size_t from = index(area, area.x0, row);
        for (int i = 0; i < area.width(); ++i) {
          const uint8_t s = share[from + i];
          if (s != 255) out[i] = s ? mixed(old[from + i], out[i], s) : old[from + i];
        }
      }
    }
    clip_ = before;
  }

 private:
  uint32_t* at(int x, int y) const {
    return pixels_ + static_cast<ptrdiff_t>(y - all_.y0) * stride_ + (x - all_.x0);
  }
  static size_t index(const Box& box, int x, int y) {
    return static_cast<size_t>(y - box.y0) * box.width() + (x - box.x0);
  }

  void draw_inside(Paint* paint) {
    if (paint->kind() == Paint::kScene) {
      for (Paint* p : static_cast<Scene*>(paint)->paints_) draw(p);
      return;
    }
    if (paint->opacity_ == 0) return;
    if (paint->kind() == Paint::kPicture) {
      picture(static_cast<Picture*>(paint));
    } else if (paint->blend_mode_ == BlendMethod::Normal) {
      shape(*static_cast<Shape*>(paint));
    } else {
      layered(*static_cast<Shape*>(paint));
    }
  }

  void begin(uint8_t opacity) {
    ctx_.restore_clipping();
    ctx_.clip_to_rect(BLRectI(clip_.x0, clip_.y0, clip_.width(), clip_.height()));
    ctx_.set_global_alpha(opacity / 255.0);
  }

  void shape(const Shape& s) {
    if (s.cmds_.empty()) return;
    begin(s.opacity_);
    if (s.fill_gradient_ || (s.has_solid_fill_ && s.fill_a_ > 0)) {
      float x, y, w, h;
      ctx_.set_fill_rule(s.fill_rule_ == FillRule::EvenOdd ? BL_FILL_RULE_EVEN_ODD
                                                           : BL_FILL_RULE_NON_ZERO);
      BLPath path;
      if (path_is_rect(s.cmds_, s.pts_, &x, &y, &w, &h)) {
        // Whole pixels, so that neither thin rules nor neighbors fade.
        const Box box = touched(x, y, w, h);
        path.add_rect(BLRect(box.x0, box.y0, box.width(), box.height()));
      } else {
        path = to_path(s.cmds_, s.pts_);
      }
      if (s.fill_gradient_) {
        with_gradient(s.fill_gradient_, [&](const auto& style) { ctx_.fill_path(path, style); });
      } else {
        ctx_.fill_path(path, BLRgba32(s.fill_r_, s.fill_g_, s.fill_b_, s.fill_a_));
      }
    }
    if (s.has_stroke_ && (s.stroke_gradient_ || (s.has_stroke_color_ && s.stroke_a_ > 0))) {
      BLPath path;
      if (!s.stroke_dash_.empty()) {
        for (const auto& line : dashed_lines(s.cmds_, s.pts_, s.stroke_dash_, s.stroke_dash_phase_)) {
          if (is_dot(line)) {
            if (s.stroke_cap_ != StrokeCap::Butt) add_dot(line[0], &path);
            continue;
          }
          path.move_to(line[0].x, line[0].y);
          for (size_t i = 1; i < line.size(); ++i) path.line_to(line[i].x, line[i].y);
        }
      } else if (is_dot(s.pts_)) {  // square caps would not know their direction
        if (s.stroke_cap_ == StrokeCap::Round) add_dot(s.pts_[0], &path);
      } else {
        path = to_path(s.cmds_, s.pts_);
      }
      BLStrokeOptions options;
      options.set_width(std::max(s.stroke_width_, 0.5f));
      options.set_miter_limit(s.stroke_miter_);
      options.set_join(s.stroke_join_ == StrokeJoin::Round   ? BL_STROKE_JOIN_ROUND
                       : s.stroke_join_ == StrokeJoin::Bevel ? BL_STROKE_JOIN_BEVEL
                                                             : BL_STROKE_JOIN_MITER_BEVEL);
      options.set_caps(s.stroke_cap_ == StrokeCap::Round    ? BL_STROKE_CAP_ROUND
                       : s.stroke_cap_ == StrokeCap::Square ? BL_STROKE_CAP_SQUARE
                                                            : BL_STROKE_CAP_BUTT);
      ctx_.set_stroke_options(options);
      if (s.stroke_gradient_) {
        with_gradient(s.stroke_gradient_,
                      [&](const auto& style) { ctx_.stroke_path(path, style); });
      } else {
        ctx_.stroke_path(path, BLRgba32(s.stroke_r_, s.stroke_g_, s.stroke_b_, s.stroke_a_));
      }
    }
  }

  template <typename Use>
  void with_gradient(const Paint* paint, Use use) {
    BLGradient gradient;
    auto add_stops = [&](const auto& from) {
      for (int i = 0; i < from.stop_count(); ++i) {
        const Fill::ColorStop& stop = from.stop_at(i);
        gradient.add_stop(std::min(std::max(stop.offset, 0.0f), 1.0f),
                          BLRgba32(stop.r, stop.g, stop.b, stop.a));
      }
      gradient.set_extend_mode(extend(from.spread_mode()));
    };
    if (paint->kind() == Paint::kLinear) {
      const auto& line = *static_cast<const LinearGradient*>(paint);
      if (std::hypot(line.x2() - line.x1(), line.y2() - line.y1()) > 1e-4f) {
        gradient.create(BLLinearGradientValues(line.x1(), line.y1(), line.x2(), line.y2()));
        add_stops(line);
        use(gradient);
        return;
      }
    } else {
      const auto& round = *static_cast<const RadialGradient*>(paint);
      const float apart = std::hypot(round.fx() - round.cx(), round.fy() - round.cy());
      if (round.r() > 1e-4f && (!round.has_focal() || apart + round.fr() < round.r() * 0.99f)) {
        const bool focal = round.has_focal();
        gradient.create(BLRadialGradientValues(round.cx(), round.cy(),
                                               focal ? round.fx() : round.cx(),
                                               focal ? round.fy() : round.cy(), round.r(),
                                               focal ? round.fr() : 0.0));
        add_stops(round);
        use(gradient);
        return;
      }
    }
    // Circles that do not lie in each other: by pixels.
    std::vector<uint32_t> colors(clip_.area());
    for (int y = clip_.y0; y < clip_.y1; ++y) {
      for (int x = clip_.x0; x < clip_.x1; ++x)
        colors[index(clip_, x, y)] = premultiplied(sample_gradient_at(paint, x + 0.5f, y + 0.5f));
    }
    BLImage image;
    if (wrap(&image, BL_FORMAT_PRGB32, colors.data(), clip_.width(), clip_.height(),
             clip_.width() * 4) != BL_SUCCESS)
      return;
    BLPattern pattern(image, BL_EXTEND_MODE_PAD, BLMatrix2D::make_translation(clip_.x0, clip_.y0));
    use(pattern);
    ctx_.flush(BL_CONTEXT_FLUSH_SYNC);  // before the colors go
  }

  // Without its JIT compiler Blend2D has none of the blend modes.
  void blend_onto(const std::vector<uint32_t>& layer, const Box& area, BlendMethod mode,
                  uint8_t opacity) {
    ctx_.flush(BL_CONTEXT_FLUSH_SYNC);
    for (int y = area.y0; y < area.y1; ++y) {
      uint32_t* out = at(area.x0, y);
      for (int x = area.x0; x < area.x1; ++x, ++out) {
        const uint32_t c = straight(layer[index(area, x, y)]);
        const uint32_t a = ((c >> 24) * opacity + 127) / 255;
        if (a) *out = premultiplied(blend_pixel(straight(*out), (c & 0xffffffu) | a << 24, mode));
      }
    }
  }

  void layered(const Shape& s) {
    float x, y, w, h;
    s.compute_bbox(&x, &y, &w, &h);
    const Box area = cut(clip_, touched(x, y, w, h, 2));
    if (area.empty()) return;
    std::vector<uint32_t> layer(area.area(), 0);
    {
      Blend2DPainter inner(layer.data(), area.x0, area.y0, area.width(), area.height(),
                           area.width());
      if (!inner.ok()) return;
      inner.shape(s);
    }
    blend_onto(layer, area, s.blend_mode_, 255);  // the shape has its opacity already
  }

  void picture(Picture* p) {
    float x, y, w, h;
    p->compute_bbox(&x, &y, &w, &h);
    const Box area = cut(clip_, touched(x, y, w, h, 1));
    if (area.empty() || p->pixels_.empty() || !p->width_ || !p->height_) return;
    std::vector<uint32_t> layer(area.area(), 0);
    const lvg_surface_view_t surface =
        lvg_surface_wrap(layer.data(), layer.size(), area.width(), area.height(), area.width());
    lvg_canvas_t canvas = lvg_canvas_begin_view(&surface);
    const Matrix transform = p->transform_;
    const BlendMethod mode = p->blend_mode_;
    const uint8_t opacity = p->opacity_;
    p->transform_.e13 -= static_cast<float>(area.x0);
    p->transform_.e23 -= static_cast<float>(area.y0);
    p->blend_mode_ = BlendMethod::Normal;
    p->opacity_ = 255;
    p->draw_pixels(&canvas);
    p->transform_ = transform;
    p->blend_mode_ = mode;
    p->opacity_ = opacity;
    lvg_canvas_destroy(&canvas);
    for (uint32_t& c : layer) c = premultiplied(c);
    if (mode != BlendMethod::Normal) {
      blend_onto(layer, area, mode, opacity);
      return;
    }
    BLImage image;
    if (wrap(&image, BL_FORMAT_PRGB32, layer.data(), area.width(), area.height(),
             area.width() * 4) != BL_SUCCESS)
      return;
    begin(opacity);
    ctx_.blit_image(BLPointI(area.x0, area.y0), image);
    ctx_.flush(BL_CONTEXT_FLUSH_SYNC);  // before the pixels go
  }

  static void cover(const Shape& clipper, const Box& area, std::vector<uint8_t>* share) {
    BLImage image;
    if (wrap(&image, BL_FORMAT_A8, share->data(), area.width(), area.height(), area.width()) !=
        BL_SUCCESS)
      return;
    BLContext ctx(image);
    ctx.clear_all();
    ctx.translate(-area.x0, -area.y0);
    ctx.set_fill_rule(clipper.fill_rule_ == FillRule::EvenOdd ? BL_FILL_RULE_EVEN_ODD
                                                              : BL_FILL_RULE_NON_ZERO);
    ctx.fill_path(to_path(clipper.cmds_, clipper.pts_), BLRgba32(0xffffffffu));
    ctx.end();
  }

  // A mask covers the whole surface, at its own resolution.
  void mask(const SoftMaskData& m, const Box& area, std::vector<uint8_t>* share) const {
    if (!m.w || !m.h || m.data.size() < static_cast<size_t>(m.w) * m.h) return;
    for (int y = area.y0; y < area.y1; ++y) {
      const size_t row = static_cast<size_t>(static_cast<int64_t>(y - all_.y0) * m.h / all_.height());
      for (int x = area.x0; x < area.x1; ++x) {
        const size_t column =
            static_cast<size_t>(static_cast<int64_t>(x - all_.x0) * m.w / all_.width());
        uint8_t& s = (*share)[index(area, x, y)];
        s = static_cast<uint8_t>((s * m.data[row * m.w + column] + 127) / 255);
      }
    }
  }

  uint32_t* pixels_;
  int stride_;
  Box all_;
  Box clip_;
  BLImage image_;
  BLContext ctx_;
  bool ok_{false};
};

bool draw_with_blend2d(const std::vector<Paint*>& paints, const lvg_surface_view_t& surface) {
  auto convert = [&](uint32_t (*to)(uint32_t)) {
    for (int y = 0; y < surface.height; ++y) {
      uint32_t* row = surface.pixels + static_cast<ptrdiff_t>(y) * surface.stride;
      for (int x = 0; x < surface.width; ++x) row[x] = to(row[x]);
    }
  };
  Blend2DPainter painter(surface.pixels, 0, 0, surface.width, surface.height, surface.stride);
  if (!painter.ok()) return false;
  convert(premultiplied);
  for (Paint* p : paints) painter.draw(p);
  painter.finish();
  convert(straight);
  return true;
}

}  // namespace lvg

#endif
