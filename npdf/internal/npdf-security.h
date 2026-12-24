/* SPDX-License-Identifier: Apache-2.0
 * npdf-security.h — Pure C11 standard security handler (port of pdf-security.cc)
 *
 * Handles PDF encryption: /Encrypt dictionary parsing, file encryption key
 * derivation (Algorithms 2, 2.A, 2.B), password authentication, and
 * stream and string decryption (RC4-40/128, AES-128-CBC, AES-256-CBC).
 */
#ifndef NANOPDF_SECURITY_H_
#define NANOPDF_SECURITY_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-object.h"
#include "npdf-safec.h"
#include "npdf-text-util.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_document npdf_document;

typedef enum {
  NPDF_ENC_NONE = 0,
  NPDF_ENC_RC4_40,
  NPDF_ENC_RC4_128,
  NPDF_ENC_AES_128,
  NPDF_ENC_AES_256
} npdf_enc_algorithm;

/* A named crypt filter (CF dict entry). */
typedef struct {
  char name[32];
  char cfm[16]; /* None / V2 / AESV2 / AESV3 */
  int length;   /* 0 = unspecified */
} npdf_crypt_filter;

#define NPDF_SECURITY_MAX_CF 8
#define NPDF_SECURITY_MAX_ID 64

typedef struct {
  int version; /* V */
  int revision; /* R */
  int key_bits; /* Length in bits */
  uint32_t permissions; /* P */
  int encrypt_metadata;
  uint8_t o[48];
  size_t o_len;
  uint8_t u[48];
  size_t u_len;
  uint8_t oe[32];
  size_t oe_len;
  uint8_t ue[32];
  size_t ue_len;
  uint8_t perms[16];
  size_t perms_len;
  char stm_f[32]; /* default stream crypt filter name */
  char str_f[32]; /* default string crypt filter name */
  npdf_crypt_filter cf[NPDF_SECURITY_MAX_CF];
  size_t cf_count;
} npdf_encrypt_dict;

typedef struct npdf_security {
  int authenticated;
  int owner; /* by the owner password */
  npdf_enc_algorithm algorithm;
  uint8_t file_key[32];
  size_t file_key_len;
  uint8_t file_id[NPDF_SECURITY_MAX_ID];
  size_t file_id_len;
  npdf_encrypt_dict dict;
} npdf_security;

/* Parse /Encrypt and authenticate with `password` (UTF-8), as the owner's or
 * the user's, or else with the empty one. Returns 1 when the document is
 * unencrypted or authentication succeeded. */
int npdf_security_init(npdf_security *sec, npdf_document *doc,
                       const char *__null_terminated password);

/* Passwords (UTF-8) for a file that is to be encrypted with AES-256. The user's opens the
 * file with `permissions` (/P: see npdf_document_permissions()), and "" is no password;
 * the owner's allows everything, and "" is the same as the user's. At most 127 bytes of
 * each count. */
typedef struct {
  const char *_Nullable _Unchecked __null_terminated user_password; /* NULL is "" */
  const char *_Nullable _Unchecked __null_terminated owner_password;
  uint32_t permissions;
  uint8_t random[32]; /* unpredictable, and new each time: from the operating system */
} npdf_new_passwords;

/* Make the encryption state for a new file. Returns 0 without any password, without random
 * bytes and when out of memory. */
int npdf_security_create(npdf_security *sec, const npdf_new_passwords *passwords);

/* Append the /Encrypt dictionary of a state from npdf_security_create(). */
int npdf_security_put_dict(const npdf_security *sec, npdf_buffer *out);

/* The encryption state of a document, for as long as that is open. */
const npdf_security *npdf_document_security(const npdf_document *doc);

/* Decrypt a stream's bytes for obj_num/gen with the given crypt filter name
 * ("" uses /StmF). Allocates *out (free() it). Returns 1
 * on success, 0 on failure (caller should use the raw bytes). */
int npdf_security_decrypt_stream(const npdf_security *sec,
                                 const uint8_t *__counted_by(size) data,
                                 size_t size, uint32_t obj_num, uint16_t gen,
                                 const char *__null_terminated _Noescape crypt_filter_name,
                                 uint8_t *_Owned _Nullable *out,
                                 size_t *out_size);

/* Decrypt every string inside `v`, which was read directly from object
 * obj_num/gen (strings in object streams are not encrypted one by one).
 * `depth` starts at 0. Returns 0 when out of memory. */
int npdf_security_decrypt_strings(const npdf_security *sec, npdf_value *v,
                                  uint32_t obj_num, uint16_t gen, int depth);

/* The reverse: encrypt data that object obj_num/gen will hold, so that the file's
 * passwords keep working. `serial` tells several pieces in one object apart. */
int npdf_security_encrypt(const npdf_security *sec, const uint8_t *__counted_by(size) data,
                          size_t size, uint32_t obj_num, uint16_t gen,
                          const char *__null_terminated _Noescape crypt_filter_name, uint64_t serial,
                          uint8_t *_Owned _Nullable *out, size_t *out_size);
int npdf_security_encrypt_strings(const npdf_security *sec, npdf_value *v,
                                  uint32_t obj_num, uint16_t gen);

/* Whether the data of a stream with this dictionary is encrypted, and the crypt
 * filter it names, or "". */
int npdf_security_stream_filter(const npdf_security *sec, const npdf_value *dict,
                                char name[32]);

/* Whether a given named crypt filter uses the Identity algorithm. */
int npdf_security_filter_is_identity(const npdf_security *sec,
                                     const char *name);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_SECURITY_H_ */
