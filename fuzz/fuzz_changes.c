/* SPDX-License-Identifier: Apache-2.0
 * What was changed after signing: the file up to some %%EOF, compared to all of it. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-changes.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size < 16) return 0;
  /* Each place where a revision can end. */
  int tried = 0;
  for (size_t i = 5; i <= size && tried < 4; ++i) {
    if (memcmp(data + i - 5, "%%EOF", 5) != 0) continue;
    ++tried;
    if (i < 8) continue;
    const size_t range[4] = {0, 4, 8, i - 8};
    npdf_signature_changes r;
    npdf_signature_check_changes(data, size, "", range, &r);
  }
  npdf_revision versions[2] = {0};
  if (npdf_revisions(data, size, versions, 2) > 1) {
    npdf_document_out was = {0}, is = {0};
    if (npdf_document_open(data, versions[0].end, &was) && was.doc &&
        npdf_document_open(data, versions[1].end, &is) && is.doc) {
      npdf_revision_objects o = {0};
      npdf_document_new_objects(was.doc, is.doc, &o);
      free(_Take(o.objects));
      npdf_object_list deleted = {0};
      npdf_document_deleted_objects(was.doc, is.doc, &deleted);
      free(_Take(deleted.keys));
    }
    npdf_document *_Owned _Nullable first = _Take(was.doc), *_Owned _Nullable second = _Take(is.doc);
    if (first) npdf_document_close(first);
    if (second) npdf_document_close(second);
  }
  return 0;
}
