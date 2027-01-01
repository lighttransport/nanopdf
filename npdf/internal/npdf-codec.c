/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-codec.h"

#include <stdlib.h>
#include <string.h>

void npdf_codec_ctx_init(npdf_codec_ctx *ctx) {
  if (!ctx) return;
  ctx->allocator.user_data = NULL;
  ctx->allocator.alloc = NULL;
  ctx->allocator.realloc = NULL;
  ctx->allocator.free = NULL;
}
void *_Owned _Nullable npdf_codec_alloc(const npdf_codec_allocator *a, size_t size) {
  if (size == 0) size = 1;
  if (a && a->alloc) return a->alloc(a->user_data, size);
  return malloc(size);
}
__unsafe void *_Owned _Nullable npdf_codec_realloc(const npdf_codec_allocator *a,
                                          void *_Owned _Nullable ptr, size_t size) {
  if (size == 0) size = 1;
  if (!ptr) {
    if (a && a->alloc) return a->alloc(a->user_data, size);
    return malloc(size);
  }
  if (a && a->realloc) {
    void *_Owned _Nullable __single grown = a->realloc(a->user_data, ptr, size);
    if (!grown) {
      if (a->free) a->free(a->user_data, ptr);
      else free(ptr);
    }
    return grown;
  }
  void *_Owned _Nullable __single grown = realloc(ptr, size);
  if (!grown) free(ptr);
  return grown;
}
void npdf_codec_free(const npdf_codec_allocator *a, void *_Owned _Nullable ptr) {
  if (!ptr) return;
  if (a && a->free) {
    a->free(a->user_data, ptr);
    return;
  }
  free(ptr);
}
