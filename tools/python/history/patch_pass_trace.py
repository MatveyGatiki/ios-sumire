#!/usr/bin/env python3
"""Trace each big render pass: target size, last scissor set, draw count.

On top of the existing big-pass/viewport probe (no scissor flip). The logistic
question this answers: what does CA actually send as scissor for the full-screen
passes of the compositor, and how many draws land in each.
"""
import sys

PATH = sys.argv[1]
src = open(PATH).read()

if "gPassScY" in src:
    print("already patched")
    sys.exit(0)

anchor = "static unsigned gPassH;   /* colour-0 height of the open pass; scissor Y flip below */\n"
if anchor not in src:
    anchor = "static unsigned gPassH;\n"
    if anchor not in src:
        anchor = "static int gBigPass;\n"
        assert anchor in src
        src = src.replace(anchor, anchor + "static unsigned gPassH;\n", 1)
        anchor = "static unsigned gPassH;\n"

src = src.replace(anchor, anchor + """static unsigned gPassScY, gPassScH, gPassDraws;
""", 1)

# reset at pass begin
anchor = """		MTLClearColor cc = a.clearColor;
		att[i] = (struct op2mtl_pass_attachment){ .texture = t->gpu, .load_action = (uint32_t)a.loadAction,
		                                          .clear = { cc.red, cc.green, cc.blue, cc.alpha } };
"""
assert anchor in src
src = src.replace(anchor, anchor + """		if (i == 0) {
			gPassScY = 0; gPassScH = 0; gPassDraws = 0;
		}
""", 1)

# record scissor
anchor = """	if (encOf(self)) {
		M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
"""
assert anchor in src
src = src.replace(anchor, """	if (encOf(self)) {
		gPassScY = (unsigned)r.y; gPassScH = (unsigned)r.height;
		M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
""", 1)

# count draws
anchor = """static void
encDraw1(id self, SEL _cmd, NSUInteger prim, NSUInteger start, NSUInteger count)
"""
assert anchor in src
src = src.replace(anchor, """static void
encDraw1(id self, SEL _cmd, NSUInteger prim, NSUInteger start, NSUInteger count)
""", 1)
anchor2 = """encDraw(id self, __unused SEL _cmd, NSUInteger prim, NSUInteger start, NSUInteger count, NSUInteger instances)
{
"""
assert anchor2 in src
src = src.replace(anchor2, anchor2 + "\tgPassDraws++;\n", 1)

# log at pass end
anchor = """renderEndEncoding(id self, SEL _cmd)
{
	gBigPass = 0;
"""
assert anchor in src
src = src.replace(anchor, """renderEndEncoding(id self, SEL _cmd)
{
	if (gBigPass) {
		static unsigned sPassLogged;
		if (++sPassLogged <= 30 || (sPassLogged % 300) == 0)
			op2_trace("P big end tgt %ux%u sc %u+%u draws %u", gPassH, 0u,
			    gPassScY, gPassScH, gPassDraws);
	}
	gBigPass = 0;
""", 1)

open(PATH, "w").write(src)
print("patched")
