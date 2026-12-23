import assert from 'node:assert/strict';
import { createHash, generateKeyPairSync, sign } from 'node:crypto';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import {
  addAnswer, derParts, downloadAll, finishTimestamp, finishWithData, longTermRequests, prepareTimestamp,
  requestLink, saveWithoutTimestamp,
} from '../src/long-term.js';
import { mentionsEncryption, readWasmString, unlockPdf, withWasmBytes } from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
const answers = {
  certificate: fixture('signatures/store-middle-certificate.der'),
  middleCrl: fixture('signatures/store-middle-crl.der'),
  rootCrl: fixture('signatures/store-root-crl.der'),
};

async function open(bytes) {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  load(Module, bytes);
  return Module;
}
function load(Module, bytes) {
  assert.ok(withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_load_pdf(ptr, size)) > 0);
}
function signatures(Module) {
  const { signatures: list } = JSON.parse(readWasmString(Module, Module._nanopdf_get_signatures()));
  return list.map((_, i) => JSON.parse(readWasmString(Module, Module._nanopdf_validate_signature(i))));
}

// ---- A timestamp service with a key of its own ----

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
const service = {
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

function stamp(request) {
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

test('revocation data is downloaded, stored and timestamped', async (t) => {
  const Module = await open(fixture('signatures/store.pdf'));
  assert.ok(Module._nanopdf_keep_start() > 0);
  const first = longTermRequests(Module);
  assert.ok(first.length > 0);
  assert.throws(() => finishTimestamp(Module, new Uint8Array([1])), /no timestamp request/);
  assert.equal(saveWithoutTimestamp(Module), null); // nothing to add yet

  // As the addresses in the file say, except for OCSP, which is down.
  const seen = [];
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    seen.push(url);
    assert.equal(options.credentials, 'omit');
    if (options.method === 'POST') throw new TypeError('Failed to fetch');
    const answer = /crl/.test(url)
      ? (/root/.test(url) ? answers.rootCrl : answers.middleCrl) : answers.certificate;
    return new Response(answer);
  });
  const failed = new Map();
  await downloadAll(Module, failed);
  assert.equal(new Set(seen).size >= 3, true, seen.join());
  assert.deepEqual(longTermRequests(Module), [], JSON.stringify([...failed]));

  const plain = saveWithoutTimestamp(Module);
  assert.ok(plain.length > fixture('signatures/store.pdf').length);

  const request = prepareTimestamp(Module);
  assert.throws(() => finishTimestamp(Module, new TextEncoder().encode('<html>')), /not a valid/);
  const pdf = finishTimestamp(Module, stamp(request));
  load(Module, pdf);
  assert.equal(Module._nanopdf_keep_start(), 2);
  const [signature, timestamp] = signatures(Module);
  assert.equal(signature.status, 'valid');
  assert.deepEqual([timestamp.status, timestamp.isTimestamp, timestamp.coversWholeFile],
    ['valid', true, true]);
  // An answer to an old request is refused.
  prepareTimestamp(Module);
  assert.throws(() => finishTimestamp(Module, stamp(request)), /not a valid/);
});

test('answers can be files in DER or PEM form', async () => {
  const Module = await open(fixture('signatures/store.pdf'));
  assert.equal(addAnswer(Module, answers.certificate), false); // not started
  Module._nanopdf_keep_start();
  const before = longTermRequests(Module);
  const pem = `text\n-----BEGIN CERTIFICATE-----\r\n${
    Buffer.from(answers.certificate).toString('base64').replace(/.{64}/g, '$&\r\n')
  }\r\n-----END CERTIFICATE-----\n`;
  assert.deepEqual(derParts(new TextEncoder().encode(pem)), [answers.certificate]);
  assert.equal(addAnswer(Module, new TextEncoder().encode(pem)), true);
  assert.notDeepEqual(longTermRequests(Module), before);
  for (const bad of ['', '<html>', '-----BEGIN X-----\n!\n-----END X-----'])
    assert.equal(addAnswer(Module, new TextEncoder().encode(bad)), false, bad);
  assert.equal(addAnswer(Module, answers.certificate.subarray(0, 100)), false);
  assert.equal(requestLink({ kind: 'ocsp', url: 'http://a.test/', body: new Uint8Array([251, 255]) }),
    'http://a.test/%2B%2F8%3D');
  // Bundles of certificates, as some issuers have them.
  Module._nanopdf_keep_start();
  assert.equal(addAnswer(Module, fixture('signatures/store-middle.p7c')), true);
  assert.notDeepEqual(longTermRequests(Module), before);
  Module._nanopdf_keep_start();
  assert.equal(addAnswer(Module, fixture('signatures/store-all-ber.p7c')), true);
  assert.deepEqual(longTermRequests(Module), []);
  // Another document ends it.
  load(Module, fixture('encryption/plain.pdf'));
  assert.equal(addAnswer(Module, answers.certificate), false);
  assert.throws(() => prepareTimestamp(Module), /closed/);
});

test('data about the timestamp itself is stored behind it', async (t) => {
  const original = fixture('signatures/store.pdf');
  const Module = await open(original);
  Module._nanopdf_keep_start();
  const listed = longTermRequests(Module);
  const seen = [];
  let up = true;
  t.mock.method(globalThis, 'fetch', async (url) => {
    seen.push(url);
    if (!up) throw new TypeError('Failed to fetch');
    return new Response(/crl$/.test(url) ? service.crl : service.root);
  });
  const failed = new Map();
  const none = () => {};
  let pdf = await finishWithData(Module, stamp(prepareTimestamp(Module)), '', failed, none);
  // What was listed before is not contacted without being asked to.
  assert.deepEqual(seen, ['http://service.test/root.cer', 'http://service.test/root.crl']);
  assert.deepEqual(longTermRequests(Module), listed);
  const check = () => {
    load(Module, pdf);
    assert.deepEqual(pdf.subarray(0, original.length), original);
    assert.equal(Module._nanopdf_keep_start(), 2);
    const [signature, timestamp, ...more] = signatures(Module);
    assert.deepEqual([signature.status, timestamp.status, timestamp.isTimestamp, more.length],
      ['valid', 'valid', true, 0]);
    return timestamp.coversWholeFile;
  };
  assert.equal(check(), false);
  assert.deepEqual(longTermRequests(Module), listed); // found in the file

  // Not reachable: the timestamp is there all the same, and the data can follow.
  up = false;
  load(Module, original);
  Module._nanopdf_keep_start();
  pdf = await finishWithData(Module, stamp(prepareTimestamp(Module)), '', failed, none);
  assert.equal(saveWithoutTimestamp(Module), null);
  assert.equal(longTermRequests(Module).length, listed.length + 1);
  assert.equal(addAnswer(Module, new Uint8Array(service.root)), true);
  assert.equal(addAnswer(Module, new Uint8Array(service.crl)), true);
  const later = saveWithoutTimestamp(Module);
  assert.equal(check(), true);
  pdf = later;
  assert.equal(check(), false);
  // A new timestamp starts from the original again.
  prepareTimestamp(Module);
  assert.throws(() => finishTimestamp(Module, new Uint8Array([0])), /not a valid/);
});

test('a locked PDF stays locked and its signature valid', async () => {
  const locked = fixture('encryption/locked-signed-r6.pdf');
  const Module = await createModule();
  Module._nanopdf_init();
  const view = (bytes) => {
    load(Module, unlockPdf(Module, bytes, 'usr').bytes);
    withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_set_signed_original(ptr, size),
      { malloc: Module._nanopdf_malloc, free: Module._nanopdf_free, transferOwnership: true });
  };
  view(locked);
  assert.equal(Module._nanopdf_keep_start(), 1);
  assert.throws(() => prepareTimestamp(Module, 'wrong'), /cannot be added to/);
  finishTimestamp(Module, stamp(prepareTimestamp(Module, 'usr')));
  assert.equal(addAnswer(Module, new Uint8Array(service.root)), true);
  const pdf = saveWithoutTimestamp(Module, 'usr');
  assert.equal(mentionsEncryption(pdf), true);
  assert.deepEqual(pdf.subarray(0, locked.length), locked);
  view(pdf);
  // The field in the middle is not signed.
  assert.deepEqual(signatures(Module).map((s) => s.status), ['valid', 'unknown', 'valid']);
});

test('PDFs without signatures get a timestamp', async () => {
  const Module = await createModule();
  Module._nanopdf_init();
  const view = (bytes, password) => {
    if (!password) return load(Module, bytes);
    load(Module, unlockPdf(Module, bytes, password).bytes);
    return withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_set_signed_original(ptr, size),
      { malloc: Module._nanopdf_malloc, free: Module._nanopdf_free, transferOwnership: true });
  };
  for (const [name, password] of [['plain', ''], ['locked-r6', 'usr'], ['locked-r6', 'own']]) {
    const original = fixture(`encryption/${name}.pdf`);
    view(original, password);
    assert.equal(Module._nanopdf_keep_start(), 0);
    assert.deepEqual(longTermRequests(Module), []);
    const pdf = finishTimestamp(Module, stamp(prepareTimestamp(Module, password)));
    assert.deepEqual(pdf.subarray(0, original.length), original);
    assert.equal(mentionsEncryption(pdf), password !== '', name);
    assert.equal(longTermRequests(Module).length, 1); // the issuer of the timestamp
    view(pdf, password);
    const stamps = signatures(Module).filter((s) => s.isTimestamp);
    assert.deepEqual(stamps.map((s) => [s.status, s.coversWholeFile]), [['valid', true]], name);
    // Changed afterwards.
    const changed = pdf.slice();
    changed[10] ^= 1;
    if (!password) {
      view(changed);
      assert.equal(signatures(Module).find((s) => s.status === 'invalid') !== undefined, true);
    }
  }
});
