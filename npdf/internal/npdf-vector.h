/* SPDX-License-Identifier: Apache-2.0
 * npdf-vector — writes what the renderer draws as SVG or canvas JavaScript
 *
 * Internal to the renderer; see npdf-export.h for the interface. Coordinates
 * are those of the renderer's device space at scale 1: points, y down.
 */
#ifndef NPDF_VECTOR_H_
#define NPDF_VECTOR_H_

#include "npdf-export.h"
#include "npdf-stroke.h"
#include "npdf-text-util.h"

/* Clips, masks, glyphs, images and gradients are numbered from 1; 0: none. */
typedef struct {
  uint64_t hash;
  size_t offset, size; /* in `defs` */
  uint32_t id;
} npdf_vector_def;

/* An image of the document that has been defined already. */
typedef struct {
  uint32_t color; /* tells uses apart that need different pictures */
  uint32_t id, w, h;
  int own_mask;
} npdf_vector_picture;

typedef struct {
  uint32_t object;
  npdf_vector_picture picture;
} npdf_vector_known;

typedef struct {
  uint32_t clip, mask;
  double opacity;
  int blend; /* as numbered by the renderer */
} npdf_vector_paint;

/* Output state outside of a nested drawing. */
typedef struct {
  npdf_vector_paint state;
  int have_state, wrapped;
  double width, height;
} npdf_vector_scope;

typedef struct {
  char s[32];
} npdf_vector_name;

typedef struct {
  npdf_export_format format;
  npdf_vector_name name;
  npdf_vector_name prefix; /* of ids: the name in SVG, else empty */
  npdf_buffer defs, body, text;
  size_t max_size;
  int failed;
  uint32_t last_id;
  size_t table_size; /* a power of two */
  npdf_vector_def *_Nullable _Owned __counted_by_or_null(table_size) table;
  size_t table_used;
  size_t known_size;
  npdf_vector_known *_Nullable _Owned __counted_by_or_null(known_size) known;
  size_t known_count;
  /* The surface being drawn on: the page, or a pattern's cell. */
  double width, height;
  /* What the last object set, still in force. In SVG, a <g> with the clip. */
  npdf_vector_paint state;
  int have_state;
  int wrapped; /* the object being drawn is in a <g> of its own */
  /* Text over the glyphs: a line being collected. */
  int no_text;
  npdf_buffer line;
  double line_x, line_y, line_end_x, line_end_y;
  double line_dir[2], line_up[2]; /* per em */
} npdf_vector;

/* Glyphs of one string, painted together. */
typedef struct {
  npdf_buffer glyphs;
  double m[6];
  int count;
} npdf_vector_run;

int npdf_vector_init(npdf_vector *v, const npdf_export_options *_Nullable options,
                     double width, double height);
void npdf_vector_destroy(npdf_vector *v);
int npdf_vector_finish(npdf_vector *v, npdf_flate_out *out);

/* Append a subpath in SVG syntax. A point with x = NaN says that the next three
 * are the control points and end of a curve. `m` (may be NULL) is applied. */
void npdf_vector_path(npdf_buffer *d, const npdf_pt *__counted_by(n) pts, size_t n, int closed,
                      const double *_Nullable __counted_by_or_null(6) m, int decimals);

uint32_t npdf_vector_clip(npdf_vector *v, const npdf_buffer *d, int even_odd, uint32_t parent);
uint32_t npdf_vector_clip_box(npdf_vector *v, const double box[4], uint32_t parent);

/* Every object, or group of objects, is drawn between these. */
void npdf_vector_begin(npdf_vector *v, const npdf_vector_paint *paint, int group,
                       npdf_vector_scope *outside);
void npdf_vector_end(npdf_vector *v, int group, const npdf_vector_scope *outside);

void npdf_vector_fill(npdf_vector *v, const npdf_buffer *d, int even_odd, const uint8_t rgb[3]);
void npdf_vector_fill_box(npdf_vector *v, const double box[4], const uint8_t rgb[3]);
/* `m`: the coordinates' system, which the pen is held in; NULL for device. */
void npdf_vector_stroke(npdf_vector *v, const npdf_buffer *d, const npdf_pen *pen, double width,
                        const double *_Nullable __counted_by_or_null(6) m, const uint8_t rgb[3]);

uint32_t npdf_vector_glyph(npdf_vector *v, const npdf_buffer *d);
/* 0 if the glyph needs a run of its own: flush this one first. */
int npdf_vector_run_add(npdf_vector_run *run, uint32_t glyph, const double m[6]);
void npdf_vector_run_flush(npdf_vector *v, npdf_vector_run *run, const uint8_t rgb[3]);

/* An image file; its pixels lie at (0,0) to (width,height). `mask`, if not 0, is
 * a gray image whose brightness is this one's opacity, stretched to its size. */
uint32_t npdf_vector_image(npdf_vector *v, const uint8_t *__counted_by(size) data, size_t size,
                           int jpeg, uint32_t width, uint32_t height, uint32_t mask);
/* `blocks`: show enlarged pixels as they are, not smoothed. */
void npdf_vector_draw_image(npdf_vector *v, uint32_t image, uint32_t width, uint32_t height,
                            const double m[6], int blocks);
/* Objects are found again by number and color. Number 0 is not kept. */
int npdf_vector_recall(const npdf_vector *v, uint32_t object, uint32_t color,
                       npdf_vector_picture *out);
void npdf_vector_remember(npdf_vector *v, uint32_t object, const npdf_vector_picture *picture);
/* The PNG file for rows that have been filtered and compressed already. */
int npdf_vector_png_wrap(const uint8_t *__counted_by(size) packed, size_t size, uint32_t width,
                         uint32_t height, int channels, const uint8_t rgb[3],
                         npdf_flate_out *out);
/* channels 0: one bit per pixel, rows of whole bytes, 1 painted in rgb; else
 * 1 (gray), 3 (RGB) or 4 (RGBA) bytes per pixel. */
int npdf_vector_png(const uint8_t *__counted_by(size) pixels, size_t size, uint32_t width,
                    uint32_t height, int channels, const uint8_t rgb[3], npdf_flate_out *out);

/* Cover the surface with a gradient of 257 evenly spaced colors: axial (x0 y0
 * x1 y1), or radial (x0 y0 r0 x1 y1 r1) where one circle contains the other. */
void npdf_vector_gradient(npdf_vector *v, int radial, const double coords[6], const double m[6],
                          const uint8_t rgb[257 * 3], int extend_start, int extend_end);

/* Cover the surface with copies of what is drawn in between. The cell is at
 * (0,0) to (width,height) before `m`. */
uint32_t npdf_vector_pattern_begin(npdf_vector *v, const double m[6], double width, double height,
                                   npdf_vector_scope *outside);
void npdf_vector_pattern_end(npdf_vector *v, uint32_t id, const npdf_vector_scope *outside);

/* Draw a mask: from its luminosity over the color `back`, or its opacity.
 * `table` (may be NULL) maps the result. */
uint32_t npdf_vector_mask_begin(npdf_vector *v, int luminosity, const uint8_t back[3],
                                const uint8_t *_Nullable __counted_by_or_null(256) table,
                                npdf_vector_scope *outside);
void npdf_vector_mask_end(npdf_vector *v, const npdf_vector_scope *outside);

/* Text drawn at (x, y): `dir` and `up` are an em along and above the line,
 * `advance` is the width in ems. */
void npdf_vector_text(npdf_vector *v, const uint8_t *__counted_by(size) utf8, size_t size, double x,
                      double y, const double dir[2], const double up[2], double advance);

#endif /* NPDF_VECTOR_H_ */
