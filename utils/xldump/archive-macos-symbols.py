#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Archive exact Mach-O and dSYM slices for offline xldump symbolization."""

import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path


def uuids(path):
    result = subprocess.check_output(["xcrun", "dwarfdump", "--uuid", path], text=True)
    return {arch: uuid.replace("-", "").lower() for uuid, arch in
            re.findall(r"^UUID: ([0-9A-Fa-f-]{36}) \(([^)]+)\) ", result, re.M)}


def store_slice(source, architectures, arch, uuid, destination):
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        output = Path(tmp) / destination.name
        if len(architectures) > 1:
            subprocess.run(["xcrun", "lipo", source, "-thin", arch, "-output", output], check=True)
        else:
            shutil.copyfile(source, output)
        if uuids(output) != {arch: uuid}:
            raise ValueError(f"unexpected UUID or architecture in {source}")
        output.replace(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("dsym", type=Path, help="dSYM bundle or its DWARF file")
    args = parser.parse_args()
    dsym = args.dsym
    if dsym.is_dir():
        dsym = dsym / "Contents" / "Resources" / "DWARF" / args.image.name
    images, symbols = uuids(args.image), uuids(dsym)
    if not images or images != symbols:
        parser.error("the executable and dSYM must have identical architecture and UUID pairs")
    for arch, uuid in images.items():
        if arch not in {"arm64", "arm64e", "x86_64", "x86_64h"}:
            parser.error(f"unsupported architecture {arch}")
        directory = args.archive / ".uuid" / uuid
        directory.mkdir(parents=True, exist_ok=True)
        store_slice(args.image, images, arch, uuid, directory / "image")
        store_slice(dsym, symbols, arch, uuid, directory / "symbols")
        print(f"{arch} {uuid}")


if __name__ == "__main__":
    main()
