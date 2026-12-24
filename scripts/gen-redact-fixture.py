#!/usr/bin/env python3
"""PDF for tests of removing content (npdf-redact.c). What must go has SECRET in it.

usage: gen-redact-fixture.py OUTDIR
"""
import sys
import zlib


def build(path, objects):
    out, at = bytearray(b"%PDF-1.7\n"), {}
    for n in sorted(objects):
        at[n] = len(out)
        body = objects[n]
        if isinstance(body, tuple):
            d, data = body
            body = b"<<%s/Length %d>>\nstream\n%s\nendstream" % (d, len(data), data)
        out += b"%d 0 obj\n%s\nendobj\n" % (n, body)
    size, xref = max(objects) + 1, len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % size
    for n in range(1, size):
        out += b"%010d 00000 %c \n" % (at.get(n, 0), b"n"[0] if n in at else b"f"[0])
    out += b"trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)
    open(path, "wb").write(out)


# The place to clear is 100 100 200 200 on every page; 7.2 units are a character of 12.
text = (b"/F 12 Tf 12 TL BT 71.2 180 Td (one SECRET        two) Tj ET\n"
        b"BT 71.2 172 Td (one SECRET        two) ' ET\n"
        b"BT 71.2 154 Td 1 .5 (one SECRET        two) \" ET 0 Tw 0 Tc\n"
        b"BT 71.2 134 Td [(one )-10(SEC) -20(RET        two)] TJ ET\n"
        b"BT 3 Tr 110 120 Td (SECRET) Tj ET 0 Tr\n"
        b"/Span <</MCID 4/ActualText(SECRET)>> BDC BT 110 108 Td (SECRET) Tj ET EMC\n"
        b"/Span <</ActualText(kept)>> BDC BT 20 60 Td (abcd) Tj ET EMC\n"
        b"/P /Named BDC BT 110 145 Td (SECRET) Tj ET EMC\n"
        b"q 1 0 0 1 110 150 cm /Form Do Q q 1 0 0 1 20 20 cm /Form Do Q Q Q\n"
        b"BT 20 220 Td (after) Tj ET")

gray = bytes(200 if (x + y) % 2 else 40 for y in range(16) for x in range(16))
images = (b"q 100 0 0 100 150 50 cm /Gray Do Q\n"         # a quarter is in the area
          b"q 20 0 0 20 110 160 cm /Gray Do Q\n"          # all of it
          b"q 400 0 0 2 0 150 cm /Dot Do Q\n"             # a rule of one pixel
          b"q 1 0 0 rg 40 0 0 40 80 180 cm BI /W 8 /H 8 /IM true /BPC 1 ID "
          + bytes([0x55, 0xAA] * 4) + b" EI Q\n"
          b"q 30 0 0 30 20 20 cm /Gray Do Q")
paths = (b"4 w 50 150 m 250 150 l S\n"                    # through it
         b"0 0 1 RG 90 90 120 120 re S\n"                 # around it
         b"1 0 0 rg 60 60 80 80 re f\n"                   # a corner in it
         b"0 1 0 rg 150 190 m 150 260 220 260 220 190 c h f\n"
         b"0 0 0 RG 120 120 m 130 130 l S\n"              # inside of it
         b"q 160 20 100 100 re W n 0 1 1 rg 0 0 300 300 re f Q\n"
         b"10 10 20 20 re f")

objects = {
    1: b"<</Type/Catalog/Pages 2 0 R/AcroForm 30 0 R/StructTreeRoot 40 0 R>>",
    2: b"<</Type/Pages/Kids[3 0 R 4 0 R 5 0 R 6 0 R 7 0 R]/Count 5/MediaBox[0 0 300 300]"
       b"/Resources 8 0 R>>",
    3: b"<</Type/Page/Parent 2 0 R/Contents 10 0 R/Thumb 21 0 R/PieceInfo<</X(SECRET)>>"
       b"/Annots[31 0 R 33 0 R 34 0 R 35 0 R 36 0 R 37 0 R 38 0 R]>>",
    4: b"<</Type/Page/Parent 2 0 R/Contents 11 0 R>>",
    5: b"<</Type/Page/Parent 2 0 R/Contents 12 0 R>>",
    6: b"<</Type/Page/Parent 2 0 R/Contents 13 0 R>>",
    7: b"<</Type/Page/Parent 2 0 R/Contents 14 0 R>>",
    8: b"<</Font<</F 9 0 R>>/XObject<</Form 15 0 R/Gray 16 0 R/Dot 18 0 R>>"
       b"/Pattern<</Text 19 0 R>>/Properties<</Named 20 0 R>>>>",
    9: b"<</Type/Font/Subtype/Type1/BaseFont/Courier/Encoding/WinAnsiEncoding>>",
    10: (b"", text),
    11: (b"", images),
    12: (b"", paths),
    13: (b"", b"/Pattern cs /Text scn 0 0 300 300 re f"),
    14: (b"", b"BT /Lost 12 Tf 110 120 Td (SECRET) Tj ET"),
    15: (b"/Type/XObject/Subtype/Form/BBox[0 0 80 20]/PieceInfo<</X(SECRET)>>",
         b"BT /F 12 Tf 2 4 Td (FORM) Tj ET"),
    16: (b"/Type/XObject/Subtype/Image/Width 16/Height 16/ColorSpace/DeviceGray"
         b"/BitsPerComponent 8/SMask 17 0 R/Filter/FlateDecode", zlib.compress(gray)),
    17: (b"/Type/XObject/Subtype/Image/Width 4/Height 4/ColorSpace/DeviceGray"
         b"/BitsPerComponent 8", bytes([255] * 16)),
    18: (b"/Type/XObject/Subtype/Image/Width 1/Height 1/ColorSpace/DeviceGray"
         b"/BitsPerComponent 8", b"\x20"),
    19: (b"/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 60 20]/XStep 60/YStep 20"
         b"/Resources<</Font<</F 9 0 R>>>>", b"BT /F 12 Tf (SECRET) Tj ET"),
    20: b"<</MCID 5/Alt(SECRET)>>",
    21: (b"/Width 1/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8/X(SECRET)", b"\x00"),
    22: b"(SECRET of an earlier revision)",
    30: b"<</Fields[31 0 R 32 0 R 36 0 R]/DA(/F 12 Tf 0 g)/DR<</Font<</F 9 0 R>>>>"
        b"/XFA(<a>SECRET</a>)>>",
    # a field in the area, one with a widget in it and one outside, and one far away
    31: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(gone)/V(SECRET)/DV(SECRET)/Rect[190 110 290 130]>>",
    32: b"<</FT/Tx/T(twice)/V(both)/Kids[33 0 R 34 0 R]>>",
    33: b"<</Type/Annot/Subtype/Widget/Parent 32 0 R/Rect[110 110 150 130]>>",
    34: b"<</Type/Annot/Subtype/Widget/Parent 32 0 R/Rect[210 10 250 30]>>",
    35: b"<</Type/Annot/Subtype/Text/Contents(SECRET)/Rect[120 120 140 140]/Popup 37 0 R>>",
    36: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(kept)/V(value)/Rect[210 40 250 60]>>",
    37: b"<</Type/Annot/Subtype/Popup/Parent 35 0 R/Contents(SECRET)/Rect[210 210 290 290]>>",
    38: b"<</Type/Annot/Subtype/Text/IRT 35 0 R/Contents(SECRET, I agree)/Rect[5 5 15 15]>>",
    40: b"<</Type/StructTreeRoot/K 41 0 R>>",
    41: b"<</Type/StructElem/S/Document/P 40 0 R/K[42 0 R 43 0 R]>>",
    42: b"<</Type/StructElem/S/P/P 41 0 R/Pg 3 0 R/ActualText(SECRET)/K 4>>",
    43: b"<</Type/StructElem/S/P/P 41 0 R/Pg 4 0 R/Alt(checks)/K 1>>",
}
build(sys.argv[1] + "/redact.pdf", objects)
