/* SPDX-License-Identifier: Apache-2.0 */
#include "../npdf-rag.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-util.h"

static char* dup(const char* s) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b, s);
  return npdf_buffer_take(&b);
}
void npdf_rag_free(void* p) { free(p); }
static void rect_json(npdf_buffer* b, npdf_rect r) {
  npdf_buffer_printf(b, "[%.6g,%.6g,%.6g,%.6g]", r.x0, r.y0, r.x1, r.y1);
}
static const char* kind_name(npdf_block_kind k) {
  static const char* names[] = {"paragraph", "heading", "list", "caption",
                                "header",    "footer",  "table"};
  return (unsigned)k < 7 ? names[k] : "paragraph";
}
static char* info_string(const npdf_value* info, const char* key) {
  const npdf_value* v = npdf_value_dict_get_const(info, key);
  return v && v->kind == NPDF_VALUE_STRING
             ? npdf_pdf_string(v->as.str.data, v->as.str.size)
             : dup("");
}
/* XML text decoding only: no DTD/entity expansion or external resources. */
static char* xml_text(const char* s, size_t n) {
  npdf_buffer b = {0};
  int tag = 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '<') {
      tag = 1;
      continue;
    }
    if (s[i] == '>') {
      tag = 0;
      continue;
    }
    if (tag) continue;
    if (s[i] == '&') {
      size_t j = i + 1;
      while (j < n && j - i < 16 && s[j] != ';') j++;
      if (j < n && s[j] == ';') {
        uint32_t cp = 0;
        if (j - i == 3 && !memcmp(s + i, "&lt;", 4))
          cp = '<';
        else if (j - i == 3 && !memcmp(s + i, "&gt;", 4))
          cp = '>';
        else if (j - i == 4 && !memcmp(s + i, "&amp", 4))
          cp = '&';
        else if (j - i == 5 && !memcmp(s + i, "&quot", 5))
          cp = '"';
        else if (j - i == 5 && !memcmp(s + i, "&apos", 5))
          cp = '\'';
        else if (s[i + 1] == '#') {
          char number[16];
          size_t z = j - i - 2;
          memcpy(number, s + i + 2, z);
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
    if (isspace((unsigned char)s[i])) {
      if (b.size && b.data[b.size - 1] != ' ') npdf_buffer_puts(&b, " ");
    } else
      npdf_buffer_append(&b, s + i, 1);
  }
  if (b.size && b.data[b.size - 1] == ' ') b.data[--b.size] = 0;
  return npdf_buffer_take(&b);
}
static char* xml_value(const char* xml, const char* local) {
  if (!xml) return NULL;
  size_t length = strlen(local);
  const char* p = xml;
  while ((p = strchr(p, '<'))) {
    p++;
    if (*p == '/' || *p == '!' || *p == '?') continue;
    const char* end = p;
    while (*end && !isspace((unsigned char)*end) && *end != '>' && *end != '/')
      end++;
    const char* name = p;
    for (const char* q = p; q < end; q++)
      if (*q == ':') name = q + 1;
    if ((size_t)(end - name) == length && !memcmp(name, local, length)) {
      const char* content = strchr(end, '>');
      if (!content) return NULL;
      size_t tag_len = (size_t)(end - p);
      npdf_buffer close = {0};
      npdf_buffer_puts(&close, "</");
      npdf_buffer_append(&close, p, tag_len);
      npdf_buffer_puts(&close, ">");
      char* closing = npdf_buffer_take(&close);
      if (!closing) return NULL;
      const char* last = strstr(content + 1, closing);
      free(closing);
      if (last) return xml_text(content + 1, (size_t)(last - content - 1));
    }
    p = end;
  }
  /* XMP compact attributes, including arbitrary namespace prefixes. */
  p = xml;
  while ((p = strstr(p, local))) {
    if (p > xml && (p[-1] == ':' || isspace((unsigned char)p[-1]))) {
      const char* q = p + length;
      while (isspace((unsigned char)*q)) q++;
      if (*q == '=') {
        q++;
        while (isspace((unsigned char)*q)) q++;
        char quote = *q++;
        if (quote == '\'' || quote == '"') {
          const char* e = strchr(q, quote);
          if (e) return xml_text(q, (size_t)(e - q));
        }
      }
    }
    p += length;
  }
  return NULL;
}
int npdf_document_get_metadata(npdf_document* doc, npdf_metadata** out) {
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
  const char* keys[] = {"Title",   "Author",   "Subject",      "Keywords",
                        "Creator", "Producer", "CreationDate", "ModDate"};
  char** fields[] = {&m->title,         &m->author,           &m->subject,
                     &m->keywords,      &m->creator,          &m->producer,
                     &m->creation_date, &m->modification_date};
  for (size_t i = 0; i < 8; i++) *fields[i] = info_string(&info, keys[i]);
  npdf_buffer raw = {0};
  npdf_buffer_puts(&raw, "{");
  if (info.kind == NPDF_VALUE_DICT)
    for (size_t i = 0; i < info.as.dict.count; i++) {
      const npdf_dict_entry* e = &info.as.dict.entries[i];
      if (i) npdf_buffer_puts(&raw, ",");
      npdf_buffer_json(&raw, e->key);
      npdf_buffer_puts(&raw, ":");
      if (e->value.kind == NPDF_VALUE_STRING) {
        char* s = npdf_pdf_string(e->value.as.str.data, e->value.as.str.size);
        if (!s) raw.failed = 1;
        npdf_buffer_json(&raw, s);
        free(s);
      } else
        npdf_buffer_puts(&raw, "null");
    }
  npdf_buffer_puts(&raw, "}");
  m->info_json = npdf_buffer_take(&raw);
  npdf_resolved_object ro =
      npdf_document_load_object(doc, npdf_document_root_object(doc), 0);
  if (ro.success) npdf_value_move(&root, &ro.value);
  npdf_resolved_object_destroy(&ro);
  m->language = info_string(&root, "Lang");
  m->xmp = dup("");
  if (npdf_resolve_copy(doc, npdf_value_dict_get_const(&root, "Metadata"),
                        &meta) &&
      meta.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d = npdf_document_decode_stream(
        doc, &meta, meta.object_number, meta.generation);
    if (d.success && d.size <= 16u * 1024u * 1024u) {
      free(m->xmp);
      m->xmp = npdf_utf8_clean(d.data, d.size);
    }
    npdf_decoded_stream_destroy(&d);
  }
  const char* tags[] = {"title",       "creator",  "description", "Keywords",
                        "CreatorTool", "Producer", "CreateDate",  "ModifyDate"};
  for (size_t i = 0; i < 8; i++) {
    char* s = xml_value(m->xmp, tags[i]);
    if (s && s[0]) {
      free(*fields[i]);
      *fields[i] = s;
    } else
      free(s);
  }
  if (!m->language || !m->language[0]) {
    char* s = xml_value(m->xmp, "language");
    if (s) {
      free(m->language);
      m->language = s;
    }
  }
  m->page_count = npdf_document_page_count(doc);
  npdf_document_fingerprint(doc, m->document_id);
  m->outline_count = npdf_document_outline_count(doc);
  m->outline =
      calloc(m->outline_count ? m->outline_count : 1, sizeof(*m->outline));
  int ok = m->info_json && m->xmp && m->language && m->outline;
  for (size_t i = 0; i < 8; i++)
    if (!*fields[i]) ok = 0;
  if (ok)
    for (size_t i = 0; i < m->outline_count; i++) {
      if (!npdf_document_get_outline(doc, (uint32_t)i, &m->outline[i])) {
        ok = 0;
        break;
      }
      char* title =
          npdf_pdf_string(m->outline[i].title, m->outline[i].title_len);
      if (!title) {
        ok = 0;
        break;
      }
      free(m->outline[i].title);
      m->outline[i].title = (uint8_t*)title;
      m->outline[i].title_len = strlen(title);
    }
  m->page_label_count = npdf_document_page_label_count(doc);
  m->page_labels = calloc(m->page_label_count ? m->page_label_count : 1,
                          sizeof(*m->page_labels));
  if (!m->page_labels) ok = 0;
  if (ok)
    for (size_t i = 0; i < m->page_label_count; i++)
      if (!npdf_document_get_page_label(doc, (uint32_t)i, &m->page_labels[i])) {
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
void npdf_metadata_destroy(npdf_metadata* m) {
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
      npdf_outline_item_destroy(&m->outline[i]);
  free(m->outline);
  if (m->page_labels)
    for (size_t i = 0; i < m->page_label_count; i++)
      npdf_page_label_destroy(&m->page_labels[i]);
  free(m->page_labels);
  free(m);
}
char* npdf_metadata_to_json(const npdf_metadata* m) {
  if (!m) return NULL;
  npdf_buffer b = {0};
  npdf_buffer_printf(
      &b, "{\"schema_version\":1,\"type\":\"metadata\",\"page_count\":%u",
      m->page_count);
  const char* keys[] = {
      "document_id",       "title",    "author",   "subject",
      "keywords",          "creator",  "producer", "creation_date",
      "modification_date", "language", "xmp"};
  const char* values[] = {
      m->document_id,       m->title,    m->author,   m->subject,
      m->keywords,          m->creator,  m->producer, m->creation_date,
      m->modification_date, m->language, m->xmp};
  for (size_t i = 0; i < 11; i++) {
    npdf_buffer_printf(&b, ",\"%s\":", keys[i]);
    npdf_buffer_json(&b, values[i]);
  }
  npdf_buffer_puts(&b, ",\"info\":");
  npdf_buffer_puts(&b, m->info_json);
  npdf_buffer_puts(&b, ",\"outline\":[");
  for (size_t i = 0; i < m->outline_count; i++) {
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_printf(&b,
                       "{\"depth\":%u,\"page_index\":", m->outline[i].depth);
    if (m->outline[i].dest_page == UINT32_MAX)
      npdf_buffer_puts(&b, "null");
    else
      npdf_buffer_printf(&b, "%u", m->outline[i].dest_page);
    npdf_buffer_puts(&b, ",\"title\":");
    npdf_buffer_json(&b, (char*)m->outline[i].title);
    npdf_buffer_puts(&b, "}");
  }
  npdf_buffer_puts(&b, "],\"page_labels\":[");
  for (size_t i = 0; i < m->page_label_count; i++) {
    npdf_page_label* l = &m->page_labels[i];
    npdf_buffer_printf(
        &b, "%s{\"page_index\":%u,\"style\":%d,\"start_value\":%u,\"prefix\":",
        i ? "," : "", l->page_index, (int)l->style, l->start_value);
    npdf_buffer_json(&b, l->prefix);
    npdf_buffer_puts(&b, "}");
  }
  npdf_buffer_puts(&b, "]}");
  return npdf_buffer_take(&b);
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
      b, ",\"continued\":%s,\"previous\":", t->continued ? "true" : "false");
  if (t->continued)
    npdf_buffer_printf(b, "{\"page_index\":%u,\"table_index\":%u}",
                       t->previous_page, t->previous_table);
  else
    npdf_buffer_puts(b, "null");
  npdf_buffer_puts(b, ",\"cells\":[");
  int first = 1;
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &t->cells[i];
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
char* npdf_page_layout_to_json(const npdf_page_layout* p) {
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
    const npdf_layout_span* s = &p->spans[i];
    if (i) npdf_buffer_puts(&b, ",");
    npdf_buffer_puts(&b, "{\"text\":");
    npdf_buffer_json(&b, s->text);
    npdf_buffer_puts(&b, ",\"bounds\":");
    rect_json(&b, s->bounds);
    npdf_buffer_printf(&b,
                       ",\"font_size\":%.6g,\"font_id\":%u,\"source_index\":%u,"
                       "\"vertical\":%s,\"unmapped\":%s,\"quad\":[",
                       s->font_size, s->font_id, s->source_index,
                       s->vertical ? "true" : "false",
                       s->unmapped ? "true" : "false");
    for (int j = 0; j < 8; j++)
      npdf_buffer_printf(&b, "%s%.6g", j ? "," : "", s->quad[j]);
    npdf_buffer_puts(&b, "]}");
  }
  npdf_buffer_puts(&b, "],\"blocks\":[");
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* v = &p->blocks[i];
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
      npdf_buffer_printf(&b, "%s%u", j ? "," : "", v->span_indices[j]);
    npdf_buffer_puts(&b, "]}");
  }
  npdf_buffer_puts(&b, "],\"tables\":[");
  for (size_t i = 0; i < p->table_count; i++) {
    if (i) npdf_buffer_puts(&b, ",");
    table_json(&b, &p->tables[i]);
  }
  npdf_buffer_puts(&b, "]}");
  return npdf_buffer_take(&b);
}
static void escaped(npdf_buffer* b, const char* s, int html) {
  for (const char* p = s; *p; p++) {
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
    if (t->cells[i].row_span > 1 || t->cells[i].column_span > 1) merged = 1;
  if (t->caption && t->caption[0]) {
    npdf_buffer_puts(b, t->caption);
    npdf_buffer_puts(b, "\n\n");
  }
  if (merged) npdf_buffer_puts(b, "<table>\n");
  for (uint32_t r = 0; r < t->rows; r++) {
    npdf_buffer_puts(b, merged ? "<tr>" : "|");
    for (size_t i = 0; i < t->cell_count; i++) {
      const npdf_table_cell* c = &t->cells[i];
      if (c->row != r || !c->row_span || !c->column_span) continue;
      if (merged)
        npdf_buffer_printf(b, "<td rowspan=\"%u\" colspan=\"%u\">", c->row_span,
                           c->column_span);
      else
        npdf_buffer_puts(b, " ");
      escaped(b, c->text, merged);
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
char* npdf_page_layout_to_markdown(const npdf_page_layout* p) {
  if (!p) return NULL;
  npdf_buffer b = {0};
  for (size_t i = 0; i < p->block_count; i++) {
    const npdf_layout_block* v = &p->blocks[i];
    if (v->kind == NPDF_BLOCK_TABLE) {
      if (v->table_index < p->table_count) {
        npdf_table table = p->tables[v->table_index];
        table.caption = NULL;
        table_markdown(&b, &table);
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
  char* key;
  uint32_t count, last_page;
} margin;
typedef struct {
  double x0, x1;
  uint32_t columns, page, index;
  char* header;
} prior_table;
struct npdf_rag_session {
  npdf_document* doc;
  npdf_rag_options options;
  uint32_t next, count;
  margin* margins;
  size_t margin_count;
  prior_table* prior;
  size_t prior_count;
};
static char* margin_key(const char* s) {
  npdf_buffer b = {0};
  int digit = 0;
  for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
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
static char* table_header(const npdf_table* t) {
  npdf_buffer b = {0};
  for (size_t i = 0; i < t->cell_count; i++) {
    const npdf_table_cell* c = &t->cells[i];
    if (c->row >= t->header_rows) break;
    npdf_buffer_puts(&b, c->text);
    npdf_buffer_puts(&b, "|");
  }
  return npdf_buffer_take(&b);
}
static void free_prior(npdf_rag_session* s) {
  for (size_t i = 0; i < s->prior_count; i++) free(s->prior[i].header);
  free(s->prior);
  s->prior = NULL;
  s->prior_count = 0;
}
int npdf_rag_session_create(npdf_document* doc, const npdf_rag_options* options,
                            npdf_rag_session** out) {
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
  npdf_rag_options scan = s->options;
  scan.detect_tables = 0;
  for (uint32_t i = 0; i < s->count; i++) {
    npdf_page_layout* p = NULL;
    if (!npdf_document_extract_page_layout(doc, i, &scan, &p)) {
      npdf_rag_session_destroy(s);
      return 0;
    }
    for (size_t j = 0; j < p->block_count; j++) {
      npdf_layout_block* b = &p->blocks[j];
      if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
        continue;
      char* key = margin_key(b->text);
      if (!key) {
        npdf_page_layout_destroy(p);
        npdf_rag_session_destroy(s);
        return 0;
      }
      size_t k = 0;
      while (k < s->margin_count && strcmp(s->margins[k].key, key)) k++;
      if (k < s->margin_count) {
        if (s->margins[k].last_page != i) {
          s->margins[k].count++;
          s->margins[k].last_page = i;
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
        s->margins[s->margin_count++] = (margin){key, 1, i};
      } else
        free(key);
    }
    npdf_page_layout_destroy(p);
  }
  *out = s;
  return 1;
}
int npdf_rag_next_page(npdf_rag_session* s, npdf_page_layout** out) {
  if (!out || !s) return -1;
  *out = NULL;
  if (s->next >= s->count) return 0;
  if (!npdf_document_extract_page_layout(s->doc, s->next, &s->options, out))
    return -1;
  npdf_page_layout* p = *out;
  for (size_t j = 0; j < p->block_count; j++) {
    npdf_layout_block* b = &p->blocks[j];
    if (b->kind == NPDF_BLOCK_TABLE) continue;
    if (b->bounds.y1 > p->height * .08 && b->bounds.y0 < p->height * .92)
      continue;
    char* key = margin_key(b->text);
    if (!key) goto fail;
    for (size_t k = 0; k < s->margin_count; k++)
      if (s->margins[k].count >= 2 && !strcmp(s->margins[k].key, key))
        b->kind = b->bounds.y0 < p->height / 2 ? NPDF_BLOCK_HEADER
                                               : NPDF_BLOCK_FOOTER;
    free(key);
  }
  for (size_t j = 0; j < p->table_count; j++) {
    npdf_table* t = &p->tables[j];
    char* h = table_header(t);
    if (!h) goto fail;
    for (size_t k = 0; k < s->prior_count; k++) {
      prior_table* prev = &s->prior[k];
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
      npdf_table* t = &p->tables[i];
      if (t->bounds.y1 < p->height * .75) continue;
      prior_table* v = &s->prior[s->prior_count++];
      *v = (prior_table){t->bounds.x0,  t->bounds.x1,   t->columns,
                         p->page_index, t->table_index, NULL};
      v->header = table_header(t);
      if (!v->header) goto fail;
    }
  }
  free(p->text);
  npdf_buffer text = {0};
  for (size_t i = 0; i < p->block_count; i++) {
    npdf_layout_block* b = &p->blocks[i];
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
void npdf_rag_session_destroy(npdf_rag_session* s) {
  if (!s) return;
  for (size_t i = 0; i < s->margin_count; i++) free(s->margins[i].key);
  free(s->margins);
  free_prior(s);
  free(s);
}
static size_t characters(const char* s) {
  size_t n = 0;
  for (const unsigned char* p = (const unsigned char*)s; *p; p++)
    if ((*p & 0xc0) != 0x80) n++;
  return n;
}
static size_t bytes_for(const char* s, size_t count) {
  size_t i = 0;
  while (s[i] && count) {
    i++;
    while (((unsigned char)s[i] & 0xc0) == 0x80) i++;
    count--;
  }
  return i;
}
static char* section_for(const npdf_metadata* m, uint32_t page) {
  npdf_buffer b = {0};
  const char* titles[64] = {0};
  if (m)
    for (size_t i = 0; i < m->outline_count; i++) {
      const npdf_outline_item* o = &m->outline[i];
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
static int add_chunk(npdf_chunk** out, size_t* count, const npdf_metadata* m,
                     uint32_t page, uint32_t block, npdf_rect bounds,
                     const char* section, const char* text, size_t n,
                     uint32_t table, uint32_t first, uint32_t end,
                     const npdf_rag_options* o) {
  void* q = realloc(*out, (*count + 1) * sizeof(**out));
  if (!q) return 0;
  *out = q;
  npdf_chunk* c = &(*out)[(*count)++];
  memset(c, 0, sizeof(*c));
  c->text = malloc(n + 1);
  if (!c->text) return 0;
  memcpy(c->text, text, n);
  c->text[n] = 0;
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
    const npdf_table_cell* c = &t->cells[i];
    if (c->row != row || !c->row_span || !c->column_span) continue;
    if (c->column) npdf_buffer_puts(b, " | ");
    npdf_buffer_puts(b, c->text);
  }
  npdf_buffer_puts(b, "\n");
}
int npdf_page_make_chunks(const npdf_page_layout* p, const npdf_metadata* m,
                          const npdf_rag_options* options, npdf_chunk** out,
                          size_t* count) {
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
    const npdf_layout_block* b = &p->blocks[i];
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
      const char* s = b->text + offset;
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
    const npdf_table* t = &p->tables[i];
    uint32_t block = UINT32_MAX;
    free(section);
    section = section_for(m, p->page_index);
    if (!section) goto fail;
    for (size_t j = 0; j < p->block_count; j++) {
      if (p->blocks[j].kind == NPDF_BLOCK_HEADING) {
        free(section);
        section = dup(p->blocks[j].text);
        if (!section) goto fail;
      }
      if (p->blocks[j].kind == NPDF_BLOCK_TABLE &&
          p->blocks[j].table_index == i) {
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
    npdf_chunk value = (*out)[i];
    size_t j = i;
    while (j && (*out)[j - 1].block_index > value.block_index) {
      (*out)[j] = (*out)[j - 1];
      j--;
    }
    (*out)[j] = value;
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
void npdf_chunks_destroy(npdf_chunk* c, size_t n) {
  if (c) {
    for (size_t i = 0; i < n; i++) {
      free(c[i].id);
      free(c[i].document_id);
      free(c[i].text);
      free(c[i].section);
    }
    free(c);
  }
}
char* npdf_chunk_to_json(const npdf_chunk* c) {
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
      c->is_table ? "true" : "false", c->row_start, c->row_end,
      c->oversized ? "true" : "false");
  rect_json(&b, c->bounds);
  npdf_buffer_puts(&b, "}");
  return npdf_buffer_take(&b);
}
