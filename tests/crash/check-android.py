#!/usr/bin/env python3
"""Exercise the Android NativeActivity crash fixture on an explicit ADB target."""

import argparse
import pathlib
import re
import subprocess
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=pathlib.Path)
    parser.add_argument("xldump", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", required=True)
    parser.add_argument("--mode", choices=("off", "mini", "full"), required=True)
    parser.add_argument("--symbols", type=pathlib.Path)
    args = parser.parse_args()

    package = "org.stappler.xenolith.gui.crashfixture"
    authority = package + ".crashfixture"
    activity = package + "/org.stappler.xenolith.gui.CrashFixtureActivity"
    args.output.mkdir(parents=True, exist_ok=True)

    def adb(*argv, check=True, binary=False):
        return subprocess.run([args.adb, "-s", args.serial, *argv], text=not binary,
                              capture_output=True, check=check, timeout=45)

    def dump_tool(*argv, check=True):
        return subprocess.run([str(args.xldump.resolve()), *map(str, argv)], text=True,
                              capture_output=True, check=check, timeout=45)

    sdk = adb("shell", "getprop", "ro.build.version.sdk").stdout.strip()
    assert adb("shell", "getenforce").stdout.strip() == "Enforcing"
    print(f"API {sdk}, {adb('shell', 'getprop', 'ro.product.cpu.abi').stdout.strip()}", flush=True)
    adb("install", "-r", str(args.apk.resolve()))
    cases = ["normal", "write"] if args.mode == "off" else ["normal", "write", "blocked", "abort", "overflow"]
    for case in cases:
        adb("shell", "pm", "clear", package)
        adb("shell", "am", "start", "-W", "-n", activity, "--es", "scenario", case)
        until = time.monotonic() + 35
        crash = ""
        while time.monotonic() < until:
            logs = adb("logcat", "-d", "-v", "brief", "-s", "SPRTCrashFixture:I", "DEBUG:F", "libc:F").stdout
            pid = adb("shell", "pidof", package, check=False).stdout.strip()
            if case == "normal":
                time.sleep(3)
                assert pid, logs[-4000:]
                break
            if not pid and re.search(rf"Cmdline: {re.escape(package)}\b", logs):
                crash = logs.rsplit(f"Cmdline: {package}", 1)[-1]
                break
            time.sleep(0.25)
        else:
            raise AssertionError((case, logs[-5000:]))
        (args.output / f"{case}.log").write_text(logs)
        data = adb("exec-out", "content", "read", "--uri", f"content://{authority}/latest",
                   binary=True, check=False).stdout
        if case == "normal" or args.mode == "off":
            assert not data.startswith(b"MDMP"), case
            print(f"{case}: no dump", flush=True)
            continue
        assert data.startswith(b"MDMP"), (case, data[:160], logs[-4000:])
        path = args.output / f"{case}.dmp"
        path.write_bytes(data)
        verified = dump_tool("verify", path).stdout.strip()
        assert verified.startswith(("valid mini", "valid partial", "valid full")), verified
        expected = 6 if case == "abort" else 11
        info = dump_tool("info", path).stdout
        exception = re.search(rf"exception {expected} thread (\d+) pc", info)
        assert "platform 0x8203" in info and exception, info[:2000]
        assert re.search(rf"tid:\s*{exception[1]}\b", crash) and f"signal {expected} " in crash, crash[:1800]
        if case in ("write", "blocked"):
            workers = re.findall(r"worker tid=(\d+) stack=(0x[0-9a-f]+)", logs)
            assert workers, logs[-3000:]
            tid, addr = workers[-1]
            threads = dump_tool("threads", path).stdout
            if case == "write":
                assert re.search(rf"(?m)^  {tid} pc=", threads), threads
                marker = dump_tool("memory", path, addr, "8").stdout.replace(" ", "")
                assert "21736d13cb98ec2e" in marker, marker
            elif not verified.startswith("valid full"):
                assert verified.startswith("valid partial") and not re.search(rf"(?m)^  {tid} pc=", threads)
            if args.symbols:
                stack = dump_tool("stack", path, "--symbols", args.symbols).stdout
                (args.output / f"{case}.stack").write_text(stack)
                assert re.search(r"(?m)^#0 .*fault.*XLAndroidCrashFixture.cpp:\d+", stack), stack
        print(f"{case}: {verified}", flush=True)


if __name__ == "__main__":
    main()
