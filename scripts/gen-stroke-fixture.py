#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_strokes.pdf.

Dashes, caps, joins, miter limits and line widths, one subject per page.
Checked by tests/c/test_nanopdf_stroke_render.c, which knows the positions
used here.
"""
import os

OUT = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures',
                   'visual', 'test_strokes.pdf')
PAGES = [
    # 1 caps: butt, round, square; below, lines without length
    '20 w 0 J 40 80 m 100 80 l S 1 J 40 50 m 100 50 l S 2 J 40 20 m 100 20 l S '
    '1 0 0 RG 0 J 150 80 m 150 80 l S 1 J 150 50 m 150 50 l S '
    '2 J 150 20 m 150 20 l S',
    # 2 joins: miter, round, bevel; a miter beyond the limit; closed by h
    '16 w 0 j 20 30 m 20 80 l 60 80 l S 1 j 80 30 m 80 80 l 120 80 l S '
    '2 j 140 30 m 140 80 l 180 80 l S 0 j 1 M 0 0 1 RG 20 10 m 60 10 l 60 40 l S '
    '10 M 6 w 1 0 0 RG 100 10 m 130 10 l 130 30 l 100 30 l h S',
    # 3 dashes: plain, phase, odd pattern, round dots, around a corner
    '10 w [20 10] 0 d 10 90 m 190 90 l S [20 10] 15 d 10 70 m 190 70 l S '
    '[15] 0 d 10 50 m 190 50 l S 1 J [0 20] 0 d 10 30 m 190 30 l S '
    '0 J [30 10] 0 d 1 0 0 RG 20 5 m 40 5 l 40 21 l S [] 0 d 100 10 m 190 10 l S',
    # 4 the pen follows the matrix; so do dashes
    'q 4 0 0 1 0 0 cm 5 w 10 20 m 10 80 l S 15 50 m 45 50 l S Q '
    'q 1 0 0 1 0 0 cm 2 w Q q 0 1 -1 0 200 0 cm 10 w [10 10] 0 d 5 10 m 95 10 l S Q',
    # 5 thin lines stay visible, equal ones look equal
    '0 w 10 90.3 m 190 90.3 l S .1 w 10 80.7 m 190 80.7 l S 1 w '
    '10 60.2 m 90 60.2 l S 10 50.5 m 90 50.5 l S 10 40.8 m 90 40.8 l S '
    '110.3 40.4 30.3 20.6 re S 0 w 20 5 m 190 35 l S',
    # 6 translucent: overlaps count once
    '/G gs 20 w 20 20 m 100 20 l 100 80 l 20 80 l h S 150 20 m 180 80 l 120 80 l S',
    # 7 state from /ExtGState, restored by Q
    'q /D gs 10 80 m 190 80 l S Q 2 w 10 40 m 190 40 l S',
]
objs = ['<</Type/Catalog/Pages 2 0 R>>', '']
kids = []
for content in PAGES:
    objs.append(f'<</Length {len(content)}>>stream\n{content}\nendstream')
    objs.append(f'<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents {len(objs)} 0 R'
                '/Resources<</ExtGState<</G<</CA .5>>'
                '/D<</LW 10/LC 1/D[[0 20]0]>>>>>>>>')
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
