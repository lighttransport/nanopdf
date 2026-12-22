#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_annotations.pdf.

One subject per page; tests/c/test_nanopdf_annot_render.c checks each of them."""
import sys

out = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_annotations.pdf"
objs = [b"", b"", b""]  # catalog, pages, AcroForm
kids, fields = [], []


def add(body):
    objs.append(body)
    return len(objs)


def stream(data, extra=b""):
    return add(b"<<%s/Length %d>>stream\n%s\nendstream" % (extra, len(data), data))


def form(data, bbox=b"0 0 100 100", extra=b""):
    return stream(data, b"/Type/XObject/Subtype/Form/BBox[%s]%s" % (bbox, extra))


def page(annots, content=b"", extra=b""):
    refs = [add(b"<</Type/Annot" + a + b">>") for a in annots]
    fields.extend(r for r, a in zip(refs, annots) if b"/Widget" in a)
    kids.append(add(b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Resources<<>>/Contents %d 0 R/Annots[%s]%s>>" % (
        stream(content), b" ".join(b"%d 0 R" % r for r in refs), extra)))


red = form(b"1 0 0 rg 0 0 100 100 re f")
# 1: /AP fitted to /Rect; hidden, NoView and Popup annotations are left out
page([b"/Subtype/Stamp/Rect[20 20 60 80]/AP<</N %d 0 R>>" % red,
      b"/Subtype/Stamp/F 2/Rect[80 20 120 80]/AP<</N %d 0 R>>" % red,
      b"/Subtype/Stamp/F 32/Rect[80 20 120 80]/AP<</N %d 0 R>>" % red,
      b"/Subtype/Popup/Rect[80 20 120 80]/AP<</N %d 0 R>>" % red],
     # an unbalanced clip on the page must not reach the annotations
     b"q 0 0 5 5 re W n")
# 2: /Matrix turns the box by 90 degrees; the left half of the form is red
half = form(b"1 0 0 rg 0 0 50 40 re f", b"0 0 100 40", b"/Matrix[0 1 -1 0 0 0]")
page([b"/Subtype/Stamp/Rect[20 10 60 90]/AP<</N %d 0 R>>" % half])
# 3: appearance states; the third has no drawing for its state
states = b"/AP<</N<</On %d 0 R/Off %d 0 R>>>>" % (red, form(b"0 0 1 rg 0 0 100 100 re f"))
btn = b"/Subtype/Widget/FT/Btn"
page([btn + b"/T(a)/Rect[10 20 50 80]/AS/On" + states, btn + b"/T(b)/Rect[70 20 110 80]/AS/Off" + states,
      btn + b"/T(c)/Rect[130 20 170 80]/AS/Else" + states])
# 4: check boxes and a radio button without /AP: on, off, on
mk = b"/MK<</BC[0]/CA(%s)>>"
page([btn + b"/T(d)/V/Yes/AS/Yes/Rect[10 30 50 70]" + mk % b"4",
      btn + b"/T(e)/V/Off/AS/Off/Rect[70 30 110 70]" + mk % b"4",
      btn + b"/T(f)/Ff 32768/V/Yes/AS/Yes/Rect[130 30 170 70]" + mk % b"l"])
tx = b"/Subtype/Widget/FT/Tx/DA(/Helv 12 Tf 0 g)"
# 5: text fields without /AP: left, centred, right
page([tx + b"/T(g)/V(Hello)/Rect[10 70 190 90]", tx + b"/T(h)/Q 1/V(Hello)/Rect[10 40 190 60]",
      tx + b"/T(i)/Q 2/V(Hello)/Rect[10 10 190 30]"])
# 6: /NeedAppearances replaces the stale red appearance; the value is inherited
parent = add(b"<</FT/Tx/T(j)/V(Inherited)/DA(/Helv 0 Tf 0 0 1 rg)/Kids[%d 0 R]>>" % (len(objs) + 2))
page([b"/Subtype/Widget/Parent %d 0 R/Rect[10 30 190 70]/MK<</BG[0.9]/BC[0]>>/AP<</N %d 0 R>>" % (parent, red)])
# 7: several lines, wrapped; 8: comb; 9: Japanese; 10: password
page([tx + b"/T(k)/Ff 4096/V(The quick brown fox jumps over the lazy dog\\rnew line)/Rect[10 10 120 90]"])
page([tx + b"/T(l)/Ff 16777216/MaxLen 5/V(12345)/Rect[10 30 190 70]"])
page([tx + b"/T(m)/V<FEFF65E5672C8A9E0041>/Rect[10 30 190 70]"])
page([tx + b"/T(n)/Ff 8192/V(ab)/Rect[10 30 190 70]"])
# 11: a combo box shows the option's text; 12: a list box marks the choice
ch = b"/Subtype/Widget/FT/Ch/DA(/Helv 12 Tf 0 g)/Opt[[(x)(Alpha)][(y)(Beta)]]"
page([ch + b"/T(o)/Ff 131072/V(y)/Rect[10 30 190 70]"])
page([ch + b"/T(p)/V(y)/Rect[10 30 190 70]"])
# 13: shapes; 14: lines
page([b"/Subtype/Square/Rect[10 20 60 80]/C[1 0 0]/IC[0 1 0]/BS<</W 4>>",
      b"/Subtype/Circle/Rect[70 20 120 80]/C[0 0 1]/BS<</W 4>>",
      b"/Subtype/Polygon/Rect[130 20 190 80]/Vertices[130 20 190 20 160 80]/IC[0 0 1]/C[0]"])
page([b"/Subtype/Line/Rect[10 10 90 90]/L[10 10 90 90]/C[1 0 0]/BS<</W 3>>/LE[/None/OpenArrow]",
      b"/Subtype/Ink/Rect[100 10 190 90]/InkList[[100 10 145 90 190 10]]/C[0 0 1]/BS<</W 3>>",
      b"/Subtype/PolyLine/Rect[100 10 190 90]/Vertices[100 90 145 50 190 90]/C[0 1 0]/BS<</W 3>>"])
# 15: a highlight keeps the text below readable; underline, strike-out, squiggly
bar = b"0 g 20 70 60 10 re f"
quad = b"/QuadPoints[%d %d %d %d %d %d %d %d]"
rows = [(b"Highlight", b"1 1 0", 10, 60), (b"Underline", b"1 0 0", 110, 60),
        (b"StrikeOut", b"1 0 0", 10, 10), (b"Squiggly", b"0 0 1", 110, 10)]
page([b"/Subtype/%s/C[%s]/Rect[%d %d %d %d]" % (t, c, x, y, x + 80, y + 30) +
      quad % (x, y + 30, x + 80, y + 30, x, y, x + 80, y) for t, c, x, y in rows], bar)
# 16: free text, a note, a link with a border and one without
page([b"/Subtype/FreeText/Rect[10 50 110 90]/DA(/Helv 12 Tf 1 0 0 rg)/C[1 1 0.8]/Contents(Free text)",
      b"/Subtype/Text/Rect[130 60 150 80]/Contents(note)",
      b"/Subtype/Link/Rect[10 10 60 40]/Border[0 0 2]/C[0 0 1]", b"/Subtype/Link/Rect[80 10 130 40]"])
# 17: half-transparent square; 18: a rotated page
page([b"/Subtype/Square/Rect[20 20 180 80]/IC[1 0 0]/C[1 0 0]/CA 0.5"])
page([b"/Subtype/Stamp/Rect[0 0 50 50]/AP<</N %d 0 R>>" % red], extra=b"/Rotate 90")

helv = add(b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>")
objs[0] = b"<</Type/Catalog/Pages 2 0 R/AcroForm 3 0 R>>"
objs[1] = b"<</Type/Pages/Kids[%s]/Count %d>>" % (b" ".join(b"%d 0 R" % k for k in kids), len(kids))
objs[2] = b"<</NeedAppearances true/DR<</Font<</Helv %d 0 R>>>>/DA(/Helv 0 Tf 0 g)/Fields[%s]>>" % (
    helv, b" ".join(b"%d 0 R" % f for f in fields))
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
