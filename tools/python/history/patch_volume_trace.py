#!/usr/bin/env python3
"""Volume-key diagnostics.

The poller in OP2Battery already reads PM8994 GPIO2/GPIO3 and posts 0xE9/0xEA
through OP2Buttons, but a press leaves no trace: the status sample is only
logged once, at start. This logs the raw sample whenever it changes and names
the reason a press was not delivered, so one press on the phone answers whether
the key reaches the PMIC at all and whether the HID service is connected.
"""
import sys

p = sys.argv[1]
s = open(p).read()

def sub(old, new):
    global s
    if old not in s:
        sys.exit("anchor missing:\n" + old)
    s = s.replace(old, new, 1)

sub("""        bool down = !(status & 1);
        if (!key.initialized) {""",
    """        bool down = !(status & 1);
        {
            static uint8_t sLast[2];
            static bool sHave[2];
            static unsigned sLogged;
            if (!sHave[i] || sLast[i] != status) {
                sHave[i] = true; sLast[i] = status;
                if (sLogged < 60) {
                    sLogged++;
                    IOLog("Sumire volume: GPIO%u raw %02x down=%d\\n", i + 2, status, down ? 1 : 0);
                }
            }
        }
        if (!key.initialized) {""")

sub("""            if ((!down && !key.posted) || sumire_volume_button_post(i != 0, down)) {
                key.down = down;
                key.posted = down;
            }""",
    """            if ((!down && !key.posted) || sumire_volume_button_post(i != 0, down)) {
                key.down = down;
                key.posted = down;
            } else {
                static unsigned sRefused;
                if (sRefused++ < 20)
                    IOLog("Sumire volume: GPIO%u press not delivered\\n", i + 2);
            }""")

open(p, "w").write(s)
print("patched", p)
