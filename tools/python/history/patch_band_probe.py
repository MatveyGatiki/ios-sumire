#!/usr/bin/env python3
"""Add a per-band non-zero probe to OP2Framebuffer.cpp present path.

Prints, once per ~60 presents, the non-zero pixel count of eight horizontal
bands of the surface that is about to be scanned out. Tells whether the
black band at the bottom of the panel is already in the compositor's
surface or appears later, in the downsample/scanout step.
"""
import sys

PATH = sys.argv[1]
src = open(PATH).read()

anchor = """/*
 * Bottom-half non-zero sample (rows height/2..height, every 8th pixel)."""

if "op2_fb_band_nz" in src:
    print("already patched")
    sys.exit(0)

insert = """/*
 * Per-band non-zero sample: divides the surface into BANDS horizontal
 * bands and counts non-zero pixels in each (every 4th pixel per band,
 * every 4th row). Used to find where the rendered picture ends inside a
 * 1242x2208 surface -- e.g. a zero band at the bottom that CA never drew.
 */
#define OP2_FB_BANDS 8
static void
op2_fb_band_nz(OP2Surface *s, uint32_t out[OP2_FB_BANDS])
{
	uintptr_t psrc;
	uint32_t pbpe;

	for (uint32_t b = 0; b < OP2_FB_BANDS; b++)
		out[b] = 0;
	if (s == NULL)
		return;
	psrc = s->kernelAddress();
	pbpe = s->bytesPerElement ? s->bytesPerElement : 4;
	if (psrc == 0 || pbpe != 4 || s->memory == NULL ||
	    s->width == 0 || s->height == 0 ||
	    (uint64_t)s->bytesPerRow < (uint64_t)s->width * 4 ||
	    (uint64_t)s->offset + (uint64_t)s->height * s->bytesPerRow > s->memory->getLength())
		return;
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++) {
		uint32_t y0 = (uint32_t)((uint64_t)s->height * b / OP2_FB_BANDS);
		uint32_t y1 = (uint32_t)((uint64_t)s->height * (b + 1) / OP2_FB_BANDS);
		uint32_t nz = 0;
		for (uint32_t y = y0; y < y1; y += 4) {
			const uint32_t *row = (const uint32_t *)(psrc + s->offset +
			    (uint64_t)y * s->bytesPerRow);
			for (uint32_t x = 0; x < s->width; x += 4) {
				if ((row[x] & 0x00ffffff) != 0)
					nz++;
			}
		}
		out[b] = nz;
	}
}

""" + anchor

src = src.replace(anchor, insert, 1)

anchor2 = "\top2_fb_last_nz = shown_nz;\n"
probe = anchor2 + """
	{
		static uint32_t sBandLogged = 0;
		if (++sBandLogged <= 3 || (sBandLogged % 60) == 0) {
			uint32_t bands[OP2_FB_BANDS];
			op2_fb_band_nz(s, bands);
			IOLog("OP2 FB: bands surf %u %ux%u #%llu: %u/%u/%u/%u/%u/%u/%u/%u\\n",
			    shown_id, s->width, s->height, pc,
			    bands[0], bands[1], bands[2], bands[3],
			    bands[4], bands[5], bands[6], bands[7]);
		}
	}
"""
if anchor2 not in src:
    print("anchor2 missing")
    sys.exit(1)
src = src.replace(anchor2, probe, 1)

open(PATH, "w").write(src)
print("patched")
