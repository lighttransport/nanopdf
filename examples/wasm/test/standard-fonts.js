import fs from 'node:fs';

import { createFontSupply } from '../src/fallback-fonts.js';

// Give `Module` the fonts that the site has for text whose font is not in the PDF.
export async function addStandardFonts(Module) {
  const read = async ([url]) => new Uint8Array(fs.readFileSync(new URL(url, import.meta.url)));
  const { failed } = await createFontSupply(Module, '../public/fonts', read).load(0x3fff);
  if (failed) throw new Error(`No fonts ${failed.toString(2)}`);
}
