#!/usr/bin/env python3
"""v23: coverage trace.

The v22 trace recorded only the *last* scissor of a pass, but a composite pass
sets a scissor before every draw, so the last one says nothing about what the
pass actually covered. This adds, per full-screen pass:

  * the union of every scissor set in the pass (minY..maxBottom)
  * how many scissors were set
  * the load action and the clear colour of attachment 0

Logged for the first 60 full-screen passes and then every 200, so one frame of
a boot answers whether the pass reaches row 2208 and whether it clears black.
"""
import sys

p = sys.argv[1] if len(sys.argv) > 1 else "OP2Metal.m"
s = open(p).read()

def sub(old, new, count=1):
    global s
    if old not in s:
        sys.exit("anchor missing:\n" + old)
    s = s.replace(old, new, count)

# --- state ------------------------------------------------------------------
sub("static unsigned gPassW;",
    "static unsigned gPassW;\n"
    "static unsigned gPassScMinY, gPassScMaxB, gPassScN;\n"
    "static unsigned gPassLoad;\n"
    "static float gPassClear[4];")

sub("\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0; gPassVpN = 0;",
    "\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0; gPassVpN = 0;\n"
    "\t\t\tgPassScMinY = 0xffffffffu; gPassScMaxB = 0; gPassScN = 0;\n"
    "\t\t\tgPassLoad = (unsigned)a.loadAction;\n"
    "\t\t\tgPassClear[0] = (float)cc.red; gPassClear[1] = (float)cc.green;\n"
    "\t\t\tgPassClear[2] = (float)cc.blue; gPassClear[3] = (float)cc.alpha;")

# --- union of scissors ------------------------------------------------------
sub("""		gPassScY = (unsigned)r.y; gPassScH = (unsigned)r.height;""",
    """		gPassScY = (unsigned)r.y; gPassScH = (unsigned)r.height;
		if (r.height) {
			gPassScN++;
			if ((unsigned)r.y < gPassScMinY)
				gPassScMinY = (unsigned)r.y;
			if ((unsigned)(r.y + r.height) > gPassScMaxB)
				gPassScMaxB = (unsigned)(r.y + r.height);
		}""")

# --- log --------------------------------------------------------------------
sub("""		sPassN++;
		if ((gPassScY + gPassScH >= 1900 || gPassScH <= 400) && sDockLogged < 400) {""",
    """		sPassN++;
		if (sPassN <= 60 || (sPassN % 200) == 0)
			op2_trace("P cover #%u tgt %ux%u load %u clr %g,%g,%g,%g draws %u scN %u y %u..%u",
			    sPassN, gPassW, gPassH, gPassLoad, gPassClear[0], gPassClear[1],
			    gPassClear[2], gPassClear[3], gPassDraws, gPassScN,
			    gPassScMinY == 0xffffffffu ? 0u : gPassScMinY, gPassScMaxB);
		if ((gPassScY + gPassScH >= 1900 || gPassScH <= 400) && sDockLogged < 400) {""")

open(p, "w").write(s)
print("patched", p)
