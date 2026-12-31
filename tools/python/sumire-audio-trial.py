#!/usr/bin/env python3
"""Create a RAM-only audio test payload on the build VM. No device access.

The base and the new audio clone must be offline or mounted read-only. The
launchd profile comes from the *test fixture*, never from a live device.
Do not put the resulting binary or the input images in version control.
"""
import argparse
import json
import zlib
import sumire_blocks
import hashlib
from pathlib import Path
import plistlib
import struct

BASE = "ef5b506c188524c779d24e527bcc390a5069db7853df12edaf0e5cf9fbd5741d"
CONFIG = "1189e2f276197e711a1f99cbd3d4a96688181d177b5ee5705c1e60bcc4aa60dd"
SIZE = 6 * 1024**3
BLOCK = 4096
PLUGIN = range(6125182976 // BLOCK, (6125182976 + 143760 + BLOCK - 1) // BLOCK)
MAGIC = b"SMAUD041"
HEADER = struct.Struct("<8sIII")
ENTRY = struct.Struct("<I32s")
MAX_BLOCKS = 360
MAX_APP_BLOCKS = 1872
MAX_PACKED_BLOCKS = 12288
MAX_ZLIB_SIZE = 8 * 1024**2


def require(ok, why):
    if not ok:
        raise ValueError(why)


def check_profile(raw, new):
    require(len(raw) == 611 and hashlib.sha256(raw).hexdigest() == CONFIG,
            "not the development launchd profile")
    before = plistlib.loads(raw)
    require(before.get("com.apple.mediaserverd") is True, "unexpected media service state")
    before["com.apple.mediaserverd"] = False
    require(len(new) == 614 and new == plistlib.dumps(before, fmt=plistlib.FMT_BINARY),
            "only the media service setting may change")


def unpack(data, *, apps=False, compressed=False):
    require(not compressed or apps, "stock compression only")
    limit = MAX_PACKED_BLOCKS if compressed else MAX_APP_BLOCKS if apps else MAX_BLOCKS
    magic, n, old, new = HEADER.unpack_from(data)
    require(magic == MAGIC and 0 < n <= limit and (old, new) == (611, 614), "invalid header")
    pos = HEADER.size
    require(len(data) == pos + old + new + (ENTRY.size + BLOCK) * n, "wrong bundle length")
    check_profile(data[pos:pos+old], data[pos+old:pos+old+new])
    pos += old + new
    last = -1
    for _ in range(n):
        number, expected = ENTRY.unpack_from(data, pos)
        require(last < number < SIZE // BLOCK and number not in PLUGIN, "invalid block")
        pos += ENTRY.size
        yield number, expected, data[pos:pos+BLOCK]
        pos += BLOCK
        last = number


def inflate_checked(data, length, *, shared=False):
    require(0 < len(data) <= MAX_ZLIB_SIZE and
            0 < length <= HEADER.size+1225+(ENTRY.size+BLOCK+(4 if shared else 0))*MAX_PACKED_BLOCKS, "bad zlib sizes")
    decoder = zlib.decompressobj()
    raw = decoder.decompress(data, length+1)
    require(len(raw) == length and decoder.eof and not decoder.unused_data
            and not decoder.unconsumed_tail, "incomplete or trailing stream")
    return sumire_blocks.decode(raw) if shared else raw


# Дополнительный профиль v70. Используется только в стендовых сборках.
# Номера блоков и обе половины страницы перечислены в индексе, без цепочек.
# Каждая группа распаковывается независимо. Нет команд, имён файлов и путей.
PAGED_MAGIC = b"SMPGD070"
PAGE_HEADER = struct.Struct("<8s6I")
PAGE_INDEX = struct.Struct("<I32sII")
GROUP_INDEX = struct.Struct("<II32s")
PIECE = 2048
GROUP = 65536
ALIGN = 8192
LIMIT = 160 * 1024**2
PAGES = 98304


def paged_encode(rows, profiles):
    require(0 < len(rows) <= PAGES, "page count")
    check_profile(profiles[:611], profiles[611:])
    indexes = bytearray()
    unique = {}
    previous = -1
    for row in rows:
        require(len(row) == ENTRY.size + BLOCK, "row size")
        number, old = ENTRY.unpack_from(row)
        require(previous < number < SIZE // BLOCK and number not in PLUGIN, "page number")
        previous = number
        a = unique.setdefault(row[36:36+PIECE], len(unique))
        b = unique.setdefault(row[36+PIECE:], len(unique))
        indexes += PAGE_INDEX.pack(number, old, a, b)
    groups = (len(unique) + 31) // 32
    head = bytearray(PAGE_HEADER.size) + profiles + bytes(3) + indexes
    directory = len(head)
    head += bytes(GROUP_INDEX.size * groups)
    buf = bytearray()
    for i, frag in enumerate(unique):
        buf += frag
        if len(buf) < GROUP and i+1 != len(unique):
            continue
        buf += bytes(GROUP-len(buf))
        packet = zlib.compress(buf, 9)
        GROUP_INDEX.pack_into(head, directory + i//32 * GROUP_INDEX.size,
                              len(head), len(packet), hashlib.sha256(buf).digest())
        head += packet
        require(len(head) <= LIMIT, "transfer limit")
        buf.clear()
    PAGE_HEADER.pack_into(head, 0, PAGED_MAGIC, len(rows), len(unique), groups,
                          directory, len(head), 0)
    head += bytes((-len(head)) % ALIGN)
    return head


def paged_check(data, rows, profiles):
    require(ALIGN <= len(data) <= LIMIT and not len(data) % ALIGN, "wire length")
    magic, n, total, count, pos, end, reserved = PAGE_HEADER.unpack_from(data)
    require(magic == PAGED_MAGIC and reserved == 0 and 0 < n <= PAGES and n == len(rows)
            and 0 < total <= 2*n and count == (total+31)//32, "page header")
    require(pos == 1260 + n*PAGE_INDEX.size and pos+count*GROUP_INDEX.size < end <= len(data)
            and len(data)-end < ALIGN and not any(data[end:]), "page limits")
    require(data[32:1260] == profiles+bytes(3), "profile bytes")
    check_profile(profiles[:611], profiles[611:])
    output, off = bytearray(), pos+count*GROUP_INDEX.size
    for group in range(count):
        start, size, sha = GROUP_INDEX.unpack_from(data, pos + group*GROUP_INDEX.size)
        require(start == off and 0 < size <= GROUP+64 and size <= end-start, "group range")
        decoder = zlib.decompressobj()
        try:
            raw = decoder.decompress(data[start:start+size], GROUP+1)
        except zlib.error as exc:
            raise ValueError("corrupt group") from exc
        require(len(raw) == GROUP and decoder.eof and not decoder.unused_data
                and not decoder.unconsumed_tail and hashlib.sha256(raw).digest() == sha, "group")
        output += raw
        off += size
    require(off == end and not any(output[total*PIECE:]), "trailing data")
    previous = -1
    seen = 0
    for i, row in enumerate(rows):
        require(len(row) == ENTRY.size + BLOCK, "row size")
        number, old, a, b = PAGE_INDEX.unpack_from(data, 1260 + i*PAGE_INDEX.size)
        require(previous < number < SIZE//BLOCK and number not in PLUGIN and
                ENTRY.pack(number, old) == row[:36], "base block")
        previous = number
        for j, piece in enumerate((a, b)):
            require(piece <= seen and piece < total, "fragment reference")
            if piece == seen:
                seen += 1
            require(row[36+j*PIECE:36+(j+1)*PIECE] == output[piece*PIECE:(piece+1)*PIECE],
                    "clone differs")
    require(seen == total, "unused fragment")
    return total, count


def pack(base, clone, fixture, output, *, stock=False, deflate=False, measure=False, shared=False, paged=False):
    require(not paged or (stock and not deflate and not shared and not measure), 'paged stock only')
    require((not (measure or shared) or deflate) and (not deflate or stock), "deflate only with verified stock apps")
    limit = PAGES if paged else MAX_PACKED_BLOCKS if deflate else MAX_APP_BLOCKS if stock else MAX_BLOCKS
    require(base.is_file() and clone.is_file() and not base.samefile(clone), "require two images")
    require(base.stat().st_size == SIZE == clone.stat().st_size, "unexpected image size")
    require(not output.exists(), "choose a new output path")
    if stock:
        meta = json.loads(clone.with_name("verified.json").read_bytes())
        require(meta["base"] == BASE and meta["build"] == "16H81" and
                meta["parent"] in ("audio-v65.dmg", "audio-v67.dmg", "audio-v68.dmg", "audio-v69.dmg", "audio-v70.dmg", "audio-v71.dmg") and meta["packages"] and
                "com.apple.calculator" in meta["packages"], "unverified application set")
        if paged:
            require(len(set(meta["packages"])) == len(meta["packages"]) == 24 and
                    meta["entries"] == 14893 and meta["bytes"] == 268514572 and
                    meta["inventory"] == "970b1875c31f98f3ba7becb27fdcfc480ac4b9d900cf47dfb88973c636b06d18", "complete 16H81 set required")
    raw = fixture.read_bytes()
    new = plistlib.loads(raw)
    new["com.apple.mediaserverd"] = False
    profile = plistlib.dumps(new, fmt=plistlib.FMT_BINARY)
    check_profile(raw, profile)
    h1, h2, test = (hashlib.sha256() for _ in range(3))
    chunks = []
    with base.open("rb") as src, clone.open("rb") as dst:
        for start in range(0, SIZE, 1024**2):
            a, b = src.read(1024**2), dst.read(1024**2)
            require(len(a) == len(b) == 1024**2, "short read")
            h1.update(a)
            h2.update(b)
            if a == b:
                test.update(a)
                continue
            fixed = bytearray(a)
            for i in range(0, len(a), BLOCK):
                left, right = a[i:i+BLOCK], b[i:i+BLOCK]
                if left != right:
                    block = (start + i) // BLOCK
                    require(block not in PLUGIN, "audio and Metal ranges overlap")
                    require(len(chunks) < limit, "audio clone changes too many blocks")
                    chunks.append(ENTRY.pack(block, hashlib.sha256(left).digest()) + right)
                    fixed[i:i+BLOCK] = right
            test.update(fixed)
    require(h1.hexdigest() == BASE and test.digest() == h2.digest(), "base or replay mismatch")
    if stock:
        require(h2.hexdigest() == meta["sha256"], "verified clone changed")
    if paged:
        data = paged_encode(chunks, raw + profile)
        unique, groups = paged_check(data, chunks, raw + profile)
        with output.open("xb") as f:
            f.write(data)
        print("pages", len(chunks), "pieces", unique, "groups", groups, "bytes", len(data))
        print("clone", h2.hexdigest())
        print("paged", hashlib.sha256(data).hexdigest())
        return
    data = HEADER.pack(MAGIC, len(chunks), len(raw), len(profile)) + raw + profile + b"".join(chunks)
    require(sum(1 for _ in unpack(data, apps=stock, compressed=deflate)) == len(chunks), "decode mismatch")
    encoded = sumire_blocks.encode(data) if shared else data
    if shared:
        require(sumire_blocks.decode(encoded) == data, "reference replay")
        encoder = zlib.compressobj(9, zlib.DEFLATED, 15, 9)
        wire = encoder.compress(encoded) + encoder.flush()
        print("intermediate", len(encoded), "sha256", hashlib.sha256(encoded).hexdigest())
    else:
        wire = zlib.compress(data, 9) if deflate else data
    if deflate:
        print("compressed", len(wire), "sha256", hashlib.sha256(wire).hexdigest())
        if not measure or len(wire) <= MAX_ZLIB_SIZE:
            require(inflate_checked(wire, len(encoded), shared=shared) == data, "zlib replay")
        else:
            require(zlib.decompress(wire) == encoded, "offline zlib replay")
    if not measure:
        with output.open("xb") as f:
            f.write(wire)
    print("blocks", len(chunks), "payload", len(data))
    print("clone", h2.hexdigest())
    print("profile", hashlib.sha256(profile).hexdigest())
    print("audio", hashlib.sha256(data).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "clone", "fixture", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--stock", action="store_true", help="verified 16H81 application clone")
    parser.add_argument("--deflate", action="store_true", help="compress an application profile with zlib")
    parser.add_argument("--shared", action="store_true", help="encode duplicated half-blocks before zlib")
    parser.add_argument("--measure", action="store_true", help="calculate sizes without creating a payload")
    parser.add_argument("--paged", action="store_true", help="full 24-app lab copy in independent groups")
    pack(**vars(parser.parse_args()))
