/* SPDX-License-Identifier: Apache-2.0
 * npdf-xml.h — a small XML reader with namespaces, for metadata
 *
 * No document types and only the predefined entities, so that input cannot
 * grow while it is read.
 */
#ifndef NPDF_XML_H_
#define NPDF_XML_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-text-util.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NPDF_XML_NONE UINT32_MAX

/* An element or attribute. ns, name and text are for npdf_xml_text. */
typedef struct {
  uint32_t parent; /* NPDF_XML_NONE for the root element */
  uint32_t next;   /* the next one of the same parent, or NPDF_XML_NONE */
  uint32_t child;  /* the first attribute or child element */
  uint32_t last;   /* the last one */
  uint32_t ns, name;
  uint32_t text; /* attribute value; of elements, the text before any child */
  int attribute;
} npdf_xml_node;

typedef struct {
  size_t capacity;
  npdf_xml_node *_Nullable _Owned __counted_by_or_null(capacity) nodes;
  size_t count; /* node 0 is the root element */
  size_t string_count, string_cap;
  char *_Owned _Nullable __null_terminated *_Owned _Nullable __counted_by_or_null(string_cap) strings;
} npdf_xml;

/* Read UTF-8 or UTF-16 (with a byte order mark) XML. Returns 0 if it is not
 * well-formed, or uses a feature left out here. `out` must be zeroed; destroy
 * it in any case. */
int npdf_xml_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_xml *out);
void npdf_xml_destroy(npdf_xml *_Empties xml);

/* A node; an empty one for an index that is not there. */
npdf_xml_node npdf_xml_at(const npdf_xml *xml, uint32_t index);
const char *__null_terminated npdf_xml_text(const npdf_xml *xml, uint32_t string);
/* The first child or attribute with a name, or NPDF_XML_NONE. */
uint32_t npdf_xml_find(const npdf_xml *xml, uint32_t parent,
                       const char *__null_terminated _Noescape ns,
                       const char *__null_terminated _Noescape name);
int npdf_xml_is(const npdf_xml *xml, uint32_t index, const char *__null_terminated _Noescape ns,
                const char *__null_terminated _Noescape name);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_XML_H_ */
