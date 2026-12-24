import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { addSignatureTimestamp, signatureNeedsFont, signPdf } from '../src/signing.js';
import { addMarks, describeChanges, mentionsEncryption, readWasmString, signatureChanges, unlockPdf, withWasmBytes } from '../src/viewer-utils.js';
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

test('a form can be signed with values that are not in the loaded PDF', async () => {
  const Module = await start();
  const original = fixture('forms/form.pdf');
  view(Module, original);
  const text = (value) => Module.stringToNewUTF8(value);
  assert.equal(withWasmBytes(Module, original, (p, n) => Module._nanopdf_form_load(p, n, 0)), 1);
  assert.equal(Module._nanopdf_form_set_text(text('name'), text('typed')), 1);
  assert.equal(Module._nanopdf_form_set_button(text('color'), 1), 1);
  assert.equal(Module._nanopdf_form_save(), 1);
  const at = Module._nanopdf_form_get_buffer();
  const filled = Module.HEAPU8.slice(at, at + Module._nanopdf_form_get_size());

  withWasmBytes(Module, filled, (ptr, size) => Module._nanopdf_set_signed_original(ptr, size),
    { malloc: Module._nanopdf_malloc, free: Module._nanopdf_free, transferOwnership: true });
  const { pdf } = signPdf(Module, { p12, password: 'test' });
  assert.deepEqual(pdf.subarray(0, filled.length), filled);
  // Back to the loaded one
  Module._nanopdf_set_signed_original(0, 0);
  const plain = signPdf(Module, { p12, password: 'test' }).pdf;
  assert.ok(plain.length < pdf.length);

  view(Module, pdf);
  assert.deepEqual(signatures(Module).map((s) => [s.status, s.coversWholeFile]), [['valid', true]]);
  const { fields } = JSON.parse(readWasmString(Module, Module._nanopdf_get_form_fields()));
  const value = (name) => fields.find((f) => f.fullName === name).value;
  assert.deepEqual([value('name'), value('color')], ['typed', 'Blue']);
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

test('the visible signature shows Japanese with a font', async () => {
  const Module = await start();
  const original = fixture('encryption/plain.pdf');
  view(Module, original);
  const options = { p12, password: 'test', reason: '承認', location: 'Zürich',
    rect: { x: 36, y: 36, width: 200, height: 48 } };
  // The name in the certificate is Japanese, whatever the other texts are.
  assert.equal(signatureNeedsFont(Module, { p12, password: 'test' }), true);
  assert.throws(() => signatureNeedsFont(Module, { p12, password: 'no' }), /password/);

  const font = new Uint8Array(fs.readFileSync(new URL(
    '../../../fonts/noto-sans-jp/NotoSansJP-Regular.otf', import.meta.url)));
  assert.throws(() => signPdf(Module, { ...options, font: font.subarray(0, 1000) }), /font/);
  const { pdf, missing } = signPdf(Module, { ...options, font });
  assert.equal(missing, 0);
  assert.ok(pdf.length < original.length + 40000, `${pdf.length} bytes`);
  assert.equal(signPdf(Module, { ...options, reason: 'ok \u{1F600}', font }).missing, 1);
  view(Module, pdf);
  assert.deepEqual(signatures(Module).map((s) => [s.status, s.coversWholeFile, s.reason]),
    [['valid', true, '承認']]);
});

test('certifying signatures tell which later changes are allowed', async () => {
  const Module = await start();
  const square = { type: 'rect', page: 0, x: 20, y: 20, w: 40, h: 40, color: { r: 1, g: 0, b: 0 } };
  for (const [name, password] of [['plain', ''], ['locked-r6', 'usr']]) {
    for (const [certify, allowed] of [[0, true], [1, false], [2, false], [3, true]]) {
      view(Module, fixture(`encryption/${name}.pdf`), password);
      const key = fixture(certify % 2 ? 'forms/signer-p256.p12' : 'forms/signer-rc2.p12');
      const options = { p12: key, password: 'test', pdfPassword: password };
      const { pdf } = signPdf(Module, { ...options, certify });
      view(Module, pdf, password);
      assert.equal(signatures(Module)[0].status, 'valid');
      assert.deepEqual(signatureChanges(Module, 0, password),
        { checked: true, changes: [], certification: certify, certifies: certify > 0, allowed: true });
      assert.throws(() => signPdf(Module, { ...options, certify: 2 }),
        certify === 1 ? /allows no more signatures/ : /Only the first/);

      view(Module, addMarks(Module, pdf, [square], { password }).bytes, password);
      const found = signatureChanges(Module, 0, password);
      assert.deepEqual([found.changes, found.allowed], [['comments'], allowed], `${name} ${certify}`);
      const { lines, bad } = describeChanges(found);
      assert.equal(bad, !allowed);
      assert.equal(/NOT ALLOWED/.test(lines.join()), !allowed);
    }
  }
  assert.equal(signatureChanges(Module, 5, '').checked, false);
});
