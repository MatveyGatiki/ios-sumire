#!/usr/bin/env python3
"""v24: coverage trace, no sampling.

v23 logged the first 60 full-screen passes and then every 200th, which left the
unlock transition--where the dock goes black--outside the log. This removes the
sampling: every full-screen pass is written (cap 4000 lines, one per pass), so
a boot that reproduces the black dock shows exactly which passes ran over rows
1900..2208 and whether any of them cleared the surface to black first.
"""
import sys

p = sys.argv[1] if len(sys.argv) > 1 else "OP2Metal.m"
s = open(p).read()

old = "\t\tif (sPassN <= 60 || (sPassN % 200) == 0)\n\t\t\top2_trace(\"P cover #%u tgt"
new = "\t\tif (sPassN <= 4000)\n\t\t\top2_trace(\"P cover #%u tgt"
if old not in s:
    sys.exit("anchor missing")
s = s.replace(old, new, 1)
open(p, "w").write(s)
print("patched", p)
