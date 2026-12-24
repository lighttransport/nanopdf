#!/usr/bin/env python3
"""Write npdf/internal/npdf-cmap-data.h: the predefined encodings of composite fonts (PDF
32000-1, 9.7.5.2) and the characters of the glyph collections that they number.
Usage: gen-cmap-tables.py DIR > npdf/internal/npdf-cmap-data.h
DIR has Adobe's CMap resources (BSD-3-Clause), for example /usr/share/poppler/cMap from the
package poppler-data. npdf/internal/npdf-cmap.c explains the format."""
import os
import re
import sys
import zlib

root = sys.argv[1]
COLLECTIONS = [
    ("Japan1", "83pv-RKSJ-H 90ms-RKSJ-H 90ms-RKSJ-V 90msp-RKSJ-H 90msp-RKSJ-V 90pv-RKSJ-H "
     "Add-RKSJ-H Add-RKSJ-V EUC-H EUC-V Ext-RKSJ-H Ext-RKSJ-V H V UniJIS-UTF16-H UniJIS-UTF16-V "
     "UniJIS-UCS2-H UniJIS-UCS2-V UniJIS-UCS2-HW-H UniJIS-UCS2-HW-V UniJIS2004-UTF16-H "
     "UniJIS2004-UTF16-V"),
    ("GB1", "GB-EUC-H GB-EUC-V GBpc-EUC-H GBpc-EUC-V GBK-EUC-H GBK-EUC-V GBKp-EUC-H GBKp-EUC-V "
     "GBK2K-H GBK2K-V UniGB-UTF16-H UniGB-UTF16-V UniGB-UCS2-H UniGB-UCS2-V"),
    ("CNS1", "B5pc-H B5pc-V ETen-B5-H ETen-B5-V ETenms-B5-H ETenms-B5-V HKscs-B5-H HKscs-B5-V "
     "CNS-EUC-H CNS-EUC-V UniCNS-UTF16-H UniCNS-UTF16-V UniCNS-UCS2-H UniCNS-UCS2-V"),
    ("Korea1", "KSC-EUC-H KSC-EUC-V KSCms-UHC-H KSCms-UHC-V KSCms-UHC-HW-H KSCms-UHC-HW-V "
     "KSCpc-EUC-H UniKS-UTF16-H UniKS-UTF16-V UniKS-UCS2-H UniKS-UCS2-V"),
    ("KR", ""),
]


def u(h):
    return bytes.fromhex(h).decode("utf-16-be", "surrogatepass")


def read(collection, name):
    return open(os.path.join(root, "Adobe-" + collection, name), encoding="latin-1").read()


def load(collection, name):
    """({(length, code): cid}, code spaces) with what `usecmap` adds."""
    text = read(collection, name)
    use = re.search(r"/(\S+)\s+usecmap", text)
    codes, spaces = load(collection, use[1]) if use else ({}, [])
    for block in re.findall(r"begincodespacerange(.*?)endcodespacerange", text, re.S):
        spaces = spaces + [(len(a) // 2, int(a, 16), int(b, 16))
                           for a, b in re.findall(r"<(\w+)>\s*<(\w+)>", block)]
    for block in re.findall(r"begincidrange(.*?)endcidrange", text, re.S):
        for a, b, cid in re.findall(r"<(\w+)>\s*<(\w+)>\s*(\d+)", block):
            for i in range(int(b, 16) - int(a, 16) + 1):
                codes[len(a) // 2, int(a, 16) + i] = int(cid) + i
    for block in re.findall(r"begincidchar(.*?)endcidchar", text, re.S):
        for a, cid in re.findall(r"<(\w+)>\s*(\d+)", block):
            codes[len(a) // 2, int(a, 16)] = int(cid)
    return codes, list(dict.fromkeys(spaces))


def number(n):
    out = b""
    while n > 127:
        out += bytes([n & 127 | 128])
        n >>= 7
    return out + bytes([n])


def pack(codes, base):
    """What `codes` has other than `base`, as ranges."""
    diff = {k: v for k, v in codes.items() if base.get(k, 0) != v}
    diff.update({k: 0 for k, v in base.items() if v and k not in codes})
    ranges = []
    for (length, code), cid in sorted(diff.items()):
        if ranges and ranges[-1][0] == length and ranges[-1][2] + 1 == code and code & 255 and (
                cid == ranges[-1][3] + code - ranges[-1][1] and cid and ranges[-1][3]):
            ranges[-1][2] = code
        else:
            ranges.append([length, code, code, cid])
    out, last_length, end, next_cid = b"", 0, 0, 0
    for length, lo, hi, cid in ranges:
        if length != last_length:
            end = 0
        d = cid - next_cid
        out += number((hi - lo) << 3 | length) + number(lo - end) + number(d << 1 if d >= 0 else (-d << 1) - 1)
        last_length, end, next_cid = length, hi + 1, cid + hi - lo + 1
    return out, len(ranges)


def characters(collection):
    text = read(collection, "Adobe-" + collection + "-UCS2")
    chars = {}
    for block in re.findall(r"beginbfchar(.*?)endbfchar", text, re.S):
        for a, b in re.findall(r"<(\w+)>\s*<(\w+)>", block):
            chars[int(a, 16)] = u(b)
    for block in re.findall(r"beginbfrange(.*?)endbfrange", text, re.S):
        for a, b, to in re.findall(r"<(\w+)>\s*<(\w+)>\s*(<\w+>|\[.*?\])", block, re.S):
            lo, hi = int(a, 16), int(b, 16)
            if to.startswith("["):
                for i, c in enumerate(re.findall(r"<(\w+)>", to)):
                    chars[lo + i] = u(c)
            else:
                s = u(to[1:-1])
                for i in range(hi - lo + 1):
                    chars[lo + i] = s[:-1] + chr(ord(s[-1]) + i)
    values, texts = [], []
    for cid in range(max(chars) + 1):
        # Which variant of a character is shown is of no use in text.
        s = "".join(c for c in chars.get(cid, "\ufffd")
                    if not (0xFE00 <= ord(c) <= 0xFE0F or 0xE0100 <= ord(c) <= 0xE01EF)) or "\ufffd"
        if len(s) == 1 and ord(s) < 0x10000:
            values.append(ord(s))
        else:
            if s not in texts:
                texts.append(s)
            values.append(0xD800 + texts.index(s))
    pool, starts = b"", []
    for s in texts:
        starts.append(len(pool))
        pool += s.encode() + b"\0"
        assert len(s.encode()) < 64
    assert len(texts) <= 0x800 and len(pool) < 0x10000
    steps = [(v - p) & 0xFFFF for p, v in zip([0] + values, values)]
    out = b"".join(n.to_bytes(2, "little") for n in (len(values), len(texts)))
    out += bytes(v & 255 for v in steps) + bytes(v >> 8 for v in steps)
    out += b"".join(s.to_bytes(2, "little") for s in starts) + pool
    return out, len(values)


def table(name, data):
    print(f"static const uint8_t {name}[{len(data)}] = {{")
    for i in range(0, len(data), 26):
        print("    " + ",".join("%d" % v for v in data[i:i + 26]) + ",")
    print("};")


blob, encodings, spaces, sets, notices = b"", [], [], [], []
for at, (collection, names) in enumerate(COLLECTIONS):
    done = []
    for name in names.split():
        codes, space = load(collection, name)
        # The one that it differs from the least.
        best, base = min(((pack(codes, c), i) for i, c in [(-1, {})] + done),
                         key=lambda x: (len(x[0][0]), x[1]))
        packed = zlib.compress(best[0], 9)
        encodings.append((name, at, base, len(blob), len(packed), len(best[0]), best[1], len(spaces), len(space)))
        done.append((len(encodings) - 1, codes))
        spaces += space
        blob += packed
    data, count = characters(collection)
    packed = zlib.compress(data, 9)
    sets.append((collection, len(blob), len(packed), len(data)))
    blob += packed
    for line in read(collection, "Adobe-" + collection + "-UCS2").splitlines():
        if line.startswith("%%Copyright:") and line not in notices:
            notices.append(line)

print("/* Written by scripts/gen-cmap-tables.py: do not edit.\n *")
for line in notices:
    line = line[len("%%Copyright:"):].rstrip()
    print((" *" + line).rstrip() if not line.strip().startswith("---") else " *")
print(" */\n#ifndef NPDF_CMAP_DATA_H_\n#define NPDF_CMAP_DATA_H_\n#include <stdint.h>\n")
print("""typedef struct {
  char name[20];
  uint8_t collection;
  int8_t base; /* the encoding that it changes, or -1 */
  uint8_t space, spaces;
  uint32_t at, size, full, ranges;
} npdf_cmap_entry;
typedef struct {
  char name[8];
  uint32_t at, size, full;
} npdf_collection_entry;
""")
print(f"static const npdf_cmap_entry kCmaps[{len(encodings)}] = {{")
for name, at, base, off, size, full, ranges, space, count in encodings:
    print(f'    {{"{name}", {at}, {base}, {space}, {count}, {off}, {size}, {full}, {ranges}}},')
print("};")
print(f"static const npdf_collection_entry kCollections[{len(sets)}] = {{")
for name, off, size, full in sets:
    print(f'    {{"{name}", {off}, {size}, {full}}},')
print("};")
print("/* Length in bytes, first and last code. */")
print(f"static const uint32_t kCmapSpaces[{len(spaces)}][3] = {{")
for s in spaces:
    print("    {%d, 0x%x, 0x%x}," % s)
print("};")
table("kCmapData", blob)
print("#endif")
print(len(blob), "bytes of data", file=sys.stderr)
