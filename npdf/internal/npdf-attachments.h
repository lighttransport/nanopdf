/* SPDX-License-Identifier: Apache-2.0
 * npdf-attachments.h — embedded files (ISO 32000-1 7.11.4) of the
 * /Root /Names /EmbeddedFiles name tree. C11 port of src/pdf-attachments.cc.
 */
#ifndef NPDF_ATTACHMENTS_H_
#define NPDF_ATTACHMENTS_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Metadata of one embedded file. Strings are UTF-8 and NUL-terminated
 * (truncated to fit); empty when the entry is absent. */
typedef struct {
  char key[256];            /* name-tree key */
  char filename[256];       /* /UF, else /F of the file specification */
  char description[256];    /* /Desc */
  char mime_type[128];      /* /Subtype of the embedded stream */
  char relationship[32];    /* /AFRelationship (PDF 2.0 / PDF/A-3) */
  char creation_date[64];   /* /Params /CreationDate, raw "D:..." */
  char modification_date[64]; /* /Params /ModDate, raw "D:..." */
  char checksum[33];        /* /Params /CheckSum as lowercase hex (MD5) */
  int64_t size;             /* /Params /Size, -1 when absent */
  int has_data;             /* the specification has an /EF stream */
} npdf_attachment_info;

/* Number of entries in the EmbeddedFiles name tree (cycle-safe, depth 64). */
uint32_t npdf_document_attachment_count(npdf_document *doc);

/* Metadata of entry `index` (name-tree order). Returns 0 if out of range. */
int npdf_document_get_attachment_info(npdf_document *doc, uint32_t index,
                                      npdf_attachment_info *out);

/* Decoded contents of entry `index` (filters applied). On success
 * out->success is 1 and out->data is owned by the caller
 * (npdf_decoded_stream_destroy). Returns out->success. */
int npdf_document_get_attachment_data(npdf_document *doc, uint32_t index,
                                      npdf_decoded_stream *out);

/* First exact UTF-8 name-tree key match. Leaves index unchanged on failure. */
int npdf_document_find_attachment(npdf_document *doc, const char *__null_terminated _Noescape name,
                                  uint32_t *index);

/* Zero-based page and /Annots index. Reads a FileAttachment's own /FS.
 * The name-tree key is empty. Data uses the same ownership as above. */
int npdf_document_get_annotation_attachment_info(npdf_document *doc, uint32_t page, uint32_t index,
                                                 npdf_attachment_info *out);
int npdf_document_get_annotation_attachment_data(npdf_document *doc, uint32_t page, uint32_t index,
                                                 npdf_decoded_stream *out);

#ifdef __cplusplus
}
#endif
#endif /* NPDF_ATTACHMENTS_H_ */
