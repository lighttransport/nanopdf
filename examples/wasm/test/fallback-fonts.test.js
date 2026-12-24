import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { createFontSupply, describeMissingFonts, takeMissingFonts } from '../src/fallback-fonts.js';
import { CDN_JAPANESE_FONT, fetchFontFile } from '../src/font-loader.js';
import { pagePreview } from '../src/signature-box.js';
import { renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';

const root = new URL('../../../', import.meta.url);
const read = (path) => new Uint8Array(fs.readFileSync(new URL(path, root)));
const pdf = read('tests/fixtures/visual/test_fallback_fonts.pdf');
globalThis.ImageData ??= class {
  constructor(data, width, height) { Object.assign(this, { data, width, height }); }
};

async function viewer() {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  const load = () => withWasmBytes(Module, pdf, (p, n) => Module._nanopdf_load_pdf(p, n));
  assert.equal(load(), 8);
  const dark = (page) => {
    const { ok, imageData } = renderPageIntoImageData(Module, page, 400, 300, 72);
    assert.ok(ok);
    let count = 0;
    for (let i = 0; i < imageData.data.length; i += 4) count += imageData.data[i] < 128;
    return count;
  };
  return { Module, load, dark };
}

test('the site has the standard fonts', async () => {
  const { Module, load, dark } = await viewer();
  const supply = createFontSupply(Module, 'fonts', async ([url]) => read(`examples/wasm/public/${url}`));
  assert.equal(dark(2), 0);
  const missing = takeMissingFonts(Module);
  assert.notEqual(missing, 0);
  assert.deepEqual(await supply.load(missing), { loaded: missing, failed: 0 });
  assert.ok(dark(2) > 100);
  assert.equal(takeMissingFonts(Module), 0);
  assert.equal((await supply.load(0x3fff & ~missing)).failed, 0);
  for (const page of [0, 2, 3]) assert.ok(dark(page) > 100, `page ${page + 1}`);
  assert.equal(takeMissingFonts(Module), 0);
  const shown = dark(2);
  assert.equal(load(), 8);
  assert.equal(dark(2), shown);
  // The page in the Sign dialog says what it lacks too, also as the first thing drawn.
  const other = await viewer();
  const { image } = pagePreview(other.Module, 2, 400);
  assert.ok(image.pixels.every((v, i) => i % 4 !== 0 || v >= 128));
  assert.equal(takeMissingFonts(other.Module), missing);
});

test('a font that a page lacks is fetched once, and later documents keep it', async () => {
  const { Module, load, dark } = await viewer();
  const fetched = [];
  const supply = createFontSupply(Module, 'fonts', async (urls) => {
    fetched.push(...urls);
    return read(urls[0]);
  });
  assert.equal(dark(7), 0);
  const missing = takeMissingFonts(Module);
  assert.equal(missing, 1 << 14);
  assert.equal(takeMissingFonts(Module), 0);
  // Asked for twice while it is on its way.
  const got = { loaded: missing, failed: 0 };
  assert.deepEqual(await Promise.all([supply.load(missing), supply.load(missing)]), [got, got]);
  assert.deepEqual(fetched, ['fonts/noto-sans-jp/NotoSansJP-Regular.otf']);
  const shown = dark(7);
  assert.ok(shown > 100, String(shown));
  assert.equal(takeMissingFonts(Module), 0);
  assert.equal(load(), 8);
  assert.equal(dark(7), shown);
  assert.equal(dark(1), 0); // invisible text needs no font
  assert.equal(takeMissingFonts(Module), 0);
  // All others are there under the names that are asked for.
  assert.deepEqual(await supply.load(0xffff & ~missing), { loaded: 0xffff & ~missing, failed: 0 });
});

test('the CDN is only used when asked, and failures are reported', async () => {
  const { Module, dark } = await viewer();
  const fetched = [];
  let cdnWorks = false;
  const supply = createFontSupply(Module, 'site', async (urls) => {
    fetched.push(urls);
    if (cdnWorks && urls.includes(CDN_JAPANESE_FONT)) {
      return read('fonts/noto-sans-jp/NotoSansJP-Regular.otf');
    }
    throw new Error('not there');
  });
  const warn = console.warn;
  console.warn = () => {};
  try {
    dark(7);
    const missing = takeMissingFonts(Module);
    assert.equal(missing, 1 << 14);
    const site = ['site/noto-sans-jp/NotoSansJP-Regular.otf'];
    assert.deepEqual(await supply.load(missing), { loaded: 0, failed: missing });
    assert.deepEqual(await supply.load(missing), { loaded: 0, failed: missing });
    assert.deepEqual(fetched, [site]);
    assert.equal(describeMissingFonts(missing).cdn, true);
    assert.equal(describeMissingFonts(1).cdn, false);
    cdnWorks = true;
    assert.deepEqual(await supply.load(missing, { cdn: true }), { loaded: missing, failed: 0 });
    assert.deepEqual(fetched, [site, [...site, CDN_JAPANESE_FONT]]);
    assert.ok(dark(7) > 100);
    assert.equal(takeMissingFonts(Module), 0);
    // The CDN has no copy of the other fonts.
    assert.deepEqual(await supply.load(1, { cdn: true }), { loaded: 0, failed: 1 });
    assert.equal(fetched.at(-1).length, 1);
  } finally {
    console.warn = warn;
  }
});

test('an answer that is not a font is not used', async () => {
  const answers = {
    page: new Response('<!DOCTYPE html>'),
    gone: new Response('', { status: 404 }),
    font: new Response(new Uint8Array([0, 1, 0, 0, 9])),
  };
  const real = globalThis.fetch;
  globalThis.fetch = async (url) => answers[url].clone();
  try {
    assert.deepEqual([...await fetchFontFile(['page', 'gone', 'font'])], [0, 1, 0, 0, 9]);
    await assert.rejects(fetchFontFile(['page']), /not a font/);
    await assert.rejects(fetchFontFile(['font', 'gone'].slice(1)), /404/);
  } finally {
    globalThis.fetch = real;
  }
});
