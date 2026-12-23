#!/usr/bin/env python3
"""Write npdf/internal/npdf-japan1.h: the characters of the Adobe-Japan1 collection, for
fonts that number their glyphs that way and do not say which characters they show.
Usage: gen-japan1-table.py Adobe-Japan1-UCS2 > npdf/internal/npdf-japan1.h
The input is Adobe's CMap resource of that name (BSD-3-Clause), for example
/usr/share/poppler/cMap/Adobe-Japan1/Adobe-Japan1-UCS2 from the package poppler-data."""
import re
import sys

text = open(sys.argv[1]).read()
notice = [l[len("%%Copyright:"):].rstrip() for l in text.splitlines() if l.startswith("%%Copyright:")]
version = re.search(r"%%Version: (\S+)", text)[1]


def u(h):
    return bytes.fromhex(h).decode("utf-16-be")


chars = {}
for block in re.findall(r"beginbfchar(.*?)endbfchar", text, re.S):
    for a, b in re.findall(r"<(\w+)>\s*<(\w+)>", block):
        chars[int(a, 16)] = u(b)
for block in re.findall(r"beginbfrange(.*?)endbfrange", text, re.S):
    for line in block.strip().splitlines():
        lo, hi, to = re.match(r"\s*<(\w+)>\s*<(\w+)>\s*(.*)", line).groups()
        lo, hi = int(lo, 16), int(hi, 16)
        if to.startswith("["):
            for i, b in enumerate(re.findall(r"<(\w+)>", to)):
                chars[lo + i] = u(b)
        else:
            s = u(to.strip()[1:-1])
            for i in range(hi - lo + 1):
                chars[lo + i] = s[:-1] + chr(ord(s[-1]) + i)

# Which variant of a character is shown is of no use in text.
def plain(s):
    return "".join(c for c in s if not (0xFE00 <= ord(c) <= 0xFE0F or 0xE0100 <= ord(c) <= 0xE01EF))


count = max(chars) + 1
values, texts, places = [], [], {}
for cid in range(count):
    s = plain(chars.get(cid, "\ufffd"))
    if len(s) == 1 and ord(s) < 0x10000:
        values.append(ord(s))
        continue
    if s not in places:
        places[s] = len(texts)
        texts.append(s)
    values.append(0xD800 + places[s])
assert len(texts) <= 0x800 and all(0 < len(s.encode()) < 64 for s in texts)
pool, starts = b"", []
for s in texts:
    starts.append(len(pool))
    pool += s.encode() + b"\0"
assert len(pool) < 0x10000


def table(kind, name, values, fmt, per):
    print(f"static const {kind} {name}[{len(values)}] = {{")
    for i in range(0, len(values), per):
        print("    " + ", ".join(fmt % v for v in values[i:i + per]) + ",")
    print("};\n")


print("/* Written by scripts/gen-japan1-table.py from Adobe-Japan1-UCS2 " + version + ": do not edit.\n *")
for line in notice:
    print((" *" + line).rstrip() if not line.strip().startswith("---") else " *")
print(" */\n#ifndef NPDF_JAPAN1_H_\n#define NPDF_JAPAN1_H_\n#include <stdint.h>\n")
print("/* The character of each CID. 0xd800 + n: text n of kJapan1Text, from kJapan1Start[n]. */")
table("uint16_t", "kJapan1", values, "0x%04x", 12)
table("uint16_t", "kJapan1Start", starts, "%d", 14)
print("/* UTF-8, each ending in 0. */")
table("uint8_t", "kJapan1Text", list(pool), "%d", 20)
print("#endif")
