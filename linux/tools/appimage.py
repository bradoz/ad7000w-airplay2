"""Make the exact flash contents of the application area from a .bcd, as Philips' updater writes them: a 128-byte header (here the
installed one, with this image's length and CRC32), then the application, then blank."""
import struct
import zlib

APP, END = 0x1C0000, 0x720000


def area(bcd, header):
    at, address, length, crc = struct.unpack_from("<4I", bcd, 0x30)
    app = bcd[at:at + length]
    assert address == 0x40000000 + APP and len(app) == length and zlib.crc32(app) == crc, "not a good image"
    head = bytearray(header)
    assert len(head) == 0x80 and head[0x30:0x38] == b"MetaInfo" and struct.unpack_from("<2I", head, 0x1C) == (END - APP, address + 0x80)
    struct.pack_into("<2I", head, 0x24, length, crc)
    data = bytes(head) + app
    return data + b"\xff" * (END - APP - len(data))
