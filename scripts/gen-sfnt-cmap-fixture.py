#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_sfnt_cmap.pdf (needs fontTools).

Each page shows the same text with the same embedded glyphs; only the font's
cmap differs, so all pages must render alike."""
import io
import sys

from fontTools.subset import Options, Subsetter
from fontTools.ttLib import TTFont, newTable
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable

out = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_sfnt_cmap.pdf"
TEXT = "Ag\u00e9\u00df"


def font(kind):
    f = TTFont("fonts/tinos/Tinos-Regular.ttf", recalcTimestamp=False)
    o = Options()
    o.hinting = False
    o.notdef_outline = True
    s = Subsetter(o)
    s.populate(text=TEXT)
    s.subset(f)
    best = f.getBestCmap()
    if kind != "unicode":
        del f["cmap"]
    if kind in ("mac", "symbol"):
        t = f["cmap"] = newTable("cmap")
        t.tableVersion = 0
        sub = CmapSubtable.newSubtable(0 if kind == "mac" else 4)
        sub.platformID, sub.platEncID, sub.language = (1, 0, 0) if kind == "mac" else (3, 0, 0)
        if kind == "mac":
            sub.cmap = {ord(c.encode("mac_roman")): best[ord(c)] for c in TEXT}
        else:
            sub.cmap = {0xF000 + i: best[ord(c)] for i, c in enumerate(TEXT, 0x21)}
        t.tables = [sub]
    b = io.BytesIO()
    f.save(b)
    upem = f["head"].unitsPerEm
    glyphs = [best[ord(c)] for c in TEXT]
    return (b.getvalue(), [f["hmtx"][g][0] * 1000 // upem for g in glyphs],
            [f.getGlyphID(g) for g in glyphs])


objs = [b"", b""]
kids = []


def add(body):
    objs.append(body)
    return len(objs)


def stream(data, extra=b""):
    return add(b"<<%s/Length %d>>stream\n%s\nendstream" % (extra, len(data), data))


def page(kind, codes, flags, encoding=b"", cid=False):
    data, widths, gids = font(kind)
    if cid:
        codes = b"".join(g.to_bytes(2, "big") for g in gids)
    d = add(b"<</Type/FontDescriptor/FontName/T/Flags %d/ItalicAngle 0/Ascent 891/Descent -216"
            b"/CapHeight 660/StemV 80/FontBBox[-200 -300 1200 1000]/FontFile2 %d 0 R>>"
            % (flags, stream(data, b"/Length1 %d" % len(data))))
    if cid:
        w = b" ".join(b"%d[%d]" % x for x in zip(gids, widths))
        fnt = add(b"<</Type/Font/Subtype/Type0/BaseFont/T/Encoding/Identity-H/DescendantFonts[<<"
                  b"/Type/Font/Subtype/CIDFontType2/BaseFont/T/CIDSystemInfo<</Registry(Adobe)"
                  b"/Ordering(Identity)/Supplement 0>>/W[%s]/FontDescriptor %d 0 R>>]>>" % (w, d))
    else:
        table = dict(zip(codes, widths))
        w = b" ".join(b"%d" % table.get(c, 0) for c in range(256))
        fnt = add(b"<</Type/Font/Subtype/TrueType/BaseFont/T%s/FirstChar 0/LastChar 255"
                  b"/Widths[%s]/FontDescriptor %d 0 R>>" % (encoding, w, d))
    c = stream(b"BT /F 60 Tf 10 30 Td <%s> Tj ET" % codes.hex().encode())
    kids.append(add(b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 180 100]/Contents %d 0 R"
                    b"/Resources<</Font<</F %d 0 R>>>>>>" % (c, fnt)))


win = b"/Encoding/WinAnsiEncoding"
page("unicode", TEXT.encode("cp1252"), 32, win)
page("none", b"", 4, cid=True)
page("mac", TEXT.encode("cp1252"), 32, win)
page("mac", TEXT.encode("mac_roman"), 4)
page("symbol", bytes(range(0x21, 0x21 + len(TEXT))), 4)

objs[0] = b"<</Type/Catalog/Pages 2 0 R>>"
objs[1] = b"<</Type/Pages/Kids[%s]/Count %d>>" % (b" ".join(b"%d 0 R" % k for k in kids), len(kids))
pdf = b"%PDF-1.7\n"
offsets = []
for i, body in enumerate(objs, 1):
    offsets.append(len(pdf))
    pdf += b"%d 0 obj\n%s\nendobj\n" % (i, body)
xref = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
pdf += b"".join(b"%010d 00000 n \n" % o for o in offsets)
pdf += b"trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
open(out, "wb").write(pdf)
