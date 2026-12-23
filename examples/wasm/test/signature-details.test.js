// Names, reasons and places of signatures in an encrypted PDF.
// Fixture: scripts/gen-signature-details-fixture.py.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { withWasmBytes } from '../src/viewer-utils.js';

async function open(name) {
  const Module = await createModule();
  Module._nanopdf_init();
  const bytes = new Uint8Array(fs.readFileSync(
    new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
  assert.ok(withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_load_pdf(ptr, size)) > 0);
  return (f) => JSON.parse(Module.UTF8ToString(Module[f]()));
}

test('signature details of an encrypted PDF are readable', async () => {
  const json = await open('encryption/signature-details-r6.pdf');
  const { signatures } = json('_nanopdf_get_signatures');
  assert.deepEqual(signatures.map((s) => s.name), ['空欄', 'Second', 'Third', 'Empty']);
  assert.deepEqual(signatures.map((s) => s.signed), [false, true, true, false]);
  const [, second, third] = signatures;
  assert.deepEqual(
    [second.signerName, second.reason, second.location, second.contact, second.date],
    ['山田 太郎', '承認', 'Tokyo', 'a@example.com', "D:20260626120000+09'00'"]);
  assert.deepEqual(second.lockedFields, ['Total', '合計']);
  assert.deepEqual([third.reason, third.date], ['Inside the field', 'D:20260102030405Z']);
  assert.equal(third.location, undefined);
});

test('the revision history has the same names', async () => {
  const text = JSON.stringify((await open('encryption/signature-details-r6.pdf'))('_nanopdf_get_revision_history'));
  assert.ok(/Second|Third/.test(text), text.slice(0, 400));
});
