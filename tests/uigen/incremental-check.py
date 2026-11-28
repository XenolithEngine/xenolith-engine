#!/usr/bin/env python3
"""Serial CLI build integration check; owns the controls harness output while running."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[2]
project = root / "tests/uigen/controls"
output = project / "stappler-build/uigen"
checks = 0


def check(value, name):
    global checks
    checks += 1
    if not value:
        raise AssertionError(name)
    print("[ OK ] " + name, flush=True)


def build(source=None, valid=True):
    env = dict(os.environ)
    env.pop("LOCAL_UI_PROJECT", None)
    if source:
        env["LOCAL_UI_PROJECT"] = str(source / "project.json")
    result = subprocess.run(["xenolith-cli", "build", str(project), "--engine", str(root), "-j8"],
                            env=env, capture_output=True, text=True, timeout=600)
    if (result.returncode == 0) != valid:
        raise RuntimeError(result.stdout[-3000:] + result.stderr[-3000:])
    return result.stdout + result.stderr


def times():
    return {p.relative_to(output).as_posix(): p.stat().st_mtime_ns
            for p in output.rglob("*") if p.is_file() and not p.name.endswith(".lock")}


def executable_time():
    return max(p.stat().st_mtime_ns for p in (project / "stappler-build").glob("*/debug/cc/uigen-controls-check*")
               if p.is_file() and p.suffix in ("", ".exe"))


def modify(path, data):
    time.sleep(1.05)
    path.write_bytes(data)


with tempfile.TemporaryDirectory(prefix="xluigen-build-") as temporary:
    source = Path(temporary) / "controls"
    shutil.copytree(root / "utils/xluigen/fixtures/controls", source)
    try:
        (output / "uigen.d").unlink(missing_ok=True)
        build(source)
        initial = times()
        initial_executable = executable_time()
        log = build(source)
        check(times() == initial and '" generate "' not in log, "no-op build preserves generated artifacts")
        check(executable_time() == initial_executable, "no-op build preserves executable")
        review = source / "review.css"
        modify(review, review.read_bytes() + b"\nreview-only { unsupported: ignored; }\n")
        build(source)
        check(times() == initial and executable_time() == initial_executable, "review stylesheet is outside build dependencies")
        for name, old, new in [("product.css", b"#fcb400", b"#00ff00"),
                               ("controls.html", b"One ", b"Two "),
                               ("icon.svg", b"#fcb400", b"#00ff00")]:
            path = source / name
            before = times()
            previous_executable = executable_time()
            content = path.read_bytes()
            check(old in content, "mutation exists: " + name)
            modify(path, content.replace(old, new))
            build(source)
            check(times() != before, "product edit regenerates: " + name)
            check(executable_time() > previous_executable, "product edit relinks executable: " + name)
        font = source / "RobotoFlex.ttf"
        previous_executable = executable_time()
        modify(font, font.read_bytes() + b"\x00")
        build(source)
        check((output / "controls.assets/RobotoFlex.ttf").read_bytes() == font.read_bytes(),
              "font edit rebuilds embedded binary asset")
        check(executable_time() > previous_executable, "font edit relinks executable")
        (output / "controls.assets/icon.svg").unlink()
        build(source)
        check((output / "controls.assets/icon.svg").exists(), "missing generated asset is restored")
        (output / "controls.gen.h").unlink()
        build(source)
        check((output / "controls.gen.h").exists(), "missing generated header is restored")
        before = {p: (output / p).read_bytes() for p in times()}
        css = source / "product.css"
        modify(css, css.read_bytes() + b"\nmain { box-shadow: none; }\n")
        previous_executable = executable_time()
        build(source, valid=False)
        check(executable_time() == previous_executable, "failed validation preserves executable")
        check(all((output / p).read_bytes() == content for p, content in before.items()),
              "failed build validation preserves the previous generated set")
    finally:
        (output / "uigen.d").unlink(missing_ok=True)
        build()
print(json.dumps(dict(checks=checks, failures=0)))
