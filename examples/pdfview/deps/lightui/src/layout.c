/*
 * layout.c — Widget layout engine (flexbox-inspired)
 *
 * Two-pass algorithm:
 *   Pass 1 — Measure (bottom-up): compute _desired_w/_desired_h for every node.
 *   Pass 2 — Arrange (top-down): assign computed rect for every node.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <lightui/layout.h>
#include <lightui/widget_cache.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static inline int lui__max(int a, int b) { return a > b ? a : b; }
static inline int lui__min(int a, int b) { return a < b ? a : b; }

static inline int lui__clamp_size(int v, int lo, int hi)
{
    if (v < lo) v = lo;
    if (hi > 0 && v > hi) v = hi;
    return v;
}

static inline int lui__pad_h(const lui_edges_t *p) { return p->left + p->right; }
static inline int lui__pad_v(const lui_edges_t *p) { return p->top + p->bottom; }

/* -------------------------------------------------------------------------
 * API — tree management
 * ------------------------------------------------------------------------- */

void lui_widget_init(lui_widget_t *w)
{
    memset(w, 0, sizeof(*w));
    w->direction   = LUI_LAYOUT_COLUMN;
    w->width       = lvg_size_hug(0);
    w->height      = lvg_size_hug(0);
    w->align_items = LUI_ALIGN_START;
    w->align_self  = LUI_ALIGN_START;
    w->justify     = LUI_JUSTIFY_START;
}

void lui_widget_add_child(lui_widget_t *parent, lui_widget_t *child)
{
    if (!parent || !child) return;

    /* Reject cycles before detaching: invalid reparenting leaves the tree intact. */
    for (lui_widget_t *ancestor = parent; ancestor; ancestor = ancestor->parent)
        if (ancestor == child) return;

    /* Detach from old parent first */
    if (child->parent)
        lui_widget_remove(child);

    child->parent = parent;
    child->next_sibling = NULL;

    if (!parent->first_child) {
        parent->first_child = child;
    } else {
        lui_widget_t *last = parent->first_child;
        while (last->next_sibling)
            last = last->next_sibling;
        last->next_sibling = child;
    }
}

void lui_widget_remove(lui_widget_t *child)
{
    if (!child || !child->parent) return;

    lui_widget_t *parent = child->parent;

    if (parent->first_child == child) {
        parent->first_child = child->next_sibling;
    } else {
        lui_widget_t *prev = parent->first_child;
        while (prev && prev->next_sibling != child)
            prev = prev->next_sibling;
        if (prev)
            prev->next_sibling = child->next_sibling;
    }

    child->parent = NULL;
    child->next_sibling = NULL;
}

int lui_widget_child_count(const lui_widget_t *w)
{
    int count = 0;
    if (!w) return 0;
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        count++;
    return count;
}

lui_widget_t *lui_widget_child_at(const lui_widget_t *w, int index)
{
    if (!w || index < 0) return NULL;
    lui_widget_t *c = w->first_child;
    for (int i = 0; c && i < index; i++)
        c = c->next_sibling;
    return c;
}

/* -------------------------------------------------------------------------
 * Pass 1 — Measure (bottom-up)
 *
 * Computes _desired_w and _desired_h for each widget.
 * For HUG: desired = sum/max of children desired sizes + padding + spacing.
 * For FIXED: desired = value.
 * For FILL: desired = value (minimum), resolved later during arrange.
 * ------------------------------------------------------------------------- */

static void lui__measure(lui_widget_t *w)
{
    /* Measure children first (bottom-up) */
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__measure(c);

    int content_w = 0, content_h = 0;

    /* If the widget has an intrinsic size callback, use it */
    if (w->measure) {
        w->measure(w, &content_w, &content_h, w->measure_user);
    }

    /* Accumulate children sizes */
    int child_count = 0;
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling) {
        int cw = c->_desired_w + c->margin.left + c->margin.right;
        int ch = c->_desired_h + c->margin.top + c->margin.bottom;

        if (w->direction == LUI_LAYOUT_ROW) {
            content_w += cw;
            content_h = lui__max(content_h, ch);
        } else if (w->direction == LUI_LAYOUT_COLUMN) {
            content_w = lui__max(content_w, cw);
            content_h += ch;
        } else { /* STACK */
            content_w = lui__max(content_w, cw);
            content_h = lui__max(content_h, ch);
        }
        child_count++;
    }

    /* Add spacing between children */
    if (child_count > 1 && w->direction != LUI_LAYOUT_STACK) {
        int total_spacing = w->spacing * (child_count - 1);
        if (w->direction == LUI_LAYOUT_ROW)
            content_w += total_spacing;
        else
            content_h += total_spacing;
    }

    /* Resolve desired width */
    switch (w->width.mode) {
    case LUI_SIZE_FIXED:
        w->_desired_w = w->width.value;
        break;
    case LUI_SIZE_FILL:
        w->_desired_w = lui__max(w->width.value, content_w + lui__pad_h(&w->padding));
        break;
    case LUI_SIZE_HUG:
    default:
        w->_desired_w = lui__max(w->width.value, content_w + lui__pad_h(&w->padding));
        break;
    }

    /* Resolve desired height */
    switch (w->height.mode) {
    case LUI_SIZE_FIXED:
        w->_desired_h = w->height.value;
        break;
    case LUI_SIZE_FILL:
        w->_desired_h = lui__max(w->height.value, content_h + lui__pad_v(&w->padding));
        break;
    case LUI_SIZE_HUG:
    default:
        w->_desired_h = lui__max(w->height.value, content_h + lui__pad_v(&w->padding));
        break;
    }

    /* Apply min/max constraints */
    w->_desired_w = lui__clamp_size(w->_desired_w, w->min_width, w->max_width);
    w->_desired_h = lui__clamp_size(w->_desired_h, w->min_height, w->max_height);
}

/* -------------------------------------------------------------------------
 * Pass 2 — Arrange (top-down)
 *
 * Given that w->computed is already set (width/height), position children.
 * ------------------------------------------------------------------------- */

static void lui__arrange(lui_widget_t *w)
{
    int px_left   = w->padding.left;
    int px_top    = w->padding.top;
    int content_w = w->computed.width  - lui__pad_h(&w->padding);
    int content_h = w->computed.height - lui__pad_v(&w->padding);

    if (content_w < 0) content_w = 0;
    if (content_h < 0) content_h = 0;

    if (!w->first_child) return;

    /* Count children, total desired main-axis size, and total fill weight */
    int child_count = 0;
    int total_desired_main = 0;
    int total_fill_weight = 0;

    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling) {
        child_count++;
        int m_margin, c_margin;
        if (w->direction == LUI_LAYOUT_ROW) {
            m_margin = c->margin.left + c->margin.right;
            c_margin = c->margin.top + c->margin.bottom;
            if (c->width.mode == LUI_SIZE_FILL) {
                total_fill_weight += c->width.value;
                total_desired_main += c->width.value + m_margin; /* minimum */
            } else {
                total_desired_main += c->_desired_w + m_margin;
            }
            (void)c_margin;
        } else if (w->direction == LUI_LAYOUT_COLUMN) {
            m_margin = c->margin.top + c->margin.bottom;
            c_margin = c->margin.left + c->margin.right;
            if (c->height.mode == LUI_SIZE_FILL) {
                total_fill_weight += c->height.value;
                total_desired_main += c->height.value + m_margin;
            } else {
                total_desired_main += c->_desired_h + m_margin;
            }
            (void)c_margin;
        } else {
            /* STACK: no main-axis accumulation */
        }
    }

    int total_spacing = 0;
    if (child_count > 1 && w->direction != LUI_LAYOUT_STACK)
        total_spacing = w->spacing * (child_count - 1);

    int main_avail = (w->direction == LUI_LAYOUT_ROW ? content_w : content_h);
    int remaining = main_avail - total_desired_main - total_spacing;
    if (remaining < 0) remaining = 0;

    /* Compute justify offsets */
    int justify_start = 0;
    int justify_gap = 0;

    if (w->direction != LUI_LAYOUT_STACK && total_fill_weight == 0) {
        int used = total_desired_main + total_spacing;
        int slack = main_avail - used;
        if (slack < 0) slack = 0;

        switch (w->justify) {
        case LUI_JUSTIFY_CENTER:
            justify_start = slack / 2;
            break;
        case LUI_JUSTIFY_END:
            justify_start = slack;
            break;
        case LUI_JUSTIFY_BETWEEN:
            if (child_count > 1)
                justify_gap = slack / (child_count - 1);
            break;
        case LUI_JUSTIFY_EVENLY:
            if (child_count > 0) {
                int gap = slack / (child_count + 1);
                justify_start = gap;
                justify_gap = gap;
            }
            break;
        case LUI_JUSTIFY_START:
        default:
            break;
        }
    }

    /* Position each child */
    int cursor = (w->direction == LUI_LAYOUT_ROW ? px_left : px_top) + justify_start;

    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling) {
        int cw, ch;

        /* Resolve child width */
        if (c->width.mode == LUI_SIZE_FILL && w->direction == LUI_LAYOUT_ROW) {
            int share = total_fill_weight > 0
                ? (remaining * c->width.value) / total_fill_weight : 0;
            cw = c->width.value + share; /* minimum + share of remaining */
        } else if (c->width.mode == LUI_SIZE_FILL && w->direction != LUI_LAYOUT_ROW) {
            cw = content_w - c->margin.left - c->margin.right;
        } else {
            cw = c->_desired_w;
        }

        /* Resolve child height */
        if (c->height.mode == LUI_SIZE_FILL && w->direction == LUI_LAYOUT_COLUMN) {
            int share = total_fill_weight > 0
                ? (remaining * c->height.value) / total_fill_weight : 0;
            ch = c->height.value + share;
        } else if (c->height.mode == LUI_SIZE_FILL && w->direction != LUI_LAYOUT_COLUMN) {
            ch = content_h - c->margin.top - c->margin.bottom;
        } else {
            ch = c->_desired_h;
        }

        /* Apply min/max */
        cw = lui__clamp_size(cw, c->min_width, c->max_width);
        ch = lui__clamp_size(ch, c->min_height, c->max_height);

        /* Determine cross-axis alignment */
        lui_align_t cross_align = c->align_self != LUI_ALIGN_START
            ? c->align_self : w->align_items;

        /* Handle STRETCH on cross axis */
        if (cross_align == LUI_ALIGN_STRETCH) {
            if (w->direction == LUI_LAYOUT_ROW) {
                ch = content_h - c->margin.top - c->margin.bottom;
                ch = lui__clamp_size(ch, c->min_height, c->max_height);
            } else if (w->direction == LUI_LAYOUT_COLUMN) {
                cw = content_w - c->margin.left - c->margin.right;
                cw = lui__clamp_size(cw, c->min_width, c->max_width);
            }
        }

        if (cw < 0) cw = 0;
        if (ch < 0) ch = 0;

        /* Position */
        int cx, cy;

        if (w->direction == LUI_LAYOUT_ROW) {
            cx = cursor + c->margin.left;
            int cross_space = content_h - ch - c->margin.top - c->margin.bottom;
            if (cross_space < 0) cross_space = 0;
            switch (cross_align) {
            case LUI_ALIGN_CENTER:
                cy = px_top + c->margin.top + cross_space / 2;
                break;
            case LUI_ALIGN_END:
                cy = px_top + c->margin.top + cross_space;
                break;
            case LUI_ALIGN_STRETCH:
            case LUI_ALIGN_START:
            default:
                cy = px_top + c->margin.top;
                break;
            }
            cursor += c->margin.left + cw + c->margin.right + w->spacing + justify_gap;
        } else if (w->direction == LUI_LAYOUT_COLUMN) {
            cy = cursor + c->margin.top;
            int cross_space = content_w - cw - c->margin.left - c->margin.right;
            if (cross_space < 0) cross_space = 0;
            switch (cross_align) {
            case LUI_ALIGN_CENTER:
                cx = px_left + c->margin.left + cross_space / 2;
                break;
            case LUI_ALIGN_END:
                cx = px_left + c->margin.left + cross_space;
                break;
            case LUI_ALIGN_STRETCH:
            case LUI_ALIGN_START:
            default:
                cx = px_left + c->margin.left;
                break;
            }
            cursor += c->margin.top + ch + c->margin.bottom + w->spacing + justify_gap;
        } else {
            /* STACK: all children at padding origin */
            cx = px_left + c->margin.left;
            cy = px_top + c->margin.top;
        }

        c->computed = lvg_rect_make(cx, cy, cw, ch);

        /* Recurse */
        lui__arrange(c);
    }
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void lui_layout_compute(lui_widget_t *root, int avail_w, int avail_h)
{
    if (!root) return;

    /* Pass 1: measure */
    lui__measure(root);

    /* Resolve root size */
    int rw, rh;

    switch (root->width.mode) {
    case LUI_SIZE_FILL:   rw = avail_w; break;
    case LUI_SIZE_FIXED:  rw = root->width.value; break;
    case LUI_SIZE_HUG:
    default:              rw = lui__min(root->_desired_w, avail_w); break;
    }

    switch (root->height.mode) {
    case LUI_SIZE_FILL:   rh = avail_h; break;
    case LUI_SIZE_FIXED:  rh = root->height.value; break;
    case LUI_SIZE_HUG:
    default:              rh = lui__min(root->_desired_h, avail_h); break;
    }

    rw = lui__clamp_size(rw, root->min_width, root->max_width);
    rh = lui__clamp_size(rh, root->min_height, root->max_height);

    root->computed = lvg_rect_make(0, 0, rw, rh);

    /* Pass 2: arrange */
    lui__arrange(root);
}

lvg_rect_t lui_widget_absolute_rect(const lui_widget_t *w)
{
    if (!w) return lvg_rect_make(0, 0, 0, 0);

    int abs_x = w->computed.x;
    int abs_y = w->computed.y;

    /* Walk up the tree.  Each child's computed coords already include
     * the parent's padding offset, so we only add the parent's origin. */
    const lui_widget_t *p = w->parent;
    while (p) {
        abs_x += p->computed.x;
        abs_y += p->computed.y;
        p = p->parent;
    }

    return lvg_rect_make(abs_x, abs_y, w->computed.width, w->computed.height);
}

/* -------------------------------------------------------------------------
 * Animation
 * ------------------------------------------------------------------------- */

int lui_widget_animate_tree(lui_widget_t *root, float dt)
{
    if (!root) return 0;
    int changed = 0;

    if ((root->flags & LUI_WIDGET_ANIMATING) && root->animate) {
        if (root->animate(root, dt)) {
            lui_widget_invalidate(root);
            changed++;
        }
    }

    for (lui_widget_t *c = root->first_child; c; c = c->next_sibling)
        changed += lui_widget_animate_tree(c, dt);

    return changed;
}

bool lui_widget_has_animations(const lui_widget_t *root)
{
    if (!root) return false;
    if (root->flags & LUI_WIDGET_ANIMATING) return true;
    for (const lui_widget_t *c = root->first_child; c; c = c->next_sibling)
        if (lui_widget_has_animations(c)) return true;
    return false;
}

/* -------------------------------------------------------------------------
 * Drawing
 * ------------------------------------------------------------------------- */

void lui_widget_draw_tree(lui_widget_t *root, lvg_canvas_t *canvas)
{
    if (!root) return;

    /* Draw self first (painter's order: parent behind children) */
    if (root->draw)
        root->draw(root, canvas);

    /* A full tree draw covers every widget, so any pending dirty flag has
     * been satisfied.  Leaving flags set here makes the next incremental
     * frame collect a needlessly large dirty set. */
    root->flags &= ~(LUI_WIDGET_DIRTY | LUI_WIDGET_SUBTREE_DIRTY);

    /* If the widget handles its own children (e.g. scroll container), stop */
    if (root->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return;

    /* Draw children */
    for (lui_widget_t *c = root->first_child; c; c = c->next_sibling)
        lui_widget_draw_tree(c, canvas);
}

/* Recursive helper for timed drawing. Returns false if deadline expired. */
static bool lui__draw_tree_timed(lui_widget_t *root, lvg_canvas_t *canvas,
                                  lui_frame_clock_t *clk,
                                  lui_draw_stats_t *stats)
{
    if (!root) return true;

    /* Check deadline before drawing this widget */
    if (clk && lui_frame_clock_expired(clk)) {
        stats->skipped++;
        stats->timed_out = true;
        return false;
    }

    if (root->draw) {
        root->draw(root, canvas);
        stats->drawn++;
    }

    if (root->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return true;

    for (lui_widget_t *c = root->first_child; c; c = c->next_sibling) {
        if (!lui__draw_tree_timed(c, canvas, clk, stats))
            return false;
    }
    return true;
}

void lui_widget_draw_tree_timed(lui_widget_t *root, lvg_canvas_t *canvas,
                                  lui_frame_clock_t *clk,
                                  lui_draw_stats_t *stats)
{
    lui_draw_stats_t local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));

    /* NULL clock = no deadline, same as regular draw_tree */
    if (!clk) {
        lui_widget_draw_tree(root, canvas);
        return;
    }

    lui__draw_tree_timed(root, canvas, clk, stats);
}

/* -------------------------------------------------------------------------
 * Dirty-rect rendering
 * ------------------------------------------------------------------------- */

void lui_widget_invalidate(lui_widget_t *w)
{
    if (!w) return;
    w->flags |=  LUI_WIDGET_DIRTY;
    w->flags &= ~LUI_WIDGET_CACHE_VALID;   /* force cache rebuild on next draw */

    /* Mark ancestors so collect_dirty can skip clean subtrees.  Stops at the
     * first already-marked ancestor, so repeated invalidation stays O(depth)
     * in the worst case and O(1) in the common case. */
    for (lui_widget_t *p = w->parent; p; p = p->parent) {
        if (p->flags & LUI_WIDGET_SUBTREE_DIRTY)
            break;
        p->flags |= LUI_WIDGET_SUBTREE_DIRTY;
    }
}

bool lui_widget_is_dirty(const lui_widget_t *w)
{
    return w && (w->flags & LUI_WIDGET_DIRTY) != 0;
}

/* Recursive collector: threads an accumulated absolute origin so each node's
 * absolute rect is (origin + computed) in O(1), avoiding per-node ancestor
 * walks. */
static void lui__collect_dirty(const lui_widget_t *w, int ox, int oy,
                               lvg_dirty_t *out)
{
    /* Clean subtree: nothing below can be dirty. */
    if (!(w->flags & (LUI_WIDGET_DIRTY | LUI_WIDGET_SUBTREE_DIRTY)))
        return;

    int ax = ox + w->computed.x;
    int ay = oy + w->computed.y;

    if (w->flags & LUI_WIDGET_DIRTY) {
        lvg_rect_t r = lvg_rect_make(ax, ay, w->computed.width, w->computed.height);
        lvg_dirty_add(out, &r);
    }

    if (w->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return;

    for (const lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__collect_dirty(c, ax, ay, out);
}

void lui_widget_collect_dirty(lui_widget_t *root, lvg_dirty_t *out)
{
    if (!root || !out) return;
    lui__collect_dirty(root, 0, 0, out);
}

/* Clear LUI_WIDGET_DIRTY across a subtree — used after a cached widget is
 * (re)captured so its descendants don't re-trigger collection next frame. */
static void lui__clear_dirty_subtree(lui_widget_t *w)
{
    w->flags &= ~(LUI_WIDGET_DIRTY | LUI_WIDGET_SUBTREE_DIRTY);
    if (w->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return;
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__clear_dirty_subtree(c);
}

/* Drop SUBTREE_DIRTY markers left over after a dirty frame, descending only
 * into subtrees that still carry dirty flags.  Keeps collection O(dirty path)
 * on subsequent frames without an O(tree) sweep. */
static bool lui__clear_subtree_flags(lui_widget_t *w)
{
    bool any_dirty = (w->flags & LUI_WIDGET_DIRTY) != 0;

    if (!(w->flags & LUI_WIDGET_DRAWS_CHILDREN)) {
        for (lui_widget_t *c = w->first_child; c; c = c->next_sibling) {
            if (c->flags & (LUI_WIDGET_DIRTY | LUI_WIDGET_SUBTREE_DIRTY))
                any_dirty |= lui__clear_subtree_flags(c);
        }
    }

    if (!any_dirty)
        w->flags &= ~LUI_WIDGET_SUBTREE_DIRTY;
    return any_dirty;
}

/* Replay or rebuild a cached widget that overlaps the active dirty clip. */
static void lui__draw_cached(lui_widget_t *w, int ax, int ay,
                             lvg_canvas_t *canvas, const lvg_rect_t *abs,
                             const lvg_rect_t *clip_bounds,
                             lui_draw_stats_t *stats)
{
    lvg_rect_t clip = lvg_rect_intersect(abs, clip_bounds);

    bool valid = (w->flags & LUI_WIDGET_CACHE_VALID) && w->cache &&
                 w->cache->surface && w->cache->w == abs->width &&
                 w->cache->h == abs->height &&
                 !(w->flags & (LUI_WIDGET_DIRTY | LUI_WIDGET_SUBTREE_DIRTY));

    if (valid) {
        /* HIT: copy cached pixels, clipped to the dirty region. */
        lvg_canvas_set_clip(canvas, &clip);
        const lvg_surface_view_t surface_view = lvg_surface_as_view(w->cache->surface);
        lvg_canvas_blit(canvas, ax, ay, &surface_view, NULL);
        lui_widget_cache_touch(w);
        stats->cache_hits++;
        return;
    }

    /* MISS: render the full subtree live, then capture it into the cache. */
    if (lui_widget_cache_ensure(w, abs->width, abs->height)) {
        lvg_canvas_set_clip(canvas, abs);          /* render whole widget */
        lui_widget_draw_tree(w, canvas);
        const lvg_surface_view_t main_view = lvg_canvas_view(canvas);
        lvg_canvas_t cache_canvas;
        cache_canvas = lvg_canvas_begin(w->cache->surface);
        lvg_canvas_blit(&cache_canvas, 0, 0, &main_view, abs);
        w->flags |= LUI_WIDGET_CACHE_VALID;
        lui_widget_cache_touch(w);
    } else {
        /* Could not allocate a cache surface: draw live, clipped to dirty. */
        lvg_canvas_set_clip(canvas, &clip);
        lui_widget_draw_tree(w, canvas);
    }
    lui__clear_dirty_subtree(w);
    stats->cache_misses++;
}

/* Recursive clipped draw for one dirty rectangle. Parent-first = painter's
 * order. Any widget that overlaps the active clip must redraw, because that
 * exact clip was cleared before this pass. */
static void lui__draw_tree_clip(lui_widget_t *w, int ox, int oy,
                                lvg_canvas_t *canvas,
                                const lvg_rect_t *clip_bounds,
                                lui_draw_stats_t *stats)
{
    int ax = ox + w->computed.x;
    int ay = oy + w->computed.y;
    lvg_rect_t abs = lvg_rect_make(ax, ay, w->computed.width, w->computed.height);
    bool overlaps = lvg_rect_overlaps(&abs, clip_bounds);

    /* Children are laid out inside their parent's rect, so a subtree whose
     * root does not overlap the active clip cannot contribute any pixels.
     * Prune it instead of walking every descendant (turns the per-dirty-rect
     * traversal from O(N) into O(overlapping)). */
    if (!overlaps) {
        stats->skipped++;
        return;
    }

    /* Cached widgets are handled as a unit: their whole subtree is either
     * replayed from the cache or re-rendered and re-captured. */
    if (w->flags & LUI_WIDGET_CACHE) {
        lui__draw_cached(w, ax, ay, canvas, &abs, clip_bounds, stats);
        return;
    }

    if (w->draw) {
        lvg_rect_t clip = lvg_rect_intersect(&abs, clip_bounds);
        lvg_canvas_set_clip(canvas, &clip);
        w->draw(w, canvas);
        stats->drawn++;
        w->flags &= ~LUI_WIDGET_DIRTY;   /* consumed */
    } else {
        w->flags &= ~LUI_WIDGET_DIRTY;
    }

    if (w->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return;

    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__draw_tree_clip(c, ax, ay, canvas, clip_bounds, stats);
}

/* Single-pass variant for several disjoint dirty rects.  The tree is walked
 * once; each widget draws itself against every rect it overlaps.  This keeps
 * painter's order within each rect (rects are disjoint by construction) while
 * avoiding one full traversal per rect. */
static void lui__draw_tree_multi(lui_widget_t *w, int ox, int oy,
                                 lvg_canvas_t *canvas,
                                 const lvg_dirty_t *dirty,
                                 lui_draw_stats_t *stats)
{
    int ax = ox + w->computed.x;
    int ay = oy + w->computed.y;
    lvg_rect_t abs = lvg_rect_make(ax, ay, w->computed.width, w->computed.height);

    bool any = false;
    for (int i = 0; i < dirty->count; i++) {
        if (lvg_rect_overlaps(&abs, &dirty->rects[i])) {
            any = true;
            break;
        }
    }
    if (!any) {
        stats->skipped++;
        return;
    }

    if (w->flags & LUI_WIDGET_CACHE) {
        for (int i = 0; i < dirty->count; i++) {
            if (lvg_rect_overlaps(&abs, &dirty->rects[i]))
                lui__draw_cached(w, ax, ay, canvas, &abs, &dirty->rects[i],
                                 stats);
        }
        return;
    }

    if (w->draw) {
        for (int i = 0; i < dirty->count; i++) {
            lvg_rect_t clip = lvg_rect_intersect(&abs, &dirty->rects[i]);
            if (lvg_rect_is_empty(&clip)) continue;
            lvg_canvas_set_clip(canvas, &clip);
            w->draw(w, canvas);
            stats->drawn++;
        }
    }
    w->flags &= ~LUI_WIDGET_DIRTY;

    if (w->flags & LUI_WIDGET_DRAWS_CHILDREN)
        return;

    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__draw_tree_multi(c, ax, ay, canvas, dirty, stats);
}

typedef struct {
    lui_widget_t      *root;
    lvg_canvas_t      *canvas;
    lui_draw_stats_t  *stats;
} lui_dirty_draw_ctx_t;

static void lui__draw_dirty_clip_cb(const lvg_rect_t *clip, void *user)
{
    lui_dirty_draw_ctx_t *ctx = (lui_dirty_draw_ctx_t *)user;
    lui__draw_tree_clip(ctx->root, 0, 0, ctx->canvas, clip, ctx->stats);
}

void lui_widget_draw_tree_dirty(lui_widget_t *root, lvg_canvas_t *canvas,
                                const lvg_dirty_t *dirty,
                                lui_draw_stats_t *stats)
{
    lui_draw_stats_t local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));

    if (!root || !canvas || !dirty || !lvg_dirty_any(dirty))
        return;

    lui_widget_cache_tick();   /* advance frame counter for cache LRU */

    if (!dirty->all && dirty->count > 1) {
        lui__draw_tree_multi(root, 0, 0, canvas, dirty, stats);
    } else {
        lvg_rect_t root_abs = lvg_rect_make(0, 0, root->computed.width,
                                            root->computed.height);
        lui_dirty_draw_ctx_t ctx = { root, canvas, stats };
        lvg_dirty_foreach(dirty, &root_abs, lui__draw_dirty_clip_cb, &ctx);
    }

    /* All damaged widgets were consumed above.  Clear the ancestor markers
     * along those paths so the next collect_dirty() only visits dirty
     * subtrees instead of the whole tree. */
    lui__clear_subtree_flags(root);

    lvg_canvas_reset_clip(canvas);
}

/* -------------------------------------------------------------------------
 * Automatic dirty-region frame
 * ------------------------------------------------------------------------- */

lvg_rect_t lui_widget_draw_frame(lui_widget_t *root, lvg_canvas_t *canvas,
                                 lvg_color_t background,
                                 const lvg_dirty_t *dirty,
                                 bool force_full,
                                 lui_draw_stats_t *stats)
{
    lvg_rect_t empty = lvg_rect_make(0, 0, 0, 0);
    if (!root || !canvas) return empty;

    lvg_rect_t whole = lvg_rect_make(0, 0, root->computed.width,
                                     root->computed.height);
    if (whole.width <= 0 || whole.height <= 0) {
        whole = lvg_rect_make(0, 0, canvas->width, canvas->height);
    }

    if (force_full || !dirty || dirty->all) {
        lvg_canvas_reset_clip(canvas);
        lvg_canvas_clear(canvas, background);
        if (stats) memset(stats, 0, sizeof(*stats));
        lui_widget_draw_tree(root, canvas);
        return whole;
    }

    if (!lvg_dirty_any(dirty)) {
        if (stats) memset(stats, 0, sizeof(*stats));
        return empty;
    }

    lvg_rect_t bounds = lvg_dirty_bounds(dirty, &whole);
    lvg_canvas_reset_clip(canvas);
    lvg_canvas_clear_dirty(canvas, dirty, &whole, background);
    lui_widget_draw_tree_dirty(root, canvas, dirty, stats);
    return bounds;
}

/* -------------------------------------------------------------------------
 * Event dispatch
 * ------------------------------------------------------------------------- */

/* Hit test: depth-first, last child wins (front-most in painter's order) */
lui_widget_t *lui_widget_hit_test(lui_widget_t *root, int x, int y)
{
    if (!root || (root->flags & LUI_WIDGET_DISABLED)) return NULL;
    lvg_rect_t r = lui_widget_absolute_rect(root);
    if (!lvg_rect_contains_point(&r, x, y)) return NULL;
    lui_widget_t *last = root;
    for (lui_widget_t *c = root->first_child; c; c = c->next_sibling) {
        lui_widget_t *hit = lui_widget_hit_test(c, x, y);
        if (hit) last = hit;
    }
    return last;
}

static int lui__is_pointer_event(lui_event_type_t type)
{
    return type == LUI_EVENT_MOUSE_MOVE ||
           type == LUI_EVENT_MOUSE_DOWN ||
           type == LUI_EVENT_MOUSE_UP   ||
           type == LUI_EVENT_SCROLL;
}

static int lui__event_x(const lui_event_t *e)
{
    switch (e->type) {
    case LUI_EVENT_MOUSE_MOVE: return e->data.mouse_move.x;
    case LUI_EVENT_MOUSE_DOWN:
    case LUI_EVENT_MOUSE_UP:   return e->data.mouse_button.x;
    case LUI_EVENT_SCROLL:     return e->data.scroll.x;
    default: return 0;
    }
}

static int lui__event_y(const lui_event_t *e)
{
    switch (e->type) {
    case LUI_EVENT_MOUSE_MOVE: return e->data.mouse_move.y;
    case LUI_EVENT_MOUSE_DOWN:
    case LUI_EVENT_MOUSE_UP:   return e->data.mouse_button.y;
    case LUI_EVENT_SCROLL:     return e->data.scroll.y;
    default: return 0;
    }
}

/* Walk from widget up to root, calling on_event until consumed */
static lui_widget_t *lui__bubble_event(lui_widget_t *w, const lui_event_t *e)
{
    while (w) {
        if (w->on_event && w->on_event(w, e))
            return w;
        w = w->parent;
    }
    return NULL;
}

/* Broadcast: depth-first, stop on first consumer */
static lui_widget_t *lui__broadcast_event(lui_widget_t *w, const lui_event_t *e)
{
    if (!w) return NULL;
    if (w->on_event && w->on_event(w, e))
        return w;
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling) {
        lui_widget_t *consumer = lui__broadcast_event(c, e);
        if (consumer) return consumer;
    }
    return NULL;
}

lui_widget_t *lui_widget_dispatch_event(lui_widget_t *root,
                                         const lui_event_t *event)
{
    if (!root || !event) return NULL;

    if (lui__is_pointer_event(event->type)) {
        int x = lui__event_x(event);
        int y = lui__event_y(event);
        lui_widget_t *hit = lui_widget_hit_test(root, x, y);
        if (hit)
            return lui__bubble_event(hit, event);
        return NULL;
    }

    /* Non-pointer events: broadcast depth-first */
    return lui__broadcast_event(root, event);
}

/* -------------------------------------------------------------------------
 * UI context (focus-aware dispatch)
 * ------------------------------------------------------------------------- */

void lui_ui_ctx_init(lui_ui_ctx_t *ctx, lui_widget_t *root)
{
    if (!ctx) return;
    ctx->root = root;
    ctx->focus = NULL;
    ctx->capture = ctx->hover = NULL;
    ctx->capture_button = 0;
}

static int lui__is_keyboard_event(lui_event_type_t type)
{
    return type == LUI_EVENT_KEY_DOWN || type == LUI_EVENT_KEY_UP || type == LUI_EVENT_TEXT_INPUT;
}

/* Walk up from widget to find the nearest focusable ancestor (inclusive) */
static lui_widget_t *lui__find_focusable(lui_widget_t *w)
{
    while (w) {
        if (w->flags & LUI_WIDGET_FOCUSABLE)
            return w;
        w = w->parent;
    }
    return NULL;
}

static void lui__focus_scan(lui_widget_t *w, lui_widget_t *focus, lui_widget_t **first,
                            lui_widget_t **last, lui_widget_t **before, lui_widget_t **after,
                            bool *seen)
{
    if (!w || (w->flags & LUI_WIDGET_DISABLED))
        return;
    if (w->flags & LUI_WIDGET_FOCUSABLE) {
        if (!*first)
            *first = w;
        if (*seen && !*after)
            *after = w;
        if (w == focus) {
            *before = *last;
            *seen = true;
        }
        *last = w;
    }
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__focus_scan(c, focus, first, last, before, after, seen);
}
static void lui__cancel_tree(lui_widget_t *w, const lui_event_t *e)
{
    if (!w)
        return;
    w->flags &= ~(LUI_WIDGET_HOVERED | LUI_WIDGET_FOCUSED);
    if (w->on_event)
        w->on_event(w, e);
    for (lui_widget_t *c = w->first_child; c; c = c->next_sibling)
        lui__cancel_tree(c, e);
}
void lui_ui_ctx_cancel(lui_ui_ctx_t *ctx)
{
    if (!ctx)
        return;
    lui_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = LUI_EVENT_WINDOW_FOCUS_OUT;
    lui__cancel_tree(ctx->root, &e);
    ctx->capture = ctx->hover = ctx->focus = NULL;
    ctx->capture_button = 0;
}
void lui_ui_ctx_set_focus(lui_ui_ctx_t *ctx, lui_widget_t *widget)
{
    if (!ctx)
        return;
    if (ctx->focus == widget)
        return;
    lui_event_t e;
    memset(&e, 0, sizeof(e));
    if (ctx->focus) {
        ctx->focus->flags &= ~LUI_WIDGET_FOCUSED;
        e.type = LUI_EVENT_WINDOW_FOCUS_OUT;
        if (ctx->focus->on_event)
            ctx->focus->on_event(ctx->focus, &e);
    }
    ctx->focus = widget;
    if (widget) {
        widget->flags |= LUI_WIDGET_FOCUSED;
        e.type = LUI_EVENT_WINDOW_FOCUS_IN;
        if (widget->on_event)
            widget->on_event(widget, &e);
    }
}
lui_widget_t *lui_ui_ctx_dispatch(lui_ui_ctx_t *ctx, const lui_event_t *event)
{
    if (!ctx || !ctx->root || !event)
        return NULL;
    if (event->type == LUI_EVENT_WINDOW_FOCUS_OUT) {
        lui_ui_ctx_cancel(ctx);
        return NULL;
    }
    if (event->type == LUI_EVENT_KEY_DOWN && event->data.key.key == LUI_KEY_TAB) {
        lui_widget_t *first = NULL, *last = NULL, *before = NULL, *after = NULL;
        bool seen = false;
        lui__focus_scan(ctx->root, ctx->focus, &first, &last, &before, &after, &seen);
        lui_ui_ctx_set_focus(ctx, (event->data.key.mods & LUI_MOD_SHIFT) ? (before ? before : last)
                                                                         : (after ? after : first));
        return ctx->focus;
    }
    if (lui__is_pointer_event(event->type)) {
        int x = lui__event_x(event), y = lui__event_y(event);
        lui_widget_t *hit = lui_widget_hit_test(ctx->root, x, y);
        if (hit && (hit->flags & LUI_WIDGET_DISABLED))
            hit = NULL;
        if (ctx->hover != hit) {
            if (ctx->hover) {
                ctx->hover->flags &= ~LUI_WIDGET_HOVERED;
                /* Deliver the outside position to clear legacy hover state. */
                if (event->type == LUI_EVENT_MOUSE_MOVE && ctx->hover->on_event)
                    ctx->hover->on_event(ctx->hover, event);
            }
            ctx->hover = hit;
            if (hit)
                hit->flags |= LUI_WIDGET_HOVERED;
        }
        if (event->type == LUI_EVENT_MOUSE_DOWN && !ctx->capture)
            lui_ui_ctx_set_focus(ctx, lui__find_focusable(hit));
        lui_widget_t *target = ctx->capture ? ctx->capture : hit;
        lui_widget_t *consumer = target ? lui__bubble_event(target, event) : NULL;
        if (event->type == LUI_EVENT_MOUSE_DOWN && consumer && !ctx->capture) {
            ctx->capture = consumer;
            ctx->capture_button = event->data.mouse_button.button;
        }
        if (event->type == LUI_EVENT_MOUSE_UP &&
            (int)event->data.mouse_button.button == ctx->capture_button) {
            ctx->capture = NULL;
            ctx->capture_button = 0;
        }
        return consumer;
    }
    if (lui__is_keyboard_event(event->type))
        return ctx->focus ? lui__bubble_event(ctx->focus, event) : NULL;
    return lui__broadcast_event(ctx->root, event);
}
