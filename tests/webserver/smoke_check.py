#!/usr/bin/env python3
"""Exercise HTTP, HTTPS and HTTP/3 in each execution mode and verify diagnostics."""
import argparse
import asyncio
import os
import socket
import struct
from pathlib import Path
import subprocess
import tempfile

from aioquic.asyncio import connect as connect_quic

import functional
from functional import Host, check
from h3_check import H3Client
from quic_check import configuration
import tls_check as tls

BACKENDS = {"uring": 1, "epoll": 2, "kqueue": 16, "runloop": 32}


async def multiplex(port, ca):
    async with connect_quic("127.0.0.1", port, configuration=configuration(ca, "one.test", "h3"),
                            create_protocol=H3Client) as client:
        check(client.alpn == "h3", "aioquic negotiated H3")
        first, second = await asyncio.gather(client.request("/"), client.request("/204"))
        check(first[0] == 200 and second[0] == 204, "concurrent H3 smoke requests")


def run(binary, curl, ca, ids, mode):
    config = tls.settings(mode, ids)
    config["diagnostics"] = True
    backend = os.environ.get("WS_TEST_BACKEND")
    if backend == "runloop":
        config["ingress"] = "borrowed"
    config["endpoints"].append(dict(config["endpoints"][1], id="h3", protocol="http3"))
    traces = []
    with Host(binary, config) as host:
        def event(expected):
            while True:
                value = host.event()
                if value["event"] == "request-completed":
                    traces.append(value)
                else:
                    check(value["event"] == expected, f"expected {expected}, got {value}")
                    return value

        ready = event("ready")
        check(ready["http"] and ready["tls"] and ready["http3"], "required capabilities ready")
        if backend:
            check(ready["backend"] == BACKENDS[backend], "selected reactor is in use")
        host.send("ping")
        event("pong")
        with functional.connect(ready) as peer:
            for _ in range(2):
                response = tls.request(peer, headers=[("Cookie", "private-canary=hidden")])
                check(response.status == 200 and response.read() == b"primary", "HTTP keep-alive")
        with tls.secure(ready, tls.context(ca)) as peer:
            response = tls.request(peer, path="/204")
            check(response.status == 204 and not response.read(), "verified TLS HTTP/1.1")
        with functional.connect(ready) as peer:
            peer.sendall(b"POST /bytes HTTP/1.1\r\nHost: one.test\r\n"
                         b"Content-Length: 20\r\nExpect: 100-continue\r\n\r\nx")
            check(b"100 Continue" in functional.receive(peer, len(b"HTTP/1.1 100 Continue\r\n\r\n")),
                  "partial request admitted before disconnect")
            host.send("stats")
            check(event("stats")["stats"]["requests"] == 1, "active request is visible")
            peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        port = ready["endpoints"][2]["port"]
        asyncio.run(asyncio.wait_for(multiplex(port, ca), 15))
        if mode == "inline":
            subprocess.run([curl, "curl_h3_loopback"],
                           env=dict(os.environ, WS_CURL_PORT=str(port), WS_CURL_CA=str(ca)),
                           check=True, timeout=25)
        host.send("stop")
        stopped = event("stopped")
        host.finish()
        check(all(value == 0 for value in stopped["stats"].values()), "drain releases all credits")
    pairs = {(item["connectionId"], item["requestId"]) for item in traces}
    check(len(traces) == (8 if mode == "inline" else 6) and len(pairs) == len(traces),
          "one terminal event for each request")
    http = [item for item in traces if item["endpoint"] == "http" and not item["cancelled"]]
    check(len(http) == 2 and http[0]["connectionId"] == http[1]["connectionId"],
          f"keep-alive requests share a connection ID: {http}")
    h3 = [item for item in traces if item["endpoint"] == "h3"]
    check(len(h3) >= 2 and h3[0]["connectionId"] == h3[1]["connectionId"],
          "parallel H3 streams have distinct request IDs on one connection")
    check(sum(item["cancelled"] for item in traces) == 1, f"disconnect produces one cancellation: {traces}")
    fields = {"event", "connectionId", "requestId", "endpoint", "protocol", "responseStatus", "cancelled"}
    check(all(item.keys() == fields for item in traces), "diagnostic payload contains no request data")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("host", type=lambda path: Path(path).resolve())
    parser.add_argument("curl", type=lambda path: str(Path(path).resolve()))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as path:
        ca, _, ids = tls.identities(Path(path))
        for mode in ("inline", "connection", "logic"):
            run(args.host, args.curl, ca, ids, mode)
    print(f"SUMMARY: {functional.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
