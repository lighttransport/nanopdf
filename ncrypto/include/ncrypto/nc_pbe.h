/* SPDX-License-Identifier: Apache-2.0
 * Password-based decryption as in PKCS#12 files: PBES2 (see nc_rsa.h) and the
 * older schemes with SHA-1 and 3DES or RC2. Those are weak and only for reading
 * files that exist; nothing here encrypts. */
#ifndef NCRYPTO_NC_PBE_H_
#define NCRYPTO_NC_PBE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Most rounds of key derivation that are accepted, as a file chooses them. */
#ifndef NC_PBE_MAX_ITERATIONS
#define NC_PBE_MAX_ITERATIONS 2000000u
#endif

/* Decrypt with the scheme in @algid, the content of an AlgorithmIdentifier.
 * @password is UTF-8. Returns the length without padding, -1 on error; @out needs
 * room for @enclen bytes. */
int nc_pbe_decrypt(const uint8_t* algid, size_t algidlen, const uint8_t* enc,
                   size_t enclen, const char* password, uint8_t* out, size_t outcap);

/* The same for an EncryptedPrivateKeyInfo (PKCS#8). */
int nc_pbe_decrypt_pkcs8(const uint8_t* der, size_t len, const char* password,
                         uint8_t* out, size_t outcap);

/* 3DES (EDE, three keys) in CBC mode, without removing the padding. @len is a
 * multiple of 8. Returns 0 on success. */
int nc_des3_cbc_decrypt(const uint8_t key[24], const uint8_t iv[8], const uint8_t* in,
                        size_t len, uint8_t* out);

/* RC2 (RFC 2268) in CBC mode; the effective key length is that of the key, 1 to 16
 * bytes. */
int nc_rc2_cbc_decrypt(const uint8_t* key, size_t keylen, const uint8_t iv[8],
                       const uint8_t* in, size_t len, uint8_t* out);

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_PBE_H_ */
