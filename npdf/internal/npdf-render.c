/* SPDX-License-Identifier: Apache-2.0
 * npdf-render — Pure C11 page rasterizer (Phase 4)
 *
 * Interprets page content streams and rasterizes vector paths (moveto/lineto/
 * curves/closepath, fill with nonzero winding, stroke, colors, cm transforms,
 * q/Q graphics-state stack) into an 8-bit RGB framebuffer. Text, images,
 * clipping and blend modes are not yet handled.
 */
#include "npdf-render.h"
#include "npdf-worklist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-cff.h"
#include "npdf-fallback-font.h"
#include "npdf-color.h"
#include "npdf-jpeg-write.h"
#include "npdf-content.h"
#include "npdf-jpx-samples.h"
#include "npdf-font-subset.h"
#include "npdf-font.h"
#include "npdf-function.h"
#include "npdf-annot-appearance.h"
#include "npdf-layers.h"
#include "npdf-lost-font.h"
#include "npdf-stroke.h"
#include "npdf-vector.h"
#include "npdf-safemath.h"
#include "npdf-sfnt.h"
#include "npdf-type1.h"
#include "stb_truetype.h"
__unsafe static int npdf_stbtt_init_font(stbtt_fontinfo *info,
                                         const void *data, int offset) {
  return stbtt_InitFont(
      info, __unsafe_forge_null_terminated(const unsigned char *, data),
      offset);
}

typedef struct _View {
  int n;
  stbtt_vertex* _Nullable __counted_by_or_null(n) vertices;
} npdf_stbtt_shape;

__unsafe static void npdf_stbtt_get_glyph_shape(
    const stbtt_fontinfo* info, int glyph, npdf_stbtt_shape* out) {
  stbtt_vertex* __single p = NULL;
  int n = stbtt_GetGlyphShape(info, glyph, &p);
  stbtt_vertex* _Nullable v = n > 0 ? NPDF_VIEW(stbtt_vertex*, p, (size_t)n) : NULL;
  out->n = n;
  out->vertices = v;
}
#if defined(_OPENMP)
#include <omp.h>
#endif
#if !defined(_OPENMP)
#if defined(_WIN32)
#include <windows.h>
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
#include <threads.h>
#else
#include <pthread.h>
#endif
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif
#endif

/* Framebuffer dimension caps: bounds the pixel count and (with checked size
 * math) prevents 32-bit size_t wraparound on wasm32. 100 MP RGB = 300 MB. */
#define NPDF_FB_MAX_PIXELS 100000000UL
#define NPDF_FB_MAX_DIM 65536u
/* Pixels along a side of a tiling pattern's cell. */
#define NPDF_TILE_SIDE_MAX 2048.0

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static double clamp01(double v) {
  /* Not a number gives 0. */
  return v > 0 ? (v < 1 ? v : 1) : 0;
}

/* ------------------------------------------------------------------ */
/* framebuffer                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
  size_t size; /* bytes at `pixels`: w * h * channels */
  /* Borrowed: page storage, tile or group buffer. Bounds stay checked. */
  uint8_t* _Nullable _Unchecked __counted_by_or_null(size) pixels;
  uint32_t w, h, channels;
} npdf_fb;

static npdf_content_element *_Nullable __bidi_indexable npdf_ctok_elements(
    npdf_content_token *t) {
  return t->elements;
}

static npdf_value *_Nullable __bidi_indexable npdf_array_items(npdf_value *v) {
  return v->array.items;
}

/* `__unsafe` only for following the borrow; the bounds come from `size`. */
static uint8_t *_Nullable __bidi_indexable npdf_fb_pixels(npdf_fb *fb) {
  __unsafe { return fb->pixels; }
}

__unsafe static int npdf_fb_prepare(npdf_fb* fb, uint32_t w, uint32_t h,
                           uint32_t channels, uint8_t* storage,
                           size_t storage_capacity) {
  npdf_memset_bytes(fb, 0, sizeof(*fb));
  size_t pixels;
  size_t bytes;
  if (w == 0 || h == 0 || w > NPDF_FB_MAX_DIM || h > NPDF_FB_MAX_DIM ||
      !npdf_size_mul((size_t)w, (size_t)h, &pixels) ||
      pixels > NPDF_FB_MAX_PIXELS || (channels != 3 && channels != 4) ||
      !npdf_size_mul3((size_t)w, (size_t)h, channels, &bytes)) {
    return 0;
  }
  if (storage && storage_capacity < bytes) return 0;
  uint8_t* _Unchecked mem = storage ? storage : (uint8_t*)malloc(bytes);
  if (!mem) return 0;
  fb->size = bytes;
  fb->pixels = NPDF_VIEW(uint8_t *, mem, bytes);
  fb->w = w;
  fb->h = h;
  fb->channels = channels;
  npdf_memset_bytes(fb->pixels, 255, bytes); /* white background */
  return 1;
}

/* ------------------------------------------------------------------ */
/* graphics state                                                      */
/* ------------------------------------------------------------------ */

/* A pattern as a color. It keeps meaning what it did where it was set, also in
 * forms and glyphs, which have resources of their own. */
typedef struct {
  int valid;
  char name[64];
  const npdf_value* _Nullable _Unchecked resources;
  double base[6]; /* pattern_base then */
  double tint[3]; /* the color of an uncolored tiling pattern */
} npdf_pattern_color;

typedef struct {
  double a, b, c, d, e, f; /* current transformation matrix */
  double fill_r, fill_g, fill_b;
  double stroke_r, stroke_g, stroke_b;
  npdf_pen pen; /* its matrix is set when stroking */
  double font_size, text_spacing, text_word, text_hscale, text_leading,
      text_rise;
  int text_render; /* Tr, 0 to 7 */
  const npdf_value* _Nullable _Unchecked text_resources;
  char text_font_name[64];
  /* blend mode: 0 normal, 1 multiply, 2 screen, 3 overlay, 4 darken,
      5 lighten */
  int blend_mode;
  /* Transparency (PDF ca/CA and accumulated /Group opacity). */
  double fill_opacity;
  double stroke_opacity;
  double group_opacity;
  npdf_pattern_color fill_pattern, stroke_pattern;
  /* current fill/stroke color space (resolved; owned by the renderer pool) */
  npdf_color_space* _Nullable _Unchecked fill_cs;
  npdf_color_space* _Nullable _Unchecked stroke_cs;
} npdf_gstate;

__unsafe static void npdf_gstate_default(npdf_gstate* g) {
  npdf_memset_bytes(g, 0, sizeof(*g));
  g->a = 1;
  g->d = 1;
  g->fill_r = g->fill_g = g->fill_b = 0; /* black fill */
  g->stroke_r = g->stroke_g = g->stroke_b = 0;
  g->pen.width = 1.0;
  g->pen.miter_limit = 10.0;
  g->fill_opacity = 1.0;
  g->stroke_opacity = 1.0;
  g->group_opacity = 1.0;
}

/* PDF blend modes (ISO 32000-1 11.3.5), numbered in the order of Table 136:
 * 0 Normal, 1 Multiply, 2 Screen, 3 Overlay, 4 Darken, 5 Lighten,
 * 6 ColorDodge, 7 ColorBurn, 8 HardLight, 9 SoftLight, 10 Difference,
 * 11 Exclusion (separable), 12 Hue, 13 Saturation, 14 Color, 15 Luminosity
 * (non-separable). */
#define NPDF_BLEND_FIRST_NONSEPARABLE 12

static int npdf_blend_mode_from_name(const char* name) {
  static const char* const names[16] = {
      "Normal",    "Multiply",  "Screen",     "Overlay",    "Darken",    "Lighten",
      "ColorDodge", "ColorBurn", "HardLight",  "SoftLight",  "Difference", "Exclusion",
      "Hue",       "Saturation", "Color",      "Luminosity"};
  if (!name) return 0;
  for (int i = 0; i < 16; i++) {
    if (strcmp(name, names[i]) == 0) return i;
  }
  if (strcmp(name, "Compatible") == 0) return 0;
  return -1;
}

/* /BM is a name or an array of names; use the first one we support
 * (11.6.3), and Normal when none is. */
static int npdf_blend_mode_from_value(const npdf_value* bm) {
  if (!bm) return 0;
  if (bm->kind == NPDF_VALUE_NAME) {
    int m = npdf_blend_mode_from_name(npdf_value_name(bm));
    return m < 0 ? 0 : m;
  }
  if (bm->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(bm);
    for (size_t i = 0; i < n; i++) {
      const npdf_value* e = npdf_value_array_get_const(bm, i);
      if (e && e->kind == NPDF_VALUE_NAME) {
        int m = npdf_blend_mode_from_name(npdf_value_name(e));
        if (m >= 0) return m;
      }
    }
  }
  return 0;
}

static double npdf_blend_separable(double s, double d, int mode) {
  switch (mode) {
    case 1: return s * d;
    case 2: return s + d - s * d;
    case 3: /* Overlay = HardLight with source and backdrop swapped */
      return d <= 0.5 ? 2.0 * s * d : 1.0 - 2.0 * (1.0 - s) * (1.0 - d);
    case 4: return s < d ? s : d;
    case 5: return s > d ? s : d;
    case 6: /* ColorDodge */
      if (d <= 0.0) return 0.0;
      if (s >= 1.0) return 1.0;
      return fmin(1.0, d / (1.0 - s));
    case 7: /* ColorBurn */
      if (d >= 1.0) return 1.0;
      if (s <= 0.0) return 0.0;
      return 1.0 - fmin(1.0, (1.0 - d) / s);
    case 8: /* HardLight */
      return s <= 0.5 ? 2.0 * s * d : 1.0 - 2.0 * (1.0 - s) * (1.0 - d);
    case 9: { /* SoftLight */
      if (s <= 0.5) return d - (1.0 - 2.0 * s) * d * (1.0 - d);
      double dd = d <= 0.25 ? ((16.0 * d - 12.0) * d + 4.0) * d : sqrt(d);
      return d + (2.0 * s - 1.0) * (dd - d);
    }
    case 10: return fabs(d - s);
    case 11: return s + d - 2.0 * s * d;
    default: return s;
  }
}

/* Non-separable helpers (11.3.5.3), on 0..1 RGB. */
static double npdf_blend_lum(const double c[3]) {
  return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2];
}
static void npdf_blend_clip_color(double c[3]) {
  double l = npdf_blend_lum(c);
  double n = fmin(c[0], fmin(c[1], c[2]));
  double x = fmax(c[0], fmax(c[1], c[2]));
  for (int i = 0; i < 3; i++) {
    if (n < 0.0 && l - n > 1e-12) c[i] = l + (c[i] - l) * l / (l - n);
    if (x > 1.0 && x - l > 1e-12) c[i] = l + (c[i] - l) * (1.0 - l) / (x - l);
  }
}
static void npdf_blend_set_lum(double c[3], double l) {
  double d = l - npdf_blend_lum(c);
  for (int i = 0; i < 3; i++) c[i] += d;
  npdf_blend_clip_color(c);
}
static double npdf_blend_sat(const double c[3]) {
  return fmax(c[0], fmax(c[1], c[2])) - fmin(c[0], fmin(c[1], c[2]));
}
static void npdf_blend_set_sat(double c[3], double sat) {
  int mx = 0, mn = 0;
  for (int i = 1; i < 3; i++) {
    if (c[i] > c[mx]) mx = i;
    if (c[i] < c[mn]) mn = i;
  }
  if (mx == mn) {
    c[0] = c[1] = c[2] = 0.0;
    return;
  }
  int mid = 3 - mx - mn;
  double range = c[mx] - c[mn];
  c[mid] = (c[mid] - c[mn]) * sat / range;
  c[mx] = sat;
  c[mn] = 0.0;
}

static uint8_t npdf_blend_to_u8(double v) {
  if (v < 0) v = 0;
  if (v > 1) v = 1;
  return (uint8_t)(v * 255.0 + 0.5);
}

/* Blend one source pixel over a backdrop pixel (B(cb, cs), before alpha
 * compositing). */
static void npdf_blend_rgb(uint8_t sr, uint8_t sg, uint8_t sb, uint8_t dr, uint8_t dg,
                           uint8_t db, int mode, uint8_t* o_r, uint8_t* o_g,
                           uint8_t* o_b) {
  if (mode <= 0 || mode > 15) {
    *o_r = sr;
    *o_g = sg;
    *o_b = sb;
    return;
  }
  double s[3] = {sr / 255.0, sg / 255.0, sb / 255.0};
  double d[3] = {dr / 255.0, dg / 255.0, db / 255.0};
  double res[3];
  if (mode < NPDF_BLEND_FIRST_NONSEPARABLE) {
    for (int i = 0; i < 3; i++) res[i] = npdf_blend_separable(s[i], d[i], mode);
  } else {
    double l;
    switch (mode) {
      case 12: /* Hue: SetLum(SetSat(Cs, Sat(Cb)), Lum(Cb)) */
        res[0] = s[0]; res[1] = s[1]; res[2] = s[2];
        npdf_blend_set_sat(res, npdf_blend_sat(d));
        npdf_blend_set_lum(res, npdf_blend_lum(d));
        break;
      case 13: /* Saturation: SetLum(SetSat(Cb, Sat(Cs)), Lum(Cb)) */
        l = npdf_blend_lum(d);
        res[0] = d[0]; res[1] = d[1]; res[2] = d[2];
        npdf_blend_set_sat(res, npdf_blend_sat(s));
        npdf_blend_set_lum(res, l);
        break;
      case 14: /* Color: SetLum(Cs, Lum(Cb)) */
        res[0] = s[0]; res[1] = s[1]; res[2] = s[2];
        npdf_blend_set_lum(res, npdf_blend_lum(d));
        break;
      default: /* 15 Luminosity: SetLum(Cb, Lum(Cs)) */
        res[0] = d[0]; res[1] = d[1]; res[2] = d[2];
        npdf_blend_set_lum(res, npdf_blend_lum(s));
        break;
    }
  }
  *o_r = npdf_blend_to_u8(res[0]);
  *o_g = npdf_blend_to_u8(res[1]);
  *o_b = npdf_blend_to_u8(res[2]);
}

/* device mapping: user (ux,uy) -> framebuffer (dx,dy), y down. */
typedef struct {
  double x0, y0, x1, y1;
  double scale;
  uint32_t fw, fh;
} npdf_view;

static void npdf_view_map(const npdf_view* v, double ux, double uy, double* dx,
                          double* dy) {
  *dx = (ux - v->x0) * v->scale;
  *dy = (v->y1 - uy) * v->scale;
}

/* ------------------------------------------------------------------ */
/* path                                                                 */
/* ------------------------------------------------------------------ */

/* A subpath: polyline of device-space points. */
typedef struct {
  size_t cap;
  npdf_pt* _Owned _Nullable __counted_by_or_null(cap) pts;
  size_t count;
  int closed;
} npdf_subpath;

static npdf_pt *_Nullable __bidi_indexable npdf_subpath_pts(const npdf_subpath *sp) {
  return sp->pts;
}

/* A set of subpaths being built. */
typedef struct {
  size_t cap;
  npdf_subpath* _Owned _Nullable __counted_by_or_null(cap) items;
  size_t count;
  npdf_pt cur; /* current point (device space) */
  int has_cur;
} npdf_path;

static npdf_subpath *_Nullable __bidi_indexable npdf_path_items(const npdf_path *pa) {
  return pa->items;
}



__unsafe static void npdf_path_init(npdf_path* p) { npdf_memset_bytes(p, 0, sizeof(*p)); }

static void npdf_path_clear(npdf_path* p) {
  for (size_t i = 0; p->items && i < p->count && i < p->cap; ++i) {
    p->items[i].count = 0;
    p->items[i].closed = 0;
  }
  p->count = 0;
  p->has_cur = 0;
}

/* All point buffers have been moved or released before freeing the array. */
__unsafe static void npdf_subpath_array_free_moved(npdf_subpath* _Owned _Nullable items) {
  free(items);
}

static void npdf_path_destroy(npdf_path *_Empties p) {
  if (p->items) {
    for (size_t i = 0; i < p->cap; ++i)
      free(_Take(p->items[i].pts));
    npdf_subpath_array_free_moved(_Take(p->items));
  }
  p->items = NULL;
  p->cap = 0;
  p->count = 0;
  p->cur.x = p->cur.y = 0;
  p->has_cur = 0;
}

static int npdf_path_new_subpath(npdf_path* p) {
  if (p->count >= p->cap || !p->items) {
    size_t nc = p->cap ? p->cap * 2 : 8;
    npdf_subpath* _Owned _Nullable tmp = calloc(nc, sizeof(npdf_subpath));
    if (!tmp) return 0;
    if (p->items) {
      /* Move each subpath's point buffer into the new array. */
      for (size_t i = 0; i < p->cap && i < nc; ++i) {
        npdf_subpath* from = &p->items[i];
        npdf_subpath* to = &tmp[i];
        to->count = from->count;
        to->closed = from->closed;
        npdf_pt* _Owned _Nullable pts = _Take(from->pts);
        size_t pcap = from->cap;
        from->cap = 0;
        from->pts = NULL;
        if (to->pts) free(_Take(to->pts)); /* calloc'd: always NULL */
        to->cap = pcap;
        to->pts = pts;
      }
      npdf_subpath_array_free_moved(_Take(p->items));
    }
    p->cap = nc;
    p->items = tmp;
  }
  if (!p->items) return 0;
  if (p->count >= p->cap) return 0;
  npdf_subpath* sp = &p->items[p->count++];
  sp->count = 0;
  sp->closed = 0;
  return 1;
}

static int npdf_subpath_add(npdf_subpath* sp, double x, double y) {
  if (sp->count >= sp->cap || !sp->pts) {
    size_t nc = sp->cap ? sp->cap * 2 : 16;
    npdf_pt* _Owned _Nullable tmp = calloc(nc, sizeof(npdf_pt));
    if (!tmp) return 0;
    if (sp->pts) {
      for (size_t i = 0; i < sp->count && i < sp->cap; ++i) tmp[i] = sp->pts[i];
      free(_Take(sp->pts));
    }
    sp->cap = nc;
    sp->pts = tmp;
  }
  if (!sp->pts) return 0;
  if (sp->count >= sp->cap) return 0;
  sp->pts[sp->count].x = x;
  sp->pts[sp->count].y = y;
  sp->count++;
  return 1;
}

/* Distance from point (px,py) to the infinite line through (x0,y0)-(x1,y1). */
static double npdf_pt_line_dist(double px, double py, double x0, double y0,
                                double x1, double y1) {
  double dx = x1 - x0, dy = y1 - y0;
  double len2 = dx * dx + dy * dy;
  if (len2 < 1e-12) {
    double ex = px - x0, ey = py - y0;
    return sqrt(ex * ex + ey * ey);
  }
  double t = ((px - x0) * dx + (py - y0) * dy) / len2;
  if (t < 0)
    t = 0;
  else if (t > 1)
    t = 1;
  double cx = x0 + t * dx, cy = y0 + t * dy;
  double ex = px - cx, ey = py - cy;
  return sqrt(ex * ex + ey * ey);
}

/* Flatness threshold (device px) for Bézier subdivision. */
#define NPDF_FLATNESS 0.25

typedef struct {
  uint32_t x0, y0, x1, y1; /* half-open, in framebuffer pixels */
} npdf_pixel_rect;

/* Whether the path is one rectangle with upright sides; `box` gets its left,
 * top, right and bottom. */
static int npdf_path_box(const npdf_path* path, double box[4]) {
  const npdf_subpath *_Nullable __bidi_indexable items = npdf_path_items(path);
  int found = 0;
  for (size_t i = 0; items && i < path->count; ++i) {
    const npdf_pt *_Nullable __bidi_indexable p = npdf_subpath_pts(&items[i]);
    size_t n = items[i].count;
    if (n < 2) continue;
    if (found++ || !p) return 0;
    if (n == 5 && fabs(p[4].x - p[0].x) < 1e-8 && fabs(p[4].y - p[0].y) < 1e-8)
      n = 4;
    if (n != 4) return 0;
    int across = fabs(p[0].y - p[1].y) < 1e-8;
    for (size_t k = 0; k < 4; ++k) {
      const npdf_pt a = p[k], b = p[(k + 1) % 4];
      int flat = (k % 2 == 0) == across;
      if (!(fabs(flat ? a.y - b.y : a.x - b.x) < 1e-8)) return 0;
    }
    box[0] = fmin(p[0].x, p[2].x);
    box[1] = fmin(p[0].y, p[2].y);
    box[2] = fmax(p[0].x, p[2].x);
    box[3] = fmax(p[0].y, p[2].y);
  }
  return found == 1;
}

/* Add the inside of a path to an outline. */
static void npdf_outline_path(npdf_outline* o, const npdf_path* path) {
  const npdf_subpath *_Nullable __bidi_indexable items = npdf_path_items(path);
  for (size_t i = 0; items && i < path->count; ++i) {
    const npdf_pt *_Nullable __bidi_indexable pts = npdf_subpath_pts(&items[i]);
    if (pts) npdf_outline_fill(o, pts, items[i].count);
  }
}

typedef struct npdf_clip_mask npdf_clip_mask;
struct npdf_clip_mask {
  size_t refs;
  int graded; /* some pixels are neither 0 nor 255 */
  /* When exporting vectors there are no pixels, but a number in the output,
   * and for clips the box around them (NaN: unknown). */
  uint32_t vector_id;
  int vector_is_box; /* the clip is just that box */
  double vector_box[4];
  size_t pixel_count;
  uint8_t pixels[] __counted_by(pixel_count);
};
/* One byte per framebuffer pixel, or NULL when nothing is clipped. */
static const uint8_t *_Nullable __bidi_indexable npdf_clip_pixels(
    const npdf_clip_mask *_Nullable clip) {
  if (!clip) return NULL;
  return clip->pixels;
}


/* ------------------------------------------------------------------ */
/* content interpretation                                              */
/* ------------------------------------------------------------------ */

#define MAX_GSTATE 64
#define NPDF_FONT_CACHE_CAP 12

typedef struct {
  size_t size; /* w * h once `pixels` is set */
  uint8_t* _Owned _Nullable __counted_by_or_null(size) pixels;
  int gx0, gy0, w, h;
  int advance;
  int ready;
  int glyph;
  uint32_t vector_id; /* the outline's number in an export */
} npdf_t1_cached_glyph;

/* A Type 3 font: glyphs are content streams (9.6.5), decoded on first use. */
typedef struct {
  npdf_value proc; /* the /CharProcs entry of this code */
  npdf_decoded_stream code;
  int decoded;
} npdf_type3_glyph;
typedef struct {
  double matrix[6];
  npdf_value resources; /* undefined: the page's are used */
  npdf_type3_glyph glyphs[256];
} npdf_type3;

typedef struct {
  npdf_font* _Nullable _Unchecked semantic;
  npdf_type3* _Nullable _Unchecked type3;
  stbtt_fontinfo font_info;
  const uint8_t* _Nullable _Unchecked font_data;
  size_t font_data_size;
  int font_valid;
  int font_is_type1;
  int font_is_cid;
  int font_is_fallback;
  int font_raw_codes;
  npdf_type1* _Nullable _Unchecked type1;
  uint8_t* _Nullable _Unchecked cid_to_gid;
  size_t cid_to_gid_size;
  npdf_t1_cached_glyph t1_cache[256];
  double t1_cache_scale;
  char font_name[64];
} npdf_cached_font;

static void npdf_cached_font_clear(npdf_cached_font* f);

static size_t npdf_type3_memory(const npdf_type3* _Nullable t) {
  if (!t) return 0;
  size_t n = sizeof(*t);
  for (int i = 0; i < 256; ++i) n += t->glyphs[i].code.size;
  return n;
}

static void npdf_type3_destroy(npdf_type3* _Owned _Nullable t) {
  if (!t) return;
  for (int i = 0; i < 256; ++i) {
    npdf_value_destroy(&t->glyphs[i].proc);
    npdf_decoded_stream_destroy(&t->glyphs[i].code);
  }
  npdf_value_destroy(&t->resources);
  free(t);
}

struct npdf_render_context {
  npdf_document* _Unchecked doc;
  size_t budget, bytes;
  npdf_cached_font* _Owned _Nullable
      __counted_by_or_null(NPDF_FONT_CACHE_CAP) fonts;
};
static npdf_cached_font *_Nullable __bidi_indexable npdf_context_fonts(
    npdf_render_context *c) {
  return c->fonts;
}
npdf_render_context* _Nullable _Owned npdf_render_context_create(
    npdf_document* doc, size_t budget) {
  if (!doc) return NULL;
  npdf_render_context* c = calloc(1, sizeof(*c));
  if (c) {
    c->doc = doc;
    c->budget = budget;
  }
  return c;
}
__unsafe void npdf_render_context_destroy(npdf_render_context* _Owned c) {
  if (!c) return;
  npdf_cached_font *_Nullable __bidi_indexable farr = npdf_context_fonts(c);
  if (farr) {
    for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; i++)
      npdf_cached_font_clear(&farr[i]);
  }
  free(c->fonts);
  free(c);
}
size_t npdf_render_context_cache_bytes(const npdf_render_context* c) {
  return c ? c->bytes : 0;
}
__unsafe static size_t value_bytes(const npdf_value *root) {
  if (!root) return 0;
  size_t n = 0;
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 20);
  if (!npdf_worklist_push(&work, (uintptr_t)root)) {
    npdf_worklist_destroy(&work);
    return 0;
  }
  while (work.count) {
    const npdf_value *v =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&work));
    switch (v->kind) {
      case NPDF_VALUE_STRING:
        n += v->str.size + 1;
        break;
      case NPDF_VALUE_NAME:
        if (v->name) n += strlen(v->name) + 1;
        break;
      case NPDF_VALUE_ARRAY: {
        n += v->array.capacity * sizeof(npdf_value);
        const npdf_value *_Nullable __bidi_indexable items = v->array.items;
        if (items) {
          for (size_t i = v->array.count; i > 0; i--)
            (void)npdf_worklist_push(&work, (uintptr_t)&items[i - 1]);
        }
        break;
      }
      case NPDF_VALUE_DICT: {
        n += v->dict.capacity * sizeof(npdf_dict_entry);
        const npdf_dict_entry *_Nullable __bidi_indexable de = v->dict.entries;
        if (de) {
          for (size_t i = v->dict.count; i > 0; i--) {
            if (de[i - 1].key) n += strlen(de[i - 1].key) + 1;
            (void)npdf_worklist_push(&work, (uintptr_t)&de[i - 1].value);
          }
        }
        break;
      }
      case NPDF_VALUE_STREAM:
        n += v->stream.size + sizeof(npdf_value);
        if (v->stream.dict) (void)npdf_worklist_push(&work, (uintptr_t)v->stream.dict);
        break;
      default:
        break;
    }
  }
  npdf_worklist_destroy(&work);
  return n;
}
__unsafe static size_t font_bytes(const npdf_cached_font* f) {
  size_t n =
      f->font_data_size + f->cid_to_gid_size + npdf_type1_memory_size(f->type1) + npdf_type3_memory(f->type3);
  if (f->semantic) {
    const npdf_font* v = f->semantic;
    n += sizeof(*v) + value_bytes(&v->dictionary) + value_bytes(&v->widths) +
         v->map_cap * sizeof(npdf_unicode_entry);
    {
      __unsafe {
        npdf_unicode_entry* _Nullable __bidi_indexable m = v->map;
        if (m) for (size_t i = 0; i < v->map_count; i++) n += strlen(m[i].text) + 1;
      }
    }
  }
  for (int i = 0; i < 256; i++)
    if (f->t1_cache[i].pixels) n += (size_t)f->t1_cache[i].w * f->t1_cache[i].h;
  return n;
}


static npdf_clip_mask *_Owned _Nullable npdf_clip_create(size_t pixel_count) {
  size_t allocation_size = 0;
  if (!npdf_size_add(sizeof(npdf_clip_mask), pixel_count, &allocation_size)) {
    return NULL;
  }
  npdf_clip_mask *_Owned _Nullable clip =
      (npdf_clip_mask *)calloc(1, allocation_size);
  if (clip) {
    clip->refs = 1;
    clip->pixel_count = pixel_count;
  }
  return clip;
}

static npdf_clip_mask* npdf_clip_retain(npdf_clip_mask* clip) {
  if (clip) clip->refs++;
  return clip;
}

__unsafe static void npdf_clip_release(npdf_clip_mask* clip) {
  if (clip && --clip->refs == 0) free(clip);
}


typedef struct {
  size_t source_size;
  uint8_t* _Owned _Nullable __counted_by_or_null(source_size) source;
  size_t decoded_size;
  uint8_t* _Owned _Nullable __counted_by_or_null(decoded_size) decoded;
} npdf_image_cache_entry;

typedef struct {
  uint32_t object, w, h; /* 0: nothing kept */
  double scale, tint[3];
} npdf_tile_key;

typedef struct {
  npdf_pattern_color pattern; /* not valid: nothing kept */
  uint32_t w, h;
  double x0, y1, scale;
} npdf_sheet_key;

typedef struct {
  npdf_fb fb;
  npdf_render_context* _Nullable _Unchecked context;
  npdf_view view;
  npdf_gstate gs;
  npdf_gstate stack[MAX_GSTATE];
  int depth;
  npdf_path path;
  double fill_r, fill_g, fill_b;
  double stroke_r, stroke_g, stroke_b;
  const npdf_value* _Nullable _Unchecked resources;
  npdf_document* _Unchecked doc;
  /* text font state */
  npdf_font* _Nullable _Unchecked semantic;
  stbtt_fontinfo font_info;
  const uint8_t* _Owned _Nullable font_data; /* owned */
  size_t font_data_size;
  int font_valid;
  int font_is_type1;   /* 1 = raw Type1 (PostScript) font */
  int font_is_cid;     /* 1 = CIDFontType2, 2 = CIDFontType0 (CFF) */
  int font_is_fallback; /* 1 = substitute for a font that is not embedded */
  uint32_t missing_face; /* bit of the substitute that the font lacks, else 0 */
  /* cmap from npdf_sfnt_add_cmap: 1 = Unicode first, 2 = the font's own codes
   * first (symbolic fonts) */
  int font_raw_codes;
  npdf_type1* _Owned _Nullable type1;   /* Type1 program (owned) */
  npdf_type3* _Owned _Nullable type3;   /* owned */
  /* The content stream that runs, and what it shows with each font: looked at only if
   * a font is missing. */
  const uint8_t* _Nullable _Unchecked content;
  size_t content_size;
  npdf_lost_fonts* _Nullable _Unchecked lost_fonts;
  /* Inside a Type 3 glyph; 2 once it declared (d1) that it has no colors of
   * its own, so that color operators are ignored. */
  int in_type3;
  uint8_t* _Owned _Nullable __counted_by_or_null(cid_to_gid_size) cid_to_gid; /* optional CIDToGIDMap */
  size_t cid_to_gid_size;
  npdf_t1_cached_glyph t1_cache[256];
  double t1_cache_scale;
  double text_matrix[6];
  char font_name[64];
  npdf_cached_font* _Owned _Nullable
      __counted_by_or_null(NPDF_FONT_CACHE_CAP) font_cache;
  /* clipping: 1 byte per pixel (1 = visible) */
  npdf_clip_mask* _Owned _Nullable clip_mask;
  /* Immutable, reference-counted snapshots make q/Q constant-space unless a
   * nested scope actually changes the clip. */
  npdf_clip_mask* _Owned _Nullable clip_stack[MAX_GSTATE];
  /* Soft mask of the graphics state, 0 to 255 per pixel, kept like the clip.
   * The last one made is remembered: q gs ... Q sequences repeat them. */
  npdf_clip_mask* _Owned _Nullable soft_mask;
  npdf_clip_mask* _Owned _Nullable soft_stack[MAX_GSTATE];
  npdf_clip_mask* _Owned _Nullable last_soft;
  npdf_clip_mask* _Owned _Nullable last_soft_clip; /* the clip it was made in */
  uint32_t last_soft_group; /* object number */
  int last_soft_luminosity;
  double last_soft_ctm[6];
  int soft_mask_depth;
  npdf_path text_clip; /* glyphs shown in modes 4 to 7 since BT */
  int pending_clip; /* after W (1) or W* (2), until the path is painted */
  /* Optional content: nesting of marked content, and the level at which it
   * became hidden (0: visible). */
  int marked_depth;
  int hidden_from;
  /* Pool of resolved color spaces allocated during a render (freed at end). */
  size_t cs_pool_count;
  size_t cs_pool_cap;
  npdf_color_space *_Owned _Nullable *_Owned _Nullable
      __counted_by_or_null(cs_pool_cap) cs_pool;
  /* Cached standard device color spaces (DeviceGray/RGB/CMYK). */
  npdf_color_space* _Owned _Nullable cs_gray;
  npdf_color_space* _Owned _Nullable cs_rgb;
  npdf_color_space* _Owned _Nullable cs_cmyk;
  /* Pending color-space operand (inline array) for cs/CS operators. */
  npdf_value pending_cs_obj;
  int pending_cs_is_array;
  /* Small cache for repeated lossless image/mask streams. */
  npdf_image_cache_entry image_cache[4];
  size_t image_cache_count;
  /* Lazily-built index for a large active /XObject resource dictionary. The
   * object model intentionally keeps dictionaries compact and linear; this
   * render-local accelerator avoids rescanning dozens of names per /Do. */
  const npdf_value* _Nullable _Unchecked xobject_index_dict;
  size_t xobject_index_capacity;
  uint32_t* _Owned _Nullable __counted_by_or_null(xobject_index_capacity)
      xobject_index_slots; /* entry index + 1; zero empty */
  size_t xobject_index_count;
  /* Pattern space base (8.7.2): the CTM that maps the default space of the
   * page, or of the form XObject being drawn, to device. Unset (zeroed
   * renderer) means the page, i.e. identity. */
  double pattern_base[6];
  int pattern_base_set;
  /* Transparency groups composited offscreen (npdf_render_group_offscreen):
   * nesting depth, and a one-shot flag that makes the next form draw inline
   * (the offscreen passes re-enter npdf_render_draw_xobject). */
  int group_offscreen_depth;
  int group_inline_once;
  int tile_depth; /* tiling patterns inside of tiling patterns */
  int fixed_color; /* in an uncolored pattern: color operators do nothing */
  double pattern_tint[3]; /* for the pattern being painted */
  /* The last tiling pattern's cell, as RGBA. */
  npdf_tile_key tile_key;
  uint8_t* _Owned _Nullable tile;
  /* A pattern painted over the whole page once, as RGBA, for the many small
   * shapes of image masks and Type 3 glyphs. */
  npdf_sheet_key sheet_key;
  size_t sheet_size;
  uint8_t* _Owned _Nullable __counted_by_or_null(sheet_size) sheet;
  int sheet_on; /* npdf_render_put takes the colors from it */
  int type3_only; /* 1: only draw glyphs that are shapes, 2: only others */
  /* Set when exporting: what would be painted is written there instead, and
   * the framebuffer has a size but no pixels. */
  npdf_vector* _Nullable _Unchecked vec;
} npdf_renderer;

static npdf_cached_font *_Nullable __bidi_indexable npdf_cached_fonts(
    npdf_renderer *r) {
  return r->font_cache;
}

static void npdf_render_clear_image_cache(npdf_renderer* r);
static void npdf_render_clear_xobject_index(npdf_renderer* r);

static int npdf_render_process(npdf_renderer* r, const uint8_t* content,
                               size_t content_size, const npdf_value* resources,
                               int depth);
static void npdf_render_text_clear_font(npdf_renderer* r);
static void npdf_render_text_clear_all_fonts(npdf_renderer* r);

/* Register an allocated color space into the renderer pool (for cleanup). */
__unsafe static npdf_color_space* npdf_cs_register(npdf_renderer* r,
                                          npdf_color_space* cs) {
  if (!cs) return NULL;
  if (r->cs_pool_count >= r->cs_pool_cap) {
    size_t cap = r->cs_pool_cap ? r->cs_pool_cap * 2 : 8;
    npdf_color_space** grown =
        (npdf_color_space**)calloc(cap, sizeof(*grown));
    if (!grown) {
      npdf_color_space_destroy(cs);
      return NULL;
    }
    for (size_t i = 0; r->cs_pool && i < r->cs_pool_count; ++i)
      grown[i] = r->cs_pool[i];
    free(r->cs_pool);
    r->cs_pool_cap = cap;
    r->cs_pool = grown;
  }
  if (!r->cs_pool) return NULL;
  r->cs_pool[r->cs_pool_count++] = cs;
  return cs;
}

/* Free everything a renderer owns, for pages and pattern tiles alike. The
 * framebuffer is borrowed and stays with the caller. */
__unsafe static void npdf_renderer_release(npdf_renderer* r) {
  npdf_path_destroy(&r->path);
  npdf_path_destroy(&r->text_clip);
  npdf_render_text_clear_all_fonts(r);
  for (int i = 0; i < MAX_GSTATE; ++i) {
    npdf_clip_release(r->clip_stack[i]);
    r->clip_stack[i] = NULL;
    npdf_clip_release(r->soft_stack[i]);
    r->soft_stack[i] = NULL;
  }
  npdf_clip_release(r->clip_mask);
  r->clip_mask = NULL;
  npdf_clip_release(r->soft_mask);
  r->soft_mask = NULL;
  npdf_clip_release(r->last_soft);
  r->last_soft = NULL;
  npdf_clip_release(r->last_soft_clip);
  r->last_soft_clip = NULL;
  for (size_t i = 0; r->cs_pool && i < r->cs_pool_count; ++i)
    npdf_color_space_destroy(r->cs_pool[i]);
  free(r->cs_pool);
  r->cs_pool_count = 0;
  r->cs_pool_cap = 0;
  r->cs_pool = NULL;
  npdf_value_destroy(&r->pending_cs_obj);
  npdf_render_clear_image_cache(r);
  npdf_render_clear_xobject_index(r);
  free(r->tile);
  r->tile = NULL;
  free(r->sheet);
  r->sheet = NULL;
  r->sheet_size = 0;
}

/* Resolve components in the given space and store into the gstate fill/stroke
 * RGB (0..1). */
static void npdf_apply_color(npdf_renderer* r, int is_fill,
                             const npdf_color_space* cs,
                             const double* __counted_by(n) comps, int n) {
  double rr, gg, bb;
  npdf_color_to_rgb(cs, comps, n, &rr, &gg, &bb);
  if (is_fill) {
    r->gs.fill_r = rr;
    r->gs.fill_g = gg;
    r->gs.fill_b = bb;
    r->gs.fill_pattern.valid = 0;
  } else {
    r->gs.stroke_pattern.valid = 0;
    r->gs.stroke_r = rr;
    r->gs.stroke_g = gg;
    r->gs.stroke_b = bb;
  }
}

static void npdf_render_set_pattern(npdf_renderer* r, int is_fill, const char name[64],
                                    const npdf_value* _Nullable resources,
                                    const double args[8], size_t count) {
  npdf_pattern_color* p = is_fill ? &r->gs.fill_pattern : &r->gs.stroke_pattern;
  p->valid = 1;
  npdf_memcpy_bytes(p->name, name, sizeof(p->name));
  p->resources = resources;
  for (int i = 0; i < 6; ++i)
    p->base[i] = r->pattern_base_set ? r->pattern_base[i] : i % 3 == 0;
  p->tint[0] = p->tint[1] = p->tint[2] = 0;
  __unsafe {
    const npdf_color_space* cs = is_fill ? r->gs.fill_cs : r->gs.stroke_cs;
    if (cs && cs->n_comps > 0 && count >= (size_t)cs->n_comps)
      npdf_color_to_rgb(cs, args, cs->n_comps, &p->tint[0], &p->tint[1], &p->tint[2]);
  }
}

/* user (UX,UY in PDF text/page space) -> framebuffer (dx,dy), y down. */
static void npdf_ud(npdf_renderer* r, double ux, double uy, double* dx,
                    double* dy) {
  double tx = r->gs.a * ux + r->gs.c * uy + r->gs.e;
  double ty = r->gs.b * ux + r->gs.d * uy + r->gs.f;
  npdf_view_map(&r->view, tx, ty, dx, dy);
}

/* Append a flattened cubic Bézier (device-space P0..P3) to the current
 * subpath, subdividing by flatness. P0 is the current point and is already
 * present; only interior + endpoint points are appended. */
typedef struct {
  double x0, y0, x1, y1, x2, y2, x3, y3;
  int depth;
} npdf_cubic_piece;

static void npdf_flatten_cubic(npdf_path *p, double x0, double y0, double x1,
                                        double y1, double x2, double y2, double x3,
                                        double y3, int depth) {
  if (p->count == 0) return;
  npdf_subpath *_Nullable __bidi_indexable items = npdf_path_items(p);
  if (!items) return;
  npdf_subpath *sp = &items[p->count - 1];
  npdf_cubic_piece stack[32];
  size_t sp_count = 0;
  stack[sp_count].x0 = x0; stack[sp_count].y0 = y0;
  stack[sp_count].x1 = x1; stack[sp_count].y1 = y1;
  stack[sp_count].x2 = x2; stack[sp_count].y2 = y2;
  stack[sp_count].x3 = x3; stack[sp_count].y3 = y3;
  stack[sp_count].depth = depth;
  sp_count++;
  while (sp_count) {
    npdf_cubic_piece piece = stack[--sp_count];
    if (piece.depth > 18) {
      npdf_subpath_add(sp, piece.x3, piece.y3);
      continue;
    }
    double d1 = npdf_pt_line_dist(piece.x1, piece.y1, piece.x0, piece.y0, piece.x3, piece.y3);
    double d2 = npdf_pt_line_dist(piece.x2, piece.y2, piece.x0, piece.y0, piece.x3, piece.y3);
    if (d1 < NPDF_FLATNESS && d2 < NPDF_FLATNESS) {
      npdf_subpath_add(sp, piece.x3, piece.y3);
      continue;
    }
    double x01 = (piece.x0 + piece.x1) * 0.5, y01 = (piece.y0 + piece.y1) * 0.5;
    double x12 = (piece.x1 + piece.x2) * 0.5, y12 = (piece.y1 + piece.y2) * 0.5;
    double x23 = (piece.x2 + piece.x3) * 0.5, y23 = (piece.y2 + piece.y3) * 0.5;
    double x012 = (x01 + x12) * 0.5, y012 = (y01 + y12) * 0.5;
    double x123 = (x12 + x23) * 0.5, y123 = (y12 + y23) * 0.5;
    double x0123 = (x012 + x123) * 0.5, y0123 = (y012 + y123) * 0.5;
    if (sp_count + 2 > sizeof(stack) / sizeof(stack[0])) {
      npdf_subpath_add(sp, piece.x3, piece.y3);
      continue;
    }
    stack[sp_count].x0 = x0123; stack[sp_count].y0 = y0123;
    stack[sp_count].x1 = x123; stack[sp_count].y1 = y123;
    stack[sp_count].x2 = x23; stack[sp_count].y2 = y23;
    stack[sp_count].x3 = piece.x3; stack[sp_count].y3 = piece.y3;
    stack[sp_count].depth = piece.depth + 1;
    sp_count++;
    stack[sp_count].x0 = piece.x0; stack[sp_count].y0 = piece.y0;
    stack[sp_count].x1 = x01; stack[sp_count].y1 = y01;
    stack[sp_count].x2 = x012; stack[sp_count].y2 = y012;
    stack[sp_count].x3 = x0123; stack[sp_count].y3 = y0123;
    stack[sp_count].depth = piece.depth + 1;
    sp_count++;
  }
}

/* Append a curve as it is, for npdf_vector_path. */
static int npdf_subpath_add_curve(npdf_subpath* sp, npdf_pt p1, npdf_pt p2,
                                  npdf_pt p3) {
  return npdf_subpath_add(sp, NAN, 0) && npdf_subpath_add(sp, p1.x, p1.y) &&
         npdf_subpath_add(sp, p2.x, p2.y) && npdf_subpath_add(sp, p3.x, p3.y);
}

/* Add a cubic Bézier segment to the current path. Control points are in user
 * space; they are transformed by the current CTM and flattened. The first one
 * is the current point if `from_current` (v operator). */
static void npdf_path_curve(npdf_renderer* r, int from_current, double ax,
                            double ay, double bx, double by, double cx,
                            double cy) {
  if (r->path.count == 0 || !r->path.has_cur) return;
  double x0 = r->path.cur.x, y0 = r->path.cur.y;
  double x1, y1, x2, y2, x3, y3;
  npdf_ud(r, ax, ay, &x1, &y1);
  npdf_ud(r, bx, by, &x2, &y2);
  npdf_ud(r, cx, cy, &x3, &y3);
  if (from_current) {
    x1 = x0;
    y1 = y0;
  }
  npdf_subpath *_Nullable __bidi_indexable items = npdf_path_items(&r->path);
  if (r->vec && items) {
    const npdf_pt p1 = {x1, y1}, p2 = {x2, y2}, p3 = {x3, y3};
    npdf_subpath_add_curve(&items[r->path.count - 1], p1, p2, p3);
  } else {
    npdf_flatten_cubic(&r->path, x0, y0, x1, y1, x2, y2, x3, y3, 0);
  }
  r->path.cur.x = x3;
  r->path.cur.y = y3;
}

static void npdf_render_stash_current_font(npdf_renderer* r);
static void npdf_render_annotations(npdf_renderer* r, npdf_document* doc,
                                    const npdf_value* page,
                                    const npdf_gstate* initial);
__unsafe static int npdf_page_render_impl(npdf_render_context* context,
                                 npdf_document* doc,
                                 const npdf_value* page_dict, double scale,
                                 npdf_pixel_format format, uint8_t* storage,
                                 size_t storage_capacity, uint8_t*_Unchecked _Nullable *out,
                                 uint32_t* out_width, uint32_t* out_height,
                                 size_t* out_size,
                                 npdf_vector* _Nullable _Unchecked vec,
                                 const npdf_export_options* _Nullable _Unchecked options) {
  if (!out || !out_width || !out_height || !out_size) return 0;
  *out = NULL;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT ||
      (format != NPDF_PIXEL_FORMAT_RGB && format != NPDF_PIXEL_FORMAT_RGBA)) {
    return 0;
  }
  if (scale <= 0) scale = 1.0;

  /* Prefer CropBox, as browsers should rasterize the visible page area. */
  double mb[4] = {0, 0, 595, 842};
  const npdf_value* media = npdf_value_dict_get_const(page_dict, "CropBox");
  if (!media) media = npdf_value_dict_get_const(page_dict, "MediaBox");
  if (media && media->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(media) >= 4) {
    int ok = 1;
    for (int i = 0; i < 4; ++i) {
      const npdf_value* v = npdf_value_array_get((npdf_value*)media, i);
      if (!v || v->kind != NPDF_VALUE_NUMBER) {
        ok = 0;
        break;
      }
      mb[i] = npdf_value_as_real(v);
    }
    if (!ok) {
      mb[0] = 0;
      mb[1] = 0;
      mb[2] = 595;
      mb[3] = 842;
    }
  }

  npdf_renderer *_Owned _Nullable r = (npdf_renderer *)calloc(1, sizeof(*r));
  if (!r) return 0;
  npdf_gstate_default(&r->gs);
  npdf_path_init(&r->path);
  r->doc = doc;
  r->context = context;
  npdf_matrix_identity(r->text_matrix);
  r->gs.text_hscale = 1;
  npdf_value_init(&r->pending_cs_obj);
  /* Cached standard device color spaces. */
  r->cs_gray = npdf_cs_register(r, npdf_color_resolve_name(doc, "DeviceGray"));
  r->cs_rgb = npdf_cs_register(r, npdf_color_resolve_name(doc, "DeviceRGB"));
  r->cs_cmyk = npdf_cs_register(r, npdf_color_resolve_name(doc, "DeviceCMYK"));
  /* Default color spaces: DeviceGray for both fill and stroke. */
  r->gs.fill_cs = r->cs_gray;
  r->gs.stroke_cs = r->cs_gray;
  /* page resources (resolve a reference if needed) */
  npdf_value res_owned;
  int res_owned_used = 0;
  npdf_value_init(&res_owned);
  {
    const npdf_value* res = npdf_value_dict_get_const(page_dict, "Resources");
    if (res && res->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(
          doc, res->ref.object_number, res->ref.generation, &ro);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_value_move(&res_owned, &ro.value);
        r->resources = &res_owned;
        res_owned_used = 1;
      }
      npdf_resolved_object_destroy(&ro);
    } else if (res && res->kind == NPDF_VALUE_DICT) {
      r->resources = res;
    }
  }

  double unit = npdf_dict_number(page_dict, "UserUnit", 1);
  if (unit <= 0 || unit > 75000) unit = 1;
  scale *= unit;
  double angle = npdf_dict_number(page_dict, "Rotate", 0);
  int rotation = (int)fmod(angle, 360);
  if (rotation < 0) rotation += 360;
  double pw = mb[2] - mb[0], ph = mb[3] - mb[1];
  if (rotation == 90) {
    r->gs.a = 0;
    r->gs.b = -1;
    r->gs.c = 1;
    r->gs.d = 0;
    r->gs.e = -mb[1];
    r->gs.f = mb[2];
  } else if (rotation == 180) {
    r->gs.a = -1;
    r->gs.d = -1;
    r->gs.e = mb[2];
    r->gs.f = mb[3];
  } else if (rotation == 270) {
    r->gs.a = 0;
    r->gs.b = 1;
    r->gs.c = -1;
    r->gs.d = 0;
    r->gs.e = mb[3];
    r->gs.f = -mb[0];
  } else {
    r->gs.e = -mb[0];
    r->gs.f = -mb[1];
  }
  mb[0] = mb[1] = 0;
  mb[2] = (rotation == 90 || rotation == 270) ? ph : pw;
  mb[3] = (rotation == 90 || rotation == 270) ? pw : ph;
  r->view.x0 = mb[0];
  r->view.y0 = mb[1];
  r->view.x1 = mb[2];
  r->view.y1 = mb[3];
  r->view.scale = scale;
  /* Clamp the pixel dimensions; NaN / huge / negative media boxes must not
   * produce out-of-range float->uint32 conversions or wrapped sizes. */
  if (!npdf_double_to_uint32(ceil((mb[2] - mb[0]) * scale), &r->view.fw) ||
      !npdf_double_to_uint32(ceil((mb[3] - mb[1]) * scale), &r->view.fh) ||
      r->view.fw == 0 || r->view.fh == 0 || r->view.fw > NPDF_FB_MAX_DIM ||
      r->view.fh > NPDF_FB_MAX_DIM) {
    npdf_renderer_release(r);
    if (res_owned_used) npdf_value_destroy(&res_owned);
    free(r);
    return 0;
  }

  if (vec) {
    r->vec = vec;
    r->fb.w = r->view.fw;
    r->fb.h = r->view.fh;
    r->fb.channels = 3;
  }
  if (vec ? !npdf_vector_init(vec, options, mb[2] * scale, mb[3] * scale)
          : !npdf_fb_prepare(&r->fb, r->view.fw, r->view.fh, (uint32_t)format, storage,
                             storage_capacity)) {
    npdf_renderer_release(r);
    if (res_owned_used) npdf_value_destroy(&res_owned);
    free(r);
    return 0;
  }
  if (context) {
    r->font_cache = _Take(context->fonts);
    context->bytes = 0;
  }
  const npdf_gstate initial_gs = r->gs;
  const double page_base[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  for (int i = 0; i < 6; ++i) r->pattern_base[i] = page_base[i];
  r->pattern_base_set = 1;
  npdf_decoded_stream contents;
  if (npdf_page_decode_contents(doc, page_dict, &contents, NULL))
    npdf_render_process(r, contents.data, contents.size, r->resources, 0);
  npdf_decoded_stream_destroy(&contents);

  npdf_render_annotations(r, doc, page_dict, &initial_gs);

  *out = r->fb.pixels;
  *out_width = r->fb.w;
  *out_height = r->fb.h;
  size_t out_bytes;
  if (!npdf_size_mul3((size_t)r->fb.w, (size_t)r->fb.h, r->fb.channels,
                      &out_bytes)) {
    out_bytes = 0;
  }
  *out_size = out_bytes;
  if (context &&
      context->budget >= NPDF_FONT_CACHE_CAP * sizeof(npdf_cached_font)) {
    npdf_render_stash_current_font(r);
    npdf_cached_font *_Nullable __bidi_indexable fcv = npdf_cached_fonts(r);
    if (fcv) {
      size_t retained = NPDF_FONT_CACHE_CAP * sizeof(npdf_cached_font);
      for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; i++) {
        npdf_cached_font* f = &fcv[i];
        size_t bytes = font_bytes(f);
        if ((f->font_name[0] != '#' && f->font_name[0] != '?') || bytes > context->budget - retained)
          npdf_cached_font_clear(f);
        else
          retained += bytes;
      }
      context->fonts = _Take(r->font_cache);
      context->bytes = retained;
    }
  }
  npdf_renderer_release(r);
  if (res_owned_used) npdf_value_destroy(&res_owned);
  free(r);
  return 1;
}

__unsafe int npdf_render_context_region(npdf_render_context* c, uint32_t index,
                               const double* _Nullable __counted_by_or_null(4) crop, double scale,
                               uint32_t max_dimension, npdf_pixel_format format,
                               uint8_t *_Owned _Nullable *out, uint32_t* width, uint32_t* height,
                               size_t* size) {
  if (!c || !out) return 0;
  *out = NULL;
  if (!isfinite(scale) || scale <= 0) return 0;
  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(c->doc, index, &page)) return 0;
  if (crop) {
    const npdf_value* box = npdf_value_dict_get_const(&page, "CropBox");
    if (!box) box = npdf_value_dict_get_const(&page, "MediaBox");
    if (!box || box->kind != NPDF_VALUE_ARRAY || box->array.count < 4) {
      npdf_value_destroy(&page);
      return 0;
    }
    double cr[4] = {0, 0, 0, 0};
    if (crop) {
      for (int j = 0; j < 4; j++) cr[j] = crop[j];
    }
    double r[4];
    for (int j = 0; j < 4; j++) {
      r[j] = npdf_value_as_real(&npdf_array_items((npdf_value *)box)[j]);
      if (!isfinite(cr[j]) || !isfinite(r[j])) {
        npdf_value_destroy(&page);
        return 0;
      }
    }
    double unit = npdf_dict_number(&page, "UserUnit", 1);
    if (unit <= 0 || unit > 75000) unit = 1;
    int rot = (int)fmod(npdf_dict_number(&page, "Rotate", 0), 360);
    if (rot < 0) rot += 360;
    double w = (r[2] - r[0]) * unit, h = (r[3] - r[1]) * unit;
    if (rot == 90 || rot == 270) {
      double swap = w;
      w = h;
      h = swap;
    }
    double left = fmax(0, cr[0]), top = fmax(0, cr[1]),
           right = fmin(w, cr[0] + cr[2]),
           bottom = fmin(h, cr[1] + cr[3]);
    if (right <= left || bottom <= top) {
      npdf_value_destroy(&page);
      return 0;
    }
    double raw[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY};
    for (int j = 0; j < 4; j++) {
      double x = (j & 1 ? right : left) / unit,
             y = (j & 2 ? bottom : top) / unit, px, py;
      if (rot == 90) {
        px = r[0] + y;
        py = r[1] + x;
      } else if (rot == 180) {
        px = r[2] - x;
        py = r[1] + y;
      } else if (rot == 270) {
        px = r[2] - y;
        py = r[3] - x;
      } else {
        px = r[0] + x;
        py = r[3] - y;
      }
      raw[0] = fmin(raw[0], px);
      raw[1] = fmin(raw[1], py);
      raw[2] = fmax(raw[2], px);
      raw[3] = fmax(raw[3], py);
    }
    npdf_value replacement;
    npdf_value_init(&replacement);
    npdf_value_set_array(&replacement);
    for (int j = 0; j < 4; j++) {
      npdf_value v;
      npdf_value_init(&v);
      npdf_value_set_real(&v, raw[j]);
      if (!npdf_value_array_push(&replacement, &v)) {
        npdf_value_destroy(&replacement);
        npdf_value_destroy(&page);
        return 0;
      }
    }
    if (!npdf_value_dict_set(&page, "CropBox", &replacement)) {
      npdf_value_destroy(&replacement);
      npdf_value_destroy(&page);
      return 0;
    }
  }
  if (max_dimension) {
    const npdf_value* box = npdf_value_dict_get_const(&page, "CropBox");
    if (!box) box = npdf_value_dict_get_const(&page, "MediaBox");
    if (box && box->kind == NPDF_VALUE_ARRAY && box->array.count >= 4) {
      double w = npdf_value_as_real(&npdf_array_items((npdf_value *)box)[2]) -
                 npdf_value_as_real(&npdf_array_items((npdf_value *)box)[0]),
             h = npdf_value_as_real(&npdf_array_items((npdf_value *)box)[3]) -
                 npdf_value_as_real(&npdf_array_items((npdf_value *)box)[1]);
      double unit = npdf_dict_number(&page, "UserUnit", 1);
      if (unit <= 0 || unit > 75000) unit = 1;
      double longest = fmax(w, h) * unit;
      if (longest > 0) scale = fmin(scale, max_dimension / longest);
    }
  }
  int ok = npdf_page_render_impl(c, c->doc, &page, scale, format, NULL, 0, out,
                                 width, height, size, NULL, NULL);
  npdf_value_destroy(&page);
  return ok;
}

int npdf_render_context_page(npdf_render_context* c, uint32_t index,
                             double scale, uint32_t maximum,
                             npdf_pixel_format format, uint8_t *_Owned _Nullable *out,
                             uint32_t* width, uint32_t* height, size_t* size) {
  return npdf_render_context_region(c, index, NULL, scale, maximum, format, out,
                                    width, height, size);
}

int npdf_render_context_into(npdf_render_context* c, const npdf_value* page,
                             double scale, npdf_pixel_format format,
                             uint8_t* storage, size_t capacity, uint8_t*_Unchecked _Nullable *out,
                             uint32_t* width, uint32_t* height, size_t* size) {
  if (!c || !storage) return 0;
  int ok = 0;
  __unsafe {
    ok = npdf_page_render_impl(c, c->doc, page, scale, format, storage,
                               capacity, out, width, height, size, NULL, NULL);
  }
  return ok;
}

__unsafe int npdf_page_render_ex(npdf_document* doc, const npdf_value* page_dict,
                        double scale, npdf_pixel_format format, uint8_t *_Owned _Nullable *out,
                        uint32_t* out_width, uint32_t* out_height,
                        size_t* out_size) {
  return npdf_page_render_impl(NULL, doc, page_dict, scale, format, NULL, 0,
                               out, out_width, out_height, out_size, NULL,
                               NULL);
}

int npdf_page_render_into_ex(npdf_document* doc, const npdf_value* page_dict,
                             double scale, npdf_pixel_format format,
                             uint8_t* buffer, size_t buffer_capacity,
                             uint8_t*_Unchecked _Nullable *out, uint32_t* out_width,
                             uint32_t* out_height, size_t* out_size) {
  if (!buffer || buffer_capacity == 0) {
    if (out) *out = NULL;
    return 0;
  }
  return npdf_page_render_impl(NULL, doc, page_dict, scale, format, buffer,
                               buffer_capacity, out, out_width, out_height,
                               out_size, NULL, NULL);
}

int npdf_page_render(npdf_document* doc, const npdf_value* page_dict,
                     double scale, uint8_t *_Owned _Nullable *out, uint32_t* out_width,
                     uint32_t* out_height, size_t* out_size) {
  return npdf_page_render_ex(doc, page_dict, scale, NPDF_PIXEL_FORMAT_RGB, out,
                             out_width, out_height, out_size);
}

__unsafe int npdf_export_page(npdf_document* doc, uint32_t index,
                              const npdf_export_options* _Nullable options,
                              npdf_flate_out* out) {
  npdf_value page;
  npdf_vector vec = {0};
  npdf_memset_bytes(&vec, 0, sizeof(vec));
  npdf_value_init(&page);
  if (!doc || !out || !npdf_document_get_page(doc, index, &page)) return 0;
  uint8_t* __single _Unchecked _Nullable none = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  int ok = npdf_page_render_impl(NULL, doc, &page, 1.0, NPDF_PIXEL_FORMAT_RGB,
                                 NULL, 0, &none, &w, &h, &size, &vec, options) &&
           npdf_vector_finish(&vec, out);
  npdf_vector_destroy(&vec);
  npdf_value_destroy(&page);
  return ok;
}

/* interpret one content stream */
/* Draw an image XObject into the framebuffer at the CTM-mapped unit square. */
/* Read the `idx`-th sample of an image with `bpc` bits per component from the
 * (already-filtered) byte buffer. Bits are packed MSB-first within each byte
 * for bpc < 8; 8-bit uses one byte; 16-bit uses two big-endian bytes. */
/* Bytes per row: rows are padded to whole bytes. 0 on overflow. */
static size_t npdf_image_stride(size_t width, size_t comps, size_t bpc) {
  size_t bits = 0, padded = 0;
  if (!npdf_size_mul3(width, comps, bpc, &bits) ||
      !npdf_size_add(bits, 7, &padded))
    return 0;
  return padded / 8;
}

/* Sample `idx` (component of a pixel, counted along the row) of row `y`; 0
 * outside the data. */
static uint32_t npdf_image_sample(const uint8_t* __counted_by(size) d,
                                  size_t size, size_t stride, size_t y,
                                  size_t idx, int bpc) {
  if (bpc <= 0 || bpc > 16) return 0;
  size_t bitpos = idx * (size_t)bpc;
  size_t first = y * stride + bitpos / 8;
  size_t last = y * stride + (bitpos + (size_t)bpc - 1) / 8;
  if (last >= size) return 0;
  if (bpc == 8) return d[first];
  if (bpc == 16) return ((uint32_t)d[first] << 8) | d[last];
  uint32_t v = 0;
  for (size_t byte = first; byte <= last; ++byte) v = (v << 8) | d[byte];
  size_t below = 7 - (bitpos + (size_t)bpc - 1) % 8; /* bits after the sample */
  return (v >> below) & ((1u << bpc) - 1u);
}


/* Compare a content-stream operator token against a literal. */
static int npdf_tok_op_eq(const npdf_content_token* t,
                          const char* _Noescape __counted_by(litlen) lit,
                          size_t litlen) {
  if (!t || !t->op || (size_t)t->op_len != litlen) return 0;
  if (strlen(t->op) < litlen) return 0;
  const char *__bidi_indexable a = __null_terminated_to_indexable(t->op);
  const char *__bidi_indexable b = npdf_chars_view(lit, litlen);
  for (size_t i = 0; i < litlen; i++)
    if (a[i] != b[i]) return 0;
  return 1;
}
#define NPDF_IMAGE_DECODE_CACHE_MAX_SOURCE (256u * 1024u)
#define NPDF_IMAGE_DECODE_CACHE_MAX_OUTPUT (2u * 1024u * 1024u)

/* The cache key below is the compressed byte string, so only cache a filter
 * configuration whose decoded result is completely determined by those
 * bytes. Other lossless filters may carry DecodeParms (predictors, columns,
 * etc.); equal payloads with different parameters are not interchangeable. */
__unsafe static int npdf_image_stream_cacheable_lossless(const npdf_value* stream) {
  const npdf_value* dict = npdf_value_stream_dict((npdf_value*)stream);
  const npdf_value* filter;
  const npdf_value* params;
  if (!dict || dict->kind != NPDF_VALUE_DICT) return 0;
  filter = npdf_value_dict_get_const(dict, "Filter");
  params = npdf_value_dict_get_const(dict, "DecodeParms");
  if (!params) params = npdf_value_dict_get_const(dict, "DP");
  if (params || !filter || filter->kind != NPDF_VALUE_NAME) return 0;
  const char* name_v = npdf_value_name(filter);
  if (!name_v) return 0;
  return strcmp(name_v, "FlateDecode") == 0 || strcmp(name_v, "Fl") == 0;
}

__unsafe static void npdf_render_clear_image_cache(npdf_renderer* r) {
  for (int i = 0; i < 4; i++) {
    free(r->image_cache[i].source);
    free(r->image_cache[i].decoded);
    npdf_memset_bytes(&r->image_cache[i], 0, sizeof(r->image_cache[i]));
  }
  r->image_cache_count = 0;
}

__unsafe static void npdf_render_store_image_cache(npdf_renderer* r,
                                          const npdf_value* stream,
                                          npdf_decoded_stream* decoded,
                                          int* caller_owns) {
  const uint8_t* source = npdf_value_stream_data(stream);
  size_t source_size = npdf_value_stream_size(stream);
  if (!npdf_image_stream_cacheable_lossless(stream) || !source ||
      source_size > NPDF_IMAGE_DECODE_CACHE_MAX_SOURCE || !decoded->success ||
      !decoded->data || decoded->size > NPDF_IMAGE_DECODE_CACHE_MAX_OUTPUT) {
    return;
  }
  uint8_t* source_copy = (uint8_t*)malloc(source_size > 0 ? source_size : 1);
  if (!source_copy) return;
  if (source_size > 0) npdf_memcpy_bytes(source_copy, source, source_size);
  int idx = (r->image_cache_count < 4) ? (int)r->image_cache_count++
                                       : 0;
  free(r->image_cache[idx].source);
  free(r->image_cache[idx].decoded);
  r->image_cache[idx].source_size = source_size;
  r->image_cache[idx].source = source_copy;
  r->image_cache[idx].decoded_size = decoded->size;
  r->image_cache[idx].decoded = decoded->data;
  if (caller_owns) *caller_owns = 0;
}

__unsafe static void npdf_render_decode_image_stream(
    npdf_renderer* r, const npdf_value* stream, int dct_reduction,
    int* decoded_width, int* decoded_height, int* decoded_channels,
    int allow_cache_store, int* caller_owns, npdf_decoded_stream* out) {
  const uint8_t* source = npdf_value_stream_data(stream);
  size_t source_size = npdf_value_stream_size(stream);
  int cacheable = npdf_image_stream_cacheable_lossless(stream) && source &&
                  source_size <= NPDF_IMAGE_DECODE_CACHE_MAX_SOURCE;
  if (caller_owns) *caller_owns = 1;
  if (decoded_width) *decoded_width = 0;
  if (decoded_height) *decoded_height = 0;
  if (decoded_channels) *decoded_channels = 0;
  if (cacheable) {
    for (size_t i = 0; i < r->image_cache_count; i++) {
      if (source_size == r->image_cache[i].source_size &&
          r->image_cache[i].source &&
          npdf_memcmp_bytes(source, r->image_cache[i].source, source_size) == 0) {
        npdf_decoded_stream cached = {0};
        uint8_t *_Nullable __bidi_indexable cached_view =
            r->image_cache[i].decoded;
        cached.size = r->image_cache[i].decoded_size;
        cached.data = cached_view;
        cached.success = cached.data != NULL;
        if (caller_owns) *caller_owns = 0;
        *out = cached;
        return;
      }
    }
  }

  /* If the cache is full, drop the oldest entry before allocating. */
  if (cacheable && allow_cache_store && r->image_cache_count == 4) {
    free(r->image_cache[0].source);
    free(r->image_cache[0].decoded);
    for (int i = 0; i < 3; i++) r->image_cache[i] = r->image_cache[i + 1];
    npdf_memset_bytes(&r->image_cache[3], 0, sizeof(r->image_cache[3]));
    r->image_cache_count = 3;
  }

  npdf_decoded_stream decoded;
  npdf_document_decode_stream_reduced_dct(
      r->doc, stream, stream->object_number, stream->generation, dct_reduction,
      decoded_width, decoded_height, decoded_channels, &decoded);
  if (cacheable && allow_cache_store) {
    npdf_render_store_image_cache(r, stream, &decoded, caller_owns);
  }
  *out = decoded;
}

/* 1 if the stream's (last) filter is `name`. */
__unsafe static int npdf_stream_last_filter_is(const npdf_value* dict, const char* name) {
  const npdf_value* f = npdf_value_dict_get_const(dict, "Filter");
  if (f && f->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(f) > 0) {
    f = npdf_value_array_get((npdf_value*)f, npdf_value_array_length(f) - 1);
  }
  return f && f->kind == NPDF_VALUE_NAME && npdf_value_name(f) &&
         strcmp(npdf_value_name(f), name) == 0;
}

/* Split interleaved JPX samples into color and optional soft mask planes.
 * Returns 0 if the data is too short or allocation fails. */
__unsafe static int npdf_render_keep_channels(npdf_decoded_stream* dec, int* owned,
                                              size_t pixels, int channels, int keep,
                                              int mode, npdf_decoded_stream *mask) {
  size_t out_size = pixels * (size_t)keep;
  if (keep <= 0 || channels <= keep || dec->size / (size_t)channels < pixels) return 0;
  uint8_t* _Owned _Nullable packed = (uint8_t*)malloc(out_size ? out_size : 1);
  if (!packed) return 0;
  uint8_t *_Owned _Nullable alpha = mode ? malloc(pixels ? pixels : 1) : NULL;
  if (mode && !alpha) {
    free(packed);
    return 0;
  }
  const uint8_t* src = dec->data;
  for (size_t i = 0; i < pixels; ++i) {
    size_t base = i * (size_t)channels;
    if (alpha) alpha[i] = src[base + keep];
    for (int c = 0; c < keep; ++c) {
      uint8_t v = src[base + c];
      packed[i * (size_t)keep + c] = mode == 2 ? npdf_jpx_straight(v, src[base + keep]) : v;
    }
  }
  if (alpha) {
    mask->size = pixels;
    mask->data = alpha;
    mask->success = 1;
  }
  if (*owned) npdf_decoded_stream_destroy(dec);
  dec->size = out_size;
  dec->data = packed;
  dec->success = 1;
  dec->error = NULL;
  *owned = 1;
  return 1;
}

/* Where an image lands: destination pixels, and the image coordinates (u to
 * the right, v up, both 0..1) of the first pixel's center and per step. */
typedef struct {
  int x0, y0, x1, y1;
  double u, v, du_dx, dv_dx, du_dy, dv_dy;
} npdf_image_placement;

/* How much of a pixel a mask lets through, 0 to 1. */
static double npdf_mask_level(const npdf_clip_mask* _Nullable mask, size_t pixel) {
  const uint8_t* _Nullable __bidi_indexable m = npdf_clip_pixels(mask);
  return m ? m[pixel] / 255.0 : 1.0;
}

/* The same for the clip and the soft mask together. */
static double npdf_render_veil(const npdf_renderer* r, size_t pixel) {
  return npdf_mask_level(r->clip_mask, pixel) * npdf_mask_level(r->soft_mask, pixel);
}

static double npdf_render_sheet_color(const npdf_renderer* r, size_t pixel,
                                      uint8_t rgb[3]) {
  if (!r->sheet || pixel >= r->sheet_size / 4) return 0;
  for (size_t k = 0; k < 3; ++k) rgb[k] = r->sheet[pixel * 4 + k];
  return r->sheet[pixel * 4 + 3] / 255.0;
}

/* Paint one framebuffer pixel, honoring blend mode, opacity, clip and
 * soft mask. */
static void npdf_render_put(npdf_renderer* r, size_t pixel,
                            const uint8_t rgb[3], double alpha) {
  uint8_t* _Nullable __bidi_indexable fb = npdf_fb_pixels(&r->fb);
  if (!fb) return;
  alpha *= npdf_render_veil(r, pixel);
  if (!(alpha > 0)) return;
  size_t at = pixel * r->fb.channels;
  uint8_t c[3] = {rgb[0], rgb[1], rgb[2]};
  if (r->sheet_on) alpha *= npdf_render_sheet_color(r, pixel, c);
  if (!(alpha > 0)) return;
  if (r->gs.blend_mode != 0)
    npdf_blend_rgb(c[0], c[1], c[2], fb[at], fb[at + 1], fb[at + 2],
                   r->gs.blend_mode, &c[0], &c[1], &c[2]);
  for (int k = 0; k < 3; k++)
    fb[at + (size_t)k] =
        (uint8_t)(alpha * c[k] + (1.0 - alpha) * fb[at + (size_t)k] + 0.5);
}

/* ------------------------------------------------------------------ */
/* vector export (npdf-export.h)                                       */
/* ------------------------------------------------------------------ */

static void npdf_render_draw_xobject(npdf_renderer* r, const char* name,
                                     const npdf_value* resources, int depth);
static void npdf_render_draw_shading(npdf_renderer* r, const char* name,
                                     const npdf_value* resources, int pattern);
static void npdf_render_draw_tiling_pattern(npdf_renderer* r, const char* name,
                                            const npdf_value* resources);
static void npdf_render_paint_pattern(npdf_renderer* r, int stroke);
static void npdf_render_glyph_path(npdf_renderer* r, npdf_path* out, int glyph,
                                   int code, const double m[6]);
static void npdf_soft_draw(npdf_renderer* r, const npdf_value* group_ref,
                           uint8_t* target, size_t size);

/* Pictures larger than this are thinned out. */
#define NPDF_VEC_IMAGE_PIXELS_MAX ((size_t)16 << 20)

static void npdf_vec_buffer_free(npdf_buffer *_Empties b) {
  npdf_buffer_destroy(b);
}

/* User space, or what `m` maps to it, to device space. */
static void npdf_vec_device(const npdf_renderer* r, const double m[6],
                            double out[6]) {
  const double s = r->view.scale;
  out[0] = s * m[0];
  out[1] = -s * m[1];
  out[2] = s * m[2];
  out[3] = -s * m[3];
  out[4] = s * (m[4] - r->view.x0);
  out[5] = s * (r->view.y1 - m[5]);
}

/* The output, when there is one. */
static npdf_vector* npdf_vec_of(const npdf_renderer* r) {
  __unsafe { return r->vec; }
}

static npdf_vector_paint npdf_vec_paint(const npdf_renderer* r, double opacity) {
  npdf_vector_paint p = {0};
  p.clip = r->clip_mask ? r->clip_mask->vector_id : 0;
  p.mask = r->soft_mask ? r->soft_mask->vector_id : 0;
  p.opacity = opacity * r->gs.group_opacity;
  p.blend = r->gs.blend_mode;
  return p;
}

static void npdf_vec_color(const npdf_renderer* r, int stroke, uint8_t rgb[3]) {
  rgb[0] = (uint8_t)(clamp01(stroke ? r->gs.stroke_r : r->gs.fill_r) * 255 + 0.5);
  rgb[1] = (uint8_t)(clamp01(stroke ? r->gs.stroke_g : r->gs.fill_g) * 255 + 0.5);
  rgb[2] = (uint8_t)(clamp01(stroke ? r->gs.stroke_b : r->gs.fill_b) * 255 + 0.5);
}

static void npdf_vec_path(const npdf_path* path, int stroke,
                          const double* _Nullable __counted_by_or_null(6) m,
                          npdf_buffer* d) {
  const npdf_subpath* _Nullable __bidi_indexable items = npdf_path_items(path);
  for (size_t i = 0; items && i < path->count; ++i) {
    const npdf_pt* _Nullable __bidi_indexable pts = npdf_subpath_pts(&items[i]);
    const size_t n = items[i].count;
    if (!pts || n == 0 || (n == 1 && !(stroke && items[i].closed))) continue;
    npdf_vector_path(d, pts, n, items[i].closed, m, m ? 6 : 3);
    /* A canvas leaves lines of no length out; with caps they are dots. */
    int dot = stroke;
    for (size_t k = 1; dot && k < n; ++k)
      dot = pts[k].x == pts[0].x && pts[k].y == pts[0].y;
    if (dot) npdf_buffer_puts(d, "h.001");
  }
}

/* What a clip lets through at most; the whole surface without one. */
static void npdf_vec_bounds(const npdf_renderer* r, double box[4]) {
  box[0] = box[1] = 0;
  box[2] = r->fb.w;
  box[3] = r->fb.h;
  if (!r->clip_mask) return;
  for (int i = 0; i < 4; ++i) box[i] = r->clip_mask->vector_box[i];
}

__unsafe static void npdf_vec_set_clip(npdf_renderer* r, uint32_t id, int is_box,
                                       const double box[4]) {
  npdf_clip_mask* next = npdf_clip_create(0);
  if (!next) return;
  next->vector_id = id;
  next->vector_is_box = is_box;
  for (int i = 0; i < 4; ++i) next->vector_box[i] = box[i];
  npdf_clip_release(r->clip_mask);
  r->clip_mask = next;
}

static void npdf_vec_clip(npdf_renderer* r, int even_odd) {
  double now[4], box[4];
  npdf_vec_bounds(r, now);
  const uint32_t parent = r->clip_mask ? r->clip_mask->vector_id : 0;
  if (npdf_path_box(&r->path, box)) {
    if (box[0] <= now[0] && box[1] <= now[1] && box[2] >= now[2] &&
        box[3] >= now[3])
      return; /* clips nothing */
    box[0] = fmax(box[0], now[0]);
    box[1] = fmax(box[1], now[1]);
    box[2] = fmax(box[0], fmin(box[2], now[2]));
    box[3] = fmax(box[1], fmin(box[3], now[3]));
    const int whole = !r->clip_mask || r->clip_mask->vector_is_box;
    npdf_vec_set_clip(
        r, npdf_vector_clip_box(npdf_vec_of(r), box, whole ? 0 : parent), whole, box);
    return;
  }
  box[0] = box[1] = INFINITY;
  box[2] = box[3] = -INFINITY;
  const npdf_subpath* _Nullable __bidi_indexable items = npdf_path_items(&r->path);
  for (size_t i = 0; items && i < r->path.count; ++i) {
    const npdf_pt* _Nullable __bidi_indexable pts = npdf_subpath_pts(&items[i]);
    for (size_t k = 0; pts && k < items[i].count; ++k) {
      if (isnan(pts[k].x)) continue; /* marks a curve */
      box[0] = fmin(box[0], pts[k].x);
      box[1] = fmin(box[1], pts[k].y);
      box[2] = fmax(box[2], pts[k].x);
      box[3] = fmax(box[3], pts[k].y);
    }
  }
  box[0] = fmin(now[2], fmax(box[0], now[0]));
  box[1] = fmin(now[3], fmax(box[1], now[1]));
  box[2] = fmax(box[0], fmin(box[2], now[2]));
  box[3] = fmax(box[1], fmin(box[3], now[3]));
  npdf_buffer d = {0};
  npdf_vec_path(&r->path, 0, NULL, &d);
  npdf_vec_set_clip(r, npdf_vector_clip(npdf_vec_of(r), &d, even_odd, parent), 0, box);
  npdf_vec_buffer_free(&d);
}

static void npdf_vec_fill(npdf_renderer* r, int even_odd) {
  uint8_t rgb[3];
  double box[4];
  npdf_vec_color(r, 0, rgb);
  const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  npdf_vector_scope scope;
  if (npdf_path_box(&r->path, box)) {
    npdf_vector_begin(npdf_vec_of(r), &paint, 0, &scope);
    npdf_vector_fill_box(npdf_vec_of(r), box, rgb);
    npdf_vector_end(npdf_vec_of(r), 0, &scope);
    return;
  }
  npdf_buffer d = {0};
  npdf_vec_path(&r->path, 0, NULL, &d);
  if (d.size) {
    npdf_vector_begin(npdf_vec_of(r), &paint, 0, &scope);
    npdf_vector_fill(npdf_vec_of(r), &d, even_odd, rgb);
    npdf_vector_end(npdf_vec_of(r), 0, &scope);
  }
  npdf_vec_buffer_free(&d);
}

/* The lines themselves, in a color. */
static void npdf_vec_stroke_plain(npdf_renderer* r,
                                           const npdf_vector_paint* paint,
                                           const uint8_t rgb[3]) {
  const double user[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, 0, 0};
  double m[6], back[6] = {0};
  npdf_vec_device(r, user, m);
  m[4] = m[5] = 0;
  const double det = m[0] * m[3] - m[1] * m[2];
  const double x = hypot(m[0], m[1]), y = hypot(m[2], m[3]);
  /* A pen that stays round needs no coordinate system of its own. */
  const int round = fabs(m[0] * m[2] + m[1] * m[3]) <= 1e-4 * x * y &&
                    fabs(x - y) <= 1e-4 * fmax(x, y);
  const int own = !round && fabs(det) > 1e-9 * fmax(x, y) * fmax(x, y);
  if (own) {
    back[0] = m[3] / det;
    back[1] = -m[1] / det;
    back[2] = -m[2] / det;
    back[3] = m[0] / det;
  }
  npdf_buffer d = {0};
  npdf_vec_path(&r->path, 1, own ? back : NULL, &d);
  if (d.size) {
    npdf_vector_scope scope;
    const npdf_pen pen = r->gs.pen;
    npdf_vector_begin(npdf_vec_of(r), paint, 0, &scope);
    npdf_vector_stroke(npdf_vec_of(r), &d, &pen,
                       own ? pen.width : pen.width * fmax(x, y),
                       own ? m : NULL, rgb);
    npdf_vector_end(npdf_vec_of(r), 0, &scope);
  }
  npdf_vec_buffer_free(&d);
}

/* What is drawn in between is a shape only, painted with the pattern that is
 * the fill or stroke color. */
typedef struct {
  npdf_gstate gs;
  npdf_clip_mask* _Nullable _Unchecked clip;
  npdf_clip_mask* _Nullable _Unchecked soft;
  npdf_clip_mask* _Unchecked mask;
  npdf_vector_scope scope;
} npdf_vec_shape;

__unsafe static int npdf_vec_shape_begin(npdf_renderer* r, npdf_vec_shape* shape) {
  const uint8_t none[3] = {0, 0, 0};
  shape->mask = npdf_clip_create(0);
  if (!shape->mask) return 0;
  shape->gs = r->gs;
  shape->clip = r->clip_mask;
  shape->soft = r->soft_mask;
  shape->mask->vector_id = npdf_vector_mask_begin(r->vec, 0, none, NULL, &shape->scope);
  r->clip_mask = NULL;
  r->gs.fill_pattern.valid = r->gs.stroke_pattern.valid = 0;
  r->gs.fill_opacity = r->gs.stroke_opacity = r->gs.group_opacity = 1;
  r->gs.blend_mode = 0;
  return 1;
}

__unsafe static void npdf_vec_shape_end(npdf_renderer* r, npdf_vec_shape* shape, int stroke) {
  npdf_vector_mask_end(r->vec, &shape->scope);
  r->gs = shape->gs;
  r->clip_mask = shape->clip;
  r->soft_mask = shape->mask;
  npdf_render_paint_pattern(r, stroke);
  npdf_clip_release(r->soft_mask);
  r->soft_mask = shape->soft;
}

static void npdf_vec_stroke(npdf_renderer* r) {
  uint8_t rgb[3] = {0, 0, 0};
  if (r->path.count == 0) return;
  if (!r->gs.stroke_pattern.valid) {
    npdf_vec_color(r, 1, rgb);
    const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.stroke_opacity);
    npdf_vec_stroke_plain(r, &paint, rgb);
    return;
  }
  /* Lines cannot clip, but can be a mask, within the current one. */
  npdf_vec_shape shape;
  if (!npdf_vec_shape_begin(r, &shape)) return;
  const npdf_vector_paint paint = npdf_vec_paint(r, 1);
  npdf_vec_stroke_plain(r, &paint, rgb);
  npdf_vec_shape_end(r, &shape, 1);
}

__unsafe static void npdf_vec_group(npdf_renderer* r, const char* name,
                                    const npdf_value* resources, int depth) {
  npdf_vector_scope scope;
  const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  const double fill = r->gs.fill_opacity, stroke = r->gs.stroke_opacity;
  const double group = r->gs.group_opacity;
  const int mode = r->gs.blend_mode;
  npdf_clip_mask* clip = r->clip_mask;
  npdf_clip_mask* soft = r->soft_mask;
  npdf_vector_begin(r->vec, &paint, 1, &scope);
  r->gs.fill_opacity = r->gs.stroke_opacity = r->gs.group_opacity = 1.0;
  r->gs.blend_mode = 0;
  r->clip_mask = NULL;
  r->soft_mask = NULL;
  r->group_inline_once = 1;
  npdf_render_draw_xobject(r, name, resources, depth);
  r->group_inline_once = 0;
  npdf_clip_release(r->clip_mask);
  npdf_clip_release(r->soft_mask);
  r->clip_mask = clip;
  r->soft_mask = soft;
  r->gs.fill_opacity = fill;
  r->gs.stroke_opacity = stroke;
  r->gs.group_opacity = group;
  r->gs.blend_mode = mode;
  npdf_vector_end(r->vec, 1, &scope);
}

/* A soft mask; the caller has set the graphics state up. `nothing` stands in
 * for the pixels it would be drawn to. */
static void npdf_vec_mask(npdf_renderer* r, npdf_clip_mask* out,
                                   const npdf_value* group_ref, int luminosity,
                                   const uint8_t back[3], const uint8_t table[256],
                                   uint8_t* nothing) {
  int plain = 1;
  for (int i = 0; i < 256; ++i) plain = plain && table[i] == i;
  npdf_vector_scope scope;
  out->vector_id =
      npdf_vector_mask_begin(npdf_vec_of(r), luminosity, back, plain ? NULL : table, &scope);
  npdf_soft_draw(r, group_ref, nothing, 1);
  npdf_vector_mask_end(npdf_vec_of(r), &scope);
}

/* --- images --- */

typedef struct {
  const uint8_t* _Nullable _Unchecked pixels;
  size_t size, stride;
  uint32_t w, h;
  int n, bpc;
  const npdf_color_space* _Nullable _Unchecked cs;
  double dmin[8], dmax[8];
  int keyed; /* hide samples between these */
  double key_min[8], key_max[8];
  int stencil, inverted;
  const uint8_t* _Nullable _Unchecked mask;
  size_t mask_size, mask_stride;
  uint32_t mask_w, mask_h;
  int mask_bpc, mask_stencil, mask_inverted;
  int photo; /* stored as a JPEG */
  /* The mask as compressed for PNG, if the file has it so */
  const uint8_t* _Nullable _Unchecked mask_png;
  size_t mask_png_size;
} npdf_vec_image_source;

/* Whether a decoded 8-bit gray image is stored just as a PNG file would. */
static int npdf_vec_plain_png(const npdf_renderer* r, const npdf_value* image,
                              uint32_t w, uint32_t h, size_t decoded) {
  const npdf_value* dict = npdf_value_stream_dict_const(image);
  if (!dict) return 0;
  const npdf_value* f = npdf_value_dict_get_const(dict, "Filter");
  const npdf_value* parms = npdf_value_dict_get_const(dict, "DecodeParms");
  int encrypted = 0, flate = 0;
  __unsafe {
    encrypted = npdf_document_has_encryption(r->doc);
    flate = npdf_stream_last_filter_is(dict, "FlateDecode");
  }
  if (parms && parms->kind == NPDF_VALUE_ARRAY)
    parms = npdf_value_array_length(parms) == 1 ? npdf_value_array_get_const(parms, 0) : NULL;
  return !encrypted && flate && npdf_value_stream_data(image) && f && parms &&
         (f->kind == NPDF_VALUE_NAME || npdf_value_array_length(f) == 1) &&
         parms->kind == NPDF_VALUE_DICT && decoded == (size_t)w * h &&
         npdf_dict_number(parms, "Predictor", 1) >= 10 &&
         npdf_dict_number(parms, "Colors", 1) == 1 &&
         npdf_dict_number(parms, "BitsPerComponent", 8) == 8 &&
         npdf_dict_number(parms, "Columns", 1) == w;
}

/* Whether the image is a JPEG file that shows the same on its own, but for its
 * soft mask. */
static int npdf_vec_plain_jpeg(const npdf_renderer* r,
                                        const npdf_value* xo,
                                        const npdf_value* dict,
                                        const npdf_color_space* _Nullable cs,
                                        int64_t bpc) {
  static const char* const others[] = {"DecodeParms", "Decode", "Mask",
                                       "ImageMask",   "F"};
  const npdf_value* f = npdf_value_dict_get_const(dict, "Filter");
  int encrypted = 0;
  __unsafe { encrypted = npdf_document_has_encryption(r->doc); }
  if (!cs || bpc != 8 || !f || encrypted ||
      (f->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(f) != 1) ||
      !npdf_stream_last_filter_is(dict, "DCTDecode") || !npdf_value_stream_data(xo))
    return 0;
  for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); ++i)
    if (npdf_value_dict_get_const(dict, others[i])) return 0;
  return (cs->n_comps == 1 || cs->n_comps == 3) &&
         (cs->kind == NPDF_CS_GRAY || cs->kind == NPDF_CS_RGB ||
          (cs->kind == NPDF_CS_ICCBASED && !cs->profile));
}

/* The image as RGBA, `w` by `h` with samples repeated or skipped. Returns
 * whether any of it is transparent. */
static int npdf_vec_image_rgba(const npdf_vec_image_source* s, uint32_t w,
                                        uint32_t h, uint8_t* out, size_t size) {
  const uint8_t* __bidi_indexable px = NULL;
  const uint8_t* _Nullable __bidi_indexable mask = NULL;
  int indexed = 0;
  __unsafe {
    px = npdf_bytes_view(s->pixels, s->size);
    if (s->mask) mask = npdf_bytes_view(s->mask, s->mask_size);
    indexed = s->cs && s->cs->kind == NPDF_CS_INDEXED;
  }
  uint8_t* __bidi_indexable to = npdf_mut_bytes_view(out, size);
  if (s->n == 1 && s->bpc == 8 && !s->keyed && !mask && s->cs) {
    uint8_t table[256][3];
    for (int i = 0; i < 256; ++i) {
      double red, green, blue;
      double comps[8] = {indexed ? i
                                 : clamp01(s->dmin[0] + i / 255.0 * (s->dmax[0] - s->dmin[0]))};
      __unsafe { npdf_color_to_rgb(s->cs, comps, 1, &red, &green, &blue); }
      table[i][0] = (uint8_t)(clamp01(red) * 255 + 0.5);
      table[i][1] = (uint8_t)(clamp01(green) * 255 + 0.5);
      table[i][2] = (uint8_t)(clamp01(blue) * 255 + 0.5);
    }
    for (uint32_t y = 0; y < h; ++y) {
      const size_t row = (size_t)((uint64_t)y * s->h / h) * s->stride;
      for (uint32_t x = 0; x < w; ++x) {
        const size_t at = row + (size_t)((uint64_t)x * s->w / w);
        const uint8_t v = at < s->size ? px[at] : 0;
        uint8_t* __bidi_indexable p = to + ((size_t)y * w + x) * 4;
        p[0] = table[v][0];
        p[1] = table[v][1];
        p[2] = table[v][2];
        p[3] = 255;
      }
    }
    return 0;
  }
  uint32_t last[8] = {0};
  uint8_t rgb[3] = {0, 0, 0};
  int have_last = 0, clear = 0;
  const double maxval = s->bpc >= 16 ? 65535.0 : (double)((1u << s->bpc) - 1u);
  const double mask_max = (double)((1u << s->mask_bpc) - 1u);
  for (uint32_t y = 0; y < h; ++y) {
    const uint32_t iy = (uint32_t)((uint64_t)y * s->h / h);
    for (uint32_t x = 0; x < w; ++x) {
      const size_t base = (size_t)((uint64_t)x * s->w / w) * (size_t)s->n;
      uint32_t v[8] = {0};
      int same = have_last, keyed = s->keyed;
      for (int i = 0; i < s->n; ++i) {
        v[i] = npdf_image_sample(px, s->size, s->stride, iy, base + (size_t)i, s->bpc);
        same = same && v[i] == last[i];
        if (v[i] < s->key_min[i] || v[i] > s->key_max[i]) keyed = 0;
      }
      if (!same) {
        double comps[8] = {0}, red, green, blue;
        for (int i = 0; i < s->n; ++i) {
          last[i] = v[i];
          comps[i] = indexed
                         ? v[i]
                         : clamp01(s->dmin[i] + v[i] / maxval * (s->dmax[i] - s->dmin[i]));
        }
        if (!s->cs) return 1;
        __unsafe { npdf_color_to_rgb(s->cs, comps, s->n, &red, &green, &blue); }
        rgb[0] = (uint8_t)(clamp01(red) * 255 + 0.5);
        rgb[1] = (uint8_t)(clamp01(green) * 255 + 0.5);
        rgb[2] = (uint8_t)(clamp01(blue) * 255 + 0.5);
        have_last = 1;
      }
      uint8_t alpha = keyed ? 0 : 255;
      if (mask && !keyed) {
        const uint32_t a = npdf_image_sample(
            mask, s->mask_size, s->mask_stride,
            (uint32_t)((uint64_t)y * s->mask_h / h),
            (size_t)((uint64_t)x * s->mask_w / w), s->mask_bpc);
        alpha = s->mask_stencil ? ((a != 0) == s->mask_inverted ? 255 : 0)
                                : (uint8_t)(a / mask_max * 255 + 0.5);
      }
      uint8_t* __bidi_indexable p = to + ((size_t)y * w + x) * 4;
      p[0] = rgb[0];
      p[1] = rgb[1];
      p[2] = rgb[2];
      p[3] = alpha;
      if (alpha != 255) clear = 1;
    }
  }
  return clear;
}

/* Define RGBA pixels as an image. They are overwritten. */
__unsafe static uint32_t npdf_vec_define_rgba(npdf_renderer* r, uint8_t* rgba,
                                              uint32_t w, uint32_t h, int clear,
                                              int photo, uint32_t mask) {
  const uint8_t none[3] = {0, 0, 0};
  const size_t pixels = (size_t)w * h;
  npdf_flate_out file = {0};
  int jpeg = 0, ok = 0;
  uint8_t* __bidi_indexable p = npdf_mut_bytes_view(rgba, pixels * 4);
  if (!clear)
    for (size_t i = 0; i < pixels; ++i)
      for (size_t k = 0; k < 3; ++k) p[i * 3 + k] = p[i * 4 + k];
  const size_t size = pixels * (clear ? 4 : 3);
  const uint8_t* __bidi_indexable data = npdf_bytes_view(rgba, size);
  if (photo && !clear && w < 65536 && h < 65536)
    ok = jpeg = npdf_jpeg_encode(data, size, (int)w, (int)h, 3, 90, 0, &file);
  if (!ok) ok = npdf_vector_png(data, size, w, h, clear ? 4 : 3, none, &file);
  uint32_t id = 0;
  if (ok && file.data)
    id = npdf_vector_image(r->vec, file.data, file.size, jpeg, w, h, mask);
  free(file.data);
  return id;
}

/* What tells apart uses of a stencil mask, whose color is in the picture. */
static uint32_t npdf_vec_stencil_color(const npdf_renderer* r, int stencil) {
  uint8_t rgb[3];
  npdf_vec_color(r, 0, rgb);
  return stencil ? 1u << 24 | (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2] : 0;
}

/* Draw a picture where the unit square is. */
static void npdf_vec_place_image(npdf_renderer* r, const npdf_vector_picture* p) {
  if (!p->id) return;
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f}, m[6];
  const double unit[6] = {1.0 / p->w, 0, 0, -1.0 / p->h, 0, 1};
  npdf_matrix_concat(ctm, unit);
  npdf_vec_device(r, ctm, m);
  npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  /* An image's own soft mask replaces the current one (11.6.5.3). */
  if (p->own_mask) paint.mask = 0;
  npdf_vector_scope scope;
  npdf_vector_begin(npdf_vec_of(r), &paint, 0, &scope);
  /* Like the renderer and others, do not blur a few large pixels. */
  npdf_vector_draw_image(npdf_vec_of(r), p->id, p->w, p->h, m,
                         hypot(m[0], m[1]) >= 3 && hypot(m[2], m[3]) >= 3);
  npdf_vector_end(npdf_vec_of(r), 0, &scope);
}

/* An image's soft mask as a gray image of its own. */
__unsafe static uint32_t npdf_vec_soft_mask(npdf_renderer* r,
                                            const npdf_vec_image_source* s) {
  const uint8_t none[3] = {0, 0, 0};
  size_t w = s->mask_w, h = s->mask_h;
  npdf_flate_out png = {0};
  uint32_t id = 0;
  if (!w || !h) return 0;
  if (s->mask_png) {
    if (npdf_vector_png_wrap(npdf_bytes_view(s->mask_png, s->mask_png_size),
                             s->mask_png_size, s->mask_w, s->mask_h, 1, none, &png) &&
        png.data)
      id = npdf_vector_image(r->vec, png.data, png.size, 0, s->mask_w, s->mask_h, 0);
    free(png.data);
    return id;
  }
  while (w * h > NPDF_VEC_IMAGE_PIXELS_MAX) {
    w = (w + 1) / 2;
    h = (h + 1) / 2;
  }
  if (s->mask_bpc == 8 && w == s->mask_w && h == s->mask_h && s->mask_stride == w &&
      s->mask_size >= w * h) { /* as it is */
    if (npdf_vector_png(npdf_bytes_view(s->mask, w * h), w * h, (uint32_t)w, (uint32_t)h,
                        1, none, &png) && png.data)
      id = npdf_vector_image(r->vec, png.data, png.size, 0, (uint32_t)w, (uint32_t)h, 0);
    free(png.data);
    return id;
  }
  uint8_t* gray = (uint8_t*)malloc(w * h);
  if (!gray) return 0;
  uint8_t* __bidi_indexable to = npdf_mut_bytes_view(gray, w * h);
  const uint8_t* __bidi_indexable from = npdf_bytes_view(s->mask, s->mask_size);
  const double most = (double)((1u << s->mask_bpc) - 1u);
  for (size_t y = 0; y < h; ++y)
    for (size_t x = 0; x < w; ++x) {
      const uint32_t a =
          npdf_image_sample(from, s->mask_size, s->mask_stride, y * s->mask_h / h,
                            x * s->mask_w / w, s->mask_bpc);
      to[y * w + x] = s->mask_bpc == 8 ? (uint8_t)a : (uint8_t)(a / most * 255 + 0.5);
    }
  if (npdf_vector_png(npdf_bytes_view(gray, w * h), w * h, (uint32_t)w, (uint32_t)h, 1,
                      none, &png) && png.data)
    id = npdf_vector_image(r->vec, png.data, png.size, 0, (uint32_t)w, (uint32_t)h, 0);
  free(png.data);
  free(gray);
  return id;
}

/* Draw an image where the unit square is; as the file it is stored as, if
 * `as_is`. */
__unsafe static void npdf_vec_image(npdf_renderer* r, const npdf_vec_image_source* s,
                                    const npdf_value* xo, int as_is, uint32_t w,
                                    uint32_t h) {
  uint32_t id = 0;
  if (r->vec->failed) return;
  /* A photo and its soft mask stay two files: much smaller than one PNG. */
  const uint32_t veil =
      s->photo && s->mask && !s->mask_stencil && !s->keyed ? npdf_vec_soft_mask(r, s) : 0;
  if (as_is && (veil || !s->mask)) {
    const size_t size = npdf_value_stream_size(xo);
    id = npdf_vector_image(r->vec, npdf_bytes_view(npdf_value_stream_data(xo), size),
                           size, 1, w, h, veil);
  } else if (s->stencil) {
    uint8_t rgb[3];
    npdf_flate_out png = {0};
    npdf_vec_color(r, 0, rgb);
    w = s->w;
    h = s->h;
    const size_t row = ((size_t)w + 7) / 8, size = row * h;
    uint8_t* bits = (uint8_t*)malloc(size);
    if (!bits || s->stride != row || s->size < size) {
      free(bits);
      return;
    }
    const uint8_t* __bidi_indexable from = npdf_bytes_view(s->pixels, size);
    for (size_t i = 0; i < size; ++i)
      bits[i] = s->inverted ? from[i] : (uint8_t)~from[i];
    if (npdf_vector_png(npdf_bytes_view(bits, size), size, w, h, 0, rgb, &png) && png.data)
      id = npdf_vector_image(r->vec, png.data, png.size, 0, w, h, 0);
    free(png.data);
    free(bits);
  } else {
    npdf_vec_image_source part = *s;
    if (veil) part.mask = NULL;
    w = part.mask && s->mask_w > s->w ? s->mask_w : s->w;
    h = part.mask && s->mask_h > s->h ? s->mask_h : s->h;
    while ((size_t)w * h > NPDF_VEC_IMAGE_PIXELS_MAX) {
      w = (w + 1) / 2;
      h = (h + 1) / 2;
    }
    const size_t size = (size_t)w * h * 4;
    uint8_t* rgba = (uint8_t*)malloc(size);
    if (!rgba) return;
    int clear = npdf_vec_image_rgba(&part, w, h, rgba, size);
    id = npdf_vec_define_rgba(r, rgba, w, h, clear, s->photo, veil);
    free(rgba);
  }
  const npdf_vector_picture p = {npdf_vec_stencil_color(r, s->stencil), id, w, h,
                                 s->mask && !s->mask_stencil};
  npdf_vector_remember(r->vec, xo->object_number, &p);
  npdf_vec_place_image(r, &p);
}

/* --- shadings and patterns --- */

/* An axial gradient, or a radial one if `circles` is given, in the current
 * coordinate system. Returns 0 if neither format can express it. */
static int npdf_vec_gradient(npdf_renderer* r,
                                      const npdf_value* _Nullable circles,
                                      const double axis[6],
                                      const npdf_color_space* cs,
                                      npdf_function* fn, const double t[2],
                                      int ext0, int ext1,
                                      const double* _Nullable __counted_by_or_null(4) box) {
  double c[6];
  for (int i = 0; i < 6; ++i) {
    c[i] = axis[i];
    if (circles) {
      const npdf_value* v = npdf_value_array_get_const(circles, (size_t)i);
      c[i] = v ? npdf_value_as_real(v) : 0;
    }
    if (!isfinite(c[i])) return 0;
  }
  if (circles && (c[2] < 0 || c[5] < 0 || c[2] == c[5] ||
                  hypot(c[3] - c[0], c[4] - c[1]) > fabs(c[5] - c[2])))
    return 0;
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f}, m[6];
  npdf_vec_device(r, ctm, m);
  if (!(fabs(m[0] * m[3] - m[1] * m[2]) > 1e-12)) return 0;
  uint8_t rgb[257 * 3];
  const int n = cs->n_comps >= 1 && cs->n_comps <= 8 ? cs->n_comps : 3;
  for (int i = 0; i < 257; ++i) {
    const double in[1] = {t[0] + (t[1] - t[0]) * i / 256};
    double out[8] = {0}, red, green, blue;
    npdf_function_eval_n(fn, in, 1, out, 8);
    npdf_color_to_rgb(cs, out, n, &red, &green, &blue);
    rgb[i * 3] = (uint8_t)(clamp01(red) * 255 + 0.5);
    rgb[i * 3 + 1] = (uint8_t)(clamp01(green) * 255 + 0.5);
    rgb[i * 3 + 2] = (uint8_t)(clamp01(blue) * 255 + 0.5);
  }
  npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  if (box) {
    const npdf_pt corners[4] = {{box[0], box[1]}, {box[2], box[1]},
                                {box[2], box[3]}, {box[0], box[3]}};
    npdf_buffer d = {0};
    npdf_vector_path(&d, corners, 4, 1, m, 3);
    paint.clip = npdf_vector_clip(npdf_vec_of(r), &d, 0, paint.clip);
    npdf_vec_buffer_free(&d);
  }
  npdf_vector_scope scope;
  npdf_vector_begin(npdf_vec_of(r), &paint, 0, &scope);
  npdf_vector_gradient(npdf_vec_of(r), circles != NULL, c, m, rgb, ext0, ext1);
  npdf_vector_end(npdf_vec_of(r), 0, &scope);
  return 1;
}

/* RGBA from the same painted over white and over black. Returns 1 if anything
 * is there, 2 if it covers all. */
static int npdf_unmix(const uint8_t* __counted_by(pixels * 3) white,
                      const uint8_t* __counted_by(pixels * 3) black,
                      uint8_t* __counted_by(pixels * 4) rgba, size_t pixels) {
  int clear = 0, any = 0;
  for (size_t i = 0; i < pixels; ++i) {
    const int through = (white[i * 3] - black[i * 3] + white[i * 3 + 1] -
                         black[i * 3 + 1] + white[i * 3 + 2] - black[i * 3 + 2]) / 3;
    const int alpha = 255 - (through < 0 ? 0 : through);
    for (size_t c = 0; c < 3; ++c)
      rgba[i * 4 + c] =
          alpha == 255 ? black[i * 3 + c]
                       : alpha ? (uint8_t)fmin(255, black[i * 3 + c] * 255.0 / alpha) : 0;
    rgba[i * 4 + 3] = (uint8_t)alpha;
    if (alpha) any = 1;
    if (alpha != 255) clear = 1;
  }
  return any ? (clear ? 1 : 2) : 0;
}

/* Other shadings become a picture: painted by the renderer, over white and over
 * black to learn what is transparent. */
__unsafe static void npdf_vec_raster_shading(npdf_renderer* r, const char* name,
                                             const npdf_value* resources,
                                             int pattern) {
  double box[4];
  npdf_vec_bounds(r, box);
  const double left = floor(box[0]), top = floor(box[1]);
  const double width = ceil(box[2]) - left, height = ceil(box[3]) - top;
  if (!(width >= 1 && height >= 1) || r->vec->failed) return;
  const double k = fmin(2, sqrt(4e6 / (width * height)));
  const uint32_t w = (uint32_t)fmax(1, ceil(width * k));
  const uint32_t h = (uint32_t)fmax(1, ceil(height * k));
  const size_t pixels = (size_t)w * h, size = pixels * 3;
  uint8_t* white = (uint8_t*)malloc(size);
  uint8_t* black = (uint8_t*)calloc(size, 1);
  uint8_t* rgba = (uint8_t*)malloc(pixels * 4);
  if (white && black && rgba) {
    npdf_memset_bytes(white, 255, size);
    npdf_vector* _Unchecked vec = r->vec;
    npdf_clip_mask* clip = r->clip_mask;
    npdf_clip_mask* soft = r->soft_mask;
    const npdf_gstate gs = r->gs;
    const npdf_view view = r->view;
    const uint32_t fb_w = r->fb.w, fb_h = r->fb.h;
    r->vec = NULL;
    r->clip_mask = NULL;
    r->soft_mask = NULL;
    r->gs.fill_opacity = r->gs.group_opacity = 1;
    r->gs.blend_mode = 0;
    r->view.x0 += left / view.scale;
    r->view.y1 -= top / view.scale;
    r->view.scale *= k;
    r->fb.w = w;
    r->fb.h = h;
    r->fb.size = size;
    r->fb.pixels = NPDF_VIEW(uint8_t*, white, size);
    npdf_render_draw_shading(r, name, resources, pattern);
    r->fb.size = size;
    r->fb.pixels = NPDF_VIEW(uint8_t*, black, size);
    npdf_render_draw_shading(r, name, resources, pattern);
    r->fb.size = 0;
    r->fb.pixels = NULL;
    r->fb.w = fb_w;
    r->fb.h = fb_h;
    r->view = view;
    r->gs = gs;
    r->clip_mask = clip;
    r->soft_mask = soft;
    r->vec = vec;
    const int drawn = npdf_unmix(npdf_bytes_view(white, size), npdf_bytes_view(black, size),
                                 npdf_mut_bytes_view(rgba, pixels * 4), pixels);
    const uint32_t id = drawn ? npdf_vec_define_rgba(r, rgba, w, h, drawn == 1, 0, 0) : 0;
    if (id) {
      const double m[6] = {1 / k, 0, 0, 1 / k, left, top};
      const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
      npdf_vector_scope scope;
      npdf_vector_begin(r->vec, &paint, 0, &scope);
      npdf_vector_draw_image(r->vec, id, w, h, m, 0);
      npdf_vector_end(r->vec, 0, &scope);
    }
  }
  free(white);
  free(black);
  free(rgba);
}

/* Cells larger than the step show in their neighbors too. */
static int npdf_tile_copies(double side, double step) {
  return (int)fmin(5, fmax(1, ceil(side / step - 0.01)));
}

/* A renderer for a pattern's cell. */
__unsafe static void npdf_tile_renderer(npdf_renderer* tr, const npdf_renderer* r,
                                        const npdf_value* _Nullable resources,
                                        int uncolored) {
  npdf_memset_bytes(tr, 0, sizeof(*tr));
  npdf_gstate_default(&tr->gs);
  npdf_path_init(&tr->path);
  tr->doc = r->doc;
  tr->resources = resources;
  tr->tile_depth = r->tile_depth + 1;
  tr->fb.channels = 3;
  tr->cs_gray = npdf_cs_register(tr, npdf_color_resolve_name(r->doc, "DeviceGray"));
  tr->cs_rgb = npdf_cs_register(tr, npdf_color_resolve_name(r->doc, "DeviceRGB"));
  tr->cs_cmyk = npdf_cs_register(tr, npdf_color_resolve_name(r->doc, "DeviceCMYK"));
  tr->gs.fill_cs = tr->cs_gray;
  tr->gs.stroke_cs = tr->cs_gray;
  npdf_value_init(&tr->pending_cs_obj);
  npdf_matrix_identity(tr->text_matrix);
  tr->gs.text_hscale = 1;
  if (uncolored) {
    tr->fixed_color = 1;
    tr->gs.fill_r = tr->gs.stroke_r = r->pattern_tint[0];
    tr->gs.fill_g = tr->gs.stroke_g = r->pattern_tint[1];
    tr->gs.fill_b = tr->gs.stroke_b = r->pattern_tint[2];
  }
}

/* Cover the clip with a tiling pattern, whose cell stays vectors. */
__unsafe static void npdf_vec_tiling(npdf_renderer* r, const double box[4],
                                     double xstep, double ystep,
                                     const double matrix[6],
                                     const npdf_value* _Nullable resources,
                                     const uint8_t* __counted_by(size) content,
                                     size_t size, int uncolored) {
  const double w = box[2] - box[0], h = box[3] - box[1];
  if (r->vec->failed || !isfinite(xstep + ystep + w + h) || xstep > 1e6 || ystep > 1e6)
    return;
  double base[6] = {1, 0, 0, 1, 0, 0}, m[6];
  if (r->pattern_base_set)
    for (int i = 0; i < 6; ++i) base[i] = r->pattern_base[i];
  const double flip[6] = {1, 0, 0, -1, box[0], box[3]};
  npdf_matrix_concat(base, matrix);
  npdf_matrix_concat(base, flip);
  npdf_vec_device(r, base, m);
  if (!(fabs(m[0] * m[3] - m[1] * m[2]) > 1e-12)) return;
  const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  npdf_vector_scope object, cell;
  npdf_vector_begin(r->vec, &paint, 0, &object);
  uint32_t id = npdf_vector_pattern_begin(r->vec, m, xstep, ystep, &cell);
  const int across = npdf_tile_copies(w, xstep);
  const int down = npdf_tile_copies(h, ystep);
  for (int i = 0; i < across * down; ++i) {
    npdf_renderer *tr = (npdf_renderer *)calloc(1, sizeof(*tr));
    if (!tr) continue;
    npdf_tile_renderer(tr, r, resources, uncolored);
    tr->vec = r->vec;
    tr->view.x0 = box[0] + i % across * xstep;
    tr->view.y1 = box[3] - i / across * ystep;
    tr->view.scale = 1;
    tr->fb.w = tr->view.fw = (uint32_t)fmin(NPDF_FB_MAX_DIM, ceil(xstep));
    tr->fb.h = tr->view.fh = (uint32_t)fmin(NPDF_FB_MAX_DIM, ceil(ystep));
    const double x = -(i % across) * xstep, y = -(i / across) * ystep;
    const double edge[4] = {fmax(0, x), fmax(0, y), fmin(xstep, x + w), fmin(ystep, y + h)};
    if (edge[0] > 0 || edge[1] > 0 || edge[2] < xstep || edge[3] < ystep)
      npdf_vec_set_clip(tr, npdf_vector_clip_box(tr->vec, edge, 0), 1, edge);
    if (edge[2] > edge[0] && edge[3] > edge[1])
      npdf_render_process(tr, content, size, tr->resources, 0);
    npdf_renderer_release(tr);
    free(tr);
  }
  npdf_vector_pattern_end(r->vec, id, &cell);
  npdf_vector_end(r->vec, 0, &object);
}

/* --- text --- */

static void npdf_vec_run_flush(npdf_renderer* r, npdf_vector_run* run) {
  uint8_t rgb[3];
  if (!run->count) return;
  npdf_vec_color(r, 0, rgb);
  const npdf_vector_paint paint = npdf_vec_paint(r, r->gs.fill_opacity);
  npdf_vector_scope scope;
  npdf_vector_begin(npdf_vec_of(r), &paint, 0, &scope);
  npdf_vector_run_flush(npdf_vec_of(r), run, rgb);
  npdf_vector_end(npdf_vec_of(r), 0, &scope);
}

/* Add a glyph; `m` takes font units to device space. */
static void npdf_vec_glyph(npdf_renderer* r, npdf_vector_run* run,
                                    npdf_t1_cached_glyph* cg, int code,
                                    const double m[6]) {
  static const double font_units[6] = {1, 0, 0, 1, 0, 0};
  if (!r->vec) return;
  if (!cg->vector_id) {
    npdf_path outline;
    npdf_buffer d = {0};
    npdf_path_init(&outline);
    npdf_render_glyph_path(r, &outline, cg->glyph, code, font_units);
    npdf_vec_path(&outline, 0, NULL, &d);
    cg->vector_id = d.size ? npdf_vector_glyph(npdf_vec_of(r), &d) : UINT32_MAX;
    npdf_vec_buffer_free(&d);
    npdf_path_destroy(&outline);
  }
  if (cg->vector_id == UINT32_MAX || npdf_vec_of(r)->failed) return;
  if (!npdf_vector_run_add(run, cg->vector_id, m)) {
    npdf_vec_run_flush(r, run);
    npdf_vector_run_add(run, cg->vector_id, m);
  }
}

/* The text a glyph stands for, shown at (x, y) in text space; `width` is not
 * yet scaled horizontally. */
static void npdf_vec_text(npdf_renderer* r,
                                   const uint8_t* __counted_by(size) utf8,
                                   size_t size, double x, double y, double width) {
  const double* tm = r->text_matrix;
  const double em = r->gs.font_size;
  if (r->hidden_from || em == 0) return;
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f}, m[6];
  const double text[6] = {tm[0] * em * r->gs.text_hscale,
                          tm[1] * em * r->gs.text_hscale,
                          tm[2] * em,
                          tm[3] * em,
                          x + tm[2] * r->gs.text_rise,
                          y + tm[3] * r->gs.text_rise};
  npdf_matrix_concat(ctm, text);
  npdf_vec_device(r, ctm, m);
  const double dir[2] = {m[0], m[1]}, up[2] = {m[2], m[3]};
  npdf_vector_text(npdf_vec_of(r), utf8, size, m[4], m[5], dir, up, width / em);
}


/* Paint a stencil mask in the fill color. Bitmap fonts draw every glyph this
 * way, mostly far smaller than stored, so pixels are averaged. */
static void npdf_render_draw_stencil(npdf_renderer* r,
                                     const uint8_t* __counted_by(size) bits,
                                     size_t size, uint32_t w, uint32_t h,
                                     int inverted,
                                     const npdf_image_placement* at) {
  size_t stride = npdf_image_stride(w, 1, 1);
  uint8_t color[3] = {(uint8_t)(clamp01(r->gs.fill_r) * 255 + 0.5),
                      (uint8_t)(clamp01(r->gs.fill_g) * 255 + 0.5),
                      (uint8_t)(clamp01(r->gs.fill_b) * 255 + 0.5)};
  double opacity = r->gs.fill_opacity * r->gs.group_opacity;
  /* Stencil samples per destination pixel, along each destination axis. */
  double across = hypot(at->du_dx * w, at->dv_dx * h);
  double down = hypot(at->du_dy * w, at->dv_dy * h);
  int nx = across > 0.5 ? (int)fmin(4.0, fmax(2.0, ceil(across))) : 1;
  int ny = down > 0.5 ? (int)fmin(4.0, fmax(2.0, ceil(down))) : 1;
  /* Glyph-sized masks get soft outer edges. Larger ones may be strips of one
   * picture, where those would show as seams: they cover whole pixels. */
  int soft = at->x1 - at->x0 <= 32 || at->y1 - at->y0 <= 32;
  for (int y = at->y0; y < at->y1; ++y) {
    for (int x = at->x0; x < at->x1; ++x) {
      size_t pixel = (size_t)y * r->fb.w + (size_t)x;
      const uint8_t* _Nullable __bidi_indexable clip =
          npdf_clip_pixels(r->clip_mask);
      if (clip && !clip[pixel]) continue;
      double u = at->u + (x - at->x0) * at->du_dx + (y - at->y0) * at->du_dy;
      double v = at->v + (x - at->x0) * at->dv_dx + (y - at->y0) * at->dv_dy;
      if (!soft && (u < 0.0 || u >= 1.0 || v <= 0.0 || v > 1.0)) continue;
      int painted = 0, inside = 0;
      for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
          double ox = (i + 0.5) / nx - 0.5, oy = (j + 0.5) / ny - 0.5;
          double su = u + ox * at->du_dx + oy * at->du_dy;
          double sv = v + ox * at->dv_dx + oy * at->dv_dy;
          if (!(su >= 0.0 && su < 1.0 && sv > 0.0 && sv <= 1.0)) continue;
          size_t ix = (size_t)(su * w), iy = (size_t)((1.0 - sv) * h);
          if (ix >= w) ix = w - 1;
          if (iy >= h) iy = h - 1;
          ++inside;
          /* 0 is painted, unless /Decode is [1 0] (8.9.6.2) */
          painted +=
              (npdf_image_sample(bits, size, stride, iy, ix, 1) != 0) == inverted;
        }
      }
      int total = soft ? nx * ny : inside;
      if (painted > 0)
        npdf_render_put(r, pixel, color, opacity * painted / total);
    }
  }
}

/* Paint the current fill pattern over the whole page, aside, unless it is there
 * already, and have shapes take their color from it. Without memory for that
 * they keep the plain color. */
__unsafe static void npdf_render_sheet_begin(npdf_renderer* r) {
  const npdf_sheet_key* old = &r->sheet_key;
  const npdf_pattern_color* p = &r->gs.fill_pattern;
  const size_t pixels = (size_t)r->fb.w * r->fb.h, size = pixels * 3;
  int same = r->sheet && old->pattern.valid && old->pattern.resources == p->resources &&
             strcmp(old->pattern.name, p->name) == 0 && old->w == r->fb.w &&
             old->h == r->fb.h && old->x0 == r->view.x0 && old->y1 == r->view.y1 &&
             old->scale == r->view.scale;
  for (int i = 0; i < 6; ++i) same = same && old->pattern.base[i] == p->base[i];
  for (int i = 0; i < 3; ++i) same = same && old->pattern.tint[i] == p->tint[i];
  if (!same) {
    free(r->sheet);
    r->sheet = NULL;
    r->sheet_size = 0;
    r->sheet_key.pattern.valid = 0;
    uint8_t* white = NULL;
    uint8_t* black = NULL;
    uint8_t* rgba = NULL;
    if (pixels <= (size_t)32 << 20) {
      white = (uint8_t*)malloc(size);
      black = (uint8_t*)calloc(size, 1);
      rgba = (uint8_t*)malloc(pixels * 4);
    }
    if (white && black && rgba) {
      npdf_memset_bytes(white, 255, size);
      npdf_clip_mask* clip = r->clip_mask;
      npdf_clip_mask* soft = r->soft_mask;
      const npdf_gstate gs = r->gs;
      const npdf_fb fb = r->fb;
      r->clip_mask = r->soft_mask = NULL;
      r->gs.fill_opacity = r->gs.group_opacity = 1;
      r->gs.blend_mode = 0;
      r->fb.channels = 3;
      for (int pass = 0; pass < 2; ++pass) {
        uint8_t* __bidi_indexable to = npdf_mut_bytes_view(pass ? black : white, size);
        r->fb.size = size;
        r->fb.pixels = to;
        npdf_render_paint_pattern(r, 0);
      }
      npdf_unmix(npdf_bytes_view(white, size), npdf_bytes_view(black, size),
                 npdf_mut_bytes_view(rgba, pixels * 4), pixels);
      r->fb = fb;
      r->gs = gs;
      r->clip_mask = clip;
      r->soft_mask = soft;
      r->sheet_size = pixels * 4;
      r->sheet = rgba;
      r->sheet_key = (npdf_sheet_key){*p, r->fb.w, r->fb.h, r->view.x0, r->view.y1,
                                      r->view.scale};
      rgba = NULL;
    }
    free(white);
    free(black);
    free(rgba);
  }
  r->sheet_on = r->sheet != NULL;
  r->gs.fill_pattern.valid = r->gs.stroke_pattern.valid = 0;
}

/* Before resources are freed that the pattern came from. */
static void npdf_render_sheet_forget(npdf_renderer* r) {
  r->sheet_key.pattern.valid = 0;
}

__unsafe static void npdf_render_draw_image_inner(npdf_renderer* r, const npdf_value* xo,
                                   const npdf_value* resources);

__unsafe static void npdf_render_draw_image(npdf_renderer* r, const npdf_value* xo,
                                   const npdf_value* resources) {
  const npdf_value* dict = npdf_value_stream_dict((npdf_value*)xo);
  if (!dict) return;
  const npdf_value* imv = npdf_value_dict_get_const(dict, "ImageMask");
  int is_imagemask =
      imv && ((imv->kind == NPDF_VALUE_BOOL && imv->boolean) ||
              (imv->kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(imv) != 0));
  if (!is_imagemask || !r->gs.fill_pattern.valid) {
    npdf_render_draw_image_inner(r, xo, resources);
    return;
  }
  const npdf_gstate saved_gs = r->gs;
  npdf_vec_shape shape;
  if (r->vec) {
    if (!npdf_vec_shape_begin(r, &shape)) return;
    r->gs.fill_pattern.valid = 0;
    npdf_render_draw_image_inner(r, xo, resources);
    r->gs = saved_gs;
    npdf_vec_shape_end(r, &shape, 0);
  } else {
    npdf_render_sheet_begin(r);
    r->gs.fill_pattern.valid = 0;
    npdf_render_draw_image_inner(r, xo, resources);
    r->sheet_on = 0;
    r->gs = saved_gs;
  }
}

__unsafe static void npdf_render_draw_image_inner(npdf_renderer* r, const npdf_value* xo,
                                   const npdf_value* resources) {
  const npdf_value* dict = npdf_value_stream_dict((npdf_value*)xo);
  const npdf_value* w_v = npdf_value_dict_get_const(dict, "Width");
  const npdf_value* h_v = npdf_value_dict_get_const(dict, "Height");
  const npdf_value* bpc_v = npdf_value_dict_get_const(dict, "BitsPerComponent");
  if (!w_v || !h_v || w_v->kind != NPDF_VALUE_NUMBER ||
      h_v->kind != NPDF_VALUE_NUMBER) {
    return;
  }
  int64_t iw64, ih64;
  if (!npdf_double_to_int64(npdf_value_as_real(w_v), &iw64) ||
      !npdf_double_to_int64(npdf_value_as_real(h_v), &ih64) || iw64 <= 0 ||
      ih64 <= 0 || iw64 > (int64_t)UINT32_MAX || ih64 > (int64_t)UINT32_MAX) {
    return;
  }
  uint32_t iw = (uint32_t)iw64;
  uint32_t ih = (uint32_t)ih64;
  int64_t bpc = bpc_v && bpc_v->kind == NPDF_VALUE_NUMBER
                    ? npdf_value_as_integer(bpc_v)
                    : 8;
  /* /ImageMask: 1-bit stencil painted with the current fill color. */
  const npdf_value* imv = npdf_value_dict_get_const(dict, "ImageMask");
  int is_imagemask =
      imv &&
      ((imv->kind == NPDF_VALUE_BOOL && imv->boolean) ||
       (imv->kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(imv) != 0));
  if (is_imagemask) bpc = 1; /* the entry is optional then */
  if (bpc <= 0 || bpc > 16) return;
  if (iw == 0 || ih == 0 || (int64_t)iw * ih > 50000000) return;
  /* Resolve visibility before decoding. It avoids touching compressed data for
   * clipped/off-page images and gives DCTDecode an output-resolution target. */
  double corner_x[4], corner_y[4];
  const double corner_u[4] = {0.0, 1.0, 0.0, 1.0};
  const double corner_v[4] = {0.0, 0.0, 1.0, 1.0};
  for (int i = 0; i < 4; ++i) {
    double tx = r->gs.a * corner_u[i] + r->gs.c * corner_v[i] + r->gs.e;
    double ty = r->gs.b * corner_u[i] + r->gs.d * corner_v[i] + r->gs.f;
    npdf_view_map(&r->view, tx, ty, &corner_x[i], &corner_y[i]);
  }
  double min_x = corner_x[0], max_x = corner_x[0];
  double min_y = corner_y[0], max_y = corner_y[0];
  for (int i = 1; i < 4; ++i) {
    if (corner_x[i] < min_x) min_x = corner_x[i];
    if (corner_x[i] > max_x) max_x = corner_x[i];
    if (corner_y[i] < min_y) min_y = corner_y[i];
    if (corner_y[i] > max_y) max_y = corner_y[i];
  }
  double determinant = r->gs.a * r->gs.d - r->gs.b * r->gs.c;
  if (!isfinite(min_x) || !isfinite(max_x) || !isfinite(min_y) ||
      !isfinite(max_y) || !isfinite(determinant) ||
      fabs(determinant) <= 1e-15 || max_x <= 0.0 || max_y <= 0.0 ||
      min_x >= (double)r->fb.w || min_y >= (double)r->fb.h) {
    return;
  }
  /* The visibility test above bounds every value converted to int to the
   * framebuffer extent, avoiding undefined/trapping float-to-int casts for a
   * malicious CTM with otherwise finite but enormous coordinates. */
  int dst_x0 = min_x <= 0.0 ? 0 : (int)floor(min_x);
  int dst_y0 = min_y <= 0.0 ? 0 : (int)floor(min_y);
  int dst_x1 = max_x >= (double)r->fb.w ? (int)r->fb.w : (int)ceil(max_x);
  int dst_y1 = max_y >= (double)r->fb.h ? (int)r->fb.h : (int)ceil(max_y);
  if (dst_x0 >= dst_x1 || dst_y0 >= dst_y1) {
    return;
  }
  if (r->vec) {
    npdf_vector_picture known;
    if (npdf_vector_recall(r->vec, xo->object_number,
                           npdf_vec_stencil_color(r, is_imagemask), &known)) {
      npdf_vec_place_image(r, &known);
      return;
    }
  }
  double displayed_u =
      hypot(corner_x[1] - corner_x[0], corner_y[1] - corner_y[0]);
  double displayed_v =
      hypot(corner_x[2] - corner_x[0], corner_y[2] - corner_y[0]);
  int dct_reduction = 1;
  for (int candidate = 8; candidate >= 2; candidate /= 2) {
    /* Retain at least 1.25 source samples per destination pixel in each image
     * axis. DCT reduction is therefore invisible at normal viewer scales while
     * avoiding enormous full-resolution JPEG planes for print-resolution art.
     */
    if (ceil((double)iw / candidate) >= displayed_u * 1.25 &&
        ceil((double)ih / candidate) >= displayed_v * 1.25) {
      dct_reduction = candidate;
      break;
    }
  }

  /* Color space: explicit entry (name or array) or infer from data size. */
  const npdf_value* cs_obj = npdf_value_dict_get_const(dict, "ColorSpace");
  npdf_color_space* cs = NULL;
  int n = 0;
  if (is_imagemask) cs_obj = NULL;
  if (cs_obj) {
    cs = npdf_color_resolve(r->doc, cs_obj, resources);
  }
  if (cs) {
    n = cs->n_comps;
  } else {
    size_t total = (size_t)iw * (size_t)ih * (size_t)bpc;
    total = (total + 7) / 8;
    if (bpc == 8) {
      uint64_t b1 = (uint64_t)iw * ih * 1;
      uint64_t b4 = (uint64_t)iw * ih * 4;
      if (total == b1)
        n = 1;
      else if (total == b4)
        n = 4;
      else
        n = 3;
    } else {
      n = 1;
    }
    cs = npdf_color_resolve_name(
        r->doc, n == 4 ? "DeviceCMYK" : (n == 1 ? "DeviceGray" : "DeviceRGB"));
  }
  if (n <= 0 || n > 8) {
    npdf_color_space_destroy(cs);
    return;
  }

  int jpeg_as_is = 0;
  if (r->vec) {
    /* All pixels; or just a look at a file that goes out as it is. */
    jpeg_as_is = npdf_vec_plain_jpeg(r, xo, dict, cs, bpc);
    dct_reduction = jpeg_as_is ? 8 : 1;
  }
  int decoded_width = 0, decoded_height = 0, decoded_channels = 0;
  int dec_owned = 1;
  npdf_decoded_stream dec = {0};
  npdf_render_decode_image_stream(
      r, xo, dct_reduction, &decoded_width, &decoded_height, &decoded_channels,
      0, &dec_owned, &dec);
  npdf_decoded_stream smdec = {0};
  /* JPXDecode: samples are always 8-bit, and the component count comes from
   * the codestream; /ColorSpace may be absent (PDF 32000-1 7.4.9). */
  if (dec.success && decoded_channels > 0 && npdf_stream_last_filter_is(dict, "JPXDecode")) {
    bpc = 8;
    int mode = npdf_jpx_alpha_mode(dict, decoded_channels);
    if (!cs_obj) {
      npdf_color_space_destroy(cs);
      n = mode ? decoded_channels - 1 : (decoded_channels >= 4 ? 4 : (decoded_channels == 2 ? 1 : decoded_channels));
      cs = npdf_color_resolve_name(
          r->doc, n == 4 ? "DeviceCMYK" : (n == 1 ? "DeviceGray" : "DeviceRGB"));
      if (!cs) {
        if (dec_owned) npdf_decoded_stream_destroy(&dec);
        return;
      }
    }
    if (decoded_channels != n + 1 || npdf_value_dict_get_const(dict, "SMask") ||
        npdf_value_dict_get_const(dict, "Mask")) mode = 0;
    if (decoded_channels > n) {
      if (!npdf_render_keep_channels(&dec, &dec_owned,
                                     (size_t)decoded_width * (size_t)decoded_height,
                                     decoded_channels, n, mode, &smdec)) {
        npdf_color_space_destroy(cs);
        if (dec_owned) npdf_decoded_stream_destroy(&dec);
        return;
      }
    }
    if (decoded_channels > n) decoded_channels = n;
  }
  uint32_t sample_iw = iw;
  uint32_t sample_ih = ih;
  if (decoded_width > 0 && decoded_height > 0) {
    sample_iw = (uint32_t)decoded_width;
    sample_ih = (uint32_t)decoded_height;
  }
  size_t need = 0;
  size_t stride = npdf_image_stride(sample_iw, (size_t)n, (size_t)bpc);
  int valid_size =
      stride > 0 && npdf_size_mul(stride, (size_t)sample_ih, &need);
  if (!valid_size || !dec.success || dec.size < need ||
      (decoded_channels > 0 && decoded_channels != n)) {
    npdf_decoded_stream_destroy(&smdec);
    npdf_color_space_destroy(cs);
    if (dec_owned) npdf_decoded_stream_destroy(&dec);
    return;
  }
  const uint8_t* _Nullable __bidi_indexable px = dec.data;
  if (!px) {
    npdf_decoded_stream_destroy(&smdec);
    npdf_color_space_destroy(cs);
    if (dec_owned) npdf_decoded_stream_destroy(&dec);
    return;
  }

  /* /Decode array: [dmin0 dmax0 ...] applied per component. */
  double dmin[8], dmax[8];
  const npdf_value* decode = npdf_value_dict_get_const(dict, "Decode");
  for (int i = 0; i < n; ++i) {
    dmin[i] = 0.0;
    dmax[i] = 1.0;
    if (decode && decode->kind == NPDF_VALUE_ARRAY) {
      const npdf_value* lo =
          npdf_value_array_get((npdf_value*)decode, (size_t)(2 * i));
      const npdf_value* hi =
          npdf_value_array_get((npdf_value*)decode, (size_t)(2 * i + 1));
      if (lo) dmin[i] = npdf_value_as_real(lo);
      if (hi) dmax[i] = npdf_value_as_real(hi);
    }
  }
  uint32_t maxval =
      (bpc >= 16) ? 65535u : (bpc >= 8 ? 255u : (uint32_t)((1u << bpc) - 1));

  /* /Mask: [min max ...] per component hides the samples in those ranges; a
   * stream is a stencil saying which parts to paint, handled with /SMask. */
  const npdf_value* mask = npdf_value_dict_get_const(dict, "Mask");
  npdf_value mask_owned;
  npdf_value_init(&mask_owned);
  if (mask && mask->kind == NPDF_VALUE_REFERENCE)
    mask = npdf_resolve_copy(r->doc, mask, &mask_owned) ? &mask_owned : NULL;
  double key_min[8], key_max[8];
  int have_mask = 0;
  if (mask && mask->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(mask) >= 2 * (size_t)n) {
    have_mask = 1;
    for (int i = 0; i < n; ++i) {
      const npdf_value* lo =
          npdf_value_array_get_const(mask, 2 * (size_t)i);
      const npdf_value* hi =
          npdf_value_array_get_const(mask, 2 * (size_t)i + 1);
      key_min[i] = lo ? npdf_value_as_real(lo) : 0.0;
      key_max[i] = hi ? npdf_value_as_real(hi) : -1.0;
    }
  }
  /* /SMask: soft-mask alpha (single-component, 8-bit assumed). */
  const npdf_value* smask = npdf_value_dict_get_const(dict, "SMask");
  int smdec_owned = 1;
  int have_smask = smdec.success;
  uint32_t smask_iw = have_smask ? sample_iw : iw;
  uint32_t smask_ih = have_smask ? sample_ih : ih;
  int smask_bpc = 8;
  int smask_stencil = 0, smask_inverted = 0;
  if (!smask && mask && mask->kind == NPDF_VALUE_STREAM) {
    smask = mask;
    smask_stencil = 1;
  }
  npdf_value sm;
  npdf_value_init(&sm);
  if (smask) {
    if (smask->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(
          r->doc, smask->ref.object_number, smask->ref.generation, &ro);
      if (ro.success) npdf_value_move(&sm, &ro.value);
      npdf_resolved_object_destroy(&ro);
    } else {
      npdf_value_copy(&sm, smask);
    }
    if (sm.kind == NPDF_VALUE_STREAM) {
      const npdf_value* smdict = npdf_value_stream_dict(&sm);
      const npdf_value* smw = npdf_value_dict_get_const(smdict, "Width");
      const npdf_value* smh = npdf_value_dict_get_const(smdict, "Height");
      int64_t smw64 = smw && smw->kind == NPDF_VALUE_NUMBER
                          ? npdf_value_as_integer(smw)
                          : (int64_t)iw;
      int64_t smh64 = smh && smh->kind == NPDF_VALUE_NUMBER
                          ? npdf_value_as_integer(smh)
                          : (int64_t)ih;
      if (smw64 > 0 && smh64 > 0 && smw64 <= UINT32_MAX &&
          smh64 <= UINT32_MAX) {
        smask_iw = (uint32_t)smw64;
        smask_ih = (uint32_t)smh64;
      }
      const npdf_value* smb = npdf_value_dict_get_const(smdict, "BitsPerComponent");
      int64_t bits = smb && smb->kind == NPDF_VALUE_NUMBER
                         ? npdf_value_as_integer(smb)
                         : 8;
      if (smask_stencil) {
        const npdf_value* smd = npdf_value_dict_get_const(smdict, "Decode");
        const npdf_value* first =
            smd && smd->kind == NPDF_VALUE_ARRAY
                ? npdf_value_array_get_const(smd, 0)
                : NULL;
        smask_inverted = first && npdf_value_as_real(first) > 0.5;
        bits = 1;
      }
      int smask_channels = 0;
      npdf_render_decode_image_stream(r, &sm, 1, NULL, NULL, &smask_channels,
                                      dec_owned, &smdec_owned, &smdec);
      if (smask_channels > 0) bits = 8; /* JPEG and JPEG 2000 */
      size_t smask_need = 0;
      smask_bpc = bits > 0 && bits <= 16 ? (int)bits : 8;
      have_smask =
          smdec.success &&
          npdf_size_mul(npdf_image_stride(smask_iw, 1, (size_t)smask_bpc),
                        (size_t)smask_ih, &smask_need) &&
          smdec.size >= smask_need;
    }
  }

  const uint8_t* _Nullable __bidi_indexable smv = smdec.data;
  if (!smv) have_smask = 0;

  size_t smask_stride = npdf_image_stride(smask_iw, 1, (size_t)smask_bpc);
  double smask_max = (double)((1u << smask_bpc) - 1u);

  if (r->vec) {
    npdf_vec_image_source src;
    npdf_memset_bytes(&src, 0, sizeof(src));
    src.pixels = px;
    src.size = dec.size;
    src.stride = stride;
    src.w = sample_iw;
    src.h = sample_ih;
    src.n = n;
    src.bpc = (int)bpc;
    src.cs = cs;
    src.stencil = is_imagemask;
    src.inverted = dmin[0] > dmax[0];
    for (int i = 0; i < n; ++i) {
      src.dmin[i] = dmin[i];
      src.dmax[i] = dmax[i];
      src.key_min[i] = have_mask ? key_min[i] : 0;
      src.key_max[i] = have_mask ? key_max[i] : 0;
    }
    src.keyed = have_mask;
    if (have_smask) {
      src.mask = smv;
      src.mask_size = smdec.size;
      src.mask_stride = smask_stride;
      src.mask_w = smask_iw;
      src.mask_h = smask_ih;
      src.mask_bpc = smask_bpc;
      src.mask_stencil = smask_stencil;
      src.mask_inverted = smask_inverted;
    }
    if (smask && have_smask && smask_bpc == 8 &&
        npdf_vec_plain_png(r, &sm, smask_iw, smask_ih, smdec.size)) {
      src.mask_png = npdf_value_stream_data(&sm);
      src.mask_png_size = npdf_value_stream_size(&sm);
    }
    src.photo = npdf_stream_last_filter_is(dict, "DCTDecode");
    if (!is_imagemask || decoded_channels == 0)
      npdf_vec_image(r, &src, xo, jpeg_as_is, iw, ih);
    dst_y1 = dst_y0; /* done */
    is_imagemask = 0;
  }

  /* Rasterize destination pixels and inverse-map their centers into the
   * source image. The previous source-driven loop touched every embedded
   * pixel and repeatedly overwrote the same framebuffer pixel when a large
   * image was downsampled. This makes work proportional to the visible image
   * area and also handles rotated/sheared image matrices without holes. */
  {
    const double inv_scale = 1.0 / r->view.scale;
    const double du_dx = r->gs.d * inv_scale / determinant;
    const double dv_dx = -r->gs.b * inv_scale / determinant;
    const double du_dy = r->gs.c * inv_scale / determinant;
    const double dv_dy = -r->gs.a * inv_scale / determinant;
    double page_x = r->view.x0 + ((double)dst_x0 + 0.5) * inv_scale;
    double page_y = r->view.y1 - ((double)dst_y0 + 0.5) * inv_scale;
    double rel_x = page_x - r->gs.e;
    double rel_y = page_y - r->gs.f;
    double row_u = (r->gs.d * rel_x - r->gs.c * rel_y) / determinant;
    double row_v = (-r->gs.b * rel_x + r->gs.a * rel_y) / determinant;
    if (is_imagemask) {
      npdf_image_placement place = {dst_x0, dst_y0, dst_x1, dst_y1, row_u,
                                    row_v,  du_dx,  dv_dx,  du_dy,  dv_dy};
      if (decoded_channels == 0)
        npdf_render_draw_stencil(r, npdf_bytes_view(px, dec.size), dec.size,
                                 sample_iw, sample_ih, dmin[0] > dmax[0], &place);
      dst_y1 = dst_y0; /* done */
    }
    for (int py = dst_y0; py < dst_y1; ++py) {
      double u = row_u;
      double v = row_v;
      for (int pxc = dst_x0; pxc < dst_x1; ++pxc, u += du_dx, v += dv_dx) {
        if (u < 0.0 || u >= 1.0 || v <= 0.0 || v > 1.0) continue;
        uint32_t ix = (uint32_t)(u * (double)sample_iw);
        uint32_t iy = (uint32_t)((1.0 - v) * (double)sample_ih);
        if (ix >= sample_iw) ix = sample_iw - 1;
        if (iy >= sample_ih) iy = sample_ih - 1;
        size_t base = (size_t)ix * (size_t)n;
        double comps[8];
        int keyed = have_mask;
        for (int i = 0; i < n; ++i) {
          uint32_t s = npdf_image_sample(px, dec.size, stride, iy,
                                         base + (size_t)i, (int)bpc);
          if (keyed && !((double)s >= key_min[i] && (double)s <= key_max[i]))
            keyed = 0;
          if (cs && cs->kind == NPDF_CS_INDEXED) {
            comps[0] = (double)s; /* raw index into lookup table */
          } else {
            double norm = maxval > 0 ? (double)s / (double)maxval : 0.0;
            comps[i] = dmin[i] + norm * (dmax[i] - dmin[i]);
            if (comps[i] < 0) comps[i] = 0;
            if (comps[i] > 1) comps[i] = 1;
          }
        }
        if (keyed) continue;
        double rr, gg, bb;
        npdf_color_to_rgb(cs, comps, n, &rr, &gg, &bb);
        uint8_t cr = (uint8_t)(clamp01(rr) * 255 + 0.5);
        uint8_t cg = (uint8_t)(clamp01(gg) * 255 + 0.5);
        uint8_t cb = (uint8_t)(clamp01(bb) * 255 + 0.5);

        size_t fbi = ((size_t)py * r->fb.w + (size_t)pxc);
        if (r->clip_mask && !r->clip_mask->pixels[fbi]) continue;
        size_t dst = fbi * r->fb.channels;
        uint8_t dr = cr, dg = cg, db = cb;
        if (have_smask) {
          uint32_t smx = (uint32_t)(u * (double)smask_iw);
          uint32_t smy = (uint32_t)((1.0 - v) * (double)smask_ih);
          if (smx >= smask_iw) smx = smask_iw - 1;
          if (smy >= smask_ih) smy = smask_ih - 1;
          uint32_t sa = npdf_image_sample(smv, smdec.size, smask_stride, smy,
                                          smx, smask_bpc);
          double alpha = (double)sa / smask_max;
          if (smask_stencil) {
            if ((sa != 0) != smask_inverted) continue;
            alpha = 1.0;
          }
          uint8_t br = npdf_fb_pixels(&r->fb)[dst], bg = npdf_fb_pixels(&r->fb)[dst + 1],
                  bbk = npdf_fb_pixels(&r->fb)[dst + 2];
          dr = (uint8_t)(cr * alpha + br * (1.0 - alpha) + 0.5);
          dg = (uint8_t)(cg * alpha + bg * (1.0 - alpha) + 0.5);
          db = (uint8_t)(cb * alpha + bbk * (1.0 - alpha) + 0.5);
        }
        if (r->gs.blend_mode != 0) {
          npdf_blend_rgb(dr, dg, db, npdf_fb_pixels(&r->fb)[dst],
                         npdf_fb_pixels(&r->fb)[dst + 1], npdf_fb_pixels(&r->fb)[dst + 2],
                         r->gs.blend_mode, &dr, &dg, &db);
        }
        {
          double opacity = r->gs.fill_opacity * r->gs.group_opacity;
          /* An image's own soft mask replaces the current one (11.6.5.3). */
          opacity *= !have_smask || smask_stencil
                         ? npdf_render_veil(r, fbi)
                         : npdf_mask_level(r->clip_mask, fbi);
          if (opacity < 1.0) {
            dr = (uint8_t)(opacity * dr + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[dst] + 0.5);
            dg = (uint8_t)(opacity * dg + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[dst + 1] + 0.5);
            db = (uint8_t)(opacity * db + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[dst + 2] + 0.5);
          }
        }
        npdf_fb_pixels(&r->fb)[dst] = dr;
        npdf_fb_pixels(&r->fb)[dst + 1] = dg;
        npdf_fb_pixels(&r->fb)[dst + 2] = db;
      }
      row_u += du_dy;
      row_v += dv_dy;
    }
  }
  npdf_value_destroy(&sm);
  npdf_value_destroy(&mask_owned);
  if (smdec_owned) npdf_decoded_stream_destroy(&smdec);
  if (dec_owned) npdf_render_store_image_cache(r, xo, &dec, &dec_owned);
  if (dec_owned) npdf_decoded_stream_destroy(&dec);
  npdf_color_space_destroy(cs);
}


typedef struct {
  npdf_renderer* _Nullable _Unchecked r;
  int type;
  const npdf_value* _Nullable _Unchecked coords_v;
  const npdf_value* _Nullable _Unchecked domain;
  npdf_color_space* _Nullable _Unchecked cs_reg;
  npdf_function* _Nullable _Unchecked fn;
  double t0, t1;
  int ext0, ext1;
  double sh_matrix[6];
  double x0, y0, x1, y1;
  double dx_axis, dy_axis, len2;
  double bx0, by0, bx1, by1;
  double invdet;
  int has_bbox;
  double opacity;
  uint32_t x_start, x_end;
} npdf_shading_job;

static void npdf_shading_paint_row(npdf_shading_job* job, uint32_t py);

typedef struct { npdf_shading_job* _Unchecked job; uint32_t y0, y1; } npdf_shading_range;

#if !defined(_OPENMP)
#if defined(_WIN32)
typedef HANDLE npdf_thread_t;
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
typedef thrd_t npdf_thread_t;
#else
typedef pthread_t npdf_thread_t;
#endif

static void npdf_shading_paint_range(npdf_shading_range* range) {
  __unsafe {
    for (uint32_t py = range->y0; py < range->y1; py++)
      npdf_shading_paint_row(range->job, py);
  }
}

#if defined(_WIN32)
__unsafe static DWORD WINAPI npdf_shading_thread_func(LPVOID arg) {
  npdf_shading_paint_range((npdf_shading_range*)arg);
  return 0;
}
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
__unsafe static int npdf_shading_thread_func(void* arg) {
  npdf_shading_paint_range((npdf_shading_range*)arg);
  return 0;
}
#else
__unsafe static void* npdf_shading_thread_func(void* arg) {
  npdf_shading_paint_range((npdf_shading_range*)arg);
  return NULL;
}
#endif
#endif

static void npdf_shading_paint_row(npdf_shading_job* job, uint32_t py);


__unsafe static void npdf_shading_paint_row(npdf_shading_job* job, uint32_t py) {
  npdf_renderer* r = job->r;
  for (uint32_t px = job->x_start; px < job->x_end; px++) {
    /* framebuffer -> page space */
    double page_x = r->view.x0 + ((double)px + 0.5) / r->view.scale;
    double page_y = r->view.y1 - ((double)py + 0.5) / r->view.scale;
    /* inverse CTM -> user space */
    double rel_x = page_x - r->gs.e;
    double rel_y = page_y - r->gs.f;
    double ux = (r->gs.d * rel_x - r->gs.c * rel_y) * job->invdet;
    double uy = (-r->gs.b * rel_x + r->gs.a * rel_y) * job->invdet;
    if (job->has_bbox) {
      if (ux < job->bx0 || ux > job->bx1 || uy < job->by0 || uy > job->by1) continue;
    }
    double t = 0;
    double in[2] = {0, 0};
    int ninputs = 1;
    if (job->type == 1) {
      double detm = job->sh_matrix[0] * job->sh_matrix[3] - job->sh_matrix[1] * job->sh_matrix[2];
      if (fabs(detm) < 1e-15) continue;
      double u = (job->sh_matrix[3] * (ux - job->sh_matrix[4]) -
                  job->sh_matrix[2] * (uy - job->sh_matrix[5])) / detm;
      double v = (-job->sh_matrix[1] * (ux - job->sh_matrix[4]) +
                  job->sh_matrix[0] * (uy - job->sh_matrix[5])) / detm;
      double xmin = job->t0, xmax = job->t1, ymin = 0, ymax = 1;
      if (job->domain && job->domain->kind == NPDF_VALUE_ARRAY &&
          npdf_value_array_length((npdf_value*)job->domain) >= 4) {
        xmin = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->domain, 0));
        xmax = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->domain, 1));
        ymin = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->domain, 2));
        ymax = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->domain, 3));
      }
      if (u < xmin || u > xmax || v < ymin || v > ymax) continue;
      in[0] = u;
      in[1] = v;
      ninputs = 2;
    } else if (job->type == 2) {
      t = ((ux - job->x0) * job->dx_axis + (uy - job->y0) * job->dy_axis) / job->len2;
    } else {
      double cx0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 0));
      double cy0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 1));
      double r0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 2));
      double cx1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 3));
      double cy1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 4));
      double r1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)job->coords_v, 5));
      double ax = ux - cx0, ay = uy - cy0;
      double bx = cx1 - cx0, by = cy1 - cy0;
      double dr = r1 - r0;
      double A = bx * bx + by * by - dr * dr;
      double B = 2.0 * (ax * bx + ay * by - r0 * dr);
      double C = ax * ax + ay * ay - r0 * r0;
      if (fabs(A) < 1e-12) {
        if (fabs(B) < 1e-12) {
          if (C > 0) continue;
          t = 0;
        } else {
          t = -C / B;
        }
      } else {
        double disc = B * B - 4.0 * A * C;
        if (disc < 0) continue;
        double s1 = (-B + sqrt(disc)) / (2.0 * A);
        double s2 = (-B - sqrt(disc)) / (2.0 * A);
        if (s1 >= 0 && s1 <= 1) t = s1;
        else if (s2 >= 0 && s2 <= 1) t = s2;
        else t = (fabs(s1 - 0.5) < fabs(s2 - 0.5)) ? s1 : s2;
      }
    }
    if (job->type != 1) {
      if (t < 0) {
        if (!job->ext0) continue;
        t = 0;
      } else if (t > 1) {
        if (!job->ext1) continue;
        t = 1;
      }
      in[0] = job->t0 + t * (job->t1 - job->t0);
      ninputs = 1;
    }
    double out[8] = {0};
    npdf_function_eval_n(job->fn, in, ninputs == 2 ? 2 : 1, out, 8);
    int ncomp = job->cs_reg ? job->cs_reg->n_comps : 3;
    if (ncomp < 1 || ncomp > 8) ncomp = 3;
    double rr, gg, bb;
    npdf_color_to_rgb(job->cs_reg, out, ncomp, &rr, &gg, &bb);
    uint8_t cr = (uint8_t)(clamp01(rr) * 255 + 0.5);
    uint8_t cg = (uint8_t)(clamp01(gg) * 255 + 0.5);
    uint8_t cb = (uint8_t)(clamp01(bb) * 255 + 0.5);
    size_t mi = (size_t)py * r->fb.w + px;
    if (r->clip_mask && !r->clip_mask->pixels[mi]) continue;
    const double opacity = job->opacity * npdf_render_veil(r, mi);
    size_t off = mi * r->fb.channels;
    uint8_t dr = cr, dg = cg, db = cb;
    if (r->gs.blend_mode != 0) {
      npdf_blend_rgb(dr, dg, db, npdf_fb_pixels(&r->fb)[off],
                     npdf_fb_pixels(&r->fb)[off + 1], npdf_fb_pixels(&r->fb)[off + 2],
                     r->gs.blend_mode, &dr, &dg, &db);
    }
    if (opacity < 1.0) {
      dr = (uint8_t)(opacity * dr + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[off] + 0.5);
      dg = (uint8_t)(opacity * dg + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[off + 1] + 0.5);
      db = (uint8_t)(opacity * db + (1.0 - opacity) * npdf_fb_pixels(&r->fb)[off + 2] + 0.5);
    }
    npdf_fb_pixels(&r->fb)[off] = dr;
    npdf_fb_pixels(&r->fb)[off + 1] = dg;
    npdf_fb_pixels(&r->fb)[off + 2] = db;
  }
}

/* ------------------------------------------------------------------ */
/* Mesh shadings (ISO 32000-1 8.7.4.5.5-8): types 4-7.                   */

#define NPDF_MESH_MAX_COLOR 8
#define NPDF_MESH_MAX_VERTICES 1000000

typedef struct {
  double x, y;                      /* shading space */
  double c[NPDF_MESH_MAX_COLOR];    /* colour components, or t when there is a Function */
} npdf_mesh_vertex;

typedef struct {
  const uint8_t* _Unchecked __counted_by_or_null(size) data;
  size_t size;
  size_t bit; /* next bit, MSB first */
} npdf_mesh_bits;

/* `__unsafe` only for following the borrow; bounds come from size. */
static inline const uint8_t *_Nullable __bidi_indexable
npdf_mesh_bits_data(const npdf_mesh_bits *b) {
  __unsafe { return b->data; }
}

static int npdf_mesh_read(npdf_mesh_bits* b, int nbits, uint32_t* out) {
  uint64_t v = 0;
  const uint8_t *_Nullable __bidi_indexable d = npdf_mesh_bits_data(b);
  if (nbits <= 0 || nbits > 32 || !d) return 0;
  if (b->bit + (size_t)nbits > b->size * 8u) return 0;
  for (int i = 0; i < nbits; i++) {
    size_t byte = b->bit >> 3;
    int shift = 7 - (int)(b->bit & 7u);
    v = (v << 1) | ((d[byte] >> shift) & 1u);
    b->bit++;
  }
  *out = (uint32_t)v;
  return 1;
}

static void npdf_mesh_align(npdf_mesh_bits* b) { b->bit = (b->bit + 7u) & ~(size_t)7u; }

typedef struct {
  npdf_renderer* _Unchecked r;
  npdf_color_space* _Nullable _Unchecked cs;
  npdf_function* _Nullable _Unchecked fn;
  int ncolor;       /* values per vertex: 1 with a Function, else the space's components */
  int bpc, bpcoord, bpflag;
  double decode[4 + 2 * NPDF_MESH_MAX_COLOR];
  double opacity;
  double left; /* pixels that may still be painted */
} npdf_mesh_ctx;

/* Read x, y and the colour values of one vertex (no flag). */
static int npdf_mesh_read_point(const npdf_mesh_ctx* m, npdf_mesh_bits* b,
                                         double* x, double* y) {
  uint32_t rx, ry;
  if (!npdf_mesh_read(b, m->bpcoord, &rx) || !npdf_mesh_read(b, m->bpcoord, &ry)) return 0;
  double maxc = m->bpcoord >= 32 ? 4294967295.0 : (double)((1ull << m->bpcoord) - 1u);
  *x = m->decode[0] + rx * (m->decode[1] - m->decode[0]) / maxc;
  *y = m->decode[2] + ry * (m->decode[3] - m->decode[2]) / maxc;
  return 1;
}

static int npdf_mesh_read_color(const npdf_mesh_ctx* m, npdf_mesh_bits* b,
                                         double* __counted_by(NPDF_MESH_MAX_COLOR) c) {
  double maxv = (double)((1ull << m->bpc) - 1u);
  for (int k = 0; k < m->ncolor; k++) {
    uint32_t raw;
    if (!npdf_mesh_read(b, m->bpc, &raw)) return 0;
    double lo = m->decode[4 + 2 * k], hi = m->decode[5 + 2 * k];
    c[k] = lo + raw * (hi - lo) / maxv;
  }
  return 1;
}

/* Paint one shaded sample at framebuffer pixel (px, py). */
__unsafe static void npdf_mesh_put(const npdf_mesh_ctx* m, uint32_t px, uint32_t py,
                                   const double* __counted_by(NPDF_MESH_MAX_COLOR) c) {
  npdf_renderer* r = m->r;
  size_t mi = (size_t)py * r->fb.w + px;
  if (r->clip_mask && !r->clip_mask->pixels[mi]) return;
  double out[NPDF_MESH_MAX_COLOR] = {0};
  int ncomp = m->cs ? m->cs->n_comps : 3;
  if (ncomp < 1 || ncomp > NPDF_MESH_MAX_COLOR) ncomp = 3;
  if (m->fn) {
    double t[1] = {c[0]};
    npdf_function_eval_n(m->fn, t, 1, out, NPDF_MESH_MAX_COLOR);
  } else {
    for (int k = 0; k < ncomp && k < m->ncolor; k++) out[k] = c[k];
  }
  double rr, gg, bb;
  npdf_color_to_rgb(m->cs, out, ncomp, &rr, &gg, &bb);
  uint8_t dr = (uint8_t)(clamp01(rr) * 255 + 0.5);
  uint8_t dg = (uint8_t)(clamp01(gg) * 255 + 0.5);
  uint8_t db = (uint8_t)(clamp01(bb) * 255 + 0.5);
  const double opacity = m->opacity * npdf_render_veil(r, mi);
  size_t off = mi * r->fb.channels;
  uint8_t* __bidi_indexable fbp = npdf_fb_pixels(&r->fb);
  if (r->gs.blend_mode != 0) {
    npdf_blend_rgb(dr, dg, db, fbp[off], fbp[off + 1], fbp[off + 2], r->gs.blend_mode, &dr,
                   &dg, &db);
  }
  if (opacity < 1.0) {
    dr = (uint8_t)(opacity * dr + (1.0 - opacity) * fbp[off] + 0.5);
    dg = (uint8_t)(opacity * dg + (1.0 - opacity) * fbp[off + 1] + 0.5);
    db = (uint8_t)(opacity * db + (1.0 - opacity) * fbp[off + 2] + 0.5);
  }
  fbp[off] = dr;
  fbp[off + 1] = dg;
  fbp[off + 2] = db;
}

/* Shading space -> framebuffer through the CTM and the view. */
static void npdf_mesh_to_device(const npdf_renderer* r, double x, double y,
                                         double* dx, double* dy) {
  double ux = r->gs.a * x + r->gs.c * y + r->gs.e;
  double uy = r->gs.b * x + r->gs.d * y + r->gs.f;
  npdf_view_map(&r->view, ux, uy, dx, dy);
}

/* Gouraud-shade one triangle (pixel centres inside, colours interpolated
 * barycentrically in shading space). */
static void npdf_mesh_triangle(npdf_mesh_ctx* m, const npdf_mesh_vertex* a,
                                        const npdf_mesh_vertex* b,
                                        const npdf_mesh_vertex* c) {
  const npdf_renderer* r = NULL;
  __unsafe { r = m->r; }
  double ax, ay, bx, by, cx, cy;
  m->left -= 1;
  npdf_mesh_to_device(r, a->x, a->y, &ax, &ay);
  npdf_mesh_to_device(r, b->x, b->y, &bx, &by);
  npdf_mesh_to_device(r, c->x, c->y, &cx, &cy);
  double area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
  if (fabs(area) < 1e-12) return;
  double minx = fmin(ax, fmin(bx, cx)), maxx = fmax(ax, fmax(bx, cx));
  double miny = fmin(ay, fmin(by, cy)), maxy = fmax(ay, fmax(by, cy));
  if (maxx < 0 || maxy < 0 || minx >= r->fb.w || miny >= r->fb.h) return;
  int x0 = (int)floor(fmax(minx, 0.0)), x1 = (int)ceil(fmin(maxx, (double)r->fb.w));
  int y0 = (int)floor(fmax(miny, 0.0)), y1 = (int)ceil(fmin(maxy, (double)r->fb.h));
  double inv = 1.0 / area;
  /* A small tolerance closes hairline gaps between adjacent triangles. */
  const double eps = -1e-9;
  const double slope[3] = {(by - cy) * inv, (cy - ay) * inv, (ay - by) * inv};
  for (int py = y0; py < y1; py++) {
    double sy = py + 0.5;
    /* Where all three weights can be positive, and a pixel around it */
    double from = x0, to = x1;
    const double left0 = ((bx - x0) * (cy - sy) - (cx - x0) * (by - sy)) * inv;
    const double left1 = ((cx - x0) * (ay - sy) - (ax - x0) * (cy - sy)) * inv;
    const double left[3] = {left0, left1, 1.0 - left0 - left1};
    for (int i = 0; i < 3; i++) {
      const double zero = x0 - left[i] / slope[i];
      if (slope[i] > 0) from = fmax(from, floor(zero) - 1);
      if (slope[i] < 0) to = fmin(to, ceil(zero) + 1);
    }
    m->left -= 1;
    if (!(from < to)) continue;
    m->left -= to - from;
    if (m->left < 0) return;
    for (int px = (int)from; px < (int)to; px++) {
      double sx = px + 0.5;
      double w0 = ((bx - sx) * (cy - sy) - (cx - sx) * (by - sy)) * inv;
      double w1 = ((cx - sx) * (ay - sy) - (ax - sx) * (cy - sy)) * inv;
      double w2 = 1.0 - w0 - w1;
      if (w0 < eps || w1 < eps || w2 < eps) continue;
      double col[NPDF_MESH_MAX_COLOR];
      for (int k = 0; k < m->ncolor; k++)
        col[k] = w0 * a->c[k] + w1 * b->c[k] + w2 * c->c[k];
      npdf_mesh_put(m, (uint32_t)px, (uint32_t)py, col);
    }
  }
}

static double npdf_bern(int i, double t) {
  double s = 1.0 - t;
  switch (i) {
    case 0: return s * s * s;
    case 1: return 3.0 * t * s * s;
    case 2: return 3.0 * t * t * s;
    default: return t * t * t;
  }
}

/* p[i][j] = p_ij of 8.7.4.5.8 (i along u, j along v); corner colours
 * col[0] = c00, col[1] = c03, col[2] = c33, col[3] = c30. */
typedef struct {
  double px[4][4], py[4][4];
  double col[4][NPDF_MESH_MAX_COLOR];
} npdf_mesh_patch;

/* Coons patch: derive the four interior points (8.7.4.5.7). */
static void npdf_mesh_coons_interior(npdf_mesh_patch* p) {
  for (int k = 0; k < 2; k++) {
    double (*q)[4] = k == 0 ? p->px : p->py;
    q[1][1] = (-4 * q[0][0] + 6 * (q[0][1] + q[1][0]) - 2 * (q[0][3] + q[3][0]) +
               3 * (q[3][1] + q[1][3]) - q[3][3]) / 9.0;
    q[1][2] = (-4 * q[0][3] + 6 * (q[0][2] + q[1][3]) - 2 * (q[0][0] + q[3][3]) +
               3 * (q[3][2] + q[1][0]) - q[3][0]) / 9.0;
    q[2][1] = (-4 * q[3][0] + 6 * (q[3][1] + q[2][0]) - 2 * (q[3][3] + q[0][0]) +
               3 * (q[0][1] + q[2][3]) - q[0][3]) / 9.0;
    q[2][2] = (-4 * q[3][3] + 6 * (q[3][2] + q[2][3]) - 2 * (q[3][0] + q[0][3]) +
               3 * (q[0][2] + q[2][0]) - q[0][0]) / 9.0;
  }
}

static void npdf_mesh_paint_patch(npdf_mesh_ctx* m, const npdf_mesh_patch* p) {
  /* Subdivide finely enough that each cell is a few device pixels. */
  double minx = 1e300, maxx = -1e300, miny = 1e300, maxy = -1e300;
  const npdf_renderer* r = NULL;
  __unsafe { r = m->r; }
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++) {
      double dx, dy;
      npdf_mesh_to_device(r, p->px[i][j], p->py[i][j], &dx, &dy);
      minx = fmin(minx, dx); maxx = fmax(maxx, dx);
      miny = fmin(miny, dy); maxy = fmax(maxy, dy);
    }
  double extent = fmax(maxx - minx, maxy - miny);
  /* Clamp in double: a huge or non-finite extent must not reach the int
   * conversion (UB). NaN fails the >= test and takes the minimum. */
  double cells = ceil(extent / 3.0);
  int n = !(cells >= 2.0) ? 2 : (cells > 64.0 ? 64 : (int)cells);
  npdf_mesh_vertex *grid =
      (npdf_mesh_vertex *)calloc(65 * 65, sizeof(npdf_mesh_vertex));
  if (!grid) return;
  for (int iu = 0; iu <= n; iu++) {
    double u = (double)iu / n;
    for (int iv = 0; iv <= n; iv++) {
      double v = (double)iv / n;
      npdf_mesh_vertex* g = &grid[iu * 65 + iv];
      double x = 0, y = 0;
      for (int i = 0; i < 4; i++) {
        double bu = npdf_bern(i, u);
        for (int j = 0; j < 4; j++) {
          double w = bu * npdf_bern(j, v);
          x += w * p->px[i][j];
          y += w * p->py[i][j];
        }
      }
      g->x = x;
      g->y = y;
      for (int k = 0; k < m->ncolor; k++) {
        /* bilinear: c00 (0,0), c03 (0,1), c33 (1,1), c30 (1,0) */
        g->c[k] = (1 - u) * (1 - v) * p->col[0][k] + (1 - u) * v * p->col[1][k] +
                  u * v * p->col[2][k] + u * (1 - v) * p->col[3][k];
      }
    }
  }
  for (int iu = 0; iu < n; iu++)
    for (int iv = 0; iv < n; iv++) {
      const npdf_mesh_vertex* v00 = &grid[iu * 65 + iv];
      const npdf_mesh_vertex* v01 = &grid[iu * 65 + iv + 1];
      const npdf_mesh_vertex* v10 = &grid[(iu + 1) * 65 + iv];
      const npdf_mesh_vertex* v11 = &grid[(iu + 1) * 65 + iv + 1];
      npdf_mesh_triangle(m, v00, v10, v11);
      npdf_mesh_triangle(m, v00, v11, v01);
    }
  free(grid);
}

/* Paint shading types 4-7 from the stream `shading` (dict = its dictionary). */
__unsafe static void npdf_render_draw_mesh(npdf_renderer* r, const npdf_value* shading,
                                           const npdf_value* dict, int type,
                                           const npdf_value* resources) {
  npdf_mesh_ctx m;
  npdf_memset_bytes(&m, 0, sizeof(m));
  m.r = r;
  m.opacity = r->gs.fill_opacity * r->gs.group_opacity;
  /* Damaged meshes can cover the page thousands of times. */
  m.left = 5e6 + 10.0 * r->fb.w * r->fb.h;
  if (fabs(r->gs.a * r->gs.d - r->gs.b * r->gs.c) < 1e-15) return;

  const npdf_value* bpc_v = npdf_value_dict_get_const(dict, "BitsPerComponent");
  const npdf_value* bpk_v = npdf_value_dict_get_const(dict, "BitsPerCoordinate");
  const npdf_value* bpf_v = npdf_value_dict_get_const(dict, "BitsPerFlag");
  m.bpc = bpc_v ? (int)npdf_value_as_integer(bpc_v) : 0;
  m.bpcoord = bpk_v ? (int)npdf_value_as_integer(bpk_v) : 0;
  m.bpflag = bpf_v ? (int)npdf_value_as_integer(bpf_v) : 0;
  if (m.bpc < 1 || m.bpc > 16 || m.bpcoord < 1 || m.bpcoord > 32) return;
  if (type != 5 && (m.bpflag < 2 || m.bpflag > 8)) return;
  int per_row = 0;
  if (type == 5) {
    const npdf_value* vpr = npdf_value_dict_get_const(dict, "VerticesPerRow");
    per_row = vpr ? (int)npdf_value_as_integer(vpr) : 0;
    if (per_row < 2) return;
  }

  npdf_value cs_owned, fn_owned;
  npdf_value_init(&cs_owned);
  npdf_value_init(&fn_owned);
  const npdf_value* cs_use = npdf_value_dict_get_const(dict, "ColorSpace");
  if (cs_use && npdf_resolve_copy(r->doc, cs_use, &cs_owned)) cs_use = &cs_owned;
  npdf_color_space* cs = cs_use ? npdf_color_resolve(r->doc, cs_use, resources) : NULL;
  if (!cs) cs = npdf_color_resolve_name(r->doc, "DeviceRGB");
  m.cs = npdf_cs_register(r, cs);
  const npdf_value* fn_use = npdf_value_dict_get_const(dict, "Function");
  if (fn_use && npdf_resolve_copy(r->doc, fn_use, &fn_owned)) fn_use = &fn_owned;
  if (fn_use) m.fn = npdf_function_parse(r->doc, fn_use);
  int ncomp = m.cs ? m.cs->n_comps : 3;
  m.ncolor = m.fn ? 1 : ncomp;
  const npdf_value* dec_v = npdf_value_dict_get_const(dict, "Decode");
  size_t need = 4u + 2u * (size_t)m.ncolor;
  if (m.ncolor < 1 || m.ncolor > NPDF_MESH_MAX_COLOR || !dec_v ||
      dec_v->kind != NPDF_VALUE_ARRAY || npdf_value_array_length(dec_v) < need) {
    if (m.fn) npdf_function_destroy(m.fn);
    npdf_value_destroy(&fn_owned);
    npdf_value_destroy(&cs_owned);
    return;
  }
  for (size_t k = 0; k < need; k++)
    m.decode[k] = npdf_value_as_real(npdf_value_array_get((npdf_value*)dec_v, k));

  npdf_decoded_stream dec;
  npdf_document_decode_stream(r->doc, shading, shading->object_number, shading->generation,
                              &dec);
  if (dec.success && dec.data && dec.size > 0) {
    npdf_mesh_bits bits = {0};
    bits.bit = 0;
    bits.size = dec.size;
    bits.data = dec.data;
    if (type == 4) {
      npdf_mesh_vertex tri[3];
      int have = 0; /* vertices of the current triangle */
      size_t count = 0;
      while (count++ < NPDF_MESH_MAX_VERTICES && m.left > 0) {
        uint32_t flag;
        npdf_mesh_vertex v;
        if (!npdf_mesh_read(&bits, m.bpflag, &flag) ||
            !npdf_mesh_read_point(&m, &bits, &v.x, &v.y) ||
            !npdf_mesh_read_color(&m, &bits, v.c))
          break;
        npdf_mesh_align(&bits);
        if (have < 3 || flag == 0) {
          /* A flag-0 vertex starts a triangle; the flags of its next two
           * vertices are ignored (they complete it). */
          if (have == 3) have = 0;
          tri[have++] = v;
          if (have == 3) npdf_mesh_triangle(&m, &tri[0], &tri[1], &tri[2]);
          continue;
        }
        if (flag == 1) {
          tri[0] = tri[1];
        } else if (flag != 2) {
          break;
        }
        /* flag 2 keeps tri[0] (va) and tri[2] (vc) */
        tri[1] = tri[2];
        tri[2] = v;
        npdf_mesh_triangle(&m, &tri[0], &tri[1], &tri[2]);
      }
    } else if (type == 5) {
      npdf_mesh_vertex* rows = (npdf_mesh_vertex*)malloc(sizeof(npdf_mesh_vertex) * 2u *
                                                         (size_t)per_row);
      if (rows && (size_t)per_row <= NPDF_MESH_MAX_VERTICES) {
        size_t row = 0;
        for (;;) {
          npdf_mesh_vertex* cur = rows + (row & 1u) * (size_t)per_row;
          npdf_mesh_vertex* prev = rows + ((row + 1u) & 1u) * (size_t)per_row;
          int ok = 1;
          for (int i = 0; i < per_row && ok; i++) {
            ok = npdf_mesh_read_point(&m, &bits, &cur[i].x, &cur[i].y) &&
                 npdf_mesh_read_color(&m, &bits, cur[i].c);
            npdf_mesh_align(&bits);
          }
          if (!ok) break;
          if (row > 0) {
            for (int i = 0; i + 1 < per_row; i++) {
              npdf_mesh_triangle(&m, &prev[i], &prev[i + 1], &cur[i]);
              npdf_mesh_triangle(&m, &prev[i + 1], &cur[i + 1], &cur[i]);
            }
          }
          if (++row > NPDF_MESH_MAX_VERTICES / (size_t)per_row || m.left <= 0) break;
        }
      }
      free(rows);
    } else {
      /* 6 (Coons) / 7 (tensor): read order of p_ij for a full patch;
       * flags 1-3 reuse the first four from the previous patch. */
      static const int order[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 3}, {2, 3},
                                       {3, 3}, {3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 0},
                                       {1, 1}, {1, 2}, {2, 2}, {2, 1}};
      int npts = type == 7 ? 16 : 12;
      npdf_mesh_patch p, prev;
      int have_prev = 0;
      size_t count = 0;
      npdf_memset_bytes(&p, 0, sizeof(p));
      npdf_memset_bytes(&prev, 0, sizeof(prev));
      while (count++ < NPDF_MESH_MAX_VERTICES / 16u && m.left > 0) {
        uint32_t flag;
        if (!npdf_mesh_read(&bits, m.bpflag, &flag)) break;
        int first = 0, ok = 1;
        if (flag != 0) {
          if (!have_prev || flag > 3) break;
          /* shared edge (8.7.4.5.7, Table 85) and its two colours */
          static const int edge[3][4][2] = {
              {{0, 3}, {1, 3}, {2, 3}, {3, 3}},
              {{3, 3}, {3, 2}, {3, 1}, {3, 0}},
              {{3, 0}, {2, 0}, {1, 0}, {0, 0}}};
          static const int ecol[3][2] = {{1, 2}, {2, 3}, {3, 0}};
          for (int k = 0; k < 4; k++) {
            p.px[order[k][0]][order[k][1]] = prev.px[edge[flag - 1][k][0]][edge[flag - 1][k][1]];
            p.py[order[k][0]][order[k][1]] = prev.py[edge[flag - 1][k][0]][edge[flag - 1][k][1]];
          }
          for (int k = 0; k < m.ncolor; k++) {
            p.col[0][k] = prev.col[ecol[flag - 1][0]][k];
            p.col[1][k] = prev.col[ecol[flag - 1][1]][k];
          }
          first = 4;
        }
        for (int k = first; k < npts && ok; k++) {
          ok = npdf_mesh_read_point(&m, &bits, &p.px[order[k][0]][order[k][1]],
                                    &p.py[order[k][0]][order[k][1]]);
        }
        for (int k = first ? 2 : 0; k < 4 && ok; k++) ok = npdf_mesh_read_color(&m, &bits, p.col[k]);
        npdf_mesh_align(&bits);
        if (!ok) break;
        if (type == 6) npdf_mesh_coons_interior(&p);
        npdf_mesh_paint_patch(&m, &p);
        prev = p;
        have_prev = 1;
      }
    }
  }
  npdf_decoded_stream_destroy(&dec);
  if (m.fn) npdf_function_destroy(m.fn);
  npdf_value_destroy(&fn_owned);
  npdf_value_destroy(&cs_owned);
}

__unsafe static void npdf_render_draw_shading(npdf_renderer* r, const char* name,
                                     const npdf_value* resources,
                                     int pattern) {
  npdf_shading_job job;
  if (!r || r->hidden_from || !name || !name[0] || !resources ||
      resources->kind != NPDF_VALUE_DICT)
    return;
  const npdf_value* shadings =
      pattern ? NULL : npdf_value_dict_get_const(resources, "Shading");
  if (!pattern && !shadings) return;
  npdf_value resolved_shadings;
  npdf_value_init(&resolved_shadings);
  const npdf_value* shading_entry = NULL;
  npdf_value shading_val;
  npdf_value_init(&shading_val);
  npdf_value cs_owned;
  npdf_value_init(&cs_owned);
  npdf_value fn_owned;
  npdf_value_init(&fn_owned);
  npdf_function* fn = NULL;
  /* For a shading pattern the shading lives in pattern space: CTM becomes
   * Matrix x pattern base for the duration of the paint (restored at
   * cleanup). */
  int use_pattern_ctm = 0;
  double pattern_ctm[6] = {1, 0, 0, 1, 0, 0};
  double saved_ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  if (shadings && shadings->kind == NPDF_VALUE_DICT) {
    shading_entry = npdf_value_dict_get_const(shadings, name);
  } else if (shadings && shadings->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, shadings->ref.object_number, shadings->ref.generation, &ro);
    if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
      npdf_value_move(&resolved_shadings, &ro.value);
      shading_entry = npdf_value_dict_get_const(&resolved_shadings, name);
    }
    npdf_resolved_object_destroy(&ro);
  }
  if (pattern) {
    /* A shading Pattern (PatternType 2) referenced by name. */
    const npdf_value* patterns = npdf_value_dict_get_const(resources, "Pattern");
    npdf_value patterns_owned;
    npdf_value_init(&patterns_owned);
    const npdf_value* pat_entry = NULL;
    if (patterns && patterns->kind == NPDF_VALUE_DICT) {
      pat_entry = npdf_value_dict_get_const(patterns, name);
    } else if (patterns && patterns->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object pro;
      npdf_document_load_object(
          r->doc, patterns->ref.object_number, patterns->ref.generation, &pro);
      if (pro.success && pro.value.kind == NPDF_VALUE_DICT) {
        npdf_value_move(&patterns_owned, &pro.value);
        pat_entry = npdf_value_dict_get_const(&patterns_owned, name);
      }
      npdf_resolved_object_destroy(&pro);
    }
    if (pat_entry) {
      npdf_value pat_owned;
      npdf_value_init(&pat_owned);
      const npdf_value* pat_dict = pat_entry;
      if (pat_entry->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object pro;
        npdf_document_load_object(
            r->doc, pat_entry->ref.object_number, pat_entry->ref.generation, &pro);
        if (pro.success) {
          npdf_value_move(&pat_owned, &pro.value);
          pat_dict = &pat_owned;
        }
        npdf_resolved_object_destroy(&pro);
      }
      if (pat_dict && pat_dict->kind == NPDF_VALUE_DICT) {
        const npdf_value* pt = npdf_value_dict_get_const(pat_dict, "PatternType");
        int ptype = pt && pt->kind == NPDF_VALUE_NUMBER
                        ? (int)npdf_value_as_integer(pt)
                        : 0;
        if (ptype == 2) {
          const npdf_value* sh = npdf_value_dict_get_const(pat_dict, "Shading");
          const npdf_value* pm = npdf_value_dict_get_const(pat_dict, "Matrix");
          double m[6] = {1, 0, 0, 1, 0, 0};
          if (pm && pm->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(pm) >= 6) {
            for (int j = 0; j < 6; j++)
              m[j] = npdf_value_as_real(npdf_value_array_get((npdf_value*)pm, (size_t)j));
          }
          if (r->pattern_base_set) {
            for (int j = 0; j < 6; j++) pattern_ctm[j] = r->pattern_base[j];
          }
          npdf_matrix_concat(pattern_ctm, m);
          use_pattern_ctm = 1;
          if (sh) {
            if (sh->kind == NPDF_VALUE_REFERENCE) {
              npdf_resolved_object sro;
              npdf_document_load_object(
                  r->doc, sh->ref.object_number, sh->ref.generation, &sro);
              if (sro.success) {
                npdf_value_move(&shading_val, &sro.value);
              }
              npdf_resolved_object_destroy(&sro);
            } else {
              npdf_value_copy(&shading_val, sh);
            }
          }
        }
      }
      npdf_value_destroy(&pat_owned);
    }
    npdf_value_destroy(&patterns_owned);
  }
  if (use_pattern_ctm) {
    r->gs.a = pattern_ctm[0];
    r->gs.b = pattern_ctm[1];
    r->gs.c = pattern_ctm[2];
    r->gs.d = pattern_ctm[3];
    r->gs.e = pattern_ctm[4];
    r->gs.f = pattern_ctm[5];
  }
  /* (A shading found under /Shading is resolved here; checking shading_val
   * before this point dropped every `sh` of a plain /Shading resource.) */
  if (shading_entry && shading_val.kind != NPDF_VALUE_DICT) {
    if (shading_entry->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(
          r->doc, shading_entry->ref.object_number,
          shading_entry->ref.generation, &ro);
      if (ro.success) {
        npdf_value_move(&shading_val, &ro.value);
      }
      npdf_resolved_object_destroy(&ro);
    } else {
      npdf_value_copy(&shading_val, shading_entry);
    }
  }
  if (shading_val.kind == NPDF_VALUE_STREAM) {
    /* Types 4-7 carry their vertices in a stream. */
    const npdf_value* sdict = npdf_value_stream_dict_const(&shading_val);
    const npdf_value* st = sdict ? npdf_value_dict_get_const(sdict, "ShadingType") : NULL;
    int stype = st && st->kind == NPDF_VALUE_NUMBER ? (int)npdf_value_as_integer(st) : 0;
    if (sdict && stype >= 4 && stype <= 7 && r->vec) {
      npdf_vec_raster_shading(r, name, resources, pattern);
    } else if (sdict && stype >= 4 && stype <= 7) {
      npdf_render_draw_mesh(r, &shading_val, sdict, stype, resources);
    }
    goto cleanup;
  }
  if (shading_val.kind != NPDF_VALUE_DICT) goto cleanup;

  const npdf_value* type_v = npdf_value_dict_get_const(&shading_val, "ShadingType");
  int type = type_v && type_v->kind == NPDF_VALUE_NUMBER
                 ? (int)npdf_value_as_integer(type_v)
                 : 0;
  if (type != 1 && type != 2 && type != 3) goto cleanup;

  const npdf_value* coords_v = npdf_value_dict_get_const(&shading_val, "Coords");
  if (type == 2 || type == 3) {
    /* axial: x0 y0 x1 y1; radial: x0 y0 r0 x1 y1 r1 (read per pixel) */
    if (!coords_v || coords_v->kind != NPDF_VALUE_ARRAY ||
        npdf_value_array_length(coords_v) < (type == 3 ? 6u : 4u))
      goto cleanup;
  }
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (coords_v && coords_v->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(coords_v) >= 4) {
    x0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)coords_v, 0));
    y0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)coords_v, 1));
    x1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)coords_v, 2));
    y1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)coords_v, 3));
  }

  const npdf_value* cs_obj = npdf_value_dict_get_const(&shading_val, "ColorSpace");
  const npdf_value* cs_use = cs_obj;
  if (cs_obj && cs_obj->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, cs_obj->ref.object_number, cs_obj->ref.generation, &ro);
    if (ro.success) {
      npdf_value_move(&cs_owned, &ro.value);
      cs_use = &cs_owned;
    }
    npdf_resolved_object_destroy(&ro);
  }
  npdf_color_space* cs = NULL;
  if (cs_use) cs = npdf_color_resolve(r->doc, cs_use, resources);
  if (!cs) cs = npdf_color_resolve_name(r->doc, "DeviceRGB");
  npdf_color_space* cs_reg = npdf_cs_register(r, cs);

  const npdf_value* fn_obj = npdf_value_dict_get_const(&shading_val, "Function");
  const npdf_value* fn_use = fn_obj;
  if (fn_obj && fn_obj->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, fn_obj->ref.object_number, fn_obj->ref.generation, &ro);
    if (ro.success) {
      npdf_value_move(&fn_owned, &ro.value);
      fn_use = &fn_owned;
    }
    npdf_resolved_object_destroy(&ro);
  }
  if (fn_use) fn = npdf_function_parse(r->doc, fn_use);

  double sh_matrix[6] = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
  const npdf_value* matrix_v = npdf_value_dict_get_const(&shading_val, "Matrix");
  if (matrix_v && matrix_v->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(matrix_v) >= 6) {
    for (int j = 0; j < 6; j++)
      sh_matrix[j] = npdf_value_as_real(
          npdf_value_array_get((npdf_value*)matrix_v, (size_t)j));
  }
  double t0 = 0, t1 = 1;
  const npdf_value* domain = npdf_value_dict_get_const(&shading_val, "Domain");
  if (domain && domain->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(domain) >= 2) {
    t0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)domain, 0));
    t1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)domain, 1));
  }
  int ext0 = 0, ext1 = 0;
  const npdf_value* extend = npdf_value_dict_get_const(&shading_val, "Extend");
  if (extend && extend->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(extend) >= 2) {
    const npdf_value* e0 = npdf_value_array_get((npdf_value*)extend, 0);
    const npdf_value* e1 = npdf_value_array_get((npdf_value*)extend, 1);
    if (e0) ext0 = (e0->kind == NPDF_VALUE_BOOL) ? e0->boolean
                                                  : (npdf_value_as_integer(e0) != 0);
    if (e1) ext1 = (e1->kind == NPDF_VALUE_BOOL) ? e1->boolean
                                                  : (npdf_value_as_integer(e1) != 0);
  }

  /* BBox in user space */
  double bx0 = -1e18, by0 = -1e18, bx1 = 1e18, by1 = 1e18;
  const npdf_value* bbox = npdf_value_dict_get_const(&shading_val, "BBox");
  int has_bbox = 0;
  if (bbox && bbox->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(bbox) >= 4) {
    bx0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bbox, 0));
    by0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bbox, 1));
    bx1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bbox, 2));
    by1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bbox, 3));
    has_bbox = 1;
  }

  double dx_axis = x1 - x0, dy_axis = y1 - y0;
  double len2 = dx_axis * dx_axis + dy_axis * dy_axis;
  if (type == 2 && len2 <= 0) goto cleanup;
  if (!fn) goto cleanup;
  if (r->vec) {
    const double c[6] = {x0, y0, x1, y1, 0, 0};
    const double box[4] = {bx0, by0, bx1, by1};
    const double t[2] = {t0, t1};
    if (type == 1 || !cs_reg || !npdf_vec_gradient(r, type == 3 ? coords_v : NULL, c, cs_reg, fn, t, ext0,
                                        ext1, has_bbox ? box : NULL))
      npdf_vec_raster_shading(r, name, resources, pattern);
    goto cleanup;
  }

  double opacity = r->gs.fill_opacity * r->gs.group_opacity;
  uint32_t y_start = 0, y_end = r->fb.h, x_start = 0, x_end = r->fb.w;
  if (r->clip_mask) {
    int minx = r->fb.w, maxx = -1, miny = r->fb.h, maxy = -1;
    size_t n = (size_t)r->fb.w * r->fb.h;
    for (size_t i = 0; i < n; i++) {
      if (r->clip_mask->pixels[i]) {
        int x = i % r->fb.w;
        int y = i / r->fb.w;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
      }
    }
    if (maxx >= 0) {
      x_start = (uint32_t)minx;
      x_end = (uint32_t)maxx + 1;
      y_start = (uint32_t)miny;
      y_end = (uint32_t)maxy + 1;
    } else {
      y_end = 0; /* nothing visible */
    }
  }

  double det = r->gs.a * r->gs.d - r->gs.b * r->gs.c;
  if (fabs(det) < 1e-15) goto cleanup;

  npdf_memset_bytes(&job, 0, sizeof(job));
  job.r = r;
  job.type = type;
  job.coords_v = coords_v;
  job.domain = domain;
  job.cs_reg = cs_reg;
  job.fn = fn;
  job.t0 = t0;
  job.t1 = t1;
  job.ext0 = ext0;
  job.ext1 = ext1;
  for (int j = 0; j < 6; j++) job.sh_matrix[j] = sh_matrix[j];
  job.x0 = x0; job.y0 = y0; job.x1 = x1; job.y1 = y1;
  job.dx_axis = dx_axis; job.dy_axis = dy_axis; job.len2 = len2;
  job.bx0 = bx0; job.by0 = by0; job.bx1 = bx1; job.by1 = by1;
  job.has_bbox = has_bbox;
  job.invdet = 1.0 / det;
  job.opacity = opacity;
  job.x_start = x_start;
  job.x_end = x_end;

#if defined(_OPENMP)
#pragma omp parallel for schedule(static)
  for (uint32_t py = y_start; py < y_end; py++) {
    npdf_shading_paint_row(&job, py);
  }
#else
  {
    int nthreads = 4;
    uint32_t total = (y_end > y_start) ? (y_end - y_start) : 0;
    if (nthreads > (int)total && total > 0) nthreads = (int)total;
    if (nthreads < 1) nthreads = 1;
    if (nthreads == 1 || total == 0) {
      for (uint32_t py = y_start; py < y_end; py++)
        npdf_shading_paint_row(&job, py);
    } else {
      npdf_shading_range ranges[8];
      npdf_thread_t threads[8];
      int launched = 0;
      uint32_t chunk = (total + (uint32_t)nthreads - 1) / (uint32_t)nthreads;
      for (int i = 0; i < nthreads; i++) {
        ranges[i].job = &job;
        ranges[i].y0 = y_start + (uint32_t)i * chunk;
        ranges[i].y1 = ranges[i].y0 + chunk;
        if (ranges[i].y1 > y_end) ranges[i].y1 = y_end;
        if (ranges[i].y0 >= ranges[i].y1) continue;
        int ok = 0;
#if defined(_WIN32)
        threads[i] = CreateThread(NULL, 0, npdf_shading_thread_func, &ranges[i], 0, NULL);
        ok = threads[i] != NULL;
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
        ok = thrd_create(&threads[i], npdf_shading_thread_func, &ranges[i]) == thrd_success;
#else
        ok = pthread_create(&threads[i], NULL, npdf_shading_thread_func, &ranges[i]) == 0;
#endif
        if (ok) launched++;
        else {
          /* fallback: run this chunk inline */
          npdf_shading_paint_range(&ranges[i]);
        }
      }
      for (int i = 0; i < nthreads; i++) {
        uint32_t y0 = y_start + (uint32_t)i * chunk;
        uint32_t y1 = y0 + chunk;
        if (y1 > y_end) y1 = y_end;
        if (y0 >= y1) continue;
#if defined(_WIN32)
        if (threads[i]) WaitForSingleObject(threads[i], INFINITE), CloseHandle(threads[i]);
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
        thrd_join(threads[i], NULL);
#else
        pthread_join(threads[i], NULL);
#endif
      }
      (void)launched;
    }
  }
#endif

  /* prevent unused variable warnings */
  (void)dx_axis;

cleanup:
  if (use_pattern_ctm) {
    r->gs.a = saved_ctm[0];
    r->gs.b = saved_ctm[1];
    r->gs.c = saved_ctm[2];
    r->gs.d = saved_ctm[3];
    r->gs.e = saved_ctm[4];
    r->gs.f = saved_ctm[5];
  }
  if (fn) npdf_function_destroy(fn);
  npdf_value_destroy(&fn_owned);
  npdf_value_destroy(&cs_owned);
  npdf_value_destroy(&shading_val);
  npdf_value_destroy(&resolved_shadings);
}


/* Cover the clip with the pattern that is the fill or stroke color. */
static void npdf_render_paint_pattern(npdf_renderer* r, int stroke) {
  const npdf_pattern_color* p = stroke ? &r->gs.stroke_pattern : &r->gs.fill_pattern;
  if (!p->valid || !p->resources || r->hidden_from) return;
  char name[64];
  npdf_memcpy_bytes(name, p->name, sizeof(name));
  double base[6], tint[3];
  const int base_set = r->pattern_base_set, sheet_on = r->sheet_on;
  const double opacity = r->gs.fill_opacity;
  npdf_memcpy_bytes(base, r->pattern_base, sizeof(base));
  npdf_memcpy_bytes(tint, r->pattern_tint, sizeof(tint));
  npdf_memcpy_bytes(r->pattern_base, p->base, sizeof(base));
  npdf_memcpy_bytes(r->pattern_tint, p->tint, sizeof(tint));
  r->pattern_base_set = 1;
  r->sheet_on = 0;
  if (stroke) r->gs.fill_opacity = r->gs.stroke_opacity;
  __unsafe {
    const npdf_value* _Unchecked resources = p->resources;
    npdf_render_draw_tiling_pattern(r, name, resources);
    npdf_render_draw_shading(r, name, resources, 1);
  }
  r->gs.fill_opacity = opacity;
  npdf_memcpy_bytes(r->pattern_base, base, sizeof(base));
  npdf_memcpy_bytes(r->pattern_tint, tint, sizeof(tint));
  r->pattern_base_set = base_set;
  r->sheet_on = sheet_on;
}

/* A tiling pattern's cell as RGBA: over white and over black tells what is
 * transparent. Its top left is that of the pattern's /BBox. */
__unsafe static uint8_t* _Owned _Nullable npdf_render_tile(
    const npdf_renderer* r, const npdf_tile_key* key, const double box[4], double xstep,
    double ystep, const npdf_value* _Nullable resources,
    const uint8_t* __counted_by(size) content, size_t size, int uncolored) {
  const size_t pixels = (size_t)key->w * key->h, bytes = pixels * 3;
  uint8_t* white = (uint8_t*)malloc(bytes);
  uint8_t* black = (uint8_t*)calloc(bytes, 1);
  uint8_t* rgba = (uint8_t*)malloc(pixels * 4);
  const int across = npdf_tile_copies(box[2] - box[0], xstep);
  const int down = npdf_tile_copies(box[3] - box[1], ystep);
  const int count = across * down;
  if (!white || !black || !rgba) {
    free(white);
    free(black);
    free(rgba);
    return NULL;
  }
  npdf_memset_bytes(white, 255, bytes);
  for (int i = 0; i < count * 2; ++i) {
    npdf_renderer *tr = (npdf_renderer *)calloc(1, sizeof(*tr));
    if (!tr) continue;
    npdf_tile_renderer(tr, r, resources, uncolored);
    const int column = i % count % across, row = i % count / across;
    tr->view.x0 = box[0] + column * xstep;
    tr->view.y1 = box[3] - row * ystep;
    tr->view.x1 = tr->view.x0 + key->w / key->scale;
    tr->view.y0 = tr->view.y1 - key->h / key->scale;
    tr->view.scale = key->scale;
    tr->fb.w = tr->view.fw = key->w;
    tr->fb.h = tr->view.fh = key->h;
    uint8_t* __bidi_indexable to = npdf_mut_bytes_view(i < count ? white : black, bytes);
    tr->fb.size = bytes;
    tr->fb.pixels = to;
    if (count > 1) { /* the cell ends within the neighbor */
      const double right = ceil((box[2] - tr->view.x0) * key->scale - 0.5);
      const double bottom = ceil((tr->view.y1 - box[1]) * key->scale - 0.5);
      tr->clip_mask = npdf_clip_create(pixels);
      for (size_t p = 0; tr->clip_mask && p < pixels; ++p)
        tr->clip_mask->pixels[p] = p % key->w < right && p / key->w < bottom ? 255 : 0;
    }
    npdf_render_process(tr, content, size, tr->resources, 0);
    npdf_renderer_release(tr);
    free(tr);
  }
  npdf_unmix(npdf_bytes_view(white, bytes), npdf_bytes_view(black, bytes),
             npdf_mut_bytes_view(rgba, pixels * 4), pixels);
  free(white);
  free(black);
  return rgba;
}

/* Cover the clip with copies of r->tile. `m` maps pattern space to the page. */
__unsafe static void npdf_render_stamp(npdf_renderer* r, const double box[4], double xstep,
                                       double ystep, const double m[6], double det) {
  const npdf_tile_key* key = &r->tile_key;
  const size_t size = (size_t)key->w * key->h * 4;
  const uint8_t* __bidi_indexable tile = npdf_bytes_view(r->tile, size);
  const uint8_t* _Nullable __bidi_indexable clip = npdf_clip_pixels(r->clip_mask);
  const double opacity = r->gs.fill_opacity * r->gs.group_opacity;
  const double k = 1 / r->view.scale;
  for (uint32_t y = 0; y < r->fb.h; ++y) {
    const double dy = r->view.y1 - (y + 0.5) * k - m[5];
    for (uint32_t x = 0; x < r->fb.w; ++x) {
      const size_t pixel = (size_t)y * r->fb.w + x;
      if (clip && !clip[pixel]) continue;
      const double dx = r->view.x0 + (x + 0.5) * k - m[4];
      /* from the cell's top left, right and down */
      double cx = (m[3] * dx - m[2] * dy) / det - box[0];
      double cy = box[3] - (m[0] * dy - m[1] * dx) / det;
      cx = (cx - floor(cx / xstep) * xstep) * key->scale;
      cy = (cy - floor(cy / ystep) * ystep) * key->scale;
      if (!(cx >= 0 && cy >= 0 && cx < key->w && cy < key->h)) continue;
      const size_t at = ((size_t)cy * key->w + (size_t)cx) * 4;
      if (!tile[at + 3]) continue;
      const uint8_t rgb[3] = {tile[at], tile[at + 1], tile[at + 2]};
      npdf_render_put(r, pixel, rgb, opacity * tile[at + 3] / 255.0);
    }
  }
}

__unsafe static void npdf_render_draw_tiling_pattern(npdf_renderer* r, const char* name,
                                           const npdf_value* resources) {
  if (!r || !name || !name[0] || !resources ||
      resources->kind != NPDF_VALUE_DICT || r->tile_depth >= 3)
    return;
  const npdf_value* pats = npdf_value_dict_get_const(resources, "Pattern");
  npdf_value pats_owned;
  npdf_value_init(&pats_owned);
  const npdf_value* pat_entry = NULL;
  if (pats && pats->kind == NPDF_VALUE_DICT) {
    pat_entry = npdf_value_dict_get_const(pats, name);
  } else if (pats && pats->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object pro;
    npdf_document_load_object(
        r->doc, pats->ref.object_number, pats->ref.generation, &pro);
    if (pro.success && pro.value.kind == NPDF_VALUE_DICT) {
      npdf_value_move(&pats_owned, &pro.value);
      pat_entry = npdf_value_dict_get_const(&pats_owned, name);
    }
    npdf_resolved_object_destroy(&pro);
  }
  if (!pat_entry) {
    npdf_value_destroy(&pats_owned);
    return;
  }
  npdf_value pat_owned;
  npdf_value_init(&pat_owned);
  const npdf_value* pat = pat_entry;
  if (pat_entry->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object pro;
    npdf_document_load_object(
        r->doc, pat_entry->ref.object_number, pat_entry->ref.generation, &pro);
    if (pro.success) npdf_value_move(&pat_owned, &pro.value);
    npdf_resolved_object_destroy(&pro);
    if (pat_owned.kind == NPDF_VALUE_DICT || pat_owned.kind == NPDF_VALUE_STREAM)
      pat = &pat_owned;
  }
  if (!pat || (pat->kind != NPDF_VALUE_STREAM && pat->kind != NPDF_VALUE_DICT)) {
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }
  const npdf_value* dict = (pat->kind == NPDF_VALUE_STREAM)
                               ? npdf_value_stream_dict((npdf_value*)pat)
                               : pat;
  const npdf_value* pt = npdf_value_dict_get_const(dict, "PatternType");
  int ptype = pt && pt->kind == NPDF_VALUE_NUMBER
                  ? (int)npdf_value_as_integer(pt)
                  : 0;
  if (ptype != 1) {
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }
  const npdf_value* bboxv = npdf_value_dict_get_const(dict, "BBox");
  if (!bboxv || bboxv->kind != NPDF_VALUE_ARRAY ||
      npdf_value_array_length(bboxv) < 4) {
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }
  double bx0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bboxv, 0));
  double by0 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bboxv, 1));
  double bx1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bboxv, 2));
  double by1 = npdf_value_as_real(npdf_value_array_get((npdf_value*)bboxv, 3));
  const npdf_value* xs = npdf_value_dict_get_const(dict, "XStep");
  const npdf_value* ys = npdf_value_dict_get_const(dict, "YStep");
  double xstep = xs ? npdf_value_as_real(xs) : (bx1 - bx0);
  double ystep = ys ? npdf_value_as_real(ys) : (by1 - by0);
  xstep = fabs(xstep);
  ystep = fabs(ystep);
  const npdf_value* paint = npdf_value_dict_get_const(dict, "PaintType");
  const int uncolored = paint && paint->kind == NPDF_VALUE_NUMBER &&
                        npdf_value_as_integer(paint) == 2;
  if (!(xstep > 0 && ystep > 0) || bx1 <= bx0 || by1 <= by0) {
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }
  double matrix[6] = {1, 0, 0, 1, 0, 0};
  const npdf_value* mv = npdf_value_dict_get_const(dict, "Matrix");
  if (mv && mv->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(mv) >= 6) {
    for (int j = 0; j < 6; j++)
      matrix[j] = npdf_value_as_real(npdf_value_array_get((npdf_value*)mv, (size_t)j));
  }

  /* resolve resources */
  npdf_value res_owned;
  npdf_value_init(&res_owned);
  const npdf_value* res = r->resources;
  const npdf_value* pres = npdf_value_dict_get_const(dict, "Resources");
  if (pres) {
    if (npdf_resolve_copy(r->doc, pres, &res_owned) && res_owned.kind == NPDF_VALUE_DICT)
      res = &res_owned;
  }

  /* decode content */
  npdf_decoded_stream dec = {0};
  if (pat->kind == NPDF_VALUE_STREAM) {
    npdf_document_decode_stream(r->doc, pat, pat->object_number, pat->generation, &dec);
  }
  if (!dec.success || !dec.data || dec.size == 0) {
    npdf_value_destroy(&res_owned);
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }

  if (r->vec) {
    const double box[4] = {bx0, by0, bx1, by1};
    npdf_vec_tiling(r, box, xstep, ystep, matrix, res,
                    npdf_bytes_view(dec.data, dec.size), dec.size, uncolored);
    npdf_decoded_stream_destroy(&dec);
    npdf_value_destroy(&res_owned);
    npdf_value_destroy(&pat_owned);
    npdf_value_destroy(&pats_owned);
    return;
  }

  /* Pattern space to page space, and its scale in pixels. */
  double m[6] = {1, 0, 0, 1, 0, 0};
  if (r->pattern_base_set)
    for (int i = 0; i < 6; ++i) m[i] = r->pattern_base[i];
  npdf_matrix_concat(m, matrix);
  const double box[4] = {bx0, by0, bx1, by1};
  const double w = fmin(xstep, bx1 - bx0), h = fmin(ystep, by1 - by0);
  double scale = r->view.scale * fmax(hypot(m[0], m[1]), hypot(m[2], m[3]));
  /* Large tiles are drawn at a lower resolution, not cut off. */
  scale = fmin(scale, NPDF_TILE_SIDE_MAX / fmax(w, h));
  const double det = m[0] * m[3] - m[1] * m[2];
  if (isfinite(scale) && scale > 0 && isfinite(xstep + ystep) && fabs(det) > 1e-15) {
    npdf_tile_key key = {pres ? pat->object_number : 0,
                         (uint32_t)fmin(NPDF_TILE_SIDE_MAX, fmax(1, ceil(w * scale - 1e-6))),
                         (uint32_t)fmin(NPDF_TILE_SIDE_MAX, fmax(1, ceil(h * scale - 1e-6))),
                         scale, {0, 0, 0}};
    if (uncolored)
      for (int i = 0; i < 3; ++i) key.tint[i] = r->pattern_tint[i];
    const npdf_tile_key* old = &r->tile_key;
    if (!r->tile || !key.object || old->object != key.object || old->w != key.w ||
        old->h != key.h || old->scale != key.scale || old->tint[0] != key.tint[0] ||
        old->tint[1] != key.tint[1] || old->tint[2] != key.tint[2]) {
      free(r->tile);
      r->tile = npdf_render_tile(r, &key, box, xstep, ystep, res,
                                 npdf_bytes_view(dec.data, dec.size), dec.size, uncolored);
      r->tile_key = key;
    }
    if (r->tile) npdf_render_stamp(r, box, xstep, ystep, m, det);
  }
  npdf_decoded_stream_destroy(&dec);
  npdf_value_destroy(&res_owned);
  npdf_value_destroy(&pat_owned);
  npdf_value_destroy(&pats_owned);
}

#define NPDF_XOBJECT_INDEX_MIN_ENTRIES 12u

static uint32_t npdf_render_name_hash(const char* name) {
  uint32_t hash = 2166136261u;
  const unsigned char* p = (const unsigned char*)name;
  while (*p) {
    hash ^= *p++;
    hash *= 16777619u;
  }
  return hash;
}

__unsafe static void npdf_render_clear_xobject_index(npdf_renderer* r) {
  free(r->xobject_index_slots);
  r->xobject_index_capacity = 0;
  r->xobject_index_slots = NULL;
  r->xobject_index_dict = NULL;
  r->xobject_index_count = 0;
}

__unsafe static const npdf_value* npdf_render_xobject_dict_get(npdf_renderer* r,
                                                      const npdf_value* dict,
                                                      const char* name) {
  size_t count = npdf_value_dict_length(dict);
  if (count < NPDF_XOBJECT_INDEX_MIN_ENTRIES || count >= UINT32_MAX) {
    return npdf_value_dict_get_const(dict, name);
  }

  if (r->xobject_index_dict != dict || r->xobject_index_count != count) {
    size_t capacity = 16;
    const npdf_dict_entry* entries = npdf_value_dict_entries(dict);
    npdf_render_clear_xobject_index(r);
    if (!entries || count > SIZE_MAX / 2) {
      return npdf_value_dict_get_const(dict, name);
    }
    while (capacity < count * 2) {
      if (capacity > SIZE_MAX / 2) {
        return npdf_value_dict_get_const(dict, name);
      }
      capacity *= 2;
    }
    uint32_t* slots = (uint32_t*)calloc(capacity, sizeof(uint32_t));
    if (!slots) return npdf_value_dict_get_const(dict, name);
    for (size_t i = 0; i < count; ++i) {
      size_t slot = (size_t)entries[i].key_hash & (capacity - 1);
      while (slots[slot]) slot = (slot + 1) & (capacity - 1);
      slots[slot] = (uint32_t)i + 1u;
    }
    r->xobject_index_dict = dict;
    r->xobject_index_capacity = capacity;
    r->xobject_index_slots = slots;
    r->xobject_index_count = count;
  }

  const uint32_t* _Nullable __bidi_indexable slots = r->xobject_index_slots;
  if (!slots) return npdf_value_dict_get_const(dict, name);
  const npdf_dict_entry* entries = npdf_value_dict_entries(dict);
  uint32_t hash = npdf_render_name_hash(name);
  size_t mask = r->xobject_index_capacity - 1;
  size_t slot = (size_t)hash & mask;
  for (size_t probes = 0; probes <= mask; ++probes) {
    uint32_t indexed = slots[slot];
    if (!indexed) return NULL;
    const npdf_dict_entry* entry = &entries[indexed - 1u];
    if (entry->key_hash == hash && strcmp(entry->key, name) == 0) {
      return &entry->value;
    }
    slot = (slot + 1) & mask;
  }
  return NULL;
}

static void npdf_render_apply_clip(npdf_renderer* r, int even_odd);
/* Stroke the current path, and leave it in place. */
/* Store a row of coverage in a mask that starts out empty. */
static void npdf_outline_to_mask(const npdf_outline* o,
                                 uint8_t* __bidi_indexable mask,
                                 const uint8_t* _Nullable __bidi_indexable prev,
                                 int x0, int x1) {
  const double *_Nullable __bidi_indexable coverage = o->coverage;
  for (int x = x0; coverage && x < x1; ++x)
    mask[x] = (uint8_t)(coverage[x] * (prev ? prev[x] : 255) + 0.5);
}

static void npdf_render_paint_outline(npdf_renderer* r, npdf_outline* outline,
                                      const uint8_t color[3], double opacity) {
  int y0 = 0, y1 = 0, x0 = 0, x1 = 0;
  if (!npdf_outline_begin(outline, &y0, &y1)) return;
  for (int y = y0; y < y1; ++y) {
    if (!npdf_outline_row(outline, y, &x0, &x1)) continue;
    const double *_Nullable __bidi_indexable coverage = outline->coverage;
    for (int x = x0; coverage && x < x1; ++x) {
      size_t pixel = (size_t)y * r->fb.w + (size_t)x;
      npdf_render_put(r, pixel, color, opacity * coverage[x]);
    }
  }
}

/* Paint the current path's inside in the fill color. */
static void npdf_render_fill_plain(npdf_renderer* r, int even_odd) {
  if (r->vec) {
    npdf_vec_fill(r, even_odd);
    return;
  }
  const uint8_t color[3] = {(uint8_t)(clamp01(r->gs.fill_r) * 255 + 0.5),
                            (uint8_t)(clamp01(r->gs.fill_g) * 255 + 0.5),
                            (uint8_t)(clamp01(r->gs.fill_b) * 255 + 0.5)};
  const double opacity = r->gs.fill_opacity * r->gs.group_opacity;
  double box[4];
  if (npdf_path_box(&r->path, box)) {
    const double w = r->fb.w, h = r->fb.h;
    /* Whole pixels, at least one: tiles that touch must not show seams, and
     * thin rules must not fade. */
    double left = floor(box[0] + 0.5), top = floor(box[1] + 0.5);
    double right = floor(box[2] + 0.5), bottom = floor(box[3] + 0.5);
    if (right <= left) {
      left = floor(box[0]);
      right = left + 1;
    }
    if (bottom <= top) {
      top = floor(box[1]);
      bottom = top + 1;
    }
    size_t x0 = (size_t)fmin(w, fmax(0, left)), x1 = (size_t)fmin(w, fmax(0, right));
    size_t y0 = (size_t)fmin(h, fmax(0, top)), y1 = (size_t)fmin(h, fmax(0, bottom));
    for (size_t y = y0; y < y1; ++y)
      for (size_t x = x0; x < x1; ++x)
        npdf_render_put(r, y * r->fb.w + x, color, opacity);
    return;
  }
  npdf_outline outline = {0};
  outline.w = r->fb.w;
  outline.h = r->fb.h;
  outline.even_odd = even_odd;
  npdf_outline_path(&outline, &r->path);
  npdf_render_paint_outline(r, &outline, color, opacity);
  npdf_outline_destroy(&outline);
}

/* Replace the clip by its overlap with an outline; the caller restores it. */
__unsafe static void npdf_render_clip_outline(npdf_renderer* r,
                                              npdf_outline* outline) {
  size_t pixel_count = (size_t)r->fb.w * r->fb.h;
  npdf_clip_mask* next = npdf_clip_create(pixel_count);
  if (!next) return;
  const uint8_t* _Nullable __bidi_indexable prev = npdf_clip_pixels(r->clip_mask);
  uint8_t* __bidi_indexable mask = next->pixels;
  int y0 = 0, y1 = 0, x0 = 0, x1 = 0;
  next->graded = 1;
  if (npdf_outline_begin(outline, &y0, &y1)) {
    for (int y = y0; y < y1; ++y)
      if (npdf_outline_row(outline, y, &x0, &x1))
        npdf_outline_to_mask(outline, mask + (size_t)y * r->fb.w,
                             prev ? prev + (size_t)y * r->fb.w : NULL, x0, x1);
  }
  npdf_clip_release(r->clip_mask);
  r->clip_mask = next;
}

__unsafe static void npdf_render_stroke(npdf_renderer* r) {
  if (r->hidden_from) return;
  if (r->vec) {
    npdf_vec_stroke(r);
    return;
  }
  npdf_outline outline = {0};
  npdf_pen pen = r->gs.pen;
  const double k = r->view.scale;
  pen.m[0] = k * r->gs.a;
  pen.m[1] = -k * r->gs.b;
  pen.m[2] = k * r->gs.c;
  pen.m[3] = -k * r->gs.d;
  outline.w = r->fb.w;
  outline.h = r->fb.h;
  npdf_subpath *_Nullable __bidi_indexable items = npdf_path_items(&r->path);
  for (size_t i = 0; items && i < r->path.count; ++i) {
    const npdf_subpath* sp = &items[i];
    const npdf_pt *_Nullable __bidi_indexable pts = npdf_subpath_pts(sp);
    if (pts) npdf_outline_stroke(&outline, pts, sp->count, sp->closed, &pen);
  }
  if (r->gs.stroke_pattern.valid) {
    npdf_clip_mask* saved_clip = npdf_clip_retain(r->clip_mask);
    npdf_render_clip_outline(r, &outline);
    npdf_render_paint_pattern(r, 1);
    npdf_clip_release(r->clip_mask);
    r->clip_mask = saved_clip;
  } else {
    const uint8_t color[3] = {(uint8_t)(clamp01(r->gs.stroke_r) * 255 + 0.5),
                              (uint8_t)(clamp01(r->gs.stroke_g) * 255 + 0.5),
                              (uint8_t)(clamp01(r->gs.stroke_b) * 255 + 0.5)};
    npdf_render_paint_outline(r, &outline, color,
                              r->gs.stroke_opacity * r->gs.group_opacity);
  }
  npdf_outline_destroy(&outline);
}
static void npdf_render_resolve_font(npdf_renderer*, const npdf_value*,
                                     const char*);

__unsafe static void npdf_render_draw_xobject(npdf_renderer* r, const char* name,
                                     const npdf_value* resources, int depth);

/* Pixels a form XObject can touch: its /BBox (always clipped to when drawn)
 * in device space, limited to the framebuffer and the current clip. Returns 0
 * when that is empty. */
static int npdf_render_form_rect(npdf_renderer* r, const npdf_value* dict,
                                 npdf_pixel_rect* out) {
  npdf_pixel_rect rc = {0, 0, r->fb.w, r->fb.h};
  double box[4], m[6] = {1, 0, 0, 1, 0, 0};
  const npdf_value* bbox = npdf_value_dict_get_const(dict, "BBox");
  const npdf_value* matrix = npdf_value_dict_get_const(dict, "Matrix");
  if (matrix && matrix->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(matrix) == 6) {
    for (size_t j = 0; j < 6; j++) {
      const npdf_value* v = npdf_value_array_get_const(matrix, j);
      m[j] = v ? npdf_value_as_real(v) : 0.0;
    }
  }
  if (bbox && bbox->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(bbox) == 4) {
    double minx = INFINITY, miny = INFINITY, maxx = -INFINITY, maxy = -INFINITY;
    int finite = 1;
    for (size_t j = 0; j < 4; j++) {
      const npdf_value* v = npdf_value_array_get_const(bbox, j);
      box[j] = v ? npdf_value_as_real(v) : 0.0;
    }
    for (int j = 0; j < 4; j++) {
      double bx = (j & 1) ? box[2] : box[0], by = (j & 2) ? box[3] : box[1];
      double x, y;
      npdf_ud(r, m[0] * bx + m[2] * by + m[4], m[1] * bx + m[3] * by + m[5], &x,
              &y);
      if (!isfinite(x) || !isfinite(y)) finite = 0;
      minx = fmin(minx, x);
      maxx = fmax(maxx, x);
      miny = fmin(miny, y);
      maxy = fmax(maxy, y);
    }
    if (finite) { /* one pixel of slack for rounding */
      double w = r->fb.w, h = r->fb.h;
      rc.x0 = (uint32_t)fmin(w, fmax(0.0, floor(minx) - 1));
      rc.y0 = (uint32_t)fmin(h, fmax(0.0, floor(miny) - 1));
      rc.x1 = (uint32_t)fmin(w, fmax(0.0, ceil(maxx) + 1));
      rc.y1 = (uint32_t)fmin(h, fmax(0.0, ceil(maxy) + 1));
    }
  }
  const uint8_t* _Nullable __bidi_indexable clip = npdf_clip_pixels(r->clip_mask);
  if (clip) {
    npdf_pixel_rect in = {rc.x1, rc.y1, rc.x0, rc.y0};
    for (uint32_t y = rc.y0; y < rc.y1; y++) {
      size_t row = (size_t)y * r->fb.w;
      for (uint32_t x = rc.x0; x < rc.x1; x++) {
        if (!clip[row + x]) continue;
        if (x < in.x0) in.x0 = x;
        if (x >= in.x1) in.x1 = x + 1;
        if (y < in.y0) in.y0 = y;
        if (y >= in.y1) in.y1 = y + 1;
      }
    }
    rc = in;
  }
  *out = rc;
  return rc.x0 < rc.x1 && rc.y0 < rc.y1;
}

/* Transparency group XObject (11.4, 11.6.6) composited as a unit. The RGB
 * framebuffer has no alpha, so the group is drawn twice offscreen with
 * Normal blending at full opacity, over white and over black; per pixel
 * that gives its coverage A = 1 - (white - black) and colour Cg = black / A.
 * The result goes onto the page with the Do-time alpha and blend mode:
 * C = Cb (1 - aA) + aA B(Cb, Cg). This makes group opacity correct where
 * the group's contents overlap, applies the group's blend mode once, and
 * keeps an isolated group's contents from blending with the page.
 * The buffers use page coordinates, but only the rectangle the group can
 * touch is cleared and composited; the rest stays uninitialized and unused.
 * Not handled: knockout groups (/K true), and blend modes used inside an
 * isolated group blend against white/black instead of transparency.
 * Returns 1 when the group was drawn here, 0 to draw it inline. */
__unsafe static int npdf_render_group_offscreen(npdf_renderer* r, const npdf_value* dict,
                                                const char* name,
                                                const npdf_value* resources, int depth) {
  if (r->group_inline_once) {
    r->group_inline_once = 0;
    return 0;
  }
  const npdf_value* group_v = npdf_value_dict_get_const(dict, "Group");
  if (!group_v) return 0;
  npdf_value group_owned;
  npdf_value_init(&group_owned);
  if (npdf_resolve_copy(r->doc, group_v, &group_owned)) group_v = &group_owned;
  int transparency = 0, isolated = 0;
  if (group_v->kind == NPDF_VALUE_DICT) {
    const npdf_value* st = npdf_value_dict_get_const(group_v, "S");
    transparency = st && st->kind == NPDF_VALUE_NAME && npdf_value_name(st) &&
                   strcmp(npdf_value_name(st), "Transparency") == 0;
    const npdf_value* iv = npdf_value_dict_get_const(group_v, "I");
    isolated = iv && iv->kind == NPDF_VALUE_BOOL && iv->boolean;
  }
  npdf_value_destroy(&group_owned);
  double alpha = r->gs.fill_opacity * r->gs.group_opacity;
  int mode = r->gs.blend_mode;
  if (r->vec) {
    if (!transparency || (alpha >= 1.0 && mode == 0 && !isolated && !r->soft_mask))
      return 0;
    npdf_vec_group(r, name, resources, depth);
    return 1;
  }
  /* Inline drawing is exact for an opaque, Normal, non-isolated group. Each
   * level draws its contents twice, so nesting is capped. */
  if (!transparency || (alpha >= 1.0 && mode == 0 && !isolated && !r->soft_mask) ||
      r->group_offscreen_depth >= 3 || !r->fb.pixels || r->fb.channels != 3)
    return 0;
  size_t n = (size_t)r->fb.w * r->fb.h * 3u;
  if (n == 0) return 0;
  npdf_pixel_rect rc;
  if (!npdf_render_form_rect(r, dict, &rc)) return 1; /* nothing visible */
  size_t row_bytes = (size_t)(rc.x1 - rc.x0) * 3u;
  uint8_t* white = (uint8_t*)malloc(n);
  uint8_t* black = (uint8_t*)malloc(n);
  if (!white || !black) {
    free(white);
    free(black);
    return 0;
  }
  for (uint32_t y = rc.y0; y < rc.y1; y++) {
    size_t off = ((size_t)y * r->fb.w + rc.x0) * 3u;
    npdf_memset_bytes(white + off, 255, row_bytes);
    npdf_memset_bytes(black + off, 0, row_bytes);
  }
  size_t page_size = r->fb.size;
  uint8_t* __bidi_indexable page = r->fb.pixels;
  double saved_fill = r->gs.fill_opacity, saved_stroke = r->gs.stroke_opacity;
  double saved_group = r->gs.group_opacity;
  r->gs.fill_opacity = 1.0;
  r->gs.stroke_opacity = 1.0;
  r->gs.group_opacity = 1.0;
  r->gs.blend_mode = 0;
  npdf_clip_mask* veil = r->soft_mask; /* for the group as a whole */
  r->soft_mask = NULL;
  r->group_offscreen_depth++;
  for (int pass = 0; pass < 2; pass++) {
    uint8_t* __bidi_indexable target = pass == 0 ? white : black;
    r->fb.size = n;
    r->fb.pixels = target;
    r->group_inline_once = 1;
    npdf_render_draw_xobject(r, name, resources, depth);
    r->group_inline_once = 0;
  }
  r->group_offscreen_depth--;
  npdf_clip_release(r->soft_mask);
  r->soft_mask = veil;
  r->fb.size = page_size;
  r->fb.pixels = page;
  r->gs.fill_opacity = saved_fill;
  r->gs.stroke_opacity = saved_stroke;
  r->gs.group_opacity = saved_group;
  r->gs.blend_mode = mode;

  uint8_t* fbp = npdf_fb_pixels(&r->fb);
  const uint8_t* _Unchecked wv = white;
  const uint8_t* _Unchecked kv = black;
  for (uint32_t y = rc.y0; y < rc.y1; y++) {
    size_t first = ((size_t)y * r->fb.w + rc.x0) * 3u;
    for (size_t i = first; i < first + row_bytes; i += 3) {
      int dw = (int)wv[i] - kv[i] + (int)wv[i + 1] - kv[i + 1] + (int)wv[i + 2] - kv[i + 2];
      if (dw >= 764) continue; /* coverage below 1/512 */
      double cov = 1.0 - (double)dw / (3.0 * 255.0);
      if (cov > 1.0) cov = 1.0;
      uint8_t cg[3];
      for (int k = 0; k < 3; k++) {
        double v = kv[i + (size_t)k] / cov;
        cg[k] = (uint8_t)(v > 255.0 ? 255 : v + 0.5);
      }
      uint8_t br = cg[0], bg = cg[1], bb = cg[2];
      if (mode != 0)
        npdf_blend_rgb(cg[0], cg[1], cg[2], fbp[i], fbp[i + 1], fbp[i + 2], mode, &br, &bg, &bb);
      double a = alpha * cov * npdf_mask_level(r->soft_mask, i / 3);
      fbp[i] = (uint8_t)(fbp[i] * (1.0 - a) + br * a + 0.5);
      fbp[i + 1] = (uint8_t)(fbp[i + 1] * (1.0 - a) + bg * a + 0.5);
      fbp[i + 2] = (uint8_t)(fbp[i + 2] * (1.0 - a) + bb * a + 0.5);
    }
  }
  free(white);
  free(black);
  return 1;
}

/* Direct fonts belong to the resource dictionary they were found in: drop them
 * before it goes away. */
static void npdf_render_forget_direct_fonts(npdf_renderer* r) {
  if (r->font_name[0] && r->font_name[0] != '#')
    npdf_render_text_clear_font(r);
  npdf_cached_font *_Nullable __bidi_indexable fonts = npdf_cached_fonts(r);
  if (!fonts) return;
  for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; i++)
    if (fonts[i].font_name[0] != '#' && fonts[i].font_name[0] != '?')
      npdf_cached_font_clear(&fonts[i]);
}

__unsafe static void npdf_render_draw_xobject(npdf_renderer* r, const char* name,
                                     const npdf_value* resources, int depth) {
  if (r->hidden_from || depth > 8 || !name || !name[0] || !resources ||
      resources->kind != NPDF_VALUE_DICT) {
    return;
  }
  const npdf_value* xo = npdf_value_dict_get_const(resources, "XObject");
  if (!xo) return;
  npdf_resolved_object xo_dict_resolved;
  npdf_memset_bytes(&xo_dict_resolved, 0, sizeof(xo_dict_resolved));
  const npdf_value* xo_dict = NULL;
  int xo_dict_is_resolved = 0;
  if (xo->kind == NPDF_VALUE_DICT) {
    /* Resource dictionaries remain alive for the entire recursive render.
     * Borrow them instead of deep-copying every key and nested value for each
     * /Do operator. Pages with many repeated form/image invocations otherwise
     * spend most of their time and transient heap in value copy/destruction. */
    xo_dict = xo;
  } else if (xo->kind == NPDF_VALUE_REFERENCE) {
    npdf_document_load_object(
        r->doc, xo->ref.object_number, xo->ref.generation, &xo_dict_resolved);
    if (xo_dict_resolved.success &&
        xo_dict_resolved.value.kind == NPDF_VALUE_DICT) {
      xo_dict = &xo_dict_resolved.value;
      xo_dict_is_resolved = 1;
    }
  } else {
    return;
  }
  const npdf_value* entry =
      xo_dict ? npdf_render_xobject_dict_get(r, xo_dict, name) : NULL;
  if (!entry) {
    if (xo_dict_is_resolved) npdf_render_clear_xobject_index(r);
    npdf_resolved_object_destroy(&xo_dict_resolved);
    return;
  }
  npdf_resolved_object xobj_resolved;
  npdf_memset_bytes(&xobj_resolved, 0, sizeof(xobj_resolved));
  const npdf_value* xobj = NULL;
  if (entry->kind == NPDF_VALUE_REFERENCE) {
    npdf_document_load_object(
        r->doc, entry->ref.object_number, entry->ref.generation, &xobj_resolved);
    if (xobj_resolved.success) {
      xobj = &xobj_resolved.value;
    }
  } else {
    /* Direct XObjects are owned by the active Resources value. */
    xobj = entry;
  }
  const npdf_value* oc =
      xobj && xobj->kind == NPDF_VALUE_STREAM
          ? npdf_value_dict_get_const(npdf_value_stream_dict_const(xobj), "OC")
          : NULL;
  if (oc && !npdf_layers_visible(r->doc, oc)) xobj = NULL;
  if (xobj && xobj->kind == NPDF_VALUE_STREAM) {
    const npdf_value* dict = npdf_value_stream_dict((npdf_value*)xobj);
    const npdf_value* sub = npdf_value_dict_get_const(dict, "Subtype");
    if (sub && sub->kind == NPDF_VALUE_NAME &&
        strcmp(npdf_value_name(sub), "Image") == 0) {
      npdf_render_draw_image(r, xobj, resources);
    } else if (!npdf_render_group_offscreen(r, dict, name, resources, depth)) {
      npdf_gstate saved_gs = r->gs;
      const npdf_value* group_v = npdf_value_dict_get_const(dict, "Group");
      int is_group = group_v != NULL;
      if (is_group && r->gs.fill_opacity < 1.0) {
        r->gs.group_opacity *= r->gs.fill_opacity;
        r->gs.fill_opacity = 1.0;
        r->gs.stroke_opacity = 1.0;
      }
      npdf_path saved_path = r->path;
      npdf_path_init(&r->path);
      double saved_tm[6];
      npdf_memcpy_bytes(saved_tm, r->text_matrix, sizeof(saved_tm));
      npdf_clip_mask* saved_clip = npdf_clip_retain(r->clip_mask);
      npdf_clip_mask* saved_soft = npdf_clip_retain(r->soft_mask);
      int saved_marked = r->marked_depth;
      r->marked_depth = 0;
      int saved_depth = r->depth;
      const npdf_value* saved_resources = r->resources;
      npdf_value resolved_resources;
      npdf_value_init(&resolved_resources);
      const npdf_value* active_res = resources;
      const npdf_value* form_res = npdf_value_dict_get_const(dict, "Resources");
      if (form_res &&
          npdf_resolve_copy(r->doc, form_res, &resolved_resources) &&
          resolved_resources.kind == NPDF_VALUE_DICT)
        active_res = &resolved_resources;
      const npdf_value* transient_xobject_dict =
          npdf_value_dict_get_const(active_res, "XObject");
      const npdf_value* matrix = npdf_value_dict_get_const(dict, "Matrix");
      if (matrix && matrix->kind == NPDF_VALUE_ARRAY &&
          matrix->array.count == 6) {
        double a[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f},
               m[6];
        for (int j = 0; j < 6; j++)
          m[j] = npdf_value_as_real(&npdf_array_items((npdf_value *)matrix)[j]);
        npdf_matrix_concat(a, m);
        r->gs.a = a[0];
        r->gs.b = a[1];
        r->gs.c = a[2];
        r->gs.d = a[3];
        r->gs.e = a[4];
        r->gs.f = a[5];
      }
      const npdf_value* bbox = npdf_value_dict_get_const(dict, "BBox");
      if (bbox && bbox->kind == NPDF_VALUE_ARRAY && bbox->array.count == 4 &&
          npdf_path_new_subpath(&r->path)) {
        double x0 = npdf_value_as_real(&npdf_array_items((npdf_value *)bbox)[0]),
               y0 = npdf_value_as_real(&npdf_array_items((npdf_value *)bbox)[1]),
               x1 = npdf_value_as_real(&npdf_array_items((npdf_value *)bbox)[2]),
               y1 = npdf_value_as_real(&npdf_array_items((npdf_value *)bbox)[3]);
        for (int j = 0; j < 4; j++) {
          double x, y;
          npdf_ud(r, j == 1 || j == 2 ? x1 : x0, j >= 2 ? y1 : y0, &x, &y);
          npdf_subpath_add(&npdf_path_items(&r->path)[0], x, y);
        }
        npdf_path_items(&r->path)[0].closed = 1;
        npdf_render_apply_clip(r, 0);
        npdf_path_clear(&r->path);
      }
      r->resources = active_res;
      /* Patterns used inside the form map to the form's space. */
      double saved_pattern_base[6];
      int saved_pattern_base_set = r->pattern_base_set;
      for (int j = 0; j < 6; j++) saved_pattern_base[j] = r->pattern_base[j];
      r->pattern_base[0] = r->gs.a;
      r->pattern_base[1] = r->gs.b;
      r->pattern_base[2] = r->gs.c;
      r->pattern_base[3] = r->gs.d;
      r->pattern_base[4] = r->gs.e;
      r->pattern_base[5] = r->gs.f;
      r->pattern_base_set = 1;
      npdf_decoded_stream dec;
      npdf_document_decode_stream(
          r->doc, xobj, xobj->object_number, xobj->generation, &dec);
      if (dec.success && dec.size)
        npdf_render_process(r, dec.data, dec.size, active_res, depth + 1);
      npdf_decoded_stream_destroy(&dec);
      for (int j = 0; j < 6; j++) r->pattern_base[j] = saved_pattern_base[j];
      r->pattern_base_set = saved_pattern_base_set;
      while (r->depth > saved_depth) {
        r->depth--;
        npdf_clip_release(r->clip_stack[r->depth]);
        r->clip_stack[r->depth] = NULL;
        npdf_clip_release(r->soft_stack[r->depth]);
        r->soft_stack[r->depth] = NULL;
      }
      npdf_path_destroy(&r->path);
      r->path = saved_path;
      r->gs = saved_gs;
      npdf_memcpy_bytes(r->text_matrix, saved_tm, sizeof(saved_tm));
      npdf_clip_release(r->clip_mask);
      r->clip_mask = saved_clip;
      npdf_clip_release(r->soft_mask);
      r->soft_mask = saved_soft;
      r->marked_depth = saved_marked;
      r->hidden_from = 0; /* or this would not have been drawn */
      npdf_render_sheet_forget(r);
      r->resources = saved_resources;
      npdf_render_forget_direct_fonts(r);
      if (r->gs.text_resources)
        npdf_render_resolve_font(r, r->gs.text_resources, r->gs.text_font_name);
      /* Do not discard the parent's large index when the child used only a
       * small linear dictionary. Clear only an index that actually points into
       * the soon-to-be-destroyed form value. */
      if (r->xobject_index_dict == transient_xobject_dict) {
        npdf_render_clear_xobject_index(r);
      }
      npdf_value_destroy(&resolved_resources);
    }
  }
  if (xo_dict_is_resolved) npdf_render_clear_xobject_index(r);
  npdf_resolved_object_destroy(&xobj_resolved);
  npdf_resolved_object_destroy(&xo_dict_resolved);
}

/* ------------------------------------------------------------------ */
/* text rendering (TrueType via stb_truetype)                          */
/* ------------------------------------------------------------------ */

__unsafe static void npdf_render_text_clear_font(npdf_renderer* r) {
  for (int i = 0; i < 256; ++i) {
    free(r->t1_cache[i].pixels);
    npdf_memset_bytes(&r->t1_cache[i], 0, sizeof(r->t1_cache[i]));
  }
  r->t1_cache_scale = 0.0;
  if (r->semantic) {
    npdf_font_destroy(r->semantic);
    free(r->semantic);
    r->semantic = NULL;
  }
  npdf_type1_destroy(r->type1);
  r->type1 = NULL;
  npdf_type3_destroy(r->type3);
  r->type3 = NULL;
  r->font_is_type1 = 0;
  r->font_is_cid = 0;
  r->font_is_fallback = 0;
  r->missing_face = 0;
  r->font_raw_codes = 0;
  free(r->cid_to_gid);
  r->cid_to_gid = NULL;
  r->cid_to_gid_size = 0;
  free((void*)r->font_data);
  r->font_data = NULL;
  r->font_data_size = 0;
  r->font_valid = 0;
  npdf_memset_bytes(&r->font_info, 0, sizeof(r->font_info));
  r->font_name[0] = '\0';
}

__unsafe static void npdf_cached_font_clear(npdf_cached_font* f) {
  if (!f) return;
  for (int i = 0; i < 256; ++i) free(f->t1_cache[i].pixels);
  if (f->semantic) {
    npdf_font_destroy(f->semantic);
    free(f->semantic);
  }
  npdf_type1_destroy(f->type1);
  npdf_type3_destroy(f->type3);
  free(f->cid_to_gid);
  free((void*)f->font_data);
  npdf_memset_bytes(f, 0, sizeof(*f));
}

__unsafe static void npdf_render_text_clear_all_fonts(npdf_renderer* r) {
  npdf_render_text_clear_font(r);
  npdf_cached_font *_Nullable __bidi_indexable fcv3 = npdf_cached_fonts(r);
  if (fcv3)
    for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; ++i)
      npdf_cached_font_clear(&fcv3[i]);
  free(r->font_cache);
  r->font_cache = NULL;
}

__unsafe static void npdf_render_stash_current_font(npdf_renderer* r) {
  for (;;) {
  if (!r->font_valid) {
    npdf_render_text_clear_font(r);
    return;
  }
  if (!r->font_cache)
    r->font_cache = (npdf_cached_font*)calloc(NPDF_FONT_CACHE_CAP,
                                              sizeof(npdf_cached_font));
  npdf_cached_font *_Nullable __bidi_indexable fcache = npdf_cached_fonts(r);
  if (!fcache) {
    npdf_render_text_clear_font(r);
    return;
  }
  for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; ++i) {
    npdf_cached_font* dst = &fcache[i];
    if (dst->font_valid) continue;
    dst->semantic = r->semantic;
    r->semantic = NULL;
    dst->font_info = r->font_info;
    dst->font_data = r->font_data;
    dst->font_data_size = r->font_data_size;
    dst->font_valid = r->font_valid;
    dst->font_is_type1 = r->font_is_type1;
    dst->font_is_cid = r->font_is_cid;
    dst->font_is_fallback = r->font_is_fallback;
    dst->font_raw_codes = r->font_raw_codes;
    dst->type1 = r->type1;
    dst->type3 = r->type3;
    dst->cid_to_gid = r->cid_to_gid;
    dst->cid_to_gid_size = r->cid_to_gid_size;
    npdf_memcpy_bytes(dst->t1_cache, r->t1_cache, sizeof(dst->t1_cache));
    dst->t1_cache_scale = r->t1_cache_scale;
    npdf_memcpy_bytes(dst->font_name, r->font_name, sizeof(dst->font_name));
    npdf_memset_bytes(&r->font_info, 0, sizeof(r->font_info));
    r->font_data = NULL;
    r->font_data_size = 0;
    r->font_valid = 0;
    r->font_is_type1 = 0;
    r->font_is_cid = 0;
    r->font_is_fallback = 0;
    r->font_raw_codes = 0;
    r->type1 = NULL;
    r->type3 = NULL;
    r->cid_to_gid = NULL;
    r->cid_to_gid_size = 0;
    npdf_memset_bytes(r->t1_cache, 0, sizeof(r->t1_cache));
    r->t1_cache_scale = 0.0;
    r->font_name[0] = '\0';
    return;
  }
  /* Evict the least recently used font, not the current one: retaining
   * unrelated fonts must never cause a reload for every text operator. */
  npdf_cached_font_clear(&fcache[0]);
  npdf_memmove_bytes(fcache, fcache + 1,
                     (NPDF_FONT_CACHE_CAP - 1) * sizeof(*fcache));
  npdf_memset_bytes(&fcache[NPDF_FONT_CACHE_CAP - 1], 0, sizeof(*fcache));
  continue;
  }
}

__unsafe static int npdf_render_restore_cached_font(npdf_renderer* r, const char* name) {
  npdf_cached_font *_Nullable __bidi_indexable fcv = npdf_cached_fonts(r);
  if (!fcv) return 0;
  for (size_t i = 0; i < NPDF_FONT_CACHE_CAP; ++i) {
    npdf_cached_font* src = &fcv[i];
    if (!src->font_valid || strcmp(src->font_name, name) != 0) continue;
    r->semantic = src->semantic;
    r->font_info = src->font_info;
    r->font_data = src->font_data;
    r->font_data_size = src->font_data_size;
    r->font_valid = src->font_valid;
    r->font_is_type1 = src->font_is_type1;
    r->font_is_cid = src->font_is_cid;
    r->font_is_fallback = src->font_is_fallback;
    r->font_raw_codes = src->font_raw_codes;
    r->type1 = src->type1;
    r->type3 = src->type3;
    uint8_t *__bidi_indexable c2g_view =
        npdf_mut_bytes_view(src->cid_to_gid, src->cid_to_gid_size);
    r->cid_to_gid_size = src->cid_to_gid_size;
    r->cid_to_gid = c2g_view;
    npdf_memcpy_bytes(r->t1_cache, src->t1_cache, sizeof(r->t1_cache));
    r->t1_cache_scale = src->t1_cache_scale;
    npdf_memcpy_bytes(r->font_name, src->font_name, sizeof(r->font_name));
    if (i + 1 < NPDF_FONT_CACHE_CAP)
      npdf_memmove_bytes(&fcv[i], &fcv[i + 1],
                         (NPDF_FONT_CACHE_CAP - i - 1) * sizeof(*fcv));
    npdf_memset_bytes(&fcv[NPDF_FONT_CACHE_CAP - 1], 0, sizeof(*fcv));
    return 1;
  }
  return 0;
}

__unsafe static void npdf_render_apply_type1_encoding(npdf_renderer* r,
                                             const npdf_value* font_dict) {
  if (!r->type1 || !font_dict || font_dict->kind != NPDF_VALUE_DICT) return;
  const npdf_value* enc = npdf_value_dict_get_const(font_dict, "Encoding");
  npdf_value owned;
  npdf_value_init(&owned);
  if (enc && enc->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, enc->ref.object_number, enc->ref.generation, &ro);
    if (ro.success) {
      npdf_value_move(&owned, &ro.value);
      enc = &owned;
    }
    npdf_resolved_object_destroy(&ro);
  }
  if (enc && enc->kind == NPDF_VALUE_DICT) {
    const npdf_value* diff = npdf_value_dict_get_const(enc, "Differences");
    if (diff && diff->kind == NPDF_VALUE_ARRAY) {
      int code = -1;
      size_t n = npdf_value_array_length(diff);
      for (size_t i = 0; i < n; ++i) {
        const npdf_value* item = npdf_value_array_get((npdf_value*)diff, i);
        if (!item) continue;
        if (item->kind == NPDF_VALUE_NUMBER) {
          code = (int)npdf_value_as_integer(item);
        } else if (item->kind == NPDF_VALUE_NAME && code >= 0 && code <= 255) {
          npdf_type1_set_glyph_name(r->type1, code, npdf_value_name(item));
          code++;
        }
      }
    }
  }
  npdf_value_destroy(&owned);
}

/* Names in a simple CFF font need not stand for characters: find the glyphs of
 * all codes by the names in /Differences and by the font's own encoding. */
__unsafe static void npdf_render_load_cff_names(npdf_renderer* r, const npdf_value* font_dict,
                                                const uint8_t* __counted_by(size) cff,
                                                size_t size) {
  npdf_glyph_name* _Owned __counted_by(256) names =
      (npdf_glyph_name*)calloc(256, sizeof(npdf_glyph_name));
  uint8_t* map = (uint8_t*)malloc(512);
  npdf_value enc, list;
  npdf_value_init(&enc);
  npdf_value_init(&list);
  int own = 1;
  if (names && npdf_resolve_copy(r->doc, npdf_value_dict_get_const(font_dict, "Encoding"), &enc)) {
    npdf_glyph_name* __bidi_indexable to = names;
    if (enc.kind == NPDF_VALUE_NAME) own = 0;
    if (enc.kind == NPDF_VALUE_DICT) {
      own = npdf_value_dict_get_const(&enc, "BaseEncoding") == NULL;
      npdf_resolve_copy(r->doc, npdf_value_dict_get_const(&enc, "Differences"), &list);
    }
    int64_t code = -1;
    size_t n = list.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&list) : 0;
    for (size_t i = 0; i < n; ++i) {
      const npdf_value* v = npdf_value_array_get_const(&list, i);
      if (v && v->kind == NPDF_VALUE_NUMBER) {
        code = npdf_value_as_integer(v);
      } else if (v && v->kind == NPDF_VALUE_NAME && code >= 0 && code < 256) {
        const char* name = npdf_value_name(v);
        if (name) npdf_glyph_name_set(&to[code], name);
        ++code;
      }
    }
  }
  if (names && map &&
      npdf_font_map_codes(cff, size, names, own,
                          npdf_mut_bytes_view(map, 512))) {
    uint8_t* __bidi_indexable view = npdf_mut_bytes_view(map, 512);
    free(r->cid_to_gid);
    r->cid_to_gid_size = 512;
    r->cid_to_gid = view;
    map = NULL;
  }
  free(map);
  free(names);
  npdf_value_destroy(&list);
  npdf_value_destroy(&enc);
}

/* Whether a CIDSystemInfo /Ordering string names a CJK character collection. */
static int npdf_is_cjk_ordering(const npdf_value* v) {
  static const char* const _Static names[] = {"Japan1", "GB1", "CNS1", "Korea1",
                                              "KR"};
  size_t len = npdf_value_string_size(v);
  const uint8_t* _Nullable data = npdf_value_string_data(v);
  if (!data || !len) return 0;
  const uint8_t* __bidi_indexable s = npdf_bytes_view(data, len);
  for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
    if (len == strlen(names[i]) &&
        npdf_memcmp_bytes(s, __null_terminated_to_indexable(names[i]), len) == 0)
      return 1;
  return 0;
}

/* CID->GID table for an embedded CID-keyed CFF font. Without one the CIDs are
 * used as glyph indices, which is right for CFF fonts that are not CID-keyed. */
__unsafe static void npdf_render_load_cff_cid_map(
    npdf_renderer* r, const uint8_t* __counted_by(size) cff, size_t size) {
  npdf_cff_info info;
  npdf_cff_info_init(&info);
  if (npdf_cff_parse(cff, size, &info)) {
    size_t need = npdf_cff_cid_to_gid(cff, size, &info, NULL, 0);
    uint8_t* map = need ? (uint8_t*)malloc(need) : NULL;
    if (map) {
      npdf_cff_cid_to_gid(cff, size, &info, map, need);
      free(r->cid_to_gid);
      r->cid_to_gid = map;
      r->cid_to_gid_size = need;
    }
  }
  npdf_cff_info_destroy(&info);
}

static int npdf_render_glyph_index(const npdf_renderer* r, uint32_t code) {
  return npdf_sfnt_glyph_index(npdf_bytes_view(r->font_data, r->font_data_size),
                               r->font_data_size, code);
}

/* Whether a simple TrueType font is addressed by its own character codes. */
static int npdf_render_font_is_symbolic(npdf_renderer* r,
                                        const npdf_value* font) {
  if (!npdf_value_dict_get_const(font, "Encoding")) return 1;
  const npdf_value* ref = npdf_value_dict_get_const(font, "FontDescriptor");
  if (!ref) return 0;
  npdf_value desc;
  npdf_value_init(&desc);
  __unsafe { npdf_resolve_copy(r->doc, ref, &desc); }
  double flags = npdf_dict_number(&desc, "Flags", 0);
  npdf_value_destroy(&desc);
  return flags >= 0 && flags <= 4294967295.0 && ((uint32_t)flags & 4) != 0;
}

/* The font has no usable program: use a substitute face. `program_font` is
 * the descendant CIDFont of a composite font, else `font` itself. */
__unsafe static void npdf_render_load_fallback_font(
    npdf_renderer* r, const npdf_value* font, const npdf_value* program_font) {
  const npdf_value* subtype = npdf_value_dict_get_const(font, "Subtype");
  if (subtype && subtype->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(subtype), "Type3") == 0)
    return; /* its glyphs are content streams */
  npdf_value desc, info;
  npdf_value_init(&desc);
  npdf_value_init(&info);
  npdf_resolve_copy(r->doc,
                    npdf_value_dict_get_const(program_font, "FontDescriptor"),
                    &desc);
  int cjk = 0;
  if (npdf_resolve_copy(r->doc,
                        npdf_value_dict_get_const(program_font, "CIDSystemInfo"),
                        &info)) {
    npdf_value ordering;
    npdf_value_init(&ordering);
    if (npdf_resolve_copy(r->doc, npdf_value_dict_get_const(&info, "Ordering"),
                          &ordering) &&
        ordering.kind == NPDF_VALUE_STRING)
      cjk = npdf_is_cjk_ordering(&ordering);
    npdf_value_destroy(&ordering);
  }
  double flags = npdf_dict_number(&desc, "Flags", 0);
  double weight = npdf_dict_number(&desc, "FontWeight", 400);
  const npdf_value* base = npdf_value_dict_get_const(font, "BaseFont");
  int face = npdf_fallback_font_match(
      base && base->kind == NPDF_VALUE_NAME ? npdf_value_name(base) : "",
      flags >= 0 && flags <= 4294967295.0 ? (uint32_t)flags : 0,
      weight >= 0 && weight <= 1000 ? (int)weight : 400, cjk);
  npdf_value_destroy(&info);
  npdf_value_destroy(&desc);
  npdf_font_blob blob = {0};
  r->missing_face = 1u << face;
  if (!npdf_fallback_font_load(r->doc, face, &blob)) return;
  size_t size = blob.size;
  uint8_t* data = _Take(blob.data);
  if (!data) return;
  if (!npdf_sfnt_prepare(npdf_mut_bytes_view(data, size), size) ||
      !npdf_stbtt_init_font(&r->font_info, data, 0)) {
    free(data);
    return;
  }
  free((void*)r->font_data);
  r->font_data = data;
  r->font_data_size = size;
  free(r->cid_to_gid);
  r->cid_to_gid = NULL;
  r->cid_to_gid_size = 0;
  r->font_is_cid = 0;
  r->font_is_fallback = 1;
  r->missing_face = 0;
  r->font_raw_codes = 0;
  r->font_valid = 1;
}

/* Unicode for a character shown with a fallback font, 0 if unknown. */
static uint32_t npdf_fallback_codepoint(
    const npdf_font* f, uint32_t code, const uint8_t* __counted_by(len) t,
    size_t len, int unmapped) {
  uint32_t cp = 0;
  if (!f->composite && f->encoding_known[code & 255]) {
    cp = f->encoding[code & 255];
  } else if (!unmapped && len) {
    size_t n = t[0] < 0x80 ? 1 : t[0] < 0xe0 ? 2 : t[0] < 0xf0 ? 3 : 4;
    if (n <= len) {
      cp = n == 1 ? t[0] : t[0] & (0x7fu >> n);
      for (size_t i = 1; i < n; ++i) cp = cp << 6 | (t[i] & 0x3f);
    }
  } else if (!f->composite) {
    cp = f->encoding[code & 255];
  }
  if (cp == 0xa0) return 0x20;
  if (cp == 0xad || cp == 0x2011) return 0x2d;
  return cp == 0xfffd ? 0 : cp;
}

/* Copy a dictionary's entry, following a reference; undefined if missing. */
static void npdf_resolve_entry(npdf_document* doc, const npdf_value* dict,
                               const char* __null_terminated key,
                               npdf_value* out) {
  const npdf_value* _Nullable v = npdf_value_dict_get_const(dict, key);
  if (v) npdf_resolve_copy(doc, v, out);
}

/* Prepare a Type 3 font: which stream draws each code. */
static npdf_type3* _Owned _Nullable npdf_type3_load(
    npdf_document* doc, const npdf_value* font) {
  npdf_type3* t = (npdf_type3*)calloc(1, sizeof(*t));
  if (!t) return NULL;
  const double usual[6] = {0.001, 0, 0, 0.001, 0, 0};
  npdf_value matrix, encoding, procs, differences;
  npdf_value_init(&matrix);
  npdf_value_init(&encoding);
  npdf_value_init(&procs);
  npdf_value_init(&differences);
  npdf_resolve_entry(doc, font, "FontMatrix", &matrix);
  npdf_resolve_entry(doc, font, "CharProcs", &procs);
  npdf_resolve_entry(doc, font, "Encoding", &encoding);
  npdf_resolve_entry(doc, font, "Resources", &t->resources);
  if (encoding.kind == NPDF_VALUE_DICT)
    npdf_resolve_entry(doc, &encoding, "Differences", &differences);
  int have_matrix = matrix.kind == NPDF_VALUE_ARRAY &&
                    npdf_value_array_length(&matrix) == 6;
  for (size_t i = 0; i < 6; ++i) {
    const npdf_value* v =
        have_matrix ? npdf_value_array_get_const(&matrix, i) : NULL;
    t->matrix[i] = v ? npdf_value_as_real(v) : usual[i];
  }
  if (procs.kind == NPDF_VALUE_DICT && differences.kind == NPDF_VALUE_ARRAY) {
    int64_t code = -1;
    size_t n = npdf_value_array_length(&differences);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value* v = npdf_value_array_get_const(&differences, i);
      if (!v) continue;
      if (v->kind == NPDF_VALUE_NUMBER) {
        code = npdf_value_as_integer(v);
      } else if (v->kind == NPDF_VALUE_NAME && code >= 0 && code < 256) {
        const char* glyph = npdf_value_name(v);
        const npdf_value* proc =
            glyph ? npdf_value_dict_get_const(&procs, glyph) : NULL;
        npdf_value_destroy(&t->glyphs[code].proc);
        npdf_value_init(&t->glyphs[code].proc);
        if (proc) npdf_value_copy(&t->glyphs[code].proc, proc);
        code++;
      }
    }
  }
  npdf_value_destroy(&matrix);
  npdf_value_destroy(&encoding);
  npdf_value_destroy(&procs);
  npdf_value_destroy(&differences);
  return t;
}

/* Select a substitute for a font that is missing altogether, if the text shown with it
 * can be told. That is up to each content stream, whatever others show: a page must not
 * depend on the ones before. */
__unsafe static void npdf_render_lost_font(npdf_renderer* r, const char* name) {
  if (!r->lost_fonts && r->content) {
    r->lost_fonts = (npdf_lost_fonts*)malloc(sizeof(*r->lost_fonts));
    if (r->lost_fonts)
      npdf_lost_fonts_scan(r->lost_fonts, npdf_bytes_view(r->content, r->content_size),
                           r->content_size);
  }
  const char* key = "?"; /* one substitute serves all of them */
  if (r->font_valid && strcmp(r->font_name, key) != 0) npdf_render_stash_current_font(r);
  const int ascii = r->lost_fonts && npdf_lost_font_is_ascii(r->lost_fonts, name);
  if (r->font_valid) {
    if (!ascii) npdf_render_stash_current_font(r);
    return;
  }
  npdf_render_text_clear_font(r);
  if (!ascii || npdf_render_restore_cached_font(r, key)) return;
  npdf_value font, base;
  npdf_value_init(&font);
  npdf_value_init(&base);
  npdf_value_set_dict(&font);
  r->semantic = (npdf_font*)calloc(1, sizeof(*r->semantic));
  /* Times is narrow, so that its words hardly run into what comes next. */
  if (r->semantic && npdf_value_set_name(&base, "Times-Roman") &&
      npdf_value_dict_set(&font, "BaseFont", &base)) {
    npdf_lost_font_prepare(r->semantic, 1);
    npdf_render_load_fallback_font(r, &font, &font);
  }
  npdf_value_destroy(&base);
  npdf_value_destroy(&font);
  if (r->font_valid) snprintf(r->font_name, sizeof(r->font_name), "%s", key);
}

__unsafe static void npdf_render_resolve_font(npdf_renderer* r,
                                     const npdf_value* resources,
                                     const char* name) {
  if (!name || !name[0]) return;
  if (!resources || resources->kind != NPDF_VALUE_DICT) {
    npdf_render_lost_font(r, name);
    return;
  }
  const npdf_value* font_dict_v = npdf_value_dict_get_const(resources, "Font");
  npdf_value fonts_owned;
  npdf_value_init(&fonts_owned);
  if (font_dict_v && font_dict_v->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolve_copy(r->doc, font_dict_v, &fonts_owned);
    font_dict_v = &fonts_owned;
  }
  const npdf_value* font_ref = font_dict_v && font_dict_v->kind == NPDF_VALUE_DICT
                                   ? npdf_value_dict_get_const(font_dict_v, name)
                                   : NULL;
  if (!font_ref) {
    npdf_value_destroy(&fonts_owned);
    npdf_render_lost_font(r, name);
    return;
  }
  char cache_key[64];
  if (font_ref->kind == NPDF_VALUE_REFERENCE)
    snprintf(cache_key, sizeof(cache_key), "#%u:%u",
             font_ref->ref.object_number, font_ref->ref.generation);
  else
    snprintf(cache_key, sizeof(cache_key), "%p:%s", (const void*)resources,
             name);
  if (r->font_valid && !strcmp(r->font_name, cache_key)) {
    npdf_value_destroy(&fonts_owned);
    return;
  }
  npdf_render_stash_current_font(r);
  if (npdf_render_restore_cached_font(r, cache_key)) {
    npdf_value_destroy(&fonts_owned);
    return;
  }
  r->semantic = calloc(1, sizeof(*r->semantic));
  if (!r->semantic || !npdf_font_load(r->doc, resources, name, r->semantic)) {
    npdf_value_destroy(&fonts_owned);
    return;
  }
  npdf_value font_obj;
  npdf_value_init(&font_obj);
  if (font_ref->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, font_ref->ref.object_number, font_ref->ref.generation, &ro);
    if (ro.success) npdf_value_move(&font_obj, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_copy(&font_obj, font_ref);
  }
  npdf_value_destroy(&fonts_owned);
  if (font_obj.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&font_obj);
    npdf_render_lost_font(r, name);
    return;
  }
  const npdf_value* kind = npdf_value_dict_get_const(&font_obj, "Subtype");
  if (kind && kind->kind == NPDF_VALUE_NAME && npdf_value_name(kind) &&
      strcmp(npdf_value_name(kind), "Type3") == 0) {
    r->type3 = npdf_type3_load(r->doc, &font_obj);
    npdf_value_destroy(&font_obj);
    if (r->type3) {
      r->font_valid = 1;
      strncpy(r->font_name, cache_key, sizeof(r->font_name) - 1);
      r->font_name[sizeof(r->font_name) - 1] = '\0';
    }
    return;
  }
  /* Composite Type0 fonts keep the actual CIDFont dictionary in the first
   * DescendantFonts entry. CIDFontType2 embeds a TrueType program there. */
  const npdf_value* program_font = &font_obj;
  int is_cid_truetype = 0, is_cid_cff = 0;
  npdf_value descendants_owned, cidfont_owned;
  npdf_value_init(&descendants_owned);
  npdf_value_init(&cidfont_owned);
  const npdf_value* subtype = npdf_value_dict_get_const(&font_obj, "Subtype");
  if (subtype && subtype->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(subtype), "Type0") == 0) {
    const npdf_value* descendants =
        npdf_value_dict_get_const(&font_obj, "DescendantFonts");
    if (descendants && descendants->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(r->doc, descendants->ref.object_number,
                                    descendants->ref.generation, &ro);
      if (ro.success) {
        npdf_value_move(&descendants_owned, &ro.value);
        descendants = &descendants_owned;
      }
      npdf_resolved_object_destroy(&ro);
    }
    if (descendants && descendants->kind == NPDF_VALUE_ARRAY &&
        npdf_value_array_length(descendants) > 0) {
      const npdf_value* cidfont =
          npdf_value_array_get((npdf_value*)descendants, 0);
      if (cidfont && cidfont->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object ro;
        npdf_document_load_object(
            r->doc, cidfont->ref.object_number, cidfont->ref.generation, &ro);
        if (ro.success) {
          npdf_value_move(&cidfont_owned, &ro.value);
          cidfont = &cidfont_owned;
        }
        npdf_resolved_object_destroy(&ro);
      }
      if (cidfont && cidfont->kind == NPDF_VALUE_DICT) {
        const npdf_value* cid_sub =
            npdf_value_dict_get_const(cidfont, "Subtype");
        if (cid_sub && cid_sub->kind == NPDF_VALUE_NAME &&
            strcmp(npdf_value_name(cid_sub), "CIDFontType2") == 0) {
          program_font = cidfont;
          is_cid_truetype = 1;
        } else if (cid_sub && cid_sub->kind == NPDF_VALUE_NAME &&
                   strcmp(npdf_value_name(cid_sub), "CIDFontType0") == 0) {
          program_font = cidfont;
          is_cid_cff = 1;
        }
      }
    }
  }
  /* The font program lives in the /FontDescriptor: /FontFile2 (TrueType),
   * /FontFile3 (Type1C CFF or CIDFontType0C) or /FontFile (Type1 PFB). */
  const npdf_value* desc =
      npdf_value_dict_get_const(program_font, "FontDescriptor");
  const npdf_value* ff = NULL;
  int ff_kind = 0; /* 2 = TrueType, 3 = CFF/OpenType, 1 = raw Type1 */
  npdf_value desc_owned;
  npdf_value_init(&desc_owned);
  if (desc) {
    if (desc->kind == NPDF_VALUE_DICT) {
      if ((ff = npdf_value_dict_get_const(desc, "FontFile2")) != NULL)
        ff_kind = 2;
      else if ((ff = npdf_value_dict_get_const(desc, "FontFile3")) != NULL)
        ff_kind = 3;
      else if ((ff = npdf_value_dict_get_const(desc, "FontFile")) != NULL)
        ff_kind = 1;
    } else if (desc->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(
          r->doc, desc->ref.object_number, desc->ref.generation, &ro);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_value_move(&desc_owned, &ro.value);
        if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile2")) != NULL)
          ff_kind = 2;
        else if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile3")) !=
                 NULL)
          ff_kind = 3;
        else if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile")) !=
                 NULL)
          ff_kind = 1;
      }
      npdf_resolved_object_destroy(&ro);
    }
  }
  npdf_value fprog;
  npdf_value_init(&fprog);
  if (ff && ff->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        r->doc, ff->ref.object_number, ff->ref.generation, &ro);
    if (ro.success) npdf_value_move(&fprog, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else if (ff) {
    npdf_value_copy(&fprog, ff);
  }
  npdf_value_destroy(&desc_owned);

  /* CIDFontType2 maps two-byte character identifiers to TrueType glyph IDs.
   * /Identity needs no table; a stream stores big-endian uint16 GIDs. */
  if (is_cid_truetype) {
    const npdf_value* map =
        npdf_value_dict_get_const(program_font, "CIDToGIDMap");
    npdf_value map_owned;
    npdf_value_init(&map_owned);
    if (map && map->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro;
      npdf_document_load_object(
          r->doc, map->ref.object_number, map->ref.generation, &ro);
      if (ro.success) {
        npdf_value_move(&map_owned, &ro.value);
        map = &map_owned;
      }
      npdf_resolved_object_destroy(&ro);
    }
    if (map && map->kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream decoded;
      npdf_document_decode_stream(
          r->doc, map, map->object_number, map->generation, &decoded);
      if (decoded.success && decoded.size >= 2) {
        uint8_t* _Owned _Nullable cmap =
            (uint8_t*)malloc(decoded.size);
        if (cmap) {
          npdf_memcpy_bytes(cmap, decoded.data, decoded.size);
          r->cid_to_gid = cmap;
          r->cid_to_gid_size = decoded.size;
        } else {
          r->cid_to_gid = NULL;
          r->cid_to_gid_size = 0;
        }
      }
      npdf_decoded_stream_destroy(&decoded);
    }
    npdf_value_destroy(&map_owned);
  }
  if (fprog.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream dec;
    npdf_document_decode_stream(r->doc, &fprog, 0, 0, &dec);
    if (dec.success && dec.size > 4) {
      if (ff_kind == 1) {
        r->type1 = npdf_type1_load(dec.data, dec.size);
        r->font_is_type1 = r->type1 != NULL;
        r->font_valid = r->font_is_type1;
        if (r->font_is_type1) npdf_render_apply_type1_encoding(r, &font_obj);
      } else {
        uint8_t* copy = (uint8_t*)malloc(dec.size);
        if (copy) {
          npdf_memcpy_bytes(copy, dec.data, dec.size);
          r->font_data = copy;
          r->font_data_size = dec.size;
          int is_truetype =
              (dec.size >= 5 &&
               (npdf_memcmp_bytes(copy, "\x00\x01\x00\x00", 4) == 0 ||
                npdf_memcmp_bytes(copy, "true", 4) == 0 || npdf_memcmp_bytes(copy, "OTTO", 4) == 0 ||
                npdf_memcmp_bytes(copy, "ttcf", 4) == 0));
          int loaded = is_truetype && npdf_sfnt_prepare(copy, dec.size) &&
                       npdf_stbtt_init_font(&r->font_info, copy, 0);
          if (is_truetype && !loaded) {
            npdf_sfnt_blob fixed = {0};
            if (npdf_sfnt_add_cmap(npdf_bytes_view(copy, dec.size), dec.size,
                                   &fixed)) {
              size_t fixed_size = fixed.size;
              uint8_t* fixed_data = _Take(fixed.data);
              free((void*)r->font_data);
              copy = fixed_data;
              r->font_data = copy;
              r->font_data_size = fixed_size;
              loaded = npdf_sfnt_prepare(copy, fixed_size) &&
                       npdf_stbtt_init_font(&r->font_info, copy, 0);
              r->font_raw_codes =
                  npdf_render_font_is_symbolic(r, &font_obj) ? 2 : 1;
            }
          }
          if (loaded) {
            r->font_valid = 1;
            r->font_is_cid = is_cid_truetype ? 1 : is_cid_cff ? 2 : 0;
            size_t cff_off = 0;
            size_t cff_len = is_cid_truetype
                                 ? 0 : npdf_cff_find_in_sfnt(copy, dec.size, &cff_off);
            if (cff_len && is_cid_cff)
              npdf_render_load_cff_cid_map(r, copy + cff_off, cff_len);
            else if (cff_len)
              npdf_render_load_cff_names(r, &font_obj, copy + cff_off, cff_len);
          } else if (npdf_cff_is_raw_cff(copy, dec.size)) {
            /* Raw CFF (Type1C / CIDFontType0C): synthesize an OpenType-CFF
             * sfnt so stb_truetype can rasterize the embedded glyphs. */
            npdf_cff_info cinfo;
            npdf_cff_info_init(&cinfo);
            uint8_t* wrapped = NULL;
            size_t wrapped_size = 0;
            int parsed = npdf_cff_parse(copy, dec.size, &cinfo);
            if (parsed && is_cid_cff && cinfo.num_glyphs > 0) {
              /* Glyphs are looked up by index; the one entry is there because
               * a font without a character map is not loadable. */
              const npdf_uni_gid notdef[1] = {{0, 0}};
              wrapped = npdf_cff_build_simple_opentype(
                  copy, dec.size, notdef, 1, (uint16_t)cinfo.num_glyphs, 1000,
                  &wrapped_size);
              npdf_render_load_cff_cid_map(r, copy, dec.size);
            } else if (parsed && !cinfo.is_cid && cinfo.charset_count > 0) {
              npdf_uni_gid* ug = (npdf_uni_gid*)calloc(
                  (size_t)cinfo.charset_count, sizeof(npdf_uni_gid));
              size_t un = 0;
              if (ug) {
                __unsafe {
                npdf_cff_str* _Unchecked chv = NPDF_VIEW(
                    npdf_cff_str*, cinfo.charset,
                    cinfo.charset_count ? (size_t)cinfo.charset_count : 1);
                for (int i = 0; i < cinfo.charset_count; ++i) {
                  uint32_t u = npdf_cff_glyph_name_to_unicode(
                      chv[i].ptr ? chv[i].ptr : "");
                  if (u) {
                    ug[un].unicode = u;
                    ug[un].gid = (uint16_t)i;
                    un++;
                  }
                }
              }
              }
              uint16_t upem = 1000;
              if (cinfo.font_matrix_count > 0 && cinfo.font_matrix[0] > 0.0) {
                double u = 1.0 / cinfo.font_matrix[0];
                if (u >= 16.0 && u <= 65535.0) upem = (uint16_t)(u + 0.5);
              }
              if (ug && un == 0) un = 1; /* not loadable without any */
              npdf_render_load_cff_names(r, &font_obj, copy, dec.size);
              wrapped = npdf_cff_build_simple_opentype(
                  copy, dec.size, ug, un, (uint16_t)cinfo.num_glyphs, upem,
                  &wrapped_size);
              free(ug);
            }
            if (!wrapped) {
              wrapped = npdf_cff_wrap_opentype(copy, dec.size, &wrapped_size);
            }
            npdf_cff_info_destroy(&cinfo);
            free((void*)r->font_data);
            r->font_data = wrapped;
            r->font_data_size = wrapped_size;
            if (wrapped && wrapped_size > 4 &&
                npdf_sfnt_prepare(npdf_mut_bytes_view(wrapped, wrapped_size),
                                  wrapped_size) &&
                npdf_stbtt_init_font(&r->font_info, wrapped, 0)) {
              r->font_valid = 1;
              r->font_is_cid = is_cid_cff ? 2 : 0;
            } else {
              free((void*)r->font_data);
              r->font_data = NULL;
            }
          } else {
            free((void*)r->font_data);
            r->font_data = NULL;
          }
        }
      }
    }
    npdf_decoded_stream_destroy(&dec);
  }
  npdf_value_destroy(&fprog);
  if (!r->font_valid) npdf_render_load_fallback_font(r, &font_obj, program_font);
  npdf_value_destroy(&cidfont_owned);
  npdf_value_destroy(&descendants_owned);
  npdf_value_destroy(&font_obj);
  if (r->font_valid) {
    strncpy(r->font_name, cache_key, sizeof(r->font_name) - 1);
    r->font_name[sizeof(r->font_name) - 1] = '\0';
  }
}

__unsafe static int npdf_render_process(npdf_renderer* r, const uint8_t* content,
                               size_t content_size, const npdf_value* resources,
                               int depth);

/* Run the content stream of one Type 3 glyph with its origin at the pen. The
 * font is held by the caller, not by `r`: glyphs may select other fonts. */
__unsafe static npdf_type3_glyph* _Nullable npdf_type3_decoded(npdf_renderer* r, npdf_type3* t,
                                                              uint32_t code) {
  if (code >= 256) return NULL;
  npdf_type3_glyph* g = &t->glyphs[code];
  if (!g->decoded) {
    g->decoded = 1;
    npdf_value proc;
    npdf_value_init(&proc);
    if (npdf_resolve_copy(r->doc, &g->proc, &proc) &&
        proc.kind == NPDF_VALUE_STREAM)
      npdf_document_decode_stream(r->doc, &proc, proc.object_number,
                                  proc.generation, &g->code);
    npdf_value_destroy(&proc);
  }
  return g->code.success && g->code.data && g->code.size ? g : NULL;
}

/* Whether a glyph is painted in the text's color, not in its own: its first
 * operator is d1 then. */
__unsafe static int npdf_type3_is_shape(const npdf_type3_glyph* g) {
  npdf_parser p;
  npdf_parser_init(&p, npdf_bytes_view(g->code.data, g->code.size), g->code.size);
  for (int i = 0; i < 16; ++i) {
    npdf_content_token t = {0};
    if (!npdf_content_next(&p, &t)) return 0;
    const int kind = t.kind;
    const int shape = kind == NPDF_CTOK_OPERATOR && t.op_len == 2 &&
                      npdf_tok_op_eq(&t, "d1", 2);
    npdf_content_token_destroy(&t);
    if (kind != NPDF_CTOK_NUMBER) return shape;
  }
  return 0;
}

__unsafe static void npdf_render_type3_glyph(npdf_renderer* r, npdf_type3* t,
                                             uint32_t code, double x, double y) {
  if (code >= 256) return;
  npdf_type3_glyph* g = npdf_type3_decoded(r, t, code);
  if (!g) return;
  if (r->type3_only && (r->type3_only == 1) != npdf_type3_is_shape(g)) return;
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  double tm[6] = {r->text_matrix[0], r->text_matrix[1], r->text_matrix[2],
                  r->text_matrix[3], x, y};
  double size[6] = {r->gs.font_size * r->gs.text_hscale, 0, 0,
                    r->gs.font_size, 0, r->gs.text_rise};
  npdf_matrix_concat(ctm, tm);
  npdf_matrix_concat(ctm, size);
  npdf_matrix_concat(ctm, t->matrix);
  for (int i = 0; i < 6; ++i)
    if (!isfinite(ctm[i])) return;

  npdf_gstate saved_gs = r->gs;
  npdf_path saved_path = r->path;
  npdf_path_init(&r->path);
  double saved_tm[6];
  npdf_memcpy_bytes(saved_tm, r->text_matrix, sizeof(saved_tm));
  npdf_clip_mask* saved_clip = npdf_clip_retain(r->clip_mask);
  npdf_clip_mask* saved_soft = npdf_clip_retain(r->soft_mask);
  int saved_marked = r->marked_depth;
  r->marked_depth = 0;
  int saved_depth = r->depth;
  const npdf_value* saved_resources = r->resources;
  const npdf_value* active =
      t->resources.kind == NPDF_VALUE_DICT ? &t->resources : saved_resources;
  r->gs.a = ctm[0];
  r->gs.b = ctm[1];
  r->gs.c = ctm[2];
  r->gs.d = ctm[3];
  r->gs.e = ctm[4];
  r->gs.f = ctm[5];
  r->gs.text_render = 0;
  r->resources = active;
  r->in_type3 = 1;
  npdf_render_process(r, npdf_bytes_view(g->code.data, g->code.size),
                      g->code.size, active, 4);
  r->in_type3 = 0;
  r->sheet_on = 0;
  if (r->sheet_key.pattern.resources == active && active != saved_resources)
    npdf_render_sheet_forget(r);
  while (r->depth > saved_depth) {
    r->depth--;
    npdf_clip_release(r->clip_stack[r->depth]);
    r->clip_stack[r->depth] = NULL;
    npdf_clip_release(r->soft_stack[r->depth]);
    r->soft_stack[r->depth] = NULL;
  }
  npdf_path_destroy(&r->path);
  r->path = saved_path;
  r->gs = saved_gs;
  npdf_memcpy_bytes(r->text_matrix, saved_tm, sizeof(saved_tm));
  npdf_clip_release(r->clip_mask);
  r->clip_mask = saved_clip;
  npdf_clip_release(r->soft_mask);
  r->soft_mask = saved_soft;
  r->marked_depth = saved_marked;
  r->hidden_from = 0;
  r->resources = saved_resources;
}

static double npdf_type3_advance(const npdf_renderer* r, const npdf_font* font, uint32_t code,
                                 size_t used) {
  return (npdf_font_width(font, code) / 1000 * r->gs.font_size + r->gs.text_spacing +
          (code == 32 && used == 1 ? r->gs.text_word : 0)) *
         r->gs.text_hscale;
}

__unsafe static void npdf_render_show_type3(npdf_renderer* r,
                                            const uint8_t* __counted_by(len) str,
                                            size_t len, double* pen_x,
                                            double* pen_y) {
  /* Take the font out of the renderer while its glyphs run. */
  npdf_type3* t = r->type3;
  npdf_font* semantic = r->semantic;
  char name[64];
  npdf_memcpy_bytes(name, r->font_name, sizeof(name));
  r->type3 = NULL;
  r->semantic = NULL;
  r->font_valid = 0;
  r->font_name[0] = '\0';
  /* Glyphs drawing text in Type 3 fonts again could go on forever. Mode 3 is
   * formally ignored for these fonts, but marks hidden text all the same. */
  int visible = !r->in_type3 && !r->hidden_from && r->gs.text_render != 3;
  int others = 0; /* what is left to draw in the loop below */
  if (visible && r->vec && r->gs.fill_pattern.valid) {
    /* Glyphs that are shapes make up one mask, painted with the pattern. */
    npdf_vec_shape shape;
    int shapes = 0;
    for (int i = 0; i < 2 && (i == 0 || shapes); ++i) {
      double x = *pen_x, y = *pen_y;
      if (i == 1 && !npdf_vec_shape_begin(r, &shape)) break;
      r->type3_only = 1;
      for (size_t at = 0; at < len;) {
        char scratch[64];
        const uint8_t* __bidi_indexable s = str;
        npdf_decoded_char d = npdf_font_decode_view(semantic, s + at, len - at, scratch);
        if (!d.used) break;
        at += d.used;
        if (i == 0) {
          const npdf_type3_glyph* g = npdf_type3_decoded(r, t, d.code);
          if (g && npdf_type3_is_shape(g)) shapes = 1;
          continue;
        }
        npdf_render_type3_glyph(r, t, d.code, x, y);
        const double advance = npdf_type3_advance(r, semantic, d.code, d.used);
        x += r->text_matrix[0] * advance;
        y += r->text_matrix[1] * advance;
      }
      r->type3_only = 0;
      if (i == 1) npdf_vec_shape_end(r, &shape, 0);
    }
    if (shapes) others = 2;
  }
  for (size_t i = 0; i < len;) {
    char scratch[64];
    const uint8_t* __bidi_indexable s = str;
    npdf_decoded_char d = npdf_font_decode_view(semantic, s + i, len - i, scratch);
    if (!d.used) break;
    i += d.used;
    r->type3_only = others;
    if (visible) npdf_render_type3_glyph(r, t, d.code, *pen_x, *pen_y);
    r->type3_only = 0;
    if (r->vec && !r->in_type3 && !d.unmapped && d.text && d.text_len)
      npdf_vec_text(r, npdf_bytes_view(d.text, d.text_len), d.text_len, *pen_x, *pen_y,
                    npdf_font_width(semantic, d.code) / 1000 * r->gs.font_size);
    double advance = npdf_type3_advance(r, semantic, d.code, d.used);
    *pen_x += r->text_matrix[0] * advance;
    *pen_y += r->text_matrix[1] * advance;
  }
  /* Nothing may keep pointing into this font's resources. */
  const npdf_value* xobjects =
      t->resources.kind == NPDF_VALUE_DICT
          ? npdf_value_dict_get_const(&t->resources, "XObject")
          : NULL;
  if (xobjects && r->xobject_index_dict == xobjects)
    npdf_render_clear_xobject_index(r);
  if (r->font_name[0]) npdf_render_stash_current_font(r);
  npdf_render_forget_direct_fonts(r);
  npdf_render_text_clear_font(r);
  r->type3 = t;
  r->semantic = semantic;
  r->font_valid = 1;
  npdf_memcpy_bytes(r->font_name, name, sizeof(r->font_name));
}

__unsafe static void npdf_render_fill(npdf_renderer* r, int even_odd);
static void npdf_render_end_path(npdf_renderer* r);

/* Curve from the subpath's last point, in device space. */
static int npdf_glyph_curve(npdf_subpath* sp, int exact, npdf_pt p1, npdf_pt p2,
                            npdf_pt p3) {
  if (exact) return npdf_subpath_add_curve(sp, p1, p2, p3);
  const npdf_pt *_Nullable __bidi_indexable pts = npdf_subpath_pts(sp);
  if (!pts || sp->count == 0) return 0;
  const npdf_pt p0 = pts[sp->count - 1];
  double bend = fmax(hypot(p0.x - 2 * p1.x + p2.x, p0.y - 2 * p1.y + p2.y),
                     hypot(p1.x - 2 * p2.x + p3.x, p1.y - 2 * p2.y + p3.y));
  /* Within a tenth of a pixel */
  int n = (int)fmin(64, fmax(1, ceil(sqrt(7.5 * bend))));
  for (int i = 1; i <= n; ++i) {
    double t = (double)i / n, u = 1 - t;
    double w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
    if (!npdf_subpath_add(sp, w0 * p0.x + w1 * p1.x + w2 * p2.x + w3 * p3.x,
                          w0 * p0.y + w1 * p1.y + w2 * p2.y + w3 * p3.y))
      return 0;
  }
  return 1;
}

static npdf_pt npdf_glyph_point(const double m[6], double x, double y) {
  npdf_pt p = {m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]};
  return p;
}

/* Outlines collected per string or text object stop here. */
#define NPDF_GLYPH_CONTOURS_MAX ((size_t)200000)

/* Append a glyph's outline; `m` takes font units to device space. */
__unsafe static void npdf_render_glyph_path(npdf_renderer* r, npdf_path* out,
                                            int glyph, int code,
                                            const double m[6]) {
  if (out->count > NPDF_GLYPH_CONTOURS_MAX) return;
  const int exact = r->vec != NULL;
  if (r->font_is_type1) {
    npdf_t1_outline g;
    if (npdf_type1_glyph_outline_for_code(r->type1, code, &g) != 0) return;
    int start = 0;
    for (int c = 0; g.pts && g.contour_ends && c < g.num_contours; ++c) {
      const npdf_t1_point* __bidi_indexable pts = g.pts;
      const int* __bidi_indexable ends = g.contour_ends;
      int end = ends[c];
      if (end >= g.num_pts) break;
      if (end > start && npdf_path_new_subpath(out)) {
        npdf_subpath* sp = &npdf_path_items(out)[out->count - 1];
        npdf_pt first = npdf_glyph_point(m, pts[start].x, pts[start].y);
        npdf_pt ctl[2] = {first, first};
        int held = 0;
        sp->closed = 1;
        npdf_subpath_add(sp, first.x, first.y);
        for (int k = start + 1; k <= end + 1; ++k) {
          npdf_pt p = k <= end ? npdf_glyph_point(m, pts[k].x, pts[k].y) : first;
          if (k <= end && pts[k].on_curve != 1) {
            if (held > 0) ctl[0] = ctl[1];
            ctl[1] = p;
            if (held++ == 0) ctl[0] = p;
          } else if (held > 0) {
            npdf_glyph_curve(sp, exact, ctl[0], ctl[1], p);
            held = 0;
          } else if (k <= end) {
            npdf_subpath_add(sp, p.x, p.y);
          }
        }
      }
      start = end + 1;
    }
    npdf_t1_outline_free(&g);
    return;
  }
  if (!npdf_sfnt_glyph_ok(npdf_bytes_view(r->font_data, r->font_data_size),
                          r->font_data_size, glyph))
    return;
  npdf_stbtt_shape sh = {0, NULL};
  npdf_stbtt_get_glyph_shape(&r->font_info, glyph, &sh);
  int n = sh.n;
  stbtt_vertex* __counted_by_or_null(n) shape = sh.vertices;
  npdf_subpath* sp = NULL;
  npdf_pt last = {0, 0};
  for (int i = 0; shape && i < n; ++i) {
    const stbtt_vertex v = shape[i];
    npdf_pt p = npdf_glyph_point(m, v.x, v.y);
    npdf_pt q = npdf_glyph_point(m, v.cx, v.cy);
    if (v.type == STBTT_vmove) {
      sp = npdf_path_new_subpath(out) ? &npdf_path_items(out)[out->count - 1] : NULL;
      if (sp) {
        sp->closed = 1;
        npdf_subpath_add(sp, p.x, p.y);
      }
    } else if (sp && v.type == STBTT_vline) {
      npdf_subpath_add(sp, p.x, p.y);
    } else if (sp && v.type == STBTT_vcurve) {
      npdf_pt c1 = {(last.x + 2 * q.x) / 3, (last.y + 2 * q.y) / 3};
      npdf_pt c2 = {(p.x + 2 * q.x) / 3, (p.y + 2 * q.y) / 3};
      npdf_glyph_curve(sp, exact, c1, c2, p);
    } else if (sp && v.type == STBTT_vcubic) {
      npdf_glyph_curve(sp, exact, q, npdf_glyph_point(m, v.cx1, v.cy1), p);
    }
    last = p;
  }
  stbtt_FreeShape(&r->font_info, shape);
}

/* Paint the outlines of a string as its rendering mode says (9.3.6), and keep
 * them if they are to clip. */
__unsafe static void npdf_render_text_run(npdf_renderer* r, npdf_path* run) {
  const int mode = r->gs.text_render;
  if (run->count == 0) return;
  npdf_path saved = r->path;
  r->path = *run;
  if (mode % 4 == 0 || mode % 4 == 2) npdf_render_fill(r, 0);
  if (mode % 4 == 1 || mode % 4 == 2) {
    /* A thin line around filled glyphs makes them bold; keep it thin. */
    r->gs.pen.unsnapped = 1;
    r->gs.pen.hairline = mode % 4 == 2;
    npdf_render_stroke(r);
    r->gs.pen.unsnapped = r->gs.pen.hairline = 0;
  }
  *run = r->path;
  r->path = saved;
  if (mode < 4) return;
  for (size_t i = 0; i < run->count; ++i) {
    const npdf_subpath* from = &npdf_path_items(run)[i];
    const npdf_pt* _Nullable __bidi_indexable pts = npdf_subpath_pts(from);
    if (r->text_clip.count > NPDF_GLYPH_CONTOURS_MAX) return;
    if (!pts || !npdf_path_new_subpath(&r->text_clip)) continue;
    npdf_subpath* to = &npdf_path_items(&r->text_clip)[r->text_clip.count - 1];
    to->closed = 1;
    for (size_t k = 0; k < from->count; ++k)
      npdf_subpath_add(to, pts[k].x, pts[k].y);
  }
}

/* ET: the glyphs shown in modes 4 to 7, if any, become part of the clip. */
__unsafe static void npdf_render_clip_text(npdf_renderer* r) {
  if (r->text_clip.count == 0) return;
  npdf_path saved = r->path;
  r->path = r->text_clip;
  npdf_render_apply_clip(r, 0);
  r->text_clip = r->path;
  r->path = saved;
  npdf_path_clear(&r->text_clip);
}

__unsafe static void npdf_render_show_text(npdf_renderer* r, const uint8_t* __counted_by(len) str,
                                  size_t len, double* pen_x, double* pen_y) {
  if (!r->font_valid && len && r->gs.text_render != 3 && !r->hidden_from)
    npdf_fallback_font_note_missing(r->doc, r->missing_face);
  if (!r->font_valid || !r->semantic || !len) return;
  if (r->type3) {
    npdf_render_show_type3(r, str, len, pen_x, pen_y);
    return;
  }
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  double tm[6];
  npdf_memcpy_bytes(tm, r->text_matrix, sizeof(tm));
  tm[4] = *pen_x;
  tm[5] = *pen_y;
  npdf_matrix_concat(ctm, tm);
  double norm =
      fmax(hypot(ctm[0] * r->gs.text_hscale, ctm[1] * r->gs.text_hscale),
           hypot(ctm[2], ctm[3]));
  if (!isfinite(norm) || norm < 1e-12 || r->gs.font_size == 0) return;
  double upem = r->font_is_type1 ? 1.0 / npdf_type1_font_scale(r->type1)
                                 : 1.0 / stbtt_ScaleForMappingEmToPixels(
                                             &r->font_info, 1.0f);
  if (!isfinite(upem) || upem <= 0) return;
  /* A negative size turns glyphs around. */
  const double turn = r->gs.font_size < 0 ? -1 : 1;
  double scale = fabs(r->gs.font_size) * norm * r->view.scale / upem;
  if (!isfinite(scale) || scale <= 0 || scale > 1000) return;
  if (fabs(r->t1_cache_scale - scale) > 1e-12) {
    for (int j = 0; j < 256; j++) {
      free(r->t1_cache[j].pixels);
      npdf_memset_bytes(&r->t1_cache[j], 0, sizeof(r->t1_cache[j]));
    }
    r->t1_cache_scale = scale;
  }
  /* Most text is painted from bitmaps. The other modes, patterns and huge
   * glyphs need outlines, which are collected for the whole string. */
  const int mode = r->gs.text_render;
  const int outlined = mode != 0 || r->gs.fill_pattern.valid || r->sheet_on;
  npdf_path run;
  npdf_path_init(&run);
  npdf_vector_run vrun = {0};
  for (size_t i = 0; i < len;) {
    char scratch[64];
    const uint8_t* __bidi_indexable sw = str;
    npdf_decoded_char d = npdf_font_decode_view(r->semantic, sw + i, len - i, scratch);
    if (!d.used) break;
    i += d.used;
    int glyph = (int)d.code;
    if (!r->font_is_type1) {
      if (r->font_is_fallback) {
        uint32_t cp = npdf_fallback_codepoint(
            r->semantic, d.code, npdf_bytes_view(d.text, d.text_len),
            d.text_len, d.unmapped);
        glyph = cp ? npdf_render_glyph_index(r, (uint32_t)cp) : 0;
        /* Heavy check marks and crosses of forms: the bundled symbol font has
         * only the light check mark and the multiplication sign. */
        if (!glyph && cp == 0x2714)
          glyph = npdf_render_glyph_index(r, 0x2713);
        if (!glyph && cp >= 0x2715 && cp <= 0x2718)
          glyph = npdf_render_glyph_index(r, 0xd7);
      } else if (r->font_is_cid) {
        size_t off = (size_t)d.code * 2;
        if (r->cid_to_gid && r->font_is_cid == 2) glyph = 0;
        if (r->cid_to_gid && off + 1 < r->cid_to_gid_size)
          glyph = ((int)r->cid_to_gid[off] << 8) | r->cid_to_gid[off + 1];
      } else {
        uint32_t cp = r->semantic->encoding[d.code & 255];
        int raw = NPDF_SFNT_RAW_CODE_BASE + (int)(d.code & 255);
        size_t off = (size_t)(d.code & 255) * 2;
        glyph = r->font_raw_codes == 2
                    ? npdf_render_glyph_index(r, (uint32_t)raw)
                    : 0;
        int named = r->cid_to_gid && off + 1 < r->cid_to_gid_size
                        ? ((int)r->cid_to_gid[off] << 8) | r->cid_to_gid[off + 1] : 0;
        if (named && !(named & NPDF_GLYPH_UNSURE)) glyph = named;
        if (!glyph) glyph = npdf_render_glyph_index(r, (uint32_t)cp);
        if (!glyph) glyph = named & ~NPDF_GLYPH_UNSURE;
        if (!glyph && r->font_raw_codes)
          glyph = npdf_render_glyph_index(r, (uint32_t)raw);
        if (!glyph) glyph = npdf_render_glyph_index(r, d.code);
      }
      if (glyph < 0 || glyph >= r->font_info.numGlyphs) glyph = 0;
    }
    npdf_t1_cached_glyph* cg = &r->t1_cache[(unsigned)glyph % 256];
    if (!cg->ready || cg->glyph != glyph) {
      free(cg->pixels);
      npdf_memset_bytes(cg, 0, sizeof(*cg));
      cg->ready = 1;
      cg->glyph = glyph;
      int gx1 = 0, gy1 = 0;
      if (r->font_is_type1) {
        npdf_t1_outline outline;
        if (npdf_type1_glyph_outline_for_code(r->type1, (int)d.code,
                                              &outline) == 0) {
          npdf_t1_rasterize(&outline, scale, &cg->gx0, &cg->gy0, &gx1, &gy1,
                            NULL, 0, 0, 0);
          cg->w = gx1 - cg->gx0;
          cg->h = gy1 - cg->gy0;
          cg->advance = outline.advance;
          if (!r->vec && cg->w > 0 && cg->h > 0 && cg->w < 4096 && cg->h < 4096 &&
              (size_t)cg->w * cg->h <= 1024 * 1024) {
            size_t bitmap_size = (size_t)cg->w * cg->h;
            uint8_t* bitmap = (uint8_t*)calloc(bitmap_size, 1);
            if (bitmap) {
              npdf_t1_rasterize(&outline, scale, &cg->gx0, &cg->gy0, &gx1, &gy1,
                                bitmap, bitmap_size, cg->w, cg->h);
              cg->size = bitmap_size;
              cg->pixels = bitmap;
            }
          }
          npdf_t1_outline_free(&outline);
        }
      } else {
        int drawable = npdf_sfnt_glyph_ok(
            npdf_bytes_view(r->font_data, r->font_data_size), r->font_data_size,
            glyph);
        if (drawable)
          stbtt_GetGlyphBitmapBox(&r->font_info, glyph, (float)scale,
                                  (float)scale, &cg->gx0, &cg->gy0, &gx1, &gy1);
        cg->w = gx1 - cg->gx0;
        cg->h = gy1 - cg->gy0;
        int lsb;
        stbtt_GetGlyphHMetrics(&r->font_info, glyph, &cg->advance, &lsb);
        if (!r->vec && cg->w > 0 && cg->h > 0 && cg->w < 4096 && cg->h < 4096 &&
            (size_t)cg->w * cg->h <= 1024 * 1024) {
          size_t bitmap_size = (size_t)cg->w * cg->h;
          uint8_t* bitmap = (uint8_t*)malloc(bitmap_size);
          if (bitmap) {
            stbtt_MakeGlyphBitmap(&r->font_info, bitmap, cg->w, cg->h,
                                  cg->w, (float)scale, (float)scale, glyph);
            cg->size = bitmap_size;
            cg->pixels = bitmap;
          }
        }
      }
    }
    double ux = *pen_x + r->text_matrix[2] * r->gs.text_rise,
           uy = *pen_y + r->text_matrix[3] * r->gs.text_rise;
    double down = 0; /* how far vertical text goes on */
    if (r->semantic->vertical) {
      double vx, vy;
      npdf_font_vertical_metrics(r->semantic, d.code, &vx, &vy, &down);
      vx *= r->gs.font_size * r->gs.text_hscale / 1000;
      vy *= r->gs.font_size / 1000;
      ux -= r->text_matrix[0] * vx + r->text_matrix[2] * vy;
      uy -= r->text_matrix[1] * vx + r->text_matrix[3] * vy;
    }
    double tx = r->gs.a * ux + r->gs.c * uy + r->gs.e,
           ty = r->gs.b * ux + r->gs.d * uy + r->gs.f, dx, dy;
    npdf_view_map(&r->view, tx, ty, &dx, &dy);
    double a = turn * ctm[0] * r->gs.text_hscale / norm,
           b = -turn * ctm[1] * r->gs.text_hscale / norm,
           c = -turn * ctm[2] / norm, dm = turn * ctm[3] / norm, det = a * dm - b * c;
    const uint8_t* _Nullable __bidi_indexable gpix = cg->pixels;
    /* A substitute's .notdef box would only be noise. */
    const int blank = mode == 3 || (r->font_is_fallback && glyph == 0);
    if (r->hidden_from || blank || outlined) gpix = NULL;
    if (r->font_is_fallback && !r->semantic->composite &&
        r->semantic->has_widths && cg->advance > 0) {
      /* Squeeze a substitute that is wider than the font it stands in for. */
      double fit = npdf_font_width(r->semantic, d.code) * upem /
                   (1000.0 * cg->advance);
      if (fit > 0 && fit < 0.98) {
        if (fit < 0.5) fit = 0.5;
        a *= fit;
        b *= fit;
        det *= fit;
      }
    }
    if (r->vec && !outlined) {
      if (!blank && !r->hidden_from && fabs(det) > 1e-12 && cg->w > 0 && cg->h > 0) {
        const double place[6] = {a * scale, b * scale, -c * scale, -dm * scale, dx, dy};
        npdf_vec_glyph(r, &vrun, cg, (int)d.code, place);
      }
    } else if (!blank && fabs(det) > 1e-12 &&
        (outlined || (!cg->pixels && cg->w > 0 && cg->h > 0))) {
        const double place[6] = {a * scale, b * scale, -c * scale, -dm * scale, dx, dy};
        npdf_render_glyph_path(r, &run, glyph, (int)d.code, place);
    }
    if (gpix && fabs(det) > 1e-12) {
      double minx = INFINITY, miny = INFINITY, maxx = -INFINITY,
             maxy = -INFINITY;
      for (int j = 0; j < 4; j++) {
        double x = cg->gx0 + (j & 1 ? cg->w : 0),
               y = cg->gy0 + (j & 2 ? cg->h : 0), px = dx + a * x + c * y,
               py = dy + b * x + dm * y;
        minx = fmin(minx, px);
        maxx = fmax(maxx, px);
        miny = fmin(miny, py);
        maxy = fmax(maxy, py);
      }
      if (isfinite(minx) && isfinite(miny) && isfinite(maxx) &&
          isfinite(maxy)) {
        int x0 = (int)fmax(0, fmin(r->fb.w, floor(minx) - 1)),
            x1 = (int)fmax(0, fmin(r->fb.w, ceil(maxx) + 1));
        int y0 = (int)fmax(0, fmin(r->fb.h, floor(miny) - 1)),
            y1 = (int)fmax(0, fmin(r->fb.h, ceil(maxy) + 1));
        for (int y = y0; y < y1; y++)
          for (int x = x0; x < x1; x++) {
            double ox = x + .5 - dx, oy = y + .5 - dy;
            double gx = (dm * ox - c * oy) / det - cg->gx0 - .5,
                   gy = (-b * ox + a * oy) / det - cg->gy0 - .5;
            if (gx < -1 || gy < -1 || gx >= cg->w || gy >= cg->h) continue;
            int ix = (int)floor(gx), iy = (int)floor(gy);
            double fx = gx - ix, fy = gy - iy, cov = 0;
            for (int yy = 0; yy < 2; yy++)
              for (int xx = 0; xx < 2; xx++) {
                int xx0 = ix + xx, yy0 = iy + yy;
                if (xx0 >= 0 && yy0 >= 0 && xx0 < cg->w && yy0 < cg->h) {
                  cov += gpix[(size_t)yy0 * cg->w + xx0] *
                         (xx ? fx : 1 - fx) * (yy ? fy : 1 - fy);
                }
              }
            size_t pixel = (size_t)y * r->fb.w + x;
            if (cov <= 0 || (r->clip_mask && !r->clip_mask->pixels[pixel]))
              continue;
            double alpha = cov / 255.0 * r->gs.fill_opacity *
                           r->gs.group_opacity * npdf_render_veil(r, pixel);
            size_t off = pixel * r->fb.channels;
            uint8_t colors[3] = {(uint8_t)(clamp01(r->gs.fill_r) * 255 + 0.5),
                                 (uint8_t)(clamp01(r->gs.fill_g) * 255 + 0.5),
                                 (uint8_t)(clamp01(r->gs.fill_b) * 255 + 0.5)};
            uint8_t blended[3];
            npdf_blend_rgb(colors[0], colors[1], colors[2], npdf_fb_pixels(&r->fb)[off],
                           npdf_fb_pixels(&r->fb)[off + 1], npdf_fb_pixels(&r->fb)[off + 2],
                           r->gs.blend_mode, &blended[0], &blended[1], &blended[2]);
            for (int k = 0; k < 3; k++) {
              uint8_t v = blended[k];
              npdf_fb_pixels(&r->fb)[off + k] =
                  (uint8_t)(alpha * v + (1 - alpha) * npdf_fb_pixels(&r->fb)[off + k] +
                            .5);
            }
          }
      }
    }
    const int space = d.used == 1 && sw[i - 1] == 32;
    double width = npdf_font_width(r->semantic, d.code) / 1000 * r->gs.font_size;
    if (!r->semantic->has_widths && !r->semantic->composite)
      width = cg->advance / upem * r->gs.font_size;
    if (r->semantic->no_metrics && r->font_is_fallback && glyph)
      width = cg->advance / upem * r->gs.font_size;
    if (r->vec && !d.unmapped && d.text && d.text_len)
      npdf_vec_text(r, npdf_bytes_view(d.text, d.text_len), d.text_len, *pen_x, *pen_y, width);
    double advance = (width + r->gs.text_spacing +
                      (space ? r->gs.text_word : 0)) *
                     r->gs.text_hscale;
    if (r->semantic->vertical) {
      advance = down / 1000 * r->gs.font_size + r->gs.text_spacing +
                (space ? r->gs.text_word : 0);
      *pen_x += r->text_matrix[2] * advance;
      *pen_y += r->text_matrix[3] * advance;
    } else {
      *pen_x += r->text_matrix[0] * advance;
      *pen_y += r->text_matrix[1] * advance;
    }
  }
  if (r->vec) npdf_vec_run_flush(r, &vrun);
  npdf_render_text_run(r, &run);
  npdf_path_destroy(&run);
}

/* Fill then stroke the current path (used by B/b operators). `even_odd`
 * selects the fill winding rule; the stroke always follows the outline. */
__unsafe static void npdf_render_apply_clip(npdf_renderer* r, int even_odd);

/* Fill the current path, and leave it in place. */
__unsafe static void npdf_render_fill(npdf_renderer* r, int even_odd) {
  if (r->hidden_from || r->path.count == 0) return;
  if (r->gs.fill_pattern.valid) {
    npdf_clip_mask* saved_clip = npdf_clip_retain(r->clip_mask);
    npdf_render_apply_clip(r, even_odd);
    npdf_render_paint_pattern(r, 0);
    npdf_clip_release(r->clip_mask);
    r->clip_mask = saved_clip;
    return;
  }
  npdf_render_fill_plain(r, even_odd);
}

static void npdf_fill_and_stroke(npdf_renderer* r, int even_odd) {
  npdf_render_fill(r, even_odd);
  npdf_render_stroke(r);
  npdf_render_end_path(r);
}

__unsafe static void npdf_render_apply_clip(npdf_renderer* r, int even_odd) {
  double box[4];
  if (r->vec) {
    npdf_vec_clip(r, even_odd);
    return;
  }
  if (!npdf_path_box(&r->path, box)) {
    npdf_outline outline = {0};
    outline.w = r->fb.w;
    outline.h = r->fb.h;
    outline.even_odd = even_odd;
    npdf_outline_path(&outline, &r->path);
    npdf_render_clip_outline(r, &outline);
    npdf_outline_destroy(&outline);
    return;
  }
  /* Upright rectangles take whole pixels, those whose center is inside:
   * pictures cut into tiles must not show their seams. */
  size_t pixel_count = 0;
  if (!npdf_size_mul((size_t)r->fb.w, (size_t)r->fb.h, &pixel_count)) return;
  npdf_clip_mask* next = npdf_clip_create(pixel_count);
  if (!next) return;
  const uint8_t* _Nullable __bidi_indexable prev = npdf_clip_pixels(r->clip_mask);
  uint8_t* __bidi_indexable mask = next->pixels;
  next->graded = r->clip_mask && r->clip_mask->graded;
  const double w = r->fb.w, h = r->fb.h;
  size_t x0 = (size_t)fmin(w, fmax(0, ceil(box[0] - 0.5)));
  size_t y0 = (size_t)fmin(h, fmax(0, ceil(box[1] - 0.5)));
  size_t x1 = (size_t)fmin(w, fmax(0, ceil(box[2] - 0.5)));
  size_t y1 = (size_t)fmin(h, fmax(0, ceil(box[3] - 0.5)));
  for (size_t y = y0; y < y1; ++y)
    for (size_t i = y * r->fb.w + x0; i < y * r->fb.w + x1; ++i)
      mask[i] = prev ? prev[i] : 255;
  npdf_clip_release(r->clip_mask);
  r->clip_mask = next;
}

/* The current path has been painted: clip to it if W asked for that. */
static void npdf_render_end_path(npdf_renderer* r) {
  if (r->pending_clip && r->path.count > 0)
    npdf_render_apply_clip(r, r->pending_clip == 2);
  r->pending_clip = 0;
  npdf_path_clear(&r->path);
}

/* Operand of J and j, 0 to 2. */
static int npdf_line_style(double v) { return v == 1 ? 1 : v == 2 ? 2 : 0; }

static int npdf_dict_real(const npdf_value* dict, const char* __null_terminated key,
                          double* out) {
  const npdf_value* v = npdf_value_dict_get_const(dict, key);
  if (!v || v->kind != NPDF_VALUE_NUMBER) return 0;
  *out = npdf_value_as_real(v);
  return 1;
}

/* /BC of a luminosity mask: what is behind the group, as a color of the
 * group's color space; black unless given. */
__unsafe static void npdf_soft_backdrop(npdf_renderer* r, const npdf_value* mask,
                                        const npdf_value* group, uint8_t rgb[3]) {
  npdf_value bc, attributes;
  npdf_value_init(&bc);
  npdf_value_init(&attributes);
  rgb[0] = rgb[1] = rgb[2] = 0;
  npdf_resolve_entry(r->doc, mask, "BC", &bc);
  npdf_resolve_entry(r->doc, group, "Group", &attributes);
  size_t n = bc.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&bc) : 0;
  if (n > 0 && n <= 8) {
    double c[8] = {0}, red = 0, green = 0, blue = 0;
    for (size_t i = 0; i < n; ++i) {
      const npdf_value* v = npdf_value_array_get_const(&bc, i);
      c[i] = v ? npdf_value_as_real(v) : 0;
    }
    const npdf_value* space = attributes.kind == NPDF_VALUE_DICT
                                  ? npdf_value_dict_get_const(&attributes, "CS")
                                  : NULL;
    npdf_color_space* cs = space ? npdf_color_resolve(r->doc, space, NULL) : NULL;
    if (!cs || cs->n_comps != (int)n) {
      npdf_color_space_destroy(cs);
      cs = npdf_color_resolve_name(
          r->doc, n == 1 ? "DeviceGray" : n == 4 ? "DeviceCMYK" : "DeviceRGB");
    }
    if (cs && cs->n_comps == (int)n) {
      npdf_color_to_rgb(cs, c, (int)n, &red, &green, &blue);
      rgb[0] = npdf_blend_to_u8(red);
      rgb[1] = npdf_blend_to_u8(green);
      rgb[2] = npdf_blend_to_u8(blue);
    }
    npdf_color_space_destroy(cs);
  }
  npdf_value_destroy(&bc);
  npdf_value_destroy(&attributes);
}

/* /TR: a function from mask value to mask value, as a table. */
static void npdf_soft_transfer(npdf_document* doc, const npdf_value* mask,
                               uint8_t table[256]) {
  for (int i = 0; i < 256; ++i) table[i] = (uint8_t)i;
  npdf_value tr;
  npdf_value_init(&tr);
  npdf_resolve_entry(doc, mask, "TR", &tr);
  if (tr.kind == NPDF_VALUE_DICT || tr.kind == NPDF_VALUE_STREAM) {
    npdf_function* _Owned _Nullable fn = npdf_function_parse(doc, &tr);
    if (fn) {
      for (int i = 0; i < 256; ++i) {
        const double in[1] = {i / 255.0};
        double out[1] = {in[0]};
        npdf_function_eval_n(fn, in, 1, out, 1);
        table[i] = npdf_blend_to_u8(out[0]);
      }
      npdf_function_destroy(fn);
    }
  }
  npdf_value_destroy(&tr);
}

/* Draw a soft mask's group into `target`, which holds its backdrop. The
 * caller has set the graphics state up. */
__unsafe static void npdf_soft_draw(npdf_renderer* r, const npdf_value* group_ref,
                                    uint8_t* target, size_t size) {
  size_t page_size = r->fb.size;
  uint8_t* __bidi_indexable page = r->fb.pixels;
  const npdf_value* saved_resources = r->resources;
  npdf_value entry, xobjects, resources;
  npdf_value_init(&entry);
  npdf_value_init(&xobjects);
  npdf_value_init(&resources);
  npdf_value_set_dict(&xobjects);
  npdf_value_set_dict(&resources);
  if (npdf_value_copy(&entry, group_ref) &&
      npdf_value_dict_set(&xobjects, "G", &entry) &&
      npdf_value_dict_set(&resources, "XObject", &xobjects)) {
    r->fb.size = size;
    r->fb.pixels = NPDF_VIEW(uint8_t*, target, size);
    r->resources = &resources;
    r->group_inline_once = 1;
    npdf_render_draw_xobject(r, "G", &resources, 1);
    r->group_inline_once = 0;
    r->resources = saved_resources;
    r->fb.size = page_size;
    r->fb.pixels = page;
  }
  npdf_render_clear_xobject_index(r);
  npdf_render_forget_direct_fonts(r);
  npdf_value_destroy(&entry);
  npdf_value_destroy(&xobjects);
  npdf_value_destroy(&resources);
}

/* A clip with every pixel that shows at all shown fully. */
__unsafe static npdf_clip_mask* npdf_clip_whole(npdf_clip_mask* clip) {
  if (!clip || !clip->graded) return npdf_clip_retain(clip);
  npdf_clip_mask* out = npdf_clip_create(clip->pixel_count);
  if (!out) return npdf_clip_retain(clip);
  const uint8_t* __bidi_indexable from = clip->pixels;
  uint8_t* __bidi_indexable to = out->pixels;
  for (size_t i = 0; i < clip->pixel_count; ++i) to[i] = from[i] ? 255 : 0;
  return out;
}

/* Render the mask in the current coordinate system (11.6.5.2). Only the part
 * inside the current clip is valid: Q restores both together, and until then
 * the clip can only shrink. */
__unsafe static npdf_clip_mask* npdf_soft_make(npdf_renderer* r,
                                               const npdf_value* mask,
                                               const npdf_value* group_ref,
                                               const npdf_value* group,
                                               int luminosity) {
  size_t pixels = r->vec ? 0 : (size_t)r->fb.w * r->fb.h, size = pixels * 3;
  uint8_t back[3], table[256];
  npdf_clip_mask* out = npdf_clip_create(pixels);
  uint8_t* first = (uint8_t*)malloc(size ? size : 1);
  uint8_t* second = luminosity ? NULL : (uint8_t*)malloc(size ? size : 1);
  if (!out || !first || (!luminosity && !second)) {
    npdf_clip_release(out);
    free(first);
    free(second);
    return NULL;
  }
  npdf_soft_transfer(r->doc, mask, table);
  npdf_soft_backdrop(r, mask, group, back);

  npdf_gstate saved_gs = r->gs;
  npdf_clip_mask* saved_clip = r->clip_mask;
  npdf_clip_mask* saved_soft = r->soft_mask;
  int saved_type3 = r->in_type3, saved_hidden = r->hidden_from;
  int saved_offscreen = r->group_offscreen_depth;
  int saved_sheet = r->sheet_on, saved_fixed = r->fixed_color;
  r->sheet_on = r->fixed_color = 0;
  r->clip_mask = r->vec ? NULL : npdf_clip_whole(saved_clip);
  r->soft_mask = NULL;
  r->in_type3 = 0;
  r->hidden_from = 0;
  r->group_offscreen_depth = 0;
  r->gs.fill_r = r->gs.fill_g = r->gs.fill_b = 0;
  r->gs.stroke_r = r->gs.stroke_g = r->gs.stroke_b = 0;
  r->gs.fill_cs = r->gs.stroke_cs = r->cs_gray;
  r->gs.fill_pattern.valid = r->gs.stroke_pattern.valid = 0;
  r->gs.fill_opacity = r->gs.stroke_opacity = r->gs.group_opacity = 1.0;
  r->gs.blend_mode = 0;
  r->soft_mask_depth++;

  npdf_pixel_rect rc;
  if (r->vec) npdf_vec_mask(r, out, group_ref, luminosity, back, table, first);
  int any = !r->vec && npdf_render_form_rect(r, npdf_value_stream_dict_const(group), &rc);
  double level = luminosity ? 0.3 * back[0] + 0.59 * back[1] + 0.11 * back[2] : 0;
  uint8_t* __bidi_indexable result = out->pixels;
  if (pixels) npdf_memset_bytes(result, table[(int)(level + 0.5)], pixels);
  if (any) {
    for (uint32_t y = rc.y0; y < rc.y1; ++y) {
      size_t row = (size_t)y * r->fb.w;
      for (size_t i = row + rc.x0; i < row + rc.x1; ++i) {
        for (size_t k = 0; k < 3; ++k) {
          first[i * 3 + k] = luminosity ? back[k] : 255;
          if (second) second[i * 3 + k] = 0;
        }
      }
    }
    npdf_soft_draw(r, group_ref, first, size);
    if (second) npdf_soft_draw(r, group_ref, second, size);
    for (uint32_t y = rc.y0; y < rc.y1; ++y) {
      size_t row = (size_t)y * r->fb.w;
      for (size_t i = row + rc.x0; i < row + rc.x1; ++i) {
        const uint8_t a = first[i * 3], b = first[i * 3 + 1], c = first[i * 3 + 2];
        double v = 0.3 * a + 0.59 * b + 0.11 * c;
        if (second) /* white where it is transparent, black where it is not */
          v = 255.0 - ((a - second[i * 3]) + (b - second[i * 3 + 1]) +
                       (c - second[i * 3 + 2])) / 3.0;
        result[i] = table[v <= 0 ? 0 : v >= 255 ? 255 : (int)(v + 0.5)];
      }
    }
  }
  r->soft_mask_depth--;
  r->gs = saved_gs;
  npdf_clip_release(r->clip_mask);
  r->clip_mask = saved_clip;
  npdf_clip_release(r->soft_mask);
  r->soft_mask = saved_soft;
  r->in_type3 = saved_type3;
  r->hidden_from = saved_hidden;
  r->group_offscreen_depth = saved_offscreen;
  r->sheet_on = saved_sheet;
  r->fixed_color = saved_fixed;
  if (r->gs.text_resources)
    npdf_render_resolve_font(r, r->gs.text_resources, r->gs.text_font_name);
  free(first);
  free(second);
  return out;
}

/* The /SMask entry of a graphics state dictionary: a dictionary, or /None. */
__unsafe static void npdf_render_set_soft_mask(npdf_renderer* r,
                                               const npdf_value* value) {
  npdf_clip_release(r->soft_mask);
  r->soft_mask = NULL;
  npdf_value mask;
  npdf_value_init(&mask);
  if (!npdf_resolve_copy(r->doc, value, &mask) || mask.kind != NPDF_VALUE_DICT ||
      r->soft_mask_depth >= 2 || r->fb.channels != 3) {
    npdf_value_destroy(&mask);
    return;
  }
  const npdf_value* g = npdf_value_dict_get_const(&mask, "G");
  const npdf_value* kind = npdf_value_dict_get_const(&mask, "S");
  int luminosity = kind && kind->kind == NPDF_VALUE_NAME && npdf_value_name(kind) &&
                   strcmp(npdf_value_name(kind), "Luminosity") == 0;
  int plain = !npdf_value_dict_get_const(&mask, "BC") &&
              !npdf_value_dict_get_const(&mask, "TR");
  const double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  if (g && g->kind == NPDF_VALUE_REFERENCE) {
    if (plain && r->last_soft && r->last_soft_group == g->ref.object_number &&
        r->last_soft_luminosity == luminosity &&
        r->last_soft_clip == r->clip_mask &&
        npdf_memcmp_bytes(ctm, r->last_soft_ctm, sizeof(ctm)) == 0) {
      r->soft_mask = npdf_clip_retain(r->last_soft);
    } else {
      npdf_resolved_object group;
      npdf_document_load_object(r->doc, g->ref.object_number, g->ref.generation,
                                &group);
      if (group.success && group.value.kind == NPDF_VALUE_STREAM)
        r->soft_mask = npdf_soft_make(r, &mask, g, &group.value, luminosity);
      npdf_resolved_object_destroy(&group);
      if (plain && r->soft_mask) {
        npdf_clip_release(r->last_soft);
        r->last_soft = npdf_clip_retain(r->soft_mask);
        npdf_clip_release(r->last_soft_clip);
        r->last_soft_clip = npdf_clip_retain(r->clip_mask);
        r->last_soft_group = g->ref.object_number;
        r->last_soft_luminosity = luminosity;
        npdf_memcpy_bytes(r->last_soft_ctm, ctm, sizeof(ctm));
      }
    }
  }
  npdf_value_destroy(&mask);
}

/* Apply a graphics state parameter dictionary (gs operator). */
static void npdf_render_ext_gstate(npdf_renderer* r, const npdf_value* dict) {
  double v = 0;
  if (dict->kind != NPDF_VALUE_DICT) return;
  const npdf_value* bm = npdf_value_dict_get_const(dict, "BM");
  if (bm) r->gs.blend_mode = npdf_blend_mode_from_value(bm);
  const npdf_value* soft = npdf_value_dict_get_const(dict, "SMask");
  if (soft) npdf_render_set_soft_mask(r, soft);
  if (npdf_dict_real(dict, "ca", &v)) r->gs.fill_opacity = clamp01(v);
  if (npdf_dict_real(dict, "CA", &v)) r->gs.stroke_opacity = clamp01(v);
  if (npdf_dict_real(dict, "LW", &v)) r->gs.pen.width = v;
  if (npdf_dict_real(dict, "LC", &v)) r->gs.pen.cap = npdf_line_style(v);
  if (npdf_dict_real(dict, "LJ", &v)) r->gs.pen.join = npdf_line_style(v);
  if (npdf_dict_real(dict, "ML", &v)) r->gs.pen.miter_limit = v;
  const npdf_value* d = npdf_value_dict_get_const(dict, "D"); /* [[...] phase] */
  if (d && d->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(d) == 2) {
    const npdf_value* lengths = npdf_value_array_get_const(d, 0);
    const npdf_value* phase = npdf_value_array_get_const(d, 1);
    if (lengths && lengths->kind == NPDF_VALUE_ARRAY && phase) {
      double dash[NPDF_DASH_MAX + 1];
      size_t n = 0;
      for (size_t i = 0;
           i < npdf_value_array_length(lengths) && i < NPDF_DASH_MAX + 1; ++i) {
        const npdf_value* item = npdf_value_array_get_const(lengths, i);
        dash[n++] = item ? npdf_value_as_real(item) : 0;
      }
      npdf_pen_set_dash(&r->gs.pen, dash, n, npdf_value_as_real(phase));
    }
  }
}

static int npdf_op_sets_color(const npdf_content_token* tok) {
  static const char* const _Static ops[] = {"g",  "G",  "k",  "K",   "rg",  "RG", "cs",
                                            "CS", "sc", "SC", "scn", "SCN", "sh"};
  for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
    size_t n = strlen(ops[i]);
    if (tok->op_len == n && npdf_tok_op_eq(tok, __null_terminated_to_indexable(ops[i]), n))
      return 1;
  }
  return 0;
}

__unsafe static int npdf_render_process(npdf_renderer* r, const uint8_t* content,
                               size_t content_size, const npdf_value* resources,
                               int depth) {
  npdf_parser p;
  const uint8_t *__bidi_indexable content_v =
      NPDF_VIEW(const uint8_t *, content, content_size ? content_size : 1);
  npdf_parser_init(&p, content_v, content_size);

  double args[8];
  int arg_count = 0;
  char pending_xobj[64] = "";
  char tag[64] = ""; /* the name before */
  double dash[NPDF_DASH_MAX + 1];
  size_t dash_count = 0;
  double pen_x = 0, pen_y = 0;
  int in_text = 0;
  double tlm_x = 0, tlm_y = 0;
  const uint8_t* outer = r->content;
  const size_t outer_size = r->content_size;
  npdf_lost_fonts* outer_lost = r->lost_fonts;
  r->content = content;
  r->content_size = content_size;
  r->lost_fonts = NULL;

  for (;;) {
    npdf_content_token tok = {0};
    if (r->vec && r->vec->failed) break;
    if (!npdf_content_next(&p, &tok) || tok.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&tok);
      break;
    }
    if (tok.kind == NPDF_CTOK_NUMBER) {
      if (arg_count < 8) args[arg_count++] = tok.number;
      continue;
    }
    if (tok.kind == NPDF_CTOK_NAME && tok.name) {
      npdf_memcpy_bytes(tag, pending_xobj, sizeof(tag));
      strncpy(pending_xobj, tok.name, sizeof(pending_xobj) - 1);
      pending_xobj[sizeof(pending_xobj) - 1] = '\0';
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_STRING) {
      uint8_t* _Nullable __bidi_indexable str = tok.str;
      size_t len = tok.str_len;
      npdf_parser save = p;
      npdf_content_token op;
      npdf_memset_bytes(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR) {
        if (in_text && ((op.op_len == 2 && npdf_tok_op_eq(&op, "Tj", 2)) ||
                        (op.op_len == 1 && op.op[0] == '\'') ||
                        (op.op_len == 1 && op.op[0] == '"'))) {
          if (op.op_len == 1) {
            if (op.op[0] == '"' && arg_count >= 2) {
              r->gs.text_word = args[0];
              r->gs.text_spacing = args[1];
            }
            tlm_x -= r->text_matrix[2] * r->gs.text_leading;
            tlm_y -= r->text_matrix[3] * r->gs.text_leading;
            pen_x = tlm_x;
            pen_y = tlm_y;
          }
          if (str) npdf_render_show_text(r, str, len, &pen_x, &pen_y);
        }
      } else {
        p = save;
      }
      arg_count = 0;
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_ARRAY) {
      npdf_parser save = p;
      npdf_content_token op;
      npdf_memset_bytes(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR &&
          op.op_len == 2 && npdf_tok_op_eq(&op, "TJ", 2) && in_text) {
        for (size_t i = 0; i < tok.elem_count; ++i) {
          if (npdf_ctok_elements(&tok)[i].kind == NPDF_CTOK_STRING) {
            npdf_render_show_text(r, npdf_ctok_elements(&tok)[i].str,
                                  npdf_ctok_elements(&tok)[i].str_len, &pen_x, &pen_y);
          } else if (npdf_ctok_elements(&tok)[i].kind == NPDF_CTOK_NUMBER) {
            const int down = r->semantic && r->semantic->vertical;
            double adjust = -npdf_ctok_elements(&tok)[i].number / 1000.0 * r->gs.font_size *
                            (down ? 1 : r->gs.text_hscale);
            pen_x += r->text_matrix[down ? 2 : 0] * adjust;
            pen_y += r->text_matrix[down ? 3 : 1] * adjust;
          }
        }
      } else {
        p = save;
        dash_count = 0; /* perhaps the pattern of a d operator */
        for (size_t i = 0; i < tok.elem_count && i < NPDF_DASH_MAX + 1; ++i)
          dash[dash_count++] = npdf_ctok_elements(&tok)[i].number;
      }
      arg_count = 0;
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_OPERATOR) {
      size_t ol = tok.op_len;
      const char *__bidi_indexable op = tok.op
          ? npdf_chars_view(__null_terminated_to_indexable(tok.op), ol)
          : npdf_chars_view("", 0);

      if ((r->in_type3 == 2 || r->fixed_color) && npdf_op_sets_color(&tok)) {
        npdf_content_token_destroy(&tok);
        arg_count = 0;
        continue;
      }
      if (ol == 2 && npdf_tok_op_eq(&tok, "BI", 2)) {
        npdf_value image;
        if (npdf_content_inline_image(&p, &image) && !r->hidden_from)
          npdf_render_draw_image(r, &image, resources);
        npdf_value_destroy(&image);
      } else if (ol == 2 && r->in_type3 && npdf_tok_op_eq(&tok, "d1", 2)) {
        r->in_type3 = 2; /* a shape only: all of it in the text's color */
        r->gs.stroke_r = r->gs.fill_r;
        r->gs.stroke_g = r->gs.fill_g;
        r->gs.stroke_b = r->gs.fill_b;
        r->gs.stroke_opacity = r->gs.fill_opacity;
        if (r->gs.fill_pattern.valid) npdf_render_sheet_begin(r);
        r->gs.stroke_pattern.valid = 0;
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "Do", 2)) {
        if (pending_xobj[0]) {
          npdf_render_draw_xobject(r, pending_xobj, resources, depth + 1);
        }
      } else if (ol == 3 && (npdf_tok_op_eq(&tok, "BDC", 3) ||
                             npdf_tok_op_eq(&tok, "BMC", 3))) {
        r->marked_depth++;
        if (!r->hidden_from && npdf_tok_op_eq(&tok, "BDC", 3) &&
            strcmp(tag, "OC") == 0 &&
            !npdf_layers_named_visible(r->doc, resources, pending_xobj))
          r->hidden_from = r->marked_depth;
      } else if (ol == 3 && npdf_tok_op_eq(&tok, "EMC", 3)) {
        if (r->hidden_from == r->marked_depth) r->hidden_from = 0;
        if (r->marked_depth > 0) r->marked_depth--;
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "BT", 2)) {
        in_text = 1;
        pen_x = 0;
        pen_y = 0;
        tlm_x = 0;
        tlm_y = 0;
        npdf_matrix_identity(r->text_matrix);
        npdf_path_clear(&r->text_clip);
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "ET", 2)) {
        in_text = 0;
        npdf_render_clip_text(r);
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "Tf", 2)) {
        if (arg_count >= 1) {
          r->gs.font_size = args[arg_count - 1];
          npdf_memcpy_bytes(r->gs.text_font_name, pending_xobj,
                 sizeof(r->gs.text_font_name));
          r->gs.text_resources = resources;
          npdf_render_resolve_font(r, resources, pending_xobj);
        }
      } else if ((ol == 2 && npdf_tok_op_eq(&tok, "Td", 2)) ||
                 (ol == 2 && npdf_tok_op_eq(&tok, "TD", 2))) {
        if (arg_count >= 2) {
          if (npdf_tok_op_eq(&tok, "TD", 2)) {
            r->gs.text_leading = -args[arg_count - 1];
          }
          pen_x = tlm_x + r->text_matrix[0] * args[arg_count - 2] +
                  r->text_matrix[2] * args[arg_count - 1];
          pen_y = tlm_y + r->text_matrix[1] * args[arg_count - 2] +
                  r->text_matrix[3] * args[arg_count - 1];
          tlm_x = pen_x;
          tlm_y = pen_y;
        }
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "Tm", 2)) {
        if (arg_count >= 6) {
          npdf_memcpy_bytes(r->text_matrix, args, 6 * sizeof(double));
          pen_x = args[arg_count - 2];
          pen_y = args[arg_count - 1];
          tlm_x = pen_x;
          tlm_y = pen_y;
        }
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "Tc", 2)) {
        r->gs.text_spacing = args[0];
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "Tw", 2)) {
        r->gs.text_word = args[0];
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "Tz", 2)) {
        r->gs.text_hscale = args[0] / 100;
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "TL", 2)) {
        r->gs.text_leading = args[0];
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "Ts", 2)) {
        r->gs.text_rise = args[0];
      } else if (ol == 2 && arg_count && npdf_tok_op_eq(&tok, "Tr", 2)) {
        r->gs.text_render = args[0] >= 0 && args[0] <= 7 ? (int)args[0] : 0;
      } else if (ol == 2 && npdf_tok_op_eq(&tok, "T*", 2)) {
        tlm_x -= r->text_matrix[2] * r->gs.text_leading;
        tlm_y -= r->text_matrix[3] * r->gs.text_leading;
        pen_x = tlm_x;
        pen_y = tlm_y;
      } else if (ol == 1 && op[0] == '\'') {
        if (in_text) {
          pen_x = tlm_x;
          pen_y = tlm_y - r->gs.font_size;
          tlm_y = pen_y;
        }
      } else if (ol == 1 && op[0] == '"') {
        if (in_text) {
          pen_x = tlm_x;
          pen_y = tlm_y - r->gs.font_size;
          tlm_y = pen_y;
        }
      } else if (ol == 1) {
        switch (op[0]) {
          case 'q':
            if (r->depth < MAX_GSTATE) {
              r->stack[r->depth] = r->gs;
              r->clip_stack[r->depth] = npdf_clip_retain(r->clip_mask);
              r->soft_stack[r->depth] = npdf_clip_retain(r->soft_mask);
              r->depth++;
            }
            break;
          case 'Q':
            if (r->depth > 0) {
              r->depth--;
              r->gs = r->stack[r->depth];
              if (r->gs.text_resources)
                npdf_render_resolve_font(r, r->gs.text_resources,
                                         r->gs.text_font_name);
              npdf_clip_mask* snap = r->clip_stack[r->depth];
              npdf_clip_release(r->clip_mask);
              r->clip_mask = snap;
              r->clip_stack[r->depth] = NULL;
              npdf_clip_release(r->soft_mask);
              r->soft_mask = r->soft_stack[r->depth];
              r->soft_stack[r->depth] = NULL;
            }
            break;
          case 'm':
            if (arg_count >= 2) {
              double dx, dy;
              double tx = r->gs.a * args[0] + r->gs.c * args[1] + r->gs.e;
              double ty = r->gs.b * args[0] + r->gs.d * args[1] + r->gs.f;
              npdf_view_map(&r->view, tx, ty, &dx, &dy);
              npdf_path_new_subpath(&r->path);
              npdf_subpath_add(&npdf_path_items(&r->path)[r->path.count - 1], dx, dy);
              r->path.cur.x = dx;
              r->path.cur.y = dy;
              r->path.has_cur = 1;
            }
            break;
          case 'l':
            if (arg_count >= 2) {
              double tx = r->gs.a * args[0] + r->gs.c * args[1] + r->gs.e;
              double ty = r->gs.b * args[0] + r->gs.d * args[1] + r->gs.f;
              double dx, dy;
              npdf_view_map(&r->view, tx, ty, &dx, &dy);
              if (r->path.count > 0) {
                npdf_subpath_add(&npdf_path_items(&r->path)[r->path.count - 1], dx, dy);
                r->path.cur.x = dx;
                r->path.cur.y = dy;
              }
            }
            break;
          case 'h':
            if (r->path.count > 0) {
              npdf_path_items(&r->path)[r->path.count - 1].closed = 1;
            }
            break;
          case 'c':
            if (arg_count >= 6) {
              npdf_path_curve(r, 0, args[0], args[1], args[2], args[3],
                              args[4], args[5]);
            }
            break;
          case 'v':
            if (arg_count >= 4 && r->path.has_cur) {
              npdf_path_curve(r, 1, 0, 0, args[0], args[1], args[2], args[3]);
            }
            break;
          case 'y':
            if (arg_count >= 4 && r->path.has_cur) {
              npdf_path_curve(r, 0, args[0], args[1], args[2], args[3],
                              args[2], args[3]);
            }
            break;
          case 'f':
          case 'F':
            npdf_render_fill(r, 0);
            npdf_render_end_path(r);
            break;
          case 'n':
            npdf_render_end_path(r);
            break;
          case 'S':
            if (r->path.count > 0) {
              npdf_render_stroke(r);
              npdf_render_end_path(r);
            }
            break;
          case 's':
            if (r->path.count > 0 && r->path.has_cur) {
              npdf_path_items(&r->path)[r->path.count - 1].closed = 1;
              npdf_render_stroke(r);
              npdf_render_end_path(r);
            }
            break;
          case 'B':
            npdf_fill_and_stroke(r, 0);
            break;
          case 'b':
            if (r->path.count > 0 && r->path.has_cur) {
              npdf_path_items(&r->path)[r->path.count - 1].closed = 1;
            }
            npdf_fill_and_stroke(r, 0);
            break;
          case 'W':
            r->pending_clip = 1;
            break;
          case 'g':
            if (arg_count >= 1 && r->cs_gray) {
              r->gs.fill_cs = r->cs_gray;
              double comps[1] = {args[0]};
              npdf_apply_color(r, 1, r->gs.fill_cs, comps, 1);
            }
            break;
          case 'G':
            if (arg_count >= 1 && r->cs_gray) {
              r->gs.stroke_cs = r->cs_gray;
              double comps[1] = {args[0]};
              npdf_apply_color(r, 0, r->gs.stroke_cs, comps, 1);
            }
            break;
          case 'k':
            if (arg_count >= 4 && r->cs_cmyk) {
              r->gs.fill_cs = r->cs_cmyk;
              double comps[4] = {args[0], args[1], args[2], args[3]};
              npdf_apply_color(r, 1, r->gs.fill_cs, comps, 4);
            }
            break;
          case 'K':
            if (arg_count >= 4 && r->cs_cmyk) {
              r->gs.stroke_cs = r->cs_cmyk;
              double comps[4] = {args[0], args[1], args[2], args[3]};
              npdf_apply_color(r, 0, r->gs.stroke_cs, comps, 4);
            }
            break;
          case 'w':
            if (arg_count >= 1) r->gs.pen.width = args[0];
            break;
          case 'J':
            if (arg_count >= 1) r->gs.pen.cap = npdf_line_style(args[0]);
            break;
          case 'j':
            if (arg_count >= 1) r->gs.pen.join = npdf_line_style(args[0]);
            break;
          case 'M':
            if (arg_count >= 1) r->gs.pen.miter_limit = args[0];
            break;
          case 'd':
            npdf_pen_set_dash(&r->gs.pen, dash, dash_count,
                              arg_count >= 1 ? args[0] : 0);
            break;
          default:
            break;
        }
      } else if (ol == 2 || ol == 3) {
        /* Two-letter operators plus scn/SCN (handled with sc/SC below; every
         * branch compares the full operator, so other lengths cannot match). */
        if (npdf_tok_op_eq(&tok, "cm", 2) && arg_count >= 6) {
          double a = args[0], b = args[1], c = args[2], d = args[3];
          double e = args[4], f = args[5];
          double na = a * r->gs.a + b * r->gs.c;
          double nb = a * r->gs.b + b * r->gs.d;
          double nc = c * r->gs.a + d * r->gs.c;
          double nd = c * r->gs.b + d * r->gs.d;
          double ne = e * r->gs.a + f * r->gs.c + r->gs.e;
          double nf = e * r->gs.b + f * r->gs.d + r->gs.f;
          r->gs.a = na;
          r->gs.b = nb;
          r->gs.c = nc;
          r->gs.d = nd;
          r->gs.e = ne;
          r->gs.f = nf;
        } else if (npdf_tok_op_eq(&tok, "W*", 2)) {
          r->pending_clip = 2;
        } else if (npdf_tok_op_eq(&tok, "f*", 2)) {
          npdf_render_fill(r, 1);
          npdf_render_end_path(r);
        } else if (npdf_tok_op_eq(&tok, "sh", 2)) {
          if (pending_xobj[0])
            npdf_render_draw_shading(r, pending_xobj, resources, 0);
        } else if (npdf_tok_op_eq(&tok, "B*", 2)) {
          npdf_fill_and_stroke(r, 1);
        } else if (npdf_tok_op_eq(&tok, "b*", 2)) {
          if (r->path.count > 0 && r->path.has_cur) {
            npdf_path_items(&r->path)[r->path.count - 1].closed = 1;
          }
          npdf_fill_and_stroke(r, 1);
        } else if (npdf_tok_op_eq(&tok, "re", 2) && arg_count >= 4) {
          /* rectangle: move + 4 lines + close */
          double tx = r->gs.a * args[0] + r->gs.c * args[1] + r->gs.e;
          double ty = r->gs.b * args[0] + r->gs.d * args[1] + r->gs.f;
          double dx, dy;
          npdf_view_map(&r->view, tx, ty, &dx, &dy);
          npdf_path_new_subpath(&r->path);
          npdf_subpath_add(&npdf_path_items(&r->path)[r->path.count - 1], dx, dy);
          /* corners */
          double corners[4][2] = {{args[0] + args[2], args[1]},
                                  {args[0] + args[2], args[1] + args[3]},
                                  {args[0], args[1] + args[3]},
                                  {args[0], args[1]}};
          for (int i = 0; i < 4; ++i) {
            double cx =
                r->gs.a * corners[i][0] + r->gs.c * corners[i][1] + r->gs.e;
            double cy =
                r->gs.b * corners[i][0] + r->gs.d * corners[i][1] + r->gs.f;
            double cdx, cdy;
            npdf_view_map(&r->view, cx, cy, &cdx, &cdy);
            npdf_subpath_add(&npdf_path_items(&r->path)[r->path.count - 1], cdx, cdy);
          }
          npdf_path_items(&r->path)[r->path.count - 1].closed = 1;
        } else if (npdf_tok_op_eq(&tok, "rg", 2) && arg_count >= 3) {
          if (r->cs_rgb) {
            r->gs.fill_cs = r->cs_rgb;
            double comps[3] = {args[0], args[1], args[2]};
            npdf_apply_color(r, 1, r->gs.fill_cs, comps, 3);
          }
        } else if (npdf_tok_op_eq(&tok, "RG", 2) && arg_count >= 3) {
          if (r->cs_rgb) {
            r->gs.stroke_cs = r->cs_rgb;
            double comps[3] = {args[0], args[1], args[2]};
            npdf_apply_color(r, 0, r->gs.stroke_cs, comps, 3);
          }
        } else if ((npdf_tok_op_eq(&tok, "cs", 2) || npdf_tok_op_eq(&tok, "CS", 2)) &&
                   pending_xobj[0]) {
          /* Set the current fill/stroke color space (name operand).
           * Inline-array color spaces are not supported here (content
           * tokenizer drops names/dicts inside arrays). */
          npdf_value nm;
          npdf_value_init(&nm);
          npdf_value_set_name(&nm, pending_xobj);
          npdf_color_space* cs =
              npdf_cs_register(r, npdf_color_resolve(r->doc, &nm, resources));
          npdf_value_destroy(&nm);
          if (cs) {
            if (op[0] == 'c') /* cs => fill, CS => stroke */
              r->gs.fill_cs = cs;
            else
              r->gs.stroke_cs = cs;
            npdf_pattern_color* pattern =
                op[0] == 'c' ? &r->gs.fill_pattern : &r->gs.stroke_pattern;
            if (pattern->valid && cs->kind != NPDF_CS_PATTERN) {
              const double black[4] = {0, 0, 0, 1};
              npdf_apply_color(r, op[0] == 'c', r->cs_cmyk ? r->cs_cmyk : cs, black, 4);
            }
          }
        } else if (npdf_tok_op_eq(&tok, "sc", 2) || npdf_tok_op_eq(&tok, "SC", 2) ||
                   npdf_tok_op_eq(&tok, "scn", 3) || npdf_tok_op_eq(&tok, "SCN", 3)) {
          /* Set color components in the *current* color space, or a pattern,
           * with components if it has no color of its own. */
          int is_fill = npdf_tok_op_eq(&tok, "sc", 2) ||
                        npdf_tok_op_eq(&tok, "scn", 3);
          const npdf_color_space* cs =
              is_fill ? r->gs.fill_cs : r->gs.stroke_cs;
          const int in_pattern = cs && cs->kind == NPDF_CS_PATTERN;
          if (pending_xobj[0] && (arg_count == 0 || in_pattern)) {
            npdf_render_set_pattern(r, is_fill, pending_xobj, resources, args,
                                    in_pattern ? arg_count : 0);
            pending_xobj[0] = 0;
          } else if (cs && arg_count >= cs->n_comps) {
            npdf_apply_color(r, is_fill, cs, args, (int)cs->n_comps);
          }
        } else if (npdf_tok_op_eq(&tok, "gs", 2) && pending_xobj[0] &&
                   r->resources && r->resources->kind == NPDF_VALUE_DICT) {
          /* graphics state dictionary: /BM /Multiply etc. */
          const npdf_value* ext =
              npdf_value_dict_get_const(r->resources, "ExtGState");
          const npdf_value* gs_dict = NULL;
          if (ext && ext->kind == NPDF_VALUE_DICT) {
            gs_dict = npdf_value_dict_get_const(ext, pending_xobj);
          }
          if (gs_dict) {
            if (gs_dict->kind == NPDF_VALUE_REFERENCE) {
              npdf_resolved_object ro;
              npdf_document_load_object(
                  r->doc, gs_dict->ref.object_number,
                  gs_dict->ref.generation, &ro);
              if (ro.success) npdf_render_ext_gstate(r, &ro.value);
              npdf_resolved_object_destroy(&ro);
            } else if (gs_dict->kind == NPDF_VALUE_DICT) {
              npdf_render_ext_gstate(r, gs_dict);
            }
          }
        }
      }
      arg_count = 0;
    }
    /* Operators and inline dictionaries own their token bytes. */
    npdf_content_token_destroy(&tok);
  }
  free(r->lost_fonts);
  r->lost_fonts = outer_lost;
  r->content = outer;
  r->content_size = outer_size;
  return 1;
}

/* ------------------------------------------------------------------ */
/* annotations                                                         */
/* ------------------------------------------------------------------ */

/* Back to the state a page starts with. */
__unsafe static void npdf_render_restart(npdf_renderer* r, const npdf_gstate* initial) {
  while (r->depth > 0) {
    r->depth--;
    npdf_clip_release(r->clip_stack[r->depth]);
    r->clip_stack[r->depth] = NULL;
    npdf_clip_release(r->soft_stack[r->depth]);
    r->soft_stack[r->depth] = NULL;
  }
  npdf_clip_release(r->clip_mask);
  r->clip_mask = NULL;
  npdf_clip_release(r->soft_mask);
  r->soft_mask = NULL;
  r->marked_depth = 0;
  r->hidden_from = 0;
  npdf_render_sheet_forget(r);
  npdf_path_clear(&r->path);
  npdf_matrix_identity(r->text_matrix);
  r->gs = *initial;
}

__unsafe static double npdf_render_measure_code(
    void* renderer, const npdf_value* resources,
    const char* __null_terminated font, uint8_t code) {
  npdf_renderer* r = (npdf_renderer*)renderer;
  double size = r->gs.font_size, hscale = r->gs.text_hscale;
  int mode = r->gs.text_render;
  double pen_x = 0, pen_y = 0;
  npdf_matrix_identity(r->text_matrix);
  npdf_render_resolve_font(r, resources, font);
  /* Invisible, at a size of 1: the pen moves by the advance in ems. */
  r->gs.text_render = 3;
  r->gs.font_size = 1;
  r->gs.text_hscale = 1;
  npdf_vector* _Unchecked vec = r->vec; /* nor is it text of the page */
  r->vec = NULL;
  npdf_render_show_text(r, &code, 1, &pen_x, &pen_y);
  r->vec = vec;
  r->gs.text_render = mode;
  r->gs.font_size = size;
  r->gs.text_hscale = hscale;
  return pen_x;
}

/* The normal appearance: /AP /N, or its entry for the state /AS. Returns 1 and
 * a reference to the stream if there is one. */
static int npdf_render_find_appearance(npdf_document* doc, const npdf_value* annot,
                                       npdf_value* out, npdf_resolved_object* ro) {
  npdf_value ap, entry, states;
  npdf_value_init(&ap);
  npdf_value_init(&entry);
  npdf_value_init(&states);
  npdf_value_init(out);
  int found = 0;
  const npdf_value* v = npdf_value_dict_get_const(annot, "AP");
  if (v && npdf_resolve_copy(doc, v, &ap) && ap.kind == NPDF_VALUE_DICT) {
    const npdf_value* normal = npdf_value_dict_get_const(&ap, "N");
    if (normal) npdf_value_copy(&entry, normal);
  }
  for (int level = 0; level < 2 && !found; ++level) {
    if (entry.kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object_destroy(ro);
      npdf_document_load_object(doc, entry.ref.object_number,
                                entry.ref.generation, ro);
      if (!ro->success) break;
      if (ro->value.kind == NPDF_VALUE_STREAM) {
        npdf_value_move(out, &entry);
        found = 1;
        break;
      }
    }
    if (level > 0 || !npdf_resolve_copy(doc, &entry, &states) ||
        states.kind != NPDF_VALUE_DICT)
      break;
    const npdf_value* as = npdf_value_dict_get_const(annot, "AS");
    const char* _Nullable __null_terminated state =
        as && as->kind == NPDF_VALUE_NAME ? npdf_value_name(as) : NULL;
    const npdf_value* next =
        npdf_value_dict_get_const(&states, state ? state : "Off");
    npdf_value_destroy(&entry);
    npdf_value_init(&entry);
    if (next)
      npdf_value_copy(&entry, next);
    else
      found = -1; /* this state has no drawing */
  }
  npdf_value_destroy(&states);
  npdf_value_destroy(&entry);
  npdf_value_destroy(&ap);
  return found;
}

/* Draw an appearance stream: its /BBox, turned by its /Matrix, is fitted to the
 * annotation's /Rect. */
static void npdf_render_appearance(npdf_renderer* r, npdf_document* doc, const npdf_value* annot,
                                   npdf_value* stream_ref,
                                   const npdf_value* stream) {
  const npdf_value* dict = npdf_value_stream_dict_const(stream);
  double rect[4], bbox[4], m[6] = {1, 0, 0, 1, 0, 0};
  if (!dict || npdf_annot_numbers(doc, annot, "Rect", rect, 4) != 4 ||
      npdf_annot_numbers(doc, dict, "BBox", bbox, 4) != 4)
    return;
  if (npdf_annot_numbers(doc, dict, "Matrix", m, 6) != 6)
    npdf_matrix_identity(m);
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  for (int i = 0; i < 4; i++) {
    double x, y;
    npdf_matrix_point(m, i & 1 ? bbox[2] : bbox[0], i & 2 ? bbox[3] : bbox[1],
                      &x, &y);
    x0 = fmin(x0, x);
    x1 = fmax(x1, x);
    y0 = fmin(y0, y);
    y1 = fmax(y1, y);
  }
  if (!(x1 > x0) || !(y1 > y0)) return;
  double fit[6] = {fabs(rect[2] - rect[0]) / (x1 - x0), 0, 0,
                   fabs(rect[3] - rect[1]) / (y1 - y0), 0, 0};
  fit[4] = fmin(rect[0], rect[2]) - x0 * fit[0];
  fit[5] = fmin(rect[1], rect[3]) - y0 * fit[3];
  double ctm[6] = {r->gs.a, r->gs.b, r->gs.c, r->gs.d, r->gs.e, r->gs.f};
  npdf_matrix_concat(ctm, fit);
  r->gs.a = ctm[0];
  r->gs.b = ctm[1];
  r->gs.c = ctm[2];
  r->gs.d = ctm[3];
  r->gs.e = ctm[4];
  r->gs.f = ctm[5];
  npdf_value xobjects, resources;
  npdf_value_init(&xobjects);
  npdf_value_init(&resources);
  npdf_value_set_dict(&xobjects);
  npdf_value_set_dict(&resources);
  if (npdf_value_dict_set(&xobjects, "A", stream_ref) &&
      npdf_value_dict_set(&resources, "XObject", &xobjects)) {
    __unsafe {
      r->resources = &resources;
      npdf_render_draw_xobject(r, "A", &resources, 0);
      r->resources = NULL;
    }
  }
  npdf_render_clear_xobject_index(r);
  npdf_render_forget_direct_fonts(r);
  npdf_value_destroy(&xobjects);
  npdf_value_destroy(&resources);
}

/* Draw an annotation from its properties. */
__unsafe static void npdf_render_generated(npdf_renderer* r, npdf_document* doc,
                                           const npdf_value* annot,
                                           const npdf_value* acroform,
                                           const npdf_gstate* initial) {
  npdf_buffer content = {0};
  npdf_value resources;
  int drawn = npdf_annot_appearance(doc, annot, acroform,
                                    npdf_render_measure_code, r, &content,
                                    &resources);
  if (drawn && !content.failed && content.data) {
    npdf_render_restart(r, initial);
    r->resources = &resources;
    npdf_render_process(r, npdf_bytes_view(content.data, content.size),
                        content.size, &resources, 1);
    r->resources = NULL;
  }
  npdf_render_restart(r, initial);
  npdf_render_clear_xobject_index(r);
  npdf_render_forget_direct_fonts(r);
  npdf_value_destroy(&resources);
  free(content.data);
}

static void npdf_render_annotations(npdf_renderer* r, npdf_document* doc,
                                    const npdf_value* page,
                                    const npdf_gstate* initial) {
  const npdf_value* entry = npdf_value_dict_get_const(page, "Annots");
  if (!entry) return;
  npdf_value annots, acroform;
  npdf_value_init(&annots);
  npdf_value_init(&acroform);
  int have_form = 0, redraw = 0;
  size_t count = 0;
  if (npdf_resolve_copy(doc, entry, &annots) &&
      annots.kind == NPDF_VALUE_ARRAY)
    count = npdf_value_array_length(&annots);
  r->resources = NULL; /* the page is done */
  npdf_render_clear_xobject_index(r);
  npdf_render_forget_direct_fonts(r);
  for (size_t i = 0; i < count; i++) {
    const npdf_value* item = npdf_value_array_get_const(&annots, i);
    npdf_value annot;
    npdf_value_init(&annot);
    if (!item || !npdf_resolve_copy(doc, item, &annot) ||
        annot.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&annot);
      continue;
    }
    double flags = npdf_dict_number(&annot, "F", 0);
    uint32_t f = flags >= 0 && flags <= 4294967295.0 ? (uint32_t)flags : 0;
    const npdf_value* sub = npdf_value_dict_get_const(&annot, "Subtype");
    const char* _Nullable __null_terminated type =
        sub && sub->kind == NPDF_VALUE_NAME ? npdf_value_name(sub) : NULL;
    const npdf_value* oc = npdf_value_dict_get_const(&annot, "OC");
    int off = 0;
    off = oc && !npdf_layers_visible(doc, oc);
    /* Hidden and NoView annotations; pop-ups belong to the viewer. */
    if (!type || off || (f & (2u | 32u)) || strcmp(type, "Popup") == 0) {
      npdf_value_destroy(&annot);
      continue;
    }
    int widget = strcmp(type, "Widget") == 0;
    if (npdf_document_hidden_annotations(doc) &
        (widget ? NPDF_ANNOTATIONS_FIELDS : NPDF_ANNOTATIONS_MARKUP)) {
      npdf_value_destroy(&annot);
      continue;
    }
    if (widget && !have_form) {
      have_form = 1;
      npdf_value_destroy(&acroform);
      npdf_annot_acroform(doc, &acroform);
      const npdf_value* need =
          acroform.kind == NPDF_VALUE_DICT
              ? npdf_value_dict_get_const(&acroform, "NeedAppearances")
              : NULL;
      redraw = need && need->kind == NPDF_VALUE_BOOL && need->boolean;
    }
    char field[8] = {0};
    int stale = widget && redraw && npdf_annot_field_type(doc, &annot, field) &&
                (npdf_memcmp_bytes(field, "Tx", 3) == 0 ||
                 npdf_memcmp_bytes(field, "Ch", 3) == 0);
    npdf_render_restart(r, initial);
    npdf_value stream_ref;
    npdf_value_init(&stream_ref);
    npdf_resolved_object stream = {0};
    int found = stale ? 0
                      : npdf_render_find_appearance(doc, &annot, &stream_ref, &stream);
    if (found > 0 && widget && npdf_annot_field_type(doc, &annot, field) &&
        npdf_memcmp_bytes(field, "Btn", 4) == 0 &&
        npdf_document_stream_is_empty(doc, &stream.value, stream_ref.ref.object_number,
                                      stream_ref.ref.generation)) {
      /* A box that is on must not look as if it was off. */
      const npdf_value* as = npdf_value_dict_get_const(&annot, "AS");
      const char* _Nullable __null_terminated state =
          as && as->kind == NPDF_VALUE_NAME ? npdf_value_name(as) : NULL;
      if (state && strcmp(state, "Off") != 0) found = 0;
    }
    if (found > 0) {
      npdf_render_appearance(r, doc, &annot, &stream_ref, &stream.value);
    } else if (found == 0) {
      npdf_render_generated(r, doc, &annot, &acroform, initial);
    }
    npdf_resolved_object_destroy(&stream);
    npdf_value_destroy(&stream_ref);
    npdf_value_destroy(&annot);
  }
  npdf_render_restart(r, initial);
  npdf_value_destroy(&acroform);
  npdf_value_destroy(&annots);
}

int npdf_document_page_view(npdf_document* doc, uint32_t page_index, npdf_page_view* view) {
  npdf_memset_bytes(view, 0, sizeof(*view));
  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, page_index, &page)) {
    npdf_value_destroy(&page);
    return 0;
  }
  /* As in npdf_page_render_core. */
  double box[4] = {0, 0, 595, 842};
  const npdf_value* v = npdf_value_dict_get_const(&page, "CropBox");
  if (!v) v = npdf_value_dict_get_const(&page, "MediaBox");
  if (v && v->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(v) >= 4) {
    double given[4] = {0, 0, 0, 0};
    int ok = 1;
    for (size_t i = 0; i < 4; ++i) {
      const npdf_value* n = npdf_value_array_get_const(v, i);
      if (!n || n->kind != NPDF_VALUE_NUMBER) {
        ok = 0;
        break;
      }
      given[i] = npdf_value_as_real(n);
    }
    for (size_t i = 0; ok && i < 4; ++i) box[i] = given[i];
  }
  double unit = npdf_dict_number(&page, "UserUnit", 1);
  if (!(unit > 0 && unit <= 75000)) unit = 1;
  double angle = fmod(npdf_dict_number(&page, "Rotate", 0), 360);
  npdf_value_destroy(&page);
  if (angle < 0) angle += 360;
  double w = (box[2] - box[0]) * unit, h = (box[3] - box[1]) * unit;
  if (!isfinite(w) || !isfinite(h) || w <= 0 || h <= 0) return 0;
  const double s = 1 / unit;
  view->width = w;
  view->height = h;
  if (angle == 90 || angle == 270) {
    const double sign = angle == 90 ? s : -s;
    view->width = h;
    view->height = w;
    view->to_page[1] = view->to_page[2] = sign;
    view->to_page[4] = angle == 90 ? box[0] : box[2];
    view->to_page[5] = angle == 90 ? box[1] : box[3];
  } else {
    const double sign = angle == 180 ? -s : s;
    view->to_page[0] = sign;
    view->to_page[3] = -sign;
    view->to_page[4] = angle == 180 ? box[2] : box[0];
    view->to_page[5] = angle == 180 ? box[1] : box[3];
  }
  view->rotation = angle == 90 ? 90 : angle == 180 ? 180 : angle == 270 ? 270 : 0;
  return 1;
}
