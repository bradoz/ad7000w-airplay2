"""Write a cramfs image: a read-only file system that Linux reads page by page straight from the flash."""
import struct
import zlib

PAGE = 4096


def cramfs(files, groups=None, name=b"speaker"):
    """files: (path, mode, data) with parents first; data of a link is its target. Everything belongs to root, and to the
    group root unless groups has another one for the path."""
    groups = groups or {}
    tree = {"": (0o040755, {})}
    for path, mode, data in files:
        parent, _, leaf = path.rpartition("/")
        assert mode >> 12 != 4 or not data
        tree[parent][1][leaf] = path
        tree[path] = (mode, {} if mode >> 12 == 4 else data)

    def inode(mode, size, namelen, offset, group=0):
        assert group < 256 and size < 1 << 24 and namelen < 64 and offset % 4 == 0 and offset // 4 < 1 << 26
        return struct.pack("<HHII", mode, 0, size | group << 24, namelen | offset // 4 << 6)

    out = bytearray(76)
    dirs = [p for p, (m, _) in tree.items() if m >> 12 == 4]
    padded = lambda n: n.encode().ljust((len(n.encode()) + 3) // 4 * 4, b"\0")  # noqa: E731
    at = {}
    for d in dirs:                          # room for the directories first, then the contents
        size = sum(12 + len(padded(n)) for n in tree[d][1])
        at[d] = (len(out) if size else 0, size)
        out += bytes(size)
    for p, (m, data) in tree.items():
        if m >> 12 == 4:
            continue
        blocks = [zlib.compress(data[i:i + PAGE], 9) for i in range(0, len(data), PAGE)]
        end = len(out) + 4 * len(blocks)
        at[p] = (len(out) if data else 0, len(data))
        for b in blocks:
            end += len(b)
            out += struct.pack("<I", end)
        out += b"".join(blocks)
        out += bytes(-len(out) % 4)
    for d in dirs:
        pos = at[d][0]
        for n in sorted(tree[d][1], key=str.encode):
            p = tree[d][1][n]
            entry = inode(tree[p][0], at[p][1], len(padded(n)) // 4, at[p][0], groups.get(p, 0)) + padded(n)
            out[pos:pos + len(entry)] = entry
            pos += len(entry)
    out += bytes(-len(out) % PAGE)
    blocks = sum((s + PAGE - 1) // PAGE for _, s in at.values())
    struct.pack_into("<4I16s4I16s", out, 0, 0x28CD3D45, len(out), 3, 0, b"Compressed ROMFS", 0, 0, blocks, len(tree), name)
    out[64:76] = inode(0o040755, at[""][1], 0, at[""][0])
    struct.pack_into("<I", out, 32, zlib.crc32(out))
    return bytes(out)
