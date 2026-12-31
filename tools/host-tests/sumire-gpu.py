#!/usr/bin/env python3
"""Host-check the Sumire v42-v47 GPU allocation, surface and display code."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def section(text, begin, end):
    i = text.index(begin)
    return text[i:text.index(end, i + len(begin))]


def extract(src, tmp):
    def read(name):
        return (src / name).read_text(encoding="utf8")

    def save(name, text):
        (tmp / (name+"-host.inc")).write_text(text, encoding="utf8")
    g = read("OP2GPU.cpp")
    s = read("OP2Surface.cpp")
    f = read("OP2Framebuffer.cpp")
    save("pool", section(g, "#define OP2_GPU_POOL_BYTES ", "\nstatic void\nop2_pool_init") +
         section(g, "static bool\nop2_pool_alloc(", "/*\n * IOSurfaces from the pool") +
         section(g, "#define OP2_GPU_GUARD ", "\n") + "\n" +
         section(g, "/* Sumire v42. The stock", "IOReturn\nOP2GPUUserClient::gemNew"))
    save("alloc", section(g, "\tIOMemoryDescriptor *desc = NULL;\n\tvoid *kaddr = NULL;\n\tuint64_t phys = 0, pool_off",
                           "\n    sumire_gem_result("))
    save("surface", section(s, "/* Publish cached CPU writes", "\nuint32_t\nop2_surface_get_seed"))
    save("tile", section(f, "enum { SUMIRE_TILE_W", 'extern "C" void sumire_gpu_report'))
    u = src / "op2_usb.c"
    if not u.exists():
        u = src.parents[2] / "bsd/dev/op2_usb.c"
    save("tag", section(u.read_text(encoding="utf8"), "static void\nsumire_ui_byte(", "\n#endif"))
    if "sumire_tx_before_submit(" in f:
        save("link", section(f, "enum { SUMIRE_DSI_CTRL=", 'extern "C" unsigned sumire_usage_select'))
        save("use", section(s, "static unsigned sumire_publish_use", "/* Publish cached CPU writes"))
        assert g.index("sumire_tx_before_submit();") < g.index("IOLockLock(fLock);", g.index("OP2GPUUserClient::gemSubmit("))
        for token in ("trapUseInc", "trapUseDec", "changeUsage", "sumire_usage_update"):
            assert token in s
        if "s44_copy_begin(" in f:
            split = 'extern "C" void sumire_ui_mode('
            if 's45_plan(' in f:
                begin = '/* Sumire v45. Measure an external frame reference'
                te = section(f, begin, split)
                if "s46_series(" in te:
                    pin = "unsigned v=gpio[0xa4/4];"
                    assert te.count(pin) == 1
                    te = te.replace(pin, "unsigned v=host_pin_sample();")
                    assert f.count("s46_label(this,") == 1
                    assert f.count("s46_repeat(") == 3
                save("te", te)
                save("pending", section(f, "void\nAppleCLCD::presentPending(void)", "void\nAppleCLCD::addClient("))
                split = begin
                assert f.count("s45_sent(")==3 and f.count("s45_arm(")==2
                assert "s44.boot=2; /* Only explicit H/J" in f
                assert "if (fFB->fLab) s45_invalidate();" in f
                assert "s45_tick(fb,mach_absolute_time());" in f
            helpers = section(f, "/* v44 diagnostic scanout.", split)
            barrier = '__asm__ volatile("dsb sy" ::: "memory");'
            assert helpers.count(barrier) == 1
            save("panel", helpers.replace(barrier, "host_barrier();"))
            assert f.count("s44_real(this,") == 2 and "s44_tick(fb,now);" in f
            assert f.count("fb->fGestureKicks = op2_fb_kick_count-s44.extras;") == 2
            assert f.count("s44_copy_done(format,dstIdx,copy_id,dstPixels,t0);")==1
        return True
    return False


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("tree", type=Path)
    p.add_argument("--sanitize", action="store_true")
    args = p.parse_args()
    src = args.tree.resolve()
    if (src / "iokit").is_dir():
        src = src / "iokit/Kernel/arm"
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        v43 = extract(src, tmp)
        flags = [os.getenv("CXX", "clang++"), "-std=c++14", "-Wall", "-Werror",
                 "-Wno-unused-function", "-Wno-unused-variable", "-O1", "-I", d]
        if args.sanitize:
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if v43:
            flags += ["-DSUMIRE_TEST_LINK=1"]
        cases = ["gpu", "link"] if v43 else ["gpu"]
        if (tmp / "panel-host.inc").exists():
            flags += ["-DSUMIRE_TEST_PANEL=1"]
            cases.append("panel")
        if (tmp / "te-host.inc").exists():
            flags += ["-DSUMIRE_TEST_TE=1"]
            te = (tmp / "te-host.inc").read_text(encoding="utf8")
            if "s46_series(" in te:
                flags += ["-DSUMIRE_TEST_SWEEP=1"]
            if "s47_prime(" in te:
                flags += ["-DSUMIRE_TEST_WAKE=1"]
            cases.append("te")
        for name in cases:
            test = Path(__file__).resolve().parent / f"sumire-{name}-test.cpp"
            exe = tmp / (name + "-test")
            subprocess.run(flags + [str(test), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=50)


if __name__ == "__main__":
    main()
