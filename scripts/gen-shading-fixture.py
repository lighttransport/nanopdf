#!/usr/bin/env python3
"""Write tests/fixtures/visual/test_shadings.pdf: one cell per shading kind.
Row 1: axial (sh), radial (sh), axial as a pattern fill (scn), function-based
(type 1). Row 2: free-form triangle mesh (4), lattice mesh (5), Coons patch
(6), tensor patch (7). Mesh streams use BitsPerFlag 8, BitsPerCoordinate 16,
BitsPerComponent 8, DeviceRGB. Reference: poppler (nanopdf_c11_visual)."""
import struct, sys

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

C = 100  # cell size (pt); coordinates in mesh streams span [0, 100] per cell
def q(v):  # coordinate in [0,100] -> 16 bit with /Decode [0 100 ...]
    return struct.pack(">H", round(v / 100 * 65535))
def col(r, g, b):
    return bytes([r, g, b])
RED, GRN, BLU, YEL, WHT, MAG = col(230, 40, 30), col(40, 200, 60), col(30, 60, 220), col(240, 220, 40), col(250, 250, 250), col(200, 40, 200)

mesh_dict = (b"/ShadingType %d /ColorSpace /DeviceRGB /BitsPerCoordinate 16 "
             b"/BitsPerComponent 8 /Decode [0 100 0 100 0 1 0 1 0 1]")
# type 4: two triangles, flags 0 then 1 (shares the last edge)
t4 = (b"\x00" + q(10) + q(10) + RED + b"\x00" + q(90) + q(10) + GRN + b"\x00" + q(50) + q(90) + BLU +
      b"\x01" + q(10) + q(90) + YEL)
# type 5: 3x3 lattice
t5 = b""
cols5 = [RED, GRN, BLU, YEL, WHT, MAG, BLU, RED, GRN]
for j in range(3):
    for i in range(3):
        t5 += q(10 + 40 * i) + q(10 + 40 * j + (8 if i == 1 else 0)) + cols5[j * 3 + i]
# type 6: one Coons patch, 12 boundary points (bulging edges), 4 colours
pts6 = [(10, 10), (5, 40), (15, 70), (10, 90), (40, 95), (70, 85), (90, 90),
        (95, 60), (85, 30), (90, 10), (60, 15), (30, 5)]
t6 = b"\x00" + b"".join(q(x) + q(y) for x, y in pts6) + RED + GRN + BLU + YEL
# type 7: tensor patch = Coons boundary + 4 interior control points
inner = [(35, 35), (35, 65), (65, 65), (65, 35)]
t7 = b"\x00" + b"".join(q(x) + q(y) for x, y in pts6 + inner) + RED + GRN + BLU + YEL

objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    None,  # page (3)
    None,  # content (4)
    b"<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [10 0 90 0] "
    b"/Function << /FunctionType 2 /Domain [0 1] /C0 [0.9 0.1 0.1] /C1 [0.1 0.2 0.9] /N 1 >> /Extend [true true] >>",
    b"<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [50 50 5 50 50 45] "
    b"/Function << /FunctionType 2 /Domain [0 1] /C0 [1 1 0.2] /C1 [0.1 0.5 0.2] /N 1 >> /Extend [false true] >>",
    b"<< /Type /Pattern /PatternType 2 /Matrix [1 0 0 1 200 100] /Shading "
    b"<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 10 0 90] "
    b"/Function << /FunctionType 2 /Domain [0 1] /C0 [0.2 0.8 0.3] /C1 [0.9 0.9 0.9] /N 2 >> /Extend [true true] >> >>",
    b"<< /ShadingType 1 /ColorSpace /DeviceRGB /Domain [0 1 0 1] /Matrix [100 0 0 100 0 0] "
    b"/Function << /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1] /Length 15 >> >>",
    stream(mesh_dict % 4 + b" /BitsPerFlag 8", t4),
    stream(mesh_dict % 5 + b" /VerticesPerRow 3", t5),
    stream(mesh_dict % 6 + b" /BitsPerFlag 8", t6),
    stream(mesh_dict % 7 + b" /BitsPerFlag 8", t7),
]
# function-based shading: a PostScript calculator function needs a stream
objs[7] = (b"<< /ShadingType 1 /ColorSpace /DeviceRGB /Domain [0 1 0 1] /Matrix [100 0 0 100 0 0] "
           b"/Function 13 0 R >>")
ps = b"{ 2 copy mul 3 1 roll }"
objs.append(stream(b"/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]", ps))
names = [b"Ax", b"Rad", None, b"Fn", b"T4", b"T5", b"T6", b"T7"]
ops = [b"1 1 1 rg 0 0 400 200 re f"]
for i, nm in enumerate(names):
    x, y = (i % 4) * C, 100 - (i // 4) * C
    if nm is None:  # pattern fill of a rounded-ish rectangle
        ops.append(b"/Pattern cs /P0 scn %d %d 80 80 re f" % (x + 10, y + 10))
        continue
    ops.append(b"q %d %d 90 90 re W n 1 0 0 1 %d %d cm /%s sh Q" % (x + 5, y + 5, x, y, nm))
content = b"\n".join(ops)
sh = b"/Ax 5 0 R /Rad 6 0 R /Fn 8 0 R /T4 9 0 R /T5 10 0 R /T6 11 0 R /T7 12 0 R"
objs[2] = (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 200] /Contents 4 0 R "
           b"/Resources << /Shading << " + sh + b" >> /Pattern << /P0 7 0 R >> >> >>")
objs[3] = stream(b"", content)
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/visual/test_shadings.pdf"
open(path, "wb").write(pdf(objs))
