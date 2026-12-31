#!/usr/bin/env python3
"""Build a size-matched development OP2Metal for a read-only Xperia v27 volume.

Run on macOS after building the project's own bundle. The Xcode tools must
be on PATH. Only the private output copy is modified, never the input bundle
or the original mounted volume. No image or user data is written to a phone.
"""
import argparse
import fcntl
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

BASE_SHA256 = "22ce6c054972b3b7554a88dea215297b9f636e9a090be554f82f64e6b683b9c5"
OFFSET = 6125182976
SIZE = 143760
BUNDLE = "System/Library/Extensions/OP2Metal.bundle"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def fill_string_table(path, extra):
    """Reserve unused bytes at the end of the string table before signing."""
    blob = bytearray(path.read_bytes())
    magic, cpu, _, kind, commands, command_bytes = struct.unpack_from("<6I", blob)
    check((magic, cpu, kind) == (0xfeedfacf, 0x100000c, 8), "expected arm64 MH_BUNDLE")
    pos = 32
    linkedit = symtab = None
    for _ in range(commands):
        cmd, size = struct.unpack_from("<II", blob, pos)
        check(size >= 8 and pos + size <= 32 + command_bytes, "invalid load command")
        check(cmd != 0x1d, "only unsigned build artifacts can be sized")
        if cmd == 0x19 and blob[pos+8:pos+24].rstrip(b"\0") == b"__LINKEDIT":
            linkedit = pos
        if cmd == 2:
            symtab = pos
        pos += size
    check(pos == 32 + command_bytes and linkedit and symtab, "missing layout information")
    vm_size, file_off, file_size = struct.unpack_from("<3Q", blob, linkedit + 32)
    strings, count = struct.unpack_from("<II", blob, symtab + 16)
    check(file_off + file_size == len(blob), "unexpected linkedit layout")
    check(file_off <= strings <= strings + count <= len(blob) and
          len(blob) - strings - count < 16 and not any(blob[strings + count:]),
          "string table is not last")
    check(0 <= extra <= SIZE and extra % 16 == 0 and file_size + extra <= vm_size,
          "build is too large or layout changed")
    struct.pack_into("<Q", blob, linkedit + 48, file_size + extra)
    struct.pack_into("<I", blob, symtab + 20, len(blob) + extra - strings)
    path.write_bytes(blob + bytes(extra))


def build(source, mounted, image, output):
    old = mounted / BUNDLE
    base = old / "OP2Metal"
    check(output.resolve() not in {(d / "OP2Metal").resolve() for d in [old, source]},
          "invalid output path")
    check(not output.exists(), "choose a new output file")
    check(os.statvfs(mounted).f_flag & os.ST_RDONLY, "require a read-only base mount")
    data = base.read_bytes()
    check(len(data) == SIZE and hashlib.sha256(data).hexdigest() == BASE_SHA256, "base must be v27")
    with base.open("rb") as f, image.open("rb") as raw:
        for i in range(0, SIZE, 4096):
            # Darwin F_LOG2PHYS_EXT and packed struct log2phys from sys/fcntl.h.
            query = struct.pack("<Iqq", 0, min(4096, SIZE-i), i)
            _, available, offset = struct.unpack("<Iqq", fcntl.fcntl(f.fileno(), 65, query))
            check(offset == OFFSET + i and available >= min(4096, SIZE-i), "v27 extent mismatch")
        raw.seek(OFFSET)
        check(raw.read(SIZE) == data, "base bytes disagree with the mounted file")
    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp) / "OP2Metal.bundle"
        shutil.copytree(source, target)
        binary = target / "OP2Metal"
        subprocess.run(["codesign", "--verify", "--strict", str(binary)], check=True)
        # Each additional code page can grow the signature. Every attempt
        # starts with the same unsigned file. Never truncate existing data.
        delta = SIZE - binary.stat().st_size
        check(delta >= 0, "signed input exceeds the fixed slot")
        if delta:
            subprocess.run(["codesign", "--remove-signature", str(binary)], check=True)
            unsigned = binary.read_bytes()
            for _ in range(4):
                binary.write_bytes(unsigned)
                fill_string_table(binary, delta)
                subprocess.run(["codesign", "-s", "-", "--force", str(binary)], check=True)
                remaining = SIZE - binary.stat().st_size
                if not remaining:
                    break
                delta += remaining
        subprocess.run(["codesign", "--verify", "--strict", "--verbose=2", str(binary)], check=True)
        for name in ["Info.plist", "OP2Metal.clients", "_CodeSignature/CodeResources"]:
            check((old / name).read_bytes() == (target / name).read_bytes(),
                  "additional bundle resource changed: " + name)
        payload = binary.read_bytes()
        check(len(payload) == SIZE, "signed size does not fit the v27 slot")
        markers = [stamp for stamp in (b"V39 plugin=28", b"V40 plugin=29", b"V47 plugin=30",
                                       b"V48 plugin=31", b"V49 plugin=32", b"V50 plugin=33",
                                       b"V51 plugin=34", b"V52 plugin=35", b"V53 plugin=36", b"V54 plugin=37", b"V59 plugin=38", b"V60 plugin=39", b"V62 plugin=40", b"V63 plugin=41", b"V64 plugin=42", b"V66 plugin=43", b"V67 plugin=44", b"V68 plugin=45", b"V69 plugin=46", b"V70 plugin=47", b"V71 plugin=48") if stamp in payload]
        check(len(markers) == 1 and b"op2cap-" not in payload, "unexpected plugin build")
        with output.open("xb") as f:
            f.write(payload)
    print("v27 extent", OFFSET, "length", SIZE)
    print(markers[0].decode(), "SHA256", hashlib.sha256(payload).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ["source", "mounted", "image", "output"]:
        parser.add_argument(field, type=Path)
    args = parser.parse_args()
    build(args.source, args.mounted, args.image, args.output)
