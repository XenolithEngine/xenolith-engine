#!/usr/bin/env python3
"""Exercise native Windows SEH captures through Wine and the offline reader."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def windows_path(path):
    return "Z:" + str(path.resolve()).replace("/", "\\")


def run(command, env, success=True):
    result = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    if success:
        assert result.returncode == 0, (command, result.stdout, result.stderr)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("crashtest", type=Path)
    parser.add_argument("xldump", type=Path)
    parser.add_argument("--symbols", type=Path)
    parser.add_argument("--allow-wine-overflow-skip", action="store_true")
    args = parser.parse_args()
    wine = ["wine", args.crashtest.resolve()]
    tool = [args.xldump.resolve()]
    host = {key: value for key, value in os.environ.items() if not key.startswith("SPRT_CRASH_DUMP_")}
    child = {**host, "WINEDEBUG": "-all"}
    result = run(wine + ["--sprt-internal=crash-collector"], child, False)
    assert result.returncode == 2, result

    with tempfile.TemporaryDirectory(prefix="crash-windows-") as temp:
        root = Path(temp)
        for label, mode, fault, status, coverage in [
            ("off", "off", "write", 0xC0000005, None),
            ("normal", "mini", "normal", 0, None),
            ("missing", "mini", "write", 0xC0000005, None),
            ("handled", "mini", "handled", 0, None),
            ("mini", "mini", "markers", 0xC0000005, "mini"),
            ("overflow", "mini", "worker-overflow", 0xC00000FD, "mini"),
            ("abort", "mini", "abort", 0xC000001D, "mini"),
            ("terminate", "mini", "terminate", 0xC000001D, "mini"),
            ("full", "full", "markers", 0xC0000005, "full"),
            ("budget", "full", "markers", 0xC0000005, "partial"),
            ("minimum", "full", "write", 0xC0000005, "emergency"),
            ("dead", "mini", "collector-dead", 0xC0000005, "emergency"),
            ("timeout", "mini", "collector-timeout", 0xC0000005, "emergency"),
        ]:
            directory = root / (label + "-ю")
            directory.mkdir()
            marker = root / "marker.bin"
            marker.write_bytes(bytes(4096))
            env = {
                **child,
                "SPRT_CRASH_DUMP_MODE": mode,
                "SPRT_CRASH_DUMP_DIR": windows_path(directory),
                "XL_CRASH_FIXTURE_FILE": windows_path(marker),
            }
            if label == "budget":
                env["SPRT_CRASH_DUMP_MAX_BYTES"] = str(1024 * 1024)
            if label == "minimum":
                env["SPRT_CRASH_DUMP_MAX_BYTES"] = "4096"
            if label == "missing":
                env["SPRT_CRASH_DUMP_DIR"] = windows_path(directory / "absent")
            if label == "timeout":
                env["SPRT_CRASH_DUMP_TIMEOUT_MS"] = "1200"
            result = run(wine + ["--supervise-windows", fault], env)
            expected = f"EXIT=0x{status:08x}"
            if label == "overflow" and args.allow_wine_overflow_skip and expected not in result.stdout:
                assert "overflow worker wait=0 status=0x00000000" in result.stdout, result.stdout
                trace = run(wine + ["--supervise-windows", fault], {**env, "WINEDEBUG": "+seh"})
                if expected not in trace.stdout:
                    assert "overflow worker wait=0 status=0x00000000" in trace.stdout, trace.stdout
                    assert "virtual_setup_exception stack overflow" in trace.stderr, trace.stderr
                    assert not list(directory.glob("*.dmp")), list(directory.iterdir())
                    print("overflow: skipped (Wine dropped the thread before SEH dispatch)")
                    continue
                result = trace
                for temporary in directory.glob("*.part"):
                    temporary.unlink()
            assert expected in result.stdout, (label, result.stdout, result.stderr)
            files = list(directory.iterdir())
            if coverage is None:
                assert not files, (label, files)
                print(f"{label}: ok")
                continue
            assert len(files) == 1 and files[0].suffix == ".dmp", (label, files)
            dump = files[0]
            verified = run(tool + ["verify", dump], host).stdout
            # The stack pointer at an actual guard fault can be outside a readable stack.
            if label == "overflow":
                assert verified.startswith(("valid mini", "valid partial")), verified
            elif label == "minimum":
                assert verified.startswith(("valid partial", "valid emergency")), verified
            else:
                assert verified.startswith(f"valid {coverage}"), (label, verified)
            if label in ("mini", "full"):
                run(wine + ["--check-windows-streams", mode, windows_path(dump)], child)
                markers = re.search(r"HEAP=(0x[0-9a-f]+) MAP=(0x[0-9a-f]+) "
                                    r"GUARD=(0x[0-9a-f]+) TID=(\d+)", result.stdout)
                assert markers, result.stdout
                heap, mapped, guard, tid = markers.groups()
                threads = run(tool + ["threads", dump], host).stdout
                assert re.search(rf"(?m)^  {tid} pc=", threads), threads
                for address, value in ((heap, "72cc706d0356159b"), (mapped, "72483bc795cd8416")):
                    memory = run(tool + ["memory", dump, address, "8"], host, False)
                    if label == "full":
                        assert memory.returncode == 0 and value in memory.stdout.replace(" ", ""), memory
                    else:
                        assert memory.returncode != 0, memory
                if label == "full":
                    assert run(tool + ["memory", dump, guard, "1"], host, False).returncode != 0
                    info = run(tool + ["info", dump], host).stdout
                    assert f"region {guard} 0x1000 protect=0x104" in info, guard
                if args.symbols:
                    stack = run(tool + ["stack", dump, "--symbols", args.symbols.resolve()], host).stdout
                    assert re.search(r"(?m)^#0 .*crashWindowsLeaf .*main.cpp:\d+", stack), stack
                    assert re.search(r"(?m)^#1 .*crashWindowsCaller .*main.cpp:\d+", stack), stack
                    if label == "mini":
                        wrong = root / "wrong"
                        for offset in (8, 24):
                            shutil.copytree(args.symbols / ".pe", wrong / ".pe")
                            for symbol_index in (wrong / ".pe").glob("*/symbols.idx"):
                                index = bytearray(symbol_index.read_bytes())
                                index[offset] ^= 1
                                symbol_index.write_bytes(index)
                            unresolved = run(tool + ["stack", dump, "--symbols", wrong], host).stdout
                            assert "#1 " in unresolved and "crashWindowsLeaf" not in unresolved
                            shutil.rmtree(wrong)
            if label == "budget":
                assert dump.stat().st_size <= 1024 * 1024
            print(f"{label}: ok")


if __name__ == "__main__":
    main()
