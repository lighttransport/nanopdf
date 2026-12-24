#!/usr/bin/env python3
"""PDFs for tests of the page copier (npdf-pages.c) and of drawing fields (npdf-forms.c).

usage: gen-page-copy-fixtures.py OUTDIR
"""
import sys


def build(path, objects, trailer=b""):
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
    out += b"trailer\n<</Size %d/Root 1 0 R%s>>\nstartxref\n%d\n%%%%EOF\n" % (size, trailer, xref)
    open(path, "wb").write(out)


def text(s, y=700):
    return (b"", b"BT /F 18 Tf 50 %d Td (%s) Tj ET" % (y, s))


# Four pages: 1 form, 2 links and layers, 3 a secret, 4 cropped and turned.
form = {
    1: b"<</Type/Catalog/Pages 2 0 R/Lang(en)/Names<</Dests 40 0 R/JavaScript<</Names[]>>>>"
       b"/AcroForm<</Fields[20 0 R 23 0 R 26 0 R 28 0 R]/DA(/Helv 12 Tf 0 g)/Q 1"
       b"/DR<</Font<</Helv 30 0 R/Own 31 0 R>>>>/CO[21 0 R 27 0 R]>>"
       b"/Outlines 50 0 R/PageLabels<</Nums[0<</S/r>>2<</S/D/P(A-)/St 7>>]>>"
       b"/OCProperties<</OCGs[60 0 R 61 0 R 62 0 R]/D<</OFF[61 0 R 62 0 R]"
       b"/Order[60 0 R[(Hidden)61 0 R][(Gone)62 0 R]]>>>>/StructTreeRoot 70 0 R>>",
    2: b"<</Type/Pages/Kids[3 0 R 80 0 R]/Count 4/MediaBox[0 0 600 800]"
       b"/Resources<</Font<</F 30 0 R>>/Properties<</On 60 0 R/Off 61 0 R>>>>>>",
    80: b"<</Type/Pages/Parent 2 0 R/Kids[4 0 R 5 0 R 6 0 R]/Count 3>>",
    3: b"<</Type/Page/Parent 2 0 R/Contents 10 0 R/StructParents 0/Tabs/S"
       b"/Annots[21 0 R 24 0 R 25 0 R 26 0 R]>>",
    4: b"<</Type/Page/Parent 80 0 R/Contents 11 0 R/Annots[32 0 R 33 0 R 34 0 R 35 0 R 36 0 R"
       b"<</Type/Annot/Subtype/Link/Rect[50 100 90 120]/Dest[5 0 R/Fit]>>"
       b"<</Type/Annot/Subtype/Square/Rect[300 300 340 340]/C[1 0 0]/P 4 0 R>>]>>",
    5: b"<</Type/Page/Parent 80 0 R/Contents 12 0 R/Annots[27 0 R 37 0 R]>>",
    6: b"<</Type/Page/Parent 80 0 R/Contents 13 0 R/CropBox[100 100 500 700]/Rotate 90>>",
    10: text(b"Form page"),
    11: (b"", b"BT /F 18 Tf 50 700 Td (Link page) Tj ET /OC /On BDC 1 0 0 rg 400 600 50 50 re f EMC "
              b"/OC /Off BDC 0 0 1 rg 400 400 50 50 re f EMC"),
    12: text(b"Secret page"),
    13: text(b"Turned page", 400),
    # address.street
    20: b"<</T(address)/Kids[21 0 R 27 0 R]>>",
    21: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(street)/V(Main St)/Parent 20 0 R/P 3 0 R"
        b"/Rect[50 600 250 620]>>",
    # radio buttons whose values go by their position; the first is on page 3
    23: b"<</T(pick)/FT/Btn/Ff 49152/V/1/Kids[37 0 R 24 0 R 25 0 R]/Opt[(zero)(one)(two)]>>",
    24: b"<</Type/Annot/Subtype/Widget/Parent 23 0 R/P 3 0 R/Rect[50 550 70 570]/AS/1"
        b"/AP<</N<</1 38 0 R/Off 39 0 R>>>>>>",
    25: b"<</Type/Annot/Subtype/Widget/Parent 23 0 R/P 3 0 R/Rect[80 550 100 570]/AS/Off"
        b"/AP<</N<</2 38 0 R/Off 39 0 R>>>>>>",
    37: b"<</Type/Annot/Subtype/Widget/Parent 23 0 R/P 5 0 R/Rect[80 550 100 570]/AS/Off"
        b"/AP<</N<</0 38 0 R/Off 39 0 R>>>>>>",
    26: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(own)/DA(/Own 9 Tf 0 g)/V(abc)/P 3 0 R"
        b"/Rect[50 500 250 520]>>",
    27: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(secret)/V(Hidden value)/Parent 20 0 R/P 5 0 R"
        b"/Rect[50 600 250 620]>>",
    28: b"<</FT/Tx/T(nowhere)/V(No widget)>>",
    30: b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
    31: b"<</Type/Font/Subtype/Type1/BaseFont/Courier>>",
    32: b"<</Type/Annot/Subtype/Link/Rect[50 500 90 520]/Dest(first)>>",
    33: b"<</Type/Annot/Subtype/Link/Rect[50 450 90 470]/A<</S/GoTo/D[5 0 R/Fit]>>>>",
    34: b"<</Type/Annot/Subtype/Link/Rect[50 400 90 420]/A<</S/URI/URI(https://example.com/)>>>>",
    35: b"<</Type/Annot/Subtype/Text/Rect[50 350 70 370]/Contents(A note)/Popup 36 0 R/P 4 0 R>>",
    36: b"<</Type/Annot/Subtype/Popup/Rect[80 350 170 370]/Parent 35 0 R/P 4 0 R>>",
    38: (b"/Type/XObject/Subtype/Form/BBox[0 0 20 20]", b"5 5 10 10 re f"),
    39: (b"/Type/XObject/Subtype/Form/BBox[0 0 20 20]", b""),
    40: b"<</Kids[41 0 R]>>",
    41: b"<</Limits[(first)(secret)]/Names[(first)[3 0 R/XYZ 0 800 0](secret)<</D[5 0 R/Fit]>>]>>",
    # Part (heading) > Form page, Secret chapter > Links; web address
    50: b"<</Type/Outlines/First 51 0 R/Last 55 0 R/Count 5>>",
    51: b"<</Title(Part)/Parent 50 0 R/First 52 0 R/Last 53 0 R/Count 3/Next 55 0 R>>",
    52: b"<</Title(Form chapter)/Parent 51 0 R/Dest(first)/Next 53 0 R/C[1 0 0]/F 2>>",
    53: b"<</Title(Secret chapter)/Parent 51 0 R/Dest[5 0 R/Fit]/Prev 52 0 R/First 54 0 R"
        b"/Last 54 0 R/Count -1>>",
    54: b"<</Title(Links)/Parent 53 0 R/A<</S/GoTo/D[4 0 R/FitH 500]>>>>",
    55: b"<</Title(Web)/Parent 50 0 R/Prev 51 0 R/A<</S/URI/URI(https://example.com/)>>>>",
    60: b"<</Type/OCG/Name(Shown layer)>>",
    61: b"<</Type/OCG/Name(Hidden layer)>>",
    62: b"<</Type/OCG/Name(Unused layer)>>",
    70: b"<</Type/StructTreeRoot>>",
    90: b"<</Title(The form)>>",
}

# One page, with a field "own" as well, and other fonts under the same names.
other = {
    1: b"<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[5 0 R 6 0 R]/DA(/Own 8 Tf 1 0 0 rg)"
       b"/NeedAppearances true/DR<</Font<</Helv 7 0 R/Own 8 0 R>>>>>>>>",
    2: b"<</Type/Pages/Kids[3 0 R]/Count 1>>",
    3: b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 300]/Resources<</Font<</F 7 0 R>>>>"
       b"/Contents 4 0 R/Annots[5 0 R 6 0 R"
       b"<</Type/Annot/Subtype/Widget/FT/Tx/T(direct)/V(here)/Rect[20 50 150 70]>>]>>",
    4: text(b"Other page", 250),
    5: b"<</Type/Annot/Subtype/Widget/FT/Tx/T(own)/V(xyz)/P 3 0 R/Rect[20 200 150 220]>>",
    6: b"<</Type/Annot/Subtype/Widget/FT/Sig/T(signed)/P 3 0 R/Rect[20 100 150 150]"
       b"/AP<</N 9 0 R>>/V<</Type/Sig/Filter/Adobe.PPKLite/SubFilter/adbe.pkcs7.detached"
       b"/ByteRange[0 1 2 3]/Contents<00>>>>>",
    7: b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
    8: b"<</Type/Font/Subtype/Type1/BaseFont/Times-Roman>>",
    9: (b"/Type/XObject/Subtype/Form/BBox[0 0 130 50]", b"0 0 130 50 re S"),
}

# Fields without pictures: boxes that are on and off, one with an empty picture, two radio
# buttons, a push button and a choice. One field is not an object of its own.
W = b"/Type/Annot/Subtype/Widget/P 3 0 R/MK<</BC[0 0 0]"
bare = {
    1: b"<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[5 0 R 6 0 R 7 0 R 8 0 R 11 0 R 12 0 R]"
       b"/DA(/Helv 12 Tf 0 g)/NeedAppearances true/DR<</Font<</Helv 4 0 R>>>>>>>>",
    2: b"<</Type/Pages/Kids[3 0 R]/Count 1/MediaBox[0 0 300 300]>>",
    3: b"<</Type/Page/Parent 2 0 R/Annots[5 0 R 6 0 R 7 0 R 9 0 R 10 0 R 11 0 R 12 0 R"
       b"<<" + W + b">>/FT/Tx/T(direct)/V(direct text)/Rect[20 20 150 40]>>]>>",
    4: b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
    5: b"<<" + W + b">>/FT/Btn/T(on)/V/Ja/AS/Ja/Rect[20 250 40 270]>>",
    6: b"<<" + W + b">>/FT/Btn/T(off)/Rect[60 250 80 270]>>",
    7: b"<<" + W + b">>/FT/Btn/T(empty)/V/1/AS/1/AP<</N<</1 13 0 R>>>>/Rect[100 250 120 270]>>",
    8: b"<</FT/Btn/Ff 32768/T(radio)/Kids[9 0 R 10 0 R]>>",
    9: b"<<" + W + b">>/Parent 8 0 R/Rect[20 200 40 220]>>",
    10: b"<<" + W + b">>/Parent 8 0 R/Rect[60 200 80 220]>>",
    11: b"<<" + W + b"/CA(Send)>>/FT/Btn/Ff 65536/T(push)/Rect[20 150 100 175]>>",
    12: b"<<" + W + b">>/FT/Ch/Ff 131072/T(choice)/Opt[(One)(Two)]/V(Two)/Rect[20 100 100 120]>>",
    13: (b"/Type/XObject/Subtype/Form/BBox[0 0 20 20]", b""),
}

if __name__ == "__main__":
    build(sys.argv[1] + "/copy-form.pdf", form, b"/Info 90 0 R")
    build(sys.argv[1] + "/copy-other.pdf", other)
    build(sys.argv[1] + "/bare-fields.pdf", bare)
