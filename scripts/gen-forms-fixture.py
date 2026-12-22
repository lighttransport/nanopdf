#!/usr/bin/env python3
"""Write tests/fixtures/forms/form.pdf for nanopdf_c11_forms.

Also writes annots.pdf (indirect /Annots array) for the annotation test.

Terminal fields, depth first:
  name        /Tx  merged field+widget, /V (old)
  addr.city   /Tx  inherited from parent "addr"
  agree       /Btn checkbox, merged, /AP /N << /Yes /Off >>, /V /Off
  color       /Btn radio (Ff bit 16), widget kids 9 (/Red) and 10 (/Blue)
The /AcroForm dictionary is direct inside the catalog.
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
    out += (b"trailer\n<< /Size %d /Root 1 0 R /ID [<00112233445566778899AABBCCDDEEFF> "
            b"<00112233445566778899AABBCCDDEEFF>] >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x))
    return bytes(out)

ap = b"<< /Length 0 >>\nstream\n\nendstream"
objs = [
    b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R 5 0 R 7 0 R 8 0 R] >> >>",  # 1
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] >>",                     # 2
    b"<< /Type /Page /Parent 2 0 R /Resources << >> /Annots [4 0 R 6 0 R 7 0 R 9 0 R 10 0 R] >>",  # 3
    b"<< /FT /Tx /T (name) /V (old) /Type /Annot /Subtype /Widget /Rect [10 10 100 30] /P 3 0 R >>",  # 4
    b"<< /T (addr) /FT /Tx /Kids [6 0 R] >>",                                                 # 5
    b"<< /T (city) /Parent 5 0 R /Type /Annot /Subtype /Widget /Rect [10 40 100 60] >>",      # 6
    b"<< /FT /Btn /T (agree) /V /Off /AS /Off /Type /Annot /Subtype /Widget /Rect [10 70 20 80] "
    b"/AP << /N << /Yes 11 0 R /Off 12 0 R >> >> >>",                                          # 7
    b"<< /FT /Btn /Ff 49152 /T (color) /V /Off /Kids [9 0 R 10 0 R] >>",                       # 8
    b"<< /Parent 8 0 R /Type /Annot /Subtype /Widget /Rect [10 90 20 100] /AS /Off "
    b"/AP << /N << /Red 13 0 R /Off 12 0 R >> >> >>",                                          # 9
    b"<< /Parent 8 0 R /Type /Annot /Subtype /Widget /Rect [30 90 40 100] /AS /Off "
    b"/AP << /N << /Blue 13 0 R /Off 12 0 R >> >> >>",                                         # 10
    ap, ap, ap,                                                                                # 11-13
]
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/forms/form.pdf"
open(path, "wb").write(pdf(objs))

# annots.pdf: one page whose /Annots is an indirect array holding one Square.
annots_objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",                                                    # 1
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 200 200] >>",                     # 2
    b"<< /Type /Page /Parent 2 0 R /Resources << >> /Annots 4 0 R >>",                       # 3
    b"[5 0 R]",                                                                              # 4
    b"<< /Type /Annot /Subtype /Square /Rect [10 10 50 50] /P 3 0 R >>",                     # 5
]
open(path.replace("form.pdf", "annots.pdf"), "wb").write(pdf(annots_objs))

# fields.pdf: one of each kind of value an FDF file can carry, and an empty
# signature field to sign.
note = b"stream text"
fields_objs = [
    b"<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>",                                    # 1
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] >>",                     # 2
    b"<< /Type /Page /Parent 2 0 R /Resources << >> /Annots [5 0 R 6 0 R 7 0 R 8 0 R 9 0 R 10 0 R 11 0 R 13 0 R] >>",  # 3
    b"<< /Fields [5 0 R 6 0 R 7 0 R 8 0 R 9 0 R 10 0 R 11 0 R 12 0 R] "
    b"/DR << /Font << /Helv << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> /DA (/Helv 10 Tf 0 g) >>",  # 4
    b"<< /FT /Tx /T (name) /V (a \\(b\\) \\\\ c) /RV (<body>old</body>) /Type /Annot /Subtype /Widget /Rect [10 270 150 285] /P 3 0 R >>",  # 5
    b"<< /FT /Tx /T (note) /V 14 0 R /Type /Annot /Subtype /Widget /Rect [10 250 150 265] /P 3 0 R >>",  # 6
    b"<< /FT /Ch /Ff 2097152 /T (list) /Opt [(one) (two) (three)] /V [(one) (three)] /I [0 2] /Type /Annot /Subtype /Widget /Rect [10 200 150 245] /P 3 0 R >>",  # 7
    b"<< /FT /Btn /T (agree) /V /Yes /AS /Yes /Type /Annot /Subtype /Widget /Rect [10 180 20 190] /P 3 0 R "
    b"/AP << /N << /Yes 15 0 R /Off 15 0 R >> >> >>",                                          # 8
    b"<< /FT /Tx /Ff 4 /T (secret) /V (not exported) /Type /Annot /Subtype /Widget /Rect [10 160 150 175] /P 3 0 R >>",  # 9
    b"<< /FT /Btn /Ff 65536 /T (push) /V /X /Type /Annot /Subtype /Widget /Rect [10 140 50 155] /P 3 0 R >>",  # 10
    b"<< /FT /Sig /T (sign here) /Type /Annot /Subtype /Widget /F 4 /Rect [10 60 210 120] /P 3 0 R >>",  # 11
    b"<< /FT /Sig /T (split) /Kids [13 0 R] >>",                                              # 12
    b"<< /Parent 12 0 R /Type /Annot /Subtype /Widget /Rect [10 10 110 50] /P 3 0 R >>",       # 13
    b"<< /Length %d >>\nstream\n" % len(note) + note + b"\nendstream",                        # 14
    ap,                                                                                      # 15
]
open(path.replace("form.pdf", "fields.pdf"), "wb").write(pdf(fields_objs))
