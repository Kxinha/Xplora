# Writes an lzop file (as lzop 1.04 would) with liblzo2 through ctypes, for the
# extraction test. usage: mklzo.py <in> <out> [adler]
import ctypes, struct, sys, zlib, os
lib = ctypes.CDLL("liblzo2.so.2")
src = open(sys.argv[1], "rb").read()
flags = 0x1 | 0x2 if len(sys.argv) > 3 else 0   # F_ADLER32_D | F_ADLER32_C
name = os.path.basename(sys.argv[1]).encode()
h = struct.pack(">HHHBBIIII", 0x1040, 0x20a0, 0x0940, 1, 5, flags, 0o100644, 0, 0) + bytes([len(name)]) + name
out = bytearray(b"\x89LZO\x00\r\n\x1a\n") + h + struct.pack(">I", zlib.adler32(h))
wrk = ctypes.create_string_buffer(131072)
B = 256 * 1024
for i in range(0, len(src), B):
    blk = src[i:i + B]
    dst = ctypes.create_string_buffer(len(blk) + len(blk) // 16 + 64 + 3)
    dl = ctypes.c_size_t(0)
    r = lib.lzo1x_1_compress(blk, ctypes.c_size_t(len(blk)), dst, ctypes.byref(dl), wrk)
    assert r == 0, r
    c = dst.raw[:dl.value]
    stored = len(c) >= len(blk)
    out += struct.pack(">II", len(blk), len(blk) if stored else len(c))
    if flags & 1: out += struct.pack(">I", zlib.adler32(blk))
    if (flags & 2) and not stored: out += struct.pack(">I", zlib.adler32(c))
    out += blk if stored else c
out += struct.pack(">I", 0)
open(sys.argv[2], "wb").write(out)
