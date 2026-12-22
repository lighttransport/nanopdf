/* SPDX-License-Identifier: Apache-2.0 */
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-rag.h"
#include "npdf-analysis.h"
#include "npdf-text-util.h"

typedef struct {
  uint32_t id;
  double x, y, size;
} sort_span;
typedef struct {
  uint32_t* _Nullable _Owned _Unchecked ids;
  size_t count;
  npdf_rect box;
  double size;
  int used;
} line;
__unsafe static line *__bidi_indexable npdf_lines_view(
    line *_Unchecked *lines, size_t n) {
  return NPDF_VIEW(line *, *lines, n ? n : 1);
}
__unsafe static double *__bidi_indexable npdf_dvalues(
    double *_Unchecked *slot, size_t n) {
  return NPDF_VIEW(double *, *slot, n ? n : 1);
}

__unsafe static uint32_t *__bidi_indexable npdf_span_indices(npdf_layout_block *b) {
  return NPDF_VIEW(uint32_t *, b->span_indices, b->span_count + 1);
}

__unsafe static npdf_text_glyph *__bidi_indexable npdf_d_glyphs(npdf_text_page_data *d) {
  return NPDF_VIEW(npdf_text_glyph *, d->glyphs,
                                       d->capacity ? d->capacity : 1);
}
__unsafe static npdf_rule *__bidi_indexable npdf_d_rules(npdf_text_page_data *d) {
  return NPDF_VIEW(npdf_rule *, d->rules,
                                       d->rule_capacity ? d->rule_capacity : 1);
}

__unsafe static char *__bidi_indexable npdf_buf_data(npdf_buffer *b) {
  return NPDF_VIEW(char *, b->data,
                                       b->capacity ? b->capacity : 1);
}

__unsafe static npdf_value *__bidi_indexable npdf_array_items(npdf_value *v) {
  return NPDF_VIEW(npdf_value *, v->array.items,
                                       v->array.capacity ? v->array.capacity : 1);
}

__unsafe static uint32_t *__bidi_indexable npdf_ids(line *l) {
  return NPDF_VIEW(uint32_t *, l->ids,
                                       l->count ? l->count : 1);
}

__unsafe static npdf_layout_span *__bidi_indexable npdf_spans(const npdf_page_layout *p) {
  return NPDF_VIEW(npdf_layout_span *, p->spans,
                                       p->span_count ? p->span_count : 1);
}
__unsafe static npdf_layout_block *__bidi_indexable npdf_blocks(npdf_page_layout *p) {
  return NPDF_VIEW(npdf_layout_block *, p->blocks,
                                       p->block_count ? p->block_count : 1);
}
__unsafe static npdf_table *__bidi_indexable npdf_tables(npdf_page_layout *p) {
  return NPDF_VIEW(npdf_table *, p->tables,
                                       p->table_count ? p->table_count : 1);
}
__unsafe static npdf_table_cell *__bidi_indexable npdf_cells(npdf_table *t) {
  return NPDF_VIEW(npdf_table_cell *, t->cells,
                                       t->cell_count ? t->cell_count : 1);
}

static npdf_rect empty_rect(void) {
  npdf_rect r = {INFINITY, INFINITY, -INFINITY, -INFINITY};
  return r;
}
static void unite(npdf_rect* a, npdf_rect b) {
  a->x0 = fmin(a->x0, b.x0);
  a->y0 = fmin(a->y0, b.y0);
  a->x1 = fmax(a->x1, b.x1);
  a->y1 = fmax(a->y1, b.y1);
}
static int inside(npdf_rect r, double x, double y) {
  return x >= r.x0 - .5 && x <= r.x1 + .5 && y >= r.y0 - .5 && y <= r.y1 + .5;
}
__unsafe static int compare_span(const void* a, const void* b) {
  const sort_span *x = (const sort_span *)a; const sort_span *y = (const sort_span *)b;
  if (x->y != y->y) return x->y < y->y ? -1 : 1;
  return x->x < y->x ? -1 : x->x > y->x;
}
/* qsort with a runtime element count crashes the Safe-C front end when it
 * tries to constant-fold nmemb*size for the bounds check; route through an
 * unchecked wrapper. */
__unsafe static sort_span *__bidi_indexable npdf_spans_view(sort_span *p,
                                                             size_t n) {
  return NPDF_VIEW(sort_span *, p, n ? n : 1);
}
static void npdf_qsort_spans(sort_span *base, size_t n,
                             int (*cmp)(const void*, const void*)) {
  qsort(npdf_spans_view(base, n), n, sizeof(sort_span), cmp);
}

__unsafe static int compare_x(const void* a, const void* b) {
  const sort_span *x = (const sort_span *)a; const sort_span *y = (const sort_span *)b;
  return x->x < y->x ? -1 : x->x > y->x;
}
__unsafe static int compare_number(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return x < y ? -1 : x > y;
}
__unsafe static char* copy_string(const char* s) {
  size_t n = strlen(s);
  char* p = malloc(n + 1);
  if (p) {
    char *__bidi_indexable pd = NPDF_VIEW(char *, p, n + 1);
    const char *__bidi_indexable sd =
        __unsafe_null_terminated_to_indexable(s);
    npdf_memcpy_bytes(pd, sd, n + 1);
  }
  return p;
}
__unsafe static int push_line(line *_Unchecked *lines, size_t *_Unchecked count,
                              sort_span* __counted_by(n) s, size_t n,
                     npdf_page_layout* p) {
  void* q = realloc(*lines, (*count + 1) * sizeof(**lines));
  if (!q) return 0;
  *lines = q;
  size_t idx = *count;
  line* l = &npdf_lines_view(lines, idx + 1)[idx];
  *count = idx + 1;
  npdf_memset_bytes(l, 0, sizeof(*l));
  l->box = empty_rect();
  l->ids = malloc(n * sizeof(*l->ids));
  if (!l->ids) return 0;
  l->count = n;
  for (size_t i = 0; i < n; i++) {
    npdf_ids(l)[i] = s[i].id;
    unite(&l->box, npdf_spans(p)[s[i].id].bounds);
    l->size += npdf_spans(p)[s[i].id].font_size;
  }
  l->size /= n;
  return 1;
}
__unsafe static const uint32_t *__bidi_indexable npdf_ids_const_view(
    const uint32_t *p, size_t n) {
  return NPDF_VIEW(const uint32_t *, p, n ? n : 1);
}
__unsafe static char* _Nullable _Owned __null_terminated line_text(const npdf_page_layout* p,
                       const uint32_t* _Nullable __counted_by(count) ids,
                       size_t count) {
  npdf_buffer b = {0};
  for (size_t i = 0; i < count; i++) {
    const npdf_layout_span* s = &npdf_spans(p)[ids[i]];
    if (i) {
      const npdf_layout_span* prev = &npdf_spans(p)[ids[i - 1]];
      double gap = s->bounds.x0 - prev->bounds.x1;
      if (gap > fmax(.5, s->font_size * .12) && b.size &&
          npdf_buf_data(&b)[b.size - 1] != ' ' && s->text[0] != ' ')
        npdf_buffer_puts(&b, " ");
    }
    npdf_buffer_puts(&b, s->text);
  }
  char* _Nullable _Owned __null_terminated s = npdf_buffer_take(&b);
  if (s) {
    size_t n = strlen(s);
    char *__bidi_indexable sv = NPDF_VIEW(char *, s, n + 1);
    while (n && sv[n - 1] == ' ') sv[--n] = 0;
    size_t i = 0;
    while (sv[i] == ' ') i++;
    if (i) npdf_memmove_bytes(sv, sv + i, n - i + 1);
  }
  return s;
}
__unsafe static void view_matrix(const npdf_value* page, double m[6], double* w,
                        double* h) {
  const npdf_value* box = npdf_value_dict_get_const(page, "CropBox");
  if (!box) box = npdf_value_dict_get_const(page, "MediaBox");
  double r[4] = {0, 0, 612, 792};
  if (box && box->kind == NPDF_VALUE_ARRAY && box->array.count >= 4)
    for (int i = 0; i < 4; i++)
      r[i] = npdf_value_as_real(&npdf_array_items((npdf_value *)box)[i]);
  double u = npdf_dict_number(page, "UserUnit", 1);
  if (u <= 0 || u > 75000) u = 1;
  int rot = (int)fmod(npdf_dict_number(page, "Rotate", 0), 360);
  rot = ((rot % 360) + 360) % 360;
  double width = r[2] - r[0], height = r[3] - r[1];
  double a[6] = {1, 0, 0, -1, -r[0], r[3]};
  if (rot == 90) {
    double b[6] = {0, 1, 1, 0, -r[1], -r[0]};
    npdf_memcpy_bytes(a, b, sizeof(a));
  } else if (rot == 180) {
    double b[6] = {-1, 0, 0, 1, r[2], -r[1]};
    npdf_memcpy_bytes(a, b, sizeof(a));
  } else if (rot == 270) {
    double b[6] = {0, -1, -1, 0, r[3], r[2]};
    npdf_memcpy_bytes(a, b, sizeof(a));
  }
  for (int i = 0; i < 6; i++) m[i] = a[i] * u;
  *w = (rot == 90 || rot == 270 ? height : width) * u;
  *h = (rot == 90 || rot == 270 ? width : height) * u;
}
__unsafe static int coordinates(double *_Nullable _Unchecked *values,
                                size_t *_Unchecked n, double v) {
  if (!isfinite(v)) return 1;
  double *__bidi_indexable vv = NPDF_VIEW(double *, *values, *n ? *n : 1);
  for (size_t i = 0; i < *n; i++)
    if (fabs(vv[i] - v) < 3.0) return 1;
  void* p = realloc(*values, (*n + 1) * sizeof(double));
  if (!p) return 0;
  *values = p;
  double *__bidi_indexable vv2 = NPDF_VIEW(double *, *values, *n + 1);
  vv2[(*n)++] = v;
  return 1;
}
static int covers(const npdf_rule* __counted_by(n) r, size_t n, int horizontal, double position,
                  double along) {
  for (size_t i = 0; i < n; i++) {
    double a = horizontal ? r[i].y0 : r[i].x0,
           b = horizontal ? r[i].y1 : r[i].x1,
           lo = horizontal ? fmin(r[i].x0, r[i].x1) : fmin(r[i].y0, r[i].y1),
           hi = horizontal ? fmax(r[i].x0, r[i].x1) : fmax(r[i].y0, r[i].y1);
    if (fabs(a - b) < .6 && fabs(a - position) < 2 && along >= lo - 1 &&
        along <= hi + 1)
      return 1;
  }
  return 0;
}
__unsafe static int append_cell_text(npdf_table_cell* cell, const char* text,
                            int newline) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, cell->text);
  if (cell->text && cell->text[0] && text[0])
    npdf_buffer_puts(&b, newline ? "\n" : " ");
  npdf_buffer_puts(&b, text);
  char* _Nullable _Owned __null_terminated s = npdf_buffer_take(&b);
  if (!s) return 0;
  free(cell->text);
  cell->text = s;
  return 1;
}
__unsafe static void table_destroy(npdf_table* t) {
  for (size_t i = 0; i < t->cell_count; i++) free(npdf_cells(t)[i].text);
  free(t->cells);
  free(t->caption);
  npdf_memset_bytes(t, 0, sizeof(*t));
}
/* Repeated whitespace corridors supplement partial vertical rules. */
__unsafe static int infer_columns(const npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                         npdf_rect box, double *_Nullable _Unchecked *xs,
                         size_t *_Unchecked nx) {
  typedef struct {
    double lo, hi;
    size_t row;
  } gap;
  gap* gaps = NULL;
  size_t ng = 0, rows = 0;
  int ok = 1;
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines[i];
    if (!inside(box, (l->box.x0 + l->box.x1) / 2, (l->box.y0 + l->box.y1) / 2))
      continue;
    rows++;
    for (size_t j = 1; j < l->count; j++) {
      npdf_layout_span *a = &npdf_spans(p)[npdf_ids(l)[j - 1]], *b = &npdf_spans(p)[npdf_ids(l)[j]];
      if (b->bounds.x0 - a->bounds.x1 > fmax(7, l->size * 1.2)) {
        void* q = realloc(gaps, (ng + 1) * sizeof(*gaps));
        if (!q) {
          ok = 0;
          goto done;
        }
        gaps = q;
        gaps[ng++] = (gap){a->bounds.x1, b->bounds.x0, i};
      }
    }
  }
  for (size_t i = 0; i < ng; i++) {
    double candidate = (gaps[i].lo + gaps[i].hi) / 2;
    size_t support = 0, last = SIZE_MAX;
    double lo = gaps[i].lo, hi = gaps[i].hi;
    for (size_t j = 0; j < ng; j++)
      if (candidate > gaps[j].lo && candidate < gaps[j].hi &&
          last != gaps[j].row) {
        support++;
        last = gaps[j].row;
        lo = fmax(lo, gaps[j].lo);
        hi = fmin(hi, gaps[j].hi);
      }
    if (support >= 2 && support * 3 >= rows) {
      candidate = (lo + hi) / 2;
      int duplicate = 0;
      double *__bidi_indexable xv = NPDF_VIEW(double *, *xs, *nx ? *nx : 1);
      for (size_t j = 0; j < *nx; j++)
        if (xv[j] > lo - 2 && xv[j] < hi + 2) duplicate = 1;
      int cuts = 0;
      for (size_t k = 0; k < p->span_count; k++) {
        const npdf_layout_span* v = &npdf_spans(p)[k];
        if (v->text[0] != ' ' && v->bounds.y0 > box.y0 + v->font_size * 2 &&
            v->bounds.y1 < box.y1 && v->bounds.x0 < candidate - .3 &&
            v->bounds.x1 > candidate + .3)
          cuts = 1;
      }
      if (!duplicate && !cuts && !coordinates(xs, nx, candidate)) {
        ok = 0;
        goto done;
      }
    }
  }
done:
  free(gaps);
  return ok;
}
__unsafe static int build_table(npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                       const npdf_rule* __counted_by(nr) rules, size_t nr, npdf_rect box,
                       int ruled) {
  double *_Nullable xs_slot[1] = {NULL};
  double *_Nullable ys_slot[1] = {NULL};
  double *_Nullable inferred_slot[1] = {NULL};
  size_t inferred_count = 0;
  size_t nx = 0, ny = 0;
  npdf_table t = {0};
  int ok = 0;
  if (!coordinates(xs_slot, &nx, box.x0) || !coordinates(xs_slot, &nx, box.x1) ||
      !coordinates(ys_slot, &ny, box.y0) || !coordinates(ys_slot, &ny, box.y1))
    goto done;
  if (ruled)
    for (size_t i = 0; i < nr; i++) {
      const npdf_rule* r = &rules[i];
      if (!inside(box, (r->x0 + r->x1) / 2, (r->y0 + r->y1) / 2)) continue;
      if (fabs(r->x0 - r->x1) < .6) {
        double coverage = 0;
        for (size_t j = 0; j < nr; j++)
          if (fabs(rules[j].x0 - rules[j].x1) < .6 &&
              fabs(rules[j].x0 - r->x0) < 1.5 &&
              inside(box, (rules[j].x0 + rules[j].x1) / 2,
                     (rules[j].y0 + rules[j].y1) / 2))
            coverage += fabs(rules[j].y1 - rules[j].y0);
        if (coverage > (box.y1 - box.y0) * .5 && !coordinates(xs_slot, &nx, r->x0))
          goto done;
      }
      if (fabs(r->y0 - r->y1) < .6 &&
          fabs(r->x1 - r->x0) > (box.x1 - box.x0) * .45) {
        if (!coordinates(ys_slot, &ny, r->y0)) goto done;
      }
    }
  /* Without an interior vertical rule, require a nearby table label:
   * plot frames and axes alone are not evidence of tabular data. */
  if (nx <= 2 && ruled) {
    int label = 0;
    for (size_t i = 0; i < nl; i++)
      if (lines[i].box.y1 <= box.y0 + 1 && box.y0 - lines[i].box.y1 < 45 &&
          fabs(lines[i].box.x0 - box.x0) < 20) {
        char* _Nullable _Owned __null_terminated text = line_text(p, npdf_ids_const_view(lines[i].ids, lines[i].count), lines[i].count);
        if (text &&
            (!strncmp(text, "Table ", 6) || !strncmp(text, "TABLE ", 6)))
          label = 1;
        free(text);
      }
    if (!label) {
      ok = 1;
      goto done;
    }
  }
  if (nx <= 2 && !infer_columns(p, lines, nl, box, xs_slot, &nx)) goto done;
  /* Borderless tables use baseline rows; ruled tables keep multiline cells. */
  if (ny <= 2) {
    double previous = -1;
    for (size_t i = 0; i < nl; i++) {
      line* l = &lines[i];
      double y = (l->box.y0 + l->box.y1) / 2;
      if (!inside(box, (l->box.x0 + l->box.x1) / 2, y)) continue;
      if (previous >= 0 && y - previous > 2 &&
          !coordinates(ys_slot, &ny, (previous + y) / 2))
        goto done;
      previous = y;
    }
  }
  if (nx < 3 || ny < 3 || nx > 65 || ny > 1025) {
    ok = 1;
    goto done;
  }
  qsort(npdf_dvalues(xs_slot, nx), nx, sizeof(double), compare_number);
  qsort(npdf_dvalues(ys_slot, ny), ny, sizeof(double), compare_number);
  /* Numeric comparison tables often rule groups, not individual records.
   * Split rows only when most columns carry text on successive baselines;
   * multiline descriptions in a single column stay in one cell. */
  if (ruled && nx >= 4 && nx <= 9) {
    double previous = -1;
    for (size_t i = 0; i < nl; i++) {
      line* l = &lines[i];
      double cy = (l->box.y0 + l->box.y1) / 2;
      if (cy <= npdf_dvalues(ys_slot, ny)[1] || cy >= box.y1) continue;
      unsigned occupied = 0;
      for (size_t j = 0; j < l->count; j++) {
        const npdf_layout_span* span = &npdf_spans(p)[npdf_ids(l)[j]];
        double cx = (span->bounds.x0 + span->bounds.x1) / 2;
        if (!span->text[0] || span->text[0] == ' ' || cx < box.x0 ||
            cx > box.x1)
          continue;
        size_t col = 0;
        while (col + 2 < nx && cx >= npdf_dvalues(xs_slot, nx)[col + 1]) col++;
        occupied |= 1u << col;
      }
      size_t count = 0;
      for (unsigned bits = occupied; bits; bits >>= 1) count += bits & 1;
      if (count + 1 < nx - 1) {
        previous = -1;
        continue;
      }
      if (previous >= 0 && cy - previous > 3 && cy - previous < l->size * 2.2) {
        double boundary = (previous + cy) / 2;
        int exists = 0;
        for (size_t j = 0; j < ny; j++)
          if (fabs(npdf_dvalues(ys_slot, ny)[j] - boundary) < 3) exists = 1;
        if (!exists && (!coordinates(ys_slot, &ny, boundary) ||
                        !coordinates(inferred_slot, &inferred_count, boundary)))
          goto done;
      }
      previous = cy;
    }
    qsort(npdf_dvalues(ys_slot, ny), ny, sizeof(double), compare_number);
  }
  t.rows = (uint32_t)(ny - 1);
  t.columns = (uint32_t)(nx - 1);
  t.bounds = box;
  t.page_index = p->page_index;
  t.table_index = (uint32_t)p->table_count;
  t.previous_page = t.previous_table = UINT32_MAX;
  size_t ncells = (nx - 1) * (ny - 1);
  t.cells = calloc(ncells, sizeof(*t.cells));
  t.cell_count = ncells;
  if (!t.cells) goto done;
  for (size_t row = 0; row + 1 < ny; row++)
    for (size_t col = 0; col + 1 < nx; col++) {
      npdf_table_cell* cell = &npdf_cells(&t)[row * (nx - 1) + col];
      cell->row = (uint32_t)row;
      cell->column = (uint32_t)col;
      cell->row_span = cell->column_span = 1;
      cell->bounds = (npdf_rect){npdf_dvalues(xs_slot, nx)[col], npdf_dvalues(ys_slot, ny)[row], npdf_dvalues(xs_slot, nx)[col + 1], npdf_dvalues(ys_slot, ny)[row + 1]};
      cell->text = copy_string("");
      if (!cell->text) goto done;
    }
  size_t populated = 0;
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines[i];
    double cy = (l->box.y0 + l->box.y1) / 2;
    if (cy < box.y0 - .5 || cy > box.y1 + .5 || l->box.x1 < box.x0 ||
        l->box.x0 > box.x1)
      continue;
    size_t row = 0;
    while (row + 2 < ny && cy >= npdf_dvalues(ys_slot, ny)[row + 1]) row++;
    for (size_t col = 0; col + 1 < nx; col++) {
      uint32_t* ids = malloc(l->count * sizeof(*ids));
      if (!ids) goto done;
      size_t n = 0;
      for (size_t j = 0; j < l->count; j++) {
        npdf_rect r = npdf_spans(p)[npdf_ids(l)[j]].bounds;
        double cx = (r.x0 + r.x1) / 2;
        if (cx >= npdf_dvalues(xs_slot, nx)[col] - .1 && cx < npdf_dvalues(xs_slot, nx)[col + 1] - .1) ids[n++] = npdf_ids(l)[j];
      }
      if (n) {
        char* _Nullable _Owned __null_terminated text = line_text(p, npdf_ids_const_view(ids, n), n);
        if (!text) {
          free(ids);
          goto done;
        }
        npdf_table_cell* cell = &npdf_cells(&t)[row * (nx - 1) + col];
        if (text[0] && !cell->text[0]) populated++;
        if (!append_cell_text(cell, text, 1)) {
          free(ids);
          free(text);
          goto done;
        }
        free(text);
      }
      free(ids);
    }
  }
  if (populated < 4 || populated * 4 < t.cell_count ||
      (t.rows < 10 && populated * 5 < t.cell_count * 3) ||
      (t.rows < 3 && t.columns > 2)) {
    ok = 1;
    goto done;
  }
  /* Merge vertically only where a ruled grid provides positive evidence. */
  if (ruled && ny > 3)
    for (size_t col = 0; col + 1 < nx; col++)
      for (size_t row = 0; row + 1 < ny; row++) {
        npdf_table_cell* cell = &npdf_cells(&t)[row * (nx - 1) + col];
        if (!cell->row_span) continue;
        while (row + cell->row_span + 1 < ny &&
               !covers(rules, nr, 1, npdf_dvalues(ys_slot, ny)[row + cell->row_span],
                       (npdf_dvalues(xs_slot, nx)[col] + npdf_dvalues(xs_slot, nx)[col + 1]) / 2)) {
          int inferred_row = 0;
          for (size_t j = 0; j < inferred_count; j++)
            if (fabs(npdf_dvalues(ys_slot, ny)[row + cell->row_span] - npdf_dvalues(inferred_slot, inferred_count)[j]) < 1)
              inferred_row = 1;
          if (inferred_row) break;
          npdf_table_cell* next =
              &npdf_cells(&t)[(row + cell->row_span) * (nx - 1) + col];
          if (!append_cell_text(cell, next->text, 1)) goto done;
          free(next->text);
          next->text = copy_string("");
          if (!next->text) goto done;
          next->row_span = 0;
          cell->row_span++;
          cell->bounds.y1 = npdf_dvalues(ys_slot, ny)[row + cell->row_span];
        }
      }
  t.header_rows = 1;
  /* Reunite header cells split by inferred (unruled) boundaries when a text
   * span actually crosses the divider. Never infer spans from empty cells. */
  for (size_t row = 0; row + 1 < ny; row++)
    for (size_t col = 0; col + 2 < nx; col++) {
      npdf_table_cell* cell = &npdf_cells(&t)[row * (nx - 1) + col];
      if (!cell->column_span || !cell->row_span) continue;
      double boundary = npdf_dvalues(xs_slot, nx)[col + 1];
      int crosses = 0;
      for (size_t j = 0; j < p->span_count; j++) {
        npdf_rect r = npdf_spans(p)[j].bounds;
        if (r.y0 >= npdf_dvalues(ys_slot, ny)[row] - 1 && r.y1 <= npdf_dvalues(ys_slot, ny)[row + 1] + 1 &&
            r.x0 < boundary - 1 && r.x1 > boundary + 1)
          crosses = 1;
      }
      if (crosses &&
          !covers(rules, nr, 0, boundary, (npdf_dvalues(ys_slot, ny)[row] + npdf_dvalues(ys_slot, ny)[row + 1]) / 2)) {
        npdf_table_cell* next = cell + 1;
        if (!append_cell_text(cell, next->text, 0)) goto done;
        free(next->text);
        next->text = copy_string("");
        if (!next->text) goto done;
        next->column_span = 0;
        cell->column_span++;
        cell->bounds.x1 = npdf_dvalues(xs_slot, nx)[col + 2];
      }
    }
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines[i];
    if (l->box.y1 <= box.y0 + 1 && box.y0 - l->box.y1 < 40) {
      char* _Nullable _Owned __null_terminated text = line_text(p, npdf_ids_const_view(l->ids, l->count), l->count);
      if (!text) goto done;
      if (!strncmp(text, "Table ", 6) || !strncmp(text, "TABLE ", 6)) {
        free(t.caption);
        t.caption = text;
      } else
        free(text);
    }
  }
  if (!t.caption) t.caption = copy_string("");
  if (!t.caption) goto done;
  void* q = realloc(p->tables, (p->table_count + 1) * sizeof(*p->tables));
  if (!q) goto done;
  size_t tc = p->table_count;
  p->tables = q;
  p->table_count = tc + 1;
  npdf_tables(p)[tc] = t;
  npdf_memset_bytes(&t, 0, sizeof(t));
  for (size_t i = 0; i < nl; i++)
    if (inside(box, (lines[i].box.x0 + lines[i].box.x1) / 2,
               (lines[i].box.y0 + lines[i].box.y1) / 2))
      lines[i].used = 1;
  ok = 1;
done:
  table_destroy(&t);
  if (xs_slot[0]) free(xs_slot[0]);
  if (ys_slot[0]) free(ys_slot[0]);
  if (inferred_slot[0]) free(inferred_slot[0]);
  return ok;
}
static int tables(npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl, npdf_rule* __counted_by(nr) rules,
                  size_t nr) {
  if (nr > 12000) {
    p->warnings++;
    nr = 12000;
    rules = rules;
  }
  /* PDF producers often paint each cell border separately. Join collinear
   * segments before looking for full-width row separators. */
  for (size_t i = 0; i < nr; i++)
    if (fabs(rules[i].y0 - rules[i].y1) < .6) {
      double lo = fmin(rules[i].x0, rules[i].x1),
             hi = fmax(rules[i].x0, rules[i].x1);
      for (size_t j = 0; j < nr; j++)
        if (j != i && fabs(rules[j].y0 - rules[j].y1) < .6 &&
            fabs(rules[j].y0 - rules[i].y0) < 1.5) {
          double a = fmin(rules[j].x0, rules[j].x1),
                 b = fmax(rules[j].x0, rules[j].x1);
          if (a <= hi + 3 && b >= lo - 3) {
            lo = fmin(lo, a);
            hi = fmax(hi, b);
          }
        }
      rules[i].x0 = lo;
      rules[i].x1 = hi;
    }
  /* Connected ruling components, bounded independently of document size. */
  if (nr > 12000) {
    p->warnings++;
    nr = 12000;
    rules = rules;
  }
  npdf_rect* groups = calloc(nr ? nr : 1, sizeof(*groups));
  size_t* counts = calloc(nr ? nr : 1, sizeof(*counts));
  if (!groups || !counts) {
    free(groups);
    free(counts);
    return 0;
  }
  size_t ng = 0;
  int ok = 1;
  for (size_t i = 0; i < nr; i++) {
    npdf_rect b = {
        fmin(rules[i].x0, rules[i].x1), fmin(rules[i].y0, rules[i].y1),
        fmax(rules[i].x0, rules[i].x1), fmax(rules[i].y0, rules[i].y1)};
    size_t count = 1;
    for (size_t j = 0; j < ng;) {
      npdf_rect a = groups[j];
      if (b.x0 <= a.x1 + 4 && b.x1 >= a.x0 - 4 && b.y0 <= a.y1 + 4 &&
          b.y1 >= a.y0 - 4) {
        unite(&b, a);
        count += counts[j];
        groups[j] = groups[--ng];
        counts[j] = counts[ng];
        j = 0;
      } else
        j++;
    }
    groups[ng] = b;
    counts[ng++] = count;
  }
  /* Academic tables leave whitespace between ruled row groups. Merge only
   * components with matching full-width edges and a short vertical gap. */
  for (size_t i = 0; i < ng; i++)
    for (size_t j = i + 1; j < ng;) {
      npdf_rect *a = &groups[i], b = groups[j];
      double gap = fmax(b.y0 - a->y1, a->y0 - b.y1);
      if (fabs(a->x0 - b.x0) < 2 && fabs(a->x1 - b.x1) < 2 && gap < 16 &&
          a->x1 - a->x0 > 100) {
        unite(a, b);
        counts[i] += counts[j];
        groups[j] = groups[--ng];
        counts[j] = counts[ng];
        j = i + 1;
      } else
        j++;
    }
  for (size_t i = 0; i < ng && ok; i++) {
    npdf_rect b = groups[i];
    if (counts[i] >= 4 && b.x1 - b.x0 > 40 && b.y1 - b.y0 > 12 &&
        b.y1 - b.y0 < p->height * .95)
      ok = build_table(p, lines, nl, rules, nr, b, 1);
  }
  /* A borderless candidate needs at least three consecutive aligned rows with
   * large internal gaps. Ordinary prose columns are excluded by long runs. */
  for (size_t i = 0; i < nl && ok;) {
    size_t start = i;
    npdf_rect b = empty_rect();
    size_t rows = 0;
    while (i < nl && !lines[i].used) {
      line* l = &lines[i];
      size_t gaps = 0;
      for (size_t j = 1; j < l->count; j++) {
        npdf_rect a = npdf_spans(p)[npdf_ids(l)[j - 1]].bounds,
                  z = npdf_spans(p)[npdf_ids(l)[j]].bounds;
        if (z.x0 - a.x1 > l->size * 1.8) gaps++;
      }
      if (!gaps || l->count > 160 || (rows && l->box.y0 - b.y1 > l->size * 2))
        break;
      unite(&b, l->box);
      rows++;
      i++;
    }
    int caption = 0;
    for (size_t j = 0; j < start; j++)
      if (lines[j].box.y1 <= b.y0 && b.y0 - lines[j].box.y1 < 45) {
        char* _Nullable _Owned __null_terminated label;
        __unsafe {
          label = line_text(p, npdf_ids_const_view(lines[j].ids, lines[j].count), lines[j].count);
        }
        if (label &&
            (!strncmp(label, "Table ", 6) || !strncmp(label, "TABLE ", 6)))
          caption = 1;
        free(label);
      }
    if (rows >= 3 && caption) {
      b.x0 -= 2;
      b.x1 += 2;
      b.y0 -= 2;
      b.y1 += 2;
      ok = build_table(p, lines, nl, rules, nr, b, 0);
    }
    if (i == start) i++;
  }
  free(groups);
  free(counts);
  return ok;
}
__unsafe static int add_block(npdf_page_layout* p, line* l, npdf_block_kind kind,
                     int col) {
  void* q = realloc(p->blocks, (p->block_count + 1) * sizeof(*p->blocks));
  if (!q) return 0;
  size_t bidx = p->block_count;
  p->blocks = q;
  p->block_count = bidx + 1;
  npdf_layout_block* b = &npdf_blocks(p)[bidx];
  npdf_memset_bytes(b, 0, sizeof(*b));
  b->bounds = l->box;
  b->kind = kind;
  b->table_index = UINT32_MAX;
  b->column = col;
  b->span_indices = malloc(l->count * sizeof(uint32_t));
  if (!b->span_indices) return 0;
  npdf_memcpy_bytes(b->span_indices, l->ids, l->count * sizeof(uint32_t));
  b->span_count = l->count;
  b->text = line_text(p, npdf_ids_const_view(l->ids, l->count), l->count);
  return b->text != NULL;
}
__unsafe static int block_order(const void* a, const void* b) {
  const npdf_layout_block *x = (const npdf_layout_block *)a; const npdf_layout_block *y = (const npdf_layout_block *)b;
  if (x->column != y->column) return x->column < y->column ? -1 : 1;
  if (x->bounds.y0 != y->bounds.y0) return x->bounds.y0 < y->bounds.y0 ? -1 : 1;
  return x->bounds.x0 < y->bounds.x0 ? -1 : x->bounds.x0 > y->bounds.x0;
}
__unsafe static int block_y_order(const void* a, const void* b) {
  const npdf_layout_block *x = (const npdf_layout_block *)a; const npdf_layout_block *y = (const npdf_layout_block *)b;
  if (x->bounds.y0 != y->bounds.y0) return x->bounds.y0 < y->bounds.y0 ? -1 : 1;
  return x->bounds.x0 < y->bounds.x0 ? -1 : x->bounds.x0 > y->bounds.x0;
}
__unsafe static void reading_order(npdf_page_layout* p, int columns, double split,
                          double body) {
  qsort(p->blocks, p->block_count, sizeof(*p->blocks), block_y_order);
  if (!columns) return;
  size_t start = 0;
  for (size_t i = 0; i < p->block_count; i++) {
    npdf_layout_block* b = &npdf_blocks(p)[i];
    if (b->bounds.x0 < split - body && b->bounds.x1 > split + body) {
      qsort(npdf_blocks(p) + start, i - start, sizeof(*p->blocks), block_order);
      start = i + 1;
    }
  }
  qsort(npdf_blocks(p) + start, p->block_count - start, sizeof(*p->blocks),
        block_order);
}
__unsafe static int table_blocks(npdf_page_layout* p, int columns, double split) {
  for (size_t i = 0; i < p->table_count; i++) {
    npdf_table* t = &npdf_tables(p)[i];
    npdf_buffer text = {0};
    for (uint32_t row = 0; row < t->rows; row++) {
      int first = 1;
      for (size_t j = 0; j < t->cell_count; j++) {
        const npdf_table_cell* c = &npdf_cells(t)[j];
        if (c->row != row || !c->row_span || !c->column_span) continue;
        if (!first) npdf_buffer_puts(&text, "\t");
        first = 0;
        npdf_buffer_puts(&text, c->text);
      }
      if (row + 1 < t->rows) npdf_buffer_puts(&text, "\n");
    }
    char* value = npdf_buffer_take(&text);
    if (!value) return 0;
    void* allocation =
        realloc(p->blocks, (p->block_count + 1) * sizeof(*p->blocks));
    if (!allocation) {
      free(value);
      return 0;
    }
    size_t bidx = p->block_count;
    p->blocks = allocation;
    p->block_count = bidx + 1;
    npdf_layout_block* b = &npdf_blocks(p)[bidx];
    npdf_memset_bytes(b, 0, sizeof(*b));
    b->kind = NPDF_BLOCK_TABLE;
    b->table_index = (uint32_t)i;
    b->bounds = t->bounds;
    b->text = value;
    b->column = columns && t->bounds.x0 > split ? 1 : 0;
    for (size_t j = 0; j < p->span_count; j++) {
      npdf_rect r = npdf_spans(p)[j].bounds;
      if (!inside(t->bounds, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2)) continue;
      void* ids =
          realloc(b->span_indices, (b->span_count + 1) * sizeof(uint32_t));
      if (!ids) return 0;
      b->span_indices = ids;
      npdf_span_indices(b)[b->span_count++] = (uint32_t)j;
    }
  }
  return 1;
}
__unsafe static int reconstruct(npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                       const npdf_rag_options* opts) {
  double body = 0;
  size_t chars = 0;
  for (size_t i = 0; i < nl; i++) {
    body += lines[i].size * lines[i].count;
    chars += lines[i].count;
  }
  body = chars ? body / chars : 12;
  /* Split lines across a persistent central gutter, not arbitrary indentations.
   */
  size_t gutter_rows = 0;
  double split = p->width / 2;
  for (size_t i = 0; i < nl; i++)
    if (!lines[i].used)
      for (size_t j = 1; j < lines[i].count; j++) {
        npdf_rect a = npdf_spans(p)[npdf_ids(&lines[i])[j - 1]].bounds,
                  b = npdf_spans(p)[npdf_ids(&lines[i])[j]].bounds;
        if (a.x1 < split && b.x0 > split && b.x0 - a.x1 > body * 1.5)
          gutter_rows++;
      }
  int columns = gutter_rows >= 5;
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines[i];
    if (l->used) continue;
    if (columns) {
      size_t cut = 0;
      while (cut < l->count && npdf_spans(p)[npdf_ids(l)[cut]].bounds.x0 < split) cut++;
      if (cut && cut < l->count &&
          npdf_spans(p)[npdf_ids(l)[cut]].bounds.x0 -
                  npdf_spans(p)[npdf_ids(l)[cut - 1]].bounds.x1 >
              body * 1.5) {
        line a = *l, b = *l;
        a.count = cut;
        b.ids = npdf_ids(l) + cut;
        b.count = l->count - cut;
        a.box = empty_rect();
        b.box = empty_rect();
        for (size_t j = 0; j < cut; j++)
          unite(&a.box, npdf_spans(p)[npdf_ids(&a)[j]].bounds);
        for (size_t j = 0; j < b.count; j++)
          unite(&b.box, npdf_spans(p)[npdf_ids(&b)[j]].bounds);
        if (!add_block(p, &a, NPDF_BLOCK_PARAGRAPH, 0) ||
            !add_block(p, &b, NPDF_BLOCK_PARAGRAPH, 1))
          return 0;
        continue;
      }
    }
    npdf_block_kind kind =
        l->size > body * 1.2 ? NPDF_BLOCK_HEADING : NPDF_BLOCK_PARAGRAPH;
    if (!add_block(p, l, kind, columns && l->box.x0 > split ? 1 : 0)) return 0;
    npdf_layout_block* b = &npdf_blocks(p)[p->block_count - 1];
    if (!b->text[0]) {
      free(b->text);
      free(b->span_indices);
      p->block_count--;
      p->blocks = p->blocks;
      continue;
    }
    if (!strncmp(b->text, "Fig.", 4) || !strncmp(b->text, "Figure ", 7) ||
        !strncmp(b->text, "Table ", 6))
      b->kind = NPDF_BLOCK_CAPTION;
    else if (!strncmp(b->text, "•", 3) || !strncmp(b->text, "- ", 2))
      b->kind = NPDF_BLOCK_LIST;
  }
  if (!table_blocks(p, columns, split)) return 0;
  reading_order(p, columns, split, body);
  /* Join adjacent prose lines conservatively; source spans remain available. */
  for (size_t i = 1; i < p->block_count;) {
    npdf_layout_block *a = &npdf_blocks(p)[i - 1], *b = &npdf_blocks(p)[i];
    double gap = b->bounds.y0 - a->bounds.y1;
    if (a->kind == NPDF_BLOCK_PARAGRAPH && b->kind == NPDF_BLOCK_PARAGRAPH &&
        a->column == b->column && gap >= -body * .25 && gap < body * .65 &&
        fabs(a->bounds.x0 - b->bounds.x0) < body * 1.5) {
      npdf_buffer text = {0};
      npdf_buffer_puts(&text, a->text);
      size_t n = text.size;
      int join = 0;
      if (n >= 2 && !npdf_memcmp_bytes(npdf_buf_data(&text) + n - 2, "\xc2\xad", 2)) {
        text.size -= 2;
        npdf_buf_data(&text)[text.size] = 0;
        join = 1;
      } else if (opts->join_visible_hyphens && n && npdf_buf_data(&text)[n - 1] == '-' &&
                 b->text[0] >= 'a' && b->text[0] <= 'z') {
        text.size--; npdf_buf_data(&text)[text.size] = 0;
        join = 1;
      }
      if (!join) npdf_buffer_puts(&text, " ");
      npdf_buffer_puts(&text, b->text);
      char* s = npdf_buffer_take(&text);
      if (!s) return 0;
      void* q = realloc(a->span_indices,
                        (a->span_count + b->span_count) * sizeof(uint32_t));
      if (!q) {
        free(s);
        return 0;
      }
      a->span_indices = q;
      npdf_memcpy_bytes(npdf_span_indices(a) + a->span_count, npdf_span_indices(b),
             b->span_count * sizeof(uint32_t));
      a->span_count += b->span_count;
      free(a->text);
      a->text = s;
      unite(&a->bounds, b->bounds);
      free(b->text);
      free(b->span_indices);
      npdf_memmove_bytes(b, b + 1, (p->block_count - i - 1) * sizeof(*b));
      p->block_count--;
      p->blocks = p->blocks;
    } else
      i++;
  }
  npdf_buffer text = {0};
  for (size_t i = 0; i < p->block_count; i++) {
    if (i) npdf_buffer_puts(&text, "\n\n");
    npdf_buffer_puts(&text, npdf_blocks(p)[i].text);
  }
  p->text = npdf_buffer_take(&text);
  return p->text != NULL;
}
void npdf_rag_options_init(npdf_rag_options* o) {
  if (o) {
    npdf_memset_bytes(o, 0, sizeof(*o));
    o->struct_size = sizeof(*o);
    o->chunk_characters = 2000;
    o->overlap_characters = 200;
    o->cache_bytes = 32u * 1024u * 1024u;
    o->detect_tables = 1;
  }
}
__unsafe void npdf_page_layout_destroy(npdf_page_layout* _Owned p) {
  if (!p) return;
  free(p->raw_text);
  free(p->text);
  for (size_t i = 0; i < p->span_count; i++) free(npdf_spans(p)[i].text);
  free(p->spans);
  for (size_t i = 0; i < p->block_count; i++) {
    free(npdf_blocks(p)[i].text);
    free(npdf_blocks(p)[i].span_indices);
  }
  free(p->blocks);
  for (size_t i = 0; i < p->table_count; i++) table_destroy(&npdf_tables(p)[i]);
  free(p->tables);
  free(p);
}
__unsafe int npdf_document_extract_page_layout(npdf_document* doc, uint32_t index,
                                      const npdf_rag_options* _Nullable options,
                                      npdf_page_layout* _Owned _Nullable *out) {
  __unsafe {
  line *_Nullable lines_slot[1] = {NULL};
  size_t nl_slot[1] = {0};
  if (!out) return 0;
  *out = NULL;
  npdf_rag_options eff;
  if (options) {
    eff = *options;
  } else {
    npdf_rag_options_init(&eff);
  }
  if (eff.struct_size != sizeof(eff)) return 0;
  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, index, &page)) return 0;
  npdf_text_page_data d = {0};
  npdf_page_layout* p = calloc(1, sizeof(*p));
  sort_span* sort = NULL;
  int ok = 0;
  npdf_buffer raw = {0};
  if (!p || !npdf_text_collect(doc, &page, &d)) goto done;
  p->page_index = index;
  p->unmapped_characters = d.unmapped;
  p->warnings = d.warnings;
  double m[6];
  view_matrix(&page, m, &p->width, &p->height);
  if (!isfinite(p->width) || !isfinite(p->height) || p->width <= 0 ||
      p->height <= 0)
    goto done;
  p->spans = calloc(d.count ? d.count : 1, sizeof(*p->spans));
  p->span_count = d.count;
  sort = calloc(d.count ? d.count : 1, sizeof(*sort));
  if (!p->spans || !sort) goto done;
  for (size_t i = 0; i < d.count; i++) {
    npdf_text_glyph* g = &npdf_d_glyphs(&d)[i];
    npdf_layout_span* s = &npdf_spans(p)[i];
    s->text = g->text;
    g->text = NULL;
    s->bounds = empty_rect();
    s->font_size = g->size * hypot(m[0], m[1]);
    s->font_id = g->font_id;
    s->source_index = g->source_index;
    s->vertical = g->vertical;
    s->unmapped = g->unmapped;
    for (int j = 0; j < 4; j++) {
      npdf_matrix_point(m, g->quad[j * 2], g->quad[j * 2 + 1], &s->quad[j * 2],
                        &s->quad[j * 2 + 1]);
      npdf_rect r = {s->quad[j * 2], s->quad[j * 2 + 1], s->quad[j * 2],
                     s->quad[j * 2 + 1]};
      unite(&s->bounds, r);
    }
    double bx, by;
    npdf_matrix_point(m, g->x, g->y, &bx, &by);
    sort[i] = (sort_span){(uint32_t)i, s->bounds.x0, by, s->font_size};
    if (i) {
      npdf_text_glyph* prev = &npdf_d_glyphs(&d)[i - 1];
      if (fabs(g->y - prev->y) > fmax(1, g->size * .4))
        npdf_buffer_puts(&raw, "\n");
      else if (g->x - prev->x - prev->advance_x > g->size * .12)
        npdf_buffer_puts(&raw, " ");
    }
    npdf_buffer_puts(&raw, s->text);
  }
  p->raw_text = npdf_buffer_take(&raw);
  if (!p->raw_text) goto done;
  for (size_t i = 0; i < d.rule_count; i++) {
    npdf_rule* r = &npdf_d_rules(&d)[i];
    double a, b;
    npdf_matrix_point(m, r->x0, r->y0, &a, &b);
    r->x0 = a;
    r->y0 = b;
    npdf_matrix_point(m, r->x1, r->y1, &a, &b);
    r->x1 = a;
    r->y1 = b;
  }
  size_t sort_n = d.count ? d.count : 1;
  sort_span *__bidi_indexable sortv =
      NPDF_VIEW(sort_span *, sort, sort_n);
  npdf_qsort_spans(sort, d.count, compare_span);
  for (size_t i = 0; i < d.count;) {
    size_t j = i + 1;
    double tol = fmax(1, sortv[i].size * .25);
    while (j < d.count && fabs(sortv[j].y - sortv[i].y) <= tol) j++;
    npdf_qsort_spans(sortv + i, (size_t)(j - i), compare_x);
    if (!push_line(lines_slot, nl_slot, sortv + i, j - i, p)) goto done;
    i = j;
  }
  line* lines = lines_slot[0];
  size_t nl = nl_slot[0];
  line *__bidi_indexable lines_v =
      NPDF_VIEW(line *, lines, nl ? nl : 1);
  if (eff.detect_tables &&
      !tables(p, lines_v, nl,
              NPDF_VIEW(npdf_rule *, d.rules,
                        d.rule_count ? d.rule_count : 1),
              d.rule_count))
    goto done;
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines_v[i];
    size_t keep = 0;
    l->box = empty_rect();
    for (size_t j = 0; j < l->count; j++) {
      npdf_rect b = npdf_spans(p)[npdf_ids(l)[j]].bounds;
      int in_table = 0;
      for (size_t k = 0; k < p->table_count; k++)
        if (inside(npdf_tables(p)[k].bounds, (b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2))
          in_table = 1;
      if (!in_table) {
        npdf_ids(l)[keep++] = npdf_ids(l)[j];
        unite(&l->box, b);
      }
    }
    l->count = keep;
    l->used = !keep;
  }
  if (!reconstruct(p, lines_v, nl, &eff)) goto done;
  *out = p;
  p = NULL;
  ok = 1;
done:;
  /* Read the slots, not `lines`/`nl`: an early `goto done` jumps past their
   * initialization, and the slots are set before the first goto. */
  line *_Nullable _Unchecked lines_done = lines_slot[0];
  size_t nl_done = nl_slot[0];
  if (lines_done) {
    line *__bidi_indexable lv_done =
        NPDF_VIEW(line *, lines_done, nl_done ? nl_done : 1);
    for (size_t i = 0; i < nl_done; i++) free(lv_done[i].ids);
    free(lines_done);
  }
  free(sort);
  npdf_page_layout_destroy(p);
  npdf_text_page_data_destroy(&d);
  npdf_value_destroy(&page);
  return ok;
  }
}
