#!/usr/bin/env python3
"""Second probe: per-band nz of the CPU-downsampled output buffer.

Called from inside the 1242x2208 -> 1080x1920 downsample block so the log
shows whether the black bottom band is already in the source surface or
appears in the scanout buffer.
"""
import sys

PATH = sys.argv[1]
src = open(PATH).read()

if "op2_fb_band_nz_raw" in src:
    print("already patched")
    sys.exit(0)

anchor = "/*\n * Per-band non-zero sample: divides the surface into BANDS horizontal"

insert = """/* Same band count, but on a raw buffer (the downsample destination). */
static void
op2_fb_band_nz_raw(uintptr_t base, uint32_t w, uint32_t h, uint32_t stride,
    uint32_t out[OP2_FB_BANDS])
{
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++)
		out[b] = 0;
	if (base == 0 || w == 0 || h == 0 || stride < w * 4)
		return;
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++) {
		uint32_t y0 = (uint32_t)((uint64_t)h * b / OP2_FB_BANDS);
		uint32_t y1 = (uint32_t)((uint64_t)h * (b + 1) / OP2_FB_BANDS);
		uint32_t nz = 0;
		for (uint32_t y = y0; y < y1; y += 4) {
			const uint32_t *row = (const uint32_t *)(base + (uint64_t)y * stride);
			for (uint32_t x = 0; x < w; x += 4) {
				if ((row[x] & 0x00ffffff) != 0)
					nz++;
			}
		}
		out[b] = nz;
	}
}

""" + anchor

src = src.replace(anchor, insert, 1)

anchor2 = """					uint64_t dt = mach_absolute_time() - t0;"""
probe = """					{
						static uint32_t sDstBandLogged = 0;
						if (++sDstBandLogged <= 3 || (sDstBandLogged % 60) == 0) {
							uint32_t db[OP2_FB_BANDS];
							op2_fb_band_nz_raw(dstPixels, fWidth, fHeight,
							    fRowBytes, db);
							IOLog("OP2 FB: dst bands %ux%u: %u/%u/%u/%u/%u/%u/%u/%u\\n",
							    fWidth, fHeight,
							    db[0], db[1], db[2], db[3],
							    db[4], db[5], db[6], db[7]);
						}
					}
""" + anchor2

if anchor2 not in src:
    print("anchor2 missing")
    sys.exit(1)
src = src.replace(anchor2, probe, 1)

open(PATH, "w").write(src)
print("patched")
