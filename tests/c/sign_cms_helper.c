/* SPDX-License-Identifier: Apache-2.0
 * sign_cms_helper.c — test-only CMS signing/verification for
 * test_nanopdf_sign.c, on ncrypto (host-compiled like vendored code). The
 * key and certificate are the throwaway test pair from ncrypto/tests.
 */
#include "sign_cms_helper.h"

#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_cms.h"
#include "ncrypto/nc_hash.h"
#include "ncrypto/nc_rsa.h"
#include "ncrypto/nc_x509.h"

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

/* For the same key, issued by the one above. */
static const char* kTimestampCertPem =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDBTCCAe2gAwIBAgIIWgECAwQFBgcwDQYJKoZIhvcNAQELBQAwHTEbMBkGA1UE\n"
    "AwwSbmFub3BkZiBjbXMgc2lnbmVyMB4XDTI2MDEwMTAwMDAwMFoXDTM2MDEwMTAw\n"
    "MDAwMFowIjEgMB4GA1UEAwwXbmFub3BkZiB0ZXN0IHRpbWVzdGFtcHMwggEiMA0G\n"
    "CSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQCV1/53XI0Ms7C2h3GqpHxt8fHjCAsu\n"
    "cSCv40fTLf2yR+5Iwa63gZZekLTWy0aXYA+D4QfeUpVB+0VXENtYHcpzodWbiFhg\n"
    "iAYRss4SIFxYVBknVK5Yrdu3jpS67HI2gdlU3lkgpkzClZWVhCDCnMT9UVIlsNPa\n"
    "v4tIeI/bPWhC6arBi+t8I4H4qN3pOheRGn63U1QZe//SfYUJCo3UkaWck/81iJJO\n"
    "FOvmfzV6ybfFABCq7Qv3lG9opZuRgI2iOyZx4SIq4gKasTrGn2NOlMy3MyT4Ifgb\n"
    "1m3ebNVA1Kmd0phC87AHXcdf6i/mma1WJQLZi08ClPLfpat6X1KnLZD/AgMBAAGj\n"
    "RDBCMAkGA1UdEwQCMAAwFgYDVR0lAQH/BAwwCgYIKwYBBQUHAwgwHQYDVR0OBBYE\n"
    "FJ3HG8hjkxMtaDfP8B+TFi0A6xYPMA0GCSqGSIb3DQEBCwUAA4IBAQBOIM02fyj4\n"
    "bBcV0Wx+hM509ZAIvCTMIlZVpk60LSQHDEmAt0EJNrNbINf2d7I2kYfUhMG1U7MU\n"
    "1lmfVKDFDp5dH6QE0WjqYLI50fLt9At5FXkLZqW65oqU6ckawotNSqWF2yupljVm\n"
    "caO/WXIKHwAPJFyC1bWNpcRj+jjaIt0xpHTEa3l8Bmm0azFYe8RMClp/LmIf/Q+W\n"
    "azdBc5ykkYii93Yd2AQ41hNzsGWAQQpSxPpOtoxFQHsQ9u7eyufyacrCh3aCY7+N\n"
    "ISxxIGAW+M6HpXNNELAq4KrCOKFNfokD4cKspoO1BWY8+KiE+pt1FsLk9TUtw7My\n"
    "/53hmmrIEBxl\n"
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

size_t sign_helper_root(uint8_t* out, size_t cap) {
  size_t n = strlen(kCertPem);
  if (n > cap) return 0;
  memcpy(out, kCertPem, n);
  return n;
}

/* Replace @b by itself in an element with @tag. */
static void wrap(nc_buf* b, uint8_t tag) {
  nc_buf t;
  nc_buf_init(&t);
  nc_der_tlv(&t, tag, b->data, b->len);
  nc_buf_free(b);
  *b = t;
}

static void put(nc_buf* to, nc_buf* from) {
  nc_buf_put(to, from->data, from->len);
  nc_buf_free(from);
}

static void put_attribute(nc_buf* to, const char* oid, nc_buf* value) {
  nc_buf a;
  nc_buf_init(&a);
  nc_der_oid(&a, oid);
  wrap(value, NC_ASN1_SET);
  put(&a, value);
  wrap(&a, NC_ASN1_SEQUENCE);
  put(to, &a);
}

size_t sign_helper_timestamp(const uint8_t* request, size_t len, const char* time,
                             uint8_t* out, size_t cap) {
  static const char kTst[] = "1.2.840.113549.1.9.16.1.4";
  static const char kSha256[] = "2.16.840.1.101.3.4.2.1";
  uint8_t cert[4096], md[32], sig[512];
  size_t cert_len = pem_to_der(kTimestampCertPem, cert, sizeof(cert)), n = 0;
  nc_x509_cert c;
  nc_rsa_privkey key;
  nc_der_reader r;
  const uint8_t *b, *e, *imprint;
  size_t imprint_len;
  nc_buf tst, v, attrs, alg, si, sd, x;
  int sig_len;
  if (!cert_len || nc_x509_parse(&c, cert, cert_len) != 0 ||
      nc_rsa_parse_privkey_pem(&key, kKeyPem, NULL) != 0)
    return 0;
  nc_der_reader_init(&r, request, len);
  if (nc_der_read(&r, &b, &e) != NC_ASN1_SEQUENCE) return 0;
  nc_der_reader_init(&r, b, (size_t)(e - b));
  nc_der_read(&r, NULL, NULL); /* version */
  imprint = r.p;
  if (nc_der_read(&r, NULL, NULL) != NC_ASN1_SEQUENCE) return 0;
  imprint_len = (size_t)(r.p - imprint);

  nc_buf_init(&tst);
  nc_der_uint(&tst, 1);
  nc_der_oid(&tst, "1.2.3.4");
  nc_buf_put(&tst, imprint, imprint_len);
  nc_der_uint(&tst, 7);
  nc_der_generalizedtime(&tst, time);
  imprint = r.p; /* the nonce, if there is one */
  if (nc_der_read(&r, NULL, NULL) == NC_ASN1_INTEGER)
    nc_buf_put(&tst, imprint, (size_t)(r.p - imprint));
  wrap(&tst, NC_ASN1_SEQUENCE);

  nc_buf_init(&attrs);
  nc_buf_init(&v);
  nc_der_oid(&v, kTst);
  put_attribute(&attrs, "1.2.840.113549.1.9.3", &v);
  nc_sha256(tst.data, tst.len, md);
  nc_buf_init(&v);
  nc_der_octet_string(&v, md, 32);
  put_attribute(&attrs, "1.2.840.113549.1.9.4", &v);
  nc_buf_init(&x);
  nc_der_tlv(&x, NC_ASN1_SET, attrs.data, attrs.len);
  nc_sha256(x.data, x.len, md);
  nc_buf_free(&x);
  sig_len = nc_rsa_sign_sha256(&key, md, sig);

  nc_buf_init(&alg);
  nc_der_oid(&alg, kSha256);
  nc_der_null(&alg);
  wrap(&alg, NC_ASN1_SEQUENCE);

  nc_buf_init(&si);
  nc_der_uint(&si, 1);
  nc_buf_init(&x);
  nc_buf_put(&x, c.issuer, c.issuer_len);
  nc_der_integer(&x, c.serial, c.serial_len);
  wrap(&x, NC_ASN1_SEQUENCE);
  put(&si, &x);
  nc_buf_put(&si, alg.data, alg.len);
  wrap(&attrs, 0xA0);
  put(&si, &attrs);
  nc_buf_init(&x);
  nc_der_oid(&x, "1.2.840.113549.1.1.1");
  nc_der_null(&x);
  wrap(&x, NC_ASN1_SEQUENCE);
  put(&si, &x);
  nc_der_octet_string(&si, sig, sig_len > 0 ? (size_t)sig_len : 0);
  wrap(&si, NC_ASN1_SEQUENCE);
  wrap(&si, NC_ASN1_SET);

  nc_buf_init(&sd);
  nc_der_uint(&sd, 3);
  wrap(&alg, NC_ASN1_SET);
  put(&sd, &alg);
  wrap(&tst, NC_ASN1_OCTET_STRING);
  wrap(&tst, 0xA0);
  nc_buf_init(&x);
  nc_der_oid(&x, kTst);
  put(&x, &tst);
  wrap(&x, NC_ASN1_SEQUENCE);
  put(&sd, &x);
  nc_buf_init(&x);
  nc_buf_put(&x, cert, cert_len);
  wrap(&x, 0xA0);
  put(&sd, &x);
  put(&sd, &si);
  wrap(&sd, NC_ASN1_SEQUENCE);
  wrap(&sd, 0xA0);

  nc_buf_init(&v);
  nc_der_oid(&v, "1.2.840.113549.1.7.2");
  put(&v, &sd);
  wrap(&v, NC_ASN1_SEQUENCE);
  nc_buf_init(&x);
  nc_der_uint(&x, 0); /* granted */
  wrap(&x, NC_ASN1_SEQUENCE);
  put(&x, &v);
  wrap(&x, NC_ASN1_SEQUENCE);
  if (!x.err && x.len <= cap && sig_len > 0) {
    n = x.len;
    memcpy(out, x.data, n);
  }
  nc_buf_free(&x);
  return n;
}
