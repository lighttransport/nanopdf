#include "npdf-jpx.h"

/* Upper bound on width * height * components: the SIZ dimensions are
 * untrusted, and the decoder also keeps int32 coefficients per sample.
 * Matches the 100M-sample cap of npdf-image.c. */
#ifndef NPDF_JPX_MAX_SAMPLES
#define NPDF_JPX_MAX_SAMPLES 100000000u
#endif
#include <stdlib.h>
#include "npdf-safec.h"

#include <string.h>

/* Typed zero/free dispatch: Safe-C rejects zeroing or freeing a struct that
 * holds pointers through void*, so each pointer-holding type gets its own
 * small audited helper. Plain C uses the same helpers. */
#define NPDF_JPX_ZERO_FN(name, T)                                         \
__unsafe static inline void name(T *p, int val, size_t n) {                 \
  memset(NPDF_VIEW(char *, p, n), val, n);                                 \
}
#define NPDF_JPX_FREE_FN(name, T)                                         \
__unsafe static inline void name(const npdf_codec_allocator *a,            \
                                 T *_Owned _Nullable p) {                  \
  npdf_codec_free(a, p);                                                   \
}

NPDF_JPX_ZERO_FN(jpx_zero_header, npdf_jpx_header)
NPDF_JPX_ZERO_FN(jpx_zero_cod, npdf_jpx_cod_params)
NPDF_JPX_ZERO_FN(jpx_zero_qcd, npdf_jpx_qcd_params)
NPDF_JPX_ZERO_FN(jpx_zero_comment, npdf_jpx_comment)
NPDF_JPX_ZERO_FN(jpx_zero_tlm, npdf_jpx_tlm_marker)
NPDF_JPX_ZERO_FN(jpx_zero_plm, npdf_jpx_packet_length_marker)
NPDF_JPX_ZERO_FN(jpx_zero_indexed, npdf_jpx_indexed_data)
NPDF_JPX_ZERO_FN(jpx_zero_tag_tree, npdf_jpx_tag_tree)
NPDF_JPX_ZERO_FN(jpx_zero_tag_tree_level, npdf_jpx_tag_tree_level)
NPDF_JPX_ZERO_FN(jpx_zero_tile_component, npdf_jpx_tile_component)
NPDF_JPX_ZERO_FN(jpx_zero_subband, npdf_jpx_subband)
NPDF_JPX_ZERO_FN(jpx_zero_res_level, npdf_jpx_res_level)
NPDF_JPX_ZERO_FN(jpx_zero_codeblock, npdf_jpx_codeblock)
NPDF_JPX_ZERO_FN(jpx_zero_mq_decoder, npdf_jpx_mq_decoder)

NPDF_JPX_FREE_FN(jpx_free_header, npdf_jpx_header)
NPDF_JPX_FREE_FN(jpx_free_cod, npdf_jpx_cod_params)
NPDF_JPX_FREE_FN(jpx_free_qcd, npdf_jpx_qcd_params)
NPDF_JPX_FREE_FN(jpx_free_comment, npdf_jpx_comment)
NPDF_JPX_FREE_FN(jpx_free_tlm, npdf_jpx_tlm_marker)
NPDF_JPX_FREE_FN(jpx_free_plm, npdf_jpx_packet_length_marker)
NPDF_JPX_FREE_FN(jpx_free_indexed, npdf_jpx_indexed_data)
NPDF_JPX_FREE_FN(jpx_free_tag_tree, npdf_jpx_tag_tree)
NPDF_JPX_FREE_FN(jpx_free_tag_tree_level, npdf_jpx_tag_tree_level)
NPDF_JPX_FREE_FN(jpx_free_tile_component, npdf_jpx_tile_component)
NPDF_JPX_FREE_FN(jpx_free_subband, npdf_jpx_subband)
NPDF_JPX_FREE_FN(jpx_free_res_level, npdf_jpx_res_level)
NPDF_JPX_FREE_FN(jpx_free_codeblock, npdf_jpx_codeblock)
NPDF_JPX_FREE_FN(jpx_free_mq_decoder, npdf_jpx_mq_decoder)
__unsafe static void jpx_free_i32_span(const npdf_codec_allocator *a,
                              jpx_i32_span *_Owned _Nullable p) {
  npdf_codec_free(a, p);
}

#define jpx_memset(p, v, n)                                               \
  _Generic((p),                                                           \
    npdf_jpx_header *: jpx_zero_header,                                   \
    npdf_jpx_cod_params *: jpx_zero_cod,                                  \
    npdf_jpx_qcd_params *: jpx_zero_qcd,                                  \
    npdf_jpx_comment *: jpx_zero_comment,                                 \
    npdf_jpx_tlm_marker *: jpx_zero_tlm,                                  \
    npdf_jpx_packet_length_marker *: jpx_zero_plm,                        \
    npdf_jpx_indexed_data *: jpx_zero_indexed,                            \
    npdf_jpx_tag_tree *: jpx_zero_tag_tree,                               \
    npdf_jpx_tag_tree_level *: jpx_zero_tag_tree_level,                   \
    npdf_jpx_tile_component *: jpx_zero_tile_component,                  \
    npdf_jpx_subband *: jpx_zero_subband,                                 \
    npdf_jpx_res_level *: jpx_zero_res_level,                             \
    npdf_jpx_codeblock *: jpx_zero_codeblock,                             \
    npdf_jpx_mq_decoder *: jpx_zero_mq_decoder,                           \
    default: jpx_zero_bytes)((p), (v), (n))
__unsafe static inline void jpx_zero_bytes(void *p, int v, size_t n) {
  memset(NPDF_VIEW(char *, p, n), v, n);
}

#define jpx_free(a, p)                                                    \
  _Generic((p),                                                           \
    npdf_jpx_header *: jpx_free_header,                                   \
    npdf_jpx_cod_params *: jpx_free_cod,                                  \
    npdf_jpx_qcd_params *: jpx_free_qcd,                                  \
    npdf_jpx_comment *: jpx_free_comment,                                 \
    npdf_jpx_tlm_marker *: jpx_free_tlm,                                  \
    npdf_jpx_packet_length_marker *: jpx_free_plm,                        \
    npdf_jpx_indexed_data *: jpx_free_indexed,                            \
    npdf_jpx_tag_tree *: jpx_free_tag_tree,                               \
    npdf_jpx_tag_tree_level *: jpx_free_tag_tree_level,                   \
    npdf_jpx_tile_component *: jpx_free_tile_component,                  \
    npdf_jpx_subband *: jpx_free_subband,                                 \
    npdf_jpx_res_level *: jpx_free_res_level,                             \
    npdf_jpx_codeblock *: jpx_free_codeblock,                             \
    npdf_jpx_mq_decoder *: jpx_free_mq_decoder,                           \
    default: jpx_free_bytes)((a), (p))
static inline void jpx_free_bytes(const npdf_codec_allocator *a,
                                           void *_Owned _Nullable p) {
  npdf_codec_free(a, p);
}

NPDF_JPX_ALLOC_FN(jpx_alloc_component, npdf_jpx_component)
NPDF_JPX_ALLOC_FN(jpx_alloc_i32_span, jpx_i32_span)
NPDF_JPX_ALLOC_FN(jpx_alloc_cod, npdf_jpx_cod_params)
NPDF_JPX_ALLOC_FN(jpx_alloc_qcd, npdf_jpx_qcd_params)
NPDF_JPX_ALLOC_FN(jpx_alloc_rgn, npdf_jpx_rgn_params)
NPDF_JPX_ALLOC_FN(jpx_alloc_u8, uint8_t)
NPDF_JPX_ALLOC_FN(jpx_alloc_qcd_step, npdf_jpx_qcd_step_size)
NPDF_JPX_ALLOC_FN(jpx_alloc_crg, npdf_jpx_crg_offset)
NPDF_JPX_ALLOC_FN(jpx_alloc_tag_tree, npdf_jpx_tag_tree)
NPDF_JPX_ALLOC_FN(jpx_alloc_tag_tree_level, npdf_jpx_tag_tree_level)
NPDF_JPX_ALLOC_FN(jpx_alloc_tag_tree_node, npdf_jpx_tag_tree_node)
NPDF_JPX_ALLOC_FN(jpx_alloc_codeblock, npdf_jpx_codeblock)
NPDF_JPX_ALLOC_FN(jpx_alloc_subband, npdf_jpx_subband)
NPDF_JPX_ALLOC_FN(jpx_alloc_res_level, npdf_jpx_res_level)
NPDF_JPX_ALLOC_FN(jpx_alloc_tile_component, npdf_jpx_tile_component)
NPDF_JPX_ALLOC_N_FN(jpx_alloc_n_i32, int32_t)
NPDF_JPX_ALLOC_N_FN(jpx_alloc_n_float, float)
NPDF_JPX_ALLOC_N_FN(jpx_alloc_n_u8, uint8_t)
NPDF_JPX_ALLOC_N_FN(jpx_alloc_n_size, size_t)
NPDF_JPX_REALLOC_EXACT_FN(jpx_realloc_exact_u8, uint8_t)

typedef struct {
  size_t n;
  int32_t* _Nullable _Owned __counted_by_or_null(n) p;
} jpx_scratch_i32;
typedef struct {
  size_t n;
  float* _Nullable _Owned __counted_by_or_null(n) p;
} jpx_scratch_float;
static void jpx_scratch_i32_init(jpx_scratch_i32* s,
                                 const npdf_codec_allocator* a, size_t n) {
  int32_t* _Owned _Nullable p = jpx_alloc_n_i32(a, n);
  size_t cnt = p ? n : 0;
  npdf_codec_free(a, _Take(s->p));
  _Set(s->p, s->n, _Take(p), cnt);
}
static void jpx_scratch_float_init(jpx_scratch_float* s,
                                   const npdf_codec_allocator* a, size_t n) {
  float* _Owned _Nullable p = jpx_alloc_n_float(a, n);
  size_t cnt = p ? n : 0;
  npdf_codec_free(a, _Take(s->p));
  _Set(s->p, s->n, _Take(p), cnt);
}

NPDF_JPX_REALLOC_FN(jpx_realloc_poc, npdf_jpx_poc_entry)
NPDF_JPX_REALLOC_FN(jpx_realloc_comment, npdf_jpx_comment)
NPDF_JPX_REALLOC_FN(jpx_realloc_indexed, npdf_jpx_indexed_data)
NPDF_JPX_REALLOC_FN(jpx_realloc_plm, npdf_jpx_packet_length_marker)
NPDF_JPX_REALLOC_FN(jpx_realloc_u32, uint32_t)
NPDF_JPX_REALLOC_FN(jpx_realloc_tlm, npdf_jpx_tlm_marker)
NPDF_JPX_REALLOC_FN(jpx_realloc_int, int)
NPDF_JPX_REALLOC_FN(jpx_realloc_u8, uint8_t)

static void jpx_set_components(const npdf_codec_allocator* a, npdf_jpx_header* h,
                               npdf_jpx_component* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(h->siz.components));
  _Set(h->siz.components, h->siz.num_components, _Take(p), (uint16_t)n);
}
static void jpx_set_cod_precincts(const npdf_codec_allocator* a, npdf_jpx_cod_params* cod,
                                  uint8_t* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(cod->precinct_sizes));
  _Set(cod->precinct_sizes, cod->precinct_size_count, _Take(p), n);
}
static void jpx_set_qcd_steps(const npdf_codec_allocator* a, npdf_jpx_qcd_params* qcd,
                              npdf_jpx_qcd_step_size* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(qcd->step_sizes));
  _Set(qcd->step_sizes, qcd->step_size_count, _Take(p), n);
}

#define NPDF_JPX_VIEW_FN(name, T)                                         \
__unsafe static T* __bidi_indexable name(T* _Nullable p, size_t n) {       \
  return NPDF_VIEW(T*, p, n ? n : 1);                                     \
}
NPDF_JPX_VIEW_FN(jpx_view_cod, npdf_jpx_cod_params)
NPDF_JPX_VIEW_FN(jpx_view_qcd, npdf_jpx_qcd_params)
/* __unsafe is required for NPDF_VIEW's forge, while the body's ownership
 * checks pass; silence only -Wunused-unsafe for these two trivial views. */
#if defined(__SAFE_C__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-unsafe"
#endif
__unsafe static npdf_jpx_rgn_params* __bidi_indexable jpx_view_rgn(
    npdf_jpx_rgn_params* _Nullable p, size_t n) {
  return NPDF_VIEW(npdf_jpx_rgn_params*, p, n ? n : 1);
}
#if defined(__SAFE_C__)
#pragma clang diagnostic pop
#endif
NPDF_JPX_VIEW_FN(jpx_view_u8, uint8_t)
NPDF_JPX_VIEW_FN(jpx_view_comment, npdf_jpx_comment)
NPDF_JPX_VIEW_FN(jpx_view_poc, npdf_jpx_poc_entry)
NPDF_JPX_VIEW_FN(jpx_view_indexed, npdf_jpx_indexed_data)
NPDF_JPX_VIEW_FN(jpx_view_plm, npdf_jpx_packet_length_marker)
NPDF_JPX_VIEW_FN(jpx_view_tlm, npdf_jpx_tlm_marker)

__unsafe static void jpx_set_levels(npdf_jpx_tag_tree* tree,
                           npdf_jpx_tag_tree_level* _Owned _Nullable __counted_by_or_null(n) levels, size_t n) {
  _Set(tree->levels, tree->level_count, _Take(levels), n);
}
static void jpx_set_level_nodes(const npdf_codec_allocator* a, npdf_jpx_tag_tree_level* lv,
                                npdf_jpx_tag_tree_node* _Owned _Nullable __counted_by_or_null(n) nodes, size_t n) {
  npdf_codec_free(a, _Take(lv->nodes));
  _Set(lv->nodes, lv->node_count, _Take(nodes), n);
}
/* explicit setters for the counted tile-component fields */
static void jpx_set_tc_coeffs(const npdf_codec_allocator* a, npdf_jpx_tile_component* tc,
                              int32_t* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(tc->coeffs));
  _Set(tc->coeffs, tc->coeff_count, _Take(p), n);
}
__unsafe static void jpx_set_tc_res_levels(npdf_jpx_tile_component* tc,
                                  npdf_jpx_res_level* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  _Set(tc->res_levels, tc->res_level_count, _Take(p), n);
}
__unsafe static void jpx_set_res_subbands(npdf_jpx_res_level* res,
                                 npdf_jpx_subband* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  _Set(res->subbands, res->subband_count, _Take(p), n);
}
__unsafe static const uint8_t* __bidi_indexable jpx_reader_data(const npdf_jpx_bit_reader* r) {
  return NPDF_VIEW(const uint8_t*, r->data, r->size ? r->size : 1);
}
__unsafe static const uint8_t* __bidi_indexable jpx_mq_data(const npdf_jpx_mq_decoder* d) {
  return NPDF_VIEW(const uint8_t*, d->data, d->size ? d->size : 1);
}
__unsafe static const uint8_t* __bidi_indexable jpx_cb_data(const npdf_jpx_codeblock* cb) {
  return NPDF_VIEW(const uint8_t*, cb->data, cb->data_size ? cb->data_size : 1);
}
__unsafe static const uint8_t* __bidi_indexable jpx_cbytes_view(const jpx_const_bytes* b) {
  return NPDF_VIEW(const uint8_t*, b->p, b->n ? b->n : 1);
}
__unsafe static int32_t* __bidi_indexable jpx_span_view(const jpx_i32_span* s, size_t n) {
  return NPDF_VIEW(int32_t*, s->p, n);
}
__unsafe static const int32_t* __bidi_indexable jpx_cspan_view(const jpx_const_i32_span* s,
                                                              size_t n) {
  return NPDF_VIEW(const int32_t*, s->p, n);
}
#if defined(__SAFE_C__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-unsafe"
#endif
__unsafe static uint8_t* _Owned _Nullable jpx_out_take(jpx_out_bytes* _Empties b) {
  uint8_t* _Owned _Nullable p = _Take(b->p);
  _Set(b->p, b->n, NULL, 0);
  return p;
}
#if defined(__SAFE_C__)
#pragma clang diagnostic pop
#endif
static void jpx_out_reset(const npdf_codec_allocator* a, jpx_out_bytes* _Empties b) {
  npdf_codec_free(a, _Take(b->p));
  _Set(b->p, b->n, NULL, 0);
}
__unsafe static void jpx_out_indexed_init(jpx_out_indexed* b,
                                 npdf_jpx_indexed_data* _Owned _Nullable p,
                                 size_t n) {
  b->n = n;
  b->p = _Take(p);
}
__unsafe static void jpx_out_plm_init(jpx_out_plm* b,
                             npdf_jpx_packet_length_marker* _Owned _Nullable p,
                             size_t n) {
  b->n = n;
  b->p = _Take(p);
}
__unsafe static void jpx_set_out_bytes(jpx_out_bytes* b, uint8_t* _Owned _Nullable p, size_t n) {
  uint8_t* __bidi_indexable v = p ? NPDF_VIEW(uint8_t*, p, n) : NULL;
  b->n = n;
  b->p = v;
}
__unsafe static void jpx_set_span(jpx_i32_span* s, int32_t* _Nullable p, size_t n) {
  int32_t* __bidi_indexable v = p ? NPDF_VIEW(int32_t*, p, n) : NULL;
  s->n = n;
  s->p = v;
}
__unsafe static void jpx_set_codeblock_data_view(npdf_jpx_codeblock* cb) {
  const uint8_t* __bidi_indexable v =
      NPDF_VIEW(const uint8_t *, cb->owned_data,
                cb->owned_data_size ? cb->owned_data_size : 1);
  cb->data_size = cb->owned_data_size;
  cb->data = v;
}
static void jpx_set_codeblock_coeffs(const npdf_codec_allocator* a, npdf_jpx_codeblock* cb,
                                     int32_t* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(cb->coeffs));
  _Set(cb->coeffs, cb->coeff_count, _Take(p), n);
}
__unsafe static void jpx_set_subband_codeblocks(npdf_jpx_subband* sb,
                                       npdf_jpx_codeblock* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  _Set(sb->codeblocks, sb->codeblock_count, _Take(p), n);
}
__unsafe static void jpx_set_subband_trees(npdf_jpx_subband* sb,
                                           npdf_jpx_tag_tree* _Owned _Nullable incl,
                                           npdf_jpx_tag_tree* _Owned _Nullable zbp, size_t n) {
  npdf_jpx_tag_tree* __bidi_indexable iv = n ? NPDF_VIEW(npdf_jpx_tag_tree*, incl, n) : NULL;
  npdf_jpx_tag_tree* __bidi_indexable zv = n ? NPDF_VIEW(npdf_jpx_tag_tree*, zbp, n) : NULL;
  sb->prec_tree_count = n;
  sb->incl_trees = iv;
  sb->zbp_trees = zv;
}

#define NPDF_JPX_SET_DATA_FN(name, T)                                     \
static void name(const npdf_codec_allocator* a, T* obj,                   \
                 uint8_t* _Owned _Nullable __counted_by_or_null(n) p, size_t n) { \
  npdf_codec_free(a, _Take(obj->data));                                                 \
  _Set(obj->data, obj->size, _Take(p), n);                                \
}
NPDF_JPX_SET_DATA_FN(jpx_set_comment_data, npdf_jpx_comment)
NPDF_JPX_SET_DATA_FN(jpx_set_indexed_data, npdf_jpx_indexed_data)
NPDF_JPX_SET_DATA_FN(jpx_set_tlm_data, npdf_jpx_tlm_marker)
static void jpx_set_lengths(const npdf_codec_allocator* a, npdf_jpx_packet_length_marker* m,
                            uint32_t* _Owned _Nullable __counted_by_or_null(n) p, size_t n) {
  npdf_codec_free(a, _Take(m->lengths));
  _Set(m->lengths, m->length_count, _Take(p), n);
}

static const uint16_t k_jpx_qe_table[] = {
    0x5601, 0x3401, 0x1801, 0x0ac1, 0x0521, 0x0221, 0x5601, 0x5401,
    0x4801, 0x3801, 0x3001, 0x2401, 0x1c01, 0x1601, 0x5601, 0x5401,
    0x5101, 0x4801, 0x3801, 0x3401, 0x3001, 0x2801, 0x2401, 0x2201,
    0x1c01, 0x1801, 0x1601, 0x1401, 0x1201, 0x1101, 0x0ac1, 0x09c1,
    0x08a1, 0x0521, 0x0441, 0x02a1, 0x0221, 0x0141, 0x0111, 0x0085,
    0x0049, 0x0025, 0x0015, 0x0009, 0x0005, 0x0001, 0x5601};

static const uint8_t k_jpx_nmps_table[] = {
    1, 2, 3, 4, 5, 38, 7, 8, 9, 10, 11, 12, 13, 29, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
    33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 45, 46};

static const uint8_t k_jpx_nlps_table[] = {
    1, 6, 9, 12, 29, 33, 6, 14, 14, 14, 17, 18, 20, 21, 14, 14,
    15, 16, 17, 18, 19, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
    30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 46};

static const uint8_t k_jpx_switch_table[] = {
    1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static const float k_jpx_lift_97_alpha = -1.586134342f;
static const float k_jpx_lift_97_beta = -0.052980118f;
static const float k_jpx_lift_97_gamma = 0.882911075f;
static const float k_jpx_lift_97_delta = 0.443506852f;
static const float k_jpx_lift_97_k = 1.230174105f;

static uint16_t npdf_jpx_read_be16_at(const uint8_t* __counted_by(2) data) {
  return (uint16_t)(((uint16_t)data[0] << 8) | (uint16_t)data[1]);
}

static uint32_t npdf_jpx_read_be32_at(const uint8_t* __counted_by(4) data) {
  return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
         ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static int npdf_jpx_ceildiv_i32(int a, int b) {
  if (b <= 0) {
    return 0;
  }
  return (int)(((int64_t)a + b - 1) / b);
}

typedef struct npdf_jpx_packet_header_reader {
  const uint8_t* _Unchecked __counted_by_or_null(size) data;
  size_t size;
  size_t pos;
  size_t start;
  int bit_pos;
  uint8_t current_byte;
  int max_bits;
  int overflow;
} npdf_jpx_packet_header_reader;

__unsafe static const uint8_t* __bidi_indexable jpx_hdr_reader_data(
    const npdf_jpx_packet_header_reader* r) {
  return NPDF_VIEW(const uint8_t*, r->data, r->size ? r->size : 1);
}

static int jpx_floor_log2(int value) {
  int bits = 0;
  while (value > 1) {
    value >>= 1;
    bits++;
  }
  return bits;
}

__unsafe static void jpx_packet_header_set_data(
    npdf_jpx_packet_header_reader* reader, const uint8_t* data, size_t size) {
  const uint8_t* __bidi_indexable v = NPDF_VIEW(const uint8_t*, data, size ? size : 1);
  reader->size = size;
  reader->data = v;
}

static void jpx_packet_header_reader_init(
    npdf_jpx_packet_header_reader* reader,
    const uint8_t* data,
    size_t size,
    size_t offset) {
  jpx_packet_header_set_data(reader, data, size);
  reader->pos = offset;
  reader->start = offset;
  reader->bit_pos = 8;
  reader->current_byte = 0;
  reader->max_bits = 8;
  reader->overflow = 0;
}

/* Packet headers are bit-stuffed (T.800 B.10.1): after a 0xFF byte the next
 * byte carries only 7 bits (its MSB is a stuffed 0). The decision depends on
 * the previous *header* byte, which the reader tracks in current_byte. */

static int jpx_packet_header_read_bit(npdf_jpx_packet_header_reader* reader) {
  int bit;
  if (reader->bit_pos >= reader->max_bits) {
    if (reader->pos >= reader->size) {
      reader->overflow = 1;
      return 0;
    }
    int after_ff = reader->bit_pos == reader->max_bits && reader->current_byte == 0xffu &&
                   reader->pos > reader->start;
    reader->current_byte = jpx_hdr_reader_data(reader)[reader->pos++];
    reader->bit_pos = 0;
    reader->max_bits = after_ff ? 7 : 8;
  }
  bit = (reader->current_byte >> (reader->max_bits - 1 - reader->bit_pos)) & 1;
  reader->bit_pos++;
  return bit;
}

static int jpx_packet_header_read_bits(npdf_jpx_packet_header_reader* reader, int bits) {
  int value = 0;
  int i;
  /* Code-block lengths are Lblock + floor(log2 passes) bits, and Lblock grows
   * with each packet's comma code: a field wider than 31 bits cannot be a
   * valid length, so treat it as a malformed header. */
  if (bits < 0 || bits > 31) {
    reader->overflow = 1;
    return 0;
  }
  for (i = 0; i < bits; ++i) {
    value = (value << 1) | jpx_packet_header_read_bit(reader);
  }
  return value;
}

static void jpx_packet_header_align(npdf_jpx_packet_header_reader* reader) {
  if (reader->bit_pos > 0 && reader->bit_pos < reader->max_bits) {
    reader->bit_pos = reader->max_bits;
  }
  /* A header that ends on 0xFF is followed by one stuffed byte (OpenJPEG
   * opj_bio_inalign); skip it so the body starts at the right place. */
  if (reader->pos > reader->start && reader->current_byte == 0xffu &&
      reader->pos < reader->size) {
    reader->pos++;
  }
}

__unsafe static void jpx_bit_reader_set_data(
    npdf_jpx_bit_reader* reader, const uint8_t* data, size_t size) {
  const uint8_t* __bidi_indexable v = NPDF_VIEW(const uint8_t*, data, size ? size : 1);
  reader->size = size;
  reader->data = v;
}

void npdf_jpx_bit_reader_init(
    npdf_jpx_bit_reader* reader,
    const uint8_t* data,
    size_t size) {
  if (!reader) {
    return;
  }
  jpx_bit_reader_set_data(reader, data, size);
  reader->pos = 0;
  reader->bit_pos = 0;
}

uint32_t npdf_jpx_bit_reader_read_bits(npdf_jpx_bit_reader* reader, int bits) {
  uint32_t value = 0;
  int i;
  if (!reader || bits <= 0 || bits > 32) {
    return 0;
  }
  for (i = 0; i < bits; ++i) {
    value = (value << 1) | (uint32_t)npdf_jpx_bit_reader_read_bit(reader);
  }
  return value;
}

int npdf_jpx_bit_reader_read_bit(npdf_jpx_bit_reader* reader) {
  int bit;
  if (!reader || !reader->data || reader->pos >= reader->size) {
    return 0;
  }
  const uint8_t* __bidi_indexable d = jpx_reader_data(reader);
  bit = (d[reader->pos] >> (7 - reader->bit_pos)) & 1;
  reader->bit_pos++;
  if (reader->bit_pos >= 8) {
    reader->bit_pos = 0;
    reader->pos++;
    if (reader->pos > 0 && d[reader->pos - 1] == 0xff &&
        reader->pos < reader->size && (d[reader->pos] & 0x80) == 0) {
      reader->bit_pos = 1;
    }
  }
  return bit;
}

void npdf_jpx_bit_reader_align_byte(npdf_jpx_bit_reader* reader) {
  if (!reader) {
    return;
  }
  if (reader->bit_pos > 0) {
    reader->bit_pos = 0;
    reader->pos++;
  }
}

int npdf_jpx_bit_reader_eof(const npdf_jpx_bit_reader* reader) {
  return !reader || reader->pos >= reader->size;
}

size_t npdf_jpx_bit_reader_position(const npdf_jpx_bit_reader* reader) {
  return reader ? reader->pos : 0;
}

void npdf_jpx_bit_reader_seek(npdf_jpx_bit_reader* reader, size_t pos) {
  if (!reader) {
    return;
  }
  reader->pos = pos > reader->size ? reader->size : pos;
  reader->bit_pos = 0;
}

void npdf_jpx_header_init(npdf_jpx_header* header) {
  if (!header) {
    return;
  }
  jpx_memset(header, 0, sizeof(*header));
  header->cod.progression_order = NPDF_JPX_PROGRESSION_LRCP;
  header->cod.num_layers = 1;
  header->cod.num_decomp_levels = 5;
  header->cod.codeblock_width = 4;
  header->cod.codeblock_height = 4;
  header->cod.wavelet = NPDF_JPX_WAVELET_REVERSIBLE_5_3;
}

static void jpx_cod_params_destroy(npdf_codec_ctx* context, npdf_jpx_cod_params* cod) {
  if (!context || !cod) {
    return;
  }
  jpx_free(&context->allocator, _Take(cod->precinct_sizes));
  jpx_memset(cod, 0, sizeof(*cod));
}

static void jpx_qcd_params_destroy(npdf_codec_ctx* context, npdf_jpx_qcd_params* qcd) {
  if (!context || !qcd) {
    return;
  }
  jpx_free(&context->allocator, _Take(qcd->step_sizes));
  jpx_memset(qcd, 0, sizeof(*qcd));
}

__unsafe static void jpx_indexed_data_array_destroy(
    npdf_codec_ctx* context,
    npdf_jpx_indexed_data* _Nullable _Unchecked values,
    size_t count) {
  size_t i;
  npdf_jpx_indexed_data* __bidi_indexable vs = NPDF_VIEW(npdf_jpx_indexed_data*, values, count);
  if (!context || !values) {
    return;
  }
  for (i = 0; i < count; ++i) {
    jpx_free(&context->allocator, _Take(vs[i].data));
  }
}

__unsafe static void jpx_packet_length_array_destroy(
    npdf_codec_ctx* context,
    npdf_jpx_packet_length_marker* _Nullable _Unchecked values,
    size_t count) {
  size_t i;
  npdf_jpx_packet_length_marker* __bidi_indexable vs =
      NPDF_VIEW(npdf_jpx_packet_length_marker*, values, count);
  if (!context || !values) {
    return;
  }
  for (i = 0; i < count; ++i) {
    jpx_free(&context->allocator, _Take(vs[i].lengths));
  }
}

__unsafe static void jpx_tlm_array_destroy(
    npdf_codec_ctx* context,
    npdf_jpx_tlm_marker* _Nullable _Unchecked values,
    size_t count) {
  size_t i;
  npdf_jpx_tlm_marker* __bidi_indexable vs = NPDF_VIEW(npdf_jpx_tlm_marker*, values, count);
  if (!context || !values) {
    return;
  }
  for (i = 0; i < count; ++i) {
    jpx_free(&context->allocator, _Take(vs[i].data));
  }
}

__unsafe void npdf_jpx_header_destroy(npdf_codec_ctx* context, npdf_jpx_header* _Empties header) {
  size_t i;
  if (!header) {
    return;
  }
  jpx_free(&context->allocator, _Take(header->siz.components));
  jpx_cod_params_destroy(context, &header->cod);
  jpx_qcd_params_destroy(context, &header->qcd);
  if (header->component_cod) {
    for (i = 0; i < header->siz.num_components; ++i) {
      jpx_cod_params_destroy(context, &jpx_view_cod(header->component_cod, header->siz.num_components)[i]);
    }
  }
  if (header->component_qcd) {
    for (i = 0; i < header->siz.num_components; ++i) {
      jpx_qcd_params_destroy(context, &jpx_view_qcd(header->component_qcd, header->siz.num_components)[i]);
    }
  }
  jpx_free(&context->allocator, _Take(header->component_cod));
  jpx_free(&context->allocator, _Take(header->has_component_cod));
  jpx_free(&context->allocator, _Take(header->component_qcd));
  jpx_free(&context->allocator, _Take(header->has_component_qcd));
  jpx_free(&context->allocator, _Take(header->component_rgn));
  jpx_free(&context->allocator, _Take(header->has_component_rgn));
  jpx_free(&context->allocator, _Take(header->poc_entries));
  jpx_free(&context->allocator, _Take(header->crg_offsets));
  if (header->comments) {
    for (i = 0; i < header->comment_count; ++i) {
      jpx_free(&context->allocator,
               _Take(jpx_view_comment(header->comments, header->comment_count)[i].data));
    }
  }
  jpx_free(&context->allocator, _Take(header->comments));
  jpx_tlm_array_destroy(context, header->tlm_markers, header->tlm_marker_count);
  jpx_free(&context->allocator, _Take(header->tlm_markers));
  jpx_packet_length_array_destroy(context, header->plm_markers, header->plm_marker_count);
  jpx_free(&context->allocator, _Take(header->plm_markers));
  jpx_packet_length_array_destroy(context, header->plt_markers, header->plt_marker_count);
  jpx_free(&context->allocator, _Take(header->plt_markers));
  jpx_indexed_data_array_destroy(context, header->ppm_markers, header->ppm_marker_count);
  jpx_free(&context->allocator, _Take(header->ppm_markers));
  jpx_indexed_data_array_destroy(context, header->ppt_markers, header->ppt_marker_count);
  jpx_free(&context->allocator, _Take(header->ppt_markers));
  npdf_jpx_header_init(header);
}

int npdf_jpx_extract_codestream(
    const uint8_t* __counted_by(size) data,
    size_t size,
    jpx_const_bytes* out) {
  size_t pos = 0;
  if (!data || !out || size < 2) {
    return 0;
  }
  out->p = data;
  out->n = size;

  if (size >= 4 && data[0] == 0x00 && data[1] == 0x00 && data[2] == 0x00) {
    while (pos + 8 <= size) {
      uint32_t box_len = npdf_jpx_read_be32_at(data + pos);
      uint32_t box_type = npdf_jpx_read_be32_at(data + pos + 4);
      size_t header_size = 8;
      uint64_t actual_len = box_len;

      if (box_len == 1) {
        if (pos + 16 > size) {
          return 0;
        }
        actual_len = ((uint64_t)npdf_jpx_read_be32_at(data + pos + 8) << 32) |
                     (uint64_t)npdf_jpx_read_be32_at(data + pos + 12);
        header_size = 16;
      } else if (box_len == 0) {
        actual_len = (uint64_t)(size - pos);
      }

      if (actual_len < header_size || actual_len > (uint64_t)(size - pos)) {
        return 0;
      }
      if (box_type == 0x6a703263u) {
        out->p = data + pos + header_size;
        out->n = (size_t)(actual_len - header_size);
        return 1;
      }
      pos += (size_t)actual_len;
    }
  }

  return data[0] == 0xff && data[1] == 0x4f;
}

static int npdf_jpx_marker_has_segment_length(uint16_t marker) {
  return marker != NPDF_JPX_SOC && marker != NPDF_JPX_SOT &&
         marker != NPDF_JPX_SOD && marker != NPDF_JPX_EOC &&
         marker != NPDF_JPX_SOP && marker != NPDF_JPX_EPH;
}

static uint32_t npdf_jpx_ceil_div_u32(uint32_t value, uint32_t divisor) {
  if (divisor == 0u) {
    return 0u;
  }
  return value / divisor + (uint32_t)((value % divisor) != 0u);
}

uint32_t npdf_jpx_image_width(const npdf_jpx_header* header) {
  if (!header || header->siz.width <= header->siz.x_offset) {
    return 0u;
  }
  return header->siz.width - header->siz.x_offset;
}

uint32_t npdf_jpx_image_height(const npdf_jpx_header* header) {
  if (!header || header->siz.height <= header->siz.y_offset) {
    return 0u;
  }
  return header->siz.height - header->siz.y_offset;
}

uint32_t npdf_jpx_component_width(
    const npdf_jpx_header* header,
    size_t component_index) {
  uint32_t x_sep = 1u;
  uint32_t component_end;
  uint32_t component_start;
  if (!header || component_index >= header->siz.num_components ||
      !header->siz.components || header->siz.width <= header->siz.x_offset) {
    return 0u;
  }
  x_sep = header->siz.components[component_index].x_separation;
  if (x_sep == 0u) {
    x_sep = 1u;
  }
  component_start = npdf_jpx_ceil_div_u32(header->siz.x_offset, x_sep);
  component_end = npdf_jpx_ceil_div_u32(header->siz.width, x_sep);
  return component_end > component_start ? component_end - component_start : 0u;
}

uint32_t npdf_jpx_component_height(
    const npdf_jpx_header* header,
    size_t component_index) {
  uint32_t y_sep = 1u;
  uint32_t component_end;
  uint32_t component_start;
  if (!header || component_index >= header->siz.num_components ||
      !header->siz.components || header->siz.height <= header->siz.y_offset) {
    return 0u;
  }
  y_sep = header->siz.components[component_index].y_separation;
  if (y_sep == 0u) {
    y_sep = 1u;
  }
  component_start = npdf_jpx_ceil_div_u32(header->siz.y_offset, y_sep);
  component_end = npdf_jpx_ceil_div_u32(header->siz.height, y_sep);
  return component_end > component_start ? component_end - component_start : 0u;
}

__unsafe static int npdf_jpx_parse_siz(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  uint16_t component_count;
  size_t i;
  if (length < 38) {
    return 0;
  }
  header->siz.rsiz = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
  header->siz.width = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.height = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.x_offset = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.y_offset = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.tile_width = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.tile_height = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.tile_x_offset = npdf_jpx_bit_reader_read_bits(reader, 32);
  header->siz.tile_y_offset = npdf_jpx_bit_reader_read_bits(reader, 32);
  component_count = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
  if (component_count == 0 || length != (uint16_t)(38u + 3u * component_count)) {
    return 0;
  }
  size_t alloc_count = 0;
  jpx_free(&context->allocator, _Take(header->siz.components));
  jpx_set_components(&context->allocator, header, NULL, 0);
  npdf_jpx_component* components =
      jpx_alloc_component(&context->allocator, component_count, &alloc_count);
  header->component_cod = jpx_alloc_cod(&context->allocator, component_count, &alloc_count);
  header->has_component_cod = jpx_alloc_u8(&context->allocator, component_count, &alloc_count);
  header->component_qcd = jpx_alloc_qcd(&context->allocator, component_count, &alloc_count);
  header->has_component_qcd = jpx_alloc_u8(&context->allocator, component_count, &alloc_count);
  header->component_rgn = jpx_alloc_rgn(&context->allocator, component_count, &alloc_count);
  header->has_component_rgn = jpx_alloc_u8(&context->allocator, component_count, &alloc_count);
  if (!components || !header->component_cod || !header->has_component_cod ||
      !header->component_qcd || !header->has_component_qcd ||
      !header->component_rgn || !header->has_component_rgn) {
    jpx_free(&context->allocator, components);
    return 0;
  }
  jpx_set_components(&context->allocator, header, components, alloc_count);
  jpx_memset(header->siz.components, 0, sizeof(npdf_jpx_component) * component_count);
  jpx_memset(header->component_cod, 0, sizeof(npdf_jpx_cod_params) * component_count);
  jpx_memset(header->has_component_cod, 0, component_count);
  jpx_memset(header->component_qcd, 0, sizeof(npdf_jpx_qcd_params) * component_count);
  jpx_memset(header->has_component_qcd, 0, component_count);
  jpx_memset(header->component_rgn, 0, sizeof(npdf_jpx_rgn_params) * component_count);
  jpx_memset(header->has_component_rgn, 0, component_count);
  for (i = 0; i < component_count; ++i) {
    uint8_t ssiz = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    header->siz.components[i].is_signed = (uint8_t)((ssiz & 0x80u) != 0u);
    header->siz.components[i].bit_depth = (uint8_t)((ssiz & 0x7fu) + 1u);
    header->siz.components[i].x_separation =
        (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    header->siz.components[i].y_separation =
        (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    /* T.800 allows 1..38 bits, but coefficients are int32 in 24.8 fixed
     * point, so deeper samples would overflow; 0 subsampling is invalid. */
    if (header->siz.components[i].bit_depth > 16u ||
        header->siz.components[i].x_separation == 0u ||
        header->siz.components[i].y_separation == 0u) {
      return 0;
    }
  }
  return header->siz.width > header->siz.x_offset &&
         header->siz.height > header->siz.y_offset;
}

static int npdf_jpx_parse_cod(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  uint8_t scod;
  size_t precinct_count;
  size_t i;
  if (length < 12) {
    return 0;
  }
  scod = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.use_sop = (uint8_t)((scod & 0x02u) != 0u);
  header->cod.use_eph = (uint8_t)((scod & 0x04u) != 0u);
  header->cod.progression_order =
      (npdf_jpx_progression_order)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.num_layers = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
  header->cod.mct = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.num_decomp_levels = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.codeblock_width = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.codeblock_height = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.codeblock_style = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  header->cod.wavelet =
      npdf_jpx_bit_reader_read_bits(reader, 8) == 1u
          ? NPDF_JPX_WAVELET_REVERSIBLE_5_3
          : NPDF_JPX_WAVELET_IRREVERSIBLE_9_7;

  jpx_set_cod_precincts(&context->allocator, &header->cod, NULL, 0);

  if ((scod & 0x01u) != 0u) {
    precinct_count = (size_t)header->cod.num_decomp_levels + 1u;
    if (length != (uint16_t)(12u + precinct_count)) {
      return 0;
    }
    size_t count = 0;
    uint8_t* sizes = jpx_alloc_u8(&context->allocator, precinct_count, &count);
    if (!sizes) {
      return 0;
    }
    jpx_set_cod_precincts(&context->allocator, &header->cod, sizes, count);
    if (!header->cod.precinct_sizes) return 0;
    for (i = 0; i < precinct_count; ++i) {
      header->cod.precinct_sizes[i] = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    }
  } else if (length != 12) {
    return 0;
  }

  return header->cod.num_layers > 0;
}

static int npdf_jpx_parse_coc(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  uint32_t component_index;
  uint8_t scoc;
  size_t component_index_size;
  size_t precinct_count;
  size_t i;
  npdf_jpx_cod_params* cod;
  if (!context || !reader || !header || header->siz.num_components == 0) {
    return 0;
  }
  component_index_size = header->siz.num_components < 257u ? 1u : 2u;
  if (length < 2u + component_index_size + 6u) {
    return 0;
  }
  component_index = component_index_size == 1u
                        ? npdf_jpx_bit_reader_read_bits(reader, 8)
                        : npdf_jpx_bit_reader_read_bits(reader, 16);
  if (component_index >= header->siz.num_components || !header->component_cod ||
      !header->has_component_cod) {
    return 0;
  }
  cod = &jpx_view_cod(header->component_cod, header->siz.num_components)[component_index];
  jpx_cod_params_destroy(context, cod);
  cod->use_sop = header->cod.use_sop;
  cod->use_eph = header->cod.use_eph;
  cod->progression_order = header->cod.progression_order;
  cod->num_layers = header->cod.num_layers;
  cod->mct = header->cod.mct;
  cod->num_decomp_levels = header->cod.num_decomp_levels;
  cod->codeblock_width = header->cod.codeblock_width;
  cod->codeblock_height = header->cod.codeblock_height;
  cod->codeblock_style = header->cod.codeblock_style;
  cod->wavelet = header->cod.wavelet;
  jpx_set_cod_precincts(&context->allocator, cod, NULL, 0);

  scoc = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  cod->num_decomp_levels = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  cod->codeblock_width = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  cod->codeblock_height = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  cod->codeblock_style = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  cod->wavelet =
      npdf_jpx_bit_reader_read_bits(reader, 8) == 1u
          ? NPDF_JPX_WAVELET_REVERSIBLE_5_3
          : NPDF_JPX_WAVELET_IRREVERSIBLE_9_7;
  if ((scoc & 0x01u) != 0u) {
    precinct_count = (size_t)cod->num_decomp_levels + 1u;
    if (length != (uint16_t)(2u + component_index_size + 6u + precinct_count)) {
      jpx_cod_params_destroy(context, cod);
      return 0;
    }
    size_t count = 0;
    uint8_t* sizes = jpx_alloc_u8(&context->allocator, precinct_count, &count);
    if (!sizes) {
      jpx_cod_params_destroy(context, cod);
      return 0;
    }
    jpx_set_cod_precincts(&context->allocator, cod, sizes, count);
    if (!cod->precinct_sizes) {
      jpx_cod_params_destroy(context, cod);
      return 0;
    }
    for (i = 0; i < precinct_count; ++i) {
      cod->precinct_sizes[i] = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    }
  } else if (length != (uint16_t)(2u + component_index_size + 6u)) {
    jpx_cod_params_destroy(context, cod);
    return 0;
  }
  jpx_view_u8(header->has_component_cod, header->siz.num_components)[component_index] = 1u;
  return 1;
}

static int jpx_parse_qcd_payload(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t payload_length,
    npdf_jpx_qcd_params* qcd) {
  uint8_t sqcd;
  int remaining;
  size_t step_count;
  size_t i;
  if (!context || !reader || !qcd || payload_length < 1) {
    return 0;
  }
  sqcd = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  qcd->quant_style = (uint8_t)(sqcd & 0x1fu);
  qcd->num_guard_bits = (uint8_t)((sqcd >> 5) & 0x07u);
  remaining = (int)payload_length - 1;

  jpx_set_qcd_steps(&context->allocator, qcd, NULL, 0);

  if (qcd->quant_style == 0) {
    size_t count = 0;
    step_count = (size_t)remaining;
    npdf_jpx_qcd_step_size* _Nullable steps =
        jpx_alloc_qcd_step(&context->allocator, step_count, &count);
    if (step_count > 0 && !steps) {
      jpx_free(&context->allocator, _Take(steps));
      return 0;
    }
    jpx_set_qcd_steps(&context->allocator, qcd, _Take(steps), count);
    if (step_count > 0) {
      if (!qcd->step_sizes) return 0;
      for (i = 0; i < step_count; ++i) {
        uint8_t value = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
        qcd->step_sizes[i].exponent = (uint8_t)(value >> 3);
        qcd->step_sizes[i].mantissa = 0;
      }
    }
  } else {
    if ((remaining & 1) != 0) {
      return 0;
    }
    step_count = qcd->quant_style == 1 ? 1u : (size_t)remaining / 2u;
    if (remaining == 0) {
      return 0;
    }
    size_t count = 0;
    npdf_jpx_qcd_step_size* _Nullable steps =
        jpx_alloc_qcd_step(&context->allocator, step_count, &count);
    if (!steps) {
      jpx_free(&context->allocator, _Take(steps));
      return 0;
    }
    jpx_set_qcd_steps(&context->allocator, qcd, _Take(steps), count);
    {
      if (!qcd->step_sizes) return 0;
      for (i = 0; i < step_count; ++i) {
        uint16_t value = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
        qcd->step_sizes[i].exponent = (uint8_t)((value >> 11) & 0x1fu);
        qcd->step_sizes[i].mantissa = (uint16_t)(value & 0x07ffu);
      }
    }
    if (qcd->quant_style == 1 && remaining > 2) {
      npdf_jpx_bit_reader_seek(reader, npdf_jpx_bit_reader_position(reader) + (size_t)remaining - 2u);
    }
  }
  return 1;
}

static int npdf_jpx_parse_qcd(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  if (length < 3) {
    return 0;
  }
  return jpx_parse_qcd_payload(context, reader, (uint16_t)(length - 2u), &header->qcd);
}

static int npdf_jpx_parse_qcc(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  uint32_t component_index;
  size_t component_index_size;
  if (!context || !reader || !header || header->siz.num_components == 0) {
    return 0;
  }
  component_index_size = header->siz.num_components < 257u ? 1u : 2u;
  if (length < 2u + component_index_size + 1u) {
    return 0;
  }
  component_index = component_index_size == 1u
                        ? npdf_jpx_bit_reader_read_bits(reader, 8)
                        : npdf_jpx_bit_reader_read_bits(reader, 16);
  if (component_index >= header->siz.num_components || !header->component_qcd ||
      !header->has_component_qcd) {
    return 0;
  }
  if (!jpx_parse_qcd_payload(
          context,
          reader,
          (uint16_t)(length - 2u - component_index_size),
          &jpx_view_qcd(header->component_qcd, header->siz.num_components)[component_index])) {
    return 0;
  }
  jpx_view_u8(header->has_component_qcd, header->siz.num_components)[component_index] = 1u;
  return 1;
}

static int npdf_jpx_parse_rgn(
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  uint32_t component_index;
  size_t component_index_size;
  if (!reader || !header || header->siz.num_components == 0) {
    return 0;
  }
  component_index_size = header->siz.num_components < 257u ? 1u : 2u;
  if (length != (uint16_t)(2u + component_index_size + 2u)) {
    return 0;
  }
  component_index = component_index_size == 1u
                        ? npdf_jpx_bit_reader_read_bits(reader, 8)
                        : npdf_jpx_bit_reader_read_bits(reader, 16);
  if (component_index >= header->siz.num_components || !header->component_rgn ||
      !header->has_component_rgn) {
    return 0;
  }
  jpx_view_rgn(header->component_rgn, header->siz.num_components)[component_index].style =
      (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  jpx_view_rgn(header->component_rgn, header->siz.num_components)[component_index].shift =
      (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  jpx_view_u8(header->has_component_rgn, header->siz.num_components)[component_index] = 1u;
  return 1;
}

__unsafe static int npdf_jpx_parse_poc(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  size_t component_index_size;
  size_t record_size;
  size_t payload_size;
  size_t entry_count;
  size_t i;
  npdf_jpx_poc_entry* entries;
  if (!context || !reader || !header || header->siz.num_components == 0 || length < 2u) {
    return 0;
  }
  component_index_size = header->siz.num_components < 257u ? 1u : 2u;
  record_size = 1u + component_index_size + 2u + 1u + component_index_size + 1u;
  payload_size = (size_t)length - 2u;
  if (record_size == 0u || payload_size == 0u || (payload_size % record_size) != 0u) {
    return 0;
  }
  size_t entry_cap = 0;
  entry_count = payload_size / record_size;
  entries = jpx_realloc_poc(&context->allocator, header->poc_entries,
                            header->poc_entry_count + entry_count, &entry_cap);
  if (!entries) {
    return 0;
  }
  header->poc_entries = jpx_view_poc(entries, entry_cap);
  jpx_memset(
      jpx_view_poc(header->poc_entries, header->poc_entry_count + entry_count) +
          header->poc_entry_count,
      0,
      sizeof(npdf_jpx_poc_entry) * entry_count);
  for (i = 0; i < entry_count; ++i) {
    npdf_jpx_poc_entry* entry =
        &jpx_view_poc(header->poc_entries, header->poc_entry_count + entry_count)[
            header->poc_entry_count + i];
    entry->resolution_start = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    entry->component_start =
        component_index_size == 1u ? npdf_jpx_bit_reader_read_bits(reader, 8)
                                   : npdf_jpx_bit_reader_read_bits(reader, 16);
    entry->layer_end = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
    entry->resolution_end = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    entry->component_end =
        component_index_size == 1u ? npdf_jpx_bit_reader_read_bits(reader, 8)
                                   : npdf_jpx_bit_reader_read_bits(reader, 16);
    entry->progression_order =
        (npdf_jpx_progression_order)npdf_jpx_bit_reader_read_bits(reader, 8);
    if (entry->component_start >= header->siz.num_components ||
        entry->component_end > header->siz.num_components ||
        entry->component_start >= entry->component_end ||
        entry->layer_end == 0u ||
        entry->progression_order > NPDF_JPX_PROGRESSION_CPRL) {
      return 0;
    }
  }
  header->poc_entry_count += entry_count;
  return 1;
}

static int npdf_jpx_parse_crg(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  size_t expected_length;
  size_t i;
  if (!context || !reader || !header || header->siz.num_components == 0) {
    return 0;
  }
  expected_length = 2u + 4u * (size_t)header->siz.num_components;
  if ((size_t)length != expected_length) {
    return 0;
  }
  size_t count = 0;
  npdf_jpx_crg_offset* offsets =
      jpx_alloc_crg(&context->allocator, header->siz.num_components, &count);
  jpx_free(&context->allocator, _Take(header->crg_offsets));
  if (!offsets) {
    return 0;
  }
  header->crg_offsets = offsets;
  header->crg_offset_count = count;
  for (i = 0; i < header->crg_offset_count; ++i) {
    header->crg_offsets[i].x = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
    header->crg_offsets[i].y = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
  }
  return 1;
}

static int npdf_jpx_parse_com(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  npdf_jpx_comment* _Owned _Nullable comments;
  npdf_jpx_comment* comment;
  size_t payload_size;
  size_t i;
  if (!context || !reader || !header || length < 4u) {
    return 0;
  }
  size_t cap = 0;
  comments = jpx_realloc_comment(&context->allocator, _Take(header->comments),
                                 header->comment_count + 1u, &cap);
  if (!comments) {
    return 0;
  }
  header->comments = comments;
  comment = &jpx_view_comment(header->comments, cap)[header->comment_count];
  jpx_zero_comment(comment, 0, sizeof(*comment));
  comment->registration = (uint16_t)npdf_jpx_bit_reader_read_bits(reader, 16);
  payload_size = (size_t)length - 4u;
  if (payload_size > 0u) {
    size_t data_n = 0;
    uint8_t* _Owned _Nullable data = jpx_alloc_u8(&context->allocator, payload_size, &data_n);
    if (!data) {
      return 0;
    }
    jpx_set_comment_data(&context->allocator, comment, _Take(data), data_n);
    uint8_t* __bidi_indexable d = comment->data;
    if (!d) return 0;
    for (i = 0; i < payload_size; ++i) {
      d[i] = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    }
  }
  header->comment_count++;
  return 1;
}

static int npdf_jpx_parse_indexed_data(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    jpx_out_indexed* out) {
  npdf_jpx_indexed_data* value;
  size_t payload_size;
  size_t i;
  if (!context || !reader || !out || length < 3u) {
    return 0;
  }
  size_t cap = 0;
  npdf_jpx_indexed_data* values =
      jpx_realloc_indexed(&context->allocator, _Take(out->p), out->n + 1u, &cap);
  if (!values) {
    return 0;
  }
  out->p = values;
  out->n = cap;
  value = &jpx_view_indexed(out->p, cap)[cap - 1];
  jpx_zero_indexed(value, 0, sizeof(*value));
  value->index = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  payload_size = (size_t)length - 3u;
  if (payload_size > 0u) {
    size_t data_n = 0;
    uint8_t* _Owned _Nullable data = jpx_alloc_u8(&context->allocator, payload_size, &data_n);
    if (!data) {
      return 0;
    }
    jpx_set_indexed_data(&context->allocator, value, _Take(data), data_n);
    uint8_t* __bidi_indexable d = value->data;
    if (!d) return 0;
    for (i = 0; i < payload_size; ++i) {
      d[i] = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    }
  }
  return 1;
}

#define JPX_PARSE_PLM(ctx, rdr, len, FIELD, COUNT)                         \
  do {                                                                     \
    jpx_out_plm o_;                                                        \
    jpx_out_plm_init(&o_, _Take(FIELD), (COUNT));                           \
    if (!npdf_jpx_parse_packet_lengths((ctx), (rdr), (len), &o_)) {        \
      jpx_free_plm(&(ctx)->allocator, _Take(o_.p));                        \
      return 0;                                                            \
    }                                                                      \
    (FIELD) = _Take(o_.p);                                                 \
    (COUNT) = o_.n;                                                        \
  } while (0)
#define JPX_PARSE_INDEXED(ctx, rdr, len, FIELD, COUNT)                     \
  do {                                                                     \
    jpx_out_indexed o_;                                                    \
    jpx_out_indexed_init(&o_, _Take(FIELD), (COUNT));                       \
    if (!npdf_jpx_parse_indexed_data((ctx), (rdr), (len), &o_)) {           \
      jpx_free_indexed(&(ctx)->allocator, _Take(o_.p));                    \
      return 0;                                                            \
    }                                                                      \
    (FIELD) = _Take(o_.p);                                                 \
    (COUNT) = o_.n;                                                        \
  } while (0)

static int npdf_jpx_parse_packet_lengths(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    jpx_out_plm* out) {
  npdf_jpx_packet_length_marker* marker;
  size_t payload_size;
  size_t consumed = 0;
  if (!context || !reader || !out || length < 3u) {
    return 0;
  }
  size_t cap = 0;
  npdf_jpx_packet_length_marker* values =
      jpx_realloc_plm(&context->allocator, _Take(out->p), out->n + 1u, &cap);
  if (!values) {
    return 0;
  }
  out->p = values;
  out->n = cap;
  marker = &jpx_view_plm(out->p, cap)[cap - 1];
  jpx_zero_plm(marker, 0, sizeof(*marker));
  marker->index = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  payload_size = (size_t)length - 3u;
  while (consumed < payload_size) {
    uint32_t value = 0;
    uint8_t byte_value = 0;
    int complete = 0;
    do {
      if (consumed >= payload_size) {
        goto fail;
      }
      byte_value = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
      consumed++;
      if (value > (UINT32_MAX >> 7)) {
        goto fail;
      }
      value = (value << 7) | (uint32_t)(byte_value & 0x7fu);
      complete = (byte_value & 0x80u) == 0u;
    } while (!complete);
    {
      size_t len_cap = 0;
      uint32_t* lengths = jpx_realloc_u32(&context->allocator, _Take(marker->lengths),
                                          marker->length_count + 1u, &len_cap);
      if (!lengths) {
        goto fail;
      }
      jpx_set_lengths(&context->allocator, marker, lengths, len_cap);
      uint32_t* __bidi_indexable ls = marker->lengths;
      if (!ls) goto fail;
      ls[marker->length_count - 1] = value;
    }
  }
  return 1;

fail:
  jpx_free(&context->allocator, _Take(marker->lengths));
  jpx_zero_plm(marker, 0, sizeof(*marker));
  return 0;
}

static int npdf_jpx_parse_tlm(
    npdf_codec_ctx* context,
    npdf_jpx_bit_reader* reader,
    uint16_t length,
    npdf_jpx_header* header) {
  npdf_jpx_tlm_marker* _Owned _Nullable values;
  npdf_jpx_tlm_marker* marker;
  size_t payload_size;
  size_t i;
  if (!context || !reader || !header || length < 4u) {
    return 0;
  }
  size_t cap = 0;
  values = jpx_realloc_tlm(&context->allocator, _Take(header->tlm_markers),
                           header->tlm_marker_count + 1u, &cap);
  if (!values) {
    return 0;
  }
  header->tlm_markers = values;
  marker = &jpx_view_tlm(header->tlm_markers, cap)[header->tlm_marker_count];
  jpx_zero_tlm(marker, 0, sizeof(*marker));
  marker->index = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  marker->style = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
  payload_size = (size_t)length - 4u;
  if (payload_size > 0u) {
    size_t data_n = 0;
    uint8_t* _Owned _Nullable data = jpx_alloc_u8(&context->allocator, payload_size, &data_n);
    if (!data) {
      return 0;
    }
    jpx_set_tlm_data(&context->allocator, marker, _Take(data), data_n);
    uint8_t* __bidi_indexable d = marker->data;
    if (!d) return 0;
    for (i = 0; i < payload_size; ++i) {
      d[i] = (uint8_t)npdf_jpx_bit_reader_read_bits(reader, 8);
    }
  }
  header->tlm_marker_count++;
  return 1;
}

int npdf_jpx_parse_header(
    npdf_codec_ctx* context,
    const uint8_t* __counted_by(size) data,
    size_t size,
    npdf_jpx_header* header) {
  jpx_const_bytes cs_out = {NULL, 0};
  npdf_jpx_bit_reader reader;
  size_t pos;
  int saw_siz = 0;

  if (!context || !data || !header) {
    return 0;
  }
  npdf_jpx_header_destroy(context, header);

  if (!npdf_jpx_extract_codestream(data, size, &cs_out) ||
      !cs_out.p || cs_out.n < 2 ||
      jpx_cbytes_view(&cs_out)[0] != 0xff ||
      jpx_cbytes_view(&cs_out)[1] != 0x4f) {
    return 0;
  }
  size_t codestream_size = cs_out.n;
  const uint8_t* __bidi_indexable codestream = jpx_cbytes_view(&cs_out);
  const uint8_t* __bidi_indexable cs = npdf_bytes_view(codestream, codestream_size);

  if (npdf_jpx_read_be16_at(cs) != NPDF_JPX_SOC) {
    return 0;
  }

  pos = 2u;
  while (pos + 2u <= codestream_size) {
    size_t marker_pos = pos;
    uint16_t marker;
    uint16_t length;
    size_t payload_start;
    size_t next_marker_pos;

    marker = npdf_jpx_read_be16_at(cs + pos);
    pos += 2u;
    if (marker == NPDF_JPX_SOT) {
      header->first_tile_part_offset = marker_pos;
      return saw_siz;
    }
    if ((marker & 0xff00u) != 0xff00u || !npdf_jpx_marker_has_segment_length(marker)) {
      return 0;
    }
    if (pos + 2u > codestream_size) {
      return 0;
    }
    length = npdf_jpx_read_be16_at(cs + pos);
    pos += 2u;
    if (length < 2) {
      return 0;
    }
    payload_start = pos;
    next_marker_pos = payload_start + (size_t)length - 2u;
    if (next_marker_pos > codestream_size) {
      return 0;
    }
    npdf_jpx_bit_reader_init(&reader, cs + payload_start, (size_t)length - 2u);

    switch (marker) {
      case NPDF_JPX_SIZ:
        /* Exactly one SIZ (T.800 A.5.1); a second would replace the
         * per-component tables sized by the first. */
        if (saw_siz || !npdf_jpx_parse_siz(context, &reader, length, header)) {
          return 0;
        }
        saw_siz = 1;
        break;
      case NPDF_JPX_COD:
        if (!npdf_jpx_parse_cod(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_COC:
        if (!npdf_jpx_parse_coc(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_QCD:
        if (!npdf_jpx_parse_qcd(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_QCC:
        if (!npdf_jpx_parse_qcc(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_RGN:
        if (!npdf_jpx_parse_rgn(&reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_POC:
        if (!npdf_jpx_parse_poc(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_CRG:
        if (!npdf_jpx_parse_crg(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_COM:
        if (!npdf_jpx_parse_com(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_TLM:
        if (!npdf_jpx_parse_tlm(context, &reader, length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_PLM:
        JPX_PARSE_PLM(context, &reader, length, header->plm_markers, header->plm_marker_count);
        break;
      case NPDF_JPX_PLT:
        JPX_PARSE_PLM(context, &reader, length, header->plt_markers, header->plt_marker_count);
        break;
      case NPDF_JPX_PPM:
        JPX_PARSE_INDEXED(context, &reader, length, header->ppm_markers, header->ppm_marker_count);
        break;
      default:
        break;
    }
    pos = next_marker_pos;
  }

  return saw_siz;
}

int npdf_jpx_get_info(
    const uint8_t* __counted_by(size) data,
    size_t size,
    uint32_t* out_width,
    uint32_t* out_height,
    uint16_t* out_num_components,
    uint8_t* out_bit_depth) {
  jpx_const_bytes cs_out = {NULL, 0};
  size_t pos;

  if (!data || !out_width || !out_height || !out_num_components || !out_bit_depth) {
    return 0;
  }
  if (!npdf_jpx_extract_codestream(data, size, &cs_out) ||
      !cs_out.p || cs_out.n < 40u ||
      jpx_cbytes_view(&cs_out)[0] != 0xff ||
      jpx_cbytes_view(&cs_out)[1] != 0x4f) {
    return 0;
  }
  size_t codestream_size = cs_out.n;
  const uint8_t* __bidi_indexable codestream = jpx_cbytes_view(&cs_out);
  const uint8_t* __bidi_indexable cs = npdf_bytes_view(codestream, codestream_size);
  pos = 2;
  while (pos + 4u <= codestream_size) {
    uint16_t marker = npdf_jpx_read_be16_at(cs + pos);
    uint16_t length;
    if (marker == NPDF_JPX_SIZ) {
      if (pos + 40u > codestream_size) {
        return 0;
      }
      length = npdf_jpx_read_be16_at(cs + pos + 2u);
      if (length < 43u || pos + 2u + (size_t)length > codestream_size) {
        return 0;
      }
      uint32_t xsiz = npdf_jpx_read_be32_at(cs + pos + 6u);
      uint32_t ysiz = npdf_jpx_read_be32_at(cs + pos + 10u);
      uint32_t xosiz = npdf_jpx_read_be32_at(cs + pos + 14u);
      uint32_t yosiz = npdf_jpx_read_be32_at(cs + pos + 18u);
      if (xsiz <= xosiz || ysiz <= yosiz) {
        return 0;
      }
      *out_width = xsiz - xosiz;
      *out_height = ysiz - yosiz;
      *out_num_components = npdf_jpx_read_be16_at(cs + pos + 38u);
      if (*out_num_components == 0 ||
          length != (uint16_t)(38u + 3u * *out_num_components)) {
        return 0;
      }
      *out_bit_depth = (uint8_t)((cs[pos + 40u] & 0x7fu) + 1u);
      return *out_width > 0 && *out_height > 0;
    }
    if ((marker & 0xff00u) != 0xff00u || !npdf_jpx_marker_has_segment_length(marker)) {
      return 0;
    }
    length = npdf_jpx_read_be16_at(cs + pos + 2u);
    if (length < 2u || pos + 2u + (size_t)length > codestream_size) {
      return 0;
    }
    pos += 2u + (size_t)length;
  }
  return 0;
}

void npdf_jpx_mq_decoder_reset(npdf_jpx_mq_decoder* decoder) {
  if (!decoder) {
    return;
  }
  jpx_memset(decoder->cx_states, 0, sizeof(decoder->cx_states));
  jpx_memset(decoder->cx_mps, 0, sizeof(decoder->cx_mps));
  /* T.800 Table D.7: all-zero-neighbourhood significance, run-length and
   * uniform contexts start in states 4, 3 and 46; the rest in state 0. */
  decoder->cx_states[0] = 4;
  decoder->cx_states[17] = 3;
  decoder->cx_states[18] = 46;
}

static uint8_t npdf_jpx_mq_byte_at(const npdf_jpx_mq_decoder* decoder, size_t pos) {
  /* Past the end the stream reads as 0xFF (the decoder then feeds 1-bits). */
  return pos < decoder->size ? jpx_mq_data(decoder)[pos] : 0xffu;
}

/* BYTEIN (T.800 Figure C.18); decoder->pos indexes the current byte B. */
static void npdf_jpx_mq_bytein(npdf_jpx_mq_decoder* decoder) {
  if (npdf_jpx_mq_byte_at(decoder, decoder->pos) == 0xffu) {
    uint8_t b1 = npdf_jpx_mq_byte_at(decoder, decoder->pos + 1u);
    if (b1 > 0x8fu) {
      decoder->c += 0xff00u;
      decoder->ct = 8;
    } else {
      decoder->pos++;
      decoder->c += (uint32_t)b1 << 9;
      decoder->ct = 7;
    }
  } else {
    decoder->pos++;
    decoder->c += (uint32_t)npdf_jpx_mq_byte_at(decoder, decoder->pos) << 8;
    decoder->ct = 8;
  }
}

__unsafe static void jpx_mq_set_data(npdf_jpx_mq_decoder* decoder,
                                     const uint8_t* data, size_t size) {
  size_t n = data ? size : 0u;
  const uint8_t* __bidi_indexable v = n ? NPDF_VIEW(const uint8_t*, data, n) : NULL;
  decoder->size = n;
  decoder->data = v;
}

/* INITDEC (T.800 Figure C.20) on a new codeword segment; context states
 * are kept (they only reset at the code-block start or with RESET). */
static void jpx_mq_start(npdf_jpx_mq_decoder* decoder, const uint8_t* _Nullable data, size_t size) {
  jpx_mq_set_data(decoder, data, size);
  decoder->pos = 0u;
  decoder->c = (uint32_t)npdf_jpx_mq_byte_at(decoder, 0u) << 16;
  npdf_jpx_mq_bytein(decoder);
  decoder->c <<= 7;
  decoder->ct -= 7;
  decoder->a = 0x8000u;
}

/* Raw (bypass) segment: bits MSB-first with 0xFF bit-stuffing (D.6). The
 * MQ decoder's data/pos/c/ct fields are reused for the bit reader. */
static void jpx_raw_start(npdf_jpx_mq_decoder* decoder, const uint8_t* _Nullable data, size_t size) {
  jpx_mq_set_data(decoder, data, size);
  decoder->pos = 0u;
  decoder->c = 0u;
  decoder->ct = 0;
}

static int jpx_raw_decode(npdf_jpx_mq_decoder* decoder) {
  if (decoder->ct == 0) {
    if (decoder->c == 0xffu) {
      uint8_t b = npdf_jpx_mq_byte_at(decoder, decoder->pos);
      if (b > 0x8fu) {
        decoder->c = 0xffu;
        decoder->ct = 8;
      } else {
        decoder->c = b;
        decoder->pos++;
        decoder->ct = 7;
      }
    } else {
      decoder->c = npdf_jpx_mq_byte_at(decoder, decoder->pos);
      decoder->pos++;
      decoder->ct = 8;
    }
  }
  decoder->ct--;
  return (int)((decoder->c >> decoder->ct) & 1u);
}

void npdf_jpx_mq_decoder_init(
    npdf_jpx_mq_decoder* decoder,
    const uint8_t* data,
    size_t size) {
  if (!decoder) {
    return;
  }
  jpx_memset(decoder, 0, sizeof(*decoder));
  npdf_jpx_mq_decoder_reset(decoder);
  jpx_mq_start(decoder, data, size);
}

static void npdf_jpx_mq_renormd(npdf_jpx_mq_decoder* decoder) {
  do {
    if (decoder->ct == 0) {
      npdf_jpx_mq_bytein(decoder);
    }
    decoder->a = (uint16_t)(decoder->a << 1);
    decoder->c <<= 1;
    decoder->ct--;
  } while ((decoder->a & 0x8000u) == 0u);
}

static int npdf_jpx_mq_mps_exchange(npdf_jpx_mq_decoder* decoder, int context_index) {
  int decoded;
  uint16_t qe = k_jpx_qe_table[decoder->cx_states[context_index]];
  if (decoder->a < qe) {
    decoded = 1 - decoder->cx_mps[context_index];
    if (k_jpx_switch_table[decoder->cx_states[context_index]]) {
      decoder->cx_mps[context_index] = (uint8_t)(1 - decoder->cx_mps[context_index]);
    }
    decoder->cx_states[context_index] = k_jpx_nlps_table[decoder->cx_states[context_index]];
  } else {
    decoded = decoder->cx_mps[context_index];
    decoder->cx_states[context_index] = k_jpx_nmps_table[decoder->cx_states[context_index]];
  }
  npdf_jpx_mq_renormd(decoder);
  return decoded;
}

static int npdf_jpx_mq_lps_exchange(npdf_jpx_mq_decoder* decoder, int context_index) {
  int decoded;
  uint16_t qe = k_jpx_qe_table[decoder->cx_states[context_index]];
  if (decoder->a < qe) {
    decoder->a = qe;
    decoded = decoder->cx_mps[context_index];
    decoder->cx_states[context_index] = k_jpx_nmps_table[decoder->cx_states[context_index]];
  } else {
    decoder->a = qe;
    decoded = 1 - decoder->cx_mps[context_index];
    if (k_jpx_switch_table[decoder->cx_states[context_index]]) {
      decoder->cx_mps[context_index] = (uint8_t)(1 - decoder->cx_mps[context_index]);
    }
    decoder->cx_states[context_index] = k_jpx_nlps_table[decoder->cx_states[context_index]];
  }
  npdf_jpx_mq_renormd(decoder);
  return decoded;
}

int npdf_jpx_mq_decode(npdf_jpx_mq_decoder* decoder, int context_index) {
  uint16_t qe;
  if (!decoder || context_index < 0 || context_index >= 19) {
    return 0;
  }
  /* T.800 C.3.2 decoder convention: Chigh is compared with Qe, and the MPS
   * sub-interval is the upper one (unlike the JBIG2/T.88 convention). */
  qe = k_jpx_qe_table[decoder->cx_states[context_index]];
  decoder->a = (uint16_t)(decoder->a - qe);
  if ((decoder->c >> 16) < qe) {
    return npdf_jpx_mq_lps_exchange(decoder, context_index);
  }
  decoder->c -= (uint32_t)qe << 16;
  if ((decoder->a & 0x8000u) == 0u) {
    return npdf_jpx_mq_mps_exchange(decoder, context_index);
  }
  return decoder->cx_mps[context_index];
}

void npdf_jpx_tag_tree_init(npdf_jpx_tag_tree* tree) {
  if (!tree) {
    return;
  }
  jpx_memset(tree, 0, sizeof(*tree));
}

void npdf_jpx_tag_tree_destroy(npdf_codec_ctx* context, npdf_jpx_tag_tree* tree) {
  size_t i;
  if (!context || !tree) {
    return;
  }
  npdf_jpx_tag_tree_level* __bidi_indexable lv = tree->levels;
  if (lv) {
    for (i = 0; i < tree->level_count; ++i) {
      jpx_free(&context->allocator, _Take(lv[i].nodes));
    }
    jpx_free_tag_tree_level(&context->allocator, _Take(tree->levels));
  }
  npdf_jpx_tag_tree_init(tree);
}

int npdf_jpx_tag_tree_build(
    npdf_codec_ctx* context,
    npdf_jpx_tag_tree* tree,
    int width,
    int height) {
  int level_width;
  int level_height;
  size_t level_count = 0;
  size_t level_index;

  if (!context || !tree || width <= 0 || height <= 0) {
    return 0;
  }
  npdf_jpx_tag_tree_destroy(context, tree);

  level_width = width;
  level_height = height;
  while (level_width > 0 && level_height > 0) {
    level_count++;
    if (level_width == 1 && level_height == 1) {
      break;
    }
    level_width = npdf_jpx_ceildiv_i32(level_width, 2);
    level_height = npdf_jpx_ceildiv_i32(level_height, 2);
  }

  size_t alloc_count = 0;
  npdf_jpx_tag_tree_level* _Owned _Nullable levels =
      jpx_alloc_tag_tree_level(&context->allocator, level_count, &alloc_count);
  if (!levels) {
    return 0;
  }
  jpx_set_levels(tree, _Take(levels), alloc_count);
  npdf_jpx_tag_tree_level* __bidi_indexable lv = tree->levels;
  if (!lv) return 0;
  jpx_zero_tag_tree_level(lv, 0, sizeof(npdf_jpx_tag_tree_level) * level_count);
  tree->width = width;
  tree->height = height;

  level_width = width;
  level_height = height;
  for (level_index = 0; level_index < level_count; ++level_index) {
    size_t node_count = (size_t)level_width * (size_t)level_height;
    size_t alloc_n = 0;
    npdf_jpx_tag_tree_node* nodes =
        jpx_alloc_tag_tree_node(&context->allocator, node_count, &alloc_n);
    lv[level_index].width = level_width;
    lv[level_index].height = level_height;
    jpx_set_level_nodes(&context->allocator, &lv[level_index], nodes, alloc_n);
    if (!lv[level_index].nodes) {
      npdf_jpx_tag_tree_destroy(context, tree);
      return 0;
    }
    jpx_memset(lv[level_index].nodes, 0,
               sizeof(npdf_jpx_tag_tree_node) * alloc_n);
    if (level_width == 1 && level_height == 1) {
      break;
    }
    level_width = npdf_jpx_ceildiv_i32(level_width, 2);
    level_height = npdf_jpx_ceildiv_i32(level_height, 2);
  }
  return 1;
}

int npdf_jpx_tag_tree_decode(
    npdf_jpx_tag_tree* tree,
    int x,
    int y,
    int threshold,
    npdf_jpx_mq_decoder* mq,
    int context_index) {
  int min_value = 0;
  size_t level_index;

  if (!tree || !mq || x < 0 || y < 0 || x >= tree->width || y >= tree->height ||
      tree->level_count == 0 || !tree->levels || !tree->levels[0].nodes) {
    return 0;
  }

  npdf_jpx_tag_tree_level* __bidi_indexable lv = tree->levels;
  level_index = tree->level_count;
  while (level_index > 0) {
    npdf_jpx_tag_tree_level* level;
    npdf_jpx_tag_tree_node* node;
    int level_x;
    int level_y;
    size_t node_index;

    level_index--;
    level = &lv[level_index];
    level_x = x >> (int)level_index;
    level_y = y >> (int)level_index;
    if (level_x < 0 || level_y < 0 || level_x >= level->width ||
        level_y >= level->height || !level->nodes) {
      return 0;
    }
    node_index = (size_t)level_y * (size_t)level->width + (size_t)level_x;
    node = &level->nodes[node_index];

    if (node->known) {
      if (node->value > min_value) {
        min_value = node->value;
      }
      continue;
    }
    if (node->value < min_value) {
      node->value = min_value;
    }
    while (node->value < threshold) {
      int bit = npdf_jpx_mq_decode(mq, context_index);
      if (bit) {
        node->known = 1;
        break;
      }
      node->value++;
    }
    if (!node->known && node->value >= threshold) {
      min_value = node->value;
      if (level_index == 0) {
        return 0;
      }
      continue;
    }
    min_value = node->value;
  }

  size_t leaf = (size_t)y * (size_t)tree->width + (size_t)x;
  const npdf_jpx_tag_tree_node* __bidi_indexable ln = lv[0].nodes;
  if (!ln) return 0;
  return ln[leaf].known && ln[leaf].value <= threshold;
}

int npdf_jpx_tag_tree_value(const npdf_jpx_tag_tree* tree, int x, int y) {
  if (!tree || tree->level_count == 0 || x < 0 || y < 0 || x >= tree->width ||
      y >= tree->height || !tree->levels || !tree->levels[0].nodes) {
    return 0;
  }
  const npdf_jpx_tag_tree_level* __bidi_indexable lv = tree->levels;
  const npdf_jpx_tag_tree_node* __bidi_indexable ln = lv[0].nodes;
  if (!ln) return 0;
  return ln[(size_t)y * (size_t)tree->width + (size_t)x].value;
}

/* With vertically causal contexts (VSC), samples in the next stripe are
 * treated as insignificant: pass an effective height ending at the stripe. */
static int jpx_vsc_height(int y, int height, int vsc) {
  int stripe_end = (y & ~3) + 4;
  return vsc && (y & 3) == 3 && stripe_end < height ? y + 1 : height;
}

int npdf_jpx_get_significance_context(
    const uint8_t* __counted_by(width * height) state,
    int x,
    int y,
    int width,
    int height,
    int subband_type) {
  int h0 = 0;
  int h1 = 0;
  int v0 = 0;
  int v1 = 0;
  int d = 0;
  int h;
  int v;

  if (!state || width <= 0 || height <= 0 || x < 0 || y < 0 || x >= width ||
      y >= height) {
    return 0;
  }
  if (x > 0 && (state[(size_t)y * (size_t)width + (size_t)(x - 1)] &
                NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    h0 = 1;
  }
  if (x < width - 1 &&
      (state[(size_t)y * (size_t)width + (size_t)(x + 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    h1 = 1;
  }
  if (y > 0 && (state[(size_t)(y - 1) * (size_t)width + (size_t)x] &
                NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    v0 = 1;
  }
  if (y < height - 1 &&
      (state[(size_t)(y + 1) * (size_t)width + (size_t)x] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    v1 = 1;
  }
  if (x > 0 && y > 0 &&
      (state[(size_t)(y - 1) * (size_t)width + (size_t)(x - 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    d++;
  }
  if (x < width - 1 && y > 0 &&
      (state[(size_t)(y - 1) * (size_t)width + (size_t)(x + 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    d++;
  }
  if (x > 0 && y < height - 1 &&
      (state[(size_t)(y + 1) * (size_t)width + (size_t)(x - 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    d++;
  }
  if (x < width - 1 && y < height - 1 &&
      (state[(size_t)(y + 1) * (size_t)width + (size_t)(x + 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    d++;
  }

  h = h0 + h1;
  v = v0 + v1;
  if (subband_type == 0) {
    if (h == 2) {
      return 8;
    }
    if (h == 1) {
      if (v >= 1) {
        return 7;
      }
      if (d >= 1) {
        return 6;
      }
      return 5;
    }
    if (v == 2) {
      return 4;
    }
    if (v == 1) {
      return 3;
    }
    return d >= 2 ? 2 : d;
  }
  if (subband_type == 1) {
    if (v == 2) {
      return 8;
    }
    if (v == 1) {
      if (h >= 1) {
        return 7;
      }
      if (d >= 1) {
        return 6;
      }
      return 5;
    }
    if (h == 2) {
      return 4;
    }
    if (h == 1) {
      return 3;
    }
    return d >= 2 ? 2 : d;
  }
  {
    int hv = h + v;
    if (d >= 3) {
      return 8;
    }
    if (d == 2) {
      return hv >= 1 ? 7 : 6;
    }
    if (d == 1) {
      return hv >= 2 ? 5 : (hv == 1 ? 4 : 3);
    }
    return hv >= 2 ? 2 : hv;
  }
}

int npdf_jpx_get_sign_context(
    const uint8_t* __counted_by(width * height) state,
    const int32_t* __counted_by(width * height) coeffs,
    int x,
    int y,
    int width,
    int height,
    int* out_sign_flip) {
  int h_contrib = 0;
  int v_contrib = 0;

  if (out_sign_flip) {
    *out_sign_flip = 0;
  }
  if (!state || !coeffs || !out_sign_flip || width <= 0 || height <= 0 || x < 0 ||
      y < 0 || x >= width || y >= height) {
    return 9;
  }

  if (x > 0 && (state[(size_t)y * (size_t)width + (size_t)(x - 1)] &
                NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    h_contrib += coeffs[(size_t)y * (size_t)width + (size_t)(x - 1)] >= 0 ? 1 : -1;
  }
  if (x < width - 1 &&
      (state[(size_t)y * (size_t)width + (size_t)(x + 1)] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    h_contrib += coeffs[(size_t)y * (size_t)width + (size_t)(x + 1)] >= 0 ? 1 : -1;
  }
  if (y > 0 && (state[(size_t)(y - 1) * (size_t)width + (size_t)x] &
                NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    v_contrib += coeffs[(size_t)(y - 1) * (size_t)width + (size_t)x] >= 0 ? 1 : -1;
  }
  if (y < height - 1 &&
      (state[(size_t)(y + 1) * (size_t)width + (size_t)x] &
       NPDF_JPX_CODEBLOCK_STATE_SIG)) {
    v_contrib += coeffs[(size_t)(y + 1) * (size_t)width + (size_t)x] >= 0 ? 1 : -1;
  }

  if (h_contrib > 0) {
    if (v_contrib > 0) {
      return 13;
    }
    if (v_contrib == 0) {
      return 12;
    }
    return 11;
  }
  if (h_contrib == 0) {
    if (v_contrib > 0) {
      return 10;
    }
    if (v_contrib == 0) {
      return 9;
    }
    *out_sign_flip = 1;
    return 10;
  }
  if (v_contrib > 0) {
    *out_sign_flip = 1;
    return 11;
  }
  if (v_contrib == 0) {
    *out_sign_flip = 1;
    return 12;
  }
  *out_sign_flip = 1;
  return 13;
}

int npdf_jpx_get_magnitude_refinement_context(
    const uint8_t* __counted_by(width * height) state,
    int x,
    int y,
    int width,
    int height) {
  int dy;
  int first_refinement;
  if (!state || width <= 0 || height <= 0 || x < 0 || y < 0 || x >= width ||
      y >= height) {
    return 14;
  }
  first_refinement =
      (state[(size_t)y * (size_t)width + (size_t)x] &
       NPDF_JPX_CODEBLOCK_STATE_REFINED) == 0;
  if (!first_refinement) {
    return 16;
  }
  for (dy = -1; dy <= 1; ++dy) {
    int dx;
    for (dx = -1; dx <= 1; ++dx) {
      int nx = x + dx;
      int ny = y + dy;
      if (dx == 0 && dy == 0) {
        continue;
      }
      if (nx >= 0 && nx < width && ny >= 0 && ny < height &&
          (state[(size_t)ny * (size_t)width + (size_t)nx] &
           NPDF_JPX_CODEBLOCK_STATE_SIG)) {
        return 15;
      }
    }
  }
  return 14;
}

int npdf_jpx_inverse_dwt_53(
    npdf_codec_ctx* context,
    int32_t* __counted_by(width * height) data,
    int width,
    int height,
    int levels) {
  size_t max_dim = 0;
  jpx_scratch_i32 temp_s = {0, NULL}, inter_s = {0, NULL};
  int level;

  if (!context || !data || width <= 0 || height <= 0) {
    return 0;
  }
  if (levels <= 0 || width <= 1 || height <= 1) {
    return 1;
  }
  max_dim = (size_t)(width > height ? width : height);
  jpx_scratch_i32_init(&temp_s, &context->allocator, max_dim);
  jpx_scratch_i32_init(&inter_s, &context->allocator, max_dim);
  int32_t* __bidi_indexable temp = temp_s.p;
  int32_t* __bidi_indexable interleaved = inter_s.p;
  if (!temp || !interleaved) {
    jpx_free(&context->allocator, _Take(temp_s.p));
    jpx_free(&context->allocator, _Take(inter_s.p));
    return 0;
  }

  for (level = levels - 1; level >= 0; --level) {
    int w = npdf_jpx_ceildiv_i32(width, 1 << level);
    int h = npdf_jpx_ceildiv_i32(height, 1 << level);
    int half_w = npdf_jpx_ceildiv_i32(w, 2);
    int half_h = npdf_jpx_ceildiv_i32(h, 2);
    int x;
    int y;

    if (w <= 1 && h <= 1) {
      continue;
    }
    /* T.800 F.3.2 2D_SR: HOR_SR on rows first, then VER_SR on columns (the
     * inverse of the forward VER_SD then HOR_SD; the integer lifting rounds,
     * so the order matters). */
    if (w > 1) {
      int w_high = w - half_w;
      for (y = 0; y < h; ++y) {
        int n;
        for (x = 0; x < w; ++x) {
          temp[x] = data[(size_t)y * (size_t)width + (size_t)x];
        }
        if (w_high > 0) {
          temp[0] -= (temp[half_w] + temp[half_w] + 2) >> 2;
          for (n = 1; n < half_w; ++n) {
            int d_prev = n - 1 < w_high ? temp[half_w + n - 1] : temp[half_w + w_high - 1];
            int d_curr = n < w_high ? temp[half_w + n] : temp[half_w + w_high - 1];
            temp[n] -= (d_prev + d_curr + 2) >> 2;
          }
        }
        for (n = 0; n < w_high; ++n) {
          int s_curr = temp[n];
          int s_next = n + 1 < half_w ? temp[n + 1] : temp[half_w - 1];
          temp[half_w + n] += (s_curr + s_next) >> 1;
        }
        for (n = 0; n < half_w; ++n) {
          interleaved[2 * n] = temp[n];
        }
        for (n = 0; n < w_high; ++n) {
          interleaved[2 * n + 1] = temp[half_w + n];
        }
        for (x = 0; x < w; ++x) {
          data[(size_t)y * (size_t)width + (size_t)x] = interleaved[x];
        }
      }
    }
    if (h > 1) {
      int h_high = h - half_h;
      for (x = 0; x < w; ++x) {
        int n;
        for (y = 0; y < h; ++y) {
          temp[y] = data[(size_t)y * (size_t)width + (size_t)x];
        }
        if (h_high > 0) {
          temp[0] -= (temp[half_h] + temp[half_h] + 2) >> 2;
          for (n = 1; n < half_h; ++n) {
            int d_prev = n - 1 < h_high ? temp[half_h + n - 1] : temp[half_h + h_high - 1];
            int d_curr = n < h_high ? temp[half_h + n] : temp[half_h + h_high - 1];
            temp[n] -= (d_prev + d_curr + 2) >> 2;
          }
        }
        for (n = 0; n < h_high; ++n) {
          int s_curr = temp[n];
          int s_next = n + 1 < half_h ? temp[n + 1] : temp[half_h - 1];
          temp[half_h + n] += (s_curr + s_next) >> 1;
        }
        for (n = 0; n < half_h; ++n) {
          interleaved[2 * n] = temp[n];
        }
        for (n = 0; n < h_high; ++n) {
          interleaved[2 * n + 1] = temp[half_h + n];
        }
        for (y = 0; y < h; ++y) {
          data[(size_t)y * (size_t)width + (size_t)x] = interleaved[y];
        }
      }
    }
  }

  jpx_free(&context->allocator, _Take(temp_s.p));
  jpx_free(&context->allocator, _Take(inter_s.p));
  return 1;
}

int npdf_jpx_inverse_dwt_97(
    npdf_codec_ctx* context,
    float* __counted_by(width * height) data,
    int width,
    int height,
    int levels) {
  size_t max_dim = 0;
  jpx_scratch_float temp_s = {0, NULL}, inter_s = {0, NULL};
  int level;

  if (!context || !data || width <= 0 || height <= 0) {
    return 0;
  }
  if (levels <= 0 || width <= 1 || height <= 1) {
    return 1;
  }
  max_dim = (size_t)(width > height ? width : height);
  jpx_scratch_float_init(&temp_s, &context->allocator, max_dim);
  jpx_scratch_float_init(&inter_s, &context->allocator, max_dim);
  float* __bidi_indexable temp = temp_s.p;
  float* __bidi_indexable interleaved = inter_s.p;
  if (!temp || !interleaved) {
    jpx_free(&context->allocator, _Take(temp_s.p));
    jpx_free(&context->allocator, _Take(inter_s.p));
    return 0;
  }

  for (level = levels - 1; level >= 0; --level) {
    int w = npdf_jpx_ceildiv_i32(width, 1 << level);
    int h = npdf_jpx_ceildiv_i32(height, 1 << level);
    int half_w = npdf_jpx_ceildiv_i32(w, 2);
    int half_h = npdf_jpx_ceildiv_i32(h, 2);
    int x;
    int y;

    if (w <= 1 && h <= 1) {
      continue;
    }
    if (h > 1) {
      int h_high = h - half_h;
      for (x = 0; x < w; ++x) {
        int n;
        for (y = 0; y < h; ++y) {
          temp[y] = data[(size_t)y * (size_t)width + (size_t)x];
        }
        for (n = 0; n < half_h; ++n) {
          temp[n] *= k_jpx_lift_97_k;
        }
        for (n = 0; n < h_high; ++n) {
          temp[half_h + n] /= k_jpx_lift_97_k;
        }
        for (n = 0; n < half_h; ++n) {
          float d0 = n < h_high ? temp[half_h + n] : temp[half_h + h_high - 1];
          float d1 = n > 0 ? temp[half_h + n - 1] : d0;
          temp[n] -= k_jpx_lift_97_delta * (d1 + d0);
        }
        for (n = 0; n < h_high; ++n) {
          float s0 = temp[n];
          float s1 = n + 1 < half_h ? temp[n + 1] : temp[half_h - 1];
          temp[half_h + n] -= k_jpx_lift_97_gamma * (s0 + s1);
        }
        for (n = 0; n < half_h; ++n) {
          float d0 = n < h_high ? temp[half_h + n] : temp[half_h + h_high - 1];
          float d1 = n > 0 ? temp[half_h + n - 1] : d0;
          temp[n] -= k_jpx_lift_97_beta * (d1 + d0);
        }
        for (n = 0; n < h_high; ++n) {
          float s0 = temp[n];
          float s1 = n + 1 < half_h ? temp[n + 1] : temp[half_h - 1];
          temp[half_h + n] -= k_jpx_lift_97_alpha * (s0 + s1);
        }
        for (n = 0; n < half_h; ++n) {
          interleaved[2 * n] = temp[n];
        }
        for (n = 0; n < h_high; ++n) {
          interleaved[2 * n + 1] = temp[half_h + n];
        }
        for (y = 0; y < h; ++y) {
          data[(size_t)y * (size_t)width + (size_t)x] = interleaved[y];
        }
      }
    }
    if (w > 1) {
      int w_high = w - half_w;
      for (y = 0; y < h; ++y) {
        int n;
        for (x = 0; x < w; ++x) {
          temp[x] = data[(size_t)y * (size_t)width + (size_t)x];
        }
        for (n = 0; n < half_w; ++n) {
          temp[n] *= k_jpx_lift_97_k;
        }
        for (n = 0; n < w_high; ++n) {
          temp[half_w + n] /= k_jpx_lift_97_k;
        }
        for (n = 0; n < half_w; ++n) {
          float d0 = n < w_high ? temp[half_w + n] : temp[half_w + w_high - 1];
          float d1 = n > 0 ? temp[half_w + n - 1] : d0;
          temp[n] -= k_jpx_lift_97_delta * (d1 + d0);
        }
        for (n = 0; n < w_high; ++n) {
          float s0 = temp[n];
          float s1 = n + 1 < half_w ? temp[n + 1] : temp[half_w - 1];
          temp[half_w + n] -= k_jpx_lift_97_gamma * (s0 + s1);
        }
        for (n = 0; n < half_w; ++n) {
          float d0 = n < w_high ? temp[half_w + n] : temp[half_w + w_high - 1];
          float d1 = n > 0 ? temp[half_w + n - 1] : d0;
          temp[n] -= k_jpx_lift_97_beta * (d1 + d0);
        }
        for (n = 0; n < w_high; ++n) {
          float s0 = temp[n];
          float s1 = n + 1 < half_w ? temp[n + 1] : temp[half_w - 1];
          temp[half_w + n] -= k_jpx_lift_97_alpha * (s0 + s1);
        }
        for (n = 0; n < half_w; ++n) {
          interleaved[2 * n] = temp[n];
        }
        for (n = 0; n < w_high; ++n) {
          interleaved[2 * n + 1] = temp[half_w + n];
        }
        for (x = 0; x < w; ++x) {
          data[(size_t)y * (size_t)width + (size_t)x] = interleaved[x];
        }
      }
    }
  }

  jpx_free(&context->allocator, _Take(temp_s.p));
  jpx_free(&context->allocator, _Take(inter_s.p));
  return 1;
}

__unsafe static int32_t* __bidi_indexable jpx_i32_view(int32_t* _Nullable p, size_t n) {
  return NPDF_VIEW(int32_t*, p, n);
}
__unsafe static uint8_t* __bidi_indexable jpx_u8_view(uint8_t* _Nullable p, size_t n) {
  return NPDF_VIEW(uint8_t*, p, n);
}
__unsafe static size_t* __bidi_indexable jpx_size_view(size_t* _Nullable p, size_t n) {
  return NPDF_VIEW(size_t*, p, n);
}
NPDF_JPX_VIEW_FN(jpx_view_res_level, npdf_jpx_res_level)
NPDF_JPX_VIEW_FN(jpx_view_subband, npdf_jpx_subband)
NPDF_JPX_VIEW_FN(jpx_view_codeblock, npdf_jpx_codeblock)
NPDF_JPX_VIEW_FN(jpx_view_tag_tree, npdf_jpx_tag_tree)
#if defined(__SAFE_C__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-unsafe"
#endif
__unsafe static npdf_jpx_component* __bidi_indexable jpx_view_component(
    npdf_jpx_component* _Nullable p, size_t n) {
  return NPDF_VIEW(npdf_jpx_component*, p, n ? n : 1);
}
#if defined(__SAFE_C__)
#pragma clang diagnostic pop
#endif
NPDF_JPX_VIEW_FN(jpx_view_qcd_step, npdf_jpx_qcd_step_size)
NPDF_JPX_VIEW_FN(jpx_view_tag_tree_node, npdf_jpx_tag_tree_node)
NPDF_JPX_VIEW_FN(jpx_view_tag_tree_level, npdf_jpx_tag_tree_level)

void npdf_jpx_apply_inverse_mct(
    jpx_i32_span* __counted_by(num_components) components,
    size_t num_components,
    size_t num_pixels,
    npdf_jpx_wavelet_type wavelet) {
  size_t i;
  if (!components || num_components < 3 || !components[0].p || !components[1].p ||
      !components[2].p) {
    return;
  }
  int32_t* __bidi_indexable c0 = jpx_span_view(&components[0], num_pixels);
  int32_t* __bidi_indexable c1 = jpx_span_view(&components[1], num_pixels);
  int32_t* __bidi_indexable c2 = jpx_span_view(&components[2], num_pixels);
  for (i = 0; i < num_pixels; ++i) {
    int32_t y = c0[i];
    int32_t cb = c1[i];
    int32_t cr = c2[i];
    if (wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3) {
      int32_t g = y - ((cb + cr) >> 2);
      c0[i] = cr + g;
      c1[i] = g;
      c2[i] = cb + g;
    } else {
      float yf = (float)y;
      float cbf = (float)cb;
      float crf = (float)cr;
      float r = yf + 1.402f * crf;
      float g = yf - 0.34413f * cbf - 0.71414f * crf;
      float b = yf + 1.772f * cbf;
      c0[i] = (int32_t)(r >= 0.0f ? r + 0.5f : r - 0.5f);
      c1[i] = (int32_t)(g >= 0.0f ? g + 0.5f : g - 0.5f);
      c2[i] = (int32_t)(b >= 0.0f ? b + 0.5f : b - 0.5f);
    }
  }
}

void npdf_jpx_coeffs_to_pixels(
    jpx_const_i32_span* __counted_by(num_components) components,
    size_t num_components,
    const uint8_t* __counted_by(num_components) bit_depths,
    uint32_t width,
    uint32_t height,
    uint8_t* __counted_by(num_components * width * height) pixels) {
  size_t num_pixels;
  size_t i;
  size_t c;
  if (!components || !pixels || num_components == 0) {
    return;
  }
  num_pixels = (size_t)width * (size_t)height;
  for (i = 0; i < num_pixels; ++i) {
    for (c = 0; c < num_components; ++c) {
      int32_t value = components[c].p ?
          jpx_cspan_view(&components[c], num_pixels)[i] : 0;
      uint8_t bit_depth = bit_depths ? bit_depths[c] : 8u;
      if (bit_depth > 31u) {
        value = 0;
      } else if (bit_depth > 8u) {
        value >>= bit_depth - 8u;
      } else if (bit_depth < 8u) {
        value = (int32_t)((uint32_t)value << (8u - bit_depth));
      }
      if (value < 0) {
        value = 0;
      }
      if (value > 255) {
        value = 255;
      }
      pixels[i * num_components + c] = (uint8_t)value;
    }
  }
}

static uint8_t jpx_coeff_to_u8(int32_t value, uint8_t bit_depth) {
  if (bit_depth > 31u) {
    value = 0;
  } else if (bit_depth > 8u) {
    value >>= bit_depth - 8u;
  } else if (bit_depth < 8u) {
    value = (int32_t)((uint32_t)value << (8u - bit_depth));
  }
  if (value < 0) {
    value = 0;
  }
  if (value > 255) {
    value = 255;
  }
  return (uint8_t)value;
}

static void jpx_sampled_components_to_pixels(
    const npdf_jpx_header* header,
    const npdf_jpx_tile_component* __counted_by(tile_component_count) tile_components,
    size_t tile_component_count,
    const uint8_t* __counted_by(tile_component_count) bit_depths,
    uint8_t* __counted_by(pixel_count) pixels,
    size_t pixel_count) {
  (void)pixel_count;
  size_t width = npdf_jpx_image_width(header);
  size_t height = npdf_jpx_image_height(header);
  const npdf_jpx_component* __bidi_indexable comps =
      jpx_view_component(header->siz.components, header->siz.num_components);
  size_t y;
  for (y = 0; y < height; ++y) {
    size_t x;
    for (x = 0; x < width; ++x) {
      size_t c;
      for (c = 0; c < tile_component_count; ++c) {
        const npdf_jpx_tile_component* component = &tile_components[c];
        uint8_t x_sep = 1u;
        uint8_t y_sep = 1u;
        size_t src_x;
        size_t src_y;
        int32_t value = 0;
        if (comps && c < header->siz.num_components) {
          x_sep = comps[c].x_separation;
          y_sep = comps[c].y_separation;
        }
        if (x_sep == 0u) {
          x_sep = 1u;
        }
        if (y_sep == 0u) {
          y_sep = 1u;
        }
        src_x = npdf_jpx_ceil_div_u32(
                    (uint32_t)(header->siz.x_offset + (uint32_t)x), x_sep) -
                npdf_jpx_ceil_div_u32(header->siz.x_offset, x_sep);
        src_y = npdf_jpx_ceil_div_u32(
                    (uint32_t)(header->siz.y_offset + (uint32_t)y), y_sep) -
                npdf_jpx_ceil_div_u32(header->siz.y_offset, y_sep);
        if (component->width > 0 && component->height > 0 &&
            component->coeffs && component->coeff_count > 0) {
          if (src_x >= (size_t)component->width) {
            src_x = (size_t)component->width - 1u;
          }
          if (src_y >= (size_t)component->height) {
            src_y = (size_t)component->height - 1u;
          }
          value = component->coeffs[src_y * (size_t)component->width + src_x];
        }
        {
          uint8_t depth = bit_depths ? bit_depths[c] : 8u;
          /* DC level shift (T.800 G.1), after the inverse component transform. */
          if (depth >= 1u && depth <= 31u &&
              (c >= header->siz.num_components || !comps || !comps[c].is_signed)) {
            value += (int32_t)1 << (depth - 1u);
          }
          pixels[(y * width + x) * tile_component_count + c] = jpx_coeff_to_u8(value, depth);
        }
      }
    }
  }
}

void npdf_jpx_codeblock_init(npdf_jpx_codeblock* codeblock) {
  if (!codeblock) {
    return;
  }
  jpx_memset(codeblock, 0, sizeof(*codeblock));
  codeblock->num_len_bits = 3;
}

void npdf_jpx_codeblock_destroy(npdf_codec_ctx* context, npdf_jpx_codeblock* codeblock) {
  if (!context || !codeblock) {
    return;
  }
  jpx_free(&context->allocator, _Take(codeblock->pass_lengths));
  jpx_free(&context->allocator, _Take(codeblock->piece_segments));
  jpx_free(&context->allocator, _Take(codeblock->owned_data));
  jpx_free(&context->allocator, _Take(codeblock->coeffs));
  npdf_jpx_codeblock_init(codeblock);
}

static int jpx_codeblock_add_pass_length(
    npdf_codec_ctx* context,
    npdf_jpx_codeblock* codeblock,
    int pass_length,
    int segment) {
  int* _Owned _Nullable lengths;
  size_t new_capacity;
  if (!context || !codeblock || pass_length < 0) {
    return 0;
  }
  if (codeblock->pass_length_count == codeblock->pass_length_capacity) {
    new_capacity = codeblock->pass_length_capacity == 0 ? 4u : codeblock->pass_length_capacity * 2u;
    if (new_capacity < codeblock->pass_length_capacity ||
        new_capacity > SIZE_MAX / sizeof(int)) {
      return 0;
    }
    size_t cap = 0;
    lengths = jpx_realloc_int(&context->allocator, _Take(codeblock->pass_lengths),
                              new_capacity, &cap);
    if (!lengths) {
      return 0;
    }
    codeblock->pass_lengths = lengths;
    size_t seg_cap = 0;
    int* segments = jpx_realloc_int(&context->allocator, _Take(codeblock->piece_segments),
                                    new_capacity, &seg_cap);
    if (!segments) {
      return 0;
    }
    codeblock->piece_segments = segments;
    codeblock->pass_length_capacity = new_capacity;
  }
  size_t cap_now = codeblock->pass_length_capacity;
  int* __bidi_indexable lens = jpx_i32_view(codeblock->pass_lengths, cap_now);
  int* __bidi_indexable segs = jpx_i32_view(codeblock->piece_segments, cap_now);
  segs[codeblock->pass_length_count] = segment;
  lens[codeblock->pass_length_count++] = pass_length;
  return 1;
}

static int jpx_codeblock_append_data(
    npdf_codec_ctx* context,
    npdf_jpx_codeblock* codeblock,
    const uint8_t* data,
    size_t data_size) {
  if (!context || !codeblock || (!data && data_size > 0u)) {
    return 0;
  }
  if (data_size == 0u) {
    return 1;
  }
  if (!codeblock->data && codeblock->data_size == 0u) {
    codeblock->owned_data_size = 0u;
  }
  if (codeblock->owned_data_size > SIZE_MAX - data_size) {
    return 0;
  }
  size_t new_size = codeblock->owned_data_size + data_size;
  size_t cap = 0;
  uint8_t* storage = jpx_realloc_u8(&context->allocator, _Take(codeblock->owned_data),
                                    new_size, &cap);
  if (!storage) {
    return 0;
  }
  uint8_t* __bidi_indexable st = jpx_u8_view(storage, new_size);
  npdf_memcpy_bytes(st + codeblock->owned_data_size, data, data_size);
  codeblock->owned_data = storage;
  codeblock->owned_data_size += data_size;
  jpx_set_codeblock_data_view(codeblock);
  return 1;
}

/* Tier-1 keeps magnitudes in "doubled midpoint" form, as OpenJPEG does: a
 * coefficient that becomes significant in bit-plane p is reconstructed at
 * the middle of [2^p, 2^(p+1)), i.e. 1.5 * 2^p, stored doubled as 3 * 2^p;
 * each refinement in plane q moves it by +/- 2^q (doubled units). Fully
 * decoded reversible data is then value >> 1 exactly; truncated or
 * irreversible data gets the T.800 E.1.1.2 midpoint (r = 1/2) for free. */
#define JPX_SIG_MAGNITUDE(p) \
  ((int32_t)((p) < 0 ? 0u : ((p) >= 31 ? 0x80000000u : (3u << (p)))))

#define NPDF_JPX_FIXED_FRAC 8

/* One significance/sign/refinement decision: MQ-coded, or a raw bit in a
 * bypass segment. */
static int jpx_t1_bit(npdf_jpx_mq_decoder* mq, int raw, int ctx) {
  return raw ? jpx_raw_decode(mq) : npdf_jpx_mq_decode(mq, ctx);
}

static void jpx_t1_set_significant(npdf_jpx_mq_decoder* mq,
                                   int32_t* __counted_by(width * height) coeffs,
                                   uint8_t* __counted_by(width * height) state,
                                   int x, int y, int width, int height, int bit_plane,
                                   int raw, int vsc) {
  size_t idx = (size_t)y * (size_t)width + (size_t)x;
  int sign_bit;
  int32_t magnitude = JPX_SIG_MAGNITUDE(bit_plane);
  if (raw) {
    sign_bit = jpx_raw_decode(mq);
  } else {
    int sign_flip = 0;
    int sign_ctx = npdf_jpx_get_sign_context(
        state, coeffs, x, y, width, jpx_vsc_height(y, height, vsc), &sign_flip);
    sign_bit = npdf_jpx_mq_decode(mq, sign_ctx) ^ sign_flip;
  }
  coeffs[idx] = sign_bit ? -magnitude : magnitude;
  state[idx] |= NPDF_JPX_CODEBLOCK_STATE_SIG;
}

/* Coding passes (T.800 D.3). Samples are scanned in stripes of four rows:
 * stripe by stripe, column by column, then down the column. */
static void jpx_significance_propagation_pass(
    npdf_jpx_mq_decoder* mq,
    int32_t* __counted_by(width * height) coeffs,
    uint8_t* __counted_by(width * height) state, int width, int height,
    int bit_plane, int subband_type, int raw, int vsc) {
  int y0;
  for (y0 = 0; y0 < height; y0 += 4) {
    int x;
    int y_end = y0 + 4 < height ? y0 + 4 : height;
    for (x = 0; x < width; ++x) {
      int y;
      for (y = y0; y < y_end; ++y) {
        size_t idx = (size_t)y * (size_t)width + (size_t)x;
        if (state[idx] & (NPDF_JPX_CODEBLOCK_STATE_SIG | NPDF_JPX_CODEBLOCK_STATE_VISITED)) {
          continue;
        }
        {
          int ctx = npdf_jpx_get_significance_context(
              state, x, y, width, jpx_vsc_height(y, height, vsc), subband_type);
          if (ctx == 0) {
            continue;
          }
          state[idx] |= NPDF_JPX_CODEBLOCK_STATE_VISITED;
          if (jpx_t1_bit(mq, raw, ctx)) {
            jpx_t1_set_significant(mq, coeffs, state, x, y, width, height, bit_plane, raw, vsc);
          }
        }
      }
    }
  }
}

static void jpx_magnitude_refinement_pass(
    npdf_jpx_mq_decoder* mq,
    int32_t* __counted_by(width * height) coeffs,
    uint8_t* __counted_by(width * height) state, int width, int height,
    int bit_plane, int raw, int vsc) {
  int y0;
  for (y0 = 0; y0 < height; y0 += 4) {
    int x;
    int y_end = y0 + 4 < height ? y0 + 4 : height;
    for (x = 0; x < width; ++x) {
      int y;
      for (y = y0; y < y_end; ++y) {
        size_t idx = (size_t)y * (size_t)width + (size_t)x;
        int bit;
        int32_t abs_value;
        if (!(state[idx] & NPDF_JPX_CODEBLOCK_STATE_SIG) ||
            (state[idx] & NPDF_JPX_CODEBLOCK_STATE_VISITED)) {
          continue;
        }
        state[idx] |= NPDF_JPX_CODEBLOCK_STATE_VISITED;
        bit = jpx_t1_bit(mq, raw,
                         raw ? 0
                             : npdf_jpx_get_magnitude_refinement_context(
                                   state, x, y, width, jpx_vsc_height(y, height, vsc)));
        abs_value = coeffs[idx] < 0 ? -coeffs[idx] : coeffs[idx];
        /* Move to the midpoint of the chosen half of the interval. */
        uint32_t step = bit_plane < 0 ? 0u
                      : (bit_plane >= 31 ? 0x80000000u : (1u << bit_plane));
        abs_value += bit ? (int32_t)step : -(int32_t)step;
        coeffs[idx] = coeffs[idx] < 0 ? -abs_value : abs_value;
        state[idx] |= NPDF_JPX_CODEBLOCK_STATE_REFINED;
      }
    }
  }
}

static void jpx_cleanup_pass(
    npdf_jpx_mq_decoder* mq,
    int32_t* __counted_by(width * height) coeffs,
    uint8_t* __counted_by(width * height) state, int width, int height,
    int bit_plane, int subband_type, int vsc) {
  int y0;
  for (y0 = 0; y0 < height; y0 += 4) {
    int x;
    int y_end = y0 + 4 < height ? y0 + 4 : height;
    for (x = 0; x < width; ++x) {
      int y = y0;
      int yy;
      if (y_end - y0 == 4) {
        int can_run = 1;
        for (yy = y0; yy < y_end; ++yy) {
          size_t idx = (size_t)yy * (size_t)width + (size_t)x;
          if ((state[idx] & (NPDF_JPX_CODEBLOCK_STATE_SIG | NPDF_JPX_CODEBLOCK_STATE_VISITED)) ||
              npdf_jpx_get_significance_context(
                  state, x, yy, width, jpx_vsc_height(yy, height, vsc), subband_type) != 0) {
            can_run = 0;
            break;
          }
        }
        if (can_run) {
          if (!npdf_jpx_mq_decode(mq, 17)) {
            continue;  /* the whole column stays insignificant */
          }
          y = y0 + ((npdf_jpx_mq_decode(mq, 18) << 1) | npdf_jpx_mq_decode(mq, 18));
          jpx_t1_set_significant(mq, coeffs, state, x, y, width, height, bit_plane, 0, vsc);
          y++;
        }
      }
      for (; y < y_end; ++y) {
        size_t idx = (size_t)y * (size_t)width + (size_t)x;
        if (state[idx] & (NPDF_JPX_CODEBLOCK_STATE_SIG | NPDF_JPX_CODEBLOCK_STATE_VISITED)) {
          continue;
        }
        if (npdf_jpx_mq_decode(mq, npdf_jpx_get_significance_context(
                                       state, x, y, width, jpx_vsc_height(y, height, vsc),
                                       subband_type))) {
          jpx_t1_set_significant(mq, coeffs, state, x, y, width, height, bit_plane, 0, vsc);
        }
      }
      for (yy = y0; yy < y_end; ++yy) {
        state[(size_t)yy * (size_t)width + (size_t)x] &=
            (uint8_t)~NPDF_JPX_CODEBLOCK_STATE_VISITED;
      }
    }
  }
}

/* Coding segment of pass `pass` (T.800 D.4.1 / Table D.8): every pass with
 * TERMALL; with BYPASS the first 10 passes form one MQ segment, then each
 * SPP+MRP pair is a raw segment and each cleanup an MQ segment. */
static int jpx_pass_segment(int style, int pass) {
  if (style & NPDF_JPX_CBLK_TERMALL) {
    return pass;
  }
  if (style & NPDF_JPX_CBLK_BYPASS) {
    int k;
    if (pass < 10) return 0;
    k = pass - 10;
    return 1 + 2 * (k / 3) + (k % 3 == 2 ? 1 : 0);
  }
  return 0;
}

int npdf_jpx_decode_codeblock(
    npdf_codec_ctx* context,
    npdf_jpx_codeblock* codeblock,
    uint8_t bit_depth,
    uint8_t num_guard_bits,
    int subband_type) {
  uint8_t* _Owned _Nullable state = NULL;
  size_t* _Owned _Nullable seg_off = NULL;
  size_t* _Owned _Nullable seg_len = NULL;
  npdf_jpx_mq_decoder mq;
  int style;
  int vsc;
  int segmented;
  int seg_count = 1;
  int cur_seg = -1;
  int num_bit_planes;
  int current_bit_plane;
  int pass_idx;
  int pass_type = 2;
  size_t coeff_count;

  if (!context || !codeblock || codeblock->width <= 0 || codeblock->height <= 0) {
    return 0;
  }
  if (!codeblock->data || codeblock->data_size == 0 || codeblock->num_passes <= 0) {
    return 1;
  }
  coeff_count = (size_t)codeblock->width * (size_t)codeblock->height;
  int32_t* _Nullable cb_coeffs = jpx_alloc_n_i32(&context->allocator, coeff_count);
  size_t cb_alloc_n = cb_coeffs ? coeff_count : 0;
  jpx_set_codeblock_coeffs(&context->allocator, codeblock, _Take(cb_coeffs), cb_alloc_n);
  state = jpx_alloc_n_u8(&context->allocator, coeff_count);
  style = codeblock->style;
  vsc = (style & NPDF_JPX_CBLK_VSC) != 0;
  segmented = (style & (NPDF_JPX_CBLK_BYPASS | NPDF_JPX_CBLK_TERMALL)) != 0 &&
              codeblock->piece_segments && codeblock->pass_length_count > 0;
  if (segmented) {
    seg_count = jpx_pass_segment(style, codeblock->num_passes - 1) + 1;
  }
  seg_off = jpx_alloc_n_size(&context->allocator, (size_t)seg_count);
  seg_len = jpx_alloc_n_size(&context->allocator, (size_t)seg_count);
  if (!codeblock->coeffs || !state || !seg_off || !seg_len) {
    jpx_free(&context->allocator, state);
    jpx_free(&context->allocator, seg_off);
    jpx_free(&context->allocator, seg_len);
    jpx_free(&context->allocator, _Take(codeblock->coeffs));
    jpx_set_codeblock_coeffs(&context->allocator, codeblock, NULL, 0);
    return 0;
  }
  int32_t* __bidi_indexable coeffs = jpx_i32_view(codeblock->coeffs, coeff_count);
  uint8_t* __bidi_indexable st = jpx_u8_view(state, coeff_count);
  size_t* __bidi_indexable offs = jpx_size_view(seg_off, (size_t)seg_count);
  size_t* __bidi_indexable lens = jpx_size_view(seg_len, (size_t)seg_count);
  jpx_memset(coeffs, 0, sizeof(int32_t) * coeff_count);
  jpx_memset(st, 0, coeff_count);
  jpx_memset(offs, 0, sizeof(size_t) * (size_t)seg_count);
  jpx_memset(lens, 0, sizeof(size_t) * (size_t)seg_count);

  /* Segment byte ranges: pieces are appended in pass order, so each
   * segment's pieces are contiguous in the code-block data. */
  if (segmented) {
    size_t off = 0;
    size_t i;
    int last = -1;
    int* __bidi_indexable segs =
        jpx_i32_view(codeblock->piece_segments, codeblock->pass_length_capacity);
    int* __bidi_indexable plens =
        jpx_i32_view(codeblock->pass_lengths, codeblock->pass_length_capacity);
    for (i = 0; i < codeblock->pass_length_count; ++i) {
      int seg = segs[i];
      size_t len = plens[i] > 0 ? (size_t)plens[i] : 0u;
      if (seg >= 0 && seg < seg_count) {
        if (seg != last) {
          offs[seg] = off;
          last = seg;
        }
        lens[seg] += len;
      }
      off += len;
    }
  } else {
    lens[0] = codeblock->data_size;
  }

  jpx_zero_mq_decoder(&mq, 0, sizeof(mq));
  npdf_jpx_mq_decoder_reset(&mq);
  /* Planes run Mb-1 .. 0 (Mb = G + eps_b - 1); the first coded plane is
   * Mb - 1 - zero_bit_planes. */
  num_bit_planes = (int)bit_depth + (int)num_guard_bits - 1;
  current_bit_plane = num_bit_planes - 1 - codeblock->zero_bit_planes;
  for (pass_idx = 0; pass_idx < codeblock->num_passes && current_bit_plane >= 0; ++pass_idx) {
    int seg = segmented ? jpx_pass_segment(style, pass_idx) : 0;
    int raw = (style & NPDF_JPX_CBLK_BYPASS) && pass_idx >= 10 && pass_type != 2;
    if (seg != cur_seg) {
      const uint8_t* seg_data = NULL;
      size_t seg_size = 0;
      if (seg < seg_count && offs[seg] <= codeblock->data_size &&
          lens[seg] <= codeblock->data_size - offs[seg]) {
        seg_data = jpx_cb_data(codeblock) + offs[seg];
        seg_size = lens[seg];
      }
      if (raw) {
        jpx_raw_start(&mq, seg_data, seg_size);
      } else {
        jpx_mq_start(&mq, seg_data, seg_size);
      }
      cur_seg = seg;
    }
    if (pass_type == 0) {
      jpx_significance_propagation_pass(&mq, coeffs, st, codeblock->width,
                                        codeblock->height, current_bit_plane, subband_type,
                                        raw, vsc);
    } else if (pass_type == 1) {
      jpx_magnitude_refinement_pass(&mq, coeffs, st, codeblock->width,
                                    codeblock->height, current_bit_plane, raw, vsc);
    } else {
      jpx_cleanup_pass(&mq, coeffs, st, codeblock->width, codeblock->height,
                       current_bit_plane, subband_type, vsc);
      if (style & NPDF_JPX_CBLK_SEGSYM) {
        /* Segmentation symbol 1010 in the uniform context (D.5). */
        (void)npdf_jpx_mq_decode(&mq, 18);
        (void)npdf_jpx_mq_decode(&mq, 18);
        (void)npdf_jpx_mq_decode(&mq, 18);
        (void)npdf_jpx_mq_decode(&mq, 18);
      }
    }
    if (style & NPDF_JPX_CBLK_RESET) {
      npdf_jpx_mq_decoder_reset(&mq);
    }
    if (++pass_type > 2) {
      pass_type = 0;
      current_bit_plane--;
    }
  }

  jpx_free(&context->allocator, state);
  jpx_free(&context->allocator, seg_off);
  jpx_free(&context->allocator, seg_len);
  return 1;
}

void npdf_jpx_tile_component_init(npdf_jpx_tile_component* tile_component) {
  if (!tile_component) {
    return;
  }
  jpx_memset(tile_component, 0, sizeof(*tile_component));
}

void npdf_jpx_tile_component_destroy(
    npdf_codec_ctx* context,
    npdf_jpx_tile_component* tile_component) {
  size_t r;
  if (!context || !tile_component) {
    return;
  }
  npdf_jpx_res_level* __bidi_indexable rls =
      jpx_view_res_level(tile_component->res_levels, tile_component->res_level_count);
  for (r = 0; r < tile_component->res_level_count; ++r) {
    size_t s;
    npdf_jpx_res_level* res = &rls[r];
    npdf_jpx_subband* __bidi_indexable sbs =
        jpx_view_subband(res->subbands, res->subband_count);
    for (s = 0; s < res->subband_count; ++s) {
      size_t c;
      npdf_jpx_subband* subband = &sbs[s];
      npdf_jpx_codeblock* __bidi_indexable cbs =
          jpx_view_codeblock(subband->codeblocks, subband->codeblock_count);
      for (c = 0; c < subband->codeblock_count; ++c) {
        npdf_jpx_codeblock_destroy(context, &cbs[c]);
      }
      jpx_free_codeblock(&context->allocator, _Take(subband->codeblocks));
      npdf_jpx_tag_tree* __bidi_indexable incl =
          jpx_view_tag_tree(subband->incl_trees, subband->prec_tree_count);
      npdf_jpx_tag_tree* __bidi_indexable zbp =
          jpx_view_tag_tree(subband->zbp_trees, subband->prec_tree_count);
      for (c = 0; c < subband->prec_tree_count; ++c) {
        if (subband->incl_trees) npdf_jpx_tag_tree_destroy(context, &incl[c]);
        if (subband->zbp_trees) npdf_jpx_tag_tree_destroy(context, &zbp[c]);
      }
      jpx_free_tag_tree(&context->allocator, _Take(subband->incl_trees));
      jpx_free_tag_tree(&context->allocator, _Take(subband->zbp_trees));
    }
    jpx_free_subband(&context->allocator, _Take(res->subbands));
  }
  jpx_free_res_level(&context->allocator, _Take(tile_component->res_levels));
  jpx_free(&context->allocator, _Take(tile_component->coeffs));
  npdf_jpx_tile_component_init(tile_component);
}

static int jpx_subband_alloc_codeblocks(
    npdf_codec_ctx* context,
    npdf_jpx_subband* subband,
    int codeblock_width,
    int codeblock_height) {
  int cby;
  if (!context || !subband || subband->width <= 0 || subband->height <= 0 ||
      codeblock_width <= 0 || codeblock_height <= 0) {
    return 1;
  }
  subband->num_xcb = npdf_jpx_ceildiv_i32(subband->width, codeblock_width);
  subband->num_ycb = npdf_jpx_ceildiv_i32(subband->height, codeblock_height);
  size_t cb_count = (size_t)subband->num_xcb * (size_t)subband->num_ycb;
  size_t cb_cap = 0;
  npdf_jpx_codeblock* _Nullable blocks =
      jpx_alloc_codeblock(&context->allocator, cb_count, &cb_cap);
  jpx_set_subband_codeblocks(subband, _Take(blocks), cb_cap);
  if (!subband->codeblocks) {
    return 0;
  }
  npdf_jpx_codeblock* __bidi_indexable cbs =
      jpx_view_codeblock(subband->codeblocks, cb_count);
  for (cby = 0; cby < subband->num_ycb; ++cby) {
    int cbx;
    for (cbx = 0; cbx < subband->num_xcb; ++cbx) {
      npdf_jpx_codeblock* block =
          &cbs[(size_t)cby * (size_t)subband->num_xcb + (size_t)cbx];
      npdf_jpx_codeblock_init(block);
      block->x0 = cbx * codeblock_width;
      block->y0 = cby * codeblock_height;
      block->width = codeblock_width < subband->width - block->x0
                         ? codeblock_width
                         : subband->width - block->x0;
      block->height = codeblock_height < subband->height - block->y0
                          ? codeblock_height
                          : subband->height - block->y0;
    }
  }
  return 1;
}

static int jpx_log2_exact(int value) {
  int bits = 0;
  while (value > 1) {
    value >>= 1;
    bits++;
  }
  return bits;
}

/* Allocate a subband's code-blocks and its per-precinct tag trees. The
 * code-block size is clamped to the precinct size seen by the subband
 * (T.800 B.7): PPx at r = 0, PPx - 1 at r > 0. */
static int jpx_subband_setup(
    npdf_codec_ctx* context,
    npdf_jpx_subband* subband,
    const npdf_jpx_res_level* res,
    int r,
    int cb_log_w,
    int cb_log_h) {
  int ppx = jpx_log2_exact(res->precinct_width) - (r > 0 ? 1 : 0);
  int ppy = jpx_log2_exact(res->precinct_height) - (r > 0 ? 1 : 0);
  int log_w = cb_log_w < ppx ? cb_log_w : ppx;
  int log_h = cb_log_h < ppy ? cb_log_h : ppy;
  size_t prec_count;
  size_t p;
  if (log_w < 0) log_w = 0;
  if (log_h < 0) log_h = 0;
  if (!jpx_subband_alloc_codeblocks(context, subband, 1 << log_w, 1 << log_h)) {
    return 0;
  }
  subband->prec_xcb = 1 << (ppx - log_w > 0 ? ppx - log_w : 0);
  subband->prec_ycb = 1 << (ppy - log_h > 0 ? ppy - log_h : 0);
  if (res->num_precincts_x <= 0 || res->num_precincts_y <= 0) {
    return 1;
  }
  prec_count = (size_t)res->num_precincts_x * (size_t)res->num_precincts_y;
  size_t incl_cap = 0, zbp_cap = 0;
  npdf_jpx_tag_tree* _Nullable incl =
      jpx_alloc_tag_tree(&context->allocator, prec_count, &incl_cap);
  npdf_jpx_tag_tree* _Nullable zbp =
      jpx_alloc_tag_tree(&context->allocator, prec_count, &zbp_cap);
  jpx_set_subband_trees(subband, _Take(incl), _Take(zbp), prec_count);
  if (subband->incl_trees)
    jpx_zero_tag_tree(subband->incl_trees, 0,
                      sizeof(npdf_jpx_tag_tree) * prec_count);
  if (subband->zbp_trees)
    jpx_zero_tag_tree(subband->zbp_trees, 0,
                      sizeof(npdf_jpx_tag_tree) * prec_count);
  if (!subband->incl_trees || !subband->zbp_trees) {
    return 0;
  }
  for (p = 0; p < prec_count; ++p) {
    int px = (int)(p % (size_t)res->num_precincts_x);
    int py = (int)(p / (size_t)res->num_precincts_x);
    int cx0 = px * subband->prec_xcb;
    int cy0 = py * subband->prec_ycb;
    int cx1 = cx0 + subband->prec_xcb < subband->num_xcb ? cx0 + subband->prec_xcb
                                                           : subband->num_xcb;
    int cy1 = cy0 + subband->prec_ycb < subband->num_ycb ? cy0 + subband->prec_ycb
                                                           : subband->num_ycb;
    if (cx1 > cx0 && cy1 > cy0 &&
        (!npdf_jpx_tag_tree_build(context, &subband->incl_trees[p], cx1 - cx0, cy1 - cy0) ||
         !npdf_jpx_tag_tree_build(context, &subband->zbp_trees[p], cx1 - cx0, cy1 - cy0))) {
      return 0;
    }
  }
  return 1;
}

__unsafe int npdf_jpx_build_tile_component(
    npdf_codec_ctx* context,
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_cod_params* cod,
    int tile_x0,
    int tile_y0,
    int tile_x1,
    int tile_y1) {
  int num_levels;
  int cb_log_w;
  int cb_log_h;
  int r;
  if (!context || !tile_component || !cod || tile_x1 <= tile_x0 || tile_y1 <= tile_y0 ||
      /* Resolution divisors are positive signed ints. Code-block exponents
       * are stored minus two, with at most 4096 samples per block. */
      cod->num_decomp_levels > 30 || cod->codeblock_width + cod->codeblock_height > 8) {
    return 0;
  }
  npdf_jpx_tile_component_destroy(context, tile_component);
  num_levels = (int)cod->num_decomp_levels;
  cb_log_w = (int)cod->codeblock_width + 2;
  cb_log_h = (int)cod->codeblock_height + 2;
  tile_component->x0 = tile_x0;
  tile_component->y0 = tile_y0;
  tile_component->width = tile_x1 - tile_x0;
  tile_component->height = tile_y1 - tile_y0;
  size_t coeff_count = (size_t)tile_component->width * (size_t)tile_component->height;
  size_t rl_cap = 0;
  int32_t* _Nullable coeffs = jpx_alloc_n_i32(&context->allocator, coeff_count);
  size_t tc_alloc_n = coeffs ? coeff_count : 0;
  jpx_set_tc_coeffs(&context->allocator, tile_component, _Take(coeffs), tc_alloc_n);
  npdf_jpx_res_level* rls = jpx_alloc_res_level(
      &context->allocator, (size_t)num_levels + 1u, &rl_cap);
  jpx_set_tc_res_levels(tile_component, rls, rl_cap);
  if (!tile_component->coeffs || !tile_component->res_levels) {
    npdf_jpx_tile_component_destroy(context, tile_component);
    return 0;
  }
  jpx_memset(tile_component->coeffs, 0, sizeof(int32_t) * tile_component->coeff_count);
  jpx_zero_res_level(tile_component->res_levels, 0,
                     sizeof(npdf_jpx_res_level) * tile_component->res_level_count);

  for (r = 0; r <= num_levels; ++r) {
    int div = 1 << (num_levels - r);
    npdf_jpx_res_level* res = &tile_component->res_levels[r];
    res->level = r;
    res->width = npdf_jpx_ceildiv_i32(tile_component->width, div);
    res->height = npdf_jpx_ceildiv_i32(tile_component->height, div);
    res->x0 = npdf_jpx_ceildiv_i32(tile_x0, div);
    res->y0 = npdf_jpx_ceildiv_i32(tile_y0, div);
    if (cod->precinct_sizes && (size_t)r < cod->precinct_size_count) {
      uint8_t ps = cod->precinct_sizes[r];
      res->precinct_width = 1 << (ps & 0x0f);
      res->precinct_height = 1 << ((ps >> 4) & 0x0f);
    } else {
      res->precinct_width = 1 << 15;
      res->precinct_height = 1 << 15;
    }
    if (res->width > 0 && res->height > 0) {
      res->num_precincts_x = npdf_jpx_ceildiv_i32(res->width, res->precinct_width);
      res->num_precincts_y = npdf_jpx_ceildiv_i32(res->height, res->precinct_height);
    }
    size_t sb_cap = 0;
    npdf_jpx_subband* sbs = jpx_alloc_subband(&context->allocator, r == 0 ? 1u : 3u, &sb_cap);
    jpx_set_res_subbands(res, sbs, sb_cap);
    if (!res->subbands) {
      npdf_jpx_tile_component_destroy(context, tile_component);
      return 0;
    }
    jpx_zero_subband(res->subbands, 0, sizeof(npdf_jpx_subband) * res->subband_count);
    if (r == 0) {
      npdf_jpx_subband* sb = &res->subbands[0];
      sb->type = NPDF_JPX_SUBBAND_LL;
      sb->res_level = 0;
      sb->band_index = 0;
      sb->x0 = res->x0;
      sb->y0 = res->y0;
      sb->width = res->width;
      sb->height = res->height;
      if (!jpx_subband_setup(context, sb, res, r, cb_log_w, cb_log_h)) {
        npdf_jpx_tile_component_destroy(context, tile_component);
        return 0;
      }
    } else {
      int prev_div = 1 << (num_levels - r + 1);
      int ll_w = npdf_jpx_ceildiv_i32(tile_component->width, prev_div);
      int ll_h = npdf_jpx_ceildiv_i32(tile_component->height, prev_div);
      size_t b;
      for (b = 0; b < 3u; ++b) {
        npdf_jpx_subband* sb = &res->subbands[b];
        sb->type = b == 0 ? NPDF_JPX_SUBBAND_HL
                          : (b == 1 ? NPDF_JPX_SUBBAND_LH : NPDF_JPX_SUBBAND_HH);
        sb->res_level = r;
        sb->band_index = 1 + (r - 1) * 3 + (int)b;
        if (b == 0) {
          sb->width = res->width - ll_w;
          sb->height = ll_h;
        } else if (b == 1) {
          sb->width = ll_w;
          sb->height = res->height - ll_h;
        } else {
          sb->width = res->width - ll_w;
          sb->height = res->height - ll_h;
        }
        if (sb->width < 0) {
          sb->width = 0;
        }
        if (sb->height < 0) {
          sb->height = 0;
        }
        if (!jpx_subband_setup(context, sb, res, r, cb_log_w, cb_log_h)) {
          npdf_jpx_tile_component_destroy(context, tile_component);
          return 0;
        }
      }
    }
  }
  return 1;
}

int npdf_jpx_parse_tile_part_header(
    const uint8_t* codestream,
    size_t codestream_size,
    size_t offset,
    npdf_jpx_tile_part_header* out_header,
    size_t* out_data_offset,
    size_t* out_data_size) {
  uint16_t marker;
  uint16_t lsot;
  uint32_t psot;
  size_t data_offset;
  size_t data_size = 0;
  size_t marker_offset;
  if (!codestream || !out_header || offset + 12u > codestream_size) {
    return 0;
  }
  const uint8_t* __bidi_indexable cs = npdf_bytes_view(codestream, codestream_size);
  marker = npdf_jpx_read_be16_at(cs + offset);
  if (marker != NPDF_JPX_SOT) {
    return 0;
  }
  lsot = npdf_jpx_read_be16_at(cs + offset + 2u);
  if (lsot < 10u || offset + 2u + (size_t)lsot > codestream_size) {
    return 0;
  }
  psot = npdf_jpx_read_be32_at(cs + offset + 6u);
  jpx_memset(out_header, 0, sizeof(*out_header));
  out_header->tile_index = npdf_jpx_read_be16_at(cs + offset + 4u);
  out_header->tile_part_length = psot;
  out_header->tile_part_index = cs[offset + 10u];
  out_header->num_tile_parts = cs[offset + 11u];
  data_offset = offset + 2u + (size_t)lsot;
  marker_offset = data_offset;
  while (marker_offset + 2u <= codestream_size) {
    uint16_t marker_value = npdf_jpx_read_be16_at(cs + marker_offset);
    if (marker_value == NPDF_JPX_SOD) {
      data_offset = marker_offset + 2u;
      break;
    }
    if (marker_value == NPDF_JPX_EOC || marker_value == NPDF_JPX_SOT) {
      break;
    }
    if ((marker_value & 0xff00u) != 0xff00u) {
      break;
    }
    if (!npdf_jpx_marker_has_segment_length(marker_value)) {
      return 0;
    }
    if (marker_offset + 4u > codestream_size) {
      return 0;
    }
    {
      uint16_t marker_length = npdf_jpx_read_be16_at(cs + marker_offset + 2u);
      if (marker_length < 2u ||
          marker_offset + 2u + (size_t)marker_length > codestream_size) {
        return 0;
      }
      marker_offset += 2u + (size_t)marker_length;
    }
  }
  if (psot == 0u) {
    data_size = data_offset <= codestream_size ? codestream_size - data_offset : 0u;
    {
      size_t scan = data_offset;
      while (scan + 1u < codestream_size) {
        uint16_t scan_marker = npdf_jpx_read_be16_at(cs + scan);
        if (scan_marker == NPDF_JPX_EOC || scan_marker == NPDF_JPX_SOT) {
          data_size = scan - data_offset;
          break;
        }
        ++scan;
      }
    }
  } else if ((size_t)psot >= data_offset - offset &&
             offset + (size_t)psot <= codestream_size) {
    data_size = (size_t)psot - (data_offset - offset);
  } else if (psot != 0u) {
    return 0;
  }
  if (out_data_offset) {
    *out_data_offset = data_offset;
  }
  if (out_data_size) {
    *out_data_size = data_size;
  }
  return 1;
}

int npdf_jpx_parse_tile_part_markers(
    npdf_codec_ctx* context,
    const uint8_t* codestream,
    size_t codestream_size,
    size_t offset,
    npdf_jpx_header* header) {
  uint16_t marker;
  uint16_t lsot;
  size_t marker_offset;
  if (!context || !codestream || !header || offset + 12u > codestream_size) {
    return 0;
  }
  const uint8_t* __bidi_indexable cs = npdf_bytes_view(codestream, codestream_size);
  marker = npdf_jpx_read_be16_at(cs + offset);
  if (marker != NPDF_JPX_SOT) {
    return 0;
  }
  lsot = npdf_jpx_read_be16_at(cs + offset + 2u);
  if (lsot < 10u || offset + 2u + (size_t)lsot > codestream_size) {
    return 0;
  }
  marker_offset = offset + 2u + (size_t)lsot;
  while (marker_offset + 2u <= codestream_size) {
    uint16_t marker_value = npdf_jpx_read_be16_at(cs + marker_offset);
    uint16_t marker_length;
    npdf_jpx_bit_reader reader;
    if (marker_value == NPDF_JPX_SOD) {
      return 1;
    }
    if (marker_value == NPDF_JPX_EOC || marker_value == NPDF_JPX_SOT) {
      return 1;
    }
    if ((marker_value & 0xff00u) != 0xff00u) {
      return 1;
    }
    if (!npdf_jpx_marker_has_segment_length(marker_value) ||
        marker_offset + 4u > codestream_size) {
      return 0;
    }
    marker_length = npdf_jpx_read_be16_at(cs + marker_offset + 2u);
    if (marker_length < 2u ||
        marker_offset + 2u + (size_t)marker_length > codestream_size) {
      return 0;
    }
    npdf_jpx_bit_reader_init(
        &reader, cs + marker_offset + 4u, (size_t)marker_length - 2u);
    switch (marker_value) {
      case NPDF_JPX_COD:
        if (!npdf_jpx_parse_cod(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_COC:
        if (!npdf_jpx_parse_coc(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_QCD:
        if (!npdf_jpx_parse_qcd(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_QCC:
        if (!npdf_jpx_parse_qcc(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_RGN:
        if (!npdf_jpx_parse_rgn(&reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_POC:
        if (!npdf_jpx_parse_poc(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_COM:
        if (!npdf_jpx_parse_com(context, &reader, marker_length, header)) {
          return 0;
        }
        break;
      case NPDF_JPX_PPT:
        JPX_PARSE_INDEXED(context, &reader, marker_length, header->ppt_markers,
                          header->ppt_marker_count);
        break;
      case NPDF_JPX_PLT:
        JPX_PARSE_PLM(context, &reader, marker_length, header->plt_markers,
                      header->plt_marker_count);
        break;
      default:
        break;
    }
    marker_offset += 2u + (size_t)marker_length;
  }
  return 1;
}

int npdf_jpx_parse_packet_simple(
    npdf_codec_ctx* context,
    const uint8_t* __counted_by(size) data,
    size_t size,
    size_t* offset,
    const npdf_jpx_cod_params* cod,
    npdf_jpx_subband* __counted_by(subband_count) subbands,
    size_t subband_count) {
  npdf_jpx_packet_header_reader reader;
  size_t si;
  if (!context || !data || !offset || !cod || !subbands || *offset >= size) {
    return 0;
  }
  for (si = 0; si < subband_count; ++si) {
    npdf_jpx_subband* subband = &subbands[si];
    npdf_jpx_codeblock* __bidi_indexable cbs =
        jpx_view_codeblock(subband->codeblocks, subband->codeblock_count);
    if (!cbs) return 0;
    size_t cbi;
    for (cbi = 0; cbi < subband->codeblock_count; ++cbi) {
      npdf_jpx_codeblock* block = &cbs[cbi];
      block->packet_included = 0u;
      block->packet_pass_length_start = block->pass_length_count;
    }
  }
  if (cod->use_sop && *offset + 6u <= size &&
      data[*offset] == 0xffu && data[*offset + 1u] == 0x91u) {
    *offset += 6u;
  }

  jpx_packet_header_reader_init(&reader, data, size, *offset);
  if (!jpx_packet_header_read_bit(&reader)) {
    if (reader.overflow) {
      return 0;
    }
    jpx_packet_header_align(&reader);
    *offset = reader.pos;
    if (cod->use_eph && *offset + 2u <= size &&
        data[*offset] == 0xffu && data[*offset + 1u] == 0x92u) {
      *offset += 2u;
    }
    return 1;
  }

  for (si = 0; si < subband_count; ++si) {
    npdf_jpx_subband* subband = &subbands[si];
    npdf_jpx_codeblock* __bidi_indexable cbs =
        jpx_view_codeblock(subband->codeblocks, subband->codeblock_count);
    if (!cbs) return 0;
    size_t cbi;
    for (cbi = 0; cbi < subband->codeblock_count; ++cbi) {
      npdf_jpx_codeblock* block = &cbs[cbi];
      int include_bit;
      int num_new_passes = 0;
      int first_bit;
      int delta_len_bits = 0;
      int data_length;

      if (!block->included) {
        include_bit = jpx_packet_header_read_bit(&reader);
        if (!include_bit) {
          continue;
        }
        block->included = 1;
        block->zero_bit_planes = 0;
        while (!jpx_packet_header_read_bit(&reader)) {
          block->zero_bit_planes++;
          if (block->zero_bit_planes > 30) {
            break;
          }
        }
      } else {
        include_bit = jpx_packet_header_read_bit(&reader);
        if (!include_bit) {
          continue;
        }
      }

      first_bit = jpx_packet_header_read_bit(&reader);
      if (first_bit == 0) {
        num_new_passes = 1;
      } else {
        int second_bit = jpx_packet_header_read_bit(&reader);
        if (second_bit == 0) {
          num_new_passes = 2;
        } else {
          int value = jpx_packet_header_read_bits(&reader, 2);
          if (value < 3) {
            num_new_passes = 3 + value;
          } else {
            value = jpx_packet_header_read_bits(&reader, 5);
            num_new_passes = value < 31 ? 6 + value
                                        : 37 + jpx_packet_header_read_bits(&reader, 7);
          }
        }
      }
      while (jpx_packet_header_read_bit(&reader)) {
        delta_len_bits++;
        if (delta_len_bits > 10) {
          break;
        }
      }
      block->num_len_bits += delta_len_bits;
      /* T.800 B.10.7.1: Lblock + floor(log2(passes added)) length bits. */
      data_length = jpx_packet_header_read_bits(
          &reader, block->num_len_bits + jpx_floor_log2(num_new_passes));
      if (!jpx_codeblock_add_pass_length(context, block, data_length, 0)) {
        return 0;
      }
      block->packet_included = 1u;
      block->num_passes += num_new_passes;
    }
  }

  if (reader.overflow) {
    return 0;
  }
  jpx_packet_header_align(&reader);
  *offset = reader.pos;
  if (cod->use_eph && *offset + 2u <= size &&
      data[*offset] == 0xffu && data[*offset + 1u] == 0x92u) {
    *offset += 2u;
  }

  for (si = 0; si < subband_count; ++si) {
    npdf_jpx_subband* subband = &subbands[si];
    npdf_jpx_codeblock* __bidi_indexable cbs =
        jpx_view_codeblock(subband->codeblocks, subband->codeblock_count);
    if (!cbs) return 0;
    size_t cbi;
    for (cbi = 0; cbi < subband->codeblock_count; ++cbi) {
      npdf_jpx_codeblock* block = &cbs[cbi];
      size_t length_index;
      if (!block->packet_included ||
          block->packet_pass_length_start >= block->pass_length_count) {
        continue;
      }
      int* __bidi_indexable plens =
          jpx_i32_view(block->pass_lengths, block->pass_length_capacity);
      if (!plens) return 0;
      for (length_index = block->packet_pass_length_start;
           length_index < block->pass_length_count;
           ++length_index) {
        int length = plens[length_index];
        if (length <= 0) {
          continue;
        }
        if (*offset >= size) {
          return 0;
        }
        if ((size_t)length > size - *offset) {
          return 0;
        }
        if (!jpx_codeblock_append_data(context, block, data + *offset, (size_t)length)) {
          return 0;
        }
        *offset += (size_t)length;
        plens = jpx_i32_view(block->pass_lengths, block->pass_length_capacity);
      }
    }
  }
  return 1;
}

static void jpx_subband_offset(
    const npdf_jpx_tile_component* tile_component,
    const npdf_jpx_subband* subband,
    uint8_t num_decomp_levels,
    int* out_x,
    int* out_y) {
  int offset_x = 0;
  int offset_y = 0;
  if (tile_component && subband && subband->res_level > 0) {
    int div = 1 << ((int)num_decomp_levels - subband->res_level + 1);
    int ll_w = npdf_jpx_ceildiv_i32(tile_component->width, div);
    int ll_h = npdf_jpx_ceildiv_i32(tile_component->height, div);
    if (subband->type == NPDF_JPX_SUBBAND_HL) {
      offset_x = ll_w;
    } else if (subband->type == NPDF_JPX_SUBBAND_LH) {
      offset_y = ll_h;
    } else if (subband->type == NPDF_JPX_SUBBAND_HH) {
      offset_x = ll_w;
      offset_y = ll_h;
    }
  }
  if (out_x) {
    *out_x = offset_x;
  }
  if (out_y) {
    *out_y = offset_y;
  }
}

int npdf_jpx_place_codeblock_coeffs(
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_subband* subband,
    const npdf_jpx_codeblock* codeblock,
    uint8_t num_decomp_levels) {
  int offset_x = 0;
  int offset_y = 0;
  int y;
  if (!tile_component || !subband || !codeblock || !tile_component->coeffs ||
      !codeblock->coeffs) {
    return 0;
  }
  jpx_subband_offset(tile_component, subband, num_decomp_levels, &offset_x, &offset_y);
  for (y = 0; y < codeblock->height; ++y) {
    int x;
    for (x = 0; x < codeblock->width; ++x) {
      int dst_x = offset_x + codeblock->x0 + x;
      int dst_y = offset_y + codeblock->y0 + y;
      if (dst_x >= 0 && dst_y >= 0 && dst_x < tile_component->width &&
          dst_y < tile_component->height) {
        tile_component->coeffs[(size_t)dst_y * (size_t)tile_component->width + (size_t)dst_x] =
            codeblock->coeffs[(size_t)y * (size_t)codeblock->width + (size_t)x];
      }
    }
  }
  return 1;
}

static int32_t jpx_round_float_to_i32(float value) {
  return (int32_t)(value >= 0.0f ? value + 0.5f : value - 0.5f);
}

static float jpx_pow2_i32(int exponent) {
  float value = 1.0f;
  if (exponent >= 0) {
    while (exponent-- > 0) {
      value *= 2.0f;
    }
  } else {
    while (exponent++ < 0) {
      value *= 0.5f;
    }
  }
  return value;
}

/* Quantization exponent eps_b of a subband (T.800 E.1); derived style
 * (1) scales the single signalled exponent by decomposition level. */
static int jpx_band_exponent(const npdf_jpx_qcd_params* qcd,
                             const npdf_jpx_subband* subband,
                             uint8_t num_decomp_levels, int* out_mantissa) {
  if (out_mantissa) *out_mantissa = 0;
  if (!qcd || !subband || qcd->step_size_count == 0) return -1;
  const npdf_jpx_qcd_step_size* __bidi_indexable steps =
      jpx_view_qcd_step(qcd->step_sizes, qcd->step_size_count);
  if (!steps) return -1;
  if (qcd->quant_style == 1) {
    int n_b = subband->res_level == 0
                  ? (int)num_decomp_levels
                  : (int)num_decomp_levels - subband->res_level + 1;
    if (out_mantissa) *out_mantissa = steps[0].mantissa;
    return (int)steps[0].exponent - (int)num_decomp_levels + n_b;
  }
  if (subband->band_index < 0 ||
      (size_t)subband->band_index >= qcd->step_size_count) {
    return -1;
  }
  if (out_mantissa) *out_mantissa = steps[subband->band_index].mantissa;
  return steps[subband->band_index].exponent;
}

static int jpx_band_gain(const npdf_jpx_subband* subband) {
  if (subband->type == NPDF_JPX_SUBBAND_LL) return 0;
  if (subband->type == NPDF_JPX_SUBBAND_HH) return 2;
  return 1;
}

void npdf_jpx_dequantize_subband(
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_subband* subband,
    const npdf_jpx_qcd_params* qcd,
    uint8_t bit_depth,
    uint8_t num_decomp_levels) {
  int offset_x = 0;
  int offset_y = 0;
  float step_size;
  int exponent;
  int mantissa;
  int y;
  if (!tile_component || !subband || !qcd || !tile_component->coeffs ||
      qcd->quant_style == 0) {
    return;
  }
  exponent = jpx_band_exponent(qcd, subband, num_decomp_levels, &mantissa);
  if (exponent < 0) {
    return;
  }
  /* Tier-1 values are doubled (see JPX_SIG_MAGNITUDE), so the step is
   * Delta_b / 2; keep NPDF_JPX_FIXED_FRAC fractional bits for the float
   * 9/7 synthesis (undone in npdf_jpx_reconstruct_pixels). */
  step_size = (1.0f + (float)mantissa / 2048.0f) *
              jpx_pow2_i32((int)bit_depth + jpx_band_gain(subband) - exponent - 1 +
                           NPDF_JPX_FIXED_FRAC);
  jpx_subband_offset(tile_component, subband, num_decomp_levels, &offset_x, &offset_y);
  for (y = 0; y < subband->height; ++y) {
    int x;
    for (x = 0; x < subband->width; ++x) {
      int dst_x = offset_x + x;
      int dst_y = offset_y + y;
      if (dst_x >= 0 && dst_y >= 0 && dst_x < tile_component->width &&
          dst_y < tile_component->height) {
        size_t idx = (size_t)dst_y * (size_t)tile_component->width + (size_t)dst_x;
        tile_component->coeffs[idx] =
            jpx_round_float_to_i32((float)tile_component->coeffs[idx] * step_size);
      }
    }
  }
}

static int jpx_subband_decode_type(const npdf_jpx_subband* subband) {
  if (!subband) {
    return 2;
  }
  if (subband->type == NPDF_JPX_SUBBAND_LL || subband->type == NPDF_JPX_SUBBAND_LH) {
    return 0;
  }
  if (subband->type == NPDF_JPX_SUBBAND_HL) {
    return 1;
  }
  return 2;
}

__unsafe static int jpx_decode_tile_component_codeblocks(
    npdf_codec_ctx* context,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* tile_component,
    size_t component_index) {
  size_t ri;
  uint8_t bit_depth = 8;
  const npdf_jpx_cod_params* cod = &header->cod;
  const npdf_jpx_qcd_params* qcd = &header->qcd;
  if (header->siz.components && component_index < header->siz.num_components) {
    bit_depth = header->siz.components[component_index].bit_depth;
  }
  if (header->has_component_cod && header->component_cod &&
      component_index < header->siz.num_components &&
      jpx_view_u8(header->has_component_cod, header->siz.num_components)[component_index]) {
    cod = &jpx_view_cod(header->component_cod, header->siz.num_components)[component_index];
  }
  if (header->has_component_qcd && header->component_qcd &&
      component_index < header->siz.num_components &&
      jpx_view_u8(header->has_component_qcd, header->siz.num_components)[component_index]) {
    qcd = &jpx_view_qcd(header->component_qcd, header->siz.num_components)[component_index];
  }
  npdf_jpx_res_level* __bidi_indexable rls =
      jpx_view_res_level(tile_component->res_levels, tile_component->res_level_count);
  if (!rls) return 0;
  for (ri = 0; ri < tile_component->res_level_count; ++ri) {
    npdf_jpx_res_level* res = &rls[ri];
    npdf_jpx_subband* __bidi_indexable sbs =
        jpx_view_subband(res->subbands, res->subband_count);
    if (!sbs) return 0;
    size_t si;
    for (si = 0; si < res->subband_count; ++si) {
      npdf_jpx_subband* subband = &sbs[si];
      npdf_jpx_codeblock* __bidi_indexable cbs =
          jpx_view_codeblock(subband->codeblocks, subband->codeblock_count);
      if (!cbs) return 0;
      size_t cbi;
      int subband_type = jpx_subband_decode_type(subband);
      int band_exponent = jpx_band_exponent(qcd, subband, cod->num_decomp_levels, NULL);
      /* npdf_jpx_decode_codeblock uses Mb = arg + G - 1, so pass eps_b. */
      uint8_t magnitude_base =
          band_exponent >= 0 && band_exponent < 64 ? (uint8_t)band_exponent : bit_depth;
      for (cbi = 0; cbi < subband->codeblock_count; ++cbi) {
        npdf_jpx_codeblock* block = &cbs[cbi];
        if (!block->included || !block->data || block->data_size == 0) {
          continue;
        }
        if (!npdf_jpx_decode_codeblock(
                context, block, magnitude_base, qcd->num_guard_bits, subband_type)) {
          return 0;
        }
        if (cod->wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3 || qcd->quant_style == 0) {
          int32_t* __bidi_indexable bcoeffs =
              jpx_i32_view(block->coeffs, block->coeff_count);
          if (!bcoeffs) return 0;
          size_t k;
          for (k = 0; k < block->coeff_count; ++k) {
            int32_t v = bcoeffs[k];
            bcoeffs[k] = v < 0 ? -((-v) >> 1) : v >> 1;
          }
        }
        if (!npdf_jpx_place_codeblock_coeffs(
                tile_component, subband, block, cod->num_decomp_levels)) {
          return 0;
        }
      }
      npdf_jpx_dequantize_subband(
          tile_component, subband, qcd, bit_depth, cod->num_decomp_levels);
    }
  }
  return 1;
}

/* Raw-bit tag-tree decode (T.800 B.10.2). Nodes keep a running lower bound
 * in `value` until a 1-bit makes them `known`. Returns 1 when the leaf value
 * is known to be < threshold. */
static int jpx_tag_tree_decode_raw(npdf_jpx_tag_tree* tree,
                                   npdf_jpx_packet_header_reader* reader,
                                   int x, int y, int threshold) {
  int low = 0;
  size_t level_index = tree->level_count;
  npdf_jpx_tag_tree_node* node = NULL;
  if (tree->level_count == 0 || x < 0 || y < 0 || x >= tree->width || y >= tree->height) {
    return 0;
  }
  npdf_jpx_tag_tree_level* __bidi_indexable lv = jpx_view_tag_tree_level(tree->levels, tree->level_count);
  if (!lv) return 0;
  while (level_index > 0) {
    npdf_jpx_tag_tree_level* level;
    level_index--;
    level = &lv[level_index];
    npdf_jpx_tag_tree_node* __bidi_indexable ns =
        jpx_view_tag_tree_node(level->nodes, level->node_count);
    if (!ns) return 0;
    node = &ns[(size_t)(y >> (int)level_index) * (size_t)level->width +
               (size_t)(x >> (int)level_index)];
    if (node->known) {
      if (node->value > low) low = node->value;
      continue;
    }
    if (low > node->value) {
      node->value = low;
    } else {
      low = node->value;
    }
    while (low < threshold) {
      if (jpx_packet_header_read_bit(reader)) {
        node->known = 1;
        break;
      }
      if (reader->overflow) return 0;
      low++;
    }
    node->value = low;
    if (!node->known) {
      return 0;
    }
  }
  return node && node->known && node->value < threshold;
}

static int jpx_read_num_passes(npdf_jpx_packet_header_reader* reader) {
  int value;
  if (!jpx_packet_header_read_bit(reader)) return 1;
  if (!jpx_packet_header_read_bit(reader)) return 2;
  value = jpx_packet_header_read_bits(reader, 2);
  if (value < 3) return 3 + value;
  value = jpx_packet_header_read_bits(reader, 5);
  if (value < 31) return 6 + value;
  return 37 + jpx_packet_header_read_bits(reader, 7);
}

/* Visit the code-blocks of precinct `precinct` in packet order: subbands,
 * then raster order inside the precinct. */
#define JPX_FOR_PRECINCT_BLOCKS(res, precinct, SB, TREE_X, TREE_Y, BLOCK, BODY)           \
  do {                                                                                     \
    size_t si_;                                                                            \
    npdf_jpx_subband* __bidi_indexable sbs_ =                                              \
        jpx_view_subband((res)->subbands, (res)->subband_count);                           \
    if (!sbs_) break;                                                                      \
    for (si_ = 0; si_ < (res)->subband_count; ++si_) {                                     \
      npdf_jpx_subband* SB = &sbs_[si_];                                                   \
      npdf_jpx_codeblock* __bidi_indexable cbs_ =                                          \
          jpx_view_codeblock(SB->codeblocks, SB->codeblock_count);                         \
      if (!SB->incl_trees || !cbs_) continue;                                              \
      int px_, py_, tx_, ty_;                                                              \
      if ((precinct) >= SB->prec_tree_count ||                                            \
          SB->incl_trees[(precinct)].level_count == 0) { \
        continue;                                                                          \
      }                                                                                    \
      px_ = (int)((precinct) % (size_t)(res)->num_precincts_x);                            \
      py_ = (int)((precinct) / (size_t)(res)->num_precincts_x);                            \
      for (ty_ = 0; ty_ < SB->incl_trees[(precinct)].height; ++ty_) { \
        for (tx_ = 0; tx_ < SB->incl_trees[(precinct)].width; ++tx_) { \
          int TREE_X = tx_, TREE_Y = ty_;                                                  \
          npdf_jpx_codeblock* BLOCK =                                                      \
              &cbs_[(size_t)(py_ * SB->prec_ycb + ty_) * (size_t)SB->num_xcb +             \
                    (size_t)(px_ * SB->prec_xcb + tx_)];                                   \
          (void)TREE_X; (void)TREE_Y;                                                      \
          BODY                                                                             \
        }                                                                                  \
      }                                                                                    \
    }                                                                                      \
  } while (0)

/* One packet (layer, resolution, component, precinct), T.800 B.10. With
 * in-band headers hdr == body and hdr_off == body_off. */
__unsafe static int jpx_parse_packet(
    npdf_codec_ctx* context,
    const npdf_jpx_cod_params* cod,
    npdf_jpx_res_level* res,
    int layer,
    size_t precinct,
    const uint8_t* _Unchecked hdr,
    size_t hdr_size,
    size_t* hdr_off,
    const uint8_t* _Unchecked body,
    size_t body_size,
    size_t* body_off) {
  npdf_jpx_packet_header_reader reader;
  int failed = 0;
  if (!hdr || !body || !hdr_off || !body_off || *hdr_off > hdr_size) {
    return 0;
  }
  const uint8_t* __bidi_indexable hd =
      NPDF_VIEW(const uint8_t *, hdr, hdr_size ? hdr_size : 1);
  const uint8_t* __bidi_indexable bd =
      NPDF_VIEW(const uint8_t *, body, body_size ? body_size : 1);
  if (cod->use_sop && *body_off + 6u <= body_size && bd[*body_off] == 0xffu &&
      bd[*body_off + 1u] == 0x91u) {
    *body_off += 6u;  /* in-band: hdr_off aliases body_off */
  }
  JPX_FOR_PRECINCT_BLOCKS(res, precinct, sb, tx, ty, block, {
    block->packet_included = 0u;
    block->packet_pass_length_start = block->pass_length_count;
  });
  jpx_packet_header_reader_init(&reader, hd, hdr_size, *hdr_off);
  if (jpx_packet_header_read_bit(&reader)) {
    JPX_FOR_PRECINCT_BLOCKS(res, precinct, sb, tx, ty, block, {
      int included;
      int passes;
      int delta = 0;
      if (failed) break;
      if (!block->included) {
        npdf_jpx_tag_tree* __bidi_indexable incl =
            jpx_view_tag_tree(sb->incl_trees, sb->prec_tree_count);
        npdf_jpx_tag_tree* __bidi_indexable zbp =
            jpx_view_tag_tree(sb->zbp_trees, sb->prec_tree_count);
        if (!incl || !zbp) { failed = 1; break; }
        included = jpx_tag_tree_decode_raw(&incl[precinct], &reader, tx, ty,
                                           layer + 1);
        if (included) {
          int threshold = 1;
          while (!jpx_tag_tree_decode_raw(&zbp[precinct], &reader, tx, ty,
                                          threshold)) {
            if (reader.overflow || ++threshold > 64) {
              failed = 1;
              break;
            }
          }
          if (failed) break;
          block->zero_bit_planes = npdf_jpx_tag_tree_value(&zbp[precinct], tx, ty);
          block->included = 1;
        }
      } else {
        included = jpx_packet_header_read_bit(&reader);
      }
      if (!included) continue;
      passes = jpx_read_num_passes(&reader);
      while (jpx_packet_header_read_bit(&reader)) {
        if (++delta > 32 || reader.overflow) {
          failed = 1;
          break;
        }
      }
      if (failed) break;
      block->num_len_bits += delta;
      block->style = cod->codeblock_style;
      /* T.800 B.10.7: one length per codeword segment the new passes touch,
       * each Lblock + floor(log2(passes in it)) bits (one segment unless
       * TERMALL/BYPASS). */
      {
        int first = block->num_passes;
        int remaining = passes;
        while (remaining > 0 && !failed) {
          int seg = jpx_pass_segment(block->style, first);
          int take = 1;
          while (take < remaining && jpx_pass_segment(block->style, first + take) == seg) {
            take++;
          }
          if (!jpx_codeblock_add_pass_length(
                  context, block,
                  jpx_packet_header_read_bits(&reader,
                                              block->num_len_bits + jpx_floor_log2(take)),
                  seg)) {
            failed = 1;
          }
          first += take;
          remaining -= take;
        }
      }
      if (failed) break;
      block->packet_included = 1u;
      block->num_passes += passes;
    });
  }
  if (failed || reader.overflow) {
    return 0;
  }
  jpx_packet_header_align(&reader);
  *hdr_off = reader.pos;
  if (cod->use_eph && *hdr_off + 2u <= hdr_size && hd[*hdr_off] == 0xffu &&
      hd[*hdr_off + 1u] == 0x92u) {
    *hdr_off += 2u;
  }
  JPX_FOR_PRECINCT_BLOCKS(res, precinct, sb, tx, ty, block, {
    size_t li;
    if (failed) break;
    if (!block->packet_included) continue;
    int* __bidi_indexable plens =
        jpx_i32_view(block->pass_lengths, block->pass_length_capacity);
    for (li = block->packet_pass_length_start; li < block->pass_length_count; ++li) {
      int length = plens[li];
      if (length <= 0) continue;
      if (*body_off > body_size || (size_t)length > body_size - *body_off ||
          !jpx_codeblock_append_data(context, block, bd + *body_off, (size_t)length)) {
        failed = 1;
        break;
      }
      *body_off += (size_t)length;
      plens = jpx_i32_view(block->pass_lengths, block->pass_length_capacity);
    }
  });
  return !failed;
}

__unsafe static const npdf_jpx_cod_params* jpx_component_cod(const npdf_jpx_header* header,
                                                             size_t component_index) {
  npdf_jpx_header* mut_header = (npdf_jpx_header*)header;
  if (header->has_component_cod && header->component_cod &&
      component_index < header->siz.num_components &&
      jpx_view_u8(header->has_component_cod, header->siz.num_components)[component_index]) {
    return &jpx_view_cod(mut_header->component_cod, header->siz.num_components)[component_index];
  }
  return &header->cod;
}

static int jpx_packet_source_has_more(
    int separate_headers,
    const size_t* offset,
    size_t size,
    const size_t* packet_header_offset,
    size_t packet_header_size) {
  if (separate_headers) {
    return packet_header_offset && *packet_header_offset < packet_header_size;
  }
  return offset && *offset < size;
}

/* One (component, resolution, precinct) with its position on the reference
 * grid, for the position-driven progressions (T.800 B.12.1.3-5). */
typedef struct jpx_packet_slot {
  uint32_t key[4];
  uint32_t component;
  uint32_t res;
  uint32_t precinct;
} jpx_packet_slot;

NPDF_JPX_ALLOC_N_FN(jpx_alloc_n_slot, jpx_packet_slot)

static int jpx_packet_slot_before(const jpx_packet_slot* x,
                                  const jpx_packet_slot* y) {
  for (int i = 0; i < 4; ++i) {
    if (x->key[i] != y->key[i]) return x->key[i] < y->key[i];
  }
  return 0;
}

static void sort_packet_slots(jpx_packet_slot* __counted_by(n) slots, size_t n) {
  for (size_t i = 1; i < n; ++i) {
    jpx_packet_slot v = slots[i];
    size_t j = i;
    while (j > 0 && jpx_packet_slot_before(&v, &slots[j - 1])) {
      slots[j] = slots[j - 1];
      --j;
    }
    slots[j] = v;
  }
}

#define JPX_MAX_PACKET_SLOTS (1u << 20)

__unsafe static int jpx_parse_packet_progression_range(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t size,
    size_t* offset,
    const uint8_t* _Nullable packet_headers,
    size_t packet_header_size,
    size_t* packet_header_offset,
    const uint8_t* _Nullable packet_bodies,
    size_t packet_body_size,
    size_t* packet_body_offset,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* _Unchecked tile_components,
    size_t tile_component_count,
    npdf_jpx_progression_order progression_order,
    int layer_start,
    int layer_end,
    int res_start,
    int res_end,
    size_t component_start,
    size_t component_end,
    int separate_headers) {
  npdf_jpx_tile_component* __bidi_indexable tcs_ =
      NPDF_VIEW(npdf_jpx_tile_component*, tile_components,
                tile_component_count ? tile_component_count : 1);
  const uint8_t* hdr = separate_headers ? packet_headers : data;
  size_t hdr_size = separate_headers ? packet_header_size : size;
  size_t* hdr_off = separate_headers ? packet_header_offset : offset;
  const uint8_t* body = separate_headers ? packet_bodies : data;
  size_t body_size = separate_headers ? packet_body_size : size;
  size_t* body_off = separate_headers ? packet_body_offset : offset;
  jpx_packet_slot* slots = NULL;
  size_t slot_count = 0;
  size_t c;
  int ok = 1;
  if (!context || !data || !offset || !header || !tile_components ||
      tile_component_count == 0 || layer_start < 0 || layer_end < layer_start ||
      res_start < 0 || res_end < res_start || component_end < component_start ||
      !hdr || !body || !hdr_off || !body_off) {
    return 0;
  }
  if (component_end > tile_component_count) {
    component_end = tile_component_count;
  }
#define JPX_SOURCE_MORE() \
  jpx_packet_source_has_more(separate_headers, offset, size, packet_header_offset, \
                             packet_header_size)
#define JPX_PACKET(L, C, R, P)                                                        \
  do {                                                                                \
    npdf_jpx_tile_component* tc_ = &tcs_[(C)];                                        \
    npdf_jpx_res_level* __bidi_indexable rls_ =                                        \
        jpx_view_res_level(tc_->res_levels, tc_->res_level_count);                     \
    if (!rls_) { ok = 0; break; }                                                      \
    if ((size_t)(R) < tc_->res_level_count && JPX_SOURCE_MORE() &&                    \
        !jpx_parse_packet(context, jpx_component_cod(header, (C)),                    \
                          &rls_[(R)], (L), (P), hdr, hdr_size, hdr_off,               \
                          body, body_size, body_off)) {                               \
      ok = 0;                                                                         \
    }                                                                                 \
  } while (0)

  if (progression_order == NPDF_JPX_PROGRESSION_LRCP ||
      progression_order == NPDF_JPX_PROGRESSION_RLCP) {
    int outer_end = progression_order == NPDF_JPX_PROGRESSION_LRCP ? layer_end : res_end;
    int outer = progression_order == NPDF_JPX_PROGRESSION_LRCP ? layer_start : res_start;
    for (; ok && outer < outer_end && JPX_SOURCE_MORE(); ++outer) {
      int inner = progression_order == NPDF_JPX_PROGRESSION_LRCP ? res_start : layer_start;
      int inner_end = progression_order == NPDF_JPX_PROGRESSION_LRCP ? res_end : layer_end;
      for (; ok && inner < inner_end; ++inner) {
        int layer = progression_order == NPDF_JPX_PROGRESSION_LRCP ? outer : inner;
        int r = progression_order == NPDF_JPX_PROGRESSION_LRCP ? inner : outer;
        for (c = component_start; ok && c < component_end; ++c) {
          npdf_jpx_tile_component* tc = &tcs_[c];
          size_t p, np;
          npdf_jpx_res_level* __bidi_indexable rls =
              jpx_view_res_level(tc->res_levels, tc->res_level_count);
          if (!rls || (size_t)r >= tc->res_level_count) continue;
          np = (size_t)rls[r].num_precincts_x * (size_t)rls[r].num_precincts_y;
          for (p = 0; ok && p < np; ++p) JPX_PACKET(layer, c, r, p);
        }
      }
    }
    return ok;
  }

  /* RPCL / PCRL / CPRL: order precincts by their position on the reference
   * grid (relative to the tile, which is what the tile components use). */
  for (c = component_start; c < component_end; ++c) {
    npdf_jpx_tile_component* tc = &tcs_[c];
    int r;
    npdf_jpx_res_level* __bidi_indexable rls =
        jpx_view_res_level(tc->res_levels, tc->res_level_count);
    if (!rls) return 0;
    for (r = res_start; r < res_end && (size_t)r < tc->res_level_count; ++r) {
      slot_count += (size_t)rls[r].num_precincts_x * (size_t)rls[r].num_precincts_y;
    }
  }
  if (slot_count == 0) return 1;
  if (slot_count > JPX_MAX_PACKET_SLOTS) return 0;
  slots = jpx_alloc_n_slot(&context->allocator, slot_count);
  if (!slots) return 0;
  slot_count = 0;
  for (c = component_start; c < component_end; ++c) {
    npdf_jpx_tile_component* tc = &tcs_[c];
    uint32_t xsep = 1u, ysep = 1u;
    int nl = (int)tc->res_level_count - 1;
    int r;
    if (c < header->siz.num_components && header->siz.components) {
      xsep = header->siz.components[c].x_separation ? header->siz.components[c].x_separation : 1u;
      ysep = header->siz.components[c].y_separation ? header->siz.components[c].y_separation : 1u;
    }
    npdf_jpx_res_level* __bidi_indexable rls =
        jpx_view_res_level(tc->res_levels, tc->res_level_count);
    if (!rls) return 0;
    for (r = res_start; r < res_end && (size_t)r < tc->res_level_count; ++r) {
      npdf_jpx_res_level* res = &rls[r];
      size_t p, np = (size_t)res->num_precincts_x * (size_t)res->num_precincts_y;
      for (p = 0; p < np; ++p) {
        jpx_packet_slot* slot = &slots[slot_count++];
        uint64_t gx = (uint64_t)(p % (size_t)res->num_precincts_x) *
                      (uint64_t)res->precinct_width * xsep << (nl - r);
        uint64_t gy = (uint64_t)(p / (size_t)res->num_precincts_x) *
                      (uint64_t)res->precinct_height * ysep << (nl - r);
        uint32_t x32 = gx > UINT32_MAX ? UINT32_MAX : (uint32_t)gx;
        uint32_t y32 = gy > UINT32_MAX ? UINT32_MAX : (uint32_t)gy;
        slot->component = (uint32_t)c;
        slot->res = (uint32_t)r;
        slot->precinct = (uint32_t)p;
        if (progression_order == NPDF_JPX_PROGRESSION_RPCL) {
          slot->key[0] = (uint32_t)r; slot->key[1] = y32; slot->key[2] = x32;
          slot->key[3] = (uint32_t)c;
        } else if (progression_order == NPDF_JPX_PROGRESSION_PCRL) {
          slot->key[0] = y32; slot->key[1] = x32; slot->key[2] = (uint32_t)c;
          slot->key[3] = (uint32_t)r;
        } else {
          slot->key[0] = (uint32_t)c; slot->key[1] = y32; slot->key[2] = x32;
          slot->key[3] = (uint32_t)r;
        }
      }
    }
  }
  sort_packet_slots(slots, slot_count);
  {
    size_t i;
    for (i = 0; ok && i < slot_count && JPX_SOURCE_MORE(); ++i) {
      int layer;
      for (layer = layer_start; ok && layer < layer_end; ++layer) {
        JPX_PACKET(layer, slots[i].component, (int)slots[i].res, slots[i].precinct);
      }
    }
  }
  jpx_free(&context->allocator, slots);
  return ok;
#undef JPX_PACKET
#undef JPX_SOURCE_MORE
}

__unsafe static int jpx_decode_tile_data_common(
    npdf_codec_ctx* context,
    const uint8_t* _Nullable data,
    size_t size,
    const uint8_t* _Nullable packet_headers,
    size_t packet_header_size,
    const uint8_t* _Nullable packet_bodies,
    size_t packet_body_size,
    int separate_headers,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* _Unchecked tile_components,
    size_t tile_component_count) {
  size_t offset = 0;
  size_t packet_header_offset = 0;
  size_t packet_body_offset = 0;
  int layers;
  int res_count;
  if (!context || !header || !tile_components || tile_component_count == 0 ||
      (!separate_headers && !data) ||
      (separate_headers && (!packet_headers || !packet_bodies))) {
    return 0;
  }
  layers = header->cod.num_layers > 0 ? header->cod.num_layers : 1;
  res_count = (int)header->cod.num_decomp_levels + 1;
  if (header->poc_entries && header->poc_entry_count > 0u) {
    size_t i;
    for (i = 0;
         i < header->poc_entry_count &&
             jpx_packet_source_has_more(
                 separate_headers,
                 &offset,
                 size,
                 &packet_header_offset,
                 packet_header_size);
         ++i) {
      const npdf_jpx_poc_entry* entry =
          &jpx_view_poc(header->poc_entries, header->poc_entry_count)[i];
      int layer_end = entry->layer_end < (uint16_t)layers ? entry->layer_end : layers;
      int res_end = entry->resolution_end < (uint8_t)res_count
                        ? entry->resolution_end
                        : res_count;
      size_t component_end = entry->component_end < (uint32_t)tile_component_count
                                 ? (size_t)entry->component_end
                                 : tile_component_count;
      if ((int)entry->resolution_start >= res_end ||
          (size_t)entry->component_start >= component_end ||
          layer_end <= 0) {
        continue;
      }
      if (!jpx_parse_packet_progression_range(
              context,
              data,
              size,
              &offset,
              packet_headers,
              packet_header_size,
              &packet_header_offset,
              packet_bodies,
              packet_body_size,
              &packet_body_offset,
              header,
              tile_components,
              tile_component_count,
              entry->progression_order,
              0,
              layer_end,
              entry->resolution_start,
              res_end,
              (size_t)entry->component_start,
              component_end,
              separate_headers)) {
        return 0;
      }
    }
  } else if (!jpx_parse_packet_progression_range(
                 context,
                 data,
                 size,
                 &offset,
                 packet_headers,
                 packet_header_size,
                 &packet_header_offset,
                 packet_bodies,
                 packet_body_size,
                 &packet_body_offset,
                 header,
                 tile_components,
                 tile_component_count,
                 header->cod.progression_order,
                 0,
                 layers,
                 0,
                 res_count,
                 0,
                 tile_component_count,
                 separate_headers)) {
    return 0;
  }

  {
    size_t component_index;
    for (component_index = 0; component_index < tile_component_count; ++component_index) {
      npdf_jpx_tile_component* __bidi_indexable tcs =
          NPDF_VIEW(npdf_jpx_tile_component*, tile_components,
                    tile_component_count ? tile_component_count : 1);
      if (!jpx_decode_tile_component_codeblocks(
              context, header, &tcs[component_index], component_index)) {
        return 0;
      }
    }
  }
  return 1;
}

int npdf_jpx_decode_tile_data_simple(
    npdf_codec_ctx* context,
    const uint8_t* _Nullable data,
    size_t size,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* _Unchecked tile_components,
    size_t tile_component_count) {
  return jpx_decode_tile_data_common(
      context,
      data,
      size,
      NULL,
      0,
      NULL,
      0,
      0,
      header,
      tile_components,
      tile_component_count);
}

int npdf_jpx_decode_tile_data_with_packet_headers(
    npdf_codec_ctx* context,
    const uint8_t* _Nullable packet_headers,
    size_t packet_header_size,
    const uint8_t* _Nullable packet_bodies,
    size_t packet_body_size,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* _Unchecked tile_components,
    size_t tile_component_count) {
  return jpx_decode_tile_data_common(
      context,
      packet_bodies,
      packet_body_size,
      packet_headers,
      packet_header_size,
      packet_bodies,
      packet_body_size,
      1,
      header,
      tile_components,
      tile_component_count);
}

/* Fixed point (NPDF_JPX_FIXED_FRAC bits) to integer, ties to even like the
 * reference decoder's lrintf(). */
static int32_t jpx_fixed_round(int32_t v) {
  int32_t q = v >> NPDF_JPX_FIXED_FRAC;  /* floor (arithmetic shift) */
  int32_t r = v & ((1 << NPDF_JPX_FIXED_FRAC) - 1);
  int32_t half = 1 << (NPDF_JPX_FIXED_FRAC - 1);
  if (r > half || (r == half && (q & 1))) {
    q++;
  }
  return q;
}

int npdf_jpx_reconstruct_pixels(
    npdf_codec_ctx* context,
    npdf_jpx_header* header,
    npdf_jpx_tile_component* __counted_by(tile_component_count) tile_components,
    size_t tile_component_count,
    jpx_out_bytes* out) {
  jpx_i32_span* _Owned _Nullable component_ptrs = NULL;
  uint8_t* _Owned _Nullable bit_depths = NULL;
  size_t width;
  size_t height;
  size_t num_pixels;
  size_t output_size;
  size_t i;

  if (out) {
    jpx_out_reset(&context->allocator, out);
  }
  if (!context || !header || !tile_components || tile_component_count == 0 ||
      !out || npdf_jpx_image_width(header) == 0 ||
      npdf_jpx_image_height(header) == 0) {
    return 0;
  }
  width = npdf_jpx_image_width(header);
  height = npdf_jpx_image_height(header);
  if (width > SIZE_MAX / height) {
    return 0;
  }
  num_pixels = width * height;
  if (tile_component_count > SIZE_MAX / num_pixels) {
    return 0;
  }
  output_size = num_pixels * tile_component_count;
  uint8_t* _Owned _Nullable pixels = NULL;

  size_t component_ptr_count = 0;
  component_ptrs = jpx_alloc_i32_span(&context->allocator, tile_component_count,
                                      &component_ptr_count);
  bit_depths = jpx_alloc_n_u8(&context->allocator, tile_component_count);
  pixels = jpx_alloc_n_u8(&context->allocator, output_size);
  if (!component_ptrs || !bit_depths || !pixels) {
    jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
    jpx_free(&context->allocator, bit_depths);
    jpx_free(&context->allocator, pixels);
    return 0;
  }

  for (i = 0; i < tile_component_count; ++i) {
    npdf_jpx_tile_component* component = &tile_components[i];
    const npdf_jpx_cod_params* cod = &header->cod;
    size_t component_width =
        component->width > 0 ? (size_t)component->width : width;
    size_t component_height =
        component->height > 0 ? (size_t)component->height : height;
    size_t component_pixels;
    if (component_width == 0 || component_height == 0 ||
        component_width > SIZE_MAX / component_height) {
      jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
      jpx_free(&context->allocator, bit_depths);
      jpx_free(&context->allocator, pixels);
      return 0;
    }
    component_pixels = component_width * component_height;
    if (!component->coeffs || component->coeff_count < component_pixels) {
      jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
      jpx_free(&context->allocator, bit_depths);
      jpx_free(&context->allocator, pixels);
      return 0;
    }
    if (header->has_component_cod && header->component_cod &&
        i < header->siz.num_components &&
        jpx_view_u8(header->has_component_cod, header->siz.num_components)[i]) {
      cod = &jpx_view_cod(header->component_cod, header->siz.num_components)[i];
    }
    if (cod->num_decomp_levels > 0 || cod->wavelet != NPDF_JPX_WAVELET_REVERSIBLE_5_3) {
      if (cod->wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3) {
        if (!npdf_jpx_inverse_dwt_53(
                context,
                component->coeffs,
                (int)component_width,
                (int)component_height,
                cod->num_decomp_levels)) {
          jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
          jpx_free(&context->allocator, bit_depths);
          jpx_free(&context->allocator, pixels);
          return 0;
        }
      } else {
        float* float_coeffs = jpx_alloc_n_float(&context->allocator, component_pixels);
        size_t j;
        if (!float_coeffs) {
          jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
          jpx_free(&context->allocator, bit_depths);
          jpx_free(&context->allocator, pixels);
          return 0;
        }
        for (j = 0; j < component_pixels; ++j) {
          float_coeffs[j] = (float)component->coeffs[j] *
                            (1.0f / (float)(1 << NPDF_JPX_FIXED_FRAC));
        }
        if (cod->num_decomp_levels > 0 && !npdf_jpx_inverse_dwt_97(
                context,
                float_coeffs,
                (int)component_width,
                (int)component_height,
                cod->num_decomp_levels)) {
          jpx_free(&context->allocator, float_coeffs);
          jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
          jpx_free(&context->allocator, bit_depths);
          jpx_free(&context->allocator, pixels);
          return 0;
        }
        /* Stay in fixed point until after the colour transform, so the ICT
         * sees unrounded samples (rounded once, below). */
        for (j = 0; j < component_pixels; ++j) {
          float v = float_coeffs[j] * (float)(1 << NPDF_JPX_FIXED_FRAC);
          component->coeffs[j] = (int32_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
        }
        jpx_free(&context->allocator, float_coeffs);
      }
    }
    jpx_set_span(&component_ptrs[i], component->coeffs, component->coeff_count);
    const npdf_jpx_component* __bidi_indexable comps =
        jpx_view_component(header->siz.components, header->siz.num_components);
    bit_depths[i] = comps && i < header->siz.num_components ?
        comps[i].bit_depth : 8u;
  }

  if (header->cod.mct && tile_component_count >= 3) {
    for (i = 0; i < 3u; ++i) {
      if ((tile_components[i].width > 0 && (size_t)tile_components[i].width != width) ||
          (tile_components[i].height > 0 && (size_t)tile_components[i].height != height)) {
        jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
        jpx_free(&context->allocator, bit_depths);
        jpx_free(&context->allocator, pixels);
        return 0;
      }
    }
    if (header->cod.wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3) {
      npdf_jpx_apply_inverse_mct(component_ptrs, tile_component_count, num_pixels,
                                 header->cod.wavelet);
    } else {
      /* ICT (T.800 G.3) on the fixed-point samples, rounding once. */
      const float scale = 1.0f / (float)(1 << NPDF_JPX_FIXED_FRAC);
      size_t k;
      int32_t* __bidi_indexable p0 = jpx_span_view(&component_ptrs[0], num_pixels);
      int32_t* __bidi_indexable p1 = jpx_span_view(&component_ptrs[1], num_pixels);
      int32_t* __bidi_indexable p2 = jpx_span_view(&component_ptrs[2], num_pixels);
      for (k = 0; k < num_pixels; ++k) {
        float yf = (float)p0[k] * scale;
        float cbf = (float)p1[k] * scale;
        float crf = (float)p2[k] * scale;
        float rgb[3];
        int c3;
        rgb[0] = yf + 1.402f * crf;
        rgb[1] = yf - 0.34413f * cbf - 0.71414f * crf;
        rgb[2] = yf + 1.772f * cbf;
        for (c3 = 0; c3 < 3; ++c3) {
          int32_t* __bidi_indexable pc = jpx_span_view(&component_ptrs[c3], num_pixels);
          {
            float v = rgb[c3];
            pc[k] = (int32_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
          }
        }
      }
      for (i = 3; i < tile_component_count; ++i) {
        size_t k2;
        const npdf_jpx_cod_params* ccod = jpx_component_cod(header, i);
        if (ccod->wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3) continue;
        int32_t* __bidi_indexable co =
            jpx_i32_view(tile_components[i].coeffs, tile_components[i].coeff_count);
        for (k2 = 0; k2 < tile_components[i].coeff_count; ++k2) {
          co[k2] = jpx_fixed_round(co[k2]);
        }
      }
    }
  } else {
    for (i = 0; i < tile_component_count; ++i) {
      size_t k2;
      const npdf_jpx_cod_params* ccod = jpx_component_cod(header, i);
      if (ccod->wavelet == NPDF_JPX_WAVELET_REVERSIBLE_5_3 || !tile_components[i].coeffs) {
        continue;
      }
      for (k2 = 0; k2 < tile_components[i].coeff_count; ++k2) {
        int32_t v = tile_components[i].coeffs[k2];
        tile_components[i].coeffs[k2] =
            jpx_fixed_round(v);
      }
    }
  }
  jpx_sampled_components_to_pixels(
      header, tile_components, tile_component_count, bit_depths, pixels, output_size);

  jpx_free_i32_span(&context->allocator, _Take(component_ptrs));
  jpx_free(&context->allocator, bit_depths);
  jpx_set_out_bytes(out, _Take(pixels), output_size);
  return 1;
}

/* ---- whole-image decode (moved from the C API, src/c) ---------------- */
#include <limits.h>

static int jpx_indexed_data_total_size(
    const npdf_jpx_indexed_data* _Nullable __counted_by(marker_count) markers,
    size_t marker_count,
    size_t* total_size) {
  size_t i;
  if (!total_size) {
    return 0;
  }
  if (!markers) {
    *total_size = 0;
    return 1;
  }
  for (i = 0; i < marker_count; ++i) {
    if (markers[i].size > SIZE_MAX - *total_size) {
      return 0;
    }
    *total_size += markers[i].size;
  }
  return 1;
}

__unsafe static void jpx_append_indexed_data_sorted(
    uint8_t* __counted_by(dest_size) dest,
    size_t dest_size,
    size_t* offset,
    const npdf_jpx_indexed_data* _Unchecked markers,
    size_t marker_count) {
  (void)dest_size;
  uint16_t marker_index;
  const npdf_jpx_indexed_data* __bidi_indexable ms =
      NPDF_VIEW(const npdf_jpx_indexed_data*, markers, marker_count);
  if (!dest || !offset || !markers) {
    return;
  }
  for (marker_index = 0; marker_index <= 255u; ++marker_index) {
    size_t i;
    for (i = 0; i < marker_count; ++i) {
      if (ms[i].index == (uint8_t)marker_index && ms[i].size > 0u) {
        memcpy(jpx_u8_view(dest, dest_size) + *offset,
               npdf_bytes_view(ms[i].data, ms[i].size), ms[i].size);
        *offset += ms[i].size;
      }
    }
  }
}

static int jpx_append_bytes(
    npdf_codec_ctx* context,
    jpx_out_bytes* buf,
    const uint8_t* data,
    size_t data_size) {
  if (!context || !buf || (!data && data_size > 0u)) {
    return 0;
  }
  if (data_size == 0u) {
    return 1;
  }
  if (buf->n > SIZE_MAX - data_size) {
    return 0;
  }
  size_t new_buf_size = buf->n + data_size;
  uint8_t* resized = jpx_realloc_exact_u8(&context->allocator, _Take(buf->p), new_buf_size);
  if (!resized) {
    return 0;
  }
  memcpy(jpx_u8_view(resized, new_buf_size) + buf->n,
         npdf_bytes_view(data, data_size), data_size);
  buf->p = resized;
  buf->n = new_buf_size;
  return 1;
}

static int jpx_append_indexed_data_to_buffer(
    npdf_codec_ctx* context,
    jpx_out_bytes* buf,
    const npdf_jpx_indexed_data* __counted_by(marker_count) markers,
    size_t marker_count) {
  size_t marker_data_size = 0;
  size_t offset;
  if (!context || !buf) {
    return 0;
  }
  if (!jpx_indexed_data_total_size(markers, marker_count, &marker_data_size)) {
    return 0;
  }
  if (marker_data_size == 0u) {
    return 1;
  }
  if (buf->n > SIZE_MAX - marker_data_size) {
    return 0;
  }
  size_t new_buf_size = buf->n + marker_data_size;
  uint8_t* resized = jpx_realloc_exact_u8(&context->allocator, _Take(buf->p), new_buf_size);
  if (!resized) {
    return 0;
  }
  offset = buf->n;
  jpx_set_out_bytes(buf, resized, new_buf_size);
  uint8_t* _Owned _Nullable cur = jpx_out_take(buf);
  jpx_append_indexed_data_sorted(
      jpx_u8_view(cur, new_buf_size), new_buf_size, &offset, markers, marker_count);
  jpx_set_out_bytes(buf, cur, offset);
  return 1;
}

static uint32_t jpx_read_be32(const uint8_t* __counted_by(4) data) {
  return ((uint32_t)data[0] << 24u) | ((uint32_t)data[1] << 16u) |
         ((uint32_t)data[2] << 8u) | (uint32_t)data[3];
}

__unsafe static int jpx_build_sorted_indexed_data(
    npdf_codec_ctx* context,
    const npdf_jpx_indexed_data* _Nullable _Unchecked markers,
    size_t marker_count,
    jpx_out_bytes* out) {
  size_t total_size = 0;
  size_t offset = 0;
  if (!context || !out) {
    return 0;
  }
  jpx_out_reset(&context->allocator, out);
  if (!jpx_indexed_data_total_size(
          NPDF_VIEW(const npdf_jpx_indexed_data *, markers, marker_count), marker_count,
          &total_size)) {
    return 0;
  }
  if (total_size == 0u) {
    return 1;
  }
  uint8_t* data = jpx_alloc_n_u8(&context->allocator, total_size);
  if (!data) {
    return 0;
  }
  jpx_append_indexed_data_sorted(data, total_size, &offset, markers, marker_count);
  jpx_set_out_bytes(out, data, offset);
  return 1;
}

static int jpx_append_ppm_tile_part_headers(
    npdf_codec_ctx* context,
    jpx_out_bytes* buf,
    const npdf_jpx_indexed_data* _Nullable _Unchecked markers,
    size_t marker_count,
    size_t wanted_tile_part_sequence,
    int* fallback_appended) {
  jpx_out_bytes ppm = {NULL, 0};
  size_t offset = 0;
  size_t block_index = 0;
  int structured_ppm = 0;
  int selected_block = 0;
  int result = 1;
  if (!context || !buf || !fallback_appended) {
    return 0;
  }
  if (!jpx_build_sorted_indexed_data(context, markers, marker_count, &ppm)) {
    jpx_out_reset(&context->allocator, &ppm);
    return 0;
  }
  const uint8_t* __bidi_indexable ppm_data = npdf_bytes_view(ppm.p, ppm.n);
  while (offset + 4u <= ppm.n) {
    uint32_t block_size = jpx_read_be32(ppm_data + offset);
    offset += 4u;
    if ((size_t)block_size > ppm.n - offset) {
      structured_ppm = 0;
      break;
    }
    structured_ppm = 1;
    if (block_index == wanted_tile_part_sequence) {
      result = jpx_append_bytes(context, buf, ppm_data + offset, (size_t)block_size);
      selected_block = 1;
      break;
    }
    offset += (size_t)block_size;
    block_index++;
  }
  if (result && !selected_block && (!structured_ppm || offset != ppm.n) &&
      !*fallback_appended) {
    result = jpx_append_bytes(context, buf, ppm_data, ppm.n);
    *fallback_appended = result ? 1 : 0;
  }
  jpx_free(&context->allocator, jpx_out_take(&ppm));
  return result;
}

static uint32_t jpx_ceil_div_u32(uint32_t value, uint32_t divisor) {
  if (divisor == 0u) {
    return 0u;
  }
  return value / divisor + (uint32_t)((value % divisor) != 0u);
}

static uint32_t jpx_tile_count_x(const npdf_jpx_header* header) {
  uint32_t end_x;
  if (!header || header->siz.tile_width == 0u ||
      header->siz.width <= header->siz.tile_x_offset) {
    return 0u;
  }
  end_x = header->siz.width - header->siz.tile_x_offset;
  return jpx_ceil_div_u32(end_x, header->siz.tile_width);
}

static uint32_t jpx_tile_count_y(const npdf_jpx_header* header) {
  uint32_t end_y;
  if (!header || header->siz.tile_height == 0u ||
      header->siz.height <= header->siz.tile_y_offset) {
    return 0u;
  }
  end_y = header->siz.height - header->siz.tile_y_offset;
  return jpx_ceil_div_u32(end_y, header->siz.tile_height);
}

static int jpx_tile_bounds(
    const npdf_jpx_header* header,
    uint32_t tile_index,
    uint32_t* out_x0,
    uint32_t* out_y0,
    uint32_t* out_x1,
    uint32_t* out_y1) {
  uint32_t tiles_x = jpx_tile_count_x(header);
  uint32_t tile_x;
  uint32_t tile_y;
  uint32_t x0;
  uint32_t y0;
  uint32_t x1;
  uint32_t y1;
  if (!header || !out_x0 || !out_y0 || !out_x1 || !out_y1 || tiles_x == 0u) {
    return 0;
  }
  tile_x = tile_index % tiles_x;
  tile_y = tile_index / tiles_x;
  if (header->siz.tile_width != 0u &&
      tile_x > (UINT32_MAX - header->siz.tile_x_offset) / header->siz.tile_width) {
    return 0;
  }
  if (header->siz.tile_height != 0u &&
      tile_y > (UINT32_MAX - header->siz.tile_y_offset) / header->siz.tile_height) {
    return 0;
  }
  x0 = header->siz.tile_x_offset + tile_x * header->siz.tile_width;
  y0 = header->siz.tile_y_offset + tile_y * header->siz.tile_height;
  if (x0 > UINT32_MAX - header->siz.tile_width ||
      y0 > UINT32_MAX - header->siz.tile_height) {
    return 0;
  }
  x1 = x0 + header->siz.tile_width;
  y1 = y0 + header->siz.tile_height;
  if (x0 < header->siz.x_offset) {
    x0 = header->siz.x_offset;
  }
  if (y0 < header->siz.y_offset) {
    y0 = header->siz.y_offset;
  }
  if (x1 > header->siz.width) {
    x1 = header->siz.width;
  }
  if (y1 > header->siz.height) {
    y1 = header->siz.height;
  }
  if (x1 <= x0 || y1 <= y0) {
    return 0;
  }
  *out_x0 = x0;
  *out_y0 = y0;
  *out_x1 = x1;
  *out_y1 = y1;
  return 1;
}

static uint32_t jpx_component_extent(
    const npdf_jpx_header* header,
    size_t component_index,
    uint32_t ref_start,
    uint32_t ref_end,
    int is_x) {
  uint32_t sep = 1u;
  uint32_t start;
  uint32_t end;
  if (!header || !header->siz.components ||
      component_index >= header->siz.num_components || ref_end <= ref_start) {
    return 0u;
  }
  sep = is_x ? header->siz.components[component_index].x_separation
             : header->siz.components[component_index].y_separation;
  if (sep == 0u) {
    sep = 1u;
  }
  start = jpx_ceil_div_u32(ref_start, sep);
  end = jpx_ceil_div_u32(ref_end, sep);
  return end > start ? end - start : 0u;
}

static int jpx_collect_tile_packet_stream(
    npdf_codec_ctx* context,
    const uint8_t* codestream,
    size_t codestream_size,
    size_t first_tile_part_offset,
    npdf_jpx_header* header,
    uint32_t wanted_tile_index,
    jpx_out_bytes* headers,
    jpx_out_bytes* bodies) {
  size_t offset = first_tile_part_offset;
  size_t tile_part_sequence = 0;
  int ppm_fallback_appended = 0;
  const uint8_t* __bidi_indexable cs = npdf_bytes_view(codestream, codestream_size);
  if (!context || !codestream || !header || !headers || !bodies) {
    return 0;
  }
  jpx_out_reset(&context->allocator, headers);
  jpx_out_reset(&context->allocator, bodies);
  while (offset + 12u <= codestream_size) {
    npdf_jpx_tile_part_header tile_part;
    size_t tile_data_offset = 0;
    size_t tile_data_size = 0;
    size_t next_offset;
    size_t old_ppt_marker_count = header->ppt_marker_count;
    if (!npdf_jpx_parse_tile_part_header(
            codestream, codestream_size, offset, &tile_part, &tile_data_offset,
            &tile_data_size)) {
      return 0;
    }
    if ((uint32_t)tile_part.tile_index == wanted_tile_index) {
      if (!npdf_jpx_parse_tile_part_markers(
              context, codestream, codestream_size, offset, header)) {
        return 0;
      }
      if (header->ppt_marker_count > old_ppt_marker_count) {
        if (!jpx_append_indexed_data_to_buffer(
                context,
                headers,
                jpx_view_indexed(header->ppt_markers, header->ppt_marker_count) +
                    old_ppt_marker_count,
                header->ppt_marker_count - old_ppt_marker_count)) {
          return 0;
        }
      } else if (header->ppt_marker_count == 0u && header->ppm_marker_count > 0u) {
        if (!jpx_append_ppm_tile_part_headers(
                context,
                headers,
                header->ppm_markers,
                header->ppm_marker_count,
                tile_part_sequence,
                &ppm_fallback_appended)) {
          return 0;
        }
      }
      if (!jpx_append_bytes(
              context, bodies, cs + tile_data_offset, tile_data_size)) {
        return 0;
      }
    }
    if (tile_part.tile_part_length > 0u) {
      next_offset = offset + (size_t)tile_part.tile_part_length;
    } else {
      next_offset = tile_data_offset + tile_data_size;
    }
    if (next_offset <= offset || next_offset + 2u > codestream_size ||
        cs[next_offset] != 0xffu || cs[next_offset + 1u] != 0x90u) {
      break;
    }
    tile_part_sequence++;
    offset = next_offset;
  }
  return bodies->n > 0u || (headers->n > 0u && header->ppm_marker_count > 0u);
}




int npdf_jpx_decode(npdf_codec_ctx* context, const uint8_t* input,
                    size_t input_size, jpx_out_bytes* out,
                    uint32_t* out_width, uint32_t* out_height,
                    uint32_t* out_components, jpx_out_cstr* out_error) {
  npdf_jpx_header header;
  npdf_jpx_tile_component* _Owned _Nullable tile_components = NULL;
  jpx_const_bytes cs_out = {NULL, 0};
  size_t tile_component_count = 0;
  size_t i;
  uint8_t* _Owned _Nullable pixels = NULL;
  size_t output_size = 0;
  uint32_t image_width = 0;
  uint32_t image_height = 0;
  uint32_t tile_count_x = 0;
  uint32_t tile_count_y = 0;
  uint32_t tile_count = 0;
  uint32_t tile_index;

  if (out) {
    jpx_out_reset(&context->allocator, out);
  }
  if (!context || !input || input_size == 0 || !out) {
    if (out_error) out_error->s = "invalid JPXDecode arguments";
    return NPDF_JPX_STATUS_INVALID_ARGUMENT;
  }

  npdf_jpx_header_init(&header);
  if (!npdf_jpx_extract_codestream(npdf_bytes_view(input, input_size), input_size, &cs_out)) {
    npdf_jpx_header_destroy(context, &header);
    if (out_error) out_error->s = "JPXDecode malformed header";
    return NPDF_JPX_STATUS_MALFORMED;
  }
  size_t codestream_size = cs_out.n;
  const uint8_t* __bidi_indexable codestream = jpx_cbytes_view(&cs_out);
  if (!npdf_jpx_parse_header(context, codestream, codestream_size, &header)) {
    npdf_jpx_header_destroy(context, &header);
    if (out_error) out_error->s = "JPXDecode malformed header";
    return NPDF_JPX_STATUS_MALFORMED;
  }
  image_width = npdf_jpx_image_width(&header);
  image_height = npdf_jpx_image_height(&header);
  tile_count_x = jpx_tile_count_x(&header);
  tile_count_y = jpx_tile_count_y(&header);
  tile_component_count = header.siz.num_components;
  if (header.first_tile_part_offset > 0 && tile_component_count > 0u &&
      image_width > 0u && image_height > 0u && tile_count_x > 0u &&
      tile_count_y > 0u && tile_count_y <= UINT32_MAX / tile_count_x) {
    tile_count = tile_count_x * tile_count_y;
    if ((size_t)image_width > SIZE_MAX / (size_t)image_height ||
        tile_component_count >
            SIZE_MAX / ((size_t)image_width * (size_t)image_height) ||
        (size_t)image_width * (size_t)image_height * tile_component_count >
            (size_t)NPDF_JPX_MAX_SAMPLES) {
      npdf_jpx_header_destroy(context, &header);
      if (out_error) out_error->s = "JPXDecode output too large";
      return NPDF_JPX_STATUS_OUT_OF_MEMORY;
    }
    output_size = (size_t)image_width * (size_t)image_height * tile_component_count;
    pixels = jpx_alloc_n_u8(&context->allocator, output_size);
    if (!pixels) {
      npdf_jpx_header_destroy(context, &header);
      if (out_error) out_error->s = "JPXDecode output allocation failed";
      return NPDF_JPX_STATUS_OUT_OF_MEMORY;
    }
    memset(pixels, 0, output_size);
    for (tile_index = 0; tile_index < tile_count; ++tile_index) {
      npdf_jpx_header tile_header;
      jpx_out_bytes headers_out = {NULL, 0};
      jpx_out_bytes bodies_out = {NULL, 0};
      jpx_out_bytes tile_out = {NULL, 0};
      uint32_t tile_x0 = 0;
      uint32_t tile_y0 = 0;
      uint32_t tile_x1 = 0;
      uint32_t tile_y1 = 0;
      uint32_t tile_width;
      uint32_t tile_height;
      int built_all = 1;
      npdf_jpx_header_init(&tile_header);
      if (!jpx_tile_bounds(
              &header, tile_index, &tile_x0, &tile_y0, &tile_x1, &tile_y1)) {
        npdf_jpx_header_destroy(context, &tile_header);
        continue;
      }
      if (!npdf_jpx_parse_header(context, codestream, codestream_size, &tile_header)) {
        jpx_free(&context->allocator, pixels);
        npdf_jpx_header_destroy(context, &tile_header);
        npdf_jpx_header_destroy(context, &header);
        if (out_error) out_error->s = "JPXDecode malformed header";
        return NPDF_JPX_STATUS_MALFORMED;
      }
      if (!jpx_collect_tile_packet_stream(
              context,
              codestream,
              codestream_size,
              tile_header.first_tile_part_offset,
              &tile_header,
              tile_index,
              &headers_out,
              &bodies_out)) {
        jpx_free(&context->allocator, jpx_out_take(&headers_out));
        jpx_free(&context->allocator, jpx_out_take(&bodies_out));
        jpx_free(&context->allocator, pixels);
        npdf_jpx_header_destroy(context, &tile_header);
        npdf_jpx_header_destroy(context, &header);
        if (out_error) out_error->s = "JPXDecode missing tile data";
        return NPDF_JPX_STATUS_UNSUPPORTED;
      }
      tile_width = tile_x1 - tile_x0;
      tile_height = tile_y1 - tile_y0;
      tile_header.siz.width = tile_x1;
      tile_header.siz.height = tile_y1;
      tile_header.siz.x_offset = tile_x0;
      tile_header.siz.y_offset = tile_y0;
      tile_header.siz.tile_width = tile_width;
      tile_header.siz.tile_height = tile_height;
      tile_header.siz.tile_x_offset = tile_x0;
      tile_header.siz.tile_y_offset = tile_y0;
      if (tile_component_count > SIZE_MAX / sizeof(tile_components[0])) {
        jpx_free(&context->allocator, jpx_out_take(&headers_out));
        jpx_free(&context->allocator, jpx_out_take(&bodies_out));
        jpx_free(&context->allocator, pixels);
        npdf_jpx_header_destroy(context, &tile_header);
        npdf_jpx_header_destroy(context, &header);
        if (out_error) out_error->s = "JPXDecode tile component allocation failed";
        return NPDF_JPX_STATUS_OUT_OF_MEMORY;
      }
      size_t tc_cap = 0;
      tile_components = jpx_alloc_tile_component(
          &context->allocator, tile_component_count, &tc_cap);
      if (!tile_components) {
        jpx_free(&context->allocator, jpx_out_take(&headers_out));
        jpx_free(&context->allocator, jpx_out_take(&bodies_out));
        jpx_free(&context->allocator, pixels);
        npdf_jpx_header_destroy(context, &tile_header);
        npdf_jpx_header_destroy(context, &header);
        if (out_error) out_error->s = "JPXDecode tile component allocation failed";
        return NPDF_JPX_STATUS_OUT_OF_MEMORY;
      }
      for (i = 0; i < tile_component_count; ++i) {
        npdf_jpx_tile_component_init(&tile_components[i]);
      }
      for (i = 0; i < tile_component_count; ++i) {
        const npdf_jpx_cod_params* component_cod = &tile_header.cod;
        uint32_t component_width;
        uint32_t component_height;
        if (tile_header.has_component_cod && tile_header.component_cod &&
            jpx_view_u8(tile_header.has_component_cod,
                        tile_header.siz.num_components)[i]) {
          component_cod = &jpx_view_cod(tile_header.component_cod,
                                        tile_header.siz.num_components)[i];
        }
        component_width =
            jpx_component_extent(&tile_header, i, tile_x0, tile_x1, 1);
        component_height =
            jpx_component_extent(&tile_header, i, tile_y0, tile_y1, 0);
        if (component_width == 0u || component_height == 0u ||
            !npdf_jpx_build_tile_component(
                context,
                &tile_components[i],
                component_cod,
                0,
                0,
                (int)component_width,
                (int)component_height)) {
          built_all = 0;
          break;
        }
      }
      if (built_all &&
          (headers_out.n > 0u
               ? npdf_jpx_decode_tile_data_with_packet_headers(
                     context,
                     headers_out.p,
                     headers_out.n,
                     bodies_out.p,
                     bodies_out.n,
                     &tile_header,
                     tile_components,
                     tile_component_count)
               : npdf_jpx_decode_tile_data_simple(
                     context,
                     bodies_out.p,
                     bodies_out.n,
                     &tile_header,
                     tile_components,
                     tile_component_count)) &&
          npdf_jpx_reconstruct_pixels(
              context,
              &tile_header,
              tile_components,
              tile_component_count,
              &tile_out)) {
        uint32_t y;
        for (y = 0; y < tile_height; ++y) {
          size_t dst = ((size_t)(tile_y0 - header.siz.y_offset + y) *
                            (size_t)image_width +
                        (size_t)(tile_x0 - header.siz.x_offset)) *
                       tile_component_count;
          size_t src = (size_t)y * (size_t)tile_width * tile_component_count;
          size_t row_size = (size_t)tile_width * tile_component_count;
          if (src + row_size <= tile_out.n && dst + row_size <= output_size) {
            memcpy(pixels + dst,
                   jpx_u8_view(tile_out.p, tile_out.n) + src, row_size);
          }
        }
      } else {
        built_all = 0;
      }
      for (i = 0; i < tile_component_count; ++i) {
        npdf_jpx_tile_component_destroy(context, &tile_components[i]);
      }
      jpx_free_tile_component(&context->allocator, tile_components);
      jpx_free(&context->allocator, jpx_out_take(&headers_out));
      jpx_free(&context->allocator, jpx_out_take(&bodies_out));
      jpx_free(&context->allocator, jpx_out_take(&tile_out));
      npdf_jpx_header_destroy(context, &tile_header);
      tile_components = NULL;
      if (!built_all) {
        jpx_free(&context->allocator, pixels);
        npdf_jpx_header_destroy(context, &header);
        if (out_error) out_error->s = "JPXDecode native C pixel reconstruction incomplete";
        return NPDF_JPX_STATUS_UNSUPPORTED;
      }
    }
    npdf_jpx_header_destroy(context, &header);
    if (out_width) *out_width = image_width;
    if (out_height) *out_height = image_height;
    if (out_components) *out_components = (uint32_t)tile_component_count;
    jpx_out_reset(&context->allocator, out);
    jpx_set_out_bytes(out, _Take(pixels), output_size);
    if (out_error) out_error->s = NULL;
    return NPDF_JPX_STATUS_OK;
  }
  npdf_jpx_header_destroy(context, &header);
  if (out_error) out_error->s = "JPXDecode native C pixel reconstruction incomplete";
  return NPDF_JPX_STATUS_UNSUPPORTED;
}

#ifndef NPDF_CODEC_EXTERNAL
#include "npdf-jpx-api.h"

__unsafe uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jpx_decode_pdf(const uint8_t *__counted_by(size) data, size_t size, size_t *out_size,
                    int *_Nullable out_width, int *_Nullable out_height,
                    int *_Nullable out_channels) {
  npdf_codec_ctx ctx;
  jpx_out_bytes out = {NULL, 0};
  jpx_out_cstr error = {NULL};
  uint32_t w = 0, h = 0, n = 0;
  if (out_size) *out_size = 0;
  if (out_width) *out_width = 0;
  if (out_height) *out_height = 0;
  if (out_channels) *out_channels = 0;
  if (!data || size == 0 || !out_size) {
    return NULL;
  }
  npdf_codec_ctx_init(&ctx);
  if (npdf_jpx_decode(&ctx, data, size, &out, &w, &h, &n, &error) !=
          NPDF_JPX_STATUS_OK ||
      !out.p || w == 0 || h == 0 || n == 0 || w > INT32_MAX || h > INT32_MAX ||
      n > 255u) {
    npdf_codec_free(&ctx.allocator, jpx_out_take(&out));
    return NULL;
  }
  size_t result_n = out.n;
  *out_size = result_n;
  if (out_width) *out_width = (int)w;
  if (out_height) *out_height = (int)h;
  if (out_channels) *out_channels = (int)n;
  return __unsafe_forge_bidi_indexable(uint8_t *, jpx_out_take(&out),
                                       result_n ? result_n : 1);
}
#endif /* NPDF_CODEC_EXTERNAL */
