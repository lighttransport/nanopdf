#!/usr/bin/env python3
"""Write tests/fixtures/visual/test_cjk_encodings.pdf: a line of text for each predefined
encoding of composite fonts, with codes as Python's codecs make them, one page for each
collection; and a page with encodings that are embedded in the file. The fonts are not
embedded. test_nanopdf_cmap.c has the same list."""
import os

LINES = [
    [("Japan1", "H", "日本語かな", "iso2022_jp"), ("Japan1", "V", "日本語かな", "iso2022_jp"),
     ("Japan1", "EUC-H", "日本語かなA", "euc_jp"), ("Japan1", "EUC-V", "日本語かな", "euc_jp"),
     ("Japan1", "90ms-RKSJ-H", "日本語かなｱA①", "cp932"),
     ("Japan1", "90ms-RKSJ-V", "日本語かな", "cp932"),
     ("Japan1", "90msp-RKSJ-H", "日本語かなA①", "cp932"),
     ("Japan1", "90pv-RKSJ-H", "日本語かなA", "shift_jis"),
     ("Japan1", "83pv-RKSJ-H", "日本語かなA", "shift_jis"),
     ("Japan1", "Add-RKSJ-H", "日本語かなA", "shift_jis"),
     ("Japan1", "Ext-RKSJ-H", "日本語かなA", "shift_jis"),
     ("Japan1", "UniJIS-UCS2-H", "日本語かなA", "utf-16-be"),
     ("Japan1", "UniJIS-UCS2-HW-H", "日本語かなA", "utf-16-be"),
     ("Japan1", "UniJIS-UTF16-H", "日本語𠮷A", "utf-16-be"),
     ("Japan1", "UniJIS2004-UTF16-H", "日本語𠮷A", "utf-16-be")],
    [("GB1", "GB-EUC-H", "简体中文A", "gb2312"), ("GB1", "GB-EUC-V", "简体中文", "gb2312"),
     ("GB1", "GBpc-EUC-H", "简体中文A", "gb2312"), ("GB1", "GBK-EUC-H", "简体中文龍A", "gbk"),
     ("GB1", "GBKp-EUC-H", "简体中文龍A", "gbk"), ("GB1", "GBK2K-H", "简体中文龍㐀A", "gb18030"),
     ("GB1", "UniGB-UCS2-H", "简体中文A", "utf-16-be"),
     ("GB1", "UniGB-UTF16-H", "简体中文A", "utf-16-be")],
    [("CNS1", "B5pc-H", "繁體中文A", "big5"), ("CNS1", "ETen-B5-H", "繁體中文A", "big5"),
     ("CNS1", "ETen-B5-V", "繁體中文", "big5"), ("CNS1", "ETenms-B5-H", "繁體中文A", "big5"),
     ("CNS1", "HKscs-B5-H", "繁體中文A", "big5hkscs"),
     ("CNS1", "CNS-EUC-H", "\u4e00", b"\xc4\xa1"),
     ("CNS1", "UniCNS-UCS2-H", "繁體中文A", "utf-16-be"),
     ("CNS1", "UniCNS-UTF16-H", "繁體中文A", "utf-16-be")],
    [("Korea1", "KSC-EUC-H", "한국어A", "euc_kr"), ("Korea1", "KSC-EUC-V", "한국어", "euc_kr"),
     ("Korea1", "KSCpc-EUC-H", "한국어A", "euc_kr"), ("Korea1", "KSCms-UHC-H", "한국어똠A", "cp949"),
     ("Korea1", "KSCms-UHC-HW-H", "한국어똠A", "cp949"),
     ("Korea1", "UniKS-UCS2-H", "한국어A", "utf-16-be"),
     ("Korea1", "UniKS-UTF16-H", "한국어A", "utf-16-be")],
]
# Embedded: 41-43 are the first glyphs of kanji, and 8100 to 81ff; the second is based on it.
FIRST = b"""/CIDInit /ProcSet findresource begin 12 dict begin begincmap
/CMapName /Mine-H def /CMapType 1 def
2 begincodespacerange <41> <5a> <8100> <81ff> endcodespacerange
2 begincidrange <41> <43> 1200 <8110> <8120> 843 endcidrange
1 begincidchar <8105> 34 endcidchar
endcmap end end"""
SECOND = b"""begincmap /Mine-H usecmap /WMode 1 def
1 begincidchar <42> 843 endcidchar
endcmap"""
THIRD = b"""begincmap /90ms-RKSJ-H usecmap
1 begincidchar <41> 843 endcidchar
endcmap"""

objects = [None, None]


def add(body):
    objects.append(body)
    return len(objects)


def stream(data, extra=b""):
    return b"<<%s /Length %d>>\nstream\n%s\nendstream" % (extra, len(data), data)


def font(collection, encoding, widths=b""):
    descriptor = add(b"<</Type /FontDescriptor /FontName /None /Flags 4 /FontBBox [0 -200 1000 900] "
                     b"/ItalicAngle 0 /Ascent 880 /Descent -120 /CapHeight 700 /StemV 80>>")
    cid = add(b"<</Type /Font /Subtype /CIDFontType0 /BaseFont /None /CIDSystemInfo <</Registry (Adobe) "
              b"/Ordering (%s) /Supplement 0>> /FontDescriptor %d 0 R %s>>"
              % (collection.encode(), descriptor, widths))
    return add(b"<</Type /Font /Subtype /Type0 /BaseFont /None /Encoding %s /DescendantFonts [%d 0 R]>>"
               % (encoding, cid))


pages = []


def page(lines):
    fonts, content = b"", b"BT\n"
    for i, (collection, encoding, data, widths) in enumerate(lines):
        fonts += b"/F%d %d 0 R " % (i, font(collection, encoding, widths))
        # Vertical text needs a column of its own.
        x, y = (20, 380 - 24 * i) if not encoding.endswith(b"-V") and encoding != b"/V" else (300 + 12 * i, 380)
        content += b"/F%d 10 Tf 1 0 0 1 %d %d Tm <%s> Tj\n" % (i, x, y, data.hex().encode())
    text = add(stream(content + b"ET"))
    pages.append(add(b"<</Type /Page /Parent 2 0 R /MediaBox [0 0 500 400] /Contents %d 0 R "
                     b"/Resources <</Font <<%s>>>>>>" % (text, fonts)))


for lines in LINES:
    page([(c, b"/" + e.encode(), t.encode(k).replace(b"\x1b$B", b"").replace(b"\x1b(B", b"")
           if isinstance(k, str) else k, b"") for c, e, t, k in lines])
first = add(stream(FIRST, b"/Type /CMap /CMapName /Mine-H"))
second = add(stream(SECOND, b"/Type /CMap /CMapName /Mine-V /WMode 1 /UseCMap %d 0 R" % first))
third = add(stream(THIRD, b"/Type /CMap /CMapName /Mine2-H /UseCMap /90ms-RKSJ-H"))
page([("Japan1", b"%d 0 R" % first, b"ABC\x81\x10\x81\x12\x81\x05", b"/DW 1000 /W [34 [500] 843 [2000]]"),
      ("Japan1", b"%d 0 R" % second, b"AB\x81\x10", b""),
      ("Japan1", b"%d 0 R" % third, b"AB" + "日".encode("cp932"), b"")])
objects[0] = b"<</Type /Catalog /Pages 2 0 R>>"
objects[1] = b"<</Type /Pages /Count %d /Kids [%s]>>" % (len(pages), b" ".join(b"%d 0 R" % p for p in pages))
out, offsets = b"%PDF-1.7\n", []
for i, o in enumerate(objects):
    offsets.append(len(out))
    out += b"%d 0 obj\n%s\nendobj\n" % (i + 1, o)
xref = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
out += b"trailer\n<</Size %d /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
path = os.path.join(os.path.dirname(__file__), "../tests/fixtures/visual/test_cjk_encodings.pdf")
with open(path, "wb") as f:
    f.write(out)
