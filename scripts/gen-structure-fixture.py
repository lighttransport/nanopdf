#!/usr/bin/env python3
"""Write tests/fixtures/structure/tagged.pdf for nanopdf_c11_structure.

Expected pre-order (index: type -> standard, parent, depth):
  0 Document  -> Document  NONE 0   /Lang (en-US), /ID (doc1)
  1 Heading   -> H1        0    1   /Pg page 0, K 0 (one MCID)
  2 Para      -> P         0    1   RoleMap Para->Custom->P; K [1 <<MCR 2>>],
                                    /T, /E, UTF-16 /ActualText, inherits page 0
  3 Figure    -> Figure    0    1   UTF-16 /Alt, K <<OBJR>>, /Pg page 1
  4 Table     -> Table     0    1
  5 TR        -> TR        4    2
  6 TD        -> TD        5    3   K 3
  7 Fancy     -> ""        0    1   no RoleMap entry (non-standard)
The Document's /K also lists itself again (a cycle that must be skipped).
"""
import sys

def pdf(objs):
    out = bytearray(b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n")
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

def utf16(s):
    return b"<FEFF" + s.encode("utf-16-be").hex().upper().encode() + b">"

content = (b"/H1 <</MCID 0>> BDC BT /F1 12 Tf 20 260 Td (Title) Tj ET EMC\n"
           b"/P <</MCID 1>> BDC BT /F1 10 Tf 20 240 Td (Body) Tj ET EMC\n")
objs = [
    b"<< /Type /Catalog /Pages 2 0 R /MarkInfo << /Marked true >> /StructTreeRoot 6 0 R >>",  # 1
    b"<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 300 300] >>",               # 2
    b"<< /Type /Page /Parent 2 0 R /Contents 5 0 R /StructParents 0 >>",                     # 3
    b"<< /Type /Page /Parent 2 0 R /Annots [16 0 R] >>",                                     # 4
    b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream",                 # 5
    b"<< /Type /StructTreeRoot /K 7 0 R /RoleMap << /Heading /H1 /Para /Custom "
    b"/Custom /P /Loop1 /Loop2 /Loop2 /Loop1 >> /IDTree 17 0 R /ParentTree 18 0 R "
    b"/ClassMap << /Wide [<< /O /Layout /Width 45 >>] >> >>",                                         # 6
    b"<< /Type /StructElem /S /Document /P 6 0 R /Lang (en-US) /ID (doc1) /C [/Wide 1] /A << /O /Layout /Width 77 >> "
    b"/K [8 0 R 9 0 R 10 0 R 11 0 R 15 0 R 7 0 R] >>",                                       # 7 (cycle)
    b"<< /Type /StructElem /S /Heading /P 7 0 R /Pg 3 0 R /K 0 >>",                          # 8
    b"<< /Type /StructElem /S /Para /P 7 0 R /T (Intro) /E (expansion) /ActualText " +
    utf16("Body \u2014 text") + b" /K [1 << /Type /MCR /Pg 3 0 R /MCID 2 >>] >>",            # 9
    b"<< /Type /StructElem /S /Figure /P 7 0 R /Pg 4 0 R /Alt " + utf16("Graph \u00e9") +
    b" /K << /Type /OBJR /Obj 16 0 R >> >>",                                                 # 10
    b"<< /Type /StructElem /S /Table /P 7 0 R /K 12 0 R >>",                                 # 11
    b"<< /Type /StructElem /S /TR /P 11 0 R /K [13 0 R] >>",                                 # 12
    b"<< /Type /StructElem /S /TD /P 12 0 R /K 3 >>",                                        # 13
    b"null",                                                                                 # 14
    b"<< /Type /StructElem /S /Fancy /P 7 0 R >>",                                           # 15
    b"<< /Type /Annot /Subtype /Link /Rect [0 0 10 10] /StructParent 1 >>",                  # 16
]
objs += [
    b"<< /Kids [17 0 R 19 0 R] >>",
    b"<< /Nums [0 [8 0 R 9 0 R null] 1 10 0 R] >>",
    b"<< /Names [(doc1) 7 0 R <780079> 9 0 R] >>",
]
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/structure/tagged.pdf"
open(path, "wb").write(pdf(objs))
