#!/usr/bin/env python3
"""Write npdf/internal/npdf-std-widths.h: the glyph widths of Helvetica and Times, for fonts
that a PDF neither embeds nor gives widths for. Taken from the metric-compatible fonts in
fonts/, and those of Symbol and ZapfDingbats from the URW fonts that replace them.
Usage: gen-std-font-widths.py [dir of the .afm files] > npdf/internal/npdf-std-widths.h"""
import os
import re
import sys
from fontTools.ttLib import TTFont

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts")
FACES = [("arimo/Arimo-Regular", "Helvetica"), ("arimo/Arimo-Bold", "Helvetica-Bold"),
         ("tinos/Tinos-Regular", "Times-Roman"), ("tinos/Tinos-Bold", "Times-Bold"),
         ("tinos/Tinos-Italic", "Times-Italic"), ("tinos/Tinos-BoldItalic", "Times-BoldItalic")]
chars = set(range(0x20, 0x7F)) | set(range(0xA0, 0x100))
for enc in ("cp1252", "mac_roman"):
    chars |= {ord(bytes([b]).decode(enc, "ignore") or " ") for b in range(0x80, 0x100)}
chars |= {0x131, 0x141, 0x142, 0x2044, 0x2212, 0xFB01, 0xFB02, 0x2C6, 0x2C7, 0x2D8, 0x2D9, 0x2DA,
          0x2DB, 0x2DC, 0x2DD, 0x2C9}
fonts = [TTFont(os.path.join(ROOT, path + ".ttf")) for path, _ in FACES]
maps = [f.getBestCmap() for f in fonts]
chars = sorted(c for c in chars if all(c in m for m in maps))
print("/* SPDX-License-Identifier: Apache-2.0\n * Written by scripts/gen-std-font-widths.py: do not edit. */")
print("#ifndef NPDF_STD_WIDTHS_H_\n#define NPDF_STD_WIDTHS_H_\n#include <stdint.h>\n")
print("/* A character and its width, in thousandths, in " + ", ".join(n for _, n in FACES[:3]) + ",\n * "
      + ", ".join(n for _, n in FACES[3:]) + ". Sorted. */")
print(f"static const uint16_t kStdWidths[{len(chars)}][{len(FACES) + 1}] = {{")
for c in chars:
    w = [round(f["hmtx"][m[c]][0] * 1000 / f["head"].unitsPerEm) for f, m in zip(fonts, maps)]
    print("    {0x%04x, %s}," % (c, ", ".join(map(str, w))))
print("};\n")
AFM = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/type1/urw-base35"
print("/* The widths in Symbol and in ZapfDingbats by character code; 0 where these have none. */")
print("static const uint16_t kSymbolWidths[2][256] = {")
for name in ("StandardSymbolsPS", "D050000L"):
    widths = [0] * 256
    with open(os.path.join(AFM, name + ".afm")) as f:
        for code, width in re.findall(r"^C (\d+) ; WX (\d+) ;", f.read(), re.M):
            widths[int(code)] = int(width)
    rows = [", ".join(map(str, widths[i:i + 16])) for i in range(0, 256, 16)]
    print("    {" + ",\n     ".join(rows) + "},")
print("};\n\n#endif")
