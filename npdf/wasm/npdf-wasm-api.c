/* SPDX-License-Identifier: Apache-2.0
 * Standalone Emscripten adapter for the pure C11 nanopdf-c library.
 *
 * The exported names intentionally match the read/render subset used by the
 * existing demo so the C11 module can be exercised without a C++ bridge.
 */
#include "npdf.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <emscripten.h>

static npdf_document *g_document;
static uint8_t *g_pdf_data;
static size_t g_pdf_size;
static char *g_text;
static uint8_t *g_rgba;
static size_t g_rgba_size;
static uint32_t g_render_width;
static uint32_t g_render_height;
static char g_error[192];

static void set_error(const char *message) {
  size_t length = message ? strlen(message) : 0;
  if (length >= sizeof(g_error)) length = sizeof(g_error) - 1;
  if (length) memcpy(g_error, message, length);
  g_error[length] = '\0';
}

static void clear_render(void) {
  free(g_rgba);
  g_rgba = NULL;
  g_rgba_size = 0;
  g_render_width = 0;
  g_render_height = 0;
}

static void close_document(void) {
  if (g_document) npdf_document_close(g_document);
  g_document = NULL;
  free(g_pdf_data);
  g_pdf_data = NULL;
  g_pdf_size = 0;
  free(g_text);
  g_text = NULL;
  clear_render();
}

static int page_box(uint32_t page_index, double *width, double *height,
                    npdf_value *page) {
  const npdf_value *box;
  const npdf_value *x0;
  const npdf_value *y0;
  const npdf_value *x1;
  const npdf_value *y1;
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
  x0 = npdf_value_array_get((npdf_value *)box, 0);
  y0 = npdf_value_array_get((npdf_value *)box, 1);
  x1 = npdf_value_array_get((npdf_value *)box, 2);
  y1 = npdf_value_array_get((npdf_value *)box, 3);
  if (!x0 || !y0 || !x1 || !y1 ||
      x0->kind != NPDF_VALUE_NUMBER || y0->kind != NPDF_VALUE_NUMBER ||
      x1->kind != NPDF_VALUE_NUMBER || y1->kind != NPDF_VALUE_NUMBER) {
    return 0;
  }
  *width = npdf_value_as_real(x1) - npdf_value_as_real(x0);
  *height = npdf_value_as_real(y1) - npdf_value_as_real(y0);
  return *width > 0.0 && *height > 0.0;
}

EMSCRIPTEN_KEEPALIVE int nanopdf_init(void) {
  set_error("");
  return 1;
}

EMSCRIPTEN_KEEPALIVE void nanopdf_shutdown(void) {
  close_document();
  set_error("");
}

EMSCRIPTEN_KEEPALIVE int nanopdf_load_pdf(const uint8_t *data, size_t size) {
  close_document();
  if (!data || size == 0) {
    set_error("invalid input data");
    return 0;
  }
  g_pdf_data = (uint8_t *)malloc(size);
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

EMSCRIPTEN_KEEPALIVE const char *nanopdf_extract_text(int page_index) {
  size_t length = 0;
  free(g_text);
  g_text = NULL;
  if (!g_document || page_index < 0 ||
      !npdf_document_extract_page_text(
          g_document, (uint32_t)page_index, &g_text, &length)) {
    set_error("C11 text extraction failed");
    return "";
  }
  set_error("");
  return g_text ? g_text : "";
}

EMSCRIPTEN_KEEPALIVE int nanopdf_has_rendering(void) { return 1; }

EMSCRIPTEN_KEEPALIVE int nanopdf_render_page(int page_index, int width,
                                             int height, float dpi) {
  npdf_value page;
  uint8_t *rgb = NULL;
  size_t rgb_size = 0;
  uint32_t out_width = 0;
  uint32_t out_height = 0;
  double page_width = 0.0;
  double page_height = 0.0;
  double scale;
  size_t pixels;
  size_t i;
  (void)height;
  clear_render();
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
  if (!npdf_page_render(g_document, &page, scale, &rgb, &out_width,
                        &out_height, &rgb_size)) {
    set_error("C11 page rendering failed");
    npdf_value_destroy(&page);
    return 0;
  }
  npdf_value_destroy(&page);
  pixels = (size_t)out_width * out_height;
  if (rgb_size != pixels * 3 || pixels > (SIZE_MAX / 4)) {
    free(rgb);
    set_error("invalid C11 render buffer");
    return 0;
  }
  g_rgba = (uint8_t *)malloc(pixels * 4);
  if (!g_rgba) {
    free(rgb);
    set_error("out of memory converting render buffer");
    return 0;
  }
  for (i = 0; i < pixels; ++i) {
    g_rgba[i * 4] = rgb[i * 3];
    g_rgba[i * 4 + 1] = rgb[i * 3 + 1];
    g_rgba[i * 4 + 2] = rgb[i * 3 + 2];
    g_rgba[i * 4 + 3] = 255;
  }
  free(rgb);
  g_rgba_size = pixels * 4;
  g_render_width = out_width;
  g_render_height = out_height;
  set_error("");
  return 1;
}

EMSCRIPTEN_KEEPALIVE const uint8_t *nanopdf_get_render_buffer(void) {
  return g_rgba;
}

EMSCRIPTEN_KEEPALIVE size_t nanopdf_get_render_buffer_size(void) {
  return g_rgba_size;
}

EMSCRIPTEN_KEEPALIVE void nanopdf_release_render_buffer(void) {
  clear_render();
}

EMSCRIPTEN_KEEPALIVE uint32_t nanopdf_get_render_width(void) {
  return g_render_width;
}

EMSCRIPTEN_KEEPALIVE uint32_t nanopdf_get_render_height(void) {
  return g_render_height;
}

EMSCRIPTEN_KEEPALIVE const char *nanopdf_get_last_error(void) {
  return g_error;
}
