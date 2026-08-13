/* SPDX-License-Identifier: Apache-2.0
 * npdf-image — Pure C11 image XObject extraction
 */
#include "npdf-image.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-content.h"
#include "npdf-safemath.h"

typedef enum {
  CS_DEVICE_GRAY = 1,
  CS_DEVICE_RGB = 3,
  CS_DEVICE_CMYK = 4,
  CS_INDEXED = 0
} npdf_cs_kind;

/* Growable list of decoded images. */
typedef struct {
  npdf_image *items;
  uint32_t count;
  uint32_t cap;
} npdf_image_list;

static void npdf_image_list_append(npdf_image_list *list, npdf_image *img) {
  if (list->count >= list->cap) {
    uint32_t nc = list->cap ? list->cap * 2 : 8;
    npdf_image *tmp =
        (npdf_image *)realloc(list->items, (size_t)nc * sizeof(npdf_image));
    if (!tmp) {
      return;
    }
    list->items = tmp;
    list->cap = nc;
  }
  list->items[list->count++] = *img;
}

/* ------------------------------------------------------------------ */
/* color space + bits -> RGB                                           */
/* ------------------------------------------------------------------ */

static int npdf_image_to_rgb(npdf_document *doc, const npdf_value *image_dict,
                             const uint8_t *raw, size_t raw_size,
                             npdf_image *out) {
  uint32_t width = out->width;
  uint32_t height = out->height;
  int bits = out->bits_per_component;

  const npdf_value *cs_v = npdf_value_dict_get_const(image_dict, "ColorSpace");
  npdf_cs_kind cs = CS_DEVICE_RGB;
  int components = 3;
  int is_indexed = 0;
  int indexed_hival = 255;
  const uint8_t *palette = NULL;
  size_t palette_size = 0;

  if (cs_v) {
    if (cs_v->kind == NPDF_VALUE_NAME) {
      const char *csn = npdf_value_name(cs_v);
      if (strcmp(csn, "DeviceGray") == 0 || strcmp(csn, "G") == 0) {
        cs = CS_DEVICE_GRAY;
        components = 1;
      } else if (strcmp(csn, "DeviceRGB") == 0 || strcmp(csn, "RGB") == 0) {
        cs = CS_DEVICE_RGB;
        components = 3;
      } else if (strcmp(csn, "DeviceCMYK") == 0 || strcmp(csn, "CMYK") == 0) {
        cs = CS_DEVICE_CMYK;
        components = 4;
      }
    } else if (cs_v->kind == NPDF_VALUE_ARRAY &&
               npdf_value_array_length(cs_v) > 0) {
      const npdf_value *first = npdf_value_array_get((npdf_value *)cs_v, 0);
      if (first && first->kind == NPDF_VALUE_NAME &&
          strcmp(npdf_value_name(first), "Indexed") == 0) {
        is_indexed = 1;
        cs = CS_INDEXED;
        components = 1;
        if (npdf_value_array_length(cs_v) >= 4) {
          const npdf_value *hival = npdf_value_array_get((npdf_value *)cs_v, 2);
          const npdf_value *lookup = npdf_value_array_get((npdf_value *)cs_v, 3);
          if (hival && hival->kind == NPDF_VALUE_NUMBER) {
            indexed_hival = (int)npdf_value_as_integer(hival);
          }
          if (lookup && lookup->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object lo = npdf_document_load_object(
                doc, lookup->as.ref.object_number, lookup->as.ref.generation);
            if (lo.success && lo.value.kind == NPDF_VALUE_STREAM) {
              npdf_decoded_stream dec = npdf_document_decode_stream(
                  doc, &lo.value, lookup->as.ref.object_number,
                  lookup->as.ref.generation);
              if (dec.success) {
                palette = dec.data;
                palette_size = dec.size;
                dec.data = NULL;
              }
              npdf_decoded_stream_destroy(&dec);
            }
            npdf_resolved_object_destroy(&lo);
          } else if (lookup && lookup->kind == NPDF_VALUE_STRING) {
            palette = npdf_value_string_data(lookup);
            palette_size = npdf_value_string_size(lookup);
          }
        }
      } else if (first && first->kind == NPDF_VALUE_NAME) {
        const char *csn = npdf_value_name(first);
        if (strcmp(csn, "CalGray") == 0) {
          cs = CS_DEVICE_GRAY;
          components = 1;
        } else if (strcmp(csn, "CalRGB") == 0) {
          cs = CS_DEVICE_RGB;
          components = 3;
        } else if (strcmp(csn, "Lab") == 0) {
          cs = CS_DEVICE_RGB;
          components = 3;
        } else if (strcmp(csn, "ICCBased") == 0 &&
                   npdf_value_array_length(cs_v) >= 2) {
          const npdf_value *iccp = npdf_value_array_get((npdf_value *)cs_v, 1);
          if (iccp && iccp->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object io = npdf_document_load_object(
                doc, iccp->as.ref.object_number, iccp->as.ref.generation);
            if (io.success && io.value.kind == NPDF_VALUE_DICT) {
              const npdf_value *n = npdf_value_dict_get_const(&io.value, "N");
              if (n && n->kind == NPDF_VALUE_NUMBER) {
                int nc = (int)npdf_value_as_integer(n);
                if (nc == 1) { cs = CS_DEVICE_GRAY; components = 1; }
                else if (nc == 4) { cs = CS_DEVICE_CMYK; components = 4; }
                else { cs = CS_DEVICE_RGB; components = 3; }
              }
            }
            npdf_resolved_object_destroy(&io);
          }
        }
      }
    }
  }

  if (bits <= 0 || bits > 16) {
    return 0;
  }

  /* /Decode array: default [0,1] per component. */
  double decode_lo[4] = {0, 0, 0, 0};
  double decode_hi[4] = {1, 1, 1, 1};
  int decode_count = is_indexed ? 1 : components;
  const npdf_value *decode_v = npdf_value_dict_get_const(image_dict, "Decode");
  if (decode_v && decode_v->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(decode_v);
    for (size_t i = 0; i + 1 < n && i < 8; i += 2) {
      const npdf_value *lo = npdf_value_array_get((npdf_value *)decode_v, i);
      const npdf_value *hi = npdf_value_array_get((npdf_value *)decode_v, i + 1);
      if (lo && hi && lo->kind == NPDF_VALUE_NUMBER &&
          hi->kind == NPDF_VALUE_NUMBER) {
        decode_lo[i / 2] = npdf_value_as_real(lo);
        decode_hi[i / 2] = npdf_value_as_real(hi);
      }
    }
  }

  size_t samples;
  size_t out_size;
  if (!npdf_size_mul((size_t)width, (size_t)height, &samples) ||
      samples == 0 || samples > 100000000UL ||
      !npdf_size_mul3(samples, 3, 1, &out_size)) {
    return 0;
  }
  uint8_t *rgb = (uint8_t *)malloc(out_size);
  if (!rgb) {
    return 0;
  }

  if (is_indexed) {
    for (size_t i = 0; i < samples; ++i) {
      int idx = (i < raw_size) ? raw[i] : 0;
      if (idx > indexed_hival) idx = indexed_hival;
      size_t off = (size_t)idx * 3;
      uint8_t r = 0, g = 0, b = 0;
      if (off + 2 < palette_size) {
        r = palette[off];
        g = palette[off + 1];
        b = palette[off + 2];
      }
      rgb[i * 3] = r;
      rgb[i * 3 + 1] = g;
      rgb[i * 3 + 2] = b;
    }
  } else if (bits == 8) {
    if (raw_size < samples * (size_t)components) {
      free(rgb);
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      double c[4];
      for (int k = 0; k < components; ++k) {
        double v = raw[i * (size_t)components + k];
        c[k] = decode_lo[k] + v * (decode_hi[k] - decode_lo[k]) / 255.0;
      }
      uint8_t r, g, b;
      if (cs == CS_DEVICE_GRAY) {
        r = g = b = (uint8_t)(c[0] * 255.0 + 0.5);
      } else if (cs == CS_DEVICE_CMYK) {
        double kk = c[3];
        r = (uint8_t)(255.0 * (1.0 - c[0]) * (1.0 - kk) + 0.5);
        g = (uint8_t)(255.0 * (1.0 - c[1]) * (1.0 - kk) + 0.5);
        b = (uint8_t)(255.0 * (1.0 - c[2]) * (1.0 - kk) + 0.5);
      } else {
        r = (uint8_t)(c[0] * 255.0 + 0.5);
        g = (uint8_t)(c[1] * 255.0 + 0.5);
        b = (uint8_t)(c[2] * 255.0 + 0.5);
      }
      rgb[i * 3] = r;
      rgb[i * 3 + 1] = g;
      rgb[i * 3 + 2] = b;
    }
  } else if (bits == 1) {
    if (raw_size < (samples + 7) / 8) {
      free(rgb);
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      int bit = (raw[i / 8] >> (7 - (i % 8))) & 1;
      double v = bit ? 1.0 : 0.0;
      double c0 = decode_lo[0] + v * (decode_hi[0] - decode_lo[0]);
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  } else if (bits == 16) {
    /* 16-bit big-endian single-component samples. */
    if (raw_size < samples * 2) {
      free(rgb);
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      int sample = (raw[i * 2] << 8) | raw[i * 2 + 1];
      double v = sample / 65535.0;
      double c0 = decode_lo[0] + v * (decode_hi[0] - decode_lo[0]);
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  } else {
    /* 2/4 bits: packed single-component samples */
    if (bits != 2 && bits != 4) {
      /* Unsupported bit depth; fail closed instead of decoding garbage. */
      free(rgb);
      return 0;
    }
    int samples_per_byte = 8 / bits;
    for (size_t i = 0; i < samples; ++i) {
      size_t byte = i / samples_per_byte;
      if (byte >= raw_size) break;
      int shift = 8 - bits * ((int)(i % samples_per_byte) + 1);
      int sample = (raw[byte] >> shift) & ((1 << bits) - 1);
      double v = sample / (double)((1 << bits) - 1);
      double c0 = decode_lo[0] + v * (decode_hi[0] - decode_lo[0]);
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  }

  out->pixels = rgb;
  out->pixel_size = out_size;
  (void)decode_count;
  if (is_indexed && palette) {
    /* palette was owned (decoded stream); free it */
    free((void *)palette);
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* XObject resolution (following Do through content streams)           */
/* ------------------------------------------------------------------ */

static int npdf_image_decode(npdf_document *doc, const npdf_value *resolved,
                             npdf_image *out) {
  memset(out, 0, sizeof(*out));
  /* XObject values are streams; the attributes live in the stream dict. */
  const npdf_value *dict = resolved;
  if (resolved->kind == NPDF_VALUE_STREAM) {
    dict = npdf_value_stream_dict((npdf_value *)resolved);
  }
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  const npdf_value *w = npdf_value_dict_get_const(dict, "Width");
  const npdf_value *h = npdf_value_dict_get_const(dict, "Height");
  const npdf_value *bpc = npdf_value_dict_get_const(dict, "BitsPerComponent");
  if (!w || !h || w->kind != NPDF_VALUE_NUMBER || h->kind != NPDF_VALUE_NUMBER) {
    return 0;
  }
  out->width = (uint32_t)npdf_value_as_integer(w);
  out->height = (uint32_t)npdf_value_as_integer(h);
  out->bits_per_component =
      bpc && bpc->kind == NPDF_VALUE_NUMBER ? (int)npdf_value_as_integer(bpc)
                                           : 8;
  const npdf_value *cs = npdf_value_dict_get_const(dict, "ColorSpace");
  if (cs && cs->kind == NPDF_VALUE_NAME) {
    out->colorspace = (char *)malloc(strlen(npdf_value_name(cs)) + 1);
    if (out->colorspace) strcpy(out->colorspace, npdf_value_name(cs));
  } else if (cs && cs->kind == NPDF_VALUE_ARRAY) {
    out->colorspace = (char *)malloc(8);
    if (out->colorspace) strcpy(out->colorspace, "Array");
  }
  if (resolved->kind != NPDF_VALUE_STREAM) {
    npdf_image_destroy(out);
    return 0;
  }
  npdf_decoded_stream dec = npdf_document_decode_stream(doc, resolved, 0, 0);
  int ok = 0;
  if (dec.success && dec.size > 0) {
    ok = npdf_image_to_rgb(doc, dict, dec.data, dec.size, out);
  }
  npdf_decoded_stream_destroy(&dec);
  if (!ok) {
    npdf_image_destroy(out);
  }
  return ok;
}

/* Decode the raw bytes of a stream XObject (image or form). */
static int npdf_xobject_stream_data(npdf_document *doc, const npdf_value *xo,
                                    uint8_t **out_data, size_t *out_size) {
  *out_data = NULL;
  *out_size = 0;
  if (!xo || xo->kind != NPDF_VALUE_STREAM) {
    return 0;
  }
  npdf_decoded_stream dec = npdf_document_decode_stream(doc, xo, 0, 0);
  if (!dec.success || dec.size == 0) {
    npdf_decoded_stream_destroy(&dec);
    return 0;
  }
  *out_data = dec.data;
  *out_size = dec.size;
  dec.data = NULL;
  npdf_decoded_stream_destroy(&dec);
  return 1;
}

static void npdf_collect_content_images(npdf_document *doc,
                                        const uint8_t *content,
                                        size_t content_size,
                                        const npdf_value *resources,
                                        npdf_image_list *list, int depth);

/* Resolve an XObject by name in `resources` (or an inherited chain). */
static int npdf_resolve_xobject(npdf_document *doc, const npdf_value *resources,
                                const char *name, npdf_value *out) {
  npdf_value_init(out);
  if (!resources || resources->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  const npdf_value *xo = npdf_value_dict_get_const(resources, "XObject");
  if (!xo) {
    return 0;
  }
  npdf_value xo_dict;
  npdf_value_init(&xo_dict);
  if (xo->kind == NPDF_VALUE_DICT) {
    npdf_value_copy(&xo_dict, xo);
  } else if (xo->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        doc, xo->as.ref.object_number, xo->as.ref.generation);
    if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
      npdf_value_move(&xo_dict, &ro.value);
    }
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_destroy(&xo_dict);
    return 0;
  }
  const npdf_value *entry = npdf_value_dict_get_const(&xo_dict, name);
  int ok = 0;
  if (entry) {
    if (entry->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro = npdf_document_load_object(
          doc, entry->as.ref.object_number, entry->as.ref.generation);
      if (ro.success) {
        npdf_value_move(out, &ro.value);
        ok = 1;
      }
      npdf_resolved_object_destroy(&ro);
    } else {
      npdf_value_copy(out, entry);
      ok = 1;
    }
  }
  npdf_value_destroy(&xo_dict);
  return ok;
}

static void npdf_handle_xobject_draw(npdf_document *doc, const char *name,
                                     const npdf_value *resources,
                                     npdf_image_list *list, int depth) {
  if (depth > 8 || !name || !name[0]) {
    return;
  }
  npdf_value xo;
  if (!npdf_resolve_xobject(doc, resources, name, &xo)) {
    return;
  }
  const npdf_value *dict = &xo;
  if (xo.kind == NPDF_VALUE_STREAM) {
    dict = npdf_value_stream_dict(&xo);
  }
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&xo);
    return;
  }
  const npdf_value *sub = npdf_value_dict_get_const(dict, "Subtype");
  if (sub && sub->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(sub), "Image") == 0) {
    npdf_image img;
    if (npdf_image_decode(doc, &xo, &img)) {
      npdf_image_list_append(list, &img);
    }
  } else if (sub && sub->kind == NPDF_VALUE_NAME &&
             strcmp(npdf_value_name(sub), "Form") == 0) {
    /* recurse into the form's content with its (possibly inherited) resources */
    uint8_t *form_data = NULL;
    size_t form_size = 0;
    if (npdf_xobject_stream_data(doc, &xo, &form_data, &form_size)) {
      const npdf_value *form_res = npdf_value_dict_get_const(dict, "Resources");
      const npdf_value *active_res = resources;
      if (form_res && form_res->kind == NPDF_VALUE_DICT) {
        active_res = form_res;
      }
      npdf_collect_content_images(doc, form_data, form_size, active_res, list,
                                  depth + 1);
      free(form_data);
    }
  }
  npdf_value_destroy(&xo);
}

static void npdf_collect_content_images(npdf_document *doc,
                                        const uint8_t *content,
                                        size_t content_size,
                                        const npdf_value *resources,
                                        npdf_image_list *list, int depth) {
  if (depth > 8 || !content) {
    return;
  }
  npdf_parser p;
  npdf_parser_init(&p, content, content_size);
  char pending_xobj[64] = "";
  for (;;) {
    npdf_content_token tok;
    if (!npdf_content_next(&p, &tok)) {
      break;
    }
    if (tok.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&tok);
      break;
    }
    if (tok.kind == NPDF_CTOK_NAME && tok.name) {
      strncpy(pending_xobj, tok.name, sizeof(pending_xobj) - 1);
      pending_xobj[sizeof(pending_xobj) - 1] = '\0';
    } else if (tok.kind == NPDF_CTOK_OPERATOR && tok.op_len == 2 &&
               memcmp(tok.op, "Do", 2) == 0) {
      if (pending_xobj[0]) {
        npdf_handle_xobject_draw(doc, pending_xobj, resources, list, depth);
      }
    }
    npdf_content_token_destroy(&tok);
  }
}

/* Resolve a page's /Resources into `out` (owned), handling a direct or
 * indirect /Resources and /Parent inheritance up the page tree. */
static int npdf_page_resources_owned(npdf_document *doc,
                                     const npdf_value *page_dict,
                                     npdf_value *out) {
  npdf_value_init(out);
  npdf_value parents[16];
  int parent_count = 0;
  const npdf_value *page = page_dict;
  int depth = 0;
  while (depth++ < 16) {
    const npdf_value *res = npdf_value_dict_get_const(page, "Resources");
    if (res) {
      if (res->kind == NPDF_VALUE_DICT) {
        npdf_value_copy(out, res);
        break;
      }
      if (res->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object ro = npdf_document_load_object(
            doc, res->as.ref.object_number, res->as.ref.generation);
        if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
          npdf_value_move(out, &ro.value);
        }
        npdf_resolved_object_destroy(&ro);
        break;
      }
    }
    /* inherit via /Parent */
    const npdf_value *parent = npdf_value_dict_get_const(page, "Parent");
    if (!parent || parent->kind != NPDF_VALUE_REFERENCE) {
      break;
    }
    npdf_resolved_object po = npdf_document_load_object(
        doc, parent->as.ref.object_number, parent->as.ref.generation);
    if (!po.success || po.value.kind != NPDF_VALUE_DICT) {
      npdf_resolved_object_destroy(&po);
      break;
    }
    if (parent_count >= 16) {
      npdf_resolved_object_destroy(&po);
      break;
    }
    npdf_value_move(&parents[parent_count], &po.value);
    npdf_resolved_object_destroy(&po);
    page = &parents[parent_count];
    parent_count++;
  }
  for (int i = 0; i < parent_count; ++i) {
    npdf_value_destroy(&parents[i]);
  }
  return out->kind == NPDF_VALUE_DICT;
}

int npdf_page_collect_images(npdf_document *doc, const npdf_value *page_dict,
                             npdf_image **out, uint32_t *count) {
  *out = NULL;
  *count = 0;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  npdf_value resources_owned;
  npdf_page_resources_owned(doc, page_dict, &resources_owned);
  const npdf_value *resources =
      resources_owned.kind == NPDF_VALUE_DICT ? &resources_owned : NULL;

  npdf_image_list list;
  memset(&list, 0, sizeof(list));

  /* Process each content stream (single, array, or indirect). */
  const npdf_value *contents = npdf_value_dict_get_const(page_dict, "Contents");
  if (contents) {
    if (contents->kind == NPDF_VALUE_STREAM) {
      uint8_t *data = NULL;
      size_t size = 0;
      if (npdf_xobject_stream_data(doc, contents, &data, &size)) {
        npdf_collect_content_images(doc, data, size, resources, &list, 0);
        free(data);
      }
    } else if (contents->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(contents);
      for (size_t i = 0; i < n; ++i) {
        const npdf_value *item = npdf_value_array_get((npdf_value *)contents, i);
        if (!item) continue;
        npdf_value cs;
        npdf_value_init(&cs);
        if (item->kind == NPDF_VALUE_REFERENCE) {
          npdf_resolved_object ro = npdf_document_load_object(
              doc, item->as.ref.object_number, item->as.ref.generation);
          if (ro.success) npdf_value_move(&cs, &ro.value);
          npdf_resolved_object_destroy(&ro);
        } else {
          npdf_value_copy(&cs, item);
        }
        if (cs.kind == NPDF_VALUE_STREAM) {
          uint8_t *data = NULL;
          size_t size = 0;
          if (npdf_xobject_stream_data(doc, &cs, &data, &size)) {
            npdf_collect_content_images(doc, data, size, resources, &list, 0);
            free(data);
          }
        }
        npdf_value_destroy(&cs);
      }
    } else if (contents->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro = npdf_document_load_object(
          doc, contents->as.ref.object_number, contents->as.ref.generation);
      if (ro.success && ro.value.kind == NPDF_VALUE_STREAM) {
        uint8_t *data = NULL;
        size_t size = 0;
        if (npdf_xobject_stream_data(doc, &ro.value, &data, &size)) {
          npdf_collect_content_images(doc, data, size, resources, &list, 0);
          free(data);
        }
      }
      npdf_resolved_object_destroy(&ro);
    }
  }

  /* strip images that failed to decode (they hold no pixels) */
  uint32_t keep = 0;
  for (uint32_t i = 0; i < list.count; ++i) {
    if (list.items[i].pixels && list.items[i].pixel_size > 0) {
      if (keep != i) {
        list.items[keep] = list.items[i];
      }
      keep++;
    } else {
      npdf_image_destroy(&list.items[i]);
    }
  }
  list.count = keep;
  *out = list.items;
  *count = list.count;
  npdf_value_destroy(&resources_owned);
  return 1;
}

void npdf_image_destroy(npdf_image *img) {
  if (!img) {
    return;
  }
  free(img->colorspace);
  free(img->pixels);
  memset(img, 0, sizeof(*img));
}
