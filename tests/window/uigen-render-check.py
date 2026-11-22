#!/usr/bin/env python3
"""Native rendering checks for the generated HTML/CSS fixture."""
import argparse
import base64
import json
import os
from pathlib import Path
import socket
import shutil
import struct
import subprocess
import tempfile
import time


class Session:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.socket.settimeout(30)
        self.socket.connect(str(path))
        self.socket.sendall(b"xenolith/1 json\n")
        line = b""
        while not line.endswith(b"\n"):
            data = self.socket.recv(1)
            if not data:
                raise RuntimeError("closed inspector handshake")
            line += data
        if not line.startswith(b"# xenolith/1 ok"):
            raise RuntimeError(line)
        self.serial = 0
        self.buffer = b""

    def receive(self, length):
        while len(self.buffer) < length:
            data = self.socket.recv(65536)
            if not data:
                raise RuntimeError("closed inspector connection")
            self.buffer += data

    def call(self, command, **args):
        self.serial += 1
        request = json.dumps(dict(serial=self.serial, cmd=command, **args)).encode()
        self.socket.sendall(struct.pack("<I", len(request)) + request)
        while True:
            self.receive(4)
            size = struct.unpack("<I", self.buffer[:4])[0]
            self.receive(size + 4)
            response = json.loads(self.buffer[4:size + 4])
            self.buffer = self.buffer[size + 4:]
            if response.get("serial") == self.serial:
                if response.get("status") != "ok":
                    raise RuntimeError(response)
                return response.get("result")

    def invoke(self, name, **args):
        return self.call("invoke", name=name, args=args)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", nargs="?", default=str(Path(__file__).parent / "stappler-build/x86_64-unknown-linux-gnu/debug/cc/testapp"))
    parser.add_argument("--out", type=Path)
    parser.add_argument("--minimal", action="store_true")
    args = parser.parse_args()
    checks = failures = 0

    def check(value, name, detail=""):
        nonlocal checks, failures
        checks += 1
        failures += not value
        print(("[ OK ] " if value else "[FAIL] ") + name + (" " + detail if not value else ""))

    with tempfile.TemporaryDirectory(prefix="xl-uigen-") as temporary:
        directory = Path(temporary)
        for width, height in [(1024, 600), (1280, 720)]:
            address = directory / "inspector.sock"
            address.unlink(missing_ok=True)
            env = dict(os.environ, XL_UIGEN_TEST="1", XL_HIDE_FPS="1", XENOLITH_INSPECTOR_ADDRESS="unix:" + str(address))
            with (directory / "native.log").open("wb") as log:
                process = subprocess.Popen([args.binary, "--headless", "--width", str(width), "--height", str(height)],
                                           env=env, stdout=log, stderr=log)
                session = None
                try:
                    deadline = time.monotonic() + 30
                    while time.monotonic() < deadline:
                        if process.poll() is not None:
                            raise RuntimeError((directory / "native.log").read_text()[-4000:])
                        try:
                            session = Session(address)
                            break
                        except OSError:
                            time.sleep(0.05)
                    if session is None:
                        raise RuntimeError("inspector startup deadline")
                    session.call("frame", count=4)
                    for page in (["home", "form", "confirm"] if args.minimal else ["controls"]):
                        if args.minimal:
                            check(session.invoke("uigen.page", id=page), "build " + page)
                        root_id = {"home": "home-root", "form": "form-root", "confirm": "confirmation-root"}.get(page, "screen")
                        text_id = "title" if args.minimal else "rich"
                        deadline = time.monotonic() + 30
                        while True:
                            state = session.invoke("uigen.state")
                            if (state and state.get(root_id, {}).get("width") == width
                                    and state.get(text_id, {}).get("glyphs", 0) > 0):
                                break
                            if time.monotonic() >= deadline:
                                raise RuntimeError("generated document did not settle: " + str(state))
                            time.sleep(0.05)
                        session.call("frame", count=4)
                        state = session.invoke("uigen.state")
                        prefix = ("minimal-" + page + "-") if args.minimal else ""
                        if args.minimal:
                            check(all(not item.get("overflow", False) for item in state.values()), page + " text fits")
                            check(all(item.get("glyphs", 1) > 0 for item in state.values()), page + " text shaped")
                            if page != "confirm":
                                check(state["system-rail"]["width"] == 64, page + " rail width")
                        else:
                            expected = {"screen": (0, 0, width, height), "percent": (20, 20, 400, 140),
                                        "half": (40, 40, 180, 40), "rich": (20, 180, 400, 80),
                                        "field": (20, 280, 180, 44), "image": (460, 160, 40, 40)}
                            for name, box in expected.items():
                                actual = state.get(name, {})
                                values = tuple(actual.get(k, -10000) for k in ("x", "y", "width", "height"))
                                check(all(abs(a - b) <= 1 for a, b in zip(values, box)), f"{width} {name} geometry", str(values))
                            check(state["rich"]["text"] == "One bold em done\nline", "one rich text label")
                            check(state["rich"]["ranges"] >= 4 and not state["rich"]["overflow"], "styled text fits")
                            check(state["rich"]["glyphs"] > 0, "font loaded and text shaped")
                            check(state["first"]["z"] > state["second"]["z"], "paint order differs from source order")
                        if args.out:
                            args.out.mkdir(parents=True, exist_ok=True)
                            (args.out / f"native-{prefix}{width}x{height}.json").write_text(json.dumps(state, indent=2) + "\n")
                            image = session.call("screenshot")["data"]
                            if image.startswith("BASE64:"):
                                image = image[7:]
                            (args.out / f"native-{prefix}{width}x{height}.png").write_bytes(base64.urlsafe_b64decode(image + "=" * (-len(image) % 4)))
                        field_id = "device-name" if page == "form" else "field" if page == "controls" else None
                        if field_id:
                            session.invoke("uigen.focus", id=field_id)
                            session.call("frame", count=2)
                            check(bool(session.invoke("uigen.state").get(field_id)), "native field focus remains live")
                finally:
                    if session:
                        try:
                            session.call("quit")
                        except (OSError, RuntimeError):
                            pass
                        session.socket.close()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                    if args.out:
                        shutil.copyfile(directory / "native.log", args.out / f"native-{'minimal-' if args.minimal else ''}{width}x{height}.log")
    print(f"{checks} checks, {failures} failures")
    return int(bool(failures))


if __name__ == "__main__":
    raise SystemExit(main())
