#!/usr/bin/env python3
"""Drive HTTP/3 over QUIC v1 with verified TLS and no protocol fallback."""
import argparse
import asyncio
import gzip
import json
import os
from pathlib import Path
import subprocess
import tempfile

from aioquic.asyncio import QuicConnectionProtocol, connect
from aioquic.h3.connection import H3Connection, Setting
from aioquic.h3.events import DataReceived, GoAwayReceived, HeadersReceived
from aioquic.quic.events import ConnectionTerminated, ProtocolNegotiated, StreamReset

import brotli

import auth_check as auth
import tls_check as tls
from functional import Host, check
from quic_check import configuration


class H3Client(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.http = None
        self.alpn = None
        self.pending = {}
        self.goaway = asyncio.Queue()
        self.interim = asyncio.Event()

    def quic_event_received(self, event):
        if isinstance(event, ProtocolNegotiated):
            self.alpn = event.alpn_protocol
            self.http = H3Connection(self._quic)
        if isinstance(event, (ConnectionTerminated, StreamReset)):
            for stream, (future, _, _) in list(self.pending.items()):
                if isinstance(event, ConnectionTerminated) or event.stream_id == stream:
                    if not future.done():
                        future.set_exception(ConnectionError(event))
        if self.http is None:
            return
        for part in self.http.handle_event(event):
            if isinstance(part, GoAwayReceived):
                self.goaway.put_nowait(part.stream_id)
            if not isinstance(part, (DataReceived, HeadersReceived)):
                continue
            entry = self.pending.get(part.stream_id)
            if entry is None:
                continue
            future, fields, body = entry
            if isinstance(part, HeadersReceived):
                fields.update(part.headers)
                if dict(part.headers).get(b":status") == b"100":
                    self.interim.set()
            else:
                body.extend(part.data)
            if part.stream_ended and not future.done():
                future.set_result((int(fields[b":status"]), fields, bytes(body)))

    def send(self, path, *, method="GET", authority="one.test", fields=(), body=b"",
             trailers=(), end=True):
        stream = self._quic.get_next_available_stream_id()
        future = asyncio.get_running_loop().create_future()
        self.pending[stream] = (future, {}, bytearray())
        headers = [(b":method", method.encode()), (b":scheme", b"https"),
                   (b":authority", authority.encode()), (b":path", path.encode())] + list(fields)
        if body:
            headers.append((b"content-length", str(len(body)).encode()))
        self.http.send_headers(stream, headers, end_stream=end and not body and not trailers)
        if body:
            self.http.send_data(stream, body, end_stream=end and not trailers)
        if trailers:
            self.http.send_headers(stream, list(trailers), end_stream=end)
        self.transmit()
        return stream, future

    async def request(self, path, **kwargs):
        stream, future = self.send(path, **kwargs)
        try:
            return await asyncio.wait_for(future, 12)
        finally:
            self.pending.pop(stream)

    def reset(self, stream):
        self.pending.pop(stream)[0].cancel()
        self._quic.reset_stream(stream, 0x10C)
        self._quic.stop_stream(stream, 0x10C)
        self.transmit()


async def requests(port, ca, cookie, snapshot, admin):
    tickets = []
    async with connect("127.0.0.1", port, configuration=configuration(ca, "one.test", "h3"),
                       create_protocol=H3Client, session_ticket_handler=tickets.append) as client:
        check(client.alpn == "h3" and client._quic._version == 1, "HTTP/3 over QUIC v1")
        settings = await client.request("/")
        check(settings[0] == 200 and settings[2] == b"primary", "virtual host dispatch")
        settings = client.http.received_settings
        check(settings[Setting.QPACK_MAX_TABLE_CAPACITY] == 4096
              and settings[Setting.QPACK_BLOCKED_STREAMS] == 8, "QPACK limits advertised")
        root, wrong, empty = await asyncio.gather(
            client.request("/"), client.request("/", authority="two.test:443"),
            client.request("/204"))
        check(root[0] == 200 and wrong[0] == 421, "SNI and authority isolation")
        check(empty[0] == 204 and b"content-length" not in empty[1], "204 body omitted")

        stream, _ = client.send("/stream", method="POST", end=False)
        client.reset(stream)
        large, other = await asyncio.gather(client.request("/large"), client.request("/"))
        check(large[2] == b"x" * (256 * 1024) and other[0] == 200,
              "reset does not disrupt concurrent requests and backpressured output")
        stream, future = client.send("/stream", method="POST", end=False)
        client.http.send_data(stream, b"", end_stream=True)
        client.transmit()
        check((await asyncio.wait_for(future, 12))[2] == b"0:0", "empty DATA and FIN")
        client.pending.pop(stream)

        data = bytes(range(251)) * 1024
        for codec, encode, decode in ((b"gzip", gzip.compress, gzip.decompress),
                                      (b"br", brotli.compress, brotli.decompress)):
            code, headers, body = await client.request(
                "/compressed", fields=[(b"accept-encoding", codec)])
            check(code == 200 and headers[b"content-encoding"] == codec
                  and b"transfer-encoding" not in headers and decode(body) == b"x" * (256 * 1024),
                  f"streamed {codec!r} response")
            # Keep the encoded request under the expansion limit while exercising streaming.
            payload = data[:1024]
            code, _, body = await client.request("/stream", method="POST", body=encode(payload),
                                                 fields=[(b"content-encoding", codec)])
            check(code == 200 and body == f"{len(payload)}:{sum(payload)}".encode(),
                  f"streamed {codec!r} request")
            code, _, body = await client.request("/stream", method="POST",
                                                 body=encode(b"x" * (128 * 1024)),
                                                 fields=[(b"content-encoding", codec)])
            check(code == 413 and not body, f"{codec!r} expansion limit")

        code, fields, body = await client.request("/trailers", method="POST", body=b"input",
                                                  fields=[(b"te", b"trailers")],
                                                  trailers=[(b"x-checksum", b"output")])
        check(code == 200 and fields.get(b"x-result") == b"done" and body == b"output",
              "request and response trailers")

        credentials = [(b"cookie", cookie.encode()), (b"x-csrf-token", snapshot["csrfToken"].encode())]
        admin_cookie, admin_snapshot = admin
        current, privileged, anonymous = await asyncio.gather(
            client.request("/auth/session", fields=credentials),
            client.request("/auth/session", fields=[(b"cookie", admin_cookie.encode())]),
            client.request("/auth/session"))
        check(current[0] == privileged[0] == 200 and anonymous[0] == 401,
              "separate sessions on concurrent HTTP/3 streams")
        check(json.loads(current[2])["userId"] == snapshot["userId"]
              and json.loads(privileged[2])["userId"] == admin_snapshot["userId"]
              and snapshot["userId"] != admin_snapshot["userId"],
              "HTTPS cookies retain distinct users over HTTP/3")
        code, _, body = await client.request("/items", method="POST", body=b'{"owner":1}',
                                             fields=[(b"content-type", b"application/json")])
        check(code in (200, 201), f"HTTP/3 Resource create ({code}, {body!r})")
        item = json.loads(body)["result"]["__oid"]
        path = f"/items/id{item}/attachment"
        upload = b"\x00HTTP/3 fixture" * 16384
        code, _, result = await client.request(path, method="PUT", body=upload,
                                                fields=credentials + [(b"content-type",
                                                                       b"application/octet-stream")])
        check(code == 200, f"HTTP/3 Resource upload ({code}, {result!r})")
        code, _, result = await client.request(path, fields=credentials)
        check(code == 200 and result == upload, "download the uploaded Resource file")
        code, _, _ = await client.request("/auth/logout", method="POST",
                                          fields=credentials + [(b"origin", b"https://one.test")])
        check(code == 204, "revoke the HTTPS session over HTTP/3")
        check(not tickets, "server issues no tickets to enable 0-RTT resumption")


async def drain(host, port, ca):
    async with connect("127.0.0.1", port, configuration=configuration(ca, "one.test", "h3"),
                       create_protocol=H3Client) as client:
        stream, response = client.send("/stream", method="POST",
                                       fields=[(b"expect", b"100-continue")], end=False)
        await asyncio.wait_for(client.interim.wait(), 5)
        host.send("stop")
        initial = await asyncio.wait_for(client.goaway.get(), 5)
        final = await asyncio.wait_for(client.goaway.get(), 5)
        check(initial == (1 << 62) - 4 and stream < final < initial,
              "graceful stop sends both GOAWAY boundaries")
        client.http.send_data(stream, b"abc", end_stream=True)
        client.transmit()
        check((await asyncio.wait_for(response, 5))[2] == b"3:294",
              "active request completes during graceful drain")
        client.pending.pop(stream)
        await asyncio.wait_for(client.wait_closed(), 5)
    check(host.event("stopped")["drained"], "HTTP/3 connections drain before the deadline")
    host.finish()


def run(binary, curl, root, ca, ids, mode):
    cfg = auth.settings(root / f"{mode}.sqlite", mode, ids)
    if os.environ.get("WS_TEST_BACKEND") == "runloop":
        cfg["ingress"] = "borrowed"
    cfg["limits"]["connectionOutput"] = 4096
    blobs, staging = root / f"{mode}-blobs", root / f"{mode}-staging"
    blobs.mkdir(mode=0o700)
    staging.mkdir(mode=0o700)
    cfg["databases"][0].update(resourceFixture=True, storage=dict(root=str(blobs),
                                                                  stagingRoot=str(staging)))
    cfg["hostResources"] = {"primary": [{"path": "/items", "scheme": "items"}]}
    https = cfg["endpoints"][1]
    https["advertiseHttp3Endpoint"] = "h3"
    quic = dict(https, id="h3", protocol="http3")
    quic.pop("advertiseHttp3Endpoint")
    quic["sharePortWithHttps"] = "tls"
    cfg["endpoints"].append(quic)
    with Host(binary, cfg) as host:
        ready = host.event("ready")
        txt, udp = ready["endpoints"][1:]
        port = udp["port"]
        check(ready["http3"] and udp["protocol"] == "http3" and port == txt["port"],
              "HTTP/3 capability and shared ephemeral port")
        ctx = tls.context(ca)
        status, response, _ = auth.call(ready, ctx, "/auth-fixture/seed")
        check(status == 204 and response.getheader("Alt-Svc") == f'h3=":{port}"; ma=3600',
              "HTTPS advertises the bound port for the same host")
        cookie, snapshot, _ = auth.session(auth.login(ready, ctx))
        privileged, admin_snapshot, _ = auth.session(auth.login(ready, ctx, user="admin"))
        asyncio.run(asyncio.wait_for(
            requests(port, ca, cookie, snapshot, (privileged, admin_snapshot)), 50))
        check(auth.call(ready, ctx, "/auth/session", cookie=cookie)[0] == 401,
              "HTTP/3 logout invalidates the HTTPS session")
        if curl:
            subprocess.run([curl, "curl_h3_loopback"], check=True,
                           env=dict(os.environ, WS_CURL_PORT=str(port),
                                    WS_CURL_CA=str(ca)), timeout=20)
        asyncio.run(drain(host, port, ca))


def separate_ports(binary, ca, ids):
    cfg = tls.settings("inline", ids)
    https = cfg["endpoints"][1]
    cfg["endpoints"].append(dict(https, id="h3", protocol="http3"))
    https["advertiseHttp3Endpoint"] = "h3"
    with Host(binary, cfg) as host:
        ready = host.event("ready")
        tcp, udp = ready["endpoints"][1:]
        port = udp["port"]
        ctx = tls.context(ca)
        # Both ephemeral bindings may happen to use the same numeric port.
        check(bool(tcp["port"] and port), "TCP and UDP expose their independently bound ports")
        _, response, _ = auth.call(ready, ctx, "/")
        check(response.getheader("Alt-Svc") == f'h3=":{port}"; ma=3600',
              "Alt-Svc uses the UDP binding")
        with tls.secure(ready, ctx) as peer:
            response = tls.request(peer, authority="alias.test")
            check(response.status == 200 and response.getheader("Alt-Svc") is None,
                  "Alt-Svc requires a certificate covering the request authority")
            response.read()
        auth.stop(host)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("host")
    parser.add_argument("--curl")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as path:
        root = Path(path).resolve()
        ca, _, ids = tls.identities(root)
        separate_ports(Path(args.host).resolve(), ca, ids)
        for mode in ("inline", "connection", "logic"):
            run(Path(args.host).resolve(), args.curl, root, ca, ids, mode)
    from functional import CHECKS
    print(f"SUMMARY: {CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
