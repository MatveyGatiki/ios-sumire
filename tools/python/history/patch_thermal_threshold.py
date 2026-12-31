#!/usr/bin/env python3
"""Thermal threshold + sensor dump at the decision.

The Z5 idles at 52-66 C by its own TSENS readings, yet the governor flips every
two seconds between 768 MHz and 1536 MHz: one sensor spikes past 70 C, then the
whole array reads below 60 C two seconds later. Raise the limit to 80 C (95 C
stays the cutoff) and print all sixteen sensors whenever the decision fires, so
the spiking one can be identified.
"""
import sys

p = sys.argv[1]
s = open(p).read()

def sub(old, new):
    global s
    if old not in s:
        sys.exit("anchor missing:\n" + repr(old))
    s = s.replace(old, new, 1)

sub("\tuint32_t hot = 70, crit = 90;", "\tuint32_t hot = 80, crit = 95;")

old = '\t\t\t\tprintf("OP2 THERM: %d C >= %u: CPU throttled to ~%d MHz\\n", mx, hot, mhz);'
new = old + """
\t\t\t\tprintf("OP2 THERM: at limit C: %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\\n", t[0], t[1],
\t\t\t\t    t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], t[12], t[13], t[14], t[15]);"""
sub(old, new)

open(p, "w").write(s)
print("patched", p)
