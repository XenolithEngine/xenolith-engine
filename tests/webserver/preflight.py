#!/usr/bin/env python3
"""Verify native execution, test-client dependencies and SDK curl HTTP/3 support."""
import argparse
import os
import subprocess
import sys

from functional import Host, check, config


def main():
    parser = argparse.ArgumentParser()
    for name in ("host", "unit", "probe", "curl", "example", "tls_python"):
        parser.add_argument(name)
    args = parser.parse_args()
    for name, path in vars(args).items():
        check(os.path.isfile(path) and os.access(path, os.X_OK), f"missing {name}: {path}")
    for python, imports in ((sys.executable, "aioquic, brotli, cryptography, sqlite3"),
                            (args.tls_python, "brotli, cryptography, sqlite3")):
        subprocess.run([python, "-c", f"import {imports}; import sys; assert sys.version_info >= (3, 10)"],
                       check=True, timeout=15)
    curl = subprocess.run([args.curl, "curl_version"], capture_output=True, text=True, timeout=15)
    check(curl.returncode == 0 and "[ OK ] HTTP3" in curl.stdout, curl.stdout + curl.stderr)
    backend = os.environ["WS_TEST_BACKEND"]
    expected = {"epoll": 2, "uring": 1, "kqueue": 16, "runloop": 32}[backend]
    settings = config("borrowed" if backend == "runloop" else "owned")
    with Host(args.host, settings) as host:
        check(host.event("ready")["backend"] == expected, f"backend {backend} must be active")
        host.send("ping")
        host.event("pong")
        host.send("stop")
        check(host.event("stopped")["drained"], "preflight host drains")
        host.finish()
    import functional
    print(f"SUMMARY: {functional.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
