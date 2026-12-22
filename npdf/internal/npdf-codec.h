/* SPDX-License-Identifier: Apache-2.0
 * npdf-codec.h — allocation context shared by the pure-C image codecs
 * (JBIG2, JPX). The allocator is pluggable so the C API (src/c) can build the
 * same decoder sources against its own nanopdf_allocator; nanopdf-c uses libc.
 */
#ifndef NPDF_CODEC_H_
#define NPDF_CODEC_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NPDF_CODEC_EXTERNAL: the embedding library (the C API in src/c) maps
 * npdf_codec_ctx / npdf_codec_allocator / npdf_codec_{alloc,realloc,free} onto
 * its own layout-compatible types and functions via macros before including
 * the codec sources; nothing below is declared in that mode. */
#ifndef NPDF_CODEC_EXTERNAL
typedef struct npdf_codec_allocator {
  void *user_data;
  void *(*alloc)(void *user_data, size_t size);
  void *(*realloc)(void *user_data, void *ptr, size_t size);
  void (*free)(void *user_data, void *ptr);
} npdf_codec_allocator;

typedef struct npdf_codec_ctx {
  npdf_codec_allocator allocator; /* all-NULL members = libc malloc/realloc/free */
} npdf_codec_ctx;

void npdf_codec_ctx_init(npdf_codec_ctx *ctx);
void *npdf_codec_alloc(const npdf_codec_allocator *a, size_t size);
void *npdf_codec_realloc(const npdf_codec_allocator *a, void *ptr, size_t size);
void npdf_codec_free(const npdf_codec_allocator *a, void *ptr);
#endif /* NPDF_CODEC_EXTERNAL */

#ifdef __cplusplus
}
#endif
#endif /* NPDF_CODEC_H_ */
