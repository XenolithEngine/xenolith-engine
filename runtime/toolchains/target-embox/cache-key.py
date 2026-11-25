#!/usr/bin/env python3
"""Identify the compiler, export, LLVM sources and architecture of builtins."""
import hashlib
from pathlib import Path
import subprocess
import sys

compiler, export, llvm, march = sys.argv[1:]
parts = [subprocess.check_output([compiler, "--version"]),
         Path(export).read_bytes(), march.encode(),
         subprocess.check_output(["git", "-C", llvm, "rev-parse", "HEAD"]),
         (Path(llvm) / "compiler-rt/lib/builtins/emutls.c").read_bytes()]
print(hashlib.sha256(b"\0".join(parts)).hexdigest()[:24])
