/* SPDX-License-Identifier: Apache-2.0
 * npdf-ncrypto-legacy.h — include ncrypto without Safe-C ABI tags.
 *
 * The ncrypto AES/SHA TUs are vendored and compiled with the host C compiler
 * in Safe-C builds; marking the declarations legacy lets checked TUs call
 * them without Safe-C cross-TU type-tag symbols.
 */
#ifndef NPDF_NCRYPTO_LEGACY_H_
#define NPDF_NCRYPTO_LEGACY_H_
#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif
#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"
#endif
