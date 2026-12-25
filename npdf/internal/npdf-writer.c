/* SPDX-License-Identifier: Apache-2.0
 * npdf-writer — Pure C11 minimal PDF writer
 */
#include "npdf-shrink.h"
#include "npdf-writer.h"
#include "npdf-icc.h"
#include "npdf-xmp.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-flate.h"
#include "npdf-font-subset.h"
#include "npdf-forms.h"
#include "npdf-imap.h"
#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"
#include "npdf-parser.h"
#include "npdf-safemath.h"
#include "npdf-security.h"
#include "npdf-text-util.h"

/* A character used with a Unicode font; its place in the list is its code. */
typedef struct {
  uint32_t unicode;
  uint16_t glyph;
} npdf_writer_glyph;

typedef struct {
  char *_Nullable _Owned __null_terminated name;
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
  npdf_font_metrics metrics;
  int unicode; /* from npdf_writer_add_unicode_font */
  uint32_t reserved; /* first object number, from npdf_writer_font_object */
  uint32_t written;  /* first object number in this update if not reserved */
  size_t offsets[5]; /* of the reserved objects in this update */
  size_t glyph_count, glyph_cap;
  npdf_writer_glyph *_Nullable _Owned __counted_by_or_null(glyph_cap) glyphs;
  size_t slot_count; /* a power of two */
  uint16_t *_Nullable _Owned __counted_by_or_null(slot_count) slots; /* hash: character to code */
} npdf_writer_font;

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
  npdf_writer_font *_Nullable _Owned _Unchecked fonts;
  size_t font_count;
  size_t font_cap;
  int form_font; /* 0 = none */
  char *_Nullable _Owned __null_terminated title;
  char *_Nullable _Owned __null_terminated author;
  int pdfa_part; /* 0 = no PDF/A */
  char pdfa_level;
  /* incremental-update state (set by load_existing) */
  uint8_t *_Nullable _Owned _Unchecked existing_pdf; /* copy of the original document */
  size_t existing_size;
  int has_existing;
  int rewritten; /* the base is a sound copy of a damaged file */
  size_t prev_xref_offset; /* original startxref */
  uint32_t existing_root_obj;
  uint16_t existing_root_gen;
  uint32_t existing_info_obj; /* 0 = none */
  uint16_t existing_info_gen;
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
  /* The loaded file is encrypted, and so will the update be. */
  int encrypted;
  npdf_security security;
  npdf_value encrypt; /* the trailer's entry */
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
__unsafe static npdf_writer_font *__bidi_indexable npdf_w_fonts(npdf_writer *w) {
  return NPDF_VIEW(npdf_writer_font *, w->fonts, w->font_cap ? w->font_cap : 1);
}
__unsafe static uint32_t *__bidi_indexable npdf_w_kids(npdf_writer *w) {
  return NPDF_VIEW(uint32_t *, w->existing_kids, w->existing_kids_cap ? w->existing_kids_cap : 1);
}
__unsafe static uint16_t *__bidi_indexable npdf_w_kids_gen(npdf_writer *w) {
  return NPDF_VIEW(uint16_t *, w->existing_kids_gen, w->existing_kids_cap ? w->existing_kids_cap : 1);
}

static void w_font_clear(npdf_writer_font *f) {
  free(_Take(f->name));
  free(_Take(f->data));
  free(_Take(f->glyphs));
  free(_Take(f->slots));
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
  for (size_t i = 0; i < w->font_count; ++i) w_font_clear(&npdf_w_fonts(w)[i]);
  free(w->fonts);
  free(w->title);
  free(w->author);
  free(w->existing_pdf);
  free(w->existing_kids);
  free(w->existing_kids_gen);
  for (size_t i = 0; i < w->object_count; ++i) free(npdf_w_objects(w)[i].body);
  free(w->objects);
  npdf_value_destroy(&w->encrypt);
  free(w);
}

#define W_FONT_OBJECTS 5
static size_t w_font_object_count(const npdf_writer_font *f) {
  return f->unicode ? W_FONT_OBJECTS : 3;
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

uint32_t npdf_writer_font_object(npdf_writer *w, int font) {
  if (!w || !w->has_existing || font < 1 || (size_t)font > w->font_count) return 0;
  npdf_writer_font *f = &npdf_w_fonts(w)[font - 1];
  if (!f->reserved) {
    if (w->next_obj_id == 0 || w->next_obj_id >= 0x7FFFFFF0u) return 0;
    f->reserved = w->next_obj_id;
    w->next_obj_id += (uint32_t)w_font_object_count(f);
  }
  return f->reserved;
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

/* Copy a font, giving it a Unicode cmap if it has none, and check it. */
static int w_load_font(npdf_writer_font *f, const uint8_t *__counted_by(size) data,
                       size_t size) {
  uint8_t *_Owned _Nullable copy = (uint8_t *)malloc(size);
  if (!copy) return 0;
  npdf_memcpy_bytes(copy, data, size);
  free(_Take(f->data));
  f->size = size;
  f->data = copy;
  if (!f->data) return 0;
  if (!npdf_sfnt_prepare(f->data, f->size)) {
    npdf_sfnt_blob fixed = {0};
    int ok = npdf_sfnt_add_cmap(data, size, &fixed) && fixed.data &&
             npdf_sfnt_prepare(fixed.data, fixed.size);
    if (!ok) {
      free(_Take(fixed.data));
      return 0;
    }
    uint8_t *_Owned _Nullable moved = _Take(fixed.data);
    free(_Take(f->data));
    f->size = fixed.size;
    f->data = moved;
  }
  if (!f->data || !npdf_font_read_metrics(f->data, f->size, &f->metrics)) return 0;
  /* Writing must not fail later, so try the subsetter now. */
  static const uint16_t notdef[1] = {0};
  npdf_sfnt_blob tried = {0};
  int ok = npdf_font_can_subset(f->data, f->size, 0) &&
           npdf_font_subset(f->data, f->size, notdef, NULL, 1, &tried);
  free(_Take(tried.data));
  return ok;
}

__unsafe static int w_add_font(npdf_writer *w, const char *__null_terminated name,
                               const uint8_t *__counted_by(size) data, size_t size,
                               int unicode) {
  if (!w || !name || !data || size == 0 || w->font_count >= 100000) return 0;
  if (w->font_count >= w->font_cap) {
    size_t nc = w->font_cap ? w->font_cap * 2 : 2;
    npdf_writer_font *grown =
        (npdf_writer_font *)realloc(w->fonts, nc * sizeof(npdf_writer_font));
    if (!grown) return 0;
    w->fonts = grown;
    w->font_cap = nc;
  }
  npdf_writer_font *f = &npdf_w_fonts(w)[w->font_count];
  npdf_memset_bytes(f, 0, sizeof(*f));
  f->unicode = unicode;
  f->name = w_dup(name);
  if (!f->name || !w_load_font(f, data, size)) {
    w_font_clear(f);
    return 0;
  }
  return (int)++w->font_count;
}

int npdf_writer_add_font(npdf_writer *w, const char *__null_terminated name,
                         const uint8_t *__counted_by(font_size) font_data, size_t font_size) {
  return w_add_font(w, name, font_data, font_size, 0);
}

int npdf_writer_add_unicode_font(npdf_writer *w, const char *__null_terminated name,
                                 const uint8_t *__counted_by(font_size) font_data,
                                 size_t font_size) {
  return w_add_font(w, name, font_data, font_size, 1);
}

/* Where the hash table has a character, or the free slot for it. */
static size_t w_font_slot(const npdf_writer_font *f, uint32_t unicode) {
  size_t at = unicode * 2654435761u >> 8;
  for (;; ++at) {
    at &= f->slot_count - 1;
    if (!f->slots || !f->glyphs) return 0;
    size_t code = f->slots[at];
    if (!code || code >= f->glyph_cap || f->glyphs[code].unicode == unicode)
      return at;
  }
}

/* Keep room for one more character. Code 0 is .notdef, and the hash table stays
 * at most half full. */
static int w_font_grow(npdf_writer_font *f) {
  if (f->glyphs && f->glyph_count < f->glyph_cap) return 1;
  size_t cap = f->glyph_cap ? f->glyph_cap * 2 : 64;
  if (cap > 65536) return 0;
  npdf_writer_glyph *_Owned _Nullable glyphs =
      (npdf_writer_glyph *)calloc(cap, sizeof(npdf_writer_glyph));
  uint16_t *_Owned _Nullable slots = (uint16_t *)calloc(cap * 2, sizeof(uint16_t));
  if (!glyphs || !slots) {
    free(glyphs);
    free(slots);
    return 0;
  }
  if (f->glyphs)
    for (size_t i = 0; i < f->glyph_count; ++i) glyphs[i] = f->glyphs[i];
  free(_Take(f->glyphs));
  free(_Take(f->slots));
  f->glyph_cap = cap;
  f->glyphs = glyphs;
  f->slot_count = cap * 2;
  f->slots = slots;
  if (!f->glyph_count) f->glyph_count = 1;
  for (size_t i = 1; i < f->glyph_count && f->glyphs; ++i) {
    size_t at = w_font_slot(f, f->glyphs[i].unicode);
    if (f->slots) f->slots[at] = (uint16_t)i;
  }
  return 1;
}

/* The code of a character, assigned at its first use; 0 without a glyph. */
static uint32_t w_font_code(npdf_writer_font *f, uint32_t unicode) {
  if (!f->data || !w_font_grow(f) || !f->slots || !f->glyphs) return 0;
  size_t at = w_font_slot(f, unicode);
  if (f->slots[at]) return f->slots[at];
  int glyph = npdf_sfnt_glyph_index(f->data, f->size, unicode);
  if (glyph <= 0 || f->glyph_count >= 65535 ||
      !npdf_font_can_subset(f->data, f->size, (uint32_t)glyph))
    return 0;
  size_t code = f->glyph_count++;
  f->glyphs[code].unicode = unicode;
  f->glyphs[code].glyph = (uint16_t)glyph;
  f->slots[at] = (uint16_t)code;
  return (uint32_t)code;
}

char *_Nullable _Owned __null_terminated npdf_writer_font_text(
    npdf_writer *w, int font, const char *__null_terminated utf8,
    size_t *_Nullable missing) {
  if (missing) *missing = 0;
  if (!w || !utf8 || font < 1 || (size_t)font > w->font_count) return NULL;
  npdf_writer_font *f = &npdf_w_fonts(w)[font - 1];
  if (!f->unicode) return NULL;
  size_t n = strlen(utf8), pos = 0;
  const uint8_t *__bidi_indexable s = npdf_bytes_view(__null_terminated_to_indexable(utf8), n);
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, "<");
  while (pos < n) {
    uint32_t code = w_font_code(f, npdf_utf8_next(s, n, &pos));
    if (!code && missing) ++*missing;
    npdf_buffer_printf(&b, "%04X", (unsigned)code);
  }
  npdf_buffer_puts(&b, ">");
  return npdf_buffer_take(&b);
}

double npdf_writer_font_text_width(npdf_writer *w, int font,
                                   const char *__null_terminated utf8) {
  if (!w || !utf8 || font < 1 || (size_t)font > w->font_count) return 0;
  const npdf_writer_font *f = &npdf_w_fonts(w)[font - 1];
  size_t n = strlen(utf8), pos = 0;
  const uint8_t *__bidi_indexable s = npdf_bytes_view(__null_terminated_to_indexable(utf8), n);
  double width = 0;
  while (pos < n && f->data) {
    int glyph = npdf_sfnt_glyph_index(f->data, f->size, npdf_utf8_next(s, n, &pos));
    width += npdf_font_advance(f->data, f->size, (uint32_t)glyph);
  }
  return width / f->metrics.units_per_em;
}

int npdf_writer_set_form_font(npdf_writer *w, int font) {
  if (!w || font < 0 || (size_t)font > w->font_count) return 0;
  if (font && !npdf_w_fonts(w)[font - 1].unicode) return 0;
  w->form_font = font;
  return 1;
}

int npdf_writer_form_font(const npdf_writer *w) { return w ? w->form_font : 0; }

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

/* A name object. */
static void w_name(npdf_writer *w, const char *__null_terminated _Nullable name) {
  w_bytes(w, "/", 1);
  if (!name) return;
  for (const char *p = name; *p; ++p) {
    const char one = *p;
    unsigned char c = (unsigned char)one;
    if (c > 32 && c < 127 && !strchr("#()<>[]{}/%", c))
      w_bytes(w, &one, 1);
    else
      w_printf(w, "#%02X", c);
  }
}

/* The font's name; a subset has a tag that depends on its characters. */
static void w_font_name(npdf_writer *w, const npdf_writer_font *f, int subset) {
  uint32_t hash = 2166136261u;
  if (!subset) {
    w_name(w, f->name);
    return;
  }
  for (size_t i = 0; f->glyphs && i < f->glyph_count; ++i)
    hash = (hash ^ f->glyphs[i].unicode) * 16777619u;
  char tag[8];
  for (size_t i = 0; i < 6; ++i, hash /= 26) tag[i] = (char)('A' + hash % 26);
  tag[6] = '+';
  tag[7] = 0;
  w_bytes(w, "/", 1);
  w_bytes(w, tag, 7);
  size_t slash = w->size;
  w_name(w, f->name);
  /* drop the second slash */
  uint8_t *__bidi_indexable d = npdf_w_data(w);
  for (size_t i = slash; i + 1 < w->size; ++i) d[i] = d[i + 1];
  if (w->size > slash) --w->size;
}

/* A compressed stream; `extra` and a nonzero /Length1 go into its dictionary. */
static int w_stream(npdf_writer *w, const uint8_t *__counted_by(size) data, size_t size,
                    const char *__null_terminated extra, size_t length1) {
  npdf_flate_out packed = {0};
  int ok = npdf_flate_deflate(data, size, &packed) && packed.data;
  if (ok && packed.data) {
    w_printf(w, "<< /Filter /FlateDecode /Length %zu%s", packed.size, extra);
    if (length1) w_printf(w, " /Length1 %zu", length1);
    ok = w_bytes(w, " >>\nstream\n", 11) &&
         w_bytes(w, packed.data, packed.size) &&
         w_bytes(w, "\nendstream\nendobj\n", 18);
  }
  free(_Take(packed.data));
  return ok;
}

/* ToUnicode CMap of a Unicode font. */
__unsafe static int w_to_unicode(npdf_writer *w, const npdf_writer_font *f) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b,
      "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
      "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
      "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
      "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
  for (size_t i = 1; f->glyphs && i < f->glyph_count; ++i) {
    size_t left = f->glyph_count - i;
    if (i % 100 == 1)
      npdf_buffer_printf(&b, "%zu beginbfchar\n", left < 100 ? left : 100);
    uint32_t c = f->glyphs[i].unicode;
    if (c < 0x10000)
      npdf_buffer_printf(&b, "<%04zX> <%04X>\n", i, (unsigned)c);
    else
      npdf_buffer_printf(&b, "<%04zX> <%04X%04X>\n", i,
                         (unsigned)(0xd800 + ((c - 0x10000) >> 10)),
                         (unsigned)(0xdc00 + (c & 0x3ff)));
    if (i % 100 == 0 || left == 1) npdf_buffer_puts(&b, "endbfchar\n");
  }
  npdf_buffer_puts(&b, "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
  int ok = !b.failed && w_stream(w, npdf_bytes_view(b.data, b.size), b.size, "", 0);
  free(b.data);
  return ok;
}

/* Codes 128-159 of WinAnsiEncoding; the others are their Unicode character. */
static const uint16_t w_winansi_128[32] = {
    0x20ac, 0x2022, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x2022, 0x017d, 0x2022,
    0x2022, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x2022, 0x017e, 0x0178};

/* The glyph a WinAnsi code shows, 0 if the font has none. */
static int w_winansi_glyph(const npdf_writer_font *f, uint32_t code, uint32_t *unicode) {
  *unicode = code == 127 ? 0x2022 : code >= 128 && code < 160 ? w_winansi_128[code - 128] : code;
  if (!f->data) return 0;
  int glyph = npdf_sfnt_glyph_index(f->data, f->size, *unicode);
  if (!glyph) glyph = npdf_sfnt_glyph_index(f->data, f->size, NPDF_SFNT_RAW_CODE_BASE + code);
  return glyph;
}

/* The font program: a subset, or all of a CFF font for WinAnsi text. */
static int w_font_file(npdf_writer *w, const npdf_writer_font *f) {
  if (!f->data) return 0;
  if (!f->unicode && f->metrics.is_cff)
    return w_stream(w, f->data, f->size, " /Subtype /OpenType", 0);
  size_t cap = f->unicode ? (f->glyph_count ? f->glyph_count : 1) : 225, count = 1;
  uint16_t *_Owned _Nullable glyphs = (uint16_t *)calloc(cap, sizeof(uint16_t));
  uint16_t *_Owned _Nullable chars = (uint16_t *)calloc(cap, sizeof(uint16_t));
  npdf_sfnt_blob subset = {0};
  int ok = glyphs && chars;
  if (ok && glyphs && f->unicode) {
    for (; count < cap && f->glyphs; ++count) glyphs[count] = f->glyphs[count].glyph;
    ok = npdf_font_subset(f->data, f->size, glyphs, NULL, count, &subset);
  } else if (ok && glyphs && chars) {
    for (uint32_t code = 32; code < 256; ++code) {
      uint32_t unicode;
      int glyph = w_winansi_glyph(f, code, &unicode);
      if (glyph <= 0 || !npdf_font_can_subset(f->data, f->size, (uint32_t)glyph)) continue;
      size_t at = count;
      while (at > 1 && chars[at - 1] >= unicode) --at;
      if (at < count && chars[at] == unicode) continue;
      for (size_t i = count; i > at; --i) {
        chars[i] = chars[i - 1];
        glyphs[i] = glyphs[i - 1];
      }
      chars[at] = (uint16_t)unicode;
      glyphs[at] = (uint16_t)glyph;
      ++count;
    }
    uint16_t *__bidi_indexable used = glyphs, *__bidi_indexable names = chars;
    ok = npdf_font_subset(f->data, f->size, used, names, count, &subset);
  }
  if (ok && subset.data) {
    int cff = f->metrics.is_cff;
    ok = w_stream(w, subset.data, subset.size, cff ? " /Subtype /CIDFontType0C" : "",
                  cff ? 0 : subset.size);
  }
  free(_Take(subset.data));
  free(glyphs);
  free(chars);
  return ok;
}

/* Number of objects of the fonts before font i. */
static size_t w_font_objects_before(npdf_writer *w, size_t i) {
  size_t n = 0;
  for (size_t k = 0; k < i; ++k) n += w_font_object_count(&npdf_w_fonts(w)[k]);
  return n;
}

/* Write a font as objects `first`, first + 1, ...: the font, its descriptor and
 * its program; for a Unicode font also the CIDFont and the ToUnicode CMap. */
static int w_font_objects(npdf_writer *w, const npdf_writer_font *f, size_t first,
                          size_t base, size_t *__counted_by(W_FONT_OBJECTS) offsets) {
  const npdf_font_metrics *m = &f->metrics;
  int subset = f->unicode || !m->is_cff;
  if (!f->data) return 0;
  offsets[0] = base + w->size;
  w_printf(w, "%zu 0 obj\n<< /Type /Font /BaseFont ", first);
  w_font_name(w, f, subset);
  if (f->unicode) {
    w_printf(w, " /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [%zu 0 R] "
                "/ToUnicode %zu 0 R >>\nendobj\n", first + 3, first + 4);
  } else {
    w_printf(w, " /Subtype /%s /Encoding /WinAnsiEncoding /FontDescriptor %zu 0 R "
                "/FirstChar 32 /LastChar 255 /Widths [",
             m->is_cff ? "Type1" : "TrueType", first + 1);
    for (uint32_t code = 32; code < 256; ++code) {
      uint32_t unicode;
      int glyph = w_winansi_glyph(f, code, &unicode);
      w_printf(w, "%.5g ", npdf_font_advance(f->data, f->size, (uint32_t)glyph) *
                               1000.0 / m->units_per_em);
    }
    w_printf(w, "] >>\nendobj\n");
  }

  offsets[1] = base + w->size;
  w_printf(w, "%zu 0 obj\n<< /Type /FontDescriptor /FontName ", first + 1);
  w_font_name(w, f, subset);
  w_printf(w, " /Flags %d /FontBBox [%d %d %d %d] /ItalicAngle %g /Ascent %d "
              "/Descent %d /CapHeight %d /StemV 80 /FontFile%d %zu 0 R >>\nendobj\n",
           (f->unicode ? 4 : 32) + (m->italic_angle != 0 ? 64 : 0), m->bbox[0],
           m->bbox[1], m->bbox[2], m->bbox[3], m->italic_angle, m->ascent,
           m->descent, m->cap_height, m->is_cff ? 3 : 2, first + 2);

  offsets[2] = base + w->size;
  w_printf(w, "%zu 0 obj\n", first + 2);
  if (!w_font_file(w, f)) return 0;
  if (!f->unicode) return 1;

  offsets[3] = base + w->size;
  w_printf(w, "%zu 0 obj\n<< /Type /Font /Subtype /CIDFontType%d /BaseFont ",
           first + 3, m->is_cff ? 0 : 2);
  w_font_name(w, f, subset);
  w_printf(w, " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) "
              "/Supplement 0 >> /FontDescriptor %zu 0 R%s /DW 1000 /W [0 [",
           first + 1, m->is_cff ? "" : " /CIDToGIDMap /Identity");
  for (size_t i = 0; i < (f->glyph_count ? f->glyph_count : 1); ++i) {
    uint32_t glyph = f->glyphs && i < f->glyph_cap ? f->glyphs[i].glyph : 0;
    w_printf(w, "%.5g ", npdf_font_advance(f->data, f->size, glyph) * 1000.0 /
                             m->units_per_em);
  }
  w_printf(w, "]] >>\nendobj\n");
  offsets[4] = base + w->size;
  w_printf(w, "%zu 0 obj\n", first + 4);
  return w_to_unicode(w, f);
}

int npdf_writer_set_pdfa(npdf_writer *w, int part, char conformance) {
  if (!w || w->has_existing || part < 2 || part > 4 ||
      (part == 4 ? conformance != 0 : conformance != 'B' && conformance != 'U'))
    return 0;
  w->pdfa_part = part;
  w->pdfa_level = conformance;
  return 1;
}

__unsafe static void w_buffer_free(npdf_buffer *b) { free(b->data); }
static const uint8_t *__bidi_indexable w_buffer_view(const npdf_buffer *b) {
  __unsafe { return npdf_bytes_view(b->data, b->size); }
}

/* The XMP metadata as object `num` and the sRGB profile as the next. */
static int w_pdfa_objects(npdf_writer *w, size_t num, size_t *metadata, size_t *profile) {
  npdf_xmp xmp = {0};
  xmp.pdfa_part = w->pdfa_part;
  xmp.pdfa_conformance[0] = w->pdfa_level;
  int ok = npdf_xmp_set(&xmp, NPDF_XMP_TITLE, w->title) && npdf_xmp_set(&xmp, NPDF_XMP_AUTHOR, w->author) &&
           npdf_xmp_set(&xmp, NPDF_XMP_PRODUCER, "npdf");
  char *_Nullable _Owned __null_terminated text = NULL;
  if (ok) text = npdf_xmp_build(&xmp);
  npdf_xmp_destroy(&xmp);
  npdf_buffer icc = {0};
  ok = text && npdf_icc_srgb(&icc) && icc.data;
  if (ok && text) {
    size_t n = strlen(text);
    *metadata = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /Metadata /Subtype /XML /Length %zu >>\nstream\n", num, n);
    w_bytes(w, __null_terminated_to_indexable(text), n);
    w_bytes(w, "\nendstream\nendobj\n", 18);
    *profile = w->size;
    w_printf(w, "%zu 0 obj\n<< /N 3 /Length %zu >>\nstream\n", num + 1, icc.size);
    __unsafe { w_bytes(w, npdf_bytes_view(icc.data, icc.size), icc.size); }
    w_bytes(w, "\nendstream\nendobj\n", 18);
  }
  w_buffer_free(&icc);
  free(text);
  return ok;
}

__unsafe int npdf_writer_write(npdf_writer *w, uint8_t *_Owned _Nullable *out_data, size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!w || w->page_count == 0) return 0;

  size_t F = w->font_count;
  size_t P = w->page_count;
  size_t font_objs = w_font_objects_before(w, F);
  size_t info_obj;
  {
    size_t p_objs;
    if (!npdf_size_mul(2, P, &p_objs) ||
        !npdf_size_add(font_objs, p_objs, &info_obj) ||
        !npdf_size_add(info_obj, 2, &info_obj) ||
        !npdf_size_add(info_obj, 1, &info_obj)) {
      return 0;
    }
  }
  /* PDF/A-4 has no information dictionary: the metadata takes its place. */
  const int has_info = w->pdfa_part != 4;
  const size_t metadata_obj = info_obj + (has_info ? 1 : 0);
  size_t total_objs = w->pdfa_part ? metadata_obj + 1 : info_obj;
  /* offsets for xref (objects 1..info_obj) */
  size_t obytes;
  if (!npdf_size_mul(total_objs, sizeof(size_t), &obytes)) {
    return 0;
  }
  size_t *offsets = (size_t *)malloc(obytes);
  if (!offsets) return 0;

  w->size = 0;
  w_bytes(w, has_info ? "%PDF-1.7\n" : "%PDF-2.0\n", 9);
  if (w->pdfa_part) w_bytes(w, "%\xE2\xE3\xCF\xD3\n", 6);

  /* 1: catalog */
  offsets[0] = w->size;
  w_printf(w, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R");
  if (w->pdfa_part)
    w_printf(w,
             " /Metadata %zu 0 R /OutputIntents [<< /Type /OutputIntent /S /GTS_PDFA1 "
             "/OutputConditionIdentifier (sRGB) /Info (sRGB) /DestOutputProfile %zu 0 R >>]",
             metadata_obj, metadata_obj + 1);
  w_printf(w, " >>\nendobj\n");

  /* 2: pages */
  offsets[1] = w->size;
  w_printf(w, "2 0 obj\n<< /Type /Pages /Kids [");
  for (size_t i = 0; i < P; ++i) {
    w_printf(w, "%zu 0 R ", 3 + font_objs + 2 * i);
  }
  w_printf(w, "] /Count %zu >>\nendobj\n", P);

  for (size_t i = 0; i < F; ++i) {
    size_t before = w_font_objects_before(w, i);
    size_t at[W_FONT_OBJECTS] = {0};
    if (!w_font_objects(w, &npdf_w_fonts(w)[i], 3 + before, 0, at)) {
      free(offsets);
      return 0;
    }
    for (size_t k = 0; k < w_font_object_count(&npdf_w_fonts(w)[i]); ++k)
      offsets[2 + before + k] = at[k];
  }

  /* pages + content streams */
  for (size_t i = 0; i < P; ++i) {
    size_t page_obj = 3 + font_objs + 2 * i;
    size_t content_obj = page_obj + 1;
    const npdf_writer_page *p = &npdf_w_pages(w)[i];

    offsets[page_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Type /Page /Parent 2 0 R "
                "/MediaBox [0 0 %g %g] /Contents %zu 0 R", page_obj, p->width,
             p->height, content_obj);
    if (F > 0) {
      w_bytes(w, " /Resources << /Font <<", 23);
      for (size_t f = 0; f < F; ++f) {
        w_printf(w, " /F%zu %zu 0 R", f + 1, 3 + w_font_objects_before(w, f));
      }
      w_bytes(w, " >> >>", 6);
    } else {
      w_printf(w, " /Resources << >>");
    }
    w_bytes(w, " >>\nendobj\n", 11);

    offsets[content_obj - 1] = w->size;
    w_printf(w, "%zu 0 obj\n<< /Length %zu >>\nstream\n", content_obj,
             p->content_len);
    if (p->content_len > 0) {
      w_bytes(w, p->content, p->content_len);
    }
    w_bytes(w, "\nendstream\nendobj\n", 18);
  }

  /* info (last object) */
  char info[40] = {0};
  if (has_info) {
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
    snprintf(info, sizeof(info), " /Info %zu 0 R", info_obj);
  }

  char id[80] = {0};
  if (w->pdfa_part) {
    if (!w_pdfa_objects(w, metadata_obj, &offsets[metadata_obj - 1], &offsets[metadata_obj])) {
      free(offsets);
      return 0;
    }
    uint8_t hash[32];
    char hex[33] = {0};
    nc_sha256(npdf_w_data(w), w->size, hash);
    for (int i = 0; i < 16; ++i) snprintf(hex + 2 * i, 3, "%02X", hash[i]);
    snprintf(id, sizeof(id), " /ID [<%s> <%s>]", hex, hex);
  }

  size_t first_xref = w->size;
  w_printf(w, "xref\n0 %zu\n", total_objs + 1);
  w_printf(w, "0000000000 65535 f \n");
  for (size_t i = 0; i < total_objs; ++i) {
    w_printf(w, "%010zu 00000 n \n", offsets[i]);
  }
  w_printf(w, "trailer\n<< /Size %zu /Root 1 0 R%s%s >>\n",
           total_objs + 1, info, id);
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

int npdf_writer_load_existing(npdf_writer *w, const uint8_t *__counted_by(size) data,
                              size_t size) {
  return npdf_writer_load_existing_password(w, data, size, "");
}

int npdf_writer_open_revision(npdf_writer *w, const uint8_t *__counted_by(size) data, size_t size,
                              npdf_document_out *out) {
  if (!w->encrypted) return npdf_document_open(data, size, out);
  npdf_security known = w->security;
  return npdf_document_open_secured(data, size, "", &known, out);
}

/* Load a file whose index had to be made anew: an update would point readers to the old
 * one, so take a sound copy as the base. Refuses signed files, like npdf_shrink. */
static int w_load_rewritten(npdf_writer *w, const uint8_t *__counted_by(size) data, size_t size,
                            const char *__null_terminated password) {
  npdf_shrink_options options = {0};
  options.keep_streams = options.keep_fonts = 1;
  uint8_t *__single _Owned _Nullable sound = NULL;
  size_t sound_size = 0;
  int ok = npdf_shrink_password(data, size, password, &options, &sound, &sound_size, NULL);
  w->rewritten = ok; /* before loading, so that this happens once */
  if (!sound) return 0;
  if (ok)
    ok = npdf_writer_load_existing_password(w, npdf_bytes_view(sound, sound_size), sound_size,
                                            password);
  free(sound);
  w->rewritten = ok;
  return ok;
}

int npdf_writer_is_rewritten(const npdf_writer *w) { return w && w->has_existing && w->rewritten; }

__unsafe int npdf_writer_load_existing_password(npdf_writer *w,
                                                const uint8_t *__counted_by(size) data,
                                                size_t size,
                                                const char *__null_terminated password) {
  if (!w || !data || size < 20 || w->has_existing || w->page_count > 0) {
    return 0;
  }

  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  if (!npdf_document_open_password(data, size, password, &_doc_out)) return 0;
  doc = _doc_out.doc;
  if (npdf_document_is_encrypted(doc)) { /* and not with this password */
    npdf_document_close(doc);
    return 0;
  }
  size_t xref_off = 0;
  if (npdf_document_is_repaired(doc) == 2 || npdf_memcmp_bytes(data, "%PDF-", 5) != 0 ||
      !w_find_startxref(data, size, &xref_off)) {
    npdf_document_close(doc);
    return !w->rewritten && w_load_rewritten(w, data, size, password);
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
  const npdf_value *info = npdf_value_dict_get_const(&trailer, "Info");
  if (!info || info->kind != NPDF_VALUE_REFERENCE ||
      !w_ref_to_u32(info, &w->existing_info_obj, &w->existing_info_gen))
    w->existing_info_obj = 0;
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
  if (ok && npdf_document_has_encryption(doc)) {
    const npdf_value *encrypt = npdf_value_dict_get_const(&trailer, "Encrypt");
    ok = encrypt && npdf_value_copy(&w->encrypt, encrypt);
    w->security = *npdf_document_security(doc);
    w->encrypted = ok;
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

/* The entries of a dictionary without those that sign_patch() and the signature
 * itself need as they are. */
static int w_signature_rest(const npdf_value *dict, npdf_value *rest) {
  npdf_value_set_dict(rest);
  size_t n = npdf_value_dict_length(dict);
  const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(dict);
  for (size_t i = 0; i < n && e; ++i) {
    const char *_Nullable __null_terminated key = NULL;
    __unsafe { key = e[i].key; }
    if (!key || strcmp(key, "ByteRange") == 0 || strcmp(key, "Contents") == 0) continue;
    npdf_value copy;
    npdf_value_init(&copy);
    int ok = npdf_value_copy(&copy, &e[i].value) && npdf_value_dict_set(rest, key, &copy);
    npdf_value_destroy(&copy);
    if (!ok) return 0;
  }
  return 1;
}

/* Where "/ByteRange [...] /Contents <...>" is in an object, both parts being the
 * room for a signature. Returns its length, or 0. */
static size_t w_signature_room(const uint8_t *__counted_by(size) d, size_t size, size_t *at) {
  static const char kRange[] = "/ByteRange [", kContents[] = "] /Contents <";
  size_t i = 0;
  while (i + sizeof(kRange) <= size && npdf_memcmp_bytes(d + i, kRange, sizeof(kRange) - 1) != 0)
    ++i;
  if (i + sizeof(kRange) > size) return 0;
  size_t k = i + sizeof(kRange) - 1;
  while (k < size && ((d[k] >= '0' && d[k] <= '9') || d[k] == ' ')) ++k;
  if (size - k < sizeof(kContents) ||
      npdf_memcmp_bytes(d + k, kContents, sizeof(kContents) - 1) != 0)
    return 0;
  k += sizeof(kContents) - 1;
  while (k < size && d[k] != '>') ++k;
  if (k == size) return 0;
  *at = i;
  return k + 1 - i;
}

static int w_put_stream(npdf_buffer *b, npdf_value *dict, const uint8_t *__counted_by(size) data,
                        size_t size) {
  npdf_value length;
  npdf_value_init(&length);
  npdf_value_set_integer(&length, (int64_t)size);
  int ok = npdf_value_dict_set(dict, "Length", &length) && npdf_value_serialize(dict, b);
  npdf_value_destroy(&length);
  npdf_buffer_puts(b, "\nstream\n");
  npdf_buffer_append(b, data, size);
  npdf_buffer_puts(b, "\nendstream");
  return ok;
}

/* One object's value, encrypted. `raw` is how it was written. */
static int w_encrypt_value(const npdf_security *sec, npdf_buffer *b, npdf_value *v, uint32_t num,
                           uint16_t gen, const uint8_t *__counted_by(raw_size) raw,
                           size_t raw_size) {
  if (v->kind == NPDF_VALUE_STREAM) {
    npdf_value dict;
    npdf_value_init(&dict);
    const npdf_value *original = npdf_value_stream_dict_const(v);
    int ok = original && npdf_value_copy(&dict, original);
    char filter[32];
    int secret = ok && npdf_security_stream_filter(sec, &dict, filter);
    ok = ok && npdf_security_encrypt_strings(sec, &dict, num, gen);
    size_t n = npdf_value_stream_size(v), size = 0;
    const uint8_t *__bidi_indexable data = npdf_bytes_view(npdf_value_stream_data(v), n);
    if (secret) {
      uint8_t *__single _Owned _Nullable out = NULL;
      ok = ok && npdf_security_encrypt(sec, data, n, num, gen, filter, 0, &out, &size);
      if (out) {
        ok = ok && w_put_stream(b, &dict, npdf_bytes_view(out, size), size);
      } else {
        ok = 0;
      }
      free(_Take(out));
    } else {
      ok = ok && w_put_stream(b, &dict, data, n);
    }
    npdf_value_destroy(&dict);
    return ok;
  }
  size_t at = 0, room = 0;
  if (v->kind == NPDF_VALUE_DICT && npdf_value_dict_get_const(v, "ByteRange"))
    room = w_signature_room(raw, raw_size, &at);
  if (!room) return npdf_security_encrypt_strings(sec, v, num, gen) && npdf_value_serialize(v, b);
  npdf_value rest;
  npdf_value_init(&rest);
  npdf_buffer text = {0};
  int ok = w_signature_rest(v, &rest) && npdf_security_encrypt_strings(sec, &rest, num, gen) &&
           npdf_value_serialize(&rest, &text) && text.size >= 4;
  if (ok) {
    const uint8_t *__bidi_indexable t = w_buffer_view(&text);
    npdf_buffer_puts(b, "<<");
    npdf_buffer_append(b, raw + at, room);
    npdf_buffer_puts(b, " ");
    npdf_buffer_append(b, t + 2, text.size - 2);
  }
  w_buffer_free(&text);
  npdf_value_destroy(&rest);
  return ok;
}

/* Encrypt the objects written so far, which all lie one after the other. `moved`
 * gets the new place of each by its old one. */
static int w_encrypt_update(npdf_writer *w, npdf_imap *moved) {
  npdf_buffer b = {0};
  size_t size = w->size;
  const npdf_security sec = w->security;
  const uint8_t *__bidi_indexable d = npdf_bytes_view(w->data, size);
  uint32_t skip = w->encrypt.kind == NPDF_VALUE_REFERENCE ? w->encrypt.ref.object_number : 0;
  npdf_parser p;
  npdf_parser_init(&p, d, size);
  int ok = 1;
  while (ok && p.pos < size) {
    size_t start = p.pos;
    uint32_t num = 0, gen = 0;
    ok = npdf_parser_read_uint32_ws(&p, &num) && npdf_parser_read_uint32_ws(&p, &gen) &&
         gen <= UINT16_MAX && npdf_parser_skip_whitespace(&p) &&
         npdf_parser_consume_keyword(&p, "obj") && npdf_parser_skip_whitespace(&p);
    if (!ok) break;
    size_t body = p.pos;
    npdf_value v;
    npdf_value_init(&v);
    ok = npdf_parse_object(&p, &v);
    size_t end = p.pos;
    ok = ok && npdf_parser_skip_whitespace(&p) && npdf_parser_consume_keyword(&p, "endobj") &&
         npdf_imap_set(moved, start, b.size, 0);
    if (ok) {
      char head[40];
      snprintf(head, sizeof(head), "%u %u obj\n", num, gen);
      npdf_buffer_puts(&b, head);
      if (num == skip)
        npdf_buffer_append(&b, d + body, end - body);
      else
        ok = w_encrypt_value(&sec, &b, &v, num, (uint16_t)gen, d + body, end - body);
      npdf_buffer_puts(&b, "\nendobj\n");
    }
    npdf_value_destroy(&v);
    while (p.pos < size && (d[p.pos] == '\n' || d[p.pos] == '\0')) ++p.pos;
  }
  ok = ok && !b.failed;
  if (ok) {
    w->size = 0;
    ok = w_bytes(w, w_buffer_view(&b), b.size);
  }
  w_buffer_free(&b);
  return ok;
}

/* New places for `n` objects that w_encrypt_update moved. */
static int w_move_offsets(const npdf_imap *moved, size_t base, size_t *__counted_by(n) offsets,
                          size_t n) {
  for (size_t i = 0; i < n; ++i) {
    const npdf_imap_entry *e = npdf_imap_get(moved, offsets[i] - base);
    if (!e) return 0;
    offsets[i] = base + (size_t)e->v0;
  }
  return 1;
}

__unsafe int npdf_writer_write_incremental(npdf_writer *w, uint8_t *_Owned _Nullable *out_data,
                                  size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!w || !w->has_existing || (w->page_count == 0 && w->object_count == 0)) return 0;

  size_t P = w->page_count;
  size_t F = w->font_count;
  /* Fonts get numbers after the pages' ones unless they have some already;
   * without pages, only the latter are in use. */
  size_t new_font_objs = 0;
  for (size_t i = 0; i < F && P > 0; ++i) {
    const npdf_writer_font *f = &npdf_w_fonts(w)[i];
    if (!f->reserved) new_font_objs += w_font_object_count(f);
  }
  size_t new_page_objs, new_total;
  if (!npdf_size_mul(2, P, &new_page_objs) ||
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
  for (size_t i = 0; i < F && P > 0; ++i) {
    if (npdf_w_fonts(w)[i].reserved) continue;
    size_t at[W_FONT_OBJECTS] = {0};
    npdf_w_fonts(w)[i].written = new_objs[obj_idx];
    if (!w_font_objects(w, &npdf_w_fonts(w)[i], new_objs[obj_idx], base, at)) {
      free(new_objs);
      free(offsets);
      free(page_objs);
      free(obj_offsets);
      return 0;
    }
    for (size_t k = 0; k < w_font_object_count(&npdf_w_fonts(w)[i]); ++k)
      offsets[obj_idx++] = at[k];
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
        const npdf_writer_font *font = &npdf_w_fonts(w)[f];
        w_printf(w, " /F%zu %u 0 R", f + 1, font->reserved ? font->reserved : font->written);
      }
      w_bytes(w, " >> >>", 6);
    } else {
      w_printf(w, " /Resources << >>");
    }
    w_bytes(w, " >>\nendobj\n", 11);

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

  for (size_t i = 0; i < F; ++i) {
    npdf_writer_font *f = &npdf_w_fonts(w)[i];
    if (f->reserved && !w_font_objects(w, f, f->reserved, base, f->offsets)) {
      free(new_objs);
      free(offsets);
      free(page_objs);
      free(obj_offsets);
      return 0;
    }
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

  if (w->encrypted) {
    npdf_imap moved;
    npdf_imap_init(&moved);
    int ok = w_encrypt_update(w, &moved) &&
             w_move_offsets(&moved, base, NPDF_VIEW(size_t *, offsets, new_total), new_total) &&
             w_move_offsets(&moved, base, NPDF_VIEW(size_t *, obj_offsets, w->object_count),
                            w->object_count) &&
             (P == 0 || w_move_offsets(&moved, base, &pages_offset, 1));
    for (size_t i = 0; ok && i < F; ++i) {
      npdf_writer_font *f = &npdf_w_fonts(w)[i];
      if (f->reserved) ok = w_move_offsets(&moved, base, f->offsets, w_font_object_count(f));
    }
    npdf_imap_destroy(&moved);
    if (!ok) {
      free(new_objs);
      free(offsets);
      free(page_objs);
      free(obj_offsets);
      return 0;
    }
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
  for (size_t i = 0; i < F; ++i) {
    const npdf_writer_font *f = &npdf_w_fonts(w)[i];
    if (!f->reserved) continue;
    w_printf(w, "%u %zu\n", f->reserved, w_font_object_count(f));
    for (size_t k = 0; k < w_font_object_count(f); ++k)
      w_printf(w, "%010zu 00000 n \n", f->offsets[k]);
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
  if (w->existing_info_obj)
    w_printf(w, " /Info %u %u R", w->existing_info_obj, w->existing_info_gen);
  if (w->encrypted) {
    npdf_buffer entry = {0};
    int ok = npdf_value_serialize(&w->encrypt, &entry) && !entry.failed &&
             w_bytes(w, " /Encrypt ", 10) &&
             w_bytes(w, w_buffer_view(&entry), entry.size);
    w_buffer_free(&entry);
    if (!ok) {
      free(new_objs);
      free(offsets);
      free(page_objs);
      free(obj_offsets);
      return 0;
    }
  }
  if (w->encrypted || w->doc_id1_len > 0 || w->doc_id2_len > 0) {
    w_bytes(w, " /ID [", 6);
    if (w->encrypted) /* exactly as it was, since the key may depend on it */
      w_write_hex_id(w, w->security.file_id, w->security.file_id_len);
    else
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
