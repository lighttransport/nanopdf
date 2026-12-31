#!/usr/bin/env python3
"""Make the substitute for ZapfDingbats, fonts/noto-symbols/NotoDingbats-Regular.ttf.

Neither Noto Sans Symbols nor Noto Sans Symbols 2 has all of its characters;
this takes them from both. Both are under the SIL Open Font License, without a
reserved name. The glyphs are made as large as in ZapfDingbats, which the
metrics of its clone D050000L tell. Needs fonttools.

usage: make-dingbats-font.py <NotoSansSymbols2-Regular.ttf> <NotoSansSymbols-Regular.ttf> <D050000L.afm> <out.ttf>
"""
import os
import re
import sys
import tempfile

from fontTools import merge, subset
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def dingbats():
    """The characters of the ZapfDingbats encoding in font-unicode-map.hh."""
    with open(os.path.join(ROOT, "src", "font-unicode-map.hh")) as f:
        table = re.search(r"lookup_zapf_dingbats_encoding.*?\};", f.read(), re.S).group(0)
    table = re.sub(r"/\*.*?\*/", "", table[table.index("{", table.index("t[256]")):])
    codes = [int(x, 0) for x in re.findall(r"0x[0-9A-F]+|\d+", table)]
    assert len(codes) == 256
    return codes


def fit(font, codes, afm):
    """Put every glyph into the box that the metrics have for its character."""
    glyphs, cmap, old = font.getGlyphSet(), font.getBestCmap(), {}
    with open(afm) as f:
        lines = re.findall(r"^C (\d+) ; WX (\d+) ; N \S+ ; B (.*?) ;", f.read(), re.M)
    for code, width, box in lines:
        name = cmap.get(codes[int(code)])
        if not name or name in old:
            continue
        x1, y1, x2, y2 = map(int, box.split())
        bounds = BoundsPen(glyphs)
        glyphs[name].draw(bounds)
        pen = TTGlyphPen(None)
        if bounds.bounds:
            gx1, gy1, gx2, gy2 = bounds.bounds
            scale = min((x2 - x1) / (gx2 - gx1), (y2 - y1) / (gy2 - gy1))
            move = ((x1 + x2 - scale * (gx1 + gx2)) / 2, (y1 + y2 - scale * (gy1 + gy2)) / 2)
            glyphs[name].draw(TransformPen(pen, (scale, 0, 0, scale) + move))
        old[name] = pen.glyph(), int(width)
    for name, (glyph, width) in old.items():
        font["glyf"][name] = glyph
        glyph.recalcBounds(font["glyf"])
        font["hmtx"][name] = width, getattr(glyph, "xMin", 0)


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    codes = dingbats()
    wanted = {c for c in codes if 0x20 <= c < 0xE000}
    options = subset.Options(hinting=False, layout_features=[], notdef_outline=True,
                             drop_tables=["DSIG", "GDEF", "GPOS", "GSUB"])
    with tempfile.TemporaryDirectory() as tmp:
        parts = []
        for i, path in enumerate(sys.argv[1:3]):
            font = TTFont(path)
            take = wanted & set(font.getBestCmap())
            wanted -= take
            subsetter = subset.Subsetter(options)
            subsetter.populate(unicodes=take)
            subsetter.subset(font)
            parts.append(os.path.join(tmp, "%d.ttf" % i))
            font.save(parts[-1])
        if wanted:
            sys.exit("in neither font: " + " ".join("U+%04X" % c for c in sorted(wanted)))
        font = merge.Merger().merge(parts)
    fit(font, codes, sys.argv[3])
    for record in font["name"].names:
        text = {1: "Noto Dingbats", 3: "NotoDingbats-Regular;nanopdf", 4: "Noto Dingbats Regular",
                6: "NotoDingbats-Regular"}.get(record.nameID)
        if text:
            record.string = text
    font.save(sys.argv[4])


if __name__ == "__main__":
    main()
