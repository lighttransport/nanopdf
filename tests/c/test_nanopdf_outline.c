/* SPDX-License-Identifier: Apache-2.0
 * Outline titles of an encrypted file, and where the items lead.
 * Fixture: scripts/gen-outline-fixture.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-util.h"
#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)
#define NO_PAGE 0xFFFFFFFFu

typedef struct {
  const char *__null_terminated _Static title;
  uint32_t depth, page;
  npdf_outline_action action;
  const char *_Nullable __null_terminated _Static target;
} expected;

#define ITEMS 11

static void check_item(uint32_t i, const npdf_outline_item *item) {
  static const expected kItems[ITEMS] = {
      {"Direct", 0, 1, NPDF_OUTLINE_GOTO, NULL},
      {"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe9\xa1\x8c\xe5\x90\x8d", 1, 2,
       NPDF_OUTLINE_GOTO, NULL},
      {"Action elsewhere", 2, 3, NPDF_OUTLINE_GOTO, NULL},
      {"Title elsewhere", 1, 2, NPDF_OUTLINE_GOTO, NULL},
      {"UTF-16 name", 2, 3, NPDF_OUTLINE_GOTO, NULL},
      {"Old name", 0, 3, NPDF_OUTLINE_GOTO, NULL},
      {"Page number", 0, 3, NPDF_OUTLINE_GOTO, NULL},
      {"Address", 0, NO_PAGE, NPDF_OUTLINE_URI, "https://example.com/?a=1"},
      {"Other file", 0, NO_PAGE, NPDF_OUTLINE_GOTO_R, "\xe8\xb3\x87\xe6\x96\x99.pdf"},
      {"Unknown name", 0, NO_PAGE, NPDF_OUTLINE_GOTO, NULL},
      {"Nothing", 0, NO_PAGE, NPDF_OUTLINE_NONE, NULL},
  };
  const expected *e = &kItems[i];
  char *_Nullable _Owned __null_terminated title = NULL;
  if (item->title) {
    const uint8_t *__bidi_indexable tb =
        (const uint8_t *)__null_terminated_to_indexable(item->title);
    title = npdf_pdf_string(tb, item->title_len);
  }
  int title_bad = 1;
  if (title) title_bad = strcmp(title, e->title) != 0;
  const char *_Nullable __null_terminated target = item->target;
  int target_bad = 0;
  if (target) {
    if (!e->target) target_bad = 1;
    else if (strcmp(target, e->target)) target_bad = 1;
  } else if (e->target) {
    target_bad = 1;
  }
  if (title_bad || item->depth != e->depth || item->dest_page != e->page ||
      item->action != e->action || target_bad) {
    failures++;
    fprintf(stderr, "FAIL item %u: \"%s\" depth %u page %d action %d target %s\n", i,
            title ? title : "", item->depth, (int)item->dest_page, (int)item->action,
            target ? target : "-");
  }
  free(_Take(title));
}

static void check_file(const char *__null_terminated path) {
  static _Thread_local uint8_t data[1 << 16];
  FILE *f = fopen(path, "rb");
  size_t size = f ? fread(data, 1, sizeof(data), f) : 0;
  if (f) fclose(f);
  npdf_document_out out = {0};
  if (size && npdf_document_open(data, size, &out) && out.doc) {
    CHECK(npdf_document_outline_count(out.doc) == ITEMS);
    for (uint32_t i = 0; i < ITEMS; ++i) {
      npdf_outline_item item = {0};
      CHECK(npdf_document_get_outline(out.doc, i, &item));
      check_item(i, &item);
      CHECK(item.bold == (i == 0) && item.italic == (i == 1) && item.closed == (i == 3));
      CHECK(item.color[0] == (i == 1 ? 1.0f : 0.0f) && item.color[2] == (i == 1 ? 0.5f : 0.0f));
      npdf_outline_item_destroy(&item);
    }
    npdf_outline_item none = {0};
    CHECK(!npdf_document_get_outline(out.doc, ITEMS, &none));
    npdf_outline_item_destroy(&none);
    CHECK(npdf_document_named_destination_count(out.doc) == 4);
  } else {
    CHECK(!"open");
  }
  npdf_document *_Owned _Nullable doc = _Take(out.doc);
  if (doc) npdf_document_close(doc);
}

int main(void) {
  check_file("tests/fixtures/encryption/outline-r6.pdf");
  /* The last item leads back to the first: each is listed once. */
  check_file("tests/fixtures/encryption/outline-loop.pdf");
  if (failures) fprintf(stderr, "%d failure(s)\n", (int)failures);
  return failures ? 1 : 0;
}
