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
#include "npdf-rag.h"
#include "internal/npdf-attachments.h"
#include "internal/npdf-changes.h"
#include "ncrypto/nc_hash.h"
#include <unistd.h>
#include <ctime>

#ifdef NANOPDF_EMBED_FONTS
#include "embedded-fonts.hh"
#endif

// ============================================================
// Global state for PDF reading
// ============================================================
static npdf_document* g_pdf = nullptr;
// Fonts for text whose font is not embedded, by npdf_fallback_face.
static std::vector<uint8_t> g_fallback_fonts[NPDF_FACE_COUNT];
static uint8_t* g_pdf_data = nullptr;
static size_t g_pdf_size = 0;
// The bytes that signatures are for, if g_pdf_data is a decrypted copy.
static uint8_t* g_signed_data = nullptr;
static size_t g_signed_size = 0;
static std::string g_last_error;

// A signature field of the viewed document.
struct SignatureField {
  std::string name;
  bool present = false;  // it is signed
  std::vector<uint64_t> byte_range;
  size_t contents_size = 0;
  std::string reason, location, date, contact, signer;
  std::string filter, subfilter, transform_method;
  int certification = 0;  // npdf_certification, if this signature certifies
  std::vector<std::string> locked_fields;
  std::vector<double> rect;
  std::unique_ptr<npdf_signature_check> check;  // null until needed
};
static std::vector<SignatureField> g_signatures;
static bool g_signatures_loaded = false;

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
// Rendering buffer
static std::vector<uint8_t> g_render_buffer;
static uint32_t g_render_width = 0;
static uint32_t g_render_height = 0;
static constexpr size_t kMaxRetainedRenderBufferBytes =
    8ull * 1024ull * 1024ull;
// Text buffer
static std::string g_text_buffer;

static void clear_render_buffer_storage() {
  std::vector<uint8_t>().swap(g_render_buffer);
  g_render_width = 0;
  g_render_height = 0;
}

static void release_render_buffer_storage() {
  if (g_render_buffer.capacity() <= kMaxRetainedRenderBufferBytes) {
    g_render_buffer.clear();
  } else {
    std::vector<uint8_t>().swap(g_render_buffer);
  }
  g_render_width = 0;
  g_render_height = 0;
}

// The text of pages, as the viewer reads the same ones again and again.
static std::map<int, npdf_text_page> g_text_pages;
static void drop_text_pages() {
  for (auto& entry : g_text_pages) npdf_text_page_destroy(&entry.second);
  g_text_pages.clear();
}

// Release only the document currently used by the viewer.  Unlike
// nanopdf_shutdown(), this leaves the fonts and separately loaded documents
// intact so the browser can recover from a failed replacement open.
static void close_revisions();
static void close_viewing_document() {
  close_revisions();
  close_keep_session();
  drop_text_pages();
  clear_render_buffer_storage();
  g_signatures.clear();
  g_signatures_loaded = false;
  if (g_pdf) npdf_document_close(g_pdf);
  g_pdf = nullptr;
  free(g_pdf_data);
  g_pdf_data = nullptr;
  g_pdf_size = 0;
  free(g_signed_data);
  g_signed_data = nullptr;
  g_signed_size = 0;
}

// Documents opened beside the viewed one.
struct DocumentInfo {
  std::vector<uint8_t> data;
  npdf_document* doc = nullptr;
};
static std::map<int, DocumentInfo> g_documents;
static int g_next_doc_id = 0;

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

static ShownPage shown_page(npdf_document* doc, int page_index) {
  ShownPage shown;
  npdf_page_view view = {};
  if (doc && page_index >= 0 &&
      npdf_document_page_view(doc, static_cast<uint32_t>(page_index), &view)) {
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
  }
  return shown;
}

// A page of the viewed document, which must have it.
static ShownPage viewed_page(int page_index) {
  return shown_page(g_pdf, page_index);
}

// Open a document; null if that fails or it needs another password. The bytes must outlive it.
static npdf_document* open_document(const uint8_t* data, size_t size, const char* password = "") {
  npdf_document_out opened = {};
  const int ok = npdf_document_open_password(data, size, password, &opened);
  if (opened.doc && (!ok || npdf_document_is_encrypted(opened.doc))) {
    npdf_document_close(opened.doc);
    opened.doc = nullptr;
  }
  return opened.doc;
}

static int page_count() { return g_pdf ? static_cast<int>(npdf_document_page_count(g_pdf)) : 0; }
static bool has_page(int index) { return index >= 0 && index < page_count(); }

// ============================================================
// Text as it is shown
// ============================================================

struct TextQuad {
  double x = 0, y = 0, width = 0, height = 0;
  double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x3 = 0, y3 = 0, x4 = 0, y4 = 0;
};

struct TextSelectionSegment {
  size_t start = 0, length = 0;
  std::string text;
  int line_index = 0;
  bool vertical = false;
  TextQuad quad;
};

struct TextSelectionResult {
  uint32_t page_number = 0;
  size_t start = 0, length = 0;
  std::string text;
  TextQuad bounds;
  std::vector<TextSelectionSegment> segments;
};

struct TextSearchResult {
  uint32_t page_number = 0;
  size_t char_index = 0, length = 0;
  double x = 0, y = 0, width = 0, height = 0;
  bool vertical = false;
  std::string context;
  std::vector<TextQuad> quads;
};

// The characters of a page, null if it cannot be read. Positions in the text ("start",
// "length", "charIndex") count these characters. Valid until the next call.
static const npdf_text_page* page_text(int page_index) {
  const auto known = g_text_pages.find(page_index);
  if (known != g_text_pages.end()) return &known->second;
  if (!has_page(page_index)) return nullptr;
  npdf_text_page page = {};
  if (!npdf_document_text_page(g_pdf, static_cast<uint32_t>(page_index), &page)) {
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
static TextQuad text_quad(const npdf_text_page& page, const Number* q) {
  TextQuad quad;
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

static void extend_bounds(TextQuad* bounds, bool first, const TextQuad& quad) {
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

// Add the characters `first` to `last` to a selection, one segment for each line.
static void select_chars(const npdf_text_page& page, size_t first, size_t last,
                         TextSelectionResult* selection) {
  while (first <= last && first < page.count) {
    double q[8];
    int visible = 0;
    const size_t n = npdf_text_page_segment(&page, first, last, q, &visible);
    if (!n) break;
    if (visible) {
      TextSelectionSegment segment;
      segment.quad = text_quad(page, q);
      segment.start = first;
      segment.length = n - (page.chars[first + n - 1].unicode == '\n' ? 1 : 0);
      segment.text = copy_text(page, first, first + segment.length - 1);
      segment.line_index = static_cast<int>(page.chars[first].line);
      segment.vertical = page.chars[first].vertical;
      extend_bounds(&selection->bounds, selection->segments.empty(), segment.quad);
      selection->segments.push_back(segment);
    }
    first += n;
  }
}

static TextSelectionResult select_range(const npdf_text_page& page, size_t start,
                                                 size_t length) {
  TextSelectionResult selection;
  selection.start = start;
  if (start >= page.count || !length) return selection;
  selection.length = std::min(length, page.count - start);
  const size_t last = start + selection.length - 1;
  selection.text = copy_text(page, start, last);
  select_chars(page, start, last, &selection);
  return selection;
}

static bool in_rect(const TextQuad& q, double x1, double y1, double x2, double y2) {
  return q.x < x2 && q.x + q.width > x1 && q.y < y2 && q.y + q.height > y1;
}

static TextSelectionResult select_rect(const npdf_text_page& page, double x1, double y1,
                                                double x2, double y2) {
  if (x1 > x2) std::swap(x1, x2);
  if (y1 > y2) std::swap(y1, y2);
  const auto inside = [&](size_t i) {
    return page.chars[i].unicode != '\n' &&
           in_rect(text_quad(page, page.chars[i].quad), x1, y1, x2, y2);
  };
  TextSelectionResult selection;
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

// The name of a font, by its object number.
static std::string font_name(uint32_t id) {
  std::string name = "Unknown";
  npdf_value ref, font;
  npdf_value_init(&ref);
  npdf_value_init(&font);
  ref.kind = NPDF_VALUE_REFERENCE;
  ref.ref.object_number = id;
  if (id && npdf_resolve_copy(g_pdf, &ref, &font)) {
    const npdf_value* base = npdf_value_dict_get_const(&font, "BaseFont");
    if (base && base->kind == NPDF_VALUE_NAME && base->name) name = base->name;
  }
  npdf_value_destroy(&font);
  if (name.size() > 7 && name[6] == '+') name.erase(0, 7);  // the mark of a subset
  return name;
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

static std::vector<TextSearchResult> search_shown(int page_index,
                                                           const std::string& query,
                                                           bool case_sensitive,
                                                           size_t most = SIZE_MAX) {
  std::vector<TextSearchResult> results;
  const npdf_text_page* page = page_text(page_index);
  size_t from = 0, first = 0, last = 0;
  while (page && results.size() < most &&
         npdf_text_page_find(page, query.c_str(), case_sensitive, from, &first, &last)) {
    from = last + 1;
    TextSelectionResult found;
    select_chars(*page, first, last, &found);
    if (found.segments.empty()) continue;
    TextSearchResult result;
    result.char_index = first;
    result.length = last + 1 - first;
    result.x = found.bounds.x;
    result.y = found.bounds.y;
    result.width = found.bounds.width;
    result.height = found.bounds.height;
    for (const auto& segment : found.segments) result.quads.push_back(segment.quad);
    result.vertical = found.segments[0].vertical;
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
void nanopdf_close_pdf() {
  close_viewing_document();
  g_last_error.clear();
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_shutdown() {
  close_viewing_document();

  for (auto& entry : g_documents) npdf_document_close(entry.second.doc);
  g_documents.clear();
  g_next_doc_id = 0;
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

// Use a TrueType or OpenType font for text whose font is not in the PDF, in this and
// later documents. `face` is an npdf_fallback_face.
EMSCRIPTEN_KEEPALIVE
int nanopdf_set_fallback_font(int face, const uint8_t* data, size_t size) {
  if (face < 0 || face >= NPDF_FACE_COUNT || !data || size == 0) return 0;
  if (g_pdf && !npdf_fallback_font_set(g_pdf, face, data, size)) return 0;
  g_fallback_fonts[face].assign(data, data + size);
  return 1;
}

// The faces that the pages rendered since the last call lacked for visible text, a bit
// (1 << face) each. Fonts that are built into this module are never among them.
EMSCRIPTEN_KEEPALIVE
unsigned int nanopdf_take_missing_fonts() {
  return g_pdf ? npdf_fallback_font_take_missing(g_pdf) : 0;
}

// Open the document to view, in place of the one before. Takes over `data`, which is from
// nanopdf_malloc, whether it succeeds or not. Returns the number of pages, 0 on failure.
EMSCRIPTEN_KEEPALIVE
int nanopdf_load_pdf_owned(uint8_t* data, size_t size) {
  close_viewing_document();  // first, to keep the peak of memory low
  if (!data || size == 0) {
    free(data);
    g_last_error = "Invalid input data";
    return 0;
  }
  g_pdf_data = data;
  g_pdf_size = size;
  npdf_document_out opened = {};
  const int ok = npdf_document_open(data, size, &opened);
  g_pdf = opened.doc;
  if (!ok || !g_pdf || npdf_document_is_encrypted(g_pdf) || page_count() == 0) {
    g_last_error = g_pdf && npdf_document_is_encrypted(g_pdf) ? "The PDF needs a password"
                                                              : "Failed to parse PDF";
    close_viewing_document();
    return 0;
  }
  set_fallback_fonts(g_pdf);
  g_last_error.clear();
  return page_count();
}

// The same with a copy of the data.
EMSCRIPTEN_KEEPALIVE
int nanopdf_load_pdf(const uint8_t* data, size_t size) {
  uint8_t* copy = data && size ? static_cast<uint8_t*>(malloc(size)) : nullptr;
  if (copy) memcpy(copy, data, size);
  return nanopdf_load_pdf_owned(copy, size);
}

// Layers, as in npdf/wasm/npdf-wasm-api.c. Pages and their text follow the switches.
EMSCRIPTEN_KEEPALIVE
int nanopdf_get_layer_count() {
  return g_pdf ? static_cast<int>(npdf_document_layer_count(g_pdf)) : 0;
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_layer_name(int index) {
  static std::string name;
  name.clear();
  if (g_pdf && index >= 0) {
    char* text = npdf_document_layer_name(g_pdf, static_cast<uint32_t>(index));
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
  if (!g_pdf || index < 0 ||
      !npdf_document_layer_info(g_pdf, static_cast<uint32_t>(index), &info)) return -1;
  return info.depth * 16 + (info.visible ? 1 : 0) + (info.heading ? 2 : 0) +
         (info.locked ? 4 : 0) + (info.listed ? 0 : 8);
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_set_layer_visible(int index, int visible) {
  drop_text_pages();  // text of hidden layers is not found
  return g_pdf && index >= 0 &&
         npdf_document_set_layer_visible(g_pdf, static_cast<uint32_t>(index), visible);
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_page_count() {
  return page_count();
}

EMSCRIPTEN_KEEPALIVE
float nanopdf_get_page_width(int page_index) {
  if (!has_page(page_index)) {
    return 0.0f;
  }

  return static_cast<float>(viewed_page(page_index).width);
}

EMSCRIPTEN_KEEPALIVE
float nanopdf_get_page_height(int page_index) {
  if (!has_page(page_index)) {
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

static bool render_page(npdf_document* doc, int page_index, int width, float dpi) {
  release_render_buffer_storage();
  if (!doc || page_index < 0 || width <= 0) {
    g_last_error = "Invalid page render request";
    return false;
  }

  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, static_cast<uint32_t>(page_index),
                              &page)) {
    npdf_value_destroy(&page);
    g_last_error = "Page lookup failed";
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
    g_last_error = "Invalid render dimensions";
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
    g_last_error = "Page rendering failed";
    return false;
  }
  g_render_buffer.resize(output_size);
  g_render_width = output_width;
  g_render_height = output_height;
  g_last_error.clear();
  return true;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_render_page(int page_index, int width, int height, float dpi) {
  if (!has_page(page_index)) {
    g_last_error = "Invalid page index or no PDF loaded";
    return 0;
  }

  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }

  return render_page(g_pdf, page_index, width, dpi) ? 1 : 0;
}

// The document as it was when the file had `byte_len` bytes (see nanopdf_get_revision_history).
// Kept, as the viewer compares all pages of two versions.
struct Revision {
  uint32_t size = 0;
  npdf_document* doc = nullptr;
};
static Revision g_revisions[2];

static void close_revisions() {
  for (Revision& r : g_revisions) {
    if (r.doc) npdf_document_close(r.doc);
    r = Revision();
  }
}

static npdf_document* open_revision(uint32_t byte_len) {
  if (!g_pdf || byte_len == 0 || byte_len > g_pdf_size) return nullptr;
  if (g_revisions[1].doc && g_revisions[1].size == byte_len)
    std::swap(g_revisions[0], g_revisions[1]);
  if (g_revisions[0].doc && g_revisions[0].size == byte_len) return g_revisions[0].doc;
  npdf_document* doc = open_document(g_pdf_data, byte_len);
  if (!doc) return nullptr;
  if (g_revisions[1].doc) npdf_document_close(g_revisions[1].doc);
  g_revisions[1] = g_revisions[0];
  g_revisions[0].size = byte_len;
  g_revisions[0].doc = doc;
  return doc;
}

// Draw a page of an earlier version, into the same buffer as nanopdf_render_page.
EMSCRIPTEN_KEEPALIVE
int nanopdf_render_revision_page(unsigned int byte_len, int page_index, int width, int height,
                                 float dpi) {
  npdf_document* doc = open_revision(byte_len);
  if (!doc || page_index < 0 ||
      static_cast<uint32_t>(page_index) >= npdf_document_page_count(doc)) {
    g_last_error = "Page not present in this revision";
    return 0;
  }
  if (width <= 0 || height <= 0) {
    g_last_error = "Invalid dimensions";
    return 0;
  }
  set_fallback_fonts(doc);
  const bool ok = render_page(doc, page_index, width, dpi);
  npdf_fallback_font_note_missing(g_pdf, npdf_fallback_font_take_missing(doc));
  return ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_revision_page_count(unsigned int byte_len) {
  npdf_document* doc = open_revision(byte_len);
  return doc ? static_cast<int>(npdf_document_page_count(doc)) : 0;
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

static const char* extract_text(npdf_document* doc, int page_index) {
  g_text_buffer.clear();
  char* text = nullptr;
  size_t size = 0;
  if (doc && page_index >= 0 &&
      npdf_document_extract_page_text(doc, static_cast<uint32_t>(page_index), &text, &size) && text)
    g_text_buffer.assign(text, size);
  std::free(text);
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_text(int page_index) { return extract_text(g_pdf, page_index); }

// The text of a page of an earlier version; "" if it had no such page.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_revision_text(unsigned int byte_len, int page_index) {
  return extract_text(open_revision(byte_len), page_index);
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

static std::string quad_to_json(const TextQuad& q) {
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

static std::string search_result_to_json(const TextSearchResult& match) {
  std::string json = "{";
  json += "\"page\":" + std::to_string(match.page_number);
  json += ",\"start\":" + std::to_string(match.char_index);
  json += ",\"end\":" + std::to_string(match.char_index + match.length);
  json += ",\"x\":" + std::to_string(match.x);
  json += ",\"y\":" + std::to_string(match.y);
  json += ",\"width\":" + std::to_string(match.width);
  json += ",\"height\":" + std::to_string(match.height);
  json += ",\"writingMode\":\"" + std::string(match.vertical ? "vertical" : "horizontal") + "\"";
  json += ",\"context\":\"" + json_escape(match.context) + "\"";
  json += ",\"quads\":[";
  for (size_t i = 0; i < match.quads.size(); ++i) {
    if (i > 0) json += ",";
    json += quad_to_json(match.quads[i]);
  }
  json += "]}";
  return json;
}

static std::string selection_to_json(const TextSelectionResult& selection) {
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
    json += ",\"writingMode\":\"" + std::string(segment.vertical ? "vertical" : "horizontal") + "\"";
    json += ",\"quad\":" + quad_to_json(segment.quad);
    json += "}";
  }
  json += "]}";
  return json;
}

// The text of a page with its place, as JSON:
// {"pageWidth","pageHeight","chars":[{"c","u","x","y","w","h","fs","fn","rot","writingMode",
//  "quad","charIndex","li"}],"lines":[{"text","x","y","w","h","writingMode"}],"words":[the same
//  with "lineIndex"]}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_text_layout(int page_index) {
  const npdf_text_page* page = has_page(page_index) ? page_text(page_index) : nullptr;
  if (!page) {
    g_text_buffer = "{\"error\":\"Failed to extract text layout\"}";
    return g_text_buffer.c_str();
  }
  std::map<uint32_t, std::string> fonts;
  std::string chars, lines, words;
  const auto mode = [&](size_t i) {
    return std::string(page->chars[i].vertical ? "vertical" : "horizontal");
  };
  const auto place = [](const TextQuad& q) {
    return "\"x\":" + std::to_string(q.x) + ",\"y\":" + std::to_string(q.y) +
           ",\"w\":" + std::to_string(q.width) + ",\"h\":" + std::to_string(q.height);
  };
  // The angle that a text runs in, counterclockwise from the right.
  const auto turn = [](const TextQuad& q) {
    const double angle = std::atan2(q.y2 - q.y1, q.x2 - q.x1) * 180 / 3.14159265358979;
    return std::to_string(std::round(angle * 10) / 10 + 0.0);
  };
  const auto piece = [&](std::string& list, size_t first, size_t last) {
    double q[8];
    int visible = 0;
    if (!npdf_text_page_segment(page, first, last, q, &visible) || !visible) return;
    const TextQuad quad = text_quad(*page, q);
    list += (list.empty() ? "{\"text\":\"" : ",{\"text\":\"") +
            json_escape(copy_text(*page, first, last)) + "\"," + place(quad) +
            ",\"rotation\":" + turn(quad) +
            ",\"lineIndex\":" + std::to_string(page->chars[first].line) +
            ",\"writingMode\":\"" + mode(first) + "\"}";
  };
  size_t line = 0, word = 0;  // where they begin
  for (size_t i = 0; i <= page->count; ++i) {
    const uint32_t c = i < page->count ? page->chars[i].unicode : '\n';
    if (c == '\n' || c == ' ') {
      if (word < i) piece(words, word, i - 1);
      word = i + 1;
    }
    if (c == '\n') {
      if (line < i) piece(lines, line, i - 1);
      line = i + 1;
      continue;
    }
    const npdf_text_char& ch = page->chars[i];
    const TextQuad quad = text_quad(*page, ch.quad);
    if (!fonts.count(ch.font_id)) fonts[ch.font_id] = json_escape(font_name(ch.font_id));
    chars += (chars.empty() ? "{\"c\":\"" : ",{\"c\":\"") + json_escape(unicode_to_utf8(c)) +
             "\",\"u\":" + std::to_string(c) + "," + place(quad) +
             ",\"fs\":" + std::to_string(ch.size) + ",\"fn\":\"" + fonts[ch.font_id] +
             "\",\"rot\":" + turn(quad) +
             ",\"writingMode\":\"" + mode(i) + "\",\"quad\":" + quad_to_json(quad) +
             ",\"charIndex\":" + std::to_string(i) + ",\"li\":" + std::to_string(ch.line) + "}";
  }
  g_text_buffer = "{\"pageWidth\":" + std::to_string(page->width) +
                  ",\"pageHeight\":" + std::to_string(page->height) + ",\"chars\":[" + chars +
                  "],\"lines\":[" + lines + "],\"words\":[" + words + "]}";
  return g_text_buffer.c_str();
}

// Search text on selected pages, a list like "0,1,2", or on "all".
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_search_text(const char* search_term, const char* page_indices,
                                int case_sensitive, int max_results) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  if (!search_term || strlen(search_term) == 0) {
    g_text_buffer = "{\"error\":\"Empty search term\"}";
    return g_text_buffer.c_str();
  }

  std::vector<int> pages;
  if (!page_indices || strcmp(page_indices, "all") == 0) {
    for (int i = 0; i < page_count(); ++i) pages.push_back(i);
  } else {
    for (const char* at = page_indices; *at;) {
      char* end = nullptr;
      const long index = std::strtol(at, &end, 10);
      if (end == at) break;
      if (index >= 0 && index < page_count()) pages.push_back(static_cast<int>(index));
      at = *end ? end + 1 : end;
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
  if (!has_page(page_index) ||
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
  if (!has_page(page_index)) {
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
  if (!has_page(page_index)) {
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

// Open a document beside the viewed one. Returns its number, or -1.
EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_load(const uint8_t* data, size_t size) {
  DocumentInfo info;
  if (data) info.data.assign(data, data + size);
  info.doc = size && data ? open_document(info.data.data(), size) : nullptr;
  if (!info.doc || npdf_document_page_count(info.doc) == 0) {
    if (info.doc) npdf_document_close(info.doc);
    g_last_error = "Failed to parse PDF";
    return -1;
  }
  g_documents[g_next_doc_id] = std::move(info);  // the bytes stay where they are
  return g_next_doc_id++;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_get_page_count(int doc_id) {
  const auto it = g_documents.find(doc_id);
  return it == g_documents.end() ? 0 : static_cast<int>(npdf_document_page_count(it->second.doc));
}

EMSCRIPTEN_KEEPALIVE
void nanopdf_doc_close(int doc_id) {
  const auto it = g_documents.find(doc_id);
  if (it == g_documents.end()) return;
  npdf_document_close(it->second.doc);
  g_documents.erase(it);
}

// Draw a page of such a document, with the layers that the viewed document shows.
EMSCRIPTEN_KEEPALIVE
int nanopdf_doc_render_page(int doc_id, int page_index, int width, int height, float dpi) {
  const auto it = g_documents.find(doc_id);
  if (it == g_documents.end() || page_index < 0 || width <= 0 || height <= 0 ||
      static_cast<uint32_t>(page_index) >= npdf_document_page_count(it->second.doc)) {
    g_last_error = "Invalid page or dimensions";
    return 0;
  }
  npdf_document* doc = it->second.doc;
  set_fallback_fonts(doc);
  const uint32_t layers = g_pdf ? npdf_document_layer_count(g_pdf) : 0;
  if (layers == npdf_document_layer_count(doc)) {
    for (int visible = 0; visible < 2; ++visible)  // showing one can hide others
      for (uint32_t i = 0; i < layers; ++i) {
        npdf_layer_info layer = {};
        if (npdf_document_layer_info(g_pdf, i, &layer) && !layer.heading &&
            layer.visible == visible)
          npdf_document_set_layer_visible(doc, i, visible);
      }
  }
  const bool ok = render_page(doc, page_index, width, dpi);
  if (g_pdf)  // for nanopdf_take_missing_fonts
    npdf_fallback_font_note_missing(g_pdf, npdf_fallback_font_take_missing(doc));
  return ok ? 1 : 0;
}

// ============================================================
// Changed copies of a PDF: with or without passwords, and smaller
// ============================================================

static std::vector<uint8_t> g_output_buffer;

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
  npdf_document* model = open_document(like, like_size, password);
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

// Encrypt a PDF with new passwords (UTF-8), in place of any it has: AES-256. What opens it
// with the user's password may print it, but not copy or change it. Without an owner's
// password, the user's is that too. The result is in the export buffer.
EMSCRIPTEN_KEEPALIVE
int nanopdf_lock_new(const uint8_t* data, size_t size, const char* user, const char* owner) {
  g_output_buffer.clear();
  if (!data || !size || !user || (!user[0] && (!owner || !owner[0]))) {
    g_last_error = "A password is required";
    return 0;
  }
  npdf_new_passwords passwords = {};
  passwords.user_password = user;
  passwords.owner_password = owner && owner[0] ? owner : user;
  // Printing (bits 3 and 12); all reserved bits are 1.
  passwords.permissions = 0xFFFFF0C0u | 1u << 2 | 1u << 11;
  if (getentropy(passwords.random, sizeof(passwords.random)) != 0) {
    g_last_error = "No random numbers for the encryption";
    return 0;
  }
  npdf_shrink_options options = {};
  options.keep_streams = 1;
  options.keep_fonts = 1;
  options.allow_signed = 1;  // the caller knows
  options.new_passwords = &passwords;
  npdf_shrink_report report = {};
  uint8_t* locked = nullptr;
  size_t locked_size = 0;
  const int ok = npdf_shrink(data, size, &options, &locked, &locked_size, &report) && locked;
  if (ok) g_output_buffer.assign(locked, locked + locked_size);
  else g_last_error = report.error ? report.error : "out of memory";
  free(locked);
  return ok ? 1 : 0;
}

// Make a PDF smaller, with images of at most `max_image_dpi`. With `target_bytes`, try smaller
// and smaller images until that is met. The result, in the export buffer, is never larger
// than the PDF was.
EMSCRIPTEN_KEEPALIVE
int nanopdf_diet_bytes_target(const uint8_t* data, size_t size, int max_image_dpi,
                              int jpeg_quality, size_t target_bytes) {
  g_output_buffer.clear();
  if (!data || !size) {
    g_last_error = "No PDF input";
    return 0;
  }
  const int dpi = std::clamp(max_image_dpi, 50, 600);
  const int quality = std::clamp(jpeg_quality, 25, 100);
  std::vector<uint8_t> best(data, data + size);
  for (int attempt = 0; attempt < (target_bytes ? 6 : 1); ++attempt) {
    if (target_bytes && best.size() <= target_bytes) break;
    npdf_shrink_options options = {};
    options.image_dpi = std::max(50, dpi * (100 - attempt * 15) / 100);
    options.jpeg_quality = std::max(25, quality - attempt * 12);
    options.allow_signed = 1;
    npdf_shrink_report report = {};
    uint8_t* out = nullptr;
    size_t out_size = 0;
    if (!npdf_shrink(data, size, &options, &out, &out_size, &report) || !out) {
      g_last_error = report.error ? report.error : "out of memory";
      free(out);
      return 0;
    }
    if (out_size < best.size()) best.assign(out, out + out_size);
    free(out);
  }
  g_output_buffer = std::move(best);
  return 1;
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

// The outline, depth first.
static std::vector<Bookmark> bookmarks() {
  std::vector<Bookmark> all;
  if (!g_pdf) return all;
  const uint32_t count = npdf_document_outline_count(g_pdf);
  all.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    npdf_outline_item item = {};
    if (npdf_document_get_outline(g_pdf, i, &item)) {
      Bookmark mark;
      if (item.title) {
        char* title = npdf_pdf_string(reinterpret_cast<const uint8_t*>(item.title), item.title_len);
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
  return g_pdf ? static_cast<int>(npdf_document_outline_count(g_pdf)) : 0;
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

// Field flags (/Ff), ISO 32000-1 tables 221, 226 and 228.
enum FieldFlag : uint32_t {
  kReadOnly = 1u << 0,
  kRequired = 1u << 1,
  kMultiline = 1u << 12,
  kPassword = 1u << 13,
  kNoToggleToOff = 1u << 14,
  kRadio = 1u << 15,
  kPushbutton = 1u << 16,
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

  bool is(FieldFlag flag) const { return flags & flag; }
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
    const uint32_t page = npdf_document_page_index_of_object(g_pdf, widget.ref("P").first);
    if (widget.has("P") && page != UINT32_MAX) return static_cast<int>(page);
    if (!built_) {  // /P is optional
      built_ = true;
      for (int i = 0; i < page_count(); ++i) {
        const uint32_t number = npdf_document_object_of_page(g_pdf, static_cast<uint32_t>(i));
        const DocValue annots = DocValue::object(g_pdf, number)["Annots"];
        for (size_t k = 0; k < annots.size(); ++k)
          pages_.emplace(annots.ref(k).first, i);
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
  if (!field.is(kRadio))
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
  const auto quoted = [](const std::string& text) { return "\"" + json_escape(text) + "\""; };
  const auto truth = [](bool yes) { return std::string(yes ? "true" : "false"); };
  std::string value, details;
  std::vector<std::string> states;
  if (field.value) value = field.value->is_string() ? field.value->text() : field.value->name();
  if (field.type == "Tx") {
    details = ",\"type\":\"text\",\"maxLength\":" + std::to_string(field.max_length) +
              ",\"multiline\":" + truth(field.is(kMultiline)) +
              ",\"password\":" + truth(field.is(kPassword));
  } else if (field.type == "Btn") {
    if (!field.value) value = (*field.dict)["AS"].name();
    details = std::string(",\"type\":\"button\",\"buttonType\":\"") +
              (field.is(kPushbutton) ? "push" : field.is(kRadio) ? "radio" : "checkbox") +
              "\",\"canClear\":" +
              truth(!field.is(kRadio) || !field.is(kNoToggleToOff));
    if (!field.is(kPushbutton)) states = button_states(field);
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
                     ",\"readOnly\":" + truth(field.is(kReadOnly)) +
                     ",\"required\":" + truth(field.is(kRequired)) + ",\"widgets\":[";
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
  walk_form(g_pdf, [&](const FormNode& field) {
    list += (count++ ? "," : "") + form_field_json(field, pages);
  });
  g_text_buffer = "{\"fields\":[" + list + "],\"count\":" + std::to_string(count) + "}";
  return g_text_buffer.c_str();
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_get_form_field_count() {
  return g_pdf ? static_cast<int>(npdf_document_form_field_count(g_pdf)) : 0;
}

EMSCRIPTEN_KEEPALIVE
int nanopdf_has_form_fields() { return nanopdf_get_form_field_count() > 0; }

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
  npdf_document* doc = data && size ? open_document(data, size, password) : nullptr;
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

// Add the collected marks to a PDF as an update, encrypted as it was; with `draw`, they become
// part of the pages, except for notes and links. `font` (may be null) is
// a font file for text beyond Latin letters. The result is in nanopdf_export_get_buffer().
// Returns 0 on failure, or 1 + the number of characters that no font has.
EMSCRIPTEN_KEEPALIVE
int nanopdf_marks_write(const uint8_t* data, size_t size, const char* password,
                        const uint8_t* font, size_t font_size, int draw) {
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
              (draw ? npdf_writer_draw_marks : npdf_writer_add_marks)(
                  writer.get(), marks.data(), marks.size(), &missing));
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
  const uint32_t count = npdf_document_form_field_count(g_pdf);
  auto field = std::make_unique<npdf_form_field_info>();
  for (uint32_t i = 1;; ++i) {
    const std::string name = "Signature" + std::to_string(i);
    bool taken = false;
    for (uint32_t k = 0; k < count && !taken; ++k)
      taken = npdf_document_get_form_field(g_pdf, k, field.get()) && name == field->name;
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
  if (!g_pdf || page < 0 || max_pixels <= 0 ||
      !npdf_document_page_view(g_pdf, static_cast<uint32_t>(page), &view))
    return nullptr;
  uint32_t width = 0, height = 0;
  size_t size = 0;
  do {
    nanopdf_sign_page_release();
    npdf_render_context* context = npdf_render_context_create(g_pdf, 0);
    if (!context) break;
    if (!npdf_render_context_page(context, static_cast<uint32_t>(page),
                                  max_pixels / std::max(view.width, view.height),
                                  static_cast<uint32_t>(max_pixels) + 1, NPDF_PIXEL_FORMAT_RGBA,
                                  &g_sign_page, &width, &height, &size))
      width = height = 0;
    npdf_render_context_destroy(context);
  } while (width && supply_builtin_fonts(g_pdf));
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
  if (!g_pdf) {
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
  if (npdf_document_certification(g_pdf) == NPDF_CERTIFY_NO_CHANGES) {
    g_last_error = "This PDF was certified and allows no more signatures";
    return 0;
  }
  load_signature_fields();
  if (certify && std::any_of(g_signatures.begin(), g_signatures.end(),
                             [](const auto& f) { return f.present; })) {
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
  npdf_document* doc = open_document(bytes.data(), bytes.size());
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
  npdf_document* doc = open_document(data, size);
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

// A page that is filled by a picture, a point for each pixel.
static int add_picture_page(const npdf_mark& picture, uint32_t width, uint32_t height) {
  if (!g_merging || width == 0 || height == 0) {
    g_last_error = "Invalid image input";
    return 0;
  }
  using Writer = std::unique_ptr<npdf_writer, void (*)(npdf_writer*)>;
  const Writer blank(npdf_writer_create(), npdf_writer_destroy);
  const Writer writer(npdf_writer_create(), npdf_writer_destroy);
  npdf_mark mark = picture;
  mark.kind = NPDF_MARK_IMAGE;
  mark.opacity = 1;
  mark.rect[2] = width;
  mark.rect[3] = height;
  uint8_t *page = nullptr, *out = nullptr;
  size_t page_size = 0, size = 0;
  const bool ok =
      blank && writer &&
      npdf_writer_add_page(blank.get(), width, height, reinterpret_cast<const uint8_t*>(""), 0) &&
      npdf_writer_write(blank.get(), &page, &page_size) && page &&
      npdf_writer_load_existing(writer.get(), page, page_size) &&
      npdf_writer_draw_marks(writer.get(), &mark, 1, nullptr) &&
      npdf_writer_write_incremental(writer.get(), &out, &size) && out;
  std::vector<uint8_t> pdf;
  if (ok) pdf.assign(out, out + size);
  free(page);
  free(out);
  if (!ok) {
    g_last_error = "Could not use the image";
    return 0;
  }
  const int source = add_merge_source(std::move(pdf));
  return source >= 0 ? nanopdf_merge_add_page(source, 0, 0) : 0;
}

// Add a page with a JPEG, which is stored as it is.
EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_image(const uint8_t* data, size_t size) {
  uint32_t width = 0, height = 0;
  if (!data || !npdf_jpeg_size(data, size, &width, &height)) {
    g_last_error = "This is not a JPEG image";
    return 0;
  }
  npdf_mark mark = {};
  mark.jpeg = data;
  mark.jpeg_size = size;
  return add_picture_page(mark, width, height);
}

// Add a page with pixels, RGBA, of a photo as JPEG and of a drawing without loss. The page shows
// through where they are transparent.
EMSCRIPTEN_KEEPALIVE
int nanopdf_merge_add_pixels(const uint8_t* rgba, int width, int height) {
  if (!rgba || width <= 0 || height <= 0 || width > 30000 || height > 30000) {
    g_last_error = "Invalid image input";
    return 0;
  }
  npdf_mark mark = {};
  mark.image = rgba;
  mark.image_width = static_cast<uint32_t>(width);
  mark.image_height = static_cast<uint32_t>(height);
  mark.image_size = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
  return add_picture_page(mark, mark.image_width, mark.image_height);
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
  if (!g_pdf) {
    g_last_error = "No PDF loaded, or it cannot be read";
    return 0;
  }
  if (!parse_merge_page_indices(page_indices_json, &indices) || indices.empty()) {
    g_last_error = "Invalid page selection";
    return 0;
  }
  std::vector<npdf_page_pick> picks(indices.size());
  for (size_t i = 0; i < indices.size(); ++i) {
    picks[i].doc = g_pdf;
    picks[i].page = static_cast<uint32_t>(indices[i]);
  }
  g_merge_output.clear();  // Reuse merge output buffer
  return copy_picked_pages(picks);
}

// ============================================================
// Signature Validation API
// ============================================================

// The bytes that signatures are for.
static std::pair<const uint8_t*, size_t> signed_file() {
  if (g_signed_data) return {g_signed_data, g_signed_size};
  return {g_pdf_data, g_pdf_size};
}

// List the signature fields, once.
static void load_signature_fields() {
  if (g_signatures_loaded || !g_pdf) return;
  g_signatures_loaded = true;
  walk_form(g_pdf, [](const FormNode& field) {
    if (field.type != "Sig") return;
    SignatureField sig;
    sig.name = field.name;
    const DocValue widget_rect = (*field.dict)["Rect"];
    const DocValue kid_rect = (*field.kids)[size_t{0}]["Rect"];
    const DocValue& rect = widget_rect.size() ? widget_rect : kid_rect;
    for (size_t i = 0; i < 4 && rect.size() >= 4; ++i) sig.rect.push_back(rect[i].number(0));
    if (field.value && field.value->is_dict()) {
      const DocValue& dict = *field.value;
      sig.contents_size = dict["Contents"].bytes().size();
      sig.present = sig.contents_size > 0;
      const DocValue range = dict["ByteRange"];
      for (size_t i = 0; i < range.size() && i < 64; ++i)
        sig.byte_range.push_back(
            static_cast<uint64_t>(std::clamp(range[i].number(0), 0.0, 9007199254740992.0)));
      sig.reason = dict["Reason"].text();
      sig.location = dict["Location"].text();
      sig.date = dict["M"].text();
      sig.contact = dict["ContactInfo"].text();
      sig.signer = dict["Name"].text();
      sig.filter = dict["Filter"].name();
      sig.subfilter = dict["SubFilter"].name();
      const DocValue references = dict["Reference"];
      for (size_t i = 0; i < references.size(); ++i) {
        const DocValue reference = references[i], parameters = reference["TransformParams"];
        const std::string method = reference["TransformMethod"].name();
        if (sig.transform_method.empty() || method == "DocMDP") sig.transform_method = method;
        if (method == "DocMDP")
          sig.certification = std::clamp(static_cast<int>(parameters["P"].number(2)), 1, 3);
        const DocValue fields = parameters["Fields"];
        for (size_t k = 0; k < fields.size(); ++k) sig.locked_fields.push_back(fields[k].text());
      }
    }
    g_signatures.push_back(std::move(sig));
  });
}

// The /ByteRange of a signature, which must have four numbers.
static npdf_signature_range signed_range(const SignatureField& sig) {
  npdf_signature_range range;
  for (int i = 0; i < 4; ++i)
    range.byte_range[i] = static_cast<size_t>(std::min<uint64_t>(sig.byte_range[i], SIZE_MAX));
  return range;
}

// Check a signature of the viewed document: against the file it came from if that was
// encrypted. Valid until the document is closed.
static const npdf_signature_check& check_signature(SignatureField& sig) {
  if (sig.check) return *sig.check;
  sig.check = std::make_unique<npdf_signature_check>();
  if (!sig.present || sig.byte_range.size() != 4) {
    std::snprintf(sig.check->reason, sizeof(sig.check->reason), "%s",
                  sig.present ? "the signed range is missing or unusual"
                              : "the field is not signed");
  } else {
    const auto [pdf, size] = signed_file();
    npdf_signature_verify(pdf, size, signed_range(sig).byte_range, sig.check.get());
  }
  return *sig.check;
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

// ,"key":"text", or nothing without text.
static std::string json_text(const char* key, const std::string& text) {
  return text.empty() ? "" : ",\"" + std::string(key) + "\":\"" + json_escape(text) + "\"";
}

// All signature fields as JSON.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_signatures() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  load_signature_fields();
  const auto truth = [](bool yes) { return std::string(yes ? "true" : "false"); };
  std::string json = "{\"signatures\":[";
  for (SignatureField& sig : g_signatures) {
    const npdf_signature_check& check = check_signature(sig);
    if (json.back() != '[') json += ",";
    json += "{\"name\":\"" + json_escape(sig.name) + "\",\"signed\":" + truth(sig.present) +
            ",\"signaturePresent\":" + truth(sig.present);
    const auto [pdf, size] = signed_file();
    const auto& r = sig.byte_range;
    json += ",\"byteRangeValid\":" + truth(r.size() == 4 && r[0] == 0 && r[1] <= r[2] &&
                                           r[2] <= size && r[3] <= size - r[2]);
    json += ",\"contentsLength\":" + std::to_string(sig.contents_size);
    if (!r.empty()) {
      json += ",\"byteRange\":[";
      for (size_t i = 0; i < r.size(); ++i) json += (i ? "," : "") + std::to_string(r[i]);
      json += "]";
    }
    json += json_text("digestAlgorithm", check.digest) + json_text("reason", sig.reason) +
            json_text("location", sig.location) + json_text("date", sig.date) +
            json_text("contact", sig.contact) + json_text("signerName", sig.signer) +
            json_text("filter", sig.filter) + json_text("subFilter", sig.subfilter) +
            json_text("transformMethod", sig.transform_method);
    json += ",\"isCertification\":" + truth(sig.certification != 0) +
            ",\"mdpPermissions\":" + std::to_string(sig.certification);
    if (!sig.locked_fields.empty()) {
      json += ",\"lockedFields\":[";
      for (size_t i = 0; i < sig.locked_fields.size(); ++i)
        json += (i ? ",\"" : "\"") + json_escape(sig.locked_fields[i]) + "\"";
      json += "]";
    }
    const bool stamp = sig.present && sig.subfilter == "ETSI.RFC3161";
    json += ",\"hasTimestamp\":" + truth(stamp || check.has_timestamp) +
            ",\"isDocumentTimestamp\":" + truth(stamp);
    if (stamp || check.has_timestamp) {
      json += json_text("timestampType", stamp ? "document_timestamp" : "embedded") +
              json_text("timestampDate",
                        readable_time(stamp ? check.signing_time : check.timestamp_time)) +
              json_text("timestampAuthority", stamp ? check.signer : check.timestamp_authority);
    }
    if (sig.rect.size() == 4) {
      json += ",\"rect\":[";
      for (size_t i = 0; i < 4; ++i) json += (i ? "," : "") + std::to_string(sig.rect[i]);
      json += "]";
    }
    json += "}";
  }
  g_text_buffer = json + "],\"count\":" + std::to_string(g_signatures.size()) + "}";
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
  for (SignatureField& sig : g_signatures) sig.check.reset();
  if (!g_pdf || !data || size == 0) {
    free(data);
    return 0;
  }
  g_signed_data = data;
  g_signed_size = size;
  return 1;
}

// Validate a specific signature by index
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_validate_signature(int sig_index) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }

  load_signature_fields();

  if (sig_index < 0 || sig_index >= static_cast<int>(g_signatures.size())) {
    g_text_buffer = "{\"error\":\"Invalid signature index\"}";
    return g_text_buffer.c_str();
  }

  const npdf_signature_check* check = &check_signature(g_signatures[sig_index]);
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

static std::string change_names(unsigned changes) {
  static const char* const kNames[] = {"validation", "metadata", "fields", "signatures",
                                       "comments", "locked", "content"};
  std::string list;
  for (int i = 0; i < 7; ++i)
    if (changes & (1u << i)) list += (list.empty() ? "\"" : ",\"") + std::string(kNames[i]) + "\"";
  return list;
}

// What was changed after signature `sig_index`, as JSON; `password` opens the original of an
// unlocked document. "changes" lists validation, metadata, fields, signatures, comments,
// locked and content.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_signature_changes(int sig_index, const char* password) {
  g_text_buffer = "{\"checked\":false}";
  if (!g_pdf || !g_pdf_data) return g_text_buffer.c_str();
  load_signature_fields();
  const auto& fields = g_signatures;
  if (sig_index < 0 || sig_index >= static_cast<int>(fields.size()) ||
      !fields[sig_index].present || fields[sig_index].byte_range.size() != 4)
    return g_text_buffer.c_str();
  npdf_signature_changes r = {};
  const auto [pdf, pdf_size] = signed_file();
  if (!npdf_signature_check_changes(pdf, pdf_size, password ? password : "",
                                    signed_range(fields[sig_index]).byte_range, &r))
    return g_text_buffer.c_str();
  const std::string list = change_names(r.changes);
  g_text_buffer = "{\"checked\":true,\"changes\":[" + list + "],\"certification\":" +
                  std::to_string(static_cast<int>(r.certification)) + ",\"certifies\":" +
                  (r.certifies ? "true" : "false") + ",\"allowed\":" +
                  (r.allowed ? "true" : "false") + "}";
  return g_text_buffer.c_str();
}

// Validate the signer certificate chain of signature @sig_index against a
// trust store built from the PEM CA bundle in @ca_pem (length @ca_len). Returns
// JSON: {trustChecked, trusted, timeProven, revocation, rootCN, error, ...}. With no CA bundle
// (@ca_len == 0) trustChecked is false — the signer's integrity is still valid
// (see nanopdf_validate_signature), but trust against a root store is "not
// checked". Revocation is judged by what the PDF stores.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_verify_trust(int sig_index, const uint8_t* ca_pem,
                                 size_t ca_len) {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  load_signature_fields();
  if (sig_index < 0 ||
      sig_index >= static_cast<int>(g_signatures.size())) {
    g_text_buffer = "{\"error\":\"Invalid signature index\"}";
    return g_text_buffer.c_str();
  }

  SignatureField& sig = g_signatures[sig_index];
  const npdf_signature_check& check = check_signature(sig);
  if (check.status != NPDF_SIGNATURE_VALID || check.certificate_size == 0) {
    g_text_buffer = "{\"trustChecked\":false,\"error\":\"" +
                    json_escape(std::string("signature not valid: ") + check.reason) + "\"}";
    return g_text_buffer.c_str();
  }

  // No CA bundle supplied: integrity is checked elsewhere, trust is not.
  if (!ca_pem || ca_len == 0) {
    g_text_buffer = "{\"trustChecked\":false}";
    return g_text_buffer.c_str();
  }

  std::vector<npdf_signature_range> all;
  for (const auto& other : g_signatures)
    if (other.byte_range.size() == 4) all.push_back(signed_range(other));
  // Revocation data that was stored for later. It is signed, so a decrypted copy will do.
  npdf_validation_data stored = {};
  npdf_document_validation_data(g_pdf, &stored);
  auto trust = std::make_unique<npdf_signature_trust>();
  const auto [pdf, pdf_size] = signed_file();
  npdf_signature_check_trust(pdf, pdf_size, signed_range(sig).byte_range, all.data(), all.size(), ca_pem, ca_len,
                             stored.data, stored.size,
                             static_cast<int64_t>(std::time(nullptr)), trust.get());
  std::free(stored.data);
  const std::time_t when = static_cast<std::time_t>(trust->time);
  char date[16] = "";
  if (const std::tm* utc = std::gmtime(&when)) std::strftime(date, sizeof(date), "%Y-%m-%d", utc);
  std::string json = "{\"trustChecked\":" + std::string(trust->checked ? "true" : "false");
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
  if (!g_pdf) {
    g_last_error = "No PDF loaded";
    return -1;
  }
  load_signature_fields();
  g_keep.active = true;
  npdf_document_validation_data(g_pdf, &g_keep.data);
  int valid = 0;
  for (SignatureField& sig : g_signatures)
    valid += check_signature(sig).status == NPDF_SIGNATURE_VALID;
  return valid;
}

// The PDF that is being added to.
static std::pair<const uint8_t*, size_t> keep_source() {
  if (!g_keep.stamped.empty()) return {g_keep.stamped.data(), g_keep.stamped.size()};
  return signed_file();
}

// [{"kind":"certificate"|"crl"|"ocsp","url":...,"body":hex}], for all signatures. The
// addresses come from certificates that anyone can have made.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_keep_requests() {
  std::string json = "[";
  if (g_keep.active && g_pdf) {
    std::vector<npdf_signature_range> all;
    for (const auto& sig : g_signatures)
      if (sig.present && sig.byte_range.size() == 4) all.push_back(signed_range(sig));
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

static std::string hex(const uint8_t* bytes, size_t size) {
  std::string text;
  for (size_t i = 0; i < size; ++i) {
    text += "0123456789abcdef"[bytes[i] >> 4];
    text += "0123456789abcdef"[bytes[i] & 15];
  }
  return text;
}

// The versions of the file that updates have left in it, as JSON, with the objects that each
// adds or replaces, its signature, and whether a certification allows it.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_get_revision_history() {
  if (!g_pdf) {
    g_text_buffer = "{\"error\":\"No PDF loaded\"}";
    return g_text_buffer.c_str();
  }
  load_signature_fields();
  std::vector<npdf_revision> all(npdf_revisions(g_pdf_data, g_pdf_size, nullptr, 0));
  npdf_revisions(g_pdf_data, g_pdf_size, all.data(), all.size());
  // The signature that each version was made for, and the last one that certifies.
  std::vector<SignatureField*> made(all.size(), nullptr);
  const SignatureField* certifies = nullptr;
  size_t certified = 0;
  for (SignatureField& sig : g_signatures) {
    if (!sig.present || sig.byte_range.size() != 4 || g_signed_data) continue;
    const auto range = signed_range(sig);
    const size_t end = range.byte_range[2] + range.byte_range[3];
    size_t i = 0;
    while (i < all.size() && all[i].end < end) ++i;
    if (i < all.size()) made[i] = &sig;
    if (sig.certification && end > certified) {
      certifies = &sig;
      certified = end;
    }
  }
  std::string list;
  npdf_document* before = nullptr;
  nc_sha256_ctx sha;
  nc_sha256_init(&sha);
  std::string digest;
  for (size_t i = 0; i < all.size(); ++i) {
    const npdf_revision& rev = all[i];
    nc_sha256_update(&sha, g_pdf_data + rev.start, rev.end - rev.start);
    nc_sha256_ctx so_far = sha;
    uint8_t out[NC_SHA256_LEN];
    nc_sha256_final(&so_far, out);
    digest = hex(out, sizeof(out));
    list += (i ? ",{" : "{") + std::string("\"revision\":") + std::to_string(i + 1) +
            ",\"startOffset\":" + std::to_string(rev.start) +
            ",\"endOffset\":" + std::to_string(rev.end) +
            ",\"sizeBytes\":" + std::to_string(rev.end - rev.start) +
            ",\"xrefOffset\":" + std::to_string(rev.xref) +
            ",\"prevXrefOffset\":" + std::to_string(i ? all[i - 1].xref : 0) +
            ",\"sha256\":\"" + digest + "\"";
    npdf_document* doc = open_document(g_pdf_data, rev.end);
    npdf_revision_objects objects = {};
    if (doc) npdf_document_new_objects(before, doc, &objects);
    for (int replaced = 0; replaced < 2; ++replaced) {
      list += replaced ? ",\"modifiedObjects\":[" : ",\"addedObjects\":[";
      bool first = true;
      for (size_t k = 0; k < objects.count; ++k) {
        if ((objects.objects[k].replaced != 0) != (replaced != 0)) continue;
        list += (first ? "" : ",") + std::to_string(objects.objects[k].number);
        first = false;
      }
      list += "]";
    }
    std::free(objects.objects);
    npdf_object_list deleted = {};
    if (before && doc) npdf_document_deleted_objects(before, doc, &deleted);
    list += ",\"deletedObjects\":[";
    for (size_t k = 0; k < deleted.count; ++k) {
      if (k) list += ",";
      list += std::to_string(deleted.keys[k] >> 32);
    }
    list += "]";
    std::free(deleted.keys);
    if (doc) {
      if (before) npdf_document_close(before);
      before = doc;
    }
    const bool later = certifies && rev.start >= certified;
    bool changed = later;
    if (SignatureField* sig = made[i]) {
      const npdf_signature_check& check = check_signature(*sig);
      const auto range = signed_range(*sig);
      changed = changed || range.byte_range[2] + range.byte_range[3] < g_pdf_size;
      list += json_text("associatedSignature", sig->name) + json_text("signerName", check.signer) +
              json_text("signingTime",
                        check.signing_time[0] ? readable_time(check.signing_time) : sig->date);
    }
    list += std::string(",\"modifiedAfterSignature\":") + (changed ? "true" : "false") +
            ",\"hasDocMDP\":" + (later ? "true" : "false");
    if (later) {
      npdf_signature_changes r = {};
      const int checked = npdf_signature_check_changes(g_pdf_data, rev.end, "",
                                                       signed_range(*certifies).byte_range, &r);
      list += ",\"mdpPermissions\":" + std::to_string(certifies->certification) +
              ",\"docMDPAllowed\":" + (checked && r.allowed ? "true" : "false") +
              ",\"docMDPStatus\":\"" +
              (!checked ? "unknown" : r.allowed ? "allowed" : "disallowed") +
              "\",\"docMDPViolations\":[" +
              (checked && !r.allowed ? change_names(r.changes) : "") + "]";
    }
    list += "}";
  }
  if (before) npdf_document_close(before);
  g_text_buffer = "{\"count\":" + std::to_string(all.size()) + json_text("currentSha256", digest) +
                  ",\"revisions\":[" + list + "]}";
  return g_text_buffer.c_str();
}

// ============================================================
// Markdown Conversion API
// ============================================================

// The text of a page put into headings, paragraphs, lists and tables. Null if that fails.
static std::unique_ptr<npdf_page_layout, void (*)(npdf_page_layout*)> page_layout(int page_index) {
  npdf_page_layout* layout = nullptr;
  npdf_rag_options options;
  npdf_rag_options_init(&options);
  options.detect_tables = 1;
  if (has_page(page_index))
    npdf_document_extract_page_layout(g_pdf, static_cast<uint32_t>(page_index), &options, &layout);
  return {layout, npdf_page_layout_destroy};
}

EMSCRIPTEN_KEEPALIVE
const char* nanopdf_page_to_markdown(int page_index) {
  g_text_buffer.clear();
  if (const auto layout = page_layout(page_index)) {
    char* text = npdf_page_layout_to_markdown(layout.get());
    if (text) g_text_buffer = text;
    npdf_rag_free(text);
  }
  return g_text_buffer.c_str();
}

// The tables of a page: 0 as CSV, 1 as HTML, 2 as a JSON array, 3 as Markdown. "" without any.
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_extract_tables(int page_index, int format) {
  g_text_buffer.clear();
  const auto layout = page_layout(page_index);
  if (!layout || layout->table_count == 0) return g_text_buffer.c_str();
  const auto write = format == 1   ? npdf_table_to_html
                     : format == 2 ? npdf_table_to_json
                     : format == 3 ? npdf_table_to_markdown
                                   : npdf_table_to_csv;
  for (size_t i = 0; i < layout->table_count; ++i) {
    char* text = write(&layout->tables[i]);
    if (i) g_text_buffer += format == 2 ? "," : "\n\n";
    if (text) g_text_buffer += text;
    npdf_rag_free(text);
  }
  if (format == 2) g_text_buffer = "[" + g_text_buffer + "]";
  return g_text_buffer.c_str();
}

// ============================================================
// Attachments (embedded files)
// ============================================================

static std::vector<uint8_t> g_attachment_buffer;

static bool read_attachment(uint32_t index, std::vector<uint8_t>* out) {
  npdf_decoded_stream file = {};
  const bool ok = npdf_document_get_attachment_data(g_pdf, index, &file) != 0;
  out->clear();
  if (ok && file.data) out->assign(file.data, file.data + file.size);
  npdf_decoded_stream_destroy(&file);
  return ok;
}

// JSON: {"attachments":[{index,name,description,mimeType,size,creationDate,modDate,
// relationship}],"count":N}
EMSCRIPTEN_KEEPALIVE
const char* nanopdf_attachments_list() {
  const uint32_t count = g_pdf ? npdf_document_attachment_count(g_pdf) : 0;
  auto info = std::make_unique<npdf_attachment_info>();
  std::string list;
  for (uint32_t i = 0; i < count; ++i) {
    if (!npdf_document_get_attachment_info(g_pdf, i, info.get())) continue;
    int64_t size = info->size;
    if (size < 0) {  // the file does not say
      std::vector<uint8_t> file;
      read_attachment(i, &file);
      size = static_cast<int64_t>(file.size());
    }
    const auto text = [](const char* key, const char* value) {
      return ",\"" + std::string(key) + "\":\"" + json_escape(value) + "\"";
    };
    list += (list.empty() ? "{\"index\":" : ",{\"index\":") + std::to_string(i) +
            text("name", info->filename[0] ? info->filename : info->key) +
            text("description", info->description) + text("mimeType", info->mime_type) +
            ",\"size\":" + std::to_string(size) + text("creationDate", info->creation_date) +
            text("modDate", info->modification_date) + text("relationship", info->relationship) +
            "}";
  }
  g_text_buffer = "{\"attachments\":[" + list + "],\"count\":" + std::to_string(count) + "}";
  return g_text_buffer.c_str();
}

// Put one attachment into nanopdf_attachment_get_buffer.
EMSCRIPTEN_KEEPALIVE
int nanopdf_attachment_extract(int index) {
  if (!g_pdf || index < 0 || !read_attachment(static_cast<uint32_t>(index), &g_attachment_buffer)) {
    g_last_error = "Failed to extract attachment";
    return 0;
  }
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
