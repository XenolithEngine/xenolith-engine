#!/usr/bin/env python3
"""Independent QUIC client for the SDK probe and the embedded server."""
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
from aioquic.buffer import Buffer
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.connection import QuicConnection
from aioquic.quic.events import HandshakeCompleted
from aioquic.quic.packet import pull_quic_header, QuicPacketType, QuicProtocolVersion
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


async def echo(port, config, address="127.0.0.1"):
    async with connect(address, port, configuration=config,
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
        if backend == "runloop":
            backend = "kqueue"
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



class Relay(asyncio.DatagramProtocol):
    def __init__(self, receive):
        self.receive = receive

    def datagram_received(self, data, addr):
        self.receive(data, addr)


async def disrupted(port, ca):
    loop = asyncio.get_running_loop()
    target = ("127.0.0.1", port)
    upstream = None
    local_client = None
    front = None
    remaining = 0
    held = None
    delayed = None
    events = []

    def receive_server(data, _addr):
        if local_client is not None:
            front.sendto(data, local_client)

    def expire_held():
        nonlocal held
        if held is not None:
            upstream.sendto(held)
            held = None

    def receive_client(data, addr):
        nonlocal local_client, remaining, held, delayed
        local_client = addr
        if remaining:
            remaining -= 1
            if remaining == 2:
                events.append("loss")
                return
            if remaining == 1:
                held = data
                delayed = loop.call_later(0.1, expire_held)
                return
            upstream.sendto(data)
            upstream.sendto(data)
            events.append("duplicate")
            if held is not None:
                delayed.cancel()
                expire_held()
                events.append("reorder")
            return
        upstream.sendto(data)

    front, _ = await loop.create_datagram_endpoint(lambda: Relay(receive_client),
                                                   local_addr=("127.0.0.1", 0))
    upstream, _ = await loop.create_datagram_endpoint(lambda: Relay(receive_server),
                                                       remote_addr=target)
    try:
        config = configuration(ca)
        config.original_version = QuicProtocolVersion.VERSION_2
        config.supported_versions = [QuicProtocolVersion.VERSION_2, QuicProtocolVersion.VERSION_1]
        async with connect("127.0.0.1", front.get_extra_info("sockname")[1],
                           configuration=config, create_protocol=Protocol) as client:
            functional.check(client._quic._version == QuicProtocolVersion.VERSION_1,
                             "Version Negotiation to v1")
            old = upstream
            upstream, _ = await loop.create_datagram_endpoint(lambda: Relay(receive_server),
                                                               remote_addr=target)
            functional.check(old.get_extra_info("sockname")[1] !=
                             upstream.get_extra_info("sockname")[1], "new upstream source port")
            old.close()
            remaining = 3
            reader, writer = await client.create_stream()
            body = bytes(range(256)) * 256
            writer.write(body)
            writer.write_eof()
            functional.check(await reader.read() == body, "stream survives rebinding and packet loss")
            functional.check(set(events) == {"loss", "duplicate", "reorder"},
                             "each impairment was delivered")
    finally:
        if delayed is not None:
            delayed.cancel()
        upstream.close()
        front.close()

def initial_only(port, ca, reject_token):
    target = ("127.0.0.1", port)
    client = QuicConnection(configuration=configuration(ca))
    client.connect(target, now=time.monotonic())
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(2)
        data, address = client.datagrams_to_send(now=time.monotonic())[0]
        sock.sendto(data, address)
        retry, _ = sock.recvfrom(2048)
        client.receive_datagram(retry, target, now=time.monotonic())
        functional.check(client._retry_count == 1, "Retry precedes allocation")
        if reject_token:
            token = client._peer_token
            client._peer_token = token[:-1] + bytes([token[-1] ^ 1])
        data, address = client.datagrams_to_send(now=time.monotonic())[0]
        outgoing = pull_quic_header(Buffer(data=data))
        functional.check(outgoing.token == client._peer_token, "second Initial carries fixture token")
        sock.sendto(data, address)
        if reject_token:
            sock.settimeout(0.2)
            try:
                response, _ = sock.recvfrom(2048)
            except TimeoutError:
                functional.check(True, "invalid token has no server handshake")
            else:
                header = pull_quic_header(Buffer(data=response))
                functional.check(header.packet_type == QuicPacketType.RETRY,
                                 f"unexpected response to invalid token: {header.packet_type}")
        else:
            functional.check(bool(sock.recvfrom(2048)[0]), "validated Initial allocated handshake")


async def stop_busy(port, ca, host):
    async with connect("127.0.0.1", port, configuration=configuration(ca)) as client:
        for _ in range(3):
            _, writer = await client.create_stream()
            writer.write(bytes(range(256)) * 256)
            writer.write_eof()
        await asyncio.sleep(0.01)
        host.send("stop", timeoutMs=0)
        host.event("timeout")
        host.event("stopped")

async def idle_release(port, ca):
    initial = configuration(ca)
    initial.idle_timeout = 0.2
    async with connect("127.0.0.1", port, configuration=initial) as client:
        # Hold an application datagram until its connection has been retired.
        quic = client._quic
        token = quic._peer_cid.stateless_reset_token
        quic.send_stream_data(quic.get_next_available_stream_id(), bytes(range(256)), end_stream=True)
        stale, _ = quic.datagrams_to_send(now=time.monotonic())[0]
        await asyncio.sleep(1.5)
        loop = asyncio.get_running_loop()
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.setblocking(False)
            await loop.sock_sendto(sock, stale, ("127.0.0.1", port))
            reset, _ = await asyncio.wait_for(loop.sock_recvfrom(sock, 2048), 2)
            functional.check(len(token) == 16 and reset.endswith(token) and len(reset) < len(stale),
                             "retired CID receives bounded stateless reset")
        await echo(port, configuration(ca))


def integrated(binary, cert, key, ca, wrong_ca):
    def config(mode, address):
        cfg = functional.http_settings(mode)
        if os.environ.get("WS_TEST_BACKEND") == "runloop":
            cfg["ingress"] = "borrowed"
        cfg["tlsIdentities"] = [{"id": "quic", "chain": str(cert), "key": str(key)}]
        binding = {"host": "primary", "identity": "quic"}
        cfg["endpoints"] = [{"id": "quic", "protocol": "quic-test", "address": address,
                             "tls": {"default": binding, "sni": {"localhost": binding}}}]
        return cfg

    async def streams(address, port):
        async def session():
            async with connect(address, port, configuration=configuration(ca),
                               create_protocol=Protocol) as peer:
                functional.check(peer.alpn == ALPN, "integrated QUIC ALPN")
                functional.check(peer._quic._retry_count == 1, "address validated via Retry")

                async def roundtrip(data):
                    reader, writer = await peer.create_stream()
                    writer.write(data)
                    writer.write_eof()
                    functional.check(await reader.read() == data, "simultaneous stream with FIN")

                await asyncio.gather(*(roundtrip(data) for data in (b"", b"test" * 16000,
                                                                    b"second" * 2000)))
                peer.change_connection_id()
                await roundtrip(b"rotated CID")
        await asyncio.wait_for(asyncio.gather(session(), session()), 15)

    for mode in ("inline", "connection", "logic"):
        for address in ("127.0.0.1", "::1"):
            with functional.Host(binary, config(mode, address)) as host:
                ready = host.event("ready")
                functional.check(not ready["http3"], "transport has no HTTP/3 capability")
                try:
                    asyncio.run(streams(address, ready["endpoints"][0]["port"]))
                except Exception as error:
                    raise AssertionError(f"QUIC {mode} at {address}: {error}") from error
                host.send("stop", timeoutMs=8000)
                host.event("stopped")
                host.finish()

    with functional.Host(binary, config("connection", "127.0.0.1")) as host:
        port = host.event("ready")["endpoints"][0]["port"]
        asyncio.run(asyncio.wait_for(disrupted(port, ca), 16))
        host.send("stop", timeoutMs=8000)
        host.event("stopped")
        host.finish()

    cfg = config("connection", "127.0.0.1")
    cfg["limits"] = {"connections": 1, "tlsHandshakes": 1, "tlsHandshakeMs": 300}
    with functional.Host(binary, cfg) as host:
        port = host.event("ready")["endpoints"][0]["port"]
        initial_only(port, ca, reject_token=True)
        initial_only(port, ca, reject_token=False)
        time.sleep(0.55)
        asyncio.run(asyncio.wait_for(echo(port, configuration(ca)), 10))
        host.send("stop", timeoutMs=8000)
        host.event("stopped")
        host.finish()

    cfg = config("logic", "127.0.0.1")
    cfg["limits"] = {"connections": 1}
    with functional.Host(binary, cfg) as host:
        port = host.event("ready")["endpoints"][0]["port"]
        asyncio.run(asyncio.wait_for(idle_release(port, ca), 12))
        host.send("stop", timeoutMs=8000)
        host.event("stopped")
        host.finish()

    cfg = config("connection", "127.0.0.1")
    cfg["limits"] = {"datagramPackets": 1, "datagramBytes": 2048}
    cfg["endpoints"][0]["queuePackets"] = 1
    cfg["endpoints"][0]["queueBytes"] = 1200
    with functional.Host(binary, cfg) as host:
        port = host.event("ready")["endpoints"][0]["port"]
        asyncio.run(asyncio.wait_for(stop_busy(port, ca, host), 10))
        host.finish()

    with functional.Host(binary, config("logic", "127.0.0.1")) as host:
        port = host.event("ready")["endpoints"][0]["port"]
        for bad in (configuration(wrong_ca), configuration(ca, name="wrong.invalid"),
                    configuration(ca, alpn="wrong-alpn")):
            asyncio.run(asyncio.wait_for(reject(port, bad), 12))
        host.send("stop", timeoutMs=8000)
        host.event("stopped")
        host.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=lambda arg: Path(arg).resolve())
    parser.add_argument("--host", type=lambda arg: Path(arg).resolve())
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xl-ws3-ca-") as temp:
        credentials = identity(Path(temp))
        run(args.binary, *credentials)
        if args.host:
            integrated(args.host, *credentials)
    print(f"{functional.CHECKS} checks, 0 failures")
