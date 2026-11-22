#!/usr/bin/env python3
"""Generated artifacts, dependency tracking and transactional replacement."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
fixtures = Path(__file__).resolve().parents[2] / "utils/xluigen/fixtures"
checks = 0


def check(value, message):
    global checks
    checks += 1
    if not value:
        raise AssertionError(message)


def run(command, project, output, *args):
    return subprocess.run([str(binary), command, str(project / "project.json"),
                           "--out", str(output), *map(str, args)],
                          capture_output=True, text=True, timeout=30)


def files(directory):
    return {p.relative_to(directory).as_posix(): p.read_bytes()
            for p in directory.rglob("*") if p.is_file() and not p.name.endswith(".lock")}


def times(directory):
    return {p.relative_to(directory).as_posix(): p.stat().st_mtime_ns
            for p in directory.rglob("*")}


with tempfile.TemporaryDirectory(prefix="xluigen-generate-") as temporary:
    root = Path(temporary)
    source, output, other = root / "source", root / "output", root / "other"
    shutil.copytree(fixtures / "minimal", source)
    result = run("check", source, output)
    check(result.returncode == 2 and not output.exists(), "check on absent output writes nothing")
    result = run("generate", source, output, "--depfile", "uigen.d")
    check(result.returncode == 0, result.stderr)
    check(len(files(output)) == 7, "complete minimal output set")
    check((output / "minimal.assets").is_dir(), "resource bundle exists")
    import fcntl
    with (output / ".minimal.lock").open("rb") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        check(run("generate", source, output, "--depfile", "uigen.d").returncode == 74,
              "active writer cannot be recovered by another writer")
    for bad in ("minimal.gen.cpp", ".minimal.lock", "minimal.assets/a.d", "../escape.d"):
        check(run("generate", source, output, "--depfile", bad).returncode == 64,
              "depfile cannot overlap generated/internal paths: " + bad)
    initial = files(output)
    mtimes = times(output)
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0,
          "repeat generation succeeds")
    check(initial == files(output) and mtimes == times(output), "repeat generation preserves files and times")
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 0, "fresh check")
    check(mtimes == times(output), "check writes no metadata")
    check(run("generate", source, other, "--depfile", "uigen.d").returncode == 0, "second output directory")
    check(initial == files(other), "output independent of destination")
    check(not any(str(root).encode() in data for data in initial.values()), "no absolute source/output paths")
    code = initial["minimal.gen.cpp"]
    check(b"REVIEW_ONLY_SENTINEL" not in code and b"review.svg" not in code, "review content excluded")
    depfile = initial["uigen.d"]
    check(b"product.css" in depfile and b"review.css" not in depfile, "only product dependencies")
    check(b"$(XLUIGEN_SOURCE)" in depfile and b"$(XLUIGEN_OUT)" in depfile,
          "relocatable make dependencies")
    review = source / "review.css"
    review.write_text(review.read_text() + "\nunsupported review CSS is ignored\n")
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 0, "review edits do not stale code")
    css = source / "product.css"
    original_css = css.read_text()
    css.write_text(original_css.replace("#fcb400", "#00ff00"))
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 2, "CSS change invalidates output")
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "CSS regeneration")
    check(files(output)["minimal.gen.cpp"] != code, "source CSS embedded")
    stable = files(output)
    css.write_text(original_css + "\nmain { box-shadow: none; }")
    result = run("generate", source, output, "--depfile", "uigen.d", "--diagnostics", "json")
    check(result.returncode == 1 and json.loads(result.stderr), "invalid CSS has structured diagnostics")
    check(stable == files(output), "validation failure preserves all previous outputs")
    css.write_text(original_css)
    home = source / "home.html"
    text = home.read_text()
    home.write_text(text.replace("One source, two views", "Changed product heading"))
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 2, "HTML change invalidates output")
    home.write_text(text.replace('<section id="workspace"', '<img id="icon" src="icon.svg" style="width:40px;height:40px"><section id="workspace"'))
    icon = source / "icon.svg"
    shutil.copyfile(fixtures / "controls/icon.svg", icon)
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "used image embedded")
    check((output / "minimal.assets/icon.svg").read_bytes() == icon.read_bytes(), "resource bytes retained")
    icon.write_text(icon.read_text().replace("#fcb400", "#00ff00"))
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 2, "resource change invalidates output")
    (output / "unrelated.txt").write_text("keep")
    (output / "minimal.assets/unrelated.txt").write_text("keep")
    home.write_text(text)
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "resource removal rebuilds owned set")
    check(not (output / "minimal.assets/icon.svg").exists(), "obsolete owned resource removed")
    check((output / "unrelated.txt").read_text() == "keep" and
          (output / "minimal.assets/unrelated.txt").read_text() == "keep", "unrelated files preserved")
    (output / "minimal.gen.h").unlink()
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 2, "missing owned file is stale")
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "missing file restored")
    # Simulate an interrupted replacement after its journal and backup became durable.
    before = (output / "minimal.gen.cpp").read_bytes()
    transaction = output / ".minimal.transaction"
    (transaction / "old").mkdir(parents=True)
    (transaction / "old/minimal.gen.cpp").write_bytes(before)
    (transaction / "owner").write_text("xluigen/1 minimal")
    (transaction / "journal.json").write_text(json.dumps({"unit": "minimal", "depfile": "uigen.d",
        "oldDepfile": "uigen.d", "entries": [{"path": "minimal.gen.cpp", "existed": True}]}))
    (output / "minimal.gen.cpp").write_text("interrupted")
    interrupted = files(output)
    check(run("check", source, output, "--depfile", "uigen.d").returncode == 2,
          "interrupted replacement is not fresh")
    check(files(output) == interrupted, "interrupted check is read only")
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "journal rollback and regeneration")
    check((output / "minimal.gen.cpp").read_bytes() == before and not transaction.exists(), "rollback restored complete output")
    transaction.mkdir()
    (transaction / "owner").write_text("xluigen/1 minimal")
    (transaction / "unpublished").write_text("staged")
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0,
          "pre-journal interruption cleaned without publishing staged files")
    check(not transaction.exists(), "pre-publication staging removed")
    external = root / "external.txt"
    external.write_text("external")
    (output / "redirect").symlink_to(external)
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 74, "output links refused")
    check(external.read_text() == "external", "output boundary preserved")
    (output / "redirect").unlink()
    check(run("generate", source, output).returncode == 0 and not (output / "uigen.d").exists(),
          "previously owned depfile removed when omitted")
    controls = root / "controls"
    shutil.copytree(fixtures / "controls", controls)
    result = run("generate", controls, output)
    check(result.returncode == 0, result.stderr)
    check(run("generate", source, output, "--depfile", "uigen.d").returncode == 0, "first unit owns depfile")
    before_collision = files(output)
    check(run("generate", controls, output, "--depfile", "uigen.d").returncode == 74,
          "depfile already owned by another unit is refused")
    check(files(output) == before_collision, "ownership conflict preserves both units")
    font = (controls / "RobotoFlex.ttf").read_bytes()
    check((output / "controls.assets/RobotoFlex.ttf").read_bytes() == font, "TTF including NUL bytes preserved")
    checksum = hashlib.sha256(font).hexdigest()
    check(checksum == hashlib.sha256((output / "controls.assets/RobotoFlex.ttf").read_bytes()).hexdigest(),
          "font hash matches input")
    check((output / "minimal.gen.cpp").exists(), "another unit's output preserved")
    (controls / "RobotoFlex.ttf").write_bytes(b"\x00\x01\x00\x00" + b"\x00" * 20)
    # The font container header is validated here; face loading is the renderer's responsibility.
    check(run("check", controls, output).returncode == 2, "binary asset change affects content hash")
    data = json.loads((controls / "project.json").read_text())
    data["fonts"] = []
    (controls / "project.json").write_text(json.dumps(data))
    css = controls / "product.css"
    css.write_text(css.read_text() + "\n#first,#second { -xl-z-order: 5; }")
    result = run("generate", controls, output, "--diagnostics", "json")
    check(result.returncode == 1 and any("drawing" in d["message"] for d in json.loads(result.stderr)),
          "conflicting explicit paint orders rejected")
print(f"{checks} checks, 0 failures")
