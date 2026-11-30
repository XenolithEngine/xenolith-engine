#!/usr/bin/env python3
"""Compare the Stappler fixture contract with LLDB's Minidump reader."""

import argparse
import re
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("crashtest", type=Path)
    parser.add_argument("--lldb", default="lldb")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xl-minidump-") as directory:
        for arch in ("x86-64", "arm64"):
            for mode in ("mini", "full", "emergency"):
                dump = Path(directory) / f"{arch}-{mode}.dmp"
                subprocess.run([args.crashtest.resolve(), "--emit", "linux", arch, mode, dump],
                               check=True, timeout=20)
                commands = ["thread list", "register read pc sp"]
                expected = [r"tid = (?:42|0x0*2a)\b", r"stop reason = signal SIGSEGV",
                            r"\b(?:pc|rip) = 0x0*400120\b",
                            r"\b(?:sp|rsp) = 0x0*70001008\b"]
                if mode != "emergency":
                    address = "900000000" if mode == "full" else "70001008"
                    commands += ["image list", f"memory read -s 1 -f x -c 1 0x{address}"]
                    expected += [r"12345678\s+0x0*400000\s+crash-fixture",
                                 rf"0x0*{address}: 0x5a"]
                cmd = [args.lldb, "--no-lldbinit", "--batch", "--core", dump]
                for command in commands:
                    cmd.extend(("-o", command))
                result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, timeout=20)
                if result.returncode or any(not re.search(pattern, result.stdout)
                                            for pattern in expected):
                    print(result.stdout, end="")
                    raise SystemExit(f"FAIL {arch} {mode}")
                print(f"[ OK ] {arch} {mode}")


if __name__ == "__main__":
    main()
