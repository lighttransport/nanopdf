/* SPDX-License-Identifier: Apache-2.0
 * Safe-C annotation fallbacks for the public ncrypto headers.
 *
 * Under safecc (__SAFE_C__) the compiler's own annotation macros are used.
 * Plain C11 and C++ compilers see the annotations disappear, so these headers
 * stay usable from the C++ core and from the still host-compiled crypto TUs.
 */
#ifndef NCRYPTO_NC_SAFEC_H_
#define NCRYPTO_NC_SAFEC_H_

#if !defined(__SAFE_C__)
#ifndef __counted_by
#define __counted_by(N)
#endif
#ifndef __counted_by_or_null
#define __counted_by_or_null(N)
#endif
#ifndef __sized_by
#define __sized_by(N)
#endif
#ifndef __sized_by_or_null
#define __sized_by_or_null(N)
#endif
#ifndef _Nullable
#define _Nullable
#endif
#ifndef _Owned
#define _Owned
#endif
#ifndef _Unchecked
#define _Unchecked
#endif
#ifndef __unsafe
#define __unsafe
#endif
#endif /* !__SAFE_C__ */

#endif /* NCRYPTO_NC_SAFEC_H_ */
