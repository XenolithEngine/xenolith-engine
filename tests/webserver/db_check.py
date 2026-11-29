#!/usr/bin/env python3
"""WS-6 native client exercising the embedded server and an external SQLite writer."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
import http.client
from pathlib import Path
import sqlite3
import tempfile
import time

import functional as fixture
from functional import Host, check, connect


def settings(path, mode="inline", extra=False, migrations=(), **limits):
    config = fixture.http_settings(mode, limits=limits)
    config["databases"] = [dict(id="app", path=str(path), extra=extra, migrations=list(migrations))]
    config["hostDatabases"] = {"primary": "app", "secondary": "app"}
    return config


def request(ready, path, authority="one.test"):
    with connect(ready) as peer:
        peer.sendall(f"GET /db/{path} HTTP/1.1\r\nHost: {authority}\r\n\r\n".encode())
        response = http.client.HTTPResponse(peer)
        response.begin()
        return response.status, response.read()


def rows(path):
    with contextlib.closing(sqlite3.connect(path)) as db:
        return [row[0] for row in db.execute("SELECT owner FROM items ORDER BY __oid")]


def stop(server):
    server.send("stop")
    check(server.event("stopped")["drained"], "database worker drained")
    server.finish()


def wait_until(predicate):
    until = time.monotonic() + 4
    while not predicate():
        if time.monotonic() >= until:
            raise AssertionError("database state did not arrive")
        time.sleep(0.01)


def writer_is_busy(path):
    with contextlib.closing(sqlite3.connect(path, timeout=0)) as db:
        try:
            db.execute("BEGIN IMMEDIATE")
        except sqlite3.OperationalError as error:
            # Python 3.10 exposes the SQLite message but no numeric error code.
            code = getattr(error, "sqlite_errorcode", None)
            busy = str(error) == "database is locked" if code is None else code == sqlite3.SQLITE_BUSY
            if busy:
                return True
            raise
        db.rollback()
        return False


def modes(binary, root):
    for mode in ("inline", "connection", "logic"):
        file = root / f"{mode}.sqlite"
        with Host(binary, settings(file, mode, dbJobs=1)) as server:
            ready = server.event("ready")
            check(request(ready, "chain") == (200, b"1:29"), f"{mode} independent DB steps")
            check(request(ready, "other", "two.test") == (200, b"1:29"), "two hosts share state")
            check(request(ready, "rollback")[0] == 409 and rows(file) == [17], "rollback")
            check(request(ready, "add") == (200, b"2:17") and rows(file) == [17, 17], "commit")
            stop(server)


def migrations(binary, root):
    file = root / "schema.sqlite"
    base = ["CREATE TABLE marker (value INTEGER); INSERT INTO marker VALUES (42);"]
    with Host(binary, settings(file, migrations=base)) as server:
        ready = server.event("ready")
        check(request(ready, "add")[0] == 200, "old row created")
        stop(server)
    with sqlite3.connect(file) as db:
        db.execute("ALTER TABLE items ADD COLUMN legacy TEXT")
        db.execute("UPDATE items SET legacy = 'preserved'")
    with Host(binary, settings(file, extra=True, migrations=base)) as server:
        server.event("ready")
        stop(server)
    with sqlite3.connect(file) as db:
        check(db.execute("SELECT owner, legacy, note FROM items").fetchall() == [(17, "preserved", None)],
              "additive startup preserves old columns and data")
        check(db.execute("SELECT value FROM marker").fetchall() == [(42,)], "version runs once")
    fixture.reject(binary, settings(file, extra=True, migrations=base + [
        "CREATE TABLE temporary_change (x); INSERT INTO missing_table VALUES (1)"]), 7)
    fixture.reject(binary, settings(file, extra=True, migrations=base + ["COMMIT"]), 7)
    with sqlite3.connect(file) as db:
        check(db.execute("SELECT version FROM __webserver_migrations").fetchone() == (1,),
              "failed migration keeps old version")
        check(not db.execute("SELECT 1 FROM sqlite_schema WHERE name='temporary_change'").fetchone(),
              "migration rollback removes earlier DDL")
        db.execute("DROP INDEX items_idx___oid")
        db.execute("CREATE INDEX items_idx___oid ON marker(value)")
    fixture.reject(binary, settings(file, extra=True, migrations=base), 7)
    with sqlite3.connect(file) as db:
        db.execute("DROP INDEX items_idx___oid")
    updated = base + ["UPDATE marker SET value = value + 1;\n-- end of migration"]
    with Host(binary, settings(file, extra=True, migrations=updated)) as server:
        server.event("ready")
        stop(server)
    with sqlite3.connect(file) as db:
        check(db.execute("SELECT value FROM marker").fetchall() == [(43,)], "migration on existing file")
        db.execute("ALTER TABLE items RENAME COLUMN owner TO old_owner")
        db.execute("ALTER TABLE items ADD COLUMN owner TEXT")
    fixture.reject(binary, settings(file, extra=True, migrations=updated), 7)


def competing(binary, root):
    file = root / "busy.sqlite"
    config = settings(file, "logic", dbJobs=2, dbQueueMs=75)
    with Host(binary, config) as server:
        ready = server.event("ready")
        with sqlite3.connect(file, timeout=0) as external:
            external.execute("BEGIN IMMEDIATE")
            check(request(ready, "add")[0] == 503, "external SQLite writer translates to 503")
            external.rollback()
        with ThreadPoolExecutor(max_workers=2) as workers:
            running = workers.submit(request, ready, "wait")
            wait_until(lambda: writer_is_busy(file))
            queued = workers.submit(request, ready, "count")
            check(queued.result()[0] == 504, "queued DB deadline")
            check(running.result()[0] == 200, "running DB work survives queue rejection")
        check(rows(file) == [17], "expired job stayed out of SQLite")
        stop(server)
    with Host(binary, settings(file, "logic", dbJobs=1)) as server:
        ready = server.event("ready")
        with connect(ready) as peer:
            peer.sendall(b"GET /db/wait HTTP/1.1\r\nHost: one.test\r\n\r\n")
            wait_until(lambda: writer_is_busy(file))
            check(request(ready, "count")[0] == 503, "DB admission limit")
        wait_until(lambda: not writer_is_busy(file))
        check(rows(file) == [17], "disconnect before commit rolls back")
        with connect(ready) as peer:
            peer.sendall(b"GET /db/after HTTP/1.1\r\nHost: one.test\r\n\r\n")
            wait_until(lambda: len(rows(file)) == 2)
        check(rows(file) == [17, 17], "disconnect after commit preserves state")
        with connect(ready) as active:
            active.sendall(b"GET /db/wait HTTP/1.1\r\nHost: one.test\r\n\r\n")
            wait_until(lambda: writer_is_busy(file))
            server.send("stop", timeoutMs=5)
            check(not server.event("timeout")["drained"], "stop deadline releases control")
            server.event("stopped")
        check(rows(file) == [17, 17], "forced stop rolls back")
        server.finish()
    with Host(binary, settings(root / "execution.sqlite", "logic", dbExecutionMs=100)) as server:
        ready = server.event("ready")
        check(request(ready, "long-query")[0] == 504, "SQLite execution deadline")
        wait_until(lambda: not writer_is_busy(root / "execution.sqlite"))
        check(request(ready, "count") == (200, b"0:17"), "deadline rolls back and leaves clean writer")
        stop(server)


def databases(binary, root):
    one, two = root / "one.sqlite", root / "two.sqlite"
    config = settings(one)
    config["databases"].append(dict(id="secondary", path=str(two)))
    config["hostDatabases"]["secondary"] = "secondary"
    with Host(binary, config) as server:
        ready = server.event("ready")
        check(request(ready, "add") == (200, b"1:17"), "primary writes")
        check(request(ready, "other", "two.test") == (200, b"0:29"), "separate database per host")
        stop(server)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xl-ws6-") as directory:
        root = Path(directory)
        for test in (modes, migrations, competing, databases):
            test(args.binary.resolve(), root)
    print(f"{fixture.CHECKS} checks, 0 failures")


if __name__ == "__main__":
    main()
