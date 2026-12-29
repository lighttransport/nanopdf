/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-rag.h"

#include "npdf-safec.h"
#include <stdlib.h>

const npdf_outline_item *_Nullable npdf_metadata_outline_at(
    const npdf_metadata *_Nullable m, size_t i) {
  if (!m || !m->outline || i >= m->outline_count) return NULL;
  return m->outline[i];
}
static npdf_outline_item *npdf_meta_outline_mut_at(npdf_metadata *m, size_t i) {
  if (!m->outline || i >= m->outline_count) abort();
  npdf_outline_item *_Nullable item = m->outline[i];
  if (!item) abort();
  return item;
}
const npdf_page_label *_Nullable npdf_metadata_page_label_at(
    const npdf_metadata *_Nullable m, size_t i) {
  if (!m || !m->page_labels || i >= m->page_label_count) return NULL;
  return m->page_labels[i];
}
static npdf_page_label *npdf_meta_labels_mut_at(npdf_metadata *m, size_t i) {
  if (!m->page_labels || i >= m->page_label_count) abort();
  npdf_page_label *_Nullable label = m->page_labels[i];
  if (!label) abort();
  return label;
}

static const npdf_layout_span *__bidi_indexable npdf_rag_spans_const(
    const npdf_page_layout *p) {
  if (!p->spans) abort();
  return p->spans;
}
static npdf_layout_block *__bidi_indexable npdf_rag_blocks(const npdf_page_layout *p) {
  if (!p->blocks) abort();
  return p->blocks;
}
static const npdf_layout_block *__bidi_indexable npdf_rag_blocks_const(
    const npdf_page_layout *p) {
  if (!p->blocks) abort();
  return p->blocks;
}

static const npdf_table *__bidi_indexable npdf_rag_tables_const(
    const npdf_page_layout *p) {
  if (!p->tables) abort();
  return p->tables;
}
static npdf_table *__bidi_indexable npdf_rag_tables(const npdf_page_layout *p) {
  if (!p->tables) abort();
  return p->tables;
}
static const npdf_table_cell *__bidi_indexable npdf_rag_cells_const(
    const npdf_table *t) {
  if (!t->cells) abort();
  return t->cells;
}
static npdf_table_cell *__bidi_indexable npdf_rag_cells(const npdf_table *t) {
  if (!t->cells) abort();
  return t->cells;
}

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-util.h"

static int npdf_lit_eq(const char *__bidi_indexable p,
                              const char *__null_terminated lit, size_t litlen) {
  const char *__bidi_indexable l = __null_terminated_to_indexable(lit);
  for (size_t k = 0; k < litlen; k++) if (p[k] != l[k]) return 0;
  return 1;
}

typedef struct {
  npdf_chunk *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t count, cap;
} npdf_chunk_vec;
static int put_size(npdf_buffer *b, size_t v) {
  char tmp[32];
  size_t n = 0;
  if (!v) tmp[n++] = '0';
  while (v) {
    tmp[n++] = (char)('0' + (int)(v % 10));
    v /= 10;
  }
  for (size_t i = 0; i < n / 2; ++i) {
    char t = tmp[i];
    tmp[i] = tmp[n - 1 - i];
    tmp[n - 1 - i] = t;
  }
  return npdf_buffer_append(b, tmp, n);
}
static char* _Nullable _Owned __null_terminated dup(const char *__null_terminated _Noescape s) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, s);
  return npdf_buffer_take(&b);
}
void npdf_rag_free(void *_Owned _Nullable p) { free(p); }
static void rect_json(npdf_buffer* b, npdf_rect r) {
  npdf_buffer_printf(b, "[%.6g,%.6g,%.6g,%.6g]", r.x0, r.y0, r.x1, r.y1);
}
static const char* _Static kind_name(npdf_block_kind k) {
  static const char* _Static const names[] = {"paragraph", "heading", "list", "caption",
                                "header",    "footer",  "table"};
  return (unsigned)k < 7 ? names[k] : "paragraph";
}
static char* _Nullable _Owned __null_terminated info_string(const npdf_value* info, const char* __null_terminated key) {
  const npdf_value* v = npdf_value_dict_get_const(info, key);
  if (v && v->kind == NPDF_VALUE_STRING) {
    size_t n = npdf_value_string_size(v);
    if (n) return npdf_pdf_string(npdf_bytes_view(npdf_value_string_data(v), n), n);
  }
  return dup("");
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
      if (b.size && b.data && b.data[b.size - 1] != ' ') npdf_buffer_puts(&b, " ");
    } else
      npdf_buffer_append(&b, sv + i, 1);
  }
  if (b.size && b.data && b.data[b.size - 1] == ' ') {
    b.size--;
    b.data[b.size] = 0;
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
/* Preserve the complete storage bound of the terminated ID field. */
static void set_document_id(const npdf_document *doc, char (*id)[65]) {
  npdf_document_fingerprint(doc, *id);
}

int npdf_document_get_metadata(npdf_document* doc,
                               npdf_metadata* _Owned _Nullable *out) {
  if (!out) return 0;
  npdf_metadata *_Owned _Nullable previous = _Take(*out);
  if (previous) npdf_metadata_destroy(previous);
  if (!doc) return 0;
  npdf_metadata *_Owned _Nullable m = calloc(1, sizeof(*m));
  if (!m) return 0;
  npdf_value info = {0}, root = {0}, meta = {0};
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
  if (info.kind == NPDF_VALUE_DICT) {
    const npdf_dict_entry *__bidi_indexable entries = npdf_value_dict_entries(&info);
    for (size_t i = 0; entries && i < info.dict.count; i++) {
      const npdf_dict_entry *e = &entries[i];
      if (i) npdf_buffer_puts(&raw, ",");
      npdf_buffer_json(&raw, e->key);
      npdf_buffer_puts(&raw, ":");
      if (e->value.kind == NPDF_VALUE_STRING) {
        size_t n = npdf_value_string_size(&e->value);
        char *_Nullable _Owned __null_terminated s = NULL;
        if (n) {
          const uint8_t *data = npdf_value_string_data(&e->value);
          if (data) s = npdf_pdf_string(npdf_bytes_view(data, n), n);
        } else {
          s = npdf_strdup("");
        }
        if (!s) raw.failed = 1;
        npdf_buffer_json(&raw, s);
        free(_Take(s));
      } else
        npdf_buffer_puts(&raw, "null");
    }
  }
  npdf_buffer_puts(&raw, "}");
  m->info_json = npdf_buffer_take(&raw);
  npdf_resolved_object ro;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &ro);
  if (ro.success) npdf_value_move(&root, &ro.value);
  npdf_resolved_object_destroy(&ro);
  m->language = info_string(&root, "Lang");
  m->xmp = dup("");
  const npdf_value *metadata_value = npdf_value_dict_get_const(&root, "Metadata");
  if (metadata_value &&
      npdf_resolve_copy(doc, metadata_value, &meta) &&
      meta.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d;
    npdf_document_decode_stream(
        doc, &meta, meta.object_number, meta.generation, &d);
    if (d.success && d.data && d.size <= 16u * 1024u * 1024u) {
      free(_Take(m->xmp));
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
      free(_Take(m->language));
      m->language = s;
    }
  }
  m->page_count = npdf_document_page_count(doc);
  set_document_id(doc, &m->document_id);
  size_t outline_count = npdf_document_outline_count(doc);
  free(_Take(m->outline));
  m->outline = calloc(outline_count ? outline_count : 1, sizeof(*m->outline));
  m->outline_count = outline_count;
  int ok = m->info_json && m->xmp && m->language && m->outline && m->title &&
           m->author && m->subject && m->keywords && m->creator &&
           m->producer && m->creation_date && m->modification_date;
  for (size_t i = 0; ok && m->outline && i < m->outline_count; i++) {
    npdf_outline_item *_Owned _Nullable item = calloc(1, sizeof(*item));
    if (!item) {
      ok = 0;
      break;
    }
    m->outline[i] = _Take(item);
    npdf_outline_item *oi = npdf_meta_outline_mut_at(m, i);
    if (!npdf_document_get_outline(doc, (uint32_t)i, oi)) {
      ok = 0;
      break;
    }
    char *_Owned _Nullable __null_terminated title = NULL;
    if (oi->title && oi->title_len) {
      /* PDF strings can contain NUL bytes, particularly UTF-16 titles. */
      const char *__bidi_indexable bytes = __null_terminated_to_indexable(oi->title);
      title = npdf_pdf_string(npdf_bytes_view(bytes, oi->title_len), oi->title_len);
    } else {
      title = npdf_strdup("");
    }
    if (!title) {
      ok = 0;
      break;
    }
    free(_Take(oi->title));
    oi->title = _Take(title);
    oi->title_len = oi->title ? strlen(oi->title) : 0;
  }
  size_t page_label_count = npdf_document_page_label_count(doc);
  free(_Take(m->page_labels));
  m->page_labels = calloc(page_label_count ? page_label_count : 1,
                          sizeof(*m->page_labels));
  m->page_label_count = page_label_count;
  if (!m->page_labels) ok = 0;
  for (size_t i = 0; ok && m->page_labels && i < m->page_label_count; i++) {
    npdf_page_label *_Owned _Nullable label = calloc(1, sizeof(*label));
    if (!label) {
      ok = 0;
      break;
    }
    m->page_labels[i] = _Take(label);
    if (!npdf_document_get_page_label(doc, (uint32_t)i, npdf_meta_labels_mut_at(m, i))) {
      ok = 0;
      break;
    }
  }
  npdf_value_destroy(&info);
  npdf_value_destroy(&root);
  npdf_value_destroy(&meta);
  if (!ok) {
    npdf_metadata_destroy(_Take(m));
    return 0;
  }
  *out = _Take(m);
  return 1;
}
void npdf_metadata_destroy(npdf_metadata* _Owned m) {
  if (!m) return;
  free(_Take(m->title));
  free(_Take(m->author));
  free(_Take(m->subject));
  free(_Take(m->keywords));
  free(_Take(m->creator));
  free(_Take(m->producer));
  free(_Take(m->creation_date));
  free(_Take(m->modification_date));
  free(_Take(m->language));
  free(_Take(m->xmp));
  free(_Take(m->info_json));
  if (m->outline) {
    for (size_t i = 0; i < m->outline_count; i++) {
      npdf_outline_item *_Owned _Nullable item = _Take(m->outline[i]);
      if (item) {
        npdf_outline_item_destroy(item);
        free(item);
      }
    }
    free(_Take(m->outline));
  }
  if (m->page_labels) {
    for (size_t i = 0; i < m->page_label_count; i++) {
      npdf_page_label *_Owned _Nullable label = _Take(m->page_labels[i]);
      if (label) {
        npdf_page_label_destroy(label);
        free(label);
      }
    }
    free(_Take(m->page_labels));
  }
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
    const npdf_outline_item *_Nullable item = npdf_metadata_outline_at(m, i);
    if (!item) {
      npdf_buffer_destroy(&b);
      return NULL;
    }
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_printf(&b,
                       "{\"depth\":%u,\"page_index\":", item->depth);
    if (item->dest_page == UINT32_MAX)
      npdf_buffer_puts(&b, "null");
    else
      npdf_buffer_printf(&b, "%u", item->dest_page);
    npdf_buffer_puts(&b, ",\"title\":");
    npdf_buffer_json(&b, (const char*)item->title);
    npdf_buffer_puts(&b, "}");
  }
  npdf_buffer_puts(&b, "],\"page_labels\":[");
  for (size_t i = 0; i < m->page_label_count; i++) {
    const npdf_page_label *_Nullable l = npdf_metadata_page_label_at(m, i);
    if (!l) {
      npdf_buffer_destroy(&b);
      return NULL;
    }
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
                         v->span_indices ? v->span_indices[j] : 0u);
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
static void escaped(npdf_buffer* b, const char *__null_terminated s, int html) {
  const char *__bidi_indexable sv =
      __null_terminated_to_indexable(s);
  size_t len = strlen(s);
  for (size_t i = 0; i < len; i++) {
    const char *__bidi_indexable p = sv + i;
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
  const char *__bidi_indexable sv = __null_terminated_to_indexable(s);
  size_t len = strlen(s);
  int quote = 0;
  for (size_t i = 0; i < len; i++)
    if (sv[i] == ',' || sv[i] == '"' || sv[i] == '\n' || sv[i] == '\r') quote = 1;
  if (!quote) {
    npdf_buffer_puts(b, s);
    return;
  }
  npdf_buffer_puts(b, "\"");
  for (size_t i = 0; i < len; i++) {
    const char *__bidi_indexable p = sv + i;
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
  /* Borrowed for the original two-argument iterator only. */
  npdf_document *_Unchecked doc;
  npdf_rag_options options;
  uint32_t next, count;
  margin *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(margin_cap) margins;
  size_t margin_count;
  size_t margin_cap;
  prior_table *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(prior_capacity) prior;
  size_t prior_count;
  size_t prior_capacity;
};
static margin *margin_at(npdf_rag_session *s, size_t i) {
  if (!s->margins || i >= s->margin_count) abort();
  margin *_Nullable m = s->margins[i];
  if (!m) abort();
  return m;
}
static prior_table *prior_at(npdf_rag_session *s, size_t i) {
  if (!s->prior || i >= s->prior_count) abort();
  prior_table *_Nullable p = s->prior[i];
  if (!p) abort();
  return p;
}
static char* _Nullable _Owned __null_terminated margin_key(const char *__null_terminated s) {
  npdf_buffer b = {0};
  int digit = 0;
  const unsigned char *__bidi_indexable pv =
      (const unsigned char *)__null_terminated_to_indexable(s);
  size_t len = strlen(s);
  for (size_t i = 0; i < len; i++) {
    if (isdigit(pv[i])) {
      if (!digit) npdf_buffer_puts(&b, "#");
      digit = 1;
    } else {
      digit = 0;
      npdf_buffer_append(&b, pv + i, 1);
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
static void free_prior(npdf_rag_session* s) {
  if (s->prior) {
    for (size_t i = 0; i < s->prior_capacity; i++) {
      prior_table *_Owned _Nullable p = _Take(s->prior[i]);
      if (!p) continue;
      free(_Take(p->header));
      free(p);
    }
    free(_Take(s->prior));
  }
  _Set(s->prior, s->prior_capacity, NULL, 0);
  s->prior_count = 0;
}
int npdf_rag_session_create(npdf_document* doc,
                            const npdf_rag_options* _Nullable options,
                            npdf_rag_session* _Owned _Nullable *out) {
  if (!out) return 0;
  npdf_rag_session *_Owned _Nullable previous = _Take(*out);
  if (previous) npdf_rag_session_destroy(previous);
  if (!doc) return 0;
  npdf_rag_session *_Owned _Nullable s = calloc(1, sizeof(*s));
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
  npdf_rag_options scan = s->options;
  scan.detect_tables = 0;
  for (uint32_t i = 0; i < s->count; i++) {
    npdf_page_layout *__single _Owned _Nullable p = NULL;
    if (!npdf_document_extract_page_layout(doc, i, &scan, &p)) {
      if (p) npdf_page_layout_destroy(p);
      npdf_rag_session_destroy(s);
      return 0;
    }
    if (!p) {
      npdf_rag_session_destroy(s);
      return 0;
    }
    for (size_t j = 0; j < p->block_count; j++) {
      npdf_layout_block* b = &npdf_rag_blocks(p)[j];
      if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
        continue;
      if (!b->text) continue;
      char* key = margin_key(b->text);
      if (!key) {
        npdf_page_layout_destroy(p);
        npdf_rag_session_destroy(s);
        return 0;
      }
      size_t k = 0;
      while (k < s->margin_count) {
        margin *m = margin_at(s, k);
        if (m->key && !strcmp(m->key, key)) break;
        k++;
      }
      if (k < s->margin_count) {
        margin *m = margin_at(s, k);
        if (m->last_page != i) {
          m->count++;
          m->last_page = i;
        }
        free(_Take(key));
      } else if (s->margin_count < 1024) {
        if (s->margin_count >= s->margin_cap) {
          size_t cap = s->margin_cap ? s->margin_cap * 2 : 16;
          if (cap > 1024) cap = 1024;
          margin *_Owned _Nullable *_Owned _Nullable grown = calloc(cap, sizeof(*grown));
          if (!grown) {
            free(_Take(key));
            npdf_page_layout_destroy(p);
            npdf_rag_session_destroy(s);
            return 0;
          }
          if (s->margins) {
            for (size_t g = 0; g < s->margin_count; ++g) grown[g] = _Take(s->margins[g]);
            free(_Take(s->margins));
          }
          _Set(s->margins, s->margin_cap, _Take(grown), cap);
        }
        if (!s->margins) abort();
        margin *_Owned _Nullable marg = calloc(1, sizeof(*marg));
        if (!marg) {
          free(_Take(key));
          npdf_page_layout_destroy(p);
          npdf_rag_session_destroy(s);
          return 0;
        }
        marg->key = _Take(key);
        marg->count = 1;
        marg->last_page = i;
        s->margins[s->margin_count++] = _Take(marg);
      } else
        free(_Take(key));
    }
    npdf_page_layout_destroy(p);
  }
  *out = _Take(s);
  return 1;
}
int npdf_rag_next_page_for_document(npdf_rag_session* s, npdf_document* doc,
                       npdf_page_layout* _Owned _Nullable *out) {
  npdf_buffer text = {0};
  if (!out || !s || !doc || s->doc != doc) return -1;
  npdf_page_layout *_Owned _Nullable stale = _Take(*out);
  if (stale) npdf_page_layout_destroy(stale);
  if (s->next >= s->count) return 0;
  npdf_page_layout *__single _Owned _Nullable page = NULL;
  if (!npdf_document_extract_page_layout(doc, s->next, &s->options, &page)) {
    if (page) npdf_page_layout_destroy(page);
    return -1;
  }
  if (!page) return -1;
  npdf_page_layout *p = page;
  for (size_t j = 0; j < p->block_count; j++) {
    npdf_layout_block* b = &npdf_rag_blocks(p)[j];
    if (b->kind == NPDF_BLOCK_TABLE) continue;
    if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
      continue;
    if (!b->text) continue;
    char* key = margin_key(b->text);
    if (!key) goto fail;
    for (size_t k = 0; k < s->margin_count; k++) {
      margin *m = margin_at(s, k);
      if (m->key && m->count >= 2 && !strcmp(m->key, key))
        b->kind = b->bounds.y0 < p->height / 2 ? NPDF_BLOCK_HEADER
                                               : NPDF_BLOCK_FOOTER;
    }
    free(_Take(key));
  }
  for (size_t j = 0; j < p->table_count; j++) {
    npdf_table* t = &npdf_rag_tables(p)[j];
    char *h = table_header(t);
    if (!h) goto fail;
    for (size_t k = 0; k < s->prior_count; k++) {
      prior_table* prev = prior_at(s, k);
      if (prev->page + 1 == p->page_index && prev->columns == t->columns &&
          fabs(prev->x0 - t->bounds.x0) < 3 &&
          fabs(prev->x1 - t->bounds.x1) < 3 && prev->header &&
          !strcmp(prev->header, h)) {
        t->continued = 1;
        t->previous_page = prev->page;
        t->previous_table = prev->index;
        break;
      }
    }
    free(_Take(h));
  }
  free_prior(s);
  free(_Take(s->prior));
  if (p->table_count) {
    prior_table *_Owned _Nullable *_Owned _Nullable list = calloc(p->table_count, sizeof(*list));
    if (!list) goto fail;
    _Set(s->prior, s->prior_capacity, _Take(list), p->table_count);
    if (!s->prior) goto fail;
    for (size_t i = 0; i < p->table_count; i++) {
      npdf_table* t = &npdf_rag_tables(p)[i];
      if (t->bounds.y1 < p->height * .75) continue;
      prior_table *_Owned _Nullable v = calloc(1, sizeof(*v));
      if (!v) goto fail;
      v->x0 = t->bounds.x0;
      v->x1 = t->bounds.x1;
      v->columns = t->columns;
      v->page = p->page_index;
      v->index = t->table_index;
      v->header = table_header(t);
      if (!v->header) {
        free(v);
        goto fail;
      }
      size_t idx = s->prior_count++;
      s->prior[idx] = _Take(v);
    }
  }
  free(_Take(p->text));
  for (size_t i = 0; i < p->block_count; i++) {
    npdf_layout_block* b = &npdf_rag_blocks(p)[i];
    if (b->kind == NPDF_BLOCK_HEADER || b->kind == NPDF_BLOCK_FOOTER ||
        b->kind == NPDF_BLOCK_TABLE)
      continue;
    if (!b->text) continue;
    if (text.size) npdf_buffer_puts(&text, "\n\n");
    npdf_buffer_puts(&text, b->text);
  }
  p->text = npdf_buffer_take(&text);
  if (!p->text) goto fail;
  s->next++;
  *out = _Take(page);
  return 1;
fail:
  npdf_buffer_destroy(&text);
  npdf_page_layout *_Owned _Nullable doomed = _Take(page);
  if (doomed) npdf_page_layout_destroy(doomed);
  return -1;
}
void npdf_rag_session_destroy(npdf_rag_session* _Owned s) {
  if (!s) return;
  size_t mc = s->margin_cap;
  margin *_Owned _Nullable *_Owned _Nullable margins = _Take(s->margins);
  if (margins) {
    for (size_t i = 0; i < mc; i++) {
      margin *_Owned _Nullable m = _Take(margins[i]);
      if (m) {
        free(_Take(m->key));
        free(m);
      }
    }
    free(margins);
  }
  size_t pc = s->prior_capacity;
  prior_table *_Owned _Nullable *_Owned _Nullable priors = _Take(s->prior);
  if (priors) {
    for (size_t i = 0; i < pc; i++) {
      prior_table *_Owned _Nullable p = _Take(priors[i]);
      if (p) {
        free(_Take(p->header));
        free(p);
      }
    }
    free(priors);
  }
  free(s);
}
static size_t characters_n(const unsigned char *__bidi_indexable s, size_t len) {
  size_t n = 0;
  for (size_t i = 0; i < len; i++)
    if ((s[i] & 0xc0) != 0x80) n++;
  return n;
}
static size_t characters(const char *__null_terminated _Noescape s) {
  const char *__bidi_indexable sv = __null_terminated_to_indexable(s);
  return characters_n((const unsigned char *)sv, strlen(s));
}
static size_t bytes_for(const char *__bidi_indexable s, size_t len, size_t count) {
  size_t i = 0;
  while (count && i < len) {
    if (!s[i]) break;
    i++;
    while (i < len && ((unsigned char)s[i] & 0xc0) == 0x80) i++;
    count--;
  }
  return i;
}
static char* _Nullable _Owned __null_terminated section_for(const npdf_metadata* m, uint32_t page) {
  npdf_buffer b = {0};
  size_t title_index[64];
  for (size_t i = 0; i < 64; i++) title_index[i] = SIZE_MAX;
  if (m)
    for (size_t i = 0; i < m->outline_count; i++) {
      const npdf_outline_item *_Nullable o = npdf_metadata_outline_at(m, i);
      if (!o) continue;
      if (o->dest_page == UINT32_MAX || o->dest_page > page || o->depth >= 64)
        continue;
      title_index[o->depth] = i;
      for (size_t j = o->depth + 1; j < 64; j++) title_index[j] = SIZE_MAX;
    }
  for (size_t i = 0; i < 64; i++) {
    if (title_index[i] == SIZE_MAX || !m) continue;
    const npdf_outline_item *_Nullable o = npdf_metadata_outline_at(m, title_index[i]);
    if (o && o->title) {
      if (b.size) npdf_buffer_puts(&b, " / ");
      npdf_buffer_puts(&b, o->title);
    }
  }
  return npdf_buffer_take(&b);
}
static void chunk_destroy(npdf_chunk *_Owned c) {
  free(_Take(c->id));
  free(_Take(c->document_id));
  free(_Take(c->text));
  free(_Take(c->section));
  free(c);
}

static void chunk_items_destroy(npdf_chunks *_Empties chunks) {
  size_t n = chunks->count;
  npdf_chunk *_Owned _Nullable *_Owned _Nullable items = _Take(chunks->items);
  _Set(chunks->items, chunks->count, NULL, 0);
  if (!items) return;
  for (size_t i = 0; i < n; i++) {
    npdf_chunk *_Owned _Nullable item = _Take(items[i]);
    if (item) chunk_destroy(item);
  }
  free(items);
}

static int add_chunk(npdf_chunk_vec* vec, const npdf_metadata* m,
                     uint32_t page, uint32_t block, npdf_rect bounds,
                     const char *__null_terminated _Noescape section,
                     const char *__counted_by(n) _Noescape text, size_t n,
                     uint32_t table, uint32_t first, uint32_t end,
                     const npdf_rag_options* o) {
  if (vec->count == vec->cap) {
    size_t newcap = vec->cap ? vec->cap * 2 : 16;
    npdf_chunk *_Owned _Nullable *_Owned _Nullable q = calloc(newcap, sizeof(*q));
    if (!q) return 0;
    if (vec->items) {
      for (size_t i = 0; i < vec->count; i++) q[i] = _Take(vec->items[i]);
      free(_Take(vec->items));
    }
    _Set(vec->items, vec->cap, _Take(q), newcap);
  }
  if (!vec->items) return 0;
  npdf_chunk *_Owned _Nullable c = calloc(1, sizeof(*c));
  if (!c) return 0;
  npdf_buffer tb = {0};
  if (n && !npdf_buffer_append(&tb, npdf_bytes_view(text, n), n)) {
    npdf_buffer_destroy(&tb);
    free(c);
    return 0;
  }
  char *_Owned _Nullable __null_terminated owned_text = npdf_buffer_take(&tb);
  if (!owned_text) {
    npdf_buffer_destroy(&tb);
    free(c);
    return 0;
  }
  c->text = _Take(owned_text);
  c->document_id = dup(m ? m->document_id : "");
  c->section = dup(section);
  c->page_index = page;
  c->block_index = block;
  c->bounds = bounds;
  c->table_index = table;
  c->is_table = table != UINT32_MAX;
  c->row_start = first;
  c->row_end = end;
  if (!c->text) c->oversized = 0;
  else c->oversized = characters(c->text) > o->chunk_characters;
  npdf_buffer id = {0};
  npdf_buffer_puts(&id, m ? m->document_id : "");
  npdf_buffer_puts(&id, ":v1:");
  put_size(&id, o->chunk_characters);
  npdf_buffer_puts(&id, ":");
  put_size(&id, o->overlap_characters);
  npdf_buffer_puts(&id, ":p");
  put_size(&id, (size_t)page);
  npdf_buffer_puts(&id, c->is_table ? ":t" : ":b");
  put_size(&id, (size_t)(c->is_table ? table : block));
  npdf_buffer_puts(&id, ":");
  put_size(&id, (size_t)first);
  npdf_buffer_puts(&id, ":");
  put_size(&id, vec->count);
  c->id = npdf_buffer_take(&id);
  if (!c->id || !c->document_id || !c->section) {
    chunk_destroy(c);
    return 0;
  }
  vec->items[vec->count++] = _Take(c);
  return 1;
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
int npdf_page_make_chunk_list(const npdf_page_layout* p, const npdf_metadata* m,
                          const npdf_rag_options* _Nullable options,
                          npdf_chunks *_Owned _Nullable *out) {
  if (!out) return 0;
  if (*out) {
    npdf_chunks *_Owned _Nullable old = _Take(*out);
    if (old) npdf_chunk_list_destroy(old);
  }
  if (!p) return 0;
  npdf_rag_options def;
  if (options) def = *options;
  else npdf_rag_options_init(&def);
  if (def.struct_size != sizeof(def) || !def.chunk_characters ||
      def.overlap_characters >= def.chunk_characters)
    return 0;
  npdf_chunk_vec vec = {0};
  char* _Nullable _Owned __null_terminated section = section_for(m, p->page_index);
  if (!section) return 0;
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* b = &npdf_rag_blocks(p)[i];
    if (b->kind == NPDF_BLOCK_HEADER || b->kind == NPDF_BLOCK_FOOTER ||
        b->kind == NPDF_BLOCK_TABLE)
      continue;
    if (!b->text) continue;
    if (b->kind == NPDF_BLOCK_HEADING) {
      free(_Take(section));
      section = dup(b->text);
      if (!section) goto fail;
    }
    size_t offset = 0, total = strlen(b->text);
    while (offset < total) {
      const char *__bidi_indexable s = __null_terminated_to_indexable(b->text) + offset;
      size_t n = bytes_for(s, total - offset, def.chunk_characters);
      if (n < total - offset) {
        size_t cut = n;
        while (cut > n / 2 && s[cut] != ' ' && s[cut] != '\n') cut--;
        if (cut > n / 2) n = cut;
      }
      if (!add_chunk(&vec, m, p->page_index, (uint32_t)i, b->bounds,
                     section, s, n, UINT32_MAX, (uint32_t)offset,
                     (uint32_t)(offset + n), &def))
        goto fail;
      if (offset + n == total) break;
      size_t units = 0;
      for (size_t j = 0; j < n; j++)
        if (((unsigned char)s[j] & 0xc0) != 0x80) units++;
      size_t advance = units > def.overlap_characters
                           ? units - def.overlap_characters
                           : units;
      size_t z = bytes_for(s, total - offset, advance);
      if (!z) goto fail;
      offset += z;
    }
  }
  for (size_t i = 0; i < p->table_count; i++) {
    const npdf_table* t = &npdf_rag_tables(p)[i];
    uint32_t block = UINT32_MAX;
    free(_Take(section));
    section = section_for(m, p->page_index);
    if (!section) goto fail;
    for (size_t j = 0; j < p->block_count; j++) {
      if (npdf_rag_blocks(p)[j].kind == NPDF_BLOCK_HEADING) {
        free(_Take(section));
        const char *_Nullable __null_terminated heading_text = npdf_rag_blocks(p)[j].text;
        if (!heading_text) { section = dup(""); if (!section) goto fail; }
        else { section = dup(heading_text); if (!section) goto fail; }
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
    char* _Nullable _Owned __null_terminated header = npdf_buffer_take(&head);
    if (!header) goto fail;
    uint32_t row = t->header_rows;
    while (row < t->rows) {
      uint32_t first = row;
      npdf_buffer b = {0};
      npdf_buffer_puts(&b, header);
      do {
        npdf_buffer next = {0};
        row_text(&next, t, row);
        char* _Nullable _Owned __null_terminated text = npdf_buffer_take(&next);
        if (!text) {
          npdf_buffer_destroy(&b);
          free(_Take(header));
          goto fail;
        }
        size_t current_chars = 0;
        if (b.data) current_chars = characters_n(npdf_bytes_view(b.data, b.size), b.size);
        if (row > first &&
            current_chars + characters(text) > def.chunk_characters) {
          free(_Take(text));
          break;
        }
        npdf_buffer_puts(&b, text);
        free(_Take(text));
        row++;
      } while (row < t->rows);
      char* _Nullable _Owned __null_terminated text = npdf_buffer_take(&b);
      if (!text) {
        free(_Take(header));
        goto fail;
      }
      const char *__bidi_indexable textv = __null_terminated_to_indexable(text);
      size_t text_len = strlen(text);
      int ok =
          add_chunk(&vec, m, p->page_index, block, t->bounds, section,
                    textv, text_len, (uint32_t)i, first, row, &def);
      free(_Take(text));
      if (!ok) {
        free(_Take(header));
        goto fail;
      }
    }
    free(_Take(header));
  }
  /* Stable ordering keeps row groups and overlapping text chunks together. */
  for (size_t i = 1; i < vec.count; i++) {
    if (!vec.items) goto fail;
    npdf_chunk *_Owned _Nullable value = _Take(vec.items[i]);
    if (!value) continue;
    uint32_t block_index = value->block_index;
    size_t j = i;
    while (j && vec.items) {
      npdf_chunk *_Nullable before = vec.items[j - 1];
      if (!before || before->block_index <= block_index) break;
      npdf_chunk *_Owned _Nullable prev = _Take(vec.items[j - 1]);
      if (!prev) break;
      vec.items[j] = _Take(prev);
      j--;
    }
    if (!vec.items) {
      chunk_destroy(value);
      goto fail;
    }
    vec.items[j] = _Take(value);
  }
  free(_Take(section));
  npdf_chunks *_Owned _Nullable res = calloc(1, sizeof(*res));
  if (!res) goto fail;
  _Set(res->items, res->count, _Take(vec.items), vec.count);
  *out = _Take(res);
  return 1;
fail:
  free(_Take(section));
  npdf_chunks failed = {0};
  _Set(failed.items, failed.count, _Take(vec.items), vec.count);
  chunk_items_destroy(&failed);
  return 0;
}
void npdf_chunk_list_destroy(npdf_chunks *_Owned chunks) {
  if (!chunks) return;
  chunk_items_destroy(chunks);
  free(chunks);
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

/* Limit the legacy borrowed pointer and flat-array ownership conventions
 * to these ABI adapters. The extraction pipeline uses explicit bounds. */
__unsafe int npdf_rag_next_page(npdf_rag_session *s, npdf_page_layout *_Owned _Nullable *out) {
  if (!s || !out) return -1;
  *out = NULL;
  return npdf_rag_next_page_for_document(s, s->doc, out);
}

__unsafe int npdf_page_make_chunks(const npdf_page_layout *page, const npdf_metadata *metadata,
                                   const npdf_rag_options *_Nullable options,
                                   npdf_chunk *_Owned _Nullable *out, size_t *count) {
  if (!out || !count) return 0;
  *out = NULL;
  *count = 0;
  npdf_chunks *__single _Owned _Nullable list = NULL;
  if (!npdf_page_make_chunk_list(page, metadata, options, &list) || !list) return 0;
  size_t n = list->count;
  npdf_chunk *flat = n ? calloc(n, sizeof(*flat)) : NULL;
  if (n && !flat) {
    npdf_chunk_list_destroy(list);
    return 0;
  }
  for (size_t i = 0; i < n; ++i) {
    npdf_chunk *item = list->items[i];
    flat[i] = *item;
    memset(item, 0, sizeof(*item));
  }
  npdf_chunk_list_destroy(list);
  *out = flat;
  *count = n;
  return 1;
}

__unsafe void npdf_chunks_destroy(npdf_chunk *_Owned __counted_by(count) chunks, size_t count) {
  if (!chunks) return;
  for (size_t i = 0; i < count; ++i) {
    free(chunks[i].id);
    free(chunks[i].document_id);
    free(chunks[i].text);
    free(chunks[i].section);
  }
  free(chunks);
}
