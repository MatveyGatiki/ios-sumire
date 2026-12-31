# Адаптация mkpayload.py из Veerhooda/iOS (формат OP2XNU01).
#!/usr/bin/env python3
"""Pack an XNU kernel Mach-O + ADT into the payload the OnePlus 2 shim boots.

Usage:
  python3 tools/mkpayload.py KERNEL ADT OUT [--cmdline "..."] [--ramdisk IMAGE]

Payload layout (little endian, all offsets from payload start):
  0x000  char  magic[8] = "OP2XNU01"
  0x008  u32   version = 1, nsegs
  0x010  u64   virt_base      kernel VA that maps to phys_base
  0x018  u64   entry_va       LC_UNIXTHREAD pc
  0x020  u64   adt_off, adt_size
  0x030  u64   kernel_end_va  end of the highest segment (page aligned)
  0x038  u64   phys_base      kernel-managed RAM (from ADT dram-base)
  0x040  u64   mem_size       kernel-managed RAM size (from ADT dram-size)
  0x048  char  cmdline[256]   BOOT_LINE_LENGTH in xnu-4903 is 256
  0x148  seg[nsegs] { u64 vmaddr, vmsize, file_off(in payload), file_size }
"""
import argparse, hashlib, os, struct, sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import adt  # noqa: E402

LC_SEGMENT_64, LC_UNIXTHREAD, LC_DYLD_CHAINED_FIXUPS = 0x19, 0x5, 0x80000034
PAGE = 0x1000  # 4 KB pages on ARMv8.0 / MSM8994
BOOT_LINE_LENGTH = 256
CMDLINE = 0x48
SEG_TABLE = CMDLINE + BOOT_LINE_LENGTH  # 0x148


def parse_macho(buf):
    magic, cputype, cpusub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from('<8I', buf, 0)
    assert magic == 0xfeedfacf, 'not a 64-bit Mach-O'
    segs, entry, fixups = [], None, None
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', buf, off)
        if cmd == LC_SEGMENT_64:
            name = buf[off + 8:off + 24].split(b'\0')[0].decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<4Q', buf, off + 24)
            segs.append(dict(name=name, vmaddr=vmaddr, vmsize=vmsize, fileoff=fileoff, filesize=filesize))
        elif cmd == LC_UNIXTHREAD:
            # arm_thread_state64: x0..x28, fp, lr, sp, pc, cpsr
            entry, = struct.unpack_from('<Q', buf, off + 16 + 32 * 8)
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            fixups = struct.unpack_from('<II', buf, off + 8)  # dataoff, datasize
        off += size
    return dict(cputype=cputype, cpusub=cpusub & 0xff, segs=segs, entry=entry, fixups=fixups)


def apply_chained_fixups(buf, m):
    """Rewrite chained rebases in buf to plain target VAs."""
    if not m['fixups']:
        return 0
    data_off, _ = m['fixups']
    _, starts_off, _, _, imports_count, _, _ = struct.unpack_from('<7I', buf, data_off)
    assert imports_count == 0, 'kernel has binds; only rebases are supported'
    image_base = m['segs'][0]['vmaddr']
    seg_count, = struct.unpack_from('<I', buf, data_off + starts_off)
    nfix = 0
    for i in range(seg_count):
        seg_info, = struct.unpack_from('<I', buf, data_off + starts_off + 4 + 4 * i)
        if not seg_info:
            continue
        base = data_off + starts_off + seg_info
        size, page_size, fmt, seg_offset, max_valid, page_count = struct.unpack_from('<IHHQIH', buf, base)
        starts = struct.unpack_from('<%dH' % page_count, buf, base + 22)
        seg = m['segs'][i]
        for p, start in enumerate(starts):
            if start == 0xffff:
                continue
            assert not start & 0x8000, 'DYLD_CHAINED_PTR_START_MULTI not supported'
            loc = seg['fileoff'] + p * page_size + start
            while True:
                raw, = struct.unpack_from('<Q', buf, loc)
                target, nxt, stride = decode_fixup(raw, fmt, image_base)
                struct.pack_into('<Q', buf, loc, target)
                nfix += 1
                if not nxt:
                    break
                loc += nxt * stride
    return nfix


def decode_fixup(raw, fmt, image_base):
    if fmt in (2, 6):  # DYLD_CHAINED_PTR_64 / _64_OFFSET
        assert not raw >> 63, 'bind in kernel'
        target = raw & ((1 << 36) - 1)
        high8 = (raw >> 36) & 0xff
        nxt = (raw >> 51) & 0xfff
        if fmt == 6:
            target += image_base
        return target | (high8 << 56), nxt, 4
    if fmt == 8:  # DYLD_CHAINED_PTR_64_KERNEL_CACHE
        target = raw & ((1 << 30) - 1)
        nxt = (raw >> 51) & 0xfff
        return image_base + target, nxt, 4
    raise ValueError(f'unsupported chained pointer format {fmt}')


def add_ramdisk_to_adt(adt_blob, phys, size):
    root, _ = adt.parse(adt_blob)
    chosen = next(c for c in root.children if c.name == 'chosen')
    mmap = next(c for c in chosen.children if c.name == 'memory-map')
    assert mmap.prop('RAMDisk') is None, 'ADT already has a RAMDisk'
    mmap.props.append(('RAMDisk', 0, struct.pack('<2Q', phys, size)))
    return adt.serialize(root)


def adt_dram(adt_blob):
    root, _ = adt.parse(adt_blob)
    chosen = next(c for c in root.children if c.name == 'chosen')
    return (struct.unpack('<Q', chosen.prop('dram-base'))[0],
            struct.unpack('<Q', chosen.prop('dram-size'))[0])


SUMIRE_AUDIO_41 = '5e69079a9c41118574fd121a07eb16bac978806ec77e81bbd741cf3054727051'
SUMIRE_AUDIO_45 = '7ed4bc98beb516b56cc347c95de015c52ec62d40bc08afc2985569b3b91d6a2b'
SUMIRE_AUDIO_46 = 'f152ab5f908ccad46c3b1774db631284cbe8c972bb2d6144468cb5ee0227a816'
SUMIRE_AUDIO_48 = 'cf8d57a95be1d69bb55a4d11374c0e8530c9179e7086da88feb318c4fb613b07'
SUMIRE_AUDIO_49 = '38c3fdf2c00c6a517b0d83ab87caddd016d50bb89810805690561ec7d2dea67f'
SUMIRE_AUDIO_53 = '32b38947582a6571d6b2d16f5a10d7b7389755e8141d1811fe968f37be0043f0'
SUMIRE_AUDIO_54 = '59ff2170e3e306b60578f27a4516f6e9a3aa4c9fa61fb916bb8c20fb515fa90e'
SUMIRE_AUDIO_56 = 'd7d65e5afce27a442d8d753fcac69e6d7c9ef0fcf864644806c2949db8c34b29'
SUMIRE_AUDIO_71 = '3806a3b2cf7708f71693bee88154410098e009daf2841bfb1bf6594695026b24'
SUMIRE_ENCODED_71 = 'f6171ad7736886ca02e43ac8146f0231b00f436c0a2b9af2249e133c83835d81'
SUMIRE_RAW_71 = '3fb87ef75fb5a70d7c8ce0966cc9a9fdfce96283e898ec7046922f3eb0754282'
SUMIRE_AUDIO_70 = '35e09bc5da58966d0ac18f219ec84c2bedafbd3fc3e1fc483970515001615e72'
SUMIRE_ENCODED_70 = '6547580c2d5719bbac97a412adff80d288393d6a73457ce994636a9e3e07e6e1'
SUMIRE_RAW_70 = '8041404e77d6223695f36f52f083d86b93ca39af7d9cde430fe243af2b8a45e3'
SUMIRE_FULL_70 = '97695aadff963add92134bca3066cafb240b3fe8294799a8eb5c99960926292b'
SUMIRE_AUDIO_69 = '94d019b16cb2befdd23f83b3513b318ee56c2abe0bbc4754e6a38a87b3e668b1'
SUMIRE_ENCODED_69 = 'b886baa1dfb1a2b02255bedcdd8d1cf69d4c1e8473c6c32d195090b1f7176a60'
SUMIRE_RAW_69 = 'abac6e2b1284414fd13f8ad64b5b069b15aa1be5dd7972cf9d3537791e83e118'
SUMIRE_AUDIO_68 = 'e3cad20cf918683bc50de3dee68b3a79c92aeaf0b5fb314dcc99fbc8ae2af324'
SUMIRE_RAW_68 = '8d339c745fa76509632ddb5c1a2496ad0d3f01daee1fe5b0e1a1134d8d92fd86'
SUMIRE_AUDIO_67 = 'e2b79d74d50b78a762c8144f617d7caca2105cfb8c5b700ed1e8003385fe49d5'
SUMIRE_AUDIO_66 = '909da4dbaffdd2e06ad9c0d279fdf2deebd0cc8fcd4d2d9fdecb4d9c9ff742a2'
SUMIRE_AUDIO_65 = '7f8c0656ac8ab375a9527e222f4ad4db6e0d19e1e7d858715d22168132041381'
SUMIRE_AUDIO_63 = '2261bb9c13396de503095612f54863d8c4bfd5247638a9b652c86398a59f9129'
SUMIRE_AUDIO_62 = 'eef739020f22cf708086bef5da6ade4b12f39b03763a0b88d500fc42e182e013'
SUMIRE_AUDIO_61 = 'fa11cffc00b0f1131c9af690dd0068e88152e9c59cc98b913f15fb12f217c276'
SUMIRE_AUDIO_58 = 'dcc1ecbd6425efc154a02d876bffe2a80304f83326a96e30b70c1782fc07eff6'


def sumire_display_version(buf):
    versions = [v for v in range(45, 72) if f"Sumire v{v}: display lab".encode() in buf]
    if len(versions) > 1:
        raise ValueError("ambiguous Sumire display version")
    return versions[0] if versions else None


def sumire_audio_fixture(buf):
    volume = b'Sumire HAL tick=' in buf
    display = sumire_display_version(buf)
    if bool(display) != volume:
        raise ValueError("inconsistent Sumire audio and display versions")
    if display == 71:
        if (any(tag not in buf for tag in (bytes.fromhex(SUMIRE_RAW_71), bytes.fromhex(SUMIRE_ENCODED_71),
                b'Sumire v71 idle cap C=', b'Sumire v71 request app=', b'Sumire catalog step=', b'Sumire zlib packed='))
                or any(tag in buf for tag in (bytes.fromhex(SUMIRE_FULL_70), b'Sumire v70 USB ready', b'Sumire v70 full ready'))):
            raise ValueError("wrong v71 audio and PhotoKit profile")
        fixture = (8320145, SUMIRE_AUDIO_71)
    elif display == 70:
        if any(tag not in buf for tag in (bytes.fromhex(SUMIRE_RAW_70), bytes.fromhex(SUMIRE_ENCODED_70),
               bytes.fromhex(SUMIRE_FULL_70), b'Sumire v70 USB ready bytes=', b'Sumire v70 full ready pages=',
               b'Sumire zlib packed=', b'Sumire catalog step=', b'Sumire apps id=', b'Sumire fault k=')):
            raise ValueError("missing v70 application checks")
        fixture = (8318512, SUMIRE_AUDIO_70)
    elif display == 69:
        if any(tag not in buf for tag in (bytes.fromhex(SUMIRE_RAW_69), bytes.fromhex(SUMIRE_ENCODED_69),
               b'Sumire zlib packed=', b'Sumire catalog step=', b'Sumire apps id=', b'Sumire fault k=')):
            raise ValueError("missing v69 application checks")
        fixture = (8317851, SUMIRE_AUDIO_69)
    elif display == 68:
        if bytes.fromhex(SUMIRE_RAW_68) not in buf or b'Sumire zlib packed=' not in buf or b'Sumire catalog step=' not in buf:
            raise ValueError("missing v68 expanded hash or catalog checks")
        fixture = (7130780, SUMIRE_AUDIO_68)
    elif display == 67:
        fixture = (5637293, SUMIRE_AUDIO_67)
    elif display == 66:
        fixture = (5637293, SUMIRE_AUDIO_66)
    elif display == 65:
        fixture = (1385465, SUMIRE_AUDIO_65)
    elif display in (63, 64):
        fixture = (1385465, SUMIRE_AUDIO_63)
    elif display == 62:
        fixture = (1381333, SUMIRE_AUDIO_62)
    elif display == 61:
        fixture = (1385465, SUMIRE_AUDIO_61)
    elif display in (58, 59, 60):
        fixture = (1377201, SUMIRE_AUDIO_58)
    elif display in (56, 57):
        fixture = (1331749, SUMIRE_AUDIO_56)
    elif display in (54, 55):
        fixture = (1335881, SUMIRE_AUDIO_54)
    elif display == 53:
        fixture = (1340013, SUMIRE_AUDIO_53)
    elif display in (49, 50, 51, 52):
        fixture = (1220185, SUMIRE_AUDIO_49)
    elif display == 48:
        fixture = (1220185, SUMIRE_AUDIO_48)
    elif display in (46, 47):
        fixture = (1216053, SUMIRE_AUDIO_46)
    else:
        fixture = (1216053, SUMIRE_AUDIO_45) if volume else (1211921, SUMIRE_AUDIO_41)
    pinned = [s for s in (SUMIRE_AUDIO_41, SUMIRE_AUDIO_45, SUMIRE_AUDIO_46, SUMIRE_AUDIO_48,
                          SUMIRE_AUDIO_49, SUMIRE_AUDIO_53, SUMIRE_AUDIO_54, SUMIRE_AUDIO_56, SUMIRE_AUDIO_58, SUMIRE_AUDIO_61, SUMIRE_AUDIO_62, SUMIRE_AUDIO_63, SUMIRE_AUDIO_65, SUMIRE_AUDIO_66, SUMIRE_AUDIO_67, SUMIRE_AUDIO_68, SUMIRE_AUDIO_69, SUMIRE_AUDIO_70, SUMIRE_AUDIO_71)
              if bytes.fromhex(s) in buf]
    if pinned != [fixture[1]]:
        raise ValueError("kernel does not pin this Sumire audio fixture")
    return fixture


def add_sumire_metal(adt_blob, cmdline, base, trial, volatile=False, audio=None, *, kernel):
    """Carry a read-only, fixed-size OP2Metal trial in the lab boot payload."""
    required = {"sumire_stack": "4", "metal": "3", "rootrw": "0", "emmcrw": "0",
                "rd": "emmcroot0", "sumire_var": ("3" if audio else "2") if volatile else "1"}
    if audio and not volatile:
        raise ValueError("audio trial requires a volatile kernel")
    if volatile:
        required.update({"op2_emmc_dma": "0", "sumire_bus": "8"})
        if any(t.startswith("emmcroot=") for t in cmdline.split()):
            raise ValueError("volatile storage requires the default userdata root")
    for key, wanted in required.items():
        if [token for token in cmdline.split() if token.startswith(key + '=')] != [f'{key}={wanted}']:
            raise ValueError(f"trial requires {key}={wanted}")
    original, alternate = Path(base).read_bytes(), Path(trial).read_bytes()
    if (len(original) != 143760 or len(alternate) != len(original)
            or hashlib.sha256(original).hexdigest() !=
            '22ce6c054972b3b7554a88dea215297b9f636e9a090be554f82f64e6b683b9c5'
            or alternate[:16] != original[:16]
            or sum(s in alternate for s in (b'V39 plugin=28', b'V40 plugin=29', b'V47 plugin=30',
                                            b'V48 plugin=31', b'V49 plugin=32', b'V50 plugin=33',
                                            b'V51 plugin=34', b'V52 plugin=35', b'V53 plugin=36', b'V54 plugin=37', b'V59 plugin=38', b'V60 plugin=39', b'V62 plugin=40', b'V63 plugin=41', b'V64 plugin=42', b'V66 plugin=43', b'V67 plugin=44', b'V68 plugin=45', b'V69 plugin=46', b'V70 plugin=47', b'V71 plugin=48')) != 1):
        raise ValueError("expected the verified v27 OP2Metal and size-matched lab build")
    display = sumire_display_version(kernel)
    # v61 shares the v60 launcher and v54 UI diagnostics.
    ui = 54 if display in (55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) else display
    if volatile:
        marker = {47: b'V47 plugin=30', 48: b'V48 plugin=31',
                  49: b'V49 plugin=32', 50: b'V50 plugin=33',
                  51: b'V51 plugin=34', 52: b'V52 plugin=35',
                  53: b'V53 plugin=36', 54: b'V54 plugin=37'}.get(ui, b'V40 plugin=29')
        if display in (59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71):
            marker = {59: b'V59 plugin=38', 62: b'V62 plugin=40', 63: b'V63 plugin=41', 64: b'V64 plugin=42', 65: b'V64 plugin=42', 66: b'V66 plugin=43', 67: b'V67 plugin=44', 68: b'V68 plugin=45', 69: b'V69 plugin=46', 70: b'V70 plugin=47', 71: b'V71 plugin=48'}.get(display, b'V60 plugin=39')
            probe = b'V59 tone ' if display == 59 else b'V60 tone '
            if any(s not in alternate for s in (probe+b'spawn=', b'kern.sumire_tone',
                    b'/usr/local/bin/sumiretone', probe+b'exit=')):
                raise ValueError("wrong Metal version for this Sumire kernel")
        home = 64 if display == 65 else display
        if display == 71 and (any(tag not in alternate for tag in (
                b'V71 access app=', b'authorizationStatus', b'/System/Library/Frameworks/Photos.framework')) or
                b'requestAuthorization:' in alternate):
            raise ValueError("wrong Metal version or missing v71 read-only status probe")
        if display == 70 and any(tag not in alternate for tag in (
                b'V70 access app=', b'authorizationStatusForEntityType:', b'authorizationStatus')):
            raise ValueError("wrong Metal version or missing v70 application status")
        if display in (69, 70, 71) and any(tag not in alternate for tag in (
                b'V69 library unsupported=', b'newLibraryWithCIFilters:imageFilterFunctionInfo:error:',
                b'newLibraryWithSource:options:completionHandler:', b'newLibraryWithSource:options:error:')):
            raise ValueError("wrong Metal version or missing v69 Metal methods")
        if display in (68, 69, 70, 71) and (any(tag not in alternate for tag in (
                f'V{display} stock slot=%u state=%u'.encode(), f'V{display} stock pending'.encode(), b'openApplicationWithBundleID:',
                b'initWithApplication:', b'/Applications/%@.app', b'com.apple.calculator')) or
                any(tag in alternate for tag in (b'_LSPrivateRebuildApplicationDatabases', b'registerApplication:'))):
            raise ValueError("wrong Metal version for system application inventory")
        if display == 67 and any(tag not in alternate for tag in (
                b'V67 stock refresh=', b'V67 stock slot=', b'V67 stock pending',
                b'_LSPrivateRebuildApplicationDatabasesForSystemApps:internal:user:',
                b'openApplicationWithBundleID:', b'initWithApplication:', b'/Applications/%@.app')):
            raise ValueError("wrong Metal version for refreshing system applications")
        if display == 66 and any(tag not in alternate for tag in (
                b'V66 stock app=', b'registerApplication:', b'openApplicationWithBundleID:',
                b'initWithApplication:', b'/Applications/%@.app', b'com.apple.calculator')):
            raise ValueError("wrong Metal version for stock applications")
        if display in (64, 65, 66, 67, 68, 69, 70, 71) and (f'V{home} home timeout'.encode() in alternate or any(tag not in alternate for tag in (
                f'V{home} home asleep'.encode(), f'V{home} home awake'.encode(), b'com.apple.camera'))):
            raise ValueError("wrong Metal version for home screen wake")
        if display in (62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and any(tag not in alternate for tag in (
                f'V{home} home placed='.encode(), b'V62 registration app=', b'SumireHomeSource',
                b'addNewIconToDesignatedLocation:animate:scrollToList:saveIconState:',
                b'/System/Library/AppPlaceholders/', b'com.apple.mobileslideshow')):
            raise ValueError("wrong Metal version for the Sumire home screen")
        if marker not in alternate:
            raise ValueError("wrong Metal version for this Sumire kernel")
        if ui in (48, 49, 50, 51, 52, 53, 54):
            sumire_audio_fixture(kernel)
            stem = f'V{ui} '.encode()
            hal = min(display, 49)
            if b'sumire_click' not in kernel or any(s not in alternate for s in
                    (b'kern.sumire_click', stem+b'av key=', stem+b'hud tick=',
                     f'org.oneios.sumire.nullvolume.v{hal}'.encode())):
                raise ValueError("missing Sumire volume features")
            if display >= 49 and (b'Sumire prefabort tick=' not in kernel or
                                  stem+b'center tick=' not in alternate):
                raise ValueError(f"missing Sumire v{display} UI features")
            if display >= 50 and (b'Sumire prefthrow tick=' not in kernel or
                                  b'Sumire albums id=' not in kernel or stem+b'panel end=' not in alternate):
                raise ValueError(f"missing Sumire v{display} panel or exception diagnostics")
            if display in (51,52) and (b'Sumire stills ready tick=' not in kernel or
                                  b'kern.sumire_stills' not in alternate or
                                  b'WallpaperGridViewController' not in alternate or
                                  stem+b'stills grid=' not in alternate or stem+b'click end' in alternate):
                raise ValueError(f"missing Sumire v{display} built-in stills or persistent button support")
            if display == 52 and any(t not in alternate for t in (
                    b'V52 stills button=', b'SBHomeScreenWindow', b'Sumire52Stills',
                    b'/Library/Wallpaper/iPhone', b'/System/Library/PreferenceBundles/Wallpaper.bundle')):
                raise ValueError("missing Sumire v52 stills button, collection or home checks")
            if ui in (53, 54):
                if any(t in alternate for t in (b'WallpaperGridViewController', b'Sumire52Stills',
                                               b'kern.sumire_stills', b'stills button=', stem+b'click end')):
                    raise ValueError("unexpected wallpaper code in Metal or bounded key support")
                if any(t not in kernel for t in (b'Sumire stills ready tick=', b'Sumire sbthrow tick=',
                                                  b'Sumire sbabort tick=')):
                    raise ValueError(f"missing Sumire v{display} Settings diagnostics")
                if ui == 54 and any(t not in kernel for t in (
                        b'Sumire photothrow tick=', b'Sumire photoabort tick=', b'Sumire assetthrow tick=',
                        b'Sumire assetabort tick=', b'Sumire photostate id=', b'Sumire wallpaper read=')):
                    raise ValueError("missing Sumire v54 Photos diagnostics")
                if display in (55, 56) and any(t not in kernel for t in (
                        f'Sumire v{display}: scratch 192 MiB'.encode(), b'Sumire photojob state=', b'Sumire metadata app=')):
                    raise ValueError("missing storage and Photos diagnostics")
                if display in (57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and any(t not in kernel for t in (
                        f'Sumire v{display}: scratch 16 MiB'.encode(), b'Sumire scratch reserved_mib=',
                        b'Sumire photojob state=', b'Sumire metadata app=')):
                    raise ValueError(f"missing Sumire v{display} growth and Photos diagnostics")
                if display in (58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and any(t not in kernel for t in (
                        b'Sumire tone tick=', b'Sumire mediaabort tick=', b'Sumire mediathrow tick=',
                        b'Sumire metacopy app=', b'Sumire photofs app=', b'sumire_tone')):
                    raise ValueError("missing v58 AudioQueue or photo diagnostics")
                if display in (59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and any(t not in kernel for t in (
                        b'Sumire TSENS two_point=', b'Sumire servicepage id=', b'Sumire photoquery app=')):
                    raise ValueError("missing v59 calibration or photo diagnostics")
                if display in (60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and (b'V60 tone waiting' not in alternate or
                        any(t not in kernel for t in (b'Sumire tone due=', b'Sumire metasize app=',
                        b'Sumire widgetthrow tick=', b'Sumire widgetabort tick='))):
                    raise ValueError("missing v60 launch or Photos diagnostics")
                if display >= 61 and any(t not in kernel for t in (b'Sumire rendered tick=', b'Sumire metacheck app=')):
                    raise ValueError("missing v61 output or photo checks")
                if display in (56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71) and b'Sumire PCM tick=' not in kernel:
                    raise ValueError("missing Sumire PCM diagnostics")
    elif any(m in alternate for m in (b'V47 plugin=30', b'V48 plugin=31', b'V49 plugin=32',
                                      b'V50 plugin=33', b'V51 plugin=34', b'V52 plugin=35', b'V53 plugin=36', b'V54 plugin=37', b'V59 plugin=38', b'V60 plugin=39')):
        raise ValueError("v47 and newer diagnostics require a volatile kernel")
    root, end = adt.parse(adt_blob)
    if end != len(adt_blob):
        raise ValueError("unexpected ADT tail")
    chosen = next(c for c in root.children if c.name == 'chosen')
    items = [('sumire-metal-v27', original), ('sumire-metal-trial', alternate)]
    if audio:
        payload = Path(audio).read_bytes()
        if (len(payload), hashlib.sha256(payload).hexdigest()) != sumire_audio_fixture(kernel):
            raise ValueError("wrong Sumire audio fixture for this kernel")
        contents = payload
        if display in (69, 70, 71):
            blocks, encoded_digest, raw_digest = {
                69: (9409, SUMIRE_ENCODED_69, SUMIRE_RAW_69),
                70: (9410, SUMIRE_ENCODED_70, SUMIRE_RAW_70),
                71: (9410, SUMIRE_ENCODED_71, SUMIRE_RAW_71),
            }[display]
            raw_size = 1245 + 4132 * blocks
            encoded_size = raw_size + 4 * blocks
            import runpy
            import zlib
            decoder = zlib.decompressobj()
            encoded = decoder.decompress(payload, encoded_size + 1)
            if (not decoder.eof or decoder.unused_data or decoder.unconsumed_tail or
                    len(encoded) != encoded_size or hashlib.sha256(encoded).hexdigest() != encoded_digest):
                raise ValueError(f"wrong v{display} block encoding")
            decode = runpy.run_path(str(Path(__file__).resolve().parents[1]/"python"/"sumire_blocks.py"))["decode"]
            contents = decode(encoded)
            if (len(contents) != raw_size or hashlib.sha256(contents).hexdigest() != raw_digest or
                    struct.unpack_from("<8sIII", contents) != (b"SMAUD041", blocks, 611, 614)):
                raise ValueError(f"wrong restored v{display} profile")
            if any(tag not in contents for tag in (b"AudioComponentInstanceNew", b"AudioUnitInitialize",
                    b"AudioOutputUnitStart", b"AudioOutputUnitStop", b"CREATE TABLE _MLDatabaseProperties")):
                raise ValueError(f"missing v{display} RemoteIO or media probe")
        elif display == 68:
            import zlib
            decoder = zlib.decompressobj()
            contents = decoder.decompress(payload, 31520142)
            if (not decoder.eof or decoder.unused_data or decoder.unconsumed_tail or
                    len(contents) != 31520141 or hashlib.sha256(contents).hexdigest() != SUMIRE_RAW_68 or
                    struct.unpack_from("<8sIII", contents) != (b"SMAUD041", 7628, 611, 614)):
                raise ValueError("wrong expanded application fixture")
            if any(tag not in contents for tag in (b"AudioDeviceCreateIOProcID", b"AudioDeviceStart",
                    b"AudioDeviceStop", b"AudioDeviceDestroyIOProcID", b"CREATE TABLE _MLDatabaseProperties")):
                raise ValueError("missing v68 HAL or media probe")
        if ui in (53, 54) and any(t not in contents for t in (
                f'V{ui} wallpaper event='.encode(), b'SumireWallpaperSettings', b'SBSUIWallpaperPreviewViewController',
                b'WallpaperGridViewController', b'kern.sumire_stills')):
            raise ValueError(f"missing v{display} Settings module")
        if display in (66, 67, 68, 69, 70, 71):
            if b'sumire-apps-lab' not in kernel or b'sumire-audio-lab' in kernel:
                raise ValueError("wrong application segment loader")
            # Address is set only after all Mach-O and md0 ranges are known.
            items.append(('sumire-apps-lab', bytes(16)))
        else:
            items.append(('sumire-audio-lab', payload))
    for name, data in items:
        if chosen.prop(name) is not None:
            raise ValueError("duplicate OP2Metal property")
        chosen.props.append((name, 0, data))
    data = adt.serialize(root)
    # The shim places the tree followed by one 4 KiB boot_args page in 2 MiB.
    # The v53 and v54 Settings bundles require another 64 KiB of tree space.
    limit_kib = (1600 if ui in (53, 54) else 1536) if audio else 512
    if audio and display in (58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71):
        limit_kib = 1664
    if len(data) > limit_kib * 1024 or ((len(data)+4095) & ~4095) + 4096 > 0x200000:
        raise ValueError("unexpectedly large lab ADT")
    return data


def build(kernel_path, adt_path, cmdline, ramdisk_path=None, metal_base=None, metal_trial=None,
          audio_trial=None):
    if len(cmdline.encode()) >= BOOT_LINE_LENGTH or '\0' in cmdline:
        raise ValueError("invalid or truncated boot line")
    buf = bytearray(open(kernel_path, 'rb').read())
    m = parse_macho(buf)
    nfix = apply_chained_fixups(buf, m)
    segs = [s for s in m['segs'] if s['vmsize']]
    text = m['segs'][0]
    assert text['name'] == '__TEXT' and text['fileoff'] == 0

    # In 4 KB granule mode: 2 MB L2 block alignment for virt_base
    virt_base = text['vmaddr'] & ~(0x200000 - 1)
    kernel_end = max(s['vmaddr'] + s['vmsize'] for s in segs)
    kernel_end = (kernel_end + PAGE - 1) & ~(PAGE - 1)

    adt_blob = open(adt_path, 'rb').read()
    volatile = b'Sumire volatile: incompatible arguments' in buf
    if volatile or audio_trial is not None or metal_base is not None or metal_trial is not None:
        if not metal_base or not metal_trial:
            raise ValueError("specify both --metal-base and --metal-trial")
        if b'Sumire metal: v27 bytes verified' not in buf:
            raise ValueError("kernel lacks the fixed OP2Metal slot")
        adt_blob = add_sumire_metal(adt_blob, cmdline, metal_base, metal_trial, volatile, audio_trial, kernel=buf)
    elif any(t in {"sumire_var=2", "sumire_var=3"} for t in cmdline.split()):
        raise ValueError("refusing volatile command line with a persistent kernel")
    PHYS_BASE, MEM_SIZE = adt_dram(adt_blob)
    pieces = [(s['vmaddr'], s['vmsize'], buf[s['fileoff']:s['fileoff'] + s['filesize']]) for s in segs]

    ramdisk = None
    if ramdisk_path:
        image = open(ramdisk_path, 'rb').read()
        rd_size = (len(image) + PAGE - 1) & ~(PAGE - 1)
        rd_va = kernel_end
        kernel_end = rd_va + rd_size
        rd_pa = rd_va - virt_base + PHYS_BASE
        pieces.append((rd_va, rd_size, image))
        adt_blob = add_ramdisk_to_adt(adt_blob, rd_pa, rd_size)
        ramdisk = (hex(rd_pa), hex(rd_size))

    if audio_trial and sumire_display_version(buf) in (66, 67, 68, 69, 70, 71):
        if not ramdisk or rd_size != 1048576 or not (0x80800000 <= rd_pa <= 0x81800000):
            raise ValueError("unexpected application segment base")
        bundle = Path(audio_trial).read_bytes()
        if (len(bundle), hashlib.sha256(bundle).hexdigest()) != sumire_audio_fixture(buf):
            raise ValueError("changed application fixture")
        size = (len(bundle) + PAGE - 1) & -PAGE
        pieces.append((kernel_end, size, bundle))
        kernel_end += size
        root, stop = adt.parse(adt_blob)
        chosen = next(c for c in root.children if c.name == 'chosen')
        if stop != len(adt_blob) or chosen.prop("sumire-apps-lab") != bytes(16):
            raise ValueError("missing application range")
        chosen.props = [(k, flags, struct.pack("<QQ", rd_pa + rd_size, len(bundle))
                         if k == "sumire-apps-lab" else v) for k, flags, v in chosen.props]
        adt_blob = adt.serialize(root)

    if volatile and len(adt_blob) + 8192 > 0x200000:
        raise ValueError("device tree and boot args exceed the shim reservation")
    hdr_size = SEG_TABLE + 32 * len(pieces)
    out = bytearray(hdr_size)
    seg_table = []
    for vmaddr, vmsize, data in pieces:
        off = len(out)
        out += data
        out += b'\0' * (-len(out) & 0xf)
        seg_table.append((vmaddr, vmsize, off, len(data)))
    adt_off = len(out)
    out += adt_blob
    out += b'\0' * (-len(out) & 0xf)

    struct.pack_into('<8sII', out, 0, b'OP2XNU01', 1, len(pieces))
    struct.pack_into('<7Q', out, 0x10, virt_base, m['entry'], adt_off, len(adt_blob), kernel_end,
                     PHYS_BASE, MEM_SIZE)
    cl = cmdline.encode()[:BOOT_LINE_LENGTH - 1]
    out[CMDLINE:CMDLINE + len(cl)] = cl
    for i, t in enumerate(seg_table):
        struct.pack_into('<4Q', out, SEG_TABLE + 32 * i, *t)
    if volatile and (len(out) > 0x1400000 or kernel_end - virt_base + 0x200000 >= MEM_SIZE):
        raise ValueError("payload exceeds Sumire memory reservation")
    info = dict(cputype=hex(m['cputype']), cpusub=m['cpusub'], fixups=nfix, virt_base=hex(virt_base),
                entry=hex(m['entry']), kernel_end=hex(kernel_end), ramdisk=ramdisk, size=len(out),
                segs=[(s['name'], hex(s['vmaddr']), hex(s['vmsize'])) for s in segs])
    return bytes(out), info


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('kernel')
    ap.add_argument('adt')
    ap.add_argument('out')
    ap.add_argument('--cmdline', default='-v debug=0x14e serial=3 cpus=1 keepsyms=1')
    ap.add_argument('--ramdisk', help='root image for md0')
    ap.add_argument('--metal-base', help='OP2Metal executable from the read-only v27 volume')
    ap.add_argument('--metal-trial', help='size-matched signed lab executable')
    ap.add_argument('--audio-trial', help='pinned audio clone matching a volatile v41+ kernel')
    a = ap.parse_args()
    blob, info = build(a.kernel, a.adt, a.cmdline, a.ramdisk, a.metal_base, a.metal_trial, a.audio_trial)
    open(a.out, 'wb').write(blob)
    for k, v in info.items():
        if k != 'segs':
            print(f'{k}: {v}')
    for s in info['segs']:
        print('  ', *s)
