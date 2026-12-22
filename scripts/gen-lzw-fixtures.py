#!/usr/bin/env python3
"""Write tests/fixtures/lzw/* for nanopdf_c11_lzw.

  early1.lzw      /EarlyChange 1 (the PDF default): 16 KiB of 8-symbol noise
                  (long enough for table clears) then 16 KiB of text-like bytes
  early0.lzw      the same data with /EarlyChange 0
  png_up.lzw      PNG Up predictor rows (Columns 64, Colors 1, BPC 8), early 1
  tiff2.lzw       TIFF predictor 2 rows (Columns 64, Colors 3, BPC 8), early 1
  *.raw           the expected decoded bytes

The encoder below is checked bit-for-bit against libtiff (through Pillow,
whose TIFF LZW is the early-change variant) before anything is written.
Requires Pillow only for that check.
"""
import io, os, random, sys

def lzw_encode(data, early):
    """PDF/TIFF LZW. The decoder adds each table entry one code late, so the
    encoder widens when next_code - 1 + early reaches 1 << width, and (like
    libtiff) clears the table once next_code - 1 + early reaches 4094."""
    out, acc, nbits = bytearray(), 0, 0
    def put(code, width):
        nonlocal acc, nbits
        acc = (acc << width) | code
        nbits += width
        while nbits >= 8:
            nbits -= 8
            out.append((acc >> nbits) & 0xFF)
    def grow(next_code, width):
        next_code += 1
        if next_code - 1 + early >= 4094:
            return None, width
        if next_code - 1 + early >= (1 << width) and width < 12:
            width += 1
        return next_code, width
    table = {bytes([i]): i for i in range(256)}
    next_code, width = 258, 9
    put(256, width)
    w = b""
    for b in data:
        wc = w + bytes([b])
        if wc in table:
            w = wc
            continue
        put(table[w], width)
        table[wc] = next_code
        next_code, width = grow(next_code, width)
        if next_code is None:  # table full: clear
            put(256, width)
            table = {bytes([i]): i for i in range(256)}
            next_code, width = 258, 9
        w = bytes([b])
    if w:
        put(table[w], width)
        nc, width = grow(next_code, width)
    put(257, width)
    if nbits:
        out.append((acc << (8 - nbits)) & 0xFF)
    return bytes(out)

def lzw_decode_ref(data, early):
    """Independent reference decoder (used only to self-check the encoder)."""
    pos = acc = nbits = 0
    def get(width):
        nonlocal pos, acc, nbits
        while nbits < width:
            if pos >= len(data):
                return None
            acc = (acc << 8) | data[pos]; pos += 1; nbits += 8
        nbits -= width
        return (acc >> nbits) & ((1 << width) - 1)
    table = [bytes([i]) for i in range(256)] + [b"", b""]
    width, prev, out = 9, None, bytearray()
    while True:
        c = get(width)
        if c is None or c == 257:
            return bytes(out)
        if c == 256:
            table = table[:258]; width = 9; prev = None
            continue
        if c < len(table):
            s = table[c]
        else:
            s = prev + prev[:1]
        out += s
        if prev is not None:
            table.append(prev + s[:1])
            if len(table) + early >= (1 << width) and width < 12:
                width += 1
        prev = s

def libtiff_lzw(raw, w, h):
    from PIL import Image
    buf = io.BytesIO()
    Image.frombytes("L", (w, h), raw).save(buf, "TIFF", compression="tiff_lzw", rowsperstrip=h)
    buf.seek(0)
    im = Image.open(buf)
    off, cnt = im.tag_v2[273][0], im.tag_v2[279][0]
    return buf.getvalue()[off:off + cnt]

random.seed(7)
words = [b"stream", b"endobj", b"0 0 1 rg", b"BT", b"ET", b"Tj", b"(Hello)", b"\n", b" "]
text = bytearray()
while len(text) < 16384:
    text += random.choice(words)
text = bytes(text[:16384])

# Self-check the encoder against libtiff, and the reference decoder against both.
noise = bytes(random.choice(b"abcdefgh") for _ in range(256 * 64))
for sample, (w, h) in ((noise, (256, 64)), (text, (256, 64))):
    ref = libtiff_lzw(sample, w, h)
    mine = lzw_encode(sample, 1)
    assert mine == ref, "encoder differs from libtiff"
    assert lzw_decode_ref(ref, 1) == sample
for early in (0, 1):
    assert lzw_decode_ref(lzw_encode(text, early), early) == text

def png_up(rows, stride):
    out, prev = bytearray(), bytes(stride)
    for r in rows:
        out.append(2)
        out += bytes((r[i] - prev[i]) & 0xFF for i in range(stride))
        prev = r
    return bytes(out)

def tiff2(rows, colors):
    out = bytearray()
    for r in rows:
        out += r[:colors]
        out += bytes((r[i] - r[i - colors]) & 0xFF for i in range(colors, len(r)))
    return bytes(out)

grad1 = [bytes(((x * 3 + y * 5) & 0xFF) for x in range(64)) for y in range(32)]
grad3 = [bytes(((x * 7 + y + c * 40) & 0xFF) for x in range(64) for c in range(3)) for y in range(16)]

d = sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/lzw"
os.makedirs(d, exist_ok=True)
def put(name, enc, raw):
    open(os.path.join(d, name + ".lzw"), "wb").write(enc)
    open(os.path.join(d, name + ".raw"), "wb").write(raw)
mixed = noise + text  # noise overflows the table, so both include clears
assert lzw_decode_ref(lzw_encode(mixed, 0), 0) == mixed
put("early1", lzw_encode(mixed, 1), mixed)
put("early0", lzw_encode(mixed, 0), mixed)
put("png_up", lzw_encode(png_up(grad1, 64), 1), b"".join(grad1))
put("tiff2", lzw_encode(tiff2(grad3, 3), 1), b"".join(grad3))
