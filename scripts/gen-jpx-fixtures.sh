#!/bin/sh
# Generate JPEG 2000 fixtures for the JPX decoder (test data only).
# Needs: python3 with Pillow, and OpenJPEG (opj_compress / opj_decompress).
# Output in tests/fixtures/jpx/:
#   {gray,rgb}.raw       expected 8-bit interleaved samples of the sources
#   *.j2k / *.jp2        lossless encodings (decoded exactly)
#   rgb_lossy.{j2k,raw}  irreversible 9/7 + ICT encoding and the OpenJPEG
#                        decode of it (decoder must match within +-1)
#   jpx.pdf              the images as JPXDecode XObjects (see test_nanopdf_jpx.c)
# Also refreshes the seed corpus fuzz/corpus/jpx/.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$root/tests/fixtures/jpx"
mkdir -p "$out" "$root/fuzz/corpus/jpx"
cd "$out"
python3 - <<'PY'
from PIL import Image
w, h = 40, 24
rgb = Image.new("RGB", (w, h)); g = Image.new("L", (w, h))
for y in range(h):
    for x in range(w):
        rgb.putpixel((x, y), ((x * 6) % 256, (y * 10) % 256, ((x + y) * 4) % 256))
        g.putpixel((x, y), (x * 5 + y * 3) % 256)
rgb.save("rgb.ppm"); g.save("gray.pgm")
open("rgb.raw", "wb").write(rgb.tobytes()); open("gray.raw", "wb").write(g.tobytes())
PY
opj_compress -i gray.pgm -o gray_n1.j2k -n 1 >/dev/null   # no DWT: isolates tier-1
opj_compress -i gray.pgm -o gray.j2k -n 3 >/dev/null
opj_compress -i rgb.ppm -o rgb.j2k -n 3 >/dev/null
opj_compress -i rgb.ppm -o rgb.jp2 -n 3 >/dev/null
opj_compress -i rgb.ppm -o rgb_tiled.j2k -n 3 -t 16,16 >/dev/null
opj_compress -i rgb.ppm -o rgb_lossy.j2k -n 3 -I -r 8 >/dev/null
opj_decompress -i rgb_lossy.j2k -o rgb_lossy.ppm >/dev/null
python3 - <<'PY'
from PIL import Image
open("rgb_lossy.raw", "wb").write(Image.open("rgb_lossy.ppm").tobytes())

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

base = b"/Type /XObject /Subtype /Image /Width 40 /Height 24 /Filter /JPXDecode"
rd = lambda n: open(n, "rb").read()
gray = rd("gray.j2k")
images = [
    base,                                                    # Im1 gray, no CS/BPC
    base + b" /ColorSpace /DeviceRGB /BitsPerComponent 8",   # Im2 JP2 file
    base,                                                    # Im3 tiled, no CS
    base + b" /ColorSpace /DeviceRGB",                       # Im4 lossy 9/7 + ICT
    base,                                                    # Im5 truncated: dropped
]
datas = [gray, rd("rgb.jp2"), rd("rgb_tiled.j2k"), rd("rgb_lossy.j2k"), gray[:len(gray) // 3]]
content = b" ".join(b"q 40 0 0 24 0 %d cm /Im%d Do Q" % (24 * i, i + 1) for i in range(5))
xobjs = b" ".join(b"/Im%d %d 0 R" % (i + 1, 5 + i) for i in range(5))
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 40 120] /Contents 4 0 R "
    b"/Resources << /XObject << " + xobjs + b" >> >> >>",
    stream(b"", content),
] + [stream(d, s) for d, s in zip(images, datas)]
open("jpx.pdf", "wb").write(pdf(objs))
# Identical red stripes represented with straight and premultiplied opacity.
from io import BytesIO
def alpha_image(mode):
    im = Image.new("RGBA", (12, 4))
    for x in range(12):
        alpha = (0, 128, 255)[x // 4]
        for y in range(4):
            im.putpixel((x, y), (255 if mode == 1 else alpha, 0, 0, alpha))
    buf = BytesIO()
    im.save(buf, "JPEG2000", num_resolutions=1)
    return stream(b"/Type /XObject /Subtype /Image /Width 12 /Height 4 /Filter /JPXDecode "
                  b"/SMaskInData %d" % mode + (b" /ColorSpace /DeviceRGB" if mode == 2 else b""), buf.getvalue())
open("alpha.pdf", "wb").write(pdf(objs[:2] + [
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 12 8] /Contents 4 0 R "
    b"/Resources << /XObject << /A 5 0 R /B 6 0 R >> >> >>",
    stream(b"", b"q 12 0 0 4 0 4 cm /A Do Q q 12 0 0 4 0 0 cm /B Do Q"),
    alpha_image(1), alpha_image(2)]))

PY
for f in gray_n1.j2k gray.j2k rgb.j2k rgb.jp2 rgb_tiled.j2k rgb_lossy.j2k; do
  cp "$f" "$root/fuzz/corpus/jpx/$f"
done
rm -f rgb.ppm gray.pgm rgb_lossy.ppm
