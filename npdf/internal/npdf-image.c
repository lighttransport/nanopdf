/* SPDX-License-Identifier: Apache-2.0
 * npdf-image — Pure C11 image XObject extraction
 */
#include "npdf-image.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-color-profile.h"
#include "npdf-color.h"
#include "npdf-content.h"
#include "npdf-jpx-samples.h"
#include "npdf-text-util.h"
#include "npdf-safemath.h"

static void copy_cstr(char *dst, size_t cap, const char *_Nullable __null_terminated src) {
  if (!dst || cap == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  size_t n = strlen(src);
  if (n >= cap) n = cap - 1;
  const char *__bidi_indexable s = __null_terminated_to_indexable(src);
  char *__bidi_indexable d = npdf_mut_chars_view(dst, cap);
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
  d[n] = '\0';
}

typedef enum {
  CS_DEVICE_GRAY = 1,
  CS_DEVICE_RGB = 3,
  CS_DEVICE_CMYK = 4,
  CS_INDEXED = 0
} image_cs_kind;

/* Growable list of decoded images. Each element is owned separately so the
 * array can grow without moving an owning struct. */
typedef struct {
  npdf_image *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(cap) items;
  uint32_t count;
  uint32_t cap;
} npdf_image_list;

static void npdf_image_list_append(npdf_image_list *list, npdf_image *img) {
  if (list->count >= list->cap) {
    if (list->cap > UINT32_MAX / 2) return;
    uint32_t nc = list->cap ? list->cap * 2 : 8;
    npdf_image *_Owned _Nullable *_Owned _Nullable tmp = calloc(nc, sizeof(*tmp));
    if (!tmp) return;
    if (list->items) {
      for (uint32_t i = 0; i < list->count; ++i) tmp[i] = _Take(list->items[i]);
      free(_Take(list->items));
    }
    _Set(list->items, list->cap, tmp, nc);
  }
  if (!list->items) return;
  npdf_image *_Owned _Nullable slot = calloc(1, sizeof(*slot));
  if (!slot) return;
  slot->width = img->width;
  slot->height = img->height;
  slot->bits_per_component = img->bits_per_component;
  npdf_memcpy_bytes(slot->colorspace, img->colorspace, sizeof(slot->colorspace));
  free(_Take(slot->pixels));
  uint8_t *_Owned _Nullable px = _Take(img->pixels);
  _Set(slot->pixels, slot->pixel_size, px, img->pixel_size);
  list->items[list->count++] = _Take(slot);
}

static int npdf_op_eq(const char *_Nullable __null_terminated op, size_t len,
                              const char *__counted_by(litlen) lit, size_t litlen) {
  if (!op || len != litlen) return 0;
  const char *__bidi_indexable o = __null_terminated_to_indexable(op);
  for (size_t i = 0; i < len; ++i) {
    if (o[i] != lit[i]) return 0;
  }
  return 1;
}

static const char *__null_terminated npdf_name_cstr(const npdf_value *v) {
  const char *n = npdf_value_name(v);
  return n ? n : "";
}

/* ------------------------------------------------------------------ */
/* color space + bits -> RGB                                           */
/* ------------------------------------------------------------------ */

/* A /Decode range may lead outside 0..1. */
static double npdf_unit(double v) { return v > 0.0 ? (v < 1.0 ? v : 1.0) : 0.0; }

/* jpx_channels > 0: the data came from JPXDecode, which yields 8-bit samples
 * with that many interleaved channels regardless of /BitsPerComponent; with
 * no /ColorSpace the space follows from the channel count (PDF 7.4.9), and
 * channels beyond the colour space (alpha) are skipped. */
static int npdf_image_to_rgb(npdf_document *doc, const npdf_value *image_dict,
                             const uint8_t *__counted_by(raw_size) raw, size_t raw_size,
                             int jpx_channels, npdf_image *out) {
  uint32_t width = out->width;
  uint32_t height = out->height;
  int bits = jpx_channels > 0 ? 8 : out->bits_per_component;

  const npdf_value *cs_v = npdf_value_dict_get_const(image_dict, "ColorSpace");
  image_cs_kind cs = CS_DEVICE_RGB;
  const npdf_color_profile *_Nullable _Unchecked profile = NULL;
  int components = 3;
  int is_indexed = 0;
  int indexed_hival = 255;
  uint8_t *_Owned _Nullable palette_owned = NULL; /* owned palette bytes */
  size_t palette_size = 0;

  if (cs_v) {
    if (cs_v->kind == NPDF_VALUE_NAME) {
      const char *csn = npdf_name_cstr(cs_v);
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
      const npdf_value *first = npdf_value_array_get_const(cs_v, 0);
      if (first && first->kind == NPDF_VALUE_NAME &&
          strcmp(npdf_name_cstr(first), "Indexed") == 0) {
        is_indexed = 1;
        cs = CS_INDEXED;
        components = 1;
        if (npdf_value_array_length(cs_v) >= 4) {
          const npdf_value *hival = npdf_value_array_get_const(cs_v, 2);
          const npdf_value *lookup = npdf_value_array_get_const(cs_v, 3);
          if (hival && hival->kind == NPDF_VALUE_NUMBER) {
            indexed_hival = (int)npdf_value_as_integer(hival);
          }
          if (lookup && lookup->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object lo;
            npdf_document_load_object(
                doc, lookup->ref.object_number, lookup->ref.generation, &lo);
            if (lo.success && lo.value.kind == NPDF_VALUE_STREAM) {
              npdf_decoded_stream dec;
              npdf_document_decode_stream(
                  doc, &lo.value, lookup->ref.object_number,
                  lookup->ref.generation, &dec);
              if (dec.success) {
                palette_size = dec.size;
                palette_owned = _Take(dec.data);
              }
              npdf_decoded_stream_destroy(&dec);
            }
            npdf_resolved_object_destroy(&lo);
          } else if (lookup && lookup->kind == NPDF_VALUE_STRING) {
            palette_size = npdf_value_string_size(lookup);
            if (palette_size) {
              palette_owned = malloc(palette_size);
              if (palette_owned) {
                memcpy(palette_owned,
                       npdf_bytes_view(npdf_value_string_data(lookup), palette_size),
                       palette_size);
              } else {
                palette_size = 0;
              }
            }
          }
        }
      } else if (first && first->kind == NPDF_VALUE_NAME) {
        const char *csn = npdf_name_cstr(first);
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
          const npdf_value *iccp = npdf_value_array_get_const(cs_v, 1);
          if (iccp && iccp->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object io;
            npdf_document_load_object(
                doc, iccp->ref.object_number, iccp->ref.generation, &io);
            if (io.success && io.value.kind == NPDF_VALUE_STREAM) {
              const npdf_value *icc = npdf_value_stream_dict_const(&io.value);
              const npdf_value *n = icc ? npdf_value_dict_get_const(icc, "N") : NULL;
              if (n && n->kind == NPDF_VALUE_NUMBER) {
                int nc = (int)npdf_value_as_integer(n);
                if (nc == 1) { cs = CS_DEVICE_GRAY; components = 1; }
                else if (nc == 4) { cs = CS_DEVICE_CMYK; components = 4; }
                else { cs = CS_DEVICE_RGB; components = 3; }
                profile = npdf_document_color_profile(doc, &io.value, components);
              }
            }
            npdf_resolved_object_destroy(&io);
          }
        }
      }
    }
  }

  int alpha_mode = npdf_jpx_alpha_mode(image_dict, jpx_channels);
  if (!cs_v && jpx_channels > 0) {
    if (jpx_channels - (alpha_mode != 0) >= 4) {
      cs = CS_DEVICE_CMYK;
      components = 4;
    } else if (jpx_channels <= 2) {
      cs = CS_DEVICE_GRAY;
      components = 1;
    } else {
      cs = CS_DEVICE_RGB;
      components = 3;
    }
  }
  /* Bytes per pixel in the 8-bit data (JPX may carry extra channels). */
  int stride = jpx_channels > components && !is_indexed ? jpx_channels : components;
  const uint8_t *__bidi_indexable palette =
      palette_owned && palette_size ? npdf_bytes_view(palette_owned, palette_size) : NULL;

  if (bits <= 0 || bits > 16) {
    free(_Take(palette_owned));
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
      const npdf_value *lo = npdf_value_array_get_const(decode_v, i);
      const npdf_value *hi = npdf_value_array_get_const(decode_v, i + 1);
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
    free(_Take(palette_owned));
    return 0;
  }
  uint8_t *_Owned _Nullable rgb_owner = (uint8_t *)malloc(out_size);
  if (!rgb_owner) {
    free(_Take(palette_owned));
    return 0;
  }
  uint8_t *__bidi_indexable rgb = NULL;
  rgb = npdf_mut_bytes_view(rgb_owner, out_size);

  if (is_indexed) {
    /* Indexed samples are packed high bit first, with byte-aligned rows. */
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8) {
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    size_t per_byte = 8u / (unsigned)bits;
    size_t row = ((size_t)width + per_byte - 1) / per_byte;
    if (raw_size < row * height) {
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      size_t x = i % width;
      unsigned shift = (unsigned)((per_byte - 1 - x % per_byte) * bits);
      int idx = (raw[(i / width) * row + x / per_byte] >> shift) & ((1 << bits) - 1);
      if (idx > indexed_hival) idx = indexed_hival;
      size_t off = (size_t)idx * 3;
      uint8_t r = 0, g = 0, b = 0;
      if (palette && off + 2 < palette_size) {
        r = palette[off];
        g = palette[off + 1];
        b = palette[off + 2];
      }
      rgb[i * 3] = r;
      rgb[i * 3 + 1] = g;
      rgb[i * 3 + 2] = b;
    }
  } else if (bits == 8) {
    if (raw_size < samples * (size_t)stride) {
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      double c[4];
      for (int k = 0; k < components; ++k) {
        uint8_t v = raw[i * (size_t)stride + k];
        if (alpha_mode == 2 && stride == components + 1)
          v = npdf_jpx_straight(v, raw[i * (size_t)stride + components]);
        c[k] = npdf_unit(decode_lo[k] +
                         v * (decode_hi[k] - decode_lo[k]) / 255.0);
      }
      uint8_t r, g, b;
      if (profile) {
        double red, green, blue;
        __unsafe { npdf_color_profile_to_rgb(profile, c, components, &red, &green, &blue); }
        r = (uint8_t)(red * 255.0 + 0.5);
        g = (uint8_t)(green * 255.0 + 0.5);
        b = (uint8_t)(blue * 255.0 + 0.5);
      } else if (cs == CS_DEVICE_GRAY) {
        r = g = b = (uint8_t)(c[0] * 255.0 + 0.5);
      } else if (cs == CS_DEVICE_CMYK) {
        double red, green, blue;
        npdf_cmyk_to_rgb(c[0], c[1], c[2], c[3], &red, &green, &blue);
        r = (uint8_t)(red * 255.0 + 0.5);
        g = (uint8_t)(green * 255.0 + 0.5);
        b = (uint8_t)(blue * 255.0 + 0.5);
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
    /* PDF pads every sample row to a whole byte. */
    size_t row_bytes = ((size_t)width + 7) / 8;
    if (raw_size < row_bytes * (size_t)height) {
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      size_t x = i % width, y = i / width;
      int bit = (raw[y * row_bytes + x / 8] >> (7 - (x % 8))) & 1;
      double v = bit ? 1.0 : 0.0;
      double c0 =
          npdf_unit(decode_lo[0] + v * (decode_hi[0] - decode_lo[0]));
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  } else if (bits == 16) {
    /* 16-bit big-endian single-component samples. */
    if (raw_size < samples * 2) {
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    for (size_t i = 0; i < samples; ++i) {
      int sample = (raw[i * 2] << 8) | raw[i * 2 + 1];
      double v = sample / 65535.0;
      double c0 =
          npdf_unit(decode_lo[0] + v * (decode_hi[0] - decode_lo[0]));
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  } else {
    /* 2/4 bits: packed single-component samples */
    if (bits != 2 && bits != 4) {
      /* Unsupported bit depth; fail closed instead of decoding garbage. */
      free(_Take(rgb_owner));
      free(_Take(palette_owned));
      return 0;
    }
    int samples_per_byte = 8 / bits;
    size_t row_bytes = ((size_t)width + (size_t)samples_per_byte - 1) /
                       (size_t)samples_per_byte;
    for (size_t i = 0; i < samples; ++i) {
      size_t x = i % width, y = i / width;
      size_t byte = y * row_bytes + x / (size_t)samples_per_byte;
      if (byte >= raw_size) break;
      int shift = 8 - bits * ((int)(x % (size_t)samples_per_byte) + 1);
      int sample = (raw[byte] >> shift) & ((1 << bits) - 1);
      double v = sample / (double)((1 << bits) - 1);
      double c0 =
          npdf_unit(decode_lo[0] + v * (decode_hi[0] - decode_lo[0]));
      uint8_t val = (uint8_t)(c0 * 255.0 + 0.5);
      rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = val;
    }
  }

  free(_Take(out->pixels));
  uint8_t *_Owned _Nullable px = _Take(rgb_owner);
  out->pixels = px;
  out->pixel_size = out_size;
  (void)decode_count;
  free(_Take(palette_owned));
  return 1;
}

/* ------------------------------------------------------------------ */
/* XObject resolution (following Do through content streams)           */
/* ------------------------------------------------------------------ */

static int npdf_image_decode(npdf_document *doc, const npdf_value *resolved,
                             npdf_image *out) {
  /* XObject values are streams; the attributes live in the stream dict. */
  const npdf_value *dict = resolved;
  if (resolved->kind == NPDF_VALUE_STREAM) {
    dict = npdf_value_stream_dict_const(resolved);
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
    const char *csn = npdf_name_cstr(cs);
    if (csn) {
      copy_cstr(out->colorspace, sizeof(out->colorspace), csn);
    }
  } else if (cs && cs->kind == NPDF_VALUE_ARRAY) {
    copy_cstr(out->colorspace, sizeof(out->colorspace), "Array");
  }
  if (resolved->kind != NPDF_VALUE_STREAM) {
    npdf_image_destroy(out);
    return 0;
  }
  npdf_decoded_stream dec;
  int dec_w = 0, dec_h = 0, dec_channels = 0;
  npdf_document_decode_stream_reduced_dct(doc, resolved, 0, 0, 1, &dec_w, &dec_h,
                                          &dec_channels, &dec);
  int jpx_channels = 0;
  {
    const npdf_value *filter = npdf_value_dict_get_const(dict, "Filter");
    if (filter && filter->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(filter) > 0) {
      filter = npdf_value_array_get_const(filter, npdf_value_array_length(filter) - 1);
    }
    if (filter && filter->kind == NPDF_VALUE_NAME && npdf_name_cstr(filter) &&
        strcmp(npdf_name_cstr(filter), "JPXDecode") == 0 && dec_channels > 0) {
      jpx_channels = dec_channels;
      out->bits_per_component = 8;
      if (!cs) {
        const char *__null_terminated csn = "DeviceRGB";
        if (dec_channels - (npdf_jpx_alpha_mode(dict, dec_channels) != 0) >= 4) {
          csn = "DeviceCMYK";
        } else if (dec_channels <= 2) {
          csn = "DeviceGray";
        }
        copy_cstr(out->colorspace, sizeof(out->colorspace), csn);
      }
    }
  }
  int ok = 0;
  if (dec.success && dec.size > 0 && dec.data) {
    ok = npdf_image_to_rgb(doc, dict, dec.data, dec.size, jpx_channels, out);
  }
  npdf_decoded_stream_destroy(&dec);
  if (!ok) {
    npdf_image_destroy(out);
  }
  return ok;
}

/* Decode the raw bytes of a stream XObject (image or form). */
static int npdf_xobject_stream_data(npdf_document *doc, const npdf_value *xo,
                                    uint8_t *_Owned _Nullable *out_data,
                                    size_t *out_size) {
  free(_Take(*out_data));
  *out_size = 0;
  if (!xo || xo->kind != NPDF_VALUE_STREAM) {
    return 0;
  }
  npdf_decoded_stream dec;
  npdf_document_decode_stream(doc, xo, 0, 0, &dec);
  if (!dec.success || dec.size == 0) {
    npdf_decoded_stream_destroy(&dec);
    return 0;
  }
  *out_data = _Take(dec.data);
  *out_size = dec.size;
  npdf_decoded_stream_destroy(&dec);
  return 1;
}

static void npdf_collect_content_images(npdf_document *doc,
                                        const uint8_t *__counted_by(content_size) content,
                                        size_t content_size,
                                        const npdf_value *_Nullable resources,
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
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, xo->ref.object_number, xo->ref.generation, &ro);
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
      npdf_resolved_object ro;
      npdf_document_load_object(
          doc, entry->ref.object_number, entry->ref.generation, &ro);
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

static void npdf_handle_xobject_draw(npdf_document *doc,
                                     const char *__null_terminated _Noescape name,
                                     const npdf_value *_Nullable resources,
                                     npdf_image_list *list, int depth) {
  if (depth > 8 || !name || !name[0]) {
    return;
  }
  npdf_value xo;
  npdf_value_init(&xo);
  if (!npdf_resolve_xobject(doc, resources, name, &xo)) {
    npdf_value_destroy(&xo);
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
      strcmp(npdf_name_cstr(sub), "Image") == 0) {
    npdf_image img = {0};
    if (npdf_image_decode(doc, &xo, &img)) {
      npdf_image_list_append(list, &img);
    }
    free(_Take(img.pixels));
  } else if (sub && sub->kind == NPDF_VALUE_NAME &&
             strcmp(npdf_name_cstr(sub), "Form") == 0) {
    /* recurse into the form's content with its (possibly inherited) resources */
    uint8_t *__single _Owned _Nullable form_data = NULL;
    size_t form_size = 0;
    int got_form = npdf_xobject_stream_data(doc, &xo, &form_data, &form_size);
    if (got_form) {
      if (form_data != NULL) {
      const npdf_value *form_res = npdf_value_dict_get_const(dict, "Resources");
      if (form_res && form_res->kind == NPDF_VALUE_DICT) {
        npdf_collect_content_images(doc, npdf_bytes_view(form_data, form_size), form_size, form_res, list,
                                    depth + 1);
      } else {
        npdf_collect_content_images(doc, npdf_bytes_view(form_data, form_size), form_size, resources, list,
                                    depth + 1);
      }
      }
    }
    free(form_data);
  }
  npdf_value_destroy(&xo);
}

static void npdf_collect_content_images(npdf_document *doc,
                                        const uint8_t *__counted_by(content_size) content,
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
    /* Zeroed so destroying after a failed npdf_content_next only ever frees
     * NULL: on failure the tokenizer may set `kind` without the payload. */
    npdf_content_token tok = {0};
    if (!npdf_content_next(&p, &tok)) {
      npdf_content_token_destroy(&tok);
      break;
    }
    if (tok.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&tok);
      break;
    }
    if (tok.kind == NPDF_CTOK_NAME) {
      if (tok.name) {
        copy_cstr(pending_xobj, sizeof(pending_xobj), tok.name);
      }
    } else if (tok.kind == NPDF_CTOK_OPERATOR) {
      const int is_do = npdf_op_eq(tok.op, tok.op_len, "Do", 2);
      const int is_bi = npdf_op_eq(tok.op, tok.op_len, "BI", 2);
      if (is_bi) {
        npdf_value image;
        if (npdf_content_inline_image(&p, &image)) {
          npdf_value *dict = npdf_value_stream_dict(&image);
          const npdf_value *cs = dict ? npdf_value_dict_get_const(dict, "ColorSpace") : NULL;
          if (dict && resources && cs && cs->kind == NPDF_VALUE_NAME) {
            npdf_value spaces = {0}, resolved = {0};
            const npdf_value *names = npdf_value_dict_get_const(resources, "ColorSpace");
            if (names && npdf_resolve_copy(doc, names, &spaces)) {
              const npdf_value *entry = npdf_value_dict_get_const(&spaces, npdf_name_cstr(cs));
              if (entry && npdf_resolve_copy(doc, entry, &resolved))
                npdf_value_dict_set(dict, "ColorSpace", &resolved);
            }
            npdf_value_destroy(&resolved);
            npdf_value_destroy(&spaces);
          }
          npdf_image img = {0};
          if (npdf_image_decode(doc, &image, &img)) npdf_image_list_append(list, &img);
          npdf_image_destroy(&img);
        }
        npdf_value_destroy(&image);
      }
      if (is_do) {
        if (pending_xobj[0]) {
          npdf_handle_xobject_draw(doc, pending_xobj, resources, list, depth);
        }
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
  npdf_value chain[17] = {0};
  size_t chain_count = 0;
  if (!npdf_value_copy(&chain[chain_count++], page_dict)) return 0;
  int depth = 0;
  while (depth++ < 16) {
    const npdf_value *page = &chain[chain_count - 1];
    const npdf_value *res = npdf_value_dict_get_const(page, "Resources");
    if (res) {
      if (res->kind == NPDF_VALUE_DICT) {
        npdf_value_copy(out, res);
        break;
      }
      if (res->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object ro;
        npdf_document_load_object(
            doc, res->ref.object_number, res->ref.generation, &ro);
        if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
          npdf_value_move(out, &ro.value);
        }
        npdf_resolved_object_destroy(&ro);
        break;
      }
    }
    /* inherit via /Parent */
    const npdf_value *parent = npdf_value_dict_get_const(page, "Parent");
    if (!parent || parent->kind != NPDF_VALUE_REFERENCE) break;
    npdf_resolved_object po;
    npdf_document_load_object(
        doc, parent->ref.object_number, parent->ref.generation, &po);
    if (!po.success || po.value.kind != NPDF_VALUE_DICT) {
      npdf_resolved_object_destroy(&po);
      break;
    }
    if (chain_count >= 17) {
      npdf_resolved_object_destroy(&po);
      break;
    }
    npdf_value_move(&chain[chain_count++], &po.value);
    npdf_resolved_object_destroy(&po);
  }
  for (size_t i = 0; i < chain_count; ++i) npdf_value_destroy(&chain[i]);
  return out->kind == NPDF_VALUE_DICT;
}

static npdf_image *_Owned _Nullable collect_images(npdf_document *doc,
    const npdf_value *page_dict, uint32_t *count, int *ok) {
  *count = 0;
  *ok = 0;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) return NULL;
  *ok = 1;
  npdf_value resources_owned;
  npdf_page_resources_owned(doc, page_dict, &resources_owned);
  const npdf_value *resources = NULL;
  if (resources_owned.kind == NPDF_VALUE_DICT) {
    resources = &resources_owned;
  }

  npdf_image_list list = {0};

  npdf_decoded_stream contents;
  if (npdf_page_decode_contents(doc, page_dict, &contents, NULL) && contents.data)
    npdf_collect_content_images(doc, npdf_bytes_view(contents.data, contents.size),
                                contents.size, resources, &list, 0);
  npdf_decoded_stream_destroy(&contents);

  /* strip images that failed to decode (they hold no pixels) */
  npdf_image *_Owned _Nullable *_Owned _Nullable items = _Take(list.items);
  if (!items) {
    npdf_value_destroy(&resources_owned);
    return NULL;
  }
  uint32_t keep = 0;
  for (uint32_t i = 0; i < list.count; ++i) {
    npdf_image *it = items[i];
    if (it && it->pixels && it->pixel_size > 0) {
      if (keep != i) items[keep] = _Take(items[i]);
      keep++;
    } else if (it) {
      npdf_image *_Owned dead = _Take(items[i]);
      if (dead) {
        npdf_image_destroy(dead);
        free(dead);
      }
    }
  }
  list.count = keep;
  if (!keep) {
    free(items);
    npdf_value_destroy(&resources_owned);
    return NULL;
  }
  npdf_image *_Owned _Nullable result = calloc(keep, sizeof(*result));
  if (!result) {
    *ok = 0;
    for (uint32_t i = 0; i < keep; ++i) {
      npdf_image *_Owned dead = _Take(items[i]);
      if (dead) {
        npdf_image_destroy(dead);
        free(dead);
      }
    }
    free(items);
    npdf_value_destroy(&resources_owned);
    return NULL;
  }
  for (uint32_t i = 0; i < keep; ++i) {
    npdf_image *src = items[i];
    if (!src) continue;
    npdf_image *dst = &result[i];
    dst->width = src->width;
    dst->height = src->height;
    dst->bits_per_component = src->bits_per_component;
    npdf_memcpy_bytes(dst->colorspace, src->colorspace, sizeof(dst->colorspace));
    free(_Take(dst->pixels));
    uint8_t *_Owned _Nullable px = _Take(src->pixels);
    _Set(dst->pixels, dst->pixel_size, px, src->pixel_size);
    npdf_image *_Owned dead = _Take(items[i]);
    if (dead) {
      npdf_image_destroy(dead);
      free(dead);
    }
  }
  free(items);
  npdf_value_destroy(&resources_owned);
  *count = keep;
  return _Take(result);
}

npdf_image *_Owned _Nullable (npdf_page_collect_images)(npdf_document *doc,
    const npdf_value *page_dict, uint32_t *count) {
  int ok;
  return collect_images(doc, page_dict, count, &ok);
}

/* The old API accepts uninitialized output storage. Do not read *out. */
__unsafe int npdf_page_collect_images_into(npdf_document *doc, const npdf_value *page_dict,
                                  npdf_image *_Owned _Nullable *out, uint32_t *count) {
  int ok;
  *out = collect_images(doc, page_dict, count, &ok);
  return ok;
}

void npdf_image_destroy(npdf_image * _Empties img) {
  free(_Take(img->pixels));
  _Set(img->pixels, img->pixel_size, NULL, 0);
}

/* The flat C API returns the allocation and its element count separately. */
__unsafe void npdf_images_destroy(npdf_image *_Owned _Nullable images,
                         uint32_t count) {
  if (!images) return;
  npdf_image *__bidi_indexable items = NPDF_VIEW(npdf_image *, images, count);
  for (uint32_t i = 0; i < count; i++) npdf_image_destroy(&items[i]);
  free(images);
}
