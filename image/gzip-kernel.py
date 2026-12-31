#!/usr/bin/env python3
"""Compose the v16-style kernel blob: gzip(shim) + real Sony DTB.

The phone-proven v16 image carries the shim compressed and the device tree
appended right after the gzip stream, with dt_size = 0 in the Android header.
LK finds the DTB at the end of the kernel, so the order matters.

Usage: gzip-kernel.py SHIM DTB OUT
"""
import gzip
import sys

if len(sys.argv) != 4:
    print("usage: gzip-kernel.py SHIM DTB OUT", file=sys.stderr)
    sys.exit(2)

shim, dtb, out = sys.argv[1:4]
with open(shim, 'rb') as f:
    image = f.read()
with open(dtb, 'rb') as f:
    tree = f.read()
if tree[:4] != b'\xd0\x0d\xfe\xed':
    print(f"{dtb}: not a device tree blob", file=sys.stderr)
    sys.exit(1)

blob = gzip.compress(image, compresslevel=6, mtime=0) + tree
with open(out, 'wb') as f:
    f.write(blob)
print(f"kernel blob {len(blob)} bytes (gzip {len(blob) - len(tree)}, dtb {len(tree)})")
