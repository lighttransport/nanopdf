/* SPDX-License-Identifier: Apache-2.0
 * npdf-xmp — document metadata as XMP
 */
#include "npdf-xmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-forms.h"
#include "npdf-xml.h"

#define NS_RDF "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define NS_DC "http://purl.org/dc/elements/1.1/"
#define NS_XMP "http://ns.adobe.com/xap/1.0/"
#define NS_MM "http://ns.adobe.com/xap/1.0/mm/"
#define NS_PDF "http://ns.adobe.com/pdf/1.3/"
#define NS_PDFA "http://www.aiim.org/pdfa/ns/id/"

int npdf_xmp_set(npdf_xmp *x, npdf_xmp_field field,
                 const char *__null_terminated _Nullable _Noescape value) {
  char *_Nullable _Owned __null_terminated copy = NULL;
  if (value) {
    npdf_buffer b = {0};
    npdf_buffer_puts(&b, value);
    copy = npdf_buffer_take(&b);
    if (!copy) return 0;
  }
  switch (field) {
    case NPDF_XMP_TITLE:
      free(_Take(x->title));
      x->title = copy;
      return 1;
    case NPDF_XMP_AUTHOR:
      free(_Take(x->author));
      x->author = copy;
      return 1;
    case NPDF_XMP_DESCRIPTION:
      free(_Take(x->description));
      x->description = copy;
      return 1;
    case NPDF_XMP_SUBJECTS:
      free(_Take(x->subjects));
      x->subjects = copy;
      return 1;
    case NPDF_XMP_KEYWORDS:
      free(_Take(x->keywords));
      x->keywords = copy;
      return 1;
    case NPDF_XMP_PRODUCER:
      free(_Take(x->producer));
      x->producer = copy;
      return 1;
    case NPDF_XMP_CREATOR_TOOL:
      free(_Take(x->creator_tool));
      x->creator_tool = copy;
      return 1;
    case NPDF_XMP_CREATE_DATE:
      free(_Take(x->create_date));
      x->create_date = copy;
      return 1;
    case NPDF_XMP_MODIFY_DATE:
      free(_Take(x->modify_date));
      x->modify_date = copy;
      return 1;
    case NPDF_XMP_METADATA_DATE:
      free(_Take(x->metadata_date));
      x->metadata_date = copy;
      return 1;
    case NPDF_XMP_DOCUMENT_ID:
      free(_Take(x->document_id));
      x->document_id = copy;
      return 1;
    case NPDF_XMP_INSTANCE_ID:
      free(_Take(x->instance_id));
      x->instance_id = copy;
      return 1;
  }
  free(copy);
  return 0;
}

void npdf_xmp_destroy(npdf_xmp *_Empties x) {
  free(_Take(x->title));
  free(_Take(x->author));
  free(_Take(x->description));
  free(_Take(x->subjects));
  free(_Take(x->keywords));
  free(_Take(x->producer));
  free(_Take(x->creator_tool));
  free(_Take(x->create_date));
  free(_Take(x->modify_date));
  free(_Take(x->metadata_date));
  free(_Take(x->document_id));
  free(_Take(x->instance_id));
  x->title = x->author = x->description = x->subjects = NULL;
  x->keywords = x->producer = x->creator_tool = x->create_date = NULL;
  x->modify_date = x->metadata_date = x->document_id = x->instance_id = NULL;
}

/* Append text without what XML cannot hold: invalid UTF-8 becomes U+FFFD and
 * control characters are left out. */
static void xmp_append(npdf_buffer *b, const char *__null_terminated _Noescape text, int escape) {
  size_t n = strlen(text), pos = 0;
  if (!n) return; /* no byte to look at */
  const uint8_t *__bidi_indexable p = npdf_bytes_view(__null_terminated_to_indexable(text), n);
  while (pos < n) {
    uint32_t c = npdf_utf8_next(p, n, &pos);
    if (escape && c == '&') {
      npdf_buffer_puts(b, "&amp;");
    } else if (escape && c == '<') {
      npdf_buffer_puts(b, "&lt;");
    } else if (escape && c == '>') {
      npdf_buffer_puts(b, "&gt;");
    } else if (c == '\t' || c == '\n' || (c >= 32 && c != 0xFFFE && c != 0xFFFF)) {
      char utf8[5] = {0};
      size_t len = npdf_utf8_encode(c, utf8);
      utf8[len < 4 ? len : 4] = 0;
      npdf_buffer_puts(b, utf8);
    }
  }
}

/* One property. `list` is "", or the kind of rdf container it needs. */
/* A property's text: its own, or that of its list items; of alternatives (one
 * per language), the default or else the first. NULL if it has none. */
static char *_Nullable _Owned __null_terminated xmp_text(const npdf_xml *xml, uint32_t node) {
  npdf_buffer b = {0};
  npdf_xml_node n = npdf_xml_at(xml, node);
  uint32_t list = n.attribute ? NPDF_XML_NONE : n.child;
  while (list != NPDF_XML_NONE && npdf_xml_at(xml, list).attribute)
    list = npdf_xml_at(xml, list).next;
  if (list == NPDF_XML_NONE) {
    xmp_append(&b, npdf_xml_text(xml, n.text), 0);
    return npdf_buffer_take(&b);
  }
  int alternatives = npdf_xml_is(xml, list, NS_RDF, "Alt");
  uint32_t chosen = NPDF_XML_NONE;
  for (uint32_t i = npdf_xml_at(xml, list).child; i != NPDF_XML_NONE;
       i = npdf_xml_at(xml, i).next) {
    if (!npdf_xml_is(xml, i, NS_RDF, "li")) continue;
    if (alternatives) {
      uint32_t lang = npdf_xml_find(xml, i, "http://www.w3.org/XML/1998/namespace", "lang");
      int is_default = lang != NPDF_XML_NONE &&
                       strcmp(npdf_xml_text(xml, npdf_xml_at(xml, lang).text), "x-default") == 0;
      if (chosen == NPDF_XML_NONE || is_default) chosen = i;
      if (is_default) break;
      continue;
    }
    if (b.size) npdf_buffer_puts(&b, "; ");
    xmp_append(&b, npdf_xml_text(xml, npdf_xml_at(xml, i).text), 0);
  }
  if (chosen != NPDF_XML_NONE)
    xmp_append(&b, npdf_xml_text(xml, npdf_xml_at(xml, chosen).text), 0);
  return npdf_buffer_take(&b);
}

/* The first property of that name in any rdf:Description. */
static uint32_t xmp_find(const npdf_xml *xml, uint32_t rdf,
                         const char *__null_terminated _Noescape ns,
                         const char *__null_terminated _Noescape name) {
  for (uint32_t d = npdf_xml_at(xml, rdf).child; d != NPDF_XML_NONE; d = npdf_xml_at(xml, d).next) {
    uint32_t found = npdf_xml_is(xml, d, NS_RDF, "Description")
                         ? npdf_xml_find(xml, d, ns, name)
                         : NPDF_XML_NONE;
    if (found != NPDF_XML_NONE) return found;
  }
  return NPDF_XML_NONE;
}

/* The text of a property, NULL if it is not there. */
static char *_Nullable _Owned __null_terminated xmp_read(
    const npdf_xml *xml, uint32_t rdf, const char *__null_terminated _Noescape ns,
    const char *__null_terminated _Noescape name) {
  uint32_t node = xmp_find(xml, rdf, ns, name);
  if (node == NPDF_XML_NONE) return NULL;
  return xmp_text(xml, node);
}

int npdf_xmp_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_xmp *out) {
  npdf_xmp_destroy(out);
  npdf_xml xml = {0};
  int ok = npdf_xml_parse(data, size, &xml);
  uint32_t rdf = 0;
  if (ok && !npdf_xml_is(&xml, 0, NS_RDF, "RDF")) rdf = npdf_xml_find(&xml, 0, NS_RDF, "RDF");
  ok = ok && rdf != NPDF_XML_NONE;
  if (ok) {
    out->title = xmp_read(&xml, rdf, NS_DC, "title");
    out->author = xmp_read(&xml, rdf, NS_DC, "creator");
    out->description = xmp_read(&xml, rdf, NS_DC, "description");
    out->subjects = xmp_read(&xml, rdf, NS_DC, "subject");
    out->keywords = xmp_read(&xml, rdf, NS_PDF, "Keywords");
    out->producer = xmp_read(&xml, rdf, NS_PDF, "Producer");
    out->creator_tool = xmp_read(&xml, rdf, NS_XMP, "CreatorTool");
    out->create_date = xmp_read(&xml, rdf, NS_XMP, "CreateDate");
    out->modify_date = xmp_read(&xml, rdf, NS_XMP, "ModifyDate");
    out->metadata_date = xmp_read(&xml, rdf, NS_XMP, "MetadataDate");
    out->document_id = xmp_read(&xml, rdf, NS_MM, "DocumentID");
    out->instance_id = xmp_read(&xml, rdf, NS_MM, "InstanceID");
    uint32_t part = xmp_find(&xml, rdf, NS_PDFA, "part");
    if (part != NPDF_XML_NONE) {
      const char *__null_terminated s = npdf_xml_text(&xml, npdf_xml_at(&xml, part).text);
      out->pdfa_part = *s >= '1' && *s <= '9' && strlen(s) == 1 ? *s - '0' : 0;
    }
    uint32_t level = xmp_find(&xml, rdf, NS_PDFA, "conformance");
    if (level != NPDF_XML_NONE)
      snprintf(out->pdfa_conformance, sizeof(out->pdfa_conformance), "%s",
               npdf_xml_text(&xml, npdf_xml_at(&xml, level).text));
  }
  npdf_xml_destroy(&xml);
  return ok;
}

int npdf_document_get_xmp(npdf_document *doc, npdf_xmp *out) {
  npdf_resolved_object root;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &root);
  const npdf_value *m = root.success && root.value.kind == NPDF_VALUE_DICT
                            ? npdf_value_dict_get_const(&root.value, "Metadata")
                            : NULL;
  int ok = 0;
  if (m && m->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object stream;
    npdf_document_load_object(doc, m->ref.object_number, m->ref.generation, &stream);
    npdf_decoded_stream text = {0};
    if (stream.success && stream.value.kind == NPDF_VALUE_STREAM &&
        npdf_document_decode_stream(doc, &stream.value, m->ref.object_number,
                                    m->ref.generation, &text) &&
        text.data)
      ok = text.data && text.size &&
           npdf_xmp_parse(npdf_bytes_view(text.data, text.size), text.size, out);
    npdf_decoded_stream_destroy(&text);
    npdf_resolved_object_destroy(&stream);
  }
  npdf_resolved_object_destroy(&root);
  return ok;
}

/* ---- writing ---- */

/* Text for element content; characters XML does not allow are left out. */
static void xmp_write(npdf_buffer *b, const char *__null_terminated _Noescape name,
                      const char *__null_terminated _Noescape list,
                      const char *__null_terminated _Nullable _Noescape value) {
  if (!value || !value[0]) return;
  char tag[96];
  snprintf(tag, sizeof(tag), "<%s>", name);
  npdf_buffer_puts(b, "   ");
  npdf_buffer_puts(b, tag);
  if (list[0]) {
    npdf_buffer_puts(b, "<rdf:");
    npdf_buffer_puts(b, list);
    npdf_buffer_puts(b, strcmp(list, "Alt") == 0 ? "><rdf:li xml:lang=\"x-default\">"
                                                 : "><rdf:li>");
  }
  xmp_append(b, value, 1);
  if (list[0]) {
    snprintf(tag, sizeof(tag), "</rdf:li></rdf:%s>", list);
    npdf_buffer_puts(b, tag);
  }
  snprintf(tag, sizeof(tag), "</%s>\n", name);
  npdf_buffer_puts(b, tag);
}

char *_Nullable _Owned __null_terminated npdf_xmp_build(const npdf_xmp *x) {
  npdf_buffer b = {0};
  npdf_buffer_puts(&b,
                   "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                   "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
                   " <rdf:RDF xmlns:rdf=\"" NS_RDF "\">\n"
                   "  <rdf:Description rdf:about=\"\"\n"
                   "    xmlns:dc=\"" NS_DC "\"\n"
                   "    xmlns:xmp=\"" NS_XMP "\"\n"
                   "    xmlns:xmpMM=\"" NS_MM "\"\n"
                   "    xmlns:pdf=\"" NS_PDF "\"\n"
                   "    xmlns:pdfaid=\"" NS_PDFA "\">\n");
  xmp_write(&b, "dc:title", "Alt", x->title);
  xmp_write(&b, "dc:creator", "Seq", x->author);
  xmp_write(&b, "dc:description", "Alt", x->description);
  xmp_write(&b, "dc:subject", "Bag", x->subjects);
  xmp_write(&b, "pdf:Keywords", "", x->keywords);
  xmp_write(&b, "pdf:Producer", "", x->producer);
  xmp_write(&b, "xmp:CreatorTool", "", x->creator_tool);
  xmp_write(&b, "xmp:CreateDate", "", x->create_date);
  xmp_write(&b, "xmp:ModifyDate", "", x->modify_date);
  xmp_write(&b, "xmp:MetadataDate", "", x->metadata_date);
  xmp_write(&b, "xmpMM:DocumentID", "", x->document_id);
  xmp_write(&b, "xmpMM:InstanceID", "", x->instance_id);
  if (x->pdfa_part > 0 && x->pdfa_part < 10) {
    char digit[2] = {(char)('0' + x->pdfa_part), 0};
    xmp_write(&b, "pdfaid:part", "", digit);
    char level[2] = {x->pdfa_conformance[0], 0};
    xmp_write(&b, "pdfaid:conformance", "", level);
  }
  npdf_buffer_puts(&b, "  </rdf:Description>\n </rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>");
  return npdf_buffer_take(&b);
}

/* 2026-12-23T10:20:30+09:00 to D:20261223102030+09'00'; 0 if it is no date. */
static int xmp_pdf_date(const char *__null_terminated _Noescape xmp, char *__counted_by(32) out) {
  char digits[16] = {0};
  size_t n = strlen(xmp), k = 0, i = 0;
  const char *__bidi_indexable s = __null_terminated_to_indexable(xmp);
  for (; i < n && i < 19; ++i) {
    if (s[i] >= '0' && s[i] <= '9') {
      if (k < 14) digits[k++] = s[i];
    } else if (!((s[i] == '-' && i < 10) || s[i] == 'T' || s[i] == ':')) {
      break;
    }
  }
  if (k < 4) return 0;
  while (i < n && (s[i] == '.' || (s[i] >= '0' && s[i] <= '9'))) ++i; /* fractions */
  if (i < n && s[i] == 'Z') {
    snprintf(out, 32, "D:%sZ", digits);
  } else if (i + 6 == n && (s[i] == '+' || s[i] == '-') && s[i + 3] == ':') {
    snprintf(out, 32, "D:%s%c%c%c'%c%c'", digits, s[i], s[i + 1], s[i + 2], s[i + 4], s[i + 5]);
  } else {
    snprintf(out, 32, "D:%s", digits);
  }
  return 1;
}

static int xmp_set_info(npdf_value *info, const char *__null_terminated _Noescape key,
                        const char *__null_terminated _Nullable _Noescape value, int is_date) {
  char date[32] = {0};
  int present = value && value[0] && (!is_date || xmp_pdf_date(value, date));
  if (!present) {
    if (!npdf_value_dict_get_const(info, key)) return 1;
    npdf_value none;
    npdf_value_init(&none);
    npdf_value_set_null(&none);
    int ok = npdf_value_dict_set(info, key, &none);
    npdf_value_destroy(&none);
    return ok;
  }
  if (is_date) return npdf_dict_set_text(info, key, date);
  return npdf_dict_set_text(info, key, value);
}

/* Add the XMP stream, or put it in the place of the present one. */
static uint32_t xmp_add_stream(npdf_writer *w, uint32_t old, const npdf_xmp *xmp) {
  char *_Nullable _Owned __null_terminated text = npdf_xmp_build(xmp);
  if (!text) return 0;
  npdf_buffer b = {0};
  char head[80];
  snprintf(head, sizeof(head), "<</Type /Metadata /Subtype /XML /Length %zu>>\nstream\n",
           strlen(text));
  npdf_buffer_puts(&b, head);
  npdf_buffer_puts(&b, text);
  npdf_buffer_puts(&b, "\nendstream");
  free(text);
  size_t n = b.size;
  char *_Nullable _Owned __null_terminated body = npdf_buffer_take(&b);
  if (!body) return 0;
  const uint8_t *__bidi_indexable bytes = npdf_bytes_view(__null_terminated_to_indexable(body), n);
  uint32_t num = old;
  if (old) {
    if (!npdf_writer_replace_object(w, old, 0, bytes, n)) num = 0;
  } else {
    num = npdf_writer_add_object(w, bytes, n);
  }
  free(body);
  return num;
}

static int xmp_update(npdf_writer *w, npdf_document *doc, const npdf_xmp *x) {
  uint32_t root_num = npdf_document_root_object(doc);
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  int ok = root.success && root.value.kind == NPDF_VALUE_DICT;
  if (ok) {
    const npdf_value *m = npdf_value_dict_get_const(&root.value, "Metadata");
    uint32_t old = m && m->kind == NPDF_VALUE_REFERENCE && m->ref.generation == 0
                       ? m->ref.object_number
                       : 0;
    uint32_t num = xmp_add_stream(w, old, x);
    ok = num != 0;
    if (ok && !old) {
      npdf_value ref;
      npdf_value_init(&ref);
      npdf_value_set_reference(&ref, num, 0);
      ok = npdf_value_dict_set(&root.value, "Metadata", &ref) &&
           npdf_writer_replace_value(w, root_num, &root.value);
      npdf_value_destroy(&ref);
    }
  }
  npdf_resolved_object_destroy(&root);
  /* An information dictionary that is not there needs no update. */
  uint32_t info_num = npdf_document_info_object(doc);
  if (ok && info_num) {
    npdf_resolved_object info;
    npdf_document_load_object(doc, info_num, 0, &info);
    if (info.success && info.value.kind == NPDF_VALUE_DICT)
      ok = xmp_set_info(&info.value, "Title", x->title, 0) &&
           xmp_set_info(&info.value, "Author", x->author, 0) &&
           xmp_set_info(&info.value, "Subject", x->description, 0) &&
           xmp_set_info(&info.value, "Keywords", x->keywords, 0) &&
           xmp_set_info(&info.value, "Creator", x->creator_tool, 0) &&
           xmp_set_info(&info.value, "Producer", x->producer, 0) &&
           xmp_set_info(&info.value, "CreationDate", x->create_date, 1) &&
           xmp_set_info(&info.value, "ModDate", x->modify_date, 1) &&
           npdf_writer_replace_value(w, info_num, &info.value);
    npdf_resolved_object_destroy(&info);
  }
  return ok;
}

int npdf_writer_set_metadata(npdf_writer *w, const npdf_xmp *xmp) {
  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t size = 0;
  if (!w || !xmp || !npdf_writer_current_bytes(w, &bytes, &size) || !bytes) {
    free(bytes);
    return 0;
  }
  npdf_document_out opened = {0};
  int ok = 0;
  if (bytes) ok = npdf_writer_open_revision(w, npdf_bytes_view(bytes, size), size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    ok = ok && xmp_update(w, doc, xmp);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  return ok;
}
