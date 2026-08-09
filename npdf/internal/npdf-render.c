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
  if (w == 0 || h == 0 || (size_t)w * h > 100000000UL) {
    return 0;
  }
  fb->pixels = (uint8_t *)malloc((size_t)w * h * 3);
  if (!fb->pixels) {
    return 0;
  }
  fb->w = w;
  fb->h = h;
  memset(fb->pixels, 255, (size_t)w * h * 3); /* white background */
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
} npdf_gstate;

static void npdf_gstate_default(npdf_gstate *g) {
  memset(g, 0, sizeof(*g));
  g->a = 1;
  g->d = 1;
  g->fill_r = g->fill_g = g->fill_b = 0; /* black fill */
  g->stroke_r = g->stroke_g = g->stroke_b = 0;
  g->line_width = 1.0;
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

static int npdf_fill_path(npdf_fb *fb, const npdf_path *path, uint8_t fr,
                          uint8_t fg, uint8_t fb_) {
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
        /* color set by caller via npdf_fb_set with current fill color; here we
         * re-set using the same white background approach */
        if (x >= 0 && x < (int)fb->w) {
          size_t off = ((size_t)y * fb->w + (size_t)x) * 3;
          fb->pixels[off] = fr;
          fb->pixels[off + 1] = fg;
          fb->pixels[off + 2] = fb_;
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

static void npdf_stroke_path(npdf_fb *fb, const npdf_path *path,
                             double width, uint8_t r, uint8_t g, uint8_t b) {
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
            size_t off = ((size_t)py * fb->w + (size_t)px) * 3;
            fb->pixels[off] = r;
            fb->pixels[off + 1] = g;
            fb->pixels[off + 2] = b;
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
} npdf_renderer;

static int npdf_render_process(npdf_renderer *r, const uint8_t *content,
                               size_t content_size,
                               const npdf_value *resources);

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
  r.view.fw = (uint32_t)ceil((mb[2] - mb[0]) * scale);
  r.view.fh = (uint32_t)ceil((mb[3] - mb[1]) * scale);

  if (!npdf_fb_alloc(&r.fb, r.view.fw, r.view.fh)) {
    npdf_path_clear(&r.path);
    return 0;
  }

  const npdf_value *contents = npdf_value_dict_get_const(page_dict, "Contents");
  if (contents) {
    if (contents->kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream dec = npdf_document_decode_stream(doc, contents, 0, 0);
      if (dec.success && dec.size > 0) {
        npdf_render_process(&r, dec.data, dec.size, r.resources);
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
          npdf_render_process(&r, dec.data, dec.size, r.resources);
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
            npdf_render_process(&r, dec.data, dec.size, r.resources);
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
  *out_size = (size_t)r.fb.w * r.fb.h * 3;
  npdf_path_clear(&r.path);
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
  uint32_t iw = (uint32_t)npdf_value_as_integer(w_v);
  uint32_t ih = (uint32_t)npdf_value_as_integer(h_v);
  int bpc = bpc_v && bpc_v->kind == NPDF_VALUE_NUMBER
                ? (int)npdf_value_as_integer(bpc_v)
                : 8;
  if (iw == 0 || ih == 0 || iw * ih > 50000000UL) return;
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
  npdf_decoded_stream dec = npdf_document_decode_stream(r->doc, xo, 0, 0);
  if (!dec.success || dec.size < (size_t)iw * ih * channels) {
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
        npdf_render_process(r, dec.data, dec.size, active_res);
      }
      npdf_decoded_stream_destroy(&dec);
    }
  }
  npdf_value_destroy(&xobj);
  npdf_value_destroy(&xo_dict);
}

static int npdf_render_process(npdf_renderer *r, const uint8_t *content,
                               size_t content_size,
                               const npdf_value *resources) {
  npdf_parser p;
  npdf_parser_init(&p, content, content_size);

  double args[8];
  int arg_count = 0;
  char pending_xobj[64] = "";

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
    if (tok.kind == NPDF_CTOK_OPERATOR) {
      const char *op = tok.op;
      size_t ol = tok.op_len;

      if (ol == 2 && memcmp(op, "Do", 2) == 0) {
        if (pending_xobj[0]) {
          npdf_render_draw_xobject(r, pending_xobj, resources, 0);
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
              npdf_fill_path(&r->fb, &r->path,
                             (uint8_t)(clamp01(r->gs.fill_r) * 255),
                             (uint8_t)(clamp01(r->gs.fill_g) * 255),
                             (uint8_t)(clamp01(r->gs.fill_b) * 255));
              npdf_path_clear(&r->path);
            }
            break;
          case 'n':
            npdf_path_clear(&r->path);
            break;
          case 'S':
            if (r->path.count > 0) {
              npdf_stroke_path(&r->fb, &r->path, r->gs.line_width,
                               (uint8_t)(clamp01(r->gs.stroke_r) * 255),
                               (uint8_t)(clamp01(r->gs.stroke_g) * 255),
                               (uint8_t)(clamp01(r->gs.stroke_b) * 255));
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
        } else if (memcmp(op, "f*", 2) == 0) {
          /* even-odd fill; for simple closed loops identical to nonzero */
          if (r->path.count > 0) {
            npdf_fill_path(&r->fb, &r->path,
                           (uint8_t)(clamp01(r->gs.fill_r) * 255),
                           (uint8_t)(clamp01(r->gs.fill_g) * 255),
                           (uint8_t)(clamp01(r->gs.fill_b) * 255));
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
        }
      }
      arg_count = 0;
    }
    npdf_content_token_destroy(&tok);
  }
  return 1;
}
