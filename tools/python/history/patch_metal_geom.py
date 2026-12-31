#!/usr/bin/env python3
"""Instrument OP2Metal: big-pass geometry and capture content extent.

1. Render passes whose colour-0 target is >=1000x1000 set gBigPass; the first
   viewport/scissor sets of such a pass are logged. Shows whether the
   compositor (or a client) stops drawing short of the surface height.
2. The frame capture (already read back every 40 s) also logs the last
   non-zero row of the full-size image and per-band non-zero counts, so the
   log says where the drawn content ends inside the 1242x2208 surface.
"""
import sys

PATH = sys.argv[1]
src = open(PATH).read()

if "gBigPass" in src:
    print("already patched")
    sys.exit(0)

# 1. globals
anchor = "static unsigned gFrameTraceN;\n"
assert anchor in src
src = src.replace(anchor, anchor + """/* big-pass probe: full-screen (-ish) render targets. The first viewport/scissor
 * sets of such a pass are logged once in a while; explains content that stops
 * short of the surface bottom (the black band under the dock). */
static int gBigPass;
static unsigned gBigVpLogged;
""", 1)

# 2. set flag + pass line in renderBeginEncoding
anchor = """		MTLClearColor cc = a.clearColor;
		att[i] = (struct op2mtl_pass_attachment){ .texture = t->gpu, .load_action = (uint32_t)a.loadAction,
		                                          .clear = { cc.red, cc.green, cc.blue, cc.alpha } };
"""
assert anchor in src
src = src.replace(anchor, anchor + """		if (i == 0 && t->width >= 1000 && t->height >= 1000) {
			static unsigned sBigLogged;
			gBigPass = 1;
			if (++sBigLogged <= 10 || (sBigLogged % 300) == 0)
				op2_trace("F big pass %lux%lu load %lu", (unsigned long)t->width,
				    (unsigned long)t->height, (unsigned long)a.loadAction);
		}
""", 1)

# 3. clear at end
anchor = """renderEndEncoding(id self, SEL _cmd)
{
"""
assert anchor in src
src = src.replace(anchor, anchor + "\tgBigPass = 0;\n", 1)

# 4. viewport / scissor logging
anchor = """static void
encSetViewport(id self, __unused SEL _cmd, MTLViewport v)
{
	if (encOf(self))
		M.set_viewport(gMtl, v.originX, v.originY, v.width, v.height, v.znear, v.zfar);
}
"""
assert anchor in src
src = src.replace(anchor, """static void
encSetViewport(id self, __unused SEL _cmd, MTLViewport v)
{
	if (encOf(self)) {
		M.set_viewport(gMtl, v.originX, v.originY, v.width, v.height, v.znear, v.zfar);
		if (gBigPass && gBigVpLogged < 16) {
			gBigVpLogged++;
			op2_trace("F big viewport %g %g %g %g", v.originX, v.originY, v.width, v.height);
		}
	}
}
""", 1)

anchor = """static void
encSetScissor(id self, __unused SEL _cmd, MTLScissorRect r)
{
	if (encOf(self))
		M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
}
"""
assert anchor in src
src = src.replace(anchor, """static void
encSetScissor(id self, __unused SEL _cmd, MTLScissorRect r)
{
	if (encOf(self)) {
		M.set_scissor(gMtl, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
		if (gBigPass && gBigVpLogged < 16) {
			gBigVpLogged++;
			op2_trace("F big scissor %u %u %u %u", (unsigned)r.x, (unsigned)r.y,
			    (unsigned)r.width, (unsigned)r.height);
		}
	}
}
""", 1)

# 5. capture content extent
anchor = """		if (full && half && M.texture_read(t, 0, 0, 0, w, h, full, (size_t)w * 4)) {
"""
assert anchor in src
src = src.replace(anchor, anchor + """			{
				unsigned lastY = 0, bands[8] = { 0 };
				for (unsigned y = h; y-- > 0; ) {
					const uint32_t *row = full + (size_t)y * w;
					unsigned nz = 0;
					for (unsigned x = 0; x < w; x += 4)
						if ((row[x] & 0x00ffffff) != 0)
							nz++;
					bands[y * 8 / h] += nz;
					if (nz && lastY == 0)
						lastY = y;
				}
				op2_trace("C rows: last %u of %u, bands %u/%u/%u/%u/%u/%u/%u/%u",
				    lastY, h, bands[0], bands[1], bands[2], bands[3],
				    bands[4], bands[5], bands[6], bands[7]);
			}
""", 1)

open(PATH, "w").write(src)
print("patched")
