#!/usr/bin/env python3
"""Write tests/fixtures/visual/test_text_page.pdf: text that is hard to search and select.
Fonts are neither embedded nor, for Helvetica, given widths. See test_nanopdf_text_page.c."""
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures",
                   "visual", "test_text_page.pdf")
HORIZONTAL = b"""BT /F1 12 Tf 20 270 Td [(He) 20 (llo) -300 (wor) -10 (ld)] TJ ET
q 2 0 0 2 100 200 cm BT /F1 10 Tf 10 20 Td (Scaled) Tj ET Q
BT /F1 12 Tf 20 220 Td (An exam-) Tj 0 -14 Td (ple of a) Tj 0 -14 Td (line end.) Tj ET
BT /F1 12 Tf 20 170 Td (O\\001ce) Tj ET
BT /F1 12 Tf 20 150 Td (Heavy) Tj ET BT /F1 12 Tf 20.3 150 Td (Heavy) Tj ET
BT /F1 12 Tf 3 Tc 20 130 Td (Apart) Tj 0 Tc ET
BT /F1 12 Tf 20 110 Td (E = mc) Tj 5 Ts /F1 8 Tf (2) Tj ET
BT /F1 12 Tf 20 90 Td (Left one) Tj 0 -14 Td (left two) Tj 100 14 Td (Right one) Tj 0 -14 Td (right two) Tj ET
BT /F1 12 Tf 0 1 -1 0 280 100 Tm (Upwards) Tj ET
BT /F1 12 Tf 20 -40 Td (Outside) Tj ET
BT /F1 12 Tf 20 50 Td /Span << /ActualText (Replaced) >> BDC (R3p1) Tj EMC ( text) Tj ET
"""
# Codes are characters: UniJIS-UCS2-H and -V.
def u(s):
    return b"<" + s.encode("utf-16-be").hex().encode() + b">"
CJK = (b"BT /F2 20 Tf 20 250 Td " + u("東京") + b" Tj 0 -26 Td " + u("都庁") + b" Tj ET\n"
       b"BT /F3 20 Tf 200 280 Td " + u("縦書き") + b" Tj ET\n"
       b"BT /F3 20 Tf 160 280 Td -5 Tc [" + u("上") + b" 500 " + u("下") + b"] TJ ET\n"
       b"BT /F4 20 Tf 120 280 Td " + u("左右") + b" Tj ET\n")
# Nothing says which characters these are.
UNKNOWN = b"BT /F5 20 Tf 20 250 Td <0C100C110C120C130C140C15> Tj ET\n"
# The numbers of the glyphs in Adobe-Japan1 do: \u3042\u4e00, half-width "A B", and one glyph
# for \u6709\u9650\u4f1a\u793e. The other line has some characters in a map, which come first.
JAPAN1 = (b"BT /F6 20 Tf 20 250 Td <034B04B000010108 00E70109 2081> Tj ET\n"
          b"BT /F7 20 Tf 20 200 Td <034B04B0> Tj ET\n")
MAP = (b"/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapType 2 def\n"
       b"1 begincodespacerange <0000> <FFFF> endcodespacerange\n"
       b"1 beginbfchar <034B> <0058> endbfchar\nendcmap end end\n")


def cid(encoding, extra=b"", ordering=b"Japan1", more=b""):
    return (b"<< /Type /Font /Subtype /Type0 /BaseFont /MS-Gothic /Encoding /" + encoding +
            b" /DescendantFonts [<< /Type /Font /Subtype /CIDFontType2 /BaseFont /MS-Gothic"
            b" /CIDSystemInfo << /Registry (Adobe) /Ordering (" + ordering + b") /Supplement 2 >>"
            b" /DW 1000" + extra + b" >>]" + more + b" >>")


fonts = (b"<< /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding << /Type /Encoding"
         b" /BaseEncoding /WinAnsiEncoding /Differences [1 /ffi] >> >> /F2 " + cid(b"UniJIS-UCS2-H") +
         b" /F3 " + cid(b"UniJIS-UCS2-V") +
         b" /F4 " + cid(b"UniJIS-UCS2-V", b" /DW2 [880 -1500]") + b" /F5 " +
         cid(b"Identity-H", ordering=b"Own") + b" /F6 " + cid(b"Identity-H") + b" /F7 " +
         cid(b"Identity-H", more=b" /ToUnicode 11 0 R") + b" >>")
objs = [b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R 5 0 R 7 0 R 9 0 R] /Count 4 /MediaBox [0 0 300 300] /Resources << /Font "
        + fonts + b" >> >>"]
for i, content in enumerate((HORIZONTAL, CJK, UNKNOWN, JAPAN1)):
    objs.append(b"<< /Type /Page /Parent 2 0 R /Contents %d 0 R >>" % (4 + 2 * i))
    objs.append(b"<< /Length %d >>\nstream\n" % len(content) + content + b"endstream")
objs.append(b"<< /Length %d >>\nstream\n" % len(MAP) + MAP + b"endstream")
data, offsets = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n", []
for i, o in enumerate(objs, 1):
    offsets.append(len(data))
    data += b"%d 0 obj\n" % i + o + b"\nendobj\n"
start = len(data)
data += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
data += b"".join(b"%010d 00000 n \n" % o for o in offsets)
data += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, start)
open(OUT, "wb").write(data)
