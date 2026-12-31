#!/usr/bin/env python3
"""Write tests/fixtures/report/report.pdf for the MCP text tools (tests/mcp).

A made-up report of three pages, with the same line at the top of each:
  1 a heading and a paragraph about tides
  2 a ruled table of 4 rows and 3 columns
  3 a paragraph with the word "lighthouse", which is nowhere else
"""
import os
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
    out += b"trailer\n<< /Size %d /Root 1 0 R /Info 9 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
    return bytes(out)


def text(x, y, size, s):
    return "BT /F1 %g Tf %g %g Td (%s) Tj ET\n" % (size, x, y, s)


def lines(x, y, rows):
    return "".join(text(x, y - 14 * i, 11, s) for i, s in enumerate(rows))


top = text(72, 800, 9, "Harbour report")
first = top + text(72, 700, 18, "Tides in the harbour") + lines(72, 670, [
    "The water in the harbour rises and falls twice a day. This page is made up",
    "for tests: it has a heading, and a paragraph of a few lines that a reader",
    "would take as one block of text."])
rows = [("Month", "High", "Low"), ("April", "412", "96"), ("May", "398", "101"), ("June", "405", "88")]
second = top + text(72, 700, 18, "Water levels")
for r, row in enumerate(rows):
    for c, cell in enumerate(row):
        second += "%d %d 120 24 re S\n" % (72 + 120 * c, 640 - 24 * r) + text(80 + 120 * c, 648 - 24 * r, 11, cell)
third = top + text(72, 700, 18, "Lights") + lines(72, 670, [
    "The old lighthouse at the end of the pier was painted last summer and shows",
    "a white light every ten seconds."])


def stream(s):
    return b"<< /Length %d >>\nstream\n" % len(s) + s.encode() + b"endstream"


page = b"<< /Type /Page /Parent 2 0 R /Contents %d 0 R >>"
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 /MediaBox [0 0 595 842]\n"
    b"   /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica\n"
    b"   /Encoding /WinAnsiEncoding >> >> >> >>",
    page % 6, page % 7, page % 8,
    stream(first), stream(second), stream(third),
    b"<< /Title (Harbour report) >>",
]
path = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/report/report.pdf"
os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
with open(path, "wb") as f:
    f.write(pdf(objs))
