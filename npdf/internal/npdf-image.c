/* SPDX-License-Identifier: Apache-2.0
 * npdf-image — Pure C11 image XObject extraction
 */
#include "npdf-image.h"

#include <stdlib.h>
#include <string.h>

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

  size_t samples = (size_t)width * (size_t)height;
  if (samples == 0 || samples > 100000000UL) {
    return 0;
  }
  size_t out_size = samples * 3;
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
  } else {
    /* 2/4/16 bits: packed single-component samples */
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
/* XObject resolution (recursive through Form XObjects)                */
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

static void npdf_collect_images_from_resources(npdf_document *doc,
                                               const npdf_value *resources,
                                               npdf_image_list *list,
                                               int depth) {
  if (depth > 8 || !resources || resources->kind != NPDF_VALUE_DICT) {
    return;
  }
  const npdf_value *xo = npdf_value_dict_get_const(resources, "XObject");
  if (!xo) {
    return;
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
    return;
  }

  const npdf_dict_entry *entries = npdf_value_dict_entries(&xo_dict);
  size_t n = npdf_value_dict_length(&xo_dict);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *obj = &entries[i].value;
    npdf_value resolved;
    npdf_value_init(&resolved);
    if (obj->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object ro = npdf_document_load_object(
          doc, obj->as.ref.object_number, obj->as.ref.generation);
      if (ro.success) npdf_value_move(&resolved, &ro.value);
      npdf_resolved_object_destroy(&ro);
    } else {
      npdf_value_copy(&resolved, obj);
    }
    const npdf_value *dict = &resolved;
    if (resolved.kind == NPDF_VALUE_STREAM) {
      dict = npdf_value_stream_dict(&resolved);
    }
    if (!dict || dict->kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&resolved);
      continue;
    }
    const npdf_value *sub = npdf_value_dict_get_const(dict, "Subtype");
    if (sub && sub->kind == NPDF_VALUE_NAME &&
        strcmp(npdf_value_name(sub), "Image") == 0) {
      npdf_image img;
      if (npdf_image_decode(doc, &resolved, &img)) {
        npdf_image_list_append(list, &img);
      }
    } else {
      /* Form (or unknown) XObject: recurse into its /Resources. */
      const npdf_value *form_res = npdf_value_dict_get_const(dict, "Resources");
      if (form_res) {
        npdf_collect_images_from_resources(doc, form_res, list, depth + 1);
      }
    }
    npdf_value_destroy(&resolved);
  }
  npdf_value_destroy(&xo_dict);
}

int npdf_page_collect_images(npdf_document *doc, const npdf_value *page_dict,
                             npdf_image **out, uint32_t *count) {
  *out = NULL;
  *count = 0;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  const npdf_value *res = npdf_value_dict_get_const(page_dict, "Resources");
  npdf_image_list list;
  memset(&list, 0, sizeof(list));
  npdf_collect_images_from_resources(doc, res, &list, 0);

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
