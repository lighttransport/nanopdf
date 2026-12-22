#ifndef NPDF_JPX_H_
#define NPDF_JPX_H_

#include "npdf-codec.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  NPDF_JPX_SOC = 0xff4f,
  NPDF_JPX_SOT = 0xff90,
  NPDF_JPX_SOD = 0xff93,
  NPDF_JPX_EOC = 0xffd9,
  NPDF_JPX_SIZ = 0xff51,
  NPDF_JPX_COD = 0xff52,
  NPDF_JPX_COC = 0xff53,
  NPDF_JPX_QCD = 0xff5c,
  NPDF_JPX_QCC = 0xff5d,
  NPDF_JPX_RGN = 0xff5e,
  NPDF_JPX_POC = 0xff5f,
  NPDF_JPX_PPM = 0xff60,
  NPDF_JPX_PPT = 0xff61,
  NPDF_JPX_TLM = 0xff55,
  NPDF_JPX_PLM = 0xff57,
  NPDF_JPX_PLT = 0xff58,
  NPDF_JPX_CRG = 0xff63,
  NPDF_JPX_COM = 0xff64,
  NPDF_JPX_SOP = 0xff91,
  NPDF_JPX_EPH = 0xff92
};

typedef enum npdf_jpx_progression_order {
  NPDF_JPX_PROGRESSION_LRCP = 0,
  NPDF_JPX_PROGRESSION_RLCP = 1,
  NPDF_JPX_PROGRESSION_RPCL = 2,
  NPDF_JPX_PROGRESSION_PCRL = 3,
  NPDF_JPX_PROGRESSION_CPRL = 4
} npdf_jpx_progression_order;

typedef enum npdf_jpx_wavelet_type {
  NPDF_JPX_WAVELET_IRREVERSIBLE_9_7 = 0,
  NPDF_JPX_WAVELET_REVERSIBLE_5_3 = 1
} npdf_jpx_wavelet_type;

typedef struct npdf_jpx_bit_reader {
  const uint8_t* data;
  size_t size;
  size_t pos;
  int bit_pos;
} npdf_jpx_bit_reader;

typedef struct npdf_jpx_component {
  uint8_t bit_depth;
  uint8_t x_separation;
  uint8_t y_separation;
  uint8_t is_signed;
} npdf_jpx_component;

typedef struct npdf_jpx_siz_params {
  uint16_t rsiz;
  uint32_t width;
  uint32_t height;
  uint32_t x_offset;
  uint32_t y_offset;
  uint32_t tile_width;
  uint32_t tile_height;
  uint32_t tile_x_offset;
  uint32_t tile_y_offset;
  uint16_t num_components;
  npdf_jpx_component* components;
} npdf_jpx_siz_params;

typedef struct npdf_jpx_cod_params {
  uint8_t use_sop;
  uint8_t use_eph;
  npdf_jpx_progression_order progression_order;
  uint16_t num_layers;
  uint8_t mct;
  uint8_t num_decomp_levels;
  uint8_t codeblock_width;
  uint8_t codeblock_height;
  uint8_t codeblock_style;
  npdf_jpx_wavelet_type wavelet;
  uint8_t* precinct_sizes;
  size_t precinct_size_count;
} npdf_jpx_cod_params;

typedef struct npdf_jpx_qcd_step_size {
  uint16_t mantissa;
  uint8_t exponent;
} npdf_jpx_qcd_step_size;

typedef struct npdf_jpx_qcd_params {
  uint8_t quant_style;
  uint8_t num_guard_bits;
  npdf_jpx_qcd_step_size* step_sizes;
  size_t step_size_count;
} npdf_jpx_qcd_params;

typedef struct npdf_jpx_rgn_params {
  uint8_t style;
  uint8_t shift;
} npdf_jpx_rgn_params;

typedef struct npdf_jpx_poc_entry {
  uint8_t resolution_start;
  uint32_t component_start;
  uint16_t layer_end;
  uint8_t resolution_end;
  uint32_t component_end;
  npdf_jpx_progression_order progression_order;
} npdf_jpx_poc_entry;

typedef struct npdf_jpx_crg_offset {
  uint16_t x;
  uint16_t y;
} npdf_jpx_crg_offset;

typedef struct npdf_jpx_comment {
  uint16_t registration;
  uint8_t* data;
  size_t size;
} npdf_jpx_comment;

typedef struct npdf_jpx_indexed_data {
  uint8_t index;
  uint8_t* data;
  size_t size;
} npdf_jpx_indexed_data;

typedef struct npdf_jpx_packet_length_marker {
  uint8_t index;
  uint32_t* lengths;
  size_t length_count;
} npdf_jpx_packet_length_marker;

typedef struct npdf_jpx_tlm_marker {
  uint8_t index;
  uint8_t style;
  uint8_t* data;
  size_t size;
} npdf_jpx_tlm_marker;

typedef struct npdf_jpx_tile_part_header {
  uint16_t tile_index;
  uint8_t tile_part_index;
  uint8_t num_tile_parts;
  uint32_t tile_part_length;
} npdf_jpx_tile_part_header;

typedef struct npdf_jpx_header {
  npdf_jpx_siz_params siz;
  npdf_jpx_cod_params cod;
  npdf_jpx_qcd_params qcd;
  npdf_jpx_cod_params* component_cod;
  uint8_t* has_component_cod;
  npdf_jpx_qcd_params* component_qcd;
  uint8_t* has_component_qcd;
  npdf_jpx_rgn_params* component_rgn;
  uint8_t* has_component_rgn;
  npdf_jpx_poc_entry* poc_entries;
  size_t poc_entry_count;
  npdf_jpx_crg_offset* crg_offsets;
  size_t crg_offset_count;
  npdf_jpx_comment* comments;
  size_t comment_count;
  npdf_jpx_tlm_marker* tlm_markers;
  size_t tlm_marker_count;
  npdf_jpx_packet_length_marker* plm_markers;
  size_t plm_marker_count;
  npdf_jpx_packet_length_marker* plt_markers;
  size_t plt_marker_count;
  npdf_jpx_indexed_data* ppm_markers;
  size_t ppm_marker_count;
  npdf_jpx_indexed_data* ppt_markers;
  size_t ppt_marker_count;
  size_t first_tile_part_offset;
} npdf_jpx_header;

typedef struct npdf_jpx_mq_decoder {
  const uint8_t* data;
  size_t size;
  size_t pos;
  uint32_t c;
  uint16_t a;
  int ct;
  uint8_t cx_states[19];
  uint8_t cx_mps[19];
} npdf_jpx_mq_decoder;

/* Code-block style bits (T.800 Table A.19). */
enum {
  NPDF_JPX_CBLK_BYPASS = 0x01,
  NPDF_JPX_CBLK_RESET = 0x02,
  NPDF_JPX_CBLK_TERMALL = 0x04,
  NPDF_JPX_CBLK_VSC = 0x08,
  NPDF_JPX_CBLK_PTERM = 0x10,
  NPDF_JPX_CBLK_SEGSYM = 0x20
};

enum {
  NPDF_JPX_CODEBLOCK_STATE_SIG = 0x01,
  NPDF_JPX_CODEBLOCK_STATE_VISITED = 0x02,
  NPDF_JPX_CODEBLOCK_STATE_REFINED = 0x04
};

typedef struct npdf_jpx_tag_tree_node {
  int value;
  uint8_t known;
} npdf_jpx_tag_tree_node;

typedef struct npdf_jpx_tag_tree_level {
  int width;
  int height;
  npdf_jpx_tag_tree_node* nodes;
} npdf_jpx_tag_tree_level;

typedef struct npdf_jpx_tag_tree {
  int width;
  int height;
  size_t level_count;
  npdf_jpx_tag_tree_level* levels;
} npdf_jpx_tag_tree;

typedef struct npdf_jpx_codeblock {
  int x0;
  int y0;
  int width;
  int height;
  int num_passes;
  int zero_bit_planes;
  int num_len_bits;
  uint8_t included;
  const uint8_t* data;
  size_t data_size;
  int* pass_lengths;            /* one entry per codeword piece (header length) */
  size_t pass_length_count;
  size_t pass_length_capacity;
  int* piece_segments;          /* coding segment of each piece (styles 1/4) */
  uint8_t style;                /* code-block style (COD/COC SPcod, Table A.19) */
  uint8_t packet_included;
  size_t packet_pass_length_start;
  uint8_t* owned_data;
  size_t owned_data_size;
  int32_t* coeffs;
  size_t coeff_count;
} npdf_jpx_codeblock;

typedef enum npdf_jpx_subband_type {
  NPDF_JPX_SUBBAND_LL = 0,
  NPDF_JPX_SUBBAND_HL = 1,
  NPDF_JPX_SUBBAND_LH = 2,
  NPDF_JPX_SUBBAND_HH = 3
} npdf_jpx_subband_type;

typedef struct npdf_jpx_subband {
  npdf_jpx_subband_type type;
  int x0;
  int y0;
  int width;
  int height;
  int res_level;
  int band_index;
  int num_xcb;
  int num_ycb;
  npdf_jpx_codeblock* codeblocks;
  size_t codeblock_count;
  /* Precinct partition (T.800 B.6/B.7): code-blocks per precinct along x/y
   * and one inclusion + one zero-bit-plane tag tree per precinct of the
   * resolution (trees of precincts this subband does not reach are empty). */
  int prec_xcb;
  int prec_ycb;
  npdf_jpx_tag_tree* incl_trees;
  npdf_jpx_tag_tree* zbp_trees;
  size_t prec_tree_count;
} npdf_jpx_subband;

typedef struct npdf_jpx_res_level {
  int level;
  int x0;
  int y0;
  int width;
  int height;
  int precinct_width;
  int precinct_height;
  int num_precincts_x;
  int num_precincts_y;
  npdf_jpx_subband* subbands;
  size_t subband_count;
} npdf_jpx_res_level;

typedef struct npdf_jpx_tile_component {
  int x0;
  int y0;
  int width;
  int height;
  npdf_jpx_res_level* res_levels;
  size_t res_level_count;
  int32_t* coeffs;
  size_t coeff_count;
} npdf_jpx_tile_component;

void npdf_jpx_bit_reader_init(
    npdf_jpx_bit_reader* reader,
    const uint8_t* data,
    size_t size);
uint32_t npdf_jpx_bit_reader_read_bits(npdf_jpx_bit_reader* reader, int bits);
int npdf_jpx_bit_reader_read_bit(npdf_jpx_bit_reader* reader);
void npdf_jpx_bit_reader_align_byte(npdf_jpx_bit_reader* reader);
int npdf_jpx_bit_reader_eof(const npdf_jpx_bit_reader* reader);
size_t npdf_jpx_bit_reader_position(const npdf_jpx_bit_reader* reader);
void npdf_jpx_bit_reader_seek(npdf_jpx_bit_reader* reader, size_t pos);

void npdf_jpx_header_init(npdf_jpx_header* header);
void npdf_jpx_header_destroy(npdf_codec_ctx* context, npdf_jpx_header* header);
int npdf_jpx_extract_codestream(
    const uint8_t* data,
    size_t size,
    const uint8_t** out_data,
    size_t* out_size);
int npdf_jpx_parse_header(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t size,
    npdf_jpx_header* header);
int npdf_jpx_get_info(
    const uint8_t* data,
    size_t size,
    uint32_t* out_width,
    uint32_t* out_height,
    uint16_t* out_num_components,
    uint8_t* out_bit_depth);
uint32_t npdf_jpx_image_width(const npdf_jpx_header* header);
uint32_t npdf_jpx_image_height(const npdf_jpx_header* header);
uint32_t npdf_jpx_component_width(
    const npdf_jpx_header* header,
    size_t component_index);
uint32_t npdf_jpx_component_height(
    const npdf_jpx_header* header,
    size_t component_index);

void npdf_jpx_mq_decoder_init(
    npdf_jpx_mq_decoder* decoder,
    const uint8_t* data,
    size_t size);
void npdf_jpx_mq_decoder_reset(npdf_jpx_mq_decoder* decoder);
int npdf_jpx_mq_decode(npdf_jpx_mq_decoder* decoder, int context_index);

void npdf_jpx_tag_tree_init(npdf_jpx_tag_tree* tree);
void npdf_jpx_tag_tree_destroy(npdf_codec_ctx* context, npdf_jpx_tag_tree* tree);
int npdf_jpx_tag_tree_build(
    npdf_codec_ctx* context,
    npdf_jpx_tag_tree* tree,
    int width,
    int height);
int npdf_jpx_tag_tree_decode(
    npdf_jpx_tag_tree* tree,
    int x,
    int y,
    int threshold,
    npdf_jpx_mq_decoder* mq,
    int context_index);
int npdf_jpx_tag_tree_value(const npdf_jpx_tag_tree* tree, int x, int y);

int npdf_jpx_get_significance_context(
    const uint8_t* state,
    int x,
    int y,
    int width,
    int height,
    int subband_type);
int npdf_jpx_get_sign_context(
    const uint8_t* state,
    const int32_t* coeffs,
    int x,
    int y,
    int width,
    int height,
    int* out_sign_flip);
int npdf_jpx_get_magnitude_refinement_context(
    const uint8_t* state,
    int x,
    int y,
    int width,
    int height);
int npdf_jpx_inverse_dwt_53(
    npdf_codec_ctx* context,
    int32_t* data,
    int width,
    int height,
    int levels);
int npdf_jpx_inverse_dwt_97(
    npdf_codec_ctx* context,
    float* data,
    int width,
    int height,
    int levels);
void npdf_jpx_apply_inverse_mct(
    int32_t** components,
    size_t num_components,
    size_t num_pixels,
    npdf_jpx_wavelet_type wavelet);
void npdf_jpx_coeffs_to_pixels(
    const int32_t* const* components,
    size_t num_components,
    const uint8_t* bit_depths,
    uint32_t width,
    uint32_t height,
    uint8_t* pixels);
void npdf_jpx_codeblock_init(npdf_jpx_codeblock* codeblock);
void npdf_jpx_codeblock_destroy(npdf_codec_ctx* context, npdf_jpx_codeblock* codeblock);
int npdf_jpx_decode_codeblock(
    npdf_codec_ctx* context,
    npdf_jpx_codeblock* codeblock,
    uint8_t bit_depth,
    uint8_t num_guard_bits,
    int subband_type);
void npdf_jpx_tile_component_init(npdf_jpx_tile_component* tile_component);
void npdf_jpx_tile_component_destroy(
    npdf_codec_ctx* context,
    npdf_jpx_tile_component* tile_component);
int npdf_jpx_build_tile_component(
    npdf_codec_ctx* context,
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_cod_params* cod,
    int tile_x0,
    int tile_y0,
    int tile_x1,
    int tile_y1);
int npdf_jpx_parse_tile_part_header(
    const uint8_t* codestream,
    size_t codestream_size,
    size_t offset,
    npdf_jpx_tile_part_header* out_header,
    size_t* out_data_offset,
    size_t* out_data_size);
int npdf_jpx_parse_tile_part_markers(
    npdf_codec_ctx* context,
    const uint8_t* codestream,
    size_t codestream_size,
    size_t offset,
    npdf_jpx_header* header);
int npdf_jpx_parse_packet_simple(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t size,
    size_t* offset,
    const npdf_jpx_cod_params* cod,
    npdf_jpx_subband* subbands,
    size_t subband_count);
int npdf_jpx_place_codeblock_coeffs(
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_subband* subband,
    const npdf_jpx_codeblock* codeblock,
    uint8_t num_decomp_levels);
void npdf_jpx_dequantize_subband(
    npdf_jpx_tile_component* tile_component,
    const npdf_jpx_subband* subband,
    const npdf_jpx_qcd_params* qcd,
    uint8_t bit_depth,
    uint8_t num_decomp_levels);
int npdf_jpx_decode_tile_data_simple(
    npdf_codec_ctx* context,
    const uint8_t* data,
    size_t size,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* tile_components,
    size_t tile_component_count);
int npdf_jpx_decode_tile_data_with_packet_headers(
    npdf_codec_ctx* context,
    const uint8_t* packet_headers,
    size_t packet_header_size,
    const uint8_t* packet_bodies,
    size_t packet_body_size,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* tile_components,
    size_t tile_component_count);
int npdf_jpx_reconstruct_pixels(
    npdf_codec_ctx* context,
    const npdf_jpx_header* header,
    npdf_jpx_tile_component* tile_components,
    size_t tile_component_count,
    uint8_t** out_pixels,
    size_t* out_size);


/* Status codes of npdf_jpx_decode (mapped to nanopdf_status by the C API). */
#define NPDF_JPX_STATUS_OK 0
#define NPDF_JPX_STATUS_INVALID_ARGUMENT 1
#define NPDF_JPX_STATUS_MALFORMED 2
#define NPDF_JPX_STATUS_OUT_OF_MEMORY 3
#define NPDF_JPX_STATUS_UNSUPPORTED 4

/* Decode a JPX/JPEG 2000 stream (JP2 box file or raw codestream) to 8-bit
 * interleaved samples (width * height * components bytes, allocated with the
 * context allocator). *out_error receives a static message on failure. */
int npdf_jpx_decode(npdf_codec_ctx* context, const uint8_t* input,
                    size_t input_size, uint8_t** out_data, size_t* out_size,
                    uint32_t* out_width, uint32_t* out_height,
                    uint32_t* out_components, const char** out_error);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* NPDF_JPX_H_ */
