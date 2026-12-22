#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_inline_type3.pdf.

Inline images, image masks and Type 3 fonts, one subject per page. Checked by
tests/c/test_nanopdf_inline_type3.c, which knows the positions used here.
"""
import os
import zlib

OUT = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures',
                   'visual', 'test_inline_type3.pdf')
objs = []


def add(body):
    objs.append(body if isinstance(body, bytes) else body.encode())
    return len(objs)


def stream(data, extra=''):
    if isinstance(data, str):
        data = data.encode()
    return b'<<%s/Length %d>>stream\n%s\nendstream' % (extra.encode(), len(data), data)


add('<</Type/Catalog/Pages 2 0 R>>')
add('')  # page tree, filled in last
pages = []


def page(content, resources=''):
    c = add(stream(content))
    pages.append(add(f'<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]'
                     f'/Resources<<{resources}>>/Contents {c} 0 R>>'))


def inline(x, y, w, h, keys, data):
    return (b'q %d 0 0 %d %d %d cm BI %s ID ' % (w, h, x, y, keys.encode())
            + data + b'\nEI Q\n')


R, G, B = b'\xff\0\0', b'\0\xff\0', b'\0\0\xff'

# 1: inline images. Green square at the end: the content after them survives.
raw = R + B + b'z EI z'  # these bytes do not end it: the size is known
page(inline(10, 50, 40, 40, '/W 2 /H 2 /CS /RGB /BPC 8', raw[:6] + raw[6:12])
     + inline(60, 50, 40, 40, '/W 2/H 1/CS/RGB/BPC 8/F/Fl', zlib.compress(R + B))
     + inline(110, 50, 40, 40, '/W 2/H 1/CS/RGB/BPC 8/F[/AHx]', b'ff0000 0000ff>')
     + inline(10, 5, 40, 40, '/W 2/H 1/CS[/I/RGB 1<0000FFFF0000>]/BPC 1', b'\x40')
     + inline(60, 5, 40, 40, '/Width 2/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8',
              b'\0\xc8')
     + inline(110, 5, 40, 40, '/W 2/H 1/CS/Named/BPC 8', B + R)
     + b'0 1 0 rg 160 5 30 85 re f', '/ColorSpace<</Named/DeviceRGB>>')

# 2: rows are padded to whole bytes: a left half in 1, 2 and 4 bits
page(inline(10, 30, 40, 40, '/W 10/H 4/CS/G/BPC 1', b'\x07\xc0' * 4)
     + inline(60, 30, 40, 40, '/W 6/H 4/CS/G/BPC 2', b'\x03\xf0' * 4)
     + inline(110, 30, 40, 40, '/W 3/H 4/CS/G/BPC 4', b'\x00\xf0' * 4))

# 3: masks
img = '/Type/XObject/Subtype/Image'
rgb2 = '/Width 2/Height 1/ColorSpace/DeviceRGB/BitsPerComponent 8'
a = add(stream(b'\xf0\xf0', img + '/Width 8/Height 2/ImageMask true'))
b = add(stream(b'\xf0\xf0', img + '/Width 8/Height 2/ImageMask true'
                                  '/BitsPerComponent 1/Decode[1 0]'))
c = add(stream(R + B, img + rgb2 + '/Mask[250 255 0 5 0 5]'))
m = add(stream(b'\x00\xff', img + '/Width 8/Height 2/ImageMask true/BitsPerComponent 1'))
d = add(stream(R + B, img + rgb2 + f'/Mask {m} 0 R'))
page('0 .8 .8 rg 0 0 200 100 re f 1 0 0 rg '
     'q 40 0 0 40 5 30 cm /A Do Q q 40 0 0 40 55 30 cm /B Do Q '
     'q 40 0 0 40 105 30 cm /C Do Q q 40 0 0 40 155 30 cm /D Do Q',
     f'/XObject<</A {a} 0 R/B {b} 0 R/C {c} 0 R/D {d} 0 R>>')

# 4-6: Type 3 fonts. Glyph space is 1/100; a: shape, b: colored, c: bitmap,
# d: changes the state and does not restore it, e: text in another font,
# f: text in this font again
helv = add('<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>')
glyph = {
    'a': '80 0 0 0 80 80 d1 0 0 1 rg 0 0 80 80 re f',
    'b': '80 0 d0 0 1 0 rg 0 0 80 80 re f',
    'c': b'80 0 0 0 80 80 d1 q 80 0 0 80 0 0 cm '
         b'BI /W 64/H 64/IM true/BPC 1 ID ' + (b'\0' * 4 + b'\xff' * 4) * 64 + b'\nEI Q',
    'd': '80 0 d0 q q .5 0 0 .5 0 0 cm 1 0 1 rg 0 0 80 80 re W n 0 0 200 200 re f',
    'e': '80 0 d0 BT /H 100 Tf 0 0 Td (H) Tj ET',
    'f': '80 0 d0 BT /T 1 Tf 0 0 Td (af) Tj ET',
}
procs = ''.join(f'/{n} {add(stream(s))} 0 R' for n, s in glyph.items())
own = len(objs) + 1
add(f'<</Type/Font/Subtype/Type3/FontBBox[0 0 100 100]/FontMatrix[.01 0 0 .01 0 0]'
    f'/CharProcs<<{procs}>>/Encoding<</Differences[97/a/b/c/d/e/f]>>'
    f'/FirstChar 97/LastChar 102/Widths[100 100 100 100 100 100]'
    f'/Resources<</Font<</H {helv} 0 R/T {own} 0 R>>>>>>')
font = f'/Font<</T {own} 0 R/H {helv} 0 R>>'
page('1 0 0 rg BT /T 40 Tf 10 40 Td (abc) Tj /H 20 Tf ( x) Tj ET '
     '160 40 30 30 re f', font)
page('1 0 0 rg BT /T 40 Tf 10 40 Td (daea) Tj ET 0 0 200 10 re f', font)
page('1 0 0 rg BT 3 Tr /T 20 Tf 10 70 Td (a) Tj 0 Tr (a) Tj ET '
     'BT /T -20 Tf 100 60 Td (a) Tj ET BT /T 20 Tf 10 10 Td (f) Tj ET '
     'q .5 0 0 .5 100 0 cm BT /T 40 Tf 0 1 -1 0 50 20 Tm 4 Tc (ab) Tj ET Q', font)

objs[1] = ('<</Type/Pages/Kids[%s]/Count %d>>'
           % (' '.join(f'{p} 0 R' for p in pages), len(pages))).encode()
out = b'%PDF-1.7\n%\xe2\xe3\xcf\xd3\n'
offsets = []
for i, body in enumerate(objs, 1):
    offsets.append(len(out))
    out += b'%d 0 obj\n%s\nendobj\n' % (i, body)
start = len(out)
out += b'xref\n0 %d\n0000000000 65535 f \n' % (len(objs) + 1)
out += b''.join(b'%010d 00000 n \n' % o for o in offsets)
out += (b'trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n'
        % (len(objs) + 1, start))
with open(OUT, 'wb') as f:
    f.write(out)
