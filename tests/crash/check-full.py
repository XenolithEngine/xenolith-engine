#!/usr/bin/env python3
"""Check production full capture and the offline minidump CLI."""

import argparse
import os
from pathlib import Path
import re
import resource
import select
import signal
import struct
import subprocess
import tempfile
import time


def command(tool, *args, status=0, env=None, timeout=65, preexec_fn=None):
    result = subprocess.run([tool, *args], capture_output=True, text=True, env=env, timeout=timeout, preexec_fn=preexec_fn)
    assert result.returncode == status, (result.args, result.returncode, result.stdout, result.stderr)
    return result.stdout + result.stderr


def capture(exe, directory, fixture, mode, settings, preexec_fn=None):
    env = {**os.environ, "SPRT_CRASH_DUMP_MODE": mode, "SPRT_CRASH_DUMP_DIR": str(directory),
           **settings}
    output = command(exe, "--capture", fixture, "0", status=-signal.SIGSEGV, env=env, preexec_fn=preexec_fn)
    files = list(directory.iterdir())
    assert len(files) == 1 and files[0].suffix == ".dmp", files
    dump = files[0]
    assert dump.stat().st_mode & 0o777 == 0o600
    fields = {name: int(value, 16) for name, value in re.findall(r"(\w+)=(0x[0-9a-f]+)", output)}
    return dump, fields


def check_memory(tool, dump, fields, mode):
    info = command(tool, "info", dump)
    registers = command(tool, "threads", dump)
    assert re.search(r"(?m)^\* \d+ pc=0x[0-9a-f]+ sp=0x[0-9a-f]+", registers), registers
    assert re.search(r"(?m)^#0 0x", command(tool, "stack", dump))
    if mode != "mini":
        assert re.search(rf"(?m)^region 0x{fields['guard']:x} 0x[0-9a-f]+ protect=0x1$", info), info
        assert ": a6" in command(tool, "memory", dump, hex(fields["heap"]), "1")
        assert ": c9" in command(tool, "memory", dump, hex(fields["file"]), "1")
    else:
        command(tool, "memory", dump, hex(fields["heap"]), "1", status=1)
    for address in ("secret", "guard"):
        error = command(tool, "memory", dump, hex(fields[address]), "1", status=1)
        assert hex(fields[address]) in error
    if mode == "holes":
        error = command(tool, "memory", dump, hex(fields["hole"] - 1), "2", status=1)
        assert hex(fields["hole"]) in error
    return registers


def payload_offset(dump, address):
    with dump.open("rb") as stream:
        stream.seek(8)
        count, directory = struct.unpack("<II", stream.read(8))
        for index in range(count):
            stream.seek(directory + index * 12)
            kind, _, loc = struct.unpack("<III", stream.read(12))
            if kind != 9:
                continue
            stream.seek(loc)
            length, offset = struct.unpack("<QQ", stream.read(16))
            for _ in range(length):
                start, size = struct.unpack("<QQ", stream.read(16))
                if start <= address < start + size:
                    return offset + address - start
                offset += size
    raise AssertionError("expected Memory64 payload")


def check_lldb_memory(tool, lldb, dump, fields):
    command(tool, "verify", dump)
    output = command(lldb, "--no-lldbinit", "--batch", "-O",
                     "settings set symbols.enable-external-lookup false", "--core", dump,
                     "-o", "thread list", "-o", "register read pc sp",
                     "-o", f"memory read -s 1 -f x -c 1 {hex(fields['heap'])}",
                     env={**os.environ, "DEBUGINFOD_URLS": ""})
    assert "SIGSEGV" in output and "0xa6" in output and "0x" in output, output


def verify_tools(tool, exe, archive, lldb):
    with tempfile.TemporaryDirectory(prefix="xl-crash-symbol-check-") as name:
        dump, _ = capture(exe, Path(name), "stack", "mini", {})
        raw = command(tool, "stack", dump)
        assert "crashLeaf" not in raw and "stop:" in raw
        resolved = command(tool, "stack", dump, "--symbols", archive)
        assert re.search(r"(?m)^#0 .*crashLeaf.*main\.cpp:\d+", resolved), resolved
        assert re.search(r"(?m)^#1 .*crashCaller.*main\.cpp:\d+", resolved), resolved
        with tempfile.TemporaryDirectory(prefix="xl-crash-wrong-symbols-") as wrong:
            expected = next((Path(archive) / ".build-id").rglob("*.elf"))
            path = Path(wrong) / expected.relative_to(archive)
            path.parent.mkdir(parents=True)
            # An ELF with a mismatching GNU build ID under the expected name must be rejected.
            identity = bytes.fromhex(expected.parent.name + expected.stem)
            image = expected.read_bytes()
            assert identity in image
            path.write_bytes(image.replace(identity, bytes([identity[0] ^ 1]) + identity[1:]))
            rejected = command(tool, "stack", dump, "--symbols", wrong)
            assert "crashLeaf" not in rejected
        if lldb:
            output = command(lldb, "--no-lldbinit", "--batch", "-O",
                             "settings set symbols.enable-external-lookup false",
                             "--core", dump, "-o", "bt", env={**os.environ, "DEBUGINFOD_URLS": ""})
            for symbol in ("crashLeaf", "crashCaller"):
                ours = next(row for row in resolved.splitlines() if symbol in row)
                theirs = next(row for row in output.splitlines() if symbol in row)
                assert re.search(r"main\.cpp:\d+", ours).group() == re.search(
                    r"main\.cpp:\d+", theirs).group(), (ours, theirs)
    print("[ OK ] optimized stack and symbol identity")


def check_publication(exe, tool):
    with tempfile.TemporaryDirectory(prefix="xl-crash-fsize-") as name:
        def restrict_output():
            resource.setrlimit(resource.RLIMIT_FSIZE, (256 * 1024, 256 * 1024))

        dump, _ = capture(exe, Path(name), "wide", "full", {}, preexec_fn=restrict_output)
        assert command(tool, "verify", dump).startswith("valid partial full: mini fallback")
        assert dump.stat().st_size <= 256 * 1024
    print("[ OK ] fallback after write failure")


def check_full_timeout(exe, tool):
    with tempfile.TemporaryDirectory(prefix="xl-crash-wide-timeout-") as name:
        directory = Path(name)
        env = {**os.environ, "SPRT_CRASH_DUMP_MODE": "full", "SPRT_CRASH_DUMP_DIR": name,
               "SPRT_CRASH_DUMP_TIMEOUT_MS": "1500"}
        with subprocess.Popen([exe, "--capture", "wide-256", "0"], env=env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as app:
            try:
                assert select.select([app.stdout], [], [], 5)[0] and app.stdout.readline().startswith(b"heap=")
                tasks = Path(f"/proc/{app.pid}/task/{app.pid}/children").read_text().split()
                assert len(tasks) == 1
                helper = int(tasks[0])
                app.stdin.write(b"\n")
                app.stdin.flush()
                deadline = time.monotonic() + 5
                while not list(directory.glob("*.collector.part")):
                    assert app.poll() is None and time.monotonic() < deadline
                    time.sleep(0.001)
                os.kill(helper, signal.SIGSTOP)
                assert app.wait(timeout=5) == -signal.SIGSEGV
                assert not Path(f"/proc/{helper}/stat").exists()
            finally:
                if app.poll() is None:
                    app.kill()
        (dump,) = directory.iterdir()
        assert command(tool, "verify", dump).startswith("valid partial full: mini fallback")
    print("[ OK ] timeout after the fallback is ready")


def check_retention(exe, tool):
    with tempfile.TemporaryDirectory(prefix="xl-crash-retention-") as name:
        data = Path(name)
        directory = data / "org.stappler.CrashTest" / "crash-dumps"
        directory.mkdir(parents=True, mode=0o700)
        env = {**os.environ, "XDG_DATA_HOME": name, "SPRT_CRASH_DUMP_MODE": "mini"}
        env.pop("SPRT_CRASH_DUMP_DIR", None)
        for item in ("1-1.dmp", "1-2.dmp", "1-3.dmp"):
            command(exe, "--emit", "linux", "x86-64", "mini", directory / item,
                    env={**env, "SPRT_CRASH_DUMP_MODE": "off"})
        now = time.time()
        os.utime(directory / "1-1.dmp", (now - 8 * 86400, now - 8 * 86400))
        os.utime(directory / "1-2.dmp", (now - 60, now - 60))
        with (directory / "1-2.dmp").open("r+b") as file:
            file.truncate(2 * 1024**3)
        foreign = directory / "1-4.dmp"
        foreign.write_bytes(b"foreign file")
        os.utime(foreign, (now - 8 * 86400, now - 8 * 86400))
        command(exe, "--capture", "exit", "0", env={**env, "SPRT_CRASH_DUMP_DIR": str(directory)})
        assert len(list(directory.iterdir())) == 4
        command(exe, "--capture", "exit", "0", env=env)
        assert sorted(p.name for p in directory.iterdir()) == ["1-3.dmp", "1-4.dmp"]
        assert command(tool, "verify", directory / "1-3.dmp").startswith("valid mini")
    print("[ OK ] retention in the default directory")


def benchmark(exe, tool):
    for size in (64, 128, 256):
        with tempfile.TemporaryDirectory(prefix="xl-crash-bench-") as name:
            env = {**os.environ, "SPRT_CRASH_DUMP_MODE": "full", "SPRT_CRASH_DUMP_DIR": name}
            with subprocess.Popen([exe, "--capture", f"wide-{size}", "0"], env=env,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE) as app:
                try:
                    assert app.stdout.readline().startswith(b"heap=")
                    task = Path(f"/proc/{app.pid}/task/{app.pid}/children").read_text().split()
                    assert len(task) == 1
                    status = Path(f"/proc/{task[0]}/status")
                    peak = 0
                    start = time.monotonic()
                    app.stdin.write(b"\n")
                    app.stdin.flush()
                    while app.poll() is None:
                        try:
                            match = re.search(r"(?m)^VmHWM:\s*(\d+)", status.read_text())
                            if match:
                                peak = max(peak, int(match[1]))
                        except (FileNotFoundError, ProcessLookupError):
                            pass
                        if time.monotonic() - start > 15:
                            raise TimeoutError("collector exceeded benchmark deadline")
                        time.sleep(0.001)
                    elapsed = time.monotonic() - start
                    assert app.returncode == -signal.SIGSEGV and peak
                finally:
                    if app.poll() is None:
                        app.kill()
            (dump,) = Path(name).glob("*.dmp")
            assert command(tool, "verify", dump).startswith("valid full")
            print(f"[ OK ] {size} MiB mapping, {dump.stat().st_size} bytes in {elapsed:.3f}s,"
                  f" collector peak {peak} KiB")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("crashtest", type=Path)
    parser.add_argument("xldump", type=Path)
    parser.add_argument("--large", action="store_true")
    parser.add_argument("--bench", action="store_true")
    parser.add_argument("--lldb")
    parser.add_argument("--symbols", type=Path)
    args = parser.parse_args()
    exe, tool = args.crashtest.resolve(), args.xldump.resolve()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    if args.bench:
        benchmark(exe, tool)
        return
    cases = [
        ("mini", "wide", "mini", {}, "valid mini"),
        ("full", "wide", "full", {}, "valid full"),
        ("holes", "wide-holes", "full", {}, "valid partial full: unreadable pages"),
        ("limit", "wide", "full", {"SPRT_CRASH_DUMP_MAX_BYTES": "65536"}, "valid partial"),
    ]
    if args.large:
        cases = [("large", "wide-large", "full",
                  {"SPRT_CRASH_DUMP_MAX_BYTES": str(5 * 1024**3), "SPRT_CRASH_DUMP_TIMEOUT_MS": "60000"},
                  "valid full")]
    for label, fixture, mode, settings, expected in cases:
        with tempfile.TemporaryDirectory(prefix=f"xl-crash-{label}-") as name:
            start = time.monotonic()
            dump, fields = capture(exe, Path(name), fixture, mode, settings)
            elapsed = time.monotonic() - start
            state = command(tool, "verify", dump)
            assert state.startswith(expected), state
            if label == "limit":
                assert dump.stat().st_size <= 65536
            else:
                check_memory(tool, dump, fields, label)
                if args.lldb and label == "full":
                    check_lldb_memory(tool, args.lldb, dump, fields)
            if label != "large":
                with dump.open("r+b") as file:
                    file.truncate(64)
                command(tool, "verify", dump, status=1)
                print(f"[ OK ] {label}")
            else:
                assert dump.stat().st_size > 2**32
                assert payload_offset(dump, fields["heap"]) > 2**32
                print(f"[ OK ] {label}, {dump.stat().st_size} bytes in {elapsed:.2f}s")
    if not args.large:
        check_publication(exe, tool)
        check_full_timeout(exe, tool)
        check_retention(exe, tool)
    if args.symbols:
        verify_tools(tool, exe, args.symbols.resolve(), args.lldb)


if __name__ == "__main__":
    main()
