/* SPDX-License-Identifier: Apache-2.0
 * Standalone Emscripten adapter for the pure C11 nanopdf-c library.
 *
 * The exported names intentionally match the read/render subset used by the
 * existing demo so the C11 module can be exercised without a C++ bridge.
 */
#include <emscripten.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "internal/npdf-text-util.h"
#include "npdf.h"

static npdf_document* g_document;
#ifndef NPDF_NO_RENDER
static npdf_render_context* g_render_context;
#endif
static npdf_rag_session* g_rag_session;
static uint8_t* g_pdf_data;
static size_t g_pdf_size;
static char* g_text;
static uint8_t* g_rgba;
static size_t g_rgba_size;
static size_t g_rgba_capacity;
static uint32_t g_render_width;
static uint32_t g_render_height;
static char g_error[192];

/* Keep ordinary viewport renders hot, but never retain a large export-sized
 * framebuffer after JavaScript has painted it. */
#define NPDF_WASM_RENDER_CACHE_MAX_BYTES (8u * 1024u * 1024u)
#define NPDF_WASM_RENDER_MAX_PIXELS 100000000u
#define NPDF_WASM_RENDER_MAX_DIMENSION 65536u
static int g_cached_render_valid;
static int g_cached_page_index;
static int g_cached_request_width;
static int g_cached_request_height;
static float g_cached_dpi;
static size_t g_cached_rgba_size;
static uint32_t g_cached_render_width;
static uint32_t g_cached_render_height;

static void set_error(const char* message) {
  size_t length = message ? strlen(message) : 0;
  if (length >= sizeof(g_error)) length = sizeof(g_error) - 1;
  if (length) memcpy(g_error, message, length);
  g_error[length] = '\0';
}

static void clear_render(void) {
  free(g_rgba);
  g_rgba = NULL;
  g_rgba_size = 0;
  g_rgba_capacity = 0;
  g_render_width = 0;
  g_render_height = 0;
  g_cached_render_valid = 0;
  g_cached_rgba_size = 0;
  g_cached_render_width = 0;
  g_cached_render_height = 0;
}

static void release_render(void) {
  g_rgba_size = 0;
  g_render_width = 0;
  g_render_height = 0;
  if (g_rgba_capacity > NPDF_WASM_RENDER_CACHE_MAX_BYTES) clear_render();
}

static int render_request_is_cached(int page_index, int width, int height,
                                    float dpi) {
  return g_cached_render_valid && g_rgba && page_index == g_cached_page_index &&
         width == g_cached_request_width && height == g_cached_request_height &&
         dpi == g_cached_dpi;
}

static int ensure_render_capacity(size_t required) {
  uint8_t* replacement;
  if (required <= g_rgba_capacity) return 1;
  replacement = (uint8_t*)realloc(g_rgba, required);
  if (!replacement) return 0;
  g_rgba = replacement;
  g_rgba_capacity = required;
  return 1;
}

static void close_document(void) {
  npdf_rag_session_destroy(g_rag_session);
  g_rag_session = NULL;
#ifndef NPDF_NO_RENDER
  npdf_render_context_destroy(g_render_context);
  g_render_context = NULL;
#endif
  if (g_document) npdf_document_close(g_document);
  g_document = NULL;
  free(g_pdf_data);
  g_pdf_data = NULL;
  g_pdf_size = 0;
  free(g_text);
  g_text = NULL;
  clear_render();
}

static int page_box(uint32_t page_index, double* width, double* height,
                    npdf_value* page) {
  const npdf_value* box;
  const npdf_value* x0;
  const npdf_value* y0;
  const npdf_value* x1;
  const npdf_value* y1;
  if (!g_document || !width || !height || !page ||
      !npdf_document_get_page(g_document, page_index, page)) {
    return 0;
  }
  box = npdf_value_dict_get_const(page, "CropBox");
  if (!box) box = npdf_value_dict_get_const(page, "MediaBox");
  if (!box || box->kind != NPDF_VALUE_ARRAY ||
      npdf_value_array_length(box) < 4) {
    return 0;
  }
  x0 = npdf_value_array_get((npdf_value*)box, 0);
  y0 = npdf_value_array_get((npdf_value*)box, 1);
  x1 = npdf_value_array_get((npdf_value*)box, 2);
  y1 = npdf_value_array_get((npdf_value*)box, 3);
  if (!x0 || !y0 || !x1 || !y1 || x0->kind != NPDF_VALUE_NUMBER ||
      y0->kind != NPDF_VALUE_NUMBER || x1->kind != NPDF_VALUE_NUMBER ||
      y1->kind != NPDF_VALUE_NUMBER) {
    return 0;
  }
  *width = npdf_value_as_real(x1) - npdf_value_as_real(x0);
  *height = npdf_value_as_real(y1) - npdf_value_as_real(y0);
  double unit = npdf_dict_number(page, "UserUnit", 1);
  if (unit <= 0 || unit > 75000) unit = 1;
  *width *= unit;
  *height *= unit;
  int rotate = (int)fmod(npdf_dict_number(page, "Rotate", 0), 360);
  if (rotate == 90 || rotate == 270 || rotate == -90 || rotate == -270) {
    double swap = *width;
    *width = *height;
    *height = swap;
  }
  return *width > 0.0 && *height > 0.0;
}

EMSCRIPTEN_KEEPALIVE int nanopdf_init(void) {
  set_error("");
  return 1;
}

EMSCRIPTEN_KEEPALIVE void nanopdf_close_pdf(void) {
  close_document();
  set_error("");
}

EMSCRIPTEN_KEEPALIVE void nanopdf_shutdown(void) { nanopdf_close_pdf(); }

EMSCRIPTEN_KEEPALIVE int nanopdf_load_pdf(const uint8_t* data, size_t size) {
  close_document();
  if (!data || size == 0) {
    set_error("invalid input data");
    return 0;
  }
  g_pdf_data = (uint8_t*)malloc(size);
  if (!g_pdf_data) {
    set_error("out of memory copying PDF data");
    return 0;
  }
  memcpy(g_pdf_data, data, size);
  g_pdf_size = size;
  if (!npdf_document_open(g_pdf_data, g_pdf_size, &g_document)) {
    set_error("C11 PDF parser failed");
    close_document();
    return 0;
  }
  set_error("");
  return (int)npdf_document_page_count(g_document);
}

/* Zero-copy load for browser callers that allocated `data` with this module's
 * malloc. Ownership is consumed on every return path and released by the next
 * load or nanopdf_shutdown(). */
EMSCRIPTEN_KEEPALIVE int nanopdf_load_pdf_owned(uint8_t* data, size_t size) {
  close_document();
  if (!data || size == 0) {
    free(data);
    set_error("invalid input data");
    return 0;
  }
  g_pdf_data = data;
  g_pdf_size = size;
  if (!npdf_document_open(g_pdf_data, g_pdf_size, &g_document)) {
    set_error("C11 PDF parser failed");
    close_document();
    return 0;
  }
  set_error("");
  return (int)npdf_document_page_count(g_document);
}

EMSCRIPTEN_KEEPALIVE int nanopdf_get_page_count(void) {
  return g_document ? (int)npdf_document_page_count(g_document) : 0;
}

EMSCRIPTEN_KEEPALIVE double nanopdf_get_page_width(int page_index) {
  npdf_value page;
  double width = 0.0;
  double height = 0.0;
  npdf_value_init(&page);
  if (page_index >= 0) page_box((uint32_t)page_index, &width, &height, &page);
  npdf_value_destroy(&page);
  return width;
}

EMSCRIPTEN_KEEPALIVE double nanopdf_get_page_height(int page_index) {
  npdf_value page;
  double width = 0.0;
  double height = 0.0;
  npdf_value_init(&page);
  if (page_index >= 0) page_box((uint32_t)page_index, &width, &height, &page);
  npdf_value_destroy(&page);
  return height;
}

EMSCRIPTEN_KEEPALIVE const char* nanopdf_extract_text(int page_index) {
  size_t length = 0;
  free(g_text);
  g_text = NULL;
  if (!g_document || page_index < 0 ||
      !npdf_document_extract_page_text(g_document, (uint32_t)page_index,
                                       &g_text, &length)) {
    set_error("C11 text extraction failed");
    return "";
  }
  set_error("");
  return g_text ? g_text : "";
}

#ifndef NPDF_NO_RENDER
EMSCRIPTEN_KEEPALIVE int nanopdf_has_rendering(void) { return 1; }

EMSCRIPTEN_KEEPALIVE int nanopdf_render_page(int page_index, int width,
                                             int height, float dpi) {
  npdf_value page;
  uint32_t out_width = 0;
  uint32_t out_height = 0;
  double page_width = 0.0;
  double page_height = 0.0;
  double scale;
  double scaled_width;
  double scaled_height;
  size_t required_size;

  if (render_request_is_cached(page_index, width, height, dpi)) {
    g_rgba_size = g_cached_rgba_size;
    g_render_width = g_cached_render_width;
    g_render_height = g_cached_render_height;
    set_error("");
    return 1;
  }
  g_cached_render_valid = 0;
  g_rgba_size = 0;
  g_render_width = 0;
  g_render_height = 0;
  npdf_value_init(&page);
  if (page_index < 0 ||
      !page_box((uint32_t)page_index, &page_width, &page_height, &page)) {
    set_error("invalid page index or page box");
    npdf_value_destroy(&page);
    return 0;
  }
  if (width > 0) {
    scale = (double)width / page_width;
  } else if (dpi > 0.0f) {
    scale = (double)dpi / 72.0;
  } else {
    scale = 1.0;
  }
  if (height > 0) scale = fmin(scale, (double)height / page_height);
  scaled_width = ceil(page_width * scale);
  scaled_height = ceil(page_height * scale);
  if (!isfinite(scaled_width) || !isfinite(scaled_height) ||
      scaled_width <= 0.0 || scaled_height <= 0.0 ||
      scaled_width > (double)NPDF_WASM_RENDER_MAX_DIMENSION ||
      scaled_height > (double)NPDF_WASM_RENDER_MAX_DIMENSION ||
      (size_t)scaled_width > SIZE_MAX / (size_t)scaled_height ||
      (size_t)scaled_width * (size_t)scaled_height >
          NPDF_WASM_RENDER_MAX_PIXELS ||
      (size_t)scaled_width * (size_t)scaled_height > SIZE_MAX / 4u) {
    set_error("invalid C11 render dimensions");
    npdf_value_destroy(&page);
    return 0;
  }
  required_size = (size_t)scaled_width * (size_t)scaled_height * 4u;
  if (!ensure_render_capacity(required_size)) {
    set_error("out of memory allocating C11 render buffer");
    npdf_value_destroy(&page);
    return 0;
  }
  if (!g_render_context)
    g_render_context =
        npdf_render_context_create(g_document, 32u * 1024u * 1024u);
  if (!npdf_render_context_into(
          g_render_context, &page, scale, NPDF_PIXEL_FORMAT_RGBA, g_rgba,
          g_rgba_capacity, &g_rgba, &out_width, &out_height, &g_rgba_size)) {
    if (g_rgba_capacity > NPDF_WASM_RENDER_CACHE_MAX_BYTES) clear_render();
    set_error("C11 page rendering failed");
    npdf_value_destroy(&page);
    return 0;
  }
  npdf_value_destroy(&page);
  if (g_rgba_size != (size_t)out_width * out_height * 4) {
    clear_render();
    set_error("invalid C11 render buffer");
    return 0;
  }
  g_render_width = out_width;
  g_render_height = out_height;
  if (g_rgba_size <= NPDF_WASM_RENDER_CACHE_MAX_BYTES) {
    g_cached_render_valid = 1;
    g_cached_page_index = page_index;
    g_cached_request_width = width;
    g_cached_request_height = height;
    g_cached_dpi = dpi;
    g_cached_rgba_size = g_rgba_size;
    g_cached_render_width = out_width;
    g_cached_render_height = out_height;
  }
  set_error("");
  return 1;
}

EMSCRIPTEN_KEEPALIVE const uint8_t* nanopdf_get_render_buffer(void) {
  return g_rgba_size ? g_rgba : NULL;
}

EMSCRIPTEN_KEEPALIVE size_t nanopdf_get_render_buffer_size(void) {
  return g_rgba_size;
}

EMSCRIPTEN_KEEPALIVE void nanopdf_release_render_buffer(void) {
  release_render();
}

EMSCRIPTEN_KEEPALIVE size_t nanopdf_get_render_buffer_capacity(void) {
  return g_rgba_capacity;
}

EMSCRIPTEN_KEEPALIVE uint32_t nanopdf_get_render_width(void) {
  return g_render_width;
}

EMSCRIPTEN_KEEPALIVE uint32_t nanopdf_get_render_height(void) {
  return g_render_height;
}

#else
EMSCRIPTEN_KEEPALIVE int nanopdf_has_rendering(void) { return 0; }
#endif

EMSCRIPTEN_KEEPALIVE const char* nanopdf_get_last_error(void) {
  return g_error;
}

static const char* rag_result(char* text) {
  free(g_text);
  g_text = text;
  set_error(text ? "" : "C11 structured extraction failed");
  return g_text;
}
EMSCRIPTEN_KEEPALIVE const char* nanopdf_extract_metadata_json(void) {
  npdf_metadata* m = NULL;
  if (!g_document || !npdf_document_get_metadata(g_document, &m))
    return rag_result(NULL);
  char* s = npdf_metadata_to_json(m);
  npdf_metadata_destroy(m);
  return rag_result(s);
}
EMSCRIPTEN_KEEPALIVE const char* nanopdf_extract_page_json(int page) {
  npdf_page_layout* p = NULL;
  if (!g_document || page < 0 ||
      !npdf_document_extract_page_layout(g_document, (uint32_t)page, NULL, &p))
    return rag_result(NULL);
  char* s = npdf_page_layout_to_json(p);
  npdf_page_layout_destroy(p);
  return rag_result(s);
}
EMSCRIPTEN_KEEPALIVE const char* nanopdf_extract_page_markdown(int page) {
  npdf_page_layout* p = NULL;
  if (!g_document || page < 0 ||
      !npdf_document_extract_page_layout(g_document, (uint32_t)page, NULL, &p))
    return rag_result(NULL);
  char* s = npdf_page_layout_to_markdown(p);
  npdf_page_layout_destroy(p);
  return rag_result(s);
}
EMSCRIPTEN_KEEPALIVE int nanopdf_rag_begin(void) {
  npdf_rag_session_destroy(g_rag_session);
  g_rag_session = NULL;
  if (!g_document ||
      !npdf_rag_session_create(g_document, NULL, &g_rag_session)) {
    set_error("C11 RAG session failed");
    return 0;
  }
  set_error("");
  return 1;
}
EMSCRIPTEN_KEEPALIVE const char* nanopdf_rag_next_page_json(void) {
  npdf_page_layout* p = NULL;
  if (!g_rag_session) {
    set_error("no RAG session");
    return NULL;
  }
  int status = npdf_rag_next_page(g_rag_session, &p);
  if (status <= 0) {
    set_error(status < 0 ? "C11 RAG iteration failed" : "");
    return NULL;
  }
  char* s = npdf_page_layout_to_json(p);
  npdf_page_layout_destroy(p);
  return rag_result(s);
}
EMSCRIPTEN_KEEPALIVE const char* nanopdf_extract_chunks_json(int page,
                                                             int target,
                                                             int overlap) {
  npdf_page_layout* p = NULL;
  npdf_metadata* m = NULL;
  npdf_chunk* chunks = NULL;
  size_t count = 0;
  npdf_rag_options options;
  npdf_rag_options_init(&options);
  if (target <= 0 || overlap < 0 || overlap >= target) return rag_result(NULL);
  options.chunk_characters = (size_t)target;
  options.overlap_characters = (size_t)overlap;
  if (!g_document || page < 0 ||
      !npdf_document_extract_page_layout(g_document, (uint32_t)page, &options,
                                         &p) ||
      !npdf_document_get_metadata(g_document, &m) ||
      !npdf_page_make_chunks(p, m, &options, &chunks, &count)) {
    npdf_page_layout_destroy(p);
    npdf_metadata_destroy(m);
    return rag_result(NULL);
  }
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, "[");
  for (size_t i = 0; i < count; i++) {
    char* s = npdf_chunk_to_json(&chunks[i]);
    if (!s) {
      b.failed = 1;
      break;
    }
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_puts(&b, s);
    free(s);
  }
  npdf_buffer_puts(&b, "]");
  npdf_chunks_destroy(chunks, count);
  npdf_page_layout_destroy(p);
  npdf_metadata_destroy(m);
  return rag_result(npdf_buffer_take(&b));
}
