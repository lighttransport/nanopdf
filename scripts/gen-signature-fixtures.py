#!/usr/bin/env python3
"""Write tests/fixtures/signatures/*.pdf: small PDFs signed by OpenSSL in
different ways, and forgeries. Needs the openssl program; keys are thrown away.

Usage: gen-signature-fixtures.py [output directory]
"""
import hashlib
import os
import subprocess
import sys
import tempfile

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(__file__), "..", "tests", "fixtures", "signatures")


def pdf(text, subfilter="adbe.pkcs7.detached", kind="Sig", capacity=2300):
    """A one-page PDF with an empty signature; its bytes and /ByteRange."""
    stream = b"BT /F1 24 Tf 20 100 Td (" + text.encode() + b") Tj ET"
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R] /SigFlags 3 >> >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R"
        b" /Annots [5 0 R] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1"
        b" /BaseFont /Helvetica >> >> >> >>",
        b"<< /Length %d >>\nstream\n%s\nendstream" % (len(stream), stream),
        b"<< /Type /Annot /Subtype /Widget /FT /Sig /T (Signature1) /Rect [0 0 0 0]"
        b" /P 3 0 R /V 6 0 R >>",
        b"<< /Type /%s /Filter /Adobe.PPKLite /SubFilter /%s /ByteRange [%s]\n/Contents <%s> >>"
        % (kind.encode(), subfilter.encode(), b" " * 40, b"0" * (2 * capacity)),
    ]
    out = b"%PDF-1.7\n"
    offsets = []
    for number, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
    out += b"trailer << /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (
        len(objects) + 1, xref)
    first = out.index(b"/Contents <") + 10
    second = first + 2 * capacity + 2
    numbers = b"0 %d %d %d" % (first, second, len(out) - second)
    out = out.replace(b"[" + b" " * 40 + b"]", b"[" + numbers.ljust(40) + b"]")
    return out, first, second


def embed(file, first, second, cms):
    size = second - first - 2
    assert 2 * len(cms) <= size, len(cms)
    return file[:first] + b"<" + cms.hex().encode().ljust(size, b"0") + b">" + file[second:]


def run(*args, data=None):
    return subprocess.run(["openssl", *args], input=data, check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def main():
    os.makedirs(OUT, exist_ok=True)
    out = os.path.abspath(OUT)
    with tempfile.TemporaryDirectory() as tmp:
        os.chdir(tmp)
        write("ext.cnf", b"[req]\ndistinguished_name=dn\n[dn]\n"
              b"[ca]\nbasicConstraints=critical,CA:TRUE\nsubjectKeyIdentifier=hash\n"
              b"[leaf]\nbasicConstraints=CA:FALSE\nsubjectKeyIdentifier=hash\n"
              b"[tsa]\nbasicConstraints=CA:FALSE\nextendedKeyUsage=critical,timeStamping\n"
              b"[ts]\nserial=serial\ncrypto_device=builtin\nsigner_digest=sha256\n"
              b"default_policy=1.2.3.4\ndigests=sha256,sha384\ness_cert_id_alg=sha256\n")
        write("serial", b"01\n")
        days = ["-days", "36500"]
        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem",
            "-subj", "/CN=Test Root", "-config", "ext.cnf", "-extensions", "ca", *days)
        write(os.path.join(out, "test-root.pem"), open("ca.pem", "rb").read())

        def certificate(name, title, *key, section="leaf"):
            run("genpkey", *key, "-out", name + ".key")
            run("req", "-new", "-key", name + ".key", "-subj", "/CN=" + title,
                "-config", "ext.cnf", "-out", name + ".csr")
            run("x509", "-req", "-in", name + ".csr", "-CA", "ca.pem", "-CAkey", "ca.key",
                "-CAcreateserial", "-extfile", "ext.cnf", "-extensions", section,
                "-out", name + ".pem", *days)

        rsa = ("-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048")
        ec = ("-algorithm", "EC", "-pkeyopt")
        certificate("rsa", "RSA Signer", *rsa)
        certificate("p256", "P-256 Signer", *ec, "ec_paramgen_curve:P-256")
        certificate("p384", "P-384 Signer", *ec, "ec_paramgen_curve:P-384")
        certificate("p521", "P-521 Signer", *ec, "ec_paramgen_curve:P-521")
        certificate("tsa", "Test Timestamps", *rsa, section="tsa")
        certificate("mallory", "Mallory", *rsa)

        def sign(content, who, digest, *options):
            write("content", content)
            return run("cms", "-sign", "-binary", "-in", "content", "-signer", who + ".pem",
                       "-inkey", who + ".key", "-md", digest, "-outform", "DER", "-nosmimecap",
                       *options)

        def token(content):
            write("stamped", content)
            run("ts", "-query", "-data", "stamped", "-sha256", "-cert", "-out", "query")
            return run("ts", "-reply", "-queryfile", "query", "-signer", "tsa.pem", "-inkey",
                       "tsa.key", "-config", "ext.cnf", "-section", "ts", "-token_out")

        def save(name, data):
            write(os.path.join(out, name + ".pdf"), data)

        def signed(name, *args):
            file, first, second = pdf(name)
            data = embed(file, first, second, sign(file[:first] + file[second:], *args))
            save(name, data)
            return data, first, second

        pss = ("-keyopt", "rsa_padding_mode:pss")
        rsa_file = signed("rsa-sha256", "rsa", "sha256", "-certfile", "ca.pem")
        signed("rsa-sha1", "rsa", "sha1")
        signed("rsa-sha384", "rsa", "sha384")
        signed("rsa-sha512-keyid", "rsa", "sha512", "-keyid")
        signed("rsa-no-attributes", "rsa", "sha256", "-noattr")
        signed("pss-sha256", "rsa", "sha256", *pss)
        signed("pss-sha512", "rsa", "sha512", *pss)
        signed("p256-sha256", "p256", "sha256")
        signed("p384-sha384", "p384", "sha384", "-certfile", "ca.pem")
        signed("unsupported-p521", "p521", "sha512")
        signed("unsupported-no-certificate", "rsa", "sha256", "-nocerts")

        # Forgeries. Mallory signs, but puts another signer's name on it.
        file, first, second = pdf("forged")
        content = file[:first] + file[second:]
        genuine = sign(content, "rsa", "sha256")
        fake = sign(content, "mallory", "sha256")
        value = lambda cms: cms[-256:]  # the RSA signature is last
        save("bad-key", embed(file, first, second, genuine[:-256] + value(fake)))
        # A changed page, with the digest in the signature changed to match.
        changed = file.replace(b"(forged)", b"(FORGED)")
        old = hashlib.sha256(content).digest()
        new = hashlib.sha256(changed[:first] + changed[second:]).digest()
        assert genuine.count(old) == 1
        save("bad-digest-replaced", embed(changed, first, second, genuine.replace(old, new)))
        save("bad-content", embed(changed, first, second, genuine))
        noattr = sign(content, "rsa", "sha256", "-noattr")
        save("bad-content-no-attributes", embed(changed, first, second, noattr))
        # The gap holds another entry of the dictionary, which is not signed.
        data, first, second = rsa_file
        inside = data.rindex(b"00000000>", first, second)
        save("bad-gap", data[:inside] + b"00>/N<68>" + data[second:])
        save("added-to", data + b"%an addition\n")

        # Mallory's own certificate, listed after the trusted one of someone else.
        run("req", "-x509", "-key", "mallory.key", "-out", "self.pem", "-subj", "/CN=RSA Signer",
            "-config", "ext.cnf", "-extensions", "leaf", *days)
        run("pkey", "-in", "mallory.key", "-out", "self.key")
        file, first, second = pdf("impostor", capacity=3000)
        cms = sign(file[:first] + file[second:], "self", "sha256", "-certfile", "rsa.pem")
        trusted = run("x509", "-in", "rsa.pem", "-outform", "DER")
        save("impostor", embed(file, first, second, put_first(cms, trusted)))

        # Timestamps: in a signature, and for the whole document.
        file, first, second = pdf("timestamp", capacity=4000)
        cms = sign(file[:first] + file[second:], "rsa", "sha256")
        for name, stamped in (("timestamped", value(cms)), ("timestamp-of-another", b"other")):
            save(name, embed(file, first, second, add_timestamp(cms, token(stamped))))
        file, first, second = pdf("document-timestamp", "ETSI.RFC3161", "DocTimeStamp", 2600)
        stamp = token(file[:first] + file[second:])
        save("document-timestamp", embed(file, first, second, stamp))
        save("bad-document-timestamp",
             embed(file.replace(b"(document", b"(DOCUMENT"), first, second, stamp))


def tlv(tag, body):
    n = len(body)
    size = bytes([n]) if n < 128 else bytes([0x82, n >> 8, n & 255])
    return bytes([tag]) + size + body


def split(data):
    """The elements in `data`, as (tag, body) pairs."""
    items = []
    i = 0
    while i < len(data):
        tag, n, i = data[i], data[i + 1], i + 2
        if n & 128:
            k = n & 127
            n, i = int.from_bytes(data[i:i + k], "big"), i + k
        items.append((tag, data[i:i + n]))
        i += n
    return items


def join(items):
    return b"".join(tlv(t, b) for t, b in items)


def put_first(cms, certificate):
    info = split(split(cms)[0][1])
    signed = split(split(info[1][1])[0][1])
    assert signed[3][0] == 0xA0 and certificate in signed[3][1]
    signed[3] = (0xA0, certificate + signed[3][1].replace(certificate, b""))
    info[1] = (0xA0, tlv(0x30, join(signed)))
    return tlv(0x30, join(info))


def add_timestamp(cms, token):
    info = split(split(cms)[0][1])
    signed = split(split(info[1][1])[0][1])
    signer = split(split(signed[-1][1])[0][1])
    oid = bytes.fromhex("060b2a864886f70d010910020e")
    signer.append((0xA1, tlv(0x30, oid + tlv(0x31, token))))
    signed[-1] = (0x31, tlv(0x30, join(signer)))
    info[1] = (0xA0, tlv(0x30, join(signed)))
    return tlv(0x30, join(info))


if __name__ == "__main__":
    main()
