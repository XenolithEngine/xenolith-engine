#!/usr/bin/env python3
"""Real HTTP clients for session persistence, Basic and transactional conflicts."""
import argparse
import base64
import json
from pathlib import Path
import sqlite3
import tempfile
import time

import functional as fixture
from functional import Host, check, connect, receive
import tls_check as tls
from db_check import wait_until, writer_is_busy


def settings(path, mode, ids, **auth):
    cfg = tls.settings(mode, ids)
    cfg["databases"] = [{"id": "main", "path": str(path)}]
    cfg["hostDatabases"] = {"primary": "main", "secondary": "main"}
    cfg["sessions"] = auth
    return cfg


def call(ready, ctx, path, method="GET", cookie="", csrf="", origin=None, body=b"",
         name="one.test", headers=()):
    with (tls.secure(ready, ctx, name) if ctx else connect(ready)) as peer:
        fields = list(headers)
        if cookie:
            fields.append(("Cookie", cookie))
        if csrf:
            fields.append(("X-CSRF-Token", csrf))
        if origin is not None:
            fields.append(("Origin", origin))
        if body:
            fields += [("Content-Length", str(len(body))), ("Content-Type", "application/json")]
        response = tls.request(peer, method, path, authority=name, headers=fields, body=body)
        return response.status, response, response.read()


def login(ready, ctx, user="regular", password="fixture-password", origin=None, cookie=""):
    origin = origin if origin is not None else ("https://one.test" if ctx else "http://one.test")
    return call(ready, ctx, "/auth/login", "POST", cookie=cookie, origin=origin,
                body=json.dumps({"name": user, "password": password}).encode())


def session(result):
    code, response, body = result
    check(code == 200, f"login succeeds, received {code}: {body!r}")
    cookie = response.getheader("Set-Cookie")
    check(bool(cookie), "successful login sets a cookie")
    return cookie.split(";", 1)[0], json.loads(body), cookie


def pause_mutation(ready, ctx, cookie, csrf, action="save"):
    peer = tls.secure(ready, ctx)
    fields = (f"POST /auth-fixture/{action} HTTP/1.1\r\nHost: one.test\r\nCookie: {cookie}\r\n"
              f"X-CSRF-Token: {csrf}\r\nExpect: 100-continue\r\nContent-Length: 1\r\n\r\n")
    peer.sendall(fields.encode())
    interim = b"HTTP/1.1 100 Continue\r\n\r\n"
    check(receive(peer, len(interim)) == interim, "authorization validated before request body")
    return peer


def finish_mutation(peer):
    import http.client
    peer.sendall(b"x")
    response = http.client.HTTPResponse(peer)
    response.begin()
    response.read()
    return response.status


def stop(host):
    host.send("stop")
    check(host.event("stopped")["drained"], "session workers drain")
    host.finish()


def flow(binary, path, ctx, mode, ids):
    config = settings(path, mode, ids)
    origin = "https://one.test"
    with Host(binary, config) as host:
        ready = host.event("ready")
        check(call(ready, ctx, "/auth-fixture/seed")[0] == 204, "test accounts provisioned")
        check(login(ready, ctx, origin="https://one.test:8443")[0] == 403, "origin includes port")
        check(call(ready, ctx, "/auth/login", "POST", body=b"{}")[0] == 403, "origin required")
        check(login(ready, None)[0] == 403, "HTTP login disabled by default")
        cookie, data, attributes = session(login(ready, ctx))
        csrf = data["csrfToken"]
        check(attributes.startswith("__Host-stappler_session=") and "Secure" in attributes
              and "HttpOnly" in attributes and "SameSite=Lax" in attributes
              and "Domain=" not in attributes, "secure host-only cookie")
        code, response, body = call(ready, ctx, "/auth/session", cookie=cookie)
        check(code == 200 and response.getheader("Cache-Control") == "no-store"
              and json.loads(body)["userId"] == data["userId"], "session snapshot")
        check(call(ready, ctx, "/auth/session", cookie=f"{cookie}; {cookie}")[0] == 400,
              "duplicate session cookies")
        check(call(ready, ctx, "/auth/session", cookie=cookie, name="two.test")[0] == 401,
              "virtual hosts isolate sessions in a shared file")
        check(call(ready, ctx, "/auth-fixture/admin?admin=1", cookie=cookie)[0] == 403,
              "no debug role increase")
        basic = "Basic " + base64.b64encode(b"admin:fixture-password").decode()
        code, response, _ = call(ready, ctx, "/auth-fixture/admin",
                                 headers=[("Authorization", basic)])
        check(code == 200 and response.getheader("Set-Cookie") is None, "TLS Basic is stateless")
        check(call(ready, None, "/auth-fixture/admin", headers=[("Authorization", basic)])[0] == 403,
              "Basic rejected over HTTP")
        check(call(ready, ctx, "/auth-fixture/admin", cookie=cookie,
                   headers=[("Authorization", basic)])[0] == 400, "ambiguous credentials")
        check(call(ready, ctx, "/auth/touch", "POST", cookie, origin=origin)[0] == 403, "CSRF required")
        check(call(ready, ctx, "/auth-fixture/save", "POST", cookie, csrf="x" * 43)[0] == 403,
              "CSRF checked on application routes")
        with pause_mutation(ready, ctx, cookie, csrf) as a, pause_mutation(ready, ctx, cookie, csrf) as b:
            check(finish_mutation(a) == 204, "first version commits")
            check(finish_mutation(b) == 409, "stale save rolls back entire transaction")
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT count(*) FROM items").fetchone() == (1,), "one application write")
        with pause_mutation(ready, ctx, cookie, csrf) as stale:
            check(call(ready, ctx, "/auth/touch", "POST", cookie, csrf, origin)[0] == 200, "explicit touch")
            code, response, _ = call(ready, ctx, "/auth/logout", "POST", cookie, csrf, origin)
            check(code == 204 and "Max-Age=0" in response.getheader("Set-Cookie"), "logout clears cookie")
            check(finish_mutation(stale) == 409, "revoked snapshot cannot save")
        check(call(ready, ctx, "/auth/session", cookie=cookie)[0] == 401, "session remains revoked")
        old, _, _ = session(login(ready, ctx))
        cookie, _, _ = session(login(ready, ctx, cookie=old))
        check(old != cookie and call(ready, ctx, "/auth/session", cookie=old)[0] == 401, "login rotates")
        for _ in range(4):
            check(login(ready, ctx, user="admin", password="bad")[0] == 401, "invalid credentials")
        check(login(ready, ctx, user="admin")[0] == 401, "failed attempts counted after earlier success")
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT count(*) FROM __login WHERE success=0").fetchone() == (4,),
                  "failed audit committed")
            check(db.execute("SELECT max(length(password)) FROM __login").fetchone() == (1,),
                  "audit omits verifier")
        stop(host)
    with Host(binary, config) as host:
        ready = host.event("ready")
        code, _, body = call(ready, ctx, "/auth/session", cookie=cookie)
        check(code == 200, "sessions survive restart")
        csrf = json.loads(body)["csrfToken"]
        write_marker = Path(host.root.name) / "auth-write-active"
        with pause_mutation(ready, ctx, cookie, csrf, "wait") as cancelled:
            cancelled.sendall(b"x")
            wait_until(write_marker.exists)
        write_marker.unlink()
        wait_until(lambda: not writer_is_busy(path))
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT count(*) FROM items").fetchone() == (1,),
                  "disconnect before commit rolls back session and application write")
        with pause_mutation(ready, ctx, cookie, csrf, "wait") as active:
            active.sendall(b"x")
            wait_until(write_marker.exists)
            host.send("stop", timeoutMs=5)
            check(not host.event("timeout")["drained"], "stop interrupts active session write")
            host.event("stopped")
        host.finish()
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT count(*) FROM items").fetchone() == (1,),
                  "forced stop rolls back session and application write")


def expiry(binary, path, ids, ctx):
    cfg = settings(path, "logic", ids, allowHttp=True, idleMs=1200, absoluteMs=2200, cleanupMs=80)
    origin = "http://one.test"
    with Host(binary, cfg) as host:
        ready = host.event("ready")
        check(call(ready, None, "/auth-fixture/seed")[0] == 204, "plaintext fixture setup")
        cookie, data, attributes = session(login(ready, None))
        check(attributes.startswith("stappler_session=") and "Secure" not in attributes,
              "plaintext development cookie uses separate name")
        check(call(ready, ctx, "/auth/session", cookie=cookie)[0] == 401, "secure scope rejects HTTP cookie")
        with sqlite3.connect(path) as db:
            original = db.execute("SELECT expires,absolute FROM __webserver_sessions_v1").fetchone()
        check(call(ready, None, "/auth/session", cookie=cookie)[0] == 200, "active development session")
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT expires,absolute FROM __webserver_sessions_v1").fetchone()
                  == original, "read does not extend lifetime")
        def wait_wall(micros):
            time.sleep(max(0, (micros - time.time_ns() // 1000) / 1_000_000))

        wait_wall(original[0] - 500_000)
        csrf = data["csrfToken"]
        check(call(ready, None, "/auth/touch", "POST", cookie, csrf, origin)[0] == 200, "touch extends idle time")
        # Move past the cap threshold with enough headroom for scheduling jitter.
        wait_wall(original[1] - 850_000)
        check(call(ready, None, "/auth/touch", "POST", cookie, csrf, origin)[0] == 200, "touch reaches cap")
        with sqlite3.connect(path) as db:
            expires, absolute = db.execute("SELECT expires,absolute FROM __webserver_sessions_v1").fetchone()
        check(expires == absolute == original[1], "touch preserves absolute deadline")
        wait_wall(absolute + 100_000)
        check(call(ready, None, "/auth/session", cookie=cookie)[0] == 401, "expired session rejected")
        with sqlite3.connect(path) as db:
            check(db.execute("SELECT count(*) FROM __webserver_sessions_v1").fetchone() == (0,),
                  "background cleanup deletes expired sessions")
        stop(host)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xl-ws7-") as directory:
        root = Path(directory)
        ca, _, ids = tls.identities(root)
        ctx = tls.context(ca)
        for mode in ("inline", "connection", "logic"):
            flow(args.binary.resolve(), root / f"{mode}.sqlite", ctx, mode, ids)
        expiry(args.binary.resolve(), root / "expiry.sqlite", ids, ctx)
    print(f"{fixture.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
