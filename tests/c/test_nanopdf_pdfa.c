/* SPDX-License-Identifier: Apache-2.0
 * XMP metadata, and writing and checking PDF/A. With a directory as argument,
 * the files written are saved there for other tools to look at.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-pdfa.h"
#include "npdf-writer.h"
#include "npdf-xml.h"
#include "npdf-xmp.h"

static _Atomic int failures = 0;
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x);         \
      ++failures;                                             \
    }                                                         \
  } while (0)

#define PACKET(body)                                                           \
  "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?><x:xmpmeta "              \
  "xmlns:x='adobe:ns:meta/'><r:RDF "                                           \
  "xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>" body               \
  "</r:RDF></x:xmpmeta><?xpacket end='w'?>"

static int is(const char *_Nullable __null_terminated a, const char *__null_terminated b) {
  return a && strcmp(a, b) == 0;
}

static int parse(const char *__null_terminated text, npdf_xmp *out) {
  size_t n = strlen(text);
  return npdf_xmp_parse(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, out);
}

static void check_xmp(void) {
  npdf_xmp x = {0};
  /* properties as elements and as attributes, other prefixes, entities */
  CHECK(parse(PACKET(
                  "<r:Description r:about='' xmlns:d='http://purl.org/dc/elements/1.1/' "
                  "xmlns:p='http://ns.adobe.com/pdf/1.3/' p:Producer='A &amp; B' "
                  "xmlns:i='http://www.aiim.org/pdfa/ns/id/' i:part='2'>"
                  "<d:title><r:Alt><r:li xml:lang='de'>Titel</r:li>"
                  "<r:li xml:lang='x-default'>&#x6F22;&lt;<![CDATA[<b>]]></r:li></r:Alt></d:title>"
                  "<d:creator><r:Seq><r:li>One</r:li><r:li>Two</r:li></r:Seq></d:creator>"
                  "</r:Description><r:Description r:about='' "
                  "xmlns:i='http://www.aiim.org/pdfa/ns/id/'><!-- x --><i:conformance>U"
                  "</i:conformance></r:Description>"),
              &x));
  CHECK(is(x.title, "\xE6\xBC\xA2<<b>"));
  CHECK(is(x.author, "One; Two"));
  CHECK(is(x.producer, "A & B"));
  CHECK(x.pdfa_part == 2 && x.pdfa_conformance[0] == 'U');
  CHECK(x.keywords == NULL);

  /* what is written reads back */
  CHECK(npdf_xmp_set(&x, NPDF_XMP_TITLE, "a <b> & \"c\" \xE6\xBC\xA2"));
  CHECK(npdf_xmp_set(&x, NPDF_XMP_CREATE_DATE, "2026-12-23T10:20:30+09:00"));
  char *_Nullable _Owned __null_terminated text = npdf_xmp_build(&x);
  npdf_xmp_destroy(&x);
  npdf_xmp y = {0};
  if (text) CHECK(parse(text, &y));
  free(text);
  CHECK(is(y.title, "a <b> & \"c\" \xE6\xBC\xA2"));
  CHECK(is(y.create_date, "2026-12-23T10:20:30+09:00"));
  CHECK(y.pdfa_part == 2 && y.pdfa_conformance[0] == 'U');
  npdf_xmp_destroy(&y);

  npdf_xmp z = {0};
  CHECK(!parse(" ", &z));
  CHECK(!parse("<a><b></a></b>", &z));
  CHECK(!parse("<a>&undefined;</a>", &z));
  CHECK(!parse("<!DOCTYPE a [<!ENTITY b 'c'>]><a>&b;</a>", &z));
  CHECK(!parse("<a/>", &z)); /* well-formed, but no RDF */
  npdf_xmp_destroy(&z);
}

/* The same XML in UTF-16 and UTF-32, both byte orders, with a mark or not. */
static void check_encodings(void) {
  static const char text[] = "<?xml version='1.0'?><a>hi</a>";
  size_t n = sizeof(text) - 1;
  for (int variant = 0; variant < 8; ++variant) {
    size_t unit = variant & 1 ? 4 : 2, at = 0;
    int little = variant & 2, marked = variant & 4;
    uint8_t bytes[4 * sizeof(text)] = {0};
    if (marked) {
      bytes[little ? 0 : unit - 1] = little ? 0xFF : 0xFF;
      bytes[little ? 1 : unit - 2] = 0xFE;
      at = unit;
    }
    for (size_t i = 0; i < n; ++i, at += unit)
      bytes[at + (little ? 0 : unit - 1)] = (uint8_t)text[i];
    npdf_xml xml = {0};
    CHECK(npdf_xml_parse(bytes, at, &xml));
    if (xml.count) CHECK(is(npdf_xml_text(&xml, npdf_xml_at(&xml, 0).text), "hi"));
    npdf_xml_destroy(&xml);
  }
}

/* ---- PDF/A ---- */

typedef struct {
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
} blob;

__unsafe static int read_file(const char *__null_terminated path, blob *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  uint8_t *data = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
  int ok = data && fread(data, 1, (size_t)n, f) == (size_t)n;
  fclose(f);
  if (!ok) {
    free(data);
    return 0;
  }
  out->data = data;
  out->size = (size_t)n;
  return 1;
}

static void save(const char *_Nullable __null_terminated dir, const char *__null_terminated name,
                 const uint8_t *__counted_by(size) data, size_t size) {
  if (!dir) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.pdf", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(data, 1, size, f);
  fclose(f);
}

static int has_rule(const npdf_pdfa_report *r, npdf_pdfa_rule rule) {
  int found = 0;
  for (size_t i = 0; r->issues && i < r->issue_count; ++i) found |= r->issues[i].rule == rule;
  return found;
}

/* A one-page file with text and what `extra` adds, checked. `part` 0 writes an
 * ordinary PDF. */
__unsafe static void write_page(const char *_Nullable __null_terminated dir,
                                const char *__null_terminated name, const blob *font, int part,
                                char level, const char *__null_terminated extra,
                                npdf_pdfa_report *report) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) return;
  npdf_writer_set_title(w, "Test \xE6\xBC\xA2 & <b>");
  npdf_writer_set_author(w, "Someone");
  if (part) CHECK(npdf_writer_set_pdfa(w, part, level));
  int number = npdf_writer_add_unicode_font(w, "Tinos", font->data, font->size);
  char *operand = npdf_writer_font_text(w, number, "Archived text", NULL);
  char content[512];
  snprintf(content, sizeof(content),
           "0.2 0.4 0.8 rg 20 20 60 40 re f BT /F1 24 Tf 20 100 Td %s Tj ET %s",
           operand ? operand : "()", extra);
  free(operand);
  CHECK(npdf_writer_add_page(w, 300, 200, (const uint8_t *)content, strlen(content)));
  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t size = 0;
  CHECK(npdf_writer_write(w, &pdf, &size));
  npdf_writer_destroy(w);
  if (pdf) {
    save(dir, name, npdf_bytes_view(pdf, size), size);
    CHECK(npdf_pdfa_check(npdf_bytes_view(pdf, size), size, part ? 0 : 2, part ? 0 : 'B', report));
    for (size_t i = 0; dir && report->issues && i < report->issue_count; ++i)
      printf("%s: %s %s\n", name, npdf_pdfa_rule_text(report->issues[i].rule),
             report->issues[i].detail);
  }
  free(pdf);
}

static void check_pdfa(const char *_Nullable __null_terminated dir) {
  blob font = {0};
  if (!read_file("fonts/tinos/Tinos-Regular.ttf", &font)) {
    CHECK(!"font file");
    free(_Take(font.data));
    return;
  }
  npdf_pdfa_report r = {0};
  write_page(dir, "a2b", &font, 2, 'B', "", &r);
  CHECK(r.passed && r.part == 2 && r.conformance == 'B' && r.claimed_part == 2);
  write_page(dir, "a2u", &font, 2, 'U', "", &r);
  CHECK(r.passed && r.conformance == 'U');
  write_page(dir, "a3b", &font, 3, 'B', "", &r);
  CHECK(r.passed && r.part == 3);

  /* PDF/A-4 is PDF 2.0 without an information dictionary */
  write_page(dir, "a4", &font, 4, 0, "", &r);
  CHECK(r.passed && r.part == 4 && r.conformance == 0 && r.claimed_part == 4);
  write_page(dir, "a4-image", &font, 4, 0, "BI /W 2 /H 1 /BPC 8 /CS /G /L 2 ID ab EI", &r);
  CHECK(r.passed);
  write_page(dir, "a4-no-length", &font, 4, 0, "BI /W 2 /H 1 /BPC 8 /CS /G ID ab EI", &r);
  CHECK(r.total == 1 && has_rule(&r, NPDF_PDFA_IMAGE));
  write_page(dir, "a4-integer", &font, 4, 0, "99999999999 w", &r);
  CHECK(r.passed);
  write_page(dir, "a2-integer", &font, 2, 'B', "99999999999 w", &r);
  CHECK(r.total == 1 && has_rule(&r, NPDF_PDFA_LIMIT));

  write_page(dir, "cmyk", &font, 2, 'B', "0 1 0 0 k 0 0 9 9 re f", &r);
  CHECK(!r.passed && r.total == 1 && has_rule(&r, NPDF_PDFA_DEVICE_COLOR));
  write_page(dir, "operator", &font, 2, 'B', "1 2 zz", &r);
  CHECK(!r.passed && r.total == 1 && has_rule(&r, NPDF_PDFA_OPERATOR));
  if (r.issues) CHECK(r.issues[0].page == 0 && r.issues[0].object != 0);

  write_page(dir, "ordinary", &font, 0, 0, "", &r);
  CHECK(!r.passed && r.claimed_part == 0 && has_rule(&r, NPDF_PDFA_METADATA) &&
        has_rule(&r, NPDF_PDFA_FILE_HEADER) && has_rule(&r, NPDF_PDFA_FILE_TRAILER) &&
        has_rule(&r, NPDF_PDFA_DEVICE_COLOR) && !has_rule(&r, NPDF_PDFA_FONT_NOT_EMBEDDED));
  npdf_pdfa_report_destroy(&r);
  free(_Take(font.data));

  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    CHECK(!npdf_writer_set_pdfa(w, 1, 'B'));
    CHECK(!npdf_writer_set_pdfa(w, 2, 'A'));
    CHECK(!npdf_writer_set_pdfa(w, 4, 'B') && !npdf_writer_set_pdfa(w, 5, 0));
    npdf_writer_destroy(w);
  }
  /* objects are each looked at once, whatever their numbers */
  npdf_document_out opened = {0};
  static const char odd[] =
      "%PDF-1.4\n"
      "9 0 obj\n"
      "<</Type/Catalog/Pages 7 3 R>>\n"
      "endobj\n"
      "7 3 obj\n"
      "<</Type/Pages/Kids[]/Count 0>>\n"
      "endobj\n"
      "xref\n"
      "0 1\n"
      "0000000000 65535 f \n"
      "7 1\n"
      "0000000054 00003 n \n"
      "9 1\n"
      "0000000009 00000 n \n"
      "trailer\n"
      "<</Root 9 0 R/Size 10>>\n"
      "startxref\n"
      "100\n"
      "%%EOF\n";
  CHECK(npdf_document_open((const uint8_t *)odd, sizeof(odd) - 1, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    npdf_object_list list = {0};
    CHECK(npdf_document_objects(doc, &list) && list.count == 2);
    if (list.keys && list.count == 2)
      CHECK(list.keys[0] == ((uint64_t)7 << 32 | 3) && list.keys[1] == (uint64_t)9 << 32);
    free(_Take(list.keys));
    npdf_document_close(doc);
  }
  CHECK(!npdf_pdfa_check((const uint8_t *)"%PDF", 4, 5, 0, &r));
  npdf_pdfa_report_destroy(&r);
}

/* What PDF/A-4 allows and asks for in the catalog and in annotations. */
static uint64_t rules_of(const char *__null_terminated catalog,
                         const char *__null_terminated annotation, int part, char level) {
  char pdf[4096];
  int has_info = strstr(catalog, "PieceInfo") != NULL;
  const char *__null_terminated info = "";
  if (has_info) info = "/Info 6 0 R";
  int n = snprintf(pdf, sizeof(pdf),
           "%%PDF-2.0\n%%\xE2\xE3\xCF\xD3\n"
           "1 0 obj <</Type/Catalog/Pages 2 0 R %s>> endobj\n"
           "2 0 obj <</Type/Pages/Kids[3 0 R]/Count 1>> endobj\n"
           "3 0 obj <</Type/Page/Parent 2 0 R/MediaBox[0 0 9 9]/Annots[<<%s>>]>> endobj\n"
           "4 0 obj <</Type/OCG/Name(a)>> endobj 5 0 obj <</Type/OCG/Name(b)>> endobj\n"
           "6 0 obj <</ModDate(D:2026)>> endobj\n"
           "trailer <</Root 1 0 R/Size 7/ID[<00><00>]%s>>\n%%%%EOF\n",
           catalog, annotation, info);
  npdf_pdfa_report r = {0};
  CHECK(n > 0 && n < (int)sizeof(pdf) &&
        npdf_pdfa_check((const uint8_t *)pdf, (size_t)n, part, level, &r));
  uint64_t rules = 0;
  for (size_t i = 0; r.issues && i < r.issue_count; ++i)
    rules |= (uint64_t)1 << (int)r.issues[i].rule;
  npdf_pdfa_report_destroy(&r);
  return rules;
}
#define HAS(rules, rule) ((rules) >> (int)(rule) & 1)

static void check_part_4(void) {
  static const char link[] = "/Subtype/Link/Rect[0 0 5 5]/F 4";
  uint64_t r = rules_of("", link, 4, 0);
  CHECK(!HAS(r, NPDF_PDFA_FILE_HEADER) && !HAS(r, NPDF_PDFA_ANNOTATION));
  CHECK(HAS(r, NPDF_PDFA_METADATA) && !HAS(r, NPDF_PDFA_ACTION));
  CHECK(HAS(rules_of("", link, 2, 'B'), NPDF_PDFA_FILE_HEADER));
  CHECK(HAS(rules_of("/Version/1.7", link, 4, 0), NPDF_PDFA_FILE_HEADER));
  CHECK(!HAS(rules_of("/Version/2.0", link, 4, 0), NPDF_PDFA_FILE_HEADER));
  CHECK(!HAS(rules_of("/PieceInfo<<>>", link, 4, 0), NPDF_PDFA_INFO_MISMATCH));
  CHECK(HAS(rules_of("/Requirements[]", link, 4, 0), NPDF_PDFA_ACTION));

  static const char script[] = "/Subtype/Link/Rect[0 0 5 5]/F 4/A<</S/JavaScript/JS(x)>>";
  CHECK(!HAS(rules_of("", script, 4, 0), NPDF_PDFA_ACTION));
  CHECK(HAS(rules_of("", script, 3, 'B'), NPDF_PDFA_ACTION));
  static const char view[] = "/Subtype/Link/Rect[0 0 5 5]/F 4/A<</S/GoTo3DView>>";
  CHECK(HAS(rules_of("", view, 4, 0), NPDF_PDFA_ACTION));
  CHECK(!HAS(rules_of("", view, 4, 'E'), NPDF_PDFA_ACTION));
  static const char mouse[] = "/Subtype/Link/Rect[0 0 5 5]/F 4/AA<</E<</S/URI/URI(x)>>>>";
  CHECK(!HAS(rules_of("", mouse, 4, 0), NPDF_PDFA_ACTION));
  CHECK(HAS(rules_of("", mouse, 2, 'B'), NPDF_PDFA_ACTION));
  static const char other[] = "/Subtype/Link/Rect[0 0 5 5]/F 4/AA<</PO<</S/URI/URI(x)>>>>";
  CHECK(HAS(rules_of("", other, 4, 0), NPDF_PDFA_ACTION));

  static const char file[] = "/Subtype/FileAttachment/Rect[0 0 5 5]/F 4";
  CHECK(HAS(rules_of("", file, 4, 0), NPDF_PDFA_ANNOTATION));
  CHECK(!HAS(rules_of("", file, 4, 'F'), NPDF_PDFA_ANNOTATION));
  CHECK(HAS(rules_of("", link, 4, 'F'), NPDF_PDFA_EMBEDDED_FILE));
  CHECK(!HAS(rules_of("", "/Subtype/Link/Rect[1 1 1 1]", 4, 0), NPDF_PDFA_ANNOTATION));
  CHECK(HAS(rules_of("", "/Subtype/Link/Rect[1 1 1 1]", 2, 'B'), NPDF_PDFA_ANNOTATION));

#define LAYERS "/OCProperties<</OCGs[4 0 R 5 0 R]/D<</Name(x)/Order[4 0 R[(group)"
  CHECK(!HAS(rules_of(LAYERS " 5 0 R]]>>/Configs[<</Name(y)>>]>>", link, 4, 0), NPDF_PDFA_LAYERS));
  CHECK(HAS(rules_of(LAYERS "]]>>/Configs[<</Name(y)>>]>>", link, 4, 0), NPDF_PDFA_LAYERS));
  CHECK(HAS(rules_of(LAYERS " 5 0 R]]>>/Configs[<</Name(x)>>]>>", link, 2, 'B'), NPDF_PDFA_LAYERS));
}

/* Fonts that are not embedded, in a file made by another program. */
static void check_existing(void) {
  blob file = {0};
  if (!read_file("tests/fixtures/visual/test_annotations.pdf", &file) &&
      !read_file("tests/fixtures/visual/test_linestyles.pdf", &file)) {
    CHECK(!"fixture");
    free(_Take(file.data));
    return;
  }
  npdf_pdfa_report r = {0};
  if (file.data) CHECK(npdf_pdfa_check(file.data, file.size, 1, 'B', &r));
  CHECK(!r.passed && r.total >= r.issue_count && has_rule(&r, NPDF_PDFA_METADATA));
  npdf_pdfa_report_destroy(&r);
  free(_Take(file.data));
}

/* Changing metadata, and keeping it when something else is changed. */
__unsafe static void check_update(const char *_Nullable __null_terminated dir) {
  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t size = 0;
  npdf_writer *_Owned _Nullable first = npdf_writer_create();
  if (!first) return;
  npdf_writer_set_title(first, "Before");
  npdf_writer_set_author(first, "Someone");
  /* pages of different sizes, to tell them apart */
  for (int i = 0; i < 12; ++i)
    CHECK(npdf_writer_add_page(first, 100 + i, 100, (const uint8_t *)"0 g", 3));
  CHECK(npdf_writer_write(first, &pdf, &size));
  npdf_writer_destroy(first);
  for (int step = 0; step < 2 && pdf; ++step) {
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (!w) break;
    CHECK(npdf_writer_load_existing(w, npdf_bytes_view(pdf, size), size));
    if (step == 0) {
      npdf_xmp x = {0};
      CHECK(npdf_xmp_set(&x, NPDF_XMP_TITLE, "After \xE6\xBC\xA2"));
      CHECK(npdf_xmp_set(&x, NPDF_XMP_AUTHOR, "Someone else"));
      CHECK(npdf_xmp_set(&x, NPDF_XMP_MODIFY_DATE, "2026-12-23T10:20:30Z"));
      CHECK(npdf_writer_set_metadata(w, &x));
      npdf_xmp_destroy(&x);
    } else {
      CHECK(npdf_writer_add_object(w, (const uint8_t *)"42", 2) != 0);
    }
    uint8_t *__single _Owned _Nullable next = NULL;
    size_t next_size = 0;
    CHECK(npdf_writer_write_incremental(w, &next, &next_size));
    npdf_writer_destroy(w);
    free(pdf);
    pdf = next;
    size = next_size;
  }
  if (pdf) {
    save(dir, "metadata", npdf_bytes_view(pdf, size), size);
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(pdf, size), size, &opened));
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      npdf_xmp x = {0};
      CHECK(npdf_document_get_xmp(doc, &x));
      CHECK(is(x.title, "After \xE6\xBC\xA2") && is(x.author, "Someone else"));
      npdf_xmp_destroy(&x);
      npdf_value info;
      CHECK(npdf_document_get_info(doc, &info)); /* survives an unrelated update */
      if (info.kind == NPDF_VALUE_DICT) {
        const npdf_value *v = npdf_value_dict_get_const(&info, "ModDate");
        CHECK(v && npdf_value_string_size(v) == 17);
        v = npdf_value_dict_get_const(&info, "Title");
        CHECK(v && npdf_value_string_size(v) == 16); /* UTF-16 with a mark */
      }
      npdf_value_destroy(&info);
      /* the same pages before and after the page tree was gone through */
      for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < 12; ++i) {
          npdf_value page;
          CHECK(npdf_document_get_page(doc, i, &page));
          const npdf_value *box = npdf_value_dict_get_const(&page, "MediaBox");
          const npdf_value *width = box ? npdf_value_array_get_const(box, 2) : NULL;
          CHECK(width && npdf_value_as_real(width) == 100 + i);
          npdf_value_destroy(&page);
        }
        CHECK(npdf_document_page_count(doc) == 12);
      }
      npdf_value none;
      CHECK(!npdf_document_get_page(doc, 12, &none));
      npdf_value_destroy(&none);
      npdf_document_close(doc);
    }
  }
  free(pdf);
}

int main(int argc, char **argv) {
  const char *_Nullable __null_terminated dir = NULL;
  if (argc > 1) dir = argv[1];
  check_xmp();
  check_encodings();
  check_pdfa(dir);
  check_existing();
  check_part_4();
  check_update(dir);
  if (failures) fprintf(stderr, "%d failures\n", failures);
  return failures != 0;
}
