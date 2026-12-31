#!/usr/bin/env python3
"""Flip the scissor Y in OP2Metal: Metal scissor rects are top-left origin, the
freedreno pipe_scissor_state op2mtl sets is bottom-left (the same convention the
renderer's viewport flip already assumes). Without the flip, a pass CA meant for
the bottom band (scissor 0 1932 1242 276) clips the top band instead, and the
bottom stays whatever it was -- the black strip under the dock.
"""
import sys

PATH = sys.argv[1]
src = open(PATH).read()

if "gPassH" in src:
    print("already patched")
    sys.exit(0)

anchor = "static int gBigPass;\n"
assert anchor in src
src = src.replace(anchor, anchor + "static unsigned gPassH;   /* colour-0 height of the open pass; scissor Y flip below */\n", 1)

anchor = """		if (i == 0 && t->width >= 1000 && t->height >= 1000) {
"""
assert anchor in src
src = src.replace(anchor, """		if (i == 0)
			gPassH = (unsigned)t->height;
		if (i == 0 && t->width >= 1000 && t->height >= 1000) {
""", 1)

anchor = """renderEndEncoding(id self, SEL _cmd)
{
	gBigPass = 0;
"""
assert anchor in src
src = src.replace(anchor, """renderEndEncoding(id self, SEL _cmd)
{
	gBigPass = 0;
	gPassH = 0;
""", 1)

anchor = """	if (encOf(self)) {
		M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
"""
assert anchor in src
src = src.replace(anchor, """	if (encOf(self)) {
		uint32_t sy = (uint32_t)r.y;
		if (gPassH && (uint32_t)r.y + (uint32_t)r.height <= gPassH)
			sy = gPassH - (uint32_t)r.y - (uint32_t)r.height;
		M.set_scissor(gMtl, (uint32_t)r.x, sy, (uint32_t)r.width, (uint32_t)r.height);
		if (gBigPass && gBigVpLogged < 16) {
			gBigVpLogged++;
			op2_trace("F big scissor %u %u -> %u flip %s", (unsigned)r.x, (unsigned)r.y,
			    (unsigned)sy, sy != (uint32_t)r.y ? "yes" : "no");
		}
""", 1)

# drop the now-duplicated old scissor log block that followed
old = """		if (gBigPass && gBigVpLogged < 16) {
			gBigVpLogged++;
			op2_trace("F big scissor %u %u %u %u", (unsigned)r.x, (unsigned)r.y,
			    (unsigned)r.width, (unsigned)r.height);
		}
"""
assert old in src
src = src.replace(old, "", 1)

open(PATH, "w").write(src)
print("patched")
