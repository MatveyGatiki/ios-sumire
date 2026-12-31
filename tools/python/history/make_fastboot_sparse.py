#!/usr/bin/env python3
"""Build a fastboot sparse image containing only the changed blocks of two
volume images. Flashing it writes just those blocks (seconds instead of the
8+ minutes a full 6.4 GiB userdata flash takes).

usage: make_fastboot_sparse.py old.img new.img out.sparse
"""
import struct
import sys

BLK = 4096
MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_DONT_CARE = 0xCAC3


def main():
    old_p, new_p, out_p = sys.argv[1:4]
    old = open(old_p, "rb")
    new = open(new_p, "rb")
    old.seek(0, 2)
    new.seek(0, 2)
    size = old.tell()
    assert size == new.tell(), "images differ in size"
    assert size % BLK == 0, "image is not block aligned"
    old.seek(0)
    new.seek(0)

    changed = []  # list of (block_index) runs
    idx = 0
    while True:
        a = old.read(BLK)
        b = new.read(BLK)
        if not a:
            break
        if a != b:
            changed.append(idx)
        idx += 1

    total_blks = size // BLK
    # group consecutive changed blocks into RAW runs
    runs = []
    for i in changed:
        if runs and runs[-1][1] == i:
            runs[-1][1] = i + 1
        else:
            runs.append([i, i + 1])

    out = open(out_p, "wb")
    # count chunks: one DONT_CARE per gap plus one RAW per run
    chunks = 0
    prev = 0
    for s, e in runs:
        if s > prev:
            chunks += 1
        chunks += 1
        prev = e
    if prev < total_blks:
        chunks += 1

    out.write(struct.pack("<IHHHHIIII", MAGIC, 1, 0, 28, 12, BLK, total_blks, chunks, 0))

    def dont_care(n):
        if n:
            out.write(struct.pack("<HHII", CHUNK_DONT_CARE, 0, n, 12))

    def raw(start, count):
        out.write(struct.pack("<HHII", CHUNK_RAW, 0, count, 12 + count * BLK))
        new.seek(start * BLK)
        remaining = count * BLK
        while remaining:
            buf = new.read(min(remaining, 8 << 20))
            out.write(buf)
            remaining -= len(buf)

    prev = 0
    for s, e in runs:
        dont_care(s - prev)
        raw(s, e - s)
        prev = e
    dont_care(total_blks - prev)
    out.close()

    nbytes = sum((e - s) for s, e in runs) * BLK
    print(f"changed blocks: {len(changed)} ({nbytes} bytes) in {len(runs)} runs")
    print(f"sparse image: {out_p}")


if __name__ == "__main__":
    main()
