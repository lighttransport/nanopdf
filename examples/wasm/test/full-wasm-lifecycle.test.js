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

test('full WASM module renders through its shared C11 document and bounded buffer', async () => {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  const pdf = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  try {
    assert.equal(loadPdf(Module, pdf), 1);
    assert.equal(Module._nanopdf_c11_reader_active(), 1);
    assert.equal(Module._nanopdf_render_backend_available(2), 1);
    assert.equal(Module._nanopdf_set_render_backend(2), 1);
    assert.equal(Module._nanopdf_get_render_backend(), 2);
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
