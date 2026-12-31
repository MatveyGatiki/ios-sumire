#!/usr/bin/env python3
"""Exercise the Sumire XNU storage helpers in user space. All fixture files are read-only.

Use a patched XNU source tree or a directory with op2_emmc.c and
vfs_syscalls.c. Building on macOS uses CommonCrypto instead of libkern SHA.
No device nodes, volumes or output images are opened by these tests.
"""
import argparse
import os
from pathlib import Path
import plistlib
import random
import stat
import subprocess
import tempfile
import re
import zlib
import hashlib

HERE = Path(__file__).resolve().parent


def profile_samples(bundle, photo_job=False):
    """Synthetic 1112-byte inputs, no data from a phone. Check via plistlib."""
    service = "com.apple.mediaserverd"
    initial = plistlib.loads(bundle.read_bytes()[20:631])
    assert len(initial) == 18 and all(v is True for v in initial.values())
    xml = plistlib.dumps(initial)

    def padded(s):
        assert len(s) <= 1112
        return s.ljust(1112, b" ")

    def binary(value, order):
        obj = dict(initial)
        for i in range(6):
            obj[f"com.apple.test.{i}." + ("x" * 44)] = value
        for n in range(1, 110):
            data = plistlib.dumps(dict(obj, **{"com.apple.test.last." + "y"*n: True}),
                                  fmt=plistlib.FMT_BINARY, sort_keys=order)
            if len(data) == 1112:
                return data
        raise AssertionError("binary size")

    pairs = []
    for raw in (padded(xml), padded(plistlib.dumps({**initial, "com.apple.test": False})),
                binary(True, True), binary(False, False), binary(False, True)):
        obj = plistlib.loads(raw)
        obj[service] = False
        if raw.startswith(b"bplist"):
            after = plistlib.dumps(obj, fmt=plistlib.FMT_BINARY, sort_keys=False)
            # Preserve object order when false was already in the object table.
            if len(after) == len(raw):
                original = plistlib.loads(raw)
                ref = raw[11 + len(obj) + list(obj).index(next(k for k in obj if not original[k]))]
                j = 11 + len(obj) + list(obj).index(service)
                after = raw[:j] + bytes([ref]) + raw[j+1:]
        else:
            target = b"<key>com.apple.mediaserverd</key>\n\t<true/>"
            after = raw.replace(target, target.replace(b"true", b"false"))
        assert plistlib.loads(after) == obj
        pairs.append((raw, after))
    if photo_job:
        photo = "com.apple.assetsd"
        for k in (photo, photo + ".nebulad"):
            for first in (False, True):
                for disabled in (False, True):
                    obj = {k: disabled, **initial} if first else {**initial, k: disabled}
                    raw = padded(plistlib.dumps(obj, sort_keys=False))
                    obj[service] = False
                    if k == photo:
                        obj[photo] = False
                    after = plistlib.dumps(obj, sort_keys=False).ljust(
                        len(raw) + 1 + int(k == photo and disabled), b" ")
                    pairs.append((raw, after))
    bad = [
        padded(xml.replace(b"atc", b"xtc")),
        padded(xml.replace(b"atc", b"mediaserverd")),
        padded(xml.replace(b"<dict>", b"<dict><dict>")),
        padded(xml.replace(b"<true/>", b"<false/>", 1)),
        padded(xml.replace(b"<true/>", b"<integer>1</integer>", 1)),
        padded(xml.replace(b"</plist>", b"</plist>junk")),
        padded(xml.replace(b"apple.atc", b"apple.a\x00c")),
        padded(xml.replace(b"apple.atc", b"apple.a&c")),
        padded(plistlib.dumps({**initial, service: False})),
        padded(plistlib.dumps({**initial, "third.party.test": True})),
        b"\xff"*1112,
    ]
    sample = pairs[2][0]
    for offset in (0, 8, 9, 10, 11, 12, 30, 38, 50, -1, -2, -3, -17, -19, -24, -25, -26, -32, -33):
        raw = bytearray(sample)
        raw[offset] = 255
        bad.append(bytes(raw))
    return pairs + [(raw, b"") for raw in bad]


def profile_fixtures(tmp, bundle, photo_job=False):
    samples = profile_samples(bundle, photo_job)
    def row(data):
        return "{" + ",".join(map(str, data or bytes(1))) + "}"
    code = "static const struct {unsigned len; uint8_t before[1112],after[1115];} jobs[] = {\n"
    for before, after in samples:
        code += "{" + str(len(after)) + "," + row(before) + "," + row(after) + "},\n"
    (tmp / "jobs.inc").write_text(code + "};\n")


def part(src, a, b):
    i = src.index(a)
    return src[i:src.index(b, i + len(a))]


def mutate_profiles(tmp, flags, vfs, bundle):
    """Check edited copies against an independent decoder. No fixture is modified."""
    source = tmp / "mutations.c"
    source.write_text("""#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
""" + part(vfs, "enum { S44_LEN=", "static void\nsumire_audio_profile(") + """
int main(void) {
    uint8_t data[S44_CAP];
    struct s44_profile meta;
    while(fread(data,1,S44_LEN,stdin)==S44_LEN) {
        unsigned n=s44_transform(data,S44_LEN,&meta);
        if (n>S44_CAP) abort();
        putchar(n>>8);
        putchar(n&255);
        if(n && fwrite(data,1,n,stdout)!=n) abort();
    }
    return 0;
}
""")
    exe = tmp / "mutate"
    subprocess.run(flags + [str(source), "-o", str(exe)], check=True)
    rng = random.Random(44)
    photo_job = "Sumire photojob state=" in vfs
    original = [before for before, after in profile_samples(bundle, photo_job) if after]
    changed = []
    for raw in original:
        for pos in range(len(raw)):
            changed.append(raw[:pos] + bytes([raw[pos] ^ 0x80]) + raw[pos+1:])
        for _ in range(1000):
            x = bytearray(raw)
            for _ in range(rng.randint(1, 8)):
                x[rng.randrange(len(x))] = rng.randrange(256)
            changed.append(bytes(x))
    stream = subprocess.run([str(exe)], input=b"".join(changed), stdout=subprocess.PIPE, check=True).stdout
    key = "com.apple.mediaserverd"
    offset = allowed = 0
    for raw in changed:
        assert offset + 2 <= len(stream)
        n = int.from_bytes(stream[offset:offset+2], "big")
        offset += 2
        if not n:
            continue
        assert n in (1112, 1113, 1115) or (photo_job and n == 1114)
        before = plistlib.loads(raw)
        assert before[key] is True
        before[key] = False
        if photo_job and raw.startswith(b"<") and "com.apple.assetsd" in before:
            before["com.apple.assetsd"] = False
        assert plistlib.loads(stream[offset:offset+n]) == before
        offset += n
        allowed += 1
    assert offset == len(stream)
    print("profile mutations", len(changed), "rejected", len(changed)-allowed,
          "accepted with expected service changes", allowed, flush=True)


def extract(where, emmc, vfs):
    def put(path, text):
        (where / path).write_text(text, encoding="utf8")

    put("volatile-host.inc", part(emmc, "#define SUMIRE_RC_PAGE ", "/* Fixed audio fixture"))
    put("audio-host.inc", part(emmc, "#define SUMIRE_AUDIO_COUNT ", "\n#endif\n\nstatic void op2_emmc_strategy"))
    new_lookup = "static int\nsumire_profile_lookup(" in vfs
    begin = "static int\nsumire_profile_lookup(" if new_lookup else "static void\nsumire_audio_profile("
    if "s68_catalog(" in vfs:
        put("catalog-host.inc", part(vfs,"static void\ns68_catalog(", "static int\nsumire_profile_lookup("))
    put("profile-host.inc", part(vfs, begin, "static void\nsumire_var_repair_owners("))
    jobs = "s44_transform(" in vfs
    put("profile-kind.inc", f"#define SUMIRE_TEST_PATH {int(new_lookup)}\n#define SUMIRE_TEST_JOBS {int(jobs)}\n")
    put("write-host.inc", part(emmc, "static int sdhc_write_single_block(", "static int op2_emmc_find_partition("))
    put("storage-host.inc", "".join(s + "\n" for s in emmc.splitlines() if
        s.startswith(("#define SUMIRE_VAR_", "#define SUMIRE_METAL_OFF", "#define SUMIRE_METAL_SIZE"))))
    strategy = part(emmc, "static void op2_emmc_strategy(buf_t bp)", "\nstatic int op2_emmc_ioctl(")
    put("dispatch-host.inc", part(strategy, "    if (sumire_rc_mode >= 2) {", "\n#endif"))
    put("merge-host.inc", part(strategy, "    if (!error && root) {", "    sumire_record_io("))
    put("flush-volatile.inc", part(emmc, "        /* A volatile sync", "        lck_mtx_unlock(op2_emmc_lock)"))
    put("args-host.inc", part(emmc, "    int rootrw = 0;", "\n#endif"))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("tree", type=Path)
    p.add_argument("--audio", type=Path, nargs=3, metavar=("BUNDLE", "RAW_BASE", "RAW_CLONE"))
    p.add_argument("--full", type=Path, nargs=2, metavar=("PAGED","FULL_CLONE"))
    p.add_argument("--ubsan", action="store_true")
    p.add_argument("--sanitize", action="store_true")
    args = p.parse_args()
    if args.full and not args.audio:
        p.error("--full also requires --audio")
    for f in (args.audio or []) + (args.full or []):
        if not stat.S_ISREG(f.stat().st_mode):
            p.error("only regular fixture files are allowed")
    def read(name):
        path = args.tree / name
        if not path.exists():
            path = args.tree / path.name
        return path.read_text(encoding="utf8")
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        emmc = read("bsd/dev/op2_emmc.c")
        extract(tmp, emmc, read("bsd/vfs/vfs_syscalls.c"))
        fixtures = args.audio
        compressed = "#define SUMIRE_WIRE_BYTES " in emmc
        if args.audio and compressed:
            def size(name):
                return int(re.search(r"^#define SUMIRE_" + name + r" (\d+)u$", emmc, re.M)[1])
            def pinned(name):
                line = re.search(r"sumire_" + name + r"_sha\[32\] = \{([^}]+)\}", emmc)[1]
                return bytes(int(x.strip(),16) for x in line.split(','))
            assert args.audio[0].stat().st_size == size("WIRE_BYTES") <= 8*1024**2
            payload = args.audio[0].read_bytes()
            assert hashlib.sha256(payload).digest() == pinned("wire")
            assert size("AUDIO_BYTES") == 1245+size("AUDIO_COUNT")*4132 <= 1245+12288*4132
            stream = zlib.decompressobj()
            shared = "#define SUMIRE_ENCODED_BYTES " in emmc
            length = size("ENCODED_BYTES") if shared else size("AUDIO_BYTES")
            assert length == size("AUDIO_BYTES") + (4 * size("AUDIO_COUNT") if shared else 0)
            raw = stream.decompress(payload, length + 1)
            assert stream.eof and not stream.unused_data and not stream.unconsumed_tail and len(raw)==length
            if shared:
                import runpy
                lib = Path(__file__).resolve().parent / "sumire_blocks.py"
                if not lib.exists():
                    lib = lib.parent.parent / "python" / lib.name
                assert hashlib.sha256(raw).digest()==pinned("encoded")
                raw = runpy.run_path(str(lib))["decode"](raw)
            assert len(raw)==size("AUDIO_BYTES") and hashlib.sha256(raw).digest()==pinned("audio")
            unpacked = tmp/"expanded.bin"
            unpacked.write_bytes(raw)
            fixtures = [unpacked, *args.audio[1:]]
        if args.audio and "s44_transform(" in read("bsd/vfs/vfs_syscalls.c"):
            profile_fixtures(tmp, fixtures[0], "Sumire photojob state=" in read("bsd/vfs/vfs_syscalls.c"))
        flags = [os.getenv("CC", "clang"), "-std=c11", "-Wall", "-Werror", "-O1",
                 "-Wno-deprecated-declarations", "-Wno-unused-function", "-I", d]
        if "#define SUMIRE_RC_INITIAL " in read("bsd/dev/op2_emmc.c"):
            flags.append("-DSUMIRE_TEST_GROW")
        if "sumire_apps_segment(" in read("bsd/dev/op2_emmc.c"):
            flags.append("-DSUMIRE_TEST_APPS")
        if "#define S70_BYTES " in emmc:
            usb = read("bsd/dev/op2_usb.c")
            constants = "".join(s+"\n" for s in usb.splitlines()
                                if s.startswith(("#define OFF_ECM_TX ", "#define ECM_FRAME_MAX ", "#define MEM_BYTES ")))
            receive = part(usb,"#define S70_DMA ", "\n#endif")
            (tmp/"receive-host.inc").write_text(constants+receive+"\n", encoding="utf8")
            flags.append("-DSUMIRE_TEST_PAGED")
        elif args.full:
            p.error("paged storage absent")
        if args.ubsan:
            flags.extend(["-fsanitize=undefined", "-fno-sanitize-recover=all"])
        if args.sanitize:
            flags.extend(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
        if args.audio and "s44_transform(" in read("bsd/vfs/vfs_syscalls.c"):
            mutate_profiles(tmp, flags, read("bsd/vfs/vfs_syscalls.c"), fixtures[0])
        if (tmp/"catalog-host.inc").exists():
            flags.append("-DSUMIRE_TEST_CATALOG")
        if compressed:
            flags.append("-DSUMIRE_TEST_ZLIB")
        tests = ["volatile"] + (["catalog"] if (tmp/"catalog-host.inc").exists() else [])
        for name in tests + (["audio"] if args.audio else []):
            exe = tmp / name
            test = HERE / ("sumire-" + name + "-test.c")
            libs = ["-lz"] if name == "audio" and compressed else []
            subprocess.run(flags + [str(test), "-o", str(exe)] + libs, check=True)
            cmd = [str(exe)] + ([str(f.resolve()) for f in args.audio] if name == "audio" else [])
            if name=="audio" and compressed:
                cmd.append(str(unpacked))
                cmd.extend(str(f.resolve()) for f in (args.full or []))
            subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
