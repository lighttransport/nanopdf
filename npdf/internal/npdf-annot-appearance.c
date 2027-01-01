/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-appearance.c — see npdf-annot-appearance.h
 */
#include "npdf-annot-appearance.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-font.h"
#include "npdf-object.h"

#define MAX_PARENTS 32
#define MAX_TEXT 20000
#define MAX_POINTS 4096
#define PI 3.14159265358979323846

#define FF_MULTILINE (1u << 12)
#define FF_PASSWORD (1u << 13)
#define FF_RADIO (1u << 15)
#define FF_PUSHBUTTON (1u << 16)
#define FF_COMBO (1u << 17)
#define FF_COMB (1u << 24)

/* Formatted output; every number goes through num(). */
#define EMIT(b, ...)                                                     \
  do {                                                                   \
    char _emit[160];                                                     \
    int _emit_n = snprintf(_emit, sizeof(_emit), __VA_ARGS__);           \
    if (_emit_n < 0) {                                                   \
      (b)->failed = 1;                                                   \
    } else {                                                             \
      size_t _emit_used = (size_t)_emit_n < sizeof(_emit)                \
                              ? (size_t)_emit_n : sizeof(_emit) - 1;     \
      if (!npdf_buffer_append((b), _emit, _emit_used)) (b)->failed = 1;  \
    }                                                                    \
  } while (0)

static double num(double v) {
  if (!isfinite(v)) return 0;
  return v > 1e6 ? 1e6 : v < -1e6 ? -1e6 : v;
}

/* ---- dictionary access ---- */

static int get(npdf_document *doc, const npdf_value *dict,
               const char *__null_terminated key, npdf_value *out) {
  npdf_value_init(out);
  if (dict->kind != NPDF_VALUE_DICT) return 0;
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  return v && npdf_resolve_copy(doc, v, out) && out->kind != NPDF_VALUE_NULL;
}

/* Like get(), but looks in the /Parent fields too. */
static int get_inherited(npdf_document *doc, const npdf_value *annot,
                         const char *__null_terminated key, npdf_value *out) {
  if (get(doc, annot, key, out)) return 1;
  npdf_value node;
  int found = 0, more = get(doc, annot, "Parent", &node);
  for (int i = 0; more && !found && i < MAX_PARENTS; ++i) {
    npdf_value_destroy(out);
    found = get(doc, &node, key, out);
    if (!found) {
      npdf_value up;
      more = get(doc, &node, "Parent", &up);
      npdf_value_destroy(&node);
      npdf_value_move(&node, &up);
    }
  }
  npdf_value_destroy(&node);
  return found;
}

static double get_number(npdf_document *doc, const npdf_value *annot,
                         const char *__null_terminated key, double fallback) {
  npdf_value v;
  double n = fallback;
  if (get_inherited(doc, annot, key, &v) && v.kind == NPDF_VALUE_NUMBER)
    n = npdf_value_as_real(&v);
  npdf_value_destroy(&v);
  return isfinite(n) ? n : fallback;
}

static uint32_t get_flags(npdf_document *doc, const npdf_value *annot,
                          const char *__null_terminated key) {
  double n = get_number(doc, annot, key, 0);
  return n >= 0 && n <= 4294967295.0 ? (uint32_t)n : 0;
}

/* Copy a name into a buffer; returns 0 if it is missing or does not fit. */
static int name_of(const npdf_value *v, char *__counted_by(size) out,
                   size_t size) {
  if (size) out[0] = 0;
  if (v->kind != NPDF_VALUE_NAME) return 0;
  const char *_Nullable __null_terminated s = npdf_value_name(v);
  if (!s) return 0;
  size_t n = strlen(s);
  if (!n || n >= size) return 0;
  npdf_memcpy_bytes(out, __null_terminated_to_indexable(s), n);
  out[n] = 0;
  return 1;
}

static int get_name(npdf_document *doc, const npdf_value *dict,
                    const char *__null_terminated key,
                    char *__counted_by(size) out, size_t size) {
  npdf_value v;
  if (size) out[0] = 0;
  int ok = get(doc, dict, key, &v) && name_of(&v, out, size);
  npdf_value_destroy(&v);
  return ok;
}

static int same(const char *__counted_by(n) a, size_t n,
                const char *__null_terminated b) {
  size_t len = strlen(b);
  return len < n &&
         npdf_memcmp_bytes(a, __null_terminated_to_indexable(b), len) == 0 &&
         a[len] == 0;
}
#define IS(buf, text) same(buf, sizeof(buf), text)

static size_t numbers_of(npdf_document *doc, const npdf_value *array,
                         double *__counted_by(max) out, size_t max) {
  if (array->kind != NPDF_VALUE_ARRAY) return 0;
  size_t n = npdf_value_array_length(array);
  if (n > max) n = max;
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *item = npdf_value_array_get_const(array, i);
    npdf_value v;
    npdf_value_init(&v);
    out[i] = 0;
    if (item && npdf_resolve_copy(doc, item, &v) && v.kind == NPDF_VALUE_NUMBER)
      out[i] = num(npdf_value_as_real(&v));
    npdf_value_destroy(&v);
  }
  return n;
}

size_t npdf_annot_numbers(npdf_document *doc, const npdf_value *dict,
                          const char *__null_terminated key,
                          double *__counted_by(max) out, size_t max) {
  npdf_value v;
  size_t n = get(doc, dict, key, &v) ? numbers_of(doc, &v, out, max) : 0;
  npdf_value_destroy(&v);
  return n;
}

void npdf_annot_acroform(npdf_document *doc, npdf_value *out) {
  npdf_value_init(out);
  uint32_t root = npdf_document_root_object(doc);
  if (!root) return;
  npdf_resolved_object ro;
  npdf_document_load_object(doc, root, 0, &ro);
  if (ro.success) get(doc, &ro.value, "AcroForm", out);
  npdf_resolved_object_destroy(&ro);
}

int npdf_annot_field_type(npdf_document *doc, const npdf_value *annot,
                          char type[8]) {
  npdf_value v;
  int ok = get_inherited(doc, annot, "FT", &v) && name_of(&v, type, 8);
  if (!ok) type[0] = 0;
  npdf_value_destroy(&v);
  return ok;
}

/* ---- graphics ---- */

typedef struct {
  double x0, y0, x1, y1;
} box;

static void emit_components(npdf_buffer *b, const double *__counted_by(n) c,
                            size_t n, int stroke) {
  for (size_t i = 0; i < n; ++i) EMIT(b, "%.4f ", c[i]);
  if (n == 1)
    npdf_buffer_puts(b, stroke ? "G\n" : "g\n");
  else if (n == 3)
    npdf_buffer_puts(b, stroke ? "RG\n" : "rg\n");
  else
    npdf_buffer_puts(b, stroke ? "K\n" : "k\n");
}

/* A colour operator from a /C-like array: 1, 3 or 4 components. */
static int emit_color(npdf_document *doc, const npdf_value *dict,
                      const char *__null_terminated key, int stroke,
                      npdf_buffer *b) {
  double c[4];
  size_t n = npdf_annot_numbers(doc, dict, key, c, 4);
  if (n != 1 && n != 3 && n != 4) return 0;
  emit_components(b, c, n, stroke);
  return 1;
}

static void emit_box(npdf_buffer *b, box r) {
  EMIT(b, "%.3f %.3f %.3f %.3f re\n", num(r.x0), num(r.y0), num(r.x1 - r.x0),
       num(r.y1 - r.y0));
}

static void emit_ellipse(npdf_buffer *b, box r) {
  double cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
  double rx = (r.x1 - r.x0) / 2, ry = (r.y1 - r.y0) / 2;
  double kx = rx * 0.5522847498, ky = ry * 0.5522847498;
  EMIT(b, "%.3f %.3f m\n", num(cx + rx), num(cy));
  EMIT(b, "%.3f %.3f %.3f %.3f %.3f %.3f c\n", num(cx + rx), num(cy + ky),
       num(cx + kx), num(cy + ry), num(cx), num(cy + ry));
  EMIT(b, "%.3f %.3f %.3f %.3f %.3f %.3f c\n", num(cx - kx), num(cy + ry),
       num(cx - rx), num(cy + ky), num(cx - rx), num(cy));
  EMIT(b, "%.3f %.3f %.3f %.3f %.3f %.3f c\n", num(cx - rx), num(cy - ky),
       num(cx - kx), num(cy - ry), num(cx), num(cy - ry));
  EMIT(b, "%.3f %.3f %.3f %.3f %.3f %.3f c h\n", num(cx + kx), num(cy - ry),
       num(cx + rx), num(cy - ky), num(cx + rx), num(cy));
}

static void emit_points(npdf_buffer *b, const double *__counted_by(n) p,
                        size_t n) {
  for (size_t i = 0; i + 1 < n; i += 2) {
    EMIT(b, "%.3f %.3f ", num(p[i]), num(p[i + 1]));
    npdf_buffer_puts(b, i ? "l\n" : "m\n");
  }
}

typedef struct {
  double width;
  int stated; /* the annotation has a /BS or /Border */
  char style;
} border;

static border read_border(npdf_document *doc, const npdf_value *annot) {
  border out = {1, 0, 'S'};
  npdf_value bs;
  if (get(doc, annot, "BS", &bs) && bs.kind == NPDF_VALUE_DICT) {
    char style[8];
    out.stated = 1;
    out.width = get_number(doc, &bs, "W", 1);
    if (get_name(doc, &bs, "S", style, sizeof(style))) out.style = style[0];
  } else {
    double v[3];
    size_t n = npdf_annot_numbers(doc, annot, "Border", v, 3);
    if (n) out.stated = 1;
    if (n == 3) out.width = v[2];
  }
  npdf_value_destroy(&bs);
  if (out.width < 0 || out.width > 1000) out.width = 0;
  return out;
}

static void emit_dash(npdf_document *doc, const npdf_value *annot, border bd,
                      npdf_buffer *b) {
  double d[4] = {3, 3, 0, 0};
  size_t n = 0;
  if (bd.style == 'D') {
    npdf_value bs;
    n = get(doc, annot, "BS", &bs) ? npdf_annot_numbers(doc, &bs, "D", d, 4) : 0;
    npdf_value_destroy(&bs);
    if (!n) n = 1;
  } else {
    npdf_value array;
    if (get(doc, annot, "Border", &array)) {
      const npdf_value *item = npdf_value_array_length(&array) > 3
                                   ? npdf_value_array_get_const(&array, 3)
                                   : NULL;
      if (item) n = numbers_of(doc, item, d, 4);
    }
    npdf_value_destroy(&array);
  }
  double sum = 0;
  for (size_t i = 0; i < n; ++i) sum += d[i] < 0 ? -1e9 : d[i];
  if (!n || sum <= 0) return;
  npdf_buffer_puts(b, "[");
  for (size_t i = 0; i < n; ++i) EMIT(b, "%.3f ", d[i]);
  npdf_buffer_puts(b, "] 0 d\n");
}

/* ---- text ---- */

/* For appearances that are written to a file. */
typedef struct {
  npdf_writer *_Unchecked writer;
  int font; /* of the writer, for /J; 0 = none */
  npdf_document *_Unchecked doc;
  int loaded;
  uint32_t encoding[256];                /* of the field's font, /F */
  double widths[256], plain_widths[256]; /* of /F and /H, in ems */
  int uses_plain, uses_cjk;
  size_t missing;
} stored_fonts;

typedef struct {
  double advance[256]; /* ems; negative = not measured yet */
  uint8_t plain[256];  /* to be shown in Helvetica, /H: the field's font lacks it */
  stored_fonts *_Nullable _Unchecked stored;
} code_widths;

/* The character's code in WinAnsiEncoding, 0 if it has none. */
static uint8_t win_ansi(uint32_t cp) {
  if (cp == '\t') return ' ';
  if ((cp >= 0x20 && cp < 0x7f) || (cp >= 0xa0 && cp <= 0xff))
    return (uint8_t)cp;
  switch (cp) {
    case 0x20ac: return 0x80;
    case 0x2026: return 0x85;
    case 0x2018: return 0x91;
    case 0x2019: return 0x92;
    case 0x201c: return 0x93;
    case 0x201d: return 0x94;
    case 0x2022: return 0x95;
    case 0x2013: return 0x96;
    case 0x2014: return 0x97;
    case 0x2122: return 0x99;
    default: return 0;
  }
}

/* Strings of our own, viewed as other code needs them. */
static const uint8_t *__bidi_indexable string_bytes(
    const char *__null_terminated s, size_t n) {
  static const uint8_t empty[1] = {0};
  if (!n) return empty;
  return npdf_bytes_view(__null_terminated_to_indexable(s), n);
}
static double parse_number(const char *__counted_by(64) word) {
  char buf[65] = {0};
  for (size_t i = 0; i < 64 && word[i]; ++i) buf[i] = word[i];
  return strtod(buf, NULL);
}
static const npdf_value *_Nullable entry_named(
    const npdf_value *dict, const char *__counted_by(64) name) {
  char buf[65] = {0};
  for (size_t i = 0; i < 64 && name[i]; ++i) buf[i] = name[i];
  return npdf_value_dict_get_const(dict, buf);
}

static stored_fonts *_Nullable stored_of(code_widths *w) {
  __unsafe { return w->stored; }
}
static npdf_writer *writer_of(stored_fonts *f) {
  __unsafe { return f->writer; }
}
static npdf_document *document_of(stored_fonts *f) {
  __unsafe { return f->doc; }
}

/* Characters as UTF-8. Caller frees. */
static char *_Nullable _Owned __null_terminated utf8_of(const uint32_t *__counted_by(n) s,
                                                        size_t n) {
  npdf_buffer b = {0};
  for (size_t i = 0; i < n; ++i) {
    char bytes[4];
    size_t len = npdf_utf8_encode(s[i], bytes);
    npdf_buffer_append(&b, bytes, len);
  }
  return npdf_buffer_take(&b);
}

static double advance_of(code_widths *w, uint32_t cp) {
  uint8_t code = win_ansi(cp);
  if (code) return fmax(0, w->advance[code]);
  stored_fonts *_Nullable stored = stored_of(w);
  if (!stored || !stored->font) return 1; /* CJK font: full width */
  double ems = 1;
  const uint32_t one[1] = {cp};
  char *_Owned _Nullable __null_terminated text = utf8_of(one, 1);
  if (text) ems = npdf_writer_font_text_width(writer_of(stored), stored->font, text);
  free(text);
  return isfinite(ems) && ems >= 0 && ems < 10 ? ems : 1;
}

static double width_of(code_widths *w, const uint32_t *__counted_by(n) s, size_t n) {
  double sum = 0;
  for (size_t i = 0; i < n; ++i) sum += advance_of(w, s[i]);
  return sum;
}

/* Show text at the current position, switching to the CJK font where the
 * field's font has no code. */
static char font_of(const code_widths *w, uint32_t cp) {
  uint8_t code = win_ansi(cp);
  return !code ? 'J' : w->plain[code] ? 'H' : 'F';
}

static void show(npdf_buffer *b, code_widths *w, const uint32_t *__counted_by(n) s,
                 size_t n, double size) {
  stored_fonts *_Nullable stored = stored_of(w);
  for (size_t i = 0; i < n;) {
    char font = font_of(w, s[i]);
    size_t start = i;
    while (i < n && font_of(w, s[i]) == font) ++i;
    npdf_buffer_puts(b, font == 'F' ? "/F " : font == 'H' ? "/H " : "/J ");
    EMIT(b, "%.3f Tf ", num(size));
    if (stored && font == 'H') stored->uses_plain = 1;
    if (stored && font == 'J') {
      stored->uses_cjk = 1;
      if (stored->font) {
        size_t missing = 0;
        char *_Owned _Nullable __null_terminated text = utf8_of(s + start, i - start);
        char *_Owned _Nullable __null_terminated shown = NULL;
        if (text)
          shown = npdf_writer_font_text(writer_of(stored), stored->font, text, &missing);
        npdf_buffer_puts(b, shown ? shown : "<>");
        npdf_buffer_puts(b, " Tj\n");
        stored->missing += shown ? missing : i - start;
        free(shown);
        free(text);
        continue;
      }
      stored->missing += i - start;
    }
    npdf_buffer_puts(b, "<");
    for (size_t k = start; k < i; ++k) {
      if (font != 'J')
        EMIT(b, "%02X", (unsigned)win_ansi(s[k]));
      else
        EMIT(b, "%04X", s[k] < 0x10000 ? (unsigned)s[k] : 0x3013u);
    }
    npdf_buffer_puts(b, "> Tj\n");
  }
}

typedef struct {
  size_t count;
  uint32_t *_Owned _Nullable __counted_by_or_null(count) at;
} code_points;

/* A PDF text string (or a name) as code points; line ends become '\n'. */
static void read_text(const npdf_value *v, code_points *out) {
  char *_Owned _Nullable __null_terminated utf8 = NULL;
  char name[256];
  size_t n = 0;
  if (v->kind == NPDF_VALUE_STRING) {
    n = npdf_value_string_size(v);
    utf8 = npdf_pdf_string(npdf_bytes_view(npdf_value_string_data(v), n), n);
  } else if (name_of(v, name, sizeof(name))) {
    while (n < sizeof(name) && name[n]) ++n;
    utf8 = npdf_utf8_clean((const uint8_t *)name, n);
  }
  if (!utf8) return;
  n = strlen(utf8);
  if (n > MAX_TEXT) n = MAX_TEXT;
  uint32_t *at = (uint32_t *)calloc(n + 1, sizeof(*at));
  if (at) {
    const uint8_t *__bidi_indexable p = string_bytes(utf8, n);
    size_t count = 0;
    for (size_t i = 0; i < n;) {
      uint32_t cp = p[i++];
      int extra = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : 0;
      if (extra) cp &= 0x3fu >> extra;
      for (; extra && i < n; --extra) cp = cp << 6 | (p[i++] & 0x3f);
      if (cp == '\n' && i > 1 && p[i - 2] == '\r') continue;
      if (cp == '\r') cp = '\n';
      if (cp < 0x20 && cp != '\n' && cp != '\t') continue;
      at[count++] = cp;
    }
    free(_Take(out->at));
    out->count = count;
    out->at = at;
  }
  free(utf8);
}

static void load_stored(const npdf_value *resources, stored_fonts *out) {
  npdf_font *font = (npdf_font *)calloc(1, sizeof(*font));
  if (!font) return;
  npdf_font_load(document_of(out), resources, "F", font);
  for (uint32_t i = 0; i < 256; ++i) {
    out->encoding[i] = font->encoding[i];
    out->widths[i] = npdf_font_width(font, i) / 1000;
  }
  npdf_font_destroy(font);
  npdf_font_load(document_of(out), resources, "H", font);
  for (uint32_t i = 0; i < 256; ++i) out->plain_widths[i] = npdf_font_width(font, i) / 1000;
  npdf_font_destroy(font);
  free(font);
  out->loaded = 1;
}

static void measure_text(const code_points *text, npdf_measure_code_fn *measure,
                         void *renderer, const npdf_value *resources,
                         code_widths *w) {
  const uint32_t *_Nullable __bidi_indexable s = text->at;
  stored_fonts *_Nullable stored = stored_of(w);
  if (stored && !stored->loaded) load_stored(resources, stored);
  for (size_t i = 0; s && i < text->count; ++i) {
    uint8_t code = win_ansi(s[i]);
    if (!code || w->advance[code] >= 0) continue;
    double ems = 0;
    if (stored) {
      /* An embedded font may have only the characters that the form came with. */
      uint32_t want = s[i] == '\t' ? ' ' : s[i];
      ems = stored->widths[code];
      w->plain[code] = stored->encoding[code] != want || !(ems > 0);
      if (w->plain[code]) ems = stored->plain_widths[code];
    } else {
      ems = measure(renderer, resources, "F", code);
    }
    w->advance[code] = isfinite(ems) && ems > 0 && ems < 10 ? ems : 0;
  }
}

/* The default appearance string: font, size and colour. */
typedef struct {
  char font[64];
  double size;
  double color[4];
  int components;
} text_style;

static void read_style(const npdf_value *da, text_style *out) {
  npdf_memset_bytes(out, 0, sizeof(*out));
  out->components = 1;
  if (da->kind != NPDF_VALUE_STRING) return;
  size_t n = npdf_value_string_size(da);
  if (!n) return;
  const uint8_t *__bidi_indexable p =
      npdf_bytes_view(npdf_value_string_data(da), n);
  double args[4] = {0, 0, 0, 0};
  char name[64] = {0};
  for (size_t i = 0; i < n;) {
    char word[64];
    size_t len = 0;
    while (i < n && p[i] <= ' ') ++i;
    size_t start = i;
    while (i < n && p[i] > ' ' && (i == start || p[i] != '/')) {
      if (len + 1 < sizeof(word)) word[len++] = (char)p[i];
      ++i;
    }
    word[len] = 0;
    if (!len) break;
    if (word[0] == '/') {
      npdf_memcpy_bytes(name, word + 1, len);
    } else if ((word[0] >= '0' && word[0] <= '9') || word[0] == '.' ||
               word[0] == '-' || word[0] == '+') {
      for (int k = 0; k < 3; ++k) args[k] = args[k + 1];
      args[3] = num(parse_number(word));
    } else if (IS(word, "Tf")) {
      npdf_memcpy_bytes(out->font, name, sizeof(name));
      out->size = args[3];
    } else {
      int c = IS(word, "g") ? 1 : IS(word, "rg") ? 3 : IS(word, "k") ? 4 : 0;
      if (!c) continue;
      out->components = c;
      for (int k = 0; k < c; ++k) out->color[k] = args[4 - c + k];
    }
  }
}

static void emit_style_color(npdf_buffer *b, const text_style *s, int stroke) {
  emit_components(b, s->color, (size_t)s->components, stroke);
}

static int dict_set_name(npdf_value *dict, const char *__null_terminated key,
                         const char *__null_terminated name) {
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_name(&v, name) && npdf_value_dict_set(dict, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

static int dict_set_string(npdf_value *dict, const char *__null_terminated key,
                           const char *__null_terminated text) {
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_string_literal(&v, text) &&
           npdf_value_dict_set(dict, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

/* The form's font of that name, if its codes are single bytes. */
static int form_font(npdf_document *doc, const npdf_value *acroform,
                     const char *__counted_by(64) name, npdf_value *out) {
  npdf_value dr, fonts, font;
  char subtype[16];
  int ok = 0;
  npdf_value_init(&fonts);
  if (get(doc, acroform, "DR", &dr) && get(doc, &dr, "Font", &fonts) &&
      fonts.kind == NPDF_VALUE_DICT) {
    const npdf_value *entry = entry_named(&fonts, name);
    npdf_value_init(&font);
    if (entry && npdf_resolve_copy(doc, entry, &font) &&
        font.kind == NPDF_VALUE_DICT &&
        get_name(doc, &font, "Subtype", subtype, sizeof(subtype)) &&
        !IS(subtype, "Type0") && !IS(subtype, "Type3"))
      ok = npdf_value_copy(out, entry);
    npdf_value_destroy(&font);
  }
  npdf_value_destroy(&fonts);
  npdf_value_destroy(&dr);
  return ok;
}

static int set_helvetica(npdf_value *font) {
  npdf_value_set_dict(font);
  return dict_set_name(font, "Type", "Font") && dict_set_name(font, "Subtype", "Type1") &&
         dict_set_name(font, "BaseFont", "Helvetica") &&
         dict_set_name(font, "Encoding", "WinAnsiEncoding");
}

/* /F is the field's font or Helvetica, /H Helvetica, /J a Japanese font for the rest. */
static int add_fonts(npdf_document *doc, const npdf_value *acroform,
                     const text_style *style, npdf_value *resources) {
  npdf_value fonts, f, h, j, descendant, list, info;
  npdf_value_init(&fonts);
  npdf_value_init(&h);
  npdf_value_init(&f);
  npdf_value_init(&j);
  npdf_value_init(&descendant);
  npdf_value_init(&list);
  npdf_value_init(&info);
  npdf_value_set_dict(&fonts);
  char name[64];
  npdf_memcpy_bytes(name, style->font, sizeof(name));
  name[63] = 0;
  int ok = 1, found = 0;
  if (name[0]) found = form_font(doc, acroform, name, &f);
  if (!found) {
    npdf_value_destroy(&f);
    npdf_value_init(&f);
    ok = set_helvetica(&f);
  }
  npdf_value_set_dict(&info);
  npdf_value_set_dict(&descendant);
  npdf_value_set_array(&list);
  npdf_value_set_dict(&j);
  ok = ok && dict_set_string(&info, "Registry", "Adobe") &&
       dict_set_string(&info, "Ordering", "Japan1") &&
       dict_set_name(&descendant, "Type", "Font") &&
       dict_set_name(&descendant, "Subtype", "CIDFontType0") &&
       dict_set_name(&descendant, "BaseFont", "HeiseiKakuGo-W5") &&
       npdf_value_dict_set(&descendant, "CIDSystemInfo", &info) &&
       npdf_value_array_push(&list, &descendant) &&
       dict_set_name(&j, "Type", "Font") && dict_set_name(&j, "Subtype", "Type0") &&
       dict_set_name(&j, "BaseFont", "HeiseiKakuGo-W5") &&
       dict_set_name(&j, "Encoding", "UniJIS-UCS2-H") &&
       npdf_value_dict_set(&j, "DescendantFonts", &list) &&
       set_helvetica(&h) && npdf_value_dict_set(&fonts, "F", &f) &&
       npdf_value_dict_set(&fonts, "H", &h) &&
       npdf_value_dict_set(&fonts, "J", &j) &&
       npdf_value_dict_set(resources, "Font", &fonts);
  npdf_value_destroy(&fonts);
  npdf_value_destroy(&f);
  npdf_value_destroy(&h);
  npdf_value_destroy(&j);
  npdf_value_destroy(&descendant);
  npdf_value_destroy(&list);
  npdf_value_destroy(&info);
  return ok;
}

/* Lay the text out in lines from the top of `r`; returns the line count. With
 * `draw`, lines that start below the box are left out. */
static size_t lay_out(npdf_buffer *b, code_widths *cw, const uint32_t *__counted_by(n) s, size_t n,
                      box r, double size, int align, int draw) {
  double room = (r.x1 - r.x0) / size, leading = size * 1.15;
  double y = r.y1 - size * 0.9;
  size_t lines = 0;
  for (size_t i = 0; i < n; ++lines, y -= leading) {
    size_t start = i, end = n, space = 0;
    double w = 0;
    for (; i < n && s[i] != '\n'; ++i) {
      w += advance_of(cw, s[i]);
      if (w > room && i > start && s[i] != ' ') break;
      if (s[i] == ' ') space = i + 1;
    }
    if (i < n && s[i] == '\n') {
      end = i++;
    } else if (i < n) {
      /* Break after the last space, or before a character of a CJK font. */
      if (space > start && win_ansi(s[i])) i = space;
      end = i;
    }
    if (!draw) continue;
    if (y < r.y0 - size) break;
    while (end > start && s[end - 1] == ' ') --end;
    double x = r.x0;
    double left = r.x1 - r.x0 - width_of(cw, s + start, end - start) * size;
    if (align == 1) x += left / 2;
    if (align == 2) x += left;
    EMIT(b, "1 0 0 1 %.3f %.3f Tm\n", num(x), num(y));
    show(b, cw, s + start, end - start, size);
  }
  return lines;
}

/* Text in a box: auto-sized if the style has no size. */
static void emit_text(npdf_buffer *b, code_widths *cw, const code_points *text, box r,
                      const text_style *style, int align, int multiline,
                      int comb) {
  size_t n = text->count;
  const uint32_t *_Nullable __bidi_indexable s = text->at;
  double w = r.x1 - r.x0, h = r.y1 - r.y0, size = style->size;
  if (!n || !s || w <= 0 || h <= 0) return;
  if (size < 0) size = -size;
  if (size > 1000) size = 1000;
  if (multiline) {
    if (size == 0)
      for (size = 12; size > 4; size -= 1)
        if ((double)lay_out(b, cw, s, n, r, size, align, 0) * size * 1.15 <= h) break;
  } else {
    double ems = width_of(cw, s, n);
    if (size == 0) {
      size = h * 0.67;
      if (!comb && ems > 0 && size * ems > w) size = w / ems;
      if (size < 2) size = 2;
    }
  }
  npdf_buffer_puts(b, "BT\n");
  emit_style_color(b, style, 0);
  if (multiline) {
    lay_out(b, cw, s, n, r, size, align, 1);
  } else {
    double y = r.y0 + h / 2 - size * 0.36;
    double cell = comb ? w / comb : 0;
    double x = r.x0;
    if (comb) {
      for (size_t i = 0; i < n && i < (size_t)comb; ++i) {
        double at = r.x0 + cell * ((double)i + 0.5) - advance_of(cw, s[i]) * size / 2;
        EMIT(b, "1 0 0 1 %.3f %.3f Tm\n", num(at), num(y));
        show(b, cw, s + i, 1, size);
      }
    } else {
      double left = w - width_of(cw, s, n) * size;
      if (align == 1) x += left / 2;
      if (align == 2) x += left;
      EMIT(b, "1 0 0 1 %.3f %.3f Tm\n", num(x), num(y));
      show(b, cw, s, n, size);
    }
  }
  npdf_buffer_puts(b, "ET\n");
}

/* ---- form fields ---- */

/* The mark of a check box or radio button, drawn as a shape so that it does
 * not depend on a dingbats font. `ca` is its ZapfDingbats character. */
static void emit_mark(npdf_buffer *b, int ca, box r) {
  double size = fmin(r.x1 - r.x0, r.y1 - r.y0) * 0.7;
  double x = (r.x0 + r.x1 - size) / 2, y = (r.y0 + r.y1 - size) / 2;
  static const double check[] = {0.05, 0.45, 0.17, 0.57, 0.36, 0.36,
                                 0.84, 0.95, 0.96, 0.84, 0.38, 0.08};
  static const double cross[] = {0.1, 0.22, 0.22, 0.1, 0.5, 0.38, 0.78, 0.1,
                                 0.9, 0.22, 0.62, 0.5, 0.9, 0.78, 0.78, 0.9,
                                 0.5, 0.62, 0.22, 0.9, 0.1, 0.78, 0.38, 0.5};
  static const double diamond[] = {0.5, 0, 1, 0.5, 0.5, 1, 0, 0.5};
  double p[24];
  size_t n = 0;
  if (ca == 'l') {
    box c = {x + size * 0.15, y + size * 0.15, x + size * 0.85, y + size * 0.85};
    emit_ellipse(b, c);
  } else if (ca == 'n') {
    box c = {x + size * 0.1, y + size * 0.1, x + size * 0.9, y + size * 0.9};
    emit_box(b, c);
  } else if (ca == 'u') {
    for (; n < 8; ++n) p[n] = diamond[n];
  } else if (ca == '8') {
    for (; n < 24; ++n) p[n] = cross[n];
  } else if (ca == 'H') {
    for (int i = 0; i < 10; ++i) {
      double a = PI / 2 + i * PI / 5, d = i & 1 ? 0.2 : 0.5;
      p[n++] = 0.5 + d * cos(a);
      p[n++] = 0.5 + d * sin(a);
    }
  } else {
    for (; n < 12; ++n) p[n] = check[n];
  }
  for (size_t i = 0; i + 1 < n; i += 2) {
    p[i] = x + p[i] * size;
    p[i + 1] = y + p[i + 1] * size;
  }
  if (n) emit_points(b, p, n);
  npdf_buffer_puts(b, "h f\n");
}

/* Option `i` of a choice field: its export value and what is displayed. */
static int read_option(npdf_document *doc, const npdf_value *opt, size_t i,
                       npdf_value *value, npdf_value *shown) {
  npdf_value_init(value);
  npdf_value_init(shown);
  const npdf_value *item = npdf_value_array_get_const(opt, i);
  if (!item || !npdf_resolve_copy(doc, item, value)) return 0;
  if (value->kind == NPDF_VALUE_ARRAY) {
    npdf_value pair;
    npdf_value_init(&pair);
    npdf_value_move(&pair, value);
    npdf_value_init(value);
    const npdf_value *a = npdf_value_array_get_const(&pair, 0);
    const npdf_value *d = npdf_value_array_get_const(&pair, 1);
    if (a) npdf_resolve_copy(doc, a, value);
    if (d) npdf_resolve_copy(doc, d, shown);
    npdf_value_destroy(&pair);
  } else {
    npdf_value_copy(shown, value);
  }
  return 1;
}

static int same_text(const npdf_value *a, const npdf_value *b) {
  code_points x = {0}, y = {0};
  read_text(a, &x);
  read_text(b, &y);
  int equal = x.count == y.count && x.at && y.at;
  const uint32_t *_Nullable __bidi_indexable p = x.at, *_Nullable __bidi_indexable q = y.at;
  for (size_t i = 0; equal && p && q && i < x.count; ++i)
    if (p[i] != q[i]) equal = 0;
  free(_Take(x.at));
  free(_Take(y.at));
  return equal;
}

static int is_selected(const npdf_value *v, const npdf_value *option) {
  if (v->kind != NPDF_VALUE_ARRAY) return same_text(v, option);
  size_t n = npdf_value_array_length(v);
  for (size_t i = 0; i < n && i < 256; ++i) {
    const npdf_value *item = npdf_value_array_get_const(v, i);
    if (item && same_text(item, option)) return 1;
  }
  return 0;
}

static void emit_list(npdf_document *doc, npdf_buffer *b,
                      npdf_measure_code_fn *measure, void *renderer,
                      const npdf_value *resources, code_widths *cw, const npdf_value *annot, const npdf_value *opt,
                      const npdf_value *v, box r, const text_style *style,
                      int align) {
  text_style s = *style;
  if (s.size <= 0) s.size = 12;
  double line = s.size * 1.15, y = r.y1;
  double top = get_number(doc, annot, "TI", 0);
  size_t n = npdf_value_array_length(opt);
  if (line < 0.5) return;
  for (size_t i = top > 0 && top < 1e6 ? (size_t)top : 0; i < n && y > r.y0;
       ++i, y -= line) {
    npdf_value value, shown;
    if (read_option(doc, opt, i, &value, &shown)) {
      box row = {r.x0, y - line, r.x1, y};
      if (is_selected(v, &value)) {
        npdf_buffer_puts(b, "0.6 0.75 0.86 rg\n");
        emit_box(b, row);
        npdf_buffer_puts(b, "f\n");
      }
      code_points text = {0};
      read_text(&shown, &text);
      measure_text(&text, measure, renderer, resources, cw);
      emit_text(b, cw, &text, row, &s, align, 0, 0);
      free(_Take(text.at));
    }
    npdf_value_destroy(&value);
    npdf_value_destroy(&shown);
  }
}

/* Turn a combo box's export value into the text it stands for. */
static void displayed_value(npdf_document *doc, const npdf_value *opt,
                            npdf_value *v) {
  size_t n = opt->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(opt) : 0;
  for (size_t i = 0; i < n; ++i) {
    npdf_value value, shown;
    int hit = read_option(doc, opt, i, &value, &shown) &&
              shown.kind == NPDF_VALUE_STRING && same_text(v, &value);
    if (hit) {
      npdf_value_destroy(v);
      npdf_value_move(v, &shown);
    }
    npdf_value_destroy(&value);
    npdf_value_destroy(&shown);
    if (hit) return;
  }
}

static int draw_field(npdf_document *doc, npdf_buffer *b,
                      npdf_measure_code_fn *measure, void *renderer,
                      code_widths *cw, const npdf_value *annot,
                      const npdf_value *acroform, box r, npdf_value *resources) {
  char type[8];
  if (!npdf_annot_field_type(doc, annot, type) || IS(type, "Sig")) return 0;
  uint32_t ff = get_flags(doc, annot, "Ff");
  int button = IS(type, "Btn"), radio = button && (ff & FF_RADIO) != 0;
  int push = button && (ff & FF_PUSHBUTTON) != 0;

  /* Draw in a box with its corner at 0,0, turned by /MK /R. */
  npdf_value mk;
  get(doc, annot, "MK", &mk);
  int turn = (int)fmod(get_number(doc, &mk, "R", 0), 360);
  if (turn < 0) turn += 360;
  double w = r.x1 - r.x0, h = r.y1 - r.y0;
  if (turn == 90)
    EMIT(b, "0 1 -1 0 %.3f %.3f cm\n", num(r.x1), num(r.y0));
  else if (turn == 180)
    EMIT(b, "-1 0 0 -1 %.3f %.3f cm\n", num(r.x1), num(r.y1));
  else if (turn == 270)
    EMIT(b, "0 -1 1 0 %.3f %.3f cm\n", num(r.x0), num(r.y1));
  else
    EMIT(b, "1 0 0 1 %.3f %.3f cm\n", num(r.x0), num(r.y0));
  box local = {0, 0, turn % 180 ? h : w, turn % 180 ? w : h};

  border bd = read_border(doc, annot);
  if (emit_color(doc, &mk, "BG", 0, b)) {
    if (radio) emit_ellipse(b, local); else emit_box(b, local);
    npdf_buffer_puts(b, "f\n");
  }
  if (bd.width > 0 && emit_color(doc, &mk, "BC", 1, b)) {
    double k = bd.width / 2;
    box edge = {k, k, local.x1 - k, local.y1 - k};
    EMIT(b, "%.3f w\n", bd.width);
    emit_dash(doc, annot, bd, b);
    if (bd.style == 'U')
      EMIT(b, "0 %.3f m %.3f %.3f l\n", k, num(local.x1), k);
    else if (radio)
      emit_ellipse(b, edge);
    else
      emit_box(b, edge);
    npdf_buffer_puts(b, "S\n[] 0 d\n");
  } else {
    double none[1];
    if (!npdf_annot_numbers(doc, &mk, "BC", none, 1)) bd.width = 0;
  }

  npdf_value da, v, ca;
  text_style style;
  if (!get_inherited(doc, annot, "DA", &da)) {
    npdf_value_destroy(&da);
    get(doc, acroform, "DA", &da);
  }
  read_style(&da, &style);
  npdf_value_destroy(&da);
  double q = get_number(doc, annot, "Q", get_number(doc, acroform, "Q", 0));
  int align = q == 1 ? 1 : q == 2 ? 2 : 0;
  double edge = bd.style == 'B' || bd.style == 'I' ? bd.width * 2 : bd.width;
  box inner = {edge, edge, local.x1 - edge, local.y1 - edge};

  get(doc, &mk, "CA", &ca);
  if (button && !push) {
    char state[128];
    if (!get_name(doc, annot, "AS", state, sizeof(state))) {
      npdf_value on;
      if (!get_inherited(doc, annot, "V", &on) ||
          !name_of(&on, state, sizeof(state)))
        state[0] = 0;
      npdf_value_destroy(&on);
    }
    if (state[0] && !IS(state, "Off")) {
      code_points mark = {0};
      read_text(&ca, &mark);
      const uint32_t *_Nullable __bidi_indexable at = mark.at;
      emit_style_color(b, &style, 0);
      emit_mark(b, at && mark.count ? (int)(at[0] & 0x7f) : radio ? 'l' : '4', inner);
      free(_Take(mark.at));
    }
  } else if (add_fonts(doc, acroform, &style, resources)) {
    /* Text stays inside the border. */
    emit_box(b, inner);
    npdf_buffer_puts(b, "W n\n");
    double pad = edge > 1 ? edge : 1;
    box area = {inner.x0 + pad, inner.y0, inner.x1 - pad, inner.y1};
    code_points text = {0};
    if (push) {
      read_text(&ca, &text);
      measure_text(&text, measure, renderer, resources, cw);
      emit_text(b, cw, &text, area, &style, 1, 0, 0);
    } else {
      npdf_value opt;
      get_inherited(doc, annot, "V", &v);
      get_inherited(doc, annot, "Opt", &opt);
      if (IS(type, "Ch") && !(ff & FF_COMBO)) {
        if (opt.kind == NPDF_VALUE_ARRAY)
          emit_list(doc, b, measure, renderer, resources, cw, annot, &opt, &v, area, &style, align);
      } else {
        if (IS(type, "Ch")) displayed_value(doc, &opt, &v);
        read_text(&v, &text);
        int tx = IS(type, "Tx");
        uint32_t *_Nullable __bidi_indexable at = text.at;
        for (size_t i = 0; tx && (ff & FF_PASSWORD) && at && i < text.count; ++i)
          at[i] = '*';
        double max = get_number(doc, annot, "MaxLen", 0);
        int comb = tx && (ff & FF_COMB) && !(ff & (FF_MULTILINE | FF_PASSWORD)) &&
                           max >= 1 && max <= 1000
                       ? (int)max
                       : 0;
        int multiline = tx && (ff & FF_MULTILINE);
        if (multiline) {
          area.y0 += pad;
          area.y1 -= pad;
        }
        measure_text(&text, measure, renderer, resources, cw);
        emit_text(b, cw, &text, comb ? inner : area, &style, align, multiline, comb);
      }
      npdf_value_destroy(&opt);
      npdf_value_destroy(&v);
    }
    free(_Take(text.at));
  }
  npdf_value_destroy(&ca);
  npdf_value_destroy(&mk);
  return 1;
}

/* ---- markup annotations ---- */

/* An arrow head at `to` for a line coming from `from`. */
static void emit_arrow(npdf_buffer *b, double fx, double fy, double tx, double ty,
                       double width, int closed) {
  double a = atan2(fy - ty, fx - tx), len = 6 + width * 3;
  EMIT(b, "%.3f %.3f m %.3f %.3f l %.3f %.3f l ", num(tx + len * cos(a + 0.5)),
       num(ty + len * sin(a + 0.5)), num(tx), num(ty),
       num(tx + len * cos(a - 0.5)), num(ty + len * sin(a - 0.5)));
  npdf_buffer_puts(b, closed ? "b\n" : "S\n");
}

/* Highlight, Underline, StrikeOut and Squiggly: one mark per quadrilateral,
 * with corners in the order top left, top right, bottom left, bottom right. */
static int draw_text_markup(npdf_document *doc, const npdf_value *annot, box r,
                            int kind, npdf_buffer *b) {
  double *q = (double *)calloc(MAX_POINTS, sizeof(*q));
  if (!q) return 0;
  size_t n = npdf_annot_numbers(doc, annot, "QuadPoints", q, MAX_POINTS);
  if (n < 8) {
    const double whole[8] = {r.x0, r.y1, r.x1, r.y1, r.x0, r.y0, r.x1, r.y0};
    for (n = 0; n < 8; ++n) q[n] = whole[n];
  }
  if (!emit_color(doc, annot, "C", kind != 'H', b))
    npdf_buffer_puts(b, kind == 'H' ? "1 1 0 rg\n" : "0 G\n");
  for (size_t i = 0; i + 8 <= n; i += 8) {
    double x0 = q[i], y0 = q[i + 1], x1 = q[i + 2], y1 = q[i + 3];
    double x2 = q[i + 4], y2 = q[i + 5], x3 = q[i + 6], y3 = q[i + 7];
    if (kind == 'H') {
      EMIT(b, "%.3f %.3f m %.3f %.3f l %.3f %.3f l %.3f %.3f l h f\n", x0, y0, x1,
           y1, x3, y3, x2, y2);
      continue;
    }
    double height = hypot(x0 - x2, y0 - y2);
    double up = kind == 'S' ? 0.45 : 0.08; /* of the height, from the bottom */
    double ax = x2 + (x0 - x2) * up, ay = y2 + (y0 - y2) * up;
    double bx = x3 + (x1 - x3) * up, by = y3 + (y1 - y3) * up;
    EMIT(b, "%.3f w\n", num(fmax(0.5, height / 16)));
    EMIT(b, "%.3f %.3f m\n", num(ax), num(ay));
    if (kind == 'Z' && height > 0) {
      double len = hypot(bx - ax, by - ay), step = fmax(1, height / 8);
      double steps = floor(len / step);
      if (steps > 1000) steps = 1000;
      for (int k = 1; k <= (int)steps; ++k) {
        double f = k / steps, lift = k & 1 ? 0.1 : 0;
        EMIT(b, "%.3f %.3f l\n", num(ax + (bx - ax) * f + (x0 - x2) * lift),
             num(ay + (by - ay) * f + (y0 - y2) * lift));
      }
    } else {
      EMIT(b, "%.3f %.3f l\n", num(bx), num(by));
    }
    npdf_buffer_puts(b, "S\n");
  }
  free(q);
  return 1;
}

static int draw_lines(npdf_document *doc, const npdf_value *annot, int kind,
                      border bd, npdf_buffer *b) {
  double *p = (double *)calloc(MAX_POINTS, sizeof(*p));
  if (!p) return 0;
  if (!emit_color(doc, annot, "C", 1, b)) npdf_buffer_puts(b, "0 G\n");
  EMIT(b, "%.3f w 1 J 1 j\n", bd.width);
  emit_dash(doc, annot, bd, b);
  int drawn = 0;
  if (kind == 'I') { /* Ink: an array of point lists */
    npdf_value list;
    if (get(doc, annot, "InkList", &list) && list.kind == NPDF_VALUE_ARRAY) {
      size_t strokes = npdf_value_array_length(&list);
      for (size_t i = 0; i < strokes; ++i) {
        const npdf_value *item = npdf_value_array_get_const(&list, i);
        npdf_value points;
        npdf_value_init(&points);
        size_t n = item && npdf_resolve_copy(doc, item, &points)
                       ? numbers_of(doc, &points, p, MAX_POINTS)
                       : 0;
        npdf_value_destroy(&points);
        if (n < 4) continue;
        emit_points(b, p, n);
        npdf_buffer_puts(b, "S\n");
        drawn = 1;
      }
    }
    npdf_value_destroy(&list);
  } else {
    size_t n = npdf_annot_numbers(doc, annot, kind == 'L' ? "L" : "Vertices", p,
                                  kind == 'L' ? 4 : MAX_POINTS);
    n -= n % 2;
    if (n >= 4) {
      int filled = emit_color(doc, annot, "IC", 0, b);
      emit_points(b, p, n);
      npdf_buffer_puts(b, kind != 'G' ? "S\n" : filled ? "b\n" : "s\n");
      npdf_buffer_puts(b, "[] 0 d\n");
      npdf_value ends;
      if (get(doc, annot, "LE", &ends) && kind != 'G') {
        for (size_t i = 0; i < 2; ++i) {
          const npdf_value *item = npdf_value_array_get_const(&ends, i);
          char style[20];
          if (!item || !name_of(item, style, sizeof(style))) continue;
          int closed = IS(style, "ClosedArrow");
          if (!closed && !IS(style, "OpenArrow")) continue;
          if (i == 0)
            emit_arrow(b, p[2], p[3], p[0], p[1], bd.width, closed && filled);
          else
            emit_arrow(b, p[n - 4], p[n - 3], p[n - 2], p[n - 1], bd.width,
                       closed && filled);
        }
      }
      npdf_value_destroy(&ends);
      drawn = 1;
    }
  }
  free(p);
  return drawn;
}

static int draw_free_text(npdf_document *doc, npdf_buffer *b,
                      npdf_measure_code_fn *measure, void *renderer,
                      code_widths *cw, const npdf_value *annot,
                          const npdf_value *acroform, box r, border bd,
                          npdf_value *resources) {
  npdf_value da, contents;
  text_style style;
  get(doc, annot, "DA", &da);
  read_style(&da, &style);
  npdf_value_destroy(&da);
  if (style.size == 0) style.size = 12;
  if (!bd.stated) bd.width = 0;
  if (emit_color(doc, annot, "C", 0, b)) {
    emit_box(b, r);
    npdf_buffer_puts(b, "f\n");
  }
  if (bd.width > 0) {
    double k = bd.width / 2;
    box edge = {r.x0 + k, r.y0 + k, r.x1 - k, r.y1 - k};
    emit_style_color(b, &style, 1);
    EMIT(b, "%.3f w\n", bd.width);
    emit_dash(doc, annot, bd, b);
    emit_box(b, edge);
    npdf_buffer_puts(b, "S\n");
  }
  if (add_fonts(doc, acroform, &style, resources)) {
    double q = get_number(doc, annot, "Q", 0), pad = bd.width + 2;
    box area = {r.x0 + pad, r.y0 + pad, r.x1 - pad, r.y1 - pad};
    code_points text = {0};
    get(doc, annot, "Contents", &contents);
    read_text(&contents, &text);
    npdf_value_destroy(&contents);
    emit_box(b, r);
    npdf_buffer_puts(b, "W n\n");
    measure_text(&text, measure, renderer, resources, cw);
    emit_text(b, cw, &text, area, &style, q == 1 ? 1 : q == 2 ? 2 : 0, 1, 0);
    free(_Take(text.at));
  }
  return 1;
}

/* A sheet of paper with lines, in the top left corner. */
static void draw_note(npdf_document *doc, const npdf_value *annot, box r,
                      npdf_buffer *b) {
  double w = fmin(r.x1 - r.x0, 20), h = fmin(r.y1 - r.y0, 20);
  box sheet = {r.x0 + w * 0.1, r.y1 - h * 0.95, r.x0 + w * 0.9, r.y1 - h * 0.05};
  if (!emit_color(doc, annot, "C", 0, b)) npdf_buffer_puts(b, "1 0.92 0.4 rg\n");
  npdf_buffer_puts(b, "0.25 G 0.8 w\n");
  emit_box(b, sheet);
  npdf_buffer_puts(b, "B\n");
  for (int i = 1; i <= 3; ++i) {
    double y = r.y1 - h * (0.05 + 0.225 * i);
    EMIT(b, "%.3f %.3f m %.3f %.3f l S\n", num(r.x0 + w * 0.25), num(y),
         num(r.x0 + w * 0.75), num(y));
  }
}

/* Opacity and, for highlights, a blend mode that keeps the text readable. */
static void add_state(npdf_document *doc, const npdf_value *annot, int multiply,
                      npdf_value *resources, npdf_buffer *b) {
  double opacity = get_number(doc, annot, "CA", 1);
  if (opacity >= 1 && !multiply) return;
  npdf_value state, states, v;
  npdf_value_init(&state);
  npdf_value_init(&states);
  npdf_value_init(&v);
  npdf_value_set_dict(&state);
  npdf_value_set_dict(&states);
  npdf_value_set_real(&v, opacity);
  int ok = npdf_value_dict_set(&state, "ca", &v);
  npdf_value_destroy(&v);
  npdf_value_init(&v);
  npdf_value_set_real(&v, opacity);
  ok = ok && npdf_value_dict_set(&state, "CA", &v) &&
       (!multiply || dict_set_name(&state, "BM", "Multiply")) &&
       npdf_value_dict_set(&states, "G", &state) &&
       npdf_value_dict_set(resources, "ExtGState", &states);
  if (ok) npdf_buffer_puts(b, "/G gs\n");
  npdf_value_destroy(&v);
  npdf_value_destroy(&states);
  npdf_value_destroy(&state);
}

static int draw(npdf_document *doc, const npdf_value *annot, const npdf_value *acroform,
                npdf_measure_code_fn *measure, void *renderer, code_widths *cw,
                npdf_buffer *content, npdf_value *resources) {
  char type[20];
  double v[4];
  npdf_value_init(resources);
  if (!get_name(doc, annot, "Subtype", type, sizeof(type)) ||
      npdf_annot_numbers(doc, annot, "Rect", v, 4) != 4)
    return 0;
  npdf_value_set_dict(resources);
  box r = {fmin(v[0], v[2]), fmin(v[1], v[3]), fmax(v[0], v[2]), fmax(v[1], v[3])};
  border bd = read_border(doc, annot);
  int highlight = IS(type, "Highlight");
  if (!IS(type, "Widget")) add_state(doc, annot, highlight, resources, content);

  if (IS(type, "Widget"))
    return draw_field(doc, content, measure, renderer, cw, annot, acroform, r, resources);
  if (highlight) return draw_text_markup(doc, annot, r, 'H', content);
  if (IS(type, "Underline")) return draw_text_markup(doc, annot, r, 'U', content);
  if (IS(type, "StrikeOut")) return draw_text_markup(doc, annot, r, 'S', content);
  if (IS(type, "Squiggly")) return draw_text_markup(doc, annot, r, 'Z', content);
  if (IS(type, "Line")) return draw_lines(doc, annot, 'L', bd, content);
  if (IS(type, "Ink")) return draw_lines(doc, annot, 'I', bd, content);
  if (IS(type, "Polygon")) return draw_lines(doc, annot, 'G', bd, content);
  if (IS(type, "PolyLine")) return draw_lines(doc, annot, 'P', bd, content);
  if (IS(type, "FreeText"))
    return draw_free_text(doc, content, measure, renderer, cw, annot, acroform,
                          r, bd, resources);
  if (IS(type, "Text")) {
    /* Replies that only set a review state are not shown. */
    if (npdf_value_dict_get_const(annot, "StateModel")) return 0;
    draw_note(doc, annot, r, content);
    return 1;
  }
  int square = IS(type, "Square"), link = IS(type, "Link");
  if (!square && !link && !IS(type, "Circle")) return 0;
  if (link && (!bd.stated || bd.width <= 0)) return 0;
  double rd[4];
  if (!link && npdf_annot_numbers(doc, annot, "RD", rd, 4) == 4 &&
      rd[0] + rd[2] < r.x1 - r.x0 && rd[1] + rd[3] < r.y1 - r.y0) {
    r.x0 += rd[0];
    r.y0 += rd[1];
    r.x1 -= rd[2];
    r.y1 -= rd[3];
  }
  int filled = !link && emit_color(doc, annot, "IC", 0, content);
  if (!filled && bd.width <= 0) return 0;
  if (!emit_color(doc, annot, "C", 1, content)) npdf_buffer_puts(content, "0 G\n");
  double k = bd.width / 2;
  box edge = {r.x0 + k, r.y0 + k, r.x1 - k, r.y1 - k};
  EMIT(content, "%.3f w\n", bd.width);
  emit_dash(doc, annot, bd, content);
  if (link && bd.style == 'U')
    EMIT(content, "%.3f %.3f m %.3f %.3f l\n", num(r.x0), num(edge.y0), num(r.x1),
         num(edge.y0));
  else if (square || link)
    emit_box(content, edge);
  else
    emit_ellipse(content, edge);
  npdf_buffer_puts(content, bd.width <= 0 ? "f\n" : filled ? "B\n" : "S\n");
  return 1;
}

int npdf_annot_appearance(npdf_document *doc, const npdf_value *annot,
                          const npdf_value *acroform,
                          npdf_measure_code_fn *measure, void *renderer,
                          npdf_buffer *content, npdf_value *resources) {
  code_widths *cw = (code_widths *)calloc(1, sizeof(*cw));
  if (!cw) return 0;
  for (int i = 0; i < 256; ++i) cw->advance[i] = -1;
  int ok = draw(doc, annot, acroform, measure, renderer, cw, content, resources);
  free(cw);
  return ok;
}

/* Stored appearances measure with stored_fonts. */
static double no_measure(void *renderer, const npdf_value *resources,
                         const char *__null_terminated font, uint8_t code) {
  (void)renderer;
  (void)resources;
  (void)font;
  (void)code;
  return 0;
}

/* Keep only the fonts that are used, with the writer's as /J. */
static int stored_resources(npdf_document *doc, npdf_writer *w, const stored_fonts *f,
                            npdf_value *resources) {
  npdf_value all, used;
  npdf_value_init(&used);
  int ok = 1;
  if (get(doc, resources, "Font", &all)) {
    npdf_value_set_dict(&used);
    static const char *const __null_terminated names[3] = {"F", "H", "J"};
    for (int i = 0; ok && i < 3; ++i) {
      if ((i == 1 && !f->uses_plain) || (i == 2 && !f->uses_cjk)) continue;
      npdf_value font;
      npdf_value_init(&font);
      if (i == 2 && f->font) {
        uint32_t number = npdf_writer_font_object(w, f->font);
        npdf_value_set_reference(&font, number, 0);
        ok = number != 0;
      } else {
        const npdf_value *found = npdf_value_dict_get_const(&all, names[i]);
        ok = found && npdf_value_copy(&font, found);
      }
      ok = ok && npdf_value_dict_set(&used, names[i], &font);
      npdf_value_destroy(&font);
    }
    ok = ok && npdf_value_dict_set(resources, "Font", &used);
  }
  npdf_value_destroy(&all);
  npdf_value_destroy(&used);
  return ok;
}

static int stored_appearance(npdf_document *doc, npdf_writer *w, const npdf_value *annot,
                             const npdf_value *acroform, int is_field, npdf_buffer *content,
                             npdf_value *resources, size_t *missing) {
  double v[4];
  *missing = 0;
  npdf_value_init(resources);
  if (npdf_annot_numbers(doc, annot, "Rect", v, 4) != 4) return 0;
  box r = {fmin(v[0], v[2]), fmin(v[1], v[3]), fmax(v[0], v[2]), fmax(v[1], v[3])};
  stored_fonts *fonts = (stored_fonts *)calloc(1, sizeof(*fonts));
  code_widths *cw = (code_widths *)calloc(1, sizeof(*cw));
  if (!fonts || !cw) {
    free(fonts);
    free(cw);
    return 0;
  }
  int unused = 0;
  for (int i = 0; i < 256; ++i) cw->advance[i] = -1;
  fonts->writer = w;
  fonts->doc = doc;
  cw->stored = fonts;
  fonts->font = npdf_writer_form_font(w);
  int ok = 0;
  if (is_field) {
    npdf_value_set_dict(resources);
    ok = draw_field(doc, content, no_measure, &unused, cw, annot, acroform, r, resources);
  } else {
    ok = draw(doc, annot, acroform, no_measure, &unused, cw, content, resources);
  }
  ok = ok && stored_resources(doc, w, fonts, resources);
  *missing = fonts->missing;
  free(cw);
  free(fonts);
  return ok;
}

int npdf_annot_field_appearance(npdf_document *doc, npdf_writer *w, const npdf_value *annot,
                                const npdf_value *acroform, npdf_buffer *content,
                                npdf_value *resources, size_t *missing) {
  return stored_appearance(doc, w, annot, acroform, 1, content, resources, missing);
}

int npdf_annot_stored_appearance(npdf_document *doc, npdf_writer *w, const npdf_value *annot,
                                 const npdf_value *acroform, npdf_buffer *content,
                                 npdf_value *resources, size_t *missing) {
  return stored_appearance(doc, w, annot, acroform, 0, content, resources, missing);
}
