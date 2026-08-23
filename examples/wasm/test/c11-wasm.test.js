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
    assert.equal(text,
      'SEARCHABLE HORIZONTAL TEXT\nSelect this horizontal line.\n縦書き日本語');
  } finally {
    Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM software renderer returns RGBA pixels', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  let ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(typeof Module._nanopdf_load_pdf_owned, 'function');
    assert.ok(Module._nanopdf_load_pdf_owned(ptr, bytes.length) > 0);
    ptr = 0;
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
    const rgba = new Uint8Array(Module.HEAPU8.buffer, pixels, size);
    for (let i = 3; i < rgba.length; i += 4) {
      assert.equal(rgba[i], 255, 'canvas RGBA output must be opaque');
    }
    Module._nanopdf_release_render_buffer();
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);
    assert.equal(typeof Module._nanopdf_get_render_buffer_capacity, 'function');
    const retainedCapacity = Module._nanopdf_get_render_buffer_capacity();
    assert.ok(retainedCapacity >= size);
    assert.ok(retainedCapacity <= 8 * 1024 * 1024);

    // An identical repaint is served from the bounded native page cache and
    // exposes the same caller-owned storage without another allocation.
    assert.equal(Module._nanopdf_render_page(0, 306, 0, 36), 1);
    assert.equal(Module._nanopdf_get_render_buffer(), pixels);
    assert.equal(Module._nanopdf_get_render_buffer_size(), size);
    Module._nanopdf_release_render_buffer();

    // A one-off high-resolution render must not become retained WASM heap.
    assert.equal(Module._nanopdf_render_page(0, 2000, 0, 72), 1);
    assert.ok(Module._nanopdf_get_render_buffer_size() > 8 * 1024 * 1024);
    assert.ok(Module._nanopdf_get_render_buffer_capacity() > 8 * 1024 * 1024);
    Module._nanopdf_release_render_buffer();
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);
    assert.equal(Module._nanopdf_get_render_buffer_capacity(), 0);
  } finally {
    if (ptr) Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM close releases viewing state and permits another load', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../tests/fixtures/visual/test_winding.pdf');
  let ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(typeof Module._nanopdf_close_pdf, 'function');
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 1);
    ptr = 0;
    assert.equal(Module._nanopdf_render_page(0, 96, 0, 72), 1);
    assert.ok(Module._nanopdf_get_render_buffer_size() > 0);
    Module._nanopdf_close_pdf();
    assert.equal(Module._nanopdf_get_page_count(), 0);
    assert.equal(Module._nanopdf_get_render_buffer_size(), 0);

    const malformed = new Uint8Array([0x25, 0x50, 0x44, 0x46, 0x2d]);
    ptr = copyToWasm(Module, malformed);
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, malformed.length), 0);
    ptr = 0;
    assert.equal(Module._nanopdf_get_page_count(), 0);

    ptr = copyToWasm(Module, bytes);
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 1);
    ptr = 0;
  } finally {
    if (ptr) Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM survives 100 alternating CJK and color-document opens', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const documents = [
    {
      bytes: loadBytes('../../../tests/fixtures/visual/synthetic_text_search_selection.pdf'),
      pages: 1,
    },
    { bytes: loadBytes('../../../tests/fixtures/visual/test_cmyk.pdf'), pages: 1 },
  ];
  const hashes = new Map();
  let warmedHeapSize = 0;
  try {
    for (let i = 0; i < 100; i++) {
      const document = documents[i % documents.length];
      let ptr = copyToWasm(Module, document.bytes);
      assert.equal(Module._nanopdf_load_pdf_owned(ptr, document.bytes.length), document.pages);
      ptr = 0;
      assert.equal(Module._nanopdf_render_page(0, 96, 0, 72), 1);
      const size = Module._nanopdf_get_render_buffer_size();
      const pixels = new Uint8Array(
        Module.HEAPU8.buffer, Module._nanopdf_get_render_buffer(), size);
      let hash = 2166136261;
      for (let j = 0; j < pixels.length; j++) {
        hash ^= pixels[j];
        hash = Math.imul(hash, 16777619);
      }
      const key = i % documents.length;
      if (hashes.has(key)) assert.equal(hash >>> 0, hashes.get(key));
      else hashes.set(key, hash >>> 0);
      Module._nanopdf_release_render_buffer();
      Module._nanopdf_close_pdf();
      if (i === 3) warmedHeapSize = Module.HEAPU8.byteLength;
      if (i > 3) assert.equal(Module.HEAPU8.byteLength, warmedHeapSize);
    }
  } finally {
    Module._nanopdf_shutdown();
  }
});
