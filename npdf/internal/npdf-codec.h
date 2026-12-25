/* SPDX-License-Identifier: Apache-2.0
 * npdf-codec.h — allocation context shared by the pure-C image codecs
 * (JBIG2, JPX). The allocator is pluggable so the C API (src/c) can build the
 * same decoder sources against its own nanopdf_allocator; nanopdf-c uses libc.
 */
#ifndef NPDF_CODEC_H_
#define NPDF_CODEC_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NPDF_CODEC_EXTERNAL: the embedding library (the C API in src/c) maps
 * npdf_codec_ctx / npdf_codec_allocator / npdf_codec_{alloc,realloc,free} onto
 * its own layout-compatible types and functions via macros before including
 * the codec sources; nothing below is declared in that mode. */
#ifndef NPDF_CODEC_EXTERNAL
typedef struct npdf_codec_allocator {
  void *_Unchecked _Nullable user_data; /* opaque, owned by the caller of the decoder */
  void *_Owned _Nullable (*_Nullable alloc)(void *_Unchecked _Nullable user_data, size_t size);
  void *_Owned _Nullable (*_Nullable realloc)(void *_Unchecked _Nullable user_data,
                                              void *_Owned _Nullable ptr, size_t size);
  void (*_Nullable free)(void *_Unchecked _Nullable user_data, void *_Owned ptr);
} npdf_codec_allocator;

typedef struct npdf_codec_ctx {
  npdf_codec_allocator allocator; /* all-NULL members = libc malloc/realloc/free */
} npdf_codec_ctx;

void npdf_codec_ctx_init(npdf_codec_ctx *ctx);
void *_Owned _Nullable npdf_codec_alloc(const npdf_codec_allocator *a, size_t size);
void *_Owned _Nullable npdf_codec_realloc(const npdf_codec_allocator *a,
                                          void *_Owned _Nullable ptr, size_t size);
void npdf_codec_free(const npdf_codec_allocator *a, void *_Owned _Nullable ptr);
#endif /* NPDF_CODEC_EXTERNAL */

#ifdef __cplusplus
}
#endif
#endif /* NPDF_CODEC_H_ */
