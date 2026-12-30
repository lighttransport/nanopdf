/*
 * markdown_render.c — Markdown AST → text layout renderer
 *
 * Walks a parsed lui_md_doc_t depth-first and emits styled spans into a
 * lui_text_layout_t.  Block-level decorations (blockquote bars, code block
 * backgrounds, horizontal rules) are rendered as text spans so that the
 * existing text_layout engine handles all positioning.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lightui/markdown.h"
#include "lightui/text_layout.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---- Dynamic-array push -------------------------------------------------- */

#define DA_PUSH(arr, count, cap, item) \
    do { \
        if ((count) >= (cap)) { \
            int new_cap = (cap) ? (cap) * 2 : 16; \
            void *p = realloc((arr), (size_t)new_cap * sizeof(*(arr))); \
            if (!p) break; \
            (arr) = p; (cap) = new_cap; \
        } \
        (arr)[(count)++] = (item); \
    } while (0)

/* ---- Style context carried through the walk ------------------------------ */

typedef struct {
    lvg_color_t fg;
    lvg_color_t bg;
    uint8_t     flags;       /* LUI_TEXT_* bitmask */
    int         indent;      /* current left indent in chars */
    int         list_depth;
    int         list_counter;/* for ordered lists */
    bool        in_blockquote;
} md_ctx_t;

/* ---- Render state passed around ------------------------------------------ */

typedef struct {
    lui_text_layout_t       *tl;
    const lui_md_style_t    *style;
    lui_md_render_state_t   *rs;
    lui_md_resolve_image_fn  resolve_image;
    void                    *resolve_user;
    md_ctx_t                 ctx;
    bool                     line_has_indent; /* was indent emitted for current line? */
} md_render_t;

/* ---- Helpers ------------------------------------------------------------- */

static void emit_indent(md_render_t *r)
{
    if (r->line_has_indent)
        return;
    r->line_has_indent = true;

    int n = r->ctx.indent;
    if (n <= 0)
        return;

    /* Build a buffer of spaces for the indent. */
    static const char spaces[] =
        "                                                                ";
    while (n > 0) {
        int chunk = n;
        if (chunk > (int)(sizeof(spaces) - 1))
            chunk = (int)(sizeof(spaces) - 1);
        lui_text_layout_add_text(r->tl, spaces, chunk,
                                 r->ctx.fg, LVG_COLOR_TRANSPARENT,
                                 0, NULL);
        n -= chunk;
    }
}

static void emit_text(md_render_t *r, const char *utf8, int len)
{
    if (!utf8 || len <= 0) return;

    emit_indent(r);

    lui_text_layout_t *tl = r->tl;

    /* Coalesce with last span if it has identical style */
    if (tl->span_count > 0) {
        lui_span_t *last = &tl->spans[tl->span_count - 1];
        if (last->type == LUI_SPAN_TEXT &&
            last->text.utf8 + last->text.len == utf8 &&
            last->text.fg == r->ctx.fg &&
            last->text.bg == r->ctx.bg &&
            last->text.flags == r->ctx.flags &&
            last->text.font == NULL) {
            last->text.len += len;
            return;
        }
    }

    lui_text_layout_add_text(tl, utf8, len,
                             r->ctx.fg, r->ctx.bg,
                             r->ctx.flags, NULL);
}

static void emit_break(md_render_t *r)
{
    lui_text_layout_add_break(r->tl);
    r->line_has_indent = false;  /* next line needs indent */
}


/* ---- Node walkers -------------------------------------------------------- */

static void render_node(md_render_t *r, const lui_md_node_t *node);

static void render_children(md_render_t *r, const lui_md_node_t *node)
{
    for (const lui_md_node_t *c = node->first_child; c; c = c->next_sibling)
        render_node(r, c);
}

static void render_paragraph(md_render_t *r, const lui_md_node_t *node)
{
    render_children(r, node);
    /* Paragraph spacing: two breaks (one for the line end, one for spacing). */
    emit_break(r);
    emit_break(r);
}

static void render_heading(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;

    r->ctx.fg = r->style->heading_color;
    r->ctx.flags |= LUI_TEXT_BOLD;

    /* Heading prefix (optional — emit "## " etc. for clarity) */
    render_children(r, node);

    r->ctx = saved;

    emit_break(r);
    emit_break(r);
}

static void render_blockquote(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;

    r->ctx.in_blockquote = true;
    r->ctx.fg = r->style->blockquote_fg;

    int span_start = r->tl->span_count;

    for (const lui_md_node_t *c = node->first_child; c; c = c->next_sibling) {
        if (c->type == LUI_MD_PARAGRAPH) {
            render_children(r, c);
            emit_break(r);
        } else {
            render_node(r, c);
        }
    }

    if (r->rs && r->tl->span_count > span_start) {
        lui_md_deco_t d;
        memset(&d, 0, sizeof(d));
        d.type       = LUI_MD_DECO_BLOCKQUOTE_BAR;
        d.span_start = span_start;
        d.span_end   = r->tl->span_count;
        d.indent     = saved.indent * 8;
        d.color      = r->style->blockquote_bar_color;
        DA_PUSH(r->rs->decos, r->rs->deco_count, r->rs->deco_cap, d);
    }

    r->ctx = saved;
}

static void render_code_block(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;

    r->ctx.fg = r->style->code_fg;
    r->ctx.bg = r->style->code_bg;
    r->ctx.flags |= LUI_TEXT_CODE;

    int span_start = r->tl->span_count;

    if (node->text && node->text_len > 0) {
        const char *p = node->text;
        const char *end = p + node->text_len;

        while (p < end) {
            const char *nl = memchr(p, '\n', (size_t)(end - p));
            int line_len = nl ? (int)(nl - p) : (int)(end - p);

            emit_indent(r);
            /* small padding prefix for visual separation */
            emit_text(r, "  ", 2);
            if (line_len > 0)
                emit_text(r, p, line_len);
            emit_break(r);

            p = nl ? nl + 1 : end;
        }
    }

    if (r->rs && r->tl->span_count > span_start) {
        lui_md_deco_t d;
        memset(&d, 0, sizeof(d));
        d.type       = LUI_MD_DECO_CODE_BLOCK_BG;
        d.span_start = span_start;
        d.span_end   = r->tl->span_count;
        d.color      = r->style->code_bg;
        DA_PUSH(r->rs->decos, r->rs->deco_count, r->rs->deco_cap, d);
    }

    r->ctx = saved;

    emit_break(r);
}

static void render_list(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;

    r->ctx.list_depth++;
    r->ctx.indent += 2;  /* per-level indent */

    int counter = node->list_start > 0 ? node->list_start : 1;

    for (const lui_md_node_t *item = node->first_child; item;
         item = item->next_sibling) {
        if (item->type != LUI_MD_LIST_ITEM)
            continue;

        emit_indent(r);

        /* Emit bullet or number prefix */
        if (node->list_ordered) {
            char buf[16];
            int n = snprintf(buf, sizeof(buf), "%d. ", counter);
            lui_text_layout_add_text(r->tl, buf, n,
                                     r->ctx.fg, LVG_COLOR_TRANSPARENT,
                                     0, NULL);
            counter++;
        } else {
            /* UTF-8 bullet "• " */
            lui_text_layout_add_text(r->tl, "\xe2\x80\xa2 ", 4,
                                     r->ctx.fg, LVG_COLOR_TRANSPARENT,
                                     0, NULL);
        }

        /* Walk item children */
        for (const lui_md_node_t *c = item->first_child; c;
             c = c->next_sibling) {
            /* For paragraphs inside list items, just walk their inline
               content without double-spacing. */
            if (c->type == LUI_MD_PARAGRAPH) {
                render_children(r, c);
                emit_break(r);
            } else {
                render_node(r, c);
            }
        }
    }

    r->ctx = saved;

    emit_break(r);
}

static void render_thematic_break(md_render_t *r, const lui_md_node_t *node)
{
    (void)node;
    static const char hr_text[] =
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80"
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80"
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80"
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80"
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80"
        "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80";
    /* 24 × "─" (U+2500), each 3 bytes = 72 bytes */

    int span_start = r->tl->span_count;

    emit_indent(r);
    emit_text(r, hr_text, (int)sizeof(hr_text) - 1);
    emit_break(r);
    emit_break(r);

    if (r->rs && r->tl->span_count > span_start) {
        lui_md_deco_t d;
        memset(&d, 0, sizeof(d));
        d.type       = LUI_MD_DECO_HR;
        d.span_start = span_start;
        d.span_end   = r->tl->span_count;
        d.color      = r->style->hr_color;
        DA_PUSH(r->rs->decos, r->rs->deco_count, r->rs->deco_cap, d);
    }
}

static void render_text(md_render_t *r, const lui_md_node_t *node)
{
    if (node->text && node->text_len > 0) {
        emit_text(r, node->text, node->text_len);
    }
}

static void render_emphasis(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;
    r->ctx.flags |= LUI_TEXT_ITALIC;
    render_children(r, node);
    r->ctx = saved;
}

static void render_strong(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;
    r->ctx.flags |= LUI_TEXT_BOLD;
    render_children(r, node);
    r->ctx = saved;
}

static void render_underline(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;
    r->ctx.flags |= LUI_TEXT_UNDERLINE;
    render_children(r, node);
    r->ctx = saved;
}

static void emit_spaces(md_render_t *r, int n)
{
    const char *spaces = "                                                               ";
    while (n > 0) {
        int chunk = n;
        if (chunk > 63) chunk = 63;
        emit_text(r, spaces, chunk);
        n -= chunk;
    }
}

static void render_table(md_render_t *r, const lui_md_node_t *node)
{
    if (!node->first_child) return;

    md_ctx_t saved = r->ctx;
    r->ctx.flags |= LUI_TEXT_CODE;

    /* Count rows and columns. */
    int ncols = 0, nrows = 0;
    for (const lui_md_node_t *row = node->first_child; row; row = row->next_sibling) {
        if (row->type != LUI_MD_TABLE_ROW) continue;
        if (nrows == 0) {
            for (const lui_md_node_t *c = row->first_child; c; c = c->next_sibling)
                if (c->type == LUI_MD_TABLE_CELL) ncols++;
        }
        nrows++;
    }
    if (ncols == 0 || ncols > 64 || nrows == 0) { r->ctx = saved; return; }

    /* Pass 1: compute max display width per column. */
    int col_widths[64];
    for (int i = 0; i < ncols; i++)
        col_widths[i] = 0;

    {
        int ri = 0;
        for (const lui_md_node_t *row = node->first_child; row; row = row->next_sibling) {
            if (row->type != LUI_MD_TABLE_ROW) continue;
            int ci = 0;
            for (const lui_md_node_t *cell = row->first_child; cell && ci < ncols; cell = cell->next_sibling) {
                if (cell->type != LUI_MD_TABLE_CELL) continue;
                int cw = cell->content_width;
                if (cw > col_widths[ci]) col_widths[ci] = cw;
                ci++;
            }
            ri++;
        }
    }

    /* Pass 2: render rows with padded cells; content_width pre-computed by parser. */
    int row_idx = 0;
    int ri = 0;

    /* Cache header alignment for separator row */
    int header_align[64];
    {
        const lui_md_node_t *hrow = node->first_child;
        while (hrow && hrow->type != LUI_MD_TABLE_ROW) hrow = hrow->next_sibling;
        if (hrow) {
            int ci = 0;
            for (const lui_md_node_t *c = hrow->first_child; c && ci < ncols; c = c->next_sibling) {
                if (c->type != LUI_MD_TABLE_CELL) continue;
                header_align[ci] = c->align;
                ci++;
            }
            while (ci < 64) header_align[ci++] = 0;
        } else {
            for (int i = 0; i < 64; i++) header_align[i] = 0;
        }
    }

    for (const lui_md_node_t *row = node->first_child; row; row = row->next_sibling) {
        if (row->type != LUI_MD_TABLE_ROW) continue;

        /* Check if every cell in this row is "simple" — a single TEXT child.
         * If so we can batch the whole row as one span instead of emitting
         * per-cell pipes and padding separately. */
        bool all_simple = true;
        for (const lui_md_node_t *cell = row->first_child; cell && all_simple; cell = cell->next_sibling) {
            if (cell->type != LUI_MD_TABLE_CELL) continue;
            if (!cell->first_child || cell->first_child->type != LUI_MD_TEXT ||
                cell->first_child->next_sibling)
                all_simple = false;
        }

        if (all_simple && ncols > 0) {
            /* Batch the entire row into one emit_text call. */
            char row_buf[2048];
            int pos = 0;
            int ci = 0;

            row_buf[pos++] = '|';
            row_buf[pos++] = ' ';

            for (const lui_md_node_t *cell = row->first_child; cell && ci < ncols; cell = cell->next_sibling) {
                if (cell->type != LUI_MD_TABLE_CELL) continue;

                int content_w = cell->content_width;
                int pad = col_widths[ci] - content_w;
                if (pad < 0) pad = 0;

                int pad_left = 0, pad_right = 0;
                int align = cell->align;
                if (align == 2)
                    pad_left = pad;
                else if (align == 1)
                    { pad_left = pad / 2; pad_right = pad - pad_left; }
                else
                    pad_right = pad;

                /* Padding */
                memset(row_buf + pos, ' ', pad_left);  pos += pad_left;

                /* Cell text */
                const lui_md_node_t *tn = cell->first_child;
                int tlen = tn->text_len;
                if (pos + tlen + 4 > (int)sizeof(row_buf)) break;
                memcpy(row_buf + pos, tn->text, (size_t)tlen); pos += tlen;

                /* Right padding */
                memset(row_buf + pos, ' ', pad_right); pos += pad_right;

                /* Trailing " | " */
                row_buf[pos++] = ' ';
                row_buf[pos++] = '|';
                row_buf[pos++] = ' ';

                ci++;
            }

            emit_indent(r);
            emit_text(r, row_buf, pos);
            emit_break(r);
        } else {
            emit_indent(r);
            emit_text(r, "| ", 2);

            int ci = 0;
            for (const lui_md_node_t *cell = row->first_child; cell && ci < ncols; cell = cell->next_sibling) {
                if (cell->type != LUI_MD_TABLE_CELL) continue;

                int content_w = cell->content_width;
                int pad = col_widths[ci] - content_w;
                if (pad < 0) pad = 0;

                int pad_left = 0, pad_right = 0;
                int align = cell->align;
                if (align == 2)          /* right */
                    pad_left = pad;
                else if (align == 1)     /* center */
                    { pad_left = pad / 2; pad_right = pad - pad_left; }
                else                     /* left */
                    pad_right = pad;

                emit_spaces(r, pad_left);
                for (const lui_md_node_t *cn = cell->first_child; cn; cn = cn->next_sibling)
                    render_node(r, cn);
                emit_spaces(r, pad_right);

                emit_text(r, " | ", 3);
                ci++;
            }

            emit_break(r);
        }

        /* Emit separator after header row if body rows exist. */
        if (row_idx == 0 && nrows > 1) {
            char sep_buf[2048];
            int sep_pos = 0;
            sep_buf[sep_pos++] = '|';
            for (int i = 0; i < ncols && sep_pos < 2040; i++) {
                int sep_w = col_widths[i] < 1 ? 1 : col_widths[i];
                sep_buf[sep_pos++] = ' ';

                int al = header_align[i];

                if (al == 1) {
                    sep_buf[sep_pos++] = ':';
                    for (int j = 0; j < sep_w; j++)
                        sep_buf[sep_pos++] = '-';
                    if (sep_pos < 2040) sep_buf[sep_pos++] = ':';
                } else if (al == 2) {
                    for (int j = 0; j < sep_w; j++)
                        sep_buf[sep_pos++] = '-';
                    if (sep_pos < 2040) sep_buf[sep_pos++] = ':';
                } else {
                    if (sep_pos < 2040) sep_buf[sep_pos++] = ':';
                    for (int j = 0; j < sep_w; j++)
                        sep_buf[sep_pos++] = '-';
                }

                sep_buf[sep_pos++] = ' ';
                sep_buf[sep_pos++] = '|';
            }
            emit_indent(r);
            emit_text(r, sep_buf, sep_pos);
            emit_break(r);
        }

        row_idx++;
        ri++;
    }

    emit_break(r);
    r->ctx = saved;
}

static void render_code_span(md_render_t *r, const lui_md_node_t *node)
{
    if (node->text && node->text_len > 0) {
        lui_text_layout_add_text(r->tl, node->text, node->text_len,
                                 r->style->code_fg, r->style->code_bg,
                                 r->ctx.flags | LUI_TEXT_CODE, NULL);
    }
}

static void render_link(md_render_t *r, const lui_md_node_t *node)
{
    md_ctx_t saved = r->ctx;
    r->ctx.fg = r->style->link_color;
    r->ctx.flags |= LUI_TEXT_UNDERLINE;
    render_children(r, node);
    r->ctx = saved;
}

static void render_image(md_render_t *r, const lui_md_node_t *node)
{
    const lvg_surface_t *surf = NULL;

    if (r->resolve_image && node->url && node->url_len > 0) {
        surf = r->resolve_image(node->url, node->url_len, r->resolve_user);
    }

    if (surf) {
        lui_text_layout_add_image(r->tl, surf, 0, 0);
    } else {
        /* Fallback: emit alt text or placeholder */
        if (node->first_child && node->first_child->text &&
            node->first_child->text_len > 0) {
            emit_text(r, "[", 1);
            emit_text(r, node->first_child->text,
                     node->first_child->text_len);
            emit_text(r, "]", 1);
        } else {
            emit_text(r, "[img]", 5);
        }
    }
}

static void render_softbreak(md_render_t *r, const lui_md_node_t *node)
{
    (void)node;
    emit_text(r, " ", 1);
}

static void render_hardbreak(md_render_t *r, const lui_md_node_t *node)
{
    (void)node;
    emit_break(r);
}

/* ---- Main dispatcher ----------------------------------------------------- */

/* ---- Node dispatch table (O(1) replacement for the old switch) ----------- */

typedef void (*render_fn)(md_render_t *, const lui_md_node_t *);

static const render_fn render_dispatch[] = {
    [LUI_MD_DOCUMENT]      = render_children,
    [LUI_MD_PARAGRAPH]     = render_paragraph,
    [LUI_MD_HEADING]       = render_heading,
    [LUI_MD_BLOCKQUOTE]    = render_blockquote,
    [LUI_MD_CODE_BLOCK]    = render_code_block,
    [LUI_MD_LIST]          = render_list,
    [LUI_MD_LIST_ITEM]     = render_children,
    [LUI_MD_THEMATIC_BREAK]= render_thematic_break,
    [LUI_MD_TABLE]         = render_table,
    [LUI_MD_TABLE_ROW]     = render_children,
    [LUI_MD_TABLE_CELL]    = render_children,
    [LUI_MD_TEXT]          = render_text,
    [LUI_MD_EMPHASIS]      = render_emphasis,
    [LUI_MD_STRONG]        = render_strong,
    [LUI_MD_UNDERLINE]     = render_underline,
    [LUI_MD_CODE_SPAN]     = render_code_span,
    [LUI_MD_LINK]          = render_link,
    [LUI_MD_IMAGE]         = render_image,
    [LUI_MD_SOFTBREAK]     = render_softbreak,
    [LUI_MD_HARDBREAK]     = render_hardbreak,
};

static void render_node(md_render_t *r, const lui_md_node_t *node)
{
    if (!node)
        return;
    render_dispatch[node->type](r, node);
}

/* ---- Public API ---------------------------------------------------------- */

void lui_md_render(lui_text_layout_t *tl,
                   const lui_md_doc_t *doc,
                   const lui_md_style_t *style,
                   lui_md_render_state_t *rs,
                   lui_md_resolve_image_fn resolve_image,
                   void *resolve_user)
{
    if (!tl || !doc || !doc->root)
        return;

    /* Use default style if none provided. */
    lui_md_style_t default_style;
    if (!style) {
        lui_md_style_default(&default_style);
        style = &default_style;
    }

    /* Clear previous content. */
    lui_text_layout_clear(tl);
    if (rs) {
        rs->deco_count = 0;  /* keep allocation, reset count */
    }

    /* Set up render context. */
    md_render_t r;
    memset(&r, 0, sizeof(r));
    r.tl            = tl;
    r.style         = style;
    r.rs            = rs;
    r.resolve_image = resolve_image;
    r.resolve_user  = resolve_user;

    r.ctx.fg            = style->text_color;
    r.ctx.bg            = LVG_COLOR_TRANSPARENT;
    r.ctx.flags         = 0;
    r.ctx.indent        = 0;
    r.ctx.list_depth    = 0;
    r.ctx.list_counter  = 0;
    r.ctx.in_blockquote = false;

    r.line_has_indent = false;

    /* Walk the AST. */
    render_node(&r, doc->root);
}

void lui_md_render_state_destroy(lui_md_render_state_t *rs)
{
    if (!rs)
        return;
    free(rs->decos);
    rs->decos      = NULL;
    rs->deco_count = 0;
    rs->deco_cap   = 0;
}

/* lui_md_style_default() is defined in markdown.c */
