import assert from 'node:assert/strict';
import test from 'node:test';

import { registerFont, registerFontEx } from '../src/font-loader.js';

function fontModule({ malloc = () => 8, register = () => 1 } = {}) {
  const heap = new Uint8Array(64);
  const freed = [];
  return {
    HEAPU8: heap,
    freed,
    _malloc: malloc,
    _free: (ptr) => freed.push(ptr),
    _nanopdf_register_font: register,
    _nanopdf_register_font_ex: register,
  };
}

test('font uploads are checked, registered, and freed once', () => {
  const Module = fontModule({
    register: (ptr, size, category) => {
      assert.equal(ptr, 8);
      assert.equal(size, 3);
      assert.equal(category, 4);
      return 1;
    },
  });
  assert.equal(registerFont(Module, new Uint8Array([1, 2, 3]), 4), true);
  assert.deepEqual([...Module.HEAPU8.slice(8, 11)], [1, 2, 3]);
  assert.deepEqual(Module.freed, [8]);
});

test('font uploads report native rejection and still free staging memory', () => {
  const Module = fontModule({ register: () => 0 });
  assert.equal(registerFontEx(Module, new Uint8Array([1]), 4, 700, false), false);
  assert.deepEqual(Module.freed, [8]);
});

test('font uploads never write through a null allocation', () => {
  const Module = fontModule({ malloc: () => 0 });
  Module.HEAPU8[0] = 0x5a;
  assert.throws(() => registerFontEx(Module, new Uint8Array([1, 2]), 4),
    /Out of WASM memory/);
  assert.equal(Module.HEAPU8[0], 0x5a);
  assert.deepEqual(Module.freed, []);
});
