"""The checksums that Philips' start code compares before it starts the application."""
import array
import struct
import sys
import zlib

STAGE2 = 0x2000                 # offset of the application proper inside app.bin


def fletcher(data):
    """The preloader's checksum of the application."""
    words = array.array("H", data[:len(data) // 2 * 2])
    if sys.byteorder == "big":
        words.byteswap()
    a = b = 0xFFFF
    for i in range(0, len(words), 360):
        for w in words[i:i + 360]:
            a += w
            b += a
        a, b = (a & 0xFFFF) + (a >> 16), (b & 0xFFFF) + (b >> 16)
    a, b = (a & 0xFFFF) + (a >> 16), (b & 0xFFFF) + (b >> 16)
    return a | b << 16


def fix_checksums(app):
    """Update both checksums inside an app section (a bytearray)."""
    length = struct.unpack_from("<I", app, 0x28)[0]
    struct.pack_into("<I", app, 0x2C, fletcher(bytes(app[STAGE2:STAGE2 + length])))
    stage1 = struct.unpack_from("<I", app, 0x10)[0] * 8
    struct.pack_into("<I", app, 0x14, zlib.crc32(app[0x18:0x18 + stage1]))   # covers the field at 0x2c
