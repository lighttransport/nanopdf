#!/usr/bin/env python3
"""Write tests/fixtures/encryption/signature-details-r6.pdf: signature fields whose texts are
readable only once decrypted, encrypted by qpdf with an empty user password. The signatures
themselves are zeros. See examples/wasm/test/signature-details.test.js. Test-only, fixed IVs."""
import os
import subprocess
import tempfile

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures",
                   "encryption", "signature-details-r6.pdf")


def utf16(s):
    return b"<" + (b"\xfe\xff" + s.encode("utf-16-be")).hex().encode() + b">"


def signature(start, texts):
    return (b"<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached /ByteRange [0 %d 300 9]"
            b" /Contents <" % start + b"00" * 40 + b"> " + texts + b" >>")


def field(name, rest=b""):
    return (b"<< /Type /Annot /Subtype /Widget /FT /Sig /T " + name + b" /Rect [0 0 0 0] /P 3 0 R" +
            rest + b" >>")


objs = [
    b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /SigFlags 3 /Fields [4 0 R 5 0 R 6 0 R 7 0 R] >> >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R 5 0 R 6 0 R 7 0 R] >>",
    field(utf16("空欄")),
    field(b"(Second)", b" /V 8 0 R"),
    field(b"(Third)", b" /V " + signature(200, b"/Reason (Inside the field) /M (D:20260102030405Z)")),
    field(b"(Empty)"),
    signature(100, b"/Name " + utf16("山田 太郎") + b" /Reason " + utf16("承認") + b" /Location 9 0 R"
              b" /ContactInfo (a@example.com) /M (D:20260626120000+09'00') /Reference [<< /Type /SigRef"
              b" /TransformMethod /FieldMDP /TransformParams << /Type /TransformParams /V /1.2"
              b" /Action /Include /Fields [(Total) " + utf16("合計") + b"] >> >>]"),
    b"(Tokyo)",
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
