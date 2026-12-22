/* SPDX-License-Identifier: Apache-2.0
 * npdf-writer — Pure C11 minimal PDF writer
 */
#include "npdf-writer.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-safemath.h"
#include "stb_truetype.h"
__unsafe static int npdf_stbtt_init_font(stbtt_fontinfo *info,
                                         const void *data, int offset) {
  return stbtt_InitFont(
      info, __unsafe_forge_null_terminated(const unsigned char *, data),
      offset);
}

typedef struct {
  double width, height;
  uint8_t *_Nullable _Owned content;
  size_t content_len;
} npdf_writer_page;

/* An object written verbatim into the incremental update: a new object
 * (npdf_writer_add_object) or a replacement (npdf_writer_replace_object). */
typedef struct {
  uint32_t num;
  uint16_t gen;
  uint8_t *_Nullable _Owned body; /* bytes between "N G obj" and "endobj" */
  size_t body_len;
} npdf_writer_object;

struct npdf_writer {
  npdf_writer_object *_Nullable _Owned _Unchecked objects;
  size_t object_count;
  size_t object_cap;
  uint8_t *_Nullable _Owned data;
  size_t size;
  size_t cap;
  npdf_writer_page *_Nullable _Owned _Unchecked pages;
  size_t page_count;
  size_t page_cap;
  char *_Nullable _Owned *_Nullable _Owned font_names;
  uint8_t *_Nullable _Owned *_Nullable _Owned font_data;
  size_t *_Nullable _Owned _Unchecked font_sizes;
  size_t font_count;
  size_t font_cap;
  char *_Nullable _Owned __null_terminated title;
  char *_Nullable _Owned __null_terminated author;
  /* incremental-update state (set by load_existing) */
  uint8_t *_Nullable _Owned _Unchecked existing_pdf; /* copy of the original document */
  size_t existing_size;
  int has_existing;
  size_t prev_xref_offset; /* original startxref */
  uint32_t existing_root_obj;
  uint16_t existing_root_gen;
  uint32_t existing_pages_obj;
  uint16_t existing_pages_gen;
  uint32_t *_Nullable _Owned _Unchecked existing_kids; /* object numbers of existing leaf pages */
  uint16_t *_Nullable _Owned _Unchecked existing_kids_gen;
  size_t existing_kids_count;
  size_t existing_kids_cap;
  uint32_t next_obj_id; /* first free object number (= original /Size) */
  uint8_t doc_id1[16];
  uint8_t doc_id2[16];
  size_t doc_id1_len;
  size_t doc_id2_len;
};

__unsafe static uint8_t *__bidi_indexable npdf_w_data(npdf_writer *w) {
  return NPDF_VIEW(uint8_t *, w->data, w->cap ? w->cap : 1);
}
__unsafe static const uint8_t *__bidi_indexable npdf_w_existing(npdf_writer *w) {
  return NPDF_VIEW(const uint8_t *, w->existing_pdf, w->existing_size);
}
__unsafe static npdf_writer_object *__bidi_indexable npdf_w_objects(npdf_writer *w) {
  return NPDF_VIEW(npdf_writer_object *, w->objects, w->object_cap ? w->object_cap : 1);
}
__unsafe static npdf_writer_page *__bidi_indexable npdf_w_pages(npdf_writer *w) {
  return NPDF_VIEW(npdf_writer_page *, w->pages, w->page_cap ? w->page_cap : 1);
}
__unsafe static char *_Nullable npdf_w_font_name_at(npdf_writer *w, size_t i) {
  char *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(char *_Nullable *, w->font_names,
                                    w->font_cap ? w->font_cap : 1);
  return arr[i];
}
__unsafe static char *_Nullable _Unchecked npdf_w_take_font_name(
    npdf_writer *w, size_t i) {
  char *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(char *_Nullable *, w->font_names,
                                    w->font_cap ? w->font_cap : 1);
  return _Take(arr[i]);
}

__unsafe static uint8_t *_Nullable _Unchecked npdf_w_take_font_data(
    npdf_writer *w, size_t i) {
  uint8_t *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(uint8_t *_Nullable *, w->font_data,
                                    w->font_cap ? w->font_cap : 1);
  return _Take(arr[i]);
}

__unsafe static void npdf_w_set_font_name(npdf_writer *w, size_t i,
                                          char *_Nullable _Unchecked v) {
  char *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(char *_Nullable *, w->font_names,
                                    w->font_cap ? w->font_cap : 1);
  arr[i] = v;
}
__unsafe static uint8_t *_Nullable npdf_w_font_data_at(npdf_writer *w, size_t i) {
  uint8_t *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(uint8_t *_Nullable *, w->font_data,
                                    w->font_cap ? w->font_cap : 1);
  return arr[i];
}
__unsafe static void npdf_w_set_font_data(npdf_writer *w, size_t i,
                                          uint8_t *_Nullable _Unchecked v) {
  uint8_t *_Nullable *__bidi_indexable arr =
      NPDF_VIEW(uint8_t *_Nullable *, w->font_data,
                                    w->font_cap ? w->font_cap : 1);
  arr[i] = v;
}
__unsafe static size_t *__bidi_indexable npdf_w_font_sizes(npdf_writer *w) {
  return NPDF_VIEW(size_t *, w->font_sizes, w->font_cap ? w->font_cap : 1);
}
__unsafe static uint32_t *__bidi_indexable npdf_w_kids(npdf_writer *w) {
  return NPDF_VIEW(uint32_t *, w->existing_kids, w->existing_kids_cap ? w->existing_kids_cap : 1);
}
__unsafe static uint16_t *__bidi_indexable npdf_w_kids_gen(npdf_writer *w) {
  return NPDF_VIEW(uint16_t *, w->existing_kids_gen, w->existing_kids_cap ? w->existing_kids_cap : 1);
}

npdf_writer *_Nullable _Owned npdf_writer_create(void) {
  return (npdf_writer *)calloc(1, sizeof(npdf_writer));
}

__unsafe void npdf_writer_destroy(npdf_writer *_Owned w) {
  if (!w) return;
  free(w->data);
  for (size_t i = 0; i < w->page_count; ++i) {
    free(npdf_w_pages(w)[i].content);
  }
  free(w->pages);
  for (size_t i = 0; i < w->font_count; ++i) {
    free(npdf_w_take_font_name(w, i));
    free(npdf_w_take_font_data(w, i));
  }
  free(w->font_names);
  free(w->font_data);
  free(w->font_sizes);
  free(w->title);
  free(w->author);
  free(w->existing_pdf);
  free(w->existing_kids);
  free(w->existing_kids_gen);
  for (size_t i = 0; i < w->object_count; ++i) free(npdf_w_objects(w)[i].body);
  free(w->objects);
  free(w);
}

/* Store (or overwrite) the body of object `num`. */
__unsafe static int w_put_object(npdf_writer *w, uint32_t num, uint16_t gen,
                                 const uint8_t *__counted_by(len) body, size_t len) {
  uint8_t *copy = (uint8_t *)malloc(len ? len : 1);
  if (!copy) return 0;
  if (len) npdf_memcpy_bytes(copy, body, len);
  for (size_t i = 0; i < w->object_count; ++i) {
    npdf_writer_object *o = &npdf_w_objects(w)[i];
    if (o->num == num) {
      free(o->body);
      o->body = copy;
      o->body_len = len;
      o->gen = gen;
      return 1;
    }
  }
  if (w->object_count >= w->object_cap) {
    size_t nc = w->object_cap ? w->object_cap * 2 : 8;
    npdf_writer_object *tmp =
        (npdf_writer_object *)realloc(w->objects, nc * sizeof(npdf_writer_object));
    if (!tmp) {
      free(copy);
      return 0;
    }
    w->objects = tmp;
    w->object_cap = nc;
  }
  npdf_writer_object *o = &npdf_w_objects(w)[w->object_count++];
  o->num = num;
  o->gen = gen;
  o->body = copy;
  o->body_len = len;
  return 1;
}

uint32_t npdf_writer_add_object(npdf_writer *w,
                                         const uint8_t *__counted_by(len) body, size_t len) {
  if (!w || !w->has_existing || w->next_obj_id == 0 || w->next_obj_id >= 0x7FFFFFFFu) return 0;
  uint32_t num = w->next_obj_id;
  if (!w_put_object(w, num, 0, body, len)) return 0;
  w->next_obj_id++;
  return num;
}

int npdf_writer_replace_object(npdf_writer *w, uint32_t num, uint16_t gen,
                                        const uint8_t *__counted_by(len) body, size_t len) {
  if (!w || !w->has_existing || num == 0 || num >= w->next_obj_id) return 0;
  return w_put_object(w, num, gen, body, len);
}

const uint8_t *_Nullable __counted_by_or_null(*size) npdf_writer_existing_data(npdf_writer *w,
                                                                      size_t *size) {
  *size = 0;
  if (!w || !w->has_existing) return NULL;
  const uint8_t *__bidi_indexable r = npdf_w_existing(w);
  *size = w->existing_size;
  return r;
}


__unsafe static int w_reserve(npdf_writer *w, size_t extra) {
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
  npdf_memcpy_bytes(npdf_w_data(w) + w->size, data, len);
  w->size += len;
  return 1;
}

__unsafe static int w_printf(npdf_writer *w, const char *fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return 0;
  if ((size_t)n >= sizeof(buf)) return 0;
  return w_bytes(w, buf, (size_t)n);
}

__unsafe int npdf_writer_add_page(npdf_writer *w, double width, double height,
                         const uint8_t *__counted_by(content_len) content, size_t content_len) {
  if (!w) return 0;
  if (w->page_count >= w->page_cap) {
    size_t nc = w->page_cap ? w->page_cap * 2 : 4;
    npdf_writer_page *tmp =
        (npdf_writer_page *)realloc(w->pages, nc * sizeof(npdf_writer_page));
    if (!tmp) return 0;
    w->pages = tmp;
    w->page_cap = nc;
  }
  npdf_writer_page *p = &npdf_w_pages(w)[w->page_count++];
  npdf_memset_bytes(p, 0, sizeof(*p));
  p->width = width;
  p->height = height;
  if (content_len > 0) {
    p->content = (uint8_t *)malloc(content_len);
    if (!p->content) return 0;
    npdf_memcpy_bytes(p->content, content, content_len);
    p->content_len = content_len;
  }
  return 1;
}

static int w_tag_eq(const uint8_t *__counted_by(n) buf,
                             const char *__null_terminated _Noescape lit,
                             size_t n) {
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t i = 0; i < n; ++i) {
    if ((char)buf[i] != l[i]) return 0;
  }
  return 1;
}

__unsafe static char *w_dup(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s);
  char *d = (char *)malloc(n + 1);
  if (!d) return NULL;
  char *__bidi_indexable dd = NPDF_VIEW(char *, d, n + 1);
  const char *__bidi_indexable sd = __null_terminated_to_indexable(s);
  npdf_memcpy_bytes(dd, sd, n + 1);
  return d;
}

__unsafe int npdf_writer_add_font(npdf_writer *w, const char *__null_terminated name,
                         const uint8_t *__counted_by(font_size) font_data, size_t font_size) {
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
  npdf_memcpy_bytes(copy_data, font_data, font_size);
  size_t idx = w->font_count++;
  npdf_w_set_font_name(w, idx, copy_name);
  npdf_w_set_font_data(w, idx, copy_data);
  npdf_w_font_sizes(w)[idx] = font_size;
  return (int)(idx + 1);
}

__unsafe void npdf_writer_set_title(npdf_writer *w, const char *title) {
  if (!w) return;
  free(w->title);
  w->title = w_dup(title);
}

__unsafe void npdf_writer_set_author(npdf_writer *w, const char *author) {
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

__unsafe static void w_widths_for_font(
                             const uint8_t *__counted_by(font_size) font_data,
                             size_t font_size, int *__counted_by(224) widths) {
  (void)font_size;
  stbtt_fontinfo fi;
  if (!npdf_stbtt_init_font(&fi, font_data, 0)) {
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

__unsafe int npdf_writer_write(npdf_writer *w, uint8_t *_Owned _Nullable *out_data, size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!w || w->page_count == 0) return 0;

  size_t F = w->font_count;
  size_t P = w->page_count;
  size_t info_obj;
  {
    size_t f_objs, p_objs;
    if (!npdf_size_mul(3, F, &f_objs) || !npdf_size_mul(2, P, &p_objs) ||
        !npdf_size_add(f_objs, p_objs, &info_obj) ||
        !npdf_size_add(info_obj, 2, &info_obj) ||
        !npdf_size_add(info_obj, 1, &info_obj)) {
      return 0;
    }
  }
  size_t total_objs = info_obj;
  /* offsets for xref (objects 1..info_obj) */
  size_t obytes;
  if (!npdf_size_mul(total_objs, sizeof(size_t), &obytes)) {
    return 0;
  }
  size_t *offsets = (size_t *)malloc(obytes);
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
    const char *_Nullable name = npdf_w_font_name_at(w, i);

    offsets[font_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /Font /Subtype /TrueType /BaseFont /%s "
                "/FirstChar 32 /LastChar 255 /Widths [", font_obj, name);
    int widths[224];
    uint8_t *_Nullable fdata = npdf_w_font_data_at(w, i);
    size_t fsize = npdf_w_font_sizes(w)[i];
    if (fdata) {
      w_widths_for_font(NPDF_VIEW(const uint8_t *, fdata, fsize ? fsize : 1),
                        fsize, widths);
    }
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
             npdf_w_font_sizes(w)[i], npdf_w_font_sizes(w)[i]);
    w_bytes(w, npdf_w_font_data_at(w, i), npdf_w_font_sizes(w)[i]);
    w_bytes(w, "\nendstream\nendobj\n", 18);
  }

  /* pages + content streams */
  for (size_t i = 0; i < P; ++i) {
    size_t page_obj = 3 + 3 * F + 2 * i;
    size_t content_obj = page_obj + 1;
    const npdf_writer_page *p = &npdf_w_pages(w)[i];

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
  npdf_memcpy_bytes(out, w->data, w->size);
  *out_data = out;
  *out_size = w->size;
  return 1;
}

__unsafe int npdf_writer_write_file(npdf_writer *w, const char *path) {
  uint8_t *buf[1] = {NULL};
  size_t size = 0;
  if (!npdf_writer_write(w, buf, &size)) return 0;
  uint8_t *data = buf[0];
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

/* ------------------------------------------------------------------ */
/* incremental updates                                                 */
/* ------------------------------------------------------------------ */

static int w_find_startxref(const uint8_t *__counted_by(size) data, size_t size,
                            size_t *out_offset) {
  /* Search backwards from the end for "startxref". */
  const char *pat = "startxref";
  size_t plen = 9;
  if (size < plen) return 0;
  size_t i = size;
  while (i > plen) {
    i--;
    if (data[i] == (uint8_t)'f' && i >= plen &&
        w_tag_eq(data + i - plen + 1, pat, plen)) {
      /* parse the number after "startxref" */
      size_t p = i + 1;
      while (p < size && (data[p] == ' ' || data[p] == '\n' || data[p] == '\r' ||
                          data[p] == '\t')) {
        p++;
      }
      size_t val = 0;
      while (p < size && data[p] >= '0' && data[p] <= '9') {
        val = val * 10 + (data[p] - '0');
        p++;
      }
      if (val > 0 && val < size) {
        *out_offset = val;
        return 1;
      }
    }
  }
  return 0;
}

/* Read the trailer dictionary after the classic xref at `xref_offset`.
 * Returns an owned dictionary value, or 0 on failure. Caller must destroy. */
static int w_parse_trailer(npdf_document *doc, npdf_value *out) {
  /* npdf_document keeps the parsed trailer; reuse it. */
  const npdf_value *tr = npdf_document_trailer(doc);
  if (!tr || tr->kind != NPDF_VALUE_DICT) return 0;
  return npdf_value_copy(out, tr);
}

/* Resolve an indirect reference to a DICT and copy it out. Returns 1. */
static int w_load_dict(npdf_document *doc, const npdf_value *ref,
                       npdf_value *out) {
  if (!ref || ref->kind != NPDF_VALUE_REFERENCE) return 0;
  npdf_resolved_object ro;
  npdf_document_load_object(
      doc, ref->ref.object_number, ref->ref.generation, &ro);
  if (!ro.success || ro.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&ro);
    return 0;
  }
  int ok = npdf_value_copy(out, &ro.value);
  npdf_resolved_object_destroy(&ro);
  return ok;
}

static int w_ref_to_u32(const npdf_value *v, uint32_t *obj, uint16_t *gen) {
  if (!v || v->kind != NPDF_VALUE_REFERENCE) return 0;
  *obj = v->ref.object_number;
  *gen = v->ref.generation;
  return 1;
}

/* Parse a hex-encoded /ID string ("<...>") into raw bytes. */
static size_t w_parse_hex(const char *__null_terminated s,
                                  uint8_t *__counted_by(out_cap) out,
                                  size_t out_cap) {
  if (!s) return 0;
  size_t n = 0;
  const char *p = s;
  while (*p && *p != '>') {
    int hi = 0, lo = 0;
    if (*p >= '0' && *p <= '9') hi = *p - '0';
    else if (*p >= 'a' && *p <= 'f') hi = *p - 'a' + 10;
    else if (*p >= 'A' && *p <= 'F') hi = *p - 'A' + 10;
    else { p++; continue; }
    p++;
    if (*p >= '0' && *p <= '9') lo = *p - '0';
    else if (*p >= 'a' && *p <= 'f') lo = *p - 'a' + 10;
    else if (*p >= 'A' && *p <= 'F') lo = *p - 'A' + 10;
    else { p++; continue; }
    p++;
    if (n < out_cap) out[n++] = (uint8_t)((hi << 4) | lo);
  }
  return n;
}

__unsafe int npdf_writer_load_existing(npdf_writer *w,
                              const uint8_t *__counted_by(size) data,
                              size_t size) {
  if (!w || !data || size < 20 || w->has_existing || w->page_count > 0) {
    return 0;
  }
  if (npdf_memcmp_bytes(data, "%PDF-", 5) != 0) return 0;
  size_t xref_off = 0;
  if (!w_find_startxref(data, size, &xref_off)) return 0;

  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &_doc_out)) return 0;
  doc = _doc_out.doc;
  /* Appended objects would have to be encrypted, which is not implemented;
   * plain ones would read back as garbage. */
  if (npdf_document_has_encryption(doc)) {
    npdf_document_close(doc);
    return 0;
  }

  npdf_value trailer;
  npdf_value_init(&trailer);
  if (!w_parse_trailer(doc, &trailer)) {
    npdf_value_destroy(&trailer);
    npdf_document_close(doc);
    return 0;
  }

  /* /Size: first free object number */
  const npdf_value *sz = npdf_value_dict_get_const(&trailer, "Size");
  if (!sz || sz->kind != NPDF_VALUE_NUMBER) {
    npdf_value_destroy(&trailer);
    npdf_document_close(doc);
    return 0;
  }
  w->next_obj_id = (uint32_t)npdf_value_as_integer(sz);

  /* /Root */
  const npdf_value *root = npdf_value_dict_get_const(&trailer, "Root");
  if (!w_ref_to_u32(root, &w->existing_root_obj, &w->existing_root_gen)) {
    npdf_value_destroy(&trailer);
    npdf_document_close(doc);
    return 0;
  }

  /* /ID (first element) becomes doc_id1 */
  const npdf_value *id_v = npdf_value_dict_get_const(&trailer, "ID");
  if (id_v && id_v->kind == NPDF_VALUE_ARRAY && id_v->array.count >= 1) {
    const npdf_value *id0 = npdf_value_array_get_const(id_v, 0);
    if (id0->kind == NPDF_VALUE_STRING) {
      const uint8_t *sd = npdf_value_string_data(id0);
      size_t sl = npdf_value_string_size(id0);
      if (sl > 2 && sd[0] == '<' && sd[sl - 1] == '>') {
        w->doc_id1_len = w_parse_hex((const char *)sd + 1, w->doc_id1,
                                     sizeof(w->doc_id1));
      } else {
        size_t n = sl < sizeof(w->doc_id1) ? sl : sizeof(w->doc_id1);
        npdf_memcpy_bytes(w->doc_id1, sd, n);
        w->doc_id1_len = n;
      }
    }
  }

  /* Resolve the catalog to find /Pages, then collect existing leaf pages. */
  npdf_value catalog;
  npdf_value_init(&catalog);
  int ok = w_load_dict(doc, root, &catalog);
  if (ok) {
    const npdf_value *pages_ref =
        npdf_value_dict_get_const(&catalog, "Pages");
    if (!w_ref_to_u32(pages_ref, &w->existing_pages_obj,
                      &w->existing_pages_gen)) {
      ok = 0;
    }
    npdf_value_destroy(&catalog);
  }

  /* Walk the page tree collecting leaf page object references. */
  if (ok) {
    npdf_value pages_node;
    npdf_value pages_ref;
    npdf_value_init(&pages_node);
    npdf_value_init(&pages_ref);
    npdf_value_set_reference(&pages_ref, w->existing_pages_obj,
                             w->existing_pages_gen);
    if (w_load_dict(doc, &pages_ref, &pages_node)) {
      /* iterate kids; collect direct refs (flat page trees, which this
       * writer produces). */
      const npdf_value *kids = npdf_value_dict_get_const(&pages_node, "Kids");
      if (kids && kids->kind == NPDF_VALUE_ARRAY) {
        for (size_t i = 0; i < kids->array.count; ++i) {
          const npdf_value *k = npdf_value_array_get_const(kids, i);
          uint32_t o = 0;
          uint16_t g = 0;
          if (w_ref_to_u32(k, &o, &g)) {
            if (w->existing_kids_count >= w->existing_kids_cap) {
              size_t nc = w->existing_kids_cap ? w->existing_kids_cap * 2 : 8;
              uint32_t *no = (uint32_t *)realloc(
                  w->existing_kids, nc * sizeof(uint32_t));
              uint16_t *ng = (uint16_t *)realloc(
                  w->existing_kids_gen, nc * sizeof(uint16_t));
              if (!no || !ng) {
                free(no);
                free(ng);
                break;
              }
              w->existing_kids = no;
              w->existing_kids_gen = ng;
              w->existing_kids_cap = nc;
            }
            npdf_w_kids(w)[w->existing_kids_count] = o;
            npdf_w_kids_gen(w)[w->existing_kids_count] = g;
            w->existing_kids_count++;
          }
        }
      }
    }
    npdf_value_destroy(&pages_node);
    npdf_value_destroy(&pages_ref);
  }
  npdf_value_destroy(&trailer);
  npdf_document_close(doc);
  if (!ok) return 0;

  /* Copy the original document for the incremental base. */
  w->existing_pdf = (uint8_t *)malloc(size);
  if (!w->existing_pdf) return 0;
  npdf_memcpy_bytes(w->existing_pdf, data, size);
  w->existing_size = size;
  w->prev_xref_offset = xref_off;
  w->has_existing = 1;

  /* Fresh doc_id2 for this revision. */
  srand((unsigned)size ^ 0x9e3779b9);
  for (size_t i = 0; i < 16; ++i) w->doc_id2[i] = (uint8_t)(rand() & 0xff);
  w->doc_id2_len = 16;
  return 1;
}

int npdf_writer_current_bytes(npdf_writer *w, uint8_t *_Owned _Nullable *out,
                              size_t *out_size) {
  if (*out) free(_Take(*out));
  *out_size = 0;
  if (!w || !w->has_existing) return 0;
  if (w->page_count > 0 || w->object_count > 0)
    return npdf_writer_write_incremental(w, out, out_size);
  size_t size = w->existing_size;
  if (size == 0) return 0;
  const uint8_t *__bidi_indexable src = npdf_w_existing(w);
  uint8_t *_Owned _Nullable copy = malloc(size);
  if (!copy) return 0;
  npdf_memcpy_bytes(copy, src, size);
  if (*out) free(_Take(*out));
  *out = copy;
  *out_size = size;
  return 1;
}

__unsafe static void w_write_hex_id(npdf_writer *w,
                                  const uint8_t *__counted_by(len) id, size_t len) {
  static const char *hex = "0123456789ABCDEF";
  const char *__bidi_indexable hexv = __null_terminated_to_indexable(hex);
  w_bytes(w, "<", 1);
  for (size_t i = 0; i < len; ++i) {
    char b[2] = {hexv[id[i] >> 4], hexv[id[i] & 0xf]};
    w_bytes(w, b, 2);
  }
  w_bytes(w, ">", 1);
}

__unsafe int npdf_writer_write_incremental(npdf_writer *w, uint8_t *_Owned _Nullable *out_data,
                                  size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!w || !w->has_existing || (w->page_count == 0 && w->object_count == 0)) return 0;

  size_t P = w->page_count;
  size_t F = w->font_count;
  size_t new_page_objs, new_font_objs, new_total;
  if (!npdf_size_mul(2, P, &new_page_objs) ||
      !npdf_size_mul(3, F, &new_font_objs) ||
      !npdf_size_add(new_page_objs, new_font_objs, &new_total)) {
    return 0;
  }
  if (new_total > UINT32_MAX - w->next_obj_id) return 0;

  size_t ubytes, sbytes, pbytes;
  if (!npdf_size_mul(new_total, sizeof(uint32_t), &ubytes) ||
      !npdf_size_mul(new_total, sizeof(size_t), &sbytes) ||
      !npdf_size_mul(P, sizeof(uint32_t), &pbytes)) {
    return 0;
  }
  uint32_t *new_objs = (uint32_t *)malloc(ubytes ? ubytes : 1);
  size_t *offsets = (size_t *)malloc(sbytes ? sbytes : 1);
  uint32_t *page_objs = (uint32_t *)malloc(pbytes ? pbytes : 1);
  size_t obytes = 0;
  if (!npdf_size_mul(w->object_count ? w->object_count : 1, sizeof(size_t), &obytes)) {
    free(new_objs);
    free(offsets);
    free(page_objs);
    return 0;
  }
  size_t *obj_offsets = (size_t *)malloc(obytes);
  if (!obj_offsets) {
    free(new_objs);
    free(offsets);
    free(page_objs);
    return 0;
  }
  if (!new_objs || !offsets || !page_objs) {
    free(new_objs);
    free(offsets);
    free(page_objs);
    return 0;
  }
  for (size_t i = 0; i < new_total; ++i) {
    new_objs[i] = w->next_obj_id + (uint32_t)i;
  }

  /* Write the incremental payload into the temp buffer. */
  w->size = 0;
  size_t base = w->existing_size;
  size_t obj_idx = 0;

  /* font objects */
  for (size_t i = 0; i < F; ++i) {
    uint32_t font_obj = new_objs[obj_idx];
    uint32_t desc_obj = new_objs[obj_idx + 1];
    uint32_t ff_obj = new_objs[obj_idx + 2];
    const char *_Nullable name = npdf_w_font_name_at(w, i);

    offsets[obj_idx] = base + w->size;
    w_printf(w, "%u 0 obj\n<< /Type /Font /Subtype /TrueType /BaseFont /%s "
                "/FirstChar 32 /LastChar 255 /Widths [", font_obj, name);
    int widths[224];
    uint8_t *_Nullable fdata = npdf_w_font_data_at(w, i);
    size_t fsize = npdf_w_font_sizes(w)[i];
    if (fdata) {
      w_widths_for_font(NPDF_VIEW(const uint8_t *, fdata, fsize ? fsize : 1),
                        fsize, widths);
    }
    for (int c = 0; c < 224; ++c) w_printf(w, "%d ", widths[c]);
    w_printf(w, "] /Encoding /WinAnsiEncoding /FontDescriptor %u 0 R >>\n"
                "endobj\n", desc_obj);

    offsets[obj_idx + 1] = base + w->size;
    w_printf(w, "%u 0 obj\n<< /Type /FontDescriptor /FontName /%s /Flags 32 "
                "/FontBBox [0 -200 1000 900] /ItalicAngle 0 /Ascent 800 "
                "/Descent -200 /CapHeight 700 /StemV 80 /FontFile2 %u 0 R >>\n"
                "endobj\n", desc_obj, name, ff_obj);

    offsets[obj_idx + 2] = base + w->size;
    w_printf(w, "%u 0 obj\n<< /Length %zu /Length1 %zu >>\nstream\n", ff_obj,
             npdf_w_font_sizes(w)[i], npdf_w_font_sizes(w)[i]);
    w_bytes(w, npdf_w_font_data_at(w, i), npdf_w_font_sizes(w)[i]);
    w_bytes(w, "\nendstream\nendobj\n", 18);
    obj_idx += 3;
  }

  /* page objects + content streams */
  for (size_t i = 0; i < P; ++i) {
    uint32_t page_obj = new_objs[obj_idx];
    uint32_t content_obj = new_objs[obj_idx + 1];
    page_objs[i] = page_obj;
    const npdf_writer_page *p = &npdf_w_pages(w)[i];

    offsets[obj_idx] = base + w->size;
    w_printf(w, "%u 0 obj\n<< /Type /Page /Parent %u 0 R "
                "/MediaBox [0 0 %g %g] /Contents %u 0 R", page_obj,
             w->existing_pages_obj, p->width, p->height, content_obj);
    if (F > 0) {
      w_bytes(w, " /Resources << /Font <<", 23);
      for (size_t f = 0; f < F; ++f) {
        w_printf(w, " /F%zu %u 0 R", f + 1, new_objs[f * 3]);
      }
      w_bytes(w, " >> >>", 6);
    }
    w_bytes(w, " >>\nendobj\n", 12);

    offsets[obj_idx + 1] = base + w->size;
    w_printf(w, "%u 0 obj\n<< /Length %zu >>\nstream\n", content_obj,
             p->content_len);
    if (p->content_len > 0) w_bytes(w, p->content, p->content_len);
    w_bytes(w, "\nendstream\nendobj\n", 18);
    obj_idx += 2;
  }

  /* Objects added or replaced through the object API. */
  for (size_t i = 0; i < w->object_count; ++i) {
    const npdf_writer_object *o = &npdf_w_objects(w)[i];
    obj_offsets[i] = base + w->size;
    w_printf(w, "%u %u obj\n", o->num, (unsigned)o->gen);
    if (o->body_len) w_bytes(w, o->body, o->body_len);
    w_bytes(w, "\nendobj\n", 8);
  }

  /* Re-emit the Pages node with combined kids (existing + new). */
  size_t body_start = 0;
  size_t pages_offset = base + w->size;
  if (P > 0) {
    size_t total_kids = w->existing_kids_count + P;
    w_printf(w, "%u 0 obj\n<< /Type /Pages /Kids [", w->existing_pages_obj);
    for (size_t i = 0; i < w->existing_kids_count; ++i) {
      w_printf(w, "%u %u R ", npdf_w_kids(w)[i], npdf_w_kids_gen(w)[i]);
    }
    for (size_t i = 0; i < P; ++i) {
      w_printf(w, "%u 0 R ", page_objs[i]);
    }
    w_printf(w, "] /Count %zu >>\nendobj\n", total_kids);
  }

  /* Build the update body: xref subsections for the redefined Pages object,
   * each object-API object, and the brand-new page/font objects, then a
   * trailer carrying /Prev + /ID. */
  size_t xref_offset = base + w->size;
  w_printf(w, "xref\n");
  if (P > 0) {
    w_printf(w, "%u 1\n", w->existing_pages_obj);
    w_printf(w, "%010zu 00000 n \n", pages_offset);
  }
  for (size_t i = 0; i < w->object_count; ++i) {
    const npdf_writer_object *o = &npdf_w_objects(w)[i];
    w_printf(w, "%u 1\n%010zu %05u n \n", o->num, obj_offsets[i], (unsigned)o->gen);
  }
  if (new_total > 0) {
    w_printf(w, "%u %zu\n", w->next_obj_id, new_total);
    for (size_t i = 0; i < new_total; ++i) {
      w_printf(w, "%010zu 00000 n \n", offsets[i]);
    }
  }
  uint32_t new_size = w->next_obj_id + (uint32_t)new_total;
  w_printf(w, "trailer\n<< /Size %u /Root %u %u R", new_size,
           w->existing_root_obj, w->existing_root_gen);
  if (w->doc_id1_len > 0 || w->doc_id2_len > 0) {
    w_bytes(w, " /ID [", 6);
    w_write_hex_id(w, w->doc_id1, w->doc_id1_len ? w->doc_id1_len : 16);
    w_bytes(w, " ", 1);
    w_write_hex_id(w, w->doc_id2, w->doc_id2_len ? w->doc_id2_len : 16);
    w_bytes(w, "]", 1);
  }
  w_printf(w, " /Prev %zu >>\n", w->prev_xref_offset);
  w_printf(w, "startxref\n%zu\n%%%%EOF\n", xref_offset);
  /* Assemble: original + update. */
  size_t update_len = w->size - body_start;
  size_t total = w->existing_size + update_len;
  uint8_t *out = (uint8_t *)malloc(total);
  if (!out) {
    free(new_objs);
    free(offsets);
    free(page_objs);
    free(obj_offsets);
    return 0;
  }
  npdf_memcpy_bytes(out, w->existing_pdf, w->existing_size);
  npdf_memcpy_bytes(out + w->existing_size, npdf_w_data(w) + body_start, update_len);

  free(new_objs);
  free(offsets);
  free(page_objs);
  free(obj_offsets);
  *out_data = out;
  *out_size = total;
  return 1;
}
