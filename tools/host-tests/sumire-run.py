#!/usr/bin/env python3
"""Run the actual Sumire XNU lab functions on the build host with mocked I/O.

Pass the patched xnu-diagnostic tree or a folder with the two source files.
Optional positional pair: v27 OP2Metal and a same-length signed lab executable.
No phone, device node or raw volume is used.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent


def piece(source, start, end):
    lo = source.index(start)
    return source[lo:source.index(end, lo + len(start))]


def extract(folder, emmc, fb):
    def put(name, code):
        (folder / name).write_text(code, encoding="utf-8")
    width = piece(emmc, "/* The Xperia probe selects", "\n#endif\n\nstatic int op2_emmc_init")
    put("width-host.c", width.replace('__asm__ volatile("dsb sy" ::: "memory");', '(void)0;'))
    put("slot-host.c", piece(emmc, "#define SUMIRE_METAL_OFF", "\n#endif\n\nstatic void op2_emmc_strategy"))
    if not fb:
        return ["width", "overlay"]
    preamble = piece(emmc, "static lck_mtx_t *sumire_var_order;", "void sumire_io_window")
    record = piece(emmc, "static void\nsumire_record_io", "\n#endif")
    put("queue-host.c", preamble + record)
    strategy = piece(emmc, "static void op2_emmc_strategy", "\nstatic int op2_emmc_ioctl")
    enter = piece(strategy, "    uint64_t queued = ml_get_timebase()", "    for (uint32_t done_bytes")
    put("enter-host.c", "#if defined(ARM64_BOARD_SUMIRE)\n" + enter)
    put("lend-host.c", piece(strategy, "        if (!read && minor(dev) == 1)", "\n#endif"))
    leave = piece(strategy, "    sumire_record_io(queued", "    buf_unmap(bp)")
    put("leave-host.c", "#if defined(ARM64_BOARD_SUMIRE)\n" + leave)
    put("flush-host.c", piece(emmc, "        if (sumire_var_order) lck_mtx_lock", "\n\t}\n#endif"))
    pixels = piece(fb, "enum { SUMIRE_COLS", "static unsigned sumire_filter")
    put("pixels-host.inc", pixels.replace('__asm__ volatile("dc civac, %0" :: "r"(p) : "memory");',
                                           '(void)p;').replace('__asm__ volatile("dsb sy" ::: "memory");', '(void)0;'))
    put("wait-host.inc", piece(fb, "        if (fLab && id && fDoubleBuffer", "\n    }\n}\n"))
    put("wake-host.inc", piece(fb, "        uint64_t ready = now + 18", "\n    }"))
    return ["width", "overlay", "queue", "display"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("plugins", type=Path, nargs="*")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    if len(args.plugins) not in (0, 2):
        parser.error("supply either both plugins or neither")
    source = args.source.resolve()

    def read(subdir, name):
        directory = source / subdir if (source / subdir).is_dir() else source
        return (directory / name).read_text(encoding="utf-8")
    emmc = read("bsd/dev", "op2_emmc.c")
    fb = read("iokit/Kernel/arm", "OP2Framebuffer.cpp") if "Sumire IO2:" in emmc else None
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        for unit in extract(folder, emmc, fb):
            cpp = unit == "display"
            flags = [os.getenv("CXX", "clang++"), "-std=c++14"] if cpp else [os.getenv("CC", "clang"), "-std=c11"]
            flags += ["-Wall", "-Werror", "-Wno-unused-variable", "-Wno-unused-function",
                      "-O1", "-I", str(folder)]
            if args.sanitize:
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            exe = folder / unit
            test = here / ("sumire-" + unit + "-test." + ("cpp" if cpp else "c"))
            subprocess.run(flags + [str(test), "-o", str(exe)], check=True)
            cmd = [str(exe)] + ([str(p.resolve()) for p in args.plugins] if unit == "overlay" else [])
            result = subprocess.run(cmd, stdout=subprocess.PIPE, check=True, universal_newlines=True)
            print(result.stdout.splitlines()[-1], flush=True)


if __name__ == "__main__":
    main()
