#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_smooth_text.pdf.

Antialiased fills and clips, W with a painting operator, text rendering modes
and pattern colors for text and lines. Checked by
tests/c/test_nanopdf_smooth_text.c, which knows the positions used here.
"""
import os

OUT = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures',
                   'visual', 'test_smooth_text.pdf')
CIRCLE = ('{0} 50 m {0} 72.1 {1} 90 {2} 90 c {3} 90 {4} 72.1 {4} 50 c '
          '{4} 27.9 {3} 10 {2} 10 c {1} 10 {0} 27.9 {0} 50 c h ')


def circle(x):
    return CIRCLE.format(x, x + 17.9, x + 40, x + 62.1, x + 80)


STAR = '{} 90 m {} 15 l {} 62 l {} 62 l {} 15 l '


def star(x):
    return STAR.format(x + 40, x + 65, x + 2, x + 78, x + 15)


PAGES = [
    # 1 smooth edges; a clip has them too, and they count once
    circle(10) + 'f q ' + circle(110) + 'W n 0 0 200 100 re f Q',
    # 2 nonzero and even-odd, left open
    '1 0 0 rg ' + star(10) + 'f 0 0 1 rg ' + star(110) + 'f*',
    # 3 W together with painting: the path is filled, then clips
    'q 1 0 0 rg 10 10 80 80 re W f 0 0 1 rg 50 0 150 50 re f Q '
    'q 110 10 80 80 re 130 30 40 40 re W* n 0 .6 0 rg 100 0 100 100 re f Q',
    # 4 modes 0, 1, 2
    '1 0 0 rg 0 0 1 RG 2 w BT /F 80 Tf 5 20 Td 0 Tr (H) Tj 1 Tr (H) Tj 2 Tr (H) Tj ET',
    # 5 mode 7 clips at ET; mode 3 does not; Q ends it
    'q BT /F 100 Tf 10 15 Td 7 Tr (H) Tj 0 Tr ET 1 0 0 rg 0 0 200 100 re f Q '
    'BT /F 100 Tf 110 15 Td 3 Tr (H) Tj ET 0 0 1 rg 110 40 80 20 re f',
    # 6 modes 4 and 5 paint and clip
    'q 1 0 0 rg BT /F 100 Tf 10 15 Td 4 Tr (H) Tj ET 0 0 1 rg 0 0 100 50 re f Q '
    'q 0 0 0 RG 4 w BT /F 100 Tf 110 15 Td 5 Tr (H) Tj ET 0 .6 0 rg 100 0 100 50 re f Q',
    # 7 patterns: text, a line
    '/Pattern cs /Pattern CS /P scn /P SCN BT /F 100 Tf 10 15 Td (H) Tj ET '
    '16 w 110 50 m 190 50 l S',
    # 8 a negative size turns the glyph around the origin
    'BT /F -60 Tf 80 60 Td (L) Tj ET BT /F 60 Tf 120 40 Td (L) Tj ET',
    # 9 a serif font
    '2 w 1 0 0 RG BT /G 100 Tf 10 15 Td 1 Tr (I) Tj ET',
    # 10 touching tiles show no seam; a thin rule is solid; g ends a pattern
    '10 50.3 40.2 40 re f 50.2 50.3 40 40 re f 10 20.1 80 .1 re f '
    '/Pattern cs /P scn 0 g 110 20 80 70 re f',
]
objs = ['<</Type/Catalog/Pages 2 0 R>>', '',
        '<</Type/Font/Subtype/Type1/BaseFont/Helvetica-Bold>>',
        '<</Type/Pattern/PatternType 2/Shading<</ShadingType 2/ColorSpace/DeviceRGB'
        '/Coords[0 0 0 100]/Function<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 0 1]/N 1>>'
        '/Extend[true true]>>>>',
        '<</Type/Font/Subtype/Type1/BaseFont/Times-Roman>>']
kids = []
for content in PAGES:
    objs.append(f'<</Length {len(content)}>>stream\n{content}\nendstream')
    objs.append(f'<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents {len(objs)} 0 R'
                '/Resources<</Font<</F 3 0 R/G 5 0 R>>/Pattern<</P 4 0 R>>>>>>')
    kids.append(f'{len(objs)} 0 R')
objs[1] = f'<</Type/Pages/Kids[{" ".join(kids)}]/Count {len(kids)}>>'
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
