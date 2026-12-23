#!/usr/bin/env python3
"""Write tests/fixtures/signatures/*.pdf: small PDFs signed by OpenSSL in
different ways, and forgeries. Needs the openssl program; keys are thrown away.

Usage: gen-signature-fixtures.py [output directory [kinds|trust|revocation|store|fuzz]]

"trust" are the files about when certificates were valid, with a root of their own
(trust-root.pem); "revocation" those about revoked certificates (revocation-root.pem);
"store" is for collecting revocation data (store-root.pem);
"kinds" the rest; "fuzz" is a seed for fuzz_cms. Each run makes new keys.
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import zlib

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.abspath(os.path.join(
    os.path.dirname(__file__), "..", "tests", "fixtures", "signatures"))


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


def main(which):
    if which not in ("kinds", "trust", "revocation", "store", "fuzz"):
        sys.exit("unknown files: " + which)
    os.makedirs(OUT, exist_ok=True)
    out = os.path.abspath(OUT)
    with tempfile.TemporaryDirectory() as tmp:
        os.chdir(tmp)
        write("ext.cnf", b"[req]\ndistinguished_name=dn\n[dn]\n"
              b"[ca]\nbasicConstraints=critical,CA:TRUE\nsubjectKeyIdentifier=hash\n"
              b"[leaf]\nbasicConstraints=CA:FALSE\nsubjectKeyIdentifier=hash\n"
              b"[store_ca]\nbasicConstraints=critical,CA:TRUE\n"
              b"crlDistributionPoints=URI:http://ca.test/root.crl\n"
              b"[store_leaf]\nbasicConstraints=CA:FALSE\n"
              b"crlDistributionPoints=URI:http://ca.test/middle.crl\n"
              b"authorityInfoAccess=OCSP;URI:http://ca.test/ocsp,"
              b"caIssuers;URI:http://ca.test/middle.cer\n"
              b"[store_tsa]\nbasicConstraints=CA:FALSE\n"
              b"extendedKeyUsage=critical,timeStamping\n"
              b"crlDistributionPoints=URI:http://ca.test/root.crl\n"
              b"[responder]\nbasicConstraints=CA:FALSE\nextendedKeyUsage=OCSPSigning\n"
              b"[tsa]\nbasicConstraints=CA:FALSE\nextendedKeyUsage=critical,timeStamping\n"
              b"[ts]\nserial=serial\ncrypto_device=builtin\nsigner_digest=sha256\n"
              b"default_policy=1.2.3.4\ndigests=sha256,sha384\ness_cert_id_alg=sha256\n")
        write("serial", b"01\n")
        days = ["-days", "36500"]
        run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem",
            "-subj", "/CN=Test Root", "-config", "ext.cnf", "-extensions", "ca", *days)
        if which != "fuzz":
            root = {"kinds": "test"}.get(which, which) + "-root.pem"
            write(os.path.join(out, root), open("ca.pem", "rb").read())

        def certificate(name, title, *key, section="leaf", valid=days, issuer="ca"):
            run("genpkey", *key, "-out", name + ".key")
            run("req", "-new", "-key", name + ".key", "-subj", "/CN=" + title,
                "-config", "ext.cnf", "-out", name + ".csr")
            run("x509", "-req", "-in", name + ".csr", "-CA", issuer + ".pem", "-CAkey", issuer + ".key",
                "-set_serial", "0x5A" + os.urandom(8).hex(), "-extfile", "ext.cnf", "-extensions", section,
                "-out", name + ".pem", *valid)

        rsa = ("-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048")
        ec = ("-algorithm", "EC", "-pkeyopt")
        def sign(content, who, digest, *options):
            write("content", content)
            return run("cms", "-sign", "-binary", "-in", "content", "-signer", who + ".pem",
                       "-inkey", who + ".key", "-md", digest, "-outform", "DER", "-nosmimecap",
                       *options)

        def token(content, who="tsa"):
            write("stamped", content)
            run("ts", "-query", "-data", "stamped", "-sha256", "-cert", "-out", "query")
            return run("ts", "-reply", "-queryfile", "query", "-signer", who + ".pem", "-inkey",
                       who + ".key", "-config", "ext.cnf", "-section", "ts", "-token_out")

        if which == "fuzz":  # for the content in fuzz/fuzz_cms.c
            certificate("p256", "P-256 Signer", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256")
            certificate("rsa", "RSA Signer", "-algorithm", "RSA", "-pkeyopt",
                        "rsa_keygen_bits:1024")
            certificate("tsa", "Test Timestamps", "-algorithm", "RSA", "-pkeyopt",
                        "rsa_keygen_bits:1024", section="tsa")
            write(os.path.join(out, "good-p256"), sign(b"aabb", "p256", "sha256"))
            cms = sign(b"aabb", "rsa", "sha256", "-certfile", "ca.pem")
            write(os.path.join(out, "good-timestamped"), add_timestamp(cms, token(cms[-128:])))
            write("crl.cnf", b"[ca]\ndefault_ca=d\n[d]\ndatabase=index\ndefault_md=sha256\n")
            write("index", b"")
            run("ca", "-gencrl", "-config", "crl.cnf", "-cert", "ca.pem", "-keyfile", "ca.key",
                "-crldays", "3650", "-out", "crl.pem")
            crl = run("crl", "-in", "crl.pem", "-outform", "DER")
            write(os.path.join(out, "good-authority"),
                  add_lists(sign(b"aabb", "ca", "sha256"), crl))
            return
        if which == "trust":
            certificate("tsa", "Test Timestamps", *rsa, section="tsa")
            trust_files(certificate, sign, token, run, out)
            return
        if which == "store":
            certificate("tsa", "Test Timestamps", *rsa, section="store_tsa")
            store_files(certificate, sign, token, run, out)
            return
        if which == "revocation":
            certificate("tsa", "Test Timestamps", *rsa, section="tsa")
            revocation_files(certificate, sign, token, run, out)
            return
        certificate("rsa", "RSA Signer", *rsa)
        certificate("p256", "P-256 Signer", *ec, "ec_paramgen_curve:P-256")
        certificate("p384", "P-384 Signer", *ec, "ec_paramgen_curve:P-384")
        certificate("p521", "P-521 Signer", *ec, "ec_paramgen_curve:P-521")
        certificate("tsa", "Test Timestamps", *rsa, section="tsa")
        certificate("mallory", "Mallory", *rsa)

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


def until(year):
    return ["-not_before", "20260101000000Z", "-not_after", "%d0101000000Z" % year]


def trust_files(certificate, sign, token, run, out):
    """The signer's certificate ends in 2030 (so make these before), that of one
    timestamp authority in 2035, others in a hundred years."""
    rsa = ("-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048")
    certificate("short", "Short Signer", *rsa, valid=until(2030))
    certificate("tsa-short", "Short Timestamps", *rsa, section="tsa", valid=until(2035))
    certificate("old", "Expired Signer", *rsa,
                valid=["-not_before", "20100101000000Z", "-not_after", "20110101000000Z"])

    def save(name, data):
        write(os.path.join(out, name + ".pdf"), data)

    def signed(text, who, stamp):
        file, first, second = pdf(text, capacity=4000)
        cms = sign(file[:first] + file[second:], who, "sha256")
        if stamp:
            cms = add_timestamp(cms, stamp(cms[-256:]))
        return embed(file, first, second, cms)

    def fake_token(value):
        """A timestamp made with a certificate that is not meant for it."""
        info = split(split(token(value))[0][1])
        encap = split(split(split(info[1][1])[0][1])[2][1])
        return run("cms", "-sign", "-binary", "-nodetach", "-signer", "short.pem", "-inkey",
                   "short.key", "-md", "sha256", "-outform", "DER", "-nosmimecap",
                   "-econtent_type", "1.2.840.113549.1.9.16.1.4", data=split(encap[1][1])[0][1])

    save("trust-no-timestamp", signed("no timestamp", "short", None))
    save("trust-timestamp", signed("timestamp", "short", token))
    save("trust-expired-before", signed("expired before", "old", token))
    save("trust-fake-timestamp", signed("fake timestamp", "short", fake_token))
    short = signed("short timestamp", "short", lambda value: token(value, "tsa-short"))
    save("trust-short-timestamp", short)
    save("trust-renewed", add_document_timestamp(short, token))
    save("trust-later-timestamp",
         add_document_timestamp(signed("later timestamp", "short", None), token))


def revocation_tools(run):
    write("crl.cnf", b"[ca]\ndefault_ca=d\n[d]\ndatabase=index\ndefault_md=sha256\n"
          b"[plain]\nauthorityKeyIdentifier=keyid\n"
          b"[part]\nissuingDistributionPoint=critical,@point\n"
          b"[point]\nfullname=URI:http://example.test/part.crl\n"
          b"[users]\nissuingDistributionPoint=critical,@only\n[only]\nonlyuser=TRUE\n"
          b"[cas]\nissuingDistributionPoint=critical,@onlyca\n[onlyca]\nonlyCA=TRUE\n")

    def index(revoked):
        """revoked: {certificate: (when, reason)}"""
        lines = ""
        for name in ("short", "tsa", "middle", "below", "stored"):
            if not os.path.exists(name + ".pem"):
                continue
            serial = run("x509", "-in", name + ".pem", "-noout", "-serial").decode().split("=")[1]
            state = "R\t400101000000Z\t%s,%s" % revoked[name] if name in revoked else \
                "V\t400101000000Z\t"
            lines += "%s\t%s\tunknown\t/CN=%s\n" % (state, serial.strip(), name)
        write("index", lines.encode())
        write("index.attr", b"unique_subject = no\n")

    def crl(revoked, made=2028, until=2035, issuer="ca", part="plain"):
        index(revoked)
        run("ca", "-gencrl", "-config", "crl.cnf", "-cert", issuer + ".pem", "-keyfile",
            issuer + ".key", "-crlexts", part, "-crl_lastupdate", "%d0101000000Z" % made,
            "-crl_nextupdate", "%d0101000000Z" % until, "-out", "crl.pem")
        return run("crl", "-in", "crl.pem", "-outform", "DER")

    def ocsp(revoked, signer="responder", *options, issuer="ca", about="short"):
        index(revoked)
        run("ocsp", "-issuer", issuer + ".pem", *options, "-cert", about + ".pem", "-reqout", "request",
            "-no_nonce")
        run("ocsp", "-index", "index", "-CA", issuer + ".pem", "-rsigner", signer + ".pem", "-rkey",
            signer + ".key", "-reqin", "request", "-respout", "response", "-ndays", "3650")
        return open("response", "rb").read()

    return crl, ocsp


def bundle(certificates, lists, ber=False):
    """A PKCS#7 bundle (.p7c), with lengths left open if @ber."""
    def box(tag, *parts):
        body = b"".join(parts)
        return bytes([tag, 0x80]) + body + b"\0\0" if ber else tlv(tag, body)
    signed = box(0x30, b"\x02\x01\x01", b"\x31\0",
                 box(0x30, bytes.fromhex("06092a864886f70d010701")),
                 box(0xA0, *certificates), box(0xA1, *lists) if lists else b"", b"\x31\0")
    return box(0x30, bytes.fromhex("06092a864886f70d010702"), box(0xA0, signed))


def bundle_files(out):
    """Bundles of the files that store_files wrote."""
    def read(name):
        with open(os.path.join(out, "store-" + name + ".der"), "rb") as f:
            return f.read()
    middle, lists = read("middle-certificate"), [read("root-crl"), read("middle-crl")]
    write(os.path.join(out, "store-middle.p7c"), bundle([middle], []))
    write(os.path.join(out, "store-all-ber.p7c"), bundle([middle], lists, ber=True))


def store_files(certificate, sign, token, run, out):
    """A signed file whose certificates say where to ask about them, and the answers."""
    rsa = ("-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048")
    crl, ocsp = revocation_tools(run)
    certificate("middle", "Test Authority", *rsa, section="store_ca", valid=until(2040))
    certificate("stored", "Stored Signer", *rsa, section="store_leaf", valid=until(2030),
                issuer="middle")
    for name, data in {
            "middle-certificate": run("x509", "-in", "middle.pem", "-outform", "DER"),
            "root-crl": crl({}), "middle-crl": crl({}, issuer="middle"),
            "middle-ocsp": ocsp({}, "middle", issuer="middle", about="stored")}.items():
        write(os.path.join(out, "store-" + name + ".der"), data)
    bundle_files(out)
    file, first, second = pdf("to store", capacity=5000)
    cms = sign(file[:first] + file[second:], "stored", "sha256")
    write(os.path.join(out, "store.pdf"),
          embed(file, first, second, add_timestamp(cms, token(cms[-256:]))))


def revocation_files(certificate, sign, token, run, out):
    """Signed files, and revocation data apart from them (*.der)."""
    rsa = ("-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048")
    certificate("short", "Short Signer", *rsa, valid=until(2030))
    certificate("responder", "Test Responder", *rsa, section="responder", valid=until(2040))
    certificate("middle", "Test Authority", *rsa, section="ca", valid=until(2040))
    certificate("below", "Signer Below", *rsa, valid=until(2030), issuer="middle")
    # Another authority with the name of the root.
    run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "fake.key", "-out", "fake.pem",
        "-subj", "/CN=Test Root", "-config", "ext.cnf", "-extensions", "ca", "-days", "36500")
    crl, ocsp = revocation_tools(run)
    late = {"short": ("270601000000Z", "keyCompromise")}
    early = {"short": ("260201000000Z", "superseded")}
    good, revoked = crl({}), crl(late)
    for name, data in {
            "crl-good": good, "crl-revoked": revoked, "crl-revoked-early": crl(early),
            "crl-ended": crl({}, 2026, 2027), "crl-forged": crl(late, issuer="fake"),
            "crl-timestamps": crl({"tsa": ("270601000000Z", "unspecified")}),
            "crl-part": crl({}, part="part"), "crl-part-revoked": crl(late, part="part"),
            "crl-users": crl({}, part="users"), "crl-authorities": crl({}, part="cas"),
            "ocsp-good": ocsp({}), "ocsp-revoked": ocsp(early),
            "ocsp-sha256": ocsp({}, "ca", "-sha256"),
            "ocsp-wrong-signer": ocsp(early, "tsa")}.items():
        write(os.path.join(out, name + ".der"), data)

    def save(name, data):
        write(os.path.join(out, name + ".pdf"), data)

    def signed(text, change=lambda cms: cms, who="short", stamp=False):
        file, first, second = pdf(text, capacity=5000)
        cms = change(sign(file[:first] + file[second:], who, "sha256"))
        if stamp:
            cms = add_timestamp(cms, token(cms[-256:]))
        return embed(file, first, second, cms)

    def resign(data):
        write("attributes", data)
        return run("dgst", "-sha256", "-sign", "short.key", "attributes")

    save("revocation-no-timestamp", signed("no timestamp"))
    save("revocation-timestamp", signed("timestamp", stamp=True))
    save("revocation-list-inside", signed("list inside", lambda cms: add_lists(cms, revoked)))
    save("revocation-adobe", signed("Adobe", lambda cms: add_adobe(cms, ocsp(early), resign)))
    # The certificate between the signer's and the root is only in the DSS.
    between = run("x509", "-in", "middle.pem", "-outform", "DER")
    below = signed("DSS", who="below", stamp=True)
    lists = crl({}, issuer="middle")
    save("revocation-dss", add_dss(below, [between], [ocsp({})], [good, lists]))
    save("revocation-dss-revoked", add_dss(below, [between], [], [
        crl({"middle": ("260201000000Z", "CACompromise")}), lists]))


def add_lists(cms, crl):
    info = split(split(cms)[0][1])
    signed = split(split(info[1][1])[0][1])
    signed.insert(4, (0xA1, crl))
    info[1] = (0xA0, tlv(0x30, join(signed)))
    return tlv(0x30, join(info))


def add_adobe(cms, ocsp, sign):
    """Adobe's attribute with revocation data, which is signed as well."""
    info = split(split(cms)[0][1])
    signed = split(split(info[1][1])[0][1])
    signer = split(split(signed[-1][1])[0][1])
    at = [tag for tag, _ in signer].index(0xA0)
    oid = bytes.fromhex("06092a864886f72f010108")
    value = tlv(0x30, tlv(0xA1, tlv(0x30, ocsp)))
    items = [tlv(t, b) for t, b in split(signer[at][1])] + [tlv(0x30, oid + tlv(0x31, value))]
    attributes = b"".join(sorted(items))
    signer[at] = (0xA0, attributes)
    signer[-1] = (0x04, sign(tlv(0x31, attributes)))
    signed[-1] = (0x31, tlv(0x30, join(signer)))
    info[1] = (0xA0, tlv(0x30, join(signed)))
    return tlv(0x30, join(info))


def add_dss(data, certificates, responses, lists):
    """Append an update with a Document Security Store."""
    previous = int(data[data.rindex(b"startxref") + 9:].split()[0])
    out, offsets, refs = data, [], []
    for group in (certificates, responses, lists):
        refs.append(b"")
        for item in group:
            packed = zlib.compress(item, 9)
            refs[-1] += b"%d 0 R " % (7 + len(offsets))
            offsets.append(len(out))
            out += b"%d 0 obj\n<< /Length %d /Filter /FlateDecode >>\nstream\n%s\nendstream\n" \
                b"endobj\n" % (6 + len(offsets), len(packed), packed)
    root = len(out)
    out += b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R] /SigFlags 3 >>" \
        b" /DSS << /Certs [%s] /OCSPs [%s] /CRLs [%s] >> >>\nendobj\n" % tuple(refs)
    xref = len(out)
    out += b"xref\n1 1\n%010d 00000 n \n7 %d\n" % (root, len(offsets))
    out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
    return out + b"trailer << /Size %d /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (
        7 + len(offsets), previous, xref)


def add_document_timestamp(data, token, capacity=2600):
    """Append an update with a timestamp for everything before it."""
    previous = int(data[data.rindex(b"startxref") + 9:].split()[0])
    objects = {
        1: b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [5 0 R 7 0 R] /SigFlags 3 >> >>",
        7: b"<< /Type /Annot /Subtype /Widget /FT /Sig /T (Timestamp1) /Rect [0 0 0 0]"
           b" /P 3 0 R /V 8 0 R >>",
        8: b"<< /Type /DocTimeStamp /Filter /Adobe.PPKLite /SubFilter /ETSI.RFC3161"
           b" /ByteRange [" + b" " * 40 + b"]\n/Contents <" + b"0" * (2 * capacity) + b"> >>",
    }
    out, offsets = data, {}
    for number, body in objects.items():
        offsets[number] = len(out)
        out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
    xref = len(out)
    out += b"xref\n1 1\n%010d 00000 n \n7 2\n%010d 00000 n \n%010d 00000 n \n" % (
        offsets[1], offsets[7], offsets[8])
    out += b"trailer << /Size 9 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (
        previous, xref)
    first = out.index(b"/Contents <", offsets[8]) + 10
    second = first + 2 * capacity + 2
    numbers = b"0 %d %d %d" % (first, second, len(out) - second)
    out = out.replace(b"[" + b" " * 40 + b"]", b"[" + numbers.ljust(40) + b"]")
    return embed(out, first, second, token(out[:first] + out[second:]))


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
    for part in sys.argv[2:] or ["kinds", "trust", "revocation", "store"]:
        main(part)
