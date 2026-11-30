#!/usr/bin/env python3
"""Archive a matching x64 PE/PDB pair and build the offline xldump index."""

import argparse
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import uuid


def pe_info(image):
    data = image.read_bytes()

    def unpack(layout, offset):
        return struct.unpack_from("<" + layout, data, offset)

    if data[:2] != b"MZ":
        raise ValueError("missing DOS signature")
    pe, = unpack("I", 60)
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    machine, count, _, _, _, optional_size = unpack("HHIIIH", pe + 4)
    optional = pe + 24
    if machine != 0x8664 or unpack("H", optional)[0] != 0x20B or optional_size < 168:
        raise ValueError("expected x64 PE32+")
    sections = [unpack("IIII", optional + optional_size + 40 * i + 8) for i in range(count)]

    def offset(rva, size):
        for _, address, raw_size, raw in sections:
            delta = rva - address
            if 0 <= delta <= raw_size - size and raw + delta <= len(data) - size:
                return raw + delta
        raise ValueError("invalid PE RVA")

    if unpack("I", optional + 108)[0] <= 6:
        raise ValueError("PE has no debug directory")
    debug, size = unpack("II", optional + 112 + 6 * 8)
    if not debug or not size:
        raise ValueError("PE has no debug directory")
    start = offset(debug, size)
    for i in range(start, start + size - 27, 28):
        kind, length, _, raw = unpack("IIII", i + 12)
        if kind == 2 and length >= 25 and raw <= len(data) - length:
            if data[raw:raw + 4] == b"RSDS":
                return data[raw + 4:raw + 24], sections
    raise ValueError("PE has no RSDS record")


def index(pdb, identity, sections):
    text = subprocess.check_output(
        ["llvm-pdbutil", "dump", "--summary", "--symbols", "-l", str(pdb.resolve())],
        encoding="utf-8", errors="replace",
    )
    guid = re.search(r"(?m)^\s*GUID:\s*\{([\da-f-]+)\}", text, re.I)
    age = re.search(r"(?m)^\s*Age:\s*(\d+)", text)
    if not guid or not age:
        raise ValueError("PDB identity unavailable")
    actual = uuid.UUID(guid[1]).bytes_le + struct.pack("<I", int(age[1]))
    if actual != identity:
        raise ValueError("PE and PDB GUID or age differ")

    def bounds(segment, start, end):
        if 0 < segment <= len(sections):
            extent, base, raw, _ = sections[segment - 1]
            if 0 <= start < end <= max(extent, raw) and base + end < 2**32:
                return base + start, base + end
        return None

    records = set()
    procedure = re.compile(
        r"(?m)S_[GL]PROC32(?:_ID)? \[size = \d+\] `(.*)`\s*\n"
        r"\s*parent = \d+, end = \d+, addr = (\d+):(\d+), code size = (\d+)"
    )
    for name, segment, start, size in procedure.findall(text):
        start = int(start)
        span = bounds(int(segment), start, start + int(size))
        if span and name:
            records.add((*span, 0, name))

    lines = text.splitlines()
    source = ""
    block = None
    entries = []

    def finish_block():
        if not block or not source:
            return
        segment, begin, end = block
        ordered = sorted(set(entries))
        for i, (address, number) in enumerate(ordered):
            limit = ordered[i + 1][0] if i + 1 < len(ordered) else end
            span = bounds(segment, address, limit) if address >= begin else None
            if span and number:
                records.add((*span, number, source))

    for line in lines:
        file = re.fullmatch(r"(.+) \((?:MD5|SHA1|SHA256|None):.*\)\s*", line)
        group = re.fullmatch(r"\s+([0-9a-fA-F]+):([0-9a-fA-F]+)-([0-9a-fA-F]+), line/addr entries = \d+\s*", line)
        if file or group or line.startswith("Mod "):
            finish_block()
            block, entries = None, []
            if file:
                source = file[1]
            elif group:
                block = tuple(int(value, 16) for value in group.groups())
            else:
                source = ""
        elif block:
            match = re.findall(r"(\d+)\s+([0-9a-fA-F]{8})\s+[! ]", line)
            if match:
                entries.extend((int(address, 16), int(number)) for number, address in match)
            else:
                finish_block()
                block, entries = None, []
    finish_block()
    if not records:
        raise ValueError("PDB index contains no functions or lines")
    return sorted(records)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("pdb", type=Path)
    args = parser.parse_args()
    try:
        identity, sections = pe_info(args.image)
        records = index(args.pdb, identity, sections)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    target = args.directory / ".pe" / identity.hex()
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target) as work:
        work = Path(work)
        image = work / "image.pe"
        pdb = work / "symbols.pdb"
        symbols = work / "symbols.idx"
        shutil.copyfile(args.image, image)
        shutil.copyfile(args.pdb, pdb)
        with symbols.open("wb") as output:
            output.write(struct.pack("<4sHH20sI", b"SPPI", 1, 0x8664, identity, len(records)))
            for start, end, line, name in records:
                name = name.encode("utf-8")
                output.write(struct.pack("<IIII", start, end, line, len(name)))
                output.write(name)
        image.replace(target / image.name)
        pdb.replace(target / args.pdb.name)
        symbols.replace(target / symbols.name)
    print(f"{identity.hex()} {args.image}")


if __name__ == "__main__":
    main()
