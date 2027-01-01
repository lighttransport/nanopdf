/* SPDX-License-Identifier: Apache-2.0 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/npdf-text-util.h"
#include "npdf.h"
static _Atomic int failures;
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      failures++;                                             \
    }                                                         \
  } while (0)
static void object(npdf_buffer* b, size_t* __counted_by(12) offset, int id,
                   const char* _Noescape __null_terminated body) {
  offset[id] = b->size;
  npdf_buffer_printf(b, "%d 0 obj\n", id);
  npdf_buffer_puts(b, body);
  npdf_buffer_puts(b, "\nendobj\n");
}
static void stream(npdf_buffer* b, size_t* __counted_by(12) offset, int id,
                   const char* _Noescape __null_terminated dict,
                   const char* _Noescape __null_terminated body) {
  offset[id] = b->size;
  npdf_buffer_printf(b, "%d 0 obj\n<< ", id);
  npdf_buffer_puts(b, dict);
  npdf_buffer_printf(b, " /Length %zu >>\nstream\n", strlen(body));
  npdf_buffer_puts(b, body);
  npdf_buffer_puts(b, "\nendstream\nendobj\n");
}
static char* _Nullable _Owned __null_terminated fixture(size_t* size, int mode) {
  npdf_buffer b = {0};
  size_t off[12] = {0};
  npdf_buffer_puts(&b, "%PDF-1.7\n");
  object(&b, off, 1,
         "<< /Type /Catalog /Pages 2 0 R /Lang (en) /Metadata 8 0 R "
         "/Outlines << /First 11 0 R /Last 11 0 R >> "
         "/PageLabels << /Nums [0 << /S /D /P (A-) >>] >> >>");
  object(&b, off, 2,
         "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] "
         "/Resources << /Font << /F1 4 0 R >> >> >>");
  object(&b, off, 3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>");
  object(&b, off, 4,
         "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 0 "
         "/LastChar 3 /Widths [500 500 500 500] /ToUnicode 6 0 R "
         "/FontDescriptor 9 0 R >>");
  if (mode == 3) {
    stream(&b, off, 5, "",
           "BT /F1 10 Tf 20 260 Td <0304> Tj 0 -12 Td <0506> Tj ET\n"
           "BT /F1 10 Tf 20 200 Td <0708> Tj 0 -12 Td <090A> Tj ET\n");
    stream(&b, off, 6, "",
           "1 begincodespacerange <00> <FF> endcodespacerange 8 beginbfchar "
           "<03> <65E5> <04> <672C> <05> <8A9E> <06> <3002> "
           "<07> <0041> <08> <0042> <09> <0043> <0A> <0044> endbfchar");
  } else if (mode) {
    npdf_buffer content = {0};
    for (int row = 0; row < 5; row++)
      npdf_buffer_printf(
          &content,
          "BT /F1 10 Tf 20 %d Td <030303> Tj %d 0 Td <040404> Tj ET\n",
          250 - row * 12, mode == 2 ? 105 : 170);
    npdf_buffer_puts(
        &content,
        "20 140 m 280 140 l 280 180 l 20 180 l h S 150 140 m 150 180 l S 20 "
        "160 m 280 160 l S\n"
        "BT /F1 10 Tf 30 165 Td <05> Tj 140 0 Td <05> Tj ET\n"
        "BT /F1 10 Tf 30 145 Td <05> Tj 140 0 Td <05> Tj ET\n"
        "BT /F1 10 Tf 20 100 Td <060606> Tj 170 0 Td <070707> Tj ET\n");
    char *cbody = npdf_buffer_take(&content);
    if (cbody) {
      stream(&b, off, 5, "", cbody);
      free(_Take(cbody));
    }
    stream(
        &b, off, 6, "",
        "1 begincodespacerange <00> <FF> endcodespacerange 5 beginbfchar <03> "
        "<004C> <04> <0052> <05> <0054> <06> <0042> <07> <0044> endbfchar");
  } else {
    stream(
        &b, off, 5, "",
        "BT /F1 10 Tf 1 0 0 1 20 285 Tm <000102> Tj ET\n"
        "/Span << /ActualText <FEFF00410063007400750061006C> >> BDC BT /F1 10 "
        "Tf 20 240 Td <00> Tj ET EMC\n"
        "q 2 0 0 2 10 20 cm BT /F1 10 Tf 1 0 0 1 10 90 Tm <03> Tj ET Q\n"
        "20 80 m 220 80 l 220 140 l 20 140 l h S 120 80 m 120 140 l S 20 110 "
        "m 220 110 l S\n"
        "BT /F1 10 Tf 30 120 Td <03> Tj 100 0 Td <03> Tj ET\n"
        "BT /F1 10 Tf 30 90 Td <03> Tj 100 0 Td <03> Tj ET\n"
        "BT /F1 10 Tf 20 20 Td <0405060708> Tj ET\n");
    stream(
        &b, off, 6, "",
        "1 begincodespacerange <00> <FF> endcodespacerange 4 beginbfchar <00> "
        "<00660069> <01> <D83DDE00> <02> <D800> <03> <0041> endbfchar");
  }
  object(&b, off, 7,
         "<< /Title (Fallback) /Author <FEFF0041007500740068006F0072> >>");
  stream(&b, off, 8, "/Type /Metadata /Subtype /XML",
         "<x:xmpmeta><dc:title><rdf:Alt><rdf:li>Title &amp; "
         "&lt;test&gt;</rdf:li></rdf:Alt></dc:title></x:xmpmeta>");
  object(&b, off, 9, "<< /Type /FontDescriptor /FontFile 10 0 R >>");
  stream(&b, off, 10, "",
         "%!PS-AdobeFont-1.0\n/Encoding 256 array\n"
         "dup 0 /parenrightbig put dup 2 /B put dup 4 /parenleftBig put "
         "dup 5 /summationtext.1 put dup 6 /u1F642 put dup 7 /uniXYZW put "
         "dup 8 /UnknownGlyph put readonly def "
         "dup 4 /parenrightbig put currentfile eexec");
  object(&b, off, 11, "<< /Title <FEFF004165E5672C> /Dest [3 0 R /Fit] >>");
  size_t xref = b.size;
  npdf_buffer_puts(&b, "xref\n0 12\n0000000000 65535 f \n");
  for (int i = 1; i <= 11; i++)
    npdf_buffer_printf(&b, "%010zu 00000 n \n", off[i]);
  npdf_buffer_printf(&b,
                     "trailer\n<< /Size 12 /Root 1 0 R /Info 7 0 R "
                     ">>\nstartxref\n%zu\n%%%%EOF\n",
                     xref);
  *size = b.size;
  return npdf_buffer_take(&b);
}
static void test_column_table_order(int mode) {
  __unsafe {
  size_t size = 0;
  char* _Owned _Nullable bytes = fixture(&size, mode);
  if (!bytes) { CHECK(0); return; }
  npdf_document_out _doc_out = {0};
  npdf_document* __single _Owned _Nullable doc = NULL;
  CHECK(npdf_document_open((const uint8_t *)__null_terminated_to_indexable(bytes), size,
                           &_doc_out));
  doc = _Take(_doc_out.doc);
  npdf_page_layout* __single _Owned _Nullable page = NULL;
  if (doc) {
    CHECK(npdf_document_extract_page_layout(doc, 0, NULL, &page));
    if (page) {
      if (mode == 3) {
        CHECK(page->text && !strcmp(page->text, "日本語。\n\nAB CD"));
      } else {
        CHECK(page->block_count == 5);
        if (page->block_count == 5) {
          CHECK(page->blocks[0].text[0] == 'L');
          CHECK(page->blocks[1].text[0] == 'R');
          CHECK(page->blocks[2].kind == NPDF_BLOCK_TABLE);
          CHECK(page->blocks[2].span_count == 4);
          CHECK(page->blocks[0].span_count == 15);
          CHECK(page->blocks[1].span_count == 15);
          CHECK(page->blocks[3].text[0] == 'B');
          CHECK(page->blocks[4].text[0] == 'D');
        }
        char* _Owned _Nullable md = npdf_page_layout_to_markdown(page);
        CHECK(md);
        if (md) {
          const char *l = __null_terminated_to_indexable(strstr(md, "LLL")),
                     *r = __null_terminated_to_indexable(strstr(md, "RRR")),
                     *t = __null_terminated_to_indexable(strstr(md, "| T | T |")),
                     *b = __null_terminated_to_indexable(strstr(md, "BBB")),
                     *d = __null_terminated_to_indexable(strstr(md, "DDD"));
          CHECK(l && r && t && b && d && l < r && r < t && t < b && b < d);
          free(_Take(md));
        }
        CHECK(page->table_count == 1);
        if (page->table_count == 1) {
          const npdf_table* t = &page->tables[0];
          char* _Owned _Nullable csv = npdf_table_to_csv(t);
          CHECK(csv && !strcmp(csv, "T,T\r\nT,T\r\n"));
          if (csv) free(_Take(csv));
          char* _Owned _Nullable html = npdf_table_to_html(t);
          CHECK(html && !strncmp(html, "<table>\n", 7) &&
                strstr(html, ">T</t") && strstr(html, "</tr>\n</table>\n"));
          if (html) free(_Take(html));
          char* _Owned _Nullable json = npdf_table_to_json(t);
          CHECK(json && strstr(json, "\"rows\":2,\"columns\":2") &&
                strstr(json, "\"cells\":["));
          if (json) free(_Take(json));
          char* _Owned _Nullable tmd = npdf_table_to_markdown(t);
          CHECK(tmd && strstr(tmd, "| T | T |\n| --- | --- |\n"));
          if (tmd) free(_Take(tmd));
          char* _Owned _Nullable none = npdf_table_to_csv(NULL);
          CHECK(!none);
          if (none) free(_Take(none));
        }
      }
      npdf_page_layout_destroy(page);
    }
    npdf_document_close(doc);
  }
  free(_Take(bytes));

  }
}

/* CSV quoting (RFC 4180) and HTML escaping through a real ruled table:
 * cells hold `x,"y"`, `<b>`, `p` and `q`. */
static char* _Nullable _Owned __null_terminated escape_fixture(size_t* size) {
  npdf_buffer b = {0};
  size_t off[12] = {0};
  npdf_buffer_puts(&b, "%PDF-1.7\n");
  object(&b, off, 1, "<< /Type /Catalog /Pages 2 0 R >>");
  object(&b, off, 2,
         "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] "
         "/Resources << /Font << /F1 4 0 R >> >> >>");
  object(&b, off, 3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>");
  object(&b, off, 4,
         "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
         "/Encoding /WinAnsiEncoding >>");
  stream(&b, off, 5, "",
         "20 140 m 280 140 l 280 180 l 20 180 l h S 150 140 m 150 180 l S 20 "
         "160 m 280 160 l S\n"
         "BT /F1 10 Tf 30 165 Td (x,\"y\") Tj 140 0 Td (<b>) Tj ET\n"
         "BT /F1 10 Tf 30 145 Td (p) Tj 140 0 Td (q) Tj ET\n");
  size_t xref = b.size;
  npdf_buffer_puts(&b, "xref\n0 6\n0000000000 65535 f \n");
  for (int i = 1; i <= 5; i++)
    npdf_buffer_printf(&b, "%010zu 00000 n \n", off[i]);
  npdf_buffer_printf(&b,
                     "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n",
                     xref);
  *size = b.size;
  return npdf_buffer_take(&b);
}
static void test_table_export_escaping(void) {
  __unsafe {
  size_t size = 0;
  char* _Owned _Nullable bytes = escape_fixture(&size);
  if (!bytes) { CHECK(0); return; }
  npdf_document_out _doc_out = {0};
  CHECK(npdf_document_open((const uint8_t *)__null_terminated_to_indexable(bytes), size,
                           &_doc_out));
  npdf_document* __single _Owned _Nullable doc = _Take(_doc_out.doc);
  npdf_page_layout* __single _Owned _Nullable page = NULL;
  if (doc) {
    CHECK(npdf_document_extract_page_layout(doc, 0, NULL, &page));
    if (page) {
      CHECK(page->table_count == 1);
      if (page->table_count == 1) {
        char* _Owned _Nullable csv = npdf_table_to_csv(&page->tables[0]);
        CHECK(csv && !strcmp(csv, "\"x,\"\"y\"\"\",<b>\r\np,q\r\n"));
        if (csv) free(_Take(csv));
        char* _Owned _Nullable html = npdf_table_to_html(&page->tables[0]);
        CHECK(html && strstr(html, ">x,\"y\"</t") && strstr(html, ">&lt;b&gt;</t"));
        CHECK(html && strstr(html, "<tr><th>x,\"y\"</th><th>&lt;b&gt;</th></tr>"));
        if (html) free(_Take(html));
      }
      npdf_page_layout_destroy(page);
    }
    npdf_document_close(doc);
  }
  free(_Take(bytes));
  }
}
/* Layout extraction on pages that build no text lines: a zero-size page
 * bails out early (the cleanup must not touch the never-initialized line
 * array), and a normal page with no text succeeds with no lines. */
static void layout_case(const char* _Noescape __null_terminated media_box,
                        const char* _Noescape __null_terminated content,
                        int expect_ok) {
  npdf_buffer b = {0};
  size_t off[12] = {0};
  npdf_buffer_puts(&b, "%PDF-1.7\n");
  object(&b, off, 1, "<< /Type /Catalog /Pages 2 0 R >>");
  object(&b, off, 2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
  npdf_buffer page = {0};
  npdf_buffer_puts(&page, "<< /Type /Page /Parent 2 0 R /MediaBox ");
  npdf_buffer_puts(&page, media_box);
  npdf_buffer_puts(&page,
                   " /Contents 4 0 R /Resources << /Font << /F1 << /Type /Font "
                   "/Subtype /Type1 /BaseFont /Helvetica >> >> >> >>");
  char* _Owned _Nullable page_src = npdf_buffer_take(&page);
  if (!page_src) {
    CHECK(0);
    char* _Owned _Nullable rest = npdf_buffer_take(&b);
    if (rest) free(_Take(rest));
    return;
  }
  object(&b, off, 3, page_src);
  free(_Take(page_src));
  stream(&b, off, 4, "", content);
  size_t xref = b.size;
  npdf_buffer_puts(&b, "xref\n0 5\n0000000000 65535 f \n");
  for (int i = 1; i <= 4; i++) npdf_buffer_printf(&b, "%010zu 00000 n \n", off[i]);
  npdf_buffer_printf(&b, "trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n", xref);
  size_t size = b.size;
  char* _Owned _Nullable bytes = npdf_buffer_take(&b);
  if (!bytes) { CHECK(0); return; }
  npdf_document_out _doc_out = {0};
  CHECK(npdf_document_open((const uint8_t *)__null_terminated_to_indexable(bytes), size,
                           &_doc_out));
  npdf_document* __single _Owned _Nullable doc = _Take(_doc_out.doc);
  if (doc) {
    npdf_page_layout* __single _Owned _Nullable layout = NULL;
    int ok = npdf_document_extract_page_layout(doc, 0, NULL, &layout);
    CHECK(!ok == !expect_ok);
    CHECK(!layout == !expect_ok);
    if (layout) npdf_page_layout_destroy(layout);
    npdf_document_close(doc);
  }
  free(_Take(bytes));
}
static void test_layout_no_lines(void) {
  layout_case("[0 0 0 0]", "BT /F1 12 Tf 10 10 Td (zero) Tj ET", 0);
  layout_case("[0 0 200 200]", "", 1);
  layout_case("[0 0 200 200]", "0 0 m 100 100 l S", 1);
}
int main(void) {
  __unsafe {
  test_column_table_order(1);
  test_column_table_order(2);
  test_column_table_order(3);
  test_table_export_escaping();
  test_layout_no_lines();
  size_t n = 0;
  char* _Owned _Nullable bytes = fixture(&n, 0);
  npdf_document_out _doc_out = {0};
  npdf_document* __single _Owned _Nullable doc = NULL;
  CHECK(npdf_document_open((const uint8_t *)__null_terminated_to_indexable(bytes), n,
                           &_doc_out));
  doc = _Take(_doc_out.doc);
  if (!doc) {
    free(_Take(bytes));
    return 1;
  }
  npdf_metadata* __single _Owned _Nullable m = NULL;
  CHECK(npdf_document_get_metadata(doc, &m));
  if (!m) {
    CHECK(0 && "metadata missing");
    npdf_document_close(doc);
    free(_Take(bytes));
    return 1;
  }
  if (m) {
    CHECK(!strcmp(m->title, "Title & <test>"));
    CHECK(!strcmp(m->author, "Author"));
    CHECK(strlen(m->document_id) == 64);
    CHECK(m->page_count == 1);
    const npdf_outline_item *_Nullable item = npdf_metadata_outline_at(m, 0);
    CHECK(item && item->title && !strcmp(item->title, "A日本"));
    CHECK(!npdf_metadata_outline_at(m, m->outline_count));
    const npdf_page_label *_Nullable label = npdf_metadata_page_label_at(m, 0);
    CHECK(label && label->prefix && !strcmp(label->prefix, "A-"));
    CHECK(!npdf_metadata_page_label_at(m, SIZE_MAX));
    char *_Owned _Nullable json = npdf_metadata_to_json(m);
    CHECK(json && strstr(json, "A日本"));
    free(_Take(json));
  }
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  CHECK(npdf_document_extract_page_layout(doc, 0, NULL, &p));
  if (p) {
    CHECK(strstr(p->raw_text, "fi\xf0\x9f\x98\x80\xef\xbf\xbd"));
    CHECK(strstr(p->raw_text, "Actual"));
    CHECK(p->width == 300 && p->height == 300);
    CHECK(p->span_count == 14);
    CHECK(strstr(p->raw_text,
                 "(\xe2\x88\x91\xf0\x9f\x99\x82\xef\xbf\xbd\xef\xbf\xbd"));
    CHECK(p->unmapped_characters == 2);
    if (p->span_count > 4) {
      CHECK(fabs(p->spans[4].bounds.x0 - 30) < .001);
      CHECK(fabs(p->spans[4].font_size - 20) < .001);
    }
    const char* table_text =
        __null_terminated_to_indexable(strstr(p->text, "A\tA"));
    const char* after_table =
        __null_terminated_to_indexable(strstr(p->text, "(\xe2\x88\x91"));
    CHECK(table_text && after_table && table_text < after_table);
    size_t table_blocks = 0;
    for (size_t i = 0; i < p->block_count; i++)
      if (p->blocks[i].kind == NPDF_BLOCK_TABLE) {
        table_blocks++;
        CHECK(p->blocks[i].table_index == 0);
        CHECK(p->blocks[i].span_count == 4);
      }
    CHECK(table_blocks == 1);
    CHECK(p->table_count == 1);
    if (p->table_count) {
      CHECK(p->tables[0].rows == 2 && p->tables[0].columns == 2);
      CHECK(!strcmp(p->tables[0].cells[0].text, "A"));
    }
    char *_Owned _Nullable json = npdf_page_layout_to_json(p);
    char *_Owned _Nullable md = npdf_page_layout_to_markdown(p);
    CHECK(json && strstr(json, "\"quad\""));
    CHECK(md && strstr(md, "A"));
    free(_Take(json));
    free(_Take(md));
    npdf_rag_options o;
    npdf_rag_options_init(&o);
    o.chunk_characters = 10;
    o.overlap_characters = 2;
    npdf_chunks *__single _Owned _Nullable chunks = NULL;
    CHECK(npdf_page_make_chunk_list(p, m, &o, &chunks));
    CHECK(chunks && chunks->count > 0);
    if (chunks) {
      size_t count = chunks->count;
      for (size_t i = 0; i < count; i++) {
        const npdf_chunk *_Nullable ch = chunks->items ? chunks->items[i] : NULL;
        CHECK(ch && ch->id && ch->document_id);
        if (!ch) continue;
        CHECK(ch->page_index == 0);
        /* A later heading replaces the bookmark for subsequent chunks. */
        if (i == 0) CHECK(ch->section && !strcmp(ch->section, "A日本"));
        CHECK(ch->block_index < p->block_count);
        if (i && chunks->items) {
          const npdf_chunk *_Nullable prev = chunks->items[i - 1];
          if (prev) CHECK(prev->block_index <= ch->block_index);
        }
        if (ch->is_table && ch->block_index < p->block_count)
          CHECK(p->blocks[ch->block_index].kind == NPDF_BLOCK_TABLE);
      }
      npdf_chunk_list_destroy(chunks);
    }
    npdf_page_layout_destroy(_Take(p));
  }
  npdf_rag_session* __single _Owned _Nullable session = NULL;
  CHECK(npdf_rag_session_create(doc, NULL, &session));
  if (session) {
    CHECK(npdf_rag_next_page_for_document(session, doc, &p) == 1);
    if (p) npdf_page_layout_destroy(p);
    npdf_page_layout* __single _Owned _Nullable p2 = NULL;
    CHECK(npdf_rag_next_page_for_document(session, doc, &p2) == 0);
    if (p2) npdf_page_layout_destroy(p2);
    npdf_rag_session_destroy(session);
  }
  npdf_metadata_destroy(m);
  npdf_document_close(doc);
  free(_Take(bytes));
  return failures ? 1 : 0;

  }
}
