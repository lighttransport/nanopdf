/* SPDX-License-Identifier: Apache-2.0
 * npdf-stroke.h — stroke outlines and antialiased coverage
 *
 * An outline is a set of polygons in device space (y down, one unit per
 * pixel), filled by the nonzero or the even-odd rule. Strokes add one small polygon per
 * segment, join and cap, all wound the same way, so that their union is what
 * gets painted: overlaps count once.
 */
#ifndef NANOPDF_STROKE_H_
#define NANOPDF_STROKE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  double x, y;
} npdf_pt;

#define NPDF_DASH_MAX 32

typedef enum { NPDF_CAP_BUTT, NPDF_CAP_ROUND, NPDF_CAP_SQUARE } npdf_line_cap;
typedef enum { NPDF_JOIN_MITER, NPDF_JOIN_ROUND, NPDF_JOIN_BEVEL } npdf_line_join;

typedef struct {
  /* User space vector to device: x' = m0 x + m2 y, y' = m1 x + m3 y. */
  double m[4];
  double width; /* user space, like the dashes; at least a pixel is painted */
  int unsnapped; /* do not move rules and boxes to whole pixels */
  int hairline;  /* may be thinner than a pixel, and fainter */
  int cap, join;
  double miter_limit;
  double dash[NPDF_DASH_MAX]; /* on, off, on, ...; an even number */
  int dash_count;             /* 0: solid */
  double dash_phase;
} npdf_pen;

typedef struct {
  double y0, y1; /* y0 < y1 */
  double x0, slope;
  int dir;
  int32_t next; /* edge that starts at the same sample row, or -1 */
} npdf_outline_edge;

typedef struct {
  double x;
  uint32_t edge;
  int dir;
} npdf_crossing;

/* Edges that cross a sample row in one pixel or part of it, by direction. */
typedef struct {
  int up, down;
  int before;  /* winding left of the cell */
  uint32_t at; /* in `sorted` */
} npdf_outline_cell;

/* Zero it, and set the size. */
typedef struct {
  double w, h; /* the visible area; nothing outside is kept */
  int even_odd; /* for fills; strokes need the nonzero rule */
  size_t cap;
  npdf_outline_edge *_Owned _Nullable __counted_by_or_null(cap) edges;
  size_t count;
  int failed; /* out of memory, or too many edges */
  size_t dashes; /* drawn so far; lines turn solid when there are too many */
  int first, last; /* sample rows in which edges start, if there are any */
  /* row iteration */
  size_t starts_cap;
  int32_t *_Owned _Nullable __counted_by_or_null(starts_cap) starts;
  size_t waiting; /* edges not reached yet */
  int reached;    /* the sample row to look for more of them in */
  size_t active_cap;
  npdf_crossing *_Owned _Nullable __counted_by_or_null(active_cap) active;
  size_t active_count;
  /* for rows with many crossings */
  size_t sorted_cap;
  npdf_crossing *_Owned _Nullable __counted_by_or_null(sorted_cap) sorted;
  size_t cells_cap;
  npdf_outline_cell *_Owned _Nullable __counted_by_or_null(cells_cap) cells;
  size_t coverage_cap;
  double *_Owned _Nullable __counted_by_or_null(coverage_cap) coverage;
  int dirty0, dirty1; /* what the last row wrote */
} npdf_outline;

void npdf_outline_destroy(npdf_outline *_Empties o);

/* Set a dash pattern as given in a PDF. Odd patterns are doubled; ones that
 * cannot be drawn (negative, all zero, too long) make the line solid. */
void npdf_pen_set_dash(npdf_pen *pen, const double *__counted_by(n) lengths,
                       size_t n, double phase);

/* Add the inside of one polygon as it is; it is closed if need be. */
void npdf_outline_fill(npdf_outline *o, const npdf_pt *__counted_by(n) pts,
                       size_t n);

/* Add the stroke of one polyline. */
void npdf_outline_stroke(npdf_outline *o, const npdf_pt *__counted_by(n) pts,
                         size_t n, int closed, const npdf_pen *pen);

/* Get ready to read rows [*y0, *y1), in order. Returns 0 if there are none.
 * Nothing can be added after this. */
int npdf_outline_begin(npdf_outline *o, int *y0, int *y1);
/* Coverage (0..1) of row `y` in o->coverage, for pixels [*x0, *x1). Returns 0
 * if the row is empty. */
int npdf_outline_row(npdf_outline *o, int y, int *x0, int *x1);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_STROKE_H_ */
