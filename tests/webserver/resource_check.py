#!/usr/bin/env python3
"""Exercise Resource operations through the embedded HTTP server."""
import argparse
import gzip
import http.client
import json
from pathlib import Path
import os
import random
import sqlite3
import struct
import tempfile
import zlib

from db_check import settings, stop, wait_until
import functional as fixture
from functional import Host, check, connect


def request(ready, method, path, value=None, headers=None):
    body = value if isinstance(value, bytes) else b"" if value is None else json.dumps(value).encode()
    fields = {"Host": "one.test", "Content-Length": str(len(body))}
    if value is not None:
        fields["Content-Type"] = "application/json"
    fields.update(headers or {})
    head = f"{method} {path} HTTP/1.1\r\n"
    head += "".join(f"{key}: {value}\r\n" for key, value in fields.items())
    with connect(ready) as peer:
        peer.sendall(head.encode() + b"\r\n" + body)
        response = http.client.HTTPResponse(peer, method=method)
        response.begin()
        return response.status, dict(response.getheaders()), response.read()


def png(width, height):
    def chunk(name, payload):
        return (struct.pack(">I", len(payload)) + name + payload
                + struct.pack(">I", zlib.crc32(name + payload)))
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress((b"\x00" + b"\x7f\x7f\x7f" * width) * height))
            + chunk(b"IEND", b""))


def lifecycle(binary, root):
    import brotli
    from auth_check import call, login, session

    config = settings(root / "recovery.sqlite", extra=True)
    database = config["databases"][0]
    database["resourceFixture"] = True
    blobs, stage = root / "recovery-blobs", root / "recovery-stage"
    blobs.mkdir(mode=0o700)
    stage.mkdir(mode=0o700)
    database["storage"] = {"root": str(blobs), "stagingRoot": str(stage), "maxFileBytes": 4096}
    config["hostResources"] = {"primary": [{"path": "/items", "scheme": "items"}]}
    config["sessions"] = {"allowHttp": True}

    def files(directory):
        return [path for path in directory.iterdir() if not path.name.startswith(".")]

    with Host(binary, config) as host:
        ready = host.event("ready")
        _, _, output = request(ready, "POST", "/items", {"owner": 1})
        item = json.loads(output)["result"]["__oid"]
        file_path = f"/items/id{item}/attachment"
        check(request(ready, "PUT", file_path, b"x" * 4097,
                      {"Content-Type": "application/octet-stream"})[0] == 413, "file size limit")
        with connect(ready) as peer:
            peer.sendall((f"PUT {file_path} HTTP/1.1\r\nHost: one.test\r\n"
                          "Content-Length: 4000\r\nContent-Type: application/octet-stream\r\n\r\n"
                          ).encode() + b"partial")
            wait_until(lambda: bool(files(stage)))
            os.kill(host.process.pid, 9)
            host.finish(-9)

    marker = root / "before-commit"
    database["resourceCrashMarker"] = str(marker)
    with Host(binary, config) as host:
        ready = host.event("ready")
        check(not files(stage) and not files(blobs), "clean staging after abrupt exit")
        with connect(ready) as peer:
            peer.sendall((f"PUT {file_path} HTTP/1.1\r\nHost: one.test\r\n"
                          "Content-Length: 9\r\nContent-Type: application/octet-stream\r\n\r\n"
                          ).encode() + b"published")
            wait_until(marker.exists)
            check(bool(files(blobs)), "file published before commit")
            os.kill(host.process.pid, 9)
            host.finish(-9)

    del database["resourceCrashMarker"]
    with Host(binary, config) as host:
        ready = host.event("ready")
        check(not files(stage) and not files(blobs), "recover published orphan")
        check(request(ready, "GET", file_path)[0] == 404, "no metadata from interrupted transaction")
        check(call(ready, None, "/auth-fixture/seed")[0] == 204, "seed upload credentials")
        cookie, snapshot, _ = session(login(ready, None))
        credentials = {"Cookie": cookie, "X-CSRF-Token": snapshot["csrfToken"]}
        _, _, original_session = call(ready, None, "/auth-fixture/who", cookie=cookie)
        # The trigger runs after the application has attached the blob in SQLite.
        with sqlite3.connect(database["path"]) as db:
            db.execute("CREATE TRIGGER deny_upload BEFORE UPDATE OF attachment ON items "
                       "BEGIN SELECT RAISE(ABORT, 'fixture'); END")
        status, _, _ = request(ready, "PUT", file_path, b"reject",
                               dict(credentials, **{"Content-Type": "application/octet-stream"}))
        check(status >= 400, "late SQL failure rejected")
        wait_until(lambda: not files(stage) and not files(blobs))
        _, _, session_after_failure = call(ready, None, "/auth-fixture/who", cookie=cookie)
        check(session_after_failure == original_session, "upload rolls back session data")
        with sqlite3.connect(database["path"]) as db:
            db.execute("DROP TRIGGER deny_upload")
        raw = b"\x00brotli\x00test"
        multipart = (b"--fixture\r\nContent-Disposition: form-data; name=attachment; "
                     b"filename=fixture.bin\r\n\r\n" + raw + b"\r\n--fixture--\r\n")
        compressed = brotli.compress(multipart)

        def committed():
            with sqlite3.connect(database["path"]) as db:
                return db.execute("SELECT attachment FROM items WHERE __oid=?", (item,)).fetchone()[0]

        with connect(ready) as peer:
            peer.sendall((f"PUT {file_path} HTTP/1.1\r\nHost: one.test\r\nCookie: {cookie}\r\n"
                          f"X-CSRF-Token: {credentials['X-CSRF-Token']}\r\n"
                          f"Content-Length: {len(compressed)}\r\nContent-Encoding: br\r\n"
                          "Content-Type: multipart/form-data; boundary=fixture\r\n\r\n"
                          ).encode() + compressed)
            wait_until(committed)
            os.kill(host.process.pid, 9)
            host.finish(-9)

    with Host(binary, config) as host:
        ready = host.event("ready")
        check(request(ready, "GET", file_path)[2] == raw, "committed blob survives abrupt exit")
        _, _, restored = call(ready, None, "/auth-fixture/who", cookie=cookie)
        check(int(restored.split(b":")[2]) == int(original_session.split(b":")[2]) + 1,
              "Brotli upload commits its blob and session before the client reads the response")
        check(request(ready, "GET", file_path, headers={"Range": "bytes=999-1000"})[0] == 416,
              "unsatisfiable file range")
        check(request(ready, "DELETE", file_path)[0] == 204, "detach file")
        wait_until(lambda: not files(blobs))
        stop(host)

    alias = root / "redirected-stage"
    alias.symlink_to(stage, target_is_directory=True)
    database["storage"]["stagingRoot"] = str(alias)
    with Host(binary, config) as host:
        check(host.event("error")["error"] == 7, "storage symlink rejects startup")
        host.finish(1)


def slow_download(binary, root):
    config = settings(root / "slow.sqlite", "connection", extra=True, connectionOutput=4096)
    database = config["databases"][0]
    database["resourceFixture"] = True
    blobs, stage = root / "slow-blobs", root / "slow-stage"
    blobs.mkdir(mode=0o700)
    stage.mkdir(mode=0o700)
    database["storage"] = {"root": str(blobs), "stagingRoot": str(stage)}
    config["hostResources"] = {"primary": [{"path": "/items", "scheme": "items"}]}
    with Host(binary, config) as host:
        ready = host.event("ready")
        _, _, output = request(ready, "POST", "/items", {"owner": 4})
        file_path = f'/items/id{json.loads(output)["result"]["__oid"]}/attachment'
        content = b"0123456789abcdef" * (320 * 1024)
        check(request(ready, "PUT", file_path, content,
                      {"Content-Type": "application/octet-stream"})[0] == 200, "large file upload")
        with connect(ready) as peer:
            peer.sendall(f"GET {file_path} HTTP/1.1\r\nHost: one.test\r\n\r\n".encode())
            response = http.client.HTTPResponse(peer)
            response.begin()
            check(response.status == 200 and response.read(32) == content[:32], "open download")
            check(request(ready, "DELETE", file_path)[0] == 204, "detach during download")
            wait_until(lambda: not any(not candidate.name.startswith(".") for candidate in blobs.iterdir()))
            check(response.read() == content[32:], "active download outlives the pathname")
        stop(host)


def legacy_methods(binary, root):
    from auth_check import call, login, session
    config = settings(root / "legacy.sqlite", extra=True)
    config["databases"][0]["resourceFixture"] = True
    blobs, stage = root / "legacy-blobs", root / "legacy-stage"
    blobs.mkdir(mode=0o700)
    stage.mkdir(mode=0o700)
    config["databases"][0]["storage"] = {"root": str(blobs), "stagingRoot": str(stage)}
    config["sessions"] = {"allowHttp": True}
    config["hostResources"] = {"primary": [{"path": "/items", "scheme": "items",
                                           "legacyMethods": True}]}
    with Host(binary, config) as host:
        ready = host.event("ready")
        check(call(ready, None, "/auth-fixture/seed")[0] == 204, "seed credentials")
        cookie, snapshot, _ = session(login(ready, None))
        credentials = {"Cookie": cookie, "X-CSRF-Token": snapshot["csrfToken"]}
        status, _, output = request(ready, "POST", "/items", {"owner": 37}, credentials)
        check(status == 201, f"authorized creation: {status} {output!r}")
        path = f'/items/id{json.loads(output)["result"]["__oid"]}'
        check(request(ready, "POST", path + "?METHOD=PUT", {"note": "legacy"},
                      credentials)[0] == 200, "legacy PUT")
        check(request(ready, "POST", path + "?METHOD=PATCH", {}, credentials)[0] == 501,
              "legacy PATCH selects append")
        check(request(ready, "GET", path + "?METHOD=DELETE", headers={"Cookie": cookie})[0] == 403,
              "legacy delete requires CSRF")
        check(request(ready, "HEAD", path + "?METHOD=DELETE", headers=credentials)[0] == 200,
              "HEAD cannot delete")
        status, headers, _ = request(ready, "GET", path + "?METHOD=DELETE", headers=credentials)
        check(status == 204 and any(k.lower() == "cache-control" and v == "no-store"
                                   for k, v in headers.items()), "guarded legacy delete")
        stop(host)


def https(binary, root):
    import tls_check as tls

    base = root / "certs"
    base.mkdir()
    ca, _, identities = tls.identities(base)
    config = tls.settings("logic", identities)
    config["databases"] = [{"id": "app", "path": str(root / "secure.sqlite"), "extra": True}]
    config["hostDatabases"] = {"primary": "app"}
    config["hostResources"] = {"primary": [{"path": "/items", "scheme": "items"},
                                           {"path": "/batch", "schemes": {"items": "items"}}]}
    with Host(binary, config) as host:
        ready = host.event("ready")
        with tls.secure(ready, tls.context(ca)) as peer:
            data = b'{"owner": 33}'
            response = tls.request(peer, "POST", "/items", headers=(
                ("Content-Type", "application/json"), ("Content-Length", str(len(data)))), body=data)
            check(response.status == 201 and json.loads(response.read())["result"]["owner"] == 33,
                  "HTTPS Resource write")
            response = tls.request(peer, "GET", "/batch?items=1")
            check(response.status == 200 and len(json.loads(response.read())["result"]["items"]) == 1,
                  "grouped Resource read")
        stop(host)


def run(binary, root, mode):
    config = settings(root / f"{mode}.sqlite", mode, extra=True)
    database = config["databases"][0]
    database["resourceFixture"] = True
    blobs, stage = root / f"{mode}-blobs", root / f"{mode}-stage"
    blobs.mkdir(mode=0o700)
    stage.mkdir(mode=0o700)
    database["storage"] = {"root": str(blobs), "stagingRoot": str(stage)}
    config["hostResources"] = {"primary": [{"path": "/items", "scheme": "items"}]}
    with Host(binary, config) as host:
        ready = host.event("ready")
        status, _, body = request(ready, "POST", "/items", {"owner": 17, "note": "first"})
        check(status == 201, f"{mode} resource create: {status} {body!r}")
        item = json.loads(body)["result"]
        path = f'/items/id{item["__oid"]}'
        status, _, body = request(ready, "GET", path)
        check(status == 200 and json.loads(body)["result"][0]["note"] == "first", "resource read")
        check(request(ready, "HEAD", path)[2] == b"", "HEAD has no payload")
        check(request(ready, "POST", "/items", {"owner": 42, "note": "second"})[0] == 201,
              "another resource for queries")
        status, _, body = request(ready, "GET", "/items/select/owner/17")
        check(status == 200 and [row["owner"] for row in json.loads(body)["result"]] == [17],
              "indexed predicate")
        status, _, body = request(ready, "GET", "/items/order/owner/desc/1")
        check(status == 200 and [row["owner"] for row in json.loads(body)["result"]] == [42],
              "ordering and limit")
        check(request(ready, "GET", path + "?METHOD=DELETE")[0] == 200, "overrides default off")
        check(request(ready, "PUT", path, {"note": "updated"})[0] == 200, "resource update")
        status, headers, body = request(ready, "GET", path, headers={"Accept": "application/cbor"})
        check(status == 200 and headers.get("Content-Type", headers.get("content-type")) ==
              "application/cbor" and bool(body), "resource CBOR")
        data = random.Random(73).randbytes(37011) + b"\r\n--fixture-not-a-boundary\r\n--fixture--suffix" + b"\x00\xff"
        multipart = (b"--fixture\r\nContent-Disposition: form-data; name=\"attachment\"; "
                     b"filename=\"example.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n"
                     + data + b"\r\n--fixture--\r\n")
        file_path = path + "/attachment"
        status, _, body = request(ready, "PUT", file_path, gzip.compress(multipart),
                                  {"Content-Type": "multipart/form-data; boundary=fixture",
                                   "Content-Encoding": "gzip"})
        check(status == 200, f"file upload: {status} {body!r}")
        status, headers, body = request(ready, "GET", file_path)
        check(status == 200 and body == data, f"file download: {status} {len(body)}")
        status, _, body = request(ready, "GET", file_path, headers={"Range": "bytes=8-19"})
        check(status == 206 and body == data[8:20], "file range")
        tag = next(v for k, v in headers.items() if k.lower() == "etag")
        check(request(ready, "GET", file_path, headers={"If-None-Match": tag})[0] == 304, "file etag")
        status, _, output = request(ready, "PUT", path + "/picture", png(16, 8),
                                     {"Content-Type": "image/png"})
        check(status == 200, f"image upload: {status} {output!r}")
        for field, dimensions in (("picture", (8, 4)), ("preview", (4, 2))):
            status, _, output = request(ready, "GET", path + "/" + field)
            check(status == 200 and struct.unpack(">II", output[16:24]) == dimensions,
                  f"image dimensions for {field}")
        check(request(ready, "DELETE", path)[0] == 204, "resource delete")
        check(request(ready, "GET", path)[0] == 404, "resource gone")
        stop(host)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        for mode in ("inline", "connection", "logic"):
            run(args.binary, Path(directory).resolve(), mode)
        lifecycle(args.binary, Path(directory).resolve())
        legacy_methods(args.binary, Path(directory).resolve())
        https(args.binary, Path(directory).resolve())
        slow_download(args.binary, Path(directory).resolve())
    print(f"{fixture.CHECKS} checks, 0 failures")
