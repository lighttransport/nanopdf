import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';

// Every page shows the same picture: see scripts/gen-page-geometry-text-fixture.py.
const pdf = new Uint8Array(fs.readFileSync(
  new URL('../../../tests/fixtures/forms/page-geometry-text.pdf', import.meta.url)));
const PAGES = 10;
const NANOPDF_C = 2;
const LIGHTVG = 0;
globalThis.ImageData ??= class {
  constructor(data, width, height) { Object.assign(this, { data, width, height }); }
};

async function viewer(bytes = pdf, pages = PAGES, backend = NANOPDF_C) {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  assert.equal(Module._nanopdf_set_render_backend(backend), 1);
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
    JSON.parse(Module.UTF8ToString(Module._nanopdf_search_text(t, p, 0, 0, -1))).results));
}

for (const [name, backend] of [['nanopdf-c', NANOPDF_C], ['LightVG', LIGHTVG]]) {
  test(`turned and cropped pages are drawn as shown with ${name}`, async () => {
    const Module = await viewer(pdf, PAGES, backend);
    for (let page = 0; page < PAGES; ++page) checkPicture(Module, page);
  });
}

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

test('marks and notes are saved where they were put', async () => {
  const Module = await viewer();
  assert.equal(withWasmBytes(Module, pdf, (p, n) => Module._nanopdf_edit_load(p, n)), 1);
  for (let page = 0; page < PAGES; ++page) {
    assert.equal(Module._nanopdf_edit_add_markup(page, 0, 150, 120, 60, 20, 0, 1, 0, 1), 1);
    assert.equal(Module._nanopdf_edit_add_markup(page, 1, 150, 150, 60, 20, 1, 0, 0, 1), 1);
  }
  assert.equal(Module._nanopdf_edit_save(), 1);
  const saved = await viewer(
    bytesFrom(Module, Module._nanopdf_edit_get_buffer, Module._nanopdf_edit_get_size));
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

for (const [name, backend] of [['nanopdf-c', NANOPDF_C], ['LightVG', LIGHTVG]]) {
  test(`pages saved as pictures keep their content with ${name}`, async () => {
    const Module = await viewer(pdf, PAGES, backend);
    const doc = withWasmBytes(Module, pdf, (p, n) => Module._nanopdf_doc_load(p, n));
    assert.ok(doc >= 0);
    Module._nanopdf_work_clear();
    assert.equal(Module._nanopdf_work_add_all_pages(doc), 0);
    for (let page = 0; page < PAGES; ++page)
      Module._nanopdf_annot_add_rect(page, 150, 120, 60, 20, 0, 0, 1, 0, 1, 1);
    // One is turned further.
    const turned = Module._nanopdf_work_add_page(doc, 3);
    assert.equal(Module._nanopdf_work_rotate_page(turned, 90), 1);
    assert.equal(Module._nanopdf_export_pdf(), 1);
    const out = bytesFrom(Module, Module._nanopdf_export_get_buffer, Module._nanopdf_export_get_size);
    Module._nanopdf_doc_close(doc);
    const saved = await viewer(out, PAGES + 1);
    const close = (got, want, what) => near(got, want, 12, what); // JPEG
    for (let page = 0; page < PAGES; ++page) {
      const { at, dark } = draw(saved, page);
      close(at(280, 20), [255, 0, 0], `red square of page ${page + 1}`);
      close(at(20, 20), [0, 0, 255], `blue square of page ${page + 1}`);
      close(at(180, 130), [0, 255, 0], `added box on page ${page + 1}`);
      assert.ok(dark(18, 156, 90, 26) > 150, `text of page ${page + 1}`);
    }
    assert.equal(saved._nanopdf_get_page_width(PAGES), 200);
    assert.equal(saved._nanopdf_get_page_height(PAGES), 300);
    const { imageData } = renderPageIntoImageData(saved, PAGES, 200, 300, 72);
    // Turned clockwise, the lower left corner becomes the upper left one.
    close([...imageData.data.slice((20 * 200 + 20) * 4).slice(0, 3)], [0, 0, 255], 'turned page');
  });
}

test('extracted and joined pages stay turned and cropped', async () => {
  const Module = await viewer();
  const pages = [...Array(PAGES).keys()].filter((p) => p !== 8); // /UserUnit is not kept
  assert.equal(withString(Module, JSON.stringify(pages), Module._nanopdf_split_pages), 1);
  const merged = () =>
    bytesFrom(Module, Module._nanopdf_merge_get_buffer, Module._nanopdf_merge_get_size);
  const split = await viewer(merged(), pages.length);
  for (let page = 0; page < pages.length; ++page) {
    checkPicture(split, page);
    assert.equal(search(split, page, 'Corner').length, 1);
  }
  Module._nanopdf_merge_start();
  const ok = withString(Module, JSON.stringify(pages), (list) =>
    withWasmBytes(Module, pdf, (p, n) => Module._nanopdf_merge_add_pdf_pages(p, n, list)));
  assert.equal(ok, pages.length);
  assert.equal(Module._nanopdf_merge_finish(), 1);
  const joined = await viewer(merged(), pages.length);
  for (let page = 0; page < pages.length; ++page) checkPicture(joined, page);
});
