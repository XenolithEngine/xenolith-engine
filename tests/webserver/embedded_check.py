#!/usr/bin/env python3
"""Run the opt-in webserver extension in a real Xenolith application."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import selectors
import socket
import subprocess
import tempfile
import time

import functional


@contextmanager
def launch(binary, window, native=False, **options):
    env = dict(os.environ, XL_WEBSERVER_TEST="1", **options)
    if not window:
        env["XL_WEBSERVER_NO_WINDOW"] = "1"
    with tempfile.TemporaryFile() as log:
        args = [binary, "--width", "640", "--height", "480"]
        if not native:
            args.append("--headless")
        app = subprocess.Popen(args,
                               env=env, stdout=subprocess.PIPE, stderr=log)
        try:
            with selectors.DefaultSelector() as io:
                io.register(app.stdout, selectors.EVENT_READ)
                pending = b""
                seen = []

                def event(name, timeout=20):
                    nonlocal pending
                    for index, line in enumerate(seen):
                        if line == name or line.startswith(name + b" "):
                            return seen.pop(index).split()
                    deadline = time.monotonic() + timeout
                    while time.monotonic() < deadline:
                        while b"\n" in pending:
                            line, pending = pending.split(b"\n", 1)
                            if line == name or line.startswith(name + b" "):
                                return line.split()
                            if not line.startswith(b"webserver tick"):
                                seen.append(line)
                        if not io.select(max(deadline - time.monotonic(), 0)):
                            break
                        chunk = os.read(app.stdout.fileno(), 4096)
                        if not chunk:
                            break
                        pending += chunk
                    raise AssertionError(f"missing {name!r}")

                yield app, event
        except BaseException:
            log.seek(0)
            print(log.read().decode(errors="replace")[-12000:])
            raise
        finally:
            if app.poll() is None:
                app.kill()
            app.wait(timeout=5)
            app.stdout.close()


def request(port, data):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
        peer.sendall(data)
        return peer.recv(4096)


def run(binary, window, borrowed, force, native=False):
    options = {"XL_WEBSERVER_BORROWED": "1"} if borrowed else {}
    if force:
        options["XL_WEBSERVER_FORCE"] = "1"
    with launch(binary, window, native, **options) as (app, event):
        ready = event(b"webserver ready")
        port, udp = int(ready[2]), int(ready[4])
        if not window:
            event(b"webserver no-window")
        event(b"webserver tick")
        query = b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n"
        for _ in range(12):
            functional.check(b"204" in request(port, query), "embedded request completes")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as peer:
            peer.settimeout(5)
            peer.sendto(b"embedded datagram", ("127.0.0.1", udp))
            functional.check(peer.recv(1024) == b"embedded datagram", "UDP runs on the selected owner")
        event(b"webserver tick")
        with socket.create_connection(("127.0.0.1", port), timeout=5) as active:
            active.sendall(b"POST /hold HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                           b"Connection: close\r\nContent-Length: 2\r\nExpect: 100-continue\r\n\r\na")
            functional.check(b"100 Continue" in active.recv(4096), "request admitted before exit")
            with socket.create_connection(("127.0.0.1", port), timeout=5) as trigger:
                trigger.sendall(b"POST /exit HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                b"Connection: close\r\nContent-Length: 0\r\n\r\n")
                trigger.shutdown(socket.SHUT_WR)
                if not force:
                    event(b"webserver stopping")
                    active.sendall(b"b")
                    active.shutdown(socket.SHUT_WR)
                    response = b""
                    while b"\r\n\r\n" not in response:
                        part = active.recv(4096)
                        if not part:
                            break
                        response += part
                    functional.check(b"204" in response, f"active response drains: {response!r}")
                result = event(b"webserver stop")
                functional.check(result[-1] == (b"0" if force else b"1"), f"shutdown result: {result!r}")
                event(b"webserver drained")
        code = app.wait(timeout=10)
        functional.check(code == 0, f"application exits after drain (exit {code})")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=lambda p: str(Path(p).resolve()))
    parser.add_argument("--native-window", action="store_true")
    args = parser.parse_args()
    for borrowed in (False, True):
        run(args.binary, False, borrowed, False)
        run(args.binary, True, borrowed, True, args.native_window)
    with socket.socket() as occupied:
        occupied.bind(("127.0.0.1", 0))
        occupied.listen()
        with launch(args.binary, False, XL_WEBSERVER_PORT=str(occupied.getsockname()[1])) as (app, event):
            functional.check(event(b"webserver error")[-1] == b"5", "reports bind failure")
            event(b"webserver drained")
            code = app.wait(timeout=10)
            functional.check(code == 0, f"failed startup can drain (exit {code})")
    print(f"SUMMARY: {functional.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
