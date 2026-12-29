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
  uint32_t *_Nullable _Owned __counted_by_or_null(count) ids;
  size_t count;
  npdf_rect box;
  double size;
  int used;
} line;
typedef struct {
  double *_Owned _Nullable __counted_by_or_null(cap) vals;
  size_t count, cap;
} double_vec;
typedef struct {
  line *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t count, cap;
} line_vec;
static double *__bidi_indexable npdf_dvalues(double_vec *v) {
  if (!v->vals) abort();
  return v->vals;
}
static line *__bidi_indexable npdf_line_items(line_vec *lv) {
  if (!lv->items) abort();
  return lv->items;
}

static uint32_t *__bidi_indexable npdf_ids(line *l) {
  if (!l->ids) abort();
  return l->ids;
}

static npdf_layout_span *__bidi_indexable npdf_spans(const npdf_page_layout *p) {
  if (!p->spans) abort();
  return p->spans;
}
static npdf_layout_block *__bidi_indexable npdf_blocks(npdf_page_layout *p) {
  if (!p->blocks) abort();
  return p->blocks;
}
static npdf_table *__bidi_indexable npdf_tables(npdf_page_layout *p) {
  if (!p->tables) abort();
  return p->tables;
}
static npdf_table_cell *__bidi_indexable npdf_cells(npdf_table *t) {
  if (!t->cells) abort();
  return t->cells;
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
static int compare_span(const void* a, const void* b) {
  sort_span x, y;
  npdf_memcpy_bytes(&x, a, sizeof(x));
  npdf_memcpy_bytes(&y, b, sizeof(y));
  if (x.y != y.y) return x.y < y.y ? -1 : 1;
  return x.x < y.x ? -1 : x.x > y.x;
}
static void npdf_qsort_spans(sort_span *__bidi_indexable base, size_t n,
                             int (*cmp)(const void*, const void*)) {
  qsort(base, n, sizeof(sort_span), cmp);
}
__unsafe static void line_array_destroy(
    line *_Nullable __counted_by_or_null(n) _Owned items, size_t n) {
  if (items)
    for (size_t i = 0; i < n; i++) free(_Take(items[i].ids));
  free(items);
}
static void line_move(line *dst, line *src) {
  dst->box = src->box;
  dst->size = src->size;
  dst->used = src->used;
  uint32_t *ids = _Take(src->ids);
  free(_Take(dst->ids));
  dst->count = src->count;
  dst->ids = ids;
  src->ids = NULL;
  src->count = 0;
}

static int compare_x(const void* a, const void* b) {
  sort_span x, y;
  npdf_memcpy_bytes(&x, a, sizeof(x));
  npdf_memcpy_bytes(&y, b, sizeof(y));
  return x.x < y.x ? -1 : x.x > y.x;
}
static int compare_number(const void* a, const void* b) {
  double x, y;
  npdf_memcpy_bytes(&x, a, sizeof(x));
  npdf_memcpy_bytes(&y, b, sizeof(y));
  return x < y ? -1 : x > y;
}
static char* _Nullable _Owned __null_terminated copy_string(const char* s) {
  return npdf_strdup(s);
}
static int push_line(line_vec *lv,
                              sort_span* __counted_by(n) s, size_t n,
                     npdf_page_layout* p) {
  size_t old = lv->count;
  size_t newcap = old + 1;
  line *_Nullable old_items = _Take(lv->items);
  line *q = (line *)calloc(newcap, sizeof(*q));
  if (!q) {
    line_array_destroy(_Take(old_items), old);
    return 0;
  }
  if (old_items)
    for (size_t i = 0; i < old; i++) line_move(&q[i], &old_items[i]);
  line_array_destroy(_Take(old_items), old);
  lv->cap = newcap;
  lv->items = q;
  lv->count = old;
  line* l = &lv->items[old];
  free(_Take(l->ids));
  l->box = empty_rect();
  l->size = 0;
  l->used = 0;
    uint32_t *ids = malloc(n * sizeof(*ids));
    if (!ids) {
      lv->count = old;
      return 0;
    }
    l->count = n;
    l->ids = ids;
  for (size_t i = 0; i < n; i++) {
    npdf_ids(l)[i] = s[i].id;
    unite(&l->box, npdf_spans(p)[s[i].id].bounds);
    l->size += npdf_spans(p)[s[i].id].font_size;
  }
  l->size /= n;
  lv->count = old + 1;
  return 1;
}
/* Kana, Han and their punctuation do not need a synthetic word space. */
static int cjk_character(uint32_t cp) {
  return (cp >= 0x3000 && cp <= 0x30ff) || (cp >= 0x31f0 && cp <= 0x31ff) ||
         (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
         (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xff61 && cp <= 0xff9f) ||
         (cp >= 0x20000 && cp <= 0x2fa1f) || (cp >= 0x30000 && cp <= 0x323af);
}
static int cjk_boundary(const npdf_buffer *left, const char *__null_terminated right) {
  if (!left->size || !left->data || (uint8_t)right[0] < 0x80) return 0;
  size_t pos = left->size - 1;
  while (pos && ((uint8_t)left->data[pos] & 0xc0) == 0x80) pos--;
  if (!cjk_character(npdf_utf8_next_chars(left->data, left->size, &pos))) return 0;
  pos = 0;
  return cjk_character(npdf_utf8_next_chars(__null_terminated_to_indexable(right),
                                             strlen(right), &pos));
}

static char* _Nullable _Owned __null_terminated line_text(const npdf_page_layout* p,
                       const uint32_t* _Nullable __counted_by(count) ids,
                       size_t count) {
  npdf_buffer b = {0};
  if (ids)
    for (size_t i = 0; i < count; i++) {
      const npdf_layout_span* s = &npdf_spans(p)[ids[i]];
      if (i) {
        const npdf_layout_span* prev = &npdf_spans(p)[ids[i - 1]];
        double gap = s->bounds.x0 - prev->bounds.x1;
        if (gap > fmax(.5, s->font_size * .12) && b.size && b.data &&
            b.data[b.size - 1] != ' ' && s->text && s->text[0] != ' ' &&
            (gap > s->font_size * .5 || !cjk_boundary(&b, s->text)))
          npdf_buffer_puts(&b, " ");
      }
      npdf_buffer_puts(&b, s->text);
    }
  while (b.size && b.data && b.data[b.size - 1] == ' ') b.data[--b.size] = 0;
  size_t start = 0;
  while (start < b.size && b.data && b.data[start] == ' ') start++;
  if (start && b.data) {
    npdf_memmove_bytes(b.data, b.data + start, b.size - start + 1);
    b.size -= start;
  }
  return npdf_buffer_take(&b);
}
static void view_matrix(const npdf_value* page, double m[6], double* w,
                        double* h) {
  const npdf_value* box = npdf_value_dict_get_const(page, "CropBox");
  if (!box) box = npdf_value_dict_get_const(page, "MediaBox");
  double r[4] = {0, 0, 612, 792};
  if (box && box->kind == NPDF_VALUE_ARRAY && box->array.count >= 4)
    for (int i = 0; i < 4; i++) {
      const npdf_value *item = npdf_value_array_get_const(box, (size_t)i);
      if (item && item->kind == NPDF_VALUE_NUMBER)
        r[i] = npdf_value_as_real(item);
    }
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
static int coordinates(double_vec *v, double value) {
  if (!isfinite(value)) return 1;
  for (size_t i = 0; i < v->count; i++)
    if (fabs(npdf_dvalues(v)[i] - value) < 3.0) return 1;
  if (v->count == v->cap) {
    size_t newcap = v->cap ? v->cap * 2 : 8;
    double *q = (double *)calloc(newcap, sizeof(double));
    if (!q) return 0;
    for (size_t i = 0; i < v->count; i++) q[i] = npdf_dvalues(v)[i];
    double *old = _Take(v->vals);
    free(old);
    v->cap = newcap;
    v->vals = q;
  }
  npdf_dvalues(v)[v->count++] = value;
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
static int append_cell_text(npdf_table_cell* cell, const char* text,
                            int newline) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, cell->text);
  if (cell->text && cell->text[0] && text[0])
    npdf_buffer_puts(&b, newline ? "\n" : " ");
  npdf_buffer_puts(&b, text);
  char* _Nullable _Owned __null_terminated s = npdf_buffer_take(&b);
  if (!s) return 0;
  free(_Take(cell->text));
  cell->text = _Take(s);
  return 1;
}
__unsafe static void table_destroy(npdf_table* t) {
  for (size_t i = 0; i < t->cell_count; i++) free(npdf_cells(t)[i].text);
  free(t->cells);
  free(t->caption);
  npdf_memset_bytes(t, 0, sizeof(*t));
}
/* Repeated whitespace corridors supplement partial vertical rules. */
static int infer_columns(const npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                         npdf_rect box, double_vec *xs) {
  typedef struct {
    double lo, hi;
    size_t row;
  } gap;
  size_t gaps_cap = 0;
  gap *_Owned _Nullable gaps = NULL;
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
        if (ng >= gaps_cap) {
          size_t newcap = gaps_cap ? gaps_cap * 2 : 16;
          if (newcap < gaps_cap || newcap > SIZE_MAX / sizeof(gap)) {
            ok = 0;
            goto done;
          }
          gap *_Owned _Nullable q = calloc(newcap, sizeof(*q));
          if (!q) {
            ok = 0;
            goto done;
          }
          if (gaps) {
            for (size_t g = 0; g < ng; ++g) q[g] = gaps[g];
            free(_Take(gaps));
          }
          _Set(gaps, gaps_cap, _Take(q), newcap);
        }
        if (!gaps) {
          ok = 0;
          goto done;
        }
        gaps[ng++] = (gap){a->bounds.x1, b->bounds.x0, i};
      }
    }
  }
  gap *__bidi_indexable gv = gaps;
  if (!gv) {
    if (ng) ok = 0;
    goto done;
  }
  for (size_t i = 0; i < ng; i++) {
    double candidate = (gv[i].lo + gv[i].hi) / 2;
    size_t support = 0, last = SIZE_MAX;
    double lo = gv[i].lo, hi = gv[i].hi;
    for (size_t j = 0; j < ng; j++)
      if (candidate > gv[j].lo && candidate < gv[j].hi &&
          last != gv[j].row) {
        support++;
        last = gv[j].row;
        lo = fmax(lo, gv[j].lo);
        hi = fmin(hi, gv[j].hi);
      }
    if (support >= 2 && support * 3 >= rows) {
      candidate = (lo + hi) / 2;
      int duplicate = 0;
      for (size_t j = 0; j < xs->count; j++)
        if (npdf_dvalues(xs)[j] > lo - 2 && npdf_dvalues(xs)[j] < hi + 2) duplicate = 1;
      int cuts = 0;
      for (size_t k = 0; k < p->span_count; k++) {
        const npdf_layout_span* v = &npdf_spans(p)[k];
        if (v->text && v->text[0] != ' ' && v->bounds.y0 > box.y0 + v->font_size * 2 &&
            v->bounds.y1 < box.y1 && v->bounds.x0 < candidate - .3 &&
            v->bounds.x1 > candidate + .3)
          cuts = 1;
      }
      if (!duplicate && !cuts && !coordinates(xs, candidate)) {
        ok = 0;
        goto done;
      }
    }
  }
done:
  free(_Take(gaps));
  return ok;
}
__unsafe static int build_table(npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                       const npdf_rule* __counted_by(nr) rules, size_t nr, npdf_rect box,
                       int ruled) {
  double_vec xs = {0}, ys = {0}, inferred = {0};
  npdf_table t = {0};
  int ok = 0;
  if (!coordinates(&xs, box.x0) || !coordinates(&xs, box.x1) ||
      !coordinates(&ys, box.y0) || !coordinates(&ys, box.y1))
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
        if (coverage > (box.y1 - box.y0) * .5 && !coordinates(&xs, r->x0))
          goto done;
      }
      if (fabs(r->y0 - r->y1) < .6 &&
          fabs(r->x1 - r->x0) > (box.x1 - box.x0) * .45) {
        if (!coordinates(&ys, r->y0)) goto done;
      }
    }
  /* Without an interior vertical rule, require a nearby table label:
   * plot frames and axes alone are not evidence of tabular data. */
  if (xs.count <= 2 && ruled) {
    int label = 0;
    for (size_t i = 0; i < nl; i++)
      if (lines[i].box.y1 <= box.y0 + 1 && box.y0 - lines[i].box.y1 < 45 &&
          fabs(lines[i].box.x0 - box.x0) < 20) {
        char* _Nullable _Owned __null_terminated text = line_text(p, lines[i].ids, lines[i].count);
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
  if (xs.count <= 2 && !infer_columns(p, lines, nl, box, &xs)) goto done;
  /* Borderless tables use baseline rows; ruled tables keep multiline cells. */
  if (ys.count <= 2) {
    double previous = -1;
    for (size_t i = 0; i < nl; i++) {
      line* l = &lines[i];
      double y = (l->box.y0 + l->box.y1) / 2;
      if (!inside(box, (l->box.x0 + l->box.x1) / 2, y)) continue;
      if (previous >= 0 && y - previous > 2 &&
          !coordinates(&ys, (previous + y) / 2))
        goto done;
      previous = y;
    }
  }
  if (xs.count < 3 || ys.count < 3 || xs.count > 65 || ys.count > 1025) {
    ok = 1;
    goto done;
  }
  qsort(npdf_dvalues(&xs), xs.count, sizeof(double), compare_number);
  qsort(npdf_dvalues(&ys), ys.count, sizeof(double), compare_number);
  /* Numeric comparison tables often rule groups, not individual records.
   * Split rows only when most columns carry text on successive baselines;
   * multiline descriptions in a single column stay in one cell. */
  if (ruled && xs.count >= 4 && xs.count <= 9) {
    double previous = -1;
    for (size_t i = 0; i < nl; i++) {
      line* l = &lines[i];
      double cy = (l->box.y0 + l->box.y1) / 2;
      if (cy <= npdf_dvalues(&ys)[1] || cy >= box.y1) continue;
      unsigned occupied = 0;
      for (size_t j = 0; j < l->count; j++) {
        const npdf_layout_span* span = &npdf_spans(p)[npdf_ids(l)[j]];
        double cx = (span->bounds.x0 + span->bounds.x1) / 2;
        if (!span->text[0] || span->text[0] == ' ' || cx < box.x0 ||
            cx > box.x1)
          continue;
        size_t col = 0;
        while (col + 2 < xs.count && cx >= npdf_dvalues(&xs)[col + 1]) col++;
        occupied |= 1u << col;
      }
      size_t count = 0;
      for (unsigned bits = occupied; bits; bits >>= 1) count += bits & 1;
      if (count + 1 < xs.count - 1) {
        previous = -1;
        continue;
      }
      if (previous >= 0 && cy - previous > 3 && cy - previous < l->size * 2.2) {
        double boundary = (previous + cy) / 2;
        int exists = 0;
        for (size_t j = 0; j < ys.count; j++)
          if (fabs(npdf_dvalues(&ys)[j] - boundary) < 3) exists = 1;
        if (!exists && (!coordinates(&ys, boundary) ||
                        !coordinates(&inferred, boundary)))
          goto done;
      }
      previous = cy;
    }
    qsort(npdf_dvalues(&ys), ys.count, sizeof(double), compare_number);
  }
  t.rows = (uint32_t)(ys.count - 1);
  t.columns = (uint32_t)(xs.count - 1);
  t.bounds = box;
  t.page_index = p->page_index;
  t.table_index = (uint32_t)p->table_count;
  t.previous_page = t.previous_table = UINT32_MAX;
  size_t ncells = (xs.count - 1) * (ys.count - 1);
  t.cells = calloc(ncells, sizeof(*t.cells));
  t.cell_count = ncells;
  if (!t.cells) goto done;
  for (size_t row = 0; row + 1 < ys.count; row++)
    for (size_t col = 0; col + 1 < xs.count; col++) {
      npdf_table_cell* cell = &npdf_cells(&t)[row * (xs.count - 1) + col];
      cell->row = (uint32_t)row;
      cell->column = (uint32_t)col;
      cell->row_span = cell->column_span = 1;
      cell->bounds = (npdf_rect){npdf_dvalues(&xs)[col], npdf_dvalues(&ys)[row], npdf_dvalues(&xs)[col + 1], npdf_dvalues(&ys)[row + 1]};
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
    while (row + 2 < ys.count && cy >= npdf_dvalues(&ys)[row + 1]) row++;
    for (size_t col = 0; col + 1 < xs.count; col++) {
      if (!l->count) continue;
      size_t lc;
      uint32_t* __counted_by(lc) ids;
      size_t tmp_n = l->count;
      uint32_t* ids_raw = (uint32_t *)malloc(tmp_n * sizeof(*ids_raw));
      if (!ids_raw) goto done;
      lc = tmp_n;
      ids = ids_raw;
      size_t n = 0;
      for (size_t j = 0; j < lc; j++) {
        npdf_rect r = npdf_spans(p)[npdf_ids(l)[j]].bounds;
        double cx = (r.x0 + r.x1) / 2;
        if (cx >= npdf_dvalues(&xs)[col] - .1 && cx < npdf_dvalues(&xs)[col + 1] - .1) ids[n++] = npdf_ids(l)[j];
      }
      if (n) {
        char* _Nullable _Owned __null_terminated text = line_text(p, ids, n);
        if (!text) {
          free(ids_raw);
          goto done;
        }
        npdf_table_cell* cell = &npdf_cells(&t)[row * (xs.count - 1) + col];
        if (text[0] && !cell->text[0]) populated++;
        if (!append_cell_text(cell, text, 1)) {
          free(ids_raw);
          free(text);
          goto done;
        }
        free(text);
      }
      free(ids_raw);
    }
  }
  if (populated < 4 || populated * 4 < t.cell_count ||
      (t.rows < 10 && populated * 5 < t.cell_count * 3) ||
      (t.rows < 3 && t.columns > 2)) {
    ok = 1;
    goto done;
  }
  /* Merge vertically only where a ruled grid provides positive evidence. */
  if (ruled && ys.count > 3)
    for (size_t col = 0; col + 1 < xs.count; col++)
      for (size_t row = 0; row + 1 < ys.count; row++) {
        npdf_table_cell* cell = &npdf_cells(&t)[row * (xs.count - 1) + col];
        if (!cell->row_span) continue;
        while (row + cell->row_span + 1 < ys.count &&
               !covers(rules, nr, 1, npdf_dvalues(&ys)[row + cell->row_span],
                       (npdf_dvalues(&xs)[col] + npdf_dvalues(&xs)[col + 1]) / 2)) {
          int inferred_row = 0;
          for (size_t j = 0; j < inferred.count; j++)
            if (fabs(npdf_dvalues(&ys)[row + cell->row_span] - npdf_dvalues(&inferred)[j]) < 1)
              inferred_row = 1;
          if (inferred_row) break;
          npdf_table_cell* next =
              &npdf_cells(&t)[(row + cell->row_span) * (xs.count - 1) + col];
          if (!append_cell_text(cell, next->text, 1)) goto done;
          free(next->text);
          next->text = copy_string("");
          if (!next->text) goto done;
          next->row_span = 0;
          cell->row_span++;
          cell->bounds.y1 = npdf_dvalues(&ys)[row + cell->row_span];
        }
      }
  t.header_rows = 1;
  /* Reunite header cells split by inferred (unruled) boundaries when a text
   * span actually crosses the divider. Never infer spans from empty cells. */
  for (size_t row = 0; row + 1 < ys.count; row++)
    for (size_t col = 0; col + 2 < xs.count; col++) {
      npdf_table_cell* cell = &npdf_cells(&t)[row * (xs.count - 1) + col];
      if (!cell->column_span || !cell->row_span) continue;
      double boundary = npdf_dvalues(&xs)[col + 1];
      int crosses = 0;
      for (size_t j = 0; j < p->span_count; j++) {
        npdf_rect r = npdf_spans(p)[j].bounds;
        if (r.y0 >= npdf_dvalues(&ys)[row] - 1 && r.y1 <= npdf_dvalues(&ys)[row + 1] + 1 &&
            r.x0 < boundary - 1 && r.x1 > boundary + 1)
          crosses = 1;
      }
      if (crosses &&
          !covers(rules, nr, 0, boundary, (npdf_dvalues(&ys)[row] + npdf_dvalues(&ys)[row + 1]) / 2)) {
        npdf_table_cell* next = cell + 1;
        if (!append_cell_text(cell, next->text, 0)) goto done;
        free(next->text);
        next->text = copy_string("");
        if (!next->text) goto done;
        next->column_span = 0;
        cell->column_span++;
        cell->bounds.x1 = npdf_dvalues(&xs)[col + 2];
      }
    }
  for (size_t i = 0; i < nl; i++) {
    line* l = &lines[i];
    if (l->box.y1 <= box.y0 + 1 && box.y0 - l->box.y1 < 40) {
      char* _Nullable _Owned __null_terminated text = line_text(p, l->ids, l->count);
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
  free(_Take(xs.vals));
  free(_Take(ys.vals));
  free(_Take(inferred.vals));
  return ok;
}
static int tables(npdf_page_layout* p, line* __counted_by(nl) lines, size_t nl,
                  npdf_rule* __counted_by(rule_capacity) rules,
                  size_t nr, size_t rule_capacity) {
  (void)rule_capacity;
  if (nr > 12000) {
    p->warnings++;
    nr = 12000;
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
        char* _Nullable _Owned __null_terminated label =
            line_text(p, lines[j].ids, lines[j].count);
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
  uint32_t *ids = (uint32_t *)malloc(l->count * sizeof(uint32_t));
  if (!ids) return 0;
  b->span_count = l->count;
  b->span_indices = ids;
  npdf_memcpy_bytes(b->span_indices, l->ids, l->count * sizeof(uint32_t));
  b->text = line_text(p, l->ids, l->count);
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
  if (!p->block_count) return;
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
static int table_span_indices(const npdf_page_layout *p, npdf_layout_block *b) {
  /* Allocate once per table, keeping source span order for provenance. */
  size_t count = 0;
  for (size_t i = 0; i < p->span_count; i++) {
    npdf_rect r = npdf_spans(p)[i].bounds;
    if (inside(b->bounds, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2)) count++;
  }
  if (!count) return 1;
  uint32_t *_Owned _Nullable ids = calloc(count, sizeof(*ids));
  if (!ids) return 0;
  size_t next = 0;
  for (size_t i = 0; i < p->span_count; i++) {
    npdf_rect r = npdf_spans(p)[i].bounds;
    if (inside(b->bounds, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2))
      ids[next++] = (uint32_t)i;
  }
  free(_Take(b->span_indices));
  _Set(b->span_indices, b->span_count, _Take(ids), count);
  return 1;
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
    if (!table_span_indices(p, b)) return 0;
  }
  return 1;
}
static void move_block(npdf_layout_block *dst, npdf_layout_block *src) {
  dst->bounds = src->bounds;
  dst->kind = src->kind;
  dst->column = src->column;
  dst->table_index = src->table_index;
  free(_Take(dst->text));
  dst->text = _Take(src->text);
  free(_Take(dst->span_indices));
  size_t count = src->span_count;
  _Set(dst->span_indices, dst->span_count, _Take(src->span_indices), count);
  _Set(src->span_indices, src->span_count, NULL, 0);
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
  /* Count distinct rows supporting each possible gutter. Prefer the
   * midpoint on ties and ignore rows already assigned to ruled tables. */
  static const int percent[] = {50, 45, 55, 40, 60, 35, 65, 30, 70};
  enum { candidates = sizeof(percent) / sizeof(percent[0]) };
  size_t votes[candidates] = {0};
  for (size_t i = 0; i < nl; i++) {
    if (lines[i].used) continue;
    unsigned seen = 0;
    for (size_t j = 1; j < lines[i].count; j++) {
      double end = npdf_spans(p)[npdf_ids(&lines[i])[j - 1]].bounds.x1;
      double start = npdf_spans(p)[npdf_ids(&lines[i])[j]].bounds.x0;
      if (start - end <= body * 1.5) continue;
      for (size_t k = 0; k < candidates; k++) {
        double x = p->width * percent[k] / 100;
        if (end < x && x < start && !(seen & (1u << k))) {
          votes[k]++;
          seen |= 1u << k;
        }
      }
    }
  }
  size_t best = 0;
  for (size_t k = 1; k < candidates; k++)
    if (votes[k] > votes[best]) best = k;
  double split = p->width * percent[best] / 100;
  size_t gutter_rows = votes[best];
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
        a.ids = a.ids;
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
      free(_Take(b->span_indices));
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
  size_t kept = p->block_count ? 1 : 0;
  for (size_t i = 1; i < p->block_count; i++) {
    npdf_layout_block *a = &npdf_blocks(p)[kept - 1], *b = &npdf_blocks(p)[i];
    double gap = b->bounds.y0 - a->bounds.y1;
    if (a->kind == NPDF_BLOCK_PARAGRAPH && b->kind == NPDF_BLOCK_PARAGRAPH &&
        a->column == b->column && gap >= -body * .25 && gap < body * .65 &&
        fabs(a->bounds.x0 - b->bounds.x0) < body * 1.5) {
      npdf_buffer text = {0};
      npdf_buffer_puts(&text, a->text);
      size_t n = text.size;
      int join = 0;
      if (n >= 2 && text.data && !npdf_memcmp_bytes(text.data + n - 2, "\xc2\xad", 2)) {
        text.size -= 2;
        text.data[text.size] = 0;
        join = 1;
      } else if (opts->join_visible_hyphens && n && text.data && text.data[n - 1] == '-' &&
                 b->text[0] >= 'a' && b->text[0] <= 'z') {
        text.size--; text.data[text.size] = 0;
        join = 1;
      }
      if (!join && !cjk_boundary(&text, b->text)) npdf_buffer_puts(&text, " ");
      npdf_buffer_puts(&text, b->text);
      char* s = npdf_buffer_take(&text);
      if (!s) return 0;
      size_t old_count = a->span_count;
      size_t total_count = a->span_count + b->span_count;
      void* q = realloc(a->span_indices, total_count * sizeof(uint32_t));
      if (!q) {
        free(s);
        return 0;
      }
      a->span_count = total_count;
      a->span_indices = q;
      if (a->span_indices && b->span_indices)
        npdf_memcpy_bytes(a->span_indices + old_count, b->span_indices,
               b->span_count * sizeof(uint32_t));
      free(a->text);
      a->text = s;
      unite(&a->bounds, b->bounds);
      free(_Take(b->text));
      free(_Take(b->span_indices));
      _Set(b->span_indices, b->span_count, NULL, 0);
    } else {
      /* Keep the original count until success. Empty slots remain safe to
       * destroy if a later merge fails. */
      if (kept != i) move_block(&npdf_blocks(p)[kept], b);
      kept++;
    }
  }
  p->block_count = kept;
  p->blocks = p->blocks;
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
    free(_Take(npdf_blocks(p)[i].span_indices));
  }
  free(p->blocks);
  for (size_t i = 0; i < p->table_count; i++) table_destroy(&npdf_tables(p)[i]);
  free(p->tables);
  free(p);
}
int npdf_document_extract_page_layout(npdf_document* doc, uint32_t index,
                                      const npdf_rag_options* _Nullable options,
                                      npdf_page_layout* _Owned _Nullable *out) {
  line_vec lv = {0};
  if (!out) return 0;
  if (*out) npdf_page_layout_destroy(_Take(*out));
  npdf_rag_options eff;
  if (options) {
    eff = *options;
  } else {
    npdf_rag_options_init(&eff);
  }
  if (eff.struct_size != sizeof(eff)) return 0;
  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, index, &page)) {
    npdf_value_destroy(&page);
    return 0;
  }
  npdf_text_page_data d = {0};
  npdf_page_layout* p = calloc(1, sizeof(*p));
  size_t sort_n = 0;
  sort_span* __counted_by_or_null(sort_n) sort = NULL;
  sort_span *_Owned _Nullable sort_raw = NULL;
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
  size_t n_sort = d.count ? d.count : 1;
  sort_raw = (sort_span *)calloc(n_sort, sizeof(sort_span));
  if (!p->spans || !sort_raw) goto done;
  sort_n = n_sort;
  sort = sort_raw;
  (void)sort_n;
  for (size_t i = 0; i < d.count && d.glyphs; i++) {
    npdf_text_glyph* g = &d.glyphs[i];
    npdf_layout_span* s = &npdf_spans(p)[i];
    free(_Take(s->text));
    s->text = _Take(g->text);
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
      npdf_text_glyph* prev = &d.glyphs[i - 1];
      if (fabs(g->y - prev->y) > fmax(1, g->size * .4))
        npdf_buffer_puts(&raw, "\n");
      else if (g->x - prev->x - prev->advance_x > g->size * .12)
        npdf_buffer_puts(&raw, " ");
    }
    npdf_buffer_puts(&raw, s->text);
  }
  free(_Take(p->raw_text));
  p->raw_text = npdf_buffer_take(&raw);
  if (!p->raw_text) goto done;
  for (size_t i = 0; i < d.rule_count && d.rules; i++) {
    npdf_rule* r = &d.rules[i];
    double a, b;
    npdf_matrix_point(m, r->x0, r->y0, &a, &b);
    r->x0 = a;
    r->y0 = b;
    npdf_matrix_point(m, r->x1, r->y1, &a, &b);
    r->x1 = a;
    r->y1 = b;
  }
  npdf_qsort_spans(sort, d.count, compare_span);
  for (size_t i = 0; i < d.count;) {
    size_t j = i + 1;
    double tol = fmax(1, sort[i].size * .25);
    while (j < d.count && fabs(sort[j].y - sort[i].y) <= tol) j++;
    npdf_qsort_spans(sort + i, (size_t)(j - i), compare_x);
    if (!push_line(&lv, sort + i, j - i, p)) goto done;
    i = j;
  }
  size_t nl = lv.count;
  if (!lv.items) {
    line *_Owned _Nullable one = calloc(1, sizeof(line));
    if (!one) goto done;
    _Set(lv.items, lv.cap, _Take(one), 1);
  }
  line *__bidi_indexable lines_v = npdf_line_items(&lv);
  if (eff.detect_tables && d.rules &&
      !tables(p, lines_v, nl, d.rules, d.rule_count, d.rule_capacity))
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
    uint32_t *_Owned _Nullable kept_ids = _Take(l->ids);
    _Set(l->ids, l->count, _Take(kept_ids), keep);
    l->used = !keep;
  }
  if (!reconstruct(p, lines_v, nl, &eff)) goto done;
  *out = p;
  p = NULL;
  ok = 1;
done:;
  if (lv.items) line_array_destroy(_Take(lv.items), lv.count);
  free(_Take(sort_raw));
  npdf_page_layout_destroy(p);
  npdf_text_page_data_destroy(&d);
  npdf_value_destroy(&page);
  return ok;
}
