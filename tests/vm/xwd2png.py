# xwd -root (24/32 bit TrueColor) to PNG, so the host needs only Pillow.
# usage: python3 -I xwd2png.py in.xwd out.png
import struct, sys
from PIL import Image
d = open(sys.argv[1], "rb").read()
h = struct.unpack(">25I", d[:100])
hsize, w, ht, order, bpp, bpl, ncol = h[0], h[4], h[5], h[7], h[11], h[12], h[19]
off = hsize + ncol * 12
raw = "BGRX" if order == 0 else "XRGB"
Image.frombuffer("RGBX", (w, ht), d[off:off + bpl * ht], "raw", raw, bpl, 1).convert("RGB").save(sys.argv[2])
