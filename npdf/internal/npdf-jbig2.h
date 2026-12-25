#ifndef NPDF_JBIG2_H_
#define NPDF_JBIG2_H_

#include "npdf-codec.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum npdf_jbig2_compose_op {
  NPDF_JBIG2_COMPOSE_OR = 0,
  NPDF_JBIG2_COMPOSE_AND = 1,
  NPDF_JBIG2_COMPOSE_XOR = 2,
  NPDF_JBIG2_COMPOSE_XNOR = 3,
  NPDF_JBIG2_COMPOSE_REPLACE = 4
} npdf_jbig2_compose_op;

typedef enum npdf_jbig2_segment_state {
  NPDF_JBIG2_SEGMENT_HEADER_UNPARSED = 0,
  NPDF_JBIG2_SEGMENT_DATA_UNPARSED = 1,
  NPDF_JBIG2_SEGMENT_PARSE_COMPLETE = 2,
  NPDF_JBIG2_SEGMENT_PAUSED = 3,
  NPDF_JBIG2_SEGMENT_ERROR = 4
} npdf_jbig2_segment_state;

typedef enum npdf_jbig2_result_type {
  NPDF_JBIG2_VOID_POINTER = 0,
  NPDF_JBIG2_IMAGE_POINTER = 1,
  NPDF_JBIG2_SYMBOL_DICT_POINTER = 2,
  NPDF_JBIG2_PATTERN_DICT_POINTER = 3,
  NPDF_JBIG2_HUFFMAN_TABLE_POINTER = 4
} npdf_jbig2_result_type;

typedef struct npdf_jbig2_rect {
  int32_t left;
  int32_t top;
  int32_t right;
  int32_t bottom;
} npdf_jbig2_rect;

typedef struct npdf_jbig2_region_info {
  uint32_t width;
  uint32_t height;
  uint32_t x;
  uint32_t y;
  uint8_t flags;
} npdf_jbig2_region_info;

typedef struct npdf_jbig2_page_info {
  uint32_t width;
  uint32_t height;
  uint32_t x_resolution;
  uint32_t y_resolution;
  uint8_t flags;
  uint16_t stripe_height;
  uint8_t default_pixel;
  uint8_t is_lossless;
} npdf_jbig2_page_info;

typedef struct npdf_jbig2_bitstream {
  const uint8_t* _Nullable _Unchecked __counted_by_or_null(size) data;
  size_t size;
  uint32_t byte_idx;
  uint32_t bit_idx;
  uint64_t key;
} npdf_jbig2_bitstream;

/* `__unsafe` only for following the borrow; bounds come from size. */
static inline const uint8_t* _Nullable __bidi_indexable
npdf_jbig2_bitstream_data(const npdf_jbig2_bitstream* stream) {
  if (!stream) return NULL;
#ifdef __SAFE_C__
  __unsafe { return stream->data; }
#else
  return stream->data;
#endif
}

typedef struct npdf_jbig2_image {
  uint8_t* _Nullable _Unchecked __counted_by_or_null(data_size) data;
  size_t data_size;
  uint8_t owns_data;
  int32_t width;
  int32_t height;
  int32_t stride;
} npdf_jbig2_image;

/* `__unsafe` only for following the borrow; bounds come from data_size. */
static inline uint8_t* _Nullable __bidi_indexable
npdf_jbig2_image_data(const npdf_jbig2_image* image) {
  if (!image) return NULL;
#ifdef __SAFE_C__
  __unsafe { return image->data; }
#else
  return image->data;
#endif
}

#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
__unsafe static inline uint8_t *_Owned _Nullable __counted_by_or_null(*out_cap)
npdf_jbig2_alloc_bytes(const npdf_codec_allocator *a, size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count) return NULL;
  void *_Owned __single p = npdf_codec_alloc(a, count);
  if (!p) return NULL;
  *out_cap = count;
  return (uint8_t *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(uint8_t *, p, count);
}
__unsafe static inline uint8_t *_Owned _Nullable __counted_by_or_null(*out_cap)
npdf_jbig2_realloc_bytes(const npdf_codec_allocator *a,
                         uint8_t *_Owned _Nullable old, size_t count,
                         size_t *out_cap) {
  *out_cap = 0;
  if (!count) return NULL;
  void *_Owned __single p = npdf_codec_realloc(a, old, count);
  if (!p) return NULL;
  *out_cap = count;
  return (uint8_t *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(uint8_t *, p, count);
}
#else
static inline uint8_t *npdf_jbig2_alloc_bytes(const npdf_codec_allocator *a,
                                              size_t count, size_t *out_cap) {
  *out_cap = 0;
  uint8_t *p = (uint8_t *)npdf_codec_alloc(a, count);
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
static inline uint8_t *npdf_jbig2_realloc_bytes(const npdf_codec_allocator *a,
                                                uint8_t *old, size_t count,
                                                size_t *out_cap) {
  *out_cap = 0;
  uint8_t *p = (uint8_t *)npdf_codec_realloc(a, old, count);
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
#endif

typedef struct npdf_jbig2_symbol_dict {
  npdf_jbig2_image *_Owned _Nullable __counted_by_or_null(capacity) images;
  size_t count;
  size_t capacity;
} npdf_jbig2_symbol_dict;

typedef struct npdf_jbig2_pattern_dict {
  npdf_jbig2_image *_Owned _Nullable __counted_by_or_null(capacity) patterns;
  size_t count;
  size_t capacity;
  uint32_t width;
  uint32_t height;
} npdf_jbig2_pattern_dict;

#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
__unsafe static inline npdf_jbig2_image *_Owned _Nullable
__counted_by_or_null(*out_cap)
npdf_jbig2_realloc_images(const npdf_codec_allocator *a,
                          npdf_jbig2_image *_Owned _Nullable old,
                          size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(npdf_jbig2_image)) return NULL;
  void *_Owned __single p = npdf_codec_realloc(a, old, count * sizeof(npdf_jbig2_image));
  if (!p) return NULL;
  *out_cap = count;
  return (npdf_jbig2_image *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(npdf_jbig2_image *, p,
                                    count * sizeof(npdf_jbig2_image));
}
#else
static inline npdf_jbig2_image *npdf_jbig2_realloc_images(
    const npdf_codec_allocator *a, npdf_jbig2_image *old,
    size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(npdf_jbig2_image)) return NULL;
  npdf_jbig2_image *p =
      (npdf_jbig2_image *)npdf_codec_realloc(a, old, count * sizeof(npdf_jbig2_image));
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
#endif

struct npdf_jbig2_huffman_table;
typedef struct npdf_jbig2_segment {
  uint32_t number;
  uint8_t type;
  uint8_t page_association_size;
  uint8_t deferred_non_retain;
  int32_t referred_to_segment_count;
  uint32_t *_Owned _Nullable __counted_by_or_null(referred_to_segment_capacity)
      referred_to_segment_numbers;
  size_t referred_to_segment_capacity;
  uint32_t page_association;
  uint32_t data_length;
  uint32_t header_length;
  uint32_t data_offset;
  uint64_t key;
  npdf_jbig2_segment_state state;
  npdf_jbig2_result_type result_type;
  npdf_jbig2_symbol_dict *_Owned _Nullable symbol_dict;
  npdf_jbig2_pattern_dict *_Owned _Nullable pattern_dict;
  npdf_jbig2_image *_Owned _Nullable image;
  struct npdf_jbig2_huffman_table *_Owned _Nullable huffman_table;
} npdf_jbig2_segment;

#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
/* Per-type audited boundary for the pluggable void* allocator: the returned
 * element count and pointer are stated together, once. */
__unsafe static inline npdf_jbig2_segment *_Owned _Nullable
__counted_by_or_null(*out_cap)
npdf_jbig2_realloc_segments(const npdf_codec_allocator *a,
                            npdf_jbig2_segment *_Owned _Nullable old,
                            size_t cap, size_t *out_cap) {
  *out_cap = 0;
  if (!cap || cap > SIZE_MAX / sizeof(npdf_jbig2_segment)) return NULL;
  void *_Owned __single p =
      npdf_codec_realloc(a, old, cap * sizeof(npdf_jbig2_segment));
  if (!p) return NULL;
  *out_cap = cap;
  return (npdf_jbig2_segment *_Owned __counted_by(cap) __bidi_indexable)
      __unsafe_forge_bidi_indexable(npdf_jbig2_segment *, p,
                                    cap * sizeof(npdf_jbig2_segment));
}
#else
static inline npdf_jbig2_segment *npdf_jbig2_realloc_segments(
    const npdf_codec_allocator *a, npdf_jbig2_segment *old, size_t cap,
    size_t *out_cap) {
  *out_cap = 0;
  if (!cap || cap > SIZE_MAX / sizeof(npdf_jbig2_segment)) return NULL;
  npdf_jbig2_segment *p =
      (npdf_jbig2_segment *)npdf_codec_realloc(a, old, cap * sizeof(*p));
  if (!p) return NULL;
  *out_cap = cap;
  return p;
}
#endif

typedef struct npdf_jbig2_table_line {
  int16_t prefix_length;
  int16_t range_length;
  int32_t range_low;
} npdf_jbig2_table_line;

typedef struct npdf_jbig2_huffman_table {
  uint8_t is_ok;
  uint8_t has_oob;
  size_t oob_index;
  int* _Owned _Nullable __counted_by_or_null(count) codes;
  int* _Owned _Nullable __counted_by_or_null(count) prefix_lengths;
  int* _Owned _Nullable __counted_by_or_null(count) range_lengths;
  int* _Owned _Nullable __counted_by_or_null(count) range_lows;
  size_t count;
} npdf_jbig2_huffman_table;

#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
__unsafe static inline npdf_jbig2_image *_Owned _Nullable
npdf_jbig2_alloc_image(const npdf_codec_allocator *a) {
  void *_Owned __single p = npdf_codec_alloc(a, sizeof(npdf_jbig2_image));
  if (!p) return NULL;
  return (npdf_jbig2_image *_Owned __counted_by(1) __bidi_indexable)
      __unsafe_forge_bidi_indexable(npdf_jbig2_image *, p, sizeof(npdf_jbig2_image));
}
#undef NPDF_JBIG2_ALLOC_ONE_FN
__unsafe static inline uint32_t *_Owned _Nullable __counted_by_or_null(*out_cap)
npdf_jbig2_alloc_u32(const npdf_codec_allocator *a, size_t count,
                     size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(uint32_t)) return NULL;
  void *_Owned __single p = npdf_codec_alloc(a, count * sizeof(uint32_t));
  if (!p) return NULL;
  *out_cap = count;
  return (uint32_t *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(uint32_t *, p, count * sizeof(uint32_t));
}
__unsafe static inline int *_Owned _Nullable __counted_by_or_null(*out_cap)
npdf_jbig2_alloc_ints(const npdf_codec_allocator *a, size_t count,
                      size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(int)) return NULL;
  void *_Owned __single p = npdf_codec_alloc(a, count * sizeof(int));
  if (!p) return NULL;
  *out_cap = count;
  return (int *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(int *, p, count * sizeof(int));
}
#else
static inline npdf_jbig2_image *npdf_jbig2_alloc_image(const npdf_codec_allocator *a) {
  return (npdf_jbig2_image *)npdf_codec_alloc(a, sizeof(npdf_jbig2_image));
}
static inline uint32_t *npdf_jbig2_alloc_u32(const npdf_codec_allocator *a,
                                             size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(uint32_t)) return NULL;
  uint32_t *p = (uint32_t *)npdf_codec_alloc(a, count * sizeof(uint32_t));
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
static inline int *npdf_jbig2_alloc_ints(const npdf_codec_allocator *a,
                                         size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(int)) return NULL;
  int *p = (int *)npdf_codec_alloc(a, count * sizeof(int));
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
#endif

extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b1[];
extern const size_t npdf_jbig2_huffman_table_b1_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b2[];
extern const size_t npdf_jbig2_huffman_table_b2_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b3[];
extern const size_t npdf_jbig2_huffman_table_b3_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b4[];
extern const size_t npdf_jbig2_huffman_table_b4_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b5[];
extern const size_t npdf_jbig2_huffman_table_b5_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b6[];
extern const size_t npdf_jbig2_huffman_table_b6_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b7[];
extern const size_t npdf_jbig2_huffman_table_b7_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b8[];
extern const size_t npdf_jbig2_huffman_table_b8_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b9[];
extern const size_t npdf_jbig2_huffman_table_b9_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b10[];
extern const size_t npdf_jbig2_huffman_table_b10_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b11[];
extern const size_t npdf_jbig2_huffman_table_b11_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b12[];
extern const size_t npdf_jbig2_huffman_table_b12_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b13[];
extern const size_t npdf_jbig2_huffman_table_b13_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b14[];
extern const size_t npdf_jbig2_huffman_table_b14_size;
extern const npdf_jbig2_table_line npdf_jbig2_huffman_table_b15[];
extern const size_t npdf_jbig2_huffman_table_b15_size;

typedef struct npdf_jbig2_arith_ctx {
  uint8_t mps;
  uint8_t index;
} npdf_jbig2_arith_ctx;

#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
__unsafe static inline npdf_jbig2_arith_ctx *_Owned _Nullable
__counted_by_or_null(*out_cap)
npdf_jbig2_alloc_arith_ctxs(const npdf_codec_allocator *a, size_t count,
                            size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(npdf_jbig2_arith_ctx)) return NULL;
  void *_Owned __single p = npdf_codec_alloc(a, count * sizeof(npdf_jbig2_arith_ctx));
  if (!p) return NULL;
  *out_cap = count;
  return (npdf_jbig2_arith_ctx *_Owned __counted_by(count) __bidi_indexable)
      __unsafe_forge_bidi_indexable(npdf_jbig2_arith_ctx *, p,
                                    count * sizeof(npdf_jbig2_arith_ctx));
}
#else
static inline npdf_jbig2_arith_ctx *npdf_jbig2_alloc_arith_ctxs(
    const npdf_codec_allocator *a, size_t count, size_t *out_cap) {
  *out_cap = 0;
  if (!count || count > SIZE_MAX / sizeof(npdf_jbig2_arith_ctx)) return NULL;
  npdf_jbig2_arith_ctx *p =
      (npdf_jbig2_arith_ctx *)npdf_codec_alloc(a, count * sizeof(npdf_jbig2_arith_ctx));
  if (!p) return NULL;
  *out_cap = count;
  return p;
}
#endif

typedef struct npdf_jbig2_arith_decoder {
  uint8_t complete;
  uint8_t b;
  uint32_t c;
  uint32_t a;
  uint32_t ct;
  /* Decisions decoded since the end-of-data marker was reached (0 = not
   * reached). Bounds work on truncated/hostile streams; see arith_decode. */
  uint32_t marker_decodes;
  npdf_jbig2_bitstream* _Unchecked stream;
} npdf_jbig2_arith_decoder;

/* Borrowed stream accessor: `_Unchecked` field followed in one audited place. */
static npdf_jbig2_bitstream* _Unchecked
npdf_jbig2_arith_stream(const npdf_jbig2_arith_decoder* decoder) {
  __unsafe { return decoder->stream; }
}

typedef struct npdf_jbig2_arith_int_decoder {
  npdf_jbig2_arith_ctx iax[512];
} npdf_jbig2_arith_int_decoder;

typedef struct npdf_jbig2_arith_iaid_decoder {
  uint8_t symbol_code_len;
  npdf_jbig2_arith_ctx *_Owned _Nullable __counted_by_or_null(iaid_count) iaid;
  size_t iaid_count;
} npdf_jbig2_arith_iaid_decoder;

typedef struct npdf_jbig2_grd_proc {
  uint8_t mmr;
  uint8_t tpgdon;
  uint8_t use_skip;
  uint8_t gb_template;
  uint32_t width;
  uint32_t height;
  npdf_jbig2_image *_Nullable _Unchecked skip;
  int8_t gbat[8];
} npdf_jbig2_grd_proc;

typedef struct npdf_jbig2_symbol_dict_header {
  uint8_t huffman;
  uint8_t refagg;
  uint8_t template_id;
  uint8_t refinement_template;
  uint8_t huff_dh;
  uint8_t huff_dw;
  uint8_t huff_bitmap_size;
  uint8_t huff_agg_inst;
  uint32_t num_exported_symbols;
  uint32_t num_new_symbols;
  int8_t sdat[8];
  int8_t sdrat[4];
} npdf_jbig2_symbol_dict_header;

typedef struct npdf_jbig2_text_region_header {
  npdf_jbig2_region_info region;
  uint8_t huffman;
  uint8_t refine;
  uint8_t strip_count_log;
  uint8_t ref_corner;
  uint8_t transposed;
  uint8_t default_pixel;
  uint8_t refinement_template;
  npdf_jbig2_compose_op compose_op;
  int8_t ds_offset;
  uint32_t num_instances;
  uint8_t huff_fs;
  uint8_t huff_ds;
  uint8_t huff_dt;
  uint8_t huff_rdw;
  uint8_t huff_rdh;
  uint8_t huff_rdx;
  uint8_t huff_rdy;
  uint8_t huff_rsize;
  int8_t sbrat[4];
} npdf_jbig2_text_region_header;

typedef struct npdf_jbig2_pattern_dict_header {
  uint8_t mmr;
  uint8_t template_id;
  uint32_t width;
  uint32_t height;
  uint32_t gray_max;
} npdf_jbig2_pattern_dict_header;

typedef struct npdf_jbig2_generic_refinement_region_header {
  npdf_jbig2_region_info region;
  uint8_t template_id;
  uint8_t typical_prediction;
  int8_t grat[4];
} npdf_jbig2_generic_refinement_region_header;

typedef struct npdf_jbig2_halftone_region_header {
  npdf_jbig2_region_info region;
  uint8_t mmr;
  uint8_t template_id;
  uint8_t enable_skip;
  uint8_t default_pixel;
  npdf_jbig2_compose_op compose_op;
  uint32_t grid_width;
  uint32_t grid_height;
  int32_t grid_x;
  int32_t grid_y;
  int32_t grid_vector_x;
  int32_t grid_vector_y;
} npdf_jbig2_halftone_region_header;

void npdf_jbig2_bitstream_init(
    npdf_jbig2_bitstream* stream,
    const uint8_t* data,
    size_t size,
    uint64_t key);
int32_t npdf_jbig2_bitstream_read_bits_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t bits,
    uint32_t* out_value);
int32_t npdf_jbig2_bitstream_read_bits_i32(
    npdf_jbig2_bitstream* stream,
    uint32_t bits,
    int32_t* out_value);
int32_t npdf_jbig2_bitstream_read_bit_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_value);
int32_t npdf_jbig2_bitstream_read_bit_bool(
    npdf_jbig2_bitstream* stream,
    uint8_t* out_value);
int32_t npdf_jbig2_bitstream_read_byte(
    npdf_jbig2_bitstream* stream,
    uint8_t* out_value);
int32_t npdf_jbig2_bitstream_read_u32(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_value);
int32_t npdf_jbig2_bitstream_read_u16(
    npdf_jbig2_bitstream* stream,
    uint16_t* out_value);
void npdf_jbig2_bitstream_align_byte(npdf_jbig2_bitstream* stream);
uint8_t npdf_jbig2_bitstream_current_byte(const npdf_jbig2_bitstream* stream);
void npdf_jbig2_bitstream_inc_byte(npdf_jbig2_bitstream* stream);
uint8_t npdf_jbig2_bitstream_current_byte_arith(const npdf_jbig2_bitstream* stream);
uint8_t npdf_jbig2_bitstream_next_byte_arith(const npdf_jbig2_bitstream* stream);
uint32_t npdf_jbig2_bitstream_offset(const npdf_jbig2_bitstream* stream);
void npdf_jbig2_bitstream_set_offset(npdf_jbig2_bitstream* stream, uint32_t offset);
void npdf_jbig2_bitstream_add_offset(npdf_jbig2_bitstream* stream, uint32_t delta);
uint32_t npdf_jbig2_bitstream_bit_position(const npdf_jbig2_bitstream* stream);
void npdf_jbig2_bitstream_set_bit_position(npdf_jbig2_bitstream* stream, uint32_t bit_pos);
const uint8_t* _Nullable npdf_jbig2_bitstream_pointer(const npdf_jbig2_bitstream* stream);
uint32_t npdf_jbig2_bitstream_bytes_left(const npdf_jbig2_bitstream* stream);
int npdf_jbig2_bitstream_in_bounds(const npdf_jbig2_bitstream* stream);

int npdf_jbig2_image_init(
    npdf_codec_ctx* context,
    npdf_jbig2_image* image,
    int32_t width,
    int32_t height);
int npdf_jbig2_image_init_external(
    npdf_jbig2_image* image,
    int32_t width,
    int32_t height,
    int32_t stride,
    uint8_t* data);
void npdf_jbig2_image_destroy(npdf_codec_ctx* context, npdf_jbig2_image* image);
int npdf_jbig2_image_copy(
    npdf_codec_ctx* context,
    npdf_jbig2_image* out_image,
    const npdf_jbig2_image* source);
int npdf_jbig2_image_valid_size(int32_t width, int32_t height);
int npdf_jbig2_image_get_pixel(const npdf_jbig2_image* image, int32_t x, int32_t y);
void npdf_jbig2_image_set_pixel(npdf_jbig2_image* image, int32_t x, int32_t y, int value);
const uint8_t* _Nullable npdf_jbig2_image_get_line_const(const npdf_jbig2_image* image, int32_t y);
uint8_t* _Nullable npdf_jbig2_image_get_line(npdf_jbig2_image* image, int32_t y);
void npdf_jbig2_image_copy_line(npdf_jbig2_image* image, int32_t dest_y, int32_t src_y);
void npdf_jbig2_image_fill(npdf_jbig2_image* image, int value);
int npdf_jbig2_image_expand(
    npdf_codec_ctx* context,
    npdf_jbig2_image* image,
    int32_t height,
    int value);
int npdf_jbig2_image_compose_from(
    npdf_jbig2_image* dest,
    int64_t x,
    int64_t y,
    const npdf_jbig2_image* source,
    npdf_jbig2_compose_op op);

void npdf_jbig2_symbol_dict_init(npdf_jbig2_symbol_dict* dict);
void npdf_jbig2_symbol_dict_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* dict);
int npdf_jbig2_symbol_dict_add_image(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* dict,
    const npdf_jbig2_image* image);
int npdf_jbig2_symbol_dict_deep_copy(
    npdf_codec_ctx* context,
    npdf_jbig2_symbol_dict* out_dict,
    const npdf_jbig2_symbol_dict* source);
size_t npdf_jbig2_symbol_dict_count(const npdf_jbig2_symbol_dict* dict);
npdf_jbig2_image* _Nullable npdf_jbig2_symbol_dict_get(
    npdf_jbig2_symbol_dict* dict,
    size_t index);
const npdf_jbig2_image* _Nullable npdf_jbig2_symbol_dict_get_const(
    const npdf_jbig2_symbol_dict* dict,
    size_t index);

void npdf_jbig2_pattern_dict_init(npdf_jbig2_pattern_dict* dict);
void npdf_jbig2_pattern_dict_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_pattern_dict* dict);
int npdf_jbig2_pattern_dict_add(
    npdf_codec_ctx* context,
    npdf_jbig2_pattern_dict* dict,
    const npdf_jbig2_image* pattern);
void npdf_jbig2_pattern_dict_set_dimensions(
    npdf_jbig2_pattern_dict* dict,
    uint32_t width,
    uint32_t height);
size_t npdf_jbig2_pattern_dict_count(const npdf_jbig2_pattern_dict* dict);
npdf_jbig2_image* _Nullable npdf_jbig2_pattern_dict_get(
    npdf_jbig2_pattern_dict* dict,
    size_t index);
const npdf_jbig2_image* _Nullable npdf_jbig2_pattern_dict_get_const(
    const npdf_jbig2_pattern_dict* dict,
    size_t index);

void npdf_jbig2_segment_init(npdf_jbig2_segment* segment);
void npdf_jbig2_segment_destroy(
    npdf_codec_ctx* context, npdf_jbig2_segment *_Empties segment);
int npdf_jbig2_segment_set_referred_count(
    npdf_codec_ctx* context,
    npdf_jbig2_segment* segment,
    int32_t count);
int npdf_jbig2_segment_parse_header(
    npdf_codec_ctx* context,
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_segment* segment);

void npdf_jbig2_huffman_table_init(npdf_jbig2_huffman_table* table);
void npdf_jbig2_huffman_table_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table);
int npdf_jbig2_huffman_table_init_standard(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table,
    const npdf_jbig2_table_line* __counted_by(line_count) lines,
    size_t line_count,
    int has_oob);
int npdf_jbig2_huffman_table_init_encoded(
    npdf_codec_ctx* context,
    npdf_jbig2_huffman_table* table,
    npdf_jbig2_bitstream* stream);
int npdf_jbig2_huffman_table_decode(
    npdf_jbig2_huffman_table* table,
    npdf_jbig2_bitstream* stream,
    int32_t* out_value);

void npdf_jbig2_arith_ctx_init(npdf_jbig2_arith_ctx* context);
void npdf_jbig2_arith_decoder_init(
    npdf_jbig2_arith_decoder* decoder,
    npdf_jbig2_bitstream* stream);
int npdf_jbig2_arith_decode(
    npdf_jbig2_arith_decoder* decoder,
    npdf_jbig2_arith_ctx* context);

void npdf_jbig2_arith_int_decoder_init(npdf_jbig2_arith_int_decoder* decoder);
int npdf_jbig2_arith_int_decode(
    npdf_jbig2_arith_int_decoder* decoder,
    npdf_jbig2_arith_decoder* arith_decoder,
    int* out_value);
int npdf_jbig2_arith_iaid_decoder_init(
    npdf_codec_ctx* context,
    npdf_jbig2_arith_iaid_decoder* decoder,
    uint8_t symbol_code_len);
void npdf_jbig2_arith_iaid_decoder_destroy(
    npdf_codec_ctx* context,
    npdf_jbig2_arith_iaid_decoder* decoder);
void npdf_jbig2_arith_iaid_decode(
    npdf_jbig2_arith_iaid_decoder* decoder,
    npdf_jbig2_arith_decoder* arith_decoder,
    uint32_t* out_value);

void npdf_jbig2_grd_proc_init(npdf_jbig2_grd_proc* proc);
int npdf_jbig2_grd_proc_decode_arith(
    npdf_codec_ctx* context,
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_arith_decoder* arith_decoder,
    npdf_jbig2_arith_ctx* __counted_by(gb_context_count) gb_contexts,
    size_t gb_context_count,
    npdf_jbig2_image* out_image);
int npdf_jbig2_grd_proc_decode_mmr(
    npdf_codec_ctx* context,
    const npdf_jbig2_grd_proc* proc,
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_image* out_image);
int npdf_jbig2_parse_region_info(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_region_info* out_region);
int npdf_jbig2_parse_page_info(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_page_info* out_page_info);
int npdf_jbig2_parse_generic_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_region_info* out_region,
    npdf_jbig2_grd_proc* out_proc);
int npdf_jbig2_parse_symbol_dict_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_symbol_dict_header* out_header);
int npdf_jbig2_parse_text_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_text_region_header* out_header);
int npdf_jbig2_parse_pattern_dict_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_pattern_dict_header* out_header);
int npdf_jbig2_parse_generic_refinement_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_generic_refinement_region_header* out_header);
int npdf_jbig2_parse_halftone_region_header(
    npdf_jbig2_bitstream* stream,
    npdf_jbig2_halftone_region_header* out_header);
int npdf_jbig2_parse_end_of_stripe(
    npdf_jbig2_bitstream* stream,
    uint32_t* out_y_location);
int npdf_jbig2_page_init_from_info(
    npdf_codec_ctx* context,
    const npdf_jbig2_page_info* page_info,
    npdf_jbig2_image* out_page);
int npdf_jbig2_page_compose_region(
    npdf_jbig2_image* page,
    const npdf_jbig2_region_info* region,
    const npdf_jbig2_image* image);
int npdf_jbig2_decode_page(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t data_size,
    const uint8_t* globals,
    size_t globals_size,
    npdf_jbig2_image* out_page);

/* Typed audit boundary for single-object allocations of pointer-holding
 * decoder structures through the pluggable void* allocator. */
#if defined(__SAFE_C__) && !defined(NPDF_CODEC_EXTERNAL)
#define NPDF_JBIG2_ALLOC_ONE_FN(name, T)                                   \
__unsafe static inline T *_Owned _Nullable                                 \
name(const npdf_codec_allocator *a) {                                      \
  void *_Owned __single p = npdf_codec_alloc(a, sizeof(T));               \
  if (!p) return NULL;                                                    \
  return (T *_Owned __counted_by(1) __bidi_indexable)                     \
      __unsafe_forge_bidi_indexable(T *, p, sizeof(T));                   \
}
#else
#define NPDF_JBIG2_ALLOC_ONE_FN(name, T)                     \
static inline T *name(const npdf_codec_allocator *a) {       \
  return (T *)npdf_codec_alloc(a, sizeof(T));               \
}
#endif
NPDF_JBIG2_ALLOC_ONE_FN(npdf_jbig2_alloc_symbol_dict, npdf_jbig2_symbol_dict)
NPDF_JBIG2_ALLOC_ONE_FN(npdf_jbig2_alloc_pattern_dict, npdf_jbig2_pattern_dict)
NPDF_JBIG2_ALLOC_ONE_FN(npdf_jbig2_alloc_huffman_table, npdf_jbig2_huffman_table)
#undef NPDF_JBIG2_ALLOC_ONE_FN

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* NPDF_JBIG2_H_ */
