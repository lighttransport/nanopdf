// Marks are saved as comments that programs can still change, each with its picture.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { addMarks, renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';

const file = (path) => new Uint8Array(fs.readFileSync(new URL(`../../../${path}`, import.meta.url)));
const pdf = file('tests/fixtures/forms/page-geometry.pdf');
const PAGES = 9; // each shows 300 x 200 points
const red = { r: 1, g: 0, b: 0 };

async function open(bytes) {
  const Module = await createModule();
  Module._nanopdf_init();
  const pages = withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_load_pdf(p, n));
  assert.ok(pages > 0, Module.UTF8ToString(Module._nanopdf_get_last_error()));
  return Module;
}

const all = [
  { type: 'rect', x: 10, y: 150, w: 40, h: 30, filled: true },
  { type: 'oval', x: 60, y: 150, w: 40, h: 30, lineWidth: 4, dash: 'dashed' },
  { type: 'line', x1: 110, y1: 165, x2: 150, y2: 165, lineWidth: 4 },
  { type: 'arrow', x1: 160, y1: 165, x2: 200, y2: 165, lineWidth: 4, dash: 'dotted' },
  { type: 'ink', points: [{ x: 210, y: 165 }, { x: 230, y: 165 }, { x: 250, y: 165 }], lineWidth: 4 },
  { type: 'highlight', x: 10, y: 120, w: 40, h: 20, alpha: 0.4 },
  { type: 'line', markupKind: 'strike', quad: { x: 60, y: 120, w: 40, h: 20 } },
  { type: 'ink', markupKind: 'squiggly', quad: { x: 110, y: 120, w: 40, h: 20 } },
  { type: 'text', x: 10, y: 60, w: 100, h: 20, text: 'MMMM', fontSize: 20 },
  { type: 'image', x: 160, y: 60, w: 40, h: 40, pixels: { width: 1, height: 2,
    data: new Uint8Array([0, 255, 0, 255, 0, 0, 255, 255]) } },
  { type: 'link', x: 210, y: 60, w: 40, h: 20, destPage: 3 },
].map((a) => ({ color: red, ...a }));

test('every kind of mark is a comment that looks as it was drawn', async () => {
  const Module = await open(pdf);
  const marks = Array.from({ length: PAGES }, (_, page) => all.map((a) => ({ ...a, page }))).flat();
  const { bytes, missing } = addMarks(Module, pdf, marks);
  assert.equal(missing, 0);
  // It is an update, so that nothing of the document changes.
  assert.deepEqual(bytes.slice(0, pdf.length), pdf);
  const body = Buffer.from(bytes).toString('latin1');
  for (const [kind, count] of [['Square', 1], ['Circle', 1], ['Line', 2], ['Ink', 1], ['Highlight', 1],
    ['StrikeOut', 1], ['Squiggly', 1], ['FreeText', 1], ['Stamp', 1], ['Link', 1]]) {
    assert.equal(body.split(new RegExp(`/Subtype\\s*/${kind}\\b`)).length - 1, count * PAGES, kind);
  }
  const saved = await open(bytes);
  for (let page = 0; page < PAGES; ++page) {
    const { imageData } = renderPageIntoImageData(saved, page, 300, 200, 72);
    const at = (x, y) => [...imageData.data.slice(4 * ((199 - y) * 300 + x), 4 * ((199 - y) * 300 + x) + 3)];
    const near = (x, y, want) => at(x, y).forEach((v, i) =>
      assert.ok(Math.abs(v - want[i]) < 40, `page ${page + 1} at ${x}, ${y}: ${at(x, y)}`));
    near(30, 165, [255, 0, 0]);
    near(80, 165, [255, 255, 255]);
    near(130, 165, [255, 0, 0]);
    near(230, 165, [255, 0, 0]);
    near(30, 130, [255, 153, 153]);
    near(180, 90, [0, 255, 0]);
    near(180, 70, [0, 0, 255]);
  }
});

test('Japanese text needs a font, and marks that cannot be saved are refused', async () => {
  const Module = await open(pdf);
  const mark = { ...all[8], page: 0, text: '日本' };
  const font = file('fonts/noto-sans-jp/NotoSansJP-Regular.otf');
  const { bytes, missing } = addMarks(Module, pdf, [mark], { font });
  assert.equal(missing, 0);
  assert.ok(bytes.length < pdf.length + 60000);
  assert.throws(() => addMarks(Module, pdf, [{ ...all[0], page: PAGES }]));
  assert.throws(() => addMarks(Module, pdf, [{ ...all[0], page: 0, w: 0 }]));
  assert.throws(() => addMarks(Module, new Uint8Array([1, 2]), [{ ...all[0], page: 0 }]));
});

test('a locked file stays locked', async () => {
  const locked = file('tests/fixtures/encryption/nested-form-r6.pdf'); // opens without a password
  const Module = await open(pdf);
  const { bytes } = addMarks(Module, locked, [{ ...all[0], page: 0 }]);
  assert.deepEqual(bytes.slice(0, locked.length), locked);
  const added = Buffer.from(bytes.slice(locked.length)).toString('latin1');
  assert.match(added, /\/Encrypt/);
  await open(bytes);
});
