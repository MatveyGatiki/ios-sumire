#!/usr/bin/env python3
"""v25: dock draw trace.

Two things the earlier traces could not tell apart:

  * gPassDraws only counted non-indexed draws, so most composite passes read
    "draws 0" while they were drawing through drawIndexedPrimitives;
  * the per-pass scissor union says a pass *could* reach row 2208, not that a
    draw went there.

This counts both draw paths and logs every draw whose effective scissor (the
one set just before it) reaches row 1900, with that scissor's rect and the draw's
vertex/index count, at most 300 lines.
"""
import sys

p = sys.argv[1] if len(sys.argv) > 1 else "OP2Metal.m"
s = open(p).read()

def sub(old, new, count=1):
    global s
    if old not in s:
        sys.exit("anchor missing:\n" + old)
    s = s.replace(old, new, count)

# record the whole scissor, not just y/height
sub("static unsigned gPassScMinY, gPassScMaxB, gPassScN;",
    "static unsigned gPassScMinY, gPassScMaxB, gPassScN;\n"
    "static unsigned gPassScX, gPassScW;")

sub("\t\tgPassScY = (unsigned)r.y; gPassScH = (unsigned)r.height;",
    "\t\tgPassScY = (unsigned)r.y; gPassScH = (unsigned)r.height;\n"
    "\t\tgPassScX = (unsigned)r.x; gPassScW = (unsigned)r.width;")

# the logger
sub("static float gPassClear[4];",
    """static float gPassClear[4];

/* every draw that can touch the bottom band (rows 1900..2208), with the scissor in force */
static void
dockDraw(const char *kind, NSUInteger count)
{
	static unsigned sLogged;
	if (gPassScY + gPassScH < 1900 || sLogged >= 300)
		return;
	sLogged++;
	op2_trace("P dock draw %s %lu sc %u+%u w %u h %u pass %u", kind, (unsigned long)count,
	    gPassScX, gPassScY, gPassScW, gPassScH, gPassDraws);
}""")

# count and log the array path
sub("""	gPassDraws++;
	struct op2_encoder *e = encOf(self);""",
    """	gPassDraws++;
	dockDraw("arr", count);
	struct op2_encoder *e = encOf(self);""")

# count and log the indexed path
sub("""               NSUInteger ioff, NSUInteger instances)
{
	struct op2_encoder *e = encOf(self);""",
    """               NSUInteger ioff, NSUInteger instances)
{
	gPassDraws++;
	dockDraw("idx", count);
	struct op2_encoder *e = encOf(self);""")

open(p, "w").write(s)
print("patched", p)
