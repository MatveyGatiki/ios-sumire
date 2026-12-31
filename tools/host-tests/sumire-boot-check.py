#!/usr/bin/env python3
"""Read back the v41-v71 lab image. Verify the data as the two loaders see it.

This checks the existing Sumire header/checksum convention, physical ranges,
the exact Mach-O segments, ADT, Metal files and one disposable /var profile.
Read-only. Run after packaging. No device access or writes to source files.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/payload"))
import adt
import mkpayload

BASE = "22ce6c054972b3b7554a88dea215297b9f636e9a090be554f82f64e6b683b9c5"
PLUGIN = "9ad7e626d3a574a133911e9c29502c6eb6aaf5959d6427d6cf49c290920378a1"
PLUGIN47 = "e682039c5bae7e62acca9223b5eef113c70ee79af75531d531bb8bd4230607b1"
PLUGIN48 = "ac52693050534b3bfe74827f117f7e4d5d1a0b9dc373685670bd8e5131ba3d99"
PLUGIN49 = "78d22af794104ff80b0de5f3856becb741f27f019f8753e13909afc01ef9479e"
PLUGIN50 = "a45715971321bb65b54c101fa21cc01615660a46eb15917df0ad560fd0738e78"
PLUGIN51 = "6ae2527e3350a0e85446cc1bb0ef002c8921db2a2cbc50eff187061b86346812"
PLUGIN52 = "87e0676e6ab602a6619d06e868d2f21770e28b126acc7301437e1d82a2569c86"
PLUGIN53 = "079ff3f5e82c95d077107cfae14e30cba59ec258d238573c99dca81a887bcc9c"
PLUGIN71 = "9ec58d55ef0d9ed68c808c629ab25452f1a59afde26f49ca354b01261299ac93"
PLUGIN70 = "53feadc39c6ce303d4986bb79ff80ba3de707e7c02a1729af359cf89380ae84d"
PLUGIN69 = "8b9ada1c69a618ef9c6f800cd1e08de73e41bb0891b5e84f52ad96c03c9c48e1"
PLUGIN68 = "90da4964e1a6781c5d4d643f473953171e7313fe87e8dde326d6745ca8be34c5"
PLUGIN67 = "9e42e07d9c34f21c58c773fbc406f2f88ab0d1de67af9f7db5ad98fac58eba29"
PLUGIN66 = "79a5f04a52425e1d2ef5bfdd42e8164ebd25309241152d722031adddc2ba88e9"
PLUGIN64 = "a3c9153e63475862e40c7d0201b74ce89dc22896d26de7bf2b0cb1fc221632d6"
PLUGIN63 = "7b9c39e95446f1eda90c2df7a74439da1ae46bf21043447a0add12f9e5b716d4"
PLUGIN62 = "e71f038a2f2d5594402c5a460e4c06073d9a45dbd44dd09402faebf8f3a2111a"
PLUGIN60 = "1d53a6e78df5b9047b31c3a412e9244de81b2f3ceeaf270c34e70f3a42c2693a"
PLUGIN59 = "2c6fbf9166ca43668e305ec872890ff0661ccb4bbf70c14d902a54165d762e6c"
PLUGIN54 = "6b8b761df03c16a4814d6deff2310b8f0b7c4bdf623b87a2fedcde521ccfcb37"
AUDIO = "5e69079a9c41118574fd121a07eb16bac978806ec77e81bbd741cf3054727051"
AUDIO45 = "7ed4bc98beb516b56cc347c95de015c52ec62d40bc08afc2985569b3b91d6a2b"
AUDIO46 = "f152ab5f908ccad46c3b1774db631284cbe8c972bb2d6144468cb5ee0227a816"
AUDIO48 = "cf8d57a95be1d69bb55a4d11374c0e8530c9179e7086da88feb318c4fb613b07"
AUDIO49 = "38c3fdf2c00c6a517b0d83ab87caddd016d50bb89810805690561ec7d2dea67f"
AUDIO53 = "32b38947582a6571d6b2d16f5a10d7b7389755e8141d1811fe968f37be0043f0"
AUDIO54 = "59ff2170e3e306b60578f27a4516f6e9a3aa4c9fa61fb916bb8c20fb515fa90e"
AUDIO71 = "3806a3b2cf7708f71693bee88154410098e009daf2841bfb1bf6594695026b24"
ENCODED71 = "f6171ad7736886ca02e43ac8146f0231b00f436c0a2b9af2249e133c83835d81"
EXPANDED71 = "3fb87ef75fb5a70d7c8ce0966cc9a9fdfce96283e898ec7046922f3eb0754282"
AUDIO70 = "35e09bc5da58966d0ac18f219ec84c2bedafbd3fc3e1fc483970515001615e72"
ENCODED70 = "6547580c2d5719bbac97a412adff80d288393d6a73457ce994636a9e3e07e6e1"
EXPANDED70 = "8041404e77d6223695f36f52f083d86b93ca39af7d9cde430fe243af2b8a45e3"
FULL70 = "97695aadff963add92134bca3066cafb240b3fe8294799a8eb5c99960926292b"
AUDIO69 = "94d019b16cb2befdd23f83b3513b318ee56c2abe0bbc4754e6a38a87b3e668b1"
ENCODED69 = "b886baa1dfb1a2b02255bedcdd8d1cf69d4c1e8473c6c32d195090b1f7176a60"
EXPANDED69 = "abac6e2b1284414fd13f8ad64b5b069b15aa1be5dd7972cf9d3537791e83e118"
AUDIO68 = "e3cad20cf918683bc50de3dee68b3a79c92aeaf0b5fb314dcc99fbc8ae2af324"
EXPANDED68 = "8d339c745fa76509632ddb5c1a2496ad0d3f01daee1fe5b0e1a1134d8d92fd86"
AUDIO67 = "e2b79d74d50b78a762c8144f617d7caca2105cfb8c5b700ed1e8003385fe49d5"
AUDIO66 = "909da4dbaffdd2e06ad9c0d279fdf2deebd0cc8fcd4d2d9fdecb4d9c9ff742a2"
AUDIO65 = "7f8c0656ac8ab375a9527e222f4ad4db6e0d19e1e7d858715d22168132041381"
AUDIO63 = "2261bb9c13396de503095612f54863d8c4bfd5247638a9b652c86398a59f9129"
AUDIO62 = "eef739020f22cf708086bef5da6ade4b12f39b03763a0b88d500fc42e182e013"
AUDIO61 = "fa11cffc00b0f1131c9af690dd0068e88152e9c59cc98b913f15fb12f217c276"
AUDIO58 = "dcc1ecbd6425efc154a02d876bffe2a80304f83326a96e30b70c1782fc07eff6"
AUDIO56 = "d7d65e5afce27a442d8d753fcac69e6d7c9ef0fcf864644806c2949db8c34b29"
CMD = ("debug=324 serial=3 rd=emmcroot0 sumire_emmc_probe=1 emmcrw=0 rootrw=0 sumire_var={} "
       "sumire_stack=4 gpu_xl=1 op2_emmc_dma=0 op2_autoinput=0 sumire_camera_home=1 cpus=4 "
       "op2fb_client_ui=0 op2fb_keepon=0 atm_diagnostic_config=256 metal=3 stouch=2 sumire_bus=8")


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def rounded(n, block=4096):
    return (n + block - 1) & -block


def unique(nodes, name):
    matches = [n for n in nodes if n.name == name]
    require(len(matches) == 1, "expected a single " + name)
    return matches[0]


def verify(blob, kernel, profile, folder=ROOT / "build"):
    magic, n, kpa, size, rpa, second, _, tags, page, version, dt = struct.unpack_from("<8s10I", blob)
    require((magic, kpa, rpa, second, tags, page, version, dt) ==
            (b"ANDROID!", 0x80000, 0x2000000, 0, 0x1e00000, 4096, 0, 0), "unexpected boot header")
    pos = page + rounded(n)
    require(len(blob) == pos + rounded(size) and 0 < n < pos and size > 0, "boot image size")
    require(kpa + rounded(n) < tags < rpa and rpa + rounded(size) <= 0x03400000, "boot regions overlap")
    shim, p = blob[page:page+n], blob[pos:pos+size]
    require(not any(blob[page+n:pos]) and not any(blob[pos+size:]), "outer padding")
    require(hashlib.sha1(shim+p).digest() == blob[576:596], "sumboot digest")
    gzip = zlib.decompressobj(31)
    require(gzip.decompress(shim) == (folder/"v16-shim.bin").read_bytes() and gzip.eof, "shim")
    require(gzip.unused_data == (folder/"v16-dtb.bin").read_bytes(), "local board data")

    magic, pv, count, va, entry, tree_off, tree_size, end, pa, mem = struct.unpack_from("<8sII7Q", p)
    require((magic, pv, pa) == (b"OP2XNU01", 1, 0x80000000), "shim payload")
    require(rpa + size <= pa and end > va and end - va + 0x200000 < mem, "kernel address range")
    display = mkpayload.sumire_display_version(kernel)
    tree_limit = 1600 if profile == "audio" and display in (53, 54, 55, 56, 57) else 1536
    if profile == "audio" and display in (58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71):
        tree_limit = 1664
    require(tree_off % 16 == 0 and tree_size <= tree_limit * 1024 and rounded(tree_size)+4096 <= 0x200000
            and rounded(tree_off+tree_size, 16) == size, "ADT reservation")
    require(not any(p[tree_off+tree_size:]), "payload padding")
    line = CMD.format(3 if profile == "audio" else 2).encode()
    require(p[0x48:0x148] == line.ljust(256, b"\0"), "boot command does not match trial")
    require(b"Sumire volatile: incompatible arguments" in kernel and b"Sumire audio: validated" in kernel,
            "not the disposable /var kernel")
    binary = bytearray(kernel)
    macho = mkpayload.parse_macho(binary)
    mkpayload.apply_chained_fixups(binary, macho)
    seg = [s for s in macho["segs"] if s["vmsize"]]
    stock = profile == "audio" and display in (66, 67, 68, 69, 70, 71)
    require(count == len(seg)+1+int(stock) and entry == macho["entry"] and va == seg[0]["vmaddr"] & -0x200000,
            "Mach-O entry, base or segment count")
    hfs = (folder/"upload.hfs").read_bytes()
    hfs_va = rounded(max(s["vmaddr"] + s["vmsize"] for s in seg))
    stock_va = hfs_va + rounded(len(hfs))
    stock_size = {68: 7130780, 69: 8317851, 70: 8318512, 71: 8320145}.get(display, 5637293)
    require(end == stock_va + (rounded(stock_size) if stock else 0), "unexpected kernel allocation")
    prev_off, prev_va = 0x148 + 32 * count, va
    for i in range(count):
        addr, vm, off, length = struct.unpack_from("<4Q", p, 0x148 + i*32)
        require(prev_va <= addr and addr+vm <= end and length <= vm and
                off == prev_off and off+length <= tree_off, "segment range")
        if i < len(seg):
            s = seg[i]
            expected = binary[s["fileoff"]:s["fileoff"]+s["filesize"]]
            require((addr,vm) == (s["vmaddr"],s["vmsize"]), "segment mapping")
        elif i == len(seg):
            expected = hfs
            require((addr,vm) == (hfs_va,rounded(len(hfs))), "HFS mapping")
        else:
            require(stock and (addr, vm, length) == (stock_va, rounded(stock_size), stock_size),
                    "application segment range")
            expected = p[off:off+length]
            stock_hash = {66: AUDIO66, 67: AUDIO67, 68: AUDIO68, 69: AUDIO69, 70: AUDIO70, 71: AUDIO71}[display]
            require(digest(expected) == stock_hash and bytes.fromhex(stock_hash) in kernel, "stock package hash")
            if display in (68, 69, 70, 71):
                nblocks = {68: 7628, 69: 9409, 70: 9410, 71: 9410}[display]
                decoded = 1245 + 4132 * nblocks
                packed = decoded + (4 * nblocks if display >= 69 else 0)
                expanded_hash = {68: EXPANDED68, 69: EXPANDED69, 70: EXPANDED70, 71: EXPANDED71}[display]
                stream = zlib.decompressobj()
                raw = stream.decompress(expected, packed + 1)
                require(stream.eof and not stream.unused_data and not stream.unconsumed_tail and
                        len(raw) == packed,
                        "bad compressed application data")
                if display >= 69:
                    encoded_hash = {69: ENCODED69, 70: ENCODED70, 71: ENCODED71}[display]
                    require(digest(raw)==encoded_hash and bytes.fromhex(encoded_hash) in kernel, "bad reference table")
                    # Independent readback of the two 2 KiB fragments in each HFS block.
                    refs = struct.unpack_from(f"<{2*nblocks}H", raw, decoded)
                    restored = bytearray(raw[:decoded])
                    for t, ref in enumerate(refs):
                        if not ref:
                            continue
                        dst = 1281 + 4132 * (t >> 1) + (t & 1) * 2048
                        require(ref <= t and not refs[ref-1] and not any(raw[dst:dst+2048]), "bad block reference")
                        src = 1281 + 4132 * ((ref-1) >> 1) + ((ref-1) & 1) * 2048
                        restored[dst:dst+2048] = raw[src:src+2048]
                    raw = bytes(restored)
                require(len(raw)==decoded and digest(raw)==expanded_hash and
                        bytes.fromhex(expanded_hash) in kernel, "unexpected stock profile")
                require(struct.unpack_from("<8sIII",raw)==(b"SMAUD041",nblocks,611,614), "bad stock header")
                last = -1
                for j in range(nblocks):
                    block = struct.unpack_from("<I",raw,1245+4132*j)[0]
                    require(last<block<1572864 and (block*4096>=6125182976+143760 or
                            (block+1)*4096<=6125182976), "bad stock block")
                    last = block
        require(p[off:off+length] == expected, "segment data")
        prev_off, prev_va = rounded(off+length,16), addr+vm
        require(not any(p[off+length:prev_off]), "segment padding")
    require(prev_off == tree_off, "gap before ADT")
    tree = p[tree_off:tree_off+tree_size]
    root, stop = adt.parse(tree)
    require(stop == tree_size and adt.serialize(root) == tree, "inconsistent ADT")
    chosen = unique(root.children, "chosen")
    require((pa,mem) == mkpayload.adt_dram(tree), "DRAM differs")
    props = [(n,v) for n,_,v in chosen.props if n.startswith("sumire-")]
    plugin = (PLUGIN71 if display == 71 else
              PLUGIN70 if display == 70 else
              PLUGIN69 if display == 69 else
              PLUGIN68 if display == 68 else
              PLUGIN67 if display == 67 else
              PLUGIN66 if display == 66 else
              PLUGIN64 if display in (64, 65) else
              PLUGIN63 if display == 63 else
              PLUGIN62 if display == 62 else
              PLUGIN60 if display in (60, 61) else
              PLUGIN59 if display == 59 else
              PLUGIN54 if display in (54, 55, 56, 57, 58) else
              PLUGIN53 if b"Sumire v53: display lab" in kernel else
              PLUGIN52 if b"Sumire v52: display lab" in kernel else
              PLUGIN51 if b"Sumire v51: display lab" in kernel else
              PLUGIN50 if b"Sumire v50: display lab" in kernel else
              PLUGIN49 if b"Sumire v49: display lab" in kernel else
              PLUGIN48 if b"Sumire v48: display lab" in kernel else
              PLUGIN47 if b"Sumire v47: display lab" in kernel else PLUGIN)
    expected = [("sumire-metal-v27", BASE), ("sumire-metal-trial", plugin)]
    if stock:
        require(len(hfs) == 1048576 and 0x80800000 <= hfs_va-va+pa <= 0x81800000, "unexpected md0 extent")
        expected.append(("sumire-apps-lab", digest(struct.pack("<QQ", stock_va-va+pa, stock_size))))
    elif profile == "audio":
        fixture = (AUDIO65 if display == 65 else
                   AUDIO63 if display in (63, 64) else
                   AUDIO62 if display == 62 else
                   AUDIO61 if display == 61 else
                   AUDIO58 if display in (58, 59, 60) else
                   AUDIO56 if display in (56, 57) else
                   AUDIO54 if display in (54, 55) else
                   AUDIO53 if b"Sumire v53: display lab" in kernel else
                   AUDIO49 if (b"Sumire v49: display lab" in kernel or
                               b"Sumire v50: display lab" in kernel or
                               b"Sumire v51: display lab" in kernel or
                               b"Sumire v52: display lab" in kernel) else
                   AUDIO48 if b"Sumire v48: display lab" in kernel else
                   AUDIO46 if (b"Sumire v46: display lab" in kernel or
                               b"Sumire v47: display lab" in kernel) else
                   AUDIO45 if b"Sumire HAL tick=" in kernel else AUDIO)
        require(bytes.fromhex(fixture) in kernel, "audio digest not bound to kernel")
        expected.append(("sumire-audio-lab", fixture))
    require([(n,digest(v)) for n,v in props] == expected, "lab bundle or profile mismatch")
    mmap = unique(chosen.children, "memory-map")
    require(mmap.prop("RAMDisk") == struct.pack("<QQ", hfs_va-va+pa, rounded(len(hfs))), "HFS ADT range")
    chosen.props = [prop for prop in chosen.props if not prop[0].startswith("sumire-")]
    mmap.props = [prop for prop in mmap.props if prop[0] != "RAMDisk"]
    require(adt.serialize(root) == (folder/"adt-sumire.bin").read_bytes(), "unexpected ADT changes")
    return f"{profile}: {count} segments incl. HFS, ADT={tree_size}, args={len(line)}, sha256={digest(blob)}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", choices=tuple(map(str,range(41,72))))
    parser.add_argument("--negative", action="store_true")
    args = parser.parse_args()
    v = args.version
    kernel = (ROOT / f"build/kernel/mach.development.sumire.ui{v}").read_bytes()
    if int(v) >= 45:
        wanted, other = (AUDIO46, AUDIO45) if v in ("46", "47") else (AUDIO45, AUDIO46)
        if v == "48":
            wanted, other = AUDIO48, AUDIO46
        if int(v) >= 49:
            wanted, other = AUDIO49, AUDIO48
            require(b"Sumire prefabort tick=" in kernel, "missing Preferences diagnostics")
        if v in ("53", "54", "55", "56", "57", "58", "59", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            wanted, other = (AUDIO54, AUDIO53) if int(v) >= 54 else (AUDIO53, AUDIO49)
            require(b"Sumire sbthrow tick=" in kernel and b"Sumire sbabort tick=" in kernel,
                    "missing SpringBoard diagnostics")
        if v in ("55", "56"):
            for tag in (b"Sumire photojob state=", b"Sumire metadata app=", f"Sumire v{v}: scratch 192 MiB".encode()):
                require(tag in kernel, f"v{v} lab marker")
        if v in ("57", "58", "59", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            for tag in (b"Sumire photojob state=", b"Sumire metadata app=", f"Sumire v{v}: scratch 16 MiB".encode(),
                        b"Sumire scratch reserved_mib=", b"Sumire volatile: grow refused"):
                require(tag in kernel, f"v{v} growth marker")
        if v in ("56", "57", "58", "59", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            wanted, other = AUDIO56, AUDIO54
            require(b"Sumire PCM tick=" in kernel, "missing PCM counters")
        if v in ("58", "59", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            wanted, other = AUDIO58, AUDIO56
            for tag in (b"Sumire tone tick=", b"Sumire mediaabort tick=", b"Sumire mediathrow tick=",
                        b"Sumire metacopy app=", b"Sumire photofs app=", b"sumire_tone"):
                require(tag in kernel, "missing v58 probe marker")
        if v in ("59", "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            for tag in (b"Sumire TSENS two_point=", b"Sumire servicepage id=", b"Sumire photoquery app="):
                require(tag in kernel, "missing v59 diagnostics")
        if v in ("60","61","62","63","64","65","66","67","68","69","70","71"):
            for tag in (b"Sumire tone due=", b"Sumire metasize app=", b"Sumire widgetthrow tick=",
                        b"Sumire widgetabort tick="):
                require(tag in kernel, "missing v60 diagnostics")
        if v in ("61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71"):
            wanted, other = {"61": (AUDIO61, AUDIO58), "62": (AUDIO62, AUDIO61), "63": (AUDIO63, AUDIO62), "64": (AUDIO63, AUDIO62),
                             "65": (AUDIO65, AUDIO63), "66": (AUDIO66, AUDIO65), "67": (AUDIO67, AUDIO66),
                             "68": (AUDIO68, AUDIO67), "69": (AUDIO69, AUDIO68), "70": (AUDIO70, AUDIO69),
                             "71": (AUDIO71, AUDIO70)}[v]
            for tag in (b"Sumire rendered tick=", b"Sumire metacheck app="):
                require(tag in kernel, "missing v61 output or photo checks")
        if v=="71":
            for tag in (b"Sumire catalog step=", b"Sumire zlib packed=", bytes.fromhex(EXPANDED71),
                        bytes.fromhex(ENCODED71), b"Sumire v71 idle cap C=", b"Sumire v71 request app=",
                        b"Sumire fault k=", b"Sumire apps id="):
                require(tag in kernel, "missing v71 audio or PhotoKit checks")
            for tag in (bytes.fromhex(FULL70), b"Sumire v70 USB ready", b"Sumire v70 full ready"):
                require(tag not in kernel, "unexpected USB profile in v71")
        if v=="70":
            for tag in (b"Sumire catalog step=", b"Sumire zlib packed=", bytes.fromhex(EXPANDED70),
                        bytes.fromhex(ENCODED70), bytes.fromhex(FULL70), b"Sumire v70 cache hit=",
                        b"Sumire v70 USB ready", b"Sumire v70 full ready", b"Sumire v70 request app=",
                        b"Sumire v70 full rejected", b"Sumire fault k=", b"Sumire apps id="):
                require(tag in kernel, "missing v70 applications or services")
            full = ROOT/"build/lab-v70/full.bin"
            require(full.stat().st_size == 123781120 and digest(full.read_bytes())==FULL70, "unexpected full profile")
        if v=="69":
            for tag in (b"Sumire catalog step=", b"Sumire zlib packed=", bytes.fromhex(EXPANDED69),
                        bytes.fromhex(ENCODED69), b"Sumire fault k=", b"Sumire apps id="):
                require(tag in kernel, "missing v69 service or block checks")
        if v=="68":
            for tag in (b"Sumire catalog step=",b"Sumire zlib packed=",bytes.fromhex(EXPANDED68)):
                require(tag in kernel, "missing v68 catalog or unpack checks")
        if int(v)>=67:
            for tag in (b"Sumire stock active=", b"Sumire stock file actor=", b"Sumire calcthrow tick=",
                        b"Sumire contactsthrow tick=", b"Sumire stocksthrow tick="):
                require(tag in kernel, "missing v67 application diagnostics")
        if int(v)>=65:
            require(b"Sumire itunesthrow tick=" in kernel and b"Sumire itunesabort tick=" in kernel, "missing media diagnostics")
        if int(v) >= 51:
            require(b"Sumire stills ready tick=" in kernel, "missing stills support")
        if int(v) >= 50:
            require(b"Sumire prefthrow tick=" in kernel and b"Sumire albums id=" in kernel,
                    "missing original exception or album service diagnostics")
        if int(v) >= 48:
            require(b"sumire_click" in kernel, "missing volume key API")
        marker = f"Sumire v{v}: display lab".encode()
        require(mkpayload.sumire_display_version(kernel) == int(v), "display version mismatch")
        if int(v) >= 47:
            for label in (b"Sumire wakeprime tick=", b"Sumire wakephase tick="):
                require(label in kernel, "missing wake timing")
        for label in (marker, b"Sumire HAL tick=", b"Sumire sensor tick=",
                      b"Sumire align tick=", b"Sumire sync tick=", b"Sumire wire tick=",
                      b"Sumire audio: OP2NullAudio extent read", bytes.fromhex(wanted)):
            require(label in kernel, "missing v" + v + " feature " + repr(label))
        if int(v) >= 46:
            for label in (b"Sumire keyprobe tick=", b"Sumire poll tick=", b"Sumire squares tick=",
                          b"Sumire sweep tick=", b"Sumire sweeprefuse tick="):
                require(label in kernel, "missing v46 feature " + repr(label))
        expected_size = {"71": 8320145, "70": 8318512, "69": 8317851, "68": 7130780, "67": 5637293, "66": 5637293, "65": 1385465, "64": 1385465, "63": 1385465, "62": 1381333, "61": 1385465, "60": 1377201, "59": 1377201, "58": 1377201, "57": 1331749, "56": 1331749, "55": 1335881, "54": 1335881, "53": 1340013}.get(v, 1220185 if int(v) >= 48 else 1216053)
        require(mkpayload.sumire_audio_fixture(kernel) == (expected_size, wanted),
                "wrong HAL fixture")
        if args.negative:
            wrong = bytes.fromhex(other)
            other_marker = b"Sumire v45: display lab" if v != "45" else b"Sumire v46: display lab"
            for bad in (kernel + wrong, kernel.replace(bytes.fromhex(wanted), wrong),
                        kernel.replace(marker, other_marker), kernel + other_marker,
                        kernel.replace(marker, b"")):
                try:
                    mkpayload.sumire_audio_fixture(bad)
                except ValueError:
                    continue
                raise AssertionError("accepted an ambiguous, stale or mismatched audio digest")
            print("5 mismatched audio kernel identities rejected")
    if v == "44":
        for label in (b"Sumire v44: display lab", b"tx=F use=I check=X panel=E",
                      b"Sumire jobs format=", b"Sumire mdss tick=", b"Sumire misr tick=",
                      b"Sumire panelstart tick=", b"Sumire panelend tick="):
            require(label in kernel, "missing v44 feature")
    for profile in ("control", "audio"):
        blob = (ROOT / f"outputs/sumire-v{v}-{profile}.img").read_bytes()
        print(verify(blob, kernel, profile))
        if not args.negative:
            continue
        if int(v) >= 46:
            folder = ROOT / "build"
            old = folder / "lab-v40/OP2Metal.v29"
            new = folder / "lab-v47/OP2Metal.v30"
            current = folder / "lab-v48/OP2Metal.v31"
            latest = folder / "lab-v49/OP2Metal.v32"
            choices = {"46": old, "47": new, "48": current, "49": latest,
                       "50": folder / "lab-v50/OP2Metal.v33",
                       "51": folder / "lab-v51/OP2Metal.v34",
                       "52": folder / "lab-v52/OP2Metal.v35",
                       "53": folder / "lab-v53/OP2Metal.v36",
                       "54": folder / "lab-v54/OP2Metal.v37",
                       "55": folder / "lab-v55/OP2Metal.v37",
                       "56": folder / "lab-v56/OP2Metal.v37",
                       "57": folder / "lab-v57/OP2Metal.v37",
                       "58": folder / "lab-v58/OP2Metal.v37",
                       "59": folder / "lab-v59/OP2Metal.v38",
                       "60": folder / "lab-v60/OP2Metal.v39",
                       "61": folder / "lab-v61/OP2Metal.v39",
                       "62": folder / "lab-v62/OP2Metal.v40",
                       "63": folder / "lab-v63/OP2Metal.v41",
                       "64": folder / "lab-v64/OP2Metal.v42",
                       "65": folder / "lab-v64/OP2Metal.v42",
                       "66": folder / "lab-v66/OP2Metal.v43",
                       "67": folder / "lab-v67/OP2Metal.v44",
                       "68": folder / "lab-v68/OP2Metal.v45",
                       "69": folder / "lab-v69/OP2Metal.v46",
                       "70": folder / "lab-v70/OP2Metal.v47",
                       "71": folder / "lab-v71/OP2Metal.v48"}
            for version, opposite in choices.items():
                if version == v or {version, v} in ({"60","61"}, {"64","65"}) or {version, v} <= {"54", "55", "56", "57", "58"} or (int(version)>int(v) and not opposite.is_file()):
                    continue
                audio = folder / f"lab-v{v if int(v)>=48 else '46'}/audio.bin" if profile == "audio" else None
                try:
                    mkpayload.add_sumire_metal((folder/"adt-sumire.bin").read_bytes(),
                        CMD.format(3 if audio else 2), folder/"lab-v39/OP2Metal",
                        opposite, True, audio, kernel=kernel)
                except ValueError as exc:
                    require("wrong Metal version" in str(exc), "unexpected rejection reason")
                else:
                    raise AssertionError("accepted the other kernel's Metal plugin")
                print("mismatched Metal version rejected by packager")
            if int(v)>=48 and profile == "audio":
                stale = {"71": "70", "70": "69", "69": "68", "68": "67", "67": "66", "66": "65", "65": "64", "64": "62", "63": "62", "62": "61", "61": "60", "60": "57", "59": "57", "58": "57", "57": "55", "56": "55", "55": "53", "54": "53", "53": "49"}.get(v, "48" if int(v) >= 49 else "46")
                try:
                    mkpayload.add_sumire_metal((folder/"adt-sumire.bin").read_bytes(), CMD.format(3),
                        folder/"lab-v39/OP2Metal", choices[v], True, folder/f"lab-v{stale}/audio.bin", kernel=kernel)
                except ValueError as exc:
                    require("wrong Sumire audio fixture" in str(exc), "unexpected HAL rejection")
                else:
                    raise AssertionError(f"accepted v{stale} HAL on v{v}")
                print("stale HAL rejected by packager")
        n, _, size = struct.unpack_from("<3I", blob, 8)
        start = 4096 + rounded(n)
        tree, _ = struct.unpack_from("<QQ", blob, start+32)
        offsets = [0, 20, 576, start+16, start+0x48, start+0x148, start+65536,
                   start+tree+160, start+size-80, len(blob)-1]
        if v in ("66", "67", "68", "69", "70", "71") and profile == "audio":
            last = start+0x148+9*32
            pos, extent = struct.unpack_from("<QQ", blob, last+16)
            desc = blob.index(b"sumire-apps-lab\0", start+tree, start+size)+36
            offsets += [last, last+8, last+16, last+24, start+pos, start+pos+extent//2,
                        start+pos+extent-1, desc, desc+8]
        for offset in offsets:
            changed = bytearray(blob)
            changed[offset] ^= 1
            if start <= offset < start+size:
                # An intact outer hash is not evidence of the intended contents.
                changed[576:596] = hashlib.sha1(changed[4096:4096+n]+changed[start:start+size]).digest()
            try:
                verify(bytes(changed),kernel,profile)
            except (ValueError,struct.error,IndexError):
                continue
            raise AssertionError(f"accepted alteration at {offset}")
        try:
            verify(blob,kernel,"audio" if profile == "control" else "control")
        except ValueError:
            pass
        else:
            raise AssertionError("accepted the wrong profile")
        print(len(offsets), "corruptions and reversed profile rejected")


if __name__ == "__main__":
    main()
