/*
 * lightvg/src/dirty.c — Dirty rectangle tracker
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightvg/dirty.h>
#include <stdint.h>
#include <string.h>

void lvg_dirty_init(lvg_dirty_t *d)  { memset(d, 0, sizeof(*d)); }
void lvg_dirty_reset(lvg_dirty_t *d) { d->count = 0; d->all = false; }
void lvg_dirty_mark_all(lvg_dirty_t *d) { d->all = true; d->count = 0; }

bool lvg_dirty_any(const lvg_dirty_t *d) { return d->all || d->count > 0; }

static inline int64_t dirty_area(const lvg_rect_t *r)
{
    return (int64_t)r->width * (int64_t)r->height;
}

/* Span [lo, hi) as a rect; width/height saturate to INT_MAX so a union of
 * huge rects cannot wrap negative. */
static int64_t dirty_clamp32(int64_t v)
{
    return v < INT32_MIN ? INT32_MIN : v > INT32_MAX ? INT32_MAX : v;
}

static lvg_rect_t dirty_rect_from64(int64_t x0, int64_t y0,
                                    int64_t x1, int64_t y1)
{
    int64_t w = x1 - x0, h = y1 - y0;
    if (w > INT32_MAX) w = INT32_MAX;
    if (h > INT32_MAX) h = INT32_MAX;
    return lvg_rect_make((int)x0, (int)y0, (int)w, (int)h);
}

static lvg_rect_t dirty_union(const lvg_rect_t *a, const lvg_rect_t *b)
{
    int64_t x0 = a->x < b->x ? a->x : b->x;
    int64_t y0 = a->y < b->y ? a->y : b->y;
    int64_t ax1 = (int64_t)a->x + a->width,  bx1 = (int64_t)b->x + b->width;
    int64_t ay1 = (int64_t)a->y + a->height, by1 = (int64_t)b->y + b->height;
    return dirty_rect_from64(x0, y0, ax1 > bx1 ? ax1 : bx1,
                             ay1 > by1 ? ay1 : by1);
}

/* Merge @n rects down to LVG_DIRTY_MAX_RECTS by repeatedly merging the pair
 * whose union adds the least area.  Unlike a global bounding-box merge this
 * keeps distant small damages apart, so one extra dirty widget cannot turn
 * the whole canvas into one giant redraw. */
static void dirty_merge_overflow(lvg_rect_t *LVG_COUNTED(total) rects, int total)
{
    int n = total;
    while (n > LVG_DIRTY_MAX_RECTS) {
        int best_i = 0, best_j = 1;
        int64_t best_cost = INT64_MAX;

        for (int i = 0; i < n; i++) {
            for (int j = i + 1; j < n; j++) {
                lvg_rect_t u = dirty_union(&rects[i], &rects[j]);
                int64_t cost = dirty_area(&u) - dirty_area(&rects[i]) -
                               dirty_area(&rects[j]);
                if (cost < best_cost) {
                    best_cost = cost;
                    best_i = i;
                    best_j = j;
                }
            }
        }

        rects[best_i] = dirty_union(&rects[best_i], &rects[best_j]);
        /* Remove best_j, never the last-used index i (i < j). */
        if (best_j != n - 1)
            rects[best_j] = rects[n - 1];
        n--;
    }
}

void lvg_dirty_add(lvg_dirty_t *LVG_NULLABLE d, const lvg_rect_t *LVG_NULLABLE r)
{
    if (!d || !r) return;
    if (d->all || lvg_rect_is_empty(r)) return;

    /* Skip if already fully covered by an existing rect. */
    for (int i = 0; i < d->count; i++) {
        const lvg_rect_t *e = &d->rects[i];
        if (r->x >= e->x && r->y >= e->y &&
            (int64_t)r->x + r->width  <= (int64_t)e->x + e->width &&
            (int64_t)r->y + r->height <= (int64_t)e->y + e->height)
            return;
    }

    if (d->count < LVG_DIRTY_MAX_RECTS) {
        d->rects[d->count++] = *r;
        return;
    }

    /* Overflow: consider the existing rects plus the new one and merge the
     * cheapest pair until we are back at capacity. */
    lvg_rect_t cand[LVG_DIRTY_MAX_RECTS + 1];
    for (int i = 0; i < d->count; i++)
        cand[i] = d->rects[i];
    cand[d->count] = *r;

    /* Every union the merge forms lies inside the candidates' bounding box.
     * If that box spans more than INT32_MAX on an axis a union's width or
     * height would saturate and drop damage (formal/LightVG/Dirty.lean), so
     * mark everything dirty instead. */
    int64_t bx0 = cand[0].x, by0 = cand[0].y;
    int64_t bx1 = (int64_t)cand[0].x + cand[0].width;
    int64_t by1 = (int64_t)cand[0].y + cand[0].height;
    for (int i = 1; i <= d->count; i++) {
        int64_t cx1 = (int64_t)cand[i].x + cand[i].width;
        int64_t cy1 = (int64_t)cand[i].y + cand[i].height;
        if (cand[i].x < bx0) bx0 = cand[i].x;
        if (cand[i].y < by0) by0 = cand[i].y;
        if (cx1 > bx1) bx1 = cx1;
        if (cy1 > by1) by1 = cy1;
    }
    if (bx1 - bx0 > INT32_MAX || by1 - by0 > INT32_MAX) {
        lvg_dirty_mark_all(d);
        return;
    }

    dirty_merge_overflow(cand, d->count + 1);

    for (int i = 0; i < LVG_DIRTY_MAX_RECTS; i++)
        d->rects[i] = cand[i];
    d->count = LVG_DIRTY_MAX_RECTS;
}

bool lvg_dirty_test(const lvg_dirty_t *d, const lvg_rect_t *r)
{
    if (d->all) return true;
    for (int i = 0; i < d->count; i++)
        if (lvg_rect_overlaps(r, &d->rects[i])) return true;
    return false;
}

lvg_rect_t lvg_dirty_bounds(const lvg_dirty_t *d, const lvg_rect_t *LVG_NULLABLE fallback)
{
    if (d->all) return fallback ? *fallback : lvg_rect_make(0,0,0,0);
    if (d->count == 0) return lvg_rect_make(0,0,0,0);

    int64_t x0 = d->rects[0].x, y0 = d->rects[0].y;
    int64_t x1 = x0 + d->rects[0].width, y1 = y0 + d->rects[0].height;
    for (int i = 1; i < d->count; i++) {
        int64_t rx1 = (int64_t)d->rects[i].x + d->rects[i].width;
        int64_t ry1 = (int64_t)d->rects[i].y + d->rects[i].height;
        if (d->rects[i].x < x0) x0 = d->rects[i].x;
        if (d->rects[i].y < y0) y0 = d->rects[i].y;
        if (rx1 > x1) x1 = rx1;
        if (ry1 > y1) y1 = ry1;
    }
    return dirty_rect_from64(x0, y0, x1, y1);
}

void lvg_dirty_foreach(const lvg_dirty_t *d, const lvg_rect_t *bounds,
                       lvg_dirty_clip_fn fn, void *LVG_NULLABLE user)
{
    if (d->all) { fn(bounds, user); return; }
    for (int i = 0; i < d->count; i++) {
        lvg_rect_t clip = lvg_rect_intersect(bounds, &d->rects[i]);
        if (!lvg_rect_is_empty(&clip)) fn(&clip, user);
    }
}

void lvg_dirty_translate(lvg_dirty_t *dst, const lvg_dirty_t *src, int dx, int dy)
{
    *dst = *src;
    if (src->all) return;
    for (int i = 0; i < src->count; i++) {
        /* Shift in int64 and clamp both edges to the int range, so a rect
         * pushed past INT_MAX / INT_MIN is clipped instead of wrapping. */
        const lvg_rect_t *r = &src->rects[i];
        int64_t x0 = dirty_clamp32((int64_t)r->x + dx);
        int64_t y0 = dirty_clamp32((int64_t)r->y + dy);
        int64_t x1 = dirty_clamp32((int64_t)r->x + r->width + dx);
        int64_t y1 = dirty_clamp32((int64_t)r->y + r->height + dy);
        dst->rects[i] = dirty_rect_from64(x0, y0, x1, y1);
    }
}
