# Fonts in the web module

A PDF should contain its fonts, but the 14 standard ones are often left out, and sometimes others
too. nanopdf then draws the text with a similar font. The web module does not contain fonts: the
page asks which ones the last drawing lacked, fetches only those, and draws again.

```javascript
import { createFontSupply, takeMissingFonts } from './src/fallback-fonts.js';

const supply = createFontSupply(Module, '/fonts');
const missing = takeMissingFonts(Module);     // after drawing or taking a page's text
if (missing && (await supply.load(missing)).loaded) {
  // draw again
}
```

| Function | Purpose |
| --- | --- |
| `nanopdf_take_missing_fonts()` | One bit for each `npdf_fallback_face` that was needed since the last call |
| `nanopdf_set_fallback_font(face, data, size)` | Use this TrueType or OpenType font, also for documents opened later |

The site serves the files from `public/fonts` (Arimo, Tinos, Cousine and STIX Two Math). The
Japanese font is 4 MB and not in the repository; without it, the viewer offers to fetch one from
jsDelivr. A module built with `-DNANOPDF_EMBED_FONTS=ON` contains the fonts except for the
Japanese one, and is about 3 MB larger.
