// Redaction: what is under a box is gone from the file, and the rest of the page is as before.
// Fixtures: scripts/gen-redact-fixture.py and gen-page-geometry-text-fixture.py.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { redactPdf, renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
const pdf = fixture('forms/redact.pdf');

async function open(bytes) {
  const Module = await createModule();
  Module._nanopdf_init();
  const pages = withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_load_pdf(p, n));
  assert.ok(pages > 0, Module.UTF8ToString(Module._nanopdf_get_last_error()));
  return { Module, pages };
}

const words = ({ Module }, page) =>
  Module.UTF8ToString(Module._nanopdf_extract_text(page)).split(/\s+/).filter(Boolean);

test('text under a box is removed, and the text beside it can still be searched', async () => {
  const before = await open(pdf);
  assert.ok(words(before, 0).includes('SECRET'));
  const out = redactPdf(before.Module, pdf, [[0, 100, 100, 100, 100]]);
  assert.deepEqual(out.refused, []);
  assert.ok(out.glyphs > 30);
  assert.equal(out.annotations, 5);
  const after = await open(out.bytes);
  assert.equal(after.pages, before.pages);
  assert.ok(!words(after, 0).join(' ').includes('SEC'));
  for (const word of ['one', 'two', 'after']) assert.ok(words(after, 0).includes(word), word);
  const { imageData } = renderPageIntoImageData(after.Module, 0, 300, 300, 72);
  const at = 4 * (150 * 300 + 150);
  assert.deepEqual([...imageData.data.slice(at, at + 3)], [0, 0, 0]);
});

test('pages on which it is not certain what is under a box are reported', async () => {
  const { Module } = await open(pdf);
  const out = redactPdf(Module, pdf, [[3, 0, 0, 50, 50], [0, 100, 100, 100, 100], [4, 0, 0, 9, 9]]);
  assert.deepEqual(out.refused, [3, 4]);
  assert.throws(() => redactPdf(Module, pdf, [[9, 0, 0, 50, 50]]), /not on a page/);
  assert.throws(() => redactPdf(Module, new Uint8Array([1, 2, 3]), [[0, 0, 0, 5, 5]]));
});

test('boxes are where they are shown on turned, cropped and scaled pages', async () => {
  const pages = fixture('forms/page-geometry-text.pdf');
  const { Module, pages: count } = await open(pages);
  for (let page = 0; page < count; ++page) {
    const w = Math.round(Module._nanopdf_get_page_width(page));
    const h = Math.round(Module._nanopdf_get_page_height(page));
    const box = [page, w * 0.25, h * 0.5, w * 0.25, h * 0.25];
    const out = redactPdf(Module, pages, [box]);
    assert.deepEqual(out.refused, []);
    const after = await open(out.bytes);
    const { imageData } = renderPageIntoImageData(after.Module, page, w, h, 72);
    const dark = (x, y) => imageData.data[4 * (Math.round(y) * w + Math.round(x))] < 40;
    for (const [x, y] of [[0.27, 0.27], [0.48, 0.27], [0.27, 0.48], [0.48, 0.48]]) {
      assert.ok(dark(x * w, y * h), `page ${page + 1} at ${x},${y}`);
    }
  }
});
