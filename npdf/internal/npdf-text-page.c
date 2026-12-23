/* SPDX-License-Identifier: Apache-2.0
 * npdf-text-page.c — see npdf-text-page.h */
#include "npdf-text-page.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-analysis.h"
#include "npdf-render.h"
#include "npdf-text-util.h"

#define NPDF_TEXT_PAGE_MAX 4000000u
#define NPDF_QUERY_MAX 1024u
/* How far back to look for the same text drawn again to look bold or raised. */
#define NPDF_TWICE_WINDOW 256u

/* Where the text goes on after a character. */
typedef struct {
  int valid;
  double x, y;   /* the end of the last character */
  double dx, dy; /* the direction of writing */
  double size;
  uint32_t line;
} text_pen;

static int is_space(uint32_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xa0 || (c >= 0x2000 && c <= 0x200b) ||
         c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}
/* Written without spaces between words. */
static int is_cjk(uint32_t c) {
  return (c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xf900 && c <= 0xfaff) ||
         (c >= 0xfe30 && c <= 0xfe4f) || (c >= 0xff00 && c <= 0xffef) ||
         (c >= 0x20000 && c <= 0x3ffff);
}
static int is_hyphen(uint32_t c) { return c == '-' || c == 0xad || c == 0x2010; }

/* The same for characters that people don't tell apart when they search. */
static uint32_t fold(uint32_t c, int case_sensitive) {
  if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;
  if (is_space(c)) return ' ';
  if (c == 0xad || c == 0x2010 || c == 0x2011) return '-';
  if (c == 0x2018 || c == 0x2019) return '\'';
  if (c == 0x201c || c == 0x201d) return '"';
  if (case_sensitive) return c;
  if (c >= 'A' && c <= 'Z') return c + 32;
  if (c < 0xc0) return c;
  if (c <= 0xde) return c == 0xd7 ? c : c + 32;
  if (c >= 0x100 && c <= 0x17e) {
    if (c == 0x130 || c == 0x131 || c == 0x138 || c == 0x149) return c;
    if (c == 0x178) return 0xff;
    const int odd_is_capital = (c >= 0x139 && c <= 0x148) || c >= 0x179;
    return (c & 1) == (uint32_t)odd_is_capital ? c + 1 : c;
  }
  if (c >= 0x391 && c <= 0x3a9) return c + 32;
  if (c == 0x3c2) return 0x3c3;
  if (c >= 0x410 && c <= 0x42f) return c + 32;
  if (c >= 0x400 && c <= 0x40f) return c + 80;
  return c;
}

/* The letters of a ligature, or the character itself. Returns how many. */
static size_t letters(uint32_t c, uint32_t out[3]) {
  out[0] = c;
  if (c < 0xfb00 || c > 0xfb06) return 1;
  if (c >= 0xfb05) {
    out[0] = 's';
    out[1] = 't';
    return 2;
  }
  size_t n = 0;
  out[n++] = 'f';
  if (c == 0xfb00 || c >= 0xfb03) out[n++] = 'f';
  if (c == 0xfb01 || c == 0xfb03) out[n++] = 'i';
  if (c == 0xfb02 || c == 0xfb04) out[n++] = 'l';
  return n;
}

static int push(npdf_text_page *p, const npdf_text_char *c) {
  if (p->count >= NPDF_TEXT_PAGE_MAX) return 0;
  if (p->count == p->capacity) {
    const size_t cap = p->capacity ? p->capacity * 2 : 256;
    npdf_text_char *__single _Owned _Nullable __counted_by_or_null(cap) bigger =
        (npdf_text_char *)calloc(cap, sizeof(npdf_text_char));
    if (!bigger) return 0;
    const npdf_text_char *_Nullable __bidi_indexable old = p->chars;
    for (size_t i = 0; old && i < p->count; ++i) bigger[i] = old[i];
    free(_Take(p->chars));
    p->capacity = cap;
    p->chars = bigger;
  }
  npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!v) return 0;
  v[p->count++] = *c;
  return 1;
}

static void shown_point(const double to_page[6], double *x, double *y) {
  const double det = to_page[0] * to_page[3] - to_page[1] * to_page[2];
  const double dx = *x - to_page[4], dy = *y - to_page[5];
  *x = (to_page[3] * dx - to_page[2] * dy) / det;
  *y = (to_page[0] * dy - to_page[1] * dx) / det;
}

/* Text drawn twice, almost in the same place, is read once. */
static int is_twice(const npdf_text_page *p, const npdf_text_char *c) {
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!v) return 0;
  const float near_by = c->size * 0.1f;
  const size_t from = p->count > NPDF_TWICE_WINDOW ? p->count - NPDF_TWICE_WINDOW : 0;
  for (size_t i = p->count; i > from; --i) {
    const npdf_text_char *o = &v[i - 1];
    if (o->unicode == c->unicode && !o->added && fabsf(o->quad[0] - c->quad[0]) < near_by &&
        fabsf(o->quad[1] - c->quad[1]) < near_by && fabsf(o->quad[4] - c->quad[4]) < near_by &&
        fabsf(o->quad[5] - c->quad[5]) < near_by)
      return 1;
  }
  return 0;
}

/* Add the space or line end between the last character and one that begins at x, y. */
static int separate(npdf_text_page *p, text_pen *pen, const npdf_text_char *next, double x,
                    double y, double dx, double dy) {
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!pen->valid || !p->count || !v) return 1;
  const npdf_text_char last = v[p->count - 1];
  const double size = fmax(pen->size, next->size);
  const double gx = x - pen->x, gy = y - pen->y;
  const double along = gx * pen->dx + gy * pen->dy, across = gx * pen->dy - gy * pen->dx;
  npdf_text_char c = {0};
  c.added = 1;
  c.size = next->size;
  c.font_id = next->font_id;
  c.vertical = next->vertical;
  c.line = pen->line;
  if (last.vertical != next->vertical || pen->dx * dx + pen->dy * dy < 0.95 ||
      fabs(across) > size * 0.5 || along > size * 2 || along < -size * 0.6) {
    c.unicode = '\n';
    pen->line++;
    return push(p, &c);
  }
  if (is_space(last.unicode) || is_space(next->unicode)) return 1;
  if (along <= size * (is_cjk(last.unicode) && is_cjk(next->unicode) ? 0.5 : 0.16)) return 1;
  c.unicode = ' ';
  /* From the edge of one character to the edge of the other. */
  const float *a = last.quad, *b = next->quad;
  if (next->vertical) {
    const float q[8] = {b[6], b[7], b[4], b[5], a[2], a[3], a[0], a[1]};
    for (int i = 0; i < 8; ++i) c.quad[i] = q[i];
  } else {
    const float q[8] = {a[2], a[3], b[0], b[1], b[6], b[7], a[4], a[5]};
    for (int i = 0; i < 8; ++i) c.quad[i] = q[i];
  }
  return push(p, &c);
}

__unsafe static int add_glyph(npdf_text_page *p, text_pen *pen, const npdf_page_view *view,
                              const npdf_text_glyph *g) {
  if (!g->text) return 1;
  double q[8];
  for (int i = 0; i < 4; ++i) {
    q[i * 2] = g->quad[i * 2];
    q[i * 2 + 1] = g->quad[i * 2 + 1];
    shown_point(view->to_page, &q[i * 2], &q[i * 2 + 1]);
  }
  for (int i = 0; i < 8; ++i)
    if (!isfinite(q[i]) || fabs(q[i]) > 1e9) return 1;
  /* What the page cuts off is not shown. */
  const double cx = (q[0] + q[4]) / 2, cy = (q[1] + q[5]) / 2;
  if (cx < 0 || cy < 0 || cx > view->width || cy > view->height) return 1;
  double x = g->x, y = g->y, ex = g->x + g->advance_x, ey = g->y + g->advance_y;
  shown_point(view->to_page, &x, &y);
  shown_point(view->to_page, &ex, &ey);
  /* Along the writing: the lower edge, or down the side. */
  double dx = g->vertical ? q[0] - q[6] : q[2] - q[0];
  double dy = g->vertical ? q[1] - q[7] : q[3] - q[1];
  double length = hypot(dx, dy);
  if (length < 1e-6) {
    dx = -(q[7] - q[1]);
    dy = q[6] - q[0];
    length = hypot(dx, dy);
  }
  if (length < 1e-9) return 1;
  dx /= length;
  dy /= length;
  const double unit = hypot(view->to_page[0], view->to_page[1]);

  const size_t bytes = strlen(g->text);
  const uint8_t *__bidi_indexable text = NPDF_VIEW(const uint8_t *, g->text, bytes + 1);
  size_t total = 0, at = 0;
  while (at < bytes) {
    uint32_t l[3];
    total += letters(npdf_utf8_next(text, bytes, &at), l);
  }
  size_t k = 0;
  at = 0;
  while (at < bytes) {
    uint32_t l[3];
    const size_t n = letters(npdf_utf8_next(text, bytes, &at), l);
    for (size_t j = 0; j < n; ++j, ++k) {
      npdf_text_char c = {0};
      c.unicode = is_space(l[j]) ? ' ' : l[j];
      if (c.unicode < 0x20) continue;
      c.size = (float)(g->size / unit);
      c.font_id = g->font_id;
      c.vertical = g->vertical != 0;
      /* An equal part of the glyph. */
      const double a = (double)k / (double)total, b = (double)(k + 1) / (double)total;
      for (int i = 0; i < 2; ++i) {
        if (g->vertical) {
          c.quad[6 + i] = (float)(q[6 + i] + (q[i] - q[6 + i]) * a);
          c.quad[4 + i] = (float)(q[4 + i] + (q[2 + i] - q[4 + i]) * a);
          c.quad[i] = (float)(q[6 + i] + (q[i] - q[6 + i]) * b);
          c.quad[2 + i] = (float)(q[4 + i] + (q[2 + i] - q[4 + i]) * b);
        } else {
          c.quad[i] = (float)(q[i] + (q[2 + i] - q[i]) * a);
          c.quad[2 + i] = (float)(q[i] + (q[2 + i] - q[i]) * b);
          c.quad[4 + i] = (float)(q[6 + i] + (q[4 + i] - q[6 + i]) * b);
          c.quad[6 + i] = (float)(q[6 + i] + (q[4 + i] - q[6 + i]) * a);
        }
      }
      if (total == 1 && is_twice(p, &c)) return 1;
      if (k == 0 && !separate(p, pen, &c, x, y, dx, dy)) return 0;
      c.line = pen->line;
      if (!push(p, &c)) return 0;
    }
  }
  if (!k) return 1;
  pen->valid = 1;
  pen->x = ex;
  pen->y = ey;
  pen->dx = dx;
  pen->dy = dy;
  pen->size = g->size / unit;
  return 1;
}

__unsafe int npdf_document_text_page(npdf_document *doc, uint32_t index, npdf_text_page *out) {
  npdf_memset_bytes(out, 0, sizeof(*out));
  npdf_page_view view;
  if (!doc || !npdf_document_page_view(doc, index, &view)) return 0;
  out->width = view.width;
  out->height = view.height;
  npdf_value page;
  npdf_value_init(&page);
  npdf_text_page_data d;
  npdf_memset_bytes(&d, 0, sizeof(d));
  int ok = npdf_document_get_page(doc, index, &page) && npdf_text_collect(doc, &page, &d);
  npdf_value_destroy(&page);
  if (ok) {
    const npdf_text_glyph *__bidi_indexable glyphs =
        NPDF_VIEW(const npdf_text_glyph *, d.glyphs, d.capacity ? d.capacity : 1);
    text_pen pen = {0};
    for (size_t i = 0; ok && i < d.count; ++i) ok = add_glyph(out, &pen, &view, &glyphs[i]);
    npdf_text_page_data_destroy(&d);
  }
  if (!ok) npdf_text_page_destroy(out);
  return ok;
}

void npdf_text_page_destroy(npdf_text_page *_Empties p) {
  free(_Take(p->chars));
  p->capacity = 0;
  p->chars = NULL;
  p->count = 0;
}

/* Returns the character after the match that begins at `at`, 0 if there is none. */
static size_t match(const npdf_text_page *p, size_t at, const uint32_t *__counted_by(n) query,
                    size_t n, int case_sensitive) {
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!v) return 0;
  size_t i = at;
  for (size_t j = 0; j < n;) {
    if (i >= p->count) return 0;
    const uint32_t c = v[i].unicode;
    const uint32_t next = i + 1 < p->count ? v[i + 1].unicode : 0;
    if (query[j] == ' ') {
      if (!is_space(c)) return 0;
      while (i < p->count && is_space(v[i].unicode)) ++i;
      ++j;
      continue;
    }
    if (fold(c, case_sensitive) == query[j]) {
      ++i;
      ++j;
      continue;
    }
    if (i == at) return 0;
    const uint32_t before = v[i - 1].unicode;
    if (v[i].added && ((c == '\n' && is_hyphen(before)) || (is_cjk(before) && is_cjk(next)))) {
      ++i;
    } else if (c == 0xad || (is_hyphen(c) && next == '\n')) {
      ++i; /* only there because of the line end */
    } else {
      return 0;
    }
  }
  return i;
}

__unsafe static const uint8_t *__bidi_indexable query_bytes(const char *__null_terminated query,
                                                            size_t n) {
  return NPDF_VIEW(const uint8_t *, query, n + 1);
}

int npdf_text_page_find(const npdf_text_page *p, const char *__null_terminated query,
                        int case_sensitive, size_t from, size_t *first, size_t *last) {
  uint32_t wanted[NPDF_QUERY_MAX];
  size_t n = 0;
  const size_t bytes = strlen(query);
  const uint8_t *__bidi_indexable text = query_bytes(query, bytes);
  size_t at = 0;
  while (at < bytes) {
    uint32_t l[3];
    const size_t count = letters(npdf_utf8_next(text, bytes, &at), l);
    for (size_t j = 0; j < count; ++j) {
      const uint32_t c = fold(l[j], case_sensitive);
      if (c == ' ' && n && wanted[n - 1] == ' ') continue;
      if (n == NPDF_QUERY_MAX) return 0;
      wanted[n++] = c;
    }
  }
  if (!n) return 0;
  for (size_t i = from; i < p->count; ++i) {
    const size_t end = match(p, i, wanted, n, case_sensitive);
    if (!end) continue;
    *first = i;
    *last = end - 1;
    return 1;
  }
  return 0;
}

int npdf_text_page_nearest(const npdf_text_page *p, double x, double y, size_t *index,
                           double *distance) {
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!v) return 0;
  double best = INFINITY;
  for (size_t i = 0; i < p->count; ++i) {
    const npdf_text_char *c = &v[i];
    if (c->unicode == '\n') continue;
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (int k = 0; k < 4; ++k) {
      x0 = fmin(x0, c->quad[k * 2]);
      x1 = fmax(x1, c->quad[k * 2]);
      y0 = fmin(y0, c->quad[k * 2 + 1]);
      y1 = fmax(y1, c->quad[k * 2 + 1]);
    }
    const double dx = fmax(0, fmax(x0 - x, x - x1)), dy = fmax(0, fmax(y0 - y, y - y1));
    /* Lines run across the page if the lower edge does, or for vertical text the side. */
    const int from = c->vertical ? 6 : 0, to = c->vertical ? 0 : 2;
    const int level = fabsf(c->quad[to] - c->quad[from]) >= fabsf(c->quad[to + 1] - c->quad[from + 1]);
    const double off = level ? dy : dx; /* the line */
    const double d = hypot(level ? dx : dy, off * 4) + (off > 0 ? 1e6 : 0);
    if (d < best) {
      best = d;
      *index = i;
      *distance = hypot(dx, dy);
    }
  }
  return best < INFINITY;
}

size_t npdf_text_page_segment(const npdf_text_page *p, size_t first, size_t last, double quad[8],
                              int *visible) {
  *visible = 0;
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  if (!v || first >= p->count || last < first) return 0;
  if (last >= p->count) last = p->count - 1;
  double ux = 1, uy = 0, a0 = INFINITY, a1 = -INFINITY, b0 = INFINITY, b1 = -INFINITY;
  size_t i = first;
  for (; i <= last && v[i].line == v[first].line; ++i) {
    const npdf_text_char *c = &v[i];
    if (c->unicode == '\n') continue;
    if (!*visible) {
      const double dx = c->quad[2] - c->quad[0], dy = c->quad[3] - c->quad[1];
      const double length = hypot(dx, dy);
      if (length > 1e-6) {
        ux = dx / length;
        uy = dy / length;
      }
    }
    *visible = 1;
    for (int k = 0; k < 4; ++k) {
      const double x = c->quad[k * 2], y = c->quad[k * 2 + 1];
      const double a = x * ux + y * uy, b = y * ux - x * uy; /* b grows downwards */
      a0 = fmin(a0, a);
      a1 = fmax(a1, a);
      b0 = fmin(b0, b);
      b1 = fmax(b1, b);
    }
  }
  if (*visible) {
    const double a[4] = {a0, a1, a1, a0}, b[4] = {b1, b1, b0, b0};
    for (int k = 0; k < 4; ++k) {
      quad[k * 2] = a[k] * ux - b[k] * uy;
      quad[k * 2 + 1] = a[k] * uy + b[k] * ux;
    }
  }
  return i - first;
}

char *_Nullable _Owned __null_terminated npdf_text_page_copy(const npdf_text_page *p, size_t first,
                                                             size_t last) {
  const npdf_text_char *_Nullable __bidi_indexable v = p->chars;
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, "");
  for (size_t i = first; v && i <= last && i < p->count; ++i) {
    char utf8[4];
    const size_t n = npdf_utf8_encode(v[i].unicode, utf8);
    if (!npdf_buffer_append(&b, utf8, n)) break;
  }
  return npdf_buffer_take(&b);
}
