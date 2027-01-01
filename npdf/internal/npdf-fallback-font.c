/* SPDX-License-Identifier: Apache-2.0
 * npdf-fallback-font.c — substitute fonts for text whose font is not embedded
 */
#include "npdf-fallback-font.h"
#include "npdf-safemath.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document-impl.h"

#ifndef NPDF_DEFAULT_FONT_DIR
#define NPDF_DEFAULT_FONT_DIR ""
#endif

#define FONT_FILE_MAX ((long)64 * 1024 * 1024)

static const char *const _Static kFaceFiles[NPDF_FACE_COUNT] = {
    "arimo/Arimo-Regular.ttf",
    "arimo/Arimo-Bold.ttf",
    "arimo/Arimo-Italic.ttf",
    "arimo/Arimo-BoldItalic.ttf",
    "tinos/Tinos-Regular.ttf",
    "tinos/Tinos-Bold.ttf",
    "tinos/Tinos-Italic.ttf",
    "tinos/Tinos-BoldItalic.ttf",
    "cousine/Cousine-Regular.ttf",
    "cousine/Cousine-Bold.ttf",
    "cousine/Cousine-Italic.ttf",
    "cousine/Cousine-BoldItalic.ttf",
    "stix/STIXTwoMath-Regular.otf",
    "noto-symbols/NotoDingbats-Regular.ttf",
    "noto-sans-jp/NotoSansJP-Regular.otf",
    "noto-serif-jp/NotoSerifJP-Regular.otf"};

static int is_sfnt(const uint8_t *__counted_by(size) d, size_t size) {
  if (size < 12) return 0;
  uint32_t tag = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) |
                 ((uint32_t)d[2] << 8) | d[3];
  return tag == 0x00010000u || tag == 0x4f54544fu /* OTTO */ ||
         tag == 0x74727565u /* true */;
}

static npdf_fallback_fonts *_Nullable doc_fonts(npdf_document *doc) {
  if (!doc->fallback_fonts)
    doc->fallback_fonts =
        (npdf_fallback_fonts *)calloc(1, sizeof(npdf_fallback_fonts));
  return doc->fallback_fonts;
}

void npdf_fallback_fonts_destroy(npdf_fallback_fonts *_Owned _Nullable fonts) {
  if (!fonts) return;
  for (int i = 0; i < NPDF_FACE_COUNT; ++i) {
    npdf_stored_face *blob = &fonts->faces[i];
    free(_Take(blob->data));
    blob->size = 0;
    blob->data = NULL;
  }
  free(fonts);
}

int npdf_fallback_font_set(npdf_document *doc, int face,
                           const uint8_t *_Nullable __counted_by_or_null(size) data,
                           size_t size) {
  if (face < 0 || face >= NPDF_FACE_COUNT) return 0;
  npdf_fallback_fonts *fonts = doc_fonts(doc);
  if (!fonts) return 0;
  uint8_t *_Owned _Nullable copy = NULL;
  size_t copy_size = 0;
  if (data && size) {
    if (!is_sfnt(data, size)) return 0;
    copy = (uint8_t *)malloc(size);
    if (!copy) return 0;
    npdf_memcpy_bytes(copy, data, size);
    copy_size = size;
  }
  npdf_stored_face *slot = &fonts->faces[face];
  free(_Take(slot->data));
  slot->size = copy_size;
  slot->data = copy;
  return 1;
}

int npdf_fallback_font_set_dir(npdf_document *doc,
                               const char *__null_terminated dir) {
  size_t n = strlen(dir);
  if (n >= NPDF_FONT_DIR_MAX) return 0;
  npdf_fallback_fonts *fonts = doc_fonts(doc);
  if (!fonts) return 0;
  if (n) npdf_memcpy_bytes(fonts->dir, __null_terminated_to_indexable(dir), n);
  fonts->dir[n] = '\0';
  fonts->has_dir = 1;
  return 1;
}

static int has(const char *__null_terminated s, const char *__null_terminated w) {
  return strstr(s, w) != NULL;
}

int npdf_fallback_font_match(const char *__null_terminated base_font,
                             uint32_t flags, int weight, int cjk) {
  char low[128];
  size_t n = 0;
  for (const char *p = base_font; *p && n + 1 < sizeof(low); ++p)
    low[n++] = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
  low[n] = '\0';
  int serif = has(low, "times") || has(low, "tinos") || has(low, "roman") ||
              has(low, "garamond") || has(low, "palatino") ||
              has(low, "georgia") || has(low, "cambria") ||
              has(low, "century") || has(low, "bookman") ||
              has(low, "mincho") || has(low, "ming") || has(low, "song") ||
              (has(low, "serif") && !has(low, "sans"));
  if (cjk)
    return serif || (flags & 2) ? NPDF_FACE_CJK_SERIF : NPDF_FACE_CJK_SANS;
  if (has(low, "dingbats")) return NPDF_FACE_DINGBATS;
  if (has(low, "symbol")) return NPDF_FACE_SYMBOL;
  int face = NPDF_FACE_SANS;
  if (has(low, "courier") || has(low, "mono") || has(low, "consol") ||
      has(low, "typewriter") || (flags & 1))
    face = NPDF_FACE_MONO;
  else if (has(low, "helvetica") || has(low, "arial") || has(low, "sans"))
    face = NPDF_FACE_SANS;
  else if (serif || (flags & 2))
    face = NPDF_FACE_SERIF;
  if (has(low, "bold") || has(low, "black") || has(low, "heavy") ||
      weight >= 600 || (flags & (1u << 18)))
    face += 1;
  if (has(low, "italic") || has(low, "oblique") || (flags & (1u << 6)))
    face += 2;
  return face;
}

void npdf_fallback_font_note_missing(npdf_document *doc, uint32_t faces) {
  doc->missing_faces |= faces;
}

uint32_t npdf_fallback_font_take_missing(npdf_document *doc) {
  const uint32_t faces = doc->missing_faces;
  doc->missing_faces = 0;
  return faces;
}

int npdf_fallback_font_load(const npdf_document *doc, int face,
                            npdf_font_blob *out) {
  if (face < 0 || face >= NPDF_FACE_COUNT) return 0;
  const npdf_fallback_fonts *fonts = doc->fallback_fonts;
  size_t size = 0;
  const uint8_t *_Nullable __bidi_indexable set = NULL;
  if (fonts) {
    const npdf_stored_face *blob = &fonts->faces[face];
    size = blob->size;
    set = blob->data;
  }
  uint8_t *_Owned _Nullable copy = NULL;
  if (set && size) {
    copy = (uint8_t *)malloc(size);
    if (!copy) return 0;
    npdf_memcpy_bytes(copy, set, size);
  } else {
    const char *dir = NPDF_DEFAULT_FONT_DIR;
    if (fonts && fonts->has_dir) dir = fonts->dir;
    const char *file = kFaceFiles[face];
    if (!dir || !dir[0]) return 0;
    size_t dir_len = strlen(dir);
    size_t file_len = strlen(file);
    size_t path_size = 0;
    if (!npdf_size_add(dir_len, file_len, &path_size) ||
        !npdf_size_add(path_size, 2, &path_size))
      return 0;
    char *_Owned _Nullable path = (char *)malloc(path_size);
    if (!path) return 0;
    int len = snprintf(path, path_size, "%s/%s", dir, file);
    if (len <= 0 || (size_t)len >= path_size) {
      free(path);
      return 0;
    }
    FILE *f = fopen(path, "rb");
    free(path);
    if (!f) return 0;
    long end = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (end <= 0 || end > FONT_FILE_MAX || fseek(f, 0, SEEK_SET) != 0) {
      fclose(f);
      return 0;
    }
    size = (size_t)end;
    copy = (uint8_t *)malloc(size);
    size_t got = copy ? fread(copy, 1, size, f) : 0;
    fclose(f);
    if (!copy || got != size || !is_sfnt(copy, size)) {
      free(copy);
      return 0;
    }
  }
  free(_Take(out->data));
  out->size = size;
  out->data = copy;
  return 1;
}
