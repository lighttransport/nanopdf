#!/usr/bin/env python3
"""Generate tests/fixtures/encryption/*.pdf: one page, encrypted by qpdf with
every scheme of the standard security handler and an empty user password
(owner-r*.pdf: only the owner password is empty). form-*.pdf is the form of
tests/fixtures/forms/fields.pdf, for editing. Test-only, fixed IVs."""
import os
import subprocess
import sys

out = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/encryption"
os.makedirs(out, exist_ok=True)
pixels = bytes((x // 4 + y // 4) % 3 for y in range(16) for x in range(16))
content = b"0 0 1 rg 10 10 30 30 re f q 80 0 0 80 60 10 cm /Im0 Do Q"
xmp = b"<x:xmpmeta xmlns:x='adobe:ns:meta/'/>"


def stream(d, data):
    return b"<<%s/Length %d>>stream\n%s\nendstream" % (d, len(data), data)


objs = [
    b"<</Type/Catalog/Pages 2 0 R/Metadata 7 0 R>>",
    b"<</Type/Pages/Kids[3 0 R]/Count 1>>",
    b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 150 100]/Contents 4 0 R"
    b"/Resources<</XObject<</Im0 5 0 R>>>>>>",
    stream(b"", content),
    # the palette is a string, so its colors depend on string decryption
    stream(b"/Type/XObject/Subtype/Image/Width 16/Height 16/BitsPerComponent 8"
           b"/ColorSpace[/Indexed/DeviceRGB 2<FF000000FF00FFFF00>]", pixels),
    b"<</Title(Encrypted title)>>",
    stream(b"/Type/Metadata/Subtype/XML", xmp),
]
pdf = b"%PDF-1.7\n"
offsets = []
for i, body in enumerate(objs, 1):
    offsets.append(len(pdf))
    pdf += b"%d 0 obj\n%s\nendobj\n" % (i, body)
xref = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
pdf += b"".join(b"%010d 00000 n \n" % o for o in offsets)
pdf += b"trailer\n<</Size %d/Root 1 0 R/Info 6 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
plain = os.path.join(out, "plain.pdf")
open(plain, "wb").write(pdf)

CASES = {
    "rc4-40-r2": ["", "own", "40", "--"],
    "rc4-128-r3": ["", "own", "128", "--use-aes=n", "--"],
    "rc4-128-r4": ["", "own", "128", "--use-aes=n", "--force-V4", "--"],
    "aes-128-r4": ["", "own", "128", "--use-aes=y", "--"],
    "aes-128-r4-clear-metadata": ["", "own", "128", "--use-aes=y", "--cleartext-metadata", "--"],
    "aes-256-r5": ["", "own", "256", "--force-R5", "--"],
    "aes-256-r6": ["", "own", "256", "--"],
    "aes-256-r6-clear-metadata": ["", "own", "256", "--cleartext-metadata", "--"],
    "owner-r6": ["usr", "", "256", "--allow-insecure", "--"],
    "locked-r6": ["usr", "own", "256", "--"],
    "locked-rc4-40-r2": ["usr", "own", "40", "--"],
    "locked-rc4-128-r3": ["usr", "own", "128", "--use-aes=n", "--"],
    "locked-aes-128-r4": ["usr", "own", "128", "--use-aes=y", "--"],
    "locked-aes-256-r5": ["usr", "own", "256", "--force-R5", "--"],
    # "caf\u00e9\u20ac": PDFDocEncoding up to revision 4, then UTF-8
    "accents-aes-128-r4": [b"caf\xe9\xa0", "own", "128", "--use-aes=y", "--"],
    "accents-r6": ["caf\u00e9\u20ac".encode(), "own", "256", "--"],
}
for name, enc in CASES.items():
    for objstm in (("", "disable"), ("-objstm", "generate")):
        if objstm[0] and name not in ("aes-128-r4", "aes-256-r6"):
            continue
        subprocess.run(["qpdf", "--allow-weak-crypto", "--password-mode=bytes", "--static-id", "--static-aes-iv",
                        "--object-streams=" + objstm[1], "--encrypt", *enc, plain,
                        os.path.join(out, name + objstm[0] + ".pdf")], check=True)

form = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../tests/fixtures/forms/fields.pdf")
for name, enc, objstm in (("rc4-40-r2", ["40"], "disable"), ("rc4-128-r3", ["128", "--use-aes=n"], "disable"),
                          ("aes-128-r4", ["128", "--use-aes=y", "--cleartext-metadata"], "generate"),
                          ("aes-256-r6", ["256"], "generate")):
    subprocess.run(["qpdf", "--allow-weak-crypto", "--static-id", "--static-aes-iv", "--object-streams=" + objstm,
                    "--encrypt", "usr", "own", *enc, "--", form, os.path.join(out, "form-" + name + ".pdf")], check=True)
