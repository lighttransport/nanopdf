// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Draws pages in a module of its own: the part of page-worker.js that does not need a worker.

import { takeMissingFonts } from './fallback-fonts.js';
import { readWasmString, renderPageIntoImageData, withWasmBytes } from './viewer-utils.js';

// Returns a function that takes the messages of page-drawer.js one after another, and
// resolves to the answer for it, or to undefined.
export function createPageServer(createModule) {
  let module = null;
  let trouble = '';
  const ready = createModule().then((m) => {
    if (m._nanopdf_init() !== 1) throw new Error('Failed to initialize nanopdf');
    module = m;
  });

  // Showing a layer can hide others, so those to show come last.
  function setLayers(layers) {
    for (const visible of [0, 1]) {
      for (const layer of layers) {
        if (layer.visible === visible) module._nanopdf_set_layer_visible(layer.index, visible);
      }
    }
  }

  const handlers = {
    open({ bytes, layers }) {
      trouble = '';
      const pages = withWasmBytes(module, bytes,
        (ptr, size) => module._nanopdf_load_pdf_owned(ptr, size),
        { malloc: module._nanopdf_malloc, free: module._nanopdf_free, transferOwnership: true });
      if (pages <= 0) trouble = readWasmString(module, module._nanopdf_get_last_error());
      else setLayers(layers);
    },
    close() { module._nanopdf_close_pdf(); },
    font({ face, bytes }) {
      withWasmBytes(module, bytes, (ptr, size) => module._nanopdf_set_fallback_font(face, ptr, size));
    },
    layers({ layers }) { setLayers(layers); },
    draw({ id, page, width, height, dpi }) {
      if (trouble) return { id, ok: false, error: trouble };
      const { imageData, ...result } = renderPageIntoImageData(module, page, width, height, dpi);
      return { id, ...result, missing: takeMissingFonts(module), pixels: imageData?.data.buffer };
    },
  };

  return async (message) => {
    try {
      await ready;
      return handlers[message.type](message);
    } catch (e) {
      // After an error in the module, nothing it says can be trusted.
      const error = e?.message || String(e);
      if (message.type !== 'draw') trouble = error;
      return message.type === 'draw'
        ? { id: message.id, ok: false, error, crashed: true, started: module !== null }
        : undefined;
    }
  };
}
