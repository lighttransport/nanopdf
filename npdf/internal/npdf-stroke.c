/* SPDX-License-Identifier: Apache-2.0
 * npdf-stroke — stroke outlines and antialiased coverage
 */
#include "npdf-stroke.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Pixel rows are sampled at most this many times; coverage along a row is exact. */
#define NPDF_SUBROWS 20
/* Most pixels do with every fifth of them: the middle one of each group. */
#define NPDF_SUBROW_STEP 5
#define NPDF_OUTLINE_MAX_EDGES ((size_t)2000000)
#define NPDF_OUTLINE_MAX_DASHES ((size_t)100000)
/* Coordinates beyond this are damage, not drawing. */
#define NPDF_COORD_MAX 1e12
#define NPDF_ARC_MAX 34
/* From this many crossings on, a row is worth sorting by pixel first. */
#define NPDF_MANY_CROSSINGS 64
/* Pixels are cut into this many cells where lines are thinner apart than that. */
#define NPDF_FINE_CELLS 8

void npdf_outline_destroy(npdf_outline *_Empties o) {
  free(_Take(o->edges));
  o->cap = 0;
  o->edges = NULL;
  free(_Take(o->active));
  o->active_cap = 0;
  o->active = NULL;
  free(_Take(o->starts));
  o->starts_cap = 0;
  o->starts = NULL;
  free(_Take(o->sorted));
  o->sorted_cap = 0;
  o->sorted = NULL;
  free(_Take(o->cells));
  o->cells_cap = 0;
  o->cells = NULL;
  free(_Take(o->coverage));
  o->coverage_cap = 0;
  o->coverage = NULL;
  o->count = 0;
}

/* ------------------------------------------------------------------ */
/* polygons                                                            */
/* ------------------------------------------------------------------ */

static int npdf_outline_reserve(npdf_outline *o, size_t more) {
  if (o->failed) return 0;
  size_t need = o->count + more;
  if (need <= o->cap) return 1;
  size_t cap = o->cap ? o->cap * 2 : 64;
  while (cap < need) cap *= 2;
  npdf_outline_edge *_Owned _Nullable grown = NULL;
  if (need <= NPDF_OUTLINE_MAX_EDGES)
    grown = (npdf_outline_edge *)calloc(cap, sizeof(npdf_outline_edge));
  if (!grown) {
    o->failed = 1;
    return 0;
  }
  if (o->edges) {
    for (size_t i = 0; i < o->count && i < o->cap; ++i) grown[i] = o->edges[i];
    free(_Take(o->edges));
  }
  o->cap = cap;
  o->edges = grown;
  return 1;
}

static double npdf_sample_y(int row) { return (row + 0.5) / NPDF_SUBROWS; }

/* Add the sides of a polygon; `sign` -1 turns it around. */
static void npdf_outline_edges(npdf_outline *o,
                               const npdf_pt *__counted_by(n) pts, size_t n,
                               int sign) {
  if (!npdf_outline_reserve(o, n)) return;
  npdf_outline_edge *_Nullable __bidi_indexable edges = o->edges;
  if (!edges) return;
  for (size_t i = 0; i < n; ++i) {
    npdf_pt a = pts[i], b = pts[i + 1 < n ? i + 1 : 0];
    int dir = sign;
    if (a.y == b.y) continue;
    if (a.y > b.y) {
      npdf_pt t = a;
      a = b;
      b = t;
      dir = -dir;
    }
    if (b.y <= 0 || a.y >= o->h) continue;
    /* Keep only what crosses the middle of a sample row. */
    const int row = a.y > 0 ? (int)ceil(a.y * NPDF_SUBROWS - 0.5) : 0;
    if (b.y <= npdf_sample_y(row) || npdf_sample_y(row) >= o->h) continue;
    if (o->count == 0 || row < o->first) o->first = row;
    if (o->count == 0 || row > o->last) o->last = row;
    npdf_outline_edge *e = &edges[o->count++];
    e->next = row; /* until the rows are known */
    e->y0 = a.y;
    e->y1 = b.y;
    e->x0 = a.x;
    e->slope = (b.x - a.x) / (b.y - a.y);
    e->dir = dir;
  }
}

/* Add a convex polygon, turned so that all of them wind alike. */
static void npdf_outline_polygon(npdf_outline *o,
                                 const npdf_pt *__counted_by(n) pts, size_t n) {
  if (n < 3) return;
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  double area = 0;
  for (size_t i = 0; i < n; ++i) {
    const npdf_pt a = pts[i], b = pts[i + 1 < n ? i + 1 : 0];
    if (!(fabs(a.x) < NPDF_COORD_MAX && fabs(a.y) < NPDF_COORD_MAX)) return;
    x0 = fmin(x0, a.x);
    x1 = fmax(x1, a.x);
    y0 = fmin(y0, a.y);
    y1 = fmax(y1, a.y);
    area += (a.x - pts[0].x) * (b.y - pts[0].y) -
            (b.x - pts[0].x) * (a.y - pts[0].y);
  }
  if (area == 0 || x1 <= 0 || y1 <= 0 || x0 >= o->w || y0 >= o->h) return;
  npdf_outline_edges(o, pts, n, area > 0 ? 1 : -1);
}

void npdf_outline_fill(npdf_outline *o, const npdf_pt *__counted_by(n) pts,
                       size_t n) {
  if (n < 3) return;
  double x0 = INFINITY, y0 = INFINITY, y1 = -INFINITY;
  for (size_t i = 0; i < n; ++i) {
    if (!(fabs(pts[i].x) < NPDF_COORD_MAX && fabs(pts[i].y) < NPDF_COORD_MAX))
      return;
    x0 = fmin(x0, pts[i].x);
    y0 = fmin(y0, pts[i].y);
    y1 = fmax(y1, pts[i].y);
  }
  if (x0 >= o->w || y0 >= o->h || y1 <= 0) return;
  npdf_outline_edges(o, pts, n, 1);
}

/* ------------------------------------------------------------------ */
/* strokes                                                             */
/* ------------------------------------------------------------------ */

/* Strokes are laid out in pen space, where the pen is a circle of diameter 1;
 * `p` takes it to device space and `q` back (column order, like npdf_pen.m). */
typedef struct {
  double p[4], q[4];
  int cap, join;
  double miter_limit;
  double reach; /* device distance from the line that a stroke can cover */
  int half_turn; /* polygon corners for half a circle */
} npdf_nib;

static npdf_pt npdf_apply(const double m[4], double x, double y) {
  npdf_pt r = {m[0] * x + m[2] * y, m[1] * x + m[3] * y};
  return r;
}

static npdf_pt npdf_offset(const npdf_nib *nib, npdf_pt at, double x, double y) {
  npdf_pt d = npdf_apply(nib->p, x, y);
  d.x += at.x;
  d.y += at.y;
  return d;
}

/* The ellipse a round pen makes in device space, at least a pixel thick. */
static int npdf_nib_init(npdf_nib *nib, const npdf_pen *pen) {
  double a = pen->m[0] * pen->width, b = pen->m[1] * pen->width;
  double c = pen->m[2] * pen->width, d = pen->m[3] * pen->width;
  /* Main axes: eigenvectors of the symmetric matrix P * P^T. */
  double xx = a * a + c * c, xy = a * b + c * d, yy = b * b + d * d;
  double angle = 0.5 * atan2(2 * xy, xx - yy);
  double mid = 0.5 * (xx + yy), spread = hypot(0.5 * (xx - yy), xy);
  const double least = pen->hairline ? 0.01 : 1.0;
  double major = fmax(least, sqrt(mid + spread));
  double minor = fmax(least, sqrt(fmax(0.0, mid - spread)));
  if (!(major < NPDF_COORD_MAX)) return 0;
  double cs = cos(angle), sn = sin(angle);
  nib->p[0] = cs * major;
  nib->p[1] = sn * major;
  nib->p[2] = -sn * minor;
  nib->p[3] = cs * minor;
  nib->q[0] = cs / major;
  nib->q[1] = -sn / minor;
  nib->q[2] = sn / major;
  nib->q[3] = cs / minor;
  nib->cap = pen->cap;
  nib->join = pen->join;
  nib->miter_limit = pen->miter_limit >= 1 ? pen->miter_limit : 1;
  nib->reach = major * fmax(1.0, 0.5 * nib->miter_limit) + 2;
  /* Corners stay within a tenth of a pixel of the circle. */
  double step = 2 * acos(1 - fmin(0.5, 0.2 / major));
  nib->half_turn = (int)fmin(32.0, fmax(4.0, ceil(3.14159265358979323846 / step)));
  return 1;
}

/* A pie slice around `at`, from offset (x, y) turning by `angle`. */
static void npdf_stroke_slice(npdf_outline *o, const npdf_nib *nib, npdf_pt at,
                              double x, double y, double angle) {
  npdf_pt pts[NPDF_ARC_MAX];
  int steps = (int)ceil(fabs(angle) / 3.14159265358979323846 * nib->half_turn);
  if (steps < 1) steps = 1;
  if (steps > NPDF_ARC_MAX - 2) steps = NPDF_ARC_MAX - 2;
  size_t n = 0;
  pts[n++] = at;
  for (int i = 0; i <= steps; ++i) {
    double t = angle * i / steps, cs = cos(t), sn = sin(t);
    pts[n++] = npdf_offset(nib, at, x * cs - y * sn, x * sn + y * cs);
  }
  npdf_outline_polygon(o, pts, n);
}

/* `t` is the unit direction, in pen space, in which the line ends. */
static void npdf_stroke_cap(npdf_outline *o, const npdf_nib *nib, npdf_pt at,
                            npdf_pt t) {
  double nx = -0.5 * t.y, ny = 0.5 * t.x;
  if (nib->cap == NPDF_CAP_ROUND) {
    npdf_stroke_slice(o, nib, at, nx, ny, -3.14159265358979323846);
  } else if (nib->cap == NPDF_CAP_SQUARE) {
    npdf_pt quad[4] = {npdf_offset(nib, at, nx, ny),
                       npdf_offset(nib, at, nx + 0.5 * t.x, ny + 0.5 * t.y),
                       npdf_offset(nib, at, -nx + 0.5 * t.x, -ny + 0.5 * t.y),
                       npdf_offset(nib, at, -nx, -ny)};
    npdf_outline_polygon(o, quad, 4);
  }
}

static void npdf_stroke_join(npdf_outline *o, const npdf_nib *nib, npdf_pt at,
                             npdf_pt t0, npdf_pt t1) {
  double cross = t0.x * t1.y - t0.y * t1.x;
  double dot = t0.x * t1.x + t0.y * t1.y;
  if (fabs(cross) < 1e-9 && dot > 0) return;
  double side = cross > 0 ? 0.5 : -0.5; /* the outside of the bend */
  double x0 = side * t0.y, y0 = -side * t0.x;
  double x1 = side * t1.y, y1 = -side * t1.x;
  if (nib->join == NPDF_JOIN_ROUND) {
    double turn = atan2(fabs(cross), dot);
    npdf_stroke_slice(o, nib, at, x0, y0, cross > 0 ? turn : -turn);
    return;
  }
  npdf_pt pts[4] = {at, npdf_offset(nib, at, x0, y0),
                    npdf_offset(nib, at, x1, y1), at};
  /* Miter length over line width, squared, is 2 / (1 + dot). */
  if (nib->join == NPDF_JOIN_MITER && 1 + dot > 1e-9 &&
      2 <= nib->miter_limit * nib->miter_limit * (1 + dot)) {
    pts[3] = pts[2];
    pts[2] = npdf_offset(nib, at, (x0 + x1) / (1 + dot), (y0 + y1) / (1 + dot));
    npdf_outline_polygon(o, pts, 4);
  } else {
    npdf_outline_polygon(o, pts, 3);
  }
}

/* Unit direction from a to b in pen space; 0 when they coincide. */
static int npdf_direction(const npdf_nib *nib, npdf_pt a, npdf_pt b,
                          npdf_pt *out) {
  npdf_pt d = npdf_apply(nib->q, b.x - a.x, b.y - a.y);
  double len = hypot(d.x, d.y);
  if (!(len > 1e-9 && len < NPDF_COORD_MAX * 4)) return 0;
  out->x = d.x / len;
  out->y = d.y / len;
  return 1;
}

/* `along` orients the square that a line without length becomes. */
static void npdf_stroke_solid(npdf_outline *o, const npdf_nib *nib,
                              const npdf_pt *__counted_by(n) pts, size_t n,
                              int closed, npdf_pt along) {
  if (n == 0 || (n == 1 && !closed)) return;
  npdf_pt last = pts[0], first = {0, 0}, prev = {0, 0};
  int have = 0;
  size_t segments = closed ? n : n - 1;
  for (size_t i = 0; i < segments && !o->failed; ++i) {
    npdf_pt b = pts[i + 1 < n ? i + 1 : 0], t;
    if (!npdf_direction(nib, last, b, &t)) continue;
    double nx = -0.5 * t.y, ny = 0.5 * t.x;
    npdf_pt quad[4] = {npdf_offset(nib, last, nx, ny), npdf_offset(nib, b, nx, ny),
                       npdf_offset(nib, b, -nx, -ny),
                       npdf_offset(nib, last, -nx, -ny)};
    npdf_outline_polygon(o, quad, 4);
    if (have)
      npdf_stroke_join(o, nib, last, prev, t);
    else
      first = t;
    have = 1;
    prev = t;
    last = b;
  }
  if (!have) { /* a dot, unless caps are butt */
    npdf_pt back = {-along.x, -along.y};
    npdf_stroke_cap(o, nib, pts[0], along);
    npdf_stroke_cap(o, nib, pts[0], back);
  } else if (closed) {
    npdf_stroke_join(o, nib, last, prev, first);
  } else {
    npdf_pt back = {-first.x, -first.y};
    npdf_stroke_cap(o, nib, pts[0], back);
    npdf_stroke_cap(o, nib, last, prev);
  }
}

/* ------------------------------------------------------------------ */
/* dashes                                                              */
/* ------------------------------------------------------------------ */

void npdf_pen_set_dash(npdf_pen *pen, const double *__counted_by(n) lengths,
                       size_t n, double phase) {
  double total = 0;
  pen->dash_count = 0;
  pen->dash_phase = 0;
  size_t count = n % 2 ? 2 * n : n;
  if (n == 0 || count > NPDF_DASH_MAX || !isfinite(phase)) return;
  for (size_t i = 0; i < count; ++i) {
    double v = lengths[i % n];
    if (!(v >= 0 && v < NPDF_COORD_MAX)) return;
    pen->dash[i] = v;
    total += v;
  }
  if (!(total > 0)) return;
  phase = fmod(phase, total);
  pen->dash_phase = phase < 0 ? phase + total : phase;
  pen->dash_count = (int)count;
}

typedef struct {
  int index;   /* even: on */
  double left; /* of this dash, in user space */
} npdf_dash_state;

static void npdf_dash_next(const npdf_pen *pen, npdf_dash_state *s) {
  s->index = s->index + 1 < pen->dash_count ? s->index + 1 : 0;
  s->left = pen->dash[s->index];
}

/* Move on by `len`, less than one period. */
static void npdf_dash_skip(const npdf_pen *pen, npdf_dash_state *s, double len) {
  for (int i = 0; i <= 2 * pen->dash_count && len > 0 && len >= s->left; ++i) {
    len -= s->left;
    npdf_dash_next(pen, s);
  }
  s->left = fmax(0.0, s->left - len);
}

/* The part of a segment, as fractions, that can show within `margin`. */
static int npdf_visible_part(const npdf_outline *o, npdf_pt a, npdf_pt b,
                             double margin, double *from, double *to) {
  const double start[2] = {a.x, a.y}, delta[2] = {b.x - a.x, b.y - a.y};
  const double size[2] = {o->w, o->h};
  *from = 0;
  *to = 1;
  for (int i = 0; i < 2; ++i) {
    double lo = -margin - start[i], hi = size[i] + margin - start[i];
    if (delta[i] == 0) {
      if (lo > 0 || hi < 0) return 0;
      continue;
    }
    double t0 = lo / delta[i], t1 = hi / delta[i];
    *from = fmax(*from, fmin(t0, t1));
    *to = fmin(*to, fmax(t0, t1));
  }
  return *from < *to;
}

typedef struct {
  size_t cap;
  npdf_pt *_Owned _Nullable __counted_by_or_null(cap) pts;
  size_t count;
} npdf_polyline;

static int npdf_polyline_add(npdf_polyline *l, npdf_pt p) {
  if (l->count >= l->cap || !l->pts) {
    size_t cap = l->cap ? l->cap * 2 : 32;
    npdf_pt *_Owned _Nullable grown = (npdf_pt *)calloc(cap, sizeof(npdf_pt));
    if (!grown) return 0;
    if (l->pts) {
      for (size_t i = 0; i < l->count && i < l->cap; ++i) grown[i] = l->pts[i];
      free(_Take(l->pts));
    }
    l->cap = cap;
    l->pts = grown;
  }
  if (!l->pts || l->count >= l->cap) return 0;
  l->pts[l->count++] = p;
  return 1;
}

static void npdf_dash_flush(npdf_outline *o, const npdf_nib *nib,
                            npdf_polyline *l, npdf_pt along) {
  const npdf_pt *_Nullable __bidi_indexable pts = l->pts;
  if (pts && l->count > 1) npdf_stroke_solid(o, nib, pts, l->count, 0, along);
  l->count = 0;
}

static npdf_pt npdf_between(npdf_pt a, npdf_pt b, double t) {
  npdf_pt r = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
  return r;
}

/* Returns 0 if the pattern cannot be drawn and the line should be solid. */
static int npdf_stroke_dashed(npdf_outline *o, const npdf_nib *nib,
                              const npdf_pt *__counted_by(n) pts, size_t n,
                              int closed, const npdf_pen *pen) {
  double det = pen->m[0] * pen->m[3] - pen->m[1] * pen->m[2];
  double total = 0;
  for (int i = 0; i < pen->dash_count; ++i) total += pen->dash[i];
  /* Too fine to tell from a line: a period of under a tenth of a pixel. */
  if (!(fabs(det) > 1e-18) || !(total * sqrt(fabs(det)) > 0.1)) return 0;
  const double inverse[4] = {pen->m[3] / det, -pen->m[1] / det,
                             -pen->m[2] / det, pen->m[0] / det};
  npdf_dash_state s = {0, pen->dash[0]};
  npdf_dash_skip(pen, &s, pen->dash_phase);
  npdf_polyline line = {0};
  npdf_pt along = {1, 0};
  int ok = 1;
  size_t segments = closed ? n : n - 1;
  for (size_t i = 0; i < segments && ok && !o->failed; ++i) {
    npdf_pt a = pts[i], b = pts[i + 1 < n ? i + 1 : 0];
    npdf_pt user = npdf_apply(inverse, b.x - a.x, b.y - a.y);
    double len = hypot(user.x, user.y), from = 0, to = 1;
    if (!(len > 0) || !npdf_direction(nib, a, b, &along)) continue;
    if (!(len < NPDF_COORD_MAX * NPDF_COORD_MAX)) continue;
    if (!npdf_visible_part(o, a, b, nib->reach, &from, &to)) {
      npdf_dash_flush(o, nib, &line, along);
      npdf_dash_skip(pen, &s, fmod(len, total));
      continue;
    }
    double at = from * len, end = to * len;
    if (from > 0) {
      npdf_dash_flush(o, nib, &line, along);
      npdf_dash_skip(pen, &s, fmod(at, total));
    }
    if (s.index % 2 == 0 && line.count == 0)
      ok = npdf_polyline_add(&line, npdf_between(a, b, from));
    while (ok && !o->failed && at + s.left <= end) {
      double before = at;
      int zero = s.left == 0;
      at += s.left;
      npdf_pt here = npdf_between(a, b, at / len);
      if (s.index % 2 == 0) {
        ok = npdf_polyline_add(&line, here);
        npdf_dash_flush(o, nib, &line, along);
      }
      npdf_dash_next(pen, &s);
      if (s.index % 2 == 0) ok = ok && npdf_polyline_add(&line, here);
      if (at == before && !zero) ok = 0; /* lost in rounding */
      if (++o->dashes > NPDF_OUTLINE_MAX_DASHES) ok = 0;
    }
    s.left = fmax(0.0, s.left - (end - at));
    if (ok && s.index % 2 == 0)
      ok = npdf_polyline_add(&line, npdf_between(a, b, to));
    if (to < 1) {
      npdf_dash_flush(o, nib, &line, along);
      npdf_dash_skip(pen, &s, fmod(len - end, total));
    }
  }
  npdf_dash_flush(o, nib, &line, along);
  free(_Take(line.pts));
  line.cap = 0;
  line.pts = NULL;
  return ok && !o->failed;
}

/* ------------------------------------------------------------------ */
/* stroke adjustment                                                   */
/* ------------------------------------------------------------------ */

/* Center of a line `width` (whole) pixels thick whose sides lie between
 * pixels, close to `v`. */
static double npdf_snap(double v, double width) {
  return floor(v - 0.5 * width + 0.5) + 0.5 * width;
}

/* Rules and boxes: give all lines whole pixels, so that equal lines look
 * equal. Returns 0, leaving `out` unusable, if this does not apply. */
static int npdf_stroke_adjust(const npdf_pt *__counted_by(n) pts, size_t n,
                              int closed, const npdf_pen *pen,
                              npdf_pen *snapped, npdf_polyline *out) {
  double sx, sy;
  const double eps = 1e-3;
  if (pen->unsnapped || n < 2 || n > 64) return 0;
  double big = fabs(pen->m[0]) + fabs(pen->m[1]) + fabs(pen->m[2]) + fabs(pen->m[3]);
  if (fabs(pen->m[1]) + fabs(pen->m[2]) < 1e-6 * big) {
    sx = fabs(pen->m[0]);
    sy = fabs(pen->m[3]);
  } else if (fabs(pen->m[0]) + fabs(pen->m[3]) < 1e-6 * big) {
    sx = fabs(pen->m[2]);
    sy = fabs(pen->m[1]);
  } else {
    return 0;
  }
  double wx = fmax(1.0, floor(sx * pen->width + 0.5));
  double wy = fmax(1.0, floor(sy * pen->width + 0.5));
  size_t segments = closed ? n : n - 1;
  for (size_t i = 0; i < segments; ++i) {
    const npdf_pt a = pts[i], b = pts[i + 1 < n ? i + 1 : 0];
    if (!(fabs(a.x) < 1e9 && fabs(a.y) < 1e9 && fabs(b.x) < 1e9 && fabs(b.y) < 1e9))
      return 0;
    if (fabs(a.x - b.x) > eps && fabs(a.y - b.y) > eps) return 0;
  }
  for (size_t i = 0; i < n; ++i) {
    npdf_pt p = pts[i];
    int vertical = 0, horizontal = 0;
    for (int side = 0; side < 2; ++side) {
      if (!closed && (side ? i + 1 == n : i == 0)) continue;
      const npdf_pt other = pts[side ? (i + 1 < n ? i + 1 : 0) : (i ? i - 1 : n - 1)];
      if (fabs(p.y - other.y) > eps) vertical = 1;
      if (fabs(p.x - other.x) > eps) horizontal = 1;
    }
    /* The repeated first point of an explicitly closed box */
    if (n > 2 && (i == 0 || i + 1 == n) && fabs(pts[0].x - pts[n - 1].x) <= eps &&
        fabs(pts[0].y - pts[n - 1].y) <= eps) {
      const npdf_pt around[2] = {pts[1], pts[n - 2]};
      for (int k = 0; k < 2; ++k) {
        if (fabs(p.y - around[k].y) > eps) vertical = 1;
        if (fabs(p.x - around[k].x) > eps) horizontal = 1;
      }
    }
    if (vertical) p.x = npdf_snap(p.x, wx);
    if (horizontal) p.y = npdf_snap(p.y, wy);
    if (!npdf_polyline_add(out, p)) return 0;
  }
  *snapped = *pen;
  snapped->width = 1;
  snapped->m[0] = wx;
  snapped->m[1] = 0;
  snapped->m[2] = 0;
  snapped->m[3] = wy;
  return 1;
}

static void npdf_stroke_with(npdf_outline *o, const npdf_nib *nib,
                             const npdf_pt *__counted_by(n) pts, size_t n,
                             int closed, const npdf_pen *pen) {
  const npdf_pt along = {1, 0};
  if (pen->dash_count > 0 && n > 1) {
    size_t count = o->count;
    int failed = o->failed;
    if (npdf_stroke_dashed(o, nib, pts, n, closed, pen)) return;
    o->count = count;
    o->failed = failed;
  }
  npdf_stroke_solid(o, nib, pts, n, closed, along);
}

void npdf_outline_stroke(npdf_outline *o, const npdf_pt *__counted_by(n) pts,
                         size_t n, int closed, const npdf_pen *pen) {
  npdf_nib nib;
  npdf_pen snapped;
  npdf_polyline line = {0};
  npdf_pen use = *pen;
  use.width = fabs(use.width);
  if (n == 0) return;
  if (npdf_stroke_adjust(pts, n, closed, &use, &snapped, &line)) {
    const npdf_pt *_Nullable __bidi_indexable moved = line.pts;
    /* The pen comes from `snapped`, dash lengths from `use`. */
    if (moved && npdf_nib_init(&nib, &snapped))
      npdf_stroke_with(o, &nib, moved, line.count, closed, &use);
  } else if (npdf_nib_init(&nib, &use)) {
    npdf_stroke_with(o, &nib, pts, n, closed, &use);
  }
  free(_Take(line.pts));
  line.cap = 0;
  line.pts = NULL;
}

/* ------------------------------------------------------------------ */
/* coverage                                                            */
/* ------------------------------------------------------------------ */

/* Sort a row's crossings. They mostly keep the order of the row before, which
 * insertion makes use of; dense drawings can mix many new ones in. */
static void npdf_sort_crossings(npdf_crossing *__counted_by(n) c, size_t n) {
  size_t moves = 8 * n + 64;
  for (size_t i = 1; i < n; ++i) {
    npdf_crossing v = c[i];
    size_t j = i;
    for (; j > 0 && c[j - 1].x > v.x && moves > 0; --j, --moves) c[j] = c[j - 1];
    c[j] = v;
    if (moves == 0) {
      for (size_t gap = n / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < n; ++i) {
          npdf_crossing v = c[i];
          size_t j = i;
          while (j >= gap && c[j - gap].x > v.x) {
            c[j] = c[j - gap];
            j -= gap;
          }
          c[j] = v;
        }
      }
      return;
    }
  }
}

int npdf_outline_begin(npdf_outline *o, int *y0, int *y1) {
  npdf_outline_edge *_Nullable __bidi_indexable edges = o->edges;
  if (!edges || o->count == 0 || !(o->w >= 1 && o->h >= 1)) return 0;
  size_t width = (size_t)o->w + 2;
  if (o->coverage_cap < width) {
    double *_Owned _Nullable coverage = (double *)calloc(width, sizeof(double));
    if (!coverage) return 0;
    free(_Take(o->coverage));
    o->coverage_cap = width;
    o->coverage = coverage;
    o->dirty0 = o->dirty1 = 0;
  }
  if (o->active_cap < o->count) {
    npdf_crossing *_Owned _Nullable active =
        (npdf_crossing *)calloc(o->count, sizeof(npdf_crossing));
    if (!active) return 0;
    free(_Take(o->active));
    o->active_cap = o->count;
    o->active = active;
  }
  /* Chain up the edges that start in the same row. */
  const size_t rows = (size_t)(o->last - o->first) + 1;
  int32_t *_Owned _Nullable fresh = (int32_t *)malloc(rows * sizeof(int32_t));
  if (!fresh) return 0;
  free(_Take(o->starts));
  o->starts_cap = rows;
  o->starts = fresh;
  int32_t *_Nullable __bidi_indexable starts = o->starts;
  if (!starts) return 0;
  for (size_t i = 0; i < rows; ++i) starts[i] = -1;
  double bottom = 0;
  for (size_t i = o->count; i-- > 0;) {
    const size_t row = (size_t)(edges[i].next - o->first);
    edges[i].next = starts[row];
    starts[row] = (int32_t)i;
    bottom = fmax(bottom, edges[i].y1);
  }
  *y0 = o->first / NPDF_SUBROWS;
  *y1 = (int)ceil(fmin(o->h, bottom));
  o->waiting = o->count;
  o->reached = o->first;
  o->active_count = 0;
  o->count = 0; /* the chains took the place of what adding edges needs */
  return *y0 < *y1;
}

/* Paint [from, to) in a sample row. sum[] holds differences: what is right of
 * `from`, less what is right of `to`. */
static void npdf_outline_span(double *__bidi_indexable sum, double from, double to,
                              int *lo, int *hi) {
  int a = (int)from, b = (int)to;
  sum[a] += a + 1 - from;
  sum[a + 1] += from - a;
  sum[b] -= b + 1 - to;
  sum[b + 1] -= to - b;
  if (a < *lo) *lo = a;
  if (b + 1 > *hi) *hi = b + 1;
}

/* Paint a sample row with the crossings in order. */
static void npdf_outline_sparse(npdf_outline *o, int *lo, int *hi) {
  const size_t n = o->active_count;
  npdf_crossing *_Nullable __bidi_indexable active = o->active;
  double *_Nullable __bidi_indexable sum = o->coverage;
  if (!active || !sum) return;
  npdf_sort_crossings(active, n);
  int winding = 0;
  double from = 0;
  for (size_t i = 0; i < n; ++i) {
    const int was = winding;
    if (o->even_odd)
      winding ^= 1;
    else
      winding += active[i].dir;
    if (was == 0) from = active[i].x;
    if (winding == 0 && was != 0 && active[i].x > from)
      npdf_outline_span(sum, from, active[i].x, lo, hi);
  }
}

/* The same by the nonzero rule, for many crossings between `x0` and `x1`. Where
 * more lines start before a cell than end in it, all of the cell is inside:
 * only the crossings in other cells need sorting. Returns 0 if there is no
 * memory for it. */
static int npdf_outline_dense(npdf_outline *o, double x0, double x1, int *lo, int *hi) {
  const size_t n = o->active_count;
  const double fine = (double)n > 2 * (x1 - x0 + 1) ? NPDF_FINE_CELLS : 1;
  const size_t width = ((size_t)o->w + 1) * NPDF_FINE_CELLS;
  if (o->cells_cap < width) {
    npdf_outline_cell *_Owned _Nullable grown =
        (npdf_outline_cell *)calloc(width, sizeof(npdf_outline_cell));
    if (!grown) return 0;
    free(_Take(o->cells));
    o->cells_cap = width;
    o->cells = grown;
  }
  if (o->sorted_cap < n) {
    const size_t cap = n + n / 2;
    npdf_crossing *_Owned _Nullable grown =
        (npdf_crossing *)calloc(cap, sizeof(npdf_crossing));
    if (!grown) return 0;
    free(_Take(o->sorted));
    o->sorted_cap = cap;
    o->sorted = grown;
  }
  const npdf_crossing *_Nullable __bidi_indexable active = o->active;
  npdf_crossing *_Nullable __bidi_indexable sorted = o->sorted;
  npdf_outline_cell *_Nullable __bidi_indexable cells = o->cells;
  double *_Nullable __bidi_indexable sum = o->coverage;
  if (!active || !sorted || !cells || !sum) return 0;
  const size_t first = (size_t)(x0 * fine), last = (size_t)(x1 * fine);
  for (size_t i = 0; i < n; ++i) {
    npdf_outline_cell *c = &cells[(size_t)(active[i].x * fine)];
    c->up += active[i].dir > 0;
    c->down += active[i].dir < 0;
  }
  uint32_t used = 0;
  int winding = 0;
  for (size_t k = first; k <= last; ++k) {
    npdf_outline_cell *c = &cells[k];
    c->before = winding;
    c->at = used;
    winding += c->up - c->down;
    if (c->before > c->down || c->before + c->up < 0)
      c->up = c->down = 0; /* nothing to sort */
    else
      used += (uint32_t)(c->up + c->down);
  }
  for (size_t i = 0; used && i < n; ++i) {
    npdf_outline_cell *c = &cells[(size_t)(active[i].x * fine)];
    if (c->up || c->down) sorted[c->at++] = active[i];
  }
  double from = 0;
  size_t i = 0;
  for (size_t k = first; k <= last; ++k) {
    npdf_outline_cell *c = &cells[k];
    if (!c->up && !c->down) continue;
    const size_t end = c->at;
    c->up = c->down = 0;
    npdf_sort_crossings(sorted + i, end - i);
    winding = c->before;
    for (; i < end; ++i) {
      const int was = winding;
      winding += sorted[i].dir;
      if (was == 0) from = sorted[i].x;
      if (winding == 0 && was != 0 && sorted[i].x > from)
        npdf_outline_span(sum, from, sorted[i].x, lo, hi);
    }
  }
  return 1;
}

/* Find where a sample row crosses the edges: `x0` to `x1`. */
static void npdf_outline_cross(npdf_outline *o, int row, double *x0, double *x1) {
  const npdf_outline_edge *_Nullable __bidi_indexable edges = o->edges;
  const int32_t *_Nullable __bidi_indexable starts = o->starts;
  npdf_crossing *_Nullable __bidi_indexable active = o->active;
  if (!edges || !starts || !active) return;
  const double at = npdf_sample_y(row), width = o->w;
  size_t n = 0;
  size_t count = o->active_count;
  for (int k = o->reached; k <= row && k <= o->last; ++k)
    for (int32_t e = starts[k - o->first]; e >= 0; e = edges[e].next) {
      active[count].edge = (uint32_t)e;
      active[count++].dir = edges[e].dir;
      --o->waiting;
    }
  if (row >= o->reached) o->reached = row + 1;
  double least = width, most = 0;
  for (size_t i = 0; i < count; ++i) {
    const npdf_crossing c = active[i];
    const npdf_outline_edge *e = &edges[c.edge];
    if (e->y1 <= at) continue;
    double x = e->x0 + (at - e->y0) * e->slope;
    x = x > 0 ? (x < width ? x : width) : 0.0;
    active[n].edge = c.edge;
    active[n].dir = c.dir;
    active[n++].x = x;
    if (x < least) least = x;
    if (x > most) most = x;
  }
  o->active_count = n;
  *x0 = least;
  *x1 = most;
}

/* Whether a side ends inside pixel row `y`, or runs flat: that falls between the
 * samples, as thin lying lines do. */
static int npdf_edge_delicate(const npdf_outline_edge *e, int y) {
  return e->y0 > y + 1e-6 || e->y1 < y + 1 - 1e-6 || fabs(e->slope) > 1;
}

/* Whether a row of pixels needs all sample rows. Crowded ones do without. */
static int npdf_outline_delicate(const npdf_outline *o, int y) {
  const npdf_outline_edge *_Nullable __bidi_indexable edges = o->edges;
  const int32_t *_Nullable __bidi_indexable starts = o->starts;
  const npdf_crossing *_Nullable __bidi_indexable active = o->active;
  if (!edges || !starts || !active || o->active_count >= NPDF_MANY_CROSSINGS) return 0;
  size_t n = o->active_count;
  int found = 0;
  for (size_t i = 0; i < n; ++i) {
    /* sides that ended in the row before are still listed */
    const npdf_outline_edge *e = &edges[active[i].edge];
    found |= e->y1 > y && npdf_edge_delicate(e, y);
  }
  for (int k = o->reached; k < (y + 1) * NPDF_SUBROWS && k <= o->last; ++k)
    for (int32_t e = starts[k - o->first]; e >= 0; e = edges[e].next) {
      if (++n >= NPDF_MANY_CROSSINGS) return 0;
      found |= edges[e].y1 > y && npdf_edge_delicate(&edges[e], y);
    }
  return found;
}

int npdf_outline_row(npdf_outline *o, int y, int *x0, int *x1) {
  const int row = y * NPDF_SUBROWS;
  if (o->active_count == 0 && (o->waiting == 0 || row + NPDF_SUBROWS <= o->first))
    return 0;
  const int width = (int)o->w;
  int lo = width, hi = 0;
  double *_Nullable __bidi_indexable sum = o->coverage;
  for (int k = o->dirty0; sum && k < o->dirty1; ++k) sum[k] = 0;
  o->dirty0 = o->dirty1 = 0;
  const int step = npdf_outline_delicate(o, y) ? 1 : NPDF_SUBROW_STEP;
  for (int sub = step / 2; sub < NPDF_SUBROWS; sub += step) {
    double left = 0, right = 0;
    npdf_outline_cross(o, row + sub, &left, &right);
    if (o->even_odd || o->active_count < NPDF_MANY_CROSSINGS ||
        !npdf_outline_dense(o, left, right, &lo, &hi))
      npdf_outline_sparse(o, &lo, &hi);
  }
  sum = o->coverage;
  if (!sum) return 0;
  if (lo < hi) {
    o->dirty0 = lo;
    o->dirty1 = hi + 1;
  }
  if (hi > width) hi = width;
  double level = 0;
  for (int x = lo; x < hi; ++x) {
    level += sum[x];
    double v = level * step / NPDF_SUBROWS;
    sum[x] = v > 0.9999 ? 1.0 : v < 0.0001 ? 0.0 : v;
  }
  *x0 = lo;
  *x1 = hi;
  return lo < hi;
}
