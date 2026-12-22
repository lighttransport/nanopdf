/* SPDX-License-Identifier: Apache-2.0
 * sign_cms_helper.c — test-only CMS signing/verification for
 * test_nanopdf_sign.c, on ncrypto (host-compiled like vendored code). The
 * key and certificate are the throwaway test pair from ncrypto/tests.
 */
#include "sign_cms_helper.h"

#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_cms.h"
#include "ncrypto/nc_rsa.h"

static const char* kKeyPem =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSkAgEAAoIBAQCV1/53XI0Ms7C2\n"
    "h3GqpHxt8fHjCAsucSCv40fTLf2yR+5Iwa63gZZekLTWy0aXYA+D4QfeUpVB+0VX\n"
    "ENtYHcpzodWbiFhgiAYRss4SIFxYVBknVK5Yrdu3jpS67HI2gdlU3lkgpkzClZWV\n"
    "hCDCnMT9UVIlsNPav4tIeI/bPWhC6arBi+t8I4H4qN3pOheRGn63U1QZe//SfYUJ\n"
    "Co3UkaWck/81iJJOFOvmfzV6ybfFABCq7Qv3lG9opZuRgI2iOyZx4SIq4gKasTrG\n"
    "n2NOlMy3MyT4Ifgb1m3ebNVA1Kmd0phC87AHXcdf6i/mma1WJQLZi08ClPLfpat6\n"
    "X1KnLZD/AgMBAAECggEAGiQ8G0PUwb4JmtaHYI9gu+elXQfWt4v5+WWL7s5Lv9In\n"
    "wp6zpgUgIDBbtEtzbc5O9qGIN2Ot8XxuTPG+aqGL4998fi1rya+Ba44HwIbPxYMq\n"
    "fj+aSRNPzTa9QN0mUdcWfOVrpDQPGTVyisqp0nn6Lf2FeNjgJP4cxRBvfH66lU2d\n"
    "TVpCiKgimIJxMYJ4ADNR5s8IuqzaxrPP/n+e3xntY7Qib0bf9P1kvnGMTKYQDQxM\n"
    "2+Axc4g20cfwKXddn+2QYErwCe6FkfF1YbIBQC8Dl5BWOfXtRia7uakftT/gkJb1\n"
    "M2eLjbcvOVIirlJgDxdpmRcWpUgAiw60c8SRZrnKvQKBgQDPrvpEok2a1subflPP\n"
    "y375u0SvV5ZjkU++Z073g24w1EApdZ0DQyNwMmUpREw6XBWNhw73NX7Vyt4W5nVN\n"
    "kOiIq/z+5OiEO1pL5t1DOsafzNFZxQNXBJAUXmQNrAaSDWVcfiFpco7XRtc4SFOo\n"
    "vi2dCvXDJ7MZoR5UgBAdSZer1QKBgQC4tD+MhZDSr8jeVXUHnqnbsxPK4iu0VYp0\n"
    "0lnPu2V5bPOy7Gn95n7C1IFXEhBu6NuaNZxV8U1JxcBmPebO1UdemhPSYURd7foE\n"
    "YGSz6qVfwyT/WfDqA7d36Jm/s+Riw0wLYuoCqmBJQZTUyoEes5XlCkAQ3iXc+2tU\n"
    "R8SysF6XgwKBgDKCiOWWX69v3BcWM0YPZPNRw1OtxqqylaVmNMNn2K3RgUVUEHrR\n"
    "olXQO+A8dxmeebNxDIe9H/rZGwiQxii2PIe45JANlitK0Bwzqs6GBfapdqURkE1i\n"
    "k7QQfN8CXpq43VUQbAncTbc3yHIszQP2NNvD5Z+wERQDpn/Aoaqt0lB9AoGBAJW5\n"
    "H06EsvnmntiDw4MyvZQnXOL4Zd8f/EVogn8e9Eny5LVkaSL1Jko+wr3XGdUeE221\n"
    "CY6tNS6ZC7aVdTSytNDd6zV9vVK65xGHJfqmOfofkS0hNmYsLxwXRBKe+4KHt2v/\n"
    "eZxBih23+LJpmTNO9jIdFgPWYDD66Wz/ZFZJG9SLAoGBAL1dnI/Eg7tQlu8qH4pJ\n"
    "o8npG16kdFU/4aEHloshI6JSoK4ViblsZrNJroNmtZZKrFMPT/KX4Ou0cGVNK1x9\n"
    "ny82wp3jWggFK8Q9tUArIFlcoJIp1d2kYDRfuo4N6ewedrWjcXfhvbAXkPThiYXq\n"
    "uBzlshvC1tKm6n59MxVFvgDZ\n"
    "-----END PRIVATE KEY-----\n";

static const char* kCertPem =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDGzCCAgOgAwIBAgIUNO37dXB6UB5eRiPgKpuNGGUlWxUwDQYJKoZIhvcNAQEL\n"
    "BQAwHTEbMBkGA1UEAwwSbmFub3BkZiBjbXMgc2lnbmVyMB4XDTI2MDYyMDE1NDkz\n"
    "NVoXDTM2MDYxNzE1NDkzNVowHTEbMBkGA1UEAwwSbmFub3BkZiBjbXMgc2lnbmVy\n"
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAldf+d1yNDLOwtodxqqR8\n"
    "bfHx4wgLLnEgr+NH0y39skfuSMGut4GWXpC01stGl2APg+EH3lKVQftFVxDbWB3K\n"
    "c6HVm4hYYIgGEbLOEiBcWFQZJ1SuWK3bt46UuuxyNoHZVN5ZIKZMwpWVlYQgwpzE\n"
    "/VFSJbDT2r+LSHiP2z1oQumqwYvrfCOB+Kjd6ToXkRp+t1NUGXv/0n2FCQqN1JGl\n"
    "nJP/NYiSThTr5n81esm3xQAQqu0L95RvaKWbkYCNojsmceEiKuICmrE6xp9jTpTM\n"
    "tzMk+CH4G9Zt3mzVQNSpndKYQvOwB13HX+ov5pmtViUC2YtPApTy36Wrel9Spy2Q\n"
    "/wIDAQABo1MwUTAdBgNVHQ4EFgQUnccbyGOTEy1oN8/wH5MWLQDrFg8wHwYDVR0j\n"
    "BBgwFoAUnccbyGOTEy1oN8/wH5MWLQDrFg8wDwYDVR0TAQH/BAUwAwEB/zANBgkq\n"
    "hkiG9w0BAQsFAAOCAQEANxcUFi0sg4XsY/rCZWupnfLrYtAGOjOnDrU7Ih7QgQQV\n"
    "RHEBwEXcrBJJpLFhJgMYVMlJ/JTSvSDU7OkHSATyVoe4ZhRnKSurt7hKEkmhF6et\n"
    "J1snFZEsms7s9atl/M0FPEjH0I5Ptt4vzlK907T+TjGmV8WIVd55F2ynJ/hkj6Re\n"
    "lCK++t4OtfcnF2BI4ojEddtoT0cVofSeM8B2x0rXOGwkYzbpgJhtzyUvkcln5k8L\n"
    "s26vQcyO5gntm9+0V47y/MdqCu1qJIyWEiPr27PNRzZsEmdlYizACuF9BNbgNJtf\n"
    "RlRH6r4zPsieBh4L0zJPNP+JSEMs3dPXhhEqQSKh/A==\n"
    "-----END CERTIFICATE-----\n";

static size_t pem_to_der(const char* pem, uint8_t* out, size_t outcap) {
  static const char kBegin[] = "-----BEGIN CERTIFICATE-----";
  static const char kEnd[] = "-----END CERTIFICATE-----";
  int8_t tbl[256];
  int i;
  const char* b = strstr(pem, kBegin);
  const char* body;
  const char* e;
  int bits = 0;
  uint32_t acc = 0;
  size_t outn = 0;
  if (!b) return 0;
  body = b + (sizeof(kBegin) - 1);
  e = strstr(body, kEnd);
  if (!e) return 0;
  for (i = 0; i < 256; ++i) tbl[i] = -1;
  {
    const char* B64 =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (i = 0; i < 64; ++i) tbl[(unsigned char)B64[i]] = (int8_t)i;
  }
  for (; body < e; ++body) {
    int dv = tbl[(unsigned char)*body];
    if (dv < 0) continue;
    acc = (acc << 6) | (uint32_t)dv;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (outn < outcap) out[outn++] = (uint8_t)((acc >> bits) & 0xFF);
    }
  }
  return outn;
}


int sign_helper_cms(const uint8_t* content, size_t len, uint8_t** out, size_t* out_len) {
  static uint8_t cert_der[4096];
  size_t cert_len = pem_to_der(kCertPem, cert_der, sizeof(cert_der));
  nc_rsa_privkey key;
  nc_buf buf;
  *out = NULL;
  *out_len = 0;
  if (cert_len == 0 || nc_rsa_parse_privkey_pem(&key, kKeyPem, NULL) != 0 || !key.valid)
    return 0;
  nc_buf_init(&buf);
  if (nc_cms_build_signed_data(&buf, content, len, cert_der, cert_len, NULL, NULL, 0, &key,
                               "260101000000Z", NULL, NULL) != 0 || buf.len == 0) {
    nc_buf_free(&buf);
    return 0;
  }
  *out = (uint8_t*)malloc(buf.len);
  if (*out) {
    memcpy(*out, buf.data, buf.len);
    *out_len = buf.len;
  }
  nc_buf_free(&buf);
  return *out != NULL;
}

static const char* expected_signer = "nanopdf cms signer";
void sign_helper_expect_signer(const char* cn) { expected_signer = cn; }

int sign_helper_verify(const uint8_t* cms, size_t cms_len, const uint8_t* content,
                       size_t len) {
  nc_cms_verify_info info;
  if (nc_cms_verify_signed_data(&info, cms, cms_len, content, len) != 0) return 0;
  return info.parsed && info.signature_valid && info.digest_valid &&
         strcmp(info.signer_cn, expected_signer) == 0;
}

/* Concatenate the two signed ranges of `pdf` (malloc'd). */
static uint8_t* ranges(const uint8_t* pdf, size_t size, const size_t br[4], size_t* n) {
  uint8_t* buf;
  *n = 0;
  if (br[0] != 0 || br[1] > size || br[2] > size || br[3] > size - br[2]) return NULL;
  buf = (uint8_t*)malloc(br[1] + br[3] + 1);
  if (!buf) return NULL;
  memcpy(buf, pdf, br[1]);
  memcpy(buf + br[1], pdf + br[2], br[3]);
  *n = br[1] + br[3];
  return buf;
}

size_t sign_helper_cms_pdf(const uint8_t* pdf, size_t size, const size_t br[4], uint8_t* out,
                           size_t cap) {
  size_t n = 0, len = 0;
  uint8_t* content = ranges(pdf, size, br, &n);
  uint8_t* cms = NULL;
  if (!content) return 0;
  if (sign_helper_cms(content, n, &cms, &len) && len <= cap) memcpy(out, cms, len);
  else len = 0;
  free(cms);
  free(content);
  return len;
}

int sign_helper_verify_pdf(const uint8_t* pdf, size_t size, const size_t br[4]) {
  size_t n = 0, hex_len, cms_len = 0, i;
  uint8_t *content, *cms;
  int ok;
  if (br[1] >= size || br[2] > size || br[2] < br[1] + 2 || pdf[br[1]] != '<') return 0;
  hex_len = br[2] - br[1] - 2;
  cms = (uint8_t*)malloc(hex_len / 2 + 1);
  if (!cms) return 0;
  for (i = 0; i + 1 < hex_len; i += 2) {
    const uint8_t* h = pdf + br[1] + 1 + i;
    int hi = h[0] <= '9' ? h[0] - '0' : (h[0] | 0x20) - 'a' + 10;
    int lo = h[1] <= '9' ? h[1] - '0' : (h[1] | 0x20) - 'a' + 10;
    cms[cms_len++] = (uint8_t)(hi * 16 + lo);
  }
  content = ranges(pdf, size, br, &n);
  /* DER is self-delimiting; trailing zero padding is ignored by the parser. */
  ok = content && sign_helper_verify(cms, cms_len, content, n);
  free(content);
  free(cms);
  return ok;
}
