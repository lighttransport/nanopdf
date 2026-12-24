// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Font files, for text whose font is not in the PDF.

export const CDN_JAPANESE_FONT =
  'https://cdn.jsdelivr.net/npm/@embedpdf/fonts-jp@latest/fonts/NotoSansJP-Regular.otf';

/** The first of `urls` that has a TrueType or OpenType font. */
export async function fetchFontFile(urls) {
  let error;
  for (const url of urls) {
    try {
      const res = await fetch(url, { signal: AbortSignal.timeout(60000) });
      if (!res.ok) throw new Error(`the server answered ${res.status}`);
      const data = new Uint8Array(await res.arrayBuffer());
      // Some servers answer with a web page when a file is missing.
      const magic = String.fromCharCode(...data.subarray(0, 4));
      if (!['OTTO', '\0\x01\0\0', 'true'].includes(magic)) throw new Error('not a font');
      return data;
    } catch (e) {
      error = e;
    }
  }
  throw error;
}

/** The Japanese font file, from the site's own fonts directory or else from the CDN. */
export function fetchJapaneseFont(basePath) {
  return fetchFontFile([`${basePath}/noto-sans-jp/NotoSansJP-Regular.otf`, CDN_JAPANESE_FONT]);
}
