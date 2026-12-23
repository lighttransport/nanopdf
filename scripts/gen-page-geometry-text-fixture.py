#!/usr/bin/env python3
"""Write tests/fixtures/forms/page-geometry-text.pdf: pages that all show the same 300 x 200
picture, rotated by 0, 90, 180 and 270 degrees, with and without a crop box, one in larger
units and one that inherits its rotation and boxes.

Shown, from the lower left corner: "Corner" at (20, 160), a red square at (270, 10) and a
blue one at (10, 10), each 20 wide, and a text field at (100, 80), 120 x 24. "Hidden" lies
outside of the shown part on cropped pages."""
import os

W, H = 300, 200
pages = []  # (angle, box origin, units per point, cropped, inherited)
for angle in (0, 90, 180, 270):
    pages.append((angle, (0, 0), 1, False, False))
    pages.append((angle, (40, 70), 1, True, False))
pages.append((0, (0, 0), 2, False, False))
pages.append((90, (40, 70), 1, True, True))


def to_page(angle, origin, unit):
    """Matrix from the shown page to its own coordinates."""
    x, y = origin
    w, h = W / unit, H / unit
    s = 1 / unit
    return {0: (s, 0, 0, s, x, y), 90: (0, s, -s, 0, x + h, y),
            180: (-s, 0, 0, -s, x + w, y + h), 270: (0, -s, s, 0, x, y + w)}[angle]


def rect(m, x, y, w, h):
    xs = [m[0] * a + m[2] * b + m[4] for a in (x, x + w) for b in (y, y + h)]
    ys = [m[1] * a + m[3] * b + m[5] for a in (x, x + w) for b in (y, y + h)]
    return "[%g %g %g %g]" % (min(xs), min(ys), max(xs), max(ys))


n = len(pages)
font, tree = 3, 4  # object numbers; then a page, its content and its field for each
first = 5
fields = " ".join("%d 0 R" % (first + 3 * i + 2) for i in range(n))
kids = " ".join("%d 0 R" % (first + 3 * i) for i in range(n - 1))
objects = [
    "<</Type /Catalog /Pages 2 0 R /AcroForm <</Fields [%s] /DA (/F0 12 Tf 0 g) "
    "/DR <</Font <</F0 3 0 R>>>>>>>>" % fields,
    "<</Type /Pages /Count %d /Kids [%s 4 0 R]>>" % (n, kids),
    "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica>>",
    "<</Type /Pages /Parent 2 0 R /Count 1 /Kids [%d 0 R] /Rotate 90 "
    "/MediaBox [-50 -50 600 600] /CropBox [40 70 240 370]>>" % (first + 3 * (n - 1))]
for i, (angle, origin, unit, cropped, inherited) in enumerate(pages):
    m = to_page(angle, origin, unit)
    w, h = (H, W) if angle % 180 else (W, H)
    w, h = w / unit, h / unit
    box = "%g %g %g %g" % (origin[0], origin[1], origin[0] + w, origin[1] + h)
    if inherited:
        boxes = ""
    else:
        boxes = "/Rotate %d " % angle
        boxes += "/MediaBox [-50 -50 600 600] /CropBox [%s]" % box if cropped else "/MediaBox [%s]" % box
    if unit != 1:
        boxes += " /UserUnit %g" % unit
    content = ("q %g %g %g %g %g %g cm\n" % m +
               "1 0 0 rg 270 10 20 20 re f\n0 0 1 rg 10 10 20 20 re f\nQ\n" +
               "BT /F0 24 Tf %g %g %g %g %g %g Tm (Corner) Tj ET\n"
               % (m[:4] + (m[0] * 20 + m[2] * 160 + m[4], m[1] * 20 + m[3] * 160 + m[5])))
    if cropped:
        content += "BT /F0 24 Tf 400 500 Td (Hidden) Tj ET\n"
    page = first + 3 * i
    objects += [
        "<</Type /Page /Parent %d 0 R %s /Resources <</Font <</F0 3 0 R>>>> /Contents %d 0 R "
        "/Annots [%d 0 R]>>" % (tree if inherited else 2, boxes, page + 1, page + 2),
        "<</Length %d>>\nstream\n%s\nendstream" % (len(content), content),
        "<</Type /Annot /Subtype /Widget /FT /Tx /T (field%d) /F 4 /P %d 0 R /Rect %s "
        "/MK <</R %d>>>>" % (i + 1, page, rect(m, 100, 80, 120, 24), angle)]
out = "%PDF-1.7\n"
offsets = []
for i, o in enumerate(objects):
    offsets.append(len(out))
    out += "%d 0 obj\n%s\nendobj\n" % (i + 1, o)
xref = len(out)
out += "xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
out += "".join("%010d 00000 n \n" % o for o in offsets)
out += "trailer\n<</Size %d /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
path = os.path.join(os.path.dirname(__file__), "../tests/fixtures/forms/page-geometry-text.pdf")
with open(path, "wb") as f:
    f.write(out.encode("latin-1"))
