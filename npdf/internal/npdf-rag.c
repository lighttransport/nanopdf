/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-rag.h"

#include "npdf-safec.h"

__unsafe static const npdf_outline_item *__bidi_indexable npdf_meta_outline(
    const npdf_metadata *m) {
  return NPDF_VIEW(const npdf_outline_item *, m->outline,
                                       m->outline_count ? m->outline_count : 1);
}
__unsafe static npdf_outline_item *__bidi_indexable npdf_meta_outline_mut(
    npdf_metadata *m) {
  return NPDF_VIEW(npdf_outline_item *, m->outline,
                                       m->outline_count ? m->outline_count : 1);
}
__unsafe static npdf_page_label *__bidi_indexable npdf_meta_labels_mut(npdf_metadata *m) {
  return NPDF_VIEW(npdf_page_label *, m->page_labels,
                   m->page_label_count ? m->page_label_count : 1);
}
__unsafe static const npdf_page_label *__bidi_indexable npdf_meta_labels(
    const npdf_metadata *m) {
  return NPDF_VIEW(npdf_page_label *, m->page_labels,
                                       m->page_label_count ? m->page_label_count : 1);
}

__unsafe static const npdf_layout_span *__bidi_indexable npdf_rag_spans_const(
    const npdf_page_layout *p) {
  return NPDF_VIEW(const npdf_layout_span *, p->spans,
                                       p->span_count ? p->span_count : 1);
}
__unsafe static npdf_layout_block *__bidi_indexable npdf_rag_blocks(const npdf_page_layout *p) {
  return NPDF_VIEW(npdf_layout_block *, p->blocks,
                                       p->block_count ? p->block_count : 1);
}
__unsafe static const npdf_layout_block *__bidi_indexable npdf_rag_blocks_const(
    const npdf_page_layout *p) {
  return NPDF_VIEW(const npdf_layout_block *, p->blocks,
                                       p->block_count ? p->block_count : 1);
}
__unsafe static const uint32_t *__bidi_indexable npdf_rag_span_indices_const(
    const npdf_layout_block *v) {
  return NPDF_VIEW(const uint32_t *, v->span_indices,
                                       v->span_count ? v->span_count : 1);
}

__unsafe static const npdf_table *__bidi_indexable npdf_rag_tables_const(
    const npdf_page_layout *p) {
  return NPDF_VIEW(const npdf_table *, p->tables,
                                       p->table_count ? p->table_count : 1);
}
__unsafe static npdf_table *__bidi_indexable npdf_rag_tables(const npdf_page_layout *p) {
  return NPDF_VIEW(npdf_table *, p->tables,
                                       p->table_count ? p->table_count : 1);
}
__unsafe static const npdf_table_cell *__bidi_indexable npdf_rag_cells_const(
    const npdf_table *t) {
  return NPDF_VIEW(const npdf_table_cell *, t->cells,
                                       t->cell_count ? t->cell_count : 1);
}
__unsafe static npdf_table_cell *__bidi_indexable npdf_rag_cells(const npdf_table *t) {
  return NPDF_VIEW(npdf_table_cell *, t->cells,
                                       t->cell_count ? t->cell_count : 1);
}

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-util.h"

__unsafe static char *__bidi_indexable npdf_buf_data(npdf_buffer *b) {
  return NPDF_VIEW(char *, b->data,
                                       b->capacity ? b->capacity : 1);
}

static int npdf_lit_eq(const char *__bidi_indexable p,
                              const char *__null_terminated lit, size_t litlen) {
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t k = 0; k < litlen; k++) if (p[k] != l[k]) return 0;
  return 1;
}

__unsafe static npdf_chunk *__bidi_indexable npdf_chunks(npdf_chunk* _Unchecked *out,
                                                         size_t n) {
  return NPDF_VIEW(npdf_chunk *, *out, n ? n : 1);
}

__unsafe static void npdf_chunk_move(npdf_chunk *dst, npdf_chunk *src) {
  dst->document_id = _Take(src->document_id);
  dst->id = _Take(src->id);
  dst->text = _Take(src->text);
  dst->section = _Take(src->section);
  dst->page_index = src->page_index;
  dst->block_index = src->block_index;
  dst->table_index = src->table_index;
  dst->row_start = src->row_start;
  dst->row_end = src->row_end;
  dst->bounds = src->bounds;
  dst->is_table = src->is_table;
  dst->oversized = src->oversized;
}

static char* _Nullable _Owned __null_terminated dup(const char* s) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, s);
  return npdf_buffer_take(&b);
}
__unsafe void npdf_rag_free(void* p) { free(p); }
static void rect_json(npdf_buffer* b, npdf_rect r) {
  npdf_buffer_printf(b, "[%.6g,%.6g,%.6g,%.6g]", r.x0, r.y0, r.x1, r.y1);
}
static const char* _Static kind_name(npdf_block_kind k) {
  static const char* _Static const names[] = {"paragraph", "heading", "list", "caption",
                                "header",    "footer",  "table"};
  return (unsigned)k < 7 ? names[k] : "paragraph";
}
__unsafe static char* _Nullable _Owned __null_terminated info_string(const npdf_value* info, const char* __null_terminated key) {
  const npdf_value* v = npdf_value_dict_get_const(info, key);
  return v && v->kind == NPDF_VALUE_STRING
             ? npdf_pdf_string(
                   NPDF_VIEW(const uint8_t *, v->str.data,
                             v->str.size ? v->str.size : 1),
                   v->str.size)
             : dup("");
}
static void npdf_buffer_json_field(npdf_buffer *b, const char *_Static key,
                                   const char *__null_terminated _Nullable v) {
  npdf_buffer_printf(b, ",\"%s\":", key);
  npdf_buffer_json(b, v);
}

/* XML text decoding only: no DTD/entity expansion or external resources. */
static char* _Nullable _Owned __null_terminated xml_text(
    const char *__bidi_indexable s, size_t n) {
  const char *__bidi_indexable sv = s;
  npdf_buffer b = {0};
  int tag = 0;
  for (size_t i = 0; i < n; i++) {
    if (sv[i] == '<') {
      tag = 1;
      continue;
    }
    if (sv[i] == '>') {
      tag = 0;
      continue;
    }
    if (tag) continue;
    if (sv[i] == '&') {
      size_t j = i + 1;
      while (j < n && j - i < 16 && sv[j] != ';') j++;
      if (j < n && sv[j] == ';') {
        uint32_t cp = 0;
        if (j - i == 3 && npdf_lit_eq(sv + i, "&lt;", 4))
          cp = '<';
        else if (j - i == 3 && npdf_lit_eq(sv + i, "&gt;", 4))
          cp = '>';
        else if (j - i == 4 && npdf_lit_eq(sv + i, "&amp", 4))
          cp = '&';
        else if (j - i == 5 && npdf_lit_eq(sv + i, "&quot", 5))
          cp = '"';
        else if (j - i == 5 && npdf_lit_eq(sv + i, "&apos", 5))
          cp = '\'';
        else if (sv[i + 1] == '#') {
          char number[16];
          size_t z = j - i - 2;
          npdf_memcpy_bytes(number, sv + i + 2, z);
          number[z] = 0;
          cp = (uint32_t)strtoul(number + (number[0] == 'x'), NULL,
                                 number[0] == 'x' ? 16 : 10);
        }
        if (cp) {
          char out[4];
          size_t z = npdf_utf8_encode(cp, out);
          npdf_buffer_append(&b, out, z);
          i = j;
          continue;
        }
      }
    }
    if (isspace((unsigned char)sv[i])) {
      if (b.size && npdf_buf_data(&b)[b.size - 1] != ' ') npdf_buffer_puts(&b, " ");
    } else
      npdf_buffer_append(&b, sv + i, 1);
  }
  if (b.size && npdf_buf_data(&b)[b.size - 1] == ' ') {
    b.size--;
    npdf_buf_data(&b)[b.size] = 0;
  }
  return npdf_buffer_take(&b);
}
static char* _Nullable _Owned __null_terminated xml_value(const char* __null_terminated xml,
                                const char* __null_terminated local) {
  if (!xml) return NULL;
  size_t length = strlen(local);
  size_t xml_len = strlen(xml);
  const char *__bidi_indexable xv = __null_terminated_to_indexable(xml);
  size_t i = 0;
  while (i < xml_len) {
    while (i < xml_len && xv[i] != '<') i++;
    if (i >= xml_len) break;
    size_t start = i + 1;
    if (start >= xml_len) break;
    char c = xv[start];
    if (c == '/' || c == '!' || c == '?') { i = start; continue; }
    size_t end = start;
    while (end < xml_len && !isspace((unsigned char)xv[end]) &&
           xv[end] != '>' && xv[end] != '/')
      end++;
    size_t name = start;
    for (size_t q = start; q < end; q++) if (xv[q] == ':') name = q + 1;
    const char *__bidi_indexable lv = __null_terminated_to_indexable(local);
    if (end - name == length && npdf_memcmp_bytes(xv + name, lv, length) == 0) {
      size_t content = end;
      while (content < xml_len && xv[content] != '>') content++;
      if (content >= xml_len) return NULL;
      content++;
      size_t tag_len = end - start;
      npdf_buffer close = {0};
      npdf_buffer_puts(&close, "</");
      npdf_buffer_append(&close, xv + start, tag_len);
      npdf_buffer_puts(&close, ">");
      char* closing = npdf_buffer_take(&close);
      if (!closing) return NULL;
      size_t clen = strlen(closing);
      const char *__bidi_indexable cv = __null_terminated_to_indexable(closing);
      size_t last_off = SIZE_MAX;
      for (size_t t = content; t + clen <= xml_len; t++) {
        size_t k = 0;
        while (k < clen && xv[t + k] == cv[k]) k++;
        if (k == clen) { last_off = t; break; }
      }
      free(closing);
      if (last_off != SIZE_MAX) return xml_text(xv + content, last_off - content);
    }
    i = end;
  }
  /* XMP compact attributes, including arbitrary namespace prefixes. */
  i = 0;
  while (i + length <= xml_len) {
    size_t k = 0;
    const char *__bidi_indexable lv = __null_terminated_to_indexable(local);
    while (k < length && xv[i + k] == lv[k]) k++;
    if (k == length && i > 0 &&
        (xv[i - 1] == ':' || isspace((unsigned char)xv[i - 1]))) {
      size_t q = i + length;
      while (q < xml_len && isspace((unsigned char)xv[q])) q++;
      if (q < xml_len && xv[q] == '=') {
        q++;
        while (q < xml_len && isspace((unsigned char)xv[q])) q++;
        if (q < xml_len) {
          char quote = xv[q++];
          if (quote == '\'' || quote == '"') {
            size_t e = q;
            while (e < xml_len && xv[e] != quote) e++;
            if (e < xml_len) return xml_text(xv + q, e - q);
          }
        }
      }
    }
    i++;
  }
  return NULL;
}
__unsafe int npdf_document_get_metadata(npdf_document* doc,
                                        npdf_metadata* _Owned _Nullable *out) {
  if (!out) return 0;
  *out = NULL;
  if (!doc) return 0;
  npdf_metadata* m = calloc(1, sizeof(*m));
  if (!m) return 0;
  npdf_value info, root, meta;
  npdf_value_init(&info);
  npdf_value_init(&root);
  npdf_value_init(&meta);
  npdf_document_get_info(doc, &info);
  m->title = info_string(&info, "Title");
  m->author = info_string(&info, "Author");
  m->subject = info_string(&info, "Subject");
  m->keywords = info_string(&info, "Keywords");
  m->creator = info_string(&info, "Creator");
  m->producer = info_string(&info, "Producer");
  m->creation_date = info_string(&info, "CreationDate");
  m->modification_date = info_string(&info, "ModDate");
  npdf_buffer raw = {0};
  npdf_buffer_puts(&raw, "{");
  if (info.kind == NPDF_VALUE_DICT)
    for (size_t i = 0; i < info.dict.count; i++) {
      const npdf_dict_entry* e = &npdf_value_dict_entries(&info)[i];
      if (i) npdf_buffer_puts(&raw, ",");
      npdf_buffer_json(&raw, e->key);
      npdf_buffer_puts(&raw, ":");
      if (e->value.kind == NPDF_VALUE_STRING) {
        char* s = npdf_pdf_string(
            NPDF_VIEW(const uint8_t *, e->value.str.data,
                      e->value.str.size ? e->value.str.size : 1),
            e->value.str.size);
        if (!s) raw.failed = 1;
        npdf_buffer_json(&raw, s);
        free(s);
      } else
        npdf_buffer_puts(&raw, "null");
    }
  npdf_buffer_puts(&raw, "}");
  m->info_json = npdf_buffer_take(&raw);
  npdf_resolved_object ro;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &ro);
  if (ro.success) npdf_value_move(&root, &ro.value);
  npdf_resolved_object_destroy(&ro);
  m->language = info_string(&root, "Lang");
  m->xmp = dup("");
  if (npdf_resolve_copy(doc, npdf_value_dict_get_const(&root, "Metadata"),
                        &meta) &&
      meta.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d;
    npdf_document_decode_stream(
        doc, &meta, meta.object_number, meta.generation, &d);
    if (d.success && d.size <= 16u * 1024u * 1024u) {
      free(m->xmp);
      m->xmp = npdf_utf8_clean(d.data, d.size);
    }
    npdf_decoded_stream_destroy(&d);
  }
  {
    char* _Nullable _Owned __null_terminated s = xml_value(m->xmp, "title");
    if (s && s[0]) { free(_Take(m->title)); m->title = s; } else free(s);
    s = xml_value(m->xmp, "creator");
    if (s && s[0]) { free(_Take(m->creator)); m->creator = s; } else free(s);
    s = xml_value(m->xmp, "description");
    if (s && s[0]) { free(_Take(m->subject)); m->subject = s; } else free(s);
    s = xml_value(m->xmp, "Keywords");
    if (s && s[0]) { free(_Take(m->keywords)); m->keywords = s; } else free(s);
    s = xml_value(m->xmp, "CreatorTool");
    if (s && s[0]) { free(_Take(m->creator)); m->creator = s; } else free(s);
    s = xml_value(m->xmp, "Producer");
    if (s && s[0]) { free(_Take(m->producer)); m->producer = s; } else free(s);
    s = xml_value(m->xmp, "CreateDate");
    if (s && s[0]) { free(_Take(m->creation_date)); m->creation_date = s; } else free(s);
    s = xml_value(m->xmp, "ModifyDate");
    if (s && s[0]) { free(_Take(m->modification_date)); m->modification_date = s; } else free(s);
  }
  if (!m->language || !m->language[0]) {
    char* _Nullable _Owned __null_terminated s = xml_value(m->xmp, "language");
    if (s) {
      free(m->language);
      m->language = s;
    }
  }
  m->page_count = npdf_document_page_count(doc);
  npdf_document_fingerprint(doc, m->document_id);
  size_t outline_count = npdf_document_outline_count(doc);
  m->outline = calloc(outline_count ? outline_count : 1, sizeof(*m->outline));
  m->outline_count = outline_count;
  int ok = m->info_json && m->xmp && m->language && m->outline && m->title &&
           m->author && m->subject && m->keywords && m->creator &&
           m->producer && m->creation_date && m->modification_date;
  if (ok)
    for (size_t i = 0; i < m->outline_count; i++) {
      if (!npdf_document_get_outline(doc, (uint32_t)i, &npdf_meta_outline_mut(m)[i])) {
        ok = 0;
        break;
      }
      char* title =
          npdf_pdf_string(__null_terminated_to_indexable(npdf_meta_outline(m)[i].title),
                      npdf_meta_outline(m)[i].title_len);
      if (!title) {
        ok = 0;
        break;
      }
      npdf_outline_item *oi = &npdf_meta_outline_mut(m)[i];
      free(_Take(oi->title));
      oi->title = (uint8_t*)title;
      oi->title_len = strlen(title);
    }
  size_t page_label_count = npdf_document_page_label_count(doc);
  m->page_labels = calloc(page_label_count ? page_label_count : 1,
                          sizeof(*m->page_labels));
  m->page_label_count = page_label_count;
  if (!m->page_labels) ok = 0;
  if (ok)
    for (size_t i = 0; i < m->page_label_count; i++)
      if (!npdf_document_get_page_label(doc, (uint32_t)i, &npdf_meta_labels_mut(m)[i])) {
        ok = 0;
        break;
      }
  npdf_value_destroy(&info);
  npdf_value_destroy(&root);
  npdf_value_destroy(&meta);
  if (!ok) {
    npdf_metadata_destroy(m);
    return 0;
  }
  *out = m;
  return 1;
}
__unsafe void npdf_metadata_destroy(npdf_metadata* _Owned m) {
  if (!m) return;
  free(m->title);
  free(m->author);
  free(m->subject);
  free(m->keywords);
  free(m->creator);
  free(m->producer);
  free(m->creation_date);
  free(m->modification_date);
  free(m->language);
  free(m->xmp);
  free(m->info_json);
  if (m->outline)
    for (size_t i = 0; i < m->outline_count; i++)
      npdf_outline_item_destroy(&npdf_meta_outline_mut(m)[i]);
  free(m->outline);
  if (m->page_labels)
    for (size_t i = 0; i < m->page_label_count; i++)
      npdf_page_label_destroy(&npdf_meta_labels_mut(m)[i]);
  free(m->page_labels);
  free(m);
}
char* _Nullable _Owned __null_terminated npdf_metadata_to_json(const npdf_metadata* m) {
  if (!m) return NULL;
  npdf_buffer b = {0};
  npdf_buffer_printf(
      &b, "{\"schema_version\":1,\"type\":\"metadata\",\"page_count\":%u",
      m->page_count);
  npdf_buffer_json_field(&b, "document_id", m->document_id);
  npdf_buffer_json_field(&b, "title", m->title);
  npdf_buffer_json_field(&b, "author", m->author);
  npdf_buffer_json_field(&b, "subject", m->subject);
  npdf_buffer_json_field(&b, "keywords", m->keywords);
  npdf_buffer_json_field(&b, "creator", m->creator);
  npdf_buffer_json_field(&b, "producer", m->producer);
  npdf_buffer_json_field(&b, "creation_date", m->creation_date);
  npdf_buffer_json_field(&b, "modification_date", m->modification_date);
  npdf_buffer_json_field(&b, "language", m->language);
  npdf_buffer_json_field(&b, "xmp", m->xmp);
  npdf_buffer_puts(&b, ",\"info\":");
  npdf_buffer_puts(&b, m->info_json);
  npdf_buffer_puts(&b, ",\"outline\":[");
  for (size_t i = 0; i < m->outline_count; i++) {
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_printf(&b,
                       "{\"depth\":%u,\"page_index\":", npdf_meta_outline(m)[i].depth);
    if (npdf_meta_outline(m)[i].dest_page == UINT32_MAX)
      npdf_buffer_puts(&b, "null");
    else
      npdf_buffer_printf(&b, "%u", npdf_meta_outline(m)[i].dest_page);
    npdf_buffer_puts(&b, ",\"title\":");
    npdf_buffer_json(&b, (const char*)npdf_meta_outline(m)[i].title);
    npdf_buffer_puts(&b, "}");
  }
  npdf_buffer_puts(&b, "],\"page_labels\":[");
  for (size_t i = 0; i < m->page_label_count; i++) {
    const npdf_page_label *l = &npdf_meta_labels(m)[i];
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_printf(
        &b, "{\"page_index\":%u,\"style\":%d,\"start_value\":%u,\"prefix\":",
        l->page_index, (int)l->style, l->start_value);
    npdf_buffer_json(&b, l->prefix);
    npdf_buffer_puts(&b, "}");
  }
  npdf_buffer_puts(&b, "]}");
  return npdf_buffer_take(&b);
}
static const char *__null_terminated _Static npdf_flag(int v) {
  if (v) return "true";
  return "false";
}
static const char *__null_terminated _Static npdf_comma(size_t i) {
  if (i) return ",";
  return "";
}

static void table_json(npdf_buffer* b, const npdf_table* t) {
  npdf_buffer_printf(b,
                     "{\"table_index\":%u,\"rows\":%u,\"columns\":%u,\"header_"
                     "rows\":%u,\"bounds\":",
                     t->table_index, t->rows, t->columns, t->header_rows);
  rect_json(b, t->bounds);
  npdf_buffer_puts(b, ",\"caption\":");
  npdf_buffer_json(b, t->caption);
  npdf_buffer_printf(
      b, ",\"continued\":%s,\"previous\":", npdf_flag(t->continued));
  if (t->continued)
    npdf_buffer_printf(b, "{\"page_index\":%u,\"table_index\":%u}",
                       t->previous_page, t->previous_table);
  else
    npdf_buffer_puts(b, "null");
  npdf_buffer_puts(b, ",\"cells\":[");
  int first = 1;
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &npdf_rag_cells_const(t)[i];
    if (!c->row_span || !c->column_span) continue;
    if (!first) npdf_buffer_puts(b, ",");
    first = 0;
    npdf_buffer_printf(b,
                       "{\"row\":%u,\"column\":%u,\"row_span\":%u,\"column_"
                       "span\":%u,\"bounds\":",
                       c->row, c->column, c->row_span, c->column_span);
    rect_json(b, c->bounds);
    npdf_buffer_puts(b, ",\"text\":");
    npdf_buffer_json(b, c->text);
    npdf_buffer_puts(b, "}");
  }
  npdf_buffer_puts(b, "]}");
}
char* _Nullable _Owned __null_terminated npdf_page_layout_to_json(const npdf_page_layout* p) {
  if (!p) return NULL;
  npdf_buffer b = {0};
  npdf_buffer_printf(&b,
                     "{\"schema_version\":1,\"type\":\"page\",\"page_index\":%"
                     "u,\"width\":%.6g,\"height\":%.6g,\"unmapped_characters\":"
                     "%u,\"warnings\":%u,\"raw_text\":",
                     p->page_index, p->width, p->height, p->unmapped_characters,
                     p->warnings);
  npdf_buffer_json(&b, p->raw_text);
  npdf_buffer_puts(&b, ",\"text\":");
  npdf_buffer_json(&b, p->text);
  npdf_buffer_puts(&b, ",\"spans\":[");
  for (size_t i = 0; i < p->span_count; i++) {
    const npdf_layout_span* s = &npdf_rag_spans_const(p)[i];
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_puts(&b, "{\"text\":");
    npdf_buffer_json(&b, s->text);
    npdf_buffer_puts(&b, ",\"bounds\":");
    rect_json(&b, s->bounds);
    npdf_buffer_printf(&b,
                       ",\"font_size\":%.6g,\"font_id\":%u,\"source_index\":%u,"
                       "\"vertical\":%s,\"unmapped\":%s,\"quad\":[",
                       s->font_size, s->font_id, s->source_index,
                       npdf_flag(s->vertical),
                       npdf_flag(s->unmapped));
    for (int j = 0; j < 8; j++)
      npdf_buffer_printf(&b, "%s%.6g", npdf_comma((size_t)j), s->quad[j]);
    npdf_buffer_puts(&b, "]}");
  }
  npdf_buffer_puts(&b, "],\"blocks\":[");
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* v = &npdf_rag_blocks_const(p)[i];
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_printf(&b, "{\"kind\":\"%s\",\"column\":%d,\"bounds\":",
                       kind_name(v->kind), v->column);
    rect_json(&b, v->bounds);
    npdf_buffer_puts(&b, ",\"text\":");
    npdf_buffer_json(&b, v->text);
    npdf_buffer_puts(&b, ",\"table_index\":");
    if (v->kind == NPDF_BLOCK_TABLE)
      npdf_buffer_printf(&b, "%u", v->table_index);
    else
      npdf_buffer_puts(&b, "null");
    npdf_buffer_puts(&b, ",\"span_indices\":[");
    for (size_t j = 0; j < v->span_count; j++)
      npdf_buffer_printf(&b, "%s%u", npdf_comma(j),
                         npdf_rag_span_indices_const(v)[j]);
    npdf_buffer_puts(&b, "]}");
  }
  npdf_buffer_puts(&b, "],\"tables\":[");
  for (size_t i = 0; i < p->table_count; i++) {
    if (i) npdf_buffer_puts(&b, ",");
    table_json(&b, &npdf_rag_tables_const(p)[i]);
  }
  npdf_buffer_puts(&b, "]}");
  return npdf_buffer_take(&b);
}
static void escaped(npdf_buffer* b, const char* s, int html) {
  const char *__bidi_indexable sv =
      __unsafe_null_terminated_to_indexable(s);
  for (const char *__bidi_indexable p = sv; *p; p++) {
    if (html) {
      if (*p == '&')
        npdf_buffer_puts(b, "&amp;");
      else if (*p == '<')
        npdf_buffer_puts(b, "&lt;");
      else if (*p == '>')
        npdf_buffer_puts(b, "&gt;");
      else if (*p == '\n')
        npdf_buffer_puts(b, "<br>");
      else
        npdf_buffer_append(b, p, 1);
    } else if (*p == '|')
      npdf_buffer_puts(b, "\\|");
    else if (*p == '\n')
      npdf_buffer_puts(b, "<br>");
    else
      npdf_buffer_append(b, p, 1);
  }
}
static void table_markdown(npdf_buffer* b, const npdf_table* t) {
  int merged = 0;
  for (size_t i = 0; i < t->cell_count; i++)
    if (npdf_rag_cells_const(t)[i].row_span > 1 ||
        npdf_rag_cells_const(t)[i].column_span > 1) merged = 1;
  if (t->caption && t->caption[0]) {
    npdf_buffer_puts(b, t->caption);
    npdf_buffer_puts(b, "\n\n");
  }
  if (merged) npdf_buffer_puts(b, "<table>\n");
  for (uint32_t r = 0; r < t->rows; r++) {
    npdf_buffer_puts(b, merged ? "<tr>" : "|");
    for (size_t i = 0; i < t->cell_count; i++) {
      const npdf_table_cell* c = &npdf_rag_cells_const(t)[i];
      if (c->row != r || !c->row_span || !c->column_span) continue;
      if (merged)
        npdf_buffer_printf(b, "<td rowspan=\"%u\" colspan=\"%u\">", c->row_span,
                           c->column_span);
      else
        npdf_buffer_puts(b, " ");
      escaped(b, c->text ? c->text : "", merged);
      npdf_buffer_puts(b, merged ? "</td>" : " |");
    }
    npdf_buffer_puts(b, merged ? "</tr>\n" : "\n");
    if (!merged && r == 0) {
      npdf_buffer_puts(b, "|");
      for (uint32_t c = 0; c < t->columns; c++) npdf_buffer_puts(b, " --- |");
      npdf_buffer_puts(b, "\n");
    }
  }
  if (merged) npdf_buffer_puts(b, "</table>\n");
  npdf_buffer_puts(b, "\n");
}
/* --- per-table export (parity with the C++ Table::to_csv/html/json/markdown) --- */

/* RFC 4180 field: quoted when it holds a comma, quote or line break. */
static void csv_field(npdf_buffer* b, const char *_Nullable __null_terminated s) {
  if (!s) return;
  const char *__bidi_indexable sv = __unsafe_null_terminated_to_indexable(s);
  int quote = 0;
  for (const char *__bidi_indexable p = sv; *p; p++)
    if (*p == ',' || *p == '"' || *p == '\n' || *p == '\r') quote = 1;
  if (!quote) {
    npdf_buffer_puts(b, s);
    return;
  }
  npdf_buffer_puts(b, "\"");
  for (const char *__bidi_indexable p = sv; *p; p++) {
    if (*p == '"') npdf_buffer_puts(b, "\"");
    npdf_buffer_append(b, p, 1);
  }
  npdf_buffer_puts(b, "\"");
}

/* Cell whose top-left position is (row, column), or NULL. */
static const npdf_table_cell *_Nullable table_cell_at(const npdf_table* t, uint32_t row,
                                                      uint32_t column) {
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &npdf_rag_cells_const(t)[i];
    if (c->row == row && c->column == column && c->row_span && c->column_span) return c;
  }
  return NULL;
}

char* _Nullable _Owned __null_terminated npdf_table_to_csv(const npdf_table* t) {
  if (!t) return NULL;
  npdf_buffer b = {0};
  for (uint32_t r = 0; r < t->rows; r++) {
    for (uint32_t col = 0; col < t->columns; col++) {
      if (col) npdf_buffer_puts(&b, ",");
      /* A spanned cell's text goes in its top-left position only. */
      const npdf_table_cell* c = table_cell_at(t, r, col);
      if (c) csv_field(&b, c->text);
    }
    npdf_buffer_puts(&b, "\r\n");
  }
  if (b.failed || !b.data) npdf_buffer_puts(&b, "");
  return npdf_buffer_take(&b);
}

char* _Nullable _Owned __null_terminated npdf_table_to_html(const npdf_table* t) {
  if (!t) return NULL;
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, "<table>\n");
  if (t->caption && t->caption[0]) {
    npdf_buffer_puts(&b, "<caption>");
    escaped(&b, t->caption, 1);
    npdf_buffer_puts(&b, "</caption>\n");
  }
  for (uint32_t r = 0; r < t->rows; r++) {
    npdf_buffer_puts(&b, "<tr>");
    const char *__null_terminated tag = "td";
    if (r < t->header_rows) tag = "th";
    for (size_t i = 0; i < t->cell_count; i++) {
      const npdf_table_cell* c = &npdf_rag_cells_const(t)[i];
      if (c->row != r || !c->row_span || !c->column_span) continue;
      npdf_buffer_printf(&b, "<%s", tag);
      if (c->row_span > 1) npdf_buffer_printf(&b, " rowspan=\"%u\"", c->row_span);
      if (c->column_span > 1) npdf_buffer_printf(&b, " colspan=\"%u\"", c->column_span);
      npdf_buffer_puts(&b, ">");
      escaped(&b, c->text ? c->text : "", 1);
      npdf_buffer_printf(&b, "</%s>", tag);
    }
    npdf_buffer_puts(&b, "</tr>\n");
  }
  npdf_buffer_puts(&b, "</table>\n");
  return npdf_buffer_take(&b);
}

char* _Nullable _Owned __null_terminated npdf_table_to_json(const npdf_table* t) {
  if (!t) return NULL;
  npdf_buffer b = {0};
  table_json(&b, t);
  return npdf_buffer_take(&b);
}

char* _Nullable _Owned __null_terminated npdf_table_to_markdown(const npdf_table* t) {
  if (!t) return NULL;
  npdf_buffer b = {0};
  table_markdown(&b, t);
  return npdf_buffer_take(&b);
}

char* _Nullable _Owned __null_terminated npdf_page_layout_to_markdown(const npdf_page_layout* p) {
  if (!p) return NULL;
  npdf_buffer b = {0};
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* v = &npdf_rag_blocks_const(p)[i];
    if (v->kind == NPDF_BLOCK_TABLE) {
      if (v->table_index < p->table_count) {
        table_markdown(&b, &npdf_rag_tables_const(p)[v->table_index]);
      }
      continue;
    }
    if (v->kind == NPDF_BLOCK_HEADER || v->kind == NPDF_BLOCK_FOOTER) continue;
    if (v->kind == NPDF_BLOCK_HEADING) npdf_buffer_puts(&b, "## ");
    npdf_buffer_puts(&b, v->text);
    npdf_buffer_puts(&b, "\n\n");
  }
  return npdf_buffer_take(&b);
}

/* A session retains only margin signatures and the previous page's table
 * geometry/header text. It never retains page pixels or full page layouts. */
typedef struct {
  char* _Owned _Nullable __null_terminated key;
  uint32_t count, last_page;
} margin;
typedef struct {
  double x0, x1;
  uint32_t columns, page, index;
  char* _Owned _Nullable __null_terminated header;
} prior_table;
struct npdf_rag_session {
  npdf_document* _Unchecked doc;
  npdf_rag_options options;
  uint32_t next, count;
  margin* _Nullable _Owned margins;
  size_t margin_count;
  prior_table* _Nullable _Owned prior;
  size_t prior_count;
};
__unsafe static margin *__bidi_indexable npdf_s_margins(npdf_rag_session *s) {
  return NPDF_VIEW(margin *, s->margins,
                                       s->margin_count ? s->margin_count : 1);
}
__unsafe static prior_table *__bidi_indexable npdf_s_priors(npdf_rag_session *s) {
  return NPDF_VIEW(prior_table *, s->prior,
                                       s->prior_count ? s->prior_count : 1);
}
static char* _Nullable _Owned __null_terminated margin_key(const char* s) {
  npdf_buffer b = {0};
  int digit = 0;
  const unsigned char *__bidi_indexable pv =
      (const unsigned char *)__null_terminated_to_indexable(s);
  for (const unsigned char *__bidi_indexable p = pv; *p; p++) {
    if (isdigit(*p)) {
      if (!digit) npdf_buffer_puts(&b, "#");
      digit = 1;
    } else {
      digit = 0;
      npdf_buffer_append(&b, p, 1);
    }
  }
  return npdf_buffer_take(&b);
}
static char* _Nullable _Owned __null_terminated table_header(const npdf_table* t) {
  npdf_buffer b = {0};
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &npdf_rag_cells(t)[i];
    if (c->row >= t->header_rows) break;
    npdf_buffer_puts(&b, c->text);
    npdf_buffer_puts(&b, "|");
  }
  return npdf_buffer_take(&b);
}
__unsafe static void free_prior(npdf_rag_session* s) {
  prior_table *__bidi_indexable pr = npdf_s_priors(s);
  for (size_t i = 0; i < s->prior_count; i++) free(_Take(pr[i].header));
  free(s->prior);
  s->prior = NULL;
  s->prior_count = 0;
}
__unsafe int npdf_rag_session_create(npdf_document* doc,
                            const npdf_rag_options* _Nullable options,
                            npdf_rag_session* _Owned _Nullable *out) {
  if (!out) return 0;
  *out = NULL;
  if (!doc) return 0;
  npdf_rag_session* s = calloc(1, sizeof(*s));
  if (!s) return 0;
  s->doc = doc;
  npdf_rag_options_init(&s->options);
  if (options) {
    if (options->struct_size != sizeof(*options)) {
      free(s);
      return 0;
    }
    s->options = *options;
  }
  s->count = npdf_document_page_count(doc);
  npdf_rag_options scan;
  npdf_memcpy_bytes(&scan, &s->options, sizeof(scan));
  scan.detect_tables = 0;
  for (uint32_t i = 0; i < s->count; i++) {
    npdf_page_layout* slots[1] = {NULL};
    if (!npdf_document_extract_page_layout(doc, i, &scan, &slots[0])) {
      npdf_rag_session_destroy(s);
      return 0;
    }
    npdf_page_layout* p = slots[0];
    for (size_t j = 0; j < p->block_count; j++) {
      npdf_layout_block* b = &npdf_rag_blocks(p)[j];
      if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
        continue;
      char* key = margin_key(b->text);
      if (!key) {
        npdf_page_layout_destroy(p);
        npdf_rag_session_destroy(s);
        return 0;
      }
      size_t k = 0;
      while (k < s->margin_count && strcmp(npdf_s_margins(s)[k].key, key)) k++;
      if (k < s->margin_count) {
        if (npdf_s_margins(s)[k].last_page != i) {
          npdf_s_margins(s)[k].count++;
          npdf_s_margins(s)[k].last_page = i;
        }
        free(key);
      } else if (s->margin_count < 1024) {
        void* q =
            realloc(s->margins, (s->margin_count + 1) * sizeof(*s->margins));
        if (!q) {
          free(key);
          npdf_page_layout_destroy(p);
          npdf_rag_session_destroy(s);
          return 0;
        }
        s->margins = q;
        margin *marg = &npdf_s_margins(s)[s->margin_count++];
        marg->key = key;
        marg->count = 1;
        marg->last_page = i;
        s->margin_count++;
      } else
        free(key);
    }
    npdf_page_layout_destroy(p);
  }
  *out = s;
  return 1;
}
__unsafe int npdf_rag_next_page(npdf_rag_session* s,
                            npdf_page_layout* _Owned _Nullable *out) {
  npdf_buffer text = {0};
  if (!out || !s) return -1;
  *out = NULL;
  if (s->next >= s->count) return 0;
  if (!npdf_document_extract_page_layout(s->doc, s->next, &s->options, out))
    return -1;
  npdf_page_layout* p = *out;
  for (size_t j = 0; j < p->block_count; j++) {
    npdf_layout_block* b = &npdf_rag_blocks(p)[j];
    if (b->kind == NPDF_BLOCK_TABLE) continue;
    if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
      continue;
    char* key = margin_key(b->text);
    if (!key) goto fail;
    for (size_t k = 0; k < s->margin_count; k++)
      if (npdf_s_margins(s)[k].count >= 2 && !strcmp(npdf_s_margins(s)[k].key, key))
        b->kind = b->bounds.y0 < p->height / 2 ? NPDF_BLOCK_HEADER
                                               : NPDF_BLOCK_FOOTER;
    free(key);
  }
  for (size_t j = 0; j < p->table_count; j++) {
    npdf_table* t = &npdf_rag_tables(p)[j];
    char* h = table_header(t);
    if (!h) goto fail;
    for (size_t k = 0; k < s->prior_count; k++) {
      prior_table* prev = &npdf_s_priors(s)[k];
      if (prev->page + 1 == p->page_index && prev->columns == t->columns &&
          fabs(prev->x0 - t->bounds.x0) < 3 &&
          fabs(prev->x1 - t->bounds.x1) < 3 && !strcmp(prev->header, h)) {
        t->continued = 1;
        t->previous_page = prev->page;
        t->previous_table = prev->index;
        break;
      }
    }
    free(h);
  }
  free_prior(s);
  if (p->table_count) {
    s->prior = calloc(p->table_count, sizeof(*s->prior));
    if (!s->prior) goto fail;
    for (size_t i = 0; i < p->table_count; i++) {
      npdf_table* t = &npdf_rag_tables(p)[i];
      if (t->bounds.y1 < p->height * .75) continue;
      prior_table* v = &npdf_s_priors(s)[s->prior_count++];
      *v = (prior_table){t->bounds.x0,  t->bounds.x1,   t->columns,
                         p->page_index, t->table_index, NULL};
      v->header = table_header(t);
      if (!v->header) goto fail;
    }
  }
  free(p->text);
  for (size_t i = 0; i < p->block_count; i++) {
    npdf_layout_block* b = &npdf_rag_blocks(p)[i];
    if (b->kind == NPDF_BLOCK_HEADER || b->kind == NPDF_BLOCK_FOOTER ||
        b->kind == NPDF_BLOCK_TABLE)
      continue;
    if (text.size) npdf_buffer_puts(&text, "\n\n");
    npdf_buffer_puts(&text, b->text);
  }
  p->text = npdf_buffer_take(&text);
  if (!p->text) goto fail;
  s->next++;
  return 1;
fail:
  npdf_page_layout_destroy(*out);
  *out = NULL;
  return -1;
}
__unsafe void npdf_rag_session_destroy(npdf_rag_session* _Owned s) {
  if (!s) return;
  for (size_t i = 0; i < s->margin_count; i++) free(npdf_s_margins(s)[i].key);
  free(s->margins);
  free_prior(s);
  free(s);
}
static size_t characters(const char* s) {
  size_t n = 0;
  const char *__bidi_indexable sv =
      __unsafe_null_terminated_to_indexable(s);
  for (size_t i = 0; sv[i]; i++)
    if (((unsigned char)sv[i] & 0xc0) != 0x80) n++;
  return n;
}
static size_t bytes_for(const char *__bidi_indexable s, size_t count) {
  size_t i = 0;
  while (s[i] && count) {
    i++;
    while (((unsigned char)s[i] & 0xc0) == 0x80) i++;
    count--;
  }
  return i;
}
__unsafe static char* _Nullable _Owned __null_terminated section_for(const npdf_metadata* m, uint32_t page) {
  npdf_buffer b = {0};
  const char *_Nullable _Unchecked titles[64] = {0};
  if (m)
    for (size_t i = 0; i < m->outline_count; i++) {
      const npdf_outline_item* o = &npdf_meta_outline(m)[i];
      if (o->dest_page == UINT32_MAX || o->dest_page > page || o->depth >= 64)
        continue;
      titles[o->depth] = (char*)o->title;
      for (size_t j = o->depth + 1; j < 64; j++) titles[j] = NULL;
    }
  for (size_t i = 0; i < 64; i++)
    if (titles[i]) {
      if (b.size) npdf_buffer_puts(&b, " / ");
      npdf_buffer_puts(&b, titles[i]);
    }
  return npdf_buffer_take(&b);
}
__unsafe static int add_chunk(npdf_chunk* _Unchecked *out, size_t* count, const npdf_metadata* m,
                     uint32_t page, uint32_t block, npdf_rect bounds,
                     const char* section, const char* text, size_t n,
                     uint32_t table, uint32_t first, uint32_t end,
                     const npdf_rag_options* o) {
  void* q = realloc(*out, (*count + 1) * sizeof(**out));
  if (!q) return 0;
  *out = q;
  npdf_chunk *__bidi_indexable items =
      NPDF_VIEW(npdf_chunk *, *out, *count + 1);
  npdf_chunk* c = &items[(*count)++];
  npdf_memset_bytes(c, 0, sizeof(*c));
  char *_Owned _Nullable buf = malloc(n + 1);
  if (!buf) return 0;
  {
    char *__bidi_indexable bv = NPDF_VIEW(char *, buf, n + 1);
    npdf_memcpy_bytes(bv, __unsafe_null_terminated_to_indexable(text), n);
    bv[n] = 0;
  }
  c->text = buf;
  c->document_id = dup(m ? m->document_id : "");
  c->section = dup(section);
  c->page_index = page;
  c->block_index = block;
  c->bounds = bounds;
  c->table_index = table;
  c->is_table = table != UINT32_MAX;
  c->row_start = first;
  c->row_end = end;
  c->oversized = characters(c->text) > o->chunk_characters;
  npdf_buffer id = {0};
  npdf_buffer_printf(&id, "%s:v1:%zu:%zu:p%u:%s%u:%u:%zu",
                     m ? m->document_id : "", o->chunk_characters,
                     o->overlap_characters, page, c->is_table ? "t" : "b",
                     c->is_table ? table : block, first, *count - 1);
  c->id = npdf_buffer_take(&id);
  return c->id && c->document_id && c->section;
}
static void row_text(npdf_buffer* b, const npdf_table* t, uint32_t row) {
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &npdf_rag_cells(t)[i];
    if (c->row != row || !c->row_span || !c->column_span) continue;
    if (c->column) npdf_buffer_puts(b, " | ");
    npdf_buffer_puts(b, c->text);
  }
  npdf_buffer_puts(b, "\n");
}
__unsafe int npdf_page_make_chunks(const npdf_page_layout* p, const npdf_metadata* m,
                          const npdf_rag_options* _Nullable options,
                          npdf_chunk* _Owned _Nullable *out, size_t* count) {
  if (!out || !count) return 0;
  *out = NULL;
  *count = 0;
  if (!p) return 0;
  npdf_rag_options def;
  npdf_rag_options_init(&def);
  if (!options) options = &def;
  if (options->struct_size != sizeof(*options) || !options->chunk_characters ||
      options->overlap_characters >= options->chunk_characters)
    return 0;
  char* section = section_for(m, p->page_index);
  if (!section) return 0;
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* b = &npdf_rag_blocks(p)[i];
    if (b->kind == NPDF_BLOCK_HEADER || b->kind == NPDF_BLOCK_FOOTER ||
        b->kind == NPDF_BLOCK_TABLE)
      continue;
    if (b->kind == NPDF_BLOCK_HEADING) {
      free(section);
      section = dup(b->text);
      if (!section) goto fail;
    }
    size_t offset = 0, total = strlen(b->text);
    while (offset < total) {
      const char *__bidi_indexable s =
          __unsafe_null_terminated_to_indexable(b->text) + offset;
      size_t n = bytes_for(s, options->chunk_characters);
      if (n < total - offset) {
        size_t cut = n;
        while (cut > n / 2 && s[cut] != ' ' && s[cut] != '\n') cut--;
        if (cut > n / 2) n = cut;
      }
      if (!add_chunk(out, count, m, p->page_index, (uint32_t)i, b->bounds,
                     section, s, n, UINT32_MAX, (uint32_t)offset,
                     (uint32_t)(offset + n), options))
        goto fail;
      if (offset + n == total) break;
      size_t units = 0;
      for (size_t j = 0; j < n; j++)
        if (((unsigned char)s[j] & 0xc0) != 0x80) units++;
      size_t advance = units > options->overlap_characters
                           ? units - options->overlap_characters
                           : units;
      size_t z = bytes_for(s, advance);
      if (!z) goto fail;
      offset += z;
    }
  }
  for (size_t i = 0; i < p->table_count; i++) {
    const npdf_table* t = &npdf_rag_tables(p)[i];
    uint32_t block = UINT32_MAX;
    free(section);
    section = section_for(m, p->page_index);
    if (!section) goto fail;
    for (size_t j = 0; j < p->block_count; j++) {
      if (npdf_rag_blocks(p)[j].kind == NPDF_BLOCK_HEADING) {
        free(section);
        section = dup(npdf_rag_blocks(p)[j].text);
        if (!section) goto fail;
      }
      if (npdf_rag_blocks(p)[j].kind == NPDF_BLOCK_TABLE &&
          npdf_rag_blocks(p)[j].table_index == i) {
        block = (uint32_t)j;
        break;
      }
    }
    npdf_buffer head = {0};
    npdf_buffer_puts(&head, t->caption);
    npdf_buffer_puts(&head, "\n");
    for (uint32_t r = 0; r < t->header_rows && r < t->rows; r++)
      row_text(&head, t, r);
    char* header = npdf_buffer_take(&head);
    if (!header) goto fail;
    uint32_t row = t->header_rows;
    while (row < t->rows) {
      uint32_t first = row;
      npdf_buffer b = {0};
      npdf_buffer_puts(&b, header);
      do {
        npdf_buffer next = {0};
        row_text(&next, t, row);
        char* text = npdf_buffer_take(&next);
        if (!text) {
          free(header);
          free(b.data);
          goto fail;
        }
        if (row > first &&
            characters(b.data) + characters(text) > options->chunk_characters) {
          free(text);
          break;
        }
        npdf_buffer_puts(&b, text);
        free(text);
        row++;
      } while (row < t->rows);
      char* text = npdf_buffer_take(&b);
      if (!text) {
        free(header);
        goto fail;
      }
      int ok =
          add_chunk(out, count, m, p->page_index, block, t->bounds, section,
                    text, strlen(text), (uint32_t)i, first, row, options);
      free(text);
      if (!ok) {
        free(header);
        goto fail;
      }
    }
    free(header);
  }
  /* Stable ordering keeps row groups and overlapping text chunks together. */
  for (size_t i = 1; i < *count; i++) {
    npdf_chunk value;
    npdf_memset_bytes(&value, 0, sizeof(value));
    npdf_chunk_move(&value, &npdf_chunks(out, *count)[i]);
    size_t j = i;
    while (j && npdf_chunks(out, *count)[j - 1].block_index > value.block_index) {
      npdf_chunk_move(&npdf_chunks(out, *count)[j], &npdf_chunks(out, *count)[j - 1]);
      j--;
    }
    npdf_chunk_move(&npdf_chunks(out, *count)[j], &value);
  }
  free(section);
  return 1;
fail:
  free(section);
  npdf_chunks_destroy(*out, *count);
  *out = NULL;
  *count = 0;
  return 0;
}
__unsafe void npdf_chunks_destroy(npdf_chunk *_Unchecked _Owned c, size_t n) {
  if (c) {
    npdf_chunk *__bidi_indexable cv = NPDF_VIEW(npdf_chunk *, c, n ? n : 1);
    for (size_t i = 0; i < n; i++) {
      free(cv[i].id);
      free(cv[i].document_id);
      free(cv[i].text);
      free(cv[i].section);
    }
    free(c);
  }
}
char* _Nullable _Owned __null_terminated npdf_chunk_to_json(const npdf_chunk* c) {
  if (!c) return NULL;
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, "{\"schema_version\":1,\"type\":\"chunk\",\"id\":");
  npdf_buffer_json(&b, c->id);
  npdf_buffer_puts(&b, ",\"document_id\":");
  npdf_buffer_json(&b, c->document_id);
  npdf_buffer_puts(&b, ",\"section\":");
  npdf_buffer_json(&b, c->section);
  npdf_buffer_puts(&b, ",\"text\":");
  npdf_buffer_json(&b, c->text);
  npdf_buffer_printf(
      &b,
      ",\"page_index\":%u,\"block_index\":%u,\"table_index\":%u,\"is_table\":%"
      "s,\"row_start\":%u,\"row_end\":%u,\"oversized\":%s,\"bounds\":",
      c->page_index, c->block_index, c->table_index,
      npdf_flag(c->is_table), c->row_start, c->row_end,
      npdf_flag(c->oversized));
  rect_json(&b, c->bounds);
  npdf_buffer_puts(&b, "}");
  return npdf_buffer_take(&b);
}
