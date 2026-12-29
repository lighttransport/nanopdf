#!/usr/bin/env python3
"""Write tests/fixtures/attachments/attachments.pdf for nanopdf_c11_attachments.

/Names /EmbeddedFiles is a two-level name tree (root -> Kids [leaf1 leaf2];
leaf2 also lists the root in its Kids, a cycle the reader must ignore).
  leaf1: "a.txt"  FlateDecode text, /Params Size + MD5 CheckSum + dates,
         /Subtype /text#2Fplain, UTF-16BE /Desc
         "b.bin"  raw bytes 0..255, /UF in UTF-16BE ("日本.bin"),
         /AFRelationship /Data
  leaf2: "c.lnk"  file specification without /EF (reference only)
"""
import hashlib, sys, zlib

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

def stream(d, data):
    return b"<< " + d + b" /Length %d >>\nstream\n" % len(data) + data + b"\nendstream"

def utf16(s):
    return b"<FEFF" + s.encode("utf-16-be").hex().upper().encode() + b">"

text = b"hello attachment\n" * 3
bin_data = bytes(range(256))
md5 = hashlib.md5(text).hexdigest().upper().encode()
objs = [
    b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 5 0 R >> >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R /Annots [14 0 R 15 0 R] >>",
    stream(b"", b""),
    b"<< /Kids [6 0 R 7 0 R] >>",                                  # 5 root
    b"<< /Limits [(a.txt) (b.bin)] /Names [(a.txt) 8 0 R (b.bin) 9 0 R] >>",  # 6
    b"<< /Limits [(c.lnk) (c.lnk)] /Kids [5 0 R] >>",              # 7 cycle
    b"<< /Type /Filespec /F (a.txt) /UF (a.txt) /Desc " + utf16("Grüße") +
    b" /EF << /F 10 0 R >> >>",                                    # 8
    b"<< /Type /Filespec /F (b.bin) /UF " + utf16("日本.bin") +
    b" /AFRelationship /Data /EF << /UF 11 0 R >> >>",              # 9
    stream(b"/Type /EmbeddedFile /Subtype /text#2Fplain /Filter /FlateDecode "
           b"/Params << /Size %d /CheckSum <%s> /CreationDate (D:20240102030405Z) "
           b"/ModDate (D:20250607080910Z) >>" % (len(text), md5), zlib.compress(text)),  # 10
    stream(b"/Type /EmbeddedFile", bin_data),                     # 11
    b"<< /Type /Filespec /F (c.lnk) >>",                          # 12
]
# leaf2 carries the third entry next to its cyclic Kids
objs[6] = b"<< /Limits [(c.lnk) (c.lnk)] /Names [(c.lnk) 12 0 R] >>"
objs[4] = b"<< /Kids [6 0 R 7 0 R 13 0 R] >>"
objs.append(b"<< /Kids [5 0 R] >>")                               # 13: cycle back to root
objs.append(b"<< /Type /Annot /Subtype /FileAttachment /Rect [0 0 10 10] "
            b"/FS << /Type /Filespec /F (only.txt) /EF << /F 10 0 R >> >> >>")
objs.append(b"<< /Type /Annot /Subtype /Text /Rect [10 10 20 20] /FS 8 0 R >>")
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/attachments/attachments.pdf"
open(path, "wb").write(pdf(objs))
