/* SPDX-License-Identifier: Apache-2.0
 * npdf-filter — Pure C11 PDF filter implementations (ported from nanopdf.cc)
 */
#include "npdf-filter.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-flate.h"
#include "npdf-safemath.h"

#define K_MAX_DECODED_SIZE (256 * 1024 * 1024)

static npdf_decode_result make_result(const uint8_t *data, size_t len,
                                      int success, const char *error) {
  npdf_decode_result r = {0};
  if (data && len > 0) {
    r.data = (uint8_t *)malloc(len);
    if (r.data) {
      memcpy(r.data, data, len);
      r.length = len;
    } else {
      success = 0;
      r.error = "out of memory";
    }
  }
  r.success = success;
  if (!success && !r.error) {
    r.error = error ? error : "decode error";
  }
  return r;
}

static npdf_decode_result take_result(uint8_t *data, size_t len) {
  npdf_decode_result result = {0};
  result.data = data;
  result.length = len;
  result.success = 1;
  return result;
}

void npdf_free(npdf_decode_result *result) {
  if (result) {
    free(result->data);
    memset(result, 0, sizeof(*result));
  }
}

/* ============================================================
 * ASCII85Decode / A85
 * ============================================================ */
npdf_decode_result npdf_decode_ascii85(const uint8_t *data, size_t size,
                                       const npdf_decode_params *params) {
  (void)params;
  uint8_t *output = NULL;
  size_t cap;
  if (!npdf_size_mul(size, 4, &cap)) {
    return make_result(NULL, 0, 0, "out of memory");
  }
  cap = cap / 5;
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    return make_result(NULL, 0, 0, "out of memory");
  }

  size_t out_pos = 0;
  size_t i = 0;
  uint32_t value = 0;
  int count = 0;

  while (i < size) {
    uint8_t c = data[i++];

    /* Skip whitespace */
    if (c <= ' ') continue;

    /* Handle 'z' shortcut (only at start of a group) */
    if (c == 'z' && count == 0) {
      while (out_pos + 4 > cap) {
        cap = cap * 2;
        uint8_t *tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
        output = tmp;
      }
      output[out_pos++] = 0;
      output[out_pos++] = 0;
      output[out_pos++] = 0;
      output[out_pos++] = 0;
      continue;
    }

    /* Check for end marker */
    if (c == '~' && i < size && data[i] == '>') {
      break;
    }

    /* Process regular ASCII85 character */
    if (c < '!' || c > 'u') {
      free(output);
      return make_result(NULL, 0, 0, "Invalid ASCII85 character");
    }

    value = value * 85 + (c - '!');
    count++;

    if (count == 5) {
      while (out_pos + 4 > cap) {
        cap = cap * 2;
        uint8_t *tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
        output = tmp;
      }
      output[out_pos++] = (uint8_t)((value >> 24) & 0xFF);
      output[out_pos++] = (uint8_t)((value >> 16) & 0xFF);
      output[out_pos++] = (uint8_t)((value >> 8) & 0xFF);
      output[out_pos++] = (uint8_t)(value & 0xFF);
      value = 0;
      count = 0;
    }
  }

  /* Handle remaining bytes */
  if (count > 0) {
    for (int j = count; j < 5; j++) {
      value = value * 85 + 84;
    }
    while (out_pos + 4 > cap) {
      cap = cap * 2;
      uint8_t *tmp = (uint8_t *)realloc(output, cap);
      if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
      output = tmp;
    }
    if (count > 1) output[out_pos++] = (uint8_t)((value >> 24) & 0xFF);
    if (count > 2) output[out_pos++] = (uint8_t)((value >> 16) & 0xFF);
    if (count > 3) output[out_pos++] = (uint8_t)((value >> 8) & 0xFF);
  }

  {
  return take_result(output, out_pos);
}
}

/* ============================================================
 * ASCIIHexDecode / AHx
 * ============================================================ */
npdf_decode_result npdf_decode_asciihex(const uint8_t *data, size_t size,
                                        const npdf_decode_params *params) {
  (void)params;
  uint8_t *output = NULL;
  size_t cap = size / 2;
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    return make_result(NULL, 0, 0, "out of memory");
  }

  size_t out_pos = 0;
  int high_nibble = -1;

  for (size_t i = 0; i < size; ++i) {
    char c = (char)data[i];

    if (c == '>') break;
    if (c == '\0' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == ' ')
      continue;

    int value;
    if (c >= '0' && c <= '9') value = c - '0';
    else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
    else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
    else {
      free(output);
      return make_result(NULL, 0, 0, "ASCIIHexDecode: invalid hex digit");
    }

    if (high_nibble < 0) {
      high_nibble = value;
    } else {
      while (out_pos + 1 > cap) {
        cap = cap * 2;
        uint8_t *tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
        output = tmp;
      }
      output[out_pos++] = (uint8_t)((high_nibble << 4) | value);
      high_nibble = -1;
    }
  }

  if (high_nibble >= 0) {
    while (out_pos + 1 > cap) {
      cap = cap * 2;
      uint8_t *tmp = (uint8_t *)realloc(output, cap);
      if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
      output = tmp;
    }
    output[out_pos++] = (uint8_t)(high_nibble << 4);
  }

  {
  return take_result(output, out_pos);
}
}

/* ============================================================
 * RunLengthDecode / RL
 * ============================================================ */
npdf_decode_result npdf_decode_runlength(const uint8_t *data, size_t size,
                                         const npdf_decode_params *params) {
  (void)params;
  uint8_t *output = NULL;
  size_t cap;
  if (!npdf_size_mul(size, 2, &cap)) {
    return make_result(NULL, 0, 0, "out of memory");
  }
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    return make_result(NULL, 0, 0, "out of memory");
  }

  size_t out_pos = 0;
  size_t pos = 0;

  while (pos < size) {
    uint8_t length = data[pos++];

    if (length == 128) {
      break;
    } else if (length < 128) {
      size_t count = length + 1;
      if (pos + count > size) {
        free(output);
        return make_result(NULL, 0, 0, "RunLengthDecode: Unexpected end of data");
      }
      while (out_pos + count > cap) {
        if (cap >= K_MAX_DECODED_SIZE) {
          free(output);
          return make_result(NULL, 0, 0, "RunLengthDecode: output exceeds size limit");
        }
        cap = cap * 2;
        uint8_t *tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
        output = tmp;
      }
      memcpy(&output[out_pos], &data[pos], count);
      out_pos += count;
      pos += count;
    } else {
      if (pos >= size) {
        free(output);
        return make_result(NULL, 0, 0, "RunLengthDecode: Unexpected end of data");
      }
      uint8_t byte = data[pos++];
      size_t count = 257 - length;
      while (out_pos + count > cap) {
        if (cap >= K_MAX_DECODED_SIZE) {
          free(output);
          return make_result(NULL, 0, 0, "RunLengthDecode: output exceeds size limit");
        }
        cap = cap * 2;
        uint8_t *tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { free(output); return make_result(NULL, 0, 0, "out of memory"); }
        output = tmp;
      }
      memset(&output[out_pos], byte, count);
      out_pos += count;
    }
  }

  {
  return take_result(output, out_pos);
}
}
/* ============================================================
 * LZWDecode / LZW
 * ============================================================ */

typedef struct {
  const uint8_t *data;
  size_t size;
  size_t pos;
  int bit_pos;
  uint32_t bit_buffer;
} LZWDecoder;

static int lzw_fill_buffer(LZWDecoder *dec) {
  if (dec->pos >= dec->size) {
    return 0;
  }
  dec->bit_buffer = (dec->bit_buffer << 8) | dec->data[dec->pos++];
  dec->bit_pos += 8;
  return 1;
}

static int lzw_get_code(LZWDecoder *dec, int code_size) {
  while (dec->bit_pos < code_size) {
    if (!lzw_fill_buffer(dec)) {
      return -1;
    }
  }
  int code = (int)(dec->bit_buffer >> (dec->bit_pos - code_size));
  dec->bit_pos -= code_size;
  if (dec->bit_pos > 0) {
    dec->bit_buffer &= ((1U << dec->bit_pos) - 1);
  } else {
    dec->bit_buffer = 0;
  }
  return code;
}

npdf_decode_result npdf_decode_lzw(const uint8_t *data, size_t size,
                                   const npdf_decode_params *params) {
  (void)params;
  npdf_decode_result error_result = {0};
  error_result.success = 0;

  if (!data || size == 0) {
    error_result.error = "LZWDecode: empty input";
    return error_result;
  }

  const int CLEAR_CODE = 256;
  const int EOD_CODE = 257;
  const int FIRST_CODE = 258;
  const int MAX_CODES = 4096;

  /* Dictionary: MAX_CODES entries, each a malloc'd byte string. */
  uint8_t **dict = (uint8_t **)calloc(MAX_CODES, sizeof(uint8_t *));
  if (!dict) {
    error_result.error = "out of memory";
    return error_result;
  }
  int *dict_len = (int *)calloc(MAX_CODES, sizeof(int));
  if (!dict_len) {
    free(dict);
    error_result.error = "out of memory";
    return error_result;
  }

  for (int i = 0; i < 256; ++i) {
    dict[i] = (uint8_t *)malloc(1);
    if (!dict[i]) {
      for (int j = 0; j < i; ++j) free(dict[j]);
      free(dict);
      free(dict_len);
      error_result.error = "out of memory";
      return error_result;
    }
    dict[i][0] = (uint8_t)i;
    dict_len[i] = 1;
  }

  size_t out_cap = size * 4 < 16 ? 16 : size * 4;
  uint8_t *output = (uint8_t *)malloc(out_cap);
  if (!output) {
    for (int j = 0; j < 256; ++j) free(dict[j]);
    free(dict);
    free(dict_len);
    error_result.error = "out of memory";
    return error_result;
  }
  size_t out_pos = 0;

  LZWDecoder dec;
  dec.data = data;
  dec.size = size;
  dec.pos = 0;
  dec.bit_pos = 0;
  dec.bit_buffer = 0;

  int code_size = 9;
  int next_code = FIRST_CODE;
  int old_code = -1;

  while (1) {
    int code = lzw_get_code(&dec, code_size);
    if (code < 0) {
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
      free(dict);
      free(dict_len);
      free(output);
      error_result.error = "LZWDecode: truncated data";
      return error_result;
    }

    if (code == EOD_CODE) {
      break;
    }
    if (code == CLEAR_CODE) {
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
      for (int j = 0; j < 256; ++j) {
        dict[j] = (uint8_t *)malloc(1);
        if (!dict[j]) {
          for (int k = 0; k < j; ++k) free(dict[k]);
          free(dict);
          free(dict_len);
          free(output);
          error_result.error = "out of memory";
          return error_result;
        }
        dict[j][0] = (uint8_t)j;
        dict_len[j] = 1;
      }
      next_code = FIRST_CODE;
      code_size = 9;
      old_code = -1;
      continue;
    }

    const uint8_t *string_ptr;
    int string_len;
    uint8_t *special_tmp = NULL;

    if (code < next_code) {
      string_ptr = dict[code];
      string_len = dict_len[code];
    } else if (code == next_code && old_code != -1) {
      /* Special case: code == next_code */
      string_len = dict_len[old_code];
      if (string_len + 1 >= MAX_CODES) {
        /* Extremely long string; treat as failure. */
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "LZWDecode: invalid code";
        return error_result;
      }
      /* Append first byte of old string to itself. */
      special_tmp = (uint8_t *)malloc((size_t)string_len + 1);
      if (!special_tmp) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "out of memory";
        return error_result;
      }
      memcpy(special_tmp, dict[old_code], (size_t)string_len);
      special_tmp[string_len] = special_tmp[0];
      string_ptr = special_tmp;
      string_len = string_len + 1;
    } else {
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
      free(dict);
      free(dict_len);
      free(output);
      error_result.error = "LZWDecode: invalid code";
      return error_result;
    }

    while (out_pos + (size_t)string_len > out_cap) {
      if (out_cap >= K_MAX_DECODED_SIZE) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "LZWDecode: output exceeds size limit";
        return error_result;
      }
      size_t new_cap = out_cap * 2;
      uint8_t *tmp = (uint8_t *)realloc(output, new_cap);
      if (!tmp) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "out of memory";
        return error_result;
      }
      output = tmp;
      out_cap = new_cap;
    }
    memcpy(&output[out_pos], string_ptr, (size_t)string_len);
    out_pos += (size_t)string_len;

    if (old_code != -1) {
      /* dict[next_code] = dict[old_code] + string[0] */
      if (next_code < MAX_CODES) {
        size_t base_len = (size_t)dict_len[old_code];
        uint8_t *entry = (uint8_t *)malloc(base_len + 1);
        if (!entry) {
          for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
          free(dict);
          free(dict_len);
          free(output);
          error_result.error = "out of memory";
          return error_result;
        }
        memcpy(entry, dict[old_code], base_len);
        entry[base_len] = string_ptr[0];
        dict[next_code] = entry;
        dict_len[next_code] = (int)(base_len + 1);
        next_code++;

        if (next_code == (1 << code_size) && next_code < MAX_CODES) {
          code_size++;
        }
      }
    }

    old_code = code;

    free(special_tmp);
  }

  for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
  free(dict);
  free(dict_len);

  {
  return take_result(output, out_pos);
}
}

/* ============================================================
 * FlateDecode / Fl
 * ============================================================ */

npdf_decode_result npdf_decode_flate(const uint8_t *data, size_t size,
                                     const npdf_decode_params *params) {
  npdf_decode_result result = {0};
  if (size == 0) {
    result.success = 0;
    result.error = "FlateDecode: empty input data";
    return result;
  }

  uint8_t *raw = NULL;
  size_t raw_len = 0;
  if (!npdf_flate_inflate_with_context_hint(
          params ? params->flate_context : NULL, data, size,
          params ? params->expected_output_size : 0, &raw, &raw_len)) {
    result.success = 0;
    result.error = "FlateDecode: decompression failed";
    return result;
  }

  if (!params || params->predictor <= 1) {
    result.data = raw;
    result.length = raw_len;
    result.success = 1;
    return result;
  }

  npdf_decode_params pred_params = *params;
  npdf_decode_result pred = {0};
  if (params->predictor == 2) {
    pred = npdf_decode_predictor_tiff(raw, raw_len, &pred_params);
  } else if (params->predictor >= 10 && params->predictor <= 15) {
    pred = npdf_decode_predictor_png(raw, raw_len, &pred_params);
  } else {
    /* Unsupported predictor: return raw inflate result. */
    result.data = raw;
    result.length = raw_len;
    result.success = 1;
    return result;
  }
  free(raw);

  if (!pred.success) {
    npdf_free(&pred);
    result.success = 0;
    result.error = "FlateDecode: predictor failed";
    return result;
  }
  return pred;
}

/* ============================================================
 * Filter chain dispatch
 * ============================================================ */

npdf_decode_result npdf_decode_filter(const uint8_t *input, size_t input_len,
                                      const char **filter_chain,
                                      const npdf_decode_params *params) {
  npdf_decode_result result = {0};
  const uint8_t *current = input;
  size_t current_len = input_len;

  for (int fi = 0; filter_chain && filter_chain[fi]; ++fi) {
    const char *name = filter_chain[fi];
    npdf_decode_result step = {0};

    if (strcmp(name, "FlateDecode") == 0 || strcmp(name, "Fl") == 0) {
      step = npdf_decode_flate(current, current_len, params);
    } else if (strcmp(name, "ASCII85Decode") == 0 || strcmp(name, "A85") == 0) {
      step = npdf_decode_ascii85(current, current_len, params);
    } else if (strcmp(name, "ASCIIHexDecode") == 0 || strcmp(name, "AHx") == 0) {
      step = npdf_decode_asciihex(current, current_len, params);
    } else if (strcmp(name, "LZWDecode") == 0 || strcmp(name, "LZW") == 0) {
      step = npdf_decode_lzw(current, current_len, params);
    } else if (strcmp(name, "RunLengthDecode") == 0 || strcmp(name, "RL") == 0) {
      step = npdf_decode_runlength(current, current_len, params);
    } else if (strcmp(name, "DCTDecode") == 0 || strcmp(name, "DCT") == 0 ||
               strcmp(name, "JPXDecode") == 0 || strcmp(name, "Crypt") == 0) {
      /* Pass-through for codecs handled elsewhere (image decode) or for the
       * identity crypt filter at this stage. */
      step = make_result(current, current_len, 1, NULL);
    } else {
      step.success = 0;
      step.error = "Unsupported filter type";
      npdf_free(&result);
      return step;
    }

    if (!step.success) {
      npdf_free(&result);
      return step;
    }

    /* Chain: free the previous intermediate (the first iteration's input is
     * borrowed, so we must not free it). */
    if (fi > 0) {
      free(result.data);
    }
    result = step;
    current = result.data;
    current_len = result.length;
  }

  if (!filter_chain || !filter_chain[0]) {
    result = make_result(input, input_len, 1, NULL);
  }
  return result;
}

/* ============================================================
 * PNG/TIFF Predictor
 * ============================================================ */

npdf_decode_result npdf_decode_predictor_tiff(const uint8_t *data, size_t size,
                                              const npdf_decode_params *params) {

  if (size == 0) {
    return make_result(data, size, 1, NULL);
  }

  uint8_t *output = (uint8_t *)malloc(size);
  if (!output) {
    return make_result(NULL, 0, 0, "out of memory");
  }
  memcpy(output, data, size);

  int bpp = (params->bits_per_component * params->colors + 7) / 8;
  int bytes_per_row = (params->bits_per_component * params->colors * params->columns + 7) / 8;

  if (bytes_per_row <= 0) {
    free(output);
    return make_result(NULL, 0, 0, "Predictor: invalid bytes_per_row");
  }

  int row_count = (int)(size / (size_t)bytes_per_row);
  if (row_count <= 0) {
    free(output);
    return make_result(data, size, 1, NULL);
  }

  if (params->bits_per_component == 8) {
    for (int row = 0; row < row_count; row++) {
      size_t row_start = (size_t)row * bytes_per_row;
      for (int col = bpp; col < bytes_per_row; col++) {
        output[row_start + col] += output[row_start + col - bpp];
      }
    }
  }

  if (params->bits_per_component == 16) {
    int samples_per_row = params->columns * params->colors;
    for (int row = 0; row < row_count; row++) {
      size_t row_start = (size_t)row * bytes_per_row;
      for (int sample = params->colors; sample < samples_per_row; sample++) {
        size_t offset = row_start + sample * 2;
        size_t prev_offset = row_start + (sample - params->colors) * 2;
        uint16_t prev = (output[prev_offset] << 8) | output[prev_offset + 1];
        uint16_t curr = (output[offset] << 8) | output[offset + 1];
        uint16_t result_val = curr + prev;
        output[offset] = (uint8_t)((result_val >> 8) & 0xFF);
        output[offset + 1] = (uint8_t)(result_val & 0xFF);
      }
    }
  }

  {
    npdf_decode_result result = {0};
    result.data = output;
    result.length = size;
    result.success = 1;
    return result;
  }
}

npdf_decode_result npdf_decode_predictor_png(const uint8_t *data, size_t size,
                                             const npdf_decode_params *params) {
  int bpp = (params->bits_per_component * params->colors + 7) / 8;
  int bytes_per_row = (params->bits_per_component * params->colors * params->columns + 7) / 8;

  if (size == 0 || bytes_per_row <= 0) {
    return make_result(data, size, 1, NULL);
  }

  int row_count = (int)(size / ((size_t)bytes_per_row + 1));
  if (row_count <= 0) {
    return make_result(data, size, 1, NULL);
  }

  size_t out_size = (size_t)row_count * bytes_per_row;
  uint8_t *output = (uint8_t *)malloc(out_size);
  if (!output) {
    return make_result(NULL, 0, 0, "out of memory");
  }

  for (int row = 0; row < row_count; row++) {
    size_t row_offset = (size_t)row * ((size_t)bytes_per_row + 1);
    if (row_offset + 1 >= size) break;

    int filter = data[row_offset];
    const uint8_t *row_data = &data[row_offset + 1];

    const uint8_t *prev_row =
        row > 0 ? &output[(size_t)(row - 1) * bytes_per_row] : NULL;

    for (int col = 0; col < bytes_per_row; col++) {
      uint8_t left = col >= bpp ? output[(size_t)row * bytes_per_row + col - bpp] : 0;
      uint8_t up = prev_row ? prev_row[col] : 0;
      uint8_t up_left = (col >= bpp && prev_row) ? prev_row[col - bpp] : 0;

      uint8_t val;
      switch (filter) {
        case 0: val = row_data[col]; break;
        case 1: val = row_data[col] + left; break;
        case 2: val = row_data[col] + up; break;
        case 3: val = row_data[col] + (uint8_t)((left + up) >> 1); break;
        case 4: {
          int p = (int)left + (int)up - (int)up_left;
          int pa = p - (int)left; if (pa < 0) pa = -pa;
          int pb = p - (int)up; if (pb < 0) pb = -pb;
          int pc = p - (int)up_left; if (pc < 0) pc = -pc;
          if (pa <= pb && pa <= pc) val = row_data[col] + left;
          else if (pb <= pc) val = row_data[col] + up;
          else val = row_data[col] + up_left;
        } break;
        default:
          free(output);
          return make_result(NULL, 0, 0, "Predictor: unknown PNG filter");
      }
      output[(size_t)row * bytes_per_row + col] = val;
    }
  }

  {
    npdf_decode_result result = {0};
    result.data = output;
    result.length = out_size;
    result.success = 1;
    return result;
  }
}
