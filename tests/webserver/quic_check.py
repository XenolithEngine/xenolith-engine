#!/usr/bin/env python3
"""Independent QUIC v1 client for the WS-3 TLS and stream probe."""
import argparse
import asyncio
from datetime import datetime, timedelta, timezone
from pathlib import Path
import os
import socket
import ssl
import tempfile
import time

from aioquic.asyncio import connect, QuicConnectionProtocol
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.connection import QuicConnection
from aioquic.quic.events import HandshakeCompleted
from aioquic.quic.packet import QuicProtocolVersion
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

import functional

ALPN = "stappler-ws3-quic/1"


def identity(root):
    now = datetime.now(timezone.utc)

    def cert(subject, key, name, signer):
        return (x509.CertificateBuilder()
                .subject_name(subject).issuer_name(name).public_key(key.public_key())
                .serial_number(x509.random_serial_number())
                .not_valid_before(now - timedelta(minutes=1))
                .not_valid_after(now + timedelta(days=1)))

    def authority(name):
        subject = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, name)])
        key = ec.generate_private_key(ec.SECP256R1())
        ca = (cert(subject, key, subject, key)
              .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
              .sign(key, hashes.SHA256()))
        path = root / f"{name}.pem"
        path.write_bytes(ca.public_bytes(serialization.Encoding.PEM))
        return subject, key, path

    ca_name, ca_key, ca_path = authority("ws3-ca")
    _, _, wrong_path = authority("ws3-wrong-ca")
    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, "localhost")])
    leaf = (cert(subject, key, ca_name, ca_key)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName("localhost")]), critical=False)
            .sign(ca_key, hashes.SHA256()))
    cert_path = root / "leaf.pem"
    cert_path.write_bytes(leaf.public_bytes(serialization.Encoding.PEM))
    key_path = root / "key.pem"
    key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM,
                                          serialization.PrivateFormat.PKCS8,
                                          serialization.NoEncryption()))
    return cert_path, key_path, ca_path, wrong_path


def configuration(ca, name="localhost", alpn=ALPN):
    return QuicConfiguration(
        is_client=True, alpn_protocols=[alpn], server_name=name,
        verify_mode=ssl.CERT_REQUIRED, cafile=str(ca), idle_timeout=3,
        supported_versions=[QuicProtocolVersion.VERSION_1],
    )


class Protocol(QuicConnectionProtocol):
    alpn = None

    def quic_event_received(self, event):
        if isinstance(event, HandshakeCompleted):
            self.alpn = event.alpn_protocol
        super().quic_event_received(event)


async def echo(port, config):
    async with connect("127.0.0.1", port, configuration=config,
                       create_protocol=Protocol) as peer:
        functional.check(peer.alpn == ALPN, "test ALPN negotiated")
        reader, writer = await peer.create_stream()
        request = bytes(range(256)) * 256
        writer.write(request[:453])
        writer.write(request[453:])
        writer.write_eof()
        functional.check(await reader.read() == request, "verified QUIC stream bytes and FIN")


async def reject(port, config):
    try:
        async with connect("127.0.0.1", port, configuration=config):
            raise AssertionError("QUIC accepted invalid TLS configuration")
    except ConnectionError:
        functional.check(True, "invalid TLS configuration rejected")


def run(binary, cert, key, ca, wrong_ca):
    def probe():
        backend = os.environ.get("WS_TEST_BACKEND")
        return functional.Host(binary, args=(str(cert), str(key), *([backend] if backend else [])))

    with probe() as host:
        host.event("ready")
        host.send("stop")
        host.event("stopped")
        host.finish()

    with probe() as host:
        port = host.event("ready")["port"]
        client = QuicConnection(configuration=configuration(ca))
        target = ("127.0.0.1", port)
        client.connect(target, now=time.monotonic())
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
            for data, address in client.datagrams_to_send(now=time.monotonic()):
                udp.sendto(data, address)
            host.event("initial")
            host.send("stop")
            host.event("destroyed")
            host.event("stopped")
        host.finish()

    with probe() as host:
        port = host.event("ready")["port"]
        asyncio.run(asyncio.wait_for(echo(port, configuration(ca)), 12))
        host.event("initial")
        host.event("handshake")
        host.event("stream")
        host.send("stop")
        host.event("destroyed")
        host.event("stopped")
        host.finish()

    for config in (configuration(wrong_ca), configuration(ca, name="wrong.invalid"),
                   configuration(ca, alpn="wrong-alpn")):
        with probe() as host:
            port = host.event("ready")["port"]
            asyncio.run(asyncio.wait_for(reject(port, config), 12))
            host.send("stop")
            host.event("initial")
            host.event("destroyed")
            host.event("stopped")
            host.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=lambda arg: Path(arg).resolve())
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xl-ws3-ca-") as temp:
        run(args.binary, *identity(Path(temp)))
    print(f"{functional.CHECKS} checks, 0 failures")
