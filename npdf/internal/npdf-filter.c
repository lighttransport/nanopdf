/* SPDX-License-Identifier: Apache-2.0
 * npdf-filter — Pure C11 PDF filter implementations (ported from nanopdf.cc)
 */
#include "npdf-filter.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-flate.h"
#include "npdf-safemath.h"

static const char *_Nullable _Static npdf_name_nt(
    const char *_Nullable _Unchecked p) {
  __unsafe { return p; }
}

__unsafe static void npdf_seed_copy(uint8_t *_Nullable _Unchecked dst,
                                    const uint8_t *_Nullable _Unchecked src,
                                    size_t n) {
  uint8_t *__bidi_indexable d = NPDF_VIEW(uint8_t *, dst, n ? n : 1);
  const uint8_t *__bidi_indexable s = NPDF_VIEW(const uint8_t *, src, n ? n : 1);
  if (n > 0) npdf_memcpy_bytes(d, s, n);
}

__unsafe static const uint8_t *__bidi_indexable npdf_view(
    const uint8_t *__counted_by(n) p, size_t n) {
  return NPDF_VIEW(const uint8_t *, p, n ? n : 1);
}

__unsafe static void npdf_memcpy_single(void *dst, const void *_Nullable src, size_t n) {
  if (!src || n == 0) return;
  const uint8_t *__bidi_indexable sd = NPDF_VIEW(const uint8_t *, src, n);
  uint8_t *__bidi_indexable dd = NPDF_VIEW(uint8_t *, dst, n);
  npdf_memcpy_bytes(dd, sd, n);
}

#define K_MAX_DECODED_SIZE (256 * 1024 * 1024)

__unsafe static void npdf_make_result(npdf_decode_result *out,
                             const uint8_t *_Nullable _Unchecked data, size_t len,
                             int success, const char *_Nullable _Unchecked error) {
  free(_Take(out->data));
  out->data = NULL;
  out->length = 0;
  out->success = success;
  out->error = error;
  if (data && len > 0) {
    uint8_t *_Owned buf = (uint8_t *)malloc(len);
    if (buf) {
      const uint8_t *__bidi_indexable sd = NPDF_VIEW(const uint8_t *, data, len);
      uint8_t *__bidi_indexable dd = NPDF_VIEW(uint8_t *, buf, len);
      npdf_memcpy_bytes(dd, sd, len);
      out->data = buf;
      out->length = len;
    } else {
      out->success = 0;
      out->error = "out of memory";
    }
  }
  if (!out->success && !out->error) {
    out->error = error ? error : "decode error";
  }
}

static void npdf_take_result(npdf_decode_result *out,
                             uint8_t *_Owned _Nullable __counted_by_or_null(len) data,
                             size_t len) {
  free(_Take(out->data));
  out->data = data;
  out->length = len;
  out->success = 1;
  out->error = NULL;
}

static int npdf_move_result(npdf_decode_result *out, npdf_decode_result *_Empties r) {
  int success = r->success;
  size_t length = r->length;
  const char *_Nullable _Unchecked error = r->error;
  free(_Take(out->data));
  out->data = _Take(r->data);
  out->length = length;
  out->success = success;
  out->error = error;
  return success;
}

void npdf_free(npdf_decode_result *result) {
  if (result) {
    free(_Take(result->data));
    result->data = NULL;
    result->length = 0;
    result->success = 0;
    result->error = NULL;
  }
}

/* ============================================================
 * ASCII85Decode / A85
 * ============================================================ */
int npdf_decode_ascii85(const uint8_t *__counted_by(size) data, size_t size,
                                       const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  (void)params;
  uint8_t *_Owned _Nullable output = NULL;
  size_t cap;
  if (!npdf_size_mul(size, 4, &cap)) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
  }
  cap = cap / 5;
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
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
        uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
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
      npdf_make_result(out, NULL, 0, 0, "Invalid ASCII85 character"); return out->success;
    }

    value = value * 85 + (c - '!');
    count++;

    if (count == 5) {
      while (out_pos + 4 > cap) {
        cap = cap * 2;
        uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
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
      uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
      if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
      output = tmp;
    }
    if (count > 1) output[out_pos++] = (uint8_t)((value >> 24) & 0xFF);
    if (count > 2) output[out_pos++] = (uint8_t)((value >> 16) & 0xFF);
    if (count > 3) output[out_pos++] = (uint8_t)((value >> 8) & 0xFF);
  }

  {
  npdf_take_result(out, _Take(output), out_pos); return out->success;
}
}

/* ============================================================
 * ASCIIHexDecode / AHx
 * ============================================================ */
int npdf_decode_asciihex(const uint8_t *__counted_by(size) data, size_t size,
                                        const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  (void)params;
  uint8_t *_Owned _Nullable output = NULL;
  size_t cap = size / 2;
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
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
      npdf_make_result(out, NULL, 0, 0, "ASCIIHexDecode: invalid hex digit"); return out->success;
    }

    if (high_nibble < 0) {
      high_nibble = value;
    } else {
      while (out_pos + 1 > cap) {
        cap = cap * 2;
        uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
        output = tmp;
      }
      output[out_pos++] = (uint8_t)((high_nibble << 4) | value);
      high_nibble = -1;
    }
  }

  if (high_nibble >= 0) {
    while (out_pos + 1 > cap) {
      cap = cap * 2;
      uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
      if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
      output = tmp;
    }
    output[out_pos++] = (uint8_t)(high_nibble << 4);
  }

  {
  npdf_take_result(out, _Take(output), out_pos); return out->success;
}
}

/* ============================================================
 * RunLengthDecode / RL
 * ============================================================ */
int npdf_decode_runlength(const uint8_t *__counted_by(size) data, size_t size,
                                         const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  (void)params;
  uint8_t *_Owned _Nullable output = NULL;
  size_t cap;
  if (!npdf_size_mul(size, 2, &cap)) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
  }
  if (cap < 16) cap = 16;
  output = (uint8_t *)malloc(cap);
  if (!output) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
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
        npdf_make_result(out, NULL, 0, 0, "RunLengthDecode: Unexpected end of data"); return out->success;
      }
      while (out_pos + count > cap) {
        if (cap >= K_MAX_DECODED_SIZE) {
          free(output);
          npdf_make_result(out, NULL, 0, 0, "RunLengthDecode: output exceeds size limit"); return out->success;
        }
        cap = cap * 2;
        uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
        output = tmp;
      }
      npdf_memcpy_bytes(&output[out_pos], &data[pos], count);
      out_pos += count;
      pos += count;
    } else {
      if (pos >= size) {
        free(output);
        npdf_make_result(out, NULL, 0, 0, "RunLengthDecode: Unexpected end of data"); return out->success;
      }
      uint8_t byte = data[pos++];
      size_t count = 257 - length;
      while (out_pos + count > cap) {
        if (cap >= K_MAX_DECODED_SIZE) {
          free(output);
          npdf_make_result(out, NULL, 0, 0, "RunLengthDecode: output exceeds size limit"); return out->success;
        }
        cap = cap * 2;
        uint8_t *_Owned tmp = (uint8_t *)realloc(output, cap);
        if (!tmp) { npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success; }
        output = tmp;
      }
      npdf_memset_bytes(&output[out_pos], byte, count);
      out_pos += count;
    }
  }

  {
  npdf_take_result(out, _Take(output), out_pos); return out->success;
}
}
/* ============================================================
 * LZWDecode / LZW
 * ============================================================ */

typedef struct {
  const uint8_t *_Unchecked data;
  size_t size;
  size_t pos;
  int bit_pos;
  uint32_t bit_buffer;
} LZWDecoder;

__unsafe static int lzw_fill_buffer(LZWDecoder *dec) {
  if (dec->pos >= dec->size) {
    return 0;
  }
  const uint8_t *__bidi_indexable d = NPDF_VIEW(const uint8_t *, dec->data, dec->size);
  dec->bit_buffer = (dec->bit_buffer << 8) | d[dec->pos++];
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

__unsafe int npdf_decode_lzw(const uint8_t *__counted_by(size) data, size_t size,
                                   const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  npdf_decode_result error_result = {0};
  error_result.success = 0;
  /* /EarlyChange (default 1): widen the code one entry early, as TIFF LZW
   * encoders do; 0 widens when the table is full (ISO 32000-1 7.4.4.3). */
  const int early = params ? (params->early_change ? 1 : 0) : 1;

  if (!data || size == 0) {
    error_result.error = "LZWDecode: empty input";
    return npdf_move_result(out, &error_result);
  }

  const int CLEAR_CODE = 256;
  const int EOD_CODE = 257;
  const int FIRST_CODE = 258;
  const int MAX_CODES = 4096;

  /* Dictionary: MAX_CODES entries, each a malloc'd byte string. */
  uint8_t *_Owned _Nullable *dict = (uint8_t *_Owned _Nullable *)calloc(MAX_CODES, sizeof(uint8_t *));
  if (!dict) {
    error_result.error = "out of memory";
    return npdf_move_result(out, &error_result);
  }
  int *dict_len = (int *)calloc(MAX_CODES, sizeof(int));
  if (!dict_len) {
    free(dict);
    error_result.error = "out of memory";
    return npdf_move_result(out, &error_result);
  }

  for (int i = 0; i < 256; ++i) {
    dict[i] = (uint8_t *)malloc(1);
    if (!dict[i]) {
      for (int j = 0; j < i; ++j) free(_Take(dict[j]));
      free(dict);
      free(dict_len);
      error_result.error = "out of memory";
      return npdf_move_result(out, &error_result);
    }
    { uint8_t *di = dict[i]; if (di) di[0] = (uint8_t)i; }
    dict_len[i] = 1;
  }

  size_t out_cap = size * 4 < 16 ? 16 : size * 4;
  uint8_t *_Owned _Nullable output = (uint8_t *)malloc(out_cap);
  if (!output) {
    for (int j = 0; j < 256; ++j) free(_Take(dict[j]));
    free(dict);
    free(dict_len);
    error_result.error = "out of memory";
    return npdf_move_result(out, &error_result);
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
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
      free(dict);
      free(dict_len);
      free(output);
      error_result.error = "LZWDecode: truncated data";
      return npdf_move_result(out, &error_result);
    }

    if (code == EOD_CODE) {
      break;
    }
    if (code == CLEAR_CODE) {
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
      for (int j = 0; j < 256; ++j) {
        dict[j] = (uint8_t *)malloc(1);
        if (!dict[j]) {
          for (int k = 0; k < j; ++k) free(_Take(dict[k]));
          free(dict);
          free(dict_len);
          free(output);
          error_result.error = "out of memory";
          return npdf_move_result(out, &error_result);
        }
        { uint8_t *dj = dict[j]; if (dj) dj[0] = (uint8_t)j; }
        dict_len[j] = 1;
      }
      next_code = FIRST_CODE;
      code_size = 9;
      old_code = -1;
      continue;
    }

    const uint8_t *_Nullable _Unchecked string_ptr;
    int string_len;
    uint8_t *_Owned _Nullable special_tmp = NULL;

    if (code < next_code) {
      string_ptr = dict[code];
      string_len = dict_len[code];
    } else if (code == next_code && old_code != -1) {
      /* Special case: code == next_code */
      string_len = dict_len[old_code];
      if (string_len + 1 >= MAX_CODES) {
        /* Extremely long string; treat as failure. */
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "LZWDecode: invalid code";
        return npdf_move_result(out, &error_result);
      }
      /* Append first byte of old string to itself. */
      special_tmp = (uint8_t *)malloc((size_t)string_len + 1);
      if (!special_tmp) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
        free(dict);
        free(dict_len);
        free(output);
        error_result.error = "out of memory";
        return npdf_move_result(out, &error_result);
      }
      npdf_memcpy_single(special_tmp, dict[old_code], (size_t)string_len);
      special_tmp[string_len] = special_tmp[0];
      string_ptr = special_tmp;
      string_len = string_len + 1;
    } else {
      for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
      free(dict);
      free(dict_len);
      free(output);
      error_result.error = "LZWDecode: invalid code";
      return npdf_move_result(out, &error_result);
    }

    while (out_pos + (size_t)string_len > out_cap) {
      if (out_cap >= K_MAX_DECODED_SIZE) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
        free(dict);
        free(dict_len);
        free(output);
        { uint8_t *_Owned _Nullable t = _Take(special_tmp); free(t); }
        error_result.error = "LZWDecode: output exceeds size limit";
        return npdf_move_result(out, &error_result);
      }
      size_t new_cap = out_cap * 2;
      uint8_t *_Owned tmp = (uint8_t *)realloc(output, new_cap);
      if (!tmp) {
        for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
        free(dict);
        free(dict_len);
        { uint8_t *_Owned _Nullable t = _Take(special_tmp); free(t); }
        error_result.error = "out of memory";
        return npdf_move_result(out, &error_result);
      }
      output = tmp;
      out_cap = new_cap;
    }
    { npdf_memcpy_single(&output[out_pos], string_ptr, (size_t)string_len); }
    out_pos += (size_t)string_len;

    if (old_code != -1) {
      /* dict[next_code] = dict[old_code] + string[0] */
      if (next_code < MAX_CODES) {
        size_t base_len = (size_t)dict_len[old_code];
        uint8_t *entry = (uint8_t *)malloc(base_len + 1);
        if (!entry) {
          for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(_Take(dict[j]));
          free(dict);
          free(dict_len);
          free(output);
          { uint8_t *_Owned _Nullable t = _Take(special_tmp); free(t); }
          error_result.error = "out of memory";
          return npdf_move_result(out, &error_result);
        }
        { uint8_t *_Unchecked dc = NULL; { dc = dict[old_code]; } npdf_memcpy_single(entry, dc, base_len); }
        { if (string_ptr) { const uint8_t one = string_ptr[0]; entry[base_len] = one; } }
        dict[next_code] = entry;
        dict_len[next_code] = (int)(base_len + 1);
        next_code++;

        if (next_code + early >= (1 << code_size) && code_size < 12) {
          code_size++;
        }
      }
    }

    old_code = code;

    { uint8_t *_Owned _Nullable t = _Take(special_tmp); free(t); }
  }

  for (int j = 0; j < next_code && j < MAX_CODES; ++j) free(dict[j]);
  free(dict);
  free(dict_len);

  if (!params || params->predictor <= 1 ||
      !(params->predictor == 2 || (params->predictor >= 10 && params->predictor <= 15))) {
    /* No (or an unknown) predictor: the LZW output as is, like FlateDecode. */
    npdf_take_result(out, _Take(output), out_pos);
    return out->success;
  }
  npdf_decode_result pred = {0};
  {
    const uint8_t *__bidi_indexable ov =
        NPDF_VIEW(const uint8_t *, output, out_pos ? out_pos : 1);
    if (params->predictor == 2)
      (void)npdf_decode_predictor_tiff(ov, out_pos, params, &pred);
    else
      (void)npdf_decode_predictor_png(ov, out_pos, params, &pred);
  }
  free(_Take(output));
  if (!pred.success) {
    npdf_free(&pred);
    pred.success = 0;
    pred.error = "LZWDecode: predictor failed";
  }
  return npdf_move_result(out, &pred);
}

/* ============================================================
 * FlateDecode / Fl
 * ============================================================ */

int npdf_decode_flate(const uint8_t *__counted_by(size) data, size_t size,
                                     const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  npdf_decode_result result = {0};
  if (size == 0) {
    result.success = 0;
    result.error = "FlateDecode: empty input data";
    return npdf_move_result(out, &result);
  }

  npdf_flate_out fout = {0};
  npdf_flate_context *_Nullable fctx = NULL;
  __unsafe { fctx = params ? params->flate_context : NULL; }
  if (!npdf_flate_inflate_with_context_hint(
          fctx, data, size,
          params ? params->expected_output_size : 0, &fout)) {
    result.success = 0;
    result.error = "FlateDecode: decompression failed";
    { uint8_t *_Owned _Nullable t = _Take(fout.data); free(t); }
    return npdf_move_result(out, &result);
  }

  if (!params || params->predictor <= 1) {
    result.data = _Take(fout.data);
    result.length = fout.size;
    result.success = 1;
    return npdf_move_result(out, &result);
  }

  uint8_t *_Owned _Nullable raw = _Take(fout.data);
  if (!raw) {
    result.data = NULL;
    result.length = 0;
    result.success = 1;
    return npdf_move_result(out, &result);
  }
  size_t raw_len = fout.size;
  const uint8_t *__counted_by(raw_len) rawv = raw;

  npdf_decode_result pred = {0};
  if (params->predictor == 2) {
    (void)npdf_decode_predictor_tiff(rawv, raw_len, params, &pred);
  } else if (params->predictor >= 10 && params->predictor <= 15) {
    (void)npdf_decode_predictor_png(rawv, raw_len, params, &pred);
  } else {
    /* Unsupported predictor: return raw inflate result. */
    result.data = _Take(raw);
    result.length = raw_len;
    result.success = 1;
    return npdf_move_result(out, &result);
  }
  { uint8_t *_Owned _Nullable t = _Take(raw); free(t); }

  if (!pred.success) {
    npdf_free(&pred);
    pred.success = 0;
    pred.error = "FlateDecode: predictor failed";
    return npdf_move_result(out, &pred);
  }
  return npdf_move_result(out, &pred);
}

/* ============================================================
 * Filter chain dispatch
 * ============================================================ */

/* Runs one filter over a raw cursor. Forges the counted view from the
 * (pointer, length) pair so the caller can carry a plain cursor. */
__unsafe static void npdf_run_filter(const char *__null_terminated name,
                                     const uint8_t *_Nullable _Unchecked cur,
                                     size_t cur_len,
                                     const npdf_decode_params *_Nullable params,
                                     npdf_decode_result *step) {
  const uint8_t *__bidi_indexable c =
      NPDF_VIEW(const uint8_t *, cur, cur_len ? cur_len : 1);
  if (strcmp(name, "FlateDecode") == 0 || strcmp(name, "Fl") == 0) {
    (void)npdf_decode_flate(c, cur_len, params, step);
  } else if (strcmp(name, "ASCII85Decode") == 0 || strcmp(name, "A85") == 0) {
    (void)npdf_decode_ascii85(c, cur_len, params, step);
  } else if (strcmp(name, "ASCIIHexDecode") == 0 || strcmp(name, "AHx") == 0) {
    (void)npdf_decode_asciihex(c, cur_len, params, step);
  } else if (strcmp(name, "LZWDecode") == 0 || strcmp(name, "LZW") == 0) {
    (void)npdf_decode_lzw(c, cur_len, params, step);
  } else if (strcmp(name, "RunLengthDecode") == 0 || strcmp(name, "RL") == 0) {
    (void)npdf_decode_runlength(c, cur_len, params, step);
  } else if (strcmp(name, "DCTDecode") == 0 || strcmp(name, "DCT") == 0 ||
             strcmp(name, "JPXDecode") == 0 || strcmp(name, "Crypt") == 0) {
    npdf_make_result(step, c, cur_len, 1, NULL);
  } else {
    step->success = 0;
    step->error = "Unsupported filter type";
  }
}

int npdf_decode_filter(const uint8_t *__counted_by(input_len) input, size_t input_len,
                       const npdf_filter_chain *_Nullable filter_chain,
                       const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  npdf_decode_result result = {0};
  size_t chain_count = filter_chain ? filter_chain->count : 0;
  if (chain_count > 16) chain_count = 16;

  if (chain_count == 0) {
    npdf_make_result(&result, input, input_len, 1, NULL);
    return npdf_move_result(out, &result);
  }

  /* Seed the chain buffer with an owned copy of the input so every iteration
   * views the same owner (uniform pointer provenance). */
  uint8_t *_Owned _Nullable seed = (uint8_t *)malloc(input_len ? input_len : 1);
  if (!seed) {
    result.success = 0;
    result.error = "out of memory";
    return npdf_move_result(out, &result);
  }
  npdf_seed_copy(seed, input, input_len);
  result.data = seed;
  result.length = input_len;

  for (size_t fi = 0; fi < chain_count; ++fi) {
    const char *__null_terminated name =
        filter_chain ? npdf_name_nt(filter_chain->names[fi]) : NULL;
    if (!name) break;
    if (!result.data) break;
    const uint8_t *__bidi_indexable current = npdf_view(result.data, result.length);
    npdf_decode_result step = {0};
    npdf_run_filter(name, current, result.length, params, &step);
    if (!step.success) {
      { npdf_decode_result _dummy = {0}; npdf_move_result(&_dummy, &result); uint8_t *_Owned _Nullable t = _Take(_dummy.data); free(t); }
      return npdf_move_result(out, &step);
    }
    free(_Take(result.data));
    result.data = _Take(step.data);
    result.length = step.length;
    result.success = step.success;
    result.error = step.error;
  }
  result.success = 1;
  return npdf_move_result(out, &result);
}

/* ============================================================
 * PNG/TIFF Predictor
 * ============================================================ */

int npdf_decode_predictor_tiff(const uint8_t *__counted_by(size) data, size_t size,
                                              const npdf_decode_params *_Nullable params, npdf_decode_result *out) {

  if (size == 0) {
    npdf_make_result(out, data, size, 1, NULL); return out->success;
  }

  uint8_t *_Owned _Nullable output = (uint8_t *)malloc(size);
  if (!output) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
  }
  npdf_memcpy_bytes(output, data, size);

  static const npdf_decode_params default_params = {0};
  const npdf_decode_params *p = params ? params : &default_params;
  int bpp = (p->bits_per_component * p->colors + 7) / 8;
  int bytes_per_row = (p->bits_per_component * p->colors * p->columns + 7) / 8;

  if (bytes_per_row <= 0) {
    free(output);
    npdf_make_result(out, NULL, 0, 0, "Predictor: invalid bytes_per_row"); return out->success;
  }

  int row_count = (int)(size / (size_t)bytes_per_row);
  if (row_count <= 0) {
    free(output);
    npdf_make_result(out, data, size, 1, NULL); return out->success;
  }

  if (p->bits_per_component == 8) {
    for (int row = 0; row < row_count; row++) {
      size_t row_start = (size_t)row * bytes_per_row;
      for (int col = bpp; col < bytes_per_row; col++) {
        output[row_start + col] += output[row_start + col - bpp];
      }
    }
  }

  if (p->bits_per_component == 16) {
    int samples_per_row = p->columns * p->colors;
    for (int row = 0; row < row_count; row++) {
      size_t row_start = (size_t)row * bytes_per_row;
      for (int sample = p->colors; sample < samples_per_row; sample++) {
        size_t offset = row_start + sample * 2;
        size_t prev_offset = row_start + (sample - p->colors) * 2;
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
    result.data = _Take(output);
    result.length = size;
    result.success = 1;
    return npdf_move_result(out, &result);
  }
}

int npdf_decode_predictor_png(const uint8_t *__counted_by(size) data, size_t size,
                                             const npdf_decode_params *_Nullable params, npdf_decode_result *out) {
  static const npdf_decode_params default_params = {0};
  const npdf_decode_params *p = params ? params : &default_params;
  int bpp = (p->bits_per_component * p->colors + 7) / 8;
  int bytes_per_row = (p->bits_per_component * p->colors * p->columns + 7) / 8;

  if (size == 0 || bytes_per_row <= 0) {
    npdf_make_result(out, data, size, 1, NULL); return out->success;
  }

  int row_count = (int)(size / ((size_t)bytes_per_row + 1));
  if (row_count <= 0) {
    npdf_make_result(out, data, size, 1, NULL); return out->success;
  }

  size_t out_size = (size_t)row_count * bytes_per_row;
  uint8_t *_Owned _Nullable output = (uint8_t *)malloc(out_size);
  if (!output) {
    npdf_make_result(out, NULL, 0, 0, "out of memory"); return out->success;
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
          npdf_make_result(out, NULL, 0, 0, "Predictor: unknown PNG filter"); return out->success;
      }
      output[(size_t)row * bytes_per_row + col] = val;
    }
  }

  {
    npdf_decode_result result = {0};
    result.data = _Take(output);
    result.length = out_size;
    result.success = 1;
    return npdf_move_result(out, &result);
  }
}
