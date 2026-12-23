/* SPDX-License-Identifier: Apache-2.0
 * Text whose font is missing: shown if it reads like ASCII, else left out.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-render.h"
#include "npdf-safec.h"
#include "npdf-analysis.h"

static _Atomic int failures;
#define CHECK(c)                                          \
  do {                                                    \
    if (!(c)) {                                           \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++failures;                                         \
    }                                                     \
  } while (0)

#define PAGE(resources)                                                                       \
  "%PDF-1.7\n1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n"                                \
  "2 0 obj\n<</Type/Pages/Kids[3 0 R]/Count 1>>\nendobj\n"                                    \
  "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 60]/Contents 4 0 R" resources ">>\n"   \
  "endobj\n4 0 obj\n<<>>\nstream\n"
#define END "\nendstream\nendobj\n"
#define LOST "/Resources<</Font<</F1 9 0 R/F2 8 0 R>>>>"

typedef struct {
  size_t ink;    /* dark pixels */
  size_t mapped; /* characters extracted, and those nothing is known about */
  size_t unmapped;
  char text[64];
} shown;

__unsafe static shown look(const char *__null_terminated pdf) {
  shown s = {0};
  const size_t n = strlen(pdf);
  npdf_document_out d = {0};
  npdf_document_open(npdf_bytes_view(__null_terminated_to_indexable(pdf), n), n, &d);
  npdf_document *doc = _Take(d.doc);
  CHECK(doc != NULL);
  if (!doc) return s;
  uint8_t *__single _Owned _Nullable pixels = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));
  CHECK(npdf_page_render(doc, &page, 1.0, &pixels, &w, &h, &size) && pixels);
  if (pixels) {
    const uint8_t *__bidi_indexable p = NPDF_VIEW(const uint8_t *, pixels, size);
    for (size_t i = 0; i < size; i += 3) s.ink += p[i] < 128;
  }
  free(pixels);
  npdf_text_page_data t = {0};
  CHECK(npdf_text_collect(doc, &page, &t));
  for (size_t i = 0; i < t.count; ++i) {
    const npdf_text_glyph *g = &NPDF_VIEW(npdf_text_glyph *, t.glyphs, t.capacity)[i];
    s.unmapped += g->unmapped != 0;
    s.mapped += g->unmapped == 0;
    if (!g->unmapped && g->text && strlen(s.text) + strlen(g->text) < sizeof(s.text)) strcat(s.text, g->text);
  }
  npdf_text_page_data_destroy(&t);
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  return s;
}

int main(void) {
  /* words, in pieces as typesetters place them */
  shown s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td [(Some)-250(w)10(ords)-250(to)-250(read)]TJ ( here with \\223quotes\\224 around)Tj ET" END);
  CHECK(s.ink > 100 && s.unmapped == 0);
  CHECK(strcmp(s.text, "Somewordstoread here with \xe2\x80\x9cquotes\xe2\x80\x9d around") == 0);
  const size_t ink = s.ink;
  /* the same without the resources */
  s = look(PAGE("/Resources 7 0 R") "BT /F1 12 Tf 9 20 Td [(Some)-250(w)10(ords)-250(to)-250(read)]TJ ( here with \\223quotes\\224 around)Tj ET" END);
  CHECK(s.ink == ink && s.unmapped == 0);
  /* a ligature is not known: only that is left out */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (An e\\014cient way to draw text that is lost)Tj ET" END);
  CHECK(s.ink > 100 && s.unmapped == 1);
  /* glyph numbers of two bytes */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td <0036005200500048000300570048005B0057> Tj ET" END);
  CHECK(s.ink == 0 && s.mapped == 0);
  /* codes given out in the order of the text */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (!\"#$%&'\\(\\)*#$+,-./#!0&1!\"$)Tj ET" END);
  CHECK(s.ink == 0 && s.mapped == 0);
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (bcdfghjklmnpqrstvwxzbcdfghjk)Tj ET" END);
  CHECK(s.ink == 0 && s.mapped == 0);
  /* a bullet, or symbols */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (l)Tj 0 9 Td (l)Tj ET" END);
  CHECK(s.ink == 0 && s.mapped == 0);
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (a = b + g / p , a = d)Tj ET" END);
  CHECK(s.ink == 0 && s.mapped == 0);
  /* each font on its own, also after Q */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td (Readable text)Tj q /F2 12 Tf <0036005200500048>Tj Q ( goes on)Tj ET" END);
  CHECK(s.ink > 50 && s.unmapped == 8);
  CHECK(strcmp(s.text, "Readable text goes on") == 0);
  /* a composite font without its widths takes those of the substitute */
  s = look(PAGE(LOST) "BT /F1 12 Tf 9 20 Td <0001000100010001000100010001000100010001>Tj ET" END
           "9 0 obj\n<</Type/Font/Subtype/Type0/Encoding/Identity-H/DescendantFonts[7 0 R]/ToUnicode 6 0 R>>\nendobj\n"
           "6 0 obj\n<<>>\nstream\n1 begincodespacerange <0000> <ffff> endcodespacerange "
           "1 beginbfchar <0001> <006E> endbfchar" END);
  CHECK(s.ink > 50 && strcmp(s.text, "nnnnnnnnnn") == 0);
  if (failures) return 1;
  printf("lost_font: OK\n");
  return 0;
}
