// The outline of an encrypted PDF: titles, and the pages the items lead to.
// Fixture: scripts/gen-outline-fixture.py.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { withWasmBytes } from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));

async function open(name) {
  const Module = await createModule();
  Module._nanopdf_init();
  const pages = withWasmBytes(Module, fixture(name),
    (ptr, size) => Module._nanopdf_load_pdf(ptr, size));
  assert.ok(pages > 0);
  return { Module, json: (f) => JSON.parse(Module.UTF8ToString(Module[f]())) };
}

test('outline titles of an encrypted PDF are readable and lead to their pages', async () => {
  const { Module, json } = await open('encryption/outline-r6.pdf');
  const shape = (items) => items.map((i) => [i.title, i.page, shape(i.children || [])]);
  const { outline } = json('_nanopdf_get_outline');
  assert.deepEqual(shape(outline), [
    ['Direct', 1, [
      ['日本語の題名', 2, [['Action elsewhere', 3, []]]],
      ['Title elsewhere', 2, [['UTF-16 name', 3, []]]],
    ]],
    ['Old name', 3, []],
    ['Page number', 3, []],
    ['Address', undefined, []],
    ['Other file', undefined, []],
    ['Unknown name', undefined, []],
    ['Nothing', undefined, []],
  ]);
  assert.equal(outline[0].bold, true);
  assert.equal(outline[0].children[0].italic, true);
  assert.equal(outline[0].children[1].open, false);
  assert.equal(outline[3].uri, 'https://example.com/?a=1');
  assert.equal(outline[4].file, '資料.pdf');

  const flat = json('_nanopdf_get_outline_flat');
  assert.deepEqual(flat.bookmarks.map((b) => b.depth), [0, 1, 2, 1, 2, 0, 0, 0, 0, 0, 0]);
  assert.equal(flat.count, 11);
  assert.equal(Module._nanopdf_get_outline_count(), 11);
  assert.equal(Module._nanopdf_has_outline(), 1);
});

test('a PDF opens whose outline leads back to its start', async () => {
  const { Module } = await open('encryption/outline-loop.pdf');
  assert.equal(Module._nanopdf_get_outline_count(), 11);
});

test('a PDF without an outline has none', async () => {
  const { Module, json } = await open('visual/test_text_page.pdf');
  assert.equal(json('_nanopdf_get_outline').outline, null);
  assert.equal(Module._nanopdf_has_outline(), 0);
});
