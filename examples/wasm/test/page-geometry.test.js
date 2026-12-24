import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { addMarks, renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';
import { addStandardFonts } from './standard-fonts.js';

// Every page shows the same picture: see scripts/gen-page-geometry-text-fixture.py.
const pdf = new Uint8Array(fs.readFileSync(
  new URL('../../../tests/fixtures/forms/page-geometry-text.pdf', import.meta.url)));
const PAGES = 10;
globalThis.ImageData ??= class {
  constructor(data, width, height) { Object.assign(this, { data, width, height }); }
};

async function viewer(bytes = pdf, pages = PAGES) {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  await addStandardFonts(Module);
  assert.equal(withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_load_pdf(p, n)), pages);
  return Module;
}

function bytesFrom(Module, buffer, size) {
  const at = buffer();
  return Module.HEAPU8.slice(at, at + size());
}

function withString(Module, text, use) {
  const p = Module.stringToNewUTF8(text);
  try { return use(p); } finally { Module._free(p); }
}

function draw(Module, page) {
  const w = Module._nanopdf_get_page_width(page), h = Module._nanopdf_get_page_height(page);
  assert.deepEqual([w, h], [300, 200], `size of page ${page + 1}`);
  const { ok, imageData } = renderPageIntoImageData(Module, page, w, h, 72);
  assert.ok(ok, `page ${page + 1}`);
  assert.deepEqual([imageData.width, imageData.height], [300, 200], `picture of page ${page + 1}`);
  // The colour at a point from the lower left corner.
  const at = (x, y) => [...imageData.data.slice(((199 - y) * 300 + x) * 4).slice(0, 3)];
  const dark = (x, y, width, height) => {
    let count = 0;
    for (let i = x; i < x + width; ++i)
      for (let j = y; j < y + height; ++j) count += Math.max(...at(i, j)) < 128;
    return count;
  };
  return { at, dark };
}

const near = (got, want, by, what) =>
  assert.ok(got.every((v, i) => Math.abs(v - want[i]) <= by), `${what}: ${got} is not ${want}`);

function checkPicture(Module, page) {
  const { at, dark } = draw(Module, page);
  near(at(280, 20), [255, 0, 0], 4, `red square of page ${page + 1}`);
  near(at(20, 20), [0, 0, 255], 4, `blue square of page ${page + 1}`);
  near(at(280, 180), [255, 255, 255], 0, `empty corner of page ${page + 1}`);
  assert.ok(dark(18, 156, 90, 26) > 150, `text of page ${page + 1}`);
  assert.equal(dark(120, 110, 170, 85), 0, `rest of page ${page + 1}`);
}

function search(Module, page, text) {
  return withString(Module, text, (t) => withString(Module, String(page), (p) =>
    JSON.parse(Module.UTF8ToString(Module._nanopdf_search_text(t, p, 0, -1))).results));
}

test('turned and cropped pages are drawn as shown', async () => {
  const Module = await viewer();
  for (let page = 0; page < PAGES; ++page) checkPicture(Module, page);
});

test('lines are put together as they are shown', async () => {
  const Module = await viewer();
  for (let page = 0; page < PAGES; ++page) {
    const layout = JSON.parse(Module.UTF8ToString(Module._nanopdf_extract_text_layout(page)));
    assert.deepEqual([layout.pageWidth, layout.pageHeight], [300, 200]);
    const line = layout.lines.find((l) => l.text === 'Corner');
    assert.ok(line, `line of page ${page + 1}`);
    assert.equal(line.rotation, 0, `angle on page ${page + 1}`);
    const word = layout.words.find((w) => w.text === 'Corner');
    // The box reaches below the line that the text stands on, at 160.
    near([word.x, word.y, word.w], [20, 155.2, line.w], 0.01, `word of page ${page + 1}`);
    assert.ok(search(Module, page, 'cORNER')[0].context.includes('Corner'));
  }
});

test('text and form fields are where they are shown', async () => {
  const Module = await viewer();
  const { fields } = JSON.parse(Module.UTF8ToString(Module._nanopdf_get_form_fields()));
  assert.equal(fields.length, PAGES);
  const first = search(Module, 0, 'Corner')[0];
  for (let page = 0; page < PAGES; ++page) {
    const [match] = search(Module, page, 'Corner');
    const box = (q) => [q.x, q.y, q.width, q.height];
    near(box(match), box(first), 0.6, `text of page ${page + 1}`);
    near(box(match.quads[0]), box(first.quads[0]), 0.6, `outline on page ${page + 1}`);
    match.quads[0].points.forEach((p, i) => {
      const want = first.quads[0].points[i];
      near([p.x, p.y], [want.x, want.y], 0.6, `corner ${i} on page ${page + 1}`);
    });
    const [widget] = fields[page].widgets;
    assert.equal(widget.page, page);
    near(box(widget.rect), [100, 80, 120, 24], 0.01, `field of page ${page + 1}`);

    const y = first.y + first.height / 2;
    const selected = JSON.parse(Module.UTF8ToString(Module._nanopdf_select_text_points(
      page, first.x + 2, y, first.x + first.width - 2, y)));
    assert.equal(selected.text, 'Corner', `selection on page ${page + 1}`);
    near(box(selected.bbox), box(first), 1, `selection on page ${page + 1}`);
    const inside = JSON.parse(Module.UTF8ToString(
      Module._nanopdf_select_text_rect(page, 10, 150, 120, 190)));
    assert.equal(inside.text.trim(), 'Corner', `rectangle on page ${page + 1}`);
  }
});

for (const intoPage of [false, true]) test(`marks are ${intoPage ? 'drawn' : 'saved'} where they were put`, async () => {
  const Module = await viewer();
  const marks = [];
  for (let page = 0; page < PAGES; ++page) {
    marks.push({ page, type: 'highlight', x: 150, y: 120, w: 60, h: 20, color: { r: 0, g: 1, b: 0 }, alpha: 1 },
      { page, type: 'line', markupKind: 'underline', quad: { x: 150, y: 150, w: 60, h: 20 },
        color: { r: 1, g: 0, b: 0 }, alpha: 1 });
  }
  const saved = await viewer(addMarks(Module, pdf, marks, { draw: intoPage }).bytes);
  for (let page = 0; page < PAGES; ++page) {
    const { at } = draw(saved, page);
    near(at(180, 130), [0, 255, 0], 4, `highlight on page ${page + 1}`);
    near(at(180, 115), [255, 255, 255], 0, `below the highlight on page ${page + 1}`);
    near(at(215, 130), [255, 255, 255], 0, `beside the highlight on page ${page + 1}`);
    // The line is along the lower edge.
    const red = (x, y0, y1) => {
      for (let y = y0; y < y1; ++y) if (at(x, y)[1] < 200) return true;
      return false;
    };
    assert.ok(red(180, 149, 155), `underline on page ${page + 1}`);
    assert.ok(!red(180, 157, 172), `above the underline on page ${page + 1}`);
  }
});
