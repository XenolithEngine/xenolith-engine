#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise real macOS crashes and ad-hoc signing profiles in temporary app copies."""

import argparse
import json
import os
import plistlib
import re
import resource
import select
import shutil
import signal
import subprocess
import tempfile
import time
import uuid
from pathlib import Path

OWNER_MODE = 0o600


def command(*args, **kwargs):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT, timeout=45, **kwargs)


def sign(source, root, profile, executable, name=None):
    app = root / f"{profile}.app"
    shutil.copytree(source, app, symlinks=True)
    if name is not None:
        directory = app / "Contents" / "MacOS"
        (directory / executable).rename(directory / name)
        executable = name
        plist = app / "Contents" / "Info.plist"
        info = plistlib.loads(plist.read_bytes())
        info.update(CFBundleExecutable=name, CFBundleName=name, CFBundleIdentifier=f"org.stappler.{name}")
        plist.write_bytes(plistlib.dumps(info))
    options = []
    if profile in {"hardened", "sandbox", "developer"}:
        options = ["--options", "runtime"]
        entitlements = {}
        if profile == "developer":
            entitlements = {"com.apple.security.get-task-allow": True,
                            "com.apple.security.cs.debugger": True}
        if profile == "sandbox":
            entitlements = {"com.apple.security.app-sandbox": True}
        if entitlements:
            plist = root / f"{profile}.plist"
            plist.write_bytes(plistlib.dumps(entitlements))
            options += ["--entitlements", plist]
    command("codesign", "--force", "--sign", "-", *options, app)
    command("codesign", "--verify", "--strict", app)
    return app / "Contents" / "MacOS" / executable


def environment(mode, directory, **overrides):
    env = {key: value for key, value in os.environ.items() if not key.startswith("SPRT_CRASH_DUMP_")}
    env.update(SPRT_CRASH_DUMP_MODE=mode, **overrides)
    if directory is not None:
        env["SPRT_CRASH_DUMP_DIR"] = str(directory)
    return env


def inspect(cli, directory, architecture, sig, coverage, minimum_threads=1):
    artifacts = list(directory.iterdir())
    assert len(artifacts) == 1 and artifacts[0].suffix == ".dmp", artifacts
    dump = artifacts[0]
    assert dump.stat().st_mode & 0o777 == OWNER_MODE
    info = command(cli, "info", dump)
    assert f"platform 0x8101\n" in info and f"architecture {architecture}\n" in info, info[:800]
    assert f" signal={sig.value} " in info, info[:800]
    assert command(cli, "verify", dump).split()[1] in coverage, info[:800]
    threads = command(cli, "threads", dump)
    assert threads.count("\n") >= minimum_threads and threads.count("*") == 1, threads
    return dump, info


def exercise(exe, directory, scenario, mode="mini", expected=-signal.SIGSEGV, **overrides):
    result = subprocess.run([exe, "--crash-macos", scenario, "0"],
                            env=environment(mode, directory, **overrides),
                            capture_output=True, text=True, timeout=20)
    allowed = (expected,) if isinstance(expected, int) else expected
    assert result.returncode in allowed, (scenario, result.returncode, result.stdout, result.stderr)
    return result


def disrupt(exe, directory, kind):
    env = environment("full", directory, SPRT_CRASH_DUMP_TIMEOUT_MS="900")
    child = subprocess.Popen([exe, "--crash-macos", "recover", "0"], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    collector = None
    try:
        assert select.select([child.stdout], [], [], 8)[0] and child.stdout.readline() == b"ready\n"
        collector = int(command("pgrep", "-P", str(child.pid)).strip())
        os.kill(collector, kind)
        _, error = child.communicate(b"\n", timeout=8)
        assert child.returncode == 42, (child.returncode, error)
        try:
            os.kill(collector, 0)
        except ProcessLookupError:
            pass
        else:
            raise AssertionError(f"collector {collector} survived")
    finally:
        if child.poll() is None:
            if collector is not None:
                try:
                    os.kill(collector, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            child.kill()
            child.communicate(timeout=5)


def check_report(exe, directory):
    reports = Path.home() / "Library" / "Logs" / "DiagnosticReports"
    before = set(reports.glob(f"{exe.name}-*.ips"))
    directory.mkdir(mode=0o700)
    with subprocess.Popen([exe, "--crash-macos", "stack", "0"],
                          env=environment("mini", directory)) as proc:
        pid = proc.pid
        assert proc.wait(timeout=20) == -signal.SIGSEGV
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        for report in set(reports.glob(f"{exe.name}-*.ips")) - before:
            try:
                _, body = report.read_text().split("\n", 1)
                entry = json.loads(body)
            except (OSError, ValueError):
                continue
            if entry.get("pid") == pid and entry.get("exception", {}).get("type") == "EXC_BAD_ACCESS":
                print(f"[ OK ] system report {report.name}", flush=True)
                return
        time.sleep(0.25)
    raise AssertionError(f"no system crash report for PID {pid}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("xldump", type=Path)
    parser.add_argument("symbols", type=Path)
    parser.add_argument("--arch", choices=("aarch64", "x86-64"), required=True)
    parser.add_argument("--lldb", default=None)
    parser.add_argument("--system-report", action="store_true")
    parser.add_argument("--skip-developer", action="store_true",
                        help="run on a machine where developer task ports are disabled")
    args = parser.parse_args()
    app, cli = args.app.resolve(), args.xldump.resolve()
    symbols = args.symbols.resolve()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    assert subprocess.run([app / "Contents" / "MacOS" / app.stem,
                           "--sprt-internal=crash-collector"], timeout=10).returncode == 2
    with tempfile.TemporaryDirectory(prefix="xl-crash-macos-") as temporary:
        root = Path(temporary).resolve()
        plain = sign(app, root, "plain", app.stem)
        if args.system_report:
            report = sign(app, root, "plain-report", app.stem, f"xlcrash-{uuid.uuid4().hex[:12]}")
            check_report(report, root / "system-report")
        for case in ("exit", "off", "stack", "worker", "parallel", "overflow", "abort", "raised", "previous",
                     "directory-denied", "min-budget", "hardened", "sandbox"):
            directory = root / case
            if case == "sandbox":
                # An explicit path outside the container should fail while the app's default
                # writable location in the container remains usable.
                directory = None
            else:
                directory.mkdir(mode=0o755 if case == "directory-denied" else 0o700)
            if case == "exit":
                exercise(plain, directory, case, expected=0)
                assert not list(directory.iterdir())
            elif case in ("off", "directory-denied"):
                exercise(plain, directory, "stack", mode="off" if case == "off" else "mini")
                assert not list(directory.iterdir())
            elif case == "sandbox":
                sandbox = sign(app, root, "sandbox", app.stem)
                explicit = root / "sandbox-denied"
                explicit.mkdir(mode=0o700)
                exercise(sandbox, explicit, "stack", mode="full")
                assert not list(explicit.iterdir())
                container = Path.home() / "Library" / "Containers" / "org.stappler.CrashTest"
                existing = set(container.rglob("*.dmp"))
                exercise(sandbox, None, "stack", mode="full")
                dumps = set(container.rglob("*.dmp")) - existing
                assert len(dumps) == 1, dumps
                dump, = dumps
                assert "valid partial full: Mach task access unavailable" in command(cli, "verify", dump)
                dump.unlink()
            elif case == "hardened":
                exe = sign(app, root, case, app.stem)
                exercise(exe, directory, "stack", mode="full")
                _, info = inspect(cli, directory, args.arch, signal.SIGSEGV, {"partial"})
                assert "reason full: Mach task access unavailable" in info and "\nregion " not in info
            else:
                sig = signal.SIGABRT if case == "abort" else signal.SIGSEGV
                limit = {"SPRT_CRASH_DUMP_MAX_BYTES": "4096"} if case == "min-budget" else {}
                expected = {"previous": 42, "overflow": (-signal.SIGBUS, -signal.SIGSEGV)}
                result = exercise(plain, directory, "stack" if limit else case,
                                  expected=expected.get(case, -sig), **limit)
                if case == "overflow":
                    sig = signal.Signals(-result.returncode)
                coverage = {"mini", "partial"}
                if case in {"min-budget", "overflow"}:
                    coverage.add("emergency")
                if case == "min-budget":
                    coverage.remove("mini")
                dump, info = inspect(cli, directory, args.arch, sig, coverage,
                                     2 if case in {"worker", "parallel"} else 1)
                if limit:
                    assert dump.stat().st_size <= 4096
                if case == "stack":
                    trace = command(cli, "stack", dump, "--symbols", symbols)
                    assert re.search(r"#0 .*crashMacLeaf.*main.cpp:\d+", trace), trace
                    assert re.search(r"#1 .*crashMacCaller.*main.cpp:\d+", trace), trace
                    if args.lldb:
                        result = command(args.lldb, "--no-lldbinit", "-b", "--core", dump,
                                         "-o", "thread list", "-o", "register read pc sp", "-o", "image list")
                        registers = command(cli, "threads", dump)
                        pc, sp = re.search(r"^\* .*pc=(0x[0-9a-f]+) sp=(0x[0-9a-f]+)",
                                           registers, re.M).groups()
                        assert "EXC_BAD_ACCESS" in result and "crashtest" in result, result[:2500]
                        reported = re.search(r"^\s*(?:pc|rip) = (0x[0-9a-f]+)", result, re.M)
                        stack = re.search(r"^\s*(?:sp|rsp) = (0x[0-9a-f]+)", result, re.M)
                        assert reported and stack, result[:2500]
                        assert int(reported.group(1), 16) == int(pc, 16)
                        assert int(stack.group(1), 16) == int(sp, 16)
            print(f"[ OK ] {case}", flush=True)
        if not args.skip_developer:
            developer = sign(app, root, "developer", app.stem)
            full = root / "full"
            full.mkdir(mode=0o700)
            max_bytes = (512 if args.arch == "x86-64" else 128) * 1024 * 1024
            output = exercise(developer, full, "wide", mode="full", SPRT_CRASH_DUMP_MAX_BYTES=str(max_bytes))
            dump, info = inspect(cli, full, args.arch, signal.SIGSEGV, {"partial", "full"})
            assert "\nregion " in info and dump.stat().st_size <= max_bytes, info[:500]
            address = re.search(r"heap=(0x[0-9a-f]+)", output.stdout).group(1)
            assert command(cli, "memory", dump, address, "1").strip().endswith(": a6")
            print("[ OK ] developer wide memory and byte limit", flush=True)
            for sig in (signal.SIGKILL, signal.SIGSTOP):
                directory = root / sig.name
                directory.mkdir(mode=0o700)
                disrupt(developer, directory, sig)
                _, info = inspect(cli, directory, args.arch, signal.SIGSEGV, {"partial"})
                assert "full: Mach collector failed or timed out" in info
                print(f"[ OK ] collector {sig.name}", flush=True)


if __name__ == "__main__":
    main()
