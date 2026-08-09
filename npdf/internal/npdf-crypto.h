/* SPDX-License-Identifier: Apache-2.0
 * npdf-crypto.h — Pure C11 crypto routing layer (bridges C API to ncrypto)
 *
 * This header defines the C API crypto types and replaces the old
 * nanopdf_crypto.h. All operations are routed through ncrypto
 * (except MD5 and RC4 which are retained inline).
 */
#ifndef NANOPDF_CRYPTO_H_
#define NANOPDF_CRYPTO_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MD5 context */
typedef struct npdf_md5 npdf_md5;

/* RC4 context */
typedef struct npdf_rc4 npdf_rc4;

/* AES context (unified for AES-128 and AES-256 via ncrypto) */
typedef struct npdf_aes npdf_aes;

/* RSA contexts (wrapping ncrypto types) */
typedef struct npdf_rsa_pubkey npdf_rsa_pubkey;
typedef struct npdf_rsa_privkey npdf_rsa_privkey;

/* CMS types */
typedef struct npdf_buf npdf_buf;
typedef int (*npdf_tsa_cb)(const uint8_t* signature, size_t sig_len,
                           npdf_buf* token_out, void* user);
typedef struct npdf_cms_verify_info npdf_cms_verify_info;

/* --- MD5 --- */
void npdf_md5_init(npdf_md5* md5);
void npdf_md5_update(npdf_md5* md5, const uint8_t* data, size_t len);
void npdf_md5_final(npdf_md5* md5, uint8_t out[16]);
void npdf_md5_hash(const uint8_t* data, size_t len, uint8_t out[16]);

/* --- SHA families --- */
void npdf_sha256_hash(const uint8_t* data, size_t len, uint8_t out[32]);
void npdf_sha384_hash(const uint8_t* data, size_t len, uint8_t out[48]);
void npdf_sha512_hash(const uint8_t* data, size_t len, uint8_t out[64]);

/* --- RC4 --- */
void npdf_rc4_init(npdf_rc4* rc4, const uint8_t* key, size_t keylen);
void npdf_rc4_crypt(npdf_rc4* rc4, uint8_t* data, size_t len);

/* --- AES --- */
int npdf_aes128_set_key(npdf_aes* aes, const uint8_t* key);
int npdf_aes256_set_key(npdf_aes* aes, const uint8_t* key);
void npdf_aes128_encrypt_block(const npdf_aes* aes, const uint8_t in[16],
                               uint8_t out[16]);
void npdf_aes256_encrypt_block(const npdf_aes* aes, const uint8_t in[16],
                               uint8_t out[16]);
int npdf_aes_cbc_encrypt(const uint8_t* key, size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, size_t inlen, uint8_t* out);
int npdf_aes_cbc_decrypt(const uint8_t* key, size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, size_t inlen, uint8_t* out);

/* --- PKCS#7 --- */
int npdf_pkcs7_unpad(const uint8_t* data, size_t len, size_t block_size,
                     size_t* out_len);

/* --- RSA --- */
int npdf_rsa_parse_privkey_der(npdf_rsa_privkey* key, const uint8_t* der,
                               size_t len);
int npdf_rsa_sign_sha256(const npdf_rsa_privkey* key, const uint8_t hash[32],
                         uint8_t* sig);
int npdf_rsa_verify_pkcs1v15(const npdf_rsa_pubkey* key, const uint8_t* sig,
                             size_t sig_len, const uint8_t* digest_info,
                             size_t di_len);

/* --- CMS --- */
int npdf_cms_build_signed_data(npdf_buf* out, const uint8_t* content,
                               size_t content_len, const uint8_t* signer_cert,
                               size_t signer_cert_len,
                               const uint8_t* const* chain,
                               const size_t* chain_lens, int chain_n,
                               const npdf_rsa_privkey* key,
                               const char* signing_time_utc,
                               npdf_tsa_cb tsa, void* tsa_user);
int npdf_cms_verify_signed_data(npdf_cms_verify_info* info, const uint8_t* cms_der,
                                size_t cms_len, const uint8_t* content,
                                size_t content_len);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_CRYPTO_H_ */
