#!/usr/bin/env python3
"""Generate tests/fixtures/visual/test_softmask_groups.pdf and
test_layers.pdf / test_layers_base_off.pdf / test_layers_switch.pdf.

Soft masks from graphics state dictionaries and optional content. Checked by
tests/c/test_nanopdf_softmask_layers.c, which knows the positions used here.
"""
import os

DIR = os.path.join(os.path.dirname(__file__), '..', 'tests', 'fixtures', 'visual')


def write(name, objs):
    out, offsets = b'%PDF-1.7\n', []
    for i, body in enumerate(objs, 1):
        offsets.append(len(out))
        out += f'{i} 0 obj\n{body}\nendobj\n'.encode()
    start = len(out)
    out += f'xref\n0 {len(objs) + 1}\n0000000000 65535 f \n'.encode()
    out += b''.join(b'%010d 00000 n \n' % o for o in offsets)
    out += (f'trailer\n<</Size {len(objs) + 1}/Root 1 0 R>>\n'
            f'startxref\n{start}\n%%EOF\n').encode()
    with open(os.path.join(DIR, name), 'wb') as f:
        f.write(out)


def stream(entries, data):
    return f'<<{entries}/Length {len(data)}>>stream\n{data}\nendstream'


def form(data, extra=''):
    return stream(f'/Type/XObject/Subtype/Form/BBox[0 0 200 100]{extra}', data)


GROUP = '/Group<</S/Transparency/CS/DeviceGray>>'


def pages(objs, contents, resources, annots=''):
    """Append pages after the objects given; number 2 is the page tree."""
    kids = []
    for content in contents:
        objs.append(stream('', content))
        objs.append(f'<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents '
                    f'{len(objs)} 0 R/Resources {resources}{annots}>>')
        kids.append(f'{len(objs)} 0 R')
    objs[1] = f'<</Type/Pages/Kids[{" ".join(kids)}]/Count {len(kids)}>>'


# --- soft masks
ramp = ('/Shading<</R<</ShadingType 2/ColorSpace/DeviceGray/Coords[0 0 200 0]'
        '/Function<</FunctionType 2/Domain[0 1]/C0[0]/C1[1]/N 1>>/Extend[true true]>>>>')
invert = '<</FunctionType 2/Domain[0 1]/C0[1]/C1[0]/N 1>>'
objs = [
    '<</Type/Catalog/Pages 2 0 R>>', '',
    form('/R sh', GROUP + f'/Resources<<{ramp}>>'),                     # 3
    form('/H gs 20 20 60 60 re f /F gs 120 20 60 60 re f', GROUP +      # 4
         '/Resources<</ExtGState<</H<</ca .5>>/F<</ca 1>>>>>>'),
    form('0 g 50 20 100 60 re f', GROUP),                               # 5
    form('0 0 100 100 re f', GROUP),                                    # 6
    form('1 0 0 rg 0 0 60 40 re f 0 0 1 rg 30 0 60 40 re f',            # 7
         '/Group<</S/Transparency>>'),
    stream('/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 10 10]'    # 8
           '/XStep 10/YStep 10/Resources<<>>', '0 .6 0 rg 0 0 10 10 re f'),
    '<</Type/Font/Subtype/Type1/BaseFont/Helvetica-Bold>>',             # 9
]
resources = (
    '<</ExtGState<<'
    '/Ramp<</SMask<</S/Luminosity/G 3 0 R>>>>'
    '/Alpha<</SMask<</S/Alpha/G 4 0 R>>>>'
    '/Back<</SMask<</S/Luminosity/G 5 0 R/BC[1]>>>>'
    f'/Turn<</SMask<</S/Luminosity/G 3 0 R/TR {invert}>>>>'
    '/Left<</SMask<</S/Alpha/G 6 0 R>>>>'
    '/None<</SMask/None>>>>'
    '/XObject<</Two 7 0 R>>/Pattern<</P 8 0 R>>/Font<</F 9 0 R>>'
    '/Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 200 0]'
    '/Function<</FunctionType 2/Domain[0 1]/C0[1 0 1]/C1[1 0 1]/N 1>>>>>>>>')
pages(objs, [
    # 1 luminosity: a ramp from hidden to shown
    '/Ramp gs 1 0 0 rg 0 0 200 100 re f',
    # 2 alpha: half, full, and nothing elsewhere
    '/Alpha gs 0 0 1 rg 0 0 200 100 re f',
    # 3 backdrop white: everything shows but the black box
    '/Back gs 0 0 1 rg 0 0 200 100 re f',
    # 4 transfer function: the ramp the other way round
    '/Turn gs 1 0 0 rg 0 0 200 100 re f',
    # 5 Q and /None end a mask; a mask keeps the matrix it was set with
    'q /Left gs 1 0 0 rg 0 70 200 30 re f Q 0 0 1 rg 0 40 200 20 re f '
    'q .5 0 0 1 0 0 cm /Left gs 2 0 0 1 0 0 cm 0 .6 0 rg 0 20 200 15 re f '
    '/None gs 0 0 200 10 re f Q',
    # 6 every kind of painting is masked: only the left half shows
    '/Left gs 1 0 0 RG 10 w 0 90 m 200 90 l S '
    'q 200 0 0 15 0 65 cm BI /W 1 /H 1 /BPC 8 /CS /RGB /F /AHx ID 0000FF> EI Q '
    'q 0 45 200 15 re W n /S sh Q /Pattern cs /P scn 0 25 200 15 re f '
    '0 g BT /F 24 Tf 5 3 Td (HHHHHHHHHHHH) Tj ET',
    # 7 a group is masked as a whole
    '/Ramp gs q 1 0 0 1 100 10 cm /Two Do Q',
], resources)
write('test_softmask_groups.pdf', objs)

# --- layers: 3 on, 4 off
RED, GREEN = '1 0 0 rg', '0 .6 0 rg'


def layers(name, config):
    objs = [
        f'<</Type/Catalog/Pages 2 0 R/OCProperties<</OCGs[3 0 R 4 0 R]/D<<{config}>>>>>>',
        '',
        '<</Type/OCG/Name(On)>>', '<</Type/OCG/Name(Off)>>',
        '<</Type/OCMD/OCGs[3 0 R 4 0 R]/P/AllOn>>',                     # 5
        '<</Type/OCMD/OCGs[3 0 R 4 0 R]>>',                             # 6
        '<</Type/OCMD/VE[/And 3 0 R[/Not 4 0 R]]>>',                    # 7
        '<</Type/OCMD/VE[/Or 4 0 R[/Not 3 0 R]]>>',                     # 8
        form(f'{RED} 100 0 20 20 re f', '/OC 4 0 R'),                   # 9
        form(f'{GREEN} 130 0 20 20 re f', '/OC 3 0 R'),                 # 10
        form('0 0 200 100 re f'),                                       # 11
        '<</Type/Annot/Subtype/Square/Rect[160 0 175 20]/IC[1 0 0]/C[1 0 0]/F 4/OC 4 0 R>>',
        '<</Type/Annot/Subtype/Square/Rect[180 0 195 20]/IC[0 .6 0]/C[0 .6 0]/F 4/OC 3 0 R>>',
    ]
    pages(objs, [
        # top row: on, off, membership; hidden ones are red
        f'/OC /On BDC {GREEN} 10 70 20 20 re f EMC '
        f'/OC /Off BDC {RED} 40 70 20 20 re f /Span BMC 1 0 0 RG 40 60 m 60 60 l S EMC '
        '/OC /On BDC 40 50 20 5 re f EMC /X Do '
        'q 20 0 0 20 40 30 cm BI /W 1 /H 1 /BPC 8 /CS /RGB /F /AHx ID FF0000> EI Q '
        # the color set while hidden still counts afterwards
        '0 0 1 rg EMC 70 70 20 20 re f '
        f'/OC /All BDC {RED} 100 70 20 20 re f EMC '
        f'/OC /Any BDC {GREEN} 130 70 20 20 re f EMC '
        f'/OC /Yes BDC {GREEN} 160 70 20 20 re f EMC '
        f'/OC /No BDC {RED} 160 40 20 20 re f EMC '
        f'/OC /Missing BDC {GREEN} 130 40 20 20 re f EMC '
        '/A Do /B Do',
    ], '<</Properties<</On 3 0 R/Off 4 0 R/All 5 0 R/Any 6 0 R/Yes 7 0 R/No 8 0 R>>'
       '/XObject<</A 9 0 R/B 10 0 R/X 11 0 R>>>>', '/Annots[12 0 R 13 0 R]')
    write(name, objs)


layers('test_layers.pdf', '/OFF[4 0 R]')
layers('test_layers_base_off.pdf', '/BaseState/OFF/ON[3 0 R]')

# --- layers to switch, listed with a title and below each other, two of them
# exclusive; and one annotation and form field
objs = [
    '<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[9 0 R]/DA(/Helv 9 Tf 0 g)>>'
    '/OCProperties<</OCGs[3 0 R 4 0 R 5 0 R 6 0 R 7 0 R]/D<</OFF[4 0 R 6 0 R 99 0 R]'
    '/Order[3 0 R[4 0 R][(Lang\\351)5 0 R 6 0 R]]'
    '/RBGroups[[5 0 R 6 0 R]]/Locked[3 0 R]>>>>>>',
    '',
    '<</Type/OCG/Name(Base)>>', '<</Type/OCG/Name<FEFF56F3>>>',             # 3, 4
    '<</Type/OCG/Name(English)>>', '<</Type/OCG/Name(German)>>',            # 5, 6
    '<</Type/OCG/Name(Unlisted)>>',                                         # 7
    '<</Type/Annot/Subtype/Square/Rect[140 10 160 30]/IC[1 0 0]/C[1 0 0]/F 4>>',
    '<</Type/Annot/Subtype/Widget/FT/Btn/Ff 65536/T(b)/Rect[170 10 190 30]/MK<</BG[0 0 1]>>/F 4>>',
    form('BT /F 10 Tf 10 10 Td (Form) Tj ET', '/OC 6 0 R/Resources<</Font<</F 11 0 R>>>>'),
    '<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>',
]
pages(objs, [
    'BT /F 10 Tf 10 80 Td (All) Tj '
    '/OC /En BDC ( Hello) Tj EMC /OC /De BDC /Span <</ActualText(Hallo)>> BDC ( Hxllo) Tj EMC EMC '
    '( end) Tj ET /OC /Ja BDC 1 0 0 rg 10 40 20 20 re f EMC /X Do',
], '<</Font<</F 11 0 R>>/Properties<</En 5 0 R/De 6 0 R/Ja 4 0 R>>/XObject<</X 10 0 R>>>>',
   '/Annots[8 0 R 9 0 R]')
write('test_layers_switch.pdf', objs)
