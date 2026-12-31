"""Resolve one Sumire UI stall sample against a matching arm64 dyld cache."""
import argparse
import bisect
import mmap
import re
import struct
import runpy
from functools import lru_cache
from pathlib import Path


_faults = runpy.run_path(str(Path(__file__).with_name("sumire_faults.py")))
fault_stacks = _faults["fault_stacks"]


def resolve(cache, lines, thread, *, short=0):
    def unpack(fmt, offset):
        return struct.unpack_from("<" + fmt, cache, offset)

    def string(offset):
        return cache[offset:cache.find(b"\0", offset)].decode(errors="replace")

    mo, mc, io, ic = unpack("4I", 16)
    maps = [unpack("3Q", mo + 32*i) for i in range(mc)]
    images = sorted(unpack("Q16xI", io + 32*i) for i in range(ic))
    bases = [base for base, _ in images]

    # iOS 12 stores unstripped local nlist_64 records outside the mapped
    # segments. Index by Mach-O file offset, then read only sampled images.
    local, local_size = unpack("2Q", 72)
    local_images = {}
    if 24 <= local_size <= len(cache) - local:
        table_off, total, str_off, str_size, img_off, img_count = unpack("6I", local)
        if (table_off + total * 16 <= local_size and str_off + str_size <= local_size
                and img_off + img_count * 12 <= local_size):
            for i in range(img_count):
                off, first, n = unpack("3I", local + img_off + i * 12)
                if first + n <= total:
                    local_images[off] = (local + table_off + first * 16, n)

    @lru_cache(None)
    def symbols(base):
        offset = next(f + base - a for a, n, f in maps if a <= base < a+n)
        count, = unpack("I", offset + 16)
        pos = offset + 32
        entries = []
        for _ in range(count):
            cmd, size = unpack("II", pos)
            if cmd == 2:
                table, n, strings, length = unpack("4I", pos + 8)
                for i in range(n):
                    ix, kind, addr = unpack("IB3xQ", table + i*16)
                    if kind & 14 == 14 and addr >= base and ix < length:
                        entries.append((addr, strings + ix))
            pos += size
        if offset in local_images:
            table, n = local_images[offset]
            for i in range(n):
                ix, kind, addr = unpack("IB3xQ", table + i*16)
                if kind & 14 == 14 and addr >= base and 0 < ix < str_size:
                    entries.append((addr, local + str_off + ix))
        return sorted(entries)

    slide = None
    sample = None
    for line in lines:
        marker = re.match(r"Sumire UI stacks begin (\d+) ", line)
        if marker:
            sample, slide = marker[1], None
            continue
        header = re.search(r"Sumire stack .* slide=([0-9a-f]+)", line)
        if header:
            slide = int(header[1], 16)
        if slide is None or " bt:" not in line or not thread.search(line):
            continue
        prefix = ("#" + sample + " " if sample else "") + line.split(" pc=")[0]
        frames = []
        for token in re.findall(r"(?:pc|lr)=([a-f0-9]+)", line) + line.split(" bt:")[1].split():
            if not re.fullmatch("[a-f0-9]+", token):
                continue
            addr = int(token, 16) - slide
            if not any(a <= addr < a+n for a, n, _ in maps):
                continue
            image = bisect.bisect_right(bases, addr)-1
            if image < 0:
                continue
            base, path = images[image]
            entries = symbols(base)
            idx = bisect.bisect_right(entries, (addr, len(cache)))-1
            label = ""
            if idx >= 0 and addr - entries[idx][0] <= 4096:
                start, name = entries[idx]
                label = f" {string(name)}+0x{addr-start:x}"
            location = f"{string(path).split('/')[-1]}+0x{addr-base:x}"
            frames.append(label.split('+0x')[0].strip() if short and label else location + label)
        if short:
            print(prefix, " > ".join(frames[:short]))
        else:
            print(prefix)
            for frame in frames:
                print("  " + frame)


def blocks(data, first, last):
    """Exclude incomplete/interrupted samples, even if another one follows."""
    current, lines = None, []
    for line in data.splitlines():
        marker = re.search(r"Sumire UI stacks (begin|end) (\d+) ", line)
        if marker:
            n = int(marker[2])
            if marker[1] == "begin":
                current, lines = n, [marker[0]]
            else:
                if n == current and first <= n <= last:
                    yield from lines
                current, lines = None, []
        elif current is not None:
            lines.append(line)


def preference_lines(data):
    """A v50 printf could lose its newline and meet the following report."""
    return re.sub(r"(?m)^(Sumire prefthrow [^\n]{238,239})(?=Sumire prefabort tick=)",
                  r"\1\n", data.replace("\r", ""))


def _abort_records(data, tag):
    """Keep process, timestamp and slide together, even across interleaved logs."""
    return re.finditer(
        r"(?m)^Sumire " + tag + r"abort tick=(\d{1,20}) slide=([a-f0-9]{1,8}) "
        r"(pc=[a-f0-9]{1,16} lr=[a-f0-9]{1,16} bt:(?: [a-f0-9]{1,16}){0,32})[ \t]*$", data)


def _aborts(data, tag, process):
    for match in _abort_records(data, tag):
        tick, slide, trace = match.groups()
        yield f"Sumire stack {process} slide={slide} threads=1"
        yield f"Sumire stack {process} abort tick={tick} {trace}"


def _throws(data, tag, process, partial=False):
    """A throw alone cannot identify an uncaught exception."""
    aborts = {(m[1], m[2]) for m in _abort_records(data, tag)}
    for match in re.finditer(
            r"(?m)^Sumire " + tag + r"throw tick=(\d{1,20}) slide=([0-9a-f]{1,8}) code=0 n=(\d{1,2}) "
            r"bt:((?: [0-9a-f]{1,16}){1,32})[ \t]*$", data):
        tick, slide, n, frames = match.groups()
        label = ""
        if partial and len(match[0]) == 255 and len(frames.split()) < int(n) <= 32:
            frames = frames.rsplit(" ", 1)[0]
            if not frames:
                continue
            label = f" partial={len(frames.split())}/{n}"
        pcs = [int(x, 16)-int(slide, 16) for x in frames.split()]
        if ((tick, slide) not in aborts or (not label and len(pcs) != int(n)) or
                (tag != "pref" and int(n) > 16) or
                not all(0x180000000 <= pc < 0x1aeffc000 and not pc % 4 for pc in pcs)):
            continue
        yield f"Sumire stack {process} slide={slide} threads=1"
        yield f"Sumire stack {process} throw tick={tick}{label} bt:{frames}"


def preference_aborts(data):
    yield from _aborts(preference_lines(data), "pref", "Preferences")


def preference_throws(data, partial=False):
    yield from _throws(preference_lines(data), "pref", "Preferences", partial)


def springboard_aborts(data):
    yield from _aborts(data.replace("\r", ""), "sb", "SpringBoard")


def springboard_throws(data):
    yield from _throws(data.replace("\r", ""), "sb", "SpringBoard")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path)
    parser.add_argument("log", type=Path)
    parser.add_argument("sample", type=int, nargs="?")
    prefs = parser.add_mutually_exclusive_group()
    prefs.add_argument("--preferences-abort", action="store_true")
    prefs.add_argument("--preferences-throw", action="store_true")
    prefs.add_argument("--springboard-abort", action="store_true")
    prefs.add_argument("--springboard-throw", action="store_true")
    sources = {"photos": ("photo", "MobileSlideShow"), "assetsd": ("asset", "assetsd"),
               "mediaserverd": ("media", "mediaserverd"), "widget": ("widget", "PhotosWidget"),
               "itunescloudd": ("itunes", "itunescloudd"), "calculator": ("calc", "Calculator"),
               "contacts": ("contacts", "Contacts"), "stocks": ("stocks", "Stocks")}
    sources.update({tag: (tag, name) for tag, name in _faults["KINDS"][10:]})
    prefs.add_argument("--faults", nargs="?", const="all", choices=["all", *[name for _, name in _faults["KINDS"]]],
                       help="verified SIGBUS/SIGSEGV records, optionally restricted to one process")
    for source in sources:
        prefs.add_argument(f"--{source}-throw", action="store_true")
        prefs.add_argument(f"--{source}-abort", action="store_true")
    parser.add_argument("--partial", action="store_true", help="recover a 255-byte v50 exception prefix")
    parser.add_argument("--through", type=int, help="last sample (inclusive)")
    parser.add_argument("--short", type=int, default=0, help="one line per stack, limited to N frames")
    parser.add_argument("--thread", default=r" t0 ")
    args = parser.parse_args()
    data = args.log.read_bytes().decode(errors="replace")
    selected = next((key for key in sources if getattr(args, key + "_throw")
                     or getattr(args, key + "_abort")), None)
    if args.partial and not args.preferences_throw:
        parser.error("--partial requires --preferences-throw")
    if args.faults:
        block = list(fault_stacks(data, args.faults))
        args.thread = r" signal="
    elif args.preferences_throw:
        block = list(preference_throws(data, partial=args.partial))
        args.thread = r" Preferences throw "
    elif args.preferences_abort:
        block = list(preference_aborts(data))
        args.thread = r" Preferences abort "
    elif args.springboard_throw:
        block = list(springboard_throws(data))
        args.thread = r" SpringBoard throw "
    elif args.springboard_abort:
        block = list(springboard_aborts(data))
        args.thread = r" SpringBoard abort "
    elif selected:
        tag, process = sources[selected]
        throwing = getattr(args, selected + "_throw")
        block = list((_throws if throwing else _aborts)(data.replace("\r", ""), tag, process))
        args.thread = f" {process} {'throw' if throwing else 'abort'} "
    elif args.sample is None:
        parser.error("Specify a sample number or an exception/abort option")
    else:
        block = list(blocks(data, args.sample, args.through if args.through is not None else args.sample))
    if not block:
        parser.error("Missing or incomplete sample")
    with args.cache.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as cache:
        resolve(cache, block, re.compile(args.thread), short=args.short)
