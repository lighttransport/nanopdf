/* SPDX-License-Identifier: Apache-2.0 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/npdf-text-util.h"
#include "npdf.h"
static int failures;
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      failures++;                                             \
    }                                                         \
  } while (0)
static void object(npdf_buffer* b, size_t* offset, int id, const char* body) {
  offset[id] = b->size;
  npdf_buffer_printf(b, "%d 0 obj\n%s\nendobj\n", id, body);
}
static void stream(npdf_buffer* b, size_t* offset, int id, const char* dict,
                   const char* body) {
  offset[id] = b->size;
  npdf_buffer_printf(
      b, "%d 0 obj\n<< %s /Length %zu >>\nstream\n%s\nendstream\nendobj\n", id,
      dict, strlen(body), body);
}
static char* fixture(size_t* size, int columns) {
  npdf_buffer b = {0};
  size_t off[11] = {0};
  npdf_buffer_puts(&b, "%PDF-1.7\n");
  object(&b, off, 1,
         "<< /Type /Catalog /Pages 2 0 R /Lang (en) /Metadata 8 0 R >>");
  object(&b, off, 2,
         "<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] "
         "/Resources << /Font << /F1 4 0 R >> >> >>");
  object(&b, off, 3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>");
  object(&b, off, 4,
         "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 0 "
         "/LastChar 3 /Widths [500 500 500 500] /ToUnicode 6 0 R "
         "/FontDescriptor 9 0 R >>");
  if (columns) {
    npdf_buffer content = {0};
    for (int row = 0; row < 5; row++)
      npdf_buffer_printf(
          &content,
          "BT /F1 10 Tf 20 %d Td <030303> Tj 170 0 Td <040404> Tj ET\n",
          250 - row * 12);
    npdf_buffer_puts(
        &content,
        "20 140 m 280 140 l 280 180 l 20 180 l h S 150 140 m 150 180 l S 20 "
        "160 m 280 160 l S\n"
        "BT /F1 10 Tf 30 165 Td <05> Tj 140 0 Td <05> Tj ET\n"
        "BT /F1 10 Tf 30 145 Td <05> Tj 140 0 Td <05> Tj ET\n"
        "BT /F1 10 Tf 20 100 Td <060606> Tj 170 0 Td <070707> Tj ET\n");
    stream(&b, off, 5, "", content.data);
    free(content.data);
    stream(
        &b, off, 6, "",
        "1 begincodespacerange <00> <FF> endcodespacerange 5 beginbfchar <03> "
        "<004C> <04> <0052> <05> <0054> <06> <0042> <07> <0044> endbfchar");
  } else {
    stream(
        &b, off, 5, "",
        "BT /F1 10 Tf 1 0 0 1 20 260 Tm <000102> Tj ET\n"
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
  size_t xref = b.size;
  npdf_buffer_puts(&b, "xref\n0 11\n0000000000 65535 f \n");
  for (int i = 1; i <= 10; i++)
    npdf_buffer_printf(&b, "%010zu 00000 n \n", off[i]);
  npdf_buffer_printf(&b,
                     "trailer\n<< /Size 11 /Root 1 0 R /Info 7 0 R "
                     ">>\nstartxref\n%zu\n%%%%EOF\n",
                     xref);
  *size = b.size;
  return npdf_buffer_take(&b);
}
static void test_column_table_order(void) {
  size_t size;
  char* bytes = fixture(&size, 1);
  npdf_document* doc = NULL;
  CHECK(npdf_document_open((uint8_t*)bytes, size, &doc));
  npdf_page_layout* page = NULL;
  if (doc) {
    CHECK(npdf_document_extract_page_layout(doc, 0, NULL, &page));
    if (page) {
      CHECK(page->block_count == 5);
      if (page->block_count == 5) {
        CHECK(page->blocks[0].text[0] == 'L');
        CHECK(page->blocks[1].text[0] == 'R');
        CHECK(page->blocks[2].kind == NPDF_BLOCK_TABLE);
        CHECK(page->blocks[3].text[0] == 'B');
        CHECK(page->blocks[4].text[0] == 'D');
      }
      char* md = npdf_page_layout_to_markdown(page);
      CHECK(md);
      if (md) {
        const char *l = strstr(md, "LLL"), *r = strstr(md, "RRR"),
                   *t = strstr(md, "| T | T |"), *b = strstr(md, "BBB"),
                   *d = strstr(md, "DDD");
        CHECK(l && r && t && b && d && l < r && r < t && t < b && b < d);
        free(md);
      }
      npdf_page_layout_destroy(page);
    }
    npdf_document_close(doc);
  }
  free(bytes);
}
int main(void) {
  test_column_table_order();
  size_t n;
  char* bytes = fixture(&n, 0);
  npdf_document* doc = NULL;
  CHECK(npdf_document_open((uint8_t*)bytes, n, &doc));
  if (!doc) {
    free(bytes);
    return 1;
  }
  npdf_metadata* m = NULL;
  CHECK(npdf_document_get_metadata(doc, &m));
  if (m) {
    CHECK(!strcmp(m->title, "Title & <test>"));
    CHECK(!strcmp(m->author, "Author"));
    CHECK(strlen(m->document_id) == 64);
    CHECK(m->page_count == 1);
  }
  npdf_page_layout* p = NULL;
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
    const char* table_text = strstr(p->text, "A\tA");
    const char* after_table = strstr(p->text, "(\xe2\x88\x91");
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
    char *json = npdf_page_layout_to_json(p),
         *md = npdf_page_layout_to_markdown(p);
    CHECK(json && strstr(json, "\"quad\""));
    CHECK(md && strstr(md, "A"));
    free(json);
    free(md);
    npdf_rag_options o;
    npdf_rag_options_init(&o);
    o.chunk_characters = 10;
    o.overlap_characters = 2;
    npdf_chunk* chunks = NULL;
    size_t count = 0;
    CHECK(npdf_page_make_chunks(p, m, &o, &chunks, &count));
    CHECK(count > 0);
    for (size_t i = 0; i < count; i++) {
      CHECK(chunks[i].id && chunks[i].document_id);
      CHECK(chunks[i].page_index == 0);
      CHECK(chunks[i].block_index < p->block_count);
      if (i) CHECK(chunks[i - 1].block_index <= chunks[i].block_index);
      if (chunks[i].is_table && chunks[i].block_index < p->block_count)
        CHECK(p->blocks[chunks[i].block_index].kind == NPDF_BLOCK_TABLE);
    }
    npdf_chunks_destroy(chunks, count);
    npdf_page_layout_destroy(p);
  }
  npdf_rag_session* session = NULL;
  CHECK(npdf_rag_session_create(doc, NULL, &session));
  if (session) {
    CHECK(npdf_rag_next_page(session, &p) == 1);
    npdf_page_layout_destroy(p);
    CHECK(npdf_rag_next_page(session, &p) == 0);
    npdf_rag_session_destroy(session);
  }
  npdf_metadata_destroy(m);
  npdf_document_close(doc);
  free(bytes);
  return failures ? 1 : 0;
}
