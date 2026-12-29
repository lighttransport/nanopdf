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

#include "internal/npdf-safec.h"
#include "internal/npdf-text-util.h"
#include "npdf.h"

typedef struct {
  npdf_document *_Nullable _Unchecked document;
#ifndef NPDF_NO_RENDER
  npdf_render_context *_Nullable _Unchecked render_context;
#endif
  npdf_rag_session *_Nullable _Unchecked rag_session;
  uint8_t *_Nullable _Unchecked pdf_data;
  char *_Nullable _Unchecked text;
  uint8_t *_Nullable _Unchecked rgba;
  const char *_Nullable _Unchecked error;
  size_t pdf_size;
  size_t rgba_size;
  size_t rgba_capacity;
  uint32_t render_width;
  uint32_t render_height;
  int cached_render_valid;
  int cached_page_index;
  int cached_request_width;
  int cached_request_height;
  float cached_dpi;
  size_t cached_rgba_size;
  uint32_t cached_render_width;
  uint32_t cached_render_height;
} wasm_state;
#if defined(__SAFE_C__)
#define NPDF_WASM_STATE _Thread_local wasm_state
#else
#define NPDF_WASM_STATE wasm_state
#endif
static NPDF_WASM_STATE g;

#define g_pdf_size g.pdf_size
#define g_rgba_size g.rgba_size
#define g_rgba_capacity g.rgba_capacity
#define g_render_width g.render_width
#define g_render_height g.render_height
#define g_cached_render_valid g.cached_render_valid
#define g_cached_page_index g.cached_page_index
#define g_cached_request_width g.cached_request_width
#define g_cached_request_height g.cached_request_height
#define g_cached_dpi g.cached_dpi
#define g_cached_rgba_size g.cached_rgba_size
#define g_cached_render_width g.cached_render_width
#define g_cached_render_height g.cached_render_height

/* Keep ordinary viewport renders hot, but never retain a large export-sized
 * framebuffer after JavaScript has painted it. */
#define NPDF_WASM_RENDER_CACHE_MAX_BYTES (8u * 1024u * 1024u)
#define NPDF_WASM_RENDER_MAX_PIXELS 100000000u
#define NPDF_WASM_RENDER_MAX_DIMENSION 65536u

/* State accessors: Safe-C forbids pointer-holding mutable globals, so the
 * adapter keeps raw handles in a thread-local numeric record and crosses the
 * checked boundary through one audited helper per resource. */
__unsafe static npdf_document *_Nullable _Static state_document_op(
    int op, npdf_document *_Nullable _Owned doc) {
  if (op == 0) return __unsafe_forge_single(npdf_document *, g.document);
  if (op == 1) {
    g.document = __unsafe_forge_single(npdf_document *, doc);
    return NULL;
  }
  if (g.document) {
    npdf_document_close(g.document);
    g.document = NULL;
  }
  return NULL;
}
static npdf_document *_Nullable _Static state_document(void) {
  return state_document_op(0, NULL);
}
static void state_set_document(npdf_document *_Nullable _Owned doc) {
  (void)state_document_op(1, _Take(doc));
}
static void state_close_document(void) {
  (void)state_document_op(2, NULL);
}
#ifndef NPDF_NO_RENDER
__unsafe static npdf_render_context *_Nullable _Static state_render_op(
    int op, npdf_render_context *_Nullable _Owned ctx) {
  if (op == 0) return __unsafe_forge_single(npdf_render_context *, g.render_context);
  if (op == 1) {
    g.render_context = __unsafe_forge_single(npdf_render_context *, ctx);
    return NULL;
  }
  if (g.render_context) {
    npdf_render_context_destroy(g.render_context);
    g.render_context = NULL;
  }
  return NULL;
}
static npdf_render_context *_Nullable _Static state_render(void) {
  return state_render_op(0, NULL);
}
static void state_set_render(npdf_render_context *_Nullable _Owned ctx) {
  (void)state_render_op(1, _Take(ctx));
}
static void state_close_render(void) {
  (void)state_render_op(2, NULL);
}
#endif
__unsafe static npdf_rag_session *_Nullable _Static state_rag_op(
    int op, npdf_rag_session *_Nullable _Owned sess) {
  if (op == 0) return __unsafe_forge_single(npdf_rag_session *, g.rag_session);
  if (op == 1) {
    g.rag_session = __unsafe_forge_single(npdf_rag_session *, sess);
    return NULL;
  }
  if (g.rag_session) {
    npdf_rag_session_destroy(g.rag_session);
    g.rag_session = NULL;
  }
  return NULL;
}
static npdf_rag_session *_Nullable _Static state_rag(void) {
  return state_rag_op(0, NULL);
}
static void state_set_rag(npdf_rag_session *_Nullable _Owned sess) {
  (void)state_rag_op(1, _Take(sess));
}
static void state_close_rag(void) {
  (void)state_rag_op(2, NULL);
}
__unsafe static const uint8_t *_Nullable _Static state_pdf_op(
    int op, const void *_Nullable data, uint8_t *_Nullable _Owned p, size_t size) {
  if (op == 0) return __unsafe_forge_single(const uint8_t *, g.pdf_data);
  if (op == 1) {
    if (g.pdf_data) free(g.pdf_data);
    g.pdf_data = NULL;
    g.pdf_size = 0;
    if (!data || size == 0) return NULL;
    g.pdf_data = (uint8_t *)malloc(size);
    if (!g.pdf_data) return NULL;
    uint8_t *__bidi_indexable dst = NPDF_VIEW(uint8_t *, g.pdf_data, size);
    const uint8_t *__bidi_indexable src =
        NPDF_VIEW(const uint8_t *, data, size);
    for (size_t i = 0; i < size; i++) dst[i] = src[i];
    g.pdf_size = size;
    return __unsafe_forge_single(const uint8_t *, g.pdf_data);
  }
  if (op == 2) {
    if (!p || size == 0) {
      if (p) free(p);
      return NULL;
    }
    if (g.pdf_data) free(g.pdf_data);
    g.pdf_data = __unsafe_forge_single(uint8_t *, p);
    g.pdf_size = size;
    return __unsafe_forge_single(const uint8_t *, g.pdf_data);
  }
  if (g.pdf_data) free(g.pdf_data);
  g.pdf_data = NULL;
  g.pdf_size = 0;
  return NULL;
}
static const uint8_t *_Nullable _Static state_pdf(void) {
  return state_pdf_op(0, NULL, NULL, 0);
}
static int state_copy_pdf(const void *__sized_by(size) data, size_t size) {
  return state_pdf_op(1, data, NULL, size) != NULL;
}
static int state_adopt_pdf(uint8_t *_Nullable _Owned data, size_t size) {
  return state_pdf_op(2, NULL, _Take(data), size) != NULL;
}
static void state_free_pdf(void) {
  (void)state_pdf_op(3, NULL, NULL, 0);
}
__unsafe static const char *_Nullable _Static __null_terminated state_text_op(
    int op, char *_Nullable _Owned __null_terminated text) {
  if (op == 0) {
    if (!g.text) return NULL;
    return __unsafe_forge_null_terminated(const char *, g.text);
  }
  if (g.text) free(g.text);
  g.text = NULL;
  if (op == 1 && text) {
    g.text = __unsafe_forge_single(char *, text);
    return __unsafe_forge_null_terminated(const char *, g.text);
  }
  if (text) free(text);
  return NULL;
}
static const char *_Nullable _Static __null_terminated
state_adopt_text(char *_Nullable _Owned __null_terminated text) {
  return state_text_op(1, _Take(text));
}
static void state_clear_text(void) {
  (void)state_text_op(2, NULL);
}
__unsafe static uint8_t *_Nullable _Static state_rgba_op(int op, size_t required) {
  if (op == 0) return __unsafe_forge_single(uint8_t *, g.rgba);
  if (op == 2) {
    if (g.rgba) free(g.rgba);
    g.rgba = NULL;
    g.rgba_capacity = 0;
    return NULL;
  }
  if (required <= g.rgba_capacity)
    return __unsafe_forge_single(uint8_t *, g.rgba);
  uint8_t *p = (uint8_t *)realloc(g.rgba, required);
  if (!p) return NULL;
  g.rgba = p;
  g.rgba_capacity = required;
  return __unsafe_forge_single(uint8_t *, g.rgba);
}
static uint8_t *_Nullable _Static state_rgba(void) {
  return state_rgba_op(0, 0);
}
static int state_ensure_rgba(size_t required) {
  if (required == 0) return 1;
  return state_rgba_op(1, required) != NULL;
}
static void state_clear_rgba(void) {
  (void)state_rgba_op(2, 0);
}
__unsafe static const char *_Nullable _Static __null_terminated state_error_op(
    int op, const char *_Nullable __null_terminated message, size_t length) {
  if (op == 0) {
    if (!g.error) return NULL;
    return __unsafe_forge_null_terminated(const char *, g.error);
  }
  if (!g.error) g.error = (const char *)malloc(192);
  if (!g.error) return NULL;
  char *__bidi_indexable buf = NPDF_VIEW(char *, g.error, 192);
  if (message) {
    const char *__bidi_indexable msg =
        NPDF_VIEW(const char *, message, length ? length : 1);
    for (size_t i = 0; i < length; i++) buf[i] = msg[i];
  }
  buf[length] = '\0';
  return NULL;
}
static void state_store_error(
    const char *_Nullable __null_terminated message, size_t length) {
  (void)state_error_op(1, message, length);
}
static const char *_Nullable _Static __null_terminated
state_error(void) {
  return state_error_op(0, NULL, 0);
}

__unsafe static char *_Nullable _Owned __null_terminated
owned_as_terminated(char *_Nullable _Owned p) {
  if (!p) return NULL;
  return __unsafe_forge_null_terminated(char *, p);
}
static void set_error(const char* _Nullable message) {
  size_t length = message ? strlen(message) : 0;
  if (length >= 192) length = 191;
  state_store_error(message, length);
}

static void clear_render(void) {
  state_clear_rgba();
  g_rgba_size = 0;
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
  return g_cached_render_valid && state_rgba() != NULL &&
         page_index == g_cached_page_index &&
         width == g_cached_request_width && height == g_cached_request_height &&
         dpi == g_cached_dpi;
}

static int ensure_render_capacity(size_t required) {
  return state_ensure_rgba(required);
}

static void close_document(void) {
  state_close_rag();
#ifndef NPDF_NO_RENDER
  state_close_render();
#endif
  state_close_document();
  state_free_pdf();
  state_clear_text();
  clear_render();
}

static int page_box(uint32_t page_index, double* width, double* height,
                    npdf_value* page) {
  const npdf_value* box;
  const npdf_value* x0;
  const npdf_value* y0;
  const npdf_value* x1;
  const npdf_value* y1;
  npdf_document *doc = state_document();
  if (!doc || !width || !height || !page ||
      !npdf_document_get_page(doc, page_index, page)) {
    return 0;
  }
  box = npdf_value_dict_get_const(page, "CropBox");
  if (!box) box = npdf_value_dict_get_const(page, "MediaBox");
  if (!box || box->kind != NPDF_VALUE_ARRAY ||
      npdf_value_array_length(box) < 4) {
    return 0;
  }
  x0 = npdf_value_array_get_const(box, 0);
  y0 = npdf_value_array_get_const(box, 1);
  x1 = npdf_value_array_get_const(box, 2);
  y1 = npdf_value_array_get_const(box, 3);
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

EMSCRIPTEN_KEEPALIVE int nanopdf_load_pdf(const uint8_t* __counted_by(size) data, size_t size) {
  close_document();
  if (!data || size == 0) {
    set_error("invalid input data");
    return 0;
  }
  if (!state_copy_pdf(data, size)) {
    set_error("out of memory copying PDF data");
    return 0;
  }
  {
    npdf_document_out _doc_out = {0};
    const uint8_t *pdf = state_pdf();
    if (!pdf) {
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    const uint8_t *__bidi_indexable pdf_v =
        npdf_bytes_view(pdf, g_pdf_size);
    if (!npdf_document_open(pdf_v, g_pdf_size, &_doc_out)) {
      npdf_document *_Owned _Nullable stale = _Take(_doc_out.doc);
      if (stale) npdf_document_close(stale);
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    npdf_document *_Owned _Nullable doc = _Take(_doc_out.doc);
    if (!doc) {
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    int pages = (int)npdf_document_page_count(doc);
    state_set_document(_Take(doc));
    set_error("");
    return pages;
  }
}

/* Zero-copy load for browser callers that allocated `data` with this module's
 * malloc. Ownership is consumed on every return path and released by the next
 * load or nanopdf_shutdown(). */
EMSCRIPTEN_KEEPALIVE int nanopdf_load_pdf_owned(uint8_t* _Nullable _Owned data, size_t size) {
  close_document();
  if (!state_adopt_pdf(_Take(data), size)) {
    set_error("invalid input data");
    return 0;
  }
  {
    npdf_document_out _doc_out = {0};
    const uint8_t *pdf = state_pdf();
    if (!pdf) {
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    const uint8_t *__bidi_indexable pdf_v =
        npdf_bytes_view(pdf, g_pdf_size);
    if (!npdf_document_open(pdf_v, g_pdf_size, &_doc_out)) {
      npdf_document *_Owned _Nullable stale = _Take(_doc_out.doc);
      if (stale) npdf_document_close(stale);
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    npdf_document *_Owned _Nullable doc = _Take(_doc_out.doc);
    if (!doc) {
      set_error("C11 PDF parser failed");
      close_document();
      return 0;
    }
    int pages = (int)npdf_document_page_count(doc);
    state_set_document(_Take(doc));
    set_error("");
    return pages;
  }
}

/* 1 if the loaded file needs a password: ask for one, then call
 * nanopdf_unlock(). */
EMSCRIPTEN_KEEPALIVE int nanopdf_needs_password(void) {
  npdf_document *doc = state_document();
  return doc && npdf_document_is_encrypted(doc);
}

/* Open the loaded file again with a password (UTF-8). Returns the number of
 * pages, 0 if the password is wrong; the file stays loaded then. */
EMSCRIPTEN_KEEPALIVE int nanopdf_unlock(const char *__null_terminated password) {
  const uint8_t *pdf = state_pdf();
  if (!pdf || !password) {
    set_error("no document loaded");
    return 0;
  }
  npdf_document_out opened = {0};
  npdf_document_open_password(npdf_bytes_view(pdf, g_pdf_size), g_pdf_size, password, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) {
    set_error("C11 PDF parser failed");
    return 0;
  }
  if (npdf_document_is_encrypted(doc)) {
    npdf_document_close(doc);
    set_error("wrong password");
    return 0;
  }
  int pages = (int)npdf_document_page_count(doc);
  state_close_rag();
#ifndef NPDF_NO_RENDER
  state_close_render();
#endif
  state_close_document();
  state_set_document(_Take(doc));
  set_error("");
  return pages;
}

#ifndef NPDF_NO_RENDER
/* Register a substitute font for the loaded document, before rendering it:
 * there are no font files here. `face` is an npdf_fallback_face. */
EMSCRIPTEN_KEEPALIVE int nanopdf_set_fallback_font(
    int face, const uint8_t* __counted_by(size) data, size_t size) {
  npdf_document *doc = state_document();
  return doc ? npdf_fallback_font_set(doc, face, data, size) : 0;
}
#endif

EMSCRIPTEN_KEEPALIVE int nanopdf_get_page_count(void) {
  npdf_document *doc = state_document();
  return doc ? (int)npdf_document_page_count(doc) : 0;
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

EMSCRIPTEN_KEEPALIVE const char *_Static __null_terminated
nanopdf_extract_text(int page_index) {
  size_t length = 0;
  state_clear_text();
  char* __single _Owned _Nullable tmp = NULL;
  npdf_document *doc = state_document();
  if (!doc || page_index < 0) {
    set_error("C11 text extraction failed");
    return "";
  }
  int ok = npdf_document_extract_page_text(doc, (uint32_t)page_index,
                                           &tmp, &length);
  if (!ok) {
    if (tmp) free(_Take(tmp));
    set_error("C11 text extraction failed");
    return "";
  }
  if (!tmp) {
    set_error("C11 text extraction failed");
    return "";
  }
  const char *out =
      state_adopt_text(owned_as_terminated(_Take(tmp)));
  set_error("");
  return out ? out : "";
}

/* Layers: titles and switches, in the order to list them in. */
EMSCRIPTEN_KEEPALIVE int nanopdf_get_layer_count(void) {
  npdf_document *doc = state_document();
  return doc ? (int)npdf_document_layer_count(doc) : 0;
}

EMSCRIPTEN_KEEPALIVE const char *_Static __null_terminated nanopdf_get_layer_name(int index) {
  state_clear_text();
  npdf_document *doc = state_document();
  if (!doc || index < 0) return "";
  char *_Owned _Nullable __null_terminated name = npdf_document_layer_name(doc, (uint32_t)index);
  if (!name) return "";
  const char *out = state_adopt_text(_Take(name));
  return out ? out : "";
}

/* -1 if there is none, else its depth * 16, plus 1: visible, 2: a heading,
 * 4: locked, 8: not meant to be listed. */
EMSCRIPTEN_KEEPALIVE int nanopdf_get_layer_state(int index) {
  npdf_document *doc = state_document();
  npdf_layer_info info;
  if (!doc || index < 0 || !npdf_document_layer_info(doc, (uint32_t)index, &info)) return -1;
  return info.depth * 16 + (info.visible ? 1 : 0) + (info.heading ? 2 : 0) +
         (info.locked ? 4 : 0) + (info.listed ? 0 : 8);
}

EMSCRIPTEN_KEEPALIVE int nanopdf_set_layer_visible(int index, int visible) {
  npdf_document *doc = state_document();
  return doc && index >= 0 && npdf_document_set_layer_visible(doc, (uint32_t)index, visible);
}

/* 1: markup, 2: form fields, 3: both, 0: show them again. */
EMSCRIPTEN_KEEPALIVE void nanopdf_hide_annotations(int kinds) {
  npdf_document *doc = state_document();
  if (doc) npdf_document_hide_annotations(doc, (unsigned)kinds);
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
  npdf_document *rpage_doc = state_document();
  if (!rpage_doc) {
    set_error("no PDF loaded");
    npdf_value_destroy(&page);
    return 0;
  }
  npdf_render_context *rctx = state_render();
  if (!rctx) {
    npdf_render_context *_Owned _Nullable created =
        npdf_render_context_create(rpage_doc, 32u * 1024u * 1024u);
    if (!created) {
      set_error("C11 render context failed");
      npdf_value_destroy(&page);
      return 0;
    }
    state_set_render(_Take(created));
    rctx = state_render();
  }
  if (!rctx) {
    set_error("C11 render context failed");
    npdf_value_destroy(&page);
    return 0;
  }
  uint8_t *storage = state_rgba();
  if (!storage) {
    set_error("C11 render buffer missing");
    npdf_value_destroy(&page);
    return 0;
  }
  uint8_t *__single _Nullable _Unchecked render_out = storage;
  if (!npdf_render_context_into(
          rctx, &page, scale, NPDF_PIXEL_FORMAT_RGBA, storage,
          g_rgba_capacity, &render_out, &out_width, &out_height, &g_rgba_size)) {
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

EMSCRIPTEN_KEEPALIVE const uint8_t* _Nullable _Static
nanopdf_get_render_buffer(void) {
  return g_rgba_size ? state_rgba() : NULL;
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

EMSCRIPTEN_KEEPALIVE const char* _Nullable _Static __null_terminated
nanopdf_get_last_error(void) {
  return state_error();
}

static const char* _Nullable _Static __null_terminated rag_result(
    char* _Nullable _Owned __null_terminated text) {
  int ok = text != NULL;
  const char *out = state_adopt_text(text);
  set_error(ok ? "" : "C11 structured extraction failed");
  return out;
}
EMSCRIPTEN_KEEPALIVE const char* _Nullable __null_terminated
nanopdf_extract_metadata_json(void) {
  npdf_metadata* __single _Owned _Nullable m = NULL;
  npdf_document *doc = state_document();
  if (!doc) return rag_result(NULL);
  int ok = npdf_document_get_metadata(doc, &m);
  if (m) {
    if (!ok) {
      npdf_metadata_destroy(m);
      return rag_result(NULL);
    }
    char* s = npdf_metadata_to_json(m);
    npdf_metadata_destroy(m);
    m = NULL;
    return rag_result(s);
  }
  return rag_result(NULL);
}
EMSCRIPTEN_KEEPALIVE const char* _Nullable __null_terminated
nanopdf_extract_page_json(int page) {
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  npdf_document *doc = state_document();
  if (!doc || page < 0) return rag_result(NULL);
  int ok = npdf_document_extract_page_layout(doc, (uint32_t)page, NULL, &p);
  if (p) {
    if (!ok) {
      npdf_page_layout_destroy(p);
      return rag_result(NULL);
    }
    char* s = npdf_page_layout_to_json(p);
    npdf_page_layout_destroy(p);
    p = NULL;
    return rag_result(s);
  }
  return rag_result(NULL);
}
EMSCRIPTEN_KEEPALIVE const char* _Nullable __null_terminated
nanopdf_extract_page_markdown(int page) {
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  npdf_document *doc = state_document();
  if (!doc || page < 0) return rag_result(NULL);
  int ok = npdf_document_extract_page_layout(doc, (uint32_t)page, NULL, &p);
  if (p) {
    if (!ok) {
      npdf_page_layout_destroy(p);
      return rag_result(NULL);
    }
    char* s = npdf_page_layout_to_markdown(p);
    npdf_page_layout_destroy(p);
    p = NULL;
    return rag_result(s);
  }
  return rag_result(NULL);
}
EMSCRIPTEN_KEEPALIVE int nanopdf_rag_begin(void) {
  state_close_rag();
  npdf_document *doc = state_document();
  npdf_rag_session* __single _Owned _Nullable session = NULL;
  if (!doc) {
    set_error("C11 RAG session failed");
    return 0;
  }
  int ok = npdf_rag_session_create(doc, NULL, &session);
  if (session) {
    if (!ok) {
      npdf_rag_session_destroy(session);
      set_error("C11 RAG session failed");
      return 0;
    }
    state_set_rag(session);
    session = NULL;
    set_error("");
    return 1;
  }
  set_error("C11 RAG session failed");
  return 0;
}
EMSCRIPTEN_KEEPALIVE const char* _Nullable __null_terminated
nanopdf_rag_next_page_json(void) {
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  npdf_rag_session *session = state_rag();
  if (!session) {
    set_error("no RAG session");
    return NULL;
  }
  npdf_document *doc = state_document();
  if (!doc) {
    set_error("no document");
    return NULL;
  }
  int status = npdf_rag_next_page_for_document(session, doc, &p);
  if (status <= 0) {
    if (p) npdf_page_layout_destroy(p);
    set_error(status < 0 ? "C11 RAG iteration failed" : "");
    return NULL;
  }
  if (!p) return rag_result(NULL);
  char* s = npdf_page_layout_to_json(p);
  npdf_page_layout_destroy(p);
  return rag_result(s);
}
EMSCRIPTEN_KEEPALIVE const char* _Nullable __null_terminated
nanopdf_extract_chunks_json(int page, int target, int overlap) {
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  npdf_metadata* __single _Owned _Nullable m = NULL;
  npdf_chunks *__single _Owned _Nullable chunks = NULL;
  npdf_rag_options options;
  npdf_rag_options_init(&options);
  if (target <= 0 || overlap < 0 || overlap >= target) return rag_result(NULL);
  options.chunk_characters = (size_t)target;
  options.overlap_characters = (size_t)overlap;
  npdf_document *doc = state_document();
  if (!doc || page < 0) return rag_result(NULL);
  int eok = npdf_document_extract_page_layout(doc, (uint32_t)page, &options, &p);
  if (p) {
    if (!eok) {
      npdf_page_layout_destroy(p);
      return rag_result(NULL);
    }
    int mok = npdf_document_get_metadata(doc, &m);
    if (m) {
      if (!mok) {
        npdf_metadata_destroy(m);
        npdf_page_layout_destroy(p);
        return rag_result(NULL);
      }
      int cok = npdf_page_make_chunk_list(p, m, &options, &chunks);
      if (chunks && cok) {
        npdf_buffer b = {0};
        npdf_buffer_puts(&b, "[");
        size_t count = chunks->count;
        for (size_t i = 0; i < count; i++) {
          const npdf_chunk *_Nullable ch = chunks->items ? chunks->items[i] : NULL;
          char* _Nullable _Owned __null_terminated s = NULL;
          if (ch) s = npdf_chunk_to_json(ch);
          if (!s) {
            b.failed = 1;
            break;
          }
          if (i) npdf_buffer_puts(&b, ",");
          npdf_buffer_puts(&b, s);
          free(s);
        }
        npdf_buffer_puts(&b, "]");
        npdf_chunk_list_destroy(chunks);
        chunks = NULL;
        npdf_page_layout_destroy(p);
        p = NULL;
        npdf_metadata_destroy(m);
        m = NULL;
        return rag_result(npdf_buffer_take(&b));
      }
      if (chunks) npdf_chunk_list_destroy(chunks);
      npdf_metadata_destroy(m);
      npdf_page_layout_destroy(p);
      return rag_result(NULL);
    }
    npdf_page_layout_destroy(p);
    return rag_result(NULL);
  }
  return rag_result(NULL);
}
