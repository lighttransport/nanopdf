#!/usr/bin/env python3
"""Writes tests/fixtures/visual/test_export.pdf: curves, patterns and shadings
where drawing vectors (and the page renderer) has to get the geometry right."""
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures", "visual", "test_export.pdf")
def pdf(pages):
    objs=[None,None]; kids=[]
    def add(b): objs.append(b); return len(objs)
    def stream(d,s): return b'<<%s/Length %d>>stream\n%s\nendstream'%(d,len(s),s)
    for extra,res,content,more in pages:
        ids=[add(None) for _ in more]
        for i,f in zip(ids,more): objs[i-1]=f if isinstance(f,bytes) else stream(*f)
        res=res
        for n,i in enumerate(ids): res=res.replace(b'@%d'%n,b'%d 0 R'%i)
        for n,i in enumerate(ids):
            for k,j in enumerate(ids): objs[j-1]=objs[j-1].replace(b'@%d '%n,b'%d 0 R '%i)
        c=add(stream(b'',content)); kids.append(add(b'<</Type/Page/Parent 2 0 R/Resources<<%s>>/Contents %d 0 R%s>>'%(res,c,extra)))
    objs[0]=b'<</Type/Catalog/Pages 2 0 R>>'; objs[1]=b'<</Type/Pages/Count %d/Kids[%s]>>'%(len(kids),b' '.join(b'%d 0 R'%k for k in kids))
    o=b'%PDF-1.7\n'; off=[]
    for i,b in enumerate(objs): off.append(len(o)); o+=b'%d 0 obj\n%s\nendobj\n'%(i+1,b)
    x=len(o); o+=b'xref\n0 %d\n0000000000 65535 f \n'%(len(objs)+1)+b''.join(b'%010d 00000 n \n'%k for k in off)
    return o+b'trailer<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n'%(len(objs)+1,x)
box=b'/MediaBox[0 0 200 100]'
ramp=b'<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 0 1]/N 1>>'
tile=(b'/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 20 20]/XStep 20/YStep 20/Matrix[1 0 0 1 5 5]/Resources<<>>',b'1 0 0 rg 0 0 10 10 re f 0 0 1 rg 10 10 10 10 re f')
big=(b'/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 1500 1500]/XStep 1500/YStep 1500/Resources<<>>',b'0 .5 0 rg 0 0 1200 90 re f 0 0 1 rg 1200 0 280 90 re f')
over=(b'/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 30 20]/XStep 20/YStep 20/Resources<<>>',b'.2 .6 .9 rg 0 5 30 6 re f 1 0 0 rg 22 14 6 4 re f')
P=[
 # v and y operators, under a matrix
 (box,b'',b'q 2 0 0 2 10 10 cm 0 0 m 20 40 40 20 v 40 0 l h f Q 0 0 1 rg 110 10 m 120 90 190 90 y 190 10 l h f',[]),
 # patterns and shadings keep to the page when the matrix changes; crop box away from 0
 (b'/MediaBox[100 100 300 200]/CropBox[110 105 300 200]',b'/Pattern<</P @0/S @1>>',b'/Pattern cs q .5 0 0 .5 60 60 cm /P scn 110 100 160 160 re f Q /S scn 210 110 80 80 re f',[tile,b'<</PatternType 2/Shading<</ShadingType 2/ColorSpace/DeviceRGB/Coords[210 0 290 0]/Function '+ramp+b'>>>>']),
 (b'/MediaBox[0 0 200 100]/Rotate 90',b'/Pattern<</P @0>>',b'/Pattern cs /P scn 10 10 180 80 re f',[tile]),
 # a shading's domain other than 0 to 1, extended on one side
 (box,b'/Shading<</A<</ShadingType 2/ColorSpace/DeviceRGB/Coords[50 0 150 0]/Domain[2 6]/Extend[true false]/Function @0>>/R<</ShadingType 3/ColorSpace/DeviceRGB/Coords[50 25 20 50 25 5]/Domain[2 6]/Function @0>>>>',b'q 0 55 200 40 re W n /A sh Q q 0 0 100 50 re W n /R sh Q',[b'<</FunctionType 2/Domain[2 6]/C0[1 0 0]/C1[0 0 1]/N .7>>'.replace(b'/N .7',b'/N 1').replace(b'/C0[1 0 0]/C1[0 0 1]',b'/C0[1.5 0 -.5]/C1[1.25 0 -.25]')]),
 # a cell larger than any screen
 (b'/MediaBox[0 0 1500 100]',b'/Pattern<</P @0>>',b'/Pattern cs /P scn 0 0 1500 100 re f',[big]),
 # cells that overlap, stroked with a pattern, and clipped
 (box,b'/Pattern<</P @0/T @1>>',b'/Pattern cs /Pattern CS /P scn 10 10 80 80 re f 12 w /T SCN 110 20 m 190 20 l 150 80 l s',[over,tile]),
]
open(OUT,'wb').write(pdf(P))
