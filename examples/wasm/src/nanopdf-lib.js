// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// nanopdf ready to use, with fonts for text whose font is not in the PDF.
//
//   import { createNanoPDF } from './nanopdf-lib.js';
//   const pdf = await createNanoPDF({ standardFontDataUrl: '/fonts' });
//
//   // pdf.module            the Emscripten module, for all nanopdf_* functions
//   // pdf.loadMissingFonts  call after drawing; draw again if it returns true

import createModule from 'nanopdf-wasm';
import wasmUrl from 'nanopdf-wasm-bin';
import { createFontSupply, takeMissingFonts } from './fallback-fonts.js';

/**
 * @param {Object} [options]
 * @param {string} [options.wasmUrl]             Override URL for nanopdf.wasm
 * @param {string} [options.standardFontDataUrl] Base URL of the font files (default: 'fonts')
 * @param {boolean} [options.cdn]                Whether the Japanese font may come from
 *                                               jsDelivr if it is not there (default: false)
 * @returns {Promise<{module: Object, loadMissingFonts: () => Promise<boolean>}>}
 */
export async function createNanoPDF({
  wasmUrl: customWasmUrl, standardFontDataUrl = 'fonts', cdn = false,
} = {}) {
  const module = await createModule({
    locateFile: (path) => (path.endsWith('.wasm') ? customWasmUrl || wasmUrl : path),
  });
  if (module._nanopdf_init() !== 1) throw new Error('Failed to initialize nanopdf');
  const supply = createFontSupply(module, standardFontDataUrl);
  return {
    module,
    async loadMissingFonts() {
      const missing = takeMissingFonts(module);
      return missing !== 0 && (await supply.load(missing, { cdn })).loaded !== 0;
    },
  };
}
