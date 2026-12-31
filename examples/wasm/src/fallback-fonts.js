// SPDX-License-Identifier: Apache 2.0
// Copyright 2026 - Present, Light Transport Entertainment Inc.
//
// Fonts for text whose font is not in the PDF, for the nanopdf-c renderer. It says which
// faces a page lacked; only those are fetched.

import { CDN_JAPANESE_FONT, fetchFontFile } from './font-loader.js';
import { withWasmBytes } from './viewer-utils.js';

// By npdf_fallback_face, relative to the fonts directory.
const FACE_FILES = [
  ...['arimo/Arimo', 'tinos/Tinos', 'cousine/Cousine'].flatMap((name) =>
    ['Regular', 'Bold', 'Italic', 'BoldItalic'].map((style) => `${name}-${style}.ttf`)),
  'stix/STIXTwoMath-Regular.otf',
  'noto-symbols/NotoDingbats-Regular.ttf',
  'noto-sans-jp/NotoSansJP-Regular.otf',
  'noto-serif-jp/NotoSerifJP-Regular.otf',
];
const JAPANESE_FACES = 1 << 14 | 1 << 15;

const bits = (faces) => FACE_FILES.map((_, face) => face).filter((face) => faces >>> face & 1);

/** The faces that the last rendered page lacked for text that it should show, as bits. */
export function takeMissingFonts(Module) {
  return Module._nanopdf_take_missing_fonts?.() ?? 0;
}

/**
 * Fetches faces for `Module` from the site's fonts directory, and from the CDN only in
 * load(faces, { cdn: true }), which is for when the user asked for it. `onFont` gets (face, file)
 * for each that is used.
 */
export function createFontSupply(Module, basePath, fetchFile = fetchFontFile, onFont = null) {
  const faces = new Map(); // face -> promise of whether it was set

  async function fetchFace(face, cdn) {
    const urls = [`${basePath}/${FACE_FILES[face]}`];
    if (cdn && JAPANESE_FACES >>> face & 1) urls.push(CDN_JAPANESE_FONT);
    try {
      const data = await fetchFile(urls);
      const used = withWasmBytes(Module, data,
        (ptr, size) => Module._nanopdf_set_fallback_font(face, ptr, size) === 1,
        { label: 'font data' });
      if (used) onFont?.(face, data);
      return used;
    } catch (e) {
      console.warn(`No font ${FACE_FILES[face]}:`, e);
      return false;
    }
  }

  return {
    /**
     * Get the faces that a page lacked. Resolves to { loaded, failed }, as bits: draw
     * again if any was loaded. A face is only tried again with `retry` or `cdn`.
     */
    async load(wanted, { cdn = false, retry = cdn } = {}) {
      const known = await Promise.all(bits(wanted).map(async (face) => {
        // Still lacking after it was set: the font is of no use.
        const settled = faces.get(face)?.settled;
        if (!faces.has(face) || (retry && settled)) {
          const entry = { settled: false, promise: null };
          entry.promise = fetchFace(face, cdn).finally(() => { entry.settled = true; });
          faces.set(face, entry);
        } else if (settled) {
          return [face, false];
        }
        return [face, await faces.get(face).promise];
      }));
      const pick = (ok) => known.reduce((all, [face, got]) => got === ok ? all | 1 << face : all, 0);
      return { loaded: pick(true), failed: pick(false) };
    },
  };
}

/** What to tell the user about faces that could not be loaded. */
export function describeMissingFonts(faces) {
  return faces & JAPANESE_FACES
    ? {
        text: 'Some Japanese, Chinese or Korean text is missing on the page: its font is not in the PDF.',
        action: 'Download a font (about 5 MB)',
        cdn: true,
      }
    : {
        text: 'Some text is missing on the page: its font is not in the PDF and no substitute could be loaded.',
        action: 'Try again',
        cdn: false,
      };
}
