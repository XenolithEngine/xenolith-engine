#!/usr/bin/env python3
"""Build the WS-0 dependency probes and record compile/link/native evidence as JSON."""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT / "tests/thirdparty"
TESTS = (
    "webserver_versions", "webserver_quic_api", "webserver_compression",
    "webserver_sqlite", "openssl_tls_memory",
)
HEADERS = {
    "openssl": ("openssl/opensslv.h", "OPENSSL_VERSION_STR"),
    "ngtcp2": ("ngtcp2/version.h", "NGTCP2_VERSION"),
    "nghttp3": ("nghttp3/version.h", "NGHTTP3_VERSION"),
    "zlib": ("zlib.h", "ZLIB_VERSION"),
    "sqlite": ("sqlite3.h", "SQLITE_VERSION"),
}
ARCHIVES = (
    "libssl.a", "libcrypto.a", "libngtcp2.a", "libngtcp2_crypto_ossl.a",
    "libnghttp3.a", "libz.a", "libbrotlienc.a", "libbrotlidec.a",
    "libbrotlicommon.a", "libsqlite3.a",
)


def identity(path):
    if not path.is_file():
        return {"path": str(path), "exists": False}
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"path": str(path.resolve()), "exists": True, "sha256": digest.hexdigest()}


def recipe_versions():
    text = (ROOT / "runtime/toolchains/src.mk").read_text()
    versions = {}
    for name in (*HEADERS, "brotli"):
        match = re.search(rf"^{name}_URL\s*:?=\s*(\S+)", text, re.M)
        if not match:
            raise ValueError(f"missing recipe URL for {name}")
        url = match[1]
        if name == "sqlite":
            number = int(re.search(r"amalgamation-(\d+)\.", url)[1])
            version = f"{number // 1000000}.{number // 10000 % 100}.{number // 100 % 100}"
        else:
            version = re.search(r"(?:v|-)(\d+\.\d+(?:\.\d+)*)\.(?:tar|zip)", url)[1]
        versions[name] = version
    return versions


def native_target(target):
    arch = {"arm64": "aarch64", "amd64": "x86_64"}.get(platform.machine(), platform.machine())
    triple = target.split("+", 1)[0]
    if platform.system() == "Darwin":
        return triple == f"{arch}-apple-macosx"
    if platform.system() == "Linux":
        libc = "musl" if platform.libc_ver()[0] == "musl" else "gnu"
        return triple == f"{arch}-unknown-linux-{libc}"
    return False


def run_logged(command, log, env, timeout):
    try:
        result = subprocess.run(command, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors="replace",
                                timeout=timeout)
        output, code = result.stdout, result.returncode
    except subprocess.TimeoutExpired as error:
        output = error.stdout or b""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
        output += f"\nTIMEOUT after {timeout}s\n"
        code = 124
    log.write_text(output)
    return code, output


def probe(target, cli, report_dir, recipes, jobs, require_run):
    if not re.fullmatch(r"[a-zA-Z0-9_+.\-]+", target):
        raise ValueError(f"invalid target: {target!r}")
    if not (target.endswith("-linux-gnu") or target.endswith("-linux-musl")
            or re.fullmatch(r"(?:aarch64|x86_64)-apple-macosx(?:\+open)?", target)):
        raise ValueError(f"WS-0 supports Linux and macOS only: {target}")
    logs = report_dir / target
    logs.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, WS0_REPORT_METADATA="1", WS0_PROFILE="1")
    # A command-line dependency probe is independent of app bundle installation.
    env["LOCAL_MACOS_BUNDLE"] = "0"
    command = [cli, "build", str(PROJECT), "--engine", str(ROOT), "--target", target,
               "--jobs", str(jobs)]
    code, output = run_logged(command, logs / "build.log", env, 1800)
    metadata = dict(re.findall(r"WS0_META ([a-z]+)=(.*?) WS0_END", output))
    entry = {"target": target, "build": {"command": command, "returncode": code,
             "log": str(logs / "build.log"), "status": "passed" if code == 0 else "failed"},
             "metadata": metadata, "versions": {}, "archives": [], "errors": [],
             "runtime": {"status": "not-run", "reason": "build failed"}}
    errors = entry["errors"]
    if code:
        errors.append(f"compile/link failed (exit {code}); see build.log")
    if metadata.get("target") != target or not metadata.get("sysroot"):
        errors.append("build did not report the requested target and effective sysroot")
    else:
        sysroot = Path(metadata["sysroot"])
        entry["target_definition"] = identity(sysroot / "target.mk")
        for name, (header, macro) in HEADERS.items():
            file = sysroot / "usr/include" / header
            match = re.search(rf'^\s*#\s*define\s+{macro}\s+"([^"]+)"',
                              file.read_text() if file.exists() else "", re.M)
            version = match[1] if match else None
            entry["versions"][name] = {"header": version, "runtime": None,
                                       "recipe": recipes[name], "header_file": identity(file)}
            if version is None:
                errors.append(f"missing {name} version header")
        entry["versions"]["brotli"] = {"header": None, "runtime": None,
                                          "recipe": recipes["brotli"],
                                          "note": "Public headers expose no version macro"}
        entry["archives"] = [identity(sysroot / "usr/lib" / name) for name in ARCHIVES]
        errors.extend(f"missing archive {a['path']}" for a in entry["archives"] if not a["exists"])
    executable = Path(metadata.get("executable") or "/nonexistent-ws0-binary")
    if code == 0 and not executable.is_file():
        errors.append("successful build did not produce its reported executable")
    if code == 0 and executable.is_file():
        entry["executable"] = identity(executable)
        if not native_target(target):
            entry["runtime"] = {"status": "not-run", "reason": "requires native target OS/arch"}
            if require_run:
                errors.append("native execution is required but target differs from host")
        elif not errors:
            run_code, text = run_logged([str(executable), *TESTS], logs / "run.log", env, 120)
            checks = []
            section = None
            sections = []
            for line in text.splitlines():
                match = re.fullmatch(r"==== (\w+) ====", line)
                if match:
                    section = match[1]
                    sections.append(section)
                match = re.match(r"\[( OK |FAIL)\] (.*)", line)
                if match:
                    checks.append({"test": section, "name": match[2],
                                   "passed": match[1] == " OK "})
                if line.startswith("WS0_VERSION "):
                    version = json.loads(line[len("WS0_VERSION "):])
                    name = version["library"]
                    if name not in entry["versions"]:
                        errors.append(f"unexpected runtime version record: {name}")
                        continue
                    if entry["versions"][name]["header"] != version["header"]:
                        errors.append(f"{name}: compiled header differs from reported sysroot")
                    entry["versions"][name]["runtime"] = version["runtime"]
            summary = re.search(r"(\d+) checks, (\d+) failures", text)
            valid = (run_code == 0 and summary and int(summary[2]) == 0
                     and int(summary[1]) == len(checks) and checks
                     and all(c["passed"] for c in checks) and sections == list(TESTS)
                     and all(v["runtime"] for v in entry["versions"].values()))
            entry["runtime"] = {"status": "passed" if valid and not errors else "failed",
                                 "returncode": run_code, "checks": checks,
                                 "log": str(logs / "run.log")}
            if not valid:
                errors.append("required native probes failed or evidence is incomplete; see run.log")
    for value in entry["versions"].values():
        observed = value["runtime"] or value["header"]
        value["recipe_matches_observed"] = observed == value["recipe"] if observed else None
    entry["status"] = ("failed" if errors else "passed" if entry["runtime"]["status"] == "passed"
                       else "compile-verified")
    return entry


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", action="append", required=True)
    parser.add_argument("--report", type=Path, default=PROJECT / "stappler-build/ws0/report.json")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--require-run", action="store_true",
                        help="fail when a requested target cannot run natively")
    args = parser.parse_args()
    report = args.report.resolve()
    report.parent.mkdir(parents=True, exist_ok=True)
    result = {"schema_version": 1, "engine": str(ROOT), "targets": [], "complete": False}
    try:
        cli = shutil.which("xenolith-cli")
        if not cli:
            raise ValueError("xenolith-cli is required for this SDK report driver")
        recipes = recipe_versions()
        for target in dict.fromkeys(args.target):
            entry = probe(target, cli, report.parent, recipes, max(1, args.jobs), args.require_run)
            result["targets"].append(entry)
            print(f"{target}: {entry['status']}", flush=True)
            for error in entry["errors"]:
                print(f"  {error}", file=sys.stderr, flush=True)
        result["complete"] = all(e["status"] == "passed" for e in result["targets"])
    except (ValueError, OSError, KeyError, TypeError) as error:
        result["error"] = str(error)
        print(f"WS-0: {error}", file=sys.stderr)
    finally:
        report.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
    print(f"Report: {report}")
    if result.get("error") or any(e["status"] == "failed" for e in result["targets"]):
        return 1
    if not result["complete"]:
        print("PARTIAL: compile/link verified; native runtime evidence is still required")
    return 0


if __name__ == "__main__":
    sys.exit(main())
