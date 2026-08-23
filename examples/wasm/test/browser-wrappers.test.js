import assert from 'node:assert/strict';
import test from 'node:test';

import NanoPDF from '../../../src/nanopdf-wasm.js';
import { NanoPDF as ExampleNanoPDF } from '../../nanopdfjs/src/nanopdf.js';

function mockModule(malloc) {
  const heap = new Uint8Array(64);
  heap[0] = 0x5a;
  const freed = [];
  return {
    HEAPU8: heap,
    freed,
    _nanopdf_malloc: malloc,
    _nanopdf_free: (ptr) => freed.push(ptr),
    _nanopdf_load_pdf: () => 1,
    _nanopdf_doc_load: () => 4,
  };
}

for (const [name, Wrapper] of [
  ['library wrapper', NanoPDF],
  ['example wrapper', ExampleNanoPDF],
]) {
  test(`${name} preserves sentinel returns on allocation failure`, () => {
    const Module = mockModule(() => 0);
    const pdf = new Wrapper(Module);
    assert.equal(pdf.loadPDF(new Uint8Array([1, 2])), 0);
    assert.equal(pdf.docLoad(new Uint8Array([1, 2])), -1);
    assert.equal(Module.HEAPU8[0], 0x5a);
    assert.deepEqual(Module.freed, []);
  });

  test(`${name} frees upload storage when a native call throws`, () => {
    const Module = mockModule(() => 8);
    Module._nanopdf_load_pdf = () => { throw new Error('native trap'); };
    const pdf = new Wrapper(Module);
    assert.throws(() => pdf.loadPDF(new Uint8Array([1, 2])), /native trap/);
    assert.deepEqual(Module.freed, [8]);
  });
}
