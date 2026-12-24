/* SPDX-License-Identifier: Apache-2.0
 * ECDSA known-answer tests: verification (OpenSSL-generated), signing (RFC 6979). */

#include <stdint.h>

#include "ncrypto/nc_ecc.h"
#include "ncrypto/nc_hash.h"
#include "ncrypto/nc_test.h"

/* RFC 6979 A.2.5 and A.2.6, message "sample". */
static void test_sign(void) {
  static const uint8_t msg[6] = {'s', 'a', 'm', 'p', 'l', 'e'};
  uint8_t hash[64], r[48], s[48], pub[97];
  nc_ec_privkey k = {0};
  k.curve = nc_curve_p256();
  k.valid = 1;
  nc_test_from_hex("c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721", k.d);
  nc_sha256(msg, sizeof(msg), hash);
  NC_CHECK(nc_ecdsa_sign(&k, hash, 32, r, s) == 1);
  NC_CHECK_EQ_HEX(r, 32, "efd48b2aacb6a8fd1140dd9cd45e81d69d2c877b56aaf991c34d0ea84eaf3716");
  NC_CHECK_EQ_HEX(s, 32, "f7cb1c942d657c41d436c7a1b6e29f65f3e900dbb9aff4064dc4ab2f843acda8");
  NC_CHECK(nc_ec_public_point(&k, pub) == 65);
  NC_CHECK_EQ_HEX(pub + 1, 32,
                  "60fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb6");
  NC_CHECK(nc_ecdsa_verify(k.curve, pub, 65, hash, 32, r, 32, s, 32) == 1);

  k.curve = nc_curve_p384();
  nc_test_from_hex("6b9d3dad2e1b8c1c05b19875b6659f4de23c3b667bf297ba9aa47740787137d8"
                   "96d5724e4c70a825f872c9ea60d2edf5", k.d);
  nc_sha384(msg, sizeof(msg), hash);
  NC_CHECK(nc_ecdsa_sign(&k, hash, 48, r, s) == 1);
  NC_CHECK_EQ_HEX(r, 48, "94edbb92a5ecb8aad4736e56c691916b3f88140666ce9fa73d64c4ea95ad133c"
                         "81a648152e44acf96e36dd1e80fabe46");
  NC_CHECK_EQ_HEX(s, 48, "99ef4aeb15f178cea1fe40db2603138f130e740a19624526203b6351d0a3a94f"
                         "a329c145786e679e7b82c71a38628ac8");
  NC_CHECK(nc_ec_public_point(&k, pub) == 97);
  NC_CHECK(nc_ecdsa_verify(k.curve, pub, 97, hash, 48, r, 48, s, 48) == 1);
}

int main(void) {
  test_sign();
  /* ---- P-256 / SHA-256 ---- */
  {
    uint8_t pub[128], hash[64], r[64], s[64];
    size_t publen, hashlen, rlen, slen;
    publen = nc_test_from_hex(
        "04fbf4ebfd3e1b9e4003751414eeb081550c9a420676bc64f5ee4a3f02611f0197"
        "63d5233410d99afed1a30b4689231857b861e38e1466c64e6cb7853b061ed194",
        pub);
    hashlen = nc_test_from_hex(
        "8ab884083c0fa6cdd345fca442b693fe6a76749b2003da8d9b955d47ca856189",
        hash);
    rlen = nc_test_from_hex(
        "e7c360ad8cf41293e727a18658a6faa615b95efb3de3cba6b518349e3e51d0cc", r);
    slen = nc_test_from_hex(
        "9ea213d898c4d01e271770ed48477a78fad2320dff65cd389b78f41d9bd6dba3", s);

    NC_CHECK(publen == 65 && hashlen == 32 && rlen == 32 && slen == 32);
    NC_CHECK_EQ_HEX(
        r, rlen,
        "e7c360ad8cf41293e727a18658a6faa615b95efb3de3cba6b518349e3e51d0cc");
    NC_CHECK(nc_ecdsa_verify(nc_curve_p256(), pub, publen, hash, hashlen, r,
                             rlen, s, slen) == 1);

    /* Flip hash[0] -> invalid. */
    hash[0] ^= 0xFF;
    NC_CHECK(nc_ecdsa_verify(nc_curve_p256(), pub, publen, hash, hashlen, r,
                             rlen, s, slen) == 0);
    hash[0] ^= 0xFF;  /* restore */

    /* Flip an r byte -> invalid. */
    r[0] ^= 0xFF;
    NC_CHECK(nc_ecdsa_verify(nc_curve_p256(), pub, publen, hash, hashlen, r,
                             rlen, s, slen) == 0);
    r[0] ^= 0xFF;  /* restore */
  }

  /* ---- P-384 / SHA-384 ---- */
  {
    uint8_t pub[128], hash[64], r[64], s[64];
    size_t publen, hashlen, rlen, slen;
    publen = nc_test_from_hex(
        "04ef2c299ddb626105c55f97690dc1c0d2d002dc430872cefed2cf16fc3b8b9950"
        "3a14d77fe60449c0d985e8f931295b32a57de9d5d854962221564141dfcaf47bf"
        "2aac7531cf40a0d92d8d31169cc7647bd2673829bc891bcdac9271484cf9906",
        pub);
    hashlen = nc_test_from_hex(
        "03261e554e45676cfcc1f3c10c0be61bef26b687ea8afda221736ef3966c5133a1"
        "78f1701a2923cd8cab92799158bffb",
        hash);
    rlen = nc_test_from_hex(
        "ec59feed9c6e0027a042d19c96e80e21e5404aebc2d777b233da23a6b0b75eecf3"
        "ca44213274667731ecf557f326cb08",
        r);
    slen = nc_test_from_hex(
        "acf51b385b03c0d4a5447b6212ebe62ab62afa795fd4a33489062cbfeed3c1fe01"
        "5e6bea50d111f6e218ec6bbddbceb3",
        s);

    NC_CHECK(publen == 97 && hashlen == 48 && rlen == 48 && slen == 48);
    NC_CHECK(nc_ecdsa_verify(nc_curve_p384(), pub, publen, hash, hashlen, r,
                             rlen, s, slen) == 1);

    /* Flip an s byte -> invalid. */
    s[0] ^= 0xFF;
    NC_CHECK(nc_ecdsa_verify(nc_curve_p384(), pub, publen, hash, hashlen, r,
                             rlen, s, slen) == 0);
    s[0] ^= 0xFF;  /* restore */
  }

  return nc_test_report();
}
