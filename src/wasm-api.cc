// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// WebAssembly API for nanopdf reading and writing
// This file provides C-compatible functions that can be called from JavaScript

#ifdef __EMSCRIPTEN__

#include <emscripten.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>
#include <map>
#include <cmath>
#include <memory>
#include <utility>
#include <tuple>
#include <set>
#include <functional>

#include "nanopdf.hh"
#include "npdf.h"
#include "internal/npdf-dss.h"
#include "internal/npdf-layers.h"
#include "internal/npdf-text-page.h"
#include "internal/npdf-security.h"
#include "internal/npdf-shrink.h"
#include "internal/npdf-pages.h"
#include "internal/npdf-redact.h"
#include "internal/npdf-annot-appearance.h"
#include "internal/npdf-annot-write.h"
#include "internal/npdf-render.h"
#include "internal/npdf-forms.h"
#include "internal/npdf-sign-pkcs12.h"
#include "internal/npdf-sign-verify.h"
#include "internal/npdf-timestamp.h"
#include "internal/npdf-text-util.h"
#include "pdf-writer.hh"
#include "pdf-attachments.hh"
#include "render-backend.hh"
#include "string-parse.hh"
#include "text-layout.hh"
#include "table-extraction.hh"
#include "cms.hh"
#include "crypto.hh"
#include "x509.hh"
#include <ctime>

#ifdef NANOPDF_USE_BLEND2D
#include "blend2d-backend.hh"
#endif

#ifdef NANOPDF_USE_THORVG
#include "thorvg-backend.hh"
#endif

#ifdef NANOPDF_EMBED_FONTS
#include "embedded-fonts.hh"
#endif

#ifdef NANOPDF_EMBED_CJK_FONTS
#include "embedded-cjk-fonts.hh"
#endif

#include "font-provider.hh"

#ifdef NANOPDF_USE_FPNGE
#include "third_party/fpnge/fpnge_dispatch.hh"
#endif

// ============================================================
// Global state for PDF reading
// ============================================================
static nanopdf::Pdf* g_pdf = nullptr;
static npdf_document* g_c11_pdf = nullptr;
// Fonts for text whose font is not embedded, by npdf_fallback_face.
static std::vector<uint8_t> g_fallback_fonts[NPDF_FACE_COUNT];
static uint8_t* g_pdf_data = nullptr;
static size_t g_pdf_size = 0;
// The bytes that signatures are for, if g_pdf_data is a decrypted copy.
static uint8_t* g_signed_data = nullptr;
static size_t g_signed_size = 0;
static std::string g_last_error;

// Collecting what is needed to check the signatures of the viewed document later.
struct KeepSession {
  bool active = false;
  npdf_validation_data data = {};  // what the file stores and what was added
  std::vector<uint8_t> prepared;   // the PDF with room for a timestamp
  size_t byte_range[4] = {0, 0, 0, 0};
  uint64_t nonce = 0;
  std::vector<uint8_t> stamped;  // the PDF with the timestamp, which goes on from there
  npdf_signature_range stamp = {};
};
static KeepSession g_keep;
static void close_keep_session() {
  std::free(g_keep.data.data);
  g_keep = KeepSession();
}
// Set true when the most recent render was cancelled by its time budget rather
// than failing. Lets the JS viewer tell "scrolled away / too slow" apart from a
// real error and keep its current bitmap instead of clearing it.
static bool g_last_render_interrupted = false;

// Rendering buffer
static std::vector<uint8_t> g_render_buffer;
static uint32_t g_render_width = 0;
static uint32_t g_render_height = 0;
static bool g_render_backend_c11 = false;
static constexpr size_t kMaxRetainedRenderBufferBytes =
    8ull * 1024ull * 1024ull;
static nanopdf::BackendKind g_render_backend =
#ifdef NANOPDF_USE_THORVG
    nanopdf::BackendKind::ThorVG;
#else
    nanopdf::BackendKind::LightVG;
#endif
;
static std::unique_ptr<nanopdf::RenderBackend> g_cached_render_backend;
static nanopdf::BackendKind g_cached_render_backend_kind = g_render_backend;
static uint32_t g_cached_render_width = 0;
static uint32_t g_cached_render_height = 0;
static const nanopdf::Pdf* g_cached_render_pdf = nullptr;

struct CachedRenderPage {
  const nanopdf::Pdf* pdf{nullptr};
  int page_index{-1};
  nanopdf::BackendKind backend{g_render_backend};
  uint32_t width{0};
  uint32_t height{0};
  uint32_t output_width{0};
  uint32_t output_height{0};
  float dpi{0.0f};
  std::vector<uint8_t> pixels;
};
static CachedRenderPage g_cached_render_page;
// A cached full-renderer page is a second RGBA copy alongside the buffer that
// JavaScript is painting. Keep ordinary viewport pages fast, but do not let a
// high-zoom page retain tens of MiB after one render.
static constexpr size_t kMaxCachedRenderPageBytes = 8ull * 1024ull * 1024ull;

// Text buffer
static std::string g_text_buffer;

// Export settings
static int g_export_render_scale = 2;  // Default 2x for good quality
static bool g_export_encryption_enabled = false;
static nanopdf::EncryptionConfig g_export_encryption_config;

// Font buffer (for embedded fonts)
static std::vector<uint8_t> g_font_buffer;

static void clear_render_buffer_storage() {
  std::vector<uint8_t>().swap(g_render_buffer);
  g_render_width = 0;
  g_render_height = 0;
}

static void release_render_buffer_storage() {
  if (g_render_backend_c11 &&
      g_render_buffer.capacity() <= kMaxRetainedRenderBufferBytes) {
    g_render_buffer.clear();
  } else {
    std::vector<uint8_t>().swap(g_render_buffer);
  }
  g_render_width = 0;
  g_render_height = 0;
}

static void reset_cached_render_backend() {
  g_cached_render_backend.reset();
  g_cached_render_width = 0;
  g_cached_render_height = 0;
  g_cached_render_pdf = nullptr;
  g_cached_render_backend_kind = g_render_backend;
}

// The text of pages, as the viewer reads the same ones again and again.
static std::map<int, npdf_text_page> g_text_pages;
static void drop_text_pages() {
  for (auto& entry : g_text_pages) npdf_text_page_destroy(&entry.second);
  g_text_pages.clear();
}

static void reset_cached_render_page() {
  g_cached_render_page = CachedRenderPage{};
}

// Release only the document currently used by the viewer.  Unlike
// nanopdf_shutdown(), this intentionally leaves renderer initialization,
// registered fonts, writer state, and separately loaded editing documents
// intact so the browser can recover from a failed replacement open.
static void close_viewing_document() {
  close_keep_session();
  drop_text_pages();
  clear_render_buffer_storage();
  reset_cached_render_backend();
  reset_cached_render_page();
  if (g_c11_pdf) {
    npdf_document_close(g_c11_pdf);
    g_c11_pdf = nullptr;
  }
  if (g_pdf) {
    delete g_pdf;
    g_pdf = nullptr;
  }
  free(g_pdf_data);
  g_pdf_data = nullptr;
  g_pdf_size = 0;
  free(g_signed_data);
  g_signed_data = nullptr;
  g_signed_size = 0;
}

// ============================================================
// Global state for PDF writing / editing
// ============================================================
static nanopdf::PdfWriter* g_writer = nullptr;

// Document structure for editing
struct PageInfo {
  int source_doc_id;      // -1 for new pages, 0+ for loaded PDFs
  int source_page_index;  // Original page index in source
  double width, height;
  int rotation;           // 0, 90, 180, 270
  double crop_x, crop_y, crop_w, crop_h;  // Crop box (0,0,w,h = no crop)
  std::vector<uint8_t> thumbnail;  // Thumbnail RGBA data
  uint32_t thumb_width, thumb_height;
};

struct Annotation {
  int type;  // 0=text, 1=line, 2=rect, 3=oval, 4=highlight, 5=image
  double x1, y1, x2, y2;
  double r, g, b, a;
  double line_width;
  std::string text;
  std::string font_name;
  double font_size;
  bool filled;
  int image_id = -1;          // for type 5 (image stamp): id from register_stamp_image
  std::string image_name;     // resolved page resource name during export
};

// Registered image stamps (encoded PNG/JPEG bytes), keyed by id.
static std::map<int, std::vector<uint8_t>> g_stamp_images;
static int g_next_stamp_id = 0;

struct DocumentInfo {
  std::vector<uint8_t> data;
  nanopdf::Pdf* pdf;
  npdf_document* c11 = nullptr;  // on the same bytes; null if it cannot be opened
  std::vector<PageInfo> pages;
};

static std::map<int, DocumentInfo> g_documents;  // Loaded source documents
static int g_next_doc_id = 0;

// Working document pages (for concatenation/editing)
static std::vector<PageInfo> g_working_pages;
static std::map<int, std::vector<Annotation>> g_page_annotations;  // Page index -> annotations

// ============================================================
// Pages as they are shown
// ============================================================

// Widths, heights and coordinates in this interface are those of the page as it is shown:
// cropped to its CropBox, turned by /Rotate and scaled by /UserUnit, in points from the
// lower left corner. For most pages these are the page's own coordinates.
struct ShownPage {
  double width = 612, height = 792;
  double box[4] = {0, 0, 612, 792};       // the shown part, in the page's own coordinates
  int rotation = 0;                       // clockwise: 0, 90, 180 or 270
  double unit = 1;                        // points for one unit of the page
  double m[6] = {1, 0, 0, 1, 0, 0};       // from shown to the page's own coordinates

  bool plain() const {
    return m[0] == 1 && m[1] == 0 && m[2] == 0 && m[3] == 1 && m[4] == 0 && m[5] == 0;
  }
  void to_page(double* x, double* y) const {
    const double px = m[0] * *x + m[2] * *y + m[4];
    *y = m[1] * *x + m[3] * *y + m[5];
    *x = px;
  }
  void to_shown(double* x, double* y) const {
    const double det = m[0] * m[3] - m[1] * m[2];
    const double dx = *x - m[4], dy = *y - m[5];
    *x = (m[3] * dx - m[2] * dy) / det;
    *y = (m[0] * dy - m[1] * dx) / det;
  }
  // The same for a rectangle, given by its lower left corner and size.
  void rect(bool shown, double* x, double* y, double* w, double* h) const {
    if (plain()) return;
    double x0 = *x, y0 = *y, x1 = *x + *w, y1 = *y + *h;
    if (shown) {
      to_shown(&x0, &y0);
      to_shown(&x1, &y1);
    } else {
      to_page(&x0, &y0);
      to_page(&x1, &y1);
    }
    *x = std::min(x0, x1);
    *y = std::min(y0, y1);
    *w = std::fabs(x1 - x0);
    *h = std::fabs(y1 - y0);
  }
};

static ShownPage shown_page(const nanopdf::Page& page, npdf_document* c11, int page_index) {
  ShownPage shown;
  npdf_page_view view = {};
  if (c11 && page_index >= 0 &&
      npdf_document_page_view(c11, static_cast<uint32_t>(page_index), &view)) {
    // From the top left to the lower left corner.
    const double* t = view.to_page;
    const double m[6] = {t[0], t[1], -t[2], -t[3],
                         t[4] + t[2] * view.height, t[5] + t[3] * view.height};
    std::copy(m, m + 6, shown.m);
    shown.width = view.width;
    shown.height = view.height;
    shown.rotation = view.rotation;
    shown.unit = 1 / std::max(std::fabs(t[0]), std::fabs(t[1]));
    double x0 = 0, y0 = 0, x1 = view.width, y1 = view.height;
    shown.to_page(&x0, &y0);
    shown.to_page(&x1, &y1);
    const double box[4] = {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)};
    std::copy(box, box + 4, shown.box);
    return shown;
  }
  double* b = shown.box;
  for (const auto* box : {&page.crop_box, &page.media_box}) {
    if (box->size() < 4 || (*box)[0] == (*box)[2] || (*box)[1] == (*box)[3]) continue;
    b[0] = std::min((*box)[0], (*box)[2]);
    b[1] = std::min((*box)[1], (*box)[3]);
    b[2] = std::max((*box)[0], (*box)[2]);
    b[3] = std::max((*box)[1], (*box)[3]);
    break;
  }
  shown.width = b[2] - b[0];
  shown.height = b[3] - b[1];
  int rotation = static_cast<int>(std::fmod(page.rotate, 360.0));
  if (rotation < 0) rotation += 360;
  double m[6] = {1, 0, 0, 1, b[0], b[1]};
  if (rotation == 90) {
    const double turned[6] = {0, 1, -1, 0, b[2], b[1]};
    std::copy(turned, turned + 6, m);
  } else if (rotation == 180) {
    const double turned[6] = {-1, 0, 0, -1, b[2], b[3]};
    std::copy(turned, turned + 6, m);
  } else if (rotation == 270) {
    const double turned[6] = {0, -1, 1, 0, b[0], b[3]};
    std::copy(turned, turned + 6, m);
  } else {
    rotation = 0;
  }
  if (rotation == 90 || rotation == 270) std::swap(shown.width, shown.height);
  shown.rotation = rotation;
  std::copy(m, m + 6, shown.m);
  return shown;
}

// A page of the viewed document, which must have it.
static ShownPage viewed_page(int page_index) {
  return shown_page(g_pdf->catalog.pages[page_index], g_c11_pdf, page_index);
}

// The C++ reader does not see a rotation that a page inherits: take it from the C one.
static void adopt_rotation(nanopdf::Pdf* pdf, npdf_document* c11) {
  if (!c11) return;
  for (size_t i = 0; i < pdf->catalog.pages.size(); ++i) {
    npdf_page_view view = {};
    if (npdf_document_page_view(c11, static_cast<uint32_t>(i), &view))
      pdf->catalog.pages[i].rotate = view.rotation;
  }
}

// Open with the C reader, which leaves files that it cannot open, or not with this
// password, to the C++ one: then null. The bytes must outlive the document.
static npdf_document* open_c11(const uint8_t* data, size_t size, const char* password = "") {
  npdf_document_out opened = {};
  const int ok = npdf_document_open_password(data, size, password, &opened);
  if (opened.doc && (!ok || npdf_document_is_encrypted(opened.doc))) {
    npdf_document_close(opened.doc);
    opened.doc = nullptr;
  }
  return opened.doc;
}

static void adopt_rotation(nanopdf::Pdf* pdf, const uint8_t* data, size_t size) {
  npdf_document* c11 = open_c11(data, size);
  adopt_rotation(pdf, c11);
  if (c11) npdf_document_close(c11);
}

static nanopdf::TextQuad to_shown(const ShownPage& shown, nanopdf::TextQuad q) {
  if (shown.plain()) return q;
  shown.to_shown(&q.x1, &q.y1);
  shown.to_shown(&q.x2, &q.y2);
  shown.to_shown(&q.x3, &q.y3);
  shown.to_shown(&q.x4, &q.y4);
  shown.rect(true, &q.x, &q.y, &q.width, &q.height);
  return q;
}

// ============================================================
// Text as it is shown
// ============================================================

// The characters of a page, null if it cannot be read. Positions in the text ("start",
// "length", "charIndex") count these characters. Valid until the next call.
static const npdf_text_page* page_text(int page_index) {
  const auto known = g_text_pages.find(page_index);
  if (known != g_text_pages.end()) return &known->second;
  if (!g_c11_pdf || page_index < 0) return nullptr;
  npdf_text_page page = {};
  if (!npdf_document_text_page(g_c11_pdf, static_cast<uint32_t>(page_index), &page)) {
    npdf_text_page_destroy(&page);
    return nullptr;
  }
  size_t kept = page.count;
  for (const auto& entry : g_text_pages) kept += entry.second.count;
  if (kept > 500000) drop_text_pages();  // about 28 MB
  return &(g_text_pages[page_index] = page);
}

static std::string copy_text(const npdf_text_page& page, size_t first, size_t last) {
  char* text = npdf_text_page_copy(&page, first, last);
  std::string result(text ? text : "");
  std::free(text);
  return result;
}

// To points from the lower left corner.
template <typename Number>
static nanopdf::TextQuad text_quad(const npdf_text_page& page, const Number* q) {
  nanopdf::TextQuad quad;
  double* const x[4] = {&quad.x1, &quad.x2, &quad.x3, &quad.x4};
  double* const y[4] = {&quad.y1, &quad.y2, &quad.y3, &quad.y4};
  for (int i = 0; i < 4; ++i) {
    *x[i] = q[i * 2];
    *y[i] = page.height - q[i * 2 + 1];
  }
  quad.x = std::min({quad.x1, quad.x2, quad.x3, quad.x4});
  quad.y = std::min({quad.y1, quad.y2, quad.y3, quad.y4});
  quad.width = std::max({quad.x1, quad.x2, quad.x3, quad.x4}) - quad.x;
  quad.height = std::max({quad.y1, quad.y2, quad.y3, quad.y4}) - quad.y;
  return quad;
}

static void extend_bounds(nanopdf::TextQuad* bounds, bool first, const nanopdf::TextQuad& quad) {
  const double x0 = first ? quad.x : std::min(bounds->x, quad.x);
  const double y0 = first ? quad.y : std::min(bounds->y, quad.y);
  const double x1 = std::max(first ? x0 : bounds->x + bounds->width, quad.x + quad.width);
  const double y1 = std::max(first ? y0 : bounds->y + bounds->height, quad.y + quad.height);
  bounds->x = bounds->x1 = bounds->x4 = x0;
  bounds->y = bounds->y1 = bounds->y2 = y0;
  bounds->x2 = bounds->x3 = x1;
  bounds->y3 = bounds->y4 = y1;
  bounds->width = x1 - x0;
  bounds->height = y1 - y0;
}

static nanopdf::TextWritingMode writing_mode(const npdf_text_char& c) {
  return c.vertical ? nanopdf::TextWritingMode::Vertical : nanopdf::TextWritingMode::Horizontal;
}

// Add the characters `first` to `last` to a selection, one segment for each line.
static void select_chars(const npdf_text_page& page, size_t first, size_t last,
                         nanopdf::TextSelectionResult* selection) {
  while (first <= last && first < page.count) {
    double q[8];
    int visible = 0;
    const size_t n = npdf_text_page_segment(&page, first, last, q, &visible);
    if (!n) break;
    if (visible) {
      nanopdf::TextSelectionSegment segment;
      segment.quad = text_quad(page, q);
      segment.start = first;
      segment.length = n - (page.chars[first + n - 1].unicode == '\n' ? 1 : 0);
      segment.text = copy_text(page, first, first + segment.length - 1);
      segment.line_index = static_cast<int>(page.chars[first].line);
      segment.writing_mode = writing_mode(page.chars[first]);
      extend_bounds(&selection->bounds, selection->segments.empty(), segment.quad);
      selection->segments.push_back(segment);
    }
    first += n;
  }
}

static nanopdf::TextSelectionResult select_range(const npdf_text_page& page, size_t start,
                                                 size_t length) {
  nanopdf::TextSelectionResult selection;
  selection.start = start;
  if (start >= page.count || !length) return selection;
  selection.length = std::min(length, page.count - start);
  const size_t last = start + selection.length - 1;
  selection.text = copy_text(page, start, last);
  select_chars(page, start, last, &selection);
  return selection;
}

static bool in_rect(const nanopdf::TextQuad& q, double x1, double y1, double x2, double y2) {
  return q.x < x2 && q.x + q.width > x1 && q.y < y2 && q.y + q.height > y1;
}

static nanopdf::TextSelectionResult select_rect(const npdf_text_page& page, double x1, double y1,
                                                double x2, double y2) {
  if (x1 > x2) std::swap(x1, x2);
  if (y1 > y2) std::swap(y1, y2);
  const auto inside = [&](size_t i) {
    return page.chars[i].unicode != '\n' &&
           in_rect(text_quad(page, page.chars[i].quad), x1, y1, x2, y2);
  };
  nanopdf::TextSelectionResult selection;
  uint32_t line = 0;
  for (size_t i = 0; i < page.count; ++i) {
    if (!inside(i)) continue;
    size_t last = i;
    while (last + 1 < page.count && inside(last + 1)) ++last;
    if (selection.segments.empty())
      selection.start = i;
    else if (page.chars[i].line != line)
      selection.text += '\n';
    line = page.chars[last].line;
    selection.text += copy_text(page, i, last);
    selection.length = last + 1 - selection.start;
    select_chars(page, i, last, &selection);
    i = last;
  }
  return selection;
}

// The page put into lines, words and columns, for the exports.
static std::unique_ptr<nanopdf::TextPage> shown_text(int page_index) {
  const npdf_text_page* page = page_text(page_index);
  if (!page) return nullptr;
  std::map<uint32_t, std::string> names;
  const auto font_name = [&](uint32_t id) -> const std::string& {
    const auto known = names.find(id);
    if (known != names.end()) return known->second;
    std::string& name = names[id];
    name = "Unknown";
    npdf_value ref, font;
    npdf_value_init(&ref);
    npdf_value_init(&font);
    ref.kind = NPDF_VALUE_REFERENCE;
    ref.ref.object_number = id;
    if (id && npdf_resolve_copy(g_c11_pdf, &ref, &font)) {
      const npdf_value* base = npdf_value_dict_get_const(&font, "BaseFont");
      if (base && base->kind == NPDF_VALUE_NAME && base->name) name = base->name;
    }
    npdf_value_destroy(&font);
    if (name.size() > 7 && name[6] == '+') name.erase(0, 7);  // the mark of a subset
    return name;
  };
  std::vector<nanopdf::TextChar> chars;
  // What a line is written on: of its largest characters, so that raised ones stay in it.
  std::vector<std::pair<float, double>> lines;
  for (size_t i = 0; i < page->count; ++i) {
    const npdf_text_char& c = page->chars[i];
    if (c.unicode == '\n') continue;
    nanopdf::TextChar ch;
    ch.unicode = c.unicode;
    ch.quad = text_quad(*page, c.quad);
    ch.x = ch.quad.x;
    ch.y = ch.quad.y;
    ch.width = ch.quad.width;
    ch.height = ch.quad.height;
    ch.font_size = c.size;
    ch.font_name = font_name(c.font_id);
    ch.writing_mode = writing_mode(c);
    const double dx = ch.quad.x2 - ch.quad.x1, dy = ch.quad.y2 - ch.quad.y1;
    const double length = std::hypot(dx, dy);
    const double ux = length > 1e-6 ? dx / length : 1, uy = length > 1e-6 ? dy / length : 0;
    const double turned[6] = {ux, uy, -uy, ux, ch.quad.x1, ch.quad.y1};
    std::copy(turned, turned + 6, ch.matrix);
    ch.rotation = std::round(std::atan2(uy, ux) * 1800 / 3.14159265358979) / 10 + 0.0;
    ch.char_index = i;
    if (lines.size() <= c.line) lines.resize(c.line + 1, {0.0f, 0.0});
    if (c.size > lines[c.line].first) lines[c.line] = {c.size, ch.y};
    if (ch.rotation == 0 && !c.vertical) ch.line_index = static_cast<int>(c.line);
    chars.push_back(std::move(ch));
  }
  // The collector numbers the characters anew: find them again by where they are.
  std::map<std::tuple<double, double, uint32_t>, size_t> numbers;
  for (nanopdf::TextChar& ch : chars) {
    numbers.emplace(std::make_tuple(ch.quad.x1, ch.quad.y1, ch.unicode), ch.char_index);
    if (ch.line_index >= 0) ch.y = lines[static_cast<size_t>(ch.line_index)].second;
    ch.line_index = -1;
  }
  auto text = nanopdf::extract_text_layout_with_collector(chars, page->width, page->height,
                                                          nanopdf::TextLayoutOptions());
  if (!text) return text;
  const auto finish = [&](nanopdf::TextChar& ch) {
    ch.y = ch.quad.y;
    const auto at = numbers.find(std::make_tuple(ch.quad.x1, ch.quad.y1, ch.unicode));
    if (at != numbers.end()) ch.char_index = at->second;
  };
  for (nanopdf::TextChar& ch : text->chars) finish(ch);
  for (nanopdf::TextLine& line : text->lines)
    for (nanopdf::TextChar& ch : line.chars) finish(ch);
  // Words end where there is a space: the text has one wherever a gap is wide enough.
  text->words.clear();
  for (size_t i = 0; i < text->lines.size(); ++i) {
    nanopdf::TextWord word;
    const auto add = [&] {
      if (word.chars.empty()) return;
      nanopdf::TextQuad box;
      for (size_t k = 0; k < word.chars.size(); ++k) extend_bounds(&box, k == 0, word.chars[k].quad);
      word.x = box.x;
      word.y = box.y;
      word.width = box.width;
      word.height = box.height;
      word.line_index = static_cast<int>(i);
      word.writing_mode = word.chars[0].writing_mode;
      text->words.push_back(std::move(word));
      word = nanopdf::TextWord();
    };
    for (const nanopdf::TextChar& ch : text->lines[i].chars) {
      if (ch.unicode == ' ')
        add();
      else
        word.chars.push_back(ch);
    }
    add();
  }
  return text;
}

// Fonts may not say which characters they show. Search cannot find text in them.
static bool is_unreadable(int page_index) {
  const npdf_text_page* page = page_text(page_index);
  if (!page) return true;
  size_t signs = 0, unknown = 0;
  for (size_t i = 0; i < page->count; ++i) {
    const uint32_t c = page->chars[i].unicode;
    if (c == ' ' || c == '\n') continue;
    ++signs;
    unknown += c == 0xfffd;
  }
  return unknown >= 5 && unknown * 5 >= signs;
}

static std::vector<nanopdf::TextSearchResult> search_shown(int page_index,
                                                           const std::string& query,
                                                           bool case_sensitive,
                                                           size_t most = SIZE_MAX) {
  std::vector<nanopdf::TextSearchResult> results;
  const npdf_text_page* page = page_text(page_index);
  size_t from = 0, first = 0, last = 0;
  while (page && results.size() < most &&
         npdf_text_page_find(page, query.c_str(), case_sensitive, from, &first, &last)) {
    from = last + 1;
    nanopdf::TextSelectionResult found;
    select_chars(*page, first, last, &found);
    if (found.segments.empty()) continue;
    nanopdf::TextSearchResult result;
    result.char_index = first;
    result.length = last + 1 - first;
    result.x = found.bounds.x;
    result.y = found.bounds.y;
    result.width = found.bounds.width;
    result.height = found.bounds.height;
    for (const auto& segment : found.segments) result.quads.push_back(segment.quad);
    result.writing_mode = found.segments[0].writing_mode;
    result.score = 1.0;
    result.context = copy_text(*page, first > 30 ? first - 30 : 0, last + 30);
    std::replace(result.context.begin(), result.context.end(), '\n', ' ');
    results.push_back(std::move(result));
  }
  return results;
}

extern "C" {

// ============================================================
// Initialization
// ============================================================

EMSCRIPTEN_KEEPALIVE
int nanopdf_init() {
#ifdef NANOPDF_USE_THORVG
  tvg::Initializer::init(0);
#endif
  return 1;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_wasm_simd_enabled() {
#ifdef __wasm_simd128__
  return 1;
#else
  return 0;
#endif
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_fpnge_available() {
#ifdef NANOPDF_USE_FPNGE
  return nanopdf::fpnge_available() ? 1 : 0;
#else
  return 0;
#endif
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fpnge_active_isa() {
#ifdef NANOPDF_USE_FPNGE
  switch (nanopdf::fpnge_active_isa()) {
    case nanopdf::FpngeIsa::AVX2: return "avx2";
    case nanopdf::FpngeIsa::SSE41: return "sse4.1";
    case nanopdf::FpngeIsa::SSE2: return "sse2";
    case nanopdf::FpngeIsa::None:
    default: return "none";
  }
#else
  return "none";
#endif
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_close_pdf() {
  close_viewing_document();
  g_last_error.clear();
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_shutdown() {
  close_viewing_document();

  // Clean up writer
  if (g_writer) {
    delete g_writer;
    g_writer = nullptr;
  }

  // Clean up loaded documents
  for (auto& kv : g_documents) {
    if (kv.second.c11) npdf_document_close(kv.second.c11);
    if (kv.second.pdf) {
      delete kv.second.pdf;
    }
  }
  g_documents.clear();
  g_working_pages.clear();
  g_page_annotations.clear();
  g_next_doc_id = 0;

#ifdef NANOPDF_USE_THORVG
  tvg::Initializer::term();
#endif
}

// ============================================================
// PDF Loading (for viewing)
// ============================================================

static void set_fallback_fonts(npdf_document* doc) {
  for (int face = 0; doc && face < NPDF_FACE_COUNT; ++face) {
    const std::vector<uint8_t>& font = g_fallback_fonts[face];
    if (!font.empty()) npdf_fallback_font_set(doc, face, font.data(), font.size());
  }
}

// The C11 reader beside the C++ one, on the same bytes.
static void open_c11_document() {
  drop_text_pages();
  g_c11_pdf = open_c11(g_pdf_data, g_pdf_size);
  set_fallback_fonts(g_c11_pdf);
  adopt_rotation(g_pdf, g_c11_pdf);
}

// Use a TrueType or OpenType font for text whose font is not in the PDF, in this and
// later documents, when rendering with nanopdf-c. `face` is an npdf_fallback_face.
EMSCRIPTEN_KEEPALIVE
int nanopdf_set_fallback_font(int face, const uint8_t* data, size_t size) {
  if (face < 0 || face >= NPDF_FACE_COUNT || !data || size == 0) return 0;
  if (g_c11_pdf && !npdf_fallback_font_set(g_c11_pdf, face, data, size)) return 0;
  g_fallback_fonts[face].assign(data, data + size);
  return 1;
}

// The faces that the pages rendered since the last call lacked for visible text, a bit
// (1 << face) each. Fonts that are built into this module are never among them.
EMSCRIPTEN_KEEPALIVE
unsigned int nanopdf_take_missing_fonts() {
  return g_c11_pdf ? npdf_fallback_font_take_missing(g_c11_pdf) : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_load_pdf(const uint8_t* data, size_t size) {
  // Replacement loading is deliberately destroy-first.  This keeps peak WASM
  // memory bounded; callers can use nanopdf_close_pdf() to make the same state
  // transition explicit when staging fails before this function is reached.
  close_viewing_document();
  if (!data || size == 0) {
    g_last_error = "Invalid input data";
    return 0;
  }

  g_pdf_data = static_cast<uint8_t*>(malloc(size));
  if (!g_pdf_data) {
    g_last_error = "Out of memory copying PDF data";
    return 0;
  }
  memcpy(g_pdf_data, data, size);
  g_pdf_size = size;

  g_pdf = new nanopdf::Pdf();
  if (!nanopdf::parse_from_memory(g_pdf_data, g_pdf_size, g_pdf)) {
    g_last_error = "Failed to parse PDF";
    close_viewing_document();
    return 0;
  }

  if (!g_pdf->load_document_structure()) {
    g_last_error = "Failed to parse document catalog";
    close_viewing_document();
    return 0;
  }

  // Keep the C11 reader alongside the legacy document during migration. The
  // source buffer remains owned by g_pdf_data for the lifetime of both views.
  // Basic text extraction below already prefers this reader; unsupported
  // documents retain the established C++ fallback while parity work proceeds.
  open_c11_document();

  g_last_error.clear();
  return static_cast<int>(g_pdf->catalog.pages.size());
}

// Zero-copy counterpart for browser callers that allocated `data` with
// nanopdf_malloc(). Ownership is consumed on every return path.
EMSCRIPTEN_KEEPALIVE
int nanopdf_load_pdf_owned(uint8_t* data, size_t size) {
  close_viewing_document();
  if (!data || size == 0) {
    free(data);
    g_last_error = "Invalid input data";
    return 0;
  }

  g_pdf_data = data;
  g_pdf_size = size;
  g_pdf = new nanopdf::Pdf();
  if (!nanopdf::parse_from_memory(g_pdf_data, g_pdf_size, g_pdf)) {
    g_last_error = "Failed to parse PDF";
    close_viewing_document();
    return 0;
  }
  if (!g_pdf->load_document_structure()) {
    g_last_error = "Failed to parse document catalog";
    close_viewing_document();
    return 0;
  }
  open_c11_document();
  g_last_error.clear();
  return static_cast<int>(g_pdf->catalog.pages.size());
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_c11_reader_active() {
  return g_c11_pdf ? 1 : 0;
}

// Layers, as in npdf/wasm/npdf-wasm-api.c. Only the nanopdf-c renderer and text
// extraction follow the switches.
EMSCRIPTEN_KEEPALIVE
int nanopdf_get_layer_count() {
  return g_c11_pdf ? static_cast<int>(npdf_document_layer_count(g_c11_pdf)) : 0;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_layer_name(int index) {
  static std::string name;
  name.clear();
  if (g_c11_pdf && index >= 0) {
    char* text = npdf_document_layer_name(g_c11_pdf, static_cast<uint32_t>(index));
    if (text) name = text;
    free(text);
  }
  return name.c_str();
}

// -1 if there is none, else its depth * 16, plus 1: visible, 2: a heading,
// 4: locked, 8: not meant to be listed.
EMSCRIPTEN_KEEPALIVE
int nanopdf_get_layer_state(int index) {
  npdf_layer_info info;
  if (!g_c11_pdf || index < 0 ||
      !npdf_document_layer_info(g_c11_pdf, static_cast<uint32_t>(index), &info)) return -1;
  return info.depth * 16 + (info.visible ? 1 : 0) + (info.heading ? 2 : 0) +
         (info.locked ? 4 : 0) + (info.listed ? 0 : 8);
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_set_layer_visible(int index, int visible) {
  drop_text_pages();  // text of hidden layers is not found
  return g_c11_pdf && index >= 0 &&
         npdf_document_set_layer_visible(g_c11_pdf, static_cast<uint32_t>(index), visible);
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_page_count() {
  if (!g_pdf) return 0;
  return static_cast<int>(g_pdf->catalog.pages.size());
}

EMSCRIPTEN_KEEPALIVE
float nanopdf_get_page_width(int page_index) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    return 0.0f;
  }

  return static_cast<float>(viewed_page(page_index).width);
}

EMSCRIPTEN_KEEPALIVE
float nanopdf_get_page_height(int page_index) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    return 0.0f;
  }

  return static_cast<float>(viewed_page(page_index).height);
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_has_rendering() {
  return 1;
}

// After a page was drawn: give the document the built-in fonts that visible text lacked.
// True if there were any, and the page should be drawn again. Others stay reported as
// missing.
static bool supply_builtin_fonts(npdf_document* doc) {
  const uint32_t missing = npdf_fallback_font_take_missing(doc);
  uint32_t left = missing;
#ifdef NANOPDF_EMBED_FONTS
  // By npdf_fallback_face.
  static const char* const kNames[] = {
      "Arimo-Regular", "Arimo-Bold", "Arimo-Italic", "Arimo-BoldItalic",
      "Tinos-Regular", "Tinos-Bold", "Tinos-Italic", "Tinos-BoldItalic",
      "Cousine-Regular", "Cousine-Bold", "Cousine-Italic", "Cousine-BoldItalic",
      "STIXTwoMath-Regular", "STIXTwoMath-Regular"};
  for (int face = 0; face < static_cast<int>(sizeof(kNames) / sizeof(kNames[0])); ++face) {
    // One that was set and is still missing is of no use.
    if (!(missing >> face & 1) || !g_fallback_fonts[face].empty()) continue;
    for (const auto& entry : nanopdf::embedded_fonts::font_registry) {
      std::vector<uint8_t> font;
      if (strcmp(entry.base_name, kNames[face]) == 0 &&
          nanopdf::embedded_fonts::decompress_font(&entry, font) &&
          npdf_fallback_font_set(doc, face, font.data(), font.size())) {
        g_fallback_fonts[face] = std::move(font);
        left &= ~(1u << face);
      }
    }
  }
#endif
  npdf_fallback_font_note_missing(doc, left);
  return left != missing;
}

static bool render_page_with_c11(npdf_document* doc, int page_index, int width, float dpi) {
  release_render_buffer_storage();
  g_last_render_interrupted = false;
  if (!doc || page_index < 0 || width <= 0) {
    g_last_error = "Invalid C11 page render request";
    return false;
  }

  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, static_cast<uint32_t>(page_index),
                              &page)) {
    npdf_value_destroy(&page);
    g_last_error = "C11 page lookup failed";
    return false;
  }
  npdf_page_view view = {};
  npdf_document_page_view(doc, static_cast<uint32_t>(page_index), &view);
  const double page_width = view.width;
  const double page_height = view.height;
  double scale = width > 0 && page_width > 0.0
                     ? static_cast<double>(width) / page_width
                     : (dpi > 0.0f ? static_cast<double>(dpi) / 72.0 : 1.0);
  double scaled_width = std::ceil(page_width * scale);
  double scaled_height = std::ceil(page_height * scale);
  if (!std::isfinite(scaled_width) || !std::isfinite(scaled_height) ||
      scaled_width <= 0.0 || scaled_height <= 0.0 ||
      scaled_width > 16384.0 || scaled_height > 16384.0 ||
      static_cast<size_t>(scaled_width) >
          SIZE_MAX / static_cast<size_t>(scaled_height) ||
      static_cast<size_t>(scaled_width) * static_cast<size_t>(scaled_height) >
          SIZE_MAX / 4u) {
    npdf_value_destroy(&page);
    g_last_error = "Invalid C11 render dimensions";
    return false;
  }
  size_t required = static_cast<size_t>(scaled_width) *
                    static_cast<size_t>(scaled_height) * 4u;
  g_render_buffer.resize(required);

  uint8_t* pixels = nullptr;
  size_t output_size = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  bool ok = false;
  do {
    ok = npdf_page_render_into_ex(
             doc, &page, scale, NPDF_PIXEL_FORMAT_RGBA,
             g_render_buffer.data(), g_render_buffer.size(), &pixels,
             &output_width, &output_height, &output_size) != 0;
  } while (ok && supply_builtin_fonts(doc));
  npdf_value_destroy(&page);
  if (!ok || pixels != g_render_buffer.data() ||
      output_size != static_cast<size_t>(output_width) * output_height * 4u) {
    clear_render_buffer_storage();
    g_last_error = "C11 page rendering failed";
    return false;
  }
  g_render_buffer.resize(output_size);
  g_render_width = output_width;
  g_render_height = output_height;
  g_last_error.clear();
  return true;
}

static bool render_page_with_selected_backend(const nanopdf::Pdf& pdf,
                                              const nanopdf::Page& page,
                                              int page_index,
                                              int width, int height,
                                              float dpi,
                                              int budget_ms = 0) {
  release_render_buffer_storage();
  g_last_render_interrupted = false;

  const bool can_reuse_backend = (&pdf == g_pdf);
  const uint32_t render_width = static_cast<uint32_t>(width);
  const uint32_t render_height = static_cast<uint32_t>(height);
  const float render_dpi = dpi > 0 ? dpi : 72.0f;

  if (can_reuse_backend &&
      g_cached_render_page.pdf == &pdf &&
      g_cached_render_page.page_index == page_index &&
      g_cached_render_page.backend == g_render_backend &&
      g_cached_render_page.width == render_width &&
      g_cached_render_page.height == render_height &&
      std::fabs(g_cached_render_page.dpi - render_dpi) < 0.001f &&
      !g_cached_render_page.pixels.empty()) {
    g_render_buffer = g_cached_render_page.pixels;
    g_render_width = g_cached_render_page.output_width;
    g_render_height = g_cached_render_page.output_height;
    return true;
  }

  std::unique_ptr<nanopdf::RenderBackend> local_backend;
  nanopdf::RenderBackend* backend = nullptr;
  if (can_reuse_backend) {
    const bool cache_matches =
        g_cached_render_backend &&
        g_cached_render_backend_kind == g_render_backend &&
        g_cached_render_width == render_width &&
        g_cached_render_height == render_height &&
        g_cached_render_pdf == &pdf;
    if (!cache_matches) {
      reset_cached_render_backend();
      g_cached_render_backend = nanopdf::make_backend(g_render_backend);
      if (!g_cached_render_backend) {
        g_last_error = std::string("Rendering backend not available: ") +
                       nanopdf::backend_kind_name(g_render_backend);
        return false;
      }
      if (!g_cached_render_backend->initialize(render_width, render_height)) {
        g_last_error = std::string("Failed to initialize ") +
                       nanopdf::backend_kind_name(g_render_backend) + " backend";
        reset_cached_render_backend();
        return false;
      }
      g_cached_render_backend_kind = g_render_backend;
      g_cached_render_width = render_width;
      g_cached_render_height = render_height;
      g_cached_render_pdf = &pdf;
    }
    backend = g_cached_render_backend.get();
  } else {
    local_backend = nanopdf::make_backend(g_render_backend);
    if (!local_backend) {
      g_last_error = std::string("Rendering backend not available: ") +
                     nanopdf::backend_kind_name(g_render_backend);
      return false;
    }
    if (!local_backend->initialize(render_width, render_height)) {
      g_last_error = std::string("Failed to initialize ") +
                     nanopdf::backend_kind_name(g_render_backend) + " backend";
      return false;
    }
    backend = local_backend.get();
  }

  nanopdf::RenderOptions options;
  options.dpi = render_dpi;

  // Time-budgeted rendering: bound the (synchronous) render to budget_ms so a
  // fast scroll doesn't block the main thread on one heavy page. The progress
  // callback fires every 5% of objects and aborts once the budget is spent;
  // the page reports `interrupted` and is left for a later, unbudgeted render.
  if (budget_ms > 0) {
    options.progress_percent_step = 5;
    options.progress_object_threshold = 1;
    const auto start = std::chrono::steady_clock::now();
    options.progress_callback =
        [start, budget_ms](const nanopdf::RenderProgressInfo&) -> bool {
          const auto elapsed =
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count();
          return elapsed < budget_ms;  // false -> abort the render
        };
  }

  // They draw the page's own coordinates from (0,0) to the size of the MediaBox, and then
  // turn the picture. So let that reach the far corner of the shown part, and cut it out.
  const ShownPage shown =
      shown_page(page, can_reuse_backend ? g_c11_pdf : nullptr, page_index);
  const double scale = render_dpi / 72.0 * shown.unit;
  options.dpi = static_cast<float>(72.0 * scale);
  const double reach[2] = {std::max(shown.box[2], 1.0), std::max(shown.box[3], 1.0)};
  const bool whole = shown.box[0] == 0 && shown.box[1] == 0;
  if (!whole && (reach[0] * scale > 16384 || reach[1] * scale > 16384 ||
                 reach[0] * scale * reach[1] * scale > 64e6)) {
    g_last_error = "The shown part of the page is too far out to draw";
    return false;
  }
  // The page is the caller's own, and only const here.
  auto& drawn = const_cast<nanopdf::Page&>(page);
  std::vector<double> media_box = {0, 0, reach[0], reach[1]};
  drawn.media_box.swap(media_box);
  auto result = backend->render_page(pdf, page, options);
  drawn.media_box.swap(media_box);
  if (result.success && !whole) {
    double left = shown.box[0], top = reach[1] - shown.box[3];
    if (shown.rotation == 90) {
      left = shown.box[1];
      top = shown.box[0];
    } else if (shown.rotation == 180) {
      left = reach[0] - shown.box[2];
      top = shown.box[1];
    } else if (shown.rotation == 270) {
      left = reach[1] - shown.box[3];
      top = reach[0] - shown.box[2];
    }
    const long x0 = std::lround(left * scale), y0 = std::lround(top * scale);
    const long w = std::max(1L, std::lround(shown.width * render_dpi / 72.0));
    const long h = std::max(1L, std::lround(shown.height * render_dpi / 72.0));
    std::vector<uint8_t> cut(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    const long from = std::max(0L, -x0);
    const long to = std::min(w, static_cast<long>(result.width) - x0);
    for (long y = 0; y < h && from < to; ++y) {
      if (y + y0 < 0 || y + y0 >= static_cast<long>(result.height)) continue;
      memcpy(&cut[static_cast<size_t>(y * w + from) * 4],
             &result.pixels[(static_cast<size_t>(y + y0) * result.width +
                             static_cast<size_t>(from + x0)) * 4],
             static_cast<size_t>(to - from) * 4);
    }
    result.pixels = std::move(cut);
    result.width = static_cast<uint32_t>(w);
    result.height = static_cast<uint32_t>(h);
  }
  if (result.interrupted) {
    g_last_render_interrupted = true;
    return false;  // not an error; caller keeps its current bitmap
  }
  if (!result.success) {
    g_last_error = result.error;
    return false;
  }

  g_render_buffer = std::move(result.pixels);
  g_render_width = result.width;
  g_render_height = result.height;
  if (can_reuse_backend && g_render_buffer.size() <= kMaxCachedRenderPageBytes) {
    g_cached_render_page.pdf = &pdf;
    g_cached_render_page.page_index = page_index;
    g_cached_render_page.backend = g_render_backend;
    g_cached_render_page.width = render_width;
    g_cached_render_page.height = render_height;
    g_cached_render_page.output_width = g_render_width;
    g_cached_render_page.output_height = g_render_height;
    g_cached_render_page.dpi = render_dpi;
    g_cached_render_page.pixels = g_render_buffer;
  } else if (can_reuse_backend) {
    reset_cached_render_page();
  }
  return true;
}

static bool backend_kind_from_wasm_id(int backend_id,
                                      nanopdf::BackendKind* out) {
  if (!out) return false;
  switch (backend_id) {
    case 0:
      *out = nanopdf::BackendKind::LightVG;
      return true;
    case 1:
      *out = nanopdf::BackendKind::ThorVG;
      return true;
    default:
      return false;
  }
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_render_backend_available(int backend_id) {
  if (backend_id == 2) return 1;
  nanopdf::BackendKind kind;
  if (!backend_kind_from_wasm_id(backend_id, &kind)) return 0;
  return nanopdf::backend_available(kind) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_render_backend() {
  if (g_render_backend_c11) return 2;
  switch (g_render_backend) {
    case nanopdf::BackendKind::LightVG: return 0;
    case nanopdf::BackendKind::ThorVG: return 1;
  }
  return -1;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_set_render_backend(int backend_id) {
  if (backend_id == 2) {
    if (!g_render_backend_c11) {
      clear_render_buffer_storage();
      g_render_backend_c11 = true;
      reset_cached_render_backend();
      reset_cached_render_page();
    }
    return 1;
  }
  nanopdf::BackendKind kind;
  if (!backend_kind_from_wasm_id(backend_id, &kind)) {
    g_last_error = "Unknown rendering backend";
    return 0;
  }
  if (!nanopdf::backend_available(kind)) {
    g_last_error = std::string("Rendering backend not available: ") +
                   nanopdf::backend_kind_name(kind);
    return 0;
  }
  if (g_render_backend_c11 || g_render_backend != kind) {
    clear_render_buffer_storage();
    g_render_backend_c11 = false;
    g_render_backend = kind;
    reset_cached_render_backend();
    reset_cached_render_page();
  }
  return 1;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_render_page(int page_index, int width, int height, float dpi) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_last_error = "Invalid page index or no PDF loaded";
    return 0;
  }

  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }

  if (g_render_backend_c11) {
    return render_page_with_c11(g_c11_pdf, page_index, width, dpi) ? 1 : 0;
  }

  const auto& page = g_pdf->catalog.pages[page_index];
  return render_page_with_selected_backend(*g_pdf, page, page_index, width, height, dpi) ? 1 : 0;
}

// Like nanopdf_render_page, but aborts the render once it has spent more than
// `budget_ms` milliseconds (the render checks the budget every 5% of objects).
// Returns: 1 = completed, 2 = interrupted by the budget (render buffer is not
// updated; the viewer should keep its current bitmap and re-render later
// without a budget), 0 = error. budget_ms <= 0 means "no budget".
EMSCRIPTEN_KEEPALIVE
int nanopdf_render_page_budget(int page_index, int width, int height, float dpi,
                               int budget_ms) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_last_error = "Invalid page index or no PDF loaded";
    return 0;
  }
  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }
  if (g_render_backend_c11) {
    return render_page_with_c11(g_c11_pdf, page_index, width, dpi) ? 1 : 0;
  }
  const auto& page = g_pdf->catalog.pages[page_index];
  if (render_page_with_selected_backend(*g_pdf, page, page_index, width, height,
                                        dpi, budget_ms)) {
    return 1;
  }
  return g_last_render_interrupted ? 2 : 0;
}

// True (1) if the most recent render was cut short by its time budget.
EMSCRIPTEN_KEEPALIVE
int nanopdf_last_render_interrupted() {
  return g_last_render_interrupted ? 1 : 0;
}

// Render a page as the document existed at a given incremental-update
// revision. `byte_len` is that revision's end offset (see
// nanopdf_get_revision_history -> revisions[].endOffset); the document is
// re-parsed from just the first `byte_len` bytes, which reconstructs the file
// state before any later incremental update. Output lands in the same render
// buffer as nanopdf_render_page. Used by the viewer's per-revision visual diff.
EMSCRIPTEN_KEEPALIVE
int nanopdf_render_revision_page(unsigned int byte_len, int page_index,
                                 int width, int height, float dpi) {
  if (!g_pdf || !g_pdf_data || g_pdf_size == 0) {
    g_last_error = "No PDF loaded";
    return 0;
  }
  if (byte_len == 0 || byte_len > g_pdf_size) {
    g_last_error = "Invalid revision byte length";
    return 0;
  }
  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }

  // Re-parse the truncated byte range as a standalone document snapshot.
  nanopdf::Pdf rev_pdf;
  if (!nanopdf::parse_from_memory(g_pdf_data, byte_len, &rev_pdf) ||
      !rev_pdf.load_document_structure()) {
    g_last_error = "Failed to parse revision snapshot";
    return 0;
  }
  if (page_index < 0 ||
      page_index >= static_cast<int>(rev_pdf.catalog.pages.size())) {
    g_last_error = "Page not present in this revision";
    return 0;
  }

  adopt_rotation(&rev_pdf, g_pdf_data, byte_len);
  const auto& page = rev_pdf.catalog.pages[page_index];
  return render_page_with_selected_backend(rev_pdf, page, page_index, width, height, dpi)
             ? 1
             : 0;
}

// Page count for a given revision snapshot (pages can be added across
// revisions, so the diff UI needs the per-revision count).
EMSCRIPTEN_KEEPALIVE
int nanopdf_get_revision_page_count(unsigned int byte_len) {
  if (!g_pdf || !g_pdf_data || g_pdf_size == 0) return 0;
  if (byte_len == 0 || byte_len > g_pdf_size) return 0;
  nanopdf::Pdf rev_pdf;
  if (!nanopdf::parse_from_memory(g_pdf_data, byte_len, &rev_pdf) ||
      !rev_pdf.load_document_structure()) {
    return 0;
  }
  return static_cast<int>(rev_pdf.catalog.pages.size());
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_get_render_buffer() {
  if (g_render_buffer.empty()) return nullptr;
  return g_render_buffer.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_get_render_buffer_size() {
  return g_render_buffer.size();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_get_render_buffer_capacity() {
  return g_render_buffer.capacity();
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_release_render_buffer() {
  release_render_buffer_storage();
}

EMSCRIPTEN_KEEPALIVE
uint32_t nanopdf_get_render_width() {
  return g_render_width;
}

EMSCRIPTEN_KEEPALIVE
uint32_t nanopdf_get_render_height() {
  return g_render_height;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_text(int page_index) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "";
    return g_text_buffer.c_str();
  }

  if (g_c11_pdf) {
    char* text = nullptr;
    size_t text_size = 0;
    if (npdf_document_extract_page_text(
            g_c11_pdf, static_cast<uint32_t>(page_index), &text,
            &text_size)) {
      g_text_buffer.assign(text ? text : "", text_size);
      std::free(text);
      return g_text_buffer.c_str();
    }
    std::free(text);
  }

  const auto& page = g_pdf->catalog.pages[page_index];
  g_text_buffer = nanopdf::extract_text_from_page(*g_pdf, page);
  return g_text_buffer.c_str();
}

// Extract a page's text from a specific revision snapshot. @byte_len is that
// revision's end offset (revisions[].endOffset); the document is re-parsed from
// just the first @byte_len bytes (same mechanism as
// nanopdf_render_revision_page). Used by the viewer's per-revision text diff.
// Returns "" if the page is absent in that revision.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_revision_text(unsigned int byte_len,
                                          int page_index) {
  g_text_buffer.clear();
  if (!g_pdf || !g_pdf_data || g_pdf_size == 0 || byte_len == 0 ||
      byte_len > g_pdf_size) {
    return g_text_buffer.c_str();
  }
  nanopdf::Pdf rev_pdf;
  if (!nanopdf::parse_from_memory(g_pdf_data, byte_len, &rev_pdf) ||
      !rev_pdf.load_document_structure()) {
    return g_text_buffer.c_str();
  }
  if (page_index < 0 ||
      page_index >= static_cast<int>(rev_pdf.catalog.pages.size())) {
    return g_text_buffer.c_str();
  }
  g_text_buffer =
      nanopdf::extract_text_from_page(rev_pdf, rev_pdf.catalog.pages[page_index]);
  return g_text_buffer.c_str();
}

// Helper to escape JSON strings
static std::string json_escape(const std::string& s) {
  std::string result;
  result.reserve(s.size() * 2);
  for (char c : s) {
    switch (c) {
      case '"': result += "\\\""; break;
      case '\\': result += "\\\\"; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default:
        if (c >= 0 && c < 32) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
          result += buf;
        } else {
          result += c;
        }
        break;
    }
  }
  return result;
}

// Helper to convert unicode codepoint to UTF-8
static std::string unicode_to_utf8(uint32_t codepoint) {
  std::string result;
  if (codepoint < 0x80) {
    result += static_cast<char>(codepoint);
  } else if (codepoint < 0x800) {
    result += static_cast<char>(0xC0 | (codepoint >> 6));
    result += static_cast<char>(0x80 | (codepoint & 0x3F));
  } else if (codepoint < 0x10000) {
    result += static_cast<char>(0xE0 | (codepoint >> 12));
    result += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    result += static_cast<char>(0x80 | (codepoint & 0x3F));
  } else {
    result += static_cast<char>(0xF0 | (codepoint >> 18));
    result += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
    result += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    result += static_cast<char>(0x80 | (codepoint & 0x3F));
  }
  return result;
}

static std::string quad_to_json(const nanopdf::TextQuad& q) {
  std::string json = "{";
  json += "\"x\":" + std::to_string(q.x) + ",";
  json += "\"y\":" + std::to_string(q.y) + ",";
  json += "\"width\":" + std::to_string(q.width) + ",";
  json += "\"height\":" + std::to_string(q.height) + ",";
  json += "\"points\":[";
  json += "{\"x\":" + std::to_string(q.x1) + ",\"y\":" + std::to_string(q.y1) + "},";
  json += "{\"x\":" + std::to_string(q.x2) + ",\"y\":" + std::to_string(q.y2) + "},";
  json += "{\"x\":" + std::to_string(q.x3) + ",\"y\":" + std::to_string(q.y3) + "},";
  json += "{\"x\":" + std::to_string(q.x4) + ",\"y\":" + std::to_string(q.y4) + "}";
  json += "]}";
  return json;
}

static std::string search_result_to_json(const nanopdf::TextSearchResult& match) {
  std::string json = "{";
  json += "\"page\":" + std::to_string(match.page_number);
  json += ",\"start\":" + std::to_string(match.char_index);
  json += ",\"end\":" + std::to_string(match.char_index + match.length);
  json += ",\"x\":" + std::to_string(match.x);
  json += ",\"y\":" + std::to_string(match.y);
  json += ",\"width\":" + std::to_string(match.width);
  json += ",\"height\":" + std::to_string(match.height);
  json += ",\"score\":" + std::to_string(match.score);
  json += ",\"fuzzy\":" + std::string(match.fuzzy ? "true" : "false");
  json += ",\"writingMode\":\"" + std::string(nanopdf::text_writing_mode_name(match.writing_mode)) + "\"";
  json += ",\"context\":\"" + json_escape(match.context) + "\"";
  json += ",\"quads\":[";
  for (size_t i = 0; i < match.quads.size(); ++i) {
    if (i > 0) json += ",";
    json += quad_to_json(match.quads[i]);
  }
  json += "]}";
  return json;
}

static std::string selection_to_json(const nanopdf::TextSelectionResult& selection) {
  std::string json = "{";
  json += "\"page\":" + std::to_string(selection.page_number);
  json += ",\"start\":" + std::to_string(selection.start);
  json += ",\"end\":" + std::to_string(selection.start + selection.length);
  json += ",\"length\":" + std::to_string(selection.length);
  json += ",\"text\":\"" + json_escape(selection.text) + "\"";
  json += ",\"bbox\":" + quad_to_json(selection.bounds);
  json += ",\"segments\":[";
  for (size_t i = 0; i < selection.segments.size(); ++i) {
    const auto& segment = selection.segments[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"start\":" + std::to_string(segment.start);
    json += ",\"end\":" + std::to_string(segment.start + segment.length);
    json += ",\"length\":" + std::to_string(segment.length);
    json += ",\"text\":\"" + json_escape(segment.text) + "\"";
    json += ",\"lineIndex\":" + std::to_string(segment.line_index);
    json += ",\"writingMode\":\"" + std::string(nanopdf::text_writing_mode_name(segment.writing_mode)) + "\"";
    json += ",\"quad\":" + quad_to_json(segment.quad);
    json += "}";
  }
  json += "]}";
  return json;
}

// Extract text with position info as JSON
// Returns: {"pageWidth":W,"pageHeight":H,"chars":[{"c":"X","x":0,"y":0,"w":10,"h":12,"fs":12,"fn":"Arial"},...],
//           "lines":[{"text":"...","x":0,"y":0,"w":100,"h":12,"baseline":10},...],
//           "words":[{"text":"...","x":0,"y":0,"w":50,"h":12},...]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_text_layout(int page_index) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "{\"error\":\"Invalid page index\"}";
    return g_text_buffer.c_str();
  }

  auto text_page = shown_text(page_index);

  if (!text_page) {
    g_text_buffer = "{\"error\":\"Failed to extract text layout\"}";
    return g_text_buffer.c_str();
  }

  // Build JSON response
  std::string json = "{";

  // Page dimensions
  json += "\"pageWidth\":" + std::to_string(text_page->page_width) + ",";
  json += "\"pageHeight\":" + std::to_string(text_page->page_height) + ",";
  json += "\"numColumns\":" + std::to_string(text_page->num_columns) + ",";

  // Characters with positions
  json += "\"chars\":[";
  for (size_t i = 0; i < text_page->chars.size(); ++i) {
    const auto& ch = text_page->chars[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"c\":\"" + json_escape(unicode_to_utf8(ch.unicode)) + "\",";
    json += "\"u\":" + std::to_string(ch.unicode) + ",";
    json += "\"x\":" + std::to_string(ch.x) + ",";
    json += "\"y\":" + std::to_string(ch.y) + ",";
    json += "\"w\":" + std::to_string(ch.width) + ",";
    json += "\"h\":" + std::to_string(ch.height) + ",";
    json += "\"fs\":" + std::to_string(ch.font_size) + ",";
    json += "\"fn\":\"" + json_escape(ch.font_name) + "\",";
    json += "\"rot\":" + std::to_string(ch.rotation) + ",";
    json += "\"writingMode\":\"" + std::string(nanopdf::text_writing_mode_name(ch.writing_mode)) + "\",";
    json += "\"quad\":" + quad_to_json(ch.quad) + ",";
    json += "\"charIndex\":" + std::to_string(ch.char_index) + ",";
    json += "\"li\":" + std::to_string(ch.line_index) + ",";
    json += "\"wi\":" + std::to_string(ch.word_index);
    json += "}";
  }
  json += "],";

  // Lines with bounding boxes
  json += "\"lines\":[";
  for (size_t i = 0; i < text_page->lines.size(); ++i) {
    const auto& line = text_page->lines[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"text\":\"" + json_escape(line.get_text()) + "\",";
    json += "\"x\":" + std::to_string(line.x) + ",";
    json += "\"y\":" + std::to_string(line.y) + ",";
    json += "\"w\":" + std::to_string(line.width) + ",";
    json += "\"h\":" + std::to_string(line.height) + ",";
    json += "\"baseline\":" + std::to_string(line.baseline) + ",";
    json += "\"rotation\":" + std::to_string(line.rotation) + ",";
    json += "\"writingMode\":\"" + std::string(nanopdf::text_writing_mode_name(line.writing_mode)) + "\",";
    json += "\"readingOrder\":" + std::to_string(line.reading_order) + ",";
    json += "\"isRtl\":" + std::string(line.is_rtl ? "true" : "false");
    json += "}";
  }
  json += "],";

  // Words with bounding boxes
  json += "\"words\":[";
  for (size_t i = 0; i < text_page->words.size(); ++i) {
    const auto& word = text_page->words[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"text\":\"" + json_escape(word.get_text()) + "\",";
    json += "\"x\":" + std::to_string(word.x) + ",";
    json += "\"y\":" + std::to_string(word.y) + ",";
    json += "\"w\":" + std::to_string(word.width) + ",";
    json += "\"h\":" + std::to_string(word.height) + ",";
    json += "\"writingMode\":\"" + std::string(nanopdf::text_writing_mode_name(word.writing_mode)) + "\",";
    json += "\"lineIndex\":" + std::to_string(word.line_index);
    json += "}";
  }
  json += "]";

  json += "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Get text in a rectangular region
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_text_in_rect(int page_index, double x1, double y1, double x2, double y2) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "";
    return g_text_buffer.c_str();
  }

  const npdf_text_page* page = page_text(page_index);
  g_text_buffer = page ? select_rect(*page, x1, y1, x2, y2).text : "";
  return g_text_buffer.c_str();
}

// Find text occurrences, returns JSON array of character indices
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_find_text(int page_index, const char* search_term) {
  if (!g_pdf || page_index < 0 || !search_term ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "[]";
    return g_text_buffer.c_str();
  }

  auto results = search_shown(page_index, search_term, false);

  std::string json = "[";
  for (size_t i = 0; i < results.size(); ++i) {
    if (i > 0) json += ",";
    json += std::to_string(results[i].char_index);
  }
  json += "]";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Search text on selected pages. fuzzy=0 returns exact matches only.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_search_text(const char* search_term, const char* page_indices,
                                int case_sensitive, int fuzzy, int max_results) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  if (!search_term || strlen(search_term) == 0) {
    g_text_buffer = "{\"error\":\"Empty search term\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  std::string indices_str(page_indices ? page_indices : "all");
  if (indices_str == "all") {
    for (size_t i = 0; i < g_pdf->catalog.pages.size(); ++i) {
      pages.push_back(static_cast<int>(i));
    }
  } else {
    size_t pos = 0;
    while ((pos = indices_str.find(',')) != std::string::npos) {
      int idx = nanopdf::stoi_or(indices_str.substr(0, pos).c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) pages.push_back(idx);
      indices_str.erase(0, pos + 1);
    }
    if (!indices_str.empty()) {
      int idx = nanopdf::stoi_or(indices_str.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) pages.push_back(idx);
    }
  }

  std::string search(search_term);
  std::string json = "{\"searchTerm\":\"" + json_escape(search) + "\",\"results\":[";
  bool first = true;
  int total = 0;
  std::string unreadable;
  for (int page_idx : pages) {
    if (is_unreadable(page_idx))
      unreadable += (unreadable.empty() ? "" : ",") + std::to_string(page_idx);
    auto matches = search_shown(page_idx, search, case_sensitive != 0,
                                max_results < 0 ? SIZE_MAX : static_cast<size_t>(max_results));
    for (auto& match : matches) {
      if (!fuzzy && match.fuzzy) continue;
      if (!first) json += ",";
      first = false;
      match.page_number = static_cast<uint32_t>(page_idx);
      json += search_result_to_json(match);
      total++;
      if (max_results >= 0 && total >= max_results) break;
    }
    if (max_results >= 0 && total >= max_results) break;
  }
  json += "],\"totalMatches\":" + std::to_string(total) + ",\"unreadablePages\":[" +
          unreadable + "]}";
  g_text_buffer = json;
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_select_text_range(int page_index, int start, int length) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size()) ||
      start < 0 || length < 0) {
    g_text_buffer = "{\"error\":\"Invalid range selection\"}";
    return g_text_buffer.c_str();
  }

  const npdf_text_page* page = page_text(page_index);
  if (!page) {
    g_text_buffer = "{\"error\":\"Failed to extract text layout\"}";
    return g_text_buffer.c_str();
  }

  auto selection = select_range(*page, static_cast<size_t>(start), static_cast<size_t>(length));
  selection.page_number = static_cast<uint32_t>(page_index);
  g_text_buffer = selection_to_json(selection);
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_select_text_points(int page_index, double start_x,
                                       double start_y, double end_x,
                                       double end_y) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "{\"error\":\"Invalid point selection\"}";
    return g_text_buffer.c_str();
  }

  const npdf_text_page* page = page_text(page_index);
  if (!page) {
    g_text_buffer = "{\"error\":\"Failed to extract text layout\"}";
    return g_text_buffer.c_str();
  }

  // From the character nearest to one point to the one nearest to the other. One of them
  // has to be on text, or there has to be some between them.
  size_t first = 0, last = 0;
  double first_distance = 0, last_distance = 0;
  bool on_text =
      npdf_text_page_nearest(page, start_x, page->height - start_y, &first, &first_distance) &&
      npdf_text_page_nearest(page, end_x, page->height - end_y, &last, &last_distance);
  if (on_text) {
    const auto close = [&](size_t i, double distance) {
      return distance <= std::max(4.0, page->chars[i].size * 0.5);
    };
    on_text = close(first, first_distance) || close(last, last_distance) ||
              !select_rect(*page, start_x, start_y, end_x, end_y).segments.empty();
  }
  if (!on_text) {
    g_text_buffer = "{\"error\":\"No text at selection endpoint\"}";
    return g_text_buffer.c_str();
  }
  if (first > last) std::swap(first, last);
  auto selection = select_range(*page, first, last - first + 1);
  selection.page_number = static_cast<uint32_t>(page_index);
  g_text_buffer = selection_to_json(selection);
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_select_text_rect(int page_index, double x1, double y1,
                                    double x2, double y2) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "{\"error\":\"Invalid rectangle selection\"}";
    return g_text_buffer.c_str();
  }

  const npdf_text_page* page = page_text(page_index);
  if (!page) {
    g_text_buffer = "{\"error\":\"Failed to extract text layout\"}";
    return g_text_buffer.c_str();
  }

  auto selection = select_rect(*page, x1, y1, x2, y2);
  selection.page_number = static_cast<uint32_t>(page_index);
  g_text_buffer = selection_to_json(selection);
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_last_error() {
  return g_last_error.c_str();
}

// ============================================================
// Document Management (for editing/concatenation)
// ============================================================

// Load a PDF document for editing, returns document ID
EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_load(const uint8_t* data, size_t size) {
  if (!data || size == 0) {
    g_last_error = "Invalid input data";
    return -1;
  }

  DocumentInfo doc;
  doc.data.assign(data, data + size);
  doc.pdf = new nanopdf::Pdf();

  if (!nanopdf::parse_from_memory(doc.data.data(), doc.data.size(), doc.pdf)) {
    g_last_error = "Failed to parse PDF";
    delete doc.pdf;
    return -1;
  }

  if (!doc.pdf->load_document_structure()) {
    g_last_error = "Failed to parse document catalog";
    delete doc.pdf;
    return -1;
  }
  doc.c11 = open_c11(doc.data.data(), doc.data.size());
  adopt_rotation(doc.pdf, doc.c11);

  // Store page info
  for (size_t i = 0; i < doc.pdf->catalog.pages.size(); i++) {
    const auto& page = doc.pdf->catalog.pages[i];
    PageInfo pinfo;
    pinfo.source_doc_id = g_next_doc_id;
    pinfo.source_page_index = static_cast<int>(i);

    const ShownPage shown = shown_page(page, doc.c11, static_cast<int>(i));
    pinfo.width = shown.width;
    pinfo.height = shown.height;

    pinfo.rotation = 0;  // beyond the page's own
    pinfo.crop_x = 0;
    pinfo.crop_y = 0;
    pinfo.crop_w = pinfo.width;
    pinfo.crop_h = pinfo.height;

    doc.pages.push_back(pinfo);
  }

  int doc_id = g_next_doc_id++;
  g_documents[doc_id] = std::move(doc);

  return doc_id;
}

// Get page count in a loaded document
EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_get_page_count(int doc_id) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) return 0;
  return static_cast<int>(it->second.pages.size());
}

// Get page width from a loaded document
EMSCRIPTEN_KEEPALIVE
float nanopdf_doc_get_page_width(int doc_id, int page_index) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) return 0.0f;
  if (page_index < 0 || page_index >= static_cast<int>(it->second.pages.size())) return 0.0f;
  return static_cast<float>(it->second.pages[page_index].width);
}

// Get page height from a loaded document
EMSCRIPTEN_KEEPALIVE
float nanopdf_doc_get_page_height(int doc_id, int page_index) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) return 0.0f;
  if (page_index < 0 || page_index >= static_cast<int>(it->second.pages.size())) return 0.0f;
  return static_cast<float>(it->second.pages[page_index].height);
}

// Close a loaded document
EMSCRIPTEN_KEEPALIVE
void nanopdf_doc_close(int doc_id) {
  auto it = g_documents.find(doc_id);
  if (it != g_documents.end()) {
    if (it->second.c11) npdf_document_close(it->second.c11);
    if (it->second.pdf) {
      delete it->second.pdf;
    }
    g_documents.erase(it);
  }
}

// Render a page from loaded document. With nanopdf-c if that can open it, as only it draws
// filled fields, and with the layers that the viewed document shows.
EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_render_page(int doc_id, int page_index, int width, int height, float dpi) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) {
    g_last_error = "Document not found";
    return 0;
  }

  if (!it->second.pdf || page_index < 0 ||
      page_index >= static_cast<int>(it->second.pdf->catalog.pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }

  if (npdf_document* doc = it->second.c11) {
    set_fallback_fonts(doc);
    const uint32_t layers = g_c11_pdf ? npdf_document_layer_count(g_c11_pdf) : 0;
    if (layers == npdf_document_layer_count(doc)) {
      for (int visible = 0; visible < 2; ++visible)  // showing one can hide others
        for (uint32_t i = 0; i < layers; ++i) {
          npdf_layer_info layer = {};
          if (npdf_document_layer_info(g_c11_pdf, i, &layer) && !layer.heading &&
              layer.visible == visible)
            npdf_document_set_layer_visible(doc, i, visible);
        }
    }
    const bool ok = render_page_with_c11(doc, page_index, width, dpi);
    if (g_c11_pdf)  // for nanopdf_take_missing_fonts
      npdf_fallback_font_note_missing(g_c11_pdf, npdf_fallback_font_take_missing(doc));
    return ok ? 1 : 0;
  }
  const auto& page = it->second.pdf->catalog.pages[page_index];
  return render_page_with_selected_backend(*it->second.pdf, page, page_index, width, height, dpi) ? 1 : 0;
}

// ============================================================
// Working Document Operations
// ============================================================

// Clear working document
EMSCRIPTEN_KEEPALIVE
void nanopdf_work_clear() {
  g_working_pages.clear();
  g_page_annotations.clear();
}

// Get working page count
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_get_page_count() {
  return static_cast<int>(g_working_pages.size());
}

// Add page from loaded document to working document
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_add_page(int doc_id, int page_index) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) {
    g_last_error = "Document not found";
    return -1;
  }

  if (page_index < 0 || page_index >= static_cast<int>(it->second.pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  PageInfo pinfo = it->second.pages[page_index];
  g_working_pages.push_back(pinfo);

  return static_cast<int>(g_working_pages.size() - 1);
}

// Add all pages from a document
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_add_all_pages(int doc_id) {
  auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) {
    g_last_error = "Document not found";
    return -1;
  }

  int first_index = static_cast<int>(g_working_pages.size());
  for (const auto& page : it->second.pages) {
    g_working_pages.push_back(page);
  }

  return first_index;
}

// Remove page from working document
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_remove_page(int page_index) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  g_working_pages.erase(g_working_pages.begin() + page_index);
  g_page_annotations.erase(page_index);

  // Shift annotation indices
  std::map<int, std::vector<Annotation>> new_annotations;
  for (auto& kv : g_page_annotations) {
    if (kv.first > page_index) {
      new_annotations[kv.first - 1] = std::move(kv.second);
    } else {
      new_annotations[kv.first] = std::move(kv.second);
    }
  }
  g_page_annotations = std::move(new_annotations);

  return 1;
}

// Move page in working document
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_move_page(int from_index, int to_index) {
  if (from_index < 0 || from_index >= static_cast<int>(g_working_pages.size()) ||
      to_index < 0 || to_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  if (from_index == to_index) return 1;

  PageInfo page = g_working_pages[from_index];
  g_working_pages.erase(g_working_pages.begin() + from_index);
  g_working_pages.insert(g_working_pages.begin() + to_index, page);

  // Also move annotations
  auto annot_it = g_page_annotations.find(from_index);
  std::vector<Annotation> annots;
  if (annot_it != g_page_annotations.end()) {
    annots = std::move(annot_it->second);
    g_page_annotations.erase(annot_it);
  }

  // Rebuild annotation map with shifted indices
  std::map<int, std::vector<Annotation>> new_annotations;
  for (auto& kv : g_page_annotations) {
    int new_idx = kv.first;
    if (from_index < to_index) {
      if (kv.first > from_index && kv.first <= to_index) {
        new_idx = kv.first - 1;
      }
    } else {
      if (kv.first >= to_index && kv.first < from_index) {
        new_idx = kv.first + 1;
      }
    }
    new_annotations[new_idx] = std::move(kv.second);
  }
  new_annotations[to_index] = std::move(annots);
  g_page_annotations = std::move(new_annotations);

  return 1;
}

// Get working page width
EMSCRIPTEN_KEEPALIVE
float nanopdf_work_get_page_width(int page_index) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    return 0.0f;
  }
  const auto& pinfo = g_working_pages[page_index];
  // Account for rotation
  if (pinfo.rotation == 90 || pinfo.rotation == 270) {
    return static_cast<float>(pinfo.crop_h);
  }
  return static_cast<float>(pinfo.crop_w);
}

// Get working page height
EMSCRIPTEN_KEEPALIVE
float nanopdf_work_get_page_height(int page_index) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    return 0.0f;
  }
  const auto& pinfo = g_working_pages[page_index];
  // Account for rotation
  if (pinfo.rotation == 90 || pinfo.rotation == 270) {
    return static_cast<float>(pinfo.crop_w);
  }
  return static_cast<float>(pinfo.crop_h);
}

// Get page rotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_get_rotation(int page_index) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    return 0;
  }
  return g_working_pages[page_index].rotation;
}

// Rotate page (angle: 0, 90, 180, 270)
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_rotate_page(int page_index, int angle) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  // Normalize angle
  angle = ((angle % 360) + 360) % 360;
  if (angle != 0 && angle != 90 && angle != 180 && angle != 270) {
    g_last_error = "Rotation must be 0, 90, 180, or 270";
    return 0;
  }

  g_working_pages[page_index].rotation = angle;
  return 1;
}

// Crop page
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_crop_page(int page_index, float x, float y, float w, float h) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  auto& pinfo = g_working_pages[page_index];

  // Validate crop box
  if (x < 0 || y < 0 || w <= 0 || h <= 0 ||
      x + w > pinfo.width || y + h > pinfo.height) {
    g_last_error = "Invalid crop box";
    return 0;
  }

  pinfo.crop_x = x;
  pinfo.crop_y = y;
  pinfo.crop_w = w;
  pinfo.crop_h = h;

  return 1;
}

// Reset crop
EMSCRIPTEN_KEEPALIVE
int nanopdf_work_reset_crop(int page_index) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return 0;
  }

  auto& pinfo = g_working_pages[page_index];
  pinfo.crop_x = 0;
  pinfo.crop_y = 0;
  pinfo.crop_w = pinfo.width;
  pinfo.crop_h = pinfo.height;

  return 1;
}

// ============================================================
// Annotations
// ============================================================

// Add text annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_text(int page_index, float x, float y,
                           const char* text, const char* font_name, float font_size,
                           float r, float g, float b, float a) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  Annotation annot;
  annot.type = 0;  // Text
  annot.x1 = x;
  annot.y1 = y;
  annot.x2 = 0;
  annot.y2 = 0;
  annot.r = r;
  annot.g = g;
  annot.b = b;
  annot.a = a;
  annot.text = text ? text : "";
  annot.font_name = font_name ? font_name : "Helvetica";
  annot.font_size = font_size > 0 ? font_size : 12;
  annot.line_width = 0;
  annot.filled = false;

  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Add line annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_line(int page_index, float x1, float y1, float x2, float y2,
                           float line_width, float r, float g, float b, float a) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  Annotation annot;
  annot.type = 1;  // Line
  annot.x1 = x1;
  annot.y1 = y1;
  annot.x2 = x2;
  annot.y2 = y2;
  annot.r = r;
  annot.g = g;
  annot.b = b;
  annot.a = a;
  annot.line_width = line_width > 0 ? line_width : 1;
  annot.filled = false;

  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Add rectangle annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_rect(int page_index, float x, float y, float w, float h,
                           float line_width, float r, float g, float b, float a, int filled) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  Annotation annot;
  annot.type = 2;  // Rectangle
  annot.x1 = x;
  annot.y1 = y;
  annot.x2 = w;  // Width
  annot.y2 = h;  // Height
  annot.r = r;
  annot.g = g;
  annot.b = b;
  annot.a = a;
  annot.line_width = line_width > 0 ? line_width : 1;
  annot.filled = (filled != 0);

  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Add oval/ellipse annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_oval(int page_index, float cx, float cy, float rx, float ry,
                           float line_width, float r, float g, float b, float a, int filled) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  Annotation annot;
  annot.type = 3;  // Oval
  annot.x1 = cx;
  annot.y1 = cy;
  annot.x2 = rx;  // Radius X
  annot.y2 = ry;  // Radius Y
  annot.r = r;
  annot.g = g;
  annot.b = b;
  annot.a = a;
  annot.line_width = line_width > 0 ? line_width : 1;
  annot.filled = (filled != 0);

  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Add highlight annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_highlight(int page_index, float x, float y, float w, float h,
                                float r, float g, float b, float a) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }

  Annotation annot;
  annot.type = 4;  // Highlight
  annot.x1 = x;
  annot.y1 = y;
  annot.x2 = w;
  annot.y2 = h;
  annot.r = r;
  annot.g = g;
  annot.b = b;
  annot.a = a;
  annot.line_width = 0;
  annot.filled = true;

  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Register an image (PNG/JPEG bytes) for use as a stamp. Returns an id (>=0),
// or -1 if the image cannot be decoded.
EMSCRIPTEN_KEEPALIVE
int nanopdf_register_stamp_image(const uint8_t* data, size_t len) {
  if (!data || len == 0) {
    g_last_error = "Invalid image data";
    return -1;
  }
  // Validate it decodes before storing.
  nanopdf::ImageData img = nanopdf::ImageData::FromMemory(data, len);
  if (!img.valid()) {
    g_last_error = "Unsupported or corrupt image";
    return -1;
  }
  int id = g_next_stamp_id++;
  g_stamp_images[id].assign(data, data + len);
  return id;
}

// Add an image-stamp annotation. (x,y) is the lower-left corner; (w,h) the size
// in page points. image_id comes from nanopdf_register_stamp_image.
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_add_image(int page_index, float x, float y, float w, float h,
                            int image_id) {
  if (page_index < 0 || page_index >= static_cast<int>(g_working_pages.size())) {
    g_last_error = "Invalid page index";
    return -1;
  }
  if (g_stamp_images.find(image_id) == g_stamp_images.end()) {
    g_last_error = "Unknown image id";
    return -1;
  }
  Annotation annot;
  annot.type = 5;  // Image stamp
  annot.x1 = x;
  annot.y1 = y;
  annot.x2 = w;
  annot.y2 = h;
  annot.r = annot.g = annot.b = annot.a = 1.0;
  annot.line_width = 0;
  annot.filled = false;
  annot.image_id = image_id;
  g_page_annotations[page_index].push_back(annot);
  return static_cast<int>(g_page_annotations[page_index].size() - 1);
}

// Remove annotation
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_remove(int page_index, int annot_index) {
  auto it = g_page_annotations.find(page_index);
  if (it == g_page_annotations.end()) {
    g_last_error = "No annotations on page";
    return 0;
  }

  if (annot_index < 0 || annot_index >= static_cast<int>(it->second.size())) {
    g_last_error = "Invalid annotation index";
    return 0;
  }

  it->second.erase(it->second.begin() + annot_index);
  return 1;
}

// Clear all annotations on a page
EMSCRIPTEN_KEEPALIVE
void nanopdf_annot_clear_page(int page_index) {
  g_page_annotations.erase(page_index);
}

// Get annotation count on a page
EMSCRIPTEN_KEEPALIVE
int nanopdf_annot_get_count(int page_index) {
  auto it = g_page_annotations.find(page_index);
  if (it == g_page_annotations.end()) return 0;
  return static_cast<int>(it->second.size());
}

// ============================================================
// PDF Export
// ============================================================

// Set export render quality (1-4, default 2)
// 1 = 72 DPI (fast, smaller files)
// 2 = 144 DPI (good quality, default)
// 3 = 216 DPI (high quality)
// 4 = 288 DPI (maximum quality, large files)
EMSCRIPTEN_KEEPALIVE
void nanopdf_export_set_quality(int scale) {
  if (scale < 1) scale = 1;
  if (scale > 4) scale = 4;
  g_export_render_scale = scale;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_export_get_quality() {
  return g_export_render_scale;
}

// Configure password protection for writer-backed PDF export.
// algorithm: 1=RC4-40, 2=RC4-128, 3=AES-128, 4=AES-256.
EMSCRIPTEN_KEEPALIVE
int nanopdf_export_set_passwords(const char* user_password,
                                 const char* owner_password,
                                 int algorithm) {
  std::string user = user_password ? user_password : "";
  std::string owner = owner_password ? owner_password : "";
  if (user.empty() && owner.empty()) {
    g_export_encryption_enabled = false;
    g_export_encryption_config = nanopdf::EncryptionConfig();
    return 1;
  }

  if (owner.empty()) {
    owner = user;
  }
  if (owner.empty()) {
    g_last_error = "Owner password is required for encryption";
    return 0;
  }

  nanopdf::EncryptionConfig config;
  switch (algorithm) {
    case 1:
      config.algorithm = nanopdf::EncryptionAlgorithm::RC4_40;
      break;
    case 2:
      config.algorithm = nanopdf::EncryptionAlgorithm::RC4_128;
      break;
    case 4:
      config.algorithm = nanopdf::EncryptionAlgorithm::AES_256;
      break;
    case 3:
    default:
      config.algorithm = nanopdf::EncryptionAlgorithm::AES_128;
      break;
  }
  config.user_password = user;
  config.owner_password = owner;
  config.permissions = nanopdf::UserPermissions::view_only();
  config.permissions.allow_print = true;
  config.permissions.allow_copy = false;
  config.encrypt_metadata = true;

  g_export_encryption_config = config;
  g_export_encryption_enabled = true;
  return 1;
}

static std::vector<uint8_t> g_output_buffer;

// Helper: Render a source page and add it to the writer
// Returns image name or empty string on failure
static std::string render_source_page_to_image(
    nanopdf::PdfWriter* writer,
    const DocumentInfo& doc,
    int source_page_index,
    const PageInfo& pinfo,
    int render_scale = 2) {  // 2x resolution for quality

  if (!doc.pdf || source_page_index < 0 ||
      source_page_index >= static_cast<int>(doc.pdf->catalog.pages.size())) {
    return "";
  }

  if (pinfo.width <= 0 || pinfo.height <= 0) return "";
  nanopdf::ImageData img;
  img.channels = 3;
  img.format = nanopdf::ImageFormat::Unknown;

  // The C++ renderers do not draw the values of filled fields.
  if (doc.c11 && (g_render_backend_c11 || npdf_document_form_field_count(doc.c11) > 0)) {
    uint8_t* pixels = nullptr;
    uint32_t width = 0, height = 0;
    size_t size = 0;
    int ok = 0;
    do {
      std::free(pixels);
      pixels = nullptr;
      npdf_render_context* context = npdf_render_context_create(doc.c11, 0);
      if (!context) break;
      ok = npdf_render_context_page(context, static_cast<uint32_t>(source_page_index),
                                    render_scale, 8192, NPDF_PIXEL_FORMAT_RGB, &pixels, &width,
                                    &height, &size);
      npdf_render_context_destroy(context);
    } while (ok && supply_builtin_fonts(doc.c11));
    // For nanopdf_take_missing_fonts.
    if (g_c11_pdf)
      npdf_fallback_font_note_missing(g_c11_pdf, npdf_fallback_font_take_missing(doc.c11));
    if (ok && pixels) img.raw_data.assign(pixels, pixels + size);
    std::free(pixels);
    img.width = static_cast<int>(width);
    img.height = static_cast<int>(height);
  }
  if (img.raw_data.empty()) {
    const auto& page = doc.pdf->catalog.pages[source_page_index];
    if (!render_page_with_selected_backend(
            *doc.pdf, page, source_page_index, static_cast<int>(pinfo.width * render_scale),
            static_cast<int>(pinfo.height * render_scale), 72.0f * render_scale))
      return "";
    img.raw_data.reserve(g_render_buffer.size() / 4 * 3);
    for (size_t i = 0; i + 3 < g_render_buffer.size(); i += 4) {
      const float alpha = g_render_buffer[i + 3] / 255.0f;
      for (size_t c = 0; c < 3; ++c)
        img.raw_data.push_back(
            static_cast<uint8_t>(g_render_buffer[i + c] * alpha + 255 * (1 - alpha)));
    }
    img.width = static_cast<int>(g_render_width);
    img.height = static_cast<int>(g_render_height);
    release_render_buffer_storage();
  }
  return writer->add_image(img, nanopdf::ImageCompression::DCT);
}

// Export working document to PDF
EMSCRIPTEN_KEEPALIVE
int nanopdf_export_pdf() {
  if (g_working_pages.empty()) {
    g_last_error = "No pages to export";
    return 0;
  }

  if (g_writer) {
    delete g_writer;
  }
  g_writer = new nanopdf::PdfWriter();
  g_writer->set_title("nanopdf Document");
  g_writer->set_creator("nanopdf WASM");
  if (g_export_encryption_enabled) {
    g_writer->set_encryption(g_export_encryption_config);
    if (!g_writer->is_encrypted()) {
      g_last_error = "Failed to enable PDF encryption";
      return 0;
    }
  }

  std::string std_font = g_writer->add_standard_font(nanopdf::StandardFont::Helvetica);

  // Pre-render all source pages to images
  for (auto& kv : g_documents) set_fallback_fonts(kv.second.c11);
  std::vector<std::string> page_images(g_working_pages.size());
  for (size_t i = 0; i < g_working_pages.size(); i++) {
    const auto& pinfo = g_working_pages[i];
    if (pinfo.source_doc_id >= 0) {
      auto doc_it = g_documents.find(pinfo.source_doc_id);
      if (doc_it != g_documents.end()) {
        page_images[i] = render_source_page_to_image(
            g_writer, doc_it->second, pinfo.source_page_index, pinfo,
            g_export_render_scale);
        if (page_images[i].empty()) {
          g_last_error = "Page " + std::to_string(i + 1) + " could not be drawn";
          return 0;
        }
      }
    }
  }

  for (size_t i = 0; i < g_working_pages.size(); i++) {
    const auto& pinfo = g_working_pages[i];

    // Calculate page size accounting for rotation
    double page_w, page_h;
    if (pinfo.rotation == 90 || pinfo.rotation == 270) {
      page_w = pinfo.crop_h;
      page_h = pinfo.crop_w;
    } else {
      page_w = pinfo.crop_w;
      page_h = pinfo.crop_h;
    }

    nanopdf::PageSize size{page_w, page_h};

    // Get annotations for this page
    std::vector<Annotation>* annots = nullptr;
    auto annot_it = g_page_annotations.find(static_cast<int>(i));
    if (annot_it != g_page_annotations.end()) {
      annots = &annot_it->second;
    }

    // Pre-register image-stamp resources on the writer (PageBuilder cannot add
    // resources, only draw them), recording the resolved name per annotation.
    if (annots) {
      for (auto& annot : *annots) {
        if (annot.type == 5 && annot.image_name.empty()) {
          auto sit = g_stamp_images.find(annot.image_id);
          if (sit != g_stamp_images.end()) {
            nanopdf::ImageData img =
                nanopdf::ImageData::FromMemory(sit->second.data(), sit->second.size());
            if (img.valid()) {
              annot.image_name = img.has_alpha() ? g_writer->add_image_with_alpha(img)
                                                 : g_writer->add_image(img);
            }
          }
        }
      }
    }

    // Capture image name for this page
    std::string img_name = page_images[i];
    int rotation = pinfo.rotation;

    g_writer->add_page(size, [&pinfo, &std_font, annots, page_w, page_h, img_name, rotation](nanopdf::PageBuilder& builder) {
      // Draw background (white)
      builder.save_state();
      builder.set_fill_color(1.0, 1.0, 1.0);
      builder.rectangle(0, 0, page_w, page_h);
      builder.fill();
      builder.restore_state();

      // Draw source page content as image
      if (!img_name.empty()) {
        builder.save_state();

        // Handle rotation, which is clockwise
        if (rotation == 90) {
          builder.concat_matrix(0, -1, 1, 0, 0, page_h);
          builder.draw_image(img_name, 0, 0, page_h, page_w);
        } else if (rotation == 180) {
          builder.concat_matrix(-1, 0, 0, -1, page_w, page_h);
          builder.draw_image(img_name, 0, 0, page_w, page_h);
        } else if (rotation == 270) {
          builder.concat_matrix(0, 1, -1, 0, page_w, 0);
          builder.draw_image(img_name, 0, 0, page_h, page_w);
        } else {
          // No rotation
          builder.draw_image(img_name, 0, 0, page_w, page_h);
        }

        builder.restore_state();
      }

      // Draw annotations
      if (annots) {
        for (const auto& annot : *annots) {
          builder.save_state();

          if (annot.a < 1.0) {
            builder.set_fill_alpha(annot.a);
            builder.set_stroke_alpha(annot.a);
          }

          switch (annot.type) {
            case 0:  // Text
              builder.begin_text();
              builder.set_font(std_font, annot.font_size);
              builder.set_fill_color(annot.r, annot.g, annot.b);
              builder.show_text_at(annot.x1, annot.y1, annot.text);
              builder.end_text();
              break;

            case 1:  // Line
              builder.set_line_width(annot.line_width);
              builder.set_stroke_color(annot.r, annot.g, annot.b);
              builder.move_to(annot.x1, annot.y1);
              builder.line_to(annot.x2, annot.y2);
              builder.stroke();
              break;

            case 2:  // Rectangle
              builder.set_line_width(annot.line_width);
              if (annot.filled) {
                builder.set_fill_color(annot.r, annot.g, annot.b);
                builder.rectangle(annot.x1, annot.y1, annot.x2, annot.y2);
                builder.fill();
              } else {
                builder.set_stroke_color(annot.r, annot.g, annot.b);
                builder.rectangle(annot.x1, annot.y1, annot.x2, annot.y2);
                builder.stroke();
              }
              break;

            case 3:  // Oval
              builder.set_line_width(annot.line_width);
              if (annot.filled) {
                builder.set_fill_color(annot.r, annot.g, annot.b);
              } else {
                builder.set_stroke_color(annot.r, annot.g, annot.b);
              }
              // Approximate ellipse with bezier curves
              {
                double cx = annot.x1, cy = annot.y1;
                double rx = annot.x2, ry = annot.y2;
                double k = 0.5522847498;  // Magic number for circle approximation
                builder.move_to(cx + rx, cy);
                builder.curve_to(cx + rx, cy + ry*k, cx + rx*k, cy + ry, cx, cy + ry);
                builder.curve_to(cx - rx*k, cy + ry, cx - rx, cy + ry*k, cx - rx, cy);
                builder.curve_to(cx - rx, cy - ry*k, cx - rx*k, cy - ry, cx, cy - ry);
                builder.curve_to(cx + rx*k, cy - ry, cx + rx, cy - ry*k, cx + rx, cy);
                builder.close_path();
              }
              if (annot.filled) {
                builder.fill();
              } else {
                builder.stroke();
              }
              break;

            case 4:  // Highlight
              builder.set_fill_color(annot.r, annot.g, annot.b);
              builder.rectangle(annot.x1, annot.y1, annot.x2, annot.y2);
              builder.fill();
              break;

            case 5:  // Image stamp (x1,y1 = lower-left; x2,y2 = w,h)
              if (!annot.image_name.empty()) {
                builder.draw_image(annot.image_name, annot.x1, annot.y1,
                                   annot.x2, annot.y2);
              }
              break;
          }

          builder.restore_state();
        }
      }
    });
  }

  // Write to memory
  g_output_buffer.clear();
  auto result = g_writer->write_to_memory(g_output_buffer);

  if (!result.success) {
    g_last_error = result.error;
    return 0;
  }

  return 1;
}

// Get export buffer pointer
EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_export_get_buffer() {
  if (g_output_buffer.empty()) return nullptr;
  return g_output_buffer.data();
}

// Decrypt a password-protected PDF, so that both readers can open it. `password`
// is the user's or the owner's (UTF-8). Returns 1 with the plain PDF in the
// export buffer, 2 if the file opens as it is, -1 if this password is not the
// right one, and 0 on failure.
EMSCRIPTEN_KEEPALIVE
int nanopdf_unlock_pdf(const uint8_t* data, size_t size, const char* password) {
  g_output_buffer.clear();
  if (!data || size == 0 || !password) {
    g_last_error = "Invalid input data";
    return 0;
  }
  npdf_document_out opened = {};
  if (!npdf_document_open_password(data, size, password, &opened) || !opened.doc) {
    if (opened.doc) npdf_document_close(opened.doc);
    g_last_error = "Failed to parse PDF";
    return 0;
  }
  const bool encrypted = npdf_document_has_encryption(opened.doc) != 0;
  const bool locked = npdf_document_is_encrypted(opened.doc) != 0;
  const bool supported = !encrypted ||
      npdf_document_security(opened.doc)->algorithm != NPDF_ENC_NONE;
  npdf_document_close(opened.doc);
  if (!supported) {
    g_last_error = "This kind of encryption is not supported";
    return 0;
  }
  if (locked) {
    g_last_error = "Wrong password";
    return -1;
  }
  if (!encrypted || !*password) {
    g_last_error.clear();
    return 2;
  }
  npdf_shrink_options options = {};
  options.keep_streams = 1;
  options.keep_fonts = 1;
  options.remove_encryption = 1;
  options.allow_signed = 1;  // see nanopdf_set_signed_original()
  npdf_shrink_report report = {};
  uint8_t* plain = nullptr;
  size_t plain_size = 0;
  if (!npdf_shrink_password(data, size, password, &options, &plain, &plain_size,
                            &report) || !plain) {
    g_last_error = std::string("Cannot unlock: ") +
        (report.error ? report.error : "out of memory");
    free(plain);
    return 0;
  }
  g_output_buffer.assign(plain, plain + plain_size);
  free(plain);
  g_last_error.clear();
  return 1;
}

// Encrypt a PDF as `like` is, which `password` opens (UTF-8): with the same passwords and
// permissions. Returns 1 with the result in the export buffer, 2 if the PDF is encrypted
// already, and 0 on failure.
EMSCRIPTEN_KEEPALIVE
int nanopdf_lock_like(const uint8_t* data, size_t size, const uint8_t* like, size_t like_size,
                      const char* password) {
  g_output_buffer.clear();
  if (!data || !size || !like || !like_size || !password) {
    g_last_error = "Invalid input data";
    return 0;
  }
  npdf_document_out opened = {};
  npdf_document_open(data, size, &opened);
  const bool encrypted = opened.doc && npdf_document_has_encryption(opened.doc);
  if (opened.doc) npdf_document_close(opened.doc);
  if (encrypted) return 2;
  npdf_document* model = open_c11(like, like_size, password);
  if (!model || !npdf_document_has_encryption(model)) {
    if (model) npdf_document_close(model);
    g_last_error = "Cannot read how the original is encrypted";
    return 0;
  }
  npdf_shrink_options options = {};
  options.keep_streams = 1;
  options.keep_fonts = 1;
  options.allow_signed = 1;  // the caller knows
  options.encrypt_like = model;
  npdf_shrink_report report = {};
  uint8_t* locked = nullptr;
  size_t locked_size = 0;
  const int ok = npdf_shrink(data, size, &options, &locked, &locked_size, &report) && locked;
  npdf_document_close(model);
  if (ok) g_output_buffer.assign(locked, locked + locked_size);
  else g_last_error = report.error ? report.error : "out of memory";
  free(locked);
  return ok ? 1 : 0;
}

static int diet_pdf(const nanopdf::Pdf& pdf, int mode, int max_image_dpi, int jpeg_quality) {
  nanopdf::PdfDietOptions options;
  options.mode = mode == 1 ? nanopdf::PdfDietMode::VisualFlatten
                           : nanopdf::PdfDietMode::Structural;
  options.max_image_dpi = max_image_dpi > 0 ? static_cast<uint32_t>(max_image_dpi) : 150;
  options.jpeg_quality = jpeg_quality > 0 ? jpeg_quality : 75;
  g_output_buffer.clear();
  nanopdf::WriteResult result =
      nanopdf::diet_pdf(pdf, options, g_output_buffer, nullptr);
  if (!result.success) {
    g_last_error = result.error;
    g_output_buffer.clear();
    return 0;
  }
  return 1;
}

// Diet the currently loaded document while preserving reachable structure.
// Visual flattening remains available through nanopdf_export_pdf(), which is
// the existing renderer-backed export path used by the viewer.
EMSCRIPTEN_KEEPALIVE
int nanopdf_diet_pdf(int mode, int max_image_dpi, int jpeg_quality) {
  if (!g_pdf) {
    g_last_error = "No PDF loaded";
    return 0;
  }
  return diet_pdf(*g_pdf, mode, max_image_dpi, jpeg_quality);
}

// Try progressively smaller image settings until the requested byte limit is
// met. Keep only one candidate and the best result at a time. The original is
// a fallback, so an impossible target never makes the document larger.
static int diet_to_target(const nanopdf::Pdf& pdf, const uint8_t* original,
                          size_t original_size, int mode, int max_image_dpi,
                          int jpeg_quality, size_t target_bytes) {
  if (!original || !original_size || !target_bytes) {
    g_last_error = "Invalid PDF or target size";
    return 0;
  }
  const int base_dpi = std::max(50, std::min(600, max_image_dpi));
  const int base_quality = std::max(25, std::min(100, jpeg_quality));
  g_output_buffer.assign(original, original + original_size);
  if (original_size <= target_bytes) return 1;
  for (int attempt = 0; attempt < 6; ++attempt) {
    nanopdf::PdfDietOptions options;
    options.mode = mode == 1 ? nanopdf::PdfDietMode::VisualFlatten
                             : nanopdf::PdfDietMode::Structural;
    options.max_image_dpi = static_cast<uint32_t>(
        std::max(50, base_dpi * (100 - attempt * 15) / 100));
    options.jpeg_quality = std::max(25, base_quality - attempt * 12);
    std::vector<uint8_t> candidate;
    nanopdf::WriteResult result = nanopdf::diet_pdf(pdf, options, candidate);
    if (!result.success) {
      g_last_error = result.error;
      g_output_buffer.clear();
      return 0;
    }
    if (!candidate.empty() && candidate.size() < g_output_buffer.size()) {
      g_output_buffer.swap(candidate);
    }
    if (g_output_buffer.size() <= target_bytes) break;
  }
  return 1;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_diet_pdf_target(int mode, int max_image_dpi, int jpeg_quality,
                            size_t target_bytes) {
  if (!g_pdf || !g_pdf_data) {
    g_last_error = "No PDF loaded";
    return 0;
  }
  return diet_to_target(*g_pdf, g_pdf_data, g_pdf_size, mode,
                        max_image_dpi, jpeg_quality, target_bytes);
}

// The same for a PDF that is not loaded; `target_bytes` may be 0 for no target.
EMSCRIPTEN_KEEPALIVE
int nanopdf_diet_bytes_target(const uint8_t* data, size_t size, int mode,
                              int max_image_dpi, int jpeg_quality,
                              size_t target_bytes) {
  if (!data || !size) {
    g_last_error = "No PDF input";
    return 0;
  }
  nanopdf::Pdf pdf;
  if (!nanopdf::parse_from_memory(data, size, &pdf)) {
    g_last_error = "Could not parse PDF input";
    return 0;
  }
  adopt_rotation(&pdf, data, size);
  if (!target_bytes) return diet_pdf(pdf, mode, max_image_dpi, jpeg_quality);
  return diet_to_target(pdf, data, size, mode, max_image_dpi,
                        jpeg_quality, target_bytes);
}

// Get export buffer size
EMSCRIPTEN_KEEPALIVE
size_t nanopdf_export_get_size() {
  return g_output_buffer.size();
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_export_clear_buffer() {
  std::vector<uint8_t>().swap(g_output_buffer);
}

// ============================================================
// Batch Processing API
// ============================================================

// Batch extract text from multiple pages
// page_indices: comma-separated list like "0,1,2" or "all" for all pages
// Returns JSON: {"pages":[{"page":0,"text":"..."},{"page":1,"text":"..."}]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_batch_extract_text(const char* page_indices) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  std::string indices_str(page_indices ? page_indices : "all");

  if (indices_str == "all") {
    for (size_t i = 0; i < g_pdf->catalog.pages.size(); i++) {
      pages.push_back(static_cast<int>(i));
    }
  } else {
    // Parse comma-separated page indices
    size_t pos = 0;
    std::string token;
    while ((pos = indices_str.find(',')) != std::string::npos) {
      token = indices_str.substr(0, pos);
      int idx = nanopdf::stoi_or(token.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
      indices_str.erase(0, pos + 1);
    }
    if (!indices_str.empty()) {
      int idx = nanopdf::stoi_or(indices_str.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
    }
  }

  std::string json = "{\"pages\":[";
  bool first = true;
  for (int page_idx : pages) {
    if (!first) json += ",";
    first = false;

    const auto& page = g_pdf->catalog.pages[page_idx];
    std::string text = nanopdf::extract_text_from_page(*g_pdf, page);

    json += "{\"page\":" + std::to_string(page_idx);
    json += ",\"text\":\"" + json_escape(text) + "\"}";
  }
  json += "]}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Batch get page info for multiple pages
// Returns JSON with page dimensions, rotation, etc.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_batch_get_page_info(const char* page_indices) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  std::string indices_str(page_indices ? page_indices : "all");

  if (indices_str == "all") {
    for (size_t i = 0; i < g_pdf->catalog.pages.size(); i++) {
      pages.push_back(static_cast<int>(i));
    }
  } else {
    size_t pos = 0;
    std::string token;
    while ((pos = indices_str.find(',')) != std::string::npos) {
      token = indices_str.substr(0, pos);
      int idx = nanopdf::stoi_or(token.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
      indices_str.erase(0, pos + 1);
    }
    if (!indices_str.empty()) {
      int idx = nanopdf::stoi_or(indices_str.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
    }
  }

  std::string json = "{\"pages\":[";
  bool first = true;
  for (int page_idx : pages) {
    if (!first) json += ",";
    first = false;

    const auto& page = g_pdf->catalog.pages[page_idx];
    double width = (page.media_box.size() >= 4) ? (page.media_box[2] - page.media_box[0]) : 612.0;
    double height = (page.media_box.size() >= 4) ? (page.media_box[3] - page.media_box[1]) : 792.0;

    json += "{\"page\":" + std::to_string(page_idx);
    json += ",\"width\":" + std::to_string(width);
    json += ",\"height\":" + std::to_string(height);
    json += ",\"rotation\":" + std::to_string(page.rotate);

    // Crop box if different from media box
    if (page.crop_box.size() >= 4 &&
        (page.crop_box[0] != 0 || page.crop_box[1] != 0 ||
         page.crop_box[2] != width || page.crop_box[3] != height)) {
      json += ",\"cropBox\":{";
      json += "\"llx\":" + std::to_string(page.crop_box[0]) + ",";
      json += "\"lly\":" + std::to_string(page.crop_box[1]) + ",";
      json += "\"urx\":" + std::to_string(page.crop_box[2]) + ",";
      json += "\"ury\":" + std::to_string(page.crop_box[3]) + "}";
    }

    json += ",\"fontCount\":" + std::to_string(page.fonts.size());
    json += ",\"annotationCount\":" + std::to_string(page.annotations.size());
    json += "}";
  }
  json += "]}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Batch search text across multiple pages
// Returns JSON: {"results":[{"page":0,"matches":[{"start":10,"end":15,"context":"..."}]}]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_batch_find_text(const char* search_term, const char* page_indices) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  if (!search_term || strlen(search_term) == 0) {
    g_text_buffer = "{\"error\":\"Empty search term\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  std::string indices_str(page_indices ? page_indices : "all");

  if (indices_str == "all") {
    for (size_t i = 0; i < g_pdf->catalog.pages.size(); i++) {
      pages.push_back(static_cast<int>(i));
    }
  } else {
    size_t pos = 0;
    std::string token;
    while ((pos = indices_str.find(',')) != std::string::npos) {
      token = indices_str.substr(0, pos);
      int idx = nanopdf::stoi_or(token.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
      indices_str.erase(0, pos + 1);
    }
    if (!indices_str.empty()) {
      int idx = nanopdf::stoi_or(indices_str.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
    }
  }

  std::string search(search_term);
  std::string json = "{\"searchTerm\":\"" + json_escape(search) + "\",\"results\":[";
  bool first_page = true;
  int total_matches = 0;

  for (int page_idx : pages) {
    std::vector<nanopdf::TextSearchResult> matches =
        search_shown(page_idx, search, false);

    if (!matches.empty()) {
      if (!first_page) json += ",";
      first_page = false;

      json += "{\"page\":" + std::to_string(page_idx);
      json += ",\"matchCount\":" + std::to_string(matches.size());
      json += ",\"matches\":[";

      bool first_match = true;
      for (const auto& match : matches) {
        if (!first_match) json += ",";
        first_match = false;
        auto match_copy = match;
        match_copy.page_number = static_cast<uint32_t>(page_idx);
        json += search_result_to_json(match_copy);
      }
      json += "]}";
      total_matches += static_cast<int>(matches.size());
    }
  }
  json += "],\"totalMatches\":" + std::to_string(total_matches) + "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Batch extract text with layout from multiple pages
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_batch_extract_text_layout(const char* page_indices) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  std::string indices_str(page_indices ? page_indices : "all");

  if (indices_str == "all") {
    for (size_t i = 0; i < g_pdf->catalog.pages.size(); i++) {
      pages.push_back(static_cast<int>(i));
    }
  } else {
    size_t pos = 0;
    std::string token;
    while ((pos = indices_str.find(',')) != std::string::npos) {
      token = indices_str.substr(0, pos);
      int idx = nanopdf::stoi_or(token.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
      indices_str.erase(0, pos + 1);
    }
    if (!indices_str.empty()) {
      int idx = nanopdf::stoi_or(indices_str.c_str());
      if (idx >= 0 && idx < static_cast<int>(g_pdf->catalog.pages.size())) {
        pages.push_back(idx);
      }
    }
  }

  std::string json = "{\"pages\":[";
  bool first_page = true;

  for (int page_idx : pages) {
    if (!first_page) json += ",";
    first_page = false;

      auto text_page = shown_text(page_idx);

    json += "{\"page\":" + std::to_string(page_idx);

    if (!text_page) {
      json += ",\"error\":\"Failed to extract layout\"}";
      continue;
    }

    json += ",\"pageWidth\":" + std::to_string(text_page->page_width);
    json += ",\"pageHeight\":" + std::to_string(text_page->page_height);
    json += ",\"charCount\":" + std::to_string(text_page->chars.size());
    json += ",\"lineCount\":" + std::to_string(text_page->lines.size());
    json += ",\"wordCount\":" + std::to_string(text_page->words.size());

    // Include plain text
    json += ",\"text\":\"" + json_escape(text_page->get_text()) + "\"}";
  }
  json += "]}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// ============================================================
// Bookmark/Outline API
// ============================================================

struct Bookmark {
  std::string title;
  uint32_t depth = 0;
  npdf_outline_action action = NPDF_OUTLINE_NONE;
  uint32_t page = UINT32_MAX;  // unknown
  std::string target;          // an address or a file
  double color[3] = {};
  bool bold = false, italic = false, open = true;
};

static void add_bookmarks(const nanopdf::OutlineItem& parent, uint32_t depth,
                          std::vector<Bookmark>& all) {
  for (const auto& item : parent.children) {
    Bookmark mark;
    mark.title = item->title;
    mark.depth = depth;
    switch (item->action_type) {
      case nanopdf::OutlineAction::GoTo:
        mark.action = NPDF_OUTLINE_GOTO;
        mark.page = item->dest_page;
        break;
      case nanopdf::OutlineAction::URI:
        mark.action = NPDF_OUTLINE_URI;
        mark.target = item->uri;
        break;
      case nanopdf::OutlineAction::GoToR:
        mark.action = NPDF_OUTLINE_GOTO_R;
        mark.target = item->file;
        break;
      case nanopdf::OutlineAction::Launch:
        mark.action = NPDF_OUTLINE_LAUNCH;
        mark.target = item->file;
        break;
      default:
        break;
    }
    for (size_t i = 0; i < 3 && item->color.size() >= 3; ++i) mark.color[i] = item->color[i];
    mark.bold = item->bold;
    mark.italic = item->italic;
    mark.open = item->open;
    all.push_back(std::move(mark));
    add_bookmarks(*item, depth + 1, all);
  }
}

// The outline, depth first. From nanopdf-c, which reads encrypted titles and finds the
// pages of named targets; from the C++ core only for files that nanopdf-c cannot open.
static std::vector<Bookmark> bookmarks() {
  std::vector<Bookmark> all;
  if (!g_c11_pdf) {
    if (!g_pdf) return all;
    g_pdf->ensure_outline_loaded();
    if (g_pdf->catalog.outline_root) add_bookmarks(*g_pdf->catalog.outline_root, 0, all);
    return all;
  }
  const uint32_t count = npdf_document_outline_count(g_c11_pdf);
  all.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    npdf_outline_item item = {};
    if (npdf_document_get_outline(g_c11_pdf, i, &item)) {
      Bookmark mark;
      if (item.title) {
        char* title = npdf_pdf_string(item.title, item.title_len);
        if (title) mark.title = title;
        free(title);
      }
      mark.depth = item.depth;
      mark.action = item.action;
      mark.page = item.dest_page;
      if (item.target) mark.target = item.target;
      std::copy(item.color, item.color + 3, mark.color);
      mark.bold = item.bold;
      mark.italic = item.italic;
      mark.open = !item.closed;
      all.push_back(std::move(mark));
    }
    npdf_outline_item_destroy(&item);
  }
  return all;
}

static std::string bookmark_json(const Bookmark& mark) {
  static const char* const kActions[] = {"unknown", "goto", "uri", "gotor", "launch"};
  std::string json = "{\"title\":\"" + json_escape(mark.title) + "\",\"action\":\"" +
                     kActions[mark.action] + "\"";
  if (mark.page != UINT32_MAX) json += ",\"page\":" + std::to_string(mark.page);
  if (!mark.target.empty())
    json += std::string(mark.action == NPDF_OUTLINE_URI ? ",\"uri\":\"" : ",\"file\":\"") +
            json_escape(mark.target) + "\"";
  if (mark.color[0] || mark.color[1] || mark.color[2])
    json += ",\"color\":[" + std::to_string(mark.color[0]) + "," +
            std::to_string(mark.color[1]) + "," + std::to_string(mark.color[2]) + "]";
  if (mark.bold) json += ",\"bold\":true";
  if (mark.italic) json += ",\"italic\":true";
  return json + ",\"open\":" + (mark.open ? "true" : "false");  // not closed
}

// The outline as JSON: a tree, or null without one. An item has a "page" only if it is known.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_outline() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  const std::vector<Bookmark> all = bookmarks();
  if (all.empty()) {
    g_text_buffer = "{\"outline\":null}";
    return g_text_buffer.c_str();
  }
  std::string json = "{\"outline\":[";
  uint32_t depth = 0;  // of the item before, whose object is still open
  for (size_t i = 0; i < all.size(); ++i) {
    // An item can be only one level below the one before it.
    const uint32_t own = i ? std::min(all[i].depth, depth + 1) : 0;
    if (i && own > depth) {
      json += ",\"children\":[";
    } else if (i) {
      json += "}";
      for (; depth > own; --depth) json += "]}";
      json += ",";
    }
    json += bookmark_json(all[i]);
    depth = own;
  }
  json += "}";
  for (; depth > 0; --depth) json += "]}";
  g_text_buffer = json + "]}";
  return g_text_buffer.c_str();
}

// The outline as JSON: a list, with the "depth" of each item.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_outline_flat() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  const std::vector<Bookmark> all = bookmarks();
  std::string json = "{\"bookmarks\":[";
  for (size_t i = 0; i < all.size(); ++i)
    json += (i ? "," : "") + bookmark_json(all[i]) +
            ",\"depth\":" + std::to_string(all[i].depth) + "}";
  g_text_buffer = json + "],\"count\":" + std::to_string(all.size()) + "}";
  return g_text_buffer.c_str();
}

// The number of outline items, on all levels.
EMSCRIPTEN_KEEPALIVE
int nanopdf_get_outline_count() {
  if (g_c11_pdf) return static_cast<int>(npdf_document_outline_count(g_c11_pdf));
  return static_cast<int>(bookmarks().size());
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_has_outline() { return nanopdf_get_outline_count() > 0; }

// ============================================================
// Form Field Listing API
// ============================================================

// A value of a document, with references followed and strings decrypted.
class DocValue {
 public:
  DocValue(npdf_document* doc, const npdf_value* from) : doc_(doc) {
    npdf_value_init(&value_);
    if (from) npdf_resolve_copy(doc, from, &value_);
  }
  ~DocValue() { npdf_value_destroy(&value_); }
  DocValue(const DocValue&) = delete;
  DocValue& operator=(const DocValue&) = delete;

  static DocValue object(npdf_document* doc, uint32_t number) {
    npdf_value reference = {};
    npdf_value_init(&reference);
    reference.kind = NPDF_VALUE_REFERENCE;
    reference.ref.object_number = number;
    return DocValue(doc, &reference);
  }

  DocValue operator[](const char* key) const { return DocValue(doc_, raw(key)); }
  DocValue operator[](size_t i) const { return DocValue(doc_, raw(i)); }
  // The number and generation of an entry that is a reference, else 0.
  std::pair<uint32_t, uint16_t> ref(const char* key) const { return ref(raw(key)); }
  std::pair<uint32_t, uint16_t> ref(size_t i) const { return ref(raw(i)); }
  bool has(const char* key) const { return raw(key) != nullptr; }
  bool is_dict() const { return value_.kind == NPDF_VALUE_DICT; }
  bool is_string() const { return value_.kind == NPDF_VALUE_STRING; }
  size_t size() const {
    return value_.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&value_) : 0;
  }
  std::vector<std::string> keys() const {
    std::vector<std::string> all;
    const npdf_dict_entry* entries = is_dict() ? npdf_value_dict_entries(&value_) : nullptr;
    for (size_t i = 0; entries && i < npdf_value_dict_length(&value_); ++i)
      if (entries[i].key) all.push_back(entries[i].key);
    return all;
  }
  std::string name() const {
    const char* text = value_.kind == NPDF_VALUE_NAME ? npdf_value_name(&value_) : nullptr;
    return text ? text : "";
  }
  std::string bytes() const {
    if (!is_string() || !npdf_value_string_data(&value_)) return {};
    return std::string(reinterpret_cast<const char*>(npdf_value_string_data(&value_)),
                       npdf_value_string_size(&value_));
  }
  std::string text() const {  // UTF-8
    const std::string raw = bytes();
    char* utf8 = npdf_pdf_string(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    std::string result = utf8 ? utf8 : "";
    free(utf8);
    return result;
  }
  double number(double fallback) const {
    return value_.kind == NPDF_VALUE_NUMBER ? npdf_value_as_real(&value_) : fallback;
  }

 private:
  const npdf_value* raw(const char* key) const {
    return is_dict() ? npdf_value_dict_get_const(&value_, key) : nullptr;
  }
  const npdf_value* raw(size_t i) const {
    return i < size() ? npdf_value_array_get_const(&value_, i) : nullptr;
  }
  static std::pair<uint32_t, uint16_t> ref(const npdf_value* v) {
    if (!v || v->kind != NPDF_VALUE_REFERENCE) return {0, 0};
    return {v->ref.object_number, v->ref.generation};
  }

  npdf_document* doc_;
  npdf_value value_;
};

// A form field that has no fields inside, with what it inherits from those around it. The
// pointers are valid during the visit.
struct FormNode {
  std::string partial, name;  // name: parent.child
  std::string type;           // Tx, Btn, Ch or Sig
  uint32_t flags = 0;
  int max_length = 0;
  uint32_t object = 0;  // 0: not an object of its own
  uint16_t generation = 0;
  uint32_t value_object = 0;  // the field that has the value
  uint16_t value_generation = 0;
  const DocValue* value = nullptr;
  const DocValue* options = nullptr;
  const DocValue* dict = nullptr;
  const DocValue* kids = nullptr;  // widgets; without any, the field is its own

  bool is(nanopdf::FormFieldFlags flag) const { return flags & static_cast<uint32_t>(flag); }
  size_t widgets() const { return std::max<size_t>(kids->size(), 1); }
};

using FormVisitor = std::function<void(const FormNode&)>;

static void visit_form(const DocValue& dict, FormNode at, int depth, std::set<uint32_t>& seen,
                       const FormVisitor& visitor) {
  if (!dict.is_dict() || depth > 64) return;
  const std::string partial = dict["T"].text();
  if (!partial.empty()) {
    at.partial = partial;
    at.name += (at.name.empty() ? "" : ".") + partial;
  }
  const std::string type = dict["FT"].name();
  if (!type.empty()) at.type = type;
  at.flags = static_cast<uint32_t>(std::clamp(dict["Ff"].number(at.flags), 0.0, 4294967295.0));
  at.max_length = static_cast<int>(std::clamp(dict["MaxLen"].number(at.max_length), 0.0, 1e9));
  const DocValue value = dict["V"], options = dict["Opt"], kids = dict["Kids"];
  if (dict.has("V")) {
    at.value = &value;
    at.value_object = at.object;
    at.value_generation = at.generation;
  }
  if (dict.has("Opt")) at.options = &options;
  bool fields_inside = false;
  for (size_t i = 0; i < kids.size(); ++i) {
    const auto [object, generation] = kids.ref(i);
    const DocValue kid = kids[i];
    if (!object || !kid.has("T")) continue;  // without a name it is a widget
    fields_inside = true;
    if (!seen.insert(object).second) continue;
    FormNode inside = at;
    inside.object = object;
    inside.generation = generation;
    visit_form(kid, inside, depth + 1, seen, visitor);
  }
  if (fields_inside || at.name.empty()) return;
  at.dict = &dict;
  at.kids = &kids;
  visitor(at);
}

// Visit the fields of the form, in the order and with the names of
// npdf_document_get_form_field().
static void walk_form(npdf_document* doc, const FormVisitor& visitor) {
  const DocValue fields =
      DocValue::object(doc, npdf_document_root_object(doc))["AcroForm"]["Fields"];
  std::set<uint32_t> seen;
  for (size_t i = 0; i < fields.size(); ++i) {
    FormNode top;
    std::tie(top.object, top.generation) = fields.ref(i);
    if (top.object && seen.insert(top.object).second)
      visit_form(fields[i], top, 0, seen, visitor);
  }
}

// The options of a choice field: what is stored, and what is shown.
static std::vector<std::pair<std::string, std::string>> form_options(const FormNode& field) {
  std::vector<std::pair<std::string, std::string>> all;
  for (size_t i = 0; field.options && i < field.options->size(); ++i) {
    const DocValue option = (*field.options)[i];
    if (option.is_string()) all.emplace_back(option.text(), option.text());
    else if (option.size() >= 2) all.emplace_back(option[size_t{0}].text(), option[1].text());
  }
  return all;
}

// The widgets of the viewed document, with the page that each is on.
class WidgetPages {
 public:
  int find(const DocValue& widget, uint32_t object) {
    const uint32_t page = npdf_document_page_index_of_object(g_c11_pdf, widget.ref("P").first);
    if (widget.has("P") && page != UINT32_MAX) return static_cast<int>(page);
    if (!built_) {  // /P is optional
      built_ = true;
      const auto& pages = g_pdf->catalog.pages;
      for (size_t i = 0; i < pages.size(); ++i) {
        const DocValue annots = DocValue::object(g_c11_pdf, pages[i].object_number)["Annots"];
        for (size_t k = 0; k < annots.size(); ++k)
          pages_.emplace(annots.ref(k).first, static_cast<int>(i));
      }
    }
    const auto it = pages_.find(object);
    return object && it != pages_.end() ? it->second : -1;
  }

 private:
  bool built_ = false;
  std::map<uint32_t, int> pages_;
};

// The states of the widgets of a check box or radio buttons when they are on; empty for radio
// buttons that do not say.
static std::vector<std::string> button_states(const FormNode& field) {
  std::vector<std::string> states(field.widgets());
  std::string known = "Yes";
  for (size_t i = states.size(); i-- > 0;) {
    const DocValue pictures =
        field.kids->size() ? (*field.kids)[i]["AP"]["N"] : (*field.dict)["AP"]["N"];
    for (const std::string& state : pictures.keys())
      if (state != "Off") {
        known = states[i] = state;
        break;
      }
  }
  if (!field.is(nanopdf::FormFieldFlags::Radio))
    for (std::string& state : states)
      if (state.empty()) state = known;
  return states;
}

// `details` starts with a comma or is empty.
static std::string widget_json(const DocValue& widget, uint32_t object, WidgetPages& pages,
                               const std::string& details) {
  const DocValue rect = widget["Rect"];
  if (rect.size() < 4) return {};
  const int page = pages.find(widget, object);
  double v[4];
  for (size_t i = 0; i < 4; ++i) v[i] = rect[i].number(0);
  // x and y are the lower left corner.
  double x = std::min(v[0], v[2]), y = std::min(v[1], v[3]);
  double w = std::abs(v[2] - v[0]), h = std::abs(v[3] - v[1]);
  if (page >= 0) viewed_page(page).rect(true, &x, &y, &w, &h);
  return "{\"page\":" + std::to_string(page) + ",\"rect\":{\"x\":" + std::to_string(x) +
         ",\"y\":" + std::to_string(y) + ",\"width\":" + std::to_string(w) +
         ",\"height\":" + std::to_string(h) + "}" + details + "}";
}

static std::string form_field_json(const FormNode& field, WidgetPages& pages) {
  using Flags = nanopdf::FormFieldFlags;
  const auto quoted = [](const std::string& text) { return "\"" + json_escape(text) + "\""; };
  const auto truth = [](bool yes) { return std::string(yes ? "true" : "false"); };
  std::string value, details;
  std::vector<std::string> states;
  if (field.value) value = field.value->is_string() ? field.value->text() : field.value->name();
  if (field.type == "Tx") {
    details = ",\"type\":\"text\",\"maxLength\":" + std::to_string(field.max_length) +
              ",\"multiline\":" + truth(field.is(Flags::Multiline)) +
              ",\"password\":" + truth(field.is(Flags::Password));
  } else if (field.type == "Btn") {
    if (!field.value) value = (*field.dict)["AS"].name();
    details = std::string(",\"type\":\"button\",\"buttonType\":\"") +
              (field.is(Flags::Pushbutton) ? "push" : field.is(Flags::Radio) ? "radio" : "checkbox") +
              "\",\"canClear\":" +
              truth(!field.is(Flags::Radio) || !field.is(Flags::NoToggleToOff));
    if (!field.is(Flags::Pushbutton)) states = button_states(field);
  } else if (field.type == "Ch") {
    details = ",\"type\":\"choice\",\"options\":[";
    bool first = true, found = false;
    const std::string stored = value;
    for (const auto& [store, show] : form_options(field)) {
      details += (first ? "" : ",") + quoted(show);
      first = false;
      if (!found && store == stored) {
        value = show;
        found = true;
      }
    }
    details += "]";
  } else {
    details = field.type == "Sig" ? ",\"type\":\"signature\"" : ",\"type\":\"unknown\"";
  }
  std::string json = "{\"name\":" + quoted(field.partial) + ",\"fullName\":" + quoted(field.name) +
                     ",\"value\":" + quoted(value) + details +
                     ",\"readOnly\":" + truth(field.is(Flags::ReadOnly)) +
                     ",\"required\":" + truth(field.is(Flags::Required)) + ",\"widgets\":[";
  bool first = true;
  for (size_t i = 0; i < field.widgets(); ++i) {
    const auto entry = [&](const DocValue& widget, uint32_t object) {
      std::string button;
      if (!states.empty()) {
        // "state": the first widget that is on together with this one, or -1.
        const auto same = std::find(states.begin(), states.end(), states[i]);
        const std::string shown = widget.has("AS") ? widget["AS"].name() : value;
        button = ",\"state\":" +
                 std::to_string(states[i].empty() ? -1 : static_cast<int>(same - states.begin())) +
                 ",\"on\":" + truth(!states[i].empty() && shown == states[i]);
      }
      return widget_json(widget, object, pages, button);
    };
    const std::string widget = field.kids->size()
        ? entry((*field.kids)[i], field.kids->ref(i).first) : entry(*field.dict, field.object);
    if (widget.empty()) continue;
    json += (first ? "" : ",") + widget;
    first = false;
  }
  return json + "]}";
}

// All form fields as JSON, also those inside other fields. For choices, "value" and
// "options" are the texts that are shown. The widgets of check boxes and radio buttons have
// "on", and "state" for nanopdf_form_set_button.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_form_fields() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  std::string list;
  size_t count = 0;
  WidgetPages pages;
  if (g_c11_pdf)
    walk_form(g_c11_pdf, [&](const FormNode& field) {
      list += (count++ ? "," : "") + form_field_json(field, pages);
    });
  g_text_buffer = "{\"fields\":[" + list + "],\"count\":" + std::to_string(count) + "}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_form_field_count() {
  return g_c11_pdf ? static_cast<int>(npdf_document_form_field_count(g_c11_pdf)) : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_has_form_fields() { return nanopdf_get_form_field_count() > 0; }

// ============================================================
// Embedded Fonts API
// ============================================================

#ifdef NANOPDF_EMBED_FONTS

// Check if embedded fonts are available
EMSCRIPTEN_KEEPALIVE
int nanopdf_fonts_available() {
  return 1;
}

// Get number of embedded fonts
EMSCRIPTEN_KEEPALIVE
int nanopdf_fonts_get_count() {
  return static_cast<int>(nanopdf::embedded_fonts::font_count);
}

// Get list of all embedded fonts as JSON
// Returns: {"fonts":[{"name":"Arimo-Regular","filename":"Arimo-Regular.ttf","originalSize":123,"compressedSize":456,"compressionRatio":0.409},...]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_list() {
  std::string json = "{\"fonts\":[";

  for (size_t i = 0; i < nanopdf::embedded_fonts::font_count; ++i) {
    const auto& font = nanopdf::embedded_fonts::font_registry[i];

    if (i > 0) json += ",";

    float ratio = 1.0f - static_cast<float>(font.compressed_size) / static_cast<float>(font.original_size);

    json += "{";
    json += "\"name\":\"" + json_escape(font.base_name) + "\",";
    json += "\"filename\":\"" + json_escape(font.filename) + "\",";
    json += "\"originalSize\":" + std::to_string(font.original_size) + ",";
    json += "\"compressedSize\":" + std::to_string(font.compressed_size) + ",";
    json += "\"compressionRatio\":" + std::to_string(ratio);
    json += "}";
  }

  json += "],\"count\":" + std::to_string(nanopdf::embedded_fonts::font_count) + "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Get PDF Standard 14 font mapping as JSON
// Returns: {"mapping":[{"pdfName":"Helvetica","substituteName":"Arimo-Regular"},...]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_get_pdf_mapping() {
  std::string json = "{\"mapping\":[";

  for (size_t i = 0; i < nanopdf::embedded_fonts::pdf_mapping_count; ++i) {
    const auto& mapping = nanopdf::embedded_fonts::pdf_standard_14_mapping[i];

    if (i > 0) json += ",";

    json += "{";
    json += "\"pdfName\":\"" + json_escape(mapping.pdf_name) + "\",";
    json += "\"substituteName\":\"" + json_escape(mapping.substitute_name) + "\"";
    json += "}";
  }

  json += "],\"count\":" + std::to_string(nanopdf::embedded_fonts::pdf_mapping_count) + "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Load a font by base name (e.g., "Arimo-Regular")
// Returns pointer to decompressed font data (valid until next font load)
// Returns nullptr on error
EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_fonts_load(const char* name) {
  if (!name) {
    g_last_error = "Font name is null";
    return nullptr;
  }

  const auto* font = nanopdf::embedded_fonts::find_font(name);
  if (!font) {
    g_last_error = std::string("Font not found: ") + name;
    return nullptr;
  }

  // Decompress font
  g_font_buffer.clear();
  if (!nanopdf::embedded_fonts::decompress_font(font, g_font_buffer)) {
    g_last_error = std::string("Failed to decompress font: ") + name;
    return nullptr;
  }

  return g_font_buffer.data();
}

// Load a PDF Standard 14 font (e.g., "Helvetica", "Times-Bold")
// Returns pointer to decompressed font data (valid until next font load)
// Returns nullptr on error
EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_fonts_load_pdf_standard(const char* pdf_name) {
  if (!pdf_name) {
    g_last_error = "PDF font name is null";
    return nullptr;
  }

  const auto* font = nanopdf::embedded_fonts::get_pdf_standard_font(pdf_name);
  if (!font) {
    g_last_error = std::string("PDF Standard 14 font not found: ") + pdf_name;
    return nullptr;
  }

  // Decompress font
  g_font_buffer.clear();
  if (!nanopdf::embedded_fonts::decompress_font(font, g_font_buffer)) {
    g_last_error = std::string("Failed to decompress font: ") + pdf_name;
    return nullptr;
  }

  return g_font_buffer.data();
}

// Get size of currently loaded font data
EMSCRIPTEN_KEEPALIVE
size_t nanopdf_fonts_get_loaded_size() {
  return g_font_buffer.size();
}

// Get font info by name as JSON
// Returns: {"found":true,"name":"...","filename":"...","originalSize":123,"compressedSize":456}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_get_info(const char* name) {
  if (!name) {
    g_text_buffer = "{\"found\":false,\"error\":\"Font name is null\"}";
    return g_text_buffer.c_str();
  }

  const auto* font = nanopdf::embedded_fonts::find_font(name);
  if (!font) {
    g_text_buffer = "{\"found\":false,\"error\":\"Font not found\"}";
    return g_text_buffer.c_str();
  }

  float ratio = 1.0f - static_cast<float>(font->compressed_size) / static_cast<float>(font->original_size);

  std::string json = "{\"found\":true";
  json += ",\"name\":\"" + json_escape(font->base_name) + "\"";
  json += ",\"filename\":\"" + json_escape(font->filename) + "\"";
  json += ",\"originalSize\":" + std::to_string(font->original_size);
  json += ",\"compressedSize\":" + std::to_string(font->compressed_size);
  json += ",\"compressionRatio\":" + std::to_string(ratio);
  json += "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Register ALL embedded fonts with FontProvider at init time.
// This eagerly decompresses every font so they're available for rendering.
// Returns the number of fonts successfully registered.
EMSCRIPTEN_KEEPALIVE
// Helper: detect weight and italic from font base name
// e.g. "Arimo-Bold" → weight=700, italic=false
//      "Tinos-BoldItalic" → weight=700, italic=true
//      "Cousine-Italic" → weight=400, italic=true
//      "Arimo-Regular" → weight=400, italic=false
static void detect_weight_italic(const char* name, int& weight, bool& italic) {
  weight = 400;
  italic = false;
  std::string s(name);
  // Check for Bold
  if (s.find("Bold") != std::string::npos) weight = 700;
  // Check for Light
  if (s.find("Light") != std::string::npos) weight = 300;
  // Check for Thin
  if (s.find("Thin") != std::string::npos) weight = 100;
  // Check for Medium
  if (s.find("Medium") != std::string::npos) weight = 500;
  // Check for SemiBold/DemiBold
  if (s.find("SemiBold") != std::string::npos ||
      s.find("DemiBold") != std::string::npos ||
      s.find("DemiLight") != std::string::npos) weight = 350;
  if (s.find("SemiBold") != std::string::npos) weight = 600;
  // Check for Black/Heavy
  if (s.find("Black") != std::string::npos ||
      s.find("Heavy") != std::string::npos) weight = 900;
  // Check for ExtraLight
  if (s.find("ExtraLight") != std::string::npos) weight = 200;
  // Check for Italic/Oblique
  if (s.find("Italic") != std::string::npos ||
      s.find("Oblique") != std::string::npos) italic = true;
}

int nanopdf_register_embedded_fonts() {
  int registered = 0;

  for (size_t i = 0; i < nanopdf::embedded_fonts::font_count; ++i) {
    const auto& entry = nanopdf::embedded_fonts::font_registry[i];

    // Determine FontCategory from font name prefix
    nanopdf::FontCategory cat;
    const char* name = entry.base_name;
    if (strncmp(name, "Arimo", 5) == 0) {
      cat = nanopdf::FontCategory::kSans;
    } else if (strncmp(name, "Cousine", 7) == 0) {
      cat = nanopdf::FontCategory::kMono;
    } else if (strncmp(name, "Tinos", 5) == 0) {
      cat = nanopdf::FontCategory::kSerif;
    } else if (strncmp(name, "STIXTwoMath", 10) == 0) {
      cat = nanopdf::FontCategory::kSymbol;
    } else if (strncmp(name, "NotoSansSymbols", 15) == 0) {
      cat = nanopdf::FontCategory::kSymbol;
    } else if (strncmp(name, "NotoSans", 8) == 0) {
      cat = nanopdf::FontCategory::kSymbol;
    } else {
      cat = nanopdf::FontCategory::kSans;  // fallback
    }

    // Detect weight and italic from font name
    int weight;
    bool italic;
    detect_weight_italic(name, weight, italic);

    // Decompress font data
    std::vector<uint8_t> font_data;
    if (!nanopdf::embedded_fonts::decompress_font(&entry, font_data)) {
      continue;
    }

    // Register with FontProvider (including weight/italic)
    if (nanopdf::FontProvider::instance().register_font_blob(
            entry.base_name, cat, weight, italic,
            font_data.data(), font_data.size())) {
      ++registered;
    }
  }

  return registered;
}

#else  // !NANOPDF_EMBED_FONTS

// Stub functions when fonts are not embedded
EMSCRIPTEN_KEEPALIVE
int nanopdf_fonts_available() {
  return 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_fonts_get_count() {
  return 0;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_list() {
  g_text_buffer = "{\"error\":\"Embedded fonts not available\",\"fonts\":[]}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_get_pdf_mapping() {
  g_text_buffer = "{\"error\":\"Embedded fonts not available\",\"mapping\":[]}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_fonts_load(const char* name) {
  (void)name;
  g_last_error = "Embedded fonts not available in this build";
  return nullptr;
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_fonts_load_pdf_standard(const char* pdf_name) {
  (void)pdf_name;
  g_last_error = "Embedded fonts not available in this build";
  return nullptr;
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_fonts_get_loaded_size() {
  return 0;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_fonts_get_info(const char* name) {
  (void)name;
  g_text_buffer = "{\"found\":false,\"error\":\"Embedded fonts not available\"}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_register_embedded_fonts() {
  return 0;
}

#endif  // NANOPDF_EMBED_FONTS

// ============================================================
// Generic Font Registration API (always available)
// ============================================================

// Helper: convert category int to FontCategory enum
static nanopdf::FontCategory category_from_int(int category) {
  switch (category) {
    case 0: return nanopdf::FontCategory::kSans;
    case 1: return nanopdf::FontCategory::kMono;
    case 2: return nanopdf::FontCategory::kSerif;
    case 3: return nanopdf::FontCategory::kSymbol;
    case 4: return nanopdf::FontCategory::kCJKSans;
    case 5: return nanopdf::FontCategory::kCJKSerif;
    default: return nanopdf::FontCategory::kSans;
  }
}

// Helper: generate a unique runtime font name
static std::string make_runtime_font_name(int category, int weight, bool italic) {
  static const char* cat_prefixes[] = {
    "Sans", "Mono", "Serif", "Symbol", "CJKSans", "CJKSerif"
  };
  int idx = (category >= 0 && category <= 5) ? category : 0;
  std::string name = std::string(cat_prefixes[idx]) + "-w" + std::to_string(weight);
  if (italic) name += "-italic";
  return name;
}

// Register any font from a memory blob (legacy, weight=400, italic=false)
// category: 0=sans, 1=mono, 2=serif, 3=symbol, 4=cjk_sans, 5=cjk_serif
EMSCRIPTEN_KEEPALIVE
int nanopdf_register_font(const uint8_t* data, size_t size, int category) {
  if (!data || size == 0) return 0;
  nanopdf::FontCategory cat = category_from_int(category);
  std::string name = make_runtime_font_name(category, 400, false);
  return nanopdf::FontProvider::instance().register_font_blob(
      name, cat, 400, false, data, size) ? 1 : 0;
}

// Register a font with explicit weight and italic
// category: 0=sans, 1=mono, 2=serif, 3=symbol, 4=cjk_sans, 5=cjk_serif
// weight: CSS font-weight 100-900 (default 400)
// is_italic: 0=normal, 1=italic
EMSCRIPTEN_KEEPALIVE
int nanopdf_register_font_ex(const uint8_t* data, size_t size,
                              int category, int weight, int is_italic) {
  if (!data || size == 0) return 0;
  nanopdf::FontCategory cat = category_from_int(category);
  bool italic = (is_italic != 0);
  std::string name = make_runtime_font_name(category, weight, italic);
  return nanopdf::FontProvider::instance().register_font_blob(
      name, cat, weight, italic, data, size) ? 1 : 0;
}

// ============================================================
// CJK Font Registration API (always available, legacy wrapper)
// ============================================================

// Register a CJK font from a memory blob
// category: 4 = CJK sans, 5 = CJK serif
EMSCRIPTEN_KEEPALIVE
int nanopdf_register_cjk_font(const uint8_t* data, size_t size, int category) {
  if (!data || size == 0) return 0;
  nanopdf::FontCategory cat;
  if (category == 5) {
    cat = nanopdf::FontCategory::kCJKSerif;
  } else {
    cat = nanopdf::FontCategory::kCJKSans;
  }
  const char* name = (category == 5) ? "CJKSerif-Runtime" : "CJKSans-Runtime";
  return nanopdf::FontProvider::instance().register_font_blob(name, cat, data, size) ? 1 : 0;
}

// Check if CJK fonts are available (registered via FontProvider or embedded)
EMSCRIPTEN_KEEPALIVE
int nanopdf_cjk_fonts_ready() {
  if (nanopdf::FontProvider::instance().has_cjk_fonts()) {
    return 1;
  }
#ifdef NANOPDF_EMBED_CJK_FONTS
  return 1;
#else
  return 0;
#endif
}

#ifdef NANOPDF_EMBED_CJK_FONTS

// Check if embedded CJK fonts are compiled in
EMSCRIPTEN_KEEPALIVE
int nanopdf_cjk_embedded_fonts_available() {
  return 1;
}

// Get list of embedded CJK fonts as JSON
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_cjk_fonts_list() {
  std::string json = "{\"fonts\":[";

  for (size_t i = 0; i < nanopdf::embedded_cjk_fonts::font_count; ++i) {
    const auto& font = nanopdf::embedded_cjk_fonts::font_registry[i];
    if (i > 0) json += ",";
    json += "{\"name\":\"" + std::string(font.base_name) + "\"";
    json += ",\"filename\":\"" + std::string(font.filename) + "\"";
    json += ",\"originalSize\":" + std::to_string(font.original_size);
    json += ",\"compressedSize\":" + std::to_string(font.compressed_size);
    json += "}";
  }

  json += "],\"count\":" + std::to_string(nanopdf::embedded_cjk_fonts::font_count) + "}";
  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Load an embedded CJK font by name, returns pointer to decompressed data
EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_cjk_fonts_load(const char* name) {
  if (!name) return nullptr;
  const auto* font = nanopdf::embedded_cjk_fonts::find_font(name);
  if (!font) {
    g_last_error = std::string("CJK font not found: ") + name;
    return nullptr;
  }
  g_font_buffer.clear();
  if (!nanopdf::embedded_cjk_fonts::decompress_font(font, g_font_buffer)) {
    g_last_error = std::string("Failed to decompress CJK font: ") + name;
    return nullptr;
  }
  return g_font_buffer.data();
}

#else  // !NANOPDF_EMBED_CJK_FONTS

EMSCRIPTEN_KEEPALIVE
int nanopdf_cjk_embedded_fonts_available() {
  return 0;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_cjk_fonts_list() {
  g_text_buffer = "{\"fonts\":[],\"count\":0}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_cjk_fonts_load(const char* /*name*/) {
  g_last_error = "CJK fonts not embedded in this build";
  return nullptr;
}

#endif  // NANOPDF_EMBED_CJK_FONTS

// ============================================================
// Form Fill API (for existing PDFs)
// ============================================================

static std::vector<uint8_t> g_form_output;

// A PDF whose form is being filled: what its fields can hold, and their new values.
struct FormFill {
  struct Field {
    std::string type;
    std::vector<std::pair<std::string, std::string>> options;
    std::vector<std::string> on;  // see button_states
  };
  std::vector<uint8_t> pdf;
  std::string password;
  std::map<std::string, Field> fields;
  std::map<std::string, std::string> values;  // of buttons, the name of a state

  int set(const char* name, const std::string& value, const char* type) {
    const auto it = fields.find(name ? name : "");
    if (it == fields.end() || it->second.type != type) {
      g_last_error = "The form has no such field";
      return 0;
    }
    values[name] = value;
    return 1;
  }
};
static std::unique_ptr<FormFill> g_form_fill;

EMSCRIPTEN_KEEPALIVE
int nanopdf_form_set_text(const char* field_name, const char* value) {
  return g_form_fill && value ? g_form_fill->set(field_name, value, "Tx") : 0;
}

// Turn on the widget with this number, and with it those that have the same state; the others
// go off. -1 turns off all.
EMSCRIPTEN_KEEPALIVE
int nanopdf_form_set_button(const char* field_name, int widget) {
  if (!g_form_fill || !field_name) return 0;
  const auto it = g_form_fill->fields.find(field_name);
  if (it == g_form_fill->fields.end()) return 0;
  const std::vector<std::string>& on = it->second.on;
  if (widget >= static_cast<int>(on.size()) || (widget >= 0 && on[widget].empty())) {
    g_last_error = "The form has no such button";
    return 0;
  }
  return g_form_fill->set(field_name, widget < 0 ? "Off" : on[widget], "Btn");
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_form_set_checkbox(const char* field_name, int checked) {
  return nanopdf_form_set_button(field_name, checked ? 0 : -1);
}

// `value` is the text of an option as it is shown.
EMSCRIPTEN_KEEPALIVE
int nanopdf_form_set_choice(const char* field_name, const char* value) {
  if (!g_form_fill || !field_name || !value) return 0;
  std::string stored = value;
  const auto it = g_form_fill->fields.find(field_name);
  if (it != g_form_fill->fields.end())
    for (const auto& [store, show] : it->second.options)
      if (show == value) {
        stored = store;
        break;
      }
  return g_form_fill->set(field_name, stored, "Ch");
}

// Start filling the form of a PDF. `password` (UTF-8) may be null.
EMSCRIPTEN_KEEPALIVE
int nanopdf_form_load(const uint8_t* data, size_t size, const char* password) {
  g_form_fill.reset();
  if (!password) password = "";
  npdf_document* doc = data && size ? open_c11(data, size, password) : nullptr;
  if (!doc) {
    g_last_error = "Failed to load PDF for editing";
    return 0;
  }
  g_form_fill = std::make_unique<FormFill>();
  g_form_fill->pdf.assign(data, data + size);
  g_form_fill->password = password;
  walk_form(doc, [](const FormNode& field) {
    FormFill::Field& to = g_form_fill->fields[field.name];
    to.type = field.type;
    if (field.type == "Ch") to.options = form_options(field);
    if (field.type == "Btn") to.on = button_states(field);
  });
  npdf_document_close(doc);
  return 1;
}

// Write the PDF with the new values added to it, encrypted as it was. `font` (may be null) is
// a font file for characters that the fields' own fonts do not have; the used part is embedded.
EMSCRIPTEN_KEEPALIVE
int nanopdf_form_save(const uint8_t* font, size_t font_size) {
  g_form_output.clear();
  if (!g_form_fill) {
    g_last_error = "No form loaded";
    return 0;
  }
  const FormFill& form = *g_form_fill;
  if (form.values.empty()) {
    g_form_output = form.pdf;
    return 1;
  }
  std::unique_ptr<npdf_writer, void (*)(npdf_writer*)> writer(npdf_writer_create(),
                                                             npdf_writer_destroy);
  if (!writer || !npdf_writer_load_existing_password(writer.get(), form.pdf.data(),
                                                     form.pdf.size(), form.password.c_str())) {
    g_last_error = "Form save failed: the PDF cannot be added to";
    return 0;
  }
  if (font && font_size &&
      !npdf_writer_set_form_font(writer.get(), npdf_writer_add_unicode_font(
                                                   writer.get(), "FormFont", font, font_size))) {
    g_last_error = "Form save failed: the font cannot be used";
    return 0;
  }
  // In one go as FDF, which is much faster than one by one.
  std::string fdf = "%FDF-1.2\n1 0 obj\n<< /FDF << /Fields [\n";
  uint32_t expected = 0;
  bool ok = true;
  for (const auto& [name, value] : form.values) {
    if (name.size() > 250) {  // FDF import cuts off longer ones
      ok = ok && npdf_writer_set_field_value(writer.get(), name.c_str(), value.c_str());
      continue;
    }
    npdf_value entry = {};
    npdf_value_init(&entry);
    npdf_value_set_dict(&entry);
    npdf_buffer text = {};
    ok = ok && npdf_dict_set_text(&entry, "T", name.c_str());
    if (form.fields.at(name).type == "Btn") {  // its bytes may be in any encoding
      npdf_value state = {};
      npdf_value_init(&state);
      ok = ok && npdf_value_set_name(&state, value.c_str()) &&
           npdf_value_dict_set(&entry, "V", &state);
      npdf_value_destroy(&state);
    } else {
      ok = ok && npdf_dict_set_text(&entry, "V", value.c_str());
    }
    ok = ok && npdf_value_serialize(&entry, &text);
    if (ok) fdf.append(reinterpret_cast<const char*>(text.data), text.size);
    fdf += "\n";
    free(text.data);
    npdf_value_destroy(&entry);
    ++expected;
  }
  fdf += "] >> >>\nendobj\ntrailer\n<< /Root 1 0 R >>\n%%EOF\n";
  uint32_t filled = 0, skipped = 0;
  if (ok && expected)
    ok = npdf_writer_import_fdf(writer.get(), reinterpret_cast<const uint8_t*>(fdf.data()),
                                fdf.size(), &filled, &skipped) && filled == expected;
  uint8_t* out = nullptr;
  size_t size = 0;
  if (ok) ok = npdf_writer_write_incremental(writer.get(), &out, &size) && out;
  if (ok) g_form_output.assign(out, out + size);
  free(out);
  if (!ok) g_last_error = "Form save failed: a value could not be stored";
  return ok;
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_form_get_buffer() {
  if (g_form_output.empty()) return nullptr;
  return g_form_output.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_form_get_size() {
  return g_form_output.size();
}

// ============================================================
// Marks as annotations
// ============================================================
//
// What the user drew, added to a PDF as annotations that programs can move, change and
// delete, each with its picture. Marks are collected first and then written in one go.

struct PendingMark {
  npdf_mark mark = {};
  std::vector<double> points;  // shown points, from the lower left corner of the page
  std::string text;
  std::vector<uint8_t> image;
};
static std::vector<PendingMark> g_marks;

EMSCRIPTEN_KEEPALIVE
void nanopdf_marks_clear() {
  g_marks.clear();
}

// kind: see npdf_mark_kind. `points`: x, y of two opposite corners, of the ends of a line, of
// a drawing, or of the corners of pieces of text (top left, top right, bottom left, bottom
// right). `style`: red, green, blue, opacity, line width, dash on, dash off, filled, font size.
EMSCRIPTEN_KEEPALIVE
int nanopdf_marks_add(int kind, int page, const double* points, size_t point_count,
                      const double* style, const char* text, const uint8_t* rgba, int image_width,
                      int image_height, int target) {
  if (kind < 0 || kind > NPDF_MARK_LINK || page < 0 || target < 0 || !points || !style ||
      point_count < 2 || point_count > 1000000 || image_width < 0 || image_height < 0 ||
      image_width > 30000 || image_height > 30000) {
    g_last_error = "Invalid mark";
    return 0;
  }
  PendingMark m;
  m.mark.kind = static_cast<npdf_mark_kind>(kind);
  m.mark.page = static_cast<uint32_t>(page);
  m.mark.target = static_cast<uint32_t>(target);
  m.points.assign(points, points + 2 * point_count);
  std::copy(style, style + 3, m.mark.color);
  m.mark.opacity = style[3];
  m.mark.width = style[4];
  m.mark.dash[0] = style[5];
  m.mark.dash[1] = style[6];
  m.mark.filled = style[7] != 0;
  m.mark.font_size = style[8];
  if (text) m.text = text;
  if (rgba) {
    const size_t size = static_cast<size_t>(image_width) * image_height * 4;
    m.image.assign(rgba, rgba + size);
    m.mark.image_width = static_cast<uint32_t>(image_width);
    m.mark.image_height = static_cast<uint32_t>(image_height);
    m.mark.image_size = size;
  }
  g_marks.push_back(std::move(m));
  return 1;
}

// Add the collected marks to a PDF as an update, encrypted as it was. `font` (may be null) is
// a font file for text beyond Latin letters. The result is in nanopdf_export_get_buffer().
// Returns 0 on failure, or 1 + the number of characters that no font has.
EMSCRIPTEN_KEEPALIVE
int nanopdf_marks_write(const uint8_t* data, size_t size, const char* password,
                        const uint8_t* font, size_t font_size) {
  nanopdf_export_clear_buffer();
  const std::string pass = password ? password : "";
  std::unique_ptr<npdf_writer, void (*)(npdf_writer*)> writer(npdf_writer_create(),
                                                             npdf_writer_destroy);
  if (!data || !size || !writer ||
      !npdf_writer_load_existing_password(writer.get(), data, size, pass.c_str())) {
    g_last_error = "The PDF cannot be added to";
    return 0;
  }
  // The pages as they are in the writer, which may have repaired the file.
  uint8_t* bytes = nullptr;
  size_t current = 0;
  npdf_document_out opened = {};
  if (!npdf_writer_current_bytes(writer.get(), &bytes, &current) || !bytes ||
      !npdf_writer_open_revision(writer.get(), bytes, current, &opened) || !opened.doc) {
    if (opened.doc) npdf_document_close(opened.doc);
    free(bytes);
    g_last_error = "The PDF cannot be added to";
    return 0;
  }
  std::vector<npdf_mark> marks;
  std::vector<std::vector<double>> placed;
  bool ok = true;
  for (const PendingMark& m : g_marks) {
    npdf_page_view view = {};
    if (!npdf_document_page_view(opened.doc, m.mark.page, &view)) {
      ok = false;
      break;
    }
    const double* t = view.to_page;
    const double unit = std::hypot(t[0], t[1]);  // a page can have larger units
    std::vector<double> at(m.points.size());
    for (size_t i = 0; i + 1 < at.size(); i += 2) {
      const double x = m.points[i], y = view.height - m.points[i + 1];
      at[i] = t[0] * x + t[2] * y + t[4];
      at[i + 1] = t[1] * x + t[3] * y + t[5];
    }
    npdf_mark mark = m.mark;
    std::copy(at.begin(), at.begin() + 4, mark.rect);
    mark.width *= unit;
    mark.dash[0] *= unit;
    mark.dash[1] *= unit;
    mark.font_size *= unit;
    mark.text = m.text.empty() ? nullptr : m.text.c_str();
    mark.image = m.image.empty() ? nullptr : m.image.data();
    placed.push_back(std::move(at));
    const bool lines = mark.kind >= NPDF_MARK_LINE && mark.kind <= NPDF_MARK_STRIKEOUT;
    mark.points = lines ? placed.back().data() : nullptr;
    mark.point_count = lines ? placed.back().size() / 2 : 0;
    marks.push_back(mark);
  }
  npdf_document_close(opened.doc);
  free(bytes);
  if (ok && font && font_size)
    ok = npdf_writer_set_form_font(writer.get(), npdf_writer_add_unicode_font(
                                                     writer.get(), "MarkFont", font, font_size));
  size_t missing = 0;
  ok = ok && (marks.empty() ||
              npdf_writer_add_marks(writer.get(), marks.data(), marks.size(), &missing));
  uint8_t* out = nullptr;
  size_t out_size = 0;
  ok = ok && npdf_writer_write_incremental(writer.get(), &out, &out_size) && out;
  if (ok) g_output_buffer.assign(out, out + out_size);
  free(out);
  if (!ok) {
    g_last_error = "A mark could not be added";
    return 0;
  }
  return 1 + static_cast<int>(std::min<size_t>(missing, 1000000));
}

// ============================================================
// Digital signatures
// ============================================================
//
// nanopdf_sign_pdf signs the viewed document with a certificate file. For a timestamp in
// the signature, JS sends nanopdf_sign_tsreq_buffer to a timestamp authority and passes the
// answer to nanopdf_sign_finalize. The PDF is in nanopdf_sign_get_buffer.

static std::vector<uint8_t> g_sign_output;
static std::vector<uint8_t> g_sign_tsreq;

// The signed PDF that waits for a timestamp.
struct SignSession {
  std::vector<uint8_t> pdf;
  size_t byte_range[4] = {0, 0, 0, 0};
  uint64_t nonce = 0;
};
static SignSession g_sign_session;
static std::string g_signer_name;
static size_t g_sign_missing_glyphs = 0;
static void load_signature_fields();

static const char kBadCertificateFile[] =
    "Wrong certificate password, or a file without an RSA, P-256 or P-384 key";

static const char* timestamp_error(npdf_timestamp_status status) {
  switch (status) {
    case NPDF_TIMESTAMP_REFUSED: return "The timestamp service declined the request";
    case NPDF_TIMESTAMP_TOO_LARGE: return "The timestamp is too large";
    case NPDF_TIMESTAMP_BAD: return "This is not a valid timestamp for this request";
    default: return "Could not store the timestamp";
  }
}

// A name that no field of the viewed document has.
static std::string free_signature_name() {
  const uint32_t count = npdf_document_form_field_count(g_c11_pdf);
  auto field = std::make_unique<npdf_form_field_info>();
  for (uint32_t i = 1;; ++i) {
    const std::string name = "Signature" + std::to_string(i);
    bool taken = false;
    for (uint32_t k = 0; k < count && !taken; ++k)
      taken = npdf_document_get_form_field(g_c11_pdf, k, field.get()) && name == field->name;
    if (!taken) return name;
  }
}

static uint8_t* g_sign_page = nullptr;

EMSCRIPTEN_KEEPALIVE
void nanopdf_sign_page_release() {
  std::free(g_sign_page);
  g_sign_page = nullptr;
}

// Size and place of a page as it is shown, for placing the signature, as JSON (see
// npdf_page_view), and its picture of at most `max_pixels` a side in
// nanopdf_sign_page_pixels, as RGBA. pixelWidth is 0 if it cannot be drawn.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_sign_page_view(int page, int max_pixels) {
  nanopdf_sign_page_release();
  npdf_page_view view = {};
  if (!g_c11_pdf || page < 0 || max_pixels <= 0 ||
      !npdf_document_page_view(g_c11_pdf, static_cast<uint32_t>(page), &view))
    return nullptr;
  uint32_t width = 0, height = 0;
  size_t size = 0;
  do {
    nanopdf_sign_page_release();
    npdf_render_context* context = npdf_render_context_create(g_c11_pdf, 0);
    if (!context) break;
    if (!npdf_render_context_page(context, static_cast<uint32_t>(page),
                                  max_pixels / std::max(view.width, view.height),
                                  static_cast<uint32_t>(max_pixels) + 1, NPDF_PIXEL_FORMAT_RGBA,
                                  &g_sign_page, &width, &height, &size))
      width = height = 0;
    npdf_render_context_destroy(context);
  } while (width && supply_builtin_fonts(g_c11_pdf));
  const double* m = view.to_page;
  char json[512];
  snprintf(json, sizeof(json),
           "{\"width\":%.17g,\"height\":%.17g,\"toPage\":[%.17g,%.17g,%.17g,%.17g,%.17g,%.17g],"
           "\"pixelWidth\":%u,\"pixelHeight\":%u}",
           view.width, view.height, m[0], m[1], m[2], m[3], m[4], m[5], width, height);
  g_text_buffer = json;
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const uint8_t* nanopdf_sign_page_pixels() { return g_sign_page; }

// The signer's name in a certificate file, or null if the file cannot be used.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_sign_signer_name(const uint8_t* p12, size_t p12_size, const char* password) {
  char name[256] = {0};
  if (npdf_pkcs12_signer_name(p12, p12_size, password ? password : "", name) != NPDF_SIGN_OK) {
    g_last_error = kBadCertificateFile;
    return nullptr;
  }
  g_signer_name = name;
  return g_signer_name.c_str();
}

// How many characters of the last visible signature its font does not have.
EMSCRIPTEN_KEEPALIVE
int nanopdf_sign_missing_glyphs() { return static_cast<int>(g_sign_missing_glyphs); }

// Sign the viewed document, or the locked original that it was unlocked from, which
// `pdf_password` opens. The signature shows on `page` at (x, y) in points from the lower
// left; it is invisible if width or height is 0. `font`, if given, is a TrueType or OpenType
// font for its text, of which the characters shown are embedded; without it, only Latin-1
// characters can be shown. `certify` (npdf_certification) limits what may be changed later.
// Returns 1 on success.
EMSCRIPTEN_KEEPALIVE
int nanopdf_sign_pdf(const uint8_t* p12, size_t p12_size, const char* p12_password,
                     const char* pdf_password, const char* reason, const char* location,
                     int page, double x, double y, double width, double height, int timestamp,
                     uint32_t nonce_lo, uint32_t nonce_hi, const uint8_t* font,
                     size_t font_size, int certify) {
  g_sign_missing_glyphs = 0;
  g_sign_output.clear();
  g_sign_tsreq.clear();
  g_sign_session = SignSession();
  if (!g_c11_pdf || !g_pdf_data) {
    g_last_error = "No PDF loaded";
    return 0;
  }
  if (!p12 || p12_size == 0 || page < 0) {
    g_last_error = "No certificate file";
    return 0;
  }
  std::unique_ptr<npdf_writer, void (*)(npdf_writer*)> writer(npdf_writer_create(),
                                                             npdf_writer_destroy);
  if (!writer ||
      !npdf_writer_load_existing_password(writer.get(), g_signed_data ? g_signed_data : g_pdf_data,
                                          g_signed_data ? g_signed_size : g_pdf_size,
                                          pdf_password ? pdf_password : "")) {
    g_last_error = "This PDF cannot be signed; it may be damaged";
    return 0;
  }
  if (npdf_document_certification(g_c11_pdf) == NPDF_CERTIFY_NO_CHANGES) {
    g_last_error = "This PDF was certified and allows no more signatures";
    return 0;
  }
  load_signature_fields();
  if (certify && g_pdf && std::any_of(g_pdf->catalog.signature_fields.begin(),
                                      g_pdf->catalog.signature_fields.end(),
                                      [](const auto& f) { return f.signature_present; })) {
    g_last_error = "Only the first signature of a PDF can certify it";
    return 0;
  }
  const std::string name = free_signature_name();
  npdf_signature_options options = {};
  options.certify = static_cast<npdf_certification>(std::clamp(certify, 0, 3));
  options.field_name = name.c_str();
  options.page_index = static_cast<uint32_t>(page);
  if (width > 0 && height > 0) {
    options.rect[0] = x;
    options.rect[1] = y;
    options.rect[2] = x + width;
    options.rect[3] = y + height;
  }
  options.reason = reason && reason[0] ? reason : nullptr;
  options.location = location && location[0] ? location : nullptr;
  options.timestamp_capacity = timestamp ? 32768 : 0;
  if (font && font_size && width > 0 && height > 0) {
    char signer[256] = {0};
    if (npdf_pkcs12_signer_name(p12, p12_size, p12_password ? p12_password : "", signer) !=
        NPDF_SIGN_OK) {
      g_last_error = kBadCertificateFile;
      return 0;
    }
    options.font = npdf_writer_add_unicode_font(writer.get(), "SignatureFont", font, font_size);
    if (!options.font) {
      g_last_error = "The font for the visible signature cannot be used";
      return 0;
    }
    for (const char* text : {static_cast<const char*>(signer), reason, location}) {
      size_t missing = 0;
      if (text && text[0])
        std::free(npdf_writer_font_text(writer.get(), options.font, text, &missing));
      g_sign_missing_glyphs += missing;
    }
  }
  uint8_t* out = nullptr;
  size_t size = 0;
  const npdf_sign_status status =
      npdf_writer_sign_pkcs12(writer.get(), &options, p12, p12_size,
                              p12_password ? p12_password : "", &out, &size);
  std::vector<uint8_t> pdf;
  if (out) pdf.assign(out, out + size);
  std::free(out);
  if (status != NPDF_SIGN_OK || pdf.empty()) {
    g_last_error = status == NPDF_SIGN_BAD_CERTIFICATE_FILE
                       ? kBadCertificateFile
                       : "Could not sign this PDF";
    return 0;
  }
  if (timestamp) {
    // The new signature is the one that covers the file to its end.
    SignSession session;
    session.nonce = static_cast<uint64_t>(nonce_hi) << 32 | nonce_lo;
    g_sign_tsreq.resize(128);
    size_t n = 0;
    if (npdf_signature_last_range(pdf.data(), pdf.size(), session.byte_range))
      n = npdf_signature_timestamp_request(pdf.data(), pdf.size(), session.byte_range,
                                           session.nonce, g_sign_tsreq.data(), 128);
    g_sign_tsreq.resize(n);
    if (n == 0) {
      g_last_error = "Could not make the timestamp request";
      return 0;
    }
    session.pdf = pdf;
    g_sign_session = std::move(session);
  }
  g_sign_output = std::move(pdf);
  return 1;
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_sign_tsreq_buffer() {
  return g_sign_tsreq.empty() ? nullptr : g_sign_tsreq.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_sign_tsreq_size() {
  return g_sign_tsreq.size();
}

// Put the answer of the timestamp authority into the signature. After a failure, another
// answer to the same request can be tried.
EMSCRIPTEN_KEEPALIVE
int nanopdf_sign_finalize(const uint8_t* response, size_t size) {
  g_sign_output.clear();
  if (g_sign_session.pdf.empty() || !response) {
    g_last_error = "There is no timestamp request to answer";
    return 0;
  }
  const npdf_timestamp_status status = npdf_signature_timestamp_embed(
      g_sign_session.pdf.data(), g_sign_session.pdf.size(), g_sign_session.byte_range, response,
      size, g_sign_session.nonce);
  if (status != NPDF_TIMESTAMP_OK) {
    g_last_error = timestamp_error(status);
    return 0;
  }
  g_sign_output = std::move(g_sign_session.pdf);
  g_sign_session = SignSession();
  return 1;
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_sign_get_buffer() {
  return g_sign_output.empty() ? nullptr : g_sign_output.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_sign_get_size() {
  return g_sign_output.size();
}

// ============================================================
// PDF Merge / Split API
// ============================================================

// The documents whose pages go into the new one, and those pages in order.
struct MergeSource {
  std::vector<uint8_t> bytes;  // must stay where they are while `doc` is open
  npdf_document* doc = nullptr;
  MergeSource() = default;
  MergeSource(const MergeSource&) = delete;
  MergeSource& operator=(const MergeSource&) = delete;
  ~MergeSource() { if (doc) npdf_document_close(doc); }
};
static bool g_merging = false;
static std::vector<std::unique_ptr<MergeSource>> g_merge_sources;
static std::vector<npdf_page_pick> g_merge_picks;
static npdf_copy_pages_report g_merge_report;
static std::vector<uint8_t> g_merge_output;

static bool parse_merge_page_indices(const char* text, std::vector<int>* out) {
  if (!text || !out) return false;
  out->clear();
  const char* p = text;
  auto skip_space = [&]() { while (*p == ' ' || *p == '\n' || *p == '\t') ++p; };
  skip_space();
  if (*p++ != '[') return false;
  skip_space();
  if (*p == ']') { ++p; skip_space(); return *p == '\0'; }
  for (;;) {
    if (*p < '0' || *p > '9') return false;
    int value = 0;
    while (*p >= '0' && *p <= '9') {
      const int digit = *p++ - '0';
      if (value > (INT32_MAX - digit) / 10) return false;
      value = value * 10 + digit;
    }
    out->push_back(value);
    skip_space();
    if (*p == ']') { ++p; skip_space(); return *p == '\0'; }
    if (*p++ != ',') return false;
    skip_space();
  }
}

static void clear_merge() {
  g_merging = false;
  g_merge_picks.clear();
  g_merge_sources.clear();
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_merge_clear() {
  clear_merge();
  g_merge_report = {};
  std::vector<uint8_t>().swap(g_merge_output);
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_merge_start() {
  nanopdf_merge_clear();
  g_merging = true;
}

static bool has_form(const std::vector<uint8_t>& bytes) {
  npdf_document* doc = open_c11(bytes.data(), bytes.size());
  if (!doc) return false;
  npdf_value form;
  npdf_value_init(&form);
  npdf_annot_acroform(doc, &form);
  const bool has = form.kind == NPDF_VALUE_DICT;
  npdf_value_destroy(&form);
  npdf_document_close(doc);
  return has;
}

// Store pictures of the fields that have none. A form can ask that programs draw its fields
// themselves, which would apply to all forms in the new file, and spoil those with pictures.
static void draw_fields(std::vector<uint8_t>* bytes) {
  std::unique_ptr<npdf_writer, decltype(&npdf_writer_destroy)> writer(
      npdf_writer_create(), &npdf_writer_destroy);
  uint8_t* out = nullptr;
  size_t size = 0;
  uint32_t drawn = 0;
  if (writer && npdf_writer_load_existing(writer.get(), bytes->data(), bytes->size()) &&
      npdf_writer_draw_fields(writer.get(), &drawn) && drawn > 0 &&
      npdf_writer_write_incremental(writer.get(), &out, &size) && out)
    bytes->assign(out, out + size);
  free(out);
}

// Returns the index of the source, or -1.
static int add_merge_source(std::vector<uint8_t> bytes) {
  if (has_form(bytes)) draw_fields(&bytes);
  auto source = std::make_unique<MergeSource>();
  source->bytes = std::move(bytes);
  npdf_document_out opened = {};
  const int ok = npdf_document_open(source->bytes.data(), source->bytes.size(), &opened);
  source->doc = opened.doc;
  if (source->doc && npdf_document_is_encrypted(source->doc)) {
    g_last_error = "This PDF needs a password: open it first, and save it without one";
    return -1;
  }
  if (!ok || !source->doc || npdf_document_page_count(source->doc) == 0) {
    g_last_error = "Could not parse PDF input";
    return -1;
  }
  g_merge_sources.push_back(std::move(source));
  return static_cast<int>(g_merge_sources.size()) - 1;
}

// Remove what is in `count` areas of a PDF that is not encrypted, for good, and cover them with
// black. Each area is five numbers: page (0-based), x, y, width and height in points of the page
// as it is shown, from its lower left corner. The new file is in nanopdf_export_get_buffer.
// Returns null on failure, or JSON: how much was removed, and `refused`, the pages that were
// left as they are, because it is not certain what is in the areas.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_redact(const uint8_t* data, size_t size, const double* numbers, int count) {
  if (!data || !size || !numbers || count <= 0) {
    g_last_error = "No areas to remove";
    return nullptr;
  }
  npdf_document* doc = open_c11(data, size);
  std::vector<npdf_redact_area> areas(static_cast<size_t>(count));
  bool ok = doc != nullptr;
  for (int i = 0; ok && i < count; ++i) {
    const double* n = numbers + 5 * i;
    npdf_page_view view = {};
    ok = n[0] >= 0 && n[0] < npdf_document_page_count(doc) &&
        npdf_document_page_view(doc, static_cast<uint32_t>(n[0]), &view);
    if (!ok) break;
    npdf_redact_area& a = areas[i];
    a = {};
    a.page = static_cast<uint32_t>(n[0]);
    const double* m = view.to_page;
    for (int k = 0; k < 2; ++k) {
      const double x = n[1] + k * n[3], y = view.height - (n[2] + k * n[4]);
      a.rect[2 * k] = m[0] * x + m[2] * y + m[4];
      a.rect[2 * k + 1] = m[1] * x + m[3] * y + m[5];
    }
  }
  npdf_document_close(doc);
  if (!ok) {
    g_last_error = "The area is not on a page of this PDF";
    return nullptr;
  }
  uint8_t* out = nullptr;
  size_t out_size = 0;
  npdf_redact_report r = {};
  if (!npdf_redact(data, size, "", areas.data(), areas.size(), 1, &out, &out_size, &r) || !out) {
    free(out);
    g_last_error = std::string("Could not remove the content: ") + (r.error ? r.error : "out of memory");
    return nullptr;
  }
  g_output_buffer.assign(out, out + out_size);
  free(out);
  std::set<uint32_t> refused;
  for (const npdf_redact_area& a : areas)
    if (a.refused) refused.insert(a.page);
  std::string json = "{\"glyphs\":" + std::to_string(r.glyphs) +
      ",\"images\":" + std::to_string(r.images) + ",\"shapes\":" + std::to_string(r.shapes) +
      ",\"annotations\":" + std::to_string(r.annotations) + ",\"refused\":[";
  for (uint32_t page : refused) {
    if (json.back() != '[') json += ',';
    json += std::to_string(page);
  }
  g_text_buffer = json + "]}";
  return g_text_buffer.c_str();
}

// Make a PDF known to the merge without adding pages of it yet. Returns its index, or -1.
EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_source(const uint8_t* data, size_t size) {
  if (!g_merging || !data || !size) {
    g_last_error = "Invalid PDF data for merge";
    return -1;
  }
  return add_merge_source(std::vector<uint8_t>(data, data + size));
}

// Add a page of a source, turned clockwise by `turn` degrees.
EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_page(int source, int page, int turn) {
  if (!g_merging || source < 0 || source >= static_cast<int>(g_merge_sources.size())) {
    g_last_error = "Invalid PDF data for merge";
    return 0;
  }
  npdf_document* doc = g_merge_sources[source]->doc;
  if (page < 0 || static_cast<uint32_t>(page) >= npdf_document_page_count(doc) || turn % 90 != 0) {
    g_last_error = "Selected page is out of range";
    return 0;
  }
  npdf_page_pick pick = {};
  pick.doc = doc;
  pick.page = static_cast<uint32_t>(page);
  pick.turn = turn;
  g_merge_picks.push_back(pick);
  return 1;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_pdf_pages(const uint8_t* data, size_t size,
                                const char* page_indices_json) {
  std::vector<int> indices;
  if (page_indices_json &&
      !parse_merge_page_indices(page_indices_json, &indices)) {
    g_last_error = "Invalid page selection";
    return 0;
  }
  if (page_indices_json && indices.empty()) {
    g_last_error = "No pages selected";
    return 0;
  }
  const int source = nanopdf_merge_add_source(data, size);
  if (source < 0) return 0;
  if (!page_indices_json) {
    indices.resize(npdf_document_page_count(g_merge_sources[source]->doc));
    for (size_t i = 0; i < indices.size(); ++i) indices[i] = static_cast<int>(i);
  }
  const size_t before = g_merge_picks.size();
  for (int index : indices) {
    if (!nanopdf_merge_add_page(source, index, 0)) {
      g_merge_picks.resize(before);
      g_merge_sources.pop_back();
      return 0;
    }
  }
  return static_cast<int>(indices.size());
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_pdf(const uint8_t* data, size_t size) {
  return nanopdf_merge_add_pdf_pages(data, size, nullptr) > 0
      ? static_cast<int>(g_merge_sources.size()) : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_image(const uint8_t* data, size_t size) {
  if (!g_merging || !data || !size) {
    g_last_error = "Invalid image input";
    return 0;
  }
  nanopdf::ImageData image = size >= 2 && data[0] == 0xff && data[1] == 0xd8
      ? nanopdf::ImageData::FromJpegPassthrough(data, size)
      : nanopdf::ImageData::FromMemory(data, size);
  if (!image.valid()) {
    g_last_error = "Could not decode image input";
    return 0;
  }
  if (image.channels == 2 || image.channels == 4) {
    const size_t count = static_cast<size_t>(image.width) * image.height;
    std::vector<uint8_t> rgb(count * 3);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t alpha = image.raw_data[i * image.channels + image.channels - 1];
      for (int channel = 0; channel < 3; ++channel) {
        const uint8_t source = image.raw_data[i * image.channels +
            (image.channels == 2 ? 0 : channel)];
        rgb[i * 3 + channel] = static_cast<uint8_t>(
            (static_cast<unsigned>(source) * alpha +
             255u * (255u - alpha) + 127u) / 255u);
      }
    }
    image.raw_data.swap(rgb);
    image.channels = 3;
  }
  nanopdf::PdfWriter writer;
  writer.add_image_page_fit(image);
  std::vector<uint8_t> page;
  const auto result = writer.write_to_memory(page);
  if (!result.success) {
    g_last_error = result.error;
    return 0;
  }
  const int source = add_merge_source(std::move(page));
  return source >= 0 ? nanopdf_merge_add_page(source, 0, 0) : 0;
}

static int copy_picked_pages(const std::vector<npdf_page_pick>& picks) {
  uint8_t* out = nullptr;
  size_t size = 0;
  g_merge_report = {};
  const int ok = npdf_copy_pages(picks.data(), picks.size(), nullptr, &out, &size, &g_merge_report);
  if (ok && out) g_merge_output.assign(out, out + size);
  else g_last_error = std::string("Could not copy the pages: ") +
      (g_merge_report.error ? g_merge_report.error : "out of memory");
  free(out);
  return ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_finish() {
  if (!g_merging || g_merge_picks.empty()) {
    g_last_error = "No pages added for merge";
    return 0;
  }
  g_merge_output.clear();
  const int ok = copy_picked_pages(g_merge_picks);
  clear_merge();
  return ok;
}

// What the last merge or split did with things that are not just content of the pages.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_merge_get_report() {
  static std::string json;
  const npdf_copy_pages_report& r = g_merge_report;
  const auto lost = [&](unsigned what) { return r.losses & what ? "true" : "false"; };
  json = "{\"pages\":" + std::to_string(r.pages) + ",\"fields\":" + std::to_string(r.fields) +
      ",\"bookmarks\":" + std::to_string(r.bookmarks) +
      ",\"renamedFields\":" + std::to_string(r.renamed_fields) +
      ",\"droppedLinks\":" + std::to_string(r.dropped_links) +
      ",\"unreadable\":" + std::to_string(r.unreadable) +
      ",\"signatures\":" + lost(NPDF_PAGES_NO_SIGNATURES) +
      ",\"structure\":" + lost(NPDF_PAGES_NO_STRUCTURE) +
      ",\"attachments\":" + lost(NPDF_PAGES_NO_ATTACHMENTS) +
      ",\"scripts\":" + lost(NPDF_PAGES_NO_SCRIPTS) +
      ",\"xfa\":" + lost(NPDF_PAGES_NO_XFA) + "}";
  return json.c_str();
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_merge_get_buffer() {
  if (g_merge_output.empty()) return nullptr;
  return g_merge_output.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_merge_get_size() {
  return g_merge_output.size();
}

// Split pages from a loaded PDF into a new PDF
// page_indices_json: JSON array of 0-based page indices, e.g. "[0,2,5]"
EMSCRIPTEN_KEEPALIVE
int nanopdf_split_pages(const char* page_indices_json) {
  std::vector<int> indices;
  if (!g_c11_pdf) {
    g_last_error = "No PDF loaded, or it cannot be read";
    return 0;
  }
  if (!parse_merge_page_indices(page_indices_json, &indices) || indices.empty()) {
    g_last_error = "Invalid page selection";
    return 0;
  }
  std::vector<npdf_page_pick> picks(indices.size());
  for (size_t i = 0; i < indices.size(); ++i) {
    picks[i].doc = g_c11_pdf;
    picks[i].page = static_cast<uint32_t>(indices[i]);
  }
  g_merge_output.clear();  // Reuse merge output buffer
  return copy_picked_pages(picks);
}

// ============================================================
// Signature Validation API
// ============================================================

// Put the texts of `field` into `sig`, readable also if the file is encrypted.
static void read_signature_texts(const FormNode& field, nanopdf::SignatureField& sig) {
  sig.name = field.name;
  if (!field.value) return;
  const DocValue& dict = *field.value;
  for (const char* key : {"Reason", "Location", "M", "ContactInfo", "Name"}) {
    const DocValue text = dict[key];
    if (!text.is_string()) continue;
    nanopdf::Value& to = sig.signature_dict[key];
    to.type = nanopdf::Value::STRING;
    to.str = text.bytes();
  }
  if (!sig.signing_date.empty()) sig.signing_date = dict["M"].text();
  if (sig.locked_fields.empty()) return;
  sig.locked_fields.clear();
  const DocValue references = dict["Reference"];
  for (size_t i = 0; i < references.size(); ++i) {
    const DocValue fields = references[i]["TransformParams"]["Fields"];
    for (size_t j = 0; j < fields.size(); ++j) sig.locked_fields.push_back(fields[j].text());
  }
}

// List the signature fields, once. The C++ core finds only those that are not inside other
// fields, and does not decrypt their texts, so nanopdf-c finds and reads them.
static void load_signature_fields() {
  auto& signatures = g_pdf->catalog.signature_fields;
  if (!signatures.empty()) return;
  if (!g_c11_pdf) {
    g_pdf->parse_signature_fields();
    return;
  }
  const auto dictionary = [](uint32_t object, uint16_t generation) {
    const nanopdf::ResolvedObject found = nanopdf::resolve_reference(*g_pdf, object, generation);
    return found.success && found.value.type == nanopdf::Value::DICTIONARY ? found.value.dict
                                                                            : nanopdf::Dictionary();
  };
  walk_form(g_c11_pdf, [&](const FormNode& field) {
    if (field.type != "Sig" || !field.object) return;
    nanopdf::Dictionary dict = dictionary(field.object, field.generation);
    if (dict.empty()) return;
    if (!dict.count("V") && field.value_object) {
      nanopdf::Dictionary above = dictionary(field.value_object, field.value_generation);
      if (above.count("V")) dict["V"] = above["V"];
    }
    if (!dict.count("Rect") && field.kids->size()) {
      const auto [object, generation] = field.kids->ref(size_t{0});
      nanopdf::Dictionary widget = dictionary(object, generation);
      for (const char* key : {"Rect", "P", "F"})
        if (widget.count(key)) dict[key] = widget[key];
    }
    nanopdf::SignatureField sig = nanopdf::Pdf::parse_signature_field(*g_pdf, dict);
    read_signature_texts(field, sig);
    signatures.push_back(std::move(sig));
  });
}

// Get all signature fields as JSON
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_signatures() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  load_signature_fields();

  std::string json = "{\"signatures\":[";
  for (size_t i = 0; i < g_pdf->catalog.signature_fields.size(); ++i) {
    const auto& sig = g_pdf->catalog.signature_fields[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"name\":\"" + json_escape(sig.name) + "\"";
    json += ",\"signed\":" + std::string(sig.is_signed ? "true" : "false");
    json += ",\"signaturePresent\":" + std::string(sig.signature_present ? "true" : "false");
    json += ",\"byteRangeValid\":" + std::string(sig.byte_range_valid ? "true" : "false");
    json += ",\"contentsLength\":" + std::to_string(sig.signature_contents.size());
    if (!sig.byte_range.empty()) {
      json += ",\"byteRange\":[";
      for (size_t j = 0; j < sig.byte_range.size(); ++j) {
        if (j > 0) json += ",";
        json += std::to_string(sig.byte_range[j]);
      }
      json += "]";
    }
    if (!sig.digest_algorithm.empty())
      json += ",\"digestAlgorithm\":\"" + json_escape(sig.digest_algorithm) + "\"";
    // From the dictionary, as the parser only takes them from one that is part of the field.
    const std::pair<const char*, const char*> texts[] = {
        {"Reason", "reason"}, {"Location", "location"}, {"M", "date"},
        {"ContactInfo", "contact"}, {"Name", "signerName"}};
    for (const auto& [key, label] : texts) {
      const auto it = sig.signature_dict.find(key);
      if (it == sig.signature_dict.end() || it->second.type != nanopdf::Value::STRING) continue;
      char* text = npdf_pdf_string(reinterpret_cast<const uint8_t*>(it->second.str.data()),
                                   it->second.str.size());
      if (text && text[0])
        json += ",\"" + std::string(label) + "\":\"" + json_escape(text) + "\"";
      std::free(text);
    }
    if (!sig.filter.empty())
      json += ",\"filter\":\"" + json_escape(sig.filter) + "\"";
    if (!sig.subfilter.empty())
      json += ",\"subFilter\":\"" + json_escape(sig.subfilter) + "\"";
    json += ",\"isCertification\":" + std::string(sig.is_certification_signature ? "true" : "false");
    json += ",\"mdpPermissions\":" + std::to_string(sig.mdp_permissions);
    if (!sig.transform_method.empty())
      json += ",\"transformMethod\":\"" + json_escape(sig.transform_method) + "\"";
    if (!sig.locked_fields.empty()) {
      json += ",\"lockedFields\":[";
      for (size_t j = 0; j < sig.locked_fields.size(); ++j) {
        if (j > 0) json += ",";
        json += "\"" + json_escape(sig.locked_fields[j]) + "\"";
      }
      json += "]";
    }
    json += ",\"hasTimestamp\":" + std::string(sig.has_timestamp ? "true" : "false");
    json += ",\"isDocumentTimestamp\":" + std::string(sig.is_document_timestamp ? "true" : "false");
    if (sig.has_timestamp)
      json += ",\"timestampType\":\"" + std::string(sig.is_document_timestamp ? "document_timestamp" : "embedded") + "\"";
    if (sig.has_timestamp && !sig.timestamp_date.empty())
      json += ",\"timestampDate\":\"" + json_escape(sig.timestamp_date) + "\"";
    if (sig.has_timestamp && !sig.timestamp_authority.empty())
      json += ",\"timestampAuthority\":\"" + json_escape(sig.timestamp_authority) + "\"";
    if (sig.has_timestamp && !sig.timestamp_hash_algorithm.empty())
      json += ",\"timestampHashAlgorithm\":\"" + json_escape(sig.timestamp_hash_algorithm) + "\"";
    if (sig.has_timestamp && !sig.timestamp_token.empty())
      json += ",\"timestampTokenLength\":" + std::to_string(sig.timestamp_token.size());
    if (sig.rect.size() >= 4) {
      json += ",\"rect\":[" + std::to_string(sig.rect[0]) + ","
              + std::to_string(sig.rect[1]) + ","
              + std::to_string(sig.rect[2]) + ","
              + std::to_string(sig.rect[3]) + "]";
    }
    json += "}";
  }
  json += "],\"count\":" + std::to_string(g_pdf->catalog.signature_fields.size()) + "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// After loading a decrypted copy: the encrypted file it was made from, which is what
// its signatures are checked against, and what is signed. Takes over `data` from malloc.
// Without data, the loaded PDF is used again.
EMSCRIPTEN_KEEPALIVE
int nanopdf_set_signed_original(uint8_t* data, size_t size) {
  free(g_signed_data);
  g_signed_data = nullptr;
  g_signed_size = 0;
  if (!g_pdf || !data || size == 0) {
    free(data);
    return 0;
  }
  g_signed_data = data;
  g_signed_size = size;
  return 1;
}

// The /ByteRange of a signature, which must have four numbers.
static npdf_signature_range signed_range(const nanopdf::SignatureField& sig) {
  npdf_signature_range range;
  for (int i = 0; i < 4; ++i)
    range.byte_range[i] = static_cast<size_t>(std::min<uint64_t>(sig.byte_range[i], SIZE_MAX));
  return range;
}

// Check signature `sig` of the viewed document: against the file it came from if that
// was encrypted.
static std::unique_ptr<npdf_signature_check> check_signature(
    const nanopdf::SignatureField& sig) {
  auto check = std::make_unique<npdf_signature_check>();
  if (!sig.signature_present || sig.byte_range.size() != 4) {
    std::snprintf(check->reason, sizeof(check->reason), "%s",
                  sig.signature_present ? "the signed range is missing or unusual"
                                        : "the field is not signed");
    return check;
  }
  npdf_signature_verify(g_signed_data ? g_signed_data : g_pdf_data,
                        g_signed_data ? g_signed_size : g_pdf_size,
                        signed_range(sig).byte_range, check.get());
  return check;
}

// "2026-01-02 03:04:05 UTC" for an ASN.1 time.
static std::string readable_time(const std::string& raw) {
  std::string t = raw;
  if (t.size() < 13 || t.back() != 'Z') return raw;
  if (t.find_first_not_of("0123456789") == 12)  // two-digit year
    t = (t[0] < '5' ? "20" : "19") + t;
  if (t.find_first_not_of("0123456789") != 14) return raw;
  return t.substr(0, 4) + "-" + t.substr(4, 2) + "-" + t.substr(6, 2) + " " +
         t.substr(8, 2) + ":" + t.substr(10, 2) + ":" + t.substr(12, 2) + " UTC";
}

// Validate a specific signature by index
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_validate_signature(int sig_index) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  load_signature_fields();

  if (sig_index < 0 || sig_index >= static_cast<int>(g_pdf->catalog.signature_fields.size())) {
    g_text_buffer = "{\"error\":\"Invalid signature index\"}";
    return g_text_buffer.c_str();
  }

  const auto& sig = g_pdf->catalog.signature_fields[sig_index];
  const auto check = check_signature(sig);
  const char* status = check->status == NPDF_SIGNATURE_VALID     ? "valid"
                       : check->status == NPDF_SIGNATURE_INVALID ? "invalid"
                                                                 : "unknown";
  const auto text = [](const char* value) { return "\"" + json_escape(value) + "\""; };
  const auto flag = [](int value) { return std::string(value ? "true" : "false"); };
  std::string json = "{\"status\":" + text(status);
  json += ",\"success\":" + flag(check->status == NPDF_SIGNATURE_VALID);
  json += ",\"integrityValid\":" + flag(check->content_unchanged);
  json += ",\"signatureValid\":" + flag(check->key_matches);
  json += ",\"coversWholeFile\":" + flag(check->covers_file);
  json += ",\"weak\":" + flag(check->weak);
  json += ",\"isTimestamp\":" + flag(check->is_timestamp);
  if (check->has_timestamp) {
    json += ",\"timestampValid\":" + flag(check->timestamp_valid);
    json += ",\"timestampTime\":" + text(readable_time(check->timestamp_time).c_str());
    json += ",\"timestampAuthority\":" + text(check->timestamp_authority);
  }
  if (check->signer[0]) json += ",\"signerName\":" + text(check->signer);
  if (check->signing_time[0])
    json += ",\"signingTime\":" + text(readable_time(check->signing_time).c_str());
  if (check->digest[0]) json += ",\"digestAlgorithm\":" + text(check->digest);
  if (check->key[0]) json += ",\"keyAlgorithm\":" + text(check->key);
  if (check->reason[0]) json += ",\"reason\":" + text(check->reason);
  json += "}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// What was changed after signature `sig_index`, as JSON; `password` opens the original of an
// unlocked document. "changes" lists validation, metadata, fields, signatures, comments,
// locked and content.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_signature_changes(int sig_index, const char* password) {
  g_text_buffer = "{\"checked\":false}";
  if (!g_pdf || !g_pdf_data) return g_text_buffer.c_str();
  load_signature_fields();
  const auto& fields = g_pdf->catalog.signature_fields;
  if (sig_index < 0 || sig_index >= static_cast<int>(fields.size()) ||
      !fields[sig_index].signature_present || fields[sig_index].byte_range.size() != 4)
    return g_text_buffer.c_str();
  npdf_signature_changes r = {};
  if (!npdf_signature_check_changes(g_signed_data ? g_signed_data : g_pdf_data,
                                    g_signed_data ? g_signed_size : g_pdf_size,
                                    password ? password : "",
                                    signed_range(fields[sig_index]).byte_range, &r))
    return g_text_buffer.c_str();
  static const char* const kNames[] = {"validation", "metadata", "fields", "signatures",
                                       "comments", "locked", "content"};
  std::string list;
  for (int i = 0; i < 7; ++i)
    if (r.changes & (1u << i)) list += (list.empty() ? "\"" : ",\"") + std::string(kNames[i]) + "\"";
  g_text_buffer = "{\"checked\":true,\"changes\":[" + list + "],\"certification\":" +
                  std::to_string(static_cast<int>(r.certification)) + ",\"certifies\":" +
                  (r.certifies ? "true" : "false") + ",\"allowed\":" +
                  (r.allowed ? "true" : "false") + "}";
  return g_text_buffer.c_str();
}

// Validate the signer certificate chain of signature @sig_index against a
// trust store built from the PEM CA bundle in @ca_pem (length @ca_len). Returns
// JSON: {certCount, trustChecked, trusted, anchorCN, error}. With no CA bundle
// (@ca_len == 0) trustChecked is false — the signer's integrity is still valid
// (see nanopdf_validate_signature), but trust against a root store is "not
// checked". This is path validation only: signature chain + validity period +
// CA basic-constraints; CRL/OCSP revocation is out of scope.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_verify_trust(int sig_index, const uint8_t* ca_pem,
                                 size_t ca_len) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  load_signature_fields();
  if (sig_index < 0 ||
      sig_index >= static_cast<int>(g_pdf->catalog.signature_fields.size())) {
    g_text_buffer = "{\"error\":\"Invalid signature index\"}";
    return g_text_buffer.c_str();
  }

  const auto& sig = g_pdf->catalog.signature_fields[sig_index];
  auto chain = nanopdf::cms::extract_certificates(sig.signature_contents);
  // What counts is the certificate of the key that signed, wherever it is listed.
  const auto check = check_signature(sig);
  if (check->status != NPDF_SIGNATURE_VALID || check->certificate_size == 0) {
    g_text_buffer = "{\"certCount\":" + std::to_string(chain.size()) +
                    ",\"trustChecked\":false,\"error\":\"" +
                    json_escape(std::string("signature not valid: ") + check->reason) + "\"}";
    return g_text_buffer.c_str();
  }
  std::string json = "{\"certCount\":" + std::to_string(chain.size());

  // No CA bundle supplied: integrity is checked elsewhere, trust is not.
  if (!ca_pem || ca_len == 0) {
    json += ",\"trustChecked\":false}";
    g_text_buffer = json;
    return g_text_buffer.c_str();
  }

  std::vector<npdf_signature_range> all;
  for (const auto& other : g_pdf->catalog.signature_fields)
    if (other.byte_range.size() == 4) all.push_back(signed_range(other));
  // Revocation data that was stored for later. It is signed, so a decrypted copy will do.
  npdf_validation_data stored = {};
  if (g_c11_pdf) npdf_document_validation_data(g_c11_pdf, &stored);
  auto trust = std::make_unique<npdf_signature_trust>();
  npdf_signature_check_trust(g_signed_data ? g_signed_data : g_pdf_data,
                             g_signed_data ? g_signed_size : g_pdf_size,
                             signed_range(sig).byte_range, all.data(), all.size(), ca_pem, ca_len,
                             stored.data, stored.size,
                             static_cast<int64_t>(std::time(nullptr)), trust.get());
  std::free(stored.data);
  const std::time_t when = static_cast<std::time_t>(trust->time);
  char date[16] = "";
  if (const std::tm* utc = std::gmtime(&when)) std::strftime(date, sizeof(date), "%Y-%m-%d", utc);
  json += ",\"trustChecked\":" + std::string(trust->checked ? "true" : "false");
  json += ",\"trusted\":" + std::string(trust->trusted ? "true" : "false");
  json += ",\"timeProven\":" + std::string(trust->proven ? "true" : "false");
  json += ",\"revocation\":\"" +
          std::string(trust->revocation == NPDF_REVOCATION_NONE      ? "none"
                      : trust->revocation == NPDF_REVOCATION_REVOKED ? "revoked"
                                                                     : "unknown") + "\"";
  if (trust->revocation_note[0])
    json += ",\"revocationNote\":\"" + json_escape(trust->revocation_note) + "\"";
  json += ",\"judgedAt\":\"" + std::string(date) + "\"";
  if (trust->root[0]) json += ",\"rootCN\":\"" + json_escape(trust->root) + "\"";
  if (trust->reason[0]) json += ",\"error\":\"" + json_escape(trust->reason) + "\"";
  if (trust->timestamp_reason[0])
    json += ",\"timestampError\":\"" + json_escape(trust->timestamp_reason) + "\"";
  json += "}";
  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// ---- Keeping signatures checkable ----
//
// Start with nanopdf_keep_start; download what nanopdf_keep_requests lists and pass each
// answer to nanopdf_keep_add, until nothing new is listed; then nanopdf_keep_save makes
// the PDF. With a timestamp, send nanopdf_sign_tsreq_buffer to the authority and pass its
// answer to nanopdf_keep_finish. The PDF is in nanopdf_sign_get_buffer. After that,
// nanopdf_keep_requests also lists what is missing about the timestamp, and
// nanopdf_keep_save without a timestamp stores it behind the timestamp.

// Returns the number of signatures that are valid, -1 without a document.
EMSCRIPTEN_KEEPALIVE
int nanopdf_keep_start() {
  close_keep_session();
  if (!g_pdf || !g_c11_pdf) {
    g_last_error = "No PDF loaded";
    return -1;
  }
  load_signature_fields();
  g_keep.active = true;
  npdf_document_validation_data(g_c11_pdf, &g_keep.data);
  int valid = 0;
  for (const auto& sig : g_pdf->catalog.signature_fields)
    valid += check_signature(sig)->status == NPDF_SIGNATURE_VALID;
  return valid;
}

// The PDF that is being added to.
static std::pair<const uint8_t*, size_t> keep_source() {
  if (!g_keep.stamped.empty()) return {g_keep.stamped.data(), g_keep.stamped.size()};
  if (g_signed_data) return {g_signed_data, g_signed_size};
  return {g_pdf_data, g_pdf_size};
}

// [{"kind":"certificate"|"crl"|"ocsp","url":...,"body":hex}], for all signatures. The
// addresses come from certificates that anyone can have made.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_keep_requests() {
  std::string json = "[";
  if (g_keep.active && g_pdf) {
    std::vector<npdf_signature_range> all;
    for (const auto& sig : g_pdf->catalog.signature_fields)
      if (sig.signature_present && sig.byte_range.size() == 4) all.push_back(signed_range(sig));
    if (!g_keep.stamped.empty()) all.push_back(g_keep.stamp);
    const auto [pdf, pdf_size] = keep_source();
    std::vector<npdf_signature_fetch> found(16);
    std::vector<std::string> listed;
    for (const auto& range : all) {
      const size_t n = npdf_signature_fetches(
          pdf, pdf_size, range.byte_range, all.data(), all.size(), reinterpret_cast<const uint8_t*>(""), 0,
          g_keep.data.data, g_keep.data.size, static_cast<int64_t>(std::time(nullptr)),
          found.data(), found.size());
      for (size_t i = 0; i < n && i < found.size(); ++i) {
        const auto& f = found[i];
        std::string item = "{\"kind\":\"";
        item += f.kind == NPDF_FETCH_CERTIFICATE ? "certificate"
                : f.kind == NPDF_FETCH_CRL       ? "crl"
                                                 : "ocsp";
        item += "\",\"url\":\"" + json_escape(f.url) + "\",\"body\":\"";
        for (size_t k = 0; k < f.body_size; ++k) {
          item += "0123456789abcdef"[f.body[k] >> 4];
          item += "0123456789abcdef"[f.body[k] & 15];
        }
        item += "\"}";
        if (std::find(listed.begin(), listed.end(), item) == listed.end()) listed.push_back(item);
      }
    }
    for (const auto& item : listed) json += (json.size() > 1 ? "," : "") + item;
  }
  g_text_buffer = json + "]";
  return g_text_buffer.c_str();
}

// Returns 0 if this is not a certificate, OCSP response or revocation list in DER form.
EMSCRIPTEN_KEEPALIVE
int nanopdf_keep_add(const uint8_t* der, size_t size) {
  if (!g_keep.active || !der) return 0;
  g_keep.prepared.clear();
  return npdf_validation_data_add(&g_keep.data, der, size);
}

// Returns 0 on failure, 1 on success, 2 if there is nothing to store and no timestamp was
// asked for. `password` opens the original of an unlocked document. A new timestamp
// takes the place of one that was made in this session.
EMSCRIPTEN_KEEPALIVE
int nanopdf_keep_save(const char* password, int timestamp, uint32_t nonce_lo,
                      uint32_t nonce_hi) {
  g_sign_output.clear();
  g_sign_tsreq.clear();
  g_keep.prepared.clear();
  if (!g_keep.active) {
    g_last_error = "The document was closed";
    return 0;
  }
  if (timestamp) g_keep.stamped.clear();
  const auto [source, source_size] = keep_source();
  std::unique_ptr<npdf_writer, void (*)(npdf_writer*)> writer(npdf_writer_create(),
                                                             npdf_writer_destroy);
  if (!writer ||
      !npdf_writer_load_existing_password(writer.get(), source, source_size,
                                          password ? password : "")) {
    g_last_error = "This PDF cannot be added to; it may be damaged";
    return 0;
  }
  size_t added = 0;
  if (g_keep.data.size &&
      !npdf_writer_add_validation_data(writer.get(), g_keep.data.data, g_keep.data.size, &added)) {
    g_last_error = "Could not store the revocation data";
    return 0;
  }
  if (!timestamp && !added) return 2;
  uint8_t* out = nullptr;
  size_t size = 0;
  const int ok = timestamp ? npdf_writer_prepare_timestamp(writer.get(), 32768, &out, &size,
                                                           g_keep.byte_range)
                           : npdf_writer_write_incremental(writer.get(), &out, &size);
  std::vector<uint8_t> pdf;
  if (ok && out) pdf.assign(out, out + size);
  std::free(out);
  if (pdf.empty()) {
    g_last_error = "Could not write the PDF";
    return 0;
  }
  if (!timestamp) {
    g_sign_output = std::move(pdf);
    return 1;
  }
  g_keep.nonce = static_cast<uint64_t>(nonce_hi) << 32 | nonce_lo;
  g_sign_tsreq.resize(128);
  g_sign_tsreq.resize(npdf_timestamp_request(pdf.data(), pdf.size(), g_keep.byte_range,
                                             g_keep.nonce, g_sign_tsreq.data(), 128));
  if (g_sign_tsreq.empty()) {
    g_last_error = "Could not make the timestamp request";
    return 0;
  }
  g_keep.prepared = std::move(pdf);
  return 1;
}

// Put the answer of the timestamp authority into the PDF. After a failure, another answer
// to the same request can be tried.
EMSCRIPTEN_KEEPALIVE
int nanopdf_keep_finish(const uint8_t* response, size_t size) {
  g_sign_output.clear();
  if (!g_keep.active || g_keep.prepared.empty() || !response) {
    g_last_error = "There is no timestamp request to answer";
    return 0;
  }
  const npdf_timestamp_status status =
      npdf_timestamp_embed(g_keep.prepared.data(), g_keep.prepared.size(), g_keep.byte_range,
                           response, size, g_keep.nonce);
  if (status != NPDF_TIMESTAMP_OK) {
    g_last_error = timestamp_error(status);
    return 0;
  }
  g_sign_output = g_keep.prepared;
  g_keep.stamped = std::move(g_keep.prepared);
  g_keep.prepared.clear();
  std::copy(g_keep.byte_range, g_keep.byte_range + 4, g_keep.stamp.byte_range);
  return 1;
}

// Get document revision history and DocMDP analysis as JSON.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_revision_history() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  load_signature_fields();  // whose names it takes
  nanopdf::RevisionHistory history = nanopdf::detect_revision_history(*g_pdf);

  auto append_object_array = [](std::string& json,
                                const char* name,
                                const std::vector<uint32_t>& objects) {
    json += ",\"" + std::string(name) + "\":[";
    for (size_t i = 0; i < objects.size(); ++i) {
      if (i > 0) json += ",";
      json += std::to_string(objects[i]);
    }
    json += "]";
  };

  std::string json = "{";
  json += "\"count\":" + std::to_string(history.revisions.size());
  if (!history.current_md5.empty())
    json += ",\"currentMd5\":\"" + json_escape(history.current_md5) + "\"";
  if (!history.current_sha256.empty())
    json += ",\"currentSha256\":\"" + json_escape(history.current_sha256) + "\"";

  json += ",\"revisions\":[";
  for (size_t i = 0; i < history.revisions.size(); ++i) {
    const auto& rev = history.revisions[i];
    if (i > 0) json += ",";
    json += "{";
    json += "\"revision\":" + std::to_string(rev.revision_number);
    json += ",\"startOffset\":" + std::to_string(rev.start_offset);
    json += ",\"endOffset\":" + std::to_string(rev.end_offset);
    json += ",\"sizeBytes\":" + std::to_string(rev.size_bytes);
    json += ",\"xrefOffset\":" + std::to_string(rev.xref_offset);
    json += ",\"prevXrefOffset\":" + std::to_string(rev.prev_xref_offset);
    if (!rev.md5_hash.empty())
      json += ",\"md5\":\"" + json_escape(rev.md5_hash) + "\"";
    if (!rev.sha256_hash.empty())
      json += ",\"sha256\":\"" + json_escape(rev.sha256_hash) + "\"";
    append_object_array(json, "addedObjects", rev.added_objects);
    append_object_array(json, "modifiedObjects", rev.modified_objects);
    append_object_array(json, "deletedObjects", rev.deleted_objects);
    if (!rev.associated_signature.empty())
      json += ",\"associatedSignature\":\"" + json_escape(rev.associated_signature) + "\"";
    if (!rev.signer_name.empty())
      json += ",\"signerName\":\"" + json_escape(rev.signer_name) + "\"";
    if (!rev.signing_time.empty())
      json += ",\"signingTime\":\"" + json_escape(rev.signing_time) + "\"";
    json += ",\"modifiedAfterSignature\":" + std::string(rev.modified_after_signature ? "true" : "false");
    json += ",\"hasDocMDP\":" + std::string(rev.has_docmdp ? "true" : "false");
    if (rev.has_docmdp) {
      json += ",\"mdpPermissions\":" + std::to_string(rev.mdp_permissions);
      json += ",\"docMDPAllowed\":" + std::string(rev.docmdp_allowed ? "true" : "false");
      json += ",\"docMDPStatus\":\"" + json_escape(rev.docmdp_status) + "\"";
      json += ",\"docMDPViolations\":[";
      for (size_t j = 0; j < rev.docmdp_violations.size(); ++j) {
        if (j > 0) json += ",";
        json += "\"" + json_escape(rev.docmdp_violations[j]) + "\"";
      }
      json += "]";
    }
    json += "}";
  }
  json += "]}";

  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// ============================================================
// Markdown Conversion API
// ============================================================

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_page_to_markdown(int page_index) {
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    g_text_buffer = "";
    return g_text_buffer.c_str();
  }

  auto text_page = shown_text(page_index);

  if (!text_page) {
    g_text_buffer = "";
    return g_text_buffer.c_str();
  }

  g_text_buffer = text_page->to_markdown();
  return g_text_buffer.c_str();
}

// Detect tables on @page_index and serialize them in @format
// (0=CSV, 1=HTML, 2=JSON, 3=Markdown). Multiple tables are concatenated (CSV/MD
// separated by a blank line; JSON as an array). Returns "" if the page has no
// detectable table.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_tables(int page_index, int format) {
  g_text_buffer.clear();
  if (!g_pdf || page_index < 0 ||
      page_index >= static_cast<int>(g_pdf->catalog.pages.size())) {
    return g_text_buffer.c_str();
  }
  auto text_page = shown_text(page_index);
  if (!text_page) return g_text_buffer.c_str();

  auto tables = nanopdf::extract_tables(*text_page);
  if (tables.empty()) return g_text_buffer.c_str();

  std::string out;
  if (format == 2) {  // JSON array
    out = "[";
    for (size_t i = 0; i < tables.size(); ++i) {
      if (i) out += ",";
      out += tables[i].to_json();
    }
    out += "]";
  } else {
    for (size_t i = 0; i < tables.size(); ++i) {
      if (i) out += "\n\n";
      switch (format) {
        case 1: out += tables[i].to_html(); break;
        case 3: out += tables[i].to_markdown(); break;
        default: out += tables[i].to_csv(); break;  // 0 = CSV
      }
    }
  }
  g_text_buffer = std::move(out);
  return g_text_buffer.c_str();
}

// ============================================================
// Attachments (embedded files)
// ============================================================

static std::vector<uint8_t> g_attachment_buffer;

EMSCRIPTEN_KEEPALIVE
int nanopdf_attachments_count() {
  if (!g_pdf) return 0;
  nanopdf::AttachmentExtractor ex(*g_pdf);
  return ex.get_count();
}

// JSON: {"attachments":[{index,name,description,mimeType,size,creationDate,
//        modDate,relationship}],"count":N}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_attachments_list() {
  if (!g_pdf) {
    g_text_buffer = "{\"attachments\":[],\"count\":0}";
    return g_text_buffer.c_str();
  }
  nanopdf::AttachmentExtractor ex(*g_pdf);
  int n = ex.get_count();
  std::string json = "{\"attachments\":[";
  for (int i = 0; i < n; ++i) {
    nanopdf::FileAttachment a = ex.get_attachment(i);
    if (i) json += ",";
    json += "{\"index\":" + std::to_string(i);
    json += ",\"name\":\"" + json_escape(a.name) + "\"";
    json += ",\"description\":\"" + json_escape(a.description) + "\"";
    json += ",\"mimeType\":\"" + json_escape(a.mime_type) + "\"";
    json += ",\"size\":" + std::to_string(a.success ? a.data.size() : a.size);
    json += ",\"creationDate\":\"" + json_escape(a.creation_date) + "\"";
    json += ",\"modDate\":\"" + json_escape(a.modification_date) + "\"";
    json += ",\"relationship\":\"" + json_escape(a.relationship) + "\"}";
  }
  json += "],\"count\":" + std::to_string(n) + "}";
  g_text_buffer = json;
  return g_text_buffer.c_str();
}

// Extract one attachment's bytes into a buffer retrievable via the getters.
EMSCRIPTEN_KEEPALIVE
int nanopdf_attachment_extract(int index) {
  g_attachment_buffer.clear();
  if (!g_pdf) {
    g_last_error = "No PDF loaded";
    return 0;
  }
  nanopdf::AttachmentExtractor ex(*g_pdf);
  nanopdf::FileAttachment a = ex.get_attachment(index);
  if (!a.success) {
    g_last_error = a.error.empty() ? "Failed to extract attachment" : a.error;
    return 0;
  }
  g_attachment_buffer = std::move(a.data);
  return 1;
}

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_attachment_get_buffer() {
  return g_attachment_buffer.empty() ? nullptr : g_attachment_buffer.data();
}

EMSCRIPTEN_KEEPALIVE
size_t nanopdf_attachment_get_size() {
  return g_attachment_buffer.size();
}

// ============================================================
// Memory Management
// ============================================================

EMSCRIPTEN_KEEPALIVE
uint8_t* nanopdf_malloc(size_t size) {
  return static_cast<uint8_t*>(malloc(size));
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_free(void* ptr) {
  free(ptr);
}

}  // extern "C"

#endif  // __EMSCRIPTEN__
