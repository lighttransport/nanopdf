/* SPDX-License-Identifier: Apache-2.0
 * npdf-xmp.h — document metadata as XMP (ISO 16684-1)
 */
#ifndef NPDF_XMP_H_
#define NPDF_XMP_H_

#include "npdf-document.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The usual properties, as UTF-8; NULL if absent. Several authors or subjects
 * are joined with "; ". Dates look like 2026-12-23T10:20:30+09:00. */
typedef struct {
  char *_Nullable _Owned __null_terminated title;         /* dc:title */
  char *_Nullable _Owned __null_terminated author;        /* dc:creator */
  char *_Nullable _Owned __null_terminated description;   /* dc:description */
  char *_Nullable _Owned __null_terminated subjects;      /* dc:subject */
  char *_Nullable _Owned __null_terminated keywords;      /* pdf:Keywords */
  char *_Nullable _Owned __null_terminated producer;      /* pdf:Producer */
  char *_Nullable _Owned __null_terminated creator_tool;  /* xmp:CreatorTool */
  char *_Nullable _Owned __null_terminated create_date;   /* xmp:CreateDate */
  char *_Nullable _Owned __null_terminated modify_date;   /* xmp:ModifyDate */
  char *_Nullable _Owned __null_terminated metadata_date; /* xmp:MetadataDate */
  char *_Nullable _Owned __null_terminated document_id;   /* xmpMM:DocumentID */
  char *_Nullable _Owned __null_terminated instance_id;   /* xmpMM:InstanceID */
  int pdfa_part;            /* pdfaid:part, 0 = does not claim PDF/A */
  char pdfa_conformance[4]; /* pdfaid:conformance, "" for plain PDF/A-4 */
  char pdfa_rev[8];         /* pdfaid:rev, "2020" for PDF/A-4; written by itself */
} npdf_xmp;

/* Read XMP; `out` must be zeroed. Returns 0 if it is not well-formed XMP. */
int npdf_xmp_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_xmp *out);
/* The same for a document's metadata; 0 also if it has none. */
int npdf_document_get_xmp(npdf_document *doc, npdf_xmp *out);
void npdf_xmp_destroy(npdf_xmp *_Empties xmp);

/* Replace one of the texts above by a copy of `value`, or remove it if that is
 * NULL: npdf_xmp_set(&xmp, NPDF_XMP_TITLE, "Report"). Returns 0 if out of
 * memory. */
typedef enum {
  NPDF_XMP_TITLE,
  NPDF_XMP_AUTHOR,
  NPDF_XMP_DESCRIPTION,
  NPDF_XMP_SUBJECTS,
  NPDF_XMP_KEYWORDS,
  NPDF_XMP_PRODUCER,
  NPDF_XMP_CREATOR_TOOL,
  NPDF_XMP_CREATE_DATE,
  NPDF_XMP_MODIFY_DATE,
  NPDF_XMP_METADATA_DATE,
  NPDF_XMP_DOCUMENT_ID,
  NPDF_XMP_INSTANCE_ID,
} npdf_xmp_field;
int npdf_xmp_set(npdf_xmp *xmp, npdf_xmp_field field,
                 const char *__null_terminated _Nullable _Noescape value);

/* A complete XMP packet. */
char *_Nullable _Owned __null_terminated npdf_xmp_build(const npdf_xmp *xmp);

/* Replace the metadata of the writer's loaded document, both its XMP and the
 * matching entries of its information dictionary. Properties npdf_xmp has no
 * field for are lost from the XMP. A claim to be PDF/A is written as given,
 * not checked. */
int npdf_writer_set_metadata(npdf_writer *w, const npdf_xmp *xmp);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_XMP_H_ */
