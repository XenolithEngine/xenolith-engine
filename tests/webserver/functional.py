#!/usr/bin/env python3
"""WS-1: real TCP clients and JSON host control, with isolated processes and ephemeral ports."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import os
from pathlib import Path
import selectors
import sys
import socket
import subprocess
import tempfile
import time

CHECKS = 0


def check(value, message):
    global CHECKS
    CHECKS += 1
    if not value:
        raise AssertionError(message)


class Host:
    def __init__(self, binary, config=None, *, args=()):
        self.root = tempfile.TemporaryDirectory(prefix="xl-webserver-")
        if config is not None:
            path = Path(self.root.name) / "config.json"
            backend = os.environ.get("WS_TEST_BACKEND")
            if backend:
                config = dict(config, backend=backend)
            if os.environ.get("WS_TEST_SLOW"):
                config = dict(config, limits={"dbExecutionMs": 30_000,
                    "httpProgressMs": 60_000, **config.get("limits", {})})
            path.write_text(json.dumps(config))
            args = ("--config", str(path))
        self.log = open(Path(self.root.name) / "stderr.log", "w+")
        self.process = subprocess.Popen([str(binary), *args],
                                        cwd=self.root.name, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=self.log,
                                        start_new_session=True)
        self.selector = selectors.DefaultSelector()
        self.selector.register(self.process.stdout, selectors.EVENT_READ)
        self.buffer = b""

    def event(self, expected=None, timeout=30):
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not self.selector.select(remaining):
                raise AssertionError("host event deadline expired; " + self.logs())
            chunk = os.read(self.process.stdout.fileno(), 4096)
            if not chunk:
                raise AssertionError("host stdout closed; " + self.logs())
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b"\n", 1)
        value = json.loads(line)
        if expected:
            check(value.get("event") == expected, f"expected {expected}, received {value}")
        return value

    def send(self, command, **kwargs):
        self.process.stdin.write((json.dumps(dict(command=command, **kwargs)) + "\n").encode())
        self.process.stdin.flush()

    def logs(self):
        self.log.flush()
        self.log.seek(0)
        return self.log.read()[-12000:]

    def finish(self, code=0):
        check(self.process.wait(timeout=10) == code, "unexpected host exit: " + self.logs())

    def close(self):
        if self.process.poll() is None:
            os.killpg(self.process.pid, 9)
            self.process.wait(timeout=10)
        self.selector.close()
        self.process.stdout.close()
        self.process.stdin.close()
        self.log.close()
        self.root.cleanup()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        if args[0] is not None:
            print(self.logs(), file=sys.stderr)
        self.close()


def config(ingress="owned", address="127.0.0.1", **kwargs):
    return dict(ingress=ingress, endpoints=[dict(id="tcp", address=address, port=0)], **kwargs)


def connect(ready, index=0):
    endpoint = ready["endpoints"][index]
    return socket.create_connection((endpoint["address"], endpoint["port"]),
                                    timeout=30 if os.environ.get("WS_TEST_SLOW") else 5)


def receive(client, count):
    out = b""
    while len(out) < count:
        part = client.recv(count - len(out))
        if not part:
            break
        out += part
    return out


def exchange(binary, ingress, address="127.0.0.1"):
    with Host(binary, config(ingress, address)) as host:
        ready = host.event("ready")
        check(ready["tcp"] and not any(ready[k] for k in ("http", "tls", "http3")),
              "capabilities must describe the implementation")
        check(ready["endpoints"][0]["port"] > 0, "port zero must resolve")
        with connect(ready) as client:
            for data in (b"hello", bytes(range(256)) * 64):
                client.sendall(data)
                check(receive(client, len(data)) == data, "TCP echo preserves bytes")
            client.shutdown(socket.SHUT_WR)
            check(client.recv(1) == b"", "half-close flushes output and finishes connection")
        # An abrupt disconnect must not break the listener.
        with connect(ready):
            pass
        with connect(ready) as client:
            client.sendall(b"again")
            check(receive(client, 5) == b"again", "listener survives disconnected peer")
            client.shutdown(socket.SHUT_WR)
            check(client.recv(1) == b"", "second client drains")
        host.send("ping")
        host.event("pong")
        host.send("stop", timeoutMs=1000)
        check(host.event("stopped")["drained"], "normal stop drains")
        host.finish()


def reject(binary, settings, error):
    with Host(binary, settings) as host:
        result = host.event("error")
        check(result["error"] == error, f"wrong startup error: {result}")
        check("endpoints" not in result, "failed start cannot publish partial endpoints")
        host.finish(1)


def http_settings(mode="inline", **kwargs):
    return dict(
        execution=mode,
        connectionWorkers=int(mode == "connection"),
        logicWorkers=2 if mode == "logic" else 0,
        endpoints=[{"id": "http", "protocol": "http", "hosts": ["primary", "secondary"]}],
        httpHosts={"primary": ["one.test", "[::1]"], "secondary": ["two.test:80"]},
        **kwargs,
    )


def http_suite(binary, mode):
    host_line = b"Host: One.Test.\r\n"
    with Host(binary, http_settings(mode, limits={"connectionOutput": 137,
                                                  "httpBufferedBody": 128,
                                                  "httpHeaderMs": 800})) as host:
        ready = host.event("ready")
        endpoint = ready["endpoints"][0]
        check(ready["http"] and endpoint["protocol"] == "http", "HTTP capability published")
        connection = http.client.HTTPConnection(endpoint["address"], endpoint["port"], timeout=5)

        def request(method, target, status, expected=b"", body=None, headers=None):
            connection.request(method, target, body=body,
                               headers={"Host": "one.test"} | (headers or {}))
            response = connection.getresponse()
            check(response.status == status, f"{method} {target}: {response.status} != {status}")
            check(response.read() == expected, f"{method} {target}: unexpected body")
            return response

        try:
            request("GET", "/", 200, b"primary")
            request("GET", "/prefix/%63hild?a=b", 200, b"primary")
            request("GET", "/prefixes", 404)
            request("GET", "http://two.test/?q=a", 200, b"secondary")
            request("GET", "/", 200, b"secondary", headers={"Host": "two.test:80"})
            request("GET", "/", 200, b"primary", headers={"Host": "[0:0:0:0:0:0:0:1]"})
            request("POST", "/bytes", 200, b"abc", body=b"abc")
            request("POST", "/json", 200, b"null", body=b"null")
            request("POST", "/form", 200, b'[["a","x y"],["a","z"]]',
                               body=b"a=x+y&a=%7A")
            check(request("HEAD", "/", 200).getheader("Content-Length") == "7",
                  "HEAD preserves representation length")
            check(request("GET", "/204", 204).getheader("Content-Length") is None,
                  "204 omits framing")
            check(request("GET", "/205", 205).getheader("Content-Length") == "0",
                  "205 explicitly empty")
            request("GET", "/304", 304)
            check(request("OPTIONS", "*", 204).getheader("Allow") is not None, "OPTIONS Allow")
            check(request("DELETE", "/", 405).getheader("Allow") == "GET, HEAD", "method Allow")
        finally:
            connection.close()

        def raw(data, expected):
            with connect(ready) as client:
                client.sendall(data)
                with client.makefile("rb") as reader:
                    line = reader.readline()
                    check(line.startswith(f"HTTP/1.1 {expected} ".encode()), repr(line))
                    while reader.readline() not in (b"", b"\r\n"):
                        pass
                    check(reader.read(1) == b"", "early rejection closed the connection")

        for data, status in (
            (b"GET / HTTP/1.1\r\n\r\n", 400),
            (b"GET / HTTP/1.1\r\n" + host_line * 2 + b"\r\n", 400),
            (b"GET / HTTP/1.1\r\nHost : one.test\r\n\r\n", 400),
            (b"GET / HTTP/1.1\nHost: one.test\n\n", 400),
            (b"GET /%2e%2e HTTP/1.1\r\n" + host_line + b"\r\n", 400),
            (b"GET / HTTP/1.1\r\nHost: two.test:81\r\n\r\n", 421),
            (b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 505),
            (b"GET / HTTP/1.1\r\n" + host_line + b"Upgrade: h2c\r\n\r\n", 501),
            (b"POST /bytes HTTP/1.1\r\n" + host_line +
             b"Content-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n", 400),
            (b"POST /bytes HTTP/1.1\r\n" + host_line + b"Content-Length: 129\r\n\r\n", 413),
            (b"POST /denied HTTP/1.1\r\n" + host_line +
             b"Content-Length: 1\r\nExpect: 100-continue\r\n\r\n", 403),
            (b"POST /bytes HTTP/1.1\r\n" + host_line +
             b"Content-Length: 1\r\nExpect: other\r\n\r\n", 417),
            (b"POST /json HTTP/1.1\r\n" + host_line + b"Content-Length: 16\r\n\r\n"
             b'{"a":1,"a":null}', 400),
            (b"POST /trailers HTTP/1.1\r\n" + host_line +
             b"Transfer-Encoding: chunked\r\nTrailer: Host\r\n\r\n", 400),
        ):
            raw(data, status)

        with connect(ready) as client:
            head = (b"POST /stream HTTP/1.1\r\n" + host_line +
                    b"Transfer-Encoding: chunked\r\nExpect: 100-continue\r\n\r\n")
            for value in head:
                client.sendall(bytes([value]))
            interim = b"HTTP/1.1 100 Continue\r\n\r\n"
            check(receive(client, len(interim)) == interim, "continue precedes upload")
            client.sendall(b'2;a="x"\r\nab\r\n')
            client.sendall(b"1\r\nc\r\n0\r\n\r\n"
                           b"GET / HTTP/1.1\r\nHost: two.test\r\nConnection: close\r\n\r\n")
            with client.makefile("rb") as reader:
                def result():
                    status = reader.readline()
                    check(status.startswith(b"HTTP/1.1 200 "), repr(status))
                    fields = {}
                    for line in reader:
                        if line == b"\r\n":
                            break
                        name, value = line.split(b":", 1)
                        fields[name.lower()] = value.strip()
                    return reader.read(int(fields[b"content-length"]))
                check(result() == b"3:294", "stream callbacks received decoded chunks")
                check(result() == b"secondary", "pipelined response order")
                check(reader.read(1) == b"", "connection close after pipeline")

        with connect(ready) as client:
            client.sendall(b"POST /trailers HTTP/1.1\r\n" + host_line
                           + b"Transfer-Encoding: chunked\r\nTrailer: X-Checksum\r\n"
                           b"Connection: TE, close\r\nTE: trailers\r\n\r\n"
                           b"0\r\nX-Checksum: output\r\n\r\n")
            with client.makefile("rb") as reader:
                data = reader.read()
            check(b"Transfer-Encoding: chunked\r\n" in data
                  and data.endswith(b"6\r\noutput\r\n0\r\nx-result: done\r\n\r\n"),
                  repr(data))

        with connect(ready) as client:
            client.sendall(b"GET /large HTTP/1.1\r\n" + host_line + b"\r\n")
            response = http.client.HTTPResponse(client)
            response.begin()
            check(response.status == 200 and response.length == 256 * 1024, "large output head")
            time.sleep(0.02)
            size = 0
            while piece := response.read(701):
                check(piece == b"x" * len(piece), "partial write preserves payload")
                size += len(piece)
            check(size == 256 * 1024, "large output finishes")

        with connect(ready) as peer:
            peer.sendall(b"GET / HTTP/1.1\r\n" + host_line + b"\r\n")
            peer.shutdown(socket.SHUT_WR)
            response = http.client.HTTPResponse(peer)
            response.begin()
            check(response.read() == b"primary", "half-closed peer gets its response")
            check(peer.recv(1) == b"", "half-closed peer receives EOF")

        raw(b"GET / HTTP/1.1\r\nHost:", 408)
        with connect(ready) as idle, connect(ready) as active:
            active.sendall(b"POST /stream HTTP/1.1\r\n" + host_line +
                           b"Content-Length: 1\r\nExpect: 100-continue\r\n\r\n")
            check(receive(active, 25) == b"HTTP/1.1 100 Continue\r\n\r\n", "request active")
            host.send("stop", timeoutMs=3000)
            check(idle.recv(1) == b"", "graceful stop closes idle HTTP")
            active.sendall(b"x")
            response = http.client.HTTPResponse(active)
            response.begin()
            check(response.read() == b"1:120", "active HTTP request completes during stop")
        check(host.event("stopped")["drained"], "HTTP stop drains")
        host.finish()


def cancel_http_worker(binary):
    with Host(binary, http_settings("logic")) as host:
        ready = host.event("ready")
        with connect(ready) as client:
            client.sendall(b"GET /slow HTTP/1.1\r\nHost: one.test\r\n\r\n"
                           b"GET / HTTP/1.1\r\nHost: one.test\r\n\r\n")
            response = http.client.HTTPResponse(client)
            response.begin()
            check(response.status == 200 and response.read(1) == b"a", "slow response started")
            host.send("stop", timeoutMs=10)
            check(not host.event("timeout")["drained"], "active worker reaches stop deadline")
            check(response.read(1) == b"", "expired producer cannot send late bytes")
        check(host.event("stopped")["drained"], "cancelled worker releases its operation lease")
        host.finish()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file():
        parser.error(f"required host is not built: {binary}")
    for ingress in ("owned", "borrowed"):
        exchange(binary, ingress)
        # Keep a live, half-open client through the stop deadline.
        with Host(binary, config(ingress)) as host:
            ready = host.event("ready")
            with connect(ready) as client:
                client.sendall(b"active")
                check(receive(client, 6) == b"active", "accepted before stopping")
                host.send("stop", timeoutMs=10)
                check(not host.event("timeout")["drained"], "deadline reports incomplete cleanup")
                check(host.event("stopped")["drained"], "forced close eventually drains")
                check(client.recv(1) == b"", "deadline closes active client")
            host.finish()
        with Host(binary, config(ingress)) as host:
            host.event("ready")
            host.process.stdin.close()
            host.event("stopped")
            host.finish()
    with Host(binary, config(limits=dict(connections=1))) as host:
        ready = host.event("ready")
        with connect(ready) as first:
            first.sendall(b"owner")
            check(receive(first, 5) == b"owner", "first connection occupies the slot")
            with connect(ready) as excess:
                check(excess.recv(1) == b"", "connection limit rejects excess client")
            first.sendall(b"alive")
            check(receive(first, 5) == b"alive", "connection limit preserves existing client")
            host.send("stop", timeoutMs=1000)
            first.shutdown(socket.SHUT_WR)
            check(first.recv(1) == b"", "client can finish during graceful stop")
        check(host.event("stopped")["drained"], "graceful stop finishes before deadline")
        host.finish()
    # IPv6 is required when the machine has an IPv6 loopback interface.
    try:
        ipv6 = socket.socket(socket.AF_INET6)
        ipv6.bind(("::1", 0))
    except OSError:
        print("IPv6 loopback unavailable on this host")
    else:
        ipv6.close()
        exchange(binary, "owned", "::1")
    for mode in ("connection", "logic"):
        reject(binary, config(execution=mode), 1)  # InvalidConfig
    for mode in ("inline", "connection", "logic"):
        http_suite(binary, mode)
    cancel_http_worker(binary)
    invalid_hosts = http_settings()
    invalid_hosts["httpHosts"]["secondary"] = ["ONE.TEST:80"]
    reject(binary, invalid_hosts, 1)
    missing_h3_tls = http_settings()
    missing_h3_tls["endpoints"][0].update(
        protocol="http3", tls={"default": {"host": "primary", "identity": "missing"}})
    reject(binary, missing_h3_tls, 1)
    reject(binary, dict(endpoints=[]), 1)  # InvalidConfig
    settings = config()
    settings["endpoints"].append(dict(settings["endpoints"][0]))
    reject(binary, settings, 1)
    with socket.socket() as occupied:
        occupied.bind(("127.0.0.1", 0))
        occupied.listen()
        port = occupied.getsockname()[1]
        settings = config()
        settings["endpoints"][0]["port"] = port
        reject(binary, settings, 5)  # BindFailed
        # The first listener belongs to the failing host; verify rollback releases it while
        # another host stays alive. No Python reservation of an ephemeral server port.
        with Host(binary, config()) as survivor:
            ready = survivor.event("ready")
            settings = config()
            settings["endpoints"].append(dict(id="occupied", address="127.0.0.1", port=port))
            reject(binary, settings, 5)
            with connect(ready) as client:
                client.sendall(b"survivor")
                check(receive(client, 8) == b"survivor", "independent server survives rollback")
                client.shutdown(socket.SHUT_WR)
                check(client.recv(1) == b"", "surviving client drains")
            survivor.send("stop")
            survivor.event("stopped")
            survivor.finish()
    for ingress in ("owned", "borrowed"):
        with Host(binary, config(ingress, limits=dict(connectionOutput=64, serverOutput=48))) as host:
            ready = host.event("ready")
            with connect(ready) as client:
                data = bytes(range(256)) * 128
                client.sendall(data)
                client.shutdown(socket.SHUT_WR)
                check(receive(client, len(data)) == data, "partial writes return TCP credit")
                check(client.recv(1) == b"", "partial writes preserve half-close")
            host.send("stop")
            host.event("stopped")
            host.finish()

    for ingress, wildcard, interface, family in (
        ("owned", "0.0.0.0", "127.0.0.2" if sys.platform.startswith("linux") else "127.0.0.1", socket.AF_INET),
        ("borrowed", "::", "::1", socket.AF_INET6),
    ):
        with socket.socket(family, socket.SOCK_DGRAM) as udp:
            try:
                udp.bind((("::1" if family == socket.AF_INET6 else "127.0.0.1"), 0))
            except OSError:
                if family == socket.AF_INET6:
                    print("IPv6 UDP loopback unavailable on this host")
                    continue
                raise
            udp.settimeout(5)
            settings = config(ingress)
            settings["endpoints"].append(dict(id="udp", address=wildcard, protocol="datagram", maxPayload=64))
            with Host(binary, settings) as host:
                ready = host.event("ready")
                endpoint = ready["endpoints"][1]
                target = (interface, endpoint["port"])
                check(ready["datagram"] and endpoint["protocol"] == "datagram" and endpoint["packetInfo"],
                      "UDP readiness reports metadata capabilities")
                for data in (b"", b"hello udp", bytes(range(64))):
                    udp.sendto(data, target)
                    packet, sender = udp.recvfrom(128)
                    check(packet == data and sender[:2] == target, "UDP boundaries and wildcard reply source")
                udp.sendto(b"x" * 65, target)
                udp.sendto(b"next", target)
                check(udp.recvfrom(128)[0] == b"next", "oversize UDP is truncated once and not echoed")
                burst = {number.to_bytes(2, "big") for number in range(64)}
                for data in burst:
                    udp.sendto(data, target)
                echoed = {udp.recvfrom(128)[0] for _ in burst}
                check(echoed == burst, "UDP receive budget rearms the socket for the next batch")
                with connect(ready) as tcp:
                    tcp.sendall(b"mixed")
                    check(receive(tcp, 5) == b"mixed", "mixed listener still serves TCP")
                    tcp.shutdown(socket.SHUT_WR)
                    check(tcp.recv(1) == b"", "mixed TCP client finishes")
                host.send("stop")
                host.event("stopped")
                host.finish()

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as occupied:
        occupied.bind(("127.0.0.1", 0))
        settings = config()
        settings["endpoints"].append(dict(id="udp-conflict", protocol="datagram",
                                          port=occupied.getsockname()[1]))
        reject(binary, settings, 5)
    for mode, counts in (("connection", dict(connectionWorkers=2)), ("logic", dict(logicWorkers=2))):
        settings = config("borrowed", execution=mode, **counts)
        with Host(binary, settings) as host:
            ready = host.event("ready")
            check(ready[mode + "Worker"], "selected worker policy is available")
            with connect(ready) as client:
                for data in (b"first", bytes(range(256)) * 200, b"last"):
                    client.sendall(data)
                    check(receive(client, len(data)) == data, "worker echo and actual thread roles")
                client.shutdown(socket.SHUT_WR)
                check(client.recv(1) == b"", "worker echo half-close")
            host.send("stop")
            host.event("stopped")
            host.finish()
    with Host(binary, config(execution="connection", connectionWorkers=2,
                             limits=dict(connectionOutput=4096, serverOutput=1024))) as host:
        ready = host.event("ready")

        def exchange_worker(client_id):
            payload = bytes([client_id]) * (128 * 1024)
            with connect(ready) as client:
                client.sendall(payload)
                client.shutdown(socket.SHUT_WR)
                return receive(client, len(payload)) == payload and client.recv(1) == b""

        with ThreadPoolExecutor(max_workers=3) as clients:
            check(all(clients.map(exchange_worker, range(3))),
                  "concurrent owners share bounded TCP credit and preserve all bytes")
        host.send("stop")
        host.event("stopped")
        host.finish()

    settings = dict(logicWorkers=2, endpoints=[
        dict(id="udp", protocol="datagram", datagramDelivery="worker")])
    with Host(binary, settings) as host:
        ready = host.event("ready")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
            udp.settimeout(5)
            target = ("127.0.0.1", ready["endpoints"][0]["port"])
            data = [str(i).encode() for i in range(20)]
            for packet in data:
                udp.sendto(packet, target)
            check([udp.recvfrom(128)[0] for _ in data] == data, "UDP worker FIFO and ingress egress")
        host.send("stop")
        host.event("stopped")
        host.finish()
    print(f"{CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
