#!/usr/bin/env python3
"""Inspect, unpack, repack and edit BridgeCo/SMSC ".bcd" firmware images.

Works on files only: it never talks to a speaker. Standard library only.
"""
import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"bCoD"
HEADER_LEN = 0xB8
HEADER_CRC_OFF = 0x2C
HEADER_CRC_LEN = 0xB0   # CRC covers 0x00-0xAF with the CRC field zeroed
FILE_ALIGN = 0x400      # images are padded with 0xFF to this size
SECTIONS = (("app", 0x30), ("cne", 0x50), ("resources", 0x70))


class BcdError(Exception):
    pass


def header_crc(header):
    h = bytearray(header[:HEADER_CRC_LEN])
    h[HEADER_CRC_OFF:HEADER_CRC_OFF + 4] = bytes(4)
    return zlib.crc32(h)


def parse(data):
    """Return (header, sections); raise BcdError unless the image is intact."""
    if len(data) < HEADER_LEN or data[:4] != MAGIC:
        raise BcdError("not a .bcd image (bad magic or too short)")
    header = data[:HEADER_LEN]
    if header_crc(header) != struct.unpack_from("<I", header, HEADER_CRC_OFF)[0]:
        raise BcdError("header CRC mismatch")
    sections = []
    expected = HEADER_LEN
    for name, entry in SECTIONS:
        offset, address, length, crc, partition = struct.unpack_from("<5I", header, entry)
        if offset != expected or offset + length > len(data):
            raise BcdError(f"{name}: unexpected offset or length")
        body = data[offset:offset + length]
        if zlib.crc32(body) != crc:
            raise BcdError(f"{name}: CRC mismatch")
        sections.append(dict(name=name, offset=offset, address=address, length=length,
                             crc=crc, partition=partition, data=body))
        expected = offset + length
    if data[expected:].strip(b"\xff"):
        raise BcdError("unexpected data after the last section")
    return header, sections


def build(header, bodies):
    """Build an image from an original header and {section name: bytes}."""
    out_header = bytearray(header)
    payload = bytearray()
    for name, entry in SECTIONS:
        body = bodies[name]
        partition = struct.unpack_from("<I", header, entry + 16)[0]
        if len(body) % 4:
            raise BcdError(f"{name}: length must be a multiple of 4")
        if len(body) > partition:
            raise BcdError(f"{name}: {len(body)} bytes exceeds its {partition}-byte partition")
        struct.pack_into("<I", out_header, entry, HEADER_LEN + len(payload))
        struct.pack_into("<2I", out_header, entry + 8, len(body), zlib.crc32(body))
        payload += body
    struct.pack_into("<I", out_header, HEADER_CRC_OFF, header_crc(out_header))
    image = bytes(out_header) + bytes(payload)
    image += b"\xff" * (-len(image) % FILE_ALIGN)
    parse(image)
    return image


def write_new(path, data):
    try:
        with open(path, "xb") as f:
            f.write(data)
    except FileExistsError:
        raise BcdError(f"{path} already exists; not overwriting it") from None


def cmd_info(args):
    data = Path(args.image).read_bytes()
    header, sections = parse(data)
    print(f"size      {len(data)} bytes")
    print(f"built     {header[8:22].decode('ascii', 'replace')}")
    print(f"build     {struct.unpack_from('<I', header, 0x1C)[0]}")
    print(f"hw id     0x{header[0x20]:02x}")
    print(f"{'section':<10} {'offset':>9} {'flash addr':>11} {'length':>9} {'partition':>9}  crc32")
    for s in sections:
        print(f"{s['name']:<10} {s['offset']:>#9x} {s['address']:>#11x} {s['length']:>#9x} "
              f"{s['partition']:>#9x}  {s['crc']:08x} ok")
    print("header CRC ok")


def cmd_unpack(args):
    header, sections = parse(Path(args.image).read_bytes())
    out = Path(args.directory)
    if out.exists() and any(out.iterdir()):
        raise BcdError(f"{out} is not empty")
    out.mkdir(parents=True, exist_ok=True)
    (out / "header.bin").write_bytes(header)
    for s in sections:
        (out / f"{s['name']}.bin").write_bytes(s["data"])
    manifest = {s["name"]: {k: s[k] for k in ("address", "length", "partition", "crc")}
                for s in sections}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"unpacked to {out}")


def cmd_repack(args):
    src = Path(args.directory)
    header = (src / "header.bin").read_bytes()
    if len(header) != HEADER_LEN or header[:4] != MAGIC:
        raise BcdError("header.bin is not a .bcd header")
    bodies = {name: (src / f"{name}.bin").read_bytes() for name, _ in SECTIONS}
    # The app has further checksums inside it that this tool does not update.
    if zlib.crc32(bodies["app"]) != struct.unpack_from("<I", header, 0x30 + 12)[0]:
        raise BcdError("app.bin was modified: its inner checksums are not supported yet")
    write_new(args.image, build(header, bodies))
    print(f"wrote {args.image}")


def cmd_replace_text(args):
    header, sections = parse(Path(args.image).read_bytes())
    bodies = {s["name"]: s["data"] for s in sections}
    old, new = args.old.encode("utf-8"), args.new.encode("utf-8")
    if not old or len(new) > len(old):
        raise BcdError("new text must not be longer than the old text (in UTF-8 bytes)")
    count = bodies["resources"].count(old)
    if count == 0:
        raise BcdError("text not found in the resources section")
    if count > 1 and not args.all:
        raise BcdError(f"text occurs {count} times; use a longer match or --all")
    bodies["resources"] = bodies["resources"].replace(old, new.ljust(len(old)))
    write_new(args.output, build(header, bodies))
    print(f"replaced {count} occurrence(s); wrote {args.output}")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(required=True)
    c = sub.add_parser("info", help="verify an image and show its layout")
    c.add_argument("image")
    c.set_defaults(func=cmd_info)
    c = sub.add_parser("unpack", help="split an image into its sections")
    c.add_argument("image")
    c.add_argument("directory")
    c.set_defaults(func=cmd_unpack)
    c = sub.add_parser("repack", help="build an image from an unpacked directory")
    c.add_argument("directory")
    c.add_argument("image")
    c.set_defaults(func=cmd_repack)
    c = sub.add_parser("replace-text", help="same-length text edit in the web resources")
    c.add_argument("image")
    c.add_argument("output")
    c.add_argument("old")
    c.add_argument("new")
    c.add_argument("--all", action="store_true", help="replace every occurrence")
    c.set_defaults(func=cmd_replace_text)
    args = p.parse_args(argv)
    try:
        args.func(args)
    except (BcdError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
