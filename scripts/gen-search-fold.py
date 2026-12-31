#!/usr/bin/env python3
"""Write src/search-fold.inc: the characters that text search takes as another one.
Usage: gen-search-fold.py > src/search-fold.inc"""
import unicodedata

SAME = {0xA0: 0x20, 0x3000: 0x20, 0x2010: 0x2D, 0x2011: 0x2D, 0x2018: 0x27, 0x2019: 0x27,
        0x201C: 0x22, 0x201D: 0x22}
# CJK compatibility characters and radicals; full and half width forms.
for lo, hi in ((0x2E80, 0x2FE0), (0xF900, 0xFB00), (0xFF01, 0xFFEF), (0x2F800, 0x2FA20)):
    for c in range(lo, hi):
        to = unicodedata.normalize("NFKC", chr(c))
        if len(to) == 1 and ord(to) != c:
            SAME[c] = ord(to)
LOWER = {c: ord(chr(c).lower()) for c in range(0x2000)
         if len(chr(c).lower()) == 1 and chr(c).lower() != chr(c)}

print("// Written by scripts/gen-search-fold.py: do not edit.")
for name, table in (("kSearchSame", SAME), ("kSearchLower", LOWER)):
    print("static const uint32_t %s[][2] = {" % name)
    items = ["{0x%x, 0x%x}," % item for item in sorted(table.items())]
    for i in range(0, len(items), 6):
        print("    " + " ".join(items[i:i + 6]))
    print("};")
