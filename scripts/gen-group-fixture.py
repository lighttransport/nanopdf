#!/usr/bin/env python3
"""Write tests/fixtures/visual/test_groups.pdf: transparency groups (11.4)
painted as a unit. Over a striped backdrop, four cells draw a form XObject
whose content is two overlapping opaque rectangles:
  1. /Group /S /Transparency at ca 0.5: the overlap must not get darker;
  2. the same group with /BM /Multiply at Do time;
  3. a 0.5 group nested inside another 0.5 group (25% overall);
  4. a plain form (no /Group) at ca 0.5: objects composite one by one, so
     the overlap is darker (control).
Reference: poppler (nanopdf_c11_visual)."""
import sys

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

def stream(d, data):
    return b"<< " + d + b" /Length %d >>\nstream\n" % len(data) + data + b"\nendstream"

inner = b"0.9 0.1 0.1 rg 10 10 50 50 re f 0.1 0.3 0.9 rg 30 30 50 50 re f"
group = b"/Type /XObject /Subtype /Form /BBox [0 0 90 90] /Group << /S /Transparency >>"
plain = b"/Type /XObject /Subtype /Form /BBox [0 0 90 90]"
outer_content = b"/Half gs /Fg Do"
ops = [b"1 1 1 rg 0 0 400 100 re f"]
for k, (r, g, b) in enumerate([(1, 0.85, 0.2), (0.3, 0.8, 0.4), (0.6, 0.6, 0.6), (0.2, 0.7, 0.9)] * 4):
    ops.append(b"%.2f %.2f %.2f rg %d 0 12 100 re f" % (r, g, b, k * 25))
cells = [b"/Half gs /Fg Do", b"/Mul gs /Fg Do", b"/Half gs /Fo Do", b"/Half gs /Fp Do"]
for i, c in enumerate(cells):
    ops.append(b"q 1 0 0 1 %d 5 cm %s Q" % (i * 100 + 5, c))
content = b"\n".join(ops)
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 100] /Contents 4 0 R /Resources << "
    b"/ExtGState << /Half << /ca 0.5 /CA 0.5 >> /Mul << /BM /Multiply >> >> "
    b"/XObject << /Fg 5 0 R /Fp 6 0 R /Fo 7 0 R >> >> >>",
    stream(b"", content),
    stream(group, inner),
    stream(plain, inner),
    stream(group + b" /Resources << /ExtGState << /Half << /ca 0.5 /CA 0.5 >> >> "
           b"/XObject << /Fg 5 0 R >> >>", outer_content),
]
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_groups.pdf"
open(path, "wb").write(pdf(objs))
