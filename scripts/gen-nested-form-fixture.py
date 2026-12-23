#!/usr/bin/env python3
"""Write tests/fixtures/encryption/nested-form-r6.pdf: form fields inside other fields, with
Japanese names and values, encrypted by qpdf with an empty user password. The signature is
zeros. See examples/wasm/test/form-fields.test.js. Test-only, fixed IVs."""
import os
import subprocess
import tempfile

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures",
                   "encryption", "nested-form-r6.pdf")


def utf16(s):
    return b"<" + (b"\xfe\xff" + s.encode("utf-16-be")).hex().encode() + b">"


WIDGET = b" /Type /Annot /Subtype /Widget /Rect "
objs = [
    b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /SigFlags 3 /Fields [5 0 R 10 0 R 11 0 R] /DA (/Helv 10 Tf 0 g)"
    b" /DR << /Font << /Helv << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> >> >>",
    b"<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 300 300] /Resources << >> >>",
    b"<< /Type /Page /Parent 2 0 R /Annots [6 0 R 10 0 R 11 0 R] >>",
    b"<< /Type /Page /Parent 2 0 R /Annots [7 0 R 9 0 R] >>",
    # "applicant": its type and flags count for the fields inside
    b"<< /T " + utf16("申請者") + b" /FT /Tx /Ff 2 /Kids [6 0 R 7 0 R 8 0 R] >>",
    b"<< /Parent 5 0 R /T (name)" + b" /V " + utf16("山田") + WIDGET + b"[10 200 150 220] >>",
    b"<< /Parent 5 0 R /T " + utf16("住所") + b" /Ff 4096 /MaxLen 40 /V (Tokyo) /P 4 0 R" + WIDGET +
    b"[10 100 150 160] >>",
    # A signature with its widget apart, deeper down
    b"<< /Parent 5 0 R /T (approval) /Ff 0 /FT /Sig /V 12 0 R /Kids [9 0 R] >>",
    b"<< /Parent 8 0 R /P 4 0 R" + WIDGET + b"[10 20 110 60] >>",
    b"<< /T (size) /FT /Ch /Ff 131072 /V (l) /Opt [[(s) " + utf16("小") + b"] [(l) " + utf16("大") +
    b"]]" + WIDGET + b"[10 150 100 170] >>",
    b"<< /T (agree) /FT /Btn /V /Off /AS /Off /AP << /N << /Accepted 13 0 R /Off 13 0 R >> >>" + WIDGET +
    b"[10 120 20 130] >>",
    b"<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached /ByteRange [0 100 200 9]"
    b" /Contents <" + b"00" * 40 + b"> /Reason " + utf16("承認") + b" >>",
    b"<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Length 0 >>\nstream\n\nendstream",
]
data, offsets = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n", []
for i, o in enumerate(objs, 1):
    offsets.append(len(data))
    data += b"%d 0 obj\n" % i + o + b"\nendobj\n"
start = len(data)
data += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
data += b"".join(b"%010d 00000 n \n" % o for o in offsets)
data += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, start)
with tempfile.TemporaryDirectory() as d:
    plain = os.path.join(d, "plain.pdf")
    open(plain, "wb").write(data)
    subprocess.run(["qpdf", "--static-id", "--static-aes-iv", "--object-streams=disable", "--encrypt",
                    "", "own", "256", "--", plain, OUT], check=True)
