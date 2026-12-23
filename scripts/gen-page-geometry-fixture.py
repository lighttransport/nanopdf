#!/usr/bin/env python3
"""Write tests/fixtures/forms/page-geometry.pdf: blank pages that show the same 300 x 200
area, rotated by 0, 90, 180 and 270 degrees, with and without a crop box, and one in
larger units."""
import os

pages = []
for angle in (0, 90, 180, 270):
    w, h = (200, 300) if angle % 180 else (300, 200)
    pages.append(b"/MediaBox [0 0 %d %d] /Rotate %d" % (w, h, angle))
    pages.append(b"/MediaBox [-50 -50 600 600] /CropBox [40 70 %d %d] /Rotate %d"
                 % (40 + w, 70 + h, angle))
pages.append(b"/MediaBox [0 0 150 100] /UserUnit 2")
objects = [b"<</Type /Catalog /Pages 2 0 R>>",
           b"<</Type /Pages /Count %d /Kids [%s]>>"
           % (len(pages), b" ".join(b"%d 0 R" % (i + 3) for i in range(len(pages))))]
objects += [b"<</Type /Page /Parent 2 0 R /Resources <<>> %s>>" % p for p in pages]
out = b"%PDF-1.7\n"
offsets = []
for i, o in enumerate(objects):
    offsets.append(len(out))
    out += b"%d 0 obj\n%s\nendobj\n" % (i + 1, o)
xref = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
out += b"trailer\n<</Size %d /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
path = os.path.join(os.path.dirname(__file__), "../tests/fixtures/forms/page-geometry.pdf")
with open(path, "wb") as f:
    f.write(out)
