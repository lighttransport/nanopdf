/* SPDX-License-Identifier: Apache-2.0
 * Plain-C ABI declarations for nc_rsa.h: nc_rsa.c is host-compiled into
 * npdf-sign-crypto in Safe-C builds (like nc_pkcs12_sign.h). */
#ifndef FUZZ_NC_RSA_LEGACY_H_
#define FUZZ_NC_RSA_LEGACY_H_

#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif
#include "ncrypto/nc_rsa.h"
#if defined(__SAFE_C__)
#pragma clang safe_c types
#endif

#endif /* FUZZ_NC_RSA_LEGACY_H_ */
