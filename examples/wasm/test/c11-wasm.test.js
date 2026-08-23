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
  } finally {
    if (ptr) Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM rasterizes embedded Japanese CID TrueType fonts', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../data/7392(ライトトランスポートエンタテインメント様).pdf');
  let ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 2);
    ptr = 0;
    const text = Module.UTF8ToString(Module._nanopdf_extract_text(0));
    assert.match(text, /ライトトランスポートエンタテインメント株式会社/);
    assert.equal(Module._nanopdf_render_page(0, 298, 0, 36), 1);
    const width = Module._nanopdf_get_render_width();
    const height = Module._nanopdf_get_render_height();
    const pixels = Module._nanopdf_get_render_buffer();
    const size = Module._nanopdf_get_render_buffer_size();
    assert.equal(width, 298);
    assert.ok(height >= 421 && height <= 422);
    const rgba = new Uint8Array(Module.HEAPU8.buffer, pixels, size);
    const darkInRect = (x0, y0, x1, y1) => {
      let dark = 0;
      for (let y = y0; y < y1; y += 1) {
        for (let x = x0; x < x1; x += 1) {
          const i = (y * width + x) * 4;
          if (rgba[i] + rgba[i + 1] + rgba[i + 2] < 650) dark += 1;
        }
      }
      return dark;
    };
    assert.ok(darkInRect(120, 15, 200, 35) >= 10,
      'Japanese invoice title must be rasterized');
    assert.ok(darkInRect(35, 145, 285, 180) >= 200,
      'Japanese footer text must be rasterized');
    Module._nanopdf_release_render_buffer();

    // A one-off high-resolution render must not become retained WASM heap.
    assert.equal(Module._nanopdf_render_page(0, 1500, 0, 72), 1);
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
  const bytes = loadBytes('../../../data/dcsdd.pdf');
  let ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(typeof Module._nanopdf_close_pdf, 'function');
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 14);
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
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 14);
    ptr = 0;
  } finally {
    if (ptr) Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM bounds print-resolution JPEG heap on heavy pages', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const bytes = loadBytes('../../../data/dcsdd.pdf');
  let ptr = copyToWasm(Module, bytes);
  try {
    assert.equal(Module._nanopdf_load_pdf_owned(ptr, bytes.length), 14);
    ptr = 0;
    for (const page of [7, 9]) {
      assert.equal(Module._nanopdf_render_page(page, 700, 0, 72), 1);
      const size = Module._nanopdf_get_render_buffer_size();
      const pixels = new Uint8Array(
        Module.HEAPU8.buffer, Module._nanopdf_get_render_buffer(), size);
      let dark = 0;
      for (let i = 0; i < pixels.length; i += 4) {
        if (pixels[i] < 128 && pixels[i + 1] < 128 && pixels[i + 2] < 128) dark++;
      }
      assert.ok(dark > 1000, `heavy page ${page + 1} must contain rasterized artwork`);
      Module._nanopdf_release_render_buffer();
    }
    assert.ok(Module.HEAPU8.byteLength <= 40 * 1024 * 1024,
      `heavy-page WASM heap grew to ${Module.HEAPU8.byteLength} bytes`);
  } finally {
    if (ptr) Module._free(ptr);
    Module._nanopdf_shutdown();
  }
});

test('pure C11 WASM survives 100 alternating CJK and color-document opens', async () => {
  const Module = await createC11Module();
  assert.equal(Module._nanopdf_init(), 1);
  const documents = [
    { bytes: loadBytes('../../../data/dcsdd.pdf'), pages: 14 },
    { bytes: loadBytes('../../../data/7392(ライトトランスポートエンタテインメント様).pdf'), pages: 2 },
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
