#!/usr/bin/env python3
"""Write tests/fixtures/encryption/outline-r6.pdf: an outline whose items lead to pages in
every way there is, encrypted by qpdf with an empty user password, so titles and names are
readable only once decrypted. outline-loop.pdf is a damaged one, not encrypted, in which
the last item leads back to the first. See tests/c/test_nanopdf_outline.c. Test-only, fixed IVs."""
import os
import subprocess
import tempfile

DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures",
                   "encryption")
PAGES = 4


def utf16(s):
    return b"<" + (b"\xfe\xff" + s.encode("utf-16-be")).hex().encode() + b">"


# (depth, title, the rest). Page n is object 10 + n.
ITEMS = [
    (0, b"(Direct)", b"/Dest [11 0 R /Fit] /F 2"),
    (1, utf16("日本語の題名"), b"/A << /S /GoTo /D [12 0 R /XYZ 0 700 0] >> /F 1 /C [1 0 .5]"),
    (2, b"(Action elsewhere)", b"/A 5 0 R"),
    (1, b"6 0 R", b"/Dest (chapter) /Count -1"),
    (2, b"(UTF-16 name)", b"/A << /S /GoTo /D " + utf16("第二章") + b" >>"),
    (0, b"(Old name)", b"/Dest /old"),
    (0, b"(Page number)", b"/Dest [3 /Fit]"),
    (0, b"(Address)", b"/A << /S /URI /URI (https://example.com/?a=1) >>"),
    (0, b"(Other file)", b"/A << /S /GoToR /F << /Type /Filespec /F (b.pdf) /UF " + utf16("資料.pdf") +
     b" >> /D [2 /Fit] >>"),
    (0, b"(Unknown name)", b"/Dest (nowhere)"),
    (0, b"(Nothing)", b""),
]
FIRST = 20
objs = {
    1: b"<< /Type /Catalog /Pages 2 0 R /Outlines 3 0 R /Names 9 0 R"
       b" /Dests << /old [13 0 R /Fit] >> >>",
    2: b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % (10 + i) for i in range(PAGES)) +
       b"] /Count %d /MediaBox [0 0 200 200] >>" % PAGES,
    4: b"<< /Names [(chapter) 7 0 R " + utf16("第一章") + b" [10 0 R /Fit] " + utf16("第二章") +
       b" << /D [13 0 R /Fit] >>] >>",
    5: b"<< /S /GoTo /D 8 0 R >>",
    6: b"(Title elsewhere)",
    7: b"<< /D [12 0 R /Fit] >>",
    8: b"[13 0 R /Fit]",
    9: b"<< /Dests 4 0 R >>",
}
for i in range(PAGES):
    objs[10 + i] = b"<< /Type /Page /Parent 2 0 R >>"
tops = [i for i, item in enumerate(ITEMS) if item[0] == 0]
objs[3] = b"<< /Type /Outlines /First %d 0 R /Last %d 0 R >>" % (FIRST + tops[0], FIRST + tops[-1])
for i, (depth, title, rest) in enumerate(ITEMS):
    links, below = b"", []
    for j in range(i + 1, len(ITEMS)):
        if ITEMS[j][0] <= depth:
            if ITEMS[j][0] == depth:
                links += b" /Next %d 0 R" % (FIRST + j)
            break
        if ITEMS[j][0] == depth + 1:
            below.append(j)
    if below:
        links += b" /First %d 0 R /Last %d 0 R" % (FIRST + below[0], FIRST + below[-1])
    objs[FIRST + i] = b"<< /Title " + title + b" " + rest + links + b" >>"



def write(path):
    data, offsets = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n", {}
    for n in sorted(objs):
        offsets[n] = len(data)
        data += b"%d 0 obj\n" % n + objs[n] + b"\nendobj\n"
    start, size = len(data), max(objs) + 1
    data += b"xref\n0 %d\n" % size
    for n in range(size):
        data += b"%010d 00000 n \n" % offsets[n] if n in offsets else b"0000000000 65535 f \n"
    data += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, start)
    open(path, "wb").write(data)


with tempfile.TemporaryDirectory() as d:
    plain = os.path.join(d, "plain.pdf")
    write(plain)
    subprocess.run(["qpdf", "--static-id", "--static-aes-iv", "--object-streams=disable", "--encrypt",
                    "", "own", "256", "--", plain, os.path.join(DIR, "outline-r6.pdf")], check=True)
last = FIRST + len(ITEMS) - 1
objs[last] = objs[last][:-2] + b"/Next %d 0 R >>" % FIRST
write(os.path.join(DIR, "outline-loop.pdf"))
