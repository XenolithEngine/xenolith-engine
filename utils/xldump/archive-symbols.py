#!/usr/bin/env python3
"""Archive matching ELF images and DWARF by GNU build ID."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("image", nargs="+", type=Path)
    args = parser.parse_args()
    for image in args.image:
        notes = subprocess.check_output(["llvm-readelf", "-n", image.resolve()], text=True)
        match = re.search(r"Build ID:\s*([0-9a-fA-F]{4,128})\b", notes)
        if not match:
            parser.error(f"{image}: missing GNU build ID (build with CRASH_SYMBOLS=1)")
        identity = match[1].lower()
        target = args.directory / ".build-id" / identity[:2]
        target.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target) as work:
            debug = Path(work) / "symbols.debug"
            elf = Path(work) / "image.elf"
            subprocess.run(["llvm-objcopy", "--only-keep-debug", image.resolve(), debug], check=True)
            subprocess.run(["llvm-objcopy", "--strip-debug", image.resolve(), elf], check=True)
            elf.replace(target / (identity[2:] + ".elf"))
            debug.replace(target / (identity[2:] + ".debug"))
        print(f"{identity} {image}")


if __name__ == "__main__":
    main()
