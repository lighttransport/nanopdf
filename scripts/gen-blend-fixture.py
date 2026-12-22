#!/usr/bin/env python3
"""Write tests/fixtures/visual/test_blendmodes_all.pdf: all 16 PDF blend modes
(ISO 32000-1 Table 136), one 4x4 grid cell each. Every cell has a backdrop of
three coloured stripes plus a grey ramp, and a source square on top that is
drawn with the cell's /BM (opaque), so separable and non-separable modes are
both visible. Reference: poppler (see the nanopdf_c11_visual ctest)."""
import sys

MODES = ["Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten",
         "ColorDodge", "ColorBurn", "HardLight", "SoftLight", "Difference",
         "Exclusion", "Hue", "Saturation", "Color", "Luminosity"]

def pdf(objs):
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offs = []
    for i, body in enumerate(objs, 1):
        offs.append(len(out))
        out += b"%d 0 obj\n" % i + body + b"\nendobj\n"
    x = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for o in offs:
        out += b"%010d 00000 n \n" % o
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
    return bytes(out)

cell, size = 50, 200
ops = ["1 1 1 rg 0 0 %d %d re f" % (size, size)]
for i, mode in enumerate(MODES):
    x0 = (i % 4) * cell
    y0 = size - (i // 4 + 1) * cell
    # backdrop: red/green/blue stripes on the top half, grey ramp below
    for k, (r, g, b) in enumerate([(0.9, 0.2, 0.1), (0.2, 0.7, 0.3), (0.1, 0.3, 0.9)]):
        ops.append("%.2f %.2f %.2f rg %d %d 16 25 re f" % (r, g, b, x0 + 1 + 16 * k, y0 + 24))
    for k in range(6):
        v = k / 5.0
        ops.append("%.2f %.2f %.2f rg %d %d 8 22 re f" % (v, v, v, x0 + 1 + 8 * k, y0 + 2))
    # source square across stripes and ramp, with the cell's blend mode
    ops.append("q /G%d gs 0.95 0.75 0.2 rg %d %d 30 36 re f Q" % (i, x0 + 10, y0 + 7))
content = "\n".join(ops).encode()
gs = b" ".join(b"/G%d << /Type /ExtGState /BM /%s >>" % (i, m.encode()) for i, m in enumerate(MODES))
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R "
    b"/Resources << /ExtGState << " + gs + b" >> >> >>",
    b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream",
]
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_blendmodes_all.pdf"
open(path, "wb").write(pdf(objs))
