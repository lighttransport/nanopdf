import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { addSignatureTimestamp, signPdf } from '../src/signing.js';
import { mentionsEncryption, readWasmString, unlockPdf, withWasmBytes } from '../src/viewer-utils.js';
import { stamp } from './timestamp-service.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
const p12 = fixture('forms/signer.p12');

async function start() {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  return Module;
}
function view(Module, bytes, password = '') {
  const plain = password ? unlockPdf(Module, bytes, password).bytes : bytes;
  assert.ok(withWasmBytes(Module, plain, (ptr, size) => Module._nanopdf_load_pdf(ptr, size)) > 0);
  if (password) {
    withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_set_signed_original(ptr, size),
      { malloc: Module._nanopdf_malloc, free: Module._nanopdf_free, transferOwnership: true });
  }
}
function signatures(Module) {
  const { signatures: list } = JSON.parse(readWasmString(Module, Module._nanopdf_get_signatures()));
  return list.map((field, i) => ({
    ...field, ...JSON.parse(readWasmString(Module, Module._nanopdf_validate_signature(i))),
  })).filter((field) => field.signaturePresent);
}

test('PDFs are signed with a certificate file', async () => {
  const Module = await start();
  const original = fixture('encryption/plain.pdf');
  assert.throws(() => signPdf(Module, { p12, password: 'test' }), /No PDF loaded/);
  view(Module, original);
  assert.throws(() => signPdf(Module, { p12, password: 'wrong' }), /password/);
  assert.throws(() => signPdf(Module, { p12, password: 'test', page: 99 }), /Could not sign/);
  assert.throws(() => addSignatureTimestamp(Module, new Uint8Array([1])), /no timestamp request/);

  const first = signPdf(Module, { p12, password: 'test', reason: '承認', location: 'Zürich',
    rect: { x: 36, y: 36, width: 200, height: 48 } });
  assert.equal(first.request, null);
  assert.deepEqual(first.pdf.subarray(0, original.length), original);
  view(Module, first.pdf);
  let found = signatures(Module);
  assert.deepEqual(found.map((s) => [s.status, s.coversWholeFile, s.reason, s.location, s.rect]),
    [['valid', true, '承認', 'Zürich', [36, 36, 236, 84]]]);

  assert.match(found[0].date, /^D:20\d{12}Z$/);
  assert.ok(found[0].signerName);

  // Once more, in another field; the first one stays valid.
  view(Module, signPdf(Module, { p12, password: 'test' }).pdf);
  found = signatures(Module);
  assert.deepEqual(found.map((s) => [s.name, s.status, s.coversWholeFile]),
    [['Signature1', 'valid', false], ['Signature2', 'valid', true]]);
});

test('signatures get a timestamp that fits the request only', async () => {
  const Module = await start();
  for (const [name, password] of [['plain', ''], ['locked-r6', 'usr'], ['locked-signed-r6', 'usr']]) {
    const original = fixture(`encryption/${name}.pdf`);
    view(Module, original, password);
    const before = signatures(Module).length;
    const old = signPdf(Module, { p12, password: 'test', pdfPassword: password, timestamp: true });
    const { pdf, request } = signPdf(Module,
      { p12, password: 'test', pdfPassword: password, timestamp: true });
    assert.throws(() => addSignatureTimestamp(Module, new Uint8Array()), /empty/);
    assert.throws(() => addSignatureTimestamp(Module, stamp(old.request)), /not a valid/);
    const stamped = addSignatureTimestamp(Module, stamp(request));
    assert.equal(stamped.length, pdf.length);
    for (const [bytes, has] of [[pdf, undefined], [stamped, true]]) {
      assert.equal(mentionsEncryption(bytes), password !== '', name);
      assert.deepEqual(bytes.subarray(0, original.length), original);
      view(Module, bytes, password);
      const found = signatures(Module);
      assert.deepEqual(found.map((s) => s.status), Array(before + 1).fill('valid'), name);
      assert.equal(found.at(-1).timestampValid, has);
    }
  }
});
