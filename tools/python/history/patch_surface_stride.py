import sys

p = sys.argv[1]
s = open(p).read()

old = """	s->bytesPerRow = op2_dict_u32(props, "IOSurfaceBytesPerRow",
	    op2_row_bytes(s->width, s->elementWidth, s->bytesPerElement));
	if (s->bytesPerRow < (uint64_t)op2_div_up(s->width, s->elementWidth) * s->bytesPerElement) {
		return kIOReturnBadArgument;
	}"""

new = """	/*
	 * 2026-12-11: CA creates its mask layers (648x648, fmt "f024") with an
	 * explicit bytesPerRow of 656 - one byte a pixel, padded to 16 - and no
	 * IOSurfaceBytesPerElement, so the default of 4 above asked for 2592 and
	 * the surface was refused with kIOReturnBadArgument. SpringBoard then
	 * encoded a tree without that layer, backboardd decoded a different size
	 * ("Failed to re-create data_size, encoded: 29312, calculated: 31195"),
	 * dropped the tail and logged "missing mask layer 0x0". An explicit
	 * stride is the caller telling us the shape; only a stride that cannot
	 * hold one byte per pixel is bad. Apple's IOSurface accepts it too.
	 */
	uint32_t bprProp = op2_dict_u32(props, "IOSurfaceBytesPerRow", 0);
	s->bytesPerRow = bprProp ? bprProp
	    : op2_row_bytes(s->width, s->elementWidth, s->bytesPerElement);
	if (bprProp != 0) {
		uint64_t oneBytePerPixel = op2_div_up(s->width, s->elementWidth);
		if (s->bytesPerRow < oneBytePerPixel) {
			return kIOReturnBadArgument;
		}
		s->bytesPerElement = (uint16_t)((s->bytesPerRow * s->elementWidth) / s->width);
		if (s->bytesPerElement == 0) {
			s->bytesPerElement = 1;
		}
	} else if (s->bytesPerRow <
	    (uint64_t)op2_div_up(s->width, s->elementWidth) * s->bytesPerElement) {
		return kIOReturnBadArgument;
	}"""

n = s.count(old)
if n != 1:
    sys.exit("expected one match, found %d" % n)
open(p, "w").write(s.replace(old, new))
print("patched")
