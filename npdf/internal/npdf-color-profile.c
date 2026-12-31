/* SPDX-License-Identifier: Apache-2.0
 * npdf-color-profile.c — see npdf-color-profile.h. Curves and tables stay in
 * the bytes of the profile; what is read of them was checked when loading.
 */
#include "npdf-color-profile.h"

#include <math.h>
#include <stdlib.h>

#define SIG(a, b, c, d) \
  ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

enum { STEPS = 4096 };
enum { CURVE_NONE = 0, CURVE_TABLE, CURVE_FORMULA };

typedef struct {
  int kind;
  int wide;       /* 16-bit entries */
  size_t at;      /* of the entries */
  uint32_t count; /* at least 2 */
  int type;       /* 0 to 4, see curve_value */
  double p[7];    /* g a b c d e f */
} curve;

/* first, [matrix, middle], grid, [middle, matrix], last */
typedef struct {
  int in, out;
  curve first[4], middle[3], last[4];
  int has_matrix; /* 1 after the grid, 2 before it */
  double matrix[12];
  int has_grid;
  int grid[4];
  size_t grid_at;
  int wide;
  int old_lab; /* 16-bit Lab of version 2: 100% is 0xFF00 */
} table;

struct npdf_color_profile {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
  int components;
  int lab; /* connection space: Lab, else XYZ */
  int has_table;
  table colors;
  curve tone[3];
  double matrix[9];
  size_t cell_count;
  float *_Owned _Nullable __counted_by_or_null(cell_count) cells; /* the grid of `colors`, in 0..1 */
  double black; /* luminance of the darkest color */
  /* Curves by even steps, as pow() is slow for pictures: sRGB by the square
   * root of the light, and the tones without a table. */
  float light[STEPS + 1];
  float tone_steps[3][STEPS + 1];
};

/* D50, the white of the connection space. */
static const double kWhite[3] = {0.9642, 1.0, 0.8249};

static double unit(double v) { return v > 0.0 ? (v < 1.0 ? v : 1.0) : 0.0; }

/* Zero outside of the data. */
static uint32_t byte_at(const npdf_color_profile *p, size_t at) {
  const uint8_t *_Nullable __bidi_indexable d = p->data;
  return d && at < p->size ? d[at] : 0;
}

static uint32_t u16_at(const npdf_color_profile *p, size_t at) {
  return byte_at(p, at) << 8 | byte_at(p, at + 1);
}

static uint32_t u32_at(const npdf_color_profile *p, size_t at) {
  return u16_at(p, at) << 16 | u16_at(p, at + 2);
}

static double fixed_at(const npdf_color_profile *p, size_t at) {
  const uint32_t v = u32_at(p, at);
  return (v < 0x80000000u ? (double)v : (double)v - 4294967296.0) / 65536.0;
}

static double sample_at(const npdf_color_profile *p, size_t at, size_t index, int wide) {
  return wide ? u16_at(p, at + index * 2) / 65535.0 : byte_at(p, at + index) / 255.0;
}

/* Whether `count` items of `item` bytes from `at` lie in the profile. */
static int fits(const npdf_color_profile *p, size_t at, size_t count, size_t item) {
  return at <= p->size && count <= (p->size - at) / item;
}

/* ------------------------------------------------------------- values */

static double power(double base, double exponent) {
  const double v = base > 0.0 ? pow(base, exponent) : 0.0;
  return isfinite(v) ? v : 0.0;
}

static double curve_value(const npdf_color_profile *p, const curve *c, double x) {
  x = unit(x);
  if (c->kind == CURVE_NONE) return x;
  if (c->kind == CURVE_TABLE) {
    const double pos = x * (double)(c->count - 1);
    size_t i = (size_t)pos;
    if (i > c->count - 2) i = c->count - 2;
    const double low = sample_at(p, c->at, i, c->wide);
    return low + (sample_at(p, c->at, i + 1, c->wide) - low) * (pos - (double)i);
  }
  const double line = c->p[1] * x + c->p[2];
  double y = 0.0;
  switch (c->type) {
    case 0: y = power(x, c->p[0]); break;
    case 1: y = power(line, c->p[0]); break;
    case 2: y = power(line, c->p[0]) + c->p[3]; break;
    case 3: y = x >= c->p[4] ? power(line, c->p[0]) : c->p[3] * x; break;
    default:
      y = x >= c->p[4] ? power(line, c->p[0]) + c->p[5] : c->p[3] * x + c->p[6];
      break;
  }
  return unit(y);
}

/* Between the nodes around `v`. The first component varies slowest. */
static void grid_value(const npdf_color_profile *p, const table *t, double v[4]) {
  size_t base = 0, step[4] = {0};
  double part[4] = {0};
  size_t stride = (size_t)t->out;
  for (int i = t->in - 1; i >= 0; --i) {
    const double pos = unit(v[i]) * (t->grid[i] - 1);
    int node = (int)pos;
    if (node > t->grid[i] - 2) node = t->grid[i] - 2;
    part[i] = pos - node;
    base += (size_t)node * stride;
    step[i] = stride;
    stride *= (size_t)t->grid[i];
  }
  /* Of the cell only the tetrahedron that holds the point: from its low corner
   * along the components in order of their share. The first of four components
   * is blended between two of these. */
  const float *_Nullable __bidi_indexable cells = t == &p->colors ? p->cells : NULL;
  const int lead = t->in > 3 ? t->in - 3 : 0;
  int order[3] = {lead, lead + 1, lead + 2};
  const int count = t->in - lead;
  for (int i = 1; i < count; ++i)
    for (int k = i; k > 0 && part[order[k]] > part[order[k - 1]]; --k) {
      const int swap = order[k];
      order[k] = order[k - 1];
      order[k - 1] = swap;
    }
  double sum[4] = {0};
  for (int side = 0; side <= lead; ++side) {
    const double share = lead ? (side ? part[0] : 1.0 - part[0]) : 1.0;
    size_t at = side ? base + step[0] : base;
    double before = 1.0;
    for (int i = 0; i <= count; ++i) {
      const double next = i < count ? part[order[i]] : 0.0;
      const double weight = share * (before - next);
      if (weight > 0.0) {
        for (int k = 0; k < t->out; ++k)
          sum[k] += weight * (cells ? (double)cells[at + (size_t)k]
                                    : sample_at(p, t->grid_at, at + (size_t)k, t->wide));
      }
      if (i < count) at += step[order[i]];
      before = next;
    }
  }
  for (int k = 0; k < 4; ++k) v[k] = sum[k];
}

static void apply_matrix(const table *t, double v[4]) {
  const double x = v[0], y = v[1], z = v[2];
  for (int i = 0; i < 3; ++i)
    v[i] = t->matrix[i * 3] * x + t->matrix[i * 3 + 1] * y + t->matrix[i * 3 + 2] * z +
           t->matrix[9 + i];
}

static void table_value(const npdf_color_profile *p, const table *t, double v[4]) {
  for (int i = 0; i < t->in; ++i) v[i] = curve_value(p, &t->first[i], v[i]);
  if (t->has_matrix == 2) {
    apply_matrix(t, v);
    for (int i = 0; i < 3; ++i) v[i] = curve_value(p, &t->middle[i], v[i]);
  }
  if (t->has_grid) grid_value(p, t, v);
  if (t->has_matrix == 1) {
    for (int i = 0; i < 3; ++i) v[i] = curve_value(p, &t->middle[i], v[i]);
    apply_matrix(t, v);
  }
  for (int i = 0; i < t->out; ++i) v[i] = curve_value(p, &t->last[i], v[i]);
}

static double lab_inverse(double t) {
  return t > 6.0 / 29.0 ? t * t * t : 3.0 * (6.0 / 29.0) * (6.0 / 29.0) * (t - 4.0 / 29.0);
}

/* `v` in 0..1. */
static double between(const float steps[STEPS + 1], double v) {
  const double pos = v * STEPS;
  int i = (int)pos;
  if (i > STEPS - 1) i = STEPS - 1;
  return steps[i] + (steps[i + 1] - steps[i]) * (pos - i);
}

static void to_xyz(const npdf_color_profile *p, const table *_Nullable t, const double in[4],
                   double xyz[3]) {
  double v[4] = {in[0], in[1], in[2], in[3]};
  if (!t) {
    for (int i = 0; i < p->components && i < 3; ++i)
      v[i] = p->tone[i].kind == CURVE_FORMULA ? between(p->tone_steps[i], unit(v[i]))
                                              : curve_value(p, &p->tone[i], v[i]);
    if (p->components == 1) {
      const double y = p->lab ? lab_inverse((v[0] * 100.0 + 16.0) / 116.0) : v[0];
      for (int i = 0; i < 3; ++i) xyz[i] = kWhite[i] * y;
      return;
    }
    for (int i = 0; i < 3; ++i)
      xyz[i] = p->matrix[i * 3] * v[0] + p->matrix[i * 3 + 1] * v[1] + p->matrix[i * 3 + 2] * v[2];
    return;
  }
  table_value(p, t, v);
  if (!p->lab) {
    for (int i = 0; i < 3; ++i) xyz[i] = v[i] * (1.0 + 32767.0 / 32768.0);
    return;
  }
  const double scale = t->old_lab ? 65535.0 / 65280.0 : 1.0;
  const double fy = (v[0] * scale * 100.0 + 16.0) / 116.0;
  xyz[0] = kWhite[0] * lab_inverse(fy + (v[1] * scale * 255.0 - 128.0) / 500.0);
  xyz[1] = kWhite[1] * lab_inverse(fy);
  xyz[2] = kWhite[2] * lab_inverse(fy - (v[2] * scale * 255.0 - 128.0) / 200.0);
}

static double srgb(const npdf_color_profile *p, double v) {
  if (!(v > 0.0)) return 0.0;
  if (v >= 1.0) return 1.0;
  if (v <= 0.0031308) return 12.92 * v;
  return between(p->light, sqrt(v));
}

void npdf_color_profile_to_rgb(const npdf_color_profile *p,
                               const double *__counted_by(count) components, int count,
                               double *r, double *g, double *b) {
  double in[4] = {0}, xyz[3] = {0};
  for (int i = 0; i < count && i < p->components; ++i) in[i] = unit(components[i]);
  to_xyz(p, p->has_table ? &p->colors : NULL, in, xyz);
  for (int i = 0; i < 3; ++i) xyz[i] = (xyz[i] - kWhite[i] * p->black) / (1.0 - p->black);
  if (p->components == 1) {
    *r = *g = *b = srgb(p, xyz[1]);
    return;
  }
  /* With the white point adapted from D50 to that of sRGB. */
  *r = srgb(p, 3.1338561 * xyz[0] - 1.6168667 * xyz[1] - 0.4906146 * xyz[2]);
  *g = srgb(p, -0.9787684 * xyz[0] + 1.9161415 * xyz[1] + 0.0334540 * xyz[2]);
  *b = srgb(p, 0.0719453 * xyz[0] - 0.2289914 * xyz[1] + 1.4052427 * xyz[2]);
}

/* ------------------------------------------------------------ loading */

static int find_tag(const npdf_color_profile *p, uint32_t name, size_t *at, size_t *size) {
  const uint32_t count = u32_at(p, 128);
  if (!fits(p, 132, count, 12)) return 0;
  for (size_t i = 0; i < count; ++i) {
    const size_t entry = 132 + i * 12;
    if (u32_at(p, entry) != name) continue;
    *at = u32_at(p, entry + 4);
    *size = u32_at(p, entry + 8);
    return *size >= 8 && fits(p, *at, *size, 1);
  }
  return 0;
}

/* Returns the bytes that the curve takes, 0 on failure. */
static size_t read_curve(const npdf_color_profile *p, size_t at, curve *c) {
  static const int params[5] = {1, 3, 4, 5, 7};
  const curve none = {0};
  *c = none;
  if (!fits(p, at, 12, 1)) return 0;
  if (u32_at(p, at) == SIG('c', 'u', 'r', 'v')) {
    const uint32_t count = u32_at(p, at + 8);
    if (!fits(p, at + 12, count, 2)) return 0;
    if (count == 1) {
      c->kind = CURVE_FORMULA;
      c->p[0] = u16_at(p, at + 12) / 256.0;
    } else if (count > 1) {
      c->kind = CURVE_TABLE;
      c->wide = 1;
      c->at = at + 12;
      c->count = count;
    }
    return 12 + (size_t)count * 2;
  }
  if (u32_at(p, at) != SIG('p', 'a', 'r', 'a')) return 0;
  const uint32_t type = u16_at(p, at + 8);
  if (type > 4 || !fits(p, at + 12, (size_t)params[type], 4)) return 0;
  c->kind = CURVE_FORMULA;
  c->type = (int)type;
  for (int i = 0; i < params[type]; ++i) c->p[i] = fixed_at(p, at + 12 + (size_t)i * 4);
  return 12 + (size_t)params[type] * 4;
}

/* Curves follow each other at multiples of 4 bytes. */
static int read_curves(const npdf_color_profile *p, size_t at,
                       curve *__counted_by(count) curves, int count) {
  for (int i = 0; i < count; ++i) {
    const size_t size = read_curve(p, at, &curves[i]);
    if (!size) return 0;
    at += (size + 3) / 4 * 4;
  }
  return 1;
}

/* The grid of the table at `at`, whose sizes are known. */
static int place_grid(const npdf_color_profile *p, table *t, size_t at, int wide,
                      size_t *_Nullable end) {
  size_t cells = (size_t)t->out;
  for (int i = 0; i < t->in; ++i) {
    if (t->grid[i] < 2) return 0;
    cells *= (size_t)t->grid[i]; /* at most 4 * 255^4 */
    if (cells > p->size) return 0;
  }
  const size_t item = wide ? 2 : 1;
  if (!fits(p, at, cells, item)) return 0;
  t->has_grid = 1;
  t->grid_at = at;
  t->wide = wide;
  if (end) *end = at + cells * item;
  return 1;
}

static void plain_curves(curve *__counted_by(channels) curves, int channels, size_t at,
                         uint32_t count, int wide) {
  for (int i = 0; i < channels; ++i) {
    curves[i].kind = CURVE_TABLE;
    curves[i].wide = wide;
    curves[i].at = at + (size_t)i * count * (wide ? 2 : 1);
    curves[i].count = count;
  }
}

/* A table from `in` to `out` channels: version 2 ('mft1', 'mft2') or 4 ('mAB '
 * to the connection space, 'mBA ' from it). */
static int read_table(const npdf_color_profile *p, uint32_t name, int in, int out, table *t) {
  const table none = {0};
  size_t at = 0, size = 0;
  *t = none;
  if (!find_tag(p, name, &at, &size) || size < 32 || (int)byte_at(p, at + 8) != in ||
      (int)byte_at(p, at + 9) != out)
    return 0;
  t->in = in;
  t->out = out;
  const uint32_t kind = u32_at(p, at);
  if (kind == SIG('m', 'f', 't', '1') || kind == SIG('m', 'f', 't', '2')) {
    const int wide = kind == SIG('m', 'f', 't', '2');
    const uint32_t before = wide ? u16_at(p, at + 48) : 256;
    const uint32_t after = wide ? u16_at(p, at + 50) : 256;
    const size_t item = wide ? 2 : 1, start = at + (wide ? 52 : 48);
    if (before < 2 || after < 2 || !fits(p, start, (size_t)in * before, item)) return 0;
    for (int i = 0; i < in; ++i) t->grid[i] = (int)byte_at(p, at + 10);
    plain_curves(t->first, in, start, before, wide);
    size_t end = 0;
    if (!place_grid(p, t, start + (size_t)in * before * item, wide, &end) ||
        !fits(p, end, (size_t)out * after, item))
      return 0;
    plain_curves(t->last, out, end, after, wide);
    t->old_lab = wide;
    return 1;
  }

  const int from = kind == SIG('m', 'B', 'A', ' ');
  if (!from && kind != SIG('m', 'A', 'B', ' ')) return 0;
  /* Offsets of: B curves, matrix, M curves, grid, A curves. */
  const size_t b = u32_at(p, at + 12), matrix = u32_at(p, at + 16), m = u32_at(p, at + 20),
               grid = u32_at(p, at + 24), a = u32_at(p, at + 28);
  if (!b || b > size || matrix > size || m > size || grid > size || a > size) return 0;
  if ((from ? in : out) != 3 || !read_curves(p, at + b, from ? t->first : t->last, 3)) return 0;
  if (m && !read_curves(p, at + m, t->middle, 3)) return 0;
  if (m || matrix) {
    t->has_matrix = from ? 2 : 1;
    t->matrix[0] = t->matrix[4] = t->matrix[8] = 1.0;
    if (matrix) {
      if (!fits(p, at + matrix, 12, 4)) return 0;
      for (int i = 0; i < 12; ++i) t->matrix[i] = fixed_at(p, at + matrix + (size_t)i * 4);
    }
  }
  if (!grid) return in == out;
  if (!fits(p, at + grid, 20, 1)) return 0;
  for (int i = 0; i < in; ++i) t->grid[i] = (int)byte_at(p, at + grid + (size_t)i);
  const uint32_t precision = byte_at(p, at + grid + 16);
  if ((precision != 1 && precision != 2) ||
      !place_grid(p, t, at + grid + 20, precision == 2, NULL))
    return 0;
  if (from) return !a || read_curves(p, at + a, t->last, out);
  return !a || read_curves(p, at + a, t->first, in);
}

static int read_tones(npdf_color_profile *p) {
  static const uint32_t tones[3] = {SIG('r', 'T', 'R', 'C'), SIG('g', 'T', 'R', 'C'),
                                    SIG('b', 'T', 'R', 'C')};
  static const uint32_t points[3] = {SIG('r', 'X', 'Y', 'Z'), SIG('g', 'X', 'Y', 'Z'),
                                     SIG('b', 'X', 'Y', 'Z')};
  size_t at = 0, size = 0;
  if (p->components == 1)
    return find_tag(p, SIG('k', 'T', 'R', 'C'), &at, &size) && read_curve(p, at, &p->tone[0]);
  if (p->components != 3 || p->lab) return 0;
  for (int i = 0; i < 3; ++i) {
    if (!find_tag(p, tones[i], &at, &size) || !read_curve(p, at, &p->tone[i])) return 0;
    if (!find_tag(p, points[i], &at, &size) || size < 20) return 0;
    for (int k = 0; k < 3; ++k) p->matrix[k * 3 + i] = fixed_at(p, at + 8 + (size_t)k * 4);
  }
  return 1;
}

/* The luminance that is to be black: that of the darkest color, or of the inks
 * that the profile prints black with rather than of all that there is of each. */
static double black_level(const npdf_color_profile *p) {
  double in[4] = {0}, xyz[3] = {0};
  table there, back;
  int known = 0;
  if (p->components == 4) {
    for (int i = 0; i < 4; ++i) in[i] = 1.0;
    if (p->lab && read_table(p, SIG('B', '2', 'A', '0'), 3, 4, &there)) {
      const double middle = there.old_lab ? 32768.0 / 65535.0 : 128.0 / 255.0;
      in[0] = 0.0;
      in[1] = in[2] = middle;
      table_value(p, &there, in);
      if (read_table(p, SIG('A', '2', 'B', '0'), 4, 3, &back)) {
        to_xyz(p, &back, in, xyz);
        known = 1;
      }
    }
  }
  if (!known) to_xyz(p, p->has_table ? &p->colors : NULL, in, xyz);
  return xyz[1] > 0.0 && xyz[1] < 0.18 ? xyz[1] : 0.0;
}

/* Whether colors look the same without the profile. */
static int changes_nothing(const npdf_color_profile *p) {
  const int steps = p->components == 1 ? 17 : 5;
  const int total = p->components == 1 ? steps : steps * steps * steps;
  for (int i = 0; i < total; ++i) {
    double in[3] = {i % steps / (double)(steps - 1), i / steps % steps / (double)(steps - 1),
                    i / steps / steps / (double)(steps - 1)};
    double out[3];
    if (p->components == 1) in[1] = in[2] = in[0];
    npdf_color_profile_to_rgb(p, in, 3, &out[0], &out[1], &out[2]);
    for (int k = 0; k < 3; ++k)
      if (!(fabs(out[k] - in[k]) <= 3.0 / 255.0)) return 0;
  }
  return 1;
}

static int unpack_grid(npdf_color_profile *p) {
  size_t count = (size_t)p->colors.out;
  for (int i = 0; i < p->colors.in; ++i) count *= (size_t)p->colors.grid[i];
  float *_Owned _Nullable cells = calloc(count, sizeof(float));
  if (!cells) return 0;
  for (size_t i = 0; i < count; ++i)
    cells[i] = (float)sample_at(p, p->colors.grid_at, i, p->colors.wide);
  free(_Take(p->cells));
  _Set(p->cells, p->cell_count, cells, count);
  return 1;
}

static int read_profile(npdf_color_profile *p) {
  const uint32_t space = u32_at(p, 16), connection = u32_at(p, 20);
  const int components = space == SIG('G', 'R', 'A', 'Y')   ? 1
                         : space == SIG('R', 'G', 'B', ' ') ? 3
                         : space == SIG('C', 'M', 'Y', 'K') ? 4
                                                            : 0;
  if (components != p->components) return 0;
  p->lab = connection == SIG('L', 'a', 'b', ' ');
  if (!p->lab && connection != SIG('X', 'Y', 'Z', ' ')) return 0;
  /* Relative to the white of the paper, or else as pictures are shown. */
  p->has_table = read_table(p, SIG('A', '2', 'B', '1'), components, 3, &p->colors) ||
                 read_table(p, SIG('A', '2', 'B', '0'), components, 3, &p->colors);
  if (!p->has_table && !read_tones(p)) return 0;
  for (int i = 0; i <= STEPS; ++i) {
    const double v = i / (double)STEPS;
    p->light[i] = (float)(1.055 * pow(v, 2.0 / 2.4) - 0.055);
    for (int k = 0; k < 3; ++k) p->tone_steps[k][i] = (float)curve_value(p, &p->tone[k], v);
  }
  if (p->has_table && p->colors.has_grid && !unpack_grid(p)) return 0;
  p->black = black_level(p);
  return components == 4 || !changes_nothing(p);
}

npdf_color_profile *_Owned _Nullable npdf_color_profile_load(
    const uint8_t *__counted_by(size) data, size_t size, int components) {
  if (size < 132 || size > (size_t)64 << 20) return NULL;
  npdf_color_profile *_Owned _Nullable p = calloc(1, sizeof(npdf_color_profile));
  if (!p) return NULL;
  uint8_t *_Owned _Nullable copy = malloc(size);
  if (!copy) {
    free(p);
    return NULL;
  }
  npdf_memcpy_bytes(copy, data, size);
  p->size = size;
  p->data = copy;
  p->components = components;
  if (!read_profile(p)) {
    npdf_color_profile_destroy(p);
    return NULL;
  }
  return p;
}

void npdf_color_profile_destroy(npdf_color_profile *_Owned _Nullable profile) {
  if (!profile) return;
  free(_Take(profile->data));
  free(_Take(profile->cells));
  free(profile);
}
