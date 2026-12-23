import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { boxToRect, defaultBox, fitBox, MIN_BOX, pagePreview, resizeBox } from '../src/signature-box.js';
import { withWasmBytes } from '../src/viewer-utils.js';

const page = { width: 300, height: 200 };

test('the signature box stays on the page', () => {
  assert.deepEqual(defaultBox({ width: 612, height: 792 }),
    { x: 36, y: 708, width: 200, height: 48 });
  for (const small of [{ width: 150, height: 100 }, { width: 30, height: 10 }]) {
    const box = defaultBox(small);
    assert.ok(box.x >= 0 && box.y >= 0 && box.x + box.width <= small.width &&
      box.y + box.height <= small.height, JSON.stringify(box));
  }
  const box = { x: 20, y: 30, width: 100, height: 40 };
  assert.deepEqual(fitBox({ ...box, x: -5, y: 500 }, page), { ...box, x: 0, y: 160 });
  assert.deepEqual(fitBox({ ...box, width: 900 }, page), { ...box, x: 0, width: 300 });
  assert.deepEqual(resizeBox(box, 900, 5, page), { ...box, width: 280, height: 45 });
  assert.deepEqual(resizeBox(box, -900, -900, page), { ...box, ...MIN_BOX });
});

test('the box is mapped to turned and cropped pages', async () => {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  assert.equal(pagePreview(Module, 0, 100), null);
  const pdf = new Uint8Array(fs.readFileSync(new URL(
    '../../../tests/fixtures/forms/page-geometry.pdf', import.meta.url)));
  assert.equal(withWasmBytes(Module, pdf, (p, n) => Module._nanopdf_load_pdf(p, n)), 9);
  const box = { x: 10, y: 20, width: 100, height: 40 };
  const rects = [];
  for (let i = 0; i < 9; i += 1) {
    const view = pagePreview(Module, i, 150);
    assert.deepEqual([view.width, view.height], [300, 200]);
    assert.deepEqual([view.image.width, view.image.height], [150, 100]);
    assert.equal(view.image.pixels.length, 150 * 100 * 4);
    const r = boxToRect(box, view);
    rects.push([r.x, r.y, r.width, r.height]);
  }
  assert.deepEqual(rects, [
    [10, 140, 100, 40], [50, 210, 100, 40], // as it is; then the same with a crop box
    [20, 10, 40, 100], [60, 80, 40, 100], // turned by 90 degrees
    [190, 20, 100, 40], [230, 90, 100, 40],
    [140, 190, 40, 100], [180, 260, 40, 100],
    [5, 70, 50, 20], // in units of 2 points
  ]);
  assert.equal(pagePreview(Module, 9, 100), null);
});
