// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// pdfview — native PDF viewer built on lightui (UI/X11) + nanopdf (rendering).
//
// Phase 2: open a document, rasterize pages via nanopdf into lvg surfaces, and
// display them with page navigation, zoom (fit-width / fit-page / steps), and
// scrolling. The Open dialog, sidebars, search and panels land in later phases.

extern "C" {
#include <lightui/lightui.h>
#include <lightui/window.h>
#include <lightui/event.h>
#include <lightui/font.h>
#include <lightvg/canvas.h>
#include <lightvg/surface.h>
}

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "pdf_document.hh"
#include "pdf-writer.hh"
#include "pdf_debug.hh"
#include "pdf_sign.hh"

extern "C" {
int stbi_write_png_to_func(void (*write_func)(void*, void*, int), void* context,
                           int w, int h, int comp, const void* data, int stride);
}

#if PDFVIEW_HAVE_NFD
extern "C" {
#include <nfd.h>
}
#endif

#if PDFVIEW_HAVE_MCP
extern "C" {
#include <lightui/mcp.h>
#include "lui_json.h"
}
#include <unistd.h>  // usleep
#endif

// stb_image_write encoders (compiled into libnanopdf.a). Declared here to avoid
// pulling in the implementation header; signatures match stb_image_write.h.
extern "C" {
int stbi_write_png(const char* filename, int w, int h, int comp,
                   const void* data, int stride_in_bytes);
int stbi_write_jpg(const char* filename, int w, int h, int comp,
                   const void* data, int quality);
unsigned char* stbi_load(char const *filename, int *x, int *y, int *comp, int req_comp);
void stbi_image_free(void *retval_from_stbi_load);
}

namespace {

constexpr int kInitialWidth = 1100;   // logical window size (lightui scales it)
constexpr int kInitialHeight = 800;
// UI chrome metrics, in physical pixels. lightui hands us a physical-resolution
// surface (logical * dpi_scale), so on a HiDPI display these base (1x) values
// are scaled by the DPI factor via apply_ui_scale(), called at startup and
// whenever the window moves to a monitor with a different scale. The kXxxBase
// constants hold the 1x design values; the mutable kXxx hold the scaled values
// actually used when drawing.
constexpr int kToolbarHBase = 44;
constexpr int kPageMarginBase = 16;    // gap around the page in the content area
constexpr int kSidebarWBase = 300;     // sidebar width
constexpr int kRowHBase = 24;          // outline row height
constexpr int kTabHBase = 30;          // sidebar tab-bar height
constexpr int kThumbWBase = 220;       // thumbnail render target width
constexpr int kThumbImgHBase = 200;    // thumbnail image area height per cell
constexpr int kThumbCellHBase = 234;   // full thumbnail cell height (img+label)
constexpr int kThumbMarginBase = 34;   // horizontal margin around thumbnails
constexpr int kRightWBase = 340;       // right panel width
constexpr int kRevRowHBase = 50;       // revision-row height
int kToolbarH = kToolbarHBase;
int kPageMargin = kPageMarginBase;
int kSidebarW = kSidebarWBase;
int kRowH = kRowHBase;
int kTabH = kTabHBase;
int kThumbW = kThumbWBase;
int kThumbImgH = kThumbImgHBase;
int kThumbCellH = kThumbCellHBase;
int kThumbMargin = kThumbMarginBase;
int kRightW = kRightWBase;
int kRevRowH = kRevRowHBase;
// Current UI scale (physical px per 1x design px). Read by interaction code to
// scale hardcoded pixel deltas (scroll speed, drag threshold, shadow offset).
float g_ui_scale = 1.0f;
constexpr float kMinZoom = 0.1f;
constexpr float kMaxZoom = 8.0f;
constexpr float kZoomStep = 1.2f;
constexpr float kPreviewScale = 0.5f;
constexpr int kPreviewRenderDelayMs = 48;

// Dark UI chrome, matching the wasm viewer.
constexpr lvg_color_t kBgColor = LVG_COLOR_RGB(0x1E, 0x20, 0x24);
constexpr lvg_color_t kToolbarColor = LVG_COLOR_RGB(0x2B, 0x2F, 0x34);
constexpr lvg_color_t kToolbarLine = LVG_COLOR_RGB(0x16, 0x18, 0x1B);
constexpr lvg_color_t kTextColor = LVG_COLOR_RGB(0xD0, 0xD3, 0xD7);
constexpr lvg_color_t kTextDim = LVG_COLOR_RGB(0x80, 0x86, 0x8C);
constexpr lvg_color_t kPageShadow = LVG_COLOR_ARGB(0x55, 0x00, 0x00, 0x00);
constexpr lvg_color_t kSidebarBg = LVG_COLOR_RGB(0x25, 0x28, 0x2D);
constexpr lvg_color_t kSidebarSel = LVG_COLOR_RGB(0x33, 0x4E, 0x68);
constexpr lvg_color_t kSidebarText = LVG_COLOR_RGB(0xC2, 0xC6, 0xCB);
constexpr lvg_color_t kTabActive = LVG_COLOR_RGB(0x2B, 0x2F, 0x34);
constexpr lvg_color_t kTabInactive = LVG_COLOR_RGB(0x1E, 0x20, 0x24);
constexpr lvg_color_t kAccent = LVG_COLOR_RGB(0x4A, 0x9E, 0xFF);
constexpr lvg_color_t kMatchHi = LVG_COLOR_ARGB(0x60, 0xFF, 0xE0, 0x00);   // search hit
constexpr lvg_color_t kMatchCur = LVG_COLOR_ARGB(0x99, 0xFF, 0x8C, 0x00);  // focused hit
constexpr lvg_color_t kSelHi = LVG_COLOR_ARGB(0x55, 0x4A, 0x9E, 0xFF);     // selection
constexpr lvg_color_t kDbgHi = LVG_COLOR_ARGB(0x44, 0x2C, 0xE0, 0xC0);     // debug hit
constexpr lvg_color_t kDbgSel = LVG_COLOR_ARGB(0x66, 0xFF, 0x40, 0xC0);    // selected hit

// X11 keysyms not given a LUI_KEY_* alias.
constexpr int kKeyPageUp = 0xFF55;
constexpr int kKeyPageDown = 0xFF56;
constexpr int kKeyDelete = 0xFFFF;
constexpr int kKeyF11 = 0xFF85;

// Session persistence: save/restore last opened file.
std::string session_path() {
  const char* home = std::getenv("HOME");
  return home ? (std::string(home) + "/.pdfview_session") : "/tmp/pdfview_session";
}
void save_session(const std::string& path, int page) {
  std::ofstream f(session_path());
  if (f.is_open()) { f << path << "\n" << page; }
}
bool load_session(std::string& path, int& page) {
  std::ifstream f(session_path());
  if (!f.is_open()) return false;
  std::getline(f, path);
  f >> page;
  return !path.empty();
}

float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct Viewer {
  pdfview::PdfDocument doc;
  lui_font_t* font = nullptr;
  std::string title;       // base filename for the toolbar
  std::string doc_path;    // full path of the loaded document (for saving)
  int page = 0;            // 0-based current page
  float zoom = 1.0f;       // px per PDF point
  int scroll_x = 0;        // content scroll offset (px), >= 0
  int scroll_y = 0;
  bool fit_width = true;   // recompute zoom to fit content width each draw
  bool show_sidebar = true;
  int sidebar_mode = 0;    // 0 = Outline, 1 = Pages (thumbnails), 2 = Marks
  int sidebar_scroll = 0;  // outline/list scroll offset (px), >= 0
  std::vector<bool> outline_expanded;  // per-bookmark expanded state (true=expanded)
  std::string bookmark_filter;        // text to filter bookmarks by
  bool bookmark_filtering = false;     // true when typing a bookmark filter
  bool scroll_continuous = false;      // continuous scroll mode
  int thumb_scroll = 0;    // thumbnail strip scroll offset (px), >= 0
  int mouse_x = 0;         // last cursor position in physical px
  int mouse_y = 0;

  // Password prompt, for a file that would not open without one.
  bool interactive = false;       // there is a window to ask in
  bool password_active = false;
  bool password_wrong = false;    // the last attempt was refused
  std::string password_path;      // the file to open
  std::string password_buf;
  int password_page = 0;          // page to show once it is open
  lvg_rect_t password_open_btn{};
  lvg_rect_t password_cancel_btn{};

  // Go-to-page input.
  bool goto_active = false;
  std::string goto_buf;

  // Search.
  bool search_active = false;   // typing in the search box
  std::string query;
  int match_page = -1;          // page the current matches belong to
  // The boxes of each match, one for each line it is on (page coords).
  std::vector<std::vector<nanopdf::TextQuad>> match_quads;
  int match_index = -1;         // currently focused match
  bool search_case_sensitive = false;
  std::vector<int> all_match_pages;    // page numbers for all matches across doc (populated lazily)
  std::vector<std::string> all_match_texts;  // snippet text for each match (populated lazily)
  bool search_all_done = false;   // true once all-match search is complete (reset on query change)

  // Embedded files / attachments.
  struct EmbeddedFile {
    std::string name;
    std::string desc;
    int64_t size = 0;
    uint32_t obj_num = 0;
  };
  std::vector<EmbeddedFile> embedded_files;
  bool embedded_files_loaded = false;

  // Text-markup annotations created this session (page + page-space quads).
  struct Markup {
    int page;
    std::vector<nanopdf::TextQuad> quads;
    nanopdf::MarkupType type;
    float r = 1.0f, g = 1.0f, b = 0.0f;
  };
  std::vector<Markup> markups;

  // Sticky-note annotations (page + page-space anchor + text).
  struct Note {
    int page;
    double x, y;
    std::string text;
  };
  std::vector<Note> notes;
  bool note_placing = false;  // waiting for a click to drop a note
  bool note_typing = false;   // editing notes.back().text

  // Free text annotations (page + rect + text).
  struct FreeTextAnno {
    int page;
    double x, y;            // bottom-left corner
    double w = 200, h = 30; // size in page points
    std::string text;
    std::vector<std::string> lines;  // the text as it is shown, see lay_out_text
    float r = 0.0f, g = 0.0f, b = 0.0f;
  };
  std::vector<FreeTextAnno> freetexts;
  bool freetext_placing = false;
  bool freetext_typing = false;

  // Image stamp annotations.
  struct ImageStamp {
    int page;
    double x, y;            // bottom-left in page space
    double w, h;            // display size in page points
    std::vector<uint32_t> argb;  // image pixels
    int img_w = 0, img_h = 0;

    // For drawing: only while this stamp is not changed or moved in memory.
    lvg_surface_view_t surface() const {
      return lvg_surface_wrap(const_cast<uint32_t*>(argb.data()), argb.size(),
                              img_w, img_h, img_w);
    }
  };
  std::vector<ImageStamp> image_stamps;
  bool stamp_placing = false;
  std::string stamp_path;

  // Freehand/ink annotation.
  struct InkStroke {
    int page;
    std::vector<std::pair<double,double>> points;  // page-space coords
    float r = 1.0f, g = 0.0f, b = 0.0f;
    float alpha = 1.0f;
    float line_width = 2.0f;
  };
  std::vector<InkStroke> ink_strokes;
  bool ink_drawing = false;
  InkStroke* current_ink = nullptr;

  // Shape annotations (rect, oval, line, arrow).
  enum class ShapeKind { Rectangle, Oval, Line, Arrow };
  struct ShapeAnno {
    int page;
    ShapeKind kind;
    double x1, y1, x2, y2;  // page-space corners/endpoints
    float r = 1.0f, g = 0.0f, b = 0.0f;  // stroke color
    float fill_r = 1.0f, fill_g = 1.0f, fill_b = 1.0f;
    float fill_alpha = 0.0f;
    float line_width = 1.0f;
    float alpha = 1.0f;
  };
  std::vector<ShapeAnno> shapes;
  bool shape_placing = false;
  ShapeKind shape_kind = ShapeKind::Rectangle;
  float anno_color_r = 1.0f, anno_color_g = 0.0f, anno_color_b = 0.0f;
  float anno_fill_alpha = 0.0f;
  float anno_line_width = 1.0f;
  int shape_place_page = -1;
  double shape_place_x = 0, shape_place_y = 0;

  // Annotation undo/redo stack (stores counts of each type).
  enum AnnoOp { AnnoMarkup, AnnoNote, AnnoShape, AnnoInk, AnnoFreeText, AnnoStamp };
  struct AnnoAction {
    AnnoOp op;
    size_t index;  // index in the relevant vector (only for restore)
  };
  std::vector<AnnoAction> undo_stack;
  std::vector<AnnoAction> redo_stack;
  int anno_sel = -1;  // selected annotation index in marks panel (-1 = none)
  int anno_sel_last = -1;  // previous selection for scroll-to tracking

  // Bookmarks (starred pages).
  std::vector<bool> bookmarks;  // indexed by page, resized on document load

  // Text extract panel data.
  std::string extract_text;     // extracted text for current page
  bool extract_dirty = true;    // re-extract on next draw
  std::string extract_search;   // search query within extracted text
  bool extract_search_active = false;

  // Drag selection.
  bool selecting = false;
  int sel_x0 = 0, sel_y0 = 0, sel_x1 = 0, sel_y1 = 0;  // screen px
  int sel_page = -1;
  std::string sel_text;
  std::vector<nanopdf::TextQuad> sel_quads;  // selected segment bboxes (page coords)

  // Right-side panel: 0 = hidden, 1 = info, 2 = revisions, 3 = debug, 4 = text extraction, 5 = search results, 6 = settings.
  int right_panel = 0;
  int info_scroll = 0;

  // Debug inspector (Phase: region -> PDF objects).
  bool debug_mode = false;                    // drag selects a region to inspect
  std::vector<pdfview::RegionHit> debug_hits;  // hits from the last inspect
  int debug_page = -1;                        // page the hits belong to
  int debug_sel = -1;                         // selected hit (drives dump)
  std::string debug_dump;                     // serialized object for the selection

  // Form field editing.
  int edit_field_page = -1;
  int edit_field_index = -1;
  bool editing_field = false;
  std::string edit_field_buf;
  std::string edit_field_name;
  std::vector<const nanopdf::FormField*> edit_form_fields;

  // Redaction.
  struct RedactionMark {
    int page;
    double x1, y1, x2, y2;
  };
  std::vector<RedactionMark> redactions;
  bool redact_mode = false;

  // Double-click tracking.
  uint64_t last_click_ms = 0;

  // Recent files.
  std::vector<std::string> recent_files;
  static constexpr int kMaxRecent = 10;
  bool recent_active = false;
  int recent_scroll = 0;

  // Export.
  bool export_active = false;
  std::string export_buf;  // "path" or "path:1-5,7,9-12"
  int export_mode = 0;     // 0=save annotated, 1=export with page range, 5=encrypt

  // Revision history (Phase 6).
  bool revisions_loaded = false;
  std::vector<nanopdf::RevisionHistoryEntry> revisions;
  int rev_selected = -1;        // index into revisions, or -1 for current doc
  int rev_mode = 0;             // 0 = After/current, 1 = Before/rev, 2 = Diff
  pdfview::RenderedPage rev_page;   // cached snapshot render (Before)
  pdfview::RenderedPage diff_page;  // cached Before-vs-After diff image
  int rev_cache_key = -1;       // rev_selected this snapshot was rendered for
  int rev_cache_page = -1;
  float rev_cache_scale = 0.0f;

  bool show_help = false;  // keybinding help overlay
  bool reading_mode = false;  // hide chrome for distraction-free reading
  bool presentation_mode = false;
  uint64_t presentation_next_ms = 0;
  int presentation_interval = 3;  // seconds per slide

  // View rotation in degrees clockwise (0/90/180/270), applied to all pages.
  int rotation = 0;

  // Performance tracking.
  uint64_t frame_count = 0;
  uint64_t last_fps_time = 0;
  float current_fps = 0.0f;
  std::vector<uint32_t> rot_argb;   // rotated copy of the current page
  lvg_surface_view_t rot_surface{};
  int rot_rotation = -1;
  const uint32_t* rot_src = nullptr;  // source buffer the cache was built from

  // Current page placement (physical px), set by draw() for coord mapping.
  int page_px = 0, page_py = 0;
  float page_scale = 1.0f;

  // Two-stage page rendering: first show a lower-resolution preview, then a
  // delayed full-resolution pass for smoother page jumps.
  int render_epoch = 0;            // increments on page/zoom/rotation changes
  int rendered_epoch = -1;         // last epoch for which page image was rendered
  bool rendered_full = false;       // true if current image is full-resolution
  int pending_full_epoch = -1;     // epoch needing full-resolution render
  uint64_t pending_full_at_ms = 0; // when the full-resolution render is due
  int prefetched_epoch = -1;       // last epoch where adjacent previews were prefetched

  // Toolbar pagination control hit boxes.
  int page_prev_btn_x = 0, page_prev_btn_y = 0;
  int page_prev_btn_w = 0, page_prev_btn_h = 0;
  int page_num_btn_x = 0, page_num_btn_y = 0;
  int page_num_btn_w = 0, page_num_btn_h = 0;
  int page_next_btn_x = 0, page_next_btn_y = 0;
  int page_next_btn_w = 0, page_next_btn_h = 0;

  int screenshot_seq = 0;  // counter for auto-named screenshot files
  std::string toast;       // transient message (e.g. "Saved screenshot");
                           // shown in the toolbar until the next input

  // "Open file" button rect (physical px), set by draw() in the empty state so
  // MOUSE_DOWN can hit-test it. Zero-size when not shown.
  int open_btn_x = 0, open_btn_y = 0, open_btn_w = 0, open_btn_h = 0;

  char status[256] = {0};
};

uint64_t now_ms() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void schedule_page_render(Viewer& v) {
  ++v.render_epoch;
  v.rendered_epoch = -1;
  v.rendered_full = false;
  v.pending_full_epoch = v.render_epoch;
  v.pending_full_at_ms = now_ms() + kPreviewRenderDelayMs;
  v.prefetched_epoch = -1;
}

void prefetch_adjacent_previews(Viewer& v, float preview_scale) {
  if (!v.doc.loaded() || v.prefetched_epoch == v.render_epoch) return;
  int n = v.doc.page_count();
  if (n <= 1) {
    v.prefetched_epoch = v.render_epoch;
    return;
  }
  preview_scale = std::max(kMinZoom, preview_scale);
  if (v.page > 0) v.doc.render(v.page - 1, preview_scale);
  if (v.page + 1 < n) v.doc.render(v.page + 1, preview_scale);
  v.prefetched_epoch = v.render_epoch;
}

// Fonts for text on the screen and in added notes: the first that has a
// character is used for it.
const std::vector<std::string> kTextFontPaths = {
    PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf",
    PDFVIEW_FONTS_DIR "/noto-sans-jp/NotoSansJP-Regular.otf",
    PDFVIEW_FONTS_DIR "/noto-sans-jp/NotoSansCJKjp-Regular.otf",
    PDFVIEW_FONTS_DIR "/stix/STIXTwoMath-Regular.otf",  // symbols
};
constexpr float kHighlightAlpha = 0.4f;
constexpr double kNoteFontSize = 14;  // of added text, in points
constexpr double kNoteLeading = 1.2 * kNoteFontSize;  // as PdfWriter has it
int g_ui_font_px = 16;  // size of Viewer::font

struct TextFont {
  bool loaded = false;
  std::map<uint32_t, uint16_t> glyphs;
  nanopdf::FontMetrics metrics;  // without the glyphs
  // For the UI, except for the first, which is Viewer::font, and for notes,
  // which have the size they will have on the page.
  lui_font_t* font[2] = {};
  int px[2] = {};
};

TextFont& text_font(size_t i) {
  static std::vector<TextFont> fonts(kTextFontPaths.size());
  TextFont& f = fonts[i];
  if (!f.loaded) {
    f.loaded = true;
    f.metrics = nanopdf::FontData::FromFile(kTextFontPaths[i]).metrics;
    f.glyphs.swap(f.metrics.char_to_glyph);
  }
  return f;
}

lui_font_t* sized_text_font(size_t i, bool note, int px) {
  TextFont& f = text_font(i);
  if (f.px[note] != px) {
    if (f.font[note]) lui_font_destroy(f.font[note]);
    f.font[note] = lui_font_create(kTextFontPaths[i].c_str(), px);
    f.px[note] = px;
  }
  return f.font[note];
}

// Call fn(font, text, length) for each part of the text with the same font.
// `first` is the first font; `note_px` is the size for a note, 0 for the UI.
template <typename Fn>
void for_font_runs(lui_font_t* first, const char* s, int len, Fn fn, int note_px = 0) {
  if (std::none_of(s, s + len, [](char c) { return (unsigned char)c >= 0x80; })) {
    fn(first, s, len);
    return;
  }
  int start = 0;
  size_t current = 0;
  auto finish = [&](int end) {
    if (end == start) return;
    lui_font_t* font = first;
    if (current) {
      lui_font_t* other =
          sized_text_font(current, note_px > 0, note_px > 0 ? note_px : g_ui_font_px);
      if (other) font = other;
    }
    fn(font, s + start, end - start);
    start = end;
  };
  for (int i = 0; i < len;) {
    const int at = i;
    const unsigned char lead = (unsigned char)s[i++];
    uint32_t c = lead < 0x80 ? lead : lead < 0xE0 ? lead & 0x1F : lead < 0xF0 ? lead & 0x0F : lead & 0x07;
    while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) c = c << 6 | ((unsigned char)s[i++] & 0x3F);
    size_t use = 0;
    if (c >= 0x80) {
      while (use < kTextFontPaths.size() && !text_font(use).glyphs.count(c)) ++use;
      if (use == kTextFontPaths.size()) use = 0;
    }
    if (use != current) {
      finish(at);
      current = use;
    }
  }
  finish(len);
}

int ui_text_width(lui_font_t* font, const char* s, int len) {
  int width = 0;
  for_font_runs(font, s, len, [&](lui_font_t* f, const char* part, int n) {
    width += lui_font_measure_text(f, part, n);
  });
  return width;
}

// Truncate @s with an ellipsis so it fits within @maxw pixels.
std::string fit_text(lui_font_t* f, const std::string& s, int maxw) {
  if (!f || maxw <= 0) return std::string();
  if (ui_text_width(f, s.c_str(), (int)s.size()) <= maxw) return s;
  const char* ell = "...";
  int ew = ui_text_width(f, ell, 3);
  int budget = maxw - ew;
  if (budget <= 0) return std::string();
  int len = (int)s.size();
  while (len > 0) {
    --len;  // step back to a UTF-8 boundary
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) --len;
    if (ui_text_width(f, s.c_str(), len) <= budget) break;
  }
  return s.substr(0, len) + ell;
}

void dump_surface_ppm(const lvg_surface_view_t* s, const char* path) {
  if (!s || !s->pixels || s->width <= 0 || s->height <= 0) return;
  FILE* f = std::fopen(path, "wb");
  if (!f) return;
  std::fprintf(f, "P6\n%d %d\n255\n", s->width, s->height);
  for (int y = 0; y < s->height; ++y) {
    const uint32_t* row = s->pixels + (size_t)y * s->stride;
    for (int x = 0; x < s->width; ++x) {
      uint32_t p = row[x];
      unsigned char rgb[3] = {(unsigned char)((p >> 16) & 0xFF),
                              (unsigned char)((p >> 8) & 0xFF),
                              (unsigned char)(p & 0xFF)};
      std::fwrite(rgb, 1, 3, f);
    }
  }
  std::fclose(f);
}

void dump_surface_ppm(const lvg_surface_t* s, const char* path) {
  const lvg_surface_view_t view = lvg_surface_as_view(s);
  dump_surface_ppm(&view, path);
}

// Lower-cased file extension (without the dot), e.g. "out.PNG" -> "png".
std::string file_ext_lower(const std::string& path) {
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return std::string();
  std::string ext = path.substr(dot + 1);
  for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
  return ext;
}

// Save a surface as PNG or JPG (chosen by @path extension; PNG default). The
// surface holds 0xAARRGGBB pixels with a row stride that may exceed width, so
// pack a tight RGB buffer first. Returns false on failure.
bool save_surface_image(const lvg_surface_view_t* s, const std::string& path) {
  if (!s || !s->pixels || s->width <= 0 || s->height <= 0) return false;
  const int w = s->width, h = s->height;
  std::vector<unsigned char> rgb((size_t)w * h * 3);
  for (int y = 0; y < h; ++y) {
    const uint32_t* row = s->pixels + (size_t)y * s->stride;
    unsigned char* dst = rgb.data() + (size_t)y * w * 3;
    for (int x = 0; x < w; ++x) {
      uint32_t p = row[x];
      dst[x * 3 + 0] = (unsigned char)((p >> 16) & 0xFF);
      dst[x * 3 + 1] = (unsigned char)((p >> 8) & 0xFF);
      dst[x * 3 + 2] = (unsigned char)(p & 0xFF);
    }
  }
  std::string ext = file_ext_lower(path);
  int ok;
  if (ext == "jpg" || ext == "jpeg")
    ok = stbi_write_jpg(path.c_str(), w, h, 3, rgb.data(), 90);
  else
    ok = stbi_write_png(path.c_str(), w, h, 3, rgb.data(), w * 3);
  return ok != 0;
}

// Scale all physical-pixel UI metrics by the display's DPI factor. Idempotent
// (always derived from the 1x base values), so it can be re-applied when the
// window moves to a monitor with a different scale. Headless 1x render paths
// never call it, so the metrics stay at their base values there.
void apply_ui_scale(float s) {
  if (s < 1.0f) s = 1.0f;
  g_ui_scale = s;
  auto sc = [&](int base) { return (int)(base * s + 0.5f); };
  kToolbarH = sc(kToolbarHBase);
  kPageMargin = sc(kPageMarginBase);
  kSidebarW = sc(kSidebarWBase);
  kRowH = sc(kRowHBase);
  kTabH = sc(kTabHBase);
  kThumbW = sc(kThumbWBase);
  kThumbImgH = sc(kThumbImgHBase);
  kThumbCellH = sc(kThumbCellHBase);
  kThumbMargin = sc(kThumbMarginBase);
  kRightW = sc(kRightWBase);
  kRevRowH = sc(kRevRowHBase);
}

// Scale a 1x-design pixel delta (scroll amounts, thresholds) by the UI scale.
int ui_px(float base) { return (int)(base * g_ui_scale + 0.5f); }

constexpr int kUiFontBase = 16;  // UI font size at 1x (physical px = base*scale)
const char* const kUiFontPath = PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf";

// Apply a UI scale: rescale metrics and (re)create the UI font at the matching
// size. Destroys @old on success; on font-load failure keeps @old. Returns the
// font to use.
lui_font_t* set_ui_scale(float s, lui_font_t* old) {
  if (s < 1.0f) s = 1.0f;
  apply_ui_scale(s);
  lui_font_t* f = lui_font_create(kUiFontPath, (int)(kUiFontBase * s + 0.5f));
  if (!f) return old;
  g_ui_font_px = (int)(kUiFontBase * s + 0.5f);
  if (old) lui_font_destroy(old);
  return f;
}

// Rotate an ARGB buffer by @rot degrees clockwise (0/90/180/270) into @dst.
void rotate_argb(const uint32_t* src, int sw, int sh, int rot,
                 std::vector<uint32_t>& dst, int* dw, int* dh) {
  if (rot == 90 || rot == 270) { *dw = sh; *dh = sw; } else { *dw = sw; *dh = sh; }
  dst.assign((size_t)(*dw) * (*dh), 0);
  for (int y = 0; y < sh; ++y) {
    const uint32_t* srow = src + (size_t)y * sw;
    for (int x = 0; x < sw; ++x) {
      int ox, oy;
      switch (rot) {
        case 90:  ox = sh - 1 - y; oy = x; break;
        case 180: ox = sw - 1 - x; oy = sh - 1 - y; break;
        case 270: ox = y; oy = sw - 1 - x; break;
        default:  ox = x; oy = y; break;
      }
      dst[(size_t)oy * (*dw) + ox] = srow[x];
    }
  }
}

// Let @draw draw in the box of @w by @h pixels at @x, @y, turned by @rot degrees
// clockwise. It gets a canvas and an upright box in it. Only text and images
// that fit in the box need this; lines can be turned by their points.
template <typename Draw>
void draw_turned(lvg_canvas_t* c, int x, int y, int w, int h, int rot, const Draw& draw) {
  if (rot == 0) {
    draw(c, x, y, w, h);
    return;
  }
  const lvg_surface_view_t under = lvg_canvas_view(c);
  const lvg_rect_t clip = lvg_canvas_get_clip(c);
  if (w <= 0 || h <= 0 || x >= clip.x + clip.width || y >= clip.y + clip.height || x + w <= clip.x ||
      y + h <= clip.y) {
    return;
  }
  // Turn back what is under the box, draw over that, and turn it again.
  std::vector<uint32_t> shown((size_t)w * h), upright;
  for (int row = std::max(0, -y); row < std::min(h, under.height - y); ++row) {
    const int from = std::max(0, -x), to = std::min(w, under.width - x);
    if (from >= to) break;
    const uint32_t* pixels = under.pixels + (size_t)(y + row) * under.stride + x;
    std::copy(pixels + from, pixels + to, shown.begin() + (size_t)row * w + from);
  }
  int uw = 0, uh = 0;
  rotate_argb(shown.data(), w, h, 360 - rot, upright, &uw, &uh);
  lvg_surface_view_t surface = lvg_surface_wrap(upright.data(), upright.size(), uw, uh, uw);
  lvg_canvas_t canvas = lvg_canvas_begin_view(&surface);
  draw(&canvas, 0, 0, uw, uh);
  rotate_argb(upright.data(), uw, uh, rot, shown, &w, &h);
  for (uint32_t& pixel : shown) pixel |= 0xFF000000u;
  surface = lvg_surface_wrap(shown.data(), shown.size(), w, h, w);
  lvg_canvas_draw_image(c, x, y, w, h, &surface, nullptr, LVG_IMAGE_FILTER_NEAREST);
}

// Ensure v.rot_surface holds @rp rotated by v.rotation; returns the surface to
// display (the original when rotation == 0). Cached by (page, rotation, scale).
const lvg_surface_view_t* rotated_surface(Viewer& v, const pdfview::RenderedPage* rp) {
  if (v.rotation == 0 || !rp || !rp->valid()) return rp ? &rp->surface : nullptr;
  if (v.rot_src != rp->argb.data() || v.rot_rotation != v.rotation) {
    int dw = 0, dh = 0;
    rotate_argb(rp->argb.data(), rp->width, rp->height, v.rotation, v.rot_argb,
                &dw, &dh);
    v.rot_surface = lvg_surface_wrap(v.rot_argb.data(), v.rot_argb.size(), dw, dh, dw);
    v.rot_rotation = v.rotation;
    v.rot_src = rp->argb.data();
  }
  return &v.rot_surface;
}

float fit_width_zoom(Viewer& v, int content_w) {
  double wpt = 0, hpt = 0;
  v.doc.page_size_points(v.page, &wpt, &hpt);
  if (v.rotation == 90 || v.rotation == 270) std::swap(wpt, hpt);  // displayed w
  if (wpt <= 0) return v.zoom;
  return clampf((float)((content_w - 2 * kPageMargin) / wpt), kMinZoom, kMaxZoom);
}

float fit_page_zoom(Viewer& v, int content_w, int content_h) {
  double wpt = 0, hpt = 0;
  v.doc.page_size_points(v.page, &wpt, &hpt);
  if (v.rotation == 90 || v.rotation == 270) std::swap(wpt, hpt);
  if (wpt <= 0 || hpt <= 0) return v.zoom;
  float zw = (float)((content_w - 2 * kPageMargin) / wpt);
  float zh = (float)((content_h - 2 * kPageMargin) / hpt);
  return clampf(std::min(zw, zh), kMinZoom, kMaxZoom);
}

// Find the best outline section title for the given page. Returns the deepest
// outline item at or before @page, or empty string.
std::string outline_title_for_page(const std::vector<pdfview::Bookmark>& bm, int page) {
  std::string best;
  for (const auto& b : bm) {
    if (b.page <= page && b.page >= 0) best = b.title;
  }
  return best;
}

void update_status(Viewer& v) {
  const char* star = (v.doc.loaded() && v.page < (int)v.bookmarks.size() &&
                      v.bookmarks[v.page])
                         ? "\xe2\x98\x85 "  // filled star
                         : "";
  int nannot = (int)(v.markups.size() + v.notes.size() + v.shapes.size() + v.ink_strokes.size() + v.freetexts.size() + v.image_stamps.size());
  // Current outline section.
  std::string section;
  if (v.doc.loaded()) section = outline_title_for_page(v.doc.outline(), v.page);
  if (section.size() > 40) section = section.substr(0, 37) + "...";
  const char* zmode = "";
  if (v.doc.loaded()) {
    if (v.fit_width) zmode = " \xe2\x86\x94";  // ↔ for fit-width
    else {
      double fp = fit_page_zoom(v, 800, 600);
      if (std::fabs(v.zoom - fp) < 0.001f) zmode = " \xe2\x86\x95";  // ↕ for fit-page
    }
  }
  // Current annotation mode indicator.
  const char* mode = "";
  if (v.shape_placing) {
    mode = v.shape_kind == Viewer::ShapeKind::Rectangle ? " [Rect]"
         : v.shape_kind == Viewer::ShapeKind::Oval ? " [Oval]"
         : v.shape_kind == Viewer::ShapeKind::Line ? " [Line]"
         : v.shape_kind == Viewer::ShapeKind::Arrow ? " [Arrow]"
         : " [Shape]";
  } else if (v.ink_drawing) mode = " [Ink]";
  else if (v.redact_mode) mode = " [Redact]";
  else if (v.note_placing) mode = " [Note]";
  else if (v.freetext_placing) mode = " [Text]";
  else if (v.stamp_placing) mode = " [Stamp]";
  std::snprintf(v.status, sizeof(v.status), "%s%s%s    %s%d / %d    %d%%%s    LightVG%s%s",
                v.title.empty() ? "(no document)" : v.title.c_str(),
                section.empty() ? "" : " > ",
                section.empty() ? "" : section.c_str(),
                star,
                v.doc.loaded() ? v.page + 1 : 0, v.doc.page_count(),
                (int)std::lround(v.zoom * 100.0f / (96.0f / 72.0f)),
                zmode,
                nannot > 0 ? "  \xe2\x9c\x8f" : "",
                mode);
}

// The sidebar is shown for any loaded document (thumbnails always apply); the
// outline tab is only useful when bookmarks exist.
int sidebar_width(Viewer& v) {
  return (v.show_sidebar && v.doc.loaded()) ? kSidebarW : 0;
}
bool has_outline(Viewer& v) {
  return v.doc.loaded() && !v.doc.outline().empty();
}
// Y at which the sidebar panel content (below the tab bar) begins.
int sidebar_panel_y() { return kToolbarH + kTabH; }

// Draw @len bytes of @text with the top of the line at @y. lightui's own
// function takes the baseline.
void draw_text_top(lvg_canvas_t* c, int x, int y, const char* text, int len,
                   lui_font_t* font, lvg_color_t color) {
  if (!font) return;
  const int baseline = y + lui_font_ascent(font);
  for_font_runs(font, text, len, [&](lui_font_t* f, const char* part, int n) {
    lui_canvas_draw_text(c, x, baseline, part, n, f, color);
    x += lui_font_measure_text(f, part, n);
  });
}

// The text of a note in its box (in pixels), as it will be on the saved page.
void draw_note_text(lvg_canvas_t* c, const Viewer::FreeTextAnno& note, int x, int y,
                    int w, int h, const char* cursor, lvg_color_t color) {
  const double scale = (w + h) / (note.w + note.h);
  const int px = std::max(1, (int)(kNoteFontSize * scale + 0.5));
  lui_font_t* font = sized_text_font(0, true, px);
  if (!font) return;
  for (size_t i = 0; i < std::max<size_t>(1, note.lines.size()); ++i) {
    std::string line = i < note.lines.size() ? note.lines[i] : "";
    if (i + 1 >= note.lines.size()) line += cursor;
    int at = x + (int)(2 * scale + 0.5);
    const int baseline = y + (int)((kNoteFontSize + 2 + i * kNoteLeading) * scale + 0.5);
    for_font_runs(font, line.c_str(), (int)line.size(),
                  [&](lui_font_t* f, const char* part, int n) {
      lui_canvas_draw_text(c, at, baseline, part, n, f, color);
      at += lui_font_measure_text(f, part, n);
    }, px);
  }
}

// The width in points of added text, as it will be in the saved file. The fonts
// on the screen have widths in whole pixels.
double note_text_width(const char* text, size_t size) {
  double width = 0;
  for (size_t i = 0; i < size;) {
    const unsigned char lead = (unsigned char)text[i++];
    uint32_t c = lead < 0x80 ? lead : lead < 0xE0 ? lead & 0x1F : lead < 0xF0 ? lead & 0x0F : lead & 0x07;
    while (i < size && ((unsigned char)text[i] & 0xC0) == 0x80) c = c << 6 | ((unsigned char)text[i++] & 0x3F);
    double advance = 0.5;
    for (size_t f = 0; f < kTextFontPaths.size(); ++f) {
      const TextFont& font = text_font(f);
      const auto glyph = font.glyphs.find(c);
      if (glyph == font.glyphs.end()) continue;
      const std::vector<int>& widths = font.metrics.glyph_widths;
      if (glyph->second < widths.size()) advance = widths[glyph->second] / 1000.0;
      break;
    }
    width += advance * kNoteFontSize;
  }
  return width;
}

// Break @text into lines of at most @width points.
std::vector<std::string> break_lines(const std::string& text, double width) {
  auto fits = [&](size_t from, size_t to) {
    while (to > from && text[to - 1] == ' ') --to;
    return note_text_width(text.c_str() + from, to - from) <= width;
  };
  // Chinese and Japanese can break anywhere, but not before these.
  static const std::string kNotFirst =
      "\u3001\u3002\uFF0C\uFF0E\uFF01\uFF1F\u30FB\uFF1A\uFF1B\u300D\u300F\uFF09\u3011\u3015\u3009\u300B\u30FC\u3005"
      "\u3041\u3043\u3045\u3047\u3049\u3063\u3083\u3085\u3087\u30A1\u30A3\u30A5\u30A7\u30A9\u30C3\u30E3\u30E5\u30E7";
  std::vector<std::string> lines;
  size_t start = 0, may_break = 0;
  bool wide_before = false;
  for (size_t at = 0; at < text.size();) {
    size_t next = at + 1;
    while (next < text.size() && ((unsigned char)text[next] & 0xC0) == 0x80) ++next;
    if (text[at] == '\n') {
      lines.push_back(text.substr(start, at - start));
      start = may_break = at = next;
      wide_before = false;
      continue;
    }
    // From U+2E80 on, except for Korean, which has spaces.
    const unsigned char lead = (unsigned char)text[at];
    const std::string character = text.substr(at, next - at);
    const bool wide = lead >= 0xE3 && !(lead >= 0xEA && lead <= 0xED);
    if (at > start && ((wide || wide_before) && kNotFirst.find(character) == std::string::npos &&
                       text[at] != ' ')) {
      may_break = at;
    } else if (at > start && text[at - 1] == ' ' && text[at] != ' ') {
      may_break = at;
    }
    if (at > start && !fits(start, next)) {
      const size_t end = may_break > start ? may_break : at;
      lines.push_back(text.substr(start, end - start));
      start = may_break = end;
    }
    wide_before = wide;
    at = next;
  }
  lines.push_back(text.substr(start));
  return lines;
}

// Break added text where the page ends, and make its box as large as it needs.
// Its top left corner, on the page as it is upright, stays where it is.
void lay_out_text(Viewer& v, Viewer::FreeTextAnno& note) {
  constexpr double kMargin = 4;
  double left, bottom, right, top;
  v.doc.page_box(note.page, &left, &bottom, &right, &top);
  const int turn = v.doc.page_rotation(note.page);
  double across = note.x - left, down = top - (note.y + note.h);
  if (turn == 90) across = note.y - bottom, down = note.x - left;
  if (turn == 180) across = right - (note.x + note.w), down = note.y - bottom;
  if (turn == 270) across = top - (note.y + note.h), down = right - (note.x + note.w);
  double page_w = right - left, page_h = top - bottom;
  if (turn % 180) std::swap(page_w, page_h);

  across = std::max(0.0, std::min(across, page_w - kMargin - 60));
  const double most = page_w - kMargin - across;
  note.lines = break_lines(note.text, most - 6);
  double w = std::min(200.0, most);
  for (const std::string& line : note.lines) {
    w = std::max(w, note_text_width(line.c_str(), line.size()) + 6);
  }
  w = std::min(w, most);
  const double h = std::max(30.0, kNoteFontSize + 8 + (note.lines.size() - 1) * kNoteLeading);
  down = std::max(0.0, std::min(down, page_h - kMargin - h));

  note.w = turn % 180 ? h : w;
  note.h = turn % 180 ? w : h;
  note.x = turn == 90 ? left + down : turn == 180 ? right - across - w
           : turn == 270 ? right - down - h : left + across;
  note.y = turn == 90 ? bottom + across : turn == 180 ? bottom + down
           : turn == 270 ? top - across - w : top - down - h;
}

void draw_outline_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H) {
  const int sb_w = kSidebarW;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  const std::vector<pdfview::Bookmark>& bm = v.doc.outline();
  // Draw bookmark filter box when active.
  int filter_h = 0;
  if (v.bookmark_filtering) {
    filter_h = lh + 8;
    lvg_canvas_fill_rect(c, 4, panel_y - filter_h, sb_w - 8, filter_h - 2,
                         LVG_COLOR_RGB(0x35, 0x3A, 0x40));
    std::string fb = "Filter: " + v.bookmark_filter + "_";
    draw_text_top(c, 8, panel_y - filter_h + 4, fb.c_str(),
                         (int)fb.size(), v.font, kAccent);
  }
  const int list_y = panel_y + filter_h;
  if (bm.empty()) {
    if (v.font) {
      const char* msg = "No bookmarks in this document";
      draw_text_top(c, 12, list_y + 10, msg, (int)std::strlen(msg),
                           v.font, kTextDim);
    }
    return;
  }
  // Initialize expanded state if needed.
  if (v.outline_expanded.size() != bm.size()) {
    v.outline_expanded.assign(bm.size(), true);
  }
  // Build visible list (skip children of collapsed items, apply filter).
  std::vector<int> visible;
  std::vector<int> depth_stack;
  for (size_t i = 0; i < bm.size(); ++i) {
    while (!depth_stack.empty() && bm[i].depth < bm[(size_t)depth_stack.back()].depth) {
      depth_stack.pop_back();
    }
    // Apply text filter.
    if (!v.bookmark_filter.empty()) {
      std::string t = bm[i].title;
      for (auto& c : t) c = (char)std::tolower((unsigned char)c);
      std::string f = v.bookmark_filter;
      for (auto& c : f) c = (char)std::tolower((unsigned char)c);
      if (t.find(f) == std::string::npos) {
        if (i < v.outline_expanded.size()) v.outline_expanded[i] = false;
        continue;
      }
    }
    bool visible_parent = true;
    for (int d : depth_stack) {
      if ((size_t)d >= v.outline_expanded.size() || !v.outline_expanded[(size_t)d]) {
        visible_parent = false; break;
      }
    }
    if (visible_parent) visible.push_back((int)i);
    if (i < v.outline_expanded.size() && v.outline_expanded[i]) {
      depth_stack.push_back((int)i);
    }
  }
  int nvis = (int)visible.size();
  int avail = std::max(0, H - list_y);
  v.sidebar_scroll =
      clampi(v.sidebar_scroll, 0, std::max(0, nvis * kRowH - avail));
  for (int vi = 0; vi < nvis; ++vi) {
    size_t i = (size_t)visible[vi];
    int ry = list_y + vi * kRowH - v.sidebar_scroll;
    if (ry + kRowH <= list_y || ry >= H) continue;
    const bool current = (bm[i].page == v.page);
    if (current) lvg_canvas_fill_rect(c, 0, ry, sb_w, kRowH, kSidebarSel);
    if (v.font) {
      // Check if this item has children (next item has greater depth).
      bool has_children = (i + 1 < bm.size() && bm[i + 1].depth > bm[i].depth);
      bool expanded = (i < v.outline_expanded.size() && v.outline_expanded[i]);
      const int indent = bm[i].depth * 14;
      int icon_w = has_children ? 14 : 0;
      const int tx = 12 + indent + icon_w;
      const int ty = ry + (kRowH - lh) / 2;
      // Draw +/- toggle.
      if (has_children && v.font) {
        const char* icon = expanded ? "\xe2\x96\xbc" : "\xe2\x96\xb6";  // ▼ / ▶
        draw_text_top(c, 12 + indent, ty, icon, 3, v.font, kTextDim);
      }
      int num_w = 0;
      char num[16] = {0};
      if (bm[i].page >= 0) {
        std::snprintf(num, sizeof(num), "%d", bm[i].page + 1);
        num_w = ui_text_width(v.font, num, (int)std::strlen(num));
        draw_text_top(c, sb_w - num_w - 12, ty, num,
                             (int)std::strlen(num), v.font, kTextDim);
      }
      std::string t = fit_text(v.font, bm[i].title, sb_w - tx - num_w - 24);
      draw_text_top(c, tx, ty, t.c_str(), (int)t.size(), v.font,
                           current ? kTextColor : kSidebarText);
    }
  }
}

void draw_thumb_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H) {
  const int sb_w = kSidebarW;
  const int n = v.doc.page_count();
  int avail = std::max(0, H - panel_y);
  v.thumb_scroll =
      clampi(v.thumb_scroll, 0, std::max(0, n * kThumbCellH - avail));
  const int area_w = sb_w - 2 * kThumbMargin;
  for (int i = 0; i < n; ++i) {
    int cy = panel_y + i * kThumbCellH - v.thumb_scroll;
    if (cy + kThumbCellH <= panel_y || cy >= H) continue;  // cull off-screen
    const bool current = (i == v.page);
    const bool bookmarked = (i < (int)v.bookmarks.size() && v.bookmarks[i]);
    // Background highlight for the current page.
    if (current) {
      lvg_canvas_fill_rect(c, 0, cy, sb_w, kThumbCellH,
                           LVG_COLOR_RGB(0x2A, 0x3A, 0x4A));
    }
    const pdfview::RenderedPage* tp = v.doc.render_thumbnail(i, kThumbW);
    if (tp && tp->valid()) {
      float s = std::min((float)area_w / tp->width,
                         (float)kThumbImgH / tp->height);
      int dw = std::max(1, (int)(tp->width * s));
      int dh = std::max(1, (int)(tp->height * s));
      int dx = kThumbMargin + (area_w - dw) / 2;
      int dy = cy + (kThumbImgH - dh) / 2;
      lvg_canvas_fill_rect(c, dx, dy, dw, dh, LVG_COLOR_WHITE);
      lvg_canvas_draw_image(c, dx, dy, dw, dh, &tp->surface, nullptr,
                            LVG_IMAGE_FILTER_BILINEAR);
      lvg_color_t bc = current ? kAccent : kToolbarLine;
      int t = current ? 3 : 1;
      lvg_canvas_fill_rect(c, dx - t, dy - t, dw + 2 * t, t, bc);
      lvg_canvas_fill_rect(c, dx - t, dy + dh, dw + 2 * t, t, bc);
      lvg_canvas_fill_rect(c, dx - t, dy - t, t, dh + 2 * t, bc);
      lvg_canvas_fill_rect(c, dx + dw, dy - t, t, dh + 2 * t, bc);
    }
    if (v.font) {
      char num[32];
      if (bookmarked) {
        std::snprintf(num, sizeof(num), "\xe2\x98\x85 %d", i + 1);
      } else {
        std::snprintf(num, sizeof(num), "%d", i + 1);
      }
      int nw = ui_text_width(v.font, num, (int)std::strlen(num));
      draw_text_top(c, (sb_w - nw) / 2, cy + kThumbImgH + 6, num,
                           (int)std::strlen(num), v.font,
                           current ? kTextColor : kTextDim);
    }
  }
}

void draw_tab(Viewer& v, lvg_canvas_t* c, int x, int w, int y, const char* label,
              bool active, bool enabled) {
  lvg_canvas_fill_rect(c, x, y, w, kTabH, active ? kTabActive : kTabInactive);
  if (active) lvg_canvas_fill_rect(c, x, y, w, 2, kAccent);
  if (v.font) {
    int lh = lui_font_line_height(v.font);
    int tw = ui_text_width(v.font, label, (int)std::strlen(label));
    lvg_color_t col = enabled ? (active ? kTextColor : kTextDim)
                              : LVG_COLOR_RGB(0x55, 0x59, 0x5E);
    draw_text_top(c, x + (w - tw) / 2, y + (kTabH - lh) / 2, label,
                         (int)std::strlen(label), v.font, col);
  }
}

void draw_marks_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H);
void draw_files_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H);
void load_embedded_files(Viewer& v);
void draw_text_panel(Viewer& v, lvg_canvas_t* c, int x0, int H);
void draw_search_panel(Viewer& v, lvg_canvas_t* c, int x0, int H);
void scroll_to_selected_annotation(Viewer& v, int content_h);
void draw_settings_panel(Viewer& v, lvg_canvas_t* c, int x0, int H);
std::vector<std::vector<nanopdf::TextQuad>> collect_matches(Viewer& v, int page,
                                                const std::string& q);
bool load_document(Viewer& v, lui_window_t* win, const char* path,
                   const std::string& password = "");
void draw_sidebar(Viewer& v, lvg_canvas_t* c, int H) {
  const int sb_w = kSidebarW;
  const int y0 = kToolbarH;
  const int h = std::max(0, H - kToolbarH);
  lvg_rect_t clip = lvg_rect_make(0, y0, sb_w, h);
  lvg_canvas_set_clip(c, &clip);
  lvg_canvas_fill_rect(c, 0, y0, sb_w, h, kSidebarBg);

  // Tab bar: Outline | Pages | Marks | Files.
  const int qw = sb_w / 4;
  draw_tab(v, c, qw * 0, qw, y0, "Outline", v.sidebar_mode == 0, true);
  draw_tab(v, c, qw * 1, qw, y0, "Pages", v.sidebar_mode == 1, true);
  int nm = (int)(v.markups.size() + v.notes.size() + v.shapes.size() +
                 v.ink_strokes.size() + v.freetexts.size() + v.image_stamps.size());
  char marks_label[32];
  if (nm > 0)
    std::snprintf(marks_label, sizeof(marks_label), "Marks(%d)", nm);
  else
    std::snprintf(marks_label, sizeof(marks_label), "Marks");
  draw_tab(v, c, qw * 2, qw, y0, marks_label, v.sidebar_mode == 2, nm > 0);
  int nf = (int)v.embedded_files.size();
  draw_tab(v, c, qw * 3, sb_w - qw * 3, y0, "Files",
           v.sidebar_mode == 3, nf > 0);

  const int panel_y = sidebar_panel_y();
  lvg_rect_t pclip = lvg_rect_make(0, panel_y, sb_w, std::max(0, H - panel_y));
  lvg_canvas_set_clip(c, &pclip);
  if (v.sidebar_mode == 0)
    draw_outline_panel(v, c, panel_y, H);
  else if (v.sidebar_mode == 1)
    draw_thumb_panel(v, c, panel_y, H);
  else if (v.sidebar_mode == 2)
    draw_marks_panel(v, c, panel_y, H);
  else
    draw_files_panel(v, c, panel_y, H);
  lvg_canvas_reset_clip(c);

  lvg_canvas_fill_rect(c, 0, panel_y - 1, sb_w, 1, kToolbarLine);  // tab sep
  lvg_canvas_fill_rect(c, sb_w - 1, y0, 1, h, kToolbarLine);       // divider
}

void draw_files_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H) {
  if (!v.embedded_files_loaded) load_embedded_files(v);
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  const int row_h = kRowH;
  int nfiles = (int)v.embedded_files.size();
  if (nfiles == 0) {
    if (v.font) {
      const char* msg = v.embedded_files_loaded ? "No embedded files" : "Loading...";
      draw_text_top(c, 12, panel_y + 10, msg, (int)std::strlen(msg),
                           v.font, kTextDim);
    }
    return;
  }
  int avail = std::max(0, H - panel_y);
  v.sidebar_scroll = clampi(v.sidebar_scroll, 0, std::max(0, nfiles * row_h - avail));
  for (int i = 0; i < nfiles; ++i) {
    int ry = panel_y + i * row_h - v.sidebar_scroll;
    if (ry + row_h <= panel_y || ry >= H) continue;
    const auto& f = v.embedded_files[i];
    if (v.font) {
      char buf[192];
      std::string sz;
      if (f.size >= 1048576) sz = std::to_string(f.size / 1048576) + " MB";
      else if (f.size >= 1024) sz = std::to_string(f.size / 1024) + " KB";
      else sz = std::to_string(f.size) + " B";
      std::snprintf(buf, sizeof(buf), "%s  (%s)", f.name.c_str(), sz.c_str());
      draw_text_top(c, 12, ry + (row_h - lh) / 2, buf,
                           (int)std::strlen(buf), v.font, kSidebarText);
    }
  }
}

void draw_marks_panel(Viewer& v, lvg_canvas_t* c, int panel_y, int H) {
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  const int row_h = kRowH;
  // Draw filter box if filtering is active.
  int fy = panel_y;
  if (v.bookmark_filtering) {
    lvg_canvas_fill_rect(c, 4, fy, kSidebarW - 8, lh + 6, LVG_COLOR_RGB(0x35, 0x3A, 0x40));
    std::string fb = "Filter: " + v.bookmark_filter + "_";
    draw_text_top(c, 8, fy + 3, fb.c_str(), (int)fb.size(), v.font, kAccent);
    fy += lh + 8;
  }
  int avail = std::max(0, H - fy);
  int total = (int)(v.markups.size() + v.notes.size() + v.shapes.size() + v.ink_strokes.size() + v.freetexts.size() + v.image_stamps.size());
  v.sidebar_scroll = clampi(v.sidebar_scroll, 0, std::max(0, total * row_h - avail));
  if (!v.font) return;
  if (total == 0) {
    const char* msg = v.bookmark_filtering ? "No matching annotations" : "No annotations yet";
    draw_text_top(c, 12, fy + 10, msg, (int)std::strlen(msg),
                         v.font, kTextDim);
    return;
  }
  int idx = 0;
  auto draw_row = [&](int idx, const char* label, int page, bool is_current,
                       lvg_color_t color) {
    // Apply text filter.
    if (v.bookmark_filtering && !v.bookmark_filter.empty()) {
      std::string f = v.bookmark_filter;
      for (auto& c : f) c = (char)std::tolower((unsigned char)c);
      std::string l = label;
      for (auto& c : l) c = (char)std::tolower((unsigned char)c);
      if (l.find(f) == std::string::npos) return;
    }
    int ry = fy + idx * row_h - v.sidebar_scroll;
    if (ry + row_h > fy && ry < H) {
      if (v.anno_sel == idx)
        lvg_canvas_fill_rect(c, 0, ry, kSidebarW, row_h, kSidebarSel);
      if ((color >> 24) > 0) {  // alpha > 0
        lvg_canvas_fill_rect(c, 8, ry + (row_h - 10) / 2, 10, 10, color);
      }
      char buf[128];
      std::snprintf(buf, sizeof(buf), "%s  p.%d", label, page + 1);
      lvg_color_t col = is_current ? kTextColor : kSidebarText;
      draw_text_top(c, 24, ry + (row_h - lh) / 2, buf,
                           (int)std::strlen(buf), v.font, col);
    }
  };
  for (const auto& m : v.markups) {
    const char* t = m.type == nanopdf::MarkupType::Underline ? "Underline"
                    : m.type == nanopdf::MarkupType::StrikeOut ? "StrikeOut"
                    : m.type == nanopdf::MarkupType::Squiggly ? "Squiggly"
                                                              : "Highlight";
    lvg_color_t mc = LVG_COLOR_ARGB(0xFF, (int)(m.r*255), (int)(m.g*255), (int)(m.b*255));
    draw_row(idx, t, m.page, m.page == v.page, mc);
    ++idx;
  }
  for (const auto& n : v.notes) {
    lvg_color_t nc = LVG_COLOR_RGB(0xFF, 0xC8, 0x40);
    draw_row(idx, "Note", n.page, n.page == v.page, nc);
    ++idx;
  }
  for (const auto& s : v.shapes) {
    const char* t = s.kind == Viewer::ShapeKind::Oval ? "Oval"
                    : s.kind == Viewer::ShapeKind::Line ? "Line"
                    : s.kind == Viewer::ShapeKind::Arrow ? "Arrow"
                                                         : "Rect";
    lvg_color_t sc = LVG_COLOR_ARGB(0xFF, (int)(s.r*255), (int)(s.g*255), (int)(s.b*255));
    draw_row(idx, t, s.page, s.page == v.page, sc);
    ++idx;
  }
  for (size_t i = 0; i < v.ink_strokes.size(); ++i) {
    const auto& ik = v.ink_strokes[i];
    lvg_color_t ic = LVG_COLOR_ARGB(0xFF, (int)(ik.r*255), (int)(ik.g*255), (int)(ik.b*255));
    draw_row(idx, "Ink", ik.page, ik.page == v.page, ic);
    ++idx;
  }
  for (const auto& ft : v.freetexts) {
    lvg_color_t fc = LVG_COLOR_ARGB(0xFF, (int)(ft.r*255), (int)(ft.g*255), (int)(ft.b*255));
    draw_row(idx, "Text", ft.page, ft.page == v.page, fc);
    ++idx;
  }
  for (size_t i = 0; i < v.image_stamps.size(); ++i) {
    lvg_color_t ic = LVG_COLOR_RGB(0x44, 0xAA, 0xFF);
    draw_row(idx, "Stamp", v.image_stamps[i].page, v.image_stamps[i].page == v.page, ic);
    ++idx;
  }
}

// ---- Right panel: document info / signatures / forms, and revisions --------

int right_width(Viewer& v) {
  return (v.right_panel != 0 && v.doc.loaded()) ? kRightW : 0;
}

const char* field_type_name(nanopdf::FieldType t) {
  switch (t) {
    case nanopdf::FieldType::Button: return "Button";
    case nanopdf::FieldType::Text: return "Text";
    case nanopdf::FieldType::Choice: return "Choice";
    case nanopdf::FieldType::Signature: return "Sig";
  }
  return "Field";
}

std::string value_to_string(const nanopdf::Value& val) {
  switch (val.type) {
    case nanopdf::Value::STRING: return val.str;
    case nanopdf::Value::NAME: return val.name;
    case nanopdf::Value::NUMBER: {
      char b[32];
      std::snprintf(b, sizeof(b), "%g", val.number);
      return b;
    }
    case nanopdf::Value::BOOLEAN: return val.boolean ? "true" : "false";
    default: return "";
  }
}

struct InfoLine {
  std::string text;
  bool header;
};

std::vector<InfoLine> build_info_lines(Viewer& v) {
  std::vector<InfoLine> L;
  const nanopdf::Pdf* pdf = v.doc.pdf();
  if (!pdf) return L;
  pdf->ensure_metadata_loaded();
  pdf->ensure_acro_form_loaded();
  // Populate catalog.signature_fields (non-const; mirrors validate_signature).
  const_cast<nanopdf::Pdf*>(pdf)->parse_signature_fields();
  const auto& cat = pdf->catalog;
  char buf[256];

  L.push_back({"Document", true});
  L.push_back({"File: " + v.title, false});
  // Compute file size.
  if (!v.doc.data().empty()) {
    size_t sz = v.doc.data().size();
    char szbuf[64];
    if (sz >= 1048576)
      std::snprintf(szbuf, sizeof(szbuf), "Size: %.1f MB", sz / 1048576.0);
    else if (sz >= 1024)
      std::snprintf(szbuf, sizeof(szbuf), "Size: %.0f KB", sz / 1024.0);
    else
      std::snprintf(szbuf, sizeof(szbuf), "Size: %zu B", sz);
    L.push_back({szbuf, false});
  }
  L.push_back({"Pages: " + std::to_string(v.doc.page_count()), false});
  double wpt = 0, hpt = 0;
  v.doc.page_size_points(v.page, &wpt, &hpt);
  std::snprintf(buf, sizeof(buf), "Page %d: %.0f x %.0f pt  (%.1f x %.1f in)",
                v.page + 1, wpt, hpt, wpt / 72.0, hpt / 72.0);
  L.push_back({buf, false});
  std::snprintf(buf, sizeof(buf), "PDF version: %d.%d", pdf->version_major,
                pdf->version_minor);
  L.push_back({buf, false});
  // Document statistics.
  {
    const nanopdf::TextPage* tp = v.doc.text_page(v.page);
    if (tp) {
      double l, b, r, t;
      v.doc.page_box(v.page, &l, &b, &r, &t);
      nanopdf::TextSelectionResult sel = tp->select_text_in_rect(l, b, r, t);
      if (!sel.text.empty()) {
        int chars = 0, words = 0;
        bool in_word = false;
        for (char ch : sel.text) {
          if ((ch & 0xC0) != 0x80) ++chars;
          if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
            in_word = false;
          } else if (!in_word) { ++words; in_word = true; }
        }
        std::snprintf(buf, sizeof(buf), "Page stats: %d chars, %d words", chars, words);
        L.push_back({buf, false});
      }
    }
  }
  // Annotation count per page.
  {
    int n_on_page = 0;
    for (const auto& m : v.markups) if (m.page == v.page) ++n_on_page;
    for (const auto& n : v.notes) if (n.page == v.page) ++n_on_page;
    for (const auto& s : v.shapes) if (s.page == v.page) ++n_on_page;
    for (const auto& ik : v.ink_strokes) if (ik.page == v.page) ++n_on_page;
    for (const auto& ft : v.freetexts) if (ft.page == v.page) ++n_on_page;
    for (const auto& is : v.image_stamps) if (is.page == v.page) ++n_on_page;
    if (n_on_page > 0) {
      std::snprintf(buf, sizeof(buf), "Annotations on page: %d", n_on_page);
      L.push_back({buf, false});
    }
    // Annotation stats by type across entire document.
    int nm = (int)v.markups.size(), nn = (int)v.notes.size();
    int ns = (int)v.shapes.size(), nk = (int)v.ink_strokes.size();
    int nf = (int)v.freetexts.size(), ni = (int)v.image_stamps.size();
    if (nm + nn + ns + nk + nf + ni > 0) {
      std::snprintf(buf, sizeof(buf), "Markup:%d Note:%d Shape:%d Ink:%d Text:%d Stamp:%d",
                    nm, nn, ns, nk, nf, ni);
      L.push_back({buf, false});
    }
  }
  const auto& di = cat.document_info;
  using pdfview::decode_pdf_text;
  if (!di.title.empty()) L.push_back({"Title: " + decode_pdf_text(di.title), false});
  if (!di.author.empty())
    L.push_back({"Author: " + decode_pdf_text(di.author), false});
  if (!di.creator.empty())
    L.push_back({"Creator: " + decode_pdf_text(di.creator), false});
  if (!di.producer.empty())
    L.push_back({"Producer: " + decode_pdf_text(di.producer), false});
  if (!di.creation_date.empty())
    L.push_back({"Created: " + di.creation_date, false});

  L.push_back({"", false});
  L.push_back(
      {"Signatures (" + std::to_string(cat.signature_fields.size()) + ")",
       true});
  for (const auto& s : cat.signature_fields) {
    L.push_back({std::string(s.is_signed ? "[signed] " : "[unsigned] ") +
                     (s.name.empty() ? "(unnamed)" : s.name),
                 false});
    if (!s.signing_reason.empty())
      L.push_back({"  reason: " + s.signing_reason, false});
    if (!s.signing_date.empty())
      L.push_back({"  date: " + s.signing_date, false});
    if (s.is_signed) {
      // Cryptographic verification via OpenSSL (signature math + ByteRange +
      // embedded RFC 3161 timestamp), not just digest integrity.
      pdfview::VerifyResult vr = pdfview::verify_signature(
          v.doc.data(), s.byte_range, s.signature_contents);
      L.push_back({std::string("  signature: ") +
                       (!vr.checked ? "unverifiable"
                                    : vr.signature_valid ? "VALID" : "INVALID"),
                   false});
      if (vr.covers_document)
        L.push_back({"  covers: whole document", false});
      if (!vr.signer.empty())
        L.push_back({"  signer: " + vr.signer, false});
      if (!vr.digest_algorithm.empty())
        L.push_back({"  digest: " + vr.digest_algorithm, false});
      if (!vr.signing_time.empty())
        L.push_back({"  signed: " + vr.signing_time, false});
      if (vr.has_timestamp) {
        L.push_back({"  timestamp: " + vr.timestamp_time, false});
        if (!vr.timestamp_authority.empty())
          L.push_back({"  TSA: " + vr.timestamp_authority, false});
      }
    }
  }

  L.push_back({"", false});
  L.push_back(
      {"Form fields (" + std::to_string(cat.form_fields.size()) + ")", true});
  for (const auto& f : cat.form_fields) {
    if (!f) continue;
    std::string nm = f->full_name.empty() ? f->partial_name : f->full_name;
    std::string val = value_to_string(f->field_value);
    std::string line = std::string(field_type_name(f->type)) + ": " + nm;
    if (!val.empty()) line += " = " + val;
    L.push_back({line, false});
  }
  return L;
}

void draw_info_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int w = kRightW;
  const int y0 = kToolbarH;
  std::vector<InfoLine> lines = build_info_lines(v);
  const int lh = v.font ? lui_font_line_height(v.font) : 16;
  const int row = lh + 8;
  int avail = std::max(0, H - y0);
  v.info_scroll =
      clampi(v.info_scroll, 0, std::max(0, (int)lines.size() * row - avail));
  if (!v.font) return;
  for (size_t i = 0; i < lines.size(); ++i) {
    int ry = y0 + 8 + (int)i * row - v.info_scroll;
    if (ry + row <= y0 || ry >= H) continue;
    const InfoLine& L = lines[i];
    if (L.text.empty()) continue;
    std::string t = fit_text(v.font, L.text, w - 24);
    draw_text_top(c, x0 + 12, ry, t.c_str(), (int)t.size(), v.font,
                         L.header ? kAccent : kSidebarText);
  }
}

void draw_revisions_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int w = kRightW;
  const int y0 = kToolbarH;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  int n = (int)v.revisions.size();
  int avail = std::max(0, H - y0);
  v.info_scroll =
      clampi(v.info_scroll, 0, std::max(0, (n + 1) * kRevRowH - avail));
  if (!v.font) return;
  // "Current document" pseudo-row at the top (rev_selected == -1).
  for (int i = -1; i < n; ++i) {
    int ry = y0 + (i + 1) * kRevRowH - v.info_scroll;
    if (ry + kRevRowH <= y0 || ry >= H) continue;
    bool sel = (v.rev_selected == i);
    if (sel) lvg_canvas_fill_rect(c, x0, ry, w, kRevRowH, kSidebarSel);
    char l1[160], l2[200];
    if (i < 0) {
      std::snprintf(l1, sizeof(l1), "Current document");
      l2[0] = '\0';
    } else {
      const auto& r = v.revisions[(size_t)i];
      std::snprintf(l1, sizeof(l1), "Revision %d  (%zu bytes)",
                    (int)r.revision_number, r.size_bytes);
      std::snprintf(l2, sizeof(l2), "+%zu  ~%zu  -%zu%s%s",
                    r.added_objects.size(), r.modified_objects.size(),
                    r.deleted_objects.size(),
                    r.signer_name.empty() ? "" : "  signed: ",
                    r.signer_name.c_str());
    }
    draw_text_top(c, x0 + 12, ry + 6, l1, (int)std::strlen(l1), v.font,
                         sel ? kTextColor : kSidebarText);
    if (l2[0])
      draw_text_top(c, x0 + 12, ry + 6 + lh + 2, l2,
                           (int)std::strlen(l2), v.font, kTextDim);
  }
}

void draw_debug_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int w = kRightW;
  const int y0 = kToolbarH;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  if (!v.font) return;
  int y = y0 + 8 - v.info_scroll;
  // Header.
  const char* hdr = v.debug_hits.empty()
                        ? "Debug: drag a region on the page"
                        : "Debug: region hits (click to dump)";
  draw_text_top(c, x0 + 12, y, hdr, (int)std::strlen(hdr), v.font,
                       kAccent);
  y += lh + 8;
  // Hit rows.
  for (size_t i = 0; i < v.debug_hits.size(); ++i) {
    int ry = y + (int)i * kRowH;
    if (ry + kRowH > y0 && ry < H) {
      if ((int)i == v.debug_sel)
        lvg_canvas_fill_rect(c, x0, ry - 4, w, kRowH, kSidebarSel);
      std::string t = fit_text(v.font, v.debug_hits[i].label, w - 24);
      draw_text_top(c, x0 + 12, ry, t.c_str(), (int)t.size(), v.font,
                           (int)i == v.debug_sel ? kTextColor : kSidebarText);
    }
  }
  y += (int)v.debug_hits.size() * kRowH + 10;
  // Object dump for the selected hit.
  if (!v.debug_dump.empty()) {
    lvg_canvas_fill_rect(c, x0 + 8, y - 5, w - 16, 1, kToolbarLine);
    size_t start = 0;
    while (start <= v.debug_dump.size()) {
      size_t nl = v.debug_dump.find('\n', start);
      std::string line = v.debug_dump.substr(
          start, nl == std::string::npos ? std::string::npos : nl - start);
      if (y + lh > y0 && y < H) {
        std::string t = fit_text(v.font, line, w - 20);
        draw_text_top(c, x0 + 10, y, t.c_str(), (int)t.size(), v.font,
                             kTextDim);
      }
      y += lh + 1;
      if (nl == std::string::npos) break;
      start = nl + 1;
    }
  }
  // Clamp scroll to content height.
  int total = (y - (y0 + 8 - v.info_scroll));
  v.info_scroll = clampi(v.info_scroll, 0, std::max(0, total - (H - y0)));
}

void draw_text_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int y0 = kToolbarH;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  if (!v.font) return;
  // Re-extract text if needed.
  if (v.extract_dirty && v.doc.loaded()) {
    const nanopdf::TextPage* tp = v.doc.text_page(v.page);
    if (tp) {
      double left, bottom, right, top;
      v.doc.page_box(v.page, &left, &bottom, &right, &top);
      nanopdf::TextSelectionResult sel = tp->select_text_in_rect(left, bottom, right, top);
      v.extract_text = sel.text;
    }
    v.extract_dirty = false;
  }
  // Search within extracted text.
  const char* hdr = v.extract_search_active
                        ? "Search text: "
                        : "Text Extraction  ·  Ctrl+Shift+C copy MD";
  draw_text_top(c, x0 + 12, y0 + 8, hdr, (int)std::strlen(hdr), v.font, kAccent);
  int hdr_h = lh + 16;
  if (v.extract_search_active) {
    std::string sb = "Search: " + v.extract_search + "_";
    draw_text_top(c, x0 + 80, y0 + 8, sb.c_str(), (int)sb.size(), v.font, kAccent);
    hdr_h = lh + 16;
  }
  int avail = std::max(0, H - y0 - hdr_h);
  int line_h = lh + 2;
  // Build visible lines (filtered by search).
  std::vector<std::string> lines;
  if (!v.extract_text.empty()) {
    size_t st = 0;
    while (st <= v.extract_text.size()) {
      size_t nl = v.extract_text.find('\n', st);
      std::string line = v.extract_text.substr(
          st, nl == std::string::npos ? std::string::npos : nl - st);
      if (!v.extract_search.empty()) {
        std::string lc = line;
        for (auto& c : lc) c = (char)std::tolower((unsigned char)c);
        std::string sc = v.extract_search;
        for (auto& c : sc) c = (char)std::tolower((unsigned char)c);
        if (lc.find(sc) == std::string::npos) { if (nl == std::string::npos) break; st = nl + 1; continue; }
      }
      lines.push_back(line);
      if (nl == std::string::npos) break;
      st = nl + 1;
    }
  }
  int nlines = (int)lines.size();
  int texth = nlines * line_h;
  v.info_scroll = clampi(v.info_scroll, 0, std::max(0, texth - avail));
  int y = y0 + hdr_h - v.info_scroll;
  if (!lines.empty()) {
    for (const auto& line : lines) {
      if (y + lh > y0 + hdr_h && y < H) {
        draw_text_top(c, x0 + 10, y, line.c_str(), (int)line.size(), v.font, kSidebarText);
      }
      y += line_h;
    }
  } else {
    const char* msg = v.extract_search.empty() ? "(no text on this page)" : "(no matching lines)";
    draw_text_top(c, x0 + 12, y0 + hdr_h + 8, msg, (int)std::strlen(msg),
                         v.font, kTextDim);
  }
}

void draw_search_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int y0 = kToolbarH;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  if (!v.font) return;
  const char* hdr = "Search Results";
  draw_text_top(c, x0 + 12, y0 + 8, hdr, (int)std::strlen(hdr), v.font, kAccent);
  const int hdr_h = lh + 16;
  int avail = std::max(0, H - y0 - hdr_h);
  int row_h = kRowH;
  if (!v.search_all_done && !v.query.empty()) {
    // Run multi-page search on first draw.
    v.all_match_pages.clear();
    v.all_match_texts.clear();
    int n = v.doc.page_count();
    for (int p = 0; p < n; ++p) {
      std::vector<std::vector<nanopdf::TextQuad>> m = collect_matches(v, p, v.query);
      if (!m.empty()) {
        const nanopdf::TextPage* tp = v.doc.text_page(p);
        if (tp) {
          double left, bottom, right, top;
          v.doc.page_box(p, &left, &bottom, &right, &top);
          nanopdf::TextSelectionResult sel =
              tp->select_text_in_rect(left, bottom, right, top);
          // Find the match snippet.
          size_t pos = 0;
          while ((pos = sel.text.find(v.query, pos)) != std::string::npos) {
            int start = (int)pos - 20;
            if (start < 0) start = 0;
            size_t len = (size_t)((int)pos + (int)v.query.size() + 30 - start);
            if (start + len > sel.text.size()) len = sel.text.size() - start;
            v.all_match_pages.push_back(p);
            v.all_match_texts.push_back(sel.text.substr((size_t)start, len));
            ++pos;
          }
        }
      }
    }
    v.search_all_done = true;
  }
  int total = (int)v.all_match_pages.size();
  v.info_scroll = clampi(v.info_scroll, 0, std::max(0, total * row_h - avail));
  for (int i = 0; i < total; ++i) {
    int ry = y0 + hdr_h + i * row_h - v.info_scroll;
    if (ry + row_h <= y0 || ry >= H) continue;
    char buf[256];
    std::string txt = v.all_match_texts[i];
    // Replace newlines with spaces for display.
    for (char& ch : txt) if (ch == '\n') ch = ' ';
    std::snprintf(buf, sizeof(buf), "p.%d: %s", v.all_match_pages[i] + 1,
                  txt.c_str());
    draw_text_top(c, x0 + 10, ry + (row_h - lh) / 2, buf,
                         (int)std::strlen(buf), v.font,
                         v.match_page == v.all_match_pages[i] ? kTextColor : kSidebarText);
  }
  if (total == 0 && !v.query.empty()) {
    const char* msg = "No matches found";
    draw_text_top(c, x0 + 12, y0 + hdr_h + 8, msg,
                         (int)std::strlen(msg), v.font, kTextDim);
  }
}

// Look up an annotation by marks panel index and return its color components.
// Returns true if found and sets r/g/b/alpha/has_color.
bool get_anno_color(const Viewer& v, int anno_sel, float& r, float& g, float& b,
                     float& alpha, bool& has_color) {
  if (anno_sel < 0) return false;
  int idx = 0;
  for (const auto& m : v.markups) {
    if (idx == anno_sel) { r = m.r; g = m.g; b = m.b; alpha = 1.0f; has_color = true; return true; } ++idx;
  }
  for (const auto& n : v.notes) { ++idx; }
  for (const auto& s : v.shapes) {
    if (idx == anno_sel) { r = s.r; g = s.g; b = s.b; alpha = s.alpha; has_color = true; return true; } ++idx;
  }
  for (const auto& ik : v.ink_strokes) {
    if (idx == anno_sel) { r = ik.r; g = ik.g; b = ik.b; alpha = ik.alpha; has_color = true; return true; } ++idx;
  }
  for (const auto& ft : v.freetexts) {
    if (idx == anno_sel) { r = ft.r; g = ft.g; b = ft.b; alpha = 1.0f; has_color = true; return true; } ++idx;
  }
  return false;
}

// Draw a small color swatch rectangle.
void draw_swatch(lvg_canvas_t* c, int x, int y, int w, int h, float r, float g, float b) {
  lvg_canvas_fill_rect(c, x, y, w, h, LVG_COLOR_ARGB(0xFF, (int)(r*255), (int)(g*255), (int)(b*255)));
  lvg_canvas_fill_rect(c, x, y, w, 1, LVG_COLOR_RGB(0x88, 0x88, 0x88));
  lvg_canvas_fill_rect(c, x, y + h - 1, w, 1, LVG_COLOR_RGB(0x88, 0x88, 0x88));
  lvg_canvas_fill_rect(c, x, y, 1, h, LVG_COLOR_RGB(0x88, 0x88, 0x88));
  lvg_canvas_fill_rect(c, x + w - 1, y, 1, h, LVG_COLOR_RGB(0x88, 0x88, 0x88));
}

void draw_settings_panel(Viewer& v, lvg_canvas_t* c, int x0, int H) {
  const int y0 = kToolbarH;
  const int lh = v.font ? lui_font_line_height(v.font) : 14;
  if (!v.font) return;
  // If an annotation is selected, show its properties instead of global settings.
  if (v.anno_sel >= 0) {
    float cr = 1, cg = 1, cb = 0, ca = 1;
    bool has_col = false;
    bool found = get_anno_color(v, v.anno_sel, cr, cg, cb, ca, has_col);
    if (found) {
      const char* hdr = "Annotation Properties";
      draw_text_top(c, x0 + 12, y0 + 8, hdr, (int)std::strlen(hdr), v.font, kAccent);
      int y = y0 + lh + 20;
      auto line = [&](const char* label, const char* val) {
        if (y + lh > y0 && y < H) {
          draw_text_top(c, x0 + 12, y, label, (int)std::strlen(label), v.font, kTextDim);
          draw_text_top(c, x0 + 120, y, val, (int)std::strlen(val), v.font, kTextColor);
        }
        y += lh + 4;
      };
      char col_str[32];
      std::snprintf(col_str, sizeof(col_str), "RGB(%.0f,%.0f,%.0f)", cr*255, cg*255, cb*255);
      line("Color:", col_str);
      // Color swatch.
      draw_swatch(c, x0 + 120, y - lh - 2, 30, 14, cr, cg, cb);
      char f[16]; std::snprintf(f, sizeof(f), "%.1f", ca);
      line("Alpha:", ca < 1.0f ? f : "1.0");
      // Show hint for editing.
      y += 8;
      if (y + lh * 3 < H) {
        const char* hint1 = "1-6: change color";
        const char* hint2 = ",.: adjust line width";
        const char* hint3 = "Delete: remove annotation";
        draw_text_top(c, x0 + 12, y, hint1, (int)std::strlen(hint1), v.font, kTextDim);
        y += lh + 2;
        draw_text_top(c, x0 + 12, y, hint2, (int)std::strlen(hint2), v.font, kTextDim);
        y += lh + 2;
        draw_text_top(c, x0 + 12, y, hint3, (int)std::strlen(hint3), v.font, kTextDim);
      }
      return;
    }
  }
  // Default: show global settings.
  const char* hdr = "Settings";
  draw_text_top(c, x0 + 12, y0 + 8, hdr, (int)std::strlen(hdr), v.font, kAccent);
  int y = y0 + lh + 20;
  auto line = [&](const char* label, const char* val) {
    if (y + lh > y0 && y < H) {
      draw_text_top(c, x0 + 12, y, label, (int)std::strlen(label), v.font, kTextDim);
      draw_text_top(c, x0 + 120, y, val, (int)std::strlen(val), v.font, kTextColor);
    }
    y += lh + 4;
  };
  line("Backend:", "LightVG");
  line("Continuous:", v.scroll_continuous ? "ON (9 toggle)" : "OFF");
  line("Pages:", std::to_string(v.doc.page_count()).c_str());
  line("Current:", std::to_string(v.page + 1).c_str());
  int nannot = (int)(v.markups.size() + v.notes.size() + v.shapes.size() +
                     v.ink_strokes.size() + v.freetexts.size() + v.image_stamps.size());
  line("Annotations:", std::to_string(nannot).c_str());
  line("Cache:", v.doc.page_count() > 0 ? "LRU (6 full, 80 thumb)" : "empty");
  line("Zoom:", (std::to_string((int)(v.zoom * 100.0 / (96.0 / 72.0))) + "%").c_str());
  line("Fit mode:", v.fit_width ? "Fit Width" : "Custom");
  line("Rotation:", (std::to_string(v.rotation) + "\xc2\xb0").c_str());
  line("FPS:", (std::to_string((int)v.current_fps) + " (" +
                std::to_string(v.doc.page_count() > 0 ? (int)(v.frame_count) : 0) + " frames)").c_str());
  // Show selected annotation color swatch if one is selected.
  if (v.anno_sel >= 0) {
    float cr2, cg2, cb2, ca2; bool hc2;
    if (get_anno_color(v, v.anno_sel, cr2, cg2, cb2, ca2, hc2) && hc2) {
      y += 8;
      {
        std::string sel_str = "anno #" + std::to_string(v.anno_sel);
        line("Selected:", sel_str.c_str());
      }
      draw_swatch(c, x0 + 120, y - lh - 2, 30, 14, cr2, cg2, cb2);
    }
  }
}

void draw_right_panel(Viewer& v, lvg_canvas_t* c, int W, int H) {
  const int w = kRightW;
  const int x0 = W - w;
  const int y0 = kToolbarH;
  lvg_rect_t clip = lvg_rect_make(x0, y0, w, std::max(0, H - y0));
  lvg_canvas_set_clip(c, &clip);
  lvg_canvas_fill_rect(c, x0, y0, w, std::max(0, H - y0), kSidebarBg);
  if (v.right_panel == 1)
    draw_info_panel(v, c, x0, H);
  else if (v.right_panel == 2)
    draw_revisions_panel(v, c, x0, H);
  else if (v.right_panel == 3)
    draw_debug_panel(v, c, x0, H);
   else if (v.right_panel == 4)
     draw_text_panel(v, c, x0, H);
   else if (v.right_panel == 5)
     draw_search_panel(v, c, x0, H);
   else if (v.right_panel == 6)
     draw_settings_panel(v, c, x0, H);
  lvg_canvas_reset_clip(c);
  lvg_canvas_fill_rect(c, x0, y0, 1, std::max(0, H - y0), kToolbarLine);
}

// Build a Before-vs-After diff image: light gray = unchanged, green = added
// (ink only in After), red = removed (ink only in Before), blue = changed.
void build_diff(const pdfview::RenderedPage& after,
                const pdfview::RenderedPage& before, pdfview::RenderedPage* out) {
  int w = std::min(after.width, before.width);
  int h = std::min(after.height, before.height);
  out->page_index = after.page_index;
  out->scale = after.scale;
  out->width = w;
  out->height = h;
  if (w <= 0 || h <= 0) {
    out->argb.clear();
    return;
  }
  out->argb.assign((size_t)w * (size_t)h, 0);
  auto lum = [](uint32_t p) -> int {
    int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
    return (r * 30 + g * 59 + b * 11) / 100;
  };
  for (int y = 0; y < h; ++y) {
    const uint32_t* ar = after.argb.data() + (size_t)y * after.width;
    const uint32_t* br = before.argb.data() + (size_t)y * before.width;
    uint32_t* o = out->argb.data() + (size_t)y * w;
    for (int x = 0; x < w; ++x) {
      int la = lum(ar[x]), lb = lum(br[x]);
      bool ai = la < 200, bi = lb < 200;  // "ink" = darker than near-white
      if (ai == bi && std::abs(la - lb) < 24) {
        int g = 200 + la * 55 / 255;  // unchanged -> light gray
        o[x] = LVG_COLOR_ARGB(0xFF, g, g, g);
      } else if (ai && !bi) {
        o[x] = LVG_COLOR_RGB(0x1C, 0x88, 0x30);  // added
      } else if (!ai && bi) {
        o[x] = LVG_COLOR_RGB(0xC8, 0x28, 0x28);  // removed
      } else {
        o[x] = LVG_COLOR_RGB(0x20, 0x68, 0xC8);  // changed
      }
    }
  }
  out->surface = lvg_surface_wrap(out->argb.data(), out->argb.size(), w, h, w);
}

// Render the Before (revision snapshot) of the current page and its diff vs the
// current render @after, caching by (revision, page, scale).
void ensure_rev_render(Viewer& v, const pdfview::RenderedPage* after) {
  if (v.rev_selected < 0 || v.rev_selected >= (int)v.revisions.size()) return;
  if (!after || !after->valid()) return;
  if (v.rev_cache_key == v.rev_selected && v.rev_cache_page == v.page &&
      std::fabs(v.rev_cache_scale - after->scale) < 1e-3f && v.rev_page.valid())
    return;  // cached
  size_t end = v.revisions[(size_t)v.rev_selected].end_offset;
  const std::vector<uint8_t>& data = v.doc.data();
  if (end == 0 || end > data.size()) return;
  nanopdf::Pdf rev_pdf;
  rev_pdf.password = v.doc.password();
  if (!nanopdf::parse_from_memory(data.data(), end, &rev_pdf)) return;
  rev_pdf.load_document_structure();
  if (v.page >= (int)rev_pdf.catalog.pages.size()) {
    v.rev_page.width = 0;
    return;
  }
  if (v.doc.render_external(rev_pdf, v.page, after->scale, &v.rev_page)) {
    build_diff(*after, v.rev_page, &v.diff_page);
    v.rev_cache_key = v.rev_selected;
    v.rev_cache_page = v.page;
    v.rev_cache_scale = after->scale;
  }
}

// Defined below; used by draw() for highlight placement.
void map_quad_to_screen(Viewer& v, const nanopdf::TextQuad& q, int* sx, int* sy,
                        int* sw, int* sh);
void pdf_to_screen(Viewer& v, double gx, double gy, int* sx, int* sy);
// Whether this widget of a form field is on the page: the fields do not say.
bool is_on_page(const nanopdf::Pdf& pdf, int page, const nanopdf::WidgetAnnotation& widget) {
  if (page < 0 || page >= (int)pdf.catalog.pages.size() || widget.rect.size() < 4) return false;
  for (const auto& a : pdf.catalog.pages[page].annotations) {
    if (a && a->type == nanopdf::AnnotationType::Widget && a->rect == widget.rect) return true;
  }
  return false;
}

void draw_annotations(Viewer& v, lvg_canvas_t* c, bool on_screen);
void draw_redactions(Viewer& v, lvg_canvas_t* c, bool outlined);

int utf8_char_count(const std::string& s);
void open_password_prompt(Viewer& v, const std::string& path, bool wrong);

void draw_password_prompt(Viewer& v, lvg_canvas_t* c, int W, int H) {
  lvg_canvas_fill_rect(c, 0, 0, W, H, LVG_COLOR_ARGB(0xA0, 0x00, 0x00, 0x00));
  if (!v.font) return;
  const int lh = lui_font_line_height(v.font);
  const int pad = ui_px(20);
  const int gap = ui_px(12);
  const int row = lh + ui_px(14);  // height of the field and the buttons
  const int bw = std::min(ui_px(420), W - ui_px(20));
  const int bh = pad * 2 + lh * 3 + row * 2 + gap * 4;
  const int bx = (W - bw) / 2;
  const int by = std::max(0, (H - bh) / 2);
  const int inner = bw - pad * 2;
  auto text = [&](int x, int y, const std::string& s, lvg_color_t color) {
    draw_text_top(c, x, y, s.c_str(), (int)s.size(), v.font, color);
  };
  auto width = [&](const std::string& s) {
    return ui_text_width(v.font, s.c_str(), (int)s.size());
  };
  lvg_canvas_fill_rect(c, bx, by, bw, bh, kToolbarColor);
  lvg_canvas_fill_rect(c, bx, by, bw, ui_px(2), kAccent);

  int y = by + pad;
  text(bx + pad, y, "Password required", kTextColor);
  y += lh + gap;
  const std::string name =
      v.password_path.substr(v.password_path.find_last_of('/') + 1);
  text(bx + pad, y, fit_text(v.font, name, inner), kTextDim);
  y += lh + gap;

  // The field shows one star per character, the last ones if they don't fit.
  lvg_canvas_fill_rect(c, bx + pad, y, inner, row, kAccent);
  lvg_canvas_fill_rect(c, bx + pad + 1, y + 1, inner - 2, row - 2, kBgColor);
  std::string stars((size_t)utf8_char_count(v.password_buf), '*');
  while (!stars.empty() && width(stars) > inner - ui_px(20)) stars.pop_back();
  const int ty = y + (row - lh) / 2;
  text(bx + pad + ui_px(8), ty, stars, kTextColor);
  lvg_canvas_fill_rect(c, bx + pad + ui_px(9) + width(stars), ty, ui_px(1), lh,
                       kTextColor);
  y += row + gap;
  if (v.password_wrong) {
    text(bx + pad, y, "Wrong password. Try again.",
         LVG_COLOR_RGB(0xFF, 0x7B, 0x72));
  }
  y += lh + gap;

  auto button = [&](int x, int w, const char* label, lvg_color_t fill) {
    const lvg_rect_t r = lvg_rect_make(x, y, w, row);
    const bool hover = v.mouse_x >= x && v.mouse_x < x + w && v.mouse_y >= y &&
                       v.mouse_y < y + row;
    lvg_canvas_fill_rect(c, x, y, w, row, hover ? kAccent : fill);
    text(x + (w - width(label)) / 2, y + (row - lh) / 2, label, kTextColor);
    return r;
  };
  const int btn_w = ui_px(90);
  const int right = bx + bw - pad;
  v.password_open_btn = button(right - btn_w, btn_w, "Open", kSidebarSel);
  v.password_cancel_btn =
      button(right - btn_w * 2 - ui_px(10), btn_w, "Cancel", kToolbarLine);
}

void draw(Viewer& v, lvg_surface_t* surf) {
  lvg_canvas_t c = lvg_canvas_begin(surf);
  lvg_canvas_clear(&c, kBgColor);

  const int W = surf->width;
  const int H = surf->height;
  const int tool_h = v.reading_mode ? 0 : kToolbarH;
  const int content_x = v.reading_mode ? 0 : sidebar_width(v);
  const int right_w = (!v.reading_mode) ? right_width(v) : 0;
  const int content_w = std::max(0, W - content_x - right_w);
  const int content_y = tool_h;
  const int content_h = std::max(0, H - tool_h);
  const uint64_t now = now_ms();

  if (v.doc.loaded()) {
    if (v.fit_width) {
      const float fitted = fit_width_zoom(v, content_w);
      if (std::fabs(fitted - v.zoom) > 0.001f) {
        v.zoom = fitted;
        if (v.rendered_epoch == v.render_epoch) schedule_page_render(v);
      }
    }

    float preview_scale = std::max(kMinZoom, v.zoom * kPreviewScale);
    const pdfview::RenderedPage* rp = nullptr;

    if (v.rendered_epoch != v.render_epoch) {
      // Fresh state change: draw a low-res preview first.
      rp = v.doc.render(v.page, preview_scale);
      if (rp && rp->valid()) {
        v.rendered_epoch = v.render_epoch;
        v.rendered_full = false;
        v.pending_full_epoch = (std::fabs(preview_scale - v.zoom) < 0.0005f)
                                  ? -1
                                  : v.render_epoch;
        v.pending_full_at_ms = (v.pending_full_epoch == v.render_epoch)
                                   ? now + kPreviewRenderDelayMs
                                   : 0;
      }
    } else if (v.pending_full_epoch == v.render_epoch &&
               v.pending_full_at_ms <= now && !v.rendered_full) {
      // Deferred full render for better perceived responsiveness.
      const pdfview::RenderedPage* full = v.doc.render(v.page, v.zoom);
      if (full && full->valid()) {
        rp = full;
        v.rendered_full = true;
        v.pending_full_epoch = -1;
        v.pending_full_at_ms = 0;
      }
    }

    if (!rp || !rp->valid()) {
      // If we just rendered full but it failed, keep the current preview.
      float fallback = v.rendered_full ? v.zoom : preview_scale;
      rp = v.doc.render(v.page, fallback);
    }

    // Scroll to selected annotation if selection changed.
    if (v.anno_sel != v.anno_sel_last && v.rendered_full && !v.scroll_continuous) {
      scroll_to_selected_annotation(v, content_h);
      v.anno_sel_last = v.anno_sel;
      // Schedule another render with the new scroll position.
      if (v.rendered_epoch == v.render_epoch) {
        v.rendered_epoch = -1;  // force re-render
        v.rendered_full = false;
        v.pending_full_epoch = -1;
      }
    }
    if (rp && rp->valid()) {
      // In continuous scroll mode, only render visible pages.
      if (v.scroll_continuous) {
        int n = v.doc.page_count();
        double gap = 12.0;
        for (int pi = 0; pi < n; ++pi) {
          double pw = 0, ph = 0;
          v.doc.page_size_points(pi, &pw, &ph);
          if (v.rotation == 90 || v.rotation == 270) std::swap(pw, ph);
          float pz = v.fit_width ? fit_width_zoom(v, content_w) : v.zoom;
          float rs = std::max(kMinZoom, pz);
          double page_h = ph * rs;
          double page_top = pi * (gap + 0); // rough estimate; actual calc in render loop
          (void)page_top;
          // Only render if page is potentially visible.
          // We'll let the render loop do precise culling.
        }
        // Just render the visible pages during the main draw loop below.
        v.prefetched_epoch = v.render_epoch;
      } else {
        prefetch_adjacent_previews(v, preview_scale);
      }
      if (v.rendered_epoch != v.render_epoch) {
        v.rendered_epoch = v.render_epoch;
        v.rendered_full = (rp->scale >= v.zoom - 1e-4f);
      }
      if (!v.rendered_full && v.pending_full_epoch == v.render_epoch) {
        v.pending_full_at_ms = now + kPreviewRenderDelayMs;
      }
    }

    // Revision view: render the Before snapshot + diff when a revision is picked.
    bool rev_view = (v.right_panel == 2 && v.rev_selected >= 0);
    if (rev_view) ensure_rev_render(v, rp);
    const pdfview::RenderedPage* show = rp;
    if (rev_view && v.rev_mode == 1 && v.rev_page.valid())
      show = &v.rev_page;
    else if (rev_view && v.rev_mode == 2 && v.diff_page.valid())
      show = &v.diff_page;

    if (v.scroll_continuous && v.doc.loaded()) {
      // Continuous scroll: render all visible pages stacked vertically.
      int n = v.doc.page_count();
      double page_gap = ui_px(12);
      double total_h = 0;
      std::vector<double> page_ys;  // top Y of each page in continuous space
      for (int pi = 0; pi < n; ++pi) {
        page_ys.push_back(total_h);
        double pw = 0, ph = 0;
        v.doc.page_size_points(pi, &pw, &ph);
        if (v.rotation == 90 || v.rotation == 270) std::swap(pw, ph);
        float pzoom = v.fit_width ? fit_width_zoom(v, content_w) : v.zoom;
        float rs = std::max(kMinZoom, pzoom);
        double page_disp_h = ph * rs;
        total_h += page_disp_h + page_gap;
      }
      if (total_h <= content_h) total_h = content_h + 1;
      int max_scroll = (int)(total_h - content_h);
      v.scroll_y = clampi(v.scroll_y, 0, max_scroll);
      // Determine current page based on scroll position.
      int new_cur_page = 0;
      for (int pi = 0; pi < n; ++pi) {
        double pw2 = 0, ph2 = 0;
        v.doc.page_size_points(pi, &pw2, &ph2);
        if (v.rotation == 90 || v.rotation == 270) std::swap(pw2, ph2);
        float pzoom2 = v.fit_width ? fit_width_zoom(v, content_w) : v.zoom;
        double page_top2 = page_ys[pi] - v.scroll_y;
        if (page_top2 < content_h / 2) new_cur_page = pi;
      }
      v.page = new_cur_page;
      lvg_rect_t clip = lvg_rect_make(content_x, content_y, content_w, content_h);
      lvg_canvas_set_clip(&c, &clip);
      for (int pi = 0; pi < n; ++pi) {
        double pw = 0, ph = 0;
        v.doc.page_size_points(pi, &pw, &ph);
        if (v.rotation == 90 || v.rotation == 270) std::swap(pw, ph);
        float pzoom = (v.fit_width && pi != v.page) ? fit_width_zoom(v, content_w) : v.zoom;
        float rs = std::max(kMinZoom, pzoom);
        const pdfview::RenderedPage* prp = v.doc.render(pi, rs);
        if (!prp || !prp->valid()) continue;
        const lvg_surface_view_t* pdisp = rotated_surface(v, prp);
        double pw_disp = pdisp->width, ph_disp = pdisp->height;
        double page_top = page_ys[pi] - v.scroll_y;
        double page_bot = page_top + ph_disp;
        if (page_bot < content_y || page_top > content_y + content_h) continue; // culled
        int px = content_x + (content_w - (int)pw_disp) / 2;
        int py = content_y + (int)page_top;
        v.page_px = px;
        v.page_py = py;
        v.page_scale = rs;
        int shadow = ui_px(4);
        lvg_canvas_fill_rect(&c, px + shadow, py + shadow, (int)pw_disp, (int)ph_disp, kPageShadow);
        lvg_canvas_draw_image(&c, px, py, (int)pw_disp, (int)ph_disp, pdisp, nullptr, LVG_IMAGE_FILTER_BILINEAR);
        // Draw page annotations (simplified - just markups for now).
        for (const auto& m : v.markups) {
          if (m.page != pi) continue;
          for (const auto& q : m.quads) {
            int sx, sy, sw, sh;
            map_quad_to_screen(v, q, &sx, &sy, &sw, &sh);
            lvg_canvas_fill_rect(&c, sx, sy, sw, sh, LVG_COLOR_ARGB(0x66, 0xFF, 0xE0, 0x00));
          }
        }
      }
      lvg_canvas_reset_clip(&c);
    } else if (rp && rp->valid() && show && show->valid()) {
      const lvg_surface_view_t* disp = rotated_surface(v, show);
      const int pw = disp->width;   // displayed (post-rotation) dimensions
      const int ph = disp->height;

      const int max_sx = std::max(0, pw - content_w);
      const int max_sy = std::max(0, ph - content_h);
      v.scroll_x = clampi(v.scroll_x, 0, max_sx);
      v.scroll_y = clampi(v.scroll_y, 0, max_sy);

      const int px = (pw <= content_w) ? content_x + (content_w - pw) / 2
                                       : content_x - v.scroll_x;
      const int py = (ph <= content_h) ? content_y + (content_h - ph) / 2
                                       : content_y - v.scroll_y;
      v.page_px = px;
      v.page_py = py;
      v.page_scale = rp->scale;

      lvg_rect_t clip = lvg_rect_make(content_x, content_y, content_w, content_h);
      lvg_canvas_set_clip(&c, &clip);
      const int shadow = ui_px(4);  // drop-shadow offset
      lvg_canvas_fill_rect(&c, px + shadow, py + shadow, pw, ph, kPageShadow);
      lvg_canvas_draw_image(&c, px, py, pw, ph, disp, nullptr,
                            LVG_IMAGE_FILTER_BILINEAR);

      if (show == rp) {  // overlays apply to the normal (after) view only
        // Form field highlights + values.
        {
          const nanopdf::Pdf* pdf = v.doc.pdf();
          if (pdf && !pdf->catalog.form_fields.empty()) {
            for (const auto& f : pdf->catalog.form_fields) {
              if (!f || f->widgets.empty()) continue;
              const auto& w = f->widgets[0];
              if (!is_on_page(*pdf, v.page, *w)) continue;
              int sx1, sy1, sx2, sy2;
              pdf_to_screen(v, w->rect[0], w->rect[1], &sx1, &sy1);
              pdf_to_screen(v, w->rect[2], w->rect[3], &sx2, &sy2);
              int fx = std::min(sx1, sx2), fy = std::min(sy1, sy2);
              int fw = std::abs(sx2 - sx1), fh = std::abs(sy2 - sy1);
              if (fw < 2 || fh < 2) continue;
              lvg_color_t field_col = LVG_COLOR_ARGB(0x33, 0x4A, 0x9E, 0xFF);
              lvg_canvas_fill_rect(&c, fx, fy, fw, fh, field_col);
              lvg_canvas_fill_rect(&c, fx, fy, fw, 1, kAccent);
              lvg_canvas_fill_rect(&c, fx, fy + fh - 1, fw, 1, kAccent);
              lvg_canvas_fill_rect(&c, fx, fy, 1, fh, kAccent);
              lvg_canvas_fill_rect(&c, fx + fw - 1, fy, 1, fh, kAccent);
            }
          }
        }
        draw_annotations(v, &c, true);
        draw_redactions(v, &c, v.redact_mode);
        // Highlight the annotation selected in the marks panel.
        if (v.anno_sel >= 0) {
          int idx = 0;
          for (const auto& m : v.markups) {
            if (idx == v.anno_sel && m.page == v.page) {
              for (const auto& q : m.quads) {
                int sx, sy, sw, sh;
                map_quad_to_screen(v, q, &sx, &sy, &sw, &sh);
                lvg_canvas_fill_rect(&c, sx - 2, sy - 2, sw + 4, sh + 4,
                                     LVG_COLOR_ARGB(0x88, 0x4A, 0x9E, 0xFF));
              }
              break;
            }
            ++idx;
          }
          if (idx <= v.anno_sel) {
            for (const auto& n : v.notes) {
              if (idx == v.anno_sel && n.page == v.page) {
                int nx, ny;
                pdf_to_screen(v, n.x, n.y, &nx, &ny);
                int sz = std::max(16, ui_px(16));
                lvg_canvas_fill_rect(&c, nx - 2, ny - sz - 2, sz + 4, sz + 4,
                                     LVG_COLOR_ARGB(0x88, 0x4A, 0x9E, 0xFF));
                break;
              }
              ++idx;
            }
          }
          if (idx <= v.anno_sel) {
            for (const auto& s : v.shapes) {
              if (idx == v.anno_sel && s.page == v.page) {
                int sx1, sy1, sx2, sy2;
                pdf_to_screen(v, s.x1, s.y1, &sx1, &sy1);
                pdf_to_screen(v, s.x2, s.y2, &sx2, &sy2);
                int rx = std::min(sx1, sx2) - 2, ry = std::min(sy1, sy2) - 2;
                int rw = std::abs(sx2 - sx1) + 4, rh = std::abs(sy2 - sy1) + 4;
                lvg_canvas_fill_rect(&c, rx, ry, rw, rh,
                                     LVG_COLOR_ARGB(0x88, 0x4A, 0x9E, 0xFF));
                break;
              }
              ++idx;
            }
          }
        }
        // Sticky-note markers.
        for (size_t i = 0; i < v.notes.size(); ++i) {
          if (v.notes[i].page != v.page) continue;
          int nx, ny;
          pdf_to_screen(v, v.notes[i].x, v.notes[i].y, &nx, &ny);
          const int sz = ui_px(16);
          const bool editing = v.note_typing && i == v.notes.size() - 1;
          lvg_canvas_fill_rect(&c, nx, ny - sz, sz, sz,
                               LVG_COLOR_RGB(0xFF, 0xC8, 0x40));
          lvg_canvas_fill_rect(&c, nx, ny - sz, sz, ui_px(2),
                               LVG_COLOR_RGB(0xB0, 0x80, 0x00));
          if (editing && v.font) {  // show the in-progress note text
            std::string t = v.notes[i].text + "_";
            draw_text_top(&c, nx + sz + ui_px(4), ny - sz, t.c_str(),
                                 (int)t.size(), v.font, kAccent);
          }
        }
        // Search-match highlights.
        if (v.match_page == v.page) {
          for (size_t i = 0; i < v.match_quads.size(); ++i) {
            for (const nanopdf::TextQuad& quad : v.match_quads[i]) {
              int sx, sy, sw, sh;
              map_quad_to_screen(v, quad, &sx, &sy, &sw, &sh);
              lvg_canvas_fill_rect(&c, sx, sy, sw, sh,
                                   (int)i == v.match_index ? kMatchCur : kMatchHi);
            }
          }
        }
        // Finalized text selection.
        if (v.sel_page == v.page) {
          for (const auto& q : v.sel_quads) {
            int sx, sy, sw, sh;
            map_quad_to_screen(v, q, &sx, &sy, &sw, &sh);
            lvg_canvas_fill_rect(&c, sx, sy, sw, sh, kSelHi);
          }
        }
        // Live drag rectangle.
        if (v.selecting) {
          int x0 = std::min(v.sel_x0, v.sel_x1);
          int y0 = std::min(v.sel_y0, v.sel_y1);
          int w = std::abs(v.sel_x1 - v.sel_x0);
          int h = std::abs(v.sel_y1 - v.sel_y0);
          lvg_canvas_fill_rect(&c, x0, y0, w, h, kSelHi);
        }
        // Debug region-inspect highlights.
        if (v.debug_page == v.page) {
          for (size_t i = 0; i < v.debug_hits.size(); ++i) {
            int sx, sy, sw, sh;
            map_quad_to_screen(v, v.debug_hits[i].rect, &sx, &sy, &sw, &sh);
            lvg_canvas_fill_rect(&c, sx, sy, sw, sh,
                                 (int)i == v.debug_sel ? kDbgSel : kDbgHi);
          }
        }
      }
      lvg_canvas_reset_clip(&c);
    }
  }

  if (right_w > 0) draw_right_panel(v, &c, W, H);

  if (content_x > 0) draw_sidebar(v, &c, H);

  // Toolbar (drawn last, spans full width). Hidden in reading mode.
  if (!v.reading_mode) {
  lvg_canvas_fill_rect(&c, 0, 0, W, kToolbarH, kToolbarColor);
  lvg_canvas_fill_rect(&c, 0, kToolbarH - 1, W, 1, kToolbarLine);
  if (v.font) {
    int lh = lui_font_line_height(v.font);
    int ty = (kToolbarH - lh) / 2;
    if (v.goto_active) {
      char gb[96];
      std::snprintf(gb, sizeof(gb), "Go to page: %s_   (1-%d)",
                    v.goto_buf.c_str(), v.doc.page_count());
      draw_text_top(&c, 14, ty, gb, (int)std::strlen(gb), v.font, kAccent);
    } else if (!v.toast.empty()) {
      draw_text_top(&c, 14, ty, v.toast.c_str(), (int)v.toast.size(),
                           v.font, kAccent);
    } else if (v.search_active || !v.query.empty()) {
      // Search box (left) + page/zoom status (right).
      char sb[320];
      int nmatch = (v.match_page >= 0) ? (int)v.match_quads.size() : 0;
      std::snprintf(sb, sizeof(sb), "Search: %s%s    [%s%d match%s]",
                    v.query.c_str(), v.search_active ? "_" : "",
                    nmatch ? "" : "no ", nmatch, nmatch == 1 ? "" : "es");
      draw_text_top(&c, 14, ty, sb, (int)std::strlen(sb), v.font,
                           v.search_active ? kAccent : kTextColor);
    } else {
      update_status(v);
      draw_text_top(&c, 14, ty, v.status, (int)std::strlen(v.status),
                           v.font, kTextColor);
    }
  }

  // In-toolbar pagination controls (prev / page / next).
  if (v.font && v.doc.loaded()) {
    const int lh = lui_font_line_height(v.font);
    const int btn_h = std::max(ui_px(22), kToolbarH - ui_px(12));
    const int btn_y = (kToolbarH - btn_h) / 2;
    const int btn_w = std::max(ui_px(30), ui_px(34));
    const int gap = ui_px(6);
    char page_text[64];
    std::snprintf(page_text, sizeof(page_text), "%d / %d", v.page + 1,
                  v.doc.page_count());
    const int text_w =
        ui_text_width(v.font, page_text, (int)std::strlen(page_text));
    const int num_w = std::max(ui_px(84), text_w + ui_px(16));
    const int total_w = btn_w * 2 + num_w + gap * 2;
    const int x0 = std::max(ui_px(12), W - total_w - ui_px(12));

    v.page_prev_btn_x = x0;
    v.page_prev_btn_y = btn_y;
    v.page_prev_btn_w = btn_w;
    v.page_prev_btn_h = btn_h;
    v.page_num_btn_x = x0 + btn_w + gap;
    v.page_num_btn_y = btn_y;
    v.page_num_btn_w = num_w;
    v.page_num_btn_h = btn_h;
    v.page_next_btn_x = x0 + btn_w + gap + num_w + gap;
    v.page_next_btn_y = btn_y;
    v.page_next_btn_w = btn_w;
    v.page_next_btn_h = btn_h;

    const int mx = v.mouse_x;
    const int my = v.mouse_y;
    const bool prev_hover =
        (mx >= v.page_prev_btn_x &&
         mx < v.page_prev_btn_x + v.page_prev_btn_w &&
         my >= v.page_prev_btn_y && my < v.page_prev_btn_y + v.page_prev_btn_h);
    const bool num_hover =
        (mx >= v.page_num_btn_x && mx < v.page_num_btn_x + v.page_num_btn_w &&
         my >= v.page_num_btn_y && my < v.page_num_btn_y + v.page_num_btn_h);
    const bool next_hover =
        (mx >= v.page_next_btn_x &&
         mx < v.page_next_btn_x + v.page_next_btn_w &&
         my >= v.page_next_btn_y && my < v.page_next_btn_y + v.page_next_btn_h);

    const bool can_prev = v.page > 0;
    const bool can_next = v.page + 1 < v.doc.page_count();

    const lvg_color_t prev_fill =
        can_prev ? (prev_hover ? kSidebarSel : kToolbarLine) :
                   LVG_COLOR_RGB(0x28, 0x2A, 0x30);
    const lvg_color_t next_fill =
        can_next ? (next_hover ? kSidebarSel : kToolbarLine) :
                   LVG_COLOR_RGB(0x28, 0x2A, 0x30);
    const lvg_color_t num_fill = num_hover ? kTabInactive : kToolbarLine;

    lvg_canvas_fill_rect(&c, v.page_prev_btn_x, v.page_prev_btn_y,
                         v.page_prev_btn_w, v.page_prev_btn_h, prev_fill);
    lvg_canvas_fill_rect(&c, v.page_num_btn_x, v.page_num_btn_y,
                         v.page_num_btn_w, v.page_num_btn_h, num_fill);
    lvg_canvas_fill_rect(&c, v.page_next_btn_x, v.page_next_btn_y,
                         v.page_next_btn_w, v.page_next_btn_h, next_fill);

    const int label_y = v.page_prev_btn_y + (btn_h - lh) / 2;
    const int prev_label_x =
        v.page_prev_btn_x + std::max(0, (btn_w - ui_text_width(v.font, "<", 1)) / 2);
    const int next_label_x =
        v.page_next_btn_x + std::max(0, (btn_w - ui_text_width(v.font, ">", 1)) / 2);
    const int page_label_x = v.page_num_btn_x + std::max(0, (num_w - text_w) / 2);

    draw_text_top(&c, prev_label_x, label_y, "<", 1, v.font,
                         can_prev ? kTextColor : kTextDim);
    draw_text_top(&c, page_label_x, label_y, page_text,
                         (int)std::strlen(page_text), v.font,
                         num_hover ? kTextColor : kTextDim);
    draw_text_top(&c, next_label_x, label_y, ">", 1, v.font,
                         can_next ? kTextColor : kTextDim);
  } else {
    v.page_prev_btn_x = v.page_prev_btn_y = 0;
    v.page_prev_btn_w = v.page_prev_btn_h = 0;
    v.page_num_btn_x = v.page_num_btn_y = 0;
    v.page_num_btn_w = v.page_num_btn_h = 0;
    v.page_next_btn_x = v.page_next_btn_y = 0;
    v.page_next_btn_w = v.page_next_btn_h = 0;
  }

  if (v.show_help && v.font) {
    static const char* kHelp[] = {
        "Keyboard shortcuts",
        "",
        "o  open file        / type Enter  search   n/N next/prev  c case",
        "Shift+N/P  next/prev bookmark   Ctrl+arrows fine scroll",
        "<- -> j k  page      p NN Enter   go to page",
        "Home/End first/last  + - 0 1 f    zoom / fit",
        "b sidebar  t pages   i info       r revisions  g debug  ` settings",
        "sidebar: Outline | Pages | Marks | Files tabs",
        "[ ] rotate           s screenshot  e export    . bookmark",
        "drag select  Ctrl+C copy  Ctrl+D delete page  Ctrl+F search results",
        "Ctrl+Shift+C copy all page text  Ctrl+Shift+Up/Down reorder pages",
        "\\ stamp image  Ctrl+Shift+F flatten  Ctrl+E encrypt",
        "9 continuous scroll  / in outline = filter bookmarks",
        "h u x q  highlight/underline/strikethrough/squiggly",
        "m click type  note    Ctrl+M click type free text",
        "F11 reading mode (hide chrome)",
        "a  shapes  ,/. line width  1-6 set color",
        "0 fill toggle   ; freehand ink   z undo  y redo",
        "Select annot in Marks tab: 1-6 change color  Delete remove",
        "' redact   w save   u open URL   l print [page range]",
        "v combine PDF   Ctrl+L link from selection  Ctrl+T text extract",
        "Ctrl+Shift+A clear all annot  Delete remove  Marks click jump",
        "Search results panel: click result to jump  ? help",
    };
    const int n = (int)(sizeof(kHelp) / sizeof(kHelp[0]));
    const int lh = lui_font_line_height(v.font) + ui_px(4);
    const int bw = ui_px(560), bh = lh * n + ui_px(24);
    const int bx = (W - bw) / 2, by = (H - bh) / 2;
    lvg_canvas_fill_rect(&c, bx, by, bw, bh, LVG_COLOR_ARGB(0xF0, 0x20, 0x23, 0x28));
    lvg_canvas_fill_rect(&c, bx, by, bw, ui_px(2), kAccent);
    for (int i = 0; i < n; ++i)
      draw_text_top(&c, bx + ui_px(16), by + ui_px(12) + i * lh,
                           kHelp[i], (int)std::strlen(kHelp[i]), v.font,
                           i == 0 ? kAccent : kTextColor);
  }
  // Recent files overlay.
  if (v.recent_active && v.font && !v.recent_files.empty()) {
    const int lh = lui_font_line_height(v.font);
    const int item_h = lh + ui_px(8);
    const int n = (int)v.recent_files.size();
    const int pad = ui_px(12);
    int max_w = 0;
    for (const auto& f : v.recent_files) {
      const char* slash = std::strrchr(f.c_str(), '/');
      const char* name = slash ? slash + 1 : f.c_str();
      int tw = ui_text_width(v.font, name, (int)std::strlen(name));
      if (tw > max_w) max_w = tw;
    }
    const int bw = std::max(ui_px(300), max_w + pad * 2 + ui_px(20));
    const int bh = n * item_h + pad;
    const int bx = (W - bw) / 2;
    const int by = (H - bh) / 2;
    lvg_canvas_fill_rect(&c, bx, by, bw, bh, LVG_COLOR_ARGB(0xF0, 0x20, 0x23, 0x28));
    lvg_canvas_fill_rect(&c, bx, by, bw, ui_px(2), kAccent);
    const char* hdr = "Recent files  (click to open, Esc to close)";
    int hdr_w = ui_text_width(v.font, hdr, (int)std::strlen(hdr));
    draw_text_top(&c, bx + (bw - hdr_w) / 2, by + ui_px(6), hdr,
                         (int)std::strlen(hdr), v.font, kAccent);
    for (int i = 0; i < n; ++i) {
      const char* slash = std::strrchr(v.recent_files[i].c_str(), '/');
      const char* name = slash ? slash + 1 : v.recent_files[i].c_str();
      const int iy = by + ui_px(6) + lh + ui_px(4) + i * item_h;
      bool hover = v.mouse_x >= bx + pad && v.mouse_x < bx + bw - pad &&
                   v.mouse_y >= iy && v.mouse_y < iy + item_h;
      if (hover) lvg_canvas_fill_rect(&c, bx + pad, iy, bw - pad * 2, item_h, kSidebarSel);
      draw_text_top(&c, bx + pad + ui_px(4), iy + ui_px(4), name,
                           (int)std::strlen(name), v.font, kTextColor);
    }
    // Store clickable regions in the toolbar area? No - handle click in MOUSE_DOWN.
    // For now, store the overlay rect for click handling.
    v.page_prev_btn_x = bx; v.page_prev_btn_y = by; // reuse vars for overlay rect
    v.page_prev_btn_w = bw; v.page_prev_btn_h = bh;
  }
  }  // end !reading_mode
  if (!v.doc.loaded() && v.font && !v.show_help) {
    // Centered "Open file" button + drag-and-drop hint.
    const int lh = lui_font_line_height(v.font);
    const char* label = "Open PDF…";
    const int lw = ui_text_width(v.font, label, (int)std::strlen(label));
    const int padx = ui_px(20), pady = ui_px(10);
    const int bw = lw + 2 * padx, bh = lh + 2 * pady;
    const int bx = content_x + (std::max(0, W - content_x) - bw) / 2;
    const int by = content_y + std::max(0, H - content_y) / 2 - bh;
    v.open_btn_x = bx;
    v.open_btn_y = by;
    v.open_btn_w = bw;
    v.open_btn_h = bh;
    const bool hover = v.mouse_x >= bx && v.mouse_x < bx + bw &&
                       v.mouse_y >= by && v.mouse_y < by + bh;
    lvg_canvas_fill_rect(&c, bx, by, bw, bh, hover ? kAccent : kSidebarSel);
    draw_text_top(&c, bx + padx, by + pady, label, (int)std::strlen(label),
                         v.font, kTextColor);
    const char* hint = "or drag a PDF here  ·  press 'o' to browse";
    const int hw = ui_text_width(v.font, hint, (int)std::strlen(hint));
    draw_text_top(&c, content_x + (std::max(0, W - content_x) - hw) / 2,
                         by + bh + ui_px(16), hint, (int)std::strlen(hint),
                         v.font, kTextDim);
  } else {
    v.open_btn_w = v.open_btn_h = 0;  // not shown
  }
  if (v.password_active) draw_password_prompt(v, &c, W, H);
}

void go_to_page(Viewer& v, int page) {
  int n = v.doc.page_count();
  if (n <= 0) return;
  int new_page = clampi(page, 0, n - 1);
  if (new_page == v.page) {
    v.scroll_y = 0;
    v.scroll_x = 0;
    schedule_page_render(v);
    return;
  }
  v.page = new_page;
  v.scroll_y = 0;
  v.scroll_x = 0;
  schedule_page_render(v);
  save_session(v.doc_path, v.page);
}

int utf8_char_count(const std::string& s) {
  int n = 0;
  for (unsigned char ch : s)
    if ((ch & 0xC0) != 0x80) ++n;  // count non-continuation bytes
  return n;
}

// How the current page is turned on screen: its own /Rotate, then the view's.
int shown_rotation(const Viewer& v) {
  return (v.doc.page_rotation(v.page) + v.rotation) % 360;
}

// Map a PDF user-space point (y-up) to a pixel of the page as it is shown.
void pdf_to_shown(Viewer& v, double gx, double gy, double* x, double* y) {
  double left, bottom, right, top;
  v.doc.page_box(v.page, &left, &bottom, &right, &top);
  float s = (v.page_scale > 0) ? v.page_scale : 1.0f;
  double ix = (gx - left) * s, iy = (top - gy) * s;  // unrotated image px
  double pw0 = (right - left) * s, ph0 = (top - bottom) * s;
  switch (shown_rotation(v)) {
    case 90:  *x = ph0 - iy; *y = ix; break;
    case 180: *x = pw0 - ix; *y = ph0 - iy; break;
    case 270: *x = iy; *y = pw0 - ix; break;
    default:  *x = ix; *y = iy; break;
  }
}

// Map a PDF user-space point (y-up) to a screen pixel, honoring rotation.
void pdf_to_screen(Viewer& v, double gx, double gy, int* sx, int* sy) {
  double dx, dy;
  pdf_to_shown(v, gx, gy, &dx, &dy);
  *sx = v.page_px + (int)dx;
  *sy = v.page_py + (int)dy;
}

// Map a text quad (PDF user space, y-up) to a screen rect (rotation-aware:
// the quad's corners are mapped and bounded).
void map_quad_to_screen(Viewer& v, const nanopdf::TextQuad& q, int* sx, int* sy,
                        int* sw, int* sh) {
  int cx[4], cy[4];
  pdf_to_screen(v, q.x, q.y, &cx[0], &cy[0]);
  pdf_to_screen(v, q.x + q.width, q.y, &cx[1], &cy[1]);
  pdf_to_screen(v, q.x, q.y + q.height, &cx[2], &cy[2]);
  pdf_to_screen(v, q.x + q.width, q.y + q.height, &cx[3], &cy[3]);
  int x0 = cx[0], y0 = cy[0], x1 = cx[0], y1 = cy[0];
  for (int i = 1; i < 4; ++i) {
    x0 = std::min(x0, cx[i]); y0 = std::min(y0, cy[i]);
    x1 = std::max(x1, cx[i]); y1 = std::max(y1, cy[i]);
  }
  *sx = x0;
  *sy = y0;
  *sw = std::max(1, x1 - x0);
  *sh = std::max(1, y1 - y0);
}

// The boxes with their corners in the direction of the text in them, as lines
// under or through it need.
std::vector<nanopdf::TextQuad> along_text(Viewer& v, int page,
                                          std::vector<nanopdf::TextQuad> quads) {
  const nanopdf::TextPage* text = v.doc.text_page(page);
  for (auto& q : quads) {
    int turn = 0;
    if (text) {
      for (const auto& ch : text->chars) {
        const double x = ch.quad.x + ch.quad.width / 2, y = ch.quad.y + ch.quad.height / 2;
        if (ch.quad.width <= 0 || ch.quad.height <= 0 || x < q.x || y < q.y ||
            x > q.x + q.width || y > q.y + q.height) {
          continue;
        }
        const double dx = ch.quad.x2 - ch.quad.x1, dy = ch.quad.y2 - ch.quad.y1;
        turn = std::fabs(dx) >= std::fabs(dy) ? (dx < 0 ? 2 : 0) : dy > 0 ? 1 : 3;
        break;
      }
    }
    const double xs[4] = {q.x, q.x + q.width, q.x + q.width, q.x};
    const double ys[4] = {q.y, q.y, q.y + q.height, q.y + q.height};
    double* corners[4][2] = {{&q.x1, &q.y1}, {&q.x2, &q.y2}, {&q.x3, &q.y3}, {&q.x4, &q.y4}};
    for (int i = 0; i < 4; ++i) {
      *corners[i][0] = xs[(i + turn) % 4];
      *corners[i][1] = ys[(i + turn) % 4];
    }
  }
  return quads;
}

// Draw this session's annotations over the current page, with the sizes
// add_session_annotations() saves. @on_screen adds what helps while editing.
void draw_annotations(Viewer& v, lvg_canvas_t* c, bool on_screen) {
  const double scale = v.page_scale > 0 ? v.page_scale : 1;
  auto at = [&](double gx, double gy) {
    double x, y;
    pdf_to_shown(v, gx, gy, &x, &y);
    return lvg_pointf_t{(float)(v.page_px + x), (float)(v.page_py + y)};
  };
  auto color = [](float alpha, float r, float g, float b) {
    return LVG_COLOR_ARGB((int)(alpha * 255), (int)(r * 255), (int)(g * 255), (int)(b * 255));
  };
  auto fill = [&](const std::vector<lvg_pointf_t>& points, lvg_color_t col) {
    const int count = (int)points.size();
    lvg_canvas_fill_polygonsf_ex(c, points.data(), count, &count, 1, col, LVG_FILL_RULE_NONZERO);
  };
  // @width in points.
  auto stroke = [&](const std::vector<lvg_pointf_t>& points, double width, bool closed,
                    lvg_color_t col, bool round = false) {
    lvg_canvas_draw_styled_polyline(c, points.data(), (int)points.size(), col,
                                    (float)std::max(1.0, width * scale), closed,
                                    round ? LVG_LINE_CAP_ROUND : LVG_LINE_CAP_BUTT,
                                    round ? LVG_LINE_JOIN_ROUND : LVG_LINE_JOIN_MITER);
  };

  for (const auto& m : v.markups) {
    if (m.page != v.page) continue;
    for (const auto& q : m.quads) {
      if (m.type == nanopdf::MarkupType::Highlight) {
        int sx, sy, sw, sh;
        map_quad_to_screen(v, q, &sx, &sy, &sw, &sh);
        lvg_canvas_fill_rect(c, sx, sy, sw, sh, color(kHighlightAlpha, m.r, m.g, m.b));
        continue;
      }
      const double length = std::hypot(q.x2 - q.x1, q.y2 - q.y1);
      const double height = std::hypot(q.x4 - q.x1, q.y4 - q.y1);
      if (!(length > 0 && height > 0)) continue;
      auto point = [&](double along, double up) {
        along /= length;
        up /= height;
        return at(q.x1 + along * (q.x2 - q.x1) + up * (q.x4 - q.x1),
                  q.y1 + along * (q.y2 - q.y1) + up * (q.y4 - q.y1));
      };
      const double line = height * (m.type == nanopdf::MarkupType::StrikeOut ? 0.5 : 0.08);
      std::vector<lvg_pointf_t> points = {point(0, line)};
      if (m.type == nanopdf::MarkupType::Squiggly) {
        const double step = std::max(2.0, height * 0.4);
        bool up = true;
        for (double x = 0; x <= length; x += step, up = !up) {
          points.push_back(point(x, line + (up ? height * 0.12 : 0)));
        }
      } else {
        points.push_back(point(length, line));
      }
      stroke(points, 1.2, false, color(1, m.r, m.g, m.b));
    }
  }

  for (const auto& s : v.shapes) {
    if (s.page != v.page) continue;
    const lvg_color_t line = color(s.alpha, s.r, s.g, s.b);
    const lvg_color_t inside = color(s.fill_alpha, s.fill_r, s.fill_g, s.fill_b);
    if (s.kind == Viewer::ShapeKind::Rectangle || s.kind == Viewer::ShapeKind::Oval) {
      std::vector<lvg_pointf_t> points;
      if (s.kind == Viewer::ShapeKind::Rectangle) {
        points = {at(s.x1, s.y1), at(s.x2, s.y1), at(s.x2, s.y2), at(s.x1, s.y2)};
      } else {
        for (int i = 0; i < 60; ++i) {
          const double a = 2 * 3.14159265 * i / 60;
          points.push_back(at((s.x1 + s.x2) / 2 + (s.x2 - s.x1) / 2 * std::cos(a),
                              (s.y1 + s.y2) / 2 + (s.y2 - s.y1) / 2 * std::sin(a)));
        }
      }
      if (s.fill_alpha > 0) fill(points, inside);
      stroke(points, s.line_width, true, line);
      continue;
    }
    const double length = std::hypot(s.x2 - s.x1, s.y2 - s.y1);
    if (!(length > 0)) continue;
    double ex = s.x2, ey = s.y2;
    if (s.kind == Viewer::ShapeKind::Arrow) {
      const double head = nanopdf::arrow_head_length(s.line_width, length);
      const double ux = (s.x2 - s.x1) / length * head, uy = (s.y2 - s.y1) / length * head;
      ex -= ux;
      ey -= uy;
      fill({at(s.x2, s.y2), at(ex - uy / 2, ey + ux / 2), at(ex + uy / 2, ey - ux / 2)}, line);
      if (head >= length) continue;
    }
    stroke({at(s.x1, s.y1), at(ex, ey)}, s.line_width, false, line);
  }

  for (const auto& ik : v.ink_strokes) {
    if (ik.page != v.page || ik.points.size() < 2) continue;
    std::vector<lvg_pointf_t> points;
    for (const auto& p : ik.points) points.push_back(at(p.first, p.second));
    stroke(points, ik.line_width, false, color(ik.alpha, ik.r, ik.g, ik.b), true);
  }

  // Added text and image stamps.
  auto box = [&](double x, double y, double w, double h, int* sx, int* sy, int* sw, int* sh) {
    int x1, y1, x2, y2;
    pdf_to_screen(v, x, y, &x1, &y1);
    pdf_to_screen(v, x + w, y + h, &x2, &y2);
    *sx = std::min(x1, x2);
    *sy = std::min(y1, y2);
    *sw = std::abs(x2 - x1);
    *sh = std::abs(y2 - y1);
  };
  for (size_t i = 0; i < v.freetexts.size(); ++i) {
    const auto& ft = v.freetexts[i];
    if (ft.page != v.page) continue;
    int x, y, w, h;
    box(ft.x, ft.y, ft.w, ft.h, &x, &y, &w, &h);
    const char* cursor = "";
    if (on_screen) {
      lvg_canvas_fill_rect(c, x, y, w, h, LVG_COLOR_ARGB(0x22, 0xFF, 0xFF, 0xFF));
      if (v.freetext_typing && i == v.freetexts.size() - 1) cursor = "_";
    }
    const lvg_color_t ink = color(1, ft.r, ft.g, ft.b);
    draw_turned(c, x, y, w, h, v.rotation, [&](lvg_canvas_t* to, int tx, int ty, int tw, int th) {
      draw_note_text(to, ft, tx, ty, tw, th, cursor, ink);
    });
  }
  for (const auto& is : v.image_stamps) {
    if (is.page != v.page) continue;
    int x, y, w, h;
    box(is.x, is.y, is.w, is.h, &x, &y, &w, &h);
    if (w <= 2 || h <= 2) continue;
    const lvg_surface_view_t image = is.surface();
    draw_turned(c, x, y, w, h, v.rotation, [&](lvg_canvas_t* to, int tx, int ty, int tw, int th) {
      lvg_canvas_draw_image(to, tx, ty, tw, th, &image, nullptr, LVG_IMAGE_FILTER_BILINEAR);
    });
  }
}

// Black out the redaction marks of the current page, over everything else.
void draw_redactions(Viewer& v, lvg_canvas_t* c, bool outlined) {
  for (const auto& r : v.redactions) {
    if (r.page != v.page) continue;
    double x1, y1, x2, y2;
    pdf_to_shown(v, r.x1, r.y1, &x1, &y1);
    pdf_to_shown(v, r.x2, r.y2, &x2, &y2);
    // Also the pixels it covers in part.
    const int x = v.page_px + (int)std::floor(std::min(x1, x2));
    const int y = v.page_py + (int)std::floor(std::min(y1, y2));
    const int w = v.page_px + (int)std::ceil(std::max(x1, x2)) - x;
    const int h = v.page_py + (int)std::ceil(std::max(y1, y2)) - y;
    lvg_canvas_fill_rect(c, x, y, w, h, LVG_COLOR_RGB(0x00, 0x00, 0x00));
    if (outlined) {
      const lvg_color_t red = LVG_COLOR_RGB(0xFF, 0x00, 0x00);
      lvg_canvas_fill_rect(c, x, y, w, 2, red);
      lvg_canvas_fill_rect(c, x, y + h - 2, w, 2, red);
      lvg_canvas_fill_rect(c, x, y, 2, h, red);
      lvg_canvas_fill_rect(c, x + w - 2, y, 2, h, red);
    }
  }
}

// Scroll the viewport to center on the selected annotation. Uses the anno_sel
// field to find the target. Requires page placement to have been set by draw().
void scroll_to_selected_annotation(Viewer& v, int content_h) {
  if (v.anno_sel < 0) return;
  int idx = 0, target = v.anno_sel;
  double cx = 0, cy = 0;
  bool found = false;
  for (const auto& m : v.markups) {
    if (idx == target && !m.quads.empty()) {
      cx = (m.quads[0].x + m.quads[0].x + m.quads[0].width) / 2;
      cy = (m.quads[0].y + m.quads[0].y + m.quads[0].height) / 2;
      found = true; break;
    } ++idx;
  }
  if (!found) {
    for (const auto& n : v.notes) {
      if (idx == target) { cx = n.x; cy = n.y; found = true; break; } ++idx;
    }
  }
  if (!found) {
    for (const auto& s : v.shapes) {
      if (idx == target) { cx = (s.x1 + s.x2) / 2; cy = (s.y1 + s.y2) / 2; found = true; break; } ++idx;
    }
  }
  if (!found) {
    for (const auto& ik : v.ink_strokes) {
      if (idx == target && !ik.points.empty()) {
        cx = ik.points[0].first; cy = ik.points[0].second; found = true; break;
      } ++idx;
    }
  }
  if (!found) {
    for (const auto& ft : v.freetexts) {
      if (idx == target) { cx = ft.x + ft.w/2; cy = ft.y + ft.h/2; found = true; break; } ++idx;
    }
  }
  if (!found) {
    for (const auto& is : v.image_stamps) {
      if (idx == target) { cx = is.x + is.w/2; cy = is.y + is.h/2; found = true; break; } ++idx;
    }
  }
  if (found) {
    double img_x, img_y;
    pdf_to_shown(v, cx, cy, &img_x, &img_y);
    v.scroll_x = (int)(img_x - 150);
    v.scroll_y = (int)(img_y - content_h / 2);
    if (v.scroll_x < 0) v.scroll_x = 0;
    if (v.scroll_y < 0) v.scroll_y = 0;
  }
}

// Find which annotation (markup/note/shape) is at a screen point on the current page.
// Returns the 0-based index in the combined marks list, or -1 if none.
int hit_test_annotation(Viewer& v, int mx, int my) {
  int idx = 0;
  // Check shapes first (they have defined click areas).
  for (const auto& s : v.shapes) {
    if (s.page != v.page) { ++idx; continue; }
    int sx1, sy1, sx2, sy2;
    pdf_to_screen(v, s.x1, s.y1, &sx1, &sy1);
    pdf_to_screen(v, s.x2, s.y2, &sx2, &sy2);
    int rx = std::min(sx1, sx2), ry = std::min(sy1, sy2);
    int rw = std::abs(sx2 - sx1), rh = std::abs(sy2 - sy1);
    int margin = std::max(5, (rw + rh) / 20);
    if (mx >= rx - margin && mx < rx + rw + margin &&
        my >= ry - margin && my < ry + rh + margin) {
      return idx;
    }
    ++idx;
  }
  // Check sticky notes.
  for (const auto& n : v.notes) {
    if (n.page != v.page) { ++idx; continue; }
    int nx, ny;
    pdf_to_screen(v, n.x, n.y, &nx, &ny);
    int sz = std::max(16, ui_px(16));
    if (mx >= nx && mx < nx + sz && my >= ny - sz && my < ny) {
      return idx;
    }
    ++idx;
  }
  // Check markup annotations.
  for (const auto& m : v.markups) {
    if (m.page != v.page) { ++idx; continue; }
    for (const auto& q : m.quads) {
      int sx, sy, sw, sh;
      map_quad_to_screen(v, q, &sx, &sy, &sw, &sh);
      if (mx >= sx && mx < sx + sw && my >= sy && my < sy + sh) {
        return idx;
      }
    }
    ++idx;
  }
  return -1;
}

// Inverse map: a screen point to PDF user-space coords (rotation-aware).
void screen_to_page(Viewer& v, int sx, int sy, double* gx, double* gy) {
  double left, bottom, right, top;
  v.doc.page_box(v.page, &left, &bottom, &right, &top);
  float s = (v.page_scale > 0) ? v.page_scale : 1.0f;
  double dx = sx - v.page_px, dy = sy - v.page_py;
  double pw0 = (right - left) * s, ph0 = (top - bottom) * s;
  double ix, iy;
  switch (shown_rotation(v)) {
    case 90:  iy = ph0 - dx; ix = dy; break;
    case 180: ix = pw0 - dx; iy = ph0 - dy; break;
    case 270: iy = dx; ix = pw0 - dy; break;  // dx=iy, dy=pw0-ix
    default:  ix = dx; iy = dy; break;
  }
  *gx = left + ix / s;
  *gy = top - iy / s;
}

// Apply a color to the annotation selected in the marks panel (anno_sel).
// Returns true if a color was applied.
bool apply_color_to_annotation(Viewer& v, float r, float g, float b) {
  if (v.shape_placing) {
    v.anno_color_r = r; v.anno_color_g = g; v.anno_color_b = b;
    return true;
  }
  if (v.anno_sel < 0) return false;
  int idx = 0, target = v.anno_sel;
  for (auto& m : v.markups) {
    if (idx == target) { m.r = r; m.g = g; m.b = b; v.toast = "Annotation color updated"; return true; } ++idx;
  }
  for (size_t ni = 0; ni < v.notes.size(); ++ni) { ++idx; }  // notes don't have color
  for (auto& s : v.shapes) {
    if (idx == target) { s.r = r; s.g = g; s.b = b; v.toast = "Annotation color updated"; return true; } ++idx;
  }
  for (auto& ik : v.ink_strokes) {
    if (idx == target) { ik.r = r; ik.g = g; ik.b = b; v.toast = "Annotation color updated"; return true; } ++idx;
  }
  return false;
}

// The boxes of each match of @q on @page (PDF coords).
std::vector<std::vector<nanopdf::TextQuad>> collect_matches(Viewer& v, int page,
                                                const std::string& q) {
  std::vector<std::vector<nanopdf::TextQuad>> out;
  if (q.empty()) return out;
  const nanopdf::TextPage* tp = v.doc.text_page(page);
  if (!tp) return out;
  for (const nanopdf::TextMatch& match : tp->find_matches(q, v.search_case_sensitive)) {
    std::vector<nanopdf::TextQuad> boxes;
    for (const auto& segment : tp->select_text_range(match.start, match.length).segments) {
      boxes.push_back(segment.quad);
    }
    if (!boxes.empty()) out.push_back(std::move(boxes));
  }
  return out;
}

// Scroll the page so the focused match is roughly one-third down the viewport.
void scroll_to_current_match(Viewer& v, int content_h) {
  if (v.match_page != v.page || v.match_index < 0 ||
      v.match_index >= (int)v.match_quads.size())
    return;
  const nanopdf::TextQuad& qd = v.match_quads[v.match_index][0];
  double x0, y0, x1, y1;
  pdf_to_shown(v, qd.x, qd.y, &x0, &y0);
  pdf_to_shown(v, qd.x + qd.width, qd.y + qd.height, &x1, &y1);
  int img_y = (int)std::min(y0, y1);
  v.scroll_y = clampi(img_y - content_h / 3, 0, 1 << 30);  // draw re-clamps
}

// Search from @start_page in @dir (+1/-1) for the first page with a match.
void run_search(Viewer& v, int start_page, int dir, int content_h) {
  v.match_page = -1;
  v.match_quads.clear();
  v.match_index = -1;
  int n = v.doc.page_count();
  if (n <= 0 || v.query.empty()) return;
  for (int k = 0; k < n; ++k) {
    int p = (((start_page + dir * k) % n) + n) % n;
    std::vector<std::vector<nanopdf::TextQuad>> m = collect_matches(v, p, v.query);
    if (!m.empty()) {
      go_to_page(v, p);
      v.match_page = p;
      v.match_quads = std::move(m);
      v.match_index = (dir >= 0) ? 0 : (int)v.match_quads.size() - 1;
      scroll_to_current_match(v, content_h);
      return;
    }
  }
}

// Save a screenshot of the current frame @surf to an auto-named PNG in the
// working directory (e.g. "report.pdf_p03_1.png"). Updates v.status.
void take_screenshot(Viewer& v, const lvg_surface_t* surf) {
  if (!surf) return;
  std::string base = v.title.empty() ? "pdfview" : v.title;
  char name[320];
  std::snprintf(name, sizeof(name), "%s_p%02d_%d.png", base.c_str(),
                v.page + 1, ++v.screenshot_seq);
  const lvg_surface_view_t view = lvg_surface_as_view(surf);
  if (save_surface_image(&view, name)) {
    v.toast = std::string("Saved screenshot: ") + name;
    std::printf("pdfview: saved screenshot %s (%dx%d)\n", name, surf->width,
                surf->height);
  } else {
    v.toast = std::string("Screenshot failed: ") + name;
    std::fprintf(stderr, "pdfview: screenshot failed: %s\n", name);
  }
}

// Reorder pages: save a new PDF with pages in @new_order order and load it.
// Returns true on success.
bool reorder_pages(Viewer& v, lui_window_t* win, const std::vector<int>& new_order) {
  const nanopdf::Pdf* pdf = v.doc.pdf();
  if (!pdf || pdf->catalog.pages.empty()) return false;
  // Verify the permutation covers all pages.
  std::vector<int> check = new_order;
  std::sort(check.begin(), check.end());
  for (int i = 0; i < (int)pdf->catalog.pages.size(); ++i)
    if (i >= (int)check.size() || check[i] != i) return false;
  std::vector<uint8_t> output;
  nanopdf::WriteResult wr = nanopdf::PdfWriter::split_pages(*pdf, new_order, output);
  if (!wr.success) return false;
  // Write to temp file and load.
  std::string tmp = "/tmp/pdfview_reorder_XXXXXX.pdf";
  int fd = mkstemps(&tmp[0], 4);
  if (fd < 0) return false;
  FILE* f = fdopen(fd, "wb");
  if (!f) { close(fd); return false; }
  std::fwrite(output.data(), 1, output.size(), f);
  std::fclose(f);
  // Load the reordered document, which has the same password.
  const std::string password = v.doc.password();
  return load_document(v, win, tmp.c_str(), password);
}

nanopdf::Value deref(const nanopdf::Pdf& pdf, const nanopdf::Value& v) {
  if (v.type != nanopdf::Value::REFERENCE) return v;
  nanopdf::ResolvedObject obj =
      pdf.load_object(v.ref_object_number, v.ref_generation_number);
  return obj.success ? obj.value : nanopdf::Value();
}

// Walk a name tree array (pairs of string, Value) looking for file specs.
void collect_embedded_files(const nanopdf::Pdf& pdf, const nanopdf::Value& arr, std::vector<Viewer::EmbeddedFile>& files) {
  if (arr.array.size() < 2) return;
  for (size_t i = 0; i + 1 < arr.array.size(); i += 2) {
    std::string fname;
    if (!arr.array[i].str.empty()) fname = arr.array[i].str;
    else if (!arr.array[i].name.empty()) fname = arr.array[i].name;
    const nanopdf::Value val = deref(pdf, arr.array[i + 1]);
    if (val.type != nanopdf::Value::DICTIONARY) continue;
    uint32_t obj_num = 0;
    int64_t fsize = 0;
    std::string desc;
    for (const auto& kv : val.dict) {
      std::string key = kv.first;
      if (key.empty()) continue;
      if (key[0] == '/') key = key.substr(1);
      if (key == "EF") {
        const nanopdf::Value streams = deref(pdf, kv.second);
        for (const auto& ef : streams.dict) {
          std::string efkey = ef.first;
          if (!efkey.empty() && efkey[0] == '/') efkey = efkey.substr(1);
          if (efkey == "F" || efkey == "UF") {
            if (ef.second.type == nanopdf::Value::REFERENCE) {
              obj_num = ef.second.ref_object_number;
              // /Params lives in the embedded file stream's dictionary.
              const nanopdf::Value file = deref(pdf, ef.second);
              auto params = file.stream.dict.find("Params");
              if (params != file.stream.dict.end()) {
                const nanopdf::Value p = deref(pdf, params->second);
                auto size = p.dict.find("Size");
                if (size != p.dict.end()) fsize = (int64_t)size->second.number;
              }
            }
          }
        }
      }
      if (key == "Desc" && !kv.second.str.empty()) desc = kv.second.str;
      if ((key == "UF" || key == "F") && fname.empty() && !kv.second.str.empty())
        fname = kv.second.str;
    }
    if (!fname.empty()) {
      Viewer::EmbeddedFile ef;
      ef.name = fname;
      ef.desc = desc;
      ef.size = fsize;
      ef.obj_num = obj_num;
      files.push_back(ef);
    }
  }
}

// Recursively walk a name tree node (/Kids or /Names).
void walk_name_tree(const nanopdf::Pdf& pdf, const nanopdf::Value& node_ref,
                    std::vector<Viewer::EmbeddedFile>& files,
                    std::set<uint32_t>& seen, int depth = 0) {
  // Malformed trees can point back at themselves.
  if (depth > 32) return;
  if (node_ref.type == nanopdf::Value::REFERENCE &&
      !seen.insert(node_ref.ref_object_number).second) {
    return;
  }
  const nanopdf::Value node = deref(pdf, node_ref);
  if (node.type != nanopdf::Value::DICTIONARY) return;
  if (node.dict.empty()) return;
  // Process /Names array.
  auto nit = node.dict.find("Names");
  if (nit == node.dict.end()) nit = node.dict.find("/Names");
  if (nit != node.dict.end()) {
    collect_embedded_files(pdf, deref(pdf, nit->second), files);
  }
  // Process /Kids array (recursive).
  auto kit = node.dict.find("Kids");
  if (kit == node.dict.end()) kit = node.dict.find("/Kids");
  if (kit != node.dict.end()) {
    const nanopdf::Value kids = deref(pdf, kit->second);
    for (const auto& kid : kids.array) {
      walk_name_tree(pdf, kid, files, seen, depth + 1);
    }
  }
}

// Open a new file named after @name in the current directory. The name comes
// from the PDF: drop any folders and odd characters, and number it rather than
// replace a file that exists. The name used goes to @path.
FILE* create_extracted_file(const std::string& name, std::string* path) {
  std::string base = name.substr(name.find_last_of("/\\") + 1);
  for (char& ch : base) {
    if ((unsigned char)ch < 32 || ch == 127 || ch == ':') ch = '_';
  }
  if (base.empty() || base[0] == '.') base = "attachment" + base;
  size_t dot = base.find_last_of('.');
  if (dot == std::string::npos) dot = base.size();
  for (int i = 0; i < 1000; ++i) {
    *path = base;
    if (i > 0) path->insert(dot, " (" + std::to_string(i) + ")");
    // "x": fail if it exists, checked and created in one step.
    FILE* f = std::fopen(path->c_str(), "wbx");
    if (f || errno != EEXIST) return f;
  }
  return nullptr;
}

void extract_embedded_file(Viewer& v, const Viewer::EmbeddedFile& file) {
  const nanopdf::Pdf* pdf = v.doc.pdf();
  if (!pdf || file.obj_num == 0) {
    v.toast = "Not stored in this PDF: " + file.name;
    return;
  }
  nanopdf::ResolvedObject obj = pdf->load_object(file.obj_num, 0);
  if (!obj.success || obj.value.type != nanopdf::Value::STREAM) {
    v.toast = "Cannot load stream object " + std::to_string(file.obj_num);
    return;
  }
  nanopdf::DecodedStream ds = nanopdf::decode_stream(*pdf, obj.value);
  if (!ds.success) {
    v.toast = "Decode failed: " + ds.error;
    return;
  }
  std::string path;
  FILE* out = create_extracted_file(file.name, &path);
  if (!out) {
    v.toast = "Cannot write: " + path;
    return;
  }
  bool ok = std::fwrite(ds.data.data(), 1, ds.data.size(), out) == ds.data.size();
  ok = std::fclose(out) == 0 && ok;
  if (!ok) {
    v.toast = "Cannot write: " + path;
    return;
  }
  v.toast = "Extracted: " + path + " (" + std::to_string(ds.data.size()) + " bytes)";
  std::printf("pdfview: extracted '%s' -> %s (%zu bytes)\n", file.name.c_str(),
              path.c_str(), ds.data.size());
}

// Parse embedded files from the PDF catalog.
void load_embedded_files(Viewer& v) {
  v.embedded_files.clear();
  v.embedded_files_loaded = true;
  const nanopdf::Pdf* pdf = v.doc.pdf();
  if (!pdf) return;
  // Look for /EmbeddedFiles in the /Names dictionary of the catalog.
  auto names_it = pdf->catalog.names.find("EmbeddedFiles");
  if (names_it == pdf->catalog.names.end())
    names_it = pdf->catalog.names.find("/EmbeddedFiles");
  if (names_it == pdf->catalog.names.end()) return;
  std::set<uint32_t> seen;
  walk_name_tree(*pdf, names_it->second, v.embedded_files, seen);
  std::printf("pdfview: found %zu embedded file(s)\n", v.embedded_files.size());
}

// Save flattened: render each page with annotations into a new PDF as images.
void save_flattened(Viewer& v) {
  if (!v.doc.loaded()) { v.toast = "No document"; return; }
  int npages = v.doc.page_count();
  const float scale = 150 / 72.0f;
  nanopdf::PdfWriter w;
  w.set_creator("nanopdf pdfview flattened");
  if (!w.copy_encryption(*v.doc.pdf())) {
    v.toast = "Flatten failed: cannot keep the password protection";
    return;
  }
  for (int p = 0; p < npages; ++p) {
    const pdfview::RenderedPage* rp = v.doc.render(p, scale);
    if (!rp || !rp->valid()) {
      v.toast = "Flatten failed: cannot draw page " + std::to_string(p + 1);
      return;
    }
    // Copy ARGB pixels and draw annotation overlays.
    std::vector<uint32_t> pixels = rp->argb;  // copy
    lvg_surface_view_t surf = lvg_surface_wrap(pixels.data(), pixels.size(),
                                               rp->width, rp->height,
                                               rp->width);
    lvg_canvas_t c = lvg_canvas_begin_view(&surf);
    // For pdf_to_screen, the page is now this picture and not in the window.
    const int saved_page = v.page, saved_rotation = v.rotation;
    const int saved_px = v.page_px, saved_py = v.page_py;
    const auto saved_scale = v.page_scale;
    v.page = p;
    v.rotation = 0;
    v.page_px = v.page_py = 0;
    v.page_scale = rp->scale;
    draw_annotations(v, &c, false);
    draw_redactions(v, &c, false);
    v.page = saved_page;
    v.rotation = saved_rotation;
    v.page_px = saved_px;
    v.page_py = saved_py;
    v.page_scale = saved_scale;
    // Convert ARGB to RGB for ImageData.
    std::vector<uint8_t> rgb((size_t)rp->width * rp->height * 3);
    for (int y = 0; y < rp->height; ++y) {
      const uint32_t* row = pixels.data() + (size_t)y * rp->width;
      uint8_t* dst = rgb.data() + (size_t)y * rp->width * 3;
      for (int x = 0; x < rp->width; ++x) {
        dst[x * 3 + 0] = (uint8_t)((row[x] >> 16) & 0xFF);
        dst[x * 3 + 1] = (uint8_t)((row[x] >> 8) & 0xFF);
        dst[x * 3 + 2] = (uint8_t)(row[x] & 0xFF);
      }
    }
    nanopdf::ImageData img;
    img.raw_data = std::move(rgb);
    img.width = rp->width;
    img.height = rp->height;
    img.channels = 3;
    img.format = nanopdf::ImageFormat::Unknown;
    const std::string name = w.add_image(img);
    nanopdf::PageSize size{0, 0};
    v.doc.page_size_points(p, &size.width, &size.height);
    w.add_page(size, [&](nanopdf::PageBuilder& page) {
      page.draw_image(name, 0, 0, size.width, size.height);
    });
  }
  std::string out = v.doc_path;
  size_t dot = out.find_last_of('.');
  out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".flattened.pdf";
  nanopdf::WriteResult wr = w.write_to_file(out);
  if (wr.success) {
    const char* slash = std::strrchr(out.c_str(), '/');
    v.toast = std::string("Flattened -> ") + (slash ? slash + 1 : out.c_str());
    if (!v.notes.empty()) v.toast += "  (without your sticky notes)";
    std::printf("pdfview: flattened %d pages -> %s\n", npages, out.c_str());
  } else {
    v.toast = "Flatten failed: " + wr.error;
  }
}

// Apply redaction marks to a Pdf and return the redacted output.
bool apply_redactions_to_doc(const std::vector<uint8_t>& src_data,
                              const std::string& password,
                              const std::vector<Viewer::RedactionMark>& marks,
                              std::vector<uint8_t>& output,
                              std::string& err, std::string& note) {
  nanopdf::Pdf pdf;
  pdf.password = password;
  if (!nanopdf::parse_from_memory(src_data.data(), src_data.size(), &pdf)) {
    err = "parse failed"; return false;
  }
  pdf.load_document_structure();
  // Add redaction annotations to the appropriate pages.
  for (const auto& rm : marks) {
    if (rm.page < 0 || rm.page >= (int)pdf.catalog.pages.size()) continue;
    auto& page = pdf.catalog.pages[rm.page];
    nanopdf::RedactionAnnotation ra;
    ra.rect = {std::min(rm.x1, rm.x2), std::min(rm.y1, rm.y2),
               std::max(rm.x1, rm.x2), std::max(rm.y1, rm.y2)};
    ra.overlay_color_r = 0.0; ra.overlay_color_g = 0.0; ra.overlay_color_b = 0.0;
    ra.has_overlay_color = true;
    page.redaction_annotations.push_back(ra);
  }
  std::vector<uint32_t> pictures;
  nanopdf::RedactionOptions options;
  options.font_dir = PDFVIEW_FONTS_DIR;
  options.picture_pages = &pictures;
  nanopdf::WriteResult wr =
      nanopdf::PdfWriter::apply_redactions(pdf, output, options);
  if (!pictures.empty()) {
    note = pictures.size() == 1 ? "  (now a picture: page " : "  (now pictures: pages ";
    for (size_t i = 0; i < pictures.size(); ++i) {
      note += (i ? ", " : "") + std::to_string(pictures[i]);
    }
    note += ")";
  }
  err = wr.error;
  return wr.success;
}

size_t session_annotation_count(const Viewer& v) {
  return v.markups.size() + v.notes.size() + v.shapes.size() + v.ink_strokes.size() +
         v.freetexts.size() + v.image_stamps.size();
}

// Add what was drawn on the pages in this session to a loaded document.
void add_session_annotations(const Viewer& v, nanopdf::PdfWriter& w) {
  for (const auto& n : v.notes) {
    // Note anchor is the top-left; give it a small icon-sized rect.
    w.add_text_annotation_to_existing_page(n.page, n.x, n.y - 18, 18, 18,
                                           n.text);
  }
  for (const auto& m : v.markups) {
    std::vector<nanopdf::QuadPoints> quads;
    for (const auto& q : m.quads)
      quads.push_back({q.x1, q.y1, q.x2, q.y2, q.x3, q.y3, q.x4, q.y4});
    nanopdf::TextMarkupConfig cfg;
    cfg.page = m.page;
    cfg.quads = quads;
    cfg.type = m.type;
    cfg.r = m.r; cfg.g = m.g; cfg.b = m.b;
    cfg.alpha = (m.type == nanopdf::MarkupType::Highlight) ? kHighlightAlpha : 1.0;
    w.add_text_markup_to_existing_page(m.page, cfg);
  }
  for (const auto& s : v.shapes) {
    if (s.kind == Viewer::ShapeKind::Rectangle) {
      nanopdf::SquareConfig cfg;
      cfg.page = s.page;
      cfg.x = std::min(s.x1, s.x2); cfg.y = std::min(s.y1, s.y2);
      cfg.width = std::abs(s.x2 - s.x1); cfg.height = std::abs(s.y2 - s.y1);
      cfg.r = s.r; cfg.g = s.g; cfg.b = s.b;
      cfg.fill_r = s.fill_r; cfg.fill_g = s.fill_g; cfg.fill_b = s.fill_b;
      cfg.fill_alpha = s.fill_alpha;
      cfg.line_width = s.line_width;
      w.add_square_to_existing_page(s.page, cfg);
    } else if (s.kind == Viewer::ShapeKind::Oval) {
      nanopdf::CircleConfig cfg;
      cfg.page = s.page;
      cfg.cx = (s.x1 + s.x2) / 2.0; cfg.cy = (s.y1 + s.y2) / 2.0;
      cfg.rx = std::abs(s.x2 - s.x1) / 2.0; cfg.ry = std::abs(s.y2 - s.y1) / 2.0;
      cfg.r = s.r; cfg.g = s.g; cfg.b = s.b;
      cfg.fill_r = s.fill_r; cfg.fill_g = s.fill_g; cfg.fill_b = s.fill_b;
      cfg.fill_alpha = s.fill_alpha;
      cfg.line_width = s.line_width;
      w.add_circle_to_existing_page(s.page, cfg);
    } else {
      nanopdf::LineConfig cfg;
      cfg.arrow = s.kind == Viewer::ShapeKind::Arrow;
      cfg.page = s.page;
      cfg.x1 = s.x1; cfg.y1 = s.y1; cfg.x2 = s.x2; cfg.y2 = s.y2;
      cfg.r = s.r; cfg.g = s.g; cfg.b = s.b;
      cfg.line_width = s.line_width;
      w.add_line_to_existing_page(s.page, cfg);
    }
  }
  for (const auto& ik : v.ink_strokes) {
    nanopdf::InkConfig cfg;
    cfg.page = ik.page;
    cfg.r = ik.r; cfg.g = ik.g; cfg.b = ik.b;
    cfg.alpha = ik.alpha;
    cfg.line_width = ik.line_width;
    std::vector<std::vector<std::pair<double,double>>> strokes;
    strokes.push_back(ik.points);
    cfg.strokes = strokes;
    w.add_ink_to_existing_page(ik.page, cfg);
  }
  for (const auto& ft : v.freetexts) {
    nanopdf::FreeTextConfig cfg;
    cfg.page = ft.page;
    cfg.x = ft.x; cfg.y = ft.y;
    cfg.width = ft.w; cfg.height = ft.h;
    cfg.text = ft.text;
    cfg.r = ft.r; cfg.g = ft.g; cfg.b = ft.b;
    cfg.page_rotation = v.doc.page_rotation(ft.page);
    cfg.font_size = kNoteFontSize;
    cfg.font_files = kTextFontPaths;
    cfg.lines = ft.lines;
    w.add_free_text_to_existing_page(ft.page, cfg);
  }
  for (const auto& is : v.image_stamps) {
    nanopdf::ImageStampConfig cfg;
    cfg.x = is.x; cfg.y = is.y;
    cfg.width = is.w; cfg.height = is.h;
    cfg.image_width = is.img_w; cfg.image_height = is.img_h;
    cfg.rgba.reserve(is.argb.size() * 4);
    for (uint32_t p : is.argb) {
      for (int shift : {16, 8, 0, 24}) cfg.rgba.push_back((uint8_t)(p >> shift));
    }
    cfg.page_rotation = v.doc.page_rotation(is.page);
    w.add_image_stamp_to_existing_page(is.page, cfg);
  }
}

// Write the document plus this session's markup annotations to a sibling
// "<name>.annotated.pdf" via a nanopdf incremental update. Sets v.toast.
void save_markups(Viewer& v) {
  if (session_annotation_count(v) == 0 && v.redactions.empty()) {
    v.toast = "No annotations to save";
    return;
  }
  // If we have redactions, use apply_redactions instead of incremental update.
  if (!v.redactions.empty()) {
    std::vector<uint8_t> redacted;
    std::string err, note;
    if (apply_redactions_to_doc(v.doc.data(), v.doc.password(), v.redactions,
                                redacted, err, note)) {
      std::string out = v.doc_path;
      size_t dot = out.find_last_of('.');
      out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".redacted.pdf";
      FILE* f = std::fopen(out.c_str(), "wb");
      if (f) {
        std::fwrite(redacted.data(), 1, redacted.size(), f);
        std::fclose(f);
        v.toast = std::string("Redacted -> ") + out + note;
        if (session_annotation_count(v) != 0) {
          v.toast += "  (without your other annotations)";
        }
        std::printf("pdfview: wrote %s (%zu bytes)\n", out.c_str(), redacted.size());
      } else {
        v.toast = "Redact write failed";
      }
    } else {
      v.toast = "Redact failed: " + err;
    }
    return;
  }
  nanopdf::PdfWriter w;
  std::string err;
  if (!w.load_existing(v.doc.data(), &err, v.doc.password())) {
    v.toast = "Save failed (load): " + err;
    return;
  }
  add_session_annotations(v, w);
  std::string out = v.doc_path;
  size_t dot = out.find_last_of('.');
  out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".annotated.pdf";
  nanopdf::WriteResult wr = w.write_incremental_to_file(out);
  if (wr.success) {
    const char* slash = std::strrchr(out.c_str(), '/');
    int n = (int)session_annotation_count(v);
    v.toast = std::string("Saved ") + std::to_string(n) +
              " annotation(s) -> " + (slash ? slash + 1 : out.c_str());
    std::printf("pdfview: wrote %s\n", out.c_str());
  } else {
    v.toast = "Save failed: " + wr.error;
  }
}

// Parse a page range string like "1-5,7,9-12" and return 0-based indices.
std::vector<int> parse_page_range(const std::string& spec, int max_page) {
  std::vector<int> pages;
  size_t pos = 0;
  while (pos < spec.size()) {
    size_t comma = spec.find(',', pos);
    std::string seg = spec.substr(pos, comma == std::string::npos ? comma : comma - pos);
    pos = (comma == std::string::npos) ? spec.size() : comma + 1;
    size_t dash = seg.find('-');
    int a = std::atoi(seg.substr(0, dash).c_str()) - 1;
    if (dash == std::string::npos) {
      if (a >= 0 && a < max_page) pages.push_back(a);
    } else {
      int b = std::atoi(seg.substr(dash + 1).c_str()) - 1;
      if (a > b) std::swap(a, b);
      for (int i = std::max(0, a); i <= std::min(b, max_page - 1); ++i)
        pages.push_back(i);
    }
  }
  return pages;
}

constexpr size_t kMaxNoteBytes = 240;
constexpr size_t kMaxAddedTextBytes = 4000;  // on the page, where it wraps

// Add the clipboard to a note, as one line and as far as it fits.
void paste_text(lui_window_t* win, std::string& to, size_t limit = kMaxNoteBytes) {
  char* text = lui_window_clipboard_get_text(win);
  if (!text) return;
  for (const char* p = text; *p;) {
    int n = 1;
    while (((unsigned char)p[n] & 0xC0) == 0x80) ++n;
    if (to.size() + (size_t)n > limit) break;
    if ((unsigned char)*p < 0x20 || *p == 0x7F) {
      if (!to.empty() && to.back() != ' ') to += ' ';
    } else {
      to.append(p, (size_t)n);
    }
    p += n;
  }
  std::free(text);
}

// Export: save annotated (default), export with page range, encrypt, stamp, or open URL.
void do_export(Viewer& v, const std::string& raw) {
  if (v.export_mode == 6) {
    // Image stamp mode: load the selected image.
    std::string path = raw;
    if (path.empty()) {
      // Try zenity for file dialog.
      FILE* fp = popen("zenity --file-selection --file-filter=\"Images (*.png *.jpg)\" --title=\"Select image to stamp\" 2>/dev/null", "r");
      if (fp) {
        char buf[4096] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
          size_t n = strlen(buf);
          while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r')) buf[--n] = 0;
          if (n > 0) path = buf;
        }
        pclose(fp);
      }
      if (path.empty()) { v.toast = "No image selected"; return; }
    }
    // Load the image.
    int w = 0, h = 0, nch = 0;
    unsigned char* data = stbi_load(path.c_str(), &w, &h, &nch, 4);
    if (!data) { v.toast = std::string("Cannot load: ") + path; return; }
    // Store in image_stamps.
    Viewer::ImageStamp is;
    is.page = v.page;
    is.img_w = w; is.img_h = h;
    // Scale image to fit within ~200pt wide on the page.
    double page_w = 612, page_h = 792;
    v.doc.page_size_points(v.page, &page_w, &page_h);
    double max_dim = std::min(page_w * 0.4, 200.0);
    double scale = std::min(max_dim / w, max_dim / h);
    is.w = w * scale; is.h = h * scale;
    if (v.doc.page_rotation(v.page) % 180) std::swap(is.w, is.h);  // upright as shown
    // Place at center of viewport.
    double left, bottom, right, top;
    v.doc.page_box(v.page, &left, &bottom, &right, &top);
    is.x = left + (right - left - is.w) / 2;
    is.y = bottom + (top - bottom - is.h) / 2;
    // Convert RGBA to ARGB for our rendering.
    is.argb.resize((size_t)w * h);
    for (int y = 0; y < h; ++y) {
      const unsigned char* src = data + (size_t)y * w * 4;
      for (int x = 0; x < w; ++x) {
        unsigned char r = src[x*4+0], g = src[x*4+1], b = src[x*4+2], a = src[x*4+3];
        is.argb[(size_t)y * w + x] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
      }
    }
    stbi_image_free(data);
    v.image_stamps.push_back(is);
    // Enter placement mode - click on page to place.
    v.stamp_placing = true;
    v.toast = "Image loaded: click on the page to place it";
    return;
  }
  if (v.export_mode == 5) {
    // Encrypt mode: re-import all pages with encryption.
    std::string password = raw;
    if (password.empty()) { v.toast = "No password given"; return; }
    const nanopdf::Pdf* pdf = v.doc.pdf();
    if (!pdf) { v.toast = "No PDF data"; return; }
    nanopdf::PdfWriter w;
    w.set_creator("nanopdf pdfview encrypted");
    nanopdf::EncryptionConfig ec;
    ec.algorithm = nanopdf::EncryptionAlgorithm::AES_256;
    ec.user_password = password;
    ec.owner_password = password;
    ec.permissions = nanopdf::UserPermissions::all_allowed();
    w.set_encryption(ec);
    std::vector<int> all;
    for (int i = 0; i < v.doc.page_count(); ++i) all.push_back(i);
    int imported = w.import_pages_from(*pdf, all);
    if (imported <= 0) { v.toast = "Encrypt failed: no pages imported"; return; }
    std::string out = v.doc_path;
    size_t dot = out.find_last_of('.');
    out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".encrypted.pdf";
    nanopdf::WriteResult wr = w.write_to_file(out);
    if (wr.success) {
      const char* slash = std::strrchr(out.c_str(), '/');
      v.toast = std::string("Encrypted -> ") + (slash ? slash + 1 : out.c_str());
      std::printf("pdfview: encrypted with AES-256 -> %s\n", out.c_str());
    } else {
      v.toast = "Encrypt failed: " + wr.error;
    }
    return;
  }
  if (v.export_mode == 4) {
    // Print mode: send page range to lp.
    if (v.doc_path.empty()) { v.toast = "No document"; return; }
    std::string range = raw.empty() || raw == "all" ? "" : raw;
    std::string cmd = "lp";
    if (!range.empty()) {
      // Convert "1-5,7,9" to lp page range format "1-5,7,9"
      cmd += " -o page-ranges=\"" + range + "\"";
    }
    cmd += " \"" + v.doc_path + "\" 2>/dev/null";
    int rc = std::system(cmd.c_str());
    if (rc == 0) {
      const char* slash = std::strrchr(v.doc_path.c_str(), '/');
      v.toast = std::string("Printing ") + (slash ? slash + 1 : v.doc_path.c_str()) +
                (range.empty() ? "" : " pages " + range);
    } else {
      v.toast = "Print failed (lp not available?)";
    }
    return;
  }
  if (v.export_mode == 3) {
    // Link mode: create a link annotation from the selected text.
    if (v.sel_page >= 0 && !v.sel_quads.empty() && !raw.empty()) {
      nanopdf::PdfWriter w;
      std::string err;
      if (w.load_existing(v.doc.data(), &err, v.doc.password())) {
        // Compute bounding rect of all selected quads.
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (const auto& q : v.sel_quads) {
          x0 = std::min(x0, q.x); y0 = std::min(y0, q.y);
          x1 = std::max(x1, q.x + q.width); y1 = std::max(y1, q.y + q.height);
        }
        nanopdf::LinkConfig lc;
        lc.x = x0; lc.y = y0;
        lc.width = x1 - x0; lc.height = y1 - y0;
        lc.uri = raw;
        lc.action = nanopdf::LinkAction::URI;
        lc.show_border = false;
        w.add_link_to_existing_page(v.sel_page, lc);
        std::string out = v.doc_path;
        size_t dot = out.find_last_of('.');
        out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".linked.pdf";
        nanopdf::WriteResult wr = w.write_incremental_to_file(out);
        if (wr.success) {
          v.toast = "Link added -> " + out;
          std::printf("pdfview: added link to %s\n", out.c_str());
        } else {
          v.toast = "Link save failed: " + wr.error;
        }
      } else {
        v.toast = "Link failed: " + err;
      }
      v.sel_page = -1; v.sel_quads.clear(); v.sel_text.clear();
    }
    return;
  }
  if (v.export_mode == 2) {
    // URL mode: download PDF via curl/wget and open it.
    v.toast = std::string("Downloading: ") + raw + " ...";
    std::printf("pdfview: downloading %s\n", raw.c_str());
    std::string tmp = "/tmp/pdfview_url_XXXXXX";
    int fd = mkstemp(&tmp[0]);
    if (fd < 0) { v.toast = "Download failed: temp file error"; return; }
    std::string cmd;
    if (std::system("which curl >/dev/null 2>&1") == 0)
      cmd = "curl -sLo \"" + tmp + "\" \"" + raw + "\" 2>/dev/null";
    else if (std::system("which wget >/dev/null 2>&1") == 0)
      cmd = "wget -qO \"" + tmp + "\" \"" + raw + "\" 2>/dev/null";
    else
      { close(fd); v.toast = "Download failed: need curl or wget"; return; }
    int rc = std::system(cmd.c_str());
    close(fd);
    if (rc != 0) { v.toast = "Download failed"; return; }
    if (v.doc.load_file(tmp.c_str())) {
      const char* slash = std::strrchr(raw.c_str(), '/');
      v.title = slash ? slash + 1 : raw.c_str();
      v.doc_path = tmp;
      v.page = 0;
      v.scroll_x = v.scroll_y = 0;
      v.fit_width = true;
      v.rotation = 0;
      v.bookmarks.assign(v.doc.page_count(), false);
      schedule_page_render(v);
      v.toast = std::string("Opened: ") + v.title;
      std::printf("pdfview: loaded %s (%d pages)\n", v.title.c_str(), v.doc.page_count());
    } else if (v.doc.needs_password() && v.interactive) {
      open_password_prompt(v, tmp, false);
    } else {
      v.toast = "Downloaded PDF failed to load";
    }
    return;
  }
  std::string path = v.doc_path;
  std::vector<int> page_indices;
  bool has_range = false;
  // Check for "path:range" syntax.
  size_t colon = raw.find(':');
  if (colon != std::string::npos) {
    path = raw.substr(0, colon);
    std::string range = raw.substr(colon + 1);
    page_indices = parse_page_range(range, v.doc.page_count());
    has_range = !page_indices.empty();
  } else if (!raw.empty()) {
    path = raw;
  }
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || raw.find('.') == std::string::npos)
    path += ".pdf";

  if (has_range) {
    // Export with page selection using split_pages.
    std::vector<uint8_t> output;
    const nanopdf::Pdf* pdf = v.doc.pdf();
    if (!pdf) { v.toast = "Export failed: no PDF data"; return; }
    nanopdf::WriteResult wr = nanopdf::PdfWriter::split_pages(*pdf, page_indices, output);
    if (wr.success) {
      FILE* f = std::fopen(path.c_str(), "wb");
      if (f) {
        std::fwrite(output.data(), 1, output.size(), f);
        std::fclose(f);
        const char* slash = std::strrchr(path.c_str(), '/');
        v.toast = std::string("Exported ") + std::to_string(page_indices.size()) +
                  " page(s) -> " + (slash ? slash + 1 : path.c_str());
        std::printf("pdfview: exported %zu pages to %s\n", page_indices.size(), path.c_str());
      } else {
        v.toast = "Export failed: cannot write " + path;
      }
    } else {
      v.toast = "Export failed: " + wr.error;
    }
  } else if (!v.redactions.empty()) {
    // Apply redactions and export.
    std::vector<uint8_t> redacted;
    std::string err, note;
    if (apply_redactions_to_doc(v.doc.data(), v.doc.password(), v.redactions,
                                redacted, err, note)) {
      std::string path = raw.empty() ? v.doc_path : raw;
      size_t dot = path.find_last_of('.');
      if (dot == std::string::npos) path += ".redacted.pdf";
      else path = path.substr(0, dot) + ".redacted.pdf";
      FILE* f = std::fopen(path.c_str(), "wb");
      if (f) {
        std::fwrite(redacted.data(), 1, redacted.size(), f);
        std::fclose(f);
        const char* slash = std::strrchr(path.c_str(), '/');
        v.toast = std::string("Redacted -> ") + (slash ? slash + 1 : path.c_str()) + note;
      } else {
        v.toast = "Write failed";
      }
    } else {
      v.toast = "Redact failed: " + err;
    }
  } else {
    // Save annotated PDF as default.
    nanopdf::PdfWriter w;
    std::string err;
    if (!w.load_existing(v.doc.data(), &err, v.doc.password())) {
      v.toast = "Export failed (load): " + err;
      return;
    }
    add_session_annotations(v, w);
    nanopdf::WriteResult wr = w.write_incremental_to_file(path);
    if (wr.success) {
      const char* slash = std::strrchr(path.c_str(), '/');
      v.toast = std::string("Exported -> ") + (slash ? slash + 1 : path.c_str());
    } else {
      v.toast = "Export failed: " + wr.error;
    }
  }
}

// Load a document and reset view state. @win may be null (headless modes).
void close_password_prompt(Viewer& v) {
  v.password_active = false;
  v.password_wrong = false;
  std::fill(v.password_buf.begin(), v.password_buf.end(), '\0');
  v.password_buf.clear();
}

// Ask for the password of @path; the current document stays open meanwhile.
void open_password_prompt(Viewer& v, const std::string& path, bool wrong) {
  close_password_prompt(v);
  v.password_active = true;
  v.password_wrong = wrong;
  v.password_path = path;
  v.password_page = 0;
}

bool load_document(Viewer& v, lui_window_t* win, const char* path,
                   const std::string& password) {
  if (!v.doc.load_file(path, password)) {
    std::fprintf(stderr, "pdfview: %s\n", v.doc.error().c_str());
    if (v.doc.needs_password() && v.interactive) {
      open_password_prompt(v, path, !password.empty());
    } else {
      close_password_prompt(v);
      v.toast = "Cannot open: " + v.doc.error();
    }
    return false;
  }
  close_password_prompt(v);
  const char* slash = std::strrchr(path, '/');
  v.title = slash ? slash + 1 : path;
  v.doc_path = path;
  v.markups.clear();
  v.notes.clear();
  v.shapes.clear();
  v.ink_strokes.clear();
  v.ink_drawing = false;
  v.current_ink = nullptr;
  v.undo_stack.clear();
  v.redo_stack.clear();
  v.note_placing = false;
  v.note_typing = false;
  v.freetext_placing = false;
  v.freetext_typing = false;
  v.image_stamps.clear();
  v.stamp_placing = false;
  v.shape_placing = false;
  v.editing_field = false;
  v.redact_mode = false;
  v.redactions.clear();
  v.anno_sel = -1;
  v.bookmarks.assign(v.doc.page_count(), false);
  v.extract_text.clear();
  v.extract_dirty = true;
  load_embedded_files(v);  // the Files tab is enabled only if there are some
  v.page = 0;
  v.scroll_x = 0;
  v.scroll_y = 0;
  v.fit_width = true;
  v.rotation = 0;
  v.sidebar_scroll = 0;
  v.thumb_scroll = 0;
  v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;  // Pages if no bookmarks
  schedule_page_render(v);
  // Add to recent files list.
  {
    auto it = std::find(v.recent_files.begin(), v.recent_files.end(), std::string(path));
    if (it != v.recent_files.end()) v.recent_files.erase(it);
    v.recent_files.insert(v.recent_files.begin(), path);
    if ((int)v.recent_files.size() > Viewer::kMaxRecent)
      v.recent_files.resize(Viewer::kMaxRecent);
  }
  save_session(v.doc_path, v.page);
  if (win) lui_window_set_title(win, v.title.c_str());
  std::printf("pdfview: loaded %s (%d pages)\n", path, v.doc.page_count());
  return true;
}

// Try the password typed into the prompt.
void submit_password(Viewer& v, lui_window_t* win) {
  if (v.password_buf.empty()) return;
  const std::string path = v.password_path;
  const std::string password = v.password_buf;
  const int page = v.password_page;
  if (load_document(v, win, path.c_str(), password)) {
    if (page > 0) go_to_page(v, page);
  } else {
    v.password_page = page;
  }
}

// Handle @event while the password prompt is open. Returns true if it was
// input meant for the prompt, which then hides it from everything behind.
bool password_prompt_event(Viewer& v, lui_window_t* win,
                           const lui_event_t& event) {
  auto pop_char = [&v] {
    while (!v.password_buf.empty()) {
      const unsigned char last = (unsigned char)v.password_buf.back();
      v.password_buf.pop_back();
      if ((last & 0xC0) != 0x80) break;  // the first byte of the character
    }
  };
  auto type = [&v](const char* text) {
    for (; *text; ++text) {
      if ((unsigned char)*text >= 0x20 && *text != 0x7F)
        v.password_buf += *text;
    }
  };
  switch (event.type) {
    case LUI_EVENT_KEY_DOWN: {
      const int k = event.data.key.key;
      const bool ctrl = (event.data.key.mods & LUI_MOD_CTRL) != 0;
      if (k == LUI_KEY_ESCAPE) {
        close_password_prompt(v);
      } else if (k == LUI_KEY_RETURN) {
        submit_password(v, win);
      } else if (k == LUI_KEY_BACKSPACE) {
        pop_char();
      } else if (ctrl && (k == 'v' || k == 'V')) {
        if (char* text = lui_window_clipboard_get_text(win)) {
          type(text);
          std::free(text);
        }
      }
      return true;
    }
    case LUI_EVENT_TEXT_INPUT:
      type(event.data.text.text);
      return true;
    case LUI_EVENT_MOUSE_DOWN: {
      const int x = (int)event.data.mouse_button.x;
      const int y = (int)event.data.mouse_button.y;
      auto hit = [x, y](const lvg_rect_t& r) {
        return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
      };
      if (event.data.mouse_button.button != LUI_MOUSE_LEFT) return true;
      if (hit(v.password_open_btn)) {
        submit_password(v, win);
      } else if (hit(v.password_cancel_btn)) {
        close_password_prompt(v);
      }
      return true;
    }
    case LUI_EVENT_MOUSE_MOVE:
      v.mouse_x = (int)event.data.mouse_move.x;
      v.mouse_y = (int)event.data.mouse_move.y;
      return true;
    case LUI_EVENT_MOUSE_UP:
    case LUI_EVENT_SCROLL:
      return true;
    default:
      return false;
  }
}

// Show a native Open dialog (xdg-desktop-portal) and load the chosen PDF.
void open_via_dialog(Viewer& v, lui_window_t* win) {
#if PDFVIEW_HAVE_NFD
  nfdu8char_t* out = nullptr;
  const nfdu8filteritem_t filters[1] = {{"PDF Document", "pdf"}};
  nfdresult_t r = NFD_OpenDialogU8(&out, filters, 1, nullptr);
  if (r == NFD_OKAY && out) {
    load_document(v, win, out);
    NFD_FreePathU8(out);
  } else if (r == NFD_ERROR) {
    std::fprintf(stderr, "pdfview: open dialog error: %s\n", NFD_GetError());
  }
#else
  (void)v;
  (void)win;
  std::fprintf(stderr, "pdfview: built without native file dialog\n");
#endif
}

#if PDFVIEW_HAVE_MCP
// ---- MCP server: let an LLM/agent drive + inspect the live viewer ----------
// Tool handlers run on the main thread during lui_mcp_poll(), so they mutate
// the Viewer directly and set *dirty to request a redraw.
struct McpCtx {
  Viewer* v = nullptr;
  bool* dirty = nullptr;
  int content_h = 700;  // approximate; draw() re-clamps scroll
};

std::string json_escape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char b[8];
          std::snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else {
          o += (char)c;
        }
    }
  }
  return o;
}

char* mcp_text(const std::string& text) {
  std::string r = "[{\"type\":\"text\",\"text\":\"" + json_escape(text) + "\"}]";
  char* out = (char*)std::malloc(r.size() + 1);
  if (out) std::memcpy(out, r.c_str(), r.size() + 1);
  return out;
}

std::string hits_to_text(const std::vector<pdfview::RegionHit>& hits) {
  std::string t = std::to_string(hits.size()) + " hit(s):\n";
  char b[256];
  for (const auto& h : hits) {
    const char* k = h.kind == pdfview::RegionHit::Text    ? "text"
                    : h.kind == pdfview::RegionHit::Image  ? "image"
                                                           : "annot";
    std::snprintf(b, sizeof(b), "  [%s] %s  rect=%.0f,%.0f %.0fx%.0f obj=%d\n", k,
                  h.label.c_str(), h.rect.x, h.rect.y, h.rect.width,
                  h.rect.height, h.obj_num);
    t += b;
  }
  return t;
}

void tool_viewer_state(const char*, int, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  Viewer& v = *m->v;
  char buf[512];
  std::snprintf(
      buf, sizeof(buf),
      "doc: %s\npage: %d / %d\nzoom: %d%%\nsidebar: %s\npanel: %s\ndebug_mode: %s",
      v.title.empty() ? "(none)" : v.title.c_str(),
      v.doc.loaded() ? v.page + 1 : 0, v.doc.page_count(),
      (int)std::lround(v.zoom * 100.0f / (96.0f / 72.0f)),
      v.show_sidebar ? (v.sidebar_mode == 0 ? "outline" : "pages") : "hidden",
      v.right_panel == 1 ? "info" : v.right_panel == 2 ? "revisions"
                           : v.right_panel == 3 ? "debug" : "none",
      v.debug_mode ? "on" : "off");
  *out = mcp_text(buf);
  *olen = -1;
}

void tool_goto_page(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  lui_json_t* j = lui_json_parse(a, al);
  int page = lui_json_int(lui_json_get(j, "page"));
  lui_json_free(j);
  go_to_page(*m->v, page - 1);
  *m->dirty = true;
  *out = mcp_text("now on page " + std::to_string(m->v->page + 1));
  *olen = -1;
}

void tool_set_zoom(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  Viewer& v = *m->v;
  lui_json_t* j = lui_json_parse(a, al);
  const char* fit = lui_json_string(lui_json_get(j, "fit"));
  lui_json_t* z = lui_json_get(j, "zoom");
  if (fit && std::strcmp(fit, "width") == 0) {
    v.fit_width = true;
  } else if (fit && std::strcmp(fit, "page") == 0) {
    v.fit_width = false;
    v.zoom = fit_page_zoom(v, 760, m->content_h);
  } else if (fit && std::strcmp(fit, "100") == 0) {
    v.fit_width = false;
    v.zoom = 96.0f / 72.0f;
  } else if (z) {
    v.fit_width = false;
    v.zoom = clampf((float)(lui_json_number(z) / 100.0 * (96.0 / 72.0)), kMinZoom,
                    kMaxZoom);
  }
  schedule_page_render(v);
  lui_json_free(j);
  *m->dirty = true;
  *out = mcp_text("zoom set");
  *olen = -1;
}

void tool_open(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  lui_json_t* j = lui_json_parse(a, al);
  const char* path = lui_json_string(lui_json_get(j, "path"));
  std::string res;
  if (path && load_document(*m->v, nullptr, path)) {
    res = "opened " + std::string(path) + " (" +
          std::to_string(m->v->doc.page_count()) + " pages)";
    *m->dirty = true;
  } else if (path && m->v->doc.needs_password()) {
    res = std::string(path) + " needs a password";
    if (m->v->password_active) res += "; the viewer window is asking for it";
    *m->dirty = true;
  } else {
    res = "failed to open: " + std::string(path ? path : "(no path)");
  }
  lui_json_free(j);
  *out = mcp_text(res);
  *olen = -1;
}

void tool_search(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  Viewer& v = *m->v;
  lui_json_t* j = lui_json_parse(a, al);
  const char* term = lui_json_string(lui_json_get(j, "term"));
  v.query = term ? term : "";
  lui_json_free(j);
  run_search(v, 0, +1, m->content_h);
  *m->dirty = true;
  std::string res =
      v.match_page >= 0
          ? std::to_string(v.match_quads.size()) + " match(es); jumped to page " +
                std::to_string(v.match_page + 1)
          : "no matches for \"" + v.query + "\"";
  *out = mcp_text(res);
  *olen = -1;
}

void tool_inspect_region(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  Viewer& v = *m->v;
  lui_json_t* j = lui_json_parse(a, al);
  lui_json_t* pj = lui_json_get(j, "page");
  int page = pj ? lui_json_int(pj) - 1 : v.page;
  double x1 = lui_json_number(lui_json_get(j, "x1"));
  double y1 = lui_json_number(lui_json_get(j, "y1"));
  double x2 = lui_json_number(lui_json_get(j, "x2"));
  double y2 = lui_json_number(lui_json_get(j, "y2"));
  lui_json_free(j);
  go_to_page(v, page);
  v.debug_hits = pdfview::inspect_region(v.doc, page, x1, y1, x2, y2);
  v.debug_page = page;
  v.debug_sel = -1;
  v.debug_dump.clear();
  v.debug_mode = true;
  v.right_panel = 3;
  *m->dirty = true;
  *out = mcp_text(hits_to_text(v.debug_hits));
  *olen = -1;
}

void tool_dump_object(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  lui_json_t* j = lui_json_parse(a, al);
  int obj = lui_json_int(lui_json_get(j, "obj"));
  lui_json_t* gj = lui_json_get(j, "gen");
  int gen = gj ? lui_json_int(gj) : 0;
  lui_json_free(j);
  *out = mcp_text(
      pdfview::dump_object(m->v->doc, (uint32_t)obj, (uint16_t)gen));
  *olen = -1;
}

void tool_highlight_object(const char* a, int al, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  Viewer& v = *m->v;
  lui_json_t* j = lui_json_parse(a, al);
  lui_json_t* pj = lui_json_get(j, "page");
  int page = pj ? lui_json_int(pj) - 1 : v.page;
  int obj = lui_json_int(lui_json_get(j, "obj"));
  lui_json_free(j);
  go_to_page(v, page);
  v.debug_hits = pdfview::find_object_placements(v.doc, page, (uint32_t)obj);
  v.debug_page = page;
  v.debug_sel = -1;
  v.debug_mode = true;
  v.right_panel = 3;
  *m->dirty = true;
  *out = mcp_text("object " + std::to_string(obj) + ": " +
                  hits_to_text(v.debug_hits));
  *olen = -1;
}

void tool_clear_highlight(const char*, int, void* u, char** out, int* olen) {
  McpCtx* m = (McpCtx*)u;
  m->v->debug_hits.clear();
  m->v->debug_page = -1;
  m->v->debug_sel = -1;
  m->v->debug_dump.clear();
  m->v->match_quads.clear();
  m->v->match_page = -1;
  *m->dirty = true;
  *out = mcp_text("cleared");
  *olen = -1;
}

void tool_sign(const char* a, int al, void* u, char** out, int* olen) {
  const Viewer& v = *((McpCtx*)u)->v;
  lui_json_t* j = lui_json_parse(a, al);
  auto str = [&](const char* k) -> std::string {
    const char* s = lui_json_string(lui_json_get(j, k));
    return s ? s : "";
  };
  pdfview::SignOptions o;
  std::string in = str("in"), outp = str("out");
  o.p12_path = str("p12");
  o.p12_password = str("pass");
  o.cert_pem_path = str("cert");
  o.key_pem_path = str("key");
  o.key_password = str("keypass");
  o.pdf_password = str("pdf_pass");
  if (o.pdf_password.empty() && in == v.doc.path()) {
    o.pdf_password = v.doc.password();
  }
  if (!str("reason").empty()) o.reason = str("reason");
  if (!str("location").empty()) o.location = str("location");
  if (!str("field").empty()) o.field_name = str("field");
  std::string tsa = str("tsa");
  if (!tsa.empty()) {
    std::string preset = pdfview::tsa_url_for(tsa);
    o.tsa_url = preset.empty() ? tsa : preset;
  }
  o.tsa_username = str("tsa_user");
  o.tsa_password = str("tsa_pass");
  lui_json_free(j);
  if (in.empty() || outp.empty()) {
    *out = mcp_text("error: 'in' and 'out' paths are required");
    *olen = -1;
    return;
  }
  pdfview::SignResult r = pdfview::sign_pdf_file(in, outp, o);
  std::string msg;
  if (r.ok) {
    msg = "signed by '" + r.signer_name + "' -> " + outp;
    if (r.timestamped) msg += "  (RFC 3161 timestamped via " +
                              r.timestamp_authority + ")";
  } else {
    msg = "sign failed: " + r.error;
  }
  *out = mcp_text(msg);
  *olen = -1;
}

void tool_opentimestamp(const char* a, int al, void* /*u*/, char** out,
                        int* olen) {
  lui_json_t* j = lui_json_parse(a, al);
  const char* in = lui_json_string(lui_json_get(j, "in"));
  const char* outp = lui_json_string(lui_json_get(j, "out"));
  std::string inp = in ? in : "";
  std::string outpath = outp ? outp : (inp + ".ots");
  lui_json_free(j);
  std::string msg;
  FILE* f = inp.empty() ? nullptr : std::fopen(inp.c_str(), "rb");
  if (!f) {
    msg = "error: cannot open 'in'";
  } else {
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data((size_t)(n > 0 ? n : 0));
    if (n > 0 && std::fread(data.data(), 1, (size_t)n, f) != (size_t)n) n = -1;
    std::fclose(f);
    std::string err;
    std::vector<uint8_t> ots =
        (n < 0) ? std::vector<uint8_t>()
                : pdfview::opentimestamps_stamp(data, &err);
    if (ots.empty()) {
      msg = "OpenTimestamps failed: " + err;
    } else {
      FILE* of = std::fopen(outpath.c_str(), "wb");
      if (of) {
        std::fwrite(ots.data(), 1, ots.size(), of);
        std::fclose(of);
        msg = "wrote OpenTimestamps proof (" + std::to_string(ots.size()) +
              " bytes) -> " + outpath;
      } else {
        msg = "error: cannot write " + outpath;
      }
    }
  }
  *out = mcp_text(msg);
  *olen = -1;
}

lui_mcp_t* mcp_start(Viewer& v, bool* dirty, int port, lvg_surface_t* surface) {
  static McpCtx ctx;
  ctx.v = &v;
  ctx.dirty = dirty;
  lui_mcp_config_t cfg;
  cfg.transport = LUI_MCP_HTTP;
  cfg.host = "127.0.0.1";
  cfg.port = port;
  lui_mcp_t* mcp = lui_mcp_create(&cfg);
  if (!mcp) return nullptr;
  lui_mcp_set_context(mcp, nullptr, (struct lui_surface*)surface);
  auto reg = [&](const char* n, const char* d, const char* s,
                 lui_mcp_tool_handler_fn h) {
    lui_mcp_register_tool(mcp, n, d, s, h, &ctx);
  };
  const char* obj_only = "{\"type\":\"object\",\"properties\":{}}";
  reg("viewer_state", "Current viewer state (doc, page, zoom, panels).",
      obj_only, tool_viewer_state);
  reg("goto_page", "Navigate to a 1-based page number.",
      "{\"type\":\"object\",\"properties\":{\"page\":{\"type\":\"integer\"}},"
      "\"required\":[\"page\"]}",
      tool_goto_page);
  reg("set_zoom",
      "Set zoom: {zoom:percent} or {fit:\"width\"|\"page\"|\"100\"}.",
      "{\"type\":\"object\",\"properties\":{\"zoom\":{\"type\":\"number\"},"
      "\"fit\":{\"type\":\"string\"}}}",
      tool_set_zoom);
  reg("open", "Open a PDF by file path.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
      "\"required\":[\"path\"]}",
      tool_open);
  reg("search", "Search the document; jumps to + highlights the first match.",
      "{\"type\":\"object\",\"properties\":{\"term\":{\"type\":\"string\"}},"
      "\"required\":[\"term\"]}",
      tool_search);
  // Note: lightui registers built-in canvas tools (incl. "inspect_region"), so
  // the PDF debug tools are prefixed "pdf_" to avoid name collisions.
  reg("pdf_inspect_region",
      "Report PDF objects (text+font+obj, images, annotations) in a page-space "
      "rect and highlight them in the viewer.",
      "{\"type\":\"object\",\"properties\":{\"page\":{\"type\":\"integer\"},"
      "\"x1\":{\"type\":\"number\"},\"y1\":{\"type\":\"number\"},"
      "\"x2\":{\"type\":\"number\"},\"y2\":{\"type\":\"number\"}},"
      "\"required\":[\"x1\",\"y1\",\"x2\",\"y2\"]}",
      tool_inspect_region);
  reg("pdf_dump_object", "Pretty-print an arbitrary PDF object by number.",
      "{\"type\":\"object\",\"properties\":{\"obj\":{\"type\":\"integer\"},"
      "\"gen\":{\"type\":\"integer\"}},\"required\":[\"obj\"]}",
      tool_dump_object);
  reg("pdf_highlight_object",
      "Highlight where a PDF object (image XObject / font) is drawn on a page.",
      "{\"type\":\"object\",\"properties\":{\"page\":{\"type\":\"integer\"},"
      "\"obj\":{\"type\":\"integer\"}},\"required\":[\"obj\"]}",
      tool_highlight_object);
  reg("pdf_clear_highlight", "Clear all debug/search highlights.", obj_only,
      tool_clear_highlight);
  reg("pdf_sign",
      "Digitally sign a PDF (PKCS#7/CMS detached) with an optional RFC 3161 "
      "timestamp. Credentials: a PKCS#12 ({p12,pass}) or PEM ({cert,key,"
      "keypass}). TSA presets for 'tsa': digicert, globalsign, sectigo, "
      "freetsa (or a full URL).",
      "{\"type\":\"object\",\"properties\":{\"in\":{\"type\":\"string\"},"
      "\"out\":{\"type\":\"string\"},\"p12\":{\"type\":\"string\"},"
      "\"pass\":{\"type\":\"string\"},\"cert\":{\"type\":\"string\"},"
      "\"key\":{\"type\":\"string\"},\"keypass\":{\"type\":\"string\"},"
      "\"pdf_pass\":{\"type\":\"string\"},"
      "\"reason\":{\"type\":\"string\"},\"location\":{\"type\":\"string\"},"
      "\"field\":{\"type\":\"string\"},\"tsa\":{\"type\":\"string\"},"
      "\"tsa_user\":{\"type\":\"string\"},\"tsa_pass\":{\"type\":\"string\"}},"
      "\"required\":[\"in\",\"out\"]}",
      tool_sign);
  reg("pdf_opentimestamp",
      "Create an OpenTimestamps (Bitcoin-anchored) proof of a file's SHA-256 "
      "via a public calendar; writes a detached '<in>.ots' (or 'out').",
      "{\"type\":\"object\",\"properties\":{\"in\":{\"type\":\"string\"},"
      "\"out\":{\"type\":\"string\"}},\"required\":[\"in\"]}",
      tool_opentimestamp);
  return mcp;
}
#endif  // PDFVIEW_HAVE_MCP

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // unbuffered: progress visible live
  // Register nanopdf's bundled substitute + CJK fonts so rendering resolves
  // Standard-14 and Japanese glyphs (shared fonts, no compile-time embedding).
  int nfonts = pdfview::register_bundled_fonts(PDFVIEW_FONTS_DIR);
  std::fprintf(stderr, "pdfview: registered %d bundled font faces\n", nfonts);

  // Headless render-path self-test (no window/X11).
  if (argc > 1 && std::strcmp(argv[1], "--selftest") == 0) {
    const char* out = (argc > 2) ? argv[2] : "/tmp/pdfview_selftest.ppm";
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    lvg_canvas_t c = lvg_canvas_begin(s);
    lvg_canvas_clear(&c, kBgColor);
    lvg_canvas_fill_rect(&c, 0, 0, s->width, kToolbarH, kToolbarColor);
    const lvg_pointf_t pts[] = {{100, 100}, {300, 100}, {300, 300}, {100, 300},
                                {160, 160}, {160, 240}, {240, 240}, {240, 160}};
    const int clens[] = {4, 4};
    lvg_canvas_fill_polygonsf_ex(&c, pts, 8, clens, 2,
                                 LVG_COLOR_RGB(0x4A, 0x9E, 0xFF),
                                 LVG_FILL_RULE_NONZERO);
    dump_surface_ppm(s, out);
    std::fprintf(stderr, "selftest: wrote %dx%d to %s\n", s->width, s->height,
                 out);
    lvg_surface_destroy(s);
    return 0;
  }

  // Headless single-page render check.
  //   pdfview --renderpage <pdf> <page1based> <out.ppm> [scale]
  if (argc > 1 && std::strcmp(argv[1], "--renderpage") == 0) {
    if (argc < 5) {
      std::fprintf(stderr,
                   "usage: pdfview --renderpage <pdf> <page> <out.ppm> "
                   "[scale]\n");
      return 2;
    }
    int page1 = std::atoi(argv[3]);
    float scale = (argc > 5) ? (float)std::atof(argv[5]) : 1.5f;
    pdfview::PdfDocument doc;
    if (!doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", doc.error().c_str());
      return 1;
    }
    const pdfview::RenderedPage* rp = doc.render(page1 - 1, scale);
    if (!rp || !rp->valid()) {
      std::fprintf(stderr, "render failed: %s\n", doc.error().c_str());
      return 1;
    }
    dump_surface_ppm(&rp->surface, argv[4]);
    std::fprintf(stderr, "rendered page %d at scale %.2f -> %dx%d -> %s\n",
                 page1, scale, rp->width, rp->height, argv[4]);
    return 0;
  }

  // Headless page screenshot to PNG/JPG (format chosen by output extension).
  //   pdfview --screenshot <pdf> <out.png|jpg> [page1based] [scale]
  if (argc > 1 && std::strcmp(argv[1], "--screenshot") == 0) {
    if (argc < 4) {
      std::fprintf(stderr,
                   "usage: pdfview --screenshot <pdf> <out.png|jpg> "
                   "[page] [scale]\n");
      return 2;
    }
    int page1 = (argc > 4) ? std::atoi(argv[4]) : 1;
    float scale = (argc > 5) ? (float)std::atof(argv[5]) : 1.5f;
    pdfview::PdfDocument doc;
    if (!doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", doc.error().c_str());
      return 1;
    }
    const pdfview::RenderedPage* rp = doc.render(page1 - 1, scale);
    if (!rp || !rp->valid()) {
      std::fprintf(stderr, "render failed: %s\n", doc.error().c_str());
      return 1;
    }
    if (!save_surface_image(&rp->surface, argv[3])) {
      std::fprintf(stderr, "write failed: %s\n", argv[3]);
      return 1;
    }
    std::fprintf(stderr, "screenshot page %d at scale %.2f -> %dx%d -> %s\n",
                 page1, scale, rp->width, rp->height, argv[3]);
    return 0;
  }

  // Headless digital signing.
  //   pdfview --sign <in.pdf> <out.pdf> (--p12 F --pass P | --cert C --key K
  //           [--keypass P]) [--pdf-pass P] [--reason R] [--location L] [--field N] [--visible]
  //           [--page N] [--tsa <preset|url>] [--tsa-user U] [--tsa-pass P]
  // TSA presets: digicert, globalsign, sectigo, freetsa, opentimestamps.
  if (argc > 1 && std::strcmp(argv[1], "--sign") == 0) {
    if (argc < 4) {
      std::fprintf(stderr,
                   "usage: pdfview --sign <in.pdf> <out.pdf> "
                   "(--p12 F --pass P | --cert C --key K) [--reason R] "
                   "[--location L] [--field N] [--visible] [--page N] "
                   "[--tsa <preset|url>] [--tsa-user U] [--tsa-pass P]\n"
                   "TSA presets: digicert globalsign sectigo freetsa "
                   "opentimestamps\n");
      return 2;
    }
    pdfview::SignOptions o;
    auto val = [&](int& i) -> const char* {
      return (i + 1 < argc) ? argv[++i] : "";
    };
    for (int i = 4; i < argc; ++i) {
      std::string a = argv[i];
      if (a == "--p12") o.p12_path = val(i);
      else if (a == "--pass") o.p12_password = val(i);
      else if (a == "--cert") o.cert_pem_path = val(i);
      else if (a == "--key") o.key_pem_path = val(i);
      else if (a == "--keypass") o.key_password = val(i);
      else if (a == "--pdf-pass") o.pdf_password = val(i);
      else if (a == "--reason") o.reason = val(i);
      else if (a == "--location") o.location = val(i);
      else if (a == "--field") o.field_name = val(i);
      else if (a == "--visible") o.visible = true;
      else if (a == "--page") o.page = std::atoi(val(i));
      else if (a == "--tsa") {
        std::string t = val(i);
        std::string preset = pdfview::tsa_url_for(t);
        o.tsa_url = preset.empty() ? t : preset;
      } else if (a == "--tsa-user") o.tsa_username = val(i);
      else if (a == "--tsa-pass") o.tsa_password = val(i);
    }
    pdfview::SignResult r = pdfview::sign_pdf_file(argv[2], argv[3], o);
    if (!r.ok) {
      std::fprintf(stderr, "sign failed: %s\n", r.error.c_str());
      return 1;
    }
    std::fprintf(stderr, "signed by '%s' -> %s%s\n", r.signer_name.c_str(),
                 argv[3],
                 r.timestamped ? "  (RFC 3161 timestamped)" : "");
    return 0;
  }

  // Headless OpenTimestamps proof.  pdfview --ots <file> [out.ots]
  if (argc > 1 && std::strcmp(argv[1], "--ots") == 0) {
    if (argc < 3) {
      std::fprintf(stderr, "usage: pdfview --ots <file> [out.ots]\n");
      return 2;
    }
    FILE* f = std::fopen(argv[2], "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[2]); return 1; }
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data((size_t)(n > 0 ? n : 0));
    if (n > 0) { if (std::fread(data.data(), 1, (size_t)n, f) != (size_t)n) {
      std::fclose(f); std::fprintf(stderr, "read error\n"); return 1; } }
    std::fclose(f);
    std::string err;
    std::vector<uint8_t> ots = pdfview::opentimestamps_stamp(data, &err);
    if (ots.empty()) {
      std::fprintf(stderr, "OpenTimestamps failed: %s\n", err.c_str());
      return 1;
    }
    std::string out = (argc > 3) ? argv[3] : (std::string(argv[2]) + ".ots");
    FILE* of = std::fopen(out.c_str(), "wb");
    if (!of) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
    std::fwrite(ots.data(), 1, ots.size(), of);
    std::fclose(of);
    std::fprintf(stderr,
                 "OpenTimestamps proof (%zu bytes) -> %s\n"
                 "  upgrade/verify later with: ots upgrade %s ; ots verify %s\n",
                 ots.size(), out.c_str(), out.c_str(), out.c_str());
    return 0;
  }

  // Headless full-frame composition check: run the exact draw() the window loop
  // uses (fit-width zoom, page blit + clip, toolbar, text) onto an offscreen
  // surface and dump it.
  //   pdfview --compose <pdf> <out.ppm> [W H]
  if (argc > 1 && std::strcmp(argv[1], "--compose") == 0) {
    if (argc < 4) {
      std::fprintf(stderr, "usage: pdfview --compose <pdf> <out.ppm> [W H]\n");
      return 2;
    }
    int W = (argc > 5) ? std::atoi(argv[4]) : kInitialWidth;
    int H = (argc > 6) ? std::atoi(argv[5]) : kInitialHeight;
    if (W <= 0) W = kInitialWidth;
    if (H <= 0) H = kInitialHeight;
    lvg_surface_t* s = lvg_surface_create(W, H);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!v.doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    const char* slash = std::strrchr(argv[2], '/');
    v.title = slash ? slash + 1 : argv[2];
    draw(v, s);
    dump_surface_ppm(s, argv[3]);
    std::fprintf(stderr, "composed %dx%d frame (page 1, fit-width) -> %s\n", W, H,
                 argv[3]);
    if (v.font) lui_font_destroy(v.font);
    lvg_surface_destroy(s);
    return 0;
  }

  // Headless search check: load, search for a term, and dump the first page
  // with matches (highlights drawn).  pdfview --search <pdf> <term> <out.ppm>
  if (argc > 1 && std::strcmp(argv[1], "--search") == 0) {
    if (argc < 5) {
      std::fprintf(stderr, "usage: pdfview --search <pdf> <term> <out.ppm>\n");
      return 2;
    }
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!v.doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    const char* slash = std::strrchr(argv[2], '/');
    v.title = slash ? slash + 1 : argv[2];
    v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;
    v.query = argv[3];
    draw(v, s);  // establish page placement/scale for page 0
    run_search(v, 0, +1, kInitialHeight - kToolbarH);
    draw(v, s);  // re-draw the matched page with highlights
    dump_surface_ppm(s, argv[4]);
    int nmatch = (v.match_page >= 0) ? (int)v.match_quads.size() : 0;
    std::fprintf(stderr, "search '%s': %d match(es) on page %d -> %s\n", argv[3],
                 nmatch, v.match_page + 1, argv[4]);
    if (v.font) lui_font_destroy(v.font);
    lvg_surface_destroy(s);
    return 0;
  }

  // Headless info-panel check.  pdfview --info <pdf> <out.ppm>
  if (argc > 1 && std::strcmp(argv[1], "--info") == 0) {
    if (argc < 4) {
      std::fprintf(stderr, "usage: pdfview --info <pdf> <out.ppm>\n");
      return 2;
    }
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!v.doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    const char* slash = std::strrchr(argv[2], '/');
    v.title = slash ? slash + 1 : argv[2];
    v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;
    v.right_panel = 1;
    draw(v, s);
    dump_surface_ppm(s, argv[3]);
    std::fprintf(stderr, "info panel -> %s\n", argv[3]);
    if (v.font) lui_font_destroy(v.font);
    lvg_surface_destroy(s);
    return 0;
  }

  // Headless revision-view check.  pdfview --rev <pdf> <out.ppm> [before|diff]
  if (argc > 1 && std::strcmp(argv[1], "--rev") == 0) {
    if (argc < 4) {
      std::fprintf(stderr, "usage: pdfview --rev <pdf> <out.ppm> [before|diff]\n");
      return 2;
    }
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!v.doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    const char* slash = std::strrchr(argv[2], '/');
    v.title = slash ? slash + 1 : argv[2];
    v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;
    v.right_panel = 2;
    const nanopdf::Pdf* pdf = v.doc.pdf();
    if (pdf) v.revisions = nanopdf::detect_revision_history(*pdf).revisions;
    v.revisions_loaded = true;
    v.rev_selected = v.revisions.empty() ? -1 : 0;  // earliest revision
    v.rev_mode = 1;  // Before
    if (argc > 4 && std::strcmp(argv[4], "diff") == 0) v.rev_mode = 2;
    draw(v, s);
    dump_surface_ppm(s, argv[3]);
    std::fprintf(stderr, "revisions: %zu; showing rev %d mode %d -> %s\n",
                 v.revisions.size(), v.rev_selected, v.rev_mode, argv[3]);
    if (v.font) lui_font_destroy(v.font);
    lvg_surface_destroy(s);
    return 0;
  }

  // Headless region inspector (debug data layer).
  //   pdfview --inspect <pdf> <page1based> <x1> <y1> <x2> <y2>   (page-space pts)
  if (argc > 1 && std::strcmp(argv[1], "--inspect") == 0) {
    if (argc < 8) {
      std::fprintf(stderr,
                   "usage: pdfview --inspect <pdf> <page> <x1> <y1> <x2> <y2>\n");
      return 2;
    }
    pdfview::PdfDocument doc;
    if (!doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", doc.error().c_str());
      return 1;
    }
    int page = std::atoi(argv[3]) - 1;
    double x1 = std::atof(argv[4]), y1 = std::atof(argv[5]);
    double x2 = std::atof(argv[6]), y2 = std::atof(argv[7]);
    std::vector<pdfview::RegionHit> hits =
        pdfview::inspect_region(doc, page, x1, y1, x2, y2);
    std::printf("region (%.0f,%.0f)-(%.0f,%.0f) on page %d: %zu hit(s)\n", x1, y1,
                x2, y2, page + 1, hits.size());
    for (const auto& h : hits) {
      const char* k = h.kind == pdfview::RegionHit::Text      ? "TEXT"
                      : h.kind == pdfview::RegionHit::Image    ? "IMG "
                                                               : "ANNO";
      std::printf("  [%s] %s  rect=%.0f,%.0f %.0fx%.0f%s%s\n", k,
                  h.label.c_str(), h.rect.x, h.rect.y, h.rect.width,
                  h.rect.height, h.detail.empty() ? "" : "  | ",
                  h.detail.c_str());
    }
    // Dump the first object-bearing hit.
    for (const auto& h : hits) {
      if (h.obj_num >= 0) {
        std::printf("\n--- dump object %d ---\n%s\n", h.obj_num,
                    pdfview::dump_object(doc, (uint32_t)h.obj_num,
                                         (uint16_t)h.gen_num)
                        .c_str());
        break;
      }
    }
    return 0;
  }

  // Headless debug-overlay check: inspect a region and compose the frame with
  // debug highlights + panel (first hit selected/dumped).
  //   pdfview --debugview <pdf> <page> <x1> <y1> <x2> <y2> <out.ppm>
  if (argc > 1 && std::strcmp(argv[1], "--debugview") == 0) {
    if (argc < 9) {
      std::fprintf(stderr,
                   "usage: pdfview --debugview <pdf> <page> <x1> <y1> <x2> <y2> "
                   "<out.ppm>\n");
      return 2;
    }
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!v.doc.load_file(argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    const char* slash = std::strrchr(argv[2], '/');
    v.title = slash ? slash + 1 : argv[2];
    v.page = std::atoi(argv[3]) - 1;
    v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;
    v.debug_mode = true;
    v.right_panel = 3;
    draw(v, s);  // establish placement
    v.debug_hits = pdfview::inspect_region(v.doc, v.page, std::atof(argv[4]),
                                           std::atof(argv[5]), std::atof(argv[6]),
                                           std::atof(argv[7]));
    v.debug_page = v.page;
    if (!v.debug_hits.empty()) {
      v.debug_sel = 0;
      const auto& h = v.debug_hits[0];
      if (h.obj_num >= 0)
        v.debug_dump = pdfview::dump_object(v.doc, (uint32_t)h.obj_num,
                                            (uint16_t)h.gen_num);
    }
    draw(v, s);
    dump_surface_ppm(s, argv[8]);
    std::fprintf(stderr, "debugview: %zu hit(s) -> %s\n", v.debug_hits.size(),
                 argv[8]);
    if (v.font) lui_font_destroy(v.font);
    lvg_surface_destroy(s);
    return 0;
  }

#if PDFVIEW_HAVE_MCP
  // Headless MCP server (no window): render to an offscreen surface and serve
  // the same tools over HTTP. Useful for LLM/VLM PDF inspection without a
  // display (the screenshot tool returns the offscreen-rendered frame).
  //   pdfview --mcp-serve <pdf> [port]
  if (argc > 1 && std::strcmp(argv[1], "--mcp-serve") == 0) {
    if (argc < 3) {
      std::fprintf(stderr, "usage: pdfview --mcp-serve <pdf> [port]\n");
      return 2;
    }
    int port = (argc > 3) ? std::atoi(argv[3]) : 3001;
    lvg_surface_t* s = lvg_surface_create(kInitialWidth, kInitialHeight);
    if (!s) return 1;
    Viewer v;
    v.font = lui_font_create(PDFVIEW_FONTS_DIR "/arimo/Arimo-Regular.ttf", 16);
    if (!load_document(v, nullptr, argv[2])) {
      std::fprintf(stderr, "load failed: %s\n", v.doc.error().c_str());
      return 1;
    }
    v.sidebar_mode = v.doc.outline().empty() ? 1 : 0;
    bool dirty = true;
    lui_mcp_t* mcp = mcp_start(v, &dirty, port, s);
    if (!mcp) {
      std::fprintf(stderr, "MCP server failed to start on port %d\n", port);
      return 1;
    }
    std::fprintf(stderr,
                 "pdfview: headless MCP server on http://127.0.0.1:%d "
                 "(Ctrl-C to stop)\n",
                 port);
    for (;;) {
      if (dirty) {
        draw(v, s);
        dirty = false;
      }
      lui_mcp_poll(mcp);
      usleep(8000);
    }
  }
#endif

  const char* initial_path = nullptr;
  bool mcp_enabled = false;
  int mcp_port = 3001;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--mcp") == 0) {
      mcp_enabled = true;
      if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
        mcp_port = std::atoi(argv[++i]);
    } else if (argv[i][0] != '-' && !initial_path) {
      initial_path = argv[i];
    }
  }
#if !PDFVIEW_HAVE_MCP
  if (mcp_enabled)
    std::fprintf(stderr, "pdfview: built without MCP (--mcp ignored)\n");
#endif

  if (!lui_init()) {
    std::fprintf(stderr, "pdfview: lui_init() failed\n");
    return 1;
  }

  lui_window_t* win = lui_window_create("nanopdf viewer", kInitialWidth,
                                        kInitialHeight,
                                        LUI_WINDOW_RESIZABLE | LUI_WINDOW_HDPI);
  if (!win) {
    std::fprintf(stderr, "pdfview: lui_window_create() failed\n");
    lui_shutdown();
    return 1;
  }
  lui_window_show(win);
  lui_window_set_file_drop(win, true);

  // HiDPI: the surface is physical-resolution (logical * dpi_scale). Scale the
  // UI chrome metrics and the font to match so the UI isn't half-size on a 2x
  // display. Tracked in cur_scale so a monitor change (resize event) can
  // re-apply it.
  float cur_scale = 1.0f;
  if (lvg_surface_t* s0 = lui_window_get_surface(win)) {
    if (s0->dpi_scale > 1.0f) cur_scale = s0->dpi_scale;
    std::fprintf(stderr, "pdfview: dpi_scale=%.3f surface=%dx%d\n",
                 s0->dpi_scale, s0->width, s0->height);
  }

#if PDFVIEW_HAVE_NFD
  NFD_Init();
#endif

  Viewer viewer;
  viewer.font = set_ui_scale(cur_scale, nullptr);
  if (!viewer.font) {
    std::fprintf(stderr, "pdfview: warning: UI font not found at %s\n",
                 kUiFontPath);
  }

  viewer.interactive = true;
  bool has_initial = (initial_path != nullptr);
  if (initial_path) load_document(viewer, win, initial_path);
  // Restore last session if no file was specified on the command line.
  if (!has_initial) {
    std::string sess_path;
    int sess_page = 0;
    if (load_session(sess_path, sess_page)) {
      if (load_document(viewer, win, sess_path.c_str())) {
        viewer.page = std::min(sess_page, std::max(0, viewer.doc.page_count() - 1));
        schedule_page_render(viewer);
      } else if (viewer.password_active) {
        viewer.password_page = sess_page;
      }
    }
  }

  bool running = true;
  bool dirty = true;

#if PDFVIEW_HAVE_MCP
  lui_mcp_t* mcp = nullptr;
  if (mcp_enabled) {
    mcp = mcp_start(viewer, &dirty, mcp_port, lui_window_get_surface(win));
    if (mcp)
      std::printf(
          "pdfview: MCP server (Streamable HTTP) on http://127.0.0.1:%d\n",
          mcp_port);
    else
      std::fprintf(stderr, "pdfview: MCP server failed to start\n");
  }
#endif

  while (running) {
    if (dirty) {
      lvg_surface_t* surface = lui_window_get_surface(win);
      if (!surface) break;
      draw(viewer, surface);
      lui_window_present(win);
      dirty = false;
      // FPS tracking.
      viewer.frame_count++;
      uint64_t now_fps = now_ms();
      if (now_fps - viewer.last_fps_time >= 1000) {
        viewer.current_fps = viewer.frame_count * 1000.0f / (float)(now_fps - viewer.last_fps_time);
        viewer.frame_count = 0;
        viewer.last_fps_time = now_fps;
      }
    }

    uint64_t now = now_ms();
    if (viewer.pending_full_epoch == viewer.render_epoch &&
        viewer.pending_full_at_ms > 0 && viewer.pending_full_at_ms <= now) {
      dirty = true;
    }
    // Presentation mode: auto-advance pages.
    if (viewer.presentation_mode && !viewer.export_active &&
        viewer.presentation_next_ms > 0 && viewer.presentation_next_ms <= now) {
      int next = viewer.page + 1;
      if (next < viewer.doc.page_count()) {
        go_to_page(viewer, next);
        viewer.presentation_next_ms = now + viewer.presentation_interval * 1000;
      } else {
        // Loop back to start.
        go_to_page(viewer, 0);
        viewer.presentation_next_ms = now + viewer.presentation_interval * 1000;
      }
      dirty = true;
    }
    if (dirty) continue;

    lui_event_t event;
#if PDFVIEW_HAVE_MCP
    if (mcp) {
      // Non-blocking: service MCP, then drain input; idle-sleep when quiet so
      // tool calls stay responsive without busy-spinning.
      lui_mcp_poll(mcp);
      if (!lui_window_poll_event(win, &event)) {
        usleep(6000);
        continue;
      }
    } else
#endif
    if (!lui_window_poll_event(win, &event)) {
      now = now_ms();
      if (viewer.pending_full_epoch == viewer.render_epoch &&
          viewer.pending_full_at_ms > now) {
        const uint64_t delay = viewer.pending_full_at_ms - now;
        usleep((useconds_t)(std::min<uint64_t>(delay, 8ULL) * 1000));
        continue;
      }
      if (!lui_window_wait_event(win, &event)) break;
    }

    if (!running) break;
    do {
      int W = 0, H = 0;
      lui_window_get_physical_size(win, &W, &H);
      // Note: mouse events from lightui are already in physical pixels (same
      // space as the surface and our layout), so they are used as-is — no
      // dpi rescaling.
      const int content_x = sidebar_width(viewer);
      const int right_w = right_width(viewer);
      const int content_w = std::max(1, W - content_x - right_w);
      const int content_h = std::max(1, H - kToolbarH);
      const int scroll_step = std::max(40, (int)(content_h * 0.9f));

      if (viewer.password_active &&
          password_prompt_event(viewer, win, event)) {
        dirty = true;
        continue;  // with the next queued event
      }
      switch (event.type) {
        case LUI_EVENT_QUIT:
          running = false;
          break;
        case LUI_EVENT_WINDOW_RESIZE: {
          // Moving to a monitor with a different scale changes dpi_scale; if so,
          // re-apply UI metrics and rebuild the font at the new size.
          float ns = event.data.resize.dpi_scale;
          if (ns >= 1.0f && std::fabs(ns - cur_scale) > 0.01f) {
            cur_scale = ns;
            viewer.font = set_ui_scale(ns, viewer.font);
            // Thumbnails are cached by render scale, which changes with kThumbW,
            // so they re-render lazily at the new size — no explicit clear.
          }
          dirty = true;
          break;
        }
        case LUI_EVENT_FILE_DROP:
          // A PDF was dragged onto the window.
          if (char* path = lui_window_take_dropped_file(win)) {
            load_document(viewer, win, path);
            std::free(path);
            dirty = true;
          }
          break;
        case LUI_EVENT_WINDOW_EXPOSE:
          dirty = true;
          break;
        case LUI_EVENT_KEY_DOWN: {
          int k = event.data.key.key;
          if (!viewer.toast.empty()) {  // any key dismisses a lingering toast
            viewer.toast.clear();
            dirty = true;
          }
          if (viewer.extract_search_active) {
            if (k == LUI_KEY_ESCAPE) {
              viewer.extract_search_active = false;
              viewer.extract_search.clear();
            } else if (k == LUI_KEY_BACKSPACE && !viewer.extract_search.empty()) {
              viewer.extract_search.pop_back();
            }
            dirty = true;
            break;
          }
          if (viewer.bookmark_filtering) {
            if (k == LUI_KEY_ESCAPE) {
              viewer.bookmark_filtering = false;
              viewer.bookmark_filter.clear();
            } else if (k == LUI_KEY_BACKSPACE && !viewer.bookmark_filter.empty()) {
              viewer.bookmark_filter.pop_back();
            }
            dirty = true;
            break;
          }
          if (viewer.freetext_typing) {
            if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'v' || k == 'V')) {
              if (!viewer.freetexts.empty()) paste_text(win, viewer.freetexts.back().text, kMaxAddedTextBytes);
            } else if (k == LUI_KEY_ESCAPE) {
              if (!viewer.freetexts.empty() && viewer.freetexts.back().text.empty())
                viewer.freetexts.pop_back();
              viewer.freetext_typing = false;
            } else if (k == LUI_KEY_RETURN && (event.data.key.mods & LUI_MOD_SHIFT)) {
              if (!viewer.freetexts.empty()) viewer.freetexts.back().text += "\n";
            } else if (k == LUI_KEY_RETURN) {
              if (!viewer.freetexts.empty() && viewer.freetexts.back().text.empty())
                viewer.freetexts.pop_back();
              else {
                viewer.undo_stack.push_back({Viewer::AnnoFreeText, viewer.freetexts.size() - 1});
                viewer.redo_stack.clear();
              }
              viewer.freetext_typing = false;
            } else if (k == LUI_KEY_BACKSPACE && !viewer.freetexts.empty() &&
                       !viewer.freetexts.back().text.empty()) {
              std::string& t = viewer.freetexts.back().text;
              size_t i = t.size();
              do { --i; } while (i > 0 && ((unsigned char)t[i] & 0xC0) == 0x80);
              t.erase(i);
            }
            if (viewer.freetext_typing && !viewer.freetexts.empty()) {
              lay_out_text(viewer, viewer.freetexts.back());
            }
            dirty = true;
            break;
          }
          if (viewer.note_typing) {
            if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'v' || k == 'V')) {
              if (!viewer.notes.empty()) paste_text(win, viewer.notes.back().text);
            } else if (k == LUI_KEY_ESCAPE) {
              if (!viewer.notes.empty() && viewer.notes.back().text.empty())
                viewer.notes.pop_back();  // discard empty note
              viewer.note_typing = false;
            } else if (k == LUI_KEY_RETURN) {
              if (!viewer.notes.empty() && viewer.notes.back().text.empty())
                viewer.notes.pop_back();
              else {
                // Note confirmed: push to undo stack.
                viewer.undo_stack.push_back({Viewer::AnnoNote, viewer.notes.size() - 1});
                viewer.redo_stack.clear();
              }
              viewer.note_typing = false;
            } else if (k == LUI_KEY_BACKSPACE && !viewer.notes.empty() &&
                       !viewer.notes.back().text.empty()) {
              std::string& t = viewer.notes.back().text;
              size_t i = t.size();
              do { --i; } while (i > 0 && ((unsigned char)t[i] & 0xC0) == 0x80);
              t.erase(i);
            }
            dirty = true;
            break;
          }
          if (viewer.goto_active) {
            if (k == LUI_KEY_ESCAPE) {
              viewer.goto_active = false;
              viewer.goto_buf.clear();
            } else if (k == LUI_KEY_RETURN) {
              if (!viewer.goto_buf.empty())
                go_to_page(viewer, std::atoi(viewer.goto_buf.c_str()) - 1);
              viewer.goto_active = false;
              viewer.goto_buf.clear();
            } else if (k == LUI_KEY_BACKSPACE && !viewer.goto_buf.empty()) {
              viewer.goto_buf.pop_back();
            }
            dirty = true;
            break;  // consume keys while the goto box is focused
          }
          if (viewer.editing_field) {
            if (k == LUI_KEY_ESCAPE) {
              viewer.editing_field = false;
              viewer.edit_field_buf.clear();
            } else if (k == LUI_KEY_RETURN) {
              // Save the form field value.
              viewer.editing_field = false;
              if (!viewer.edit_field_name.empty()) {
                nanopdf::PdfWriter w;
                std::string err;
                if (w.load_existing(viewer.doc.data(), &err,
                                    viewer.doc.password())) {
                  w.set_field_value(viewer.edit_field_name, viewer.edit_field_buf);
                  std::string out = viewer.doc_path;
                  size_t dot = out.find_last_of('.');
                  out = (dot == std::string::npos ? out : out.substr(0, dot)) + ".annotated.pdf";
                  nanopdf::WriteResult wr = w.write_incremental_to_file(out);
                  if (wr.success) {
                    viewer.toast = "Saved form field -> " + out;
                  } else {
                    viewer.toast = "Form save failed: " + wr.error;
                  }
                }
              }
              viewer.edit_field_buf.clear();
            } else if (k == LUI_KEY_BACKSPACE && !viewer.edit_field_buf.empty()) {
              size_t i = viewer.edit_field_buf.size();
              do {
                --i;
              } while (i > 0 && ((unsigned char)viewer.edit_field_buf[i] & 0xC0) == 0x80);
              viewer.edit_field_buf.erase(i);
            }
            dirty = true;
            break;
          }
          if (viewer.export_active) {
            if (k == LUI_KEY_ESCAPE) {
              viewer.export_active = false;
              viewer.export_buf.clear();
            } else if (k == LUI_KEY_RETURN) {
              viewer.export_active = false;
              do_export(viewer, viewer.export_buf);
            } else if (k == LUI_KEY_BACKSPACE && !viewer.export_buf.empty()) {
              viewer.export_buf.pop_back();
            }
            dirty = true;
            break;
          }
          if (viewer.search_active) {
            // While typing a query, keys edit/commit the search.
            if (k == LUI_KEY_ESCAPE) {
              viewer.search_active = false;
              viewer.query.clear();
              viewer.match_page = -1;
              viewer.match_quads.clear();
              viewer.match_index = -1;
              viewer.search_all_done = false;
            } else if (k == LUI_KEY_RETURN) {
              viewer.search_active = false;
              viewer.search_all_done = false;
              run_search(viewer, viewer.page, +1, content_h);
            } else if (k == LUI_KEY_BACKSPACE && !viewer.query.empty()) {
              size_t i = viewer.query.size();
              do {
                --i;
              } while (i > 0 && ((unsigned char)viewer.query[i] & 0xC0) == 0x80);
              viewer.query.erase(i);
            }
            dirty = true;
            break;  // consume all keys while the search box is focused
          }
          // Ctrl+C: copy the current text selection to the system clipboard.
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'c' || k == 'C')) {
            if (!viewer.sel_text.empty()) {
              lui_window_clipboard_set_text(win, viewer.sel_text.c_str());
              viewer.toast = "Copied " +
                              std::to_string(utf8_char_count(viewer.sel_text)) +
                              " chars to clipboard";
              dirty = true;
            }
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'l' || k == 'L')) {
            // Ctrl+L: Create a link annotation from the current selection.
            if (viewer.sel_page >= 0 && !viewer.sel_quads.empty()) {
              viewer.export_active = true;
              viewer.export_buf.clear();
              viewer.export_mode = 3;
              viewer.toast = "Enter link URL:  (enter to confirm, esc to cancel)";
              dirty = true;
            } else {
              viewer.toast = "Select text first (Ctrl+L to link)";
              dirty = true;
            }
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (event.data.key.mods & LUI_MOD_SHIFT) && (k == 'C' || k == 'c')) {
            // Ctrl+Shift+C: Copy all text from current page to clipboard.
            if (viewer.doc.loaded()) {
              const nanopdf::TextPage* tp = viewer.doc.text_page(viewer.page);
              if (tp) {
                double left, bottom, right, top;
                viewer.doc.page_box(viewer.page, &left, &bottom, &right, &top);
                nanopdf::TextSelectionResult sel = tp->select_text_in_rect(left, bottom, right, top);
                if (!sel.text.empty()) {
                  lui_window_clipboard_set_text(win, sel.text.c_str());
                  size_t nchars = 0;
                  for (char ch : sel.text) if ((ch & 0xC0) != 0x80) ++nchars;
                  viewer.toast = "Copied " + std::to_string(nchars) + " chars to clipboard";
                } else {
                  viewer.toast = "No text on this page";
                }
              }
              dirty = true;
              break;
            }
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'm' || k == 'M')) {
            // Ctrl+M: Toggle free text annotation mode.
            viewer.freetext_placing = !viewer.freetext_placing;
            if (viewer.freetext_placing) {
              viewer.note_placing = false;
              viewer.shape_placing = false;
              viewer.ink_drawing = false;
              viewer.redact_mode = false;
              viewer.toast = "Free text: click on page, type text, enter to confirm";
            } else {
              viewer.toast = "";
            }
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (event.data.key.mods & LUI_MOD_SHIFT) && (k == 'D' || k == 'd')) {
            // Ctrl+Shift+D: Duplicate selected annotation.
            if (viewer.anno_sel >= 0) {
              int tidx = 0, target = viewer.anno_sel;
              for (const auto& m : viewer.markups) {
                if (tidx == target) {
                  Viewer::Markup cp = m;
                  viewer.markups.push_back(cp);
                  viewer.undo_stack.push_back({Viewer::AnnoMarkup, viewer.markups.size() - 1});
                  viewer.redo_stack.clear();
                  viewer.anno_sel = (int)(viewer.markups.size() - 1 + viewer.notes.size() +
                     viewer.shapes.size() + viewer.ink_strokes.size() + viewer.freetexts.size() +
                     viewer.image_stamps.size()) - 1;
                  viewer.toast = "Annotation duplicated";
                  dirty = true; break;
                } ++tidx;
              }
              if (!dirty) {
                for (const auto& n : viewer.notes) { if (tidx == target) break; ++tidx; }
                if (!dirty) {
                  for (const auto& s : viewer.shapes) {
                    if (tidx == target) {
                      Viewer::ShapeAnno cp = s;
                      viewer.shapes.push_back(cp);
                      viewer.undo_stack.push_back({Viewer::AnnoShape, viewer.shapes.size() - 1});
                      viewer.redo_stack.clear();
                      viewer.anno_sel = (int)(viewer.markups.size() + viewer.notes.size() +
                         viewer.shapes.size() - 1 + viewer.ink_strokes.size() +
                         viewer.freetexts.size() + viewer.image_stamps.size()) - 1;
                      viewer.toast = "Annotation duplicated";
                      dirty = true; break;
                    } ++tidx;
                  }
                }
                if (!dirty) {
                  for (const auto& ik : viewer.ink_strokes) {
                    if (tidx == target) {
                      viewer.ink_strokes.push_back(ik);
                      viewer.undo_stack.push_back({Viewer::AnnoInk, viewer.ink_strokes.size() - 1});
                      viewer.redo_stack.clear();
                      viewer.anno_sel = (int)(viewer.markups.size() + viewer.notes.size() +
                         viewer.shapes.size() + viewer.ink_strokes.size() - 1 +
                         viewer.freetexts.size() + viewer.image_stamps.size()) - 1;
                      viewer.toast = "Annotation duplicated";
                      dirty = true; break;
                    } ++tidx;
                  }
                }
              }
            } else {
              viewer.toast = "Select an annotation first (Tab or Marks tab)";
            }
            if (dirty) break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (event.data.key.mods & LUI_MOD_SHIFT) && (k == 'A' || k == 'A')) {
            // Ctrl+Shift+A: Clear all annotations.
            int n = (int)(viewer.markups.size() + viewer.notes.size() +
                          viewer.shapes.size() + viewer.ink_strokes.size() +
                          viewer.freetexts.size());
            viewer.markups.clear();
            viewer.notes.clear();
            viewer.shapes.clear();
            viewer.ink_strokes.clear();
            viewer.freetexts.clear();
            viewer.image_stamps.clear();
            viewer.undo_stack.clear();
            viewer.redo_stack.clear();
            viewer.anno_sel = -1;
            viewer.toast = "Cleared " + std::to_string(n) + " annotation(s)";
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (event.data.key.mods & LUI_MOD_SHIFT) && (k == 'F' || k == 'f')) {
            // Ctrl+Shift+F: Flatten all annotations into a new PDF (bake).
            if (viewer.doc.loaded()) save_flattened(viewer);
            else viewer.toast = "Open a document first";
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'g' || k == 'G')) {
            // Ctrl+G: Go to page dialog.
            viewer.goto_active = true;
            viewer.goto_buf.clear();
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'f' || k == 'F')) {
            // If text extraction panel is open, search within extracted text.
            if (viewer.right_panel == 4 && !viewer.extract_text.empty()) {
              viewer.extract_search_active = !viewer.extract_search_active;
              if (viewer.extract_search_active) {
                viewer.extract_search.clear();
              }
              dirty = true;
              break;
            }
            // Otherwise toggle search results panel.
            viewer.right_panel = (viewer.right_panel == 5) ? 0 : 5;
            viewer.info_scroll = 0;
            if (viewer.right_panel == 5) {
              viewer.search_all_done = false;  // trigger re-search
            }
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'r' || k == 'R')) {
            // Ctrl+R: Show recent files overlay.
            viewer.recent_active = !viewer.recent_active;
            viewer.recent_scroll = 0;
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 't' || k == 'T')) {
            // Ctrl+T: Toggle text extraction panel.
            viewer.right_panel = (viewer.right_panel == 4) ? 0 : 4;
            viewer.info_scroll = 0;
            if (viewer.right_panel == 4) viewer.extract_dirty = true;
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'd' || k == 'D')) {
            // Ctrl+D: Delete current page (export PDF without it).
            if (viewer.doc.page_count() > 1) {
              std::vector<int> keep;
              for (int i = 0; i < viewer.doc.page_count(); ++i)
                if (i != viewer.page) keep.push_back(i);
              const nanopdf::Pdf* pdf = viewer.doc.pdf();
              if (pdf) {
                std::vector<uint8_t> out;
                nanopdf::WriteResult wr =
                    nanopdf::PdfWriter::split_pages(*pdf, keep, out);
                if (wr.success) {
                  std::string path = viewer.doc_path;
                  size_t dot = path.find_last_of('.');
                  path = (dot == std::string::npos ? path : path.substr(0, dot)) +
                         ".reduced.pdf";
                  FILE* f = std::fopen(path.c_str(), "wb");
                  if (f) {
                    std::fwrite(out.data(), 1, out.size(), f);
                    std::fclose(f);
                    viewer.toast = "Deleted page " + std::to_string(viewer.page + 1) +
                                   " -> " + path;
                  } else {
                    viewer.toast = "Write failed";
                  }
                } else {
                  viewer.toast = "Delete failed: " + wr.error;
                }
              }
            } else {
              viewer.toast = "Cannot delete the only page";
            }
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'p' || k == 'P')) {
            // Ctrl+P: Toggle presentation mode (auto-advance pages).
            viewer.presentation_mode = !viewer.presentation_mode;
            if (viewer.presentation_mode) {
              viewer.reading_mode = true;
              viewer.presentation_next_ms = now_ms() + viewer.presentation_interval * 1000;
              viewer.toast = "Presentation  ·  +/- speed  ·  Esc stop";
            } else {
              viewer.reading_mode = false;
            }
            dirty = true;
            break;
          }
          if ((event.data.key.mods & LUI_MOD_CTRL) && (k == 'e' || k == 'E') &&
              !(event.data.key.mods & LUI_MOD_SHIFT)) {
            // Ctrl+E: Encrypt/save with password protection.
            viewer.export_active = true;
            viewer.export_buf.clear();
            viewer.export_mode = 5;
            viewer.toast = "Enter password for encrypted export:";
            dirty = true;
            break;
          }
          // Page reordering: Ctrl+Shift+Up = move page up, Ctrl+Shift+Down = move page down.
          if ((event.data.key.mods & LUI_MOD_CTRL) && (event.data.key.mods & LUI_MOD_SHIFT)) {
            if (k == LUI_KEY_DOWN && viewer.page + 1 < viewer.doc.page_count()) {
              std::vector<int> new_order;
              for (int i = 0; i < viewer.doc.page_count(); ++i) new_order.push_back(i);
              std::swap(new_order[viewer.page], new_order[viewer.page + 1]);
              if (reorder_pages(viewer, win, new_order)) {
                viewer.page = viewer.page + 1;  // follow the page
                schedule_page_render(viewer);
                viewer.toast = "Page moved down";
              } else {
                viewer.toast = "Reorder failed";
              }
              dirty = true;
              break;
            }
            if (k == LUI_KEY_UP && viewer.page > 0) {
              std::vector<int> new_order;
              for (int i = 0; i < viewer.doc.page_count(); ++i) new_order.push_back(i);
              std::swap(new_order[viewer.page], new_order[viewer.page - 1]);
              if (reorder_pages(viewer, win, new_order)) {
                viewer.page = viewer.page - 1;  // follow the page
                schedule_page_render(viewer);
                viewer.toast = "Page moved up";
              } else {
                viewer.toast = "Reorder failed";
              }
              dirty = true;
              break;
            }
          }
          if (k == LUI_KEY_ESCAPE && viewer.recent_active) {
            viewer.recent_active = false;
            dirty = true;
            break;
          }
          if (k == kKeyDelete) {
            // Delete the selected annotation from the marks panel.
            if (viewer.anno_sel >= 0) {
              int idx = 0;
              bool removed = false;
              for (size_t i = 0; i < viewer.markups.size(); ++i) {
                if (idx == viewer.anno_sel) {
                  viewer.undo_stack.push_back({Viewer::AnnoMarkup, i});
                  viewer.redo_stack.clear();
                  viewer.markups.erase(viewer.markups.begin() + (long)i);
                  removed = true; break;
                } ++idx;
              }
              if (!removed) {
                for (size_t i = 0; i < viewer.notes.size(); ++i) {
                  if (idx == viewer.anno_sel) {
                    viewer.undo_stack.push_back({Viewer::AnnoNote, i});
                    viewer.redo_stack.clear();
                    viewer.notes.erase(viewer.notes.begin() + (long)i);
                    removed = true; break;
                  } ++idx;
                }
              }
              if (!removed) {
                for (size_t i = 0; i < viewer.shapes.size(); ++i) {
                  if (idx == viewer.anno_sel) {
                    viewer.undo_stack.push_back({Viewer::AnnoShape, i});
                    viewer.redo_stack.clear();
                    viewer.shapes.erase(viewer.shapes.begin() + (long)i);
                    removed = true; break;
                  } ++idx;
                }
              }
              if (!removed) {
                for (size_t i = 0; i < viewer.ink_strokes.size(); ++i) {
                  if (idx == viewer.anno_sel) {
                    viewer.undo_stack.push_back({Viewer::AnnoInk, i});
                    viewer.redo_stack.clear();
                    viewer.ink_strokes.erase(viewer.ink_strokes.begin() + (long)i);
                    removed = true; break;
                  } ++idx;
                }
              }
              if (!removed) {
                for (size_t i = 0; i < viewer.freetexts.size(); ++i) {
                  if (idx == viewer.anno_sel) {
                    viewer.undo_stack.push_back({Viewer::AnnoFreeText, i});
                    viewer.redo_stack.clear();
                    viewer.freetexts.erase(viewer.freetexts.begin() + (long)i);
                    removed = true; break;
                  } ++idx;
                }
              }
              if (!removed) {
                for (size_t i = 0; i < viewer.image_stamps.size(); ++i) {
                  if (idx == viewer.anno_sel) {
                    viewer.undo_stack.push_back({Viewer::AnnoStamp, i});
                    viewer.redo_stack.clear();
                    viewer.image_stamps.erase(viewer.image_stamps.begin() + (long)i);
                    removed = true; break;
                  } ++idx;
                }
              }
              viewer.anno_sel = -1;
              viewer.toast = "Annotation deleted  ·  'z' undo";
              dirty = true;
              break;
            }
          }
          if (k == LUI_KEY_ESCAPE && viewer.show_help) {
            viewer.show_help = false;
            dirty = true;
            break;
          }
          if (k == LUI_KEY_ESCAPE) {
            // Clear search/selection first; quit only when nothing to clear.
            if (!viewer.query.empty() || viewer.sel_page >= 0) {
              viewer.query.clear();
              viewer.match_page = -1;
              viewer.match_quads.clear();
              viewer.match_index = -1;
              viewer.sel_page = -1;
              viewer.sel_quads.clear();
              viewer.sel_text.clear();
              dirty = true;
            } else {
              running = false;
            }
          } else if (k == LUI_KEY_LEFT || k == kKeyPageUp) {
            go_to_page(viewer, viewer.page - 1);
            dirty = true;
          } else if (k == LUI_KEY_RIGHT || k == kKeyPageDown) {
            go_to_page(viewer, viewer.page + 1);
            dirty = true;
          } else if (k == LUI_KEY_HOME) {
            go_to_page(viewer, 0);
            dirty = true;
          } else if (k == LUI_KEY_END) {
            go_to_page(viewer, viewer.doc.page_count() - 1);
            dirty = true;
          } else if (k == kKeyF11) {
            // Toggle reading mode (hide chrome for distraction-free viewing).
            viewer.reading_mode = !viewer.reading_mode;
            viewer.toast = viewer.reading_mode ? "Reading mode  ·  F11 to exit"
                                                : "Reading mode off";
            // In reading mode, hide sidebar.
            if (viewer.reading_mode) {
              viewer.show_sidebar = false;
              viewer.right_panel = 0;
            }
            dirty = true;
          } else if ((event.data.key.mods & LUI_MOD_SHIFT) && (k == 'n' || k == 'N')) {
            // Shift+N: Next bookmarked page.
            if (!viewer.bookmarks.empty()) {
              int n = (int)viewer.bookmarks.size();
              for (int i = viewer.page + 1; i < n; ++i) {
                if (viewer.bookmarks[i]) { go_to_page(viewer, i); dirty = true; break; }
              }
            }
          } else if ((event.data.key.mods & LUI_MOD_SHIFT) && (k == 'p' || k == 'P')) {
            // Shift+P: Previous bookmarked page.
            if (!viewer.bookmarks.empty()) {
              for (int i = viewer.page - 1; i >= 0; --i) {
                if (viewer.bookmarks[i]) { go_to_page(viewer, i); dirty = true; break; }
              }
            }
          } else if ((event.data.key.mods & LUI_MOD_CTRL) && k == LUI_KEY_UP) {
            viewer.scroll_y -= 20;  // fine scroll
            dirty = true;
          } else if ((event.data.key.mods & LUI_MOD_CTRL) && k == LUI_KEY_DOWN) {
            viewer.scroll_y += 20;
            dirty = true;
          } else if ((event.data.key.mods & LUI_MOD_CTRL) && k == LUI_KEY_LEFT) {
            viewer.scroll_x -= 20;
            dirty = true;
          } else if ((event.data.key.mods & LUI_MOD_CTRL) && k == LUI_KEY_RIGHT) {
            viewer.scroll_x += 20;
            dirty = true;
          } else if (k == LUI_KEY_UP) {
            viewer.scroll_y -= scroll_step;
            dirty = true;
          } else if (k == LUI_KEY_DOWN) {
            viewer.scroll_y += scroll_step;
            dirty = true;
          } else if (k == LUI_KEY_TAB) {
            // Tab: cycle to next annotation on the current page.
            // Build list of annotation indices on the current page.
            std::vector<int> on_page;
            int idx = 0;
            for (const auto& m : viewer.markups) { if (m.page == viewer.page) on_page.push_back(idx); ++idx; }
            for (const auto& n : viewer.notes) { if (n.page == viewer.page) on_page.push_back(idx); ++idx; }
            for (const auto& s : viewer.shapes) { if (s.page == viewer.page) on_page.push_back(idx); ++idx; }
            for (const auto& ik : viewer.ink_strokes) { if (ik.page == viewer.page) on_page.push_back(idx); ++idx; }
            for (const auto& ft : viewer.freetexts) { if (ft.page == viewer.page) on_page.push_back(idx); ++idx; }
            for (size_t i = 0; i < viewer.image_stamps.size(); ++i) { if (viewer.image_stamps[i].page == viewer.page) on_page.push_back(idx); ++idx; }
            if (!on_page.empty()) {
              int cur = -1;
              for (size_t i = 0; i < on_page.size(); ++i) {
                if (on_page[i] == viewer.anno_sel) { cur = (int)i; break; }
              }
              bool shift_tab = (event.data.key.mods & LUI_MOD_SHIFT);
              int next = shift_tab ? (cur <= 0 ? (int)on_page.size() - 1 : cur - 1)
                                   : (cur + 1) % (int)on_page.size();
              viewer.anno_sel = on_page[next];
              viewer.show_sidebar = true;
              viewer.sidebar_mode = 2;  // Switch to Marks tab
              viewer.toast = "Annotation " + std::to_string(viewer.anno_sel) +
                             "  ·  Tab next  ·  Shift+Tab prev";
              dirty = true;
            }
          }
          break;
        }
        case LUI_EVENT_TEXT_INPUT: {
          char ch = event.data.text.text[0];
          if (!viewer.toast.empty()) {  // any key dismisses a lingering toast
            viewer.toast.clear();
            dirty = true;
          }
          if (viewer.editing_field) {
            if ((unsigned char)ch >= 0x20 && viewer.edit_field_buf.size() < 240) {
              viewer.edit_field_buf += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (viewer.export_active) {
            if ((unsigned char)ch >= 0x20) {
              viewer.export_buf += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (viewer.extract_search_active) {
            if ((unsigned char)ch >= 0x20 && viewer.extract_search.size() < 60) {
              viewer.extract_search += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (viewer.bookmark_filtering) {
            if ((unsigned char)ch >= 0x20 && viewer.bookmark_filter.size() < 60) {
              viewer.bookmark_filter += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (viewer.freetext_typing) {
            if ((unsigned char)ch >= 0x20 && !viewer.freetexts.empty() &&
                viewer.freetexts.back().text.size() < kMaxAddedTextBytes) {
              viewer.freetexts.back().text += event.data.text.text;
              lay_out_text(viewer, viewer.freetexts.back());
              dirty = true;
            }
            break;
          }
          if (viewer.note_typing) {
            if ((unsigned char)ch >= 0x20 && !viewer.notes.empty() &&
                viewer.notes.back().text.size() < 240) {
              viewer.notes.back().text += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (viewer.goto_active) {
            if (ch >= '0' && ch <= '9' && viewer.goto_buf.size() < 7) {
              viewer.goto_buf += ch;
              dirty = true;
            }
            break;
          }
          if (viewer.search_active) {
            if ((unsigned char)ch >= 0x20) {  // printable (incl. UTF-8 lead)
              viewer.query += event.data.text.text;
              dirty = true;
            }
            break;
          }
          if (ch == 'p' || ch == 'P') {
            viewer.goto_active = true;
            viewer.goto_buf.clear();
            dirty = true;
          } else if (ch == '/') {
            if (!viewer.doc.loaded()) { dirty = true; break; }
            // If in outline sidebar mode, filter bookmarks instead.
            if (viewer.show_sidebar && viewer.sidebar_mode == 0 && has_outline(viewer)) {
              viewer.bookmark_filtering = true;
              viewer.bookmark_filter.clear();
            } else if (viewer.show_sidebar && viewer.sidebar_mode == 2) {
              // In Marks tab, filter annotations.
              viewer.bookmark_filtering = true;
              viewer.bookmark_filter.clear();
              viewer.toast = "Filter annotations  ·  type to filter  ·  Esc clear";
            } else {
              viewer.search_active = true;
              viewer.query.clear();
              viewer.match_page = -1;
              viewer.match_quads.clear();
              viewer.match_index = -1;
            }
            dirty = true;
          } else if (ch == 'n') {
            if (viewer.match_page >= 0 &&
                viewer.match_index + 1 < (int)viewer.match_quads.size()) {
              viewer.match_index++;
              scroll_to_current_match(viewer, content_h);
            } else if (!viewer.query.empty()) {
              run_search(viewer, viewer.page + 1, +1, content_h);
            }
            dirty = true;
          } else if (ch == 'N') {
            if (viewer.match_page >= 0 && viewer.match_index > 0) {
              viewer.match_index--;
              scroll_to_current_match(viewer, content_h);
            } else if (!viewer.query.empty()) {
              run_search(viewer, viewer.page - 1, -1, content_h);
            }
            dirty = true;
          } else if (ch == '+' || ch == '=') {
            if (viewer.presentation_mode) {
              viewer.presentation_interval = std::max(1, viewer.presentation_interval - 1);
              viewer.presentation_next_ms = now_ms() + viewer.presentation_interval * 1000;
              viewer.toast = "Presentation speed: " + std::to_string(viewer.presentation_interval) + "s";
            } else {
              viewer.fit_width = false;
              viewer.zoom = clampf(viewer.zoom * kZoomStep, kMinZoom, kMaxZoom);
              schedule_page_render(viewer);
            }
            dirty = true;
          } else if (ch == '-' || ch == '_') {
            if (viewer.presentation_mode) {
              viewer.presentation_interval = std::min(30, viewer.presentation_interval + 1);
              viewer.presentation_next_ms = now_ms() + viewer.presentation_interval * 1000;
              viewer.toast = "Presentation speed: " + std::to_string(viewer.presentation_interval) + "s";
            } else {
              viewer.fit_width = false;
              viewer.zoom = clampf(viewer.zoom / kZoomStep, kMinZoom, kMaxZoom);
              schedule_page_render(viewer);
            }
            dirty = true;
          } else if (ch == '9') {
            // Toggle continuous scroll mode.
            if (viewer.doc.loaded()) {
              viewer.scroll_continuous = !viewer.scroll_continuous;
              viewer.toast = viewer.scroll_continuous ? "Continuous scroll  ·  9 to toggle"
                                                       : "Single page mode";
              if (viewer.scroll_continuous) {
                viewer.fit_width = true;  // best with fit-width
              }
              schedule_page_render(viewer);
              dirty = true;
            }
          } else if (ch == '0') {
            // When in shape mode, toggle fill alpha; otherwise fit-width.
            if (viewer.shape_placing) {
              const float fills[] = {0.0f, 0.3f, 0.6f, 0.9f};
              int cur = 0;
              for (int i = 0; i < 4; ++i) {
                if (std::fabs(viewer.anno_fill_alpha - fills[i]) < 0.05f) cur = (i + 1) % 4;
              }
              viewer.anno_fill_alpha = fills[cur];
              viewer.toast = cur == 0 ? "Shape fill: off" :
                              std::string("Shape fill: ") + std::to_string((int)(fills[cur] * 100)) + "%";
            } else {
              viewer.fit_width = true;
              schedule_page_render(viewer);
            }
            dirty = true;
          } else if (ch == '1') {
            viewer.fit_width = false;
            viewer.zoom = 96.0f / 72.0f;  // ~100% at 96 DPI
            schedule_page_render(viewer);
            dirty = true;
          } else if (ch == 'f' || ch == 'F') {
            viewer.fit_width = false;
            viewer.zoom = fit_page_zoom(viewer, content_w, content_h);
            schedule_page_render(viewer);
            dirty = true;
          } else if (ch == 'j') {
            go_to_page(viewer, viewer.page + 1);
            dirty = true;
          } else if (ch == 'k') {
            go_to_page(viewer, viewer.page - 1);
            dirty = true;
          } else if (ch == 'o' || ch == 'O') {
            open_via_dialog(viewer, win);
            dirty = true;
          } else if (ch == 'b' || ch == 'B') {
            viewer.show_sidebar = !viewer.show_sidebar;
            dirty = true;
          } else if (ch == 't' || ch == 'T') {
            viewer.show_sidebar = true;
            viewer.sidebar_mode = 1;  // Pages (thumbnails)
            dirty = true;
          } else if (ch == 'i' || ch == 'I') {
            viewer.right_panel = (viewer.right_panel == 1) ? 0 : 1;
            viewer.info_scroll = 0;
            dirty = true;
          } else if (ch == 'r' || ch == 'R') {
            viewer.right_panel = (viewer.right_panel == 2) ? 0 : 2;
            viewer.info_scroll = 0;
            if (viewer.right_panel == 2 && !viewer.revisions_loaded) {
              const nanopdf::Pdf* pdf = viewer.doc.pdf();
              if (pdf)
                viewer.revisions =
                    nanopdf::detect_revision_history(*pdf).revisions;
              viewer.revisions_loaded = true;
            }
            dirty = true;
          } else if (ch == 'd' || ch == 'D') {
            if (viewer.right_panel == 2 && viewer.rev_selected >= 0) {
              viewer.rev_mode = (viewer.rev_mode + 1) % 3;  // After/Before/Diff
              dirty = true;
            }
          } else if (ch == 'g' || ch == 'G') {
            viewer.debug_mode = !viewer.debug_mode;
            viewer.right_panel = viewer.debug_mode ? 3 : 0;
            viewer.info_scroll = 0;
            if (!viewer.debug_mode) {
              viewer.debug_hits.clear();
              viewer.debug_page = -1;
              viewer.debug_sel = -1;
              viewer.debug_dump.clear();
            }
            dirty = true;
          } else if (ch == 's' || ch == 'S') {
            // Screenshot: render a fresh frame, then save the window surface.
            lvg_surface_t* surface = lui_window_get_surface(win);
            if (surface) {
              draw(viewer, surface);
              take_screenshot(viewer, surface);
            }
            dirty = true;
          } else if (ch == ']') {
            viewer.rotation = (viewer.rotation + 90) % 360;  // rotate CW
            schedule_page_render(viewer);
            dirty = true;
          } else if (ch == '[') {
            viewer.rotation = (viewer.rotation + 270) % 360;  // rotate CCW
            schedule_page_render(viewer);
            dirty = true;
          } else if (ch == 'h' || ch == 'H' || ch == 'u' || ch == 'U' ||
                     ch == 'x' || ch == 'X' || ch == 'q' || ch == 'Q') {
            // Mark up the current text selection (h=highlight, u=underline,
            // x=strikethrough, q=squiggly).
            if (viewer.sel_page >= 0 && !viewer.sel_quads.empty()) {
              nanopdf::MarkupType ty =
                  (ch == 'u' || ch == 'U')   ? nanopdf::MarkupType::Underline
                  : (ch == 'x' || ch == 'X') ? nanopdf::MarkupType::StrikeOut
                  : (ch == 'q' || ch == 'Q') ? nanopdf::MarkupType::Squiggly
                                             : nanopdf::MarkupType::Highlight;
              Viewer::Markup mk;
              mk.page = viewer.sel_page;
              mk.quads = along_text(viewer, viewer.sel_page, viewer.sel_quads);
              mk.type = ty;
              mk.r = viewer.anno_color_r;
              mk.g = viewer.anno_color_g;
              mk.b = viewer.anno_color_b;
              viewer.markups.push_back(mk);
              viewer.undo_stack.push_back({Viewer::AnnoMarkup, viewer.markups.size() - 1});
              viewer.redo_stack.clear();
              viewer.toast = "Annotated  ·  'z' undo  ·  'w' save copy";
              viewer.sel_page = -1;
              viewer.sel_quads.clear();
              viewer.sel_text.clear();
            } else {
              viewer.toast = "Select text first (h=highlight u=underline "
                             "x=strikethrough q=squiggly)";
            }
            dirty = true;
          } else if (ch == ',' && (viewer.shape_placing || viewer.ink_drawing)) {
            viewer.anno_line_width = std::max(0.5f, viewer.anno_line_width - 0.5f);
            viewer.toast = std::string("Line width: ") +
                           std::to_string((int)(viewer.anno_line_width * 10) / 10.0f) + "pt";
            dirty = true;
          } else if (ch == '.' && (viewer.shape_placing || viewer.ink_drawing)) {
            viewer.anno_line_width = std::min(8.0f, viewer.anno_line_width + 0.5f);
            viewer.toast = std::string("Line width: ") +
                           std::to_string((int)(viewer.anno_line_width * 10) / 10.0f) + "pt";
             dirty = true;
          } else if (ch == '\\') {
            // Image stamp: place an image on the page.
            if (!viewer.doc.loaded()) { viewer.toast = "Open a document first"; dirty = true; }
            else {
              viewer.stamp_placing = true;
              viewer.export_active = true;
              viewer.export_buf.clear();
              viewer.export_mode = 6;
              viewer.toast = "Enter image path, or Enter to browse:";
              dirty = true;
            }
          } else if (ch == '`') {
            viewer.right_panel = (viewer.right_panel == 6) ? 0 : 6;
            viewer.info_scroll = 0;
            dirty = true;
          } else if (ch == '?') {
            viewer.show_help = !viewer.show_help;
            dirty = true;
          } else if (ch == 'm' || ch == 'M') {
            viewer.note_placing = true;
            viewer.toast = "Click on the page to place a note";
            dirty = true;
          } else if (ch == 'a' || ch == 'A') {
            // Cycle shape annotation mode: off -> rect -> oval -> line -> arrow -> off.
            if (viewer.shape_placing) {
              if (viewer.shape_kind == Viewer::ShapeKind::Rectangle)
                viewer.shape_kind = Viewer::ShapeKind::Oval;
              else if (viewer.shape_kind == Viewer::ShapeKind::Oval)
                viewer.shape_kind = Viewer::ShapeKind::Line;
              else if (viewer.shape_kind == Viewer::ShapeKind::Line)
                viewer.shape_kind = Viewer::ShapeKind::Arrow;
              else
                viewer.shape_placing = false;
            } else {
              viewer.shape_placing = true;
              viewer.shape_kind = Viewer::ShapeKind::Rectangle;
            }
            if (viewer.shape_placing) {
              const char* sk = viewer.shape_kind == Viewer::ShapeKind::Rectangle ? "Rect"
                              : viewer.shape_kind == Viewer::ShapeKind::Oval ? "Oval"
                              : viewer.shape_kind == Viewer::ShapeKind::Line ? "Line"
                                                                             : "Arrow";
              viewer.toast = std::string("Shape: ") + sk +
                             "  ·  drag on page  ·  '1-6' color  ·  'a' cycle";
            } else {
              viewer.toast = "Shapes off";
            }
            dirty = true;
          } else if (ch == '1') {
            if (!apply_color_to_annotation(viewer, 1.0f, 0.0f, 0.0f)) {
              viewer.fit_width = false;
              viewer.zoom = 96.0f / 72.0f;
              schedule_page_render(viewer);
            }
            dirty = true;
          } else if (ch == '2') {
            apply_color_to_annotation(viewer, 0.0f, 0.7f, 0.0f);
            dirty = true;
          } else if (ch == '3') {
            apply_color_to_annotation(viewer, 0.0f, 0.5f, 1.0f);
            dirty = true;
          } else if (ch == '4') {
            apply_color_to_annotation(viewer, 1.0f, 1.0f, 0.0f);
            dirty = true;
          } else if (ch == '5') {
            apply_color_to_annotation(viewer, 1.0f, 0.0f, 1.0f);
            dirty = true;
          } else if (ch == '6') {
            apply_color_to_annotation(viewer, 0.0f, 1.0f, 1.0f);
            dirty = true;
          } else if (ch == '7') {
            apply_color_to_annotation(viewer, 1.0f, 0.5f, 0.0f);  // Orange
            dirty = true;
          } else if (ch == '8') {
            apply_color_to_annotation(viewer, 0.5f, 0.0f, 0.5f);  // Purple
            dirty = true;
          } else if (ch == 'z' || ch == 'Z') {
            // Undo the most recently added annotation.
            if (viewer.undo_stack.empty()) {
              viewer.toast = "Nothing to undo";
            } else {
              Viewer::AnnoAction act = viewer.undo_stack.back();
              viewer.undo_stack.pop_back();
              if (act.op == Viewer::AnnoMarkup && !viewer.markups.empty()) {
                viewer.markups.pop_back();
              } else if (act.op == Viewer::AnnoNote && !viewer.notes.empty()) {
                viewer.notes.pop_back();
              } else               if (act.op == Viewer::AnnoShape && !viewer.shapes.empty()) {
                viewer.shapes.pop_back();
              } else if (act.op == Viewer::AnnoInk && !viewer.ink_strokes.empty()) {
                viewer.ink_strokes.pop_back();
              } else               if (act.op == Viewer::AnnoFreeText && !viewer.freetexts.empty()) {
                viewer.freetexts.pop_back();
              } else if (act.op == Viewer::AnnoStamp && !viewer.image_stamps.empty()) {
                viewer.image_stamps.pop_back();
              }
              viewer.redo_stack.push_back(act);
              viewer.toast = "Undid annotation  ·  'y' redo";
            }
            dirty = true;
          } else if (ch == 'y' || ch == 'Y') {
            // Redo the most recently undone annotation.
            if (viewer.redo_stack.empty()) {
              viewer.toast = "Nothing to redo";
            } else {
              Viewer::AnnoAction act = viewer.redo_stack.back();
              viewer.redo_stack.pop_back();
              if (act.op == Viewer::AnnoMarkup && act.index < viewer.markups.size()) {
                Viewer::Markup mk = viewer.markups[act.index];
                viewer.markups.push_back(mk);
              } else if (act.op == Viewer::AnnoNote && act.index < viewer.notes.size()) {
                viewer.notes.push_back(viewer.notes[act.index]);
              } else               if (act.op == Viewer::AnnoShape && act.index < viewer.shapes.size()) {
                viewer.shapes.push_back(viewer.shapes[act.index]);
              } else               if (act.op == Viewer::AnnoInk && act.index < viewer.ink_strokes.size()) {
                viewer.ink_strokes.push_back(viewer.ink_strokes[act.index]);
              } else               if (act.op == Viewer::AnnoFreeText && act.index < viewer.freetexts.size()) {
                viewer.freetexts.push_back(viewer.freetexts[act.index]);
              } else if (act.op == Viewer::AnnoStamp && act.index < viewer.image_stamps.size()) {
                viewer.image_stamps.push_back(viewer.image_stamps[act.index]);
              }
              viewer.undo_stack.push_back(act);
              viewer.toast = "Redid annotation";
            }
            dirty = true;
          } else if (ch == 'c' || ch == 'C') {
            // Toggle search case sensitivity when search is active.
            if (!viewer.query.empty() || viewer.search_active) {
              viewer.search_case_sensitive = !viewer.search_case_sensitive;
              viewer.toast = viewer.search_case_sensitive ? "Case: sensitive"
                                                          : "Case: insensitive";
              if (!viewer.query.empty()) {
                viewer.match_page = -1;
                viewer.match_quads.clear();
                viewer.match_index = -1;
              }
            }
            dirty = true;
          } else if (ch == 'e' || ch == 'E') {
            // Export dialog.
            viewer.export_active = true;
            viewer.export_buf.clear();
            viewer.export_mode = 0;
            viewer.toast = "Export path[:page_range]  (enter to confirm, esc to cancel)";
            dirty = true;

          } else if (ch == '\'') {
            // Toggle redaction mode.
            viewer.redact_mode = !viewer.redact_mode;
            if (viewer.redact_mode) {
              viewer.ink_drawing = false;
              viewer.shape_placing = false;
              viewer.note_placing = false;
              viewer.toast = "Redact: drag to mark areas  ·  w to apply + save";
            } else {
              viewer.toast = "Redact off";
            }
            dirty = true;
          } else if (ch == ';') {
            // Toggle freehand/ink drawing mode.
            viewer.ink_drawing = !viewer.ink_drawing;
            if (viewer.ink_drawing) {
              viewer.shape_placing = false;
              viewer.note_placing = false;
              viewer.toast = "Ink drawing: drag to draw  ·  ';' stop";
            } else {
              viewer.current_ink = nullptr;
              viewer.toast = "Ink off";
            }
            dirty = true;
          } else if (ch == '.') {
            // Toggle bookmark for current page.
            if (viewer.doc.loaded()) {
              if (viewer.page < (int)viewer.bookmarks.size()) {
                viewer.bookmarks[viewer.page] = !viewer.bookmarks[viewer.page];
                viewer.toast = viewer.bookmarks[viewer.page]
                                   ? "Page bookmarked  ·  '.' toggle"
                                   : "Bookmark removed";
                dirty = true;
              }
            }
          } else if (ch == 'u' || ch == 'U') {
            // Open URL: download and open a PDF from a URL.
            viewer.export_active = true;
            viewer.export_buf.clear();
            viewer.export_mode = 2;  // URL mode
            viewer.toast = "Enter PDF URL:  (enter to download, esc to cancel)";
            dirty = true;
          } else if (ch == 'v' || ch == 'V') {
            // Combine: append another PDF to current document.
            if (!viewer.doc_path.empty()) {
              std::string cmd = "zenity --file-selection --file-filter=\"PDF files (*.pdf)\" --title=\"Select PDF to append\" 2>/dev/null";
              FILE* fp = popen(cmd.c_str(), "r");
              if (fp) {
                char path[4096] = {0};
                if (fgets(path, sizeof(path), fp)) {
                  size_t n = strlen(path);
                  while (n > 0 && (path[n-1] == '\n' || path[n-1] == '\r')) path[--n] = 0;
                  if (n > 0) {
                    // Load the second PDF and merge.
                    std::vector<uint8_t> data1 = viewer.doc.data();
                    FILE* f2 = std::fopen(path, "rb");
                    if (f2) {
                      std::fseek(f2, 0, SEEK_END);
                      long n2 = std::ftell(f2);
                      std::fseek(f2, 0, SEEK_SET);
                      std::vector<uint8_t> data2((size_t)(n2 > 0 ? n2 : 0));
                      if (n2 > 0) (void)std::fread(data2.data(), 1, (size_t)n2, f2);
                      std::fclose(f2);
                      std::vector<std::vector<uint8_t>> inputs = {data1, data2};
                      std::vector<uint8_t> merged;
                      nanopdf::WriteResult wr =
                          nanopdf::PdfWriter::merge_pdfs(inputs, merged);
                      if (wr.success) {
                        std::string out = viewer.doc_path;
                        size_t dot = out.find_last_of('.');
                        out = (dot == std::string::npos ? out : out.substr(0, dot)) +
                              ".merged.pdf";
                        FILE* fo = std::fopen(out.c_str(), "wb");
                        if (fo) {
                          std::fwrite(merged.data(), 1, merged.size(), fo);
                          std::fclose(fo);
                          viewer.toast = std::string("Merged -> ") + out;
                        } else {
                          viewer.toast = "Merge write failed";
                        }
                      } else {
                        viewer.toast = "Merge failed: " + wr.error;
                      }
                    } else {
                      viewer.toast = "Cannot open selected file";
                    }
                  }
                }
                pclose(fp);
              } else {
                viewer.toast = "Combine dialog not available (install zenity)";
              }
            } else {
              viewer.toast = "Open a document first";
            }
            dirty = true;
          } else if (ch == 'l' || ch == 'L') {
            // Print: show dialog for page range then send to lp.
            if (!viewer.doc_path.empty()) {
              viewer.export_active = true;
              viewer.export_buf.clear();
              viewer.export_mode = 4;  // print mode
              viewer.toast = "Print: enter page range [all/1-5,7,9]  (enter to print, esc to cancel)";
            } else {
              viewer.toast = "No document to print";
            }
            dirty = true;
          } else if (ch == 'w' || ch == 'W') {
            save_markups(viewer);
            dirty = true;
          }
          break;
        }
        case LUI_EVENT_MOUSE_MOVE: {
          viewer.mouse_x = (int)event.data.mouse_move.x;
          viewer.mouse_y = (int)event.data.mouse_move.y;
          if (viewer.current_ink && viewer.current_ink->page == viewer.page) {
            double gx, gy;
            screen_to_page(viewer, viewer.mouse_x, viewer.mouse_y, &gx, &gy);
            viewer.current_ink->points.push_back({gx, gy});
            dirty = true;
          } else if (viewer.selecting) {
            viewer.sel_x1 = viewer.mouse_x;
            viewer.sel_y1 = viewer.mouse_y;
            dirty = true;
          } else if (!viewer.doc.loaded()) {
            dirty = true;  // refresh the Open-button hover state
          }
          break;
        }
        case LUI_EVENT_MOUSE_DOWN: {
          if (event.data.mouse_button.button != LUI_MOUSE_LEFT) break;
          int mx = (int)event.data.mouse_button.x;
          int my = (int)event.data.mouse_button.y;
          viewer.mouse_x = mx;
          viewer.mouse_y = my;
          // Double-click detection: edit note/freetext text.
          uint64_t dc_now = now_ms();
          bool is_double_click = (dc_now - viewer.last_click_ms < 500);
          viewer.last_click_ms = dc_now;
          if (is_double_click && viewer.doc.loaded() && my >= kToolbarH &&
              mx >= content_x && mx < W - right_w && !viewer.export_active &&
              !viewer.search_active && !viewer.goto_active) {
            // Find the annotation at click position.
            double dgx, dgy;
            screen_to_page(viewer, mx, my, &dgx, &dgy);
            // Check notes.
            for (size_t ni = 0; ni < viewer.notes.size(); ++ni) {
              auto& n = viewer.notes[ni];
              if (n.page != viewer.page) continue;
              if (std::abs(dgx - n.x) < 20 && std::abs(dgy - n.y) < 20) {
                viewer.note_typing = true;
                // Move this note to the back so typing edits the right one.
                viewer.notes.push_back(n);
                viewer.notes.erase(viewer.notes.begin() + (long)ni);
                viewer.toast = "Edit note text  ·  Enter confirm  ·  Esc cancel";
                dirty = true; break;
              }
            }
            // Check freetext.
            for (size_t fi = 0; fi < viewer.freetexts.size(); ++fi) {
              auto& ft = viewer.freetexts[fi];
              if (ft.page != viewer.page) continue;
              if (dgx >= ft.x && dgx <= ft.x + ft.w && dgy >= ft.y && dgy <= ft.y + ft.h) {
                viewer.freetext_typing = true;
                viewer.freetexts.push_back(ft);
                viewer.freetexts.erase(viewer.freetexts.begin() + (long)fi);
                viewer.toast = "Edit text  ·  Enter confirm  ·  Shift+Enter new line  ·  Esc cancel";
                dirty = true; break;
              }
            }
            if (dirty) break;
          }
          if (viewer.doc.loaded() && my <= kToolbarH) {
            if (mx >= viewer.page_prev_btn_x &&
                mx < viewer.page_prev_btn_x + viewer.page_prev_btn_w &&
                my >= viewer.page_prev_btn_y &&
                my < viewer.page_prev_btn_y + viewer.page_prev_btn_h) {
              go_to_page(viewer, viewer.page - 1);
              dirty = true;
              break;
            }
            if (mx >= viewer.page_next_btn_x &&
                mx < viewer.page_next_btn_x + viewer.page_next_btn_w &&
                my >= viewer.page_next_btn_y &&
                my < viewer.page_next_btn_y + viewer.page_next_btn_h) {
              go_to_page(viewer, viewer.page + 1);
              dirty = true;
              break;
            }
            if (mx >= viewer.page_num_btn_x &&
                mx < viewer.page_num_btn_x + viewer.page_num_btn_w &&
                my >= viewer.page_num_btn_y &&
                my < viewer.page_num_btn_y + viewer.page_num_btn_h) {
              viewer.goto_active = true;
              viewer.goto_buf.clear();
              dirty = true;
              break;
            }
          }
          const int panel_y = sidebar_panel_y();
          if (content_x > 0 && mx < content_x) {  // sidebar
            if (my >= kToolbarH && my < panel_y) {
              int qt = kSidebarW / 4;
              int tab = (mx < qt) ? 0 : (mx < qt * 2) ? 1 : (mx < qt * 3) ? 2 : 3;
              viewer.sidebar_mode = tab;
              dirty = true;
            } else if (my >= panel_y) {
              if (viewer.sidebar_mode == 0 && has_outline(viewer)) {
                const std::vector<pdfview::Bookmark>& bm = viewer.doc.outline();
                int row = (my - panel_y + viewer.sidebar_scroll) / kRowH;
                if (row >= 0 && row < (int)bm.size()) {
                  // Check if click is on the expand/collapse toggle area (indent area).
                  if (bm[row].depth >= 0) {
                    int indent = bm[row].depth * 14;
                    int icon_x = 12 + indent;
                    if (mx >= icon_x && mx < icon_x + 14) {
                      viewer.outline_expanded[row] = !viewer.outline_expanded[row];
                      dirty = true;
                      break;
                    }
                  }
                  if (bm[row].page >= 0) {
                    go_to_page(viewer, bm[row].page);
                    dirty = true;
                  }
                }
              } else if (viewer.sidebar_mode == 1) {
                int row = (my - panel_y + viewer.thumb_scroll) / kThumbCellH;
                if (row >= 0 && row < viewer.doc.page_count()) {
                  go_to_page(viewer, row);
                  dirty = true;
                }
              } else if (viewer.sidebar_mode == 3) {
                // Files tab: click to extract embedded file.
                int row = (my - panel_y + viewer.sidebar_scroll) / kRowH;
                if (row >= 0 && row < (int)viewer.embedded_files.size()) {
                  const auto& fe = viewer.embedded_files[row];
                  extract_embedded_file(viewer, fe);
                }
                dirty = true;
              } else if (viewer.sidebar_mode == 2) {
                int total = (int)(viewer.markups.size() + viewer.notes.size() + viewer.shapes.size() + viewer.ink_strokes.size() + viewer.freetexts.size() + viewer.image_stamps.size());
                int row = (my - panel_y + viewer.sidebar_scroll) / kRowH;
                if (row >= 0 && row < total) {
                  // Build annotation page array.
                  int idx = 0;
                  int apage = -1;
                  for (const auto& m : viewer.markups) {
                    if (idx == row) { apage = m.page; break; } ++idx;
                  }
                  if (apage < 0) {
                    for (const auto& n : viewer.notes) {
                      if (idx == row) { apage = n.page; break; } ++idx;
                    }
                  }
                  if (apage < 0) {
                    for (const auto& s : viewer.shapes) {
                      if (idx == row) { apage = s.page; break; } ++idx;
                    }
                  }
                  if (apage < 0) {
                    for (const auto& ik : viewer.ink_strokes) {
                      if (idx == row) { apage = ik.page; break; } ++idx;
                    }
                  }
                  if (apage < 0) {
                    for (const auto& ft : viewer.freetexts) {
                      if (idx == row) { apage = ft.page; break; } ++idx;
                    }
                  }
                  if (apage < 0) {
                    for (const auto& is : viewer.image_stamps) {
                      if (idx == row) { apage = is.page; break; } ++idx;
                    }
                  }
                  if (apage >= 0) {
                    go_to_page(viewer, apage);
                    viewer.anno_sel = row;
                    dirty = true;
                  }
                }
              }
            }
            break;
          }
          if (right_w > 0 && mx >= W - right_w) {  // right panel
            if (viewer.right_panel == 2 && my >= kToolbarH) {
              int rrow = (my - kToolbarH + viewer.info_scroll) / kRevRowH;
              int idx = rrow - 1;  // row 0 = "current document"
              if (idx >= -1 && idx < (int)viewer.revisions.size()) {
                viewer.rev_selected = idx;
                viewer.rev_mode = (idx < 0) ? 0 : 1;  // current=After, rev=Before
                dirty = true;
              }
            } else if (viewer.right_panel == 3 && my >= kToolbarH) {
              int lh = viewer.font ? lui_font_line_height(viewer.font) : 14;
              int first = kToolbarH + 8 + lh + 8 - viewer.info_scroll;
              int idx = (my - first) / kRowH;
              if (idx >= 0 && idx < (int)viewer.debug_hits.size()) {
                viewer.debug_sel = idx;
                const pdfview::RegionHit& h = viewer.debug_hits[idx];
                if (h.obj_num >= 0)
                  viewer.debug_dump = pdfview::dump_object(
                      viewer.doc, (uint32_t)h.obj_num, (uint16_t)h.gen_num);
                else
                  viewer.debug_dump =
                      h.detail.empty() ? "(no PDF object)" : h.detail;
                dirty = true;
              }
            } else if (viewer.right_panel == 5 && my >= kToolbarH) {
              // Click on a search result to jump to that page.
              int lh = viewer.font ? lui_font_line_height(viewer.font) : 14;
              int hdr_h = lh + 16;
              int row_h = kRowH;
              int idx = (my - kToolbarH - hdr_h + viewer.info_scroll) / row_h;
              if (idx >= 0 && idx < (int)viewer.all_match_pages.size()) {
                int target = viewer.all_match_pages[idx];
                go_to_page(viewer, target);
                // Also update the match_page/index to highlight it.
                viewer.match_page = target;
                viewer.match_quads = collect_matches(viewer, target, viewer.query);
                viewer.match_index = 0;
                dirty = true;
              }
            }
            break;
          }
          // Recent files overlay: click to open a file.
          if (viewer.recent_active && !viewer.recent_files.empty() &&
              mx >= viewer.page_prev_btn_x &&
              mx < viewer.page_prev_btn_x + viewer.page_prev_btn_w &&
              my >= viewer.page_prev_btn_y &&
              my < viewer.page_prev_btn_y + viewer.page_prev_btn_h) {
            const int lh = viewer.font ? lui_font_line_height(viewer.font) : 14;
            const int item_h = lh + 8;
            const int pad = 12;
            // Recently stored in v.page_prev_btn vars.
            int bx = viewer.page_prev_btn_x, by = viewer.page_prev_btn_y;
            int bw = viewer.page_prev_btn_w;
            int rel_y = my - (by + 6 + lh + 4);  // offset from list start
            int idx = rel_y / item_h;
            if (idx >= 0 && idx < (int)viewer.recent_files.size()) {
              if (load_document(viewer, win, viewer.recent_files[idx].c_str())) {
                viewer.recent_active = false;
              }
              dirty = true;
              break;
            }
          }
          // Empty state: click the "Open PDF…" button.
          if (!viewer.doc.loaded() && viewer.open_btn_w > 0 &&
              mx >= viewer.open_btn_x &&
              mx < viewer.open_btn_x + viewer.open_btn_w &&
              my >= viewer.open_btn_y &&
              my < viewer.open_btn_y + viewer.open_btn_h) {
            open_via_dialog(viewer, win);
            dirty = true;
            break;
          }
          // Form field editing: click on a form field to edit it.
          if (!viewer.note_placing && !viewer.shape_placing &&
              viewer.right_panel == 1 && my >= kToolbarH &&
              mx >= content_x && mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            const nanopdf::Pdf* pdf = viewer.doc.pdf();
            if (pdf && !pdf->catalog.form_fields.empty()) {
              int found = -1;
              for (size_t i = 0; i < pdf->catalog.form_fields.size(); ++i) {
                const auto& f = pdf->catalog.form_fields[i];
                if (!f || f->widgets.empty()) continue;
                const auto& w = f->widgets[0];
                if (is_on_page(*pdf, viewer.page, *w) &&
                    gx >= w->rect[0] && gx <= w->rect[2] &&
                    gy >= w->rect[1] && gy <= w->rect[3]) {
                  found = (int)i;
                  break;
                }
              }
              if (found >= 0) {
                const auto& ff = pdf->catalog.form_fields[found];
                viewer.editing_field = true;
                viewer.edit_field_page = viewer.page;
                viewer.edit_field_index = found;
                viewer.edit_field_name = ff->partial_name;
                viewer.edit_field_buf = (ff->field_value.type == nanopdf::Value::STRING)
                                            ? ff->field_value.str : "";
                viewer.toast = std::string("Editing: ") +
                               (ff->partial_name.empty() ? "(unnamed)" : ff->partial_name) +
                               "  (enter to confirm)";
                dirty = true;
                break;
              }
            }
          }
          // Image stamp placement.
          if (viewer.stamp_placing && !viewer.image_stamps.empty() &&
              my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            if ((viewer.doc.page_rotation(viewer.page) -
                 viewer.doc.page_rotation(viewer.image_stamps.back().page)) % 180) {
              std::swap(viewer.image_stamps.back().w, viewer.image_stamps.back().h);
            }
            viewer.image_stamps.back().x = gx - viewer.image_stamps.back().w / 2;
            viewer.image_stamps.back().y = gy - viewer.image_stamps.back().h / 2;
            viewer.image_stamps.back().page = viewer.page;
            viewer.stamp_placing = false;
            viewer.undo_stack.push_back({Viewer::AnnoStamp, viewer.image_stamps.size() - 1});
            viewer.redo_stack.clear();
            viewer.toast = "Image placed  ·  'z' undo  ·  'w' save  ·  '\\' stamp";
            dirty = true;
            break;
          }
          // Free text placement.
          if (viewer.freetext_placing && my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            Viewer::FreeTextAnno ft;
            ft.page = viewer.page;
            // 200 to the right and 30 up from the click, on the page as it is shown.
            double dx = 200, dy = 30;
            switch (viewer.doc.page_rotation(viewer.page)) {
              case 90:  dx = -30; dy = 200; break;
              case 180: dx = -200; dy = -30; break;
              case 270: dx = 30; dy = -200; break;
              default: break;
            }
            ft.x = std::min(gx, gx + dx); ft.y = std::min(gy, gy + dy);
            ft.w = std::abs(dx); ft.h = std::abs(dy);
            ft.r = viewer.anno_color_r;
            ft.g = viewer.anno_color_g;
            ft.b = viewer.anno_color_b;
            lay_out_text(viewer, ft);
            viewer.freetexts.push_back(ft);
            viewer.freetext_placing = false;
            viewer.freetext_typing = true;
            viewer.toast.clear();
            dirty = true;
            break;
          }
          // Note placement: drop a sticky note where clicked, then type it.
          if (viewer.note_placing && my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            viewer.notes.push_back({viewer.page, gx, gy, ""});
            viewer.note_placing = false;
            viewer.note_typing = true;
            viewer.toast.clear();
            dirty = true;
            break;
          }
          // Redaction mode: start marking area.
          if (viewer.redact_mode && my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            // Use selecting mechanism to track the drag rect.
            viewer.selecting = true;
            viewer.sel_x0 = viewer.sel_x1 = mx;
            viewer.sel_y0 = viewer.sel_y1 = my;
            viewer.shape_place_page = viewer.page;
            viewer.shape_place_x = gx;
            viewer.shape_place_y = gy;
            dirty = true;
            break;
          }
          // Ink/freehand drawing: start a new stroke.
          if (viewer.ink_drawing && my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            Viewer::InkStroke stroke;
            stroke.page = viewer.page;
            stroke.r = viewer.anno_color_r;
            stroke.g = viewer.anno_color_g;
            stroke.b = viewer.anno_color_b;
            stroke.alpha = 1.0f;
            stroke.line_width = viewer.anno_line_width;
            stroke.points.push_back({gx, gy});
            viewer.ink_strokes.push_back(stroke);
            viewer.current_ink = &viewer.ink_strokes.back();
            viewer.selecting = true;
            viewer.sel_x0 = viewer.sel_x1 = mx;
            viewer.sel_y0 = viewer.sel_y1 = my;
            dirty = true;
            break;
          }
          // Shape placement: record start point.
          if (viewer.shape_placing && my >= kToolbarH && mx >= content_x &&
              mx < W - right_w && viewer.doc.loaded()) {
            double gx, gy;
            screen_to_page(viewer, mx, my, &gx, &gy);
            viewer.shape_place_page = viewer.page;
            viewer.shape_place_x = gx;
            viewer.shape_place_y = gy;
            viewer.selecting = true;
            viewer.sel_x0 = viewer.sel_x1 = mx;
            viewer.sel_y0 = viewer.sel_y1 = my;
            // Temporarily disable shape mode so the up handler creates the shape.
            viewer.toast = "Drag to place shape";
            dirty = true;
            break;
          }
          // Click on annotation on page to select it in the marks panel.
          if (!viewer.shape_placing && !viewer.note_placing) {
            int hit = hit_test_annotation(viewer, mx, my);
            if (hit >= 0) {
              viewer.anno_sel = hit;
              viewer.show_sidebar = true;
              viewer.sidebar_mode = 2;  // Switch to marks tab.
              if (viewer.right_panel == 0) {
                viewer.toast = "Annotation selected  ·  Delete to remove  ·  Marks tab";
              }
              dirty = true;
              break;
            }
          }
          // Page area: begin a drag selection.
          if (my >= kToolbarH && mx >= content_x && mx < W - right_w &&
              viewer.doc.loaded()) {
            viewer.selecting = true;
            viewer.sel_x0 = viewer.sel_x1 = mx;
            viewer.sel_y0 = viewer.sel_y1 = my;
            viewer.sel_page = -1;
            viewer.sel_quads.clear();
            viewer.sel_text.clear();
          }
          break;
        }
        case LUI_EVENT_MOUSE_UP: {
          if (!viewer.selecting) break;
          viewer.selecting = false;
          int mx = (int)event.data.mouse_button.x;
          int my = (int)event.data.mouse_button.y;
          viewer.sel_x1 = mx;
          viewer.sel_y1 = my;
          // Tiny drag = click, not a selection.
          if (std::abs(viewer.sel_x1 - viewer.sel_x0) < ui_px(3) &&
              std::abs(viewer.sel_y1 - viewer.sel_y0) < ui_px(3)) {
            dirty = true;
            break;
          }
          // Finalize redaction mark.
          if (viewer.redact_mode && viewer.shape_place_page >= 0 &&
              !viewer.ink_drawing && !viewer.shape_placing) {
            double gx1, gy1;
            screen_to_page(viewer, viewer.sel_x1, viewer.sel_y1, &gx1, &gy1);
            Viewer::RedactionMark rm;
            rm.page = viewer.shape_place_page;
            rm.x1 = viewer.shape_place_x; rm.y1 = viewer.shape_place_y;
            rm.x2 = gx1; rm.y2 = gy1;
            viewer.redactions.push_back(rm);
            viewer.shape_place_page = -1;
            viewer.toast = "Redaction mark  ·  w to apply + save";
            dirty = true;
            break;
          }
          // Finalize ink stroke.
          if (viewer.current_ink) {
            viewer.undo_stack.push_back({Viewer::AnnoInk, viewer.ink_strokes.size() - 1});
            viewer.redo_stack.clear();
            viewer.current_ink = nullptr;
            viewer.toast = "Ink stroke  ·  ';' toggle  ·  'z' undo";
            dirty = true;
            break;
          }
          // Shape creation (when shape_placing was set and we tracked start point).
          if (viewer.shape_placing && viewer.shape_place_page >= 0) {
            double gx1, gy1;
            screen_to_page(viewer, viewer.sel_x1, viewer.sel_y1, &gx1, &gy1);
            Viewer::ShapeAnno sa;
            sa.page = viewer.shape_place_page;
            sa.kind = viewer.shape_kind;
            sa.x1 = viewer.shape_place_x; sa.y1 = viewer.shape_place_y;
            sa.x2 = gx1; sa.y2 = gy1;
            sa.r = viewer.anno_color_r; sa.g = viewer.anno_color_g; sa.b = viewer.anno_color_b;
            sa.fill_alpha = viewer.anno_fill_alpha;
            sa.line_width = viewer.anno_line_width;
            viewer.shapes.push_back(sa);
            viewer.undo_stack.push_back({Viewer::AnnoShape, viewer.shapes.size() - 1});
            viewer.redo_stack.clear();
            viewer.shape_place_page = -1;
            viewer.toast = "Shape added  ·  'z' undo  ·  'w' save copy";
            dirty = true;
            break;
          }
          if (viewer.debug_mode) {
            // Inspect the region: map to page space and find PDF objects there.
            double gx0, gy0, gx1, gy1;
            screen_to_page(viewer, viewer.sel_x0, viewer.sel_y0, &gx0, &gy0);
            screen_to_page(viewer, viewer.sel_x1, viewer.sel_y1, &gx1, &gy1);
            viewer.debug_hits =
                pdfview::inspect_region(viewer.doc, viewer.page, gx0, gy0, gx1, gy1);
            viewer.debug_page = viewer.page;
            viewer.debug_sel = -1;
            viewer.debug_dump.clear();
            viewer.right_panel = 3;
            viewer.info_scroll = 0;
            std::printf("pdfview: inspect region: %zu hit(s)\n",
                        viewer.debug_hits.size());
            dirty = true;
            break;
          }
          const nanopdf::TextPage* tp = viewer.doc.text_page(viewer.page);
          if (tp) {
            double gx0, gy0, gx1, gy1;
            screen_to_page(viewer, viewer.sel_x0, viewer.sel_y0, &gx0, &gy0);
            screen_to_page(viewer, viewer.sel_x1, viewer.sel_y1, &gx1, &gy1);
            nanopdf::TextSelectionResult sel =
                tp->select_text_in_rect(gx0, gy0, gx1, gy1);
            viewer.sel_text = sel.text;
            viewer.sel_page = viewer.page;
            viewer.sel_quads.clear();
            for (const auto& seg : sel.segments)
              viewer.sel_quads.push_back(seg.quad);
            if (!sel.text.empty()) {
              std::printf("pdfview: selected: %s\n", sel.text.c_str());
              viewer.toast = "Selected " +
                             std::to_string(utf8_char_count(sel.text)) +
                             " chars  ·  Ctrl+C to copy";
            }
          }
          dirty = true;
          break;
        }
        case LUI_EVENT_SCROLL: {
          // Route the wheel to whatever the cursor is over. Step sizes are in
          // physical px, so scale them with the UI to keep a consistent feel.
          if (right_w > 0 && viewer.mouse_x >= W - right_w) {
            viewer.info_scroll += (int)(event.data.scroll.delta_y * ui_px(60));
          } else if (content_x > 0 && viewer.mouse_x < content_x) {
            if (viewer.sidebar_mode == 0 && has_outline(viewer))
              viewer.sidebar_scroll += (int)(event.data.scroll.delta_y * ui_px(60));
            else if (viewer.sidebar_mode == 1)
              viewer.thumb_scroll += (int)(event.data.scroll.delta_y * ui_px(120));
            else
              viewer.sidebar_scroll += (int)(event.data.scroll.delta_y * ui_px(60));
          } else {
            viewer.scroll_y += (int)(event.data.scroll.delta_y * ui_px(80));
            viewer.scroll_x += (int)(event.data.scroll.delta_x * ui_px(80));
          }
          dirty = true;
          break;
        }
        default:
          break;
      }
    } while (running && lui_window_poll_event(win, &event));
  }

#if PDFVIEW_HAVE_MCP
  if (mcp) lui_mcp_destroy(mcp);
#endif
  if (viewer.font) lui_font_destroy(viewer.font);
#if PDFVIEW_HAVE_NFD
  NFD_Quit();
#endif
  lui_window_destroy(win);
  lui_shutdown();
  return 0;
}
