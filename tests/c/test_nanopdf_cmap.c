/* SPDX-License-Identifier: Apache-2.0
 * Encodings of composite fonts (npdf-cmap.h). The fixture, by scripts/gen-cmap-fixture.py,
 * has text in each predefined encoding, and in encodings that are embedded in the file.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-cmap.h"
#include "npdf-document.h"
#include "npdf-text-util.h"
#include "npdf-text-page.h"
#include "npdf-text.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

/* The glyph of a code of up to four bytes; 0 if it has another length. */
static uint32_t cid_of(const npdf_cmap *m, uint32_t code, size_t len) {
  uint8_t s[4] = {0};
  uint32_t got = 0, cid = 0;
  for (size_t i = 0; i < len; ++i) s[i] = (uint8_t)(code >> 8 * (len - 1 - i));
  const size_t used = npdf_cmap_next(m, s, len, &got, &cid);
  return used == len && got == code ? cid : 0;
}

__unsafe static int load(const char name[20], npdf_cmap *m) {
  return npdf_cmap_predefined(__unsafe_forge_null_terminated(const char *, name), m);
}

/* Values from Adobe's CMap resources. */
static void predefined(void) {
  static const struct {
    char name[20];
    uint32_t code, len, cid;
    int vertical;
  } known[] = {
      {"90ms-RKSJ-H", 0x82a0, 2, 843, 0},     {"90ms-RKSJ-H", 0x41, 1, 264, 0},
      {"90msp-RKSJ-H", 0x41, 1, 34, 0},       {"90ms-RKSJ-H", 0xb1, 1, 343, 0},
      {"90ms-RKSJ-V", 0x8141, 2, 7887, 1},    {"90ms-RKSJ-V", 0x82a0, 2, 843, 1},
      {"H", 0x2422, 2, 843, 0},               {"EUC-H", 0xa4a2, 2, 843, 0},
      {"UniJIS-UCS2-H", 0x3042, 2, 843, 0},   {"UniJIS-UTF16-H", 0x3042, 2, 843, 0},
      {"UniJIS-UTF16-H", 0xd842dfb7, 4, 13706, 0},
      {"UniJIS2004-UTF16-V", 0x3042, 2, 843, 1},
      {"GBK-EUC-H", 0x41, 1, 846, 0},         {"GBKp-EUC-H", 0x41, 1, 34, 0},
      {"UniGB-UCS2-H", 0x4e00, 2, 4162, 0},   {"UniKS-UCS2-H", 0xac00, 2, 1086, 0},
      {"KSCms-UHC-H", 0xb0a1, 2, 1086, 0},    {"UniCNS-UCS2-H", 0x4e00, 2, 595, 0},
      {"ETen-B5-H", 0xa440, 2, 595, 0},       {"CNS-EUC-H", 0xc4a1, 2, 595, 0},
      {"CNS-EUC-H", 0x8ea1c4a1, 4, 595, 0},   {"Identity-V", 0x1234, 2, 0x1234, 1},
  };
  for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
    npdf_cmap m = {0};
    const int ok = load(known[i].name, &m);
    const uint32_t cid = cid_of(&m, known[i].code, known[i].len);
    if (!ok || cid != known[i].cid || m.vertical != known[i].vertical) {
      fprintf(stderr, "encoding %u, code %x: %u instead of %u\n", (unsigned)i,
              (unsigned)known[i].code, (unsigned)cid, (unsigned)known[i].cid);
      ++failures;
    }
    npdf_cmap_destroy(&m);
  }
  npdf_cmap m = {0};
  CHECK(!npdf_cmap_predefined("90ms-RKSJ", &m));
  CHECK(!npdf_cmap_predefined("", &m));
  /* Bytes that are not a code are skipped, and what follows is read again. */
  CHECK(npdf_cmap_predefined("90ms-RKSJ-H", &m));
  static const uint8_t broken[4] = {0x82, 0x20, 0x41, 0x82};
  uint32_t code = 0, cid = 9;
  CHECK(npdf_cmap_next(&m, broken, 4, &code, &cid) == 2 && cid == 0);
  const uint8_t *__bidi_indexable rest = broken;
  CHECK(npdf_cmap_next(&m, rest + 2, 2, &code, &cid) == 1 && cid == 264);
  CHECK(npdf_cmap_next(&m, rest + 3, 1, &code, &cid) == 1 && cid == 0);
  npdf_cmap_destroy(&m);
}

static void characters(void) {
  static const struct {
    char ordering[8];
    uint32_t cid;
    char text[12];
  } known[] = {{"Japan1", 843, "\u3042"}, {"Japan1", 34, "A"},       {"GB1", 4162, "\u4e00"},
               {"CNS1", 595, "\u4e00"},   {"Korea1", 1086, "\uac00"}, {"KR", 221, "\uac00"}};
  for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
    npdf_collection_text t = {0};
    char out[64];
    size_t length = 0;
    while (known[i].ordering[length]) ++length;
    uint8_t name[8];
    for (size_t k = 0; k < 8; ++k) name[k] = (uint8_t)known[i].ordering[k];
    CHECK(npdf_collection_load(npdf_collection_find(name, length), &t));
    const size_t n = npdf_collection_get(&t, known[i].cid, out);
    int same = n > 0;
    for (size_t k = 0; k <= n; ++k) same = same && out[k] == known[i].text[k];
    if (!same) {
      fprintf(stderr, "glyph %u of collection %u is not as expected\n", (unsigned)known[i].cid,
              (unsigned)i);
      ++failures;
    }
    CHECK(npdf_collection_get(&t, 1000000, out) == 0);
    if (t.data) free(_Take(t.data));
  }
}

__unsafe static void page_has(npdf_document *doc, uint32_t page, const char *__null_terminated line,
                              int times) {
  char *__single _Owned _Nullable text = NULL;
  size_t n = 0;
  int found = 0;
  CHECK(npdf_document_extract_page_text(doc, page, &text, &n) && text);
  const size_t wanted = strlen(line);
  const char *__bidi_indexable has = NPDF_VIEW(const char *, text, n);
  const char *__bidi_indexable want = __null_terminated_to_indexable(line);
  for (size_t i = 0; has && i + wanted <= n; ++i) found += memcmp(has + i, want, wanted) == 0;
  if (found != times) fprintf(stderr, "page %u has %d of %s:\n%s\n", (unsigned)page + 1, found, line, text ? text : "");
  CHECK(found == times);
  free(text);
}

__unsafe static void file(void) {
  FILE *in = fopen("tests/fixtures/visual/test_cjk_encodings.pdf", "rb");
  CHECK(in != NULL);
  if (!in) return;
  static uint8_t data[1 << 17];
  const size_t size = fread(data, 1, sizeof(data), in);
  fclose(in);
  npdf_document_out d = {0};
  CHECK(npdf_document_open(NPDF_VIEW(const uint8_t *, data, size), size, &d));
  if (!d.doc) return;
  page_has(d.doc, 0, "日本語かな", 13);
  page_has(d.doc, 0, "日本語かなｱA①", 1);
  page_has(d.doc, 0, "日本語𠮷A", 2);
  page_has(d.doc, 1, "简体中文", 8);
  page_has(d.doc, 1, "简体中文龍", 3);
  page_has(d.doc, 1, "简体中文龍㐀A", 1);
  page_has(d.doc, 2, "繁體中文", 7);
  page_has(d.doc, 2, "一", 1);
  page_has(d.doc, 3, "한국어", 7);
  page_has(d.doc, 3, "한국어똠A", 2);
  page_has(d.doc, 4, "一壱溢あいA", 1);
  page_has(d.doc, 4, "あB日", 1);
  /* Widths are by glyph: 1200-1202 have 1000, 843 has 2000. */
  npdf_text_page page = {0};
  size_t first = 0, last = 0;
  CHECK(npdf_document_text_page(d.doc, 4, &page));
  CHECK(npdf_text_page_find(&page, "溢あい", 1, 0, &first, &last) && last == first + 2);
  const npdf_text_char *__bidi_indexable c = NPDF_VIEW(const npdf_text_char *, page.chars, page.count);
  if (last == first + 2) {
    CHECK(fabs(c[first + 1].quad[0] - c[first].quad[0] - 10) < 0.01);
    CHECK(fabs(c[last].quad[0] - c[first + 1].quad[0] - 20) < 0.01);
  }
  /* The second encoding is for columns. */
  CHECK(npdf_text_page_find(&page, "ああ", 1, 0, &first, &last) && page.chars && c[first].vertical);
  npdf_text_page_destroy(&page);
  npdf_document_close(d.doc);
}

int main(void) {
  predefined();
  characters();
  file();
  printf("cmap: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
