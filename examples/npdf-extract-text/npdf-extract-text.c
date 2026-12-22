/* SPDX-License-Identifier: Apache-2.0
 * npdf-extract-text.c — inspect a PDF with the pure-C11 core.
 *
 * Usage: npdf-extract-text <file.pdf> [page ...]
 *        npdf-extract-text --outline <file.pdf>
 *        npdf-extract-text --images <file.pdf> [page] [outdir]
 *        npdf-extract-text --render <file.pdf> [page] [scale] [outfile.ppm]
 * With no page arguments all pages' text is printed (separated by a page
 * marker). --outline prints the document outline (bookmarks). --images writes
 * each page's image XObjects as PPM files (page_<p>_img<i>.ppm).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-image.h"
#include "npdf-render.h"
#include "npdf-text.h"

static void write_bytes(FILE *f, const void *_Nullable __sized_by(n) p,
                        size_t n) {
  if (n > 0 && p) fwrite(p, 1, n, f);
}

__unsafe static npdf_image *__bidi_indexable images_view(npdf_image *p,
                                                         size_t n) {
  return NPDF_VIEW(npdf_image *, p, n ? n : 1);
}

__unsafe static void destroy_images(npdf_image * _Owned _Nullable img,
                                    uint32_t n) {
  if (!img) return;
  npdf_image *__bidi_indexable iv = images_view(img, n);
  for (uint32_t i = 0; i < n; ++i) {
    npdf_image_destroy(&iv[i]);
  }
  free(img);
}

static int arg_int(const char *s) { return (int)strtol(s, NULL, 10); }

static double arg_double(const char *s) { return strtod(s, NULL); }

static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return 0; }
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
  fclose(f);
  free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int npdf_rag_cli_positive(const char *s, size_t *out);
int npdf_rag_cli_run(const char *_Nullable path,
                     const char *_Nullable format,
                     const char *_Nullable pages,
                     const char *_Nullable render_prefix,
                     size_t max_dimension, size_t chunk_characters,
                     size_t overlap_characters, int metadata_only, int chunks,
                     int detect_tables, int join_hyphens, int have_crop,
                     const double *_Nullable crop, const char *prog);

int main(int argc, char **argv) {
  int rag_active = 0;
  for (int i = 1; i < argc; ++i)
    if (!strcmp(argv[i], "--format") || !strcmp(argv[i], "--metadata") ||
        !strcmp(argv[i], "--chunks") || !strcmp(argv[i], "--pages") ||
        !strcmp(argv[i], "--render-pages"))
      rag_active = 1;
  if (rag_active) {
    const char *__null_terminated path = NULL;
    const char *__null_terminated format = "jsonl";
    const char *__null_terminated pages = NULL;
    const char *__null_terminated render_prefix = NULL;
    int metadata_only = 0, chunks = 0, detect_tables = 1, join_hyphens = 0;
    size_t max_dimension = 1536, chunk_characters = 2000;
    size_t overlap_characters = 200;
    double crop[4] = {0, 0, 0, 0};
    int have_crop = 0, ok = 1;
    for (int i = 1; i < argc && ok; ++i) {
      if (!strcmp(argv[i], "--render-pages") && i + 1 < argc)
        render_prefix = argv[++i];
      else if (!strcmp(argv[i], "--crop") && i + 1 < argc) {
        double c0 = 0, c1 = 0, c2 = 0, c3 = 0;
        char tail = 0;
        if (sscanf(argv[++i], "%lf,%lf,%lf,%lf%c", &c0, &c1, &c2, &c3,
                   &tail) != 4)
          ok = 0;
        else {
          crop[0] = c0;
          crop[1] = c1;
          crop[2] = c2;
          crop[3] = c3;
          have_crop = 1;
        }
      } else if (!strcmp(argv[i], "--max-dimension") && i + 1 < argc) {
        if (!npdf_rag_cli_positive(argv[++i], &max_dimension) ||
            !max_dimension || max_dimension > 65536)
          ok = 0;
      } else if (!strcmp(argv[i], "--metadata"))
        metadata_only = 1;
      else if (!strcmp(argv[i], "--chunks"))
        chunks = 1;
      else if (!strcmp(argv[i], "--no-tables"))
        detect_tables = 0;
      else if (!strcmp(argv[i], "--join-hyphens"))
        join_hyphens = 1;
      else if (!strcmp(argv[i], "--format") && i + 1 < argc)
        format = argv[++i];
      else if (!strcmp(argv[i], "--pages") && i + 1 < argc)
        pages = argv[++i];
      else if (!strcmp(argv[i], "--chunk-characters") && i + 1 < argc) {
        if (!npdf_rag_cli_positive(argv[++i], &chunk_characters)) ok = 0;
      } else if (!strcmp(argv[i], "--overlap") && i + 1 < argc) {
        if (!npdf_rag_cli_positive(argv[++i], &overlap_characters)) ok = 0;
      } else if (argv[i][0] == '-' || path)
        ok = 0;
      else
        path = argv[i];
    }
    if (!ok) {
      fprintf(stderr,
              "usage: %s [--format text|json|jsonl|markdown] [--pages 1,3-5] "
              "[--metadata|--chunks] [--chunk-characters 2000] [--overlap 200] "
              "[--no-tables] [--join-hyphens] [--render-pages output-prefix "
              "--max-dimension 1536 --crop x,y,width,height] file.pdf\n",
              argv[0]);
      return 2;
    }
    return npdf_rag_cli_run(path, format, pages, render_prefix, max_dimension,
                            chunk_characters, overlap_characters, metadata_only,
                            chunks, detect_tables, join_hyphens, have_crop,
                            crop, argv[0]);
  }
  int outline_mode = 0;
  int images_mode = 0;
  int render_mode = 0;
  const char *__null_terminated path = NULL;
  int page_arg = 2;
  if (argc >= 3 && strcmp(argv[1], "--outline") == 0) {
    outline_mode = 1;
    path = argv[2];
    page_arg = 3;
  } else if (argc >= 3 && strcmp(argv[1], "--images") == 0) {
    images_mode = 1;
    path = argv[2];
    page_arg = 3;
  } else if (argc >= 3 && strcmp(argv[1], "--render") == 0) {
    render_mode = 1;
    path = argv[2];
    page_arg = 3;
  } else if (argc >= 2) {
    path = argv[1];
    page_arg = 2;
  }
  if (!path) {
    fprintf(stderr, "usage: %s <file.pdf> [page ...] | --outline <file.pdf> "
                    "| --images <file.pdf> [page] [outdir] "
                    "| --render <file.pdf> [page] [scale] [out.ppm]\n",
            argv[0]);
    return 2;
  }

  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    free(_Take(data));
    return 1;
  }
  if (!data) {
    fprintf(stderr, "cannot open %s\n", path);
    free(_Take(data));
    return 1;
  }

  npdf_document_out _doc_out = {0};
  npdf_document *_Owned _Nullable doc = NULL;
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(data, size), size, &_doc_out);
  doc = _Take(_doc_out.doc);
  if (!opened) {
    char *_Owned _Nullable err = NULL;
    if (doc) err = npdf_document_last_error(doc);
    fprintf(stderr, "failed to open %s: %s\n", path,
            err ? err : "unknown");
    free(_Take(err));
    if (doc) npdf_document_close(doc);
    free(_Take(data));
    return 1;
  }
  if (!doc) {
    free(_Take(data));
    return 1;
  }

  if (npdf_document_is_encrypted(doc)) {
    fprintf(stderr, "%s is encrypted and requires decryption that is not "
                    "available\n", path);
    npdf_document_close(doc);
    free(_Take(data));
    return 1;
  }

  if (images_mode) {
    const char *__null_terminated outdir = ".";
    int page = -1; /* all pages */
    if (argc > page_arg) page = arg_int(argv[page_arg]) - 1;
    if (argc > page_arg + 1)
      outdir = argv[page_arg + 1];
    uint32_t page_count = npdf_document_page_count(doc);
    if (page >= 0 && (uint32_t)page >= page_count) {
      fprintf(stderr, "page out of range (1..%u)\n", page_count);
      npdf_document_close(doc);
      free(_Take(data));
      return 1;
    }
    uint32_t total = 0;
    uint32_t p0 = page >= 0 ? (uint32_t)page : 0;
    uint32_t p1 = page >= 0 ? (uint32_t)page + 1 : page_count;
    for (uint32_t p = p0; p < p1; ++p) {
      npdf_value page_dict;
      npdf_value_init(&page_dict);
      if (!npdf_document_get_page(doc, p, &page_dict)) {
        npdf_value_destroy(&page_dict);
        continue;
      }
      npdf_image *__single _Owned _Nullable imgs = NULL;
      uint32_t n = 0;
      if (npdf_page_collect_images(doc, &page_dict, &imgs, &n)) {
        if (imgs) {
          npdf_image *__bidi_indexable iv = images_view(imgs, n);
          for (uint32_t i = 0; i < n; ++i) {
            if (!iv[i].pixels || iv[i].pixel_size == 0) continue;
            char fname[512];
            snprintf(fname, sizeof(fname), "%s/page_%u_img%u.ppm", outdir,
                     p + 1, i);
            FILE *f = fopen(fname, "wb");
            if (f) {
              fprintf(f, "P6\n%u %u\n255\n", iv[i].width, iv[i].height);
              write_bytes(f, iv[i].pixels, iv[i].pixel_size);
              fclose(f);
              printf("wrote %s\n", fname);
              total++;
            }
          }
        }
      }
      if (imgs) destroy_images(_Take(imgs), n);
      npdf_value_destroy(&page_dict);
    }
    printf("%u image(s) written\n", total);
    npdf_document_close(doc);
    free(_Take(data));
    return 0;
  }

  if (render_mode) {
    int page = 0;
    double scale = 1.0;
    const char *__null_terminated outfile = "render.ppm";
    if (argc > page_arg) page = arg_int(argv[page_arg]) - 1;
    if (argc > page_arg + 1) scale = arg_double(argv[page_arg + 1]);
    if (argc > page_arg + 2)
      outfile = argv[page_arg + 2];
    if (scale <= 0) scale = 1.0;
    uint32_t page_count = npdf_document_page_count(doc);
    if (page < 0 || (uint32_t)page >= page_count) {
      fprintf(stderr, "page out of range (1..%u)\n", page_count);
      npdf_document_close(doc);
      free(_Take(data));
      return 1;
    }
    npdf_value page_dict;
    npdf_value_init(&page_dict);
    if (!npdf_document_get_page(doc, (uint32_t)page, &page_dict)) {
      fprintf(stderr, "cannot load page %d\n", page + 1);
      npdf_value_destroy(&page_dict);
      npdf_document_close(doc);
      free(_Take(data));
      return 1;
    }
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t w = 0, h = 0;
    size_t px_size = 0;
    if (npdf_page_render(doc, &page_dict, scale, &px, &w, &h, &px_size)) {
      FILE *f = fopen(outfile, "wb");
      if (f) {
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        if (px) write_bytes(f, npdf_bytes_view(px, px_size), px_size);
        fclose(f);
        printf("wrote %s (%ux%u)\n", outfile, w, h);
      } else {
        fprintf(stderr, "cannot write %s\n", outfile);
      }
    } else {
      fprintf(stderr, "render failed\n");
    }
    free(_Take(px));
    npdf_value_destroy(&page_dict);
    npdf_document_close(doc);
    free(_Take(data));
    return 0;
  }

  if (outline_mode) {
    uint32_t n = npdf_document_outline_count(doc);
    printf("%s: %u bookmarks\n", path, n);
    for (uint32_t i = 0; i < n; ++i) {
      npdf_outline_item item = {0};
      int got = npdf_document_get_outline(doc, i, &item);
      if (got) {
        for (uint32_t d = 0; d < item.depth; ++d) {
          printf("  ");
        }
        if (item.title) {
          const char *t = (const char *)__null_terminated_to_indexable(item.title);
          printf("%s", t);
        }
        if (item.dest_page != 0xFFFFFFFF) {
          printf("  [page %u]", item.dest_page + 1);
        }
        printf("\n");
      }
      npdf_outline_item_destroy(&item);
    }
    npdf_document_close(doc);
    free(_Take(data));
    return 0;
  }

  uint32_t page_count = npdf_document_page_count(doc);

  int rc = 0;
  if (argc > page_arg) {
    /* explicit page numbers (1-based) */
    for (int i = page_arg; i < argc; ++i) {
      int p = arg_int(argv[i]);
      if (p < 1 || (uint32_t)p > page_count) {
        fprintf(stderr, "page %d out of range (1..%u)\n", p, page_count);
        rc = 1;
        continue;
      }
      char *__single _Owned _Nullable text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, (uint32_t)(p - 1), &text, &len)) {
        fprintf(stderr, "failed to extract text from page %d\n", p);
        free(_Take(text));
        rc = 1;
        continue;
      }
      printf("--- page %d ---\n", p);
      if (text) write_bytes(stdout, npdf_bytes_view(text, len), len);
      printf("\n");
      free(_Take(text));
    }
  } else {
    for (uint32_t p = 0; p < page_count; ++p) {
      char *__single _Owned _Nullable text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, p, &text, &len)) {
        free(_Take(text));
        continue;
      }
      printf("--- page %u ---\n", p + 1);
      if (text) write_bytes(stdout, npdf_bytes_view(text, len), len);
      printf("\n");
      free(_Take(text));
    }
  }

  npdf_document_close(doc);
  free(_Take(data));
  return rc;
}
