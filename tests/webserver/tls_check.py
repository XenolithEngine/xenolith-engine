#!/usr/bin/env python3
"""Independent TLS and HTTP content-coding client for WS-5."""
import argparse
from datetime import datetime, timedelta, timezone
import gzip
import http.client
import ipaddress
from pathlib import Path
import random
import ssl
import tempfile
import zlib

import brotli
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

import functional as fixture
from functional import Host, check, connect


def identities(path):
    now = datetime.now(timezone.utc)

    def name(text):
        return x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, text)])

    def key():
        return ec.generate_private_key(ec.SECP256R1())

    def cert(subject, issuer, private, signing, ca, names=()):
        builder = (x509.CertificateBuilder().subject_name(name(subject)).issuer_name(name(issuer))
                   .public_key(private.public_key()).serial_number(x509.random_serial_number())
                   .not_valid_before(now - timedelta(minutes=1))
                   .not_valid_after(now + timedelta(days=1))
                   .add_extension(x509.BasicConstraints(ca=ca, path_length=None), critical=True)
                   .add_extension(x509.SubjectKeyIdentifier.from_public_key(private.public_key()),
                                  critical=False)
                   .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(
                       signing.public_key()), critical=False)
                   .add_extension(x509.KeyUsage(digital_signature=True, content_commitment=False,
                                               key_encipherment=False, data_encipherment=False,
                                               key_agreement=False, key_cert_sign=ca, crl_sign=ca,
                                               encipher_only=False, decipher_only=False), critical=True))
        if names:
            builder = builder.add_extension(x509.SubjectAlternativeName(list(names)), critical=False)
        return builder.sign(signing, hashes.SHA256()).public_bytes(serialization.Encoding.PEM)

    root_key, intermediate_key, wrong = key(), key(), key()
    root = path / "root.pem"
    root.write_bytes(cert("Root", "Root", root_key, root_key, True))
    other = path / "other.pem"
    other.write_bytes(cert("Other", "Other", wrong, wrong, True))
    intermediate = cert("Issuer", "Root", intermediate_key, root_key, True)
    result = []
    for host in ("one.test", "two.test"):
        leaf_key = key()
        names = [x509.DNSName(host)]
        if host == "one.test":
            names.append(x509.IPAddress(ipaddress.ip_address("127.0.0.1")))
        chain = path / f"{host}.pem"
        chain.write_bytes(cert(host, "Issuer", leaf_key, intermediate_key, False, names)
                          + intermediate)
        private = path / f"{host}.key"
        private.write_bytes(leaf_key.private_bytes(serialization.Encoding.PEM,
                                                  serialization.PrivateFormat.PKCS8,
                                                  serialization.NoEncryption()))
        result.append(dict(id=host, chain=str(chain), key=str(private)))
    return root, other, result


def settings(mode, ids, **limits):
    first, second = [dict(host=host, identity=identity["id"])
                     for host, identity in zip(("primary", "secondary"), ids)]
    host = fixture.http_settings(mode, limits=dict(connectionOutput=137, **limits))
    host["httpHosts"] = {"primary": ["one.test", "alias.test", "127.0.0.1"],
                         "secondary": ["two.test:443"]}
    host["tlsIdentities"] = ids
    host["endpoints"].append(dict(id="tls", protocol="https", hosts=["primary", "secondary"],
                                  tls={"default": first, "sni": {"one.test": first,
                                                                 "two.test": second, "wrong.test": first}}))
    return host


def context(root, alpn=("http/1.1",), version=ssl.TLSVersion.TLSv1_3):
    ctx = ssl.create_default_context(cafile=str(root))
    ctx.minimum_version = ctx.maximum_version = version
    if alpn:
        ctx.set_alpn_protocols(alpn)
    return ctx


def secure(ready, ctx, name="one.test"):
    raw = connect(ready, 1)
    try:
        return ctx.wrap_socket(raw, server_hostname=name, suppress_ragged_eofs=False)
    except BaseException:
        raw.close()
        raise


def refused(ready, ctx, name, reason):
    try:
        with secure(ready, ctx, name):
            check(False, reason)
    except ssl.SSLError:
        check(True, reason)


def request(peer, method="GET", path="/", authority="one.test", headers=(), body=b""):
    fields = [("Host", authority), *headers]
    wire = f"{method} {path} HTTP/1.1\r\n".encode()
    wire += b"".join(f"{k}: {v}\r\n".encode() for k, v in fields) + b"\r\n"
    peer.sendall(wire + body)
    result = http.client.HTTPResponse(peer, method=method)
    result.begin()
    return result


def roundtrip(peer, path="/", authority="one.test"):
    response = request(peer, path=path, authority=authority)
    return response.status, response.read()


def negotiated(ready, ctx, root, mode):
    with secure(ready, ctx) as peer:
        check(peer.version() == "TLSv1.3" and peer.selected_alpn_protocol() == "http/1.1",
              f"{mode} negotiated TLS 1.3 and H1")
        check(roundtrip(peer) == (200, b"primary"), "SNI primary")
        check(roundtrip(peer, authority="alias.test") == (200, b"primary"), "host alias")
        check(roundtrip(peer, "https://two.test/")[0] == 421, "absolute authority cannot switch host")
    with secure(ready, ctx, "two.test") as peer:
        check(roundtrip(peer, authority="two.test") == (200, b"secondary"), "SNI secondary")
    with secure(ready, context(root, ()), "127.0.0.1") as peer:
        check(peer.selected_alpn_protocol() is None, "client omits ALPN")
        check(roundtrip(peer, authority="127.0.0.1") == (200, b"primary"), "default identity")


def codecs(ready, ctx):
    sample = random.Random(47).randbytes(70 * 1024)
    for encoding, pack, unpack in (("gzip", gzip.compress, gzip.decompress),
                                   ("br", brotli.compress, brotli.decompress)):
        for encrypted in (False, True):
            with (secure(ready, ctx) if encrypted else connect(ready)) as peer:
                response = request(peer, path="/compressed",
                                   headers=[("Accept-Encoding", encoding)])
                check(response.status == 200 and response.getheader("Content-Encoding") == encoding
                      and response.getheader("Transfer-Encoding") == "chunked"
                      and response.getheader("Content-Length") is None
                      and unpack(response.read()) == b"x" * (256 * 1024), "encoded response")
                encoded = pack(sample)
                response = request(peer, "POST", "/stream", headers=[
                    ("Content-Encoding", encoding), ("Content-Length", str(len(encoded)))],
                    body=encoded)
                expected = f"{len(sample)}:{sum(sample)}".encode()
                check(response.status == 200 and response.read() == expected,
                      "streamed input exceeds buffered-body limit")
                framing = b"".join(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n"
                                   for chunk in (encoded[i:i+117] for i in range(0, len(encoded), 117)))
                response = request(peer, "POST", "/stream", headers=[
                    ("Content-Encoding", encoding), ("Transfer-Encoding", "chunked")],
                    body=framing + b"0\r\n\r\n")
                check(response.status == 200 and response.read() == expected, "chunked coded input")
            with (secure(ready, ctx) if encrypted else connect(ready)) as peer:
                response = request(peer, path="/flush", headers=[("Accept-Encoding", encoding)])
                decoder = zlib.decompressobj(31) if encoding == "gzip" else brotli.Decompressor()
                decode = decoder.decompress if encoding == "gzip" else decoder.process
                def chunk():
                    size = int(response.fp.readline(), 16)
                    data = response.fp.read(size)
                    check(response.fp.read(2) == b"\r\n", "valid chunk delimiter")
                    return size, data

                size, data = chunk()
                check(size > 0 and decode(data) == b"abc", "incremental flush before producer EOF")
                rest = b""
                while True:
                    size, data = chunk()
                    if not size:
                        break
                    rest += decode(data)
                check(rest == b"def", "encode finish")
                response.close()
        for data, status in ((pack(b"x" * (128 * 1024)), 413), (pack(b"hello")[:-1], 400),
                             (pack(b"hello") + b"junk", 400)):
            with secure(ready, ctx) as peer:
                response = request(peer, "POST", "/stream", headers=[
                    ("Content-Encoding", encoding), ("Content-Length", str(len(data)))], body=data)
                check(response.status == status and response.read() == b"", "invalid coded input")
    with secure(ready, ctx) as peer:
        encoded = gzip.compress(b"hello") + gzip.compress(b"world")
        response = request(peer, "POST", "/bytes", headers=[
            ("Content-Encoding", "gzip"), ("Content-Length", str(len(encoded)))], body=encoded)
        check(response.status == 200 and response.read() == b"helloworld", "concatenated gzip members")
        response = request(peer, path="/large", headers=[("Accept-Encoding", "br")])
        check(response.getheader("Content-Encoding") is None
              and response.read() == b"x" * (256 * 1024), "compression requires opt-in")
    with secure(ready, ctx) as peer:
        payload = gzip.compress(b"hello")
        framed = (f"{len(payload):x}\r\n".encode() + payload
                  + b"\r\n0\r\nX-Checksum: output\r\n\r\n")
        response = request(peer, "POST", "/trailers", headers=[
            ("Accept-Encoding", "br"), ("Content-Encoding", "gzip"),
            ("Transfer-Encoding", "chunked"), ("Trailer", "X-Checksum"),
            ("Connection", "TE"), ("TE", "trailers")], body=framed)
        check(response.status == 200 and response.getheader("Content-Encoding") == "br"
              and response.getheader("Trailer") == "x-result", "coded response announces trailers")
        encoded = bytearray()
        while size := int(response.fp.readline(), 16):
            encoded += response.fp.read(size)
            check(response.fp.read(2) == b"\r\n", "coded data chunk delimiter")
        check(response.fp.readline() == b"x-result: done\r\n"
              and response.fp.readline() == b"\r\n"
              and brotli.decompress(bytes(encoded)) == b"output",
              "codec finishes before HTTP trailers")
        response.close()
    with secure(ready, ctx) as peer:
        for value, codec in (("gzip;q=0.1, br;q=0.2", "br"), ("gzip;q=0.4, *;q=0", "gzip"),
                             ("identity;q=1, br;q=0.2", None), ("", None)):
            response = request(peer, "HEAD", "/compressed", headers=[("Accept-Encoding", value)])
            check(response.status == 200 and response.getheader("Content-Encoding") == codec
                  and response.getheader("Vary") == "Accept-Encoding" and response.read() == b"",
                  f"HEAD negotiation for {value}")
        response = request(peer, "HEAD", "/compressed", headers=[("Accept-Encoding", "*;q=0")])
        check(response.status == 406, "no acceptable representation")
        response.read()
        response = request(peer, "POST", "/stream", headers=[("Content-Encoding", "gzip, br")])
        check(response.status == 415 and response.getheader("Accept-Encoding") == "gzip, br",
              "unsupported encoding is rejected before body")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="xl-ws5-") as tmp:
        root, other, ids = identities(Path(tmp))
        ctx = context(root)
        for mode in ("inline", "connection", "logic"):
            with Host(binary, settings(mode, ids, httpBufferedBody=1024)) as server:
                ready = server.event("ready")
                check(ready["http"] and ready["tls"] and ready["compression"]
                      and ready["endpoints"][1]["protocol"] == "https", "TLS readiness")
                negotiated(ready, ctx, root, mode)
                codecs(ready, ctx)
                with secure(ready, ctx) as peer:
                    response = request(peer, headers=[("Connection", "close")])
                    check(response.read() == b"primary", "final TLS response")
                    check(peer.recv(1) == b"", "authenticated close_notify")
                    peer.unwrap().close()
                server.send("stop")
                server.event("stopped")
                server.finish()
        with Host(binary, settings("inline", ids)) as server:
            ready = server.event("ready")
            refused(ready, context(root, ("h2",)), "one.test", "h2-only ALPN")
            refused(ready, context(root, version=ssl.TLSVersion.TLSv1_2), "one.test", "TLS 1.2")
            refused(ready, ctx, "unknown.test", "unknown SNI")
            refused(ready, context(other), "one.test", "untrusted CA")
            refused(ready, ctx, "wrong.test", "valid CA with wrong hostname")
            server.send("stop")
            server.event("stopped")
            server.finish()
        with Host(binary, settings("inline", ids, tlsHandshakes=1, tlsHandshakeMs=800)) as server:
            ready = server.event("ready")
            with connect(ready, 1) as stalled:
                try:
                    with secure(ready, ctx):
                        check(False, "handshake slots exhausted")
                except (ssl.SSLError, ConnectionError):
                    check(True, "handshake slots exhausted")
                check(stalled.recv(1) == b"", "handshake deadlines release the slot")
            with secure(ready, ctx) as peer:
                check(roundtrip(peer)[0] == 200, "expired slot reused")
            with connect(ready, 1):
                server.send("stop")
                server.event("stopped")
            server.finish()
        with Host(binary, settings("inline", ids, httpCodecMemory=64)) as server:
            ready = server.event("ready")
            with secure(ready, ctx) as peer:
                compressed = gzip.compress(b"hello")
                peer.sendall(b"POST /stream HTTP/1.1\r\nHost: one.test\r\n"
                             b"Content-Encoding: gzip\r\nExpect: 100-continue\r\n"
                             + f"Content-Length: {len(compressed)}\r\n\r\n".encode())
                with peer.makefile("rb") as reader:
                    check(reader.readline().startswith(b"HTTP/1.1 503 "),
                          "codec budget precedes 100")
            server.send("stop")
            server.event("stopped")
            server.finish()
        broken = [dict(ids[0], key=ids[1]["key"]), ids[1]]
        fixture.reject(binary, settings("inline", broken), 6)
    print(f"{fixture.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
