#!/usr/bin/env python3
"""Black-box checks of xluigen's status codes, diagnostics and path boundary."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
fixture = Path(__file__).resolve().parents[2] / "utils/xluigen/fixtures/minimal"
checks = 0


def check(value, message):
    global checks
    checks += 1
    if not value:
        raise AssertionError(message)


def run(*args):
    return subprocess.run([str(binary), *map(str, args)], capture_output=True, text=True, timeout=15)


with tempfile.TemporaryDirectory(prefix="xluigen-cli-") as temporary:
    root = Path(temporary)
    project = root / "project"
    shutil.copytree(fixture, project)
    manifest = project / "project.json"
    before = {str(p.relative_to(project)): p.read_bytes() for p in project.rglob("*") if p.is_file()}
    success = run("validate", manifest, "--diagnostics", "json")
    check(success.returncode == 0, success.stderr)
    check(json.loads(success.stderr) == [], "successful JSON diagnostics")
    check(success.stdout.startswith("Validated 3 pages, 6 dependencies"), "success summary")
    after = {str(p.relative_to(project)): p.read_bytes() for p in project.rglob("*") if p.is_file()}
    check(before == after, "validate must not write artifacts")
    check(run("generate", manifest).returncode == 64, "generate requires an output directory")
    check(run("validate", manifest, "--diagnostics", "yaml").returncode == 64, "bad CLI usage")
    check(run("validate", project / "absent.json").returncode == 74, "missing input is I/O failure")
    form = project / "form.html"
    original = form.read_text()
    form.write_text(original.replace('data-xl-layout="text"', 'data-xl-layout="typo"'))
    bad = run("validate", manifest, "--diagnostics", "json")
    check(bad.returncode == 1 and not bad.stdout, "semantic errors fail validation")
    diagnostics = json.loads(bad.stderr)
    check(any(d["code"] == "UIGEN_ATTRIBUTE" and d.get("page") == "form" for d in diagnostics), "typed error with page")
    check(all(not Path(d["file"]).is_absolute() for d in diagnostics), "diagnostics use project-relative paths")
    check(diagnostics == sorted(diagnostics, key=lambda d: (d["file"], d["offset"], d["code"])), "stable diagnostic ordering")
    form.write_text(original)
    review = project / "review.svg"
    review.unlink()
    check(run("validate", manifest).returncode == 0, "review resource is not a product dependency")
    outside = root / "outside.css"
    outside.write_text(":root {color:red}")
    css = project / "product.css"
    css.unlink()
    css.symlink_to(outside)
    escaped = run("validate", manifest, "--diagnostics", "json")
    check(escaped.returncode == 1, "symlink outside project is refused")
    check(any(d["code"] == "UIGEN_RESOURCE" for d in json.loads(escaped.stderr)), "symlink diagnostic")
    css.unlink()
    (project / "contained.css").write_bytes(before["product.css"])
    css.symlink_to("contained.css")
    check(run("validate", manifest).returncode == 0, "contained symlink supported")
    css.unlink()
    css.write_bytes(before["product.css"])
    data = json.loads(manifest.read_text())
    data["pages"][1]["source"] = "alias.html"
    (project / "alias.html").symlink_to("home.html")
    manifest.write_text(json.dumps(data))
    alias = run("validate", manifest, "--diagnostics", "json")
    check(alias.returncode == 1, "two pages cannot alias one file")
    check(any(d["code"] == "UIGEN_FORMAT" for d in json.loads(alias.stderr)), "alias diagnostic")
print(f"{checks} checks, 0 failures")
