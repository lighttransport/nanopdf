#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_fallback_fonts.pdf.

Every page uses fonts that are not embedded, one feature per page; see
tests/c/test_nanopdf_fallback_font.c for what each page must look like.
"""
import sys

out = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_fallback_fonts.pdf"
objs = []


def add(body):
    objs.append(body)
    return len(objs)


def simple(base, extra=b""):
    return add(b"<</Type/Font/Subtype/Type1/BaseFont/" + base + extra + b">>")


catalog = add(b"")
pages = add(b"")
kids = []


def page(content, fonts):
    s = add(b"<</Length %d>>stream\n%s\nendstream" % (len(content), content))
    res = b"".join(b"/F%d %d 0 R" % (i, f) for i, f in enumerate(fonts))
    kids.append(add(b"<</Type/Page/Parent %d 0 R/MediaBox[0 0 300 100]/Contents %d 0 R"
                    b"/Resources<</Font<<%s>>>>>>" % (pages, s, res)))


W = b"/Encoding/WinAnsiEncoding"
# 1: the twelve text faces of the standard 14 fonts
faces = [simple(f, W) for f in (
    b"Helvetica", b"Helvetica-Bold", b"Helvetica-Oblique", b"Helvetica-BoldOblique",
    b"Times-Roman", b"Times-Bold", b"Times-Italic", b"Times-BoldItalic",
    b"Courier", b"Courier-Bold", b"Courier-Oblique", b"Courier-BoldOblique")]
page(b"BT " + b" ".join(
    b"/F%d 14 Tf 1 0 0 1 %d %d Tm (Hamburg %d) Tj" % (i, 5 + 98 * (i // 4), 80 - 22 * (i % 4), i)
    for i in range(12)) + b" ET", faces)
# 2: invisible text (an OCR layer), then the mode restored by Q
page(b"q BT /F0 40 Tf 3 Tr 10 50 Td (Hidden) Tj ET Q", faces[:1])
page(b"q BT /F0 40 Tf 3 Tr 10 50 Td (Hidden) Tj ET Q BT /F0 40 Tf 10 10 Td (Seen) Tj ET", faces[:1])
# 4: Symbol and ZapfDingbats use their built-in encodings
page(b"BT /F0 30 Tf 10 60 Td (abW\\345\\362) Tj /F1 30 Tf 0 -40 Td (4Hn) Tj ET",
     [simple(b"Symbol"), simple(b"ZapfDingbats")])
# 5 and 6: the same text (e acute, quotes) through MacRoman and WinAnsi
page(b"BT /F0 40 Tf 10 40 Td (\\216\\322x\\323) Tj ET", [simple(b"Helvetica", b"/Encoding/MacRomanEncoding")])
page(b"BT /F0 40 Tf 10 40 Td (\\351\\223x\\224) Tj ET", faces[:1])
# 7: declared widths are half of the substitute's
page(b"BT /F0 40 Tf 10 40 Td (MMMM) Tj ET", [add(
    b"<</Type/Font/Subtype/TrueType/BaseFont/NarrowSans" + W +
    b"/FirstChar 77/LastChar 77/Widths[420]/FontDescriptor<</Type/FontDescriptor"
    b"/FontName/NarrowSans/Flags 32/ItalicAngle 0/Ascent 900/Descent -200/CapHeight 700"
    b"/StemV 80/FontBBox[0 -200 420 900]>>>>")])
# 8: CJK composite font with a Unicode CMap
page(b"BT /F0 40 Tf 10 40 Td <65E5672C8A9E> Tj ET", [add(
    b"<</Type/Font/Subtype/Type0/BaseFont/HeiseiKakuGo-W5/Encoding/UniJIS-UCS2-H"
    b"/DescendantFonts[<</Type/Font/Subtype/CIDFontType0/BaseFont/HeiseiKakuGo-W5"
    b"/CIDSystemInfo<</Registry(Adobe)/Ordering(Japan1)/Supplement 2>>/DW 1000"
    b"/FontDescriptor<</Type/FontDescriptor/FontName/HeiseiKakuGo-W5/Flags 4/ItalicAngle 0"
    b"/Ascent 752/Descent -221/CapHeight 737/StemV 114/FontBBox[-92 -250 1010 922]>>>>]>>")])

objs[catalog - 1] = b"<</Type/Catalog/Pages %d 0 R>>" % pages
objs[pages - 1] = b"<</Type/Pages/Kids[%s]/Count %d>>" % (
    b" ".join(b"%d 0 R" % k for k in kids), len(kids))
pdf = b"%PDF-1.7\n"
offsets = []
for i, body in enumerate(objs, 1):
    offsets.append(len(pdf))
    pdf += b"%d 0 obj\n%s\nendobj\n" % (i, body)
xref = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
pdf += b"".join(b"%010d 00000 n \n" % o for o in offsets)
pdf += b"trailer\n<</Size %d/Root %d 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, catalog, xref)
open(out, "wb").write(pdf)
