// A timestamp service for the tests, with a key of its own.
import { createHash, generateKeyPairSync, sign } from 'node:crypto';

const der = (tag, ...parts) => {
  const body = Buffer.concat(parts.map((p) => Buffer.from(p)));
  const n = body.length;
  const size = n < 128 ? [n] : n < 256 ? [0x81, n] : [0x82, n >> 8, n & 255];
  return Buffer.concat([Buffer.from([tag, ...size]), body]);
};
const oid = (text) => {
  const [a, b, ...rest] = text.split('.').map(Number);
  const out = [a * 40 + b];
  for (const n of rest) {
    const digits = [n & 127];
    for (let v = n >>> 7; v; v >>>= 7) digits.unshift((v & 127) | 128);
    out.push(...digits);
  }
  return der(6, out);
};
const SHA256 = der(0x30, oid('2.16.840.1.101.3.4.2.1'), der(5));
const RSA = der(0x30, oid('1.2.840.113549.1.1.1'), der(5));
const RSA_SHA256 = der(0x30, oid('1.2.840.113549.1.1.11'), der(5));
const TST = oid('1.2.840.113549.1.9.16.1.4');
const { privateKey, publicKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });

function element(bytes, at) {
  let length = bytes[at + 1];
  let start = at + 2;
  if (length & 128) {
    const n = length & 127;
    length = 0;
    for (let i = 0; i < n; ++i) length = length * 256 + bytes[start++];
  }
  return { start, end: start + length, all: bytes.subarray(at, start + length) };
}

const nameOf = (text) => der(0x30, der(0x31, der(0x30, oid('2.5.4.3'),
  der(12, Buffer.from(text)))));
const signed = (body) => der(0x30, body, RSA_SHA256, der(3, [0], sign('sha256', body, privateKey)));
const at = (address) => der(0x86, Buffer.from(address));
const issue = (serial, subject, ...extensions) => signed(der(0x30, der(0xa0, der(2, [2])),
  der(2, [serial]), RSA_SHA256, nameOf('Test Service CA'),
  der(0x30, der(23, Buffer.from('250101000000Z')), der(23, Buffer.from('450101000000Z'))),
  nameOf(subject), publicKey.export({ type: 'spki', format: 'der' }),
  der(0xa3, der(0x30, ...extensions))));
// The service's certificate says where its issuer and the revocation list are.
export const service = {
  root: issue(1, 'Test Service CA',
    der(0x30, oid('2.5.29.19'), der(1, [255]), der(4, der(0x30, der(1, [255]))))),
  certificate: issue(9, 'Test Service',
    der(0x30, oid('1.3.6.1.5.5.7.1.1'), der(4, der(0x30, der(0x30, oid('1.3.6.1.5.5.7.48.2'),
      at('http://service.test/root.cer'))))),
    der(0x30, oid('2.5.29.31'), der(4, der(0x30, der(0x30, der(0xa0,
      der(0xa0, at('http://service.test/root.crl')))))))),
  crl: signed(der(0x30, der(2, [1]), RSA_SHA256, nameOf('Test Service CA'),
    der(23, Buffer.from('260101000000Z')), der(23, Buffer.from('450101000000Z')))),
};

export function stamp(request) {
  const version = element(request, element(request, 0).start);
  const imprint = element(request, version.end);
  const nonce = element(request, imprint.end);
  const info = der(0x30, der(2, [1]), oid('1.2.3.4'), imprint.all, der(2, [7]),
    der(24, Buffer.from('20270101000000Z')), nonce.all);
  const attributes = [
    der(0x30, oid('1.2.840.113549.1.9.3'), der(0x31, TST)),
    der(0x30, oid('1.2.840.113549.1.9.4'),
      der(0x31, der(4, createHash('sha256').update(info).digest()))),
  ];
  const signer = der(0x30, der(2, [1]), der(0x30, nameOf('Test Service CA'), der(2, [9])), SHA256,
    der(0xa0, ...attributes), RSA, der(4, sign('sha256', der(0x31, ...attributes), privateKey)));
  const token = der(0x30, oid('1.2.840.113549.1.7.2'), der(0xa0, der(0x30, der(2, [3]),
    der(0x31, SHA256), der(0x30, TST, der(0xa0, der(4, info))), der(0xa0, service.certificate),
    der(0x31, signer))));
  return new Uint8Array(der(0x30, der(0x30, der(2, [0])), token));
}
