#!/usr/bin/env python3
"""Check real crash capture in a subprocess on Linux/glibc."""

import argparse
import os
import re
import resource
import select
import signal
import subprocess
import tempfile
from pathlib import Path


def inspect(exe, directory, sig, coverage, minimum_threads, marker=False):
    artifacts = list(directory.iterdir())
    assert len(artifacts) == 1 and artifacts[0].suffix == ".dmp", artifacts
    dump = artifacts[0]
    assert dump.stat().st_mode & 0o777 == 0o600
    output = subprocess.check_output([exe, "--inspect-capture", dump], text=True,
                                     env={**os.environ, "SPRT_CRASH_DUMP_MODE": "off"})
    fields = dict(re.findall(r"(\w+)=([a-f0-9]+)", output))
    assert int(fields["coverage"]) in coverage and int(fields["signal"]) == sig, output
    assert int(fields["threads"]) >= minimum_threads and int(fields["pc"], 16), output
    if marker:
        assert int(fields["modules"]) and int(fields["marker"]) == 1, output
    return dump


def run(exe, directory, mode, **values):
    env = {**os.environ, "SPRT_CRASH_DUMP_DIR": str(directory), "SPRT_CRASH_DUMP_MODE": "mini",
           **values}
    return subprocess.run([exe, "--capture", mode, "0"], env=env, timeout=8, capture_output=True)


def disrupt(exe, directory, stop):
    env = {**os.environ, "SPRT_CRASH_DUMP_DIR": str(directory), "SPRT_CRASH_DUMP_MODE": "mini",
           "SPRT_CRASH_DUMP_TIMEOUT_MS": "300"}
    child = subprocess.Popen([exe, "--capture", "wait", "0"], env=env, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    helper = None
    try:
        assert select.select([child.stdout], [], [], 5)[0] and child.stdout.readline() == b"ready\n"
        tasks = Path(f"/proc/{child.pid}/task/{child.pid}/children").read_text().split()
        assert len(tasks) == 1, tasks
        helper = int(tasks[0])
        os.kill(helper, signal.SIGSTOP if stop else signal.SIGKILL)
        child.send_signal(signal.SIGSEGV)
        _, stderr = child.communicate(timeout=5)
        assert child.returncode == -signal.SIGSEGV, stderr
        inspect(exe, directory, signal.SIGSEGV, (4,), 1)
    finally:
        if child.poll() is None:
            child.kill()
            child.wait(timeout=5)
        if helper is not None:
            status = Path(f"/proc/{helper}/stat")
            assert not status.exists(), f"collector {helper} was not reaped"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("crashtest", type=Path)
    parser.add_argument("--lldb", default=None)
    args = parser.parse_args()
    exe = args.crashtest.resolve()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    invalid = subprocess.run([exe, "--sprt-internal=crash-collector"], timeout=5)
    assert invalid.returncode == 2
    for mode in ("exit", "reinitialize", "off", "main", "worker", "parallel", "abort",
                 "previous", "direct", "denied", "overflow",
                 "max-bytes", "collector-dead", "collector-timeout", "directory-denied"):
        with tempfile.TemporaryDirectory(prefix="xl-crash-capture-") as temp:
            directory = Path(temp)
            if mode in ("collector-dead", "collector-timeout"):
                disrupt(exe, directory, mode == "collector-timeout")
            elif mode in ("exit", "reinitialize"):
                assert run(exe, directory, mode).returncode == 0 and not list(directory.iterdir())
            elif mode == "off":
                result = run(exe, directory, "main", SPRT_CRASH_DUMP_MODE="off")
                assert result.returncode == -signal.SIGSEGV and not list(directory.iterdir())
            elif mode == "directory-denied":
                directory.chmod(0o755)
                result = run(exe, directory, "main")
                assert result.returncode == -signal.SIGSEGV and not list(directory.iterdir())
            else:
                sig = signal.SIGABRT if mode == "abort" else signal.SIGSEGV
                test = "worker" if mode == "max-bytes" else mode
                values = {"SPRT_CRASH_DUMP_MAX_BYTES": "4096"} if mode == "max-bytes" else {}
                result = run(exe, directory, test, **values)
                assert result.returncode == (42 if mode == "previous" else -sig), (
                    mode, result.returncode, result.stderr)
                coverage = (4,) if mode in ("direct", "denied") else (3, 4) if mode == "max-bytes" else (1, 3)
                dump = inspect(exe, directory, sig, coverage, 2 if mode in ("worker", "overflow") else 1,
                               marker=mode in ("worker", "main"))
                if mode == "max-bytes":
                    assert dump.stat().st_size <= 4096
                if args.lldb and mode == "worker":
                    output = subprocess.check_output(
                        [args.lldb, "--no-lldbinit", "-b", "-O", "settings set symbols.enable-external-lookup false",
                         "--core", dump, "-o", "thread list",
                         "-o", "register read pc sp", "-o", "image list"],
                        text=True, stderr=subprocess.STDOUT, timeout=45,
                        env={**os.environ, "DEBUGINFOD_URLS": ""})
                    assert "SIGSEGV" in output and "crashtest" in output, output
            print(f"[ OK ] {mode}", flush=True)


if __name__ == "__main__":
    main()
