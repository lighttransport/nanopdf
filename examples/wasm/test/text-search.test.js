import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { describeUnreadablePages, pageScrollTarget, withWasmBytes } from '../src/viewer-utils.js';

const file = (path) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/visual/${path}`, import.meta.url)));

async function viewer(path) {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  assert.ok(withWasmBytes(Module, file(path), (p, n) => Module._nanopdf_load_pdf(p, n)) > 0);
  const text = (p) => Module.UTF8ToString(p);
  return {
    Module,
    search(term, { pages = 'all', caseSensitive = 0, most = -1 } = {}) {
      const t = Module.stringToNewUTF8(term), p = Module.stringToNewUTF8(pages);
      try {
        return JSON.parse(text(Module._nanopdf_search_text(t, p, caseSensitive, 0, most)));
      } finally {
        Module._free(t);
        Module._free(p);
      }
    },
    points: (page, ...at) =>
      JSON.parse(text(Module._nanopdf_select_text_points(page, ...at))),
    rect: (page, ...box) => JSON.parse(text(Module._nanopdf_select_text_rect(page, ...box))),
    range: (page, start, length) =>
      JSON.parse(text(Module._nanopdf_select_text_range(page, start, length))),
    layout: (page) => JSON.parse(text(Module._nanopdf_extract_text_layout(page))),
    markdown: (page) => text(Module._nanopdf_page_to_markdown(page)),
  };
}

// See scripts/gen-text-page-fixture.py.
test('search finds text that is put together from pieces, scaled or divided', async () => {
  const { search } = await viewer('test_text_page.pdf');
  const [hello] = search('hello WORLD').results;
  assert.equal(hello.page, 0);
  assert.ok(Math.abs(hello.x - 20) < 0.1 && Math.abs(hello.width - 59.48) < 0.1);
  assert.ok(hello.y < 270 && hello.y + hello.height > 278);
  assert.ok(hello.context.includes('Hello world'));
  const [scaled] = search('Scaled').results;
  assert.ok(Math.abs(scaled.x - 120) < 0.1 && Math.abs(scaled.width - 61.14) < 0.1);
  const [divided] = search('example').results;
  assert.equal(divided.quads.length, 2);
  assert.ok(divided.quads[0].y > divided.quads[1].y);
  assert.equal(search('東京都庁').totalMatches, 1);
  assert.equal(search('縦書き').results[0].writingMode, 'vertical');
  assert.equal(search('Outside').totalMatches, 0);
});

test('search respects case, pages and the limit', async () => {
  const { search } = await viewer('test_text_page.pdf');
  assert.equal(search('HELLO', { caseSensitive: 1 }).totalMatches, 0);
  assert.equal(search('Hello', { caseSensitive: 1 }).totalMatches, 1);
  assert.equal(search('hello', { pages: '1' }).totalMatches, 0);
  assert.ok(search('e').totalMatches > 5);
  assert.equal(search('e', { most: 2 }).totalMatches, 2);
});

test('selection follows the text from one point to the other', async () => {
  const { search, points, rect, range } = await viewer('test_text_page.pdf');
  const [match] = search('An exam').results;
  const y = match.y + match.height / 2;
  const selected = points(0, match.x + 1, y, match.x + 30, y - 28);
  assert.match(selected.text, /^An exam-\nple of a\nline/);
  assert.equal(selected.segments.length, 3);
  // Backwards, and past the end of a line
  assert.equal(points(0, 200, y, match.x + 1, y).text, 'An exam-');
  assert.ok(points(0, 200, 20, 220, 10).error);
  assert.deepEqual(range(0, match.start, match.end - match.start).text, 'An exam');
  // A rectangle takes one column.
  assert.equal(rect(0, 110, 70, 200, 104).text, 'Right one\nright two');
});

test('exports have the words and lines that are shown', async () => {
  const { layout, markdown, search, range } = await viewer('test_text_page.pdf');
  const page = layout(0);
  const lines = page.lines.map((l) => l.text);
  assert.ok(lines.includes('Hello world'), lines.join('|'));
  assert.ok(lines.includes('E = mc2'), lines.join('|'));
  assert.ok(page.words.some((w) => w.text === 'world'));
  assert.ok(markdown(0).includes('Hello world'));
  const [hello] = search('Hello').results;
  const h = page.chars.find((c) => c.c === 'H' && Math.abs(c.y - hello.y) < 0.1);
  assert.equal(h.charIndex, hello.start);
  assert.equal(range(0, h.charIndex, 5).text, 'Hello');
});

test('characters have the name of their font', async () => {
  const { layout } = await viewer('synthetic_text_search_selection.pdf');
  const names = new Set(layout(0).chars.map((c) => c.fn));
  assert.deepEqual([...names].sort(), ['Helvetica', 'KozMinPr6N-Regular']);
});

test('text of hidden layers is not found', async () => {
  const { Module, layout } = await viewer('test_layers_switch.pdf');
  const count = () => layout(0).chars.length;
  const before = count();
  const layers = Module._nanopdf_get_layer_count();
  let changed = false;
  for (let i = 0; i < layers; ++i) {
    Module._nanopdf_set_layer_visible(i, 0);
    changed ||= count() !== before;
  }
  assert.ok(before > 0 && changed, `${before} characters, ${layers} layers`);
});

test('search says which pages it cannot read', async () => {
  const { search } = await viewer('test_text_page.pdf');
  assert.deepEqual(search('anything').unreadablePages, [2]);
  assert.deepEqual(search('anything', { pages: '0,1' }).unreadablePages, []);
  assert.equal(describeUnreadablePages([]), '');
  assert.match(describeUnreadablePages([2]), /text on page 3:/);
  assert.match(describeUnreadablePages([0, 1, 2, 3, 4, 5, 6]), /pages 1, 2, 3, 4, 5 and 2 more/);
});

test('Japanese text is found by the glyph numbers of its font', async () => {
  const { search } = await viewer('test_text_page.pdf');
  for (const text of ['あ一', '有限会社']) {
    assert.deepEqual(search(text).results.map((r) => r.page), [3], text);
  }
});

test('scrolling shows the page, or the place on it', () => {
  const at = {
    pageTop: 1000, pageLeft: 20, pageHeight: 800, scrollTop: 300, scrollLeft: 0,
    viewWidth: 600, viewHeight: 500, maxTop: 5000, maxLeft: 0,
  };
  assert.deepEqual(pageScrollTarget({ ...at, mode: 'top' }), { top: 988, left: 0 });
  assert.deepEqual(pageScrollTarget({ ...at, mode: 'bottom' }), { top: 1312, left: 0 });
  // A page that fits is shown from its top either way.
  assert.equal(pageScrollTarget({ ...at, mode: 'bottom', pageHeight: 300 }).top, 988);
  assert.equal(pageScrollTarget({ ...at, mode: 'top', maxTop: 700 }).top, 700);
  const rect = { x: 100, y: 600, width: 50, height: 10 };
  const top = pageScrollTarget({ ...at, mode: 'rect', rect }).top;
  assert.ok(top < 1600 && top + 500 > 1610);
  assert.equal(pageScrollTarget({ ...at, mode: 'rect', rect, scrollTop: 1300 }).top, 1300);
  const wide = pageScrollTarget({ ...at, mode: 'rect', rect: { ...rect, x: 900 }, maxLeft: 700 });
  assert.ok(wide.left < 920 && wide.left + 600 > 970);
  assert.equal(pageScrollTarget({ ...at, mode: 'rect', rect: null }).top, 988);
});
