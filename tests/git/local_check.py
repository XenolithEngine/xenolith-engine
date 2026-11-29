#!/usr/bin/env python3
"""Run gittest against a loopback Smart HTTP server backed by system Git."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import urlsplit


GIT_ENV = {name: value for name, value in os.environ.items() if not name.startswith("GIT_")}
GIT_ENV.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull)


def git(*args):
    return subprocess.check_output(
        ["git", "-c", "user.name=Git Fixture", "-c", "user.email=fixture@example.invalid",
         *map(str, args)],
        env=GIT_ENV, text=True, timeout=15,
    ).strip()


def make_repos(root):
    def make_repo(name):
        work = root / name
        git("init", "-q", "--object-format=sha1", "-b", "main", work)
        (work / "README").write_text(f"{name}\n", encoding="utf-8")
        git("-C", work, "add", "README")
        git("-C", work, "commit", "-qm", "Initial commit")
        return work

    module = make_repo("module")
    module_commit = git("-C", module, "rev-parse", "HEAD")
    fixture = make_repo("fixture")
    (fixture / "stappler").mkdir()
    (fixture / "stappler" / "fixture.txt").write_text("checkout fixture\n", encoding="utf-8")
    (fixture / ".gitmodules").write_text(
        '[submodule "module"]\n\tpath = deps/module\n\turl = ../module.git\n', encoding="utf-8",
    )
    git("-C", fixture, "add", ".gitmodules", "stappler")
    git("-C", fixture, "update-index", "--add", "--cacheinfo",
        f"160000,{module_commit},deps/module")
    git("-C", fixture, "commit", "-qm", "Add fixture and submodule")
    git("-C", fixture, "tag", "-am", "Fixture tag", "v1")

    repos = root / "repos"
    repos.mkdir()
    for work in (module, fixture):
        git("clone", "-q", "--bare", work, repos / (work.name + ".git"))
    return repos


def serve(repos):
    class SmartHttp(BaseHTTPRequestHandler):
        def do_GET(self):
            self.forward()

        def do_POST(self):
            self.forward()

        def forward(self):
            target = urlsplit(self.path)
            allowed = {
                ("GET", "/fixture.git/info/refs", "service=git-upload-pack"),
                ("GET", "/module.git/info/refs", "service=git-upload-pack"),
                ("POST", "/fixture.git/git-upload-pack", ""),
                ("POST", "/module.git/git-upload-pack", ""),
            }
            if (self.command, target.path, target.query) not in allowed:
                self.send_error(404)
                return

            size = int(self.headers.get("Content-Length", "0"))
            env = dict(GIT_ENV, GIT_PROJECT_ROOT=str(repos), GIT_HTTP_EXPORT_ALL="1",
                       PATH_INFO=target.path, QUERY_STRING=target.query, REQUEST_METHOD=self.command,
                       CONTENT_LENGTH=str(size), CONTENT_TYPE=self.headers.get("Content-Type", ""),
                       GIT_PROTOCOL=self.headers.get("Git-Protocol", ""))
            response = subprocess.run(
                ["git", "http-backend"], input=self.rfile.read(size), stdout=subprocess.PIPE,
                env=env, timeout=15, check=True,
            )
            headers, payload = response.stdout.split(b"\r\n\r\n", 1)
            fields = dict(line.decode("latin1").split(": ", 1) for line in headers.split(b"\r\n"))
            self.send_response(int(fields.pop("Status", "200").split()[0]))
            for name, value in fields.items():
                self.send_header(name, value)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    return ThreadingHTTPServer(("127.0.0.1", 0), SmartHttp)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=lambda path: Path(path).resolve(strict=True))
    args = parser.parse_args()

    with TemporaryDirectory(prefix="xl-gittest-") as directory:
        root = Path(directory).resolve()
        checkout = root / "checkout"
        env = dict(os.environ, GIT_TEST_CHECKOUT=str(checkout))

        if "GIT_SKIP_LIVE" in env or env.get("GIT_REMOTE_TEST_URL"):
            return subprocess.run([args.binary], env=env, timeout=250).returncode

        # Keep loopback traffic local even when the test runner uses a proxy.
        env["NO_PROXY"] = ",".join(filter(None, (env.get("NO_PROXY"), env.get("no_proxy"), "127.0.0.1")))
        env["no_proxy"] = env["NO_PROXY"]
        with serve(make_repos(root)) as server:
            thread = Thread(target=server.serve_forever)
            thread.start()
            try:
                url = f"http://127.0.0.1:{server.server_port}/fixture.git"
                return subprocess.run([args.binary, url], env=env, timeout=60).returncode
            finally:
                server.shutdown()
                thread.join()


if __name__ == "__main__":
    raise SystemExit(main())
