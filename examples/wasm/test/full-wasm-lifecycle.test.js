import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { withWasmBytes } from '../src/viewer-utils.js';

function loadBytes(relativePath) {
  return fs.readFileSync(new URL(relativePath, import.meta.url));
}

function loadPdf(Module, bytes) {
  const owned = typeof Module._nanopdf_load_pdf_owned === 'function';
  return withWasmBytes(Module, bytes,
    (ptr, size) => owned
      ? Module._nanopdf_load_pdf_owned(ptr, size)
      : Module._nanopdf_load_pdf(ptr, size),
    { label: 'test PDF', transferOwnership: owned });
}

test('full WASM viewer close and failed replacement leave an empty reusable reader', async () => {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  const primary = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  const replacement = loadBytes(
    '../../../tests/fixtures/visual/synthetic_text_search_selection.pdf');
  try {
    assert.equal(typeof Module._nanopdf_close_pdf, 'function');
    assert.equal(typeof Module._nanopdf_load_pdf_owned, 'function');
    assert.equal(loadPdf(Module, primary), 1);
    Module._nanopdf_close_pdf();
    assert.equal(Module._nanopdf_get_page_count(), 0);
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);

    assert.equal(loadPdf(Module, primary), 1);
    assert.equal(loadPdf(Module, new Uint8Array([0x25, 0x50, 0x44, 0x46, 0x2d])), 0);
    assert.equal(Module._nanopdf_get_page_count(), 0);
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);

    assert.equal(loadPdf(Module, replacement), 1);
    assert.equal(Module._nanopdf_get_page_count(), 1);
  } finally {
    Module._nanopdf_shutdown();
  }
});

test('full WASM module renders into a bounded buffer', async () => {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  const pdf = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  try {
    assert.equal(loadPdf(Module, pdf), 1);
    assert.equal(Module._nanopdf_render_page(0, 700, 420, 72), 1);
    const width = Module._nanopdf_get_render_width();
    const height = Module._nanopdf_get_render_height();
    const size = Module._nanopdf_get_render_buffer_size();
    assert.equal(width, 700);
    assert.equal(height, 420);
    assert.equal(size, width * height * 4);
    const pixels = new Uint8Array(
      Module.HEAPU8.buffer, Module._nanopdf_get_render_buffer(), size);
    let dark = 0;
    for (let i = 0; i < pixels.length; i += 4) {
      if (pixels[i] < 128 && pixels[i + 1] < 128 && pixels[i + 2] < 128) dark++;
    }
    assert.ok(dark > 1000);
    assert.ok(Module.HEAPU8.byteLength <= 48 * 1024 * 1024,
      `shared C11 render heap grew to ${Module.HEAPU8.byteLength} bytes`);
    Module._nanopdf_release_render_buffer();
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);
    assert.ok(Module._nanopdf_get_render_buffer_capacity() >= size);
    assert.ok(Module._nanopdf_get_render_buffer_capacity() <= 8 * 1024 * 1024);

    assert.equal(Module._nanopdf_render_page(0, 2000, 1200, 72), 1);
    assert.ok(Module._nanopdf_get_render_buffer_size() > 8 * 1024 * 1024);
    Module._nanopdf_release_render_buffer();
    assert.equal(Module._nanopdf_get_render_buffer_capacity(), 0);
  } finally {
    Module._nanopdf_shutdown();
  }
});

test('full WASM composes selected PDF pages and an image with a target size', async () => {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  const first = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  const second = loadBytes('../../../tests/fixtures/visual/synthetic_text_search_selection.pdf');
  // Two pixels: opaque red, and nothing.
  const pixels = new Uint8Array([255, 0, 0, 255, 0, 0, 0, 0]);
  const addPdf = (bytes, pages) => {
    const selection = Module.stringToNewUTF8(JSON.stringify(pages));
    try {
      return withWasmBytes(Module, bytes,
        (ptr, size) => Module._nanopdf_merge_add_pdf_pages(ptr, size, selection),
        { label: 'test compose PDF' });
    } finally { Module._free(selection); }
  };
  try {
    Module._nanopdf_merge_start();
    assert.equal(addPdf(first, [9]), 0);
    Module._nanopdf_merge_start();
    assert.equal(addPdf(first, [0]), 1);
    assert.equal(addPdf(second, [0]), 1);
    assert.equal(withWasmBytes(Module, pixels,
      (ptr) => Module._nanopdf_merge_add_pixels(ptr, 2, 1),
      { label: 'test compose image' }), 1);
    // Only JPEGs are taken as files.
    assert.equal(withWasmBytes(Module, second,
      (ptr, size) => Module._nanopdf_merge_add_image(ptr, size), { label: 'no image' }), 0);
    assert.equal(Module._nanopdf_merge_finish(), 1,
      Module.UTF8ToString(Module._nanopdf_get_last_error()));
    const ptr = Module._nanopdf_merge_get_buffer();
    const size = Module._nanopdf_merge_get_size();
    assert.ok(size > 0);
    const output = new Uint8Array(Module.HEAPU8.buffer, ptr, size).slice();
    Module._nanopdf_merge_clear();
    assert.equal(Module._nanopdf_merge_get_size(), 0);
    assert.equal(loadPdf(Module, output), 3);
    assert.deepEqual([Module._nanopdf_get_page_width(2), Module._nanopdf_get_page_height(2)], [2, 1]);
    assert.equal(Module._nanopdf_render_page(2, 2, 1, 72), 1);
    const drawn = Module._nanopdf_get_render_buffer();
    [255, 0, 0, 255, 255, 255, 255, 255].forEach((want, i) =>
      assert.ok(Math.abs(Module.HEAPU8[drawn + i] - want) < 4, `value ${i}`));
    Module._nanopdf_merge_start();
    assert.equal(withWasmBytes(Module, output,
      (data, length) => Module._nanopdf_merge_add_pdf(data, length),
      { label: 'legacy merge input' }), 1);
    assert.equal(withWasmBytes(Module, first,
      (data, length) => Module._nanopdf_merge_add_pdf(data, length),
      { label: 'legacy merge input' }), 2);
    Module._nanopdf_merge_clear();
    assert.equal(withWasmBytes(Module, output,
      (data, length) => Module._nanopdf_diet_bytes_target(data, length, 150, 75, 1024),
      { label: 'test target diet' }), 1);
    const reducedSize = Module._nanopdf_export_get_size();
    assert.ok(reducedSize > 0 && reducedSize <= size);
    const reduced = new Uint8Array(Module.HEAPU8.buffer,
      Module._nanopdf_export_get_buffer(), reducedSize).slice();
    Module._nanopdf_export_clear_buffer();
    assert.equal(Module._nanopdf_export_get_size(), 0);
    assert.equal(loadPdf(Module, reduced), 3);
  } finally {
    Module._nanopdf_shutdown();
  }
});
