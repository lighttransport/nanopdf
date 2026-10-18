/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
static int positive(const char* s, size_t* out) {
  char* end;
  errno = 0;
  unsigned long long n = strtoull(s, &end, 10);
  if (errno || !s[0] || s[0] == '-' || *end || n > SIZE_MAX) return 0;
  *out = (size_t)n;
  return 1;
}
static int selected(const char* ranges, uint32_t page, uint32_t count) {
  if (!ranges) return 1;
  const char* p = ranges;
  int found = 0;
  while (*p) {
    char* end;
    errno = 0;
    unsigned long first = strtoul(p, &end, 10);
    if (errno || end == p || first < 1 || first > count) return -1;
    unsigned long last = first;
    p = end;
    if (*p == '-') {
      p++;
      last = strtoul(p, &end, 10);
      if (errno || end == p || last < first || last > count) return -1;
      p = end;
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
int npdf_rag_cli(int argc, char** argv) {
  int active = 0;
  for (int i = 1; i < argc; i++)
    if (!strcmp(argv[i], "--format") || !strcmp(argv[i], "--metadata") ||
        !strcmp(argv[i], "--chunks") || !strcmp(argv[i], "--pages") ||
        !strcmp(argv[i], "--render-pages"))
      active = 1;
  if (!active) return -2;
  const char *path = NULL, *format = "jsonl", *pages = NULL;
  int metadata_only = 0, chunks = 0;
  const char* render_prefix = NULL;
  size_t max_dimension = 1536;
  double crop[4];
  int have_crop = 0;
  npdf_rag_options options;
  npdf_rag_options_init(&options);
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--render-pages") && i + 1 < argc)
      render_prefix = argv[++i];
    else if (!strcmp(argv[i], "--crop") && i + 1 < argc) {
      char tail;
      if (sscanf(argv[++i], "%lf,%lf,%lf,%lf%c", &crop[0], &crop[1], &crop[2],
                 &crop[3], &tail) != 4)
        goto usage;
      have_crop = 1;
    } else if (!strcmp(argv[i], "--max-dimension") && i + 1 < argc) {
      if (!positive(argv[++i], &max_dimension) || !max_dimension ||
          max_dimension > 65536)
        goto usage;
    } else if (!strcmp(argv[i], "--metadata"))
      metadata_only = 1;
    else if (!strcmp(argv[i], "--chunks"))
      chunks = 1;
    else if (!strcmp(argv[i], "--no-tables"))
      options.detect_tables = 0;
    else if (!strcmp(argv[i], "--join-hyphens"))
      options.join_visible_hyphens = 1;
    else if (!strcmp(argv[i], "--format") && i + 1 < argc)
      format = argv[++i];
    else if (!strcmp(argv[i], "--pages") && i + 1 < argc)
      pages = argv[++i];
    else if (!strcmp(argv[i], "--chunk-characters") && i + 1 < argc) {
      if (!positive(argv[++i], &options.chunk_characters)) goto usage;
    } else if (!strcmp(argv[i], "--overlap") && i + 1 < argc) {
      if (!positive(argv[++i], &options.overlap_characters)) goto usage;
    } else if (argv[i][0] == '-' || path)
      goto usage;
    else
      path = argv[i];
  }
  if (!path ||
      (!strcmp(format, "jsonl")
           ? 0
           : strcmp(format, "json") && strcmp(format, "markdown") &&
                 strcmp(format, "text")) ||
      !options.chunk_characters ||
      options.overlap_characters >= options.chunk_characters ||
      (chunks && strcmp(format, "jsonl")))
    goto usage;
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
  uint8_t* bytes = malloc(n ? (size_t)n : 1);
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
  npdf_document* doc = NULL;
  npdf_metadata* metadata = NULL;
  npdf_rag_session* session = NULL;
  int result = 1;
  if (!npdf_document_open(bytes, (size_t)n, &doc) ||
      !npdf_document_get_metadata(doc, &metadata)) {
    fprintf(stderr, "cannot parse %s\n", path);
    goto done;
  }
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
        uint8_t* pixels = NULL;
        uint32_t width = 0, height = 0;
        size_t size = 0;
        if (!npdf_render_context_region(
                renderer, index, have_crop ? crop : NULL, 4,
                (uint32_t)max_dimension, NPDF_PIXEL_FORMAT_RGB, &pixels, &width,
                &height, &size)) {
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
                   fwrite(pixels, 1, size, image) == size;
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
  int first = 1, status;
  npdf_page_layout* p = NULL;
  while ((status = npdf_rag_next_page(session, &p)) == 1) {
    if (!selected(pages, p->page_index, metadata->page_count)) {
      npdf_page_layout_destroy(p);
      p = NULL;
      continue;
    }
    if (chunks) {
      npdf_chunk* items = NULL;
      size_t count = 0;
      if (!npdf_page_make_chunks(p, metadata, &options, &items, &count)) {
        npdf_page_layout_destroy(p);
        goto done;
      }
      for (size_t j = 0; j < count; j++) {
        char* s = npdf_chunk_to_json(&items[j]);
        if (!s) {
          npdf_chunks_destroy(items, count);
          npdf_page_layout_destroy(p);
          goto done;
        }
        puts(s);
        free(s);
      }
      npdf_chunks_destroy(items, count);
    } else {
      char* s = full || jsonl                 ? npdf_page_layout_to_json(p)
                : !strcmp(format, "markdown") ? npdf_page_layout_to_markdown(p)
                                              : NULL;
      if ((full || jsonl || !strcmp(format, "markdown")) && !s) {
        npdf_page_layout_destroy(p);
        goto done;
      }
      if (full) {
        if (!first) putchar(',');
        fputs(s, stdout);
      } else
        puts(s ? s : p->text);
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
  npdf_rag_session_destroy(session);
  npdf_metadata_destroy(metadata);
  if (doc) npdf_document_close(doc);
  free(bytes);
  return result;
usage:
  fprintf(stderr,
          "usage: %s [--format text|json|jsonl|markdown] [--pages 1,3-5] "
          "[--metadata|--chunks] [--chunk-characters 2000] [--overlap 200] "
          "[--no-tables] [--join-hyphens] [--render-pages output-prefix "
          "--max-dimension 1536 --crop x,y,width,height] file.pdf\n",
          argv[0]);
  return 2;
}
