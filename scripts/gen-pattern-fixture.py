#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_patterns.pdf.

Tiling patterns that are transparent, overlap or have no color of their own,
and patterns as the color of image masks, Type 3 glyphs and forms. Checked by
tests/c/test_nanopdf_patterns.c, which knows the positions used here.
"""
import os

OUT = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures',
                   'visual', 'test_patterns.pdf')


def stream(entries, data):
    return f'<<{entries}/Length {len(data)}>>stream\n{data}\nendstream'


def tiling(data, box, step, extra='', paint=1):
    return stream(f'/Type/Pattern/PatternType 1/PaintType {paint}/TilingType 1'
                  f'/BBox[{box}]/XStep {step}/YStep {step}/Resources<<>>{extra}', data)


GLYPH = '/Type/Font/Subtype/Type3/FontBBox[0 0 10 10]/FontMatrix[.1 0 0 .1 0 0]'
MASK = 'BI /W 2 /H 2 /IM true /F /AHx ID 40 80> EI'  # paints top left, bottom right
objs = [
    '<</Type/Catalog/Pages 2 0 R>>', '',
    # 3: a red square in each cell, nothing else
    tiling('1 0 0 rg 0 0 10 10 re f', '0 0 20 20', 20),
    # 4: the blue part reaches into the next cell
    tiling('1 0 0 rg 10 0 10 20 re f 0 0 1 rg 20 0 5 20 re f', '0 0 25 20', 20),
    # 5: a shape without a color; it cannot set one
    tiling('0 1 0 rg 0 0 10 20 re f', '0 0 20 20', 20, paint=2),
    # 6: red below 50, blue above
    '<</Type/Pattern/PatternType 2/Shading<</ShadingType 2/ColorSpace/DeviceRGB'
    '/Coords[0 49.9 0 50.1]/Function<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 0 1]/N 1>>'
    '/Extend[true true]>>>>',
    # 7: the squares of 3 at half the size, and the steps count down
    tiling('1 0 0 rg 0 0 10 10 re f', '0 0 20 20', -20, '/Matrix[.5 0 0 .5 0 0]'),
    # 8: a, b: shapes, as a path and as an image; c has a color of its own
    f'<<{GLYPH}/FirstChar 97/LastChar 99/Widths[10 10 10]'
    '/Encoding<</Differences[97/a/b/c]>>/CharProcs<</a 9 0 R/b 10 0 R/c 11 0 R>>>>',
    stream('', '10 0 0 0 10 10 d1 0 1 0 rg 0 0 8 10 re f'),
    stream('', '10 0 0 0 10 10 d1 q 8 0 0 10 0 0 cm BI /W 1 /H 1 /IM true /F /AHx ID 00> EI Q'),
    stream('', '10 0 d0 0 .6 0 rg 0 0 8 10 re f'),
    # 12: a form that knows no patterns
    stream('/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Matrix[1 0 0 1 100 0]/Resources<<>>',
           '10 10 80 80 re f'),
]
PAGES = [
    # 1 transparent between the squares, and as a whole
    '0 .6 0 rg 0 0 100 100 re f /Pattern cs /Squares scn 0 0 200 100 re f',
    # 2 overlapping cells
    '/Pattern cs /Wide scn 0 0 200 100 re f',
    # 3 uncolored
    '/Tint cs 1 0 0 /Shape scn 0 0 100 100 re f 0 0 1 /Shape scn 100 0 100 100 re f '
    '/Tint CS 0 .6 0 /Shape SCN 10 w 0 95 m 200 95 l S',
    # 4 image masks
    f'/Pattern cs /Ramp scn q 80 0 0 80 10 10 cm {MASK} Q '
    f'/Squares scn q 80 0 0 80 110 10 cm {MASK} Q 0 g q 10 0 0 10 95 0 cm {MASK} Q',
    # 5 Type 3 glyphs
    '/Pattern cs /Ramp scn BT /F 60 Tf 10 20 Td (abc) Tj ET',
    # 6 set outside of a form; a small pattern
    '/Pattern cs /Squares scn /X Do /Small scn 0 0 100 100 re f',
]
kids = []
for content in PAGES:
    objs.append(stream('', content))
    objs.append(f'<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents {len(objs)} 0 R'
                '/Resources<</Pattern<</Squares 3 0 R/Wide 4 0 R/Shape 5 0 R/Ramp 6 0 R'
                '/Small 7 0 R>>/ColorSpace<</Tint[/Pattern/DeviceRGB]>>/Font<</F 8 0 R>>'
                '/XObject<</X 12 0 R>>>>>>')
    kids.append(f'{len(objs)} 0 R')
objs[1] = f'<</Type/Pages/Kids[{" ".join(kids)}]/Count {len(kids)}>>'

out, offsets = b'%PDF-1.7\n', []
for i, body in enumerate(objs, 1):
    offsets.append(len(out))
    out += f'{i} 0 obj\n{body}\nendobj\n'.encode()
start = len(out)
out += f'xref\n0 {len(objs) + 1}\n0000000000 65535 f \n'.encode()
out += b''.join(b'%010d 00000 n \n' % o for o in offsets)
out += (f'trailer\n<</Size {len(objs) + 1}/Root 1 0 R>>\nstartxref\n{start}\n%%EOF\n').encode()
with open(OUT, 'wb') as f:
    f.write(out)
