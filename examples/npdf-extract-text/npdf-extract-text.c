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

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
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
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int npdf_rag_cli(int argc, char **argv);

int main(int argc, char **argv) {
  int rag_result = npdf_rag_cli(argc, argv);
  if (rag_result != -2) return rag_result;
  int outline_mode = 0;
  int images_mode = 0;
  int render_mode = 0;
  const char *path = NULL;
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

  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }

  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &doc)) {
    fprintf(stderr, "failed to open %s: %s\n", path,
            npdf_document_last_error((const npdf_document *)doc) ? npdf_document_last_error((const npdf_document *)doc) : "unknown");
    free(data);
    return 1;
  }

  if (npdf_document_is_encrypted(doc)) {
    fprintf(stderr, "%s is encrypted and requires decryption that is not "
                    "available\n", path);
    npdf_document_close(doc);
    free(data);
    return 1;
  }

  if (images_mode) {
    const char *outdir = ".";
    int page = -1; /* all pages */
    if (argc > page_arg) page = atoi(argv[page_arg]) - 1;
    if (argc > page_arg + 1) outdir = argv[page_arg + 1];
    uint32_t page_count = npdf_document_page_count(doc);
    if (page >= 0 && (uint32_t)page >= page_count) {
      fprintf(stderr, "page out of range (1..%u)\n", page_count);
      npdf_document_close(doc);
      free(data);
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
      npdf_image *imgs = NULL;
      uint32_t n = 0;
      if (npdf_page_collect_images(doc, &page_dict, &imgs, &n)) {
        for (uint32_t i = 0; i < n; ++i) {
          if (!imgs[i].pixels || imgs[i].pixel_size == 0) continue;
          char fname[512];
          snprintf(fname, sizeof(fname), "%s/page_%u_img%u.ppm", outdir, p + 1,
                   i);
          FILE *f = fopen(fname, "wb");
          if (f) {
            fprintf(f, "P6\n%u %u\n255\n", imgs[i].width, imgs[i].height);
            fwrite(imgs[i].pixels, 1, imgs[i].pixel_size, f);
            fclose(f);
            printf("wrote %s\n", fname);
            total++;
          }
        }
        for (uint32_t i = 0; i < n; ++i) {
          npdf_image_destroy(&imgs[i]);
        }
        free(imgs);
      }
      npdf_value_destroy(&page_dict);
    }
    printf("%u image(s) written\n", total);
    npdf_document_close(doc);
    free(data);
    return 0;
  }

  if (render_mode) {
    int page = 0;
    double scale = 1.0;
    const char *outfile = "render.ppm";
    if (argc > page_arg) page = atoi(argv[page_arg]) - 1;
    if (argc > page_arg + 1) scale = atof(argv[page_arg + 1]);
    if (argc > page_arg + 2) outfile = argv[page_arg + 2];
    if (scale <= 0) scale = 1.0;
    uint32_t page_count = npdf_document_page_count(doc);
    if (page < 0 || (uint32_t)page >= page_count) {
      fprintf(stderr, "page out of range (1..%u)\n", page_count);
      npdf_document_close(doc);
      free(data);
      return 1;
    }
    npdf_value page_dict;
    npdf_value_init(&page_dict);
    if (!npdf_document_get_page(doc, (uint32_t)page, &page_dict)) {
      fprintf(stderr, "cannot load page %d\n", page + 1);
      npdf_value_destroy(&page_dict);
      npdf_document_close(doc);
      free(data);
      return 1;
    }
    uint8_t *px = NULL;
    uint32_t w = 0, h = 0;
    size_t px_size = 0;
    if (npdf_page_render(doc, &page_dict, scale, &px, &w, &h, &px_size)) {
      FILE *f = fopen(outfile, "wb");
      if (f) {
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        fwrite(px, 1, px_size, f);
        fclose(f);
        printf("wrote %s (%ux%u)\n", outfile, w, h);
      } else {
        fprintf(stderr, "cannot write %s\n", outfile);
      }
      free(px);
    } else {
      fprintf(stderr, "render failed\n");
    }
    npdf_value_destroy(&page_dict);
    npdf_document_close(doc);
    free(data);
    return 0;
  }

  if (outline_mode) {
    uint32_t n = npdf_document_outline_count(doc);
    printf("%s: %u bookmarks\n", path, n);
    for (uint32_t i = 0; i < n; ++i) {
      npdf_outline_item item;
      if (!npdf_document_get_outline(doc, i, &item)) {
        continue;
      }
      for (uint32_t d = 0; d < item.depth; ++d) {
        printf("  ");
      }
      printf("%s", item.title ? (char *)item.title : "");
      if (item.dest_page != 0xFFFFFFFF) {
        printf("  [page %u]", item.dest_page + 1);
      }
      printf("\n");
      npdf_outline_item_destroy(&item);
    }
    npdf_document_close(doc);
    free(data);
    return 0;
  }

  uint32_t page_count = npdf_document_page_count(doc);

  int rc = 0;
  if (argc > page_arg) {
    /* explicit page numbers (1-based) */
    for (int i = page_arg; i < argc; ++i) {
      int p = atoi(argv[i]);
      if (p < 1 || (uint32_t)p > page_count) {
        fprintf(stderr, "page %d out of range (1..%u)\n", p, page_count);
        rc = 1;
        continue;
      }
      char *text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, (uint32_t)(p - 1), &text, &len)) {
        fprintf(stderr, "failed to extract text from page %d\n", p);
        rc = 1;
        continue;
      }
      printf("--- page %d ---\n", p);
      fwrite(text ? text : "", 1, len, stdout);
      printf("\n");
      free(text);
    }
  } else {
    for (uint32_t p = 0; p < page_count; ++p) {
      char *text = NULL;
      size_t len = 0;
      if (!npdf_document_extract_page_text(doc, p, &text, &len)) {
        continue;
      }
      printf("--- page %u ---\n", p + 1);
      fwrite(text ? text : "", 1, len, stdout);
      printf("\n");
      free(text);
    }
  }

  npdf_document_close(doc);
  free(data);
  return rc;
}
