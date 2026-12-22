#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_split_contents.pdf.

One page whose /Contents, an indirect array, is split between operands and
their operators. Checked by tests/c/test_nanopdf_split_contents.c.
"""
import os

OUT = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures',
                   'visual', 'test_split_contents.pdf')
PARTS = [
    'BT /F 40 Tf 10 50 Td [(Spl)-20(it)]',
    'TJ ET q 1 0 0 rg 100 10',
    '40 30 re',
    'f q 20 0 0 20 160 10 cm /I',
    'Do Q Q 10 10 20 20 re f',
]
objs = ['<</Type/Catalog/Pages 2 0 R>>', '<</Type/Pages/Kids[3 0 R]/Count 1>>',
        '<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R'
        '/Resources<</Font<</F 5 0 R>>/XObject<</I 6 0 R>>>>>>',
        '[' + ' '.join(f'{7 + i} 0 R' for i in range(len(PARTS))) + ']',
        '<</Type/Font/Subtype/Type1/BaseFont/Helvetica-Bold>>',
        '<</Type/XObject/Subtype/Image/Width 1/Height 1/BitsPerComponent 8'
        '/ColorSpace/DeviceRGB/Filter/ASCIIHexDecode/Length 7>>stream\n0000FF>\nendstream']
objs += [f'<</Length {len(p)}>>stream\n{p}\nendstream' for p in PARTS]
out, offsets = b'%PDF-1.7\n', []
for i, body in enumerate(objs, 1):
    offsets.append(len(out))
    out += f'{i} 0 obj\n{body}\nendobj\n'.encode()
start = len(out)
out += f'xref\n0 {len(objs) + 1}\n0000000000 65535 f \n'.encode()
out += b''.join(b'%010d 00000 n \n' % o for o in offsets)
out += (f'trailer\n<</Size {len(objs) + 1}/Root 1 0 R>>\n'
        f'startxref\n{start}\n%%EOF\n').encode()
with open(OUT, 'wb') as f:
    f.write(out)
