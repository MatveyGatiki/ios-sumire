#!/usr/bin/env python3
"""v22: dock trace.

Adds, on top of the geom + pass-trace + 1 s pass-lock-wait build:
  * gPassH is actually assigned (the older trace always printed tgt 0x0)
  * the skipped-pass log names the target size
  * every pass whose target is full screen and whose last scissor is either
    dock-deep (bottom row >= 1900) or small (height <= 400) is logged without
    a sample cap, with an index, so a boot tells whether the dock pass ran
  * a non-GPU texture bound for sampling is logged with its size, once per
    uniqueID (the first 16 distinct ones)
"""
import sys, re

p = sys.argv[1] if len(sys.argv) > 1 else "OP2Metal.m"
s = open(p).read()

def sub(old, new, count=1):
    global s
    if old not in s:
        sys.exit("anchor missing:\n" + old)
    s = s.replace(old, new, count)

# --- 1. assignment of the pass target height/width -------------------------
sub("\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0;",
    "\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0;\n"
    "\t\t\tgPassW = (unsigned)t->width; gPassH = (unsigned)t->height;")

# --- 2. skip log carries the size ------------------------------------------
sub('\t\t\top2_log(@"G pass skipped: colour %u (fmt %lu) is not a GPU texture", i, t ? (unsigned long)t->pixelFormat : 0UL);',
    '\t\t\top2_log(@"G pass skipped: colour %u (fmt %lu) %lux%lu is not a GPU texture", i, t ? (unsigned long)t->pixelFormat : 0UL, t ? (unsigned long)t->width : 0UL, t ? (unsigned long)t->height : 0UL);')

# --- 3. per-pass dock log --------------------------------------------------
sub("""	if (gBigPass) {
		static unsigned sPassLogged;
		if (++sPassLogged <= 30 || (sPassLogged % 300) == 0)
			op2_trace("P big end tgt %ux%u sc %u+%u draws %u", gPassH, 0u,
			    gPassScY, gPassScH, gPassDraws);
	}""",
    """	if (gBigPass) {
		static unsigned sPassLogged, sPassN, sDockLogged;
		if (++sPassLogged <= 30 || (sPassLogged % 300) == 0)
			op2_trace("P big end tgt %ux%u sc %u+%u draws %u", gPassH, 0u,
			    gPassScY, gPassScH, gPassDraws);
		sPassN++;
		if ((gPassScY + gPassScH >= 1900 || gPassScH <= 400) && sDockLogged < 400) {
			sDockLogged++;
			op2_trace("P dock pass #%u tgt %ux%u sc %u+%u ok %d draws %u vp %u", sPassN, gPassW,
			    gPassH, gPassScY, gPassScH, gPassScH != 0, gPassDraws, gPassVpN);
		}
	}""")

# --- 4. texture bound without a GPU copy ----------------------------------
sub("""	if (t && !t->gpu)
		op2_log(@"G %s texture %lu (fmt %lu) is not on the GPU: unbound", st ? "fragment" : "vertex",
		        (unsigned long)index, (unsigned long)t->pixelFormat);""",
    """	if (t && !t->gpu) {
		static uint64_t sSeen[16];
		static unsigned sSeenN;
		unsigned k, isNew = 1;
		for (k = 0; k < sSeenN; k++)
			if (sSeen[k] == t->uniqueID)
				isNew = 0;
		if (isNew && sSeenN < 16)
			sSeen[sSeenN++] = t->uniqueID;
		if (isNew)
			op2_trace("P cpu tex %s %lu %lux%lu fmt %lu", st ? "fragment" : "vertex",
			    (unsigned long)index, (unsigned long)t->width, (unsigned long)t->height,
			    (unsigned long)t->pixelFormat);
	}""")

# --- 5. declarations -------------------------------------------------------
sub("static unsigned gPassH;",
    "static unsigned gPassH;\nstatic unsigned gPassW;\nstatic unsigned gPassVpN;")

# count viewports per pass
sub("""		M.set_viewport(gMtl, v.originX, v.originY, v.width, v.height, v.znear, v.zfar);""",
    """		gPassVpN++;
		M.set_viewport(gMtl, v.originX, v.originY, v.width, v.height, v.znear, v.zfar);""")
sub("\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0;",
    "\t\t\tgPassScY = 0; gPassScH = 0; gPassDraws = 0; gPassVpN = 0;")

open(p, "w").write(s)
print("patched", p)
