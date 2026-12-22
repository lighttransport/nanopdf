/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
int npdf_rag_cli_positive(const char* s, size_t* out) {
  if (!s || !s[0]) return 0;
  size_t n = 0;
  for (const char* p = s; *p; ++p) {
    if (*p < '0' || *p > '9') return 0;
    size_t digit = (size_t)(*p - '0');
    if (n > (SIZE_MAX - digit) / 10) return 0;
    n = n * 10 + digit;
  }
  *out = n;
  return 1;
}
__unsafe static npdf_chunk *__bidi_indexable chunk_view(npdf_chunk *p,
                                                        size_t n) {
  return NPDF_VIEW(npdf_chunk *, p, n ? n : 1);
}
static int selected(const char* ranges, uint32_t page, uint32_t count) {
  if (!ranges) return 1;
  const char* p = ranges;
  int found = 0;
  while (*p) {
    unsigned long first = 0;
    int nd = 0;
    while (*p >= '0' && *p <= '9') {
      if (first > 100000000ul) return -1;
      first = first * 10 + (unsigned long)(*p - '0');
      p++;
      nd++;
    }
    if (!nd || first < 1 || first > count) return -1;
    unsigned long last = first;
    if (*p == '-') {
      p++;
      unsigned long v = 0;
      int nd2 = 0;
      while (*p >= '0' && *p <= '9') {
        if (v > 100000000ul) return -1;
        v = v * 10 + (unsigned long)(*p - '0');
        p++;
        nd2++;
      }
      if (!nd2 || v < first || v > count) return -1;
      last = v;
    }
    if (page + 1 >= first && page + 1 <= last) found = 1;
    if (*p == ',')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p) return -1;
  }
  return found;
}
int npdf_rag_cli_run(const char* _Nullable path,
                     const char* _Nullable format,
                     const char* _Nullable pages,
                     const char* _Nullable render_prefix,
                     size_t max_dimension, size_t chunk_characters,
                     size_t overlap_characters, int metadata_only, int chunks,
                     int detect_tables, int join_hyphens, int have_crop,
                     const double* _Nullable crop, const char* prog) {
  {
  npdf_rag_options options;
  npdf_rag_options_init(&options);
  options.chunk_characters = chunk_characters;
  options.overlap_characters = overlap_characters;
  options.detect_tables = detect_tables;
  options.join_visible_hyphens = join_hyphens;
  if (!path || !format ||
      (!strcmp(format, "jsonl")
           ? 0
           : strcmp(format, "json") && strcmp(format, "markdown") &&
                 strcmp(format, "text")) ||
      !options.chunk_characters ||
      options.overlap_characters >= options.chunk_characters ||
      (chunks && strcmp(format, "jsonl"))) {
    fprintf(stderr,
            "usage: %s [--format text|json|jsonl|markdown] [--pages 1,3-5] "
            "[--metadata|--chunks] [--chunk-characters 2000] [--overlap 200] "
            "[--no-tables] [--join-hyphens] [--render-pages output-prefix "
            "--max-dimension 1536 --crop x,y,width,height] file.pdf\n",
            prog);
    return 2;
  }
  FILE* f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }
  if (fseek(f, 0, SEEK_END)) {
    fclose(f);
    return 1;
  }
  long n = ftell(f);
  if (n < 0) {
    fclose(f);
    return 1;
  }
  rewind(f);
  uint8_t* _Owned _Nullable bytes = malloc(n ? (size_t)n : 1);
  if (!bytes) {
    fclose(f);
    return 1;
  }
  if (fread(bytes, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    free(bytes);
    return 1;
  }
  fclose(f);
  npdf_document_out _doc_out = {0};
  npdf_document* __single _Owned _Nullable doc = NULL;
  npdf_metadata* __single _Owned _Nullable metadata = NULL;
  npdf_rag_session* __single _Owned _Nullable session = NULL;
  npdf_page_layout* __single _Owned _Nullable p = NULL;
  int result = 1;
  int opened =
      npdf_document_open(npdf_bytes_view(bytes, (size_t)n), (size_t)n,
                         &_doc_out);
  doc = _Take(_doc_out.doc);
  if (!opened || !doc) {
    fprintf(stderr, "cannot parse %s\n", path);
    goto done;
  }
  if (!npdf_document_get_metadata(doc, &metadata)) {
    fprintf(stderr, "cannot parse %s\n", path);
    goto done;
  }
  if (!metadata) goto done;
  if (selected(pages, 0, metadata->page_count) < 0) {
    fprintf(stderr, "invalid page range (1..%u)\n", metadata->page_count);
    result = 2;
    goto done;
  }
  if (render_prefix) {
    npdf_render_context* renderer =
        npdf_render_context_create(doc, options.cache_bytes);
    if (!renderer) goto done;
    result = 0;
    for (uint32_t index = 0; index < metadata->page_count; index++)
      if (selected(pages, index, metadata->page_count)) {
        uint8_t* __single _Owned _Nullable pixels = NULL;
        uint32_t width = 0, height = 0;
        size_t size = 0;
        if (!npdf_render_context_region(
                renderer, index, have_crop ? crop : NULL, 4,
                (uint32_t)max_dimension, NPDF_PIXEL_FORMAT_RGB, &pixels, &width,
                &height, &size)) {
          free(pixels);
          result = 1;
          break;
        }
        if (!pixels) {
          result = 1;
          break;
        }
        size_t length = strlen(render_prefix) + 32;
        char* name = malloc(length);
        if (!name) {
          free(pixels);
          result = 1;
          break;
        }
        snprintf(name, length, "%s-%04u.ppm", render_prefix, index + 1);
        FILE* image = fopen(name, "wb");
        if (!image) {
          free(name);
          free(pixels);
          result = 1;
          break;
        }
        int good = fprintf(image, "P6\n%u %u\n255\n", width, height) > 0 &&
                   fwrite(npdf_bytes_view(pixels, size), 1, size, image) == size;
        if (fclose(image)) good = 0;
        fprintf(stderr, "%s: %ux%u\n", name, width, height);
        free(name);
        free(pixels);
        if (!good) {
          result = 1;
          break;
        }
      }
    npdf_render_context_destroy(renderer);
    goto done;
  }
  char* json = npdf_metadata_to_json(metadata);
  if (!json) goto done;
  if (metadata_only) {
    puts(json);
    free(json);
    result = 0;
    goto done;
  }
  int full = !strcmp(format, "json"), jsonl = !strcmp(format, "jsonl");
  if (full)
    printf("{\"metadata\":%s,\"pages\":[", json);
  else if (jsonl && !chunks)
    puts(json);
  free(json);
  if (!npdf_rag_session_create(doc, &options, &session)) goto done;
  if (!session) goto done;
  int first = 1, status;
  while ((status = npdf_rag_next_page(session, &p)) == 1) {
    if (!p) break;
    if (!selected(pages, p->page_index, metadata->page_count)) {
      npdf_page_layout_destroy(p);
      p = NULL;
      continue;
    }
    if (chunks) {
      npdf_chunk* __single _Owned _Nullable items = NULL;
      size_t count = 0;
      if (!npdf_page_make_chunks(p, metadata, &options, &items, &count)) {
        if (items) npdf_chunks_destroy(items, count);
        npdf_page_layout_destroy(p);
        p = NULL;
        goto done;
      }
      if (items) {
        npdf_chunk* __bidi_indexable cv = chunk_view(items, count);
        for (size_t j = 0; j < count; j++) {
          char* _Nullable _Owned __null_terminated s = npdf_chunk_to_json(&cv[j]);
          if (!s) {
            npdf_chunks_destroy(items, count);
            npdf_page_layout_destroy(p);
            p = NULL;
            goto done;
          }
          puts(s);
          free(s);
        }
      }
      if (items) npdf_chunks_destroy(items, count);
    } else {
      char *_Nullable _Owned __null_terminated s = NULL;
      if (full || jsonl) s = npdf_page_layout_to_json(p);
      else if (!strcmp(format, "markdown"))
        s = npdf_page_layout_to_markdown(p);
      if ((full || jsonl || !strcmp(format, "markdown")) && !s) {
        npdf_page_layout_destroy(p);
        p = NULL;
        free(s);
        goto done;
      }
      if (full) {
        if (!first) putchar(',');
        if (s) fputs(s, stdout);
      } else if (s) {
        puts(s);
      } else if (p->text) {
        puts(p->text);
      }
      free(s);
      first = 0;
    }
    if (p->warnings || p->unmapped_characters)
      fprintf(stderr, "page %u: %u warning(s), %u unmapped character(s)\n",
              p->page_index + 1, p->warnings, p->unmapped_characters);
    npdf_page_layout_destroy(p);
    p = NULL;
  }
  if (status < 0) goto done;
  if (full) puts("]}");
  result = ferror(stdout) ? 1 : 0;
done:
  if (p) npdf_page_layout_destroy(p);
  if (session) npdf_rag_session_destroy(session);
  if (metadata) npdf_metadata_destroy(metadata);
  if (doc) npdf_document_close(doc);
  free(_Take(bytes));
  return result;

  }
}
