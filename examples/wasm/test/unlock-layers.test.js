import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import {
  mentionsEncryption, readLayers, renderPageIntoImageData, unlockPdf, withWasmBytes,
} from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));

async function start() {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  return Module;
}

const load = (Module, bytes) => withWasmBytes(Module, bytes,
  (ptr, size) => Module._nanopdf_load_pdf(ptr, size));

globalThis.ImageData ??= class {
  constructor(data, width, height) { Object.assign(this, { data, width, height }); }
};

function draw(Module) {
  assert.equal(Module._nanopdf_set_render_backend(2), 1);
  const result = renderPageIntoImageData(Module, 0, 200, 200, 72);
  assert.equal(result.ok, true);
  return createHash('sha256').update(result.imageData.data).digest('hex');
}

test('locked PDFs open with the user or owner password only', async () => {
  const Module = await start();
  const pages = new Set();
  for (const name of ['locked-rc4-40-r2', 'locked-rc4-128-r3', 'locked-aes-128-r4',
    'locked-aes-256-r5', 'locked-r6']) {
    const bytes = fixture(`encryption/${name}.pdf`);
    assert.equal(mentionsEncryption(bytes), true, name);
    assert.equal(unlockPdf(Module, bytes, '').status, -1, name);
    assert.equal(unlockPdf(Module, bytes, 'wrong').status, -1, name);
    for (const password of ['usr', 'own']) {
      const { status, bytes: plain } = unlockPdf(Module, bytes, password);
      assert.equal(status, 1, `${name} ${password}`);
      assert.equal(mentionsEncryption(plain), false);
      assert.equal(load(Module, plain), 1);
      assert.equal(Module._nanopdf_c11_reader_active(), 1);
      pages.add(draw(Module));
    }
  }
  assert.equal(load(Module, fixture('encryption/plain.pdf')), 1);
  pages.add(draw(Module));
  assert.equal(pages.size, 1); // all look like the file that was never encrypted
});

test('PDFs that open without a password are left as they are', async () => {
  const Module = await start();
  assert.equal(mentionsEncryption(fixture('encryption/plain.pdf')), false);
  assert.equal(unlockPdf(Module, fixture('encryption/plain.pdf'), '').status, 2);
  const open = fixture('encryption/aes-256-r6.pdf');
  assert.equal(mentionsEncryption(open), true);
  assert.equal(unlockPdf(Module, open, '').status, 2);
  assert.equal(unlockPdf(Module, new Uint8Array([1, 2, 3]), '').status, 0);
});

test('layers are listed, and switching one changes the page', async () => {
  const Module = await start();
  assert.deepEqual(readLayers(Module), []);
  assert.equal(load(Module, fixture('visual/test_layers_switch.pdf')), 1);
  const layers = readLayers(Module);
  assert.ok(layers.length > 2);
  assert.ok(layers.every((l) => l.name && l.depth >= 0));
  assert.ok(layers.some((l) => l.locked));
  const before = draw(Module);
  const visible = (name) => readLayers(Module).find((l) => l.name === name).visible;
  const set = (name, on) => assert.equal(Module._nanopdf_set_layer_visible(
    layers.find((l) => l.name === name).index, on), 1);
  assert.equal(visible('図'), false);
  set('図', 1);
  assert.equal(visible('図'), true);
  assert.notEqual(draw(Module), before);
  set('図', 0);
  assert.equal(draw(Module), before);
  // only one language at a time
  assert.deepEqual([visible('English'), visible('German')], [true, false]);
  set('German', 1);
  assert.deepEqual([visible('English'), visible('German')], [false, true]);
});
