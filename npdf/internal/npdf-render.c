/* SPDX-License-Identifier: Apache-2.0
 * npdf-render — Pure C11 page rasterizer (Phase 4)
 *
 * Interprets page content streams and rasterizes vector paths (moveto/lineto/
 * curves/closepath, fill with nonzero winding, stroke, colors, cm transforms,
 * q/Q graphics-state stack) into an 8-bit RGB framebuffer. Text, images,
 * clipping and blend modes are not yet handled.
 */
#include "npdf-render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-content.h"
#include "npdf-cff.h"
#include "npdf-safemath.h"
#include "stb_truetype.h"

/* Framebuffer dimension caps: bounds the pixel count and (with checked size
 * math) prevents 32-bit size_t wraparound on wasm32. 100 MP RGB = 300 MB. */
#define NPDF_FB_MAX_PIXELS 100000000UL
#define NPDF_FB_MAX_DIM 65536u

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static double clamp01(double v) {
  if (v < 0) return 0;
  if (v > 1) return 1;
  return v;
}

/* ------------------------------------------------------------------ */
/* framebuffer                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
  uint8_t *pixels;
  uint32_t w, h;
} npdf_fb;

static int npdf_fb_alloc(npdf_fb *fb, uint32_t w, uint32_t h) {
  memset(fb, 0, sizeof(*fb));
  size_t pixels;
  size_t bytes;
  if (w == 0 || h == 0 || w > NPDF_FB_MAX_DIM || h > NPDF_FB_MAX_DIM ||
      !npdf_size_mul((size_t)w, (size_t)h, &pixels) ||
      pixels > NPDF_FB_MAX_PIXELS ||
      !npdf_size_mul3((size_t)w, (size_t)h, 3, &bytes)) {
    return 0;
  }
  fb->pixels = (uint8_t *)malloc(bytes);
  if (!fb->pixels) {
    return 0;
  }
  fb->w = w;
  fb->h = h;
  memset(fb->pixels, 255, bytes); /* white background */
  return 1;
}


/* ------------------------------------------------------------------ */
/* graphics state                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
  double a, b, c, d, e, f; /* current transformation matrix */
  double fill_r, fill_g, fill_b;
  double stroke_r, stroke_g, stroke_b;
  double line_width;
  /* blend mode: 0 normal, 1 multiply, 2 screen, 3 overlay, 4 darken,
     5 lighten */
  int blend_mode;
} npdf_gstate;

static void npdf_gstate_default(npdf_gstate *g) {
  memset(g, 0, sizeof(*g));
  g->a = 1;
  g->d = 1;
  g->fill_r = g->fill_g = g->fill_b = 0; /* black fill */
  g->stroke_r = g->stroke_g = g->stroke_b = 0;
  g->line_width = 1.0;
}

/* Composite a source color onto the backdrop using the given blend mode.
 * RGB values are 0..255; returns the result of src blended over dst. */
static uint8_t npdf_blend_channel(uint8_t src, uint8_t dst, int mode) {
  if (mode == 0) return src; /* normal: source over */
  double s = src / 255.0;
  double d = dst / 255.0;
  double r;
  switch (mode) {
    case 1: /* multiply */
      r = s * d;
      break;
    case 2: /* screen */
      r = s + d - s * d;
      break;
    case 3: /* overlay */
      r = d < 0.5 ? 2.0 * s * d : 1.0 - 2.0 * (1.0 - s) * (1.0 - d);
      break;
    case 4: /* darken */
      r = s < d ? s : d;
      break;
    case 5: /* lighten */
      r = s > d ? s : d;
      break;
    default:
      return src;
  }
  if (r < 0) r = 0;
  if (r > 1) r = 1;
  return (uint8_t)(r * 255.0 + 0.5);
}

/* device mapping: user (ux,uy) -> framebuffer (dx,dy), y down. */
typedef struct {
  double x0, y0, x1, y1;
  double scale;
  uint32_t fw, fh;
} npdf_view;

static void npdf_view_map(const npdf_view *v, double ux, double uy, double *dx,
                          double *dy) {
  *dx = (ux - v->x0) * v->scale;
  *dy = (v->y1 - uy) * v->scale;
}

/* ------------------------------------------------------------------ */
/* path                                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
  double x, y;
} npdf_pt;

/* A subpath: polyline of device-space points. */
typedef struct {
  npdf_pt *pts;
  size_t count;
  size_t cap;
  int closed;
} npdf_subpath;

/* A set of subpaths being built. */
typedef struct {
  npdf_subpath *items;
  size_t count;
  size_t cap;
  npdf_pt cur; /* current point (device space) */
  int has_cur;
} npdf_path;

static void npdf_path_init(npdf_path *p) {
  memset(p, 0, sizeof(*p));
}

static void npdf_path_clear(npdf_path *p) {
  for (size_t i = 0; i < p->count; ++i) {
    free(p->items[i].pts);
  }
  free(p->items);
  memset(p, 0, sizeof(*p));
}

static int npdf_path_new_subpath(npdf_path *p) {
  if (p->count >= p->cap) {
    size_t nc = p->cap ? p->cap * 2 : 8;
    npdf_subpath *tmp =
        (npdf_subpath *)realloc(p->items, nc * sizeof(npdf_subpath));
    if (!tmp) return 0;
    p->items = tmp;
    p->cap = nc;
  }
  npdf_subpath *sp = &p->items[p->count++];
  memset(sp, 0, sizeof(*sp));
  return 1;
}

static int npdf_subpath_add(npdf_subpath *sp, double x, double y) {
  if (sp->count >= sp->cap) {
    size_t nc = sp->cap ? sp->cap * 2 : 16;
    npdf_pt *tmp = (npdf_pt *)realloc(sp->pts, nc * sizeof(npdf_pt));
    if (!tmp) return 0;
    sp->pts = tmp;
    sp->cap = nc;
  }
  sp->pts[sp->count].x = x;
  sp->pts[sp->count].y = y;
  sp->count++;
  return 1;
}

/* ------------------------------------------------------------------ */
/* scanline fill (nonzero winding)                                     */
/* ------------------------------------------------------------------ */

typedef struct {
  double x0, y0, x1, y1;
} npdf_edge;

/* Fill a coverage mask (1 byte per pixel) for the path, using the same
 * scanline logic as npdf_fill_path. */
static void npdf_fill_mask(uint8_t *mask, uint32_t mw, uint32_t mh,
                           const npdf_path *path) {
  size_t edge_cap = 64;
  size_t edge_count = 0;
  npdf_edge *edges = (npdf_edge *)malloc(edge_cap * sizeof(npdf_edge));
  if (!edges) return;
  for (size_t si = 0; si < path->count; ++si) {
    const npdf_subpath *sp = &path->items[si];
    if (sp->count < 2) continue;
    for (size_t i = 0; i + 1 < sp->count; ++i) {
      if (edge_count >= edge_cap) {
        edge_cap *= 2;
        npdf_edge *tmp = (npdf_edge *)realloc(edges, edge_cap * sizeof(npdf_edge));
        if (!tmp) { free(edges); return; }
        edges = tmp;
      }
      edges[edge_count].x0 = sp->pts[i].x;
      edges[edge_count].y0 = sp->pts[i].y;
      edges[edge_count].x1 = sp->pts[i + 1].x;
      edges[edge_count].y1 = sp->pts[i + 1].y;
      edge_count++;
    }
    if (sp->count > 2 && sp->closed) {
      if (edge_count >= edge_cap) {
        edge_cap *= 2;
        npdf_edge *tmp = (npdf_edge *)realloc(edges, edge_cap * sizeof(npdf_edge));
        if (!tmp) { free(edges); return; }
        edges = tmp;
      }
      edges[edge_count].x0 = sp->pts[sp->count - 1].x;
      edges[edge_count].y0 = sp->pts[sp->count - 1].y;
      edges[edge_count].x1 = sp->pts[0].x;
      edges[edge_count].y1 = sp->pts[0].y;
      edge_count++;
    }
  }
  if (edge_count == 0) { free(edges); return; }
  double *xs = (double *)malloc((edge_count + 1) * sizeof(double));
  if (!xs) { free(edges); return; }
  for (uint32_t y = 0; y < mh; ++y) {
    double ys = (double)y + 0.5;
    size_t n = 0;
    for (size_t i = 0; i < edge_count; ++i) {
      double e0 = edges[i].y0 < edges[i].y1 ? edges[i].y0 : edges[i].y1;
      double e1 = edges[i].y0 > edges[i].y1 ? edges[i].y0 : edges[i].y1;
      if (ys >= e0 && ys < e1) {
        double t = (ys - edges[i].y0) / (edges[i].y1 - edges[i].y0);
        xs[n++] = edges[i].x0 + t * (edges[i].x1 - edges[i].x0);
      }
    }
    if (n == 0) continue;
    for (size_t i = 1; i < n; ++i) {
      double k = xs[i];
      size_t j = i;
      while (j > 0 && xs[j - 1] > k) { xs[j] = xs[j - 1]; j--; }
      xs[j] = k;
    }
    for (size_t i = 0; i + 1 < n; i += 2) {
      int x0 = (int)ceil(xs[i]);
      int x1 = (int)floor(xs[i + 1]);
      if (x0 < 0) x0 = 0;
      if (x1 >= (int)mw) x1 = mw - 1;
      for (int x = x0; x <= x1; ++x) {
        mask[(size_t)y * mw + x] = 1;
      }
    }
  }
  free(xs);
  free(edges);
}

static int npdf_fill_path(npdf_fb *fb, const uint8_t *clip,
                          const npdf_path *path, uint8_t fr, uint8_t fg,
                          uint8_t fb_, int mode) {
  /* collect edges (device space, y down) */
  size_t edge_cap = 64;
  size_t edge_count = 0;
  npdf_edge *edges = (npdf_edge *)malloc(edge_cap * sizeof(npdf_edge));
  if (!edges) return 0;

  for (size_t si = 0; si < path->count; ++si) {
    const npdf_subpath *sp = &path->items[si];
    if (sp->count < 2) continue;
    for (size_t i = 0; i + 1 < sp->count; ++i) {
      if (edge_count >= edge_cap) {
        edge_cap *= 2;
        npdf_edge *tmp = (npdf_edge *)realloc(edges, edge_cap * sizeof(npdf_edge));
        if (!tmp) { free(edges); return 0; }
        edges = tmp;
      }
      edges[edge_count].x0 = sp->pts[i].x;
      edges[edge_count].y0 = sp->pts[i].y;
      edges[edge_count].x1 = sp->pts[i + 1].x;
      edges[edge_count].y1 = sp->pts[i + 1].y;
      edge_count++;
    }
    if (sp->count > 2 && sp->closed) {
      if (edge_count >= edge_cap) {
        edge_cap *= 2;
        npdf_edge *tmp = (npdf_edge *)realloc(edges, edge_cap * sizeof(npdf_edge));
        if (!tmp) { free(edges); return 0; }
        edges = tmp;
      }
      edges[edge_count].x0 = sp->pts[sp->count - 1].x;
      edges[edge_count].y0 = sp->pts[sp->count - 1].y;
      edges[edge_count].x1 = sp->pts[0].x;
      edges[edge_count].y1 = sp->pts[0].y;
      edge_count++;
    }
  }

  if (edge_count == 0) {
    free(edges);
    return 1;
  }

  /* per-scanline */
  double *xs = (double *)malloc((edge_count + 1) * sizeof(double));
  if (!xs) { free(edges); return 0; }

  for (int y = 0; y < (int)fb->h; ++y) {
    double ys = (double)y + 0.5;
    size_t n = 0;
    for (size_t i = 0; i < edge_count; ++i) {
      double e0 = edges[i].y0 < edges[i].y1 ? edges[i].y0 : edges[i].y1;
      double e1 = edges[i].y0 > edges[i].y1 ? edges[i].y0 : edges[i].y1;
      if (ys >= e0 && ys < e1) {
        double t = (ys - edges[i].y0) / (edges[i].y1 - edges[i].y0);
        xs[n++] = edges[i].x0 + t * (edges[i].x1 - edges[i].x0);
      }
    }
    if (n == 0) continue;
    /* insertion sort by x */
    for (size_t i = 1; i < n; ++i) {
      double k = xs[i];
      size_t j = i;
      while (j > 0 && xs[j - 1] > k) {
        xs[j] = xs[j - 1];
        j--;
      }
      xs[j] = k;
    }
    /* fill spans between pairs (nonzero winding ~ even-odd for simple paths) */
    for (size_t i = 0; i + 1 < n; i += 2) {
      int x0 = (int)ceil(xs[i]);
      int x1 = (int)floor(xs[i + 1]);
      for (int x = x0; x <= x1; ++x) {
        if (x >= 0 && x < (int)fb->w) {
          size_t mi = (size_t)y * fb->w + (size_t)x;
          if (clip && !clip[mi]) continue;
          size_t off = mi * 3;
          fb->pixels[off] = npdf_blend_channel(fr, fb->pixels[off], mode);
          fb->pixels[off + 1] =
              npdf_blend_channel(fg, fb->pixels[off + 1], mode);
          fb->pixels[off + 2] =
              npdf_blend_channel(fb_, fb->pixels[off + 2], mode);
        }
      }
    }
  }

  free(xs);
  free(edges);
  return 1;
}

/* ------------------------------------------------------------------ */
/* stroke (thick line segments)                                        */
/* ------------------------------------------------------------------ */

static void npdf_stroke_path(npdf_fb *fb, const uint8_t *clip,
                             const npdf_path *path, double width, uint8_t r,
                             uint8_t g, uint8_t b, int mode) {
  if (width < 0.5) width = 0.5;
  double hw = width / 2.0;
  for (size_t si = 0; si < path->count; ++si) {
    const npdf_subpath *sp = &path->items[si];
    size_t n = sp->count;
    for (size_t i = 0; i + 1 < n; ++i) {
      double x0 = sp->pts[i].x, y0 = sp->pts[i].y;
      double x1 = sp->pts[i + 1].x, y1 = sp->pts[i + 1].y;
      double dx = x1 - x0, dy = y1 - y0;
      double len = sqrt(dx * dx + dy * dy);
      if (len < 1e-6) continue;
      double nx = -dy / len, ny = dx / len;
      /* draw a filled quad (the line as a rectangle) */
      int xa = (int)floor(x0 + nx * hw);
      int ya = (int)floor(y0 + ny * hw);
      int xb = (int)floor(x0 - nx * hw);
      int yb = (int)floor(y0 - ny * hw);
      int xc = (int)floor(x1 + nx * hw);
      int yc = (int)floor(y1 + ny * hw);
      int xd = (int)floor(x1 - nx * hw);
      int yd = (int)floor(y1 - ny * hw);
      /* bounding box */
      int minx = xa < xb ? xa : xb;
      int maxx = xa > xb ? xa : xb;
      int miny = ya < yb ? ya : yb;
      int maxy = ya > yb ? ya : yb;
      if (minx > xc) minx = xc;
      if (minx > xd) minx = xd;
      if (maxx < xc) maxx = xc;
      if (maxx < xd) maxx = xd;
      if (miny > yc) miny = yc;
      if (miny > yd) miny = yd;
      if (maxy < yc) maxy = yc;
      if (maxy < yd) maxy = yd;
      if (minx < 0) minx = 0;
      if (miny < 0) miny = 0;
      if (maxx >= (int)fb->w) maxx = fb->w - 1;
      if (maxy >= (int)fb->h) maxy = fb->h - 1;
      /* point-in-quad test for each pixel in the bbox */
      for (int py = miny; py <= maxy; ++py) {
        for (int px = minx; px <= maxx; ++px) {
          double px_ = (double)px, py_ = (double)py;
          /* distance from point to line segment */
          double t = ((px_ - x0) * dx + (py_ - y0) * dy) / (len * len);
          if (t < 0) t = 0;
          if (t > 1) t = 1;
          double cx = x0 + t * dx, cy = y0 + t * dy;
          double ddx = px_ - cx, ddy = py_ - cy;
          if (ddx * ddx + ddy * ddy <= hw * hw) {
            size_t mi = (size_t)py * fb->w + (size_t)px;
            if (clip && !clip[mi]) continue;
            size_t off = mi * 3;
            fb->pixels[off] = npdf_blend_channel(r, fb->pixels[off], mode);
            fb->pixels[off + 1] =
                npdf_blend_channel(g, fb->pixels[off + 1], mode);
            fb->pixels[off + 2] =
                npdf_blend_channel(b, fb->pixels[off + 2], mode);
          }
        }
      }
    }
  }
}

/* ------------------------------------------------------------------ */
/* content interpretation                                              */
/* ------------------------------------------------------------------ */

#define MAX_GSTATE 64

typedef struct {
  npdf_fb fb;
  npdf_view view;
  npdf_gstate gs;
  npdf_gstate stack[MAX_GSTATE];
  int depth;
  npdf_path path;
  double fill_r, fill_g, fill_b;
  double stroke_r, stroke_g, stroke_b;
  const npdf_value *resources;
  npdf_document *doc;
  /* text font state */
  stbtt_fontinfo font_info;
  const uint8_t *font_data; /* owned */
  size_t font_data_size;
  int font_valid;
  double font_size;
  char font_name[64];
  /* clipping: 1 byte per pixel (1 = visible) */
  uint8_t *clip_mask;
} npdf_renderer;

static int npdf_render_process(npdf_renderer *r, const uint8_t *content,
                               size_t content_size,
                               const npdf_value *resources, int depth);
static void npdf_render_text_clear_font(npdf_renderer *r);

static void npdf_path_to_gstate_colors(npdf_renderer *r) {
  r->fill_r = clamp01(r->gs.fill_r);
  r->fill_g = clamp01(r->gs.fill_g);
  r->fill_b = clamp01(r->gs.fill_b);
  r->stroke_r = clamp01(r->gs.stroke_r);
  r->stroke_g = clamp01(r->gs.stroke_g);
  r->stroke_b = clamp01(r->gs.stroke_b);
}

int npdf_page_render(npdf_document *doc, const npdf_value *page_dict,
                     double scale, uint8_t **out, uint32_t *out_width,
                     uint32_t *out_height, size_t *out_size) {
  *out = NULL;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  if (scale <= 0) scale = 1.0;

  /* MediaBox */
  double mb[4] = {0, 0, 595, 842};
  const npdf_value *media = npdf_value_dict_get_const(page_dict, "MediaBox");
  if (media && media->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(media) >= 4) {
    int ok = 1;
    for (int i = 0; i < 4; ++i) {
      const npdf_value *v = npdf_value_array_get((npdf_value *)media, i);
      if (!v || v->kind != NPDF_VALUE_NUMBER) { ok = 0; break; }
      mb[i] = npdf_value_as_real(v);
    }
    if (!ok) {
      mb[0] = 0; mb[1] = 0; mb[2] = 595; mb[3] = 842;
    }
  }

  npdf_renderer r;
  memset(&r, 0, sizeof(r));
  npdf_gstate_default(&r.gs);
  npdf_path_init(&r.path);
  r.doc = doc;
  /* page resources (resolve a reference if needed) */
  npdf_value res_owned;
  int res_owned_used = 0;
  npdf_value_init(&res_owned);
  {
    const npdf_value *res = npdf_value_dict_get_const(page_dict, "Resources");
    if (res && res->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro = npdf_document_load_object(
          doc, res->as.ref.object_number, res->as.ref.generation);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_value_move(&res_owned, &ro.value);
        r.resources = &res_owned;
        res_owned_used = 1;
      }
      npdf_resolved_object_destroy(&ro);
    } else if (res && res->kind == NPDF_VALUE_DICT) {
      r.resources = res;
    }
  }

  r.view.x0 = mb[0];
  r.view.y0 = mb[1];
  r.view.x1 = mb[2];
  r.view.y1 = mb[3];
  r.view.scale = scale;
  /* Clamp the pixel dimensions; NaN / huge / negative media boxes must not
   * produce out-of-range float->uint32 conversions or wrapped sizes. */
  if (!npdf_double_to_uint32(ceil((mb[2] - mb[0]) * scale), &r.view.fw) ||
      !npdf_double_to_uint32(ceil((mb[3] - mb[1]) * scale), &r.view.fh) ||
      r.view.fw == 0 || r.view.fh == 0 ||
      r.view.fw > NPDF_FB_MAX_DIM || r.view.fh > NPDF_FB_MAX_DIM) {
    npdf_path_clear(&r.path);
    return 0;
  }

  if (!npdf_fb_alloc(&r.fb, r.view.fw, r.view.fh)) {
    npdf_path_clear(&r.path);
    return 0;
  }
  size_t clip_bytes;
  if (!npdf_size_mul((size_t)r.fb.w, (size_t)r.fb.h, &clip_bytes)) {
    free(r.fb.pixels);
    npdf_path_clear(&r.path);
    return 0;
  }
  r.clip_mask = (uint8_t *)malloc(clip_bytes);
  if (!r.clip_mask) {
    free(r.fb.pixels);
    npdf_path_clear(&r.path);
    return 0;
  }
  memset(r.clip_mask, 1, clip_bytes);

  const npdf_value *contents = npdf_value_dict_get_const(page_dict, "Contents");
  if (contents) {
    if (contents->kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream dec = npdf_document_decode_stream(doc, contents, 0, 0);
      if (dec.success && dec.size > 0) {
        npdf_render_process(&r, dec.data, dec.size, r.resources, 0);
      }
      npdf_decoded_stream_destroy(&dec);
    } else if (contents->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object co = npdf_document_load_object(
          doc, contents->as.ref.object_number, contents->as.ref.generation);
      if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
        npdf_decoded_stream dec = npdf_document_decode_stream(
            doc, &co.value, contents->as.ref.object_number,
            contents->as.ref.generation);
        if (dec.success && dec.size > 0) {
          npdf_render_process(&r, dec.data, dec.size, r.resources, 0);
        }
        npdf_decoded_stream_destroy(&dec);
      }
      npdf_resolved_object_destroy(&co);
    } else if (contents->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(contents);
      for (size_t i = 0; i < n; ++i) {
        const npdf_value *item = npdf_value_array_get((npdf_value *)contents, i);
        if (!item || item->kind != NPDF_VALUE_REFERENCE) continue;
        npdf_resolved_object co = npdf_document_load_object(
            doc, item->as.ref.object_number, item->as.ref.generation);
        if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
          npdf_decoded_stream dec = npdf_document_decode_stream(
              doc, &co.value, item->as.ref.object_number,
              item->as.ref.generation);
          if (dec.success && dec.size > 0) {
            npdf_render_process(&r, dec.data, dec.size, r.resources, 0);
          }
          npdf_decoded_stream_destroy(&dec);
        }
        npdf_resolved_object_destroy(&co);
      }
    }
  }

  *out = r.fb.pixels;
  *out_width = r.fb.w;
  *out_height = r.fb.h;
  size_t out_bytes;
  if (!npdf_size_mul3((size_t)r.fb.w, (size_t)r.fb.h, 3, &out_bytes)) {
    out_bytes = 0;
  }
  *out_size = out_bytes;
  npdf_path_clear(&r.path);
  npdf_render_text_clear_font(&r);
  free(r.clip_mask);
  if (res_owned_used) npdf_value_destroy(&res_owned);
  return 1;
}

/* interpret one content stream */
/* Draw an image XObject into the framebuffer at the CTM-mapped unit square. */
static void npdf_render_draw_image(npdf_renderer *r, const npdf_value *xo) {
  const npdf_value *dict = npdf_value_stream_dict((npdf_value *)xo);
  const npdf_value *w_v = npdf_value_dict_get_const(dict, "Width");
  const npdf_value *h_v = npdf_value_dict_get_const(dict, "Height");
  const npdf_value *bpc_v = npdf_value_dict_get_const(dict, "BitsPerComponent");
  if (!w_v || !h_v || w_v->kind != NPDF_VALUE_NUMBER ||
      h_v->kind != NPDF_VALUE_NUMBER) {
    return;
  }
  int64_t iw64, ih64;
  if (!npdf_double_to_int64(npdf_value_as_real(w_v), &iw64) ||
      !npdf_double_to_int64(npdf_value_as_real(h_v), &ih64) ||
      iw64 <= 0 || ih64 <= 0 || iw64 > (int64_t)UINT32_MAX ||
      ih64 > (int64_t)UINT32_MAX) {
    return;
  }
  uint32_t iw = (uint32_t)iw64;
  uint32_t ih = (uint32_t)ih64;
  int64_t bpc = bpc_v && bpc_v->kind == NPDF_VALUE_NUMBER
                    ? npdf_value_as_integer(bpc_v)
                    : 8;
  if (iw == 0 || ih == 0 || (int64_t)iw * ih > 50000000) return;
  const npdf_value *cs = npdf_value_dict_get_const(dict, "ColorSpace");
  const char *csn = NULL;
  if (cs && cs->kind == NPDF_VALUE_NAME) csn = npdf_value_name(cs);
  int channels = 3;
  if (csn && (strcmp(csn, "DeviceGray") == 0 || strcmp(csn, "G") == 0)) {
    channels = 1;
  } else if (csn && (strcmp(csn, "DeviceCMYK") == 0 || strcmp(csn, "CMYK") == 0)) {
    channels = 4;
  }
  if (bpc != 8) return; /* only 8-bit images for now */
  size_t need = 0;
  if (!npdf_size_mul3((size_t)iw, (size_t)ih, (size_t)channels, &need)) {
    return;
  }
  npdf_decoded_stream dec = npdf_document_decode_stream(r->doc, xo, 0, 0);
  if (!dec.success || dec.size < need) {
    npdf_decoded_stream_destroy(&dec);
    return;
  }
  const uint8_t *px = dec.data;
  for (uint32_t iy = 0; iy < ih; ++iy) {
    for (uint32_t ix = 0; ix < iw; ++ix) {
      /* user-space position of this pixel: unit square, rows top-down */
      double ux = (double)ix / iw;
      double uy = 1.0 - (double)iy / ih;
      double tx = r->gs.a * ux + r->gs.c * uy + r->gs.e;
      double ty = r->gs.b * ux + r->gs.d * uy + r->gs.f;
      double dx, dy;
      npdf_view_map(&r->view, tx, ty, &dx, &dy);
      int px_ = (int)dx;
      int py_ = (int)dy;
      if (px_ < 0 || py_ < 0 || px_ >= (int)r->fb.w || py_ >= (int)r->fb.h) {
        continue;
      }
      size_t src = ((size_t)iy * iw + ix) * channels;
      uint8_t rv, gv, bv;
      if (channels == 1) {
        rv = gv = bv = px[src];
      } else if (channels == 4) {
        double k = px[src + 3] / 255.0;
        rv = (uint8_t)(255.0 * (1.0 - px[src] / 255.0) * (1.0 - k) + 0.5);
        gv = (uint8_t)(255.0 * (1.0 - px[src + 1] / 255.0) * (1.0 - k) + 0.5);
        bv = (uint8_t)(255.0 * (1.0 - px[src + 2] / 255.0) * (1.0 - k) + 0.5);
      } else {
        rv = px[src];
        gv = px[src + 1];
        bv = px[src + 2];
      }
      size_t dst = ((size_t)py_ * r->fb.w + (size_t)px_) * 3;
      if (r->clip_mask && !r->clip_mask[((size_t)py_ * r->fb.w + (size_t)px_)]) {
        continue;
      }
      if (r->gs.blend_mode != 0) {
        rv = npdf_blend_channel(rv, r->fb.pixels[dst], r->gs.blend_mode);
        gv = npdf_blend_channel(gv, r->fb.pixels[dst + 1], r->gs.blend_mode);
        bv = npdf_blend_channel(bv, r->fb.pixels[dst + 2], r->gs.blend_mode);
      }
      r->fb.pixels[dst] = rv;
      r->fb.pixels[dst + 1] = gv;
      r->fb.pixels[dst + 2] = bv;
    }
  }
  npdf_decoded_stream_destroy(&dec);
}

static void npdf_render_draw_xobject(npdf_renderer *r, const char *name,
                                     const npdf_value *resources, int depth) {
  if (depth > 8 || !name || !name[0] || !resources ||
      resources->kind != NPDF_VALUE_DICT) {
    return;
  }
  const npdf_value *xo = npdf_value_dict_get_const(resources, "XObject");
  if (!xo) return;
  npdf_value xo_dict;
  npdf_value_init(&xo_dict);
  if (xo->kind == NPDF_VALUE_DICT) {
    npdf_value_copy(&xo_dict, xo);
  } else if (xo->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        r->doc, xo->as.ref.object_number, xo->as.ref.generation);
    if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
      npdf_value_move(&xo_dict, &ro.value);
    }
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_destroy(&xo_dict);
    return;
  }
  const npdf_value *entry = npdf_value_dict_get_const(&xo_dict, name);
  if (!entry) {
    npdf_value_destroy(&xo_dict);
    return;
  }
  npdf_value xobj;
  npdf_value_init(&xobj);
  if (entry->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        r->doc, entry->as.ref.object_number, entry->as.ref.generation);
    if (ro.success) npdf_value_move(&xobj, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_copy(&xobj, entry);
  }
  if (xobj.kind == NPDF_VALUE_STREAM) {
    const npdf_value *dict = npdf_value_stream_dict(&xobj);
    const npdf_value *sub = npdf_value_dict_get_const(dict, "Subtype");
    if (sub && sub->kind == NPDF_VALUE_NAME &&
        strcmp(npdf_value_name(sub), "Image") == 0) {
      npdf_render_draw_image(r, &xobj);
    } else {
      /* Form: recurse with the form's (possibly inherited) resources */
      const npdf_value *form_res = npdf_value_dict_get_const(dict, "Resources");
      const npdf_value *active_res = resources;
      if (form_res && form_res->kind == NPDF_VALUE_DICT) active_res = form_res;
      npdf_decoded_stream dec = npdf_document_decode_stream(r->doc, &xobj, 0, 0);
      if (dec.success && dec.size > 0) {
        npdf_render_process(r, dec.data, dec.size, active_res, depth + 1);
      }
      npdf_decoded_stream_destroy(&dec);
    }
  }
  npdf_value_destroy(&xobj);
  npdf_value_destroy(&xo_dict);
}

/* ------------------------------------------------------------------ */
/* text rendering (TrueType via stb_truetype)                          */
/* ------------------------------------------------------------------ */

static void npdf_render_text_clear_font(npdf_renderer *r) {
  free((void *)r->font_data);
  r->font_data = NULL;
  r->font_data_size = 0;
  r->font_valid = 0;
  memset(&r->font_info, 0, sizeof(r->font_info));
  r->font_name[0] = '\0';
}

static void npdf_render_resolve_font(npdf_renderer *r,
                                     const npdf_value *resources,
                                     const char *name) {
  npdf_render_text_clear_font(r);
  if (!name || !name[0] || !resources || resources->kind != NPDF_VALUE_DICT) {
    return;
  }
  const npdf_value *font_dict_v = npdf_value_dict_get_const(resources, "Font");
  if (!font_dict_v || font_dict_v->kind != NPDF_VALUE_DICT) return;
  const npdf_value *font_ref = npdf_value_dict_get_const(font_dict_v, name);
  if (!font_ref) return;
  npdf_value font_obj;
  npdf_value_init(&font_obj);
  if (font_ref->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        r->doc, font_ref->as.ref.object_number, font_ref->as.ref.generation);
    if (ro.success) npdf_value_move(&font_obj, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_copy(&font_obj, font_ref);
  }
  if (font_obj.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&font_obj);
    return;
  }
  /* The font program lives in the /FontDescriptor: /FontFile2 (TrueType),
   * /FontFile3 (Type1C CFF or CIDFontType0C) or /FontFile (Type1 PFB). */
  const npdf_value *desc = npdf_value_dict_get_const(&font_obj, "FontDescriptor");
  const npdf_value *ff = NULL;
  npdf_value desc_owned;
  npdf_value_init(&desc_owned);
  if (desc) {
    if (desc->kind == NPDF_VALUE_DICT) {
      if ((ff = npdf_value_dict_get_const(desc, "FontFile2")) != NULL) {
      } else if ((ff = npdf_value_dict_get_const(desc, "FontFile3")) != NULL) {
      } else if ((ff = npdf_value_dict_get_const(desc, "FontFile")) != NULL) {
      }
    } else if (desc->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro = npdf_document_load_object(
          r->doc, desc->as.ref.object_number, desc->as.ref.generation);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_value_move(&desc_owned, &ro.value);
        if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile2")) != NULL) {
        } else if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile3")) != NULL) {
        } else if ((ff = npdf_value_dict_get_const(&desc_owned, "FontFile")) != NULL) {
        }
      }
      npdf_resolved_object_destroy(&ro);
    }
  }
  if (!ff) {
    npdf_value_destroy(&desc_owned);
    npdf_value_destroy(&font_obj);
    return;
  }
  npdf_value fprog;
  npdf_value_init(&fprog);
  if (ff->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        r->doc, ff->as.ref.object_number, ff->as.ref.generation);
    if (ro.success) npdf_value_move(&fprog, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_copy(&fprog, ff);
  }
  npdf_value_destroy(&desc_owned);
  if (fprog.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream dec = npdf_document_decode_stream(r->doc, &fprog, 0, 0);
    if (dec.success && dec.size > 4) {
      uint8_t *copy = (uint8_t *)malloc(dec.size);
      if (copy) {
        memcpy(copy, dec.data, dec.size);
        r->font_data = copy;
        r->font_data_size = dec.size;
        if (stbtt_InitFont(&r->font_info, copy, 0)) {
          r->font_valid = 1;
        } else if (npdf_cff_is_raw_cff(copy, dec.size)) {
          /* Raw CFF (Type1C / CIDFontType0C): synthesize an OpenType-CFF
           * sfnt so stb_truetype can rasterize the embedded glyphs. */
          npdf_cff_info cinfo;
          npdf_cff_info_init(&cinfo);
          uint8_t *wrapped = NULL;
          size_t wrapped_size = 0;
          if (npdf_cff_parse(copy, dec.size, &cinfo) && !cinfo.is_cid &&
              cinfo.charset_count > 0) {
            npdf_uni_gid *ug = (npdf_uni_gid *)calloc(
                (size_t)cinfo.charset_count, sizeof(npdf_uni_gid));
            size_t un = 0;
            if (ug) {
              for (int i = 0; i < cinfo.charset_count; ++i) {
                uint32_t u = npdf_cff_glyph_name_to_unicode(
                    cinfo.charset[i].ptr ? cinfo.charset[i].ptr : "");
                if (u) {
                  ug[un].unicode = u;
                  ug[un].gid = (uint16_t)i;
                  un++;
                }
              }
            }
            uint16_t upem = 1000;
            if (cinfo.font_matrix_count > 0 && cinfo.font_matrix[0] > 0.0) {
              double u = 1.0 / cinfo.font_matrix[0];
              if (u >= 16.0 && u <= 65535.0) upem = (uint16_t)(u + 0.5);
            }
            wrapped = npdf_cff_build_simple_opentype(
                copy, dec.size, ug, un, (uint16_t)cinfo.num_glyphs, upem,
                &wrapped_size);
            free(ug);
          }
          if (!wrapped) {
            wrapped = npdf_cff_wrap_opentype(copy, dec.size, &wrapped_size);
          }
          npdf_cff_info_destroy(&cinfo);
          free((void *)r->font_data);
          r->font_data = wrapped;
          r->font_data_size = wrapped_size;
          if (wrapped && wrapped_size > 4 &&
              stbtt_InitFont(&r->font_info, wrapped, 0)) {
            r->font_valid = 1;
          } else {
            free((void *)r->font_data);
            r->font_data = NULL;
          }
        } else {
          free((void *)r->font_data);
          r->font_data = NULL;
        }
      }
    }
    npdf_decoded_stream_destroy(&dec);
  }
  npdf_value_destroy(&fprog);
  npdf_value_destroy(&font_obj);
  if (r->font_valid) {
    strncpy(r->font_name, name, sizeof(r->font_name) - 1);
    r->font_name[sizeof(r->font_name) - 1] = '\0';
  }
}

static void npdf_render_show_text(npdf_renderer *r, const uint8_t *str,
                                  size_t len, double *pen_x, double *pen_y) {
  if (!r->font_valid || len == 0) return;
  stbtt_fontinfo *fi = &r->font_info;
  int ascent = 0, descent = 0, linegap = 0;
  stbtt_GetFontVMetrics(fi, &ascent, &descent, &linegap);
  int upem = (int)(1.0f / stbtt_ScaleForMappingEmToPixels(fi, 1.0f));
  if (upem <= 0) return;
  double size = r->font_size;
  if (size <= 0) size = 12;
  double unit_scale = size / upem;
  double ctm_scale = (fabs(r->gs.a) + fabs(r->gs.d)) * 0.5;
  double px_scale = size * ctm_scale * r->view.scale;
  if (px_scale <= 0) px_scale = size;

  for (size_t i = 0; i < len; ++i) {
    unsigned char code = str[i];
    int glyph = stbtt_FindGlyphIndex(fi, code);
    if (glyph == 0) glyph = code;
    int advance = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(fi, glyph, &advance, &lsb);

    double ux = *pen_x, uy = *pen_y;
    double tx = r->gs.a * ux + r->gs.c * uy + r->gs.e;
    double ty = r->gs.b * ux + r->gs.d * uy + r->gs.f;
    double dx, dy;
    npdf_view_map(&r->view, tx, ty, &dx, &dy);

    float s = (float)(px_scale / upem);
    int gx0 = 0, gy0 = 0, gx1 = 0, gy1 = 0;
    stbtt_GetGlyphBitmapBox(fi, glyph, s, s, &gx0, &gy0, &gx1, &gy1);
    int bw = gx1 - gx0;
    int bh = gy1 - gy0;
    if (bw > 0 && bh > 0 && bw < 4096 && bh < 4096) {
      uint8_t *buf = (uint8_t *)malloc((size_t)bw * bh);
      if (buf) {
        memset(buf, 0, (size_t)bw * bh);
        stbtt_MakeGlyphBitmap(fi, buf, bw, bh, bw, s, s, glyph);
        for (int py = 0; py < bh; ++py) {
          int fby = (int)dy + gy0 + py;
          if (fby < 0 || fby >= (int)r->fb.h) continue;
          for (int px2 = 0; px2 < bw; ++px2) {
            int fbx = (int)dx + gx0 + px2;
            if (fbx < 0 || fbx >= (int)r->fb.w) continue;
            uint8_t cov = buf[(size_t)py * bw + px2];
            if (cov == 0) continue;
            size_t dst = ((size_t)fby * r->fb.w + (size_t)fbx) * 3;
            if (r->clip_mask &&
                !r->clip_mask[(size_t)fby * r->fb.w + (size_t)fbx]) {
              continue;
            }
            double a = cov / 255.0;
            double inv = 1.0 - a;
            uint8_t tr = (uint8_t)(a * r->gs.fill_r * 255 + inv * r->fb.pixels[dst]);
            uint8_t tg = (uint8_t)(a * r->gs.fill_g * 255 + inv * r->fb.pixels[dst + 1]);
            uint8_t tb = (uint8_t)(a * r->gs.fill_b * 255 + inv * r->fb.pixels[dst + 2]);
            if (r->gs.blend_mode != 0) {
              tr = npdf_blend_channel(tr, r->fb.pixels[dst], r->gs.blend_mode);
              tg = npdf_blend_channel(tg, r->fb.pixels[dst + 1], r->gs.blend_mode);
              tb = npdf_blend_channel(tb, r->fb.pixels[dst + 2], r->gs.blend_mode);
            }
            r->fb.pixels[dst] = tr;
            r->fb.pixels[dst + 1] = tg;
            r->fb.pixels[dst + 2] = tb;
          }
        }
        free(buf);
      }
    }

    *pen_x += advance * unit_scale;
  }
}

static int npdf_render_process(npdf_renderer *r, const uint8_t *content,
                               size_t content_size,
                               const npdf_value *resources, int depth) {
  npdf_parser p;
  npdf_parser_init(&p, content, content_size);

  double args[8];
  int arg_count = 0;
  char pending_xobj[64] = "";
  double pen_x = 0, pen_y = 0;
  int in_text = 0;
  double tlm_x = 0, tlm_y = 0;

  for (;;) {
    npdf_content_token tok;
    if (!npdf_content_next(&p, &tok)) break;
    if (tok.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&tok);
      break;
    }
    if (tok.kind == NPDF_CTOK_NUMBER) {
      if (arg_count < 8) args[arg_count++] = tok.number;
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_NAME && tok.name) {
      strncpy(pending_xobj, tok.name, sizeof(pending_xobj) - 1);
      pending_xobj[sizeof(pending_xobj) - 1] = '\0';
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_STRING) {
      uint8_t *str = tok.str;
      size_t len = tok.str_len;
      npdf_parser save = p;
      npdf_content_token op;
      memset(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR) {
        if (in_text &&
            ((op.op_len == 2 && memcmp(op.op, "Tj", 2) == 0) ||
             (op.op_len == 1 && op.op[0] == '\'') ||
             (op.op_len == 1 && op.op[0] == '"'))) {
          npdf_render_show_text(r, str, len, &pen_x, &pen_y);
        }
      } else {
        p = save;
      }
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_ARRAY) {
      npdf_parser save = p;
      npdf_content_token op;
      memset(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR &&
          op.op_len == 2 && memcmp(op.op, "TJ", 2) == 0 && in_text) {
        for (size_t i = 0; i < tok.elem_count; ++i) {
          if (tok.elem_kind[i] == NPDF_CTOK_STRING) {
            npdf_render_show_text(r, tok.elem_str[i], tok.elem_str_len[i],
                                  &pen_x, &pen_y);
          } else if (tok.elem_kind[i] == NPDF_CTOK_NUMBER) {
            pen_x -= tok.elem_num[i] / 1000.0 * r->font_size;
          }
        }
      } else {
        p = save;
      }
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }
    if (tok.kind == NPDF_CTOK_OPERATOR) {
      const char *op = tok.op;
      size_t ol = tok.op_len;

      if (ol == 2 && memcmp(op, "Do", 2) == 0) {
        if (pending_xobj[0]) {
          npdf_render_draw_xobject(r, pending_xobj, resources, depth + 1);
        }
      } else if (ol == 2 && memcmp(op, "BT", 2) == 0) {
        in_text = 1;
        pen_x = 0; pen_y = 0;
        tlm_x = 0; tlm_y = 0;
      } else if (ol == 2 && memcmp(op, "ET", 2) == 0) {
        in_text = 0;
      } else if (ol == 2 && memcmp(op, "Tf", 2) == 0) {
        if (arg_count >= 1) {
          r->font_size = args[arg_count - 1];
          npdf_render_resolve_font(r, resources, pending_xobj);
        }
      } else if ((ol == 2 && memcmp(op, "Td", 2) == 0) ||
                 (ol == 2 && memcmp(op, "TD", 2) == 0)) {
        if (arg_count >= 2) {
          pen_x += args[arg_count - 2];
          pen_y += args[arg_count - 1];
          tlm_x = pen_x;
          tlm_y = pen_y;
        }
      } else if (ol == 2 && memcmp(op, "Tm", 2) == 0) {
        if (arg_count >= 6) {
          pen_x = args[arg_count - 2];
          pen_y = args[arg_count - 1];
          tlm_x = pen_x;
          tlm_y = pen_y;
        }
      } else if (ol == 1 && op[0] == '\'') {
        if (in_text) {
          pen_x = tlm_x;
          pen_y = tlm_y - r->font_size;
          tlm_y = pen_y;
        }
      } else if (ol == 1 && op[0] == '"') {
        if (in_text) {
          pen_x = tlm_x;
          pen_y = tlm_y - r->font_size;
          tlm_y = pen_y;
        }
      } else if (ol == 1) {
        switch (op[0]) {
          case 'q':
            if (r->depth < MAX_GSTATE) {
              r->stack[r->depth++] = r->gs;
            }
            break;
          case 'Q':
            if (r->depth > 0) {
              r->gs = r->stack[--r->depth];
            }
            break;
          case 'm':
            if (arg_count >= 2) {
              double dx, dy;
              double tx = r->gs.a * args[0] + r->gs.c * args[1] + r->gs.e;
              double ty = r->gs.b * args[0] + r->gs.d * args[1] + r->gs.f;
              npdf_view_map(&r->view, tx, ty, &dx, &dy);
              npdf_path_new_subpath(&r->path);
              npdf_subpath_add(&r->path.items[r->path.count - 1], dx, dy);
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
                npdf_subpath_add(&r->path.items[r->path.count - 1], dx, dy);
                r->path.cur.x = dx;
                r->path.cur.y = dy;
              }
            }
            break;
          case 'h':
            if (r->path.count > 0) {
              r->path.items[r->path.count - 1].closed = 1;
            }
            break;
          case 'f':
          case 'F':
            if (r->path.count > 0) {
              /* fill with nonzero winding (color already applied) */
              npdf_fill_path(&r->fb, r->clip_mask, &r->path,
                             (uint8_t)(clamp01(r->gs.fill_r) * 255),
                             (uint8_t)(clamp01(r->gs.fill_g) * 255),
                             (uint8_t)(clamp01(r->gs.fill_b) * 255),
                             r->gs.blend_mode);
              npdf_path_clear(&r->path);
            }
            break;
          case 'n':
            npdf_path_clear(&r->path);
            break;
          case 'S':
            if (r->path.count > 0) {
              npdf_stroke_path(&r->fb, r->clip_mask, &r->path, r->gs.line_width,
                               (uint8_t)(clamp01(r->gs.stroke_r) * 255),
                               (uint8_t)(clamp01(r->gs.stroke_g) * 255),
                               (uint8_t)(clamp01(r->gs.stroke_b) * 255),
                               r->gs.blend_mode);
              npdf_path_clear(&r->path);
            }
            break;
          case 'W':
            if (r->path.count > 0 && r->clip_mask) {
              uint8_t *tmp = (uint8_t *)calloc((size_t)r->fb.w * r->fb.h, 1);
              if (tmp) {
                npdf_fill_mask(tmp, r->fb.w, r->fb.h, &r->path);
                for (size_t i = 0; i < (size_t)r->fb.w * r->fb.h; ++i) {
                  r->clip_mask[i] = (uint8_t)(r->clip_mask[i] & tmp[i]);
                }
                free(tmp);
              }
              npdf_path_clear(&r->path);
            }
            break;
          case 'g':
            if (arg_count >= 1) {
              r->gs.fill_r = r->gs.fill_g = r->gs.fill_b = args[0];
              npdf_path_to_gstate_colors(r);
            }
            break;
          case 'G':
            if (arg_count >= 1) {
              r->gs.stroke_r = r->gs.stroke_g = r->gs.stroke_b = args[0];
            }
            break;
          case 'w':
            if (arg_count >= 1) r->gs.line_width = args[0];
            break;
          default:
            break;
        }
      } else if (ol == 2) {
        if (memcmp(op, "cm", 2) == 0 && arg_count >= 6) {
          double a = args[0], b = args[1], c = args[2], d = args[3];
          double e = args[4], f = args[5];
          double na = a * r->gs.a + b * r->gs.c;
          double nb = a * r->gs.b + b * r->gs.d;
          double nc = c * r->gs.a + d * r->gs.c;
          double nd = c * r->gs.b + d * r->gs.d;
          double ne = e * r->gs.a + f * r->gs.c + r->gs.e;
          double nf = e * r->gs.b + f * r->gs.d + r->gs.f;
          r->gs.a = na; r->gs.b = nb; r->gs.c = nc; r->gs.d = nd;
          r->gs.e = ne; r->gs.f = nf;
        } else if (memcmp(op, "W*", 2) == 0) {
          if (r->path.count > 0) {
            uint8_t *tmp = (uint8_t *)calloc((size_t)r->fb.w * r->fb.h, 1);
            if (tmp) {
              npdf_fill_mask(tmp, r->fb.w, r->fb.h, &r->path);
              for (size_t i = 0; i < (size_t)r->fb.w * r->fb.h; ++i) {
                r->clip_mask[i] = (uint8_t)(r->clip_mask[i] & tmp[i]);
              }
              free(tmp);
            }
            npdf_path_clear(&r->path);
          }
        } else if (memcmp(op, "f*", 2) == 0) {
          /* even-odd fill; for simple closed loops identical to nonzero */
          if (r->path.count > 0) {
            npdf_fill_path(&r->fb, r->clip_mask, &r->path,
                           (uint8_t)(clamp01(r->gs.fill_r) * 255),
                           (uint8_t)(clamp01(r->gs.fill_g) * 255),
                           (uint8_t)(clamp01(r->gs.fill_b) * 255),
                           r->gs.blend_mode);
            npdf_path_clear(&r->path);
          }
        } else if (memcmp(op, "re", 2) == 0 && arg_count >= 4) {
          /* rectangle: move + 4 lines + close */
          double tx = r->gs.a * args[0] + r->gs.c * args[1] + r->gs.e;
          double ty = r->gs.b * args[0] + r->gs.d * args[1] + r->gs.f;
          double dx, dy;
          npdf_view_map(&r->view, tx, ty, &dx, &dy);
          npdf_path_new_subpath(&r->path);
          npdf_subpath_add(&r->path.items[r->path.count - 1], dx, dy);
          /* corners */
          double corners[4][2] = {
              {args[0] + args[2], args[1]},
              {args[0] + args[2], args[1] + args[3]},
              {args[0], args[1] + args[3]},
              {args[0], args[1]}};
          for (int i = 0; i < 4; ++i) {
            double cx = r->gs.a * corners[i][0] + r->gs.c * corners[i][1] + r->gs.e;
            double cy = r->gs.b * corners[i][0] + r->gs.d * corners[i][1] + r->gs.f;
            double cdx, cdy;
            npdf_view_map(&r->view, cx, cy, &cdx, &cdy);
            npdf_subpath_add(&r->path.items[r->path.count - 1], cdx, cdy);
          }
          r->path.items[r->path.count - 1].closed = 1;
        } else if (memcmp(op, "rg", 2) == 0 && arg_count >= 3) {
          r->gs.fill_r = args[0];
          r->gs.fill_g = args[1];
          r->gs.fill_b = args[2];
        } else if (memcmp(op, "RG", 2) == 0 && arg_count >= 3) {
          r->gs.stroke_r = args[0];
          r->gs.stroke_g = args[1];
          r->gs.stroke_b = args[2];
        } else if (memcmp(op, "gs", 2) == 0 && pending_xobj[0] &&
                   r->resources && r->resources->kind == NPDF_VALUE_DICT) {
          /* graphics state dictionary: /BM /Multiply etc. */
          const npdf_value *ext = npdf_value_dict_get_const(r->resources,
                                                            "ExtGState");
          const npdf_value *gs_dict = NULL;
          if (ext && ext->kind == NPDF_VALUE_DICT) {
            gs_dict = npdf_value_dict_get_const(ext, pending_xobj);
          }
          if (gs_dict) {
            if (gs_dict->kind == NPDF_VALUE_REFERENCE) {
              npdf_resolved_object ro = npdf_document_load_object(
                  r->doc, gs_dict->as.ref.object_number,
                  gs_dict->as.ref.generation);
              if (ro.success) {
                const npdf_value *bm =
                    npdf_value_dict_get_const(&ro.value, "BM");
                if (bm && bm->kind == NPDF_VALUE_NAME) {
                  const char *n = npdf_value_name(bm);
                  if (strcmp(n, "Multiply") == 0)
                    r->gs.blend_mode = 1;
                  else if (strcmp(n, "Screen") == 0)
                    r->gs.blend_mode = 2;
                  else if (strcmp(n, "Overlay") == 0)
                    r->gs.blend_mode = 3;
                  else if (strcmp(n, "Darken") == 0)
                    r->gs.blend_mode = 4;
                  else if (strcmp(n, "Lighten") == 0)
                    r->gs.blend_mode = 5;
                  else
                    r->gs.blend_mode = 0;
                }
              }
              npdf_resolved_object_destroy(&ro);
            } else if (gs_dict->kind == NPDF_VALUE_DICT) {
              const npdf_value *bm = npdf_value_dict_get_const(gs_dict, "BM");
              if (bm && bm->kind == NPDF_VALUE_NAME) {
                const char *n = npdf_value_name(bm);
                if (strcmp(n, "Multiply") == 0)
                  r->gs.blend_mode = 1;
                else if (strcmp(n, "Screen") == 0)
                  r->gs.blend_mode = 2;
                else if (strcmp(n, "Overlay") == 0)
                  r->gs.blend_mode = 3;
                else if (strcmp(n, "Darken") == 0)
                  r->gs.blend_mode = 4;
                else if (strcmp(n, "Lighten") == 0)
                  r->gs.blend_mode = 5;
                else
                  r->gs.blend_mode = 0;
              }
            }
          }
        }
      }
      arg_count = 0;
    }
    npdf_content_token_destroy(&tok);
  }
  return 1;
}
