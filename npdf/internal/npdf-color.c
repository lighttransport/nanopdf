/* SPDX-License-Identifier: Apache-2.0
 * npdf-color.c — Pure C11 PDF color space resolution & conversion.
 */
#include "npdf-color.h"
#include "npdf-worklist.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-color-profile.h"
#include "npdf-document.h"
#include "npdf-function.h"

#define D65_X 0.95047f
#define D65_Y 1.0f
#define D65_Z 1.08883f

/* ---- basic converters (output 0..1) ---- */

static void gray_to_rgb(double g, double *r, double *gg, double *b) {
  if (g < 0) g = 0;
  if (g > 1) g = 1;
  *r = g; *gg = g; *b = g;
}

static double clamp01_color(double v) {
  /* Not a number gives 0. */
  return v > 0.0 ? (v < 1.0 ? v : 1.0) : 0.0;
}

void npdf_cmyk_to_rgb(double c, double m, double y, double k, double *r, double *g, double *b) {
  /* The colors that the inks give on paper, each alone and over each other, and
   * what lies between them by interpolation. Index: 8 C, 4 M, 2 Y, 1 K. */
  static const double inks[16][3] = {
      {1.0, 1.0, 1.0},          {0.1373, 0.1216, 0.1255}, {1.0, 0.9490, 0.0},
      {0.1098, 0.1020, 0.0},    {0.9255, 0.0, 0.5490},    {0.1412, 0.0, 0.0},
      {0.9294, 0.1098, 0.1412}, {0.1333, 0.0, 0.0},       {0.0, 0.6784, 0.9373},
      {0.0, 0.0588, 0.1412},    {0.0, 0.6510, 0.3137},    {0.0, 0.0745, 0.0},
      {0.1804, 0.1922, 0.5725}, {0.0, 0.0, 0.0078},       {0.2118, 0.2119, 0.2235},
      {0.0, 0.0, 0.0}};
  const double part[4] = {clamp01_color(c), clamp01_color(m), clamp01_color(y), clamp01_color(k)};
  double out[3];
  for (int channel = 0; channel < 3; ++channel) {
    double v[16];
    for (int i = 0; i < 16; ++i) v[i] = inks[i][channel];
    for (int i = 0, half = 8; i < 4; ++i, half /= 2)
      for (int j = 0; j < half; ++j) v[j] += (v[j + half] - v[j]) * part[i];
    out[channel] = clamp01_color(v[0]);
  }
  *r = out[0];
  *g = out[1];
  *b = out[2];
}

static double srgb_gamma(double v) {
  if (v <= 0.0031308) return 12.92 * v;
  return 1.055 * pow(v, 1.0 / 2.4) - 0.055;
}

static void xyz_to_srgb(double x, double y, double z, double *r, double *g,
                        double *b) {
  double rr = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
  double gg = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
  double bb = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z;
  *r = clamp01_color(srgb_gamma(rr));
  *g = clamp01_color(srgb_gamma(gg));
  *b = clamp01_color(srgb_gamma(bb));
}

/* Bradford-adapt XYZ from a calibrated space's white point to sRGB D65. */
static void xyz_white_to_srgb(const double wp[3], double x, double y, double z,
                              double *r, double *g, double *b) {
  double wx = wp[0] > 0.0 ? wp[0] : D65_X;
  double wy = wp[1] > 0.0 ? wp[1] : D65_Y;
  double wz = wp[2] > 0.0 ? wp[2] : D65_Z;
  double sl = 0.8951 * wx + 0.2664 * wy - 0.1614 * wz;
  double sm = -0.7502 * wx + 1.7135 * wy + 0.0367 * wz;
  double ss = 0.0389 * wx - 0.0685 * wy + 1.0296 * wz;
  double dl = 0.8951 * D65_X + 0.2664 * D65_Y - 0.1614 * D65_Z;
  double dm = -0.7502 * D65_X + 1.7135 * D65_Y + 0.0367 * D65_Z;
  double ds = 0.0389 * D65_X - 0.0685 * D65_Y + 1.0296 * D65_Z;
  double l = (0.8951 * x + 0.2664 * y - 0.1614 * z) * (sl != 0.0 ? dl / sl : 1.0);
  double m = (-0.7502 * x + 1.7135 * y + 0.0367 * z) * (sm != 0.0 ? dm / sm : 1.0);
  double s = (0.0389 * x - 0.0685 * y + 1.0296 * z) * (ss != 0.0 ? ds / ss : 1.0);
  double ax = 0.9869929 * l - 0.1470543 * m + 0.1599627 * s;
  double ay = 0.4323053 * l + 0.5183603 * m + 0.0492912 * s;
  double az = -0.0085287 * l + 0.0400428 * m + 0.9684867 * s;
  xyz_to_srgb(ax, ay, az, r, g, b);
}

static void calgray_to_rgb(const npdf_color_space *cs, double g, double *r,
                           double *gg, double *b) {
  if (g < 0) g = 0;
  if (g > 1) g = 1;
  double ga = cs->gamma[0] > 0 ? cs->gamma[0] : 1.0;
  double v = pow(g, ga);
  xyz_white_to_srgb(cs->white_point, cs->white_point[0] * v,
                    cs->white_point[1] * v, cs->white_point[2] * v,
                    r, gg, b);
}

static void calrgb_to_rgb(const npdf_color_space *cs, double r, double g,
                          double b, double *or_, double *og, double *ob) {
  if (r < 0) r = 0;
  if (r > 1) r = 1;
  if (g < 0) g = 0;
  if (g > 1) g = 1;
  if (b < 0) b = 0;
  if (b > 1) b = 1;
  if (cs->gamma[0] > 0) r = pow(r, cs->gamma[0]);
  if (cs->gamma[1] > 0) g = pow(g, cs->gamma[1]);
  if (cs->gamma[2] > 0) b = pow(b, cs->gamma[2]);
  /* PDF stores Matrix column-wise: XA YA ZA XB YB ZB XC YC ZC. */
  double x = cs->matrix[0] * r + cs->matrix[3] * g + cs->matrix[6] * b;
  double y = cs->matrix[1] * r + cs->matrix[4] * g + cs->matrix[7] * b;
  double z = cs->matrix[2] * r + cs->matrix[5] * g + cs->matrix[8] * b;
  xyz_white_to_srgb(cs->white_point, x, y, z, or_, og, ob);
}

static double lab_finv(double t) {
  double delta = 6.0 / 29.0;
  if (t > delta) return t * t * t;
  return 3.0 * delta * delta * (t - 4.0 / 29.0);
}

static void lab_to_rgb(const npdf_color_space *cs, double L, double a, double bb,
                       double *r, double *g, double *b) {
  if (L < 0.0) L = 0.0;
  if (L > 100.0) L = 100.0;
  if (a < cs->lab_range[0]) a = cs->lab_range[0];
  if (a > cs->lab_range[1]) a = cs->lab_range[1];
  if (bb < cs->lab_range[2]) bb = cs->lab_range[2];
  if (bb > cs->lab_range[3]) bb = cs->lab_range[3];
  float Xn = D65_X, Yn = D65_Y, Zn = D65_Z;
  if (cs->white_point[1] > 0) {
    Xn = (float)cs->white_point[0];
    Yn = (float)cs->white_point[1];
    Zn = (float)cs->white_point[2];
  }
  double fy = (L + 16.0) / 116.0;
  double fx = fy + a / 500.0;
  double fz = fy - bb / 200.0;
  double x = Xn * lab_finv(fx);
  double y = Yn * lab_finv(fy);
  double z = Zn * lab_finv(fz);
  xyz_white_to_srgb(cs->white_point, x, y, z, r, g, b);
}

/* ---- resolve ---- */

static npdf_color_space *_Owned _Nullable alloc_cs(void) {
  npdf_color_space *c = (npdf_color_space *)calloc(1, sizeof(*c));
  if (c) {
    c->white_point[0] = D65_X; c->white_point[1] = D65_Y; c->white_point[2] = D65_Z;
    c->gamma[0] = c->gamma[1] = c->gamma[2] = 1.0;
    c->matrix[0] = 1; c->matrix[4] = 1; c->matrix[8] = 1;
    c->lab_range[0] = -100.0; c->lab_range[1] = 100.0;
    c->lab_range[2] = -100.0; c->lab_range[3] = 100.0;
  }
  return c;
}

/* Always returns `scratch` (filled with the resolved or copied value) so the
 * result has a single borrow source. */
static const npdf_value *_Nullable resolve_ref(npdf_value *scratch,
                                               const npdf_value *_Nullable v,
                                               npdf_document *_Nullable doc) {
  if (doc && v && v->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, v->ref.object_number, v->ref.generation, &ro);
    if (ro.success) {
      npdf_value_move(scratch, &ro.value);
      npdf_resolved_object_destroy(&ro);
      return scratch;
    }
    npdf_resolved_object_destroy(&ro);
  }
  if (!v) return NULL;
  if (!npdf_value_copy(scratch, v)) return NULL;
  return scratch;
}

static int get_doubles(const npdf_value *v, double *__counted_by(maxn) out, int maxn) {
  if (!v || v->kind != NPDF_VALUE_ARRAY) return 0;
  int n = (int)npdf_value_array_length(v);
  int k = 0;
  for (int i = 0; i < n && k < maxn; ++i) {
    const npdf_value *e = npdf_value_array_get_const(v, (size_t)i);
    if (e) out[k++] = npdf_value_as_real(e);
  }
  return k;
}

static void apply_color_child(npdf_document *_Nullable doc, npdf_color_space *c, int kind,
                              npdf_color_space *_Owned _Nullable child) {
  switch (kind) {
    case 1: { /* Indexed base */
      npdf_color_space *_Owned _Nullable value = child;
      if (!value) value = npdf_color_resolve_name(doc, "DeviceRGB");
      npdf_color_space *_Owned _Nullable old = _Take(c->indexed_base);
      if (old) npdf_color_space_destroy(old);
      c->indexed_base = _Take(value);
      c->base_n = c->indexed_base ? c->indexed_base->n_comps : 3;
      break;
    }
    case 2: { /* Separation / DeviceN alternate */
      npdf_color_space *_Owned _Nullable value = child;
      if (!value) value = npdf_color_resolve_name(doc, "DeviceRGB");
      npdf_color_space *_Owned _Nullable old = _Take(c->alt);
      if (old) npdf_color_space_destroy(old);
      c->alt = _Take(value);
      break;
    }
    case 3: { /* ICCBased alternate */
      npdf_color_space *_Owned _Nullable value = child;
      if (!value) {
        if (c->n_comps == 4) value = npdf_color_resolve_name(doc, "DeviceCMYK");
        else if (c->n_comps == 1) value = npdf_color_resolve_name(doc, "DeviceGray");
        else value = npdf_color_resolve_name(doc, "DeviceRGB");
      }
      npdf_color_space *_Owned _Nullable old = _Take(c->icc_alt);
      if (old) npdf_color_space_destroy(old);
      c->icc_alt = _Take(value);
      break;
    }
    case 4: { /* Pattern base */
      npdf_color_space *_Owned _Nullable old = _Take(c->alt);
      if (old) npdf_color_space_destroy(old);
      c->alt = child;
      c->n_comps = c->alt ? c->alt->n_comps : 0;
      break;
    }
    default: {
      npdf_color_space *_Owned _Nullable old = _Take(c->alt);
      if (old) npdf_color_space_destroy(old);
      c->alt = child;
      break;
    }
  }
}

/* Build a color space from an array. If the array needs a child color space
 * resolved, its owned raw value is placed in `child_out` and
 * `child_kind_out` names the field; the caller resolves it iteratively. */
static npdf_color_space *_Owned _Nullable resolve_array(npdf_document *_Nullable doc,
                                       const npdf_value *arr,
                                       const npdf_value *_Nullable resources, int depth,
                                       npdf_value *child_out, int *child_kind_out) {
  (void)resources;
  (void)depth;
  *child_kind_out = 0;
  if (npdf_value_array_length(arr) == 0) return NULL;
  const npdf_value *name_v = npdf_value_array_get_const(arr, 0);
  if (!name_v || name_v->kind != NPDF_VALUE_NAME) return NULL;
  const char *name = npdf_value_name(name_v);
  if (!name) return NULL;
  npdf_color_space *c = alloc_cs();
  if (!c) return NULL;

  if (strcmp(name, "DeviceGray") == 0 || strcmp(name, "G") == 0) {
    c->kind = NPDF_CS_GRAY; c->n_comps = 1;
  } else if (strcmp(name, "DeviceRGB") == 0 || strcmp(name, "RGB") == 0) {
    c->kind = NPDF_CS_RGB; c->n_comps = 3;
  } else if (strcmp(name, "DeviceCMYK") == 0 || strcmp(name, "CMYK") == 0) {
    c->kind = NPDF_CS_CMYK; c->n_comps = 4;
  } else if (strcmp(name, "CalGray") == 0) {
    c->kind = NPDF_CS_CALGRAY; c->n_comps = 1;
    const npdf_value *wp = npdf_value_array_get_const(arr, 1);
    if (wp && wp->kind == NPDF_VALUE_DICT) {
      const npdf_value *v;
      double d[3];
      if ((v = npdf_value_dict_get_const(wp, "WhitePoint")) && get_doubles(v, d, 3) == 3) {
        c->white_point[0] = d[0]; c->white_point[1] = d[1]; c->white_point[2] = d[2];
      }
      if ((v = npdf_value_dict_get_const(wp, "BlackPoint")) && get_doubles(v, d, 3) == 3) {
        npdf_memcpy_bytes(c->black_point, d, sizeof(d));
      }
      if ((v = npdf_value_dict_get_const(wp, "Gamma")) && v->kind == NPDF_VALUE_NUMBER) {
        c->gamma[0] = npdf_value_as_real(v);
      }
    }
  } else if (strcmp(name, "CalRGB") == 0) {
    c->kind = NPDF_CS_CALRGB; c->n_comps = 3;
    const npdf_value *wp = npdf_value_array_get_const(arr, 1);
    if (wp && wp->kind == NPDF_VALUE_DICT) {
      const npdf_value *v;
      double d[9];
      if ((v = npdf_value_dict_get_const(wp, "WhitePoint")) && get_doubles(v, d, 3) == 3) {
        c->white_point[0] = d[0]; c->white_point[1] = d[1]; c->white_point[2] = d[2];
      }
      if ((v = npdf_value_dict_get_const(wp, "BlackPoint")) && get_doubles(v, d, 3) == 3)
        npdf_memcpy_bytes(c->black_point, d, 3 * sizeof(double));
      if ((v = npdf_value_dict_get_const(wp, "Gamma")) && get_doubles(v, d, 3) == 3) {
        c->gamma[0] = d[0]; c->gamma[1] = d[1]; c->gamma[2] = d[2];
      }
      if ((v = npdf_value_dict_get_const(wp, "Matrix")) && get_doubles(v, d, 9) == 9) {
        for (int i = 0; i < 9; ++i) c->matrix[i] = d[i];
      }
    }
  } else if (strcmp(name, "Lab") == 0) {
    c->kind = NPDF_CS_LAB; c->n_comps = 3;
    const npdf_value *wp = npdf_value_array_get_const(arr, 1);
    if (wp && wp->kind == NPDF_VALUE_DICT) {
      const npdf_value *v;
      double d[3];
      if ((v = npdf_value_dict_get_const(wp, "WhitePoint")) && get_doubles(v, d, 3) == 3) {
        c->white_point[0] = d[0]; c->white_point[1] = d[1]; c->white_point[2] = d[2];
      }
      if ((v = npdf_value_dict_get_const(wp, "BlackPoint")) && get_doubles(v, d, 3) == 3)
        npdf_memcpy_bytes(c->black_point, d, sizeof(d));
      double range[4];
      if ((v = npdf_value_dict_get_const(wp, "Range")) && get_doubles(v, range, 4) == 4)
        npdf_memcpy_bytes(c->lab_range, range, sizeof(range));
    }
  } else if (strcmp(name, "Indexed") == 0 || strcmp(name, "I") == 0) {
    c->kind = NPDF_CS_INDEXED; c->n_comps = 1;
    const npdf_value *base = npdf_value_array_get_const(arr, 1);
    const npdf_value *hl = npdf_value_array_get_const(arr, 2);
    if (base && npdf_value_copy(child_out, base)) {
      *child_kind_out = 1;
    } else {
      c->indexed_base = npdf_color_resolve_name(doc, "DeviceRGB");
      c->base_n = c->indexed_base ? c->indexed_base->n_comps : 3;
    }
    c->hival = hl ? (int)npdf_value_as_integer(hl) : 255;
    const npdf_value *tbl = npdf_value_array_get_const(arr, 3);
    if (tbl) {
      npdf_value scratch;
      npdf_value_init(&scratch);
      const npdf_value *t = resolve_ref(&scratch, tbl, doc);
      size_t nbytes = 0;
      const uint8_t *td = NULL;
      if (!t) {
        /* leave lookup empty */
      } else if (t->kind == NPDF_VALUE_STRING) {
        td = npdf_value_string_data(t);
        nbytes = npdf_value_string_size(t);
      } else if (t->kind == NPDF_VALUE_STREAM && doc) {
        npdf_decoded_stream ds;
        npdf_document_decode_stream(
            doc, t, t->object_number, t->generation, &ds);
        if (ds.success && ds.size > 0) {
          uint8_t *_Owned _Nullable cp = malloc(ds.size);
          if (cp && ds.data) {
            npdf_memcpy_bytes(cp, ds.data, ds.size);
            free(_Take(c->lookup));
            c->lookup_size = ds.size;
            c->lookup = cp;
          } else { free(cp); }
        }
        npdf_decoded_stream_destroy(&ds);
      }
      if (td && nbytes > 0 && !c->lookup) {
        uint8_t *_Owned _Nullable cp = malloc(nbytes);
        if (cp) {
          npdf_memcpy_bytes(cp, td, nbytes);
          free(_Take(c->lookup));
          c->lookup_size = nbytes;
          c->lookup = cp;
        }
      }
      npdf_value_destroy(&scratch);
    }
  } else if (strcmp(name, "Separation") == 0) {
    c->kind = NPDF_CS_SEPARATION; c->n_comps = 1;
    const npdf_value *alt = npdf_value_array_get_const(arr, 2);
    const npdf_value *tint = npdf_value_array_get_const(arr, 3);
    if (alt && npdf_value_copy(child_out, alt)) {
      *child_kind_out = 2;
    } else {
      c->alt = npdf_color_resolve_name(doc, "DeviceRGB");
    }
    if (tint) c->tint = npdf_function_parse(doc, tint);
    c->n_comps = 1;
  } else if (strcmp(name, "DeviceN") == 0) {
    c->kind = NPDF_CS_DEVICEN;
    const npdf_value *names = npdf_value_array_get_const(arr, 1);
    const npdf_value *alt = npdf_value_array_get_const(arr, 2);
    const npdf_value *tint = npdf_value_array_get_const(arr, 3);
    c->n_seps = names && names->kind == NPDF_VALUE_ARRAY
                    ? (int)npdf_value_array_length(names)
                    : 1;
    if (c->n_seps < 1) c->n_seps = 1;
    if (c->n_seps > 8) c->n_seps = 8;
    c->n_comps = c->n_seps;
    if (alt && npdf_value_copy(child_out, alt)) {
      *child_kind_out = 2;
    } else {
      c->alt = npdf_color_resolve_name(doc, "DeviceRGB");
    }
    if (tint) c->tint = npdf_function_parse(doc, tint);
  } else if (strcmp(name, "ICCBased") == 0) {
    c->kind = NPDF_CS_ICCBASED;
    const npdf_value *stream = npdf_value_array_get_const(arr, 1);
    npdf_value stream_owned;
    npdf_value_init(&stream_owned);
    stream = resolve_ref(&stream_owned, stream, doc);
    if (stream && stream->kind == NPDF_VALUE_STREAM) {
      const npdf_value *sd = npdf_value_stream_dict_const(stream);
      const npdf_value *n = sd ? npdf_value_dict_get_const(sd, "N") : NULL;
      c->n_comps = n ? (int)npdf_value_as_integer(n) : 3;
      if (c->n_comps != 1 && c->n_comps != 3 && c->n_comps != 4)
        c->n_comps = 3;
      const npdf_value *alt = sd ? npdf_value_dict_get_const(sd, "Alternate") : NULL;
      if (alt && npdf_value_copy(child_out, alt)) {
        *child_kind_out = 3;
      } else if (c->n_comps == 4) {
        c->icc_alt = npdf_color_resolve_name(doc, "DeviceCMYK");
      } else if (c->n_comps == 1) {
        c->icc_alt = npdf_color_resolve_name(doc, "DeviceGray");
      } else {
        c->icc_alt = npdf_color_resolve_name(doc, "DeviceRGB");
      }
      if (doc) c->profile = npdf_document_color_profile(doc, stream, c->n_comps);
    } else {
      c->n_comps = 3;
      c->icc_alt = npdf_color_resolve_name(doc, "DeviceRGB");
    }
    npdf_value_destroy(&stream_owned);
  } else if (strcmp(name, "Pattern") == 0) {
    c->kind = NPDF_CS_PATTERN;
    const npdf_value *base = npdf_value_array_get_const(arr, 1);
    if (base && npdf_value_copy(child_out, base)) {
      *child_kind_out = 4;
    } else {
      c->alt = NULL;
      c->n_comps = 0;
    }
  } else {
    c->kind = NPDF_CS_UNKNOWN; c->n_comps = 1;
  }
  return c;
}

typedef struct {
  npdf_value value;
  npdf_color_space *_Owned _Nullable resolved;
  int stage; /* 0 = resolve value, 1 = waiting for child result */
  int child_kind;
  int depth;
} color_frame;

static npdf_color_space *_Owned _Nullable resolve_inner(npdf_document *_Nullable doc,
                                       const npdf_value *cs_obj,
                                       const npdf_value *_Nullable resources, int depth) {
  if (!cs_obj) return NULL;
  color_frame frames[19];
  for (int i = 0; i < 19; ++i) {
    npdf_value_init(&frames[i].value);
    frames[i].resolved = NULL;
    frames[i].stage = 0;
    frames[i].child_kind = 0;
    frames[i].depth = 0;
  }
  if (!npdf_value_copy(&frames[0].value, cs_obj)) {
    for (int i = 0; i < 19; ++i) npdf_value_destroy(&frames[i].value);
    return NULL;
  }
  frames[0].depth = depth;
  int nf = 1;
  int have_child = 0;
  npdf_color_space *_Owned _Nullable child_result = NULL;
  int failed = 0;

  while (nf > 0) {
    color_frame *f = &frames[nf - 1];
    if (f->stage == 1) {
      npdf_color_space *_Owned _Nullable c = _Take(f->resolved);
      if (!c) {
        failed = 1;
        break;
      }
      apply_color_child(doc, c, f->child_kind, _Take(child_result));
      {
        npdf_color_space *_Owned _Nullable stale = _Take(child_result);
        if (stale) npdf_color_space_destroy(stale);
      }
      child_result = _Take(c);
      have_child = 1;
      nf--;
      continue;
    }
    if (f->depth > 16) {
      failed = 1;
      break;
    }
    if (f->value.kind == NPDF_VALUE_REFERENCE) {
      npdf_value scratch;
      npdf_value_init(&scratch);
      const npdf_value *_Nullable r = resolve_ref(&scratch, &f->value, doc);
      if (!r) {
        npdf_value_destroy(&scratch);
        failed = 1;
        break;
      }
      npdf_value_destroy(&f->value);
      npdf_value_move(&f->value, &scratch);
      f->depth++;
      continue;
    }
    if (f->value.kind == NPDF_VALUE_NAME) {
      {
        npdf_color_space *_Owned _Nullable stale = _Take(child_result);
        if (stale) npdf_color_space_destroy(stale);
      }
      child_result = npdf_color_resolve_name(doc, npdf_value_name(&f->value));
      have_child = 1;
      npdf_value_destroy(&f->value);
      nf--;
      continue;
    }
    if (f->value.kind == NPDF_VALUE_ARRAY) {
      npdf_value child;
      npdf_value_init(&child);
      int ckind = 0;
      npdf_color_space *_Owned _Nullable c =
          resolve_array(doc, &f->value, resources, f->depth + 1, &child, &ckind);
      if (!c) {
        npdf_value_destroy(&child);
        {
          npdf_color_space *_Owned _Nullable stale = _Take(child_result);
          if (stale) npdf_color_space_destroy(stale);
        }
        child_result = NULL;
        have_child = 1;
        npdf_value_destroy(&f->value);
        nf--;
        continue;
      }
      if (ckind == 0) {
        npdf_value_destroy(&child);
        {
          npdf_color_space *_Owned _Nullable stale = _Take(child_result);
          if (stale) npdf_color_space_destroy(stale);
        }
        child_result = _Take(c);
        have_child = 1;
        npdf_value_destroy(&f->value);
        nf--;
        continue;
      }
      if (nf >= 19) {
        npdf_value_destroy(&child);
        npdf_color_space_destroy(_Take(c));
        failed = 1;
        break;
      }
      npdf_value_destroy(&f->value);
      f->stage = 1;
      {
        npdf_color_space *_Owned _Nullable old_resolved = _Take(f->resolved);
        if (old_resolved) npdf_color_space_destroy(old_resolved);
      }
      f->resolved = _Take(c);
      f->child_kind = ckind;
      int next_depth = f->depth + 1;
      npdf_value_move(&frames[nf].value, &child);
      frames[nf].depth = next_depth;
      frames[nf].stage = 0;
      frames[nf].child_kind = 0;
      frames[nf].resolved = NULL;
      nf++;
      have_child = 0;
      continue;
    }
    {
      npdf_color_space *_Owned _Nullable stale = _Take(child_result);
      if (stale) npdf_color_space_destroy(stale);
    }
    child_result = NULL;
    have_child = 1;
    npdf_value_destroy(&f->value);
    nf--;
  }
  (void)have_child;
  for (int i = 0; i < 19; ++i) {
    npdf_value_destroy(&frames[i].value);
    npdf_color_space *_Owned _Nullable orphan = _Take(frames[i].resolved);
    if (orphan) npdf_color_space_destroy(orphan);
  }
  if (failed) {
    npdf_color_space *_Owned _Nullable lost = _Take(child_result);
    if (lost) npdf_color_space_destroy(lost);
    return NULL;
  }
  return _Take(child_result);
}

npdf_color_space *_Nullable npdf_color_resolve_name(npdf_document *_Nullable doc,
                                           const char *name) {
  (void)doc;
  if (!name) return NULL;
  if (strcmp(name, "DeviceGray") == 0 || strcmp(name, "G") == 0) {
    npdf_color_space *c = alloc_cs();
    if (c) { c->kind = NPDF_CS_GRAY; c->n_comps = 1; }
    return c;
  }
  if (strcmp(name, "DeviceRGB") == 0 || strcmp(name, "RGB") == 0) {
    npdf_color_space *c = alloc_cs();
    if (c) { c->kind = NPDF_CS_RGB; c->n_comps = 3; }
    return c;
  }
  if (strcmp(name, "DeviceCMYK") == 0 || strcmp(name, "CMYK") == 0) {
    npdf_color_space *c = alloc_cs();
    if (c) { c->kind = NPDF_CS_CMYK; c->n_comps = 4; }
    return c;
  }
  if (strcmp(name, "Pattern") == 0) {
    npdf_color_space *c = alloc_cs();
    if (c) { c->kind = NPDF_CS_PATTERN; c->n_comps = 0; }
    return c;
  }
  return NULL;
}

npdf_color_space *_Nullable npdf_color_resolve(npdf_document *_Nullable doc, const npdf_value *cs_obj,
                                     const npdf_value *_Nullable resources) {
  if (!cs_obj) return NULL;
  /* A named color space may be a resource reference */
  if (cs_obj->kind == NPDF_VALUE_NAME) {
    const char *name = npdf_value_name(cs_obj);
    /* Standard names resolve directly */
    if (!name) return NULL;
  if (strcmp(name, "DeviceGray") == 0 || strcmp(name, "G") == 0 ||
        strcmp(name, "DeviceRGB") == 0 || strcmp(name, "RGB") == 0 ||
        strcmp(name, "DeviceCMYK") == 0 || strcmp(name, "CMYK") == 0 ||
        strcmp(name, "Pattern") == 0) {
      return npdf_color_resolve_name(doc, name);
    }
    /* Otherwise look up in resources/ColorSpace */
    if (resources) {
      const npdf_value *csd = npdf_value_dict_get_const(resources, "ColorSpace");
      npdf_value csd_owned;
      npdf_value_init(&csd_owned);
      csd = resolve_ref(&csd_owned, csd, doc);
      if (csd && csd->kind == NPDF_VALUE_DICT) {
        const npdf_value *entry = npdf_value_dict_get_const(csd, name);
        if (entry) {
          npdf_value scratch;
          npdf_value_init(&scratch);
          const npdf_value *r = resolve_ref(&scratch, entry, doc);
          npdf_color_space *out = resolve_inner(doc, r, resources, 0);
          npdf_value_destroy(&scratch);
          npdf_value_destroy(&csd_owned);
          return out;
        }
      }
      npdf_value_destroy(&csd_owned);
    }
    return NULL;
  }
  return resolve_inner(doc, cs_obj, resources, 0);
}

__unsafe void npdf_color_space_destroy(npdf_color_space *_Owned cs) {
  if (!cs) return;
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 16);
  if (!npdf_worklist_push(&work, (uintptr_t)cs)) {
    npdf_worklist_destroy(&work);
    free(_Take(cs->lookup));
    struct npdf_function *_Owned _Nullable tint = _Take(cs->tint);
    if (tint) npdf_function_destroy(tint);
    npdf_color_space *_Owned _Nullable children[3];
    children[0] = _Take(cs->indexed_base);
    children[1] = _Take(cs->alt);
    children[2] = _Take(cs->icc_alt);
    for (int i = 0; i < 3; ++i) {
      if (!children[i]) continue;
      free(_Take(children[i]->lookup));
      struct npdf_function *_Owned _Nullable ct = _Take(children[i]->tint);
      if (ct) npdf_function_destroy(ct);
      free(children[i]);
    }
    free(cs);
    return;
  }
  while (work.count) {
    npdf_color_space *cur = NULL;
    __unsafe { cur = __unsafe_forge_single(npdf_color_space *, (void *)npdf_worklist_pop(&work)); }
    npdf_color_space *_Owned _Nullable base = _Take(cur->indexed_base);
    if (base) (void)npdf_worklist_push(&work, (uintptr_t)base);
    npdf_color_space *_Owned _Nullable alt = _Take(cur->alt);
    if (alt) (void)npdf_worklist_push(&work, (uintptr_t)alt);
    npdf_color_space *_Owned _Nullable icc = _Take(cur->icc_alt);
    if (icc) (void)npdf_worklist_push(&work, (uintptr_t)icc);
    struct npdf_function *_Owned _Nullable tint = _Take(cur->tint);
    if (tint) npdf_function_destroy(tint);
    free(_Take(cur->lookup));
    free(cur);
  }
  npdf_worklist_destroy(&work);
}

/* ---- conversion ---- */

static void resolve_base_rgb(const npdf_color_space *cs,
                            const double *__counted_by(n) comps,
                            int n, double *r, double *g, double *b) {
  switch (cs->kind) {
    case NPDF_CS_ICCBASED:
      if (cs->profile) {
        __unsafe { npdf_color_profile_to_rgb(cs->profile, comps, n, r, g, b); }
      } else if (cs->icc_alt) {
        resolve_base_rgb(cs->icc_alt, comps, n, r, g, b);
      } else {
        gray_to_rgb(0, r, g, b);
      }
      break;
    case NPDF_CS_GRAY: gray_to_rgb(n > 0 ? comps[0] : 0, r, g, b); break;
    case NPDF_CS_RGB: {
      double rr = n > 0 ? comps[0] : 0, gg = n > 1 ? comps[1] : 0, bb = n > 2 ? comps[2] : 0;
      *r = rr < 0 ? 0 : (rr > 1 ? 1 : rr);
      *g = gg < 0 ? 0 : (gg > 1 ? 1 : gg);
      *b = bb < 0 ? 0 : (bb > 1 ? 1 : bb);
      break;
    }
    case NPDF_CS_CMYK: {
      double c = n > 0 ? comps[0] : 0, m = n > 1 ? comps[1] : 0,
             y = n > 2 ? comps[2] : 0, k = n > 3 ? comps[3] : 0;
      npdf_cmyk_to_rgb(c, m, y, k, r, g, b);
      break;
    }
    case NPDF_CS_CALGRAY: calgray_to_rgb(cs, n > 0 ? comps[0] : 0, r, g, b); break;
    case NPDF_CS_CALRGB:
      calrgb_to_rgb(cs, n > 0 ? comps[0] : 0, n > 1 ? comps[1] : 0,
                    n > 2 ? comps[2] : 0, r, g, b);
      break;
    case NPDF_CS_LAB:
      lab_to_rgb(cs, n > 0 ? comps[0] : 0, n > 1 ? comps[1] : 0,
                 n > 2 ? comps[2] : 0, r, g, b);
      break;
    default: gray_to_rgb(0, r, g, b); break;
  }
}

void npdf_color_to_rgb(const npdf_color_space *cs,
                       const double *__counted_by(n) comps, int n,
                       double *r, double *g, double *b) {
  if (!cs) { gray_to_rgb(0, r, g, b); return; }
  switch (cs->kind) {
    case NPDF_CS_INDEXED: {
      int idx = n > 0 ? (int)floor(comps[0] + 0.5) : 0;
      if (idx < 0) idx = 0;
      if (idx > cs->hival) idx = cs->hival;
      double bc[8];
      int bn = cs->base_n > 8 ? 8 : cs->base_n;
      for (int i = 0; i < bn; ++i) {
        size_t off = (size_t)idx * cs->base_n + i;
        bc[i] = (cs->lookup && off < cs->lookup_size)
                    ? cs->lookup[off] / 255.0
                    : 0.0;
      }
      if (cs->indexed_base && cs->indexed_base->kind == NPDF_CS_LAB && bn == 3) {
        const double *range = cs->indexed_base->lab_range;
        bc[0] *= 100;
        bc[1] = range[0] + bc[1] * (range[1] - range[0]);
        bc[2] = range[2] + bc[2] * (range[3] - range[2]);
      }
      if (cs->indexed_base)
        resolve_base_rgb(cs->indexed_base, bc, bn, r, g, b);
      else
        gray_to_rgb(bc[0], r, g, b);
      break;
    }
    case NPDF_CS_SEPARATION:
    case NPDF_CS_DEVICEN: {
      double out[8];
      int on = cs->alt ? cs->alt->n_comps : 3;
      for (int i = 0; i < 8; ++i) out[i] = 0;
      if (cs->tint && cs->alt) {
        double in[8];
        int inn = cs->n_comps > 8 ? 8 : cs->n_comps;
        for (int i = 0; i < inn; ++i) in[i] = n > i ? comps[i] : 0;
        npdf_function_eval_n(cs->tint, in, (size_t)inn, out, 8);
      } else {
        /* no tint: pass components through if alt matches, else black */
        for (int i = 0; i < on && i < n; ++i) out[i] = comps[i];
      }
      if (cs->alt) resolve_base_rgb(cs->alt, out, on, r, g, b);
      else gray_to_rgb(0, r, g, b);
      break;
    }
    case NPDF_CS_ICCBASED:
      resolve_base_rgb(cs, comps, n, r, g, b);
      break;
    case NPDF_CS_PATTERN:
      if (cs->alt) resolve_base_rgb(cs->alt, comps, n, r, g, b);
      else gray_to_rgb(0, r, g, b);
      break;
    default:
      resolve_base_rgb(cs, comps, n, r, g, b);
      break;
  }
}
