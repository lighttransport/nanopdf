import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createC11Module from '../src/nanopdf-c.js';

function loadBytes(relativePath) {
  return fs.readFileSync(new URL(relativePath, import.meta.url));
}

function copyToWasm(Module, bytes) {
  const ptr = Module._malloc(bytes.length);
  assert.notEqual(ptr, 0);
  Module.HEAPU8.set(bytes, ptr);
  return ptr;
}

test('pure C11 WASM parses mixed writing modes and extracts text', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../tests/fixtures/visual/synthetic_text_search_selection.pdf');
  const ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(Module._nanopdf_load_pdf(ptr, bytes.length), 1);
    assert.equal(Module._nanopdf_get_page_count(), 1);
    assert.equal(Module._nanopdf_get_page_width(0), 612);
    assert.equal(Module._nanopdf_get_page_height(0), 792);
    const textPtr = Module._nanopdf_extract_text(0);
    const text = Module.UTF8ToString(textPtr);
    assert.match(text, /SEARCHABLE HORIZONTAL TEXT/);
    assert.match(text, /縦書き日本語/);
  } finally {
    Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM software renderer returns RGBA pixels', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  const ptr = copyToWasm(Module, bytes);
  try {
    assert.ok(Module._nanopdf_load_pdf(ptr, bytes.length) > 0);
    assert.equal(Module._nanopdf_has_rendering(), 1);
    assert.equal(Module._nanopdf_render_page(0, 306, 0, 36), 1);
    const width = Module._nanopdf_get_render_width();
    const height = Module._nanopdf_get_render_height();
    const size = Module._nanopdf_get_render_buffer_size();
    const pixels = Module._nanopdf_get_render_buffer();
    assert.ok(width > 0);
    assert.ok(height > 0);
    assert.notEqual(pixels, 0);
    assert.equal(size, width * height * 4);
    Module._nanopdf_release_render_buffer();
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);
  } finally {
    Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});
