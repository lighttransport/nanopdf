/* SPDX-License-Identifier: Apache-2.0
 * npdf-writer — Pure C11 minimal PDF writer
 */
#include "npdf-writer.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_truetype.h"

typedef struct {
  double width, height;
  uint8_t *content;
  size_t content_len;
} npdf_writer_page;

struct npdf_writer {
  uint8_t *data;
  size_t size;
  size_t cap;
  npdf_writer_page *pages;
  size_t page_count;
  size_t page_cap;
  char **font_names;
  uint8_t **font_data;
  size_t *font_sizes;
  size_t font_count;
  size_t font_cap;
  char *title;
  char *author;
};

npdf_writer *npdf_writer_create(void) {
  return (npdf_writer *)calloc(1, sizeof(npdf_writer));
}

void npdf_writer_destroy(npdf_writer *w) {
  if (!w) return;
  free(w->data);
  for (size_t i = 0; i < w->page_count; ++i) {
    free(w->pages[i].content);
  }
  free(w->pages);
  for (size_t i = 0; i < w->font_count; ++i) {
    free(w->font_names[i]);
    free(w->font_data[i]);
  }
  free(w->font_names);
  free(w->font_data);
  free(w->font_sizes);
  free(w->title);
  free(w->author);
  free(w);
}

static int w_reserve(npdf_writer *w, size_t extra) {
  if (w->size + extra <= w->cap) return 1;
  size_t nc = w->cap ? w->cap * 2 : 4096;
  while (nc < w->size + extra) nc *= 2;
  uint8_t *tmp = (uint8_t *)realloc(w->data, nc);
  if (!tmp) return 0;
  w->data = tmp;
  w->cap = nc;
  return 1;
}

static int w_bytes(npdf_writer *w, const void *data, size_t len) {
  if (!w_reserve(w, len)) return 0;
  memcpy(w->data + w->size, data, len);
  w->size += len;
  return 1;
}

static int w_printf(npdf_writer *w, const char *fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return 0;
  if ((size_t)n >= sizeof(buf)) return 0;
  return w_bytes(w, buf, (size_t)n);
}

int npdf_writer_add_page(npdf_writer *w, double width, double height,
                         const uint8_t *content, size_t content_len) {
  if (!w) return 0;
  if (w->page_count >= w->page_cap) {
    size_t nc = w->page_cap ? w->page_cap * 2 : 4;
    npdf_writer_page *tmp =
        (npdf_writer_page *)realloc(w->pages, nc * sizeof(npdf_writer_page));
    if (!tmp) return 0;
    w->pages = tmp;
    w->page_cap = nc;
  }
  npdf_writer_page *p = &w->pages[w->page_count++];
  memset(p, 0, sizeof(*p));
  p->width = width;
  p->height = height;
  if (content_len > 0) {
    p->content = (uint8_t *)malloc(content_len);
    if (!p->content) return 0;
    memcpy(p->content, content, content_len);
    p->content_len = content_len;
  }
  return 1;
}

static char *w_dup(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s);
  char *d = (char *)malloc(n + 1);
  if (!d) return NULL;
  memcpy(d, s, n + 1);
  return d;
}

int npdf_writer_add_font(npdf_writer *w, const char *name,
                         const uint8_t *font_data, size_t font_size) {
  if (!w || !name || !font_data || font_size == 0) return 0;
  if (w->font_count >= w->font_cap) {
    size_t nc = w->font_cap ? w->font_cap * 2 : 2;
    char **nn = (char **)realloc(w->font_names, nc * sizeof(char *));
    uint8_t **nd = (uint8_t **)realloc(w->font_data, nc * sizeof(uint8_t *));
    size_t *ns = (size_t *)realloc(w->font_sizes, nc * sizeof(size_t));
    if (!nn || !nd || !ns) {
      free(nn); free(nd); free(ns);
      return 0;
    }
    w->font_names = nn;
    w->font_data = nd;
    w->font_sizes = ns;
    w->font_cap = nc;
  }
  char *copy_name = (char *)malloc(strlen(name) + 1);
  uint8_t *copy_data = (uint8_t *)malloc(font_size);
  if (!copy_name || !copy_data) {
    free(copy_name);
    free(copy_data);
    return 0;
  }
  strcpy(copy_name, name);
  memcpy(copy_data, font_data, font_size);
  size_t idx = w->font_count++;
  w->font_names[idx] = copy_name;
  w->font_data[idx] = copy_data;
  w->font_sizes[idx] = font_size;
  return (int)(idx + 1);
}

void npdf_writer_set_title(npdf_writer *w, const char *title) {
  if (!w) return;
  free(w->title);
  w->title = w_dup(title);
}

void npdf_writer_set_author(npdf_writer *w, const char *author) {
  if (!w) return;
  free(w->author);
  w->author = w_dup(author);
}

/* Escape a string for a PDF literal string. */
static void w_pdf_string(npdf_writer *w, const char *s) {
  if (!s) {
    w_bytes(w, "()", 2);
    return;
  }
  w_bytes(w, "(", 1);
  for (const char *p = s; *p; ++p) {
    char c = *p;
    if (c == '(' || c == ')' || c == '\\') {
      char esc[2] = {'\\', c};
      w_bytes(w, esc, 2);
    } else if ((unsigned char)c >= 0x80) {
      char esc[5];
      int n = snprintf(esc, sizeof(esc), "\\%03o", (unsigned char)c);
      w_bytes(w, esc, (size_t)n);
    } else {
      w_bytes(w, &c, 1);
    }
  }
  w_bytes(w, ")", 1);
}

static void w_widths_for_font(const uint8_t *font_data, size_t font_size,
                             int *widths) {
  (void)font_size;
  stbtt_fontinfo fi;
  if (!stbtt_InitFont(&fi, font_data, 0)) {
    for (int c = 32; c <= 255; ++c) widths[c - 32] = 500;
    return;
  }
  int upem = (int)(1.0f / stbtt_ScaleForMappingEmToPixels(&fi, 1.0f));
  if (upem <= 0) upem = 1000;
  for (int c = 32; c <= 255; ++c) {
    int glyph = stbtt_FindGlyphIndex(&fi, c);
    int advance = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&fi, glyph, &advance, &lsb);
    widths[c - 32] = (int)(advance * 1000.0 / upem + 0.5);
    if (widths[c - 32] <= 0) widths[c - 32] = 500;
  }
}

int npdf_writer_write(npdf_writer *w, uint8_t **out_data, size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!w || w->page_count == 0) return 0;

  size_t F = w->font_count;
  size_t P = w->page_count;
  size_t info_obj = 2 + 3 * F + 2 * P + 1;
  size_t total_objs = info_obj;
  /* offsets for xref (objects 1..info_obj) */
  size_t *offsets = (size_t *)malloc(total_objs * sizeof(size_t));
  if (!offsets) return 0;

  w->size = 0;
  w_bytes(w, "%PDF-1.4\n", 9);

  /* 1: catalog */
  offsets[0] = w->size;
  w_printf(w, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

  /* 2: pages */
  offsets[1] = w->size;
  w_printf(w, "2 0 obj\n<< /Type /Pages /Kids [");
  for (size_t i = 0; i < P; ++i) {
    w_printf(w, "%zu 0 R ", 3 + 3 * F + 2 * i);
  }
  w_printf(w, "] /Count %zu >>\nendobj\n", P);

  /* fonts: for each, [font dict, descriptor, FontFile2] */
  for (size_t i = 0; i < F; ++i) {
    size_t font_obj = 3 + 3 * i;
    size_t desc_obj = font_obj + 1;
    size_t ff_obj = font_obj + 2;
    const char *name = w->font_names[i];

    offsets[font_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /Font /Subtype /TrueType /BaseFont /%s "
                "/FirstChar 32 /LastChar 255 /Widths [", font_obj, name);
    int widths[224];
    w_widths_for_font(w->font_data[i], w->font_sizes[i], widths);
    for (int c = 0; c < 224; ++c) {
      w_printf(w, "%d ", widths[c]);
    }
    w_printf(w, "] /Encoding /WinAnsiEncoding /FontDescriptor %zu 0 R >>\n"
                "endobj\n", desc_obj);

    offsets[desc_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /FontDescriptor /FontName /%s /Flags 32 "
                "/FontBBox [0 -200 1000 900] /ItalicAngle 0 /Ascent 800 "
                "/Descent -200 /CapHeight 700 /StemV 80 /FontFile2 %zu 0 R >>\n"
                "endobj\n", desc_obj, name, ff_obj);

    offsets[ff_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Length %zu /Length1 %zu >>\nstream\n", ff_obj,
             w->font_sizes[i], w->font_sizes[i]);
    w_bytes(w, w->font_data[i], w->font_sizes[i]);
    w_bytes(w, "\nendstream\nendobj\n", 18);
  }

  /* pages + content streams */
  for (size_t i = 0; i < P; ++i) {
    size_t page_obj = 3 + 3 * F + 2 * i;
    size_t content_obj = page_obj + 1;
    const npdf_writer_page *p = &w->pages[i];

    offsets[page_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /Page /Parent 2 0 R "
                "/MediaBox [0 0 %g %g] /Contents %zu 0 R", page_obj, p->width,
             p->height, content_obj);
    if (F > 0) {
      w_bytes(w, " /Resources << /Font <<", 23);
      for (size_t f = 0; f < F; ++f) {
        w_printf(w, " /F%zu %zu 0 R", f + 1, 3 + 3 * f);
      }
      w_bytes(w, " >> >>", 6);
    }
    w_bytes(w, " >>\nendobj\n", 12);

    offsets[content_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Length %zu >>\nstream\n", content_obj,
             p->content_len);
    if (p->content_len > 0) {
      w_bytes(w, p->content, p->content_len);
    }
    w_bytes(w, "\nendstream\nendobj\n", 18);
  }

  /* info (last object) */
  offsets[info_obj - 1] = w->size;
  w_printf(w, "%zu 0 obj\n<<", info_obj);
  w_bytes(w, " /Producer (npdf)", 17);
  if (w->title) {
    w_bytes(w, " /Title ", 8);
    w_pdf_string(w, w->title);
  }
  if (w->author) {
    w_bytes(w, " /Author ", 9);
    w_pdf_string(w, w->author);
  }
  w_bytes(w, " >>\nendobj\n", 11);

  size_t first_xref = w->size;
  w_printf(w, "xref\n0 %zu\n", total_objs + 1);
  w_printf(w, "0000000000 65535 f \n");
  for (size_t i = 0; i < total_objs; ++i) {
    w_printf(w, "%010zu 00000 n \n", offsets[i]);
  }
  w_printf(w, "trailer\n<< /Size %zu /Root 1 0 R /Info %zu 0 R >>\n",
           total_objs + 1, info_obj);
  w_printf(w, "startxref\n%zu\n%%%%EOF\n", first_xref);

  free(offsets);

  /* copy out */
  uint8_t *out = (uint8_t *)malloc(w->size);
  if (!out) return 0;
  memcpy(out, w->data, w->size);
  *out_data = out;
  *out_size = w->size;
  return 1;
}

int npdf_writer_write_file(npdf_writer *w, const char *path) {
  uint8_t *data = NULL;
  size_t size = 0;
  if (!npdf_writer_write(w, &data, &size)) return 0;
  FILE *f = fopen(path, "wb");
  if (!f) {
    free(data);
    return 0;
  }
  size_t n = fwrite(data, 1, size, f);
  fclose(f);
  free(data);
  return n == size;
}
