/* SPDX-License-Identifier: MIT
 * npdf-truetype.c — stb_truetype implementation for the pure-C11 core
 *
 * stb_truetype is public-domain (Sean Barrett). This TU instantiates the
 * single-file implementation so npdf-render can rasterize glyphs.
 */
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "stb_truetype.h"
