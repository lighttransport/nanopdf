#include "npdf-jbig2.h"
#include "npdf-ccitt.h"
#include "npdf-safec.h"
#include "npdf-safemath.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Typed audit boundary for freeing pointer-holding structs through the
 * pluggable void* allocator. */
#ifdef __SAFE_C__
#define NPDF_JBIG2_FREE_FN(name, T)                                     \
__unsafe static void name(const npdf_codec_allocator *_Nullable a,      \
                          T *_Owned _Nullable p) {                      \
  __unsafe { npdf_codec_free(a, (void *)p); }                           \
}
#else
#define NPDF_JBIG2_FREE_FN(name, T)                                     \
static void name(const npdf_codec_allocator *_Nullable a, T *p) {       \
  npdf_codec_free(a, p);                                               \
}
#endif
NPDF_JBIG2_FREE_FN(jbig2_free_segment, npdf_jbig2_segment)
NPDF_JBIG2_FREE_FN(jbig2_free_image, npdf_jbig2_image)
NPDF_JBIG2_FREE_FN(jbig2_free_symbol_dict, npdf_jbig2_symbol_dict)
NPDF_JBIG2_FREE_FN(jbig2_free_pattern_dict, npdf_jbig2_pattern_dict)
NPDF_JBIG2_FREE_FN(jbig2_free_huffman_table, npdf_jbig2_huffman_table)

/* Image data is borrowed for /Image-external buffers and owned when
 * owns_data is set; these audited helpers transfer it at that boundary. */
__unsafe static void jbig2_free_raw_bytes(
    const npdf_codec_allocator *a, uint8_t *_Unchecked _Nullable p) {
  npdf_codec_free(a, (void *)p);
}
static void jbig2_free_owned_bytes(
    const npdf_codec_allocator *a, uint8_t *_Owned _Nullable p) {
  npdf_codec_free(a, (void *)p);
}
static const npdf_codec_allocator kJbig2DefaultAllocator = {NULL, NULL, NULL, NULL};

__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(count)
jbig2_alloc_owned_bytes(const npdf_codec_allocator *a, size_t count) {
  __unsafe {
    const npdf_codec_allocator *use = a ? a : &kJbig2DefaultAllocator;
    void *_Owned _Nullable __single raw = npdf_codec_alloc(use, count);
    if (!raw) return NULL;
    return (uint8_t *_Owned __counted_by(count) __bidi_indexable)
        __unsafe_forge_bidi_indexable(uint8_t *, raw, count);
  }
}

__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(*out_cap)
jbig2_realloc_raw_bytes(
    const npdf_codec_allocator *a, uint8_t *_Unchecked _Nullable old,
    size_t count, size_t *out_cap) {
  __unsafe {
    *out_cap = 0;
    uint8_t *_Owned _Nullable p =
        (uint8_t *)npdf_codec_realloc(a, (void *)old, count);
    if (!p) return NULL;
    *out_cap = count;
    return (uint8_t *_Owned __counted_by(count) __bidi_indexable)
        __unsafe_forge_bidi_indexable(uint8_t *, p, count);
  }
}

/* Audited bounds views for raw line pointers returned by the decoder API. */
__unsafe static const uint8_t *__bidi_indexable
jbig2_view_const(const uint8_t* p, size_t n) {
  return NPDF_VIEW(const uint8_t*, p, n);
}
__unsafe static uint8_t *__bidi_indexable
jbig2_view_mut(uint8_t* p, size_t n) {
  return NPDF_VIEW(uint8_t*, p, n);
}

/* Field-by-field owner move; does not copy pointer-holding structs by value. */
__unsafe static void jbig2_segment_move(npdf_jbig2_segment* dst,
                                        npdf_jbig2_segment* src) {
  dst->number = src->number;
  dst->type = src->type;
  dst->page_association_size = src->page_association_size;
  dst->deferred_non_retain = src->deferred_non_retain;
  dst->referred_to_segment_count = src->referred_to_segment_count;
  dst->page_association = src->page_association;
  dst->data_length = src->data_length;
  dst->header_length = src->header_length;
  dst->data_offset = src->data_offset;
  dst->key = src->key;
  dst->state = src->state;
  dst->result_type = src->result_type;
  dst->symbol_dict = _Take(src->symbol_dict);
  dst->pattern_dict = _Take(src->pattern_dict);
  dst->image = _Take(src->image);
  dst->huffman_table = _Take(src->huffman_table);
  {
    uint32_t *_Unchecked refs = _Take(src->referred_to_segment_numbers);
    size_t cap = src->referred_to_segment_capacity;
    dst->referred_to_segment_capacity = cap;
    dst->referred_to_segment_numbers = NPDF_VIEW(uint32_t*, refs, cap);
  }
}

#define NPDF_JBIG2_MAX_IMAGE_SIZE 0x40000000
#define NPDF_JBIG2_MAX_STREAM_SIZE 0x40000000u
#define NPDF_JBIG2_DEFAULT_A 0x8000u
/* A conforming MQ stream can only carry ~2 bytes x 8 bits x 2^15 decisions in
 * the bytes before its terminating marker, so decoding millions of decisions
 * from marker fill means the stream is truncated or hostile (e.g. a 16M-row
 * region from 90 bytes). 2^22 is 8x the legitimate maximum. */
#define NPDF_JBIG2_MAX_DECODES_PAST_MARKER (1u << 22)
#define NPDF_JBIG2_OOB 1
#define NPDF_JBIG2_SEGMENT_SYMBOL_DICTIONARY 0u
#define NPDF_JBIG2_SEGMENT_INTERMEDIATE_TEXT_REGION 4u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_TEXT_REGION 6u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_TEXT_REGION 7u
#define NPDF_JBIG2_SEGMENT_PATTERN_DICTIONARY 16u
#define NPDF_JBIG2_SEGMENT_INTERMEDIATE_HALFTONE_REGION 20u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_HALFTONE_REGION 22u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_HALFTONE_REGION 23u
#define NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REGION 36u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_GENERIC_REGION 38u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_GENERIC_REGION 39u
#define NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REFINEMENT_REGION 40u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_GENERIC_REFINEMENT_REGION 42u
#define NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_GENERIC_REFINEMENT_REGION 43u
#define NPDF_JBIG2_SEGMENT_PAGE_INFO 48u
#define NPDF_JBIG2_SEGMENT_END_OF_PAGE 49u
#define NPDF_JBIG2_SEGMENT_END_OF_STRIPE 50u
#define NPDF_JBIG2_SEGMENT_END_OF_FILE 51u
#define NPDF_JBIG2_SEGMENT_PROFILES 52u
#define NPDF_JBIG2_SEGMENT_TABLES 53u
#define NPDF_JBIG2_SEGMENT_EXTENSION 62u

static size_t jbig2_gb_context_count(uint8_t gb_template) {
  static const size_t context_counts[4] = {65536u, 8192u, 4096u, 1024u};
  return context_counts[gb_template < 4u ? gb_template : 0u];
}

static size_t jbig2_gr_context_count(uint8_t gr_template) {
  return gr_template == 0u ? 8192u : 1024u;
}

static int jbig2_text_region_is_empty_supported(
    const npdf_jbig2_text_region_header* header) {
  return header && header->num_instances == 0u;
}

typedef struct jbig2_segment_table {
  npdf_jbig2_segment *_Owned _Nullable __counted_by_or_null(capacity) segments;
  size_t count;
  size_t capacity;
} jbig2_segment_table;

__unsafe static void jbig2_segment_table_init(jbig2_segment_table* table) {
  if (!table) return;
  table->count = 0;
  table->capacity = 0;
  table->segments = NULL;
}

/* State the counted field and its owner together in one audited place. */
__unsafe static void segment_table_set_segments(
    jbig2_segment_table* table, npdf_jbig2_segment *_Owned _Nullable p, size_t cap) {
  npdf_jbig2_segment *_Unchecked v = _Take(p);
  table->capacity = cap;
  table->segments = NPDF_VIEW(npdf_jbig2_segment *, v, cap);
}
__unsafe static void jbig2_segment_table_destroy(
    npdf_codec_ctx* context, jbig2_segment_table *_Empties table) {
  size_t i;
  npdf_jbig2_segment *_Nullable __bidi_indexable segs;
  npdf_jbig2_segment *_Owned _Nullable old;
  if (!table) {
    return;
  }
  segs = table->segments;
  if (segs) {
    for (i = 0; i < table->count; ++i) {
      npdf_jbig2_segment_destroy(context, &segs[i]);
    }
  }
  old = _Take(table->segments);
  jbig2_free_segment(context ? &context->allocator : NULL, old);
  table->count = 0;
  table->capacity = 0;
  table->segments = NULL;
}

static int jbig2_segment_table_add(
    npdf_codec_ctx* context,
    jbig2_segment_table* table,
    npdf_jbig2_segment* segment) {
  npdf_jbig2_segment *_Owned _Nullable resized = NULL;
  npdf_jbig2_segment *_Nullable __bidi_indexable segs;
  size_t new_capacity, got = 0, i;
  if (!context || !table || !segment) {
    return 0;
  }
  segs = table->segments;
  if (table->count >= table->capacity) {
    new_capacity = table->capacity == 0 ? 8u : table->capacity * 2u;
    if (new_capacity < table->capacity ||
        new_capacity > SIZE_MAX / sizeof(*table->segments)) {
      return 0;
    }
    {
      npdf_jbig2_segment *_Owned _Nullable old = _Take(table->segments);
      resized = npdf_jbig2_realloc_segments(&context->allocator, old,
                                            new_capacity, &got);
    }
    if (!resized || got != new_capacity) {
      jbig2_free_segment(context ? &context->allocator : NULL, resized);
      return 0;
    }
    for (i = table->capacity; i < got; ++i)
      npdf_jbig2_segment_init(&resized[i]);
    segment_table_set_segments(table, resized, got);
    segs = table->segments;
  }
  if (segs) jbig2_segment_move(&segs[table->count], segment);
  table->count++;
  npdf_jbig2_segment_init(segment);
  return 1;
}

static const npdf_jbig2_segment* _Nullable jbig2_segment_table_find(
    const jbig2_segment_table* table,
    uint32_t number) {
  size_t i;
  const npdf_jbig2_segment *_Nullable __bidi_indexable segs;
  if (!table) {
    return NULL;
  }
  segs = table->segments;
  if (!segs) return NULL;
  for (i = 0; i < table->count; ++i) {
    if (segs[i].number == number) {
      return &segs[i];
    }
  }
  return NULL;
}

static size_t jbig2_segment_referenced_symbol_count(
    const jbig2_segment_table* table,
    const npdf_jbig2_segment* segment) {
  size_t count = 0;
  int32_t i;
  const uint32_t *_Nullable __bidi_indexable refs;
  if (!table || !segment) {
    return 0;
  }
  refs = segment->referred_to_segment_numbers;
  if (!refs) return 0;
  for (i = 0; i < segment->referred_to_segment_count && i < (int32_t)segment->referred_to_segment_capacity; ++i) {
    const npdf_jbig2_segment* ref = jbig2_segment_table_find(table, refs[i]);
    if (ref && ref->result_type == NPDF_JBIG2_SYMBOL_DICT_POINTER && ref->symbol_dict) {
      count += npdf_jbig2_symbol_dict_count(ref->symbol_dict);
    }
  }
  return count;
}

static int jbig2_segment_referenced_symbol_dicts_resolved(
    const jbig2_segment_table* table,
    const npdf_jbig2_segment* segment) {
  int32_t i;
  const uint32_t *_Nullable __bidi_indexable refs;
  if (!table || !segment) {
    return 0;
  }
  refs = segment->referred_to_segment_numbers;
  if (!refs) return 0;
  for (i = 0; i < segment->referred_to_segment_count && i < (int32_t)segment->referred_to_segment_capacity; ++i) {
    const npdf_jbig2_segment* ref = jbig2_segment_table_find(table, refs[i]);
    if (!ref || ref->result_type != NPDF_JBIG2_SYMBOL_DICT_POINTER || !ref->symbol_dict) {
      return 0;
    }
  }
  return 1;
}

static const npdf_jbig2_image* _Nullable jbig2_segment_referenced_image(
    const jbig2_segment_table* table,
    const npdf_jbig2_segment* segment) {
  int32_t i;
  const uint32_t *_Nullable __bidi_indexable refs;
  if (!table || !segment) {
    return NULL;
  }
  refs = segment->referred_to_segment_numbers;
  if (!refs) return NULL;
  for (i = 0; i < segment->referred_to_segment_count && i < (int32_t)segment->referred_to_segment_capacity; ++i) {
    const npdf_jbig2_segment* ref = jbig2_segment_table_find(table, refs[i]);
    if (ref && ref->result_type == NPDF_JBIG2_IMAGE_POINTER && ref->image) {
      return ref->image;
    }
  }
  return NULL;
}

__unsafe static int jbig2_process_symbol_dict_segment(
    npdf_codec_ctx* context,
    npdf_jbig2_bitstream* stream,
    jbig2_segment_table* segment_table,
    npdf_jbig2_segment* segment,
    int* unsupported_segment) {
  npdf_jbig2_symbol_dict_header symbol_header;
  if (!context || !stream || !segment_table || !segment || !unsupported_segment ||
      !npdf_jbig2_parse_symbol_dict_header(stream, &symbol_header)) {
    return 0;
  }
  if (symbol_header.num_exported_symbols != 0u || symbol_header.num_new_symbols != 0u) {
    *unsupported_segment = 1;
    return 1;
  }
  segment->symbol_dict = npdf_jbig2_alloc_symbol_dict(&context->allocator);
  if (!segment->symbol_dict) {
    return 0;
  }
  npdf_jbig2_symbol_dict_init(segment->symbol_dict);
  segment->result_type = NPDF_JBIG2_SYMBOL_DICT_POINTER;
  segment->state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
  return jbig2_segment_table_add(context, segment_table, segment);
}

__unsafe static int jbig2_process_pattern_dict_segment(
    npdf_codec_ctx* context,
    npdf_jbig2_bitstream* stream,
    jbig2_segment_table* segment_table,
    npdf_jbig2_segment* segment) {
  npdf_jbig2_pattern_dict_header pattern_header;
  uint32_t data_end = 0;
  uint32_t count;
  if (!context || !stream || !segment_table || !segment ||
      !npdf_jbig2_parse_pattern_dict_header(stream, &pattern_header)) {
    return 0;
  }
  segment->pattern_dict = npdf_jbig2_alloc_pattern_dict(&context->allocator);
  if (!segment->pattern_dict) {
    return 0;
  }
  npdf_jbig2_pattern_dict_init(segment->pattern_dict);
  npdf_jbig2_pattern_dict_set_dimensions(
      segment->pattern_dict, pattern_header.width, pattern_header.height);

  count = pattern_header.gray_max + 1u;
  if (segment->data_length != 0xffffffffu &&
      segment->data_offset <= UINT32_MAX - segment->data_length) {
    data_end = segment->data_offset + segment->data_length;
  }
  if (data_end > 0u && npdf_jbig2_bitstream_offset(stream) < data_end) {
    npdf_jbig2_grd_proc grd;
    npdf_jbig2_image collective;
    uint32_t collective_width;
    uint32_t i;
    int decoded = 0;
    if (pattern_header.width == 0u || pattern_header.height == 0u ||
        count == 0u || count > (uint32_t)INT32_MAX ||
        pattern_header.width > (uint32_t)INT32_MAX / count) {
      return 0;
    }
    collective_width = pattern_header.width * count;
    npdf_jbig2_grd_proc_init(&grd);
    grd.mmr = pattern_header.mmr;
    grd.gb_template = pattern_header.template_id;
    grd.width = collective_width;
    grd.height = pattern_header.height;
    if (!grd.mmr) {
      int template_bytes = grd.gb_template == 0u ? 8 : 2;
      int ati;
      for (ati = 0; ati < template_bytes; ++ati) {
        uint8_t value = 0;
        if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
          return 0;
        }
        grd.gbat[ati] = (int8_t)value;
      }
    }
    npdf_jbig2_image_init_external(&collective, 0, 0, 0, NULL);
    if (grd.mmr) {
      decoded = npdf_jbig2_grd_proc_decode_mmr(context, &grd, stream, &collective);
    } else {
      size_t context_count = jbig2_gb_context_count(grd.gb_template), ctx_got = 0;
      npdf_jbig2_arith_ctx* _Nullable gb_contexts = npdf_jbig2_alloc_arith_ctxs(
          &context->allocator, context_count, &ctx_got);
      if (gb_contexts && ctx_got == context_count) {
        size_t ci;
        npdf_jbig2_arith_decoder arith;
        for (ci = 0; ci < context_count; ++ci) {
          npdf_jbig2_arith_ctx_init(&gb_contexts[ci]);
        }
        npdf_jbig2_arith_decoder_init(&arith, stream);
        decoded = npdf_jbig2_grd_proc_decode_arith(
            context, &grd, &arith, gb_contexts, context_count, &collective);
        npdf_codec_free(&context->allocator, gb_contexts);
      }
    }
    if (!decoded) {
      npdf_jbig2_image_destroy(context, &collective);
      return 0;
    }
    for (i = 0; i < count; ++i) {
      npdf_jbig2_image pattern;
      uint32_t y;
      npdf_jbig2_image_init_external(&pattern, 0, 0, 0, NULL);
      if (!npdf_jbig2_image_init(
              context,
              &pattern,
              (int32_t)pattern_header.width,
              (int32_t)pattern_header.height)) {
        npdf_jbig2_image_destroy(context, &collective);
        return 0;
      }
      for (y = 0; y < pattern_header.height; ++y) {
        uint32_t x;
        for (x = 0; x < pattern_header.width; ++x) {
          npdf_jbig2_image_set_pixel(
              &pattern,
              (int32_t)x,
              (int32_t)y,
              npdf_jbig2_image_get_pixel(
                  &collective,
                  (int32_t)(i * pattern_header.width + x),
                  (int32_t)y));
        }
      }
      if (!npdf_jbig2_pattern_dict_add(context, segment->pattern_dict, &pattern)) {
        npdf_jbig2_image_destroy(context, &pattern);
        npdf_jbig2_image_destroy(context, &collective);
        return 0;
      }
      npdf_jbig2_image_destroy(context, &pattern);
    }
    npdf_jbig2_image_destroy(context, &collective);
  }
  segment->result_type = NPDF_JBIG2_PATTERN_DICT_POINTER;
  segment->state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
  return jbig2_segment_table_add(context, segment_table, segment);
}

__unsafe static int jbig2_process_table_segment(
    npdf_codec_ctx* context,
    npdf_jbig2_bitstream* stream,
    jbig2_segment_table* segment_table,
    npdf_jbig2_segment* segment) {
  npdf_jbig2_huffman_table *_Owned _Nullable table;
  if (!context || !stream || !segment_table || !segment) {
    return 0;
  }
  table = npdf_jbig2_alloc_huffman_table(&context->allocator);
  if (!table) {
    return 0;
  }
  npdf_jbig2_huffman_table_init(table);
  if (!npdf_jbig2_huffman_table_init_encoded(context, table, stream)) {
    npdf_jbig2_huffman_table_destroy(context, table);
    jbig2_free_huffman_table(&context->allocator, table);
    return 0;
  }
  segment->huffman_table = table;
  segment->result_type = NPDF_JBIG2_HUFFMAN_TABLE_POINTER;
  segment->state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
  return jbig2_segment_table_add(context, segment_table, segment);
}

static int jbig2_create_empty_text_region_image(
    npdf_codec_ctx* context,
    const npdf_jbig2_text_region_header* text_header,
    npdf_jbig2_image* out_image) {
  if (!context || !text_header || !out_image ||
      !npdf_jbig2_image_init(
          context,
          out_image,
          (int32_t)text_header->region.width,
          (int32_t)text_header->region.height)) {
    return 0;
  }
  npdf_jbig2_image_fill(out_image, text_header->default_pixel ? 1 : 0);
  return 1;
}

static int jbig2_halftone_region_is_empty_supported(
    const npdf_jbig2_halftone_region_header* header) {
  return header && (header->grid_width == 0u || header->grid_height == 0u);
}

static int jbig2_create_empty_halftone_region_image(
    npdf_codec_ctx* context,
    const npdf_jbig2_halftone_region_header* halftone_header,
    npdf_jbig2_image* out_image) {
  if (!context || !halftone_header || !out_image ||
      !npdf_jbig2_image_init(
          context,
          out_image,
          (int32_t)halftone_header->region.width,
          (int32_t)halftone_header->region.height)) {
    return 0;
  }
  npdf_jbig2_image_fill(out_image, halftone_header->default_pixel ? 1 : 0);
  return 1;
}

static int jbig2_create_empty_refinement_region_image(
    npdf_codec_ctx* context,
    const npdf_jbig2_generic_refinement_region_header* refinement_header,
    npdf_jbig2_image* out_image) {
  if (!context || !refinement_header || !out_image ||
      !npdf_jbig2_image_init(
          context,
          out_image,
          (int32_t)refinement_header->region.width,
          (int32_t)refinement_header->region.height)) {
    return 0;
  }
  npdf_jbig2_image_fill(out_image, 0);
  return 1;
}

static uint32_t jbig2_grrd_template0_context(
    const npdf_jbig2_generic_refinement_region_header* header,
    const npdf_jbig2_image* image,
    const npdf_jbig2_image* reference,
    int32_t x,
    int32_t y) {
  uint32_t context = 0;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x + 1, y + 1);
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x, y + 1) << 1;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x - 1, y + 1) << 2;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x + 1, y) << 3;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x, y) << 4;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x - 1, y) << 5;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x + 1, y - 1) << 6;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x, y - 1) << 7;
  context |=
      (uint32_t)npdf_jbig2_image_get_pixel(
          reference, x + header->grat[2], y + header->grat[3])
      << 8;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x - 1, y) << 9;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x + 1, y - 1) << 10;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x, y - 1) << 11;
  context |=
      (uint32_t)npdf_jbig2_image_get_pixel(image, x + header->grat[0], y + header->grat[1])
      << 12;
  return context;
}

static uint32_t jbig2_grrd_template1_context(
    const npdf_jbig2_generic_refinement_region_header* header,
    const npdf_jbig2_image* image,
    const npdf_jbig2_image* reference,
    int32_t x,
    int32_t y) {
  uint32_t context = 0;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x + 1, y);
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x, y) << 1;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x - 1, y) << 2;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x + 1, y - 1) << 3;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(reference, x, y - 1) << 4;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x - 1, y) << 5;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x + 1, y - 1) << 6;
  context |= (uint32_t)npdf_jbig2_image_get_pixel(image, x, y - 1) << 7;
  context |=
      (uint32_t)npdf_jbig2_image_get_pixel(image, x + header->grat[0], y + header->grat[1])
      << 8;
  return context;
}

static int jbig2_decode_generic_refinement_region_arith(
    npdf_codec_ctx* context,
    const npdf_jbig2_generic_refinement_region_header* header,
    const npdf_jbig2_image* reference,
    npdf_jbig2_arith_decoder* arith,
    npdf_jbig2_arith_ctx* __counted_by(gr_context_count) gr_contexts,
    size_t gr_context_count,
    npdf_jbig2_image* out_image) {
  int ltp = 0;
  uint32_t y;
  if (!context || !header || !reference || !arith || !gr_contexts || !out_image ||
      !npdf_jbig2_image_valid_size(
          (int32_t)header->region.width, (int32_t)header->region.height)) {
    return 0;
  }
  if (!npdf_jbig2_image_init(
          context, out_image, (int32_t)header->region.width, (int32_t)header->region.height)) {
    return 0;
  }
  npdf_jbig2_image_fill(out_image, 0);
  for (y = 0; y < header->region.height; ++y) {
    uint32_t x;
    if (header->typical_prediction) {
      size_t ltp_context = header->template_id == 0u ? 0x0010u : 0x0008u;
      if (arith->complete || ltp_context >= gr_context_count) {
        npdf_jbig2_image_destroy(context, out_image);
        return 0;
      }
      ltp ^= npdf_jbig2_arith_decode(arith, &gr_contexts[ltp_context]);
    }
    for (x = 0; x < header->region.width; ++x) {
      int bit;
      if (ltp) {
        bit = npdf_jbig2_image_get_pixel(reference, (int32_t)x, (int32_t)y);
      } else {
        uint32_t context_index =
            header->template_id == 0u
                ? jbig2_grrd_template0_context(
                      header, out_image, reference, (int32_t)x, (int32_t)y)
                : jbig2_grrd_template1_context(
                      header, out_image, reference, (int32_t)x, (int32_t)y);
        if (arith->complete || context_index >= gr_context_count) {
          npdf_jbig2_image_destroy(context, out_image);
          return 0;
        }
        bit = npdf_jbig2_arith_decode(arith, &gr_contexts[context_index]);
      }
      npdf_jbig2_image_set_pixel(out_image, (int32_t)x, (int32_t)y, bit);
    }
  }
  return 1;
}

static int jbig2_decode_refinement_region_image(
    npdf_codec_ctx* context,
    const npdf_jbig2_generic_refinement_region_header* header,
    const npdf_jbig2_image* reference,
    int is_empty_refinement,
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_image* out_image) {
  if (!context || !header || !stream || !out_image) {
    return 0;
  }
  if (is_empty_refinement) {
    return jbig2_create_empty_refinement_region_image(context, header, out_image);
  }
  if (!reference) {
    return 0;
  }
  {
    size_t context_count = jbig2_gr_context_count(header->template_id), ctx_got = 0;
    npdf_jbig2_arith_ctx *_Owned _Nullable gr_contexts = npdf_jbig2_alloc_arith_ctxs(
        &context->allocator, context_count, &ctx_got);
    int decoded = 0;
    if (gr_contexts && ctx_got == context_count) {
      size_t i;
      npdf_jbig2_arith_decoder arith;
      for (i = 0; i < context_count; ++i) {
        npdf_jbig2_arith_ctx_init(&gr_contexts[i]);
      }
      npdf_jbig2_arith_decoder_init(&arith, stream);
      decoded = jbig2_decode_generic_refinement_region_arith(
          context, header, reference, &arith, gr_contexts, context_count, out_image);
      npdf_codec_free(&context->allocator, gr_contexts);
    } else if (gr_contexts) {
      npdf_codec_free(&context->allocator, gr_contexts);
    }
    return decoded;
  }
}

typedef struct npdf_jbig2_qe {
  uint16_t qe;
  uint8_t nmps;
  uint8_t nlps;
  uint8_t switch_mps;
} npdf_jbig2_qe;

static const npdf_jbig2_qe k_qe_table[47] = {
    {0x5601, 1, 1, 1},    {0x3401, 2, 6, 0},   {0x1801, 3, 9, 0},
    {0x0AC1, 4, 12, 0},   {0x0521, 5, 29, 0},  {0x0221, 38, 33, 0},
    {0x5601, 7, 6, 1},    {0x5401, 8, 14, 0},  {0x4801, 9, 14, 0},
    {0x3801, 10, 14, 0},  {0x3001, 11, 17, 0}, {0x2401, 12, 18, 0},
    {0x1C01, 13, 20, 0},  {0x1601, 29, 21, 0}, {0x5601, 15, 14, 1},
    {0x5401, 16, 14, 0},  {0x5101, 17, 15, 0}, {0x4801, 18, 16, 0},
    {0x3801, 19, 17, 0},  {0x3401, 20, 18, 0}, {0x3001, 21, 19, 0},
    {0x2801, 22, 19, 0},  {0x2401, 23, 20, 0}, {0x2201, 24, 21, 0},
    {0x1C01, 25, 22, 0},  {0x1801, 26, 23, 0}, {0x1601, 27, 24, 0},
    {0x1401, 28, 25, 0},  {0x1201, 29, 26, 0}, {0x1101, 30, 27, 0},
    {0x0AC1, 31, 28, 0},  {0x09C1, 32, 29, 0}, {0x08A1, 33, 30, 0},
    {0x0521, 34, 31, 0},  {0x0441, 35, 32, 0}, {0x02A1, 36, 33, 0},
    {0x0221, 37, 34, 0},  {0x0141, 38, 35, 0}, {0x0111, 39, 36, 0},
    {0x0085, 40, 37, 0},  {0x0049, 41, 38, 0}, {0x0025, 42, 39, 0},
    {0x0015, 43, 40, 0},  {0x0009, 44, 41, 0}, {0x0005, 45, 42, 0},
    {0x0001, 45, 43, 0},  {0x5601, 46, 46, 0}};

typedef struct npdf_jbig2_arith_int_decode_data {
  int need_bits;
  int value;
} npdf_jbig2_arith_int_decode_data;

static const npdf_jbig2_arith_int_decode_data k_arith_int_decode_data[6] = {
    {2, 0}, {4, 4}, {6, 20}, {8, 84}, {12, 340}, {32, 4436}};

static const uint16_t k_grd_opt_constant1[3] = {0x9b25, 0x0795, 0x00e5};
static const uint16_t k_grd_opt_constant9[3] = {0x000c, 0x0009, 0x0007};
static const uint16_t k_grd_opt_constant10[3] = {0x0007, 0x000f, 0x0007};
static const uint16_t k_grd_opt_constant11[3] = {0x001f, 0x001f, 0x000f};
static const uint16_t k_grd_opt_constant12[3] = {0x000f, 0x0007, 0x0003};

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b1[] = {
    {1, 4, 0}, {2, 8, 16}, {3, 16, 272}, {3, 32, -1}};
const size_t npdf_jbig2_huffman_table_b1_size = 4;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b2[] = {
    {1, 0, 0}, {2, 0, 1}, {3, 0, 2}, {4, 3, 3},
    {5, 6, 11}, {6, 32, 75}, {6, 32, -1}};
const size_t npdf_jbig2_huffman_table_b2_size = 7;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b3[] = {
    {1, 0, -1}, {2, 0, -2}, {3, 0, -3}, {4, 3, -10}, {5, 6, -74},
    {5, 32, -1}};
const size_t npdf_jbig2_huffman_table_b3_size = 6;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b4[] = {
    {1, 0, 1}, {2, 0, 2}, {3, 0, 3}, {4, 3, 4},
    {5, 6, 12}, {5, 32, 76}, {6, 32, -1}};
const size_t npdf_jbig2_huffman_table_b4_size = 7;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b5[] = {
    {7, 8, -255}, {1, 0, 1}, {2, 0, 2}, {3, 0, 3},
    {4, 3, 4}, {5, 6, 12}, {6, 32, 76}, {7, 32, -1}};
const size_t npdf_jbig2_huffman_table_b5_size = 8;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b6[] = {
    {5, 10, -2048}, {4, 9, -1024}, {4, 8, -512}, {4, 7, -256},
    {5, 6, -128},   {5, 5, -64},   {4, 5, -32},  {2, 7, 0},
    {3, 7, 128},    {3, 8, 256},   {4, 9, 512},  {4, 10, 1024},
    {6, 32, -2049}, {6, 32, 2048}, {2, 32, -1}};
const size_t npdf_jbig2_huffman_table_b6_size = 15;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b7[] = {
    {4, 9, -1024}, {3, 8, -512}, {4, 7, -256}, {5, 6, -128},
    {5, 5, -64}, {4, 5, -32}, {4, 5, 0}, {5, 5, 32},
    {5, 6, 64}, {4, 7, 128}, {3, 8, 256}, {3, 9, 512},
    {3, 10, 1024}, {5, 32, -1025}, {5, 32, 2048}, {2, 32, -1}};
const size_t npdf_jbig2_huffman_table_b7_size = 16;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b8[] = {
    {8, 3, -15}, {9, 1, -7}, {8, 1, -5}, {9, 0, -3},
    {7, 0, -2}, {4, 0, -1}, {2, 1, 0}, {5, 0, 2},
    {6, 0, 3}, {3, 4, 4}, {6, 1, 20}, {4, 4, 22},
    {4, 5, 38}, {5, 6, 70}, {5, 7, 134}, {6, 7, 262},
    {7, 8, 390}, {6, 10, 646}, {9, 32, -16}, {9, 32, 1670},
    {2, 32, -1}};
const size_t npdf_jbig2_huffman_table_b8_size = 21;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b9[] = {
    {8, 4, -31}, {9, 2, -15}, {8, 2, -11}, {9, 1, -7},
    {7, 1, -5}, {4, 1, -3}, {3, 1, -1}, {3, 1, 1},
    {5, 1, 3}, {6, 1, 5}, {3, 5, 7}, {6, 2, 39},
    {4, 5, 43}, {4, 6, 75}, {5, 7, 139}, {5, 8, 267},
    {6, 8, 523}, {7, 9, 779}, {6, 11, 1291}, {9, 32, -32},
    {9, 32, 3339}, {2, 32, -1}};
const size_t npdf_jbig2_huffman_table_b9_size = 22;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b10[] = {
    {7, 4, -21}, {8, 0, -5}, {7, 0, -4}, {5, 0, -3},
    {2, 2, -2}, {5, 0, 2}, {6, 0, 3}, {7, 0, 4},
    {8, 0, 5}, {2, 6, 6}, {5, 5, 70}, {6, 5, 102},
    {6, 6, 134}, {6, 7, 198}, {6, 8, 326}, {6, 9, 582},
    {6, 10, 1094}, {7, 11, 2118}, {8, 32, -22}, {8, 32, 4166},
    {2, 32, -1}};
const size_t npdf_jbig2_huffman_table_b10_size = 21;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b11[] = {
    {1, 0, 1}, {2, 1, 2}, {4, 0, 4}, {4, 1, 5},
    {5, 1, 7}, {5, 2, 9}, {6, 2, 13}, {7, 2, 17},
    {7, 3, 21}, {7, 4, 29}, {7, 5, 45}, {7, 6, 77},
    {7, 32, 141}};
const size_t npdf_jbig2_huffman_table_b11_size = 13;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b12[] = {
    {1, 0, 1}, {2, 0, 2}, {3, 1, 3}, {5, 0, 5},
    {5, 1, 6}, {6, 1, 8}, {7, 0, 10}, {7, 1, 11},
    {7, 2, 13}, {7, 3, 17}, {7, 4, 25}, {8, 5, 41},
    {8, 32, 73}};
const size_t npdf_jbig2_huffman_table_b12_size = 13;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b13[] = {
    {1, 0, 1}, {3, 0, 2}, {4, 0, 3}, {5, 0, 4},
    {4, 1, 5}, {3, 3, 7}, {6, 1, 15}, {6, 2, 17},
    {6, 3, 21}, {6, 4, 29}, {6, 5, 45}, {7, 6, 77},
    {7, 32, 141}};
const size_t npdf_jbig2_huffman_table_b13_size = 13;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b14[] = {
    {3, 0, -2}, {3, 0, -1}, {1, 0, 0}, {3, 0, 1}, {3, 0, 2}};
const size_t npdf_jbig2_huffman_table_b14_size = 5;

const npdf_jbig2_table_line npdf_jbig2_huffman_table_b15[] = {
    {7, 4, -24}, {6, 2, -8}, {5, 1, -4}, {4, 0, -2},
    {3, 0, -1}, {1, 0, 0}, {3, 0, 1}, {4, 0, 2},
    {5, 1, 3}, {6, 2, 5}, {7, 4, 9}, {7, 32, -25},
    {7, 32, 25}};
const size_t npdf_jbig2_huffman_table_b15_size = 13;

static int32_t align_to_boundary32(int32_t value) {
  return (value + 31) & ~31;
}

static int bit_index_to_byte(int index) {
  return index / 8;
}

static uint32_t min_u32(uint32_t a, uint32_t b) {
  return a < b ? a : b;
}

static size_t min_size(size_t a, size_t b) {
  return a < b ? a : b;
}

static uint32_t bitstream_length_bits(const npdf_jbig2_bitstream* stream) {
  if (!stream) {
    return 0;
  }
  if (stream->size > UINT32_MAX / 8u) {
    return UINT32_MAX;
  }
  return (uint32_t)stream->size * 8u;
}

static void bitstream_advance_bit(npdf_jbig2_bitstream* stream) {
  if (stream->bit_idx == 7u) {
    ++stream->byte_idx;
    stream->bit_idx = 0;
  } else {
    ++stream->bit_idx;
  }
}

__unsafe static void bitstream_set_data(npdf_jbig2_bitstream* stream,
                                        const uint8_t* data, size_t count) {
  stream->size = count;
  stream->data = NPDF_VIEW(const uint8_t*, data, count);
}

void npdf_jbig2_bitstream_init(
    npdf_jbig2_bitstream* stream,
    const uint8_t* data,
    size_t size,
    uint64_t key) {
  size_t count;
  if (!stream) {
    return;
  }
  count = min_size(size, (size_t)NPDF_JBIG2_MAX_STREAM_SIZE);
  bitstream_set_data(stream, data, count);
  stream->byte_idx = 0;
  stream->bit_idx = 0;
  stream->key = key;
}

int npdf_jbig2_bitstream_in_bounds(const npdf_jbig2_bitstream* stream) {
  return stream && stream->byte_idx < stream->size;
}

int32_t npdf_jbig2_bitstream_read_bits_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t bits,
    uint32_t* out_value) {
  uint32_t bit_pos;
  uint32_t read_bits;
  if (!stream || !out_value || !npdf_jbig2_bitstream_in_bounds(stream)) {
    return -1;
  }
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  if (!d) return -1;
  bit_pos = npdf_jbig2_bitstream_bit_position(stream);
  if (bit_pos > bitstream_length_bits(stream)) {
    return -1;
  }
  read_bits = bit_pos + bits <= bitstream_length_bits(stream)
                  ? bits
                  : bitstream_length_bits(stream) - bit_pos;
  *out_value = 0;
  while (read_bits > 0) {
    const uint8_t* _Nullable __bidi_indexable cur = npdf_jbig2_bitstream_data(stream);
    if (!cur) return -1;
    uint8_t byte = cur[stream->byte_idx];
    *out_value = (*out_value << 1) | ((byte >> (7u - stream->bit_idx)) & 1u);
    bitstream_advance_bit(stream);
    --read_bits;
  }
  return 0;
}

int32_t npdf_jbig2_bitstream_read_bits_i32(
    npdf_jbig2_bitstream* stream,
    uint32_t bits,
    int32_t* out_value) {
  uint32_t value = 0;
  int32_t status = npdf_jbig2_bitstream_read_bits_u32(stream, bits, &value);
  if (status == 0 && out_value) {
    *out_value = (int32_t)value;
  }
  return status;
}

int32_t npdf_jbig2_bitstream_read_bit_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_value) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  if (!d || !out_value || !npdf_jbig2_bitstream_in_bounds(stream)) {
    return -1;
  }
  *out_value = (d[stream->byte_idx] >> (7u - stream->bit_idx)) & 1u;
  bitstream_advance_bit(stream);
  return 0;
}

int32_t npdf_jbig2_bitstream_read_bit_bool(
    npdf_jbig2_bitstream* stream,
    uint8_t* out_value) {
  uint32_t value = 0;
  int32_t status = npdf_jbig2_bitstream_read_bit_u32(stream, &value);
  if (status == 0 && out_value) {
    *out_value = value ? 1u : 0u;
  }
  return status;
}

int32_t npdf_jbig2_bitstream_read_byte(
    npdf_jbig2_bitstream* stream,
    uint8_t* out_value) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  if (!d || !out_value || !npdf_jbig2_bitstream_in_bounds(stream)) {
    return -1;
  }
  *out_value = d[stream->byte_idx++];
  return 0;
}

int32_t npdf_jbig2_bitstream_read_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_value) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  if (!d || !out_value || stream->byte_idx + 3u >= stream->size) {
    return -1;
  }
  *out_value = ((uint32_t)d[stream->byte_idx] << 24) |
               ((uint32_t)d[stream->byte_idx + 1] << 16) |
               ((uint32_t)d[stream->byte_idx + 2] << 8) |
               (uint32_t)d[stream->byte_idx + 3];
  stream->byte_idx += 4;
  return 0;
}

int32_t npdf_jbig2_bitstream_read_u16(
    npdf_jbig2_bitstream* stream,
    uint16_t* out_value) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  if (!d || !out_value || stream->byte_idx + 1u >= stream->size) {
    return -1;
  }
  *out_value =
      (uint16_t)(((uint16_t)d[stream->byte_idx] << 8) |
                 (uint16_t)d[stream->byte_idx + 1]);
  stream->byte_idx += 2;
  return 0;
}

void npdf_jbig2_bitstream_align_byte(npdf_jbig2_bitstream* stream) {
  if (stream && stream->bit_idx != 0u) {
    npdf_jbig2_bitstream_add_offset(stream, 1);
    stream->bit_idx = 0;
  }
}

uint8_t npdf_jbig2_bitstream_current_byte(const npdf_jbig2_bitstream* stream) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  return d && npdf_jbig2_bitstream_in_bounds(stream) ? d[stream->byte_idx] : 0u;
}

void npdf_jbig2_bitstream_inc_byte(npdf_jbig2_bitstream* stream) {
  npdf_jbig2_bitstream_add_offset(stream, 1);
}

uint8_t npdf_jbig2_bitstream_current_byte_arith(const npdf_jbig2_bitstream* stream) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  return d && npdf_jbig2_bitstream_in_bounds(stream) ? d[stream->byte_idx] : 0xffu;
}

uint8_t npdf_jbig2_bitstream_next_byte_arith(const npdf_jbig2_bitstream* stream) {
  const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
  return d && stream->byte_idx + 1u < stream->size ? d[stream->byte_idx + 1] : 0xffu;
}

uint32_t npdf_jbig2_bitstream_offset(const npdf_jbig2_bitstream* stream) {
  return stream ? stream->byte_idx : 0;
}

void npdf_jbig2_bitstream_set_offset(npdf_jbig2_bitstream* stream, uint32_t offset) {
  if (!stream) {
    return;
  }
  stream->byte_idx = min_u32(offset, stream->size > UINT32_MAX ? UINT32_MAX : (uint32_t)stream->size);
}

void npdf_jbig2_bitstream_add_offset(npdf_jbig2_bitstream* stream, uint32_t delta) {
  if (!stream) {
    return;
  }
  if (delta > UINT32_MAX - stream->byte_idx) {
    stream->byte_idx = stream->size > UINT32_MAX ? UINT32_MAX : (uint32_t)stream->size;
    return;
  }
  npdf_jbig2_bitstream_set_offset(stream, stream->byte_idx + delta);
}

uint32_t npdf_jbig2_bitstream_bit_position(const npdf_jbig2_bitstream* stream) {
  return stream ? (stream->byte_idx << 3) + stream->bit_idx : 0;
}

void npdf_jbig2_bitstream_set_bit_position(npdf_jbig2_bitstream* stream, uint32_t bit_pos) {
  if (!stream) {
    return;
  }
  stream->byte_idx = bit_pos >> 3;
  stream->bit_idx = bit_pos & 7u;
}

const uint8_t* _Nullable npdf_jbig2_bitstream_pointer(const npdf_jbig2_bitstream* stream) {
  __unsafe {
    const uint8_t* __bidi_indexable d = npdf_jbig2_bitstream_data(stream);
    return d && stream->byte_idx <= stream->size ? d + stream->byte_idx : NULL;
  }
}

uint32_t npdf_jbig2_bitstream_bytes_left(const npdf_jbig2_bitstream* stream) {
  if (!stream || stream->byte_idx > stream->size) {
    return 0;
  }
  if (stream->size - stream->byte_idx > UINT32_MAX) {
    return UINT32_MAX;
  }
  return (uint32_t)(stream->size - stream->byte_idx);
}

static int image_line_offset(const npdf_jbig2_image* image, int32_t y, size_t* out_offset) {
  if (!image || !npdf_jbig2_image_data(image) || y < 0 || y >= image->height) {
    return 0;
  }
  *out_offset = (size_t)y * (size_t)image->stride;
  return 1;
}

int npdf_jbig2_image_valid_size(int32_t width, int32_t height) {
  return width > 0 && width <= NPDF_JBIG2_MAX_IMAGE_SIZE &&
         height > 0 && height <= NPDF_JBIG2_MAX_IMAGE_SIZE;
}

/* State the counted field and its owner together in one audited place. */
__unsafe static void image_set_data(npdf_jbig2_image* image,
                                    uint8_t *_Owned _Nullable buf, size_t size) {
  uint8_t *_Unchecked v = _Take(buf);
  image->data_size = size;
  image->data = NPDF_VIEW(uint8_t *, v, size);
}

__unsafe static void image_set_borrowed_data(npdf_jbig2_image* image,
                                             uint8_t* data, size_t size) {
  image->data_size = size;
  image->data = NPDF_VIEW(uint8_t *, data, size);
}

static void image_init_fields(npdf_jbig2_image* image) {
  image->data_size = 0;
  image->data = NULL;
  image->owns_data = 0;
  image->width = 0;
  image->height = 0;
  image->stride = 0;
}

/* Transfer ownership without copying a pointer-holding struct by value. */
static void image_move(npdf_jbig2_image* dst, npdf_jbig2_image* src) {
  dst->data_size = src->data_size;
  dst->data = src->data;
  dst->owns_data = src->owns_data;
  dst->width = src->width;
  dst->height = src->height;
  dst->stride = src->stride;
  image_init_fields(src);
}

int npdf_jbig2_image_init(
    npdf_codec_ctx* context,
    npdf_jbig2_image* image,
    int32_t width,
    int32_t height) {
  int32_t stride_pixels;
  size_t total_bytes, got = 0;
  uint8_t *_Owned _Nullable buf;
  if (!context || !image) {
    return 0;
  }
  image_init_fields(image);
  if (width <= 0 || height <= 0 || width > INT_MAX - 31) {
    return 0;
  }
  stride_pixels = align_to_boundary32(width);
  if (height > (INT_MAX - 31) / stride_pixels) {
    return 0;
  }
  image->width = width;
  image->height = height;
  image->stride = stride_pixels / 8;
  image->owns_data = 1;
  total_bytes = (size_t)image->stride * (size_t)image->height;
  buf = npdf_jbig2_alloc_bytes(&context->allocator, total_bytes, &got);
  if (!buf || got != total_bytes) {
    npdf_codec_free(&context->allocator, buf);
    image_init_fields(image);
    return 0;
  }
  image_set_data(image, buf, got);
  {
    uint8_t* _Nullable __bidi_indexable d = npdf_jbig2_image_data(image);
    if (!d || got != total_bytes) return 0;
    npdf_memset_bytes(d, 0, total_bytes);
  }
  return 1;
}

int npdf_jbig2_image_init_external(
    npdf_jbig2_image* image,
    int32_t width,
    int32_t height,
    int32_t stride,
    uint8_t* data) {
  int32_t stride_pixels;
  if (!image) {
    return 0;
  }
  image_init_fields(image);
  if (width < 0 || height < 0 || stride < 0 || stride % 4 != 0) {
    return 0;
  }
  stride_pixels = 8 * stride;
  if (stride_pixels < width || (stride_pixels > 0 && height > (INT_MAX - 31) / stride_pixels)) {
    return 0;
  }
  if (stride > 0 && height > 0 && !data) {
    return 0;
  }
  size_t count = (size_t)stride * (size_t)height;
  image_init_fields(image);
  image_set_borrowed_data(image, data, count);
  image->width = width;
  image->height = height;
  image->stride = stride;
  image->owns_data = 0;
  return 1;
}

void npdf_jbig2_image_destroy(npdf_codec_ctx* context, npdf_jbig2_image* image) {
  uint8_t* _Unchecked p = NULL;
  if (!image) {
    return;
  }
  if (image->owns_data) p = image->data;
  image_init_fields(image);
  if (context) jbig2_free_raw_bytes(&context->allocator, p);
}

int npdf_jbig2_image_copy(
    npdf_codec_ctx* context,
    npdf_jbig2_image* out_image,
    const npdf_jbig2_image* source) {
  size_t total_bytes;
  if (!context || !out_image || !source || !source->data ||
      !npdf_jbig2_image_init(context, out_image, source->width, source->height)) {
    return 0;
  }
  total_bytes = (size_t)source->stride * (size_t)source->height;
  {
    uint8_t* _Nullable __bidi_indexable dst = npdf_jbig2_image_data(out_image);
    const uint8_t* _Nullable __bidi_indexable src = npdf_jbig2_image_data(source);
    if (!dst || !src || total_bytes > out_image->data_size || total_bytes > source->data_size) {
      return 0;
    }
    npdf_memcpy_bytes(dst, src, total_bytes);
  }
  return 1;
}

const uint8_t* _Nullable npdf_jbig2_image_get_line_const(const npdf_jbig2_image* image, int32_t y) {
  __unsafe {
    size_t offset = 0;
    const uint8_t* __bidi_indexable d = npdf_jbig2_image_data(image);
    return d && image_line_offset(image, y, &offset) ? d + offset : NULL;
  }
}

uint8_t* _Nullable npdf_jbig2_image_get_line(npdf_jbig2_image* image, int32_t y) {
  __unsafe {
    size_t offset = 0;
    uint8_t* __bidi_indexable d = npdf_jbig2_image_data(image);
    return d && image_line_offset(image, y, &offset) ? d + offset : NULL;
  }
}

int npdf_jbig2_image_get_pixel(const npdf_jbig2_image* image, int32_t x, int32_t y) {
  const uint8_t* line;
  int32_t byte_index;
  if (!image || x < 0 || x >= image->width) {
    return 0;
  }
  line = npdf_jbig2_image_get_line_const(image, y);
  if (!line) {
    return 0;
  }
  byte_index = bit_index_to_byte(x);
  {
    const uint8_t* __bidi_indexable lv = jbig2_view_const(line, image->stride);
    return (lv[byte_index] >> (7 - (x & 7))) & 1;
  }
}

void npdf_jbig2_image_set_pixel(npdf_jbig2_image* image, int32_t x, int32_t y, int value) {
  uint8_t* line;
  int32_t byte_index;
  uint8_t mask;
  if (!image || x < 0 || x >= image->width) {
    return;
  }
  line = npdf_jbig2_image_get_line(image, y);
  if (!line) {
    return;
  }
  byte_index = bit_index_to_byte(x);
  mask = (uint8_t)(1u << (7 - (x & 7)));
  {
    uint8_t* __bidi_indexable lv = jbig2_view_mut(line, image->stride);
    if (value) {
      lv[byte_index] |= mask;
    } else {
      lv[byte_index] &= (uint8_t)~mask;
    }
  }
}

void npdf_jbig2_image_copy_line(npdf_jbig2_image* image, int32_t dest_y, int32_t src_y) {
  uint8_t* dest = npdf_jbig2_image_get_line(image, dest_y);
  const uint8_t* src = npdf_jbig2_image_get_line_const(image, src_y);
  if (!dest || !image) {
    return;
  }
  {
    uint8_t* __bidi_indexable dv = jbig2_view_mut(dest, image->stride);
    if (!src) {
      npdf_memset_bytes(dv, 0, (size_t)image->stride);
      return;
    }
    const uint8_t* __bidi_indexable sv = jbig2_view_const(src, image->stride);
    npdf_memcpy_bytes(dv, sv, (size_t)image->stride);
  }
}

void npdf_jbig2_image_fill(npdf_jbig2_image* image, int value) {
  uint8_t* __bidi_indexable d = npdf_jbig2_image_data(image);
  if (!d || image->width <= 0 || image->height <= 0 ||
      (size_t)image->stride * (size_t)image->height > image->data_size) {
    return;
  }
  npdf_memset_bytes(d, value ? 0xff : 0, (size_t)image->stride * (size_t)image->height);
}

int npdf_jbig2_image_expand(
    npdf_codec_ctx* context,
    npdf_jbig2_image* image,
    int32_t height,
    int value) {
  size_t old_bytes;
  size_t new_bytes;
  size_t got = 0;
  uint8_t *_Owned _Nullable resized;
  if (!context || !image || height <= image->height || height > NPDF_JBIG2_MAX_IMAGE_SIZE ||
      !image->owns_data) {
    return 0;
  }
  old_bytes = (size_t)image->stride * (size_t)image->height;
  if (!npdf_size_mul((size_t)image->stride, (size_t)height, &new_bytes) ||
      new_bytes < old_bytes) {
    return 0;
  }
  resized = jbig2_realloc_raw_bytes(&context->allocator, image->data, new_bytes, &got);
  if (!resized || got != new_bytes) {
    npdf_codec_free(&context->allocator, resized);
    return 0;
  }
  npdf_memset_bytes(resized + old_bytes, value ? 0xff : 0, new_bytes - old_bytes);
  image_set_data(image, resized, got);
  image->height = height;
  return 1;
}

static int compose_pixel(npdf_jbig2_compose_op op, int source, int dest) {
  switch (op) {
    case NPDF_JBIG2_COMPOSE_OR:
      return source | dest;
    case NPDF_JBIG2_COMPOSE_AND:
      return source & dest;
    case NPDF_JBIG2_COMPOSE_XOR:
      return source ^ dest;
    case NPDF_JBIG2_COMPOSE_XNOR:
      return !(source ^ dest);
    case NPDF_JBIG2_COMPOSE_REPLACE:
    default:
      return source;
  }
}

int npdf_jbig2_image_compose_from(
    npdf_jbig2_image* dest,
    int64_t x,
    int64_t y,
    const npdf_jbig2_image* source,
    npdf_jbig2_compose_op op) {
  int64_t src_left = 0;
  int64_t src_top = 0;
  int64_t dest_left;
  int64_t dest_top;
  int64_t copy_width;
  int64_t copy_height;
  int32_t row;
  int32_t col;
  if (!dest || !dest->data || !source || !source->data) {
    return 0;
  }
  /* Clip in 64-bit: region offsets come from the stream and may be far
   * outside the page (truncating them to int32 produced a bogus origin and a
   * huge, slow out-of-page walk). */
  dest_left = x;
  dest_top = y;
  if (dest_left < 0) {
    src_left = -dest_left;
    dest_left = 0;
  }
  if (dest_top < 0) {
    src_top = -dest_top;
    dest_top = 0;
  }
  if (src_left >= source->width || src_top >= source->height ||
      dest_left >= dest->width || dest_top >= dest->height) {
    return 1;
  }
  copy_width = (int64_t)source->width - src_left;
  copy_height = (int64_t)source->height - src_top;
  if (dest_left + copy_width > dest->width) {
    copy_width = (int64_t)dest->width - dest_left;
  }
  if (dest_top + copy_height > dest->height) {
    copy_height = (int64_t)dest->height - dest_top;
  }
  if (copy_width <= 0 || copy_height <= 0) {
    return 1;
  }
  for (row = 0; row < copy_height; ++row) {
    for (col = 0; col < copy_width; ++col) {
      int source_pixel = npdf_jbig2_image_get_pixel(
          source, (int32_t)(src_left + col), (int32_t)(src_top + row));
      int dest_x = (int)(dest_left + col);
      int dest_y = (int)(dest_top + row);
      int dest_pixel = npdf_jbig2_image_get_pixel(dest, dest_x, dest_y);
      npdf_jbig2_image_set_pixel(dest, dest_x, dest_y, compose_pixel(op, source_pixel, dest_pixel));
    }
  }
  return 1;
}

__unsafe static npdf_jbig2_image *_Owned _Nullable __counted_by_or_null(*out_cap)
grow_image_array(
    npdf_codec_ctx* context,
    npdf_jbig2_image *_Owned _Nullable old,
    size_t capacity,
    size_t required,
    size_t *out_cap) {
  npdf_jbig2_image *_Owned _Nullable resized;
  size_t new_capacity, i;
  *out_cap = capacity;
  if (required <= capacity) {
    return old ? NPDF_VIEW(npdf_jbig2_image *, old, capacity) : NULL;
  }
  new_capacity = capacity == 0 ? 4 : capacity * 2;
  while (new_capacity < required) {
    size_t doubled = new_capacity * 2;
    if (doubled < new_capacity) return NULL;
    new_capacity = doubled;
  }
  resized = npdf_jbig2_realloc_images(&context->allocator, old, new_capacity, out_cap);
  if (!resized || *out_cap != new_capacity) {
    npdf_codec_free(&context->allocator, resized);
    return NULL;
  }
  for (i = capacity; i < *out_cap; ++i) {
    npdf_jbig2_image_init_external(&resized[i], 0, 0, 0, NULL);
  }
  return resized;
}

__unsafe void npdf_jbig2_symbol_dict_init(npdf_jbig2_symbol_dict* dict) {
  if (dict) {
    dict->count = 0;
    dict->capacity = 0;
    dict->images = NULL;
  }
}

void npdf_jbig2_symbol_dict_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* dict) {
  size_t i;
  if (!dict) {
    return;
  }
  if (dict->images) {
    for (i = 0; i < dict->count; ++i) {
      npdf_jbig2_image_destroy(context, &dict->images[i]);
    }
  }
  if (context) {
    jbig2_free_image(&context->allocator, _Take(dict->images));
  }
  npdf_jbig2_symbol_dict_init(dict);
}

int npdf_jbig2_symbol_dict_add_image(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* dict,
    const npdf_jbig2_image* image) {
  size_t got = 0;
  npdf_jbig2_image *_Owned _Nullable arr;
  if (!context || !dict || !image) return 0;
  arr = grow_image_array(context, _Take(dict->images), dict->capacity, dict->count + 1, &got);
  if (!arr) return 0;
  dict->capacity = got;
  dict->images = arr;
  if (!dict->images || !npdf_jbig2_image_copy(context, &dict->images[dict->count], image)) {
    return 0;
  }
  dict->count++;
  return 1;
}

int npdf_jbig2_symbol_dict_deep_copy(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* out_dict,
    const npdf_jbig2_symbol_dict* source) {
  size_t i;
  if (!context || !out_dict || !source) {
    return 0;
  }
  const npdf_jbig2_image *_Nullable __bidi_indexable srcs;
  npdf_jbig2_symbol_dict_init(out_dict);
  srcs = source->images;
  if (source->count > 0 && !srcs) return 0;
  if (srcs) {
    for (i = 0; i < source->count; ++i) {
      if (!npdf_jbig2_symbol_dict_add_image(context, out_dict, &srcs[i])) {
        npdf_jbig2_symbol_dict_destroy(context, out_dict);
        return 0;
      }
    }
  }
  return 1;
}

size_t npdf_jbig2_symbol_dict_count(const npdf_jbig2_symbol_dict* dict) {
  return dict ? dict->count : 0;
}

npdf_jbig2_image* _Nullable npdf_jbig2_symbol_dict_get(
    npdf_jbig2_symbol_dict* dict,
    size_t index) {
  return dict && dict->images && index < dict->count ? &dict->images[index] : NULL;
}

const npdf_jbig2_image* _Nullable npdf_jbig2_symbol_dict_get_const(
    const npdf_jbig2_symbol_dict* dict,
    size_t index) {
  return dict && dict->images && index < dict->count ? &dict->images[index] : NULL;
}

__unsafe void npdf_jbig2_pattern_dict_init(npdf_jbig2_pattern_dict* dict) {
  if (dict) {
    dict->count = 0;
    dict->capacity = 0;
    dict->patterns = NULL;
    dict->width = 0;
    dict->height = 0;
  }
}

void npdf_jbig2_pattern_dict_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_pattern_dict* dict) {
  size_t i;
  if (!dict) {
    return;
  }
  if (dict->patterns) {
    for (i = 0; i < dict->count; ++i) {
      npdf_jbig2_image_destroy(context, &dict->patterns[i]);
    }
  }
  if (context) {
    jbig2_free_image(&context->allocator, _Take(dict->patterns));
  }
  npdf_jbig2_pattern_dict_init(dict);
}

int npdf_jbig2_pattern_dict_add(
    npdf_codec_ctx* context,
    npdf_jbig2_pattern_dict* dict,
    const npdf_jbig2_image* pattern) {
  size_t got = 0;
  npdf_jbig2_image *_Owned _Nullable arr;
  if (!context || !dict || !pattern) return 0;
  arr = grow_image_array(context, _Take(dict->patterns), dict->capacity, dict->count + 1, &got);
  if (!arr) return 0;
  dict->capacity = got;
  dict->patterns = arr;
  if (!dict->patterns || !npdf_jbig2_image_copy(context, &dict->patterns[dict->count], pattern)) {
    return 0;
  }
  dict->count++;
  return 1;
}

void npdf_jbig2_pattern_dict_set_dimensions(
    npdf_jbig2_pattern_dict* dict,
    uint32_t width,
    uint32_t height) {
  if (!dict) {
    return;
  }
  dict->width = width;
  dict->height = height;
}

size_t npdf_jbig2_pattern_dict_count(const npdf_jbig2_pattern_dict* dict) {
  return dict ? dict->count : 0;
}

npdf_jbig2_image* _Nullable npdf_jbig2_pattern_dict_get(
    npdf_jbig2_pattern_dict* dict,
    size_t index) {
  return dict && dict->patterns && index < dict->count ? &dict->patterns[index] : NULL;
}

const npdf_jbig2_image* _Nullable npdf_jbig2_pattern_dict_get_const(
    const npdf_jbig2_pattern_dict* dict,
    size_t index) {
  return dict && dict->patterns && index < dict->count ? &dict->patterns[index] : NULL;
}

__unsafe static void jbig2_segment_init_fields(npdf_jbig2_segment* segment) {
  segment->number = 0;
  segment->type = 0;
  segment->page_association_size = 0;
  segment->deferred_non_retain = 0;
  segment->referred_to_segment_count = 0;
  segment->referred_to_segment_capacity = 0;
  segment->referred_to_segment_numbers = NULL;
  segment->page_association = 0;
  segment->data_length = 0;
  segment->header_length = 0;
  segment->data_offset = 0;
  segment->key = 0;
  segment->state = NPDF_JBIG2_SEGMENT_HEADER_UNPARSED;
  segment->result_type = NPDF_JBIG2_VOID_POINTER;
  segment->symbol_dict = NULL;
  segment->pattern_dict = NULL;
  segment->image = NULL;
  segment->huffman_table = NULL;
}

void npdf_jbig2_segment_init(npdf_jbig2_segment* segment) {
  if (segment) jbig2_segment_init_fields(segment);
}

__unsafe void npdf_jbig2_segment_destroy(
    npdf_codec_ctx* context, npdf_jbig2_segment *_Empties segment) {
  uint32_t *_Owned _Nullable refs;
  npdf_jbig2_symbol_dict *_Owned _Nullable symbol_dict;
  npdf_jbig2_pattern_dict *_Owned _Nullable pattern_dict;
  npdf_jbig2_image *_Owned _Nullable image;
  struct npdf_jbig2_huffman_table *_Owned _Nullable huffman;
  if (!segment) {
    return;
  }
  refs = _Take(segment->referred_to_segment_numbers);
  symbol_dict = _Take(segment->symbol_dict);
  pattern_dict = _Take(segment->pattern_dict);
  image = _Take(segment->image);
  huffman = _Take(segment->huffman_table);
  jbig2_segment_init_fields(segment);
  if (symbol_dict) {
    npdf_jbig2_symbol_dict_destroy(context, symbol_dict);
    jbig2_free_symbol_dict(context ? &context->allocator : NULL, symbol_dict);
  }
  if (pattern_dict) {
    npdf_jbig2_pattern_dict_destroy(context, pattern_dict);
    jbig2_free_pattern_dict(context ? &context->allocator : NULL, pattern_dict);
  }
  if (image) {
    npdf_jbig2_image_destroy(context, image);
    jbig2_free_image(context ? &context->allocator : NULL, image);
  }
  if (huffman) {
    npdf_jbig2_huffman_table_destroy(context, huffman);
    jbig2_free_huffman_table(context ? &context->allocator : NULL, huffman);
  }
  npdf_codec_free(context ? &context->allocator : &kJbig2DefaultAllocator, refs);
}

int npdf_jbig2_segment_set_referred_count(
    npdf_codec_ctx* context,
    npdf_jbig2_segment* segment,
    int32_t count) {
  uint32_t *_Owned _Nullable numbers = NULL;
  size_t got = 0;
  if (!context || !segment || count < 0 || count > 64) {
    return 0;
  }
  if (count > 0) {
    numbers = npdf_jbig2_alloc_u32(&context->allocator, (size_t)count, &got);
    if (!numbers || got != (size_t)count) {
      npdf_codec_free(&context->allocator, numbers);
      return 0;
    }
    for (size_t i = 0; i < got; ++i) numbers[i] = 0;
  }
  npdf_codec_free(&context->allocator, _Take(segment->referred_to_segment_numbers));
  segment->referred_to_segment_capacity = (size_t)count;
  segment->referred_to_segment_numbers = numbers;
  segment->referred_to_segment_count = count;
  return 1;
}

int npdf_jbig2_segment_parse_header(
    npdf_codec_ctx* context,
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_segment* segment) {
  uint8_t flags = 0;
  uint8_t ref_count_byte = 0;
  int32_t ref_count = 0;
  int ref_size;
  int32_t i;

  if (!context || !stream || !segment) {
    return 0;
  }
  npdf_jbig2_segment_destroy(context, segment);
  npdf_jbig2_segment_init(segment);

  if (npdf_jbig2_bitstream_read_u32(stream, &segment->number) != 0 ||
      npdf_jbig2_bitstream_read_byte(stream, &flags) != 0 ||
      npdf_jbig2_bitstream_read_byte(stream, &ref_count_byte) != 0) {
    segment->state = NPDF_JBIG2_SEGMENT_ERROR;
    return 0;
  }
  segment->type = (uint8_t)(flags & 0x3fu);
  segment->page_association_size = (uint8_t)((flags >> 6) & 1u);
  segment->deferred_non_retain = (uint8_t)((flags >> 7) & 1u);

  if ((ref_count_byte & 0xe0u) == 0xe0u) {
    uint32_t long_count = 0;
    uint32_t padding;
    if (npdf_jbig2_bitstream_read_u32(stream, &long_count) != 0) {
      segment->state = NPDF_JBIG2_SEGMENT_ERROR;
      return 0;
    }
    ref_count = (int32_t)(long_count & 0x1fffffffu);
    padding = ((uint32_t)ref_count + 9u) % 4u;
    if (padding > 0u) {
      npdf_jbig2_bitstream_add_offset(stream, 4u - padding);
    }
  } else {
    ref_count = (int32_t)((ref_count_byte >> 5) & 0x07u);
  }

  if (!npdf_jbig2_segment_set_referred_count(context, segment, ref_count) ||
      (ref_count > 0 && !segment->referred_to_segment_numbers)) {
    segment->state = NPDF_JBIG2_SEGMENT_ERROR;
    return 0;
  }

  uint32_t *_Nullable __bidi_indexable refs = segment->referred_to_segment_numbers;
  if (ref_count > 0 && !refs) {
    segment->state = NPDF_JBIG2_SEGMENT_ERROR;
    return 0;
  }
  ref_size = segment->number <= 256u ? 1 : (segment->number <= 65536u ? 2 : 4);
  if (refs) {
    for (i = 0; i < ref_count; ++i) {
      if (ref_size == 1) {
        uint8_t value = 0;
        if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
          segment->state = NPDF_JBIG2_SEGMENT_ERROR;
          return 0;
        }
        refs[i] = value;
      } else if (ref_size == 2) {
        uint16_t value = 0;
        if (npdf_jbig2_bitstream_read_u16(stream, &value) != 0) {
          segment->state = NPDF_JBIG2_SEGMENT_ERROR;
          return 0;
        }
        refs[i] = value;
      } else {
        if (npdf_jbig2_bitstream_read_u32(stream, &refs[i]) != 0) {
          segment->state = NPDF_JBIG2_SEGMENT_ERROR;
          return 0;
        }
      }
    }
  }

  if (segment->page_association_size) {
    if (npdf_jbig2_bitstream_read_u32(stream, &segment->page_association) != 0) {
      segment->state = NPDF_JBIG2_SEGMENT_ERROR;
      return 0;
    }
  } else {
    uint8_t page_association = 0;
    if (npdf_jbig2_bitstream_read_byte(stream, &page_association) != 0) {
      segment->state = NPDF_JBIG2_SEGMENT_ERROR;
      return 0;
    }
    segment->page_association = page_association;
  }

  if (npdf_jbig2_bitstream_read_u32(stream, &segment->data_length) != 0) {
    segment->state = NPDF_JBIG2_SEGMENT_ERROR;
    return 0;
  }
  segment->data_offset = npdf_jbig2_bitstream_offset(stream);
  segment->header_length = segment->data_offset;
  if (segment->data_length != 0xffffffffu) {
    if (npdf_jbig2_bitstream_bytes_left(stream) < segment->data_length) {
      segment->state = NPDF_JBIG2_SEGMENT_ERROR;
      return 0;
    }
    npdf_jbig2_bitstream_add_offset(stream, segment->data_length);
  }
  segment->state = NPDF_JBIG2_SEGMENT_DATA_UNPARSED;
  return 1;
}

__unsafe void npdf_jbig2_huffman_table_init(npdf_jbig2_huffman_table* table) {
  if (!table) return;
  table->is_ok = 0;
  table->has_oob = 0;
  table->oob_index = 0;
  table->count = 0;
  table->codes = NULL;
  table->prefix_lengths = NULL;
  table->range_lengths = NULL;
  table->range_lows = NULL;
}

void npdf_jbig2_huffman_table_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table) {
  int *_Owned _Nullable codes, *_Owned _Nullable pl,
      *_Owned _Nullable rl, *_Owned _Nullable low;
  if (!table) {
    return;
  }
  codes = _Take(table->codes);
  pl = _Take(table->prefix_lengths);
  rl = _Take(table->range_lengths);
  low = _Take(table->range_lows);
  const npdf_codec_allocator *a = context ? &context->allocator : &kJbig2DefaultAllocator;
  npdf_codec_free(a, codes);
  npdf_codec_free(a, pl);
  npdf_codec_free(a, rl);
  npdf_codec_free(a, low);
  npdf_jbig2_huffman_table_init(table);
}

__unsafe static void huffman_set_arrays(
    npdf_jbig2_huffman_table* table, int *_Owned _Nullable codes,
    int *_Owned _Nullable pl, int *_Owned _Nullable rl,
    int *_Owned _Nullable low, size_t count) {
  int *_Unchecked c = _Take(codes), *_Unchecked p = _Take(pl);
  int *_Unchecked r = _Take(rl), *_Unchecked l = _Take(low);
  table->count = count;
  table->codes = NPDF_VIEW(int*, c, count);
  table->prefix_lengths = NPDF_VIEW(int*, p, count);
  table->range_lengths = NPDF_VIEW(int*, r, count);
  table->range_lows = NPDF_VIEW(int*, l, count);
}

static int huffman_alloc_arrays(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table,
    size_t count) {
  int *_Owned _Nullable codes, *_Owned _Nullable pl,
      *_Owned _Nullable rl, *_Owned _Nullable low;
  size_t got = 0;
  if (!context || !table || !count) return 0;
  codes = npdf_jbig2_alloc_ints(&context->allocator, count, &got);
  if (!codes || got != count) { npdf_codec_free(&context->allocator, codes); return 0; }
  pl = npdf_jbig2_alloc_ints(&context->allocator, count, &got);
  if (!pl || got != count) {
    npdf_codec_free(&context->allocator, codes);
    npdf_codec_free(&context->allocator, pl);
    return 0;
  }
  rl = npdf_jbig2_alloc_ints(&context->allocator, count, &got);
  if (!rl || got != count) {
    npdf_codec_free(&context->allocator, codes);
    npdf_codec_free(&context->allocator, pl);
    npdf_codec_free(&context->allocator, rl);
    return 0;
  }
  low = npdf_jbig2_alloc_ints(&context->allocator, count, &got);
  if (!low || got != count) {
    npdf_codec_free(&context->allocator, codes);
    npdf_codec_free(&context->allocator, pl);
    npdf_codec_free(&context->allocator, rl);
    npdf_codec_free(&context->allocator, low);
    return 0;
  }
  for (size_t i = 0; i < count; ++i) {
    codes[i] = 0;
    pl[i] = 0;
    rl[i] = 0;
    low[i] = 0;
  }
  huffman_set_arrays(table, codes, pl, rl, low, count);
  return 1;
}

int npdf_jbig2_huffman_table_init_standard(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table,
    const npdf_jbig2_table_line* __counted_by(line_count) lines,
    size_t line_count,
    int has_oob) {
  int max_prefix_length = 0;
  int *_Owned _Nullable length_counts = NULL;
  int *_Owned _Nullable first_codes = NULL;
  int *_Owned _Nullable next_codes = NULL;
  int code = 0;
  size_t i;
  int length;
  if (!context || !table || !lines || line_count == 0) {
    return 0;
  }
  npdf_jbig2_huffman_table_destroy(context, table);
  for (i = 0; i < line_count; ++i) {
    if (lines[i].prefix_length > max_prefix_length) {
      max_prefix_length = lines[i].prefix_length;
    }
  }
  if (max_prefix_length <= 0 || max_prefix_length > 32) {
    return 0;
  }
  size_t scratch_n = (size_t)(max_prefix_length + 1), got = 0;
  length_counts = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!length_counts || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    return 0;
  }
  first_codes = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!first_codes || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_codec_free(&context->allocator, first_codes);
    return 0;
  }
  next_codes = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!next_codes || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_codec_free(&context->allocator, first_codes);
    npdf_codec_free(&context->allocator, next_codes);
    return 0;
  }
  npdf_memset_bytes(length_counts, 0, (size_t)(max_prefix_length + 1) * sizeof(length_counts[0]));
  npdf_memset_bytes(first_codes, 0, (size_t)(max_prefix_length + 1) * sizeof(first_codes[0]));
  npdf_memset_bytes(next_codes, 0, (size_t)(max_prefix_length + 1) * sizeof(next_codes[0]));
  for (i = 0; i < line_count; ++i) {
    if (lines[i].prefix_length > 0) {
      length_counts[lines[i].prefix_length]++;
    }
  }
  for (length = 1; length <= max_prefix_length; ++length) {
    code = (code + length_counts[length - 1]) << 1;
    first_codes[length] = code;
    next_codes[length] = code;
  }
  if (!huffman_alloc_arrays(context, table, line_count) ||
      !table->codes || !table->prefix_lengths || !table->range_lengths ||
      !table->range_lows) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_codec_free(&context->allocator, first_codes);
    npdf_codec_free(&context->allocator, next_codes);
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  table->has_oob = has_oob ? 1u : 0u;
  for (i = 0; i < line_count; ++i) {
    int prefix_length = lines[i].prefix_length;
    if (prefix_length > 0 && prefix_length <= max_prefix_length) {
      table->codes[i] = next_codes[prefix_length]++;
    }
    table->prefix_lengths[i] = prefix_length;
    table->range_lengths[i] = lines[i].range_length;
    table->range_lows[i] = lines[i].range_low;
    if (has_oob && i == line_count - 1) {
      table->oob_index = i;
    }
  }
  table->is_ok = 1;
  npdf_codec_free(&context->allocator, length_counts);
  npdf_codec_free(&context->allocator, first_codes);
  npdf_codec_free(&context->allocator, next_codes);
  return 1;
}

int npdf_jbig2_huffman_table_init_encoded(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table,
    npdf_jbig2_bitstream* stream) {
  uint32_t ht_oob = 0;
  uint32_t entry_count_u32 = 0;
  size_t entry_count;
  int max_prefix_length = 0;
  int *_Owned _Nullable length_counts = NULL;
  int *_Owned _Nullable first_codes = NULL;
  int *_Owned _Nullable next_codes = NULL;
  int code = 0;
  size_t i;
  int length;
  if (!context || !table || !stream ||
      npdf_jbig2_bitstream_read_bit_u32(stream, &ht_oob) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &entry_count_u32) != 0 ||
      entry_count_u32 == 0u || entry_count_u32 > 65535u) {
    return 0;
  }
  entry_count = (size_t)entry_count_u32;
  npdf_jbig2_huffman_table_destroy(context, table);
  if (!huffman_alloc_arrays(context, table, entry_count) ||
      !table->codes || !table->prefix_lengths || !table->range_lengths ||
      !table->range_lows) {
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  table->has_oob = ht_oob ? 1u : 0u;
  for (i = 0; i < entry_count; ++i) {
    int32_t prefix_length = 0;
    uint32_t bit = 0;
    uint32_t len_len = 0;
    int j;
    if (i > 0) {
      if (npdf_jbig2_bitstream_read_bit_u32(stream, &bit) != 0) {
        npdf_jbig2_huffman_table_destroy(context, table);
        return 0;
      }
      if (bit == 0u) {
        table->prefix_lengths[i] = table->prefix_lengths[i - 1u];
        continue;
      }
    }
    for (j = 0; j < 5; ++j) {
      if (npdf_jbig2_bitstream_read_bit_u32(stream, &bit) != 0) {
        npdf_jbig2_huffman_table_destroy(context, table);
        return 0;
      }
      if (bit == 0u) {
        len_len = (uint32_t)(j + 1);
        break;
      }
    }
    if (len_len == 0u) {
      len_len = 5u;
    }
    if (npdf_jbig2_bitstream_read_bits_i32(stream, len_len, &prefix_length) != 0 ||
        prefix_length < 0 || prefix_length > 32) {
      npdf_jbig2_huffman_table_destroy(context, table);
      return 0;
    }
    table->prefix_lengths[i] = prefix_length;
  }

  for (i = 0; i < entry_count; ++i) {
    int32_t range_length = 0;
    int32_t range_low = 0;
    if (npdf_jbig2_bitstream_read_bits_i32(stream, 5, &range_length) != 0 ||
        npdf_jbig2_bitstream_read_bits_i32(stream, 32, &range_low) != 0 ||
        range_length < 0 || range_length > 32) {
      npdf_jbig2_huffman_table_destroy(context, table);
      return 0;
    }
    table->range_lengths[i] = range_length;
    table->range_lows[i] = range_low;
  }

  for (i = 0; i < entry_count; ++i) {
    if (table->prefix_lengths[i] > max_prefix_length) {
      max_prefix_length = table->prefix_lengths[i];
    }
  }
  if (max_prefix_length <= 0 || max_prefix_length > 32) {
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  size_t scratch_n = (size_t)(max_prefix_length + 1), got = 0;
  length_counts = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!length_counts || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  first_codes = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!first_codes || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_codec_free(&context->allocator, first_codes);
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  next_codes = npdf_jbig2_alloc_ints(&context->allocator, scratch_n, &got);
  if (!next_codes || got != scratch_n) {
    npdf_codec_free(&context->allocator, length_counts);
    npdf_codec_free(&context->allocator, first_codes);
    npdf_codec_free(&context->allocator, next_codes);
    npdf_jbig2_huffman_table_destroy(context, table);
    return 0;
  }
  npdf_memset_bytes(length_counts, 0, (size_t)(max_prefix_length + 1) * sizeof(length_counts[0]));
  npdf_memset_bytes(first_codes, 0, (size_t)(max_prefix_length + 1) * sizeof(first_codes[0]));
  npdf_memset_bytes(next_codes, 0, (size_t)(max_prefix_length + 1) * sizeof(next_codes[0]));
  for (i = 0; i < entry_count; ++i) {
    if (table->prefix_lengths[i] > 0) {
      length_counts[table->prefix_lengths[i]]++;
    }
  }
  for (length = 1; length <= max_prefix_length; ++length) {
    code = (code + length_counts[length - 1]) << 1;
    first_codes[length] = code;
    next_codes[length] = code;
  }
  for (i = 0; i < entry_count; ++i) {
    int prefix_length = table->prefix_lengths[i];
    if (prefix_length > 0 && prefix_length <= max_prefix_length) {
      table->codes[i] = next_codes[prefix_length]++;
    }
  }
  if (table->has_oob) {
    table->oob_index = entry_count - 1u;
  }
  table->is_ok = 1;
  npdf_codec_free(&context->allocator, length_counts);
  npdf_codec_free(&context->allocator, first_codes);
  npdf_codec_free(&context->allocator, next_codes);
  return 1;
}

int npdf_jbig2_huffman_table_decode(
    npdf_jbig2_huffman_table* table,
    npdf_jbig2_bitstream* stream,
    int32_t* out_value) {
  int max_prefix_length = 0;
  uint32_t saved_offset;
  uint32_t saved_bit_pos;
  int32_t code = 0;
  int length;
  size_t i;
  if (!table || !stream || !out_value || !table->is_ok || table->count == 0 ||
      !table->codes || !table->prefix_lengths || !table->range_lengths ||
      !table->range_lows) {
    if (out_value) {
      *out_value = 0;
    }
    return -1;
  }
  for (i = 0; i < table->count; ++i) {
    if (table->prefix_lengths[i] > max_prefix_length) {
      max_prefix_length = table->prefix_lengths[i];
    }
  }
  if (max_prefix_length == 0) {
    *out_value = 0;
    return -1;
  }
  saved_offset = npdf_jbig2_bitstream_offset(stream);
  saved_bit_pos = npdf_jbig2_bitstream_bit_position(stream);
  for (length = 1; length <= max_prefix_length; ++length) {
    uint32_t bit = 0;
    if (npdf_jbig2_bitstream_read_bit_u32(stream, &bit) != 0) {
      npdf_jbig2_bitstream_set_offset(stream, saved_offset);
      npdf_jbig2_bitstream_set_bit_position(stream, saved_bit_pos);
      *out_value = 0;
      return -1;
    }
    code = (code << 1) | (int32_t)bit;
    for (i = 0; i < table->count; ++i) {
      if (table->prefix_lengths[i] == length && table->codes[i] == code) {
        int32_t value;
        if (table->has_oob && i == table->oob_index) {
          *out_value = 0;
          return NPDF_JBIG2_OOB;
        }
        value = table->range_lows[i];
        if (table->range_lengths[i] > 0 && table->range_lengths[i] < 32) {
          int32_t extra_bits = 0;
          if (npdf_jbig2_bitstream_read_bits_i32(
                  stream, (uint32_t)table->range_lengths[i], &extra_bits) != 0) {
            *out_value = 0;
            return -1;
          }
          value += extra_bits;
        } else if (table->range_lengths[i] == 32) {
          int32_t extra_bits = 0;
          if (npdf_jbig2_bitstream_read_bits_i32(stream, 32, &extra_bits) != 0) {
            *out_value = 0;
            return -1;
          }
          value = table->range_lows[i] < 0 ? table->range_lows[i] - extra_bits - 1
                                           : table->range_lows[i] + extra_bits;
        }
        *out_value = value;
        return 0;
      }
    }
  }
  npdf_jbig2_bitstream_set_offset(stream, saved_offset);
  npdf_jbig2_bitstream_set_bit_position(stream, saved_bit_pos);
  *out_value = 0;
  return -1;
}

void npdf_jbig2_arith_ctx_init(npdf_jbig2_arith_ctx* context) {
  if (context) {
    context->mps = 0;
    context->index = 0;
  }
}

static int arith_decode_nlps(npdf_jbig2_arith_ctx* context, const npdf_jbig2_qe* qe) {
  int value = context->mps ? 0 : 1;
  if (qe->switch_mps) {
    context->mps = context->mps ? 0u : 1u;
  }
  context->index = qe->nlps;
  return value;
}

static int arith_decode_nmps(npdf_jbig2_arith_ctx* context, const npdf_jbig2_qe* qe) {
  context->index = qe->nmps;
  return context->mps ? 1 : 0;
}

static void arith_byte_in(npdf_jbig2_arith_decoder* decoder) {
  __unsafe {
    if (decoder->b == 0xffu) {
      uint8_t b1 = npdf_jbig2_bitstream_next_byte_arith(
          npdf_jbig2_arith_stream(decoder));
      if (b1 > 0x8fu) {
        decoder->ct = 8;
        if (decoder->marker_decodes == 0) decoder->marker_decodes = 1;
      } else {
        npdf_jbig2_bitstream_inc_byte(decoder->stream);
        decoder->b = b1;
        decoder->c = decoder->c + 0xfe00u - ((uint32_t)decoder->b << 9);
        decoder->ct = 7;
      }
    } else {
      npdf_jbig2_bitstream_inc_byte(decoder->stream);
      decoder->b = npdf_jbig2_bitstream_current_byte_arith(decoder->stream);
      decoder->c = decoder->c + 0xff00u - ((uint32_t)decoder->b << 8);
      decoder->ct = 8;
    }
    if (!npdf_jbig2_bitstream_in_bounds(decoder->stream)) {
      decoder->complete = 1;
    }
  }
}

void npdf_jbig2_arith_decoder_init(
    npdf_jbig2_arith_decoder* decoder,
    npdf_jbig2_bitstream* stream) {
  if (!decoder) {
    return;
  }
  decoder->complete = 0;
  decoder->b = 0;
  decoder->c = 0;
  decoder->a = 0;
  decoder->ct = 0;
  decoder->marker_decodes = 0;
  decoder->stream = stream;
  decoder->b = npdf_jbig2_bitstream_current_byte_arith(stream);
  decoder->c = ((uint32_t)(decoder->b ^ 0xffu)) << 16;
  arith_byte_in(decoder);
  decoder->c <<= 7;
  decoder->ct -= 7;
  decoder->a = NPDF_JBIG2_DEFAULT_A;
}

static void arith_read_value_a(npdf_jbig2_arith_decoder* decoder) {
  do {
    if (decoder->ct == 0) {
      arith_byte_in(decoder);
    }
    decoder->a <<= 1;
    decoder->c <<= 1;
    --decoder->ct;
  } while ((decoder->a & NPDF_JBIG2_DEFAULT_A) == 0);
}

int npdf_jbig2_arith_decode(
    npdf_jbig2_arith_decoder* decoder,
    npdf_jbig2_arith_ctx* context) {
  const npdf_jbig2_qe* qe;
  int value;
  if (!decoder || !context || context->index >= 47u) {
    return 0;
  }
  if (decoder->marker_decodes &&
      ++decoder->marker_decodes > NPDF_JBIG2_MAX_DECODES_PAST_MARKER) {
    decoder->complete = 1;
  }
  qe = &k_qe_table[context->index];
  decoder->a -= qe->qe;
  if ((decoder->c >> 16) < decoder->a) {
    if (decoder->a & NPDF_JBIG2_DEFAULT_A) {
      return context->mps ? 1 : 0;
    }
    value = decoder->a < qe->qe ? arith_decode_nlps(context, qe) : arith_decode_nmps(context, qe);
    arith_read_value_a(decoder);
    return value;
  }
  decoder->c -= decoder->a << 16;
  value = decoder->a < qe->qe ? arith_decode_nmps(context, qe) : arith_decode_nlps(context, qe);
  decoder->a = qe->qe;
  arith_read_value_a(decoder);
  return value;
}

void npdf_jbig2_arith_int_decoder_init(npdf_jbig2_arith_int_decoder* decoder) {
  size_t i;
  if (!decoder) {
    return;
  }
  for (i = 0; i < 512; ++i) {
    npdf_jbig2_arith_ctx_init(&decoder->iax[i]);
  }
}

static int shift_or(int value, int bit) {
  return (value << 1) | bit;
}

static size_t arith_int_decode_bits(npdf_jbig2_arith_decoder* arith_decoder,
                                    npdf_jbig2_arith_ctx* __counted_by(512) contexts,
                                    int* prev) {
  for (size_t depth = 0; depth < 5; ++depth) {
    const int bit = npdf_jbig2_arith_decode(arith_decoder, &contexts[*prev]);
    *prev = shift_or(*prev, bit);
    if (!bit) return depth;
  }
  return 5;
}

int npdf_jbig2_arith_int_decode(
    npdf_jbig2_arith_int_decoder* decoder,
    npdf_jbig2_arith_decoder* arith_decoder,
    int* out_value) {
  int prev = 1;
  int sign;
  size_t decode_index;
  int temp = 0;
  int i;
  int base_value;
  int value;
  if (!decoder || !arith_decoder || !out_value) {
    return 0;
  }
  sign = npdf_jbig2_arith_decode(arith_decoder, &decoder->iax[prev]);
  prev = shift_or(prev, sign);
  decode_index = arith_int_decode_bits(arith_decoder, decoder->iax, &prev);
  for (i = 0; i < k_arith_int_decode_data[decode_index].need_bits; ++i) {
    int bit = npdf_jbig2_arith_decode(arith_decoder, &decoder->iax[prev]);
    prev = shift_or(prev, bit);
    if (prev >= 256) {
      prev = (prev & 511) | 256;
    }
    temp = shift_or(temp, bit);
  }
  base_value = k_arith_int_decode_data[decode_index].value;
  if (temp > 0 && base_value > INT_MAX - temp) {
    *out_value = 0;
    return 0;
  }
  value = base_value + temp;
  if (sign == 1 && value > 0) {
    value = -value;
  }
  *out_value = value;
  return sign != 1 || value != 0;
}

__unsafe int npdf_jbig2_arith_iaid_decoder_init(
    npdf_codec_ctx* context,
    npdf_jbig2_arith_iaid_decoder* decoder,
    uint8_t symbol_code_len) {
  size_t count;
  size_t i;
  if (!context || !decoder || symbol_code_len >= sizeof(size_t) * CHAR_BIT) {
    return 0;
  }
  npdf_jbig2_arith_ctx *_Owned _Nullable iaid;
  size_t got = 0;
  decoder->symbol_code_len = 0;
  count = (size_t)1u << symbol_code_len;
  iaid = npdf_jbig2_alloc_arith_ctxs(&context->allocator, count, &got);
  if (!iaid || got != count) {
    npdf_codec_free(&context->allocator, iaid);
    decoder->iaid_count = 0;
    decoder->iaid = NULL;
    return 0;
  }
  decoder->symbol_code_len = symbol_code_len;
  decoder->iaid_count = got;
  decoder->iaid = iaid;
  for (i = 0; i < got; ++i) {
    npdf_jbig2_arith_ctx_init(&decoder->iaid[i]);
  }
  return 1;
}

void npdf_jbig2_arith_iaid_decoder_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_arith_iaid_decoder* decoder) {
  if (!context || !decoder) {
    return;
  }
  npdf_codec_free(&context->allocator, _Take(decoder->iaid));
  decoder->symbol_code_len = 0;
  decoder->iaid_count = 0;
  decoder->iaid = NULL;
}

void npdf_jbig2_arith_iaid_decode(
    npdf_jbig2_arith_iaid_decoder* decoder,
    npdf_jbig2_arith_decoder* arith_decoder,
    uint32_t* out_value) {
  int prev = 1;
  uint8_t i;
  if (!decoder || !arith_decoder || !out_value) {
    return;
  }
  npdf_jbig2_arith_ctx *_Nullable __bidi_indexable iaid = decoder->iaid;
  if (!iaid) return;
  for (i = 0; i < decoder->symbol_code_len; ++i) {
    int bit = npdf_jbig2_arith_decode(arith_decoder, &iaid[prev]);
    prev = shift_or(prev, bit);
  }
  *out_value = (uint32_t)(prev - (1 << decoder->symbol_code_len));
}

/* Borrowed skip image read in one audited place. */
static int jbig2_skip_pixel(
    const npdf_jbig2_grd_proc* proc, int32_t x, int32_t y) {
  __unsafe { return npdf_jbig2_image_get_pixel(proc->skip, x, y); }
}

void npdf_jbig2_grd_proc_init(npdf_jbig2_grd_proc* proc) {
  size_t i;
  if (!proc) {
    return;
  }
  proc->mmr = 0;
  proc->tpgdon = 0;
  proc->use_skip = 0;
  proc->gb_template = 0;
  proc->width = 0;
  proc->height = 0;
  proc->skip = NULL;
  for (i = 0; i < sizeof(proc->gbat); ++i) proc->gbat[i] = 0;
  proc->gbat[0] = 3;
  proc->gbat[1] = -1;
  proc->gbat[2] = -3;
  proc->gbat[3] = -1;
  proc->gbat[4] = 2;
  proc->gbat[5] = -2;
  proc->gbat[6] = -2;
  proc->gbat[7] = -2;
}

static int grd_decode_context(
    npdf_jbig2_arith_decoder* arith_decoder,
    npdf_jbig2_arith_ctx* __counted_by(context_count) contexts,
    size_t context_count,
    uint32_t context_index,
    int* out_bit) {
  if (!arith_decoder || !contexts || !out_bit || context_index >= context_count) {
    return 0;
  }
  if (arith_decoder->complete) {
    return 0;
  }
  *out_bit = npdf_jbig2_arith_decode(arith_decoder, &contexts[context_index]);
  return 1;
}

static int grd_decode_arith_template_unopt(
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_arith_decoder* arith_decoder,
    npdf_jbig2_arith_ctx* __counted_by(context_count) contexts,
    size_t context_count,
    int unopt,
    npdf_jbig2_image* image) {
  int ltp = 0;
  uint8_t mod2 = (uint8_t)(unopt % 2);
  uint8_t div2 = (uint8_t)(unopt / 2);
  uint8_t shift = (uint8_t)(4 - unopt);
  uint32_t h;

  npdf_jbig2_image_fill(image, 0);
  for (h = 0; h < proc->height; ++h) {
    if (proc->tpgdon) {
      int bit = 0;
      if (!grd_decode_context(
              arith_decoder, contexts, context_count, k_grd_opt_constant1[unopt], &bit)) {
        return 0;
      }
      ltp ^= bit;
    }
    if (ltp) {
      npdf_jbig2_image_copy_line(image, (int32_t)h, (int32_t)h - 1);
      continue;
    }

    {
      uint32_t line1 =
          (uint32_t)npdf_jbig2_image_get_pixel(image, 1 + mod2, (int32_t)h - 2);
      uint32_t line2 =
          (uint32_t)npdf_jbig2_image_get_pixel(image, 2 - div2, (int32_t)h - 1);
      uint32_t line3 = 0;
      uint32_t w;

      line1 |= (uint32_t)npdf_jbig2_image_get_pixel(image, mod2, (int32_t)h - 2) << 1;
      if (unopt == 1) {
        line1 |= (uint32_t)npdf_jbig2_image_get_pixel(image, 0, (int32_t)h - 2) << 2;
      }
      line2 |=
          (uint32_t)npdf_jbig2_image_get_pixel(image, 1 - div2, (int32_t)h - 1) << 1;
      if (unopt < 2) {
        line2 |= (uint32_t)npdf_jbig2_image_get_pixel(image, 0, (int32_t)h - 1) << 2;
      }

      for (w = 0; w < proc->width; ++w) {
        int bit = 0;
        if (!proc->use_skip ||
            !proc->skip ||
            !jbig2_skip_pixel(proc, (int32_t)w, (int32_t)h)) {
          uint32_t context_index = line3;
          context_index |=
              (uint32_t)npdf_jbig2_image_get_pixel(
                  image, (int32_t)w + proc->gbat[0], (int32_t)h + proc->gbat[1])
              << shift;
          context_index |= line2 << (shift + 1);
          context_index |= line1 << k_grd_opt_constant9[unopt];
          if (unopt == 0) {
            context_index |=
                (uint32_t)npdf_jbig2_image_get_pixel(
                    image, (int32_t)w + proc->gbat[2], (int32_t)h + proc->gbat[3])
                << 10;
            context_index |=
                (uint32_t)npdf_jbig2_image_get_pixel(
                    image, (int32_t)w + proc->gbat[4], (int32_t)h + proc->gbat[5])
                << 11;
            context_index |=
                (uint32_t)npdf_jbig2_image_get_pixel(
                    image, (int32_t)w + proc->gbat[6], (int32_t)h + proc->gbat[7])
                << 15;
          }
          if (!grd_decode_context(arith_decoder, contexts, context_count, context_index, &bit)) {
            return 0;
          }
          if (bit) {
            npdf_jbig2_image_set_pixel(image, (int32_t)w, (int32_t)h, bit);
          }
        }
        line1 = ((line1 << 1) |
                 (uint32_t)npdf_jbig2_image_get_pixel(
                     image, (int32_t)w + 2 + mod2, (int32_t)h - 2)) &
                k_grd_opt_constant10[unopt];
        line2 = ((line2 << 1) |
                 (uint32_t)npdf_jbig2_image_get_pixel(
                     image, (int32_t)w + 3 - div2, (int32_t)h - 1)) &
                k_grd_opt_constant11[unopt];
        line3 = ((line3 << 1) | (uint32_t)bit) & k_grd_opt_constant12[unopt];
      }
    }
  }
  return 1;
}

static int grd_decode_arith_template3_unopt(
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_arith_decoder* arith_decoder,
    npdf_jbig2_arith_ctx* __counted_by(context_count) contexts,
    size_t context_count,
    npdf_jbig2_image* image) {
  int ltp = 0;
  uint32_t h;

  npdf_jbig2_image_fill(image, 0);
  for (h = 0; h < proc->height; ++h) {
    if (proc->tpgdon) {
      int bit = 0;
      if (!grd_decode_context(arith_decoder, contexts, context_count, 0x0195u, &bit)) {
        return 0;
      }
      ltp ^= bit;
    }
    if (ltp) {
      npdf_jbig2_image_copy_line(image, (int32_t)h, (int32_t)h - 1);
      continue;
    }
    {
      uint32_t line1 =
          (uint32_t)npdf_jbig2_image_get_pixel(image, 1, (int32_t)h - 1);
      uint32_t line2 = 0;
      uint32_t w;
      line1 |= (uint32_t)npdf_jbig2_image_get_pixel(image, 0, (int32_t)h - 1) << 1;
      for (w = 0; w < proc->width; ++w) {
        int bit = 0;
        if (!proc->use_skip ||
            !proc->skip ||
            !jbig2_skip_pixel(proc, (int32_t)w, (int32_t)h)) {
          uint32_t context_index = line2;
          context_index |=
              (uint32_t)npdf_jbig2_image_get_pixel(
                  image, (int32_t)w + proc->gbat[0], (int32_t)h + proc->gbat[1])
              << 4;
          context_index |= line1 << 5;
          if (!grd_decode_context(arith_decoder, contexts, context_count, context_index, &bit)) {
            return 0;
          }
        }
        if (bit) {
          npdf_jbig2_image_set_pixel(image, (int32_t)w, (int32_t)h, bit);
        }
        line1 = ((line1 << 1) |
                 (uint32_t)npdf_jbig2_image_get_pixel(
                     image, (int32_t)w + 2, (int32_t)h - 1)) &
                0x1fu;
        line2 = ((line2 << 1) | (uint32_t)bit) & 0x0fu;
      }
    }
  }
  return 1;
}

int npdf_jbig2_grd_proc_decode_arith(
    npdf_codec_ctx* context,
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_arith_decoder* arith_decoder,
    npdf_jbig2_arith_ctx* __counted_by(gb_context_count) gb_contexts,
    size_t gb_context_count,
    npdf_jbig2_image* out_image) {
  int ok = 0;
  if (!context || !proc || !arith_decoder || !gb_contexts || !out_image) {
    return 0;
  }
  if (!npdf_jbig2_image_valid_size((int32_t)proc->width, (int32_t)proc->height)) {
    return 0;
  }
  if (!npdf_jbig2_image_init(context, out_image, (int32_t)proc->width, (int32_t)proc->height)) {
    return 0;
  }

  switch (proc->gb_template) {
    case 0:
      ok = grd_decode_arith_template_unopt(
          proc, arith_decoder, gb_contexts, gb_context_count, 0, out_image);
      break;
    case 1:
      ok = grd_decode_arith_template_unopt(
          proc, arith_decoder, gb_contexts, gb_context_count, 1, out_image);
      break;
    case 2:
      ok = grd_decode_arith_template_unopt(
          proc, arith_decoder, gb_contexts, gb_context_count, 2, out_image);
      break;
    default:
      ok = grd_decode_arith_template3_unopt(
          proc, arith_decoder, gb_contexts, gb_context_count, out_image);
      break;
  }
  if (!ok) {
    npdf_jbig2_image_destroy(context, out_image);
  }
  return ok;
}

int npdf_jbig2_grd_proc_decode_mmr(
    npdf_codec_ctx* context,
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_image* out_image) {
  const uint8_t* source = NULL;
  uint32_t source_size = 0;
  uint8_t* _Owned _Nullable decoded = NULL;
  size_t decoded_size = 0;
  int ccitt_pitch;
  int y;

  if (!context || !proc || !stream || !out_image ||
      !npdf_jbig2_image_valid_size((int32_t)proc->width, (int32_t)proc->height)) {
    return 0;
  }
  npdf_jbig2_bitstream_align_byte(stream);
  source = npdf_jbig2_bitstream_pointer(stream);
  source_size = npdf_jbig2_bitstream_bytes_left(stream);
  if (!source || source_size == 0) {
    return 0;
  }

  /* MMR generic region == CCITT G4 (K<0), black-is-1, no EOL/alignment. */
  decoded = npdf_ccitt_decode_alloc(&context->allocator,
                                    jbig2_view_const(source, source_size), source_size,
                                    (int)proc->width, (int)proc->height, -1, 0, 0, 1,
                                    &decoded_size);
  if (!decoded) {
    return 0;
  }
  if (!npdf_jbig2_image_init(context, out_image, (int32_t)proc->width, (int32_t)proc->height)) {
    jbig2_free_owned_bytes(&context->allocator, _Take(decoded));
    return 0;
  }

  ccitt_pitch = ((int)proc->width + 7) / 8;
  if (decoded_size < (size_t)ccitt_pitch * (size_t)proc->height) {
    npdf_jbig2_image_destroy(context, out_image);
    jbig2_free_owned_bytes(&context->allocator, _Take(decoded));
    return 0;
  }
  for (y = 0; y < (int)proc->height; ++y) {
    uint8_t* dest = npdf_jbig2_image_get_line(out_image, y);
    if (!dest) {
      npdf_jbig2_image_destroy(context, out_image);
      jbig2_free_owned_bytes(&context->allocator, _Take(decoded));
      return 0;
    }
    npdf_memcpy_bytes(dest, decoded + (size_t)y * (size_t)ccitt_pitch, (size_t)ccitt_pitch);
    if (out_image->stride > ccitt_pitch) {
      {
        uint8_t* __bidi_indexable dv = jbig2_view_mut(dest, out_image->stride);
        npdf_memset_bytes(dv + ccitt_pitch, 0, (size_t)(out_image->stride - ccitt_pitch));
      }
    }
  }
  jbig2_free_owned_bytes(&context->allocator, _Take(decoded));
  npdf_jbig2_bitstream_set_offset(stream, (uint32_t)stream->size);
  return 1;
}

int npdf_jbig2_parse_region_info(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_region_info* out_region) {
  if (!stream || !out_region) {
    return 0;
  }
  npdf_memset_bytes(out_region, 0, sizeof(*out_region));
  return npdf_jbig2_bitstream_read_u32(stream, &out_region->width) == 0 &&
         npdf_jbig2_bitstream_read_u32(stream, &out_region->height) == 0 &&
         npdf_jbig2_bitstream_read_u32(stream, &out_region->x) == 0 &&
         npdf_jbig2_bitstream_read_u32(stream, &out_region->y) == 0 &&
         npdf_jbig2_bitstream_read_byte(stream, &out_region->flags) == 0;
}

int npdf_jbig2_parse_page_info(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_page_info* out_page_info) {
  uint16_t stripe_info = 0;
  if (!stream || !out_page_info) {
    return 0;
  }
  npdf_memset_bytes(out_page_info, 0, sizeof(*out_page_info));
  if (npdf_jbig2_bitstream_read_u32(stream, &out_page_info->width) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_page_info->height) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_page_info->x_resolution) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_page_info->y_resolution) != 0 ||
      npdf_jbig2_bitstream_read_byte(stream, &out_page_info->flags) != 0 ||
      npdf_jbig2_bitstream_read_u16(stream, &stripe_info) != 0) {
    return 0;
  }
  out_page_info->default_pixel = (uint8_t)((out_page_info->flags & 0x04u) != 0u);
  out_page_info->is_lossless = (uint8_t)((out_page_info->flags & 0x01u) != 0u);
  out_page_info->stripe_height = (uint16_t)(stripe_info & 0x7fffu);
  if (out_page_info->stripe_height == 0u && out_page_info->height <= 0xffffu) {
    out_page_info->stripe_height = (uint16_t)out_page_info->height;
  }
  return 1;
}

int npdf_jbig2_parse_generic_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_region_info* out_region,
    npdf_jbig2_grd_proc* out_proc) {
  uint8_t flags = 0;
  int template_bytes;
  int i;
  if (!stream || !out_region || !out_proc) {
    return 0;
  }
  if (!npdf_jbig2_parse_region_info(stream, out_region) ||
      npdf_jbig2_bitstream_read_byte(stream, &flags) != 0) {
    return 0;
  }
  npdf_jbig2_grd_proc_init(out_proc);
  out_proc->mmr = (uint8_t)((flags & 0x01u) != 0u);
  out_proc->gb_template = (uint8_t)((flags >> 1) & 0x03u);
  out_proc->tpgdon = (uint8_t)((flags & 0x08u) != 0u);
  out_proc->use_skip = 0;
  out_proc->skip = NULL;
  out_proc->width = out_region->width;
  out_proc->height = out_region->height;
  if (out_proc->mmr) {
    return 1;
  }
  template_bytes = out_proc->gb_template == 0 ? 8 : 2;
  for (i = 0; i < template_bytes; ++i) {
    uint8_t value = 0;
    if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
      return 0;
    }
    out_proc->gbat[i] = (int8_t)value;
  }
  return 1;
}

int npdf_jbig2_parse_symbol_dict_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_symbol_dict_header* out_header) {
  uint16_t flags = 0;
  int at_count;
  int i;
  if (!stream || !out_header) {
    return 0;
  }
  npdf_memset_bytes(out_header, 0, sizeof(*out_header));
  if (npdf_jbig2_bitstream_read_u16(stream, &flags) != 0) {
    return 0;
  }
  out_header->huffman = (uint8_t)((flags & 0x0001u) != 0u);
  out_header->refagg = (uint8_t)((flags & 0x0002u) != 0u);
  out_header->template_id = (uint8_t)((flags >> 10) & 0x03u);
  out_header->refinement_template = (uint8_t)((flags >> 12) & 0x01u);
  out_header->huff_dh = (uint8_t)((flags >> 2) & 0x03u);
  out_header->huff_dw = (uint8_t)((flags >> 4) & 0x03u);
  out_header->huff_bitmap_size = (uint8_t)((flags >> 6) & 0x01u);
  out_header->huff_agg_inst = (uint8_t)((flags >> 7) & 0x01u);

  if (!out_header->huffman) {
    at_count = out_header->template_id == 0u ? 8 : 2;
    for (i = 0; i < at_count; ++i) {
      uint8_t value = 0;
      if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
        return 0;
      }
      out_header->sdat[i] = (int8_t)value;
    }
  }
  if (out_header->refagg && out_header->refinement_template == 0u) {
    for (i = 0; i < 4; ++i) {
      uint8_t value = 0;
      if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
        return 0;
      }
      out_header->sdrat[i] = (int8_t)value;
    }
  }
  return npdf_jbig2_bitstream_read_u32(stream, &out_header->num_exported_symbols) == 0 &&
         npdf_jbig2_bitstream_read_u32(stream, &out_header->num_new_symbols) == 0;
}

int npdf_jbig2_parse_text_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_text_region_header* out_header) {
  uint16_t flags = 0;
  int i;
  if (!stream || !out_header) {
    return 0;
  }
  npdf_memset_bytes(out_header, 0, sizeof(*out_header));
  if (!npdf_jbig2_parse_region_info(stream, &out_header->region) ||
      npdf_jbig2_bitstream_read_u16(stream, &flags) != 0) {
    return 0;
  }
  out_header->huffman = (uint8_t)((flags & 0x0001u) != 0u);
  out_header->refine = (uint8_t)((flags & 0x0002u) != 0u);
  out_header->strip_count_log = (uint8_t)((flags >> 2) & 0x03u);
  out_header->ref_corner = (uint8_t)((flags >> 4) & 0x03u);
  out_header->transposed = (uint8_t)((flags & 0x0040u) != 0u);
  out_header->compose_op = (npdf_jbig2_compose_op)((flags >> 7) & 0x03u);
  out_header->default_pixel = (uint8_t)((flags >> 9) & 0x01u);
  out_header->ds_offset = (int8_t)((flags >> 10) & 0x1fu);
  if (out_header->ds_offset & 0x10) {
    out_header->ds_offset = (int8_t)(out_header->ds_offset | (int8_t)0xe0);
  }
  out_header->refinement_template = (uint8_t)((flags >> 15) & 0x01u);

  if (out_header->huffman) {
    uint16_t huff_flags = 0;
    if (npdf_jbig2_bitstream_read_u16(stream, &huff_flags) != 0) {
      return 0;
    }
    out_header->huff_fs = (uint8_t)(huff_flags & 0x03u);
    out_header->huff_ds = (uint8_t)((huff_flags >> 2) & 0x03u);
    out_header->huff_dt = (uint8_t)((huff_flags >> 4) & 0x03u);
    out_header->huff_rdw = (uint8_t)((huff_flags >> 6) & 0x03u);
    out_header->huff_rdh = (uint8_t)((huff_flags >> 8) & 0x03u);
    out_header->huff_rdx = (uint8_t)((huff_flags >> 10) & 0x03u);
    out_header->huff_rdy = (uint8_t)((huff_flags >> 12) & 0x03u);
    out_header->huff_rsize = (uint8_t)((huff_flags >> 14) & 0x01u);
  }
  if (out_header->refine && out_header->refinement_template == 0u) {
    for (i = 0; i < 4; ++i) {
      uint8_t value = 0;
      if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
        return 0;
      }
      out_header->sbrat[i] = (int8_t)value;
    }
  }
  return npdf_jbig2_bitstream_read_u32(stream, &out_header->num_instances) == 0;
}

int npdf_jbig2_parse_pattern_dict_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_pattern_dict_header* out_header) {
  uint8_t flags = 0;
  uint8_t width = 0;
  uint8_t height = 0;
  if (!stream || !out_header) {
    return 0;
  }
  npdf_memset_bytes(out_header, 0, sizeof(*out_header));
  if (npdf_jbig2_bitstream_read_byte(stream, &flags) != 0 ||
      npdf_jbig2_bitstream_read_byte(stream, &width) != 0 ||
      npdf_jbig2_bitstream_read_byte(stream, &height) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_header->gray_max) != 0) {
    return 0;
  }
  out_header->mmr = (uint8_t)((flags & 0x01u) != 0u);
  out_header->template_id = (uint8_t)((flags >> 1) & 0x03u);
  out_header->width = width;
  out_header->height = height;
  return 1;
}

int npdf_jbig2_parse_generic_refinement_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_generic_refinement_region_header* out_header) {
  uint8_t flags = 0;
  int i;
  if (!stream || !out_header) {
    return 0;
  }
  npdf_memset_bytes(out_header, 0, sizeof(*out_header));
  for (i = 0; i < 4; ++i) {
    out_header->grat[i] = -1;
  }
  if (!npdf_jbig2_parse_region_info(stream, &out_header->region) ||
      npdf_jbig2_bitstream_read_byte(stream, &flags) != 0) {
    return 0;
  }
  out_header->template_id = (uint8_t)(flags & 0x01u);
  out_header->typical_prediction = (uint8_t)((flags & 0x02u) != 0u);
  if (out_header->template_id == 0u) {
    for (i = 0; i < 4; ++i) {
      uint8_t value = 0;
      if (npdf_jbig2_bitstream_read_byte(stream, &value) != 0) {
        return 0;
      }
      out_header->grat[i] = (int8_t)value;
    }
  }
  return 1;
}

int npdf_jbig2_parse_halftone_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_halftone_region_header* out_header) {
  uint8_t flags = 0;
  uint32_t value = 0;
  if (!stream || !out_header) {
    return 0;
  }
  npdf_memset_bytes(out_header, 0, sizeof(*out_header));
  if (!npdf_jbig2_parse_region_info(stream, &out_header->region) ||
      npdf_jbig2_bitstream_read_byte(stream, &flags) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_header->grid_width) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &out_header->grid_height) != 0 ||
      npdf_jbig2_bitstream_read_u32(stream, &value) != 0) {
    return 0;
  }
  out_header->grid_x = (int32_t)value;
  if (npdf_jbig2_bitstream_read_u32(stream, &value) != 0) {
    return 0;
  }
  out_header->grid_y = (int32_t)value;
  if (npdf_jbig2_bitstream_read_u32(stream, &value) != 0) {
    return 0;
  }
  out_header->grid_vector_x = (int32_t)value;
  if (npdf_jbig2_bitstream_read_u32(stream, &value) != 0) {
    return 0;
  }
  out_header->grid_vector_y = (int32_t)value;
  out_header->mmr = (uint8_t)((flags & 0x01u) != 0u);
  out_header->template_id = (uint8_t)((flags >> 1) & 0x03u);
  out_header->enable_skip = (uint8_t)((flags & 0x08u) != 0u);
  out_header->compose_op = (npdf_jbig2_compose_op)((flags >> 4) & 0x07u);
  out_header->default_pixel = (uint8_t)((flags & 0x80u) != 0u);
  return 1;
}

int npdf_jbig2_parse_end_of_stripe(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_y_location) {
  if (!stream || !out_y_location) {
    return 0;
  }
  return npdf_jbig2_bitstream_read_u32(stream, out_y_location) == 0;
}

int npdf_jbig2_page_init_from_info(
    npdf_codec_ctx* context,
    const npdf_jbig2_page_info* page_info,
    npdf_jbig2_image* out_page) {
  uint32_t height;
  if (!context || !page_info || !out_page) {
    return 0;
  }
  height = page_info->height == 0xffffffffu ? page_info->stripe_height : page_info->height;
  if (height == 0) {
    return 0;
  }
  if (!npdf_jbig2_image_init(
          context, out_page, (int32_t)page_info->width, (int32_t)height)) {
    return 0;
  }
  npdf_jbig2_image_fill(out_page, page_info->default_pixel ? 1 : 0);
  return 1;
}

int npdf_jbig2_page_compose_region(
    npdf_jbig2_image* page,
    const npdf_jbig2_region_info* region,
    const npdf_jbig2_image* image) {
  npdf_jbig2_compose_op op;
  if (!page || !region || !image) {
    return 0;
  }
  op = (npdf_jbig2_compose_op)(region->flags & 0x07u);
  return npdf_jbig2_image_compose_from(
      page, (int64_t)region->x, (int64_t)region->y, image, op);
}

__unsafe int npdf_jbig2_decode_page(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t data_size,
    const uint8_t* globals,
    size_t globals_size,
    npdf_jbig2_image* out_page) {
  npdf_jbig2_bitstream stream;
  npdf_jbig2_bitstream globals_stream;
  npdf_jbig2_image page;
  jbig2_segment_table segment_table;
  int has_page = 0;
  int parsed_any = 0;
  int unsupported_segment = 0;

  if (!context || !data || data_size == 0 || !out_page) {
    return -1;
  }
  npdf_jbig2_image_init_external(&page, 0, 0, 0, NULL);
  jbig2_segment_table_init(&segment_table);
  npdf_jbig2_image_destroy(context, out_page);
  npdf_jbig2_image_init_external(out_page, 0, 0, 0, NULL);

  if (globals && globals_size > 0) {
    npdf_jbig2_bitstream_init(&globals_stream, globals, globals_size, 0);
    while (npdf_jbig2_bitstream_bytes_left(&globals_stream) > 0) {
      npdf_jbig2_segment segment;
      uint32_t next_offset;
      npdf_jbig2_segment_init(&segment);
      if (!npdf_jbig2_segment_parse_header(context, &globals_stream, &segment)) {
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      parsed_any = 1;
      next_offset = npdf_jbig2_bitstream_offset(&globals_stream);
      npdf_jbig2_bitstream_set_offset(&globals_stream, segment.data_offset);
      if (segment.type == NPDF_JBIG2_SEGMENT_SYMBOL_DICTIONARY &&
          !jbig2_process_symbol_dict_segment(
              context, &globals_stream, &segment_table, &segment, &unsupported_segment)) {
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      } else if (segment.type == NPDF_JBIG2_SEGMENT_PATTERN_DICTIONARY &&
                 !jbig2_process_pattern_dict_segment(
                     context, &globals_stream, &segment_table, &segment)) {
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      } else if (segment.type == NPDF_JBIG2_SEGMENT_TABLES &&
                 !jbig2_process_table_segment(
                     context, &globals_stream, &segment_table, &segment)) {
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      } else if (segment.type == NPDF_JBIG2_SEGMENT_END_OF_FILE ||
                 segment.type == NPDF_JBIG2_SEGMENT_PROFILES ||
                 segment.type == NPDF_JBIG2_SEGMENT_EXTENSION) {
        segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
      } else if (segment.type != NPDF_JBIG2_SEGMENT_SYMBOL_DICTIONARY &&
                 segment.type != NPDF_JBIG2_SEGMENT_PATTERN_DICTIONARY &&
                 segment.type != NPDF_JBIG2_SEGMENT_TABLES) {
        unsupported_segment = 1;
      }
      npdf_jbig2_bitstream_set_offset(&globals_stream, next_offset);
      npdf_jbig2_segment_destroy(context, &segment);
    }
  }

  npdf_jbig2_bitstream_init(&stream, data, data_size, 0);
  while (npdf_jbig2_bitstream_bytes_left(&stream) > 0) {
    npdf_jbig2_segment segment;
    uint32_t next_offset;
    npdf_jbig2_segment_init(&segment);
    if (!npdf_jbig2_segment_parse_header(context, &stream, &segment)) {
      npdf_jbig2_segment_destroy(context, &segment);
      npdf_jbig2_image_destroy(context, &page);
      jbig2_segment_table_destroy(context, &segment_table);
      return -1;
    }
    parsed_any = 1;
    next_offset = npdf_jbig2_bitstream_offset(&stream);
    npdf_jbig2_bitstream_set_offset(&stream, segment.data_offset);

    if (segment.type == NPDF_JBIG2_SEGMENT_PAGE_INFO) {
      npdf_jbig2_page_info page_info;
      if (!npdf_jbig2_parse_page_info(&stream, &page_info)) {
        npdf_jbig2_segment_destroy(context, &segment);
        npdf_jbig2_image_destroy(context, &page);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      npdf_jbig2_image_destroy(context, &page);
      if (!npdf_jbig2_page_init_from_info(context, &page_info, &page)) {
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      has_page = 1;
    } else if (segment.type == NPDF_JBIG2_SEGMENT_SYMBOL_DICTIONARY) {
      if (!jbig2_process_symbol_dict_segment(
              context, &stream, &segment_table, &segment, &unsupported_segment)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_PATTERN_DICTIONARY) {
      if (!jbig2_process_pattern_dict_segment(context, &stream, &segment_table, &segment)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_TABLES) {
      if (!jbig2_process_table_segment(context, &stream, &segment_table, &segment)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_TEXT_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_TEXT_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_TEXT_REGION) {
      npdf_jbig2_text_region_header text_header;
      if (!npdf_jbig2_parse_text_region_header(&stream, &text_header)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      (void)jbig2_segment_referenced_symbol_count(&segment_table, &segment);
      if ((segment.referred_to_segment_count > 0 &&
           !jbig2_segment_referenced_symbol_dicts_resolved(&segment_table, &segment)) ||
          !jbig2_text_region_is_empty_supported(&text_header)) {
        unsupported_segment = 1;
      } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_TEXT_REGION) {
        npdf_jbig2_image *_Owned _Nullable new_image =
            npdf_jbig2_alloc_image(&context->allocator);
        segment.image = _Take(new_image);
        if (!segment.image) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_init_external(segment.image, 0, 0, 0, NULL);
        if (!jbig2_create_empty_text_region_image(context, &text_header, segment.image)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        segment.result_type = NPDF_JBIG2_IMAGE_POINTER;
        segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
        if (!jbig2_segment_table_add(context, &segment_table, &segment)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
      } else if (segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_TEXT_REGION ||
                 segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_TEXT_REGION) {
        npdf_jbig2_image text_image;
        npdf_jbig2_image_init_external(&text_image, 0, 0, 0, NULL);
        if (!has_page ||
            !jbig2_create_empty_text_region_image(context, &text_header, &text_image)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        text_header.region.flags = (uint8_t)text_header.compose_op;
        if (!npdf_jbig2_page_compose_region(&page, &text_header.region, &text_image)) {
          npdf_jbig2_image_destroy(context, &text_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_destroy(context, &text_image);
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_GENERIC_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_GENERIC_REGION) {
      npdf_jbig2_region_info region;
      npdf_jbig2_grd_proc grd;
      npdf_jbig2_image region_image;
      int decoded = 0;
      npdf_jbig2_image_init_external(&region_image, 0, 0, 0, NULL);
      if (!npdf_jbig2_parse_generic_region_header(&stream, &region, &grd)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if (grd.mmr) {
        decoded = npdf_jbig2_grd_proc_decode_mmr(context, &grd, &stream, &region_image);
      } else {
        size_t context_count = jbig2_gb_context_count(grd.gb_template), ctx_got = 0;
        npdf_jbig2_arith_ctx *_Owned _Nullable gb_contexts =
            npdf_jbig2_alloc_arith_ctxs(&context->allocator, context_count, &ctx_got);
        if (gb_contexts && ctx_got == context_count) {
          size_t i;
          npdf_jbig2_arith_decoder arith;
          for (i = 0; i < context_count; ++i) {
            npdf_jbig2_arith_ctx_init(&gb_contexts[i]);
          }
          npdf_jbig2_arith_decoder_init(&arith, &stream);
          decoded = npdf_jbig2_grd_proc_decode_arith(
              context, &grd, &arith, gb_contexts, context_count, &region_image);
        }
        if (gb_contexts) npdf_codec_free(&context->allocator, gb_contexts);
      }
      if (!decoded) {
        npdf_jbig2_image_destroy(context, &region_image);
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REGION) {
        segment.image = npdf_jbig2_alloc_image(&context->allocator);
        if (!segment.image) {
          npdf_jbig2_image_destroy(context, &region_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        image_move(segment.image, &region_image);
        segment.result_type = NPDF_JBIG2_IMAGE_POINTER;
        segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
        if (!jbig2_segment_table_add(context, &segment_table, &segment)) {
          npdf_jbig2_image_destroy(context, &region_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
      } else {
        if (!has_page || !npdf_jbig2_page_compose_region(&page, &region, &region_image)) {
          npdf_jbig2_image_destroy(context, &region_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_destroy(context, &region_image);
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REFINEMENT_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_GENERIC_REFINEMENT_REGION ||
               segment.type ==
                   NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_GENERIC_REFINEMENT_REGION) {
      npdf_jbig2_generic_refinement_region_header refinement_header;
      int is_empty_refinement = 0;
      if (!npdf_jbig2_parse_generic_refinement_region_header(&stream, &refinement_header)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if (segment.data_length != 0xffffffffu &&
          segment.data_offset <= UINT32_MAX - segment.data_length &&
          npdf_jbig2_bitstream_offset(&stream) >= segment.data_offset + segment.data_length) {
        is_empty_refinement = 1;
      }
      if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_GENERIC_REFINEMENT_REGION) {
        const npdf_jbig2_image* reference_image =
            jbig2_segment_referenced_image(&segment_table, &segment);
        if (!reference_image && has_page) {
          reference_image = &page;
        }
        if (!is_empty_refinement && !reference_image) {
          unsupported_segment = 1;
        } else {
          segment.image = npdf_jbig2_alloc_image(&context->allocator);
          if (!segment.image) {
            npdf_jbig2_image_destroy(context, &page);
            npdf_jbig2_segment_destroy(context, &segment);
            jbig2_segment_table_destroy(context, &segment_table);
            return -1;
          }
          npdf_jbig2_image_init_external(segment.image, 0, 0, 0, NULL);
          if (!jbig2_decode_refinement_region_image(
                  context,
                  &refinement_header,
                  reference_image,
                  is_empty_refinement,
                  &stream,
                  segment.image)) {
            jbig2_free_image(&context->allocator, segment.image);
            segment.image = NULL;
            unsupported_segment = 1;
          } else {
            segment.result_type = NPDF_JBIG2_IMAGE_POINTER;
            segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
            if (!jbig2_segment_table_add(context, &segment_table, &segment)) {
              npdf_jbig2_image_destroy(context, &page);
              npdf_jbig2_segment_destroy(context, &segment);
              jbig2_segment_table_destroy(context, &segment_table);
              return -1;
            }
          }
        }
      } else {
        const npdf_jbig2_image* reference_image =
            jbig2_segment_referenced_image(&segment_table, &segment);
        npdf_jbig2_image refinement_image;
        npdf_jbig2_image_init_external(&refinement_image, 0, 0, 0, NULL);
        if (!reference_image && has_page) {
          reference_image = &page;
        }
        if (!has_page || !reference_image) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        if (!jbig2_decode_refinement_region_image(
                context,
                &refinement_header,
                reference_image,
                is_empty_refinement,
                &stream,
                &refinement_image)) {
          npdf_jbig2_image_destroy(context, &refinement_image);
          unsupported_segment = 1;
        }
        if (refinement_image.data &&
            !npdf_jbig2_page_compose_region(
                &page, &refinement_header.region, &refinement_image)) {
          npdf_jbig2_image_destroy(context, &refinement_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_destroy(context, &refinement_image);
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_HALFTONE_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_HALFTONE_REGION ||
               segment.type == NPDF_JBIG2_SEGMENT_IMMEDIATE_LOSSLESS_HALFTONE_REGION) {
      npdf_jbig2_halftone_region_header halftone_header;
      if (!npdf_jbig2_parse_halftone_region_header(&stream, &halftone_header)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if (!jbig2_halftone_region_is_empty_supported(&halftone_header)) {
        unsupported_segment = 1;
      } else if (segment.type == NPDF_JBIG2_SEGMENT_INTERMEDIATE_HALFTONE_REGION) {
        segment.image = npdf_jbig2_alloc_image(&context->allocator);
        if (!segment.image) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_init_external(segment.image, 0, 0, 0, NULL);
        if (!jbig2_create_empty_halftone_region_image(context, &halftone_header, segment.image)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        segment.result_type = NPDF_JBIG2_IMAGE_POINTER;
        segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
        if (!jbig2_segment_table_add(context, &segment_table, &segment)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
      } else {
        npdf_jbig2_image halftone_image;
        npdf_jbig2_image_init_external(&halftone_image, 0, 0, 0, NULL);
        if (!has_page ||
            !jbig2_create_empty_halftone_region_image(
                context, &halftone_header, &halftone_image)) {
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        halftone_header.region.flags = (uint8_t)halftone_header.compose_op;
        if (!npdf_jbig2_page_compose_region(
                &page, &halftone_header.region, &halftone_image)) {
          npdf_jbig2_image_destroy(context, &halftone_image);
          npdf_jbig2_image_destroy(context, &page);
          npdf_jbig2_segment_destroy(context, &segment);
          jbig2_segment_table_destroy(context, &segment_table);
          return -1;
        }
        npdf_jbig2_image_destroy(context, &halftone_image);
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_END_OF_PAGE ||
               segment.type == NPDF_JBIG2_SEGMENT_END_OF_FILE) {
      npdf_jbig2_segment_destroy(context, &segment);
      break;
    } else if (segment.type == NPDF_JBIG2_SEGMENT_END_OF_STRIPE) {
      uint32_t y_location = 0;
      if (!has_page || !npdf_jbig2_parse_end_of_stripe(&stream, &y_location)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if (y_location >= (uint32_t)INT32_MAX) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
      if ((int32_t)(y_location + 1u) > page.height &&
          !npdf_jbig2_image_expand(context, &page, (int32_t)(y_location + 1u), 0)) {
        npdf_jbig2_image_destroy(context, &page);
        npdf_jbig2_segment_destroy(context, &segment);
        jbig2_segment_table_destroy(context, &segment_table);
        return -1;
      }
    } else if (segment.type == NPDF_JBIG2_SEGMENT_PROFILES ||
               segment.type == NPDF_JBIG2_SEGMENT_EXTENSION) {
      segment.state = NPDF_JBIG2_SEGMENT_PARSE_COMPLETE;
    } else {
      unsupported_segment = 1;
    }

    npdf_jbig2_bitstream_set_offset(&stream, next_offset);
    npdf_jbig2_segment_destroy(context, &segment);
  }

  if (!parsed_any) {
    npdf_jbig2_image_destroy(context, &page);
    jbig2_segment_table_destroy(context, &segment_table);
    return -1;
  }
  if (unsupported_segment || !has_page || !page.data || page.stride <= 0 || page.height <= 0) {
    npdf_jbig2_image_destroy(context, &page);
    jbig2_segment_table_destroy(context, &segment_table);
    return 0;
  }

  image_move(out_page, &page);
  jbig2_segment_table_destroy(context, &segment_table);
  return 1;
}

/* ---- PDF filter entry point (see npdf-jbig2-api.h) ---------------------- */
#ifndef NPDF_CODEC_EXTERNAL
#include "npdf-jbig2-api.h"

__unsafe uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jbig2_decode_pdf(const uint8_t *__counted_by(size) data, size_t size,
                      const uint8_t *_Nullable _Unchecked globals,
                      size_t globals_size, size_t *out_size,
                      uint32_t *_Nullable out_width,
                      uint32_t *_Nullable out_height) {
  npdf_codec_ctx ctx;
  npdf_jbig2_image page;
  uint8_t *_Owned _Nullable out = NULL;
  size_t row_bytes, total, y;

  if (out_size) *out_size = 0;
  if (out_width) *out_width = 0;
  if (out_height) *out_height = 0;
  if (!data || size == 0 || !out_size) return NULL;

  npdf_codec_ctx_init(&ctx);
  npdf_jbig2_image_init_external(&page, 0, 0, 0, NULL);
  if (npdf_jbig2_decode_page(&ctx, data, size, globals_size ? globals : NULL,
                             globals_size, &page) <= 0 ||
      !page.data || page.width <= 0 || page.height <= 0 || page.stride <= 0) {
    npdf_jbig2_image_destroy(&ctx, &page);
    return NULL;
  }
  row_bytes = ((size_t)page.width + 7) / 8;
  if (row_bytes > (size_t)page.stride ||
      (size_t)page.height > SIZE_MAX / row_bytes) {
    npdf_jbig2_image_destroy(&ctx, &page);
    return NULL;
  }
  total = row_bytes * (size_t)page.height;
  out = jbig2_alloc_owned_bytes(&ctx.allocator, total);
  if (!out) {
    npdf_jbig2_image_destroy(&ctx, &page);
    return NULL;
  }
  {
    const uint8_t *_Nullable __bidi_indexable pd = npdf_jbig2_image_data(&page);
    uint8_t *__bidi_indexable ov = NPDF_VIEW(uint8_t*, out, total);
    for (y = 0; y < (size_t)page.height; ++y) {
      const uint8_t *__bidi_indexable src =
          NPDF_VIEW(const uint8_t*, pd + y * (size_t)page.stride, row_bytes);
      uint8_t *__bidi_indexable dst = ov + y * row_bytes;
      size_t x;
      for (x = 0; x < row_bytes; ++x) dst[x] = (uint8_t)~src[x];
    }
  }
  *out_size = total;
  if (out_width) *out_width = (uint32_t)page.width;
  if (out_height) *out_height = (uint32_t)page.height;
  npdf_jbig2_image_destroy(&ctx, &page);
  return out;
}
#endif /* NPDF_CODEC_EXTERNAL */
