#!/usr/bin/env python3
"""Generate tests/fixtures/jbig2/jbig2_mmr.pdf: two 16x4 JBIG2 (MMR) images.

Each image row: 4 white, 8 black, 4 white pixels. The bitmap is hand-encoded
as CCITT G4 (JBIG2 MMR generic region): row 0 = horizontal mode
(001 + white-4 '1011' + black-8 '000101') + V0 '1'; rows 1-3 = V0 V0 V0.
Im1: plain stream. Im2: same stream plus /JBIG2Globals holding a valid
extension segment (globals only carry dictionaries/tables/extensions), so it
must still decode. Im3: /JBIG2Globals holding a truncated segment header, so it
must FAIL -- proving the globals stream is resolved and fed to the decoder.
"""
import struct, sys

W, H = 16, 4

def mmr_bits(white_code="1011"):
    bits = "001" + white_code + "000101" + "1" + "111" * (H - 1)
    bits += "0" * (-len(bits) % 8)
    return bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))

def seg(num, typ, data, page=1):
    return struct.pack(">IBBBI", num, typ, 0, page, len(data)) + data

page_info = seg(0, 48, struct.pack(">IIIIBH", W, H, 0, 0, 0, 0))
region = seg(1, 38, struct.pack(">IIIIB", W, H, 0, 0, 0) + b"\x01" + mmr_bits())
end_of_page = seg(2, 49, b"")
# Im4: 12 px wide (2 white '0111', 8 black, 2 white) -> rows not a multiple
# of 8 bits, exercising PDF per-row byte padding.
page_info12 = seg(0, 48, struct.pack(">IIIIBH", 12, H, 0, 0, 0, 0))
region12 = seg(1, 38, struct.pack(">IIIIB", 12, H, 0, 0, 0) + b"\x01" + mmr_bits("0111"))
globals_ok = seg(10, 62, b"\x00\x00\x00\x00")
globals_bad = b"\x00\x00"

def pdf(objs):
    out = bytearray(b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    offs = []
    for i, body in enumerate(objs, 1):
        offs.append(len(out))
        out += b"%d 0 obj\n" % i + body + b"\nendobj\n"
    x = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for o in offs:
        out += b"%010d 00000 n \n" % o
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
    return bytes(out)

def stream(dict_body, data):
    return b"<< " + dict_body + b" /Length %d >>\nstream\n" % len(data) + data + b"\nendstream"

img = b"/Type /XObject /Subtype /Image /Width 16 /Height 4 /ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /JBIG2Decode"
content = (b"q 16 0 0 4 0 0 cm /Im1 Do Q q 16 0 0 4 0 4 cm /Im2 Do Q "
           b"q 16 0 0 4 0 8 cm /Im3 Do Q q 12 0 0 4 0 12 cm /Im4 Do Q")
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 16 16] /Contents 4 0 R "
    b"/Resources << /XObject << /Im1 5 0 R /Im2 6 0 R /Im3 8 0 R /Im4 10 0 R >> >> >>",
    stream(b"", content),
    stream(img, page_info + region + end_of_page),
    stream(img + b" /DecodeParms << /JBIG2Globals 7 0 R >>", page_info + region + end_of_page),
    stream(b"", globals_ok),
    stream(img + b" /DecodeParms << /JBIG2Globals 9 0 R >>", page_info + region + end_of_page),
    stream(b"", globals_bad),
    stream(img.replace(b"/Width 16", b"/Width 12"), page_info12 + region12 + end_of_page),
]
open(sys.argv[1] if len(sys.argv) > 1 else "tests/fixtures/jbig2/jbig2_mmr.pdf", "wb").write(pdf(objs))

# Seed corpus for fuzz/fuzz_jbig2.c: [u16 BE globals_len][globals][page stream]
import os
corpus = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fuzz", "corpus", "jbig2")
os.makedirs(corpus, exist_ok=True)
seeds = {
    "mmr_16x4": (b"", page_info + region + end_of_page),
    "mmr_12x4": (b"", page_info12 + region12 + end_of_page),
    "mmr_globals_ext": (globals_ok, page_info + region + end_of_page),
    "mmr_globals_bad": (globals_bad, page_info + region + end_of_page),
}
for name, (g, s) in seeds.items():
    open(os.path.join(corpus, name), "wb").write(struct.pack(">H", len(g)) + g + s)
